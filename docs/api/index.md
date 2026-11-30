# Oyl API Reference

Header: `#include "oyl/oyl.h"`

All types, constants, and functions are prefixed with `oyl_` or `OYL_`.
Memory is managed through arenas -- allocate an arena, pass it to
constructors, and free it when done. No per-object cleanup needed except
for the parser, scanner, and emitter handles themselves.

**ABI stability.** Tokens and events are allocated only by the library and
read through `const` pointers; schemas and emitter options are opaque and
set through functions. New fields and options can therefore be added
without breaking compiled programs. `oyl_str` and `oyl_mark` are plain
value types that will not change. Only the functions declared in `oyl.h`
are exported from the shared library.

---

## Core Types

### oyl_str

```c
typedef struct {
    const char *data;
    size_t      len;
} oyl_str;
```

Non-owning string view. Points into the input buffer or arena memory.
Not NUL-terminated. Valid until the arena is freed or reset.

| Macro | Description |
|-------|-------------|
| `OYL_STR_NULL` | Empty string view (`{NULL, 0}`). |
| `OYL_STR_LIT("text")` | Create from a string literal. |

### oyl_status

```c
OYL_OK           // success
OYL_ERR_MEMORY   // allocation failure
OYL_ERR_INPUT    // invalid input (NULL pointer, etc.)
OYL_ERR_SCAN     // malformed YAML
OYL_ERR_PARSE    // structural YAML error
OYL_ERR_EMIT     // invalid event sequence
OYL_ERR_LIMIT    // a safety limit was exceeded (events, depth, alias expansion)
```

Returned by parser, scanner, and emitter functions. Use
`oyl_status_str()` for a human-readable name.

### oyl_mark

```c
typedef struct {
    size_t offset;  // byte offset from start of input
    size_t line;    // 1-based
    size_t col;     // 1-based, in bytes
} oyl_mark;
```

### oyl_event

Read-only; events are owned by the parser (see `oyl_parse_next`).

```c
typedef struct {
    oyl_event_type   type;
    oyl_str          value;        // scalar text or alias name
    oyl_str          anchor;       // &anchor if present
    oyl_str          tag;          // !tag if present
    oyl_scalar_style scalar_style;
    bool             implicit;     // implicit doc start/end; a node's tag the schema gave
    bool             flow;         // true for {} / []
    oyl_mark         start;
    oyl_mark         end;
} oyl_event;
```

`start` and `end` give each event's extent in the input. Quoted scalars
include their quotes. A collection start spans the token that opens it:
`{`, `[`, a block sequence's first `-`, or the `?` or `:` of an explicit
entry; a block mapping opened by an ordinary key is zero width at that
key. `}` and `]` span the bracket; a block collection ends zero width
where the next token starts. A `---` or `...` spans the marker; an
implicit document start or end is zero width. On a node, `implicit` marks
a tag the parser's schema gave (`oyl_parser_set_schema`), as opposed to
one written.

Event types arrive in a well-formed stream:

```
STREAM_START
  (DOC_START node DOC_END)*
STREAM_END
```

Where *node* is one of:
- `SCALAR`
- `ALIAS`
- `MAPPING_START (key-node value-node)* MAPPING_END`
- `SEQUENCE_START node* SEQUENCE_END`

---

## Arena

The arena is a bump allocator. All memory from a parse session is freed
in one call.

| Function | Description |
|----------|-------------|
| `oyl_arena *oyl_arena_new(size_t cap)` | Create arena (min 4096 bytes). |
| `void *oyl_arena_alloc(arena, size, align)` | Allocate raw bytes. |
| `char *oyl_arena_dup(arena, src, len)` | Copy string into arena (NUL-terminated). |
| `void oyl_arena_reset(arena)` | Reset for reuse (keeps largest block). |
| `void oyl_arena_free(arena)` | Free arena and all allocations. |

---

## File Input

```c
oyl_str oyl_read_file(const char *path, oyl_arena *a);
```

Reads an entire file into the arena. Returns `.data = NULL` on failure.

---

## Parser

The parser is the primary API. It consumes YAML text and produces events.

### Lifecycle

```c
oyl_arena  *a = oyl_arena_new(4096);
oyl_parser *p = oyl_parser_new(input, len, a);

// configure before first oyl_parse_next() call
oyl_parser_set_schema(p, oyl_schema_core()); // optional: tag resolution
oyl_parser_set_merge(p, true);        // optional: expand << merge keys
oyl_parser_set_resolve(p, true);      // optional: inline *alias expansion
oyl_parser_set_max_events(p, 50000);  // optional: raise event limit

const oyl_event *evt;
while (oyl_parse_next(p, &evt) == OYL_OK) {
    if (evt->type == OYL_EVT_STREAM_END) break;
    // process evt...
}

oyl_parser_free(p);
oyl_arena_free(a);
```

`oyl_parse_next` sets `evt` to an event owned by the parser, valid until the
next call or `oyl_parser_free`; on error it is set to NULL. The event's
strings point into the input or the arena and outlive the event. After
`STREAM_END`, further calls return `OYL_EVT_NONE` events.

Events are produced incrementally as the input is consumed, except when
merge keys, alias resolution, a schema, directives, or node properties
require seeing a whole document first. Such documents are parsed one at a
time, so memory follows the largest document, not the stream; the
documents before an error are delivered before it.

### Input

