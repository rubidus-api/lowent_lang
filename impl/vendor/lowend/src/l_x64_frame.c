/* l_x64_frame.c - the x86-64 stack frame (see l_x64_frame.h). */
#include "l_x64_frame.h"

#include "l_late.h"
#include "l_x64.h"
#include "t_x64.h"

#include <string.h>

#define PAGE 4096u
#define MAX_FRAME (256u * 1024u)
#define MAX_ALIGN 4096u
#define PROBE_OVER 2048u /* frames larger than this drop a page at a time */

static const unsigned saveable[] = {T_RBX, T_R12, T_R13, T_R14, T_R15, T_RSI, T_RDI}; /* the last two on Windows */
#define NSAVE (sizeof saveable / sizeof saveable[0])

typedef struct {
    m_mod *m;
    const m_func *f2;
    m_func *f3;
    g_arena *a;
    int64_t *off;   /* by slot: its place from its base */
    uint8_t *base;  /* by slot: T_RBP or T_RBX */
    unsigned saved[NSAVE], nsaved;
    uint64_t below;  /* bytes rsp drops below rbp for the slots under 16 and the saves */
    uint64_t above;  /* bytes of the aligned slots above rbx */
    uint64_t out;    /* bytes of the outgoing argument area at the bottom, at rsp */
    uint32_t amax;   /* their largest alignment, 0 when none */
    bool probe;
    bool win;        /* the prologue Windows' unwinder can describe */
    unsigned pad;    /* there: 8 when the pushes leave rsp off 16 */
    uint32_t flags;
    g_err err;
    const char *refused;
} fr;

static void ok(fr *x, g_err e) {
    if (x->err == G_OK && e != G_OK) x->err = e;
}

static void refuse(fr *x, const char *why) {
    if (!x->refused) x->refused = why;
}

static void *alloc(fr *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err != G_OK) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(x->a, n * size, 8, &p) != G_OK) x->err = G_ERR_NOMEM;
    return p;
}

static uint64_t up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

static void emit(fr *x, uint32_t b, unsigned op, unsigned w, const m_opnd *ops, uint32_t n, uint32_t loc) {
    ok(x, m_emit(x->m, x->f3, b, op, w, 0, ops, n, loc, nullptr));
}

static void cfi(fr *x, uint32_t b, m_cfi kind, int64_t p, int64_t q) {
    m_opnd ops[2] = {m_imm(p), m_imm(q)};
    ok(x, m_emit(x->m, x->f3, b, M_OP_CFI, 0, kind, ops, m_cfi_nops(kind), M_NONE, nullptr));
}

static m_opnd rbp_mem(fr *x, int64_t disp) {
    m_mem mm = {.base = T_RBP, .index = M_NONE, .base_phys = 1, .scale = 1, .disp = (int32_t)disp, .sym = M_NONE, .slot = M_NONE};
    uint32_t k = 0;
    ok(x, m_mem_new(x->m, x->f3, &mm, &k));
    return m_memop(k);
}

static m_opnd rsp_mem(fr *x) {
    m_mem mm = {.base = T_RSP, .index = M_NONE, .base_phys = 1, .scale = 1, .disp = 0, .sym = M_NONE, .slot = M_NONE};
    uint32_t k = 0;
    ok(x, m_mem_new(x->m, x->f3, &mm, &k));
    return m_memop(k);
}

/* rsp -= n, a page at a time with a store to each when the frame probes. */
static void drop(fr *x, uint32_t b, uint64_t n) {
    while (n > 0) {
        uint64_t c = x->probe && n > PAGE ? PAGE : n;
        emit(x, b, T_X64_SUB, 8, (const m_opnd[]){m_preg(T_RSP, M_DEF), m_preg(T_RSP, M_USE), m_imm((int64_t)c)}, 3, M_NONE);
        if (x->probe) emit(x, b, T_X64_MOV, 8, (const m_opnd[]){rsp_mem(x), m_imm(0)}, 2, M_NONE);
        n -= c;
    }
}

/* Where the callee-saved registers are kept: rbp - 8, rbp - 16, ... */
static int64_t save_at(unsigned k) { return -8 * ((int64_t)k + 1); }

