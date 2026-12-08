# Changelog

## 1.5.0 (2026-12-08)

Malformed UTF-8 is an error now, PyYAML's dialect compares keys as
Python's `==` does, and the emitter can hand over its output after each
document. Ten fixes to YAML 1.2 parsing, most found by fuzzing, make input
that YAML 1.2, libyaml and libfyaml refuse an error (`[>=1.0]` among it:
quote it), or read it right; two make go-yaml v2's dialect key as go-yaml
v2 does; and 28 to `oyl_upgrade`, found in review and by fuzzing it, make
it report what it missed, keep the keys it dropped, and take time in
proportion to the file. Parsing long literal and quoted scalars is about
20% slower, the cost of the UTF-8 check. Programs built against 1.0 keep
compiling and working: the API only grows (`oyl_emitter_take`,
`OYL_FIX_BREAK`), and the ABI is unchanged (`liboyl.so.1`).

### Added

- **`OYL_FIX_BREAK`: `oyl_upgrade` reports NEL, LS and PS.** U+0085,
  U+2028 and U+2029 are line breaks to PyYAML and go-yaml v2 (libyaml
  reads them so everywhere), and characters to YAML 1.2. In a scalar they
  fold or are kept as a line break is, so `"m\u0085n"` is `m n` to PyYAML
  and keeps its NEL in YAML 1.2; in a comment one ends the comment, and
  the rest of the line is read as data. No text reads alike in both, so
  each is reported (not fixed), the scalar holding it is left, and a
  pair holding one isn't commented out. Found in review.
- **`oyl_emitter_take`: the output handed over between documents.** The
  emitter kept a stream's whole output until the end; a program can now
  take it after each document and write it out, so a stream of many
  documents is held one document at a time. The output is the same,
  byte for byte, taken or not. Inside a document it is `OYL_ERR_EMIT`,
  and the emitter goes on. The piece points into the emitter's buffer,
  valid until the next call on it: no copy, nothing to free.

### Changed

- **Malformed UTF-8 is refused.** Oyl took any byte of 0x80 or more as
  text, so a file saved as Latin-1 parsed, and its strings came out as
  bytes that aren't UTF-8. It is an error now, wherever it is, at the
  exact byte, as in PyYAML and libfyaml. So are a C1 control but NEL,
  U+FFFE and U+FFFF outside a quoted scalar; inside one they stay, as YAML
  1.2 requires for JSON's sake. The error comes when the parser reaches
  the byte: the documents before it are delivered, and an earlier syntax
  error stands.

  This is one pass over the input at the first `oyl_parse_next`, by the
  table lookup of Keiser and Lemire, with AVX2 or SSE4.2 chosen at load,
  and no memory. On ASCII it costs up to 5% on structured input, 7% on
  long plain scalars, and about 20% on long literal and quoted ones, which
  Oyl reads at about 2.5 GB/s, where a second pass over the input weighs
  most. On text that is mostly non-ASCII, which Oyl reads several times
  faster, it costs 5 to 30% with AVX2 and about twice that with SSE4.2,
  and on one very long non-ASCII scalar 56% and 100%. Without either, ARM
  included, each character is decoded: the same on ASCII, about 50 to 130%
  on non-ASCII text. The emitter still writes invalid UTF-8 as it is
  given, which Oyl now refuses to read back.

- **PyYAML's keys are Python's.** With `oyl_dialect_yaml11()` (PyYAML's
  types), keys are now equal as Python's `==` has them: `on`, `1` and `1.0`
  are one key, so are `0.0` and `off`, and a timestamp is its instant, so
  `2001-01-01T00:00:00Z` and `2000-12-31 19:00:00 -5` are one, though a
  date and a datetime without a zone stay apart, as in Python. Trees,
  merges and `oyl_node_get_value` follow it: the int 1 finds `on`. It was a
  documented exception; PyYAML reads `{on: a, 1: b}` as `{True: 'b'}`, and
  Oyl gave two keys. An int beyond 64 bits still compares by its text.

  `oyl_upgrade` takes the same keys for PyYAML's. `on: a` and `1: b`, one
  key to PyYAML, became `"on": a`, two keys; and `0.0: a` with `false: b`,
  where nothing is rewritten, read as one key in PyYAML and two in YAML
  1.2, unreported. Both are left and reported now, as a key set twice is.
  Codex found it in review.

### Fixed

- **`oyl_upgrade` compares ints beyond 64 bits by their value.** They are
  text to Oyl, and the upgrade compared that text, so to it every reader
  read `02000000000000000000000` alike, though it is 2^64 in octal to
  PyYAML and 2000000000000000000000 in decimal to YAML 1.2: the file came
  back unchanged, with nothing reported. Each reader's reading is now its
  value, worked out in time linear in the text (a base 60 one up to 1,024
  bytes), and the file becomes `0x10000000000000000`. One with no spelling
  every reader reads alike, a negative octal one, is reported. A key
  written twice so, `0x1_0000_0000_0000_0000` and `0x10000000000000000`,
  one key to PyYAML, stays one when both become one text; the upgrade's
  check of its output first counted such keys by their text, as trees
  compare them, and refused the file. Found in review and by
  ClusterFuzzLite.
- **`oyl_upgrade` writes no sign before `0x` or `0o`.** Oyl's Core reads
  `-0x1F` as -31, as PyYAML and go-yaml v2 do, but YAML 1.2.2's Core reads
  a string there, so the file was left as it was. Such an int is written
  in decimal now (`-31`), or without its `+` (`0x1F`), and before a zero
  without its `-` (`0x0`). Found in review and by ClusterFuzzLite.
- **`oyl_upgrade` keeps timestamps handed over as text apart.** Under
  `OYL_UPGRADE_TIMESTAMPS_TEXT` a reader hands a program a timestamp as
  its text, so `2001-1-1 1:01:01` and `2001-1-1<tab>1:01:01` are two keys
  to it, though Python's datetimes, and Oyl's trees with PyYAML's schema,
  make them one. The upgrade's check of its output compared such keys
  through the trees and refused a correct file with a merge; it compares
  their text now. With the reader unknown, a key that a later `<<` brings
  again, one key only to go-yaml v2 (`2001-01-01` and `"2001-01-01"`), is
  reported as go-yaml v2's merge overriding it, as one written alike is;
  with timestamps as text the file was refused. Found by ClusterFuzzLite
  and testing.
- **`oyl_upgrade` reports plain text in flow that libyaml reads
  otherwise.** In a flow collection libyaml takes a `?` or `:` starting a
  token as an indicator whatever follows, so `[?yes]` is `[{True: None}]`
  to PyYAML and go-yaml v2 and `["?yes"]` to YAML 1.2; and go-yaml v2's
  scanner ends plain text at a `:` only before a blank, so `{a: 1, on:}`
  has the key `on:` to it. Oyl reads these as YAML 1.2 does, so the
  upgrade rewrote `on` to `"on"`, a key go-yaml v2 then read otherwise.
  Each is left and reported now. Found in review.
- **`oyl_upgrade` no longer skips its checks when merges are costly.** Past
  the tree's bound on working out merges, a key lookup answered "not found"
  and the key counts were skipped, by the upgrade and by its own check of
  the output. So a 32 KB file whose merges spent the bound came back OK
  with a key PyYAML read as `{True: 2}` turned into `{True: 1, 'on': 2}`,
  and a key go-yaml v2's merge overrides could go unreported. Such merges
  are now `OYL_ERR_LIMIT`, as they are for a tree. Found in review.
