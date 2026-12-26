/* g_pass_short.c - an if on what the if before it decided goes there at once.
 *
 * `a || b` reaches G-IR as a value and a question about it:
 *
 *     %v, $t = if %a { yield 1, $s } else { ..b..; yield %b, $u }
 *     %c = icmp.ne %v, 0
 *     %r = if %c { THEN } else { ELSE }
 *
 * The arm that yields a constant knows which way the second if goes. It becomes
 *
 *     %r = block {
 *       $t = block {
 *         if %a { exit 1, $s } else { yield }
 *         ..b..
 *         if (icmp.ne %b, 0) { exit 1, $u } else { yield }
 *         ELSE, its yields leaving both blocks
 *       }
 *       THEN, its yields leaving the outer block
 *     }
 *
 * and `a && b` alike, with THEN and ELSE changed over. Nothing is copied twice and nothing runs
 * that did not run before; the value itself is gone.
 *
 * It runs only when the passes before it have nothing left to do (`settled` in g_pass.h): they bring
 * the two ifs together, and what it finds then does not depend on their order.
 */
#include "g_pass.h"

#include <string.h>

typedef struct {
    const g_mod *src;
    g_mod *dst;
    g_arena a;
    g_val *vmap;      /* by value of src */
    uint32_t *uses;   /* by value of src */
    uint32_t to[G_MAX_DEPTH + 1]; /* by region depth in src: the depth in dst its yields leave from */
    bool hit;
} sh;

/* Two ifs that can be joined, both nodes of src. */
typedef struct {
    uint32_t first, second;
    uint32_t cond;      /* the icmp between them, G_NONE when second asks the value itself */
    uint32_t which;     /* which result of first is the value */
    unsigned arm;       /* the arm of first that yields a constant, */
    unsigned way;       /* and the arm of second it leads to; 0 then, 1 else */
} joint;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static uint32_t first_of(const g_mod *m, uint32_t rg) { return g_mod_rgn(m, (g_region){rg})->first; }

/* Whether a yield of the region that is depth regions up leaves from inside region rg. */
static bool leaves(const g_mod *m, uint32_t rg, uint32_t depth) {
    for (uint32_t n = first_of(m, rg); n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_EXIT && ni->aux == depth) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (leaves(m, ni->sub_rgn + k, depth + 1)) return true;
    }
    return false;
}

/* The yield an arm ends in, when no other leaves it for the if's results; else null. */
static const g_nodeinfo *only_yield(const g_mod *m, uint32_t rg) {
    const g_nodeinfo *last = node(m, g_mod_rgn(m, (g_region){rg})->last);
    if (last->op != G_EXIT || last->aux != 0) return nullptr;
    for (uint32_t n = first_of(m, rg); n != G_NONE; n = node(m, n)->next)
        for (uint32_t k = 0; k < node(m, n)->nsub; k++)
            if (leaves(m, node(m, n)->sub_rgn + k, 1)) return nullptr;
    return last;
}

/* Uses of the values [lo, lo + n) inside node at, and the depth of the regions under it. */
static uint32_t uses_in(const g_mod *m, uint32_t at, uint32_t lo, uint32_t n, uint32_t *depth) {
    const g_nodeinfo *ni = node(m, at);
    uint32_t r = 0, deepest = 0;
    for (uint32_t k = 0; k < ni->nargs; k++) r += g_mod_arg(m, ni, k) - lo < n;
    for (uint32_t k = 0; k < ni->nsub; k++)
        for (uint32_t c = first_of(m, ni->sub_rgn + k); c != G_NONE; c = node(m, c)->next) {
            uint32_t d = 0;
            r += uses_in(m, c, lo, n, &d);
            if (d + 1 > deepest) deepest = d + 1;
        }
    *depth = deepest;
    return r;
}

static const g_const *const_of(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    const g_nodeinfo *d = vi->def == G_VD_RESULT ? node(m, vi->at) : nullptr;
    return d && d->op == G_CONST && g_ty_is_int((g_ty)d->ty) ? g_mod_const(m, d->aux) : nullptr;
}

