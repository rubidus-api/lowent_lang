/* g_pass_inline.c - copies small functions into the places that call them.
 *
 * A call becomes the callee's body. Its returns give the call's results: a body whose only
 * end is its last node is copied straight in, any other goes into a `block` that the returns
 * exit. A tail call takes the body with its returns as they are. A tail call inside the
 * callee stays one only there; elsewhere it becomes a call whose results are returned, which
 * needs no more stack, since the callee's own frame is gone.
 *
 * What a program counts itself (its call depth, its stack budget) is ordinary code in the
 * callee and is copied with it. What it does not see is bounded here: only small slots move into
 * another function's frame, and no function on a cycle of calls is copied into itself, but for a
 * small one with two or three calls of itself (a walk of a tree). Most of its calls do next to
 * nothing, and copying it into itself makes one call of several. It then has at least four, so
 * that no later round and no later run does it again.
 *
 * The pass runs only when the passes before it have nothing left to do (`settled` in
 * g_pass.h), so what it measures does not depend on their order. Functions are built callees
 * first, and the callee copied is the one already built. The functions themselves stay:
 * anything may still call them by name or address, and what nothing calls is not compiled.
 */
#include "g_pass.h"

#include <string.h>

enum {
    SMALL_ALWAYS = 12,   /* a callee this small costs about what the call does */
    SMALL_IN_LOOP = 60,  /* the most copied into a loop */
    ONCE = 150,          /* the most copied where the callee is called from one place: it is not needed after */
    SLOT_BYTES = 128,    /* the most slot bytes a callee may bring */
    CALLER_MAX = 2000,   /* a caller stops growing here */
    LITERAL = 16,        /* a literal of so many bytes given to a callee lets it be copied as into a loop */
    SELF_TWICE = 20,     /* the most copied into itself two levels deep, with two calls: six copies */
    SELF_ONCE = 40,      /* and one level deep */
    SELF_CALLS = 3,      /* the most calls of itself such a function may have */
};

/* ---- what the pass knows of a function -------------------------------------------------- */

typedef struct {
    uint32_t size;    /* nodes but constants, symbol addresses, exits and facts */
    uint32_t depth;   /* the deepest region inside the body */
    uint64_t slots;   /* bytes of its slots */
    bool inner_end;   /* a return or a tail call inside a region */
    bool self;        /* calls itself */
    bool self_tail;   /* also by a tail call */
    uint32_t selfs;   /* how often */
    bool cand;        /* may be copied, as far as it alone tells */
    uint32_t edges, nedges; /* its calls to functions, in x->edges */
    uint32_t vlo, vhi; /* once built: its values in dst, the body's parameters apart */
    /* the search for cycles and the build order */
    uint32_t num, low, next_edge;
    bool on_stack, done;
    bool taken;       /* its address is asked for */
    bool live;        /* reached from what the module gives out */
    bool once;        /* called from one place, and from nowhere else */
    bool again;       /* on a cycle of calls: its body runs over and over, as a loop's does */
} fn_info;

typedef struct {
    const g_mod *src;
    g_mod *dst;
    g_arena a;
    fn_info *fn;   /* by symbol */
    g_vec edges;   /* uint32_t symbols */
    uint32_t *stk, *path; /* by symbol count */
    g_val *vmap;   /* by value of src */
    uint32_t cur;  /* the function being built */
    uint32_t grown; /* its size so far */
    g_val *self_map[2]; /* by value of src, for the copies of cur in itself, by the levels left */
    bool hit;
} inl;

/* The one place that says what is worth copying, into the function `into` with `loops` loops around the call.
 * A function that calls itself has its frame many times over: nothing brings slots into it but the smallest. */
static bool policy_inline(const fn_info *f, const fn_info *into, uint32_t loops) {
    if (f->size <= SMALL_ALWAYS) return true;
    if (into->again && f->slots) return loops > 0 && f->size <= SMALL_IN_LOOP;
    return f->once || (f->size <= SMALL_IN_LOOP && (loops > 0 || into->again));
}

static uint32_t edge_at(const inl *x, uint32_t k) { return *(const uint32_t *)g_vec_at(&x->edges, k); }

