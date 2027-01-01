/* g_pass_skip.c - a way out of a region that has already answered the next question goes past it.
 *
 *     %a = block { if (icmp.eq %v, 0) { exit 1, %x } else { yield }  yield %p }
 *     %b = block { if (icmp.eq %v, 1) { exit 1, %y } else { yield }  yield %q }
 *
 * Who leaves the first block with %x knows that %v is 0, so not 1: the second gives %q there. It becomes
 *
 *     %a, %b = block {
 *       %a' = block { if (icmp.eq %v, 0) { exit 2, %x, %q } else { yield }  yield %p }
 *       %b' = block { ... }
 *       yield %a', %b'
 *     }
 *
 * and a block left only at its end is no block. In the same way an exit that gives a constant, about which
 * the next if asks, goes where that if would send it. What is known on a way: the answers of the ifs
 * it went through, and the values it gives. An if that every way to it
 * answers alike is the arm it goes to.
 *
 * A way goes past operations that only compute a value, and only where nobody after them asks for it.
 * Nothing is copied, and nothing that traps, reads, writes or calls is passed. Where the arm it would
 * be sent to has work to do, g_pass_short joins the two ifs instead.
 *
 * A function is read into a tree, changed there until nothing is left to do, and written again.
 */
#include "g_pass.h"

#include <string.h>

typedef struct nd nd;
typedef struct {
    nd *first, *last;
    uint32_t params, nparams; /* in src */
} rg;

struct nd {
    nd *next;
    nd *target;     /* of an exit: the node it leaves */
    rg *kids;
    uint32_t *args, *res;
    uint32_t nargs, nres, nkids;
    uint32_t loc, aux;
    uint32_t depth; /* while written: how deep its regions lie */
    g_const k;      /* of a constant or a slot */
    uint8_t op, sub, flags;
    bool past;      /* of an exit: it goes past the node after its target */
};

typedef struct {
    nd *def;        /* null for a parameter */
    uint32_t alias; /* the value to use in its place, G_NONE for none */
    uint32_t seen;  /* `to` holds on the walk of this number */
    uint32_t to;    /* the value it is on the way walked, G_NONE where it was not computed */
    uint32_t used;  /* it is asked for after the nodes looked at, in the look of this number */
    g_val out;      /* in dst */
    uint8_t ty;
} val;

typedef struct { uint32_t c; bool holds; } known;
typedef struct { uint64_t lo, hi; } span;

enum { NEAR = 128, NSPANS = 8 }; /* how many of the last answers a question is held against; pieces of a range */

typedef struct {
    const g_mod *src;
    g_mod *dst;
    g_arena a;
    g_vec vals, facts; /* val, known */
    uint32_t walk, look, sym;
    bool hit;
    /* the pair of nodes looked at */
    nd *n, *m, *ask;   /* ask: the first if in m, null for none */
    nd *outer;         /* the block to leave for, null while the ways are only looked at */
    uint32_t *late;    /* the results of both asked for later */
    uint32_t nlate;
    uint32_t left, passed, yes, no, unsure;
} sk;

static val *at(const sk *x, uint32_t v) { return g_vec_at(&x->vals, v); }
static g_err alloc(sk *x, size_t n, size_t size, void **p) { return g_arena_alloc(&x->a, (n + 1) * size, 8, p); }

static uint32_t of(const sk *x, uint32_t v) {
    while (at(x, v)->alias != G_NONE) v = at(x, v)->alias;
    return v;
}

static g_err fresh(sk *x, uint8_t ty, nd *def, uint32_t *v) {
    val w = {.def = def, .alias = G_NONE, .ty = ty};
    return g_vec_push(&x->vals, &x->a, &w, v);
}

static bool is_exit(const nd *n) { return n->op == G_EXIT; }
static bool opens(const nd *n) { return n->op == G_IF || n->op == G_BLOCK; }

/* Whether n only computes values, or states something about one. */
static bool only_value(const sk *x, const nd *n) {
    if (n->nkids || is_exit(n)) return false;
    if (g_op_is_said((g_op)n->op)) return true;
    if (!(g_op_flags((g_op)n->op) & G_OPF_PURE) && !(n->flags & G_NF_NT)) return false;
    return n->nres > 0 && at(x, n->res[n->nres - 1])->ty != G_TY_ST;
}

static bool leaves_for(const nd *first, const nd *to) {
    for (const nd *c = first; c; c = c->next) {
        if (is_exit(c) && c->target == to) return true;
        for (uint32_t k = 0; k < c->nkids; k++)
            if (leaves_for(c->kids[k].first, to)) return true;
    }
    return false;
}

