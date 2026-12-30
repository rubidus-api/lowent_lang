/* m_scan.c - the linear-scan register allocator (see m_alloc.h).
 *
 * Each value keeps one location for its whole life (a register, a spill slot of its own, or
 * unallocated when rematerialised from an immediate constant). No move is needed between
 * blocks except block parameters' (one parallel move before a jump), and allocation
 * heuristics are isolated in the `allocation policy` section below so they can be tuned or
 * replaced independently of the mechanics.
 *
 * Improvements over v1:
 *   - loop-depth weighted spill priority (eviction chooses the lowest-weight holder);
 *   - coalescing hints along 8-byte moves, two-address reuses, and block-parameter edges;
 *   - constant rematerialisation (single-def immediate loads skip spill slots);
 *   - on-demand scratch reservation (only operands that are actually spilled/rematerialised
 *     reserve scratch registers, preferring caller-saved registers first).
 */
#include "m_alloc.h"

#include "m_live.h"
#include "m_moves.h"

#include <stdlib.h>
#include <string.h>

#define MAX_OPS 40 /* an aarch64 call: 16 arguments, 16 results, the target */
#define MAX_PARTNERS 4
#define K(kind) (1u << (kind))

typedef struct {
    uint32_t start, end; /* [start, end) */
    uint32_t owner_v;    /* the value allowed in it, or M_NONE */
    uint32_t owner_i;    /* reserved for instruction i, or M_NONE */
} blk;

typedef struct {
    bool ok;
    uint16_t op;
    uint8_t width;
    int64_t imm;
} remat_info;

typedef struct {
    m_mod *m;
    const m_target *t;
    const m_func *f;
    m_func *f2;
    g_arena *a;
    m_live l;
    m_loc *loc;          /* by vreg */
    uint32_t *hint;      /* by vreg: the register a fixed operand of it names, or M_NONE */
    uint32_t *reuse_i;   /* by vreg: the instruction whose def of it reuses a use, or M_NONE */
    uint32_t *reuse_v;   /* by vreg: the value of that use */
    uint32_t *slot_inst; /* by slot: the instruction index, or M_NONE for block-entry slots */
    uint32_t *slot_blk;  /* by slot: the block index */
    uint32_t *bdepth;    /* by block: natural loop nesting depth */
    uint64_t *weight;    /* by vreg: spill priority weight */
    remat_info *remat;   /* by vreg: single-def immediate constant info */
    uint32_t *partners;  /* by vreg: MAX_PARTNERS coalescing partner vregs (M_NONE terminated) */
    uint64_t *occ;       /* by preg: positions some value holds it, words each */
    uint32_t words;
    blk *blks[64];
    uint32_t nblk[64], cblk[64];
    uint64_t *scratch;   /* by instruction of f: available scratch registers */
    uint64_t inpool;     /* registers values may take */
    unsigned order[64], norder; /* the pool, in the order values take it */
    uint32_t park;       /* the slot parallel moves break cycles through, M_NONE until needed */
    unsigned wscratch;   /* the float-class one 16-byte moves between slots go through, when some value has 16 */
    unsigned movescratch;/* the integer register moves between slots go through */
    uint32_t nown;
    uint32_t told;       /* the instructions of f2 that `holds` knows of */
    uint32_t *own;       /* by slot of f2: the value it is the place of, or M_NONE */
    bool *param;         /* by slot of f2: its value is a block's parameter, put there by the jumps to the block */
    uint32_t holds[64];  /* while writing: by register, the value without a register of its own that it has now, or M_NONE */
    uint32_t *at2;
    g_err err;
    const char *refused;
} sc;

static void *alloc(sc *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err != G_OK) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(x->a, n * size, 8, &p) != G_OK) x->err = G_ERR_NOMEM;
    if (p) memset(p, 0, n * size);
    return p;
}

static void refuse(sc *x, const char *why) {
    if (!x->refused) x->refused = why;
}

static void ok(sc *x, g_err e) {
    if (x->err == G_OK && e != G_OK) x->err = e;
}

static unsigned cls_of(const sc *x, uint32_t v) { return v < x->f->vregs.len ? m_func_vreg(x->f, v)->cls : M_RC_INT; }
static bool wide(const sc *x, uint32_t v) { return v < x->f->vregs.len && m_func_vreg(x->f, v)->width == 16; }
static bool is_remat_unalloc(const sc *x, uint32_t v) {
    return v < x->f->vregs.len && x->remat[v].ok && x->loc[v].kind == M_LOC_NONE;
}
static bool fits(const sc *x, uint32_t v, unsigned r);
static bool held(const sc *x, unsigned r, uint32_t a, uint32_t b);
static bool blocked(const sc *x, unsigned r, uint32_t v, uint32_t a, uint32_t b);

/* ---- allocation policy (isolated heuristic helpers) ---------------------------------------- */

static void policy_loop_depths(const sc *x, uint32_t *bdepth) {
    const m_func *f = x->f;
    const m_live *l = &x->l;
    uint32_t nb = f->blocks.len;
    memset(bdepth, 0, (size_t)nb * sizeof *bdepth);
    if (nb == 0 || l->norder == 0) return;

    uint32_t *rpo = nullptr;
    uint32_t *preds_cnt = nullptr;
    uint32_t *preds_off = nullptr;
    uint32_t *preds = nullptr;
    uint32_t *stack = nullptr;
    bool *in_loop = nullptr;
    if (g_arena_alloc(x->a, (size_t)nb * sizeof *rpo, 8, (void **)&rpo) != G_OK ||
        g_arena_alloc(x->a, (size_t)nb * sizeof *preds_cnt, 8, (void **)&preds_cnt) != G_OK ||
        g_arena_alloc(x->a, (size_t)(nb + 1) * sizeof *preds_off, 8, (void **)&preds_off) != G_OK ||
        g_arena_alloc(x->a, (size_t)nb * sizeof *stack, 8, (void **)&stack) != G_OK ||
        g_arena_alloc(x->a, (size_t)nb * sizeof *in_loop, 8, (void **)&in_loop) != G_OK)
        return;

    for (uint32_t b = 0; b < nb; b++) {
        rpo[b] = M_NONE;
        preds_cnt[b] = 0;
    }
    for (uint32_t k = 0; k < l->norder; k++) rpo[l->order[k]] = k;

    uint32_t total_edges = 0;
    for (uint32_t b = 0; b < nb; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            if (!d || !(d->flags & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_BLOCK && o->reg < nb) {
                    preds_cnt[o->reg]++;
                    total_edges++;
                }
            }
        }
    }
    preds_off[0] = 0;
    for (uint32_t b = 0; b < nb; b++) preds_off[b + 1] = preds_off[b] + preds_cnt[b];
    if (total_edges == 0) return;
    if (g_arena_alloc(x->a, (size_t)total_edges * sizeof *preds, 8, (void **)&preds) != G_OK) return;
    memset(preds_cnt, 0, (size_t)nb * sizeof *preds_cnt);
    for (uint32_t b = 0; b < nb; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            if (!d || !(d->flags & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_BLOCK && o->reg < nb)
                    preds[preds_off[o->reg] + preds_cnt[o->reg]++] = b;
            }
        }
    }

    for (uint32_t b = 0; b < nb; b++) {
        const m_block *bk = m_func_block(f, b);
        if (rpo[b] == M_NONE) continue;
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            if (!d || !(d->flags & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind != M_OK_BLOCK || o->reg >= nb) continue;
                uint32_t h = o->reg;
                if (rpo[h] == M_NONE || rpo[h] > rpo[b]) continue;
                /* Back-edge b -> h: mark natural loop blocks via reverse DFS stopping at h. */
                memset(in_loop, 0, (size_t)nb * sizeof *in_loop);
                in_loop[h] = true;
                uint32_t sp = 0;
                if (!in_loop[b]) {
                    in_loop[b] = true;
                    stack[sp++] = b;
                }
                while (sp > 0) {
                    uint32_t u = stack[--sp];
                    for (uint32_t p = preds_off[u]; p < preds_off[u + 1]; p++) {
                        uint32_t pr = preds[p];
                        if (!in_loop[pr] && rpo[pr] != M_NONE && rpo[pr] >= rpo[h]) {
                            in_loop[pr] = true;
                            stack[sp++] = pr;
                        }
                    }
                }
                for (uint32_t u = 0; u < nb; u++) {
                    if (in_loop[u] && bdepth[u] < 6) bdepth[u]++;
                }
            }
        }
    }
}

static uint64_t depth_cost(uint32_t d) {
    static const uint64_t pow10[6] = {1, 10, 100, 1000, 10000, 100000};
    return pow10[d > 5 ? 5 : d];
}

