/*
 * upgrade_reads.h — what oyl_upgrade promises, checked from outside it: the
 * input and the output read by each reader through the public API, none of
 * oyl_upgrade's own decisions. Shared by fuzz/fuzz_parser.c and
 * test/test_upgrade.c.
 *
 * The readers of the source are the one the upgrade's parser named
 * (oyl_dialect_yaml11() for PyYAML, oyl_dialect_goyaml2()), or with none
 * named, PyYAML and go-yaml v2, less the one the file rules out (\' in
 * double quotes is an error to PyYAML, %YAML 1.2 to go-yaml v2). For each,
 * and each document that doesn't choose YAML 1.2:
 *
 *  - Values: each mapping has the same values to the reader after as
 *    before, merges applied, so that no rewrite joins two keys, parts one,
 *    or changes which a merge overrides. A pair commented out (a key
 *    go-yaml v2's merge overrides) held no value the reader saw.
 *  - Scalars: each value keeps the reader's value, unless
 *    OYL_UPGRADE_VALUES_KEEP_TEXT; each key too, under
 *    OYL_UPGRADE_KEYS_KEEP_VALUE. Otherwise (a key by default) it keeps
 *    YAML 1.2's reading of the source, read with the reader's syntax
 *    (but a block scalar ending the input gets its line feed), unless
 *    YAML 1.2 rejects it. An int beyond 64 bits is compared by its value.
 *  - Structure: each node of the output is the input's, under the same
 *    parent, a key where it was one, an alias to the same node.
 *  - The output reads in each reader and YAML 1.2, and merges too costly
 *    to work out (OYL_ERR_LIMIT) are a failure: oyl_upgrade refuses them.
 *  - With nothing left in the document (each fix in it fixed), the output
 *    reads the same in the reader and in YAML 1.2: each mapping the same
 *    values, each scalar the same value.
 *
 * ur_check() returns NULL, or what failed.
 */
#ifndef OYL_UPGRADE_READS_H
#define OYL_UPGRADE_READS_H

#include "oyl/oyl.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const oyl_dialect *dialect;
    bool               ts_text;   /* hands a program a timestamp as its text */
    const char        *name;
} ur_reader;

/* A scalar as a reader takes it: its value, and for text whether it is a
 * number (an int beyond 64 bits), a timestamp or a string */
typedef struct {
    oyl_value v;
    int       cls;   /* text: 0 a string, 1 a number, 2 a timestamp */
    bool      big;   /* an int beyond 64 bits: its text, as py says */
    bool      py;    /* read by PyYAML's int constructor, else YAML 1.2's Core */
} ur_taken;

