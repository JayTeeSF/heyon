#!/usr/bin/env ruby
# Prove the ledger driver measures both lanes and permits zero remaining bugs.
require 'fileutils'
require 'open3'
require 'tmpdir'

repository = File.expand_path('..', __dir__)
Dir.mktmpdir('hey-arith-driver-') do |temporary|
  FileUtils.mkdir_p(File.join(temporary, 'test/fixtures/conformance'))
  FileUtils.mkdir_p(File.join(temporary, 'bin'))
  driver = File.join(temporary, 'test/regression_arith_conformance.sh')
  FileUtils.cp(File.join(repository, 'test/regression_arith_conformance.sh'), driver)
  ledger = File.join(temporary, 'test/fixtures/conformance/arithmetic_ledger.tsv')
  rows = (1..60).map { |index| "WORKS\tdriver_case_#{index}\tnone\t42\t42\t42\t42\n" }
  File.write(ledger, rows.join)
  # The lanes the driver measures: bin/jayotee build (compiled) and bin/jayotee FILE (reference).
  compiler = File.join(temporary, 'bin/jayotee')
  File.write(compiler, <<~'SH')
    #!/usr/bin/env sh
    set -eu
    if [ "${1:-}" != build ]; then printf '42\n'; exit 0; fi
    shift
    output=''
    while [ "$#" -gt 0 ]; do
      if [ "$1" = -o ]; then
        shift
        output=$1
      fi
      shift
    done
    test -n "$output"
    cp bin/compiled-answer "$output"
    chmod +x "$output"
  SH
  File.chmod(0o755, compiler)
  answer = File.join(temporary, 'bin/compiled-answer')
  File.write(answer, "#!/usr/bin/env sh\nprintf '42\\n'\n")
  output, status = Open3.capture2e('sh', driver, chdir: temporary)
  unless status.success? && output.include?('rows=60 accounted=60 lane_divergence=0') && output.include?('compiled_lane=hey-build')
    raise "zero-divergence positive control failed: #{output}"
  end

  File.write(answer, "#!/usr/bin/env sh\nprintf '41\\n'\n")
  output, status = Open3.capture2e('sh', driver, chdir: temporary)
  unless !status.success? && output.include?('DRIFT driver_case_1:') && output.include?('DRIFT driver_case_60:')
    raise "wrong compiled answers were not rejected across the whole ledger: #{output}"
  end

  File.write(answer, "#!/usr/bin/env sh\nprintf '42\\n'\n")
  rows[0] = rows[0].sub('WORKS', 'LANE-DIVERGENCE')
  File.write(ledger, rows.join)
  output, status = Open3.capture2e('sh', driver, chdir: temporary)
  unless !status.success? && output.include?('MISLABELLED driver_case_1 (LANE-DIVERGENCE)')
    raise "an invented lane divergence was not rejected: #{output}"
  end

end
puts 'arith_driver_contract=PASS rows=60 zero_divergences=accepted wrong_compiled_output=rejected mislabeled_divergence=rejected'
