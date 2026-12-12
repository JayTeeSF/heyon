# Citation-checker fixtures

`tools/check_citations.jyt` is the instrument behind `test/gate_citation_ratchet.sh`. A checker that
stops seeing a rotted `path:line` produces a green ratchet that means nothing, and one that flags a
correct citation produces a baseline everyone learns to ignore. Both failures look like success.

So the gate VALIDATES THE INSTRUMENT before it trusts the baseline. Each file here pins exactly one
verdict against `target.txt`, whose five lines never change:

| fixture | expected | why it is in the set |
|---|---|---|
| `good.md` | no violation | A correct citation *with* a quoted token. If this ever reports a violation the checker is over-eager and the whole baseline is noise. |
| `blank_target.md` | `blank_target` | Cites `target.txt:3`, which is blank. This is the exact shape that sent a session to a blank line in `tools/hey_selfc.hey` — a citation that names nothing. CITATION-WITHDRAWN tools/hey_selfc.hey:1800: that citation was `tools/hey_selfc.hey:1800`. |
| `out_of_range.md` | `out_of_range` | Cites `target.txt:99`. `tools/hey_extern_annotate.hey` shrank from 221 lines to 8 and six citations kept pointing into the gap. |
| `missing_file.md` | `missing_file` | Cites a path that does not exist. |
| `token_mismatch.md` | `token_mismatch` | Cites a REAL, non-blank line and quotes something that is not on it. This is the only class that catches a citation which still resolves but no longer means what the prose says. |
| `prose_backtick.md` | no violation | A citation followed by ordinary prose in backticks, with no dash separator. Requiring the dash is what keeps the checker from reading `and` as a cited token — measured 2026-09-24, making the dash optional takes the tree from **4** token mismatches to **591**. If this fixture ever reports a violation, the separator rule has loosened. |

| `withdrawn_named.md` | `withdrawn` | `CITATION-WITHDRAWN <citation>: <reason>` names exactly the citation it buries, and buries it. |
| `withdrawn_second_rot.md` | `withdrawn` and `blank_target` | The same marker on a line that also carries a SECOND, rotted citation it does not name. The second one must still be seen. Until 2026-11-06 a marker buried its whole line, and 334 resolving citations went unchecked. |
| `withdrawn_unnamed.md` | `unnamed_marker` and `blank_target` | The old unscoped spelling. It names nothing, so it is a violation and buries nothing. |
| `not_a_citation.md` | `not_citation` | Expected diagnostic text (`file:line:col: error: ...`) marked NOT-A-CITATION: data, not a pointer, and spelled differently from a withdrawal. |

| `bare_new.md` | `bare` | A resolving citation with no quote. From 2026-11-06 the gate refuses a new one; `good.md` is the quoted form and must read `bare=0`. |
| `expect_line.hey` | `not_citation`, `bare=0`, `out_of_range=0` | A `path:N` inside a spec `expect stdout "..."` line of a `.hey` file. That text is program output by construction, and the harness (`heyc_parse_quoted`) rejects a trailing marker, so the checker does not count it. It cites `target.txt:99`, so a broken exemption reads `out_of_range=1`. |
| `expect_line_elsewhere.hey` | `bare` and `out_of_range` | The same text on a comment line of a `.hey` file: still a citation. Pins the exemption to expectation lines only. |
| `expect_line_md.md` | `bare` and `out_of_range` | An expect-shaped line in a `.md` file: still a citation. Pins the exemption to `.hey` files only. |

`tools/check_citations.jyt` skips `test/fixtures/citations/` when it sweeps the tree, so these
deliberately-broken citations never enter the baseline. The gate points the checker at this
directory explicitly.

## Proving a fixture can fail

A fixture that cannot fail pins nothing. Checked 2026-09-24 by breaking `tools/check_citations.jyt`
and confirming the gate goes RED both ways, not merely that it is green:

    blank_target.md   with `if segment.all? { |l| l.strip.empty? }` neutered to `if false && ...`
                      -> citation_ratchet=FAIL instrument self-test:
                         blank_target expected blank_target=1, got blank_target=0

    prose_backtick.md with the dash in TOKEN_AFTER made optional
                      -> citation_ratchet=FAIL instrument self-test:
                         prose_backtick expected ok=1, got ok=0
                         (and the tree-wide token_mismatch count goes 4 -> 591)

Both directions matter. The first is a checker that has gone BLIND, which makes the ratchet green
forever; the second is a checker that has gone GREEDY, which makes the baseline noise everyone
regenerates without reading. Do the same for anything added here. "It passes" is not evidence.

## relocate/

Fixtures for `tools/check_citations.jyt --relocate`, run by `test/check_citation_relocate.rb` on a scratch Git tree:
`cited.base.txt` is the cited file as committed and `cited.moved.txt` the same file after an edit moved its lines.
`moved_unique.md` must become `moved_unique.expected.md`; `ambiguous.md` (the quote is on two lines), `gone.md`
(on none) and `unchanged.md` must stay byte-identical; `range.md` is refused without `--base` and becomes
`range.expected.md` with it. `report.expected.tsv` and `report_base.expected.tsv` are the exact reports.
