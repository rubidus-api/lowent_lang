/* g_pass_sets.c - one value held against several constants, asked at once.
 *
 *     c == ' ' || c == '\n' || c == '\r' || c == '\t'      c <= 32 && (0x100002600 >> c & 1)
 *     '0' <= c && c <= '9'                             ->   c - '0' <= 9
 *
 * reaches G-IR as ifs and blocks that do nothing but compare c. Whatever their shape, what they give is 1
 * for some values of c and 0 for the others: the pass works out that set, by walking the regions with the
 * values of c that come each way, and writes the cheapest question that has it. A set that is one run of
 * numbers (or all but one run) takes one comparison; one that differs from "no" or from "yes" only within
 * 64 numbers in a row takes a comparison and a look into a table of bits. It is left alone when that asks
 * no less than was asked before. A block that is left with nothing to do is taken away.
 *
 * The shape must be whole for this: it runs before `skip` and `short`, which send each comparison where it
 * leads. Nothing is asked of c that was not asked before, and nothing with an effect is touched.
 */
#include "g_pass.h"

#include <string.h>

enum {
    RUNS = 8,   /* the most runs of numbers in a set */
    LONG = 96,  /* the most nodes looked at from one */
    NEST = 12   /* the most regions deep */
};

typedef struct {
    uint32_t n;
    uint64_t lo[RUNS], hi[RUNS]; /* in order, none touching the next */
} set;

typedef enum { IS_NOT, IS_NUMBER, IS_BIT, IS_STATE } what;

/* What is known of a value: a number; 1 where x is in `s` and 0 elsewhere; or another name of a state. */
typedef struct {
    uint8_t is;     /* what */
    uint8_t asked;  /* comparisons it took, 255 at the most */
    uint32_t x;     /* the value compared, or the state */
    uint64_t k;
    set s;
} info;

typedef struct {
    bool run;          /* one run of numbers, lo to hi; else bits of a table over them */
    bool turned;       /* 1 for what is not in it */
    uint64_t lo, hi, bits;
} question;

/* A node written otherwise: its result `which` asks q of x, its state is another name of st. */
typedef struct {
    question q;
    uint32_t x, which, st;
} instead;

typedef struct {
    set at;         /* the x that leave for this region's results */
    uint32_t res, nres;
} frame;

typedef struct {
    const g_mod *m;
    info *of;       /* by value */
    uint32_t *seen; /* by value: the walk that made it */
    uint32_t walk, left, x;
    uint64_t top;   /* the greatest number of x's type */
    frame up[NEST];
    g_vec all;      /* instead */
    uint32_t *fold; /* by node: its instead, G_NONE for most */
} sets;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

/* ---- sets ------------------------------------------------------------------------------- */

/* Adds the run lo..hi, which lies past every run of s. */
static bool add(set *s, uint64_t lo, uint64_t hi) {
    if (s->n && s->hi[s->n - 1] + 1 == lo) {
        s->hi[s->n - 1] = hi;
        return true;
    }
    if (s->n == RUNS) return false;
    s->lo[s->n] = lo;
    s->hi[s->n++] = hi;
    return true;
}

/* The numbers up to top that are not in s. */
static bool others(const set *s, uint64_t top, set *out) {
    set r = {0};
    uint64_t from = 0;
    for (uint32_t k = 0; k < s->n; k++) {
        if (s->lo[k] > from && !add(&r, from, s->lo[k] - 1)) return false;
        if (s->hi[k] == top) {
            *out = r;
            return true;
        }
        from = s->hi[k] + 1;
    }
    if (!add(&r, from, top)) return false;
    *out = r;
    return true;
}

static bool both(const set *a, const set *b, set *out) {
    set r = {0};
    for (uint32_t i = 0, j = 0; i < a->n && j < b->n;) {
        const uint64_t lo = a->lo[i] > b->lo[j] ? a->lo[i] : b->lo[j], hi = a->hi[i] < b->hi[j] ? a->hi[i] : b->hi[j];
        if (lo <= hi && !add(&r, lo, hi)) return false;
        if (a->hi[i] < b->hi[j]) i++;
        else j++;
    }
    *out = r;
    return true;
}