- **`oyl_upgrade` takes time in proportion to the file.** Five shapes took
  time as the square of their size: keys written before a `<<` that merges
  them (each looked up by rebuilding the merged mapping), more than eight
  `<<` in a mapping, many mappings merging one anchor, a rewritten key in
  an anchor merged into many mappings, and many documents. 255 KB took 10
  seconds; each is now linear, or past a bound that grows with the
  document `OYL_ERR_LIMIT`. Found in review.
- **`oyl_upgrade` checks again a mapping whose merged key a later one left.**
  A rewrite undone in a later mapping, as it would make two keys one there,
  gave the key its old reading in an earlier mapping merging it too, which
  wasn't looked at again. Small files were refused as "a bug in
  oyl_upgrade" (`b: &b {n: 1}`, `m: {<<: *b, n: 2}`, `k: {<<: *b, no: 3}`)
  that upgraded with `k` first; past the merge bound, the key count changed
  without a word. Found in review.
- **The eager parser delivers a document that a `---` ends, though the next
  one fails.** With a schema, merges or alias resolution, documents are
  parsed one at a time, and a document ended by the next one's `---` was
  ended in the same step that read the next one. So in `a: 1`, `---`,
  `b: [c, \x80]` the error came before the first document's end: it stopped
  at the end of its mapping, and a tree of it was lost. The header promises
  that what is before an error is delivered. The incremental parser always
  delivered it.
- **`oyl_upgrade` could lose a key without a word.** A rewrite that would
  make two keys equal was left alone only if both were written in one
  mapping. So `on: a` with `<<: {"on": b}`, read as PyYAML's, became
  `"on": a`, and `b` was gone for every reader; likewise keys in two merges,
  or a key after the `<<` in go-yaml v2's. And -0.0 was taken for another key
  than 0.0, so `-.0: a` and `.0: b`, two keys to PyYAML, became one. All are
  left and reported now. Fuzzing found it. In 1.4.0.
- **`oyl_upgrade` leaves a key set twice as it is.** `1: a` and `0b1: b` are
  one key to PyYAML, which reads `{1: b}`; rewriting the second made it
  `{1: a, "0b1": b}`, changing what key 1 holds. It's a mistake in the file, so
  the keys stay and the report says so. The same goes for `on: 1` and `y: 2`
  with no reader named, as go-yaml v2 has them as one; naming the reader
  rewrites them. Its check of the output now also compares each mapping's
  number of keys, for each reader of the source.
- **The depth limit counts a flow pair's mapping.** `[a: [b: c]]` is four
  levels deep, a sequence and a single-pair mapping twice over, but
  `oyl_parser_set_max_depth(p, 2)` let it through, as it let `[? a]` through
  at 1: the pair's mapping went uncounted unless the parser took its other
  path, as it does for a quoted key after `?`. So nesting could reach twice
  the limit: 512 levels at the default of 256. Every level counts now.
  Fuzzing found it through `oyl_upgrade`, whose output, with a key quoted,
  then broke a limit its input had kept. In 1.4.0.
- **A flow collection key's `:` is on its line.** In a block mapping,
  `a: 1\n{}\n: 2` read as `{a: 1, {}: 2}`, though an implicit key lies on
  one line with its `:`, and libyaml, PyYAML and YAML 1.2 reject it, as Oyl
  did a scalar or alias there. It's an error now ("could not find expected
  ':' after mapping key"). Fuzzing found it through `oyl_upgrade`: with
  go-yaml v2's merge, commenting out the pair before such a key left `{}`
  outside any mapping, and its check refused the output. In 1.4.0, and
  every release before it.
- **A comment doesn't hide a flow sequence key's line break.** `[ a # c\n
  : b]` and `[ a\n#\n : b]` read as `[{a: b}]`, though without the comment
  `[ a\n : b]` is an error ("implicit key must be on a single line"), as
  it is to libyaml and PyYAML. The scanner looked back from the `:` over
  blanks and line breaks only; it now looks past comments too. On a longer
  file the two parse paths, with merge keys and without, read it apart,
  which is how fuzzing found it. In every release.
- **A plain key ends before an empty line and its `:`.** `{a\n\n:}` read as
  `{"a\n": null}`, not `{a: null}`: the scalar ended at a `:` starting a
  later line when a blank followed it, not when a flow indicator did, so
  the empty line's line break, folded in to join a next line, stayed. With
  one line break the folded space was trimmed, so `{a\n:}` was right.
  Fuzzing found it through `oyl_upgrade`, whose check took `!!null .`
  there for an error. In every release.