static bool ur_str_eq(oyl_str a, oyl_str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

/* False if its tag rejects it */
static bool ur_take(const oyl_tree *t, uint32_t i, bool ts_text, ur_taken *out) {
    memset(out, 0, sizeof *out);
    if (oyl_node_value(t, i, &out->v) != OYL_OK) return false;
    if (out->v.kind == OYL_VALUE_STR) {
        const oyl_schema *sc = oyl_dialect_schema(oyl_tree_dialect(t));
        oyl_str tag = oyl_node_tag(t, i);
        out->py = sc == oyl_schema_yaml11();
        /* PyYAML resolves a scalar tagged ! as if plain, in any style:
         * `! 0x10000000000000000` is an int to it (ClusterFuzzLite) */
        if (out->py && tag.len == 1 && tag.data[0] == '!') tag = oyl_schema_resolve(sc, out->v.as.s, OYL_SCALAR_PLAIN);
        if (ur_str_eq(tag, OYL_TAG_INT) || ur_str_eq(tag, OYL_TAG_FLOAT)) out->cls = 1;
        else if (ur_str_eq(tag, OYL_TAG_TIMESTAMP) && !ts_text) out->cls = 2;
        out->big = ur_str_eq(tag, OYL_TAG_INT);
    }
    return true;
}

/* ── Ints beyond 64 bits, by their value ─────────────────── */

/* At most this many digits: a fuzzer's input is shorter */
#define UR_BIG_MAX 8192

static bool ur_py_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

/* An int beyond 64 bits that PyYAML's constructor (py) or YAML 1.2's Core
 * reads from `text`: its sign and decimal digits, malloc'd, or NULL where
 * this can't tell (a form PyYAML's int() reads that this doesn't). Written
 * apart from Oyl's own, from PyYAML's construct_yaml_int and YAML 1.2.2. */
static char *ur_big(oyl_str text, bool py) {
    if (text.len > UR_BIG_MAX) return NULL;
    char buf[UR_BIG_MAX + 1];
    size_t n = 0, from = 0, to = text.len;
    /* int() takes blanks around; one before means no sign or prefix of
     * PyYAML's own is seen, as it looks at the first character */
    bool lead = false;
    if (py) {
        while (to > from && (ur_py_space(text.data[to - 1]) || text.data[to - 1] == '_')) to--;
        while (from < to && (ur_py_space(text.data[from]) || text.data[from] == '_')) lead |= text.data[from++] != '_';
    }
    for (size_t i = from; i < to; i++) {
        char c = text.data[i];
        if (c == '_' && py) continue;   /* value.replace('_', '') */
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '+' ||
              c == '-' || c == ':'))
            return NULL;
        buf[n++] = c;
    }
    buf[n] = '\0';
    const char *v = buf;
    bool neg = false;
    if (*v == '-' || *v == '+') neg = *v++ == '-';
    int base = 10;
    if (py && lead) {
        base = strchr(v, ':') ? 60 : 10;
    } else if (py) {
        if (v[0] == '0' && v[1] == 'b') { base = 2; v += 2; }
        else if (v[0] == '0' && v[1] == 'x') { base = 16; v += 2; }
        else if (v[0] == '0' && (v[1] == 'o' || v[1] == 'O')) { base = 8; v += 2; }   /* int(v, 8) */
        else if (v[0] == '0') base = 8;
        else if (strchr(v, ':')) base = 60;
    } else if (v[0] == '0' && (v[1] == 'x' || v[1] == 'o')) {
        base = v[1] == 'x' ? 16 : 8;
        v += 2;
    }
    /* the value in limbs of 9 decimal digits, the lowest first */
    size_t cap = n / 2 + 4, len = 0;
    uint32_t *l = calloc(cap, sizeof *l);
    char *out = l ? malloc(cap * 9 + 2) : NULL;
    if (!out) { free(l); return NULL; }
    uint32_t part = 0;
    bool any = false, first = true;
    for (const char *c = v;; c++) {
        uint32_t m, d;
        if (base == 60 && first) {   /* the first part's decimal digits, then times 60 plus each part */
            if (*c == ':' && any) {
                first = any = false;
                continue;
            }
            if (*c < '0' || *c > '9') goto vague;
            m = 10;
            d = (uint32_t)(*c - '0');
            any = true;
        } else if (base == 60) {
            if (*c >= '0' && *c <= '9') {
                part = part * 10 + (uint32_t)(*c - '0');
                any = true;
                if (part > 100000000) goto vague;
                continue;
            }
            if ((*c != ':' && *c) || !any) goto vague;
            m = 60;
            d = part;
            part = 0;
            any = false;
        } else {
            if (!*c) break;
            d = *c >= '0' && *c <= '9' ? (uint32_t)(*c - '0') : *c >= 'a' && *c <= 'f' ? (uint32_t)(*c - 'a' + 10)
              : *c >= 'A' && *c <= 'F' ? (uint32_t)(*c - 'A' + 10) : 99;
            if (d >= (uint32_t)base) goto vague;
            m = (uint32_t)base;
            any = true;
        }
        uint64_t carry = d;
        for (size_t k = 0; k < len; k++) {
            uint64_t x = (uint64_t)l[k] * m + carry;
            l[k] = (uint32_t)(x % 1000000000u);
            carry = x / 1000000000u;
        }
        for (; carry; carry /= 1000000000u) {
            if (len == cap) goto vague;
            l[len++] = (uint32_t)(carry % 1000000000u);
        }
        if (base == 60 && !first && !*c) break;
    }
    if (!any && base != 60) goto vague;
    size_t o = 0;
    out[o++] = neg ? '-' : '+';
    if (!len) out[o++] = '0';
    for (size_t k = len; k > 0; k--) o += (size_t)snprintf(out + o, 10, k == len ? "%u" : "%09u", (unsigned)l[k - 1]);
    free(l);
    return out;