static uint64_t policy_spill_weight(const sc *x, uint32_t v) {
    const m_live *l = &x->l;
    if (l->rcount[v] == 0 || l->ucount[v] == 0) return 0;
    uint32_t first = l->ranges[l->rfirst[v]].start;
    uint64_t sum = depth_cost(x->bdepth[x->slot_blk[first / 4]]);
    for (uint32_t k = 0; k < l->ucount[v]; k++) {
        uint32_t s = l->uses[l->ufirst[v] + k] / 4;
        sum += depth_cost(x->bdepth[x->slot_blk[s]]);
    }
    uint64_t w = sum * 16;
    if (w == 0) w = 1;
    if (x->remat[v].ok) {
        w /= 16;
        if (w == 0) w = 1;
    }
    return w;
}

static unsigned policy_pick_reg(const sc *x, uint32_t v) {
    /* 1. Direct fixed-operand hint. */
    if (x->hint[v] != M_NONE && fits(x, v, x->hint[v])) return x->hint[v];
    /* 2. Coalescing hint: already-assigned register of a move/reuse/param partner. */
    const uint32_t *ps = x->partners + (size_t)v * MAX_PARTNERS;
    for (unsigned j = 0; j < MAX_PARTNERS && ps[j] != M_NONE; j++) {
        uint32_t u = ps[j];
        if (x->loc[u].kind == M_LOC_REG && fits(x, v, x->loc[u].index)) return x->loc[u].index;
    }
    /* 3. One-hop forward hint from an unassigned partner's fixed operand. */
    for (unsigned j = 0; j < MAX_PARTNERS && ps[j] != M_NONE; j++) {
        uint32_t u = ps[j];
        if (x->loc[u].kind == M_LOC_NONE && x->hint[u] != M_NONE && fits(x, v, x->hint[u])) return x->hint[u];
    }
    /* 4. First fitting register in pool order (caller-saved before callee-saved). */
    for (unsigned k = 0; k < x->norder; k++)
        if (fits(x, v, x->order[k])) return x->order[k];
    return 64;
}

static unsigned policy_evict_reg(const sc *x, uint32_t i, unsigned cls, uint64_t forbidden_mask) {
    uint32_t s = x->l.inst_slot[i];
    uint32_t a = m_pos(s, 0), b = m_pos(s, 4);
    unsigned best_r = 64;
    uint64_t best_w = UINT64_MAX;
    for (unsigned k = 0; k < x->norder; k++) {
        unsigned r = x->order[k];
        if ((forbidden_mask >> r) & 1ull) continue;
        if (x->t->pregs[r].cls != cls) continue;
        if (blocked(x, r, M_NONE, a, b)) continue;
        uint64_t wsum = 0;
        bool any = false;
        for (uint32_t v = 0; v < x->f->vregs.len; v++) {
            if (x->loc[v].kind != M_LOC_REG || x->loc[v].index != r) continue;
            bool ov = false;
            for (uint32_t m = 0; m < x->l.rcount[v] && !ov; m++) {
                const m_range *rg = &x->l.ranges[x->l.rfirst[v] + m];
                if (rg->start < b && rg->end > a) ov = true;
            }
            if (ov) {
                any = true;
                if (wsum > UINT64_MAX - x->weight[v]) {
                    wsum = UINT64_MAX;
                } else {
                    wsum += x->weight[v];
                }
            }
        }
        if (any && wsum < best_w) {
            best_w = wsum;
            best_r = r;
        }
    }
    return best_r;
}

/* ---- what is blocked ------------------------------------------------------------------------ */

static void block(sc *x, unsigned r, uint32_t start, uint32_t end, uint32_t owner_v, uint32_t owner_i) {
    if (r >= 64 || !(x->inpool >> r & 1) || x->err != G_OK) return;
    if (x->nblk[r] == x->cblk[r]) {
        uint32_t c = x->cblk[r] ? 2 * x->cblk[r] : 16;
        blk *n = alloc(x, c, sizeof *n);
        if (!n) return;
        if (x->nblk[r]) memcpy(n, x->blks[r], x->nblk[r] * sizeof *n);
        x->blks[r] = n;
        x->cblk[r] = c;
    }
    x->blks[r][x->nblk[r]++] = (blk){start, end, owner_v, owner_i};
}

/* Whether v stands in an operand of instruction i that is not fixed (or in a memory operand). */
static bool loose_operand(const sc *x, uint32_t i, uint32_t v) {
    const m_inst *in = m_func_inst(x->f, i);
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(x->f, in->ops + k);
        if (o->kind == M_OK_REG && !o->phys && o->cons != M_C_FIXED && o->reg == v) return true;
        if (o->kind == M_OK_MEM && o->reg < x->f->mems.len) {
            const m_mem *mm = m_func_mem(x->f, o->reg);
            if (mm->base == v || mm->index == v) return true;
        }
    }
    return false;
}

/* The distinct values of instruction i's loose operands, by class. */
static void loose_values(const sc *x, uint32_t i, uint32_t *vals, unsigned *n) {
    const m_inst *in = m_func_inst(x->f, i);
    *n = 0;
    for (uint32_t k = 0; k < in->nops && k < MAX_OPS; k++) {
        const m_opnd *o = m_func_opnd(x->f, in->ops + k);
        uint32_t cand[2] = {M_NONE, M_NONE};
        if (o->kind == M_OK_REG && !o->phys && o->cons != M_C_FIXED) cand[0] = o->reg;
        if (o->kind == M_OK_MEM && o->reg < x->f->mems.len) {
            cand[0] = m_func_mem(x->f, o->reg)->base;
            cand[1] = m_func_mem(x->f, o->reg)->index;
        }
        for (unsigned c = 0; c < 2; c++) {
            if (cand[c] == M_NONE || cand[c] >= x->f->vregs.len) continue;
            bool seen = false;
            for (unsigned j = 0; j < *n && !seen; j++) seen = vals[j] == cand[c];
            if (!seen) vals[(*n)++] = cand[c];
        }
    }
}

static void add_partner(sc *x, uint32_t a, uint32_t b) {
    if (a == b || a >= x->f->vregs.len || b >= x->f->vregs.len) return;
    if (cls_of(x, a) != cls_of(x, b)) return;
    uint32_t *pa = x->partners + (size_t)a * MAX_PARTNERS;
    for (unsigned j = 0; j < MAX_PARTNERS; j++) {
        if (pa[j] == b) return;
        if (pa[j] == M_NONE) {
            pa[j] = b;
            return;
        }
    }
}

static void detect_remat(sc *x) {
    const m_func *f = x->f;
    uint32_t nv = f->vregs.len;
    uint32_t *defs = alloc(x, nv, sizeof *defs);
    uint32_t *def_i = alloc(x, nv, sizeof *def_i);
    if (!defs || !def_i) return;
    for (uint32_t v = 0; v < nv; v++) def_i[v] = M_NONE;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t v = m_func_pool(f, bk->params + j);
            if (v < nv) defs[v]++;
        }
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_REG && !o->phys && o->role == M_DEF && o->reg < nv) {
                    defs[o->reg]++;
                    def_i[o->reg] = i;
                }
            }
        }
    }
    for (uint32_t v = 0; v < nv; v++) {
        if (defs[v] != 1 || def_i[v] == M_NONE || cls_of(x, v) != M_RC_INT) continue;
        const m_inst *in = m_func_inst(f, def_i[v]);
        const m_instdesc *d = m_desc(x->t, in->op);
        if (!d || in->nops != 2 || d->nops < 2 || (in->width != 4 && in->width != 8)) continue;
        if (d->flagfx != M_FL_NONE || d->clobbers != 0) continue;
        if (d->flags & (M_IF_TERM | M_IF_COND | M_IF_JUMP | M_IF_CALL | M_IF_RET)) continue;
        if (!(d->ops[0].kinds & K(M_OK_REG))) continue;
        const m_opnd *o0 = m_func_opnd(f, in->ops);
        const m_opnd *o1 = m_func_opnd(f, in->ops + 1);
        if (o0->kind == M_OK_REG && !o0->phys && o0->role == M_DEF && o0->cons != M_C_FIXED &&
            o0->cons != M_C_REUSE && o0->reg == v && o1->kind == M_OK_IMM) {
            x->remat[v] = (remat_info){.ok = true, .op = in->op, .width = in->width, .imm = o1->imm};
        }
    }
}

