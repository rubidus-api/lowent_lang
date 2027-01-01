/* g_pass_lanes.c - what a loop does to rows of numbers is done 16 bytes at a time.
 *
 *     loop (%i = 0, $l = $s) {                  %m = how many rounds are sure to go round, 0 when rows overlap
 *       if %i >= %n { exit }                    %j, $f = if %m >= 16 { 16 rounds at a time, up to %m & -16 }
 *       trapif %i >= %len                  ->                    else { 0, $s }
 *       d[%i] = a[%i] ^ b[%i]                   loop (%i = %j, $l = $f) { as before }
 *       next %i + 1
 *     }
 *
 * The loop stays as it was and goes on where the rounds before it stopped, so the last few rounds, the round
 * that leaves or traps, and what is left in every value are its own. The rounds taken before it are ones in
 * which every condition on the way to `next` is known to come out the same: each compares a value that grows or
 * falls by one a round with one that does not change, which gives a number of rounds, and %m is the least.
 * Taking 16 bytes of rounds at once is right when no round reads or writes what another one writes: each place
 * moves by its own width a round, and the rows are asked to lie apart, unless they are the same row or of
 * classes stated disjoint. A row copied into another becomes a memcpy.
 *
 * Only a loop that begins at the constant 0 and holds no other loop, so what this pass has written is not taken
 * up again; none that is known to go round for less than 16 bytes.
 *
 * A second pass, "seek" (at the end of the file), looks for a byte 16 at a time, where `readable` allows it.
 */
#include "g_pass.h"

#include <string.h>

enum { NAMES = 32, CONDS = 16, ROWS = 6, TURNS = 10, TRIES = 64, PARAMS = 8, DEEP = 12, LANES = 24 };

typedef struct {
    uint32_t v;
    bool want;
} cond;

typedef struct {
    uint32_t at, v; /* the place; what is read from it or written to it */
    bool puts;
    uint8_t cls;
} row;

typedef enum { P_OTHER, P_STATE, P_SAME, P_COUNTS, P_GATHERS } p_kind;

typedef struct {
    p_kind kind;
    uint64_t step;  /* P_COUNTS: added each round */
    g_op op;        /* P_GATHERS: the value so far with `with`, by this */
    uint32_t with;
} param;

typedef struct {
    const g_mod *m;
    g_classmap classes;
    uint32_t loop, params, nparams;
    uint32_t ends;                   /* the exit or next the way came to */
    uint32_t nnames;
    struct { uint32_t v, is; } names[NAMES]; /* what the blocks gone through gave */
    bool turn[TURNS];                /* the arms taken, one if after another */
    unsigned nturns, used;
    cond conds[CONDS];
    unsigned nconds;
    row rows[ROWS];
    unsigned nrows;
    param p[PARAMS];
    unsigned bytes;                  /* of one number */
    bool copies;                     /* one row into another, and nothing else */
    bool own_memcpy;                 /* the module defines it: it is not called */
    /* while writing */
    g_mod *dst;
    g_b *b;
    const g_val *vmap;
    g_err err;
    g_ty word, lanes;
    g_val off;                       /* bytes done, in the loop of lanes */
    struct { uint32_t v; g_val is; } made[LANES];
    unsigned nmade;
    g_val begin[PARAMS];
    bool begun;
} la;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static const g_regioninfo *rgn(const g_mod *m, uint32_t r) { return g_mod_rgn(m, (g_region){r}); }
static g_ty type_of(const la *x, uint32_t v) { return (g_ty)g_mod_val(x->m, (g_val){v})->ty; }
static unsigned bits_of(const la *x, uint32_t v) { return g_ty_bits(type_of(x, v), x->m->ptr_bits); }
static uint32_t begins(const la *x, uint32_t k) { return g_mod_arg(x->m, node(x->m, x->loop), k); }

static uint32_t of(const la *x, uint32_t v) {
    for (uint32_t k = x->nnames; k-- > 0;)
        if (x->names[k].v == v) v = x->names[k].is; /* it was given earlier than the block it came out of */
    return v;
}

/* The node that made v and which of its results v is; null for a parameter. */
static const g_nodeinfo *made(const la *x, uint32_t v, unsigned *which) {
    const g_valinfo *vi = g_mod_val(x->m, (g_val){v});
    if (vi->def != G_VD_RESULT) return nullptr;
    const g_nodeinfo *ni = node(x->m, vi->at);
    if (which) *which = v - ni->res;
    return ni;
}

/* Whether v is made before the loop. */
static bool before(const la *x, uint32_t v) {
    const g_valinfo *vi = g_mod_val(x->m, (g_val){v});
    const uint32_t r = vi->def == G_VD_RESULT ? node(x->m, vi->at)->rgn : vi->at;
    for (uint32_t at = node(x->m, x->loop)->rgn;;) {
        if (at == r) return true;
        const uint32_t up = rgn(x->m, at)->parent;
        if (up == G_NONE) return false;
        at = node(x->m, up)->rgn;
    }
}

static bool number(const la *x, uint32_t v, uint64_t *k) {
    const g_nodeinfo *ni = made(x, v, nullptr);
    if (!ni || ni->op != G_CONST || !g_ty_is_int(type_of(x, v)) || type_of(x, v) == G_TY_I128) return false;
    *k = g_mod_const(x->m, ni->aux)->lo;
    return true;
}

/* ---- the way round ---------------------------------------------------------------------------- */

/* Walks region r, by x->turn at each if. False: something stands in the way. */
static bool walk(la *x, uint32_t r) {
    for (uint32_t n = rgn(x->m, r)->first; n != G_NONE; n = node(x->m, n)->next) {
        const g_nodeinfo *ni = node(x->m, n);
        const g_op op = (g_op)ni->op;
        if (op == G_EXIT || op == G_NEXT) {
            x->ends = n;
            return true;
        }
        if (op == G_IF || op == G_TRAPIF) {
            bool yes = false;
            if (op == G_IF) {
                if (x->used == TURNS) return false;
                if (x->used == x->nturns) x->turn[x->nturns++] = true;
                yes = x->turn[x->used++];
            }
            if (x->nconds == CONDS) return false;
            x->conds[x->nconds++] = (cond){of(x, g_mod_arg(x->m, ni, 0)), yes};
            if (op == G_TRAPIF) continue;
            if (!walk(x, ni->sub_rgn + (yes ? 0 : 1))) return false;
        } else if (op == G_BLOCK) {
            if (!walk(x, ni->sub_rgn)) return false;
        } else if (op == G_LOAD || op == G_STORE) {
            if (ni->flags & G_NF_VOLATILE || x->nrows == ROWS) return false;
            x->rows[x->nrows++] = (row){of(x, g_mod_arg(x->m, ni, 0)), op == G_LOAD ? ni->res : of(x, g_mod_arg(x->m, ni, 1)), op == G_STORE, ni->sub};
            continue;
        } else {
            if (!g_op_is_said(op) && (ni->nsub || !(g_op_flags(op) & G_OPF_PURE))) return false;
            continue;
        }
        const uint32_t to = g_pass_given_to(x->m, x->ends);
        const g_nodeinfo *e = node(x->m, x->ends);
        uint32_t up = e->rgn;
        if (e->op == G_EXIT)
            for (uint32_t k = 0; k < e->aux; k++) up = node(x->m, rgn(x->m, up)->parent)->rgn;
        if (e->op == G_NEXT || rgn(x->m, up)->parent != n) return true; /* it goes further out */
        for (uint32_t k = 0; k < e->nargs; k++) {
            if (x->nnames == NAMES) return false;
            const uint32_t is = of(x, g_mod_arg(x->m, e, k));
            x->names[x->nnames].is = is;
            x->names[x->nnames++].v = to + k;
        }
    }
    return false;
}