vague:
    free(l);
    free(out);
    return NULL;
}

/* -0.0 apart from 0.0, as a value; NaN the same as NaN */
static bool ur_same(const ur_taken *a, const ur_taken *b) {
    if (a->v.kind != b->v.kind || a->cls != b->cls) return false;
    if (a->big && b->big && a->v.kind == OYL_VALUE_STR) {
        /* one it can't work out: it can't tell */
        char *x = ur_big(a->v.as.s, a->py), *y = ur_big(b->v.as.s, b->py);
        bool eq = x && y ? strcmp(x, y) == 0 : true;
        free(x);
        free(y);
        return eq;
    }
    switch (a->v.kind) {
    case OYL_VALUE_NULL:  return true;
    case OYL_VALUE_BOOL:  return a->v.as.b == b->v.as.b;
    case OYL_VALUE_INT:   return a->v.as.i == b->v.as.i;
    case OYL_VALUE_UINT:  return a->v.as.u == b->v.as.u;
    case OYL_VALUE_FLOAT:
        if (isnan(a->v.as.f) || isnan(b->v.as.f)) return isnan(a->v.as.f) && isnan(b->v.as.f);
        return a->v.as.f == b->v.as.f && !signbit(a->v.as.f) == !signbit(b->v.as.f);
    default:              return ur_str_eq(a->v.as.s, b->v.as.s);
    }
}

static bool ur_is_merge_key(const oyl_tree *t, uint32_t i) {
    return ur_str_eq(oyl_node_tag(t, i), OYL_TAG_MERGE);
}

/* Which output node each input node is (OYL_NO_NODE: in a pair commented
 * out); false if the trees aren't alike */
static bool ur_align(const oyl_tree *in, const oyl_tree *out, const oyl_fix *fx, size_t nf,
                     uint32_t *map) {
    uint32_t nin, nout;
    const oyl_node *a = oyl_tree_nodes(in, &nin), *b = oyl_tree_nodes(out, &nout);
    size_t base = oyl_tree_base(in);
    uint32_t j = 0;
    for (uint32_t i = 0; i < nin;) {
        bool gone = false;
        /* an empty key starts where the next token does, which may begin a
         * pair commented out; oyl_upgrade comments out none with an empty key */
        if ((a[i].flags & OYL_NODE_KEY) && a[i].end > a[i].start) {
            size_t at = base + a[i].start;
            for (size_t f = 0; f < nf && !gone; f++)
                gone = fx[f].fixed && fx[f].kind == OYL_FIX_MERGE && at >= fx[f].mark.offset &&
                       at < fx[f].mark.offset + fx[f].before.len;
        }
        if (gone) {
            /* the key and its value */
            uint32_t v = i + a[i].span, past = v < nin ? v + a[v].span : nin;
            for (; i < past; i++) map[i] = OYL_NO_NODE;
            continue;
        }
        if (j >= nout || b[j].kind != a[i].kind || (b[j].flags & OYL_NODE_KEY) != (a[i].flags & OYL_NODE_KEY))
            return false;
        /* under the same parent, and an alias to the same node */
        if (!a[i].parent != !b[j].parent || (a[i].parent && map[i - a[i].parent] != j - b[j].parent))
            return false;
        if (a[i].kind == OYL_NODE_ALIAS) {
            uint32_t ta = oyl_node_target(in, i), tb = oyl_node_target(out, j);
            if (ta < i && map[ta] != tb) return false;
        }
        map[i++] = j++;
    }
    return j == nout;
}

