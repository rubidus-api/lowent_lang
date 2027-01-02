// low_ir_build.c — whole-IR builder, pool/excl passes, options, ctfe prepass, proof/db/ledger/dump/free (see low_ir_priv.h).
#include "low_nidx.h"
#include "low_version.h"
#include <unistd.h>
#include "low_mem.h"
#include "low_fmt.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_typecheck.h"
#include "low_check.h"
#include "low_ir_priv.h"
#include "low_arity.h"
#include "low_token.h"
#include "low_diag.h"
#include "low_smt.h"
#include "low_blake3.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static bool g_pool_report;
void low_ir_set_pool_report(bool on) { g_pool_report = on; }
// 만드는 낱말 — VM 에서 상자 · 레코드 · 스택 풀의 칸을 얻는 자리(low_vm.c 의 `nbox++` · `nrecs++` · `nstk++` 를 낸 갈래)와 같은 목록이다.
//   `chk_*` 셈 · `cast` 의 option 판 · `nonzero_of` 는 같은 낱말의 한 갈래라 낱말만 보고 센다(많게 세는 쪽이다).
static bool ir_pool_allocs_ins(const low_ir_ins_t *in) {
    const low_ir_opinfo_t *info = low_ir_opinfo(in->w);
    if (!info) return false;
    if (info->flags & IR_OF_POOL) return true;
    if (info->flags & IR_OF_POOL_CHK) return (in->a & IR_POL_CHK) != 0;
    return false;
}
// ★★ 2026-11-11 (W-20261111-0940 O1) — 네이티브도 이제 참조를 쥔 op 을 되감는다: 그 틀이 선 뒤로 참조 너머에 쓴 풀 값이 **모두 제 칸**이면
//   (lw_refw_ok). 못 되감는 것은 **바퀴 안에서 받은 참조로 부른 쪽 칸에 풀 값을 쓰는** 꼴뿐이다 — `set p. some …`(p 는 참조 매개변수) ·
//   참조 매개변수 너머 레코드의 칸에 쓰기. 경고는 그 꼴만 본다(받은 참조를 다시 다른 op 에 넘겨 거기서 쓰는 꼴은 보지 못한다 — 실행이 한도에서 멈추고 그렇게 말한다).
static bool ir_pool_no_gc(const low_ir_def_t *d) {   // low_cbe.c 의 «참조를 쥔 op» 판정의 거울 — 그 판정이 바뀌면 여기도
    return d->takes_ref_arg;
}
static bool ir_pool_far_write(const low_ir_def_t *d, proven_size_t q) {   // 바퀴 안의 q 가 참조 매개변수 너머에 쓰는가(위 ★)
    // ★ 2026-11-11 (W-20261111-2031 D4) — 받은 참조로 부른 쪽 **칸**에 쓰는 것(IRW_STORE)은 되감는다: 그 칸을 틀의 뿌리 목록에 올린다(lw_rfar).
    // ★ 2026-11-12 (W-20261111-2349 E6) — 참조 너머 **레코드의 칸**(IRW_FSTORE)도 그렇다: 풀에 사는 레코드면 그 레코드를 든 칸을 올린다.
    //   못 되감는 것은 그 레코드가 부른 쪽의 틀 창(스택)에 살 때뿐인데, 그 꼴은 지을 수 없다 — 참조를 받거나 만드는 op 은 틀 창을 안 쓰고
    //   (ir_frame_windows) 값으로 받은 구조체 입력의 `mut_ref` 는 거절된다(E-TYPE-ARGMUT). 그래서 이 꼴을 경고하지 않는다(전엔 W-POOL-LOOP 가
    //   되감기는 fill_rec 에도 났다 — 거짓 경보). 실행 중의 마지막 울타리는 남는다: 그런 레코드에 쓰면(LW_REFW_NOTE(0)) 그 틀은 그 뒤로
    //   되감지 않고 풀 한도에서 멈춘다 — 조용히 틀리지 않는다.
    (void)d; (void)q;
    return false;
}
/* ★ RFC-0152 §8-11 (2026-10-23, 소유자 «3-C») — **그대로 넘기기만 하는 op 을 건너뛰어 부른다.**
 *   `bigint.mont_mul` 의 몸은 `if eq machine.limb_bits. 16 . do return bigint16.mont_mul … end .` 꼴이다. 상수 갈래를 접으면
 *   «입력을 차례대로 다른 op 에 넘기고 그 답을 돌려준다» 뿐인데, C 에서는 따로 선 함수 하나라 부를 때마다 인자를 스택 기계의 틀에
 *   옮겨 담았다 — 곡선 셈의 약 8 %(§9.6). 그런 op D 가 T 로 넘기고 두 op 의 겉모양(iface 해시 — 입력 · 출력 · 계약)이 같으면,
 *   D 를 부르는 자리를 T 로 돌린다. D 의 몸은 그대로 남는다(심볼 · `--run` · 차등 스윕). def 해시는 다시 재지 않는다 — 넘기는
 *   op 의 뜻은 T 의 뜻과 같다. 몸에 계약 검사 · 다른 셈이 한 줄이라도 있으면 모양이 맞지 않아 건너뛴다. */
static proven_size_t ir_forward_target(const low_ir_t *ir, proven_size_t di) {
    const low_ir_def_t *d = &ir->defs[di];
    if (!d->lowered || d->is_extern || d->is_test || d->is_actor || d->is_par || d->isr_vector >= 0 || !d->code) return (proven_size_t)-1;
    proven_i64 st[4]; int sp = 0; proven_size_t pc = 0, steps = 0, want = 0;
    while (pc < d->ncode && steps++ < 256) {
        const low_ir_ins_t *in = &d->code[pc];
        if (want == 0 && sp == 0 && in->w == IRW_LOAD && pc + 2 < d->ncode && d->code[pc + 1].w == IRW_VARRAY &&
            d->code[pc + 2].w == IRW_STORE && d->code[pc + 2].a == in->a) { pc += 3; continue; }   // 진입의 멱등 정규화
        switch (in->w) {
            case IRW_CONST:
                if (want || sp >= 4 || in->a < 0 || in->a > 0x7fffffff) return (proven_size_t)-1;
                st[sp++] = in->a; pc++; continue;
            case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: {
                if (want || sp < 2) return (proven_size_t)-1;
                proven_i64 y = st[--sp], x = st[--sp];
                st[sp++] = in->w == IRW_EQ ? x == y : in->w == IRW_NE ? x != y : in->w == IRW_LT ? x < y :
                           in->w == IRW_LE ? x <= y : in->w == IRW_GT ? x > y : x >= y;
                pc++; continue; }
            case IRW_BRZ:
                if (want || sp < 1) return (proven_size_t)-1;
                pc = st[--sp] == 0 ? (proven_size_t)in->a : pc + 1; continue;
            case IRW_BR:
                if (want || sp) return (proven_size_t)-1;
                pc = (proven_size_t)in->a; continue;
            case IRW_LOAD:
                if (sp || in->a != (proven_i64)want) return (proven_size_t)-1;
                want++; pc++; continue;
            case IRW_CALL: {
                proven_size_t ti = IR_CALL_IDX(in->a);
                if (sp || want != d->nparams || ti >= ir->ndefs || ti == di || pc + 1 >= d->ncode || d->code[pc + 1].w != IRW_RET)
                    return (proven_size_t)-1;
                const low_ir_def_t *t = &ir->defs[ti];
                if (!t->lowered || t->is_extern || t->is_actor || t->nparams != d->nparams ||
                    memcmp(t->iface_hash, d->iface_hash, 32) != 0) return (proven_size_t)-1;
                return ti; }
            default: return (proven_size_t)-1;
        }
    }
    return (proven_size_t)-1;
}

static void ir_call_through_forwarders(low_ir_t *ir) {
    if (getenv("LOW_NO_FORWARD")) return;   // 견줘 보기용 — 옛 길
    proven_size_t *to = low_zalloc(ir->ndefs ? ir->ndefs : 1, sizeof *to);
    if (!to) return;
    for (proven_size_t i = 0; i < ir->ndefs; i++) to[i] = ir->defs[i].par_wrap ? (proven_size_t)-1 : ir_forward_target(ir, i);   // ★ RFC-0163 — 감싸개를 건너뛰면 나누지 않는다
    for (proven_size_t i = 0; i < ir->ndefs; i++) {            // 사슬(D → D′ → T)은 끝까지 따라간다
        proven_size_t t = to[i], hops = 0;
        while (t != (proven_size_t)-1 && to[t] != (proven_size_t)-1 && hops++ < 8) t = to[t];
        if (hops < 8) to[i] = t; else to[i] = (proven_size_t)-1;
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        low_ir_def_t *d = &ir->defs[i];
        if (!d->code) continue;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            if (d->code[k].w != IRW_CALL) continue;
            proven_size_t ci = IR_CALL_IDX(d->code[k].a);
            if (ci >= ir->ndefs || to[ci] == (proven_size_t)-1 || to[ci] == i) continue;
            d->code[k].a = (d->code[k].a & ~(proven_i64)0xFFFF) | (proven_i64)to[ci];
        }
    }
    low_free(to);
}

/* ★★ W-20261104-1345 (소유자 «건너뛰기 설계 들어가고») — **부르는 쪽이 이미 아는 겹침 검사를 건너뛴다.**
 *   REQ-0036 은 op 입구에서 슬라이스 짝을 견준다(ir_excl_entry · 곡선 셈의 약 14 %). 그런데 많은 부름에서 부르는 쪽은 답을 이미 안다:
 *     ⓐ 같은 칸의 두 상수 구간(`subslice w. 54 72` 와 `subslice w. 72 90`) — 안 겹치거나(어느 짝이든), 같은 구간이다(`inplace` 짝만),
 *     ⓑ 부르는 op 의 두 입력(또는 그 안의 조각) — 부르는 op 의 입구가 그 둘을 이미 견주었다(그 짝이 쓰기를 낀 짝이면 늘 있다).
 *        `inplace` 짝으로 견준 둘은 «같거나 안 겹친다» 뿐이라, 둘 다 그대로 넘기고 받는 짝도 `inplace` 일 때만 보증이 된다.
 *   한 op 의 어떤 짝에 대해 **단위 안의 모든 부름 자리**가 이렇게 보증하면 그 짝의 검사를 지운다. 하나라도 모르면 그대로 둔다 — 뜻은 같다
 *   (§8.12(7b) 가 멈추라는 부름은 그 검사가 남은 op 에서만 일어날 수 있다). 부름 자리가 아닌 입구는 따로 본다:
 *     · C 가 부르는 입구(`lw_<모듈>_<이름>`)는 지운 짝을 거기서 견준다(low_cbe.c) — 밖의 부름은 보증이 없다,
 *     · 함수 값(`unsafe_fn`) · 액터 · 태스크 · `parallel` · 인터럽트 · `test` · extern 은 지우지 않는다,
 *     · 명령줄(`--run`)과 차등 스윕은 인자마다 새 저장소를 짓는다 — 겹칠 수가 없다.
 *   보증 ⓑ 는 부르는 op 의 입구에서 선 것이므로, 그 입력 칸에 몸이 다시 쓰면(`set` · 참조) 믿지 않는다. 지운 검사는 지우지 않고
 *   `CONST 0 · DROP` 두 벌로 바꾼다(자리 수가 그대로라 뛰는 곳을 고칠 일이 없다 · 빠른 C 에서는 아무것도 안 남는다).
 *   `LOW_NO_XSKIP=1` 이면 옛 길(견줘 보기용). */
static bool ir_xparam_plain(const low_ir_def_t *d, proven_size_t q) {   // C 입구가 바이트로 견줄 수 있는 칸인가(정수 · 부동 원소의 슬라이스)
    if (q >= d->nparams || q >= LOW_MAX_PARAMS || !((d->param_slice >> q) & 1u)) return false;
    if (((d->param_cstr | d->param_uptr) >> q) & 1u) return false;
    if (d->param_rowb[q] || d->param_selem[q]) return false;
    const unsigned e = d->param_esz[q];
    return e == 1 || e == 2 || e == 4 || e == 8;
}
static int ir_xguard(const low_ir_def_t *d, proven_u16 s, proven_u16 t) {   // 입구가 칸 s · t 를 견주는 갈래(-1 = 안 견준다)
    for (proven_size_t q = 0; q < d->nxpairs; q++) {
        const low_ir_xpair_t *x = &d->xpairs[q];
        if ((x->i == s && x->j == t) || (x->i == t && x->j == s)) return x->mode;
    }
    return -1;
}
// 보증 못 하는 까닭(`LOW_XSKIP_WHY` 보고가 센다 · 0 = 보증한다). XW_UNK + why 는 모르는 인자의 꼴(low_ir_xarg_t.why)이다.
//   XW_UNSTABLE = `let` 별칭이 기댄 칸이 그 `let` 뒤로 바뀔 수 있다(두 번 묶인다 · 참조를 받는다 · 입력 칸에 다시 쓴다).
enum { XW_OK = 0, XW_DEF, XW_REF, XW_NOCALL, XW_PLAIN, XW_SHAPE, XW_NOSITE, XW_TAINT, XW_SAME_DYN, XW_SAME_OVL, XW_SAME_WHOLE,
       XW_LOCAL, XW_RESTORED, XW_NOGUARD, XW_INGUARD, XW_LOCAL_LET, XW_UNSTABLE, XW_UNK, XW_N = XW_UNK + 8 };
static const char *const ir_xw_name[XW_N] = { "ok", "def", "ref", "nocall", "plain", "shape", "nosite", "taint", "same_dyn", "same_ovl",
    "same_whole", "local", "restored", "noguard", "inguard", "local_let", "unstable", "unk_recv", "unk_call", "unk_field", "unk_idx", "unk_view",
    "unk_name", "unk_lit", "unk_other" };
// ★ W-20261105-2304 — 끝 a ≤ 끝 b 가 v 의 어떤 값에서도 참인가(끝 = k + m·v · v ≥ 0 · v 가 다르면 모른다)
static bool ir_xle(proven_i64 ak, proven_u32 am, proven_u8 av, proven_i64 bk, proven_u32 bm, proven_u8 bv) {
    if (am == IR_XEND_UNK || bm == IR_XEND_UNK) return false;
    if (am && bm && av != bv) return false;
    return ak <= bk && am <= bm;
}
static bool ir_xeq(proven_i64 ak, proven_u32 am, proven_u8 av, proven_i64 bk, proven_u32 bm, proven_u8 bv) {
    if (am == IR_XEND_UNK || bm == IR_XEND_UNK) return false;
    return ak == bk && am == bm && (!am || av == bv);
}
// letp(보고용 · 0 이면 안 가른다) = 한 번만 `… subslice` 나 입력 칸 그대로를 받은 지역 칸 · stable = 그 `let` 뒤로 안 바뀌는 칸
// orig[s] = 지역 칸 s 가 이 op 의 틀 안 나열(`var wb lit array 640 u8 _ . .` — IRW_LBUF · IRW_LBUFC)이나 `alloc_bytes`(IRW_ALLOCB)의 답을 받았으면 그 명령의 자리 + 1(0 = 아니다).
// lito = 묶기가 모두 문자열 리터럴(IRW_STR)인 지역 칸(`var di slice u8 "…" .` 뒤 `set di. "…" .` — 해시마다 머리가 다른 DigestInfo)
typedef struct {
    proven_u8 kind;     // 0=미기록, 1=상수 서로소 구간 [lo0,hi0) vs [lo1,hi1), 2=기타(리터럴/별도저장소/동적[0,k)vs[k,n)/inplace)
    proven_i64 lo0, hi0, lo1, hi1;
} ir_xproof_t;
static int ir_xwhy_p(const low_ir_def_t *caller, proven_u64 kept, proven_u64 stable, const low_ir_xsite_t *st,
                     const low_ir_xpair_t *p, proven_u64 letp, const proven_u32 *orig, proven_u64 lito,
                     ir_xproof_t *out_p) {
    if (st->taint) return XW_TAINT;
    if (p->i >= st->nargs || p->j >= st->nargs) return XW_NOSITE;
    const low_ir_xarg_t x = st->a[p->i], y = st->a[p->j];
    if ((x.kind == 4 && !(x.via & ~stable)) || (y.kind == 4 && !(y.via & ~stable))) {
        if (out_p) out_p->kind = 2;
        return XW_OK;
    }
    if (!x.kind) return XW_UNK + (x.why < 8 ? x.why : 7);
    if (!y.kind) return XW_UNK + (y.why < 8 ? y.why : 7);
    if ((x.slot < 64 && ((lito >> x.slot) & 1u) && !(x.via & ~stable)) || (y.slot < 64 && ((lito >> y.slot) & 1u) && !(y.via & ~stable))) {
        if (out_p) out_p->kind = 2;
        return XW_OK;
    }
    if ((x.via | y.via) & ~stable) return XW_UNSTABLE;
    if (x.slot == y.slot) {
        {
            const bool cx = x.kind == 2 && !x.lom && !x.him, cy = y.kind == 2 && !y.lom && !y.him;
            const bool hx = cx || ((x.kind == 2 || x.kind == 3) && x.enc), hy = cy || ((y.kind == 2 || y.kind == 3) && y.enc);
            if (hx && hy) {
                proven_i64 xl = x.elo, xh = x.ehi, yl = y.elo, yh = y.ehi;
                if (cx) { if (!x.enc || x.lo > xl) xl = x.lo; if (!x.enc || x.hi < xh) xh = x.hi; }
                if (cy) { if (!y.enc || y.lo > yl) yl = y.lo; if (!y.enc || y.hi < yh) yh = y.hi; }
                if (xh <= yl || yh <= xl) {
                    if (out_p) {
                        if (xl < xh && yl < yh) { out_p->kind = 1; out_p->lo0 = xl; out_p->hi0 = xh; out_p->lo1 = yl; out_p->hi1 = yh; }
                        else out_p->kind = 2;
                    }
                    return XW_OK;
                }
            }
        }
        if (x.kind == 2 && y.kind == 2) {
            if (ir_xeq(x.lo, x.lom, x.lov, x.hi, x.him, x.hiv) || ir_xeq(y.lo, y.lom, y.lov, y.hi, y.him, y.hiv) ||
                ir_xle(x.hi, x.him, x.hiv, y.lo, y.lom, y.lov) || ir_xle(y.hi, y.him, y.hiv, x.lo, x.lom, x.lov)) {
                if (out_p) {
                    if (!x.lom && !x.him && !y.lom && !y.him && x.lo < x.hi && y.lo < y.hi &&
                        (x.hi <= y.lo || y.hi <= x.lo)) {
                        out_p->kind = 1; out_p->lo0 = x.lo; out_p->hi0 = x.hi; out_p->lo1 = y.lo; out_p->hi1 = y.hi;
                    } else out_p->kind = 2;
                }
                return XW_OK;
            }
            return p->mode == IR_XCHK_IN && ir_xeq(x.lo, x.lom, x.lov, y.lo, y.lom, y.lov) && ir_xeq(x.hi, x.him, x.hiv, y.hi, y.him, y.hiv)
                ? (out_p ? (out_p->kind = 2, XW_OK) : XW_OK) : (x.lom || x.him || y.lom || y.him) ? XW_SAME_DYN : XW_SAME_OVL;
        }
        if (x.kind == 1 && y.kind == 1) {
            if (p->mode == IR_XCHK_IN) { if (out_p) out_p->kind = 2; return XW_OK; }
            return XW_SAME_WHOLE;
        }
        return x.kind == 3 || y.kind == 3 ? XW_SAME_DYN : XW_SAME_WHOLE;
    }
    if (orig && x.slot < 64 && y.slot < 64) {
        const proven_u32 ox = orig[x.slot], oy = orig[y.slot];
        const bool px = x.slot < caller->nparams && ((kept >> x.slot) & 1u), py = y.slot < caller->nparams && ((kept >> y.slot) & 1u);
        if ((ox && oy && ox != oy) || (ox && py) || (oy && px)) {
            if (out_p) out_p->kind = 2;
            return XW_OK;
        }
    }
    if (x.slot >= caller->nparams || y.slot >= caller->nparams || x.slot >= 64 || y.slot >= 64) {
        const bool lx = x.slot < caller->nparams || (x.slot < 64 && ((letp >> x.slot) & 1u)), ly = y.slot < caller->nparams || (y.slot < 64 && ((letp >> y.slot) & 1u));
        return lx && ly ? XW_LOCAL_LET : XW_LOCAL;
    }
    if (!((kept >> x.slot) & 1u) || !((kept >> y.slot) & 1u)) return XW_RESTORED;
    const int g = ir_xguard(caller, x.slot, y.slot);
    if (g == IR_XCHK_WW || g == IR_XCHK_WR) { if (out_p) out_p->kind = 2; return XW_OK; }
    if (g == IR_XCHK_IN) {
        if (x.kind == 1 && y.kind == 1 && p->mode == IR_XCHK_IN) { if (out_p) out_p->kind = 2; return XW_OK; }
        return XW_INGUARD;
    }
    return XW_NOGUARD;
}
static void ir_excl_skip(low_ir_t *ir) {
    if (getenv("LOW_NO_XSKIP") || !ir->ndefs) return;
    const proven_size_t n = ir->ndefs;
    low_scratch_t sa_, sb_ = { 0 };
    (void)low_scratch_open(&sa_, low_scratch_need(n, sizeof(proven_size_t)) + low_scratch_need(n + 1, sizeof(proven_size_t)) +
                                 2 * low_scratch_need(n, sizeof(bool)));
    proven_size_t *cls = low_scratch_zalloc(&sa_, n, sizeof *cls), *off = low_scratch_zalloc(&sa_, n + 1, sizeof *off);
    bool *outside = low_scratch_zalloc(&sa_, n, sizeof *outside), *seen = low_scratch_zalloc(&sa_, n, sizeof *seen);
    proven_size_t npairs = 0;
    for (proven_size_t i = 0; off && i < n; i++) { off[i] = npairs; npairs += ir->defs[i].nxpairs; }
    if (off) off[n] = npairs;
    const bool why = getenv("LOW_XSKIP_WHY") != NULL;
    (void)low_scratch_open(&sb_, low_scratch_need(npairs ? npairs : 1, sizeof(bool)) +
                                 low_scratch_need(npairs ? npairs : 1, sizeof(proven_u32)) +
                                 low_scratch_need(npairs ? npairs : 1, sizeof(ir_xproof_t)));
    bool *bad = low_scratch_zalloc(&sb_, npairs ? npairs : 1, sizeof *bad);
    proven_u32 *wm = why ? low_scratch_zalloc(&sb_, npairs ? npairs : 1, sizeof *wm) : NULL;
    ir_xproof_t *xp = low_scratch_zalloc(&sb_, npairs ? npairs : 1, sizeof *xp);
    #define XP_AT(ct_, q_) (off[(ct_)] + (q_))
    #define XP_IN(ct_, q_) ((q_) < ir->defs[(ct_)].nxpairs)
    #define XW_SET(ct_, q_, r_) do { if (wm && XP_IN(ct_, q_)) wm[XP_AT(ct_, q_)] |= 1u << (r_); } while (0)
    #define XP_BAD(ct_, q_) do { if (XP_IN(ct_, q_)) bad[XP_AT(ct_, q_)] = true; } while (0)
    if (!cls || !off || !outside || !seen || !bad || !xp || (why && !wm)) { low_scratch_close(&sb_); low_scratch_close(&sa_); return; }
    for (proven_size_t i = 0; i < n; i++) {
        cls[i] = i;
        const low_ir_def_t *d = &ir->defs[i];
        if (d->canon_of) for (proven_size_t j = 0; j < n; j++) if ((const void *)&ir->defs[j] == d->canon_of) { cls[i] = j; break; }
    }
    for (proven_size_t i = 0; i < n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->lowered || !d->code || d->is_extern || d->is_test || d->is_actor || d->is_par || d->isr_vector >= 0) {
            outside[cls[i]] = true;
            for (proven_size_t q = 0; q < d->nxpairs; q++) XW_SET(cls[i], q, XW_DEF);
        }
        for (proven_size_t q = 0; q < d->nxpairs; q++)
            if (!ir_xparam_plain(d, d->xpairs[q].i) || !ir_xparam_plain(d, d->xpairs[q].j)) { XP_BAD(cls[i], q); XW_SET(cls[i], q, XW_PLAIN); }
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w == IRW_FNREF || in->w == IRW_ASEND || in->w == IRW_TSPAWN || in->w == IRW_TASEND || in->w == IRW_EXTERN) {
                proven_size_t t = IR_CALL_IDX(in->a);
                if (t < n) { outside[cls[t]] = true; for (proven_size_t q = 0; q < ir->defs[cls[t]].nxpairs; q++) XW_SET(cls[t], q, XW_REF); }
            }
        }
    }
    for (proven_size_t i = 0; i < n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->lowered || !d->code) continue;
        proven_u64 kept = d->nparams >= 64 ? ~0ull : ((1ull << d->nparams) - 1);
        proven_u64 once = 0, many = 0, refd = 0, letp = 0, litw = 0, nonlit = 0;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w != IRW_STORE && in->w != IRW_SPOP_INTO && in->w != IRW_REF && in->w != IRW_MREF) continue;
            if (in->w == IRW_STORE && k >= 2 && d->code[k - 1].w == IRW_VARRAY && d->code[k - 2].w == IRW_LOAD && d->code[k - 2].a == in->a) continue;
            if (in->a < 0 || in->a >= 64) continue;
            const proven_u64 b = 1ull << in->a;
            kept &= ~b;
            if (in->w == IRW_REF || in->w == IRW_MREF) { refd |= b; continue; }
            many |= once & b; once |= b;
            if (in->w == IRW_STORE && k >= 1 && d->code[k - 1].w == IRW_STR) litw |= b; else nonlit |= b;
            if (why && in->w == IRW_STORE && k >= 1 && in->a >= (proven_i64)d->nparams) {
                const low_ir_ins_t *pv = &d->code[k - 1];
                if (pv->w == IRW_SUBSLICE || (pv->w == IRW_LOAD && pv->a >= 0 && pv->a < (proven_i64)d->nparams)) letp |= b;
            }
        }
        const proven_u64 pmask = d->nparams >= 64 ? ~0ull : ((1ull << d->nparams) - 1);
        const proven_u64 stable = (kept & pmask) | (once & ~many & ~refd & ~pmask);
        const proven_u64 lito = litw & ~nonlit & ~refd & ~pmask;
        proven_u32 orig[64] = { 0 };
        for (proven_size_t k = 1; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w != IRW_STORE || in->a < (proven_i64)d->nparams || in->a >= 64 || !((stable >> in->a) & 1u)) continue;
            proven_size_t q = k - 1;
            if (d->code[q].w == IRW_VARRAY && q > 0) q--;
            if (d->code[q].w == IRW_LBUF || d->code[q].w == IRW_LBUFC || d->code[q].w == IRW_ALLOCB) orig[in->a] = (proven_u32)q + 1;
            else if (d->code[q].w == IRW_SOMEVAL && q > 0 && d->code[q - 1].w == IRW_LOAD && d->code[q - 1].a >= (proven_i64)d->nparams &&
                     d->code[q - 1].a < 64) orig[in->a] = orig[d->code[q - 1].a];
            else if (d->code[q].w == IRW_LOAD && d->code[q].a >= (proven_i64)d->nparams && d->code[q].a < 64) orig[in->a] = orig[d->code[q].a];
        }
        letp &= ~many;
        proven_size_t si = 0;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w != IRW_CALL) continue;
            proven_size_t t = IR_CALL_IDX(in->a);
            if (t >= n) continue;
            const proven_size_t ct = cls[t];
            const low_ir_def_t *e = &ir->defs[t];
            seen[ct] = true;
            while (si < d->nxsites && d->xsites[si].at < k) si++;
            const low_ir_xsite_t *st = (si < d->nxsites && d->xsites[si].at == k && d->xsites[si].nargs == e->nparams) ? &d->xsites[si] : NULL;
            for (proven_size_t q = 0; q < e->nxpairs; q++) {
                ir_xproof_t cur = { 0 };
                const int r = st ? ir_xwhy_p(d, kept, stable, st, &e->xpairs[q], letp, orig, lito, &cur) : XW_NOSITE;
                if (r != XW_OK) { XP_BAD(ct, q); XW_SET(ct, q, r); }
                else if (XP_IN(ct, q)) {
                    ir_xproof_t *dstp = &xp[XP_AT(ct, q)];
                    if (dstp->kind == 0) *dstp = cur;
                    else if (dstp->kind == 1 && (cur.kind != 1 || cur.lo0 != dstp->lo0 || cur.hi0 != dstp->hi0 || cur.lo1 != dstp->lo1 || cur.hi1 != dstp->hi1))
                        dstp->kind = 2;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < n; i++) {
        low_ir_def_t *d = &ir->defs[i];
        const proven_size_t ct = cls[i];
        if (outside[ct] || !seen[ct] || !d->nxpairs) continue;
        for (proven_size_t q = 0; q < d->nxpairs; q++) {
            low_ir_xpair_t *x = &d->xpairs[q];
            if (!XP_IN(ct, q) || bad[XP_AT(ct, q)]) continue;
            const proven_size_t at = x->at;
            if (at < 2 || at + 1 >= d->ncode || d->code[at].w != IRW_XCHK || d->code[at - 2].w != IRW_LOAD || d->code[at - 1].w != IRW_LOAD ||
                d->code[at + 1].w != IRW_DROP || d->code[at - 2].a != x->i || d->code[at - 1].a != x->j) { XW_SET(ct, q, XW_SHAPE); continue; }
            d->code[at - 2].w = IRW_CONST; d->code[at - 2].a = 0;
            d->code[at - 1].w = IRW_DROP;  d->code[at - 1].a = 0;
            d->code[at].w = IRW_CONST;     d->code[at].a = 0;
            x->skipped = true;
            // ★ RFC-0162 §8-5 · RFC-0164 §8-3 (M2): 지워진 겹침 검사마다 비간섭 증명서를 낸다.
            const ir_xproof_t m = xp[XP_AT(ct, q)];
            bool emitted = false;
            if (m.kind == 1) {
                proven_i64 w0 = m.hi0 - m.lo0, w1 = m.hi1 - m.lo1;
                if (m.lo0 >= 0 && m.lo1 >= 0 && w0 > 0 && w0 == w1 && (w0 & (w0 - 1)) == 0 &&
                    (m.lo0 & (w0 - 1)) == 0 && (m.lo1 & (w0 - 1)) == 0 &&
                    low_tnum_disjoint((proven_u64)m.lo0, (proven_u64)(w0 - 1),
                                      (proven_u64)m.lo1, (proven_u64)(w0 - 1))) {
                    ir_cert_emit(d, at, IRW_XCHK, "R-NONINTERF-TNUM", 4,
                                 m.lo0, w0 - 1, m.lo1, w0 - 1);
                    emitted = true;
                } else if (m.lo0 >= -1000000000LL && m.hi0 <= 1000000000LL &&
                           m.lo1 >= -1000000000LL && m.hi1 <= 1000000000LL) {
                    low_smt_sys_t sy;
                    low_smt_init(&sy, 1);
                    proven_i64 r0[LOW_SMT_MAXV] = { 1 }, r1[LOW_SMT_MAXV] = { -1 };
                    bool ok_s = false;
                    if (m.hi0 <= m.lo1)
                        ok_s = low_smt_add(&sy, r0, -(m.hi0 - 1)) && low_smt_add(&sy, r1, m.lo1);
                    else if (m.hi1 <= m.lo0)
                        ok_s = low_smt_add(&sy, r0, -(m.hi1 - 1)) && low_smt_add(&sy, r1, m.lo0);
                    proven_i64 lam[LOW_SMT_MAXC] = { 0 };
                    if (ok_s && low_smt_refute(&sy, lam))
                        emitted = ir_cert_emit_smt(d, at, IRW_XCHK, "R-NONINTERF-FARKAS", &sy, lam);
                }
            }
            if (!emitted)
                ir_cert_emit(d, at, IRW_XCHK, "R-NONINTERF-EXCL", 3,
                             (proven_i64)x->i, (proven_i64)x->j, (proven_i64)x->mode);
            // d->checks_* 는 RFC-0053 구간 분석 전용(`--erasure`), ir->checks_* 는 `--emit-proof` 전체 증명 수 일치용
            ir->checks_proven++;
            ir->checks_total++;
        }
    }
    if (why) for (proven_size_t i = 0; i < n; i++) {             // 무리의 대표(접히지 않은 def)만 — C 함수 하나에 하나
        const low_ir_def_t *d = &ir->defs[i];
        if (cls[i] != i || !d->nxpairs) continue;
        for (proven_size_t q = 0; q < d->nxpairs; q++) {
            const low_ir_xpair_t *x = &d->xpairs[q];
            proven_u32 m = wm[XP_AT(i, q)];
            if (!x->skipped && !seen[i]) m |= 1u << XW_NOCALL;
            low_fpf(low_stderr(), "XPAIR\t{}\t{}{}{}\t{},{}\t{}", proven_arg_cstr(x->skipped ? "skip" : "keep"), low_sv((const char *)d->owner_mod.ptr, (int)d->owner_mod.size),
                    proven_arg_cstr(d->owner_mod.size ? "." : ""), low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned)((unsigned)x->i)), PROVEN_ARG((unsigned)((unsigned)x->j)), PROVEN_ARG((unsigned)((unsigned)x->mode)));
            for (int r = 1; r < XW_N; r++) if ((m >> r) & 1u) low_fpf(low_stderr(), "\t{}", proven_arg_cstr(ir_xw_name[r]));
            if ((m >> XW_DEF) & 1u)
                low_fpf(low_stderr(), "\t({}{}{}{}{}{} pairs {})", proven_arg_cstr(d->lowered && d->code ? "" : "unlowered "), proven_arg_cstr(d->is_extern ? "extern " : ""), proven_arg_cstr(d->is_test ? "test " : ""),
                        proven_arg_cstr(d->is_actor ? "actor " : ""), proven_arg_cstr(d->is_par ? "par " : ""), proven_arg_cstr(d->isr_vector >= 0 ? "isr " : ""), PROVEN_ARG((unsigned)((unsigned)d->nxpairs)));
            low_putc(low_stderr(), '\n');
        }
    }
    #undef XW_SET
    #undef XP_BAD
    #undef XP_IN
    #undef XP_AT
    low_scratch_close(&sb_); low_scratch_close(&sa_);
}

static void ir_frame_windows(low_ir_t *ir);
static bool ir_win_make_sidx(const low_ir_t *ir, proven_size_t mk, proven_size_t *sidx);
// ★ RFC-0132 P4e — 이 자리가 **풀**에 값을 남기는가: 틀 창에 드는 값 구조체 `make` 는 아니다.
static bool ir_pool_site(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t j) {
    const low_ir_ins_t *in = &d->code[j];
    if (!ir_pool_allocs_ins(in)) return false;
    if (in->w == IRW_MAKE && d->nwin && j < d->wsites_end) {
        proven_size_t si; if (ir_win_make_sidx(ir, (proven_size_t)in->a, &si) && low_ir_struct_is_value(ir, si)) return false;
    }
    return true;
}
// ★ RFC-0132 P4e — 가장 깊은 부름 길의 틀 바이트(틀 안 나열 + 틀 창). 순환(재귀)을 만나면 *rec 를 세운다.
static unsigned long long ir_frame_path(const low_ir_t *ir, proven_size_t i, unsigned long long *memo, unsigned char *st, bool lists_only, bool *rec, int depth) {
    if (st[i] == 2) return memo[i];
    if (st[i] == 1 || depth > 256) { *rec = true; return 0; }
    st[i] = 1;
    const low_ir_def_t *d = &ir->defs[i];
    unsigned long long best = 0;
    for (proven_size_t j = 0; j < d->ncode; j++) {
        if (d->code[j].w != IRW_CALL || IR_CALL_IDX(d->code[j].a) >= ir->ndefs) continue;
        unsigned long long p = ir_frame_path(ir, IR_CALL_IDX(d->code[j].a), memo, st, lists_only, rec, depth + 1);
        if (p > best) best = p;
    }
    memo[i] = (unsigned long long)d->lbuf_size + (lists_only ? 0ull : (unsigned long long)d->wbytes) + best; st[i] = 2;
    return memo[i];
}
static void ir_pool_scan(low_ir_t *ir) {
    if (!low_ir_author_warnings() || !ir->ndefs) return;
    bool *al = low_zalloc(ir->ndefs, sizeof *al);
    if (!al) return;
    // 만드는 op — 스스로 만들거나 만드는 op 을 부른다(고정점)
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        for (proven_size_t j = 0; j < ir->defs[i].ncode; j++) if (ir_pool_allocs_ins(&ir->defs[i].code[j])) { al[i] = true; break; }
    for (bool moved = true; moved; ) {
        moved = false;
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            if (al[i]) continue;
            for (proven_size_t j = 0; j < ir->defs[i].ncode; j++) {
                const low_ir_ins_t *in = &ir->defs[i].code[j];
                if (in->w == IRW_CALL && IR_CALL_IDX(in->a) < ir->ndefs && al[IR_CALL_IDX(in->a)]) { al[i] = moved = true; break; }
            }
        }
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->lowered || !ir_pool_no_gc(d)) continue;
        for (proven_size_t j = 0; j < d->ncode; j++) {
            const low_ir_ins_t *br = &d->code[j];
            if ((br->w != IRW_BR && br->w != IRW_BRZ) || br->a < 0 || (proven_size_t)br->a > j) continue;   // 뒤 간선만
            proven_u32 hit = 0; bool far_ = false;
            for (proven_size_t q = (proven_size_t)br->a; q <= j; q++) {
                const low_ir_ins_t *in = &d->code[q];
                if (!hit && (ir_pool_allocs_ins(in) || (in->w == IRW_CALL && IR_CALL_IDX(in->a) < ir->ndefs && al[IR_CALL_IDX(in->a)])))
                    hit = in->line ? in->line : 1;
                if (ir_pool_far_write(d, q)) far_ = true;
            }
            if (!hit || !far_) continue;
            low_diag_t dg = { .sev = LOW_SEV_WARNING, .code = "W-POOL-LOOP", .line = hit, .col = 0,
                              .file = (d->code[0].fileid < ir->nfiles) ? ir->files[d->code[0].fileid] : NULL };
            low_bfmt(dg.detail, sizeof dg.detail,
                     "this loop makes option/result/struct values and writes them into a field of a record behind a given reference: "
                     "if that record is on the caller's stack, native cannot reclaim its pool and stops at the limit. Write once after the loop, or return it");
            // ★ `msg` 는 NULL 로 둔다(low_diag.h ★ 진단의 문장) — `detail` 을 가리키면 밀어 넣은 사본이 이 지역의 칸을 가리켜,
            //   함수가 끝난 뒤 그 자리가 덮여 문구가 깨진다(2026-10-23 · 깨진 UTF-8 로 check-corpus 가 멈췄다).
            (void)proven_array_push(&ir->diags, &dg);
            break;
        }
    }
    // ── 상한(진입 op 마다): 만드는 자리의 수를 부르는 길을 따라 더한다. 반복 안의 만듦은 뒤 간선에서 되감기므로 자리 하나로 센다.
    //    셀 수 없는 셋은 수 대신 까닭을 적는다 — 되감지 못하는 반복(위 경고) · 재귀(깊이를 모른다) · 칸에 쌓기(`push` — 쌓인 만큼 산다).
    //    수가 한도(호스트 4,096 · 프리스탠딩 64 — C 방출의 LW_BOXPOOL · LW_RECPOOL 과 같은 수)를 넘으면 거절한다(E-POOL-BOUND).
    const unsigned long long cap = low_ir_target()->no_heap ? 64ull : 4096ull;
    // ★ W-20261112-0207 — 패스의 작업 배열 다섯은 한 아레나에서(끝에서 한 번에 돌려준다)
    low_scratch_t sp_;
    (void)low_scratch_open(&sp_, 2 * low_scratch_need(ir->ndefs, sizeof(unsigned long long)) + 3 * low_scratch_need(ir->ndefs, 1));
    unsigned long long *own = low_scratch_zalloc(&sp_, ir->ndefs, sizeof *own), *memo = low_scratch_zalloc(&sp_, ir->ndefs, sizeof *memo);
    unsigned char *why = low_scratch_zalloc(&sp_, ir->ndefs, 1), *st = low_scratch_zalloc(&sp_, ir->ndefs, 1), *called = low_scratch_zalloc(&sp_, ir->ndefs, 1);
    if (own && memo && why && st && called) {
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            bool push = false;
            for (proven_size_t j = 0; j < d->ncode; j++) {
                if (ir_pool_site(ir, d, j)) own[i]++;
                if (d->code[j].w == IRW_SPUSH) push = true;
                if (d->code[j].w == IRW_CALL && IR_CALL_IDX(d->code[j].a) < ir->ndefs && IR_CALL_IDX(d->code[j].a) != i)
                    called[IR_CALL_IDX(d->code[j].a)] = 1;
            }
            if (push && al[i]) why[i] |= 4;
            if (d->lowered && ir_pool_no_gc(d)) {
                for (proven_size_t j = 0; j < d->ncode; j++) {
                    const low_ir_ins_t *br = &d->code[j];
                    if ((br->w != IRW_BR && br->w != IRW_BRZ) || br->a < 0 || (proven_size_t)br->a > j) continue;
                    bool mk_ = false, far_ = false;   // ★ 2026-11-11 — W-POOL-LOOP 와 같은 꼴만(ir_pool_far_write)
                    for (proven_size_t q = (proven_size_t)br->a; q <= j; q++) {
                        if (ir_pool_allocs_ins(&d->code[q]) || (d->code[q].w == IRW_CALL && IR_CALL_IDX(d->code[q].a) < ir->ndefs && al[IR_CALL_IDX(d->code[q].a)]))
                            mk_ = true;
                        if (ir_pool_far_write(d, q)) far_ = true;
                    }
                    if (mk_ && far_) why[i] |= 1;
                }
            }
        }
        // 고정점: memo[i] = own[i] + max(memo[callee]) · why 는 부르는 쪽으로 번진다 · 순환을 만나면 재귀(2)
        for (proven_size_t i = 0; i < ir->ndefs; i++) memo[i] = own[i];
        for (int it = 0; it < 512; it++) {
            bool moved = false;
            for (proven_size_t i = 0; i < ir->ndefs; i++) {
                const low_ir_def_t *d = &ir->defs[i];
                unsigned long long best = 0; unsigned char w = why[i]; bool selfrec = false;
                for (proven_size_t j = 0; j < d->ncode; j++) {
                    if (d->code[j].w != IRW_CALL || IR_CALL_IDX(d->code[j].a) >= ir->ndefs) continue;
                    proven_size_t k = IR_CALL_IDX(d->code[j].a);
                    // ★ RFC-0132 P4e — 재귀는 그 길이 풀에 값을 남길 때만 셀 수 없다(구조체 값이 틀에 살면 길은 0 이다)
                    if (k == i) { selfrec = true; continue; }
                    // 부를 때마다 더한다 — 부름 받은 op 이 남긴 값은 부른 쪽의 다음 되감기까지 산다(스칼라를 돌려주면 VM 은 곧바로
                    //   되감지만 네이티브의 같은 자리는 재지 않았다 — 많게 세는 쪽을 고른다).
                    best += memo[k];
                    w |= why[k];
                }
                unsigned long long v = own[i] + best;
                if (selfrec && v) w |= 2;
                if (v > cap * 4) { v = cap * 4; w |= 2; }   // 길이 끝없이 자라면 순환이다
                if (v != memo[i] || w != why[i]) { memo[i] = v; why[i] = w; moved = true; }
            }
            if (!moved) break;
        }
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (!d->lowered || called[i] || d->is_test) continue;
            if (g_pool_report)
                low_pf("  {:<32} {:8} / {}  {}{}{}{}\n", low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned long long)(memo[i])), PROVEN_ARG((unsigned long long)(cap)),
                       proven_arg_cstr(why[i] ? "uncountable:" : (memo[i] > cap ? "★ over" : "entry")),
                       proven_arg_cstr((why[i] & 1) ? " loop-without-reclaim" : ""), proven_arg_cstr((why[i] & 2) ? " recursion" : ""), proven_arg_cstr((why[i] & 4) ? " push" : ""));
            if (!why[i] && memo[i] > cap) {
                low_diag_t dg = { .sev = LOW_SEV_ERROR, .code = "E-POOL-BOUND", .line = d->ncode ? d->code[0].line : 0, .col = 0,
                                  .file = (d->ncode && d->code[0].fileid < ir->nfiles) ? ir->files[d->code[0].fileid] : NULL };
                low_bfmt(dg.detail, sizeof dg.detail,
                         "the deepest call path from this op can keep up to {} option/result/struct values at once (a bound: "
                         "every one made on the path, counted without reclaim) — more than this machine's value pool ({}). "
                         "Split the path, or reuse values (RFC-0150 §8-11)", PROVEN_ARG((unsigned long long)(memo[i])), PROVEN_ARG((unsigned long long)(cap)));
                (void)proven_array_push(&ir->diags, &dg);   // `msg` 는 NULL — 위 W-POOL-LOOP 의 ★
                ir->ok = false;
            }
        }
    }
    // ── RFC-0132 P4e — 틀 바이트(틀 안 나열 + 구조체 값의 틀 창)의 가장 깊은 길. 구조체 값이 그 길을 예산 너머로 밀면 번역 때 거절한다
    //    (틀 안 나열만으로 넘는 길은 검사층이 이미 E-STACK-BUDGET 으로 거절한다 — 두 번 말하지 않는다). 재귀는 셀 수 없다 — 실행 중 예산이 멈춘다.
    if (own && called) {
        low_scratch_t sf_;
        (void)low_scratch_open(&sf_, 2 * low_scratch_need(ir->ndefs, sizeof(unsigned long long)) + 2 * low_scratch_need(ir->ndefs, 1));
        unsigned long long *fm = low_scratch_zalloc(&sf_, ir->ndefs, sizeof *fm), *lm = low_scratch_zalloc(&sf_, ir->ndefs, sizeof *lm);
        unsigned char *fs = low_scratch_zalloc(&sf_, ir->ndefs, 1), *ls = low_scratch_zalloc(&sf_, ir->ndefs, 1);
        const long budget = low_ir_target()->no_heap ? LOW_SBUDGET_FREE : LOW_SBUDGET_HOST;
        bool any = false;
        for (proven_size_t i = 0; i < ir->ndefs; i++) if (ir->defs[i].wbytes) any = true;
        if (fm && lm && fs && ls && (any || g_pool_report)) {
            if (g_pool_report) low_pf("frame-report: op · deepest path's frame bytes (list literals + struct values) / budget (RFC-0132 P4e)\n");
            for (proven_size_t i = 0; i < ir->ndefs; i++) {
                const low_ir_def_t *d = &ir->defs[i];
                if (!d->lowered || called[i] || d->is_test) continue;
                bool rec = false, rec2 = false;
                unsigned long long p = ir_frame_path(ir, i, fm, fs, false, &rec, 0), q = ir_frame_path(ir, i, lm, ls, true, &rec2, 0);
                if (g_pool_report)
                    low_pf("  {:<32} {:8} / {}  {}\n", low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)(budget)),
                           proven_arg_cstr(rec ? "uncountable: recursion" : (p > (unsigned long long)budget ? "★ over" : "entry")));
                if (!rec && p > (unsigned long long)budget && q <= (unsigned long long)budget) {
                    low_diag_t dg = { .sev = LOW_SEV_ERROR, .code = "E-STACK-BUDGET", .line = d->ncode ? d->code[0].line : 0, .col = 0,
                                      .file = (d->ncode && d->code[0].fileid < ir->nfiles) ? ir->files[d->code[0].fileid] : NULL };
                    low_bfmt(dg.detail, sizeof dg.detail,
                             "the deepest call path from this op keeps {} bytes of list literals and struct values in its frames at once "
                             "— more than the stack budget on this machine ({}); the struct values push it over. The program would stop "
                             "there at run time; take the values from an allocator (`use`), or split the path (RFC-0132 P4e)", PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)(budget)));
                    (void)proven_array_push(&ir->diags, &dg);
                    ir->ok = false;
                }
            }
        }
        low_scratch_close(&sf_);
    }
    low_scratch_close(&sp_);
    low_free(al);
}
// RFC-0148 S4-2 — 단위 하나를 낮춘 뒤 검사층의 답을 닫는다(다음 단위가 옛 마디의 답을 읽지 않게).
// ★★★ RFC-0132 P4e (§14.8, 2026-10-25 소유자 «계획대로 전부») — **구조체 값의 기본 자리는 틀이다.**
//   op 마다 틀 레코드 칸 수(nwin)와 그 칸들의 예산 몫(wbytes)을 **마지막 IR 에서** 한 번 센다. VM 과 네이티브 태그 경로가 이 수를
//   함께 쓰므로 두 뒤끝이 같은 자리에서 칸이 모자라고(모자라면 풀로 간다) 같은 자리에서 예산이 넘친다.
//   ☞ 틀을 쓰는 op 은 풀 거두기를 받는 op 과 같다(참조를 받거나 만드는 op 은 남의 자리에 쓸 수 있어 틀을 안 쓴다 — 거두기도 안 낸다).
//   ☞ 세는 법: 값 구조체를 짓는 `make` 와 값 구조체를 돌려받는 `call` 자리마다 그 타입이 품는 레코드 수(안에 든 값 구조체를 베끼므로).
//     루프 안의 자리는 두 몫(앞 바퀴의 것이 아직 살아 있을 수 있다 — 뒷걸음의 압축이 죽은 것을 걷는다). 모자라면 풀이다 — 정직한 보수.
#define IR_WIN_MAX 64
bool low_ir_struct_is_value(const low_ir_t *ir, proven_size_t sidx) {
    if (sidx >= ir->nstructs) return false;
    const low_ir_struct_t *st = &ir->structs[sidx];
    if (st->is_actor_state || st->is_mmio || st->is_reserve) return false;
    for (proven_size_t q = 0; q < st->nf; q++) if (st->f[q].owned) return false;
    return true;
}
// 레코드 수 · 예산 바이트(칸마다 8 · 배열 칸은 제 바이트를 8 로 맞춘 것 · 안에 든 값 구조체는 제 레코드로 따로 센다)
static void ir_win_tree(const low_ir_t *ir, proven_size_t sidx, unsigned depth, unsigned *recs, unsigned long *bytes) {
    if (depth > 16 || !low_ir_struct_is_value(ir, sidx)) return;
    const low_ir_struct_t *st = &ir->structs[sidx];
    (*recs)++;
    for (proven_size_t q = 0; q < st->nf; q++) {
        if (st->f[q].sidx >= 0 && low_ir_struct_is_value(ir, (proven_size_t)st->f[q].sidx))
            ir_win_tree(ir, (proven_size_t)st->f[q].sidx, depth + 1, recs, bytes);
        else if (st->f[q].arrn) *bytes += (((unsigned long)st->f[q].arrn * st->f[q].arresz) + 7u) & ~7ul;
        else *bytes += 8;
    }
}
static bool ir_win_make_sidx(const low_ir_t *ir, proven_size_t mk, proven_size_t *sidx) {
    if (mk >= ir->nmakes) return false;
    bool f; proven_size_t si = ir_struct_find(ir, ir->makes[mk].type_name, &f);
    if (!f) return false;
    *sidx = si; return true;
}
static void ir_frame_windows(low_ir_t *ir) {
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        low_ir_def_t *d = &ir->defs[i];
        d->nwin = 0; d->wbytes = 0; d->wsites_end = 0;
        if (!d->lowered || d->is_extern || d->takes_ref_arg || !d->ncode) continue;
        bool refs = false;
        for (proven_size_t j = 0; j < d->ncode && !refs; j++) refs = d->code[j].w == IRW_REF || d->code[j].w == IRW_MREF;
        if (refs) continue;
        unsigned char *inl = (unsigned char *)low_zalloc(d->ncode, 1);
        if (!inl) continue;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if ((in->w == IRW_BR || in->w == IRW_BRZ) && in->a >= 0 && (proven_size_t)in->a <= k)
                for (proven_size_t j = (proven_size_t)in->a; j <= k; j++) inl[j] = 1;
        }
        unsigned n = 0; unsigned long b = 0;
        for (proven_size_t j = 0; j < d->ncode; j++) {
            const low_ir_ins_t *in = &d->code[j];
            proven_size_t si = 0; bool hit = false;
            if (in->w == IRW_MAKE) hit = ir_win_make_sidx(ir, (proven_size_t)in->a, &si);
            else if (in->w == IRW_CALL) {
                const low_ir_def_t *cal = &ir->defs[IR_CALL_IDX(in->a)];
                if (cal->out_tyname.size && !cal->is_extern) { bool f; si = ir_struct_find(ir, cal->out_tyname, &f); hit = f; }
            }
            if (!hit || !low_ir_struct_is_value(ir, si)) continue;
            unsigned r = 0; unsigned long by = 0;
            ir_win_tree(ir, si, 0, &r, &by);
            unsigned f = inl[j] ? 2u : 1u;
            if (n + r * f > IR_WIN_MAX) { d->wsites_end = (proven_u32)j; break; }   // 칸이 더 들 자리는 풀이다(실행 중에 칸이 모자라면 그 레코드만 풀로 간다)
            n += r * f; b += by * f;
            d->wsites_end = (proven_u32)d->ncode;
        }
        low_free(inl);
        d->nwin = (proven_u16)n; d->wbytes = (proven_u32)b;
    }
}

// ★★★ **구성 손잡이를 읽는다** (RFC-0036 D5) — `build option <n> …` 와 해결본(`lowent.config`)을 g_opt 에 싣는다.
//   ★ RFC-0154 §8-21 (2026-10-30 · W-20261030-1440) — 함수로 뗐다: 검사층이 하강층보다 **먼저** 돌므로, `comptime add config hz . 10 .` 의 값을
//   잴 때 g_opt 가 비어 있었다(`u8` 자리에 260 이 들었다). 검사층은 진단 없이 부르고(`dc` = NULL), 하강층이 다시 읽으며 진단을 낸다.
#define OPT_FAIL(...) do { if (dc) ir_fail(dc, __VA_ARGS__); } while (0)
static void ir_options_load(ir_ctx_t *dc, const low_parse_result_t *pr) {
    g_nopt = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *bf = pr->forms[i];
        if (bf->kind != LOW_CST_FORM || bf->nkids < 4 || !is_atom(bf->kids[0])) continue;
        if (!veq(bf->kids[0]->tok.lex, "build") || !is_atom(bf->kids[1])) continue;
        if (!veq(bf->kids[1]->tok.lex, "option") || !is_atom(bf->kids[2])) continue;
        LOW_FIT(g_opt, g_opt_cap, g_nopt + 1);
        ir_opt_t *o = &g_opt[g_nopt];
        memset(o, 0, sizeof(*o));
        proven_u8str_view_t nm = bf->kids[2]->tok.lex;
        proven_size_t cn = nm.size < sizeof o->name - 1 ? nm.size : sizeof o->name - 1;
        memcpy(o->name, nm.ptr, cn); o->name[cn] = 0;
        o->line = bf->line;
        proven_u8str_view_t ty = is_atom(bf->kids[3]) ? bf->kids[3]->tok.lex
                                                      : proven_u8str_view_from_cstr("");
        o->kind = veq(ty, "bool") ? 0 : veq(ty, "int") ? 1 : veq(ty, "choice") ? 2 : -1;
        if (o->kind < 0) {
            OPT_FAIL("E-OPT-TYPE", "a build option is `bool`, `int` or `choice` — an option "
                    "with no type is a knob whose positions nobody can name", bf->line);
            continue;
        }
        for (proven_size_t j = 4; j < bf->nkids; j++) {
            if (!is_atom(bf->kids[j])) continue;
            proven_u8str_view_t w = bf->kids[j]->tok.lex;
            if (veq(w, "default") && j + 1 < bf->nkids && is_atom(bf->kids[j + 1])) {
                if (!ir_opt_num(bf->kids[j + 1]->tok.lex, &o->val))
                    OPT_FAIL("E-OPT-TYPE", "this option's default is not a value it can take",
                            bf->line);
                j++;
            } else if (veq(w, "depends") && j + 1 < bf->nkids && is_atom(bf->kids[j + 1])) {
                proven_u8str_view_t d = bf->kids[j + 1]->tok.lex;
                proven_size_t dn = d.size < sizeof o->dep - 1 ? d.size : sizeof o->dep - 1;
                memcpy(o->dep, d.ptr, dn); o->dep[dn] = 0;
                o->has_dep = true;
                j++;
            } else if (o->kind == 2 && o->nch < LOW_COUNTOF(o->ch)) {
                proven_i64 cv;
                if (ir_opt_num(w, &cv)) o->ch[o->nch++] = cv;
            }
        }
        // ★ choice 의 기본값은 **고를 수 있는 값 중 하나**여야 한다. 아니면 그 손잡이는
        //   **아무도 못 돌리는 위치**에서 시작한다.
        if (o->kind == 2) {
            bool ok2 = false;
            for (proven_size_t k = 0; k < o->nch; k++) if (o->ch[k] == o->val) ok2 = true;
            if (!ok2)
                OPT_FAIL("E-OPT-TYPE", "this `choice` option's default is not one of its "
                        "choices — the knob starts at a position it does not have", bf->line);
        }
        g_nopt++;
    }
    // ★★ 해결본(`lowent.config`)을 얹는다. **손잡이에 없는 이름**을 고르는 것은 오류다 —
    //   조용히 무시하면 그 설정 파일은 **아무 일도 안 하면서 무언가 하는 척한다.**
    for (proven_size_t i = 0; i < g_ncfg; i++) {
        ir_opt_t *o = ir_opt_find(proven_u8str_view_from_cstr(g_cfg[i].name));
        if (!o) {
            OPT_FAIL("E-CONFIG-UNDEF", "the config selects an option that is not declared. "
                    "A setting nobody reads changes nothing — and it LOOKS like it does", 0);
            continue;
        }
        proven_i64 v;
        if (!ir_opt_num(proven_u8str_view_from_cstr(g_cfg[i].val), &v)) {
            OPT_FAIL("E-CONFIG-TYPE", "the config gives this option a value it cannot take", o->line);
            continue;
        }
        if (o->kind == 0 && v != 0 && v != 1) {
            OPT_FAIL("E-CONFIG-TYPE", "a `bool` option is on or off", o->line);
            continue;
        }
        if (o->kind == 2) {
            bool ok2 = false;
            for (proven_size_t k = 0; k < o->nch; k++) if (o->ch[k] == v) ok2 = true;
            if (!ok2) { OPT_FAIL("E-CONFIG-TYPE",
                                "the config picks a value this `choice` option does not offer", o->line);
                        continue; }
        }
        o->val = v;
        o->from_cfg = true;
    }
}
#undef OPT_FAIL
void low_ir_options_preload(const low_parse_result_t *pr) { ir_options_load(NULL, pr); }
bool low_ir_option_int(proven_u8str_view_t name, proven_i64 *out) {
    ir_opt_t *o = ir_opt_find(name);
    if (!o) return false;
    *out = o->val; return true;
}

/* 몸이 있는 op 의 폼과, 그것이 놓인 자리(액터의 상태 · 모듈) */
typedef struct { const low_cst_t *f; int sidx; proven_u8str_view_t owner; } ir_opf_t;
// ★★ **임의의 배열 크기가 조용히 자른다** — 이 세션에 같은 병이 세 번 났다
//   (prng[8] · 구조체 필드 f[8] · 그리고 여기: enum 변형 64 · op 256 · 별칭 32 · 오류 이름 64).
//   자르고 나면 진단은 **"없는 이름"** 이라고 한다 — *네 프로그램이 틀렸다.* 두 겹의 거짓말이다.
//   ⇒ **넘치면 거절한다.** 잘라 놓고 아무 말 안 하는 것보다 낫다.
#define IR_LIMIT(irp, cond, what)                                                           \
    do { if (cond) {                                                                   \
        low_diag_t d_ = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",                  \
                          .msg = "this compilation unit has more " what " than the "   \
                                 "tool can carry — they used to be dropped SILENTLY, " \
                                 "and then the diagnostic said the NAME did not exist "\
                                 "(blaming your program for the tool's limit). "       \
                                 "Refusing is the honest answer",                      \
                          .line = f->line, .col = 0 };                                 \
        (void)proven_array_push(&(irp)->diags, &d_); (irp)->ok = false;                        \
    } } while (0)

// ★★★ RFC-0015 §4.1 B (2026-10-30 · 소유자 «둘다 지금 진행 바라고 위의 추천대로» · W-20261030-1634) — **순수한 `fn` 을 번역할 때 돌린다.**
//   RFC-0015 가 2026-06-27 에 정했다: 번역 때 도는 것은 순수 함수(그때의 calc op · 지금의 `fn`)뿐이고, 실행기는 있는 VM 이며, 연료로 끝을
//   보장한다. 지금까지는 정수식 접기만 서 있었다(`comptime sq 5 .` → E-COMPTIME-NONCONST).
//   ① 단위를 훑어 `comptime` 아래의 사용자 op 부르기 자리를 표에 싣는다. `proc`(효과가 있다) · 정수 아닌 입력 · 출력은 돌리지 않고 까닭을 적는다.
//   ② 미리 짓는다(하강층 몸만 — 검사층 노트를 닫지 않는다). 그 동안 접기가 자리마다 인자의 값을 적는다.
//   ③ 인자가 다 적힌 자리를 VM 으로 돌린다(걸음 예산 IR_CTFE_STEPS). 답 · 넘침 · 계약 위반 · 예산 초과가 표에 남는다.
//   ④ 새로 풀린 자리가 있으면 다시 짓는다 — `fn` 안의 `comptime` 이 다른 `fn` 의 답을 기다렸을 수 있다(IR_CTFE_ROUNDS 바퀴).
//   검사층(첫머리)과 하강층(low_ir_build)이 이 표를 읽으므로 답은 받는 자리가 리터럴처럼 잰다(정본 §6.8.1 (1b)).
static bool g_cc_busy;
static bool ctfe_int_word(proven_u8str_view_t w) {
    static const char *ok[] = { "u8", "u16", "u32", "u64", "usize", "i8", "i16", "i32", "i64", "idiff", "bool" };
    for (proven_size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) if (veq(w, ok[i])) return true;
    return false;
}
static const low_cst_t *ctfe_op_form(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0]) || !is_atom(f->kids[1])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_FN && f->kids[0]->tok.kw != LOW_KW_PROC) continue;
        if (proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return f;
    }
    return NULL;
}
// ★★ RFC-0015 §6.3 (2026-10-30 · W-20261030-2243) — 답이 배열인 `fn` 인가. P4b(low_using)가 `output r array N T .` 를
//   마지막 입력 `input r mut slice T .`(끼운 `mut`) · `output slice T .` · `requires eq (len r) N .` 로 바꿔 적었다 — 그 꼴을 알아본다.
//   원소는 크기 있는 수와 `bool`(P4b 가 받는 것). 줄은 아래 ctfe_array_rows 가 본다.
static bool ctfe_struct_named(const low_parse_result_t *pr, proven_u8str_view_t name);
static bool ctfe_array_answer(const low_parse_result_t *pr, const low_cst_t *cf, const low_op_header_t *h, proven_u8str_view_t *elem, proven_size_t *nelem,
                              const low_cst_t **rowty, bool *selem) {
    if (!h->np) return false;
    const low_param_t *pp = &h->p[h->np - 1];
    low_cst_t *const *k = cf->kids;
    *rowty = NULL; *elem = (proven_u8str_view_t){ 0 }; *selem = false;
    // 자리 낱말은 `slice T` 이거나(타입 구간이 두 낱말) 줄의 슬라이스 `slice (array T M)` 이다 — 머리의 절 구간은 괄호 앞에서 끝난다
    if (!pp->is_mut || !k[pp->ts]->synth || !is_atom(k[pp->core]) || !veq(k[pp->core]->tok.lex, "slice") || pp->core + 1 >= cf->nkids) return false;
    const low_cst_t *et = k[pp->core + 1];
    if (is_atom(et)) {
        *selem = !ir_field_size(et->tok.lex) && ctfe_struct_named(pr, et->tok.lex);   // 구조체 원소 — 크기는 돌릴 때 배치가 안다
        if (pp->te != pp->core + 2 || (!ir_field_size(et->tok.lex) && !*selem)) return false;
        if (h->out_e != h->out_s + 2 || !is_atom(k[h->out_s + 1]) || !proven_u8str_view_eq(k[h->out_s + 1]->tok.lex, et->tok.lex)) return false;
        *elem = et->tok.lex;
    } else if (et->kind == LOW_CST_GROUP) {
        *rowty = et;   // ★ 줄의 배열(RFC-0155 §8-5 · §8-6) — 크기와 보기는 돌릴 때 · 낼 때 줄 꼴 표(ir_row_shape)가 정한다
    } else return false;
    for (proven_size_t q = 0; q + 3 < cf->nkids; q++) {
        if (!is_atom(k[q]) || !veq(k[q]->tok.lex, "requires") || !is_atom(k[q + 1]) || !veq(k[q + 1]->tok.lex, "eq")) continue;
        const low_cst_t *g = k[q + 2];
        while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
        if (!g || g->kind != LOW_CST_FORM || g->nkids != 2 || !is_atom(g->kids[0]) || !veq(g->kids[0]->tok.lex, "len") ||
            !is_atom(g->kids[1]) || !proven_u8str_view_eq(g->kids[1]->tok.lex, pp->name)) continue;
        proven_i64 n;
        if (!is_atom(k[q + 3]) || !ir_int_lit(k[q + 3]->tok.lex, &n) || n < 0) return false;
        *elem = k[pp->core + 1]->tok.lex; *nelem = (proven_size_t)n;
        return true;
    }
    return false;
}
static bool ctfe_struct_named(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && is_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT && is_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return true;
    }
    return false;
}
// 원소 낱말이 크기 있는 수인가(`bool` 도 — 한 바이트 0/1)
static bool ctfe_num_elem(proven_u8str_view_t w) { return ir_field_size(w) != 0; }
static void ctfe_add_site(const low_parse_result_t *pr, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM || (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && is_atom(nd->kids[0]) && nd->kids[0]->tok.kind == LOW_TOK_IDENT)) {
        // ★ 입력이 없는 `fn` 은 낱말 하나로 불린다(`comptime crc_table .`) — 그 낱말이 자리다
        const low_cst_t *hw = nd->kind == LOW_CST_ATOM ? nd : nd->kids[0];
        if (hw->tok.kind != LOW_TOK_IDENT) return;
        const low_cst_t *cf = ctfe_op_form(pr, hw->tok.lex);
        if (!cf && nd->kind == LOW_CST_ATOM) return;
        if (cf) {
            bool dup = false;
            for (proven_size_t i = 0; i < g_ncc; i++) if (g_cc[i].nd == nd) dup = true;
            if (!dup && g_ncc < IR_CTFE_MAXCALL) {
                ctfe_call_t *c = &g_cc[g_ncc++];
                memset(c, 0, sizeof *c);
                c->nd = nd; c->callee = cf;
                const low_op_header_t h = low_op_header(cf);
                low_cst_t *const *k = cf->kids;
                if (!h.is_calc)
                    low_bfmt(c->why, sizeof c->why, "`{}` is a `proc` — it may have effects, and only a pure `fn` runs at compile time (RFC-0015 §4.1)",
                             low_sv((const char *)h.name.ptr, (int)h.name.size));
                c->arr = !c->why[0] && ctfe_array_answer(pr, cf, &h, &c->elem, &c->nelem, &c->rowty, &c->selem);
                if (c->arr && c->nelem * ir_field_size(c->elem) > IR_CTFE_MAXBYTES)
                    low_bfmt(c->why, sizeof c->why, "`{}` returns an array of {} bytes — a compile-time answer holds at most {} bytes",
                             low_sv((const char *)h.name.ptr, (int)h.name.size), PROVEN_ARG((size_t)(c->nelem * ir_field_size(c->elem))), PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXBYTES)));
                // 입력: 정수나 `bool` 하나, 또는 수의 슬라이스(`slice T` — 문자열 · `text` · 상수 나열 · 배열 상수가 건너간다, RFC-0015 §6.4)
                for (proven_size_t q = 0; q < h.np - (c->arr ? 1 : 0) && !c->why[0]; q++) {
                    const low_param_t *pp = &h.p[q];
                    bool sti = !pp->is_comptime && !pp->is_mut && is_atom(k[pp->core]) && pp->te == pp->core + 1 && ctfe_struct_named(pr, k[pp->core]->tok.lex);
                    // `slice S` — 구조체의 슬라이스(2026-10-31 · W-20261031-1118): 상수 나열 · 구조체 배열이나 슬라이스 답이 건너간다
                    const bool stsl = !sti && !pp->is_comptime && !pp->is_mut && is_atom(k[pp->core]) && pp->te == pp->core + 2 && veq(k[pp->core]->tok.lex, "slice") &&
                                      is_atom(k[pp->core + 1]) && !ir_field_size(k[pp->core + 1]->tok.lex) && ctfe_struct_named(pr, k[pp->core + 1]->tok.lex);
                    if (stsl && q < LOW_HDR_MAXP) { c->sty[q] = k[pp->core + 1]->tok.lex; c->stsl[q] = true; if (c->nsty < q + 1) c->nsty = q + 1; }
                    sti = sti || stsl;
                    bool ok = sti || (!pp->is_comptime && !pp->is_mut && is_atom(k[pp->core]) &&
                              ((pp->te == pp->core + 1 && ctfe_int_word(k[pp->core]->tok.lex)) ||
                               (pp->te == pp->core + 2 && veq(k[pp->core]->tok.lex, "slice") && is_atom(k[pp->core + 1]) && ctfe_num_elem(k[pp->core + 1]->tok.lex))));
                    if (sti && !stsl && q < LOW_HDR_MAXP) { c->sty[q] = k[pp->core]->tok.lex; if (c->nsty < q + 1) c->nsty = q + 1; }   // §6.4 — 구조체 입력(바이트 배치로 건넨다)
                    if (!ok)
                        low_bfmt(c->why, sizeof c->why, "`{}` takes an input that is not one integer or `bool`, a slice of numbers or a struct — only those cross into a compile-time call (a `mut` input would be written)",
                                 low_sv((const char *)h.name.ptr, (int)h.name.size));
                }
                if (!c->why[0] && !c->arr) {
                    if (h.out_e == h.out_s + 1 && is_atom(k[h.out_s]) && ctfe_int_word(k[h.out_s]->tok.lex)) {
                        proven_u8str_view_t ow = k[h.out_s]->tok.lex;
                        c->uns = ow.size && ow.ptr[0] == 'u';
                    } else if (h.out_e == h.out_s + 2 && is_atom(k[h.out_s]) && veq(k[h.out_s]->tok.lex, "slice") && is_atom(k[h.out_s + 1]) &&
                               ctfe_num_elem(k[h.out_s + 1]->tok.lex)) {
                        c->sl = true; c->elem = k[h.out_s + 1]->tok.lex;
                    } else if (h.out_e == h.out_s + 1 && is_atom(k[h.out_s]) && ctfe_struct_named(pr, k[h.out_s]->tok.lex)) {
                        c->st = true; c->sname = k[h.out_s]->tok.lex;
                    } else if (h.out_e == h.out_s + 2 && is_atom(k[h.out_s]) && veq(k[h.out_s]->tok.lex, "slice") && is_atom(k[h.out_s + 1]) &&
                               ctfe_struct_named(pr, k[h.out_s + 1]->tok.lex)) {
                        // ★ 구조체의 슬라이스 답(2026-10-31 · W-20261031-1118) — 순수한 `fn` 은 새 기억을 짓지 않으므로 그 바이트는 입력의 조각이거나
                        //   상수다. 배열 답처럼 읽기 전용 자리에 두고, 슬라이스 칸의 주소는 다시 적는다(돌린 뒤 배치가 정해진다)
                        c->sl = true; c->selem = true; c->elem = k[h.out_s + 1]->tok.lex;
                    } else if (h.out_e >= h.out_s + 2 && is_atom(k[h.out_s]) && veq(k[h.out_s]->tok.lex, "slice"))
                        low_bfmt(c->why, sizeof c->why, "`{}` returns a slice of rows — a compile-time call hands back a slice of numbers or of structs, and an array of rows (RFC-0015 §6.3)",
                                 low_sv((const char *)h.name.ptr, (int)h.name.size));
                    else
                        low_bfmt(c->why, sizeof c->why, "`{}` returns a type a compile-time call cannot hand back — one integer or `bool`, an array or a slice of numbers, and a struct are built (RFC-0015 §6.3)",
                                 low_sv((const char *)h.name.ptr, (int)h.name.size));
                }
            } else if (!dup) return;
        }
    }
    if (nd->kind == LOW_CST_ATOM) return;
    // 폼의 머리 낱말은 값이 아니다(부르는 이름) — 낱말 하나짜리 자리로 다시 싣지 않는다
    proven_size_t i0 = nd->kind == LOW_CST_FORM && nd->nkids && is_atom(nd->kids[0]) ? 1 : 0;
    for (proven_size_t i = i0; i < nd->nkids; i++) ctfe_add_site(pr, nd->kids[i]);
}
static void ctfe_scan(const low_parse_result_t *pr, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    // ★ op 머리의 `input comptime n …` 은 매개변수 한정어다 — 값 자리의 `comptime` 이 아니다(머리는 건너뛰고 몸만 본다)
    const bool head = nd->kind == LOW_CST_FORM && nd->nkids >= 2 && is_atom(nd->kids[0]) &&
                      (nd->kids[0]->tok.kw == LOW_KW_FN || nd->kids[0]->tok.kw == LOW_KW_PROC);
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (head && k->kind != LOW_CST_BLOCK) continue;
        if (is_atom(k) && veq(k->tok.lex, "comptime") && i + 1 < nd->nkids) ctfe_add_site(pr, nd->kids[i + 1]);
        ctfe_scan(pr, k);
    }
}
// ★★ RFC-0015 §6.2 (2026-10-31 · W-20261031-0048) — 걸음 예산은 빌드 설정이 바꾼다: pkg.low 의 `build comptime_steps <N> .` 과
//   명령줄 `--comptime-steps N`(명령줄이 이긴다 — main.c 가 매니페스트 값을 명령줄로 넘긴다). 없으면 IR_CTFE_STEPS.
static proven_u64 g_ctfe_steps_cli;
void low_ctfe_set_steps(proven_u64 n) { g_ctfe_steps_cli = n; }
static proven_u64 ctfe_steps(void) { return g_ctfe_steps_cli ? g_ctfe_steps_cli : IR_CTFE_STEPS; }
static void ctfe_clear(ctfe_call_t *c) {
    low_free(c->bytes);
    for (proven_size_t q = 0; q < c->nrel; q++) low_free(c->rel[q].b);
    for (proven_size_t q = 0; q < LOW_CAP_NODES; q++) { low_free(c->tn[q].b); low_free(c->tn[q].fname); }
    for (proven_size_t q = 0; q < LOW_HDR_MAXP; q++) low_free(c->argb[q]);
}
// ★ RFC-0015 §6.3 — 슬라이스 · 구조체 답을 날것에서 베낀다(포인터는 다음 실행까지만 산다). 답이 담지 못하는 꼴이면 까닭을 적는다.
static void ctfe_take_answer(const low_ir_t *ir, ctfe_call_t *c, const low_ir_capture_t *cap) {
    const proven_u8str_view_t fnm = c->callee->kids[1]->tok.lex;
    const low_ir_capval_t *top = &cap->n[0];
    if (c->sl) {
        if (top->kind != 3) { low_bfmt(c->why, sizeof c->why, "running `{}` at compile time did not hand back a slice", low_sv((const char *)fnm.ptr, (int)fnm.size)); return; }
        if (top->nbytes > IR_CTFE_MAXBYTES) {
            low_bfmt(c->why, sizeof c->why, "`{}` returned {} bytes at compile time — a compile-time answer holds at most {} bytes",
                     low_sv((const char *)fnm.ptr, (int)fnm.size), PROVEN_ARG((size_t)(top->nbytes)), PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXBYTES)));
            return;
        }
        c->nbytes = top->nbytes;
        c->bytes = low_alloc(c->nbytes ? c->nbytes : 1);
        if (!c->bytes) { low_bfmt(c->why, sizeof c->why, "no memory for a compile-time answer"); return; }
        if (c->nbytes) memcpy(c->bytes, top->p, c->nbytes);
        return;
    }
    if (top->kind != 4) { low_bfmt(c->why, sizeof c->why, "running `{}` at compile time did not hand back a struct value", low_sv((const char *)fnm.ptr, (int)fnm.size)); return; }
    if (cap->full) {
        low_bfmt(c->why, sizeof c->why, "`{}` returned a struct with more than {} values in all (its fields and the fields of the structs inside) — "
                 "a compile-time struct answer holds at most that", low_sv((const char *)fnm.ptr, (int)fnm.size), PROVEN_ARG((unsigned)((unsigned)LOW_CAP_NODES)));
        return;
    }
    proven_size_t total = 0;
    c->ntn = cap->nn;
    for (proven_size_t q = 0; q < cap->nn; q++) {
        const low_ir_capval_t *s0 = &cap->n[q];
        ctfe_node_t *d = &c->tn[q];
        d->kind = s0->kind; d->v = s0->v; d->vhi = s0->vhi; d->first = s0->first; d->nk = s0->nk;
        if (s0->kind == 4) {
            if (s0->make_idx >= ir->nmakes || s0->nk > ir->makes[s0->make_idx].nfields) { low_bfmt(c->why, sizeof c->why, "`{}` returned a struct this tool cannot read back", low_sv((const char *)fnm.ptr, (int)fnm.size)); return; }
            const low_ir_make_t *mk = &ir->makes[s0->make_idx];
            d->tname = mk->type_name;
            if (s0->nk) {
                d->fname = (proven_u8str_view_t *)low_alloc(s0->nk * sizeof *d->fname);
                if (!d->fname) { low_bfmt(c->why, sizeof c->why, "no memory for a compile-time answer"); return; }
                memcpy(d->fname, mk->fields, s0->nk * sizeof *d->fname);
            } else {
                d->fname = NULL;
            }
        } else if (s0->kind == 3) {
            total += s0->nbytes;
            if (total > IR_CTFE_MAXBYTES) { low_bfmt(c->why, sizeof c->why, "`{}` returned a struct whose slices hold more than {} bytes", low_sv((const char *)fnm.ptr, (int)fnm.size), PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXBYTES))); return; }
            d->n = s0->nbytes;
            d->b = low_alloc(d->n ? d->n : 1);
            if (!d->b) { low_bfmt(c->why, sizeof c->why, "no memory for a compile-time answer"); return; }
            if (d->n) memcpy(d->b, s0->p, d->n);
        } else if (s0->kind != 1 && s0->kind != 2 && s0->kind != 6) {   // 6 = 128 비트 값 — 두 절반을 함께 든다(2026-10-31 · W-20261031-1118)
            low_bfmt(c->why, sizeof c->why, "`{}` returned a struct holding an option, a result or a reference — a compile-time struct answer "
                     "holds numbers, `bool`s, arrays and slices of numbers and other such structs (RFC-0015 §6.3)", low_sv((const char *)fnm.ptr, (int)fnm.size));
            return;
        }
    }
}
// ★★ RFC-0015 §6.3 (2026-10-31 · W-20261031-0342 · 소유자 «추천대로») — 구조체 배열 답의 슬라이스 칸(그림자 배치: 주소 + 길이)이 가리키는 곳을
//   찾는다. 순수한 `fn` 은 새 기억을 지을 수 없으므로 그 주소는 입력(글 · 상수 나열)이거나 프로그램의 문자열이다 — 그 밖이면 거절한다.
//   가리키던 바이트를 베껴 두고(같은 내용의 자리는 자유다 — FC-0003) 답의 주소 자리를 0 으로 둔다. 내는 쪽이 그 바이트를 풀에 넣고 주소를 다시 적는다.
static void ctfe_take_relocs(const low_ir_t *ir, ctfe_call_t *c, const low_ir_arg_t *a, proven_size_t na) {
    const proven_u8str_view_t fnm = c->callee->kids[1]->tok.lex;
    bool sf; proven_size_t si = ir_struct_find(ir, c->elem, &sf);
    if (!sf) return;
    proven_i32 sh = ir->structs[si].ashadow1 ? (proven_i32)ir->structs[si].ashadow1 - 1 : (proven_i32)si;
    const low_ir_struct_t *st = &ir->structs[sh];
    if (!st->is_shadow || !st->total) { low_bfmt(c->why, sizeof c->why, "`{}` returned an array of structs this tool cannot read back", low_sv((const char *)fnm.ptr, (int)fnm.size)); return; }
    const unsigned slot = low_ptr_slot();
    for (proven_size_t e = 0; e < c->nelem && !c->why[0]; e++)
        for (proven_size_t q = 0; q < st->nf && !c->why[0]; q++) {
            if (!st->f[q].slmeta) continue;
            const proven_size_t off = e * st->total + st->f[q].off;
            const proven_u8 *pp; proven_u64 pn;
            memcpy(&pp, c->bytes + off, sizeof pp); memcpy(&pn, c->bytes + off + slot, 8);
            memset(c->bytes + off, 0, sizeof pp);
            if (!pp) continue;                                   // 빈 칸(0 으로 남은 원소) — 주소가 없다
            proven_size_t es = (proven_size_t)(st->f[q].slmeta & 0xff); if (!es) es = 1;
            const proven_size_t nb = (proven_size_t)pn * es;
            bool known = false;
            for (proven_size_t z = 0; z < na && !known; z++)
                if (a[z].is_slice && a[z].bytes && pp >= a[z].bytes && pp + nb <= a[z].bytes + a[z].n) known = true;
            for (proven_size_t z = 0; z < ir->nstrs && !known; z++)
                if (pp >= ir->strs[z].ptr && pp + nb <= ir->strs[z].ptr + ir->strs[z].size) known = true;
            for (proven_size_t z = 0; z < g_ncc && !known; z++)   // 다른 답이 간직한 바이트(주소를 다시 적은 상수를 입력으로 건넨 것)
                for (proven_size_t r = 0; r < g_cc[z].nrel && !known; r++)
                    if (g_cc[z].rel[r].b && pp >= g_cc[z].rel[r].b && pp + nb <= g_cc[z].rel[r].b + g_cc[z].rel[r].n) known = true;
            if (!known) {
                low_bfmt(c->why, sizeof c->why, "`{}` returned a struct whose slice field `{}` points neither into its input nor into the program's constant "
                         "data — a compile-time answer can keep only those (RFC-0015 §6.3)", low_sv((const char *)fnm.ptr, (int)fnm.size),
                         low_sv((const char *)st->f[q].name.ptr, (int)st->f[q].name.size));
                return;
            }
            if (c->nrel >= IR_CTFE_MAXREL) { low_bfmt(c->why, sizeof c->why, "`{}` returned more than {} slices in one answer", low_sv((const char *)fnm.ptr, (int)fnm.size), PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXREL))); return; }
            proven_u8 *cp = low_alloc(nb ? nb : 1);
            if (!cp) { low_bfmt(c->why, sizeof c->why, "no memory for a compile-time answer"); return; }
            if (nb) memcpy(cp, pp, nb);
            c->rel[c->nrel].off = (proven_u32)off; c->rel[c->nrel].b = cp; c->rel[c->nrel].n = nb; c->nrel++;
        }
}
// ★★ RFC-0015 §6.4 (2026-10-31 · W-20261031-0048) — **번역 때 돈 답을 간직한다.** 순수한 `fn` 의 답은 (그 `fn` 의 정의 해시 · 입력 바이트)의
//   함수이므로 그 둘이 같으면 다시 돌리지 않는다. 열쇠에 처리기 판 · 대상 · 걸음 예산도 넣는다 — 예산이 다르면 «예산을 넘었다» 가 다를 수
//   있다(따뜻한 간직이 차가운 기계에서 거절될 프로그램을 통과시키면 재현이 깨진다). 정의 해시는 부르는 `fn` 의 해시를 품으므로(IRW_CALL)
//   안쪽 `fn` 이 바뀌어도 열쇠가 바뀐다. 간직하는 곳은 `LOWENT_CTFE_CACHE` 가 가리키는 폴더 — 없으면 간직하지 않는다(기본은 끔).
//   성공한 답만 간직한다. 읽을 때 길이와 꼬리표가 맞지 않으면 버리고 다시 돈다.
static proven_u64 ctfe_fnv(proven_u64 h, const void *p, proven_size_t n) {
    const proven_u8 *b = (const proven_u8 *)p;
    for (proven_size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
static bool ctfe_cache_path(const low_ir_t *ir, proven_size_t di, const ctfe_call_t *c, const low_ir_arg_t *a, proven_size_t na, char *out, proven_size_t cap) {
    const char *dir = getenv("LOWENT_CTFE_CACHE");
    if (!dir || !*dir) return false;
    proven_u64 h = 1469598103934665603ull, h2 = 0x9e3779b97f4a7c15ull;
    const char *ver = LOW_VERSION;
    h = ctfe_fnv(h, ver, strlen(ver));
    const low_target_t *t = low_ir_target();
    h = ctfe_fnv(h, &t->addr_bits, sizeof t->addr_bits);
    h = ctfe_fnv(h, t->name ? t->name : "", t->name ? strlen(t->name) : 0);
    h = ctfe_fnv(h, &t->limb_bits, sizeof t->limb_bits);
    proven_u64 st = ctfe_steps();
    h = ctfe_fnv(h, &st, sizeof st);
    h = ctfe_fnv(h, &ir->defs[di].def_hash, sizeof ir->defs[di].def_hash);
    proven_u8 kind = c->arr ? 1 : c->sl ? 2 : c->st ? 3 : 0;
    h = ctfe_fnv(h, &kind, 1);
    for (proven_size_t q = 0; q < na; q++) {
        proven_u8 sl = a[q].is_slice;
        h = ctfe_fnv(h, &sl, 1);
        if (sl) { proven_u64 n = a[q].n; h = ctfe_fnv(h, &n, 8); h = ctfe_fnv(h, a[q].bytes, a[q].n); }
        else h = ctfe_fnv(h, &a[q].v, sizeof a[q].v);
        h2 = ctfe_fnv(h2 ^ h, &q, sizeof q);
    }
    low_bfmt(out, cap, "{}/{:016x}{:016x}.ctfe", proven_arg_cstr(dir), PROVEN_ARG((unsigned long long)((unsigned long long)h)), PROVEN_ARG((unsigned long long)((unsigned long long)h2)));
    return true;
}
#define CTFE_CACHE_TAG "LOWCTFE1"
static bool ctfe_cache_get(const low_ir_t *ir, proven_size_t di, ctfe_call_t *c, const low_ir_arg_t *a, proven_size_t na) {
    if (c->st) return false;   // 구조체 답의 칸 이름은 이 짓기의 나무를 가리킨다 — 간직하지 않는다
    char path[1024];
    if (!ctfe_cache_path(ir, di, c, a, na, path, sizeof path)) return false;
    // ★ W-20261113-1122 — proven 의 파일 읽기 — 캐시 파일을 통째로 읽고(한도: 머리 24 + 답의 바이트 + 1) 그 안에서 짚는다. 전엔 fread 를 조각마다 했다.
    proven_u8 *fb_ = NULL; proven_size_t fn_ = 0;
    if (low_read_file(path, 24 + IR_CTFE_MAXBYTES + 1, &fb_, &fn_, NULL) != 0) return false;
    proven_u64 v = 0, n = 0; bool ok = false;
    if (fn_ >= 24 && !memcmp(fb_, CTFE_CACHE_TAG, 8)) {
        memcpy(&v, fb_ + 8, 8); memcpy(&n, fb_ + 16, 8);
        if (n <= IR_CTFE_MAXBYTES) {
            if ((c->arr || c->sl) && fn_ == 24 + n && (!c->arr || c->rowty || c->selem || n == c->nelem * ir_field_size(c->elem))) {
                proven_u8 *b = low_alloc(n ? n : 1);
                if (b) { memcpy(b, fb_ + 24, n); low_free(c->bytes); c->bytes = b; c->nbytes = n; ok = true; }
            } else if (!(c->arr || c->sl) && n == 0 && fn_ == 24) ok = true;
        }
    }
    low_free(fb_);
    if (!ok) return false;
    c->v = (proven_i64)v; c->ok = true;
    return true;
}
static void ctfe_cache_put(const low_ir_t *ir, proven_size_t di, const ctfe_call_t *c, const low_ir_arg_t *a, proven_size_t na) {
    if (c->st) return;
    char path[1024], tmp[1100];
    if (!ctfe_cache_path(ir, di, c, a, na, path, sizeof path)) return;
    low_bfmt(tmp, sizeof tmp, "{}.{}.tmp", proven_arg_cstr(path), PROVEN_ARG((long long)((long)getpid())));
    low_out_t *fp = low_out_open(tmp, "wb");
    if (!fp) return;
    proven_u64 v = (proven_u64)c->v, n = (c->arr || c->sl) ? c->nbytes : 0;
    bool ok = low_write(fp, CTFE_CACHE_TAG, 8) == 8 && low_write(fp, &v, 8) == 8 && low_write(fp, &n, 8) == 8 &&
              (!n || low_write(fp, c->bytes, n) == n);
    if (low_out_close(fp) != 0) ok = false;
    if (ok) (void)rename(tmp, path); else (void)remove(tmp);
}
static low_ir_t low_ir_build_impl(proven_allocator_t work, const low_parse_result_t *pr);
void low_ctfe_calls_prepare(proven_allocator_t work, const low_parse_result_t *pr) {
    if (g_cc_busy) return;
    for (proven_size_t i = 0; i < g_ncc; i++) ctfe_clear(&g_cc[i]);   // 앞 짓기의 답 · 입력 바이트(이 짓기가 다시 돌린다)
    g_ncc = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) ctfe_scan(pr, pr->forms[i]);
    if (!g_ncc) return;
    const proven_u64 steps = ctfe_steps();
    for (int round = 0; round < IR_CTFE_ROUNDS; round++) {
        g_cc_busy = true; g_cc_prepass = true;
        low_ir_t ir = low_ir_build_impl(work, pr);
        g_cc_prepass = false; g_cc_busy = false;
        bool progress = false;
        for (proven_size_t i = 0; i < g_ncc; i++) {
            ctfe_call_t *c = &g_cc[i];
            if (c->ok || c->why[0] || !c->hasargs) continue;
            bool found; proven_size_t di = ir_def_find(&ir, c->callee->kids[1]->tok.lex, &found);
            if (!found || !ir.defs[di].lowered) continue;          // 그 `fn` 이 아직 서지 않았다(안의 `comptime` 이 다음 바퀴를 기다린다)
            low_ir_arg_t a[LOW_HDR_MAXP];
            for (proven_size_t q = 0; q < c->nargs; q++)
                a[q] = c->argsl[q] ? (low_ir_arg_t){ .is_slice = true, .bytes = c->argb[q], .n = c->argn[q] }
                                   : (low_ir_arg_t){ .is_slice = false, .v = c->args[q] };
            proven_size_t na = c->nargs;
            if (!c->shadow && !c->argaddr && ctfe_cache_get(&ir, di, c, a, na)) { progress = true; continue; }   // 주소를 품은 답은 간직하지 않는다   // §6.4 — 같은 `fn` · 같은 입력이면 다시 돌리지 않는다
            proven_i64 rowmeta = 0;
            if (c->arr) {   // §6.3 — 결과 자리를 준다(0 으로 채운 N×|T| 바이트). 돈 뒤의 바이트가 답이다
                c->nbytes = c->nelem * ir_field_size(c->elem);
                if (c->selem) {   // 구조체 원소 — 바이트 배치(viewable)나 그림자 배치(슬라이스 칸 = 주소 + 길이)의 크기 × N
                    bool sf; proven_size_t si = ir_struct_find(&ir, c->elem, &sf);
                    if (sf && !ir.structs[si].viewable) {
                        proven_i32 sh = ir_alloc_shadow(&ir, si);
                        if (sh >= 0) { si = (proven_size_t)sh; c->shadow = true; }
                    }
                    if (!sf || (!ir.structs[si].viewable && !ir.structs[si].is_shadow) || !ir.structs[si].total || c->nelem * ir.structs[si].total > IR_CTFE_MAXBYTES) {
                        low_bfmt(c->why, sizeof c->why, "`{}` returns an array of `{}`, which has no byte layout yet (a slice, `owned` or array field) or is larger than {} bytes",
                                 low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size), low_sv((const char *)c->elem.ptr, (int)c->elem.size),
                                 PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXBYTES)));
                        progress = true; continue;
                    }
                    c->nbytes = c->nelem * ir.structs[si].total;
                }
                if (c->rowty) {   // 줄의 배열 — 줄 하나의 바이트는 줄 꼴 표가 안다
                    proven_u8str_view_t lf; proven_u64 rb = 0; proven_u8 sub = 0;
                    if (!ir_row_shape(&ir, c->rowty, &lf, &rb, &sub) || c->nelem * rb > IR_CTFE_MAXBYTES) {
                        low_bfmt(c->why, sizeof c->why, "`{}` returns an array of rows that is not laid out, or is larger than {} bytes — a compile-time answer holds at most that",
                                 low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size), PROVEN_ARG((unsigned)((unsigned)IR_CTFE_MAXBYTES)));
                        progress = true; continue;
                    }
                    c->nbytes = c->nelem * (proven_size_t)rb;
                    rowmeta = ir_row_meta(lf, rb, sub);
                }
                c->bytes = low_zalloc(c->nbytes ? c->nbytes : 1, 1);
                if (!c->bytes || na >= LOW_HDR_MAXP) { low_bfmt(c->why, sizeof c->why, "no memory for a compile-time array answer"); progress = true; continue; }
                a[na++] = (low_ir_arg_t){ .is_slice = true, .bytes = c->bytes, .n = c->nbytes, .vmeta = rowmeta };
            }
            proven_array_t dg = PROVEN_ARRAY_INIT(work, low_diag_t, 4).value;
            low_ir_capture_t cap;
            low_ir_set_run_budget(steps);
            low_ir_set_capture((c->sl || c->st) ? &cap : NULL);
            low_ir_run_result_t rr = low_ir_run_def(&ir, di, a, na, work, &dg, NULL, 0);
            low_ir_set_capture(NULL);
            low_ir_set_run_budget(0);
            if (rr.ok && (c->sl || c->st)) ctfe_take_answer(&ir, c, &cap);
            if (rr.ok && c->sl && c->selem && !c->why[0]) {   // 구조체의 슬라이스 답 — 원소 수는 바이트 / 배치의 크기, 슬라이스 칸이 있으면 그림자 배치다
                bool sf; proven_size_t si = ir_struct_find(&ir, c->elem, &sf);
                if (sf && !ir.structs[si].viewable) { proven_i32 sh = ir_alloc_shadow(&ir, si); if (sh >= 0) { si = (proven_size_t)sh; c->shadow = true; } }
                const proven_size_t tot = sf ? ir.structs[si].total : 0;
                if (!tot || c->nbytes % tot)
                    low_bfmt(c->why, sizeof c->why, "`{}` returned a slice of `{}` this tool cannot read back (no byte layout)",
                             low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size), low_sv((const char *)c->elem.ptr, (int)c->elem.size));
                else c->nelem = c->nbytes / tot;
            }
            if (rr.ok && (c->arr || c->sl) && c->shadow && !c->why[0]) ctfe_take_relocs(&ir, c, a, na);
            if (rr.ok && !c->why[0]) { c->v = rr.value; c->ok = true; progress = true; if (!c->shadow && !c->argaddr) ctfe_cache_put(&ir, di, c, a, na); }
            else if (rr.ok) progress = true;
            else {
                const low_diag_t *d0 = dg.len ? (const low_diag_t *)proven_array_get(&dg, 0) : NULL;
                if (d0 && d0->code && !strcmp(d0->code, "E-VM-BUDGET"))
                    low_bfmt(c->why, sizeof c->why, "running `{}` at compile time did not end within {} VM steps (RFC-0015 §6.2 — a compile-time call has a step budget; "
                             "raise it with `build comptime_steps <N> .` or `--comptime-steps N`)",
                             low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size), PROVEN_ARG((unsigned long long)((unsigned long long)steps)));
                else low_bfmt(c->why, sizeof c->why, "running `{}` at compile time stopped: {}{}{:.160}",
                         low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size),
                         proven_arg_cstr(d0 && d0->code ? d0->code : "it did not return"), proven_arg_cstr(d0 && d0->msg ? " — " : ""), proven_arg_cstr(d0 && d0->msg ? d0->msg : ""));
                progress = true;
            }
            proven_array_destroy(&dg);
        }
        low_ir_free(work, &ir);
        if (!progress) break;
    }
    // 인자를 끝내 못 읽은 자리 — 까닭을 적어 둔다(전에는 까닭 없는 E-COMPTIME-NONCONST 였다)
    for (proven_size_t i = 0; i < g_ncc; i++) {
        ctfe_call_t *c = &g_cc[i];
        if (c->ok || c->why[0] || c->hasargs) continue;
        low_bfmt(c->why, sizeof c->why, "the arguments of `{}` are not all known when translating — an integer must fold like any `comptime` "
                 "expression, a slice must be a string, a `text` literal, a list of constants or an array constant, and a struct needs a "
                 "byte layout (no slice, array or enum fields) and must be `lit S do … end` with constant fields or a compile-time struct answer (RFC-0015 §6.4)",
                 low_sv((const char *)c->callee->kids[1]->tok.lex.ptr, (int)c->callee->kids[1]->tok.lex.size));
    }
}
low_ir_t low_ir_build(proven_allocator_t work, const low_parse_result_t *pr) {
    low_ctfe_calls_prepare(work, pr);   // ★ RFC-0015 §4.1 B — `comptime` 자리의 `fn` 을 먼저 돌린다(위)
    low_ir_t ir = low_ir_build_impl(work, pr);
    low_tc_notes_close();
    return ir;
}
proven_u64 g_ir_build_gen;
// `f->kids[s..e)` 의 타입이 `bool` 이면 1, `bool` 의 나열(`slice bool` · `slice (array bool M)` · 그 별칭)이면 2, 아니면 0.
static proven_u8 ir_bool_word(const ir_ctx_t *mod, proven_u8str_view_t w) {
    if (veq(w, "bool")) return 1;
    for (proven_size_t i = 0; i < mod->nbool_alias; i++) if (proven_u8str_view_eq(mod->bool_alias[i], w)) return mod->bool_akind[i];
    return 0;
}
static proven_u8 ir_bool_leaf(const ir_ctx_t *mod, const low_cst_t *t) {   // 줄의 배열 `(array (array bool N) M)` 의 맨 안
    while (t && !is_atom(t)) {
        if (t->nkids == 1) t = t->kids[0];
        else if (t->nkids == 3 && is_atom(t->kids[0]) && veq(t->kids[0]->tok.lex, "array")) t = t->kids[1];
        else return 0;
    }
    return t ? ir_bool_word(mod, t->tok.lex) : 0;
}
static proven_u8 ir_bool_kind(const ir_ctx_t *mod, const low_cst_t *f, proven_size_t s, proven_size_t e) {
    while (s < e && s < f->nkids && is_atom(f->kids[s]) && (veq(f->kids[s]->tok.lex, "mut") || veq(f->kids[s]->tok.lex, "owned"))) s++;
    if (s >= f->nkids || !is_atom(f->kids[s])) return 0;
    if (!veq(f->kids[s]->tok.lex, "slice")) return ir_bool_word(mod, f->kids[s]->tok.lex);
    return s + 1 < f->nkids && ir_bool_leaf(mod, f->kids[s + 1]) == 1 ? 2 : 0;
}

// ★ 2026-12-24 (W-20261224-2059) — 원소 낱말의 **바탕 타입**: `type w u32 .` · `newtype k w .` 를 끝까지 푼다. 전엔 `slice w` 의 원소 폭이 «모름»
//   이 되어 슬라이스 매개변수를 **바이트**로 읽었다(`len` 이 4 배, 원소가 틀린 값 — 말없이). 별칭이 아니면 그대로 돌려준다.
proven_u8str_view_t ir_base_word(const low_parse_result_t *pr, proven_u8str_view_t w) {
    for (int depth = 0; depth < 16; depth++) {
        const low_cst_t *to = NULL, *bt = NULL;
        for (proven_size_t i = 0; i < pr->nforms && !to; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind == LOW_CST_FORM && f->nkids == 3 && is_atom(f->kids[0]) && is_atom(f->kids[1]) && is_atom(f->kids[2]) &&
                (veq(f->kids[0]->tok.lex, "type") || veq(f->kids[0]->tok.lex, "newtype")) && proven_u8str_view_eq(f->kids[1]->tok.lex, w))
                to = f->kids[2];
            // ★ 2026-12-31 — `type h bits 16 .` 은 `u16` 과 같은 타입이다(정본 §6.2.24 (3)). 기계 정수가 아닌 폭은 이름 그대로 둔다
            else if (f->kind == LOW_CST_FORM && f->nkids == 4 && is_atom(f->kids[0]) && is_atom(f->kids[1]) && is_atom(f->kids[2]) && is_atom(f->kids[3]) &&
                     veq(f->kids[2]->tok.lex, "bits") && (veq(f->kids[0]->tok.lex, "type") || veq(f->kids[0]->tok.lex, "newtype")) &&
                     proven_u8str_view_eq(f->kids[1]->tok.lex, w)) { bt = f->kids[3]; break; }
        }
        if (bt) {
            proven_i64 n = 0;
            if (!ir_int_lit(bt->tok.lex, &n)) break;
            return n == 8 ? proven_u8str_view_from_cstr("u8") : n == 16 ? proven_u8str_view_from_cstr("u16") : n == 32 ? proven_u8str_view_from_cstr("u32")
                 : n == 64 ? proven_u8str_view_from_cstr("u64") : w;
        }
        if (!to) break;
        w = to->tok.lex;
    }
    return w;
}
// ★★ pass 0a — **actor 의 상태를 struct 로 등록한다.**
//   actor = **레코드 + 그 레코드를 소유한 op 들**이다. 그러면 make/field/fstore 를 그대로
//   쓰고, VM 도 네이티브 백엔드도 **공짜로 따라온다**. 발명하지 않는다.
static void ir_actor_states(low_ir_t *ir, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms && ir->nstructs < ir->cap_structs; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_ACTOR || !is_atom(f->kids[1])) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        low_ir_struct_t *s = &ir->structs[ir->nstructs];
        s->name = f->kids[1]->tok.lex; s->viewable = true; s->align = 1;
        s->is_actor_state = true;   // ★ 이 struct 는 actor 의 state 다 (mailbox/failure 유효 자리)
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *st = blk->kids[j];
            if (st->kind != LOW_CST_FORM || st->nkids < 2 || !is_atom(st->kids[0])) continue;
            if (st->kids[0]->tok.kw != LOW_KW_STATE) continue;
            const low_cst_t *sb = st->kids[st->nkids - 1];
            if (sb->kind != LOW_CST_BLOCK) continue;
            for (proven_size_t q = 0; q < sb->nkids; q++) {
                const low_cst_t *fld = sb->kids[q];
                if (fld->kind != LOW_CST_FORM || fld->nkids < 2 ||
                    !is_atom(fld->kids[0]) || !is_atom(fld->kids[1])) continue;
                if (!ir_room_sf(ir, s)) {   // ★ W-20261210-0931 — 전엔 16 칸에서 남은 상태 칸을 말없이 버렸다
                    low_diag_t d_ = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT", .msg = "this actor's state has more than 255 fields (IR_MAXFIELDS), or the tool ran out of memory", .line = fld->line, .col = 0 };
                    (void)proven_array_push(&ir->diags, &d_); ir->ok = false;
                    break;
                }
                proven_u8 sz = ir_field_size(fld->kids[1]->tok.lex);
                bool boxed_ = ir_field_tywords(fld) > 1;   // ★ 매개변수 타입 — 태그 값 한 칸
                bool aflt_ = false;
                if (!sz && !boxed_) { ityp_t at_ = ir_scan_scalar_alias(pr, fld->kids[1]->tok.lex); if (at_.known) { sz = (proven_u8)low_int_bytes(at_.bits); aflt_ = at_.flt; } }
                (void)aflt_;
                proven_u8 capk_ = (fld->nkids >= 3 && is_atom(fld->kids[1]) && is_atom(fld->kids[2]) &&
                                   veq(fld->kids[1]->tok.lex, "cap"))
                                  ? (veq(fld->kids[2]->tok.lex, "allocator") ? 1 :
                                     veq(fld->kids[2]->tok.lex, "heap") ? 2 : 0) : 0;
                // ★ 권한 칸은 실행 중 뜻이 없다 — 한 바이트 스칼라 자리로 둔다. «낱말 둘짜리 타입 = 태그 값 한 칸» 으로
                //   두면 그 actor 가 빠른 경로에 못 실려(check-tagged 1101 → 1265, 실측) 얼로케이터 op 전부가 느려진다.
                if (capk_) { boxed_ = false; sz = 1; }
                if (boxed_) sz = 0;
                if (!sz) { s->viewable = false; sz = 8; }
                s->f[s->nf].boxed = boxed_;
                s->f[s->nf].capkind = capk_;
                s->f[s->nf].name = fld->kids[0]->tok.lex;
                s->f[s->nf].size = sz;
                // ★★★ **액터 상태 필드의 `sidx` 가 안 세워지고 있었다** — 0 으로 남았고,
                //   0 은 *"중첩 구조체 0번"* 을 뜻한다. 스칼라 필드가 **구조체라고 말하고**
                //   있었던 것이다. 뷰로 읽히면 정수 대신 **안쪽 뷰**가 나온다 —
                //   지금은 액터가 REC 로만 다뤄져서 **조용히 잠복해 있었다.**
                //   (타입 하강이 그것을 밟고서야 드러났다: 액터 핸들러가 **하나도** 안 내려갔다.)
                s->f[s->nf].sidx = -1;
                // ★ 슬라이스 필드면 **원소 폭**을 적어 둔다(RFC-0106 단계 0). 타입 낱말이
                //   `… slice <T> …` 꼴이면 그 `<T>` 의 크기다. 못 읽으면 0(= 모른다).
                s->f[s->nf].elem = 0;
                if (boxed_) {
                    proven_size_t tw = ir_field_tywords(fld);
                    for (proven_size_t z = 1; z + 1 <= tw; z++) {
                        const low_cst_t *w = fld->kids[1 + z - 1];
                        if (is_atom(w) && (veq(w->tok.lex, "option") || veq(w->tok.lex, "result"))) break;   // ★ W-20270102-1514 — 슬라이스를 싼 값이지 슬라이스 칸이 아니다
                        if (!is_atom(w) || !veq(w->tok.lex, "slice")) continue;
                        if (1 + z < fld->nkids && is_atom(fld->kids[1 + z])) {
                            proven_u8str_view_t et_ = fld->kids[1 + z]->tok.lex;
                            s->f[s->nf].elem = ir_field_size(et_);
                            // ★ 원소의 부동·부호도 적는다(2026-10-04) — 빠른 길이 이 칸의 슬라이스를 읽을 때 부호를 늘리거나 부동으로 본다.
                            if (s->f[s->nf].elem)
                                s->f[s->nf].slmeta = (proven_i64)s->f[s->nf].elem | (ir_is_float_ty(et_) ? IR_FLT_BIT : 0) |
                                                     (et_.size && et_.ptr[0] == (proven_u8)'i' ? IR_SGN_BIT : 0);
                        }
                        break;
                    }
                }
                s->f[s->nf].flt = ir_is_float_ty(fld->kids[1]->tok.lex);
                s->f[s->nf].cname = ir_content_word(fld, 1, fld->nkids);   // RFC-0148 S3
                s->f[s->nf].rg = ir_rg_of(pr, fld, 1, fld->nkids);
                s->f[s->nf].off = s->total;
                s->total = (proven_u16)(s->total + sz);
                s->nf++;
            }
        }
        // ★★★ **actor 정책 절** — `mailbox …` · `failure restart …` (RFC-0009 §6.5 문법).
        //   전엔 이 절들이 **검증 없이** 통과했다: `mailbox bounded 0` 도, `mailbox 플럽 9` 도
        //   똑같이 "파싱만 됨" 경고 하나였다 — 뜻 없는 절은 곧 거짓말이다(PRINCIPLES.md §0).
        //   이제 **형태를 강제한다**(틀리면 거절)하고 정책을 **저장한다**. 저장된 capacity 는 런타임에서
        //   **강제된다** — 재진입 in-flight 도, async 대기열(`spawn send`/`drain`)도 바운드한다(VM·네이티브).
        //   아직 없는 건 회복 가능한 backpressure(`try send`)와 진짜 동시 배달뿐. 여기서 하는 건
        //   **절을 real 로 만드는 것**(파싱 시 형태 확정 + 저장)이다.
        #define ACTOR_ERR(codestr, msgstr, ln) do {                                            \
            low_diag_t d_ = { .sev = LOW_SEV_ERROR, .code = (codestr), .msg = (msgstr),        \
                              .line = (proven_u32)(ln), .col = 0 };                            \
            (void)proven_array_push(&ir->diags, &d_); ir->ok = false; } while (0)
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *cl = blk->kids[j];
            if (cl->kind != LOW_CST_FORM || !cl->nkids || !is_atom(cl->kids[0])) continue;
            proven_u8str_view_t hh = cl->kids[0]->tok.lex;
            proven_u32 ln = cl->kids[0]->tok.line;
            if (veq(hh, "mailbox")) {
                if (s->mailbox_kind) { ACTOR_ERR("E-ACTOR-MAILBOX",
                    "an actor declares `mailbox` twice — one mailbox policy per actor", ln); continue; }
                if (cl->nkids < 2 || !is_atom(cl->kids[1])) { ACTOR_ERR("E-ACTOR-MAILBOX",
                    "`mailbox` needs a policy: `mailbox bounded <N>` or `mailbox unbounded`", ln); continue; }
                proven_u8str_view_t sub = cl->kids[1]->tok.lex;
                if (veq(sub, "bounded")) {
                    proven_i64 cap;
                    if (cl->nkids < 3 || !is_atom(cl->kids[2]) || !ir_int_lit(cl->kids[2]->tok.lex, &cap)
                        || cap <= 0) {
                        ACTOR_ERR("E-ACTOR-MAILBOX",
                            "`mailbox bounded` needs a POSITIVE integer capacity — a mailbox of 0 "
                            "can hold nothing, so the actor could never receive a message", ln);
                        continue;
                    }
                    s->mailbox_kind = 1; s->mailbox_cap = cap;
                } else if (veq(sub, "unbounded")) {
                    // ★★★ **`unbounded` 는 지금 거절한다** (2026-07-17, 사용자 결정 B) — 구현 현실에
                    //   정직하려면. async 큐는 실제로 **고정 풀**(lw_ambox[4096])이라 진짜로 자라지
                    //   못하고, 차면 트랩한다. 그러니 "unbounded" 는 반쯤 거짓이다 — 무한이라 말하며
                    //   4096 에서 캡·트랩. RFC-0009 D5 는 unbounded ⇒ alloc 효과(cost-visible) + (RFC-0043
                    //   D1) allocator capability 를 요구하는데, 큐가 진짜로 자라지 않으니 그 capability 는
                    //   **안 쓰는 권한을 요구하는 또 다른 반쪽 거짓**이 된다. ⇒ **닿을 수 없는 약속은
                    //   거절한다**(`bounded 0` 을 거절한 그 규율). 진짜 성장(allocator 스레딩)이 오면 그때 연다.
                    ACTOR_ERR("E-ACTOR-MAILBOX",
                        "`mailbox unbounded` is not accepted yet — and refusing it is the honest thing. "
                        "The async queue is a FIXED pool under the hood, so it cannot actually grow "
                        "without bound: it would cap and trap, which is not `unbounded` at all. RFC-0009 "
                        "says an unbounded mailbox must expose an `alloc` effect and (RFC-0043) carry an "
                        "allocator capability — but a queue that never really allocates would be demanding "
                        "a permission it never uses. Use `mailbox bounded N` (fully enforced, with `try "
                        "spawn send` for recoverable backpressure) until real, allocator-backed growth lands", ln);
                } else {
                    ACTOR_ERR("E-ACTOR-MAILBOX",
                        "unknown `mailbox` policy — it must be `bounded <N>` (`unbounded` is recognized "
                        "but not accepted yet — the queue is a fixed pool and cannot truly grow)", ln);
                }
            } else if (veq(hh, "failure")) {
                if (s->failure_policy) { ACTOR_ERR("E-ACTOR-FAILURE",
                    "an actor declares `failure` twice — one restart policy per actor", ln); continue; }
                if (cl->nkids < 3 || !is_atom(cl->kids[1]) || !veq(cl->kids[1]->tok.lex, "restart")
                    || !is_atom(cl->kids[2])) {
                    ACTOR_ERR("E-ACTOR-FAILURE",
                        "`failure` needs a restart policy: `failure restart max <N> [within <D> <unit>]`, "
                        "`failure restart never`, or `failure restart always`", ln);
                    continue;
                }
                proven_u8str_view_t pol = cl->kids[2]->tok.lex;
                if (veq(pol, "max")) {
                    proven_i64 mx;
                    if (cl->nkids < 4 || !is_atom(cl->kids[3]) || !ir_int_lit(cl->kids[3]->tok.lex, &mx)
                        || mx <= 0) {
                        ACTOR_ERR("E-ACTOR-FAILURE",
                            "`failure restart max` needs a POSITIVE restart count", ln);
                        continue;
                    }
                    s->failure_policy = 1; s->failure_max = mx;
                    // ★ 선택적 `within <D> <unit>` — 값은 초로 싣되, 결정적 클럭이 없어 **창(window) 의
                    //   강제는 아직**이다(그 사실은 체커가 W-NOT-YET 로 정직하게 말한다).
                    if (cl->nkids == 4) {
                        /* `max N` 만 — 창 없음, 정상 */
                    } else if (cl->nkids == 7 && is_atom(cl->kids[4]) && veq(cl->kids[4]->tok.lex, "within")
                               && is_atom(cl->kids[5]) && is_atom(cl->kids[6])) {
                        proven_i64 dur;
                        if (!ir_int_lit(cl->kids[5]->tok.lex, &dur) || dur <= 0) {
                            ACTOR_ERR("E-ACTOR-FAILURE",
                                "`within` needs a positive duration, e.g. `within 60 seconds`", ln);
                            continue;
                        }
                        proven_u8str_view_t unit = cl->kids[6]->tok.lex;
                        proven_i64 mul = veq(unit, "second") || veq(unit, "seconds") ? 1
                                       : veq(unit, "minute") || veq(unit, "minutes") ? 60
                                       : veq(unit, "hour")   || veq(unit, "hours")   ? 3600 : -1;
                        if (mul < 0) {
                            ACTOR_ERR("E-ACTOR-FAILURE",
                                "unknown `within` time unit — use seconds, minutes, or hours", ln);
                            continue;
                        }
                        s->failure_within = dur * mul;
                    } else {
                        ACTOR_ERR("E-ACTOR-FAILURE",
                            "malformed `failure restart max` — expected `max <N>` "
                            "optionally followed by `within <D> <unit>`", ln);
                    }
                } else if (veq(pol, "never")) {
                    s->failure_policy = 2;
                } else if (veq(pol, "always")) {
                    s->failure_policy = 3;
                } else {
                    ACTOR_ERR("E-ACTOR-FAILURE",
                        "unknown restart policy — use `max <N>`, `never`, or `always`", ln);
                }
            }
        }
        #undef ACTOR_ERR
        if (s->nf) ir->nstructs++;
    }
}

// ★★★★★ **`segments T` — 조각 여럿을 한 값으로** (RFC-0104 §8-8, 소유자 서명 2026-08-29).
//
//   왜 언어가 아는가: 오늘 `slice (slice u8)` 은 **선언만 되고 원소를 못 꺼낸다**
//   (`E-TYPE-LET`, 실측). 그래서 조각 여럿을 값으로 못 들고, FFI 로는 조각마다 한 번씩만
//   나갈 수 있다 — `writev` 1 회 12 ms 대 `write` 64 회 339 ms, **28 배**다.
//
//   ★ 그런데 **새 옵코드는 하나도 안 만든다**: 뷰는 *백업 슬라이스* 와 *(at, n) 서술자
//     슬라이스* 두 칸이고, 그 둘을 드는 그릇은 이미 있다(슬라이스 필드를 든 구조체 —
//     `pool.block_pool` 이 그 증인이다). 그래서 여기서 **그 구조체를 컴파일러가 등록**하고,
//     세 op 은 `make`·`field`·`len`·`index`·`subslice` 로 **탈설탕**된다.
//   ☞ 그러므로 이 기능이 IR·VM·C 백엔드에 더한 것은 **0** 이다. 표면만 늘었다.
//   ★ 그리고 **쓰는 단위에만** 등록한다. 처음엔 늘 등록했더니 `segments` 를 한 번도
//     안 쓰는 프로그램의 구조체 수가 하나씩 늘어 단위 시험 둘이 붉어졌다
//     (`ir.nstructs == 1` 을 기대하던 자리). ☞ *안 쓰는 프로그램에는 있지도 않아야 한다.*
static bool ir_segments_struct(low_ir_t *ir, const low_parse_result_t *pr) {
    if (ir->nstructs < ir->cap_structs && ir_unit_mentions(pr, "segments")) {
        low_ir_struct_t *sg = &ir->structs[ir->nstructs];
        *sg = (low_ir_struct_t){ 0 };
        sg->name = proven_u8str_view_from_cstr("segments");
        if (!ir_room_sf(ir, sg)) { ir->ok = false; return false; }   // ★ W-20261210-0931 — 칸 목록(처음 8 칸)을 잡는다
        sg->f[0].name = proven_u8str_view_from_cstr("back");
        sg->f[0].size = 0; sg->f[0].boxed = true; sg->f[0].sidx = -1;
        sg->f[1].name = proven_u8str_view_from_cstr("descs");
        sg->f[1].size = 0; sg->f[1].boxed = true; sg->f[1].sidx = -1;
        // ★ 2026-11-01 (W-20261101-1150) — 두 칸의 **원소 폭**(백업은 바이트 · 서술자는 u64 의 (at, n) 쌍 — `segview` 가 그렇게 읽는다).
        //   이 칸은 빠른 경로만 읽는다(원소 폭을 모르면 그 구조체를 받는 op 이 태그 경로였다 — `segview` 다섯). VM 의 뜻은 그대로다.
        sg->f[0].elem = 1; sg->f[1].elem = 8;
        sg->nf = 2;
        sg->viewable = false;     // 슬라이스를 드는 그릇은 바이트 배치가 없다
        sg->total = 0;
        ir->nstructs++;
    }
    return true;
}

// pass 0: enums (variant names) + slice-like type aliases + struct layouts
static void ir_type_decls(low_ir_t *ir, ir_ctx_t *mod, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_STRUCT && is_atom(f->kids[1]) &&
            f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK && ir->nstructs < ir->cap_structs) {
            low_ir_struct_t *s = &ir->structs[ir->nstructs];
            s->name = f->kids[1]->tok.lex;
            const low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j < blk->nkids; j++) {
                const low_cst_t *fld = blk->kids[j];
                if (fld->kind != LOW_CST_FORM || fld->nkids < 2 || !is_atom(fld->kids[0])) continue;
                // ★ `satisfies <trait> .` 는 **필드가 아니라 주장**이다(RFC-0026). 배치에 안 들어간다.
                if (fld->kids[0]->tok.kw == LOW_KW_SATISFIES) continue;
                // ★★★ `mmio <base> .` — **레지스터 블록의 기저 주소**(RFC-0042 D2). 의사 필드다.
                if (veq(fld->kids[0]->tok.lex, "mmio")) {
                    proven_i64 base = 0;
                    if (is_atom(fld->kids[1]) && ir_int_lit(fld->kids[1]->tok.lex, &base)) {
                        s->is_mmio = true; s->mmio_base = base;
                    } else {
                        low_diag_t md = { .sev = LOW_SEV_ERROR, .code = "E-MMIO-BASE",
                                          .msg = "`mmio <base> .` needs an integer base address — "
                                                 "the register block is a MAP of the device, and a "
                                                 "map with no origin maps nothing",
                                          .line = fld->line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &md);
                    }
                    continue;
                }
                // ★★★★ `storage reserved .` — **저장소를 링커가 준다**(RFC-0039 §9-2 갈래①). `mmio <base>` 의
                //   형제다: 저쪽은 주소를 **적고**, 이쪽은 주소를 **받는다**. 의사 필드이므로
                //   낱말로 매칭한다 — 키워드 수(43)는 안 늘어난다.
                if (veq(fld->kids[0]->tok.lex, "storage")) {
                    if (is_atom(fld->kids[1]) && veq(fld->kids[1]->tok.lex, "reserved")) s->is_reserve = true;
                    continue;
                }
                if (veq(fld->kids[0]->tok.lex, "layout")) {   // `layout packed .` pseudo-field
                    if (is_atom(fld->kids[1]) && veq(fld->kids[1]->tok.lex, "packed")) s->packed = true;
                    continue;
                }
                if (veq(fld->kids[0]->tok.lex, "align")) {    // `align n .` — RFC-0051 §5.1 contract
                    proven_i64 n = 0;
                    bool from_tgt = false;
                    // ★★★ **정렬은 타깃에게 물어볼 수 있다** (RFC-0104 §8-7, 소유자 결정 7-B).
                    //   `align machine.cache_line .` — 캐시라인 격리를 **이식 가능하게** 적는 길이다.
                    //   그 수는 comptime 상수이므로 여기서 **접힌다**(런타임 조회가 아니다).
                    //   ☞ `comptime` 을 앞에 적어도 같다 — 접기는 이미 그 낱말을 안다.
                    {
                        const low_cst_t *av = fld->kids[1];
                        if (is_atom(av) && veq(av->tok.lex, "comptime") && fld->nkids > 2) av = fld->kids[2];
                        if (is_atom(av)) {
                            bool found = false;
                            proven_i64 mv = ir_machine(av->tok.lex, &found);
                            if (found) { n = mv; from_tgt = true; }
                        }
                    }
                    if (from_tgt && n >= 1 && n <= 4096 && (n & (n - 1)) == 0) {
                        s->align = (proven_u16)n;
                        s->align_from_target = true;
                    } else if (is_atom(fld->kids[1]) && ir_int_lit(fld->kids[1]->tok.lex, &n) &&
                        n >= 1 && n <= 4096 && (n & (n - 1)) == 0) {
                        s->align = (proven_u16)n;
                    } else {
                        low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-UNSUP",
                                         .msg = "align needs a power-of-two byte count",
                                         .line = fld->line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &d);
                        ir->ok = false;
                    }
                    continue;
                }
                if (!ir_room_sf(ir, s)) {   // ★ W-20261210-0931 — 16 → 255(IR_MAXFIELDS) · 칸 목록이 자란다
                    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                                     .msg = "this struct has more fields than the tool can carry "
                                            "(255) — the extra fields used to be DROPPED SILENTLY: "
                                            "the layout came out short and `encode` wrote too few "
                                            "bytes. Refusing is the honest answer",
                                     .line = fld->line, .col = 0 };
                    (void)proven_array_push(&ir->diags, &d);
                    ir->ok = false;
                    continue;
                }
                s->f[s->nf].name = fld->kids[0]->tok.lex;
                // ★ 타입이 몇 낱말인가 — 매개변수를 받는 머리면 표지 전까지 전부 타입이다.
                proven_size_t tw_ = ir_field_tywords(fld);
                bool param_ty_ = tw_ > 1;
                s->f[s->nf].size = is_atom(fld->kids[1]) ? ir_field_size(fld->kids[1]->tok.lex) : 0;
                s->f[s->nf].nolay = false;
                bool aflt_ = false;                                  // ★ 스칼라 별칭 칸 — 바탕의 폭과 갈래(RFC-0147 §7.2)
                if (!s->f[s->nf].size && !param_ty_ && is_atom(fld->kids[1])) {
                    ityp_t at_ = ir_scan_scalar_alias(pr, fld->kids[1]->tok.lex);
                    if (at_.known) { s->f[s->nf].size = (proven_u8)low_int_bytes(at_.bits); s->f[s->nf].nolay = low_int_bytes(at_.bits) * 8u != at_.bits; aflt_ = at_.flt; }
                }
                // ★ RFC-0150 §8-31 — 폭을 적은 열거(`layout uN .`)의 칸은 그 폭으로 바이트에 놓이고 갈래의 번호가 든다
                s->f[s->nf].ename = (proven_u8str_view_t){ 0 };
                if (!s->f[s->nf].size && !param_ty_ && is_atom(fld->kids[1])) {
                    proven_u8 ew_ = low_enum_layout_width(fld->kids[1]->tok.lex);
                    if (ew_) { s->f[s->nf].size = ew_; s->f[s->nf].ename = fld->kids[1]->tok.lex; }
                }
                // ★★ 매개변수 타입 필드는 **바이트 레이아웃이 없다** — 태그 값 한 칸이다.
                //   그래서 `viewable` 이 false 가 되고(아래 자동 계산), view/encode 는 이 구조체를
                //   거절한다. **없는 레이아웃을 있는 척하지 않는다.**
                if (param_ty_) { s->f[s->nf].size = 8; s->f[s->nf].boxed = true; s->viewable = false; }
                else s->f[s->nf].boxed = false;
                // ★ 2026-11-03 (W-20261103-1143) — `root option (owned node) .` 처럼 괄호 마디가 따르는 option 칸도 태그 값 한 칸이다.
                //   타입 낱말을 원자만 세어(ir_field_tywords) 한 낱말로 보았고, 그래서 크기 0 · boxed 아님으로 남아 뒤 칸 `n` 과 같은 자리를
                //   가졌다(바이트를 안 차지했다). `option u8` 과 같은 8 바이트 칸으로 둔다 — 스스로를 품는 칸(bxself, 아래)도 이미 그렇다.
                if (!param_ty_ && tw_ == 1 && fld->nkids > 2 && fld->kids[2]->kind == LOW_CST_GROUP && is_atom(fld->kids[1]) &&
                    (veq(fld->kids[1]->tok.lex, "option") || veq(fld->kids[1]->tok.lex, "result")))
                    { s->f[s->nf].size = 8; s->f[s->nf].boxed = true; s->viewable = false; }
                // ★ 슬라이스 필드면 **원소 폭**을 적어 둔다(RFC-0106 단계 0). 타입 낱말이
                //   `… slice <T> …` 꼴이면 그 `<T>` 의 크기다. 0 = 슬라이스가 아니거나 모른다.
                //   ☞ 아무 동작도 안 바꾼다 — **나르기만** 한다. `boxed` 는 *"바이트 표현이
                //     없다"* 만 말했고 **무엇의 슬라이스인지**는 안 말했다. 표현을 옮기려면
                //     스트라이드를 알아야 한다.
                s->f[s->nf].elem = 0;
                s->f[s->nf].slmeta = 0;
                if (param_ty_)
                    for (proven_size_t z = 1; z < tw_; z++) {
                        const low_cst_t *w_ = fld->kids[z];
                        if (is_atom(w_) && (veq(w_->tok.lex, "option") || veq(w_->tok.lex, "result"))) break;   // ★ W-20270102-1514 — 슬라이스를 싼 값이지 슬라이스 칸이 아니다
                        if (!is_atom(w_) || !veq(w_->tok.lex, "slice")) continue;
                        if (z + 1 < fld->nkids && is_atom(fld->kids[z + 1])) {
                            proven_u8str_view_t et_ = fld->kids[z + 1]->tok.lex;
                            s->f[s->nf].elem = ir_field_size(et_);
                            // ★ RFC-0135 D13 — 원소가 크기 있는 수·bool 이면 (주소, 길이) 로 바이트에 담을 수 있다
                            proven_u8 es_ = veq(et_, "bool") ? 1 : s->f[s->nf].elem;
                            if (es_) s->f[s->nf].slmeta = (proven_i64)es_ | (ir_is_float_ty(et_) ? IR_FLT_BIT : 0) |
                                                          (et_.size && et_.ptr[0] == (proven_u8)'i' ? IR_SGN_BIT : 0);
                        }
                        break;
                    }
                s->f[s->nf].sidx = -1;
                s->f[s->nf].arrn = 0; s->f[s->nf].arresz = 0; s->f[s->nf].arrmeta = 0;
                if (param_ty_ && is_atom(fld->kids[1]) && veq(fld->kids[1]->tok.lex, "array") && fld->nkids >= 4 &&
                    is_atom(fld->kids[2]) && is_atom(fld->kids[3])) {             // ★ T2b-3b 배열 칸
                    proven_i64 an = 0; proven_u8 ae = ir_field_size(fld->kids[2]->tok.lex);
                    if (ae && ir_int_lit(fld->kids[3]->tok.lex, &an) && an > 0) {
                        bool aflt = ir_is_float_ty(fld->kids[2]->tok.lex), asgn = fld->kids[2]->tok.lex.size && fld->kids[2]->tok.lex.ptr[0] == (proven_u8)'i';
                        s->f[s->nf].arrn = (proven_u32)an; s->f[s->nf].arresz = ae;
                        s->f[s->nf].arrmeta = (proven_i64)ae | (aflt ? IR_FLT_BIT : 0) | (asgn ? IR_SGN_BIT : 0);
                        s->f[s->nf].elem = ae;
                    }
                }
                // ★ RFC-0155 §8-3 — 배열 안의 배열 칸(`array (array T M) N`): 바이트는 원소 N×M 개의 납작한 배열 칸과 같고(베끼기 · encode ·
                //   C 의 `T f[N*M]` 이 그대로 선다), 읽으면 줄의 나열과 같은 줄 보기다(IR_ROW_BIT · 줄 바이트는 메타의 위 32 비트).
                if (param_ty_ && is_atom(fld->kids[1]) && veq(fld->kids[1]->tok.lex, "array") && fld->nkids >= 4 &&
                    fld->kids[2]->kind == LOW_CST_GROUP && fld->kids[2]->nkids == 1 && is_atom(fld->kids[3])) {
                    // ★ RFC-0155 §8-6 — 줄이 다시 줄이어도 된다(세 겹 이상): 줄 꼴(`ir_row_shape`)이 원소 · 줄 바이트 · 아래 줄 칸을 낸다.
                    proven_i64 an = 0; proven_u8str_view_t lf_ = { 0 }; proven_u64 rb_ = 0; proven_u8 sub_ = 0;
                    bool laid_ = false;
                    if (ir_int_lit(fld->kids[3]->tok.lex, &an) && an > 0 && ir_row_shape(ir, fld->kids[2], &lf_, &rb_, &sub_)) {
                        proven_u8 ae = ir_field_size(lf_);
                        if (ae && (proven_u64)an * (rb_ / ae) <= 0xffffffu) {
                            s->f[s->nf].arrn = (proven_u32)((proven_u64)an * (rb_ / ae)); s->f[s->nf].arresz = ae;
                            s->f[s->nf].arrmeta = ir_row_meta(lf_, rb_, sub_);
                            s->f[s->nf].elem = ae;
                            laid_ = true;
                        }
                    }
                    if (!laid_) {   // ★ 줄 꼴 표가 찼거나(IR_ROWSH_MAX) 줄이 16 MiB 를 넘으면 — 칸을 배열이 아닌 채로 두면 배치가 조용히 틀린다
                        low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                                         .msg = "this array-of-arrays field cannot be laid out — a row is at most 16 MiB, the field at most "
                                                "16 Mi elements, and one program has at most 255 shapes of rows of rows (RFC-0155 §8-6)",
                                         .line = fld->line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &d);
                        ir->ok = false;
                    }
                }
                s->f[s->nf].tyname = is_atom(fld->kids[1]) ? fld->kids[1]->tok.lex : (proven_u8str_view_t){0};
                s->f[s->nf].cname = ir_content_word(fld, 1, fld->nkids);   // RFC-0148 S2
                s->f[s->nf].rg = ir_rg_of(pr, fld, 1, fld->nkids);
                // ★ **중첩 구조체** — 필드의 타입이 이미 선언된 구조체면 그 레이아웃을 쓴다.
                //   (앞에서 선언된 것만 — 순환 구조체는 크기가 없다.)
                if (!param_ty_ && !s->f[s->nf].size && is_atom(fld->kids[1])) {
                    bool nf2; proven_size_t ni = ir_struct_find(ir, fld->kids[1]->tok.lex, &nf2);
                    if (nf2 && ir->structs[ni].viewable && ir->structs[ni].total) {   // ★ W-20261210-0931 — 255 B 한도를 걷었다(칸 크기 u16)
                        s->f[s->nf].size = ir->structs[ni].total;
                        s->f[s->nf].sidx = (proven_i32)ni;
                    }
                }
                s->f[s->nf].flt = aflt_ || (is_atom(fld->kids[1]) && ir_is_float_ty(fld->kids[1]->tok.lex));
                // ★★ 엔디안 표기 — `big` / `little` (2026-07-13 개명).
                //   그전엔 `be` / `le` 였고, **둘 다 충돌했다**:
                //     `be` = **바인딩 표시자**(`var x be u8 5 .`)와 같은 철자. 위치로만 갈렸다.
                //     `le` = **≤ 비교 연산자**(`requires le a b`)와 같은 철자.
                //   그리고 `le` 는 **아무도 안 읽었다** — `magic u32 le .` 과 `magic u32 zzz .` 가
                //   구별되지 않았다. 리틀엔디안이 **기본값**이라 "동작하는 것처럼" 보였을 뿐이다.
                //   **틀린 이유로 맞는 것**은 맞는 게 아니다(PRINCIPLES.md §0).
                //   이제 `little` 은 **진짜로 읽히고**, 모르는 필드 표기는 **거절한다.**
                s->f[s->nf].be = false;
                s->f[s->nf].perm = FP_RW;
                // ★ 아핀 필드 표식 — 타입 낱말 중 `owned` 가 있으면 이 필드는 소유다(RFC-0044 §9.1).
                s->f[s->nf].owned = false;
                s->f[s->nf].bxself = ir_field_boxself(fld, s->name);   // ★ RFC-0150 §8-12 — `option (owned <나>)`
                s->f[s->nf].bxs1 = 0;
                if (s->f[s->nf].bxself) { s->f[s->nf].owned = true; s->f[s->nf].boxed = true; s->f[s->nf].size = 8; }
                for (proven_size_t y = 1; y < 1 + (tw_ ? tw_ : 1) && y < fld->nkids; y++)
                    if (is_atom(fld->kids[y]) && veq(fld->kids[y]->tok.lex, "owned"))
                        s->f[s->nf].owned = true;
                for (proven_size_t x = 1 + (tw_ ? tw_ : 1); x < fld->nkids; x++) {
                    if (!is_atom(fld->kids[x])) continue;
                    proven_u8str_view_t w = fld->kids[x]->tok.lex;
                    if      (veq(w, "big"))    s->f[s->nf].be = true;
                    else if (veq(w, "little")) s->f[s->nf].be = false;
                    // ★★★ **레지스터 권한** (RFC-0042 D3) — 표지 자리를 그대로 쓴다. 새 키워드 0.
                    else if (veq(w, "rw"))     s->f[s->nf].perm = FP_RW;
                    else if (veq(w, "ro"))     s->f[s->nf].perm = FP_RO;
                    else if (veq(w, "wo"))     s->f[s->nf].perm = FP_WO;
                    else if (fld->kids[x]->tok.line > fld->kids[0]->tok.line && is_atom(fld->kids[x - 1])) {
                        // ★ X-0059 — «모르는 표지» 가 **다음 줄**에 있으면 대개 표지가 아니라 다음 칸이다: 윗칸의 점이
                        //   빠져 두 칸이 한 폼이 됐다(`x u64` ⏎ `y u64 .`). 개행은 닫지 않으므로 뜻은 그대로 거절이고,
                        //   진단만 실제 원인을 말한다. 자리는 윗칸 마지막 낱말 바로 뒤 — 점이 들어갈 곳.
                        const low_token_t *lt = &fld->kids[x - 1]->tok;
                        low_diag_t fd = { .sev = LOW_SEV_ERROR, .code = "E-DOT-MISSING",
                                          .msg = "this struct field is not closed — each field ends with its own `.` "
                                                 "(`x u64 .` then `y u64 .`). A newline closes nothing, so the next "
                                                 "field was read as a marker of this one",
                                          .line = lt->line, .col = lt->col + (proven_u32)lt->lex.size };
                        (void)proven_array_push(&ir->diags, &fd);
                        ir->ok = false;
                        break;
                    }
                    else {
                        low_diag_t fd = { .sev = LOW_SEV_ERROR, .code = "E-FIELD-MARK",
                                          .msg = "unknown marker on a struct field — the field markers "
                                                 "are `big`/`little` (byte order) and `rw`/`ro`/`wo` "
                                                 "(register access). Byte order used to be spelled `be`/`le`, which "
                                                 "COLLIDED with "
                                                 "the binding marker `be` and with the `le` (≤) "
                                                 "operator — and `le` was never actually READ: it was "
                                                 "indistinguishable from a typo, and only 'worked' "
                                                 "because little-endian is the default. Being right "
                                                 "for the wrong reason is not being right",
                                          .line = fld->kids[x]->tok.line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &fd);
                        ir->ok = false;
                    }
                }
                s->nf++;
            }
            ir_struct_layout(ir, s);
            // ★★★ **디바이스 레지스터는 한 번에, 폭이 맞게 닿아야 한다** (RFC-0042 D1 · §8-2).
            //   보통 뷰의 필드는 바이트 루프로 읽고 쓴다 — 버퍼에는 그게 옳고 엔디언에 이식성도
            //   있다. 그런데 **레지스터에는 틀리다**: u32 레지스터에 바이트를 네 번 대는 것은 한 번
            //   대는 것과 **다른 일**이고(부분 쓰기가 래치를 반만 흔든다), 정렬이 어긋난 접근은
            //   버스가 아예 거절한다. 그래서 뒤끝이 **폭이 맞는 volatile 접근 하나**로 내리는데,
            //   그러려면 **그렇게 낼 수 있는 배치여야 한다.** 낼 수 없는 배치를 조용히 바이트로
            //   내리면 그것이 바로 이 RFC 가 막으려던 결함이다 ⇒ **선언 자리에서 거절한다.**
            if (s->is_mmio) {
                for (proven_size_t z = 0; z < s->nf; z++) {
                    proven_u16 fz = s->f[z].size;
                    bool width_ok = (fz == 1 || fz == 2 || fz == 4 || fz == 8);
                    if (s->f[z].sidx >= 0 || s->f[z].boxed || !width_ok ||
                        s->f[z].be || (s->f[z].off % fz) != 0) {
                        low_diag_t md = { .sev = LOW_SEV_ERROR, .code = "E-MMIO-FIELD",
                                          .msg = "a register in an `mmio` block must be reachable in "
                                                 "ONE properly-sized access: width 1/2/4/8, naturally "
                                                 "aligned within the block, native byte order, not a "
                                                 "nested struct. This one is not, so the backend could "
                                                 "only reach it byte by byte — and four byte writes to "
                                                 "a 32-bit register are a DIFFERENT EVENT on the bus "
                                                 "than one word write (a half-shaken latch), which is "
                                                 "the exact failure this RFC exists to prevent. "
                                                 "`big`/`little` do not apply: a device register has "
                                                 "the machine's byte order, not the wire's (RFC-0042 D1)",
                                          .line = f->kids[1]->tok.line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &md);
                        ir->ok = false;
                    }
                }
            }
            // ★★★★★ **타깃마다 달라지는 정렬은 공개 ABI 로 못 나간다** (RFC-0104 §8-7,
            //   소유자 결정 2026-08-28). `align machine.cache_line .` 로 정렬한 구조체는
            //   **타깃마다 레이아웃이 다르다**. 그것이 `export` 로 밖에 나가면 — 헤더를 받아
            //   가는 C 쪽은 그 사실을 모른 채 **한 레이아웃을 가정한다**. 조용히 어긋난다.
            //   ⇒ 내부 배치에는 마음껏 쓰고, **경계에서는 리터럴만** 쓴다.
            //   ☞ 헤더와 바이너리가 같은 타깃에서 나왔다는 것을 지금 아무도 안 지킨다 —
            //     그 보장을 게이트로 세우면 그때 이 금지를 다시 볼 수 있다.
            if (s->align_from_target && f->is_export) {
                low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-ABI-TARGET-ALIGN",
                                 .msg = "an EXPORTED type cannot take its alignment from the target "
                                        "(`align machine.cache_line`) — its layout would differ per "
                                        "target while the header a C caller reads assumes ONE layout, "
                                        "so the two drift silently. Use a literal `align N .` on the "
                                        "boundary type, or keep the target-aligned type INTERNAL and "
                                        "convert at the edge (RFC-0104 §8-7)",
                                 .line = f->line, .col = 0 };
                (void)proven_array_push(&ir->diags, &d);
                ir->ok = false;
            }
            ir->nstructs++;
        }
        if (kw == LOW_KW_ENUM && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            const low_cst_t *blk = f->kids[f->nkids - 1];
            // ★ enum 타입 이름 = `enum <name>` 의 name (kids[1]); 페이로드 필드가 자기 타입을
            //   값으로 담으면 무한 크기라 거절한다(RFC-0080 §4.2, 재귀는 owned/인덱스 경유).
            proven_u8str_view_t ename = (f->nkids >= 2 && is_atom(f->kids[1]))
                                            ? f->kids[1]->tok.lex : (proven_u8str_view_t){0};
            proven_i64 next_num = 1;   // ★ 갈래의 번호 — 첫 갈래 1, 적지 않으면 앞 + 1, `ga 11 .` 이면 11(검사층이 오름 · 정수임을 본다)
            for (proven_size_t j = 0; j < blk->nkids; j++)
                if (blk->kids[j]->kind == LOW_CST_FORM && blk->kids[j]->nkids >= 1 &&
                    is_atom(blk->kids[j]->kids[0])) {
                    const low_cst_t *vf = blk->kids[j];
                    IR_LIMIT(ir, mod->nenumv >= mod->cap_enumv, "enum variants");
                    if (mod->nenumv >= mod->cap_enumv) continue;
                    proven_size_t vi = mod->nenumv++;
                    mod->enumv[vi] = vf->kids[0]->tok.lex;
                    mod->enum_owner[vi] = ename;
                    if (vf->nkids == 2 && is_atom(vf->kids[1]) && vf->kids[1]->tok.kind == LOW_TOK_NUMBER) {
                        proven_i64 nv = 0;
                        if (ir_int_lit(vf->kids[1]->tok.lex, &nv)) next_num = nv;
                    }
                    mod->enum_num[vi] = next_num++;
                    // 나머지 kids = (필드이름, 필드타입) 쌍. 홀수/초과는 방어적으로 자른다.
                    // ★ 페이로드 타입은 **한 낱말**이어야 한다(스칼라나 인덱스 이름). 변형 한 줄에는
                    //   필드 구분자가 없어서(`add l u32 r u32 .`) `owned tree`·`slice u8` 같은 **여러
                    //   낱말 타입**은 짝-파서가 조용히 오해석했다(→ E-ENUM-ARITY 오진 또는 낱말 유실).
                    //   그런 머리를 만나면 **정확한 유예 진단**을 낸다: owned 박스 재귀(RFC-0080 §4.6
                    //   증분 4)는 변형 단위 부분이동/drop(RFC-0044 §9)이 걸린 후속이고, `slice`/`ref`
                    //   같은 여러 낱말 타입은 아직 페이로드로 못 쓴다 — 재귀는 **인덱스**(`u32`)로 끊어라.
                    proven_u8 np = 0;
                    mod->enum_pname[vi] = mod->enum_pfn + mod->nenumpf; mod->enum_pty[vi] = mod->enum_pft + mod->nenumpf;   // ★ W-20261210-0931
                    if ((vf->nkids - 1) / 2 > IR_MAXENUMPF) {
                        ir_diag(mod, "E-IR-LIMIT", "this enum variant has more than 255 payload fields (IR_MAXENUMPF)", vf->line);
                        ir->ok = false;
                    }
                    for (proven_size_t t = 1; t + 1 < vf->nkids && np < IR_MAXENUMPF && mod->nenumpf + np < mod->cap_enumpf; t += 2) {
                        if (!is_atom(vf->kids[t]) || !is_atom(vf->kids[t + 1])) break;
                        proven_u8str_view_t fty = vf->kids[t + 1]->tok.lex;
                        if (veq(fty, "owned") || veq(fty, "ref") || veq(fty, "mut_ref") ||
                            veq(fty, "mut") || veq(fty, "slice") || veq(fty, "vec") ||
                            veq(fty, "mask") || veq(fty, "option") || veq(fty, "result") ||
                            veq(fty, "map")) {
                            ir_diag(mod, "E-ENUM-PAYLOAD",
                                    "an enum-variant payload type must be a SINGLE word today (a scalar "
                                    "like `u32`, or an index into a node arena). A multi-word type "
                                    "(`owned <t>`, `slice <t>`, `ref <t>`, `option <t>`, ...) cannot be "
                                    "written here: the single-line variant grammar has no per-field "
                                    "delimiter, so its words cannot be told apart. `owned`-box recursion "
                                    "(RFC-0080 §4.6 increment 4) is deferred — it needs variant-scoped "
                                    "partial-move/drop (RFC-0044 §9). Break recursion with an INDEX (`u32`) "
                                    "into a `slice <node>` arena instead (RFC-0080 §5)",
                                    vf->line);
                            ir->ok = false;
                            break;
                        }
                        // ★ 직접 자기포함(값) = 무한 크기 (RFC-0080 §4.2). owned/인덱스로 끊으라.
                        if (ename.size && proven_u8str_view_eq(fty, ename)) {
                            ir_diag(mod, "E-ENUM-INFINITE",
                                    "an enum variant cannot embed its OWN type BY VALUE — the size "
                                    "would be infinite. Recursion must go through indirection: an "
                                    "index into a node arena (e.g. `u32`) or an `owned` box (RFC-0080 §4.2)",
                                    vf->line);
                            ir->ok = false;
                        }
                        mod->enum_pname[vi][np] = vf->kids[t]->tok.lex;
                        mod->enum_pty[vi][np]   = fty;
                        np++;
                    }
                    mod->enum_np[vi] = np; mod->nenumpf += np;
                }
            // ★★★ **페이로드 enum 을 struct 로도 등록** (RFC-0080 아레나) — 슬라이스 원소가
            //   되려면 레이아웃이 필요하다. fat-struct: `$t`(태그 u32) + 변형들의 유니크 페이로드
            //   필드. 그래야 `slice node` 가 struct-array 로 잡혀 aggregate-store·뷰-읽기가 돈다.
            //   페이로드 없는 enum(전부 np==0)은 등록 안 함 — 변형=정수 인덱스로 기존 불변.
            {
                bool has_payload = false;
                for (proven_size_t vi = 0; vi < mod->nenumv; vi++)
                    if (proven_u8str_view_eq(mod->enum_owner[vi], ename) && mod->enum_np[vi] > 0) { has_payload = true; break; }
                if (has_payload && ename.size && ir->nstructs < ir->cap_structs) {
                    low_ir_struct_t *s = &ir->structs[ir->nstructs];
                    memset(s, 0, sizeof *s);
                    s->name = ename; s->viewable = true; s->align = 1;
                    static const proven_byte_t ENUM_TAGF[2] = { '$', 't' };
                    if (!ir_room_sf(ir, s)) { ir->ok = false; continue; }   // 첫 칸 — 메모리가 없을 때뿐(단위는 거절된다)
                    s->f[s->nf].name = (proven_u8str_view_t){ ENUM_TAGF, 2 };
                    s->f[s->nf].size = 4; s->f[s->nf].sidx = -1; s->f[s->nf].off = s->total; s->f[s->nf].vmask = 0xffffffffu;
                    s->total = (proven_u16)(s->total + 4); s->nf++;
                    // ★ 2026-11-04 (W-20261104-0013 O4) — 갈래 순번(vmask 의 비트)과 `$t` 의 값(단위 전체의 갈래 번호 = vbase + 순번).
                    //   한 열거의 갈래 번호는 이어져 있어야 하고(선언 차례로 붙는다), 같은 이름의 칸은 갈래마다 같은 타입이어야 빠른 경로가 연다.
                    unsigned lv_ = 0; bool pen_ok_ = true; proven_size_t vb_ = 0;
                    for (proven_size_t vi = 0; vi < mod->nenumv; vi++) {
                        if (!proven_u8str_view_eq(mod->enum_owner[vi], ename)) continue;
                        if (lv_ == 0) vb_ = vi; else if (vi != vb_ + lv_) pen_ok_ = false;
                        const unsigned bit_ = lv_ < 32 ? 1u << lv_ : 0u; lv_++;
                        for (proven_u8 fp = 0; fp < mod->enum_np[vi]; fp++) {
                            bool seen = false;   // 같은 이름 = 같은 슬롯(변형 간 공유). 슬롯을 겹치지 않고 이어 붙이는 fat-struct.
                            for (proven_size_t z = 0; z < s->nf; z++)
                                if (proven_u8str_view_eq(s->f[z].name, mod->enum_pname[vi][fp])) {
                                    seen = true; s->f[z].vmask |= bit_;
                                    if (!proven_u8str_view_eq(s->f[z].cname, mod->enum_pty[vi][fp])) pen_ok_ = false;   // 갈래마다 다른 타입의 같은 이름
                                    break;
                                }
                            if (seen) continue;
                            if (!ir_room_sf(ir, s)) {   // ★ W-20261210-0931 — 전엔 16 칸에서 남은 갈래의 칸을 말없이 버렸다
                                low_diag_t d_ = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT", .msg = "the payloads of this enum need more than 255 fields side by side (IR_MAXFIELDS)", .line = 0, .col = 0 };
                    (void)proven_array_push(&ir->diags, &d_); ir->ok = false;
                                break;
                            }
                            s->f[s->nf].vmask = bit_;
                            s->f[s->nf].cname = mod->enum_pty[vi][fp];   // ★ 칸의 타입 낱말 — 부호 있는 칸(`i16`)을 바이트에서 읽을 때 부호를 늘린다(low_sfield_sgn)
                            proven_u8 sz = ir_field_size(mod->enum_pty[vi][fp]);
                            if (!sz) { s->viewable = false; sz = 8; }
                            s->f[s->nf].name = mod->enum_pname[vi][fp];
                            s->f[s->nf].size = sz; s->f[s->nf].sidx = -1;
                            s->f[s->nf].flt = ir_is_float_ty(mod->enum_pty[vi][fp]);
                            s->f[s->nf].off = s->total;
                            s->total = (proven_u16)(s->total + sz); s->nf++;
                        }
                    }
                    if (lv_) vb_ = (proven_size_t)ir_variant_tag(mod, (proven_i64)vb_);   // D7 — 제네릭 열거형의 인스턴스는 틀의 첫 인스턴스의 꼬리표를 쓴다
                    if (lv_ <= 32 && pen_ok_ && vb_ < 0xffff) { s->is_penum = true; s->nvar = (proven_u8)lv_; s->vbase = (proven_u16)vb_; }
                    ir->nstructs++;
                }
            }
        } else if ((kw == LOW_KW_TYPE || kw == LOW_KW_NEWTYPE) && f->nkids >= 3 && is_atom(f->kids[1]) && is_atom(f->kids[2])) {
            // ★ `is` 를 없앴다 ⇒ 대상은 kids[2] 다 (`type <name> <type> .`).
            //   ★ newtype 도 여기서 별칭으로 등록한다 — **런타임 표현은 base 와 동일**(명목 구별은
            //     타입검사에서만). 그래야 파라미터·지역·필드·cast 가 base 레이아웃/검사를 얻는다.
            {   // ★ `bool` 의 별칭(낱개 · 나열)을 따로 적는다 — 입구 검사가 이름 뒤의 `bool` 을 본다(별칭의 별칭도)
                proven_u8 bk_ = ir_bool_kind(mod, f, 2, f->nkids);
                if (bk_ && mod->nbool_alias < mod->cap_type) {
                    mod->bool_alias[mod->nbool_alias] = f->kids[1]->tok.lex;
                    mod->bool_akind[mod->nbool_alias++] = bk_;
                }
            }
            if (ir_type_is_slice(mod, f->kids[2]->tok.lex)) {
                IR_LIMIT(ir, mod->nalias >= mod->cap_type, "type aliases");
                if (mod->nalias < mod->cap_type) {
                    mod->alias_ebits[mod->nalias] = 255;
                    if (f->nkids >= 4 && is_atom(f->kids[3])) {
                        const proven_u8str_view_t e = ir_base_word(pr, f->kids[3]->tok.lex);
                        mod->alias_ebits[mod->nalias] = (veq(e, "u8") || veq(e, "bool")) ? 8 : veq(e, "u16") ? 16
                                                    : veq(e, "u32") ? 32 : veq(e, "u64") ? 64 : veq(e, "usize") ? low_ir_target()->addr_bits
                                                    : veq(e, "i8") ? 108 : veq(e, "i16") ? 116 : veq(e, "i32") ? 132 : veq(e, "i64") ? 164
                                                    : veq(e, "idiff") ? (proven_u8)(100 + low_ir_target()->addr_bits) : 255;
                    }
                    mod->slice_alias[mod->nalias++] = f->kids[1]->tok.lex;
                }
            } else {
                // ★★ **스칼라 별칭도 별칭이다.** 이걸 안 해서 `type h u8 .` 뒤의 파라미터가
                //   **타입 미상**이 됐고, 미상이면 검사가 하나도 안 붙어서 `output u8` 인 op 이
                //   **400 을 반환했다.** `type h range 0 10 .` 은 계약이 통째로 증발했다.
                ityp_t at = ity_of_decl_c(mod, f, 2, f->nkids);
                if (!at.known && f->nkids == 3 && is_atom(f->kids[2])) at = ir_scan_scalar_alias(pr, f->kids[2]->tok.lex);   // 뒤에 선언한 이름의 별칭(`type a b . type b u32 .`)
                if (at.known) {
                    IR_LIMIT(ir, mod->nty_alias >= mod->cap_type, "type aliases");
                    if (mod->nty_alias < mod->cap_type) {
                        mod->ty_alias[mod->nty_alias] = f->kids[1]->tok.lex;
                        mod->ty_alias_ty[mod->nty_alias] = at;
                        mod->nty_alias++;
                    }
                    // ★★★ **생 포인터 newtype 이면 그 이름을 따로 든다** (RFC-0068 S4 · C1) —
                    //   `newtype cstr unsafe_ptr u8` 의 코어 낱말이 `unsafe_ptr` 다. 표현은 u64(위)지만
                    //   extern 출력이 이 이름이면 프로토타입 반환은 `const char *` 여야 한다.
                    if (is_atom(f->kids[2]) && veq(f->kids[2]->tok.lex, "unsafe_ptr")
                        && mod->nptr_alias < mod->cap_type)
                        mod->ptr_alias[mod->nptr_alias++] = f->kids[1]->tok.lex;
                }
            }
        }
    }
}

// pass 1: op 마다 머리를 읽는다 — 이름 · 매개변수 · 출력 · 계약 절. 몸을 내리기 전에 모두 서야 부름을 풀 수 있다.
static void ir_op_heads(low_ir_t *ir, ir_ctx_t *mod, const low_parse_result_t *pr, proven_allocator_t work, const ir_opf_t *opf, proven_size_t nops) {
    for (proven_size_t i = 0; i < nops; i++) {
        const low_cst_t *f = opf[i].f;
        low_kw_t kw = f->kids[0]->tok.kw;
        low_ir_def_t *d = &ir->defs[ir->ndefs++];
        d->name = f->kids[1]->tok.lex;
        d->owner_mod = opf[i].owner;        // ★ 출처를 싣는다 (RFC-0060 재개 · 단계 U 슬라이스 ①)
        d->is_calc = (kw != LOW_KW_PROC);
        d->is_test = (kw == LOW_KW_TEST);   // ★ 파라미터도 계약도 없다 — 몸통뿐이다.
        d->isr_vector = -1; d->isr_priority = -1;
        // ★★★ **`vector N .` / `priority P .`** (RFC-0042 D5) — 이 절이 op 을 ISR 로 만든다.
        //   여기서 IR 로 옮겨야 뒤끝이 **벡터 테이블**을 낼 수 있다(§8-4).
        for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
            if (!is_atom(f->kids[j]) || !is_atom(f->kids[j + 1])) continue;
            proven_i64 nv;
            if (veq(f->kids[j]->tok.lex, "vector") &&
                ir_int_lit(f->kids[j + 1]->tok.lex, &nv) && nv >= 0 && nv < 496)
                d->isr_vector = (proven_i32)nv;
            else if (veq(f->kids[j]->tok.lex, "priority") &&
                     ir_int_lit(f->kids[j + 1]->tok.lex, &nv) && nv >= 0 && nv < 256)
                d->isr_priority = (proven_i32)nv;
        }
        if (low_is_par_wrap(d->name)) d->par_wrap = true;   // RFC-0163
        // ★★★ R2 — `parallel <s> split .` / `reduce <acc> <op> .`
        for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
            if (!is_atom(f->kids[j]) || !is_atom(f->kids[j + 1])) continue;
            if (veq(f->kids[j]->tok.lex, "parallel")) {
                // ★ 그 이름이 **몇 번째 파라미터인가** — 헤더에게 묻는다(DECISION-0015).
                //   전엔 여기도 `kids[q+1]` 을 이름으로 잡았다 — `input comptime s slice u8 .`
                //   이면 이름이 **`comptime`** 이 되어 **parallel 이 아무것도 못 찾는다.**
                low_op_header_t ph = low_op_header(f);
                for (proven_size_t q = 0; q < ph.np; q++)
                    if (proven_u8str_view_eq(ph.p[q].name, f->kids[j + 1]->tok.lex)) {
                        d->is_par = true; d->par_param = (proven_u8)q;
                    }
                proven_i64 pm;
                if (j + 4 < f->nkids && is_atom(f->kids[j + 3]) && veq(f->kids[j + 3]->tok.lex, "min") && is_atom(f->kids[j + 4]) &&
                    ir_int_lit(f->kids[j + 4]->tok.lex, &pm) && pm > 0) d->par_min = (proven_u64)pm;
                const low_cst_t *bd = f->kids[f->nkids - 1];
                if (bd && bd->kind == LOW_CST_BLOCK && bd->nkids >= 1 && bd->nkids <= 2) {
                    const low_cst_t *s0 = bd->kids[0];
                    while (s0 && s0->kind == LOW_CST_GROUP && s0->nkids == 1) s0 = s0->kids[0];
                    if (s0 && s0->kind == LOW_CST_FORM && s0->nkids >= 2 && is_atom(s0->kids[0]) && s0->kids[0]->tok.kw == LOW_KW_RETURN) {
                        s0 = s0->kids[1];
                        while (s0 && s0->kind == LOW_CST_GROUP && s0->nkids == 1) s0 = s0->kids[0];
                    }
                    if (s0 && s0->kind == LOW_CST_FORM && s0->nkids >= 3 && is_atom(s0->kids[0]) && veq(s0->kids[0]->tok.lex, "bulk"))
                        d->par_bulk = true;
                }
            } else if (veq(f->kids[j]->tok.lex, "reduce") && j + 2 < f->nkids &&
                       is_atom(f->kids[j + 2])) {
                proven_u8str_view_t ro = f->kids[j + 2]->tok.lex;
                d->red_op = veq(ro, "add") ? 1 : veq(ro, "min") ? 3 : veq(ro, "max") ? 4
                          : veq(ro, "bit_and") ? 5 : veq(ro, "bit_or") ? 6 : veq(ro, "bit_xor") ? 7
                          : veq(ro, "wrap_add") ? 8 : veq(ro, "wrap_mul") ? 9 : 0;
            } else if (veq(f->kids[j]->tok.lex, "schedule") &&
                       veq(f->kids[j + 1]->tok.lex, "explore_interleavings")) {
                // ★★★ RFC-0009 D6 — 이 test 를 interleaving 오라클에 태운다(K-정준 순서).
                d->sched_explore = true;
                if (j + 3 < f->nkids && is_atom(f->kids[j + 2])
                    && veq(f->kids[j + 2]->tok.lex, "limit") && is_atom(f->kids[j + 3])) {
                    proven_i64 lim;
                    if (ir_int_lit(f->kids[j + 3]->tok.lex, &lim) && lim > 0 && lim < 65536)
                        d->sched_limit = (proven_u16)lim;   // A 는 참고만 — B 가 N-열거로 쓴다
                }
            }
        }
        if (opf[i].sidx >= 0) {
            // ★ actor 핸들러 — **슬롯 0 은 그 인스턴스**(상태 레코드)다.
            //   `send inc to c` 는 그래서 그냥 **호출**이다: inc(c).
            //   ★★ 여기 `continue;` 가 하나 있었고, 그것이 **세 가지를 동시에 망가뜨렸다**:
            //     ① 핸들러의 `input` 절이 **통째로 버려졌다** — 그런데 --check 는 **초록불**이었고,
            //        실행하면 "산술에는 정수가 필요하다"(E-VM-TYPE)고 **산술을 탓했다.**
            //        진실은 *"도구가 네 파라미터를 버려서 n 이 수가 아니다"* 였다(교훈 5: 오진).
            //     ② `ir_iface_hash` 를 건너뛰어 액터 핸들러의 **인터페이스 해시가 0** 이었다 —
            //        내용 주소화가 액터에서 통째로 비어 있었다(SPEC-011).
            //     ③ 그래서 메시지가 **데이터를 실어 나를 수 없었다.**
            //   이제 인자는 **슬롯 1 부터**다. 메시지는 곧 op 호출이다(DECISION-0011).
            d->is_actor = true;
            d->param_struct |= 1u;
            d->param_sidx[0] = (proven_u16)opf[i].sidx;
            d->nparams = 1;
        }
        // ★★★ **op 의 머리는 한 번만 읽는다** (DECISION-0015). 전엔 이 자리가 자기만의 스캐너로
        //   `input` 절을 자르고 `mut` 을 건너뛰었다 — 그리고 **여섯 소비자가 각자** 그랬다.
        //   (low_typecheck 는 이름 한 낱말만 건너뛰어 `comptime`/`mut` 을 **타입에 섞었고**,
        //    low_contract 는 `comptime` 을 **파라미터 이름**으로 잡았다.)
        {
            low_op_header_t h = low_op_header(f);
            d->is_variadic = h.is_variadic;   // ★ 가변인자 C 함수 (RFC-0063 §5)
            if (h.too_many) {
                low_diag_t hd = { .sev = LOW_SEV_ERROR, .code = "E-IR-ARITY",
                                  .msg = "an op declares more parameters than the tool can carry a "
                                         "header for — refusing is the honest answer",
                                  .line = f->line, .col = 0 };
                (void)proven_array_push(&ir->diags, &hd);
                ir->ok = false;
            }
            for (proven_size_t q = 0; q < h.np && q < LOW_MAX_PARAMS; q++) {   // ★ T2b-2: 쓸 수 있는 매개변수
                bool mw = h.p[q].is_mut || h.p[q].is_owned;
                for (proven_size_t z = h.p[q].ts; z < h.p[q].te && !mw; z++)
                    if (is_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "mut_ref")) mw = true;
                if (mw) d->param_mutw |= 1u << (d->nparams + q);
                if (mw && !(h.p[q].is_owned && !h.p[q].is_mut)) d->param_mutx |= 1u << (d->nparams + q);
            }
            for (proven_size_t q = 0; q < h.np; q++) {
                proven_size_t tw = h.p[q].core;   // ★ 타입의 **알맹이** — `mut`/`owned` 도 벗긴 자리
                if (tw < h.p[q].te && is_atom(f->kids[tw])) {
                    proven_u8str_view_t t0 = f->kids[tw]->tok.lex;
                    if (ir_type_is_slice(mod, t0) && d->nparams < LOW_MAX_PARAMS) {
                        d->param_slice |= 1u << d->nparams;
                        // ★ 원소 폭을 적어 둔다 — 백엔드가 **바이트 슬라이스인지** 물어야 한다.
                        // ★ 원소 낱말은 타입 구간의 **다음 원자**다. `te` 를 경계로 쓰면
                        //   `slice u32` 에서 `u32` 를 **못 본다**(구간이 `slice` 에서 끝난다).
                        if (d->nparams < LOW_MAX_PARAMS) {
                            proven_u8 eb = 255;
                            const proven_u8str_view_t ew = tw + 1 < f->nkids && is_atom(f->kids[tw + 1])
                                                           ? ir_base_word(pr, f->kids[tw + 1]->tok.lex) : (proven_u8str_view_t){0};
                            // ★★ **별칭이면 별칭의 폭을 쓴다** — `type graph slice u8 .` 처럼.
                            for (proven_size_t ai2 = 0; ai2 < mod->nalias; ai2++)
                                if (proven_u8str_view_eq(mod->slice_alias[ai2], t0))
                                    eb = mod->alias_ebits[ai2];
                            if (eb == 255 && tw + 1 < f->nkids && is_atom(f->kids[tw + 1])) {
                                const proven_u8str_view_t e = ew;
                                // ★ 2026-10-31 (W-20261031-1610) — `slice bool` 은 한 바이트 0/1 의 나열이다(바이트 슬라이스와 같은 표현) — 빠른 경로가 폭 8 로 나른다
                                eb = (veq(e, "u8") || veq(e, "bool")) ? 8 : veq(e, "i8") ? 108
                                   : veq(e, "u16") ? 16 : veq(e, "u32") ? 32
                                   : veq(e, "u64") ? 64
                                   : veq(e, "i16") ? 116 : veq(e, "i32") ? 132   // 부호형=100+비트(i8=108)
                                   : veq(e, "i64") ? 164
                                   // RFC-0149 L4 — `slice usize` · `slice idiff`: 폭은 대상의 주소 폭이다. 여기서 모르면 그 op 이 통째로
                                   //   태그 경로로 떨어진다(위치만 담는 표를 `slice usize` 로 적은 값이 느린 길이 된다).
                                   : veq(e, "usize") ? low_ir_target()->addr_bits
                                   : veq(e, "idiff") ? (proven_u8)(100 + low_ir_target()->addr_bits) : 255;
                            }
                            d->param_ebits[d->nparams] = eb;
                            if (tw + 1 < f->nkids && is_atom(f->kids[tw + 1])) d->param_esz[d->nparams] = ir_field_size(ew);
                            // ★ 2026-11-01 (W-20261101-1150) — 줄의 나열 `slice (array T M)`: 줄 바이트 · 원소 폭 · 표식을 적는다(빠른 경로의 K_ROWS).
                            if (eb == 255 && tw + 1 < f->nkids && f->kids[tw + 1]->kind == LOW_CST_GROUP && f->kids[tw + 1]->nkids == 1) {
                                const low_cst_t *rf_ = f->kids[tw + 1]->kids[0];
                                proven_i64 rm_ = 0;
                                if (rf_->kind == LOW_CST_FORM && rf_->nkids == 3 && is_atom(rf_->kids[0]) && veq(rf_->kids[0]->tok.lex, "array") &&
                                    is_atom(rf_->kids[1]) && is_atom(rf_->kids[2]) && ir_int_lit(rf_->kids[2]->tok.lex, &rm_) && rm_ > 0) {
                                    const proven_u8str_view_t re_ = ir_base_word(pr, rf_->kids[1]->tok.lex);
                                    const proven_u8 rz_ = veq(re_, "bool") ? 1 : ir_field_size(re_);
                                    if ((rz_ == 1 || rz_ == 2 || rz_ == 4 || rz_ == 8) && rm_ <= 0xffffff / rz_) {
                                        d->param_rowlen[d->nparams] = (proven_u32)(rm_ * rz_);
                                        if (rm_ * rz_ <= 255) d->param_rowb[d->nparams] = (proven_u8)(rm_ * rz_);
                                        d->param_rowe[d->nparams] = rz_;
                                        d->param_rowfl[d->nparams] = ir_is_float_ty(re_) ? 1 : (re_.size && re_.ptr[0] == (proven_u8)'i' && rz_ < 8) ? 2 : 0;
                                    }
                                }
                                // ★ 2026-11-02 (W-20261102-0024 O4) — 줄이 다시 줄이다(`slice (array 3 (array 4 u8))` — 세 겹 이상): 줄 꼴 표의 칸을 적는다.
                                else if (rf_->kind == LOW_CST_FORM && rf_->nkids == 3 && is_atom(rf_->kids[0]) && veq(rf_->kids[0]->tok.lex, "array") &&
                                         !is_atom(rf_->kids[1])) {
                                    proven_u8str_view_t lf_ = {0}; proven_u64 rb3_ = 0; proven_u8 sub3_ = 0;
                                    if (ir_row_shape(ir, rf_, &lf_, &rb3_, &sub3_) && sub3_ && sub3_ <= 63 && rb3_ <= 0xffffff) {
                                        lf_ = ir_base_word(pr, lf_);
                                        const proven_u8 rz_ = veq(lf_, "bool") ? 1 : ir_field_size(lf_);
                                        if (rz_ == 1 || rz_ == 2 || rz_ == 4 || rz_ == 8) {
                                            d->param_rowlen[d->nparams] = (proven_u32)rb3_;
                                            if (rb3_ <= 255) d->param_rowb[d->nparams] = (proven_u8)rb3_;
                                            d->param_rowe[d->nparams] = rz_;
                                            d->param_rowfl[d->nparams] = ir_is_float_ty(lf_) ? 1 : (lf_.size && lf_.ptr[0] == (proven_u8)'i' && rz_ < 8) ? 2 : 0;
                                            d->param_rowsub[d->nparams] = sub3_;
                                        }
                                    }
                                }
                            }
                            // ★ 2026-11-01 (W-20261101-1150) — 부동소수 원소(`slice f32` · `slice f64`)를 적어 둔다. 폭 표(ebits)는 정수 원소만
                            //   말하므로(부동은 255) 빠른 경로가 그 op 을 통째로 태그 경로로 보냈다. 폭은 param_esz 가 안다.
                            if (eb == 255 && tw + 1 < f->nkids && is_atom(f->kids[tw + 1]) &&
                                (veq(ew, "f32") || veq(ew, "f64")))
                                d->param_sflt |= 1u << d->nparams;
                            if (!d->param_esz[d->nparams] && eb != 255) d->param_esz[d->nparams] = (proven_u8)((eb >= 100 ? eb - 100 : eb) / 8);
                            // ★ 원소가 **구조체**면 그 인덱스를 든다(폭 대신).
                            if (eb == 255 && tw + 1 < f->nkids && is_atom(f->kids[tw + 1])) {
                                bool esf; proven_size_t esi =
                                    ir_struct_find(ir, ew, &esf);
                                // ★ 2026-10-31 (W-20261031-1118) — 슬라이스 칸이 있는 구조체는 **그림자 배치**의 번호를 든다: 진입이 그 배치로
                                //   감싸므로(아래 view.array) 빠른 경로의 원소 뷰도 같은 배치여야 한다. 원래 번호는 바이트 배치가 없어 거절됐다.
                                if (esf && !ir->structs[esi].viewable) { proven_i32 sh_ = ir_alloc_shadow(ir, esi); if (sh_ >= 0) esi = (proven_size_t)sh_; }
                                if (esf && d->nparams < LOW_MAX_PARAMS)
                                    d->param_selem[d->nparams] = (proven_u16)(esi + 1);
                            }
                        }
                    }
                    if (d->nparams < LOW_MAX_PARAMS) {
                        const proven_u8 bk_ = ir_bool_kind(mod, f, tw, h.p[q].te);
                        if (bk_ == 1) d->param_bool |= 1u << d->nparams;
                        else if (bk_ == 2) d->param_boolel |= 1u << d->nparams;
                    }
                    if (veq(t0, "cap") && d->nparams < LOW_MAX_PARAMS)
                        d->param_cap |= 1u << d->nparams;   // ★ 능력 = 권리(값이 아니다)
                    if (veq(t0, "unsafe_fn") && d->nparams < LOW_MAX_PARAMS)
                        d->param_ufn |= 1u << d->nparams;   // ★ 콜백 파라미터 — 씨에 함수 포인터로
                    if (veq(t0, "bitset") && d->nparams < LOW_MAX_PARAMS)
                        d->param_bset |= 1u << d->nparams;  // ★ 비트셋 파라미터 (64비트 마스크)
                    if (ir_is_float_ty(t0) && d->nparams < LOW_MAX_PARAMS)
                        d->param_flt |= 1u << d->nparams;   // ★ f64 파라미터를 CLI 가 알아보게
                    if (veq(t0, "f32") && d->nparams < LOW_MAX_PARAMS)
                        d->param_f32 |= 1u << d->nparams;   // ★ 32 비트 — 경계에서 반올림한다 (#83)
                    if ((veq(t0, "u64") || veq(t0, "usize")) && d->nparams < LOW_MAX_PARAMS)
                        d->param_u64 |= 1u << d->nparams;   // ★ 위쪽 절반이 정당한 값이다 (#19·#69)
                    if ((veq(t0, "u128") || veq(t0, "i128")) && d->nparams < LOW_MAX_PARAMS) {
                        d->param_w128 |= 1u << d->nparams;   // ★ RFC-0151 — 명령줄 · 진입에서 128 비트 값으로 짓는다
                        if (veq(t0, "i128")) d->param_w128s |= 1u << d->nparams;
                        else d->param_u64 |= 1u << d->nparams;   // 위쪽 절반이 정당한 값이다(되비출 때 부호 없이)
                    }
                    if (d->nparams < LOW_MAX_PARAMS)                    // ★ cstr 파라미터 → C 로 `const char *` (RFC-0068 S4)
                        for (proven_size_t pa = 0; pa < mod->nptr_alias; pa++)
                            if (proven_u8str_view_eq(mod->ptr_alias[pa], t0)) {
                                // ★ RFC-0137 P3 — cstr 는 **포인터 칸**(바이트 슬라이스)에 산다. 전엔 정수 칸(`long long`)이라 능력 포인터
                                //   기계에서 출처를 잃었다. C 로는 여전히 `const char *` 하나(param_cstr 가 그 갈림을 한다).
                                d->param_cstr |= 1u << d->nparams;
                                d->param_slice |= 1u << d->nparams;
                                d->param_ebits[d->nparams] = 8;
                                break;
                            }
                    if ((veq(t0, "option") || veq(t0, "result")) && d->nparams < LOW_MAX_PARAMS)
                        d->param_opt |= 1u << d->nparams;   // ★ option·result = (태그,값) 쌍
                    // ★ 2026-11-01 (W-20261101-1828) — `option slice <부호 없는 정수>`(앞에 `mut` 가 와도) — 원소 폭을 적는다(빠른 경로의 K_OPTSL)
                    if (veq(t0, "option") && d->nparams < LOW_MAX_PARAMS) {
                        proven_size_t k_ = tw + 1;
                        if (k_ < f->nkids && is_atom(f->kids[k_]) && veq(f->kids[k_]->tok.lex, "mut")) k_++;
                        if (k_ + 1 < f->nkids && is_atom(f->kids[k_]) && is_atom(f->kids[k_ + 1]) && veq(f->kids[k_]->tok.lex, "slice")) {
                            proven_u8str_view_t et_ = f->kids[k_ + 1]->tok.lex;
                            if (veq(et_, "u8")) d->param_optsl[d->nparams] = 1;
                            else if (veq(et_, "u16")) d->param_optsl[d->nparams] = 2;
                            else if (veq(et_, "u32")) d->param_optsl[d->nparams] = 4;
                            else if (veq(et_, "u64")) d->param_optsl[d->nparams] = 8;
                        }
                        // ★ 2026-11-02 (W-20261102-0024 O4) — `option (owned <구조체>)` · `option owned <구조체>`: 그 구조체의 번호를 적는다
                        {
                            const low_cst_t *g_ = k_ < f->nkids ? f->kids[k_] : NULL;
                            while (g_ && !is_atom(g_) && g_->nkids == 1) g_ = g_->kids[0];   // `(owned node)` 은 묶음 하나 안의 마디다
                            proven_u8str_view_t nm_ = { 0 };
                            if (g_ && !is_atom(g_) && g_->nkids == 2 && is_atom(g_->kids[0]) && is_atom(g_->kids[1]) && veq(g_->kids[0]->tok.lex, "owned"))
                                nm_ = g_->kids[1]->tok.lex;
                            else if (g_ && is_atom(g_) && veq(g_->tok.lex, "owned") && k_ + 1 < f->nkids && is_atom(f->kids[k_ + 1]))
                                nm_ = f->kids[k_ + 1]->tok.lex;
                            if (nm_.size) {
                                bool sf_; proven_size_t si_ = ir_struct_find(ir, nm_, &sf_);
                                if (sf_ && si_ < 255) d->param_optsx1[d->nparams] = (proven_u8)(si_ + 1);
                            }
                        }
                    }
                    // ★ W-20270102-1514 — 빠른 경로의 (태그, 값) 쌍은 정수 · 위의 두 모양만 나른다. 나머지를 정수 칸으로 읽어 `option f64` 의 답이
                    //   조용히 틀리고(2.5 → 4612811918334230528) `option <구조체>` 는 멈췄다.
                    if (((d->param_opt >> d->nparams) & 1u) && d->nparams < LOW_MAX_PARAMS && !d->param_optsl[d->nparams] && !d->param_optsx1[d->nparams]
                        && ir_opt_wide(ir, pr, f, tw + 1, h.p[q].te))
                        d->param_optx |= 1u << d->nparams;
                    if (veq(t0, "vec") && d->nparams < LOW_MAX_PARAMS && tw + 2 < f->nkids
                        && is_atom(f->kids[tw + 1]) && is_atom(f->kids[tw + 2])) {
                        // ★ 벡터 파라미터 `vec <t> <n>` — 원소 폭(param_ebits)과 레인 수를 기록한다.
                        proven_u8str_view_t et = f->kids[tw + 1]->tok.lex;
                        proven_u8 vez = ir_field_size(et);
                        proven_i64 vln = 0;
                        if (vez && ir_int_lit(f->kids[tw + 2]->tok.lex, &vln)
                            && vln >= 1 && vln <= 16 && d->nparams < LOW_MAX_PARAMS) {
                            d->param_vec |= 1u << d->nparams;
                            d->param_ebits[d->nparams] = vez;
                            d->param_vlanes[d->nparams] = (proven_u8)vln;
                            // ★ 2026-11-01 (W-20261101-1828) — 레인의 부호 · 부동을 적는다. 빠른 경로는 이것 없이 `vec 4 i16` 매개변수를 무부호로
                            //   접었다(태그 경로에서 부르면 −3 + 1 + 2 + 3 이 «넘침»으로 멈췄다 — VM 3).
                            if (veq(et, "i8") || veq(et, "i16") || veq(et, "i32") || veq(et, "i64")) d->param_vsgn |= 1u << d->nparams;
                            if (veq(et, "f32") || veq(et, "f64")) d->param_vflt |= 1u << d->nparams;
                        }
                    }
                    if (d->nparams < LOW_MAX_PARAMS) {
                        bool sf; proven_size_t si = ir_struct_find(ir, t0, &sf);
                        if (sf && h.p[q].is_uptr) {          // ★ `unsafe_ptr <struct>` — C 로의 생 포인터
                            // viewable 구조체만: 바이트 레이아웃이 C 와 맞을 수 있어야 한다(모르면 거절).
                            if (!ir->structs[si].viewable) {
                                low_diag_t ud = { .sev = LOW_SEV_ERROR, .code = "E-UPTR-TYPE",
                                    .msg = "`unsafe_ptr` needs a struct whose fields are all sized "
                                           "scalars — a raw pointer to C only makes sense when the "
                                           "byte layout is fixed and can match C's",
                                    .line = f->line, .col = 0 };
                                (void)proven_array_push(&ir->diags, &ud); ir->ok = false;
                            }
                            // ★ 내부적으론 **바이트 슬라이스처럼** 저장한다(프롤로그·분석 재사용). C 로의
                            //   인터페이스만 다르다: `void *` 단일(길이 없음). 그 갈림은 param_uptr 로 한다.
                            d->param_uptr  |= 1u << d->nparams;
                            d->param_slice |= 1u << d->nparams;
                            d->param_ebits[d->nparams] = 8;      // 바이트
                            d->param_sidx[d->nparams]  = (proven_u16)si;
                        } else if (sf) {                     // ★ 구조체 파라미터(값)
                            // ★★★ **레지스터 블록은 값이 아니다** (RFC-0042 D3 · §8-4).
                            //   구조체 파라미터는 **값으로 넘어간다** ⇒ 뒤끝이 경계에서 뷰를
                            //   레코드로 **구체화**하고, 그러려면 **모든 필드를 읽는다**. 그 중에
                            //   `wo` 가 있으면 D3 가 컴파일 시간에 막겠다고 한 읽기가 **조용히
                            //   일어난다** — 그리고 읽는 시점은 프로그램이 적은 곳도 아니다.
                            //   ☞ 실측(2026-08-02): `fn peek input g gpio .` 가 `check: ok` 였고
                            //     방출된 C 가 moder(rw)와 **bsrr(wo)를 둘 다** 읽었다. 채택된
                            //     보증이 뒤끝에서 조용히 뚫려 있었다.
                            //   ⇒ 블록은 **뷰로만** 다룬다(`view T .` / `view T <슬라이스>`).
                            if (ir->structs[si].is_mmio) {
                                low_diag_t md = { .sev = LOW_SEV_ERROR, .code = "E-MMIO-BYVALUE",
                                    .msg = "an `mmio` register block cannot be a by-value parameter. "
                                           "A struct parameter is COPIED, and copying a device means "
                                           "reading EVERY register at once — including the `wo` ones, "
                                           "whose reads D3 promises to reject at compile time, at a "
                                           "moment the program never wrote. A register block is a "
                                           "DEVICE, not a value: pass the view instead (RFC-0042 D3 · §8-4)",
                                    .line = f->line, .col = 0 };
                                (void)proven_array_push(&ir->diags, &md); ir->ok = false;
                            }
                            d->param_struct |= 1u << d->nparams;
                            d->param_sidx[d->nparams] = (proven_u16)si;
                        } else if (h.p[q].is_uptr) {         // ★ unsafe_ptr 인데 구조체가 아니다
                            low_diag_t ud = { .sev = LOW_SEV_ERROR, .code = "E-UPTR-TYPE",
                                .msg = "`unsafe_ptr` must name a struct — it is a raw pointer to a "
                                       "struct's bytes for C, nothing else",
                                .line = f->line, .col = 0 };
                            (void)proven_array_push(&ir->diags, &ud); ir->ok = false;
                        }
                    }
                }
                d->nparams++;
            }
        }
        // ★ 한계를 넘으면 **거절한다.** 여기서 조용히 넘어가면, 그 파라미터의 `range` 는
        //   아무 데서도 강제되지 않는데 구간 분석은 그것을 믿는다 — 불건전하다.
        if (d->nparams > LOW_MAX_PARAMS) {
            low_diag_t pd = { .sev = LOW_SEV_ERROR, .code = "E-IR-ARITY",
                              .msg = "an op takes more parameters than the tool can carry contracts "
                                     "for (a parameter's declared range would be TRUSTED by the "
                                     "interval analysis but enforced by NO ONE — refusing is the "
                                     "honest answer)", .line = f->line, .col = 0 };
            (void)proven_array_push(&ir->diags, &pd);
            ir->ok = false;
        }
        // ★ 여기 `E-HDR-DIVERGE` 자기 대조가 있었다 — 헤더와 **IR 자신의 스캐너**가 같은 답을
        //   내는지 매 빌드에서 맞춰 봤다. 그 검사는 **제 할 일을 다 했다**: 초록인 채로 남아
        //   IR 의 스캐너를 헤더로 **안전하게 이행**할 수 있게 해 줬다. 이제 스캐너가 **하나뿐**이라
        //   자기를 자기와 비교하는 셈이 됐으므로 걷어낸다.
        //   ★ 표현을 통일하는 일의 순서는 이것이다: **먼저 대조를 켜고, 그다음 옮기고, 그다음
        //     대조를 끈다.** 대조 없이 옮기는 것은 통일이 아니라 **희망**이다.
        // ★★★ RFC-0148 S3 — **출력 타입은 몸을 내리기 전에 안다.** 전에는 이 둘을 몸을 내릴 때(pass 2) 적어서, **뒤에 적힌** op 을
        //   부른 자리는 결과의 폭을 몰랐다: `mul b x. . b x. . .`(`b` 가 아래에 있고 u8 을 낸다, 200)이 40000 을 냈다.
        {
            low_op_header_t oh_ = low_op_header(f);
            if (oh_.out_s < oh_.out_e && is_atom(f->kids[oh_.out_s])) {
                d->out_tyname = f->kids[oh_.out_s]->tok.lex;
                d->out_cname = ir_content_word(f, oh_.out_s, oh_.out_e);
                d->out_rg = ir_rg_of(pr, f, oh_.out_s, oh_.out_e);
            }
        }
        ir_iface_hash(work, pr, f, d);
        ir_static_collect(pr, f, d);   // `static` 절은 부르는 op 의 몸을 내리기 전에 알아야 한다
    }
}

// pass 2: lower bodies
static void ir_op_bodies(low_ir_t *ir, ir_ctx_t *mod, const low_parse_result_t *pr, proven_allocator_t work, const ir_opf_t *opf, proven_size_t nops) {
    proven_size_t di = 0;
    for (proven_size_t i = 0; i < nops; i++) {
        const low_cst_t *f = opf[i].f;
        low_ir_def_t *d = &ir->defs[di++];
        ir_ctx_t c = *mod;   // inherit module tables; fresh per-def state
        c.nlocals = 0; c.mutref = 0; c.isref = 0; c.nloops = 0; c.failed = false; c.ncint = 0;
        c.lbuf_off = 0; c.lit_frame = false;   // ★ T2b-2 — 틀 안 나열 자리는 op 마다 0 에서
        g_nrg = 0; g_nrel = 0; g_using_ov = (proven_size_t)-1; g_relsub_atom = nullptr;   // ★ 앞 op 이 영역 안에서 실패했어도 이 op 은 빈 영역 쌓기에서 시작한다
        if (opf[i].sidx >= 0) {          // ★ actor 핸들러: 슬롯 0 = 인스턴스, 상태 필드를 싣는다
            // ★ 전에는 여기서 슬롯 0 을 선언하고 **바로 다음 줄이 nlocals 를 0 으로 지웠다.**
            //   인자가 없을 때는 우연히 굴러갔다(슬롯 0 은 호출자가 넣어 주니까). 인자가 생기면
            //   **파라미터가 슬롯 0 에서 인스턴스와 충돌한다.** 이제 제대로 선언한다.
            const low_ir_struct_t *as = &ir->structs[opf[i].sidx];
            (void)ir_local_declare(&c, as->name, f->line);
            c.locals[0].ty = ITY_UNK;
            c.locals[0].cname = as->name;   // RFC-0148 S3 — 상태 칸을 읽으면 그 칸의 선언 타입이 나온다
            c.sfst = as; c.nsfield = as->nf;
        }
        c.tsp = 0; c.tstk_bad = false;   // ★ per-def: 타입 그림자 스택은 def 마다 새로 시작한다
        c.code = PROVEN_ARRAY_INIT(work, low_ir_ins_t, 32).value;
        c.xpairs = PROVEN_ARRAY_INIT(work, low_ir_xpair_t, 4).value;   // ★ W-20261104-1345
        c.xsites = PROVEN_ARRAY_INIT(work, low_ir_xsite_t, 4).value;
        c.xal_ok = 0;   // ★ W-20261105-2304 — `let` 별칭 표는 def 마다
        // ★★★ **op 의 머리는 한 번만 읽는다** (DECISION-0015).
        //   전엔 이 자리가 이름을 `kids[j+1]` 로 잡고(→ `comptime` 이 이름이 된다), 절의 끝을
        //   **`input`/`output`/`effects` 세 낱말로만** 찾았다(→ `requires` 가 사이에 오면
        //   타입 범위가 그것까지 삼킨다). `low_is_clause_word()` 는 **열두 낱말**을 안다.
        {
            low_op_header_t hh = low_op_header(f);
            // ★ 출력 타입의 **이름** — `output rect .` 의 `rect`. 메서드 사슬이 이것을 쓴다.
            if (hh.out_s < hh.out_e && is_atom(f->kids[hh.out_s])) {
                d->out_tyname = f->kids[hh.out_s]->tok.lex;
                d->out_cname = ir_content_word(f, hh.out_s, hh.out_e);   // RFC-0148 S2
                d->out_rg = ir_rg_of(pr, f, hh.out_s, hh.out_e);
                // ★★★ **출력이 생 포인터 newtype 이면 표시한다** (RFC-0068 S4 · C1) — extern 이 C 의
                //   char* 를 돌려줄 자리. cbe 가 프로토타입 반환을 `const char *` 로 낸다.
                for (proven_size_t pa = 0; pa < mod->nptr_alias; pa++)
                    if (proven_u8str_view_eq(mod->ptr_alias[pa], d->out_tyname)) { d->out_ptr = true; break; }
            }
            for (proven_size_t q = 0; q < hh.np; q++) {
                proven_size_t sl = ir_local_declare(&c, hh.p[q].name, f->line);
                c.locals[sl].ty = ity_of_decl_c(&c, f, hh.p[q].ts, hh.p[q].te);    // S2
                for (proven_size_t z = hh.p[q].ts; z < hh.p[q].te && z < f->nkids; z++)
                    if (sl < 64 && is_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "mut_ref")) c.mutref |= 1ull << sl;
                if (sl < 64 && hh.p[q].ts < hh.p[q].te && is_atom(f->kids[hh.p[q].ts]) &&
                    (veq(f->kids[hh.p[q].ts]->tok.lex, "ref") || veq(f->kids[hh.p[q].ts]->tok.lex, "mut_ref"))) c.isref |= 1ull << sl;
                // ★★★ **원소의 타입도 싣는다** (2026-09-09, REQ-0013 · 결함 u64-index-comparison).
                //   `slice u64` 는 스칼라가 아니라 `ty` 가 미상이다 — 그런데 `index s i` 는
                //   **스칼라를 낸다**. 그 부호를 아무도 안 실어서 순서 비교가 부호 있는 비교로
                //   내려갔고, u64 의 큰 값이 음수처럼 다뤄졌다. 여기서 한 칸 더 읽으면 끝난다.
                c.locals[sl].elem = ITY_UNK;
                for (proven_size_t z = hh.p[q].ts; z + 1 < hh.p[q].te && z + 1 < f->nkids; z++) {
                    if (!is_atom(f->kids[z])) continue;
                    proven_u8str_view_t w0 = f->kids[z]->tok.lex;
                    if (veq(w0, "slice") || veq(w0, "vec") || veq(w0, "array") || veq(w0, "option") || veq(w0, "result")) {   // RFC-0148 S2
                        c.locals[sl].elem = ity_of_decl_c(&c, f, z + 1, z + 2);
                        break;
                    }
                }
                // ★ 비트셋 파라미터의 **선언 폭** — 지역과 똑같이 실어야 원소 범위검사가 폭까지
                //   (안 실으면 파라미터 s 에 add/contains 가 64 로 후퇴 → 태그 경로와 어긋난다).
                c.bset_w = 0;
                ir_bset_context(&c, f, hh.p[q].ts, hh.p[q].te);
                c.locals[sl].bset_w = c.bset_w;
                c.bset_w = 0;
                // ★ 파라미터의 **선언 타입 이름** — 한정자(mut/owned)를 벗긴 알맹이 자리
                c.locals[sl].tymod = (proven_u8str_view_t){ 0 };
                if (hh.p[q].core < f->nkids && is_atom(f->kids[hh.p[q].core])) {
                    c.locals[sl].tyname = ir_strip_mod(&c, f->kids[hh.p[q].core]->tok.lex);
                    c.locals[sl].tymod = ir_type_mod(&c, f->kids[hh.p[q].core]);   // ★ RFC-0152
                }
                c.locals[sl].isview = hh.p[q].is_view;   // ★ RFC-0150 §8-32
                c.locals[sl].cname = ir_content_word(f, hh.p[q].ts, hh.p[q].te);   // RFC-0148 S2
                if (sl < LOW_MAX_PARAMS) {                        // RFC-0055: 시그니처의 범위
                    ityp_t pt = c.locals[sl].ty;
                    d->prng[sl].has_rng = pt.has_rng && !ir_rg_of(pr, f, hh.p[q].ts, hh.p[q].te).nw;   // `option r` 의 범위는 그릇이 아니라 알맹이의 것이다
                    d->prng[sl].rlo = pt.rlo; d->prng[sl].rhi = pt.rhi;
                }
            }
        }
        // ★★★★★ RFC-0120 — `absorbs machine <이름> .` 이 묶는 이름은 **그 몸 안의 지역**이다.
        //   권한은 실행 시 값을 나르지 않는다(정적 토큰) — 그래서 지역 하나면 족하고, 그 지역이
        //   어셈블리 잎에 넘길 `cap machine` 자리를 채운다. 밖에서는 아무도 그것을 넘기지 않는다:
        //   **그 op 이 그 권한을 보증하는 자리**이고, 장부가 그 사실을 센다(RFC-0120 §5.2).
        for (proven_size_t j2 = 2; j2 + 2 < f->nkids; j2++) {
            if (!is_atom(f->kids[j2]) || !veq(f->kids[j2]->tok.lex, "absorbs")) continue;
            if (!is_atom(f->kids[j2 + 1]) || !veq(f->kids[j2 + 1]->tok.lex, "machine")) continue;
            if (!is_atom(f->kids[j2 + 2])) continue;
            proven_size_t asl = ir_local_declare(&c, f->kids[j2 + 2]->tok.lex, f->line);
            c.locals[asl].ty = ITY_UNK;
            break;
        }
        // ★★ `slice T` (T ≠ u8) 파라미터를 **타입 있는 배열**로 감싼다.
        //   지금까지 이것을 안 해서 slice u32 가 **조용히 바이트로 취급**됐다:
        //     len(slice u32 of 4 elems) = 16   ← 바이트 수를 냈다 (4 여야 한다)
        //     index(s, 1)               = 0    ← 바이트 1번을 냈다 (원소 1 = 2 여야 한다)
        //   컴파일되고 실행되고 **틀린 값을 냈다.** 미구현보다 나쁘다.
        //   기계장치는 이미 있었다(IRW_VARRAY — view_array 가 쓰는 것). 진입에서 씌운다.
        low_op_header_t vh = low_op_header(f);          // ★ 헤더가 유일한 답이다
        for (proven_size_t q = 0; q < vh.np; q++) {
            bool eflt, esgn; int esidx = -1;
            if (((d->param_opt >> q) & 1u) && q < LOW_MAX_PARAMS) continue;   // ★ W-20270102-1514 — option · result 가 싼 슬라이스는 만든 자리의 보기를 이미 지녔다
            proven_u32 esz = ir_slice_esz_ex(ir, pr, f, vh.p[q].ts, vh.p[q].te, &eflt, &esidx, &esgn);
            // ★ u8 바이트 슬라이스는 그대로 둔다 — 단, **부호형 i8** 은 감싼다: 런타임에
            //   부호를 실어야 `index` 가 부호 확장을 한다(안 그러면 0xFF 가 255 로 샌다).
            // ★★★★★ **조용히 건너뛰면 런타임에 터진다** (2026-08-27, WO-0127).
            //   `ir_slice_esz_ex` 는 원소 타입이 **뷰 불가 구조체**(참조·슬라이스·소유
            //   핸들 필드가 있어 바이트 배치가 없는 것)면 0 을 낸다. 그러면 여기서
            //   `continue` 로 넘어가 슬라이스가 **바이트 슬라이스인 채로** 남고,
            //   `set (index buf 0) (make box …)` 가 런타임에 가서야 터졌다:
            //       정적 `--check` 초록 · VM `E-VM-TYPE` · 네이티브 `panic`
            //   그리고 진단이 *"set index needs a slice + an int + a value"* 라 **원인을
            //   안 짚었다** — 인자 모양은 맞았다. 진짜 이유는 원소 타입이었다.
            //   ⇒ 여기서 **이름을 대고 거절한다**. `--check` 초록은 "돌릴 수 있다" 는 뜻이어야 한다.
            //   ☞ `view_array` 는 같은 조건을 이미 이렇게 거절하고 있었다(§view_array).
            //     한쪽 문만 잠겨 있었던 것이다.
            if (!esz) {
                // ★ 타입 낱말 범위를 훑는다 — `mut slice box` 처럼 수식자가 앞에 붙는다.
                //   처음에 `ts` 가 곧 `slice` 라고 짐작했다가 안 걸렸다(`ts` 는 `mut`).
                bool sf2; proven_size_t si2 = 0;
                for (proven_size_t w = vh.p[q].ts; w + 1 < vh.p[q].te && w + 1 < f->nkids; w++) {
                    if (!is_atom(f->kids[w]) || !is_atom(f->kids[w + 1])) continue;
                    if (!ir_type_is_slice(&c, f->kids[w]->tok.lex)) continue;
                    si2 = ir_struct_find(ir, f->kids[w + 1]->tok.lex, &sf2);
                    // ★ 2026-10-31 (W-20261031-0342) — 슬라이스 칸이 있는 구조체는 그림자 배치(슬라이스 칸 = 주소 + 길이)로 원소가 된다 — 나열과 같은 배치
                    if (sf2 && !ir->structs[si2].viewable) {
                        proven_i32 sh2 = ir_alloc_shadow(ir, si2);
                        if (sh2 >= 0 && ir->structs[sh2].total) { esz = ir->structs[sh2].total; esidx = sh2; break; }
                    }
                    if (sf2 && !ir->structs[si2].viewable && ir->shadow_full_said) { c.failed = true; break; }   // ★ W-20261210-0931 — 까닭(표가 참)은 이미 말했다
                    if (sf2 && !ir->structs[si2].viewable)
                        ir_fail(&c, "E-IR-UNDEF",
                                "a `slice <struct>` parameter needs a VIEWABLE element type — a struct "
                                "whose fields all have a byte layout (no refs, no slices, no owned "
                                "handles, at most 65535 bytes). This struct has none, so the slice would stay "
                                "a BYTE slice and `set (index …)` would fail at run time instead of here",
                                f->line);
                    break;
                }
            }
            if (esz <= 1 && !esgn) continue;
            bool sf; proven_size_t sl = ir_local_find(&c, vh.p[q].name, &sf);
            if (!sf) continue;
            ir_emit(&c, IRW_LOAD, (proven_i64)sl);
            ir_emit(&c, IRW_VARRAY, (esidx >= 0 ? IR_SMETA_SZ(esz) : (proven_i64)esz) | (eflt ? IR_FLT_BIT : 0) | (esgn ? IR_SGN_BIT : 0) |
                                    (esidx >= 0 ? (IR_STRUCT_BIT | ((proven_i64)esidx << 20)) : 0));
            ir_emit(&c, IRW_STORE, (proven_i64)sl);
        }
        // ★★★ X-0082 (2026-09-30) — **값으로 받은 구조체 매개변수는 이 op 의 지역 복사다**(정본 §6.5.1 (2a)). 그런데 레코드는
        //   손잡이로 넘어와서, 몸이 그 칸에 쓰면(`set (field p x) …` · 배열 칸 원소 · 배열 칸의 쓸 수 있는 보기) **부른 쪽의
        //   레코드가 바뀌었다** — 순수 `fn` 이 남의 `let` 을 바꿨다. ⇒ 몸이 그렇게 쓰는 매개변수만 진입에서 베낀다(쓰지 않으면 비용 0).
        //   `mut`·`owned`·`mut_ref` 는 부른 쪽의 것을 쓰라는 뜻이므로 그대로 둔다. actor 인스턴스는 값이 아니다(베끼지 않는다).
        for (proven_size_t q = 0; q < vh.np; q++) {
            if (vh.p[q].is_mut || vh.p[q].is_owned) continue;
            bool mref = false;
            for (proven_size_t w = vh.p[q].ts; w < vh.p[q].te && w < f->nkids; w++)
                if (is_atom(f->kids[w]) && veq(f->kids[w]->tok.lex, "mut_ref")) mref = true;
            if (mref || !vh.body) continue;
            bool sf; proven_size_t sl = ir_local_find(&c, vh.p[q].name, &sf);
            if (!sf || !c.locals[sl].tyname.size) continue;
            bool stf; proven_size_t si2 = ir_struct_find(ir, c.locals[sl].tyname, &stf);
            if (!stf) continue;
            const low_ir_struct_t *sd = &ir->structs[si2];
            if (!ir_param_written(vh.body, vh.p[q].name, sd)) continue;
            bool plain = sd->nf > 0 && !sd->is_actor_state && !sd->is_mmio && !sd->is_reserve &&
                         !(sd->f[0].name.size == 2 && sd->f[0].name.ptr[0] == (proven_u8)'$');
            for (proven_size_t z = 0; z < sd->nf; z++) if (sd->f[z].owned) plain = false;
            if (!plain || !ir_room_makes(ir)) continue;
            proven_size_t my2 = ir->nmakes++;
            low_ir_make_t mk2 = { .type_name = sd->name, .nfields = 0 };
            for (proven_size_t z = 0; z < sd->nf; z++) {
                IR_MKADD(&c, mk2, sd->f[z].name);
                ir_emit(&c, IRW_LOAD, (proven_i64)sl);
                ir_emit(&c, IRW_FIELD, (proven_i64)ir_field_intern(&c, sd->f[z].name));
            }
            ir->makes[my2] = mk2;
            ir_emit(&c, IRW_MAKE, (proven_i64)my2);
            ir_emit(&c, IRW_STORE, (proven_i64)sl);
        }

        // ★ 계약이 슬라이스 **길이**에 대해 말하는 상수들을 모은다.
        //   `… len <name> … <N>` 꼴이 나오면 N 이 경계 길이 후보다.
        d->nlenk = 0;
        d->minlen = 0;
        d->maxlen = 0;
        // ★ `requires [static|debug] ge (len s) <N>` / `gt (len s) <N>` — **길이 하한**을 읽는다.
        //   괄호는 GROUP 이다(장식) — 벗기고 본다.
        for (proven_size_t j = 0; j + 3 < f->nkids; j++) {
            proven_size_t kk; bool asum, dbg;
            if (!ir_requires_at(f, j, &kk, &asum, &dbg) || asum) continue;
            if (kk + 2 >= f->nkids) continue;
            proven_u8str_view_t ow = f->kids[kk]->tok.lex;
            bool ge = veq(ow, "ge"), gt = veq(ow, "gt"), eq = veq(ow, "eq");   // ★ `eq` 는 하한이자 상한이다(2026-10-04 — 배열 입력·결과 자리)
            if (!ge && !gt && !eq) continue;
            const low_cst_t *L = f->kids[kk + 1], *R = f->kids[kk + 2];
            while (L && L->kind == LOW_CST_GROUP && L->nkids == 1) L = L->kids[0];
            while (R && R->kind == LOW_CST_GROUP && R->nkids == 1) R = R->kids[0];
            if (eq && R && R->kind == LOW_CST_FORM && R->nkids == 2 && is_atom(R->kids[0]) && veq(R->kids[0]->tok.lex, "len")) {
                const low_cst_t *T = L; L = R; R = T;                     // 거울 `eq N (len s)`
            }
            if (!(L && L->kind == LOW_CST_FORM && L->nkids == 2 && is_atom(L->kids[0]) &&
                  veq(L->kids[0]->tok.lex, "len"))) continue;
            proven_i64 nv;
            if (!is_atom(R) || !ir_int_lit(R->tok.lex, &nv)) continue;
            proven_i64 need = gt ? nv + 1 : nv;
            if (need > d->minlen) d->minlen = need;
        }
        // ★★★★ **길이 상한**(`lt`/`le` 가 왼쪽에 len · `gt`/`ge` 가 오른쪽에 len) — 오라클이
        //   이것을 알아야 «상계를 어긴 긴 슬라이스» 를 계약 밖 입력으로 센다(low_ir.h 참조).
        for (proven_size_t j = 0; j + 3 < f->nkids; j++) {
            proven_size_t kk; bool asum, dbg;
            if (!ir_requires_at(f, j, &kk, &asum, &dbg) || asum) continue;
            if (kk + 2 >= f->nkids) continue;
            proven_u8str_view_t ow = f->kids[kk]->tok.lex;
            bool lt = veq(ow, "lt"), le = veq(ow, "le"), gt2 = veq(ow, "gt"), ge2 = veq(ow, "ge"), eq2 = veq(ow, "eq");
            const low_cst_t *L = f->kids[kk + 1], *R = f->kids[kk + 2];
            while (L && L->kind == LOW_CST_GROUP && L->nkids == 1) L = L->kids[0];
            while (R && R->kind == LOW_CST_GROUP && R->nkids == 1) R = R->kids[0];
            const low_cst_t *lenf = NULL, *num = NULL;
            bool strict = false;
            if ((lt || le || eq2) && L && L->kind == LOW_CST_FORM && L->nkids == 2 && is_atom(L->kids[0]) &&
                veq(L->kids[0]->tok.lex, "len") && is_atom(R)) {          // len s < N · len s ≤ N · len s = N
                lenf = L; num = R; strict = lt;
            } else if ((gt2 || ge2 || eq2) && R && R->kind == LOW_CST_FORM && R->nkids == 2 &&
                       is_atom(R->kids[0]) && veq(R->kids[0]->tok.lex, "len") && is_atom(L)) {
                lenf = R; num = L; strict = gt2;                           // N > len s · N ≥ len s · N = len s
            }
            if (!lenf || !num) continue;
            proven_i64 nv;
            if (!ir_int_lit(num->tok.lex, &nv)) continue;
            proven_i64 cap = strict ? nv - 1 : nv;
            if (cap < 0) cap = 0;
            if (d->maxlen == 0 || cap < d->maxlen) d->maxlen = cap;
        }
        for (proven_size_t j = 2; j + 2 < f->nkids; j++) {
            if (!is_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "len")) continue;
            for (proven_size_t q = j + 1; q < f->nkids && q <= j + 3; q++) {
                proven_i64 nv;
                if (!is_atom(f->kids[q]) || !ir_int_lit(f->kids[q]->tok.lex, &nv)) continue;
                if (nv < 0 || nv > 64) break;
                bool dup = false;
                for (proven_u8 t2 = 0; t2 < d->nlenk; t2++) if (d->lenk[t2] == nv) dup = true;
                if (!dup && d->nlenk < 8) d->lenk[d->nlenk++] = nv;
                break;
            }
        }

        // ★★★ **`errors <변형> [<조건>] .`** — 절 하나에 **오류 하나** (2026-07-14).
        //
        //   전엔 `errors a when C . b when D .` 였다. `when` 이 왜 있었나 —
        //   **`errors` 가 variadic 이었기 때문이다.** `errors a b .` 가 이미 **"변형 둘"** 을
        //   뜻하므로, `errors a <조건>` 과 아리티로 구별할 수 없었다. **표지가 필요했다.**
        //
        //   절 하나에 오류 하나로 만들면 **아리티가 고정된다**(1 또는 2) ⇒ **`when` 이 필요 없다.**
        //     errors too_short lt (len data) 4 .     rem 조건 있음
        //     errors too_long .                      rem 조건 없음
        //   그리고 이 문법의 핵심 원리(`head form* closer`)에 **균일하게** 들어온다 —
        //   `errors` 만 자기 나름의 목록 규칙 + 표지를 갖고 있었다.
        //
        //   ★ 괄호로 가릴 수는 없었다: 이 언어에서 **괄호는 장식**이다(R5, 서식기가 넣고 뺀다).
        //     **장식은 뜻을 나를 수 없다.**
        c.def_form = f;
        c.pr = pr;                                  // ★ 유래 표(사용 자리)를 읽을 수 있게
        c.def_name = is_atom(f->kids[1]) ? f->kids[1]->tok.lex : (proven_u8str_view_t){ 0 };
        c.def_owner = d->owner_mod;                 // ★ 맨이름은 **제 모듈부터** 찾는다
        LOW_TABLE(ir_ewhen_t, ewhen_, f->nkids);     // 절은 자식 수보다 많을 수 없다
        c.ewhen = ewhen_; c.newhen = 0;
        d->nerrv = 0;
        for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
            if (!is_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "errors")) continue;
            // ★ 절의 끝: **다음 절 낱말** 또는 **본체 블록**. 원자만 훑으면 **괄호에서 멈춘다** —
            //   그리고 조건에는 괄호가 들어간다(`lt (len data) 4`). 그 조각이 잘려서
            //   `lt` 만 남았고, 피연산자 부족으로 터졌다(E-IR-ARITY 가 잡았다).
            proven_size_t ee = j + 1;
            while (ee < f->nkids && f->kids[ee]->kind != LOW_CST_BLOCK &&
                   !(is_atom(f->kids[ee]) && is_clause_word(f->kids[ee]->tok.lex))) ee++;
            if (j + 1 >= ee || !is_atom(f->kids[j + 1])) { j = ee - 1; continue; }
            if (d->nerrv < 255) d->nerrv++;
            proven_size_t ws = j + 2, we = ee;                 // 조건 = 변형 뒤의 낱말들
            if (we > ws) {
                c.ewhen[c.newhen].name = f->kids[j + 1]->tok.lex;
                c.ewhen[c.newhen].ws = ws;
                c.ewhen[c.newhen].we = we;
                // ★ **시그니처에 싣는다** — `<cmp> <param> <lit>` 이면 호출자가 쓸 수 있다.
                //   그 칸은 여덟뿐이다 — 넘치면 아무것도 싣지 않는다(부르는 쪽이 덜 알 뿐, 확인은 여기서 다 한다).
                const bool room_ = c.newhen < LOW_COUNTOF(d->ewhen);
                if (room_) d->ewhen[c.newhen].cmp = 0;
                if (room_ && we - ws == 3 && is_atom(f->kids[ws]) && is_atom(f->kids[ws + 1]) &&
                    is_atom(f->kids[ws + 2])) {
                    low_irw_t cw = ir_cmp_word(f->kids[ws]->tok.lex);
                    proven_i64 lit;
                    bool pf; proven_size_t pi = ir_local_find(&c, f->kids[ws + 1]->tok.lex, &pf);
                    if (cw != IRW_NOT && pf && pi < LOW_MAX_PARAMS &&
                        ir_int_lit(f->kids[ws + 2]->tok.lex, &lit)) {
                        d->ewhen[c.newhen].cmp = (proven_u8)cw;
                        d->ewhen[c.newhen].p = (proven_i8)pi;
                        d->ewhen[c.newhen].n = lit;
                    }
                }
                c.newhen++;
            }
            j = ee - 1;                                        // 다음 절로
        }
        d->newhen = c.newhen <= LOW_COUNTOF(d->ewhen) ? (proven_u8)c.newhen : 0;

        // ★ ensures 수집 — 출구 계약. 반환값을 담을 숨은 지역을 하나 만든다.
        //   그리고 그 술어들이 **결과 범위**를 정의한다 — 그것이 호출자에게 넘어간다.
        c.nens = 0;
        d->eret = (low_ir_prng_t){ false, 0, 0 };
        {
            // ★ 절의 끝을 **다섯 낱말로만** 찾고 있었다 — `low_is_clause_word()` 는 **열두 낱말**
            //   을 안다. `errors`/`access`/`tests` 가 output 뒤에 오면 타입 범위가 삼켰다.
            //   헤더가 그 경계를 안다(DECISION-0015).
            const low_op_header_t oh = low_op_header(f);
            const ityp_t ot = (oh.out_e > oh.out_s) ? ity_of_decl_c(&c, f, oh.out_s, oh.out_e) : ITY_UNK;
            proven_i64 elo = INT64_MIN, ehi = INT64_MAX;
            bool any = false;
            for (proven_size_t j = 0; j + 1 < f->nkids; j++) {
                proven_size_t k2;
                low_irw_t w = IRW_NOT;
                const bool shaped = ir_ensures_at(f, j, &k2) && (w = ir_cmp_word(f->kids[k2]->tok.lex)) != IRW_NOT;
                if (!shaped && !(is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "ensures"))) continue;
                if (c.nens >= 8) {
                    ir_fail(&c, "E-ENS-UNSUP", "an op carries at most 8 `ensures` clauses — join some with `and` "
                            "(refused rather than silently left unchecked)", f->kids[j]->tok.line);
                    break;
                }
                if (!shaped) {   // 정해진 모양이 아니다 — 보통 식으로, 나갈 때마다 셈한다(RFC-0187 M2)
                    const proven_size_t es = ir_clause_expr(f, j), ee = ir_clause_end(f, j);
                    c.ens[c.nens] = (ir_ens_t){ .w = IRW_NOT, .gen = true, .ws = es, .we = ee };
                    c.nens++;
                    continue;
                }
                proven_i64 nv;
                nv = 0;
                bool lit = ir_int_lit(f->kids[k2 + 2]->tok.lex, &nv);
                c.ens[c.nens] = (ir_ens_t){ .w = w, .n = lit ? nv : 0, .rhs = f->kids[k2 + 2]->tok.lex, .is_lit = lit };
                c.nens++;
                // ★★★ 결과 범위는 **오른쪽이 수일 때만** 안다. 이름·칸(`eq ret n`)이면 `nv` 는 아무 뜻이 없다 — 전에는
                //   초기화도 안 된 채 읽혀 «결과는 0» 같은 거짓 사실이 부른 쪽으로 넘어갔고, 넘침 검사가 지워졌다.
                if (!lit) continue;
                if (nv < 0 && ot.known && !ot.sign) continue;   // 2^63 이상의 수는 이 구간이 못 담는다(known-defects/interval-u64-upper-half)
                switch (w) {                       // 술어 → 결과 범위
                    case IRW_LT: if (nv - 1 < ehi) ehi = nv - 1; any = true; break;
                    case IRW_LE: if (nv     < ehi) ehi = nv;     any = true; break;
                    case IRW_GT: if (nv + 1 > elo) elo = nv + 1; any = true; break;
                    case IRW_GE: if (nv     > elo) elo = nv;     any = true; break;
                    case IRW_EQ: elo = nv; ehi = nv;             any = true; break;
                    default: break;                // ne 는 구간으로 표현 불가
                }
            }
            ir_named_ensures(&c, pr, f);   // ★ `satisfies N` 의 `ensures` 도 나갈 때 검사한다(정본 §6.4.5 (2))
            if (c.nens > 0) c.ret_slot = ir_local_declare(&c, proven_u8str_view_from_cstr("ret"), f->line);
            // ★ 결과 범위는 **선언된 출력 타입과의 교집합**이다. `ensures le ret 200` 은
            //   상계만 준다 — 하계는 타입이 준다(u16 이면 0). 그것을 놓치면 호출자가
            //   "결과는 [−2⁶³, 200]" 이라는 쓸모없는 사실을 받는다(그리고 narrow 가 증명 안 된다).
            {
                if (ot.known && !ot.flt) {
                    proven_i64 tl = ot.has_rng ? ot.rlo : ity_lo(ot.bits, ot.sign);
                    proven_i64 th = ot.has_rng ? ot.rhi : ity_hi(ot.bits, ot.sign);
                    if (tl > elo) elo = tl;
                    if (th < ehi) ehi = th;
                }
            }
            if (any && elo <= ehi) d->eret = (low_ir_prng_t){ true, elo, ehi };
        }
        c.dropped_out = &d->ndropped;
        c.ctcall_out = &d->nctcall;
        d->mtmp = 0; c.mtmp_out = &d->mtmp;
        ir_contract_entry(&c, f);   // ★ 계약을 사실로 쓰려면 강제해야 한다 (RFC-0053 §8-7)
        {   // 정본 §6.2.14 (2b) — 그릇에 든 `range` 매개변수는 진입에서 잰다(맨 `range` 는 부름 자리와 진입이 이미 잰다). 이름에는 두 끝을 싣는다(`set`).
            const low_op_header_t rh = low_op_header(f);
            for (proven_size_t q = 0; q < rh.np && !rh.too_many; q++) {
                bool sf; const proven_size_t sl = ir_local_find(&c, rh.p[q].name, &sf);
                if (!sf) continue;
                proven_size_t ts = rh.p[q].ts;
                const bool isr = ts < rh.p[q].te && is_atom(f->kids[ts]) && (veq(f->kids[ts]->tok.lex, "ref") || veq(f->kids[ts]->tok.lex, "mut_ref"));
                if (isr) ts++;
                const low_ir_rg_t g = ir_rg_of(pr, f, ts, rh.p[q].te);
                if (g.has && g.nw && !isr) { ir_emit(&c, IRW_LOAD, (proven_i64)sl); ir_rg_guard(&c, &g, f->line); ir_emit(&c, IRW_DROP, 0); }
                c.locals[sl].rg = g;
            }
        }
        ir_named_contracts(&c, pr, f);   // ★ `satisfies N` — **명명 계약도 계약이다**
        ir_excl_entry(&c, f);            // ★ REQ-0036 — 쓰는 조각이 다른 조각과 겹치면 멈춘다(§8.12(6)·(7))
        // ★ RFC-0008 §6.4/Q6 — 계약이 **허용하는** 파라미터 구간을 뽑아 둔다(경계값 테스트의 원천).
        //   구간 분석이 쓰는 것과 **같은 원천**이다: 타입 ∩ range ∩ requires.
        //   같은 원천을 쓴다는 것이 요점이다 — 테스트가 분석의 주장을 정확히 그 경계에서 친다.
        {
            iv_t sig[IR_MAXLOCALS];
            for (proven_size_t k2 = 0; k2 < IR_MAXLOCALS; k2++) sig[k2] = IV_TOP;
            for (proven_size_t k2 = 0; k2 < c.nlocals && k2 < IR_MAXLOCALS; k2++)
                sig[k2] = iv_ty(c.locals[k2].ty);
            for (proven_size_t k2 = 0; k2 < c.nlocals && k2 < LOW_MAX_PARAMS; k2++) {
                ityp_t t = c.locals[k2].ty;
                ityp_t bare = t; bare.has_rng = false;      // range 를 뺀 '타입만' 의 구간
                iv_t tv = iv_ty(bare);
                d->ptype[k2] = (low_ir_prng_t){ t.known && !t.flt, tv.lo, tv.hi };
                // ★ `bool` 의 타입 범위는 0 · 1 이다(정본 §6.2 «유효한 값은 0 과 1 뿐»). 입구가 이것을 잰다.
                if ((d->param_bool >> k2) & 1u) d->ptype[k2] = (low_ir_prng_t){ true, 0, 1 };
            }
            iv_apply_requires(&c, f, sig);                  // requires 를 얹는다
            iv_apply_named(&c, pr, f, sig);                 // ★ **명명 계약도 계약이다**
            for (proven_size_t k2 = 0; k2 < c.nlocals && k2 < LOW_MAX_PARAMS; k2++)
                d->ptest[k2] = (low_ir_prng_t){ c.locals[k2].ty.known && !c.locals[k2].ty.flt,
                                                sig[k2].lo, sig[k2].hi };
            // ★ `bool` 은 위에서 «모르는 타입» 이라 표가 비었다. 입구가 받는 0 · 1 을 적는다(아니면 경계 시험이 2 를 «적법» 이라 부른다).
            for (proven_size_t k2 = 0; k2 < c.nlocals && k2 < LOW_MAX_PARAMS; k2++)
                if ((d->param_bool >> k2) & 1u) d->ptest[k2] = (low_ir_prng_t){ true, 0, 1 };
            // ★★ R5 — 관계형 requires 를 **오라클에게도** 준다. 안 주면 오라클이 계약을 어기는
            //   입력을 "적법" 이라 부르고 넣는다(그리고 실제로 그렇게 고발했다).
            d->nprel = 0;
            {
                ivstate_t rs;
                iv_state_blank(&rs);   // ★ 2026-12-16 — 전엔 lerel · lestr 만 비웠다(lenlt 를 모른 채 읽었다 · MSan)
                iv_apply_rel_requires(&c, f, &rs);
                for (proven_size_t k2 = 0; k2 < c.nlocals && k2 < LOW_MAX_PARAMS && d->nprel < 4; k2++) {
                    if (rs.lerel[k2] < 0 || (proven_size_t)rs.lerel[k2] >= LOW_MAX_PARAMS) continue;
                    d->prel[d->nprel].a = (proven_i8)k2;
                    d->prel[d->nprel].b = (proven_i8)rs.lerel[k2];
                    d->prel[d->nprel].strict = rs.lestr[k2];
                    d->nprel++;
                }
            }
            // ★★★ **금지된 점** — `requires ne <이름> <리터럴>` (2026-09-07).
            //   구간은 구멍을 못 내므로 이 사실은 `ptest` 에 안 실린다. 오라클에게는 그것이
            //   *"0 도 허용된 입력"* 으로 보였고, 진입 계약이 0 을 무는 것을 **실패로 셌다**.
            //   ⇒ 절을 여기서 한 번 더 읽어 **금지된 점**으로 싣는다(강제는 이미 옳다).
            //   ★ 원자 두 개짜리 모양만 읽는다 — 그것이 진입 검사가 실제로 세우는 모양이고,
            //     그 밖의 모양은 오늘 `W-CONTRACT-IGNORED` 가 «안 세운다» 고 말한다.
            for (proven_size_t i2 = 0; i2 + 3 < f->nkids && d->npne < 4; i2++) {
                proven_size_t kk; bool is_asm, is_dbg;
                if (!ir_requires_at(f, i2, &kk, &is_asm, &is_dbg)) continue;
                if (is_asm) continue;                       // assume = 검사 없음
                if (!veq(f->kids[kk]->tok.lex, "ne")) continue;
                if (!is_atom(f->kids[kk + 1]) || !is_atom(f->kids[kk + 2])) continue;
                proven_i64 lit;
                if (!ir_int_lit(f->kids[kk + 2]->tok.lex, &lit)) continue;   // 리터럴만
                bool fs2; proven_size_t s2 = ir_local_find(&c, f->kids[kk + 1]->tok.lex, &fs2);
                if (!fs2 || s2 >= LOW_MAX_PARAMS || s2 >= c.nlocals) continue;
                d->pne[d->npne].p = (proven_i8)s2;
                d->pne[d->npne].v = lit;
                d->npne++;
            }
            // ★★★ **덧셈 사슬도 싣는다** — 진입에서 강제하기 시작했으므로(2026-09-07).
            //   모양: `<cmp> (add … ) <리터럴>`. 왼쪽 사슬의 잎은 매개변수이거나 리터럴이다.
            for (proven_size_t i2 = 0; i2 + 3 < f->nkids && d->npsum < 2; i2++) {
                proven_size_t kk; bool is_asm, is_dbg;
                if (!ir_requires_at(f, i2, &kk, &is_asm, &is_dbg)) continue;
                if (is_asm) continue;
                proven_u8str_view_t cw = f->kids[kk]->tok.lex;
                proven_u8 code = veq(cw, "lt") ? 0 : veq(cw, "le") ? 1 : veq(cw, "gt") ? 2
                               : veq(cw, "ge") ? 3 : veq(cw, "eq") ? 4 : veq(cw, "ne") ? 5 : 255;
                if (code == 255) continue;
                const low_cst_t *L2 = f->kids[kk + 1], *R2 = f->kids[kk + 2];
                while (L2 && L2->kind == LOW_CST_GROUP && L2->nkids == 1) L2 = L2->kids[0];
                if (!L2 || L2->kind != LOW_CST_FORM || !is_atom(R2)) continue;
                proven_i64 bound;
                if (!ir_int_lit(R2->tok.lex, &bound)) continue;
                // 사슬을 평평하게 편다 — 잎이 셋을 넘거나 모양이 다르면 안 싣는다(모르면 안 적는다).
                const low_cst_t *stack[8]; proven_size_t sp2 = 0; stack[sp2++] = L2;
                proven_i8 ps[3]; proven_u8 np = 0; proven_i64 konst = 0; bool ok2 = true;
                while (sp2 && ok2) {
                    const low_cst_t *n2 = stack[--sp2];
                    while (n2 && n2->kind == LOW_CST_GROUP && n2->nkids == 1) n2 = n2->kids[0];
                    if (!n2) { ok2 = false; break; }
                    if (is_atom(n2)) {
                        proven_i64 lv;
                        if (ir_int_lit(n2->tok.lex, &lv)) { konst += lv; continue; }
                        bool fs3; proven_size_t s3 = ir_local_find(&c, n2->tok.lex, &fs3);
                        if (!fs3 || s3 >= LOW_MAX_PARAMS || np >= 3) { ok2 = false; break; }
                        ps[np++] = (proven_i8)s3;
                        continue;
                    }
                    if (n2->kind == LOW_CST_FORM && n2->nkids == 3 && is_atom(n2->kids[0]) &&
                        veq(n2->kids[0]->tok.lex, "add") && sp2 + 2 <= 8) {
                        stack[sp2++] = n2->kids[1];
                        stack[sp2++] = n2->kids[2];
                        continue;
                    }
                    ok2 = false;
                }
                if (!ok2 || np == 0) continue;
                d->psum[d->npsum].n = np;
                for (proven_u8 q2 = 0; q2 < np; q2++) d->psum[d->npsum].p[q2] = ps[q2];
                d->psum[d->npsum].cmp = code;
                d->psum[d->npsum].k = konst;
                d->psum[d->npsum].bound = bound;
                d->npsum++;
            }
        }
        d->is_export = f->is_export;
        // ★★★ **`link` 는 양방향이다 — C 심볼의 이름을 **저자가** 정한다** (RFC-0063 · 단계 W).
        //
        //   여태 `link` 는 `extern`(우리가 C 를 부른다)에서만 읽혔다. 그런데 절의 뜻은
        //   *"C 심볼 이름(생략하면 op 이름)"* 이고, 그것은 **반대 방향에서도 똑같다**:
        //   `export` 는 C 가 우리를 부르는 자리이고, 그 이름도 C 심볼이다.
        //   ⇒ 같은 절을 export 에서도 읽는다. **새 낱말 0** — 이미 있는 절이다.
        //
        //   ★★★ 이것이 필요해진 이유: 단계 U ③ 이 **다른 모듈의 같은 이름**을 허용하자
        //     `export fn pick` 둘이 C 에서 부딪혔다(C 이름공간은 평평하다). 한때 도구가
        //     `<모듈>_<이름>` 으로 **지어냈는데** — 그것이 틀렸다: **C 심볼은 다른 언어에 하는
        //     약속이고, 약속은 저자의 것이다.** 도구는 이름을 발명하지 않는다. 겹치면
        //     거절하고(E-ABI-NAME-DUP) `link` 를 가리킨다.
        //   ☞ 내부 심볼(`lw_s_…__<해시>`)은 **다르다** — C 저자가 볼 일이 없으므로 도구가
        //     지어도 된다(거기 모듈을 넣은 것은 그대로다).
        if (f->is_export) {
            for (proven_size_t j = 2; j + 1 < f->nkids; j++)
                if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "link") &&
                    is_atom(f->kids[j + 1]))
                    { d->link_name = low_tok_body(&f->kids[j + 1]->tok); break; }
        }
        // ★★★ **`extern` — 몸이 C 에 있다** (RFC-0063). 본문을 낮추지 않는다.
        //   ★ 다만 `export extern` 은 **반대 방향**이다: 몸은 **우리 것**이고, C 가 그것을 부른다.
        if (f->is_extern && !f->is_export) {
            d->is_extern = true;
            d->link_name = d->name;
            for (proven_size_t j = 2; j + 1 < f->nkids; j++)
                if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "link") &&
                    is_atom(f->kids[j + 1])) {
                    d->link_name = low_tok_body(&f->kids[j + 1]->tok);   // `link "strlen" .`
                    // ★★★ **`link <심볼> from <라이브러리> .`** (2026-07-20) — 어느 라이브러리에
                    //   있는지 **언어가 말할 수 있게** 한다.
                    //   ☞ 전엔 말할 수가 없었다: `link sin .` 은 초록인데 링크가 `undefined
                    //     reference to 'sin'` 으로 죽었고, **골든이 `-lm` 을 37 곳에서 손으로**
                    //     붙이고 있었다. 그것이 곧 **두 번째 표현**이고, 갈린다(교훈 7 —
                    //     `--emit-h` 를 도구가 내게 만든 것과 **같은 논증**이다).
                    //   ★★ **새 낱말 0**: `from` 은 `use X from "path"` 가 이미 쓰는 문맥
                    //     낱말이다. 키워드 43 도 빌트인 op 148 도 안 는다.
                    if (j + 3 < f->nkids && is_atom(f->kids[j + 2]) &&
                        veq(f->kids[j + 2]->tok.lex, "from") && is_atom(f->kids[j + 3]))
                        d->link_lib = low_tok_body(&f->kids[j + 3]->tok);
                }
            // ★★★ 2026-11-24 (W-20261124-2235) — **C 가 구조체를 돌려준다**: 출력 타입이 구조체면 그것을 적는다(cbe 가
            //   `struct lw_sty_N` 으로 선언하고 값으로 받는다). 전엔 `long long` 으로 선언 · 수신했다 — C 가 «conflicting types» 로
            //   거절하거나, 따로 지어 이으면 반환 레지스터를 잘못 읽었다(known-defects/ffi-import-struct-return).
            //   C 와 바이트 배치가 같다고 보일 수 있는 구조체만 받는다 — 인자로 넘기는 구조체와 같은 잣대(viewable)에 더해,
            //   C 구조체로 나가지 않는 것(레지스터 블록 · 액터 상태 · 배열 칸 · 128 비트 칸 · 폭을 적은 열거 칸)은 거절한다.
            if (d->out_tyname.size) {
                bool osf = false; proven_size_t osi = ir_struct_find(ir, d->out_tyname, &osf);
                if (osf && !d->out_ptr) {
                    const low_ir_struct_t *S = &ir->structs[osi];
                    bool bad = !S->viewable || S->is_mmio || S->is_actor_state || S->is_shadow
                            || low_ir_struct_has_enumlayout(ir, osi);
                    bad = bad || !ir_sret_ok(ir, osi, 0);
                    if (bad || osi >= 0xffff) {
                        low_diag_t rd = { .sev = LOW_SEV_ERROR, .code = "E-FFI-TYPE",
                            .msg = "a C function can give back a struct only when it has a byte layout — every field a sized "
                                   "number, an array of them, or such a struct (§6.9.2 (4c)); then its bytes are laid out as C lays them out. "
                                   "A register block, an actor's state, a 128-bit field or an enum field does not cross: "
                                   "let C fill a struct you pass as `unsafe_ptr`, or give back the fields one by one",
                            .line = f->line, .col = 0 };
                        (void)proven_array_push(&ir->diags, &rd); ir->ok = false;
                    } else {
                        d->out_sidx1 = (proven_u16)(osi + 1);
                        // ★ 태그 경로의 레코드는 `make` 자리의 칸 순서로 산다 — 단위가 이 구조체를 한 번도 짓지 않으면 자리가 없다.
                        //   C 가 돌려준 값을 되지을 자리를 하나 적어 둔다(칸 순서 = 구조체 순서 · 매개변수를 베끼는 자리와 같은 꼴).
                        if (!ir_sret_make(ir, osi, 0)) {
                            low_diag_t rd = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                                .msg = "this unit has no room left to rebuild the struct a C function gives back (the table of struct shapes is full)",
                                .line = f->line, .col = 0 };
                            (void)proven_array_push(&ir->diags, &rd); ir->ok = false;
                        }
                    }
                }
            }
            // 계약은 **경계에서** 검사된다 — 그것이 이 언어의 FFI 가 다른 이유다.
            ir_emit(&c, IRW_EXTERN, (proven_i64)i);
            { const low_op_header_t xh = low_op_header(f); const low_ir_rg_t g = ir_rg_of(pr, f, xh.out_s, xh.out_e); ir_rg_guard(&c, &g, f->line); }   // C 가 준 값도 잰다
            ir_emit(&c, IRW_RET, 0);
            d->code = (low_ir_ins_t *)(void *)c.code.data;
            d->ncode = c.code.len;
            d->nlocals = c.nlocals;
            d->mutref_locals = c.mutref;
            for (proven_size_t q = 0; q < c.nlocals && q < sizeof d->loc_meta / sizeof d->loc_meta[0]; q++) {   // ★ RFC-0054 §8-9 — C 원형의 인자 폭
                const ityp_t t = c.locals[q].ty;
                d->loc_meta[q] = (t.known && !t.flt && (t.bits == 8 || t.bits == 16 || t.bits == 32))
                               ? (proven_u16)(IR_TY_KNOWN | (t.sign ? IR_TY_SIGNED : 0) | t.bits) : 0;
                if (t.known && !t.flt && t.bits == 128 && q < 64) d->loc_w128 |= 1ull << q;   // ★ W-20261105-2304
            }
            d->lowered = true;
            continue;
        }
        const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids - 1] : NULL;
        // ★★★ **인라인 asm** (RFC-0041) — 이 op 의 몸이 **기계 명령**이다.
        //   컴파일러는 템플릿 **안을 안 읽는다**(어셈블러의 몫). 대신 **주변**을 안다:
        //   어느 값이 어느 레지스터로 들어가고, 무엇이 망가지고, 어느 ISA 인가.
        if (ir_asm_lower(&c, f, body, ir)) { /* 몸은 asm 이 전부다 */ }
        else ir_block(&c, body);
        if (!c.failed) {
            // 모든 갈래가 돌려주는 `match` 로 끝나는 몸: 끝에 닿는 것은 어느 갈래도 아닌 번호뿐이다 — 지어낸 0 이 아니라 멈춤을 낸다.
            if (low_op_ends_in_match(f, body)) ir_emit(&c, IRW_PANIC, IR_PANIC_ENUMCAST);
            else {
                ir_emit(&c, IRW_CONST, 0);   // implicit unit return at body end
                ir_emit(&c, IRW_RET, 0);
            }
            d->code = (low_ir_ins_t *)(void *)c.code.data;
            d->ncode = c.code.len;
            d->nlocals = c.nlocals;
            d->mutref_locals = c.mutref;
            static_assert(IR_MAXLOCALS <= sizeof d->loc_meta / sizeof d->loc_meta[0], "loc_meta holds every local");
            for (proven_size_t q = 0; q < c.nlocals; q++) {   // ★ RFC-0150 §8-10 — 선언 폭(8 · 16 · 32 비트 정수만)
                const ityp_t t = c.locals[q].ty;
                d->loc_meta[q] = (t.known && !t.flt && (t.bits == 8 || t.bits == 16 || t.bits == 32))
                               ? (proven_u16)(IR_TY_KNOWN | (t.sign ? IR_TY_SIGNED : 0) | t.bits) : 0;
                if (t.known && !t.flt && t.bits == 128 && q < 64) d->loc_w128 |= 1ull << q;   // ★ W-20261105-2304
            }
            d->lbuf_size = c.lbuf_off;   // ★ T2b-2 — 이 op 의 틀 안 나열 바이트
            d->lowered = true;
            d->xpairs = (low_ir_xpair_t *)(void *)c.xpairs.data; d->nxpairs = (proven_u16)c.xpairs.len;   // ★ W-20261104-1345
            d->xsites = (low_ir_xsite_t *)(void *)c.xsites.data; d->nxsites = (proven_u32)c.xsites.len;
            {   // RFC-0053 — 파일 합계와 **def 몫**을 같이 센다(§8-9: 계수의 가중 교정)
                proven_size_t p0 = ir->checks_proven, t0 = ir->checks_total;
                ir_interval(&c, f, d, &ir->checks_proven, &ir->checks_total);
                d->checks_proven = ir->checks_proven - p0;
                d->checks_total  = ir->checks_total  - t0;
            }
        } else {
            d->lowered = false;
            ir->ok = false;
            proven_array_destroy(&c.code);
            proven_array_destroy(&c.xpairs);
            proven_array_destroy(&c.xsites);
        }
    }
}

// ★★★ **인스턴스 dedup** (RFC-0012) — iface·def 해시가 **둘 다** 같은 def 은 같은 정의다.
//   내용주소화가 이미 그렇게 판정하는데(같은 해시) 뒤끝은 이름으로 심볼을 지어 본문을 두 번
//   찍고 있었다. 정본을 가리켜 접는다. ★ export/extern 은 **심볼 자체가 계약**이라 접지 않는다.
// ★ W-20261209-1712 — 전엔 def 마다 앞의 def 를 모두 견줬다(N²). 두 해시를 이어 붙인 64 바이트를 열쇠로
//   같은 열쇠의 def 만 넣은 차례로 본다 — 조건(아래 `e`)은 그대로 걸므로 «맞는 첫 def» 가 같다.
//   열쇠를 담을 자리를 못 잡으면 전처럼 모두 견준다.
static void ir_fold_twins(low_ir_t *ir) {
    proven_u8 (*dkey)[64] = (proven_u8 (*)[64])low_alloc(ir->ndefs ? ir->ndefs * 64 : 1);
    low_nidx_t dix = { 0 }; bool dix_ok = dkey != NULL;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        low_ir_def_t *d = &ir->defs[i];
        // ★ **액터 핸들러는 접지 않는다** — 심볼이 **함수 포인터로 디스패치**되므로 두 액터의 같은
        //   이름 핸들러가 한 심볼이 되면 디스패치가 갈린다(put_sym 이 이미 그 사고를 기록해 뒀다).
        //   export/extern 과 같은 이유다: 거기서는 **심볼 자체가 계약**이다.
        if (dix_ok) { memcpy(dkey[i], d->def_hash, 32); memcpy(dkey[i] + 32, d->iface_hash, 32); }
        const proven_u8str_view_t key_ = { dix_ok ? (const proven_byte_t *)dkey[i] : NULL, 64 };
        if (!(!d->lowered || d->is_export || d->is_extern || d->is_test || d->is_actor || d->par_wrap || d->bulk_id >= 0)) {
            for (int64_t j = dix_ok ? low_nidx_first(&dix, key_) : 0; dix_ok ? j >= 0 : (proven_size_t)j < i;
                 j = dix_ok ? low_nidx_next(&dix, j) : j + 1) {
                low_ir_def_t *e = &ir->defs[j];
                if (!e->lowered || e->is_export || e->is_extern || e->is_test || e->is_actor || e->canon_of || e->par_wrap || e->bulk_id >= 0) continue;
                if (memcmp(d->def_hash, e->def_hash, 32) == 0 &&
                    memcmp(d->iface_hash, e->iface_hash, 32) == 0) { d->canon_of = (void *)e; break; }
            }
        }
        if (dix_ok && !low_nidx_add(&dix, key_, (uint32_t)i)) dix_ok = false;   // 모자라면 이 뒤로는 훑는다
    }
    low_nidx_free(&dix); low_free(dkey);
}

// ★★★ RFC-0171 — `parallel do` 갈래의 부름(IR_CALL_PD): 받는 op 이 효과 없는 `fn` 이고(E-PARDO-BREACH) 무트랩이어야 한다(E-PARDO-MAY-TRAP ·
//   171-Q2 ⓐ · 판정은 소유자 결정 «나» — low_ir_mark_notrap_pardo). 부름을 고쳐 쓰는 패스 뒤라 받는 쪽이 마지막 것이다.
static void ir_pardo_callees(low_ir_t *ir) {
    bool any_pd = false;
    for (proven_size_t i = 0; i < ir->ndefs && !any_pd; i++)
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++)
            if (ir->defs[i].code[k].w == IRW_CALL && (ir->defs[i].code[k].a & IR_CALL_PD)) { any_pd = true; break; }
    if (any_pd) {
        static bool *pdok; static proven_size_t pdcap;   // ★ W-20261209-1712 — op 수만큼
        LOW_FIT(pdok, pdcap, ir->ndefs);
        low_ir_mark_notrap_pardo(ir, pdok);
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (!d->lowered) continue;
            for (proven_size_t k = 0; k < d->ncode; k++) {
                const low_ir_ins_t *in = &d->code[k];
                if (in->w != IRW_CALL || !(in->a & IR_CALL_PD)) continue;
                const proven_size_t ci = IR_CALL_IDX(in->a);
                const low_ir_def_t *ce = ci < ir->ndefs ? &ir->defs[ci] : NULL;
                const char *code = NULL, *msg = NULL;
                if (!ce || !ce->is_calc || ce->par_wrap || ce->bulk_id >= 0) {
                    code = "E-PARDO-BREACH";
                    msg = (ce && (ce->effects & IR_EFF_ATOMIC))
                        ? "this `parallel do` branch calls an op with `atomic` effects — there is no ordering point between "
                          "branches that run at the same time, so the branch is refused. Call it before or after the block (RFC-0171)"
                        : "this `parallel do` branch calls a `proc` — a branch calls a pure `fn`, so that nothing one branch does "
                          "(input/output, state, allocation, waiting) can be seen by another while they run together (RFC-0171)";
                } else {
                    bool rng = false;
                    if (!(in->a & IR_POL_PROVEN))
                        for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++) if (ce->prng[q].has_rng) rng = true;
                    if (rng || !pdok[ci]) {
                        code = "E-PARDO-MAY-TRAP";
                        msg = rng ? "this `parallel do` branch passes an argument whose declared range is not proven at the call — the "
                                    "range check could stop the program, and with branches running together which branch stops first "
                                    "would depend on the schedule. Prove the range before the block, or call it after `end` (RFC-0171)"
                                  : "this `parallel do` branch calls a `fn` that is not proven trap-free (division by zero, overflow, "
                                    "an index out of range, a narrowing that does not fit, a recursive call, or `panic` somewhere it "
                                    "reaches) — with branches running together, which trap comes first would depend on the schedule. "
                                    "Use wrap_/sat_ arithmetic or checks the analysis can prove, or call it after `end` (RFC-0171)";
                    }
                }
                if (!code) continue;
                low_diag_t td = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = IR_CALL_PD_LINE(in->a), .col = 0 };
                (void)proven_array_push(&ir->diags, &td);
                ir->ok = false;
            }
        }
    }
}

// ★ RFC-0165 (`any`/`all` 무트랩 자격 검사 · `PROVEN_NO_TRAP`, RFC-0164 공유 고정점)
static void ir_bulk_callees(low_ir_t *ir) {
    if (ir->nbulks) {
        static bool *notrap; static proven_size_t ntcap;   // ★ W-20261209-1712 — op 수만큼
        LOW_FIT(notrap, ntcap, ir->ndefs);
        low_ir_mark_notrap(ir, notrap);
        for (proven_size_t b = 0; b < ir->nbulks; b++) {
            const low_ir_bulk_t *bk = &ir->bulks[b];
            if (!bk->check_no_trap) continue;
            for (proven_u8 s = 0; s < bk->n_stage_ops; s++) {
                proven_size_t oi = bk->stage_ops[s];
                if (oi < ir->ndefs && notrap[oi]) continue;
                low_diag_t td = { .sev = LOW_SEV_ERROR, .code = "E-BULK-MAY-TRAP",
                    .msg = "parallel `bulk` with `any`/`all` requires every stage and predicate `fn` to be proven trap-free (`PROVEN_NO_TRAP`: no division by zero, arithmetic overflow, out-of-bounds index, or `panic`) so short-circuit order never disagrees with sequential execution (RFC-0165)",
                    .line = bk->line, .col = 0 };
                (void)proven_array_push(&ir->diags, &td);
                ir->ok = false;
                break;
            }
        }
    }
}

static low_ir_t low_ir_build_impl(proven_allocator_t work, const low_parse_result_t *pr) {
    g_ir_build_gen++;
    // ★★★ `build <mode> .` — **처리표를 켠다** (RFC-0008 §6.5).
    g_bmode = IR_BM_DEBUG; g_bdropped = 0;
    cert_reset();      // ★ 증명서는 **이 빌드의 것**이다 — 앞선 빌드의 것을 물려받지 않는다
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *bf = pr->forms[i];
        if (bf->kind != LOW_CST_FORM || bf->nkids < 2 || !is_atom(bf->kids[0])) continue;
        if (!veq(bf->kids[0]->tok.lex, "build") || !is_atom(bf->kids[1])) continue;
        if (veq(bf->kids[1]->tok.lex, "tier")) continue;    // ★ tier 축은 low_check 가 본다
        (void)low_ir_set_build_mode(bf->kids[1]->tok.lex);   // 알 수 없는 모드는 low_check 가 거절한다
    }
    low_ir_t ir = { .ok = true };
    ir.diags = PROVEN_ARRAY_INIT(work, low_diag_t, 8).value;

    ir.tabwork = work;   // ★ W-20261209-2214 — 표가 자랄 때 쓰는 할당자(ir_tab_grow)
    ir.cap_makes = IR_INIT_MAKES; ir.cap_errs = IR_INIT_ERRS; ir.cap_fields = IR_INIT_ERRS; ir.cap_strs = IR_INIT_STRS;
    proven_result_mem_mut_t mm = work.alloc_fn(work.ctx, IR_INIT_MAKES * sizeof(low_ir_make_t), alignof(low_ir_make_t));
    proven_result_mem_mut_t em = work.alloc_fn(work.ctx, IR_INIT_ERRS * sizeof(proven_u8str_view_t), alignof(proven_u8str_view_t));
    proven_result_mem_mut_t fm = work.alloc_fn(work.ctx, IR_INIT_ERRS * sizeof(proven_u8str_view_t), alignof(proven_u8str_view_t));
    proven_result_mem_mut_t stm = work.alloc_fn(work.ctx, IR_INIT_STRS * sizeof(proven_u8str_view_t), alignof(proven_u8str_view_t));
    if (mm.err != PROVEN_OK || em.err != PROVEN_OK || fm.err != PROVEN_OK || stm.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.makes = (low_ir_make_t *)(void *)mm.value.ptr;
    ir.errs = (proven_u8str_view_t *)(void *)em.value.ptr;
    ir.fields = (proven_u8str_view_t *)(void *)fm.value.ptr;
    ir.strs = (proven_u8str_view_t *)(void *)stm.value.ptr;
    // ★ 원소폭 표(1·2·4). 기본은 1 이라 0 으로 두면 안 된다 — 폭 0 은 나눗셈에서 죽는다.
    proven_result_mem_mut_t ewm = work.alloc_fn(work.ctx, IR_INIT_STRS, 1);
    if (ewm.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.strew = (proven_u8 *)(void *)ewm.value.ptr;
    for (proven_size_t i = 0; i < IR_INIT_STRS; i++) ir.strew[i] = 1;
    proven_result_mem_mut_t srm = work.alloc_fn(work.ctx, IR_MAXSREL * sizeof(struct low_ir_srel), alignof(struct low_ir_srel));   // 처음 크기 — 자란다(ir_room_srel)
    proven_result_mem_mut_t srf = work.alloc_fn(work.ctx, IR_INIT_STRS, 1);
    if (srm.err != PROVEN_OK || srf.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.srel = (struct low_ir_srel *)(void *)srm.value.ptr; ir.nsrel = 0; ir.cap_srel = IR_MAXSREL;
    ir.strrel = (proven_u8 *)(void *)srf.value.ptr;
    memset(ir.strrel, 0, IR_INIT_STRS);
    // ★ 리터럴 **값** 저장소(이스케이프 디코드 · 텍스트 리터럴 본문). 한계는 이름이 있고,
    //   넘으면 **거절한다**(조용히 자르지 않는다 — 잘린 문자열은 조용히 틀린 값이다).
    proven_result_mem_mut_t sbm = work.alloc_fn(work.ctx, IR_STRBUF, 1);
    if (sbm.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.strbuf = (proven_u8 *)(void *)sbm.value.ptr;
    ir.strbuf_cap = IR_STRBUF; ir.strbuf_len = 0;
    proven_result_mem_mut_t am = work.alloc_fn(work.ctx, 32 * sizeof(low_ir_asm_t), alignof(low_ir_asm_t));
    if (am.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.asms = (low_ir_asm_t *)(void *)am.value.ptr;
    memset(ir.asms, 0, 32 * sizeof(low_ir_asm_t));

    ir_ctx_t mod = { .work = work, .out = &ir };   // module-level tables live here
    // ★★ W-20261209-2214 — 모듈 표는 단위의 꼴 수로 잡는다(전엔 갈래 64 · 상수/별칭 32 칸이고 넘으면 거절했다).
    //   한 `let` 꼴은 상수 하나, 한 `type`/`newtype` 꼴은 별칭 하나, enum 꼴은 블록의 줄 수만큼 갈래를 넘지 않는다.
    //   표는 이 뒤로 늘지 않는다(def 마다 `c = mod` 로 포인터만 옮긴다). 조각은 ir.modmem 이 들고 low_ir_free 가 푼다.
    {
        proven_size_t nlet = 0, ntype = 0, nvar = 0, npf = 0, nmodn = 0, nuse = 0;
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0])) continue;
            const low_kw_t k0 = f->kids[0]->tok.kw;
            if (k0 == LOW_KW_LET) nlet++;
            else if (k0 == LOW_KW_TYPE || k0 == LOW_KW_NEWTYPE) ntype++;
            else if (k0 == LOW_KW_ENUM && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
                const low_cst_t *b_ = f->kids[f->nkids - 1];
                nvar += b_->nkids;
                for (proven_size_t j = 0; j < b_->nkids; j++) if (b_->kids[j]->kind == LOW_CST_FORM) npf += b_->kids[j]->nkids / 2;   // 칸 쌍의 위 한계
            }
            else if (k0 == LOW_KW_MODULE) nmodn++;
            else if (k0 == LOW_KW_USE) nuse++;
        }
        mod.cap_enumpf = npf ? npf : 1;
        mod.cap_let = nlet > IR_INIT_ALIAS ? nlet : IR_INIT_ALIAS;
        mod.cap_type = ntype > IR_INIT_ALIAS ? ntype : IR_INIT_ALIAS;
        mod.cap_enumv = nvar > IR_INIT_ENUMV ? nvar : IR_INIT_ENUMV;
        bool okm = true;
        #define IR_MODTAB(p, n) do { proven_result_mem_mut_t m_ = work.alloc_fn(work.ctx, (n) * sizeof *(p), alignof(max_align_t)); \
            if (m_.err != PROVEN_OK || ir.nmodmem >= sizeof ir.modmem / sizeof ir.modmem[0]) { okm = false; break; }          \
            memset(m_.value.ptr, 0, (n) * sizeof *(p)); ir.modmem[ir.nmodmem++] = m_.value.ptr;                                \
            (p) = (void *)m_.value.ptr; } while (0)
        IR_MODTAB(mod.enumv, mod.cap_enumv);      IR_MODTAB(mod.enum_owner, mod.cap_enumv); IR_MODTAB(mod.enum_np, mod.cap_enumv);
        IR_MODTAB(mod.enum_num, mod.cap_enumv);   IR_MODTAB(mod.enum_pname, mod.cap_enumv); IR_MODTAB(mod.enum_pty, mod.cap_enumv);
        IR_MODTAB(mod.enum_pfn, mod.cap_enumpf);  IR_MODTAB(mod.enum_pft, mod.cap_enumpf);
        // ★ W-20261210-0931 — 모듈 이름 · `use` 묶음도 단위의 꼴 수로 잡는다(전엔 256 칸이고 넘으면 말없이 버렸다)
        IR_MODTAB(mod.modnames, nmodn ? nmodn : 1); IR_MODTAB(mod.usebind, nuse ? nuse : 1); IR_MODTAB(mod.usemod, nuse ? nuse : 1);
        mod.cap_modnames = nmodn; mod.cap_use = nuse;
        IR_MODTAB(mod.mconst, mod.cap_let);       IR_MODTAB(mod.mconstv, mod.cap_let);      IR_MODTAB(mod.mconstt, mod.cap_let);
        IR_MODTAB(mod.mdata, mod.cap_let);        IR_MODTAB(mod.mdatand, mod.cap_let);
        IR_MODTAB(mod.slice_alias, mod.cap_type); IR_MODTAB(mod.alias_ebits, mod.cap_type); IR_MODTAB(mod.bool_alias, mod.cap_type); IR_MODTAB(mod.bool_akind, mod.cap_type); IR_MODTAB(mod.ty_alias, mod.cap_type);
        IR_MODTAB(mod.ty_alias_ty, mod.cap_type); IR_MODTAB(mod.ptr_alias, mod.cap_type);
        #undef IR_MODTAB
        if (!okm) {   // ★ W-20261210-0931 — 말없이 물러나지 않는다
            low_diag_t md = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT", .msg = "the module tables could not be allocated (out of memory)", .line = 0, .col = 0 };
            (void)proven_array_push(&ir.diags, &md);
            ir.ok = false; return ir;
        }
    }
    // ★★★★★ **이전이 끝났다 — 기본이 거절이다** (2026-08-25).
    //   코퍼스의 붙임점 필드 접근이 **0** 이 된 것을 재고 나서 뒤집었다(STRICT 거부
    //   14 = 기준선 14). 되돌릴 문(`LOWENT_ALLOW_GLUED_FIELD`)은 남긴다 — 저장소
    //   **밖**의 코드가 있을 수 있고, 문을 없애는 것과 기본을 바꾸는 것은 다른 일이다.
    mod.allow_glued_field = getenv("LOWENT_ALLOW_GLUED_FIELD") != NULL;
    // ★ 선언된 모듈 이름 수집 (한정 타입 정규화용, RFC-0011).
    for (proven_size_t i = 0; i < pr->nforms && mod.nmodnames < mod.cap_modnames; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && is_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_MODULE && is_atom(f->kids[1]))
            mod.modnames[mod.nmodnames++] = f->kids[1]->tok.lex;
    }
    // ★ `use <모듈> from "…" [as <별칭>] .` — 묶인 이름과 그 모듈을 짝지어 둔다(슬라이스 ②).
    //   별칭이 없으면 묶인 이름 = 모듈 이름이다. 이 표가 `Y.op` 를 **Y 가 가리키는 모듈 안에서**
    //   찾게 해 준다 — 그 전까지는 머리를 떼고 맨이름으로 찾았다.
    for (proven_size_t i = 0; i < pr->nforms && mod.nusebind < mod.cap_use; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_USE || !is_atom(f->kids[1])) continue;
        proven_u8str_view_t m = f->kids[1]->tok.lex, bind = m;
        for (proven_size_t j = 2; j + 1 < f->nkids; j++)
            if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "as") && is_atom(f->kids[j + 1])) {
                bind = f->kids[j + 1]->tok.lex; break;
            }
        mod.usebind[mod.nusebind] = bind; mod.usemod[mod.nusebind] = m; mod.nusebind++;
    }

    // ★★★ **구성 손잡이를 읽는다** (RFC-0036 D5) — `build option <n> …` · 해결본(`lowent.config`)을 얹는다. ir_options_load(위).
    ir_options_load(&mod, pr);
    // ★★★ **의존은 강제된다.** `hz depends smp` 인데 smp 가 꺼진 채 hz 를 켜면, 그 빌드는
    //   **존재하지 않는 구성**이다. Kconfig 가 하는 일이 정확히 이것이고, 하지 않으면
    //   그 의존 선언은 **장식**이다(검사되지 않는 중복은 거짓말로 썩는다).
    // ★★ **`choice` 손잡이에는 「꺼짐」이 없다** (결함 노트 #18, 2026-09-16). 전에는 `val == 0`
    //   하나로 「켜져 있는가」를 재서, `hz choice 100 250 . depends smp .` 처럼 0 을 고를 수 없는
    //   손잡이가 **늘 켜진 것**이 됐다 — 그래서 `smp` 를 끄는 구성이 하나도 존재할 수 없었다
    //   (`hz` 를 적든 안 적든 `E-CONFIG-DEPENDS`). 아무 구성으로도 끌 수 없는 손잡이는 손잡이가
    //   아니다. ⇒ bool 은 그대로 강제하고(켠 채로 바탕이 꺼지면 거절), `choice`·`int` 는
    //   「의존이 안 맞으면 이 손잡이는 **쓰이지 않는다**」로 읽는다. 해결본이 굳이 값을 고르면
    //   그 값이 **버려진다는 것**을 알린다 — 거절이 아니라 알림이다(RFC-0115 §8-21 은 이것을
    //   기록으로 남긴다: 정본이 `choice` 의 의존을 적지 않았다).
    for (proven_size_t i = 0; i < g_nopt; i++) {
        if (!g_opt[i].has_dep) continue;
        ir_opt_t *d = ir_opt_find(proven_u8str_view_from_cstr(g_opt[i].dep));
        if (!d) {
            ir_fail(&mod, "E-OPT-DEPENDS", "this option depends on an option that does not exist",
                    g_opt[i].line);
            continue;
        }
        if (d->val != 0) continue;                       // 바탕이 켜져 있다 — 볼 것이 없다
        if (g_opt[i].kind == 0) {                        // bool: 켠 채로 바탕이 꺼졌으면 없는 빌드다
            if (g_opt[i].val != 0)
                ir_fail(&mod, "E-CONFIG-DEPENDS", "this option is ON while the option it depends on is "
                        "OFF. That build does not exist — and without this check the `depends` clause "
                        "is decoration", g_opt[i].line);
            continue;
        }
        if (g_opt[i].from_cfg)                           // choice/int: 고른 값이 버려진다
            ir_warn_at(&mod, "W-CONFIG-DEPENDS",
                       "the config picks a value for this option while the option it DEPENDS ON is off. "
                       "A `choice` knob has no `off` position, so this is not an impossible build — but "
                       "the knob is out of play, and any code that still reads it is reading a setting "
                       "for a feature that is turned off. Guard that code with the option this one "
                       "depends on, drop this line from the config, or drop the `depends`",
                       g_opt[i].line, NULL);
    }

    // ★★ W-20261209-2214 — 구조체 표는 **미리 잡는다**(전엔 32 칸이고, 넘는 구조체는 **조용히** 빠졌다 — 그 이름을 쓴 자리가
    //   «없는 이름» 이라고 프로그램을 탓했다). 칸이 낮추는 동안 포인터로 잡히므로 옮길 수 없다 ⇒ 자라지 않고 처음부터 넉넉히:
    //   표에 오르는 꼴(actor · struct · enum · type/newtype · 쓰면 segments 하나)의 수 B, 그림자는 한 구조체에 많아야 둘
    //   (배치 그림자 하나 · 정규 그림자 하나 — 배치 그림자의 정규 그림자까지 셋째)이라 3B + 8 칸이다. 끝은 IR_MAXSTRUCTS.
    {
        proven_size_t nb = ir_unit_mentions(pr, "segments") ? 1 : 0;   // `segments` 의 몫은 쓰는 단위에만(그래야 65535 개가 다 든다)
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0])) continue;
            const low_kw_t k0 = f->kids[0]->tok.kw;
            if (k0 == LOW_KW_ACTOR || k0 == LOW_KW_STRUCT || k0 == LOW_KW_ENUM || k0 == LOW_KW_TYPE || k0 == LOW_KW_NEWTYPE) nb++;
        }
        if (nb > IR_MAXSTRUCTS) {
            low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                             .msg = "this compilation unit declares more than 65535 struct-like types (struct · actor · enum · type); "
                                    "a struct number is 16 bits in the IR (W-20261209-2214). Split the unit",
                             .line = 0, .col = 0 };
            (void)proven_array_push(&ir.diags, &d);
            ir.ok = false; return ir;
        }
        ir.cap_structs = 3 * nb + 8;
        if (ir.cap_structs < 32) ir.cap_structs = 32;
        if (ir.cap_structs > IR_MAXSTRUCTS) ir.cap_structs = IR_MAXSTRUCTS;
    }
    proven_result_mem_mut_t sm = work.alloc_fn(work.ctx, ir.cap_structs * sizeof(low_ir_struct_t), alignof(low_ir_struct_t));
    if (sm.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.structs = (low_ir_struct_t *)(void *)sm.value.ptr;
    memset(ir.structs, 0, ir.cap_structs * sizeof(low_ir_struct_t));

    ir_actor_states(&ir, pr);

    if (!ir_segments_struct(&ir, pr)) return ir;

    // ★★★ pass 0a: **모듈 수준 `let` = 이름 붙은 상수** (2026-07-14).
    //   `let NAME be [T] <comptime>` — 초기값은 **컴파일타임에 알려져야** 한다.
    //   ★ 모듈 수준 `var` 는 **아직 아니다**: RFC-0029 는 그것을 **가변 전역**으로 정의하고
    //     `state` 효과·escape-safe·concurrency-gated 를 요구한다. 그것을 강제할 준비가 되기
    //     전까지 **거절한다** — 조용히 상수처럼 굴게 두면 그것이 곧 거짓말이다.
    mod.nmconst = 0; mod.nmdata = 0;
    // ★ W-20261209-2214 — 접기를 미룬 상수의 자리표(전엔 32 칸의 스택 배열). `let` 꼴 수만큼.
    const low_cst_t **pend = low_zalloc(mod.cap_let, sizeof *pend), **pendv = low_zalloc(mod.cap_let, sizeof *pendv);
    proven_size_t *pendi = low_zalloc(mod.cap_let, sizeof *pendi), npend = 0;
    bool *done = low_zalloc(mod.cap_let, sizeof *done); proven_u8str_view_t *hide = low_zalloc(mod.cap_let, sizeof *hide);
    if (!pend || !pendv || !pendi || !done || !hide) { low_free(pend); low_free(pendv); low_free(pendi); low_free(done); low_free(hide); ir.ok = false; return ir; }
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0])) continue;
        low_kw_t kw0 = f->kids[0]->tok.kw;
        if (kw0 == LOW_KW_VAR) {
            low_diag_t vd = { .sev = LOW_SEV_ERROR, .code = "E-IR-UNSUP",
                              .msg = "a module-level `var` is a MUTABLE GLOBAL. RFC-0029 allows it "
                                     "— but only with the harms removed: escape-safe (it may hold "
                                     "only owned/values, never a region reference), a visible "
                                     "`state` effect that PROPAGATES to every caller, and a "
                                     "concurrency gate. None of that is enforced yet, so the tool "
                                     "REFUSES rather than let it quietly behave like a constant. "
                                     "For a named constant, write `let`",
                              .line = f->line, .col = 0 };
            (void)proven_array_push(&ir.diags, &vd);
            ir.ok = false;
            continue;
        }
        if (kw0 != LOW_KW_LET || !is_atom(f->kids[1])) continue;
        proven_size_t be = f->nkids;
        for (proven_size_t j = 2; j < f->nkids; j++)
            if (is_atom(f->kids[j]) && f->kids[j]->tok.kw == LOW_KW_BE) { be = j; break; }
        if (be + 1 >= f->nkids || !is_atom(f->kids[be + 1])) {
            low_diag_t cd = { .sev = LOW_SEV_ERROR, .code = "E-CONST-NOTCOMPTIME",
                              .msg = "a module-level `let` is a NAMED CONSTANT — its value must be "
                                     "known at COMPILE TIME (a literal). A module constant that had "
                                     "to be computed at run time would need a place to run, and an "
                                     "order to run in, and then it would not be a constant",
                              .line = f->line, .col = 0 };
            (void)proven_array_push(&ir.diags, &cd);
            ir.ok = false;
            continue;
        }
        // ★★ RFC-0015 §6.3 (2026-10-30 · W-20261030-2243) — 배열 모듈 상수: `let CRC array 256 u32 comptime crc_table . . .`(RFC-0015 §6.5 의 예).
        //   low_using 이 타입을 `slice T` 로 적었다. 값은 번역할 때 돈 `fn` 의 바이트이고, 이름을 읽는 자리마다 읽기 전용 상수 풀의 같은 한 자리를 본다.
        if (be + 3 == f->nkids && is_atom(f->kids[be + 1]) && veq(f->kids[be + 1]->tok.lex, "comptime")) {
            proven_u8str_view_t ael; proven_size_t aen; bool adone;
            if (low_ctfe_call_array(f->kids[be + 2], &ael, &aen, &adone)) {
                IR_LIMIT(&ir, mod.nmdata >= mod.cap_let, "array module constants");
                if (mod.nmdata < mod.cap_let) { mod.mdata[mod.nmdata] = f->kids[1]->tok.lex; mod.mdatand[mod.nmdata++] = f->kids[be + 2]; }
                continue;
            }
        }
        proven_i64 cv;
        // ★★★ RFC-0154 §8-19 (나) (2026-10-30 · W-20261030-1440) — 값이 `comptime <식>` 이어도 된다: `let K u64 comptime mul 4 8 . . .`.
        //   그 식은 값 자리의 `comptime` 과 같은 접기로 접고, 다른 모듈 상수를 읽을 수 있다. 앞뒤 순서는 묻지 않는다 — 아직 못 접은 것은
        //   아래에서 다른 상수가 다 선 뒤에 다시 본다. 셈으로 적은 값(`let K u64 mul 4 8 . .`)은 전처럼 거절한다: 번역 시점에 셈한다는 것이
        //   글에 보여야 한다(실행 때 셈할 자리가 모듈 맨 위에는 없다).
        const bool ctx = is_atom(f->kids[be + 1]) && veq(f->kids[be + 1]->tok.lex, "comptime") && be + 3 == f->nkids;
        if (!ctx && (!ir_int_lit(f->kids[be + 1]->tok.lex, &cv) || be + 2 != f->nkids)) {
            low_diag_t cd = { .sev = LOW_SEV_ERROR, .code = "E-CONST-NOTCOMPTIME",
                              .msg = "a module-level `let` is a NAMED CONSTANT — its value must be "
                                     "known at compile time: an integer literal, or `comptime <expr>` "
                                     "(`let K u64 comptime mul 4 8 . . .`). An expression without "
                                     "`comptime` is not folded here",
                              .line = f->line, .col = 0 };
            (void)proven_array_push(&ir.diags, &cd);
            ir.ok = false;
            continue;
        }
        if (mod.nmconst < mod.cap_let && npend < mod.cap_let) {
            mod.mconst[mod.nmconst] = f->kids[1]->tok.lex;
            mod.mconstv[mod.nmconst] = ctx ? 0 : cv;
            mod.mconstt[mod.nmconst] = ity_of_decl_c(&mod, f, 2, be);
            if (ctx) { pend[npend] = f; pendv[npend] = f->kids[be + 2]; pendi[npend] = mod.nmconst; npend++; }
            mod.nmconst++;
        } else {
            IR_LIMIT(&ir, true, "module constants");
        }
    }
    // `comptime` 로 적은 모듈 상수 — 표에 이름은 섰지만 값은 아직이다. 못 접은 이름이 보이지 않게 표를 잠시 줄여 접고, 한 바퀴에 하나도
    //   못 접으면 남은 것은 거절한다(다른 상수를 읽다 돌아오는 고리 · 상수가 아닌 이름 · 넘침).
    if (npend) {
        // (done · hide 는 위에서 잡았다)
        proven_size_t left = npend;
        for (bool prog = true; left && prog; ) {
            prog = false;
            for (proven_size_t q = 0; q < npend; q++) {
                if (done[q]) continue;
                // 아직 못 접은 상수의 이름을 표에서 가린다(값 0 으로 읽히면 거짓 상수가 된다)
                proven_size_t nh = 0;
                for (proven_size_t r = 0; r < npend; r++) if (!done[r]) { hide[nh++] = mod.mconst[pendi[r]]; mod.mconst[pendi[r]] = (proven_u8str_view_t){ 0 }; }
                proven_i64 v; const low_ctfe_names_t nm = ir_ctfe_names(&mod);
                ir_ctfe_record(&mod, pendv[q]);   // ★ 2026-10-31 — 부르는 `fn` 의 슬라이스 인자(배열 · 슬라이스 모듈 상수 · 글)를 미리 짓는 동안 적는다
                const bool ok = ir_ctfe_fold(pendv[q], &nm, &v, IR_CTFE_FUEL);
                nh = 0;
                for (proven_size_t r = 0; r < npend; r++) if (!done[r]) mod.mconst[pendi[r]] = hide[nh++];
                if (ok) { mod.mconstv[pendi[q]] = v; done[q] = true; left--; prog = true; }
            }
        }
        for (proven_size_t q = 0; q < npend; q++) {
            if (done[q]) continue;
            low_diag_t cd = { .sev = LOW_SEV_ERROR, .code = "E-CONST-NOTCOMPTIME",
                              .msg = "this module constant's `comptime` expression could not be folded — it may "
                                     "read a name that is not a constant, read a constant that reads it back, or "
                                     "overflow (what folds: integer literals, other module constants, `machine.*`, "
                                     "`native_lanes t`, `config <name>` and the pure scalar ops)",
                              .line = pend[q]->line, .col = 0 };
            (void)proven_array_push(&ir.diags, &cd);
            ir.ok = false;
        }
    }

    // ★ RFC-0015 §6.3 — 배열 모듈 상수의 `comptime` 자리: 미리 짓는 동안 인자의 값을 적는다(다른 모듈 상수가 다 선 뒤 — 인자가 그것을 읽어도 된다).
    //   답은 수가 아니라서 접기는 언제나 false 다 — 부르는 길(ctfe_u)이 자리에 인자를 적는 것만이 여기의 일이다.
    for (proven_size_t q = 0; q < mod.nmdata; q++) {
        ir_ctfe_record(&mod, mod.mdatand[q]);
        // ★ 2026-10-31 — 읽는 자리가 없어도 거절은 선언에서 말한다(정수 모듈 상수와 같다 — 못 지은 상수를 조용히 두지 않는다)
        const char *why = g_cc_prepass ? NULL : low_ctfe_call_why(mod.mdatand[q]);
        if (why) {
            low_diag_t cd = { .sev = LOW_SEV_ERROR, .code = "E-CONST-NOTCOMPTIME", .msg = why, .line = mod.mdatand[q]->line, .col = 0 };
            (void)proven_array_push(&ir.diags, &cd);
            ir.ok = false;
        }
    }

    ir_type_decls(&ir, &mod, pr);

    // ★★★ **같은 이름에 번호가 둘이었다** — 그리고 그것이 **조용히 틀린 답**을 냈다.
    //
    //   오류 값은 **오류-이름 표**의 인덱스이고(IRW_WRAP_ERR / error_value),
    //   enum 변형 리터럴은 **변형 표**의 인덱스다(RFC: enum 값 = 변형 인덱스, 런타임 태그 없음).
    //   두 표는 **순서가 다르다.** 그래서:
    //
    //       if eq (error_value r) delta . do … end       ← r 은 진짜로 err delta 인데
    //
    //   **거짓**이 나왔다. 프로그램이 자기 오류를 자기 이름과 비교하는데 **틀린 답**을 받는다.
    //   진단도 없이. 이것이 가장 나쁜 종류다 — 컴파일되고, 실행되고, **틀린다.**
    //
    //   ⇒ 두 표를 **하나의 번호로** 묶는다: 변형 이름들을 **변형 표와 같은 순서로** 오류 표에
    //     미리 심는다. 그러면 모든 enum 변형에서 `err-index == variant-index` 다.
    //     (enum 없이 쓰는 자유 오류 이름은 그 뒤에 붙는다 — 언어가 그 형태도 허용한다.)
    // ★ RFC-0150 §8-31 — 폭을 적은 열거의 칸마다 (번호, 순번) 짝을 표에 싣는다. 모든 선언을 읽은 뒤라 열거가 구조체 뒤에 적혀도 된다.
    //   ★ W-20261209-2214 — 표의 칸 수를 먼저 센다(전엔 512 칸이고 넘으면 **조용히** 잘랐다 — 잘린 칸의 갈래는 «어느 갈래도 아니다» 가 됐다).
    {
        proven_size_t need = 0;
        for (proven_size_t si = 0; si < ir.nstructs; si++)
            for (proven_size_t q = 0; q < ir.structs[si].nf; q++) {
                const low_ir_sfield_t *sf = &ir.structs[si].f[q];
                if (!sf->ename.size) continue;
                const proven_u8str_view_t en = low_view_after_last(sf->ename, '.');
                for (proven_size_t vi = 0; vi < mod.nenumv; vi++) if (proven_u8str_view_eq(mod.enum_owner[vi], en)) need++;
            }
        if (need > 65535) {   // elo · ehi 가 16 비트다
            low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                             .msg = "this compilation unit has more than 65535 (field, variant) pairs of width-declared enums in struct fields; "
                                    "the per-field range is 16 bits (W-20261209-2214)", .line = 0, .col = 0 };
            (void)proven_array_push(&ir.diags, &d); ir.ok = false; need = 0;
        }
        ir.enum_tab_num = low_zalloc(need ? need : 1, sizeof *ir.enum_tab_num);
        ir.enum_tab_vi = low_zalloc(need ? need : 1, sizeof *ir.enum_tab_vi);
        if (!ir.enum_tab_num || !ir.enum_tab_vi) { ir.ok = false; return ir; }
        ir.cap_enum_tab = need;
    }
    for (proven_size_t si = 0; si < ir.nstructs; si++)
        for (proven_size_t q = 0; q < ir.structs[si].nf; q++) {
            low_ir_sfield_t *sf = &ir.structs[si].f[q];
            if (!sf->ename.size) continue;
            proven_u8str_view_t en = low_view_after_last(sf->ename, '.');
            sf->elo = (proven_u16)ir.nenum_tab;
            for (proven_size_t vi = 0; vi < mod.nenumv && ir.nenum_tab < ir.cap_enum_tab; vi++)
                if (proven_u8str_view_eq(mod.enum_owner[vi], en)) {
                    ir.enum_tab_num[ir.nenum_tab] = mod.enum_num[vi]; ir.enum_tab_vi[ir.nenum_tab++] = (proven_i64)vi;
                }
            sf->ehi = (proven_u16)ir.nenum_tab;
        }
    for (proven_size_t i = 0; i < mod.nenumv && ir_room_errs(&ir); i++) {
        bool have = false;
        for (proven_size_t q = 0; q < ir.nerrs; q++)
            if (proven_u8str_view_eq(ir.errs[q], mod.enumv[i])) { have = true; break; }
        if (!have) ir.errs[ir.nerrs++] = mod.enumv[i];
    }

    // ★★ **투명 별칭**(SPEC-004 §89): `type X is Y` 면 **X 와 Y 는 같은 타입이다.**
    //   그런데 IR 은 구조체 별칭을 전혀 몰랐다:
    //     type p2 is pt .   →   `view s as p2` = "선언된 구조체가 아니다"
    //                           `input q p2`   = 구조체 파라미터로 안 잡힌다
    //   명세가 "같은 타입" 이라고 한 것을 도구가 **다른 타입으로 취급**했다.
    //   같은 레이아웃을 그 이름으로도 등록한다. (별칭의 별칭까지 — 그래서 고정점까지 돈다.)
    for (int round = 0; round < 4; round++) {
        bool grew = false;
        for (proven_size_t i = 0; i < pr->nforms && ir.nstructs < ir.cap_structs; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) ||
                f->kids[0]->tok.kw != LOW_KW_TYPE || !is_atom(f->kids[1]) || !is_atom(f->kids[2]))
                continue;
            bool have; (void)ir_struct_find(&ir, f->kids[1]->tok.lex, &have);
            if (have) continue;                                  // 이미 등록됨
            bool src; proven_size_t si = ir_struct_find(&ir, f->kids[2]->tok.lex, &src);   // ★ `is` 제거: 대상은 kids[2]
            if (!src) continue;                                  // 구조체 별칭이 아니다
            ir.structs[ir.nstructs] = ir.structs[si];            // **같은 레이아웃**
            ir.structs[ir.nstructs].name = f->kids[1]->tok.lex;  // …새 이름으로
            // ★ W-20261210-0931 — 칸 목록은 포인터다. 별칭도 제 목록을 가진다(뒤 패스가 칸을 고칠 때 원본까지 바뀌지 않게)
            if (!ir_sf_own(&ir, &ir.structs[ir.nstructs])) { ir.ok = false; break; }
            ir.nstructs++;
            grew = true;
        }
        if (!grew) break;
    }

    // ★★ op 같은 form 의 **평평한 목록**. actor 의 `on` 핸들러는 actor 블록 **안**에 있으므로
    //   최상위만 훑으면 **통째로 사라진다** — 그것이 바로 이 버그였다(IR 0 defs).
    //   여기서 한 번 모으고, pass1/pass2 는 이 목록을 돈다. `sidx` = 그 핸들러가 속한 actor
    //   상태 레코드의 인덱스(핸들러의 유일한 파라미터가 그 인스턴스다).
    // ★ `owner` = 이 form 이 놓인 **모듈**(RFC-0060 재개). 여러 파일이 한 단위로 링크되므로
    //   `module X .` 이 여러 번 나오고, 그 사이의 선언이 X 의 것이다. 선형 훑기로 충분하다.
    // ★ W-20261209-1712 — 전엔 스택에 [IR_MAXOPS] 칸. 이제 올 수 있는 수(최상위 폼 + 액터 블록 안의 폼)만큼 작업 아레나에.
    proven_size_t opfcap = 1;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; opfcap++;
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
            opfcap += f->kids[f->nkids - 1]->nkids;
    }
    proven_result_mem_mut_t om_ = work.alloc_fn(work.ctx, opfcap * sizeof(ir_opf_t), alignof(ir_opf_t));
    if (om_.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir_opf_t *opf = (ir_opf_t *)(void *)om_.value.ptr;
    proven_size_t nops = 0;
    proven_u8str_view_t cur_mod = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE && is_atom(f->kids[1])) { cur_mod = f->kids[1]->tok.lex; continue; }
        if (nops >= IR_MAXOPS) { IR_LIMIT(&ir, true, "ops"); break; }
        if (kw == LOW_KW_FN || kw == LOW_KW_PROC || kw == LOW_KW_TEST) {
            // ★★★ **제네릭 틀은 낮추지 않는다** (RFC-0021). 단형화가 호출 자리를 전부 인스턴스
            //   (`op#T`·`op#4`)로 바꾸므로 틀 자신은 **부를 수 없다**. 그런데 틀의 몸은 comptime
            //   파라미터를 참조하고 그 파라미터는 지워지므로, 낮추면 **미정의 이름**이 된다.
            //   ★ 타입 파라미터만 있을 땐 이 병이 안 보였다 — 몸이 `t` 를 **값으로 안 썼기** 때문이다.
            //     값 comptime 파라미터를 접기 시작하니 비로소 드러났다(`mul x k` 의 `k`).
            if (low_is_generic_template(f)) continue;
            opf[nops].f = f; opf[nops].sidx = -1; opf[nops].owner = cur_mod; nops++;
            continue;
        }
        if (kw != LOW_KW_ACTOR || !is_atom(f->kids[1])) continue;
        bool afound; proven_size_t as = ir_struct_find(&ir, f->kids[1]->tok.lex, &afound);
        if (!afound) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            if (nops >= IR_MAXOPS) { IR_LIMIT(&ir, true, "ops"); break; }
            const low_cst_t *h = blk->kids[j];
            if (h->kind != LOW_CST_FORM || h->nkids < 2 || !is_atom(h->kids[0])) continue;
            // ★ 액터 블록 **안에 있다는 것**이 곧 "핸들러다" 이다 — `on` 은 필요 없었다.
            low_kw_t hk = h->kids[0]->tok.kw;
            if (hk != LOW_KW_FN && hk != LOW_KW_PROC) continue;
            opf[nops].f = h; opf[nops].sidx = (int)as; opf[nops].owner = cur_mod; nops++;
        }
    }
    // ★ W-20261209-1712 — def 표는 op 폼의 수 + 합성 청크 워커(`__bulk_<k>`, 많아야 IR_MAXBULKS)만큼. 전엔 늘 IR_MAXOPS 칸.
    //   def 는 이 둘에서만 생긴다(ndefs++ 두 자리) — 그러니 칸이 모자랄 수 없다.
    const proven_size_t defcap = nops + IR_MAXBULKS;
    proven_result_mem_mut_t dm = work.alloc_fn(work.ctx, defcap * sizeof(low_ir_def_t), alignof(low_ir_def_t));
    if (dm.err != PROVEN_OK) { ir.ok = false; return ir; }
    ir.defs = (low_ir_def_t *)(void *)dm.value.ptr;
    memset(ir.defs, 0, defcap * sizeof(low_ir_def_t));
    for (proven_size_t i = 0; i < defcap; i++) ir.defs[i].bulk_id = -1;

    ir_op_heads(&ir, &mod, pr, work, opf, nops);

    // ★ 2026-10-31 (W-20261031-1118) — 모듈 상수의 `comptime` 자리를 구조체 배치가 선 뒤 한 번 더 적는다: 위에서 적을 때는 구조체가 아직
    //   없어서 구조체 · 구조체 슬라이스 인자를 읽지 못했다(이미 적은 자리는 ir_ctfe_record 가 건너뛴다)
    for (proven_size_t q = 0; q < npend; q++) ir_ctfe_record(&mod, pendv[q]);
    low_free(pend); low_free(pendv); low_free(pendi); low_free(done); low_free(hide);   // ★ W-20261209-2214 — 접기를 미룬 상수의 자리표
    pend = pendv = NULL; pendi = NULL; done = NULL; hide = NULL;
    for (proven_size_t q = 0; q < mod.nmdata; q++) ir_ctfe_record(&mod, mod.mdatand[q]);

    ir_op_bodies(&ir, &mod, pr, work, opf, nops);

    // pass 3: SCC fixed-point Merkle def-hashes
    ir_def_hashes(work, &ir);
    ir_static_check(&ir);    // `static` 등급: 증명 못 한 부름 · 반환은 거절
    ir_contract_calls(&ir);  // ★ RFC-0187 M2 — 계약 식의 부름: 순수한 `fn` 만, 되돌아오는 고리 없이(부름을 고쳐 쓰는 패스 전)
    ir_frame_windows(&ir);   // ★ RFC-0132 P4e — 풀 셈이 틀 창에 드는 값을 빼려면 먼저 센다(아래 패스는 부르는 곳만 고쳐 쓴다 — 칸 수는 그대로다)
    ir_pool_scan(&ir);   // ★ RFC-0150 §8-11 — 풀을 되감지 못하는 반복을 찾는다(저자 경고 · 아래)
    ir_fold_twins(&ir);
    ir_call_through_forwarders(&ir);
    ir_excl_skip(&ir);       // ★ W-20261104-1345 — 모든 부름 자리가 보증하는 겹침 검사를 지운다(부름을 고쳐 쓴 뒤 — 받는 쪽이 마지막 것이다)
    ir_frame_windows(&ir);   // ★ RFC-0132 P4e — 마지막 IR 에서 다시 센다(위 패스가 부름을 고쳐 썼다 — 같은 수가 나와야 한다)
    ir_pardo_callees(&ir);
    ir_bulk_callees(&ir);
    work.free_fn(work.ctx, opf);
    return ir;
}

/* low_irw_name — **op 이름표는 IR 코어의 것**이다. 문 하강 표지 안에 살고 있었으나
   책임으로 보면 `low_ir.c` 쪽이라 되돌렸다 (WO-0165). ☞ 구획 표지가 곧 책임은 아니다.
   ★ 이 자리는 `oracle-coverage` 가 **파일 이름으로** 찾던 곳이라 게이트가 즉시 울었다. */

static void hex8(const proven_u8 *h, char out[17]) {
    static const char hexd[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8; i++) { out[2 * i] = hexd[h[i] >> 4]; out[2 * i + 1] = hexd[h[i] & 15]; }
    out[16] = 0;
}

// ★★★ **`.lowdb` — 내용주소 해시를 사이드파일로 낸다** (RFC-0012, 2026-07-20).
//
//   ☞ 해시는 **여태 계산만 되고 버려졌다.** `--ir` 이 화면에 찍을 뿐이라, 다음 실행이 이전
//     실행과 대조할 방법이 없었다 ⇒ RFC-0012 의 중심 주장인 *"변한 op 과 그 의존자만 다시
//     짓는다"* 가 **검사할 수 없는 주장**이었다. 검사되지 않는 주장은 §0 이 말하는 그것이다.
//
//   ★★ 이 파일이 **캐시 키로 쓸 만한지**를 이제 잴 수 있다:
//     ① 같은 소스 → **같은 바이트**(결정적이어야 한다. 안 그러면 캐시가 늘 빗나간다)
//     ② op 하나를 고치면 **그 op 의 def 해시만** 바뀐다(안 그러면 재사용할 것이 없다)
//     ③ **주석·서식만 바꾸면 아무것도 안 바뀐다**(canonical IR 은 표면을 안 본다)
//   ⇒ 골든이 셋 다 잰다. **증분 빌드 자체는 아직 안 지었다** — 그 전제부터 재는 것이 순서다.
//
//   형식: 사람이 읽고 `diff` 할 수 있는 텍스트. 줄 순서는 **선언 순서**(재현 가능).
// ★★★ 증명서 방출 — `--emit-proof`. **사람이 읽고 `diff` 할 수 있는** 텍스트다(lowdb 와 같은 결).
//   한 줄 = 지운 검사 하나.  `<op> <pc> <opcode> <rule> <수…>`
//   ☞ 검증기(`scripts/check-certificates.py`)가 이 줄만 보고 **규칙의 산술을 다시 한다.**
int low_ir_emit_proof(const low_ir_t *ir, low_out_t *out) {
    low_puts(out, "lowproof 1\n");
    // ★★★ **덮지 못한 자리를 먼저 말한다.** 지운 검사 수(분석기가 센 것)와 증명서 수가
    //   다르면, 그 차이만큼은 **근거 없이 지워진 것**이다 — 검증기가 그것을 보고해야 한다.
    //   (증명서를 붙이지 않은 규칙이 남아 있다는 뜻이고, 그 사실을 숨기면 이 파일이
    //    "전부 검증됐다" 로 읽힌다. 15장 오라클과 같은 규칙: **안 한 것을 말한다.**)
    low_fpf(out, "# proven {} certified {}\n",
            PROVEN_ARG((size_t)((size_t)ir->checks_proven)), PROVEN_ARG((size_t)((size_t)g_ncert)));
    for (proven_size_t i = 0; i < g_ncert; i++) {
        const ir_cert_t *c = &g_cert[i];
        low_write(out, c->def.ptr, c->def.size);
        low_fpf(out, " {} {} {}", PROVEN_ARG((unsigned)((unsigned)c->pc)), proven_arg_cstr(low_irw_name(c->w)), proven_arg_cstr(c->rule));
        for (int k = 0; k < c->nf; k++) low_fpf(out, " {}", PROVEN_ARG((long long)((long long)c->f[k])));
        for (proven_size_t k = 0; k < c->ext_n; k++)
            low_fpf(out, " {}", PROVEN_ARG((long long)((long long)g_cert_ext[c->ext_at + k])));
        low_putc(out, '\n');
    }
    // ★ 넘쳐서 못 적은 것은 **말한다.** 조용히 자르면 검증기가 "전부 봤다" 고 착각한다.
    if (g_cert_drop)
        low_fpf(out, "# DROPPED {} certificate(s) — the SMT coefficient table ({}) overflowed. "
                     "The validator must NOT read this file as complete.\n",
                PROVEN_ARG((size_t)((size_t)g_cert_drop)), PROVEN_ARG((int)(IR_CERT_EXT_MAX)));
    return (int)g_ncert;
}

static int lowdb_view_cmp(proven_u8str_view_t a, proven_u8str_view_t b) {
    proven_size_t m = a.size < b.size ? a.size : b.size;
    for (proven_size_t k = 0; k < m; k++)
        if (a.ptr[k] != b.ptr[k]) return (a.ptr[k] < b.ptr[k]) ? -1 : 1;
    return (a.size < b.size) ? -1 : (a.size > b.size) ? 1 : 0;
}

static void lowdb_collect_calls(const low_ir_t *ir, proven_size_t idx, proven_u8 *seen_synth,
                                proven_u16 *out_ids, proven_size_t *nout) {
    if (idx >= ir->ndefs) return;
    const low_ir_def_t *d = &ir->defs[idx];
    for (proven_size_t k = 0; k < d->ncode; k++) {
        if (d->code[k].w != IRW_CALL) continue;
        proven_size_t c = IR_CALL_IDX(d->code[k].a);
        if (c >= ir->ndefs) continue;
        if (ir->defs[c].bulk_id >= 0 || ir->defs[c].par_wrap) {
            if (!seen_synth[c]) {
                seen_synth[c] = 1;
                lowdb_collect_calls(ir, c, seen_synth, out_ids, nout);
            }
            continue;
        }
        bool dup = false;
        for (proven_size_t q = 0; q < *nout; q++) if (out_ids[q] == (proven_u16)c) { dup = true; break; }
        if (!dup) out_ids[(*nout)++] = (proven_u16)c;
    }
}

static void lowdb_compute_tables(const low_ir_t *ir, bool *notrap, proven_u32 *ceff) {
    low_ir_mark_notrap(ir, notrap);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        ceff[i] = ir->defs[i].effects;
        if (ir->defs[i].bulk_id >= 0 || ir->defs[i].par_wrap) ceff[i] |= IR_EFF_CONCURRENT;
    }
    for (bool moved = true; moved; ) {
        moved = false;
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            for (proven_size_t k = 0; k < d->ncode; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                proven_size_t c = IR_CALL_IDX(d->code[k].a);
                if (c < ir->ndefs && (ceff[i] | ceff[c]) != ceff[i]) {
                    ceff[i] |= ceff[c]; moved = true;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        if (ceff[i] & IR_EFF_CONCURRENT) ceff[i] |= IR_EFF_WAIT;
}

static void lowdb_def_sum(const low_ir_t *ir, proven_size_t i, const bool *notrap,
                          const proven_u32 *ceff, char sh[17]) {
    const low_ir_def_t *d = &ir->defs[i];
    proven_u32 eff = ceff[i];
    proven_u8 sum_h[32];
    proven_u8 buf[128]; proven_size_t p = 0;
    memcpy(buf + p, "lowdb-sum-v2", 12); p += 12;
    memcpy(buf + p, d->iface_hash, 32); p += 32;
    buf[p++] = (proven_u8)(d->is_calc ? 1 : 0);
    buf[p++] = (proven_u8)(notrap[i] ? 1 : 0);
    buf[p++] = (proven_u8)(d->par_bulk ? 2 : d->is_par ? 1 : 0);
    buf[p++] = d->red_op;
    buf[p++] = (proven_u8)(d->nparams & 0xffu);
    memcpy(buf + p, &d->param_mutw, sizeof d->param_mutw); p += sizeof d->param_mutw;
    memcpy(buf + p, &d->param_slice, sizeof d->param_slice); p += sizeof d->param_slice;
    memcpy(buf + p, &eff, sizeof eff); p += sizeof eff;
    low_blake3_256(buf, p, sum_h);
    hex8(sum_h, sh);
}

int low_ir_emit_db(const low_ir_t *ir, low_out_t *out) {
    int n = 0;
    static bool *notrap; static proven_u32 *ceff; static proven_size_t ntcap, cecap;   // ★ W-20261209-1712 — op 수만큼
    LOW_FIT(notrap, ntcap, ir->ndefs); LOW_FIT(ceff, cecap, ir->ndefs);
    lowdb_compute_tables(ir, notrap, ceff);

    static const struct { proven_u32 bit; const char *name; } EN[] = {
        { IR_EFF_ALLOC,      "alloc" },
        { IR_EFF_ATOMIC,     "atomic" },
        { IR_EFF_CONCURRENT, "concurrent" },
        { IR_EFF_DEVICE,     "device" },
        { IR_EFF_HEAP,       "heap" },
        { IR_EFF_IO,         "io" },
        { IR_EFF_PANIC,      "panic" },
        { IR_EFF_STATE,      "state" },
        { IR_EFF_UNSAFE,     "unsafe" },
        { IR_EFF_WAIT,       "wait" },
    };

    low_puts(out, "lowdb 2\n");
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (d->bulk_id >= 0) continue;   // 합성 청크 워커는 내부 산물
        proven_u32 eff = ceff[i];
        char ih[17], sh[17], dh[17];
        hex8(d->iface_hash, ih);
        lowdb_def_sum(ir, i, notrap, ceff, sh);
        low_puts(out, d->is_calc ? "fn " : "proc ");
        low_write(out, d->name.ptr, d->name.size);
        low_fpf(out, "/{} iface:{} sum:{}", PROVEN_ARG((size_t)((size_t)d->nparams)), proven_arg_cstr(ih), proven_arg_cstr(sh));
        if (d->lowered) { hex8(d->def_hash, dh); low_fpf(out, " def:{}", proven_arg_cstr(dh)); }
        else low_puts(out, " def:-");
        low_fpf(out, " trap:{} par:{} eff:",
                proven_arg_cstr(notrap[i] ? "none" : "may"),
                proven_arg_cstr(d->par_bulk ? "bulk" : d->is_par ? "split" : "none"));
        if (eff == 0) low_puts(out, "none");
        else {
            bool first_e = true;
            for (proven_size_t e = 0; e < sizeof EN / sizeof EN[0]; e++) {
                if (!(eff & EN[e].bit)) continue;
                if (!first_e) low_putc(out, ',');
                low_puts(out, EN[e].name);
                first_e = false;
            }
        }
        low_puts(out, " calls:");
        {
            static proven_u8 *seen_synth; static proven_size_t sscap;   // ★ W-20261209-1712 — op 수만큼
            static proven_u16 *cids; static proven_size_t cidcap;
            LOW_FIT(cids, cidcap, ir->ndefs);
            LOW_FIT(seen_synth, sscap, ir->ndefs);
            memset(seen_synth, 0, ir->ndefs);
            proven_size_t ncids = 0;
            lowdb_collect_calls(ir, i, seen_synth, cids, &ncids);
            for (proven_size_t a = 1; a < ncids; a++) {
                proven_u16 key = cids[a]; proven_size_t b2 = a;
                while (b2 > 0 && lowdb_view_cmp(ir->defs[cids[b2 - 1]].name, ir->defs[key].name) > 0) {
                    cids[b2] = cids[b2 - 1]; b2--;
                }
                cids[b2] = key;
            }
            if (ncids == 0) low_puts(out, "none");
            else {
                for (proven_size_t q = 0; q < ncids; q++) {
                    if (q) low_putc(out, ',');
                    low_write(out, ir->defs[cids[q]].name.ptr, ir->defs[cids[q]].name.size);
                }
            }
        }
        low_putc(out, '\n');
        n++;
    }
    return n;
}

// ★ W-20261116-0607 (RFC-0157 §8-2 «남은 검사 목록을 의무로» · BTS 08 §2.6) — **실행 중 검사가 서는 자리**와 그 갈래. 전엔 넘침 · 나누기 · 좁히기만
//   셌다 — `neg` · `abs` · 시프트 칸 수 · 첨자의 검사는 남아 있어도(그리고 멈춰도) 목록에 없었다. 갈래 이름: ovf · div · nar · shc · idx.
static const char *ir_check_kind(const low_ir_ins_t *in) {
    bool ti = (in->a & IR_TY_KNOWN) && !(in->a & IR_TY_FLT);
    switch (in->w) {
        case IRW_ADD: case IRW_SUB: case IRW_MUL: return ti ? "ovf" : NULL;
        case IRW_NEG: return ti ? "ovf" : NULL;
        case IRW_DIV: case IRW_MOD: return ti ? "div" : NULL;
        case IRW_SHL: case IRW_SHR: return ti && (in->a & 0xff) ? "shc" : NULL;
        case IRW_UNM: return ((in->a & 0xf) == 1 && (in->a & 0x200000) && (in->a & 0x400000)) ? "ovf" : NULL;   // abs · 부호형 · 폭을 안다
        case IRW_CAST: { proven_u8 nb = (proven_u8)low_cast_bits(in->a); return (nb && nb < 64) ? "nar" : NULL; }
        case IRW_INDEX: case IRW_ISTORE: return "idx";
        default: return NULL;
    }
}
static bool ir_check_kept(const low_ir_ins_t *in) {
    if (!ir_check_kind(in)) return false;
    if (in->w == IRW_INDEX || in->w == IRW_ISTORE) return !(in->a & IR_POL_PROVEN);
    return !(in->a & (IR_POL_PROVEN | IR_POL_WRAP | IR_POL_SAT | IR_POL_CHK | IR_POL_NZ));
}

// ── RFC-0182 — `lowledger 2` (`declared` 줄) 와 `--review` 가 함께 읽는 단일 수집기 ────────────────
typedef struct {
    proven_u8str_view_t op;
    char                sum[17];
    proven_u32          line;
    char                kind[96];
    char                detail[96];
    proven_u8str_view_t why;
    bool                outside;
    bool                is_debug;
    bool                enforced;   // 사람이 골랐고 검사기가 강제한다 — region · use · range (RFC-0182 §8-2)
} low_decl_fact_t;

static void low_decl_push(proven_array_t *arr, proven_u8str_view_t op, const char sh[17],
                          proven_u32 line, const char *kind, const char *detail,
                          proven_u8str_view_t why, bool outside, bool is_debug) {
    low_decl_fact_t df = { 0 };
    df.op = op;
    memcpy(df.sum, sh, 17);
    df.line = line;
    low_bfmt(df.kind, sizeof df.kind, "{}", proven_arg_cstr(kind));
    low_bfmt(df.detail, sizeof df.detail, "{}", proven_arg_cstr(detail));
    df.why = why;
    df.outside = outside;
    df.is_debug = is_debug;
    static const char *const held[] = { "region:", "use:", "param:", "disjoint:", "origin:", "inplace:", "invalidates:" };
    for (proven_size_t i = 0; !outside && i < sizeof held / sizeof *held; i++)
        if (!strncmp(df.kind, held[i], strlen(held[i]))) df.enforced = true;
    (void)proven_array_push(arr, &df);
}

static void low_decl_walk_body(proven_array_t *arr, proven_u8str_view_t op, const char sh[17],
                               const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && is_atom(nd->kids[0])) {
        proven_u8str_view_t h = nd->kids[0]->tok.lex;
        if (veq(h, "region") && is_atom(nd->kids[1])) {
            char kb[96];
            low_bfmt(kb, sizeof kb, "region:{}", low_sv((const char *)nd->kids[1]->tok.lex.ptr, (int)nd->kids[1]->tok.lex.size));
            low_decl_push(arr, op, sh, nd->kids[0]->tok.line ? nd->kids[0]->tok.line : nd->line,
                          kb, "canon-8", (proven_u8str_view_t){ 0 }, false, false);
        } else if (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) {
            for (proven_size_t i = 2; i + 1 < nd->nkids; i++) {
                if (!is_atom(nd->kids[i]) || !is_atom(nd->kids[i + 1])) continue;
                proven_u8str_view_t w = nd->kids[i]->tok.lex;
                if ((veq(w, "use") || veq(w, "keep") || veq(w, "using")) && !nd->kids[i]->synth) {
                    char kb[96];
                    low_bfmt(kb, sizeof kb, "use:{}", low_sv((const char *)nd->kids[i + 1]->tok.lex.ptr, (int)nd->kids[i + 1]->tok.lex.size));
                    low_decl_push(arr, op, sh, nd->kids[i]->tok.line ? nd->kids[i]->tok.line : nd->line,
                                  kb, "canon-8", (proven_u8str_view_t){ 0 }, false, false);
                    break;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        low_decl_walk_body(arr, op, sh, nd->kids[i]);
}

static void low_ledger_collect_facts(const low_parse_result_t *pr, const low_ir_t *ir,
                                     const bool *notrap, const proven_u32 *ceff,
                                     proven_array_t *out) {
    if (!pr || !pr->forms) return;
    for (proven_size_t fi = 0; fi < pr->nforms; fi++) {
        const low_cst_t *f = pr->forms[fi];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !is_atom(f->kids[0]) || !is_atom(f->kids[1])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;

        proven_u8str_view_t op = f->kids[1]->tok.lex;
        char sh[17] = "----------------";
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            if (proven_u8str_view_eq(ir->defs[i].name, op)) {
                lowdb_def_sum(ir, i, notrap, ceff, sh);
                break;
            }
        }
        proven_size_t end = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->nkids - 1 : f->nkids;
        low_op_header_t oh = low_op_header(f);

        if (f->is_extern) {
            low_decl_push(out, op, sh, f->line, "extern", "canon-7.4",
                          (proven_u8str_view_t){ 0 }, true, false);
        }

        for (proven_size_t q = 0; q < oh.np; q++) {
            bool has_range = false, has_region = false;
            for (proven_size_t z = oh.p[q].ts; z < oh.p[q].te && z < end; z++) {
                if (!is_atom(f->kids[z])) continue;
                if (veq(f->kids[z]->tok.lex, "range")) has_range = true;
                if (veq(f->kids[z]->tok.lex, "region")) has_region = true;
            }
            if (has_range) {
                char kb[96];
                low_bfmt(kb, sizeof kb, "param:{}:range", low_sv((const char *)oh.p[q].name.ptr, (int)oh.p[q].name.size));
                low_decl_push(out, op, sh, f->line, kb, "canon-6.2.14",
                              (proven_u8str_view_t){ 0 }, false, false);
            }
            if (has_region) {
                char kb[96];
                low_bfmt(kb, sizeof kb, "region:{}", low_sv((const char *)oh.p[q].name.ptr, (int)oh.p[q].name.size));
                low_decl_push(out, op, sh, f->line, kb, "canon-8",
                              (proven_u8str_view_t){ 0 }, false, false);
            }
        }

        proven_u8str_view_t abs_cap = { 0 }, abs_ref = { 0 }, abs_why = { 0 };
        proven_u32 abs_line = f->line;
        for (proven_size_t j = 2; j < end; j++) {
            if (!is_atom(f->kids[j])) continue;
            proven_u8str_view_t w = f->kids[j]->tok.lex;
            proven_u32 ln = f->kids[j]->tok.line ? f->kids[j]->tok.line : f->line;
            if (veq(w, "input") && f->kids[j]->synth && j + 1 < end && is_atom(f->kids[j + 1])) {
                char kb[96];
                low_bfmt(kb, sizeof kb, "use:{}", low_sv((const char *)f->kids[j + 1]->tok.lex.ptr, (int)f->kids[j + 1]->tok.lex.size));
                low_decl_push(out, op, sh, ln, kb, "canon-8",
                              (proven_u8str_view_t){ 0 }, false, false);
            } else if ((veq(w, "requires") || veq(w, "ensures")) && j + 1 < end && is_atom(f->kids[j + 1])) {
                proven_u8str_view_t gr = f->kids[j + 1]->tok.lex;
                if (veq(gr, "assume")) {
                    char kb[96];
                    low_bfmt(kb, sizeof kb, "{}:assume", low_sv((const char *)w.ptr, (int)w.size));
                    low_decl_push(out, op, sh, ln, kb, "canon-6.4.9",
                                  (proven_u8str_view_t){ 0 }, false, false);
                } else if (veq(gr, "debug")) {
                    char kb[96];
                    low_bfmt(kb, sizeof kb, "{}:debug", low_sv((const char *)w.ptr, (int)w.size));
                    low_decl_push(out, op, sh, ln, kb, "canon-6.4.9",
                                  (proven_u8str_view_t){ 0 }, false, true);
                }
            } else if (veq(w, "disjoint") || veq(w, "origin") || veq(w, "inplace") || veq(w, "invalidates")) {
                // 절이 부른 입력 이름들을 모은다(다음 낱말이 입력 이름이 아니면 끝).
                char kb[96], names[72];
                proven_size_t n = 0;
                names[0] = 0;
                for (proven_size_t k = j + 1; k < end && is_atom(f->kids[k]); k++) {
                    proven_u8str_view_t a = f->kids[k]->tok.lex;
                    bool param = false;
                    for (proven_size_t q = 0; q < oh.np; q++) param = param || proven_u8str_view_eq(oh.p[q].name, a);
                    if (!param) break;
                    low_bfmt(names + n, sizeof names - n, "{}{}", proven_arg_cstr(n ? "," : ""), low_sv((const char *)a.ptr, (int)a.size));
                    n = strlen(names);
                }
                if (n) {
                    low_bfmt(kb, sizeof kb, "{}:{}", low_sv((const char *)w.ptr, (int)w.size), proven_arg_cstr(names));
                    // 몸이 없는 `extern` 의 `origin` · `inplace` 는 맞대어 볼 몸이 없다 — 검사기 밖.
                    bool out_of_reach = f->is_extern && (veq(w, "origin") || veq(w, "inplace"));
                    low_decl_push(out, op, sh, ln, kb, "canon-8", (proven_u8str_view_t){ 0 }, out_of_reach, false);
                }
            } else if ((veq(w, "vector") || veq(w, "priority")) && j + 1 < end && is_atom(f->kids[j + 1])) {
                char kb[96];   // 번호와 급함은 하드웨어에 대한 주장이다 — 검사기는 처리기의 모양만 본다.
                low_bfmt(kb, sizeof kb, "{}:{}", low_sv((const char *)w.ptr, (int)w.size),
                         low_sv((const char *)f->kids[j + 1]->tok.lex.ptr, (int)f->kids[j + 1]->tok.lex.size));
                low_decl_push(out, op, sh, ln, kb, "canon-7.7", (proven_u8str_view_t){ 0 }, true, false);
            } else if (veq(w, "absorbs") && j + 1 < end && is_atom(f->kids[j + 1])) {
                abs_cap = f->kids[j + 1]->tok.lex;
                abs_line = f->line;
            } else if (veq(w, "reference") && j + 1 < end && is_atom(f->kids[j + 1])) {
                abs_ref = low_tok_body(&f->kids[j + 1]->tok);
            } else if (veq(w, "why") && j + 1 < end && is_atom(f->kids[j + 1])) {
                abs_why = low_tok_body(&f->kids[j + 1]->tok);
            } else if (veq(w, "link") && j + 1 < end && is_atom(f->kids[j + 1])) {
                char kb[96];
                low_bfmt(kb, sizeof kb, "link:{}", low_sv((const char *)low_tok_body(&f->kids[j + 1]->tok).ptr, (int)low_tok_body(&f->kids[j + 1]->tok).size));
                for (char *p = kb; *p; p++) if (*p == ' ' || *p == '\t' || *p == '"') *p = '_';
                low_decl_push(out, op, sh, ln, kb, "canon-7.4",
                              (proven_u8str_view_t){ 0 }, true, false);
            } else if (veq(w, "asm") && j + 1 < end && is_atom(f->kids[j + 1])) {
                char kb[96];
                low_bfmt(kb, sizeof kb, "asm:{}", low_sv((const char *)f->kids[j + 1]->tok.lex.ptr, (int)f->kids[j + 1]->tok.lex.size));
                low_decl_push(out, op, sh, ln, kb, "canon-7.6",
                              (proven_u8str_view_t){ 0 }, true, false);
            }
        }
        if (abs_cap.size) {
            char kb[96], db[96];
            low_bfmt(kb, sizeof kb, "absorbs:{}", low_sv((const char *)abs_cap.ptr, (int)abs_cap.size));
            low_bfmt(db, sizeof db, "ref={}",
                     abs_ref.size ? low_sv((const char *)abs_ref.ptr, (int)abs_ref.size) : low_sv("-", 1));
            low_decl_push(out, op, sh, abs_line, kb, db, abs_why, true, false);
        }
        if (oh.body) low_decl_walk_body(out, op, sh, oh.body);
    }
}

static void low_ledger_count_checks(const low_ir_t *ir, proven_size_t *out_p,
                                    proven_size_t *out_u, proven_size_t *out_t) {
    proven_size_t nproven = 0, nunproven = 0, ntrusted = 0;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (d->bulk_id >= 0 || !d->lowered || !d->code) continue;
        for (proven_size_t pc = 0; pc < d->ncode; pc++) {
            bool matched = false;
            for (proven_size_t c = 0; c < g_ncert; c++) {
                if (g_cert[c].pc == pc && proven_u8str_view_eq(g_cert[c].def, d->name)) {
                    nproven++;
                    matched = true;
                }
            }
            if (matched) continue;
            if (ir_check_kind(&d->code[pc]) && (d->code[pc].a & IR_POL_PROVEN)) ntrusted++;
            else if (ir_check_kept(&d->code[pc]) || d->code[pc].w == IRW_XCHK) nunproven++;
        }
    }
    *out_p = nproven;
    *out_u = nunproven;
    *out_t = ntrusted;
}

int low_ir_emit_ledger(const low_parse_result_t *pr, const low_ir_t *ir, low_out_t *out) {
    static bool *notrap; static proven_u32 *ceff; static proven_size_t ntcap, cecap;   // ★ W-20261209-1712 — op 수만큼
    LOW_FIT(notrap, ntcap, ir->ndefs); LOW_FIT(ceff, cecap, ir->ndefs);
    lowdb_compute_tables(ir, notrap, ceff);

    proven_size_t nproven = 0, nunproven = 0, ntrusted = 0;
    low_ledger_count_checks(ir, &nproven, &nunproven, &ntrusted);
    proven_array_t decls = PROVEN_ARRAY_INIT(ir->diags.alloc, low_decl_fact_t, 16).value;
    low_ledger_collect_facts(pr, ir, notrap, ceff, &decls);

    low_puts(out, "lowledger 2\n");
    low_fpf(out, "# proven {} unproven {} trusted {} declared {}\n",
            PROVEN_ARG((size_t)nproven), PROVEN_ARG((size_t)nunproven),
            PROVEN_ARG((size_t)ntrusted), PROVEN_ARG((size_t)decls.len));

    int rows = 0;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (d->bulk_id >= 0 || !d->lowered || !d->code) continue;
        char sh[17];
        lowdb_def_sum(ir, i, notrap, ceff, sh);
        for (proven_size_t pc = 0; pc < d->ncode; pc++) {
            bool matched = false;
            for (proven_size_t c = 0; c < g_ncert; c++) {
                if (g_cert[c].pc == pc && proven_u8str_view_eq(g_cert[c].def, d->name)) {
                    low_write(out, d->name.ptr, d->name.size);
                    low_fpf(out, " {} {} {} proven {}\n",
                            proven_arg_cstr(sh), PROVEN_ARG((unsigned)pc),
                            proven_arg_cstr(low_irw_name(g_cert[c].w)),
                            proven_arg_cstr(g_cert[c].rule));
                    rows++;
                    matched = true;
                }
            }
            if (matched) continue;
            if (ir_check_kind(&d->code[pc]) && (d->code[pc].a & IR_POL_PROVEN)) {
                low_write(out, d->name.ptr, d->name.size);
                low_fpf(out, " {} {} {} trusted none\n",
                        proven_arg_cstr(sh), PROVEN_ARG((unsigned)pc),
                        proven_arg_cstr(low_irw_name(d->code[pc].w)));
                rows++;
            } else if (ir_check_kept(&d->code[pc]) || d->code[pc].w == IRW_XCHK) {
                low_write(out, d->name.ptr, d->name.size);
                low_fpf(out, " {} {} {} unproven none\n",
                        proven_arg_cstr(sh), PROVEN_ARG((unsigned)pc),
                        proven_arg_cstr(low_irw_name(d->code[pc].w)));
                rows++;
            }
        }
    }
    for (proven_size_t i = 0; i < decls.len; i++) {
        const low_decl_fact_t *df = PROVEN_ARRAY_GET(&decls, low_decl_fact_t, i);
        low_write(out, df->op.ptr, df->op.size);
        low_fpf(out, " {} L{} {} declared {}\n",
                proven_arg_cstr(df->sum), PROVEN_ARG((unsigned)df->line),
                proven_arg_cstr(df->kind), proven_arg_cstr(df->detail));
        rows++;
    }
    proven_array_destroy(&decls);
    return rows;
}

int low_ir_emit_review(const low_parse_result_t *pr, const low_ir_t *ir, low_out_t *out) {
    static bool *notrap; static proven_u32 *ceff; static proven_size_t ntcap, cecap;
    LOW_FIT(notrap, ntcap, ir->ndefs); LOW_FIT(ceff, cecap, ir->ndefs);
    lowdb_compute_tables(ir, notrap, ceff);

    proven_size_t nproven = 0, nunproven = 0, ntrusted = 0;
    low_ledger_count_checks(ir, &nproven, &nunproven, &ntrusted);
    proven_array_t decls = PROVEN_ARRAY_INIT(ir->diags.alloc, low_decl_fact_t, 16).value;
    low_ledger_collect_facts(pr, ir, notrap, ceff, &decls);

    proven_size_t ndebug = 0, nauthor = 0, nenforced = 0, noutside = 0;
    for (proven_size_t i = 0; i < decls.len; i++) {
        const low_decl_fact_t *df = PROVEN_ARRAY_GET(&decls, low_decl_fact_t, i);
        if (df->is_debug) ndebug++;
        else if (df->outside) noutside++;
        else if (df->enforced) nenforced++;
        else nauthor++;
    }

    low_fpf(out, "1. proven: {}\n", PROVEN_ARG((size_t)nproven));
    low_fpf(out, "2. may trap at run time: {} (unproven={}, debug={})\n",
            PROVEN_ARG((size_t)(nunproven + ndebug)), PROVEN_ARG((size_t)nunproven), PROVEN_ARG((size_t)ndebug));
    // 3 = 아무도 검사하지 않는 말 · 4 = 사람이 골랐고 검사기가 강제하는 것 — 검토자가 «믿은 것» 만 골라 읽는다.
    for (int col = 0; col < 2; col++) {
        low_fpf(out, "{}: {}\n", proven_arg_cstr(col ? "4. author-chosen, checker-enforced" : "3. author-declared, not checked"),
                PROVEN_ARG((size_t)(col ? nenforced : nauthor)));
        for (proven_size_t i = 0; i < decls.len; i++) {
            const low_decl_fact_t *df = PROVEN_ARRAY_GET(&decls, low_decl_fact_t, i);
            if (df->is_debug || df->outside || df->enforced != (col == 1)) continue;
            low_puts(out, "   - ");
            low_write(out, df->op.ptr, df->op.size);
            low_fpf(out, " L{} {} ({})\n", PROVEN_ARG((unsigned)df->line),
                    proven_arg_cstr(df->kind), proven_arg_cstr(df->detail));
        }
    }
    low_fpf(out, "5. outside-checker: {}\n", PROVEN_ARG((size_t)noutside));
    for (proven_size_t i = 0; i < decls.len; i++) {
        const low_decl_fact_t *df = PROVEN_ARRAY_GET(&decls, low_decl_fact_t, i);
        if (!df->outside) continue;
        low_puts(out, "   - ");
        low_write(out, df->op.ptr, df->op.size);
        low_fpf(out, " L{} {} ({})\n", PROVEN_ARG((unsigned)df->line),
                proven_arg_cstr(df->kind), proven_arg_cstr(df->detail));
        if (df->why.size) {
            low_puts(out, "       why: ");
            low_write(out, df->why.ptr, df->why.size);
            low_putc(out, '\n');
        }
    }
    low_fpf(out, "6. trusted without certificate: {}\n", PROVEN_ARG((size_t)ntrusted));
    if (ntrusted > 0)
        low_puts(out, "   WARNING: trusted check(s) present without a matching proof certificate\n");
    // RFC-0187 M2 (§6.2 6) — 함수를 부르는 계약은 실행할 때 그만큼 더 돈다. 있을 때만 적는다.
    proven_size_t nct = 0;
    for (proven_size_t i = 0; i < ir->ndefs; i++) nct += ir->defs[i].nctcall;
    if (nct) {
        low_fpf(out, "7. contract clauses that call a function (run every time): {}\n", PROVEN_ARG((size_t)nct));
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (!d->nctcall) continue;
            low_puts(out, "   - ");
            low_write(out, d->name.ptr, d->name.size);
            low_fpf(out, " ({})\n", PROVEN_ARG((unsigned)d->nctcall));
        }
    }

    proven_array_destroy(&decls);
    return (int)(nproven + nunproven + ntrusted + decls.len);
}
void low_ir_dump(const low_ir_t *ir) {
    low_pf("== stack IR ({} def{}) ==\n", PROVEN_ARG((size_t)((size_t)ir->ndefs)), proven_arg_cstr(ir->ndefs == 1 ? "" : "s"));
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        char ih[17], dh[17];
        hex8(d->iface_hash, ih);
        low_puts(low_stdout(), d->is_calc ? "fn " : "proc ");
        low_write(low_stdout(), d->name.ptr, d->name.size);
        low_pf("/{}  iface h:{}", PROVEN_ARG((size_t)((size_t)d->nparams)), proven_arg_cstr(ih));
        if (!d->lowered) { low_pf("  (not lowered: outside the S5 core)\n"); continue; }
        hex8(d->def_hash, dh);
        low_pf("  def h:{}  locals {}\n", proven_arg_cstr(dh), PROVEN_ARG((size_t)((size_t)d->nlocals)));
        for (proven_size_t j = 0; j < d->ncode; j++) {
            low_pf("  {:3}  {:<11}", PROVEN_ARG((size_t)((size_t)j)), proven_arg_cstr(low_irw_name(d->code[j].w)));
            switch (d->code[j].w) {
                case IRW_CONST: case IRW_LOAD: case IRW_STORE: case IRW_BR: case IRW_BRZ:
                case IRW_SWITCH: case IRW_REF: case IRW_MREF: case IRW_SPOP_INTO:
                    low_pf(" {}", PROVEN_ARG((long long)((long long)d->code[j].a))); break;
                case IRW_EXTERN:   // 가변인자 부름의 밀어 둔 수
                    low_pf(" argc {}", PROVEN_ARG((long long)((long long)((proven_u64)d->code[j].a >> 16)))); break;
                case IRW_ASEND: case IRW_TSPAWN: case IRW_TASEND: {
                    const low_ir_def_t *t = &ir->defs[d->code[j].a & 0xffff];
                    low_puts(low_stdout(), " ");
                    low_write(low_stdout(), t->name.ptr, t->name.size);
                    low_pf("/{}", PROVEN_ARG((size_t)t->nparams)); break;
                }
                case IRW_CALL: {
                    proven_size_t cix = IR_CALL_IDX(d->code[j].a);
                    char ch[17]; hex8(ir->defs[cix].def_hash, ch);
                    low_puts(low_stdout(), " ");
                    low_write(low_stdout(), ir->defs[cix].name.ptr, ir->defs[cix].name.size);
                    low_pf(" h:{}{}{}", proven_arg_cstr(ch),
                           proven_arg_cstr((d->code[j].a & IR_POL_PROVEN) ? " [args proven in range]" : ""),
                           proven_arg_cstr(!(d->code[j].a & IR_CALL_PD) ? ""      // ★ RFC-0171 — `parallel do` 갈래
                                           : (d->code[j].a & IR_CALL_PDOPEN) && (d->code[j].a & IR_CALL_PDCLOSE) ? " [parallel do: only branch]"
                                           : (d->code[j].a & IR_CALL_PDOPEN) ? " [parallel do: first branch]"
                                           : (d->code[j].a & IR_CALL_PDCLOSE) ? " [parallel do: last branch]" : " [parallel do: branch]"));
                    break;
                }
                case IRW_MAKE: {
                    const low_ir_make_t *mk = &ir->makes[d->code[j].a];
                    low_puts(low_stdout(), " ");
                    low_write(low_stdout(), mk->type_name.ptr, mk->type_name.size);
                    low_pf("/{}", PROVEN_ARG((size_t)((size_t)mk->nfields))); break;
                }
                case IRW_WRAP_ERR:
                    low_puts(low_stdout(), " ");
                    low_write(low_stdout(), ir->errs[d->code[j].a].ptr, ir->errs[d->code[j].a].size);
                    break;
                case IRW_FIELD:
                    low_puts(low_stdout(), " ");
                    low_write(low_stdout(), ir->fields[d->code[j].a].ptr, ir->fields[d->code[j].a].size);
                    break;
                default: break;
            }
            low_putc(low_stdout(), '\n');
        }
    }
    // RFC-0053 §6.4 — 제거되지 않은 검사는 **보고된다**. 침묵하면 성능 모델이 엔트로피가 된다.
    if (ir->folds) {   // RFC-0054 D6 — 어느 arm 이 선택됐는지 **보고된다**(비용 가시)
        low_pf("\n-- comptime target folding (RFC-0054) --\n");
        low_pf("   target = {}  (ptr {}b · {}-endian · fpu {} · no_heap {})\n",
               proven_arg_cstr(low_ir_target()->name), PROVEN_ARG((unsigned)(low_ir_target()->addr_bits)),
               proven_arg_cstr(low_ir_target()->big_endian ? "big" : "little"),
               proven_arg_cstr(low_ir_target()->has_fpu ? "yes" : "no"),
               proven_arg_cstr(low_ir_target()->no_heap ? "yes" : "no"));
        low_pf("   {} branch(es) folded at comptime — the dead arm is NOT emitted,\n", PROVEN_ARG((size_t)(ir->folds)));
        low_pf("   but it IS parsed and type-checked (unlike C's #ifdef).\n");
    }
    low_pf("\n-- runtime checks (interval analysis: overflow · division · narrowing) --\n");
    low_pf("   {} / {} removed", PROVEN_ARG((size_t)(ir->checks_proven)), PROVEN_ARG((size_t)(ir->checks_total)));
    if (ir->checks_total)
        low_pf("  ({}%)", PROVEN_ARG((size_t)(100 * ir->checks_proven / ir->checks_total)));
    low_pf("\n");
    // ★★★★★ **「지웠다」 가 「안 나간다」 는 뜻은 아니다** (2026-09-09, RFC-0111 §8-16 · WO-0193).
    //   증명된 **산술**은 IR 에 표시만 되고 방출은 여전히 `lw_arith_i(...)` 트랩 호출을 낸다
    //   (`low_cbe.c` 가 그 까닭을 적는다 — 산술 의미를 두 곳에 두지 않으려고. 값은 두 번 쟀고
    //   두 번 다 ±1% 였다: 2026-08-18 · 2026-09-09). 색인·저장의 증명은 방출이 **실제로 쓴다**
    //   (`lw_index_nc`) — 그쪽은 진짜로 사라진다.
    //   ⇒ 그러니 위 수는 *"분석이 증명한 것"* 이지 *"코드에서 사라진 것"* 이 아니다.
    //     성능을 그 수로 예측하면 틀린다(실측: 계약을 더해 배수가 3.33 → 1.90 이 됐는데 이
    //     수는 **안 움직였다**). 셈을 바꾸는 대신 **말을 보탠다** — 수는 게이트가 읽으니까.
    //   ☞ *셈이 거짓말하면 셈을 고치거나 말을 고쳐야 한다. 둘 다 안 하면 다음 사람이 속는다.*
    {
        proven_size_t still = 0;
        for (proven_size_t d2 = 0; d2 < ir->ndefs; d2++)
            for (proven_size_t k2 = 0; k2 < ir->defs[d2].ncode; k2++) {
                const low_ir_ins_t *q = &ir->defs[d2].code[k2];
                if (!(q->a & IR_POL_PROVEN)) continue;
                if (q->w == IRW_ADD || q->w == IRW_SUB || q->w == IRW_MUL) still++;
            }
        if (still)
            low_pf("   ★ of those, {} are ARITHMETIC: the proof is recorded in the IR but the C\n"
                   "     back end still emits the trapping call (measured twice — emitting them raw\n"
                   "     is worth about 1%, and it would put integer semantics in two places).\n"
                   "     So this number is WHAT WAS PROVEN, not what disappeared from the code:\n"
                   "     do not predict performance from it (index/store proofs DO disappear).\n",
                   PROVEN_ARG((size_t)(still)));
    }
    for (proven_size_t d = 0; d < ir->ndefs; d++) {
        const low_ir_def_t *df = &ir->defs[d];
        if (!df->lowered) continue;
        proven_size_t rem = 0;
        // ★★★ **"몇 개 남았다" 만으로는 다음 걸음을 못 뗀다** (2026-08-17).
        //   `sort` 를 파는 데 하루가 걸렸는데 그중 적잖은 시간이 *어느 op 이 남았는지* 를
        //   손으로 되짚는 일이었다(방출 C 의 `lw_arith_i` 를 세어 IR 과 맞대는 식으로).
        //   **도구가 이미 아는 것을 사람이 다시 찾고 있었다** ⇒ 자리를 찍는다.
        for (proven_size_t i2 = 0; i2 < df->ncode; i2++)
            if (ir_check_kept(&df->code[i2])) rem++;
        if (rem) {
            // ★ 이 자리에서 도구는 **거짓 조언**을 하고 있었다: "add a `requires` to prove the range".
            //   관계형 술어(`le a b`)는 그때 **읽히지도 않았고**(죽은 절이었다), 배열 내용에
            //   관한 사실은 이 도메인에 **표현할 자리가 아예 없다.** 조언을 따르면 아무 일도
            //   일어나지 않는다. **도구가 자기 한계를 프로그램 탓으로 돌린 것이다**(교훈 5).
            low_pf("   {}: {} check(s) remain — the interval domain could not prove the range here.\n",
                   low_sv((const char *)df->name.ptr, (int)df->name.size), PROVEN_ARG((size_t)(rem)));
            low_pf("     · a `range`/`requires` bound on the inputs may close it — INCLUDING a relational\n");
            low_pf("       one (`requires le a b .`), which is now both ENFORCED and USED as a fact.\n");
            low_pf("     · but a fact about ARRAY CONTENTS (\"every element < 10\") has no place in this\n");
            low_pf("       domain at all: NO `requires` will close it. That is the TOOL's limit, not your\n");
            low_pf("       program's bug — and the check stays, so the answer is still right (R5, SPEC-016).\n");
            // ★ **자리를 찍는다** — `--ir` 덤프의 그 색인이다.
            //   ☞ 처음엔 색인을 `ridx[24]` 에 모았다가 `check-limits` 에 걸렸다(기준선 0):
            //     **자르는 고정 표는 "이게 전부" 로 읽힌다.** 표를 없애고 **다시 훑는다** —
            //     진단 경로라 두 번 훑는 값이 아깝지 않고, 자를 자리가 아예 없다.
            low_pf("     남은 자리(`--ir` 덤프의 색인):");
            for (proven_size_t i2 = 0; i2 < df->ncode; i2++) {
                const low_ir_ins_t *in2 = &df->code[i2];
                if (!ir_check_kept(in2)) continue;
                low_pf(" {}:{}/{}", PROVEN_ARG((size_t)((size_t)i2)), proven_arg_cstr(low_irw_name(in2->w)), proven_arg_cstr(ir_check_kind(in2)));
            }
            low_pf("\n");
        }
    }
}

void low_ir_free(proven_allocator_t work, low_ir_t *ir) {
    low_vm_forget_ir(ir);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (ir->defs[i].lowered && ir->defs[i].code) work.free_fn(work.ctx, ir->defs[i].code);
        if (ir->defs[i].xpairs) work.free_fn(work.ctx, ir->defs[i].xpairs);
        if (ir->defs[i].xsites) work.free_fn(work.ctx, ir->defs[i].xsites);
        low_free(ir->defs[i].rng);
    }
    if (ir->defs) work.free_fn(work.ctx, ir->defs);
    for (proven_size_t i = 0; i < ir->nmakes; i++)
        if (ir->makes[i].fields && ir->tabwork.free_fn) ir->tabwork.free_fn(ir->tabwork.ctx, ir->makes[i].fields);
    if (ir->makes) work.free_fn(work.ctx, ir->makes);
    if (ir->errs) work.free_fn(work.ctx, ir->errs);
    if (ir->fields) work.free_fn(work.ctx, ir->fields);
    for (proven_size_t i = 0; i < ir->nstructs; i++)
        if (ir->structs[i].f && ir->tabwork.free_fn) ir->tabwork.free_fn(ir->tabwork.ctx, ir->structs[i].f);
    if (ir->structs) work.free_fn(work.ctx, ir->structs);
    if (ir->strs) work.free_fn(work.ctx, ir->strs);
    if (ir->strew) work.free_fn(work.ctx, ir->strew);
    if (ir->srel) work.free_fn(work.ctx, ir->srel);
    if (ir->strrel) work.free_fn(work.ctx, ir->strrel);
    if (ir->strbuf) work.free_fn(work.ctx, ir->strbuf);
    if (ir->asms) work.free_fn(work.ctx, ir->asms);
    for (proven_size_t i = 0; i < ir->nmodmem; i++) work.free_fn(work.ctx, ir->modmem[i]);   // ★ W-20261209-2214 — 모듈 표 조각
    low_free(ir->enum_tab_num); low_free(ir->enum_tab_vi);
    proven_array_destroy(&ir->diags);
}