static void blocks_of(sc *x, uint32_t i) {
    const m_func *f = x->f;
    const m_inst *in = m_func_inst(f, i);
    const m_instdesc *d = m_desc(x->t, in->op);
    uint32_t s = x->l.inst_slot[i];
    uint64_t fixed = 0;
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind != M_OK_REG || o->phys || o->cons != M_C_FIXED) continue;
        bool early = o->when == M_EARLY;
        if (o->role == M_DEF) {
            uint32_t p = m_pos(s, early ? 1 : 3);
            block(x, o->fixed, p, m_pos(s, 4), o->reg, M_NONE);
        } else {
            uint32_t p = m_pos(s, early ? 0 : 2);
            block(x, o->fixed, m_pos(s, 0), p + 1, o->reg, M_NONE);
        }
        if (o->fixed < 64) fixed |= 1ull << o->fixed;
        if (o->reg < f->vregs.len && x->hint[o->reg] == M_NONE) x->hint[o->reg] = o->fixed;
    }
    uint64_t clob = d ? d->clobbers : 0;
    for (unsigned r = 0; r < 64; r++)
        if (clob >> r & 1) block(x, r, m_pos(s, 1), m_pos(s, 3), M_NONE, M_NONE);
    /* Verify the instruction is theoretically allocatable (enough non-fixed pool regs). */
    uint32_t vals[2 * MAX_OPS];
    unsigned nv = 0, need[2] = {0, 0};
    loose_values(x, i, vals, &nv);
    for (unsigned j = 0; j < nv; j++) need[cls_of(x, vals[j]) == M_RC_FLOAT]++;
    for (unsigned c = 0; c < 2; c++) {
        unsigned avail = 0;
        for (unsigned k = 0; k < x->norder; k++) {
            unsigned r = x->order[k];
            if ((fixed >> r & 1) || (x->t->pregs[r].cls == M_RC_FLOAT) != (c == 1)) continue;
            avail++;
        }
        if (need[c] > avail) refuse(x, "an instruction needs more registers than the allocator has");
    }
}

static int blk_cmp(const void *a, const void *b) {
    const blk *p = a, *q = b;
    return p->start < q->start ? -1 : p->start > q->start;
}

/* ---- taking registers ------------------------------------------------------------------------ */

static bool blocked(const sc *x, unsigned r, uint32_t v, uint32_t a, uint32_t b) {
    const blk *bl = x->blks[r];
    uint32_t lo = 0, hi = x->nblk[r];
    uint32_t from = a >= 4 ? a - 4 : 0;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (bl[mid].start < from) lo = mid + 1;
        else hi = mid;
    }
    for (uint32_t k = lo; k < x->nblk[r] && bl[k].start < b; k++) {
        if (bl[k].end <= a) continue;
        if (bl[k].owner_v == v) continue;
        if (bl[k].owner_i != M_NONE && loose_operand(x, bl[k].owner_i, v)) continue;
        return true;
    }
    return false;
}

static bool held(const sc *x, unsigned r, uint32_t a, uint32_t b) {
    const uint64_t *w = x->occ + (size_t)r * x->words;
    for (uint32_t p = a; p < b;) {
        if ((p & 63) == 0 && b - p >= 64) {
            if (w[p / 64]) return true;
            p += 64;
            continue;
        }
        if (w[p / 64] >> (p & 63) & 1) return true;
        p++;
    }
    return false;
}

static void hold(sc *x, unsigned r, uint32_t a, uint32_t b) {
    uint64_t *w = x->occ + (size_t)r * x->words;
    for (uint32_t p = a; p < b; p++) w[p / 64] |= 1ull << (p & 63);
}

static void unhold(sc *x, unsigned r, uint32_t a, uint32_t b) {
    uint64_t *w = x->occ + (size_t)r * x->words;
    for (uint32_t p = a; p < b; p++) w[p / 64] &= ~(1ull << (p & 63));
}

static bool fits(const sc *x, uint32_t v, unsigned r) {
    if (r >= 64 || !(x->inpool >> r & 1) || x->t->pregs[r].cls != cls_of(x, v)) return false;
    const m_live *l = &x->l;
    for (uint32_t k = 0; k < l->rcount[v]; k++) {
        const m_range *rg = &l->ranges[l->rfirst[v] + k];
        if (held(x, r, rg->start, rg->end) || blocked(x, r, v, rg->start, rg->end)) return false;
    }
    /* Symmetric reuse check: v may not take the register of a reusing def w at an instruction
     * where v is a non-reused operand. */
    for (uint32_t k = 0; k < l->ucount[v]; k++) {
        uint32_t ui = x->slot_inst[l->uses[l->ufirst[v] + k] / 4];
        if (ui == M_NONE) continue;
        const m_inst *uin = m_func_inst(x->f, ui);
        for (uint32_t j = 0; j < uin->nops; j++) {
            const m_opnd *o = m_func_opnd(x->f, uin->ops + j);
            if (o->kind == M_OK_REG && !o->phys && o->role == M_DEF && o->cons == M_C_REUSE &&
                o->reg < x->f->vregs.len) {
                uint32_t w = o->reg;
                if (w != v && x->reuse_v[w] != v && x->loc[w].kind == M_LOC_REG && x->loc[w].index == r)
                    return false;
            }
        }
    }
    uint32_t i = x->reuse_i[v];
    if (i == M_NONE) return true;
    /* a reusing def: moved over its use's register before the instruction */
    uint32_t s = l->inst_slot[i];
    if (blocked(x, r, v, m_pos(s, 0), m_pos(s, 3))) return false;
    const m_inst *in = m_func_inst(x->f, i);
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(x->f, in->ops + k);
        uint32_t u[2] = {M_NONE, M_NONE};
        if (o->kind == M_OK_REG && !o->phys) u[0] = o->reg;
        if (o->kind == M_OK_MEM && o->reg < x->f->mems.len) {
            u[0] = m_func_mem(x->f, o->reg)->base;
            u[1] = m_func_mem(x->f, o->reg)->index;
        }
        for (unsigned c = 0; c < 2; c++)
            if (u[c] != M_NONE && u[c] != v && u[c] != x->reuse_v[v] && u[c] < x->f->vregs.len &&
                x->loc[u[c]].kind == M_LOC_REG && x->loc[u[c]].index == r)
                return false;
    }
    return true;
}

static uint32_t new_slot(sc *x, bool w) {
    uint32_t n = M_NONE;
    ok(x, m_slot_new(x->m, x->f2, w ? 16 : 8, w ? 16 : 8, &n));
    return n;
}

typedef struct {
    uint64_t weight;
    uint32_t start, v;
} wstartv;

static int by_weight_desc(const void *a, const void *b) {
    const wstartv *p = a, *q = b;
    if (p->weight != q->weight) return p->weight > q->weight ? -1 : 1;
    if (p->start != q->start) return p->start < q->start ? -1 : 1;
    return p->v < q->v ? -1 : p->v > q->v;
}

static void assign(sc *x) {
    const m_func *f = x->f;
    const m_live *l = &x->l;
    wstartv *vs = alloc(x, f->vregs.len, sizeof *vs);
    if (!vs) return;
    uint32_t n = 0;
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        x->loc[v] = (m_loc){M_LOC_NONE, 0};
        unsigned c = cls_of(x, v);
        if ((c == M_RC_INT || c == M_RC_FLOAT) && l->rcount[v]) {
            x->weight[v] = policy_spill_weight(x, v);
            vs[n++] = (wstartv){x->weight[v], l->ranges[l->rfirst[v]].start, v};
        }
    }
    qsort(vs, n, sizeof *vs, by_weight_desc);
    for (uint32_t j = 0; j < n && x->err == G_OK; j++) {
        uint32_t v = vs[j].v;
        unsigned r = policy_pick_reg(x, v);
        if (r == 64) {
            if (x->remat[v].ok) {
                x->loc[v] = (m_loc){M_LOC_NONE, 0};
            } else {
                x->loc[v] = (m_loc){M_LOC_SLOT, new_slot(x, wide(x, v))};
            }
            continue;
        }
        x->loc[v] = (m_loc){M_LOC_REG, r};
        for (uint32_t k = 0; k < l->rcount[v]; k++)
            hold(x, r, l->ranges[l->rfirst[v] + k].start, l->ranges[l->rfirst[v] + k].end);
    }
}