static int ur_cmp_u32(const void *x, const void *y) {
    uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y;
    return (a > b) - (a < b);
}

static int ur_cmp_str(const void *x, const void *y) {
    return strcmp(*(char *const *)x, *(char *const *)y);
}

/* Do two of these keys read as one int beyond 64 bits? The tree tells
 * such keys apart by their text (oyl_node_entries), its reader by their
 * value, so it can't say which values the reader sees. One that can't be
 * worked out might be any. True for memory too: it can't tell */
static bool ur_big_twice(const oyl_tree *t, const oyl_pair *pairs, size_t n) {
    char **v = malloc((n ? n : 1) * sizeof *v);
    size_t nv = 0, vague = 0;
    bool twice = false;
    if (!v) return true;
    for (size_t k = 0; k < n; k++) {
        uint32_t key = oyl_node_target(t, pairs[k].key);
        ur_taken x;
        if (oyl_tree_nodes(t, NULL)[key].kind != OYL_NODE_SCALAR || !ur_take(t, key, false, &x) || !x.big ||
            x.v.kind != OYL_VALUE_STR)
            continue;
        if (!(v[nv] = ur_big(x.v.as.s, x.py))) vague++;
        else nv++;
    }
    if (vague) {
        twice = nv + vague > 1;
    } else if (nv > 1) {
        qsort(v, nv, sizeof *v, ur_cmp_str);
        for (size_t k = 1; k < nv && !twice; k++) twice = strcmp(v[k - 1], v[k]) == 0;
    }
    for (size_t k = 0; k < nv; k++) free(v[k]);
    free(v);
    return twice;
}

/* Is one of these keys a timestamp, to a PyYAML that hands programs a
 * timestamp as its text? Its tree compares such keys by their instant, as
 * Python does datetimes, so two of one instant written otherwise are one
 * key to the tree and two to the reader: it can't say which values the
 * reader sees (found by fuzzing) */
static bool ur_ts_text_key(const oyl_tree *t, const oyl_pair *pairs, size_t n) {
    if (oyl_dialect_schema(oyl_tree_dialect(t)) != oyl_schema_yaml11()) return false;
    for (size_t k = 0; k < n; k++) {
        uint32_t key = oyl_node_target(t, pairs[k].key);
        ur_taken x;
        if (oyl_tree_nodes(t, NULL)[key].kind == OYL_NODE_SCALAR && ur_take(t, key, false, &x) && x.cls == 2)
            return true;
    }
    return false;
}

/* Mapping m's values to its tree's reader (one handing programs a
 * timestamp as its text, if ts_text), merges applied, each through map if
 * given, sorted, into *vals (malloc'd). 0: done; 1: they can't be had
 * (memory); 2: one maps to no node; 3: merges too costly to work out; 4:
 * the tree can't say, as two keys read as one int beyond 64 bits
 * (ur_big_twice) or a key is a timestamp the reader has as text
 * (ur_ts_text_key) */
static int ur_values(const oyl_tree *t, uint32_t m, const uint32_t *map, bool ts_text, oyl_arena *ea,
                     uint32_t **vals, size_t *n) {
    const oyl_pair *pairs;
    oyl_arena_reset(ea);
    *vals = NULL;
    oyl_status st = oyl_node_entries(t, m, 0, ea, &pairs, n);
    if (st != OYL_OK) return st == OYL_ERR_LIMIT ? 3 : 1;
    *vals = malloc((*n ? *n : 1) * sizeof **vals);
    if (!*vals) return 1;
    for (size_t k = 0; k < *n; k++) {
        uint32_t v = pairs[k].value;
        if (map && (v = map[v]) == OYL_NO_NODE) return 2;
        (*vals)[k] = v;
    }
    if (ur_big_twice(t, pairs, *n) || (ts_text && ur_ts_text_key(t, pairs, *n))) return 4;
    qsort(*vals, *n, sizeof **vals, ur_cmp_u32);
    return 0;
}

