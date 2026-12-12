# The compiler's Ruby test drivers run the compiled pipeline product. Withholding it must stop each driver with a
# message naming the missing executable, never fall back to interpreting tools/jyt_selfc_pipeline.jyt.
# In addition, the retired `hey-interp` alias and `--interpret` CLI flag must remain absent/rejected.
#   ruby test/native_compiler_test_drivers_test.rb
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
failures = []
clean_env = ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }

Dir.mktmpdir('native-test-drivers') do |tmp|
  withheld = File.join(tmp, 'withheld', 'hey-selfc-pipeline-product')
  env = clean_env.merge('PIPELINE' => withheld, 'C_PIPELINE' => withheld)
  %w[test/jyt_ir_rewrites_test.rb test/real_ir_c_exec_test.rb].each do |driver|
    out = File.join(tmp, File.basename(driver, '.rb'))
    stdout, stderr, status = Open3.capture3(env.merge('OUT' => out), RbConfig.ruby, driver, chdir: ROOT)
    text = stdout + stderr
    expected = "native pipeline product is missing: #{withheld}"
    if status.success?
      failures << "#{driver}: expected a refusal naming the withheld pipeline product, got exit 0"
    elsif !text.include?(expected)
      failures << "#{driver}: expected #{expected.inspect}, got exit #{status.exitstatus}: #{text.lines.first(3).join.strip}"
    else
      puts "ok #{driver}: refused with #{expected.inspect}"
    end
  end

  # Negative controls for retired hey-interp and --interpret mode:
  %w[bin/jayotee build/jayotee build/jyt-full].each do |rel|
    exe = File.join(ROOT, rel)
    unless File.executable?(exe)
      failures << "#{rel}: expected compiled launcher executable to exist"
      next
    end
    stdout, stderr, status = Open3.capture3(
      clean_env.merge('JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'), 'JYT_CACHE_HOME' => File.join(tmp, 'cache')),
      exe, '--interpret', 'examples/hello.jyt',
      chdir: ROOT
    )
    text = stdout + stderr
    if status.exitstatus != 2 || !text.include?('unknown option --interpret')
      failures << "#{rel} --interpret: expected exit 2 with 'unknown option --interpret', got exit #{status.exitstatus}: #{text.strip}"
    else
      puts "ok #{rel} --interpret: rejected with exit 2 (#{text.strip.inspect})"
    end
  end

  %w[build/hey-interp bin/hey-interp libexec/hey/hey-interp].each do |retired|
    if File.exist?(File.join(ROOT, retired))
      failures << "#{retired}: retired hey-interp artifact still exists"
    else
      puts "ok #{retired}: absent"
    end
  end

  make_out, make_err, make_st = Open3.capture3(clean_env, 'make', '-n', 'all', chdir: ROOT)
  if !make_st.success?
    failures << "make -n all failed: #{make_err.strip}"
  elsif (make_out + make_err).include?('hey-interp')
    failures << 'make -n all still mentions hey-interp'
  else
    puts 'ok make all: zero hey-interp targets'
  end
end

abort("FAIL native compiler test drivers:\n  #{failures.join("\n  ")}") unless failures.empty?
puts 'PASS native compiler test drivers require the compiled pipeline product and reject hey-interp/--interpret'