- **A flow collection key with `!<` in it, or a verbatim tag after it,
  parses without merge keys too.** `[[a !<]:b>]` is `[{[a !<]: b>}]`, but
  without merge keys Oyl refused it ("expected ',' or ']' in flow
  sequence"). Before parsing a flow collection, the parser looks ahead for
  a `:` after its closing bracket, and skips a verbatim tag whole on the
  way, since one may hold brackets. It took a `!<` after any blank for one,
  though in `[a !<]` it ends the plain scalar `a !<`, so it skipped the
  `]:` too. And it didn't see a tag right after a key's `:`, as in
  `[[a]:!<b]> c]: d`, so it counted the bracket in it. Now a `!<` is a tag
  where a quote would open a quoted scalar; where telling needs the
  scanner, as after an anchor, the parser takes its other path, as it does
  with merge keys. Fuzzing found it. From 1.0.0.
- **`oyl_upgrade` keeps a flow key in quotes where plain text would take
  in its `:`.** In `[!!bool "Off":x]`, read as PyYAML's, the `:` after the
  quotes makes `x` the key's value, but the upgrade wrote
  `[!!bool false:x]`, where the `:` is part of the plain scalar
  `false:x`; so too with blanks, a line break or a comment before the `:`,
  as in `{!!bool 'y' :x}` read as go-yaml v2's. Its check refused those as
  "a bug in oyl_upgrade", so no file came out wrong. It gives
  `[!!bool "false":x]` and `{!!bool "true" :x}` now. Where a space, a line
  break or the collection's end follows the `:`, as in `[!!bool "Off": x]`,
  the rewrite is plain as before. Fuzzing found it. In 1.4.0.
- **`oyl_upgrade` reports a block scalar ending the input that one
  reader's tag rejects, the reader unknown.** With neither reader named, in
  `a: !!value |` and a line ` x` with no line break after it, PyYAML's
  `!!value` rejects `x`, go-yaml v2 reads `"x"`, and YAML 1.2 gives the
  scalar a final line feed, `"x\n"`. The upgrade reported such a scalar only
  when the readers' readings differed, so as a key, or as a value under
  `OYL_UPGRADE_VALUES_KEEP_TEXT`, it came out unchanged, unreported, and
  read otherwise in YAML 1.2. It's reported now ("PyYAML: an error; go-yaml
  v2: "x": name the dialect to fix this"); with go-yaml v2 named, the line
  break is added as for any other. Fuzzing found it. In 1.4.0.
- **`oyl_upgrade` starts a file's first line past its byte order mark,**
  as the parser does. It looked for `%YAML 1.1` at the start of a line, so
  after a byte order mark it kept the directive, and a YAML 1.2 reader
  read the document as 1.1: `- 2e1`, go-yaml v2's 20, became a string,
  with nothing reported. Where merges then read otherwise, its check
  refused the output. On that line, too, a flow collection's lines were
  indented 3 columns further than needed, a pair go-yaml v2's merge
  overrides was left and reported instead of commented out, and each fix's
  column was 3 too many. Fuzzing found it, in CI. In 1.4.0.
- **With go-yaml v2's types, a timestamp key is the string of its text,**
  as go-yaml v2 hands a program a timestamp. `2001-01-01: a` and
  `"2001-01-01": b` were two keys to `oyl_node_entries`, `oyl_node_get`,
  `oyl_node_get_value` and merges, where go-yaml v2 has one, `b`. So
  `oyl_upgrade`, reading a file as go-yaml v2's, refused one where a merge
  brought such a pair together ("a bug in oyl_upgrade"); no file came out
  wrong. Fuzzing found it, in CI. Since 1.2.0.
- **With go-yaml v2's types, a key of a tag go-yaml v2 doesn't resolve is
  the string of its text, and a `!!binary` key the string of its bytes,**
  as go-yaml v2 hands them to a program. `!foo x: a` and `x: b` were two
  keys to `oyl_node_entries`, `oyl_node_get`, `oyl_node_get_value` and
  merges, as were `!!binary aGk=: a` and `hi: b`, where go-yaml v2 has one,
  `b` (and `UnmarshalStrict` refuses the file). `oyl_upgrade`, reading a
  file as go-yaml v2's, now reports such a pair, as no spelling keeps the
  tag and makes the two one key in YAML 1.2, and keeps a rewrite from
  making the key equal to another to go-yaml v2. The fuzzer can't find
  this, as it reads with Oyl's own types; found by reading go-yaml v2's
  decoder. Since 1.2.0.
- **`oyl_upgrade` keeps the line break after a block scalar it rewrites.**
  `a: !!int >\n  -0\nb: 1\n`, read as PyYAML's, became `a: !!int 0b: 1`: the
  rewrite took in the line break that ends a block scalar. Its check refused
  that as "a bug in oyl_upgrade", so no file came out wrong. It gives
  `a: !!int 0\nb: 1\n` now. Fuzzing found it. In 1.4.0.
- **`oyl_upgrade` reports a `<<` that merges no mapping.** In
  `oyl_dialect_yaml11()` such a `<<` is a `!!merge` key, and in YAML 1.2 the
  key `"<<"`, so `'<<': a` beside `<<: b` is two keys to one and one to the
  other. PyYAML itself refuses the file. The upgrade left it as it was
  without a word, and it read otherwise in the two; now it's left and
  reported. Found by a new check in the fuzzer and the tests, which reads
  the input and the output through the public API alone, not through
  `oyl_upgrade`'s own plan: to each reader of the source, each mapping keeps
  its values and each value its value, and with nothing left the output
  reads the same in YAML 1.2. In 1.4.0.
- **`oyl_upgrade`, the reader unknown, reports a value one reader's tag
  rejects and the other reads otherwise than YAML 1.2.** `!!timestamp
  2001-1-1 1:1:1` is no timestamp to PyYAML, whose minutes and seconds take
  two digits; go-yaml v2 reads it, as text, and YAML 1.2 as a timestamp.
  When either reader rejected a value the upgrade left it without a word.
  Now, when the other reads it otherwise than YAML 1.2, it's left and
  reported, as when the two readers disagree. Found by the same check, in
  CI. In 1.4.0.
- **`oyl_upgrade` treats a block scalar key ending the input as a key.** A
  block scalar ending the input without a line break got a line break under
  `OYL_UPGRADE_VALUES_KEEP_TEXT`, and `|-` otherwise, key or value. A key
  keeps its text unless `OYL_UPGRADE_KEYS_KEEP_VALUE`, so under both flags
  `? |\n a` lost the value it should have kept. Now a key gets the line
  break unless `OYL_UPGRADE_KEYS_KEEP_VALUE`, and `|-` under it. Given the
  line break it reads otherwise to the source, so when that would make it
  another key's equal (`"a\n": 1`) or part it from one (`a: 1`), it's left
  and reported, as any key rewrite is; before, under
  `OYL_UPGRADE_VALUES_KEEP_TEXT`, the upgrade failed. Found by the same
  check, in CI. In 1.4.0.
- **`oyl_upgrade` gives a block scalar ending the input a line break only
  if its tag takes one.** Where YAML 1.2's reading is kept, a block scalar
  ending the input without a line break got one, YAML 1.2 giving it a final
  line feed. But YAML 1.2 and go-yaml v2 reject `!!int "3\n"` (and
  `!!float`, `!!bool` so), and the upgrade failed on `!!int |\n 3`, under
  `OYL_UPGRADE_VALUES_KEEP_TEXT` or as a key. Now one YAML 1.2 rejects is
  stripped, its value kept, as any scalar YAML 1.2 rejects is; one a
  reader would read otherwise given the line break is left and reported.
  Found by the fuzzer, in CI. In 1.4.0.
- **`oyl_upgrade` kept to the caller's limits only reading its input.** Read
  back, its output took the default limits, so with
  `oyl_parser_set_max_events(p, 0)` a file of over 10,000 events was refused
  as "a bug in oyl_upgrade", and likewise a raised
  `oyl_parser_set_max_depth`. No file came out wrong. In 1.4.0.
- **`oyl_upgrade` compared a mapping's keys pair by pair,** so time grew with
  the square of the keys it rewrote: 2.25 s at 4,000 keys. It takes one pass
  now: 6 ms.
- **A tag needs a blank before its node.** `!<x>a`, `!<x>|` and `!x[a]`
  were read as a tag and a node with nothing between them, where YAML 1.2,
  libyaml and libfyaml all refuse them. They are errors now. A tag on an
  empty node can still meet what follows: `[!x]`, `[!x, a]`, `{!<x>: 1}`.
  Fuzzing found it through `oyl_upgrade`, which wrote such a file back and
  then failed its own check, because PyYAML can't read it.
- **A block entry starts its own line.** `- a: {b\n }c: 1` read `c` as the
  next key, because it happened to sit at the mapping's column on the line
  where the flow collection ended. YAML 1.2, libyaml and libfyaml refuse
  that, and now Oyl does, after a multi-line quoted scalar too, and for a
  key that starts with `:`, as in `- [\n]:a: 1`.
- **`oyl_upgrade` indents a line that starts with a rewritten scalar.**
  `a: [\n9_]\n`, a file PyYAML reads, failed with "a bug in oyl_upgrade":
  with `9_` at column 0 its rewrite seemed to take in the line's
  indentation, so the line wasn't indented. It now gives `a: [\n    9]\n`.
- **`oyl_upgrade` indents the lines of a flow collection it moved.** With
  ` : [\n[a,\nb]]\n`, the third line went one past the column the inner `[`
  had before its own line moved, and failed its own check.
- **`oyl_upgrade` leaves a key a `?` holds.** Commenting out a key that
  go-yaml v2's merge overrides left a `?` above it behind, or let a `?`
  without a `:` take the next pair's `:`. Such a key is reported and left.
  A `?` that ends a mapping before the key, as in `m:\n a:\n ?\nx: 1\n`,
  isn't the key's, and the key is commented out.
- **`oyl_upgrade` reads merges as trees do.** It kept its own idea of a
  merge, and that had drifted. With `&m\na: 1\n<<: *m\n` it commented out
  `a`, the only `a` there is: a mapping can't merge itself, so that `<<`
  is an ordinary key and overrides nothing. It missed the merges `! <<`
  and `!!merge "<<"`, so the keys they override stayed. It missed a
  collection key a merge overrides, which it can meet again through an
  alias, and failed its own check. It now comments out such a key, or
  reports it if it can't.
- **A mapping that merges one left as it is isn't a bug.** `m` in
  `b: &b {a: 1, <<: {a: 2}}\nm:\n  <<: *b\n` reads as `b` does, and `b`'s
  readers disagree, which is reported. That failed with "a bug in
  oyl_upgrade".
- **`oyl_upgrade` looks across merges for keys a rewrite would make
  equal.** `"n": 1\n<<: {n: 2}\n` has two keys in go-yaml v2, and keeping
  the text of `n` made them one, which go-yaml v2 merges otherwise than
  YAML 1.2. The rewrite is now left and reported, as within one mapping.
- **`oyl_upgrade` checks it commented out only what go-yaml v2 doesn't
  read.** It compared its readers with each other, so a key lost to all
  of them passed.
- **A `\'` settles the reader, and now how the file is read.** With no
  dialect named, a `\'` in double quotes makes a file go-yaml v2's, but
  `oyl_upgrade` kept the trees it read with PyYAML's keys and YAML's merge,
  so it missed that `n` and `no` are one key. `a: "\'"`, `n: 1`,
  `<<: {no: 2}` with `OYL_UPGRADE_KEYS_KEEP_VALUE` was refused as a bug in
  `oyl_upgrade`, or left to be changed by a second upgrade. The file is read
  again as go-yaml v2 reads it, and comes out as naming the dialect does.
- **`oyl_upgrade` leaves a key it can't comment out for its DEL.** A quoted
  scalar may hold 0x7F and a comment can't, so a pair go-yaml v2's merge
  overrides, `x: "\x7f"`, was refused as a bug in `oyl_upgrade`. It is left
  and reported.
- **A second set of properties before a `-` or a key's line.** `!a\n!b\n- c`
  gave `!b` to the entry `c`, past its `-`, and `!a\n!b\nc: d` gave it to the
  key on the next line; `!a\n&b - c` put a `-` on a property's line. 1.4.0
  refused these on one line only. They are errors now, as in YAML 1.2, while
  `!a\n&b\n- c`, one node's tag and anchor, and `!a\n!b c: d`, with the key on
  the line of its tag, read as before. Fuzzing found it through
  `oyl_upgrade`, which took the entry's marks from the sequence, rewrote the
  `-` with its scalar or left a block scalar alone, and then failed its own
  check.
- **`|` and `>` can't start a plain scalar in flow.** `{a: |\n  text\n}` read
  as the string `| text`, hiding a block scalar where none can be, and
  `[>=1.0]` read as a string. These are errors now, as in YAML 1.2, libyaml,
  PyYAML and libfyaml. Quote them: `[">=1.0"]`. `@`, `` ` `` and `%` stay
  readable, on purpose (README).

## 1.4.0 (2026-10-30)

`oyl_upgrade` makes a YAML 1.1 file read the same in YAML 1.2 in place,
and seven fixes to YAML 1.2 parsing, found by comparing with PyYAML,
go-yaml v2 and the `yaml` package and by fuzzing the upgrade, make input
Oyl read wrongly an error, or read it right. Programs built against 1.0
keep compiling and working: the API only grows (`oyl_upgrade`,
`OYL_SYNTAX_FLOW_INDENT`), and the ABI is unchanged (`liboyl.so.1`).

### Added

- **`oyl_upgrade`: a YAML 1.1 file made YAML 1.2 in place.** It rewrites
  only what a 1.2 reader would read otherwise, keeping comments, layout,
  quoting and key order byte for byte, and reports each change. Name the
  file's reader (`oyl_dialect_yaml11()` for PyYAML, `oyl_dialect_goyaml2()`)
  and afterwards the file reads the same in it and in YAML 1.2; leave it
  unset and what PyYAML and go-yaml v2 read alike is fixed, the rest
  reported. Values keep their meaning in a spelling both read alike
  (`yes` → `true`, `0755` → `!!int 0o755`, `1e3` → `"1e3"` for PyYAML,
  dates → `!!timestamp`), keys their text (`on:` → `"on":`), flags flip
  either. It also removes `%YAML 1.1` and libyaml's leniencies (`\'` in
  double quotes, a block scalar ending the input without a line break,
  lines not indented past their block), and comments out keys go-yaml
  v2's merge order overrides. It then reads its output in the reader and
  in YAML 1.2 and fails rather than return a file that reads otherwise.
  On 10,784 local YAML files, real PyYAML and go-yaml v2 read every
  upgraded file as they read the original.