static char ur_why[256];

static const char *ur_fail(const char *what, const ur_reader *r, const oyl_tree *t, uint32_t i) {
    snprintf(ur_why, sizeof ur_why, "%s, to %s, at offset %zu", what, r->name,
             oyl_tree_base(t) + oyl_tree_nodes(t, NULL)[i].start);
    return ur_why;
}

/* Do mapping m of a and mapping n of b (a's m mapped through map, if given)
 * have the same values? NULL: yes, or they can't be had for memory, or
 * the trees can't say (ur_values' 4) */
static const char *ur_same_values(const oyl_tree *a, uint32_t m, const uint32_t *map,
                                  const oyl_tree *b, uint32_t n, oyl_arena *ea,
                                  const ur_reader *r, const char *what) {
    uint32_t *va = NULL, *vb = NULL;
    size_t na = 0, nb = 0;
    const char *why = NULL;
    int sa = ur_values(a, m, map, r->ts_text, ea, &va, &na),
        sb = sa == 0 ? ur_values(b, n, NULL, r->ts_text, ea, &vb, &nb) : 0;
    if (sa == 2) why = ur_fail("a value the reader saw was commented out", r, a, m);
    else if (sa == 3 || sb == 3) why = ur_fail("merges too costly to work out, yet upgraded", r, a, m);
    /* sa or sb 4: the trees can't say; each scalar is still compared, and
     * oyl_upgrade counts such keys as the reader does itself */
    else if (sa == 0 && sb == 0 && (na != nb || (na && memcmp(va, vb, na * sizeof *va) != 0)))
        why = ur_fail(what, r, a, m);
    free(va);
    free(vb);
    return why;
}

/* One document, s as reader r reads the input, o the output, c the output
 * as YAML 1.2 reads it, s12 the input as YAML 1.2 reads it (NULL: not had) */
