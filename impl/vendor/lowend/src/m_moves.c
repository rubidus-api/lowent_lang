/* m_moves.c - parallel moves (see m_moves.h). */
#include "m_moves.h"

#include <string.h>

#define K(kind) (1u << (kind))

uint32_t m_move_op_cls(const m_target *t, unsigned cls, unsigned width) {
    for (uint32_t k = 0; t && k < t->ninsts; k++) {
        const m_instdesc *d = &t->insts[k];
        if ((d->flags & M_IF_MOVE) && d->nops == 2 && (d->ops[0].kinds & K(M_OK_MEM)) && (d->ops[1].kinds & K(M_OK_MEM)) &&
            (d->ops[0].kinds & K(M_OK_REG)) && (d->ops[1].kinds & K(M_OK_REG)) && (d->widths & width) && d->ops[0].cls == cls &&
            d->ops[1].cls == cls)
            return M_OP_TARGET + k;
    }
    return M_NONE;
}

uint32_t m_move_op(const m_target *t) { return m_move_op_cls(t, M_RC_INT, 8); }

uint32_t m_swap_op(const m_target *t) {
    for (uint32_t k = 0; t && k < t->ninsts; k++)
        if ((t->insts[k].flags & M_IF_SWAP) && t->insts[k].nops == 4 && (t->insts[k].widths & 8)) return M_OP_TARGET + k;
    return M_NONE;
}

static g_err opnd_at(m_mod *m, m_func *f, m_loc l, m_role role, m_opnd *out) {
    if (l.kind == M_LOC_REG) {
        *out = m_preg(l.index, role);
        return G_OK;
    }
    if (l.kind != M_LOC_SLOT || l.index >= f->slots.len) return G_ERR_INVALID_ARG;
    m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = l.index};
    uint32_t k = 0;
    g_err e = m_mem_new(m, f, &mm, &k);
    if (e == G_OK) *out = m_memop(k);
    return e;
}

static bool same(m_loc a, m_loc b) { return a.kind == b.kind && a.index == b.index; }

g_err m_move_emit(m_mod *m, m_func *f, uint32_t b, m_loc dst, m_loc src, unsigned width) {
    const m_target *t = m ? m->target : nullptr;
    unsigned cls = M_RC_INT; /* the class of the register side; slot to slot is int */
    if (t && dst.kind == M_LOC_REG && dst.index < t->npregs) cls = t->pregs[dst.index].cls;
    else if (t && src.kind == M_LOC_REG && src.index < t->npregs) cls = t->pregs[src.index].cls;
    if (t && dst.kind == M_LOC_REG && src.kind == M_LOC_REG && src.index < t->npregs && t->pregs[src.index].cls != cls)
        return G_ERR_INVALID_ARG; /* no move between classes */
    uint32_t op = m_move_op_cls(t, cls, width);
    if (op == M_NONE || f == nullptr || (width != 8 && width != 16)) return G_ERR_INVALID_ARG;
    m_opnd ops[2];
    g_err e = opnd_at(m, f, dst, M_DEF, &ops[0]);
    if (e == G_OK) e = opnd_at(m, f, src, M_USE, &ops[1]);
    if (e == G_OK) e = m_emit(m, f, b, op, width, 0, ops, 2, M_NONE, nullptr);
    return e;
}

/* A slot, or a register of the integer class: what the parallel moves take. */
static bool int_or_slot(const m_target *t, m_loc l) {
    return l.kind != M_LOC_REG || (l.index < t->npregs && t->pregs[l.index].cls == M_RC_INT);
}

/* One move, through scratch when both sides are memory. */
static g_err one(m_mod *m, m_func *f, uint32_t b, m_loc dst, m_loc src, bool wide, const unsigned scratch[2]) {
    unsigned w = wide ? 16 : 8;
    if (dst.kind == M_LOC_SLOT && src.kind == M_LOC_SLOT) {
        m_loc r = {M_LOC_REG, scratch[wide]};
        g_err e = m_move_emit(m, f, b, r, src, w);
        return e == G_OK ? m_move_emit(m, f, b, dst, r, w) : e;
    }
    return m_move_emit(m, f, b, dst, src, w);
}

/* The parallel moves, cycles broken through park (a register of the cycle's class, or a slot)
 * unless all of a cycle is integer registers (swaps); slot to slot through scratch. */
