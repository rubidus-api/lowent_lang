#ifndef LOW_CHECK_PRIV_H
#define LOW_CHECK_PRIV_H
/* low_check_priv.h — shared internals for low_check.c and low_check_{decl,target,own,lit,flow}.c. */
#include "low_nidx.h"
#include "low_mem.h"
#include "low_fmt.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_typecheck.h"
#include "low_check.h"
#include "low_token.h"
#include "low_diag.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EFF_NONE = 0, EFF_IO = 1u, EFF_ALLOC = 2u, EFF_STATE = 4u,
       EFF_PANIC = 8u, EFF_UNSAFE = 16u, EFF_ATOMIC = 32u,
       // ★★★ **`concurrent`** (RFC-0022 D-A · RFC-0071 A5) — 완결이 **다른 태스크의 진행에
       //   의존**한다. `wait` 와 다르다: `wait` 는 커널·하드웨어가 깨워 주므로 **어떤 executor
       //   로도** 만족되지만, `concurrent` 는 **동료를 돌릴 수 있는 executor** 가 있어야 한다.
       //       await read conn buf .   커널이 깨운다. 아무도 안 도와도 언젠가 온다.  → wait
       //       chrecv ch .             송신 태스크가 돌아야 온다. 아무도 안 도우면 영원히. → concurrent
       EFF_CONCURRENT = 64u,
       // ★★★ **`wait`** (RFC-0083 L1) — 이제 격자의 **일급 원자**다(전엔 "선언만·비트 없음"). 그래야
       //   폐포 `concurrent ⊇ wait` 를 표현한다: concurrent 를 가지면 **자동으로** wait 도 가진다
       //   (concurrent = "동료가 돌아야" 는 wait = "언젠가 깨어남" 을 **포함**한다). RFC-0077 §P1-2 해소.
       EFF_WAIT = 128u,
       // ★★★★ **`heap`** (RFC-0112 D2 · WO-0211) — 뿌리가 **실행 중에 자랄 수 있다**. 호스티드 전용.
       //   `alloc` 과 갈라 둔 까닭: 프리스탠딩도 **고정 창에서 깎는 일**(alloc)은 한다. 못 하는 것은
       //   *자라는 것* 하나다 — 그래서 막는 것도 그 하나여야 한다(전엔 alloc 전체를 막았다, F3).
       EFF_HEAP = 256u,
       // ★★★★ **원시어가 없는 원자도 격자의 자리를 갖는다** (결함 노트 #85, 2026-09-16).
       //   전엔 이 여섯이 `EFF_NONE` 으로 접혔다 — 그러면 `proc … effects blocking .` 을 **순수한
       //   `fn` 이 불러도 통과한다**: 선언은 받아 놓고 전파는 하지 않았다. 특히 `device`(장치를
       //   직접 건드린다)가 순수 함수 뒤에 숨었다. 비트를 주면 «부른 것의 효과는 부르는 것의
       //   효과에 든다»(§7.1)가 이 여섯에도 선다.
       //   ★ 추론할 원시어가 없으므로 "선언했는데 안 한다"(W-EFFECT-OVER)에서는 뺀다 —
       //     그 경고는 «몸이 그것을 하는가» 를 묻는데, 물을 몸이 없다.
       EFF_LOCK = 512u, EFF_DEVICE = 1024u, EFF_PAGEFAULT = 2048u,
       EFF_BLOCKING = 4096u, EFF_CANCEL = 8192u, EFF_DETACH = 16384u,
       // ★ RFC-0159 (2026-11-19 소유자 «effect 같은 것에 분류를 추가하는 것도») — `dyn`: 실행 중 가상 테이블로 고른 op 을 부른다.
       //   그 일을 하는 것은 처리기가 지은 고르는 op(`<트레이트>__object.<이름>`)이고, 부르는 쪽으로 다른 효과처럼 번진다.
       EFF_DYN = 32768u };