/* Whether x p y for constants of a type of the given bits, at most 64. */
static bool holds(unsigned p, uint64_t x, uint64_t y, unsigned bits) {
    uint64_t ones = bits < 64 ? (1ull << bits) - 1 : ~0ull, flip = p >= G_ICMP_SLT && p <= G_ICMP_SGE ? 1ull << (bits - 1) : 0;
    x = (x & ones) ^ flip; /* a signed order is the unsigned one with the sign bit turned */
    y = (y & ones) ^ flip;
    switch ((g_icmp)p) {
    case G_ICMP_EQ: return x == y;
    case G_ICMP_NE: return x != y;
    case G_ICMP_SLT:
    case G_ICMP_ULT: return x < y;
    case G_ICMP_SLE:
    case G_ICMP_ULE: return x <= y;
    case G_ICMP_SGT:
    case G_ICMP_UGT: return x > y;
    default: return x >= y;
    }
}

/* Whether node n, which stands between the two ifs, may stand before both: it computes a value from
 * others than the first one's and needs nothing that if established. */
static bool may_rise(const g_mod *m, const g_nodeinfo *ni, uint32_t lo, uint32_t n) {
    if (ni->nsub || ni->nres == 0 || (ni->flags & G_NF_NT)) return false;
    for (uint32_t k = 0; k < ni->nres; k++)
        if (g_mod_val(m, (g_val){ni->res + k})->ty == G_TY_ST) return false;
    for (uint32_t k = 0; k < ni->nargs; k++)
        if (g_mod_arg(m, ni, k) - lo < n || g_mod_val(m, (g_val){g_mod_arg(m, ni, k)})->ty == G_TY_ST) return false;
    return true;
}

/* Whether the if n, at depth in dst, and one after it can be joined. */
static bool find(const sh *x, uint32_t n, uint32_t depth, joint *j) {
    const g_mod *m = x->src;
    const g_nodeinfo *a = node(m, n);
    if (a->op != G_IF || a->nres == 0) return false;
    *j = (joint){.first = n, .cond = G_NONE};
    uint32_t v = G_NONE, asked = G_NONE;
    for (uint32_t s = a->next; s != G_NONE; s = node(m, s)->next) {
        const g_nodeinfo *b = node(m, s);
        if (b->op == G_IF) {
            v = g_mod_arg(m, b, 0);
            j->second = s;
            break;
        }
        if (b->op == G_ICMP && g_mod_arg(m, b, 0) - a->res < a->nres && const_of(m, g_mod_arg(m, b, 1)) && j->cond == G_NONE) {
            j->cond = s;
            asked = b->res;
        } else if (!may_rise(m, b, a->res, a->nres) || (asked != G_NONE && uses_in(m, s, asked, 1, &(uint32_t){0}))) {
            return false;
        }
    }
    if (v == G_NONE) return false;
    uint64_t k = 0;
    if (j->cond != G_NONE) {
        const g_nodeinfo *c = node(m, j->cond);
        if (v != asked || x->uses[asked] != 1) return false;
        v = g_mod_arg(m, c, 0);
        k = const_of(m, g_mod_arg(m, c, 1))->lo;
    }
    g_ty t = (g_ty)g_mod_val(m, (g_val){v})->ty;
    if (v - a->res >= a->nres || x->uses[v] != 1 || !g_ty_is_int(t) || t == G_TY_I128) return false;
    j->which = v - a->res;
    /* what the first if gives besides may be used in the second only: after it, neither way has it */
    uint32_t all = 0, d1, d2;
    for (uint32_t r = 0; r < a->nres; r++) all += x->uses[a->res + r];
    if (uses_in(m, j->second, a->res, a->nres, &d2) + (j->cond != G_NONE) != all) return false;
    (void)uses_in(m, n, a->res, a->nres, &d1);
    if (depth + 2 + (d1 > d2 ? d1 : d2) > G_MAX_DEPTH) return false;
    const g_nodeinfo *y[2] = {only_yield(m, a->sub_rgn), only_yield(m, a->sub_rgn + 1)};
    if (!y[0] || !y[1]) return false;
    for (j->arm = 0; j->arm < 2; j->arm++) {
        const g_const *c = const_of(m, g_mod_arg(m, y[j->arm], j->which));
        if (!c) continue;
        j->way = !(j->cond == G_NONE ? c->lo & 1 : holds(node(m, j->cond)->sub, c->lo, k, g_ty_bits(t, m->ptr_bits)));
        return true;
    }
    return false;
}