The input is UTF-8; a leading byte order mark is skipped. Malformed UTF-8
is an error wherever it is: a stray byte, a sequence cut short, an overlong
form, a surrogate, anything past U+10FFFF. A C1 control but NEL, U+FFFE or
U+FFFF is an error outside a quoted scalar; quotes may hold them, as YAML
1.2 requires for JSON's sake. The error gives the byte's exact place. It
comes when the parser reaches that byte, so the documents before it are
delivered, and an earlier syntax error stands.

The first `oyl_parse_next` looks over the whole input for these, once,
with AVX2 or SSE4.2 where the CPU has them.

### Functions

| Function | Description |
|----------|-------------|
| `oyl_parser *oyl_parser_new(input, len, arena)` | Create parser. Input buffer must outlive parser. Returns NULL on alloc failure. |
| `oyl_status oyl_parse_next(p, const oyl_event **evt)` | Get next event (owned by the parser). |
| `void oyl_parser_set_schema(p, schema)` | Set tag schema for auto-resolution. The schema must outlive the parser. |
| `void oyl_parser_set_merge(p, bool)` | Enable `<<` merge key expansion, in YAML's merge order. The value must be a mapping, an alias to one, or a sequence of those, also through an alias. |
| `void oyl_parser_set_resolve(p, bool)` | Enable `*alias` inline expansion. An alias refers to the most recent preceding anchor in the same document; cyclic and unresolvable aliases are kept as ALIAS events. |
| `void oyl_parser_set_max_events(p, max)` | Set event limit (default 10,000; 0 = unlimited). |
| `void oyl_parser_set_max_depth(p, max)` | Set nesting depth limit (default 256; 0 = unlimited). |
| `const char *oyl_parser_error(p)` | Error message, or NULL. |
| `oyl_mark oyl_parser_error_mark(p)` | Error source location. |
| `void oyl_parser_free(p)` | Free parser (not the arena). |

### Safety Limits

The default limit of 10,000 events handles roughly 3,000-5,000 YAML
nodes (~100-200KB of dense YAML). Raise or disable it for larger files:

```c
oyl_parser_set_max_events(p, 100000);  // large files
oyl_parser_set_max_events(p, 0);       // no limit
```

Nesting is limited to 256 levels by default (`oyl_parser_set_max_depth`),
including nesting created by alias/merge expansion, and expansion is
bounded by the event limit. Exceeding any
limit returns `OYL_ERR_LIMIT`.

---

## Emitter

The emitter converts events back to YAML text.

### Lifecycle

```c
oyl_emitter *e = oyl_emitter_new(arena);     // block style, 2-space indent
oyl_emitter_set_style(e, OYL_EMIT_FLOW);     // optional
oyl_emitter_set_indent(e, 4);                // optional, 1-10

// re-emit parser events...
oyl_emit(e, evt);

// ...or build the stream yourself
oyl_emit_stream_start(e);
oyl_emit_document_start(e, true);
oyl_emit_scalar(e, OYL_STR_LIT("hello"), OYL_SCALAR_PLAIN, OYL_STR_NULL, OYL_STR_NULL);
oyl_emit_document_end(e, true);
oyl_emit_stream_end(e);

oyl_str output = oyl_emitter_output(e);
printf("%.*s", (int)output.len, output.data);

oyl_emitter_free(e);
```

Events must arrive in the order the parser produces them:
`STREAM_START (DOC_START node DOC_END)* STREAM_END`. Anchor and tag
arguments may be `OYL_STR_NULL`; tags are full tags (`tag:yaml.org,2002:str`,
written as `!!str`) or local tags (`!foo`).

A document's `%YAML` and `%TAG` directives aren't among its events. Give
them with `oyl_emit_yaml_directive` and `oyl_emit_tag_directive` before
its `oyl_emit_document_start`: the document then starts with `---`, and
the one before it ends with `...`. Its tags are written with its handles
where they fit (`!e!foo` under `%TAG !e! tag:example.com,2000:`), and with
`!` and `!!` only as its directives define them, otherwise verbatim
(`!<tag:yaml.org,2002:int>` under `%TAG !! tag:example.com,2000:`). To
re-emit a parsed document with its directives, pass what
`oyl_parser_yaml_version` and `oyl_parser_tag_directive` give at its
`DOC_START`:

```c
if (evt->type == OYL_EVT_DOC_START) {
    int major, minor;
    oyl_str handle, prefix;
    if (oyl_parser_yaml_version(p, &major, &minor))
        oyl_emit_yaml_directive(e, major, minor);
    for (int i = 0; oyl_parser_tag_directive(p, i, &handle, &prefix); i++)
        oyl_emit_tag_directive(e, handle, prefix);
}
oyl_emit(e, evt);
```

The emitter writes YAML 1.2, and writes no `%YAML` unless given one. A
document without it is YAML 1.2 to a YAML 1.2 reader; `%YAML 1.1` makes
Oyl read it by YAML 1.1's rules (see [Dialects](#dialects)). Other
readers differ: go-yaml v2 and v3 reject a `%YAML` other than 1.1, and
libyaml (PyYAML) reads YAML 1.1 whatever it says.

Events in another order (two roots, a mapping ended after a key, an end
that doesn't match its start, a directive inside a document or with no
document after it), anchor or alias names YAML can't hold (empty, or with
blanks, flow indicators or control characters), and directives YAML or
Oyl's parser can't take (`%YAML` not 1.x or given twice, a `%TAG` handle
given twice or not `!`, `!!` or `!name!`, more than 8, a handle of 16
bytes or a prefix written in 256 or more) are `OYL_ERR_EMIT`. An error is final: every later call returns it, and the
output so far may be incomplete.