static bool either(const set *a, const set *b, uint64_t top, set *out) {
    set na, nb, r;
    return others(a, top, &na) && others(b, top, &nb) && both(&na, &nb, &r) && others(&r, top, out);
}

/* The x of which `x p k` holds, for an unsigned or an equal p. */
static bool holding(g_icmp p, uint64_t k, uint64_t top, set *out) {
    set r = {0};
    bool turned = false;
    switch (p) {
    case G_ICMP_NE: turned = true; [[fallthrough]];
    case G_ICMP_EQ: (void)add(&r, k, k); break;
    case G_ICMP_UGE: turned = true; [[fallthrough]];
    case G_ICMP_ULT: if (k) (void)add(&r, 0, k - 1); break;
    case G_ICMP_UGT: turned = true; [[fallthrough]];
    case G_ICMP_ULE: (void)add(&r, 0, k); break;
    default: return false;
    }
    if (turned) return others(&r, top, out);
    *out = r;
    return true;
}

/* ---- what the values are ----------------------------------------------------------------- */

static uint64_t top_of(const g_mod *m, uint32_t v) {
    const g_ty t = (g_ty)g_mod_val(m, (g_val){v})->ty;
    if (!g_ty_is_int(t) || t == G_TY_I128) return 0;
    const unsigned w = g_ty_bits(t, m->ptr_bits);
    return w < 64 ? (1ull << w) - 1 : ~0ull;
}

/* The set of a value known to be 0 or 1. */
static bool as_set(const sets *w, const info *v, set *s) {
    if (v->is == IS_BIT) *s = v->s;
    else if (v->is == IS_NUMBER && v->k <= 1) *s = v->k ? (set){1, {0}, {w->top}} : (set){0};
    else return false;
    return true;
}

static uint8_t more(uint32_t a, uint32_t b) { return (uint8_t)(a + b < 255 ? a + b : 255); }

/* Takes x for the value everything is asked of. */
static bool settle(sets *w, uint32_t x) {
    if (w->x == x) return true;
    if (w->x != G_NONE || w->seen[x] == w->walk || (w->top = top_of(w->m, x)) == 0) return false;
    w->x = x;
    return true;
}

static bool compared(sets *w, const g_nodeinfo *ni, info *out) {
    const g_mod *m = w->m;
    const uint32_t a = g_mod_arg(m, ni, 0);
    const info *k = &w->of[g_mod_arg(m, ni, 1)], *v = &w->of[a];
    const g_icmp p = (g_icmp)ni->sub;
    if (k->is != IS_NUMBER) return false;
    if (v->is == IS_BIT) { /* a question about an answer: of 0 and 1, which does it hold of? */
        set yes, h0 = {0}, none;
        const uint64_t top = top_of(m, a);
        if (!settle(w, v->x) || !holding(p, k->k, top, &yes)) return false;
        const bool one = both(&yes, &(set){1, {1}, {1}}, &h0) && h0.n, zero = both(&yes, &(set){1, {0}, {0}}, &none) && none.n;
        *out = (info){.is = IS_BIT, .asked = v->asked, .x = w->x};
        if (one && zero) out->s = (set){1, {0}, {w->top}};
        else if (one) out->s = v->s;
        else if (zero) return others(&v->s, w->top, &out->s);
        return true;
    }
    if (v->is != IS_NOT || !settle(w, a)) return false;
    *out = (info){.is = IS_BIT, .asked = 1, .x = a};
    return holding(p, k->k, w->top, &out->s);
}

