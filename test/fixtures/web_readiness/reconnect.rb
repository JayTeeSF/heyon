# SO_LINGER gives an abortive TCP close while the Hey handler is still running.
require 'socket'
require 'timeout'

def marker(name)
  File.join(ENV.fetch('HEY_WEB_READINESS_CONTROL'), name)
end

def await_marker(name)
  sleep 0.005 until File.exist?(marker(name))
  File.read(marker(name))
end

def request(path)
  "GET #{path} HTTP/1.1\r\nHost: hey.test\r\n\r\n"
end

def response(socket)
  status = socket.readline("\r\n").split.fetch(1)
  headers = {}
  loop do
    line = socket.readline("\r\n")
    break if line == "\r\n"
    name, value = line.split(':', 2)
    headers[name.downcase] = value.strip
  end
  body = socket.read(Integer(headers.fetch('content-length')))
  [status, headers.fetch('connection'), body]
end

def expect_response(socket, body, persistent: true)
  status, connection, received = response(socket)
  return if status == '200' && received == body && (!persistent || connection == 'keep-alive')

  raise "expected HTTP 200 and #{body.inspect}, got #{[status, connection, received].inspect}"
end

def reconnect(port)
  loop do
    socket = TCPSocket.new('127.0.0.1', port)
    begin
      socket.write(request('/slow-b'))
      until File.exist?(marker('b-started'))
        next unless IO.select([socket], nil, nil, 0.01)

        # The loop may see the new accept before the old socket's reset.
        status, = response(socket)
        raise "unexpected reconnect response #{status}" unless status == '503'
        break
      end
      return socket if File.exist?(marker('b-started'))
    rescue Errno::ECONNRESET, Errno::EPIPE
      # A refusal can race the write of request bytes on the peer.
    ensure
      socket.close unless File.exist?(marker('b-started'))
    end
  end
end

binary, transcript = ARGV
trap('INT') { raise Interrupt }
trap('TERM') { raise Interrupt }
server = Process.spawn(
  {'HEY_WEB_READINESS_MODE' => 'reconnect', 'JYT_WEB_KEEPALIVE' => '1'},
  binary, out: "#{transcript}.out", err: "#{transcript}.err"
)
begin
  Timeout.timeout(10) do
    port = Integer(await_marker('port'))
    keeper = TCPSocket.new('127.0.0.1', port)
    keeper.write(request('/health'))
    status, connection, body = response(keeper)
    raise 'keeper did not get a reusable response' unless status == '200' && connection == 'keep-alive' && body.start_with?('healthy ')

    abandoned = TCPSocket.new('127.0.0.1', port)
    abandoned.write(request('/slow-a'))
    id_a = await_marker('a-started')
    abandoned.setsockopt(Socket::SOL_SOCKET, Socket::SO_LINGER, [1, 0].pack('ii'))
    abandoned.close

    # The keeper occupies the other slot, so the reconnect reuses the reset slot.
    replacement = reconnect(port)
    id_b = await_marker('b-started')
    raise 'replacement did not occupy a separate worker' if id_a == id_b

    File.write(marker('a-release'), '')
    keeper.write(request('/health'))
    # Only A's released worker can execute this while B remains blocked.
    expect_response(keeper, "healthy #{id_a}")
    raise 'abandoned response reached replacement' if IO.select([replacement], nil, nil, 0)
    File.write(marker('b-release'), '')
    expect_response(replacement, "slow #{id_b}")
    puts 'stale completion discarded after reset and reconnect'

    replacement.write(request('/ordered-first') + request('/ordered-second'))
    expect_response(replacement, '/ordered-first')
    expect_response(replacement, '/ordered-second')
    replacement.write(request('/health'))
    status, connection, body = response(replacement)
    raise 'replacement could not be reused' unless status == '200' && connection == 'keep-alive' && body.start_with?('healthy ')
    puts 'pipelined replies ordered on reusable connection'

    replacement.write(request('/ordered-first') + request('/ordered-second'))
    replacement.shutdown(Socket::SHUT_WR)
    expect_response(replacement, '/ordered-first', persistent: false)
    expect_response(replacement, '/ordered-second', persistent: false)
    raise 'half-closed pipeline did not reach EOF' unless replacement.read(1).nil?
    puts 'half-closed pipeline drained to EOF'
  end
ensure
  begin
    Process.kill('KILL', server)
  rescue Errno::ESRCH
    # The fixture can exit early on a native error.
  end
  Process.wait(server)
end
