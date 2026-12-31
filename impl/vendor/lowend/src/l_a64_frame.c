/* l_a64_frame.c - the aarch64 stack frame (see l_a64_frame.h). */
#include "l_a64_frame.h"

#include "l_late.h"
#include "t_a64.h"

#include <string.h>

#define PAGE 4096u
#define MAX_FRAME (256u * 1024u)
#define MAX_ALIGN 4096u
#define PROBE_OVER 2048u /* frames larger than this drop a page at a time */
#define WHY_LARGE "a frame larger than 256 KiB (this version)"

typedef struct {
    m_mod *m;
    const m_func *f2;
    m_func *f3;
    g_arena *a;
    int64_t *off;  /* by slot: its place from its base */
    uint8_t *base; /* by slot: A_SP or A_X29 */
    unsigned saved[A_X28 - A_X19 + 1], nsaved;
    uint64_t save_area; /* bytes right below x29 that keep them */
    uint64_t room;      /* bytes of the slots, from sp up */
    uint32_t amax;      /* the largest alignment past 16, 0 when none */
    uint32_t loc;       /* the instruction being copied */
    bool probe;
    bool still;         /* sp stays at x29 */
    bool none;          /* no frame at all: nothing to keep, no slot, no call */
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

#define E(x, b, op, w, ...)                                                                 \
    ok(x, m_emit((x)->m, (x)->f3, b, T_A64_##op, w, 0, (const m_opnd[]){__VA_ARGS__},       \
                 sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd), (x)->loc, nullptr))
#define U(r) m_preg(r, M_USE)
#define D(r) m_preg(r, M_DEF)

static void cfi(fr *x, uint32_t b, m_cfi kind, int64_t p, int64_t q) {
    m_opnd ops[2] = {m_imm(p), m_imm(q)};
    ok(x, m_emit(x->m, x->f3, b, M_OP_CFI, 0, kind, ops, m_cfi_nops(kind), M_NONE, nullptr));
}

static m_opnd mem(fr *x, unsigned base, int64_t disp) {
    m_mem mm = {.base = base, .index = M_NONE, .base_phys = 1, .scale = 1, .disp = (int32_t)disp, .sym = M_NONE, .slot = M_NONE};
    uint32_t k = 0;
    ok(x, m_mem_new(x->m, x->f3, &mm, &k));
    return m_memop(k);
}

/* sp -= n, a page at a time with a store to each when the frame probes. */
static void drop(fr *x, uint32_t b, uint64_t n) {
    while (n > 0) {
        uint64_t c = n > PAGE ? PAGE : n; /* sub holds 4096 and all below it */
        E(x, b, SUB, 8, D(A_SP), U(A_SP), m_imm((int64_t)c));
        if (x->probe) E(x, b, MOV, 8, mem(x, A_SP, 0), U(A_X29));
        n -= c;
    }
}

/* Where the callee-saved registers are kept: x29 - 8, x29 - 16, ... */
static int64_t save_at(unsigned k) { return -8 * ((int64_t)k + 1); }

/* Enough for a call that does not come back: x30 kept, and where the frame address is. */
static void light(fr *x, uint32_t b) {
    x->loc = M_NONE;
    ok(x, m_emit(x->m, x->f3, b, T_A64_PUSH, 0, 0, nullptr, 0, x->loc, nullptr));
    cfi(x, b, M_CFI_DEF_CFA_OFFSET, 16, 0);
    cfi(x, b, M_CFI_OFFSET, A_X29, -16);
    cfi(x, b, M_CFI_OFFSET, A_X30, -8);
}

