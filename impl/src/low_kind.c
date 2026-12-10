#define _POSIX_C_SOURCE 200809L
// low_kind.c — 종류 실행과 빠른 길 자격 판정(see low_kind.h).
// ★ B1-2 (뒤끝 분리 계획 §6.4 · 2026-12-08 · W-20261208-1335): 아래의 함수는 low_cbe.c 에서 **글자 그대로** 옮겼다 —
//   차례도, 위에 붙은 ★ 글도 그대로다. 바꾼 것은 서명 앞의 `static` · `inline` 뿐이다.
#include "low_mem.h"
#include "low_fmt.h"
#include "low_cbe.h"
#include "low_kind.h"

#include <stdlib.h>
#include <string.h>

low_kind_ctx g_kc;
proven_size_t g_optab_n;   // ★ W-20261209-1712 — low_kind.h   // ★ B1 — 종류 실행과 방출기가 함께 쓰는 상태 하나(low_kind.h)

// ★★ `slice i64`(폭 표시 164 = 100 + 비트)도 8 바이트다 (2026-10-03). 8 바이트를 읽어 `long long` 으로 보면 값이 그대로이므로
//   부호 확장이 필요 없다. 전에는 `slice i64` 를 받는 op 이 통째로 느린 길로 떨어졌다: lowstat 의 그룹 합(`slice i64`)이 그래서
//   파이썬보다 5배 느렸다.
// ★★ i8·i16·i32(108·116·132)도 받는다 (2026-10-04). 읽을 때 부호를 늘려야 하므로 슬롯의 `fl` 이 **2**(부호 있는 정수 원소)를
//   싣는다 — `view.array` 의 부호 비트(IR_SGN_BIT)나 슬라이스 칸의 `slmeta` 가 그것을 단다. `fl` 이 1 이면 부동 원소다.
//   부동 표식이 다니는 길(지역 저장·부분 슬라이스·호출 인자)을 그대로 타므로 따로 나를 것이 없다.
int cbe_ebits_w(proven_u8 eb) {
    return (eb == 8 || eb == 108) ? 1 : (eb == 16 || eb == 116) ? 2 : (eb == 32 || eb == 132) ? 4 : (eb == 64 || eb == 164) ? 8 : 0;
}

// ★ 2026-11-01 (W-20261101-1150) — 슬라이스 **매개변수**의 원소 폭(정수 · 부동 둘 다). 부동 원소는 ebits 가 255 라 폭을 param_esz 에서 읽는다.
//   종류 실행 · 방출 · 경계 어댑터 · 부르는 자리가 모두 이 하나를 본다(두 반쪽이 다른 폭을 보면 곧 갈린다).
int cbe_pslice_w(const low_ir_def_t *d, proven_size_t q) {
    if ((d->param_sflt >> q) & 1u) return (d->param_esz[q] == 4 || d->param_esz[q] == 8) ? (int)d->param_esz[q] : 0;
    return cbe_ebits_w(d->param_ebits[q]);
}

// ★ 슬라이스 칸에서 읽은 슬라이스의 `fl` (2026-10-04). 전에는 늘 0 이었다 — 그래서 구조체 칸의 `slice i32` 를 빠른 길에서 읽으면
//   -1 이 4294967295 로, `slice f64` 는 1.5 가 비트 그대로의 정수로 나왔다(VM 은 옳았다 — 오라클이 갈리는 자리였다).
unsigned char cbe_sf_fl(const low_ir_sfield_t *f) {
    if (f->slmeta & IR_FLT_BIT) return CBE_FL_FLT;
    if ((f->slmeta & IR_SGN_BIT) && f->elem < 8) return CBE_FL_SGN;
    return 0;
}

bool cbe_lbuf_ensure(proven_size_t n) {
    if (n < 1) n = 1;
    if (g_kc.lb.cap >= n) return true;
    proven_size_t nc = g_kc.lb.cap ? g_kc.lb.cap * 2 : 64;
    while (nc < n) nc *= 2;
    // ★ W-20261112-0207 — proven 힙(옛 크기를 넘긴다 — alloccheck 빌드가 맞는지 본다). 하나가 실패해도 다른 하나는 제 크기 그대로 산다.
    // ★ O8 — 종류(lk)는 바이트가 아니라 제 할당이다(전엔 다섯 바이트 표와 한 버퍼를 나눠 썼다). 셋 중 하나가 실패해도 나머지는 제 크기로 산다.
    unsigned char *p4 = (unsigned char *)low_realloc(g_kc.lb.rmap, g_kc.lb.cap * 4, nc * 4);
    if (!p4) return false;
    g_kc.lb.rmap = p4; g_kc.lb.lez = p4 + g_kc.lb.cap; g_kc.lb.lln = p4 + g_kc.lb.cap * 2; g_kc.lb.lfl = p4 + g_kc.lb.cap * 3;
    kind_t *pk = (kind_t *)low_realloc(g_kc.lb.lk, g_kc.lb.cap * 2 * sizeof *pk, nc * 2 * sizeof *pk);   // lk · slot 둘
    if (!pk) return false;
    g_kc.lb.lk = pk; g_kc.lb.slot = pk + g_kc.lb.cap;
    int *ps = (int *)low_realloc(g_kc.lb.smap, g_kc.lb.cap * sizeof *ps, nc * sizeof *ps);
    if (!ps) return false;            // ★ 못 잡으면 **거짓말하지 않는다** — 부르는 쪽이 태그 경로로 간다
    g_kc.lb.slot = pk + nc; g_kc.lb.rmap = p4;
    g_kc.lb.lez = p4 + nc; g_kc.lb.lln = p4 + nc * 2; g_kc.lb.lfl = p4 + nc * 3;
    g_kc.lb.smap = ps; g_kc.lb.cap = nc;
    return true;
}

// ★ O8 — 거절 까닭에 종류를 숫자(전엔 바이트 값 132 따위)가 아니라 이름으로 적는다: 갈래 바탕을 넓혀 숫자는 뜻을 잃었다.
//   돌려 쓰는 칸 넷 — 한 메시지에 종류가 둘까지 든다.
static const char *kc_kname(kind_t k) {
    static char b_[4][32]; static unsigned i_; char *o = b_[i_++ & 3u];
    static const char *const n_[16] = { "int", "sl", "bad", "opt", "flt", "bset", "stk", "ref", "vec", "mask", "optsl", "rows", "opt2", "aref", "w128", "k15" };
    if (k == K_NONE) return "unknown";
    if (k >= K_SVIEW) low_bfmt(o, 32, "sview#{}", PROVEN_ARG((unsigned)(k - K_SVIEW)));
    else if (k >= K_VIEW) low_bfmt(o, 32, "view#{}", PROVEN_ARG((unsigned)(k - K_VIEW)));
    else if (k >= K_REC) low_bfmt(o, 32, "rec#{}", PROVEN_ARG((unsigned)(k - K_REC)));
    else return n_[k];
    return o;
}
kstack_t *cbe_at_ensure(int which, proven_size_t n) {
    if (n < 1) n = 1;
    if (g_kc.atcap[which] >= n) return g_kc.at[which];
    proven_size_t nc = g_kc.atcap[which] ? g_kc.atcap[which] * 2 : 4096;
    while (nc < n) nc *= 2;
    kstack_t *p = (kstack_t *)low_realloc(g_kc.at[which], g_kc.atcap[which] * sizeof *p, nc * sizeof *p);   // ★ W-20261112-0207 — proven 힙
    if (!p) return 0;
    g_kc.at[which] = p; g_kc.atcap[which] = nc;
    return p;
}

// ★ RFC-0151 — 128 비트 정수의 낱말인가(low_vm.c vm_is_w128 의 거울 — 그 판정이 바뀌면 여기도).
bool cbe_is_w128(const low_ir_ins_t *in) {
    if (in->w == IRW_MK128) return true;
    if (in->w == IRW_BITCAST) return (in->a & 0xff) == 16;   // ★ 2026-11-25 (RFC-0157 §8-18) — `bit_cast u128 <vec>` (16 바이트 정수를 낸다)
    if (in->w == IRW_CAST) return (in->a & 0xff) == 16 || (in->a & IR_SRC_W128);
    switch (in->w) {
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_NEG:
        case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
        case IRW_ROTL: case IRW_ROTR: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP:
            return (in->a & IR_TY_KNOWN) && (in->a & 0xff) == 128 && !(in->a & IR_TY_FLT);
        default: return false;
    }
}

bool cbe_out_w128(const low_ir_def_t *d) {
    return d->out_tyname.size == 4 && (memcmp(d->out_tyname.ptr, "u128", 4) == 0 || memcmp(d->out_tyname.ptr, "i128", 4) == 0);
}

// ★★★ **구조체 파라미터의 필드에 쓰는 def** — 액터 핸들러가 정확히 그 모양이다
//   (`proc inc` 가 인스턴스의 `value` 를 올린다). 태그 경로에서 레코드는 **박스**라
//   그 쓰기가 **호출자에게 보인다.** 값으로 넘기면 그 쓰기가 **사라진다.**
//   ⇒ 구조체 파라미터는 **참조로** 넘긴다(`ar`), 그리고 반환에서 **되쓴다**.
//   ★ 보수적으로 잡는다: `field.store` 가 있고 구조체 파라미터가 있으면 그렇다고 본다.
//
// ★★★ **직접 쓰기만으로는 부족했다 — `send` 는 전이(transitive)로 쓴다.**
//   액터 인스턴스를 인자로 받아 `send x <op>` 하는 proc(예: `bump(x rec)` 가 `send x put`)
//   은 자기 안에 IRW_FSTORE 가 **없다** — 값 `send` 는 핸들러로의 **IRW_CALL 로 하강**하고,
//   필드 쓰기는 그 핸들러(`put`) 안에 있다. 그래서 `cbe_pmut` 이 직접 FSTORE 만 보면 `bump`
//   을 **비변형**으로 오판했고, 되쓰기 사슬이 끊겨 **인자로 넘긴 액터의 변형이 네이티브에서
//   사라졌다**(VM 은 액터를 박스로 공유하므로 7, 네이티브는 값 복사라 0 — 차등 스윕이 잡는
//   최악 부류). ⇒ **전이 폐포**로 잡는다: 구조체 파라미터가 있고, 스스로 변형 op 을 부르면
//   그 op 도 변형이다. 되쓰기(cbe_wb·호출지·래퍼)와 자격 판정(홈 없는 즉석 make 거절)이
//   모두 같은 술어를 쓰므로 사슬이 일관되게 이어진다.
//   과대근사는 안전하다: 평범한(비액터) 레코드는 **제자리 변형 경로가 없어** 되쓰기가
//   불변 값의 복사 = 무해이고, 홈 없는 인자엔 자격 판정이 느린 경로로 물러난다(여전히 정답).
bool cbe_pmut_direct(const low_ir_def_t *d) {
    if (!d->param_struct) return false;
    // ★★★ 2026-11-02 (W-20261102-0024) — `mut` 구조체 매개변수는 칸 쓰기(`set field`) 없이도 바뀐다: 배열 칸의 원소 쓰기
    //   (`set idx field r. body . 0 . v`)는 INDEX · ISTORE 라 아래 FSTORE 만 보던 판정이 «안 바뀜» 이라 했고, 경계 어댑터가 되쓰기를
    //   건너뛰었다 — 태그 경로 op 이 넘긴 레코드에 쓴 것이 사라졌다(VM 77 · 네이티브 5 · v1.25.1). `mut` 이면 바뀐 것으로 본다.
    //   `owned` 는 세지 않는다 — 소유를 넘긴 쪽은 그 값을 다시 못 본다(되쓸 곳이 없다 · `net.shut` 이 그 꼴).
    if (d->param_struct & d->param_mutx) return true;
    for (proven_size_t k = 0; k < d->ncode; k++)
        if (d->code[k].w == IRW_FSTORE) return true;
    return false;
}

bool cbe_pmut(const low_ir_def_t *d) {
    if (!d->param_struct) return false;
    if (g_kc.pmut_ready && g_kc.pmut_ir) {
        proven_size_t idx = (proven_size_t)(d - g_kc.pmut_ir->defs);
        if (idx < g_optab_n && idx < g_kc.pmut_ir->ndefs) return g_kc.pmut[idx];
    }
    return cbe_pmut_direct(d);
}

// ★ **이름은 컴파일 시점에 슬롯 번호가 된다.** 런타임 strcmp 가 사라지는 자리.
//   슬롯의 뜻은 **구조체 선언**이 정한다 — make 가 아니라(같은 구조체를 두 곳에서 만들어도
//   슬롯이 같아야 한다).
int cbe_rec_slot(const low_ir_t *ir, int sidx, proven_i64 fi) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    if (fi < 0 || (proven_size_t)fi >= ir->nfields) return -1;
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t q = 0; q < S->nf && q < K_REC_MAX; q++)
        if (proven_u8str_view_eq(S->f[q].name, ir->fields[fi])) return (int)q;
    return -1;
}

// ★★★ 2026-11-01 (W-20261101-1150 · 소유자 «모두 진행») — **액터를 가리키는 칸**: 컨테이너가 든 할당기(`vec` 의 `al a .`).
//   VM 과 태그 경로에서 이 칸은 액터 **하나**를 가리킨다(make 는 값 구조체를 베끼지만 액터 상태는 안 베낀다 — low_vm.c 의
//   vm_rec_clone). 그래서 빠른 레코드도 이 칸에 값을 풀어 두지 않는다: 평행 칸(`rssl` · `rlocsl` · `rsl`) 하나에 태그 쪽 레코드의
//   자리를 담고(lw_aref_in), 말을 보낼 때 그 레코드를 풀어 빠른 몸을 부르고 되쓴다. 칸의 모양은 둘이다 — 액터 상태가 바이트로
//   못 보이면 크기 0 · sidx -1(이름으로 찾는다), 보이면 sidx 가 그 상태를 가리킨다. 답: 그 액터 상태의 sidx, 아니면 -1.
int cbe_aref_sidx(const low_ir_t *ir, const low_ir_sfield_t *f) {
    if (f->boxed || f->arrn || f->elem || f->flt || f->slmeta || f->bxself) return -1;
    if (f->sidx >= 0)
        return ((proven_size_t)f->sidx < ir->nstructs && ir->structs[f->sidx].is_actor_state) ? (int)f->sidx : -1;
    if (f->size) return -1;
    const proven_u8str_view_t t = f->tyname.size ? f->tyname : f->cname;
    if (!t.size) return -1;
    const proven_u8str_view_t tb = low_view_after_last(t, '.');
    for (proven_size_t i = 0; i < ir->nstructs; i++) {
        if (!ir->structs[i].is_actor_state) continue;
        if (proven_u8str_view_eq(ir->structs[i].name, t) ||
            proven_u8str_view_eq(low_view_after_last(ir->structs[i].name, '.'), tb)) return (int)i;
    }
    return -1;
}

int cbe_f_nopt(const low_ir_t *ir, const low_ir_sfield_t *f) {
    if (!f->boxed || f->bxself || f->bxs1 || f->elem || f->arrn || f->slmeta || f->flt || f->size != 8) return -1;
    if (!f->tyname.size || !proven_u8str_view_eq(f->tyname, (proven_u8str_view_t){ (const proven_u8 *)"option", 6 })) return -1;
    const proven_u8str_view_t t = f->cname;
    if (!t.size) return -1;
    const proven_u8str_view_t tb = low_view_after_last(t, '.');
    int hit = -1, nshort = 0;   // 온 이름이 먼저 · 짧은 이름은 하나뿐일 때만(같은 짧은 이름이 모듈마다 설 수 있다)
    for (proven_size_t i = 0; i < ir->nstructs && hit < 0; i++) {
        const low_ir_struct_t *T = &ir->structs[i];
        if (!T->is_actor_state && !T->is_mmio && !T->is_shadow && proven_u8str_view_eq(T->name, t)) hit = (int)i;
    }
    for (proven_size_t i = 0; i < ir->nstructs && hit < 0; i++) {
        const low_ir_struct_t *T = &ir->structs[i];
        if (!T->is_actor_state && !T->is_mmio && !T->is_shadow && proven_u8str_view_eq(low_view_after_last(T->name, '.'), tb)) nshort++;
    }
    if (hit < 0 && nshort == 1)
        for (proven_size_t i = 0; i < ir->nstructs && hit < 0; i++) {
            const low_ir_struct_t *T = &ir->structs[i];
            if (!T->is_actor_state && !T->is_mmio && !T->is_shadow && proven_u8str_view_eq(low_view_after_last(T->name, '.'), tb)) hit = (int)i;
        }
    if (hit < 0) return -1;
    const int sh = cbe_nodeview(ir, hit);
    return (sh >= 0 && sh < 254) ? sh : -1;
}

// ★★ 2026-11-02 (W-20261102-0024 O4) — **소유 칸 안의 소유 칸**(`pagecache.pin2` 의 `under owned (pin b)` — pin 이 다시 `held owned (cache b)` 를
//   가진다). 안쪽 구조체가 수 칸과 «수 칸만 가진 구조체의 소유 칸» 으로만 되어 있으면 연다(한 겹 더 — 되부름은 없다). 안쪽 레코드의 소유 칸은
//   평행 칸(태그 쪽 레코드의 자리)으로 함께 나른다: 읽으면 그 자리를 풀어 두고(`cbe_emit_rec_unpack` · 평행 칸 있음), `make` 는 그 자리를 넘긴다.
bool cbe_obox_inner2_ok(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0 || S->nf > K_REC_MAX || S->total > K_REC_BYTES || S->is_shadow || S->is_mmio || S->is_actor_state) return false;
    if (low_ir_struct_has_enumlayout(ir, (proven_size_t)sidx)) return false;
    bool any = false;
    for (proven_size_t q = 0; q < S->nf; q++) {
        const low_ir_sfield_t *f = &S->f[q];
        if (cbe_obox_sidx1(ir, f, false) >= 0) { any = true; continue; }
        if (f->boxed || f->arrn || f->slmeta || f->sidx >= 0 || f->flt || f->bxself || !f->size || f->size > 8) return false;
    }
    return any;
}

int cbe_obox_sidx(const low_ir_t *ir, const low_ir_sfield_t *f) { return cbe_obox_sidx1(ir, f, true); }

int cbe_obox_sidx1(const low_ir_t *ir, const low_ir_sfield_t *f, bool deep) {
    if (!f->boxed || !f->owned || f->elem || f->arrn || f->slmeta || f->bxself || f->flt) return -1;
    const proven_u8str_view_t t = f->cname.size ? f->cname : f->tyname;
    if (!t.size) return -1;
    const proven_u8str_view_t tb = low_view_after_last(t, '.');
    for (proven_size_t i = 0; i < ir->nstructs; i++) {
        const low_ir_struct_t *T = &ir->structs[i];
        if (T->is_actor_state || T->is_mmio || T->is_shadow) continue;
        if (!proven_u8str_view_eq(T->name, t) && !proven_u8str_view_eq(low_view_after_last(T->name, '.'), tb)) continue;
        if (!cbe_rec_ok(ir, (int)i) && !(deep && cbe_obox_inner2_ok(ir, (int)i))) return -1;
        return (int)i;   // ★ 그 구조체를 **짓는** 자리(`make`)는 태그 쪽 레코드의 칸 이름표가 있어야 한다 — 그 검사는 make 가 한다
    }
    return -1;
}

// ★ 2026-11-01 — 두 구조체가 **같은 모양**인가(완전적용 별칭 `gvec` = `vecgen.vec u8 allocs.bump_bytes` 는 칸까지 같은 다른 구조체다).
//   칸의 이름 · 순서 · 크기 · 자리 · 종류가 다 같으면 빠른 레코드(바이트 · 평행 칸)가 같으므로 넘겨도 된다.
bool cbe_struct_same(const low_ir_t *ir, int a, int b) {
    if (a == b) return true;
    if (a < 0 || b < 0 || (proven_size_t)a >= ir->nstructs || (proven_size_t)b >= ir->nstructs) return false;
    const low_ir_struct_t *A = &ir->structs[a], *B = &ir->structs[b];
    if (A->nf != B->nf || A->total != B->total || A->is_actor_state || B->is_actor_state || A->is_mmio || B->is_mmio) return false;
    for (proven_size_t z = 0; z < A->nf; z++) {
        const low_ir_sfield_t *f = &A->f[z], *g = &B->f[z];
        if (!proven_u8str_view_eq(f->name, g->name) || f->size != g->size || f->off != g->off || f->boxed != g->boxed ||
            f->elem != g->elem || f->flt != g->flt || f->sidx != g->sidx || f->arrn != g->arrn || f->be != g->be) return false;
        if (low_sfield_sgn(f) != low_sfield_sgn(g)) return false;
        if (cbe_aref_sidx(ir, f) != cbe_aref_sidx(ir, g) || cbe_obox_sidx(ir, f) != cbe_obox_sidx(ir, g)) return false;
        if (cbe_f_nopt(ir, f) != cbe_f_nopt(ir, g)) return false;
    }
    return true;
}

// 이 칸이 평행 칸에 사는가 — 슬라이스 칸이거나 액터를 가리키는 칸.
bool cbe_f_slot(const low_ir_t *ir, const low_ir_sfield_t *f) {
    // ★ 2026-12-07 (W-20261207-1056 · 받은편지함 zero-init 의 C 몫) — **배열 칸은 평행 칸이 아니다**: 그 바이트는 레코드 안에 있고
    //   (`arrn`), 빠른 경로의 읽기 · 쓰기 · 경계 되짓기가 모두 바이트를 본다(`cbe_emit_rec_box` 의 `arrn` 갈래가 `boxed && elem` 보다 앞).
    //   그런데 이 판정에 들어가 있어서, 배열 칸 하나 든 레코드를 짓는 op 이 평행 칸 `rssl[16][LW_RECF]`(4 KiB)를 잡고
    //   돌려줄 때마다 스레드 칸 `lw_ret_rsl` 256 B 를 썼다(24 바이트 레코드 `sm` 의 틀 4,192 B · 부름을 지우지 못하는 TLS 쓰기).
    return (f->boxed && f->elem && !f->arrn) || cbe_aref_sidx(ir, f) >= 0 || cbe_obox_sidx(ir, f) >= 0;
}

// 평행 칸에 **태그 쪽 레코드의 자리**를 두는 칸인가(액터 칸 · 소유한 값 구조체 칸) — 경계에서 그 자리를 옮긴다.
bool cbe_f_place(const low_ir_t *ir, const low_ir_sfield_t *f) {
    return cbe_aref_sidx(ir, f) >= 0 || cbe_obox_sidx(ir, f) >= 0;
}

// make 자리 → 구조체 인덱스
int cbe_make_sidx(const low_ir_t *ir, proven_i64 mk) {
    if (mk < 0 || (proven_size_t)mk >= ir->nmakes) return -1;
    for (proven_size_t i = 0; i < ir->nstructs; i++)
        if (proven_u8str_view_eq(ir->structs[i].name, ir->makes[mk].type_name)) return (int)i;
    // ★★ 2026-11-04 (W-20261104-0013 O4) — 다른 모듈의 구조체를 별칭으로 지은 자리(`lit g.point`)는 make 의 이름이 `g.point` 이고 배치는
    //   `point` 다. 끝 이름이 단위 안에서 **하나뿐**이면 그 배치다(둘이면 모른다 — 고르지 않는다). 전엔 짝을 못 찾아 op 이 태그 경로에 남았다.
    const proven_u8str_view_t tl_ = low_view_after_last(ir->makes[mk].type_name, '.');
    if (tl_.size == ir->makes[mk].type_name.size) return -1;
    int hit_ = -1;
    for (proven_size_t i = 0; i < ir->nstructs; i++)
        if (proven_u8str_view_eq(ir->structs[i].name, tl_)) { if (hit_ >= 0) return -1; hit_ = (int)i; }
    return hit_;
}

int cbe_make_for_struct(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    for (proven_size_t m = 0; m < ir->nmakes; m++)
        if (proven_u8str_view_eq(ir->makes[m].type_name, ir->structs[sidx].name) &&
            ir->makes[m].nfields == ir->structs[sidx].nf) return (int)m;
    return -1;
}

// ★★★ 2026-11-04 (W-20261104-0013 O4) — **짐을 싣는 열거의 갈래 값**(`shape.circle 2`)을 빠른 레코드로 나른다. 배치는 `$t` + 갈래들의 칸을
//   이어 붙인 것이고(ir 의 fat-struct), 갈래 값은 그 갈래의 칸만 채운 레코드다(태그 경로 · VM). 빠른 레코드는 배치 전체를 들고 다른 갈래의
//   칸은 0 이다 — 읽는 쪽(`match`)은 `$t` 를 먼저 보고 제 갈래의 칸만 읽는다. 경계에서 태그 값으로 되지을 때는 `$t` 로 갈래를 골라 그 갈래의
//   `make` 자리로 짓는다. 단위 안에서 한 번도 짓지 않는 갈래는 make 자리가 없다 — 그 갈래의 값은 이 단위에 생길 수 없으므로 되짓기는
//   그 자리에서 멈춘다(조용히 다른 갈래로 짓지 않는다). 적어도 한 갈래는 make 자리가 있어야 연다.
int cbe_penum_mk(const low_ir_t *ir, int sidx, unsigned v) {
    const low_ir_struct_t *S = &ir->structs[sidx];
    proven_size_t want = 0;
    for (proven_size_t q = 0; q < S->nf; q++) if ((S->f[q].vmask >> v) & 1u) want++;
    for (proven_size_t m = 0; m < ir->nmakes; m++) {
        if (!proven_u8str_view_eq(ir->makes[m].type_name, S->name) || ir->makes[m].nfields != want) continue;
        bool ok_ = true;
        for (proven_size_t z = 0; z < ir->makes[m].nfields && ok_; z++) {
            int sl = -1;
            for (proven_size_t q = 0; q < S->nf; q++) if (proven_u8str_view_eq(S->f[q].name, ir->makes[m].fields[z])) { sl = (int)q; break; }
            ok_ = sl >= 0 && ((S->f[sl].vmask >> v) & 1u);
        }
        if (ok_) return (int)m;
    }
    return -1;
}

bool cbe_penum_ok(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (!S->is_penum || !S->nvar || S->nvar > 32 || !S->nf || S->f[0].size != 4) return false;
    for (unsigned v = 0; v < S->nvar; v++) if (cbe_penum_mk(ir, sidx, v) >= 0) return true;
    return false;
}

// 이 구조체를 **레코드 값**으로 내릴 수 있나 — 필드가 전부 스칼라여야 한다.
//   ★ `allow_flt`: 레코드 **값**(make·field·encode·반환)은 부동 필드를 **비트로** 슬롯에
//     담을 수 있다. 하지만 구조체 **파라미터**는 안 된다 — 어댑터가 필드를 정수로 읽는다.
bool cbe_rec_ok_f(const low_ir_t *ir, int sidx, bool allow_flt) {
    if (sidx >= 0 && (proven_size_t)sidx < ir->nstructs && low_ir_struct_has_enumlayout(ir, (proven_size_t)sidx)) return false;   // ★ RFC-0150 §8-31
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0 || S->nf > K_REC_MAX || S->total > K_REC_BYTES) return false;
    // ★★★ **배열 칸을 가진 구조체는 빠른 경로가 나르지 않는다** (2026-10-11 · RFC-0144 의 matrix 칸이 찾았다). 아래 `cbe_rec_slice_ok`
    //   는 그렇게 막는데 이 관문은 막지 않았다 — 배열 칸 구조체는 `viewable` 이라 그대로 통과했고, 빠른 경로의 `make` 는 그 칸을
    //   **슬라이스 칸**으로 실어 나열 리터럴의 읽기 전용 상수를 가리키게 했다. 칸에 쓰면 상수에 쓰고(`-O2` 는 그 쓰기를 못 본
    //   것으로 읽는다), VM 은 100 · 네이티브는 1 이었다. 값 복사(칸의 바이트를 레코드가 가진다)는 태그 경로가 한다.
    for (proven_size_t q = 0; q < S->nf; q++) if (S->f[q].arrn) return false;
    // ★★★ **필드가 전부 *크기 있는 스칼라* 여야 한다 — 그리고 그것을 이제 진짜로 검사한다**
    //   (2026-07-19, lib/alloc.low 이 찾았다). 위 주석은 그렇게 **단언하면서** 중첩·부동만 봤다.
    //   `state mem mut slice u8 . .` 를 가진 actor 는 그냥 통과했고, 경계 어댑터가
    //   **모든 필드를 정수로 읽었다**:
    //       ar[0][0] = lw_want_int(lw_field(a[0], 0), "ints");   ← mem 은 슬라이스다
    //   ⇒ 네이티브가 `panic: ints` 로 죽었다. VM 은 태그 값이라 멀쩡했으므로 **오라클이 갈렸고**,
    //     그 갈림이 이 결함을 볼 수 있게 한 유일한 이유다.
    //   ★★ **크기로는 못 잡는다**: 액터 상태를 읽는 코드가 크기를 모르는 타입에 `sz = 8` 을
    //     **때려 넣는다**(low_ir.c) — 그래서 `slice u8` 이 `u64` 와 구별되지 않는다.
    //     구별이 남아 있는 곳은 그때 함께 세우는 `viewable`(= 전 필드가 크기 있는 스칼라)뿐이다.
    //   ★ 인자 **있는** 핸들러는 다른 이유로 태그 경로에 남아 안 밟혔다 ⇒ `vm_alloc.low`
    //     (스칼라 state)로는 절대 보이지 않았다. **모양이 없으면 검사도 없다.**
    if (!S->viewable) return false;
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (S->f[q].sidx >= 0) return false;                  // 중첩 구조체 필드 ⇒ 안 내린다
        if (S->f[q].flt) { if (!allow_flt || S->f[q].size > 8) return false; }  // 부동은 값에서만
    }
    return true;
}

