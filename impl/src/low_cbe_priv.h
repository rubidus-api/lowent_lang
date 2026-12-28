#ifndef LOW_CBE_PRIV_H
#define LOW_CBE_PRIV_H
/* low_cbe_priv.h — shared internals for low_cbe.c, low_cbe_fast.c, low_cbe_tagged.c.
 * Internal split header: not part of the public compiler interface. */

#include "low_depth.h"
#include "low_mem.h"
#include "low_fmt.h"
#include "low_cbe.h"
#include "low_kind.h"
#include "low_rvsdg.h"
#include "low_cbe_prelude.h"
#include "low_sha256.h"
#include "low_sha512.h"
#include "low_blake3.h"
#include "low_version.h"
#include "low_hostfault_blob.h"
#include "low_hostio_blob.h"

#include <stdlib.h>
#include <string.h>

#define LW_EXPECT_MSG "E-TEST-FAIL: an `expect` is FALSE -- the test failed (this is not a contract violation)"   // ★ 2026-09-27 — 네이티브는 이것을 «requires violated at entry» 로 찍었다
#define LW_NODEKIDS_MSG "drop ... use: this node still holds a child — move its option (owned ...) fields out first"   /* VM 의 E-VM-NODE-KIDS */
#define LW_ENUMCAST_MSG "cast to an enum: the number is not the number of any variant of that enum"   /* VM 의 E-VM-CAST 와 같은 말 */
#define LW_SINKFULL_MSG "collect into / map / filter: the receiving slice is full and the source still has elements (panic). A full sink never drops the rest in silence (X-0062): give a longer buffer, or say how many with take N"   // ★ X-0065 — VM 의 E-VM-BOUNDS 와 같은 말

#define LWA_AI 1u
#define LWA_AS 2u
#define LWA_AF 4u
#define LWA_AR 8u
#define LWA_AB 16u
#define LWA_AO 32u
#define LWA_AV 64u
#define LWA_RSL 128u
#define LWA_ALL 255u

#define CBE_INLINE_MAX_CODE 64
#define CBE_FLAT_MAX_CODE 1200   /* 부르는 자리 × 낱말 (RFC-0193 §8-7) */

static inline void put_view(low_out_t *o, proven_u8str_view_t v) { low_write(o, v.ptr, v.size); }
static inline void cbe_line_end(low_out_t *o) { low_puts(o, "#line 1 \"<lowent-generated>\"\n"); }

/* ── Shared globals (defined in low_cbe.c) ───────────────────────────────── */
extern bool g_no_fast;
extern bool g_no_main;
extern proven_size_t g_cur_di;
extern unsigned *g_argmask;
extern bool *g_needdepth;
extern const low_ir_t *g_ir_for_inline;
extern int g_vspush;
extern int g_vbytes;
extern int g_recpool;
extern int g_boxpool;
extern char (*g_why)[96];
extern const char **g_rv_why;
extern bool g_no_rvsdg;
extern bool g_why_on;
extern unsigned long long *g_aderef, *g_aunp;
extern proven_size_t g_aderef_cap, g_aunp_cap;
extern bool *g_abox;
extern bool *g_mdel;
extern bool *g_upanic;
extern bool *g_scbase_;
extern bool *cbe_pure_tab, *cbe_sc_tab;
extern low_ir_plan_t *g_plan;
extern char (*g_plan_why)[400];
extern const low_ir_t *g_planned_for;
extern bool g_abi_dup;
extern char g_abi_dup_msg[320];
extern bool *g_sty_done;
extern proven_size_t g_sty_n;
extern bool *g_vecfn;
extern const low_ir_t *g_vecfn_for;
extern const low_ir_t *g_vecfn_ir;

/* ── Shared globals (defined in low_cbe_fast.c) ──────────────────────────── */
extern unsigned short *g_wide;
extern bool g_no_carry;
extern int g_hw_clmul;
extern int g_hw_aes;
extern int g_hw_simd;
extern int g_hw_avx2;
extern int g_hw_asm;
extern int g_hw_vaes;
extern int g_pd_n, g_pd_j, g_pd_id, g_pd_cur;
extern proven_size_t g_pd_close;
extern proven_i64 g_pd_slot[64];

/* ── low_cbe.c ───────────────────────────────────────────────────────────── */
const char *cbe_assert_msg(const low_ir_def_t *d, const low_ir_ins_t *in);
proven_size_t cbe_export_cname(const low_ir_def_t *d, char *buf, proven_size_t cap);
void cbe_put_export_name(low_out_t *o, const low_ir_def_t *d);
void cbe_line(low_out_t *o, const low_ir_t *ir, const low_ir_ins_t *in,
              proven_u32 *last_ln, proven_u16 *last_fid);
// RFC-0187 M3 — 트랩이 날 수 있는 명령 앞에 «지금 어느 op 의 몇 줄인가» 를 적어 둔다(`debug` · `test` · 호스티드만).
bool cbe_places_traps(void);
void cbe_at(low_out_t *o, const low_ir_t *ir, const low_ir_def_t *d, const low_ir_ins_t *in, bool fast);
void cbe_put_sym(low_out_t *o, const low_ir_def_t *d);
void cbe_put_i64(low_out_t *out, proven_i64 v);

static inline void put_export_name(low_out_t *o, const low_ir_def_t *d) { cbe_put_export_name(o, d); }
static inline void put_sym(low_out_t *o, const low_ir_def_t *d) { cbe_put_sym(o, d); }
static inline void put_i64(low_out_t *out, proven_i64 v) { cbe_put_i64(out, v); }

