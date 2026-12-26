/* m_print.c - M-IR as text, for people and golden files.
 *
 *   func @name
 *     slot s0 size=16 align=8
 *     slot s1 args_in size=16 align=8      (an argument area: args_in or args_out)
 *   b0:
 *     args def v0:i64 @rdi, def v1:i64 @rsi
 *     add.64 def v2:i64 ^0, use v0 reg, use v1 any
 *     cmp.64 use v2 reg, $10, def v3:flags
 *     jcc.l b1, use v3
 *     jmp b2(v2)
 *   b1(v4:i64):
 *
 * An operand is `def` or `use` (`.early` on a def, `.late` on a use when not the usual time),
 * then the register: vN (with its class and width where defined: iN, fN, flags) or %preg;
 * then the constraint: any, reg, stack, @preg (fixed), ^k (reuse operand k). A preg operand
 * fixed to itself shows no constraint. Immediates are $n, memory [base + index*scale + disp]
 * with @sym or sK as the base when pc-relative or a slot, branch targets bK(values), symbols
 * @name. ` !k` ends a line with a location number. There is no reader: the text is output.
 */
#include "m_ir.h"

static const char *cls_letter(unsigned cls) { return cls == M_RC_FLOAT ? "f" : "i"; }

static void put_vreg_type(g_sink *o, const m_vreg *v) {
    if (v->cls == M_RC_FLAGS) {
        g_put(o, ":flags");
        return;
    }
    g_put(o, ":");
    g_put(o, cls_letter(v->cls));
    g_put_u64(o, (uint64_t)v->width * 8);
}

static void put_preg(g_sink *o, const m_target *t, uint32_t p) {
    g_put(o, "%");
    g_put(o, p < t->npregs ? t->pregs[p].name : "?");
}

static void put_reg(g_sink *o, const m_target *t, const m_func *f, uint32_t r, bool phys, bool typed) {
    if (phys) {
        put_preg(o, t, r);
        return;
    }
    g_put(o, "v");
    g_put_u64(o, r);
    if (typed && r < f->vregs.len) put_vreg_type(o, m_func_vreg(f, r));
}

static void put_values(g_sink *o, const m_func *f, uint32_t first, uint32_t n, bool typed) {
    if (n > f->pool.len || first > f->pool.len - n) {
        g_put(o, "(?)");
        return;
    }
    g_put(o, "(");
    for (uint32_t k = 0; k < n; k++) {
        if (k) g_put(o, ", ");
        uint32_t at = first + k;
        uint32_t v = at < f->pool.len ? m_func_pool(f, at) : M_NONE;
        g_put(o, "v");
        g_put_u64(o, v);
        if (typed && v < f->vregs.len) put_vreg_type(o, m_func_vreg(f, v));
    }
    g_put(o, ")");
}

static void put_mem(g_sink *o, const m_mod *m, const m_func *f, uint32_t i) {
    if (i >= f->mems.len) {
        g_put(o, "[?]");
        return;
    }
    const m_mem *x = m_func_mem(f, i);
    const m_target *t = m->target;
    g_put(o, "[");
    bool any = false;
    if (x->sym != M_NONE) {
        g_put(o, "@");
        g_put(o, x->sym < m->syms.len ? m_mod_symbol(m, x->sym)->name : "?");
        any = true;
    }
    if (x->slot != M_NONE) {
        if (any) g_put(o, " + ");
        g_put(o, "s");
        g_put_u64(o, x->slot);
        any = true;
    }
    if (x->base != M_NONE) {
        if (any) g_put(o, " + ");
        put_reg(o, t, f, x->base, x->base_phys, false);
        any = true;
    }
    if (x->index != M_NONE) {
        if (any) g_put(o, " + ");
        put_reg(o, t, f, x->index, x->index_phys, false);
        g_put(o, "*");
        g_put_u64(o, x->scale);
        any = true;
    }
    if (x->disp != 0 || !any) {
        if (any) g_put(o, x->disp < 0 ? " - " : " + ");
        int64_t d = x->disp;
        if (any && d < 0) d = -d;
        g_put_i64(o, d);
    }
    g_put(o, "]");
}