static bool is_left(const nd *n) {
    for (uint32_t k = 0; k < n->nkids; k++)
        if (leaves_for(n->kids[k].first, n)) return true;
    return false;
}

/* ---- what is known ---------------------------------------------------------------------- */

static g_err learn(sk *x, uint32_t c, bool holds) {
    known f = {c, holds};
    return g_vec_push(&x->facts, &x->a, &f, nullptr);
}

/* What is known after an if with an arm that never comes out of it. */
static g_err learn_after(sk *x, const nd *n) {
    if (n->op != G_IF) return G_OK;
    bool t = leaves_for(n->kids[0].first, n), e = leaves_for(n->kids[1].first, n);
    return t == e ? G_OK : learn(x, n->args[0], t);
}

/* v on the way walked; a value the way did not compute stands for itself. */
static uint32_t on_way(const sk *x, uint32_t v, bool *computed) {
    v = of(x, v);
    const val *w = at(x, v);
    if (w->seen != x->walk) return v;
    if (w->to == G_NONE) {
        *computed = false;
        return v;
    }
    return w->to;
}

static bool const_of(const sk *x, uint32_t v, uint64_t *k) {
    const val *w = at(x, v);
    if (!w->def || w->def->op != G_CONST || !g_ty_is_int((g_ty)w->ty) || w->ty == G_TY_I128) return false;
    *k = w->def->k.lo;
    return true;
}

static g_icmp opposite(g_icmp p) {
    static const uint8_t to[G_ICMP_COUNT] = {
        [G_ICMP_EQ] = G_ICMP_NE, [G_ICMP_NE] = G_ICMP_EQ, [G_ICMP_SLT] = G_ICMP_SGE, [G_ICMP_SGE] = G_ICMP_SLT, [G_ICMP_SLE] = G_ICMP_SGT,
        [G_ICMP_SGT] = G_ICMP_SLE, [G_ICMP_ULT] = G_ICMP_UGE, [G_ICMP_UGE] = G_ICMP_ULT, [G_ICMP_ULE] = G_ICMP_UGT, [G_ICMP_UGT] = G_ICMP_ULE};
    return (g_icmp)to[p];
}

/* The numbers of the given width, seen without a sign, that are p k: at most two spans. */
static uint32_t numbers(g_icmp p, uint64_t k, unsigned bits, span out[2]) {
    const uint64_t max = bits < 64 ? (1ull << bits) - 1 : ~0ull, half = 1ull << (bits - 1);
    const bool sign = p >= G_ICMP_SLT && p <= G_ICMP_SGE;
    k &= max;
    if (sign) k ^= half; /* a signed order is the unsigned one with the sign bit turned */
    span s = {0, max};
    switch (p) {
    case G_ICMP_EQ: out[0] = (span){k, k}; return 1;
    case G_ICMP_NE: {
        uint32_t n = 0;
        if (k > 0) out[n++] = (span){0, k - 1};
        if (k < max) out[n++] = (span){k + 1, max};
        return n;
    }
    case G_ICMP_SLT:
    case G_ICMP_ULT:
        if (k == 0) return 0;
        s.hi = k - 1;
        break;
    case G_ICMP_SLE:
    case G_ICMP_ULE: s.hi = k; break;
    case G_ICMP_SGT:
    case G_ICMP_UGT:
        if (k == max) return 0;
        s.lo = k + 1;
        break;
    default: s.lo = k; break;
    }
    if (!sign) {
        out[0] = s;
        return 1;
    }
    uint32_t n = 0; /* turned back, the halves change places */
    if (s.hi >= half) out[n++] = (span){(s.lo > half ? s.lo : half) - half, s.hi - half};
    if (s.lo < half) out[n++] = (span){s.lo + half, (s.hi < half ? s.hi : half - 1) + half};
    return n;
}

/* Leaves in a the numbers that are p bound; false, and a as it was, when they are in too many pieces. */
static bool meet_with(span *a, uint32_t *na, g_icmp p, uint64_t bound, unsigned bits) {
    span r[NSPANS], b[2];
    const uint32_t nb = numbers(p, bound, bits, b);
    uint32_t n = 0;
    for (uint32_t i = 0; i < *na; i++)
        for (uint32_t k = 0; k < nb; k++) {
            span s = {a[i].lo > b[k].lo ? a[i].lo : b[k].lo, a[i].hi < b[k].hi ? a[i].hi : b[k].hi};
            if (s.lo > s.hi) continue;
            if (n == NSPANS) return false;
            r[n++] = s;
        }
    memcpy(a, r, n * sizeof *r);
    *na = n;
    return true;
}

