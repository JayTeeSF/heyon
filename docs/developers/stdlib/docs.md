# Documentation publishing

`stdlib:Docs` renders the maintained Markdown catalog, and `jayotee docs publish` publishes the curated public site.

## Publish the public site

From the JAyoTee source checkout:

```sh
./bin/jayotee docs publish
```

The default destination is:

```text
${JYT_DOCS_OUT:-$HOME/jayotee_docs}
```

Choose another output for review:

```sh
./bin/jayotee docs publish \
  --out build/jayotee-docs-preview \
  --theme reference \
  --layout sidebar \
  --jobs 4
```

The command renders into a sibling staging directory, validates the complete catalog, writes canonical URLs plus sitemap/publication receipts, and atomically replaces the destination. Stale pages from an older catalog are removed by the swap rather than left online.

## Public catalog

`docs/public-docs.tsv` is the publication authority. It records audience, navigation section, source path, and public label. Agent handoffs, campaign logs, release archaeology, and volatile platform-promotion pages remain in the repository but are not part of `jayotee.org/docs`.

`docs/publication-status.tsv` owns the optional site-wide implementation notice. Language pages describe the settled frontend contract; publication status reports availability without rewriting those pages.

## Low-level renderer

Maintainers may render another audience locally:

```sh
./bin/jayotee doc-site --source . --out build/developer-docs --kind developers
./bin/jayotee doc-site --source . --out build/human-docs --kind humans
./bin/jayotee doc-site --source . --out build/agent-docs --kind agents
./bin/jayotee doc-site --source . --out build/all-docs --kind all
```

`public` is the only kind intended for the website. The other kinds are review/debug views and do not replace the curated publication command.

## Markdown surface

