/*
 * test_flow.c — Tests for flow collections in the incremental parser
 *
 * Each case is checked against an expected event string, and also against
 * the eager parser (forced by enabling merge keys), which is the reference
 * implementation for the incremental state machine.
 */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE        /* struct rusage's ru_maxrss */
#endif

#include "oyl/oyl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The memory tests measure peak memory with getrusage, in child processes
 * (fork): POSIX only */
#if !defined(_WIN32)
#  define MEMORY_TESTS 1
#  include <unistd.h>
#  include <sys/resource.h>
#  include <sys/wait.h>
#endif

static int tests_run    = 0;
static int tests_passed = 0;
static int tests_failed = 0;

#define ASSERT(cond, msg) do { \
    tests_run++; \
    if (!(cond)) { \
        printf("  FAIL: %s (line %d)\n", msg, __LINE__); \
        tests_failed++; \
    } else { \
        tests_passed++; \
    } \
} while(0)

/* Render the event stream as a compact string, e.g. "[ a { b c } ]".
 * Stream/document events are omitted; &anchor and <tag> prefix the node.
 * A parse error appends "ERR". */
static void render(const char *yaml, bool eager, char *out, size_t cap) {
    size_t n = 0;
    out[0] = '\0';
    oyl_arena  *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(yaml, strlen(yaml), a);
    if (eager) oyl_parser_set_merge(p, true);

    const oyl_event *evt;
    oyl_status st;
    for (int guard = 0; guard < 1000; guard++) {
        st = oyl_parse_next(p, &evt);
        if (st != OYL_OK) { n += snprintf(out + n, cap - n, n ? " ERR" : "ERR"); break; }
        if (evt->type == OYL_EVT_NONE || evt->type == OYL_EVT_STREAM_END) break;
        const char *s = NULL;
        switch (evt->type) {
        case OYL_EVT_SEQUENCE_START: s = "["; break;
        case OYL_EVT_SEQUENCE_END:   s = "]"; break;
        case OYL_EVT_MAPPING_START:  s = "{"; break;
        case OYL_EVT_MAPPING_END:    s = "}"; break;
        case OYL_EVT_SCALAR: case OYL_EVT_ALIAS: break;
        default: continue;
        }
        if (n) n += snprintf(out + n, cap - n, " ");
        if (evt->anchor.data)
            n += snprintf(out + n, cap - n, "&%.*s ", (int)evt->anchor.len, evt->anchor.data);
        if (evt->tag.data)
            n += snprintf(out + n, cap - n, "<%.*s> ", (int)evt->tag.len, evt->tag.data);
        if (s) {
            n += snprintf(out + n, cap - n, "%s", s);
        } else if (evt->type == OYL_EVT_ALIAS) {
            n += snprintf(out + n, cap - n, "*%.*s", (int)evt->value.len, evt->value.data);
        } else if (evt->value.len == 0) {
            n += snprintf(out + n, cap - n, "~");
        } else {
            n += snprintf(out + n, cap - n, "%.*s", (int)evt->value.len, evt->value.data);
        }
        if (n >= cap) break;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);
}