// ★★ 2026-11-18 (W-20261118-2346 · RFC-0157 6 · unbuilt) — `encode_canonical` 의 빠른 길. 정규 그림자 sx 의 원래 구조체를 찾는다:
//   레코드가 그 원래 구조체의 바이트 배치이고(빠른 길의 레코드), 칸이 전부 1 · 2 · 4 · 8 바이트 스칼라일 때만(중첩 · 배열 · 열거 배치 ·
//   128 비트 칸은 태그 길 그대로). 칸 순서는 그림자와 같다(ir_canon_shadow 가 베낀다). 못 찾으면 -1.
int cbe_canon_src(const low_ir_t *ir, int sx) {
    if (sx < 0 || (proven_size_t)sx >= ir->nstructs || !ir->structs[sx].canon || ir->structs[sx].total > 64) return -1;
    for (proven_size_t o = 0; o < ir->nstructs; o++) {
        if (ir->structs[o].cshadow1 != (proven_u16)(sx + 1)) continue;
        const low_ir_struct_t *S = &ir->structs[o], *G = &ir->structs[sx];
        if (!cbe_rec_ok_f(ir, (int)o, true) || S->nf != G->nf) return -1;
        for (proven_size_t q = 0; q < S->nf; q++) {
            const proven_u16 z = S->f[q].size;
            if ((z != 1 && z != 2 && z != 4 && z != 8) || G->f[q].size != z || G->f[q].flt != S->f[q].flt) return -1;
        }
        return (int)o;
    }
    return -1;
}

bool cbe_rec_ok(const low_ir_t *ir, int sidx) { return cbe_rec_ok_f(ir, sidx, false); }

// ★★ 2026-11-01 (W-20261101-1828 · 소유자 «다음 진행할 것들 마저») — **배열 칸을 가진 구조체를 한 op 안의 값으로** 나른다.
//   VM 의 레코드는 배열 칸의 바이트를 제 버퍼에 가지고(`vm_rec_arrays`), `make` 가 그 바이트를 베끼고, `field` 는 그 바이트를 보는
//   슬라이스를 주고, `set field` 는 제자리에 베낀다. 빠른 레코드의 배치(`ir_struct_layout`)는 이미 C 와 같은 인라인 배치라 그 바이트가
//   레코드 버퍼 안에 있다 — 2026-10-11 의 결함은 `make` 가 칸에 **나열 상수를 가리키는 슬라이스**를 담은 것이었다(지금은 베낀다).
//   여는 것: 원소가 수인 배열 칸(줄 · 구조체 원소는 아님)과 크기 있는 스칼라 칸. 경계(매개변수 · 반환 · 인자)는 아직 닫혀 있다 —
//   바깥 관문들(`cbe_rec_ok_f` …)은 그대로 배열 칸을 거절한다.
// ★ 2026-11-02 (W-20261102-0024 O4) — 배열 안의 배열 칸(줄 · 세 겹 이상)도 연다: 읽으면 줄의 나열(K_ROWS · 줄 바이트 ≤ 255 · 줄 꼴 칸 ≤ 63)이고,
//   바이트는 납작한 배열 칸과 같다(arrn = 맨 안 원소 수 · arresz = 그 폭). 베끼기 · 되쓰기는 바이트 수만 본다.
unsigned cbe_arr_rb(const low_ir_sfield_t *f) {
    return (f->arrmeta & IR_ROW_BIT) ? (unsigned)(((proven_u64)f->arrmeta >> 32) & 0xffffffu) : 0u;
}

unsigned cbe_arr_rsub(const low_ir_sfield_t *f) {
    return (f->arrmeta & IR_ROW_BIT) ? (unsigned)(((proven_u64)f->arrmeta & IR_ROWSUB_MASK) >> IR_ROWSUB_SHIFT) : 0u;
}

bool cbe_f_arr(const low_ir_sfield_t *f) {
    if (!f->arrn || f->arresz < 1 || f->arresz > 8 || (f->arrmeta & IR_STRUCT_BIT)) return false;
    if (f->arrmeta & IR_ROW_BIT) {
        const unsigned rb_ = cbe_arr_rb(f);
        return rb_ && rb_ <= 255 && rb_ % f->arresz == 0 && ((unsigned)f->arrn * f->arresz) % rb_ == 0 && cbe_arr_rsub(f) <= 63;
    }
    return true;
}

unsigned char cbe_arr_fl(const low_ir_sfield_t *f) {
    unsigned char m_ = 0;
    if (f->arrmeta & IR_FLT_BIT) m_ = CBE_FL_FLT;
    else if ((f->arrmeta & IR_SGN_BIT) && f->arresz < 8) m_ = CBE_FL_SGN;
    return (unsigned char)(m_ | (cbe_arr_rsub(f) << 2));   // 줄 칸이면 아래 줄 꼴(K_ROWS 의 fl)
}

// 배열 칸을 읽은 값의 종류와 길이 — 줄이면 K_ROWS(길이 = 줄 수 · vn = 줄 바이트), 아니면 K_SL(길이 = 원소 수).
kind_t cbe_arr_k(const low_ir_sfield_t *f) { return cbe_arr_rb(f) ? K_ROWS : K_SL; }

bool cbe_rec_arr_ok(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    if (low_ir_struct_has_enumlayout(ir, (proven_size_t)sidx)) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0 || S->nf > K_REC_MAX || S->total > K_REC_BYTES || S->is_shadow || S->is_mmio || S->is_actor_state) return false;
    bool any = false;
    for (proven_size_t q = 0; q < S->nf; q++) {
        const low_ir_sfield_t *f = &S->f[q];
        if (f->arrn) { if (!cbe_f_arr(f)) return false; any = true; continue; }
        if (f->sidx >= 0 || f->boxed || !f->size || f->size > 8) return false;
        if (f->flt && f->size != 4 && f->size != 8) return false;
    }
    return any;
}

// ★★★★★ **RFC-0106 단계 1 — 슬라이스 필드를 든 struct 도 파라미터로 나른다.**
//   스칼라 필드는 지금처럼 64 바이트 버퍼에, **슬라이스 필드는 그 옆의 평행 칸**
//   (`rsl[파라미터][슬롯]`)에 산다. 이 관문은 *"그 모양인가"* 만 답한다:
//     · 필드 수·크기는 여전히 프레임 안 · 중첩 struct·부동은 여전히 거절
//     · boxed 필드는 **슬라이스이고 원소 폭을 아는 것**만 허용(`elem != 0`)
//   ★ 단계 1 은 **읽기만**이다. 쓰기(FSTORE)·`make`·호출 인자·반환은 아래 자리들이
//     여전히 엄격한 `cbe_rec_ok` 를 물으므로 **저절로 물러난다** — 한 번에 하나씩.
bool cbe_rec_slice_ok(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t q = 0; q < S->nf; q++) if (S->f[q].arrn) return false;   // ★ T2b-3b 배열 칸 — 값 복사는 태그 경로가 한다
    if (S->nf == 0 || S->nf > K_REC_MAX || S->total > K_REC_BYTES) return false;
    bool any_slice = false;
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (cbe_f_place(ir, &S->f[q])) { any_slice = true; continue; }   // ★ 액터 칸 · 소유한 값 구조체 칸 — 평행 칸에 산다(2026-11-01)
        if (cbe_f_nopt(ir, &S->f[q]) >= 0) { any_slice = true; continue; }   // ★ 2026-11-03 — 마디를 가리키는 칸: 바이트 자리에 주소 하나
        if (S->f[q].sidx >= 0) return false;          // 중첩 구조체 필드
        if (S->f[q].flt) return false;                // 부동은 값에서만
        if (S->f[q].boxed) {
            if (!S->f[q].elem) return false;          // 슬라이스가 아니거나 폭을 모른다
            any_slice = true;
            continue;
        }
        // ★★★★★ **크기 0 = 바이트로 나를 수 없는 것** (2026-08-30, WO-0155 — 골든이 찾았다).
        //   `vecgen` 의 `vec` 은 `al a .` 를 든다 — comptime 타입으로 받은 **capability** 다.
        //   `boxed` 도 아니고(타입 낱말이 하나다) 크기도 **0** 인데, 내 관문은 그것을
        //   *"평범한 스칼라"* 로 보고 통과시켰다 ⇒ 경계가 `lw_want_int` 로 읽어
        //   네이티브가 **`panic: ints`** 로 죽었다(`jobq`·`entity`).
        //   ★ 그리고 크기 0 필드가 있으면 `ir_struct_layout` 이 **거기서 멈추므로**
        //     그 뒤 필드의 오프셋도 못 믿는다 — 두 이유가 같은 한 줄로 막힌다.
        //   ☞ *"스칼라가 아니다" 를 `boxed` 하나로만 물으면, 크기 0 이라는 다른 얼굴을 놓친다.*
        if (!S->f[q].size) return false;
    }
    if (!any_slice) return S->viewable;               // 슬라이스가 없으면 옛 판정 그대로
    return true;
}

// ★★ 2026-10-31 (W-20261031-1421 · 소유자 «다른 것들 다 진행») — **안에 구조체를 품은 · 부동 칸을 가진 구조체 파라미터**.
//   빠른 경로의 레코드는 그 구조체의 바이트 배치이므로 안의 구조체는 같은 바이트의 한 구간이고(FIELD 가 주소만 옮긴다), 부동 칸은 그 폭의
//   비트다. 막혀 있던 것은 경계 어댑터였다 — 태그 값을 칸마다 정수로 풀었다. 그래서 어댑터가 안으로 내려가 풀게 하고(cbe_emit_rec_in),
//   **몸이 레코드를 바꾸지 않는 op 에만** 연다: 되쓰기(mut 파라미터 · 액터 핸들러)는 여전히 칸마다 정수로 쓴다 — 그 자리는 열지 않았다.
bool cbe_rec_nested_ok(const low_ir_t *ir, int sidx, int depth) {
    if (depth > 4 || sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    if (low_ir_struct_has_enumlayout(ir, (proven_size_t)sidx)) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (!S->viewable || S->is_mmio || S->nf == 0 || S->nf > K_REC_MAX || S->total > K_REC_BYTES) return false;
    for (proven_size_t q = 0; q < S->nf; q++) {
        const low_ir_sfield_t *f = &S->f[q];
        if (f->arrn || f->boxed || !f->size) return false;
        if (f->sidx >= 0) { if (!cbe_rec_nested_ok(ir, f->sidx, depth + 1)) return false; continue; }
        if (f->flt) { if (f->size != 4 && f->size != 8) return false; continue; }
        if (f->size > 8) return false;
    }
    return true;
}

// ★★★★★ **왜 안 되는지를 이름 붙여 말한다** (2026-08-30, WO-0151).
//   `--why-slow` 는 이 자리의 실패를 *"not lowerable: a test, or too many locals"* 라고
//   적고 있었다 — **코퍼스에서 가장 큰 덩어리(463 op)** 가 그 문장을 달고 있었고,
//   그 문장은 **틀렸다**: 이 op 들은 test 도 아니고 지역이 많지도 않다. 진짜 이유는
//   *"struct 파라미터의 필드가 빠른 프레임이 나를 수 있는 스칼라가 아니다"* 이고,
//   대개 **슬라이스 필드**다(`pool.block_pool` 의 `mem`·`gens`).
//   ☞ 진단이 엉뚱한 것을 탓하면 읽는 사람은 **엉뚱한 자리를 고치러 간다**. 이 저장소가
//     같은 병을 이미 세 번 적었다(E-IR-UNSUP · E-GUARD-FALLTHROUGH · R-FEWER-PARAMS).
const char *cbe_rec_why(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return "the struct is not in this unit";
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0) return "the struct has no fields";
    if (S->nf > K_REC_MAX) return "the struct has more fields than the fast frame carries";
    if (S->total > K_REC_BYTES) return "the struct is larger than the fast frame carries";
    if (!S->viewable) {
        // ★ 슬라이스 필드면 **폭까지 말한다** — RFC-0106 이 옮길 표현이 그 폭이다.
        for (proven_size_t q = 0; q < S->nf; q++)
            if (S->f[q].boxed && S->f[q].elem)
                return "a SLICE field (the fast frame carries scalars; RFC-0106 would carry the slice too)";
        return "a field is not a sized scalar (a SLICE field, most often) — the fast frame carries scalars";
    }
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (S->f[q].sidx >= 0) return "a field is itself a struct (nested records are not carried here)";
        if (S->f[q].flt) return "a float field (floats are carried only by value)";
    }
    return "the struct parameter is not one the fast path carries";
}

// 레코드로 내릴 수 있나 — 중첩 구조체 필드를 **평탄화**로 허용한다(잎이 전부 스칼라 정수, 잎 ≤ 8).
bool cbe_rec_nest_ok(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0) return false;
    if (S->total > K_REC_BYTES) return false;   // ★ 잎을 세지 않는다 — 칸에 들어가면 된다
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (S->f[q].arrn) return false;        // ★ 배열 칸 — 값 복사는 태그 경로가 한다(위 `cbe_rec_ok_f` 의 까닭)
        if (S->f[q].sidx >= 0) { if (!cbe_rec_nest_ok(ir, (int)S->f[q].sidx)) return false; }
        else if (S->f[q].flt) return false;   // 부동 중첩 잎은 아직
    }
    return true;
}

// ★★★ **뷰**는 레코드와 다르다 — rloc[8] 슬롯에 담지 않고 **바이트 오프셋으로 직접 읽는다.**
//   그러니 레코드의 두 제약이 **뷰에는 필요 없다**: (1) 8필드 상한(rloc 크기), (2) 중첩 금지.
//   9번째 필드가 "조용히 사라지던" 자리·중첩 구조체 뷰가 여기서 막혀 있었다 — 오프셋만 맞으면
//   되는데도. **부동 필드만** 거절한다(뷰 필드 읽기는 아직 정수만 낸다). 중첩 필드는 그 자체가
//   뷰 가능해야 한다(재귀) — 읽으면 **중첩 뷰**가 된다.
bool cbe_view_ok(const low_ir_t *ir, int sidx) {
    if (low_ir_struct_has_enumlayout(ir, (proven_size_t)sidx)) return false;   // ★ RFC-0150 §8-31 — 번호 ↔ 순번은 태그 경로가 한다
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return false;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->nf == 0 || !S->viewable) return false;
    // ★ RFC-0135 D13 — 그림자(할당기 바이트에 지은 구조체 — 슬라이스 칸은 (주소, 길이) 두 낱말)는 태그 경로만이었다.
    //   ★★ 2026-11-01 (W-20261101-1828) — 원소가 수인 슬라이스 칸만 가진 그림자는 연다: 읽기는 이미 있었고(FIELD 의 slmeta 갈래 — 번역 때 지은
    //   표), 쓰기(FSTORE)는 VM 처럼 그 두 낱말을 적는다. 스스로를 품는 칸(마디의 주소)은 그대로 태그 경로다.
    if (S->is_shadow)
        for (proven_size_t q = 0; q < S->nf; q++) {
            const low_ir_sfield_t *f = &S->f[q];
            if (f->bxs1) continue;   // ★ 2026-11-02 (W-20261102-0024 O4) — 마디의 주소 칸(none = 0): FIELD · FSTORE 가 option(뷰)로 읽고 쓴다
            if (f->bxself) return false;
            if (f->slmeta) {
                const unsigned ez_ = (unsigned)(f->slmeta & 0xff);
                if ((f->slmeta & (IR_STRUCT_BIT | IR_ROW_BIT)) || !ez_ || ez_ > 8) return false;
                if ((f->slmeta & IR_FLT_BIT) && ez_ != 4 && ez_ != 8) return false;
            } else if (f->boxed || f->arrn) return false;
        }
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (S->f[q].sidx >= 0) {                              // 중첩 구조체 필드 → 재귀로 뷰 가능해야
            if (!cbe_view_ok(ir, (int)S->f[q].sidx)) return false;
        } else if (S->is_shadow && S->f[q].slmeta) continue;  // ★ 그림자의 슬라이스 칸 — (주소, 길이) 16 바이트(위에서 검증)
        else if (S->is_shadow && S->f[q].bxs1) continue;    // ★ 그림자의 주소 칸(2026-11-02)
        else if (S->f[q].arrn) { if (!cbe_f_arr(&S->f[q])) return false; continue; }   // ★ 2026-11-01 — 배열 칸: 그 바이트를 보는 슬라이스
        else if (S->f[q].size > 8) return false;            // 스칼라 잎은 long long 에 담겨야
        // 부동 잎은 오프셋으로 읽어 lw_b2f 로 f64 로 본다(아래 FIELD 방출).
    }
    return true;
}

int cbe_nodeview(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    const low_ir_struct_t *S = &ir->structs[sidx];
    if (S->is_shadow || !S->ashadow1) return -1;
    bool self_ = false;
    for (proven_size_t q = 0; q < S->nf; q++) if (S->f[q].bxself) self_ = true;
    if (!self_) return -1;
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        for (proven_size_t j = 0; j < ir->defs[i].ncode; j++)
            if (ir->defs[i].code[j].w == IRW_MAKE && cbe_make_sidx(ir, ir->defs[i].code[j].a) == sidx) return -1;
    const int sh = (int)S->ashadow1 - 1;
    if (sh < 0 || K_VIEW + sh >= K_SVIEW || !cbe_view_ok(ir, sh)) return -1;
    return sh;
}

// 매개변수의 뷰 종류를 심는다 — 종류 실행과 방출이 같은 규칙을 본다(cbe_local_kinds 뒤에 부른다).
void cbe_nodeview_seed(const low_ir_t *ir, const low_ir_def_t *d, kind_t *lk, unsigned char *lez, unsigned char *lfl, proven_size_t n) {
    for (proven_size_t q = 0; q < d->nparams && q < n && q < LOW_MAX_PARAMS; q++) {
        if ((d->param_struct >> q) & 1u) {
            const int sh = cbe_nodeview(ir, (int)d->param_sidx[q]);
            if (sh >= 0) lk[q] = (kind_t)(K_VIEW + kc_sx(sh));
        } else if (((d->param_opt >> q) & 1u) && d->param_optsx1[q]) {
            const int sh = cbe_nodeview(ir, (int)d->param_optsx1[q] - 1);
            if (sh >= 0 && sh < 254) { lk[q] = K_OPT; lez[q] = (unsigned char)(sh + 1); lfl[q] = 1; }
        }
    }
}

int cbe_pnode(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t q) {   // 이 매개변수가 마디의 뷰인가(그림자 번호 · 아니면 −1)
    if (q >= LOW_MAX_PARAMS || !((d->param_struct >> q) & 1u)) return -1;
    return cbe_nodeview(ir, (int)d->param_sidx[q]);
}

int cbe_pnodeopt(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t q) {   // `option (owned 마디)` 매개변수인가
    if (q >= LOW_MAX_PARAMS || !((d->param_opt >> q) & 1u) || !d->param_optsx1[q]) return -1;
    return cbe_nodeview(ir, (int)d->param_optsx1[q] - 1);
}

// 뷰 필드 조회 — cbe_rec_slot 과 같되 **8필드 상한이 없다**(뷰는 오프셋으로 읽으니까).
int cbe_view_slot(const low_ir_t *ir, int sidx, proven_i64 fi) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    if (fi < 0 || (proven_size_t)fi >= ir->nfields) return -1;
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t q = 0; q < S->nf; q++)
        if (proven_u8str_view_eq(S->f[q].name, ir->fields[fi])) return (int)q;
    return -1;
}

// ★★★ **이름으로 바로 슬롯을 찾는다.** 전역 필드표를 거치면, **한 번도 읽히지 않은 필드**는
//   그 표에 없어서 -1 이 나온다 — 그리고 그것이 그대로 배열 인덱스가 됐다(`rs[rsp][-1]`).
//   **읽히지 않는 필드는 흔하다**(만들기만 하고 encode 로 내보내는 레지스터 블록이 그렇다).
int cbe_slot_by_name(const low_ir_t *ir, int sidx, proven_u8str_view_t nm) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t q = 0; q < S->nf && q < K_REC_MAX; q++)
        if (proven_u8str_view_eq(S->f[q].name, nm)) return (int)q;
    return -1;
}

// 빠른 경로가 아는 낱말인가 (종류는 아래 시뮬레이터가 본다)
bool cbe_fast_word(const low_ir_ins_t *in) {
    switch (in->w) {
        case IRW_MK128:                                     // ★ W-20261105-2304 — 128 비트 정수(cbe_w128_step)
        case IRW_CONST: case IRW_LOAD: case IRW_STORE:
        case IRW_RET:   case IRW_BR:   case IRW_BRZ:   case IRW_SWITCH:   // ★ MM9-B2 점프 테이블
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_AND: case IRW_OR: case IRW_NOT: case IRW_SELECT:
        case IRW_NEG: case IRW_DIV: case IRW_MOD:
        case IRW_LEN: case IRW_INDEX: case IRW_ISTORE:      // ★ 슬라이스
        case IRW_VARRAY:                                    // ★ 타입 슬라이스 정규화
        case IRW_ASSERT:                                    // ★ **계약 검사도 그냥 정수 검사다**
        // ★★★ **내용 계약도 빠른 경로에 온다** (2026-09-09, RFC-0111 §8-11).
        //   `requires elem_le s N` 은 표면도 있고 구간 분석도 읽는데(`iv_apply_elem_requires`)
        //   **방출이 없어서** 붙이는 순간 op 이 통째로 태그 경로로 떨어졌다 — 즉 «값이 나오라고
        //   적는 계약» 이 **op 을 해석기로 보내는** 계약이었다. 편집 거리의 병목(표에서 읽은
        //   값의 넘침 검사)을 지울 수 있는 **유일한 표면**이 그 길이었다.
        //   ☞ *분석이 읽는 절은 방출도 낼 수 있어야 한다 — 아니면 그 절은 함정이다.*
        case IRW_ELEMCK:                                    // ★ 내용 계약 (RFC-0111 §8-11)
        case IRW_PANIC:
        case IRW_MAKE: case IRW_FIELD: case IRW_FSTORE:     // ★ 구조체 = 값
        case IRW_WRAP_SOME: case IRW_WRAP_NONE:             // ★ option·result = (태그,값) 쌍
        case IRW_WRAP_OK:   case IRW_WRAP_ERR:
        case IRW_ISSOME: case IRW_SOMEVAL:
        case IRW_ISOK:   case IRW_ISERR: case IRW_OKVAL: case IRW_ERRVAL:
        case IRW_VALOR:  case IRW_SPOP:  case IRW_HASVAL:
        case IRW_ELSE_NONE: case IRW_ELSE_ERR: case IRW_TRY:
        case IRW_BNEW: case IRW_CONTAINS: case IRW_COUNT:   // ★ 비트셋 = 64비트 마스크
        case IRW_SAMESL:                                    // ★ 같은 바이트인가 — 두 슬라이스 → 참거짓
        case IRW_AESCTR: case IRW_GHASH:                    // ★ 암호 잎 — 해시와 같은 모양(슬라이스와 수)
        case IRW_CHACHA20:                                  // ★ ChaCha20 (RFC-0122) — `aes_ctr` 와 같은 모양
        case IRW_POLY1305:                                  // ★ Poly1305 (RFC-0122) — 해시와 같은 모양
        case IRW_AESGCM:                                    // ★ GCM 한 덩이 (RFC-0124) — 슬라이스 여섯
        case IRW_CHAPOLY:                                   // ★ ChaCha20-Poly1305 한 덩이 (RFC-0128)
        case IRW_AESROUND: case IRW_AESLAST:                // ★ AES 한 라운드 (RFC-0119 §10)
        case IRW_SHA256: case IRW_SHA512: case IRW_SHA384: case IRW_CRC32:   // ★ 해시 — 태그와 **같은 함수**를 부른다
        case IRW_HASH64: case IRW_RNGNEXT: case IRW_RANDBYTES:  // ★ 해시·난수 — 같은 모양
        case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE:  // ★ 레인 순열 — 그냥 레인 옮기기
        case IRW_VAVG:                                          // ★ 레인 평균 — (a+b+1)>>1
        case IRW_VLOOKUP:                                       // ★ 16 칸 표 고르기 (RFC-0157 §8-19)
        case IRW_VLOADM: case IRW_VSTOREM:                      // ★ 마스크 적재·저장 — 켜진 레인만
        case IRW_TIMENOW: case IRW_TIMELOCAL: case IRW_TIMESLEEP:  // ★ 시계 — 잎 하나를 부를 뿐
        case IRW_ARGC: case IRW_ARGV:                       // ★ cap args (D2′)
        case IRW_ENVGET:                                    // ★ cap env  (D2′)
        case IRW_WRITE:                                     // ★ cap io   (A2)
        case IRW_ALLOCB:                                    // ★ cap allocator (A3)
        case IRW_RMARK: case IRW_RRESET:                    // ★ 영역 표식·되감기 — 커서 하나 (WO-0222)
        case IRW_RDIN:                                      // ★ cap io — stdin (A5)
        case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK:   // ★ 스트림 리프 (§6)
        case IRW_DOPEN: case IRW_DREAD: case IRW_DCLOSE:   // ★ 디렉터리 순회 (§6)
        case IRW_FTYPE: case IRW_LTYPE:                    // ★ 파일 타입 질의 (§6) — 따라가지 않는 짝(lstat)도
        case IRW_DMAKE: case IRW_PREMOVE: case IRW_PRENAME:   // ★ 파일시스템 변경 (§6)
        case IRW_NPAIR: case IRW_NSEND: case IRW_NRECV: case IRW_NCLOSE:   // ★ 소켓 리프 (cap net)
        case IRW_NLISTEN: case IRW_NPORT: case IRW_NCONNECT: case IRW_NACCEPT:   // ★ 네트워크 면
        case IRW_NRESOLVE:                                                       // ★ 이름 해석 (X-0032)
        case IRW_TTYRAW: case IRW_TTYREAD: case IRW_TTYSIZE:                     // ★ 터미널 (cap tty · 2026-11-01)
        case IRW_PSPAWN: case IRW_PREAD: case IRW_PPOLL: case IRW_PWAIT: case IRW_PKILL:   // ★ 자식 프로세스 (cap process · RFC-0136)
        case IRW_PREFETCH:                                                       // ★ 힌트 — 답을 안 바꾼다
        case IRW_BREMOVE: case IRW_BUNION: case IRW_BINTER: case IRW_BDIFF:
        case IRW_BEMPTY: case IRW_BSUBSET: case IRW_BCOMPL:  // ★ 집합 연산 — 전부 워드 bitwise
        case IRW_SNEW: case IRW_SPUSH: case IRW_SPOP_INTO:  // ★ 스택 = 배열 + 길이
        case IRW_SUBSLICE:                                  // ★ 부분 슬라이스 = 포인터 + 길이
        case IRW_SWAP:                                      // ★ 원소 맞바꾸기 (원소 타입 무관)
        case IRW_SCOPY:                                     // ★ 내용 복사 — 두 슬라이스의 바이트(2026-10-31 · 결과 자리로 베끼는 `return r.`)
        case IRW_XCHK:                                      // ★ REQ-0036 — 두 조각의 바이트 자리 견주기
        case IRW_FCONST:                                    // ★ f64
        case IRW_BINM:                                      // ★ 수치 프렐류드 (fmod·min·max)
        case IRW_BAND: case IRW_BOR: case IRW_BXOR:         // ★ 비트 연산 (RFC-0064)
        case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
        case IRW_ROTL: case IRW_ROTR:
        case IRW_CLMULLO: case IRW_CLMULHI:                 // ★ 캐리 없는 곱셈 (RFC-0119)
        case IRW_MULHI:                                     // ★ 곱의 윗말 (RFC-0151)
        case IRW_BNOT: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP:
        case IRW_ALOAD: case IRW_ASTORE: case IRW_AADD: case IRW_ASUB:   // ★ atomic (RFC-0018)
        case IRW_AAND: case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS:
        case IRW_AFENCE: case IRW_SFENCE:
        case IRW_BITCAST:                                   // ★ 무비용 값 재해석 (SPEC-004 §190 T0)
        case IRW_REF: case IRW_MREF: case IRW_DEREF:        // ★ 참조 = 프레임 지역의 이름
        case IRW_ENCODE:                                    // ★ 레코드 → 바이트 (프레임 버퍼)
        // ★★★ **asm 문장도 빠른 경로에 남는다** (RFC-0042 D11).
        //   여기가 없으면 리셋 진입이 `wfi` 한 줄 때문에 **태그 경로로 떨어지고**, 태그 경로
        //   하나가 인터프리터를 통째로 이미지에 끌고 온다(실측: .text 5442 B · bss 1 MB —
        //   RFC-0039 §9-3 이 같은 값을 쟀다). 프리스탠딩에서 그것은 곧 **못 쓰는 프로그램**이다.
        //   ☞ 피연산자가 있는 asm 은 아직 태그 경로다 — cbe_mark_scalar 가 그렇게 **말한다**.
        case IRW_ASM:
            return true;
        // ★★★★★ **`store` 도 빠른 경로에 든다** (2026-08-17, SIMD-0001).
        //   여기 `VSTORE` 가 없어서 **벡터를 쓰는 op 은 통째로 태그 인터프리터로 떨어졌다** —
        //   실측: 네 줄짜리 커널에 `lw_s_*` 가 아예 안 생긴다. 즉 simd 벤치가 ×1.06 인 것은
        //   **읽기만 하는 커널이라서**였고, 쓰는 커널은 그 값을 하나도 못 받고 있었다.
        //   *짝이 없는 최적화는 절반만 참이다.*
        case IRW_SPLAT: case IRW_VLOAD: case IRW_VSTORE:    // ★ SIMD — 정수·부동 레인 (종류 시뮬레이터가 본다)
        case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX:
            return true;
        case IRW_MANY: case IRW_MALL:                       // ★ 마스크 축약 — 정수만
            return (in->a & IR_FLT_BIT) == 0 && (in->a & 0x10000) == 0;
        case IRW_UNM:
            // sum/sum_fast(5,6) 은 **부동 배열**을 훑는다 — 종류 시뮬레이터가 부동 슬라이스인지 본다.
            return true;
        case IRW_BFILL:                                     // ★ 할당기가 준 바이트를 나열의 본으로 채운다(2026-10-31)
        case IRW_LBUF: case IRW_LBUFC:                      // ★ 틀 안 나열 자리 — 이 op 의 C 틀에 바이트 줄(2026-10-31 · W-20261031-1836)
        case IRW_STR:                                       // ★ 문자열 리터럴 = 바이트 슬라이스
        case IRW_RESBLK:                                    // ★ 링커가 준 칸(RFC-0039 §9-2)
        case IRW_MMIOBLK:                                   // ★ 기저 주소 위의 레지스터 블록(RFC-0042 §8-2)
        case IRW_VIEW:                                      // ★ 바이트 위의 무복사 구조체 뷰
        case IRW_TRYVIEW:                                   // ★ try_view → some(view) | none
        case IRW_EXTERN:                                    // ★ extern.call — C 함수를 직접 부른다
        case IRW_CSTR2STR:                                  // ★ cstr → str (strlen 스캔, RFC-0068 S4)
        case IRW_STR2CSTR:                                  // ★ str_buf → cstr (base 포인터, RFC-0068 S4)
        case IRW_DROP:
        case IRW_CALL:
            return true;
        // ★ 2a — 협력 floor(T0)는 칸이 작고 뜻이 따로 짜여 있어 태그 칸만 쓴다(빠른 판은 호스트 런타임에서만).
        case IRW_ASEND: case IRW_DRAIN: case IRW_SCHED:
            return !(low_ir_target()->no_heap || g_kc.conc_t0);
        case IRW_CAST:
            // narrow_try(0x40000) 는 **option** 을 낸다 — 이제 (태그,값) 쌍으로 내린다.
            return true;
        case IRW_ADD: case IRW_SUB: case IRW_MUL:
            return true;   // chk_* 는 option 을 낸다 — ws[] 위의 (태그,값) 쌍으로 내린다
        default:
            return false;
    }
}

