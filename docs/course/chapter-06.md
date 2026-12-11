# Chapter 6 — The Front End: Parsing

From here through Chapter 10 we open the hood. Each chapter explains
one pipeline stage conceptually, then lands on the actual source file,
with real function signatures, so you can start reading (and changing)
the compiler.

## Lexing and parsing, classically

Textbooks split a language front end in two. A **tokenizer** (or
**lexer**) groups raw characters into **tokens** — the "words" of the
language: identifiers, numbers, string literals, punctuation. A
**parser** then groups tokens into structure according to the
**grammar** — the rules saying which sequences are well-formed — and
builds a tree-shaped description of the program (traditionally an
**AST**, abstract syntax tree).

## How Jayotee organizes the same work

Jayotee's syntax is *line-oriented* (Chapter 3: one statement per line,
blocks closed by `end`, with bracket continuation as the one
exception — a statement continues across lines while a `(`, `[`, or
`{` it opened is unclosed). The parser leans into that: instead of a
separate token stream, it works line by line — normalizing each line,
classifying it as a statement, and folding block structure by tracking
`fn`/`if`/`while`/…/`end` nesting. Statement assembly joins
bracket-continued physical lines back into one logical statement by
tracking open delimiters, so an unclosed delimiter is a precise parse
error naming the line where it opened. The classical lexer's job
survives as *normalization passes* (handling string quoting,
multi-line text forms) plus per-line scanning inside statement
classification. The
output plays the AST's role: a structured **program graph** of forms
(functions, actors, the program block) with their bodies, plus every
import resolved.

```mermaid
flowchart LR
    T[".jyt text"] --> N["normalize lines<br/>(strings, heredocs)"]
    N --> S["classify statements<br/>+ fold blocks by end"]
    S --> I["resolve imports,<br/>parse imported modules"]
    I --> G["program graph<br/>(forms + bodies)"]
    G --> C["parse cache<br/>(reused next compile)"]
```

Two practical features round out the front end:

- **Import resolution is part of parsing.** `import 'stdlib:Text'`
  makes the parser locate, parse, and merge that module (and its
  imports, recursively) into one self-contained program graph — so
  every later stage sees the whole program at once. Resolution
  enforces canonical casing: `'stdlib:text'` is rejected with a
  casing-mismatch error on every platform, so a program cannot
  compile on a case-insensitive filesystem and break on a
  case-sensitive one.
- **Parse caching.** Parsing is pure (same text → same graph), so
  results are cached on disk keyed by content; unchanged files are
  never re-parsed. The cache format carries a schema version so a
  parser change can invalidate stale entries wholesale.

## Where it lives: `stdlib/HeyParser.hey`

One module, ~1,800 lines. Its public face (from the `module` block at
the bottom of the file):

```jayotee
module HeyParser
  fn statement(source, line_no, text)      # classify one line
  fn parse_text(source, text)              # whole-program parse of a string
  fn cache_path(path, cache_root)          # where a file's cache entry lives
  fn parse_file_cached(path, cache_root)   # parse with the on-disk cache
  fn parse_file_uncached(path)
  fn parse_file(path)
end
```

Internally, the interesting entry points (signatures verbatim, with
line numbers as of this writing):

| Function | Role |
|---|---|
| `hey_parser_normalize_line_value(line)` (l. 703) | per-line normalization |
| `hey_parser_normalize_heredoc_text_value(source_text)` (l. 835) | multi-line text forms |
| `hey_parser_statement_value(source, line_no, text)` (l. 1070) | statement classification |
| `hey_parser_parse_body_value(source, lines, idx, stop_on_else, body, unsupported)` (l. 1213) | block folding |
| `hey_parser_resolve_import_value(source, import_path)` (l. 378) | import path resolution |
| `hey_parser_parse_module_forms_value(...)` (l. 1557) | parsing an imported module |
| `hey_parser_parse_text_value(source, text)` (l. 1634) | top-level driver |
| `hey_parser_parse_file_cached_state_value(path, cache_root, loading)` (l. 1486) | cache orchestration |

Note the naming convention you will now see everywhere: internal
helpers are prefixed with their stage (`hey_parser_...`) and suffixed
`_value` when they return a data structure; the `module` block at the
bottom exports the short public names.

## Discussion questions

1. Line-oriented syntax simplified Jayotee's front end (no freeform
   token stream). What syntax *features* does a language give up by
   making newlines significant?
2. Import resolution during parsing means later stages see one merged
   program. Name one analysis this makes easier and one cost it
   imposes (hint: how big is the thing being re-analyzed?). How does
   the parse cache change that trade?
3. Why must a parse cache key include a schema version, not just the
   source file's content hash?
