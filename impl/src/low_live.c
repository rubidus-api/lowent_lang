/* low_live — 머리 주석은 low_live.h. */
#include <string.h>
#include "low_live.h"
#include "low_mem.h"
#include "low_fmt.h"

/* 낱말 하나의 스택 효과. 개수가 피연산자에 있는 낱말(부름 · make · extern)까지. */
static bool live_effect(const low_ir_t *ir, const low_ir_ins_t *in, uint32_t *pops, uint32_t *pushes) {
    const low_ir_opinfo_t *info = low_ir_opinfo(in->w);
    if (!info) return false;
    int p = info->pops;
    if (p == IR_POP_CALL) p = (int)ir->defs[IR_CALL_IDX(in->a)].nparams;
    else if (p == IR_POP_DEF16) p = (int)ir->defs[in->a & 0xffff].nparams;
    else if (p == IR_POP_MAKE) p = (int)ir->makes[in->a].nfields;
    else if (p == IR_POP_EXTERN) p = (int)((proven_u64)in->a >> 16);
    if (p < 0 || info->pushes < 0) return false;
    *pops = (uint32_t)p;
    *pushes = (uint32_t)info->pushes;
    return true;
}

static void bit_set(uint64_t *s, uint32_t v) { s[v / 64] |= (uint64_t)1 << (v % 64); }
static bool bit_get(const uint64_t *s, uint32_t v) { return (s[v / 64] >> (v % 64)) & 1u; }

/* 블록 하나를 앞으로 걸으며 «정의 전에 읽는 것» 과 «정의하는 것» 을 모은다. */
static void live_block(const low_ir_t *ir, const low_ir_def_t *d, const low_cfg_block *b, uint32_t depth,
                       uint64_t slot, uint64_t *use, uint64_t *def) {
    #define USE(v_) do { uint32_t v = (v_); if (!bit_get(def, v)) bit_set(use, v); } while (0)
    for (uint32_t pc = b->first; pc < b->end; pc++) {
        const low_ir_ins_t *in = &d->code[pc];
        uint32_t p = 0, q = 0;
        (void)live_effect(ir, in, &p, &q);   /* 깊이를 셀 때 이미 보았다 */
        const bool local = (in->w == IRW_LOAD || in->w == IRW_STORE || in->w == IRW_SPOP_INTO) && !((slot >> in->a) & 1u);
        for (uint32_t i = 0; i < p; i++) USE(LOW_LIVE_STACK0 + depth - p + i);
        /* C 함수 op 자신의 몸(`requires` → 부름 → `ret`)은 매개변수를 지역에서 바로 읽는다. 가변 인자 부름 자리는 스택에서 받는다. */
        if (in->w == IRW_EXTERN && d->is_extern && !d->is_variadic)
            for (uint32_t i = 0; i < (uint32_t)d->nparams; i++) USE(i);
        if (local && (in->w == IRW_LOAD || in->w == IRW_SPOP_INTO)) USE((uint32_t)in->a);
        depth -= p;
        for (uint32_t i = 0; i < q; i++) bit_set(def, LOW_LIVE_STACK0 + depth + i);
        depth += q;
        if (local && (in->w == IRW_STORE || in->w == IRW_SPOP_INTO)) bit_set(def, (uint32_t)in->a);
    }
    #undef USE
}