/* The next way to try after the one walked; false when all were. */
static bool turn(la *x) {
    while (x->nturns && !x->turn[x->nturns - 1]) x->nturns--;
    if (!x->nturns) return false;
    x->turn[x->nturns - 1] = false;
    return true;
}

/* ---- what the values are ----------------------------------------------------------------------- */

/* The number of the loop's parameter v is, or -1. */
static int param_of(const la *x, uint32_t v) { return v >= x->params && v < x->params + x->nparams ? (int)(v - x->params) : -1; }

/* Those of the ones below that are made again before the loop, for its first round. */
static bool plain(g_op op) {
    switch (op) {
    case G_CONST: case G_ADD: case G_SUB: case G_MUL: case G_SHL: case G_AND: case G_OR: case G_XOR: case G_PTRADD:
    case G_ADDO_U: case G_SUBO_U: case G_MULO_U: case G_ICMP: case G_ZEXT: case G_TRUNC: return true;
    default: return false;
    }
}

/* By how much v grows each round, in 2^width. */
static bool grows(const la *x, uint32_t v, uint64_t *by, unsigned deep) {
    v = of(x, v);
    *by = 0;
    const int p = param_of(x, v);
    if (p >= 0) {
        *by = x->p[p].step;
        return x->p[p].kind == P_SAME || x->p[p].kind == P_COUNTS;
    }
    if (before(x, v)) return true;
    unsigned which = 0;
    const g_nodeinfo *ni = made(x, v, &which);
    if (!ni || !plain((g_op)ni->op) || deep == DEEP) return false;
    uint64_t k[2] = {0, 0}, c;
    for (uint32_t j = 0; j < ni->nargs && j < 2; j++)
        if (!grows(x, g_mod_arg(x->m, ni, j), &k[j], deep + 1)) return false;
    if (!k[0] && !k[1]) return true;
    if (bits_of(x, v) != x->m->ptr_bits || which) return false;
    switch (ni->op) {
    case G_ADD: case G_PTRADD: case G_ADDO_U: *by = k[0] + k[1]; return true;
    case G_SUB: case G_SUBO_U: *by = k[0] - k[1]; return true;
    case G_SHL: *by = k[0]; if (k[1] || !number(x, of(x, g_mod_arg(x->m, ni, 1)), &c) || c > 4) return false; *by <<= c; return true;
    case G_MUL: case G_MULO_U: if (k[1] || !number(x, of(x, g_mod_arg(x->m, ni, 1)), &c)) return false; *by = k[0] * c; return true;
    default: return false;
    }
}

static bool holds(g_icmp p, uint64_t a, uint64_t b) {
    const uint64_t top = 1ull << 63;
    if (p == G_ICMP_SLT || p == G_ICMP_SLE || p == G_ICMP_SGT || p == G_ICMP_SGE) a ^= top, b ^= top;
    switch (p) {
    case G_ICMP_EQ: return a == b;
    case G_ICMP_NE: return a != b;
    case G_ICMP_ULT: case G_ICMP_SLT: return a < b;
    case G_ICMP_ULE: case G_ICMP_SLE: return a <= b;
    case G_ICMP_UGT: case G_ICMP_SGT: return a > b;
    default: return a >= b;
    }
}

/* What v is in the first round, when that is a number known now. */
static bool first_number(const la *x, uint32_t v, uint64_t *k, unsigned deep) {
    v = of(x, v);
    const int p = param_of(x, v);
    if (p >= 0) v = begins(x, (uint32_t)p);
    if (number(x, v, k)) return true;
    unsigned which = 0;
    const g_nodeinfo *ni = made(x, v, &which);
    uint64_t a, b;
    if (!ni || which || ni->nargs != 2 || deep == DEEP || bits_of(x, g_mod_arg(x->m, ni, 0)) != 64 || type_of(x, v) == G_TY_PTR) return false;
    if (!first_number(x, g_mod_arg(x->m, ni, 0), &a, deep + 1) || !first_number(x, g_mod_arg(x->m, ni, 1), &b, deep + 1)) return false;
    switch (ni->op) {
    case G_ADD: case G_ADDO_U: *k = a + b; return true;
    case G_SUB: case G_SUBO_U: *k = a - b; return true;
    case G_MUL: case G_MULO_U: *k = a * b; return true;
    case G_ICMP: *k = holds((g_icmp)ni->sub, a, b); return true;
    default: return false;
    }
}

/* Whether p and q are one place, being made alike. */
static bool alike(const la *x, uint32_t p, uint32_t q, unsigned deep) {
    p = of(x, p);
    q = of(x, q);
    if (p == q) return true;
    unsigned i = 0, j = 0;
    const g_nodeinfo *a = made(x, p, &i), *b = made(x, q, &j);
    uint64_t k, l;
    if (!a || !b || a->op != b->op || i != j || deep == DEEP) return false;
    if (a->op == G_CONST) return number(x, p, &k) && number(x, q, &l) && k == l && type_of(x, p) == type_of(x, q);
    if (!plain((g_op)a->op) || a->op == G_ICMP || a->nargs != 2) return false;
    return alike(x, g_mod_arg(x->m, a, 0), g_mod_arg(x->m, b, 0), deep + 1) && alike(x, g_mod_arg(x->m, a, 1), g_mod_arg(x->m, b, 1), deep + 1);
}

/* What the sums that made place p began with. */
static uint32_t base_of(const la *x, uint32_t p) {
    for (;;) {
        p = of(x, p);
        const g_nodeinfo *ni = made(x, p, nullptr);
        if (!ni || ni->op != G_PTRADD) return p;
        p = g_mod_arg(x->m, ni, 0);
    }
}

/* The row the load that made v reads; ROWS when no load did. */
static unsigned read_by(const la *x, uint32_t v) {
    for (unsigned k = 0; k < x->nrows; k++)
        if (!x->rows[k].puts && x->rows[k].v == v) return k;
    return ROWS;
}

/* Whether the low bits of v, as many as a number of the rows has, can be made for a whole lane type at once:
 * from what was read, what does not change, and sums and bitwise operations, whose low bits ask for no others. */
static bool laned(const la *x, uint32_t v, unsigned deep) {
    v = of(x, v);
    if (read_by(x, v) != ROWS) return true;
    uint64_t by;
    if (!g_ty_is_int(type_of(x, v)) || bits_of(x, v) < 8 * x->bytes || type_of(x, v) == G_TY_I128 || deep == DEEP) return false;
    if (grows(x, v, &by, 0)) return by == 0;
    unsigned which = 0;
    const g_nodeinfo *ni = made(x, v, &which);
    if (!ni || which) return false;
    switch (ni->op) {
    case G_ZEXT: case G_SEXT: case G_TRUNC: return laned(x, g_mod_arg(x->m, ni, 0), deep + 1);
    case G_ADD: case G_SUB: case G_AND: case G_OR: case G_XOR:
        return laned(x, g_mod_arg(x->m, ni, 0), deep + 1) && laned(x, g_mod_arg(x->m, ni, 1), deep + 1);
    default: return false;
    }
}

/* ---- how many rounds a condition holds ---------------------------------------------------------- */

