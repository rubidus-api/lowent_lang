/* m_alloc.c - the spill-everything register allocator (see m_alloc.h). */
#include "m_alloc.h"

#include "m_moves.h"

#include <string.h>

#define MAX_OPS 40 /* an aarch64 call: 16 arguments, 16 results, the target */

typedef struct {
    m_mod *m;
    const m_target *t;
    const m_func *f;
    m_func *f2;
    g_arena *a;
    uint32_t *spill; /* by vreg: its slot of f2, M_NONE for flags */
    uint32_t *at2;   /* by instruction of f: where it is in f2 */
    unsigned pool[64], npool;   /* the free integer registers, in the order they are taken */
    unsigned fpool[64], nfpool; /* the free float registers */
    g_err err;
    const char *refused;
} al;

static void *alloc(al *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err != G_OK) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(x->a, n * size, 8, &p) != G_OK) x->err = G_ERR_NOMEM;
    return p;
}

static void refuse(al *x, const char *why) {
    if (!x->refused) x->refused = why;
}

static void ok(al *x, g_err e) {
    if (x->err == G_OK && e != G_OK) x->err = e;
}

/* The bytes a move of vreg v takes. */
static unsigned bytes(const al *x, uint32_t v) { return v < x->f->vregs.len && m_func_vreg(x->f, v)->width == 16 ? 16 : 8; }
static m_loc slot_of(const al *x, uint32_t v) { return (m_loc){M_LOC_SLOT, x->spill[v]}; }

/* What the allocator does not take yet. */
static void check_input(al *x) {
    const m_func *f = x->f;
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        unsigned c = m_func_vreg(f, v)->cls;
        if (c != M_RC_INT && c != M_RC_FLOAT && c != M_RC_FLAGS) refuse(x, "a value of a class the allocator does not take");
    }
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_inst *in = m_func_inst(f, i);
        if (in->nops > MAX_OPS) refuse(x, "an instruction has more operands than the allocator takes");
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if (o->kind == M_OK_REG && o->phys) refuse(x, "physical register operands before allocation are not taken yet");
            if (o->kind == M_OK_REG && o->cons == M_C_STACK) refuse(x, "stack operands are not allocated yet");
            if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
                const m_mem *mm = m_func_mem(f, o->reg);
                if ((mm->base != M_NONE && mm->base_phys) || (mm->index != M_NONE && mm->index_phys))
                    refuse(x, "physical register operands before allocation are not taken yet");
            }
        }
    }
}

typedef struct {
    uint64_t taken; /* registers this instruction already uses */
    uint32_t mapv[2 * MAX_OPS];
    unsigned mapr[2 * MAX_OPS], nmap;   /* free uses: vreg -> register, one load each */
    unsigned lr[2 * MAX_OPS];
    uint32_t lv[2 * MAX_OPS];
    unsigned nload;                     /* loads: register <- slot of vreg */
} pick;

/* A free register of class cls for this instruction. */
static bool take(al *x, pick *p, unsigned cls, uint64_t avoid, unsigned *out) {
    const unsigned *pool = cls == M_RC_FLOAT ? x->fpool : x->pool;
    unsigned n = cls == M_RC_FLOAT ? x->nfpool : x->npool;
    for (unsigned k = 0; k < n; k++) {
        unsigned r = pool[k];
        if (!((p->taken | avoid) >> r & 1)) {
            p->taken |= 1ull << r;
            *out = r;
            return true;
        }
    }
    refuse(x, "an instruction needs more registers than the allocator has");
    return false;
}

static void load(pick *p, unsigned r, uint32_t v) {
    for (unsigned k = 0; k < p->nload; k++)
        if (p->lr[k] == r && p->lv[k] == v) return;
    p->lr[p->nload] = r;
    p->lv[p->nload++] = v;
}

/* A register holding vreg v for a use that is not fixed. */
static bool free_use(al *x, pick *p, uint32_t v, unsigned *out) {
    for (unsigned k = 0; k < p->nmap; k++)
        if (p->mapv[k] == v) {
            *out = p->mapr[k];
            return true;
        }
    if (!take(x, p, v < x->f->vregs.len ? m_func_vreg(x->f, v)->cls : M_RC_INT, 0, out)) return false;
    p->mapv[p->nmap] = v;
    p->mapr[p->nmap++] = *out;
    load(p, *out, v);
    return true;
}

static m_opnd in_reg(m_opnd o, unsigned r) {
    o.phys = 1;
    o.reg = r;
    o.cons = M_C_FIXED;
    o.fixed = (uint8_t)r;
    return o;
}