bool cbe_op_unsupported(low_irw_t w);
bool cbe_emittable(const low_ir_def_t *d);
bool cbe_emit_body(const low_ir_def_t *d);
bool cbe_asm_target_ok(proven_u8str_view_t t);
void cbe_asm_tmpl(low_out_t *out, const low_ir_asm_t *A);
void cbe_asm_stmt(low_out_t *out, const low_ir_asm_t *A);
void cbe_mark_depth(const low_ir_t *ir);
bool cbe_sb_leaf(const low_ir_def_t *d);
void cbe_sb_enter(low_out_t *out, const low_ir_def_t *d, const char *ind);
bool cbe_ret_scalar(proven_size_t di);
typedef enum { CBE_RC_FULL = 0, CBE_RC_INT, CBE_RC_FL, CBE_RC_SL, CBE_RC_OS, CBE_RC_OI } cbe_rc_t;   // 빠른 함수의 반환 꼴(low_cbe.c)
cbe_rc_t cbe_ret_class(proven_size_t di);
const char *cbe_rc_ctype(proven_size_t di);
void cbe_put_ret_open(low_out_t *out, proven_size_t di, const char *iv, const char *r, bool zero);
void cbe_put_ret_close(low_out_t *out, proven_size_t di, const char *r);
void cbe_put_ret_zero(low_out_t *out, proven_size_t di);
void cbe_put_opt_copy(low_out_t *out, const low_ir_t *ir, const char *to, const char *from, kind_t k, kx_t ve, unsigned char fl);
bool cbe_aoverlap(proven_size_t i);
int cbe_emit_rec_recon(low_out_t *out, const low_ir_t *ir, int sx, int base, int *nid);
void cbe_ext_rec_push(low_out_t *out, const low_ir_t *ir, int sx);
unsigned cbe_arr_len(const low_ir_sfield_t *f);
void cbe_emit_rec_in(low_out_t *out, const low_ir_t *ir, int sidx, size_t br, unsigned off0, const char *val, int depth);
void cbe_emit_rec_unpack(low_out_t *out, const low_ir_t *ir, int sidx, const char *val, const char *buf, const char *rx, size_t q, bool slots);
void cbe_emit_rec_writeback(low_out_t *out, const low_ir_t *ir, int sidx, const char *val, const char *buf, const char *rx, size_t q, bool slots);
int cbe_leaves(const low_ir_t *ir, int sidx);
int cbe_flat_off(const low_ir_t *ir, int sidx, int z);
int cbe_field_idx(const low_ir_t *ir, proven_u8str_view_t nm);
int cbe_def_esz(const low_ir_def_t *d);
bool cbe_may_upanic(const low_ir_t *ir, proven_size_t di);
bool cbe_optrec_sl(const low_ir_t *ir, kind_t k, kx_t ve, unsigned char fl);
bool cbe_w128_touch(const low_ir_def_t *d);
bool cbe_w128_place(const low_ir_t *ir, const low_ir_def_t *d);
const char *cbe_ctype(const low_ir_def_t *d, proven_size_t q);
void cbe_extern_proto(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out);
void cbe_put_export_sig(low_out_t *out, const low_ir_def_t *d, const low_ir_plan_t *pl, bool named);
void cbe_sty_reset(void);
void cbe_put_sty(low_out_t *out, const low_ir_t *ir, proven_size_t s);
void cbe_hdr_structs(low_out_t *out, const low_ir_t *ir, int phase);
bool cbe_needs_peer(const low_ir_t *ir, proven_size_t d, int depth);
bool cbe_uses_proc(const low_ir_t *ir);
bool cbe_uses_reactor(const low_ir_t *ir);
bool cbe_pool_gc_ok(const low_ir_def_t *d);
void cbe_vecfn_all(const low_ir_t *ir);
bool cbe_uses_vec(const low_ir_def_t *d);
bool cbe_uses_conc(const low_ir_t *ir);
bool cbe_par_ok(const low_ir_t *ir, proven_size_t i);
bool cbe_bulk_ok(const low_ir_t *ir, proven_size_t i);
int cbe_pd_region(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t k, proven_size_t *close_at, const char **why);
bool cbe_pd_def(const low_ir_t *ir, proven_size_t i);
void cbe_emit_par(const low_ir_t *ir, low_out_t *out);

/* ── low_cbe_fast.c ──────────────────────────────────────────────────────── */
const char *cbe_ret_ctype(const low_ir_def_t *d);
const char *cbe_slice_ctype(proven_u8 ebits, proven_u16 selem);
unsigned cbe_argmask_of(const char *body);
bool cbe_depparam(proven_size_t i);
bool cbe_inline_hint(proven_size_t i);
void cbe_mark_flat(const low_ir_t *ir);
const char *cbe_fn_hint(proven_size_t i);
extern proven_u16 *g_flat;
void cbe_put_params(low_out_t *out, unsigned m, bool dep);
void cbe_put_args(low_out_t *out, unsigned m, bool caller, const char *dep);
void cbe_scalar_body(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out);

/* ── low_cbe_tagged.c ────────────────────────────────────────────────────── */
int cbe_emit_impl(const low_ir_t *ir, low_out_t *out);
extern proven_size_t g_prog_at;   // 나온 글에서 프로그램이 시작하는 자리(그 앞은 앞머리)
void cbe_where_write(const char *b, proven_size_t n, proven_size_t prog, low_out_t *out);   // low_cbe_where.c
proven_size_t cbe_prune_write(const char *b, proven_size_t n, proven_size_t prog, low_out_t *out);   // low_cbe_prune.c
bool cbe_split_write(const low_ir_t *ir, const char *b, proven_size_t n, proven_size_t prog, low_out_t *out);   // low_cbe_split.c

#endif /* LOW_CBE_PRIV_H */
