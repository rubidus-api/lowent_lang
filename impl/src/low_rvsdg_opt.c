/* low_rvsdg_opt.c — RVSDG optimizations (Anc* DCE, dominating CSE, theta LICM,
 * constant gamma folding) and verified re-materialization for C emission (RFC-0169).
 */
#include "low_rvsdg.h"
#include "low_ir_priv.h"
#include "low_mem.h"
#include <string.h>

static proven_i32 rv_node_in(const low_rv_node_t *nd, proven_size_t idx) {
    return (nd->nin <= RV_MAX_INLINE_IN) ? nd->in_vals[idx] : nd->in_ext[idx];
}

static proven_i32 rv_arm_reg(const low_rv_node_t *nd, proven_size_t idx) {
    return (nd->narms <= RV_MAX_INLINE_ARM) ? nd->arm_regions[idx] : nd->arm_ext[idx];
}

static bool rv_compute_subpure(const low_rv_def_t *rd, bool *subpure) {
    for (proven_size_t i = 0; i < rd->nvals; i++) subpure[i] = false;
    for (proven_size_t i = 0; i < rd->nvals; i++) {
        const low_rv_val_t *v = &rd->vals[i];
        if (v->producer_node < 0) continue;
        const low_rv_node_t *nd = &rd->nodes[v->producer_node];
        if (nd->kind != RV_SIMPLE || nd->dead || nd->state_mask != RV_ST_NONE || nd->is_mem_write)
            continue;
        bool ok = true;
        for (proven_size_t k = 0; k < nd->nin; k++) {
            proven_i32 iv = rv_node_in(nd, k);
            if (iv < 0 || (proven_size_t)iv >= rd->nvals || !subpure[iv]) { ok = false; break; }
        }
        subpure[i] = ok;
    }
    return true;
}

static void rv_release_inputs_cascade(low_rv_def_t *rd, proven_i32 nid, bool allow_kill_prod, proven_size_t *dce_cnt) {
    low_rv_node_t *nd = &rd->nodes[nid];
    for (proven_size_t k = 0; k < nd->nin; k++) {
        proven_i32 iv = rv_node_in(nd, k);
        if (iv < 0 || (proven_size_t)iv >= rd->nvals) continue;
        if (rd->vals[iv].use_count > 0) rd->vals[iv].use_count--;
        if (!allow_kill_prod || rd->vals[iv].use_count != 0) continue;
        proven_i32 pn = rd->vals[iv].producer_node;
        if (pn < 0 || (proven_size_t)pn >= rd->nnodes) continue;
        low_rv_node_t *p = &rd->nodes[pn];
        if (p->kind == RV_SIMPLE && !p->dead && !p->hoisted &&
            p->state_mask == RV_ST_NONE && !p->is_mem_write &&
            rd->vals[iv].cse_rep < 0 && rd->vals[iv].temp_slot < 0) {
            p->dead = true;
            if (dce_cnt) (*dce_cnt)++;
            rv_release_inputs_cascade(rd, pn, true, dce_cnt);
        }
    }
}

/* Unconditionally total pure opcode check safe even for 0-trip `pretested` theta hoisting */
static bool rv_op_total_for_hoist(const low_rv_node_t *nd) {
    if (nd->kind != RV_SIMPLE || nd->state_mask != RV_ST_NONE || nd->is_mem_write) return false;
    const low_ir_ins_t *in = &nd->ins;
    switch (in->w) {
        case IRW_CONST: case IRW_FCONST: case IRW_LOAD:
        case IRW_LEN: case IRW_COUNT: case IRW_BEMPTY: case IRW_BSUBSET:
        case IRW_NOT: case IRW_AND: case IRW_OR:
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT:
        case IRW_WSHL: case IRW_WSHR: case IRW_ROTL: case IRW_ROTR:
        case IRW_POPCNT: case IRW_BSWAP: case IRW_MULHI:
            return true;
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_NEG:
            /* Note: IR_POL_PROVEN alone is NOT unconditionally safe at preheader when trip count == 0 */
            return (in->a & (IR_POL_WRAP | IR_POL_SAT | IR_TY_FLT)) != 0;
        case IRW_CAST:
            return (in->a & (IR_POL_WRAP | IR_POL_SAT)) != 0 || (in->a & 0xff) == 0;
        default:
            return false;
    }
}

/* ── Pass 1: Constant propagation + Gamma Constant Folding ── */
typedef struct {
    bool       known;
    proven_i64 val;
} rv_cval_t;

static void rv_collect_mut_slots_reg(const low_rv_def_t *rd, proven_i32 reg_id, proven_u64 *mut_mask) {
    if (reg_id < 0 || (proven_size_t)reg_id >= rd->nregions) return;
    const low_rv_region_t *r = &rd->regions[reg_id];
    for (proven_size_t i = 0; i < r->nnodes; i++) {
        const low_rv_node_t *nd = &rd->nodes[r->nodes[i]];
        if (nd->kind == RV_SIMPLE && !nd->dead) {
            if ((nd->ins.w == IRW_STORE || nd->ins.w == IRW_SPOP_INTO) &&
                nd->ins.a >= 0 && nd->ins.a < 64)
                *mut_mask |= (1ull << nd->ins.a);
        } else if (nd->kind == RV_GAMMA) {
            proven_size_t s = (nd->folded_arm >= 0) ? (proven_size_t)nd->folded_arm : 0;
            proven_size_t e = (nd->folded_arm >= 0) ? (proven_size_t)nd->folded_arm + 1 : nd->narms;
            for (proven_size_t a = s; a < e; a++)
                rv_collect_mut_slots_reg(rd, rv_arm_reg(nd, a), mut_mask);
        } else if (nd->kind == RV_THETA) {
            rv_collect_mut_slots_reg(rd, nd->body_region, mut_mask);
        }
    }
}

