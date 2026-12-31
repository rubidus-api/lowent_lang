/* g_pass_ask.c - what a function asks first is asked before it is called.
 *
 *     func @f(%n, $s) {                                %c = icmp.ult %m, 2
 *       %c = icmp.ult %n, 2                            %r, $t = if %c {
 *       if %c { return %n, $s } else { yield }           yield %m, $u
 *       ...                                            } else {
 *       %r, $t = call @f(%m, $u)                ->       %x, $x = call @f(%m, $u)
 *                                                        yield %x, $x
 *                                                      }
 *
 * A function that walks a tree calls itself at least twice, so half of its calls or more meet the end at
 * once: they save registers, answer one question and take the registers back. Asked where the call stands,
 * the question costs what it did and the call is not made.
 *
 * The callee stays as it is and asks again. What it does before its question may only compute, read and
 * check, a few operations of it: done twice in a row it gives the same and stops at the same place. Only
 * calls of a function in itself are asked, where it has two or more. A call that something is asked right
 * before is left alone, so no later round and no later run asks twice.
 *
 * It runs only when the passes before it have nothing left to do (`settled` in g_pass.h): "inline" comes
 * first, which copies a small function into itself and leaves the calls worth asking about.
 */
#include "g_pass.h"

#include <string.h>

enum {
    BEFORE = 8,  /* the most operations a function may do before its question */
    LEAVING = 4, /* and on the way out */
    CALLS = 2,   /* the least calls of itself */
};

typedef struct {
    g_arena a;
    uint32_t sym;     /* the function */
    uint32_t asks;    /* the if it asks first, G_NONE for none */
    uint32_t way;     /* the arm that ends the function */
    uint32_t given;   /* the return whose values stand for the call's, when the arm yields to it; else G_NONE */
    g_val *map;       /* by value of src: the copy being made */
    g_val state;      /* in dst, after what was copied last */
    bool hit;
} asked;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static uint32_t first_of(const g_mod *m, uint32_t rg) { return g_mod_rgn(m, (g_region){rg})->first; }

/* Costs nothing and says nothing where it is copied to. */
static bool is_free(g_op op) { return op == G_CONST || op == G_SYMADDR; }
static bool is_said(g_op op) { return op == G_FACT; }

/* Whether the operation gives the same when it is done again at once. */
static bool again(const g_nodeinfo *ni, bool checks) {
    const g_op op = (g_op)ni->op;
    if (g_op_is_pure(op, ni->flags & G_NF_NT)) return true;
    return checks && (op == G_TRAPIF || (op == G_LOAD && !(ni->flags & G_NF_VOLATILE)));
}

/* The last node of a way that only computes, few operations, or G_NONE. */
static uint32_t end_of(const g_mod *m, uint32_t rg) {
    uint32_t cost = 0, n = first_of(m, rg);
    for (; node(m, n)->next != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (is_free((g_op)ni->op) || is_said((g_op)ni->op)) continue;
        if (!again(ni, false) || ++cost > LEAVING) return G_NONE;
    }
    return n;
}

/* The question the function asks first. */
static void question(asked *x, const g_mod *m) {
    x->asks = x->given = G_NONE;
    uint32_t cost = 0, n = first_of(m, g_mod_sym(m, (g_sym){x->sym})->body);
    for (; n != G_NONE && node(m, n)->op != G_IF; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (is_free((g_op)ni->op) || is_said((g_op)ni->op)) continue;
        if (!again(ni, true) || ++cost > BEFORE) return;
    }
    if (n == G_NONE) return;
    const g_nodeinfo *q = node(m, n);
    for (uint32_t k = 0; k < 2; k++) {
        const uint32_t end = end_of(m, q->sub_rgn + k);
        if (end == G_NONE) continue;
        if (node(m, end)->op == G_RETURN) {
            x->asks = n, x->way = k;
            return;
        }
        if (node(m, end)->op == G_EXIT && node(m, end)->aux == 0 && q->next != G_NONE && node(m, q->next)->op == G_RETURN) {
            x->asks = n, x->way = k, x->given = q->next;
            return;
        }
    }
}

static uint32_t calls_in(const g_mod *m, uint32_t rg, uint32_t sym) {
    uint32_t r = 0;
    for (uint32_t n = first_of(m, rg); n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        r += ni->op == G_CALL && ni->aux == sym;
        for (uint32_t k = 0; k < ni->nsub; k++) r += calls_in(m, ni->sub_rgn + k, sym);
    }
    return r;
}

/* Whether something is asked right before node n: it begins an arm, or an if stands before it. */
static bool was_asked(const g_mod *m, uint32_t n) {
    const uint32_t rg = node(m, n)->rgn;
    uint32_t last = G_NONE;
    for (uint32_t k = first_of(m, rg); k != n; k = node(m, k)->next)
        if (!is_free((g_op)node(m, k)->op) && !is_said((g_op)node(m, k)->op)) last = k;
    if (last != G_NONE) return node(m, last)->op == G_IF;
    const uint32_t up = g_mod_rgn(m, (g_region){rg})->parent;
    return up != G_NONE && node(m, up)->op == G_IF;
}