// ★ 이 def 의 슬라이스 파라미터들의 **원소 크기**(바이트). 0 = 슬라이스 없음 · -1 = 못 내린다.
//   ★★ **폭이 섞이면 안 내린다**: 한 지역에 두 폭의 슬라이스가 흘러들면 인덱스 계산이
//     달라지고, 그러면 **조용히 틀린 바이트**를 읽는다.
// ★ **레인 폭 → 공용체 멤버** (RFC-0040 §9). 폭이 1·2·4·8 이 아니면 벡터가 아니다 —
//   여기서 억지로 고르지 않고 `lw_v_ok` 가 애초에 빠른 경로를 거절한다.
const char *lw_vmem(unsigned ez) {
    return ez == 1 ? "u8" : ez == 2 ? "u16" : ez == 4 ? "u32" : "u64";
}

// ★ 한 벡터가 **64바이트 칸에 들어가는가**. 레인 상한은 언어 전체와 같은 16(태그 풀 `l[16]`).
bool lw_v_ok(unsigned ln, unsigned ez) {
    if (!ln || ln > 16) return false;
    if (ez != 1 && ez != 2 && ez != 4 && ez != 8) return false;
    return ln * ez <= 64;
}

// ★★ 2026-11-01 (W-20261101-1828) — **배열 칸 레코드를 매개변수로 받는 op** 은 그 칸의 슬라이스를 op 밖으로 못 내보내야 한다.
//   빠른 경로의 매개변수 레코드는 부른 쪽의 바이트를 가리킨다 — 부른 쪽이 넘긴 것이 스택 임시(`first mk a.`)면 그 바이트는 다음 푸시가
//   덮는다. VM 은 레코드가 풀에 살아서 괜찮다. 검사층은 이 길을 거절하지 않으므로(`return field p. body .` 는 적합하다) 빠른 경로가
//   스스로 막는다: 몸의 낱말이 아래 목록 안에 있어야 하고(슬라이스를 담을 자리 · 감쌀 자리 · 보낼 자리가 없다), 부르는 op 은 수 · 수
//   구조체 · 같은 규칙의 배열 칸 레코드만 받아야 한다. 반환이 슬라이스면 종류 실행의 RET 이 거절한다.
bool cbe_def_arrpar(const low_ir_t *ir, const low_ir_def_t *d) {
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++)
        if (((d->param_struct >> q) & 1u) && cbe_rec_arr_ok(ir, (int)d->param_sidx[q])) return true;
    return false;
}

// ★ 2a — 빠른 `spawn send` 의 처리 코드가 될 수 있는가. 안 되면 까닭을 why 에 적는다.
bool cbe_fa_hok(const low_ir_t *ir, proven_size_t c, const bool *sc, char *why, size_t wn) {
    if (c >= ir->ndefs || c >= g_optab_n) { low_bfmt(why, wn, "a `spawn send` handler outside the first {} ops", PROVEN_ARG((int)IR_MAXOPS)); return false; }
    const low_ir_def_t *h = &ir->defs[c];
    if (!h->is_actor || h->nparams < 1 || !(h->param_struct & 1u) || (proven_size_t)h->param_sidx[0] >= ir->nstructs) {
        low_bfmt(why, wn, "`spawn send` to something that is not an actor handler"); return false; }
    if (sc && !sc[c]) { low_bfmt(why, wn, "`spawn send` to a handler that is on the tagged path itself"); return false; }
    if (cbe_struct_has_sl(ir, (int)h->param_sidx[0])) { low_bfmt(why, wn, "`spawn send` to an actor whose state has a slice field"); return false; }
    if (cbe_restart_max(ir, h) >= 0) { low_bfmt(why, wn, "`spawn send` to a `failure restart` actor (restart lives on the tagged path)"); return false; }
    if (cbe_may_suspend(ir, c, 0)) { low_bfmt(why, wn, "`spawn send` to a handler that may stop (yield · channel · await · I/O · drain)"); return false; }
    for (proven_size_t q = 1; q < h->nparams && q < LOW_MAX_PARAMS; q++) {
        const unsigned long long b = 1ull << q;
        if ((h->param_slice | h->param_struct | h->param_bset | h->param_flt | h->param_opt | h->param_vec | h->param_w128) & b) {
            low_bfmt(why, wn, "`spawn send` with an argument that is not an integer (argument {})", PROVEN_ARG((int)((int)q))); return false; }
        if (h->prng[q].has_rng) { low_bfmt(why, wn, "`spawn send` to a handler with a declared argument range"); return false; }
    }
    return true;
}

// 지역의 종류 — 파라미터는 선언이 말하고, var 는 첫 STORE 가 말한다.
// ★ `n` = 채울 칸 수. 전에는 **32 로 못 박혀** 있었다 — 지역 표를 필요한 만큼 잡게 된 뒤에는
//   (X-0028) 그 뒤 칸이 **안 채워진 채** 읽혔을 자리다. 채울 곳의 크기는 부르는 쪽이 안다.
void cbe_local_kinds(const low_ir_def_t *d, kind_t *lk, proven_size_t n) {
    for (proven_size_t i = 0; i < n; i++) lk[i] = K_INT;
    for (proven_size_t q = 0; q < d->nparams && q < n; q++) {
        if ((d->param_slice >> q) & 1u)
            lk[q] = (!g_kc.no_elemsl && d->param_selem[q]) ? (kind_t)(K_SVIEW + kc_sx(d->param_selem[q] - 1))
                  : (!g_kc.no_elemsl && d->param_rowb[q]) ? K_ROWS : K_SL;   // ★ RFC-0109 단계 1 · 줄의 나열(2026-11-01)
        else if ((d->param_struct >> q) & 1u) lk[q] = (kind_t)(K_REC + kc_sx(d->param_sidx[q]));
        else if ((d->param_flt >> q) & 1u) lk[q] = K_FLT;
        else if ((d->param_w128 >> q) & 1u) lk[q] = K_W128;   // ★ W-20261105-2304
        else if ((d->param_bset >> q) & 1u) lk[q] = K_BSET;
        else if ((d->param_opt >> q) & 1u) lk[q] = d->param_optsl[q] ? K_OPTSL : K_OPT;   // ★ option·result 파라미터 · option(슬라이스)는 2026-11-01
        else if ((d->param_vec >> q) & 1u) lk[q] = K_VEC;   // ★ 벡터 파라미터
    }
}

bool cbe_locals_over(unsigned idx) {
    low_bfmt(g_kc.sub, sizeof g_kc.sub, "local {} is past the fast frame's {} locals", PROVEN_ARG((unsigned)(idx)), PROVEN_ARG((int)(CBE_LOCMAX)));
    return false;
}

// ★ 2026-10-31 (W-20261031-2053) — `spawn actor T` 가 낮아진 꼴인가: 액터 상태를 칸마다 상수 0 으로 짓는다(low_ir.c — «선언적 초기화는 후속»).
//   수 칸의 0 은 맞는 값이다. 슬라이스 칸의 0 은 값이 아니다(정본 §10.3 (1c): 세우기 전에 읽는 것은 적합하지 않다) — VM 은 그것을 읽어 쓰면
//   «len needs a slice» 로 멈춘다. 처리기의 `E-ACTOR-UNINIT` 는 도우미 op 안으로 네 겹까지 따라가지만(2026-11-01) 그보다 깊거나 칸에 담겨
//   흐르는 길은 못 본다. 그래서 빈 슬라이스로 짓지 않고 **«아직 안 세움» 표지**(LW_UNINIT)를 둔다: 칸을 읽는 자리가 그 표지를 보면 같은 말로 멈추고, 태그 쪽으로
//   돌아갈 때는 0 으로 돌아간다(처음 빈 슬라이스로 지었더니 VM 은 멈추고 네이티브는 0 을 냈다 — 재 봤다). 안의 구조체 · 부동 칸은 받지 않는다.
//   앞의 nf 명령이 모두 `const 0` 이어야 한다(자리가 칸 하나씩 맞는다).
bool cbe_make_zero(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t j, int sx, proven_size_t nf) {
    if (sx < 0 || (proven_size_t)sx >= ir->nstructs || !ir->structs[sx].is_actor_state || j < nf) return false;
    for (proven_size_t q = 0; q < ir->structs[sx].nf; q++) {
        const low_ir_sfield_t *f = &ir->structs[sx].f[q];
        if (f->boxed && f->elem) continue;   // 슬라이스 칸 — «아직 안 세움» 표지(LW_UNINIT)를 둔다: 읽으면 VM 처럼 멈춘다
        if (f->sidx >= 0 || f->boxed || f->flt || f->arrn || !f->size || f->size > 8) return false;
    }
    for (proven_size_t q = 0; q < nf; q++) {
        const low_ir_ins_t *c = &d->code[j - nf + q];
        if (c->w != IRW_CONST || c->a != 0) return false;
    }
    return true;
}

// ★★ 2026-11-01 (W-20261101-1150) — 이 `spawn actor` 를 **태그 쪽 레코드로** 짓는가: 이 유닛의 컨테이너가 그 액터를 칸에 담는다면
//   빠른 경로에서도 처음부터 풀의 레코드 하나로 짓고 그 자리(K_AREF)만 든다. 그러면 그 액터에게 보내는 말은 모두 칸을 거친 말과 같은
//   길(풀고 · 부르고 · 되쓴다)로 가고, 풀어 든 사본이 없으니 컨테이너에 담아도 둘로 갈리지 않는다. 태그 경로의 `lw_make` 와 같은 레코드다.
bool cbe_abox(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t j, int sx, proven_size_t nf) {
    return sx >= 0 && sx < 64 && g_kc.aid_need[sx] && ir->structs[sx].nf <= CBE_AID && cbe_make_for_struct(ir, sx) >= 0 &&
           cbe_make_zero(ir, d, j, sx, nf);
}

// ★ 2026-11-01 — 이 구조체에 슬라이스 칸이 있는가. 없으면 레코드의 평행 칸(`rlocsl` · `rssl`)을 옮길 까닭이 없다 —
//   늘 옮기면 레코드 지역마다 256 B 칸이 잡혀 파일 핸들 하나 쓰는 op 의 틀이 3,840 B 가 됐다(check-frames).
bool cbe_struct_has_sl(const low_ir_t *ir, int sx) {
    if (sx < 0 || (proven_size_t)sx >= ir->nstructs) return false;
    for (proven_size_t z = 0; z < ir->structs[sx].nf; z++) if (cbe_f_slot(ir, &ir->structs[sx].f[z])) return true;
    if (ir->structs[sx].is_actor_state && sx < 64 && g_kc.aid_need[sx]) return true;   // ★ 제 자리(CBE_AID)를 나른다
    return false;
}

// ★★ W-20261105-2304 — 128 비트 낱말 하나(종류 실행과 방출이 **함께** 부른다 — 두 벌로 짓지 않는다). out 이 NULL 이면 종류만 본다.
//   답: -1 이 낱말이 아니다(다음 규칙으로) · 0 빠른 경로에 못 내린다(g_kc.sub 가 까닭) · 1 다 했다.
//   피연산자가 정수 칸(K_INT)이면 위 절반을 0 으로 본다 — VM 의 값 칸이 그렇다(정수 값의 `n` 은 0). 옮기는 양(shl …)이 그 자리다.
const char *cbe_w128_pop(kind_t k) { return k == K_W128 ? "lw_hs[--lw_hsp]" : "(lw_u128)(unsigned long long)st[--sp]"; }

int cbe_w128_step(kstack_t *st, const low_ir_ins_t *in, low_out_t *out) {
    const bool eqw = (in->w == IRW_EQ || in->w == IRW_NE) && st->n >= 2 && (st->k[st->n-1] == K_W128 || st->k[st->n-2] == K_W128);
    if (!eqw && !cbe_is_w128(in)) return -1;
    const long long m = (long long)in->a;
    #define WK_OK(k_) ((k_) == K_W128 || (k_) == K_INT)
    #define W_PUSH(k_) do { st->o[st->n] = -1; st->ve[st->n] = 0; st->vn[st->n] = 0; st->fl[st->n] = 0; st->k[st->n++] = (k_); } while (0)
    static const struct { low_irw_t w; int op; } WB[] = {
        { IRW_ADD, 0 }, { IRW_SUB, 1 }, { IRW_MUL, 2 }, { IRW_DIV, 3 }, { IRW_MOD, 4 }, { IRW_LT, 5 }, { IRW_LE, 6 }, { IRW_GT, 7 },
        { IRW_GE, 8 }, { IRW_BAND, 9 }, { IRW_BOR, 10 }, { IRW_BXOR, 11 }, { IRW_SHL, 12 }, { IRW_SHR, 13 }, { IRW_WSHL, 14 },
        { IRW_WSHR, 15 }, { IRW_ROTL, 16 }, { IRW_ROTR, 17 } };
    static const struct { low_irw_t w; int op; } WU[] = {
        { IRW_NEG, 0 }, { IRW_BNOT, 1 }, { IRW_POPCNT, 2 }, { IRW_CLZ, 3 }, { IRW_CTZ, 4 }, { IRW_BSWAP, 5 } };
    if (st->n > 56) return 0;
    if (in->w == IRW_MK128) {
        if (st->n < 1 || st->k[st->n-1] != K_INT) return 0;
        st->n--;
        if (out) low_fpf(out, "    {{ long long lo_ = st[--sp]; lw_hs[lw_hsp++] = LW_WOF(lo_, {}ull); }}\n", PROVEN_ARG((unsigned long long)((unsigned long long)in->a)));
        W_PUSH(K_W128); return 1;
    }
    if (in->w == IRW_BITCAST) {   // ★ 2026-11-25 (RFC-0157 §8-18 · 정본 §8.7.1 (3b)) — 정수 레인 벡터 → u128, 레인 0 이 가장 아랫 비트(밀고 잇는다)
        // ★ 2026-11-26 (known-defects/bitcast-128-scalar-upper-half) — 128 비트 정수끼리(i128 ↔ u128)는 같은 비트다: 아무것도 안 한다.
        if (st->n >= 1 && st->k[st->n-1] == K_W128 && !(m & 0x10000)) return 1;
        if (st->n < 1 || st->k[st->n-1] != K_VEC || st->fl[st->n-1] == CBE_FL_FLT || (m & 0x30000) ||
            (unsigned)st->vn[st->n-1] * st->ve[st->n-1] != 16) return 0;
        const int ln = (int)st->vn[st->n-1], ez = (int)st->ve[st->n-1];
        st->n--;
        if (out) low_fpf(out, "    {{ vsp--; lw_u128 b_ = 0; for (int k_ = 0; k_ < {}; k_++) b_ |= (lw_u128)vs[vsp].{}[k_] << ({} * k_);\n"
                              "      lw_hs[lw_hsp++] = b_; }}\n", PROVEN_ARG((int)ln), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(8 * ez)));
        W_PUSH(K_W128); return 1;
    }
    if (eqw) {
        if (!WK_OK(st->k[st->n-1]) || !WK_OK(st->k[st->n-2])) return 0;
        const kind_t kb = st->k[st->n-1], ka = st->k[st->n-2];
        st->n -= 2;
        if (out) low_fpf(out, "    {{ lw_u128 b_ = {}; lw_u128 a_ = {}; st[sp++] = a_ {} b_; }}\n", proven_arg_cstr(cbe_w128_pop(kb)), proven_arg_cstr(cbe_w128_pop(ka)), proven_arg_cstr(in->w == IRW_EQ ? "==" : "!="));
        W_PUSH(K_INT); return 1;
    }
    if (in->w == IRW_CAST) {
        if (m & 0x40000) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`narrow_try` of a 128-bit value (its option holds one 64-bit slot)"); return 0; }
        if (st->n < 1) return 0;
        const kind_t k0 = st->k[st->n-1];
        if (m & IR_SRC_W128) {
            if (k0 != K_W128) return 0;
            st->n--;
            if ((m & 0xff) == 0) { if (out) low_fpf(out, "    fs[fsp++] = lw_wc_flt({}ll, lw_hs[--lw_hsp]);\n", PROVEN_ARG((long long)(m))); W_PUSH(K_FLT); }
            else if ((m & 0xff) == 16) { if (out) low_fpf(out, "    lw_hs[lw_hsp-1] = lw_wf_of_w({}ll, lw_hs[lw_hsp-1]);\n", PROVEN_ARG((long long)(m))); W_PUSH(K_W128); }
            else { if (out) low_fpf(out, "    st[sp++] = lw_wf_to_int({}ll, lw_hs[--lw_hsp]);\n", PROVEN_ARG((long long)(m))); W_PUSH(K_INT); }
            return 1;
        }
        if ((m & 0xff) != 16) return 0;
        st->n--;
        if (k0 == K_INT) { if (out) low_fpf(out, "    lw_hs[lw_hsp++] = lw_wf_of_int({}ll, st[--sp]);\n", PROVEN_ARG((long long)(m))); }
        else if (k0 == K_FLT) { if (out) low_fpf(out, "    lw_hs[lw_hsp++] = lw_wf_of_flt({}ll, fs[--fsp]);\n", PROVEN_ARG((long long)(m))); }
        else if (k0 == K_W128) { if (out) low_fpf(out, "    lw_hs[lw_hsp-1] = lw_wf_of_int({}ll, LW_WLO(lw_hs[lw_hsp-1]));\n", PROVEN_ARG((long long)(m))); }   // 태그 경로와 같다(원천 표식이 없으면 아래 64 비트)
        else return 0;
        W_PUSH(K_W128); return 1;
    }
    for (size_t q = 0; q < sizeof WU / sizeof WU[0]; q++) {
        if (WU[q].w != in->w) continue;
        if (st->n < 1 || !WK_OK(st->k[st->n-1])) return 0;
        const kind_t ka = st->k[--st->n];
        if (out) low_fpf(out, "    {{ lw_u128 a_ = {}; lw_hs[lw_hsp++] = lw_wc_un({}ll, {}, a_); }}\n", proven_arg_cstr(cbe_w128_pop(ka)), PROVEN_ARG((long long)(m)), PROVEN_ARG((int)(WU[q].op)));
        W_PUSH(K_W128); return 1;
    }
    for (size_t q = 0; q < sizeof WB / sizeof WB[0]; q++) {
        if (WB[q].w != in->w) continue;
        const int op = WB[q].op;
        if (op <= 2 && (m & 0x40000)) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`chk_*` on a 128-bit value (its option holds one 64-bit slot)"); return 0; }
        if (st->n < 2 || !WK_OK(st->k[st->n-1]) || !WK_OK(st->k[st->n-2])) return 0;
        const kind_t kb = st->k[st->n-1], ka = st->k[st->n-2];
        st->n -= 2;
        if (op >= 5 && op <= 8) {
            if (out) low_fpf(out, "    {{ lw_u128 b_ = {}; lw_u128 a_ = {}; st[sp++] = lw_wc_cmp({}ll, {}, a_, b_); }}\n", proven_arg_cstr(cbe_w128_pop(kb)), proven_arg_cstr(cbe_w128_pop(ka)), PROVEN_ARG((long long)(m)), PROVEN_ARG((int)(op)));
            W_PUSH(K_INT);
        } else {
            if (out) low_fpf(out, "    {{ lw_u128 b_ = {}; lw_u128 a_ = {}; lw_hs[lw_hsp++] = lw_wf_bin({}ll, {}, a_, b_); }}\n", proven_arg_cstr(cbe_w128_pop(kb)), proven_arg_cstr(cbe_w128_pop(ka)), PROVEN_ARG((long long)(m)), PROVEN_ARG((int)(op)));
            W_PUSH(K_W128);
        }
        return 1;
    }
    #undef WK_OK
    #undef W_PUSH
    return 0;
}

