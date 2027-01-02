/* low_rvsdg.c — Structured RVSDG lifting, Tarjan SCC RV_PHI detection,
 * strict Stack IR bytecode verifier, and `--emit-rvsdg` dump (RFC-0169).
 */
#include "low_rvsdg.h"
#include "low_ir_priv.h"
#include "low_mem.h"
#include "low_fmt.h"
#include <string.h>

/* ── Allocator helpers wired through `proven_allocator_t` ── */
static void *rv_alloc(proven_allocator_t a, proven_size_t sz) {
    if (!a.alloc_fn) return low_alloc(sz);
    proven_result_mem_mut_t r = a.alloc_fn(a.ctx, sz ? sz : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : NULL;
}

static void *rv_zalloc(proven_allocator_t a, proven_size_t n, proven_size_t sz) {
    if (sz && n > (proven_size_t)-1 / sz) return NULL;
    proven_size_t b = n * sz;
    unsigned char *p = (unsigned char *)rv_alloc(a, b ? b : 1);
    if (p && b) memset(p, 0, b);
    return p;
}

static void *rv_realloc(proven_allocator_t a, void *p, proven_size_t old_sz, proven_size_t new_sz) {
    if (!p) return rv_alloc(a, new_sz);
    if (!a.realloc_fn) return low_realloc(p, old_sz, new_sz);
    proven_result_mem_mut_t r = a.realloc_fn(a.ctx, p, old_sz, new_sz ? new_sz : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : NULL;
}

static void rv_free(proven_allocator_t a, void *p) {
    if (!p) return;
    if (!a.free_fn) { low_free(p); return; }
    a.free_fn(a.ctx, p);
}

/* ── Stack delta table (single source of truth: LOW_IR_OPINFO in low_ir_ops.def) ── */
int low_rv_word_delta(const low_ir_t *ir, const low_ir_ins_t *in, int *pops, int *pushes) {
    if (!ir || !in || !pops || !pushes) return -1;
    const low_ir_opinfo_t *info = low_ir_opinfo(in->w);
    if (!info) return -1;
    if (in->w == IRW_ASM) return -1;
    if (in->w == IRW_RANDBYTES || in->w == IRW_SPOP || in->w == IRW_TIMELOCAL ||
        in->w == IRW_TIMENOW || in->w == IRW_TIMESLEEP) return -1;
    if (info->pops == IR_POP_EXTERN) {
        *pops = (int)((proven_u64)in->a >> 16);
        *pushes = info->pushes;
        return 0;
    }
    if (info->pops == IR_POP_CALL) { *pops = (int)ir->defs[IR_CALL_IDX(in->a)].nparams; *pushes = info->pushes; return 0; }
    if (info->pops == IR_POP_DEF16) { *pops = (int)ir->defs[in->a & 0xffff].nparams; *pushes = info->pushes; return 0; }
    if (info->pops == IR_POP_MAKE) { *pops = (int)ir->makes[in->a].nfields; *pushes = info->pushes; return 0; }
    *pops = (int)info->pops;
    *pushes = (int)info->pushes;
    return 0;
}

/* ── Whole-unit Tarjan SCC (`RV_PHI`) & unified property propagation ── */
typedef struct {
    const low_ir_t *ir;
    proven_i32     *dfn, *lowv, *scc_of, *stk;
    bool           *onstk;
    proven_size_t   sp, timer, n;
    low_rv_unit_t  *u;
} rv_scc_t;

static void rv_scc_dfs(rv_scc_t *s, proven_size_t v) {
    s->dfn[v] = s->lowv[v] = (proven_i32)(++s->timer);
    s->stk[s->sp++] = (proven_i32)v;
    s->onstk[v] = true;
    const low_ir_def_t *d = &s->ir->defs[v];
    for (proven_size_t j = 0; j < d->ncode; j++) {
        if (d->code[j].w != IRW_CALL) continue;
        proven_size_t w = IR_CALL_IDX(d->code[j].a);
        if (w >= s->n) continue;
        if (!s->dfn[w]) {
            rv_scc_dfs(s, w);
            if (s->lowv[w] < s->lowv[v]) s->lowv[v] = s->lowv[w];
        } else if (s->onstk[w] && s->dfn[w] < s->lowv[v]) {
            s->lowv[v] = s->dfn[w];
        }
    }
    if (s->lowv[v] == s->dfn[v]) {
        proven_size_t start = s->sp;
        while (s->sp > 0) {
            proven_size_t u_idx = (proven_size_t)s->stk[--s->sp];
            s->onstk[u_idx] = false;
            if (u_idx == v) {
                proven_size_t cnt = start - s->sp;
                bool self_rec = false;
                if (cnt == 1) {
                    const low_ir_def_t *dv = &s->ir->defs[v];
                    for (proven_size_t k = 0; k < dv->ncode; k++)
                        if (dv->code[k].w == IRW_CALL && IR_CALL_IDX(dv->code[k].a) == v) {
                            self_rec = true; break;
                        }
                }
                proven_i32 sid = (proven_i32)s->u->nphis;
                if (cnt > 1 || self_rec) {
                    low_rv_phi_t *p = (low_rv_phi_t *)rv_realloc(
                        s->u->work, s->u->phis,
                        s->u->nphis * sizeof(low_rv_phi_t),
                        (s->u->nphis + 1) * sizeof(low_rv_phi_t));
                    if (p) {
                        s->u->phis = p;
                        low_rv_phi_t *phi = &s->u->phis[s->u->nphis++];
                        phi->scc_id = sid;
                        phi->nmembers = cnt;
                        phi->members = (proven_size_t *)rv_alloc(s->u->work, cnt * sizeof(proven_size_t));
                        for (proven_size_t m = 0; m < cnt; m++) {
                            proven_size_t mem = (proven_size_t)s->stk[s->sp + m];
                            s->scc_of[mem] = sid;
                            s->u->defs[mem].scc_id = sid;
                            s->u->defs[mem].in_phi = true;
                            if (phi->members) phi->members[m] = mem;
                        }
                    }
                } else {
                    s->scc_of[v] = -1;
                    s->u->defs[v].scc_id = -1;
                    s->u->defs[v].in_phi = false;
                }
                break;
            }
        }
    }
}

static bool rv_word_uses_pool(low_irw_t w) {
    switch (w) {
        case IRW_WRAP_SOME: case IRW_WRAP_OK: case IRW_WRAP_ERR:
        case IRW_MAKE: case IRW_SNEW: case IRW_BNEW:
        case IRW_TSPAWN: case IRW_CHNEW: case IRW_ALLOCB: case IRW_GROWB:
        case IRW_LBUF: case IRW_LBUFC: case IRW_BFILL:
        case IRW_RDIN: case IRW_ARGV: case IRW_ENVGET:
        case IRW_DOPEN: case IRW_DREAD: case IRW_FTYPE: case IRW_LTYPE:
        case IRW_NPAIR: case IRW_NSEND: case IRW_NRECV:
        case IRW_NLISTEN: case IRW_NPORT: case IRW_NCONNECT: case IRW_NRESOLVE: case IRW_NACCEPT:
        case IRW_PSPAWN: case IRW_PREAD: case IRW_PPOLL: case IRW_PWAIT: case IRW_PWAITANY:
        case IRW_RNEW: case IRW_RREAD: case IRW_RWRITE:
        case IRW_TTYREAD: case IRW_TTYSIZE:
            return true;
        default:
            return false;
    }
}

static bool rv_word_has_effect(low_irw_t w) {
    switch (w) {
        case IRW_WRITE: case IRW_RDIN: case IRW_ALLOCB: case IRW_GROWB:
        case IRW_RMARK: case IRW_RRESET:
        case IRW_RNEW: case IRW_RREAD: case IRW_RWRITE:
        case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK:
        case IRW_DOPEN: case IRW_DREAD: case IRW_DCLOSE:
        case IRW_FTYPE: case IRW_LTYPE: case IRW_DMAKE: case IRW_PREMOVE: case IRW_PRENAME:
        case IRW_TTYRAW: case IRW_TTYREAD: case IRW_TTYSIZE:
        case IRW_TIMENOW: case IRW_TIMESLEEP: case IRW_TIMELOCAL: case IRW_RANDBYTES:
        case IRW_NPAIR: case IRW_NSEND: case IRW_NRECV: case IRW_NCLOSE:
        case IRW_NLISTEN: case IRW_NPORT: case IRW_NCONNECT: case IRW_NRESOLVE: case IRW_NACCEPT:
        case IRW_PSPAWN: case IRW_PREAD: case IRW_PPOLL: case IRW_PWAIT: case IRW_PWAITANY: case IRW_PKILL:
        case IRW_ALOAD: case IRW_ASTORE:
        case IRW_AADD: case IRW_ASUB: case IRW_AAND: case IRW_AOR:
        case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS: case IRW_AFENCE: case IRW_SFENCE:
        case IRW_PREFETCH:
        case IRW_ASEND: case IRW_TASEND: case IRW_DRAIN: case IRW_SCHED:
        case IRW_TSPAWN: case IRW_YIELD: case IRW_CHNEW: case IRW_CHSEND: case IRW_CHRECV:
        case IRW_AWAIT: case IRW_CANCELSCOPE:
        case IRW_ASM: case IRW_EXTERN: case IRW_CSTR2STR: case IRW_STR2CSTR:
            return true;
        default:
            return false;
    }
}

static bool rv_word_mutates_mem(low_irw_t w) {
    switch (w) {
        case IRW_ISTORE: case IRW_SWAP: case IRW_FSTORE: case IRW_SCOPY:
        case IRW_SPUSH: case IRW_SPOP_INTO: case IRW_SPOP:
        case IRW_BREMOVE:
        case IRW_VSTORE: case IRW_VSTOREM:
        case IRW_BFILL:
        case IRW_AESCTR: case IRW_GHASH: case IRW_CHACHA20: case IRW_POLY1305:
        case IRW_AESGCM: case IRW_CHAPOLY: case IRW_SHA256: case IRW_SHA512: case IRW_SHA384:
        case IRW_RANDBYTES: case IRW_RDIN: case IRW_RREAD: case IRW_FREAD:
        case IRW_DREAD: case IRW_NRECV: case IRW_PREAD: case IRW_TTYREAD:
        case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND:
        case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS:
            return true;
        default:
            return false;
    }
}

static bool rv_word_reads_mem(low_irw_t w) {
    switch (w) {
        case IRW_INDEX: case IRW_FIELD: case IRW_DEREF: case IRW_ENCODE:
        case IRW_VLOAD: case IRW_VLOADM: case IRW_VARRAY:
        case IRW_HASH64: case IRW_CRC32: case IRW_FINDBYTE: case IRW_OFFIN: case IRW_SAMESL: case IRW_ELEMCK:
        case IRW_CONTAINS: case IRW_COUNT: case IRW_BEMPTY: case IRW_BSUBSET:
        case IRW_SCOPY: case IRW_VIEW: case IRW_TRYVIEW:
            return true;
        default:
            return rv_word_mutates_mem(w);
    }
}

/* ── Strict Stack IR Verifier ── */
bool low_rv_verify_code(const low_ir_t *ir, const low_ir_def_t *d, const low_ir_ins_t *code,
                        proven_size_t ncode, proven_size_t nlocals) {
    if (!ir || !d || !code || ncode == 0 || ncode > 8192) return false;
    int *entry_sp = (int *)low_alloc(ncode * sizeof(int));
    proven_size_t *q = (proven_size_t *)low_alloc(ncode * sizeof(proven_size_t));
    if (!entry_sp || !q) { low_free(entry_sp); low_free(q); return false; }
    for (proven_size_t i = 0; i < ncode; i++) entry_sp[i] = -1;
    proven_size_t qh = 0, qt = 0;
    entry_sp[0] = 0;
    q[qt++] = 0;

    bool ok = true;
    while (qh < qt && ok) {
        proven_size_t pc = q[qh++];
        int sp = entry_sp[pc];
        while (pc < ncode && ok) {
            const low_ir_ins_t *in = &code[pc];
            int pops = 0, pushes = 0;
            if (low_rv_word_delta(ir, in, &pops, &pushes) != 0) { ok = false; break; }
            if (sp < pops) { ok = false; break; }
            sp -= pops;
            if (in->w == IRW_LOAD || in->w == IRW_STORE || in->w == IRW_REF ||
                in->w == IRW_MREF || in->w == IRW_SPOP_INTO) {
                if (in->a < 0 || (proven_size_t)in->a >= nlocals) { ok = false; break; }
            }
            if (in->w == IRW_CALL) {
                if (IR_CALL_IDX(in->a) >= ir->ndefs) { ok = false; break; }
            }
            if (sp + pushes >= 256) { ok = false; break; }
            sp += pushes;

            if (in->w == IRW_RET || in->w == IRW_PANIC) {
                if (in->w == IRW_RET && sp != 0) { ok = false; break; }
                break;
            }
            if (in->w == IRW_BR) {
                if (in->a < 0 || (proven_size_t)in->a >= ncode) { ok = false; break; }
                proven_size_t tgt = (proven_size_t)in->a;
                if (entry_sp[tgt] < 0) { entry_sp[tgt] = sp; q[qt++] = tgt; }
                else if (entry_sp[tgt] != sp) { ok = false; }
                break;
            }
            if (in->w == IRW_BRZ) {
                if (in->a < 0 || (proven_size_t)in->a >= ncode) { ok = false; break; }
                proven_size_t tgt = (proven_size_t)in->a;
                if (entry_sp[tgt] < 0) { entry_sp[tgt] = sp; q[qt++] = tgt; }
                else if (entry_sp[tgt] != sp) { ok = false; break; }
                if (pc + 1 >= ncode) { ok = false; break; }
                if (entry_sp[pc + 1] < 0) { entry_sp[pc + 1] = sp; q[qt++] = pc + 1; break; }
                if (entry_sp[pc + 1] != sp) { ok = false; break; }
                break;
            }
            if (in->w == IRW_SWITCH) {
                proven_i64 span = in->a;
                if (span < 0 || pc + 1 + (proven_size_t)span >= ncode) { ok = false; break; }
                for (proven_i64 k = 0; k <= span; k++) {
                    const low_ir_ins_t *bi = &code[pc + 1 + (proven_size_t)k];
                    if (bi->w != IRW_BR || bi->a < 0 || (proven_size_t)bi->a >= ncode) { ok = false; break; }
                    proven_size_t tgt = (proven_size_t)bi->a;
                    if (entry_sp[tgt] < 0) { entry_sp[tgt] = sp; q[qt++] = tgt; }
                    else if (entry_sp[tgt] != sp) { ok = false; break; }
                }
                break;
            }
            pc++;
            if (pc < ncode && entry_sp[pc] >= 0) {
                if (entry_sp[pc] != sp) ok = false;
                break;
            }
        }
    }
    low_free(entry_sp);
    low_free(q);
    return ok;
}

/* ── RVSDG Def Arena Builders ── */
static proven_i32 rv_new_region(low_rv_unit_t *u, low_rv_def_t *rd, proven_i32 parent_reg,
                                proven_i32 parent_node, proven_size_t entry_pc, proven_size_t exit_pc) {
    if (rd->nregions >= rd->cap_regions) {
        proven_size_t ncap = rd->cap_regions ? rd->cap_regions * 2 : 16;
        low_rv_region_t *nr = (low_rv_region_t *)rv_realloc(
            u->work, rd->regions, rd->cap_regions * sizeof(low_rv_region_t), ncap * sizeof(low_rv_region_t));
        if (!nr) return -1;
        rd->regions = nr; rd->cap_regions = ncap;
    }
    proven_i32 id = (proven_i32)rd->nregions++;
    low_rv_region_t *r = &rd->regions[id];
    memset(r, 0, sizeof *r);
    r->parent_region = parent_reg;
    r->parent_node = parent_node;
    r->entry_pc = entry_pc;
    r->exit_pc = exit_pc;
    r->result_val = -1;
    return id;
}

static proven_i32 rv_new_val(low_rv_unit_t *u, low_rv_def_t *rd, proven_i32 prod_node,
                             low_irw_t op, proven_i64 a, proven_i32 reg_id) {
    if (rd->nvals >= rd->cap_vals) {
        proven_size_t ncap = rd->cap_vals ? rd->cap_vals * 2 : 64;
        low_rv_val_t *nv = (low_rv_val_t *)rv_realloc(
            u->work, rd->vals, rd->cap_vals * sizeof(low_rv_val_t), ncap * sizeof(low_rv_val_t));
        if (!nv) return -1;
        rd->vals = nv; rd->cap_vals = ncap;
    }
    proven_i32 id = (proven_i32)rd->nvals++;
    low_rv_val_t *v = &rd->vals[id];
    memset(v, 0, sizeof *v);
    v->producer_node = prod_node;
    v->op = op;
    v->a = a;
    v->region_id = reg_id;
    v->slot_src = -1;
    v->mem_root = -1;
    v->cse_rep = -1;
    v->temp_slot = -1;
    return id;
}

static proven_i32 rv_new_node(low_rv_unit_t *u, low_rv_def_t *rd, low_rv_kind_t kind, proven_i32 reg_id) {
    if (rd->nnodes >= rd->cap_nodes) {
        proven_size_t ncap = rd->cap_nodes ? rd->cap_nodes * 2 : 64;
        low_rv_node_t *nn = (low_rv_node_t *)rv_realloc(
            u->work, rd->nodes, rd->cap_nodes * sizeof(low_rv_node_t), ncap * sizeof(low_rv_node_t));
        if (!nn) return -1;
        rd->nodes = nn; rd->cap_nodes = ncap;
    }
    proven_i32 id = (proven_i32)rd->nnodes++;
    low_rv_node_t *nd = &rd->nodes[id];
    memset(nd, 0, sizeof *nd);
    nd->kind = kind;
    nd->region_id = reg_id;
    nd->out_val = -1;
    nd->mem_root = -1;
    nd->folded_arm = -1;
    nd->pred_val = -1;
    nd->cond_region = -1;
    nd->body_region = -1;
    return id;
}

static bool rv_region_append(low_rv_unit_t *u, low_rv_def_t *rd, proven_i32 reg_id, proven_i32 node_id) {
    low_rv_region_t *r = &rd->regions[reg_id];
    if (r->nnodes >= r->cap) {
        proven_size_t ncap = r->cap ? r->cap * 2 : 16;
        proven_i32 *nn = (proven_i32 *)rv_realloc(
            u->work, r->nodes, r->cap * sizeof(proven_i32), ncap * sizeof(proven_i32));
        if (!nn) return false;
        r->nodes = nn; r->cap = ncap;
    }
    r->nodes[r->nnodes++] = node_id;
    return true;
}

static bool rv_set_node_inputs(low_rv_unit_t *u, low_rv_node_t *nd, const proven_i32 *vals, proven_size_t nin) {
    nd->nin = nin;
    if (nin <= RV_MAX_INLINE_IN) {
        if (nin) memcpy(nd->in_vals, vals, nin * sizeof(proven_i32));
        return true;
    }
    nd->in_ext = (proven_i32 *)rv_alloc(u->work, nin * sizeof(proven_i32));
    if (!nd->in_ext) return false;
    memcpy(nd->in_ext, vals, nin * sizeof(proven_i32));
    return true;
}

/* ── Scalar & Memory Partition Helpers ── */
static bool rv_slot_is_plain_scalar(const low_ir_def_t *d, proven_size_t slot, bool *is_flt) {
    *is_flt = false;
    if (slot < d->nparams) {
        if (slot < 32 && ((d->param_slice | d->param_struct | d->param_bset | d->param_opt |
                           d->param_vec | d->param_cap) & (1u << slot)))
            return false;
        if (slot < 64 && ((d->param_w128 >> slot) & 1ull)) return false;
        if (slot < 32 && ((d->param_flt >> slot) & 1u)) { *is_flt = true; return true; }
        return true;
    }
    if (slot < 64 && ((d->loc_w128 >> slot) & 1ull)) return false;
    if (slot < 64 && ((d->mtmp >> slot) & 1ull)) return false;
    return false; /* unannotated local: inferred conservatively from stored value */
}

static bool rv_veq(proven_u8str_view_t v, const char *s) {
    proven_size_t n = strlen(s);
    return v.size == n && memcmp(v.ptr, s, n) == 0;
}

static void rv_classify_simple(const low_rv_unit_t *u, const low_ir_def_t *d,
                               const low_rv_def_t *rd, low_rv_node_t *nd,
                               const proven_i32 *in_vals, proven_size_t nin,
                               const bool *slot_flt, const bool *slot_scalar,
                               bool *out_scalar, bool *out_flt, proven_i32 *out_mem_root) {
    const low_ir_ins_t *in = &nd->ins;
    *out_scalar = false;
    *out_flt = false;
    *out_mem_root = -1;
    proven_u32 st = RV_ST_NONE;

    if (in->w == IRW_CALL) {
        proven_size_t ci = IR_CALL_IDX(in->a);
        const low_ir_def_t *callee = &u->ir->defs[ci];
        if (!u->defs[ci].prop_notrap) st |= RV_ST_TRAP;
        if (u->defs[ci].prop_has_pool) st |= RV_ST_POOL;
        if (!callee->is_calc || callee->effects != 0) st |= RV_ST_EFF;
        if (u->defs[ci].prop_mut_params) {
            st |= RV_ST_MEM;
            nd->is_mem_write = true;
        }
        if ((callee->param_slice | callee->param_struct) != 0) {
            st |= RV_ST_MEM;
        }
        /* RFC-0170: if callee takes slice/struct params and all first two are marked disjoint, keep root info */
        if (nin > 0 && rd->vals[in_vals[0]].mem_root >= 0) *out_mem_root = rd->vals[in_vals[0]].mem_root;
        if (!callee->out_ptr) {
            if (rv_veq(callee->out_tyname, "f64") || rv_veq(callee->out_tyname, "f32")) {
                *out_flt = true;
                *out_scalar = true;
            } else if (rv_veq(callee->out_tyname, "u8") || rv_veq(callee->out_tyname, "u16") ||
                       rv_veq(callee->out_tyname, "u32") || rv_veq(callee->out_tyname, "u64") ||
                       rv_veq(callee->out_tyname, "usize") || rv_veq(callee->out_tyname, "i8") ||
                       rv_veq(callee->out_tyname, "i16") || rv_veq(callee->out_tyname, "i32") ||
                       rv_veq(callee->out_tyname, "i64") || rv_veq(callee->out_tyname, "isize") ||
                       rv_veq(callee->out_tyname, "bool")) {
                *out_scalar = true;
            }
        }
        nd->state_mask = st;
        return;
    }

    if (!low_ir_word_safe(in) && in->w != IRW_BR && in->w != IRW_BRZ &&
        in->w != IRW_SWITCH && in->w != IRW_DROP && in->w != IRW_RET) {
        st |= RV_ST_TRAP;
    }
    if (rv_word_uses_pool(in->w)) st |= RV_ST_POOL;
    if (rv_word_has_effect(in->w)) st |= RV_ST_EFF;
    if (rv_word_reads_mem(in->w)) {
        st |= RV_ST_MEM;
        if (nin > 0 && rd->vals[in_vals[0]].mem_root >= 0)
            *out_mem_root = rd->vals[in_vals[0]].mem_root;
    }
    if (rv_word_mutates_mem(in->w)) nd->is_mem_write = true;

    /* Determine scalar-ness and float-ness cleanly without touching aggregates/slices */
    switch (in->w) {
        case IRW_CONST:
            *out_scalar = true; break;
        case IRW_FCONST:
            *out_scalar = true; *out_flt = true; break;
        case IRW_LOAD:
            if (in->a >= 0 && (proven_size_t)in->a < IR_MAXLOCALS) {
                proven_size_t sl = (proven_size_t)in->a;
                *out_scalar = slot_scalar[sl];
                *out_flt = slot_flt[sl];
                *out_mem_root = (proven_i32)sl;
            }
            break;
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_NEG:
            if (in->a & IR_TY_FLT) *out_flt = true;
            if ((nin > 0 && rd->vals[in_vals[0]].is_scalar) &&
                !(in->a & IR_SRC_W128))
                *out_scalar = true;
            break;
        case IRW_DIV: case IRW_MOD:
            if (in->a & IR_TY_FLT) *out_flt = true;
            *out_scalar = (nin == 2 && rd->vals[in_vals[0]].is_scalar && rd->vals[in_vals[1]].is_scalar);
            break;
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
            if (nin == 2 && rd->vals[in_vals[0]].is_scalar && rd->vals[in_vals[1]].is_scalar)
                *out_scalar = true;
            break;
        case IRW_AND: case IRW_OR: case IRW_NOT:
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT:
        case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
        case IRW_ROTL: case IRW_ROTR: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ:
        case IRW_BSWAP: case IRW_MULHI:
            if (!(in->a & IR_SRC_W128) && (nin == 0 || rd->vals[in_vals[0]].is_scalar))
                *out_scalar = true;
            break;
        case IRW_LEN: case IRW_COUNT: case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR:
        case IRW_HASVAL: case IRW_CONTAINS: case IRW_BEMPTY: case IRW_BSUBSET:
            *out_scalar = true; break;
        case IRW_CAST:
            if ((in->a & 0xff) == 0) *out_flt = true;
            if (!(in->a & IR_SRC_W128) && nin == 1 && rd->vals[in_vals[0]].is_scalar)
                *out_scalar = true;
            break;
        case IRW_SUBSLICE: case IRW_VARRAY:
            if (nin > 0) *out_mem_root = rd->vals[in_vals[0]].mem_root;
            break;
        case IRW_LBUF: case IRW_LBUFC:
            *out_mem_root = 64 + (proven_i32)(rd->nnodes & 63);
            break;
        case IRW_STORE:
            *out_mem_root = (in->a >= 0) ? (proven_i32)in->a : -1;
            break;
        default:
            break;
    }
    (void)d;
    nd->state_mask = st;
}

/* ── Structured Region Lifter ── */
typedef struct {
    low_rv_unit_t *u;
    const low_ir_def_t *d;
    low_rv_def_t *rd;
    proven_size_t n;
    const low_ir_ins_t *code;
    bool *is_loop_hdr;
    proven_size_t *loop_end;     /* 1 + back-edge BR pc for loop header h */
    proven_size_t *max_fwd_in;   /* for CFG containment checks */
    bool *slot_scalar;
    bool *slot_flt;
    int *block_sp;
    proven_size_t vst_sp;
    proven_i32 vst[256];
} rv_lift_t;

static bool rv_can_lift_simple(const low_ir_def_t *d) {
    if (!d->lowered || d->is_extern || d->is_actor || d->ncode == 0) return false;
    for (proven_size_t i = 0; i < d->ncode; i++) {
        switch (d->code[i].w) {
            case IRW_ASM: case IRW_YIELD: case IRW_AWAIT:
            case IRW_CHSEND: case IRW_CHRECV: case IRW_TSPAWN:
            case IRW_ASEND: case IRW_TASEND: case IRW_DRAIN: case IRW_SCHED:
            case IRW_CANCELSCOPE: case IRW_EXTERN: case IRW_TRY:
                return false;
            case IRW_CALL:   // ★ RFC-0171 — `parallel do` 갈래: C 백엔드가 그 꼴(<읽기>* CALL STORE)을 그대로 읽어 나란히 돌린다 — 옮기지 않는다
                if (d->code[i].a & IR_CALL_PD) return false;
                break;
            default:
                break;
        }
    }
    return true;
}

static bool rv_lift_emit_ins(rv_lift_t *L, proven_size_t pc, proven_i32 reg_id) {
    const low_ir_ins_t *in = &L->code[pc];
    int pops = 0, pushes = 0;
    if (low_rv_word_delta(L->u->ir, in, &pops, &pushes) != 0) return false;
    if (L->vst_sp < (proven_size_t)pops) {
        L->rd->fallback_why = "operand stack underflow";
        return false;
    }
    proven_i32 inv[32];
    proven_i32 *pin = inv;
    if ((proven_size_t)pops > 32) {
        pin = (proven_i32 *)rv_alloc(L->u->work, (proven_size_t)pops * sizeof(proven_i32));
        if (!pin) return false;
    }
    for (int k = pops - 1; k >= 0; k--) {
        proven_i32 v = L->vst[--L->vst_sp];
        pin[k] = v;
        if (v >= 0 && (proven_size_t)v < L->rd->nvals)
            L->rd->vals[v].use_count++;
    }
    proven_i32 nid = rv_new_node(L->u, L->rd, RV_SIMPLE, reg_id);
    if (nid < 0) { if (pin != inv) rv_free(L->u->work, pin); return false; }
    low_rv_node_t *nd = &L->rd->nodes[nid];
    nd->ins = *in;
    nd->entry_pc = pc;
    nd->exit_pc = pc + 1;
    if (!rv_set_node_inputs(L->u, nd, pin, (proven_size_t)pops)) {
        if (pin != inv) rv_free(L->u->work, pin);
        return false;
    }

    bool out_sc = false, out_fl = false;
    proven_i32 mroot = -1;
    rv_classify_simple(L->u, L->d, L->rd, nd, pin, (proven_size_t)pops,
                       L->slot_flt, L->slot_scalar, &out_sc, &out_fl, &mroot);
    nd->mem_root = mroot;

    if (in->w == IRW_STORE && pops == 1 && in->a >= 0 && (proven_size_t)in->a < IR_MAXLOCALS) {
        proven_size_t sl = (proven_size_t)in->a;
        const low_rv_val_t *sv = &L->rd->vals[pin[0]];
        if (!sv->is_scalar) { L->slot_scalar[sl] = false; L->slot_flt[sl] = false; }
        else if (sl >= L->d->nparams) {
            if (!L->slot_scalar[sl]) { L->slot_scalar[sl] = true; L->slot_flt[sl] = sv->is_flt; }
            else if (L->slot_flt[sl] != sv->is_flt) { L->slot_scalar[sl] = false; }
        }
    }

    if (pushes == 1) {
        proven_i32 ov = rv_new_val(L->u, L->rd, nid, in->w, in->a, reg_id);
        if (ov < 0) { if (pin != inv) rv_free(L->u->work, pin); return false; }
        nd = &L->rd->nodes[nid]; /* realloc safety */
        nd->out_val = ov;
        low_rv_val_t *v = &L->rd->vals[ov];
        v->is_scalar = out_sc;
        v->is_flt = out_fl;
        v->mem_root = mroot;
        if (in->w == IRW_CONST) { v->const_known = true; v->const_val = in->a; }
        if (in->w == IRW_LOAD && in->a >= 0) v->slot_src = (proven_i32)in->a;
        L->vst[L->vst_sp++] = ov;
    }
    if (pin != inv) rv_free(L->u->work, pin);
    L->rd->nodes_before++;
    return rv_region_append(L->u, L->rd, reg_id, nid);
}

static bool rv_lift_span(rv_lift_t *L, proven_size_t start_pc, proven_size_t stop_pc, proven_i32 reg_id) {
    proven_size_t pc = start_pc;
    proven_size_t saved_base = L->vst_sp;
    while (pc < stop_pc) {
        if (L->block_sp[pc] < 0) {
            /* Unreachable padding (e.g. dead DROP after PANIC); stop region cleanly */
            break;
        }
        /* Check structured loop header: single entry at `pc`, back-edge from `L->loop_end[pc] - 1` */
        if (L->is_loop_hdr[pc] && L->loop_end[pc] > pc && L->loop_end[pc] <= stop_pc &&
            pc >= L->rd->regions[reg_id].entry_pc &&
            !(reg_id > 0 && pc == L->rd->regions[reg_id].entry_pc &&
              L->rd->nodes[L->rd->regions[reg_id].parent_node].kind == RV_THETA)) {
            proven_size_t lend = L->loop_end[pc];
            if (L->vst_sp != saved_base) {
                L->rd->fallback_why = "non-empty stack at loop header";
                return false;
            }
            /* Ensure no external jump targets inside `(pc, lend)` */
            for (proven_size_t x = pc + 1; x < lend; x++) {
                if (L->max_fwd_in[x] == 999999u) { /* marked external entry */
                    L->rd->fallback_why = "irreducible loop entry";
                    return false;
                }
            }
            proven_i32 tnid = rv_new_node(L->u, L->rd, RV_THETA, reg_id);
            if (tnid < 0) return false;
            proven_i32 breg = rv_new_region(L->u, L->rd, reg_id, tnid, pc, lend - 1);
            if (breg < 0) return false;
            low_rv_node_t *tn = &L->rd->nodes[tnid];
            tn->body_region = breg;
            tn->entry_pc = pc;
            tn->exit_pc = lend;
            tn->pretested = true; /* conservative: allow 0-trip unless proven otherwise */
            L->rd->nodes_before++;
            if (!rv_region_append(L->u, L->rd, reg_id, tnid)) return false;

            /* Lift body [pc, lend - 1); exclude the trailing back-edge BR pc itself */
            if (!rv_lift_span(L, pc, lend - 1, breg)) return false;
            L->vst_sp = saved_base;
            pc = lend;
            continue;
        }

        const low_ir_ins_t *in = &L->code[pc];
        if (in->w == IRW_RET || in->w == IRW_PANIC) {
            if (!rv_lift_emit_ins(L, pc, reg_id)) return false;
            L->rd->regions[reg_id].exit_kind = (in->w == IRW_RET) ? RV_EXIT_RET : RV_EXIT_PANIC;
            L->rd->regions[reg_id].exit_target_pc = pc;
            return true;
        }
        if (in->w == IRW_BR) {
            proven_size_t tgt = (proven_size_t)in->a;
            if (!rv_lift_emit_ins(L, pc, reg_id)) return false;
            L->rd->regions[reg_id].exit_kind = RV_EXIT_BR;
            L->rd->regions[reg_id].exit_target_pc = tgt;
            return true;
        }
        if (in->w == IRW_BRZ) {
            proven_size_t else_pc = (proven_size_t)in->a;
            if (else_pc <= pc || else_pc > stop_pc) {
                /* Backward or escaping BRZ (do-while exit or multi-break) */
                if (!rv_lift_emit_ins(L, pc, reg_id)) return false;
                pc++;
                continue;
            }
            /* Forward conditional within [pc+1, stop_pc]: pop predicate on stack */
            if (L->vst_sp == 0) { L->rd->fallback_why = "empty stack at brz"; return false; }
            proven_i32 pred = L->vst[--L->vst_sp];
            if (pred >= 0 && (proven_size_t)pred < L->rd->nvals)
                L->rd->vals[pred].use_count++;

            /* Determine join_pc: look at instruction just before `else_pc` */
            proven_size_t join_pc = else_pc;
            bool has_else = false;
            bool arm0_exits = false;
            if (else_pc > pc + 1) {
                const low_ir_ins_t *tail0 = &L->code[else_pc - 1];
                if (tail0->w == IRW_BR && (proven_size_t)tail0->a >= else_pc && (proven_size_t)tail0->a <= stop_pc) {
                    join_pc = (proven_size_t)tail0->a;
                    has_else = (join_pc > else_pc);
                } else if (tail0->w == IRW_RET || tail0->w == IRW_PANIC || tail0->w == IRW_BR) {
                    /* Early return/break in arm0: arm1 starts at else_pc and continues remainder or joins */
                    arm0_exits = true;
                    join_pc = else_pc;
                }
            }
            /* If arm0 exits early (`RET`/`BR`) and `L->block_sp[else_pc] == saved_base`, keep it simple:
             * 1-arm gamma `[pc+1, else_pc)` with empty arm1; or if `has_else`, 2-arm `[pc+1, else_pc-1)` + `[else_pc, join_pc)`. */
            if (L->vst_sp != saved_base) {
                /* Value-producing conditional (e.g. short-circuit `and`/`or`/`value_or`) */
                /* Keep both arms as flat-guarded or fallback cleanly if stack non-empty */
                L->vst_sp++; /* undo pred pop; fall through linearly as fallback only if merge differs */
                /* Re-evaluate cleanly: fall back on value-carrying diamond CFG so Stack IR semantics stay exact */
                L->rd->fallback_why = "value-carrying branch diamond";
                return false;
            }
            proven_i32 gnid = rv_new_node(L->u, L->rd, RV_GAMMA, reg_id);
            if (gnid < 0) return false;
            proven_size_t arm0_end = (has_else || (!arm0_exits && L->code[else_pc - 1].w == IRW_BR && (proven_size_t)L->code[else_pc - 1].a == join_pc))
                                     ? (else_pc - 1) : else_pc;
            proven_i32 reg0 = rv_new_region(L->u, L->rd, reg_id, gnid, pc + 1, arm0_end);
            proven_i32 reg1 = rv_new_region(L->u, L->rd, reg_id, gnid, else_pc, join_pc);
            if (reg0 < 0 || reg1 < 0) return false;
            low_rv_node_t *gn = &L->rd->nodes[gnid];
            gn->pred_val = pred;
            gn->narms = 2;
            gn->arm_regions[0] = reg0;
            gn->arm_regions[1] = reg1;
            gn->entry_pc = pc;
            gn->exit_pc = join_pc;
            gn->ins = *in;
            L->rd->nodes_before++;
            if (!rv_region_append(L->u, L->rd, reg_id, gnid)) return false;

            if (!rv_lift_span(L, pc + 1, arm0_end, reg0)) return false;
            L->vst_sp = saved_base;
            if (has_else) {
                if (!rv_lift_span(L, else_pc, join_pc, reg1)) return false;
                L->vst_sp = saved_base;
            }
            (void)arm0_exits;
            pc = join_pc;
            continue;
        }
        if (in->w == IRW_SWITCH) {
            proven_i64 span = in->a;
            if (span < 0 || pc + 1 + (proven_size_t)span >= stop_pc || (proven_size_t)(span + 1) > RV_MAX_INLINE_ARM) {
                L->rd->fallback_why = "large switch span";
                return false;
            }
            if (L->vst_sp != saved_base + 1) {
                L->rd->fallback_why = "non-base stack at switch";
                return false;
            }
            /* Lift N-arm switch into fallback unless arms cleanly bracket within stop_pc;
             * find common post-switch join_pc across arm tails */
            proven_size_t tbl_end = pc + 1 + (proven_size_t)span + 1;
            proven_size_t min_tgt = stop_pc, max_tgt = 0;
            for (proven_i64 k = 0; k <= span; k++) {
                proven_size_t t = (proven_size_t)L->code[pc + 1 + (proven_size_t)k].a;
                if (t < tbl_end || t > stop_pc) { L->rd->fallback_why = "non-forward switch"; return false; }
                if (t < min_tgt) min_tgt = t;
                if (t > max_tgt) max_tgt = t;
            }
            proven_i32 pred = L->vst[--L->vst_sp];
            if (pred >= 0 && (proven_size_t)pred < L->rd->nvals)
                L->rd->vals[pred].use_count++;
            /* Find join_pc as target of arm0's trailing BR if any */
            proven_size_t join_pc = max_tgt;
            for (proven_size_t x = tbl_end; x < stop_pc; x++) {
                if (L->code[x].w == IRW_BR && (proven_size_t)L->code[x].a >= max_tgt &&
                    (proven_size_t)L->code[x].a <= stop_pc) {
                    join_pc = (proven_size_t)L->code[x].a;
                    break;
                }
            }
            proven_i32 gnid = rv_new_node(L->u, L->rd, RV_GAMMA, reg_id);
            if (gnid < 0) return false;
            low_rv_node_t *gn = &L->rd->nodes[gnid];
            gn->pred_val = pred;
            gn->is_switch = true;
            gn->narms = (proven_size_t)span + 1;
            gn->entry_pc = pc;
            gn->exit_pc = join_pc;
            gn->ins = *in;
            L->rd->nodes_before++;
            if (!rv_region_append(L->u, L->rd, reg_id, gnid)) return false;

            for (proven_i64 k = 0; k <= span; k++) {
                proven_size_t a_start = (proven_size_t)L->code[pc + 1 + (proven_size_t)k].a;
                proven_size_t a_end = join_pc;
                for (proven_i64 k2 = 0; k2 <= span; k2++) {
                    proven_size_t other = (proven_size_t)L->code[pc + 1 + (proven_size_t)k2].a;
                    if (other > a_start && other < a_end) a_end = other;
                }
                if (a_end > a_start && L->code[a_end - 1].w == IRW_BR &&
                    (proven_size_t)L->code[a_end - 1].a == join_pc)
                    a_end--;
                proven_i32 areg = rv_new_region(L->u, L->rd, reg_id, gnid, a_start, a_end);
                if (areg < 0) return false;
                L->rd->nodes[gnid].arm_regions[k] = areg;
                if (a_start < a_end) {
                    if (!rv_lift_span(L, a_start, a_end, areg)) return false;
                    L->vst_sp = saved_base;
                }
            }
            pc = join_pc;
            continue;
        }

        if (!rv_lift_emit_ins(L, pc, reg_id)) return false;
        pc++;
    }
    if (L->vst_sp != saved_base) {
        L->rd->fallback_why = "unbalanced region exit stack";
        return false;
    }
    return true;
}

static void rv_compute_stack_and_loops(rv_lift_t *L) {
    proven_size_t n = L->n;
    for (proven_size_t i = 0; i < n; i++) L->block_sp[i] = -1;
    proven_size_t *q = (proven_size_t *)rv_alloc(L->u->work, n * sizeof(proven_size_t));
    if (!q) return;
    proven_size_t qh = 0, qt = 0;
    L->block_sp[0] = 0;
    q[qt++] = 0;
    while (qh < qt) {
        proven_size_t pc = q[qh++];
        int sp = L->block_sp[pc];
        while (pc < n) {
            const low_ir_ins_t *in = &L->code[pc];
            int pops = 0, pushes = 0;
            if (low_rv_word_delta(L->u->ir, in, &pops, &pushes) != 0) break;
            if (sp < pops) break;
            sp = sp - pops + pushes;
            if (in->w == IRW_RET || in->w == IRW_PANIC) break;
            if (in->w == IRW_BR) {
                proven_size_t tgt = (proven_size_t)in->a;
                if (tgt < n) {
                    if (tgt <= pc) {
                        L->is_loop_hdr[tgt] = true;
                        if (pc + 1 > L->loop_end[tgt]) L->loop_end[tgt] = pc + 1;
                    }
                    if (L->block_sp[tgt] < 0) { L->block_sp[tgt] = sp; q[qt++] = tgt; }
                }
                break;
            }
            if (in->w == IRW_BRZ) {
                proven_size_t tgt = (proven_size_t)in->a;
                if (tgt < n && L->block_sp[tgt] < 0) { L->block_sp[tgt] = sp; q[qt++] = tgt; }
                if (pc + 1 < n && L->block_sp[pc + 1] < 0) { L->block_sp[pc + 1] = sp; q[qt++] = pc + 1; }
                break;
            }
            if (in->w == IRW_SWITCH) {
                proven_i64 span = in->a;
                for (proven_i64 k = 0; k <= span && pc + 1 + (proven_size_t)k < n; k++) {
                    proven_size_t tgt = (proven_size_t)L->code[pc + 1 + (proven_size_t)k].a;
                    if (tgt < n && L->block_sp[tgt] < 0) { L->block_sp[tgt] = sp; q[qt++] = tgt; }
                }
                break;
            }
            pc++;
            if (pc < n && L->block_sp[pc] < 0) { L->block_sp[pc] = sp; }
            else break;
        }
    }
    /* Detect any forward branch crossing INTO a loop body (irreducible CFG) */
    for (proven_size_t i = 0; i < n; i++) {
        if (L->block_sp[i] < 0) continue;
        const low_ir_ins_t *in = &L->code[i];
        if (in->w == IRW_BR || in->w == IRW_BRZ) {
            proven_size_t tgt = (proven_size_t)in->a;
            if (tgt < n && i < tgt) {
                for (proven_size_t h = 0; h < tgt; h++) {
                    if (L->is_loop_hdr[h] && i < h && tgt > h && tgt < L->loop_end[h])
                        L->max_fwd_in[tgt] = 999999u;
                }
            }
        }
    }
    rv_free(L->u->work, q);
}

static void rv_lift_def(low_rv_unit_t *u, proven_size_t di) {
    const low_ir_def_t *d = &u->ir->defs[di];
    low_rv_def_t *rd = &u->defs[di];
    rd->def_idx = di;
    rd->opt_nlocals = d->nlocals;

    if (!d->lowered) { rd->fallback_why = "unlowered op"; u->total_fallback++; return; }
    if (d->is_extern) { rd->fallback_why = "extern C declaration"; u->total_fallback++; return; }
    if (d->is_actor) { rd->fallback_why = "actor handler"; u->total_fallback++; return; }
    if (!rv_can_lift_simple(d)) { rd->fallback_why = "contains asm/concurrency/try"; u->total_fallback++; return; }
    if (d->ncode > 4096) { rd->fallback_why = "code exceeds 4096 words"; u->total_fallback++; return; }
    if (!low_rv_verify_code(u->ir, d, d->code, d->ncode, d->nlocals)) {
        rd->fallback_why = "pre-lift stack check failed";
        u->total_fallback++;
        return;
    }

    proven_u64 aliased = 0;
    if (d->takes_ref_arg) {
        for (proven_size_t q = 0; q < d->nparams && q < 64; q++) aliased |= (1ull << q);
    }
    for (proven_size_t k = 0; k < d->ncode; k++) {
        if ((d->code[k].w == IRW_REF || d->code[k].w == IRW_MREF) &&
            d->code[k].a >= 0 && d->code[k].a < 64)
            aliased |= (1ull << d->code[k].a);
    }
    rd->aliased_slots = aliased;

    bool slot_sc[IR_MAXLOCALS] = {0}, slot_fl[IR_MAXLOCALS] = {0};
    for (proven_size_t q = 0; q < d->nparams && q < IR_MAXLOCALS; q++) {
        bool fl = false;
        slot_sc[q] = rv_slot_is_plain_scalar(d, q, &fl);
        slot_fl[q] = fl;
        if (slot_sc[q] && (q < 64 && ((aliased >> q) & 1ull))) slot_sc[q] = false;
    }

    rv_lift_t L = {
        .u = u, .d = d, .rd = rd, .n = d->ncode, .code = d->code,
        .slot_scalar = slot_sc, .slot_flt = slot_fl
    };
    L.is_loop_hdr = (bool *)rv_zalloc(u->work, d->ncode, sizeof(bool));
    L.loop_end = (proven_size_t *)rv_zalloc(u->work, d->ncode, sizeof(proven_size_t));
    L.max_fwd_in = (proven_size_t *)rv_zalloc(u->work, d->ncode, sizeof(proven_size_t));
    L.block_sp = (int *)rv_alloc(u->work, d->ncode * sizeof(int));
    if (!L.is_loop_hdr || !L.loop_end || !L.max_fwd_in || !L.block_sp) {
        rv_free(u->work, L.is_loop_hdr); rv_free(u->work, L.loop_end);
        rv_free(u->work, L.max_fwd_in); rv_free(u->work, L.block_sp);
        rd->fallback_why = "out of memory";
        u->total_fallback++;
        return;
    }

    rv_compute_stack_and_loops(&L);
    proven_i32 lnid = rv_new_node(u, rd, RV_LAMBDA, -1);
    proven_i32 root = rv_new_region(u, rd, -1, lnid, 0, d->ncode);
    if (lnid >= 0 && root >= 0) {
        rd->root_region = root;
        rd->nodes[lnid].body_region = root;
        if (rv_lift_span(&L, 0, d->ncode, root)) {
            rd->ok = true;
            rd->nodes_after = rd->nodes_before;
            u->total_lifted++;
        } else {
            if (!rd->fallback_why) rd->fallback_why = "unstructured CFG";
            u->total_fallback++;
        }
    } else {
        rd->fallback_why = "out of memory";
        u->total_fallback++;
    }

    /* Count distinct memory partition roots observed */
    proven_u64 mseen = 0;
    bool seen_unk = false;
    for (proven_size_t i = 0; i < rd->nnodes; i++) {
        if (!(rd->nodes[i].state_mask & RV_ST_MEM)) continue;
        if (rd->nodes[i].mem_root < 0) seen_unk = true;
        else if (rd->nodes[i].mem_root < 64) mseen |= (1ull << rd->nodes[i].mem_root);
        else rd->mem_roots++;
    }
    if (seen_unk) rd->mem_roots++;
    for (int b = 0; b < 64; b++) if ((mseen >> b) & 1ull) rd->mem_roots++;

    rv_free(u->work, L.is_loop_hdr);
    rv_free(u->work, L.loop_end);
    rv_free(u->work, L.max_fwd_in);
    rv_free(u->work, L.block_sp);
}

/* ── Build Whole RVSDG Unit ── */
low_rv_unit_t *low_rv_build(proven_allocator_t work, const low_ir_t *ir) {
    if (!ir) return NULL;
    low_rv_unit_t *u = (low_rv_unit_t *)rv_zalloc(work, 1, sizeof(low_rv_unit_t));
    if (!u) return NULL;
    u->work = work;
    u->ir = ir;
    u->ndefs = ir->ndefs;
    if (ir->ndefs == 0) return u;
    u->defs = (low_rv_def_t *)rv_zalloc(work, ir->ndefs, sizeof(low_rv_def_t));
    if (!u->defs) { rv_free(work, u); return NULL; }

    /* Unified properties: 1) notrap (shared fixed point), 2) pool fixed point, 3) Tarjan SCC RV_PHI */
    // ★ W-20261209-1712 — 전엔 스택에 [IR_MAXOPS] 칸(한도를 올리면 스택이 넘쳤다). 이제 op 수만큼.
    bool *notrap = rv_zalloc(work, ir->ndefs, sizeof *notrap);
    if (!notrap) { rv_free(work, u->defs); rv_free(work, u); return NULL; }
    low_ir_mark_notrap(ir, notrap);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        u->defs[i].prop_notrap = notrap[i];
        u->defs[i].prop_pure = notrap[i];
        const low_ir_def_t *d = &ir->defs[i];
        for (proven_size_t j = 0; j < d->ncode; j++) {
            if (rv_word_uses_pool(d->code[j].w)) u->defs[i].prop_has_pool = true;
            if (rv_word_mutates_mem(d->code[j].w)) u->defs[i].prop_mut_params |= 1u;
        }
        for (proven_size_t p = 0; p < d->nparams && p < 32; p++)
            if (d->param_mutw & (1u << p)) u->defs[i].prop_mut_params |= (1u << p);
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            for (proven_size_t j = 0; j < d->ncode; j++) {
                if (d->code[j].w != IRW_CALL) continue;
                proven_size_t c = IR_CALL_IDX(d->code[j].a);
                if (c < ir->ndefs && u->defs[c].prop_has_pool && !u->defs[i].prop_has_pool) {
                    u->defs[i].prop_has_pool = true;
                    changed = true;
                }
            }
        }
    }

    rv_free(work, notrap);
    rv_scc_t scc = {
        .ir = ir, .n = ir->ndefs, .u = u,
        .dfn = (proven_i32 *)rv_zalloc(work, ir->ndefs, sizeof(proven_i32)),
        .lowv = (proven_i32 *)rv_zalloc(work, ir->ndefs, sizeof(proven_i32)),
        .scc_of = (proven_i32 *)rv_zalloc(work, ir->ndefs, sizeof(proven_i32)),
        .stk = (proven_i32 *)rv_zalloc(work, ir->ndefs, sizeof(proven_i32)),
        .onstk = (bool *)rv_zalloc(work, ir->ndefs, sizeof(bool))
    };
    if (scc.dfn && scc.lowv && scc.scc_of && scc.stk && scc.onstk) {
        for (proven_size_t i = 0; i < ir->ndefs; i++)
            if (!scc.dfn[i]) rv_scc_dfs(&scc, i);
    }
    rv_free(work, scc.dfn); rv_free(work, scc.lowv);
    rv_free(work, scc.scc_of); rv_free(work, scc.stk); rv_free(work, scc.onstk);

    for (proven_size_t i = 0; i < ir->ndefs; i++)
        rv_lift_def(u, i);
    return u;
}