static void inst(al *x, uint32_t b, uint32_t i, bool after_cond) {
    const m_func *f = x->f;
    const m_inst *in = m_func_inst(f, i);
    const m_instdesc *d = m_desc(x->t, in->op);
    unsigned fl = d ? d->flags : 0;
    if (in->nops > MAX_OPS) return;
    /* a jump's passed values: slot to slot, all at once, right before it */
    for (uint32_t k = 0; k < in->nops && (fl & M_IF_JUMP); k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind != M_OK_BLOCK || o->nargs == 0 || o->reg >= f->blocks.len) continue;
        if (after_cond) refuse(x, "a jump after a conditional branch passes values");
        const m_block *tb = m_func_block(f, o->reg);
        m_move *mv = alloc(x, o->nargs, sizeof *mv);
        if (!mv) return;
        uint32_t n = 0;
        for (uint32_t j = 0; j < o->nargs && j < tb->nparams; j++)
            mv[n++] = (m_move){slot_of(x, m_func_pool(f, tb->params + j)), slot_of(x, m_func_pool(f, o->args + j)), bytes(x, m_func_pool(f, o->args + j)) == 16};
        const unsigned scratch[4] = {x->pool[0], x->pool[1], x->fpool[0], x->fpool[1]};
        ok(x, m_moves_emit(x->m, x->f2, b, mv, n, scratch, x->a));
    }
    pick p = {0};
    for (uint32_t k = 0; k < in->nops; k++) { /* fixed registers are spoken for first */
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_REG && o->cons == M_C_FIXED && o->fixed < 64) p.taken |= 1ull << o->fixed;
    }
    m_opnd ops[MAX_OPS];
    bool in_reg_k[MAX_OPS] = {false};
    unsigned reg_k[MAX_OPS] = {0};
    unsigned ndef = 0;
    /* uses */
    for (uint32_t k = 0; k < in->nops; k++) {
        m_opnd o = *m_func_opnd(f, in->ops + k);
        ops[k] = o;
        if (o.kind == M_OK_BLOCK) {
            ops[k].args = M_NONE;
            ops[k].nargs = 0;
        } else if (o.kind == M_OK_MEM && o.reg < f->mems.len) {
            m_mem mm = *m_func_mem(f, o.reg);
            unsigned r = 0;
            if (mm.base != M_NONE && free_use(x, &p, mm.base, &r)) mm.base = r, mm.base_phys = 1;
            if (mm.index != M_NONE && free_use(x, &p, mm.index, &r)) mm.index = r, mm.index_phys = 1;
            uint32_t mk = 0;
            ok(x, m_mem_new(x->m, x->f2, &mm, &mk));
            ops[k].reg = mk;
        } else if (o.kind == M_OK_REG && o.role == M_USE) {
            unsigned r = 0;
            if (o.cons == M_C_FIXED) {
                r = o.fixed;
                load(&p, r, o.reg);
            } else if (!free_use(x, &p, o.reg, &r)) {
                return;
            }
            ops[k] = in_reg(o, r);
            in_reg_k[k] = true;
            reg_k[k] = r;
        }
    }
    /* defs */
    for (uint32_t k = 0; k < in->nops; k++) {
        m_opnd o = *m_func_opnd(f, in->ops + k);
        if (o.kind != M_OK_REG || o.role != M_DEF) continue;
        unsigned r = 0;
        if (o.cons == M_C_FIXED) {
            r = o.fixed;
        } else if (o.cons == M_C_REUSE) {
            if (o.reuse >= in->nops || !in_reg_k[o.reuse]) {
                refuse(x, "a def reuses an operand that is not in a register");
                return;
            }
            r = reg_k[o.reuse];
        } else if (!take(x, &p, m_func_vreg(f, o.reg)->cls, o.when == M_EARLY && d ? d->clobbers : 0, &r)) {
            return;
        }
        ops[k] = in_reg(o, r);
        in_reg_k[k] = true;
        reg_k[k] = r;
        ndef++;
    }
    if (p.nload && after_cond) refuse(x, "an instruction after a conditional branch needs its operands loaded");
    if (ndef && (fl & (M_IF_TERM | M_IF_COND))) refuse(x, "a branch defines a value");
    if (x->refused || x->err != G_OK) return;
    for (unsigned k = 0; k < p.nload; k++)
        ok(x, m_move_emit(x->m, x->f2, b, (m_loc){M_LOC_REG, p.lr[k]}, slot_of(x, p.lv[k]), bytes(x, p.lv[k])));
    ok(x, m_emit(x->m, x->f2, b, in->op, in->width, in->cc, ops, in->nops, in->loc, &x->at2[i]));
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_REG && o->role == M_DEF && in_reg_k[k])
            ok(x, m_move_emit(x->m, x->f2, b, slot_of(x, o->reg), (m_loc){M_LOC_REG, reg_k[k]}, bytes(x, o->reg)));
    }
}