bool cbe_kind_run(const low_ir_t *ir, const low_ir_def_t *d, const bool *sc,
                         kstack_t *at, kind_t *lk, kind_t *slot,
                         kind_t *retk, unsigned char *rmap,
                         unsigned char *lez, unsigned char *lln, unsigned char *lfl) {
    kstack_t st = { {0},{0},{0},{0},{0}, 0, true };
    bool live = true;
    g_kc.sub[0] = 0;
    const proven_size_t fa_di_ = (proven_size_t)(d - ir->defs);
    if (fa_di_ < g_optab_n) g_kc.faloc[fa_di_] = 0;
    unsigned long long faloc_ = 0;   // ★ 2a — 이 op 에서 빠른 `spawn send` · `drain` 을 받는 지역(끝까지 가면 g_kc.faloc 에 둔다)
    // ★ WO-0222 — 어느 지역을 **이미 읽었는가**. none 으로 시작한 option 지역을 슬라이스 option 으로 승격하는 것은
    //   읽기 전에만 한다: 방출기는 지역의 **마지막** 종류로 읽으므로, 앞선 읽기가 옛 종류로 판정됐으면 둘이 갈린다.
    //   파라미터는 경계에서 이미 채워졌으므로 읽힌 것으로 친다.
    unsigned long long loaded_ = 0;
    for (proven_size_t q = 0; q < d->nparams && q < CBE_LOCMAX; q++) loaded_ |= 1ull << q;
    for (proven_size_t j = 0; j < d->ncode; j++) {
        const low_ir_ins_t *in = &d->code[j];
        g_kc.kj = (int)j; g_kc.kw = (int)in->w;
        // ★★★ **도달 불가 코드는 아무것도 말하지 않는다.**
        //   본문 끝에는 언제나 **암묵적 `const 0; ret`** 이 붙는다(단위 반환). 그것이
        //   도달 불가인데도 "이 op 은 정수를 돌려준다" 고 읽혀서, `result` 를 돌려주는 op 이
        //   **"두 종류를 섞는다"** 고 거절당했다 — 즉 **오류를 다루는 op 은 전부 느린 경로**에
        //   남았다. **오진이다**(교훈 5). 라벨이 아니면, RET/BR 뒤는 **죽어 있다.**
        if (at[j].set) { st = at[j]; live = true; }
        else if (!live) continue;
        // ★ **깊이에 벽이 있어야 한다.** 없으면 종류 스택이 자기 이웃 배열을 밟는다
        //   — 그리고 컴파일러가 **조용히 죽는다**(그렇게 죽었다: json.low).
        if (st.n < 0 || st.n > 56) return false;
        if (g_kc.snap_on && j < g_kc.snapcap) { g_kc.snap[j] = st; g_kc.snap_live[j] = true; }   // ★ B1-3 — 명령 앞의 스택(B1-4 부터 방출기가 이것을 읽는다)
        { const int w128_ = cbe_w128_step(&st, in, NULL);   // ★ W-20261105-2304 — 128 비트 낱말(방출과 같은 함수)
          if (w128_ == 0) return false;
          if (w128_ == 1) continue; }
        kind_t a1, a2, a3;
        switch (in->w) {
            case IRW_CONST: st.o[st.n] = -1; st.k[st.n++] = K_INT; break;
            case IRW_LOAD:  if (in->a >= CBE_LOCMAX) return cbe_locals_over(in->a);
                            loaded_ |= 1ull << in->a;
                            st.ve[st.n] = lez[in->a]; st.vn[st.n] = lln[in->a]; st.fl[st.n] = lfl[in->a];
                            if (lk[in->a] == K_REF) {
                                st.o[st.n] = (signed char)rmap[in->a];
                                st.k[st.n++] = K_REF;
                                break;
                            }
                            st.o[st.n] = (signed char)in->a; st.k[st.n++] = lk[in->a]; break;
            /* (뷰는 지역에 담기면 lk 가 K_VIEW 를 기억한다 — 저장소는 슬라이스와 같다) */
            case IRW_STORE:
                if (st.n < 1) return false;
                if (in->a >= CBE_LOCMAX) return cbe_locals_over(in->a);
                // ★ W-20261105-2304 — 128 비트로 선언한 지역에 담는 수(`var s u128 0 .` 의 0)는 128 비트 값이다(위 절반 0 — VM 과 같다)
                if (st.k[st.n-1] == K_INT && ((d->loc_w128 >> in->a) & 1u)) { st.k[st.n-1] = K_W128; st.o[st.n-1] = -1; }
                // ★★ 2026-11-01 (W-20261101-1828) — 배열 칸 레코드를 담는 지역은 **한 번만** 담긴다. VM 의 `set b. <새 레코드>` 는 새 버퍼를
                //   주고 앞서 낸 칸 슬라이스는 옛 바이트를 계속 본다 — 빠른 경로는 같은 `rbuf` 에 덮어쓰므로 두 번째 담기가 그 슬라이스를 바꾼다.
                //   (되풀이 안의 `let` 은 담는 자리가 하나다 — 앞 바퀴의 슬라이스는 검사층이 블록 밖으로 못 나가게 한다, E-LIT-ESCAPE.)
                if (st.k[st.n-1] >= K_REC && st.k[st.n-1] < K_VIEW && cbe_rec_arr_ok(ir, st.k[st.n-1] - K_REC)) {
                    int ns_ = 0;
                    for (proven_size_t k_ = 0; k_ < d->ncode; k_++) if (d->code[k_].w == IRW_STORE && d->code[k_].a == in->a) ns_++;
                    if (ns_ > 1 || (proven_size_t)in->a < d->nparams) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "local {} holds a record with array fields and is stored {} times (a field slice would see the new bytes)",
                                 PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(ns_)));
                        return false; }
                }
                if (st.k[st.n-1] >= K_REC && st.k[st.n-1] < K_VIEW)   // ★ 갓 띄운 액터의 표식은 지역에 남는다(한 번 붙으면 안 떨어진다 — 보수적)
                    lfl[in->a] = (unsigned char)((lfl[in->a] & CBE_FL_NOID) | (st.fl[st.n-1] & CBE_FL_NOID));
                if (st.k[st.n-1] == K_SL || st.k[st.n-1] == K_ROWS || st.k[st.n-1] == K_VEC || st.k[st.n-1] == K_MASK ||
                    st.k[st.n-1] == K_OPTSL || st.k[st.n-1] == K_AREF || st.k[st.n-1] >= K_VIEW) {   // ★ K_OPTSL — 원소 폭(vn) · 표식(fl)을 지역이 기억한다(2026-11-01)
                    lez[in->a] = st.ve[st.n-1]; lln[in->a] = st.vn[st.n-1]; lfl[in->a] = st.fl[st.n-1];
                }
                // ★ option 지역은 내부 종류 표식(ve=sidx+1, fl=뷰?)을 lez/lfl 에 실어 왕복을 견딘다.
                if (st.k[st.n-1] == K_OPT) { lez[in->a] = st.ve[st.n-1]; lfl[in->a] = st.fl[st.n-1]; }
                if (st.k[st.n-1] == K_REF) {
                    // ★ 참조를 지역에 담으면 그 지역은 **그 대상의 다른 이름**이다.
                    //   두 대상을 담으면 이름이 흔들린다 ⇒ **안 내린다.**
                    if (rmap[in->a] != 0xff && rmap[in->a] != (unsigned char)st.o[st.n-1]) return false;
                    rmap[in->a] = (unsigned char)st.o[st.n-1];
                    slot[in->a] = K_REF; lk[in->a] = K_REF;
                    st.n--;
                    break;
                }
                            // ★ 레코드·스택을 **다른 지역에 다시 담으면** 태그 경로에서는
                            //   **별칭**이 된다(같은 박스). 값 복사는 그것과 다르다 ⇒ **안 내린다.**
                            // ★ K_VIEW·K_SVIEW 는 **참조가 아니다**(바이트 위의 무복사 뷰) —
                            //   지역에 담아도 별칭이 안 생긴다(포인터가 곧 그 자리다). 별칭 체크에서 뺀다.
                            // ★ 2026-11-04 — `match` 의 숨은 지역(d->mtmp)은 갈래 몸 앞에서만 읽힌다: 별칭이든 값 복사든 답이 같다.
                            if (st.k[st.n-1] >= K_REC && st.k[st.n-1] < K_VIEW &&
                                st.o[st.n-1] >= 0 && st.o[st.n-1] != (signed char)in->a &&
                                !(in->a < 64 && ((d->mtmp >> in->a) & 1u))) return false;
                            if ((st.k[st.n-1] == K_STK || st.k[st.n-1] == K_BSET) &&
                                st.o[st.n-1] >= 0 && st.o[st.n-1] != (signed char)in->a) return false;
                            a1 = st.k[--st.n];
                            if (slot[in->a] == K_NONE) { slot[in->a] = a1; lk[in->a] = a1; }
                            // ★ WO-0222 — option(슬라이스) 지역에 none(안쪽 표식 없는 K_OPT)을 담는 것은 같은 종류다.
                            else if (slot[in->a] == K_OPTSL && a1 == K_OPT && st.ve[st.n] == 0 && st.fl[st.n] == 0) { }
                            // ★ 겹 option 지역에 안이 빈 바깥 값(none · error — 표식 없는 K_OPT)을 담는 것도 같은 종류다.
                            else if (slot[in->a] == K_OPT2 && a1 == K_OPT && st.ve[st.n] == 0 && st.fl[st.n] == 0) { }
                            else if (slot[in->a] == K_OPT && a1 == K_OPT2 && lez[in->a] == 0 && lfl[in->a] == 0 &&
                                     !(loaded_ & (1ull << in->a))) { slot[in->a] = K_OPT2; lk[in->a] = K_OPT2; }
                            else if (slot[in->a] == K_OPT && a1 == K_OPTSL && lez[in->a] == 0 && lfl[in->a] == 0 &&
                                     !(loaded_ & (1ull << in->a))) { slot[in->a] = K_OPTSL; lk[in->a] = K_OPTSL; }
                            else if (slot[in->a] != a1) {
                                // ★★★ **바이트 슬라이스 파라미터를 구조체 배열 뷰로 되담는다**
                                //   (`s be view_array pt s`): 같은 버퍼의 **다른 뷰**이지 두 종류가
                                //   아니다. K_SL ↔ (K_SVIEW·타입배열) 재담기는 허용하고, 슬롯을
                                //   **더 구체적인 뷰**로 승격한다.
                                bool sl_a = (slot[in->a] == K_SL), sl_1 = (a1 == K_SL);
                                bool sv_a = (slot[in->a] >= K_SVIEW), sv_1 = (a1 >= K_SVIEW);
                                if ((sl_a && sv_1)) { slot[in->a] = a1; lk[in->a] = a1; }
                                else if ((sv_a && sl_1)) { /* 이미 더 구체적 — 유지 */ }
                                else {
                                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "local {} holds two kinds ({}, {})",
                                             PROVEN_ARG((long long)((long long)in->a)), proven_arg_cstr(kc_kname(slot[in->a])), proven_arg_cstr(kc_kname(a1)));
                                    return false;
                                }
                            }
                            break;
            case IRW_LEN:   if (st.n < 1 || (st.k[st.n-1] != K_SL && st.k[st.n-1] != K_ROWS && st.k[st.n-1] < K_SVIEW)) return false;
                            st.k[st.n-1] = K_INT; break;
            // ★ `elem.check` — (슬라이스, 정수 한도) → 참거짓. **정수 원소만** 내린다:
            //   부동·구조체 원소는 값이 정수가 아니므로 태그 경로에 남는다(그렇게 말한다).
            case IRW_ELEMCK:
                            if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_SL) return false;
                            if (st.fl[st.n-2]) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1;
                            st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            // ★★★★★ **해시도 빠른 경로에 온다** (2026-08-18 — 크립토 축을 열다 찾았다).
            //   `hash.sha256` 은 **태그 경로에만** 방출돼 있었다. 그래서 그것을 부르는 op 은
            //   통째로 태그로 떨어졌고, 네이티브 빌드에서도 **해석기로 돌았다** —
            //   `--why-slow` 가 *"the word `hash.sha256` is not lowered yet"* 라고 말하고 있었는데
            //   그 목록을 아무도 정기적으로 안 읽었다(2026-08-16 벡터 저장과 **같은 부류**:
            //   *느린 게 아니라 부를 수 없었다*. 답은 맞으니 차등 스윕도 못 본다).
            //   ★ 모양은 단순하다: `(바이트, 쓰기 가능한 바이트) → 쓴 길이`.
            case IRW_SHA256: case IRW_SHA512: case IRW_SHA384: case IRW_POLY1305:
                            if (st.n < 2 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            /* ★ 암호 잎: 슬라이스 넷(셋) → 수 하나. 모양이 해시와 같아 빠른 경로에 그대로 선다. */
            case IRW_AESCTR: case IRW_CHACHA20:
                            if (st.n < 4 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL ||
                                st.k[st.n-3] != K_SL || st.k[st.n-4] != K_SL) return false;
                            st.n -= 3; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_AESGCM:
                            if (st.n < 6 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL ||
                                st.k[st.n-3] != K_SL || st.k[st.n-4] != K_SL ||
                                st.k[st.n-5] != K_SL || st.k[st.n-6] != K_SL) return false;
                            st.n -= 5; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_CHAPOLY:
                            if (st.n < 5 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL ||
                                st.k[st.n-3] != K_SL || st.k[st.n-4] != K_SL ||
                                st.k[st.n-5] != K_SL) return false;
                            st.n -= 4; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_GHASH:
                            if (st.n < 3 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL ||
                                st.k[st.n-3] != K_SL) return false;
                            st.n -= 2; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_AESROUND: case IRW_AESLAST:
                            if (st.n < 2 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_SAMESL:
                            if (st.n < 2 || st.k[st.n-1] != K_SL || st.k[st.n-2] != K_SL) return false;
                            if (st.fl[st.n-1] || st.fl[st.n-2]) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_CRC32: case IRW_HASH64: case IRW_RANDBYTES:
                            if (st.n < 1 || st.k[st.n-1] != K_SL) return false;
                            st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            // ★★★ **레인 순열도 빠른 경로다** (2026-08-18). 셋 다 벡터 하나를 받아 벡터 하나를
            //   낸다 — 레인 폭도 개수도 그대로다. 태그 경로의 `lw_vperm` 과 **뜻이 같아야** 하므로
            //   아래 방출은 그 함수의 정의를 **글자 그대로** 따라간다(패닉 문구까지).
            case IRW_VREVERSE: case IRW_VROTATE:
                            if (st.n < 1 || st.k[st.n-1] != K_VEC) return false;
                            st.o[st.n-1] = -1; break;
            // ★ 평균은 **정수 인트린식**이다(태그 경로가 부동이면 패닉한다). 여기서는 그 판정을
            //   컴파일 시에 하고, 부동이면 **안 받는다** — 조용히 다른 답을 내지 않기 위해서다.
            case IRW_VLOOKUP:   // ★ 2026-11-25 (RFC-0157 §8-19) — 둘 다 vec 16 u8 이어야 빠른 경로(아니면 태그 경로가 멈춘다 — VM 과 같다)
                            if (st.n < 2 || st.k[st.n-1] != K_VEC || st.k[st.n-2] != K_VEC) return false;
                            if (st.vn[st.n-1] != 16 || st.vn[st.n-2] != 16 || st.ve[st.n-1] != 1 || st.ve[st.n-2] != 1 || st.fl[st.n-1] || st.fl[st.n-2]) return false;
                            st.n--; st.o[st.n-1] = -1; break;
            case IRW_VAVG:  if (st.n < 2 || st.k[st.n-1] != K_VEC || st.k[st.n-2] != K_VEC) return false;
                            if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2]) return false;
                            if (st.fl[st.n-1] || st.fl[st.n-2]) return false;
                            st.n--; st.o[st.n-1] = -1; break;
            case IRW_VSHUFFLE: {
                            if (st.n < 1 || st.k[st.n-1] != K_VEC) return false;
                            // ★ 레인 수와 색인 개수가 다르면 태그 경로는 **런타임에 패닉**한다.
                            //   여기서는 그 판정을 **컴파일 시**에 할 수 있다 — 그러면 안 받는다
                            //   (빠른 경로가 조용히 다른 답을 내는 일이 없어야 한다).
                            if ((int)((in->a >> 32) & 0xf) != (int)st.vn[st.n-1]) return false;
                            st.o[st.n-1] = -1; break;
            }
            case IRW_RNGNEXT: case IRW_TIMESLEEP:
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.o[st.n-1] = -1; break;
            case IRW_TIMENOW: case IRW_TIMELOCAL:
                            if (st.n >= 60) return false;
                            st.k[st.n] = K_INT; st.o[st.n] = -1; st.n++; break;
            case IRW_VARRAY: {
                // ★★★ **바이트 슬라이스 → 타입 배열.** 원소 폭은 **이 슬롯의 것**이 된다.
                if (st.n < 1) return false;
                // ★ RFC-0132 §13.10 — 줄의 배열(0x80000)은 빠른 경로가 모른다: 원소 폭(ve)이 줄 바이트여야 하는데 슬롯은 한 바이트
                //   폭만 싣는다. 안쪽 `index` 가 잘못 늘어나지 않게 태그 경로로 내려보낸다.
                if (in->a & 0x80000) {   // 줄의 배열(K_ROWS) — 두 겹 · 줄 바이트 ≤ 255 만
                    const unsigned rb_ = (unsigned)(((proven_u64)in->a >> 32) & 0xffffffu), ez_ = (unsigned)(in->a & 0xff);
                    const unsigned sub_ = (unsigned)(((proven_u64)in->a & IR_ROWSUB_MASK) >> IR_ROWSUB_SHIFT);
                    if ((in->a & 0x40000) || !ez_ || ez_ > 8 || !rb_ || rb_ > 255 || rb_ % ez_) return false;
                    if (sub_ && (sub_ > 63 || sub_ >= ir->nrowsh || !ir->rowsh_rb[sub_] || rb_ % ir->rowsh_rb[sub_])) return false;   // ★ 세 겹 이상(2026-11-02)
                    if ((in->a & 0x10000) && ez_ != 4 && ez_ != 8) return false;
                    const unsigned char fl_ = (unsigned char)(((in->a & 0x10000) ? CBE_FL_FLT : ((in->a & 0x20000) && ez_ < 8) ? CBE_FL_SGN : 0) | (sub_ << 2));
                    if (st.k[st.n-1] == K_ROWS && st.vn[st.n-1] == rb_ && st.ve[st.n-1] == ez_ && st.fl[st.n-1] == fl_) break;   // 이미 그 모양
                    if (st.k[st.n-1] != K_SL || st.ve[st.n-1] != 1) return false;
                    st.k[st.n-1] = K_ROWS; st.ve[st.n-1] = (unsigned char)ez_; st.vn[st.n-1] = (unsigned char)rb_; st.fl[st.n-1] = fl_;
                    break;
                }
                // ★ RFC-0109 단계 1 — **이미 그 모양이면 항등이다**(파라미터가 원소 단위로 들어온 자리).
                if (!g_kc.no_elemsl && (in->a & 0x40000) && st.k[st.n-1] == (kind_t)(K_SVIEW + kc_sx(((in->a >> 20) & IR_SIDX_MASK)))) break;
                if (!g_kc.no_elemsl && !(in->a & 0x40000) && st.k[st.n-1] == K_SL && st.ve[st.n-1] > 1 &&
                    st.ve[st.n-1] == (unsigned char)(in->a & 0xff)) {
                    if (in->a & 0x10000) st.fl[st.n-1] = CBE_FL_FLT;
                    else if ((in->a & 0x20000) && (in->a & 0xff) < 8) st.fl[st.n-1] = CBE_FL_SGN;
                    break;
                }
                if (st.k[st.n-1] != K_SL) return false;
                if (in->a & 0x40000) {
                    // ★★★ **구조체 원소** — sidx 를 종류에 담고, 길이를 원소 수로 본다.
                    int sx = (int)((in->a >> 20) & IR_SIDX_MASK);
                    // ★ 2026-10-31 (W-20261031-1421) — 부동 칸이 있는 구조체의 배열도 본다: 칸 읽기는 그 폭의 비트를 부동으로 읽고(뷰의 FIELD),
                    //   부동 칸에 쓰기는 위 FSTORE 가 거절한다.
                    // ★ 2026-11-02 (W-20261102-0024) — 배열 칸을 가진 구조체의 배열도 본다: 원소는 뷰이고, 그 배열 칸은 뷰의 배열 칸(무복사 · 제자리 쓰기)이다.
                    //   레코드 값을 원소에 쓰는 것(`set idx ps. i . r.`)은 아래 ISTORE 가 그대로 거절한다.
                    if (!cbe_rec_ok_f(ir, sx, true) && !cbe_rec_arr_ok(ir, sx)) return false;
                    if (st.ve[st.n-1] != 1) return false;
                    st.k[st.n-1] = (kind_t)(K_SVIEW + kc_sx(sx)); st.ve[st.n-1] = 0;
                    break;
                }
                unsigned ez = (unsigned)(in->a & 0xff);
                if (!ez || ez > 8) return false;
                if (st.ve[st.n-1] != 1) return false;   // 바이트 슬라이스 위에서만 (멱등성)
                // ★ **부호형 원소**(IR_SGN_BIT)는 슬롯에 fl=2 를 단다 — `index` 가 읽을 때 부호를 늘린다(2026-10-04).
                //   8 바이트(i64)는 늘릴 비트가 없으므로 표식 없이 그대로 읽는다(cbe_ebits_w 와 짝).
                // ★ 부동 원소 슬라이스 — 폭은 그대로, **부동 표식**을 단다(f32=4·f64=8).
                if (in->a & 0x10000) { if (ez != 4 && ez != 8) return false; st.fl[st.n-1] = CBE_FL_FLT; }
                else if ((in->a & 0x20000) && ez < 8) st.fl[st.n-1] = CBE_FL_SGN;
                st.ve[st.n-1] = (unsigned char)ez;
                break;
            }
            case IRW_ASSERT: if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.n--; break;
            case IRW_FCONST: st.o[st.n] = -1; st.k[st.n++] = K_FLT; break;
            case IRW_REF: case IRW_MREF: {
                proven_size_t tgt = (proven_size_t)(in->a & 0xffff);
                if (tgt >= CBE_LOCMAX) return cbe_locals_over((unsigned)tgt);
                if (slot[tgt] != K_NONE && slot[tgt] != K_INT) return false;   // 정수 지역만
                st.o[st.n] = (signed char)tgt;
                st.k[st.n++] = K_REF;
                break;
            }
            case IRW_DEREF:
                if (st.n < 1 || st.k[st.n-1] != K_REF || st.o[st.n-1] < 0) return false;
                st.k[st.n-1] = K_INT; break;
            case IRW_ENCODE: {
                // ★ 레코드를 **바이트로** 편다. 결과는 **프레임 안의 버퍼**를 가리키는 슬라이스다
                //   — 태그 경로는 그것을 **8칸짜리 버퍼 풀**에서 꺼냈다(다섯 번째 유한 풀).
                if (st.n < 1) return false;
                int sx = (int)(in->a & 0xffff);
                if (ir->structs[sx].canon) {   // ★ W-20261116-1800 D1 — 정규 배치는 레코드 바이트의 복사가 아니다 — 칸마다 옮긴다(2026-11-18 · cbe_canon_src)
                    const int o_ = cbe_canon_src(ir, sx);
                    if (o_ < 0 || st.k[st.n-1] != (kind_t)(K_REC + kc_sx(o_))) return false;
                    st.k[st.n-1] = K_SL; st.o[st.n-1] = -1; st.ve[st.n-1] = 1; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
                }
                if ((!cbe_rec_ok_f(ir, sx, true) && !cbe_rec_arr_ok(ir, sx)) || !ir->structs[sx].viewable) return false;   // ★ 배열 칸은 레코드 바이트 안에 있다(2026-11-01)
                if (ir->structs[sx].total > 64) return false;
                if (st.k[st.n-1] != (kind_t)(K_REC + kc_sx(sx))) return false;
                st.k[st.n-1] = K_SL; st.o[st.n-1] = -1; st.ve[st.n-1] = 1; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            }
            case IRW_SPLAT: {
                // splat: 스칼라 → 벡터(레인 수·폭은 meta 가 안다). 부동이면 입력도 f64.
                // ★ 2026-10-14 (RFC-0148 S5 의 탐침이 찾았다) — 빠른 길의 벡터에는 **레인의 부호**가 없다. 부호 있는 레인의 `reduce_*` 가
                //   부호 없이 접혀 VM 과 다른 값을 냈다(`vec i32 4` 의 -3 넷의 합: VM -12 · 네이티브 17179869172). 부호를 아는 태그 길로 보낸다.
                // ★★ 2026-11-01 (W-20261101-1828) — 부호 있는 레인은 표식(fl = CBE_FL_SGN)을 단다: 축약 · 비교가 부호를 늘려 셈한다(VM 의 `sign`).
                unsigned ln = (unsigned)((in->a >> 8) & 0xff), ez = (unsigned)(in->a & 0xff);
                if (!lw_v_ok(ln, ez)) return false;
                bool fv = (in->a & 0x10000) != 0;
                if (st.n < 1) return false;
                if (fv) { if (st.k[st.n-1] != K_FLT || (ez != 4 && ez != 8)) return false; }
                else if (st.k[st.n-1] != K_INT) return false;
                st.k[st.n-1] = K_VEC; st.vn[st.n-1] = (unsigned char)ln;
                st.ve[st.n-1] = (unsigned char)ez; st.fl[st.n-1] = fv ? CBE_FL_FLT : (in->a & IR_SGN_BIT) ? CBE_FL_SGN : 0; st.o[st.n-1] = -1;
                break;
            }
            case IRW_VLOAD: {
                // load <slice> <i> → 벡터. 부동 슬라이스면 부동 벡터.
                if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_SL) return false;
                unsigned ln = (unsigned)((in->a >> 8) & 0xff), ez = (unsigned)(in->a & 0xff);
                if (!lw_v_ok(ln, ez)) return false;
                bool fv = (in->a & 0x10000) != 0;
                // ★ 2026-11-01 — 바이트 슬라이스에서도 읽는다: VM 은 그때 색인을 원소(폭 ez) 단위로 세고 한도를 n / ez 로 둔다(low_vm.c VLOAD).
                const bool vbyte_ = st.ve[st.n-2] <= 1 && st.fl[st.n-2] == 0 && ez > 1;
                if (st.ve[st.n-2] != (unsigned char)ez && !vbyte_) return false;   // 슬롯의 원소 폭과 같아야
                const unsigned char wfl_ = fv ? CBE_FL_FLT : (in->a & IR_SGN_BIT) ? CBE_FL_SGN : 0;   // ★ 2026-11-01 — 레인의 부동 · 부호
                if (!vbyte_ && st.fl[st.n-2] != wfl_) return false;               // 슬라이스의 표식과 같아야
                if (fv && ez != 4 && ez != 8) return false;
                unsigned char fl = wfl_;
                st.n--;
                st.k[st.n-1] = K_VEC; st.vn[st.n-1] = (unsigned char)ln;
                st.ve[st.n-1] = (unsigned char)ez; st.fl[st.n-1] = fl; st.o[st.n-1] = -1;
                break;
            }
            case IRW_VSTORE: {
                // store <slice> <i> <vec> → (). `VLOAD` 의 거울 — 레인/폭은 **벡터가 실어 온다**.
                if (st.n < 3 || st.k[st.n-1] != K_VEC ||
                    st.k[st.n-2] != K_INT || st.k[st.n-3] != K_SL) return false;
                unsigned ln = (unsigned)st.vn[st.n-1], ez = (unsigned)st.ve[st.n-1];
                if (!lw_v_ok(ln, ez)) return false;
                const bool vbyte_ = st.ve[st.n-3] <= 1 && st.fl[st.n-3] == 0 && ez > 1;   // ★ 2026-11-01 — 바이트 슬라이스(VM VSTORE 와 같은 단위)
                if (st.ve[st.n-3] != (unsigned char)ez && !vbyte_) return false;   // 슬롯의 원소 폭과 같아야
                if (!vbyte_ && (st.fl[st.n-1] != 0) != (st.fl[st.n-3] != 0)) return false;  // 부동성도 같아야
                // ★ **0 을 남긴다** — IR 은 `vector.store` 뒤에 `drop` 을 낸다(태그 경로의
                //   `lw_vstore` 가 `lw_int(0)` 을 돌려주기 때문이다). 시뮬레이터가 이걸
                //   모르면 스택 모형이 어긋나 그 op 이 **조용히 태그 경로로 떨어진다** —
                //   실제로 처음에 `st.n -= 3` 이라 적었다가 `--why-slow` 가 *"drop at 28"* 로
                //   가르쳐 줬다. `IRW_SWAP` 이 바로 위에서 같은 규약을 쓴다.
                st.n -= 2; st.k[st.n-1] = K_INT; st.ve[st.n-1] = 0;
                st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            }
            // ★★★ **마스크 적재·저장** (2026-08-18) — 마지막 비-동시성 벡터 낱말 둘.
            //   빠른 경로의 마스크는 `st[]` 위의 **비트마스크**다(비교가 이미 그렇게 낸다).
            //   ☞ 스택 모양은 태그 helper 의 인자 순서 그대로다:
            //     `load_masked <src> <i> <mask> <passthrough>` · `store_masked <dst> <i> <v> <mask>`
            //   ★ 부동 레인은 아직 안 받는다 — 비트↔double 변환이 끼면 뜻이 하나가 아니다.
            case IRW_VLOADM: {
                if (st.n < 4 || st.k[st.n-1] != K_VEC || st.k[st.n-2] != K_MASK ||
                    st.k[st.n-3] != K_INT || st.k[st.n-4] != K_SL) return false;
                unsigned ln = (unsigned)((in->a >> 8) & 0xff), ez = (unsigned)(in->a & 0xff);
                if (!lw_v_ok(ln, ez)) return false;
                if (st.ve[st.n-4] != (unsigned char)ez) return false;
                if (st.vn[st.n-1] != (unsigned char)ln || st.vn[st.n-2] != (unsigned char)ln) return false;
                if ((in->a & 0x10000) || st.fl[st.n-1] || st.fl[st.n-4]) return false;
                unsigned char lnn = st.vn[st.n-1], ezz = st.ve[st.n-1];
                st.n -= 3; st.k[st.n-1] = K_VEC; st.vn[st.n-1] = lnn; st.ve[st.n-1] = ezz;
                st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            }
            case IRW_VSTOREM: {
                if (st.n < 4 || st.k[st.n-1] != K_MASK || st.k[st.n-2] != K_VEC ||
                    st.k[st.n-3] != K_INT || st.k[st.n-4] != K_SL) return false;
                unsigned ln = (unsigned)st.vn[st.n-2], ez = (unsigned)st.ve[st.n-2];
                if (!lw_v_ok(ln, ez)) return false;
                const bool mbyte_ = st.ve[st.n-4] <= 1 && st.fl[st.n-4] == 0 && ez > 1;   // ★ 2026-11-01 — 바이트 슬라이스(VM: 한도 = 바이트 / 레인 폭)
                if (st.ve[st.n-4] != (unsigned char)ez && !mbyte_) return false;
                if (st.vn[st.n-1] != (unsigned char)ln) return false;
                if (st.fl[st.n-2] || st.fl[st.n-4]) return false;
                st.n -= 3; st.k[st.n-1] = K_INT; st.ve[st.n-1] = 0;
                st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            }
            case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX:
                if (st.n < 1 || st.k[st.n-1] != K_VEC) return false;
                // ★ 부동 벡터의 축약은 **f64** 를, 정수 벡터는 정수를 낸다.
                st.k[st.n-1] = st.fl[st.n-1] == CBE_FL_FLT ? K_FLT : K_INT; st.o[st.n-1] = -1; break;
            case IRW_MANY: case IRW_MALL:
                if (st.n < 1 || st.k[st.n-1] != K_MASK) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_UNM:
                if (st.n < 1) return false;
                if (st.k[st.n-1] == K_VEC) {   // ★ 2026-11-03 (W-20261103-2113) — 레인마다 sqrt · abs · floor · ceil(lw_vun 과 같다)
                    const int sel_ = (int)(in->a & 0xf);
                    if (sel_ > 3) return false;
                    if (sel_ == 0 && st.fl[st.n-1] != CBE_FL_FLT) return false;   // 정수 레인의 sqrt 는 실행 중에 멈춘다 — 그 멈춤은 태그 경로에 둔다
                    st.o[st.n-1] = -1; break;
                }
                if ((in->a & 0xf) == 4) {   // nonzero_of — **정수 → option**
                    if (st.k[st.n-1] != K_INT) return false;
                    st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; break;
                }
                if ((in->a & 0xf) == 5 || (in->a & 0xf) == 6) {   // sum/sum_fast — **부동 슬라이스 → f64**
                    if (st.k[st.n-1] != K_SL || st.fl[st.n-1] != CBE_FL_FLT) return false;
                    st.k[st.n-1] = K_FLT; st.o[st.n-1] = -1; st.fl[st.n-1] = 0; break;
                }
                if ((in->a & 0xf) == 0) {   // sqrt — **f64 전용**
                    if (st.k[st.n-1] != K_FLT) return false;
                    break;
                }
                if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                st.o[st.n-1] = -1; break;
            case IRW_BINM:
                if (st.n < 2 || st.k[st.n-1] != st.k[st.n-2]) return false;
                if (st.k[st.n-1] == K_VEC) {   // ★ 2026-11-03 — 레인마다 min · max(정수 · 부동), fmod · pow(부동 레인만 — 정수 레인은 실행 중에 멈춘다)
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2] || st.fl[st.n-1] != st.fl[st.n-2]) return false;
                    const int sel_ = (int)(in->a & 0xff);
                    if (sel_ > 3 || ((sel_ == 0 || sel_ == 3) && st.fl[st.n-1] != CBE_FL_FLT)) return false;
                    st.n--; st.o[st.n-1] = -1; break;
                }
                if ((in->a & 0xff) == 0) { if (st.k[st.n-1] != K_FLT) return false; }   // fmod — f64 전용
                else if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                st.n--; st.o[st.n-1] = -1; break;
            case IRW_BAND: case IRW_BOR: case IRW_BXOR:
            case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
            case IRW_ROTL: case IRW_ROTR:
            case IRW_CLMULLO: case IRW_CLMULHI: case IRW_MULHI:
                // ★ 2026-11-25 (RFC-0157 §8-17) — 정수 레인의 `bit_and` · `bit_or` · `bit_xor` · `wrap_shl` · `wrap_shr` 는 레인마다(벡터가 남는다)
                if (st.n >= 2 && st.k[st.n-1] == K_VEC && st.k[st.n-2] == K_VEC &&
                    (in->w == IRW_BAND || in->w == IRW_BOR || in->w == IRW_BXOR || in->w == IRW_WSHL || in->w == IRW_WSHR)) {
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2] || st.fl[st.n-1] != st.fl[st.n-2]) return false;
                    if (st.fl[st.n-1] == CBE_FL_FLT) return false;
                    st.n--; st.o[st.n-1] = -1; break;
                }
                if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT) return false;
                st.n--; st.o[st.n-1] = -1; break;
            case IRW_BNOT: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP:
                if (in->w == IRW_BNOT && st.n >= 1 && st.k[st.n-1] == K_VEC && st.fl[st.n-1] != CBE_FL_FLT) { st.o[st.n-1] = -1; break; }
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.o[st.n-1] = -1; break;
            case IRW_ALOAD:   // atomic: [slice, i] → int
                if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_SL) return false;
                if (st.fl[st.n-2]) return false;   // ★ 부호·부동 원소의 원자 읽기는 태그 경로(부호를 늘리지 않는다)
                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND:
            case IRW_AOR: case IRW_AXOR: case IRW_ASWAP:   // [slice, i, v] → int
                if (st.n < 3 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT || st.k[st.n-3] != K_SL)
                    return false;
                if (st.fl[st.n-3]) return false;
                st.n -= 2; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_ACAS:   // [slice, i, exp, des] → int(0/1)
                if (st.n < 4 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT ||
                    st.k[st.n-3] != K_INT || st.k[st.n-4] != K_SL) return false;
                if (st.fl[st.n-4]) return false;
                st.n -= 3; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_AFENCE: case IRW_SFENCE:
                // ★ 방출기와 **같은 규약**: fence 도 자리 하나를 민다. 시뮬레이터가 이걸
                //   모르면 스택 모형이 어긋나 그 op 이 조용히 **태그 경로로 떨어진다**
                //   (실측 `--why-slow` 1 / 10 — 답은 맞는데 느려진다. 그래서 안 보인다).
                if (st.n >= (int)(sizeof st.k / sizeof st.k[0])) return false;
                st.o[st.n] = -1; st.k[st.n++] = K_INT; break;
            case IRW_BITCAST: {
                if (st.n < 1) return false;
                kind_t in_k = st.k[st.n-1];
                if (in_k == K_VEC) {   // ★ 2026-11-25 (RFC-0157 §8-18) — 벡터 → 같은 크기(≤ 8 바이트)의 부호 없는 정수. 16 바이트는 cbe_w128_step
                    if (st.fl[st.n-1] == CBE_FL_FLT || (in->a & 0x30000) || (unsigned)st.vn[st.n-1] * st.ve[st.n-1] != (unsigned)(in->a & 0xff)) return false;
                    st.k[st.n-1] = K_INT; st.vn[st.n-1] = 0; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
                }
                if (in_k != K_INT && in_k != K_FLT) return false;
                st.k[st.n-1] = (in->a & 0x10000) ? K_FLT : K_INT;   // 출력 flt 비트
                st.o[st.n-1] = -1; break;
            }
            case IRW_BNEW:
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.k[st.n-1] = K_BSET; st.o[st.n-1] = -1; break;
            case IRW_SWAP: {
                if (st.n < 3 || (st.k[st.n-3] != K_SL && st.k[st.n-3] < K_SVIEW) ||   // ★ 2026-11-01 — 구조체 배열도(원소 = 구조체 바이트)
                    st.k[st.n-2] != K_INT || st.k[st.n-1] != K_INT) return false;
                st.n -= 3; st.k[st.n] = K_INT; st.o[st.n] = -1; st.n++; break;   // ★ 0 을 남긴다
            }
            case IRW_SCOPY: {   // ★ 2026-10-31 — (받는 쪽, 주는 쪽) 두 슬라이스(바이트 · 타입 · 구조체 배열 · 줄) → 0. 참조(K_REF)는 태그 경로가 따라간다
                if (st.n < 2) return false;
                for (int z = 1; z <= 2; z++) {
                    kind_t kk_ = st.k[st.n - z];
                    if (kk_ != K_SL && kk_ != K_ROWS && kk_ < K_SVIEW) return false;
                }
                st.n -= 2; st.k[st.n] = K_INT; st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0; st.n++; break;
            }
            case IRW_XCHK: {    // ★ REQ-0036 — 두 조각(바이트 · 타입 · 구조체 배열 · 줄 · 뷰) → 0. 겹치면 멈춘다(이미터와 짝)
                if (st.n < 2) return false;
                for (int z = 1; z <= 2; z++) {
                    kind_t kk_ = st.k[st.n - z];
                    if (kk_ != K_SL && kk_ != K_ROWS && kk_ < K_VIEW) return false;
                }
                st.n -= 2; st.k[st.n] = K_INT; st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0; st.n++; break;
            }
            case IRW_SUBSLICE: {
                // ★ 2026-10-31 (W-20261031-1118) — **구조체 원소 슬라이스의 조각**: 보폭은 그 배치의 크기다. 종류(어느 배치인가)는 그대로다.
                if (st.n >= 3 && st.k[st.n-3] >= K_SVIEW && st.k[st.n-2] == K_INT && st.k[st.n-1] == K_INT) {
                    if (!ir->structs[st.k[st.n-3] - K_SVIEW].total) return false;
                    st.n -= 2; st.o[st.n-1] = -1; break;
                }
                // ★ 2026-11-03 (W-20261103-1143) — 할당기 바이트 위 그림자의 뷰를 바이트로 자른다(`drop n. use al.` 이 돌려줄 바이트 — VM 과 같은 바이트 슬라이스)
                if (st.n >= 3 && st.k[st.n-3] >= K_VIEW && st.k[st.n-3] < K_SVIEW && ir->structs[st.k[st.n-3] - K_VIEW].is_shadow &&
                    st.k[st.n-2] == K_INT && st.k[st.n-1] == K_INT) {
                    st.n -= 2; st.k[st.n-1] = K_SL; st.ve[st.n-1] = 1; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
                }
                if (st.n < 3 || st.k[st.n-3] != K_SL ||
                    st.k[st.n-2] != K_INT || st.k[st.n-1] != K_INT) return false;
                // ★★★★★ **원소 폭이 1 이 아니어도 된다** (2026-08-19). 여기서 거절하면
                //   `subslice` 를 쓰는 op 이 **통째로** 해석기로 떨어진다 — 실측으로
                //   `lib/ed25519.low` 12 op · `tests/prog/lockbox.low` 17 op 이 그랬다
                //   (크립토는 속도가 뜻을 갖는 자리다). 색인이 이미 `i·esz` 로 도는데
                //   부분 슬라이스만 못 할 이유가 없다: **포인터 산술의 같은 곱셈**이다.
                //   ☞ `.n` 은 **원소 수**이므로 경계 검사는 그대로고, 곱하는 것은 포인터뿐이다.
                unsigned char ez = st.ve[st.n-3];
                if (ez == 0) return false;              // 폭을 모르면 곱할 수가 없다
                st.n -= 2; st.k[st.n-1] = K_SL; st.ve[st.n-1] = ez; st.o[st.n-1] = -1; break;
            }
            case IRW_SNEW:
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.k[st.n-1] = K_STK; st.o[st.n-1] = -1; break;
            case IRW_SPUSH:
                // `push s x` — s 의 **집**을 알아야 한다.
                if (st.n < 2 || st.k[st.n-2] != K_STK || st.k[st.n-1] != K_INT) return false;
                if (st.o[st.n-2] < 0) return false;
                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_SPOP_INTO:
                if (st.n < 1 || st.k[st.n-1] != K_STK) return false;
                if (st.o[st.n-1] < 0) return false;
                if (in->a >= CBE_LOCMAX) return cbe_locals_over(in->a);
                if (slot[in->a] == K_NONE) { slot[in->a] = K_INT; lk[in->a] = K_INT; }
                else if (slot[in->a] != K_INT) return false;   // 스택의 원소는 **정수**다
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_CONTAINS:
                if (st.n < 2 || st.k[st.n-2] != K_BSET || st.k[st.n-1] != K_INT) return false;
                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_BREMOVE:
                // ★ `remove b k` 는 **b 를 바꾼다** — add 와 똑같이 **출신 지역**을 알아야 내릴 수 있다.
                //   (값 복사본에서 비트를 지우면 그 변경이 사라진다 — VM 은 제자리 변이라 갈렸다.)
                if (st.n < 2 || st.k[st.n-2] != K_BSET || st.k[st.n-1] != K_INT) return false;
                if (st.o[st.n-2] < 0) return false;
                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_BUNION: case IRW_BINTER: case IRW_BDIFF:
                if (st.n < 2 || st.k[st.n-2] != K_BSET || st.k[st.n-1] != K_BSET) return false;
                st.n--; st.k[st.n-1] = K_BSET; st.o[st.n-1] = -1; break;
            case IRW_BSUBSET:
                if (st.n < 2 || st.k[st.n-2] != K_BSET || st.k[st.n-1] != K_BSET) return false;
                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_BEMPTY:
                if (st.n < 1 || st.k[st.n-1] != K_BSET) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_BCOMPL:
                if (st.n < 1 || st.k[st.n-1] != K_BSET) return false;
                st.k[st.n-1] = K_BSET; st.o[st.n-1] = -1; break;
            case IRW_COUNT:
                if (st.n < 1) return false;
                if (st.k[st.n-1] == K_STK) { if (st.o[st.n-1] < 0) return false; }
                else if (st.k[st.n-1] != K_BSET) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_STR: {   // ★ 2026-11-01 — 원소 폭은 방출과 같은 자리에서(접두 리터럴 `u"…"` 은 2) · 자리에 남은 옛 표식을 지운다
                const proven_u8 ew_ = ir->strew ? ir->strew[in->a] : 1;
                st.o[st.n] = -1; st.ve[st.n] = ew_ ? ew_ : 1; st.vn[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_SL; break; }
            // ★★ 2026-10-31 (W-20261031-1836) — **틀 안 나열 자리**: 이 op 의 C 틀의 바이트 줄 한 구간(0 으로 채우거나 상수 본을 베낀다) — 쓸 수 있는 바이트 슬라이스.
            //   예산은 틀 창 몫(wbytes)과 함께 센다(아래 cbe_scalar_body — VM 과 같은 수).
            case IRW_BFILL:   // 받은 바이트 슬라이스 → 같은 자리의 앞 len 바이트(길이가 모자라면 멈춘다)
                if (st.n < 1 || st.k[st.n-1] != K_SL || st.ve[st.n-1] != 1) return false;
                st.o[st.n-1] = -1; st.fl[st.n-1] = 0; break;
            case IRW_LBUF: case IRW_LBUFC:
                if (!d->lbuf_size) return false;
                st.o[st.n] = -1; st.ve[st.n] = 1; st.vn[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_SL; break;
            // ★ 기저 주소 위의 블록도 **바이트 슬라이스**다 — 뒤이은 IRW_VIEW 가 그것을 먹는다.
            case IRW_RESBLK:
            case IRW_MMIOBLK: st.o[st.n] = -1; st.ve[st.n] = 1; st.k[st.n++] = K_SL; break;
            case IRW_VIEW: {
                // ★ 뷰는 **바이트 슬라이스 위**에 선다 ⇒ 이 def 의 슬라이스는 바이트여야 한다.
                if (st.n < 1 || st.k[st.n-1] != K_SL || st.ve[st.n-1] != 1) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "a view over kind {} (element width {}) — views stand on bytes", proven_arg_cstr(kc_kname(st.n ? st.k[st.n-1] : K_INT)), PROVEN_ARG((unsigned)(st.n ? st.ve[st.n-1] : 0))); return false; }
                int sx = (int)(in->a & 0xffff);
                if (!cbe_view_ok(ir, sx) || !ir->structs[sx].viewable) {   // ★ 뷰는 8필드·중첩 제약이 없다
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "a view of `{}`, which the fast path does not read as bytes{}", low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size), proven_arg_cstr(ir->structs[sx].is_shadow ? " (an allocator layout)" : "")); return false; }
                st.k[st.n-1] = (kind_t)(K_VIEW + kc_sx(sx)); st.o[st.n-1] = -1; break;
            }
            case IRW_TRYVIEW: {
                // ★ try_view → some(view) | none. 뷰를 **감싼 option**(lw_r.s)이 된다.
                //   내부 종류 표식: ve=sidx+1, fl=1(뷰). 스칼라/레코드 option 과 구분된다.
                if (st.n < 1 || st.k[st.n-1] != K_SL || st.ve[st.n-1] != 1) return false;
                int sx = (int)(in->a & 0xffff);
                if (!cbe_view_ok(ir, sx) || !ir->structs[sx].viewable) return false;
                st.k[st.n-1] = K_OPT; st.ve[st.n-1] = (unsigned char)(kc_sx(sx) + 1); st.fl[st.n-1] = 1;
                st.o[st.n-1] = -1; break;
            }
            case IRW_EXTERN: {
                // ★ 가변인자 씨 호출(호출 지점, argc>0)은 인자가 **스택**에 있다 — 빠른 경로의 슬롯
                //   모델과 안 맞는다. **태그 경로로 내린다**(가변인자 printf 는 성능 자리가 아니다).
                if ((proven_u64)in->a >> 16) return false;
                // ★ extern.call — 파라미터를 **직접 읽어** C 함수를 부른다(스택에서 꺼내지 않는다).
                //   반환은 long long(K_INT). 파라미터 타입은 스칼라/부동/슬라이스/cap 만 허용.
                const low_ir_def_t *E = &ir->defs[in->a & 0xffff];
                for (proven_size_t q = 0; q < E->nparams && q < LOW_MAX_PARAMS; q++) {
                    if ((E->param_cap >> q) & 1u) continue;
                    if ((E->param_struct >> q) & 1u || (E->param_opt >> q) & 1u
                        || (E->param_vec >> q) & 1u || (E->param_bset >> q) & 1u
                        || (E->param_ufn >> q) & 1u) return false;  // C 로 안 편다(태그 경로 — 콜백은 lowv .p)
                }
                // ★★★ W-20261124-2235 — 구조체 반환은 **레코드 칸**으로(C 구조체의 바이트를 그대로 담는다). 빠른 경로가 나르지 못하는 모양이면 태그 경로로.
                if (E->out_sidx1) {
                    const int rsx_ = (int)E->out_sidx1 - 1;
                    if (!cbe_rec_ok_f(ir, rsx_, true) || !cbe_sty_ok(ir, (proven_size_t)rsx_)) return false;
                    st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = (kind_t)(K_REC + kc_sx(rsx_)); break;
                }
                // ★ f64 반환 → 부동 스택, 정수 반환 → 정수 스택. 생 포인터(cstr)는 **슬라이스 칸**(RFC-0137 P3 — 포인터를 정수에 안 싣는다)
                if (E->out_ptr) { st.o[st.n] = -1; st.ve[st.n] = 1; st.fl[st.n] = 0; st.k[st.n++] = K_SL; break; }
                st.o[st.n] = -1; st.k[st.n++] = cbe_ret_flt(E) ? K_FLT : K_INT; break;
            }
            case IRW_CSTR2STR:
                // ★★★ **cstr(포인터 스칼라) → str(바이트 슬라이스)** (RFC-0068 S4 · C2).
                if (st.n < 1 || st.k[st.n-1] != K_SL) return false;   // ★ RFC-0137 P3 — cstr 는 슬라이스 칸으로 들어온다
                st.k[st.n-1] = K_SL; st.ve[st.n-1] = 1; st.o[st.n-1] = -1; break;
            case IRW_STR2CSTR:
                // ★★★ **str_buf(바이트 슬라이스) → cstr(포인터 스칼라)** (RFC-0068 S4 · C4).
                if (st.n < 1 || st.k[st.n-1] != K_SL) return false;   // 슬라이스여야(구조체 뷰는 태그 경로로)
                st.k[st.n-1] = K_SL; st.ve[st.n-1] = 1; st.o[st.n-1] = -1; break;   // ★ RFC-0137 P3 — cstr 도 슬라이스 칸
            case IRW_FNREF: return false;   // ★ 콜백 참조는 lowv .p 에 심볼 주소를 담는다 — 태그 경로로
            // ★ asm 문장(RFC-0042 D11) — 값은 **없다**(정수 0 을 민다). 피연산자가 있으면 여기 못 온다.
            case IRW_ASM:
                if ((proven_size_t)in->a < ir->nasms && ir->asms[in->a].nops > 0) return false;
                st.o[st.n] = -1; st.k[st.n++] = K_INT; break;
            case IRW_DROP:  if (st.n < 1) return false; st.n--; break;
            // ★★★ 2a — 이 op 이 띄운 액터 앞으로 넣는다 · 그 액터를 비운다 · 우편함 전체를 비운다. 받는 값은 단위(정수 0)다.
            case IRW_ASEND: case IRW_DRAIN: {
                const bool snd_ = in->w == IRW_ASEND;
                const proven_size_t c_ = snd_ ? IR_CALL_IDX(in->a) : 0;
                if (snd_ && !cbe_fa_hok(ir, c_, sc, g_kc.sub, sizeof g_kc.sub)) return false;
                const int np_ = snd_ ? (int)ir->defs[c_].nparams : 1;
                if (st.n < np_) return false;
                const int b_ = st.n - np_;
                const kind_t ak_ = st.k[b_];
                if (!(ak_ >= K_REC && ak_ < K_VIEW) || !ir->structs[ak_ - K_REC].is_actor_state ||
                    (snd_ && ak_ != (kind_t)(K_REC + kc_sx(ir->defs[c_].param_sidx[0])))) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "`{}` on an actor the fast path does not hold as a record", proven_arg_cstr(snd_ ? "spawn send" : "drain")); return false; }
                if (!(st.fl[b_] & CBE_FL_NOID) || st.o[b_] < 0 || st.o[b_] >= 64 || (proven_size_t)st.o[b_] < d->nparams) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "`{}` on an actor this op did not spawn into a local of its own", proven_arg_cstr(snd_ ? "spawn send" : "drain")); return false; }
                if (!snd_ && cbe_struct_has_sl(ir, ak_ - K_REC)) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`drain` on an actor whose state has a slice field"); return false; }
                for (int q = 1; q < np_; q++) if (st.k[b_ + q] != K_INT) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`spawn send` argument {} is not an integer", PROVEN_ARG((int)(q))); return false; }
                faloc_ |= 1ull << st.o[b_];
                if (snd_ && c_ < g_optab_n) g_kc.qthunk[c_] = true;
                st.n = b_;
                st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_INT; break;
            }
            case IRW_SCHED: st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_INT; break;
            case IRW_WRAP_SOME: case IRW_WRAP_OK:
                if (st.n < 1) return false;
                // ★★★ option·result 는 **레코드**도 감쌀 수 있다 — lw_r 에 .r[8] 슬롯이 있다.
                //   내부 종류를 ve 에 새긴다(레코드면 sidx+1, 스칼라면 0). parse_header 가
                //   `ok make header` 로 정확히 이 모양이다(result<record, error>).
                if (st.k[st.n-1] >= K_REC && st.k[st.n-1] < K_VIEW) {
                    // ★★★★★ **감싼 레코드의 슬라이스 칸은 아직 안 맞는다** (2026-08-30, WO-0158).
                    //   `lw_r` 에 평행 칸(`rsl`)을 붙이고 wrap/unwrap 이 그것을 나르게 했지만,
                    //   열어 보니 스윕이 **`slice index out of bounds`** 로 답했다 —
                    //   `lw_r` 는 **값으로 오간다**(레지스터 두 개가 설계였다). 64 바이트에
                    //   16 칸짜리 슬라이스 배열을 더하면 그 값이 커지고, 감싼 값이 호출을
                    //   건널 때 칸이 **어디까지 살아 있는지**가 아직 정리되지 않았다.
                    //   ⇒ §4 규율대로 관문을 닫아 둔다. 평행 칸 자체는 남겨 둔다 —
                    //     다음 단계가 그 위에서 시작한다.
                    //   ☞ *값으로 오가는 것에 칸을 더하면, 그 값이 지나는 모든 자리를
                    //     함께 세어야 한다 — 프레임 안에서만 맞으면 아직 맞은 것이 아니다.*
                    // ★★ 2026-11-01 (W-20261031-2053) — 연다. 칸이 지나는 자리를 다 셌다: 싸기 · 지역에 담기/꺼내기(`wssl` ↔ `wlocsl`) ·
                    //   벗기기(→ `rssl`) · 돌려주기(→ 스레드마다 하나인 `lw_ret_rsl`) · 돌려받기(→ `wssl`). `lw_r` 에 칸을 붙이지 않는다.
                    if (!cbe_rec_ok(ir, st.k[st.n-1] - K_REC) && !cbe_rec_slice_ok(ir, st.k[st.n-1] - K_REC)) return false;
                    if (st.fl[st.n-1] & CBE_FL_NOID) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`some` of an actor spawned in this op"); return false; }
                    unsigned char rmk = (unsigned char)(st.k[st.n-1] - K_REC + 1);
                    // ★ 레코드-감싼 option/result 는 뷰가 아니다 → fl=0(이미터 WRAP_SOME/OK 와 일치시켜야
                    //   자격 판정과 코드생성이 같은 상태를 본다 — some_value 뷰-오라우팅 SEGV 수정).
                    st.k[st.n-1] = K_OPT; st.ve[st.n-1] = rmk; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
                }
                // ★★ 2026-11-01 (W-20261101-1828) — **구조체 뷰를 감싼다**(`some v` — 할당기 바이트 위에 지은 마디 · 트리 칸). `try.view` 가 이미 내는
                //   모양이다(ve = sidx+1 · fl = 1 · 값은 `ws[].s` 의 (포인터, 길이)). option 만.
                if (st.k[st.n-1] >= K_VIEW && st.k[st.n-1] < K_SVIEW && in->w == IRW_WRAP_SOME) {
                    const int vsx_ = st.k[st.n-1] - K_VIEW;
                    if (vsx_ >= 255) return false;
                    st.k[st.n-1] = K_OPT; st.ve[st.n-1] = (unsigned char)(kc_sx(vsx_) + 1); st.fl[st.n-1] = 1; st.vn[st.n-1] = 0; st.o[st.n-1] = -1; break;
                }
                // ★★★★ WO-0222 — **슬라이스를 감싼다**(`some v`). option 만(result 는 아직).
                // ★★ 2026-11-01 (W-20261031-2053) — 원소 폭이 1 이 아닌 슬라이스도(`option slice u32`). 폭은 `vn`(0 = 1), 부호 · 부동 표식은 `fl` 에 싣는다
                //   — `ve` 는 0 으로 둔다(표식 없는 K_OPT 의 none 과 맞추는 규칙들이 `ve` 를 본다).
                if (st.k[st.n-1] == K_SL && in->w == IRW_WRAP_SOME) {
                    const unsigned char w_ = st.ve[st.n-1] ? st.ve[st.n-1] : 1;
                    if (w_ != 1 && w_ != 2 && w_ != 4 && w_ != 8) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`some` of a slice whose element width is {}", PROVEN_ARG((unsigned)(w_))); return false; }
                    st.k[st.n-1] = K_OPTSL; st.ve[st.n-1] = 0; st.vn[st.n-1] = (unsigned char)(w_ > 1 ? w_ : 0); st.o[st.n-1] = -1; break;
                }
                // ★ 수를 싼 option · result 를 다시 싼다 → 겹(K_OPT2). 안 태그는 `t2` 로 옮긴다.
                if (st.k[st.n-1] == K_OPT && st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0) {
                    st.k[st.n-1] = K_OPT2; st.o[st.n-1] = -1; break; }
                if (st.k[st.n-1] != K_INT) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "`{}` of kind {}", proven_arg_cstr(in->w == IRW_WRAP_OK ? "ok" : "some"), proven_arg_cstr(kc_kname(st.k[st.n-1]))); return false; }
                st.k[st.n-1] = K_OPT; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            case IRW_WRAP_NONE: case IRW_WRAP_ERR:
                st.o[st.n] = -1; st.ve[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_OPT; break;
            // ★★★★ WO-0222 — 뿌리에서 깎는다: 정수 하나 → option(바이트 슬라이스). 영역의 표식·되감기는 정수 커서다.
            case IRW_ALLOCB:
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.k[st.n-1] = K_OPTSL; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            case IRW_RMARK:
                st.o[st.n] = -1; st.ve[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_INT; break;
            case IRW_RRESET:
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.n--; break;
            case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR:
                if (st.n >= 1 && st.k[st.n-1] == K_OPTSL && in->w == IRW_ISSOME) {
                    st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break; }
                if (st.n < 1 || (st.k[st.n-1] != K_OPT && st.k[st.n-1] != K_OPT2)) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_SOMEVAL: case IRW_OKVAL:
                if (st.n >= 1 && st.k[st.n-1] == K_OPTSL && in->w == IRW_SOMEVAL) {   // ★ WO-0222 — 슬라이스(폭은 vn · 표식은 fl)
                    st.k[st.n-1] = K_SL; st.ve[st.n-1] = st.vn[st.n-1] ? st.vn[st.n-1] : 1; st.vn[st.n-1] = 0; st.o[st.n-1] = -1; break; }
                if (st.n >= 1 && st.k[st.n-1] == K_OPT2) {   // 겹을 한 겹 벗긴다 → 수를 싼 option · result
                    st.k[st.n-1] = K_OPT; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break; }
                if (st.n < 1 || st.k[st.n-1] != K_OPT) return false;
                // ★ 감싼 값을 꺼낸다(ve 표식): fl=1 이면 **뷰**, 아니면 **레코드**, ve=0 이면 정수.
                if (st.ve[st.n-1]) {
                    kind_t inner = st.fl[st.n-1]
                        ? (kind_t)(K_VIEW + kc_sx(st.ve[st.n-1] - 1))
                        : (kind_t)(K_REC + kc_sx(st.ve[st.n-1] - 1));
                    st.k[st.n-1] = inner; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
                }
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_ERRVAL:
                if (st.n < 1 || (st.k[st.n-1] != K_OPT && st.k[st.n-1] != K_OPT2)) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_ELSE_NONE: case IRW_ELSE_ERR:
                if (st.n < 1 || st.k[st.n-1] != K_OPT) return false;
                break;
            case IRW_TRY:
                // ★ `try` 는 **오류를 조기 반환**한다 ⇒ 이 op 의 반환은 **감싼 값**이어야 한다.
                if (st.n < 1) return false;
                if (st.k[st.n-1] == K_INT) break;            // 평범한 값에 try = 항등
                if (st.k[st.n-1] != K_OPT) return false;
                st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
            case IRW_MAKE: {
                proven_size_t mk = (proven_size_t)in->a;
                if (mk >= ir->nmakes || mk > 200) return false;
                int sx = cbe_make_sidx(ir, in->a);
                // ★ RFC-0106 단계 3 — 슬라이스 필드를 든 레코드도 **만들 수 있다**.
                if (!cbe_rec_ok_f(ir, sx, true) && !cbe_rec_nest_ok(ir, sx) && !cbe_rec_slice_ok(ir, sx) && !cbe_rec_arr_ok(ir, sx)) return false;
                proven_size_t nf = ir->makes[mk].nfields;
                if (nf != ir->structs[sx].nf && !(ir->structs[sx].is_penum && cbe_penum_ok(ir, sx))) return false;   // 부분 초기화는 안 내린다(짐을 싣는 열거의 갈래 값만 — 다른 갈래 칸은 0)
                for (proven_size_t z = 0; z < nf; z++)
                    if (cbe_slot_by_name(ir, sx, ir->makes[mk].fields[z]) < 0) return false;
                if ((proven_size_t)st.n < nf) return false;
                // ★ 필드의 종류는 **슬롯의 것**과 맞아야 한다: 중첩은 K_REC+sidx, 부동은 K_FLT, 나머지는 K_INT.
                const bool zero_ = cbe_make_zero(ir, d, j, sx, nf);   // `spawn actor` — 칸마다 const 0
                if (zero_ && cbe_rec_arr_ok(ir, sx)) return false;   // ★ 배열 칸을 가진 액터 상태는 태그 경로에 둔다
                if (cbe_abox(ir, d, j, sx, nf)) {   // ★ 태그 쪽 레코드로 짓는다 — 그 자리만 든다(2026-11-01)
                    st.n -= (int)nf; st.o[st.n] = -1; st.ve[st.n] = (unsigned char)(kc_sx(sx) + 1); st.vn[st.n] = 0; st.fl[st.n] = 0;
                    st.k[st.n++] = K_AREF;
                    break;
                }
                for (proven_size_t q = 0; q < nf && !zero_; q++) {
                    int sl = cbe_slot_by_name(ir, sx, ir->makes[mk].fields[q]);
                    { const int ob_ = cbe_obox_sidx(ir, &ir->structs[sx].f[sl]);   // ★ 2026-11-01 — 소유 칸: 값 구조체 레코드를 받는다(태그 쪽으로 새로 짓는다)
                      if (ob_ >= 0) {
                          const kind_t hk_ = st.k[st.n - nf + q];
                          if (hk_ >= K_REC && hk_ < K_VIEW && cbe_struct_same(ir, hk_ - K_REC, ob_) && cbe_make_for_struct(ir, ob_) >= 0) continue;
                          low_bfmt(g_kc.sub, sizeof g_kc.sub, "field `{}` of `{}` owns a struct; the value is kind {}",
                                   low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                   low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size), proven_arg_cstr(kc_kname(hk_)));
                          return false;
                      } }
                    // ★★ 2026-11-01 — 액터를 가리키는 칸: 칸에서 읽은 것(K_AREF)이나, 제 자리를 가진 액터 상태 레코드를 받는다.
                    { const int as_ = cbe_aref_sidx(ir, &ir->structs[sx].f[sl]);
                      if (as_ >= 0) {
                          const kind_t hk_ = st.k[st.n - nf + q];
                          if (hk_ == K_AREF && st.ve[st.n - nf + q] == (unsigned char)(kc_sx(as_) + 1)) continue;
                          if (hk_ == (kind_t)(K_REC + kc_sx(as_))) {
                              if (st.fl[st.n - nf + q] & CBE_FL_NOID) {
                                  low_bfmt(g_kc.sub, sizeof g_kc.sub, "field `{}` of `{}` would hold an actor spawned in this op — the fast path has no tagged handle for it",
                                           low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                           low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size));
                                  return false; }
                              if (ir->structs[as_].nf > CBE_AID || as_ >= 64 || !g_kc.aid_need[as_]) return false;
                              continue;
                          }
                          low_bfmt(g_kc.sub, sizeof g_kc.sub, "field `{}` of `{}` holds an actor; the value is kind {}",
                                   low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                   low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size), proven_arg_cstr(kc_kname(hk_)));
                          return false;
                      } }
                    if (ir->structs[sx].f[sl].arrn) {   // ★ 2026-11-01 (W-20261101-1828) — 배열 칸: 그 바이트를 베낀다(길이는 방출이 잰다 — VM 과 같다)
                        if (st.k[st.n - nf + q] == K_SL || st.k[st.n - nf + q] == K_ROWS) continue;   // ★ 줄의 나열도(바이트 수를 방출이 잰다)
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "array field `{}` of `{}` wants a slice, the value is kind {}",
                                 low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                 low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size), proven_arg_cstr(kc_kname(st.k[st.n - nf + q])));
                        return false;
                    }
                    { const int no_ = cbe_f_nopt(ir, &ir->structs[sx].f[sl]);   // ★ 2026-11-03 (W-20261103-1143) — 마디를 가리키는 칸: option(그 마디의 뷰) · none
                      if (no_ >= 0) {
                          const int ai_ = st.n - (int)nf + (int)q;
                          if (st.k[ai_] == K_OPT && ((st.ve[ai_] == 0 && st.fl[ai_] == 0) || (st.fl[ai_] == 1 && st.ve[ai_] == (unsigned char)(kc_sx(no_) + 1)))) continue;
                          low_bfmt(g_kc.sub, sizeof g_kc.sub, "field `{}` of `{}` takes an option of a node built in allocator bytes",
                                   low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                   low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size));
                          return false;
                      } }
                    kind_t want = ir->structs[sx].f[sl].sidx >= 0
                                         ? (kind_t)(K_REC + kc_sx(ir->structs[sx].f[sl].sidx))
                                       : (ir->structs[sx].f[sl].boxed && ir->structs[sx].f[sl].elem) ? K_SL
                                       : ir->structs[sx].f[sl].flt ? K_FLT : K_INT;
                    if (st.k[st.n - nf + q] != want) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "field `{}` of `{}` wants kind {}, the value is kind {}",
                                 low_sv((const char *)ir->makes[mk].fields[q].ptr, (int)ir->makes[mk].fields[q].size),
                                 low_sv((const char *)ir->structs[sx].name.ptr, (int)ir->structs[sx].name.size), proven_arg_cstr(kc_kname(want)), proven_arg_cstr(kc_kname(st.k[st.n - nf + q])));
                        return false; }
                }
                st.n -= (int)nf;
                st.o[st.n] = -1; st.ve[st.n] = 0; st.vn[st.n] = 0;
                st.fl[st.n] = zero_ ? CBE_FL_NOID : 0;   // ★ 갓 띄운 액터 — 제 자리(태그 쪽 레코드)가 없다
                st.k[st.n++] = (kind_t)(K_REC + kc_sx(sx));
                break;
            }
            case IRW_FIELD: {
                if (st.n < 1) return false;
                kind_t fk = st.k[st.n-1];
                if (fk >= K_VIEW) {   // ★ 뷰 필드는 오프셋으로 읽는다 — 8필드 상한 없음
                    int sx = fk - K_VIEW;
                    int sl = cbe_view_slot(ir, sx, in->a);
                    if (sl < 0) return false;
                    // ★★★ 중첩 구조체 필드를 읽으면 **중첩 뷰**가 된다(오프셋만 더한다).
                    if (ir->structs[sx].f[sl].sidx >= 0) {
                        int isx = (int)ir->structs[sx].f[sl].sidx;
                        st.k[st.n-1] = (kind_t)(K_VIEW + kc_sx(isx)); st.o[st.n-1] = -1; break;
                    }
                    // ★★ 2026-10-31 (W-20261031-1118) — **그림자 배치의 슬라이스 칸**(주소 + 길이)을 읽는다 → 바이트 위의 슬라이스(K_SL).
                    //   번역 때 지은 메시지 표(`field idx MSGS. i . en .`)가 이 꼴이다. 전에는 이 칸도 정수로 보고 다음 `len` 에서 거절했다
                    //   (태그 경로로 갔다 — 틀린 값은 아니었다). 원소가 수인 칸만 연다(구조체 · 줄의 슬라이스 칸은 그대로 태그 경로).
                    {
                        const low_ir_sfield_t *F_ = &ir->structs[sx].f[sl];
                        if (ir->structs[sx].is_shadow && F_->bxs1) {   // ★ 2026-11-02 (W-20261102-0024 O4) — 마디의 주소 칸 → option(그 마디의 뷰)(VM 과 같다 · 0 = none)
                            if (F_->bxs1 - 1 >= 254 || K_VIEW + F_->bxs1 - 1 >= K_SVIEW) return false;
                            st.k[st.n-1] = K_OPT; st.ve[st.n-1] = (unsigned char)F_->bxs1; st.fl[st.n-1] = 1; st.vn[st.n-1] = 0; st.o[st.n-1] = -1;
                            break;
                        }
                        if (F_->bxself) return false;
                        if (F_->arrn) {   // ★ 2026-11-01 — 뷰의 배열 칸: 그 바이트를 보는 슬라이스(VM 의 vm_arr_view — 무복사)
                            if (!cbe_f_arr(F_)) return false;
                            st.k[st.n-1] = cbe_arr_k(F_); st.ve[st.n-1] = F_->arresz; st.vn[st.n-1] = (unsigned char)cbe_arr_rb(F_); st.fl[st.n-1] = cbe_arr_fl(F_); st.o[st.n-1] = -1;
                            break;
                        }
                        if (F_->slmeta) {
                            const unsigned ez_ = (unsigned)(F_->slmeta & 0xff);
                            if (!ir->structs[sx].is_shadow || (F_->slmeta & (IR_STRUCT_BIT | IR_ROW_BIT)) || !ez_ || ez_ > 8) return false;
                            if ((F_->slmeta & IR_FLT_BIT) && ez_ != 4 && ez_ != 8) return false;
                            st.k[st.n-1] = K_SL; st.ve[st.n-1] = (unsigned char)ez_; st.vn[st.n-1] = 0; st.o[st.n-1] = -1;
                            st.fl[st.n-1] = (F_->slmeta & IR_FLT_BIT) ? CBE_FL_FLT : ((F_->slmeta & IR_SGN_BIT) && ez_ < 8) ? CBE_FL_SGN : 0;
                            break;
                        }
                        if (F_->boxed) return false;
                    }
                    st.k[st.n-1] = ir->structs[sx].f[sl].flt ? K_FLT : K_INT;   // ★ 부동 필드 → f64
                    st.o[st.n-1] = -1; break;
                }
                int sx = (fk >= K_REC) ? (int)(fk - K_REC) : -1;
                if (sx < 0) return false;
                int rsl = cbe_rec_slot(ir, sx, in->a);
                if (rsl < 0) return false;
                { const int ob_ = cbe_obox_sidx(ir, &ir->structs[sx].f[rsl]);   // ★ 2026-11-01 — 소유한 값 구조체 칸: 베낀 레코드
                  if (ob_ >= 0) {
                      if (st.o[st.n-1] >= CBE_LOCMAX) return false;
                      st.k[st.n-1] = (kind_t)(K_REC + kc_sx(ob_)); st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1;
                      break;
                  } }
                { const int no_ = cbe_f_nopt(ir, &ir->structs[sx].f[rsl]);   // ★ 2026-11-03 — 마디를 가리키는 칸: 주소 → option(마디의 뷰)
                  if (no_ >= 0) {
                      st.k[st.n-1] = K_OPT; st.ve[st.n-1] = (unsigned char)(kc_sx(no_) + 1); st.fl[st.n-1] = 1; st.vn[st.n-1] = 0; st.o[st.n-1] = -1;
                      break;
                  } }
                { const int as_ = cbe_aref_sidx(ir, &ir->structs[sx].f[rsl]);   // ★ 2026-11-01 — 액터를 가리키는 칸
                  if (as_ >= 0) {
                      if (st.o[st.n-1] >= CBE_LOCMAX) return false;
                      st.k[st.n-1] = K_AREF; st.ve[st.n-1] = (unsigned char)(kc_sx(as_) + 1); st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1;
                      break;
                  } }
                // ★★★ **슬라이스 필드를 읽는다** (RFC-0106 단계 1). 그 값은 바이트 버퍼가
                //   아니라 **평행 칸**에 산다 ⇒ 어느 **파라미터**의 레코드인지 알아야 한다.
                //   모르면(지역에서 만든 레코드 등) 내리지 않는다 — 단계 3 의 몫이다.
                if (ir->structs[sx].f[rsl].arrn) {   // ★ 2026-11-01 (W-20261101-1828) — 배열 칸: 그 지역 레코드의 바이트를 보는 슬라이스
                    // 지역에 든 레코드만 — 스택 임시(`rsb`)의 바이트는 다음 푸시가 덮는다. 구획은 검사층이 블록 밖으로 못 나가게 한다(E-LIT-ESCAPE).
                    if (!cbe_f_arr(&ir->structs[sx].f[rsl]) || st.o[st.n-1] < 0 || st.o[st.n-1] >= CBE_LOCMAX) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "an array field read from a record that no local holds"); return false; }
                    st.k[st.n-1] = cbe_arr_k(&ir->structs[sx].f[rsl]); st.ve[st.n-1] = ir->structs[sx].f[rsl].arresz;
                    st.vn[st.n-1] = (unsigned char)cbe_arr_rb(&ir->structs[sx].f[rsl]);
                    st.fl[st.n-1] = cbe_arr_fl(&ir->structs[sx].f[rsl]); st.o[st.n-1] = -1;
                    break;
                }
                if (ir->structs[sx].f[rsl].boxed) {
                    if (!ir->structs[sx].f[rsl].elem) return false;
                    // ★ 출신이 지역이면 `rlocsl`, 방금 만든 것(-1)이면 `rssl` 에서 읽는다(단계 3).
                    if (st.o[st.n-1] >= CBE_LOCMAX) return false;
                    st.k[st.n-1] = K_SL;
                    st.ve[st.n-1] = ir->structs[sx].f[rsl].elem;
                    st.vn[st.n-1] = 0; st.fl[st.n-1] = cbe_sf_fl(&ir->structs[sx].f[rsl]); st.o[st.n-1] = -1;
                    break;
                }
                st.k[st.n-1] = ir->structs[sx].f[rsl].sidx >= 0
                               ? (kind_t)(K_REC + kc_sx(ir->structs[sx].f[rsl].sidx))   // ★ 중첩 레코드 필드
                             : ir->structs[sx].f[rsl].flt ? K_FLT : K_INT;              // ★ 부동 필드 → f64
                st.o[st.n-1] = -1; break;
            }
            case IRW_FSTORE: {
                if (st.n < 2) return false;
                // ★★★★★ RFC-0106 단계 4 — **슬라이스 필드에 슬라이스를 쓴다.**
                //   값이 슬라이스이고 슬롯이 슬라이스 필드면 평행 칸에 담는다.
                //   ★★★★★ **여기를 열어 보았고 스윕이 되돌리게 했다** (2026-08-30, WO-0158).
                //   슬라이스 필드에 쓰면 태그 경로 999(-73)까지 내려갔지만 스윕이
                //   **`len needs a slice`** 로 답했다: 평행 칸에 담은 슬라이스가 **경계로
                //   되나갈 때** 아직 태그 값으로 복원되지 않는 자리가 있다(레코드가 그
                //   함수를 넘어 흐를 때). ⇒ §4 규율대로 닫아 둔다.
                //   ☞ *쓰기는 읽기의 거울이 아니다 — 쓴 값은 **그 함수를 넘어 살아야** 하고,
                //     그때 필요한 것은 칸이 아니라 **경계에서의 복원**이다.*
                // ★★★★★ **쓰기는 아직 닫혀 있다** (2026-08-30, WO-0159).
                //   반환 경계의 복원(`cbe_emit_rec_recon`)을 실은 뒤 다시 열어 봤지만
                //   스윕이 여전히 **`len needs a slice`** 로 답했다. 즉 나가는 길이
                //   **반환만이 아니다** — 쓴 레코드는 `mut` 파라미터의 되쓰기로도,
                //   호출 인자로도 나간다. 그 세 자리가 **같은 복원**을 공유해야 한다.
                //   ⇒ §4 규율대로 닫아 둔다. 열면 태그 경로 1072 → **999**(-73).
                //   ☞ *나가는 길이 셋이면 복원도 셋이다. 하나만 놓으면 나머지 둘에서 샌다.*
                //   ★★★★★ **세 번째 나가는 길이 남았다** (2026-08-30, WO-0160).
                //   반환 복원(WO-0159)과 **호출 인자**(이 커밋)를 이은 뒤 다시 열어 봤지만
                //   스윕이 `vm_allocbytes.low:borrowed` 에서 **`len needs a slice`** 를 냈다 —
                //   **actor 상태**에 쓴 슬라이스가 그 핸들러를 넘어 나갈 때 복원이 없다.
                //   ⇒ §4 규율대로 닫아 둔다. 열면 태그 경로 1072 → **999**(-73).
                //   ☞ *나가는 길을 하나씩 이으면, 남은 길이 **정확히 하나씩** 드러난다 —
                //     그것이 이 되돌림들이 낭비가 아닌 까닭이다.*
                // ★★★★★ **네 번째로 연다** (2026-08-31, WO-0162) — 나가는 세 길을 다 이었다.
                //   이미터는 진작 준비돼 있었다(`rlocsl[..][..] = ss[--ssp]`). 거절한 것은
                //   **종류 시뮬레이터**뿐이다 — 자격과 방출이 갈리면 진단이 엉뚱한 데를 가리킨다.
                if (st.k[st.n-1] == K_ROWS) {   // ★ 2026-11-02 (W-20261102-0024) — 줄의 나열을 배열 안의 배열 칸에 통째로 쓴다(바이트 수가 같아야 — 방출이 잰다)
                    if (st.k[st.n-2] >= K_REC && st.k[st.n-2] < K_VIEW) {
                        const int sxr_ = st.k[st.n-2] - K_REC, slr_ = cbe_rec_slot(ir, sxr_, in->a);
                        if (slr_ >= 0 && ir->structs[sxr_].f[slr_].arrn && cbe_f_arr(&ir->structs[sxr_].f[slr_]) && st.o[st.n-2] >= 0) { st.n -= 2; break; }
                    } else if (st.k[st.n-2] >= K_VIEW && st.k[st.n-2] < K_SVIEW) {
                        const int vsr_ = st.k[st.n-2] - K_VIEW, slr_ = cbe_view_slot(ir, vsr_, in->a);
                        if (slr_ >= 0 && ir->structs[vsr_].f[slr_].arrn && cbe_f_arr(&ir->structs[vsr_].f[slr_])) { st.n -= 2; break; }
                    }
                    return false;
                }
                if (st.k[st.n-1] == K_SL && st.k[st.n-2] >= K_REC && st.k[st.n-2] < K_VIEW) {
                    int sxw_ = st.k[st.n-2] - K_REC;
                    int slw_ = cbe_rec_slot(ir, sxw_, in->a);
                    if (slw_ < 0) return false;
                    if (ir->structs[sxw_].f[slw_].arrn) {   // ★ 2026-11-01 — 배열 칸에 쓰기: 제자리에 베낀다(지역에 든 레코드만)
                        if (!cbe_f_arr(&ir->structs[sxw_].f[slw_]) || st.o[st.n-2] < 0) return false;
                        st.n -= 2; break;
                    }
                    // ★ 슬라이스 필드여야 하고, **원소 폭을 알아야** 한다(모르면 되돌릴 수 없다).
                    if (!ir->structs[sxw_].f[slw_].boxed || !ir->structs[sxw_].f[slw_].elem) return false;
                    // ★ 어느 **지역**인지 알아야 `rlocsl` 에 쓴다 — 이미터가 그 번호를 쓴다.
                    if (st.o[st.n-2] < 0) return false;
                    st.n -= 2; break;
                }
                // ★ 2026-11-01 — 그림자 뷰의 슬라이스 칸에 슬라이스를 쓴다: (주소, 길이) 두 낱말(VM 과 같다 — 길이는 원소 수)
                if (st.k[st.n-1] == K_SL && st.k[st.n-2] >= K_VIEW && st.k[st.n-2] < K_SVIEW) {
                    const int vsx_ = st.k[st.n-2] - K_VIEW;
                    const int vsl_ = cbe_view_slot(ir, vsx_, in->a);
                    if (vsl_ >= 0 && cbe_f_arr(&ir->structs[vsx_].f[vsl_])) { st.n -= 2; break; }   // ★ 뷰의 배열 칸에 쓰기 — 제자리에 베낀다
                    if (vsl_ < 0 || !ir->structs[vsx_].is_shadow || !ir->structs[vsx_].f[vsl_].slmeta) return false;
                    const unsigned ez_ = (unsigned)(ir->structs[vsx_].f[vsl_].slmeta & 0xff);
                    if ((st.ve[st.n-1] ? st.ve[st.n-1] : 1) != ez_) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a slice of element width {} into a slice field of width {}", PROVEN_ARG((unsigned)(st.ve[st.n-1])), PROVEN_ARG((unsigned)(ez_))); return false; }
                    st.n -= 2; break;
                }
                // ★ 2026-11-02 (W-20261102-0024 O4) — 마디의 주소 칸에 option(마디의 뷰) · none 을 쓴다(주소 한 칸 · none = 0 — VM 과 같다)
                if (st.k[st.n-1] == K_OPT && st.k[st.n-2] >= K_VIEW && st.k[st.n-2] < K_SVIEW) {
                    const int vsx_ = st.k[st.n-2] - K_VIEW, vsl_ = cbe_view_slot(ir, vsx_, in->a);
                    if (vsl_ < 0 || !ir->structs[vsx_].is_shadow || !ir->structs[vsx_].f[vsl_].bxs1) return false;
                    const bool none_ = st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0, node_ = st.fl[st.n-1] == 1 && st.ve[st.n-1] == ir->structs[vsx_].f[vsl_].bxs1;
                    if (!none_ && !node_) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a node field takes an option of a node built in allocator bytes"); return false; }
                    st.n -= 2; break;
                }
                // ★ 2026-11-03 (W-20261103-1143) — 레코드의 «마디를 가리키는 칸»에 option(마디의 뷰) · none 을 쓴다(지역에 든 레코드 — 바이트 자리에 주소)
                if (st.k[st.n-1] == K_OPT && st.k[st.n-2] >= K_REC && st.k[st.n-2] < K_VIEW) {
                    const int sxn_ = st.k[st.n-2] - K_REC, sln_ = cbe_rec_slot(ir, sxn_, in->a);
                    const int no_ = sln_ >= 0 ? cbe_f_nopt(ir, &ir->structs[sxn_].f[sln_]) : -1;
                    if (no_ < 0 || st.o[st.n-2] < 0) return false;
                    const bool none_ = st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0, node_ = st.fl[st.n-1] == 1 && st.ve[st.n-1] == (unsigned char)(kc_sx(no_) + 1);
                    if (!none_ && !node_) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a node field takes an option of a node built in allocator bytes"); return false; }
                    st.n -= 2; break;
                }
                if (st.k[st.n-1] != K_INT) return false;
                kind_t fk = st.k[st.n-2];
                if (fk >= K_VIEW) {
                    // ★ 뷰에 쓰는 것은 **바이트 버퍼에 쓰는 것**이다 — 별칭이 없다(포인터가 곧
                    //   그 자리다). 그래서 출신을 안 따져도 된다.
                    int vsl = cbe_view_slot(ir, fk - K_VIEW, in->a);
                    if (vsl < 0) return false;
                    if (ir->structs[fk - K_VIEW].f[vsl].sidx >= 0) return false;  // 중첩 필드에 정수 쓰기는 안 낸다
                    if (ir->structs[fk - K_VIEW].f[vsl].flt) return false;       // ★ 부동 칸에 쓰기 — 방출은 정수 스택에서 꺼낸다(안 낸다 · 2026-10-31)
                    st.n -= 2; break;
                }
                if (fk < K_REC) return false;
                if (cbe_rec_slot(ir, fk - K_REC, in->a) < 0) return false;
                if (ir->structs[fk - K_REC].f[cbe_rec_slot(ir, fk - K_REC, in->a)].arrn) return false;   // 배열 칸에 수는 안 쓴다
                // ★ 어느 **지역**의 레코드인지 알아야 한다 — 거기에 직접 쓴다.
                if (st.o[st.n-2] < 0) return false;
                st.n -= 2; break;
            }
            case IRW_PANIC:  st.n = 0; live = false; break;   // ★ 2026-11-01 — `panic` 은 돌아오지 않는다: 뒤의 `drop` 은 도달 불가(방출도 같다)
            case IRW_CAST:
                if (st.n < 1) return false;
                if ((in->a & 0xff) == 0) {   // → f64 · f32(IR_CAST_F32)
                    if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                    st.k[st.n-1] = K_FLT;
                } else if (in->a & 0x40000) {   // narrow_try → option
                    if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                    st.k[st.n-1] = K_OPT; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0;   // ★ 수를 싼 option — 자리에 남은 옛 표식을 지운다(2026-11-01)
                } else {            // → 정수 폭
                    if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                    st.k[st.n-1] = K_INT;
                }
                st.o[st.n-1] = -1; break;
            case IRW_INDEX:
                if (st.n < 2 || st.k[st.n-1] != K_INT) return false;
                if (st.k[st.n-2] == K_ROWS) {   // 줄 하나 — 그 줄을 보는 슬라이스(원소 폭 · 표식은 그대로)
                    const unsigned sub_ = CBE_FL_RSUB(st.fl[st.n-2]);
                    if (sub_) {   // ★ 2026-11-02 — 줄이 다시 줄의 나열이다: 아래 줄의 나열(K_ROWS · 그 줄 꼴)
                        if (sub_ >= ir->nrowsh || !ir->rowsh_rb[sub_] || ir->rowsh_rb[sub_] > 255 || ir->rowsh_sub[sub_] > 63) return false;
                        st.n--; st.vn[st.n-1] = (unsigned char)ir->rowsh_rb[sub_];
                        st.fl[st.n-1] = (unsigned char)((st.fl[st.n-1] & CBE_FL_MARK) | (ir->rowsh_sub[sub_] << 2)); st.o[st.n-1] = -1;
                        break;
                    }
                    st.n--; st.k[st.n-1] = K_SL; st.vn[st.n-1] = 0; st.o[st.n-1] = -1;
                    break;
                }
                if (st.k[st.n-2] >= K_SVIEW) {
                    // ★★★ 구조체 배열의 원소는 **구조체 뷰**다(무복사) — sidx 를 물려준다.
                    int sx = st.k[st.n-2] - K_SVIEW;
                    st.n--; st.k[st.n-1] = (kind_t)(K_VIEW + kc_sx(sx)); st.o[st.n-1] = -1;
                    break;
                }
                if (st.k[st.n-2] != K_SL) return false;
                // ★ float 원소 슬라이스(view_array f32/f64) → 결과는 **부동 스칼라**(K_FLT·fs 스택).
                //   이미터가 fs 로 내니 시뮬레이터도 K_FLT 로 봐야 자격/kind 가 일치(안 그러면 VM≠native).
                if (st.fl[st.n-2] == CBE_FL_FLT) { st.n--; st.k[st.n-1] = K_FLT; st.fl[st.n-1] = 0; st.ve[st.n-1] = 0; break; }
                st.n--; st.k[st.n-1] = K_INT; st.fl[st.n-1] = 0; st.ve[st.n-1] = 0; break;
            case IRW_ISTORE:
                             // ★ 2026-11-01 (W-20261101-1150) — 부동 원소 슬라이스에 부동 값을 쓴다(지역 나열 · `map` 의 결과 칸).
                             if (st.n >= 3 && st.k[st.n-3] == K_SL && st.k[st.n-2] == K_INT && st.k[st.n-1] == K_FLT &&
                                 st.fl[st.n-3] == CBE_FL_FLT && (st.ve[st.n-3] == 4 || st.ve[st.n-3] == 8)) { st.n -= 3; break; }
                             // ★ 2026-11-01 — 구조체 배열의 한 칸에 같은 구조체 값(레코드 · 뷰)을 쓴다: 그 바이트를 베낀다(배치가 같다).
                             if (st.n >= 3 && st.k[st.n-3] >= K_SVIEW && st.k[st.n-2] == K_INT) {
                                 const int ex_ = st.k[st.n-3] - K_SVIEW;
                                 const kind_t vk_ = st.k[st.n-1];
                                 if (!ir->structs[ex_].is_shadow && cbe_rec_ok(ir, ex_) &&
                                     (vk_ == (kind_t)(K_REC + kc_sx(ex_)) || vk_ == (kind_t)(K_VIEW + kc_sx(ex_)))) { st.n -= 3; break; }
                             }
                             if (st.n < 3 || st.k[st.n-3] != K_SL ||
                                 st.k[st.n-2] != K_INT || st.k[st.n-1] != K_INT) return false;
                             st.n -= 3; break;
            case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV:
                if (st.n >= 2 && st.k[st.n-1] == K_VEC && st.k[st.n-2] == K_VEC) {
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2]) return false;
                    if (st.fl[st.n-1] != st.fl[st.n-2]) return false;   // 부동성도 같아야
                    st.n--; st.o[st.n-1] = -1; break;   // 레인별 연산 — 벡터가 남는다(부동성 유지)
                }
                // ★ `add <bitset> <k>` 는 **비트를 세운다** — 그 비트셋의 **출신 지역**에 쓴다.
                if (in->w == IRW_ADD && st.n >= 2 && st.k[st.n-2] == K_BSET) {
                    if (st.k[st.n-1] != K_INT) return false;
                    if (st.o[st.n-2] < 0) return false;   // 어느 지역인지 모르면 안 내린다
                    st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; break;
                }
                // ★ **두 종류가 다 있다.** 정수면 정수, f64 면 f64 — 섞이면 안 내린다.
                if (st.n < 2 || st.k[st.n-1] != st.k[st.n-2]) return false;
                if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                // ★ chk_*(0x40000) 는 오버플로를 **값으로**(none) — option 을 남긴다.
                if ((in->w != IRW_DIV) && (in->a & 0x40000) && st.k[st.n-1] == K_INT) {
                    st.n--; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1;
                    st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0;   // ★ 수를 싼 option — 옛 표식(레코드를 쌌다는 ve)을 물려받지 않는다(2026-11-01)
                    break;
                }
                st.n--; break;
            case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
                if (st.n < 2 || st.k[st.n-1] != st.k[st.n-2]) return false;
                if (st.k[st.n-1] == K_VEC) {
                    // ★ 벡터의 비교는 **마스크**를 낸다.
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2]) return false;
                    if (st.fl[st.n-1] != st.fl[st.n-2]) return false;   // ★ 2026-11-01 — 부동 · 부호가 같아야(방출이 그 표식으로 레인을 읽는다)
                    unsigned char ln = st.vn[st.n-1];
                    st.n--; st.k[st.n-1] = K_MASK; st.vn[st.n-1] = ln; st.o[st.n-1] = -1;
                    break;
                }
                if (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT) return false;
                st.n--; st.k[st.n-1] = K_INT; break;   // 비교의 결과는 **정수**다
            case IRW_MOD:
                // ★ 2026-11-03 (W-20261103-2113) — 정수 레인의 `mod` 는 레인마다 스칼라 `mod`(나누는 수의 부호 · 0 레인은 멈춘다 — lw_vmod1, VM 과 같다)
                if (st.n >= 2 && st.k[st.n-1] == K_VEC && st.k[st.n-2] == K_VEC) {
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2] || st.fl[st.n-1] != st.fl[st.n-2]) return false;
                    if (st.fl[st.n-1] == CBE_FL_FLT) return false;   // 부동 레인의 `mod` 는 검사가 거절한다(E-TYPE-KIND)
                    st.n--; st.o[st.n-1] = -1; break;
                }
                /* fall through */
            case IRW_AND: case IRW_OR:
                if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT) return false;
                st.n--; break;
            case IRW_NEG:
                if (st.n >= 1 && st.k[st.n-1] == K_VEC) { st.o[st.n-1] = -1; break; }   // ★ 2026-11-03 — 레인마다(정수는 감는다 · RFC-0040 D8)
                if (st.n < 1 || (st.k[st.n-1] != K_INT && st.k[st.n-1] != K_FLT)) return false;
                break;
            case IRW_NOT:
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                break;
            case IRW_SELECT:
                if (st.n < 3) return false;
                a1 = st.k[st.n-1]; a2 = st.k[st.n-2]; a3 = st.k[st.n-3];
                if (a3 == K_MASK && a1 == K_VEC && a2 == K_VEC) {
                    if (st.vn[st.n-1] != st.vn[st.n-2] || st.vn[st.n-3] != st.vn[st.n-1]) return false;
                    if (st.fl[st.n-1] != st.fl[st.n-2] || st.ve[st.n-1] != st.ve[st.n-2]) return false;
                    unsigned char ln = st.vn[st.n-1], ez = st.ve[st.n-1], vfl_ = st.fl[st.n-1];
                    st.n -= 2; st.k[st.n-1] = K_VEC; st.vn[st.n-1] = ln; st.ve[st.n-1] = ez;
                    st.fl[st.n-1] = vfl_;   // ★ 2026-11-01 — 벡터의 표식(부동 · 부호)을 낸다 — 전에는 마스크 자리의 것(0)이 남았다
                    st.o[st.n-1] = -1;
                    break;
                }
                if (a3 != K_INT || a1 != a2 || a1 == K_W128) return false;   // ★ W-20261105-2304 — 128 비트 고르기는 방출이 모른다
                st.n -= 2; st.k[st.n-1] = a1; break;
            case IRW_SWITCH: {   // ★ MM9-B2 빠른 경로 — 값(K_INT) 을 pop 하고, 뒤따르는 N+1 개 테이블 BR
                //   각각에 팝된 상태를 전파한다(SWITCH 는 그 BR 로 계산 점프한다). 그러면 각 BR·본문이
                //   올바른 종류 스택을 갖는다. 이로써 점프 테이블 def 도 **빠른(typed) 경로**에 남는다.
                if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                st.n--;
                proven_i64 nsw = in->a;
                for (proven_i64 c = 0; c <= nsw && (proven_size_t)(j + 1 + c) < d->ncode; c++)
                    if (!at[j + 1 + c].set) at[j + 1 + c] = st;
                live = false;
                break;
            }
            case IRW_BRZ:
            case IRW_BR: {
                if (in->w == IRW_BRZ) {
                    if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                    st.n--;
                } else live = false;   // 무조건 분기 뒤는 죽어 있다
                proven_i64 t = in->a;
                if (t < 0 || (proven_size_t)t >= d->ncode) return false;
                if (at[t].set) { if (at[t].n != st.n) return false;
                                 for (int q = 0; q < st.n; q++) if (at[t].k[q] != st.k[q]) return false; }
                else { at[t] = st; }
                break;
            }
            case IRW_RET: {
                kind_t rk = st.n ? st.k[st.n-1] : K_INT;
                if (rk == K_INT && cbe_out_w128(d)) rk = K_W128;   // ★ W-20261105-2304 — 128 비트를 돌려주는 op 의 수 상수(위 절반 0 — VM 과 같다)
                // ★ 2026-11-01 — 갓 띄운 액터(제 자리 없음)를 돌려주면 부른 쪽이 그것을 칸에 담을 수 없다 — 담는 유닛이면 거절한다.
                if (st.n && rk >= K_REC && rk < K_VIEW && (st.fl[st.n-1] & CBE_FL_NOID) && rk - K_REC < 64 && g_kc.aid_need[rk - K_REC]) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "returns an actor spawned in this op (the caller could not keep it in a container)"); return false; }
                // ★ option 이 레코드를 감쌌으면 그 표식을 반환에 기록한다(어댑터가 LWV_OK 로 되돌린다).
                // ★ 2026-11-01 (W-20261101-1828) — 구조체 뷰를 싼 option(fl=1 — `some <뷰>` · `try.view`)은 돌려주지 않는다: 반환 표식(g_kc.retopt)은
                //   레코드만 말한다 — 받는 쪽이 그것을 레코드로 벗겨 `cr_.r` 을 읽었다(vm_vecgen 의 `at` — VM 42 · 네이티브 8).
                if (rk == K_OPT && st.n && st.ve[st.n-1] && st.fl[st.n-1]) {
                    const int vs_ = (int)st.ve[st.n-1] - 1;
                    if (st.fl[st.n-1] == 1 && vs_ >= 0 && (proven_size_t)vs_ < ir->nstructs && ir->structs[vs_].is_shadow && K_VIEW + vs_ < K_SVIEW &&
                        (!g_kc.ret_optnode || g_kc.ret_optnode == st.ve[st.n-1]) && !g_kc.ret_optrec) {
                        g_kc.ret_optnode = st.ve[st.n-1];   // ★ 2026-11-03 — 마디의 뷰를 싼 option: 받는 쪽은 그 표식(g_kc.retnode)으로 안다
                        st.ve[st.n-1] = 0;               //   아래 g_kc.ret_optrec 에 레코드로 적히지 않게
                    } else {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "returns an option of a struct view (the caller would unwrap it as a record)"); return false; }
                }
                if (rk == K_OPT && st.n && st.ve[st.n-1]) { if (g_kc.ret_optnode) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "two `return`s wrap different kinds in an option"); return false; } g_kc.ret_optrec = st.ve[st.n-1]; }
                // ★ 슬라이스를 **돌려줄 수 있다** — 다만 그 뜻(원소 수 vs 바이트)이 흔들리면 안 되므로
                //   바이트 슬라이스 def 에서만. 구조체·뷰 반환은 아직 안 내린다.
                if (rk == K_ROWS && st.n) {   // ★ 2026-11-01 — 줄의 나열을 돌려준다(배열 답의 결과 자리): 원소 폭 · 줄 바이트 · 표식
                    if (!g_kc.ret_veset) { g_kc.ret_ve = st.ve[st.n-1]; g_kc.ret_fl = st.fl[st.n-1]; g_kc.ret_rb = st.vn[st.n-1]; g_kc.ret_veset = true; }
                    else if (g_kc.ret_ve != st.ve[st.n-1] || g_kc.ret_fl != st.fl[st.n-1] || g_kc.ret_rb != st.vn[st.n-1]) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "two `return`s give rows of different shapes"); return false; }
                }
                if ((rk == K_SL || rk == K_OPTSL) && st.n) {   // 폭 · 표식을 적는다 — 반환이 여럿이면 같아야 한다(K_OPTSL 의 폭은 vn)
                    const unsigned char ve_ = rk == K_OPTSL ? (st.vn[st.n-1] ? st.vn[st.n-1] : 1) : (st.ve[st.n-1] ? st.ve[st.n-1] : 1), fl_ = st.fl[st.n-1];
                    if (!g_kc.ret_veset) { g_kc.ret_ve = ve_; g_kc.ret_fl = fl_; g_kc.ret_veset = true; }
                    else if (g_kc.ret_ve != ve_ || g_kc.ret_fl != fl_) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "two `return`s give slices of different element widths"); return false; }
                }
                // ★★★ **반환하는 슬라이스가 타입 슬라이스(원소폭>1)면 빠른 경로 밖으로.** cbe_def_esz 는
                //   **파라미터** 폭만 본다 — `mk4 input b (slice u8) . output slice u32 . do return
                //   view_array u32 b .` 은 param 이 바이트라 esz=1 로 통과했지만, **반환은 u32 슬라이스**
                //   (view_array 가 st.ve=4 로 표시)다. 그러면 호출부가 결과 슬롯을 ve=1(바이트)로 물려
                //   `index (mk4 c) i` 가 stride 1 로 읽어 VM(원소 i)≠native(바이트 i) 발산했다.
                //   실제 반환 슬라이스의 추적된 원소폭으로 판정한다 → 태그 경로로(부호형 i32 가 이미
                //   그렇게 옳게 도는 것과 같은 자리). 바이트 슬라이스 반환(ve=1)은 그대로 빠른 경로.

                // ★ `slice i8` 을 돌려주면 받는 쪽 슬롯이 부호 표식(fl=2)을 모른다 — 태그 경로로(2026-10-04).

                // ★★★ **구조체 뷰를 돌려줄 수 있다** — 뷰는 (포인터,길이)라 lw_r.s 에 담기고,
                //   받는 쪽은 **오프셋으로 읽는다**(원소 수 vs 바이트 갈림이 없다). K_SVIEW(구조체
                //   슬라이스)는 아직 — 그건 byte-carry 가 걸린다.
                if (rk >= K_VIEW && rk < K_SVIEW) {
                    if (*retk != K_NONE && *retk != rk) return false;
                    *retk = rk; st.n = 0; live = false; break;
                }
                // ★★★ **구조체 슬라이스(K_SVIEW)도 돌려줄 수 있다** — (포인터, 원소 수)로 담고
                //   sidx 는 r_.v 로. 받는 쪽은 len/index 를 원소 수로 본다(어댑터가 stride 로 복원).
                if (rk >= K_SVIEW) {
                    if (*retk != K_NONE && *retk != rk) return false;
                    *retk = rk; st.n = 0; live = false; break;
                }
                // ★ WO-0222 — option(슬라이스)를 돌려주는 op 은 `return none .` 도 적는다: none(안쪽 표식 없는 K_OPT)은 같은 종류다.
                if (rk == K_OPT && st.n && st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0 && *retk == K_OPTSL) rk = K_OPTSL;
                if (rk == K_OPTSL && *retk == K_OPT && g_kc.ret_optrec == 0) *retk = K_OPTSL;
                // ★ 겹 option 을 돌려주는 op 은 `return error e .` · `return none .` 도 적는다(안이 빈 바깥 값 — 표식 없는 K_OPT).
                if (rk == K_OPT && st.n && st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0 && *retk == K_OPT2) rk = K_OPT2;
                if (rk == K_OPT2 && *retk == K_OPT && g_kc.ret_optrec == 0) *retk = K_OPT2;
                if (rk != K_INT && rk != K_OPT && rk != K_OPTSL && rk != K_OPT2 && rk != K_FLT && rk != K_W128 && rk != K_SL && rk != K_ROWS && rk < K_REC) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "returns a kind the fast path has no shape for ({})", proven_arg_cstr(kc_kname(rk))); return false; }
                if (rk >= K_VIEW) return false;
                // ★ RFC-0106 단계 4 — 슬라이스 필드를 든 레코드도 **돌려줄 수 있다**
                //   (경계 복원이 `cbe_emit_rec_recon` 에 실렸다).
                // ★ 2026-11-01 (W-20261101-1828) — 배열 칸 레코드를 매개변수로 받는 op 은 수 · 수 레코드만 돌려준다(칸 슬라이스가 부른 쪽의 임시를 넘어 살 수 있다)
                if (cbe_def_arrpar(ir, d) && rk != K_INT && rk != K_FLT && rk != K_W128 && !(rk >= K_REC && rk < K_VIEW && !cbe_struct_has_sl(ir, rk - K_REC)) &&
                    !(rk >= K_REC && rk < K_VIEW && cbe_rec_arr_ok(ir, rk - K_REC))) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "takes a struct with array fields and returns kind {} (a field slice could outlive the caller's record)", proven_arg_cstr(kc_kname(rk))); return false; }
                if (rk >= K_REC && cbe_make_for_struct(ir, rk - K_REC) < 0 && !cbe_penum_ok(ir, rk - K_REC)) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "returns a RECORD with no `lit` site to rebuild it at the boundary"); return false; }
                if (*retk != K_NONE && *retk != rk) {
                    low_bfmt(g_kc.sub, sizeof g_kc.sub, "two `return`s give different kinds ({} and {})", proven_arg_cstr(kc_kname(*retk)), proven_arg_cstr(kc_kname(rk))); return false; } // 두 종류를 섞어 돌려주면 **안 내린다**
                *retk = rk;
                st.n = 0; live = false; break;
            }
            case IRW_CALL: {
                proven_size_t c = IR_CALL_IDX(in->a);
                if (c >= ir->ndefs) return false;
                const low_ir_def_t *ce = &ir->defs[c];
                if (sc && !sc[c]) return false;   // ★ 방출 단계에서는 sc 가 없다(이미 통과가 보장됐다)
                // ★ 슬라이스를 넘기려면 **원소 폭이 같아야** 한다 — 우리 lw_sl 의 `n` 은
                //   **원소 수**이고, 그 뜻은 폭에 달려 있다. 다르면 넘기지 않는다.
                for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++)
                    if ((ce->param_slice >> q) & 1u) {
                        kind_t have_k = st.k[st.n - ce->nparams + q];
                        if (ce->param_selem[q]) {
                            // ★ 구조체 슬라이스 파라미터 — 원소 폭이 아니라 **sidx** 가 맞아야 한다.
                            if (have_k != (kind_t)(K_SVIEW + kc_sx(ce->param_selem[q] - 1))) {
                                low_bfmt(g_kc.sub, sizeof g_kc.sub, "struct-slice argument {} has the wrong element type", PROVEN_ARG((int)((int)q)));
                                return false;
                            }
                            continue;
                        }
                        if (ce->param_rowb[q] && !g_kc.no_elemsl) {   // ★ 2026-11-01 — 줄의 나열: 같은 줄 모양이어야 한다
                            const int ai_ = st.n - (int)ce->nparams + (int)q;
                            if (have_k != K_ROWS || st.ve[ai_] != ce->param_rowe[q] || st.vn[ai_] != ce->param_rowb[q] || st.fl[ai_] != (unsigned char)(ce->param_rowfl[q] | (ce->param_rowsub[q] << 2))) {
                                low_bfmt(g_kc.sub, sizeof g_kc.sub, "row-slice argument {} has a different row shape", PROVEN_ARG((int)((int)q))); return false; }
                            continue;
                        }
                        unsigned char want_e = (unsigned char)cbe_pslice_w(ce, q);   // ★ i64(164) 도 8 · f32/f64 는 param_esz — 폭 규칙은 한 자리
                        if (!want_e || st.ve[st.n - ce->nparams + q] != want_e) {
                            low_bfmt(g_kc.sub, sizeof g_kc.sub, "slice widths differ (arg {}: {}, wants {})", PROVEN_ARG((int)((int)q)),
                                     PROVEN_ARG((unsigned)(st.ve[st.n - ce->nparams + q])), PROVEN_ARG((unsigned)(want_e)));
                            return false;
                        }
                    }
                // ★★★ **구조체를 호출로 넘긴다.** 이걸 막아 뒀더니 `lum(q)` 하나가
                //   **사슬 전체**를 느린 경로로 끌어내렸다 — 그리고 그것이 **현실의 모양**이다
                //   (구조체를 만들어 함수에 넘긴다). 막는 것 하나가 이득 전부를 지운다.
                // ★★★ **피호출자가 구조체 파라미터를 바꾼다면**(액터 핸들러가 그 모양이다),
                //   그 쓰기는 **호출자에게 보여야** 한다 ⇒ 레코드의 **집**을 알아야 하고,
                //   호출 뒤에 그 집에 **되쓴다**. 집이 없으면(즉석 make) 아무도 못 보므로 무해하다.
                if (cbe_pmut(ce))
                    for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++) {
                        if (!((ce->param_struct >> q) & 1u)) continue;
                        // ★ 뷰는 **집이 바이트**다 — 지역 슬롯이 없어도 되쓸 곳이 있다.
                        if (st.k[st.n - ce->nparams + q] >= K_VIEW
                            && st.k[st.n - ce->nparams + q] < K_SVIEW) continue;
                        if (st.k[st.n - ce->nparams + q] == K_AREF) continue;   // ★ 칸이 가리키는 액터 — 집은 태그 쪽 레코드다(부르고 되쓴다)
                        // ★ 2026-11-01 (W-20261101-1828) — `mut` 이 아닌 매개변수는 피호출자가 못 쓴다(검사층) — 집이 없어도 된다(`append v. make pt …`).
                        //   액터 핸들러는 상태를 `mut` 없이 바꾸므로 그대로 묻는다.
                        if (!ce->is_actor && !((ce->param_mutw >> q) & 1u)) continue;
                        if (st.o[st.n - ce->nparams + q] < 0) {
                            low_bfmt(g_kc.sub, sizeof g_kc.sub, "callee mutates a struct with no home");
                            return false;
                        }
                    }
                for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++)
                    if ((ce->param_struct >> q) & 1u && cbe_pnode(ir, ce, q) < 0) {
                        // ★★ 2026-10-31 (W-20261031-2053) — 슬라이스 칸을 가진 레코드도 넘긴다(RFC-0106 의 남은 길: 호출 인자).
                        //   칸은 `crsl[매개변수 번호]` 로 가고, 바꾸는 피호출자가 쓴 칸은 부른 뒤 호출자의 지역 칸으로 되받는다(방출).
                        if (!cbe_rec_ok(ir, (int)ce->param_sidx[q]) && !cbe_rec_slice_ok(ir, (int)ce->param_sidx[q]) &&
                            !cbe_rec_arr_ok(ir, (int)ce->param_sidx[q])) return false;
                        kind_t hk = st.k[st.n - ce->nparams + q];
                        if (cbe_rec_arr_ok(ir, (int)ce->param_sidx[q]) && hk != (kind_t)(K_REC + kc_sx(ce->param_sidx[q]))) return false;   // ★ 배열 칸 레코드는 레코드로만(2026-11-01)
                        // ★ 레코드는 그대로, **뷰**는 경계에서 슬롯으로 구체화해 넘긴다(비변형 한정 —
                        //   피호출자가 필드에 쓰면 그 쓰기가 뷰 바이트에 안 보이니까).
                        if (hk == (kind_t)(K_VIEW + kc_sx(ce->param_sidx[q]))) {
                            // ★★★★ **뷰를 변형하는 피호출자에게도 넘긴다** (RFC-0039 §9-3, 2026-08-02).
                            //   그전까지 여기서 거절했다 — 뷰는 경계에서 레코드 슬롯으로 **복사**되고,
                            //   피호출자의 쓰기가 그 복사본에만 남으니까. 그래서 잡 큐 조작을
                            //   라이브러리로 뽑는 순간 그 op 이 태그 경로로 떨어졌고, **태그 op 하나가
                            //   프로그램 전체에 인터프리터를 끌고 왔다**(실측: .text 5442 · bss 1,081,360
                            //   대 .text 260 · bss 8). 리프 규칙이 표면에서 살고 코드젠에서 죽었다.
                            //   ⇒ 레코드가 이미 하는 것을 뷰에게도 한다: **복사해 넣고, 부르고, 되쓴다.**
                            //     레코드의 집은 지역 슬롯이고 뷰의 집은 **바이트 그 자체**다 — 주소는
                            //     이미 손에 있다(뷰의 저장소는 슬라이스와 같다).
                        } else if (hk == K_AREF) {
                            // ★★ 2026-11-01 — **칸이 가리키는 액터에게 말한다**: 그 레코드를 풀어 빠른 몸을 부르고 되쓴다(방출).
                            const int as_ = (int)st.ve[st.n - ce->nparams + q] - 1;
                            if (as_ != (int)ce->param_sidx[q] || !ir->structs[as_].is_actor_state) return false;
                        } else if (hk != (kind_t)(K_REC + kc_sx(ce->param_sidx[q])) &&
                                   !(hk >= K_REC && hk < K_VIEW && cbe_struct_same(ir, hk - K_REC, (int)ce->param_sidx[q])))
                            return false;   // 다른 구조체를 넘기면 안 내린다(모양이 같은 별칭은 넘긴다 — 2026-11-01)
                        else if ((st.fl[st.n - ce->nparams + q] & CBE_FL_NOID) && ce->param_sidx[q] < 64 &&
                                 c < g_optab_n && ce->param_sidx[q] < 64 && ((g_kc.acap[c] >> ce->param_sidx[q]) & 1u)) {
                            low_bfmt(g_kc.sub, sizeof g_kc.sub, "an actor spawned in this op is handed to an op that may keep it in a container's field");
                            return false;
                        }
                    }
                if ((proven_size_t)st.n < ce->nparams) return false;
                for (proven_size_t q = 0; q < ce->nparams; q++) {
                    kind_t have = st.k[st.n - ce->nparams + q];
                    kind_t want = (((ce->param_slice >> q) & 1u) && ce->param_selem[q])
                                         ? (kind_t)(K_SVIEW + kc_sx(ce->param_selem[q] - 1))  // ★ 구조체 슬라이스
                                       : (((ce->param_slice >> q) & 1u) && ce->param_rowb[q] && !g_kc.no_elemsl) ? K_ROWS   // ★ 줄의 나열
                                       : ((ce->param_slice >> q) & 1u) ? K_SL
                                       : ((ce->param_struct >> q) & 1u)
                                         ? (kind_t)(K_REC + kc_sx(ce->param_sidx[q]))
                                       : ((ce->param_bset >> q) & 1u) ? K_BSET
                                       : ((ce->param_opt >> q) & 1u) ? (ce->param_optsl[q] ? K_OPTSL : K_OPT)
                                       : ((ce->param_vec >> q) & 1u) ? K_VEC
                                       : ((ce->param_w128 >> q) & 1u) ? K_W128   // ★ W-20261105-2304
                                       : ((ce->param_flt >> q) & 1u) ? K_FLT : K_INT;
                    if (want == K_W128 && q < LOW_MAX_PARAMS && ce->prng[q].has_rng) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "a 128-bit argument with a declared range (the range check reads one 64-bit slot)"); return false; }
                    // ★★ 2026-11-02 (W-20261102-0024 O4) — 마디의 뷰 매개변수는 그 그림자의 뷰만 받는다 · `option (owned 마디)` 는 그 뷰를 싼 option 이나 none
                    if (cbe_pnode(ir, ce, q) >= 0) {
                        if (have != (kind_t)(K_VIEW + kc_sx(cbe_pnode(ir, ce, q)))) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "argument {} is not a node in allocator bytes", PROVEN_ARG((int)((int)q))); return false; }
                        continue;
                    }
                    if (cbe_pnodeopt(ir, ce, q) >= 0) {
                        const int ai_ = st.n - (int)ce->nparams + (int)q;
                        if (have == K_OPT && ((st.ve[ai_] == 0 && st.fl[ai_] == 0) || (st.fl[ai_] == 1 && st.ve[ai_] == (unsigned char)(cbe_pnodeopt(ir, ce, q) + 1)))) continue;
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "argument {} is not an option of a node in allocator bytes", PROVEN_ARG((int)((int)q))); return false;
                    }
                    // ★ 구조체 파라미터는 레코드 또는 (같은 구조체의) 뷰를 받는다 — 위에서 검증됨.
                    if (((ce->param_struct >> q) & 1u) && have == (kind_t)(K_VIEW + kc_sx(ce->param_sidx[q])))
                        continue;
                    if (((ce->param_struct >> q) & 1u) && have == K_AREF) continue;   // ★ 위에서 검증됨(칸이 가리키는 액터)
                    if (((ce->param_struct >> q) & 1u) && have >= K_REC && have < K_VIEW &&
                        cbe_struct_same(ir, have - K_REC, (int)ce->param_sidx[q])) continue;   // ★ 모양이 같은 별칭(위에서 검증됨)
                    // ★ 벡터는 레인 수·원소 폭도 맞아야 한다.
                    if (want == K_VEC) {
                        if (have != K_VEC) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "argument {} is not a vector", PROVEN_ARG((int)((int)q))); return false; }
                        const unsigned char vfl_ = ((ce->param_vflt >> q) & 1u) ? CBE_FL_FLT : ((ce->param_vsgn >> q) & 1u) ? CBE_FL_SGN : 0;
                        if (st.vn[st.n - ce->nparams + q] != ce->param_vlanes[q] ||
                            st.ve[st.n - ce->nparams + q] != ce->param_ebits[q] || st.fl[st.n - ce->nparams + q] != vfl_) {
                            low_bfmt(g_kc.sub, sizeof g_kc.sub, "vector argument {} has a different shape", PROVEN_ARG((int)((int)q)));
                            return false;
                        }
                        continue;
                    }
                    if (want == K_OPTSL) {   // ★ 2026-11-01 — option(슬라이스): 폭이 같아야 한다 · `none`(표식 없는 K_OPT)도 받는다
                        const int ai_ = st.n - (int)ce->nparams + (int)q;
                        if (have == K_OPT && st.ve[ai_] == 0 && st.fl[ai_] == 0) continue;
                        if (have != K_OPTSL || st.fl[ai_] || (st.vn[ai_] ? st.vn[ai_] : 1) != ce->param_optsl[q]) {
                            low_bfmt(g_kc.sub, sizeof g_kc.sub, "option-slice argument {} has another shape", PROVEN_ARG((int)((int)q))); return false; }
                        continue;
                    }
                    if (want == K_W128 && have == K_INT) continue;   // ★ W-20261105-2304 — 수 인자는 위 절반 0 으로(VM 과 같다)
                    if (have != want) {
                        low_bfmt(g_kc.sub, sizeof g_kc.sub, "argument {} has the wrong kind ({} vs {})",
                                 PROVEN_ARG((int)((int)q)), PROVEN_ARG((int)((int)have)), PROVEN_ARG((int)((int)want)));
                        return false;
                    }
                    // ★ 비트셋은 **참조로** 넘어간다 ⇒ 그 **집**을 알아야 되받을 수 있다.
                    if (want == K_BSET && st.o[st.n - ce->nparams + q] < 0) return false;
                }
                st.n -= (int)ce->nparams;
                // ★★★ **피호출자가 무엇을 돌려주는지**가 슬롯의 종류를 정한다.
                //   여기서 늘 K_INT 를 밀어 넣고 있었다 ⇒ 슬라이스를 돌려주는 op 을 부르면
                //   그 다음 `len` 이 **정수에 len 을 건다**고 판단해 **전체가 거절**됐다.
                //   (그래서 BFS 가 통째로 느린 경로에 있었다.)
                { kind_t rk = (c < g_optab_n) ? g_kc.retk[c] : K_INT;
                  // ★★★ **재귀 호출**은 자기 자신을 부른다 — 그 반환 종류를 **아직 정하는 중**이라
                  //   0xff 다. 여기서 거절하면 재귀 op 은 **영원히** 못 내려간다(fib·deep 이 그랬다).
                  //   ⇒ 자기 호출이면 **이 op 의 반환 종류로 가정**한다. 틀리면 RET 검사가 잡는다
                  //   (반환이 정말 다르면 retk 가 어긋나 최종적으로 거절된다 — 낙관은 안전하다).
                  proven_size_t self = (proven_size_t)(d - ir->defs);
                  if (rk == K_NONE && c == self) rk = (*retk == K_NONE) ? K_INT : *retk;
                  if (c == self && rk == K_SL && !g_kc.ret_veset) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a recursive call returns a slice of a width not yet known"); return false; }
                  if (rk == K_NONE) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "callee's return kind unknown"); return false; }
                  st.o[st.n] = -1;
                  // ★★★ **호출 결과는 스택 잔재를 물려받으면 안 된다.**
                  //   여기서 `o` 만 지우고 `ve`/`vn`/`fl` 은 그대로 뒀다 ⇒ 그 슬롯에 **전에 있던
                  //   값의 부가정보**가 남았다. 그리고 RET 이 그것을 *"option 이 감싼 구조체의
                  //   인덱스"* 로 읽어(`g_kc.ret_optrec = st.ve[…]`) **존재하지 않는 레코드를 재구성**
                  //   하는 C 를 냈다 — `box_32719` 같은 **미선언 식별자**가 박힌, 컴파일조차 안 되는
                  //   코드다. VM 은 멀쩡했다.
                  //   ⇒ 부가정보는 **피호출자의 기록에서** 온다. 스택 메모리에서 줍지 않는다.
                  st.ve[st.n] = 0; st.vn[st.n] = 0; st.fl[st.n] = 0;
                  if (rk == K_OPT && c < g_optab_n) st.ve[st.n] = g_kc.retopt[c];   // option 이 레코드를 감쌌으면 sidx+1
                  if (rk == K_OPT && c < g_optab_n && c != self && g_kc.retnode[c]) { st.ve[st.n] = g_kc.retnode[c]; st.fl[st.n] = 1; }   // ★ 2026-11-03 — 마디의 뷰를 싼 option
                  if (rk == K_SL) {                                         // 반환 슬라이스의 폭 · 표식은 피호출자의 기록에서(2026-10-31)
                      const bool me_ = c == self;
                      st.ve[st.n] = me_ ? g_kc.ret_ve : (c < g_optab_n && g_kc.retve[c] ? g_kc.retve[c] : 1);
                      st.fl[st.n] = me_ ? g_kc.ret_fl : (c < g_optab_n ? g_kc.retfl[c] : 0);
                  }
                  if (rk == K_ROWS) {                                       // ★ 2026-11-01 — 줄의 나열: 원소 폭 · 줄 바이트 · 표식도 피호출자의 기록에서
                      const bool me_ = c == self;
                      if (me_ && !g_kc.ret_veset) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a recursive call returns rows of a shape not yet known"); return false; }
                      st.ve[st.n] = me_ ? g_kc.ret_ve : (c < g_optab_n ? g_kc.retve[c] : 1);
                      st.vn[st.n] = me_ ? g_kc.ret_rb : (c < g_optab_n ? g_kc.retrb[c] : 0);
                      st.fl[st.n] = me_ ? g_kc.ret_fl : (c < g_optab_n ? g_kc.retfl[c] : 0);
                  }
                  if (rk == K_OPTSL) {                                      // ★ 2026-11-01 — 슬라이스 option 의 폭(vn) · 표식도 같은 기록에서
                      const bool me_ = c == self;
                      if (me_ && !g_kc.ret_veset) { low_bfmt(g_kc.sub, sizeof g_kc.sub, "a recursive call returns a slice option of a width not yet known"); return false; }
                      const unsigned char w_ = me_ ? g_kc.ret_ve : (c < g_optab_n && g_kc.retve[c] ? g_kc.retve[c] : 1);
                      st.vn[st.n] = (unsigned char)(w_ > 1 ? w_ : 0);
                      st.fl[st.n] = me_ ? g_kc.ret_fl : (c < g_optab_n ? g_kc.retfl[c] : 0);
                  }
                  st.k[st.n++] = rk; }
                break;
            }
            // ★★★ **호스트 잎** (2026-10-31 · W-20261031-2053) — 파일 · 디렉터리 · 경로 · 소켓 · 인자 · 환경 · 표준 입출력.
            //   빠른 경로가 받아 주는 낱말 목록(cbe_fast_word)에는 처음부터 있었는데 여기 case 가 없어 `default` 로 거절됐다
            //   (그 낱말을 쓰는 op 은 다 태그 경로였다). 두 경로가 같은 함수(`lw_h_*`, 프렐류드)를 부른다.
            //   바이트를 다루는 자리는 바이트 슬라이스만 받는다(원소 폭 1 · 부동 아님).
            case IRW_ARGC:
                            if (st.n >= 56) return false;
                            st.o[st.n] = -1; st.ve[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_INT; break;
            case IRW_ARGV:   // 정수 → option(바이트 슬라이스)
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.k[st.n-1] = K_OPTSL; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            case IRW_ENVGET:   // 바이트 → option(바이트 슬라이스)
                            if (st.n < 1 || !CBE_BYTES(st, st.n-1)) return false;
                            st.k[st.n-1] = K_OPTSL; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; st.o[st.n-1] = -1; break;
            case IRW_WRITE:    // (정수, 바이트) → 정수
                            if (st.n < 2 || !CBE_BYTES(st, st.n-1) || st.k[st.n-2] != K_INT) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_RDIN: case IRW_FREAD: case IRW_FWRITE: case IRW_DREAD: case IRW_NSEND: case IRW_NRECV:   // (정수, 바이트) → option 정수
                            if (st.n < 2 || !CBE_BYTES(st, st.n-1) || st.k[st.n-2] != K_INT) return false;
                            st.n--; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_FOPEN:    // (바이트, 정수) → option 정수
                            if (st.n < 2 || st.k[st.n-1] != K_INT || !CBE_BYTES(st, st.n-2)) return false;
                            st.n--; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_DOPEN: case IRW_FTYPE: case IRW_LTYPE: case IRW_NRESOLVE:   // 바이트 → option 정수
                            if (st.n < 1 || !CBE_BYTES(st, st.n-1)) return false;
                            st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_DMAKE: case IRW_PREMOVE:   // 바이트 → 정수(1 / 0)
                            if (st.n < 1 || !CBE_BYTES(st, st.n-1)) return false;
                            st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_PRENAME:   // (바이트, 바이트) → 정수
                            if (st.n < 2 || !CBE_BYTES(st, st.n-1) || !CBE_BYTES(st, st.n-2)) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_FCLOSE: case IRW_DCLOSE: case IRW_NCLOSE:   // 정수 → 정수
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.o[st.n-1] = -1; break;
            case IRW_NLISTEN: case IRW_NPORT: case IRW_NACCEPT:   // 정수 → option 정수
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_NCONNECT:   // (정수, 정수) → option 정수
                            if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT) return false;
                            st.n--; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_FSEEK:   // (정수, 정수, 정수) → option 정수
                            if (st.n < 3 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_INT || st.k[st.n-3] != K_INT) return false;
                            st.n -= 2; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_NPAIR: case IRW_TTYSIZE:   // → option 정수
                            if (st.n >= 56) return false;
                            st.o[st.n] = -1; st.ve[st.n] = 0; st.fl[st.n] = 0; st.k[st.n++] = K_OPT; break;
            // ★★ 2026-11-01 (W-20261101-1150) — 터미널 · 자식 프로세스 잎과 `prefetch`(태그 경로와 같은 런타임 · 같은 뜻)
            case IRW_TTYRAW: case IRW_PKILL:   // 정수 → 정수
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_TTYREAD: case IRW_PSPAWN:   // 바이트 → option 정수
                            if (st.n < 1 || !CBE_BYTES(st, st.n-1)) return false;
                            st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_PREAD:   // (정수, 바이트) → option 정수
                            if (st.n < 2 || !CBE_BYTES(st, st.n-1) || st.k[st.n-2] != K_INT) return false;
                            st.n--; st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_PPOLL: case IRW_PWAIT:   // 정수 → option 정수
                            if (st.n < 1 || st.k[st.n-1] != K_INT) return false;
                            st.k[st.n-1] = K_OPT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            case IRW_PREFETCH:   // (슬라이스, 정수) → 0
                            if (st.n < 2 || st.k[st.n-1] != K_INT || st.k[st.n-2] != K_SL) return false;
                            st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.vn[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            // ★ `value_or` 의 지연 분기 — option · result 둘 다 «값이 들어 있나». 수를 싼 것 · 바이트 슬라이스를 싼 것만.
            case IRW_HASVAL:
                            if (st.n < 1) return false;
                            if (!((st.k[st.n-1] == K_OPT && st.ve[st.n-1] == 0) || st.k[st.n-1] == K_OPTSL ||
                                  (st.k[st.n-1] == K_OPT && st.fl[st.n-1] == 1 && st.ve[st.n-1] && K_VIEW + st.ve[st.n-1] - 1 < K_SVIEW))) return false;   // ★ 2026-11-03 — 마디의 뷰를 싼 option(`drop` 이 묻는다 · 방출은 태그만 본다)
                            st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break;
            // ★ `value_or` 는 지연 분기로 낮아진다(low_ir.c): 값이 있을 때만 VALOR 에 오고, 그때 기본값 자리에는 **같은 option** 이 다시 온다.
            //   그래서 (option, 정수) 와 (option, 같은 option) 둘 다 받는다. 수를 싼 것 → 수 · 바이트 슬라이스를 싼 것 → 바이트 슬라이스.
            case IRW_VALOR:
                            if (st.n >= 2 && st.k[st.n-2] == K_OPT && st.ve[st.n-2] == 0 && st.fl[st.n-2] == 0 &&
                                (st.k[st.n-1] == K_INT || (st.k[st.n-1] == K_OPT && st.ve[st.n-1] == 0 && st.fl[st.n-1] == 0))) {
                                st.n--; st.k[st.n-1] = K_INT; st.o[st.n-1] = -1; st.ve[st.n-1] = 0; st.fl[st.n-1] = 0; break; }
                            if (st.n >= 2 && st.k[st.n-2] == K_OPTSL) {
                                const unsigned char w_ = st.vn[st.n-2] ? st.vn[st.n-2] : 1, f_ = st.fl[st.n-2];
                                const bool same_ = (st.k[st.n-1] == K_OPTSL && st.vn[st.n-1] == st.vn[st.n-2] && st.fl[st.n-1] == f_) ||
                                                   (st.k[st.n-1] == K_SL && (st.ve[st.n-1] ? st.ve[st.n-1] : 1) == w_ && st.fl[st.n-1] == f_);
                                if (same_) { st.n--; st.k[st.n-1] = K_SL; st.o[st.n-1] = -1; st.ve[st.n-1] = w_; st.vn[st.n-1] = 0; st.fl[st.n-1] = f_; break; }
                            }
                            if (st.n >= 2) low_bfmt(g_kc.sub, sizeof g_kc.sub, "`value_or` of kinds {} (ve {}) and {}", proven_arg_cstr(kc_kname(st.k[st.n-2])), PROVEN_ARG((unsigned)(st.ve[st.n-2])), proven_arg_cstr(kc_kname(st.k[st.n-1])));
                            return false;
            default: return false;
        }
    }
    if (fa_di_ < g_optab_n) g_kc.faloc[fa_di_] = faloc_;
    return true;
}

