/* low_rvsdg.h — Structured RVSDG (Regionalized Value State Dependence Graph) IR (RFC-0169).
 *
 * Non-normative internal compiler layer (`169-Q1 ⓐ · 169-Q2 ⓐ · 169-Q3 ⓐ`):
 * Stack IR (`low_ir_t`) remains canonical for VM execution, `def_hash`, and `lowdb 2`.
 * When lifting succeeds, `low_rv_build` + `low_rv_optimize` lift each `low_ir_def_t`
 * into hierarchical regions (`lambda` / `phi` / `gamma` / `theta` / `simple`) with
 * explicit state edges (`mem` / `eff` / `trap` / `pool`), run Anc* DCE, CSE, `theta` LICM,
 * and `gamma` constant folding, verify the materialized code with `low_rv_verify_code`,
 * and feed the optimized code cleanly to `low_cbe.c` unless `--no-rvsdg` is set.
 */
#ifndef LOW_RVSDG_H
#define LOW_RVSDG_H

#include "low_ir.h"

typedef enum {
    RV_LAMBDA = 0,
    RV_PHI,
    RV_GAMMA,
    RV_THETA,
    RV_SIMPLE
} low_rv_kind_t;

typedef enum {
    RV_ST_NONE = 0,
    RV_ST_MEM  = (1u << 0),  /* reads/writes slice/struct/heap memory; rooted via `mem_root` */
    RV_ST_EFF  = (1u << 1),  /* io/device/atomic/state/alloc/heap/unsafe/region/fence */
    RV_ST_TRAP = (1u << 2),  /* may trap (unproved arith/div/index/istore, xchk, assert, panic, call) */
    RV_ST_POOL = (1u << 3)   /* box/record/stack/bitset/actor/alloc pool lifetime */
} low_rv_state_t;

typedef struct {
    proven_i32   producer_node; /* producing `low_rv_node_t` index, or -1 */
    low_irw_t    op;
    proven_i64   a;
    proven_i32   region_id;
    bool         const_known;   /* known compile-time constant integer */
    proven_i64   const_val;
    bool         is_scalar;     /* integer/bool/f64 safe for scalar CSE/LICM temp slot */
    bool         is_flt;        /* IEEE-754 float value (preserve exact bits) */
    proven_i32   slot_src;      /* >= 0 if direct `IRW_LOAD slot_src` */
    proven_u32   slot_ver;      /* write version of `slot_src` when loaded */
    proven_i32   mem_root;      /* -1 = global/unknown, 0..63 = slot root, 64+k = alloc/lbuf site */
    proven_u32   use_count;
    proven_i32   cse_rep;       /* >= 0 if replaced by earlier canonical value id */
    proven_i32   temp_slot;     /* >= 0 if materialized into temp local slot for CSE/LICM */
} low_rv_val_t;

#define RV_MAX_INLINE_IN  16
#define RV_MAX_INLINE_ARM 64

typedef struct {
    low_rv_kind_t kind;
    proven_i32    region_id;
    low_ir_ins_t  ins;
    proven_i32    in_vals[RV_MAX_INLINE_IN];
    proven_i32   *in_ext;       /* used when `nin > RV_MAX_INLINE_IN` */
    proven_size_t nin;
    proven_i32    out_val;      /* >= 0 if produces a stack value, -1 if void */
    proven_u32    state_mask;   /* low_rv_state_t bitmask */
    proven_i32    mem_root;     /* memory partition root for STATE_MEM */
    bool          is_mem_write; /* observable memory/slice/struct/slot mutation */
    bool          dead;         /* eliminated by Anc* DCE */
    bool          hoisted;      /* moved into enclosing theta's preheader */
    bool          preheader_emit; /* true once emitted in a theta preheader */
    proven_i32    folded_arm;   /* >= 0 if RV_GAMMA predicate folded to single arm */
    proven_i32    pred_val;     /* RV_GAMMA condition value id, or -1 */
    proven_size_t narms;
    proven_i32    arm_regions[RV_MAX_INLINE_ARM];
    proven_i32   *arm_ext;      /* used when `narms > RV_MAX_INLINE_ARM` */
    bool          is_switch;
    proven_i32    cond_region;  /* RV_THETA condition region (or -1 if none) */
    proven_i32    body_region;  /* RV_THETA body region */
    proven_i32   *hoisted_nodes;/* node indices hoisted to this RV_THETA's preheader */
    proven_size_t nhoisted;
    proven_size_t cap_hoisted;
    bool          pretested;    /* true = while-style (0 iterations possible); false = do-while */
    proven_size_t entry_pc;
    proven_size_t exit_pc;
    proven_size_t exit_pc_max;
} low_rv_node_t;