- **`OYL_SYNTAX_FLOW_INDENT`**, a syntax leniency of libyaml's: a quoted
  scalar's or flow collection's later lines needn't be indented past the
  block it sits in, and a tab may indent them (`flow: [a,\nb]`,
  `foo: "bar\n\tbaz"`). The YAML 1.1 and go-yaml v2 dialects take it on,
  so they read such files as PyYAML and go-yaml v2 do, with an
  `OYL_WARN_LENIENCY` warning at the start of each such line; YAML 1.2
  still rejects them. Checked against both on 60,000 random documents:
  every document they read, Oyl reads the same.

### Fixed

- **A tab after a plain scalar's line break counted as indentation**:
  `a: b\n\tc` read as `{a: "b c"}`, and likewise in flow (`- [a\n\tb]`).
  A tab may follow a line's indentation but isn't part of it, so these
  are errors, as libyaml and the `yaml` package have them. At the top
  level, where no indentation is needed, the tab is fine as before.
- **A block scalar's header with two chomping indicators or two
  indentation digits** (`|++`, `|+-`, `|11`) was read, the last of each
  winning. YAML allows one of each; these are errors now, as in libyaml
  and the `yaml` package.
- **A key's `:` on the next line** (`a: 1\nb\n: 2`) was taken for the
  key's after a mapping's first pair; it was an error only for the first.
  An implicit key's `:` is on its line, so this is an error, as in libyaml
  and the `yaml` package.
- **Two tags or two anchors before a block collection** (`! !!null\n- l`,
  `&a &b\n- l`): the second went to the collection's first entry. On two
  lines (`a: !x\n !y\nb: 1`) the next key was nested in `a` at `a`'s own
  indentation. Both are one node's properties, an error, as in libyaml and
  the `yaml` package; a key indented past its parent (`a: !x\n  !y b: 1`)
  takes the second as before.
- **A plain scalar in flow before empty lines and a `,`, `]` or `}`**
  kept a line feed: `[a\n\n]` read as `["a\n"]`. Now `["a"]`.
- **Marks after an escaped lone CR in double quotes** (`"a\<CR>b"`)
  counted on along the line before, since the CR wasn't counted as a line
  break there, and the indentation check of the next line went by them.
- **The end-of-input leniency's warning** (`OYL_SYNTAX_EOF_NO_BREAK`) came
  where dropping the line feed changed nothing (`|\n z\n `, whose last
  line ends, an empty one after it): clipping gives the line feed either
  way.
- **Empty lines after an escaped line break in double quotes** folded as
  after an unescaped one: `"a\<LF><LF>b"` read as `"a b"`. Each is a line
  feed (`"a\nb"`), as YAML 1.2's grammar, libyaml and libfyaml have it. A
  document marker on the next line (`"a\<LF>--- b"`) is now an error, as
  after any line break in quotes.

## 1.3.0 (2026-10-29)

### Added

- **Windows, with MSVC.** Oyl builds with Microsoft's C compiler on
  x64, 32-bit x86 and ARM64, and CI runs the tests there, all but the
  allocation failure tests (Linux only) and two memory checks that need
  POSIX (`getrusage`, `fork`). The SSE4.2 scanner is chosen at load as
  elsewhere. Builds with
  GCC and Clang compile to the same code as before. The Makefile still
  needs a Unix shell: compile `src/*.c` with `cl /std:c11 /Iinclude`.

### Changed

- An anchor or tag on a block node no longer sends the rest of the
  stream to the eager parser, which parses a whole document before
  handing out its events. The incremental parser reads the common cases
  itself: an anchor and a tag on one line, then a scalar or flow
  collection on that line, or a block collection or scalar on a later
  one. Valid input gives the same events as before. Invalid input with
  such properties now gets what input without them gets: the events up
  to the error, where the eager parser withheld the failing document's,
  and the incremental parser's message (for some flow errors
  `unexpected token in flow sequence` rather than `expected ',' or
  ']'`). Properties on a key, two sets of them and empty nodes still go
  to the eager parser.