static bool str_eq(oyl_str a, oyl_str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

static bool mark_eq(oyl_mark a, oyl_mark b) {
    return a.offset == b.offset && a.line == b.line && a.col == b.col;
}

/* Both parsers give the same events, every field and mark included.
 * Returns the index of the first event that differs, or -1. */
static int first_difference(const char *yaml) {
    size_t len = strlen(yaml);
    oyl_arena *ai = oyl_arena_new(4096), *ae = oyl_arena_new(4096);
    oyl_parser *inc = oyl_parser_new(yaml, len, ai);
    oyl_parser *eag = oyl_parser_new(yaml, len, ae);
    oyl_parser_set_merge(eag, true);
    int diff = -1;
    for (int i = 0; i < 1000; i++) {
        const oyl_event *a, *b;
        oyl_status sa = oyl_parse_next(inc, &a), sb = oyl_parse_next(eag, &b);
        if (sa != OYL_OK || sb != OYL_OK) {
            if (sa != sb) diff = i;
            break;
        }
        if (a->type != b->type || a->scalar_style != b->scalar_style ||
            a->implicit != b->implicit || a->flow != b->flow ||
            !str_eq(a->value, b->value) || !str_eq(a->anchor, b->anchor) ||
            !str_eq(a->tag, b->tag) || !mark_eq(a->start, b->start) ||
            !mark_eq(a->end, b->end)) {
            diff = i;
            break;
        }
        if (a->type == OYL_EVT_STREAM_END || a->type == OYL_EVT_NONE) break;
    }
    oyl_parser_free(inc);
    oyl_parser_free(eag);
    oyl_arena_free(ai);
    oyl_arena_free(ae);
    return diff;
}

/* The eager parser delivers none of a failing document's events (it parses
 * a whole document first), and these error cases fail in their first
 * document, so there it only has to fail too. Otherwise both parsers must
 * agree on every event field, marks included. */
static void check(const char *yaml, const char *expected) {
    char inc[1024], eag[1024];
    render(yaml, false, inc, sizeof inc);
    render(yaml, true, eag, sizeof eag);
    size_t elen = strlen(expected);
    bool is_err = elen >= 3 && strcmp(expected + elen - 3, "ERR") == 0;
    bool eager_ok = is_err ? strcmp(eag, "ERR") == 0 : strcmp(eag, expected) == 0;
    int diff = is_err ? -1 : first_difference(yaml);
    tests_run++;
    if (strcmp(inc, expected) != 0 || !eager_ok) {
        printf("  FAIL: %s\n    expected:    %s\n    incremental: %s\n    eager:       %s\n",
               yaml, expected, inc, eag);
        tests_failed++;
    } else if (diff >= 0) {
        printf("  FAIL: %s\n    the parsers differ at event %d (marks or flags)\n", yaml, diff);
        tests_failed++;
    } else {
        tests_passed++;
    }
}

/* ── Flow collections as implicit keys ─────────────────────── */

static void test_flow_keys(void) {
    printf("test_flow_keys:\n");
    check("[a]: b", "{ [ a ] b }");
    check("- [a]: b", "[ { [ a ] b } ]");
    check("[ [a]: b ]", "[ { [ a ] b } ]");
    check("[ [a]: b, {c: d}: e, [[f]]: g ]",
          "[ { [ a ] b } { { c d } e } { [ [ f ] ] g } ]");
    check("[ x, [y] ]", "[ x [ y ] ]");
    check("k: [a, {b: c}]", "{ k [ a { b c } ] }");
    /* a flow key after the first entry is a key of the same mapping */
    check("k: v\n[c, d]: [e]\n", "{ k v [ c d ] [ e ] }");
    check("k: v\n{c: d}: e\n", "{ k v { c d } e }");
    check("k: v\n&a [c]: [e]\nz: 1\n", "{ k v &a [ c ] [ e ] z 1 }");
    /* props before a first flow key; a flow key on the line after ':' */
    check("&x [a]:\n[b]: c\n", "{ &x [ a ] ~ [ b ] c }");
    check("x:\n [b]: c\n", "{ x { [ b ] c } }");
    check("[a]:\n [b]: c\n", "{ [ a ] { [ b ] c } }");
    /* an explicit value may be a compact mapping with a flow key on the
     * ':' line; an implicit key's value may not */
    check("? a\n: {g}: x\n", "{ a { { g ~ } x } }");
    check("? a\n: [g]: x\n  y: z\n", "{ a { [ g ] x y z } }");
    check(": [g]: x\n", "{ ~ { [ g ] x } }");
    check("k: {g}: x\n", "{ k { g ~ } ERR");
    /* an empty explicit key's ':' must be at the mapping's indent */
    check(":\n   ?\n  : x\n", "{ ~ { ~ ~ } ERR");
    check("?\n: x\n", "{ ~ x }");
    /* a ':' starting its line isn't an implicit key's, so a flow key may
     * follow it, wherever it sits (as the scanner decides); the first is
     * malformed, the key "0" having no ':' on its line, an error since
     * 2026-10-30 */
    check(":\n0\n : []:", "{ ~ ~ ERR");
    check("\xEF\xBB\xBF: [g]: x\n", "{ ~ { [ g ] x } }");   /* after a byte order mark */
    /* after a quoted key, blanks may come before the value ':', and the
     * quote that follows opens a scalar: the lookahead must not take it
     * for text, or a ',' in the value makes the collection seem unclosed */
    check("['' :',']:", "{ [ { ~ , } ] ~ }");
    check("['a' :'b,']: v\n", "{ [ { a b, } ] v }");
    check("[[x] :'a,']: v\n", "{ [ { [ x ] a, } ] v }");
    check("{'a' :'b,'}: v\n", "{ { a b, } v }");
    check("['a'\t:'b,']: v\n", "{ [ { a b, } ] v }");
    /* a comment ends at a lone \r as at \n: run on to the next \n, the
     * lookahead would take what follows for comment, the collections
     * there for unclosed, and so not keys */
    check("[a #x\r, [b]: c]", "[ a { [ b ] c } ]");
    check("[a #x\r\n, [b]: c]", "[ a { [ b ] c } ]");
    check("{a: [b #x\r, [c]: d]}", "{ a [ b { [ c ] d } ] }");
    check("[a #x\r, [b]: c]\n", "[ a { [ b ] c } ]");
    /* a '?' entry ends at ',' or its collection's close: a later ':' at the
     * same depth belongs to an implicit key, which must be on one line */
    check("[? a, [b\n]: c]", "[ { a ~ } [ b ] ERR");
    check("[[? a], [[b\n]: c]]", "[ [ { a ~ } ] [ [ b ] ERR");
    check("[{? a}, [[b\n]: c]]", "[ { a ~ } [ [ b ] ERR");
    check("[? a, [b]: c]", "[ { a ~ } { [ b ] c } ]");
    check("{? a, [b\n]: c}", "{ a ~ [ b ] c }");   /* a flow mapping's keys may span lines */
    check("[? [b\n] : c]", "[ { [ b ] c } ]");
    /* a ':' before a flow indicator ends a plain key on an earlier line, an
     * empty line between them or not: "{a\n\n:}" was {"a\n": null} until
     * 2026-11-20 (found by fuzzing oyl_upgrade); a ':' before text doesn't */
    check("{a\n\n:}", "{ a ~ }");
    check("{a b\n \n :, c}", "{ a b ~ c ~ }");
    check("{a\n\n:b}", "{ a\n:b ~ }");
}

/* Plain scalars containing quote or comment characters must not confuse
 * the flow-key lookahead. */
static void test_flow_keys_plain_quotes(void) {
    printf("test_flow_keys_plain_quotes:\n");
    check("[ [a'b]: c ]", "[ { [ a'b ] c } ]");
    check("- [a'b]: c", "[ { [ a'b ] c } ]");
    check("[ [a#b]: c ]", "[ { [ a#b ] c } ]");
    check("[ [a\"b]: c ]", "[ { [ a\"b ] c } ]");
    check("[ don't, [x] ]", "[ don't [ x ] ]");
    /* a quote after a blank inside a plain scalar doesn't start a string */
    check("[a \"b\", [c]: d]", "[ a \"b\" { [ c ] d } ]");
    check("[ [a]: b, {c: d}: x  \"y]: g ]", "{ [ { [ a ] b } { { c d } x  \"y } ] g ] }");
    check("[ ['it''s', \"q\\\"]\"]: v ]", "[ { [ it's q\"] ] v } ]");
    check("[ [a] # c: d\n]", "[ [ a ] ]");
}

/* ── Properties on empty flow nodes ────────────────────────── */

static void test_flow_empty_props(void) {
    printf("test_flow_empty_props:\n");
    check("[&a, &b]", "[ &a ~ &b ~ ]");   /* used to loop forever */
    check("[&a, b]", "[ &a ~ b ]");       /* used to drop an entry */
    check("[&a ]", "[ &a ~ ]");
    check("[&a x: y]", "[ { &a x y } ]");
    /* a pair with an empty key starts at the key's props */
    check("[&a : b]", "[ { &a ~ b } ]");
    check("[x, !t\n: b]", "[ x { <!t> ~ b } ]");
    check("{a: &b , c: d}", "{ a &b ~ c d }");
    check("k: &a\n!t :\n", "{ k &a ~ <!t> ~ ~ }");   /* next entry: tagged empty key */
    /* props on an empty value, then a sibling entry with props */
    check("k: &a\n&b x: y\n", "{ k &a ~ &b x y }");
    check("a: b\n&k : v\n", "{ a b &k ~ v }");
    /* mapping props, then a key with its own props, then more keys */
    check("&r\n&s a: b\nc: d\n", "&r { &s a b c d }");
    check("a: ? b\n", "{ a ERR");            /* '?' on an implicit key's line */
    check("? []\n[]\n", "{ [ ] ~ ERR");       /* flow key without ':' */
    /* a flow-collection key: indentation counts from where it starts */
    check("!!map {a: b}: |\n  # t\n", "{ <tag:yaml.org,2002:map> { a b } # t\n }");
    check("&r\n&k {a: &n }: |\n  x\n", "&r { &k { a &n ~ } x\n }");  /* props inside */
    /* a key with props on its line: indentation counts from the props */
    check("&r\n&k oo: |\n  a\n", "&r { &k oo a\n }");
    check("&r\n&k oo: a\n  b\nc: d\n", "&r { &k oo a b c d }");
    /* props alone on a line in a mapping's key position */
    check("top:\n  a: b\n  &k\ntop1: c\n", "{ top { a b ERR");
    check("key:\n  &a\n  a: b\n", "{ key &a { a b } }");   /* value props: fine */
    /* props on the line before a bare ':' belong to the mapping */
    check("a: &m\n : &b\n*c : d\n", "{ a &m { ~ &b ~ } *c d }");
    /* an empty sequence entry before a shallower ':' */
    check("?\n  -\n:\n", "{ [ ~ ] ~ }");
    check("a\x01b: c\n", "ERR");           /* control character */
    /* ... also where the scanner's 16-byte SIMD path runs */
    check("k: aaaaaaaaaaaaaaaa\x0f" "bbbbbbbbbbbbbbbb\n", "{ k ERR");
    check("k: aaaaaaaaaaaaaaaa\x7f" "bbbbbbbbbbbbbbbb\n", "{ k ERR");
    check("%TAG ! a\x01b\n--- x\n", "ERR"); /* ... in a directive */
    /* a line-start ':' (empty key) marks its mapping's indentation, so a
     * block scalar value doesn't swallow the next key */
    check("k:\n  ?\n    : |-\n    2:\n  :\n", "{ k { { ~ ~ 2 ~ } ~ } }");
    /* an explicit entry's ':' is at the mapping's indentation */
    check("? b\n  : x\n", "{ b ERR");
    check("- ? b\n  : x\n", "[ { b x } ]");
    /* a ':' left of a nested mapping ends it (its last key's value is
     * empty) and belongs to an enclosing mapping */
    check("?\n  ? x\n: y\n", "{ { x ~ } y }");
    check("?\n  ? x\n  : z\n: y\n", "{ { x z } y }");
    check("?\n  ?\n    ? x\n: y\n", "{ { { x ~ } ~ } y }");    /* two levels */
    check("a:\n  ? x\n: y\n", "{ a { x ~ } ~ y }");      /* YAML 1.2 empty key */
    check("?\n  ? x\n : y\n", "{ { x ~ } ERR");
    /* a ':' starting a later line is not an implicit key's */
    check("? &x\n  k: *t\n: v\n", "{ &x { k *t } v }");
    /* props on two lines before a flow collection */
    check("&a\n&b [x]\n", "ERR");                        /* two anchors */
    check("&m\n&k [a]: b\nc: d\n", "&m { &k [ a ] b c d }"); /* key */
    /* a key at the mapping's indentation ends an empty value */
    check("a:\n*b : c\n", "{ a ~ *b c }");
    check("a:\n[x]: y\n", "{ a ~ [ x ] y }");
    check("?\n  []:\n:\n", "{ { [ ] ~ } ~ }");
    /* '?' followed by nothing indented: an empty key */
    check("?\n?\n", "{ ~ ~ ~ ~ }");
    check("?\n- a\n", "{ [ a ] ~ }");   /* zero-indented sequence as key */
    /* props on a block mapping, then an empty key with its own props */
    check("&m\n&k : v\nb: c\n", "&m { &k ~ v b c }");
    check("[&a &b x]", "[ ERR");
    check("!<", "ERR");            /* unterminated verbatim tag */
    check("&a\n*b\n", "ERR");      /* anchor on an alias, next line */
    check("[&a\n *b]", "[ ERR");    /* same, in flow */
    check("!<> x", "ERR");         /* empty verbatim tag */
    /* a tag needs a blank before its node */
    check("!<x>a", "ERR");
    check("!<x>\"a\"", "ERR");
    check("!<x>|\n  a\n", "ERR");
    check("!<x>:a", "ERR");
    check("!<x>&a b", "ERR");
    check("!x[a]", "ERR");
    check("!x{a: 1}", "ERR");
    check("[!<x>a]", "[ ERR");
    check("[!x[a]]", "[ ERR");
    check("{!<x>:a}", "{ ERR");
}

/* A tag with an empty node can meet the indicator after it */
static void test_tag_before_indicator(void) {
    printf("test_tag_before_indicator:\n");
    check("!<x> a", "<x> a");
    check("!<x>\na\n", "<x> a");
    check("[!<x>, !y, !<z>]", "[ <x> ~ <!y> ~ <z> ~ ]");
    check("{a: !<x>}", "{ a <x> ~ }");
    check("{!<x>: 1}", "{ <x> ~ 1 }");
    check("{!<x>:, a}", "{ <x> ~ ~ a ~ }");
    check("!<x>: 1\n", "{ <x> ~ 1 }");
}

/* A block entry can't start where a multi-line value ended, even at the
 * column of an entry (found by fuzzing) */
static void test_entry_after_multiline_value(void) {
    printf("test_entry_after_multiline_value:\n");
    check("a:\n  b: [\n ]c: 1\n", "{ a { b [ ] ERR");
    check("- a: {b\n }c: 1\n", "[ { a { b ~ } ERR");
    check("- - [\n ]- b\n", "[ [ [ ] ERR");
    check("- a: \"x\n \"c: 1\n", "[ { a ERR");
    check("- a: 'x\n 'c: 1\n", "[ { a ERR");
    check("[\n] b\n", "[ ] ERR");
    /* a ':' with text after it isn't a value indicator */
    check("? [\n ]::\n", "{ [ ] ERR");
    check("a:\n  b: [\n  ]:c: 1\n", "{ a { b [ ] ERR");
    check("- [\n]:a\n", "[ [ ] ERR");
    check("- a: \"x\n \":c: 1\n", "[ { a ERR");
    /* the line can end, in a comment too, and the next entry follow */
    check("- a: {b\n } # c\n  d: 1\n", "[ { a { b ~ } d 1 } ]");
    check("- a: [b,\n   c]\n  d: 1\n", "[ { a [ b c ] d 1 } ]");
    check("- a: \"x\n   y\"\n  b: 1\n", "[ { a x y b 1 } ]");
    /* on one line, the column can't match: refused as before */
    check("- a: {b}c: 1\n", "[ { a { b ~ } } ERR");
}

/* ── %TAG directives ───────────────────────────────────────── */

/* A %TAG prefix is URI characters and %-escapes, decoded as tags are; a
 * lone ! is the non-specific tag whatever the ! handle stands for */
static void test_tag_directives(void) {
    printf("test_tag_directives:\n");
    check("%TAG ! tag:ex.com:\n--- [! a, !b c, !<!d> e]\n", "[ <!> a <tag:ex.com:b> c <!d> e ]");
    check("%TAG !e! tag:ex%2Ccom:\n--- !e!x a\n", "<tag:ex,com:x> a");
    check("%TAG !e! !my-\n--- !e!x a\n", "<!my-x> a");
    check("%TAG !e! %21x\n--- !e!y a\n", "<!xy> a");
    check("%TAG !e! tag:x#y\n--- !e!z a\n", "<tag:x#yz> a");
    check("%TAG !e! a,[b]\n--- !e!x a\n", "<a,[b]x> a");
    check("%TAG !e! ,foo\n--- a\n", "ERR");          /* a flow indicator first */
    check("%TAG !e! [foo\n--- a\n", "ERR");
    check("%TAG !e! foo{bar\n--- a\n", "ERR");       /* not URI characters */
    check("%TAG !e! foo\"bar\n--- a\n", "ERR");
    check("%TAG !e! foo<bar>\n--- a\n", "ERR");
    check("%TAG !e! tag:\xc3\xa9:\n--- a\n", "ERR");
    check("%TAG !e! %zz\n--- a\n", "ERR");           /* not an escape */
    check("%TAG !e! a%2\n--- a\n", "ERR");

    /* oyl_parser_tag_directive */
    const char *y = "%TAG !e! tag:a%20b:\n%TAG ! !x-\n--- a\n...\n--- b\n";
    oyl_arena *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(y, strlen(y), a);
    const oyl_event *e;
    char got[256];
    size_t n = 0;
    while (oyl_parse_next(p, &e) == OYL_OK && e->type != OYL_EVT_STREAM_END) {
        if (e->type != OYL_EVT_DOC_START) continue;
        oyl_str h, pf;
        for (int i = 0; oyl_parser_tag_directive(p, i, &h, &pf); i++)
            n += (size_t)snprintf(got + n, sizeof got - n, "%.*s=%.*s ", (int)h.len, h.data,
                                  (int)pf.len, pf.data);
        n += (size_t)snprintf(got + n, sizeof got - n, "| ");
    }
    tests_run++;
    if (strcmp(got, "!e!=tag:a b: !=!x- | | ") == 0) {
        tests_passed++;
    } else {
        printf("  FAIL: oyl_parser_tag_directive: %s\n", got);
        tests_failed++;
    }
    oyl_parser_free(p);
    oyl_arena_free(a);
}

/* ── JSON-style input ──────────────────────────────────────── */

static void test_json(void) {
    printf("test_json:\n");
    check("{\"a\": 1, \"b\": [true, null], \"c\": {\"d\": \"e\"}}",
          "{ a 1 b [ true null ] c { d e } }");
    check("[{\"a\": 1}, {\"b\": [2, 3]}, [[]], {}]",
          "[ { a 1 } { b [ 2 3 ] } [ [ ] ] { } ]");
    check("{\"a\":\"x\",\"b\":'y'}", "{ a x b y }");
    check("[1, 2,]", "[ 1 2 ]");
    check("{\"a\" : 1 , \"b\":2}", "{ a 1 b 2 }");
    check("{\"a\": b,:x: 1}", "{ a b :x 1 }");  /* ':' after ',' starts a plain scalar */
}

/* Quoted scalars without escapes are returned as slices of the input;
 * ones with escapes or line breaks are still decoded. */
static void test_quoted_values(void) {
    printf("test_quoted_values:\n");
    check("[\"plain\", 'single', \"\"]", "[ plain single ~ ]");
    check("[\"a\\tb\", 'it''s', \"x\\u00e9\"]", "[ a\tb it's x\xc3\xa9 ]");
    check("[\"line\n  fold\", 'one\n\n  two']", "[ line fold one\ntwo ]");

    const char *yaml = "{\"key\": \"value\"}";
    oyl_arena  *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(yaml, strlen(yaml), a);
    const oyl_event *evt;
    int scalars = 0;
    while (oyl_parse_next(p, &evt) == OYL_OK && evt->type != OYL_EVT_STREAM_END) {
        if (evt->type != OYL_EVT_SCALAR) continue;
        ASSERT(evt->value.data >= yaml && evt->value.data < yaml + strlen(yaml),
               "unescaped double-quoted scalar points into the input");
        scalars++;
    }
    ASSERT(scalars == 2, "two scalars parsed");
    oyl_parser_free(p);
    oyl_arena_free(a);
}

/* ── Scanner error after buffered events ───────────────────── */

/* Events produced before a scan error are delivered before the error, and
 * nothing is invented after it. */
static void test_error_after_events(void) {
    printf("test_error_after_events:\n");
    check("{\"a\": 1, \"b\": \"\\q\"}", "{ a 1 b ERR");
    check("--- \"\\.\"\n", "ERR");
}

/* ── Deep nesting ──────────────────────────────────────────── */

static double now(void) {
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* The flow-key lookahead used to rescan every nested collection, which is
 * quadratic in nesting depth (~1s at 40k levels, minutes at 1M). */
static void test_deep_nesting_linear(void) {
    printf("test_deep_nesting_linear:\n");
    int depth = 200000;
    char *buf = malloc((size_t)depth * 2 + 1);
    memset(buf, '[', depth);
    memset(buf + depth, ']', depth);
    buf[depth * 2] = '\n';

    double t0 = now();
    oyl_arena  *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(buf, (size_t)depth * 2 + 1, a);
    oyl_parser_set_max_events(p, 0);
    oyl_parser_set_max_depth(p, 0);
    const oyl_event *evt;
    oyl_status st;
    int events = 0;
    while ((st = oyl_parse_next(p, &evt)) == OYL_OK &&
           evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE)
        events++;
    double elapsed = now() - t0;

    ASSERT(st == OYL_OK, "deeply nested sequence parses");
    /* STREAM_START, DOC_START, a start and end per level, DOC_END */
    ASSERT(events == depth * 2 + 3, "one start and end event per level");
    ASSERT(elapsed < 2.0, "deep nesting parses in linear time");

    oyl_parser_free(p);
    oyl_arena_free(a);
    free(buf);
}

/* ── Safety limits ─────────────────────────────────────────── */

static oyl_status parse_all(const char *yaml, size_t len, bool eager,
                            int max_depth, const char **msg) {
    oyl_arena  *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(yaml, len, a);
    if (eager) oyl_parser_set_merge(p, true);
    oyl_parser_set_max_events(p, 0);
    if (max_depth >= 0) oyl_parser_set_max_depth(p, max_depth);
    const oyl_event *evt;
    oyl_status st;
    int guard = 0;
    while ((st = oyl_parse_next(p, &evt)) == OYL_OK &&
           evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE &&
           ++guard < 10000000)
        ;
    static char buf[256];
    const char *m = oyl_parser_error(p);
    snprintf(buf, sizeof buf, "%s", m ? m : "");
    *msg = buf;
    oyl_parser_free(p);
    oyl_arena_free(a);
    return st;
}

/* Deep nesting stops with OYL_ERR_LIMIT in both parse modes; the eager
 * (recursive) mode used to overflow the stack. */
static void test_depth_limit(void) {
    printf("test_depth_limit:\n");
    int depth = 100000;
    char *buf = malloc((size_t)depth * 4);
    for (int i = 0; i < depth; i++) memcpy(buf + i * 4, "!t [", 4);
    const char *msg;

    for (int eager = 0; eager <= 1; eager++) {
        oyl_status st = parse_all(buf, (size_t)depth * 4, eager, -1, &msg);
        ASSERT(st == OYL_ERR_LIMIT, "deep nesting hits the depth limit");
        ASSERT(strstr(msg, "depth") != NULL, "depth limit has an error message");
    }

    /* exactly at the limit is fine */
    char ok[2 * 8 + 2];
    memset(ok, '[', 8);
    memset(ok + 8, ']', 8);
    ok[16] = '\0';
    ASSERT(parse_all(ok, 16, false, 8, &msg) == OYL_OK, "depth == limit parses");
    ASSERT(parse_all(ok, 16, true, 8, &msg) == OYL_OK, "depth == limit parses (eager)");
    ASSERT(parse_all(ok, 16, false, 7, &msg) == OYL_ERR_LIMIT, "depth > limit fails");
    ASSERT(parse_all(ok, 16, true, 7, &msg) == OYL_ERR_LIMIT, "depth > limit fails (eager)");

    /* a flow pair's mapping is a level too, however it's written: each of
     * these is four deep */
    static const char *const pairs[] = { "[n: [m: o]]", "[? [? n]]", "[? [? \"n\"]]", "[: [: o]]",
                                         "[n: [[o]]]", "[? n: [m: o]]", "[[n: [m]]]" };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++)
        for (int eager = 0; eager <= 1; eager++) {
            size_t n = strlen(pairs[i]);
            char m[96];
            snprintf(m, sizeof m, "%s: depth 4 parses%s", pairs[i], eager ? " (eager)" : "");
            ASSERT(parse_all(pairs[i], n, eager, 4, &msg) == OYL_OK, m);
            snprintf(m, sizeof m, "%s: depth 3 fails%s", pairs[i], eager ? " (eager)" : "");
            ASSERT(parse_all(pairs[i], n, eager, 3, &msg) == OYL_ERR_LIMIT, m);
        }
    free(buf);
}

/* Hitting the event limit reports OYL_ERR_LIMIT with a message. */
static void test_event_limit(void) {
    printf("test_event_limit:\n");
    const char *yaml = "[a, b, c, d, e, f, g, h, i, j]";
    for (int eager = 0; eager <= 1; eager++) {
        oyl_arena  *a = oyl_arena_new(4096);
        oyl_parser *p = oyl_parser_new(yaml, strlen(yaml), a);
        if (eager) oyl_parser_set_merge(p, true);
        oyl_parser_set_max_events(p, 5);
        const oyl_event *evt;
        oyl_status st;
        while ((st = oyl_parse_next(p, &evt)) == OYL_OK &&
               evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE)
            ;
        ASSERT(st == OYL_ERR_LIMIT, "event limit returns OYL_ERR_LIMIT");
        const char *m = oyl_parser_error(p);
        ASSERT(m && strstr(m, "event limit"), "event limit has an error message");
        oyl_parser_free(p);
        oyl_arena_free(a);
    }

    /* A limit just below the event count is hit on the closing events
     * (DOC_END, STREAM_END). That is an error too, not a stream that ends
     * without STREAM_END: a loop waiting for STREAM_END used to spin.
     * "a: 1\n" has 8 events; "&a x: 1\n" falls back to the eager parser. */
    const char *inputs[] = {"a: 1\n", "&a x: 1\n"};
    for (int k = 0; k < 2; k++) {
        for (int eager = 0; eager <= 1; eager++) {
            for (int max = 1; max <= 8; max++) {
                oyl_arena  *a = oyl_arena_new(4096);
                oyl_parser *p = oyl_parser_new(inputs[k], strlen(inputs[k]), a);
                if (eager) oyl_parser_set_merge(p, true);
                oyl_parser_set_max_events(p, max);
                const oyl_event *evt;
                oyl_status st;
                int n = 0;
                while ((st = oyl_parse_next(p, &evt)) == OYL_OK && n++ < 20 &&
                       evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE)
                    ;
                bool ok = max < 8 ? st == OYL_ERR_LIMIT
                                  : st == OYL_OK && evt->type == OYL_EVT_STREAM_END;
                if (!ok)
                    printf("  input %d, max_events %d (%s): status %d\n", k, max,
                           eager ? "eager" : "incremental", st);
                ASSERT(ok, "a limit below the event count is an error");
                oyl_parser_free(p);
                oyl_arena_free(a);
            }
        }
    }
}

/* The eager parser works a document at a time; its event limit still
 * counts the whole stream. "--- a\n--- b\n--- c\n" has 11 events. */
static void test_event_limit_documents(void) {
    printf("test_event_limit_documents:\n");
    const char *yaml = "--- a\n--- b\n--- c\n";
    for (int eager = 0; eager <= 1; eager++) {
        for (int max = 9; max <= 11; max++) {
            oyl_arena  *a = oyl_arena_new(4096);
            oyl_parser *p = oyl_parser_new(yaml, strlen(yaml), a);
            if (eager) oyl_parser_set_merge(p, true);
            oyl_parser_set_max_events(p, max);
            const oyl_event *evt;
            oyl_status st;
            int n = 0;
            while ((st = oyl_parse_next(p, &evt)) == OYL_OK && evt->type != OYL_EVT_NONE) {
                n++;
                if (evt->type == OYL_EVT_STREAM_END) break;
            }
            ASSERT(max < 11 ? st == OYL_ERR_LIMIT && n <= max : st == OYL_OK && n == 11,
                   "the event limit counts every document");
            oyl_parser_free(p);
            oyl_arena_free(a);
        }
    }
}

/* Documents before an error are delivered by the eager parser too, also
 * after a fallback to it (the flow collection as a key): it parses a
 * document at a time. A document the next one's --- ends is delivered
 * with its end, though the next one fails, as the incremental parser
 * delivers it: by a syntax error, or by malformed UTF-8. */
static void test_documents_before_error(void) {
    printf("test_documents_before_error:\n");
    /* the eager parser delivers no part of the document that fails, the
     * incremental one what is before the error */
    const struct { const char *yaml; oyl_status st; int scalars, docs; } cases[] = {
        { "[a]: x\n--- b\n--- [c\n", OYL_ERR_PARSE, 3, 2 },
        { "a: 1\n---\nb: [c, \x80]\n", OYL_ERR_SCAN, 2, 1 },
        { "a: 1\n--- b\n---\nc: \xff\n", OYL_ERR_SCAN, 3, 2 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int mode = 0; mode <= 2; mode++) {
            const char *yaml = cases[i].yaml;
            oyl_arena  *a = oyl_arena_new(4096);
            oyl_parser *p = oyl_parser_new(yaml, strlen(yaml), a);
            if (mode == 1) oyl_parser_set_merge(p, true);
            if (mode == 2) oyl_parser_set_schema(p, oyl_schema_core());
            const oyl_event *evt;
            oyl_status st;
            int scalars = 0, docs = 0;
            while ((st = oyl_parse_next(p, &evt)) == OYL_OK && evt->type != OYL_EVT_NONE &&
                   evt->type != OYL_EVT_STREAM_END) {
                if (evt->type == OYL_EVT_SCALAR) scalars++;
                if (evt->type == OYL_EVT_DOC_END) docs++;
            }
            ASSERT(st == cases[i].st && docs == cases[i].docs &&
                   (mode == 0 || scalars == cases[i].scalars),
                   "the documents before an error are delivered, with their ends");
            oyl_parser_free(p);
            oyl_arena_free(a);
        }
    }
}

/* Stray flow indicators outside a flow collection are errors, not an
 * endless stream of empty nodes. */
static void test_stray_flow_indicators(void) {
    printf("test_stray_flow_indicators:\n");
    const char *cases[] = { "]", "}", ",", "{a: b}}", "[a]\n]", "a: b\n}",
                            "!!str,", "&a ,", "- !!str, xxx" };
    const char *msg;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int eager = 0; eager <= 1; eager++) {
            oyl_status st = parse_all(cases[i], strlen(cases[i]), eager, -1, &msg);
            tests_run++;
            if (st != OYL_ERR_PARSE) {
                printf("  FAIL: %s (%s): status %d\n", cases[i],
                       eager ? "eager" : "incremental", st);
                tests_failed++;
            } else {
                tests_passed++;
            }
        }
    }
    check("a ]", "a ]");  /* ] is fine inside a block plain scalar */
}