typedef struct {
    g_icmp ask;       /* of a and b in the first round: when it does not hold, none */
    uint32_t a, b;    /* a moves by one a round, b does not */
    bool falls;       /* a falls */
    enum { TO_B, TO_END } until; /* a comes to b, or to the last number of its type */
    bool past;        /* it holds in the round in which a is b as well */
    bool is_signed;
    uint64_t most;    /* b is not a value but this number (b G_NONE), or with `flip` b's bits turned */
    bool flip;
    bool still;       /* neither moves: a is a condition, and all rounds are as the first */
    bool want;        /* still: the answer it must have */
    uint32_t sum;     /* with flip: the sum that is not to pass 2^64 */
} rule;

static g_icmp turned(g_icmp p) { /* not p */
    switch (p) {
    case G_ICMP_EQ: return G_ICMP_NE;
    case G_ICMP_NE: return G_ICMP_EQ;
    case G_ICMP_ULT: return G_ICMP_UGE;
    case G_ICMP_ULE: return G_ICMP_UGT;
    case G_ICMP_UGT: return G_ICMP_ULE;
    case G_ICMP_UGE: return G_ICMP_ULT;
    case G_ICMP_SLT: return G_ICMP_SGE;
    case G_ICMP_SLE: return G_ICMP_SGT;
    case G_ICMP_SGT: return G_ICMP_SLE;
    default: return G_ICMP_SLT;
    }
}

static g_icmp swapped(g_icmp p) { /* p with its sides changed over */
    switch (p) {
    case G_ICMP_ULT: return G_ICMP_UGT;
    case G_ICMP_ULE: return G_ICMP_UGE;
    case G_ICMP_UGT: return G_ICMP_ULT;
    case G_ICMP_UGE: return G_ICMP_ULE;
    case G_ICMP_SLT: return G_ICMP_SGT;
    case G_ICMP_SLE: return G_ICMP_SGE;
    case G_ICMP_SGT: return G_ICMP_SLT;
    case G_ICMP_SGE: return G_ICMP_SLE;
    default: return p;
    }
}

/* a p b, of which one moves by one a round. */
static bool compared(const la *x, g_icmp p, uint32_t a, uint32_t b, rule *r) {
    uint64_t i, j;
    if (bits_of(x, a) != 64 || !grows(x, a, &i, 0) || !grows(x, b, &j, 0)) return false;
    if (i == 0) {
        const uint32_t t = a;
        a = b, b = t;
        i = j, j = 0;
        p = swapped(p);
    }
    if (j || (i != 1 && i != UINT64_MAX)) return false;
    *r = (rule){.ask = p, .a = a, .b = b, .falls = i != 1, .is_signed = p >= G_ICMP_SLT && p != G_ICMP_EQ && p != G_ICMP_NE};
    const bool less = p == G_ICMP_ULT || p == G_ICMP_ULE || p == G_ICMP_SLT || p == G_ICMP_SLE;
    r->past = p == G_ICMP_ULE || p == G_ICMP_UGE || p == G_ICMP_SLE || p == G_ICMP_SGE;
    if (p == G_ICMP_EQ) return false;
    r->until = p == G_ICMP_NE || less != r->falls ? TO_B : TO_END;
    return true;
}

/* For how many rounds c comes out as wanted, into r[*n]..; false when there is no saying. */
static bool lasts(const la *x, uint32_t c, bool want, rule *r, unsigned *n, unsigned deep) {
    c = of(x, c);
    if (*n == CONDS || deep == DEEP) return false;
    unsigned which = 0;
    const g_nodeinfo *ni = made(x, c, &which);
    uint64_t by, i, j, k;
    if (grows(x, c, &by, 0) && !by) {
        if (first_number(x, c, &k, 0)) return k == want; /* else no round is like this one */
        r[(*n)++] = (rule){.a = c, .still = true, .want = want};
        return true;
    }
    if (!ni) return false;
    if ((ni->op == G_OR && !want) || (ni->op == G_AND && want))
        return lasts(x, g_mod_arg(x->m, ni, 0), want, r, n, deep + 1) && lasts(x, g_mod_arg(x->m, ni, 1), want, r, n, deep + 1);
    if (ni->nargs != 2) return false;
    uint32_t a = of(x, g_mod_arg(x->m, ni, 0)), b = of(x, g_mod_arg(x->m, ni, 1));
    if (ni->op == G_ICMP) return compared(x, want ? (g_icmp)ni->sub : turned((g_icmp)ni->sub), a, b, &r[*n]) && ++*n;
    if (which != 1 || want) return false;
    if (ni->op == G_SUBO_U) return compared(x, G_ICMP_UGE, a, b, &r[*n]) && ++*n;
    if (bits_of(x, a) != 64 || !grows(x, a, &i, 0) || !grows(x, b, &j, 0)) return false;
    if (ni->op == G_ADDO_U) { /* a + b stays below 2^64: a <= ~b */
        if (i == 0) { const uint32_t t = a; a = b, b = t; i = j, j = 0; }
        if (i != 1 || j) return false;
        r[(*n)++] = (rule){.ask = G_ICMP_ULE, .a = a, .b = b, .flip = true, .sum = ni->res}; /* one fewer than there are: with b 0 they are 2^64 */
        return true;
    }
    if (ni->op != G_MULO_U || i != 1 || !number(x, b, &k) || !k) return false;
    r[(*n)++] = (rule){.ask = G_ICMP_ULE, .a = a, .b = G_NONE, .most = UINT64_MAX / k};
    return true;
}

/* ---- whether the loop is one ------------------------------------------------------------------- */

static bool sorts(la *x) {
    const g_nodeinfo *e = node(x->m, x->ends);
    bool from0 = false;
    for (uint32_t k = 0; k < x->nparams; k++) x->p[k] = (param){P_OTHER, 0, G_ADD, G_NONE};
    for (uint32_t k = 0; k < x->nparams; k++) {
        const uint32_t v = x->params + k, to = of(x, g_mod_arg(x->m, e, k));
        param *p = &x->p[k];
        uint64_t c;
        if (type_of(x, v) == G_TY_ST) { p->kind = P_STATE; continue; }
        if (to == v) { p->kind = P_SAME; continue; }
        unsigned which = 0;
        const g_nodeinfo *ni = made(x, to, &which);
        if (!ni || which || ni->nargs != 2) return false;
        const uint32_t a = of(x, g_mod_arg(x->m, ni, 0)), b = of(x, g_mod_arg(x->m, ni, 1));
        if ((ni->op == G_ADD || ni->op == G_ADDO_U || ni->op == G_SUB) && a == v && number(x, b, &c)) {
            if (type_of(x, v) == G_TY_PTR || bits_of(x, v) != 64) return false;
            p->kind = P_COUNTS;
            p->step = ni->op == G_SUB ? 0 - c : c;
            from0 |= p->step == 1 && number(x, begins(x, k), &c) && c == 0;
        } else if ((ni->op == G_ADD || ni->op == G_OR || ni->op == G_XOR || ni->op == G_AND) && (a == v) != (b == v)) {
            *p = (param){P_GATHERS, 0, (g_op)ni->op, a == v ? b : a};
        } else {
            return false;
        }
    }
    return from0;
}

static bool gathers(const la *x, uint32_t k) {
    const param *p = &x->p[k];
    const g_ty ty = type_of(x, x->params + k);
    if (!g_ty_is_int(ty) || ty == G_TY_I128 || ty == G_TY_I1 || !laned(x, p->with, 0)) return false;
    if (bits_of(x, x->params + k) == 8 * x->bytes) return p->op != G_ADD || x->bytes >= 4;
    /* wider than the numbers read: right only where the upper bits stay as they are */
    const g_nodeinfo *z = made(x, p->with, nullptr);
    return (p->op == G_OR || p->op == G_XOR) && z && z->op == G_ZEXT && bits_of(x, of(x, g_mod_arg(x->m, z, 0))) == 8 * x->bytes;
}

