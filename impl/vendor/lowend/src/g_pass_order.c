/* g_pass_order.c - leaves out checks that the order of values decides: v < n and n <= len, so v < len.
 *
 * And divisions: x rem.u n is x where x < n, and where x <= n it is 0 for n and x for the rest. So a place in a
 * ring, (i + 1) rem.u n with i < n, takes a comparison.
 *
 * What is known at a place is kept as `a <= b + w`, a and b values read as unsigned numbers and w a whole
 * number, and as bounds lo <= v <= hi. Both hold of the numbers themselves, not of what is left of them in
 * 2^w: a sum says something only where it is known not to go round. The sources:
 *   - every `trapif` passed, and the arm of an `if` one is in or that was not left for good;
 *   - `fact`s and constants;
 *   - how a value is made: x + k, x - k, x rem.u n < n, x and y <= x, a zext, ...
 *   - for what a loop carries, and what a region gives, a guess: that it stays below, or at most at, a
 *     value from before that something in the loop is compared with. A guess is asked of every value given
 *     to it; one that does not hold is weakened or dropped and the function walked again, until all hold.
 *     It is used only behind the place that establishes it, so what is left holds in every run (the book,
 *     "validation"; tests/gir_tv.py check-gone shows the same of each check with a prover of its own).
 *
 * A question a <= b + w is a shortest way from a to b. What is learned inside a region is forgotten at
 * its end, as in g_pass_checks.c.
 */
#include "g_pass.h"

#include <string.h>

enum {
    STEPS = 48,  /* values looked at for one question; an answer not found by then is "not known" */
    TOPS = 6,    /* values one guess chain looks up to */
    ROUNDS = 12, /* walks over one function before its guesses are given up */
    DEEP = 8     /* `or`s and `and`s of conditions taken apart */
};

typedef struct { uint32_t to, next; int64_t w; } edge;
typedef struct { uint32_t top, next; int64_t w; bool dead; } guess;
typedef struct { uint32_t node, next; } sum; /* an add or sub, listed under each operand */
typedef enum { U_EDGE, U_LO, U_HI, U_SEEN, U_EXACT, U_SUM } undo_kind;
typedef struct { uint64_t old; uint32_t a, b; uint8_t kind; } undo;
typedef struct { uint32_t a, b; } pair;
typedef enum { STAYS, GOES, LEFT_SAME, LEFT_BUT_END } fate; /* of a check; of x rem.u n: x < n, x <= n */

typedef struct g_orders {
    const g_mod *m;
    g_arena a;
    uint32_t *out, *in;   /* by value: the edges from it, and to it */
    uint64_t *lo, *hi;    /* by value */
    bool *seen;           /* by value: made before this place, and visible here */
    bool *exact;          /* by value: a sum whose edges are there */
    uint32_t *sums;       /* by value: the sums of it */
    uint32_t *guesses;    /* by value: the first one; G_NONE */
    bool *asked;          /* by value: its guesses were made */
    uint32_t *mark;       /* by value: the question that last came by */
    int64_t *far;         /* by value: how far, in that question */
    uint32_t *first_cmp;  /* by node, for loops: the comparisons inside are cmps[first_cmp[n], last_cmp[n]) */
    uint32_t *last_cmp;
    uint8_t *drop;        /* by node: how */
    g_vec edges, all, sumv, log, cmps, gone; /* edge, guess, sum, undo, pair, pair of node and fate */
    uint32_t question;
    bool changed;         /* a guess fell in this walk */
    g_orders_visit visit;  /* of another pass, or null */
    void *ctx;
    bool telling;         /* the guesses hold: the visitor is told in this walk */
} od;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static g_ty type(const od *x, uint32_t v) { return (g_ty)g_mod_val(x->m, (g_val){v})->ty; }

/* The largest number of v's type; 0 for a type that is not followed. */
static uint64_t most(const od *x, uint32_t v) {
    const g_ty t = type(x, v);
    if (!g_ty_is_int(t) && t != G_TY_PTR) return 0;
    const unsigned w = g_ty_bits(t, x->m->ptr_bits);
    return w > 64 ? 0 : w == 64 ? UINT64_MAX : (UINT64_C(1) << w) - 1;
}

static const g_nodeinfo *made_by(const od *x, uint32_t v) {
    const g_valinfo *vi = g_mod_val(x->m, (g_val){v});
    return vi->def == G_VD_RESULT ? node(x->m, vi->at) : nullptr;
}