void low_rv_free(proven_allocator_t work, low_rv_unit_t *u) {
    if (!u) return;
    for (proven_size_t i = 0; i < u->ndefs; i++) {
        low_rv_def_t *rd = &u->defs[i];
        for (proven_size_t r = 0; r < rd->nregions; r++) rv_free(work, rd->regions[r].nodes);
        for (proven_size_t n = 0; n < rd->nnodes; n++) {
            rv_free(work, rd->nodes[n].in_ext);
            rv_free(work, rd->nodes[n].arm_ext);
            low_free(rd->nodes[n].hoisted_nodes);
        }
        rv_free(work, rd->regions);
        rv_free(work, rd->nodes);
        rv_free(work, rd->vals);
        low_free(rd->opt_code);
    }
    for (proven_size_t i = 0; i < u->nphis; i++) rv_free(work, u->phis[i].members);
    rv_free(work, u->phis);
    rv_free(work, u->defs);
    rv_free(work, u);
}

/* ── Human-Readable `--emit-rvsdg` Dump ── */
static void rv_dump_region(const low_rv_unit_t *u, const low_rv_def_t *rd,
                           proven_i32 reg_id, int ind, low_out_t *out) {
    if (reg_id < 0 || (proven_size_t)reg_id >= rd->nregions) return;
    const low_rv_region_t *r = &rd->regions[reg_id];
    for (proven_size_t k = 0; k < r->nnodes; k++) {
        const low_rv_node_t *nd = &rd->nodes[r->nodes[k]];
        for (int s = 0; s < ind; s++) low_puts(out, "  ");
        if (nd->kind == RV_GAMMA) {
            low_fpf(out, "gamma arms={} pred=v{} folded={}\n",
                    PROVEN_ARG((size_t)(nd->narms)),
                    PROVEN_ARG((long long)(nd->pred_val)),
                    PROVEN_ARG((long long)(nd->folded_arm)));
            for (proven_size_t a = 0; a < nd->narms; a++) {
                proven_i32 ar = (a < RV_MAX_INLINE_ARM) ? nd->arm_regions[a] : nd->arm_ext[a];
                for (int s = 0; s < ind + 1; s++) low_puts(out, "  ");
                low_fpf(out, "arm {}:\n", PROVEN_ARG((size_t)(a)));
                rv_dump_region(u, rd, ar, ind + 2, out);
            }
        } else if (nd->kind == RV_THETA) {
            low_fpf(out, "theta hoisted={} [{}, {})\n",
                    PROVEN_ARG((size_t)(nd->nhoisted)),
                    PROVEN_ARG((size_t)(nd->entry_pc)),
                    PROVEN_ARG((size_t)(nd->exit_pc)));
            rv_dump_region(u, rd, nd->body_region, ind + 1, out);
        } else {
            const char *wn = low_irw_name(nd->ins.w);
            low_fpf(out, "n{} {} {} -> v{} st=0x{:02x}{}\n",
                    PROVEN_ARG((long long)(r->nodes[k])),
                    proven_arg_cstr(wn ? wn : "?"),
                    PROVEN_ARG((long long)(nd->ins.a)),
                    PROVEN_ARG((long long)(nd->out_val)),
                    PROVEN_ARG((unsigned)(nd->state_mask)),
                    proven_arg_cstr(nd->dead ? " [dead]" : nd->hoisted ? " [hoisted]" : ""));
        }
    }
}