/* On Windows the unwinder knows a prologue by a few steps: pushes, one drop, the frame register. So
 * the registers are pushed before rbp is set, and what drops rsp after that is the body's business:
 * the unwinder takes rsp back from rbp. */
static void win_prologue(fr *x, uint32_t b) {
    emit(x, b, T_X64_PUSH, 8, (const m_opnd[]){m_preg(T_RBP, M_USE)}, 1, M_NONE);
    cfi(x, b, M_CFI_SEH_PUSH, T_RBP, 0);
    for (unsigned k = 0; k < x->nsaved; k++) {
        emit(x, b, T_X64_PUSH, 8, (const m_opnd[]){m_preg(x->saved[k], M_USE)}, 1, M_NONE);
        cfi(x, b, M_CFI_SEH_PUSH, x->saved[k], 0);
    }
    if (x->pad) {
        emit(x, b, T_X64_SUB, 8, (const m_opnd[]){m_preg(T_RSP, M_DEF), m_preg(T_RSP, M_USE), m_imm(x->pad)}, 3, M_NONE);
        cfi(x, b, M_CFI_SEH_ALLOC, x->pad, 0);
    }
    emit(x, b, T_X64_MOV, 8, (const m_opnd[]){m_preg(T_RBP, M_DEF), m_preg(T_RSP, M_USE)}, 2, M_NONE);
    cfi(x, b, M_CFI_SEH_FRAME, T_RBP, 0);
    cfi(x, b, M_CFI_SEH_END, 0, 0);
    drop(x, b, x->below);
}

static void sysv_prologue(fr *x, uint32_t b) {
    emit(x, b, T_X64_PUSH, 8, (const m_opnd[]){m_preg(T_RBP, M_USE)}, 1, M_NONE);
    cfi(x, b, M_CFI_DEF_CFA_OFFSET, 16, 0);
    cfi(x, b, M_CFI_OFFSET, T_RBP, -16);
    emit(x, b, T_X64_MOV, 8, (const m_opnd[]){m_preg(T_RBP, M_DEF), m_preg(T_RSP, M_USE)}, 2, M_NONE);
    cfi(x, b, M_CFI_DEF_CFA_REGISTER, T_RBP, 0);
    drop(x, b, x->below);
    for (unsigned k = 0; k < x->nsaved; k++) {
        emit(x, b, T_X64_MOV, 8, (const m_opnd[]){rbp_mem(x, save_at(k)), m_preg(x->saved[k], M_USE)}, 2, M_NONE);
        cfi(x, b, M_CFI_OFFSET, x->saved[k], save_at(k) - 16); /* the frame address is rbp + 16 */
    }
}

/* Enough for a call that does not come back: rsp at 16, and where the frame address is. */
static void light(fr *x, uint32_t b) {
    emit(x, b, T_X64_PUSH, 8, (const m_opnd[]){m_preg(T_RBP, M_USE)}, 1, M_NONE);
    cfi(x, b, M_CFI_DEF_CFA_OFFSET, 16, 0);
}

static void prologue(fr *x, uint32_t b) {
    if (x->win) win_prologue(x, b);
    else sysv_prologue(x, b);
    if (x->amax) { /* the aligned slots: rsp down to their alignment, then rbx is their base */
        emit(x, b, T_X64_AND, 8, (const m_opnd[]){m_preg(T_RSP, M_DEF), m_preg(T_RSP, M_USE), m_imm(-(int64_t)x->amax)}, 3, M_NONE);
        emit(x, b, T_X64_MOV, 8, (const m_opnd[]){rsp_mem(x), m_imm(0)}, 2, M_NONE);
        drop(x, b, x->above);
        emit(x, b, T_X64_MOV, 8, (const m_opnd[]){m_preg(T_RBX, M_DEF), m_preg(T_RSP, M_USE)}, 2, M_NONE);
        drop(x, b, x->out); /* the outgoing area below the aligned slots */
    }
}