static bool number(const od *x, uint32_t v, uint64_t *k) {
    const g_nodeinfo *ni = made_by(x, v);
    if (!ni || ni->op != G_CONST || most(x, v) == 0) return false;
    *k = g_mod_const(x->m, ni->aux)->lo & most(x, v);
    return true;
}

static g_err note(od *x, undo_kind kind, uint32_t a, uint32_t b, uint64_t old) {
    const undo u = {old, a, b, (uint8_t)kind};
    return g_vec_push(&x->log, &x->a, &u, nullptr);
}

static void back_to(od *x, uint32_t len) {
    while (x->log.len > len) {
        const undo *u = g_vec_at(&x->log, --x->log.len);
        switch ((undo_kind)u->kind) {
        case U_EDGE:
            x->out[u->a] = ((edge *)g_vec_at(&x->edges, x->edges.len - 2))->next;
            x->in[u->b] = ((edge *)g_vec_at(&x->edges, x->edges.len - 1))->next;
            x->edges.len -= 2;
            break;
        case U_LO: x->lo[u->a] = u->old; break;
        case U_HI: x->hi[u->a] = u->old; break;
        case U_SEEN: x->seen[u->a] = false; break;
        case U_EXACT: x->exact[u->a] = false; break;
        case U_SUM: x->sums[u->a] = ((sum *)g_vec_at(&x->sumv, --x->sumv.len))->next; break;
        }
    }
}

/* From here on a <= b + w. */
static g_err at_most(od *x, uint32_t a, uint32_t b, int64_t w) {
    const edge o = {b, x->out[a], w}, i = {a, x->in[b], w};
    g_err e;
    if ((e = g_vec_push(&x->edges, &x->a, &o, &x->out[a])) != G_OK) return e;
    if ((e = g_vec_push(&x->edges, &x->a, &i, &x->in[b])) != G_OK) return e;
    return note(x, U_EDGE, a, b, 0);
}

static g_err bounds(od *x, uint32_t v, uint64_t lo, uint64_t hi) {
    g_err e = G_OK;
    if (lo > x->lo[v]) {
        e = note(x, U_LO, v, 0, x->lo[v]);
        x->lo[v] = lo;
    }
    if (e == G_OK && hi < x->hi[v]) {
        e = note(x, U_HI, v, 0, x->hi[v]);
        x->hi[v] = hi;
    }
    return e;
}

/* n + d, no lower than 0 and no higher than the largest number. */
static uint64_t moved(uint64_t n, int64_t d) {
    if (d >= 0) return n > UINT64_MAX - (uint64_t)d ? UINT64_MAX : n + (uint64_t)d;
    const uint64_t down = 0 - (uint64_t)d;
    return n < down ? 0 : n - down;
}

/* The best that is known of v by going along the edges: up, the least number v is at most; else the largest it
 * is at least. When `goal` is met on the way up at a distance of at most w, *met is set. */
static uint64_t reach(od *x, uint32_t v, bool up, uint32_t goal, int64_t w, bool *met) {
    uint32_t todo[STEPS], n = 0;
    uint64_t best = up ? x->hi[v] : x->lo[v];
    x->question++;
    x->mark[v] = x->question;
    x->far[v] = 0;
    todo[n++] = v;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t at = todo[k];
        const int64_t d = x->far[at];
        const uint64_t here = up ? moved(x->hi[at], d) : d == INT64_MIN ? 0 : moved(x->lo[at], -d);
        if (up ? here < best : here > best) best = here;
        for (uint32_t i = up ? x->out[at] : x->in[at]; i != G_NONE;) {
            const edge *g = g_vec_at(&x->edges, i);
            const uint32_t to = g->to;
            i = g->next;
            if ((g->w > 0 && d > INT64_MAX - g->w) || (g->w < 0 && d < INT64_MIN - g->w)) continue;
            const int64_t far = d + g->w;
            if (x->mark[to] == x->question && x->far[to] <= far) continue;
            x->mark[to] = x->question;
            x->far[to] = far;
            if (met && to == goal && far <= w) {
                *met = true;
                return best;
            }
            if (n < STEPS) todo[n++] = to; /* again, when it was there from farther off */
        }
    }
    return best;
}

