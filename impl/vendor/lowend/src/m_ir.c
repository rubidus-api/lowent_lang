/* m_ir.c - M-IR data and builder (see m_ir.h). */
#include "m_ir.h"

#include <stdalign.h>
#include <string.h>

g_err m_mod_init(m_mod *m, const m_target *t) {
    if (m == nullptr || t == nullptr || t->npregs > 64) return G_ERR_INVALID_ARG;
    memset(m, 0, sizeof *m);
    g_arena_init(&m->arena, 0);
    m->target = t;
    g_vec_init(&m->syms, sizeof(m_sym), alignof(m_sym));
    g_vec_init(&m->funcs, sizeof(m_func *), alignof(m_func *));
    return G_OK;
}

void m_mod_free(m_mod *m) {
    if (m == nullptr) return;
    g_arena_free(&m->arena);
    memset(m, 0, sizeof *m);
}

g_err m_mod_sym(m_mod *m, const char *name, size_t len, m_symkind kind, uint32_t *out) {
    if (m == nullptr || (name == nullptr && len > 0) || kind > M_SK_EXTERN) return G_ERR_INVALID_ARG;
    if (len > G_INDEX_MAX) return G_ERR_OVERFLOW;
    void *p;
    g_err e = g_arena_alloc(&m->arena, len + 1, 1, &p);
    if (e != G_OK) return e;
    if (len > 0) memcpy(p, name, len);
    m_sym s = {p, (uint32_t)len, (uint8_t)kind, false, nullptr, 0, 0, nullptr, 0};
    return g_vec_push(&m->syms, &m->arena, &s, out);
}

g_err m_mod_data(m_mod *m, const char *name, size_t len, const void *bytes, uint32_t n, uint32_t align, uint32_t *out) {
    if (m == nullptr || out == nullptr || (n > 0 && bytes == nullptr) || align == 0 || (align & (align - 1)) != 0)
        return G_ERR_INVALID_ARG;
    void *p = nullptr;
    if (n > 0) {
        g_err e = g_arena_alloc(&m->arena, n, 1, &p);
        if (e != G_OK) return e;
        memcpy(p, bytes, n);
    }
    uint32_t k = 0;
    g_err e = m_mod_sym(m, name, len, M_SK_DATA, &k);
    if (e != G_OK) return e;
    m_sym *s = g_vec_at(&m->syms, k);
    s->local = true, s->bytes = p, s->nbytes = n, s->align = align;
    *out = k;
    return G_OK;
}

g_err m_mod_dist(m_mod *m, uint32_t sym, const m_dist *d, uint32_t n) {
    if (m == nullptr || sym >= m->syms.len || (n > 0 && d == nullptr)) return G_ERR_INVALID_ARG;
    m_sym *s = g_vec_at(&m->syms, sym);
    if (!s->local) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < n; k++)
        if (d[k].at % 4 || s->nbytes < 4 || d[k].at > s->nbytes - 4 || (k && d[k].at <= d[k - 1].at) || d[k].to >= sym ||
            !((const m_sym *)g_vec_at(&m->syms, d[k].to))->local)
            return G_ERR_INVALID_ARG;
    void *p = nullptr;
    if (n > 0) {
        g_err e = g_arena_alloc(&m->arena, n * sizeof *d, alignof(m_dist), &p);
        if (e != G_OK) return e;
        memcpy(p, d, n * sizeof *d);
    }
    s->dist = p, s->ndist = n;
    return G_OK;
}

g_err m_func_new(m_mod *m, uint32_t sym, m_func **out) {
    if (m == nullptr || out == nullptr || sym >= m->syms.len) return G_ERR_INVALID_ARG;
    void *p;
    g_err e = g_arena_alloc(&m->arena, sizeof(m_func), alignof(m_func), &p);
    if (e != G_OK) return e;
    m_func *f = p;
    f->sym = sym;
    g_vec_init(&f->blocks, sizeof(m_block), alignof(m_block));
    g_vec_init(&f->insts, sizeof(m_inst), alignof(m_inst));
    g_vec_init(&f->opnds, sizeof(m_opnd), alignof(m_opnd));
    g_vec_init(&f->vregs, sizeof(m_vreg), alignof(m_vreg));
    g_vec_init(&f->mems, sizeof(m_mem), alignof(m_mem));
    g_vec_init(&f->slots, sizeof(m_slot), alignof(m_slot));
    g_vec_init(&f->pool, sizeof(uint32_t), alignof(uint32_t));
    e = m_block_new(m, f, &f->entry);
    if (e == G_OK) e = g_vec_push(&m->funcs, &m->arena, &f, nullptr);
    if (e != G_OK) return e;
    *out = f;
    return G_OK;
}