typedef enum { NO, YES, UNSURE } answer;

/* The answer to the condition c on the way walked. */
static answer decide(const sk *x, uint32_t c) {
    bool all = true;
    uint64_t k;
    c = on_way(x, c, &all);
    if (const_of(x, c, &k)) return k & 1 ? YES : NO;
    const uint32_t nf = x->facts.len, from = nf > NEAR ? nf - NEAR : 0;
    for (uint32_t i = from; i < nf; i++) {
        const known *f = g_vec_at(&x->facts, i);
        if (of(x, f->c) == c) return f->holds ? YES : NO;
    }
    const nd *q = at(x, c)->def;
    if (!q || q->op != G_ICMP) return UNSURE;
    const g_icmp p = (g_icmp)q->sub;
    const uint32_t l = on_way(x, q->args[0], &all), r = on_way(x, q->args[1], &all);
    const g_ty t = (g_ty)at(x, l)->ty;
    uint64_t kl, kr;
    const bool ranged = g_ty_is_int(t) && t != G_TY_I128 && const_of(x, r, &kr);
    const unsigned bits = ranged ? g_ty_bits(t, x->src->ptr_bits) : 0;
    span have[NSPANS] = {{0, ~0ull}};
    uint32_t n = 1;
    if (ranged && const_of(x, l, &kl)) n = numbers(G_ICMP_EQ, kl, bits, have);
    for (uint32_t i = from; i < nf; i++) {
        const known *f = g_vec_at(&x->facts, i);
        const nd *g = at(x, of(x, f->c))->def;
        if (!g || g->op != G_ICMP || of(x, g->args[0]) != l) continue;
        const g_icmp gp = f->holds ? (g_icmp)g->sub : opposite((g_icmp)g->sub);
        const uint32_t gr = of(x, g->args[1]);
        if (gr == r && gp == p) return YES;
        if (gr == r && gp == opposite(p)) return NO;
        uint64_t kg;
        if (!ranged || !const_of(x, gr, &kg)) continue;
        (void)meet_with(have, &n, gp, kg, bits); /* one fact less, when it is in too many pieces */
    }
    if (!ranged || n == 0) return UNSURE; /* none left: nobody comes this way */
    span rest[NSPANS];
    uint32_t nr = n;
    memcpy(rest, have, sizeof rest);
    if (meet_with(rest, &nr, p, kr, bits) && nr == 0) return NO;
    nr = n;
    memcpy(rest, have, sizeof rest);
    if (meet_with(rest, &nr, opposite(p), kr, bits) && nr == 0) return YES;
    return UNSURE;
}

/* ---- the ways --------------------------------------------------------------------------- */

static void give(sk *x, uint32_t v, uint32_t to) {
    val *w = at(x, v);
    w->seen = x->walk;
    w->to = to;
}

static uint32_t way_value(const sk *x, uint32_t v) {
    bool computed = true;
    v = on_way(x, v, &computed);
    return computed ? v : G_NONE;
}

/* Goes on from n: to the exit that leaves the region n is in, or null where the way is not known
 * further. With stop, only until stop is passed, which is then the answer. */
static nd *follow(sk *x, nd *n, nd *stop) {
    for (; n; n = n->next) {
        if (is_exit(n)) return n;
        if (opens(n)) {
            uint32_t arm = 0;
            if (n->op == G_IF) {
                answer w = decide(x, n->args[0]);
                if (w == UNSURE) return nullptr;
                arm = w == YES ? 0 : 1;
            }
            nd *e = follow(x, n->kids[arm].first, nullptr);
            if (e && n == x->m) x->passed++;
            if (!e || e->target != n) return e;
            for (uint32_t k = 0; k < n->nres; k++) give(x, n->res[k], way_value(x, e->args[k]));
            if (n == stop) return n;
        } else if (only_value(x, n)) {
            for (uint32_t k = 0; k < n->nres; k++) give(x, n->res[k], G_NONE);
        } else {
            return nullptr;
        }
    }
    return nullptr;
}