static void rv_fold_gamma_reg(low_rv_def_t *rd, proven_i32 reg_id, rv_cval_t *slots) {
    if (reg_id < 0 || (proven_size_t)reg_id >= rd->nregions) return;
    const low_rv_region_t *r = &rd->regions[reg_id];
    for (proven_size_t i = 0; i < r->nnodes; i++) {
        proven_i32 nid = r->nodes[i];
        low_rv_node_t *nd = &rd->nodes[nid];
        if (nd->kind == RV_SIMPLE && !nd->dead) {
            if (nd->out_val >= 0) {
                low_rv_val_t *ov = &rd->vals[nd->out_val];
                if (nd->ins.w == IRW_CONST) {
                    ov->const_known = true; ov->const_val = nd->ins.a;
                } else if (nd->ins.w == IRW_LOAD && nd->ins.a >= 0 && nd->ins.a < 64 &&
                           !(rd->aliased_slots & (1ull << nd->ins.a)) &&
                           slots[nd->ins.a].known) {
                    ov->const_known = true; ov->const_val = slots[nd->ins.a].val;
                } else if (nd->ins.w == IRW_NOT && nd->nin == 1) {
                    proven_i32 iv = rv_node_in(nd, 0);
                    if (iv >= 0 && rd->vals[iv].const_known) {
                        ov->const_known = true;
                        ov->const_val = rd->vals[iv].const_val ? 0 : 1;
                    }
                } else if ((nd->ins.w == IRW_EQ || nd->ins.w == IRW_NE) && nd->nin == 2) {
                    proven_i32 v0 = rv_node_in(nd, 0), v1 = rv_node_in(nd, 1);
                    if (v0 >= 0 && v1 >= 0 && rd->vals[v0].const_known && rd->vals[v1].const_known) {
                        bool eq = (rd->vals[v0].const_val == rd->vals[v1].const_val);
                        ov->const_known = true;
                        ov->const_val = (nd->ins.w == IRW_EQ) ? (eq ? 1 : 0) : (eq ? 0 : 1);
                    }
                }
            }
            if (nd->ins.w == IRW_STORE && nd->nin == 1 && nd->ins.a >= 0 && nd->ins.a < 64) {
                proven_i32 iv = rv_node_in(nd, 0);
                if (iv >= 0 && rd->vals[iv].const_known && !(rd->aliased_slots & (1ull << nd->ins.a))) {
                    slots[nd->ins.a].known = true;
                    slots[nd->ins.a].val = rd->vals[iv].const_val;
                } else {
                    slots[nd->ins.a].known = false;
                }
            } else if (nd->ins.w == IRW_SPOP_INTO && nd->ins.a >= 0 && nd->ins.a < 64) {
                slots[nd->ins.a].known = false;
            }
        } else if (nd->kind == RV_GAMMA) {
            if (nd->pred_val >= 0 && rd->vals[nd->pred_val].const_known && nd->narms >= 2 && nd->folded_arm < 0) {
                proven_i64 cv = rd->vals[nd->pred_val].const_val;
                if (!nd->is_switch) {
                    nd->folded_arm = (cv != 0) ? 0 : 1;
                } else {
                    nd->folded_arm = (cv >= 0 && cv < (proven_i64)(nd->narms - 1))
                                     ? (proven_i32)cv : (proven_i32)(nd->narms - 1);
                }
                rd->gamma_folded++;
                if (rd->vals[nd->pred_val].use_count > 0) rd->vals[nd->pred_val].use_count--;
                proven_i32 pn = rd->vals[nd->pred_val].producer_node;
                if (pn >= 0 && rd->nodes[pn].kind == RV_SIMPLE && rd->nodes[pn].state_mask == RV_ST_NONE &&
                    !rd->nodes[pn].is_mem_write && rd->vals[nd->pred_val].use_count == 0) {
                    rd->nodes[pn].dead = true;
                    rd->dce_removed++;
                    rv_release_inputs_cascade(rd, pn, true, &rd->dce_removed);
                }
            }
            if (nd->folded_arm >= 0) {
                rv_fold_gamma_reg(rd, rv_arm_reg(nd, (proven_size_t)nd->folded_arm), slots);
            } else {
                rv_cval_t saved[64];
                memcpy(saved, slots, sizeof saved);
                for (proven_size_t a = 0; a < nd->narms; a++) {
                    rv_cval_t branch_slots[64];
                    memcpy(branch_slots, saved, sizeof saved);
                    rv_fold_gamma_reg(rd, rv_arm_reg(nd, a), branch_slots);
                    for (int s = 0; s < 64; s++)
                        if (!branch_slots[s].known || branch_slots[s].val != saved[s].val)
                            slots[s].known = false;
                }
            }
        } else if (nd->kind == RV_THETA) {
            proven_u64 mm = rd->aliased_slots;
            rv_collect_mut_slots_reg(rd, nd->body_region, &mm);
            for (int s = 0; s < 64; s++) if ((mm >> s) & 1ull) slots[s].known = false;
            rv_fold_gamma_reg(rd, nd->body_region, slots);
            for (int s = 0; s < 64; s++) if ((mm >> s) & 1ull) slots[s].known = false;
        }
    }
}