bool cbe_kind_ok(const low_ir_t *ir, const low_ir_def_t *d, const bool *sc) {
    // ★★★ **참조를 받을 수 있는 op 은 빠른 경로에 못 내린다** (2026-07-19).
    //   참조를 따라가는 것은 태그 값(LWV_REF)의 성질이고, 빠른 경로는 레코드를 **정수 슬롯으로
    //   펴서** 경계 어댑터가 필드를 정수로 읽는다 — 참조가 오면 그 어댑터가 무너진다.
    //   ☞ 그리고 이것이 *"생 포인터로 낮추면 음성 트랩이 사라진다"* 에 대한 답이다:
    //     **안 낮춘다.** 속도를 포기하는 자리를 이름으로 표시하고, 안전을 지킨다.
    //     (`--why-slow` 가 이 op 이 왜 느린 경로에 남았는지 말한다.)
    // ★★★★★ **사유를 여기서 적는다 — 안 적으면 앞 op 의 사유를 물려받는다.**
    //   (2026-08-30, WO-0153) `g_kc.kw`/`g_kc.kj`/`g_kc.sub` 는 전역이고, 이 자리에서 그냥 빠지면
    //   `--why-slow` 가 **직전 op 의 "`ret` at 42"** 를 이 op 의 사유로 찍었다. 실제로
    //   `alloc` 의 액터 핸들러들이 그 거짓 이름표를 달고 있었고, 나는 그 수를 보고
    //   *"다음 단계는 `ret` 이다"* 라고 판단할 뻔했다.
    //   ☞ *전역 상태로 진단을 나르면, 말 안 한 자리는 침묵이 아니라 **남의 말**이 된다.*
    g_kc.kw = (int)IRW_RET; g_kc.kj = -1; g_kc.sub[0] = 0; g_kc.kind_over = false; g_kc.kind_over_actor = false; g_kc.kir = ir;
    if (d->takes_ref_arg) {
        low_bfmt(g_kc.sub, sizeof g_kc.sub, "it takes a `ref` argument (the tagged path owns following refs)");
        return false;
    }
    kstack_t *at = cbe_at_ensure(0, d->ncode);
    if (!at || !cbe_lbuf_ensure(d->nlocals)) {
        low_bfmt(g_kc.sub, sizeof g_kc.sub, "the compiler ran out of memory sizing its kind tables for this op");
        return false;
    }
    kind_t *lk = g_kc.lb.lk, *slot = g_kc.lb.slot; unsigned char *rmap = g_kc.lb.rmap,
                  *lez = g_kc.lb.lez, *lln = g_kc.lb.lln, *lfl = g_kc.lb.lfl;
    kind_t retk = K_NONE;
    for (proven_size_t i = 0; i < d->ncode; i++) at[i].set = false;
    for (proven_size_t i = 0; i < g_kc.lb.cap; i++) { slot[i] = K_NONE; rmap[i] = 0xff; lez[i] = 0; lln[i] = 0; lfl[i] = 0; }
    cbe_local_kinds(d, lk, g_kc.lb.cap);
    cbe_nodeview_seed(ir, d, lk, lez, lfl, g_kc.lb.cap);   // ★ 2026-11-02 (W-20261102-0024 O4) — 마디의 뷰 매개변수
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++)   // ★ 2026-11-01 — option(슬라이스) 파라미터의 원소 폭(방출과 같은 규약)
        if (((d->param_opt >> q) & 1u) && d->param_optsl[q] > 1) lln[q] = d->param_optsl[q];
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++) {
        slot[q] = lk[q];
        if ((d->param_slice >> q) & 1u) {
            if (d->param_selem[q]) {   // ★ 구조체 슬라이스: (단계 1) 처음부터 원소 뷰 / (옛 규약) 바이트로 받아 view.array 가 나눈다
                if (!cbe_rec_ok(ir, d->param_selem[q] - 1)) return false;
                lez[q] = g_kc.no_elemsl ? 1 : 0;
            } else if (d->param_rowb[q] && !g_kc.no_elemsl) {   // ★ 2026-11-01 — 줄의 나열: 원소 폭 · 줄 바이트 · 표식
                lez[q] = d->param_rowe[q]; lln[q] = d->param_rowb[q]; lfl[q] = (unsigned char)(d->param_rowfl[q] | (d->param_rowsub[q] << 2));   // ★ 아래 줄 꼴(2026-11-02)
            } else {
                // ★★★ **슬라이스 파라미터는 바이트로 시작한다**(lez=1) — 폭이 무엇이든.
                //   본문의 `view.array` 가 원소폭을 설정한다(그래야 VARRAY 가 항등이 아니라
                //   실제로 원소 배열로 만든다). 어댑터도 **바이트 그대로** 넘긴다 — 두 층이
                //   같은 규칙을 봐야 한다(구조체 슬라이스와 같은 방식). 폭 자체는 알아야
                //   하강 가능 여부를 판단하므로 검사만 한다.
                proven_u8 eb = d->param_ebits[q];
                int w = cbe_pslice_w(d, q);
                if (!w) return false;
                lez[q] = g_kc.no_elemsl ? 1 : (unsigned char)w;   // ★ RFC-0109 단계 1: 원소 폭으로 시작한다
                if (eb > 100 && eb < 164) lfl[q] = 2;   // ★ 부호 있는 원소(i8·i16·i32) — 본문의 view.array 도 같은 표식을 단다
                if ((d->param_sflt >> q) & 1u) lfl[q] = CBE_FL_FLT;   // ★ 2026-11-01 — 부동 원소
            }
        } else if ((d->param_struct >> q) & 1u) {
            // ★★★ **구조체 파라미터도 정수 슬롯에 담을 수 있어야 한다** (2026-07-19, lib/alloc.low 이 찾았다).
            //   여기서 `cbe_rec_ok` 를 **안 물었다** — 슬라이스 원소(위)에만 물었다. 그래서
            //   `state mem mut slice u8 . .` 를 가진 actor 의 핸들러가 빠른 경로로 내려갔고,
            //   경계 어댑터가 **모든 필드를 정수로 읽었다**:
            //       ar[0][0] = lw_want_int(lw_field(a[0], 0), "ints");   ← mem 은 슬라이스다
            //   ⇒ 네이티브가 `panic: ints` 로 죽었다. VM 은 태그 값이라 멀쩡했으므로
            //     **오라클이 갈렸다** — 그리고 그것이 이 결함을 볼 수 있게 한 유일한 이유다.
            //   ★ 인자 **있는** 핸들러는 다른 이유로 태그 경로에 남아 안 밟혔다. 그래서
            //     `vm_alloc.low`(스칼라 state)로는 절대 보이지 않았다 — **모양이 없으면 검사도 없다.**
            //   ⇒ 담을 수 없으면 **안 내린다**. 태그 경로가 이것을 옳게 처리한다.
            // ★★★★★ **단계 1 이 이 자리를 빠뜨렸다** (2026-08-30, WO-0153).
            //   파라미터 관문(위)만 느슨하게 하고 여기를 그대로 두어, 423 op 이
            //   *"`ret` at N"* 이라는 **아무 말도 아닌 사유**를 달고 남아 있었다
            //   (종류 추론은 끝까지 돌았고, 거절은 그 뒤 여기서 났다).
            //   ☞ *같은 관문을 두 곳에 두면, 한 곳만 고쳤을 때 진단이 엉뚱한 데를 가리킨다.*
            // ★★★★★ **여기를 열어 보았고, 차등 스윕이 되돌리게 했다** (2026-08-30, WO-0153).
            //   위 파라미터 관문은 단계 1 에서 느슨해졌지만 **이 자리는 그대로 두었다**.
            //   열어 보니 태그 경로가 1184 → 1033 으로 줄었는데 — **26 건이 발산했다**
            //   (`vm_io` 13 · `kvstore` 13: `stands` 가 VM 0, 네이티브 2).
            //   ⇒ RFC-0106 §4 의 규율대로 **없던 일로 한다.** 이 관문은 경계가 레코드를
            //     **되쓸 수 있어야**(mut 파라미터의 write-back) 열 수 있고, 그것이 단계 2 다.
            //   ☞ *관문이 둘이면 하나만 열었을 때 진단이 엉뚱한 데를 가리키고,
            //     둘 다 열면 아직 못 지키는 약속을 한다. 순서는 스윕이 정한다.*
            // ★ 단계 2 가 되쓰기를 갈랐으므로 여기도 느슨한 관문을 쓴다(RFC-0106).
            // ★★★★★ **관문은 아직 닫아 둔다** (2026-08-30, WO-0154 — 골든이 되돌리게 했다).
            //   되쓰기(위)와 레이아웃(아래 low_ir.c)을 고친 뒤 열어 보니 차등 스윕은
            //   **초록**인데 골든이 `jobq`·`entity` 등에서 **`panic: ints`** 를 냈다:
            //   경계가 `lw_field(a[q], <이름 색인>)` 로 읽는 값이 **런타임 레코드에서는
            //   슬라이스**인 자리가 남아 있다 — 즉 *IR 이 아는 struct 모양*과 *실제로
            //   건네진 레코드의 모양*이 아직 어긋난다(제네릭 인스턴스·액터 상태 쪽).
            //   ⇒ §4 규율대로 **이 단계는 여기까지**다. 남은 것은 그 어긋남을 좁히는 일이고,
            //     그때 이 한 줄만 바꾸면 된다.
            //   ☞ *스윕이 초록이어도 골든이 빨강이면 그 단계는 아직 안 선 것이다 —
            //     관문이 하나가 아니라는 뜻이고, 그것이 넓은 관문을 두는 까닭이다.*
            // ★★★★★ **관문은 아직 닫혀 있다** (2026-08-30, WO-0155). 단계 2 에서 결함 **셋**을
            //   고쳤고(되쓰기가 슬라이스를 지우던 것 · 레이아웃이 boxed 에서 멈추던 것 ·
            //   크기 0 필드를 스칼라로 보던 것) 그때마다 골든이 한 자리씩 앞으로 갔다.
            //   남은 것은 **모양 번역의 왕복**이다: 들어올 때 `VARRAY`(원소 수)를 바이트로
            //   바꿔 싣는데, 되쓸 때 같은 모양으로 되돌리는 것이 아직 안 맞는다
            //   (재현: `vm_pool.copy_and_release` — VM 55, 네이티브 93/94).
            //   ⇒ §4 규율대로 닫아 둔다. 이 한 줄만 바꾸면 다시 열린다.
            //   ☞ *경계는 값을 옮기는 곳이 아니라 **모양을 번역**하는 곳이고,
            //     번역은 **왕복**이어야 한다 — 한쪽만 번역하면 뜻이 샌다.*
            if (cbe_pnode(ir, d, q) < 0 && !cbe_rec_slice_ok(ir, d->param_sidx[q]) &&
                !(!cbe_pmut(d) && cbe_rec_nested_ok(ir, d->param_sidx[q], 0)) &&
                !cbe_rec_arr_ok(ir, d->param_sidx[q])) {   /* 관문 — RFC-0106 단계 2 · 안의 구조체 · 부동 칸은 2026-10-31(바꾸지 않는 op) · 배열 칸 레코드는 2026-11-01(몸이 칸 슬라이스를 못 내보내는 op — cbe_arrpar_body_ok) */
                low_bfmt(g_kc.sub, sizeof g_kc.sub, "parameter {} is a struct the fast frame cannot hold", PROVEN_ARG((size_t)(q)));
                g_kc.kj = -1;
                return false;
            }
        } else if ((d->param_vec >> q) & 1u) {   // ★ 벡터 파라미터 — 원소 폭·레인 수를 지역에 새긴다
            lez[q] = d->param_ebits[q]; lln[q] = d->param_vlanes[q];
            lfl[q] = ((d->param_vflt >> q) & 1u) ? CBE_FL_FLT : ((d->param_vsgn >> q) & 1u) ? CBE_FL_SGN : 0;   // ★ 2026-11-01 — 레인의 부동 · 부호
        }
    }
    g_kc.ret_optrec = 0; g_kc.ret_optnode = 0; g_kc.ret_veset = false; g_kc.ret_ve = 1; g_kc.ret_fl = 0; g_kc.ret_rb = 0;
    if (!cbe_kind_run(ir, d, sc, at, lk, slot, &retk, rmap, lez, lln, lfl)) return false;
    if (g_kc.kind_over) {   // ★ W-20261209-2214 — 구조체 번호가 종류 바이트를 넘었다(kc_sx)
        if (g_kc.kind_over_actor) low_bfmt(g_kc.sub, sizeof g_kc.sub, "an actor state numbered past {} (the actor tables hold that many)", PROVEN_ARG((int)K_SX_ACTOR - 1));
        else low_bfmt(g_kc.sub, sizeof g_kc.sub, "a struct numbered past {} (the fast kinds hold that many)", PROVEN_ARG((int)K_SX_FAST - 1));
        g_kc.kj = -1;
        return false;
    }
    proven_size_t di = (proven_size_t)(d - ir->defs);
    if (di < g_optab_n) { g_kc.retk[di] = (retk == K_NONE) ? K_INT : retk; g_kc.retopt[di] = g_kc.ret_optrec; g_kc.retnode[di] = retk == K_OPT ? g_kc.ret_optnode : 0; g_kc.retve[di] = g_kc.ret_ve; g_kc.retfl[di] = g_kc.ret_fl; g_kc.retrb[di] = g_kc.ret_rb; }
    return true;
}

