# Typed MIR item rows for a source program, read from JytMir.parse_text_typed (never the MIR text). One row per
# function item: [target, parameter kinds, result kind, parameter semantic types, local name:representation].
# MirItemRows.new(label, tmp_prefix).items(source, name); #route(name) is its HIR route; #fail(message) aborts
# with the label and evidence dir.
require 'open3'
require 'tmpdir'
require 'fileutils'

class MirItemRows
  attr_reader :out

  def initialize(label, tmp_prefix)
    @label = label
    @routes = {}
    root = File.expand_path("../..", __dir__)
    # The phases run on the interpreter (HEY_RUN); a caller's HEYC is never read (stage 0 is deleted).
    heyc = ENV.fetch('HEY_RUN', root + '/build/jayotee')
    out = ENV.fetch('OUT') { Dir.mktmpdir(tmp_prefix) }
    @out = out
    FileUtils.mkdir_p(out)
    env = ENV.to_h.select { |key, _| key.start_with?('HEY_') }.transform_values { nil }
    env.merge!('JYT_ROOT' => root, 'JYT_STDLIB_PATH' => root + '/stdlib',
               'JYT_CACHE_HOME' => out + '/cache', 'JYT_COMPILER_BUILD_DIR' => out + '/compiler-cache')
    probe = out + '/probe.jyt'
    File.write(probe, <<~'HEY')
      import 'stdlib:Cli'
      import 'stdlib:JytProgramResolution'
      import 'stdlib:JytHir'
      import 'stdlib:JytMir'
      import 'stdlib:Files'
      import 'stdlib:Text'

      program
        let args = Cli.args()
        if args[0] == 'resolve'
          JytProgramResolution.run_admitted(args[1], args[2], args[2] + '.admitted.json')
        elsif args[0] == 'hir'
          JytHir.emit_file_to_path(args[1], args[2], args[3])
        elsif args[0] == 'mir'
          JytMir.lower_file_to_path(args[1], args[2])
        else
          # One row per function item: definition target, parameter kinds, result kind, boxed binding count.
          let parsed = JytMir.parse_text_typed(Files.read_text(args[1]))
          if !parsed.ok
            says 'PARSE-FAILED ' + parsed.error
          else
            for item in parsed.module.items
              if item.function
                # Each parameter binding's semantic type (MIR's decoded `; semantic` fact), or Value when it has none.
                let semantic = []
                for stmt in item.body
                  if stmt.kind == 'binding' and has?(stmt, 'parameter') and stmt.parameter
                    if has?(stmt, 'semantic_type')
                      set semantic = push(semantic, stmt.semantic_type + '')
                    else
                      set semantic = push(semantic, 'Value')
                    end
                  end
                end
                let locals = []
                for stmt in item.body
                  if stmt.kind == 'local' and has?(stmt, 'representation')
                    set locals = push(locals, stmt.name + ':' + stmt.representation)
                  end
                end
                says 'item' + "\t" + item.target + "\t" + Text.join(item.parameters, ',') + "\t" + item.return_kind + "\t" + Text.join(semantic, ',') + "\t" + Text.join(locals, ',')
              end
            end
          end
        end
      end
    HEY

    @items = lambda do |source, name|
      steps = [['resolve', source, out + "/#{name}.resolution"], ['hir', source, out + "/#{name}.hir", out + "/#{name}.resolution"],
               ['mir', out + "/#{name}.hir", out + "/#{name}.mir"], ['facts', out + "/#{name}.mir"]]
      stdout = ''
      steps.each do |step|
        stdout, stderr, status = Open3.capture3(env, heyc, probe, *step, chdir: root)
        File.write(out + "/#{name}-#{step[0]}.log", stdout + stderr)
        @routes[name] = (stdout + stderr)[/selfhost_hir_route=(\S+)/, 1] if step[0] == 'hir'
        fail("#{step[0]} failed for #{name}: #{stdout}#{stderr}") unless status.success?
      end
      fail("typed MIR parse failed for #{name}: #{stdout}") if stdout.include?('PARSE-FAILED')
      stdout.lines.grep(/\Aitem\t/).map { |line| line.chomp.split("\t", 6)[1..] }
    end
  end

  def items(source, name)
    @items.call(source, name)
  end

  # The HIR route the program took (admitted-tree, or legacy-parser when the admitted route refused it).
  def route(name)
    @routes[name]
  end

  def fail(message)
    abort "#{@label} FAIL: #{message} (evidence #{@out})"
  end
end