static const char *ur_document(const oyl_tree *s, const oyl_tree *o, const oyl_tree *c,
                               const oyl_tree *s12, const ur_reader *r, unsigned flags,
                               const oyl_fix *fx, size_t nf, oyl_arena *ea) {
    uint32_t ns, no, nc;
    const oyl_node *sn = oyl_tree_nodes(s, &ns);
    const oyl_node *on = oyl_tree_nodes(o, &no);
    const oyl_node *cn = oyl_tree_nodes(c, &nc);
    if (no != nc) return ur_fail("the output's nodes differ in YAML 1.2", r, s, 0);
    for (uint32_t j = 0; j < no; j++)
        if (on[j].kind != cn[j].kind) return ur_fail("the output's nodes differ in YAML 1.2", r, s, 0);
    uint32_t *map = malloc((ns ? ns : 1) * sizeof *map);
    if (!map) return NULL;
    const char *why = NULL;
    if (!ur_align(s, o, fx, nf, map)) why = ur_fail("the output's nodes aren't the input's", r, s, 0);

    /* each mapping's values, and each scalar's value, to the source's reader */
    for (uint32_t i = 0; i < ns && !why; i++) {
        if (map[i] == OYL_NO_NODE) continue;
        if (sn[i].kind == OYL_NODE_MAPPING)
            why = ur_same_values(s, i, map, o, map[i], ea, r,
                                 "a mapping's values differ after the upgrade");
        else if (sn[i].kind == OYL_NODE_SCALAR) {
            bool key = (sn[i].flags & OYL_NODE_KEY) != 0;
            bool keep12 = key ? !(flags & OYL_UPGRADE_KEYS_KEEP_VALUE) : (flags & OYL_UPGRADE_VALUES_KEEP_TEXT) != 0;
            ur_taken before, after;
            if (ur_is_merge_key(s, i)) continue;
            if (keep12) {
                /* YAML 1.2's reading kept, unless it rejects the source */
                if (!s12 || !ur_take(s12, i, false, &before)) continue;
                if (!ur_take(c, map[i], false, &after) || !ur_same(&before, &after))
                    why = ur_fail(key ? "a key's YAML 1.2 reading changed" : "a value's YAML 1.2 reading changed",
                                  r, s, i);
                continue;
            }
            if (!ur_take(s, i, r->ts_text, &before)) continue;
            if (!ur_take(o, map[i], r->ts_text, &after) || !ur_same(&before, &after))
                why = ur_fail(key ? "a key's value changed" : "a value changed", r, s, i);
        }
    }

    /* nothing left: the output reads the same in the reader and YAML 1.2 */
    bool left = false;
    size_t from = oyl_tree_base(s), to = from + sn[0].end;
    for (size_t f = 0; f < nf && !left; f++)
        left = !fx[f].fixed && fx[f].mark.offset >= from && fx[f].mark.offset <= to;
    bool errs = false;
    for (uint32_t j = 0; j < no && !why && !left; j++) {
        if (on[j].kind != OYL_NODE_SCALAR) continue;
        ur_taken ro, rc;
        bool ok_o = ur_take(o, j, r->ts_text, &ro);
        /* a merge key YAML 1.2 reads otherwise, as the key "<<"; but one
         * its tag rejects (!!merge x, to PyYAML) errs, as any scalar does */
        if (ur_is_merge_key(o, j)) {
            errs |= !ok_o;
            continue;
        }
        bool ok_c = ur_take(c, j, false, &rc);
        if (!ok_o || !ok_c) { errs = true; continue; }
        if (!ur_same(&ro, &rc)) why = ur_fail("the output reads otherwise in YAML 1.2", r, o, j);
    }
    for (uint32_t j = 0; j < no && !why && !left && !errs; j++)
        if (on[j].kind == OYL_NODE_MAPPING)
            why = ur_same_values(o, j, NULL, c, j, ea, r,
                                 "the output's mapping has other values in YAML 1.2");
    free(map);
    return why;
}

static oyl_parser *ur_parser(const char *in, size_t len, const oyl_dialect *dl, int max_events,
                             oyl_arena *a) {
    oyl_parser *p = oyl_parser_new(in, len, a);
    if (!p) return NULL;
    if (max_events >= 0) oyl_parser_set_max_events(p, max_events);
    oyl_parser_set_dialect(p, dl);
    return p;
}

/* Does the whole input read in dl? *left: a document chooses another version */
static bool ur_reads(const char *in, size_t len, const oyl_dialect *dl, int max_events,
                     oyl_arena *a, bool *left) {
    oyl_parser *p = ur_parser(in, len, dl, max_events, a);
    if (!p) return false;
    *left = false;
    oyl_status st;
    for (;;) {
        oyl_tree *t = NULL;
        st = oyl_parse_tree(p, &t);
        if (st != OYL_OK || !t) break;
        int major, minor;
        oyl_dialect_version(oyl_tree_dialect(t), &major, &minor);
        if (minor != 1) *left = true;
        oyl_tree_free(t);
    }
    oyl_parser_free(p);
    return st == OYL_OK;
}

/* @p in upgraded to @p out with @p flags by a parser of dialect @p named
 * (NULL or YAML 1.2's: no reader named), its fixes @p fx; @p max_events
 * the parser's event limit (-1: the default) */