bool low_live_build(const low_ir_t *ir, const low_ir_def_t *d, const low_cfgraph_t *g, low_live_t *l) {
    memset(l, 0, sizeof *l);
    /* `mut_ref` 로 받은 **입력**은 부르는 쪽의 주소 하나다 — 무엇을 가리키는지는 쓰는 쪽(`gir_head`)이 가른다. 그 밖의 참조 지역은 아직 안 가른다. */
    const uint64_t own = d->nparams >= 32 ? 0xffffffffu : ((uint64_t)1 << d->nparams) - 1;
    if (d->mutref_locals & ~own) { l->skip = "a mut_ref local (references come with records)"; return true; }
    for (proven_size_t pc = 0; pc < d->ncode; pc++) {
        const low_ir_ins_t *in = &d->code[pc];
        if (in->w == IRW_ASM) { l->skip = "inline assembly"; return true; }
        if (in->w == IRW_LOAD || in->w == IRW_STORE || in->w == IRW_SPOP_INTO || in->w == IRW_REF || in->w == IRW_MREF) {
            if (in->a < 0 || in->a >= (proven_i64)LOW_LIVE_STACK0) { l->error = "a local number outside the frame"; return false; }
            if (in->w == IRW_REF || in->w == IRW_MREF) l->slot |= (uint64_t)1 << in->a;
        }
    }
    uint32_t nb = g->nblocks;
    if (!nb) return true;

    /* ① 블록 들머리의 스택 깊이 — 역후위 차례로 한 번. 들어오는 길마다 같아야 한다. */
    uint32_t maxd = 0;
    l->depth = (uint32_t *)low_alloc((size_t)nb * sizeof *l->depth);
    if (!l->depth) { l->error = "out of memory"; return false; }
    for (uint32_t b = 0; b < nb; b++) l->depth[b] = LOW_CFG_NONE;
    l->depth[0] = 0;
    for (uint32_t k = 0; k < nb; k++) {
        uint32_t v = g->order[k], dep = l->depth[v];
        if (dep == LOW_CFG_NONE) { l->error = "a block reached before any of its predecessors"; return false; }
        for (uint32_t pc = g->blocks[v].first; pc < g->blocks[v].end; pc++) {
            uint32_t p, q;
            if (!live_effect(ir, &d->code[pc], &p, &q)) { l->error = "a word with an unknown stack effect"; return false; }
            if (p > dep) { l->error = "stack underflow"; return false; }
            dep = dep - p + q;
            if (dep > maxd) maxd = dep;
        }
        for (uint32_t i = 0; i < g->blocks[v].nsucc; i++) {
            uint32_t t = g->succ[g->blocks[v].succ_at + i];
            if (l->depth[t] == LOW_CFG_NONE) l->depth[t] = dep;
            else if (l->depth[t] != dep) { l->error = "stack depth disagrees at a join"; return false; }
        }
    }
    l->nvars = LOW_LIVE_STACK0 + maxd;
    l->words = (l->nvars + 63) / 64;

    size_t W = l->words, all = (size_t)nb * W;
    l->in = (uint64_t *)low_zalloc(all, sizeof *l->in);
    l->param = (uint64_t *)low_zalloc(all, sizeof *l->param);
    uint64_t *use = (uint64_t *)low_zalloc(all, sizeof *use), *def = (uint64_t *)low_zalloc(all, sizeof *def);
    uint64_t *df = (uint64_t *)low_zalloc((size_t)nb * ((nb + 63) / 64), sizeof *df);
    uint32_t *work = (uint32_t *)low_alloc((size_t)nb * sizeof *work);
    uint8_t *queued = (uint8_t *)low_alloc(nb), *has = (uint8_t *)low_alloc(nb);
    bool ok = l->in && l->param && use && def && df && work && queued && has;
    if (!ok) { l->error = "out of memory"; goto done; }

    for (uint32_t b = 0; b < nb; b++)
        live_block(ir, d, &g->blocks[b], l->depth[b], l->slot, use + b * W, def + b * W);

    /* ② 생존 — 뒤로 고정점: in = use ∪ (∪ succ 의 in − def) */
    for (bool changed = true; changed; ) {
        changed = false;
        for (uint32_t k = nb; k-- > 0; ) {
            uint32_t v = g->order[k];
            const low_cfg_block *bk = &g->blocks[v];
            for (size_t w = 0; w < W; w++) {
                uint64_t out = 0;
                for (uint32_t i = 0; i < bk->nsucc; i++) out |= l->in[(size_t)g->succ[bk->succ_at + i] * W + w];
                uint64_t x = use[v * W + w] | (out & ~def[v * W + w]);
                if (x != l->in[v * W + w]) { l->in[v * W + w] = x; changed = true; }
            }
        }
    }
    /* ③ 지배 경계. 들머리(0)에는 «밖에서 오는 앞» 이 하나 더 있다. */
    size_t NW = (nb + 63) / 64;
    for (uint32_t b = 0; b < nb; b++) {
        const low_cfg_block *bk = &g->blocks[b];
        if (bk->npred + (b == 0 ? 1u : 0u) < 2) continue;
        for (uint32_t i = 0; i < bk->npred; i++)
            for (uint32_t r = g->pred[bk->pred_at + i]; r != LOW_CFG_NONE && r != bk->idom; r = g->blocks[r].idom)
                df[(size_t)r * NW + b / 64] |= (uint64_t)1 << (b % 64);
    }
    /* ④ 변수마다 정의 블록의 반복 지배 경계 ∩ 거기서 살아 있음. 들머리의 정의(매개변수 · 0)는 경계가 비어 있다. */
    for (uint32_t var = 0; var < l->nvars; var++) {
        if (var < LOW_LIVE_STACK0 && ((l->slot >> var) & 1u)) continue;
        uint32_t n = 0;
        memset(queued, 0, nb); memset(has, 0, nb);
        for (uint32_t b = 0; b < nb; b++) if (bit_get(def + b * W, var)) { work[n++] = b; queued[b] = 1; }
        while (n) {
            uint32_t x = work[--n];
            for (size_t w = 0; w < NW; w++)
                for (uint64_t m = df[x * NW + w]; m; m &= m - 1) {
                    uint32_t y = (uint32_t)(w * 64) + (uint32_t)__builtin_ctzll(m);
                    if (has[y]) continue;
                    has[y] = 1;
                    if (bit_get(l->in + y * W, var)) bit_set(l->param + y * W, var);
                    if (!queued[y]) { queued[y] = 1; work[n++] = y; }
                }
        }
    }
done:
    low_free(use); low_free(def); low_free(df); low_free(work); low_free(queued); low_free(has);
    return ok;
}