/* Continuation lines of flow collections and quoted scalars must be
 * indented more than the enclosing block; a line starting with the closing
 * bracket or quote may be at any indentation (a common style). */
static void test_continuation_indent(void) {
    printf("test_continuation_indent:\n");
    check("key: [\n  a,\n  b\n]", "{ key [ a b ] }");
    check("key: {\n  a: 1\n}", "{ key { a 1 } }");
    check("[\na,\nb\n]", "[ a b ]");                  /* top level: any indent */
    check("k: \"a\n  b\n\"", "{ k a b  }");
    check("k: [a,\nb]", "{ k [ a ERR");
    check("k: [a\nb]", "{ k [ ERR");     /* a could be a key: the error comes first */
    check("k: \"a\nb\"", "{ k ERR");
    check("k: 'a\nb'", "{ k ERR");
    check("- [\n\tfoo\n ]", "[ [ ERR");               /* tab isn't indentation */
    /* a line continuing a plain scalar may start with an indicator but
     * ": " and "#", at top level too: each is one scalar ("a &b") */
    check("[a\n&b]", "[ a &b ]");
    check("[a\n- b]", "[ a - b ]");
    check("{a: b\n? c}", "{ a b ? c }");
    check("a\n*b", "a *b");
    check("a\n  - b", "a - b");
    check("[a\n#b\n]", "[ a ]");
}