// ★ extern 의 **출력**이 부동인가 — 전엔 반환을 언제나 `long long` 으로 선언·수신했다.
//   f64 를 반환하는 C 함수를 그렇게 받으면 **경계에서 타입이 어긋난다**(UB). out_tyname 으로 본다.
bool cbe_ret_flt(const low_ir_def_t *d) {
    return proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("f64"))
        || proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("f32"));
}

// ★ RFC-0132 P4d — 이 구조체가 C 구조체(`struct lw_sty_N`)로 나가는가: 방출이 그것을 내는 조건과 같다.
bool cbe_sty_ok(const low_ir_t *ir, proven_size_t s) {
    if (!(s < ir->nstructs && ir->structs[s].viewable && !ir->structs[s].is_shadow && ir->structs[s].total <= K_REC_BYTES &&
          !ir->structs[s].is_mmio && !ir->structs[s].is_actor_state)) return false;
    // ★ RFC-0151 §9.4.1 — 128 비트 칸은 C 경계를 넘지 않는다(소유자 — 열지 않는다): 그런 구조체는 C 구조체로 내보내지 않는다
    for (proven_size_t q = 0; q < ir->structs[s].nf; q++) if (ir->structs[s].f[q].size == 16 && !ir->structs[s].f[q].arrn) return false;
    return true;
}

