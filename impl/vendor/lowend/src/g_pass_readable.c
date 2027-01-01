/* g_pass_readable.c - which bytes may be read at a place, by the `readable` statements before it.
 *
 * A statement holds from where it stands, in what comes after it in its region and the regions inside, until a call
 * that may reach C: only C can take the memory away. What may reach C is found for the whole module first. After a
 * node with regions a statement from before it still holds if no way that comes out of there has made such a call; in
 * a loop, if none of its rounds does. That a place lies in what is stated is asked of g_pass_order.
 */
#include "g_pass.h"

#include <string.h>

enum { SAID = 64, DEPTH = 8 };

typedef struct { uint32_t p, n; } said;

struct g_reads {
    const g_mod *m;
    g_arena a;
    bool *reaches;      /* by symbol: a call of it may reach C */
    const bool *asked;  /* by node */
    uint64_t *live;     /* by node asked: bit k for saids + k of its function */
    uint32_t *from;     /* by node asked: the first of the saids of its function */
    g_vec saids;
    uint32_t base;
    bool any;           /* a node of the function at hand has one that holds */
    g_err err;
    g_reads_visit visit;
    void *ctx;
    g_orders *o;        /* while visiting */
    uint32_t at;
};

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static uint32_t first_of(const g_mod *m, uint32_t rg) { return g_mod_rgn(m, (g_region){rg})->first; }

/* ---- what may reach C ---------------------------------------------------------------------- */

static bool calls_c(const g_reads *x, const g_nodeinfo *ni) {
    if (ni->op == G_CALLI || ni->op == G_NEWCTX || ni->op == G_SWAPCTX) return true; /* others run meanwhile */
    return (ni->op == G_CALL || ni->op == G_TAILCALL) && x->reaches[ni->aux];
}

static bool has_c(const g_reads *x, uint32_t rg) {
    for (uint32_t n = first_of(x->m, rg); n != G_NONE; n = node(x->m, n)->next) {
        const g_nodeinfo *ni = node(x->m, n);
        if (calls_c(x, ni)) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (has_c(x, ni->sub_rgn + k)) return true;
    }
    return false;
}

/* Whether some way through region rg goes on in the function, `depth` regions inside the one asked about. */
static bool goes_on(const g_mod *m, uint32_t rg, uint32_t depth) {
    for (uint32_t n = first_of(m, rg); n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if ((ni->op == G_EXIT && ni->aux >= depth) || (ni->op == G_NEXT && depth == 0)) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (goes_on(m, ni->sub_rgn + k, depth + 1)) return true;
    }
    return false;
}

static g_err find_c(g_reads *x) {
    void *p;
    const g_err e = g_arena_alloc(&x->a, x->m->syms.len + 1, 1, &p);
    if (e != G_OK) return e;
    x->reaches = p;
    for (uint32_t s = 0; s < x->m->syms.len; s++) x->reaches[s] = g_mod_sym(x->m, (g_sym){s})->kind == G_SK_EXTERN;
    for (bool more = true; more;) {
        more = false;
        for (uint32_t s = 0; s < x->m->syms.len; s++) {
            const g_syminfo *f = g_mod_sym(x->m, (g_sym){s});
            if (f->kind == G_SK_FUNC && !x->reaches[s] && has_c(x, f->body)) more = x->reaches[s] = true;
        }
    }
    return G_OK;
}

/* ---- places -------------------------------------------------------------------------------- */

static const g_nodeinfo *made_by(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    return vi->def == G_VD_RESULT ? node(m, vi->at) : nullptr;
}

static bool number(const g_mod *m, uint32_t v, uint64_t *k) {
    const g_nodeinfo *ni = made_by(m, v);
    if (!ni || ni->op != G_CONST || !g_ty_is_int((g_ty)ni->ty) || g_ty_bits((g_ty)ni->ty, m->ptr_bits) > 64) return false;
    *k = g_mod_const(m, ni->aux)->lo;
    return true;
}

g_place g_place_of(const g_mod *m, uint32_t v) {
    g_place p = {v, G_NONE, 0};
    for (unsigned d = 0; d < DEPTH; d++) {
        const g_nodeinfo *ni = made_by(m, p.base);
        uint64_t k;
        if (!ni || ni->op != G_PTRADD) return p;
        const uint32_t by = g_mod_arg(m, ni, 1);
        const g_nodeinfo *sum = made_by(m, by);
        if (number(m, by, &k)) {
            p.at += k;
        } else if (p.by != G_NONE) {
            return p;
        } else if (sum && sum->op == G_ADD && number(m, g_mod_arg(m, sum, 1), &k)) {
            p.by = g_mod_arg(m, sum, 0);
            p.at += k;
        } else {
            p.by = by;
        }
        p.base = g_mod_arg(m, ni, 0);
    }
    return p;
}