/* Properties on separate lines: in block context the earlier line's
 * belong to the collection, the key line's to the key; in flow context
 * they all belong to one node. */
static void test_props_across_lines(void) {
    printf("test_props_across_lines:\n");
    check("&a\n!t k: v", "&a { <!t> k v }");
    check("!t\n&b k: v", "<!t> { &b k v }");
    check("k: &a\n !t\n  a: b", "{ k &a <!t> { a b } }");  /* BU8L: alone on its line */
    check("&a\n!t\nk: v", "&a <!t> { k v }");
    check("!t\n&a # c\nk: v", "&a <!t> { k v }");
    check("&?\t?\t!\t6", "&? { <!> 6 ~ }");            /* found by fuzzing */
    check("- &a\n  !t k: v", "[ &a { <!t> k v } ]");
    check("x: &a\n  !t k: v", "{ x &a { <!t> k v } }");
    check("x: &a\n  !t y", "{ x &a <!t> y }");
    check("--- &a\n!t x", "&a <!t> x");
    check("!t\n&b x", "&b <!t> x");
    check("[&a\n !t x]", "[ &a <!t> x ]");
    check("[!t\n &b x]", "[ &b <!t> x ]");
    check("{&a\n !t x: y}", "{ &a <!t> x y }");
    /* a compact mapping with an empty first key starts at the ':' (or
     * its props), so the next line's key is a sibling (found by fuzzing) */
    check("- : x\n  k: y", "[ { ~ x k y } ]");
    check("- &a : x\n  !t : y", "[ { &a ~ x <!t> ~ y } ]");
    check("- : x\n   k: y", "[ { ~ ERR");
    /* props on the line before a flow-collection key belong to the
     * mapping, as for scalar keys (found by the overnight fuzz run) */
    check("&a\n[x]: y", "&a { [ x ] y }");
    check("!t\n{x: 1}: y", "<!t> { { x 1 } y }");
    check("&a\n!t [x]: y", "&a { <!t> [ x ] y }");
    check("- &a\n  [x]: y", "[ &a { [ x ] y } ]");
    check("&a [x]: y", "{ &a [ x ] y }");        /* same line: the key's */
    check("k: &a\n  [x]\n", "{ k &a [ x ] }");  /* not a key: unchanged */
    /* props before an empty key in a flow sequence are the key's */
    check("[&a : b]", "[ { &a ~ b } ]");
    check("[&a\n : *b]", "[ { &a ~ *b } ]");
}