/* Adds the region to fi; with x, its calls too. */
static g_err scan_rgn(inl *x, const g_mod *m, uint32_t rg, uint32_t depth, uint32_t sym, fn_info *fi) {
    if (depth > fi->depth) fi->depth = depth;
    for (uint32_t n = g_mod_rgn(m, (g_region){rg})->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        g_op op = (g_op)ni->op;
        if (op != G_CONST && op != G_SYMADDR && op != G_EXIT && !g_op_is_said(op)) fi->size++;
        if (op == G_SLOT) fi->slots += g_mod_const(m, ni->aux)->lo;
        if (op == G_SYMADDR && x) x->fn[ni->aux].taken = true;
        if (depth > 0 && (op == G_RETURN || op == G_TAILCALL)) fi->inner_end = true;
        if ((op == G_CALL || op == G_TAILCALL) && g_mod_sym(m, (g_sym){ni->aux})->kind == G_SK_FUNC) {
            if (ni->aux == sym) fi->self = true, fi->selfs++, fi->self_tail |= op == G_TAILCALL;
            if (x) {
                g_err e = g_vec_push(&x->edges, &x->a, &ni->aux, nullptr);
                if (e != G_OK) return e;
                fi->nedges++;
            }
        }
        for (uint32_t k = 0; k < ni->nsub; k++) {
            g_err e = scan_rgn(x, m, ni->sub_rgn + k, depth + 1, sym, fi);
            if (e != G_OK) return e;
        }
    }
    return G_OK;
}

static bool alone_ok(const g_mod *m, uint32_t sym, const fn_info *fi) {
    return !fi->self && !g_mod_sym(m, (g_sym){sym})->pabi && fi->size <= (fi->once ? ONCE : SMALL_IN_LOOP) && fi->slots <= SLOT_BYTES;
}

/* How many levels of a function are copied into itself. A tail call of itself would need stack where it needs none. */
static uint32_t self_levels(const g_mod *m, uint32_t sym, const fn_info *f) {
    if (f->selfs < 2 || f->selfs > SELF_CALLS || f->self_tail || f->slots || g_mod_sym(m, (g_sym){sym})->pabi) return 0;
    return f->size <= SELF_TWICE && f->selfs == 2 ? 2 : f->size <= SELF_ONCE ? 1 : 0;
}

/* ---- cycles ----------------------------------------------------------------------------- */

/* One round of Tarjan's search over the candidates. Each cycle found loses its largest
 * function (the first of equals), which stays a function of its own; with `mark`, its functions are
 * marked instead. */
static bool break_cycles(inl *x, bool mark) {
    uint32_t n = x->src->syms.len, num = 0, nstk = 0;
    bool any = false;
    for (uint32_t s = 0; s < n; s++) x->fn[s].num = 0;
    for (uint32_t root = 0; root < n; root++) {
        if (!x->fn[root].cand || x->fn[root].num) continue;
        uint32_t np = 0;
        x->path[np++] = root;
        while (np > 0) {
            uint32_t s = x->path[np - 1];
            fn_info *f = &x->fn[s];
            if (!f->num) {
                f->num = f->low = ++num;
                f->next_edge = 0;
                f->on_stack = true;
                x->stk[nstk++] = s;
            }
            bool down = false;
            while (f->next_edge < f->nedges && !down) {
                uint32_t t = edge_at(x, f->edges + f->next_edge);
                fn_info *g = &x->fn[t];
                if (g->num && !g->on_stack) f->next_edge++;
                else if (g->num) {
                    if (g->low < f->low) f->low = g->low;
                    f->next_edge++;
                } else if (!g->cand) f->next_edge++;
                else {
                    x->path[np++] = t; /* its edge is looked at again when it is done */
                    down = true;
                }
            }
            if (down) continue;
            np--;
            if (f->low != f->num) continue;
            uint32_t worst = s, members = 0, t;
            do {
                t = x->stk[--nstk];
                x->fn[t].on_stack = false;
                members++;
                if (x->fn[t].size > x->fn[worst].size || (x->fn[t].size == x->fn[worst].size && t < worst)) worst = t;
            } while (t != s);
            for (uint32_t k = 0; mark && members > 1 && k < members; k++) x->fn[x->stk[nstk + k]].again = true;
            if (members > 1 && !mark) {
                x->fn[worst].cand = false;
                any = true;
            }
        }
    }
    return any;
}

