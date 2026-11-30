/*
 * fuzz_parser.c — libFuzzer harness for the oyl parser.
 *
 * The first input byte selects options: bit 0 merge keys, bit 1 alias
 * resolution, bit 2 core schema, bits 3-4 emitter style, bit 5 go-yaml
 * v2's dialect, bits 6-7 the upgrade's reader; to the upgrade, bits 0 and
 * 1 are KEYS_KEEP_VALUE and VALUES_KEEP_TEXT. So both the
 * default incremental parser and the eager path used by merge/resolve are
 * exercised. The remaining bytes are copied into an exact-size heap buffer
 * — not NUL-terminated — so any read past the end of the input is caught
 * by ASAN. The arena is recreated per iteration so we don't lose coverage
 * of arena init/teardown.
 *
 * Malformed UTF-8 stops a parse where it is, so most of what a fuzzer
 * writes would get no further: once the text as written has been checked
 * (below), each malformed byte is replaced with a letter, and the rest
 * of the harness works on that.
 *
 * Besides crashes, the harness traps if:
 *  - the implementations of oyl_find_unprintable disagree;
 *  - text with malformed UTF-8 parses, the error comes after its first
 *    byte, or an event holds or passes it; or text that parses has a
 *    character quotes alone may hold (a C1 control, U+FFFE, U+FFFF)
 *    outside a quoted scalar;
 *  - the parser emits more events than its event limit allows (a safety
 *    limit was bypassed), or ends a stream that parses without STREAM_END;
 *  - input that parses is emitted as YAML that doesn't parse back to the
 *    same meaning (event types, values, anchors, tags, alias names, and
 *    for untagged scalars their core schema type);
 *  - the incremental parser and the eager one disagree on whether the
 *    input parses, or on any field of any event, marks included;
 *  - a document's tree, walked in node order, doesn't give the parser's
 *    events (kinds, text, styles, tags, anchors, marks), its structure is
 *    inconsistent, its typed values differ from the schema's, its
 *    lookups disagree with its mappings' entries, or its lookups with the
 *    merges worked out disagree with those walking them;
 *  - the output taken after each document (oyl_emitter_take) isn't,
 *    joined, the output written without taking it;
 *  - oyl_upgrade's check of its output fails (a scalar reads otherwise in
 *    a reader or YAML 1.2 than it decided, or its fixes overlap), or
 *    upgrading its output changes anything more;
 *  - read from outside oyl_upgrade (upgrade_reads.h), a mapping has other
 *    values to a reader of the source after the upgrade, a value another
 *    value, or with nothing left the output reads otherwise in YAML 1.2;
 *  - a limit does more than stop a read. Each input sets limits by what it
 *    takes itself, just under, at or just over: a read under them ends as it
 *    does without them or with OYL_ERR_LIMIT, gives the same if it ends well,
 *    and an event limit it doesn't reach doesn't stop it.
 *
 * Build (via `just fuzz`):
 *   clang -fsanitize=fuzzer,address,undefined -g -O1 -Iinclude \
 *         fuzz/fuzz_parser.c src/oyl_*.c -o build/fuzz_parser
 *
 * Run:
 *   ./build/fuzz_parser -max_total_time=60 \
 *       -artifact_prefix=fuzz/crashes/ fuzz/corpus
 *
 * Crash/oom inputs land under fuzz/crashes/; the corpus grows under
 * fuzz/corpus/ and is gitignored.
 */

#include "oyl/oyl.h"
#include "../src/oyl_simd.h"
#include "upgrade_reads.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_EVENTS 10000

/* oyl_internal.h: forget a tree's merges worked out, as if too costly, so
 * lookups walk them */
void oyl_tree_forget_merges(oyl_tree *t);

/* Append a canonical form of one event (see test_yaml_suite.c). */
static void canon(const oyl_event *e, char **buf, size_t *len, size_t *cap) {
    if (e->type == OYL_EVT_STREAM_START || e->type == OYL_EVT_STREAM_END) return;
    char head[64];
    int n = snprintf(head, sizeof head, "%d|%zu|%zu|", (int)e->type,
                     e->anchor.len, e->tag.len);
    size_t need = (size_t)n + e->anchor.len + e->tag.len + e->value.len + 16;
    if (*len + need > *cap) {
        size_t nc = (*cap + need) * 2;
        char *nb = realloc(*buf, nc);
        if (!nb) abort();
        *buf = nb;
        *cap = nc;
    }
    char *o = *buf + *len;
    memcpy(o, head, (size_t)n); o += n;
    if (e->anchor.len) { memcpy(o, e->anchor.data, e->anchor.len); o += e->anchor.len; }
    if (e->tag.len) { memcpy(o, e->tag.data, e->tag.len); o += e->tag.len; }
    if (e->type == OYL_EVT_SCALAR || e->type == OYL_EVT_ALIAS) {
        bool untagged = !e->tag.len;
        bool plain = e->scalar_style == OYL_SCALAR_PLAIN;
        if (e->type == OYL_EVT_SCALAR && untagged && plain &&
            (e->value.len == 0 || (e->value.len == 1 && e->value.data[0] == '~'))) {
            *o++ = '~';                         /* both mean null */
        } else {
            if (e->type == OYL_EVT_SCALAR && untagged) {
                oyl_str t = oyl_schema_resolve(oyl_schema_core(), e->value, e->scalar_style);
                *o++ = t.data[t.len - 2];       /* last letters differ per type */
                *o++ = t.data[t.len - 1];
            }
            if (e->value.len) { memcpy(o, e->value.data, e->value.len); o += e->value.len; }
        }
    }
    *o++ = '\n';
    *len = (size_t)(o - *buf);
}