// ★ `device` 는 2026-10-22 에 이 묶음에서 나왔다(RFC-0150 Q7 ⓒ · 소유자 «추천대로»): 장치 레지스터를 만지는 일
//   (`read_volatile` · `write_volatile` · mmio 뷰의 `field` · `set`)이 곧 그 일이다 — 계수는 아래 `used |= EFF_DEVICE`.
#define EFF_NOPRIM (EFF_LOCK | EFF_PAGEFAULT | EFF_BLOCKING | EFF_CANCEL | EFF_DETACH)

typedef struct {
    proven_u8str_view_t name;
    bool                is_calc;    // fn → declares purity
    bool                explicit_eff; // proc 이 effects 절을 **명시**했나(W-EFFECT-OVER 판정용)
    unsigned            declared;   // declared effect set
    const low_cst_t    *body;       // op body block (or NULL)
    const low_cst_t    *form;       // ★ op form 전체 — 파라미터의 소유성을 보려면 필요하다
    unsigned            self_declared; // ★ 자기검사용 declared(핸들러 panic 함의 포함) — 호출 전파엔 안 씀
    bool                is_handler; // ★ actor 핸들러인가 (state 필드 접근·panic 규율이 다르다)
    const low_cst_t    *actor_blk;  // ★ 핸들러면 담은 actor 의 BLOCK(상태 필드 이름 판별용)
    proven_u8str_view_t mod;        // ★ **선언 모듈** — 한정된 호출을 이 표에서 가릴 때 쓴다
} low_opinfo_t;
typedef struct { proven_u8str_view_t acc, op; } ck_red_t;
#define CK_RG_MAX 8
#define CK_RG_NAMES 64
typedef struct {
    proven_u8str_view_t rgn[CK_RG_MAX]; proven_u8 root[CK_RG_MAX]; proven_size_t nrgn;
    const low_cst_t *opform;
} ck_rgctx_t;
typedef struct { proven_u8str_view_t n; long long len; } cl_ent_t;
typedef struct { proven_u8str_view_t name; bool is_mut_place, ro_bytes; } ck_bind_t;   // ro_bytes = 다시 묶을 수는 있지만 칸은 못 쓴다(아래)
typedef struct { proven_u8str_view_t *n; proven_size_t nn, cap; } ck_mutset_t;
static inline void ck_mutset_free(ck_mutset_t *ms) { low_free(ms->n); ms->n = NULL; ms->nn = ms->cap = 0; }
#define CK_MUTSET(name) __attribute__((cleanup(ck_mutset_free))) ck_mutset_t name = { 0 }
/* 이 단위가 최상위와 그 몸(액터 · 구조체 · 열거형)에 적은 이름의 수를 넘지 않는 상한 */
proven_size_t ck_unit_names(const low_parse_result_t *pr);
typedef struct { proven_u8str_view_t name, actor; proven_u32 line; } ck_lent_t;

static inline bool veq(proven_u8str_view_t v, const char *s) {
    return proven_u8str_view_eq(v, proven_u8str_view_from_cstr(s));
}

/* Shared globals */
extern const low_parse_result_t *g_ck_pr;      /* low_check.c */
void ck_completion_reset(void);                 /* low_check_own.c — 단위마다 */
extern const low_cst_t *ck_cur_form;           /* low_check.c */
extern proven_size_t ck_ft_n;                  /* low_check_own.c */
extern bool ck_ft_full;                        /* low_check_own.c */
extern const low_opinfo_t *ck_r1_tab;          /* low_check_own.c */
extern proven_size_t ck_r1_nt;                 /* low_check_own.c */

/* Diagnostic & effect core (defined in low_check.c) */
void ck_emit(low_check_result_t *out, const char *code, const char *msg, proven_u32 line);
void ck_emit_at(low_check_result_t *out, const char *code, const char *msg, const low_cst_t *nd);
void ck_emit_r(low_check_result_t *out, const char *code, const char *msg, const char *repair, proven_u32 line);
static inline void ck_last_set_edit(low_check_result_t *out, low_edit_cert_t cert,
                                    proven_u32 fl, proven_u32 fc,
                                    proven_u32 tl, proven_u32 tc,
                                    const char *text) {
    if (!out || out->diags.len == 0) return;
    low_diag_t *d = &((low_diag_t *)out->diags.data)[out->diags.len - 1];
    low_diag_set_edit(d, cert, fl, fc, tl, tc, text);
}
void ck_warn(low_check_result_t *out, const char *code, const char *msg, proven_u32 line);
void ck_warn_at(low_check_result_t *out, const char *code, const char *msg, const low_cst_t *nd);
unsigned ck_decl_effect(const low_cst_t *op, bool *found);
bool ck_effect_word_known(proven_u8str_view_t v);
unsigned ck_walk_effects(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n);