static bool fits(la *x, rule *r, unsigned *nr) {
    if (!sorts(x)) return false;
    x->bytes = 0;
    for (unsigned k = 0; k < x->nrows; k++) {
        const row *w = &x->rows[k];
        const g_ty ty = type_of(x, w->v);
        const unsigned bits = bits_of(x, w->v);
        uint64_t by;
        if ((!g_ty_is_int(ty) && ty != G_TY_F32 && ty != G_TY_F64) || (bits != 8 && bits != 16 && bits != 32 && bits != 64)) return false;
        if (x->bytes && x->bytes != bits / 8) return false;
        x->bytes = bits / 8;
        if (!grows(x, w->at, &by, 0) || by != x->bytes) return false;
    }
    if (!x->bytes) return false;
    unsigned puts = 0, gather = 0, apart = 0;
    for (unsigned k = 0; k < x->nrows; k++) {
        const row *w = &x->rows[k];
        if (!w->puts) continue;
        puts++;
        if (!laned(x, w->v, 0)) return false;
        for (unsigned j = 0; j < x->nrows; j++) {
            if (j == k || (x->rows[j].puts && j < k) || alike(x, w->at, x->rows[j].at, 0)) continue;
            if (base_of(x, w->at) == base_of(x, x->rows[j].at)) return false; /* a[i] = a[i + 1]: they overlap */
            apart++;
        }
    }
    for (uint32_t k = 0; k < x->nparams; k++)
        if (x->p[k].kind == P_GATHERS) {
            if (!gathers(x, k)) return false;
            gather++;
        }
    if ((!puts && !gather) || apart > 4) return false;
    *nr = 0;
    for (unsigned k = 0; k < x->nconds; k++)
        if (!lasts(x, x->conds[k].v, x->conds[k].want, r, nr, 0)) return false;
    /* a sum from 0 on that stays below a number does not pass 2^64 */
    for (unsigned k = 0, all = *nr; k < all; k++) {
        uint64_t a;
        bool known = false;
        for (unsigned j = 0; r[k].flip && !known && j < all; j++)
            known = !r[j].still && !r[j].flip && r[j].ask == G_ICMP_ULT && !r[j].falls && of(x, r[j].a) == r[k].sum &&
                    first_number(x, r[k].a, &a, 0) && a == 0;
        if (known) r[k].want = r[k].still = true, r[k].a = G_NONE;
    }
    unsigned kept = 0;
    for (unsigned k = 0; k < *nr; k++)
        if (!r[k].still || r[k].a != G_NONE) r[kept++] = r[k];
    *nr = kept;
    bool ends = false;
    for (unsigned k = 0; k < *nr; k++) {
        uint64_t a, b;
        if (r[k].still) continue;
        if (r[k].until == TO_B && r[k].b != G_NONE && !r[k].flip && !r[k].falls && !r[k].is_signed && r[k].ask != G_ICMP_NE &&
            first_number(x, r[k].b, &b, 0) && b < 16 / x->bytes) return false; /* from 0 or above it to a small number */
        ends |= r[k].until == TO_B && r[k].b != G_NONE;
        if (r[k].until == TO_B && r[k].b != G_NONE && !r[k].flip && first_number(x, r[k].a, &a, 0) && first_number(x, r[k].b, &b, 0)) {
            const uint64_t n = (r[k].falls ? a - b : b - a) + r[k].past;
            if (n < 16 / x->bytes) return false; /* also when the first round is the last: a wrapped number is large, and then nothing is taken */
        }
    }
    x->copies = !x->own_memcpy && x->nrows == 2 && puts == 1 && !gather;
    if (x->copies) {
        uint32_t v = x->rows[x->rows[0].puts ? 0 : 1].v;
        const g_nodeinfo *ni;
        while (read_by(x, v) == ROWS && (ni = made(x, v, nullptr)) && (ni->op == G_ZEXT || ni->op == G_SEXT || ni->op == G_TRUNC)) v = of(x, g_mod_arg(x->m, ni, 0));
        x->copies = read_by(x, v) != ROWS;
    }
    return ends;
}

static bool is_rows(la *x, uint32_t n, rule *r, unsigned *nr) {
    const g_nodeinfo *ni = node(x->m, n);
    if (ni->op != G_LOOP || ni->nargs < 2 || ni->nargs > PARAMS || x->m->ptr_bits != 64) return false;
    x->loop = n;
    x->params = rgn(x->m, ni->sub_rgn)->params;
    x->nparams = ni->nargs;
    x->nturns = 0;
    for (unsigned t = 0; t < TRIES; t++) {
        x->nnames = x->nconds = x->nrows = x->used = 0;
        const bool there = walk(x, ni->sub_rgn);
        if (there && node(x->m, x->ends)->op == G_NEXT && x->nrows && fits(x, r, nr)) return true;
        if (!there && x->used == x->nturns && !x->nturns) return false;
        if (!turn(x)) return false;
    }
    return false;
}

/* ---- writing ------------------------------------------------------------------------------------ */

static void ok(la *x, g_err e) {
    if (x->err == G_OK) x->err = e;
}

static g_val op_of(la *x, g_op op, unsigned sub, const g_val *a, uint32_t na, g_ty ty) {
    g_node out;
    if (x->err != G_OK) return (g_val){G_NONE};
    ok(x, g_b_op(x->b, op, sub, 0, a, na, &ty, 1, 0, &out));
    return x->err == G_OK ? g_node_result(x->dst, out, 0) : (g_val){G_NONE};
}
static g_val two(la *x, g_op op, g_val p, g_val q, g_ty ty) { return op_of(x, op, 0, (const g_val[]){p, q}, 2, ty); }
static g_val asks(la *x, g_icmp p, g_val a, g_val b) { return op_of(x, G_ICMP, p, (const g_val[]){a, b}, 2, G_TY_I1); }
static g_val num(la *x, g_ty ty, uint64_t k) {
    g_val v = {G_NONE};
    const unsigned bits = g_ty_bits(ty, 64);
    if (x->err == G_OK) ok(x, g_b_iconst(x->b, ty, bits < 64 ? k & ((1ull << bits) - 1) : k, 0, &v));
    return v;
}

/* v as it is in the first round, made before the loop. */
static g_val first(la *x, uint32_t v) {
    v = of(x, v);
    const int p = param_of(x, v);
    if (p >= 0) return x->vmap[begins(x, (uint32_t)p)];
    if (before(x, v)) return x->vmap[v];
    unsigned which = 0;
    const g_nodeinfo *ni = made(x, v, &which);
    if (x->err != G_OK || !ni) return (g_val){G_NONE};
    if (ni->op == G_CONST) {
        g_val out = {G_NONE};
        const g_const *c = g_mod_const(x->m, ni->aux);
        ok(x, g_b_iconst(x->b, type_of(x, v), c->lo, c->hi, &out));
        return out;
    }
    g_val a[2];
    const g_op alone = ni->op == G_ADDO_U ? G_ADD : ni->op == G_SUBO_U ? G_SUB : ni->op == G_MULO_U ? G_MUL : (g_op)ni->op;
    for (uint32_t k = 0; k < ni->nargs && k < 2; k++) a[k] = first(x, g_mod_arg(x->m, ni, k));
    if (alone != ni->op && !which) return two(x, alone, a[0], a[1], type_of(x, v));
    const g_ty ty[2] = {type_of(x, ni->res), ni->nres > 1 ? type_of(x, ni->res + 1) : G_TY_I1};
    g_node out;
    if (x->err == G_OK) ok(x, g_b_op(x->b, (g_op)ni->op, ni->sub, ni->flags, a, ni->nargs, ty, ni->nres, 0, &out));
    return x->err == G_OK ? g_node_result(x->dst, out, which) : (g_val){G_NONE};
}