/* One exit e of x->n, with what is known there: first where it can go, then, to a block around both. */
static g_err way(sk *x, nd *e) {
    void *p;
    g_err err;
    if (x->outer && !e->past) return G_OK;
    x->walk++;
    for (uint32_t k = 0; k < x->n->nres; k++) give(x, x->n->res[k], of(x, e->args[k]));
    if (x->outer) {
        e->past = false;
        if (follow(x, x->n->next, x->m) != x->m) return G_OK;
        if ((err = alloc(x, x->nlate, sizeof(uint32_t), &p)) != G_OK) return err;
        uint32_t *av = p;
        for (uint32_t k = 0; k < x->nlate; k++)
            if ((av[k] = way_value(x, x->late[k])) == G_NONE) return G_OK;
        e->args = av;
        e->nargs = x->nlate;
        e->target = x->outer;
        x->left++;
        return G_OK;
    }
    if (x->ask) {
        answer w = decide(x, x->ask->args[0]);
        *(w == YES ? &x->yes : w == NO ? &x->no : &x->unsure) += 1;
    }
    x->passed = 0;
    nd *to = follow(x, x->n->next, nullptr);
    e->past = x->passed > 0;
    if (!to || !e->past) return G_OK;
    if ((err = alloc(x, to->nargs, sizeof(uint32_t), &p)) != G_OK) return err;
    uint32_t *av = p;
    for (uint32_t k = 0; k < to->nargs; k++)
        if ((av[k] = way_value(x, to->args[k])) == G_NONE) return G_OK;
    e->past = false;
    e->args = av;
    e->nargs = to->nargs;
    e->target = to->target;
    x->left++;
    return G_OK;
}

/* Every exit of x->n inside node n. */
static g_err ways(sk *x, nd *n) {
    g_err e = G_OK;
    const uint32_t base = x->facts.len;
    for (uint32_t k = 0; k < n->nkids && e == G_OK; k++) {
        if (n->op == G_IF) e = learn(x, n->args[0], k == 0);
        for (nd *c = n->kids[k].first; c && e == G_OK; c = c->next) {
            if (is_exit(c)) {
                if (c->target == x->n) e = way(x, c);
            } else if (c->nkids) {
                if ((e = ways(x, c)) == G_OK) e = learn_after(x, c);
            }
        }
        x->facts.len = base;
    }
    return e;
}

/* ---- the changes ------------------------------------------------------------------------ */

static void look_at(sk *x, const nd *first) {
    for (const nd *c = first; c; c = c->next) {
        for (uint32_t k = 0; k < c->nargs; k++) at(x, of(x, c->args[k]))->used = x->look;
        for (uint32_t k = 0; k < c->nkids; k++) look_at(x, c->kids[k].first);
    }
}

static uint32_t height(const nd *first) {
    uint32_t h = 0;
    for (const nd *c = first; c; c = c->next)
        for (uint32_t k = 0; k < c->nkids; k++) {
            uint32_t d = 1 + height(c->kids[k].first);
            if (d > h) h = d;
        }
    return h;
}

/* Asks for the new name of a result, which `to` of the walk holds, from first on. */
static void rename_uses(sk *x, nd *first) {
    for (nd *c = first; c; c = c->next) {
        for (uint32_t k = 0; k < c->nargs; k++) c->args[k] = on_way(x, c->args[k], &(bool){true});
        for (uint32_t k = 0; k < c->nkids; k++) rename_uses(x, c->kids[k].first);
    }
}

static void late_of(sk *x, const nd *n) {
    for (uint32_t k = 0; k < n->nres; k++)
        if (at(x, n->res[k])->used == x->look) x->late[x->nlate++] = n->res[k];
}

/* Puts a block around x->n and x->m, at *link in region r, that gives what is asked for later; the ways
 * that can go past x->m leave it. */