static uint64_t highest(od *x, uint32_t v) { return reach(x, v, true, G_NONE, 0, nullptr); }
static uint64_t lowest(od *x, uint32_t v) { return reach(x, v, false, G_NONE, 0, nullptr); }

/* Whether a <= b + w is known. */
static bool known(od *x, uint32_t a, uint32_t b, int64_t w) {
    if (a == b && w >= 0) return true;
    bool met = false;
    const uint64_t hi = reach(x, a, true, b, w, &met);
    if (met) return true;
    const uint64_t lo = lowest(x, b);
    return w >= 0 ? hi <= lo || hi - lo <= (uint64_t)w : lo >= hi && lo - hi >= 0 - (uint64_t)w;
}

/* What an add or a sub gives, where it is known not to go round; `sure`: it was asked and did not. */
static g_err exactly(od *x, uint32_t n, bool sure) {
    const g_nodeinfo *ni = node(x->m, n);
    uint32_t a = g_mod_arg(x->m, ni, 0), b = g_mod_arg(x->m, ni, 1), r = ni->res;
    const uint64_t top = most(x, r);
    bool down = ni->op == G_SUB || ni->op == G_SUBO_U;
    uint64_t k;
    g_err e;
    if (top == 0 || x->exact[r]) return G_OK;
    if (!down && number(x, a, &k)) a = b, b = g_mod_arg(x->m, ni, 0);
    if (number(x, b, &k)) {
        if (!down && !sure && k > top / 2) down = true, k = top - k + 1; /* x + -1 */
        if (k > INT64_MAX) return G_OK;
        if (!sure && (down ? lowest(x, a) < k : highest(x, a) > top - k)) return G_OK;
        const int64_t w = down ? -(int64_t)k : (int64_t)k;
        if ((e = at_most(x, r, a, w)) != G_OK || (e = at_most(x, a, r, -w)) != G_OK) return e;
    } else if (down) {
        if (!sure && !known(x, b, a, 0)) return G_OK;
        const uint64_t hb = highest(x, b);
        if ((e = at_most(x, r, a, 0)) != G_OK) return e;
        if (hb <= INT64_MAX && (e = at_most(x, a, r, (int64_t)hb)) != G_OK) return e;
    } else {
        const uint64_t ha = highest(x, a), hb = highest(x, b);
        if (!sure && (ha > top || hb > top - ha)) return G_OK;
        if ((e = at_most(x, a, r, 0)) != G_OK || (e = at_most(x, b, r, 0)) != G_OK) return e;
        if (hb <= INT64_MAX && (e = at_most(x, r, a, (int64_t)hb)) != G_OK) return e;
        if (ha <= INT64_MAX && (e = at_most(x, r, b, (int64_t)ha)) != G_OK) return e;
    }
    x->exact[r] = true;
    return note(x, U_EXACT, r, 0, 0);
}

/* Something new is known of v: the sums made of it before may be exact now. */
static g_err again(od *x, uint32_t v) {
    g_err e = G_OK;
    for (uint32_t i = x->sums[v]; i != G_NONE && e == G_OK; i = ((sum *)g_vec_at(&x->sumv, i))->next)
        e = exactly(x, ((sum *)g_vec_at(&x->sumv, i))->node, false);
    return e;
}

static g_err below(od *x, uint32_t a, uint32_t b, int64_t w) {
    g_err e = at_most(x, a, b, w);
    if (e == G_OK) e = again(x, a);
    return e == G_OK ? again(x, b) : e;
}

/* The comparison as one of unsigned numbers; false when it is not one here. */
static bool unsigned_here(od *x, const g_nodeinfo *ni, g_icmp *pred) {
    const uint32_t a = g_mod_arg(x->m, ni, 0), b = g_mod_arg(x->m, ni, 1);
    const uint64_t top = most(x, a);
    if (top == 0) return false;
    *pred = (g_icmp)ni->sub;
    switch (*pred) {
    case G_ICMP_SLT: *pred = G_ICMP_ULT; break;
    case G_ICMP_SLE: *pred = G_ICMP_ULE; break;
    case G_ICMP_SGT: *pred = G_ICMP_UGT; break;
    case G_ICMP_SGE: *pred = G_ICMP_UGE; break;
    default: return true;
    }
    return highest(x, a) <= top / 2 && highest(x, b) <= top / 2;
}