/* ── Pass 2: Anc* Backward Dead Code Elimination ── */
static void rv_dce_pass(low_rv_def_t *rd) {
    bool slot_read[IR_MAXLOCALS];
    memset(slot_read, 0, sizeof slot_read);
    for (int s = 0; s < 64; s++)
        if ((rd->aliased_slots >> s) & 1ull) slot_read[s] = true;

    for (proven_size_t i = 0; i < rd->nnodes; i++) {
        const low_rv_node_t *nd = &rd->nodes[i];
        if (nd->kind != RV_SIMPLE || nd->dead) continue;
        if (nd->ins.w == IRW_LOAD && nd->ins.a >= 0 && (proven_size_t)nd->ins.a < IR_MAXLOCALS)
            slot_read[nd->ins.a] = true;
    }

    bool changed = true;
    while (changed) {
        changed = false;
        /* Recompute `slot_read` from live nodes only */
        memset(slot_read, 0, sizeof slot_read);
        for (int s = 0; s < 64; s++)
            if ((rd->aliased_slots >> s) & 1ull) slot_read[s] = true;
        for (proven_size_t i = 0; i < rd->nnodes; i++) {
            const low_rv_node_t *nd = &rd->nodes[i];
            if (nd->kind == RV_SIMPLE && !nd->dead && nd->ins.w == IRW_LOAD &&
                nd->ins.a >= 0 && (proven_size_t)nd->ins.a < IR_MAXLOCALS)
                slot_read[nd->ins.a] = true;
        }

        /* Mark dead root nodes (`STORE` to unread slot, or `DROP` of pure stateless node) */
        for (proven_size_t i = rd->nnodes; i-- > 0; ) {
            low_rv_node_t *nd = &rd->nodes[i];
            if (nd->kind != RV_SIMPLE || nd->dead) continue;
            if (nd->ins.w == IRW_STORE && nd->ins.a >= 0 &&
                (proven_size_t)nd->ins.a < IR_MAXLOCALS && !slot_read[nd->ins.a]) {
                nd->dead = true;
                rd->dce_removed++;
                rv_release_inputs_cascade(rd, (proven_i32)i, true, &rd->dce_removed);
                changed = true;
            } else if (nd->ins.w == IRW_DROP && nd->nin == 1) {
                proven_i32 iv = rv_node_in(nd, 0);
                if (iv >= 0 && rd->vals[iv].producer_node >= 0) {
                    const low_rv_node_t *p = &rd->nodes[rd->vals[iv].producer_node];
                    if (p->kind == RV_SIMPLE && p->state_mask == RV_ST_NONE && !p->is_mem_write) {
                        nd->dead = true;
                        rd->dce_removed++;
                        rv_release_inputs_cascade(rd, (proven_i32)i, true, &rd->dce_removed);
                        changed = true;
                    }
                }
            }
        }
    }
}

/* ── Pass 3: Scoped Dominating Value Numbering (RVSDG-CSE) ── */
typedef struct {
    low_irw_t     op;
    proven_i64    a;
    proven_i32    k[RV_MAX_INLINE_IN];
    proven_size_t nin;
    proven_i32    node_id;
    proven_i32    val_id;
} rv_vn_entry_t;

typedef struct {
    low_rv_def_t  *rd;
    const bool    *subpure;
    proven_u32     slot_ver[IR_MAXLOCALS];
    proven_i32    *val_key;     /* canonical value/key number per val_id */
    rv_vn_entry_t *tbl;
    proven_size_t  ntbl, cap_tbl;
} rv_cse_t;

static proven_i32 rv_cse_lookup_or_add(rv_cse_t *C, low_rv_node_t *nd, proven_i32 nid) {
    proven_size_t scope_base = C->ntbl;
    (void)scope_base;
    if (nd->nin > RV_MAX_INLINE_IN) return -1;
    rv_vn_entry_t key = { .op = nd->ins.w, .a = nd->ins.a, .nin = nd->nin, .node_id = nid, .val_id = nd->out_val };
    for (proven_size_t j = 0; j < nd->nin; j++) {
        proven_i32 iv = rv_node_in(nd, j);
        if (iv < 0 || (proven_size_t)iv >= C->rd->nvals) return -1;
        key.k[j] = C->val_key[iv];
    }
    for (proven_size_t i = C->ntbl; i-- > 0; ) {
        const rv_vn_entry_t *e = &C->tbl[i];
        if (e->op == key.op && e->a == key.a && e->nin == key.nin) {
            bool match = true;
            for (proven_size_t j = 0; j < key.nin; j++)
                if (e->k[j] != key.k[j]) { match = false; break; }
            if (match) return (proven_i32)i;
        }
    }
    if (C->ntbl >= C->cap_tbl) {
        proven_size_t ncap = C->cap_tbl ? C->cap_tbl * 2 : 64;
        rv_vn_entry_t *nt = (rv_vn_entry_t *)low_realloc(C->tbl, C->cap_tbl * sizeof(rv_vn_entry_t),
                                                         ncap * sizeof(rv_vn_entry_t));
        if (!nt) return -1;
        C->tbl = nt; C->cap_tbl = ncap;
    }
    C->tbl[C->ntbl++] = key;
    return -1;
}

