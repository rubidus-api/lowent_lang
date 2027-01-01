/* g_pass_words.c - bytes that are compared one after another are compared by words, where `readable` allows it.
 *
 *     %a: i8, $1 = load %p, $0                      %a: i32, $1 = load %p, $0
 *     if (%a != 'P') { exit 1, $1 }                 if (%a != 'POST') { exit 1, $1 }
 *     %b: i8, $2 = load (ptradd %p, 1), $1    ->
 *     if (%b != 'O') { exit 1, $2 }
 *     ... 'S', 'T' ...
 *
 * The program stops at the first byte that differs and reads none after it, so the memory there may not exist. Read
 * all the same are only bytes that a `readable` says are there, from its place on to the next call that may reach C.
 * Each byte is still read once: another thread may write them.
 */
#include "g_pass.h"

#include <string.h>

enum { LENGTH = 256 };
enum : uint8_t { STAYS, LOADS, COMPARES, GOES, ASKED }; /* what becomes of a node; ASKED: an if that is left out */

typedef struct { uint32_t load, test, ask, ends; uint8_t byte; bool leaves_if; } step; /* a byte and what is asked of it */
typedef struct { uint32_t first, len; g_place at; } chain; /* steps, one after another */

typedef struct {
    const g_mod *m;
    g_arena a;
    bool *asked;        /* by node: a chain begins there */
    uint32_t *uses;     /* by value */
    uint8_t *fate;      /* by node */
    uint32_t *of;       /* by node: the chain that begins with it; then, by load, test and ask of a word: the word */
    g_vec steps, chains, words;
    g_err err;
    bool any;
} wo;

typedef struct { uint64_t is; uint32_t bytes; g_val val; } word;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static uint32_t first_of(const g_mod *m, uint32_t rg) { return g_mod_rgn(m, (g_region){rg})->first; }
static g_ty type(const g_mod *m, uint32_t v) { return (g_ty)g_mod_val(m, (g_val){v})->ty; }

static void put(wo *x, g_vec *to, const void *one, uint32_t *at) {
    if (x->err == G_OK) x->err = g_vec_push(to, &x->a, one, at);
}

/* ---- chains -------------------------------------------------------------------------------- */

/* The one node of an arm, when there is no other. */
static uint32_t only(const g_mod *m, uint32_t rg) {
    const uint32_t n = first_of(m, rg);
    return n != G_NONE && node(m, n)->next == G_NONE ? n : G_NONE;
}

/* Whether the byte that n loads is asked once, against a number, and is of no other use. */
static bool step_at(const wo *x, uint32_t n, step *s) {
    const g_mod *m = x->m;
    const g_nodeinfo *ld = node(m, n), *t = nullptr, *q = nullptr;
    if (ld->op != G_LOAD || ld->flags & G_NF_VOLATILE || type(m, ld->res) != G_TY_I8 || x->uses[ld->res] != 1) return false;
    uint32_t v = ld->res, at = ld->next;
    uint64_t k;
    for (; at != G_NONE; at = q->next) {
        q = node(m, at);
        if (q->op == G_IF) break;
        if (q->nargs && g_mod_arg(m, q, 0) == v && q->op == G_ZEXT && !t) {
            if (x->uses[v = q->res] != 1) return false;
        } else if (q->nargs && g_mod_arg(m, q, 0) == v && q->op == G_ICMP && !t) {
            t = q;
            s->test = at;
        } else if (!g_op_is_said((g_op)q->op) && !(g_op_flags((g_op)q->op) & G_OPF_PURE)) {
            return false;
        }
    }
    if (at == G_NONE || !t || x->uses[t->res] != 1 || q->nres || g_mod_arg(m, q, 0) != t->res) return false;
    if ((t->sub != G_ICMP_EQ && t->sub != G_ICMP_NE) ) return false;
    const g_valinfo *with = g_mod_val(m, (g_val){g_mod_arg(m, t, 1)});
    if (with->def != G_VD_RESULT || node(m, with->at)->op != G_CONST) return false;
    k = g_mod_const(m, node(m, with->at)->aux)->lo;
    if (type(m, v) == G_TY_I8) k &= 0xff;
    const uint32_t out = only(m, q->sub_rgn + (t->sub == G_ICMP_EQ)), in = only(m, q->sub_rgn + (t->sub != G_ICMP_EQ));
    if (k > 0xff || out == G_NONE || in == G_NONE || node(m, in)->op != G_EXIT || node(m, in)->aux) return false;
    const g_op end = (g_op)node(m, out)->op;
    if (!(end == G_EXIT && node(m, out)->aux) && end != G_RETURN && end != G_TRAP) return false;
    s->load = n;
    s->ask = at;
    s->ends = out;
    s->byte = (uint8_t)k;
    s->leaves_if = t->sub == G_ICMP_NE;
    return true;
}