/* d is k from here on, a number: if it is a - b and that did not go round, a and b are k apart. */
static g_err apart_by(od *x, uint32_t d, uint32_t k) {
    const g_nodeinfo *ni = made_by(x, d);
    uint64_t by;
    if (!ni || (ni->op != G_SUB && ni->op != G_SUBO_U) || !x->exact[d] || !number(x, k, &by) || by > INT64_MAX) return G_OK;
    const uint32_t a = g_mod_arg(x->m, ni, 0), b = g_mod_arg(x->m, ni, 1);
    const g_err e = below(x, b, a, -(int64_t)by);
    return e == G_OK ? below(x, a, b, (int64_t)by) : e;
}

/* The i1 c is `is` from here on. */
static g_err learn(od *x, uint32_t c, bool is, unsigned depth) {
    const g_nodeinfo *ni = made_by(x, c);
    if (!ni || depth == DEEP) return G_OK;
    const uint32_t a = ni->nargs > 0 ? g_mod_arg(x->m, ni, 0) : G_NONE, b = ni->nargs > 1 ? g_mod_arg(x->m, ni, 1) : G_NONE;
    g_err e;
    if ((ni->op == G_OR && !is) || (ni->op == G_AND && is)) {
        e = learn(x, a, is, depth + 1);
        return e == G_OK ? learn(x, b, is, depth + 1) : e;
    }
    if ((ni->op == G_ADDO_U || ni->op == G_SUBO_U) && !is && c != ni->res)
        return exactly(x, g_mod_val(x->m, (g_val){c})->at, true);
    g_icmp p;
    if (ni->op != G_ICMP || !unsigned_here(x, ni, &p)) return G_OK;
    if (p == (is ? G_ICMP_EQ : G_ICMP_NE)) {
        if ((e = below(x, a, b, 0)) != G_OK || (e = below(x, b, a, 0)) != G_OK) return e;
        return (e = apart_by(x, a, b)) == G_OK ? apart_by(x, b, a) : e;
    }
    if (p == G_ICMP_EQ || p == G_ICMP_NE) { /* another one, and on one side of it: past it */
        if (known(x, a, b, 0)) return below(x, a, b, -1);
        return known(x, b, a, 0) ? below(x, b, a, -1) : G_OK;
    }
    switch (p) {
    case G_ICMP_ULT: return is ? below(x, a, b, -1) : below(x, b, a, 0);
    case G_ICMP_ULE: return is ? below(x, a, b, 0) : below(x, b, a, -1);
    case G_ICMP_UGT: return is ? below(x, b, a, -1) : below(x, a, b, 0);
    case G_ICMP_UGE: return is ? below(x, b, a, 0) : below(x, a, b, -1);
    default: return G_OK;
    }
}

/* Whether the i1 c is known to be 0. */
static bool is_false(od *x, uint32_t c, unsigned depth) {
    if (x->hi[c] == 0) return true;
    const g_nodeinfo *ni = made_by(x, c);
    if (!ni || depth == DEEP || ni->nargs < 2) return false;
    const uint32_t a = g_mod_arg(x->m, ni, 0), b = g_mod_arg(x->m, ni, 1);
    const uint64_t top = most(x, a);
    g_icmp p;
    switch ((g_op)ni->op) {
    case G_OR: return is_false(x, a, depth + 1) && is_false(x, b, depth + 1);
    case G_AND: return is_false(x, a, depth + 1) || is_false(x, b, depth + 1);
    case G_ADDO_U: {
        if (c == ni->res || top == 0) return false;
        const uint64_t ha = highest(x, a);
        return ha <= top && highest(x, b) <= top - ha;
    }
    case G_SUBO_U: return c != ni->res && top != 0 && known(x, b, a, 0);
    case G_MULO_U: {
        if (c == ni->res || top == 0) return false;
        const uint64_t ha = highest(x, a);
        return ha == 0 || highest(x, b) <= top / ha;
    }
    case G_ICMP: break;
    default: return false;
    }
    if (!unsigned_here(x, ni, &p)) return false;
    switch (p) {
    case G_ICMP_EQ: return known(x, a, b, -1) || known(x, b, a, -1);
    case G_ICMP_NE: return known(x, a, b, 0) && known(x, b, a, 0);
    case G_ICMP_ULT: return known(x, b, a, 0);
    case G_ICMP_ULE: return known(x, b, a, -1);
    case G_ICMP_UGT: return known(x, a, b, 0);
    case G_ICMP_UGE: return known(x, a, b, -1);
    default: return false;
    }
}