/* What the operation of node n gives, of the values known. */
static bool made(sets *w, uint32_t n, info *out) {
    const g_mod *m = w->m;
    const g_nodeinfo *ni = node(m, n);
    *out = (info){0};
    if (ni->nres != 1) return false;
    switch ((g_op)ni->op) {
    case G_CONST:
        if (top_of(m, ni->res) == 0) return false;
        *out = (info){.is = IS_NUMBER, .k = g_mod_const(m, ni->aux)->lo & top_of(m, ni->res)};
        return true;
    case G_ICMP: return compared(w, ni, out);
    case G_ZEXT: case G_TRUNC: {
        const info *v = &w->of[g_mod_arg(m, ni, 0)];
        if (v->is != IS_BIT || top_of(m, ni->res) == 0) return false;
        *out = *v;
        return true;
    }
    case G_AND: case G_OR: {
        const info *a = &w->of[g_mod_arg(m, ni, 0)], *b = &w->of[g_mod_arg(m, ni, 1)];
        set s, t;
        if (a->is != IS_BIT || b->is != IS_BIT || !settle(w, a->x) || !settle(w, b->x)) return false;
        if (!as_set(w, a, &s) || !as_set(w, b, &t)) return false;
        *out = (info){.is = IS_BIT, .asked = more(a->asked, b->asked), .x = w->x};
        return ni->op == G_AND ? both(&s, &t, &out->s) : either(&s, &t, w->top, &out->s);
    }
    default: return false;
    }
}

/* Gives the values of node n, an exit, to the results of the region it leaves, for the x in at. */
static bool give(sets *w, const g_nodeinfo *ni, frame *f, const set *at) {
    if (at->n == 0) return true;
    if (ni->nargs != f->nres) return false;
    for (uint32_t k = 0; k < ni->nargs; k++) {
        const uint32_t v = g_mod_arg(w->m, ni, k);
        const info *i = &w->of[v];
        info *r = &w->of[f->res + k];
        if (g_mod_val(w->m, (g_val){v})->ty == G_TY_ST) {
            /* a state is used once: only one made in here has another name */
            const uint32_t st = i->is == IS_STATE && w->seen[v] == w->walk ? i->x : v;
            if (r->is == IS_STATE && r->x != st) return false;
            *r = (info){.is = IS_STATE, .x = st};
            continue;
        }
        set s, here;
        if (i->is == IS_BIT && !settle(w, i->x)) return false; /* an answer about another value */
        if (!as_set(w, i, &s) || !both(&s, at, &here) || !either(&r->s, &here, w->top, &r->s)) return false;
        r->asked = more(r->asked, i->asked);
    }
    return either(&f->at, at, w->top, &f->at);
}

static bool region(sets *w, uint32_t rg, set at, uint32_t depth, uint32_t *asked);

/* Walks the block or the if n, which the x in *at come to; then *at are those that go on behind it. */
static bool through(sets *w, uint32_t n, set *at, uint32_t depth, uint32_t *asked) {
    const g_mod *m = w->m;
    const g_nodeinfo *ni = node(m, n);
    if (depth == NEST) return false;
    set way[2] = {*at, *at};
    if (ni->op == G_IF) {
        const info *c = &w->of[g_mod_arg(m, ni, 0)];
        set s, no;
        if (c->is == IS_BIT && !settle(w, c->x)) return false;
        if (c->is != IS_BIT || !as_set(w, c, &s) || !others(&s, w->top, &no) || !both(at, &s, &way[0]) || !both(at, &no, &way[1]))
            return false;
        *asked += c->asked;
    } else if (ni->op != G_BLOCK) {
        return false;
    }
    frame *f = &w->up[depth];
    *f = (frame){.res = ni->res, .nres = ni->nres};
    for (uint32_t k = 0; k < ni->nres; k++) {
        w->of[ni->res + k] = (info){.is = IS_BIT};
        w->seen[ni->res + k] = w->walk;
    }
    for (uint32_t k = 0; k < ni->nsub; k++)
        if (!region(w, ni->sub_rgn + k, way[k], depth + 1, asked)) return false;
    for (uint32_t k = 0; k < ni->nres; k++) w->of[ni->res + k].x = w->of[ni->res + k].is == IS_BIT ? w->x : w->of[ni->res + k].x;
    *at = f->at;
    return true;
}