static bool width_ok(unsigned w) { return w == 0 || w == 1 || w == 2 || w == 4 || w == 8 || w == 16; }

g_err m_vreg_new(m_mod *m, m_func *f, m_rclass cls, unsigned width, uint32_t *out) {
    if (m == nullptr || f == nullptr || cls >= M_RC_COUNT || !width_ok(width)) return G_ERR_INVALID_ARG;
    m_vreg v = {(uint8_t)cls, (uint8_t)width};
    return g_vec_push(&f->vregs, &m->arena, &v, out);
}

g_err m_block_new(m_mod *m, m_func *f, uint32_t *out) {
    if (m == nullptr || f == nullptr) return G_ERR_INVALID_ARG;
    m_block b = {.params = M_NONE, .first = M_NONE, .last = M_NONE};
    return g_vec_push(&f->blocks, &m->arena, &b, out);
}

/* Parameters are appended to the pool; a block's parameters must be added together, before
 * any other block's, so they stay consecutive. */
g_err m_block_param(m_mod *m, m_func *f, uint32_t block, uint32_t vreg) {
    if (m == nullptr || f == nullptr || block >= f->blocks.len || vreg >= f->vregs.len) return G_ERR_INVALID_ARG;
    m_block *b = m_func_block(f, block);
    if (b->nparams > 0 && b->params + b->nparams != f->pool.len) return G_ERR_INVALID_ARG;
    uint32_t at;
    g_err e = g_vec_push(&f->pool, &m->arena, &vreg, &at);
    if (e != G_OK) return e;
    b = m_func_block(f, block);
    if (b->nparams == 0) b->params = at;
    b->nparams++;
    return G_OK;
}

g_err m_slot_new(m_mod *m, m_func *f, uint64_t size, uint32_t align, uint32_t *out) {
    if (m == nullptr || f == nullptr) return G_ERR_INVALID_ARG;
    m_slot s = {size, align, M_SLOT_LOCAL};
    return g_vec_push(&f->slots, &m->arena, &s, out);
}

g_err m_slot_args(m_mod *m, m_func *f, m_slotkind kind, uint64_t size, uint32_t *out) {
    if (m == nullptr || f == nullptr || (kind != M_SLOT_ARGS_IN && kind != M_SLOT_ARGS_OUT)) return G_ERR_INVALID_ARG;
    m_slot s = {size, 8, (uint8_t)kind};
    return g_vec_push(&f->slots, &m->arena, &s, out);
}

g_err m_mem_new(m_mod *m, m_func *f, const m_mem *mem, uint32_t *out) {
    if (m == nullptr || f == nullptr || mem == nullptr) return G_ERR_INVALID_ARG;
    return g_vec_push(&f->mems, &m->arena, mem, out);
}

g_err m_values(m_mod *m, m_func *f, const uint32_t *vregs, uint32_t n, uint32_t *first) {
    if (m == nullptr || f == nullptr || first == nullptr || (n > 0 && vregs == nullptr)) return G_ERR_INVALID_ARG;
    *first = n ? f->pool.len : M_NONE;
    for (uint32_t k = 0; k < n; k++) {
        g_err e = g_vec_push(&f->pool, &m->arena, &vregs[k], nullptr);
        if (e != G_OK) return e;
    }
    return G_OK;
}

g_err m_emit(m_mod *m, m_func *f, uint32_t block, unsigned op, unsigned width, unsigned cc, const m_opnd *ops,
             uint32_t nops, uint32_t loc, uint32_t *out) {
    if (m == nullptr || f == nullptr || block >= f->blocks.len || op > UINT16_MAX || width > UINT8_MAX ||
        cc > UINT8_MAX || (nops > 0 && ops == nullptr))
        return G_ERR_INVALID_ARG;
    m_inst in = {(uint16_t)op, (uint8_t)width, (uint8_t)cc, f->opnds.len, nops, M_NONE, loc};
    for (uint32_t k = 0; k < nops; k++) {
        g_err e = g_vec_push(&f->opnds, &m->arena, &ops[k], nullptr);
        if (e != G_OK) return e;
    }
    uint32_t at;
    g_err e = g_vec_push(&f->insts, &m->arena, &in, &at);
    if (e != G_OK) return e;
    m_block *b = m_func_block(f, block);
    if (b->last == M_NONE) b->first = at;
    else m_func_inst(f, b->last)->next = at;
    b->last = at;
    b->ninsts++;
    if (out) *out = at;
    return G_OK;
}