/* ---- guesses ------------------------------------------------------------------------------ */

/* The guesses of v, a parameter or a region's result about to be made: below each value of its type that is
 * there already and that one of the comparisons [from, to) holds against something that is not. */
static g_err guess_of(od *x, uint32_t v, uint32_t from, uint32_t to) {
    if (x->asked[v]) return G_OK;
    x->asked[v] = true;
    const g_ty t = type(x, v);
    if (t != G_TY_I64 && t != G_TY_I32) return G_OK;
    uint32_t n = 0;
    for (uint32_t i = from; i < to && n < TOPS; i++) {
        const pair p = *(pair *)g_vec_at(&x->cmps, i);
        for (uint32_t side = 0; side < 2 && n < TOPS; side++) {
            const uint32_t top = side ? p.b : p.a, other = side ? p.a : p.b;
            if (!x->seen[top] || type(x, top) != t || (x->seen[other] && x->guesses[other] == G_NONE)) continue;
            uint32_t g = x->guesses[v];
            while (g != G_NONE && ((guess *)g_vec_at(&x->all, g))->top != top) g = ((guess *)g_vec_at(&x->all, g))->next;
            if (g != G_NONE) continue;
            const guess one = {top, x->guesses[v], -1, false};
            g_err e = g_vec_push(&x->all, &x->a, &one, &x->guesses[v]);
            if (e != G_OK) return e;
            n++;
        }
    }
    return G_OK;
}

/* v is given `by`: which guesses of v does that bear out? */
static void ask(od *x, uint32_t v, uint32_t by) {
    for (uint32_t i = x->guesses[v]; i != G_NONE;) {
        guess *g = g_vec_at(&x->all, i);
        i = g->next;
        if (g->dead || known(x, by, g->top, g->w)) continue;
        x->changed = true;
        if (g->w < 0 && known(x, by, g->top, 0)) g->w = 0;
        else g->dead = true;
    }
}

/* v is there from here on: any value of its type its guesses allow. */
static g_err appear(od *x, uint32_t v) {
    x->seen[v] = true;
    x->lo[v] = 0;
    x->hi[v] = most(x, v) ? most(x, v) : UINT64_MAX;
    g_err e = note(x, U_SEEN, v, 0, 0);
    for (uint32_t i = x->guesses[v]; i != G_NONE && e == G_OK; i = ((guess *)g_vec_at(&x->all, i))->next) {
        const guess g = *(guess *)g_vec_at(&x->all, i);
        if (!g.dead) e = at_most(x, v, g.top, g.w);
    }
    return e;
}

/* ---- the walk ----------------------------------------------------------------------------- */

/* Whether control can come out behind the node holding region r, `depth` nodes up from r's own. */
static bool comes_back(const g_mod *m, uint32_t r, uint32_t depth) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_EXIT && ni->aux == depth) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (comes_back(m, ni->sub_rgn + k, depth + 1)) return true;
    }
    return false;
}