static g_err around(sk *x, rg *r, nd **link, uint32_t depth) {
    nd *n = x->n, *m = x->m, *after = m->next;
    void *p;
    g_err e;
    uint32_t most = 0;
    m->next = nullptr;
    const uint32_t h = height(n);
    m->next = after;
    if (depth + 1 + h > G_MAX_DEPTH) return G_OK;
    for (const nd *c = n; c != after; c = c->next) most += c->nres;
    if ((e = alloc(x, most, sizeof(uint32_t), &p)) != G_OK) return e;
    x->late = p;
    x->nlate = 0;
    x->look++;
    look_at(x, after);
    for (const nd *c = n; c != after; c = c->next) late_of(x, c);
    if ((e = alloc(x, 2, sizeof(nd), &p)) != G_OK) return e;
    nd *o = p, *end = o + 1;
    if ((e = alloc(x, 1, sizeof(rg), &p)) != G_OK) return e;
    rg *body = p;
    if ((e = alloc(x, x->nlate, sizeof(uint32_t), &p)) != G_OK) return e;
    uint32_t *inner = p;
    *o = (nd){.op = G_BLOCK, .loc = m->loc, .kids = body, .nkids = 1, .res = x->late, .nres = x->nlate};
    *end = (nd){.op = G_EXIT, .loc = G_NONE, .target = o, .args = inner, .nargs = x->nlate};
    *body = (rg){.first = n, .last = end};
    x->outer = o;
    x->left = 0;
    e = ways(x, n);
    x->outer = nullptr;
    if (e != G_OK || x->left == 0) return e;
    /* the block takes the names; inside, the results get new ones */
    x->walk++;
    for (uint32_t k = 0; k < x->nlate; k++) {
        const uint32_t v = x->late[k];
        nd *def = at(x, v)->def;
        if ((e = fresh(x, at(x, v)->ty, def, &inner[k])) != G_OK) return e;
        for (uint32_t i = 0; i < def->nres; i++)
            if (def->res[i] == v) def->res[i] = inner[k];
        at(x, v)->def = o;
        give(x, v, inner[k]);
    }
    m->next = nullptr;
    rename_uses(x, n->next);
    m->next = end;
    o->next = after;
    *link = o;
    if (r->last == m) r->last = o;
    x->hit = true;
    return G_OK;
}

/* Moves what stands between x->n and x->m, needs nothing of x->n and proves nothing, before x->n. */
static nd **raise(sk *x, nd **link) {
    x->walk++;
    for (uint32_t k = 0; k < x->n->nres; k++) give(x, x->n->res[k], G_NONE);
    for (nd **c = &x->n->next; *c != x->m;) {
        nd *n = *c;
        bool free = !g_op_is_said((g_op)n->op) && !(n->flags & G_NF_NT);
        for (uint32_t k = 0; k < n->nargs; k++) (void)on_way(x, n->args[k], &free);
        if (!free) {
            for (uint32_t k = 0; k < n->nres; k++) give(x, n->res[k], G_NONE);
            c = &n->next;
            continue;
        }
        *c = n->next;
        n->next = x->n;
        *link = n;
        link = &n->next;
    }
    return link;
}

/* The if that comes first of all from n on; null for none. */
static nd *first_if(const sk *x, nd *n) {
    while (n && n->op != G_IF) {
        if (n->op == G_BLOCK) n = n->kids[0].first;
        else if (only_value(x, n)) n = n->next;
        else return nullptr;
    }
    return n;
}

static uint32_t uses_of(const sk *x, const nd *first, uint32_t v) {
    uint32_t n = 0;
    for (const nd *c = first; c; c = c->next) {
        for (uint32_t k = 0; k < c->nargs; k++) n += of(x, c->args[k]) == v;
        for (uint32_t k = 0; k < c->nkids; k++) n += uses_of(x, c->kids[k].first, v);
    }
    return n;
}

/* The result of x->n that x->ask is about and nobody else asks for: itself, or held against a constant. */
static bool asked_of(const sk *x, uint32_t *res) {
    uint32_t c = of(x, x->ask->args[0]);
    uint64_t k;
    if (uses_of(x, x->n->next, c) != 1) return false;
    const nd *q = at(x, c)->def;
    if (q && q != x->n) {
        if (q->op != G_ICMP || !const_of(x, of(x, q->args[1]), &k)) return false;
        c = of(x, q->args[0]);
        if (uses_of(x, x->n->next, c) != 1) return false;
    }
    for (*res = 0; *res < x->n->nres; ++*res)
        if (x->n->res[*res] == c) return true;
    return false;
}

static g_err constant(sk *x, uint8_t ty, uint64_t k, uint32_t loc, nd **out) {
    void *p;
    g_err e = alloc(x, 1, sizeof(nd), &p);
    if (e != G_OK) return e;
    nd *c = p;
    if ((e = alloc(x, 1, sizeof(uint32_t), &p)) != G_OK) return e;
    *c = (nd){.op = G_CONST, .loc = loc, .res = p, .nres = 1, .k = {.lo = k}};
    *out = c;
    return fresh(x, ty, c, &c->res[0]);
}

/* An exit of x->n in region r that gives the answer of a comparison as a number, asks the comparison
 * and gives 1 or 0. */