static void rv_cse_walk_reg(rv_cse_t *C, proven_i32 reg_id) {
    if (reg_id < 0 || (proven_size_t)reg_id >= C->rd->nregions) return;
    proven_size_t mark = C->ntbl;
    const low_rv_region_t *r = &C->rd->regions[reg_id];
    for (proven_size_t i = 0; i < r->nnodes; i++) {
        proven_i32 nid = r->nodes[i];
        low_rv_node_t *nd = &C->rd->nodes[nid];
        if (nd->kind == RV_GAMMA) {
            if (nd->folded_arm >= 0) {
                rv_cse_walk_reg(C, rv_arm_reg(nd, (proven_size_t)nd->folded_arm));
            } else {
                proven_u64 mm = C->rd->aliased_slots;
                for (proven_size_t a = 0; a < nd->narms; a++) {
                    rv_cse_walk_reg(C, rv_arm_reg(nd, a));
                    rv_collect_mut_slots_reg(C->rd, rv_arm_reg(nd, a), &mm);
                }
                for (int s = 0; s < 64; s++) if ((mm >> s) & 1ull) C->slot_ver[s]++;
            }
            continue;
        }
        if (nd->kind == RV_THETA) {
            proven_u64 mm = C->rd->aliased_slots;
            rv_collect_mut_slots_reg(C->rd, nd->body_region, &mm);
            for (int s = 0; s < 64; s++) if ((mm >> s) & 1ull) C->slot_ver[s]++;
            rv_cse_walk_reg(C, nd->body_region);
            for (int s = 0; s < 64; s++) if ((mm >> s) & 1ull) C->slot_ver[s]++;
            continue;
        }
        if (nd->dead) continue;
        if (nd->ins.w == IRW_STORE || nd->ins.w == IRW_SPOP_INTO) {
            if (nd->ins.a >= 0 && (proven_size_t)nd->ins.a < IR_MAXLOCALS)
                C->slot_ver[nd->ins.a]++;
            continue;
        }
        if (nd->out_val < 0) continue;

        proven_i32 ov = nd->out_val;
        if (nd->ins.w == IRW_LOAD && nd->ins.a >= 0 && (proven_size_t)nd->ins.a < IR_MAXLOCALS) {
            proven_size_t sl = (proven_size_t)nd->ins.a;
            if (sl < 64 && (C->rd->aliased_slots & (1ull << sl))) {
                C->val_key[ov] = ov;
                continue;
            }
            /* Unify loads reading the same `(slot, slot_ver)` */
            bool found_load = false;
            for (proven_size_t j = 0; j < C->ntbl; j++) {
                if (C->tbl[j].op == IRW_LOAD && C->tbl[j].a == nd->ins.a &&
                    C->tbl[j].k[0] == (proven_i32)C->slot_ver[sl]) {
                    C->val_key[ov] = C->tbl[j].val_id;
                    found_load = true;
                    break;
                }
            }
            if (!found_load) {
                if (C->ntbl >= C->cap_tbl) {
                    proven_size_t ncap = C->cap_tbl ? C->cap_tbl * 2 : 64;
                    rv_vn_entry_t *nt = (rv_vn_entry_t *)low_realloc(
                        C->tbl, C->cap_tbl * sizeof(rv_vn_entry_t), ncap * sizeof(rv_vn_entry_t));
                    if (nt) { C->tbl = nt; C->cap_tbl = ncap; }
                }
                if (C->ntbl < C->cap_tbl) {
                    C->tbl[C->ntbl++] = (rv_vn_entry_t){
                        .op = IRW_LOAD, .a = nd->ins.a, .k = { (proven_i32)C->slot_ver[sl] },
                        .nin = 1, .node_id = nid, .val_id = ov
                    };
                }
                C->val_key[ov] = ov;
            }
            continue;
        }

        if (nd->ins.w == IRW_CONST || nd->ins.w == IRW_FCONST) {
            bool found_c = false;
            for (proven_size_t j = 0; j < C->ntbl; j++) {
                if (C->tbl[j].op == nd->ins.w && C->tbl[j].a == nd->ins.a) {
                    C->val_key[ov] = C->tbl[j].val_id;
                    found_c = true;
                    break;
                }
            }
            if (!found_c) {
                if (C->ntbl >= C->cap_tbl) {
                    proven_size_t ncap = C->cap_tbl ? C->cap_tbl * 2 : 64;
                    rv_vn_entry_t *nt = (rv_vn_entry_t *)low_realloc(
                        C->tbl, C->cap_tbl * sizeof(rv_vn_entry_t), ncap * sizeof(rv_vn_entry_t));
                    if (nt) { C->tbl = nt; C->cap_tbl = ncap; }
                }
                if (C->ntbl < C->cap_tbl) {
                    C->tbl[C->ntbl++] = (rv_vn_entry_t){
                        .op = nd->ins.w, .a = nd->ins.a, .nin = 0, .node_id = nid, .val_id = ov
                    };
                }
                C->val_key[ov] = ov;
            }
            continue;
        }

        if (!C->subpure[ov] || !C->rd->vals[ov].is_scalar || nd->nin == 0 || C->rd->opt_nlocals >= 60) {
            C->val_key[ov] = ov;
            continue;
        }
        proven_i32 hit = rv_cse_lookup_or_add(C, nd, nid);
        if (hit >= 0) {
            proven_i32 canon_val = C->tbl[hit].val_id;
            if (C->rd->vals[canon_val].temp_slot < 0) {
                if (C->rd->opt_nlocals >= 60) { C->val_key[ov] = ov; continue; }
                C->rd->vals[canon_val].temp_slot = (proven_i32)C->rd->opt_nlocals++;
            }
            C->rd->vals[ov].cse_rep = canon_val;
            C->rd->vals[ov].temp_slot = C->rd->vals[canon_val].temp_slot;
            C->val_key[ov] = C->val_key[canon_val];
            rv_release_inputs_cascade(C->rd, nid, true, &C->rd->dce_removed);
            C->rd->cse_merged++;
        } else {
            C->val_key[ov] = ov;
        }
    }
    C->ntbl = mark;
}