static bool tag_is(oyl_str a, oyl_str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

/* The value API on every scalar: an untagged plain scalar always has a
 * value, of the kind its resolved tag says (an int beyond 64 bits is
 * text) */
static void check_values(const oyl_event *e) {
    const oyl_schema *schemas[] = { oyl_schema_core(), oyl_schema_goyaml2() };
    for (size_t i = 0; i < sizeof schemas / sizeof schemas[0]; i++) {
        oyl_value v;
        oyl_status st = oyl_schema_value(schemas[i], e, &v);
        if (e->tag.len || e->scalar_style != OYL_SCALAR_PLAIN) continue;
        if (st != OYL_OK) __builtin_trap();   /* an untagged scalar has a value */
        oyl_str t = oyl_schema_resolve(schemas[i], e->value, OYL_SCALAR_PLAIN);
        bool ok = tag_is(t, OYL_TAG_NULL)  ? v.kind == OYL_VALUE_NULL
                : tag_is(t, OYL_TAG_BOOL)  ? v.kind == OYL_VALUE_BOOL
                : tag_is(t, OYL_TAG_FLOAT) ? v.kind == OYL_VALUE_FLOAT
                : tag_is(t, OYL_TAG_INT)   ? v.kind == OYL_VALUE_INT || v.kind == OYL_VALUE_UINT ||
                                             v.kind == OYL_VALUE_STR
                : v.kind == OYL_VALUE_STR;
        if (!ok) __builtin_trap();   /* the value disagrees with the tag */
    }
}

static void check_warning(void *user, oyl_warning code, oyl_mark mark, const char *message) {
    (void)user; (void)mark;
    if (!message || code < OYL_WARN_YAML_VERSION) __builtin_trap();
}

/* Emit `evt`, read from `p`: a document's start with its directives */
static oyl_status emit_event(oyl_emitter *em, oyl_parser *p, const oyl_event *evt) {
    oyl_status st = OYL_OK;
    if (evt->type == OYL_EVT_DOC_START) {
        int major, minor;
        oyl_str h, pf;
        if (oyl_parser_yaml_version(p, &major, &minor)) st = oyl_emit_yaml_directive(em, major, minor);
        for (int i = 0; st == OYL_OK && oyl_parser_tag_directive(p, i, &h, &pf); i++)
            st = oyl_emit_tag_directive(em, h, pf);
    }
    return st == OYL_OK ? oyl_emit(em, evt) : st;
}

/* Parse `yaml` into a canonical string, optionally feeding an emitter.
 * Returns false if parsing fails. */
static bool parse_canon(const char *yaml, size_t len, uint8_t flags, oyl_emitter *em,
                        char **out, size_t *out_len) {
    oyl_arena *a = oyl_arena_new(4096);
    if (!a) return false;
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (!p) { oyl_arena_free(a); return false; }
    oyl_parser_set_max_events(p, MAX_EVENTS);
    if (flags & 1) oyl_parser_set_merge(p, true);
    if (flags & 2) oyl_parser_set_resolve(p, true);
    /* bit 5: go-yaml v2's dialect (libyaml's leniencies). Not with a schema:
     * the emitter quotes by Core's types, so a dialect's tags (yes, 1_000)
     * wouldn't survive the round trip. */
    if ((flags & 4) && !(flags & 32)) oyl_parser_set_schema(p, oyl_schema_core());
    if (flags & 32) {
        oyl_parser_set_dialect(p, oyl_dialect_goyaml2());
        oyl_parser_set_warn(p, check_warning, NULL);
    }

    size_t cap = 0;
    const oyl_event *evt;
    oyl_status st;
    int events = 0;
    while ((st = oyl_parse_next(p, &evt)) == OYL_OK) {
        if (evt->type == OYL_EVT_NONE) __builtin_trap(); /* no STREAM_END */
        if (++events > MAX_EVENTS) __builtin_trap(); /* limit bypassed */
        if (em && emit_event(em, p, evt) != OYL_OK) __builtin_trap(); /* the parser's events didn't emit */
        if (evt->type == OYL_EVT_SCALAR) check_values(evt);
        canon(evt, out, out_len, &cap);
        if (evt->type == OYL_EVT_STREAM_END) break;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);
    return st == OYL_OK;
}

static uint64_t fnv(uint64_t h, const void *data, size_t n) {
    const unsigned char *s = data;
    for (size_t i = 0; i < n; i++) h = (h ^ s[i]) * 1099511628211u;
    return h;
}

static uint64_t fnv_str(uint64_t h, oyl_str s) {
    h = fnv(h, &s.len, sizeof s.len);
    return s.len ? fnv(h, s.data, s.len) : h;
}

/* Parse with the incremental parser, or the eager one (forced by merge
 * keys), hashing every field of every event. Returns false if parsing
 * fails; an eager parse fails before its first event, so failures are
 * compared, not the events before them. */
static bool parse_fields(const char *yaml, size_t len, bool eager, bool dialect, uint64_t *hash) {
    oyl_arena *a = oyl_arena_new(4096);
    if (!a) return false;
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (!p) { oyl_arena_free(a); return false; }
    oyl_parser_set_max_events(p, MAX_EVENTS);
    if (eager) oyl_parser_set_merge(p, true);
    if (dialect) oyl_parser_set_dialect(p, oyl_dialect_goyaml2());
    uint64_t h = 14695981039346656037u;
    const oyl_event *e;
    oyl_status st;
    while ((st = oyl_parse_next(p, &e)) == OYL_OK) {
        unsigned char flags[4] = {(unsigned char)e->type, (unsigned char)e->scalar_style,
                                  e->implicit, e->flow};
        size_t marks[6] = {e->start.offset, e->start.line, e->start.col,
                           e->end.offset, e->end.line, e->end.col};
        h = fnv(h, flags, sizeof flags);
        h = fnv_str(fnv_str(fnv_str(h, e->value), e->anchor), e->tag);
        h = fnv(h, marks, sizeof marks);
        if (e->type == OYL_EVT_STREAM_END || e->type == OYL_EVT_NONE) break;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);
    *hash = h;
    return st == OYL_OK;
}

static bool has_merge_key(const char *s, size_t n) {
    for (size_t i = 0; i + 1 < n; i++)
        if (s[i] == '<' && s[i + 1] == '<') return true;
    return false;
}

/* The first document as JSON, or false; json in arena `a` */
static bool to_json(const char *yaml, size_t len, const oyl_schema *schema, unsigned flags,
                    oyl_arena *a, oyl_str *json, oyl_status *st) {
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (!p) return false;
    oyl_parser_set_max_events(p, MAX_EVENTS);
    if (!schema) {   /* as Kubernetes reads YAML, by its dialect */
        oyl_parser_set_dialect(p, oyl_dialect_goyaml2());
        oyl_parser_set_warn(p, check_warning, NULL);
    }
    *st = oyl_parse_json(p, schema, flags, json);
    oyl_parser_free(p);
    return *st == OYL_OK;
}

/* Does the JSON have a -0 number (it reads back as the int 0), or U+FFFD
 * (from invalid UTF-8, which sorts as the raw bytes, as Go sorts it, but
 * reads back as U+FFFD)? Then converting it again may differ. */
static bool unstable(oyl_str j) {
    for (size_t i = 0; i + 2 < j.len; i++)
        if ((unsigned char)j.data[i] == 0xEF && (unsigned char)j.data[i + 1] == 0xBF &&
            (unsigned char)j.data[i + 2] == 0xBD)
            return true;
    for (size_t i = 0; i + 1 < j.len; i++)
        if (j.data[i] == '-' && j.data[i + 1] == '0' &&
            (i + 2 == j.len || j.data[i + 2] == ',' || j.data[i + 2] == ']' || j.data[i + 2] == '}'))
            return true;
    return false;
}

/* oyl_parse_json, as Kubernetes reads YAML and as standard JSON. Its
 * output is canonical (sorted keys, Go's number and string forms), so
 * converting it again must give the same bytes. */
static void check_json(const char *yaml, size_t len) {
    static const unsigned modes[] = { OYL_JSON_KUBERNETES, OYL_JSON_MERGE | OYL_JSON_STRICT };
    for (size_t m = 0; m < sizeof modes / sizeof modes[0]; m++) {
        oyl_arena *a = oyl_arena_new(4096);
        if (!a) return;
        const oyl_schema *schema = m == 0 ? NULL : oyl_schema_core();
        oyl_str j1, j2;
        oyl_status st;
        if (to_json(yaml, len, schema, modes[m], a, &j1, &st) && j1.data && !unstable(j1)) {
            if (!to_json(j1.data, j1.len, NULL, 0, a, &j2, &st)) {
                if (st == OYL_ERR_PARSE || st == OYL_ERR_SCAN)
                    __builtin_trap();   /* the JSON doesn't read back */
            } else if (j1.len != j2.len || memcmp(j1.data, j2.data, j1.len) != 0) {
                __builtin_trap();       /* converting it again changed it */
            }
        }
        oyl_arena_free(a);
    }
}

static bool same_str(oyl_str a, oyl_str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

static bool same_value(oyl_value a, oyl_value b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case OYL_VALUE_NULL:  return true;
    case OYL_VALUE_BOOL:  return a.as.b == b.as.b;
    case OYL_VALUE_INT:   return a.as.i == b.as.i;
    case OYL_VALUE_UINT:  return a.as.u == b.as.u;
    case OYL_VALUE_FLOAT: return memcmp(&a.as.f, &b.as.f, sizeof a.as.f) == 0;
    default:              return same_str(a.as.s, b.as.s);
    }
}

/* The next event from `p`, which must come; emitted to `em`, with the
 * first failure kept in `*st` */
static const oyl_event *next_event(oyl_parser *p, oyl_emitter *em, oyl_status *st) {
    const oyl_event *e;
    if (oyl_parse_next(p, &e) != OYL_OK) __builtin_trap();
    oyl_status s = emit_event(em, p, e);
    if (*st == OYL_OK) *st = s;
    return e;
}

/* One tree against the events of its document, read from `pe` and
 * emitted to `ee` */
/* Every key written (the first 256) looked up in the first 64 mappings,
 * by text and by value */
static size_t lookup_all(const oyl_tree *t, uint32_t *out) {
    uint32_t count;
    const oyl_node *n = oyl_tree_nodes(t, &count);
    size_t o = 0;
    int maps = 0;
    for (uint32_t i = 0; i < count && maps < 64; i++) {
        if (n[i].kind != OYL_NODE_MAPPING) continue;
        maps++;
        int keys = 0;
        for (uint32_t k = 0; k < count && keys < 256; k++) {
            if (n[k].kind != OYL_NODE_SCALAR || !(n[k].flags & OYL_NODE_KEY)) continue;
            keys++;
            oyl_value v;
            out[o++] = oyl_node_get(t, i, oyl_node_text(t, k));
            out[o++] = oyl_node_value(t, k, &v) == OYL_OK ? oyl_node_get_value(t, i, &v) : 0;
        }
    }
    return o;
}

static void check_one_tree(oyl_parser *pe, oyl_emitter *ee, oyl_status *est, oyl_tree *t,
                           const char *yaml, size_t len, bool lines, oyl_arena *a) {
    uint32_t count;
    const oyl_node *n = oyl_tree_nodes(t, &count);
    size_t base = oyl_tree_base(t);
    const oyl_schema *schema = oyl_dialect_schema(oyl_tree_dialect(t));
    uint32_t stack[300], kids[300], sp = 0;
    const oyl_event *e;
    for (uint32_t i = 0; i <= count; i++) {
        while (sp && stack[sp - 1] + n[stack[sp - 1]].span == i) {
            uint32_t c = stack[--sp];
            e = next_event(pe, ee, est);
            if (e->type != (n[c].kind == OYL_NODE_MAPPING ? OYL_EVT_MAPPING_END : OYL_EVT_SEQUENCE_END))
                __builtin_trap();   /* a subtree's size is wrong */
            if (n[c].len != (n[c].kind == OYL_NODE_MAPPING ? kids[sp] / 2 : kids[sp])) __builtin_trap();
            if ((n[c].flags & OYL_NODE_FLOW) && base + n[c].end != e->end.offset) __builtin_trap();
            if (n[c].kind == OYL_NODE_SEQUENCE && n[c].len &&
                oyl_node_at(t, c, n[c].len) != OYL_NO_NODE) __builtin_trap();
        }
        if (i == count) break;
        e = next_event(pe, ee, est);
        const oyl_node *x = &n[i];
        oyl_event_type want = x->kind == OYL_NODE_SCALAR ? OYL_EVT_SCALAR
                            : x->kind == OYL_NODE_ALIAS ? OYL_EVT_ALIAS
                            : x->kind == OYL_NODE_SEQUENCE ? OYL_EVT_SEQUENCE_START : OYL_EVT_MAPPING_START;
        if (e->type != want) __builtin_trap();   /* the nodes aren't the events */
        oyl_mark m = oyl_node_mark(t, i);
        if (m.offset != e->start.offset || base + x->start != e->start.offset) __builtin_trap();
        if (lines && (m.line != e->start.line || m.col != e->start.col)) __builtin_trap();
        if (sp ? i - x->parent != stack[sp - 1] : x->parent != 0) __builtin_trap();
        bool key = sp && n[stack[sp - 1]].kind == OYL_NODE_MAPPING && kids[sp - 1] % 2 == 0;
        if (key != ((x->flags & OYL_NODE_KEY) != 0)) __builtin_trap();
        if (sp) kids[sp - 1]++;
        if (!same_str(oyl_node_anchor(t, i), e->anchor)) __builtin_trap();
        if (x->kind == OYL_NODE_ALIAS) {
            uint32_t to = oyl_node_target(t, i);
            if (to >= i || !same_str(oyl_node_text(t, i), e->value) ||
                !same_str(oyl_node_anchor(t, to), e->value))
                __builtin_trap();   /* an alias refers to the wrong node */
            continue;
        }
        oyl_str tag = x->props ? oyl_tree_props(t, NULL)[x->props].tag_len ? oyl_node_tag(t, i)
                                                                          : OYL_STR_NULL
                               : OYL_STR_NULL;
        if (!same_str(tag, e->tag)) __builtin_trap();   /* not the tag written */
        if (x->kind == OYL_NODE_SCALAR) {
            if (!same_str(oyl_node_text(t, i), e->value) || x->style != e->scalar_style ||
                base + x->end != e->end.offset)
                __builtin_trap();
            if (!tag.len && !same_str(oyl_node_tag(t, i), oyl_schema_resolve(schema, e->value, e->scalar_style)))
                __builtin_trap();   /* the type kept isn't the schema's */
            oyl_value tv, sv;
            oyl_status ts = oyl_node_value(t, i, &tv), ss = oyl_schema_value(schema, e, &sv);
            if (ts != ss || (ts == OYL_OK && !same_value(tv, sv))) __builtin_trap();
            continue;
        }
        if (((x->flags & OYL_NODE_FLOW) != 0) != e->flow) __builtin_trap();
        if (sp == sizeof stack / sizeof stack[0]) return;   /* deeper than the parser's limit */
        kids[sp] = 0;
        stack[sp++] = i;
    }
    if (next_event(pe, ee, est)->type != OYL_EVT_DOC_END) __builtin_trap();
    /* lookups agree with entries (for the first mappings: entries cost) */
    int checked = 0;
    for (uint32_t i = 0; i < count && checked < 64; i++) {
        if (n[i].kind != OYL_NODE_MAPPING) continue;
        checked++;
        const oyl_pair *pairs;
        size_t np;
        oyl_status st = oyl_node_entries(t, i, (i & 1) ? OYL_ENTRIES_STRICT : 0, a, &pairs, &np);
        if (st == OYL_ERR_PARSE && (i & 1)) continue;
        if (st != OYL_OK) __builtin_trap();   /* the merges' bound is far beyond a fuzz input's */
        /* a string key's text finds its value, as does a key's value when
         * its tag is its kind's; any key's text finds one of the entries */
        for (size_t j = 0; j < np && j < 256; j++) {
            uint32_t k = oyl_node_target(t, pairs[j].key);
            oyl_value v;
            if (n[k].kind != OYL_NODE_SCALAR || oyl_node_value(t, k, &v) != OYL_OK) continue;
            oyl_str tag = oyl_node_tag(t, k);
            bool typed = same_str(tag, v.kind == OYL_VALUE_NULL  ? OYL_TAG_NULL
                                     : v.kind == OYL_VALUE_BOOL  ? OYL_TAG_BOOL
                                     : v.kind == OYL_VALUE_INT || v.kind == OYL_VALUE_UINT ? OYL_TAG_INT
                                     : v.kind == OYL_VALUE_FLOAT ? OYL_TAG_FLOAT : OYL_TAG_STR);
            if (typed && oyl_node_get_value(t, i, &v) != pairs[j].value) __builtin_trap();
            uint32_t got = oyl_node_get(t, i, oyl_node_text(t, k));
            if (typed && v.kind == OYL_VALUE_STR) {
                if (got != pairs[j].value) __builtin_trap();
            } else {
                size_t x = 0;
                while (x < np && pairs[x].value != got) x++;
                if (x == np) __builtin_trap();
            }
        }
    }
    /* the keys found with the merges worked out are those found walking them */
    static uint32_t worked[64 * 256 * 2], walked[64 * 256 * 2];
    size_t nl = lookup_all(t, worked);
    oyl_tree_forget_merges(t);
    if (lookup_all(t, walked) != nl || memcmp(worked, walked, nl * sizeof *worked) != 0) __builtin_trap();
    (void)yaml; (void)len;
}

/* Append what `e` hands over to the buffer at *buf: a piece ends with a
 * line break */
static oyl_status take_append(oyl_emitter *e, char **buf, size_t *len, size_t *cap) {
    oyl_str piece;
    oyl_status st = oyl_emitter_take(e, &piece);
    if (st != OYL_OK) return st;
    if (piece.len && piece.data[piece.len - 1] != '\n') __builtin_trap();
    if (piece.len > *cap - *len) {
        size_t c = 2 * (*len + piece.len);
        char *b = realloc(*buf, c);
        if (!b) return OYL_ERR_MEMORY;
        *buf = b;
        *cap = c;
    }
    if (piece.len) memcpy(*buf + *len, piece.data, piece.len);
    *len += piece.len;
    return OYL_OK;
}

/* Trees for every document, against the events; emitted in `style`,
 * they must write what the events write, and the same again with the
 * output taken after each */
static void check_tree(const char *yaml, size_t len, bool dialect, oyl_emit_style style) {
    oyl_arena *ae = oyl_arena_new(4096), *at = oyl_arena_new(4096), *aw = oyl_arena_new(4096);
    oyl_parser *pe = ae ? oyl_parser_new(yaml, len, ae) : NULL;
    oyl_parser *pt = at ? oyl_parser_new(yaml, len, at) : NULL;
    oyl_emitter *ee = ae ? oyl_emitter_new(ae) : NULL, *et = at ? oyl_emitter_new(at) : NULL;
    oyl_emitter *ek = at ? oyl_emitter_new(at) : NULL;
    char *taken = NULL;
    size_t taken_len = 0, taken_cap = 0;
    if (pe && pt && aw && ee && et && ek) {
        oyl_emitter_set_style(ee, style);
        oyl_emitter_set_style(et, style);
        oyl_emitter_set_style(ek, style);
        oyl_status est = OYL_OK, tst = oyl_emit_stream_start(et), kst = oyl_emit_stream_start(ek);
        bool done = false;
        oyl_parser_set_max_events(pe, MAX_EVENTS);
        oyl_parser_set_max_events(pt, MAX_EVENTS);
        if (dialect) {
            oyl_parser_set_dialect(pe, oyl_dialect_goyaml2());
            oyl_parser_set_dialect(pt, oyl_dialect_goyaml2());
        }
        bool lines = memchr(yaml, '\r', len) == NULL;
        for (;;) {
            const oyl_event *e;
            oyl_status se;
            do {
                se = oyl_parse_next(pe, &e);
                if (se == OYL_OK && est == OYL_OK) est = emit_event(ee, pe, e);
            } while (se == OYL_OK && e->type == OYL_EVT_STREAM_START);
            oyl_tree *t = NULL;
            oyl_status st = oyl_parse_tree(pt, &t);
            if (st != OYL_OK) {
                /* the tree fails where the events do, or at an unknown anchor */
                const char *msg = oyl_parser_error(pt);
                if (se == OYL_OK && !(st == OYL_ERR_PARSE && msg && strstr(msg, "unknown anchor"))) {
                    /* the events may fail later in the same document */
                    while (se == OYL_OK && e->type != OYL_EVT_DOC_END) se = oyl_parse_next(pe, &e);
                    if (se == OYL_OK) __builtin_trap();   /* a tree failed where events didn't */
                }
                break;
            }
            if (se != OYL_OK) __builtin_trap();   /* events failed, the tree didn't */
            if (e->type == OYL_EVT_STREAM_END || e->type == OYL_EVT_NONE) {
                if (t) __builtin_trap();
                done = true;
                break;
            }
            if (!t || e->type != OYL_EVT_DOC_START) __builtin_trap();
            check_one_tree(pe, ee, &est, t, yaml, len, lines, aw);
            if (tst == OYL_OK) tst = oyl_emit_tree(et, t);
            if (kst == OYL_OK) kst = oyl_emit_tree(ek, t);
            if (kst == OYL_OK) kst = take_append(ek, &taken, &taken_len, &taken_cap);
            oyl_tree_free(t);
        }
        if (tst == OYL_OK) tst = oyl_emit_stream_end(et);
        if (kst == OYL_OK) kst = oyl_emit_stream_end(ek);
        if (kst == OYL_OK) kst = take_append(ek, &taken, &taken_len, &taken_cap);
        if (est != OYL_OK) __builtin_trap();   /* the parser's events didn't emit */
        if (done) {
            if (tst != OYL_OK && tst != OYL_ERR_MEMORY) __builtin_trap();   /* the tree didn't emit */
            oyl_str x = oyl_emitter_output(ee), y = oyl_emitter_output(et);
            if (tst == OYL_OK && !same_str(x, y)) __builtin_trap();   /* it wrote something else */
            /* taken after each document: the same output, or the same error */
            if (kst != tst && kst != OYL_ERR_MEMORY && tst != OYL_ERR_MEMORY) __builtin_trap();
            if (tst == OYL_OK && kst == OYL_OK && y.data &&
                !same_str(y, (oyl_str){ taken ? taken : "", taken_len }))
                __builtin_trap();   /* taking the output changed it */
        }
    }
    free(taken);
    if (ek) oyl_emitter_free(ek);
    if (ee) oyl_emitter_free(ee);
    if (et) oyl_emitter_free(et);
    if (pe) oyl_parser_free(pe);
    if (pt) oyl_parser_free(pt);
    oyl_arena_free(ae);
    oyl_arena_free(at);
    oyl_arena_free(aw);
}

/* Upgrade `yaml` with the reader bits 6-7 pick (none, PyYAML's, go-yaml
 * v2's, PyYAML's with both flags), as oyl_upgrade checks it; then upgrade
 * the output, which must change nothing */
static const oyl_dialect *reader_dialect(int reader) {
    return reader == 1 || reader == 3 ? oyl_dialect_yaml11() : reader == 2 ? oyl_dialect_goyaml2() : NULL;
}

static oyl_status upgrade_once(const char *yaml, size_t len, int reader, unsigned flags, oyl_arena *a,
                               oyl_str *out, size_t *fixed, const oyl_fix **fx, size_t *nf) {
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (!p) return OYL_ERR_MEMORY;
    oyl_parser_set_max_events(p, MAX_EVENTS);
    oyl_parser_set_warn(p, check_warning, NULL);
    if (reader_dialect(reader)) oyl_parser_set_dialect(p, reader_dialect(reader));
    oyl_status st = oyl_upgrade(p, flags, out, fx, nf);
    if (st == OYL_ERR_PARSE && oyl_parser_error(p) && strstr(oyl_parser_error(p), "(a bug in oyl_upgrade)"))
        __builtin_trap();   /* its check of its output failed */
    *fixed = 0;
    for (size_t i = 0; st == OYL_OK && i < *nf; i++) {
        const oyl_fix *f = &(*fx)[i];
        if (!f->message || f->kind < OYL_FIX_SCALAR || f->kind > OYL_FIX_BREAK) __builtin_trap();
        if (f->fixed) (*fixed)++;
    }
    oyl_parser_free(p);
    return st;
}

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* The reader unknown, does oyl_upgrade take the file as go-yaml v2's? It
 * does when a double-quoted scalar of a YAML 1.1 document holds \' (an
 * error to PyYAML): read as it reads the file, with both 1.1 readers'
 * leniencies, and looked for past the scalar's props, as it looks */