static g_err split(sk *x, rg *r, uint32_t res, uint32_t depth, bool *did) {
    g_err e = G_OK;
    for (nd *c = r->first; c && e == G_OK; c = c->next) {
        for (uint32_t k = 0; k < c->nkids && e == G_OK; k++) e = split(x, &c->kids[k], res, depth + 1, did);
        if (e != G_OK || !is_exit(c) || c->target != x->n || depth >= G_MAX_DEPTH) continue;
        uint32_t v = of(x, c->args[res]);
        const uint8_t ty = at(x, v)->ty;
        const nd *q = at(x, v)->def;
        if (q && q->op == G_ZEXT) {
            v = of(x, q->args[0]);
            q = at(x, v)->def;
        }
        if (at(x, v)->ty != G_TY_I1 || ty == G_TY_I128 || !q || (q->op != G_ICMP && q->op != G_FCMP)) continue;
        void *p;
        nd *one, *zero;
        if ((e = constant(x, ty, 1, c->loc, &one)) != G_OK || (e = constant(x, ty, 0, c->loc, &zero)) != G_OK) return e;
        if ((e = alloc(x, 3, sizeof(nd), &p)) != G_OK) return e;
        nd *yes = p, *stay = yes + 1, *no = yes + 2;
        if ((e = alloc(x, 2, sizeof(rg), &p)) != G_OK) return e;
        rg *arms = p;
        if ((e = alloc(x, (size_t)c->nargs + 1, sizeof(uint32_t), &p)) != G_OK) return e;
        uint32_t *av = p, *cond = av + c->nargs;
        memcpy(av, c->args, c->nargs * sizeof *av);
        av[res] = one->res[0];
        *cond = v;
        *yes = *no = *c;
        yes->args = av;
        c->args[res] = zero->res[0];
        *stay = (nd){.op = G_EXIT, .loc = G_NONE, .target = c};
        one->next = yes;
        arms[0] = (rg){.first = one, .last = yes};
        arms[1] = (rg){.first = stay, .last = stay};
        *c = (nd){.op = G_IF, .loc = no->loc, .args = cond, .nargs = 1, .kids = arms, .nkids = 2, .next = zero};
        zero->next = no;
        r->last = no;
        x->hit = *did = true;
        return G_OK;
    }
    return e;
}

/* Puts the checks from first on, which nobody reaches for what is decided at by, on record. */
static g_err unreached(sk *x, const nd *first, const nd *by) {
    g_err e = G_OK;
    for (const nd *c = first; c && e == G_OK; c = c->next) {
        if (c->op == G_TRAPIF) {
            const g_dropinfo d = {.sym = x->sym, .trap = c->aux, .loc = c->loc, .by_loc = by->loc, .why = G_DROP_DEAD};
            e = g_mod_drop(x->dst, &d);
        }
        for (uint32_t k = 0; k < c->nkids && e == G_OK; k++) e = unreached(x, c->kids[k].first, by);
    }
    return e;
}

/* An if with one answer is a block of the arm it goes to. */
static g_err answered(sk *x, nd *n, bool yes) {
    g_err e = unreached(x, n->kids[yes ? 1 : 0].first, n);
    n->op = G_BLOCK;
    n->nargs = 0;
    n->nkids = 1;
    if (!yes) n->kids[0] = n->kids[1];
    x->hit = true;
    return e;
}

/* Looks at the node at *link and the next one with regions. *did: something changed there. */
static g_err pair(sk *x, rg *r, nd **link, uint32_t depth, bool *did) {
    nd *n = *link, *m = n->next;
    while (m && only_value(x, m)) m = m->next;
    if (!m || !opens(m)) return G_OK;
    x->n = n;
    x->m = m;
    link = raise(x, link);
    x->ask = first_if(x, x->m);
    x->left = x->yes = x->no = x->unsure = 0;
    bool any = false;
    g_err e = G_OK;
    uint32_t res;
    if (x->ask && asked_of(x, &res)) {
        for (uint32_t k = 0; k < n->nkids && e == G_OK; k++) e = split(x, &n->kids[k], res, depth + 1, &any);
        if (e != G_OK) return e;
        if (any) {
            *did = true;
            return G_OK;
        }
    }
    if ((e = ways(x, n)) != G_OK) return e;
    if (x->left) {
        *did = x->hit = true;
        return G_OK;
    }
    nd *was = *link;
    if ((e = around(x, r, link, depth)) != G_OK) return e;
    any = *link != was;
    if (!any && x->ask && !x->unsure && !x->yes != !x->no) {
        if ((e = answered(x, x->ask, x->yes > 0)) != G_OK) return e;
        any = true;
    }
    *did = any;
    return G_OK;
}