### Performance

- Parsing is up to 2.8x as fast as 1.2.0's, in MB/s: block YAML 159
  to 314, JSON 192 to 531, rapidyaml's travis.yml 470 to 834, config
  files 307 to 423, a 7.3 MB stream of public Kubernetes manifests 604
  to 776, multi-line scalars 10-18% (one core of an Intel Core Ultra 7
  155H, GCC, median of five alternating rounds). That puts Oyl's event
  parser ahead of rapidyaml's on the generated inputs and on rapidyaml's
  own benchmark files; 1.2.0 trailed it by up to 1.8x on generated
  inputs of short tokens. Oyl
  already ran at over four instructions a cycle with almost no branch
  misses, so the work was cutting instructions spread over every token:
  - events built where they are handed out instead of copied, a block
    key/value pair in two parser steps instead of five, the scanner's
    indicators dispatched by a switch, short runs of blanks skipped
    inline, a plain scalar's look past a line break reused by the next
    token, and no stack-protector checks on the hot paths (GCC's
    `-fstack-protector-strong`, the default in common distributions,
    added one per token);
  - fast paths that read events straight from the bytes, without
    tokens, where the result is what tokens would give: one-line flow
    collections of plain and escape-free double-quoted scalars (JSON's),
    and plain `key: value` lines in block mappings.

### Fixed

- **Float literals longer than 768 significant digits** round exactly
  with a `strtod` that reads no more than 768, as MSVC's does: Oyl
  appended a digit standing for the rest after 800, which such a
  `strtod` never saw, so a literal just past a halfway point between two
  doubles could round the wrong way. glibc's and macOS's `strtod` read
  every digit, so builds with them were exact already.

## 1.2.0 (2026-10-25)

Trees, scalar values, dialects, YAML to JSON, and an emitter that is
faster, checks what it is given and keeps a document's directives.
Programs built against 1.0.0 keep compiling and working: the API only
grows, and the ABI is unchanged (`liboyl.so.1`). What behaves otherwise
is under Changed, and the emitter's new errors under Fixed.

### Added

- **Trees.** `oyl_parse_tree` reads a document into memory: one array of
  32-byte nodes in document order, each collection with the size of its
  subtree instead of links. Text stays in the input except what the
  parser rewrote, which goes into a pool, so a tree holds offsets, not
  pointers, and bindings can copy or read it whole. Plain scalars are
  typed while building, by the document's dialect. `oyl_node_get`,
  `oyl_node_at` and `oyl_node_entries` follow aliases and apply `<<`
  merges in the dialect's order; `oyl_node_value`, `oyl_node_tag` and
  `oyl_node_mark` read a node. Keys are equal as YAML compares them, by
  tag and value: `0x1` and `1` are one key, `1` and `"1"` two, and
  `OYL_ENTRIES_STRICT` reports a repeat by the same rule, the first in
  the document. `oyl_node_get`
  takes a key's text (the string, else the key so written: `"80"` finds
  `80`), `oyl_node_get_value` its value. The merges are worked out as the
  tree is built, each mapping merged once however the merges nest, so
  reading a mapping costs its pairs; past the parser's bound on merges for
  events, `oyl_node_entries` gives `OYL_ERR_LIMIT` for a mapping that
  merges and `oyl_node_get` walks the merges, at most the size of the
  tree. Every valid YAML Test Suite case's tree replays the parser's
  events exactly, and the fuzzer checks the same.
- `oyl_emit_tree` writes a tree as one document, exactly as emitting its
  events would (checked on the suite in every style, and by the fuzzer).
  From a parser with a schema, whose events tag every node, the tree
  writes only the tags in the input.
- **Scalar values.** `oyl_schema_value` gives a scalar event's value as an
  `oyl_value`: null, bool, int, uint, float, or text. A schema is now an
  ordered list of tags bound to parsers, and the parser that types a
  scalar also gives its value. It needs no schema on the parser, so the
  faster incremental parser can stay on. A float reads the same in any
  locale, and reading one needs no memory however long it is.
  `oyl_schema_value_of` gives a scalar's value from its parts (text,
  style, tag): for bindings, which shouldn't make events of their own.
- **Dialects**: a schema, syntax leniencies and a merge order, of one
  YAML version, chosen per document by its directives: a `%TAG !!` prefix
  the program registered, else for its `%YAML` version the program's
  dialect of that version (registered, or the default) or the built-in
  one (1.1 and 1.2), else the parser's default (`oyl_parser_set_dialect`,
  `oyl_parser_add_dialect`). The document picks the version, the program
  the dialect for each; a version's minor may be any an int holds
  (`oyl_parser_yaml_version` reports a longer one as `INT_MAX`). Built in:
  YAML 1.2; YAML 1.1 with PyYAML's types and merge; and go-yaml v2 with
  its leniencies, which makes `oyl_parse_json` identical to
  `sigs.k8s.io/yaml` on all 866 documents of the Kubernetes manifests it
  was checked on.
- **`oyl_schema_yaml11()`**, YAML 1.1's types as PyYAML reads them, the
  usual loader on libyaml (base 60, 0-octal, yes/no/on/off booleans but
  not y/n, timestamps), with new int and float flags for them (base 60
  takes the int rule's sign, underscore and range options too). An
  explicit tag reads its scalar as PyYAML's constructor for the type does,
  more leniently than resolution: `!!float 1` is 1.0, `!!int 0o17` 15,
  `!!bool YeS` true, anything tagged `!!null` null; the non-specific tag
  `!` resolves its scalar as if plain, in any style (`! "123"` is 123).
  A timestamp whose date
  or time doesn't exist (`2001-02-29`) has no value, tagged or not, as
  PyYAML refuses it. Compared with PyYAML on 463,694 untagged and 160,092
  tagged scalars: the same tag and value, but for what PyYAML itself
  can't read (`0b_`) and base 60 floats of more than 14 parts, whose last
  bits may differ.
- **`oyl_schema_goyaml2()`**, go-yaml v2's types as Kubernetes reads YAML:
  `yes`/`no`/`on`/`off`/`y`/`n` booleans, `0777` octal, `0b` binary,
  underscores, timestamps, and an int beyond 64 bits as a float. Checked
  against go-yaml v2 itself on about 1.5 million generated and 55,000
  real-world scalars, with no difference in tag or value. An explicit
  `!!float` reads its scalar as go-yaml v2 does, as if untagged, taking an
  int as a float (`!!float 017` is 15, `!!float 0x10` 16), and a sign may
  follow `0b` (`0b-101` is -5, `OYL_INT_BIN_SIGN`): no difference from
  go-yaml v2 on 240,084 explicitly tagged scalars either.
- **Dialect flags** for the built-in int and float parsers
  (`oyl_schema_builder_add_int_flags`, `oyl_schema_builder_add_float_flags`):
  `0x`/`0o`/`0b` prefixes, leading-zero octal, underscores, range limits.
- **Custom types:** `oyl_schema_builder_add_type` binds a tag to your own
  parser. Binding a built-in tag such as `!!int` redefines it.
- **`oyl_parse_json`**: YAML documents as JSON. With the go-yaml v2 schema
  and `OYL_JSON_KUBERNETES`, byte for byte `sigs.k8s.io/yaml`'s
  `YAMLToJSON`, as Kubernetes reads manifests: go-yaml v2's merge order,
  sorted keys, Go's number and string formatting. Of 866 documents from
  public Kubernetes manifests, 857 convert identically with the schema
  alone and 5 fail alike, and with the go-yaml v2 dialect's syntax all
  866 convert identically. About seven times as fast. With the Core schema
  and `OYL_JSON_MERGE`, standard JSON; with no schema, the document's
  dialect types the scalars, and its merge order takes the place of the
  merge flags. Every node is checked as decoding checks it, since go-yaml
  v2 and PyYAML decode even the value of a key set again later (`a: !!int
  foo` then `a: 1` is an error); what only JSON can't hold (a null or
  uint64 key, inf or NaN) fails only where it would be written. Aliases
  are expanded within go-yaml v2's limit on aliasing, counted as go-yaml
  v2 counts it; in YAML's merge, each mapping merged is worked out once,
  within the parser's bound on merges (`OYL_ERR_LIMIT`).
  `OYL_JSON_STRICT` checks every mapping, even one only merged, and fails
  on two keys that become one string (`1` and `"1"`). Floats are written
  in their shortest form, the same in any locale, `!!binary` is decoded
  (`OYL_TAG_BINARY`), and -0.0 and 0.0 are one key, as in Go.