static inline void emit(low_check_result_t *out, const char *code, const char *msg, proven_u32 line) { ck_emit(out, code, msg, line); }
static inline void emit_at(low_check_result_t *out, const char *code, const char *msg, const low_cst_t *nd) { ck_emit_at(out, code, msg, nd); }
static inline void emit_r(low_check_result_t *out, const char *code, const char *msg, const char *repair, proven_u32 line) { ck_emit_r(out, code, msg, repair, line); }
static inline void warn(low_check_result_t *out, const char *code, const char *msg, proven_u32 line) { ck_warn(out, code, msg, line); }
static inline void warn_at(low_check_result_t *out, const char *code, const char *msg, const low_cst_t *nd) { ck_warn_at(out, code, msg, nd); }
static inline unsigned decl_effect(const low_cst_t *op, bool *found) { return ck_decl_effect(op, found); }
static inline bool effect_word_known(proven_u8str_view_t v) { return ck_effect_word_known(v); }
static inline unsigned walk_effects(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n) {
    return ck_walk_effects(nd, tab, n);
}

/* CORE */
bool ck_absorb_place_ok(proven_u8str_view_t mod);
bool ck_actor_has_capkind(const low_cst_t *actor, const char *kind);
const low_cst_t *ck_actor_named(proven_u8str_view_t name);
const low_cst_t *ck_actor_proc(const low_cst_t *actor, proven_u8str_view_t m);
proven_u8str_view_t ck_bare_name(proven_u8str_view_t v);
bool ck_effect_word(proven_u8str_view_t v);
const low_cst_t *ck_enclosing_actor(const low_cst_t *op);
proven_size_t ck_group_members(const low_cst_t *nd);
bool ck_is_param_name(const low_cst_t *form, proven_u8str_view_t name);
bool ck_name_is_state_field(const low_cst_t *actor_blk, proven_u8str_view_t nm);
proven_u8str_view_t ck_name_type_word(const low_cst_t *nd, proven_u8str_view_t nm);
bool ck_param_cap_kind(const low_cst_t *form, proven_u8str_view_t name, const char *kind);
bool ck_param_moves(const low_opinfo_t *tab, proven_size_t nt, const low_cst_t *at, proven_size_t argi);
void ck_plain_name(low_check_result_t *out, proven_u8str_view_t nm, const char *what, proven_u32 line);