/* Whether both leave to the same place with the same values, each with the state its own load gives. */
static bool same_end(const g_mod *m, const step *a, const step *b) {
    const g_nodeinfo *p = node(m, a->ends), *q = node(m, b->ends);
    if (a->leaves_if != b->leaves_if || p->op != q->op || p->aux != q->aux || p->nargs != q->nargs) return false;
    for (uint32_t k = 0; k < p->nargs; k++) {
        const uint32_t u = g_mod_arg(m, p, k), v = g_mod_arg(m, q, k);
        if (u != v && (u != node(m, a->load)->res + 1 || v != node(m, b->load)->res + 1)) return false;
    }
    return true;
}

static void end_chain(wo *x, chain *c) {
    if (c->len > 1) {
        const uint32_t n = ((const step *)g_vec_at(&x->steps, c->first))->load;
        x->asked[n] = true;
        x->of[n] = x->chains.len;
        put(x, &x->chains, c, nullptr);
    }
    c->len = 0;
}

static void scan(wo *x, uint32_t rg) {
    const g_mod *m = x->m;
    chain c = {0};
    for (uint32_t n = first_of(m, rg); n != G_NONE && x->err == G_OK; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        step s;
        if (step_at(x, n, &s)) {
            const g_place p = g_place_of(m, g_mod_arg(m, ni, 0));
            const step *was = c.len ? g_vec_at(&x->steps, x->steps.len - 1) : nullptr;
            if (!was || p.base != c.at.base || p.by != c.at.by || p.at != c.at.at + c.len || g_mod_arg(m, ni, 1) != node(m, was->load)->res + 1 ||
                !same_end(m, was, &s)) {
                end_chain(x, &c);
                c = (chain){x->steps.len, 0, p};
            }
            c.len++;
            put(x, &x->steps, &s, nullptr);
            n = s.ask;
        } else if (ni->nsub || (!g_op_is_said((g_op)ni->op) && !(g_op_flags((g_op)ni->op) & G_OPF_PURE))) {
            end_chain(x, &c);
            for (uint32_t k = 0; k < ni->nsub; k++) scan(x, ni->sub_rgn + k);
        }
    }
    end_chain(x, &c);
}

/* ---- words --------------------------------------------------------------------------------- */

static g_err visit(void *ctx, const g_reads *r, uint32_t n) {
    wo *x = ctx;
    const chain *c = g_vec_at(&x->chains, x->of[n]);
    uint32_t len = c->len < LENGTH ? c->len : LENGTH;
    while (len > 1 && !g_reads_bytes(r, g_mod_arg(x->m, node(x->m, n), 0), len)) len--;
    for (uint32_t k = 0; k + 1 < len && x->err == G_OK;) {
        word w = {.bytes = len - k >= 8 ? 8 : len - k >= 4 ? 4 : 2};
        for (uint32_t j = 0; j < w.bytes; j++) {
            const step *s = g_vec_at(&x->steps, c->first + k + j);
            w.is |= (uint64_t)s->byte << (8 * j);
            const uint32_t t = g_mod_arg(x->m, node(x->m, s->test), 0);
            if (t != node(x->m, s->load)->res) x->fate[g_mod_val(x->m, (g_val){t})->at] = GOES;
            x->fate[s->load] = j ? GOES : LOADS;
            x->fate[s->test] = j ? GOES : COMPARES;
            x->fate[s->ask] = j ? ASKED : STAYS;
        }
        const step *s = g_vec_at(&x->steps, c->first + k);
        x->of[s->load] = x->of[s->test] = x->words.len;
        put(x, &x->words, &w, nullptr);
        x->any = true;
        k += w.bytes;
    }
    return x->err;
}