/* Computes exact on-demand scratch needs for instruction i given current x->loc[]. */
static void inst_scratch_need(const sc *x, uint32_t i, unsigned need[2], bool need_def[2],
                              uint64_t *fixed_mask, uint64_t *opnd_reg_mask) {
    const m_func *f = x->f;
    const m_inst *in = m_func_inst(f, i);
    const m_instdesc *d = m_desc(x->t, in->op);
    uint32_t sv[2 * MAX_OPS];
    unsigned nsv = 0;
    bool reused[MAX_OPS] = {false};
    unsigned inmem = 0;
    need[0] = need[1] = 0;
    need_def[0] = need_def[1] = false;
    *fixed_mask = 0;
    *opnd_reg_mask = 0;

    for (uint32_t k = 0; k < in->nops && k < MAX_OPS; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_MEM) inmem++;
        if (o->kind == M_OK_REG && !o->phys && o->cons == M_C_FIXED && o->fixed < 64)
            *fixed_mask |= 1ull << o->fixed;
        if (o->kind == M_OK_REG && o->role == M_DEF && o->cons == M_C_REUSE && o->reuse < in->nops)
            reused[o->reuse] = true;
    }
    for (uint32_t k = 0; k < in->nops && k < MAX_OPS; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
            const m_mem *mm = m_func_mem(f, o->reg);
            uint32_t parts[2] = {mm->base, mm->index};
            for (unsigned c = 0; c < 2; c++) {
                uint32_t v = parts[c];
                if (v == M_NONE || v >= f->vregs.len) continue;
                if (x->loc[v].kind == M_LOC_REG) {
                    if (x->loc[v].index < 64) *opnd_reg_mask |= 1ull << x->loc[v].index;
                } else {
                    bool seen = false;
                    for (unsigned j = 0; j < nsv && !seen; j++) seen = sv[j] == v;
                    if (!seen) {
                        sv[nsv++] = v;
                        need[cls_of(x, v) == M_RC_FLOAT]++;
                    }
                }
            }
        } else if (o->kind == M_OK_REG && o->role == M_USE && !o->phys && o->reg < f->vregs.len) {
            uint32_t v = o->reg;
            if (x->loc[v].kind == M_LOC_REG && x->loc[v].index < 64)
                *opnd_reg_mask |= 1ull << x->loc[v].index;
            if (o->cons == M_C_FIXED || reused[k]) continue;
            if (x->loc[v].kind == M_LOC_REG) continue;
            if (x->loc[v].kind == M_LOC_SLOT && o->cons == M_C_ANY && d && k < d->nops &&
                (d->ops[k].kinds & K(M_OK_MEM)) && (x->t->maxmem == 0 || inmem < x->t->maxmem)) {
                inmem++;
                continue;
            }
            bool seen = false;
            for (unsigned j = 0; j < nsv && !seen; j++) seen = sv[j] == v;
            if (!seen) {
                sv[nsv++] = v;
                need[cls_of(x, v) == M_RC_FLOAT]++;
            }
        } else if (o->kind == M_OK_REG && o->role == M_DEF && !o->phys && o->reg < f->vregs.len) {
            uint32_t v = o->reg;
            if (x->loc[v].kind == M_LOC_REG && x->loc[v].index < 64)
                *opnd_reg_mask |= 1ull << x->loc[v].index;
            if (o->cons == M_C_FIXED || x->loc[v].kind == M_LOC_REG) continue;
            bool seen = false;
            for (unsigned j = 0; j < nsv && !seen; j++) seen = sv[j] == v;
            if (!seen) {
                sv[nsv++] = v;
                unsigned ci = cls_of(x, v) == M_RC_FLOAT;
                need[ci]++;
                need_def[ci] = true;
            }
        }
    }
}

static void evict_holders_at(sc *x, unsigned r, uint32_t a, uint32_t b) {
    const m_live *l = &x->l;
    for (uint32_t v = 0; v < x->f->vregs.len; v++) {
        if (x->loc[v].kind != M_LOC_REG || x->loc[v].index != r) continue;
        bool ov = false;
        for (uint32_t m = 0; m < l->rcount[v] && !ov; m++) {
            const m_range *rg = &l->ranges[l->rfirst[v] + m];
            if (rg->start < b && rg->end > a) ov = true;
        }
        if (!ov) continue;
        for (uint32_t m = 0; m < l->rcount[v]; m++) {
            const m_range *rg = &l->ranges[l->rfirst[v] + m];
            unhold(x, r, rg->start, rg->end);
        }
        if (x->remat[v].ok) x->loc[v] = (m_loc){M_LOC_NONE, 0};
        else x->loc[v] = (m_loc){M_LOC_SLOT, new_slot(x, wide(x, v))};
    }
}

static void reserve_scratch(sc *x) {
    const m_func *f = x->f;
    for (bool evicted = true; evicted && !x->refused && x->err == G_OK;) {
        evicted = false;
        for (uint32_t i = 0; i < f->insts.len && !x->refused && x->err == G_OK; i++) {
            const m_inst *in = m_func_inst(f, i);
            const m_instdesc *d = m_desc(x->t, in->op);
            unsigned need[2];
            bool need_def[2];
            uint64_t fixed_mask, opnd_reg_mask;
            inst_scratch_need(x, i, need, need_def, &fixed_mask, &opnd_reg_mask);
            uint32_t s = x->l.inst_slot[i];
            uint32_t a = m_pos(s, 0), b = m_pos(s, 4);
            uint64_t clob = d ? d->clobbers : 0;
            uint64_t avail_all = 0;
            for (unsigned c = 0; c < 2; c++) {
                uint64_t forbid = fixed_mask | opnd_reg_mask | (need_def[c] ? clob : 0);
                uint64_t avail = 0;
                unsigned nav = 0;
                for (unsigned k = 0; k < x->norder; k++) {
                    unsigned r = x->order[k];
                    if ((x->t->pregs[r].cls == M_RC_FLOAT) != (c == 1)) continue;
                    if ((forbid >> r) & 1ull) continue;
                    if (held(x, r, a, b) || blocked(x, r, M_NONE, a, b)) continue;
                    avail |= 1ull << r;
                    nav++;
                }
                while (nav < need[c] && !x->refused && x->err == G_OK) {
                    unsigned er = policy_evict_reg(x, i, c == 1 ? M_RC_FLOAT : M_RC_INT, forbid | avail);
                    if (er == 64) {
                        refuse(x, "an instruction needs more registers than the allocator has");
                        return;
                    }
                    evict_holders_at(x, er, a, b);
                    evicted = true;
                    avail |= 1ull << er;
                    nav++;
                }
                avail_all |= avail;
            }
            x->scratch[i] = avail_all;
        }
    }
}

/* ---- writing the allocated function ---------------------------------------------------------- */

static m_opnd in_reg(m_opnd o, unsigned r) {
    o.phys = 1;
    o.reg = r;
    o.cons = M_C_FIXED;
    o.fixed = (uint8_t)r;
    return o;
}

/* The value whose place `o` is, or that the register `o` has now; M_NONE for others. */
static uint32_t value_at(const sc *x, const m_opnd *o) {
    if (o->kind == M_OK_REG && o->phys) return o->reg < 64 ? x->holds[o->reg] : M_NONE;
    if (o->kind != M_OK_MEM || o->reg >= x->f2->mems.len) return M_NONE;
    const m_mem *mm = m_func_mem(x->f2, o->reg);
    return mm->base == M_NONE && mm->index == M_NONE && mm->sym == M_NONE && mm->disp == 0 && mm->slot < x->nown ? x->own[mm->slot]
                                                                                                              : M_NONE;
}

static bool param_at(const sc *x, uint32_t v) { return x->loc[v].kind == M_LOC_SLOT && x->loc[v].index < x->nown && x->param[x->loc[v].index]; }

/* Brings x->holds up to date with the instructions of f2 written since. */
static void seen(sc *x) {
    for (uint32_t i = x->told; i < x->f2->insts.len && x->err == G_OK; i++) {
        const m_inst *in = m_func_inst(x->f2, i);
        const m_instdesc *d = m_desc(x->t, in->op);
        uint32_t v = M_NONE;
        if (d && (d->flags & M_IF_MOVE) && in->nops == 2) {
            v = value_at(x, m_func_opnd(x->f2, in->ops + 1));
            const uint32_t to = value_at(x, m_func_opnd(x->f2, in->ops));
            const m_opnd *src = m_func_opnd(x->f2, in->ops + 1);
            if (m_func_opnd(x->f2, in->ops)->kind == M_OK_MEM && src->kind == M_OK_REG && src->phys && src->reg < 64) {
                if (to != M_NONE && !param_at(x, to) && in->width == (wide(x, to) ? 16 : 8)) x->holds[src->reg] = to; /* put away, and still here */
                continue;
            }
            if (v != M_NONE && in->width != (wide(x, v) ? 16 : 8)) v = M_NONE;
        }
        const uint64_t clob = d ? d->clobbers : ~0ull;
        for (unsigned r = 0; r < 64; r++)
            if (clob >> r & 1) x->holds[r] = M_NONE;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(x->f2, in->ops + k);
            if (o->kind == M_OK_REG && o->phys && o->role == M_DEF && o->reg < 64) x->holds[o->reg] = v;
        }
    }
    x->told = x->f2->insts.len;
}

/* A register that has v now, none of `avoid`; 64 when there is none. */
static unsigned here(const sc *x, uint32_t v, uint64_t avoid) {
    for (unsigned k = 0; k < x->norder; k++) {
        const unsigned r = x->order[k];
        if (x->holds[r] == v && !(avoid >> r & 1) && x->t->pregs[r].cls == cls_of(x, v)) return r;
    }
    return 64;
}