static bool goyaml2_only(const char *yaml, size_t len) {
    oyl_arena *a = oyl_arena_new(4096);
    if (!a) return false;
    const oyl_dialect *both = oyl_dialect_new(a, "1.1", oyl_schema_yaml11(),
                                              OYL_SYNTAX_SQUOTE_ESCAPE | OYL_SYNTAX_EOF_NO_BREAK |
                                              OYL_SYNTAX_FLOW_INDENT, OYL_MERGE_YAML);
    oyl_parser *p = both ? oyl_parser_new(yaml, len, a) : NULL;
    bool found = false;
    if (p) {
        oyl_parser_set_max_events(p, MAX_EVENTS);
        oyl_parser_set_dialect(p, both);
        oyl_tree *t;
        while (!found && oyl_parse_tree(p, &t) == OYL_OK && t) {
            int major, minor;
            oyl_dialect_version(oyl_tree_dialect(t), &major, &minor);
            uint32_t n;
            const oyl_node *nd = oyl_tree_nodes(t, &n);
            size_t base = oyl_tree_base(t);
            for (uint32_t i = 0; minor == 1 && i < n && !found; i++) {
                if (nd[i].kind != OYL_NODE_SCALAR || nd[i].style != OYL_SCALAR_DOUBLE_QUOTED) continue;
                size_t at = base + nd[i].start, end = base + nd[i].end;
                while (at < end && (yaml[at] == '&' || yaml[at] == '!')) {   /* past props */
                    while (at < end && !space(yaml[at])) at++;
                    for (;;) {
                        while (at < end && space(yaml[at])) at++;
                        if (at < end && yaml[at] == '#') {
                            while (at < end && yaml[at] != '\n' && yaml[at] != '\r') at++;
                            continue;
                        }
                        break;
                    }
                }
                for (at++; at + 1 < end && !found; at++)
                    if (yaml[at] == '\\') found = yaml[++at] == '\'';
            }
            oyl_tree_free(t);
        }
        oyl_parser_free(p);
    }
    oyl_arena_free(a);
    return found;
}