/* What the operation of n says of its result. */
static g_err made(od *x, uint32_t n) {
    const g_nodeinfo *ni = node(x->m, n);
    const uint32_t r = ni->res;
    uint64_t k;
    g_err e = G_OK;
    if (ni->nres == 0 || most(x, r) == 0) return G_OK;
    if (number(x, r, &k)) return bounds(x, r, k, k);
    if (ni->nargs == 0) return G_OK;
    const uint32_t a = g_mod_arg(x->m, ni, 0), b = ni->nargs > 1 ? g_mod_arg(x->m, ni, 1) : G_NONE;
    if (most(x, a) == 0) return G_OK;
    switch ((g_op)ni->op) {
    case G_ADD: case G_SUB:
        for (uint32_t i = 0; i < 2 && e == G_OK; i++) {
            const uint32_t v = i ? b : a;
            const sum s = {n, x->sums[v]};
            if ((e = g_vec_push(&x->sumv, &x->a, &s, &x->sums[v])) == G_OK) e = note(x, U_SUM, v, 0, 0);
        }
        return e == G_OK ? exactly(x, n, false) : e;
    case G_AND:
        e = at_most(x, r, a, 0);
        return e == G_OK ? at_most(x, r, b, 0) : e;
    case G_OR:
        e = at_most(x, a, r, 0);
        return e == G_OK ? at_most(x, b, r, 0) : e;
    case G_DIV_U: return at_most(x, r, a, 0);
    case G_REM_U: { /* by 0 it traps, or the front end has ruled it out */
        const pair p = {n, known(x, a, b, -1) ? LEFT_SAME : LEFT_BUT_END};
        if (p.b == LEFT_SAME || (known(x, a, b, 0) && ((ni->flags & G_NF_NT) || lowest(x, b) > 0)))
            if ((e = g_vec_push(&x->gone, &x->a, &p, nullptr)) != G_OK) return e;
        e = at_most(x, r, a, 0);
        return e == G_OK ? at_most(x, r, b, -1) : e;
    }
    case G_SELECT: { /* what is written for such a remainder: a == b ? 0 : c, c the same as a */
        const g_nodeinfo *q = made_by(x, a);
        const uint32_t c = g_mod_arg(x->m, ni, 2);
        if (!q || q->op != G_ICMP || q->sub != G_ICMP_EQ || !number(x, b, &k) || k != 0 || g_mod_arg(x->m, q, 0) != c) return G_OK;
        const uint32_t end = g_mod_arg(x->m, q, 1);
        e = at_most(x, r, c, 0);
        return e == G_OK && known(x, c, end, 0) && lowest(x, end) > 0 ? at_most(x, r, end, -1) : e;
    }
    case G_SHR_U:
        e = at_most(x, r, a, 0);
        return e == G_OK && number(x, b, &k) && k < 64 ? bounds(x, r, 0, most(x, r) >> k) : e;
    case G_TRUNC:
        if (highest(x, a) > most(x, r)) return G_OK;
        [[fallthrough]];
    case G_ZEXT:
        e = at_most(x, r, a, 0);
        return e == G_OK ? at_most(x, a, r, 0) : e;
    default: return G_OK;
    }
}

/* Region r; `from`, `to`: the comparisons of the loop it lies in, or of the function. */
static g_err walk(od *x, uint32_t r, uint32_t from, uint32_t to) {
    const uint32_t floor = x->log.len;
    g_err e = G_OK;
    for (uint32_t n = g_mod_rgn(x->m, (g_region){r})->first; n != G_NONE && e == G_OK; n = node(x->m, n)->next) {
        const g_nodeinfo *ni = node(x->m, n);
        const uint32_t given = g_pass_given_to(x->m, n);
        if (x->telling) x->visit(x->ctx, x, n);
        if (ni->op == G_EXIT || ni->op == G_NEXT) {
            for (uint32_t k = 0; given != G_NONE && k < ni->nargs; k++) ask(x, given + k, g_mod_arg(x->m, ni, k));
            continue;
        }
        if (ni->op == G_TRAPIF) {
            const uint32_t c = g_mod_arg(x->m, ni, 0);
            const pair p = {n, GOES};
            if (is_false(x, c, 0) && (e = g_vec_push(&x->gone, &x->a, &p, nullptr)) != G_OK) break;
            e = learn(x, c, false, 0);
            continue;
        }
        if (ni->op == G_FACT) {
            const g_factinfo *f = g_vec_at(&x->m->facts, ni->aux);
            const uint32_t v = g_mod_arg(x->m, ni, 0);
            const uint64_t lo = f->lo & most(x, v), hi = f->hi & most(x, v);
            if (most(x, v) && lo <= hi && (e = bounds(x, v, lo, hi)) == G_OK) e = again(x, v);
            continue;
        }
        for (uint32_t k = 0; ni->nsub && k < ni->nres && e == G_OK; k++) e = guess_of(x, ni->res + k, from, to);
        if (e != G_OK) break;
        if (ni->op == G_LOOP) {
            const g_regioninfo *body = g_mod_rgn(x->m, (g_region){ni->sub_rgn});
            const uint32_t was = x->log.len;
            for (uint32_t k = 0; k < body->nparams && e == G_OK; k++) e = guess_of(x, body->params + k, x->first_cmp[n], x->last_cmp[n]);
            for (uint32_t k = 0; k < body->nparams; k++) ask(x, body->params + k, g_mod_arg(x->m, ni, k));
            for (uint32_t k = 0; k < body->nparams && e == G_OK; k++) e = appear(x, body->params + k);
            if (e == G_OK) e = walk(x, ni->sub_rgn, x->first_cmp[n], x->last_cmp[n]);
            back_to(x, was);
        } else if (ni->op == G_IF) {
            const uint32_t c = g_mod_arg(x->m, ni, 0);
            for (uint32_t k = 0; k < 2 && e == G_OK; k++) {
                const uint32_t was = x->log.len;
                if ((e = learn(x, c, k == 0, 0)) == G_OK) e = walk(x, ni->sub_rgn + k, from, to);
                back_to(x, was);
            }
            const bool back = comes_back(x->m, ni->sub_rgn, 0);
            if (e == G_OK && back != comes_back(x->m, ni->sub_rgn + 1, 0)) e = learn(x, c, back, 0);
        } else {
            for (uint32_t k = 0; k < ni->nsub && e == G_OK; k++) e = walk(x, ni->sub_rgn + k, from, to);
        }
        for (uint32_t k = 0; k < ni->nres && e == G_OK; k++) e = appear(x, ni->res + k);
        if (e == G_OK && ni->nsub == 0) e = made(x, n);
    }
    back_to(x, floor);
    return e;
}

