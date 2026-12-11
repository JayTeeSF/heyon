# Evaluate source in the REPL

`stdlib:Eval` turns reflected source back into live definitions inside interactive `jayotee` (`jayotee` / `jayotee -i`). It reuses the ordinary REPL parser and evaluator; it is not a second language implementation.

```jayotee
import 'std:Reflection'
import 'std:Eval'

fn greet(name)
  return "hello, #{name}"
end

let copy = eval(greet.source())
says copy('Jay')
says copy.source_location().path
```

Expected output includes:

```text
hello, Jay
<eval>
```

## API

- `eval(source)` and `Eval.callable(source)` install one function or worker declaration and return its callable.
- `Eval.expression(source)` evaluates one expression in an isolated binding environment.
- `Eval.into_session(source)` installs a function, worker, actor, or module declaration and returns `true`.
- `Eval.available?()` is `true` in interactive `jayotee` and `false` in precompiled applications.

Evaluated declarations own source metadata with path `<eval>` and line `1`, so reflection remains truthful. The declaration is installed in the current REPL session; evaluating a declaration with an existing name replaces that session definition.

## Capability boundary

Evaluated source cannot contain `import` statements. Import safe dependencies before evaluation. Evaluated expressions and callables run with filesystem, process, network, native-extension, package, environment, archive, and direct I/O builtins denied. This is a capability boundary for interactive tooling, not a hostile-code sandbox. Resource quotas and a portable interpreted automation profile remain future work.

## Native applications

Precompiled applications do not embed the compiler or REPL evaluator. They may import `stdlib:Eval` and inspect `Eval.available?()`, but calling runtime evaluation reports a clear unsupported-runtime error. Native iOS/Android applications therefore do not download or execute new native code.