/* The number of rounds rule r gives. */
static g_val rounds_of(la *x, const rule *r) {
    const g_val none = num(x, G_TY_I64, 0), all = num(x, G_TY_I64, UINT64_MAX), a = first(x, r->a);
    g_val b = r->b == G_NONE ? num(x, G_TY_I64, r->most) : first(x, r->b), to = b;
    if (r->flip) to = b = two(x, G_XOR, b, all, G_TY_I64);
    if (r->until == TO_END) to = num(x, G_TY_I64, r->is_signed ? (r->falls ? 1ull << 63 : INT64_MAX) : r->falls ? 0 : UINT64_MAX);
    g_val n = r->falls ? two(x, G_SUB, a, to, G_TY_I64) : two(x, G_SUB, to, a, G_TY_I64);
    if (r->until == TO_B && r->past) n = two(x, G_ADD, n, num(x, G_TY_I64, 1), G_TY_I64); /* 2^64 of them: 0, and none is taken */
    uint64_t from;
    const bool below = r->ask == G_ICMP_ULE || (r->ask == G_ICMP_ULT && r->until == TO_B && !r->falls);
    if (r->ask == G_ICMP_NE || (below && first_number(x, r->a, &from, 0) && from == 0)) return n; /* 0 < b ? b : 0 */
    return op_of(x, G_SELECT, 0, (const g_val[]){asks(x, r->ask, a, b), n, none}, 3, G_TY_I64);
}

/* The lanes of the low bits of v, in the loop of lanes. */
static g_val lanes_of(la *x, uint32_t v) {
    v = of(x, v);
    for (unsigned k = 0; k < x->nmade; k++)
        if (x->made[k].v == v) return x->made[k].is;
    if (x->err != G_OK) return (g_val){G_NONE};
    uint64_t by;
    g_val is;
    const g_nodeinfo *ni = made(x, v, nullptr);
    if (grows(x, v, &by, 0)) {
        is = first(x, v);
        const g_ty one = x->bytes == 1 ? G_TY_I8 : x->bytes == 2 ? G_TY_I16 : x->bytes == 4 ? G_TY_I32 : G_TY_I64;
        if (type_of(x, v) != one) is = op_of(x, G_TRUNC, 0, &is, 1, one);
        is = op_of(x, G_SPLAT, 0, &is, 1, x->lanes);
    } else if (ni->op == G_ZEXT || ni->op == G_SEXT || ni->op == G_TRUNC) {
        return lanes_of(x, g_mod_arg(x->m, ni, 0));
    } else {
        const g_val a = lanes_of(x, g_mod_arg(x->m, ni, 0));
        is = two(x, (g_op)ni->op, a, lanes_of(x, g_mod_arg(x->m, ni, 1)), x->lanes);
    }
    if (x->nmade < LANES) x->made[x->nmade].v = v, x->made[x->nmade++].is = is;
    return is;
}

/* All lanes of v put together by op, as a number of type ty. */
static g_val folded(la *x, g_val v, g_op op, g_ty ty) {
    const g_ty one = x->bytes == 4 ? G_TY_I32 : G_TY_I64;
    g_node out;
    g_val sum = {G_NONE};
    if (op != G_ADD && x->lanes != G_TY_V2I64) v = op_of(x, G_BITCAST, 0, &v, 1, G_TY_V2I64);
    const unsigned n = op == G_ADD ? 16 / x->bytes : 2;
    for (unsigned k = 0; k < n && x->err == G_OK; k++) {
        const g_ty t = op == G_ADD ? one : G_TY_I64;
        ok(x, g_b_op(x->b, G_EXTRACT, k, 0, &v, 1, &t, 1, 0, &out));
        if (x->err == G_OK) sum = k ? two(x, op, sum, g_node_result(x->dst, out, 0), t) : g_node_result(x->dst, out, 0);
    }
    if (op == G_ADD || x->bytes == 8) return sum;
    for (unsigned s = 32; s >= 8 * x->bytes; s /= 2) sum = two(x, op, sum, two(x, G_SHR_U, sum, num(x, G_TY_I64, s), G_TY_I64), G_TY_I64);
    const g_ty low = x->bytes == 1 ? G_TY_I8 : x->bytes == 2 ? G_TY_I16 : G_TY_I32;
    sum = op_of(x, G_TRUNC, 0, &sum, 1, low);
    return ty == low ? sum : op_of(x, G_ZEXT, 0, &sum, 1, ty);
}

/* In x->b: the rounds, 16 bytes at a time, up to `end` bytes; what they gathered into got. */
static g_val lane_loop(la *x, const g_val *at, g_val end, g_val st, g_val *got) {
    g_b *const out = x->b;
    g_val init[PARAMS + 2];
    g_ty ty[PARAMS + 2];
    uint32_t n = 0, which[PARAMS];
    init[n++] = num(x, G_TY_I64, 0);
    for (uint32_t k = 0; k < x->nparams; k++)
        if (x->p[k].kind == P_GATHERS) {
            const g_val same = num(x, G_TY_I64, x->p[k].op == G_AND ? UINT64_MAX : 0);
            g_val w = op_of(x, G_SPLAT, 0, &same, 1, G_TY_V2I64);
            if (x->lanes != G_TY_V2I64) w = op_of(x, G_BITCAST, 0, &w, 1, x->lanes);
            which[n - 1] = k;
            ty[n - 1] = x->lanes;
            init[n++] = w;
        }
    init[n++] = st;
    const uint32_t ngot = n - 2;
    ty[ngot] = G_TY_ST;
    g_node loop;
    g_region body, yes, no;
    if (x->err == G_OK) ok(x, g_b_loop(out, init, n, ty, ngot + 1, &loop, &body));
    if (x->err != G_OK) return st;
    g_b in, arm;
    g_b_init(&in, x->dst, body);
    in.loc = out->loc;
    x->b = &in;
    x->off = g_region_param(x->dst, body, 0);
    st = g_region_param(x->dst, body, n - 1);
    x->nmade = 0;
    for (unsigned k = 0; k < x->nrows && x->err == G_OK; k++) {
        const g_val p = two(x, G_PTRADD, at[k], x->off, G_TY_PTR);
        g_node io;
        if (x->rows[k].puts) {
            const g_val v = lanes_of(x, x->rows[k].v);
            const g_ty s = G_TY_ST;
            if (x->err == G_OK) ok(x, g_b_op(&in, G_STORE, x->rows[k].cls, 0, (const g_val[]){p, v, st}, 3, &s, 1, 1, &io));
            if (x->err == G_OK) st = g_node_result(x->dst, io, 0);
        } else {
            const g_ty t[2] = {x->lanes, G_TY_ST};
            if (x->err == G_OK) ok(x, g_b_op(&in, G_LOAD, x->rows[k].cls, 0, (const g_val[]){p, st}, 2, t, 2, 1, &io));
            if (x->err != G_OK) break;
            x->made[x->nmade].v = x->rows[k].v;
            x->made[x->nmade++].is = g_node_result(x->dst, io, 0);
            st = g_node_result(x->dst, io, 1);
        }
    }
    g_val go[PARAMS + 2];
    go[0] = two(x, G_ADD, x->off, num(x, G_TY_I64, 16), G_TY_I64);
    for (uint32_t k = 0; k < ngot; k++) go[k + 1] = two(x, x->p[which[k]].op, g_region_param(x->dst, body, k + 1), lanes_of(x, x->p[which[k]].with), x->lanes);
    go[n - 1] = st;
    const g_val done = asks(x, G_ICMP_UGE, go[0], end);
    g_node q;
    if (x->err == G_OK) ok(x, g_b_if(&in, done, nullptr, 0, &q, &yes, &no));
    if (x->err == G_OK) g_b_init(&arm, x->dst, yes), ok(x, g_b_exit(&arm, 1, go + 1, ngot + 1));
    if (x->err == G_OK) g_b_init(&arm, x->dst, no), ok(x, g_b_exit(&arm, 0, nullptr, 0));
    if (x->err == G_OK) ok(x, g_b_next(&in, go, n));
    x->b = out;
    if (x->err != G_OK) return st;
    for (uint32_t k = 0; k < ngot; k++) {
        const uint32_t p = which[k];
        const g_ty t = type_of(x, x->params + p);
        got[p] = two(x, x->p[p].op, x->vmap[begins(x, p)], folded(x, g_node_result(x->dst, loop, k), x->p[p].op, t), t);
    }
    return g_node_result(x->dst, loop, ngot);
}