/* Ends region r with the nodes of b in the place of *link. */
static void end_with(rg *r, nd **link, const rg *b) {
    *link = b->first;
    r->last = b->last;
}

static g_err region(sk *x, rg *r, uint32_t depth, bool *did) {
    g_err e = G_OK;
    const uint32_t base = x->facts.len;
    for (nd **link = &r->first; *link && e == G_OK;) {
        nd *n = *link;
        x->walk++;
        const answer w = n->op == G_IF ? decide(x, n->args[0]) : UNSURE;
        if (w != UNSURE) {
            if ((e = answered(x, n, w == YES)) != G_OK) return e;
            *did = true;
        }
        for (uint32_t k = 0; k < n->nkids && e == G_OK; k++) {
            const uint32_t had = x->facts.len;
            if (n->op == G_IF && (e = learn(x, n->args[0], k == 0)) != G_OK) return e;
            e = region(x, &n->kids[k], depth + 1, did);
            x->facts.len = had;
        }
        if (e != G_OK) return e;
        if (opens(n)) {
            if (!is_left(n)) { /* nothing after it is reached */
                if ((e = unreached(x, n->next, n)) != G_OK) return e;
                x->hit = true;
                if (n->op == G_BLOCK) {
                    end_with(r, link, &n->kids[0]);
                    *did = true;
                    continue;
                }
                void *p;
                if ((e = alloc(x, 1, sizeof(nd), &p)) != G_OK) return e;
                nd *y = p;
                *y = (nd){.op = G_EXIT, .loc = G_NONE, .target = n};
                end_with(r, &n->next, &n->kids[1]);
                n->kids[1] = (rg){.first = y, .last = y};
                n->nres = 0;
                *did = true;
                continue;
            }
            rg *b = &n->kids[0];
            nd *end = b->last;
            if (n->op == G_BLOCK && is_exit(end) && end->target == n) {
                end->target = nullptr;
                const bool only = !is_left(n);
                end->target = n;
                if (only) { /* left at its end alone, a block is what is in it */
                    for (uint32_t k = 0; k < n->nres; k++) at(x, n->res[k])->alias = of(x, end->args[k]);
                    nd **c = link;
                    *c = b->first;
                    while (*c != end) c = &(*c)->next;
                    *c = n->next;
                    *did = true;
                    continue;
                }
            }
            bool again = false;
            if ((e = pair(x, r, link, depth, &again)) != G_OK) return e;
            if (again) {
                *did = true;
                continue;
            }
            while (*link != n) link = &(*link)->next; /* past what was moved before it */
            if ((e = learn_after(x, n)) != G_OK) return e;
        }
        link = &n->next;
    }
    x->facts.len = base;
    return e;
}

/* ---- in and out ------------------------------------------------------------------------- */

static g_err take(sk *x, uint32_t rgn, rg *r, nd **up, uint32_t depth) {
    const g_mod *m = x->src;
    const g_regioninfo *ri = g_mod_rgn(m, (g_region){rgn});
    *r = (rg){.params = ri->params, .nparams = ri->nparams};
    void *p;
    g_err e;
    if (depth > G_MAX_DEPTH) return G_ERR_INVALID_ARG;
    for (uint32_t i = ri->first; i != G_NONE; i = g_mod_node(m, (g_node){i})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){i});
        if ((e = alloc(x, 1, sizeof(nd), &p)) != G_OK) return e;
        nd *n = p;
        *n = (nd){.op = ni->op, .sub = ni->sub, .flags = ni->flags, .loc = ni->loc, .aux = ni->aux, .nargs = ni->nargs, .nres = ni->nres, .nkids = ni->nsub};
        if (r->last) r->last->next = n;
        else r->first = n;
        r->last = n;
        if ((e = alloc(x, (size_t)ni->nargs + ni->nres, sizeof(uint32_t), &p)) != G_OK) return e;
        n->args = p;
        n->res = n->args + ni->nargs;
        for (uint32_t k = 0; k < ni->nargs; k++) n->args[k] = g_mod_arg(m, ni, k);
        for (uint32_t k = 0; k < ni->nres; k++) at(x, n->res[k] = ni->res + k)->def = n;
        if (ni->op == G_CONST || ni->op == G_SLOT) n->k = *g_mod_const(m, ni->aux);
        if (ni->op == G_EXIT) n->target = up[depth - ni->aux];
        if (ni->nsub == 0) continue;
        if ((e = alloc(x, ni->nsub, sizeof(rg), &p)) != G_OK) return e;
        n->kids = p;
        up[depth + 1] = n;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if ((e = take(x, ni->sub_rgn + k, &n->kids[k], up, depth + 1)) != G_OK) return e;
    }
    return G_OK;
}