// ★★★ **feature→link** (RFC-0013 §11.3) — 프로그램이 동시성 op 을 쓰는가. 안 쓰면 코루틴 런타임
//   (LW_CONC — ucontext·스케줄러·채널·await)을 **아예 방출하지 않는다**(P1 pay-as-you-go · 임베디드 호환).
// ★★★ **이 def 가 동료를 필요로 하는가** — 채널 op 을 (호출을 따라) 쓰는가.
//   A5 의 `concurrent` 효과와 **같은 판정**이고, 그것이 곧 **진짜 스레드 자격**이다:
//   동료가 필요 없으면 *"어떤 executor 로도 만족된다"*(RFC-0022 D-A) — 자기 OS 스레드 포함.
// ★★ 액터 핸들러의 다시 세우기 상한 — `failure restart max N` 이면 N · `always` 면 4096(안전 상한) ·
//   정책이 없거나 `never` 면 −1(경계를 세우지 않는다 — 패닉이 그대로 위로 간다). VM 의 vm_actor_exec 와 같은 수.
//   기다리는 `send` 와 우편함(`spawn send` · `try spawn send`)이 같은 값을 쓴다(W-20261109-1922).
long long cbe_restart_max(const low_ir_t *ir, const low_ir_def_t *h) {
    if (!h->is_actor || h->nparams == 0) return -1;
    proven_size_t sidx = h->param_sidx[0];
    if (sidx >= ir->nstructs) return -1;
    proven_u8 fp = ir->structs[sidx].failure_policy;
    if (fp == 1) return (long long)ir->structs[sidx].failure_max;
    if (fp == 3) return 4096;
    return -1;
}

