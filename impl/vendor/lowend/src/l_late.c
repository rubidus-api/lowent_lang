/* l_late.c - see l_late.h. */
#include "l_late.h"

#include "m_moves.h"

#include <string.h>

enum { MOST_FRAMES = 4 }; /* places that make the whole frame; past them the code grows more than it gains */

typedef struct {
    bool calls, slots, returns, ends; /* ends: goes to no block and does not return */
    uint64_t names;                   /* the registers it names or destroys */
} fact;

typedef struct {
    const m_target *t;
    m_func *f2;
    g_arena *a;
    uint32_t nb;
    fact *is;
    uint32_t *succ;     /* two by block, M_NONE when absent */
    uint32_t *bares, *frameds; /* by block: how many bare and framed blocks go to it */
    bool *needs, *framed;
    g_err err;
} late;

static void *alloc(late *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err != G_OK) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(x->a, n * size, 8, &p) != G_OK) {
        x->err = G_ERR_NOMEM;
        return nullptr;
    }
    memset(p, 0, n * size);
    return p;
}

static uint64_t bit(uint32_t r) { return r < 64 ? 1ull << r : 0; }

/* The registers operand o reads (*use) and writes (*def). */
static void regs_of(const m_func *f, const m_opnd *o, uint64_t *use, uint64_t *def) {
    if (o->kind == M_OK_REG && o->phys) *(o->role == M_DEF ? def : use) |= bit(o->reg);
    if (o->kind != M_OK_MEM) return;
    const m_mem *mm = m_func_mem(f, o->reg);
    if (mm->base != M_NONE) *use |= bit(mm->base);
    if (mm->index != M_NONE) *use |= bit(mm->index);
}

bool l_late_names(const m_func *f2, const m_inst *in, uint64_t keeps) {
    uint64_t r = 0;
    for (uint32_t k = 0; k < in->nops; k++) regs_of(f2, m_func_opnd(f2, in->ops + k), &r, &r);
    return r & keeps;
}