static bool region(sets *w, uint32_t rg, set at, uint32_t depth, uint32_t *asked) {
    const g_mod *m = w->m;
    for (uint32_t n = g_mod_rgn(m, (g_region){rg})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (w->left-- == 0) return false;
        if (g_op_is_said((g_op)ni->op)) continue;
        if (ni->op == G_EXIT) return ni->aux < depth && give(w, ni, &w->up[depth - 1 - ni->aux], &at);
        if (ni->nsub) {
            if (!through(w, n, &at, depth, asked)) return false;
            continue;
        }
        info i;
        if (!made(w, n, &i)) return false;
        w->of[ni->res] = i;
        w->seen[ni->res] = w->walk;
    }
    return false;
}

/* ---- the question ------------------------------------------------------------------------- */

static bool in_run(const set *s, bool turned, question *q) {
    if (s->n != 1) return false;
    *q = (question){.run = true, .turned = turned, .lo = s->lo[0], .hi = s->hi[0]};
    return true;
}

static bool in_table(const set *s, bool turned, question *q) {
    if (s->n == 0) return false;
    uint64_t lo = s->lo[0], hi = s->hi[s->n - 1];
    if (hi < 64) lo = 0;
    if (hi - lo > 63) return false;
    *q = (question){.turned = turned, .lo = lo, .hi = hi};
    for (uint32_t k = 0; k < s->n; k++)
        for (uint64_t v = s->lo[k] - lo; v <= s->hi[k] - lo; v++) q->bits |= 1ull << v;
    return true;
}

/* The cheapest question for what i knows, when it asks less than was asked. */
static bool ask_less(const sets *w, const info *i, question *q) {
    set no;
    if (i->is != IS_BIT || i->asked < 2 || i->s.n == 0 || !others(&i->s, w->top, &no) || no.n == 0) return false;
    if (in_run(&i->s, false, q) || in_run(&no, true, q)) return true;
    return i->asked > 2 && (in_table(&i->s, false, q) || in_table(&no, true, q));
}

static g_err two(g_b *b, g_op op, g_val x, uint64_t k, g_ty ty, g_val *out) {
    g_val a[2] = {x};
    g_err e = g_b_iconst(b, ty, k, 0, &a[1]);
    return e == G_OK ? g_b_pure(b, op, a, 2, out) : e;
}

/* Writes q of x, of type t, as a number of type want. */
static g_err put(g_b *b, const g_mod *dst, const question *q, g_val x, g_ty t, uint64_t top, g_ty want, g_val *out) {
    g_val k, c;
    g_err e = G_OK;
    if (q->run && q->lo == q->hi) {
        if ((e = g_b_iconst(b, t, q->lo, 0, &k)) != G_OK || (e = g_b_icmp(b, q->turned ? G_ICMP_NE : G_ICMP_EQ, x, k, &c)) != G_OK) return e;
        if (want == G_TY_I1) *out = c;
        return want == G_TY_I1 ? G_OK : g_b_conv(b, G_ZEXT, c, want, out);
    }
    const bool from = q->run && q->lo && q->hi == top;
    if (q->lo && !from && (e = two(b, G_SUB, x, q->lo, t, &x)) != G_OK) return e;
    if ((e = g_b_iconst(b, t, from ? q->lo : q->hi - q->lo, 0, &k)) != G_OK) return e;
    const bool turned = q->run && q->turned;
    if ((e = g_b_icmp(b, from ? turned ? G_ICMP_ULT : G_ICMP_UGE : turned ? G_ICMP_UGT : G_ICMP_ULE, x, k, &c)) != G_OK) return e;
    if (q->run) {
        if (want == G_TY_I1) *out = c;
        return want == G_TY_I1 ? G_OK : g_b_conv(b, G_ZEXT, c, want, out);
    }
    g_node n;
    g_region arm[2];
    if ((e = g_b_if(b, c, &want, 1, &n, &arm[0], &arm[1])) != G_OK) return e;
    g_b in = *b;
    g_val v, a[2];
    g_b_at(&in, arm[0]);
    if (g_ty_bits(t, dst->ptr_bits) < 64 && (e = g_b_conv(&in, G_ZEXT, x, G_TY_I64, &x)) != G_OK) return e;
    const uint64_t ones = q->hi - q->lo == 63 ? ~0ull : (1ull << (q->hi - q->lo + 1)) - 1;
    if ((e = g_b_iconst(&in, G_TY_I64, q->turned ? ~q->bits & ones : q->bits, 0, &a[0])) != G_OK) return e;
    a[1] = x;
    if ((e = g_b_pure(&in, G_SHR_U, a, 2, &v)) != G_OK || (e = two(&in, G_AND, v, 1, G_TY_I64, &v)) != G_OK) return e;
    if (want != G_TY_I64 && (e = g_b_conv(&in, G_TRUNC, v, want, &v)) != G_OK) return e;
    if ((e = g_b_exit(&in, 0, &v, 1)) != G_OK) return e;
    g_b_at(&in, arm[1]);
    if ((e = g_b_iconst(&in, want, q->turned, 0, &v)) != G_OK || (e = g_b_exit(&in, 0, &v, 1)) != G_OK) return e;
    *out = g_node_result(dst, n, 0);
    return G_OK;
}