/* How many instructions after i, in its block, v is used; NEVER when not within LOOK of them. */
#define LOOK 64u
#define NEVER (LOOK + 1)
static unsigned used_in(const sc *x, uint32_t i, uint32_t v) {
    unsigned n = 1;
    for (i = m_func_inst(x->f, i)->next; i != M_NONE && n <= LOOK; i = m_func_inst(x->f, i)->next, n++) {
        const m_inst *in = m_func_inst(x->f, i);
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(x->f, in->ops + k);
            if (o->kind == M_OK_REG && !o->phys && o->reg == v) return n;
            if (o->kind == M_OK_MEM && o->reg < x->f->mems.len &&
                (m_func_mem(x->f, o->reg)->base == v || m_func_mem(x->f, o->reg)->index == v))
                return n;
            if (o->kind == M_OK_BLOCK)
                for (uint32_t j = 0; j < o->nargs; j++)
                    if (m_func_pool(x->f, o->args + j) == v) return n;
        }
    }
    return NEVER;
}

static m_loc park_of(sc *x) {
    if (x->park == M_NONE) x->park = new_slot(x, x->wscratch != M_P_NONE);
    return x->park == M_NONE ? (m_loc){M_LOC_NONE, 0} : (m_loc){M_LOC_SLOT, x->park};
}

static void remat_emit(sc *x, uint32_t b, uint32_t v, unsigned r) { /* before the instruction, never after it */
    seen(x);
    const remat_info *ri = &x->remat[v];
    m_opnd ops[2] = {
        {.kind = M_OK_REG, .role = M_DEF, .when = M_LATE, .cons = M_C_FIXED, .fixed = (uint8_t)r, .phys = 1, .reg = r},
        m_imm(ri->imm),
    };
    ok(x, m_emit(x->m, x->f2, b, ri->op, ri->width, 0, ops, 2, M_NONE, nullptr));
    x->told = x->f2->insts.len;
    x->holds[r] = v;
}

static void par(sc *x, uint32_t b, const m_move *mv, uint32_t n) {
    if (n == 0 || x->err != G_OK) return;
    bool real = false;
    for (uint32_t k = 0; k < n && !real; k++) real = mv[k].dst.kind != mv[k].src.kind || mv[k].dst.index != mv[k].src.index;
    if (!real) return;
    bool parks = false;
    ok(x, m_moves_parks(x->m, x->f2, b, mv, n, x->movescratch, x->a, &parks));
    if (x->err == G_OK) ok(x, m_moves_park(x->m, x->f2, b, mv, n, x->movescratch, x->wscratch, parks ? park_of(x) : (m_loc){M_LOC_NONE, 0}, x->a));
}

typedef struct {
    uint64_t free;       /* scratch registers no operand holds */
    uint32_t sv[2 * MAX_OPS];
    unsigned sr[2 * MAX_OPS], ns; /* a spilled/remat value's scratch register for this instruction */
    uint64_t kept;       /* those of sr that have their value already */
    uint32_t i;          /* the instruction */
    uint32_t over;       /* the value it overwrites with what it makes, or M_NONE */
    bool making;         /* the operands it reads have their registers */
} pick;

static bool picked(const pick *p, uint32_t v) {
    for (unsigned k = 0; k < p->ns; k++)
        if (p->sv[k] == v) return true;
    return false;
}

static void take(pick *p, uint32_t v, unsigned r) {
    p->free &= ~(1ull << r);
    p->sv[p->ns] = v;
    p->sr[p->ns++] = r;
}

/* v's scratch register: of the free ones, one whose value is not used again soon. */
static bool scratch_for(sc *x, pick *p, uint32_t v, unsigned *out) {
    for (unsigned k = 0; k < p->ns; k++)
        if (p->sv[k] == v) {
            *out = p->sr[k];
            return true;
        }
    bool fl = cls_of(x, v) == M_RC_FLOAT;
    unsigned best = 64, far = 0;
    for (unsigned k = 0; k < x->norder; k++) {
        unsigned r = x->order[k];
        if (!(p->free >> r & 1) || (x->t->pregs[r].cls == M_RC_FLOAT) != fl) continue;
        const uint32_t h = x->holds[r];
        unsigned n = h == M_NONE ? NEVER + 1 : used_in(x, p->i, h);
        if (h != M_NONE && h == p->over) n = !p->making ? 1 : n >= NEVER ? NEVER + 2 : n; /* its last use: made in its place */
        if (n > far) best = r, far = n;
    }
    if (best == 64) {
        refuse(x, "an instruction needs more registers than the allocator has");
        return false;
    }
    take(p, v, best);
    *out = best;
    return true;
}

/* The values instruction i uses that some register has already: they are read there. A value that
 * could be read in memory takes no register another operand needs. */
static void keep(sc *x, pick *p, uint64_t avoid) {
    const m_func *f = x->f;
    const m_inst *in = m_func_inst(f, p->i);
    const m_instdesc *d = m_desc(x->t, in->op);
    unsigned need[2];
    bool need_def[2], reused[MAX_OPS] = {false};
    uint64_t fixed, regs;
    inst_scratch_need(x, p->i, need, need_def, &fixed, &regs);
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_REG && o->role == M_DEF && o->cons == M_C_REUSE && o->reuse < in->nops) reused[o->reuse] = true;
    }
    for (unsigned any = 0; any < 2; any++)
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            uint32_t u[2] = {M_NONE, M_NONE};
            bool mem = false;
            if (o->kind == M_OK_REG && o->role == M_USE && !o->phys && o->cons != M_C_FIXED && !reused[k]) {
                u[0] = o->reg;
                mem = o->cons == M_C_ANY && d && k < d->nops && (d->ops[k].kinds & K(M_OK_MEM));
            } else if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
                u[0] = m_func_mem(f, o->reg)->base, u[1] = m_func_mem(f, o->reg)->index;
            }
            if (mem != (any == 1)) continue;
            for (unsigned c = 0; c < 2; c++) {
                if (u[c] >= f->vregs.len || x->loc[u[c]].kind == M_LOC_REG || picked(p, u[c])) continue;
                const unsigned r = here(x, u[c], avoid), cl = cls_of(x, u[c]) == M_RC_FLOAT;
                if (r == 64) continue;
                if (mem && (p->free >> r & 1)) {
                    unsigned n = 0;
                    for (unsigned j = 0; j < x->norder; j++)
                        n += (p->free >> x->order[j] & 1) && (x->t->pregs[x->order[j]].cls == M_RC_FLOAT) == (cl == 1);
                    if (n <= need[cl]) continue;
                }
                if (!mem && need[cl]) need[cl]--;
                take(p, u[c], r);
                p->kept |= 1ull << r;
            }
        }
}

typedef struct {
    unsigned r;
    uint32_t v;
} remat_req;