/* The comparisons of region r onto x->cmps, and which of them lie in each loop. *checks: how many nodes it has
 * that may go. A remainder is compared with what it is of. */
static g_err compare(od *x, uint32_t r, uint32_t *checks) {
    g_err e = G_OK;
    for (uint32_t n = g_mod_rgn(x->m, (g_region){r})->first; n != G_NONE && e == G_OK; n = node(x->m, n)->next) {
        const g_nodeinfo *ni = node(x->m, n);
        *checks += ni->op == G_TRAPIF || ni->op == G_REM_U;
        if (ni->op == G_ICMP || ni->op == G_REM_U) {
            const pair p = {ni->op == G_ICMP ? g_mod_arg(x->m, ni, 0) : ni->res, g_mod_arg(x->m, ni, 1)};
            e = g_vec_push(&x->cmps, &x->a, &p, nullptr);
        }
        x->first_cmp[n] = x->cmps.len;
        for (uint32_t k = 0; k < ni->nsub && e == G_OK; k++) e = compare(x, ni->sub_rgn + k, checks);
        x->last_cmp[n] = x->cmps.len;
    }
    return e;
}

/* Finds the checks of function sym that cannot fire and the divisions not needed: they are x->gone then. */
static g_err find(od *x, uint32_t sym) {
    const uint32_t body = g_mod_sym(x->m, (g_sym){sym})->body;
    const g_regioninfo *top = g_mod_rgn(x->m, (g_region){body});
    uint32_t checks = 0;
    x->cmps.len = x->all.len = x->gone.len = 0;
    g_err e = compare(x, body, &checks);
    if (e != G_OK || (checks == 0 && !x->visit)) return e;
    x->telling = false;
    for (uint32_t round = 1;; round++) {
        x->changed = false;
        x->gone.len = 0;
        for (uint32_t k = 0; k < top->nparams && e == G_OK; k++) e = appear(x, top->params + k);
        if (e == G_OK) e = walk(x, body, 0, x->cmps.len);
        back_to(x, 0);
        if (e != G_OK || (!x->changed && (!x->visit || x->telling))) return e;
        if (!x->changed) x->telling = true;
        if (round == ROUNDS)
            for (uint32_t i = 0; i < x->all.len; i++) ((guess *)g_vec_at(&x->all, i))->dead = true;
    }
}

static g_err drop_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    const fate f = ((const od *)ctx)->drop[n];
    if (f == STAYS) return G_OK;
    const g_nodeinfo *ni = node(src, n);
    *handled = true;
    vmap[ni->res] = vmap[g_mod_arg(src, ni, f == GOES)]; /* the state goes through; or x */
    if (f != GOES && ni->nres > 1) vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 2)];
    if (f != LEFT_BUT_END) return G_OK;
    const g_ty ty = (g_ty)g_mod_val(src, (g_val){ni->res})->ty, bit = G_TY_I1;
    g_val a[3] = {vmap[g_mod_arg(src, ni, 0)], vmap[g_mod_arg(src, ni, 1)]};
    g_node out;
    g_err e = g_b_op(b, G_ICMP, G_ICMP_EQ, 0, a, 2, &bit, 1, 0, &out);
    if (e != G_OK) return e;
    a[2] = a[0];
    a[0] = g_node_result(dst, out, 0);
    if ((e = g_b_iconst(b, ty, 0, 0, &a[1])) != G_OK || (e = g_b_op(b, G_SELECT, 0, 0, a, 3, &ty, 1, 0, &out)) != G_OK) return e;
    vmap[ni->res] = g_node_result(dst, out, 0);
    return G_OK;
}