static void prologue(fr *x, uint32_t b) {
    x->loc = M_NONE;
    if (x->none) return;
    ok(x, m_emit(x->m, x->f3, b, T_A64_PUSH, 0, 0, nullptr, 0, x->loc, nullptr));
    cfi(x, b, M_CFI_DEF_CFA_OFFSET, 16, 0);
    cfi(x, b, M_CFI_OFFSET, A_X29, -16);
    cfi(x, b, M_CFI_OFFSET, A_X30, -8);
    E(x, b, MOV, 8, D(A_X29), U(A_SP));
    cfi(x, b, M_CFI_DEF_CFA_REGISTER, A_X29, 0);
    drop(x, b, x->save_area + (x->amax ? 0 : x->room));
    for (unsigned k = 0; k < x->nsaved; k += 2) { /* by two, which the text writes as one store */
        for (unsigned j = k; j < k + 2 && j < x->nsaved; j++) E(x, b, MOV, 8, mem(x, A_X29, save_at(j)), U(x->saved[j]));
        for (unsigned j = k; j < k + 2 && j < x->nsaved; j++) cfi(x, b, M_CFI_OFFSET, x->saved[j], save_at(j) - 16); /* the frame address is x29 + 16 */
    }
    if (x->amax) { /* sp down to the alignment, then by the slots, a multiple of it */
        E(x, b, MOV, 8, D(A_X17), U(A_SP));
        E(x, b, AND, 8, D(A_SP), U(A_X17), m_imm(-(int64_t)x->amax));
        E(x, b, MOV, 8, mem(x, A_SP, 0), U(A_X29));
        drop(x, b, x->room);
    }
}

static void epilogue(fr *x, uint32_t b) {
    if (x->none) return;
    cfi(x, b, M_CFI_REMEMBER, 0, 0);
    for (unsigned k = 0; k < x->nsaved; k++) E(x, b, MOV, 8, D(x->saved[k]), mem(x, A_X29, save_at(k)));
    if (!x->still) E(x, b, MOV, 8, D(A_SP), U(A_X29));
    ok(x, m_emit(x->m, x->f3, b, T_A64_POP, 0, 0, nullptr, 0, x->loc, nullptr));
    cfi(x, b, M_CFI_DEF_CFA, A_SP, 0);
}

/* The registers f2 names, and what the frame cannot take. */
static void scan(fr *x) {
    const m_func *f = x->f2;
    uint64_t named = 0;
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_inst *in = m_func_inst(f, i);
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if (o->kind == M_OK_REG && !o->phys) refuse(x, "the function is not allocated");
            else if (o->kind == M_OK_REG && o->reg < 64) named |= 1ull << o->reg;
            if (o->kind != M_OK_MEM) continue;
            const m_mem *mm = m_func_mem(f, o->reg);
            if (mm->base != M_NONE && mm->base < 64) named |= 1ull << mm->base;
            if (mm->index != M_NONE && mm->index < 64) named |= 1ull << mm->index;
            if (mm->slot != M_NONE && (mm->base != M_NONE || mm->index != M_NONE)) refuse(x, "a slot reference with a register");
        }
    }
    if (named & ((1ull << A_X17) | (1ull << A_X29) | (1ull << A_X30) | (1ull << A_SP)))
        refuse(x, "the function names x17, x29, x30 or sp itself");
    for (unsigned r = A_X19; r <= A_X28; r++)
        if (named & (1ull << r)) x->saved[x->nsaved++] = r;
    x->save_area = up(8ull * x->nsaved, 16);
}

static bool calls(const m_func *f) {
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_instdesc *d = m_desc(t_a64_target(), m_func_inst(f, i)->op);
        if (d && (d->flags & M_IF_CALL)) return true;
    }
    return false;
}

/* Places from sp up: the outgoing area, then the locals, the largest alignment first. */
static void layout(fr *x) {
    const m_func *f = x->f2;
    uint32_t n = f->slots.len;
    x->off = alloc(x, n, sizeof *x->off);
    x->base = alloc(x, n, sizeof *x->base);
    if (x->err != G_OK) return;
    for (uint32_t k = 0; k < n; k++) {
        const m_slot *sl = m_func_slot(f, k);
        x->base[k] = sl->kind == M_SLOT_ARGS_IN ? A_X29 : A_SP;
        x->off[k] = sl->kind == M_SLOT_ARGS_IN ? 16 : 0;
        if (sl->kind == M_SLOT_ARGS_IN) continue;
        if (sl->size > MAX_FRAME) refuse(x, WHY_LARGE);
        else if (sl->kind == M_SLOT_ARGS_OUT) x->room = sl->size;
        else if (sl->align > MAX_ALIGN) refuse(x, "a slot aligned to more than 4096 bytes (this version)");
        else if (sl->align > 16 && sl->align > x->amax) x->amax = sl->align;
    }
    for (uint32_t al = MAX_ALIGN; al >= 1 && !x->refused; al /= 2)
        for (uint32_t k = 0; k < n; k++) {
            const m_slot *sl = m_func_slot(f, k);
            if (sl->align != al || sl->kind != M_SLOT_LOCAL) continue;
            x->room = up(x->room, al);
            x->off[k] = (int64_t)x->room;
            x->room += sl->size ? sl->size : 1;
            if (x->room > MAX_FRAME) {
                refuse(x, WHY_LARGE);
                return;
            }
        }
    x->room = up(x->room, x->amax ? x->amax : 16);
}

