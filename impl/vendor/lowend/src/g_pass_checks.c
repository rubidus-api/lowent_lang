/* g_pass_checks.c - leaves out runtime checks that cannot fire (see g_pass.h).
 *
 * A `trapif` goes away only on evidence, and every one that does is recorded in the module
 * (g_mod_drop) with that evidence; `lowend --drops FILE` writes the records and
 * tests/gir_tv.py counts them against the checks that are gone.
 *
 * The evidence is a condition known to be 0 at the check:
 *   - the condition is the constant 0;
 *   - every way to the check passes another `trapif` of the same condition: had it been 1, that
 *     one would have trapped. Its code does not matter, the later one can never fire;
 *   - every way to the check leaves an `if` on that condition by its else arm: the check lies in
 *     that arm, or after an `if` whose then arm never comes back.
 *   - the front end has stated (`fact`), on every way there, bounds of the condition or of what
 *     it compares under which it is 0; the record names the proofs.
 *
 * "Every way passes" is read off the regions: a node is passed by whatever follows it in its
 * region and by all that nests in there. What is learned inside a region is forgotten at its end,
 * for an exit may have left the region before it was learned. A value never changes, so what is
 * known of one defined outside a loop holds in every round.
 */
#include "g_pass.h"

#include <string.h>

/* The values from lo up to hi, past the largest back to 0; cert G_NONE for a constant. */
typedef struct {
    uint64_t lo, hi;
    uint32_t cert;
} range;

typedef struct {
    range r;
    uint32_t val, next; /* about val; the one before it about val */
} fact_seen;

typedef struct {
    const g_mod *m;
    g_mod *dst;
    g_arena a;
    uint32_t sym;
    uint32_t *known; /* by value: the node that showed it to be 0, G_NONE when nothing has */
    uint32_t *head;  /* by value: the last fact passed about it, in `facts` */
    g_vec facts;     /* fact_seen, a stack */
    g_vec undo;      /* uint32_t values, in the order they became known */
    bool *drop;      /* by node */
    bool any;
} ck;

static g_err learn(ck *x, uint32_t v, uint32_t node) {
    if (x->known[v] != G_NONE) return G_OK;
    x->known[v] = node;
    return g_vec_push(&x->undo, &x->a, &v, nullptr);
}

static void forget_to(ck *x, uint32_t n) {
    while (x->undo.len > n) x->known[*(uint32_t *)g_vec_at(&x->undo, --x->undo.len)] = G_NONE;
}

/* Whether control can come out of the end of the region node holding rg, `depth` nodes up from rg's own. */
static bool comes_back(const g_mod *m, uint32_t rg, uint32_t depth) {
    for (uint32_t n = g_mod_rgn(m, (g_region){rg})->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if (ni->op == G_EXIT && ni->aux == depth) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (comes_back(m, ni->sub_rgn + k, depth + 1)) return true;
    }
    return false;
}

static const g_const *const_of(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT || g_mod_node(m, (g_node){vi->at})->op != G_CONST) return nullptr;
    return g_mod_const(m, g_mod_node(m, (g_node){vi->at})->aux);
}

static bool const_zero(const g_mod *m, uint32_t v) {
    const g_const *c = const_of(m, v);
    return c != nullptr && c->lo == 0 && c->hi == 0;
}

/* Whether `a pred b` is false for every a in p and b in q, numbers of w bits. */
static bool never(g_icmp pred, unsigned w, range p, range q) {
    uint64_t all = w < 64 ? (UINT64_C(1) << w) - 1 : ~UINT64_C(0);
    uint64_t pn = (p.hi - p.lo) & all, qn = (q.hi - q.lo) & all; /* how many steps up from lo */
    if (pred == G_ICMP_EQ) return ((q.lo - p.lo) & all) > pn && ((p.lo - q.lo) & all) > qn; /* apart */
    if (pred == G_ICMP_NE) return pn == 0 && qn == 0 && p.lo == q.lo;
    bool sign = pred == G_ICMP_SLT || pred == G_ICMP_SLE || pred == G_ICMP_SGT || pred == G_ICMP_SGE;
    uint64_t turn = sign ? UINT64_C(1) << (w - 1) : 0; /* half a turn makes signed order unsigned */
    p.lo ^= turn, p.hi ^= turn, q.lo ^= turn, q.hi ^= turn;
    if (p.lo > p.hi) p.lo = 0, p.hi = all; /* past the end: the smallest and the largest are both in it */
    if (q.lo > q.hi) q.lo = 0, q.hi = all;
    switch (pred) {
    case G_ICMP_ULT: case G_ICMP_SLT: return p.lo >= q.hi;
    case G_ICMP_ULE: case G_ICMP_SLE: return p.lo > q.hi;
    case G_ICMP_UGT: case G_ICMP_SGT: return p.hi <= q.lo;
    case G_ICMP_UGE: case G_ICMP_SGE: return p.hi < q.lo;
    default: return false;
    }
}