static g_err order_func(od *x, g_mod *dst, uint32_t sym, bool *any) {
    g_err e = find(x, sym);
    for (uint32_t i = 0; i < x->gone.len && e == G_OK; i++) {
        const pair p = *(pair *)g_vec_at(&x->gone, i);
        const g_nodeinfo *ni = node(x->m, p.a);
        const g_dropinfo d = {.sym = sym, .trap = ni->aux, .loc = ni->loc, .by_loc = G_NONE, .why = G_DROP_ORDER};
        x->drop[p.a] = (uint8_t)p.b;
        *any = true;
        if (p.b == GOES) e = g_mod_drop(dst, &d);
    }
    return e == G_OK ? g_pass_rewrite_func(x->m, dst, sym, x->gone.len ? drop_cb : nullptr, x) : e;
}

static g_err start(od *x, const g_mod *m) {
    *x = (od){.m = m};
    g_arena_init(&x->a, 0);
    g_vec_init(&x->edges, sizeof(edge), alignof(edge));
    g_vec_init(&x->all, sizeof(guess), alignof(guess));
    g_vec_init(&x->sumv, sizeof(sum), alignof(sum));
    g_vec_init(&x->log, sizeof(undo), alignof(undo));
    g_vec_init(&x->cmps, sizeof(pair), alignof(pair));
    g_vec_init(&x->gone, sizeof(pair), alignof(pair));
    const size_t nv = (size_t)m->vals.len + 1, nn = (size_t)m->nodes.len + 1;
    const struct { void *to; size_t n, size; int fill; } of[] = {
        {&x->out, nv, sizeof(uint32_t), 0xff}, {&x->in, nv, sizeof(uint32_t), 0xff}, {&x->sums, nv, sizeof(uint32_t), 0xff},
        {&x->guesses, nv, sizeof(uint32_t), 0xff}, {&x->mark, nv, sizeof(uint32_t), 0}, {&x->lo, nv, sizeof(uint64_t), 0},
        {&x->hi, nv, sizeof(uint64_t), 0xff}, {&x->far, nv, sizeof(int64_t), 0}, {&x->seen, nv, sizeof(bool), 0},
        {&x->exact, nv, sizeof(bool), 0}, {&x->asked, nv, sizeof(bool), 0}, {&x->first_cmp, nn, sizeof(uint32_t), 0},
        {&x->last_cmp, nn, sizeof(uint32_t), 0}, {&x->drop, nn, sizeof(bool), 0},
    };
    g_err e = G_OK;
    for (size_t i = 0; i < sizeof of / sizeof of[0] && e == G_OK; i++) {
        void *p;
        if ((e = g_arena_alloc(&x->a, of[i].n * of[i].size, alignof(uint64_t), &p)) != G_OK) break;
        memset(p, of[i].fill, of[i].n * of[i].size);
        memcpy(of[i].to, &p, sizeof p);
    }
    return e;
}

bool g_orders_known(g_orders *x, uint32_t a, uint32_t b, int64_t w) {
    return x->seen[a] && x->seen[b] && most(x, a) && most(x, b) && known(x, a, b, w);
}

uint64_t g_orders_least(g_orders *x, uint32_t v) { return x->seen[v] && most(x, v) ? lowest(x, v) : 0; }

g_err g_orders_tell(const g_mod *m, const bool *which, g_orders_visit visit, void *ctx) {
    od x;
    g_err e = start(&x, m);
    x.visit = visit;
    x.ctx = ctx;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (which[s]) e = find(&x, s);
    g_arena_free(&x.a);
    return e;
}

g_err g_pass_order(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    od x;
    g_err e = start(&x, m);
    g_mod dst;
    if (e != G_OK || (e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    bool any = false;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = order_func(&x, &dst, s, &any);
    if (e != G_OK || !any) {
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