/* ---- what holds where ---------------------------------------------------------------------- */

static void scan(g_reads *x, uint32_t rg, uint64_t live) {
    const g_mod *m = x->m;
    for (uint32_t n = first_of(m, rg); n != G_NONE && x->err == G_OK; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (x->asked[n]) x->live[n] = live, x->from[n] = x->base, x->any |= live != 0;
        if (ni->op == G_READABLE) {
            const said one = {g_mod_arg(m, ni, 0), g_mod_arg(m, ni, 1)};
            const uint32_t many = x->saids.len - x->base;
            bool held = many == SAID;
            for (uint32_t k = 0; k < many && !held; k++) {
                const said *o = g_vec_at(&x->saids, x->base + k);
                held = live >> k & 1 && o->p == one.p && o->n == one.n;
            }
            if (!held) live |= UINT64_C(1) << many, x->err = g_vec_push(&x->saids, &x->a, &one, nullptr);
            continue;
        }
        uint64_t after = calls_c(x, ni) ? 0 : live;
        for (uint32_t k = 0; k < ni->nsub && after; k++)
            if (has_c(x, ni->sub_rgn + k) && goes_on(m, ni->sub_rgn + k, 0)) after = 0;
        for (uint32_t k = 0; k < ni->nsub; k++) scan(x, ni->sub_rgn + k, ni->op == G_LOOP ? after : live);
        live = after;
    }
}

static const said *holds(const g_reads *x, uint32_t k) {
    return x->live[x->at] >> k & 1 ? g_vec_at(&x->saids, x->from[x->at] + k) : nullptr;
}

bool g_reads_bytes(const g_reads *x, uint32_t p, uint32_t len) {
    const g_place at = g_place_of(x->m, p);
    const g_nodeinfo *sum = made_by(x->m, p);
    for (uint32_t k = 0; k < SAID; k++) {
        const said *s = holds(x, k);
        if (!s) continue;
        if (sum && sum->op == G_PTRADD && g_mod_arg(x->m, sum, 0) == s->p && g_orders_known(x->o, g_mod_arg(x->m, sum, 1), s->n, -(int64_t)len)) return true;
        const g_place q = g_place_of(x->m, s->p);
        if (at.base == q.base && at.by == q.by) {
            const uint64_t far = at.at - q.at; /* bytes past where s begins */
            if (far <= INT32_MAX && g_orders_least(x->o, s->n) >= far + len) return true;
        } else if (at.base == s->p && at.by != G_NONE && at.at <= INT32_MAX && g_orders_known(x->o, at.by, s->n, -(int64_t)(at.at + len))) {
            return true;
        }
    }
    return false;
}

bool g_reads_row(const g_reads *x, uint32_t p, uint64_t at, uint32_t n) {
    for (uint32_t k = 0; k < SAID && at <= INT32_MAX; k++) {
        const said *s = holds(x, k);
        if (s && s->p == p && ((s->n == n && at == 0) || g_orders_known(x->o, n, s->n, -(int64_t)at))) return true;
    }
    return false;
}

static void visit(void *ctx, g_orders *o, uint32_t n) {
    g_reads *x = ctx;
    if (!x->asked[n] || !x->live[n] || x->err != G_OK) return;
    x->o = o;
    x->at = n;
    x->err = x->visit(x->ctx, x, n);
}

bool g_reads_any(const g_mod *m) {
    for (uint32_t n = 0; n < m->nodes.len; n++)
        if (node(m, n)->op == G_READABLE) return m->ptr_bits == 64;
    return false;
}

g_err g_reads_tell(const g_mod *m, const bool *asked, g_reads_visit tell, void *ctx) {
    g_reads x = {.m = m, .asked = asked, .visit = tell, .ctx = ctx};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.saids, sizeof(said), alignof(said));
    void *live, *from, *which;
    g_err e = find_c(&x);
    if (e != G_OK || (e = g_arena_alloc(&x.a, ((size_t)m->nodes.len + 1) * sizeof(uint64_t), alignof(uint64_t), &live)) != G_OK ||
        (e = g_arena_alloc(&x.a, ((size_t)m->nodes.len + 1) * sizeof(uint32_t), alignof(uint32_t), &from)) != G_OK ||
        (e = g_arena_alloc(&x.a, (size_t)m->syms.len + 1, 1, &which)) != G_OK)
        goto out;
    x.live = live;
    x.from = from;
    bool some = false;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        x.base = x.saids.len;
        x.any = false;
        scan(&x, g_mod_sym(m, (g_sym){s})->body, 0);
        some |= ((bool *)which)[s] = x.any;
        e = x.err;
    }
    if (e == G_OK && some && (e = g_orders_tell(m, which, visit, &x)) == G_OK) e = x.err;
out:
    g_arena_free(&x.a);
    return e;
}