static void inst(sc *x, uint32_t b, uint32_t i, bool after_cond) {
    const m_func *f = x->f;
    const m_inst *in = m_func_inst(f, i);
    const m_instdesc *d = m_desc(x->t, in->op);
    unsigned fl = d ? d->flags : 0;
    if (in->nops > MAX_OPS) return;
    /* a jump's passed values, into the parameters' locations, all at once */
    for (uint32_t k = 0; k < in->nops && (fl & M_IF_JUMP); k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind != M_OK_BLOCK || o->nargs == 0 || o->reg >= f->blocks.len) continue;
        if (after_cond) refuse(x, "a jump after a conditional branch passes values");
        const m_block *tb = m_func_block(f, o->reg);
        m_move *mv = alloc(x, o->nargs, sizeof *mv);
        remat_req *rmv = alloc(x, o->nargs, sizeof *rmv);
        uint32_t *rmv_slot = alloc(x, o->nargs, sizeof *rmv_slot);
        if (!mv || !rmv || !rmv_slot) return;
        uint32_t n = 0, nrm = 0;
        for (uint32_t j = 0; j < o->nargs && j < tb->nparams; j++) {
            uint32_t sv = m_func_pool(f, o->args + j);
            m_loc dst = x->loc[m_func_pool(f, tb->params + j)];
            if (is_remat_unalloc(x, sv)) {
                rmv[nrm].v = sv;
                if (dst.kind == M_LOC_REG) {
                    rmv[nrm].r = dst.index;
                    rmv_slot[nrm] = M_NONE;
                } else {
                    rmv[nrm].r = x->movescratch;
                    rmv_slot[nrm] = dst.index;
                }
                nrm++;
            } else {
                const unsigned at = x->loc[sv].kind == M_LOC_REG ? 64 : here(x, sv, 0);
                mv[n++] = (m_move){dst, at < 64 ? (m_loc){M_LOC_REG, at} : x->loc[sv], wide(x, sv)};
            }
        }
        par(x, b, mv, n);
        for (uint32_t j = 0; j < nrm; j++) {
            remat_emit(x, b, rmv[j].v, rmv[j].r);
            if (rmv_slot[j] != M_NONE)
                ok(x, m_move_emit(x->m, x->f2, b, (m_loc){M_LOC_SLOT, rmv_slot[j]}, (m_loc){M_LOC_REG, rmv[j].r}, 8));
        }
    }
    /* the registers the operands' values hold: not scratch for this instruction */
    pick p = {.free = x->scratch[i], .i = i, .over = M_NONE};
    uint64_t fixed = 0, avoid = 0; /* what is written before the operands are read, or may be */
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        uint32_t u[2] = {M_NONE, M_NONE};
        if (o->kind == M_OK_REG && !o->phys) u[0] = o->reg;
        if (o->kind == M_OK_REG && !o->phys && o->cons == M_C_FIXED && o->fixed < 64) fixed |= 1ull << o->fixed;
        if (o->kind == M_OK_MEM && o->reg < f->mems.len)
            u[0] = m_func_mem(f, o->reg)->base, u[1] = m_func_mem(f, o->reg)->index;
        for (unsigned c = 0; c < 2; c++)
            if (u[c] < f->vregs.len && x->loc[u[c]].kind == M_LOC_REG && x->loc[u[c]].index < 64) {
                p.free &= ~(1ull << x->loc[u[c]].index);
                if (o->kind == M_OK_REG && o->role == M_DEF) avoid |= 1ull << x->loc[u[c]].index;
            }
    }
    keep(x, &p, avoid | fixed);
    m_opnd ops[MAX_OPS];
    m_move fin[MAX_OPS], fout[MAX_OPS], loads[2 * MAX_OPS], pre[MAX_OPS], post[MAX_OPS];
    remat_req fin_remat[MAX_OPS], remat_loads[2 * MAX_OPS], pre_remat[MAX_OPS];
    uint32_t nfin = 0, nfinr = 0, nfout = 0, nload = 0, nrl = 0, npre = 0, nprer = 0, npost = 0;
    uint64_t rl_done = 0;
    bool reused[MAX_OPS] = {false};
    unsigned inmem = 0;
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(f, in->ops + k);
        if (o->kind == M_OK_MEM) inmem++;
        if (o->kind == M_OK_REG && o->role == M_DEF && o->cons == M_C_REUSE && o->reuse < in->nops)
            reused[o->reuse] = true;
        if (reused[k] && !o->phys) p.over = o->reg;
    }
    /* uses */
    for (uint32_t k = 0; k < in->nops && !x->refused; k++) {
        m_opnd o = *m_func_opnd(f, in->ops + k);
        ops[k] = o;
        if (o.kind == M_OK_BLOCK) {
            ops[k].args = M_NONE;
            ops[k].nargs = 0;
        } else if (o.kind == M_OK_MEM && o.reg < f->mems.len) {
            m_mem mm = *m_func_mem(f, o.reg);
            uint32_t *part[2] = {&mm.base, &mm.index};
            uint8_t *phys[2] = {&mm.base_phys, &mm.index_phys};
            for (unsigned c = 0; c < 2; c++) {
                uint32_t v = *part[c];
                if (v == M_NONE || v >= f->vregs.len) continue;
                unsigned r = 0;
                if (x->loc[v].kind == M_LOC_REG) {
                    r = x->loc[v].index;
                } else if (is_remat_unalloc(x, v)) {
                    if (!scratch_for(x, &p, v, &r)) return;
                    if (!((rl_done | p.kept) >> r & 1)) {
                        remat_loads[nrl++] = (remat_req){r, v};
                        rl_done |= 1ull << r;
                    }
                } else {
                    if (!scratch_for(x, &p, v, &r)) return;
                    bool have = p.kept >> r & 1;
                    for (uint32_t j = 0; j < nload && !have; j++) have = loads[j].dst.index == r;
                    if (!have) loads[nload++] = (m_move){{M_LOC_REG, r}, x->loc[v], wide(x, v)};
                }
                *part[c] = r;
                *phys[c] = 1;
            }
            uint32_t mk = 0;
            ok(x, m_mem_new(x->m, x->f2, &mm, &mk));
            ops[k].reg = mk;
        } else if (o.kind == M_OK_REG && o.role == M_USE && !o.phys) {
            m_loc lv = o.reg < f->vregs.len ? x->loc[o.reg] : (m_loc){M_LOC_NONE, 0};
            bool rm = is_remat_unalloc(x, o.reg);
            if (lv.kind == M_LOC_NONE && !rm) {
                refuse(x, "a value used without a location");
                return;
            }
            if (o.cons == M_C_FIXED) {
                if (rm) {
                    bool dup = false;
                    for (uint32_t j = 0; j < nfinr && !dup; j++) dup = fin_remat[j].r == o.fixed;
                    if (!dup) fin_remat[nfinr++] = (remat_req){o.fixed, o.reg};
                } else {
                    bool dup = false;
                    for (uint32_t j = 0; j < nfin && !dup; j++) dup = fin[j].dst.index == o.fixed;
                    const unsigned at = lv.kind == M_LOC_REG ? 64 : here(x, o.reg, 0);
                    if (!dup) fin[nfin++] = (m_move){{M_LOC_REG, o.fixed}, at < 64 ? (m_loc){M_LOC_REG, at} : lv, wide(x, o.reg)};
                }
                ops[k] = in_reg(o, o.fixed);
            } else if (reused[k]) {
                /* set with its def below */
            } else if (lv.kind == M_LOC_REG) {
                ops[k] = in_reg(o, lv.index);
            } else if (!rm && !picked(&p, o.reg) && o.cons == M_C_ANY && d && k < d->nops && (d->ops[k].kinds & K(M_OK_MEM)) &&
                       (x->t->maxmem == 0 || inmem < x->t->maxmem)) {
                m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = lv.index};
                uint32_t mk = 0;
                ok(x, m_mem_new(x->m, x->f2, &mm, &mk));
                ops[k] = m_memop(mk);
                ops[k].role = M_USE;
                inmem++;
            } else if (rm) {
                unsigned r = 0;
                if (!scratch_for(x, &p, o.reg, &r)) return;
                if (!((rl_done | p.kept) >> r & 1)) {
                    remat_loads[nrl++] = (remat_req){r, o.reg};
                    rl_done |= 1ull << r;
                }
                ops[k] = in_reg(o, r);
            } else {
                unsigned r = 0;
                if (!scratch_for(x, &p, o.reg, &r)) return;
                bool have = p.kept >> r & 1;
                for (uint32_t j = 0; j < nload && !have; j++) have = loads[j].dst.index == r;
                if (!have) loads[nload++] = (m_move){{M_LOC_REG, r}, lv, wide(x, o.reg)};
                ops[k] = in_reg(o, r);
            }
        }
    }
    /* defs */
    p.making = true;
    for (uint32_t k = 0; k < in->nops && !x->refused; k++) {
        m_opnd o = *m_func_opnd(f, in->ops + k);
        if (o.kind != M_OK_REG || o.role != M_DEF || o.phys) continue;
        m_loc lw = o.reg < f->vregs.len ? x->loc[o.reg] : (m_loc){M_LOC_NONE, 0};
        bool rm = is_remat_unalloc(x, o.reg);
        if (lw.kind == M_LOC_NONE && !rm) {
            refuse(x, "a value defined without a location");
            return;
        }
        unsigned r = 0;
        if (o.cons == M_C_FIXED) {
            r = o.fixed;
            if (!rm) fout[nfout++] = (m_move){lw, {M_LOC_REG, r}, wide(x, o.reg)};
        } else {
            if (lw.kind == M_LOC_REG) {
                r = lw.index;
            } else {
                if (!scratch_for(x, &p, o.reg, &r)) return;
                if (!rm) post[npost++] = (m_move){lw, {M_LOC_REG, r}, wide(x, o.reg)};
            }
            if (o.cons == M_C_REUSE) {
                if (o.reuse >= in->nops) {
                    refuse(x, "a def reuses an operand that is not there");
                    return;
                }
                const m_opnd *u = m_func_opnd(f, in->ops + o.reuse);
                if (u->kind != M_OK_REG || u->phys || u->reg >= f->vregs.len) {
                    refuse(x, "a def reuses an operand that is not a value");
                    return;
                }
                if (is_remat_unalloc(x, u->reg)) {
                    pre_remat[nprer++] = (remat_req){r, u->reg};
                } else {
                    m_loc lu = x->loc[u->reg];
                    if (lu.kind != M_LOC_REG) { /* where it is by then: after the moves above */
                        uint64_t over = fixed;
                        for (uint32_t j = 0; j < nload; j++) over |= 1ull << loads[j].dst.index;
                        for (uint32_t j = 0; j < nrl; j++) over |= 1ull << remat_loads[j].r;
                        for (uint32_t j = 0; j < npre; j++) over |= 1ull << pre[j].dst.index;
                        const unsigned at = x->holds[r] == u->reg && !(over >> r & 1) ? r : here(x, u->reg, over);
                        if (at < 64) lu = (m_loc){M_LOC_REG, at};
                    }
                    if (lu.kind != M_LOC_REG || lu.index != r) pre[npre++] = (m_move){{M_LOC_REG, r}, lu, wide(x, u->reg)};
                }
                ops[o.reuse] = in_reg(*u, r);
            }
        }
        ops[k] = in_reg(o, r);
    }
    if ((nload || nrl || npre || nprer || nfin || nfinr) && after_cond)
        refuse(x, "an instruction after a conditional branch needs its operands moved");
    if ((nfout || npost) && (fl & (M_IF_TERM | M_IF_COND))) refuse(x, "a branch defines a value");
    if (x->refused || x->err != G_OK) return;
    par(x, b, fin, nfin);
    for (uint32_t k = 0; k < nfinr; k++) remat_emit(x, b, fin_remat[k].v, fin_remat[k].r);
    for (uint32_t k = 0; k < nload; k++) ok(x, m_move_emit(x->m, x->f2, b, loads[k].dst, loads[k].src, loads[k].wide ? 16 : 8));
    for (uint32_t k = 0; k < nrl; k++) remat_emit(x, b, remat_loads[k].v, remat_loads[k].r);
    for (uint32_t k = 0; k < npre; k++) ok(x, m_move_emit(x->m, x->f2, b, pre[k].dst, pre[k].src, pre[k].wide ? 16 : 8));
    for (uint32_t k = 0; k < nprer; k++) remat_emit(x, b, pre_remat[k].v, pre_remat[k].r);
    ok(x, m_emit(x->m, x->f2, b, in->op, in->width, in->cc, ops, in->nops, in->loc, &x->at2[i]));
    par(x, b, fout, nfout);
    for (uint32_t k = 0; k < npost; k++) ok(x, m_move_emit(x->m, x->f2, b, post[k].dst, post[k].src, post[k].wide ? 16 : 8));
}