static g_err word_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    wo *x = ctx;
    const g_nodeinfo *ni = node(src, n);
    const uint8_t f = x->fate[n];
    if (f == STAYS) return G_OK;
    *handled = true;
    if (f == GOES || f == ASKED) {
        if (ni->op == G_LOAD) vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 1)];
        return G_OK;
    }
    word *w = g_vec_at(&x->words, x->of[n]);
    g_err e;
    if (f == LOADS) {
        const g_ty ty = w->bytes == 8 ? G_TY_I64 : w->bytes == 4 ? G_TY_I32 : G_TY_I16;
        e = g_b_load(b, ty, vmap[g_mod_arg(src, ni, 0)], 1, vmap[g_mod_arg(src, ni, 1)], &w->val, &vmap[ni->res + 1]);
        if (e != G_OK) return e;
        g_mod_node(dst, (g_node){g_mod_val(dst, w->val)->at})->sub = ni->sub;
        return w->bytes == 2 ? g_b_conv(b, G_ZEXT, w->val, G_TY_I32, &w->val) : G_OK;
    }
    g_val k;
    if ((e = g_b_iconst(b, w->bytes == 8 ? G_TY_I64 : G_TY_I32, w->is, 0, &k)) != G_OK) return e;
    return g_b_icmp(b, (g_icmp)ni->sub, w->val, k, &vmap[ni->res]);
}

g_err g_pass_words(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    if (!g_reads_any(m)) return G_OK;
    wo x = {.m = m};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.steps, sizeof(step), alignof(step));
    g_vec_init(&x.chains, sizeof(chain), alignof(chain));
    g_vec_init(&x.words, sizeof(word), alignof(word));
    void *p1, *p2, *p3, *p4;
    g_err e;
    if ((e = g_arena_alloc(&x.a, ((size_t)m->vals.len + 1) * sizeof(uint32_t), alignof(uint32_t), &p1)) != G_OK ||
        (e = g_arena_alloc(&x.a, (size_t)m->nodes.len + 1, 1, &p2)) != G_OK ||
        (e = g_arena_alloc(&x.a, ((size_t)m->nodes.len + 1) * sizeof(uint32_t), alignof(uint32_t), &p3)) != G_OK ||
        (e = g_arena_alloc(&x.a, (size_t)m->nodes.len + 1, 1, &p4)) != G_OK)
        goto out;
    x.uses = p1;
    x.fate = p2;
    x.of = p3;
    x.asked = p4;
    memset(x.of, 0xff, ((size_t)m->nodes.len + 1) * sizeof(uint32_t));
    for (uint32_t n = 0; n < m->nodes.len; n++)
        for (uint32_t k = 0; k < node(m, n)->nargs; k++) x.uses[g_mod_arg(m, node(m, n), k)]++;
    for (uint32_t s = 0; s < m->syms.len; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) scan(&x, g_mod_sym(m, (g_sym){s})->body);
    if ((e = x.err) == G_OK && x.chains.len) e = g_reads_tell(m, x.asked, visit, &x);
    if (e != G_OK || !x.any) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, word_cb, &x);
    if (e != G_OK) {
        g_mod_free(&dst);
        goto out;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
out:
    g_arena_free(&x.a);
    return e;
}