/* The flow-key lookahead must not mistake quote characters inside plain
 * scalars for quoted scalars (found by the overnight fuzz run). */
static void test_flow_key_quotes_in_plain(void) {
    printf("test_flow_key_quotes_in_plain:\n");
    check("[a''b]: c", "{ [ a''b ] c }");         /* '' in plain text */
    check("[x/\"\"y]: c", "{ [ x/\"\"y ] c }");
    check("[x  b?  \"b]: c", "{ [ x  b?  \"b ] c }");  /* ? inside a scalar */
    check("[/'''- \"]: c", "{ [ /'''- \" ] c }");      /* - inside a scalar */
    check("['a''b', c]: d", "{ [ a'b c ] d }");    /* real quoted scalars */
    check("{\"a\":\"b\"}: c", "{ { a b } c }");
    check("[? \"a\"]: c", "{ [ { a ~ } ] c }");     /* real ? indicator */
    check("[L ? \"]: x", "{ [ L ? \" ] x }");       /* ? mid-scalar (ClusterFuzzLite) */
    check("[x, ? \"a\"]: c", "{ [ x { a ~ } ] c }"); /* ? starting an entry */
    /* anchors and tags count only when they start a token (ClusterFuzzLite) */
    check("[L & ']: x", "{ [ L & ' ] x }");
    check("[L !t 'x]: y", "{ [ L !t 'x ] y }");
    check("[&a !t 'x']: y", "{ [ &a <!t> x ] y }");
    check("[&n ? x]", "[ ERR");                    /* props can't precede '?' */
    check("[!'' '[']: x", "{ [ <!''> [ ] x }");   /* a tag may contain quotes */
    check("[!:'' ']']: x", "{ [ <!:''> ] ] x }");  /* bracket in the string */
    check("[!<tag:a,b> '[']: y", "{ [ <tag:a,b> [ ] y }");  /* , in a verbatim tag */
    /* a verbatim tag may contain brackets: skipped whole (ClusterFuzzLite) */
    check("[!<![![[> x]: y", "{ [ <![![[> x ] y }");
    check("[!<a]b> x, [c]]: y", "{ [ <a]b> x [ c ] ] y }");
    check("[a!<b], [c]]: x", "[ a!<b ] ERR");      /* "!<" inside text is text */
    /* after a blank that follows text, "!<" may be text as well: here it
     * ends the plain scalar "x !<", and the '>' after is no tag's end
     * (ClusterFuzzLite) */
    check("[[x !<]:!>]", "[ { [ x !< ] <!>> ~ } ]");
    check("[[a !<]:b>]", "[ { [ a !< ] b> } ]");
    check("[{x !<}:!>]", "[ { { x !< ~ } <!>> ~ } ]");
    check("[[a !<b> c]: d]", "[ { [ a !<b> c ] d } ]");
    check("[[&a !<]>]: b]", "[ { [ &a <]> ~ ] b } ]");  /* or a tag, after props */
    /* after a key's ':' a verbatim tag starts a token, as a quoted
     * scalar does */
    check("[[[a]:!<]]>]: c]", "[ { [ { [ a ] <]]> ~ } ] c } ]");
    check("[[a]:!<b]> c]: d", "{ [ { [ a ] <b]> c } ] d }");
    check("[[\"a\":!<]]>]: c]", "[ { [ { a <]]> ~ } ] c } ]");
}

