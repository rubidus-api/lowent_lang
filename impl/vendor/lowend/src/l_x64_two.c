/* l_x64_two.c - which operand of a two-address instruction is overwritten (see l_x64_two.h). */
#include "l_x64_two.h"

#include "m_live.h"
#include "t_x64.h"

#include <string.h>

/* An operand any register will do for: what the lowering gives a value it does not fix. */
static bool plain(const m_opnd *o) { return o->kind == M_OK_REG && o->role == M_USE && !o->phys && o->cons == M_C_REG; }

/* Whether in is `r = op a, b` with r over a, and op one of those looked at here. */
static bool two_address(const m_func *f, const m_inst *in) {
    switch (in->op) {
    case T_X64_ADD: case T_X64_SUB: case T_X64_AND: case T_X64_OR: case T_X64_XOR: case T_X64_IMUL: break;
    default: return false;
    }
    if (in->nops < 3) return false;
    const m_opnd *r = m_func_opnd(f, in->ops);
    return r->kind == M_OK_REG && r->role == M_DEF && !r->phys && r->cons == M_C_REUSE && r->reuse == 1 && plain(r + 1);
}

static g_err rewrite(m_mod *m, m_func *f, const m_live *l, const bool *param) {
    for (uint32_t i = 0; i < f->insts.len; i++) {
        m_inst *in = m_func_inst(f, i);
        if (!two_address(f, in)) continue;
        m_opnd *o = m_func_opnd(f, in->ops);
        uint32_t after = m_pos(l->inst_slot[i], 3), a = o[1].reg;
        bool sub = in->op == T_X64_SUB, two = plain(&o[2]), a_on = m_live_at(l, a, after);
        if (two && !sub) {
            uint32_t b = o[2].reg;
            if (!m_live_at(l, b, after) && (a_on || (param[b] && !param[a]))) {
                m_opnd t = o[1];
                o[1] = o[2];
                o[2] = t;
                continue;
            }
        }
        /* a fourth operand is the flags; narrow adds would need a lea that keeps the upper bits */
        if (!a_on || in->nops != 3 || in->width < 4 || (sub && two) || (in->op != T_X64_ADD && !sub)) continue;
        m_mem mm = {.base = a, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = M_NONE};
        if (two) {
            mm.index = o[2].reg;
        } else {
            int64_t k = o[2].kind == M_OK_IMM ? sub ? -o[2].imm : o[2].imm : INT64_MAX;
            if (k < INT32_MIN || k > INT32_MAX) continue;
            mm.disp = (int32_t)k;
        }
        uint32_t mk;
        g_err e = m_mem_new(m, f, &mm, &mk);
        if (e != G_OK) return e;
        o[0] = m_def(o[0].reg, M_C_REG);
        o[1] = m_memop(mk);
        in->op = T_X64_LEA;
        in->nops = 2;
    }
    return G_OK;
}

g_err l_x64_two(m_mod *m, m_func *f) {
    bool any = false;
    for (uint32_t i = 0; i < f->insts.len && !any; i++) any = two_address(f, m_func_inst(f, i));
    if (!any) return G_OK;
    g_arena tmp;
    g_arena_init(&tmp, 0);
    m_live l;
    void *p = nullptr;
    g_err e = m_live_build(m, f, &tmp, &l);
    if (e == G_OK) e = g_arena_alloc(&tmp, (size_t)f->vregs.len + 1, 1, &p);
    if (e == G_OK) {
        bool *param = p;
        memset(param, 0, (size_t)f->vregs.len + 1);
        for (uint32_t b = 0; b < f->blocks.len; b++) {
            const m_block *bk = m_func_block(f, b);
            for (uint32_t j = 0; j < bk->nparams; j++) param[m_func_pool(f, bk->params + j)] = true;
        }
        e = rewrite(m, f, &l, param);
    }
    g_arena_free(&tmp);
    return e;
}