/* ---- the pass ----------------------------------------------------------------------------- */

/* Whether node n, a block or an if, does nothing: whatever way is taken through it ends at its end, with
 * the state it was given and no other result. Then of[its state] is known. */
static bool idle(sets *w, uint32_t n, uint32_t depth) {
    const g_mod *m = w->m;
    const g_nodeinfo *ni = node(m, n);
    if ((ni->op != G_BLOCK && ni->op != G_IF) || ni->nres > 1 || depth == NEST) return false;
    if (ni->nres && g_mod_val(m, (g_val){ni->res})->ty != G_TY_ST) return false;
    w->up[depth] = (frame){.res = ni->res, .nres = ni->nres};
    if (ni->nres) w->of[ni->res] = (info){0}, w->seen[ni->res] = w->walk;
    for (uint32_t k = 0; k < ni->nsub; k++)
        for (uint32_t c = g_mod_rgn(m, (g_region){ni->sub_rgn + k})->first; c != G_NONE; c = node(m, c)->next) {
            const g_nodeinfo *ci = node(m, c);
            if (w->left-- == 0) return false;
            if (ci->op == G_EXIT) {
                if (ci->aux > depth) return false;
                const frame *f = &w->up[depth - ci->aux];
                if (f->nres == 0) continue;
                const uint32_t v = g_mod_arg(m, ci, 0);
                const bool in = w->seen[v] == w->walk;
                if (in && w->of[v].is != IS_STATE) return false; /* no way comes here */
                const uint32_t st = in ? w->of[v].x : v;
                info *r = &w->of[f->res];
                if (r->is == IS_STATE && r->x != st) return false;
                *r = (info){.is = IS_STATE, .x = st};
            } else if (ci->nsub ? !idle(w, c, depth + 1) : !g_op_is_said((g_op)ci->op) && !(g_op_flags((g_op)ci->op) & G_OPF_PURE)) {
                return false;
            }
        }
    return true;
}

/* The value the first comparison under node n is about, G_NONE without one. */
static uint32_t subject(const sets *w, uint32_t n, uint32_t depth) {
    const g_mod *m = w->m;
    const g_nodeinfo *ni = node(m, n);
    if (ni->op == G_ICMP || ni->op == G_IF) {
        const uint32_t v = g_mod_arg(m, ni, 0);
        if (w->of[v].is == IS_BIT) return w->of[v].x;
        if (ni->op == G_ICMP) return v;
    }
    for (uint32_t k = 0; k < ni->nsub && depth < NEST; k++)
        for (uint32_t c = g_mod_rgn(m, (g_region){ni->sub_rgn + k})->first; c != G_NONE; c = node(m, c)->next) {
            const uint32_t v = subject(w, c, depth + 1);
            if (v != G_NONE) return v;
        }
    return G_NONE;
}

/* Looks at node n by itself: what its results are is known then. Whether it is a question to be asked for
 * less, then *out. */