#if defined(MEMORY_TESTS)
/* Peak resident memory of this process, in MB. */
static long peak_rss_mb(void) {
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return r.ru_maxrss / (1024 * 1024);  /* bytes */
#else
    return r.ru_maxrss / 1024;           /* KB */
#endif
}

/* A multi-line plain scalar used to reserve a buffer the size of the rest
 * of the input, so memory grew with (scalars x input size): 2 MB of them
 * asked for tens of GB and failed. */
static void test_plain_scalar_memory(void) {
    printf("test_plain_scalar_memory:\n");
    int entries = 40000;
    size_t cap = (size_t)entries * 64, len = 0;
    char *buf = malloc(cap);
    for (int i = 0; i < entries; i++)
        len += (size_t)snprintf(buf + len, cap - len,
                                "k%d: some plain text\n  continued here\n", i);

    long rss0 = peak_rss_mb();
    oyl_arena  *a = oyl_arena_new(4096);
    oyl_parser *p = oyl_parser_new(buf, len, a);
    oyl_parser_set_max_events(p, 0);
    const oyl_event *evt;
    oyl_status st;
    int scalars = 0;
    while ((st = oyl_parse_next(p, &evt)) == OYL_OK &&
           evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE)
        if (evt->type == OYL_EVT_SCALAR) scalars++;
    long grew = peak_rss_mb() - rss0;

    ASSERT(st == OYL_OK, "many multi-line plain scalars parse");
    ASSERT(scalars == entries * 2, "one key and one value per entry");
    ASSERT(grew < 256, "memory stays proportional to the input");

    oyl_parser_free(p);
    oyl_arena_free(a);
    free(buf);
}