/* ---- copying ---------------------------------------------------------------------------- */

typedef enum {
    END_KEEP,   /* returns and tail calls stay as they are */
    END_BLOCK,  /* they leave the block around the copy */
    END_LAST,   /* the only one is the body's last node: its values are the call's results */
} end_mode;

typedef struct {
    inl *x;
    const g_mod *from;       /* src for a function's own body, dst for a callee's */
    g_val *map;
    uint32_t plo, np, vlo;   /* where a value of `from` is in map: the body's np parameters, then from vlo */
    end_mode end;
    bool sites;              /* look for calls to copy into: the function's own body only */
    g_val *res;              /* END_LAST: the results */
    uint32_t selfs;          /* the levels the function being built is still copied into itself */
    uint32_t base;           /* selfs: the regions around the copy */
} copy;

static uint32_t at(const copy *c, uint32_t v) {
    return v >= c->plo && v - c->plo < c->np ? v - c->plo : c->np + (v - c->vlo);
}

static g_err inline_at(inl *x, g_b *b, uint32_t callee, const g_val *args, bool tail, g_val *res, uint32_t selfs, uint32_t base);

static g_err alloc(inl *x, size_t n, size_t size, size_t align, void **p) {
    return g_arena_alloc(&x->a, (n + 1) * size, align, p);
}

/* A tail call frees the caller's slots; copied, they would stay for as long as the callee runs,
 * so a caller with many slot bytes keeps the call. */
/* Whether a call is given a short literal: the address of data and its length. Copied, what the callee does with
 * it is known when compiling (g_pass_literal.c). */
static bool given_literal(const g_mod *m, const g_val *args, uint32_t n) {
    uint32_t len = 0;
    bool is = false;
    for (int turn = 0; turn < 2; turn++)
        for (uint32_t k = 0; k < n; k++) {
            const g_valinfo *vi = g_mod_val(m, args[k]);
            if (vi->def != G_VD_RESULT) continue;
            const g_nodeinfo *ni = g_mod_node(m, (g_node){vi->at});
            if (turn == 0 && ni->op == G_SYMADDR && g_mod_sym(m, (g_sym){ni->aux})->kind == G_SK_DATA) len = g_mod_sym(m, (g_sym){ni->aux})->nbytes;
            if (turn == 1 && ni->op == G_CONST && len > 0 && len <= LITERAL && g_mod_const(m, ni->aux)->lo == len) is = true;
        }
    return is;
}

static bool takes(const inl *x, uint32_t callee, bool tail, uint32_t loops, uint32_t depth) {
    const fn_info *f = &x->fn[callee];
    if (tail && x->fn[x->cur].slots > SLOT_BYTES) return false;
    return f->cand && f->done && callee != x->cur && alone_ok(x->dst, callee, f) && policy_inline(f, &x->fn[x->cur], loops) &&
           depth + 1 + f->depth <= G_MAX_DEPTH && x->grown + f->size <= CALLER_MAX;
}