void low_rv_emit_dump(const low_rv_unit_t *u, low_out_t *out) {
    if (!u || !out) return;
    low_fpf(out, "rvsdg 1\n# lifted {} fallback {} phi {} dce {} cse {} licm {} gamma_fold {}\n",
            PROVEN_ARG((size_t)(u->total_lifted)), PROVEN_ARG((size_t)(u->total_fallback)),
            PROVEN_ARG((size_t)(u->nphis)), PROVEN_ARG((size_t)(u->total_dce)),
            PROVEN_ARG((size_t)(u->total_cse)), PROVEN_ARG((size_t)(u->total_licm)),
            PROVEN_ARG((size_t)(u->total_gamma_fold)));
    for (proven_size_t p = 0; p < u->nphis; p++) {
        low_fpf(out, "phi scc={}:", PROVEN_ARG((long long)(u->phis[p].scc_id)));
        for (proven_size_t m = 0; m < u->phis[p].nmembers; m++) {
            const low_ir_def_t *md = &u->ir->defs[u->phis[p].members[m]];
            low_puts(out, " ");
            low_write(out, md->name.ptr, md->name.size);
        }
        low_puts(out, "\n");
    }
    for (proven_size_t i = 0; i < u->ndefs; i++) {
        const low_ir_def_t *d = &u->ir->defs[i];
        const low_rv_def_t *rd = &u->defs[i];
        low_puts(out, "lambda ");
        low_write(out, d->name.ptr, d->name.size);
        if (!rd->ok) {
            low_fpf(out, " [fallback: {}]\n", proven_arg_cstr(rd->fallback_why ? rd->fallback_why : "unknown"));
            continue;
        }
        low_fpf(out, " ok nodes={}/{} mem_roots={} notrap={} pool={} dce={} cse={} licm={} gfold={} opt={}\n",
                PROVEN_ARG((size_t)(rd->nodes_before)), PROVEN_ARG((size_t)(rd->nodes_after)),
                PROVEN_ARG((size_t)(rd->mem_roots)),
                PROVEN_ARG((int)(rd->prop_notrap ? 1 : 0)),
                PROVEN_ARG((int)(rd->prop_has_pool ? 1 : 0)),
                PROVEN_ARG((size_t)(rd->dce_removed)), PROVEN_ARG((size_t)(rd->cse_merged)),
                PROVEN_ARG((size_t)(rd->licm_hoisted)), PROVEN_ARG((size_t)(rd->gamma_folded)),
                PROVEN_ARG((int)(rd->opt_applied ? 1 : 0)));
        rv_dump_region(u, rd, rd->root_region, 1, out);
    }
}