static bool look(sets *w, uint32_t n, instead *out) {
    const g_nodeinfo *ni = node(w->m, n);
    uint32_t asked = 0, bits = 0;
    w->walk++;
    w->left = LONG;
    w->x = G_NONE;
    *out = (instead){.st = G_NONE};
    if (ni->nsub == 0) {
        info i;
        if (!made(w, n, &i)) return false;
        w->of[ni->res] = i;
        out->x = w->x;
        return (ni->op == G_AND || ni->op == G_OR) && ask_less(w, &i, &out->q);
    }
    if (idle(w, n, 0) && (ni->nres == 0 || w->of[ni->res].is == IS_STATE)) {
        *out = (instead){.which = G_NONE, .st = ni->nres ? w->of[ni->res].x : G_NONE};
        return true;
    }
    if ((ni->op != G_BLOCK && ni->op != G_IF) || ni->nres == 0) return false;
    w->walk++;
    w->left = LONG;
    const uint32_t x = subject(w, n, 0);
    if (x == G_NONE || !settle(w, x)) goto no;
    set at = {1, {0}, {w->top}};
    if (!through(w, n, &at, 0, &asked)) goto no;
    out->x = x;
    for (uint32_t k = 0; k < ni->nres; k++) {
        info *r = &w->of[ni->res + k];
        if (r->is == IS_STATE) {
            out->st = r->x;
            continue;
        }
        r->asked = more(r->asked, asked);
        out->which = k;
        if (bits++) goto no;
    }
    return bits && ask_less(w, &w->of[ni->res + out->which], &out->q);
no:
    for (uint32_t k = 0; k < ni->nres; k++) w->of[ni->res + k] = (info){0};
    return false;
}

static g_err mark(sets *w, g_arena *a, uint32_t rg) {
    g_err e = G_OK;
    for (uint32_t n = g_mod_rgn(w->m, (g_region){rg})->first; n != G_NONE && e == G_OK; n = node(w->m, n)->next) {
        const g_nodeinfo *ni = node(w->m, n);
        instead i;
        if (look(w, n, &i)) {
            e = g_vec_push(&w->all, a, &i, &w->fold[n]);
            continue;
        }
        for (uint32_t k = 0; k < ni->nsub && e == G_OK; k++) e = mark(w, a, ni->sub_rgn + k);
    }
    return e;
}

static g_err sets_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    sets *w = vctx;
    if (w->fold[n] == G_NONE) return G_OK;
    const g_nodeinfo *ni = node(src, n);
    const instead *i = g_vec_at(&w->all, w->fold[n]);
    for (uint32_t k = 0; k < ni->nres; k++)
        if (k != i->which) vmap[ni->res + k] = vmap[i->st];
    *handled = true;
    if (i->which == G_NONE) return G_OK;
    return put(b, dst, &i->q, vmap[i->x], (g_ty)g_mod_val(src, (g_val){i->x})->ty, top_of(src, i->x),
               (g_ty)g_mod_val(src, (g_val){ni->res + i->which})->ty, &vmap[ni->res + i->which]);
}

g_err g_pass_sets(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    sets w = {.m = m};
    g_vec_init(&w.all, sizeof(instead), alignof(instead));
    void *p;
    const size_t nv = (size_t)m->vals.len + 1, nn = (size_t)m->nodes.len + 1;
    g_err e = g_arena_alloc(&a, nv * sizeof *w.of, alignof(info), &p);
    if (e != G_OK) goto out;
    memset(w.of = p, 0, nv * sizeof *w.of);
    if ((e = g_arena_alloc(&a, nv * sizeof *w.seen, alignof(uint32_t), &p)) != G_OK) goto out;
    memset(w.seen = p, 0, nv * sizeof *w.seen);
    if ((e = g_arena_alloc(&a, nn * sizeof *w.fold, alignof(uint32_t), &p)) != G_OK) goto out;
    memset(w.fold = p, 0xff, nn * sizeof *w.fold);
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = mark(&w, &a, g_mod_sym(m, (g_sym){s})->body);
    if (e != G_OK || w.all.len == 0) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, sets_cb, &w);
    if (e != G_OK) {
        g_mod_free(&dst);
        goto out;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
out:
    g_arena_free(&a);
    return e;
}