static g_err put(sk *x, const rg *r, g_b *b, uint32_t depth) {
    void *p;
    g_err e;
    for (nd *n = r->first; n; n = n->next) {
        if ((e = alloc(x, n->nargs, sizeof(g_val), &p)) != G_OK) return e;
        g_val *av = p;
        if ((e = alloc(x, n->nres, sizeof(g_ty), &p)) != G_OK) return e;
        g_ty *rt = p;
        for (uint32_t k = 0; k < n->nargs; k++) av[k] = at(x, of(x, n->args[k]))->out;
        for (uint32_t k = 0; k < n->nres; k++) rt[k] = (g_ty)at(x, n->res[k])->ty;
        g_b_set_loc(b, n->loc);
        g_node out = {G_NONE};
        g_region sub = {G_NONE};
        const g_op op = (g_op)n->op;
        if (op == G_EXIT) {
            if ((e = g_b_exit(b, depth - n->target->depth, av, n->nargs)) != G_OK) return e;
            continue;
        }
        if (op == G_IF) {
            g_region other;
            if ((e = g_b_if(b, av[0], rt, n->nres, &out, &sub, &other)) != G_OK) return e;
        } else if (op == G_SWITCH) {
            const uint32_t nc = n->nkids - 1;
            if ((e = alloc(x, nc, sizeof(uint64_t), &p)) != G_OK) return e;
            uint64_t *cs = p;
            for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(x->src, n->aux + k)->lo;
            if ((e = g_b_switch(b, av[0], cs, nc, rt, n->nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_BLOCK) {
            if ((e = g_b_block(b, rt, n->nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_LOOP) {
            if ((e = g_b_loop(b, av, n->nargs, rt, n->nres, &out, &sub)) != G_OK) return e;
            for (uint32_t k = 0; k < n->nargs; k++) at(x, n->kids[0].params + k)->out = g_region_param(x->dst, sub, k);
        } else {
            uint32_t aux = n->aux;
            if ((op == G_CONST || op == G_SLOT) && (e = g_vec_push(&x->dst->consts, &x->dst->arena, &n->k, &aux)) != G_OK) return e;
            if ((e = g_b_op(b, op, n->sub, n->flags, av, n->nargs, rt, n->nres, aux, &out)) != G_OK) return e;
        }
        n->depth = depth + 1;
        for (uint32_t k = 0; k < n->nkids; k++) {
            g_b in = *b;
            g_b_at(&in, (g_region){sub.i + k});
            if ((e = put(x, &n->kids[k], &in, depth + 1)) != G_OK) return e;
        }
        for (uint32_t k = 0; k < n->nres; k++) at(x, n->res[k])->out = g_node_result(x->dst, out, k);
    }
    return G_OK;
}

g_err g_pass_skip(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_mod dst;
    sk x = {.src = m, .dst = &dst};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.vals, sizeof(val), alignof(val));
    g_vec_init(&x.facts, sizeof(known), alignof(known));
    g_err e = G_OK;
    for (uint32_t v = 0; v < m->vals.len && e == G_OK; v++) e = fresh(&x, g_mod_val(m, (g_val){v})->ty, nullptr, &(uint32_t){0});
    if (e == G_OK) e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) goto out;
    bool any = false;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        const uint32_t body = g_mod_sym(m, (g_sym){s})->body;
        nd *up[G_MAX_DEPTH + 2] = {nullptr};
        rg top;
        if ((e = take(&x, body, &top, up, 0)) != G_OK) break;
        x.hit = false;
        x.sym = s;
        for (bool did = true; did && e == G_OK;) {
            did = false;
            e = region(&x, &top, 0, &did);
        }
        if (e != G_OK) break;
        if (!x.hit) {
            e = g_pass_rewrite_func(m, &dst, s, nullptr, nullptr);
            continue;
        }
        any = true;
        g_region to = {g_mod_sym(&dst, (g_sym){s})->body};
        for (uint32_t k = 0; k < top.nparams; k++) at(&x, top.params + k)->out = g_region_param(&dst, to, k);
        g_b b;
        g_b_init(&b, &dst, to);
        e = put(&x, &top, &b, 0);
    }
    if (e == G_OK && any) {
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