What the emitter writes reads back as the events it was given:

- A document written without `---` (`implicit`) gets one all the same
  where YAML needs it: after a document that ended without `...`, and
  for an empty document.
- Characters YAML doesn't allow unescaped (control characters but tab and
  line feed, DEL, the C1 controls, U+FEFF, U+FFFE, U+FFFF), and NEL,
  U+2028 and U+2029, which YAML 1.1 readers take as line breaks, are
  written escaped in double quotes, whatever style was asked for. The
  emitter doesn't decode UTF-8: invalid UTF-8 is written as it is, and
  readers refuse it, Oyl's too.
- A mapping key longer than YAML allows an implicit key (1024
  characters, its anchor and tag included) is written explicit:
  `? key`, its value on the next line.
- In flow collections, plain text starting with `?` or `:` is quoted, as
  libyaml and libfyaml would read `[:x]` as a mapping.

### Writing as you go

The emitter keeps its output until asked for it. To write a stream of
many documents as it is made, holding one document at a time, take the
output between documents with `oyl_emitter_take`:

```c
oyl_str piece;
oyl_emit_stream_start(e);
for (...) {
    // emit one document, from oyl_emit_document_start to _end
    if (oyl_emitter_take(e, &piece) != OYL_OK) break;
    fwrite(piece.data, 1, piece.len, f);   // before the next call on e
}
if (oyl_emit_stream_end(e) == OYL_OK && oyl_emitter_take(e, &piece) == OYL_OK)
    fwrite(piece.data, 1, piece.len, f);
```

The pieces joined are exactly what `oyl_emitter_output` would give
without them; each ends with a line break. A piece points into the
emitter's own buffer, which the next call on the emitter writes over, so
write it out first. Inside a document, `oyl_emitter_take` is
`OYL_ERR_EMIT` and changes nothing: what the emitter writes there can
still change (a trailing space trimmed, a key made explicit). After a
take, `oyl_emitter_output` gives only what came after it.

### Styles

| Style | Description |
|-------|-------------|
| `OYL_EMIT_BLOCK` | Default indented block style. |
| `OYL_EMIT_FLOW` | Flow style (`{}` / `[]`). |
| `OYL_EMIT_MINIMAL` | Minimal whitespace. |

### Functions