static void rv_cse_pass(low_rv_def_t *rd, const bool *subpure) {
    if (rd->nvals == 0 || rd->opt_nlocals >= 60) return;
    rv_cse_t C = { .rd = rd, .subpure = subpure };
    for (int s = 0; s < IR_MAXLOCALS; s++) C.slot_ver[s] = 1;
    C.val_key = (proven_i32 *)low_alloc(rd->nvals * sizeof(proven_i32));
    if (!C.val_key) return;
    for (proven_size_t i = 0; i < rd->nvals; i++) C.val_key[i] = (proven_i32)i;
    rv_cse_walk_reg(&C, rd->root_region);
    low_free(C.val_key);
    low_free(C.tbl);
}

/* ── Pass 4: `theta` LICM (Loop-Invariant Code Motion) ── */
static bool rv_val_invariant_in_theta(const low_rv_def_t *rd, proven_i32 vid,
                                      proven_i32 theta_reg, proven_u64 mut_slots,
                                      const bool *subpure) {
    if (vid < 0 || (proven_size_t)vid >= rd->nvals) return false;
    const low_rv_val_t *v = &rd->vals[vid];
    if (v->cse_rep >= 0 || v->temp_slot >= 0) {
        /* If already backed by a CSE/hoisted temp computed OUTSIDE or ALREADY hoisted in this theta */
        if (v->producer_node >= 0 && rd->nodes[v->producer_node].hoisted) return true;
        return false;
    }
    if (v->producer_node < 0) return false;
    const low_rv_node_t *p = &rd->nodes[v->producer_node];
    if (p->hoisted) return true;
    if (p->region_id != theta_reg) return false;
    if (!subpure[vid] || p->dead) return false;
    if (p->ins.w == IRW_CONST || p->ins.w == IRW_FCONST) return true;
    if (p->ins.w == IRW_LOAD) {
        return p->ins.a >= 0 && p->ins.a < 64 && !(mut_slots & (1ull << p->ins.a));
    }
    if (!rv_op_total_for_hoist(p)) return false;
    for (proven_size_t k = 0; k < p->nin; k++) {
        if (!rv_val_invariant_in_theta(rd, rv_node_in(p, k), theta_reg, mut_slots, subpure))
            return false;
    }
    return true;
}

static bool rv_theta_append_hoist(low_rv_unit_t *u, low_rv_node_t *tn, proven_i32 nid) {
    if (tn->nhoisted >= tn->cap_hoisted) {
        proven_size_t ncap = tn->cap_hoisted ? tn->cap_hoisted * 2 : 8;
        proven_i32 *nh = (proven_i32 *)low_realloc(
            tn->hoisted_nodes, tn->cap_hoisted * sizeof(proven_i32), ncap * sizeof(proven_i32));
        if (!nh) return false;
        tn->hoisted_nodes = nh; tn->cap_hoisted = ncap;
    }
    (void)u;
    tn->hoisted_nodes[tn->nhoisted++] = nid;
    return true;
}

