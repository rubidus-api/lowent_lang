/* g_pass_same.c - whether two modules have the same text, told without writing it.
 *
 * Both are walked side by side. What the walk cannot tell is left to the text (SAME_UNSURE): the text
 * stays the one definition of "the same", this is only its fast way.
 */
#include "g_pass.h"

#include <string.h>

typedef enum { SAME_YES, SAME_NO, SAME_UNSURE } same;

typedef struct {
    const g_mod *a, *b;
    uint32_t *na, *nb; /* by value: when the walk met its definition, G_NONE before */
    uint32_t next;     /* goes on from function to function: a value of another one is then no value of this */
    uint32_t start;    /* what next was where the function began */
} pair;

static bool same_bytes(const void *x, const void *y, size_t n) { return n == 0 || memcmp(x, y, n) == 0; }

static bool same_pabi(const g_pabi *x, const g_pabi *y, uint32_t n) {
    if (!x || !y) return x == y;
    for (uint32_t i = 0; i < n; i++)
        if (x[i].ext != y[i].ext || x[i].kind != y[i].kind || x[i].st != y[i].st) return false;
    return true;
}

static bool same_ftype(const pair *p, uint32_t i) {
    const g_ftypeinfo *x = g_mod_ftypeinfo(p->a, (g_ftype){i}), *y = g_mod_ftypeinfo(p->b, (g_ftype){i});
    return x->nparams == y->nparams && x->nres == y->nres && same_pabi(x->pabi, y->pabi, x->nparams) &&
           (x->nparams == 0 || same_bytes(g_vec_at(&p->a->tys, x->params), g_vec_at(&p->b->tys, y->params), x->nparams)) &&
           (x->nres == 0 || same_bytes(g_vec_at(&p->a->tys, x->results), g_vec_at(&p->b->tys, y->results), x->nres));
}

static bool same_struct(const pair *p, uint32_t i) {
    const g_structinfo *x = g_mod_structinfo(p->a, (g_struct){i}), *y = g_mod_structinfo(p->b, (g_struct){i});
    if (x->len != y->len || !same_bytes(x->name, y->name, x->len) || x->size != y->size || x->align != y->align || x->nfields != y->nfields) return false;
    for (uint32_t k = 0; k < x->nfields; k++) {
        const g_sfield *f = g_mod_sfield(p->a, x, k), *g = g_mod_sfield(p->b, y, k);
        if (f->off != g->off || f->ty != g->ty || f->count != g->count) return false;
    }
    return true;
}

static bool same_sym(const pair *p, uint32_t i) {
    const g_syminfo *x = g_mod_sym(p->a, (g_sym){i}), *y = g_mod_sym(p->b, (g_sym){i});
    if (x->kind != y->kind || x->len != y->len || !same_bytes(x->name, y->name, x->len) || x->exported != y->exported || x->cabi != y->cabi) return false;
    if (x->kind == G_SK_DATA) return x->align == y->align && x->nbytes == y->nbytes && same_bytes(x->bytes, y->bytes, x->nbytes);
    if (x->ftype != y->ftype) return false;
    const g_ftypeinfo *f = g_mod_ftypeinfo(p->a, (g_ftype){x->ftype});
    if (!same_pabi(x->pabi, y->pabi, f->nparams)) return false;
    if (x->kind != G_SK_EXTERN) return true;
    if (x->conv != y->conv || !x->ext != !y->ext) return false;
    return !x->ext || same_bytes(x->ext, y->ext, (size_t)f->nparams + f->nres);
}