- Documents keep their directives through the emitter. Before, a
  document's `%YAML` and `%TAG` lines were lost, so `%YAML 1.1` with `a:
  yes` came back as YAML 1.2, where `yes` is text. `oyl_emit_yaml_directive`
  and `oyl_emit_tag_directive` write them for the next document (with
  `---`, and `...` ending the one before), and its tags are written with
  its handles (`!e!foo`), with `!` and `!!` only as it defines them.
  `oyl_parser_tag_directive` gives a document's `%TAG` lines, as
  `oyl_parser_yaml_version` gives its `%YAML`, to re-emit them; trees keep
  both (`oyl_tree_yaml_version`, `oyl_tree_tag_directive`) and
  `oyl_emit_tree` writes them. The emitter writes no `%YAML` of its own:
  YAML 1.2 readers take a document without one as 1.2, and go-yaml v2
  and v3 reject any but `%YAML 1.1`.
- **Warnings**, to a callback (`oyl_parser_set_warn`).
- `oyl_parser_document_dialect`, `oyl_parser_yaml_version`,
  `OYL_TAG_TIMESTAMP`, `OYL_TAG_VALUE`, `OYL_TAG_BINARY`.

### Changed

- With a schema set, a document that says `%YAML 1.1` is typed with YAML
  1.1's types (`yes` is true), as the directive asks; before, with the
  parser's schema. Documents without the directive, or with `%YAML 1.2`,
  are unchanged.
- Of two `<<` merge keys in one mapping, the later wins, as in PyYAML and
  go-yaml v2; `oyl_parser_set_merge` let the earlier win. Keys written in
  the mapping still win over both.
- A `<<` tagged `!` is a merge key in any style, for events, trees and
  JSON, as libyaml reads it (go-yaml v2, PyYAML): `!` leaves it to be
  resolved as if plain.
- With a schema on the parser (`oyl_parser_set_schema`), a node's event
  marks a tag the schema gave `implicit`, so tags written can be told from
  the schema's. Trees keep exactly the tags written.

### Performance

- Typing a scalar with a schema tries only the rules that could accept
  it, indexed by first byte (for text starting with `n`, go-yaml v2's
  schema tries `null`, `n` and `no`, not all 30 rules), and a word rule
  checks the length before anything else, which alone made tag
  resolution with the Core schema about 40% faster.
- The emitter is 1.5x to 7x faster, with the same output byte for byte
  (but for the fixes below): it decides a scalar's style in one pass
  over it instead of up to four (long text 16 bytes at a time, with
  SSE2), writes double-quoted text 16 bytes at a time and other quoted
  and block scalars a run at a time, no longer counts output columns it
  never used, and emits events and trees without building an event per
  node. Writing held trees as YAML: block mappings 214 to 323 MB/s, the
  largest Kubernetes CRD 705 to 1482, multi-line plain scalars 334 to
  2281, double-quoted 375 to 2791.
- Parsing runs within 3% of 1.0.0's speed on block YAML and about 3%
  faster on JSON, with all the checks added under Fixed. Those had cost up
  to 12% until keeping a scanner error became a call from the parser's
  hundred token reads instead of code inlined into each. The scanner now
  writes each token field by field: built whole and assigned, GCC could
  copy it with a slow string instruction after any unrelated change,
  which made block YAML up to 16% slower.

### Fixed

- `oyl_parser_new` and `oyl_scanner_new` read NULL input of length 0 as
  empty text; before, the scanner took offsets from the NULL pointer. NULL
  with a length gives NULL.
- The Core schema resolves `.Inf`, `.INF`, `.NaN` and `.NAN` to `!!float`,
  as YAML 1.2 specifies; only the lowercase spellings did. The JSON preset,
  which shares Core's number rules, does too.
- A `\x` escape from `\x80` to `\xFF` in a double-quoted scalar gave that
  raw byte, which is not UTF-8. It is the code point U+0080 to U+00FF and
  now gives its UTF-8 encoding: `"\xB5"` is `µ`. Found by comparing with
  go-yaml.
- The escapes `\L` and `\P` (U+2028 and U+2029), which YAML 1.2 has, were
  rejected as invalid.
- Control characters YAML forbids are rejected wherever they are: C0 but
  tab and line breaks, in quoted and block scalars, comments and
  directives (before, only plain scalars, tags and anchors were checked),
  and DEL outside quotes. Quoted scalars may hold DEL, as YAML 1.2 allows
  (libyaml refuses it). Parsing costs 1–3% more instructions on text-heavy
  input, none measurable in time.
- Anchor and alias names may not hold a C1 control character (but NEL),
  U+FEFF, U+FFFE or U+FFFF, which YAML doesn't allow and a name can't
  escape; they were read as part of the name.
- An implicit key longer than 1024 characters is an error, as YAML
  requires (block mapping keys and pairs in flow sequences; a flow
  mapping's keys and explicit `?` keys are unlimited). It counts
  characters, the key's anchor and tag and the blanks before its `:`
  included.
- `%YAML 2.0` and other versions not 1.x are rejected, as the spec asks
  (for 0.x, as libyaml does). Any 1.x version is still accepted.
- A second `%TAG` directive for the same handle in one document is an
  error, as the spec says; the last one won. Found by the code review.
- A `%TAG` prefix must be URI characters and %-escapes, not starting
  with a flow indicator, as YAML has it; anything was accepted. Its
  escapes are decoded, as libyaml does and as Oyl already did in a tag's
  suffix and in verbatim tags: `%TAG !e! tag:a%2Cb:` makes `!e!x`
  `tag:a,b:x` (it was `tag:a%2Cb:x`).
- A lone `!` is the non-specific tag even when `%TAG` gives the `!`
  handle a prefix; it was read as that prefix.
- A flow collection used as a key, with a quoted key inside it followed by
  blanks before its `:` and a quoted value ending in a comma
  (`['' :',']: v`), was a key to the eager parser and a value to the
  incremental one, which then failed. Found by fuzzing.
- A comment ended by a lone carriage return (`\r`, a line break in YAML)
  inside a flow collection made the incremental parser take the rest of
  the input for comment, so a flow collection used as a key after it
  (`[a #x\r, [b]: c]`) was an error; the eager parser read it correctly.
  Found by fuzzing.
- Columns and indentation were ints in the scanner and parser, narrowed
  from the `size_t` positions in marks, so a line longer than 2 GB gave
  wrong positions and a block scalar's count of leading spaces
  overflowed (undefined behaviour); a folded block scalar counted its
  lines in an int too. They are `ptrdiff_t` now, signed (indentation
  -1 is the top level) and as wide as offsets, so a line can be as long
  as the input. The same instructions run as before. Found by stricter
  compiler warnings.
- An error is final: every later `oyl_parse_next` returns it again,
  with the same message, as do `oyl_parse_tree` and `oyl_parse_json`,
  whose own errors count too. Calling again after an error went on
  parsing: the eager parser closed the open collections and took the
  rest as it came, dropping content (`&x a:\n  b: c\n  d\n---\ne` lost
  `d`), and the incremental one gave a second document start. Found by
  the code review.
- `oyl_scan_next`'s errors are final too: called again, it went on from
  inside the bad token, so `a: "\q"` gave "invalid escape sequence" and
  then "unterminated double-quoted scalar" on line 2, for the closing
  quote. It costs a check per token, about 3% on the scanner's benchmark.
- The incremental parser could report another error than the scanner's
  first: a state going on from the token before it failed on that token
  (`[1,-}` gave "unexpected ','" at 1:3, not "block sequence entry not
  allowed in flow context" at 1:4), or the scanner, called again, failed
  further on. It could also deliver an event read from that token: in
  `k: [a\nb]`, the scalar `a`, which could have been a key. The eager
  parser had them right; the two differed on one scan error in twenty in
  the fuzz corpus. Found by comparing them there.
- A line that continues a plain scalar may start with any indicator but
  `: ` and `#`, as YAML 1.2 has it: only a scalar's first character is
  restricted. At top level, in block or flow context, a scalar ended at
  a line starting with `- ` or `? `, or with `&` or `*` in column 1, so
  `a\n- b`, `[a\n&b]` and `[a\n? b]` were errors; they are `"a - b"`,
  `["a &b"]` and `["a ? b"]`, as libyaml reads them. Inside a block
  collection such lines already continued the scalar. No input that
  parsed reads differently.
- `oyl_parser_set_merge`: a merge's source that had merges of its own
  took part without them when it was one of a sequence, so a later item
  could win over what an earlier one merged (`<<: [*b, *c]`, with `b`
  merging `x` and `c` writing it, gave `c`'s `x`). An alias to a sequence
  of mappings (`<<: *list`) is merged as the sequence, as YAML's merge
  type has it; it was an error. A `<<` tagged `!!merge` merges even when
  quoted, and one tagged `!!str` doesn't, under a schema that gives `<<`
  the merge tag (YAML 1.1's). Found by comparing with PyYAML.
- `oyl_parser_set_merge` worked merges out in up to 32 passes, so merges
  nested deeper were left as ordinary `<<` keys, without an error. Each
  mapping's merges are now worked out once, at its place in the document
  (as trees do), in one pass: nothing is left unmerged, a merge inside its
  own source stays an ordinary key in copies of it too, and the work is
  bounded, with `OYL_ERR_LIMIT` past it. Each item of a merged sequence
  counts against the bound, pairs or not: 50,000 mappings each merging
  an alias to a sequence of 50,000 aliases to an empty mapping took 57 s.
  The depth limit applies as merges nest. Found by the code review.
- `oyl_parser_set_merge` compared keys by their text. A merged key equal
  to one already set but written otherwise (`0x1` for `1`, or `yes` for
  `on` in YAML 1.1) was added again, and one written the same but of
  another type (`1` for `"1"`) was left out. Keys are compared by tag and
  value, in the document's schema, as YAML compares them.
- With merges or alias resolution on, the parser's table of anchors
  hashed their names with FNV-1a, whose collisions are cheap to make, so
  65,536 anchors named to collide took 3.2 s instead of 0.02 s. Its
  tables, and trees', now hash with SipHash-1-3 (as Python's and Rust's
  do) under a secret key each parser takes from the system's randomness
  (`getrandom`, `arc4random_buf` or `rand_s`) when a document first needs
  one, so no document can be made whose anchors, keys or merged mappings
  collide. Results never depend on the key: the tables only find things.
  Found by the code review.
- Case-insensitive words in a built schema (`OYL_MATCH_ICASE`) followed
  the locale's case: under a Turkish locale `Inf` didn't match `inf`. They
  ignore ASCII's case now, as documented. Found by the code review.
- Running out of memory is always `OYL_ERR_MEMORY`, never a quiet
  change: the merge's anchor table and its set of keys already seen
  dropped what they couldn't add (a merge then failed as "undefined
  anchor", a parse error, or kept a key it should have skipped), the
  scanner went on without the indentation it couldn't push, and the
  merge's own "out of memory" was a parse error. `oyl_emitter_output`
  returns NULL data only when out of memory (empty output is ""). Found
  by a new test that fails every allocation in turn (Linux: the linker's
  `--wrap`), which also shows, under ASan, that nothing leaks.
- The parser running out of memory while expanding a tag gave the tag as
  written (`!!str`) and succeeded; it gives `OYL_ERR_MEMORY`. Out of memory
  saving its first restart point (for a flow collection as a key, `[a]:
  c`), it gave a parse error; it gives `OYL_ERR_MEMORY`.
- The emitter writes what reads back as the events given it, where it
  didn't:
  - A document written without `---` after one that ended without `...`
    ran into it (`a: 1` and `b: 2` read back as one document,
    `- x` and `k: v` not at all), and an empty one vanished: both now get
    `---`. Streams re-emitted from the parser weren't affected.
  - A single-quoted scalar asked for with control characters was written
    with them raw, which no parser reads, and with DEL, which YAML output
    may not hold raw: it is double-quoted, and they are escaped.
  - C1 control characters, U+FEFF inside text, U+FFFE and U+FFFF were
    written raw, even in double quotes; NEL, U+2028 and U+2029 were
    written raw, which YAML 1.1 readers take as line breaks. All are
    written escaped in double quotes (`\x9B`, `\uFEFF`, `\N`, `\L`, `\P`).
  - A mapping key longer than 1024 characters was written implicit,
    which YAML forbids: it is written explicit (`? key`).
  - Plain text starting with `?` or `:` in a flow collection (`[:x]`),
    valid YAML 1.2 that libyaml and libfyaml read as a mapping, is quoted.
- `oyl_scan_next` returned the same empty scalar forever at a `:` right
  before `[` or `{` in a flow collection (`{a:[1]}`, invalid YAML 1.2,
  where a plain key's `:` needs a space after it). It reports an error
  there, as the parser does. 1.0.0 has the bug too.
- The emitter checks the order of events: two roots, a mapping ended
  after a key, an end that doesn't match its start, a node outside a
  document, and anchor or alias names YAML can't hold (`a b`, `c,d`, an
  empty alias) were written as broken YAML; they are `OYL_ERR_EMIT`. The
  first error is final, as the parser's are (before, a call after a
  failed one could succeed and write on from a broken state).

### Documentation

- The JSON preset is looser than YAML 1.2's JSON schema: `+1`, `01`,
  `0x1F`, `0o17`, `.inf` and `.nan` resolve as numbers, and other plain
  scalars as `!!str` rather than an error. It stays that way within 1.x.

## 1.0.0 (2026-10-10)

The first stable release, and the first under a new name: **yam is now
Oyl**, the optimized YAML library. The ABI is now stable within 1.x: the
runtime library is `liboyl.so.1` (Debian package `liboyl1`, replacing
`libyam0`), and later 1.x releases keep binaries built against 1.0
working. See `RELEASING.md` for what counts as an ABI break.

### Breaking changes

Programs built against 0.x need these changes and a rebuild:

- **The library is renamed.** Every `yam_` and `YAM_` name becomes `oyl_`
  and `OYL_`, the header is `<oyl/oyl.h>`, the library is `liboyl`
  (`-loyl`, `pkg-config oyl`). Within your own sources this does most of it:

  ```sh
  sed -i -E 's/\byam_/oyl_/g; s/\bYAM_/OYL_/g; s#yam/yam\.h#oyl/oyl.h#g' *.c *.h
  ```

- **Events and tokens are owned by the library.** `oyl_parse_next` and
  `oyl_scan_next` return a pointer to an event or token that stays valid
  until the next call, instead of filling in a struct you pass:

  ```c
  /* 0.x */                              /* 1.0 */
  yam_event evt;                         const oyl_event *evt;
  yam_parse_next(p, &evt);               oyl_parse_next(p, &evt);
  if (evt.type == YAM_EVT_SCALAR) ...    if (evt->type == OYL_EVT_SCALAR) ...
  ```

- **Schemas are opaque.** `oyl_schema_core()`, `oyl_schema_json()`,
  `oyl_schema_failsafe()` and `oyl_schema_builder_finish()` return
  `const oyl_schema *`. `oyl_schema_resolve` takes the scalar's value and
  style instead of an event:
  `oyl_schema_resolve(schema, evt->value, evt->scalar_style)`.
- **The emitter is configured with setters.** `oyl_emitter_new(arena)`
  replaces `yam_emitter_new(opts, arena)`; use `oyl_emitter_set_style` and
  `oyl_emitter_set_indent`. `yam_emit_opts` and `YAM_EMIT_OPTS_DEFAULT` are
  gone.
- **Only the public API is exported** from the shared library, and the
  internal headers `yam_chars.h` and `yam_simd.h` are no longer installed.
- **Stricter parsing.** Input that YAML 1.2 forbids and 0.x accepted is now
  an error: tabs as indentation, implicit keys spanning lines, missing `:`,
  mappings on the same line as another key, content after `...`, comments
  not preceded by whitespace, empty flow entries, invalid directives,
  control characters in scalars, tags and anchors, and more. One leniency
  remains by design: a line inside a flow collection or multi-line quoted
  scalar that starts with the closing bracket or quote may sit at any
  indentation.
- **Aliases bind to the nearest preceding anchor** in the same document,
  as YAML specifies, rather than to any anchor of that name.

### Added

- Emitter builders: `oyl_emit_stream_start`/`_end`,
  `oyl_emit_document_start`/`_end`, `oyl_emit_scalar`, `oyl_emit_alias`,
  `oyl_emit_mapping_start`/`_end`, `oyl_emit_sequence_start`/`_end`.
- Safety limits against hostile input, each returning the new status
  `OYL_ERR_LIMIT`: a nesting depth limit (`oyl_parser_set_max_depth`,
  default 256, also enforced on alias and merge expansion), a budget for
  alias/merge expansion ("billion laughs"), and the existing event limit
  (`oyl_parser_set_max_events`), which now also bounds expansion.
- `OYL_TOK_DIRECTIVE` tokens for `%YAML` and `%TAG` lines.
- A leading UTF-8 byte order mark is skipped.
- Merge keys accept inline mappings (`<<: {a: 1}`).
- `make bench-compare`: throughput against libyaml, libfyaml and rapidyaml.

### Changed

- The default build uses portable `-O2` flags; SIMD is selected at run time
  either way.
- The emitter's output always parses back to the same data: block scalars
  are written as exact literals, collections used as keys take the
  explicit `? key` form, plain scalars stay plain so they keep their type,
  and tags are written in a form that reads back unchanged.
- With merge keys, alias resolution or a schema, and after the incremental
  parser falls back (on an anchor, a tag or a directive), the stream is
  parsed and delivered a document at a time. The documents before an
  error are now delivered before it.

### Fixed

- Many parser and emitter bugs found by fuzzing, most of them round trips
  that changed meaning: properties split across lines, flow collections
  as keys, empty keys in compact mappings, quote characters inside plain
  scalars, and more. Each has a regression test.
- Hangs and unbounded memory use on hostile input, including a multi-line
  plain scalar case where memory grew with the input size times the
  number of such scalars.
- The SIMD plain-scalar scan let control characters through.
- Event marks and the `implicit` flag no longer depend on which of the two
  internal parsers runs: the incremental one, or the eager one used for
  merge keys, alias resolution and schemas, and as a fallback. An explicit
  `---` now always spans the marker; implicit document starts and ends are
  zero width; a block sequence spans its first `-`, a mapping opened by `?`
  or `:` spans it, and a block collection ends zero width where the next
  token starts; `implicit` is set only on document events. The test suite
  and the fuzzer check that both parsers agree on every event field.
- After an explicit value (`? a` then `: [g]: x`), a compact mapping whose
  key is a flow collection was rejected by the incremental parser.
- After an empty explicit key (`?` alone on its line), the incremental
  parser accepted a `:` indented differently from its mapping.
- After a `:` that starts its line away from its mapping's indentation, a
  flow collection followed by `:` was a key to the eager parser and a value
  to the incremental one, which then failed.
- After an explicit key's entry in a flow collection ended (`[? a, [b`
  then `]: c]`), a later flow collection spanning lines and followed by `:`
  was a key to the eager parser and an error to the incremental one. Both
  now reject it: an implicit key must be on a single line.
- An explicit key whose node is itself a block mapping, followed by the
  outer `:` (`?\n  ? x\n: y`), was rejected. A `:` left of a mapping now
  ends it, giving its last key an empty value.
- With an event limit just below a stream's event count, merge keys,
  alias resolution, a schema, or a fallback to the eager parser could end
  the stream with `OYL_EVT_NONE` and no error, so a loop waiting for
  `STREAM_END` never ended. It now fails with `OYL_ERR_LIMIT`.
- `oyl_read_file` reads until end of file, rejects directories and reports
  read errors.
- Arena allocation is hardened against size overflow and misalignment.

### Performance

- Flow and JSON parsing is about 1.7× faster (112 → 193 MB/s on the
  generated JSON benchmark), and no longer slower than block YAML.
- Block scalars parse up to 5× faster and quoted scalars with escapes or
  line breaks up to 5.4×, copied a line or run at a time with SIMD.
- Oyl parses 1.7–13× faster than libyaml and libfyaml; see the README.
- Merge keys and alias resolution no longer slow down with the square of
  the number of anchors or documents. Anchor binding cleared a table sized
  for the whole stream at every document, and alias lookups scanned every
  anchor in the stream. On a 50 MB stream of 7,300 documents with anchors,
  merge keys take 0.7 s instead of 12.7 s and alias resolution 0.9 s
  instead of 18 s; on the same content as one document, alias resolution
  takes 0.8 s instead of 5.7 s.
- Memory follows the largest document instead of the whole stream. One
  anchor near the start of a stream, or merge keys, alias resolution or a
  schema, used to hold every event of the rest of the stream at once. A
  10 MB stream of 1,476 documents now peaks at 15 MB instead of 124 MB
  (228 MB with merge keys); a 50 MB one at 70 MB instead of 0.6–1.2 GB,
  and twice as fast.

### Conformance and testing

- All 308 valid YAML Test Suite cases produce the expected events and all
  94 invalid cases are rejected, in both parser modes, and every valid case
  round-trips through the emitter in all three output styles.
- CI builds and tests with GCC and Clang on Linux and macOS, runs the tests
  under AddressSanitizer and UndefinedBehaviorSanitizer, and fuzzes every
  push; ClusterFuzzLite fuzzes for hours a day.

## Earlier releases

Releases before 1.0 were published as yam. 0.3.1 added Arch, Debian and
RPM packaging and runtime selection of the SIMD scanner; 0.3.0 and earlier
are in the git history (`git log v0.3.1`).