static void rv_licm_walk(low_rv_unit_t *u, low_rv_def_t *rd, proven_i32 reg_id, const bool *subpure) {
    if (reg_id < 0 || (proven_size_t)reg_id >= rd->nregions) return;
    const low_rv_region_t *r = &rd->regions[reg_id];
    for (proven_size_t i = 0; i < r->nnodes; i++) {
        proven_i32 nid = r->nodes[i];
        low_rv_node_t *nd = &rd->nodes[nid];
        if (nd->kind == RV_GAMMA) {
            proven_size_t s = (nd->folded_arm >= 0) ? (proven_size_t)nd->folded_arm : 0;
            proven_size_t e = (nd->folded_arm >= 0) ? (proven_size_t)nd->folded_arm + 1 : nd->narms;
            for (proven_size_t a = s; a < e; a++) rv_licm_walk(u, rd, rv_arm_reg(nd, a), subpure);
            continue;
        }
        if (nd->kind != RV_THETA) continue;

        /* Recurse inner loops/regions first or after; top-level invariants inside `body_region` */
        rv_licm_walk(u, rd, nd->body_region, subpure);

        proven_u64 mm = rd->aliased_slots;
        rv_collect_mut_slots_reg(rd, nd->body_region, &mm);

        const low_rv_region_t *br = &rd->regions[nd->body_region];
        for (proven_size_t k = 0; k < br->nnodes; k++) {
            if (rd->opt_nlocals >= 60) break;
            proven_i32 bnid = br->nodes[k];
            low_rv_node_t *bnd = &rd->nodes[bnid];
            if (bnd->kind != RV_SIMPLE || bnd->dead || bnd->hoisted || bnd->out_val < 0) continue;
            if (bnd->ins.w == IRW_CONST || bnd->ins.w == IRW_FCONST || bnd->ins.w == IRW_LOAD) continue;
            if (!rd->vals[bnd->out_val].is_scalar || bnd->nin == 0) continue;
            if (rd->vals[bnd->out_val].cse_rep >= 0 || rd->vals[bnd->out_val].temp_slot >= 0) continue;
            if (!rv_op_total_for_hoist(bnd)) continue;

            bool inv = true;
            for (proven_size_t p = 0; p < bnd->nin; p++) {
                if (!rv_val_invariant_in_theta(rd, rv_node_in(bnd, p), nd->body_region, mm, subpure)) {
                    inv = false; break;
                }
            }
            if (!inv) continue;

            if (!rv_theta_append_hoist(u, nd, bnid)) continue;
            proven_i32 tmp = (proven_i32)rd->opt_nlocals++;
            bnd->hoisted = true;
            rd->vals[bnd->out_val].temp_slot = tmp;
            /* Mark pure inputs inside body unused in-loop if single-use */
            rv_release_inputs_cascade(rd, bnid, true, &rd->dce_removed);
            rd->licm_hoisted++;
        }
    }
}

/* ── Pass 5: Materialize Optimized Stack IR Bytecode + Verify ── */
typedef struct {
    proven_size_t out_pc;
    proven_size_t orig_tgt;
} rv_patch_t;

typedef struct {
    low_rv_def_t  *rd;
    const low_ir_def_t *orig_d;
    low_ir_ins_t  *buf;
    proven_size_t  len, cap;
    proven_i32    *orig_to_new;
    rv_patch_t    *patches;
    proven_size_t  npatches, cap_patches;
    bool           failed;
} rv_emit_t;

static void rv_emit_ins(rv_emit_t *E, low_ir_ins_t ins) {
    if (E->failed) return;
    if (E->len >= E->cap) {
        proven_size_t ncap = E->cap ? E->cap * 2 : 128;
        low_ir_ins_t *nb = (low_ir_ins_t *)low_realloc(E->buf, E->cap * sizeof(low_ir_ins_t),
                                                       ncap * sizeof(low_ir_ins_t));
        if (!nb) { E->failed = true; return; }
        E->buf = nb; E->cap = ncap;
    }
    E->buf[E->len++] = ins;
}

static void rv_add_patch(rv_emit_t *E, proven_size_t out_pc, proven_size_t orig_tgt) {
    if (E->failed) return;
    if (E->npatches >= E->cap_patches) {
        proven_size_t ncap = E->cap_patches ? E->cap_patches * 2 : 32;
        rv_patch_t *np = (rv_patch_t *)low_realloc(E->patches, E->cap_patches * sizeof(rv_patch_t),
                                                   ncap * sizeof(rv_patch_t));
        if (!np) { E->failed = true; return; }
        E->patches = np; E->cap_patches = ncap;
    }
    E->patches[E->npatches++] = (rv_patch_t){ .out_pc = out_pc, .orig_tgt = orig_tgt };
}

static void rv_mark_pc(rv_emit_t *E, proven_size_t orig_pc) {
    if (orig_pc <= E->orig_d->ncode && E->orig_to_new[orig_pc] < 0)
        E->orig_to_new[orig_pc] = (proven_i32)E->len;
}

static void rv_emit_preheader_val(rv_emit_t *E, proven_i32 vid, proven_i32 root_hoist_nid) {
    if (E->failed || vid < 0 || (proven_size_t)vid >= E->rd->nvals) { E->failed = true; return; }
    const low_rv_val_t *v = &E->rd->vals[vid];
    if (v->producer_node < 0) { E->failed = true; return; }
    const low_rv_node_t *nd = &E->rd->nodes[v->producer_node];
    if (nd->hoisted && v->producer_node != root_hoist_nid && v->temp_slot >= 0) {
        low_ir_ins_t ld = { .w = IRW_LOAD, .a = v->temp_slot, .line = nd->ins.line, .fileid = nd->ins.fileid };
        rv_emit_ins(E, ld);
        return;
    }
    for (proven_size_t k = 0; k < nd->nin; k++)
        rv_emit_preheader_val(E, rv_node_in(nd, k), root_hoist_nid);
    rv_emit_ins(E, nd->ins);
}

static void rv_emit_region(rv_emit_t *E, proven_i32 reg_id);