/* All but the bodies. Every number in a node then means the same in both, those of constants, facts and values apart. */
static bool same_decls(const pair *p) {
    const g_mod *a = p->a, *b = p->b;
    if (a->ptr_bits != b->ptr_bits || a->structs.len != b->structs.len || a->ftypes.len != b->ftypes.len || a->traps.len != b->traps.len ||
        a->disjoints.len != b->disjoints.len || a->files.len != b->files.len || a->fnames.len != b->fnames.len || a->locs.len != b->locs.len || a->syms.len != b->syms.len)
        return false;
    for (uint32_t i = 0; i < a->structs.len; i++)
        if (!same_struct(p, i)) return false;
    for (uint32_t i = 0; i < a->ftypes.len; i++)
        if (!same_ftype(p, i)) return false;
    for (uint32_t i = 0; i < a->traps.len; i++) {
        const g_trapinfo *x = g_mod_trapinfo(a, (g_trap){i}), *y = g_mod_trapinfo(b, (g_trap){i});
        if (x->code != y->code || x->exit_value != y->exit_value || x->msglen != y->msglen || !same_bytes(x->msg, y->msg, x->msglen)) return false;
    }
    for (uint32_t i = 0; i < a->disjoints.len; i++) {
        const g_disjoint *x = g_vec_at(&a->disjoints, i), *y = g_vec_at(&b->disjoints, i);
        if (x->a != y->a || x->b != y->b || x->cert != y->cert) return false;
    }
    for (uint32_t i = 0; i < a->files.len; i++)
        if (strcmp(*(const char *const *)g_vec_at(&a->files, i), *(const char *const *)g_vec_at(&b->files, i)) != 0) return false;
    for (uint32_t i = 0; i < a->fnames.len; i++) {
        const g_name *x = g_vec_at(&a->fnames, i), *y = g_vec_at(&b->fnames, i);
        if (x->len != y->len || !same_bytes(x->s, y->s, x->len)) return false;
    }
    for (uint32_t i = 0; i < a->locs.len; i++) {
        const g_locinfo *x = g_vec_at(&a->locs, i), *y = g_vec_at(&b->locs, i);
        if (x->file != y->file || x->line != y->line || x->fn != y->fn) return false;
    }
    for (uint32_t i = 0; i < a->syms.len; i++)
        if (!same_sym(p, i)) return false;
    return true;
}

/* n values defined in both, from x in a and from y in b. */
static bool define(pair *p, uint32_t x, uint32_t y, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        if (g_mod_val(p->a, (g_val){x + k})->ty != g_mod_val(p->b, (g_val){y + k})->ty) return false;
        p->na[x + k] = p->nb[y + k] = p->next++;
    }
    return true;
}

static bool same_const(const pair *p, uint32_t x, uint32_t y) {
    const g_const *c = g_mod_const(p->a, x), *d = g_mod_const(p->b, y);
    return c->lo == d->lo && c->hi == d->hi;
}

/* What aux is a number of, for the operations whose number is one of a list each module makes itself. */
static bool same_aux(const pair *p, const g_nodeinfo *x, const g_nodeinfo *y) {
    switch ((g_op)x->op) {
    case G_CONST:
    case G_SLOT:
        return same_const(p, x->aux, y->aux);
    case G_SWITCH:
        for (uint32_t k = 0; k + 1 < x->nsub; k++)
            if (!same_const(p, x->aux + k, y->aux + k)) return false;
        return true;
    case G_FACT: {
        const g_factinfo *f = g_vec_at(&p->a->facts, x->aux), *g = g_vec_at(&p->b->facts, y->aux);
        return f->lo == g->lo && f->hi == g->hi && f->cert == g->cert;
    }
    default:
        return x->aux == y->aux;
    }
}

/* Two constants that are surely written otherwise: of other types, or integers of other bits. */
static bool other_const(const pair *p, const g_nodeinfo *x, const g_nodeinfo *y) {
    if (x->op != G_CONST || x->nres == 0) return false;
    if (g_mod_val(p->a, (g_val){x->res})->ty != g_mod_val(p->b, (g_val){y->res})->ty) return true;
    if (x->ty != y->ty || !g_ty_is_int((g_ty)x->ty)) return false;
    const g_const *c = g_mod_const(p->a, x->aux), *d = g_mod_const(p->b, y->aux);
    const unsigned bits = g_ty_bits((g_ty)x->ty, p->a->ptr_bits);
    return (c->lo ^ d->lo) << (bits < 64 ? 64 - bits : 0) != 0 || (bits > 64 && c->hi != d->hi);
}

static same walk(pair *p, uint32_t ra, uint32_t rb);