| Function | Description |
|----------|-------------|
| `oyl_emitter *oyl_emitter_new(arena)` | Create emitter (block style, 2-space indent). |
| `void oyl_emitter_set_style(e, style)` | Set output style. |
| `void oyl_emitter_set_indent(e, n)` | Set spaces per indent level (1-10). |
| `oyl_status oyl_emit(e, evt)` | Re-emit an event from `oyl_parse_next`. |
| `oyl_emit_stream_start(e)` / `oyl_emit_stream_end(e)` | Stream boundaries. |
| `oyl_emit_yaml_directive(e, major, minor)` | `%YAML` for the next document. |
| `oyl_emit_tag_directive(e, handle, prefix)` | `%TAG` for the next document; its tags are written with the handle. |
| `oyl_emit_document_start(e, implicit)` / `oyl_emit_document_end(e, implicit)` | Document boundaries; `implicit` omits `---` / `...` (`---` where YAML allows). |
| `oyl_emit_scalar(e, value, style, anchor, tag)` | Scalar. Plain values are quoted only when needed to read back the same. |
| `oyl_emit_alias(e, name)` | Alias (`*name`). |
| `oyl_emit_mapping_start(e, anchor, tag, flow)` / `oyl_emit_mapping_end(e)` | Mapping; `flow` forces `{...}`. |
| `oyl_emit_sequence_start(e, anchor, tag, flow)` / `oyl_emit_sequence_end(e)` | Sequence; `flow` forces `[...]`. |
| `oyl_status oyl_emit_tree(e, tree)` | A tree as one document (see [Trees](#trees)). |
| `oyl_str oyl_emitter_output(e)` | The output so far (since the last take), copied into the arena. |
| `oyl_status oyl_emitter_take(e, &out)` | Between documents: the output since the last take, valid until the next call on the emitter. |
| `void oyl_emitter_free(e)` | Free emitter (not the arena). |

---

## Tag Schemas

Schemas resolve plain scalars to typed tags per YAML 1.2 Chapter 10, and
give their values. A schema is an ordered list of rules, each a tag bound
to a parser: a plain scalar takes the tag of the first rule whose parser
accepts it, and that parser gives its value. Schema is opt-in -- without
one, scalars have no tag. `oyl_schema` is opaque; presets are static,
built schemas live in the builder's arena.

```c
oyl_str tag = oyl_schema_resolve(oyl_schema_core(), OYL_STR_LIT("42"),
                                 OYL_SCALAR_PLAIN);   // tag:yaml.org,2002:int
```

### Presets

| Function | Resolves |
|----------|----------|
| `oyl_schema_failsafe()` | Everything is `!!str` / `!!seq` / `!!map`. |
| `oyl_schema_json()` | `null`, `true`/`false`, integers, floats. |
| `oyl_schema_core()` | JSON + `Null`/`NULL`/`~`, `True`/`TRUE`, `0x`/`0o` ints. |
| `oyl_schema_yaml11()` | YAML 1.1's types as PyYAML reads them: `yes`/`no`/`on`/`off` booleans (not `y`/`n`), `0b` binary, `0`-octal, base 60, underscores, floats with a dot, timestamps, `<<` as `!!merge` and `=` as `!!value`; an explicit tag reads its scalar as PyYAML's constructor does (`!!float 1` is 1.0), and a timestamp that doesn't exist (`2001-02-29`) has no value (`OYL_ERR_PARSE`), as PyYAML refuses it. |
| `oyl_schema_goyaml2()` | go-yaml v2's types, as Kubernetes reads YAML: `yes`/`no`/`on`/`off`/`y`/`n` booleans, `0777` octal, `0b` binary (`0b-101` too), underscores in numbers, an int beyond 64 bits as a float, timestamps; an explicit `!!float` takes an int, as in go-yaml v2 (`!!float 017` is 15). Keys are what go-yaml v2 hands a program: a timestamp, or a scalar of a tag go-yaml v2 doesn't resolve, is the string of its text, and a `!!binary` one the string of the bytes it decodes to, so `2001-01-01` and `"2001-01-01"` are one key, as are `!foo x` and `x`, and `!!binary eA==` and `x`. |

The JSON preset shares Core's number rules, so it accepts more than YAML
1.2's JSON schema (`+1`, `01`, `0x1F`, `.inf`), and other plain scalars
resolve to `!!str` rather than being an error.

### Values

```c
oyl_value v;
if (oyl_schema_value(oyl_schema_goyaml2(), evt, &v) == OYL_OK && v.kind == OYL_VALUE_INT)
    printf("%lld\n", (long long)v.as.i);   // 0777 -> 511
```

`oyl_schema_value(schema, scalar, &v)` parses a scalar event. An untagged
scalar (no schema on the parser, which keeps the faster incremental
parser) is resolved first; a tagged one, resolved or explicit, is parsed
by its tag's rules, and `OYL_ERR_PARSE` means none accepts it
(`!!int "abc"`). A tag with no rules (`!!str`, `!foo`) gives the text.
`oyl_schema_value_of(schema, text, style, tag, &v)` does the same for a
scalar given by its parts (an empty tag for untagged), for bindings.

| Kind | Field | Holds |
|------|-------|-------|
| `OYL_VALUE_NULL` | | |
| `OYL_VALUE_BOOL` | `as.b` | |
| `OYL_VALUE_INT` | `as.i` | an `int64_t` |
| `OYL_VALUE_UINT` | `as.u` | above `INT64_MAX`, up to `UINT64_MAX` |
| `OYL_VALUE_FLOAT` | `as.f` | a `double`, including inf and NaN |
| `OYL_VALUE_STR` | `as.s` | text: strings, timestamps, and in Core an int beyond 64 bits |

Kinds may be added at the end; treat one you don't know as text.

### Tag Constants

```c
OYL_TAG_NULL    // "tag:yaml.org,2002:null"
OYL_TAG_BOOL    // "tag:yaml.org,2002:bool"
OYL_TAG_INT     // "tag:yaml.org,2002:int"
OYL_TAG_FLOAT   // "tag:yaml.org,2002:float"
OYL_TAG_STR     // "tag:yaml.org,2002:str"
OYL_TAG_SEQ     // "tag:yaml.org,2002:seq"
OYL_TAG_MAP     // "tag:yaml.org,2002:map"
OYL_TAG_MERGE   // "tag:yaml.org,2002:merge"
OYL_TAG_TIMESTAMP // "tag:yaml.org,2002:timestamp"
OYL_TAG_VALUE   // "tag:yaml.org,2002:value"  (YAML 1.1's = key)
OYL_TAG_BINARY  // "tag:yaml.org,2002:binary" (base64, decoded by oyl_parse_json)
```

### Custom Schemas

```c
oyl_schema_builder *b = oyl_schema_builder_new(arena);

oyl_schema_builder_add_nulls(b, (const char*[]){"null", "~"}, 2);
oyl_schema_builder_add_bools(b,
    (const char*[]){"true", "yes"}, 2,
    (const char*[]){"false", "no"}, 2);
oyl_schema_builder_add_int(b);
oyl_schema_builder_add_float(b);

const oyl_schema *schema = oyl_schema_builder_finish(b);  // lives in the arena
oyl_schema_builder_free(b);

oyl_parser_set_schema(parser, schema);
```

The built-in int and float parsers take dialect flags, and any tag can be
bound to your own parser, including a built-in one, which redefines it:

```c
static bool parse_semver(oyl_str text, oyl_value *out, void *user) {
    /* accept "1.2.3": fill *out and return true; otherwise return false */
}

oyl_schema_builder_add_type(b, OYL_STR_LIT("!semver"), parse_semver, NULL);
oyl_schema_builder_add_int_flags(b, OYL_INT_SIGN | OYL_INT_HEX | OYL_INT_UNDERSCORE);
oyl_schema_builder_add_float_flags(b, OYL_FLOAT_CORE);
```

| Int flag | Accepts |
|----------|---------|
| `OYL_INT_SIGN` | `+` or `-` before decimal digits |
| `OYL_INT_HEX`, `OYL_INT_OCT`, `OYL_INT_BIN` | `0x1F`, `0o17`, `0b101` |
| `OYL_INT_OCT_ZERO` | `017`: a leading zero means octal |
| `OYL_INT_PREFIX_CASE` | `0X`, `0O` and `0B` as well |
| `OYL_INT_SIGN_PREFIX` | a sign before a prefix: `-0x1F` |
| `OYL_INT_UNDERSCORE` | underscores anywhere but first: `1_000` |
| `OYL_INT_RANGE` | declines a value beyond 64 bits (otherwise it is text) |
| `OYL_INT_CORE` | the Core schema's ints |

| Float flag | Accepts |
|------------|---------|
| (always) | `[-+]?(.D+\|D+(.D*)?)([eE][-+]?D+)?` with a dot or an exponent |
| `OYL_FLOAT_SPECIALS` | `.inf`, `.Inf`, `.INF` (signed), `.nan`, `.NaN`, `.NAN` |
| `OYL_FLOAT_DIGITS` | digits alone |
| `OYL_FLOAT_UNDERSCORE` | underscores as go-yaml v2 allows them |
| `OYL_FLOAT_RANGE` | declines a value too large for a double |
| `OYL_FLOAT_CORE` | the Core schema's floats |

| Function | Description |
|----------|-------------|
| `oyl_schema_builder_new(arena)` | Create builder. |
| `oyl_schema_builder_add(b, match, pattern, tag)` | Add a resolution rule. |
| `oyl_schema_builder_add_bools(b, true_terms, n, false_terms, n)` | Add boolean rules. |
| `oyl_schema_builder_add_nulls(b, terms, n)` | Add null rules. |
| `oyl_schema_builder_add_int(b)` | Add built-in integer matcher. |
| `oyl_schema_builder_add_float(b)` | Add built-in float matcher. |
| `oyl_schema_builder_add_int_flags(b, flags)` | Add the int parser with `OYL_INT_` flags. |
| `oyl_schema_builder_add_float_flags(b, flags)` | Add the float parser with `OYL_FLOAT_` flags. |
| `oyl_schema_builder_add_type(b, tag, parse, user)` | Bind a tag to a custom parser. |
| `oyl_schema_builder_finish(b)` | Finalize schema (copied into the arena; NULL on allocation failure). |
| `oyl_schema_builder_free(b)` | Free builder. |

---

## Dialects

```c
oyl_parser_set_dialect(p, oyl_dialect_goyaml2());             // the default
oyl_parser_add_dialect(p, d, "1.1", NULL);                     // for %YAML 1.1
oyl_parser_add_dialect(p, d, NULL, "tag:acme.com,2026:");      // for %TAG !! tag:acme.com,2026:
oyl_parser_set_warn(p, on_warning, user);
```

A dialect bundles a schema, syntax leniencies (`OYL_SYNTAX_`) and a merge
order (`OYL_MERGE_NONE`, `_YAML`, `_ORDERED`), and is a dialect of one YAML
version. A document's dialect: the one registered for its `%TAG !!`
prefix; else, if it has a `%YAML` version, the one registered for that
version, else the default if it is of that version, else the built-in one
(1.1 is `oyl_dialect_yaml11()`, with PyYAML's types and merge, 1.2
`oyl_dialect_yaml12()`; other 1.x versions read as 1.2 with a warning);
else the default. The document picks the version, the program the dialect
for each: `%YAML 1.1` keeps a go-yaml v2 default (a 1.1 dialect). The
default is `oyl_parser_set_dialect`'s, else YAML 1.2 with the schema of
`oyl_parser_set_schema`, which `%YAML 1.2` keeps. With tag resolution on (a
schema set), events are tagged by the document's dialect.

| Function | Description |
|----------|-------------|
| `oyl_dialect_new(arena, version, schema, syntax, merge)` | Build a dialect of a version (`"1.2"`). |
| `oyl_dialect_yaml12()`, `_yaml11()`, `_goyaml2()` | The built-in ones (go-yaml v2's is of 1.1). |
| `oyl_dialect_schema(d)`, `_syntax(d)`, `_merge(d)` | Its parts. |
| `oyl_dialect_version(d, &major, &minor)` | Its version. |
| `oyl_parser_set_dialect(p, d)` | The default dialect. |
| `oyl_parser_add_dialect(p, d, version, prefix)` | Let documents choose `d` by `%YAML` or `%TAG !!`. |
| `oyl_parser_document_dialect(p)` | The dialect of the document an `OYL_EVT_DOC_START` begins (ask then). |
| `oyl_parser_yaml_version(p, &major, &minor)` | Likewise its `%YAML` version. |
| `oyl_parser_tag_directive(p, i, &handle, &prefix)` | Likewise its `%TAG` directive `i` (from 0), the prefix with %-escapes decoded. |
| `oyl_parser_set_warn(p, fn, user)` | Receive warnings. |

| Syntax flag | Effect |
|-------------|--------|
| `OYL_SYNTAX_SQUOTE_ESCAPE` | `\'` in double quotes is `'` (go-yaml v2) |
| `OYL_SYNTAX_EOF_NO_BREAK` | a block scalar ending the input gets no final line feed (libyaml, so PyYAML and go-yaml v2) |
| `OYL_SYNTAX_YAML11_ONLY` | `%YAML` other than 1.1 is an error, in the default dialect for every document but one choosing a registered dialect (go-yaml v2) |
| `OYL_SYNTAX_FLOW_INDENT` | a quoted scalar's or flow collection's later lines needn't be indented past the block it sits in, and a tab may indent them: `[a,\nb]` (libyaml, so PyYAML and go-yaml v2) |
| `OYL_SYNTAX_GOYAML2` | all four: go-yaml v2's |

Warnings (`oyl_warning`): `OYL_WARN_YAML_VERSION`, `OYL_WARN_DIALECT` (a
`%TAG !!` prefix with no dialect), `OYL_WARN_LENIENCY`,
`OYL_WARN_MERGE_ORDER` (go-yaml v2's merge order overrode a written key, in
`oyl_parse_json`). Each is reported once, though the parser re-reads input
internally when it falls back to its eager mode.

---

## JSON

```c
oyl_str json;
oyl_status st = oyl_parse_json(parser, oyl_schema_goyaml2(), OYL_JSON_KUBERNETES, &json);
```

`oyl_parse_json(p, schema, flags, &json)` reads the parser's next document
and writes it as JSON in the parser's arena, scalars typed by `schema`.
With `schema` NULL, the document's dialect types them (see
[Dialects](#dialects)), and its merge order takes the place of the
`MERGE` flags: YAML 1.2's dialect expands merges even without
`OYL_JSON_MERGE`, go-yaml v2's in its order, and one without merges
(`OYL_MERGE_NONE`) keeps `<<` as a key whatever the flags say. At the end
of the stream it returns `OYL_OK` with an empty `json`. Errors are
reported like parse errors (`oyl_parser_error`, `oyl_parser_error_mark`):
`OYL_ERR_PARSE` for what the schema rejects or JSON can't hold,
`OYL_ERR_LIMIT` for too much aliasing (go-yaml v2's ratio, counted as
go-yaml v2 counts it), merging or nesting (the parser's depth limit,
counted through aliases and chained merges). Every node is checked as
decoding checks it, since go-yaml v2 and PyYAML decode even the value of
a key set again later: a scalar its tag rejects (`!!int "abc"`), a
collection as a key, a merge of what isn't a mapping, an unknown anchor.
What only JSON can't hold (a null or uint64 key, inf or NaN) fails only
where it would be written. In YAML's merge, each mapping merged, and
each sequence of them merged through an alias, is worked out once, within
the bound the parser puts on merges for events with `max_events` off. Leave the parser's own merge and alias resolution
off.

| Flag | Effect |
|------|--------|
| `OYL_JSON_MERGE` | expand `<<` merge keys; keys written in the mapping win (YAML's merge) |
| `OYL_JSON_MERGE_ORDER` | with `MERGE`, go-yaml v2's order: a merge overrides the keys before it |
| `OYL_JSON_STRICT` | a key set twice in any mapping is an error (`YAMLToJSONStrict`), as are two keys that become one string (`1` and `"1"`, which `YAMLToJSONStrict` keeps one of at random) |
| `OYL_JSON_KUBERNETES` | `MERGE \| MERGE_ORDER`: with `oyl_schema_goyaml2()`, `sigs.k8s.io/yaml`'s `YAMLToJSON` |

Output: keys sorted by their bytes, the last of a repeated key winning
(`-0.0` and `0.0` are one key, as in Go, written as the last one is);
`<`, `>`, `&`, U+2028 and U+2029 escaped, invalid UTF-8 as U+FFFD; floats
in their shortest form, plain from 1e-6 to 1e21 and e notation outside;
float keys in go-yaml's 32-bit form (`1e+06`); `!!binary` decoded;
timestamps as strings.

---

## Trees

```c
oyl_tree *tree;
oyl_status st = oyl_parse_tree(parser, &tree);   /* NULL at the end of the stream */
...
oyl_tree_free(tree);
```

`oyl_parse_tree(p, &tree)` reads the parser's next document into memory.
The parser's settings apply (dialects, limits, warnings); leave its own
merge and alias resolution off. Errors are reported like parse errors:
the parser's own, `OYL_ERR_PARSE` for an alias to an unknown anchor, and
`OYL_ERR_LIMIT` for a document over 4 GB or 4 billion nodes. The input,
and a schema or dialect given to the parser, must outlive the tree; the
parser need not. A finished tree is read-only; threads may share it.

### Nodes

A tree's nodes are in document order (the order of the parser's events);
the root is node 0. A collection stores the size of its subtree instead of
links: its first child is the next node, the next sibling of node `i` is
`i + span`, and a mapping's children alternate key, value. The layout is
fixed, so programs and bindings can read the array directly.

| Field | Meaning |
|-------|---------|
| `text` | scalar: where its text starts; alias: its anchor's name |
| `len` | scalar, alias: the text's length; sequence: items; mapping: pairs |
| `span` | nodes in its subtree, itself included |
| `parent` | how far back its parent is (0 for the root) |
| `props` | its tag and anchor, an index into `oyl_tree_props` (0: none); an alias: the node it refers to |
| `start`, `end` | where it starts and ends; a block collection ends where its last child does |
| `kind` | `OYL_NODE_SCALAR`, `_SEQUENCE`, `_MAPPING`, `_ALIAS` |
| `style` | a scalar's `oyl_scalar_style` |
| `type` | an untagged plain scalar's type in the document's schema; read it through `oyl_node_tag` and `oyl_node_value` |
| `flags` | `OYL_NODE_POOLED` (text in the pool), `OYL_NODE_KEY` (a mapping key), `OYL_NODE_FLOW` |

Positions are offsets from the document's start (`oyl_tree_base`), in the
input, except text in the pool (`oyl_tree_pool`): what the parser rewrote
(escapes, folded lines), tags and anchor names.

### Functions

| Function | Returns |
|----------|---------|
| `oyl_tree_nodes(t, &count)` | the node array |
| `oyl_tree_props(t, &count)` | tags and anchors (`oyl_node_props`: pool offsets and lengths; entry 0 unused) |
| `oyl_tree_pool(t)` | the pool |
| `oyl_tree_base(t)` | where the document starts in the input |
| `oyl_tree_dialect(t)` | the document's dialect, which typed its scalars |
| `oyl_tree_yaml_version(t, &major, &minor)` | the document's `%YAML` version, if it has one |
| `oyl_tree_tag_directive(t, i, &handle, &prefix)` | its `%TAG` directive `i` (from 0), as the parser gives it |
| `oyl_node_text(t, i)` | a scalar's text, or an alias's anchor name |
| `oyl_node_tag(t, i)` | the tag written, else the one the dialect resolves |
| `oyl_node_anchor(t, i)` | the anchor name, or empty |
| `oyl_node_value(t, i, &v)` | a scalar's value, through aliases (as `oyl_schema_value`) |
| `oyl_node_mark(t, i)` | where it starts: offset, line and column |
| `oyl_node_target(t, i)` | the node an alias refers to; any other node is itself |
| `oyl_node_get(t, map, key)` | the value of a key, or `OYL_NO_NODE` |
| `oyl_node_get_value(t, map, &v)` | the same, the key given by its value |
| `oyl_node_at(t, seq, k)` | item `k`, or `OYL_NO_NODE` |
| `oyl_node_entries(t, map, flags, arena, &pairs, &n)` | a mapping's pairs as a program sees them |

`oyl_node_get` and `oyl_node_at` follow an alias given as the collection.
Keys are equal when their tags and values are, as YAML compares them
(YAML 1.2.2 §3.2.1.3): `0x50` and `80` are one key, `80` and `"80"` two,
and so are `true` and `True` one. With go-yaml v2's types a key is what
go-yaml v2 hands a program: a timestamp, or a scalar of a tag go-yaml v2
doesn't resolve (not `!!str`, `!!bool`, `!!int`, `!!float`, `!!null` or
`!!timestamp`), is the string of its text, and a `!!binary` one the string
of the bytes it decodes to. So `2001-01-01` and `"2001-01-01"` are one key
too, as are `!foo x` and `x`, and `!!binary eA==` and `x`; a `!!binary`
that isn't base64, which go-yaml v2 refuses, keeps its tag. With PyYAML's
types keys are equal as Python's `==` has them: `on`, `1` and `1.0` are one
key, so are `0.0` and `off`, and a timestamp is its instant
(`2001-01-01T00:00:00Z` and `2000-12-31 19:00:00 -5` are one), apart from a
date and from one without a zone. An int beyond 64 bits compares by its
text. `oyl_node_get` looks `key` up as a
string, and when the mapping has no such string, as the key a scalar
written `key` is, so `"80"` finds `80`. `oyl_node_get_value` takes the
key as an `oyl_value`, a scalar of its kind's tag (`!!null`, `!!bool`,
`!!int`, `!!float`, or for text `!!str`), so the int 80 finds `80` and
`0x50` but not `"80"`. A key written twice gives its last value. `<<`
merges apply in the order of the
document's dialect: in YAML's, keys written in the mapping win, then the
merges, a later `<<` over an earlier one and a sequence's earlier items
over its later ones, as in PyYAML; in go-yaml v2's, a merge overrides the
keys before it. A `<<` whose value can't be merged (not a mapping, an
alias to one, or a sequence of those, which YAML's merge also takes
through an alias; or the mapping itself) is an ordinary key.

`oyl_node_entries` gives the same view as an array of `oyl_pair` (`key`,
`value`) allocated in `arena`: merges applied, each key once, in the
order keys first appear. Collection keys are all kept.
`OYL_ENTRIES_STRICT` makes a key written twice an error, as YAML has it
(`OYL_ERR_PARSE`, with `*n` the first key written again): `true` and
`True` are a repeat, `1` and `"1"` aren't.

The merges are worked out as the tree is built, each mapping's pairs from
those of the mappings it merges directly, so each mapping merged is worked
out once however the merges nest (a chain of anchors each merging the one
before twice has 2^n paths to its start), and reading a mapping costs its
pairs. The work is bounded as the parser's merges for events are with
`max_events` off. Past the bound nothing is kept: `oyl_node_entries` gives
`OYL_ERR_LIMIT` for a mapping that merges, and `oyl_node_get` walks the
merges, visiting each mapping once, at most the size of the tree.

An alias may refer to a collection that contains it (YAML allows cycles):
code that expands aliases has to check (`target <= i < target + span`).

### Writing a tree

`oyl_emit_tree(e, tree)` emits a tree as one document, between
`oyl_emit_stream_start` and `oyl_emit_stream_end`:

```c
oyl_emit_stream_start(e);
while (oyl_parse_tree(p, &tree) == OYL_OK && tree) {
    oyl_emit_tree(e, tree);
    oyl_tree_free(tree);
}
oyl_emit_stream_end(e);
```

It writes what emitting the document's events writes: the same styles,
anchors, aliases and `<<` keys, its `%YAML` and `%TAG` directives, and
`---` and `...` where the document had them. Directives given for it
first (`oyl_emit_yaml_directive`, `oyl_emit_tag_directive`) take the
place of its own. The one difference is a parser with a schema
(`oyl_parser_set_schema`): its events tag every node, marking the tags
the schema gave `implicit`, and the tree keeps only the tags written, so
`a: 1` comes out as `a: 1`, not `a: !!int 1`.

---

## Upgrade

```c
oyl_parser *p = oyl_parser_new(yaml, len, arena);
oyl_parser_set_dialect(p, oyl_dialect_yaml11());   // the file's reader; unset: unknown
oyl_str out;
const oyl_fix *fixes;
size_t n;
oyl_status st = oyl_upgrade(p, 0, &out, &fixes, &n);
```

`oyl_upgrade(p, flags, &out, &fixes, &n)` makes the rest of the parser's
stream, a YAML 1.1 file, read the same in YAML 1.2, rewriting only what a
1.2 reader would read otherwise and keeping every other byte. The
parser's default dialect names the reader (`oyl_dialect_yaml11()` for
PyYAML, `oyl_dialect_goyaml2()`, or a program's): afterwards the file reads
the same in it and in 1.2. Left at YAML 1.2, the default, the reader is
unknown: what PyYAML and go-yaml v2 read alike is fixed, what they read
otherwise is reported, unless the file rules one out (`\'` is an error to
PyYAML, `%YAML 1.2` to go-yaml v2). A document choosing YAML 1.2 by its
directives is left alone. `out` and `fixes` are in the parser's arena;
errors are reported as parse errors. The output is read again in each
reader and in YAML 1.2: if any scalar reads otherwise than decided, the
call fails (`OYL_ERR_PARSE`) instead of returning it. Merges too costly to
check, past a bound that grows with the document as a tree's does, are
`OYL_ERR_LIMIT`: the time the upgrade takes grows with the file's size, not
faster.

| Flag | Effect |
|------|--------|
| `OYL_UPGRADE_KEYS_KEEP_VALUE` | keys keep the reader's value too (default: their text, as YAML 1.2 reads it) |
| `OYL_UPGRADE_VALUES_KEEP_TEXT` | values keep YAML 1.2's reading too (default: the reader's value) |
| `OYL_UPGRADE_TIMESTAMPS_TEXT` | a timestamp's value is its text, as go-yaml v2 hands it over (implied by `oyl_dialect_goyaml2()`) |