static g_err lanes_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)src, (void)handled;
    la *x = vctx;
    x->begun = false;
    rule r[CONDS];
    unsigned nr = 0;
    if (!is_rows(x, n, r, &nr)) return G_OK;
    x->dst = dst, x->b = b, x->vmap = vmap, x->err = G_OK;
    x->lanes = x->bytes == 1 ? G_TY_V16I8 : x->bytes == 2 ? G_TY_V8I16 : x->bytes == 4 ? G_TY_V4I32 : G_TY_V2I64;
    const unsigned shift = x->bytes == 1 ? 0 : x->bytes == 2 ? 1 : x->bytes == 4 ? 2 : 3, per = 16 / x->bytes;
    g_val m = {G_NONE}, go = {G_NONE};
    for (unsigned k = 0; k < nr; k++) {
        if (r[k].still) continue;
        const g_val c = rounds_of(x, &r[k]);
        m = m.i == G_NONE ? c : op_of(x, G_SELECT, 0, (const g_val[]){asks(x, G_ICMP_ULT, c, m), c, m}, 3, G_TY_I64);
    }
    go = asks(x, G_ICMP_UGE, m, num(x, G_TY_I64, per));
    for (unsigned k = 0; k < nr; k++) {
        if (!r[k].still) continue;
        const g_val c = first(x, r[k].a);
        go = two(x, G_AND, go, r[k].want ? c : two(x, G_XOR, c, num(x, G_TY_I1, 1), G_TY_I1), G_TY_I1);
    }
    if (!x->copies) m = two(x, G_AND, m, num(x, G_TY_I64, 0ull - per), G_TY_I64);
    const g_val end = shift ? two(x, G_SHL, m, num(x, G_TY_I64, shift), G_TY_I64) : m;
    g_val at[ROWS];
    for (unsigned k = 0; k < x->nrows; k++) at[k] = first(x, x->rows[k].at);
    for (unsigned k = 0; k < x->nrows; k++)
        for (unsigned j = 0; x->rows[k].puts && j < x->nrows; j++) {
            if (j == k || (x->rows[j].puts && j < k) || alike(x, x->rows[k].at, x->rows[j].at, 0)) continue;
            if (!x->copies && g_classes_disjoint(&x->classes, x->rows[k].cls, x->rows[j].cls)) continue;
            const g_val low = asks(x, G_ICMP_ULE, two(x, G_PTRADD, at[k], end, G_TY_PTR), at[j]);
            const g_val high = asks(x, G_ICMP_ULE, two(x, G_PTRADD, at[j], end, G_TY_PTR), at[k]);
            go = two(x, G_AND, go, two(x, G_OR, low, high, G_TY_I1), G_TY_I1);
        }
    /* what the rounds before the loop leave: how many they were, what they gathered, the state */
    g_ty ty[PARAMS + 2];
    g_val out[PARAMS + 2], none[PARAMS + 2], got[PARAMS];
    uint32_t nout = 0, state = 0;
    ty[nout++] = G_TY_I64;
    for (uint32_t k = 0; k < x->nparams; k++) {
        if (x->p[k].kind == P_STATE) state = k;
        if (x->p[k].kind != P_GATHERS) continue;
        none[nout] = vmap[begins(x, k)];
        ty[nout++] = type_of(x, x->params + k);
    }
    none[nout] = vmap[begins(x, state)];
    ty[nout++] = G_TY_ST;
    g_node q;
    g_region yes, no;
    if (x->err == G_OK) ok(x, g_b_if(b, go, ty, nout, &q, &yes, &no));
    if (x->err != G_OK) return x->err;
    g_b arm;
    g_b_init(&arm, dst, yes);
    arm.loc = b->loc;
    x->b = &arm;
    if (x->copies) {
        const unsigned to = x->rows[0].puts ? 0 : 1;
        out[nout - 1] = op_of(x, G_MEMCPY, 0, (const g_val[]){at[to], at[1 - to], end, none[nout - 1]}, 4, G_TY_ST);
    } else {
        out[nout - 1] = lane_loop(x, at, end, none[nout - 1], got);
    }
    out[0] = m;
    for (uint32_t k = 0, j = 1; k < x->nparams; k++)
        if (x->p[k].kind == P_GATHERS) out[j++] = got[k];
    if (x->err == G_OK) ok(x, g_b_exit(&arm, 0, out, nout));
    g_b_init(&arm, dst, no);
    x->b = &arm;
    none[0] = num(x, G_TY_I64, 0);
    if (x->err == G_OK) ok(x, g_b_exit(&arm, 0, none, nout));
    x->b = b;
    if (x->err != G_OK) return x->err;
    const g_val done = g_node_result(dst, q, 0);
    for (uint32_t k = 0, j = 1; k < x->nparams; k++) {
        x->begin[k] = vmap[begins(x, k)];
        if (x->p[k].kind == P_GATHERS) x->begin[k] = g_node_result(dst, q, j++);
        if (x->p[k].kind == P_STATE) x->begin[k] = g_node_result(dst, q, nout - 1);
        if (x->p[k].kind != P_COUNTS) continue;
        uint64_t c;
        const g_val by = x->p[k].step == 1 ? done : two(x, G_MUL, done, num(x, G_TY_I64, x->p[k].step), G_TY_I64);
        x->begin[k] = number(x, begins(x, k), &c) && c == 0 ? by : two(x, G_ADD, x->begin[k], by, G_TY_I64);
    }
    x->begun = true;
    return x->err;
}

static const g_val *begins_cb(void *vctx, uint32_t n) {
    const la *x = vctx;
    return x->begun && x->loop == n ? x->begin : nullptr;
}