g_err m_alloc_spill(m_mod *m, const m_func *f, unsigned flags, g_arena *a, m_alloc_out *out) {
    if (m == nullptr || f == nullptr || a == nullptr || out == nullptr || m->target == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    al x = {.m = m, .t = m->target, .f = f, .a = a};
    bool first_cs = true;
    for (uint32_t r = 0; (flags & M_ALLOC_CALLEE_SAVED_FIRST) && r < x.t->npregs && r < 64; r++) {
        const m_pregdesc *pd = &x.t->pregs[r];
        if (pd->cls != M_RC_INT || (pd->flags & M_PR_RESERVED) || !(pd->flags & M_PR_CALLEE_SAVED)) continue;
        if (first_cs) first_cs = false; /* left to the frame */
        else x.pool[x.npool++] = r;
    }
    for (uint32_t r = 0; r < x.t->npregs && r < 64; r++) {
        const m_pregdesc *pd = &x.t->pregs[r];
        if (pd->cls == M_RC_INT && !(pd->flags & (M_PR_RESERVED | M_PR_CALLEE_SAVED))) x.pool[x.npool++] = r;
        if (pd->cls == M_RC_FLOAT && !(pd->flags & (M_PR_RESERVED | M_PR_CALLEE_SAVED))) x.fpool[x.nfpool++] = r;
    }
    if (x.npool < 2) refuse(&x, "the target has fewer than two free integer registers");
    check_input(&x);
    ok(&x, m_func_new(m, f->sym, &x.f2));
    if (x.err != G_OK) return x.err;
    out->f2 = x.f2;
    for (uint32_t b = 1; b < f->blocks.len; b++) {
        uint32_t nb = 0;
        ok(&x, m_block_new(m, x.f2, &nb));
    }
    for (uint32_t b = 0; b < f->blocks.len && x.err == G_OK; b++) m_func_block(x.f2, b)->cold = m_func_block(f, b)->cold;
    x.spill = alloc(&x, f->vregs.len, sizeof *x.spill);
    x.at2 = alloc(&x, f->insts.len, sizeof *x.at2);
    out->param_loc = alloc(&x, f->pool.len, sizeof *out->param_loc);
    if (x.err != G_OK) return x.err;
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        uint32_t n = 0;
        ok(&x, m_vreg_new(m, x.f2, (m_rclass)m_func_vreg(f, v)->cls, m_func_vreg(f, v)->width, &n));
    }
    for (uint32_t s = 0; s < f->slots.len; s++) { /* the same slots, argument areas as such */
        uint32_t n = 0;
        ok(&x, m_slot_new(m, x.f2, m_func_slot(f, s)->size, m_func_slot(f, s)->align, &n));
        if (x.err == G_OK) m_func_slot(x.f2, n)->kind = m_func_slot(f, s)->kind;
    }
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        x.spill[v] = M_NONE;
        if (m_func_vreg(f, v)->cls != M_RC_FLAGS) ok(&x, m_slot_new(m, x.f2, bytes(&x, v), bytes(&x, v), &x.spill[v]));
    }
    for (uint32_t i = 0; i < f->insts.len; i++) x.at2[i] = M_NONE;
    for (uint32_t b = 0; b < f->blocks.len && x.err == G_OK; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t v = m_func_pool(f, bk->params + j);
            out->param_loc[bk->params + j] = v < f->vregs.len && x.spill[v] != M_NONE ? slot_of(&x, v) : (m_loc){M_LOC_NONE, 0};
        }
        if (x.refused) continue;
        bool after_cond = false;
        for (uint32_t i = bk->first; i != M_NONE && !x.refused && x.err == G_OK; i = m_func_inst(f, i)->next) {
            inst(&x, b, i, after_cond);
            const m_instdesc *d = m_desc(x.t, m_func_inst(f, i)->op);
            after_cond = d && (d->flags & M_IF_COND);
        }
    }
    if (x.err != G_OK) return x.err;
    out->origin = alloc(&x, x.f2->insts.len, sizeof *out->origin);
    if (x.err != G_OK) return x.err;
    for (uint32_t i = 0; i < x.f2->insts.len; i++) out->origin[i] = M_NONE;
    for (uint32_t i = 0; i < f->insts.len; i++)
        if (x.at2[i] != M_NONE) out->origin[x.at2[i]] = i;
    out->refused = x.refused;
    return G_OK;
}