#define KEEPS (((1ull << (A_X28 - A_X19 + 1)) - 1) << A_X19)

/* Operand o of instruction in, for block b; a slot by its place, which x17 holds when the
 * instruction does not. */
static m_opnd copy_opnd(fr *x, uint32_t b, const m_inst *in, const m_opnd *o) {
    if (o->kind != M_OK_MEM) return *o;
    m_mem mm = *m_func_mem(x->f2, o->reg);
    if (mm.slot != M_NONE) {
        int64_t d = (int64_t)mm.disp + x->off[mm.slot];
        if (d < INT32_MIN || d > INT32_MAX) refuse(x, "a slot place out of reach");
        mm.base = x->base[mm.slot];
        mm.base_phys = 1;
        mm.disp = (int32_t)d;
        mm.slot = M_NONE;
        unsigned size = t_a64_mem_size(in);
        if (size ? !t_a64_reach(d, size) : !t_a64_arith_imm(d < 0 ? 0 - (uint64_t)d : (uint64_t)d)) {
            E(x, b, MOVI, 8, D(A_X17), m_imm(d));
            mm.index = A_X17;
            mm.index_phys = 1;
            mm.scale = 1;
            mm.disp = 0;
        }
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
        if ((head != L_AT_NONE && in->op != M_OP_ARGS) || (makes && (in->next == M_NONE || l_late_names(x->f2, in, KEEPS)))) {
            if (head == L_AT_LIGHT) light(x, at);
            else prologue(x, at);
            head = L_AT_NONE;
            makes = false;
        }
        x->loc = in->loc;
        if (d && (d->flags & M_IF_RET) && !bk->bare) epilogue(x, at);
        m_opnd ops[64];
        if (in->nops > 64) {
            refuse(x, "an instruction with more operands than the frame copies");
            break;
        }
        for (uint32_t k = 0; k < in->nops; k++) ops[k] = copy_opnd(x, at, in, m_func_opnd(x->f2, in->ops + k));
        ok(x, m_emit(x->m, x->f3, at, in->op, in->width, in->cc, ops, in->nops, in->loc, nullptr));
    }
}

g_err l_a64_frame(m_mod *m, const m_func *f2, uint32_t flags, g_arena *a, l_frame_out *out) {
    if (m == nullptr || f2 == nullptr || a == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    fr x = {.m = m, .f2 = f2, .a = a, .loc = M_NONE};
    layout(&x);
    if (x.err != G_OK) return x.err;
    if (!x.refused) scan(&x);
    l_late_plan_t late = {0};
    const char *why = nullptr;
    if (!x.refused) ok(&x, l_late_plan(m, f2, KEEPS, a, &late, &why));
    if (x.err != G_OK) return x.err;
    if (why) refuse(&x, why);
    uint64_t total = x.save_area + x.room + x.amax;
    x.still = (flags & L_F_ISEL) && total == 0;
    x.none = x.still && !late.any && !calls(f2);
    for (uint32_t k = 0; x.none && k < f2->slots.len; k++) /* the incoming area is where sp is */
        if (x.base[k] == A_X29) x.base[k] = A_SP, x.off[k] = 0;
    if (total > MAX_FRAME) refuse(&x, WHY_LARGE);
    out->refused = x.refused;
    if (x.refused) return G_OK;
    x.probe = total > PROBE_OVER || x.amax != 0;
    out->size = total;
    out->slot_off = x.off;
    out->slot_base = x.base;
    out->save_area = x.save_area;
    out->below = x.save_area + x.room;
    for (uint32_t k = 0; k < f2->slots.len; k++)
        if (m_func_slot(f2, k)->kind == M_SLOT_ARGS_OUT) out->out = m_func_slot(f2, k)->size;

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
