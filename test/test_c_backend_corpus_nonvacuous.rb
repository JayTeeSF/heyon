#!/usr/bin/env ruby
# The selected programs are requirements, not optional samples. Force the
# real gate down the missing LLVM route without invoking a compiler or linker.
require 'minitest/autorun'
require 'tmpdir'
require 'fileutils'
require 'open3'
require 'rbconfig'

class CorpusNonvacuousTest < Minitest::Test
  ROOT = File.expand_path('..',__dir__)
  def test_explicitly_requested_llvm_failure_is_a_gate_failure
    Dir.mktmpdir('corpus-nonvacuous-') do |dir|
      toolchain = File.join(dir, 'toolchain')
      File.write(toolchain, "#!/bin/sh\nif [ \"$1\" = toolchain ]; then echo '{\"family\":\"aarch64\"}'; exit 0; fi\nexit 2\n")
      File.chmod(0755,toolchain)
      pipeline = File.join(dir,'pipeline')
      File.write(pipeline,"#!/bin/sh\necho 'intentional typed HIR refusal' >&2\nexit 70\n")
      File.chmod(0755,pipeline)
      out = File.join(dir,'out')
      stdout,stderr,status = Open3.capture3({'PIPELINE'=>pipeline,'TOOLCHAIN'=>toolchain,'OUT'=>out,'JOBS'=>'1'},
        RbConfig.ruby,File.join(ROOT,'test/gate_c_backend_corpus.rb'),'a1',chdir:ROOT)
      refute status.success?, "vacuous PASS was allowed: #{stdout} #{stderr}"
      assert_includes stdout+stderr, 'a1'
      assert_match(/intentional typed HIR refusal/,stdout+stderr)
    end
  end
end

# Compile/link stand-ins isolate the gate's own result logic. Native programs
# really run under a shortened timeout; this does not assert compiler behavior.
class CorpusExecutionEvidenceTest < Minitest::Test
  ROOT = File.expand_path('..',__dir__)
  def gate(mode, labels)
    Dir.mktmpdir('corpus-evidence-') do |dir|
      tools=dir+'/tools';FileUtils.mkdir_p(tools)
      timeout=ENV.fetch('PATH').split(File::PATH_SEPARATOR).map{|p|File.join(p,'timeout')}.find{|p|File.executable?(p)&&!File.directory?(p)}
      raise 'real timeout required' unless timeout
      scripts={
        'timeout'=>"#!/bin/sh\nshift\nexec '#{timeout}' 1 \"$@\"\n",
        'pipeline'=>"#!/bin/sh\ncase \"$2\" in */a2.jyt) if [ \"$CORPUS_TEST_MODE\" = mixed ]; then echo 'intentional requested-program refusal' >&2; exit 70; fi ;; esac\nexit 0\n",
        'clang'=>"#!/bin/sh\nexit 0\n",
        'toolchain'=><<~'SH'
          #!/bin/sh
          if [ "$1" = toolchain ]; then echo '{"family":"aarch64"}'; exit 0; fi
          out=''
          while [ "$#" -gt 0 ]; do
            if [ "$1" = -o ]; then shift; out=$1; fi
            shift
          done
          test -n "$out" || exit 2
          printf '#!/bin/sh\necho fixture\n' > "$out"
          if [ "$CORPUS_TEST_MODE" != no-stats ]; then
            cat >> "$out" <<'PROGRAM'
          printf 'JYT_ALLOC_STATS {"boxes_live":0}\n' >&2
          PROGRAM
          fi
          case "$CORPUS_TEST_MODE" in
            timeout) printf 'sleep 3\n' >> "$out" ;;
            signal) printf 'kill -TERM $$\n' >> "$out" ;;
            signal-kill) printf 'kill -KILL $$\n' >> "$out" ;;
          esac
          chmod +x "$out"
        SH
      }
      scripts.each{|name,body|File.write(tools+'/'+name,body);File.chmod(0755,tools+'/'+name)}
      env={'PIPELINE'=>tools+'/pipeline','TOOLCHAIN'=>tools+'/toolchain','OUT'=>dir+'/out',
        'PATH'=>tools+File::PATH_SEPARATOR+ENV.fetch('PATH'),'JOBS'=>'1','CORPUS_TEST_MODE'=>mode}
      stdout,stderr,status=Open3.capture3(env,RbConfig.ruby,ROOT+'/test/gate_c_backend_corpus.rb',*labels,chdir:ROOT)
      [stdout,stderr,status]
    end
  end

  def test_one_good_program_does_not_hide_a_requested_refusal
    o,e,s=gate('mixed',%w[a1 a2])
    refute s.success?,o+e
    assert_includes o+e,'a2'
    assert_includes o+e,'intentional requested-program refusal'
  end

  def test_two_timed_out_binaries_do_not_establish_parity
    o,e,s=gate('timeout',['a1'])
    refute s.success?,o+e
    assert_match(/timed out|timeout/,o+e)
  end

  def test_two_missing_counter_reports_do_not_establish_parity
    o,e,s=gate('no-stats',['a1'])
    refute s.success?,o+e
    assert_match(/allocation counters missing/,o+e)
  end

  def test_signal_is_not_parity
    o,e,s=gate('signal',['a1'])
    refute s.success?,o+e
  end

  def test_sigkill_exit_137_is_not_parity
    o,e,s=gate('signal-kill',['a1'])
    refute s.success?,o+e
    assert_match(/killed|terminated|signal/,o+e)
  end

  def test_ordinary_matching_outputs_and_counters_still_pass
    o,e,s=gate('normal',['a1'])
    assert s.success?,o+e
    assert_includes o,'c backend corpus PASS: 1 of 1'
  end
end