// ★★★ 2단계 2b (2026-11-10 · W-20261110-1025) — 이 처리 코드가 **멈춰 설 수 있는가**(부르는 op 까지 따라간다).
//   멈춰 서는 낱말은 여섯: yield · 채널 넣기/빼기 · await · reactor 읽기/쓰기(EAGAIN 이면 lw_io_wait 로 넘긴다).
//   하나도 없으면 `schedule` 이 그 메시지를 그린스레드 없이 **같은 차례에서** 바로 돌린다 — 한 액터는 한 번에 하나라
//   (정본 §10.5 (4a)) 끝까지 돌아도 답이 같고, 문맥을 세우고 바꾸는 값(메시지 하나 약 1 µs)이 빠진다.
//   모르면(깊이 8 을 넘는 부름 · 되부름) **멈춰 설 수 있다**고 본다.
bool cbe_may_suspend(const low_ir_t *ir, proven_size_t d, int depth) {
    if (depth > 8 || d >= ir->ndefs) return true;
    for (proven_size_t i = 0; i < ir->defs[d].ncode; i++) {
        low_irw_t w = ir->defs[d].code[i].w;
        if (w == IRW_YIELD || w == IRW_CHRECV || w == IRW_CHSEND || w == IRW_AWAIT || w == IRW_RREAD || w == IRW_RWRITE) return true;
        // ★★ `drain` 은 그 액터의 처리 코드를 **이 자리에서** 돌린다 — 그것이 yield 하면 여기서 멈춰 선다. 어느 처리 코드인지는
        //   실행할 때 정해지므로 «멈춰 설 수 있다» 로 본다. (2026-11-10 v1.31.0 에서 빠져 있었다: `schedule` 로 온 메시지가 yield 하는
        //   액터를 drain 하면 네이티브가 죽었다 — VM 은 5. 기록 docs/known-defects/drain-in-place-handler-yields.md)
        if (w == IRW_DRAIN) return true;
        // ★★ 2026-11-11 (W-20261111-0940 O7) — 액터에게 보내는 기다리는 `send` 는 그 액터를 다른 흐름이 쥐고 있으면 **기다린다**(LW_SEND_ENTER 가
        //   양보한다) — 그 자리에서(그린스레드 없이) 도는 처리 코드는 양보할 문맥이 없다. `try send` 는 기다리지 않는다.
        if (w == IRW_CALL && !(ir->defs[d].code[i].a & IR_CALL_TRY) && IR_CALL_IDX(ir->defs[d].code[i].a) < ir->ndefs &&
            ir->defs[IR_CALL_IDX(ir->defs[d].code[i].a)].is_actor) return true;
        if (w == IRW_CALL && cbe_may_suspend(ir, IR_CALL_IDX(ir->defs[d].code[i].a), depth + 1)) return true;
    }
    return false;
}

// ── B1-3 — 명령마다의 결과(W-20261209-1058) ─────────────────────────────────────────
bool low_kind_snap_ensure(proven_size_t n) {
    if (g_kc.snapcap < n) {
        proven_size_t nc = n < 64 ? 64 : n;
        kstack_t *s = (kstack_t *)low_realloc(g_kc.snap, g_kc.snapcap * sizeof *s, nc * sizeof *s);
        if (!s) return false;
        g_kc.snap = s;
        bool *l = (bool *)low_realloc(g_kc.snap_live, g_kc.snapcap * sizeof *l, nc * sizeof *l);
        if (!l) return false;
        g_kc.snap_live = l; g_kc.snapcap = nc;
    }
    for (proven_size_t i = 0; i < n; i++) g_kc.snap_live[i] = false;
    return true;
}
void low_kind_slot_from(low_kind_slot *out, const kstack_t *st, int q) {
    const kind_t k = st->k[q];
    out->k = (kind_t)(k >= K_SVIEW ? K_SVIEW : k >= K_VIEW ? K_VIEW : k >= K_REC ? K_REC : k);
    out->sidx = (int32_t)(k >= K_SVIEW ? (int)k - K_SVIEW : k >= K_VIEW ? (int)k - K_VIEW : k >= K_REC ? (int)k - K_REC : -1);
    out->ebytes = st->ve[q]; out->lanes = st->vn[q];
    out->flt = (uint8_t)((st->fl[q] & CBE_FL_FLT) != 0); out->sgn = (uint8_t)((st->fl[q] & CBE_FL_SGN) != 0);
    out->marks = (uint8_t)(st->fl[q] & ~(CBE_FL_FLT | CBE_FL_SGN));
    out->from_local = st->o[q];
}
void low_kind_slot_to(kstack_t *st, int q, const low_kind_slot *in) {
    st->k[q] = (kind_t)(in->sidx >= 0 ? in->k + (kind_t)in->sidx : in->k);
    st->ve[q] = in->ebytes; st->vn[q] = in->lanes;
    st->fl[q] = (unsigned char)(in->marks | (in->flt ? CBE_FL_FLT : 0) | (in->sgn ? CBE_FL_SGN : 0));
    st->o[q] = (signed char)in->from_local;
}
const char *low_kind_cmp(const kstack_t *a, const kstack_t *b, int *q) {
    *q = -1;
    if (a->n != b->n) return "depth";
    for (int i = 0; i < a->n && i < 64; i++) {
        *q = i;
        if (a->k[i] != b->k[i]) return "k";
        if (a->o[i] != b->o[i]) return "o";
        if (a->ve[i] != b->ve[i]) return "ve";
        if (a->vn[i] != b->vn[i]) return "vn";
        if (a->fl[i] != b->fl[i]) return "fl";
    }
    return NULL;
}

// ── B1-6 — `--emit-kinds`(W-20261209-1058) ───────────────────────────────────────────────
static low_out_t *g_kdump;
static bool *g_kdumped;   // ★ W-20261209-1712 — g_optab_n 칸
void low_kind_optabs_grow(proven_size_t nc) {
    #define KGROW(t) do { proven_size_t c_ = g_optab_n; (t) = low_fit((t), &c_, nc, sizeof *(t)); } while (0)
    KGROW(g_kc.retk); KGROW(g_kc.retopt); KGROW(g_kc.retnode); KGROW(g_kc.retve); KGROW(g_kc.retfl);
    KGROW(g_kc.retrb); KGROW(g_kc.pmut); KGROW(g_kc.acap); KGROW(g_kc.faloc); KGROW(g_kc.qthunk);
    KGROW(g_kdumped);
    #undef KGROW
}
static proven_size_t g_kdump_n;
static const char *const k_names_[16] = { "int", "sl", "bad", "opt", "flt", "bset", "stk", "ref", "vec", "mask", "optsl", "rows", "opt2", "aref", "w128", "k15" };
static void kdump_slot(low_out_t *o, const low_kind_slot *s) {
    const char *kn = s->k == K_SVIEW ? "sview" : s->k == K_VIEW ? "view" : s->k == K_REC ? "rec" : s->k < 16 ? k_names_[s->k] : "k?";
    low_puts(o, kn);
    if (s->ebytes) low_fpf(o, "/e{}", PROVEN_ARG((unsigned)s->ebytes));
    if (s->lanes) low_fpf(o, "/n{}", PROVEN_ARG((unsigned)s->lanes));
    if (s->flt) low_puts(o, "/f");
    if (s->sgn) low_puts(o, "/s");
    if (s->marks) low_fpf(o, "/m{}", PROVEN_ARG((unsigned)s->marks));
    if (s->sidx >= 0) low_fpf(o, "#{}", PROVEN_ARG((int)s->sidx));
    if (s->from_local >= 0) low_fpf(o, "@{}", PROVEN_ARG((int)s->from_local));
}
void low_kind_dump_begin(low_out_t *out) {
    g_kdump = out; g_kdump_n = 0;
    for (proven_size_t i = 0; i < g_optab_n; i++) g_kdumped[i] = false;
    if (out) low_puts(out, "lowent-kinds 1\n");
}
void low_kind_dump_def(const low_ir_t *ir, const low_ir_def_t *d, const kind_t *lk, const unsigned char *lez,
                       const unsigned char *lln, const unsigned char *lfl, proven_size_t nloc) {
    const proven_size_t di = (proven_size_t)(d - ir->defs);
    if (!g_kdump || di >= g_optab_n || g_kdumped[di]) return;   // 본문은 두 번 날 수 있다(호출 규약을 재려고) — 한 번만 적는다
    g_kdumped[di] = true; g_kdump_n++;
    low_out_t *o = g_kdump;
    low_fpf(o, "op {} {} lowered ret=", PROVEN_ARG((size_t)di), low_sv((const char *)d->name.ptr, (int)d->name.size));
    { kstack_t r = { {0},{0},{0},{0},{0}, 1, true }; r.k[0] = g_kc.retk[di]; r.o[0] = -1;
      r.ve[0] = g_kc.retk[di] == K_OPT ? g_kc.retopt[di] : g_kc.retve[di]; r.vn[0] = g_kc.retk[di] == K_ROWS ? g_kc.retrb[di] : 0;
      r.fl[0] = g_kc.retfl[di];
      low_kind_slot s; low_kind_slot_from(&s, &r, 0); kdump_slot(o, &s); }
    low_puts(o, " locals=");
    for (proven_size_t q = 0; q < nloc && q < d->nlocals; q++) {
        kstack_t r = { {0},{0},{0},{0},{0}, 1, true }; r.k[0] = lk[q]; r.o[0] = -1; r.ve[0] = lez[q]; r.vn[0] = lln[q]; r.fl[0] = lfl[q];
        low_kind_slot s; low_kind_slot_from(&s, &r, 0);
        if (q) low_puts(o, ",");
        kdump_slot(o, &s);
    }
    low_puts(o, "\n");
    for (proven_size_t j = 0; j < d->ncode && j < g_kc.snapcap; j++) {
        if (!g_kc.snap_live[j]) continue;
        const kstack_t *st = &g_kc.snap[j];
        low_fpf(o, "  i {} {}", PROVEN_ARG((size_t)j), proven_arg_cstr(low_irw_name((low_irw_t)d->code[j].w)));
        for (int q = 0; q < st->n; q++) { low_kind_slot s; low_kind_slot_from(&s, st, q); low_puts(o, " "); kdump_slot(o, &s); }
        low_puts(o, "\n");
    }
}
void low_kind_dump_end(const low_ir_t *ir, const char *(*why_of)(proven_size_t)) {
    if (!g_kdump) return;
    low_optabs_fit(ir->ndefs);
    proven_size_t tagged = 0;
    for (proven_size_t q = 0; q < ir->ndefs && q < g_optab_n; q++) {
        if (g_kdumped[q]) continue;
        const char *w = why_of ? why_of(q) : NULL;
        tagged++;
        low_fpf(g_kdump, "op {} {} tagged why={}\n", PROVEN_ARG((size_t)q),
                low_sv((const char *)ir->defs[q].name.ptr, (int)ir->defs[q].name.size), proven_arg_cstr(w && w[0] ? w : "-"));
    }
    low_fpf(g_kdump, "end ops={} lowered={} tagged={}\n", PROVEN_ARG((size_t)ir->ndefs), PROVEN_ARG((size_t)g_kdump_n), PROVEN_ARG((size_t)tagged));
    g_kdump = NULL;
}

// ★ W-20261209-2214 — kc_sx 의 방출 쪽(low_kind.h). 판정을 지난 op 에서 넘으면 처리기의 결함이다.
int kc_sx_emit(long sx) {
    if (sx < 0 || sx >= K_SX_FAST || (sx >= K_SX_ACTOR && g_kc.kir && (proven_size_t)sx < g_kc.kir->nstructs && g_kc.kir->structs[sx].is_actor_state)) {
        low_fpf(low_stderr(), "lowentc: internal: a struct number ({}) reached the fast path's kind byte while emitting — the judgement should have kept this op on the tagged path\n", PROVEN_ARG((long long)sx));
        return 0;
    }
    return (int)sx;
}