static void rv_emit_node(rv_emit_t *E, proven_i32 nid) {
    if (E->failed) return;
    low_rv_node_t *nd = &E->rd->nodes[nid];
    if (nd->kind != RV_THETA) rv_mark_pc(E, nd->entry_pc);

    if (nd->kind == RV_THETA) {
        /* ★ 2026-12-07 (W-20261206-2240 · check-bts simd_ops 9 행) — 되풀이에 들어오는 갈림은 **앞머리(preheader)** 로 가야 한다.
         *   전에는 아래에서 entry_pc 를 머리(hdr_pc)로 덮어써서, 바로 앞 되풀이의 끝 갈림(BRZ → 이 되풀이의 entry_pc)이 앞머리를
         *   건너뛰었다 — 꺼낸 값(`len s.` 등)의 칸이 0 인 채 돌아, 네이티브가 꼬리 되풀이를 한 번도 안 돌고 틀린 답을 냈다.
         *   앞머리는 순수 · 트랩 없는 불변 값만 세므로 `continue` 로 다시 와서 한 번 더 세어도 뜻은 같다. 되돌이는 hdr_pc 로 간다. */
        rv_mark_pc(E, nd->entry_pc);
        for (proven_size_t h = 0; h < nd->nhoisted; h++) {
            proven_i32 hnid = nd->hoisted_nodes[h];
            low_rv_node_t *hnd = &E->rd->nodes[hnid];
            if (hnd->out_val < 0 || E->rd->vals[hnd->out_val].temp_slot < 0) continue;
            rv_emit_preheader_val(E, hnd->out_val, hnid);
            low_ir_ins_t st = {
                .w = IRW_STORE, .a = E->rd->vals[hnd->out_val].temp_slot,
                .line = hnd->ins.line, .fileid = hnd->ins.fileid
            };
            rv_emit_ins(E, st);
        }
        proven_size_t hdr_pc = E->len;
        rv_emit_region(E, nd->body_region);
        low_ir_ins_t back = { .w = IRW_BR, .a = (proven_i64)hdr_pc, .line = 0, .fileid = 0 };
        rv_emit_ins(E, back);
        rv_mark_pc(E, nd->exit_pc);
        return;
    }

    if (nd->kind == RV_GAMMA) {
        if (nd->folded_arm >= 0) {
            if (nd->pred_val >= 0 && E->rd->vals[nd->pred_val].producer_node >= 0 &&
                !E->rd->nodes[E->rd->vals[nd->pred_val].producer_node].dead) {
                low_ir_ins_t drp = { .w = IRW_DROP, .a = 0, .line = nd->ins.line, .fileid = nd->ins.fileid };
                rv_emit_ins(E, drp);
            }
            rv_emit_region(E, rv_arm_reg(nd, (proven_size_t)nd->folded_arm));
            rv_mark_pc(E, nd->exit_pc);
            return;
        }
        if (!nd->is_switch) {
            proven_size_t brz_pc = E->len;
            rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_BRZ, .a = 0, .line = nd->ins.line, .fileid = nd->ins.fileid });
            proven_i32 r0_id = rv_arm_reg(nd, 0);
            proven_i32 r1_id = rv_arm_reg(nd, 1);
            rv_emit_region(E, r0_id);
            bool emit_r1 = (E->rd->regions[r1_id].nnodes > 0);
            proven_size_t j_pc = (proven_size_t)-1;
            if (emit_r1 && E->rd->regions[r0_id].exit_kind == RV_EXIT_FALL) {
                j_pc = E->len;
                rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_BR, .a = 0, .line = nd->ins.line, .fileid = nd->ins.fileid });
            }
            E->buf[brz_pc].a = (proven_i64)E->len;
            if (emit_r1) {
                rv_mark_pc(E, E->rd->regions[r1_id].entry_pc);
                rv_emit_region(E, r1_id);
            }
            if (j_pc != (proven_size_t)-1) E->buf[j_pc].a = (proven_i64)E->len;
            rv_mark_pc(E, nd->exit_pc);
            return;
        }
        proven_size_t sw_pc = E->len;
        rv_emit_ins(E, nd->ins);
        for (proven_size_t a = 0; a < nd->narms; a++)
            rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_BR, .a = 0, .line = nd->ins.line, .fileid = nd->ins.fileid });
        proven_size_t join_patch[RV_MAX_INLINE_ARM];
        proven_size_t nj = 0;
        for (proven_size_t a = 0; a < nd->narms; a++) {
            proven_i32 arid = rv_arm_reg(nd, a);
            E->buf[sw_pc + 1 + a].a = (proven_i64)E->len;
            rv_mark_pc(E, E->rd->regions[arid].entry_pc);
            rv_emit_region(E, arid);
            if (E->rd->regions[arid].exit_kind == RV_EXIT_FALL && a + 1 < nd->narms && nj < RV_MAX_INLINE_ARM) {
                join_patch[nj++] = E->len;
                rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_BR, .a = 0, .line = nd->ins.line, .fileid = nd->ins.fileid });
            }
        }
        for (proven_size_t k = 0; k < nj; k++) E->buf[join_patch[k]].a = (proven_i64)E->len;
        rv_mark_pc(E, nd->exit_pc);
        return;
    }

    /* RV_SIMPLE */
    if (nd->dead) return;
    if (nd->hoisted) {
        if (nd->out_val >= 0 && E->rd->vals[nd->out_val].use_count > 0) {
            low_ir_ins_t ld = {
                .w = IRW_LOAD, .a = E->rd->vals[nd->out_val].temp_slot,
                .line = nd->ins.line, .fileid = nd->ins.fileid
            };
            rv_emit_ins(E, ld);
        }
        return;
    }
    if (nd->out_val >= 0 && E->rd->vals[nd->out_val].cse_rep >= 0) {
        if (E->rd->vals[nd->out_val].use_count > 0) {
            low_ir_ins_t ld = {
                .w = IRW_LOAD, .a = E->rd->vals[nd->out_val].temp_slot,
                .line = nd->ins.line, .fileid = nd->ins.fileid
            };
            rv_emit_ins(E, ld);
        }
        return;
    }
    if (nd->ins.w == IRW_BR || nd->ins.w == IRW_BRZ) {
        proven_size_t bpc = E->len;
        rv_emit_ins(E, nd->ins);
        rv_add_patch(E, bpc, (proven_size_t)nd->ins.a);
        return;
    }
    rv_emit_ins(E, nd->ins);
    if (nd->out_val >= 0 && E->rd->vals[nd->out_val].cse_rep < 0 &&
        E->rd->vals[nd->out_val].temp_slot >= 0) {
        proven_i32 tmp = E->rd->vals[nd->out_val].temp_slot;
        rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_STORE, .a = tmp, .line = nd->ins.line, .fileid = nd->ins.fileid });
        rv_emit_ins(E, (low_ir_ins_t){ .w = IRW_LOAD,  .a = tmp, .line = nd->ins.line, .fileid = nd->ins.fileid });
    }
}