/* Copies the nodes from n up to `to` to b. */
static g_err copy(asked *x, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, uint32_t to) {
    for (; n != to; n = node(src, n)->next) {
        const g_nodeinfo *ni = node(src, n);
        if (is_said((g_op)ni->op)) continue;
        void *p;
        g_err e = g_arena_alloc(&x->a, ((size_t)ni->nargs + 1) * sizeof(g_val), alignof(g_val), &p);
        if (e != G_OK) return e;
        g_val *av = p;
        if ((e = g_arena_alloc(&x->a, ((size_t)ni->nres + 1) * sizeof(g_ty), alignof(g_ty), &p)) != G_OK) return e;
        g_ty *rt = p;
        for (uint32_t k = 0; k < ni->nargs; k++) av[k] = x->map[g_mod_arg(src, ni, k)];
        for (uint32_t k = 0; k < ni->nres; k++) rt[k] = (g_ty)g_mod_val(src, (g_val){ni->res + k})->ty;
        uint32_t aux = ni->aux;
        if (ni->op == G_CONST) {
            const g_const c = *g_mod_const(src, ni->aux);
            if ((e = g_vec_push(&dst->consts, &dst->arena, &c, &aux)) != G_OK) return e;
        }
        g_node out;
        g_b_set_loc(b, ni->loc);
        if ((e = g_b_op(b, (g_op)ni->op, ni->sub, ni->flags, av, ni->nargs, rt, ni->nres, aux, &out)) != G_OK) return e;
        for (uint32_t k = 0; k < ni->nres; k++) {
            x->map[ni->res + k] = g_node_result(dst, out, k);
            if (rt[k] == G_TY_ST) x->state = x->map[ni->res + k];
        }
    }
    return G_OK;
}

static g_err ask_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    asked *x = vctx;
    const g_nodeinfo *ni = node(src, n);
    if (ni->op != G_CALL || ni->aux != x->sym || was_asked(src, n)) return G_OK;
    const g_regioninfo *body = g_mod_rgn(src, (g_region){g_mod_sym(src, (g_sym){x->sym})->body});
    const g_nodeinfo *q = node(src, x->asks);
    void *p;
    g_err e = g_arena_alloc(&x->a, ((size_t)ni->nargs + ni->nres + 1) * sizeof(g_val), alignof(g_val), &p);
    if (e != G_OK) return e;
    g_val *av = p, *rv = av + ni->nargs;
    if ((e = g_arena_alloc(&x->a, ((size_t)ni->nres + 1) * sizeof(g_ty), alignof(g_ty), &p)) != G_OK) return e;
    g_ty *rt = p;
    for (uint32_t k = 0; k < ni->nargs; k++) x->map[body->params + k] = av[k] = vmap[g_mod_arg(src, ni, k)];
    for (uint32_t k = 0; k < ni->nres; k++) rt[k] = (g_ty)g_mod_val(src, (g_val){ni->res + k})->ty;
    x->state = av[ni->nargs - 1]; /* a call takes the state last */
    if ((e = copy(x, src, dst, b, body->first, x->asks)) != G_OK) return e;
    g_node out;
    g_region arm[2];
    g_b_set_loc(b, q->loc);
    if ((e = g_b_if(b, x->map[g_mod_arg(src, q, 0)], rt, ni->nres, &out, &arm[0], &arm[1])) != G_OK) return e;

    g_b in;
    g_b_init(&in, dst, arm[1 - x->way]);
    g_b_set_loc(&in, ni->loc);
    av[ni->nargs - 1] = x->state;
    g_node call;
    if ((e = g_b_call(&in, (g_sym){x->sym}, av, ni->nargs, &call)) != G_OK) return e;
    for (uint32_t k = 0; k < ni->nres; k++) rv[k] = g_node_result(dst, call, k);
    if ((e = g_b_exit(&in, 0, rv, ni->nres)) != G_OK) return e;

    const uint32_t end = end_of(src, q->sub_rgn + x->way);
    g_b_init(&in, dst, arm[x->way]);
    if ((e = copy(x, src, dst, &in, first_of(src, q->sub_rgn + x->way), end)) != G_OK) return e;
    const g_nodeinfo *give = node(src, end);
    if (x->given != G_NONE) { /* the arm gives the if's results, and those the return */
        for (uint32_t k = 0; k < give->nargs; k++) x->map[q->res + k] = x->map[g_mod_arg(src, give, k)];
        give = node(src, x->given);
    }
    for (uint32_t k = 0; k < ni->nres; k++) rv[k] = x->map[g_mod_arg(src, give, k)];
    g_b_set_loc(&in, give->loc);
    if ((e = g_b_exit(&in, 0, rv, ni->nres)) != G_OK) return e;
    for (uint32_t k = 0; k < ni->nres; k++) vmap[ni->res + k] = g_node_result(dst, out, k);
    *handled = x->hit = true;
    return G_OK;
}

g_err g_pass_ask(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    asked x = {0};
    g_arena_init(&x.a, 0);
    g_mod dst;
    bool made = false;
    g_err e = G_OK;
    void *p;
    uint32_t *asks; /* by symbol, so that nothing is built where nothing is asked */
    if ((e = g_arena_alloc(&x.a, ((size_t)m->syms.len + 1) * sizeof *asks, alignof(uint32_t), &p)) != G_OK) goto out;
    asks = p;
    bool any = false;
    for (uint32_t s = 0; s < m->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){s});
        asks[s] = G_NONE;
        if (si->kind != G_SK_FUNC || calls_in(m, si->body, s) < CALLS) continue;
        x.sym = s;
        question(&x, m);
        asks[s] = x.asks;
        any |= x.asks != G_NONE;
    }
    if (!any) goto out;
    if ((e = g_arena_alloc(&x.a, ((size_t)m->vals.len + 1) * sizeof(g_val), alignof(g_val), &p)) != G_OK) goto out;
    x.map = p;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    made = true;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        x.sym = s;
        if (asks[s] != G_NONE) question(&x, m);
        e = g_pass_rewrite_func(m, &dst, s, asks[s] != G_NONE ? ask_cb : nullptr, &x);
    }
    if (e != G_OK || !x.hit) goto out;
    g_mod_free(m);
    *m = dst;
    made = false;
    *changed = true;
out:
    if (made) g_mod_free(&dst);
    g_arena_free(&x.a);
    return e;
}
