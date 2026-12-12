# Request framing attacks against a running Web.serve: a body may only ever be framed by one valid Content-Length.
# Usage: ruby framing.rb SERVER_BINARY BACKEND WORKDIR. Prints one line per passing case; exits 1 on the first failure.
require 'socket'
require 'timeout'

server, backend, work = ARGV
port_file = File.join(work, "framing-#{backend}.port")
File.delete(port_file) if File.exist?(port_file)
log = File.join(work, "framing-#{backend}.server.log")
pid = Process.spawn({ 'HEY_WEB_FRAMING_PORT_FILE' => port_file, 'HEY_WEB_FRAMING_BACKEND' => backend,
                      'JYT_WEB_WATCHDOG_MS' => '0' }, server, out: log, err: log)
at_exit do
  begin
    Process.kill('TERM', pid)
    Process.wait(pid)
  rescue Errno::ESRCH, Errno::ECHILD
    nil
  end
end
500.times { break if File.exist?(port_file) && !File.read(port_file).strip.empty?; sleep 0.01 }
PORT = Integer(File.read(port_file))
INNER = "GET /inner HTTP/1.1\r\nhost: hey.test\r\n\r\n"

# Send raw bytes, then read until the server closes or goes quiet; returns everything the server wrote.
def exchange(bytes, quiet: 1.0)
  sock = TCPSocket.new('127.0.0.1', PORT)
  sock.write(bytes)
  out = +''
  loop do
    ready = IO.select([sock], nil, nil, quiet)
    break unless ready
    chunk = sock.readpartial(65_536)
    out << chunk
  rescue EOFError, Errno::ECONNRESET
    break
  end
  out
ensure
  sock&.close
end

def statuses(out) = out.scan(%r{HTTP/1\.1 (\d{3}) }).flatten

def check(name, out, want_statuses)
  got = statuses(out)
  problems = []
  problems << "statuses #{got.inspect} != #{want_statuses.inspect}" unless got == want_statuses
  problems << 'smuggled request reached /inner' if out.include?('INNER DISPATCHED') && !want_statuses.include?('inner')
  unless problems.empty?
    warn "FAIL #{name} (#{problems.join('; ')}): #{out[0, 300].inspect}"
    exit 1
  end
  puts "#{name} ok"
end

def post(headers, body = '')
  "POST /upload HTTP/1.1\r\nhost: hey.test\r\n#{headers}\r\n#{body}"
end

# The body is a complete GET. A length past the ceiling, however many digits, is 413 and must not frame it as the next request.
check('overflow 2^32', exchange(post("content-length: 4294967296\r\n", INNER)), ['413'])
check('overflow 2^32+5', exchange(post("content-length: 4294967301\r\n", INNER)), ['413'])
check('overflow 2^64', exchange(post("content-length: 18446744073709551616\r\n", INNER)), ['413'])
check('non-numeric', exchange(post("content-length: abc\r\n", INNER)), ['400'])
check('trailing garbage', exchange(post("content-length: 5x\r\n", 'hello' + INNER)), ['400'])
check('signed', exchange(post("content-length: +5\r\n", 'hello')), ['400'])
check('negative', exchange(post("content-length: -1\r\n", INNER)), ['400'])
check('empty value', exchange(post("content-length:\r\n", INNER)), ['400'])
check('space inside value', exchange(post("content-length: 5 5\r\n", 'hello')), ['400'])
check('conflicting duplicates', exchange(post("content-length: 5\r\ncontent-length: 0\r\n", 'hello' + INNER)), ['400'])
check('whitespace before colon', exchange(post("content-length : 5\r\n", 'hello')), ['400'])
check('transfer-encoding unsupported gzip', exchange(post("transfer-encoding: gzip\r\n", 'hello')), ['501'])
check('transfer-encoding duplicate chunked', exchange(post("transfer-encoding: chunked\r\ntransfer-encoding: chunked\r\n", "0\r\n\r\n")), ['400'])
check('transfer-encoding with length', exchange(post("transfer-encoding: chunked\r\ncontent-length: 5\r\n", 'hello')), ['400'])
check('transfer-encoding bad hex', exchange(post("transfer-encoding: chunked\r\n", "5x\r\nhello\r\n0\r\n\r\n")), ['400'])
check('transfer-encoding huge chunk', exchange(post("transfer-encoding: chunked\r\n", "200000\r\n" + 'x' * 16)), ['413'])
check('above request ceiling', exchange(post("content-length: 2097152\r\n", 'x' * 16)), ['413'])

# Valid framing keeps working, including a look-alike header name, chunked bodies (with extensions/trailers/pipeline), and a pipelined follower.
def require_body(name, out, want)
  unless out.include?(want)
    warn "FAIL #{name}: expected #{want.inspect} in #{out[0, 300].inspect}"
    exit 1
  end
  puts "#{name} ok"
end
require_body('transfer-encoding chunked single', exchange(post("transfer-encoding: chunked\r\nconnection: close\r\n", "#{INNER.bytesize.to_s(16)}\r\n#{INNER}\r\n0\r\n\r\n")), "upload #{INNER.bytesize}")
require_body('transfer-encoding chunked multi+ext+trailer', exchange(post("transfer-encoding: Chunked\r\nconnection: close\r\n", "5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n")), 'upload 11')
chunked_pipe = exchange(post("transfer-encoding: chunked\r\n", "5\r\nhello\r\n0\r\n\r\n") + "GET /inner HTTP/1.1\r\nhost: hey.test\r\nconnection: close\r\n\r\n")
unless statuses(chunked_pipe) == %w[200 200] && chunked_pipe.include?('upload 5') && chunked_pipe.include?('INNER DISPATCHED')
  warn "FAIL chunked pipeline: #{chunked_pipe[0, 400].inspect}"
  exit 1
end
puts 'chunked pipeline ok'
require_body('look-alike header name', exchange(post("content-lengthx: 0\r\ncontent-length: 5\r\nconnection: close\r\n", 'hello')), 'upload 5')
require_body('identical duplicates', exchange(post("content-length: 5\r\ncontent-length: 5\r\nconnection: close\r\n", 'hello')), 'upload 5')
pipelined = exchange(post("content-length: 5\r\n", 'hello') + "GET /inner HTTP/1.1\r\nhost: hey.test\r\nconnection: close\r\n\r\n")
unless statuses(pipelined) == %w[200 200] && pipelined.include?('upload 5') && pipelined.include?('INNER DISPATCHED')
  warn "FAIL valid pipeline: #{pipelined[0, 400].inspect}"
  exit 1
end
puts 'valid pipeline ok'
puts "framing #{backend} PASS"