static void check_upgrade(const char *yaml, size_t len, uint8_t opts) {
    int reader = (opts >> 6) & 3;
    unsigned flags = (reader == 3 ? OYL_UPGRADE_KEYS_KEEP_VALUE | OYL_UPGRADE_VALUES_KEEP_TEXT : 0) |
                     (opts & 1 ? OYL_UPGRADE_KEYS_KEEP_VALUE : 0) |
                     (opts & 2 ? OYL_UPGRADE_VALUES_KEEP_TEXT : 0) |
                     (opts & 4 ? OYL_UPGRADE_TIMESTAMPS_TEXT : 0);
    oyl_arena *a = oyl_arena_new(4096);
    if (!a) return;
    oyl_str out, again;
    size_t fixed, more, nf, nf2;
    const oyl_fix *fx, *fx2;
    bool ok = upgrade_once(yaml, len, reader, flags, a, &out, &fixed, &fx, &nf) == OYL_OK;
    if (ok && ur_check(yaml, len, out, reader_dialect(reader), flags, fx, nf, MAX_EVENTS))
        __builtin_trap();   /* to a reader, the output has other values, or reads otherwise */
    /* the reader unknown, a \' made it go-yaml v2, which the output no
     * longer shows (the \' fixed, or in a pair commented out): upgrade the
     * output as go-yaml v2's */
    oyl_status again_st = OYL_OK;
    if (ok && fixed &&
        ((again_st = upgrade_once(out.data, out.len, reader == 0 && goyaml2_only(yaml, len) ? 2 : reader,
                                  flags, a, &again, &more, &fx2, &nf2)) != OYL_OK
             ? again_st != OYL_ERR_MEMORY
             : more || again.len != out.len || memcmp(again.data, out.data, out.len) != 0))
        __builtin_trap();   /* upgrading the output failed, or changed it */
    oyl_arena_free(a);
}