static void rv_emit_region(rv_emit_t *E, proven_i32 reg_id) {
    if (E->failed || reg_id < 0 || (proven_size_t)reg_id >= E->rd->nregions) return;
    const low_rv_region_t *r = &E->rd->regions[reg_id];
    rv_mark_pc(E, r->entry_pc);
    for (proven_size_t i = 0; i < r->nnodes && !E->failed; i++)
        rv_emit_node(E, r->nodes[i]);
    rv_mark_pc(E, r->exit_pc);
}

static void rv_materialize_def(low_rv_unit_t *u, low_rv_def_t *rd) {
    const low_ir_def_t *d = &u->ir->defs[rd->def_idx];
    if (rd->dce_removed == 0 && rd->cse_merged == 0 && rd->licm_hoisted == 0 && rd->gamma_folded == 0)
        return;

    rv_emit_t E = { .rd = rd, .orig_d = d };
    E.cap = d->ncode + rd->licm_hoisted * 8 + rd->cse_merged * 4 + 32;
    E.buf = (low_ir_ins_t *)low_alloc(E.cap * sizeof(low_ir_ins_t));
    E.orig_to_new = (proven_i32 *)low_alloc((d->ncode + 1) * sizeof(proven_i32));
    if (!E.buf || !E.orig_to_new) {
        low_free(E.buf); low_free(E.orig_to_new);
        return;
    }
    for (proven_size_t i = 0; i <= d->ncode; i++) E.orig_to_new[i] = -1;

    rv_emit_region(&E, rd->root_region);
    for (proven_size_t p = 0; p < E.npatches && !E.failed; p++) {
        proven_size_t orig_tgt = E.patches[p].orig_tgt;
        proven_i32 mapped = (orig_tgt <= d->ncode) ? E.orig_to_new[orig_tgt] : -1;
        /* If an instruction right at `orig_tgt` wasn't directly marked (e.g. merged at boundary), fail safely */
        if (mapped < 0 || (proven_size_t)mapped >= E.len) { E.failed = true; break; }
        E.buf[E.patches[p].out_pc].a = (proven_i64)mapped;
    }

    if (!E.failed && E.len > 0 && E.len <= 4096 &&
        low_rv_verify_code(u->ir, d, E.buf, E.len, rd->opt_nlocals)) {
        rd->opt_code = (low_ir_ins_t *)low_alloc(E.len * sizeof(low_ir_ins_t));
        if (rd->opt_code) {
            memcpy(rd->opt_code, E.buf, E.len * sizeof(low_ir_ins_t));
            rd->opt_ncode = E.len;
            rd->opt_applied = true;
            rd->nodes_after = (rd->nodes_before > rd->dce_removed)
                              ? (rd->nodes_before - rd->dce_removed) : 1;
        }
    }

    low_free(E.buf);
    low_free(E.orig_to_new);
    low_free(E.patches);
}

void low_rv_optimize(proven_allocator_t work, low_rv_unit_t *u) {
    (void)work;
    if (!u) return;
    for (proven_size_t i = 0; i < u->ndefs; i++) {
        low_rv_def_t *rd = &u->defs[i];
        if (!rd->ok || rd->nnodes == 0 || rd->nvals == 0) continue;

        /* 1) Constant propagation + gamma folding */
        rv_cval_t slots[64];
        memset(slots, 0, sizeof slots);
        rv_fold_gamma_reg(rd, rd->root_region, slots);

        /* 2) Backward Anc* DCE */
        rv_dce_pass(rd);

        /* 3) Subtree purity map + Dominating CSE */
        bool *subpure = (bool *)low_zalloc(rd->nvals, sizeof(bool));
        if (subpure) {
            rv_compute_subpure(rd, subpure);
            rv_cse_pass(rd, subpure);
            rv_compute_subpure(rd, subpure);
            /* 4) theta LICM */
            rv_licm_walk(u, rd, rd->root_region, subpure);
            /* 5) Second DCE pass to sweep any dead stores/drops revealed after CSE/LICM */
            rv_dce_pass(rd);
            low_free(subpure);
        }

        /* 6) Materialize & strictly verify before activating for CBE */
        rv_materialize_def(u, rd);

        u->total_dce += rd->dce_removed;
        u->total_cse += rd->cse_merged;
        u->total_licm += rd->licm_hoisted;
        u->total_gamma_fold += rd->gamma_folded;
    }
}