Each `oyl_fix` has its `kind`, the `mark` and text (`before`) in the
input, what replaced it (`after`), whether it was `fixed` or only
reported, and a `message` saying what each reader reads:

| Kind | What |
|------|------|
| `OYL_FIX_SCALAR` | a scalar YAML 1.2 reads otherwise: `true`, `!!int 0o755`, `"on"`, `1.0e+30`, `!!timestamp 2001-12-14` |
| `OYL_FIX_DIRECTIVE` | `%YAML 1.1`, removed |
| `OYL_FIX_ESCAPE` | `\'` in double quotes (go-yaml v2's), the backslash removed |
| `OYL_FIX_CHOMP` | a block scalar ending the input without a line break: `\|-` (or a line break added) |
| `OYL_FIX_MERGE` | a key go-yaml v2's merge overrides, commented out |
| `OYL_FIX_INDENT` | a quoted scalar's or flow collection's line not indented past its block, indented |
| `OYL_FIX_BREAK` | a NEL, LS or PS: a line break to PyYAML and go-yaml v2, a character to YAML 1.2; reported only |

Some of what libyaml's scanner reads otherwise than YAML 1.2 is reported
and left, not modelled: in a flow collection, a `?` or `:` starting plain
text (`[?yes]` is a mapping to PyYAML), and to go-yaml v2 a `:` after plain
text with no blank after it (`{on:}` has the key `on:`); and NEL, LS and
PS anywhere.

PyYAML's merge is modelled as YAML 1.1's merge type has it: a mapping's own
keys win, then the earlier merges. PyYAML 6.0.4 drops a merged key already
seen by the identity of its Python string, not its value, and Python keeps
one copy of each one-character string: so in `<<: [*x, *y]`, or with `<<`
twice, a key both give is the first one's value when it is one character
and the later one's when it is longer. The upgrade doesn't follow this; a
key rewritten to one character (`0b1` to `1`, under
`OYL_UPGRADE_KEYS_KEEP_VALUE`) in mappings merged that way can change which
value PyYAML gives.

---

## Scanner

Low-level tokenizer. Most users should use the parser instead.

| Function | Description |
|----------|-------------|
| `oyl_scanner *oyl_scanner_new(input, len, arena)` | Create scanner. |
| `oyl_status oyl_scan_next(s, const oyl_token **tok)` | Get next token (owned by the scanner, valid until the next call; NULL on error). An error is final: later calls return it again. |
| `const char *oyl_scanner_error(s)` | Error message, or NULL. |
| `oyl_mark oyl_scanner_error_mark(s)` | Error location. |
| `void oyl_scanner_free(s)` | Free scanner. |

### Token Types

| Token | YAML |
|-------|------|
| `OYL_TOK_STREAM_START` / `_END` | Stream boundaries. |
| `OYL_TOK_DOC_START` / `_END` | `---` / `...` |
| `OYL_TOK_BLOCK_SEQ_ENTRY` | `-` |
| `OYL_TOK_BLOCK_MAP_KEY` | `?` |
| `OYL_TOK_BLOCK_MAP_VALUE` | `:` |
| `OYL_TOK_FLOW_SEQ_START` / `_END` | `[` / `]` |
| `OYL_TOK_FLOW_MAP_START` / `_END` | `{` / `}` |
| `OYL_TOK_FLOW_ENTRY` | `,` |
| `OYL_TOK_SCALAR` | Scalar value (any style). |
| `OYL_TOK_TAG` | `!tag` or `!!type` |
| `OYL_TOK_ANCHOR` | `&name` |
| `OYL_TOK_ALIAS` | `*name` |
| `OYL_TOK_DIRECTIVE` | `%YAML` / `%TAG` line (value is the whole line) |

---

## Convenience

```c
const char *oyl_status_str(oyl_status s);
const char *oyl_token_type_str(oyl_token_type t);
const char *oyl_event_type_str(oyl_event_type t);
```

Return static strings like `"ok"`, `"SCALAR"`, `"MAPPING_START"`, etc.