#define MANY (M_NONE - 1)
/* By block: the one block that goes to it, by one edge; no block's number when there are more, or none. */
static void preds(const sc *x, uint32_t *pred) {
    const m_func *f = x->f;
    for (uint32_t b = 0; b < f->blocks.len; b++) pred[b] = MANY;
    for (uint32_t b = 0; b < f->blocks.len; b++)
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_BLOCK && o->reg < f->blocks.len) pred[o->reg] = pred[o->reg] == MANY ? b : M_NONE;
            }
        }
}

/* Takes out what is put away and never read. */
static void unread(sc *x) {
    m_func *g = x->f2;
    bool *read = alloc(x, g->slots.len, sizeof *read);
    if (!read) return;
    for (uint32_t s = 0; s < x->nown; s++) read[s] = x->param[s]; /* the checker wants a jump to give each */
    for (unsigned out = 0; out < 2; out++)
        for (uint32_t b = 0; b < g->blocks.len; b++) {
            uint32_t before = M_NONE;
            for (uint32_t i = m_func_block(g, b)->first, next; i != M_NONE; i = next) {
                m_inst *in = m_func_inst(g, i);
                next = in->next;
                const m_instdesc *d = m_desc(x->t, in->op);
                const m_opnd *to = in->nops ? m_func_opnd(g, in->ops) : nullptr;
                const bool puts = d && (d->flags & M_IF_MOVE) && in->nops == 2 && to->kind == M_OK_MEM && value_at(x, to) != M_NONE;
                if (out && puts && !read[m_func_mem(g, to->reg)->slot]) {
                    if (before == M_NONE) m_func_block(g, b)->first = next;
                    else m_func_inst(g, before)->next = next;
                    if (next == M_NONE) m_func_block(g, b)->last = before;
                    m_func_block(g, b)->ninsts--;
                    continue;
                }
                before = i;
                for (uint32_t k = puts; !out && k < in->nops; k++) {
                    const m_opnd *o = m_func_opnd(g, in->ops + k);
                    if (o->kind == M_OK_MEM && m_func_mem(g, o->reg)->slot < g->slots.len) read[m_func_mem(g, o->reg)->slot] = true;
                }
            }
        }
}

/* What the allocator does not take: as m_alloc_spill. */
static void check_input(sc *x) {
    const m_func *f = x->f;
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        unsigned c = m_func_vreg(f, v)->cls;
        if (c != M_RC_INT && c != M_RC_FLOAT && c != M_RC_FLAGS)
            refuse(x, "a value of a class the allocator does not take");
    }
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_inst *in = m_func_inst(f, i);
        if (in->nops > MAX_OPS) refuse(x, "an instruction has more operands than the allocator takes");
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if (o->kind == M_OK_REG && o->phys)
                refuse(x, "physical register operands before allocation are not taken yet");
            if (o->kind == M_OK_REG && o->cons == M_C_STACK) refuse(x, "stack operands are not allocated yet");
            if (o->kind == M_OK_REG && o->cons == M_C_FIXED && o->fixed >= 64)
                refuse(x, "a fixed register out of range");
            if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
                const m_mem *mm = m_func_mem(f, o->reg);
                if ((mm->base != M_NONE && mm->base_phys) || (mm->index != M_NONE && mm->index_phys))
                    refuse(x, "physical register operands before allocation are not taken yet");
            }
        }
    }
}