void low_live_free(low_live_t *l) {
    low_free(l->depth); low_free(l->in); low_free(l->param);
    l->depth = NULL; l->in = l->param = NULL;
}

static void live_put_var(low_out_t *out, uint32_t v) {
    if (v < LOW_LIVE_STACK0) low_fpf(out, " l{}", PROVEN_ARG((unsigned)v));
    else low_fpf(out, " s{}", PROVEN_ARG((unsigned)(v - LOW_LIVE_STACK0)));
}

bool low_live_dump(const low_ir_t *ir, low_out_t *out) {
    bool all = true;
    low_puts(out, "live 1\n");
    for (proven_size_t q = 0; q < ir->ndefs; q++) {
        const low_ir_def_t *d = &ir->defs[q];
        if (!d->lowered) continue;
        low_puts(out, "func ");
        low_write(out, d->name.ptr, d->name.size);
        low_fpf(out, "/{}", PROVEN_ARG((size_t)d->nparams));
        low_cfgraph_t g;
        low_live_t l = { 0 };
        if (!low_cfg_build(d->code, d->ncode, &g) || !low_live_build(ir, d, &g, &l)) {
            low_fpf(out, " error: {}\n", proven_arg_cstr(g.error ? g.error : l.error));
            all = false;
        } else if (l.skip) {
            low_fpf(out, " skipped: {}\n", proven_arg_cstr(l.skip));
        } else {
            low_puts(out, " slot");
            for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) if ((l.slot >> v) & 1u) live_put_var(out, v);
            low_puts(out, " zero");
            for (uint32_t v = (uint32_t)d->nparams; v < LOW_LIVE_STACK0; v++)
                if (g.nblocks && low_live_bit(l.in, &l, 0, v)) live_put_var(out, v);
            low_putc(out, '\n');
            for (uint32_t b = 0; b < g.nblocks; b++) {
                low_fpf(out, "  b{} depth {} params", PROVEN_ARG((unsigned)b), PROVEN_ARG((unsigned)l.depth[b]));
                for (uint32_t v = 0; v < l.nvars; v++) if (low_live_bit(l.param, &l, b, v)) live_put_var(out, v);
                low_putc(out, '\n');
            }
        }
        low_live_free(&l);
        low_cfg_free(&g);
    }
    return all;
}