static g_err alloc(sh *x, size_t n, size_t size, void **p) { return g_arena_alloc(&x->a, (n + 1) * size, 8, p); }

static g_err copy_rgn(sh *x, uint32_t rg, g_b *b, uint32_t sdepth, uint32_t depth, uint32_t stop);

/* An if on c in dst whose arm `out` leaves the block around it with vals; the other goes on. */
static g_err leave_if(g_b *b, g_val c, unsigned out, const g_val *vals, uint32_t n) {
    g_node nd;
    g_region arm[2];
    g_err e = g_b_if(b, c, nullptr, 0, &nd, &arm[0], &arm[1]);
    g_b in = *b;
    for (unsigned k = 0; k < 2 && e == G_OK; k++) {
        g_b_at(&in, arm[k]);
        e = k == out ? g_b_exit(&in, 1, vals, n) : g_b_exit(&in, 0, nullptr, 0);
    }
    return e;
}

/* Writes the two ifs of j, whose region is sdepth deep in src and depth deep in dst, through b. */
static g_err join(sh *x, const joint *j, g_b *b, uint32_t sdepth, uint32_t depth) {
    const g_mod *m = x->src;
    const g_nodeinfo *a = node(m, j->first), *s = node(m, j->second);
    uint32_t known = a->sub_rgn + j->arm, open = a->sub_rgn + 1 - j->arm, n = 0;
    void *p;
    g_err e;
    for (uint32_t c = a->next; c != j->second; c = node(m, c)->next) { /* what stood between them */
        const g_nodeinfo *ni = node(m, c);
        g_val av[4], *args = av;
        g_ty rt[4];
        g_node out;
        if (c == j->cond) continue;
        if (ni->nargs > 4 || ni->nres > 4) return G_ERR_INVALID_ARG; /* no value operation has more */
        for (uint32_t k = 0; k < ni->nargs; k++) args[k] = x->vmap[g_mod_arg(m, ni, k)];
        for (uint32_t k = 0; k < ni->nres; k++) rt[k] = (g_ty)g_mod_val(m, (g_val){ni->res + k})->ty;
        uint32_t aux = ni->aux;
        if (ni->op == G_CONST) {
            g_const k = *g_mod_const(m, ni->aux);
            if ((e = g_vec_push(&x->dst->consts, &x->dst->arena, &k, &aux)) != G_OK) return e;
        }
        g_b_set_loc(b, ni->loc);
        if ((e = g_b_op(b, (g_op)ni->op, ni->sub, ni->flags, args, ni->nargs, rt, ni->nres, aux, &out)) != G_OK) return e;
        for (uint32_t k = 0; k < ni->nres; k++) x->vmap[ni->res + k] = g_node_result(x->dst, out, k);
    }
    if ((e = alloc(x, a->nres > s->nres ? a->nres : s->nres, sizeof(g_ty), &p)) != G_OK) return e;
    g_ty *ty = p;
    if ((e = alloc(x, a->nres, sizeof(g_val), &p)) != G_OK) return e;
    g_val *vals = p;
    g_node outer, inner;
    g_region ro, ri;
    g_b_set_loc(b, s->loc);
    for (uint32_t k = 0; k < s->nres; k++) ty[k] = (g_ty)g_mod_val(m, (g_val){s->res + k})->ty;
    if ((e = g_b_block(b, ty, s->nres, &outer, &ro)) != G_OK) return e;
    g_b bo = *b, bi = *b;
    g_b_at(&bo, ro);
    for (uint32_t k = 0; k < a->nres; k++)
        if (k != j->which) ty[n++] = (g_ty)g_mod_val(m, (g_val){a->res + k})->ty;
    if ((e = g_b_block(&bo, ty, n, &inner, &ri)) != G_OK) return e;
    g_b_at(&bi, ri);

    /* the arm that knows the way leaves the inner block at its end */
    g_node first;
    g_region arm[2];
    g_b_set_loc(&bi, a->loc);
    if ((e = g_b_if(&bi, x->vmap[g_mod_arg(m, a, 0)], nullptr, 0, &first, &arm[0], &arm[1])) != G_OK) return e;
    g_b ba = bi;
    g_b_at(&ba, arm[1 - j->arm]);
    if ((e = g_b_exit(&ba, 0, nullptr, 0)) != G_OK) return e;
    g_b_at(&ba, arm[j->arm]);
    uint32_t end = g_mod_rgn(m, (g_region){known})->last;
    if ((e = copy_rgn(x, known, &ba, sdepth + 1, depth + 3, end)) != G_OK) return e;
    n = 0;
    for (uint32_t k = 0; k < a->nres; k++)
        if (k != j->which) vals[n++] = x->vmap[g_mod_arg(m, node(m, end), k)];
    if ((e = g_b_exit(&ba, 1, vals, n)) != G_OK) return e;

    /* the other arm, and the second if's question about its value */
    end = g_mod_rgn(m, (g_region){open})->last;
    if ((e = copy_rgn(x, open, &bi, sdepth + 1, depth + 2, end)) != G_OK) return e;
    for (uint32_t k = 0; k < a->nres; k++) x->vmap[a->res + k] = x->vmap[g_mod_arg(m, node(m, end), k)];
    g_val c = x->vmap[a->res + j->which];
    g_b_set_loc(&bi, s->loc);
    if (j->cond != G_NONE) {
        const g_nodeinfo *q = node(m, j->cond);
        if ((e = g_b_icmp(&bi, (g_icmp)q->sub, c, x->vmap[g_mod_arg(m, q, 1)], &c)) != G_OK) return e;
    }
    n = 0;
    for (uint32_t k = 0; k < a->nres; k++)
        if (k != j->which) vals[n++] = x->vmap[a->res + k];
    if ((e = leave_if(&bi, c, j->way, vals, n)) != G_OK) return e;

    /* the way only that arm leads to, then the one both do; their yields leave the outer block */
    x->to[sdepth + 1] = depth + 1;
    if ((e = copy_rgn(x, s->sub_rgn + 1 - j->way, &bi, sdepth + 1, depth + 2, G_NONE)) != G_OK) return e;
    n = 0;
    for (uint32_t k = 0; k < a->nres; k++)
        if (k != j->which) x->vmap[a->res + k] = g_node_result(x->dst, inner, n++);
    if ((e = copy_rgn(x, s->sub_rgn + j->way, &bo, sdepth + 1, depth + 1, G_NONE)) != G_OK) return e;
    for (uint32_t k = 0; k < s->nres; k++) x->vmap[s->res + k] = g_node_result(x->dst, outer, k);
    x->hit = true;
    return G_OK;
}