static void epilogue(fr *x, uint32_t b, uint32_t loc) {
    if (x->win) { /* the one shape the unwinder takes for an epilogue: lea to rsp, pops, ret or jmp */
        emit(x, b, T_X64_LEA, 8, (const m_opnd[]){m_preg(T_RSP, M_DEF), rbp_mem(x, x->pad)}, 2, loc);
        for (unsigned k = x->nsaved; k-- > 0;) emit(x, b, T_X64_POP, 8, (const m_opnd[]){m_preg(x->saved[k], M_DEF)}, 1, loc);
        emit(x, b, T_X64_POP, 8, (const m_opnd[]){m_preg(T_RBP, M_DEF)}, 1, loc);
        return;
    }
    cfi(x, b, M_CFI_REMEMBER, 0, 0);
    for (unsigned k = 0; k < x->nsaved; k++)
        emit(x, b, T_X64_MOV, 8, (const m_opnd[]){m_preg(x->saved[k], M_DEF), rbp_mem(x, save_at(k))}, 2, loc);
    emit(x, b, T_X64_MOV, 8, (const m_opnd[]){m_preg(T_RSP, M_DEF), m_preg(T_RBP, M_USE)}, 2, loc);
    emit(x, b, T_X64_POP, 8, (const m_opnd[]){m_preg(T_RBP, M_DEF)}, 1, loc);
    cfi(x, b, M_CFI_DEF_CFA, T_RSP, 8);
}

/* The registers f2 names, and what the frame cannot take. */
static void scan(fr *x) {
    const m_func *f = x->f2;
    uint64_t named = 0;
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_inst *in = m_func_inst(f, i);
        const m_instdesc *d = m_desc(x->m->target, in->op);
        if (d) named |= d->clobbers;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if (o->kind == M_OK_REG && o->phys && o->reg < 64) named |= 1ull << o->reg;
            if (o->kind == M_OK_REG && !o->phys) refuse(x, "the function is not allocated");
            if (o->kind != M_OK_MEM) continue;
            const m_mem *mm = m_func_mem(f, o->reg);
            if (mm->base != M_NONE && mm->base < 64) named |= 1ull << mm->base;
            if (mm->index != M_NONE && mm->index < 64) named |= 1ull << mm->index;
            if (mm->slot != M_NONE && mm->base != M_NONE) refuse(x, "a slot reference with a base register");
        }
    }
    if (named & ((1ull << T_RBP) | (1ull << T_RSP))) refuse(x, "the function names rbp or rsp itself");
    bool rbx_base = x->amax != 0;
    if (rbx_base && (named & (1ull << T_RBX))) refuse(x, "the function uses rbx, which its aligned slots need");
    if ((x->flags & L_F_PRESERVE_NONE) && !x->win) named &= ~L_X64_PN_FREE;
    for (unsigned k = 0; k < (x->win ? NSAVE : NSAVE - 2); k++)
        if ((named & (1ull << saveable[k])) || (saveable[k] == T_RBX && rbx_base)) x->saved[x->nsaved++] = saveable[k];
}

/* Places: slots aligned to 16 or less below the saves, largest alignment first; the others
 * above rbx, the same way. */
static void layout(fr *x) {
    const m_func *f = x->f2;
    uint32_t n = f->slots.len;
    x->off = alloc(x, n, sizeof *x->off);
    x->base = alloc(x, n, sizeof *x->base);
    if (x->err != G_OK) return;
    for (uint32_t k = 0; k < n; k++) {
        const m_slot *sl = m_func_slot(f, k);
        uint32_t al = sl->align;
        if (sl->kind == M_SLOT_ARGS_IN) { /* above the return address: where the caller stored them */
            x->off[k] = 16;
            x->base[k] = T_RBP;
        } else if (sl->kind == M_SLOT_ARGS_OUT) { /* at the bottom, where the callee finds them */
            x->off[k] = 0;
            x->base[k] = T_RSP;
            if (sl->size > MAX_FRAME) refuse(x, "a frame larger than 256 KiB (this version)");
            else x->out = up(sl->size, 16);
        } else if (al > MAX_ALIGN) {
            refuse(x, "a slot aligned to more than 4096 bytes (this version)");
        } else if (al > 16 && al > x->amax) {
            x->amax = al;
        }
    }
    if (x->refused) return;
    uint64_t below = 0, above = 0;
    for (uint32_t al = MAX_ALIGN; al >= 1; al /= 2)
        for (uint32_t k = 0; k < n; k++) {
            const m_slot *sl = m_func_slot(f, k);
            if (sl->align != al || sl->kind != M_SLOT_LOCAL) continue;
            uint64_t size = sl->size ? sl->size : 1;
            if (size > MAX_FRAME) {
                refuse(x, "a frame larger than 256 KiB (this version)");
                return;
            }
            if (al > 16) {
                above = up(above, al);
                x->off[k] = (int64_t)above;
                x->base[k] = T_RBX;
                above += size;
            } else {
                below = up(below + size, al);
                x->off[k] = -(int64_t)below;
                x->base[k] = T_RBP;
            }
        }
    x->below = below;
    x->above = x->amax ? up(above, x->amax) : 0;
}