typedef enum {
    RV_EXIT_FALL = 0,
    RV_EXIT_RET  = 1,
    RV_EXIT_BR   = 2,
    RV_EXIT_PANIC = 3
} low_rv_exit_t;

typedef struct {
    proven_i32   *nodes;        /* indices into `low_rv_def_t.nodes[]` */
    proven_size_t nnodes;
    proven_size_t cap;
    proven_i32    parent_region;
    proven_i32    parent_node;
    proven_size_t entry_pc;
    proven_size_t exit_pc;
    low_rv_exit_t exit_kind;
    proven_size_t exit_target_pc;
    proven_i32    result_val;   /* non-negative when region merges a value onto operand stack */
} low_rv_region_t;

typedef struct {
    proven_i32    scc_id;
    proven_size_t *members;
    proven_size_t nmembers;
} low_rv_phi_t;

typedef struct {
    proven_size_t    def_idx;
    bool             ok;            /* true = cleanly lifted to RVSDG */
    const char      *fallback_why;  /* non-NULL when `ok == false` */
    proven_i32       scc_id;
    bool             in_phi;        /* part of recursive / mutually-recursive SCC */
    low_rv_region_t *regions;
    proven_size_t    nregions, cap_regions;
    low_rv_node_t   *nodes;
    proven_size_t    nnodes, cap_nodes;
    low_rv_val_t    *vals;
    proven_size_t    nvals, cap_vals;
    proven_i32       root_region;
    proven_u64       aliased_slots; /* slots whose address may be taken (REF/MREF) */

    /* Diagnostics and pass counters */
    proven_size_t    nodes_before;
    proven_size_t    nodes_after;
    proven_size_t    dce_removed;
    proven_size_t    cse_merged;
    proven_size_t    licm_hoisted;
    proven_size_t    gamma_folded;
    proven_size_t    mem_roots;

    /* Unified bottom-up / top-down properties */
    bool             prop_notrap;
    bool             prop_has_pool;
    bool             prop_pure;
    proven_u32       prop_mut_params;

    /* Optimized bytecode buffer for CBE (original `ir->defs[i]` is never mutated) */
    low_ir_ins_t    *opt_code;
    proven_size_t    opt_ncode;
    proven_size_t    opt_nlocals;
    bool             opt_applied;
} low_rv_def_t;

typedef struct {
    proven_allocator_t work;
    const low_ir_t    *ir;
    low_rv_def_t      *defs;
    proven_size_t      ndefs;
    low_rv_phi_t      *phis;
    proven_size_t      nphis;
    proven_size_t      total_lifted;
    proven_size_t      total_fallback;
    proven_size_t      total_dce;
    proven_size_t      total_cse;
    proven_size_t      total_licm;
    proven_size_t      total_gamma_fold;
} low_rv_unit_t;

/* Exact stack pop/push counts for a single Stack IR word. Returns 0 on success, -1 if unknown. */
int low_rv_word_delta(const low_ir_t *ir, const low_ir_ins_t *in, int *pops, int *pushes);

/* Build RVSDG IR for all lowered defs in `ir`, including Tarjan SCC `RV_PHI` groups. */
[[nodiscard]] low_rv_unit_t *low_rv_build(proven_allocator_t work, const low_ir_t *ir);

/* Run Anc* DCE, dominating CSE, `theta` LICM, `gamma` constant folding, and materialize `opt_code`. */
void low_rv_optimize(proven_allocator_t work, low_rv_unit_t *u);

/* Free all allocations owned by `u`. */
void low_rv_free(proven_allocator_t work, low_rv_unit_t *u);

/* Human-readable graph/statistics dump for `--emit-rvsdg`. */
void low_rv_emit_dump(const low_rv_unit_t *u, low_out_t *out);

/* Verify CFG bounds, slot bounds, and exact stack-depth agreement at every reachable edge. */
bool low_rv_verify_code(const low_ir_t *ir, const low_ir_def_t *d, const low_ir_ins_t *code,
                        proven_size_t ncode, proven_size_t nlocals);

#endif /* LOW_RVSDG_H */