/* DECL */
bool ck_assoc_op(proven_u8str_view_t v);
bool ck_atom(const low_cst_t *n);
bool ck_atom_is(const low_cst_t *n, const char *s2);
void ck_clause_names(low_check_result_t *out, const low_cst_t *f, const low_opinfo_t *tab, proven_size_t nops, proven_u8str_view_t modname);
bool ck_clause_word(proven_u8str_view_t v);
void ck_comptime(low_check_result_t *out, const low_parse_result_t *pr);
void ck_entry(low_check_result_t *out, const low_parse_result_t *pr);
void ck_group_deadlock(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n);
void ck_group_mismatch(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *ebody, const low_opinfo_t *tab, proven_size_t n);
bool ck_has_disjoint(const low_cst_t *form, proven_u8str_view_t a, proven_u8str_view_t b);
bool ck_has_region_kind(const low_cst_t *nd, bool want_heap);
void ck_import_noshadow(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_int_val(proven_u8str_view_t v, proven_i64 *out);
bool ck_is_int_lit(proven_u8str_view_t v);
bool ck_is_op(const low_opinfo_t *tab, proven_size_t n, proven_u8str_view_t name);
bool ck_is_reduction(const ck_red_t *r, proven_size_t n, proven_u8str_view_t nm, proven_u8str_view_t *op);
bool ck_is_type_name(const low_parse_result_t *pr, proven_u8str_view_t name);
void ck_lone_concurrent(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n);
void ck_narrow_qual(const low_parse_result_t *pr);
void ck_op_names_deep(low_check_result_t *out, const low_cst_t *nd, const proven_u8str_view_t *mine, proven_size_t nmine);
void ck_par_body(low_check_result_t *out, const low_cst_t *blk, proven_u8str_view_t s2, proven_u8str_view_t iv, const low_cst_t *encl, proven_size_t upto, const ck_red_t *reds, proven_size_t nreds);
int ck_param_idx_of(const low_op_header_t *h, proven_u8str_view_t name);
void ck_parse_origin_mask(const low_cst_t *f, const low_op_header_t *h, unsigned long long *mask_out, bool *has_origin);
void ck_parse_scoped_eff(const low_cst_t *f, const low_op_header_t *h, unsigned long long *alloc_mask, bool *has_unscoped_alloc, unsigned long long *state_mask, bool *has_unscoped_state);
void ck_requires_unsat(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_semver(proven_u8str_view_t v);
void ck_struct_fields(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_subtree_has_atom(const low_cst_t *nd, const char *word);
void ck_trait_bound(low_check_result_t *out, const low_parse_result_t *pr);
void ck_trait_satisfy(low_check_result_t *out, const low_parse_result_t *pr);
proven_u8 ck_uint_width_of(const low_cst_t *op, proven_u8str_view_t name);
void ck_unsafe(low_check_result_t *out, const low_parse_result_t *pr);
void ck_use_aliased(low_check_result_t *out, const low_parse_result_t *pr);
void ck_visibility(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_while_lt_iv(const low_cst_t *st, proven_u8str_view_t *iv);
bool ck_writes_caller_storage(const low_cst_t *f);
bool ck_writes_name(const low_cst_t *nd, proven_u8str_view_t name);
bool ck_writes_place(const low_cst_t *nd, proven_u8str_view_t name);

/* TARGET */
void ck_alloc_cap(low_check_result_t *out, const low_parse_result_t *pr);
void ck_asm(low_check_result_t *out, const low_parse_result_t *pr);
void ck_atomic_cap(low_check_result_t *out, const low_parse_result_t *pr);
void ck_cap_carry(low_check_result_t *out, const low_parse_result_t *pr);
void ck_export_surface(low_check_result_t *out, const low_parse_result_t *pr);
void ck_ffi(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_field_touches_mmio(const low_parse_result_t *pr, const low_cst_t *f);
void ck_float_target(low_check_result_t *out, const low_parse_result_t *pr);
void ck_int128(low_check_result_t *out, const low_parse_result_t *pr);
void ck_io_cap(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_is_contract(const low_parse_result_t *pr, proven_u8str_view_t name);
void ck_isr(low_check_result_t *out, const low_parse_result_t *pr);
void ck_mmio(low_check_result_t *out, const low_parse_result_t *pr);
proven_u8str_view_t ck_module_of_file(const low_parse_result_t *pr, const char *file);
bool ck_op_has_asm(const low_cst_t *f);
void ck_option(low_check_result_t *out, const low_parse_result_t *pr);
void ck_package(low_check_result_t *out, const low_parse_result_t *pr);
void ck_profile(low_check_result_t *out, const low_parse_result_t *pr);
void ck_reserve(low_check_result_t *out, const low_parse_result_t *pr);
void ck_splat_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *parent, proven_size_t idx);
void ck_target_intrin(low_check_result_t *out, const low_parse_result_t *pr);
void ck_toplevel(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_touches_reserved(const low_parse_result_t *pr, const low_cst_t *f);
void ck_typeargs(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_uses_head(const low_cst_t *nd, const char *w);
bool ck_uses_machine(const low_cst_t *nd);
void ck_vec_value(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_volatile_is_device(const low_parse_result_t *pr, const low_cst_t *f);

/* OWN */
bool ck_arg_is_ro(const low_cst_t *arg, const ck_bind_t *binds, proven_size_t nb, const low_parse_result_t *pr);
void ck_borrow_lend_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt, const proven_u8str_view_t *lend, proven_size_t nlend);
void ck_borrow_walk(low_check_result_t *out, const low_cst_t *nd, proven_u8str_view_t nm, proven_u8str_view_t lender, bool have_lender, bool inside);
void ck_capforge_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
void ck_capkind_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *def_form);
void ck_col0(low_check_result_t *out, const low_parse_result_t *pr);
void ck_collect_binds(const low_cst_t *nd, ck_bind_t *b, proven_size_t *nb, proven_size_t cap);
void ck_excl_args_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
const low_opinfo_t *ck_find_callee_at(const low_opinfo_t *tab, proven_size_t nt, const low_cst_t *at);
void ck_guard_diverges(low_check_result_t *out, const low_parse_result_t *pr);
bool ck_has_word(const low_cst_t *n, const char *w);
void ck_immutable(low_check_result_t *out, const low_parse_result_t *pr);
void ck_inplace_body_check(low_check_result_t *out, const low_cst_t *form, const low_cst_t *body, const low_opinfo_t *tab, proven_size_t nt);
bool ck_lc_value_words(const low_cst_t *const *w, proven_size_t n);
bool ck_name_bytes_ro(const ck_bind_t *b, proven_size_t nb, proven_u8str_view_t nm);
bool ck_name_is_ro(const ck_bind_t *b, proven_size_t nb, proven_u8str_view_t nm);
void ck_ownership(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *f, const low_opinfo_t *tab, proven_size_t nt);
bool ck_param_mutq(const low_cst_t *f, const low_op_header_t *h, proven_size_t q);
bool ck_r1_flow_mask(const low_opinfo_t *op, unsigned long long *all);
bool ck_noflow_by_type(const low_parse_result_t *pr, const low_cst_t *form, const low_op_header_t *h, proven_size_t q);   /* low_region_view.c */
void ck_record_writes(low_check_result_t *out, const low_cst_t *f);
void ck_region_walk(low_check_result_t *out, const low_cst_t *nd, ck_rgctx_t *rc, proven_u8str_view_t *inner, proven_size_t *ninner, proven_u8str_view_t *taint, proven_size_t *ntaint, bool inside);
bool ck_scalar_head(proven_u8str_view_t w);
bool ck_type_word_scalar(proven_u8str_view_t w);
void ck_view_inval_walk(low_check_result_t *out, const low_cst_t *body, const low_opinfo_t *tab, proven_size_t nt);

/* LIT */
void ck_ar_walk(low_check_result_t *out, const low_cst_t *nd, const proven_u8str_view_t *outer, proven_size_t nouter);
bool ck_array_walk(low_check_result_t *out, const low_cst_t *nd);
bool ck_is_array_field(proven_u8str_view_t ty, proven_u8str_view_t fname);
bool ck_is_region_param(const low_cst_t *f, proven_u8str_view_t name);
void ck_link_names(low_check_result_t *out, const low_parse_result_t *pr);
void ck_lit_frames(low_check_result_t *out, const low_cst_t *f);
void ck_lit_identity(low_check_result_t *out, const low_cst_t *f);
void ck_lit_walk(low_check_result_t *out, const low_cst_t *nd);
void ck_match(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *blk, const low_cst_t *op);
void ck_mref_slice(low_check_result_t *out, const low_cst_t *f);
void ck_parallel(low_check_result_t *out, const low_cst_t *f, const low_cst_t *const *ops, proven_size_t nops);
void ck_regions(low_check_result_t *out, const low_cst_t *f, const low_cst_t *nd);
void ck_stack_bound(low_check_result_t *out);
bool ck_struct_exists(proven_u8str_view_t ty);
void ck_cl_walk(low_check_result_t *out, const low_cst_t *nd);
void ck_fh_walk(low_check_result_t *out, const low_cst_t *nd);
const low_cst_t *ck_lc_list(const low_cst_t *nd);

/* FLOW */
void ck_actor_lend_walk(low_check_result_t *out, const low_cst_t *nd, const ck_bind_t *binds, proven_size_t nb, ck_lent_t *seen, proven_size_t *ns, proven_size_t cap);
void ck_actor_state_refs(low_check_result_t *out, const low_cst_t *actor_form);
void ck_actorfield_walk(low_check_result_t *out, const low_cst_t *nd, const proven_u8str_view_t *names, proven_size_t n);
void ck_bulk_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h, const ck_bind_t *binds, proven_size_t nb, const low_opinfo_t *tab, proven_size_t nt, const low_parse_result_t *pr);
void ck_cmpwidth_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h, const low_cst_t *body);
void ck_collect_actor_locals(const low_cst_t *nd, const low_parse_result_t *pr, proven_u8str_view_t *names, proven_size_t *n, proven_size_t cap);
void ck_collectfull_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h);
void ck_ctxcopy_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
void ck_errors_on_state(low_check_result_t *out, const low_cst_t *f, const low_cst_t *actor_blk, const ck_mutset_t *modvars);
void ck_errors_unraised(low_check_result_t *out, const low_cst_t *f, const low_cst_t *body, const low_opinfo_t *tab, proven_size_t nt);
void ck_expect_place_walk(low_check_result_t *out, const low_cst_t *nd);
void ck_fieldborrow_walk(low_check_result_t *out, const low_cst_t *nd);
const low_cst_t *ck_fn_mut_to_proc(const low_cst_t *nd, proven_u8str_view_t name, const low_opinfo_t *tab, proven_size_t nt);
void ck_foldorder_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
bool ck_form_is_handler_of(const low_parse_result_t *pr, const low_cst_t *opform);
void ck_hand_free(void);
void ck_inner_else(low_check_result_t *out, const low_cst_t *blk);
void ck_launder_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt, const ck_bind_t *binds, proven_size_t nb, const low_parse_result_t *pr);
void ck_loopword_walk(low_check_result_t *out, const low_cst_t *nd, bool in_loop);
void ck_loopword_walk_d(low_check_result_t *out, const low_cst_t *nd, proven_size_t depth);
void ck_method_receiver(low_check_result_t *out, const low_cst_t *f);
void ck_mut_aliases(const low_cst_t *nd, proven_u8str_view_t *nm, proven_size_t *n, proven_size_t cap);
void ck_mut_literal_bind_walk(low_check_result_t *out, const low_cst_t *nd);
void ck_mutref_of_ro_walk(low_check_result_t *out, const low_cst_t *nd, const ck_bind_t *binds, proven_size_t nb);
void ck_mutset_add(ck_mutset_t *ms, proven_u8str_view_t v);
void ck_narrower_decls(low_check_result_t *out, const low_parse_result_t *pr, const low_opinfo_t *tab, proven_size_t nt);
bool ck_output_is_mut_place(const low_cst_t *f, const low_op_header_t *h);
void ck_predbool_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
void ck_regeff_body_check(low_check_result_t *out, const low_cst_t *f, const low_cst_t *body, const low_opinfo_t *tab, proven_size_t nt);
void ck_result_discard_walk(low_check_result_t *out, const low_cst_t *body, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
void ck_retlaunder_walk(low_check_result_t *out, const low_cst_t *nd, const ck_bind_t *binds, proven_size_t nb, const low_parse_result_t *pr);
void ck_scope_escape(low_check_result_t *out, const low_cst_t *body);
void ck_slashslash_walk(low_check_result_t *out, const low_cst_t *nd);
void ck_sum_return(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h);
void ck_typeholes_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h, const low_parse_result_t *pr, const low_opinfo_t *tab, proven_size_t nt);
bool ck_uint_literal(const low_cst_t *a, proven_u64 *v);
void ck_value_discard_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt);
void ck_void_return(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f, const low_op_header_t *h);
void ck_window_check(low_check_result_t *out, const low_cst_t *f, const ck_bind_t *binds, proven_size_t nb, const low_parse_result_t *pr, const low_opinfo_t *tab, proven_size_t nt);

#endif /* LOW_CHECK_PRIV_H */