static uint64_t keeps(const fr *x) {
    uint64_t r = 0;
    for (unsigned k = 0; k < (x->win ? NSAVE : NSAVE - 2); k++) r |= 1ull << saveable[k];
    return (x->flags & L_F_PRESERVE_NONE) && !x->win ? r & ~L_X64_PN_FREE : r;
}

static m_opnd copy_opnd(fr *x, const m_opnd *o) {
    if (o->kind != M_OK_MEM) return *o;
    m_mem mm = *m_func_mem(x->f2, o->reg);
    if (mm.slot != M_NONE) {
        int64_t d = (int64_t)mm.disp + x->off[mm.slot];
        if (d < INT32_MIN || d > INT32_MAX) refuse(x, "a slot place out of reach");
        mm.base = x->base[mm.slot];
        mm.base_phys = 1;
        mm.disp = (int32_t)d;
        mm.slot = M_NONE;
    }
    m_opnd c = *o;
    ok(x, m_mem_new(x->m, x->f3, &mm, &c.reg));
    return c;
}

/* Block b of f2 as block `at` of f3, made to have at its head what `head` says. */
static void block(fr *x, const l_late_plan_t *late, uint32_t b, uint32_t at, unsigned head) {
    const m_block *bk = m_func_block(x->f2, b);
    m_func_block(x->f3, at)->bare = late->any && (bk->bare || head != L_AT_NONE);
    bool makes = bk->makes;
    for (uint32_t i = bk->first; i != M_NONE && x->err == G_OK; i = m_func_inst(x->f2, i)->next) {
        const m_inst *in = m_func_inst(x->f2, i);
        const m_instdesc *d = m_desc(x->m->target, in->op);
        if ((head != L_AT_NONE && in->op != M_OP_ARGS) || (makes && (in->next == M_NONE || l_late_names(x->f2, in, keeps(x))))) {
            if (head == L_AT_LIGHT) light(x, at);
            else prologue(x, at);
            head = L_AT_NONE;
            makes = false;
        }
        if (d && (d->flags & M_IF_RET) && !bk->bare) epilogue(x, at, in->loc);
        m_opnd ops[64];
        if (in->nops > 64) {
            refuse(x, "an instruction with more operands than the frame copies");
            break;
        }
        for (uint32_t k = 0; k < in->nops; k++) ops[k] = copy_opnd(x, m_func_opnd(x->f2, in->ops + k));
        ok(x, m_emit(x->m, x->f3, at, in->op, in->width, in->cc, ops, in->nops, in->loc, nullptr));
    }
}