static g_err moves(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, const unsigned scratch[2],
                   const m_loc park[2], bool floats, g_arena *tmp, bool *parks) {
    if (m == nullptr || f == nullptr || tmp == nullptr || (n && mv == nullptr) || b >= f->blocks.len ||
        m_move_op(m->target) == M_NONE)
        return G_ERR_INVALID_ARG;
    void *p = nullptr;
    if (n && g_arena_alloc(tmp, n * sizeof(m_move), alignof(m_move), &p) != G_OK) return G_ERR_NOMEM;
    m_move *pend = p;
    uint32_t np = 0;
    for (uint32_t k = 0; k < n; k++) {
        for (unsigned h = 0; h < (mv[k].wide ? 2u : 1u); h++) {
            m_loc s0 = {M_LOC_REG, scratch[h]};
            if (same(s0, park[h]) || same(mv[k].dst, s0) || same(mv[k].dst, park[h]) || same(mv[k].src, s0) || same(mv[k].src, park[h]))
                return G_ERR_INVALID_ARG;
        }
        if (!floats && (!int_or_slot(m->target, mv[k].dst) || !int_or_slot(m->target, mv[k].src))) return G_ERR_INVALID_ARG;
        for (uint32_t j = 0; j < k; j++)
            if (same(mv[j].dst, mv[k].dst)) return G_ERR_INVALID_ARG;
        if (!same(mv[k].dst, mv[k].src)) pend[np++] = mv[k];
    }
    uint32_t swap = m_swap_op(m->target);
    while (np) {
        /* a move whose dst no other pending move still reads */
        uint32_t pick = M_NONE;
        for (uint32_t k = 0; k < np && pick == M_NONE; k++) {
            bool read = false;
            for (uint32_t j = 0; j < np && !read; j++) read = j != k && same(pend[j].src, pend[k].dst);
            if (!read) pick = k;
        }
        if (pick != M_NONE) {
            g_err e = parks ? G_OK : one(m, f, b, pend[pick].dst, pend[pick].src, pend[pick].wide, scratch);
            if (e != G_OK) return e;
            pend[pick] = pend[--np];
            continue;
        }
        /* only cycles are left: every dst is still read */
        m_move c = pend[0];
        if (swap != M_NONE && int_or_slot(m->target, c.dst) && int_or_slot(m->target, c.src) && c.dst.kind == M_LOC_REG &&
            c.src.kind == M_LOC_REG) {
            /* swap: dst gets its value, src now holds dst's old one, which others read */
            m_opnd ops[4] = {m_preg(c.dst.index, M_DEF), m_preg(c.src.index, M_DEF), m_preg(c.dst.index, M_USE),
                             m_preg(c.src.index, M_USE)};
            g_err e = parks ? G_OK : m_emit(m, f, b, swap, 8, 0, ops, 4, M_NONE, nullptr);
            if (e != G_OK) return e;
            pend[0] = pend[--np];
            for (uint32_t j = 0; j < np; j++) { /* the two values traded places */
                if (same(pend[j].src, c.dst)) pend[j].src = c.src;
                else if (same(pend[j].src, c.src)) pend[j].src = c.dst;
            }
            continue;
        }
        /* keep dst's old value in park; its readers read it there */
        if (parks) {
            *parks = true;
            return G_OK;
        }
        bool wide = false; /* as its readers read it */
        for (uint32_t j = 0; j < np; j++) wide |= pend[j].wide && same(pend[j].src, c.dst);
        m_loc pk = park[wide];
        if (pk.kind == M_LOC_NONE) return G_ERR_INVALID_ARG;
        g_err e = one(m, f, b, pk, c.dst, wide, scratch);
        if (e != G_OK) return e;
        for (uint32_t j = 0; j < np; j++)
            if (same(pend[j].src, c.dst)) pend[j].src = pk;
    }
    return G_OK;
}

g_err m_moves_emit(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, const unsigned *scratch, g_arena *tmp) {
    if (scratch == nullptr || scratch[0] == scratch[1]) return G_ERR_INVALID_ARG;
    bool wide = false;
    for (uint32_t k = 0; mv && k < n; k++) wide |= mv[k].wide;
    const unsigned s[2] = {scratch[0], wide ? scratch[2] : M_P_NONE};
    const m_loc park[2] = {{M_LOC_REG, scratch[1]}, {wide ? M_LOC_REG : M_LOC_NONE, wide ? scratch[3] : 0}};
    return moves(m, f, b, mv, n, s, park, false, tmp, nullptr);
}

g_err m_moves_park(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, unsigned scratch, unsigned wscratch,
                   m_loc park, g_arena *tmp) {
    return moves(m, f, b, mv, n, (const unsigned[2]){scratch, wscratch}, (const m_loc[2]){park, park}, true, tmp, nullptr);
}

g_err m_moves_parks(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, unsigned scratch, g_arena *tmp, bool *parks) {
    if (parks == nullptr) return G_ERR_INVALID_ARG;
    *parks = false;
    const m_loc none[2] = {{M_LOC_NONE, 0}, {M_LOC_NONE, 0}};
    return moves(m, f, b, mv, n, (const unsigned[2]){scratch, M_P_NONE}, none, true, tmp, parks);
}