g_err m_alloc_scan(m_mod *m, const m_func *f, g_arena *a, m_alloc_out *out) {
    if (m == nullptr || f == nullptr || a == nullptr || out == nullptr || m->target == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    sc x = {.m = m, .t = m->target, .f = f, .a = a, .park = M_NONE, .movescratch = 64, .wscratch = M_P_NONE};
    /* the pool: caller-saved, then callee-saved; the first callee-saved only when no slot is
     * aligned past 16 (the frame then keeps it); the moves' scratch is a reserved integer
     * register that nothing fixes */
    bool big_align = false;
    for (uint32_t s = 0; s < f->slots.len; s++) big_align |= m_func_slot(f, s)->align > 16;
    for (unsigned pass = 0; pass < 2; pass++) {
        bool first_cs = true;
        for (uint32_t r = 0; r < x.t->npregs && r < 64; r++) {
            const m_pregdesc *pd = &x.t->pregs[r];
            if (pd->cls != M_RC_INT && pd->cls != M_RC_FLOAT) continue;
            if (pd->flags & M_PR_RESERVED) continue;
            bool cs = pd->flags & M_PR_CALLEE_SAVED;
            if (cs != (pass == 1)) continue;
            if (cs && pd->cls == M_RC_INT && first_cs) {
                first_cs = false;
                if (big_align) continue;
            }
            x.order[x.norder++] = r;
            x.inpool |= 1ull << r;
        }
    }
    /* 16-byte values: the last float-class register is kept out of the pool for their moves */
    for (uint32_t v = 0; v < f->vregs.len && x.wscratch == M_P_NONE; v++) {
        if (!wide(&x, v)) continue;
        for (unsigned k = x.norder; k-- > 0 && x.wscratch == M_P_NONE;) {
            if (x.t->pregs[x.order[k]].cls != M_RC_FLOAT) continue;
            x.wscratch = x.order[k];
            x.inpool &= ~(1ull << x.wscratch);
            memmove(&x.order[k], &x.order[k + 1], (x.norder - k - 1) * sizeof x.order[0]);
            x.norder--;
        }
        if (x.wscratch == M_P_NONE) refuse(&x, "the target has no register to move 16-byte values through");
        break;
    }
    check_input(&x);
    for (uint32_t r = 0; r < x.t->npregs && r < 64 && x.movescratch == 64; r++) {
        const m_pregdesc *pd = &x.t->pregs[r];
        if (pd->cls != M_RC_INT || !(pd->flags & M_PR_SCRATCH)) continue;
        bool named = false; /* fixed by an operand: then it is not free between instructions */
        for (uint32_t i = 0; i < f->insts.len && !named; i++) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops && !named; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                named = o->kind == M_OK_REG && o->cons == M_C_FIXED && o->fixed == r;
            }
        }
        if (!named) x.movescratch = r;
    }
    if (x.movescratch == 64) refuse(&x, "the target has no scratch register for moves");
    ok(&x, m_live_build(m, f, a, &x.l));
    ok(&x, m_func_new(m, f->sym, &x.f2));
    if (x.err != G_OK) return x.err;
    out->f2 = x.f2;
    for (uint32_t b = 1; b < f->blocks.len; b++) {
        uint32_t nb = 0;
        ok(&x, m_block_new(m, x.f2, &nb));
    }
    for (uint32_t b = 0; b < f->blocks.len && x.err == G_OK; b++)
        m_func_block(x.f2, b)->cold = m_func_block(f, b)->cold;
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        uint32_t n = 0;
        ok(&x, m_vreg_new(m, x.f2, (m_rclass)m_func_vreg(f, v)->cls, m_func_vreg(f, v)->width, &n));
    }
    for (uint32_t s = 0; s < f->slots.len; s++) { /* the same slots, argument areas as such */
        uint32_t n = 0;
        ok(&x, m_slot_new(m, x.f2, m_func_slot(f, s)->size, m_func_slot(f, s)->align, &n));
        if (x.err == G_OK) m_func_slot(x.f2, n)->kind = m_func_slot(f, s)->kind;
    }
    uint32_t nslots = (x.l.npos + 3) / 4;
    if (nslots == 0) nslots = 1;
    x.loc = alloc(&x, f->vregs.len, sizeof *x.loc);
    x.hint = alloc(&x, f->vregs.len, sizeof *x.hint);
    x.reuse_i = alloc(&x, f->vregs.len, sizeof *x.reuse_i);
    x.reuse_v = alloc(&x, f->vregs.len, sizeof *x.reuse_v);
    x.slot_inst = alloc(&x, nslots, sizeof *x.slot_inst);
    x.slot_blk = alloc(&x, nslots, sizeof *x.slot_blk);
    x.bdepth = alloc(&x, f->blocks.len, sizeof *x.bdepth);
    x.weight = alloc(&x, f->vregs.len, sizeof *x.weight);
    x.remat = alloc(&x, f->vregs.len, sizeof *x.remat);
    x.partners = alloc(&x, (size_t)(f->vregs.len ? f->vregs.len : 1) * MAX_PARTNERS, sizeof *x.partners);
    x.scratch = alloc(&x, f->insts.len, sizeof *x.scratch);
    x.at2 = alloc(&x, f->insts.len, sizeof *x.at2);
    x.words = (x.l.npos + 63) / 64;
    x.occ = alloc(&x, (size_t)64 * (x.words ? x.words : 1), sizeof *x.occ);
    out->param_loc = alloc(&x, f->pool.len, sizeof *out->param_loc);
    if (x.err != G_OK) return x.err;
    for (uint32_t v = 0; v < f->vregs.len; v++) x.hint[v] = x.reuse_i[v] = x.reuse_v[v] = M_NONE;
    for (uint32_t s = 0; s < nslots; s++) x.slot_inst[s] = M_NONE;
    for (size_t j = 0; j < (size_t)(f->vregs.len ? f->vregs.len : 1) * MAX_PARTNERS; j++) x.partners[j] = M_NONE;
    for (uint32_t i = 0; i < f->insts.len; i++) x.at2[i] = M_NONE;
    if (!x.refused) {
        for (uint32_t b = 0; b < f->blocks.len; b++) {
            uint32_t sf = x.l.block_from[b] / 4, st = x.l.block_to[b] / 4;
            for (uint32_t s = sf; s < st && s < nslots; s++) x.slot_blk[s] = b;
            const m_block *bk = m_func_block(f, b);
            for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
                uint32_t s = x.l.inst_slot[i];
                if (s < nslots) x.slot_inst[s] = i;
            }
        }
        for (uint32_t i = 0; i < f->insts.len; i++) {
            const m_inst *in = m_func_inst(f, i);
            const m_instdesc *d = m_desc(x.t, in->op);
            /* Record two-address reuse constraints and coalescing partners. */
            if (d && (d->flags & M_IF_MOVE) && (in->width == 8 || in->width == 16) && in->nops == 2) {
                const m_opnd *o0 = m_func_opnd(f, in->ops);
                const m_opnd *o1 = m_func_opnd(f, in->ops + 1);
                if (o0->kind == M_OK_REG && !o0->phys && o1->kind == M_OK_REG && !o1->phys) {
                    add_partner(&x, o0->reg, o1->reg);
                    add_partner(&x, o1->reg, o0->reg);
                }
            }
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_BLOCK && o->nargs > 0 && o->reg < f->blocks.len) {
                    const m_block *tb = m_func_block(f, o->reg);
                    for (uint32_t j = 0; j < o->nargs && j < tb->nparams; j++) {
                        uint32_t pv = m_func_pool(f, tb->params + j);
                        uint32_t av = m_func_pool(f, o->args + j);
                        add_partner(&x, pv, av);
                        add_partner(&x, av, pv);
                    }
                }
                if (o->kind != M_OK_REG || o->phys || o->role != M_DEF || o->cons != M_C_REUSE || o->reg >= f->vregs.len)
                    continue;
                const m_opnd *u = o->reuse < in->nops ? m_func_opnd(f, in->ops + o->reuse) : nullptr;
                x.reuse_i[o->reg] = i;
                x.reuse_v[o->reg] = u && u->kind == M_OK_REG && !u->phys ? u->reg : M_NONE;
                if (x.reuse_v[o->reg] != M_NONE) {
                    add_partner(&x, o->reg, x.reuse_v[o->reg]);
                    add_partner(&x, x.reuse_v[o->reg], o->reg);
                }
            }
        }
        policy_loop_depths(&x, x.bdepth);
        detect_remat(&x);
        for (uint32_t k = 0; k < x.l.norder; k++) {
            const m_block *bk = m_func_block(f, x.l.order[k]);
            for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) blocks_of(&x, i);
        }
        for (unsigned r = 0; r < 64; r++)
            if (x.nblk[r]) qsort(x.blks[r], x.nblk[r], sizeof(blk), blk_cmp);
    }
    if (!x.refused) assign(&x);
    if (!x.refused && x.err == G_OK) reserve_scratch(&x);
    if (x.err != G_OK) return x.err;
    x.nown = x.f2->slots.len;
    x.own = alloc(&x, x.nown, sizeof *x.own);
    x.param = alloc(&x, x.nown, sizeof *x.param);
    uint32_t *pred = alloc(&x, f->blocks.len, sizeof *pred); /* by block: the only one that goes to it, or M_NONE */
    uint32_t **ends = alloc(&x, f->blocks.len, sizeof *ends);
    if (x.err != G_OK) return x.err;
    for (uint32_t s = 0; s < x.nown; s++) x.own[s] = M_NONE;
    for (uint32_t v = 0; v < f->vregs.len; v++)
        if (x.loc[v].kind == M_LOC_SLOT && x.loc[v].index < x.nown) x.own[x.loc[v].index] = v;
    for (uint32_t b = 0; b < f->blocks.len; b++)
        for (uint32_t j = 0; j < m_func_block(f, b)->nparams; j++) {
            const uint32_t v = m_func_pool(f, m_func_block(f, b)->params + j);
            if (v < f->vregs.len && x.loc[v].kind == M_LOC_SLOT && x.loc[v].index < x.nown) x.param[x.loc[v].index] = true;
        }
    preds(&x, pred);
    for (uint32_t b = 0; b < f->blocks.len && x.err == G_OK; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t v = m_func_pool(f, bk->params + j);
            out->param_loc[bk->params + j] = v < f->vregs.len ? x.loc[v] : (m_loc){M_LOC_NONE, 0};
        }
        if (x.refused) continue;
        /* what the registers have at the end of the one block before this one, they have here */
        const uint32_t *h = pred[b] < b ? ends[pred[b]] : nullptr;
        for (unsigned r = 0; r < 64; r++) x.holds[r] = h ? h[r] : M_NONE;
        bool after_cond = false;
        for (uint32_t i = bk->first; i != M_NONE && !x.refused && x.err == G_OK; i = m_func_inst(f, i)->next) {
            inst(&x, b, i, after_cond);
            seen(&x);
            const m_instdesc *d = m_desc(x.t, m_func_inst(f, i)->op);
            after_cond = d && (d->flags & M_IF_COND);
        }
        bool any = false;
        for (unsigned r = 0; r < 64 && !any; r++) any = x.holds[r] != M_NONE;
        if (any && (ends[b] = alloc(&x, 64, sizeof **ends))) memcpy(ends[b], x.holds, sizeof x.holds);
    }
    if (!x.refused) unread(&x);
    if (x.err != G_OK) return x.err;
    out->origin = alloc(&x, x.f2->insts.len, sizeof *out->origin);
    if (x.err != G_OK) return x.err;
    for (uint32_t i = 0; i < x.f2->insts.len; i++) out->origin[i] = M_NONE;
    for (uint32_t i = 0; i < f->insts.len; i++)
        if (x.at2[i] != M_NONE) out->origin[x.at2[i]] = i;
    out->refused = x.refused;
    return G_OK;
}