/* A read under limits (0 events: none) by each way there is: how it ended
 * and what it gave, with the events it took and the depth they reached */
typedef struct {
    oyl_status events, tree, json, upgrade;
    uint64_t   events_hash, tree_hash, json_hash, upgrade_hash;
    int        count, depth;
} limited;

static oyl_parser *limited_parser(const char *yaml, size_t len, int reader, int events, int depth,
                                  oyl_arena *a) {
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (!p) return NULL;
    oyl_parser_set_max_events(p, events);
    oyl_parser_set_max_depth(p, depth);
    if (reader == 1 || reader == 3) oyl_parser_set_dialect(p, oyl_dialect_yaml11());
    if (reader == 2) oyl_parser_set_dialect(p, oyl_dialect_goyaml2());
    return p;
}

static void read_limited(const char *yaml, size_t len, uint8_t opts, int events, int depth,
                         limited *r) {
    int reader = (opts >> 6) & 3;
    memset(r, 0, sizeof *r);
    r->events_hash = r->tree_hash = r->json_hash = r->upgrade_hash = 14695981039346656037u;

    oyl_arena *a = oyl_arena_new(4096);
    oyl_parser *p = a ? limited_parser(yaml, len, reader, events, depth, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    if (opts & 1) oyl_parser_set_merge(p, true);
    if (opts & 2) oyl_parser_set_resolve(p, true);
    const oyl_event *e;
    int d = 0;
    while ((r->events = oyl_parse_next(p, &e)) == OYL_OK) {
        unsigned char type = (unsigned char)e->type;
        r->events_hash = fnv_str(fnv_str(fnv_str(fnv(r->events_hash, &type, 1), e->value), e->anchor), e->tag);
        r->count++;
        if (e->type == OYL_EVT_SEQUENCE_START || e->type == OYL_EVT_MAPPING_START) {
            if (++d > r->depth) r->depth = d;
        }
        if (e->type == OYL_EVT_SEQUENCE_END || e->type == OYL_EVT_MAPPING_END) d--;
        if (e->type == OYL_EVT_STREAM_END || e->type == OYL_EVT_NONE) break;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);

    a = oyl_arena_new(4096);
    p = a ? limited_parser(yaml, len, reader, events, depth, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    oyl_tree *t = NULL;
    while ((r->tree = oyl_parse_tree(p, &t)) == OYL_OK && t) {
        uint32_t count;
        oyl_tree_nodes(t, &count);
        r->tree_hash = fnv(r->tree_hash, &count, sizeof count);
        oyl_tree_free(t);
        t = NULL;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);

    a = oyl_arena_new(4096);
    p = a ? limited_parser(yaml, len, reader == 2 ? 2 : 0, events, depth, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    oyl_str json = OYL_STR_NULL;
    r->json = reader == 2 ? oyl_parse_json(p, NULL, OYL_JSON_KUBERNETES, &json)
                          : oyl_parse_json(p, oyl_schema_core(), OYL_JSON_MERGE | OYL_JSON_STRICT, &json);
    if (r->json == OYL_OK) r->json_hash = fnv_str(r->json_hash, json);
    oyl_parser_free(p);
    oyl_arena_free(a);

    a = oyl_arena_new(4096);
    p = a ? limited_parser(yaml, len, reader, events, depth, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    oyl_str out;
    const oyl_fix *fx;
    size_t nf = 0;
    r->upgrade = oyl_upgrade(p, 0, &out, &fx, &nf);
    if (r->upgrade == OYL_ERR_PARSE && oyl_parser_error(p) && strstr(oyl_parser_error(p), "(a bug in oyl_upgrade)"))
        __builtin_trap();   /* the limits made its check fail */
    if (r->upgrade == OYL_OK) r->upgrade_hash = fnv(fnv_str(r->upgrade_hash, out), &nf, sizeof nf);
    oyl_parser_free(p);
    oyl_arena_free(a);
}

/* A limit stops a read, or changes nothing. On input that's bad anyway it may
 * change which fault is reported: the scanner looks a token ahead for the
 * event at the limit, its error is kept, and the event a layer above would
 * have refused first (an unknown anchor, say) never comes. */
static bool input_fault(oyl_status s) { return s == OYL_ERR_SCAN || s == OYL_ERR_PARSE; }

static void same_read(oyl_status near, oyl_status all, uint64_t near_hash, uint64_t all_hash) {
    if (near == OYL_ERR_LIMIT || all == OYL_ERR_LIMIT) return;
    if (input_fault(near) && input_fault(all)) return;
    if (near != all) __builtin_trap();   /* a limit ended it some other way */
    if (near == OYL_OK && near_hash != all_hash) __builtin_trap();   /* or changed what it gave */
}

static void check_limits(const char *yaml, size_t len, uint8_t opts) {
    enum { DEEP = 1000 };   /* as good as none: much deeper, and the stack is at risk (oyl.h) */
    limited all, near;
    read_limited(yaml, len, opts, 0, DEEP, &all);
    /* which limit and where it falls: the input's to say */
    unsigned pick = (len ? (unsigned char)yaml[len - 1] : 0u) + (unsigned)len;
    bool on_events = pick & 1;
    int over = (int)((pick >> 1) % 3) - 1;
    int limit = (on_events ? all.count : all.depth) + over;
    if (limit < 1) limit = 1;
    read_limited(yaml, len, opts, on_events ? limit : 0, on_events ? DEEP : limit, &near);
    same_read(near.events, all.events, near.events_hash, all.events_hash);
    same_read(near.tree, all.tree, near.tree_hash, all.tree_hash);
    same_read(near.json, all.json, near.json_hash, all.json_hash);
    same_read(near.upgrade, all.upgrade, near.upgrade_hash, all.upgrade_hash);
    if (on_events) {
        if (near.count > limit) __builtin_trap();   /* a limit bypassed */
        /* expansion's bound is what the stream has left, so it may stop short */
        if (over > 0 && all.events == OYL_OK && !(opts & 3) && near.events != OYL_OK)
            __builtin_trap();                       /* a limit it didn't reach stopped it */
    } else {
        if (near.depth > limit) __builtin_trap();   /* a limit bypassed */
        if (over >= 0 && all.events == OYL_OK && !(opts & 3) && near.events != OYL_OK)
            __builtin_trap();                       /* a limit it reached, not passed, stopped it */
    }
}

/* Text that has malformed UTF-8, its first at `bad`: it doesn't parse, the
 * error is at `bad` at the latest, and no event goes past it */
static void check_refused(const char *buf, size_t size, size_t bad) {
    oyl_arena *a = oyl_arena_new(4096);
    oyl_parser *p = a ? oyl_parser_new(buf, size, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    oyl_parser_set_max_events(p, MAX_EVENTS);
    const oyl_event *e;
    oyl_status st;
    while ((st = oyl_parse_next(p, &e)) == OYL_OK) {
        if (e->type == OYL_EVT_STREAM_END) __builtin_trap();  /* it parsed */
        if (e->end.offset > bad) __builtin_trap();            /* it went past */
    }
    if ((st == OYL_ERR_SCAN || st == OYL_ERR_PARSE) && oyl_parser_error_mark(p).offset > bad)
        __builtin_trap();                                     /* a later error stood */
    oyl_parser_free(p);
    oyl_arena_free(a);
}

/* Text that has a character quotes alone may hold, the first at `at`: if it
 * parses, each of them is in a quoted scalar */
static void check_quotes_only(const char *buf, size_t size, size_t at) {
    oyl_arena *a = oyl_arena_new(4096);
    oyl_parser *p = a ? oyl_parser_new(buf, size, a) : NULL;
    if (!p) { oyl_arena_free(a); return; }
    oyl_parser_set_max_events(p, MAX_EVENTS);
    const oyl_event *e;
    bool ended = false, outside = false;
    while (!ended && oyl_parse_next(p, &e) == OYL_OK) {
        ended = e->type == OYL_EVT_STREAM_END;
        if (e->type != OYL_EVT_SCALAR || (e->scalar_style != OYL_SCALAR_SINGLE_QUOTED &&
                                          e->scalar_style != OYL_SCALAR_DOUBLE_QUOTED))
            continue;
        outside = outside || at < e->start.offset;
        while (at < e->end.offset) {
            at += oyl_utf8_len(buf, size, at);
            at += oyl_find_unprintable(buf + at, size - at);
        }
    }
    if (ended && (outside || at < size)) __builtin_trap();
    oyl_parser_free(p);
    oyl_arena_free(a);
}

/* What oyl_find_unprintable finds in the text, by each implementation:
 * a malformed byte becomes a letter, and the first one's offset is
 * returned, or size. */
static size_t mend_utf8(char *buf, size_t size) {
    size_t at = 0, first = size;
    while (at < size) {
        size_t n = oyl_find_unprintable(buf + at, size - at);
        for (int level = 0; level <= 2; level++) {
            oyl_find_fn f = oyl_find_unprintable_level(level);
            if (f && f(buf + at, size - at) != n) __builtin_trap();
        }
        at += n;
        if (at >= size) break;
        size_t w = oyl_utf8_len(buf, size, at);
        if (w == 0) {
            if (first == size) first = at;
            buf[at] = 'x';
            w = 1;
        }
        at += w;
    }
    return first;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) return 0;
    uint8_t flags = data[0];
    data++;
    size--;

    char *buf = malloc(size ? size : 1);
    if (!buf) return 0;
    memcpy(buf, data, size);

    /* as written, then mended; a copy, as mending changes it */
    char *raw = malloc(size ? size : 1);
    if (!raw) { free(buf); return 0; }
    memcpy(raw, data, size);
    size_t bad = mend_utf8(buf, size);
    if (bad < size) check_refused(raw, size, bad);
    free(raw);
    size_t odd = oyl_find_unprintable(buf, size);
    if (odd < size) check_quotes_only(buf, size, odd);

    oyl_arena *ea = oyl_arena_new(4096);
    oyl_emitter *em = ea ? oyl_emitter_new(ea) : NULL;
    if (em) {
        int style = (flags >> 3) & 3;
        oyl_emitter_set_style(em, style == 1 ? OYL_EMIT_FLOW
                                  : style == 2 ? OYL_EMIT_MINIMAL : OYL_EMIT_BLOCK);
    }

    char *before = NULL, *after = NULL;
    size_t before_len = 0, after_len = 0;
    bool ok = parse_canon(buf, size, flags, em, &before, &before_len);

    /* round trip: the emitted YAML must parse back to the same meaning.
     * Merge/alias expansion applies to the input only: the emitted text
     * already has them expanded. */
    if (ok && em) {
        oyl_str out = oyl_emitter_output(em);
        if (!parse_canon(out.data ? out.data : "", out.len, flags & (4 | 32), NULL,
                         &after, &after_len))
            __builtin_trap(); /* emitted YAML does not parse */
        if (before_len != after_len ||
            (before_len && memcmp(before, after, before_len) != 0))
            __builtin_trap(); /* emitted YAML means something else */
    }

    /* both parse paths: without merge keys in the input, enabling them
     * changes only which parser runs */
    if (!(flags & 7) && !has_merge_key(buf, size)) {
        uint64_t hi = 0, he = 0;
        bool oi = parse_fields(buf, size, false, flags & 32, &hi);
        bool oe = parse_fields(buf, size, true, flags & 32, &he);
        if (oi != oe || (oi && hi != he))
            __builtin_trap(); /* the parse paths disagree */
    }

    check_json(buf, size);
    int style = (flags >> 3) & 3;
    check_tree(buf, size, flags & 32, style == 1 ? OYL_EMIT_FLOW
                                    : style == 2 ? OYL_EMIT_MINIMAL : OYL_EMIT_BLOCK);
    check_upgrade(buf, size, flags);
    check_limits(buf, size, flags);

    free(before);
    free(after);
    oyl_emitter_free(em);
    oyl_arena_free(ea);
    free(buf);
    return 0;
}