static same same_node(pair *p, const g_nodeinfo *x, const g_nodeinfo *y) {
    if (x->op != y->op || x->nargs != y->nargs || x->nres != y->nres || x->nsub != y->nsub) return SAME_NO;
    for (uint32_t k = 0; k < x->nargs; k++) {
        uint32_t v = p->na[g_mod_arg(p->a, x, k)], w = p->nb[g_mod_arg(p->b, y, k)];
        if (v == G_NONE || w == G_NONE || v < p->start || w < p->start) return SAME_UNSURE;
        if (v != w) return SAME_NO;
    }
    if (other_const(p, x, y)) return SAME_NO;
    if (x->sub != y->sub || x->ty != y->ty || x->flags != y->flags || x->loc != y->loc || !same_aux(p, x, y)) return SAME_UNSURE;
    if (!define(p, x->res, y->res, x->nres)) return SAME_UNSURE;
    for (uint32_t k = 0; k < x->nsub; k++) {
        const g_regioninfo *r = g_mod_rgn(p->a, (g_region){x->sub_rgn + k}), *q = g_mod_rgn(p->b, (g_region){y->sub_rgn + k});
        if (r->nparams != q->nparams || !define(p, r->params, q->params, r->nparams)) return SAME_UNSURE;
    }
    for (uint32_t k = 0; k < x->nsub; k++) {
        same s = walk(p, x->sub_rgn + k, y->sub_rgn + k);
        if (s != SAME_YES) return s;
    }
    return SAME_YES;
}

static same walk(pair *p, uint32_t ra, uint32_t rb) {
    uint32_t n = g_mod_rgn(p->a, (g_region){ra})->first, o = g_mod_rgn(p->b, (g_region){rb})->first;
    while (n != G_NONE && o != G_NONE) {
        const g_nodeinfo *x = g_mod_node(p->a, (g_node){n}), *y = g_mod_node(p->b, (g_node){o});
        same s = same_node(p, x, y);
        if (s != SAME_YES) return s;
        n = x->next;
        o = y->next;
    }
    return n == o ? SAME_YES : SAME_NO;
}

g_err g_pass_same_text(const g_mod *a, const g_mod *b, bool *yes) {
    g_arena mem;
    g_arena_init(&mem, 0);
    void *p, *q;
    g_err e = g_arena_alloc(&mem, ((size_t)a->vals.len + 1) * sizeof(uint32_t), alignof(uint32_t), &p);
    if (e == G_OK) e = g_arena_alloc(&mem, ((size_t)b->vals.len + 1) * sizeof(uint32_t), alignof(uint32_t), &q);
    if (e != G_OK) goto out;
    memset(p, 0xff, ((size_t)a->vals.len + 1) * sizeof(uint32_t));
    memset(q, 0xff, ((size_t)b->vals.len + 1) * sizeof(uint32_t));
    pair w = {.a = a, .b = b, .na = p, .nb = q};
    same s = same_decls(&w) ? SAME_YES : SAME_UNSURE;
    for (uint32_t i = 0; i < a->syms.len && s == SAME_YES; i++) {
        const g_syminfo *x = g_mod_sym(a, (g_sym){i}), *y = g_mod_sym(b, (g_sym){i});
        if (x->kind != G_SK_FUNC) continue;
        const g_regioninfo *r = g_mod_rgn(a, (g_region){x->body}), *t = g_mod_rgn(b, (g_region){y->body});
        w.start = w.next;
        s = r->nparams == t->nparams && define(&w, r->params, t->params, r->nparams) ? walk(&w, x->body, y->body) : SAME_UNSURE;
    }
    if (s != SAME_UNSURE) { *yes = s == SAME_YES; goto out; }
    g_memsink s1, s2;
    g_memsink_init(&s1, &mem);
    g_memsink_init(&s2, &mem);
    if ((e = g_print_mod(a, &s1.sink)) != G_OK || (e = g_print_mod(b, &s2.sink)) != G_OK) goto out;
    *yes = s1.len == s2.len && same_bytes(s1.data, s2.data, s1.len);
out:
    g_arena_free(&mem);
    return e;
}