/* AddressSanitizer holds freed memory back (its quarantine), so peak
 * memory there follows what was allocated in all, not what is live. */
#if defined(__SANITIZE_ADDRESS__)
#  define UNDER_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define UNDER_ASAN 1
#  endif
#endif
#ifndef UNDER_ASAN
#  define UNDER_ASAN 0
#endif

/* An anchor near the start of a multi-document stream sends the rest of
 * it to the eager parser, as do merge keys and alias resolution. That
 * parser used to hold every remaining event of the stream at once, so
 * memory grew with the stream instead of the largest document. Each mode
 * runs in a child process, whose peak memory starts afresh. */
static void test_multi_document_memory(void) {
    printf("test_multi_document_memory:\n");
    int docs = 40000;
    size_t cap = (size_t)docs * 96, len = 0;
    char *buf = malloc(cap);
    for (int i = 0; i < docs; i++)
        len += (size_t)snprintf(buf + len, cap - len,
                                "---\nname: &n%d svc-%d\nlabels: {app: a, tier: b}\nref: *n%d\n",
                                i, i, i);

    for (int mode = 0; mode < 3; mode++) {   /* default, merge, resolve */
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            long rss0 = peak_rss_mb();
            oyl_arena  *a = oyl_arena_new(4096);
            oyl_parser *p = oyl_parser_new(buf, len, a);
            oyl_parser_set_max_events(p, 0);
            if (mode == 1) oyl_parser_set_merge(p, true);
            if (mode == 2) oyl_parser_set_resolve(p, true);
            const oyl_event *evt;
            oyl_status st;
            long n = 0;
            while ((st = oyl_parse_next(p, &evt)) == OYL_OK &&
                   evt->type != OYL_EVT_STREAM_END && evt->type != OYL_EVT_NONE)
                n++;
            long grew = peak_rss_mb() - rss0;
            /* 15 events a document, plus STREAM_START */
            _exit(st != OYL_OK || n != (long)docs * 15 + 1 ? 255 : grew > 250 ? 250 : (int)grew);
        }
        int status = 0;
        ASSERT(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status),
               "the child process runs");
        int grew = WEXITSTATUS(status);
        ASSERT(grew != 255, "every document parses");
        if (grew >= 32 && !UNDER_ASAN)
            printf("  mode %d: grew %d MB\n", mode, grew);
        ASSERT(grew < 32 || UNDER_ASAN, "memory follows the largest document, not the stream");
    }
    free(buf);
}
#endif

/* ── Main ───────────────────────────────────────────────────── */

int main(void) {
    test_flow_keys();
    test_flow_keys_plain_quotes();
    test_flow_empty_props();
    test_tag_directives();
    test_json();
    test_quoted_values();
    test_error_after_events();
    test_deep_nesting_linear();
    test_depth_limit();
    test_event_limit();
    test_event_limit_documents();
    test_documents_before_error();
    test_stray_flow_indicators();
    test_tag_before_indicator();
    test_entry_after_multiline_value();
    test_continuation_indent();
    test_props_across_lines();
#if defined(MEMORY_TESTS)
    test_plain_scalar_memory();
    test_multi_document_memory();
#endif
    test_flow_key_quotes_in_plain();

    printf("\n--- Flow tests: %d / %d passed ---\n", tests_passed, tests_run);
    if (tests_failed > 0) printf("    %d FAILED\n", tests_failed);
    return (tests_passed == tests_run) ? 0 : 1;
}