static const char *ur_check(const char *in, size_t len, oyl_str out, const oyl_dialect *named,
                            unsigned flags, const oyl_fix *fx, size_t nf, int max_events) {
    ur_reader rs[2];
    int nr = 0;
    bool py_ts = (flags & OYL_UPGRADE_TIMESTAMPS_TEXT) != 0;
    oyl_arena *a = oyl_arena_new(4096), *ea = oyl_arena_new(4096);
    const char *why = NULL;
    if (!a || !ea) goto done;
    if (named == oyl_dialect_yaml11()) {
        rs[nr++] = (ur_reader){ named, py_ts, "PyYAML" };
    } else if (named == oyl_dialect_goyaml2()) {
        rs[nr++] = (ur_reader){ named, true, "go-yaml v2" };
    } else if (!named || named == oyl_dialect_yaml12()) {
        bool left;
        bool py = ur_reads(in, len, oyl_dialect_yaml11(), max_events, a, &left);
        if (py) rs[nr++] = (ur_reader){ oyl_dialect_yaml11(), py_ts, "PyYAML" };
        if (!py || !left) rs[nr++] = (ur_reader){ oyl_dialect_goyaml2(), true, "go-yaml v2" };
    }
    for (int r = 0; r < nr && !why; r++) {
        /* the source in YAML 1.2: Core's types, the reader's syntax, but a
         * block scalar ending the input gets its line feed */
        const oyl_dialect *d12 = oyl_dialect_new(a, "1.1", oyl_schema_core(),
                                                 oyl_dialect_syntax(rs[r].dialect) &
                                                     ~(unsigned)(OYL_SYNTAX_EOF_NO_BREAK | OYL_SYNTAX_YAML11_ONLY),
                                                 OYL_MERGE_NONE);
        oyl_parser *ps = ur_parser(in, len, rs[r].dialect, max_events, a);
        oyl_parser *po = ur_parser(out.data, out.len, rs[r].dialect, max_events, a);
        oyl_parser *pc = ur_parser(out.data, out.len, oyl_dialect_yaml12(), max_events, a);
        oyl_parser *p12 = d12 ? ur_parser(in, len, d12, max_events, a) : NULL;
        while (ps && po && pc && !why) {
            oyl_tree *s = NULL, *o = NULL, *c = NULL, *s12 = NULL;
            oyl_status ss = oyl_parse_tree(ps, &s);
            if (ss != OYL_OK || !s) {
                /* the source's end, or an error past what the upgrade read */
                if (ss == OYL_OK && (oyl_parse_tree(po, &o) != OYL_OK || o))
                    why = "the output has another number of documents";
                oyl_tree_free(o);
                break;
            }
            oyl_status so = oyl_parse_tree(po, &o), sc = oyl_parse_tree(pc, &c);
            if (p12 && (oyl_parse_tree(p12, &s12) != OYL_OK || !s12)) {
                oyl_parser_free(p12);
                p12 = NULL;
            }
            if (so == OYL_ERR_MEMORY || sc == OYL_ERR_MEMORY) {
                /* can't tell */
            } else if (so != OYL_OK || sc != OYL_OK) {
                snprintf(ur_why, sizeof ur_why, "the output doesn't read in %s: %s",
                         so != OYL_OK ? rs[r].name : "YAML 1.2", oyl_parser_error(so != OYL_OK ? po : pc));
                why = ur_why;
            } else if (!o || !c) {
                why = "the output has another number of documents";
            } else {
                int major, minor;
                oyl_dialect_version(oyl_tree_dialect(s), &major, &minor);
                if (minor == 1) why = ur_document(s, o, c, s12, &rs[r], flags, fx, nf, ea);
            }
            oyl_tree_free(s);
            oyl_tree_free(o);
            oyl_tree_free(c);
            oyl_tree_free(s12);
            if (so != OYL_OK || sc != OYL_OK) break;
        }
        if (ps) oyl_parser_free(ps);
        if (po) oyl_parser_free(po);
        if (pc) oyl_parser_free(pc);
        if (p12) oyl_parser_free(p12);
        oyl_arena_reset(a);
    }
done:
    if (a) oyl_arena_free(a);
    if (ea) oyl_arena_free(ea);
    return why;
}

#endif