g_err l_x64_frame_ex(m_mod *m, const m_func *f2, uint32_t flags, g_arena *a, l_frame_out *out) {
    if (m == nullptr || f2 == nullptr || a == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    fr x = {.m = m, .f2 = f2, .a = a, .flags = flags, .win = m->target == t_x64w_target()};
    layout(&x);
    if (x.err != G_OK) return x.err;
    if (!x.refused) scan(&x);
    l_late_plan_t late = {0};
    const char *why = nullptr;
    if (!x.refused) ok(&x, l_late_plan(m, f2, keeps(&x), a, &late, &why));
    if (x.err != G_OK) return x.err;
    if (why) refuse(&x, why);
    if (late.any && x.win) refuse(&x, "a frame made late, which Windows' unwinder cannot follow");
    if (x.refused) {
        out->refused = x.refused;
        return G_OK;
    }
    /* the saves sit at the top of the frame, above the slots under 16; their area is rounded
     * to 16 so the slots below keep their alignment */
    uint64_t save_area = x.win ? 0 : up(8ull * x.nsaved, 16);
    if (x.win) { /* pushed above rbp instead, between it and the return address */
        x.pad = x.nsaved % 2 ? 8 : 0;
        for (uint32_t k = 0; k < f2->slots.len; k++)
            if (m_func_slot(f2, k)->kind == M_SLOT_ARGS_IN) x.off[k] += 8 * (int64_t)x.nsaved + x.pad;
    }
    x.below = up(x.below + save_area, 16);
    for (uint32_t k = 0; k < f2->slots.len; k++)
        if (x.base[k] == T_RBP && m_func_slot(f2, k)->kind == M_SLOT_LOCAL) x.off[k] -= (int64_t)save_area;
    if (!x.amax) x.below += x.out; /* the outgoing area is the bottom of the frame */
    uint64_t total = x.below + x.above + x.amax + (x.amax ? x.out : 0);
    if (total > MAX_FRAME) {
        out->refused = "a frame larger than 256 KiB (this version)";
        return G_OK;
    }
    x.probe = x.below > PROBE_OVER || x.amax != 0;
    out->size = total;
    out->slot_off = x.off;
    out->slot_base = x.base;
    out->save_area = save_area;
    out->below = x.below;
    out->out = x.out;

    ok(&x, m_func_new(m, f2->sym, &x.f3));
    if (x.err != G_OK) return x.err;
    out->f3 = x.f3;
    for (uint32_t b = 1; b < f2->blocks.len; b++) {
        uint32_t nb = 0;
        ok(&x, m_block_new(m, x.f3, &nb));
    }
    for (uint32_t b = 0; b < f2->blocks.len && x.err == G_OK; b++) m_func_block(x.f3, b)->cold = m_func_block(f2, b)->cold;
    uint32_t *twins = late.any ? alloc(&x, f2->blocks.len, sizeof *twins) : nullptr; /* the copies, after all of f2's */
    for (uint32_t b = 0; twins && b < f2->blocks.len && x.err == G_OK; b++) {
        if (!late.twin[b]) continue;
        ok(&x, m_block_new(m, x.f3, &twins[b]));
        if (x.err == G_OK) m_func_block(x.f3, twins[b])->cold = m_func_block(f2, b)->cold;
    }
    for (uint32_t v = 0; v < f2->vregs.len; v++) {
        uint32_t nv = 0;
        ok(&x, m_vreg_new(m, x.f3, (m_rclass)m_func_vreg(f2, v)->cls, m_func_vreg(f2, v)->width, &nv));
    }
    for (uint32_t b = 0; b < f2->blocks.len && x.err == G_OK && !x.refused; b++) {
        const bool twin = late.any && late.twin[b];
        unsigned head = late.any ? late.at[b] : b == f2->entry ? L_AT_HEAD : L_AT_NONE;
        if (twin) { /* what comes with a frame goes to b as it is, the rest to a copy */
            block(&x, &late, b, twins[b], head);
            head = L_AT_NONE;
        }
        block(&x, &late, b, b, head);
    }
    for (uint32_t b = 0; twins && b < f2->blocks.len && x.err == G_OK; b++) {
        if (!m_func_block(f2, b)->bare) continue;
        for (uint32_t i = m_func_block(x.f3, b)->first; i != M_NONE; i = m_func_inst(x.f3, i)->next)
            for (uint32_t k = 0; k < m_func_inst(x.f3, i)->nops; k++) {
                m_opnd *o = m_func_opnd(x.f3, m_func_inst(x.f3, i)->ops + k);
                if (o->kind == M_OK_BLOCK && late.twin[o->reg]) o->reg = twins[o->reg];
            }
    }
    out->refused = x.refused;
    return x.err;
}

g_err l_x64_frame(m_mod *m, const m_func *f2, g_arena *a, l_frame_out *out) {
    return l_x64_frame_ex(m, f2, 0, a, out);
}