/* The k-th thing known of v: its value when it is a constant, else the facts passed, last first. */
static bool range_of(const ck *x, uint32_t v, uint32_t k, range *out) {
    const g_const *c = const_of(x->m, v);
    if (c != nullptr) {
        *out = (range){c->lo, c->lo, G_NONE};
        return k == 0;
    }
    uint32_t f = x->head[v];
    for (; f != G_NONE && k > 0; k--) f = ((const fact_seen *)g_vec_at(&x->facts, f))->next;
    if (f == G_NONE) return false;
    *out = ((const fact_seen *)g_vec_at(&x->facts, f))->r;
    return true;
}

/* Whether the facts passed make c 0; the proofs used go to d. */
static bool false_by_facts(const ck *x, uint32_t c, g_dropinfo *d) {
    enum { LAST = 8 }; /* facts looked at for one value */
    range p, q;
    for (uint32_t i = 0; i < LAST && range_of(x, c, i, &p); i++)
        if (p.lo == 0 && p.hi == 0) {
            d->cert[d->ncerts++] = p.cert;
            return true;
        }
    const g_valinfo *vi = g_mod_val(x->m, (g_val){c});
    if (vi->def != G_VD_RESULT) return false;
    const g_nodeinfo *ni = g_mod_node(x->m, (g_node){vi->at});
    if (ni->op != G_ICMP) return false;
    uint32_t a = g_mod_arg(x->m, ni, 0), b = g_mod_arg(x->m, ni, 1);
    g_ty t = (g_ty)g_mod_val(x->m, (g_val){a})->ty;
    if (!g_ty_is_int(t) || g_ty_bits(t, x->m->ptr_bits) > 64) return false;
    for (uint32_t i = 0; i < LAST && range_of(x, a, i, &p); i++)
        for (uint32_t j = 0; j < LAST && range_of(x, b, j, &q); j++)
            if (never((g_icmp)ni->sub, g_ty_bits(t, x->m->ptr_bits), p, q)) {
                if (p.cert != G_NONE) d->cert[d->ncerts++] = p.cert;
                if (q.cert != G_NONE) d->cert[d->ncerts++] = q.cert;
                return true;
            }
    return false;
}

static g_err record(ck *x, uint32_t n, g_dropwhy why, uint32_t by, g_dropinfo d) {
    const g_nodeinfo *ni = g_mod_node(x->m, (g_node){n});
    x->drop[n] = x->any = true;
    d.sym = x->sym, d.trap = ni->aux, d.loc = ni->loc, d.why = (uint8_t)why;
    d.by_loc = by == G_NONE ? G_NONE : g_mod_node(x->m, (g_node){by})->loc;
    return g_mod_drop(x->dst, &d);
}

static g_err learn_fact(ck *x, const g_nodeinfo *ni) {
    const g_factinfo *f = g_vec_at(&x->m->facts, ni->aux);
    uint32_t v = g_mod_arg(x->m, ni, 0), at;
    fact_seen s = {{f->lo, f->hi, f->cert}, v, x->head[v]};
    g_err e = g_vec_push(&x->facts, &x->a, &s, &at);
    if (e == G_OK) x->head[v] = at;
    return e;
}

static void forget_facts(ck *x, uint32_t n) {
    while (x->facts.len > n) {
        const fact_seen *s = g_vec_at(&x->facts, --x->facts.len);
        x->head[s->val] = s->next;
    }
}