/* depth: regions around the nodes inside the copy; loops: loops around the nodes in the function being built. */
static g_err copy_rgn(copy *c, uint32_t rg, g_region to, uint32_t depth, uint32_t loops) {
    inl *x = c->x;
    g_mod *dst = x->dst;
    g_b b;
    g_b_init(&b, dst, to);
    g_err e;
    void *p;
    for (uint32_t n = g_mod_rgn(c->from, (g_region){rg})->first; n != G_NONE;
         n = g_mod_node(c->from, (g_node){n})->next) {
        const g_nodeinfo ni = *g_mod_node(c->from, (g_node){n}); /* by value: dst may be `from` and grow */
        g_op op = (g_op)ni.op;
        g_val *av;
        g_ty *rt;
        if ((e = alloc(x, ni.nargs, sizeof *av, alignof(g_val), &p)) != G_OK) return e;
        av = p;
        if ((e = alloc(x, ni.nres, sizeof *rt, alignof(g_ty), &p)) != G_OK) return e;
        rt = p;
        for (uint32_t k = 0; k < ni.nargs; k++) av[k] = c->map[at(c, g_mod_arg(c->from, &ni, k))];
        for (uint32_t k = 0; k < ni.nres; k++) rt[k] = (g_ty)g_mod_val(c->from, (g_val){ni.res + k})->ty;
        g_b_set_loc(&b, ni.loc);

        const bool self = c->selfs && op == G_CALL && ni.aux == x->cur && c->base + depth + 1 + x->fn[x->cur].depth <= G_MAX_DEPTH;
        if (self || (c->sites && (op == G_CALL || op == G_TAILCALL) &&
            g_mod_sym(dst, (g_sym){ni.aux})->kind == G_SK_FUNC && takes(x, ni.aux, op == G_TAILCALL, loops + given_literal(dst, av, ni.nargs), depth))) {
            g_val *res;
            if ((e = alloc(x, ni.nres, sizeof *res, alignof(g_val), &p)) != G_OK) return e;
            res = p;
            if ((e = inline_at(x, &b, ni.aux, av, op == G_TAILCALL, res, self ? c->selfs : 0, c->base + depth + 1)) != G_OK) return e;
            for (uint32_t k = 0; k < ni.nres; k++) c->map[at(c, ni.res + k)] = res[k];
            continue;
        }
        if (c->end != END_KEEP && (op == G_RETURN || op == G_TAILCALL)) {
            const g_val *vals = av;
            uint32_t nv = ni.nargs;
            if (op == G_TAILCALL) {
                g_node call;
                if ((e = g_b_call(&b, (g_sym){ni.aux}, av, ni.nargs, &call)) != G_OK) return e;
                nv = g_mod_node(dst, call)->nres;
                g_val *r;
                if ((e = alloc(x, nv, sizeof *r, alignof(g_val), &p)) != G_OK) return e;
                r = p;
                for (uint32_t k = 0; k < nv; k++) r[k] = g_node_result(dst, call, k);
                vals = r;
            }
            if (c->end == END_LAST) {
                for (uint32_t k = 0; k < nv; k++) c->res[k] = vals[k];
            } else if ((e = g_b_exit(&b, depth, vals, nv)) != G_OK) return e;
            continue;
        }

        g_node out = {G_NONE};
        g_region sub = {G_NONE};
        if (op == G_IF) {
            g_region other;
            if ((e = g_b_if(&b, av[0], rt, ni.nres, &out, &sub, &other)) != G_OK) return e;
        } else if (op == G_SWITCH) {
            uint32_t nc = ni.nsub - 1;
            uint64_t *cs;
            if ((e = alloc(x, nc, sizeof *cs, alignof(uint64_t), &p)) != G_OK) return e;
            cs = p;
            for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(c->from, ni.aux + k)->lo;
            if ((e = g_b_switch(&b, av[0], cs, nc, rt, ni.nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_BLOCK) {
            if ((e = g_b_block(&b, rt, ni.nres, &out, &sub)) != G_OK) return e;
        } else if (op == G_LOOP) {
            if ((e = g_b_loop(&b, av, ni.nargs, rt, ni.nres, &out, &sub)) != G_OK) return e;
            uint32_t params = g_mod_rgn(c->from, (g_region){ni.sub_rgn})->params;
            for (uint32_t k = 0; k < ni.nargs; k++) c->map[at(c, params + k)] = g_region_param(dst, sub, k);
        } else {
            uint32_t aux = ni.aux;
            if (op == G_CONST || op == G_SLOT) {
                g_const k = *g_mod_const(c->from, ni.aux);
                if ((e = g_vec_push(&dst->consts, &dst->arena, &k, &aux)) != G_OK) return e;
            }
            if ((e = g_b_op(&b, op, ni.sub, ni.flags, av, ni.nargs, rt, ni.nres, aux, &out)) != G_OK) return e;
        }
        for (uint32_t k = 0; k < ni.nsub; k++)
            if ((e = copy_rgn(c, ni.sub_rgn + k, (g_region){sub.i + k}, depth + 1, loops + (op == G_LOOP))) != G_OK)
                return e;
        for (uint32_t k = 0; k < ni.nres; k++) c->map[at(c, ni.res + k)] = g_node_result(dst, out, k);
    }
    return G_OK;
}

/* Copies the built body of `callee` to b, at the end of its region; with selfs, the function being built as it
 * stands in src, which is copied into itself so many levels deep, base regions around it. */
static g_err inline_at(inl *x, g_b *b, uint32_t callee, const g_val *args, bool tail, g_val *res, uint32_t selfs, uint32_t base) {
    const g_mod *from = selfs ? x->src : x->dst;
    const fn_info *f = &x->fn[callee];
    const g_syminfo *s = g_mod_sym(from, (g_sym){callee});
    const g_ftypeinfo ft = *g_mod_ftypeinfo(from, (g_ftype){s->ftype});
    const uint32_t src_body = s->body;
    const g_regioninfo body = *g_mod_rgn(from, (g_region){src_body});
    copy c = {.x = x, .from = from, .res = res};
    if (selfs) c.map = x->self_map[selfs - 1], c.selfs = selfs - 1, c.base = base;
    else c.plo = body.params, c.np = body.nparams, c.vlo = f->vlo;
    void *p;
    g_err e = G_OK;
    if (!c.map) {
        if ((e = alloc(x, selfs ? from->vals.len : (size_t)body.nparams + (f->vhi - f->vlo), sizeof(g_val), alignof(g_val), &p)) != G_OK) return e;
        c.map = p;
        if (selfs) x->self_map[selfs - 1] = p;
    }
    for (uint32_t k = 0; k < body.nparams; k++) c.map[at(&c, body.params + k)] = args[k];
    x->hit = true;
    x->grown += f->size;
    g_op last = (g_op)g_mod_node(from, (g_node){body.last})->op;
    if (tail) {
        c.end = END_KEEP;
        return copy_rgn(&c, src_body, b->at, 0, 0);
    }
    if (!f->inner_end && (last == G_RETURN || last == G_TAILCALL)) {
        c.end = END_LAST;
        return copy_rgn(&c, src_body, b->at, 0, 0);
    }
    g_ty *rt;
    if ((e = alloc(x, ft.nres, sizeof *rt, alignof(g_ty), &p)) != G_OK) return e;
    rt = p;
    for (uint32_t k = 0; k < ft.nres; k++) rt[k] = g_mod_ftype_result(from, &ft, k);
    g_node block;
    g_region in;
    if ((e = g_b_block(b, rt, ft.nres, &block, &in)) != G_OK) return e;
    c.end = END_BLOCK;
    if ((e = copy_rgn(&c, src_body, in, 0, 0)) != G_OK) return e;
    for (uint32_t k = 0; k < ft.nres; k++) res[k] = g_node_result(x->dst, block, k);
    return G_OK;
}

/* Finds the functions called from one place alone. Only calls of functions that are reached count, from those the
 * module gives out or whose address is taken; in a module that gives out nothing, anything may be reached. */
static g_err count_places(inl *x) {
    const g_mod *m = x->src;
    const uint32_t n = m->syms.len;
    uint32_t nq = 0;
    void *p;
    g_err e = alloc(x, n, sizeof(uint32_t), alignof(uint32_t), &p);
    if (e != G_OK) return e;
    uint32_t *places = p;
    memset(places, 0, ((size_t)n + 1) * sizeof *places);
    bool gives = false;
    for (uint32_t s = 0; s < n; s++) gives |= g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC && g_mod_sym(m, (g_sym){s})->exported;
    for (uint32_t s = 0; s < n; s++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){s});
        if (si->kind != G_SK_FUNC || (gives && !g_sym_is_cabi(si) && !x->fn[s].taken)) continue;
        x->fn[s].live = true;
        places[s] = 2;
        x->stk[nq++] = s;
    }
    while (nq > 0) {
        const fn_info *f = &x->fn[x->stk[--nq]];
        for (uint32_t k = 0; k < f->nedges; k++) {
            const uint32_t t = edge_at(x, f->edges + k);
            if (places[t] < 2) places[t]++;
            if (x->fn[t].live) continue;
            x->fn[t].live = true;
            x->stk[nq++] = t;
        }
    }
    for (uint32_t s = 0; s < n; s++) x->fn[s].once = places[s] == 1;
    return G_OK;
}

/* ---- the pass --------------------------------------------------------------------------- */

static g_err build(inl *x, uint32_t sym) {
    fn_info *f = &x->fn[sym];
    const g_regioninfo *sb = g_mod_rgn(x->src, (g_region){g_mod_sym(x->src, (g_sym){sym})->body});
    g_region to = {g_mod_sym(x->dst, (g_sym){sym})->body};
    for (uint32_t k = 0; k < sb->nparams; k++) x->vmap[sb->params + k] = g_region_param(x->dst, to, k);
    copy c = {.x = x, .from = x->src, .map = x->vmap, .end = END_KEEP, .sites = true, .selfs = self_levels(x->src, sym, f)};
    x->cur = sym;
    x->grown = f->size;
    f->vlo = x->dst->vals.len;
    g_err e = copy_rgn(&c, g_mod_sym(x->src, (g_sym){sym})->body, to, 0, 0);
    if (e != G_OK) return e;
    f->vhi = x->dst->vals.len;
    fn_info now = {0}; /* what is copied from here on is what was just built */
    if ((e = scan_rgn(nullptr, x->dst, to.i, 0, sym, &now)) != G_OK) return e;
    f->size = now.size;
    f->depth = now.depth;
    f->slots = now.slots;
    f->inner_end = now.inner_end;
    f->self = now.self;
    f->done = true;
    return G_OK;
}

/* Builds every function, the candidates it calls first. */
static g_err build_all(inl *x) {
    uint32_t n = x->src->syms.len;
    for (uint32_t s = 0; s < n; s++) x->fn[s].next_edge = 0;
    for (uint32_t root = 0; root < n; root++) {
        if (g_mod_sym(x->src, (g_sym){root})->kind != G_SK_FUNC || x->fn[root].done) continue;
        uint32_t np = 0;
        x->path[np++] = root;
        while (np > 0) {
            fn_info *f = &x->fn[x->path[np - 1]];
            uint32_t t = G_NONE;
            while (f->next_edge < f->nedges && t == G_NONE) {
                uint32_t to = edge_at(x, f->edges + f->next_edge++);
                if (x->fn[to].cand && !x->fn[to].done) t = to;
            }
            if (t != G_NONE) {
                x->path[np++] = t;
                continue;
            }
            g_err e = build(x, x->path[--np]);
            if (e != G_OK) return e;
        }
    }
    return G_OK;
}

g_err g_pass_inline(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_mod dst;
    inl x = {.src = m, .dst = &dst};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.edges, sizeof(uint32_t), alignof(uint32_t));
    uint32_t n = m->syms.len;
    bool some = false;
    void *p;
    g_err e = alloc(&x, n, sizeof *x.fn, alignof(fn_info), &p);
    if (e != G_OK) goto out;
    x.fn = p;
    memset(x.fn, 0, ((size_t)n + 1) * sizeof *x.fn);
    if ((e = alloc(&x, n, sizeof(uint32_t), alignof(uint32_t), &p)) != G_OK) goto out;
    x.stk = p;
    if ((e = alloc(&x, n, sizeof(uint32_t), alignof(uint32_t), &p)) != G_OK) goto out;
    x.path = p;
    for (uint32_t s = 0; s < n; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        fn_info *f = &x.fn[s];
        f->edges = x.edges.len;
        if ((e = scan_rgn(&x, m, g_mod_sym(m, (g_sym){s})->body, 0, s, f)) != G_OK) goto out;
        f->cand = true;
        f->again = f->self;
    }
    if ((e = count_places(&x)) != G_OK) goto out;
    (void)break_cycles(&x, true);
    for (uint32_t s = 0; s < n; s++) x.fn[s].cand = x.fn[s].cand && alone_ok(m, s, &x.fn[s]);
    for (uint32_t k = 0; k < x.edges.len && !some; k++) some = x.fn[edge_at(&x, k)].cand;
    for (uint32_t s = 0; s < n && !some; s++) some = self_levels(m, s, &x.fn[s]) > 0;
    if (!some) goto out;
    while (break_cycles(&x, false)) {}
    if ((e = alloc(&x, m->vals.len, sizeof(g_val), alignof(g_val), &p)) != G_OK) goto out;
    x.vmap = p;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    if ((e = build_all(&x)) != G_OK || !x.hit) {
        g_mod_free(&dst);
        goto out;
    }
    e = g_pass_commit_if_changed(m, &dst, changed);
out:
    g_arena_free(&x.a);
    return e;
}