Pages are rendered by [`stdlib:Markdown`](#stdlibmarkdown-markdown-as-a-library), so the site reads the same
Markdown as `Markdown.to_html`. The site adds:

- a heading `id` on every heading, and a `#` section link at its end;
- `.md` links rewritten to the page's site address, and written as plain text when the target is outside the
  selected catalog; and
- every table wrapped in `<div class="docs-table-wrap">`, so a wide table scrolls on its own.

## Programmatic use

```jayotee
import 'stdlib:Docs'

says Docs.kinds()
says Docs.pages_for('.', 'public')
says Docs.render_markdown('# Hello')
```

Use the command for publication so validation and atomic replacement cannot be skipped accidentally.

## `stdlib:Markdown`: Markdown as a library

`stdlib:Markdown` works on Markdown text and Markdown files without the documentation site around them.

```jayotee
import 'stdlib:Markdown'

write 'GETTING_STARTED.html', Markdown.to_html(read('GETTING_STARTED.md')), 'w'
```

| Call | Answer |
|---|---|
| `Markdown.to_html(text)` | the HTML for a Markdown text, as a String |
| `Markdown.to_html_with(text, options)` | the same, with a link callable and heading ids |
| `Markdown.links(text)` | every `](target)` target in a text, in order |
| `Markdown.files(root)` | the `.md` files under a directory, hidden directories skipped |
| `Markdown.link_issues(root)` | `'file -> target'` for every relative `.md` link whose file is missing |
| `Markdown.check(root)` | `{kind: 'markdown_check', ok, issues}` over `Markdown.link_issues(root)` |

### `Markdown.to_html(text)`

Every text is valid Markdown, so `to_html` always answers a String and never a Result. The answer is a sequence of
block elements, each ended by a line end; an empty text gives `''`. It is pure string work: no file, clock, process
or environment is read, so the same text gives the same HTML on every target. The output is a fragment. A text
that needs a whole page writes its own `<!doctype html>`, `<head>` and `<style>` as raw HTML.

It follows [CommonMark](https://spec.commonmark.org/) for the constructs it supports, and
[GFM](https://github.github.com/gfm/#tables-extension-) for tables:

- ATX headings (`# ` to `###### `, optional closing `#`) and setext headings (`===` or `---` under the text);
- paragraphs, soft line breaks (a line end stays a line end), and hard line breaks (two trailing spaces, or a
  backslash, before the line end give `<br />`);
- emphasis and strong emphasis with `*` and `_`, by the CommonMark delimiter rules (`snake_case_name` stays text);
- code spans with any number of backticks;
- fenced code with backticks or tildes; the first word of the info string becomes `class="language-WORD"`;
- indented code (four columns);
- block quotes, nested, with lazy continuation lines;
- bullet lists (`-`, `+`, `*`) and ordered lists (`1.`, `1)`), nested, tight (`<li>text</li>`) and loose
  (`<li><p>text</p></li>`), with `start="N"` when an ordered list does not start at 1;
- links `[text](destination "title")` and images `![alt](source "title")`, with `<destination in angle brackets>`;
- reference links `[text][label]`, `[label][]` and `[label]`, defined anywhere by `[label]: destination "title"`
  on one line;
- autolinks `<https://example.test>` and `<name@example.test>`;
- thematic breaks (`***`, `---`, `___`);
- pipe tables with a delimiter row and column alignment (`:--`, `:-:`, `--:` give `align="left|center|right"`);
  `\|` writes a pipe inside a cell;
- raw HTML: blocks (the seven CommonMark start conditions, so `<div>`, `<table>`, `<svg>`, `<style>`, comments
  and declarations pass through as written) and inline tags;
- backslash escapes of ASCII punctuation; `&`, `<`, `>` and `"` in text are written `&amp;`, `&lt;`, `&gt;` and
  `&quot;`.

Where it differs from CommonMark, on purpose:

- An entity reference (`&copy;`, `&#169;`, `&#xA9;`) is copied to the output as written instead of being replaced
  by its character; a browser shows the same thing. Names are not checked against the HTML entity table.
- Only ASCII whitespace and ASCII punctuation count when deciding whether `*` or `_` opens or closes emphasis, and
  reference labels are matched after ASCII lower-casing. Non-ASCII text is otherwise copied unchanged.
- In a link destination a space is written `%20`; other bytes are not percent-encoded. A backslash before an `&`
  that starts an entity reference does not stop the reference.
- A link reference definition is one line. A title on the following line is not part of it.
- A lazy continuation line is recognized after paragraph text of the block quote or list item itself. After
  indented code inside the container it is read as a continuation where CommonMark starts a new paragraph.
- A tab after a list marker or a `>` is counted from the marker, not from the start of the line.
- An HTML block that starts with `<pre>`, `<script>`, `<style>` or `<textarea>` ends at the closing tag of that
  same element.
- Headings have no `id` unless `Markdown.to_html_with` asks for them.

Not supported: strikethrough, task-list checkboxes, bare-URL autolinks, footnotes and other extensions.

### `Markdown.to_html_with(text, options)`

`Markdown.to_html` with options. Each is optional, and `Markdown.to_html_with(text, {})` is `Markdown.to_html(text)`.

| Option | Effect |
|---|---|
| `link` | a callable given the destination of every inline and reference link, with backslash escapes resolved; it answers the href to write, or `nil` to write the link's text without a link. Images, autolinks and raw HTML are not given to it. |
| `heading_ids` | `true` gives every heading `id="SLUG"`: the heading's source text with ASCII letters lower-cased, digits kept, each run of other bytes written as one `-`, and no `-` at either end. `# Hello, World!` gets `id="hello-world"`. Two headings with the same text get the same id. |

```jayotee
import 'stdlib:Markdown'
import 'stdlib:Text'

fn site_link(destination)
  if destination == 'draft.md'
    return nil
  end
  return Text.replace(destination, '.md', '.html')
end

says Markdown.to_html_with(read('README.md'), {link: site_link, heading_ids: true})
```

`Docs.render_markdown` is `Markdown.to_html_with` with the site's link rewriting and heading ids, followed by the
site's section links and table wrappers.