static g_err walk(ck *x, uint32_t rg) {
    uint32_t floor = x->undo.len, facts = x->facts.len;
    g_err e = G_OK;
    for (uint32_t n = g_mod_rgn(x->m, (g_region){rg})->first; n != G_NONE && e == G_OK;
         n = g_mod_node(x->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->m, (g_node){n});
        if (ni->op == G_TRAPIF) {
            uint32_t c = g_mod_arg(x->m, ni, 0), by = x->known[c];
            g_dropinfo d = {0};
            if (const_zero(x->m, c)) e = record(x, n, G_DROP_CONST, G_NONE, d);
            else if (by != G_NONE)
                e = record(x, n, g_mod_node(x->m, (g_node){by})->op == G_IF ? G_DROP_ELSE : G_DROP_PASSED, by, d);
            else if (false_by_facts(x, c, &d)) e = record(x, n, G_DROP_FACT, G_NONE, d);
            else e = learn(x, c, n);
        } else if (ni->op == G_FACT) {
            e = learn_fact(x, ni);
        } else if (ni->op == G_IF) {
            uint32_t c = g_mod_arg(x->m, ni, 0), top = x->undo.len;
            if ((e = walk(x, ni->sub_rgn)) != G_OK || (e = learn(x, c, n)) != G_OK) return e;
            e = walk(x, ni->sub_rgn + 1);
            if (comes_back(x->m, ni->sub_rgn, 0)) forget_to(x, top);
        } else {
            for (uint32_t k = 0; k < ni->nsub && e == G_OK; k++) e = walk(x, ni->sub_rgn + k);
        }
    }
    forget_to(x, floor);
    forget_facts(x, facts);
    return e;
}

static g_err drop_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)dst;
    (void)b;
    const ck *x = ctx;
    if (!x->drop[n]) return G_OK;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    vmap[ni->res] = vmap[g_mod_arg(src, ni, 1)]; /* the state goes straight through */
    *handled = true;
    return G_OK;
}

static g_err checks_func(const g_mod *m, g_mod *dst, uint32_t sym, bool *hit) {
    ck x = {.m = m, .dst = dst, .sym = sym};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.undo, sizeof(uint32_t), alignof(uint32_t));
    g_vec_init(&x.facts, sizeof(fact_seen), alignof(fact_seen));
    size_t nv = (size_t)m->vals.len + 1, nn = (size_t)m->nodes.len + 1;
    void *p1, *p2, *p3;
    g_err e = g_arena_alloc(&x.a, nv * sizeof(uint32_t), alignof(uint32_t), &p1);
    if (e == G_OK) e = g_arena_alloc(&x.a, nn * sizeof(bool), alignof(bool), &p2);
    if (e == G_OK) e = g_arena_alloc(&x.a, nv * sizeof(uint32_t), alignof(uint32_t), &p3);
    if (e == G_OK) {
        x.known = p1;
        x.head = p3;
        memset(x.head, 0xff, nv * sizeof(uint32_t));
        x.drop = p2;
        memset(x.known, 0xff, nv * sizeof(uint32_t));
        memset(x.drop, 0, nn * sizeof(bool));
        e = walk(&x, g_mod_sym(m, (g_sym){sym})->body);
        if (e == G_OK) e = g_pass_rewrite_func(m, dst, sym, x.any ? drop_cb : nullptr, &x);
        *hit |= x.any;
    }
    g_arena_free(&x.a);
    return e;
}

/* ---- facts: once every pass has had its use of them, they only keep values alive ---------- */

static g_err fact_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)ctx, (void)dst, (void)b, (void)vmap;
    *handled = g_mod_node(src, (g_node){n})->op == G_FACT;
    return G_OK;
}

static g_err facts_func(const g_mod *m, g_mod *dst, uint32_t sym, bool *hit) {
    *hit = true;
    return g_pass_rewrite_func(m, dst, sym, fact_cb, nullptr);
}

static g_err each_func(g_mod *m, bool *changed, g_err (*f)(const g_mod *, g_mod *, uint32_t, bool *)) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    bool any = false;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = f(m, &dst, s, &any);
    if (e == G_OK && any) return g_pass_commit_if_changed(m, &dst, changed);
    g_mod_free(&dst);
    return e;
}

g_err g_pass_checks(g_mod *m, bool *changed) { return each_func(m, changed, checks_func); }

g_err g_pass_facts(g_mod *m, bool *changed) {
    if (m && changed && m->facts.len == 0) {
        *changed = false;
        return G_OK;
    }
    g_err e = each_func(m, changed, facts_func);
    if (e == G_OK) m->facts.len = 0; /* no node names one now */
    return e;
}