g_err g_pass_lanes(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    la x = {.m = m};
    g_sym own;
    x.own_memcpy = g_mod_find_sym(m, "memcpy", 6, &own) == G_OK && g_mod_sym(m, own)->kind == G_SK_FUNC;
    g_mod_classmap(m, &x.classes);
    bool any = false;
    rule r[CONDS];
    unsigned nr;
    for (uint32_t n = 0; n < m->nodes.len && !any; n++) any = is_rows(&x, n, r, &nr);
    if (!any) return G_OK;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    const g_pass_more more = {.begins = begins_cb};
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_more(m, &dst, s, lanes_cb, &x, &more);
    if (e != G_OK) {
        g_mod_free(&dst);
        return e;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
    return G_OK;
}

/* ---- looking for a byte ------------------------------------------------------------------------- */

/*     loop (%i = %a, $l = $s) {                 %j, $f = loop (%i = %a, $l = $s) {      (only if %n >= 16)
 *       if %i >= %n { exit 1, ... }                 if %i > %n - 16 { exit 1, %i, $l }
 *       if p[%i] == %c { exit 1, ... }    ->        %v = p[%i, 16] == %c                16 answers, all ones or 0
 *       next %i + 1                                 if %v { exit 1, %i + where the first one is, $l }
 *     }                                             next %i + 16
 *                                               }
 *                                               loop (%i = %j, $l = $f) { as before }
 *
 * The loop stays and goes on at the first byte at which it may not go round, so what it does there is its own. The
 * bytes up to there are ones at which it is sure to: it compares %i with a bound, and bytes with what does not
 * change, or with bytes of another row. It read none after the first it stopped at; `readable` allows that.
 */

typedef struct {
    la l;
    const bool *yes;    /* by node: the loop is one of these */
    bool *marks;
    uint32_t bound;     /* %n */
    uint32_t place[2];  /* by row: what %i is added to */
    uint64_t at[2];     /* and a number */
    bool any;
} se;

/* Whether v is one of the bytes read, or a number made of one by itself; its row. */
static bool is_byte(const la *x, uint32_t v, unsigned *which) {
    v = of(x, v);
    const g_nodeinfo *ni = made(x, v, nullptr);
    if (ni && ni->op == G_ZEXT) v = of(x, g_mod_arg(x->m, ni, 0));
    *which = read_by(x, v);
    return *which != ROWS;
}

/* What does not change in the loop, its low byte being all that is asked of it. */
static bool stays(const la *x, uint32_t v) {
    uint64_t k;
    v = of(x, v);
    return number(x, v, &k) || (before(x, v) && g_ty_is_int(type_of(x, v)) && type_of(x, v) != G_TY_I128);
}

/* Whether the bytes at which c is not `want` can be told by lanes. Some more may be told, none left out. With `at`,
 * the lanes of v16xi8 read by each row, they are written to *out: all ones at these bytes. */
static bool told(la *x, uint32_t c, bool want, unsigned deep, const g_val *at, g_val *out) {
    c = of(x, c);
    unsigned which = 0, r[2];
    const g_nodeinfo *ni = made(x, c, &which);
    if (!ni || which || ni->nargs != 2 || deep == DEEP) return false;
    if (ni->op == G_OR || ni->op == G_AND) {
        g_val a, b;
        if (!told(x, g_mod_arg(x->m, ni, 0), want, deep + 1, at, &a) || !told(x, g_mod_arg(x->m, ni, 1), want, deep + 1, at, &b)) return false;
        if (at) *out = two(x, (ni->op == G_OR) == want ? G_AND : G_OR, a, b, G_TY_V16I8);
        return true;
    }
    if (ni->op != G_ICMP || (ni->sub != G_ICMP_EQ && ni->sub != G_ICMP_NE)) return false;
    const bool stops_at_same = (ni->sub == G_ICMP_EQ) != want;
    uint32_t v[2] = {g_mod_arg(x->m, ni, 0), g_mod_arg(x->m, ni, 1)};
    if (!is_byte(x, v[0], &r[0])) {
        const uint32_t t = v[0];
        v[0] = v[1], v[1] = t;
        if (!is_byte(x, v[0], &r[0])) return false;
    }
    const bool two_rows = is_byte(x, v[1], &r[1]);
    /* A loop that goes on only while it meets one byte skips a run of it. Runs are short: 16 at a time costs more. */
    if (!two_rows && (!stops_at_same || !stays(x, v[1]))) return false;
    if (!at) return true;
    g_val with;
    if (two_rows) {
        with = at[r[1]];
    } else {
        with = first(x, v[1]);
        if (type_of(x, of(x, v[1])) != G_TY_I8) with = op_of(x, G_TRUNC, 0, &with, 1, G_TY_I8);
        with = op_of(x, G_SPLAT, 0, &with, 1, G_TY_V16I8);
    }
    *out = op_of(x, G_VICMP, stops_at_same ? G_ICMP_EQ : G_ICMP_NE, (const g_val[]){at[r[0]], with}, 2, G_TY_V16I8);
    return true;
}

/* The condition is that %i stays below a bound. */
static bool is_bound(const la *x, uint32_t c, bool want, uint32_t i, uint32_t *n) {
    const g_nodeinfo *ni = made(x, of(x, c), nullptr);
    if (!ni || ni->op != G_ICMP) return false;
    uint32_t a = of(x, g_mod_arg(x->m, ni, 0)), b = of(x, g_mod_arg(x->m, ni, 1));
    g_icmp p = want ? (g_icmp)ni->sub : turned((g_icmp)ni->sub);
    if (b == i) {
        const uint32_t t = a;
        a = b, b = t;
        p = swapped(p);
    }
    *n = b;
    return a == i && p == G_ICMP_ULT && type_of(x, b) == G_TY_I64 && before(x, b);
}

/* Whether loop n looks for a byte; what is needed to write it into x. */
static bool seeks(se *x, uint32_t n) {
    la *l = &x->l;
    const g_nodeinfo *ni = node(l->m, n);
    if (ni->op != G_LOOP || ni->nargs < 2 || ni->nargs > PARAMS) return false;
    l->loop = n;
    l->params = rgn(l->m, ni->sub_rgn)->params;
    l->nparams = ni->nargs;
    l->nturns = 0;
    for (unsigned t = 0;; t++) {
        l->nnames = l->nconds = l->nrows = l->used = 0;
        const bool there = walk(l, ni->sub_rgn);
        if (there && node(l->m, l->ends)->op == G_NEXT) break;
        if (t == TRIES || !turn(l)) return false;
    }
    if (l->nrows < 1 || l->nrows > 2) return false;
    (void)sorts(l);
    uint32_t i = G_NONE;
    for (uint32_t k = 0; k < l->nparams; k++) {
        if (l->p[k].kind == P_COUNTS && l->p[k].step == 1 && i == G_NONE) i = l->params + k;
        else if (l->p[k].kind != P_SAME && l->p[k].kind != P_STATE) return false;
    }
    if (i == G_NONE) return false;
    for (unsigned k = 0; k < l->nrows; k++) {
        if (l->rows[k].puts || type_of(l, l->rows[k].v) != G_TY_I8) return false;
        const g_place p = g_place_of(l->m, l->rows[k].at);
        if (p.by != i || !before(l, p.base)) return false;
        x->place[k] = p.base;
        x->at[k] = p.at;
    }
    x->bound = G_NONE;
    bool asks_byte = false;
    for (unsigned k = 0; k < l->nconds; k++) {
        uint32_t b;
        if (is_bound(l, l->conds[k].v, l->conds[k].want, i, &b)) {
            if (x->bound != G_NONE && x->bound != b) return false;
            x->bound = b;
        } else {
            if (!told(l, l->conds[k].v, l->conds[k].want, 0, nullptr, nullptr)) return false;
            asks_byte = true;
        }
    }
    uint64_t k;
    return asks_byte && x->bound != G_NONE && !(number(l, x->bound, &k) && k < 32);
}

/* The start of the loop comes from a loop over 16 bytes: this pass has been here. */
static bool sought(const la *x) {
    for (uint32_t k = 0; k < x->nparams; k++) {
        const g_nodeinfo *ni = made(x, begins(x, k), nullptr);
        if (x->p[k].kind == P_COUNTS && ni && ni->op == G_IF && ni->nsub == 2)
            for (uint32_t n = rgn(x->m, ni->sub_rgn)->first; n != G_NONE; n = node(x->m, n)->next)
                if (node(x->m, n)->op == G_LOOP && type_of(x, node(x->m, n)->res) == G_TY_I64) return true;
    }
    return false;
}

static g_err may_seek(void *ctx, const g_reads *r, uint32_t n) {
    se *x = ctx;
    if (!seeks(x, n)) return G_OK;
    for (unsigned k = 0; k < x->l.nrows; k++)
        if (!g_reads_row(r, x->place[k], x->at[k], x->bound)) return G_OK;
    x->marks[n] = x->any = true;
    return G_OK;
}

static void leaves(la *x, g_b *b, g_val when, const g_val *out, g_region *yes, g_region *no) {
    g_node q;
    g_b arm;
    if (x->err == G_OK) ok(x, g_b_if(b, when, nullptr, 0, &q, yes, no));
    if (x->err == G_OK && out) g_b_init(&arm, x->dst, *yes), ok(x, g_b_exit(&arm, 1, out, 2));
    if (x->err == G_OK) g_b_init(&arm, x->dst, *no), ok(x, g_b_exit(&arm, 0, nullptr, 0));
}

static g_err seek_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)src, (void)handled;
    se *x = ctx;
    la *l = &x->l;
    l->begun = false;
    if (!x->yes[n] || !seeks(x, n)) return G_OK;
    l->dst = dst, l->b = b, l->vmap = vmap, l->err = G_OK;
    uint32_t state = 0, count = 0;
    for (uint32_t k = 0; k < l->nparams; k++) {
        l->begin[k] = vmap[begins(l, k)];
        if (l->p[k].kind == P_STATE) state = k;
        if (l->p[k].kind == P_COUNTS) count = k;
    }
    const g_val bound = vmap[x->bound], per = num(l, G_TY_I64, 16), start[2] = {l->begin[count], l->begin[state]};
    const g_ty ty[2] = {G_TY_I64, G_TY_ST};
    g_node q, loop;
    g_region yes, no, body, in, out;
    if (l->err == G_OK) ok(l, g_b_if(b, asks(l, G_ICMP_UGE, bound, per), ty, 2, &q, &yes, &no));
    if (l->err != G_OK) return l->err;
    g_b arm, round, hit;
    g_b_init(&arm, dst, no);
    ok(l, g_b_exit(&arm, 0, start, 2));
    g_b_init(&arm, dst, yes);
    arm.loc = b->loc;
    l->b = &arm;
    const g_val last = two(l, G_SUB, bound, per, G_TY_I64);
    g_val begin[2] = {{G_NONE}, {G_NONE}}, bytes[2] = {{G_NONE}, {G_NONE}}, stops = {G_NONE};
    for (unsigned k = 0; k < l->nrows; k++) {
        begin[k] = vmap[x->place[k]];
        if (x->at[k]) begin[k] = two(l, G_PTRADD, begin[k], num(l, G_TY_I64, x->at[k]), G_TY_PTR);
    }
    if (l->err == G_OK) ok(l, g_b_loop(&arm, start, 2, ty, 2, &loop, &body));
    if (l->err != G_OK) return l->err;
    g_b_init(&round, dst, body);
    round.loc = b->loc;
    l->b = &round;
    const g_val i = g_region_param(dst, body, 0);
    g_val st = g_region_param(dst, body, 1);
    leaves(l, &round, asks(l, G_ICMP_UGT, i, last), (const g_val[]){i, st}, &in, &out);
    for (unsigned k = 0; k < l->nrows; k++) {
        const g_val p = two(l, G_PTRADD, begin[k], i, G_TY_PTR);
        const g_ty t[2] = {G_TY_V16I8, G_TY_ST};
        g_node io;
        if (l->err == G_OK) ok(l, g_b_op(&round, G_LOAD, l->rows[k].cls, 0, (const g_val[]){p, st}, 2, t, 2, 1, &io));
        if (l->err != G_OK) return l->err;
        bytes[k] = g_node_result(dst, io, 0);
        st = g_node_result(dst, io, 1);
    }
    for (unsigned k = 0; k < l->nconds; k++) {
        uint32_t none;
        g_val one = {G_NONE};
        if (is_bound(l, l->conds[k].v, l->conds[k].want, l->params + count, &none)) continue;
        (void)told(l, l->conds[k].v, l->conds[k].want, 0, bytes, &one);
        stops = stops.i == G_NONE ? one : two(l, G_OR, stops, one, G_TY_V16I8);
    }
    const g_val both = op_of(l, G_BITCAST, 0, &stops, 1, G_TY_V2I64), low = op_of(l, G_EXTRACT, 0, &both, 1, G_TY_I64),
                high = op_of(l, G_EXTRACT, 1, &both, 1, G_TY_I64), zero = num(l, G_TY_I64, 0);
    leaves(l, &round, asks(l, G_ICMP_NE, two(l, G_OR, low, high, G_TY_I64), zero), nullptr, &in, &out);
    if (l->err != G_OK) return l->err;
    g_b_init(&hit, dst, in);
    hit.loc = b->loc;
    l->b = &hit;
    const g_val at_high = asks(l, G_ICMP_EQ, low, zero), half = op_of(l, G_SELECT, 0, (const g_val[]){at_high, high, low}, 3, G_TY_I64);
    const g_val bit = op_of(l, G_CTZ, 0, &half, 1, G_TY_I64), byte = two(l, G_SHR_U, bit, num(l, G_TY_I64, 3), G_TY_I64);
    const g_val past = op_of(l, G_SELECT, 0, (const g_val[]){at_high, num(l, G_TY_I64, 8), zero}, 3, G_TY_I64);
    const g_val found = two(l, G_ADD, two(l, G_ADD, i, past, G_TY_I64), byte, G_TY_I64);
    if (l->err == G_OK) ok(l, g_b_exit(&hit, 1, (const g_val[]){found, st}, 2));
    l->b = &round;
    const g_val more = two(l, G_ADD, i, per, G_TY_I64);
    if (l->err == G_OK) ok(l, g_b_next(&round, (const g_val[]){more, st}, 2));
    if (l->err == G_OK) ok(l, g_b_exit(&arm, 0, (const g_val[]){g_node_result(dst, loop, 0), g_node_result(dst, loop, 1)}, 2));
    l->b = b;
    l->begin[count] = g_node_result(dst, q, 0);
    l->begin[state] = g_node_result(dst, q, 1);
    l->begun = true;
    return l->err;
}

static const g_val *seek_begins(void *ctx, uint32_t n) { return begins_cb(&((se *)ctx)->l, n); }

g_err g_pass_seek(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    if (!g_reads_any(m)) return G_OK;
    se x = {.l = {.m = m}};
    g_arena a;
    g_arena_init(&a, 0);
    void *asked, *marks;
    g_err e = g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &asked);
    if (e != G_OK || (e = g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &marks)) != G_OK) goto out;
    x.marks = marks;
    x.yes = marks;
    bool some = false;
    for (uint32_t n = 0; n < m->nodes.len; n++) some |= ((bool *)asked)[n] = seeks(&x, n) && !sought(&x.l);
    if (!some || (e = g_reads_tell(m, asked, may_seek, &x)) != G_OK || !x.any) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    const g_pass_more more = {.begins = seek_begins};
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_more(m, &dst, s, seek_cb, &x, &more);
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