static void facts(late *x) {
    for (uint32_t b = 0; b < x->nb; b++) {
        fact *k = &x->is[b];
        uint32_t n = 0;
        x->succ[2 * b] = x->succ[2 * b + 1] = M_NONE;
        for (uint32_t i = m_func_block(x->f2, b)->first; i != M_NONE; i = m_func_inst(x->f2, i)->next) {
            const m_inst *in = m_func_inst(x->f2, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            if (d) k->names |= d->clobbers;
            if (d && (d->flags & M_IF_CALL)) k->calls = true;
            if (d && (d->flags & M_IF_RET)) k->returns = true;
            for (uint32_t j = 0; j < in->nops; j++) {
                const m_opnd *o = m_func_opnd(x->f2, in->ops + j);
                regs_of(x->f2, o, &k->names, &k->names);
                if (o->kind == M_OK_MEM && m_func_mem(x->f2, o->reg)->slot != M_NONE) k->slots = true;
                if (o->kind == M_OK_BLOCK && n < 2) x->succ[2 * b + n++] = o->reg;
            }
        }
        k->ends = n == 0 && !k->returns;
    }
}

/* From what the blocks need: which are framed, and how many of each kind go to each. */
static void spread(late *x) {
    memcpy(x->framed, x->needs, x->nb * sizeof *x->framed);
    for (bool more = true; more;) {
        more = false;
        for (uint32_t b = 0; b < x->nb; b++)
            for (unsigned k = 0; k < 2 && x->framed[b]; k++) {
                const uint32_t s = x->succ[2 * b + k];
                if (s != M_NONE && !x->framed[s]) x->framed[s] = more = true;
            }
    }
    memset(x->bares, 0, x->nb * sizeof *x->bares);
    memset(x->frameds, 0, x->nb * sizeof *x->frameds);
    for (uint32_t b = 0; b < x->nb; b++)
        for (unsigned k = 0; k < 2; k++)
            if (x->succ[2 * b + k] != M_NONE) (x->framed[b] ? x->frameds : x->bares)[x->succ[2 * b + k]]++;
}

/* Whether block b needs no more of a frame than a call that does not come back. */
static bool light(const late *x, uint32_t b, uint64_t keeps) {
    return x->is[b].ends && !x->is[b].slots && !(x->is[b].names & keeps);
}

static void begin(late *x) {
    x->is = alloc(x, x->nb, sizeof *x->is);
    x->succ = alloc(x, 2 * (size_t)x->nb, sizeof *x->succ);
    x->bares = alloc(x, x->nb, sizeof *x->bares);
    x->frameds = alloc(x, x->nb, sizeof *x->frameds);
    x->needs = alloc(x, x->nb, sizeof *x->needs);
    x->framed = alloc(x, x->nb, sizeof *x->framed);
}

g_err l_late_plan(const m_mod *m, const m_func *f2, uint64_t keeps, g_arena *a, l_late_plan_t *out, const char **why) {
    if (m == nullptr || f2 == nullptr || a == nullptr || out == nullptr || why == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    *why = nullptr;
    late x = {.t = m->target, .f2 = (m_func *)f2, .a = a, .nb = f2->blocks.len};
    for (uint32_t b = 0; b < x.nb; b++) out->any |= m_func_block(f2, b)->bare;
    if (!out->any) return G_OK;
    begin(&x);
    out->at = alloc(&x, x.nb, sizeof *out->at);
    out->twin = alloc(&x, x.nb, sizeof *out->twin);
    if (x.err != G_OK) return x.err;
    facts(&x);
    for (uint32_t b = 0; b < x.nb; b++) x.needs[b] = !m_func_block(f2, b)->bare;
    spread(&x);
    for (uint32_t b = 0; b < x.nb; b++) {
        const m_block *bk = m_func_block(f2, b);
        if (bk->bare && x.framed[b]) *why = "a block marked as without a frame comes after one with a frame";
        if (bk->bare && (x.is[b].calls || x.is[b].slots || ((x.is[b].names & keeps) && !bk->makes)))
            *why = "a block marked as without a frame needs one";
        if (bk->makes && (!bk->bare || x.succ[2 * b] == M_NONE || x.succ[2 * b + 1] != M_NONE || !x.framed[x.succ[2 * b]]))
            *why = "a block marked as making the frame does not lead to one place that has it";
        if (bk->bare || x.bares[b] == 0) continue;
        uint32_t made = 0; /* of the bare blocks before it, those that make the frame themselves */
        for (uint32_t p = 0; p < x.nb; p++) made += m_func_block(f2, p)->makes && x.succ[2 * p] == b;
        if (made == x.bares[b]) continue;
        out->twin[b] = x.frameds[b] != 0;
        out->at[b] = light(&x, b, keeps) ? L_AT_LIGHT : L_AT_HEAD;
        if (made || (out->twin[b] && out->at[b] == L_AT_HEAD)) *why = "a block is reached both with and without a frame";
    }
    return G_OK;
}

/* ---- choosing ------------------------------------------------------------------------------- */

/* Whether the frame for framed block t is made before the jumps to it, not at its head. */
static bool before(const late *x, const m_func *f, uint64_t keeps, uint32_t t) {
    return m_func_block(f, t)->nparams > 0 || (x->frameds[t] && !light(x, t, keeps));
}

/* The registers of set some operand of block b is fixed to, which cannot be another there. */
static uint64_t fixed_in(const late *x, const m_func *f, const m_alloc_out *ao, uint32_t b, uint64_t set) {
    uint64_t r = 0;
    for (uint32_t i = m_func_block(x->f2, b)->first; i != M_NONE; i = m_func_inst(x->f2, i)->next) {
        const m_instdesc *d = m_desc(x->t, m_func_inst(x->f2, i)->op);
        if (d) r |= d->clobbers;
        if (ao->origin[i] == M_NONE) continue;
        const m_inst *in = m_func_inst(f, ao->origin[i]);
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if (o->kind == M_OK_REG && (o->cons == M_C_FIXED || o->phys)) r |= bit(o->phys ? o->reg : o->fixed);
        }
    }
    return r & set;
}

/* Whether the one write to c in the bare blocks is a move, made by the allocator in the entry, of a
 * register that only `args` writes there: then *from, which c can stay in. */
static bool stays(const late *x, const m_alloc_out *ao, unsigned c, uint32_t *from) {
    uint32_t writes = 0, src = M_NONE;
    for (uint32_t i = m_func_block(x->f2, x->f2->entry)->first; i != M_NONE; i = m_func_inst(x->f2, i)->next) {
        const m_inst *in = m_func_inst(x->f2, i);
        const m_instdesc *d = m_desc(x->t, in->op);
        if (!d || !(d->flags & M_IF_MOVE) || in->nops != 2 || in->width != 8 || ao->origin[i] != M_NONE) continue;
        const m_opnd *to = m_func_opnd(x->f2, in->ops), *of = m_func_opnd(x->f2, in->ops + 1);
        if (to->kind == M_OK_REG && to->reg == c && of->kind == M_OK_REG) src = of->reg;
    }
    if (src >= 64 || (x->t->pregs[src].flags & (M_PR_CALLEE_SAVED | M_PR_RESERVED)) || x->t->pregs[src].cls != M_RC_INT) return false;
    for (uint32_t b = 0; b < x->nb; b++)
        for (uint32_t i = x->framed[b] ? M_NONE : m_func_block(x->f2, b)->first; i != M_NONE; i = m_func_inst(x->f2, i)->next) {
            const m_inst *in = m_func_inst(x->f2, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            uint64_t use = 0, def = d ? d->clobbers : 0;
            for (uint32_t k = 0; k < in->nops; k++) regs_of(x->f2, m_func_opnd(x->f2, in->ops + k), &use, &def);
            writes += (def & bit(c)) != 0;
            if (in->op != M_OP_ARGS && (def & bit(src))) return false;
        }
    *from = src;
    return writes == 1;
}

/* A register for each of `kept` the bare blocks name; those there is none for are left in *not. */
static void pick(const late *x, const m_alloc_out *ao, uint64_t named, uint64_t kept, uint8_t *as, uint64_t *not) {
    *not = 0;
    uint64_t taken = named;
    for (unsigned c = 0; c < 64; c++) {
        if (!(kept & bit(c))) continue;
        uint32_t r = M_NONE;
        if (!stays(x, ao, c, &r)) {
            r = M_NONE;
            for (unsigned k = 0; k < x->t->npregs && k < 64 && r == M_NONE; k++)
                if (x->t->pregs[k].cls == M_RC_INT && !(x->t->pregs[k].flags & (M_PR_CALLEE_SAVED | M_PR_RESERVED)) && !(taken & bit(k))) r = k;
        }
        if (r == M_NONE) *not |= bit(c);
        else as[c] = (uint8_t)r, taken |= bit(r);
    }
}

/* By block: the registers of `set` whose value at its head is read later. */
static uint64_t *read_later(late *x, uint64_t set) {
    uint64_t *in = alloc(x, x->nb, sizeof *in), *use = alloc(x, x->nb, sizeof *use), *def = alloc(x, x->nb, sizeof *def);
    if (x->err != G_OK) return nullptr;
    for (uint32_t b = 0; b < x->nb; b++)
        for (uint32_t i = m_func_block(x->f2, b)->first; i != M_NONE; i = m_func_inst(x->f2, i)->next) {
            const m_inst *n = m_func_inst(x->f2, i);
            uint64_t u = 0, d = 0;
            for (uint32_t k = 0; k < n->nops; k++) regs_of(x->f2, m_func_opnd(x->f2, n->ops + k), &u, &d);
            use[b] |= u & ~def[b];
            def[b] |= d;
        }
    for (bool more = true; more;) {
        more = false;
        for (uint32_t b = x->nb; b-- > 0;) {
            uint64_t v = 0;
            for (unsigned k = 0; k < 2; k++)
                if (x->succ[2 * b + k] != M_NONE) v |= in[x->succ[2 * b + k]];
            v = ((v & ~def[b]) | use[b]) & set;
            if (v != in[b]) in[b] = v, more = true;
        }
    }
    return in;
}

/* c <- as[c] for each c of set, in block b: first, or right before its jump. */
static void put_back(late *x, m_mod *m, uint32_t b, uint64_t set, const uint8_t *as, bool last) {
    for (unsigned c = 64; c-- > 0;) {
        if (!(set & bit(c)) || x->err != G_OK) continue;
        m_block *bk = m_func_block(x->f2, b);
        const uint32_t end = bk->last;
        uint32_t n = M_NONE, p = M_NONE;
        const m_opnd ops[2] = {m_preg(c, M_DEF), m_preg(as[c], M_USE)};
        x->err = m_emit(m, x->f2, b, m_move_op(x->t), 8, 0, ops, 2, M_NONE, &n);
        if (x->err != G_OK) return;
        bk = m_func_block(x->f2, b);
        for (uint32_t i = bk->first; last && i != end; i = m_func_inst(x->f2, i)->next) p = i;
        /* taken from the end, where m_emit put it, to its place after p */
        m_func_inst(x->f2, end)->next = M_NONE;
        bk->last = end;
        uint32_t *at = p == M_NONE ? &bk->first : &m_func_inst(x->f2, p)->next;
        m_func_inst(x->f2, n)->next = *at;
        *at = n;
    }
}

static void rename_in(late *x, m_mod *m, uint32_t b, uint64_t kept, const uint8_t *as) {
    for (uint32_t i = m_func_block(x->f2, b)->first; i != M_NONE && x->err == G_OK; i = m_func_inst(x->f2, i)->next) {
        const m_inst *in = m_func_inst(x->f2, i);
        for (uint32_t k = 0; k < in->nops && x->err == G_OK; k++) {
            m_opnd *o = m_func_opnd(x->f2, in->ops + k);
            if (o->kind == M_OK_REG && o->phys && (kept & bit(o->reg))) {
                o->reg = as[o->reg];
                if (o->fixed != M_P_NONE) o->fixed = (uint8_t)o->reg;
            }
            if (o->kind != M_OK_MEM) continue;
            m_mem mm = *m_func_mem(x->f2, o->reg);
            const bool base = mm.base != M_NONE && (kept & bit(mm.base)), index = mm.index != M_NONE && (kept & bit(mm.index));
            if (base) mm.base = as[mm.base];
            if (index) mm.index = as[mm.index];
            if (base || index) x->err = m_mem_new(m, x->f2, &mm, &o->reg);
        }
    }
}

g_err l_late(m_mod *m, const m_func *f, m_alloc_out *ao, uint64_t keeps, g_arena *a) {
    if (m == nullptr || f == nullptr || ao == nullptr || ao->f2 == nullptr || a == nullptr) return G_ERR_INVALID_ARG;
    late x = {.t = m->target, .f2 = ao->f2, .a = a, .nb = ao->f2->blocks.len};
    const uint32_t had = ao->f2->insts.len;
    begin(&x);
    if (x.err != G_OK) return x.err;
    facts(&x);
    for (uint32_t b = 0; b < x.nb; b++) x.needs[b] = x.is[b].calls || x.is[b].slots || fixed_in(&x, f, ao, b, keeps);
    if (x.needs[x.f2->entry]) return G_OK;

    uint8_t as[64] = {0};
    uint64_t kept = 0;
    for (bool again = true; again;) { /* each round has at least one block more that needs the frame */
        again = false;
        spread(&x);
        if (x.framed[x.f2->entry]) return G_OK;
        for (uint32_t b = 0; b < x.nb; b++)
            for (unsigned k = 0; k < 2 && !x.framed[b]; k++) { /* one of two ways out makes no frame */
                const uint32_t s = x.succ[2 * b + k];
                if (s != M_NONE && x.framed[s] && x.succ[2 * b + 1] != M_NONE && before(&x, f, keeps, s)) x.needs[b] = again = true;
            }
        if (again) continue;
        uint64_t named = 0, none;
        for (uint32_t b = 0; b < x.nb; b++) named |= x.framed[b] ? 0 : x.is[b].names;
        kept = named & keeps;
        pick(&x, ao, named, kept, as, &none);
        for (uint32_t b = x.nb; b-- > 0 && !again;) /* the last of them, so the questions at the top stay bare */
            if (!x.framed[b] && (x.is[b].names & none)) x.needs[b] = again = true;
    }

    bool gains = false; /* some way returns without a frame */
    unsigned frames = 0;
    for (uint32_t b = 0; b < x.nb; b++) {
        gains |= !x.framed[b] && x.is[b].returns && !m_func_block(x.f2, b)->cold;
        if (!x.framed[b] && x.succ[2 * b] != M_NONE && x.framed[x.succ[2 * b]] && before(&x, f, keeps, x.succ[2 * b])) frames++;
        else if (x.framed[b] && x.bares[b] && !before(&x, f, keeps, b) && !light(&x, b, keeps)) frames++;
    }
    if (!gains || frames > MOST_FRAMES) return G_OK;

    const uint64_t *later = read_later(&x, kept);
    if (x.err != G_OK) return x.err;
    for (uint32_t b = 0; b < x.nb; b++) {
        if (x.framed[b]) continue;
        rename_in(&x, m, b, kept, as);
        const m_block *old = m_func_block(f, b);
        for (uint32_t k = 0; k < old->nparams; k++) {
            m_loc *l = &ao->param_loc[old->params + k];
            if (l->kind == M_LOC_REG && (kept & bit(l->index))) l->index = as[l->index];
        }
    }
    for (uint32_t b = 0; b < x.nb && x.err == G_OK; b++) {
        m_func_block(x.f2, b)->bare = !x.framed[b];
        if (x.framed[b]) {
            if (x.bares[b] && !before(&x, f, keeps, b)) put_back(&x, m, b, later[b], as, false);
            continue;
        }
        const uint32_t s = x.succ[2 * b];
        if (s == M_NONE || !x.framed[s] || !before(&x, f, keeps, s)) continue;
        uint64_t set = later[s];
        const m_block *to = m_func_block(f, s);
        for (uint32_t k = 0; k < to->nparams; k++) {
            const m_loc *l = &ao->param_loc[to->params + k];
            if (l->kind == M_LOC_REG) set |= bit(l->index) & kept;
        }
        m_func_block(x.f2, b)->makes = true;
        put_back(&x, m, b, set, as, true);
    }
    uint32_t *origin = alloc(&x, x.f2->insts.len, sizeof *origin);
    if (x.err != G_OK) return x.err;
    memcpy(origin, ao->origin, had * sizeof *origin);
    for (uint32_t i = had; i < x.f2->insts.len; i++) origin[i] = M_NONE;
    ao->origin = origin;
    return G_OK;
}