/* Copies region rg, sdepth deep in src, through b into a region depth deep in dst, up to node stop. */
static g_err copy_rgn(sh *x, uint32_t rg, g_b *b, uint32_t sdepth, uint32_t depth, uint32_t stop) {
    const g_mod *m = x->src;
    g_err e;
    void *p;
    for (uint32_t n = first_of(m, rg); n != G_NONE && n != stop; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        g_op op = (g_op)ni->op;
        joint j;
        if (find(x, n, depth, &j)) {
            if ((e = join(x, &j, b, sdepth, depth)) != G_OK) return e;
            n = j.second;
            continue;
        }
        if ((e = alloc(x, ni->nargs, sizeof(g_val), &p)) != G_OK) return e;
        g_val *av = p;
        if ((e = alloc(x, ni->nres, sizeof(g_ty), &p)) != G_OK) return e;
        g_ty *rt = p;
        for (uint32_t k = 0; k < ni->nargs; k++) av[k] = x->vmap[g_mod_arg(m, ni, k)];
        for (uint32_t k = 0; k < ni->nres; k++) rt[k] = (g_ty)g_mod_val(m, (g_val){ni->res + k})->ty;
        g_b_set_loc(b, ni->loc);
        g_node out = {G_NONE};
        g_region sub = {G_NONE};
        if (op == G_EXIT) {
            if ((e = g_b_exit(b, depth - x->to[sdepth - ni->aux], av, ni->nargs)) != G_OK) return e;
            continue;
        }
        if (op == G_IF) {
            g_region other;
            if ((e = g_b_if(b, av[0], rt, ni->nres, &out, &sub, &other)) != G_OK) return e;
        } else if (op == G_SWITCH) {
            uint32_t nc = ni->nsub - 1;
            if ((e = alloc(x, nc, sizeof(uint64_t), &p)) != G_OK) return e;
            uint64_t *cs = p;
            for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(m, ni->aux + k)->lo;
            if ((e = g_b_switch(b, av[0], cs, nc, rt, ni->nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_BLOCK) {
            if ((e = g_b_block(b, rt, ni->nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_LOOP) {
            if ((e = g_b_loop(b, av, ni->nargs, rt, ni->nres, &out, &sub)) != G_OK) return e;
            uint32_t params = g_mod_rgn(m, (g_region){ni->sub_rgn})->params;
            for (uint32_t k = 0; k < ni->nargs; k++) x->vmap[params + k] = g_region_param(x->dst, sub, k);
        } else {
            uint32_t aux = ni->aux;
            if (op == G_CONST || op == G_SLOT) {
                g_const k = *g_mod_const(m, ni->aux);
                if ((e = g_vec_push(&x->dst->consts, &x->dst->arena, &k, &aux)) != G_OK) return e;
            }
            if ((e = g_b_op(b, op, ni->sub, ni->flags, av, ni->nargs, rt, ni->nres, aux, &out)) != G_OK) return e;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) {
            g_b in = *b;
            g_b_at(&in, (g_region){sub.i + k});
            x->to[sdepth + 1] = depth + 1;
            if ((e = copy_rgn(x, ni->sub_rgn + k, &in, sdepth + 1, depth + 1, G_NONE)) != G_OK) return e;
        }
        for (uint32_t k = 0; k < ni->nres; k++) x->vmap[ni->res + k] = g_node_result(x->dst, out, k);
    }
    return G_OK;
}

g_err g_pass_short(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_mod dst;
    sh x = {.src = m, .dst = &dst};
    g_arena_init(&x.a, 0);
    void *p;
    g_err e = alloc(&x, m->vals.len, sizeof *x.vmap, &p);
    if (e != G_OK) goto out;
    x.vmap = p;
    if ((e = alloc(&x, m->vals.len, sizeof *x.uses, &p)) != G_OK) goto out;
    x.uses = p;
    memset(p, 0, ((size_t)m->vals.len + 1) * sizeof *x.uses);
    for (uint32_t n = 0; n < m->nodes.len; n++)
        for (uint32_t k = 0; k < node(m, n)->nargs; k++) x.uses[g_mod_arg(m, node(m, n), k)]++;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        const g_regioninfo *body = g_mod_rgn(m, (g_region){g_mod_sym(m, (g_sym){s})->body});
        g_region to = {g_mod_sym(&dst, (g_sym){s})->body};
        for (uint32_t k = 0; k < body->nparams; k++) x.vmap[body->params + k] = g_region_param(&dst, to, k);
        g_b b;
        g_b_init(&b, &dst, to);
        e = copy_rgn(&x, g_mod_sym(m, (g_sym){s})->body, &b, 0, 0, G_NONE);
    }
    if (e == G_OK && x.hit) {
        g_mod_free(m);
        *m = dst;
        *changed = true;
    } else {
        g_mod_free(&dst);
    }
out:
    g_arena_free(&x.a);
    return e;
}