static void put_opnd(g_sink *o, const m_mod *m, const m_func *f, const m_opnd *x) {
    const m_target *t = m->target;
    switch (x->kind) {
    case M_OK_REG:
    case M_OK_FLAGS: {
        bool def = x->role == M_DEF;
        g_put(o, def ? "def" : "use");
        if (def && x->when == M_EARLY) g_put(o, ".early");
        if (!def && x->when == M_LATE) g_put(o, ".late");
        g_put(o, " ");
        put_reg(o, t, f, x->reg, x->kind == M_OK_REG && x->phys, def);
        if (x->kind == M_OK_FLAGS) break;
        switch (x->cons) {
        case M_C_ANY: g_put(o, " any"); break;
        case M_C_REG: g_put(o, " reg"); break;
        case M_C_STACK: g_put(o, " stack"); break;
        case M_C_FIXED:
            if (!(x->phys && x->fixed == x->reg)) {
                g_put(o, " @");
                g_put(o, x->fixed < t->npregs ? t->pregs[x->fixed].name : "?");
            }
            break;
        case M_C_REUSE:
            g_put(o, " ^");
            g_put_u64(o, x->reuse);
            break;
        default: g_put(o, " ?"); break;
        }
        break;
    }
    case M_OK_IMM:
        g_put(o, "$");
        g_put_i64(o, x->imm);
        break;
    case M_OK_MEM: put_mem(o, m, f, x->reg); break;
    case M_OK_BLOCK:
        g_put(o, "b");
        g_put_u64(o, x->reg);
        if (x->nargs) put_values(o, f, x->args, x->nargs, false);
        break;
    case M_OK_SYM:
        g_put(o, "@");
        g_put(o, x->reg < m->syms.len ? m_mod_symbol(m, x->reg)->name : "?");
        break;
    default: g_put(o, "?"); break;
    }
}

static void put_inst(g_sink *o, const m_mod *m, const m_func *f, const m_inst *in) {
    const m_target *t = m->target;
    const m_instdesc *d = m_desc(t, in->op);
    g_put(o, "  ");
    if (in->op == M_OP_ARGS) g_put(o, "args");
    else if (in->op == M_OP_CFI) {
        static const char *const kinds[] = {"?", "def_cfa", "def_cfa_offset", "def_cfa_register", "offset", "remember_state",
                                             "seh_push", "seh_alloc", "seh_frame", "seh_end"};
        g_put(o, "cfi.");
        g_put(o, in->cc < M_CFI_COUNT ? kinds[in->cc] : "?");
    } else if (d) g_put(o, d->name);
    else {
        g_put(o, "op");
        g_put_u64(o, in->op);
    }
    if (in->width) {
        g_put(o, ".");
        g_put_u64(o, (uint64_t)in->width * 8);
    }
    if (d && (d->flags & M_IF_CC)) {
        g_put(o, ".");
        g_put(o, in->cc < t->ncc ? t->ccnames[in->cc] : "?");
    }
    if (in->nops > f->opnds.len || in->ops > f->opnds.len - in->nops) {
        g_put(o, " ?\n");
        return;
    }
    for (uint32_t k = 0; k < in->nops; k++) {
        g_put(o, k ? ", " : " ");
        uint32_t at = in->ops + k;
        if (at < f->opnds.len) put_opnd(o, m, f, m_func_opnd(f, at));
        else g_put(o, "?");
    }
    if (in->loc != M_NONE) {
        g_put(o, " !");
        g_put_u64(o, in->loc);
    }
    g_put(o, "\n");
}

g_err m_print_func(const m_mod *m, const m_func *f, g_sink *o) {
    if (m == nullptr || f == nullptr || o == nullptr) return G_ERR_INVALID_ARG;
    g_put(o, "func @");
    g_put(o, f->sym < m->syms.len ? m_mod_symbol(m, f->sym)->name : "?");
    g_put(o, "\n");
    for (uint32_t s = 0; s < f->slots.len; s++) {
        const m_slot *sl = m_func_slot(f, s);
        g_put(o, "  slot s");
        g_put_u64(o, s);
        if (sl->kind == M_SLOT_ARGS_IN) g_put(o, " args_in");
        else if (sl->kind == M_SLOT_ARGS_OUT) g_put(o, " args_out");
        else if (sl->kind != M_SLOT_LOCAL) g_put(o, " ?");
        g_put(o, " size=");
        g_put_u64(o, sl->size);
        g_put(o, " align=");
        g_put_u64(o, sl->align);
        g_put(o, "\n");
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        g_put(o, "b");
        g_put_u64(o, b);
        if (bk->nparams) put_values(o, f, bk->params, bk->nparams, true);
        g_put(o, bk->cold ? ": cold\n" : ":\n");
        uint32_t n = 0;
        for (uint32_t i = bk->first; i != M_NONE && i < f->insts.len && n <= f->insts.len; i = m_func_inst(f, i)->next, n++)
            put_inst(o, m, f, m_func_inst(f, i));
    }
    return g_sink_err(o);
}

g_err m_print_mod(const m_mod *m, g_sink *o) {
    if (m == nullptr || o == nullptr) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < m->funcs.len; k++) {
        if (k) g_put(o, "\n");
        g_err e = m_print_func(m, m_mod_func(m, k), o);
        if (e != G_OK) return e;
    }
    return g_sink_err(o);
}
