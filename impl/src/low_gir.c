/* low_gir.c — 스택 IR 을 G-IR 글(`.gir`)로 낸다 (lowend RFC-0002 §6.5 · B3-3 위의 얇은 B3-4).
 *
 * 받는 것: 결과가 `u8`–`u64` · `i8`–`i64` · `usize` · `idiff` · `bool`(또는 그것을 담은 `option` · `result`)이고 매개변수가 그것들이거나 그것들의 **슬라이스**(`slice T` · `mut slice T`)인
 * op 가운데 몸이 **정수 · 견줌 · 참거짓 · 비트 · 분기 · 루프 · switch · 부름 · `len` · 원소 읽기/쓰기 · `swap` · `subslice` · 벡터(`low_gir_vec.h`)** 낱말로만 된 것.
 * 슬라이스: 값 둘 — **원소 수**(i64)와 **주소**(ptr). 함수의 서명에서는 `(ptr, i64)` 차례다. 원소는 align=1 로 읽고 쓴다(정렬을 전제하지 않는다).
 * 범위 밖 읽기 · 쓰기는 트랩 13, `subslice` 는 14(VM 과 같이 `0 ≤ 시작 ≤ 끝 ≤ 원소 수`). 증명된 색인 검사는 C 뒤끝처럼 뺀다.
 * `slice bool` 매개변수의 원소는 입구에서 0 · 1 을 잰다. 가지를 건너 스택에 슬라이스를 들고 있는 몸은 내지 않는다.
 * `option` · `result`: 값 둘 — 함수의 결과로는 `(태그, 알맹이)` 차례, 태그는 some 1 · none 2 · ok 3 · error 4. 오류의 알맹이는 오류 번호(`; error N 이름` 주석).
 * 잘못 꺼내면 트랩 16 · 17 · 18, `try` 는 오류면 그 자리에서 돌려준다.
 * 구조체: 값 하나 — 선언된 바이트 배치의 **주소**. 지역마다 · 구조체를 짓는 명령마다 자리(slot) 하나를 들머리에서 잡고, 담기는 바이트 복사다.
 * 결과가 구조체면 부르는 쪽이 준 첫 주소(깊이 다음)에 채운다. 구조체의 `mut_ref` 입력은 부르는 쪽 자리의 주소 그대로다. `void` 결과는 0.
 * 나눗셈 · 시프트 · `requires`/`ensures` · `panic` 의 트랩도 낸다(VM 의 판정 그대로). 그 밖은 내지 않고 `; skipped <이름>: <까닭>` 한 줄을 적는다 — 조용히 빠뜨리지 않는다.
 * 정수 폭: 값은 모두 i64 에 «그 타입의 꼴»(부호 없으면 0 확장, 있으면 부호 확장)로 둔다. 좁은 덧 · 뺄 · 곱은 64 비트 넘침이거나 타입
 * 범위 밖이면 트랩, `wrap_*` 은 그 폭으로 자른다. `narrow` · `cast` 는 VM 의 «들어가는가» 와 같은 셈.
 * 범위: VM 처럼 타입 범위(`ptype`)는 프로그램 입구(밖에서 부르는 `<이름>`)에서, 선언한 범위(`prng`)는 입구와 증명되지 않은 부름
 * 자리에서 잰다. `bool` 의 타입 범위는 0 · 1 이다.
 * 부름의 대상도 낼 수 있어야 한다(못 내는 것을 부르면 부르는 쪽도 건너뛴다 — 고정점).
 * 깊이: C 뒤끝과 같은 셈(`low_depth_solve`)이 «세라» 는 op 은 `<이름>$d(깊이, 값들…)` 로 내고 들머리에서 깊이 + 1 > 128 이면 트랩,
 * 밖에서 부르는 `<이름>(값들…)` 은 깊이 0 으로 그것을 부른다(깊이를 세지 않아도 타입 범위가 있으면 `<이름>$r` 과 입구로 나눈다). 같은 이름의 op 이 둘이면 기호 뒤에 `$<번호>` 를 붙인다.
 *
 * 액터 · 태스크 · 통로(`low_gir_act.h` · 실행 때 조각은 `low_gir_sched.gir`, W-20261231-1906): 셋 다 값 하나 — 힙 덩이의 **주소**이고 0 은 빈 주소다.
 * 나중에 불리는 op 은 `<이름>$a(실은 값, 답의 자리, 상태)` 껍데기를 갖는다. 갈아타기는 lowend 의 `newctx` · `swapctx` 로 한다.
 *
 * 내는 법: `low_struct` 가 되살린 토큰 목록을 걸으며 값에 이름을 붙인다.
 *   · 모든 값은 i64 다(견줌의 i1 은 곧바로 넓힌다).
 *   · 변수 = 지역 · 스택 자리. 영역 밖으로는 **가는 곳에서 살아 있는 것 전부**를 결과로 나른다(B7-1 이 줄인다) + 상태 하나.
 *   · 루프 = `loop (머리에서 살아 있는 것) { block { 몸 } next }` — 되돌아가기는 그 block 을 나가는 것이다. */
#include <string.h>
#include <math.h>
#include "low_gir_io.h"
#include "low_gir_rt_blob.h"
#define GIR_RT_N (sizeof GIR_RT / sizeof GIR_RT[0])
/* Windows: 아래 C 함수와 조각 몇의 자리에 `kernel32.dll` 로 지은 것을 놓는다(`low_gir_win.gir`, W-20270101-1139). 그래서 지은 프로그램은 C 라이브러리가 필요 없다 */
#include "low_gir_win_blob.h"
#define GIR_WIN_N (sizeof GIR_WIN / sizeof GIR_WIN[0])
/* 실행 때 조각이 C 에서 빌리는 함수의 꼴 */
static const struct { const char *name, *decl; } GIR_CFN[] = {
    {"write", "(i32, ptr, i64, st) -> (i64, st)"}, {"strlen", "(ptr, st) -> (i64, st)"}, {"fflush", "(ptr, st) -> (i32, st)"},
    {"memmove", "(ptr, ptr, i64, st) -> (ptr, st)"}, {"__errno_location", "(st) -> (ptr, st)"}, {"poll", "(ptr, i64, i32, st) -> (i32, st)"},
    {"read", "(i32, ptr, i64, st) -> (i64, st)"}, {"open", "(ptr, i32, i32, st) -> (i32, st)"}, {"close", "(i32, st) -> (i32, st)"},
    {"lseek", "(i32, i64, i32, st) -> (i64, st)"}, {"calloc", "(i64, i64, st) -> (ptr, st)"}, {"free", "(ptr, st) -> (st)"},
    {"opendir", "(ptr, st) -> (ptr, st)"}, {"readdir", "(ptr, st) -> (ptr, st)"}, {"closedir", "(ptr, st) -> (i32, st)"},
    {"statx", "(i32, ptr, i32, i32, ptr, st) -> (i32, st)"}, {"mkdir", "(ptr, i32, st) -> (i32, st)"}, {"remove", "(ptr, st) -> (i32, st)"},
    {"rename", "(ptr, ptr, st) -> (i32, st)"}, {"clock_gettime", "(i32, ptr, st) -> (i32, st)"}, {"nanosleep", "(ptr, ptr, st) -> (i32, st)"},
    {"localtime_r", "(ptr, ptr, st) -> (ptr, st)"}, {"malloc", "(i64, st) -> (ptr, st)"}, {"realloc", "(ptr, i64, st) -> (ptr, st)"},
    {"socketpair", "(i32, i32, i32, ptr, st) -> (i32, st)"}, {"send", "(i32, ptr, i64, i32, st) -> (i64, st)"}, {"getrandom", "(ptr, i64, i32, st) -> (i64, st)"}, {"recv", "(i32, ptr, i64, i32, st) -> (i64, st)"},
    {"socket", "(i32, i32, i32, st) -> (i32, st)"}, {"setsockopt", "(i32, i32, i32, ptr, i32, st) -> (i32, st)"}, {"bind", "(i32, ptr, i32, st) -> (i32, st)"},
    {"listen", "(i32, i32, st) -> (i32, st)"}, {"getsockname", "(i32, ptr, ptr, st) -> (i32, st)"}, {"connect", "(i32, ptr, i32, st) -> (i32, st)"},
    {"accept", "(i32, ptr, ptr, st) -> (i32, st)"}, {"getaddrinfo", "(ptr, ptr, ptr, ptr, st) -> (i32, st)"}, {"freeaddrinfo", "(ptr, st) -> (st)"},
    {"getenv", "(ptr, st) -> (ptr, st)"}, {"atoi", "(ptr, st) -> (i32, st)"}, {"sysconf", "(i32, st) -> (i64, st)"},
    {"pthread_create", "(ptr, ptr, ptr, ptr, st) -> (i32, st)"}, {"pthread_detach", "(i64, st) -> (i32, st)"}, {"pthread_mutex_lock", "(ptr, st) -> (i32, st)"},
    {"pthread_mutex_unlock", "(ptr, st) -> (i32, st)"}, {"pthread_mutex_trylock", "(ptr, st) -> (i32, st)"}, {"pthread_cond_wait", "(ptr, ptr, st) -> (i32, st)"},
    {"pthread_cond_signal", "(ptr, st) -> (i32, st)"},
    {"pipe", "(ptr, st) -> (i32, st)"}, {"posix_spawn_file_actions_init", "(ptr, st) -> (i32, st)"}, {"posix_spawn_file_actions_destroy", "(ptr, st) -> (i32, st)"},
    {"posix_spawn_file_actions_addopen", "(ptr, i32, ptr, i32, i32, st) -> (i32, st)"}, {"posix_spawn_file_actions_adddup2", "(ptr, i32, i32, st) -> (i32, st)"},
    {"posix_spawn_file_actions_addclose", "(ptr, i32, st) -> (i32, st)"}, {"posix_spawnp", "(ptr, ptr, ptr, ptr, ptr, ptr, st) -> (i32, st)"},
    {"fcntl", "(i32, i32, i32, st) -> (i32, st)"}, {"waitpid", "(i32, ptr, i32, st) -> (i32, st)"}, {"kill", "(i32, i32, st) -> (i32, st)"},   /* `fcntl` 은 가변인자다 — `open` 과 같은 까닭으로 옳다(low_gir_io.h) */
};
#define GIR_CFN_N (sizeof GIR_CFN / sizeof GIR_CFN[0])
#include "low_mem.h"
#include "low_fmt.h"
#include "low_ir.h"
#include "low_cfg.h"
#include "low_live.h"
#include "low_struct.h"
#include "low_depth.h"
#include "low_kind.h"
#include "low_cbe_priv.h"      /* 도구가 넣은 멈춤의 글 */

/* 타입이 **낱말 하나**인 정수 · 참거짓인가 — `slice u64` · `u64 range …` 는 아니다. */
static bool gir_scalar(const low_cst_t *f, proven_size_t s, proven_size_t e) {
    if (e != s + 1 || s >= f->nkids || f->kids[s]->kind != LOW_CST_ATOM) return false;
    proven_u8str_view_t w = f->kids[s]->tok.lex;
    static const char *const ok[] = { "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "idiff", "bool" };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
        if (w.size == strlen(ok[i]) && !memcmp(w.ptr, ok[i], w.size)) return true;
    return false;
}

/* 값의 꼴 — 0 = 스칼라, 그 밖 = 슬라이스: 아래 4 비트 = 원소 바이트 수, 16 = 부호 있음. -1 = 아직 모름. */
#define GIR_K(esz, sg) ((int)(esz) | ((sg) ? 16 : 0))
#define GIR_KSZ(k) (((unsigned)(k) & 15u) == 3u ? 16u : (unsigned)(k) & 15u)      /* 아래 4 비트 3 = 16 바이트(`u128` · `i128`) */
/* 구조체 값의 꼴 — 선언된 바이트 배치를 가리키는 **주소 하나**. 0x100 + 구조체 번호. */
#define GIR_ST(si) (0x100 + (int)(si))
#define GIR_OPT  0x40        /* 정수 · 빈 값을 담은 `option` · `result` — 값 둘: 알맹이와 **태그**. 태그는 VM · C 와 같다: some 1 · none 2 · ok 3 · error 4 */
#define GIR_ROPT 0x41        /* `result (option 정수)` — 같은 값 둘, 태그는 error 4 · ok(none) 5 · ok(some) 6 (안의 태그 = 7 - 태그) */
#define GIR_FLT  0x42        /* 실수 — `f32` 도 값은 f64 로 나르고(VM 과 같다) 셈마다 f32 로 깎는다 */
#define GIR_OPTF 0x43        /* 실수를 담은 `option` · `result` — GIR_OPT 와 같되 알맹이가 f64 의 비트다 */
#define GIR_W128 0x44        /* 128 비트 정수 — `i128` 값 하나. 부호는 낱말이 안다 (`low_gir_w128.h`) */
#define GIR_OPTW 0x45        /* 그것을 담은 `option` · `result` — GIR_OPT 와 같되 알맹이가 i128 이다 */
#define GIR_OSL(k) (0x80 | (k))   /* 조각을 담은 `option` · `result` — 조각과 같은 값 둘(길이 · 주소). 길이 -1 = none, `result` 의 오류 e 는 -1 - e */
#define GIR_RSL(k) (0xC0 | (k))
#define GIR_OST(si) (0x100000 + (int)(si))   /* 구조체를 담은 `option` · `result` — 0(있다) · -1(none) · -1 - e 하나와, 구조체처럼 제 자리(slot)의 주소 */
#define GIR_RST(si) (0x200000 + (int)(si))
static bool gir_is_struct(int k) { return k >= 0x100 && k < 0x100000; }   /* 지역의 구조체는 **그 지역의 자리**(슬롯)에 산다 — 담기는 바이트 복사다. 주소는 바뀌지 않는다 */
#define GIR_SST(si) (0x400000 + (int)(si))   /* 구조체의 조각 — 원소는 그 자리의 주소다 */
#define GIR_SRW(rb, k) (0x10000000 | ((int)(rb) << 6) | (k))   /* 줄(배열)의 조각 — 줄의 바이트 수와 칸의 꼴. 원소는 그 줄의 조각이다 */
static bool gir_is_sst(int k) { return k >= 0x400000 && k < 0x10000000; }
static bool gir_is_srw(int k) { return k >= 0x10000000; }
static bool gir_is_slice(int k) { return (k > 0 && k < GIR_OPT) || k >= 0x400000; }
static bool gir_is_opt(int k) { return k == GIR_OPT || k == GIR_OPTF || k == GIR_OPTW; }
static bool gir_is_tag(int k) { return gir_is_opt(k) || k == GIR_ROPT; }
static bool gir_is_osl(int k) { return k >= 0x80 && k < 0xC0; }
static bool gir_is_rsl(int k) { return k >= 0xC0 && k < 0x100; }
static bool gir_is_len(int k) { return gir_is_slice(k) || (k >= 0x80 && k < 0x100); }   /* (길이, 주소) */
static bool gir_is_boxst(int k) { return k >= 0x100000 && k < 0x300000; }
/* 벡터 · 마스크 — 원소 바이트 | 레인 수 << 4 | 표식. 값은 레인 타입 하나다(`low_gir_vec.h`). */
#define GIR_VBASE 0x300000
#define GIR_VFLT  0x200
#define GIR_VSGN  0x400
#define GIR_VMASK 0x800
#define GIR_VESZ(k) ((unsigned)(k) & 15u)
#define GIR_VN(k)   (((unsigned)(k) >> 4) & 31u)
static bool gir_is_lanes(int k) { return k >= GIR_VBASE && k < 0x380000; }
/* 가리키는 값 — 주소 하나, 0 이면 아직 아무것도 안 가리킨다. 액터(상태의 주소) · 태스크의 손잡이 · 통로(뒤의 둘은 무엇을 담는지를 표의 번호로). */
#define GIR_ACT(si) (0x380000 + (int)(si))
#define GIR_JOB(e)  (0x3A0000 + (int)(e))
#define GIR_CHAN(e) (0x3B0000 + (int)(e))      /* 0 = 아직 모른다 */
static bool gir_is_ref(int k) { return k >= 0x380000 && k < 0x400000; }
static bool gir_is_act(int k) { return k >= 0x380000 && k < 0x3A0000; }
static bool gir_is_job(int k) { return k >= 0x3A0000 && k < 0x3B0000; }
static bool gir_is_chan(int k) { return k >= 0x3B0000 && k < 0x3C0000; }
static int g_elk[256];
static unsigned g_nelk = 1;
static int gir_elk(int k) {      /* 담는 것의 꼴 → 표의 번호, 못 담으면 -1 */
    if (k < 0 || gir_is_lanes(k)) return -1;
    for (unsigned i = 1; i < g_nelk; i++) if (g_elk[i] == k) return (int)i;
    if (g_nelk == 256) return -1;
    g_elk[g_nelk] = k;
    return (int)g_nelk++;
}
static int gir_elof(int k) { return (k & 0xffff) ? g_elk[k & 0xffff] : -1; }
static bool gir_is_mask(int k) { return gir_is_lanes(k) && (k & GIR_VMASK); }
static bool gir_is_vec(int k) { return gir_is_lanes(k) && !(k & GIR_VMASK); }
static int gir_maskof(int k) { return (k & ~(GIR_VFLT | GIR_VSGN)) | GIR_VMASK; }
static int gir_vkindof(unsigned n, unsigned e, bool f, bool sg) {
    return n < 1 || n > 16 || (n & (n - 1)) || (e != 1 && e != 2 && e != 4 && e != 8) || (f && e < 4) || n * e > 16 ? -2 : (int)(GIR_VBASE | e | n << 4 | (f ? GIR_VFLT : sg ? GIR_VSGN : 0));
}
static const char *gir_lty(int k);
static int gir_stk(const low_ir_t *ir, long si) { return ir->structs[si].is_actor_state ? GIR_ACT(si) : GIR_ST(si); }
static long gir_base(int k) { return gir_is_struct(k) ? k - 0x100 : gir_is_act(k) ? k - 0x380000 : -1; }   /* 칸을 가진 것의 구조체 번호 */
static proven_size_t gir_sidx(int k) { return (proven_size_t)(k & 0xfffff) - (k < 0x100000 ? 0x100 : 0); }
static bool gir_is_pair(int k) { return k > 0 && k != GIR_FLT && k != GIR_W128 && !gir_is_struct(k) && !gir_is_boxst(k) && !gir_is_lanes(k) && !gir_is_ref(k); }   /* 가지를 건너 나를 때 값이 둘인가 */
static const char *gir_k1ty(int k) { return gir_is_struct(k) || gir_is_ref(k) ? "ptr" : k == GIR_FLT ? "f64" : k == GIR_W128 || k == GIR_OPTW ? "i128" : gir_is_lanes(k) ? gir_lty(k) : "i64"; }   /* 첫 값의 타입 */
static const char *gir_k2ty(int k) { return gir_is_tag(k) ? "i64" : "ptr"; }
/* 알맹이 꼴 → 그것을 담은 `option`(ok 거짓) · `result` 의 꼴, 이 단계가 못 나르면 -2 */
static int gir_wrapk(int k, bool ok) {
    if (k == -1) return -1;
    if (k == 0) return GIR_OPT;
    if (k == GIR_FLT) return GIR_OPTF;
    if (k == GIR_W128) return GIR_OPTW;
    if (gir_is_slice(k) && k < GIR_OPT) return ok ? GIR_RSL(k) : GIR_OSL(k);
    if (gir_is_struct(k)) return ok ? GIR_RST(gir_sidx(k)) : GIR_OST(gir_sidx(k));
    return ok && k == GIR_OPT ? GIR_ROPT : -2;
}
static int gir_wrapk_if(int k, bool checked) { return checked ? gir_wrapk(k, false) : k; }
/* 꺼낸 것의 꼴 — `ok` 는 `result` 에서, 아니면 `option` 에서 */
static int gir_unwrapk(int k, bool ok) {
    if (k == -1) return -1;
    if (k == GIR_OPT) return 0;
    if (k == GIR_OPTF) return GIR_FLT;
    if (k == GIR_OPTW) return GIR_W128;
    if (ok ? gir_is_rsl(k) : gir_is_osl(k)) return k & 0x3f;
    if (gir_is_boxst(k) && (k >= 0x200000) == ok) return GIR_ST(gir_sidx(k));
    return ok && k == GIR_ROPT ? GIR_OPT : -2;
}

/* 받는 구조체인가: 모든 칸이 크기 있는 값이고 그림자가 아닌 것 */
static bool gir_viewable(const low_ir_t *ir, proven_size_t si) { return si < ir->nstructs && ir->structs[si].viewable && !ir->structs[si].is_shadow; }
/* 바이트 배치가 없는 구조체(슬라이스 · `option` · 열거 칸이 있는 것)에는 이 뒤끝의 배치를 준다: 칸마다 8 의 배수 자리, 값 둘인 꼴은 두 낱말.
 * 프로그램은 이 배치를 볼 수 없다(`view` 도 `encode` 도 되지 않는다). 칸 하나라도 못 나르면 그 구조체를 통째로 나르지 않는다. */
typedef struct { signed char st; unsigned total; unsigned *off; int *kind; } gir_lay;   /* st: 0 안 봤다 · 1 된다 · -1 안 된다 · 2 보는 중 */
static bool gir_is(proven_u8str_view_t w, const char *t);
static gir_lay *g_lay;
static const low_parse_result_t *g_lay_pr;
static const gir_lay *gir_native(const low_ir_t *ir, proven_size_t si);
static bool gir_struct_ok(const low_ir_t *ir, proven_size_t si) { return gir_viewable(ir, si) || gir_native(ir, si); }
static unsigned gir_total(const low_ir_t *ir, proven_size_t si) { const gir_lay *l = gir_native(ir, si); return l ? l->total : ir->structs[si].total; }
/* 읽을 수 있는 칸: 1·2·4·8 바이트 정수와 bool, 안에 든 구조체. 그 밖이면 NULL. */
static const low_ir_sfield_t *gir_field(const low_ir_t *ir, proven_size_t si, proven_u8str_view_t name) {
    static const char *const ok[] = { "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "idiff", "bool" };
    const low_ir_struct_t *g = &ir->structs[si];
    for (proven_size_t i = 0; i < g->nf; i++) {
        const low_ir_sfield_t *f = &g->f[i];
        if (!proven_u8str_view_eq(f->name, name)) continue;
        if (gir_native(ir, si)) return f;
        if (f->boxed || f->arrn || f->slmeta || f->bxself || f->ename.size || f->perm == FP_WO) return NULL;
        if (f->sidx >= 0) return !ir->structs[f->sidx].is_actor_state && gir_struct_ok(ir, (proven_size_t)f->sidx) ? f : NULL;
        if (f->flt) return !f->be && (f->size == 4 || f->size == 8) ? f : NULL;
        if (f->size == 16 && (gir_is(f->cname, "u128") || gir_is(f->cname, "i128"))) return f;
        if (f->size != 1 && f->size != 2 && f->size != 4 && f->size != 8) return NULL;
        if (f->rg.has && !f->rg.nw) return f;               /* `range` 칸 — 폭과 부호는 칸이 안다 */
        for (size_t k = 0; k < sizeof ok / sizeof ok[0]; k++)
            if (f->cname.size == strlen(ok[k]) && !memcmp(f->cname.ptr, ok[k], f->cname.size)) return f;
        return NULL;
    }
    return NULL;
}
/* 조각의 원소: 바이트 수와, 읽은 것의 꼴 */
static unsigned gir_esz(const low_ir_t *ir, int k) {
    return gir_is_sst(k) ? (unsigned)ir->structs[k - 0x400000].total : gir_is_srw(k) ? (unsigned)(k >> 6) & 0x3fffffu : GIR_KSZ(k);
}
static int gir_ekind(int k) { return gir_is_sst(k) ? GIR_ST(k - 0x400000) : gir_is_srw(k) ? k & 0x3f : (k & 32) ? GIR_FLT : GIR_KSZ(k) == 16 ? GIR_W128 : 0; }
static int gir_fkind(const low_ir_t *ir, proven_size_t si, const low_ir_sfield_t *f) {
    const gir_lay *l = gir_native(ir, si);
    if (l) return l->kind[f - ir->structs[si].f];
    return f->sidx >= 0 ? GIR_ST(f->sidx) : f->flt ? GIR_FLT : f->size == 16 ? GIR_W128 : 0;
}   /* 칸의 값의 꼴 */
static unsigned gir_foff(const low_ir_t *ir, proven_size_t si, const low_ir_sfield_t *f) {
    const gir_lay *l = gir_native(ir, si);
    return l ? l->off[f - ir->structs[si].f] : f->off;
}
/* 타입 보기(`IRW_VARRAY`)가 말하는 조각의 꼴, 이 단계가 못 나르면 -2 */
static int gir_viewk(const low_ir_t *ir, proven_i64 a) {
    const int esz = (int)(a & 0xff), k = (esz == 16 ? 3 : esz) | ((a & IR_FLT_BIT) ? 32 : (a & IR_SGN_BIT) ? 16 : 0);
    if (a & IR_ROW_BIT) {
        const long long rb = (long long)(((proven_u64)a >> 32) & 0xffffffu);
        return (a & IR_ROWSUB_MASK) || rb < 1 || rb >= 0x200000 || (esz != 1 && esz != 2 && esz != 4 && esz != 8 && esz != 16) ? -2 : GIR_SRW(rb, k);
    }
    if (a & IR_STRUCT_BIT) {
        const proven_size_t si = (proven_size_t)((a >> 20) & IR_SIDX_MASK);
        return gir_viewable(ir, si) && ir->structs[si].total ? GIR_SST(si) : -2;
    }
    return esz == 1 || esz == 2 || esz == 4 || esz == 8 || esz == 16 ? k : -2;
}
static bool gir_field_bool(const low_ir_sfield_t *f) { return f->cname.size == 4 && !memcmp(f->cname.ptr, "bool", 4); }

/* 타입 낱말이 이 단계가 나르는 구조체면 그 번호, 아니면 -1. 같은 이름이 둘이면 고르지 않는다. */
static int gir_struct_named(const low_ir_t *ir, proven_u8str_view_t w) {
    for (int pass = 0; pass < 2; pass++) {      /* 적힌 이름 그대로, 없으면 모듈 이름을 뗀 것 */
        int hit = -1;
        for (proven_size_t i = 0; i < ir->nstructs; i++)
            if (!ir->structs[i].is_shadow && proven_u8str_view_eq(ir->structs[i].name, w)) { if (hit >= 0) return -1; hit = (int)i; }
        if (hit >= 0 && ir->structs[hit].is_actor_state && g_lay && g_lay[hit].st == 2) return hit;   /* 제 형(또는 서로)을 담는 액터의 상태 — 배치를 재는 중이다. 칸은 주소 하나라 배치가 필요 없다 */
        if (hit >= 0) return gir_struct_ok(ir, (proven_size_t)hit) && !ir->structs[hit].is_mmio ? hit : -1;
        proven_size_t dot = w.size;
        while (dot && w.ptr[dot - 1] != '.') dot--;
        if (!dot) return -1;
        w = (proven_u8str_view_t){ .ptr = w.ptr + dot, .size = w.size - dot };
    }
    return -1;
}

/* 머리에 적힌 타입 → 꼴. 못 나르면 -2. 괄호는 편다 — 머리 낱말이 묶음을 정한다. */
enum { GIR_TYW = 10 };
static bool gir_tywords(const low_cst_t *n, proven_u8str_view_t *w, int *k) {
    if (n->kind == LOW_CST_ATOM) { if (*k >= GIR_TYW) return false; w[(*k)++] = n->tok.lex; return true; }
    if (n->kind != LOW_CST_GROUP && n->kind != LOW_CST_FORM) return false;
    for (proven_size_t i = 0; i < n->nkids; i++) if (!gir_tywords(n->kids[i], w, k)) return false;
    return true;
}
static bool gir_is(proven_u8str_view_t w, const char *t) { return w.size == strlen(t) && !memcmp(w.ptr, t, w.size); }
/* 짐 없는 열거의 이름인가 — 값은 갈래의 순번 하나다. 같은 이름의 선언이 둘이면 둘 다 그래야 한다. */
static bool gir_enum_named(const low_parse_result_t *pr, proven_u8str_view_t w) {
    proven_size_t dot = w.size;
    while (dot && w.ptr[dot - 1] != '.') dot--;
    const proven_u8str_view_t leaf = { .ptr = w.ptr + dot, .size = w.size - dot };
    bool hit = false;
    for (proven_size_t i = 0; pr && i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        proven_size_t h = f && f->kind == LOW_CST_FORM && f->nkids && f->kids[0]->kind == LOW_CST_ATOM && gir_is(f->kids[0]->tok.lex, "export");
        if (!f || f->kind != LOW_CST_FORM || f->nkids < h + 3 || f->kids[h]->kind != LOW_CST_ATOM || !gir_is(f->kids[h]->tok.lex, "enum") ||
            f->kids[h + 1]->kind != LOW_CST_ATOM || !proven_u8str_view_eq(f->kids[h + 1]->tok.lex, leaf)) continue;
        const low_cst_t *b = f->kids[f->nkids - 1];
        if (b->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t q = 0; q < b->nkids; q++)
            if (b->kids[q]->kind != LOW_CST_FORM || b->kids[q]->nkids != 1 || b->kids[q]->kids[0]->kind != LOW_CST_ATOM) return false;
        hit = true;
    }
    return hit;
}
static int gir_tykind(const low_parse_result_t *pr, const low_ir_t *ir, const proven_u8str_view_t *w, int n, int *at) {
    static const struct { const char *w; int k; } el[] = { {"u8",1}, {"bool",1}, {"u16",2}, {"u32",4}, {"u64",8}, {"usize",8},
        {"i8",1|16}, {"i16",2|16}, {"i32",4|16}, {"i64",8|16}, {"idiff",8|16}, {"f32",4|32}, {"f64",8|32}, {"u128",3}, {"i128",3|16} };
    while (*at < n && gir_is(w[*at], "owned")) (*at)++;
    if (*at < n && gir_is(w[*at], "mut") && *at + 1 < n && gir_is(w[*at + 1], "slice")) (*at)++;
    if (*at >= n) return -2;
    const proven_u8str_view_t h = w[(*at)++];
    if (gir_is(h, "option")) return gir_wrapk(gir_tykind(pr, ir, w, n, at), false);
    if (*at < n && (gir_is(h, "task") || gir_is(h, "chan"))) {
        const bool none = gir_is(w[*at], "void");
        *at += none;
        const int e = gir_elk(none ? 0 : gir_tykind(pr, ir, w, n, at));
        return e < 0 ? -2 : gir_is(h, "task") ? GIR_JOB(e) : GIR_CHAN(e);
    }
    if (gir_is(h, "result")) {
        int k;
        if (*at < n && gir_is(w[*at], "void")) { (*at)++; k = 0; }
        else k = gir_tykind(pr, ir, w, n, at);
        if (*at >= n) return -2;
        (*at)++;                                /* 오류의 이름 */
        return gir_wrapk(k, true);
    }
    if (gir_is(h, "vec") && *at + 1 < n) {      /* `vec N T` · `vec T N` */
        const bool first = w[*at].size && w[*at].ptr[0] >= '0' && w[*at].ptr[0] <= '9';
        const proven_u8str_view_t num = w[*at + (first ? 0 : 1)], e = ir_base_word(pr, w[*at + (first ? 1 : 0)]);
        *at += 2;
        unsigned c = 0;
        for (proven_size_t i = 0; i < num.size; i++) { if (num.ptr[i] < '0' || num.ptr[i] > '9' || c > 99) return -2; c = c * 10 + (unsigned)(num.ptr[i] - '0'); }
        for (size_t i = 0; i < sizeof el / sizeof el[0]; i++) if (gir_is(e, el[i].w) && !gir_is(e, "bool")) return gir_vkindof(c, GIR_KSZ(el[i].k), (el[i].k & 32) != 0, (el[i].k & 16) != 0);
        return -2;
    }
    const bool sl = gir_is(h, "slice");
    if (sl && *at < n && gir_is(w[*at], "mut")) (*at)++;
    if (sl && *at >= n) return -2;
    long long row = 0;                          /* `slice array N T` · `slice array T N` — N 이 수로 적힌 한 겹만 */
    if (sl && gir_is(w[*at], "array") && *at + 2 < n) {
        const bool first = w[*at + 1].size && w[*at + 1].ptr[0] >= '0' && w[*at + 1].ptr[0] <= '9';
        const proven_u8str_view_t num = w[*at + (first ? 1 : 2)], e = ir_base_word(pr, w[*at + (first ? 2 : 1)]);
        *at += 3;
        for (proven_size_t i = 0; i < num.size; i++) { const int c = num.ptr[i]; if (c < '0' || c > '9' || row > 0xffff) return -2; row = row * 10 + (c - '0'); }
        for (size_t i = 0; row && i < sizeof el / sizeof el[0]; i++) if (gir_is(e, el[i].w)) return row * GIR_KSZ(el[i].k) < 0x200000 ? GIR_SRW(row * GIR_KSZ(el[i].k), el[i].k) : -2;
        return -2;
    }
    const proven_u8str_view_t h2 = sl ? w[(*at)++] : h, b = ir_base_word(pr, h2);
    for (size_t i = 0; i < sizeof el / sizeof el[0]; i++) if (gir_is(b, el[i].w)) return sl ? el[i].k : gir_ekind(el[i].k);
    if (gir_is(h2, "range")) {                  /* `range [τ] lo hi` — 두 끝은 하강이 재므로 여기서는 정수다 */
        if (sl) return -2;
        if (*at < n && w[*at].size && (w[*at].ptr[0] == 'u' || w[*at].ptr[0] == 'i')) (*at)++;
        *at += 2;
        return *at <= n ? 0 : -2;
    }
    const low_ir_rg_t rg = ir_rg_of_word(pr, h2);
    if (rg.has && !rg.nw) return sl ? rg.bits / 8 | (rg.sign ? 16 : 0) : 0;
    if (!sl && gir_enum_named(pr, h2)) return 0;
    const int si = gir_struct_named(ir, h2);
    return si < 0 ? -2 : !sl ? gir_stk(ir, si) : ir->structs[si].is_actor_state ? -2 : gir_viewable(ir, (proven_size_t)si) && ir->structs[si].total ? GIR_SST(si) : -2;
}
static int gir_type(const low_parse_result_t *pr, const low_ir_t *ir, const low_cst_t *f, proven_size_t s, proven_size_t e) {
    proven_u8str_view_t w[GIR_TYW];
    int n = 0, at = 0;
    for (proven_size_t i = s; i < e && i < f->nkids; i++) if (!gir_tywords(f->kids[i], w, &n)) return -2;
    const int k = gir_tykind(pr, ir, w, n, &at);
    return at == n ? k : -2;
}

static unsigned gir_ksize(const low_ir_t *ir, int k) {   /* 그 꼴의 값이 배치에서 차지하는 바이트(8 의 배수) */
    if (gir_is_struct(k)) return (gir_total(ir, gir_sidx(k)) + 7u) & ~7u;
    if (gir_is_boxst(k)) return 8u + ((gir_total(ir, gir_sidx(k)) + 7u) & ~7u);
    if (k == GIR_OPTW) return 24u;
    return gir_is_pair(k) || k == GIR_W128 ? 16u : 8u;
}
static const low_cst_t *gir_state_form(const low_cst_t *actor) {      /* 액터 선언의 `state do … end` */
    const low_cst_t *b = actor->kids[actor->nkids - 1];
    for (proven_size_t i = 0; b->kind == LOW_CST_BLOCK && i < b->nkids; i++)
        if (b->kids[i]->kind == LOW_CST_FORM && b->kids[i]->nkids >= 2 && b->kids[i]->kids[0]->kind == LOW_CST_ATOM && b->kids[i]->kids[0]->tok.kw == LOW_KW_STATE) return b->kids[i];
    return NULL;
}
static const gir_lay *gir_native(const low_ir_t *ir, proven_size_t si) {
    if (!g_lay || si >= ir->nstructs) return NULL;
    gir_lay *l = &g_lay[si];
    if (l->st == 1) return l;
    if (l->st) return NULL;
    const low_ir_struct_t *g = &ir->structs[si];
    l->st = -1;
    if (g->viewable || g->is_shadow || g->is_mmio || g->is_reserve || g->is_penum || g->canon || !g->nf) return NULL;
    const low_cst_t *decl = NULL;               /* 칸의 타입 글은 선언에만 있다. 같은 이름의 선언이 둘이면 고르지 않는다 */
    for (proven_size_t i = 0; g_lay_pr && i < g_lay_pr->nforms; i++) {
        const low_cst_t *f = g_lay_pr->forms[i];
        proven_size_t h = f && f->kind == LOW_CST_FORM && f->nkids && f->kids[0]->kind == LOW_CST_ATOM && gir_is(f->kids[0]->tok.lex, "export");
        if (!f || f->kind != LOW_CST_FORM || f->nkids < h + 3 || f->kids[h]->kind != LOW_CST_ATOM || !gir_is(f->kids[h]->tok.lex, g->is_actor_state ? "actor" : "struct") ||
            f->kids[h + 1]->kind != LOW_CST_ATOM || !proven_u8str_view_eq(f->kids[h + 1]->tok.lex, g->name)) continue;
        if (g->is_actor_state) f = gir_state_form(f);
        if (decl || !f) return NULL;
        decl = f;
    }
    if (!decl || decl->kids[decl->nkids - 1]->kind != LOW_CST_BLOCK) return NULL;
    const low_cst_t *body = decl->kids[decl->nkids - 1];
    l->st = 2;
    if (!l->off) l->off = (unsigned *)low_zalloc((size_t)g->nf, sizeof *l->off);
    if (!l->kind) l->kind = (int *)low_zalloc((size_t)g->nf, sizeof *l->kind);
    bool ok = l->off && l->kind;
    unsigned at = 0;
    for (proven_size_t q = 0; ok && q < g->nf; q++) {
        const low_ir_sfield_t *sf = &g->f[q];
        const low_cst_t *ff = NULL;
        for (proven_size_t i = 0; i < body->nkids && !ff; i++) {
            const low_cst_t *c = body->kids[i];
            if (c->kind == LOW_CST_FORM && c->nkids >= 2 && c->kids[0]->kind == LOW_CST_ATOM && proven_u8str_view_eq(c->kids[0]->tok.lex, sf->name)) ff = c;
        }
        const int k = !ff || sf->arrn || sf->bxself || sf->capkind ? -2 : gir_type(g_lay_pr, ir, ff, 1, ff->nkids);
        if (k < 0 || gir_is_lanes(k)) { ok = false; break; }
        l->kind[q] = k; l->off[q] = at;
        at += gir_ksize(ir, k);
    }
    l->total = at;
    l->st = ok ? 1 : -1;
    return ok ? l : NULL;
}

/* 이 def 의 머리 — 이름과 **모듈**이 같은 `fn`·`proc`(액터의 처리 코드면 그 액터의 몸 안에서). 둘 이상이면 NULL(어느 서명인지 모른다). */
static const low_cst_t *gir_form(const low_parse_result_t *pr, const low_ir_t *ir, const low_ir_def_t *d) {
    const low_cst_t *found = NULL;
    proven_u8str_view_t mod = { 0 };
    for (proven_size_t i = 0; pr && pr->forms && i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM || f->kids[1]->kind != LOW_CST_ATOM) continue;
        const low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE) { mod = f->kids[1]->tok.lex; continue; }
        const low_cst_t *const *in = &f, *b = f->kids[f->nkids - 1];
        proven_size_t n = 1;
        if (d->is_actor) {
            if (kw != LOW_KW_ACTOR || b->kind != LOW_CST_BLOCK || !proven_u8str_view_eq(f->kids[1]->tok.lex, ir->structs[d->param_sidx[0]].name)) continue;
            in = (const low_cst_t *const *)b->kids; n = b->nkids;
        }
        if (mod.size != d->owner_mod.size || (mod.size && !proven_u8str_view_eq(mod, d->owner_mod))) continue;
        for (proven_size_t q = 0; q < n; q++) {      /* `use x` · `test x` 는 op 이 아니다 */
            const low_cst_t *o = in[q];
            if (o->kind != LOW_CST_FORM || o->nkids < 2 || o->kids[0]->kind != LOW_CST_ATOM || o->kids[1]->kind != LOW_CST_ATOM ||
                (o->kids[0]->tok.kw != LOW_KW_FN && o->kids[0]->tok.kw != LOW_KW_PROC) || !proven_u8str_view_eq(o->kids[1]->tok.lex, d->name)) continue;
            if (found) return NULL;
            found = o;
        }
    }
    return found;
}

/* 프로그램으로 낼 때(`--emit-gir-program`)의 시작 op 이름. 그 op 은 `@main$op` 이 되고, `@main` 은 C 모양의 껍데기가 가진다
 * (`$` 는 사용자 이름에 못 온다 — 겹치지 않는다). NULL 이면 이름을 그대로 낸다. */
static const void *g_gir_entry_name;

/* `@이름[$번호][$d|$r]` — `[A-Za-z0-9_.$]` 밖의 글자가 있으면 `@"…"`(RFC-0004 D10). 이름은 낱말 토큰이라 `"` · `\\` 는 없다. */
static void gir_symbol(low_out_t *out, proven_u8str_view_t name, proven_size_t dup_no, bool twice, const char *tail) {
    bool plain = name.size > 0;
    for (proven_size_t i = 0; plain && i < name.size; i++) {
        const unsigned char c = (unsigned char)name.ptr[i];
        plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
    }
    low_putc(out, '@');
    if (!plain) low_putc(out, '"');
    low_write(out, name.ptr, name.size);
    if (name.ptr == g_gir_entry_name) low_puts(out, "$op");
    if (twice) low_fpf(out, "${}", PROVEN_ARG((size_t)dup_no));
    low_puts(out, tail);
    if (!plain) low_putc(out, '"');
}

/* op 하나에 대해 먼저 셈해 두는 것 */
typedef struct {
    const char     *why;          /* NULL = 낸다 */
    low_cfgraph_t   g;
    low_live_t      l;
    low_struct_t    s;
    bool            twice;        /* 같은 이름의 op 이 또 있다 */
    uint32_t        pk[LOW_MAX_PARAMS];  /* 매개변수의 꼴 */
    uint64_t        pmut;         /* `mut T` 로 받은 구조체 매개변수 — 부른 쪽의 자리를 그대로 고친다 */
    uint32_t       *kind;         /* 지역 → 꼴 (LOW_LIVE_STACK0 칸) */
    int            *bk;           /* 블록 × 스택 자리 → 그 블록에 들어올 때의 꼴 (`gir_kinds` 가 채운다) */
    int             rk;           /* 결과의 꼴: 0 정수(`void` 는 0) · 태그 꼴은 `(태그, 알맹이)` · 조각 꼴은 `(길이, 주소)` · 구조체(담은 것도)는 부르는 쪽이 준 첫 주소에 채운다 */
    bool            is_void;
    bool            refs;         /* 가리키는 값을 다룬다 — 빈 주소가 있어야 한다 */
    bool            shell;        /* 나중에 불린다 — 껍데기를 낸다(`gir_shells`) */
    int            *wk;           /* `none` · `error` 를 짓는 명령 → 그 값의 꼴 (`gir_kinds` 가 채운다) */
    uint32_t       *fst;          /* 구조체를 구조체 칸에 쓰는 명령 → 그 구조체 번호 + 1 (`gir_kinds` 가 채운다) */
} gir_op;
/* `low_gir_rt.gir` 에 적힌 청크의 수 — `low_ir.h` 가 바뀌면 그 파일도 고친다 */
static_assert(LOW_HEAP_CHUNK == 65536 && LOW_HEAP_CHUNK_MAX == 67108864 && LOW_FIXED_BYTES == 65536, "low_gir_rt.gir repeats these numbers");
/* 낸 몸이 쓰는 실행 때 조각 — 끝에 그것만 덧붙인다. */
typedef struct {
    bool argc, strlen_, write, lwwrite, lwarg, cffi, iofile, ioread, iowrite, ioopen, ioclose, ioseek, sbytes, memmove_, find;   /* cffi = C 함수를 부른다 */
    bool part[GIR_RT_N], cfn[GIR_CFN_N];   /* 쓰인 조각 · C 함수 */
    bool win[GIR_WIN_N];          /* 쓰인 Windows 조각 */
    bool *str;                    /* 쓰인 글 리터럴 */
    uint32_t ncert;               /* 적은 사실의 수 — `fact` 의 `cert` 번호 */
} gir_rt;
static bool gir_windows(void) { return !low_ir_target()->posix; }
static void gir_rt_part(gir_rt *rt, const char *names);
/* Windows 에 제 것이 있는 이름이면 그것을 쓴다 */
static bool gir_rt_win(gir_rt *rt, const char *p, size_t n) {
    for (size_t i = 0; gir_windows() && i < GIR_WIN_N; i++) {
        if (strlen(GIR_WIN[i].name) != n || memcmp(GIR_WIN[i].name, p, n)) continue;
        if (!rt->win[i]) { rt->win[i] = true; gir_rt_part(rt, GIR_WIN[i].needs); }
        return true;
    }
    return false;
}
/* 빈칸으로 나뉜 이름마다 */
static void gir_rt_cfn(gir_rt *rt, const char *names) {
    for (const char *p = names; *p; ) {
        const size_t n = strcspn(p, " ");
        if (gir_rt_win(rt, p, n)) { p += n + (p[n] == ' '); continue; }
        for (size_t i = 0; i < GIR_CFN_N; i++) if (strlen(GIR_CFN[i].name) == n && !memcmp(GIR_CFN[i].name, p, n)) rt->cfn[i] = true;
        p += n + (p[n] == ' ');
    }
}
static void gir_rt_part(gir_rt *rt, const char *names) {
    for (const char *p = names; *p; ) {
        const size_t n = strcspn(p, " ");
        const bool own = gir_rt_win(rt, p, n);
        for (size_t i = 0; !own && i < GIR_RT_N; i++) {
            if (rt->part[i] || strlen(GIR_RT[i].name) != n || memcmp(GIR_RT[i].name, p, n)) continue;
            rt->part[i] = true;
            gir_rt_cfn(rt, GIR_RT[i].cfn);
            gir_rt_part(rt, GIR_RT[i].needs);
        }
        p += n + (p[n] == ' ');
    }
}
/* 도우미를 부르기만 하는 낱말. in: `b` 바이트 조각 · `w` 8 바이트 수의 조각 · `i` 수 · `r` 뿌리의 번호(명령에 적힌 것). out: `i` 수 · `o` 수의 option · `s` 바이트 조각의 option · `v` 없음.
 * fn 이 없으면 조각의 이름과 같다. */
typedef struct { low_irw_t w; const char *in, *part, *fn; char out; } gir_leaf;
static const gir_leaf GIR_LEAF[] = {
    {IRW_ALLOCB, "ri", "take", NULL, 's'}, {IRW_GROWB, "rbi", "grow", NULL, 's'}, {IRW_OFFIN, "bb", "offin", NULL, 'i'},
    {IRW_RMARK, "r", "region", "open", 'i'}, {IRW_RRESET, "ri", "region", "reset", 'v'},
    {IRW_DOPEN, "b", "dopen", NULL, 'o'}, {IRW_DREAD, "ib", "dread", NULL, 'o'}, {IRW_DCLOSE, "i", "dclose", NULL, 'i'},
    {IRW_FTYPE, "b", "ftype_f", NULL, 'o'}, {IRW_LTYPE, "b", "ftype_l", NULL, 'o'}, {IRW_DMAKE, "b", "dmake", NULL, 'i'},
    {IRW_PREMOVE, "b", "premove", NULL, 'i'}, {IRW_PRENAME, "bb", "prename", NULL, 'i'},
    {IRW_TIMENOW, "", "now", NULL, 'i'}, {IRW_TIMESLEEP, "i", "sleep", NULL, 'i'}, {IRW_TIMELOCAL, "", "local", NULL, 'i'},
    {IRW_NPAIR, "", "npair", NULL, 'o'}, {IRW_NSEND, "ib", "nsend", NULL, 'o'}, {IRW_NRECV, "ib", "nrecv", NULL, 'o'}, {IRW_NCLOSE, "i", "nclose", NULL, 'i'},
    {IRW_NLISTEN, "i", "nlisten", NULL, 'o'}, {IRW_NPORT, "i", "nport", NULL, 'o'}, {IRW_NCONNECT, "ii", "nconnect", NULL, 'o'},
    {IRW_NACCEPT, "i", "naccept", NULL, 'o'}, {IRW_NRESOLVE, "b", "nresolve", NULL, 'o'},
    {IRW_PSPAWN, "b", "pspawn", NULL, 'o'}, {IRW_PREAD, "ib", "pread", NULL, 'o'}, {IRW_PPOLL, "i", "ppoll", NULL, 'o'}, {IRW_PWAIT, "i", "pwait", NULL, 'o'},
    {IRW_PKILL, "i", "pkill", NULL, 'i'}, {IRW_RANDBYTES, "b", "randb", NULL, 'i'},
    {IRW_RNEW, "bi", "rnew", NULL, 'o'}, {IRW_RREAD, "iib", "rread", NULL, 'o'}, {IRW_RWRITE, "iib", "rwrite", NULL, 'o'},
    {IRW_SHA256, "bb", "sha256", NULL, 'i'}, {IRW_SHA384, "bb", "sha384", NULL, 'i'}, {IRW_SHA512, "bb", "sha512", NULL, 'i'}, {IRW_CHACHA20, "bbbb", "chacha20", NULL, 'i'}, {IRW_POLY1305, "wb", "poly1305", NULL, 'i'},
    {IRW_AESCTR, "bbbb", "aes_ctr", NULL, 'i'}, {IRW_GHASH, "bbb", "ghash", NULL, 'i'}, {IRW_AESGCM, "bbbbbb", "aes_gcm", NULL, 'i'},
    {IRW_CHAPOLY, "bbwbb", "chacha_poly", NULL, 'i'},  {IRW_AESROUND, "bb", "aes_round", NULL, 'i'}, {IRW_AESLAST, "bb", "aes_last", NULL, 'i'},
};
/* Windows 에서 아직 내지 않는 것 — 까닭, 낼 수 있으면 NULL */
static const char *gir_not_windows(const gir_leaf *lf) {
    static const struct { const char *parts, *why; } no[] = {
        { " npair nsend nrecv nclose nlisten nport nconnect naccept nresolve ", "sockets (`cap net`) — this stage does not have them for Windows" },
        { " pspawn pread ppoll pwait pkill ", "child processes (`cap process`) — this stage does not have them for Windows" },
        { " rnew rread rwrite ", "a reactor, which waits for input — this stage does not have it for Windows" } };
    char key[32];
    low_bfmt(key, sizeof key, " {} ", proven_arg_cstr(lf->part));
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) if (strstr(no[i].parts, key)) return no[i].why;
    return NULL;
}
static const gir_leaf *gir_leaf_of(low_irw_t w) {
    for (size_t i = 0; i < sizeof GIR_LEAF / sizeof GIR_LEAF[0]; i++) if (GIR_LEAF[i].w == w) return &GIR_LEAF[i];
    return NULL;
}
typedef struct { const low_ir_t *ir; gir_op *op; bool *depth; gir_rt *rt; bool conc, restart; } gir_unit;   /* conc = 흐름이 여럿일 수 있다 · restart = 지켜보는 액터가 있다 */

/* C 를 부를 때의 폭 — C 뒤끝의 원형(`cbe_ctype` · `cbe_ret_ctype`)과 같다. 8 · 16 · 32 면 그 폭(부호는 16 을 더한다), 그 밖은 64. */
static unsigned gir_cparam(const low_ir_def_t *d, proven_size_t q) {
    const unsigned m = q < sizeof d->loc_meta / sizeof d->loc_meta[0] ? d->loc_meta[q] : 0;
    const unsigned b = m & 0xff;
    return (m & IR_TY_KNOWN) && (b == 8 || b == 16 || b == 32) ? b | ((m & IR_TY_SIGNED) ? 0x100u : 0) : 64;
}
static unsigned gir_cret(const low_ir_def_t *d) {   /* 0 = 이 단계가 받지 않는 결과 */
    static const struct { const char *n; unsigned w; } t[] = { { "i8", 0x108 }, { "u8", 8 }, { "i16", 0x110 }, { "u16", 16 }, { "i32", 0x120 },
        { "u32", 32 }, { "i64", 64 }, { "u64", 64 }, { "usize", 64 }, { "idiff", 64 } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (d->out_tyname.size == strlen(t[i].n) && !memcmp(d->out_tyname.ptr, t[i].n, d->out_tyname.size)) return t[i].w;
    return 0;
}
static bool gir_same_name(proven_u8str_view_t a, proven_u8str_view_t b) { return a.size == b.size && !memcmp(a.ptr, b.ptr, a.size); }

/* C 와 **값으로** 오가는 구조체(정본 §6.9.2 (4c)) — C 뒤끝이 `struct lw_sty_N` 을 내는 것과 같은 판정에, 배치가 C 의 자연스러운 배치인 것만.
 * 레지스터로 갈지 메모리로 갈지는 칸의 표를 읽고 lowend 가 정한다. */
static bool gir_cstruct_ok(const low_ir_t *ir, proven_size_t si) {
    if (!cbe_sty_ok(ir, si)) return false;
    const low_ir_struct_t *g = &ir->structs[si];
    unsigned at = 0, al = 1;
    for (proven_size_t q = 0; q < g->nf; q++) {
        const low_ir_sfield_t *f = &g->f[q];
        const bool in = !f->arrn && f->sidx >= 0;
        if (f->boxed || (f->slmeta && !f->arrn) || f->bxself || f->capkind || (f->arrn && f->sidx >= 0) || (in && !gir_cstruct_ok(ir, (proven_size_t)f->sidx))) return false;
        const unsigned e = in ? ir->structs[f->sidx].align : f->arrn ? f->arresz : f->size, n = in ? ir->structs[f->sidx].total : e * (f->arrn ? f->arrn : 1);
        if (!e || (e & (e - 1)) || e > 8) return false;
        at = (at + e - 1) & ~(e - 1);
        if (f->off != at) return false;
        at += n;
        if (e > al) al = e;
    }
    return g->nf && g->total == ((at + al - 1) & ~(al - 1)) && g->align <= al;
}
static void gir_cstruct_fields(low_out_t *out, const low_ir_t *ir, proven_size_t si, unsigned base, bool *more) {
    for (proven_size_t q = 0; q < ir->structs[si].nf; q++) {
        const low_ir_sfield_t *f = &ir->structs[si].f[q];
        if (!f->arrn && f->sidx >= 0) { gir_cstruct_fields(out, ir, (proven_size_t)f->sidx, base + f->off, more); continue; }
        const bool flt = f->arrn ? (f->arrmeta & IR_FLT_BIT) != 0 : f->flt;
        low_fpf(out, "{}{}: {}{}", proven_arg_cstr(*more ? ", " : ""), PROVEN_ARG(base + (unsigned)f->off), proven_arg_cstr(flt ? "f" : "i"), PROVEN_ARG((unsigned)(f->arrn ? f->arresz : f->size) * 8u));
        if (f->arrn) low_fpf(out, "({})", PROVEN_ARG((unsigned)f->arrn));
        *more = true;
    }
}
static bool gir_c_export(const gir_unit *u, proven_size_t di);
static void gir_cstructs(const gir_unit *u, low_out_t *out) {
    for (proven_size_t si = 0; si < u->ir->nstructs; si++) {
        bool used = false;
        for (proven_size_t i = 0; i < u->ir->ndefs && !used; i++) {
            if (u->op[i].why || !(u->ir->defs[i].is_extern || gir_c_export(u, i))) continue;
            used = u->op[i].rk == GIR_ST(si);
            for (proven_size_t q = 0; q < u->ir->defs[i].nparams && q < LOW_MAX_PARAMS; q++) used = used || (int)u->op[i].pk[q] == GIR_ST(si);
        }
        if (!used) continue;
        bool more = false;
        low_fpf(out, "\nstruct @lw$C{} {{ ", PROVEN_ARG((size_t)si));
        gir_cstruct_fields(out, u->ir, si, 0, &more);
        low_fpf(out, " }} size={} align={}\n", PROVEN_ARG((unsigned)u->ir->structs[si].total), PROVEN_ARG((unsigned)u->ir->structs[si].align));
    }
}

/* C 에 몸이 있는 op 가운데 이 단계가 부를 수 있는 것: 정수 · `f64` · 구조체(값으로) · 정수 조각(포인터 + 개수) · 권한(안 넘어간다), 결과는 정수 · `f64` · 구조체. */
static const char *gir_extern_head(const low_ir_t *ir, const low_ir_def_t *d, gir_op *o) {
    if (d->is_variadic) return "a variadic C function";
    if (d->link_lib.size) return "a C function from a library named with `from`";
    if (d->out_sidx1 && !d->out_ptr) {
        if (!gir_cstruct_ok(ir, d->out_sidx1 - 1u)) return "a C result that is a struct with a layout C does not have";
        o->rk = GIR_ST(d->out_sidx1 - 1);
    } else if (!d->out_ptr && proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("f64"))) o->rk = GIR_FLT;
    else if (d->out_ptr || !gir_cret(d)) return "a C result that is not an integer, an `f64` or a struct";
    for (proven_size_t q = 0; q < d->nparams; q++) {
        if (q >= LOW_MAX_PARAMS) return "too many parameters";
        if ((d->param_cap >> q) & 1u) continue;
        if ((d->param_uptr >> q) & 1u || (d->param_ufn >> q) & 1u || (d->param_cstr >> q) & 1u || (d->param_f32 >> q) & 1u)
            return "a C parameter that is not an integer, an `f64`, a struct or a slice";
        if (gir_is_struct((int)o->pk[q])) {
            if (((o->pmut >> q) & 1u) || !gir_cstruct_ok(ir, gir_sidx((int)o->pk[q]))) return "a C parameter that is a struct with a layout C does not have";
            continue;
        }
        if (o->pk[q] && o->pk[q] != GIR_FLT && !gir_is_slice((int)o->pk[q])) return "a C parameter that is not an integer, an `f64`, a struct or a slice";
    }
    if (gir_same_name(d->link_name, proven_u8str_view_from_cstr("main"))) return "a C function named `main`";
    return NULL;
}
/* 같은 C 이름을 두 op 이 적으면 선언(폭 · 개수)이 같아야 한다. */
static bool gir_extern_same(const gir_unit *u, proven_size_t a, proven_size_t b) {
    const low_ir_def_t *x = &u->ir->defs[a], *y = &u->ir->defs[b];
    if (gir_cret(x) != gir_cret(y) || u->op[a].rk != u->op[b].rk) return false;
    proven_size_t i = 0, j = 0;
    for (;;) {
        while (i < x->nparams && ((x->param_cap >> i) & 1u)) i++;
        while (j < y->nparams && ((y->param_cap >> j) & 1u)) j++;
        if (i >= x->nparams || j >= y->nparams) return i >= x->nparams && j >= y->nparams;
        const bool sx = gir_is_slice((int)u->op[a].pk[i]), sy = gir_is_slice((int)u->op[b].pk[j]);
        if (sx != sy || (!sx && (u->op[a].pk[i] != u->op[b].pk[j] || gir_cparam(x, i) != gir_cparam(y, j)))) return false;
        i++; j++;
    }
}
static void gir_cty(low_out_t *out, unsigned w, bool decl) {
    low_fpf(out, "i{}", PROVEN_ARG(w & 0xff));
    if (decl && (w & 0xff) < 32) low_puts(out, (w & 0x100) ? " sext" : " zext");
}
static void gir_extern_decls(const gir_unit *u, low_out_t *out) {
    for (proven_size_t i = 0; i < u->ir->ndefs; i++) {
        const low_ir_def_t *d = &u->ir->defs[i];
        if (!d->is_extern || u->op[i].why) continue;
        bool seen = false;
        for (proven_size_t j = 0; j < i && !seen; j++)
            seen = u->ir->defs[j].is_extern && !u->op[j].why && gir_same_name(u->ir->defs[j].link_name, d->link_name);
        if (seen) continue;
        low_puts(out, "\nextern ");
        gir_symbol(out, d->link_name, 0, false, "");
        low_putc(out, '(');
        const int rk = u->op[i].rk;
        if (gir_is_struct(rk)) low_fpf(out, "ptr sret @lw$C{}, ", PROVEN_ARG((size_t)gir_sidx(rk)));
        for (proven_size_t q = 0; q < d->nparams; q++) {
            if ((d->param_cap >> q) & 1u) continue;
            const int k = (int)u->op[i].pk[q];
            if (gir_is_slice(k)) low_puts(out, "ptr, i64");
            else if (gir_is_struct(k)) low_fpf(out, "ptr byval @lw$C{}", PROVEN_ARG((size_t)gir_sidx(k)));
            else if (k == GIR_FLT) low_puts(out, "f64");
            else gir_cty(out, gir_cparam(d, q), true);
            low_puts(out, ", ");
        }
        low_puts(out, "st) -> (");
        if (rk == GIR_FLT) low_puts(out, "f64");
        else if (!gir_is_struct(rk)) gir_cty(out, gir_cret(d), true);
        low_puts(out, gir_is_struct(rk) ? "st)\n" : ", st)\n");
    }
}


/* 입구에서 잴 타입 범위가 있는가. 아래 · 위가 i64 전부면 잴 것이 없고, 64 비트 부호 없는 타입(`[0, INT64_MAX]` 로 적혀 있다)의
 * 위쪽 절반은 i64 에서 음수로 보이지만 바른 값이다 — VM(low_vm.c 의 `u64p_`)과 같이 재지 않는다. */
static bool gir_typed(const low_ir_def_t *d, proven_size_t q) {
    if (q >= LOW_MAX_PARAMS || !d->ptype[q].has_rng) return false;
    if (d->ptype[q].rlo == INT64_MIN && d->ptype[q].rhi == INT64_MAX) return false;
    return !(((d->param_u64 >> q) & 1u) && d->ptype[q].rlo == 0 && d->ptype[q].rhi == INT64_MAX);
}
static bool gir_ranged(const low_ir_def_t *d) {
    if (d->param_boolel || d->param_struct) return true;   /* `slice bool` · 구조체의 bool 칸 — 입구가 잰다 */
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) if (d->param_selem[q] || gir_typed(d, q) || d->prng[q].has_rng) return true;
    return false;
}
/* C 가 원형 그대로 부를 수 있는 내보낸 op 인가 — 결과가 수나 구조체 하나이고 매개변수가 수 · 구조체 · 조각 · 권한뿐이다. 그 이름에는 `export` 를 적는다
 * (lowend 의 요청 2026-12-28): 표가 없으면 뒤끝은 모든 함수를 밖에서 부른다고 보고 다 남긴다. `option` 이나 배치가 C 와 다른 구조체가 오가는 op 은
 * C 의 부름 규약과 모양이 달라 적지 않는다 — C 뒤끝도 그런 op 에는 심볼을 내지 않거나 다른 서명을 낸다. */
static bool gir_c_export(const gir_unit *u, proven_size_t di) {
    const low_ir_def_t *d = &u->ir->defs[di];
    if (!d->is_export || d->is_extern || d->par_wrap || d->param_w128 || d->nparams > LOW_MAX_PARAMS || d->name.ptr == g_gir_entry_name) return false;
    if (memchr(d->name.ptr, '#', d->name.size)) return false;
    const int rk = u->op[di].rk;
    if (rk == GIR_W128 || (gir_is_struct(rk) && !gir_cstruct_ok(u->ir, gir_sidx(rk))) || gir_is_tag(rk) || gir_is_len(rk) || gir_is_boxst(rk) || gir_is_lanes(rk) || gir_is_ref(rk)) return false;
    for (proven_size_t q = 0; q < d->nparams; q++) {
        const int k = (int)u->op[di].pk[q];
        if (k == GIR_W128 || (gir_is_struct(k) && !gir_cstruct_ok(u->ir, gir_sidx(k))) || gir_is_tag(k) || gir_is_boxst(k) || gir_is_ref(k) || (((d->param_opt | d->param_vec | d->param_bset) >> q) & 1u)) return false;
    }
    return true;
}
/* C 의 원형이 이 매개변수에 적는 폭(8 · 16 · 32, 부호 있으면 음수). 0 = 64 비트 · 조각 · 실수. C 는 좁은 값의 위 비트를 비워 주지 않는다. */
static int gir_c_narrow(const low_ir_def_t *d, proven_size_t q) {
    if (((d->param_slice | d->param_flt) >> q) & 1u) return 0;
    const char *t = cbe_ctype(d, q);
    return !strcmp(t, "uint8_t") ? 8 : !strcmp(t, "uint16_t") ? 16 : !strcmp(t, "uint32_t") ? 32
         : !strcmp(t, "int8_t") ? -8 : !strcmp(t, "int16_t") ? -16 : !strcmp(t, "int32_t") ? -32 : 0;
}
/* C 의 서명과 안쪽 판의 서명이 다른가 — 좁은 수나 권한이 있다 */
static bool gir_c_door(const gir_unit *u, proven_size_t di) {
    const low_ir_def_t *d = &u->ir->defs[di];
    if (!gir_c_export(u, di)) return false;
    if (gir_is_struct(u->op[di].rk)) return true;
    for (proven_size_t q = 0; q < d->nparams; q++) if (((d->param_cap >> q) & 1u) || gir_c_narrow(d, q)) return true;
    return false;
}
/* 안쪽 판의 꼬리 — "" 면 입구와 몸이 하나다. */
static const char *gir_tail(const gir_unit *u, proven_size_t di) {
    return u->depth[di] ? "$d" : u->ir->defs[di].is_actor ? "" : gir_ranged(&u->ir->defs[di]) || gir_c_door(u, di) ? "$r" : "";
}

/* 폭을 모르는 덧 · 뺄 · 곱(예: 0 에서 시작하지 않는 `match` 의 자리 빼기) — VM 은 64비트에서 돌린다(wrap). */
static bool gir_untyped(const low_ir_ins_t *in) { return !(in->a & (IR_TY_KNOWN | IR_TY_FLT | IR_POL_SAT | IR_POL_PROVEN)); }

/* 넘침을 값으로 내놓는(`option`) 셈 · 변환인가 — `chk_add` · `narrow_try` */
static bool gir_checked(const low_ir_ins_t *in) {
    if (!(in->a & IR_POL_CHK)) return false;
    return in->w == IRW_CAST || ((in->w == IRW_ADD || in->w == IRW_SUB || in->w == IRW_MUL) && (in->a & IR_TY_KNOWN));
}

/* 스택에서 꺼내는 수 — 명령의 한 표(low_ir_ops.def)가 안다. */
static int gir_pops(low_irw_t w) {
    static const signed char n[] = {
#define IRW_OP(id, name, pops, pushes, trap, backends, flags) [id] = (signed char)(pops),
#include "low_ir_ops.def"
#undef IRW_OP
    };
    return (unsigned)w < sizeof n ? n[w] : -1;
}
/* 받지 않는 낱말의 까닭 — **그 낱말의 이름**을 싣는다(`--ir` 이 찍는 이름과 같다). */
static const char *gir_word_why(low_irw_t w) {
#define IRW_OP(id, name, pops, pushes, trap, backends, flags) [id] = "the word `" name "` is outside this stage",
    static const char *const why[IRW_OP_COUNT] = {
#include "low_ir_ops.def"
    };
#undef IRW_OP
    return (unsigned)w < (unsigned)IRW_OP_COUNT && why[w] ? why[w] : "a word outside this stage";
}

static bool gir_conc_word(low_irw_t w);      /* low_gir_act.h */
/* 낱말 하나가 받을 수 있는 것인가. 못 받으면 까닭. */
static const char *gir_word(const low_ir_ins_t *in) {
    if (cbe_is_w128(in)) return NULL;      /* `low_gir_w128.h` */
    switch (in->w) {
    case IRW_LOAD: case IRW_STORE: case IRW_CONST: case IRW_DROP: case IRW_BR: case IRW_BRZ: case IRW_SWITCH: case IRW_RET:
    case IRW_NOT: case IRW_AND: case IRW_OR: case IRW_BAND: case IRW_BOR: case IRW_BXOR:
    case IRW_WRAP_OK: case IRW_WRAP_SOME: case IRW_WRAP_NONE: case IRW_WRAP_ERR: case IRW_TRY: case IRW_ELSE_NONE: case IRW_ELSE_ERR:
    case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR: case IRW_SOMEVAL: case IRW_OKVAL: case IRW_ERRVAL: case IRW_VALOR: case IRW_HASVAL:
        return NULL;
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        if (in->a & IR_TY_FLT) return NULL;
                return NULL;
    case IRW_ADD: case IRW_SUB: case IRW_MUL:
        if (gir_untyped(in) || (in->a & IR_TY_FLT)) return NULL;
        if (!(in->a & IR_TY_KNOWN) ||
            ((in->a & 0xff) != 8 && (in->a & 0xff) != 16 && (in->a & 0xff) != 32 && (in->a & 0xff) != 64))
            return "arithmetic that is not a plain integer op of 8 to 64 bits";
        return NULL;
    case IRW_CAST: {       /* 아래 8 비트 = 대상의 바이트 수 (0 = 부동) */
        const long long bytes = in->a & 0xff;
        if (bytes > 8 || (bytes & (bytes - 1))) return "a conversion to a 128-bit integer";
        return NULL;
    }
    case IRW_NEG: {
        const unsigned bits = (in->a & IR_TY_KNOWN) ? (unsigned)(in->a & 0xff) : 0;
        return !(in->a & IR_TY_FLT) && bits && bits != 8 && bits != 16 && bits != 32 && bits != 64 ? "arithmetic that is not a plain integer op of 8 to 64 bits" : NULL;
    }
    case IRW_DIV: case IRW_MOD: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: case IRW_ROTL: case IRW_ROTR: case IRW_BNOT: {
        const unsigned bits = (in->a & IR_TY_KNOWN) ? (unsigned)(in->a & 0xff) : 0;
        if (in->w == IRW_DIV && (in->a & IR_TY_FLT)) return NULL;
        if ((in->a & (IR_TY_FLT | IR_POL_SAT | IR_POL_CHK)) || (bits && bits != 8 && bits != 16 && bits != 32 && bits != 64))
            return "arithmetic that is not a plain integer op of 8 to 64 bits";
        return NULL;
    }
    case IRW_ASSERT:
        return (in->a & 4) ? "an `expect` of a test" : NULL;
    case IRW_FIELD: case IRW_XCHK: case IRW_MAKE: case IRW_FSTORE: case IRW_MREF:
    case IRW_LEN: case IRW_INDEX: case IRW_ISTORE: case IRW_SUBSLICE: case IRW_VARRAY:   /* 꼴은 `gir_kinds` 가 본다 */
    case IRW_FCONST: case IRW_BITCAST:
    case IRW_UNM: case IRW_BINM:                          /* 갈래는 `gir_kinds` 가 본다 */
    case IRW_STR: case IRW_ARGC: case IRW_ARGV: case IRW_WRITE:   /* 글 리터럴 · 명령줄 인자(cap args) · 표준 출력(cap io) */
    case IRW_LBUF: case IRW_LBUFC: case IRW_BFILL: case IRW_SCOPY: case IRW_FINDBYTE:   /* 틀 안 나열 · 할당기 바이트 채우기 · 조각 베끼기 · 바이트 찾기 */
    case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK:   /* 바이트를 읽고 쓰는 부름 — `low_gir_io.h` */
    case IRW_EXTERN:      /* C 함수 부름 — 받는 꼴은 `gir_extern_head` 가 본다 */
        return NULL;
    case IRW_SWAP:
    case IRW_SPLAT: case IRW_VLOAD: case IRW_VSTORE: case IRW_SELECT: case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE: case IRW_VLOOKUP:   /* `low_gir_vec.h` */
    case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX: case IRW_MANY: case IRW_MALL:
        return NULL;
    case IRW_CLZ: case IRW_CTZ: case IRW_POPCNT: case IRW_BSWAP: case IRW_MULHI: {
        const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
        return bits > 64 || (bits & (bits - 1)) || (in->w == IRW_MULHI && (bits != 64 || (in->a & IR_TY_SIGNED))) ? "a bit operation of a width this stage does not carry" : NULL;
    }
    case IRW_ALOAD: case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND: case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS:   /* 원소의 꼴은 `gir_kinds` 가 본다 */
    case IRW_AFENCE: case IRW_SFENCE: case IRW_SAMESL:
    case IRW_PANIC:
        return NULL;
    case IRW_CALL:            /* `parallel do` 의 갈래도 — 적힌 차례대로 도는 것이 정의다(RFC-0171) */
        return NULL;
    default:
        return gir_leaf_of(in->w) || gir_conc_word(in->w) ? NULL : gir_word_why(in->w);
    }
}

/* ── 내는 쪽 ── */
enum { GIR_UNDEF = 0xffffffffu };
typedef struct {                  /* 열린 영역 하나 */
    uint8_t  kind;                /* low_stok_kind */
    uint32_t at;                  /* 여는 토큰의 블록 */
    uint32_t target;              /* 이 영역의 결과가 가는 블록 (없으면 LOW_CFG_NONE) */
    uint32_t res;                 /* 결과 이름의 첫 번호 (살아 있는 변수 차례 + 상태) */
    uint32_t *saved;              /* 열 때의 값 표 */
    uint32_t saved_state;
} gir_rgn;

typedef struct {
    low_out_t           *out;
    const low_ir_def_t  *d;
    proven_size_t        di;
    const low_cfgraph_t *g;
    const low_live_t    *l;
    uint32_t             next;    /* 다음 값 번호 */
    uint32_t             state;   /* 지금의 상태 토큰 */
    uint32_t             zero;    /* i64 0 — 들머리에서 지어 어디서나 본다 */
    uint32_t            *val;     /* 변수 → 값 번호. [nvars + v] = 슬라이스의 주소(그때 [v] 는 원소 수) */
    const uint32_t      *kind;    /* 지역의 꼴 */
    uint32_t            *sk;      /* 스택 자리의 꼴 — 슬라이스를 쓰는 낱말만 본다 */
    uint32_t             top;     /* 마지막 CODE 뒤의 스택 꼭대기 — brz · switch · ret 이 꺼내는 값 */
    uint32_t             top2;    /* 그것이 option · result 면 태그 */
    int                  rk;      /* 결과의 꼴(gir_op.rk) */
    const uint64_t      *set;     /* 블록 → 그리로 가는 영역 안에서 저장되는 지역(`gir_mark_set`) */
    uint32_t             ret;     /* 구조체 결과를 채울 주소 */
    uint32_t             nullp;   /* 빈 주소 */
    uint32_t             mark;    /* 들어올 때의 액터 표식(0 = 여기서 띄우지 않는다) */
    uint32_t            *buf;     /* 명령 → 틀의 임시 자리(`gir_scratch`) */
    uint32_t             nowhere; /* 읽히지 않는 주소 — none · 오류의 조각과 구조체 자리 */
    uint32_t            *tmp;     /* 명령 → 그 자리가 짓는 구조체의 슬롯(`make` · 구조체를 돌려주는 부름 · 구조체 칸 쓰기) */
    uint32_t             depth;   /* 이 함수의 깊이 + 1 (세지 않으면 GIR_UNDEF) */
    const gir_unit      *u;
    const char          *bad;
    unsigned             indent;
    low_out_t           *mem;                 /* 자리를 적는 모드: `out` 은 여기를 가리키고, 줄이 끝난 글을 `real` 로 옮기며 자리를 단다 */
    low_out_t           *real;
    proven_size_t        moved;               /* `mem` 에서 이미 옮긴 바이트 */
    uint32_t             pline; uint16_t pfile, hfile;   /* hfile = 이 op 의 파일 · 아직 안 옮긴 글이 온 소스의 줄 · 파일 */
    uint32_t             sline; uint16_t sfile;          /* 이 함수에 마지막으로 적은 자리 */
    uint32_t             fact_from;           /* 들머리의 `requires` 를 다 잰 자리 — 그 앞에서는 범위를 사실로 적지 않는다 */
    uint32_t             fact_of; low_ir_rng_t fact_r; uint32_t fact_pc;   /* 마지막에 적은 사실(같은 줄을 또 적지 않는다) */
    uint32_t             sbold, lbuf;         /* 들어오기 전의 틀 바이트 합(0 = 안 센다) · 틀 안 나열의 자리 */
} gir_w;

static bool g_gir_places;                     /* 자리를 적는가 — C 뒤끝과 같은 모드(`debug` · `test`) */
/* 자리에 실제로 적힌 파일만 1 부터 빈틈없이 번호를 받는다 — 쓰이지 않는 `file` 줄은 읽는 쪽(lowend)이 거절한다. */
static uint32_t *g_gir_fno, *g_gir_ford;      /* 처리기의 파일 번호 → 글의 번호(0 = 아직) · 그 거꾸로 */
static uint32_t g_gir_nf;
static unsigned gir_fileno(uint16_t f) {
    if (!g_gir_fno[f]) { g_gir_ford[g_gir_nf] = f; g_gir_fno[f] = ++g_gir_nf; }
    return (unsigned)g_gir_fno[f];
}
/* 모아 둔 글을 내보낸다. 문장 줄(영역을 여닫지 않는 줄)의 자리가 앞과 다르면 그 앞에 `!파일:줄` 한 줄을 놓는다 — 다음 그런 줄이나 함수의 끝까지 간다(lowend 0.3.0).
   G-IR 의 이름이 소스의 이름과 다른 함수면 ` @이름` 도. */
static void gir_place(gir_w *w) {
    if (!w->mem) return;
    const proven_u8str_view_t v = low_out_mem_view(w->mem);
    const char *p = (const char *)v.ptr;
    while (w->moved < v.size) {
        proven_size_t e = w->moved;
        while (e < v.size && p[e] != '\n') e++;
        if (e > w->moved && w->pline && w->pfile && p[e - 1] != '{' && p[e - 1] != '}' && (w->sline != w->pline || w->sfile != w->pfile)) {
            low_fpf(w->real, "!{}:{}", PROVEN_ARG(gir_fileno(w->pfile)), PROVEN_ARG((unsigned)w->pline));
            if (*gir_tail(w->u, w->di) || w->u->op[w->di].twice || w->d->name.ptr == g_gir_entry_name) {
                const void *const keep = g_gir_entry_name;
                g_gir_entry_name = NULL;
                low_putc(w->real, ' ');
                gir_symbol(w->real, w->d->name, 0, false, "");
                g_gir_entry_name = keep;
            }
            low_putc(w->real, '\n');
            w->sline = w->pline; w->sfile = w->pfile;
        }
        low_write(w->real, p + w->moved, e - w->moved);
        low_putc(w->real, '\n');
        w->moved = e + 1;
    }
}
static void gir_at(gir_w *w, const low_ir_ins_t *in) {   /* 이제부터 나오는 글은 `in` 의 것이다 */
    if (!w->mem || !in->line) return;
    const uint16_t f = in->fileid ? in->fileid : w->hfile;     /* 계약에서 온 명령은 파일을 비워 둔다 */
    if (w->pline == in->line && w->pfile == f) return;
    gir_place(w);
    w->pline = in->line; w->pfile = f;
}
static void gir_pad(gir_w *w) { for (unsigned i = 0; i < w->indent; i++) low_puts(w->out, "  "); }
static bool gir_live(const gir_w *w, uint32_t block, uint32_t var) {
    if (var < LOW_LIVE_STACK0 && gir_is_struct((int)w->kind[var])) return false;   /* 주소가 함수 내내 하나다 — 나를 것이 없다 */
    /* 그 영역 안에서 저장되지 않는 지역은 바깥의 이름을 그대로 쓴다. 스택 자리는 늘 나른다. */
    if (var < LOW_LIVE_STACK0 && !((w->set[block] >> var) & 1u)) return false;
    return low_live_bit(w->l->in, w->l, block, var);
}

/* 블록 t 에서 살아 있는 것의 새 이름을 `%a: i64, …, $n` 꼴의 왼쪽 값으로 쓴다. 첫 번호를 돌려준다. */
static int gir_vkind(const gir_w *w, uint32_t t, uint32_t v) { return v < LOW_LIVE_STACK0 ? (int)w->kind[v] : w->u->op[w->di].bk[t * (w->l->nvars - LOW_LIVE_STACK0 + 1) + v - LOW_LIVE_STACK0]; }
static bool gir_ispair(const gir_w *w, uint32_t t, uint32_t v) { return gir_is_pair(gir_vkind(w, t, v)); }
static const char *gir_v2ty(const gir_w *w, uint32_t t, uint32_t v) { return gir_k2ty(gir_vkind(w, t, v)); }
static const char *gir_vty(const gir_w *w, uint32_t t, uint32_t v) { return gir_k1ty(gir_vkind(w, t, v)); }
static uint32_t gir_results(gir_w *w, uint32_t t) {
    uint32_t first = w->next;
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)w->next++), proven_arg_cstr(gir_vty(w, t, v)));
            if (gir_ispair(w, t, v)) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)w->next++), proven_arg_cstr(gir_v2ty(w, t, v)));
        }
    low_fpf(w->out, "${}", PROVEN_ARG((unsigned)w->next++));
    return first;
}
/* t 로 갈 때 넘기는 값들: `, %x, %y, $s` */
static void gir_pass(gir_w *w, uint32_t t, bool lead) {
    bool first = !lead;
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            low_fpf(w->out, "{}%{}", proven_arg_cstr(first ? " " : ", "), PROVEN_ARG((unsigned)w->val[v]));
            if (gir_ispair(w, t, v)) low_fpf(w->out, ", %{}", PROVEN_ARG((unsigned)w->val[w->l->nvars + v]));
            first = false;
        }
    low_fpf(w->out, "{}${}", proven_arg_cstr(first ? " " : ", "), PROVEN_ARG((unsigned)w->state));
}
/* 값 표를 t 의 결과 이름으로 바꾼다. */
static void gir_bind(gir_w *w, uint32_t t, uint32_t first) {
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            w->val[v] = first++;
            if (gir_ispair(w, t, v)) w->val[w->l->nvars + v] = first++;
        }
    w->state = first;
}

static void gir_bin(gir_w *w, const char *op, uint32_t r, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}, %{}\n", PROVEN_ARG((unsigned)r), proven_arg_cstr(op), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
}
/* 참거짓 견줌 → i1 을 짓고 i64 로 넓힌다. */
static uint32_t gir_cmp(gir_w *w, const char *pred, uint32_t a, uint32_t b) {
    uint32_t c = w->next++, r = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = icmp.{} %{}, %{}\n", PROVEN_ARG((unsigned)c), proven_arg_cstr(pred), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)c));
    return r;
}

static uint32_t gir_const(gir_w *w, long long v) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG(v));
    return w->next++;
}
static uint32_t gir_cmp1(gir_w *w, const char *pred, uint32_t a, uint32_t b) {   /* i1 그대로 */
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = icmp.{} %{}, %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(pred), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_wide(gir_w *w, uint32_t c) {   /* i1 → i64 */
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)c));
    return w->next++;
}
static uint32_t gir_or1(gir_w *w, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = or %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_and1(gir_w *w, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = and %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_selty(gir_w *w, const char *ty, uint32_t c, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: {} = select %{}, %{}, %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(ty), PROVEN_ARG((unsigned)c), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_select(gir_w *w, uint32_t c, uint32_t a, uint32_t b) { return gir_selty(w, "i64", c, a, b); }
static void gir_trapif(gir_w *w, uint32_t cond, unsigned code) {
    gir_pad(w);
    low_fpf(w->out, "${} = trapif %{}, ${} code={}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)cond), PROVEN_ARG((unsigned)w->state), PROVEN_ARG(code));
    w->state = w->next++;
}
/* v 가 [lo, hi] 밖인가 (부호 있는 견줌 — 좁은 타입의 꼴은 i64 에서 그대로 견줘진다) */
static uint32_t gir_outside(gir_w *w, uint32_t v, long long lo, long long hi) {
    const uint32_t a = gir_cmp1(w, "slt", v, gir_const(w, lo)), b = gir_cmp1(w, "sgt", v, gir_const(w, hi));
    return gir_or1(w, a, b);
}
static long long gir_lo(unsigned bits, bool sg) { return sg ? -(1LL << (bits - 1)) : 0; }
static long long gir_hi(unsigned bits, bool sg) { return sg ? (1LL << (bits - 1)) - 1 : (1LL << bits) - 1; }   /* bits < 64 */
/* 아래 bits 비트만 남기고 타입의 꼴로 다시 넓힌다. 64 비트는 그대로. */
static uint32_t gir_op2(gir_w *w, const char *op, const char *ty, uint32_t a, uint32_t b);
static uint32_t gir_wrap(gir_w *w, uint32_t v, unsigned bits, bool sg) {
    if (bits >= 64) return v;
    if (low_int_bytes(bits) * 8u != bits) {   // `bits N`(부호 없음) — G-IR 의 정수는 i8 · i16 · i32 · i64 뿐이다. 가려서 남긴다
        const uint32_t m = gir_const(w, gir_hi(bits, false));
        return gir_op2(w, "and", "i64", v, m);
    }
    const uint32_t t = w->next++, r = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(bits), PROVEN_ARG((unsigned)v));
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)r), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)t));
    return r;
}
/* `narrow` · `cast` — VM 의 IRW_CAST 와 같은 «들어가는가». 안 들어가면 `narrow_try` 는 none(태그를 `tag` 에), wrap 은 자르고,
   증명됐으면 그대로, sat 는 끝값, 아니면 트랩. */
static uint32_t gir_convert(gir_w *w, uint32_t v, proven_i64 meta, uint32_t *tag) {
    const unsigned bits = low_cast_bits(meta);
    const bool sg = (meta & IR_SGN_BIT) != 0, from_u = (meta & IR_SRC_UNS) != 0, from_s = (meta & IR_SRC_SGN) != 0, chk = (meta & IR_POL_CHK) != 0;
    if (!chk && (meta & IR_POL_WRAP)) return gir_wrap(w, v, bits, sg);
    if (!chk && (meta & IR_POL_PROVEN)) return v;
    const bool sat = !chk && (meta & IR_POL_SAT);
    if (sat) {
        const uint32_t hi = gir_const(w, bits < 64 ? gir_hi(bits, sg) : sg ? INT64_MAX : -1), lo = gir_const(w, bits < 64 ? gir_lo(bits, sg) : 0);
        const uint32_t neg = gir_cmp1(w, "slt", v, w->zero);
        if (bits >= 64) return from_u && sg ? gir_select(w, neg, hi, v) : from_s && !sg ? gir_select(w, neg, lo, v) : v;
        uint32_t r = gir_select(w, gir_cmp1(w, "sgt", v, hi), hi, v);
        r = gir_select(w, gir_cmp1(w, "slt", v, lo), lo, r);
        return from_u ? gir_select(w, neg, hi, r) : r;          /* 음수로 보이는 부호 없는 원천은 2^63 이상이다 */
    }
    uint32_t out = GIR_UNDEF;
    if (bits < 64) {
        out = gir_outside(w, v, gir_lo(bits, sg), gir_hi(bits, sg));
        if (from_u && sg) out = gir_or1(w, out, gir_cmp1(w, "slt", v, w->zero));   /* 음수로 보이는 것은 2^63 이상이다 */
    } else if ((from_u && sg) || (from_s && !sg)) out = gir_cmp1(w, "slt", v, w->zero);
    if (chk) {
        *tag = out == GIR_UNDEF ? gir_const(w, 1) : gir_select(w, out, gir_const(w, 2), gir_const(w, 1));
        return out == GIR_UNDEF ? v : gir_select(w, out, w->zero, v);
    }
    if (out != GIR_UNDEF) gir_trapif(w, out, 5);
    return v;
}

/* 실수 — 값은 늘 f64 */
static uint32_t gir_op1(gir_w *w, const char *op, const char *ty, uint32_t a) {
    gir_pad(w);
    low_fpf(w->out, "%{}: {} = {} %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(ty), proven_arg_cstr(op), PROVEN_ARG((unsigned)a));
    return w->next++;
}
static uint32_t gir_op2(gir_w *w, const char *op, const char *ty, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: {} = {} %{}, %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(ty), proven_arg_cstr(op), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_f32(gir_w *w, uint32_t v) { return gir_op1(w, "fext", "f64", gir_op1(w, "ftrunc", "f32", v)); }   /* f32 로 깎는다 */
static uint32_t gir_fbits(gir_w *w, uint32_t v) { return gir_op1(w, "bitcast", "i64", v); }
static uint32_t gir_bitsf(gir_w *w, uint32_t v) { return gir_op1(w, "bitcast", "f64", v); }
static uint32_t gir_fconst(gir_w *w, double x) { long long b; memcpy(&b, &x, sizeof b); return gir_bitsf(w, gir_const(w, b)); }
/* 정수 · 실수 → 실수 (VM 의 IRW_CAST, 대상 폭 0) */
static uint32_t gir_tofloat(gir_w *w, uint32_t v, bool isf, proven_i64 meta) {
    const bool to32 = (meta & IR_CAST_F32) != 0;
    uint32_t r;
    if (isf) r = to32 ? gir_f32(w, v) : v;
    else {
        r = gir_op1(w, (meta & IR_SRC_UNS) ? "itof.u" : "itof.s", to32 ? "f32" : "f64", v);      /* 한 번에 f32 로 — 두 번 깎지 않는다 */
        if (to32) r = gir_op1(w, "fext", "f64", r);
    }
    if (meta & IR_CAST_NARROW) {      /* 유한한 값이 무한대가 되면 멈춘다 */
        const uint32_t inf = gir_fconst(w, HUGE_VAL);
        uint32_t bad = gir_op2(w, "fcmp.oeq", "i1", gir_op1(w, "fabs", "f64", r), inf);
        if (isf) bad = gir_and1(w, bad, gir_op2(w, "fcmp.une", "i1", gir_op1(w, "fabs", "f64", v), inf));
        gir_trapif(w, bad, 5);
    }
    return r;
}
/* 실수 → 정수: 소수부를 버린 값이 대상에 드는가를 실수의 참값으로 잰다. NaN 은 어디에도 안 든다. */
static uint32_t gir_fromfloat(gir_w *w, uint32_t v, proven_i64 meta, uint32_t *tag) {
    const int bits = (int)low_cast_bits(meta);
    const bool sg = (meta & IR_SGN_BIT) != 0, chk = (meta & IR_POL_CHK) != 0, sat = !chk && (meta & IR_POL_SAT);
    const uint32_t hi = gir_fconst(w, ldexp(1.0, sg ? bits - 1 : bits));
    const uint32_t lo = gir_fconst(w, !sg ? -1.0 : bits == 64 ? -ldexp(1.0, 63) : -ldexp(1.0, bits - 1) - 1.0);
    const uint32_t under = gir_op2(w, "fcmp.olt", "i1", v, hi), over = gir_op2(w, sg && bits == 64 ? "fcmp.oge" : "fcmp.ogt", "i1", v, lo);
    const uint32_t fit = gir_and1(w, under, over);
    if (!chk && !sat) gir_trapif(w, gir_cmp1(w, "eq", gir_wide(w, fit), w->zero), 5);
    const uint32_t safe = chk || sat ? gir_selty(w, "f64", fit, v, gir_fconst(w, 0.0)) : v, r = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i64, ${} = fcvt.{} %{}, ${}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns), proven_arg_cstr(sg ? "s" : "u"), PROVEN_ARG((unsigned)safe), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    if (chk) { *tag = gir_select(w, fit, gir_const(w, 1), gir_const(w, 2)); return r; }
    if (!sat) return r;
    const uint32_t top = gir_const(w, bits < 64 ? gir_hi((unsigned)bits, sg) : sg ? INT64_MAX : -1), bot = gir_const(w, bits < 64 ? gir_lo((unsigned)bits, sg) : sg ? INT64_MIN : 0);
    const uint32_t x = gir_select(w, gir_op2(w, "fcmp.oge", "i1", v, hi), top, r);
    return gir_select(w, gir_op2(w, sg && bits == 64 ? "fcmp.olt" : "fcmp.ole", "i1", v, lo), bot, x);
}
/* `bit_cast` — 같은 비트, 다른 해석 */
static uint32_t gir_bitcast(gir_w *w, uint32_t v, bool isf, proven_i64 meta) {
    const unsigned sz = (unsigned)(meta & 0xff);
    const bool flt = (meta & IR_FLT_BIT) != 0, sg = (meta & IR_SGN_BIT) != 0;
    if (isf) {
        if (sz == 8) { if (flt) return v; return gir_fbits(w, v); }
        const uint32_t f = gir_op1(w, "ftrunc", "f32", v);
        return flt ? gir_op1(w, "fext", "f64", f) : gir_op1(w, sg ? "sext" : "zext", "i64", gir_op1(w, "bitcast", "i32", f));
    }
    if (!flt) return gir_wrap(w, v, sz * 8, sg);
    return sz == 8 ? gir_bitsf(w, v) : gir_op1(w, "fext", "f64", gir_op1(w, "bitcast", "f32", gir_op1(w, "trunc", "i32", v)));
}

/* `p + i * esz` */
static uint32_t gir_elem(gir_w *w, uint32_t p, uint32_t i, unsigned esz) {
    if (esz > 1) { const uint32_t n = gir_const(w, esz), m = w->next++; gir_bin(w, "mul", m, i, n); i = m; }
    gir_pad(w);
    low_fpf(w->out, "%{}: ptr = ptradd %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)i));
    return w->next++;
}
/* 원소 하나를 읽어 i64 의 «그 타입의 꼴» 로 */
static uint32_t gir_load(gir_w *w, uint32_t a, unsigned esz, bool sg) {
    const uint32_t x = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)ns),
            PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    if (esz >= 8) return x;
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)x));
    return w->next++;
}

static uint32_t gir_fload(gir_w *w, uint32_t a, unsigned esz) {
    const uint32_t x = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: {}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), proven_arg_cstr(esz == 4 ? "f32" : "f64"), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    return esz == 4 ? gir_op1(w, "fext", "f64", x) : x;
}
static void gir_fstore(gir_w *w, uint32_t a, uint32_t v, unsigned esz) {
    if (esz == 4) v = gir_op1(w, "ftrunc", "f32", v);
    gir_pad(w);
    low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
/* 구조체 칸 하나 — `be` 칸은 읽고 바이트 차례를 뒤집는다 */
static uint32_t gir_load_field(gir_w *w, uint32_t a, const low_ir_sfield_t *f) {
    const unsigned esz = f->size;
    const bool sg = low_sfield_sgn(f);
    if (f->flt) return gir_fload(w, a, esz);
    if (!f->be || esz == 1) return gir_load(w, a, esz, sg);
    const uint32_t x = w->next++, ns = w->next++, y = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)ns),
            PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{} = bswap %{}\n", PROVEN_ARG((unsigned)y), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)x));
    if (esz >= 8) return y;
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)y));
    return w->next++;
}

static void gir_store(gir_w *w, uint32_t a, uint32_t v, unsigned esz) {   /* i64 꼴의 값을 esz 바이트로 */
    if (esz < 8) {
        const uint32_t t = w->next++;
        gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)v));
        v = t;
    }
    gir_pad(w);
    low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
static uint32_t gir_rawload(gir_w *w, uint32_t a, unsigned esz) {      /* 넓히지 않고 제 폭 그대로 — 옮기기만 할 값 */
    const uint32_t x = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    return x;
}
static void gir_rawstore(gir_w *w, uint32_t a, uint32_t v) {
    gir_pad(w);
    low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
static void gir_copy(gir_w *w, uint32_t to, uint32_t from, unsigned bytes) {
    if (to == from || !bytes) return;
    const uint32_t n = gir_const(w, bytes);
    gir_pad(w);
    low_fpf(w->out, "${} = memcpy %{}, %{}, %{}, ${}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)to), PROVEN_ARG((unsigned)from), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
/* 담은 구조체: 값이 있을 때(코드 0)만 바이트를 옮긴다 */
static void gir_copy_if(gir_w *w, uint32_t to, uint32_t from, uint32_t code, unsigned bytes) {
    if (to == from || !bytes) return;
    const uint32_t n = gir_select(w, gir_cmp1(w, "eq", code, w->zero), gir_const(w, bytes), w->zero);
    gir_pad(w);
    low_fpf(w->out, "${} = memcpy %{}, %{}, %{}, ${}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)to), PROVEN_ARG((unsigned)from), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
/* `option` · `result` 의 값 둘(a = 알맹이 · 길이 · 코드, b = 태그 · 주소) */
static void gir_empty(gir_w *w, int k, bool err, uint32_t code, uint32_t *a, uint32_t *b) {   /* none · error code(값 번호) */
    if (gir_is_tag(k)) { *b = gir_const(w, err ? 4 : 2); *a = k == GIR_OPTW ? gir_op1(w, "zext", "i128", err ? code : w->zero) : err ? code : w->zero; return; }
    *a = gir_const(w, -1);
    if (err) { const uint32_t r = w->next++; gir_bin(w, "sub", r, *a, code); *a = r; }
    *b = w->nowhere;
}
static uint32_t gir_iserr(gir_w *w, int k, uint32_t a, uint32_t b) { return gir_is_tag(k) ? gir_cmp1(w, "eq", b, gir_const(w, 4)) : gir_cmp1(w, "slt", a, w->zero); }
static uint32_t gir_errcode(gir_w *w, int k, uint32_t a) {
    if (k == GIR_OPTW) return gir_op1(w, "trunc", "i64", a);
    if (gir_is_tag(k)) return a;
    const uint32_t m = gir_const(w, -1), r = w->next++;
    gir_bin(w, "sub", r, m, a);
    return r;
}
/* 구조체 칸 하나를 쓴다. 안에 든 구조체는 바이트째 — 값은 이 칸과 겹치지 않는 자리에 있어야 한다. */
static void gir_storep(gir_w *w, uint32_t a, uint32_t v) {      /* 주소를 한 낱말로 */
    gir_pad(w);
    low_fpf(w->out, "${} = store %{}, %{}, ${} align=8\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
    w->state = w->next++;
}
static uint32_t gir_loadp(gir_w *w, uint32_t a) {
    const uint32_t x = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: ptr, ${} = load %{}, ${} align=8\n", PROVEN_ARG((unsigned)x), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    return x;
}
/* 이 뒤끝의 배치로 값 하나를 쓰고 읽는다. 읽은 구조체는 그 자리의 주소다. */
static void gir_put(gir_w *w, uint32_t a, int k, uint32_t v, uint32_t v2) {
    const low_ir_t *ir = w->u->ir;
    if (gir_is_struct(k)) { gir_copy(w, a, v, gir_total(ir, gir_sidx(k))); return; }
    if (gir_is_ref(k)) { gir_storep(w, a, v); return; }
    if (k == GIR_FLT) { gir_fstore(w, a, v, 8); return; }
    const unsigned e = k == GIR_W128 || k == GIR_OPTW ? 16 : 8;
    gir_store(w, a, v, e);
    if (!gir_is_pair(k) && !gir_is_boxst(k)) return;
    const uint32_t b = gir_elem(w, a, gir_const(w, e), 1);
    if (gir_is_boxst(k)) gir_copy_if(w, b, v2, v, gir_total(ir, gir_sidx(k)));
    else if (gir_is_tag(k)) gir_store(w, b, v2, 8);
    else gir_storep(w, b, v2);
}
static void gir_get(gir_w *w, uint32_t a, int k, uint32_t *v, uint32_t *v2) {
    if (gir_is_struct(k)) { *v = a; return; }
    if (gir_is_ref(k)) { *v = gir_loadp(w, a); return; }
    if (k == GIR_FLT) { *v = gir_fload(w, a, 8); return; }
    const unsigned e = k == GIR_W128 || k == GIR_OPTW ? 16 : 8;
    *v = gir_load(w, a, e, false);
    if (!gir_is_pair(k) && !gir_is_boxst(k)) return;
    const uint32_t b = gir_elem(w, a, gir_const(w, e), 1);
    *v2 = gir_is_boxst(k) ? b : gir_is_tag(k) ? gir_load(w, b, 8, false) : gir_loadp(w, b);
}
/* 스택 자리 i 의 적힌 0 을, 가리키는 값이 가야 할 자리면 빈 주소로 */
static void gir_nil(gir_w *w, uint32_t i, int want) {
    if (want == GIR_W128 && !w->sk[i]) { w->val[LOW_LIVE_STACK0 + i] = gir_op1(w, "zext", "i128", w->val[LOW_LIVE_STACK0 + i]); w->sk[i] = GIR_W128; }
    if (gir_is_ref(want) && !w->sk[i]) { w->val[LOW_LIVE_STACK0 + i] = w->nullp; w->sk[i] = (uint32_t)want; }
}
/* 알맹이(꼴 p)를 `some`(ok 거짓) · `ok` 로 */
static void gir_wrapv(gir_w *w, int p, bool ok, uint32_t *v, uint32_t *v2) {
    if (p == GIR_FLT) *v = gir_fbits(w, *v);
    if (p == 0 || p == GIR_FLT || p == GIR_W128) *v2 = gir_const(w, ok ? 3 : 1);
    else if (p == GIR_OPT) { const uint32_t c = gir_const(w, 7), r = w->next++; gir_bin(w, "sub", r, c, *v2); *v2 = r; }
    else if (gir_is_struct(p)) { *v2 = *v; *v = w->zero; }
}
/* v · v2 는 꼴의 값 둘 */
static void gir_store_field(gir_w *w, uint32_t base, proven_size_t si, const low_ir_sfield_t *f, uint32_t v, uint32_t v2) {
    const low_ir_t *ir = w->u->ir;
    const uint32_t a = gir_elem(w, base, gir_const(w, gir_foff(ir, si, f)), 1);
    if (gir_native(ir, si)) {
        const int k = gir_fkind(ir, si, f);
        if (gir_is_act(k)) { const uint32_t ns = w->next++; gir_pad(w); low_fpf(w->out, "${} = call @lw$act_pin(%{}, ${})\n", PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state)); w->state = ns; gir_rt_part(w->u->rt, "actors"); }
        gir_put(w, a, k, v, v2);
        return;
    }
    if (f->sidx >= 0) { gir_copy(w, a, v, gir_total(ir, (proven_size_t)f->sidx)); return; }
    if (f->flt) { gir_fstore(w, a, v, f->size); return; }
    if (f->be && f->size > 1) {
        const unsigned bits = f->size * 8u;
        uint32_t t = v;
        if (bits < 64) { t = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(bits), PROVEN_ARG((unsigned)v)); }
        const uint32_t y = w->next++;
        gir_pad(w); low_fpf(w->out, "%{}: i{} = bswap %{}\n", PROVEN_ARG((unsigned)y), PROVEN_ARG(bits), PROVEN_ARG((unsigned)t));
        gir_pad(w); low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)y), PROVEN_ARG((unsigned)w->state));
        w->state = w->next++;
        return;
    }
    gir_store(w, a, v, f->size);
}
/* `make` 자리의 배치 — 모든 칸을 이름대로 채우고, 이 단계가 쓸 수 있는 칸뿐일 때만. 아니면 -1. */
static int gir_make_struct(const low_ir_t *ir, proven_i64 mk) {
    const int si = cbe_make_sidx(ir, mk);
    if (si < 0 || !gir_struct_ok(ir, (proven_size_t)si) || ir->makes[mk].nfields != ir->structs[si].nf) return -1;
    for (proven_size_t q = 0; q < ir->makes[mk].nfields; q++) if (!gir_field(ir, (proven_size_t)si, ir->makes[mk].fields[q])) return -1;
    return si;
}

#include "low_gir_act.h"

/* 결과를 돌려준다 — a · b 는 꼴의 값 둘 */
static void gir_return(gir_w *w, uint32_t a, uint32_t b) {
    if (w->sbold) {      /* 틀 안 나열이 차지했던 만큼 돌려놓는다 */
        const uint32_t p = w->next++, ns = w->next++;
        gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$sbytes\n", PROVEN_ARG((unsigned)p));
        gir_pad(w); low_fpf(w->out, "${} = store %{}, %{}, ${} align=8\n", PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)w->sbold), PROVEN_ARG((unsigned)w->state));
        w->state = ns;
    }
    if (w->mark) {       /* 여기서 띄운 액터를 놓는다 — 돌려주는 것은 부른 쪽의 것이다 */
        if (gir_is_act(w->rk)) (void)GIR_CALL(w, "actors", "act_pin", "", a);
        (void)GIR_CALL(w, "actors", "acts_rewind", "", w->mark);
    }
    if (gir_is_struct(w->rk)) gir_copy(w, w->ret, a, gir_total(w->u->ir, gir_sidx(w->rk)));
    if (gir_is_boxst(w->rk)) gir_copy_if(w, w->ret, b, a, gir_total(w->u->ir, gir_sidx(w->rk)));
    gir_pad(w); low_puts(w->out, "return ");
    if (gir_is_tag(w->rk)) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)b));
    if (!gir_is_struct(w->rk)) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)a));
    if (gir_is_len(w->rk)) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)b));
    low_fpf(w->out, "${}\n", PROVEN_ARG((unsigned)w->state));
}
/* n 바이트를 채운다: 글 si 의 바이트로, si 가 음수면 0 으로 */
static void gir_fill(gir_w *w, uint32_t p, long long si, uint32_t n) {
    uint32_t v;
    if (si >= 0) {
        v = w->next++; w->u->rt->str[si] = true;
        gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$s{}\n", PROVEN_ARG((unsigned)v), PROVEN_ARG((size_t)si));
    } else { v = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i8 = const 0\n", PROVEN_ARG((unsigned)v)); }
    const uint32_t ns = w->next++;
    gir_pad(w); low_fpf(w->out, "${} = {} %{}, %{}, %{}, ${}\n", PROVEN_ARG((unsigned)ns), proven_arg_cstr(si >= 0 ? "memcpy" : "memset"),
                        PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
}
/* 스택 자리 i 의 조각의 바이트 수 */
static uint32_t gir_nbytes(gir_w *w, uint32_t i) {
    const uint32_t n = w->val[LOW_LIVE_STACK0 + i];
    const unsigned e = gir_esz(w->u->ir, (int)w->sk[i]);
    if (e == 1) return n;
    const uint32_t c = gir_const(w, (long long)e), r = w->next++;
    gir_bin(w, "mul", r, n, c);
    return r;
}
/* 스택 자리 i 의 `option` · `result` 를 알맹이로 바꾼다(값이 있는 것은 이미 봤다) */
static void gir_take(gir_w *w, uint32_t i, bool ok) {
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars;
    const int k = (int)w->sk[i];
    if (k == GIR_ROPT) { const uint32_t c = gir_const(w, 7), r = w->next++; gir_bin(w, "sub", r, c, st2[i]); st2[i] = r; }
    if (gir_is_boxst(k)) st[i] = st2[i];
    if (k == GIR_OPTF) st[i] = gir_bitsf(w, st[i]);
    w->sk[i] = (uint32_t)gir_unwrapk(k, ok);
}

/* 내놓는 것이 언제나 정수인 낱말 — 나머지는 제 자리에서 꼴을 적는다 */
static bool gir_makes_int(low_irw_t w) {
    switch (w) {
    case IRW_NEG: case IRW_CONST: case IRW_NOT: case IRW_AND: case IRW_OR: case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT:
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: case IRW_CAST:
    case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: return true;
    default: return false;
    }
}

/* 실수의 셈 · 견줌 · 부호 뒤집기 — f32 로 적힌 셈은 답을 f32 로 깎는다 */
static void gir_farith(gir_w *w, const low_ir_ins_t *in, uint32_t *psp) {
    uint32_t *st = w->val + LOW_LIVE_STACK0, sp = *psp;
    if (in->w == IRW_NEG) { st[sp - 1] = gir_op1(w, "fneg", "f64", st[sp - 1]); return; }
    const uint32_t b = st[--sp], a = st[sp - 1];
    *psp = sp;
    const char *cmp = in->w == IRW_EQ ? "fcmp.oeq" : in->w == IRW_NE ? "fcmp.une" : in->w == IRW_LT ? "fcmp.olt" : in->w == IRW_LE ? "fcmp.ole"
                    : in->w == IRW_GT ? "fcmp.ogt" : in->w == IRW_GE ? "fcmp.oge" : NULL;
    if (cmp) { st[sp - 1] = gir_wide(w, gir_op2(w, cmp, "i1", a, b)); w->sk[sp - 1] = 0; return; }
    const uint32_t r = gir_op2(w, in->w == IRW_ADD ? "fadd" : in->w == IRW_SUB ? "fsub" : in->w == IRW_MUL ? "fmul" : "fdiv", "f64", a, b);
    st[sp - 1] = (in->a & IR_TY_KNOWN) && (in->a & IR_TY_FLT) && (in->a & 0xff) == 32 ? gir_f32(w, r) : r;
    w->sk[sp - 1] = GIR_FLT;
}

/* 증명한 범위를 사실로 적는다(lowend 의 요청 2026-12-28). `fact` 는 적힌 자리부터 참이다 — `lowend run` 이 거짓이면 멈춘다.
 * 들머리의 `requires` 를 재기 전에는 적지 않는다: 구간 분석은 그것을 처음부터 참으로 두지만, 재기 전에는 아직 사실이 아니다. */
static void gir_fact(gir_w *w, const low_ir_ins_t *in, uint32_t pc, uint32_t v) {
    if (!in->rng || in->gct || pc < w->fact_from || in->rng > w->d->nrng) return;
    const low_ir_rng_t r = w->d->rng[in->rng - 1];
    if (w->fact_of == v && w->fact_r.lo == r.lo && w->fact_r.hi == r.hi && w->fact_pc <= pc) return;
    gir_pad(w);
    low_fpf(w->out, "fact %{} lo={} hi={} cert={}\n", PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned long long)r.lo), PROVEN_ARG((unsigned long long)r.hi),
            PROVEN_ARG((unsigned)(w->u->rt->ncert++ + 1)));
    w->fact_of = v; w->fact_r = r; w->fact_pc = pc;
}

#include "low_gir_vec.h"
#include "low_gir_w128.h"

/* CFG 블록 하나의 명령(분기 낱말은 구조가 맡는다). 스택은 «바닥에서 k 번째» 변수다. */
/* 조각의 한 원소를 원자적으로 읽고 쓴다(RFC-0018). 좁은 원소는 제 부호대로 넓힌다. `relaxed` 읽기는 뒤의 쓰기보다 앞에 남아야 하므로
 * (정본 §7.5 (4a)) `acquire` 로 적는다: x86-64 에서는 같은 명령이다. */
static void gir_atomic(gir_w *w, const low_ir_ins_t *in, uint32_t *psp) {
    static const char *const ord[8] = { "relaxed", "acquire", "release", "acq_rel", "seq_cst", "seq_cst", "seq_cst", "seq_cst" };
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = *psp;
    const char *o = ord[in->a & 7];
    if (in->w == IRW_AFENCE || in->w == IRW_SFENCE) {
        gir_pad(w); low_fpf(w->out, "${} = fence.{} ${}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(o), PROVEN_ARG((unsigned)w->state));
        w->state = w->next++;
        st[sp] = w->zero; w->sk[sp++] = 0;
        *psp = sp;
        return;
    }
    const unsigned nv = in->w == IRW_ALOAD ? 0 : in->w == IRW_ACAS ? 2 : 1;
    sp -= nv + 2;
    const unsigned esz = gir_esz(w->u->ir, (int)w->sk[sp]), bits = esz * 8;
    const char *const wide = (w->sk[sp] & 16) ? "sext" : "zext";
    uint32_t v[2] = { 0, 0 };
    gir_trapif(w, gir_cmp1(w, "uge", st[sp + 1], st[sp]), 13);
    const uint32_t a = gir_elem(w, st2[sp], st[sp + 1], esz);
    for (unsigned i = 0; i < nv; i++) {
        v[i] = st[sp + 2 + i];
        if (esz == 8) continue;
        gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG(bits), PROVEN_ARG((unsigned)v[i]));
        v[i] = w->next++;
    }
    uint32_t r = w->zero, ok = 0;
    if (in->w != IRW_ASTORE) r = w->next++;
    if (in->w == IRW_ACAS) ok = w->next++;
    const uint32_t ns = w->next++;
    gir_pad(w);
    if (in->w != IRW_ASTORE) low_fpf(w->out, "%{}: i{}, ", PROVEN_ARG((unsigned)r), PROVEN_ARG(bits));
    if (ok) low_fpf(w->out, "%{}: i1, ", PROVEN_ARG((unsigned)ok));
    low_fpf(w->out, "${} = ", PROVEN_ARG((unsigned)ns));
    if (in->w == IRW_ALOAD) low_fpf(w->out, "aload.{}", proven_arg_cstr((in->a & 7) ? o : "acquire"));
    else if (in->w == IRW_ASTORE) low_fpf(w->out, "astore.{}", proven_arg_cstr(o));
    else if (in->w == IRW_ACAS) low_fpf(w->out, "acas.{}", proven_arg_cstr(o));
    else low_fpf(w->out, "armw.{}.{}", proven_arg_cstr(in->w == IRW_AADD ? "add" : in->w == IRW_ASUB ? "sub" : in->w == IRW_AAND ? "and" : in->w == IRW_AOR ? "or" : in->w == IRW_AXOR ? "xor" : "xchg"), proven_arg_cstr(o));
    low_fpf(w->out, " %{}", PROVEN_ARG((unsigned)a));
    for (unsigned i = 0; i < nv; i++) low_fpf(w->out, ", %{}", PROVEN_ARG((unsigned)v[i]));
    low_fpf(w->out, ", ${}\n", PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    if (ok) { r = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ok)); }
    else if (in->w != IRW_ASTORE && esz < 8) { const uint32_t n = r; r = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)r), proven_arg_cstr(wide), PROVEN_ARG((unsigned)n)); }
    st[sp] = r; w->sk[sp++] = 0;
    *psp = sp;
}
/* `readable p, n`(lowend 0.4.0) — 그 조각은 통째로 읽어도 된다. 뒤끝은 C 에 닿을 수 있는 부름까지 믿는다. 들머리에서 매개변수마다, 그리고 몸 안에서 조각이 새로 생기는 자리마다 적는다
 * (구조체의 칸 · 부름의 답 · 자른 것 — 다른 자리는 적어도 명령이 달라지지 않았다, 2027-01-01). C 가 바로 부르는 op 은 그 수를 믿을 수 없고, 장치의 자리는 읽는 것이 곧 일이라 적지 않는다. */
static bool gir_readables(const gir_unit *u, proven_size_t di) {
    return !gir_c_export(u, di) && !*gir_tail(u, di) && !(u->ir->defs[di].effects & IR_EFF_DEVICE);
}
static void gir_readable(gir_w *w, uint32_t p, uint32_t n, int k) {
    const unsigned e = gir_esz(w->u->ir, k);
    if (e != 1) { const uint32_t c = gir_const(w, (long long)e), r = w->next++; gir_bin(w, "mul", r, n, c); n = r; }
    gir_pad(w); low_fpf(w->out, "readable %{}, %{}\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)n));
}
static void gir_code(gir_w *w, uint32_t blk) {
    const low_cfg_block *k = &w->g->blocks[blk];
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = w->l->depth[blk];
    uint32_t *const val2 = w->val + w->l->nvars;
    for (uint32_t i = 0; i < sp; i++) w->sk[i] = (uint32_t)gir_vkind(w, blk, LOW_LIVE_STACK0 + i);
    w->fact_of = GIR_UNDEF;
    for (uint32_t pc = k->first; pc < k->end; pc++) {
        const low_ir_ins_t *in = &w->d->code[pc];
        gir_at(w, in);
        if (gir_vec_op(w, in, &sp) || gir_act_op(w, pc, in, &sp) || gir_w128_op(w, k->first, pc, in, &sp)) continue;
        const bool flt = gir_makes_int(in->w) && in->w != IRW_CONST && (w->sk[sp - 1] == GIR_FLT || (in->w == IRW_CAST && !(in->a & 0xff)));   /* 실수가 드는 셈 */
        if (flt) {
            if (in->w != IRW_CAST) { gir_farith(w, in, &sp); continue; }
            const bool isf = w->sk[sp - 1] == GIR_FLT, tof = !(in->a & 0xff);
            st[sp - 1] = tof ? gir_tofloat(w, st[sp - 1], isf, in->a) : gir_fromfloat(w, st[sp - 1], in->a, &st2[sp - 1]);
            w->sk[sp - 1] = tof ? GIR_FLT : gir_checked(in) ? GIR_OPT : 0;
            continue;
        }
        switch (in->w) {
        case IRW_LOAD:  st[sp] = w->val[in->a]; st2[sp] = val2[in->a]; w->sk[sp] = w->kind[in->a]; sp++; if (!w->sk[sp - 1]) gir_fact(w, in, pc, st[sp - 1]); break;
        case IRW_STORE:
            --sp;
            gir_nil(w, sp, (int)w->kind[in->a]);
            if (gir_is_boxst((int)w->kind[in->a])) gir_copy_if(w, val2[in->a], st2[sp], st[sp], gir_total(w->u->ir, gir_sidx((int)w->kind[in->a]))), st2[sp] = val2[in->a];
            if (gir_is_struct((int)w->kind[in->a])) { gir_copy(w, w->val[in->a], st[sp], gir_total(w->u->ir, gir_sidx((int)w->kind[in->a]))); break; }
            w->val[in->a] = st[sp]; val2[in->a] = st2[sp];
            break;
        case IRW_MREF: st[sp] = w->val[in->a]; w->sk[sp] = w->kind[in->a]; sp++; break;   /* 구조체 지역만(`gir_kinds`) — 그 자리의 주소 */
        case IRW_MAKE: {
            const low_ir_make_t *mk = &w->u->ir->makes[in->a];
            const int si = gir_make_struct(w->u->ir, in->a);
            sp -= (uint32_t)mk->nfields;
            if (w->u->ir->structs[si].is_actor_state) {      /* `spawn actor` — 상태는 0 으로 선다 */
                st[sp] = GIR_CALL(w, "actors", "spawn", "ptr", gir_const(w, gir_total(w->u->ir, (proven_size_t)si)));
                w->sk[sp++] = (uint32_t)GIR_ACT(si);
                break;
            }
            for (proven_size_t q = 0; q < mk->nfields; q++) gir_nil(w, sp + (uint32_t)q, gir_fkind(w->u->ir, (proven_size_t)si, gir_field(w->u->ir, (proven_size_t)si, mk->fields[q])));
            for (proven_size_t q = 0; q < mk->nfields; q++) gir_store_field(w, w->tmp[pc], (proven_size_t)si, gir_field(w->u->ir, (proven_size_t)si, mk->fields[q]), st[sp + q], st2[sp + q]);
            st[sp] = w->tmp[pc]; w->sk[sp++] = (uint32_t)GIR_ST(si);
            break;
        }
        case IRW_FSTORE: {
            --sp;
            const proven_size_t si_ = (proven_size_t)gir_base((int)w->sk[sp - 1]);
            gir_nil(w, sp, gir_fkind(w->u->ir, si_, gir_field(w->u->ir, si_, w->u->ir->fields[in->a])));
            uint32_t v = st[sp], v2 = st2[sp];
            const uint32_t base = st[--sp];
            const proven_size_t si = (proven_size_t)gir_base((int)w->sk[sp]);
            const low_ir_sfield_t *f = gir_field(w->u->ir, si, w->u->ir->fields[in->a]);
            const int fk = gir_fkind(w->u->ir, si, f);
            if (gir_is_struct(fk)) { gir_copy(w, w->tmp[pc], v, gir_total(w->u->ir, gir_sidx(fk))); v = w->tmp[pc]; }   /* 제 칸을 제 칸에 — 겹친 memcpy 가 되지 않게 */
            if (gir_is_boxst(fk)) { gir_copy_if(w, w->tmp[pc], v2, v, gir_total(w->u->ir, gir_sidx(fk))); v2 = w->tmp[pc]; }
            gir_store_field(w, base, si, f, v, v2);
            break;
        }
        case IRW_VARRAY: {      /* 진입의 타입 보기는 꼴이 이미 같다. 바이트를 새로 보면 길이가 맞아떨어져야 한다 */
            const int k_ = gir_viewk(w->u->ir, in->a);
            if (k_ == (int)w->sk[sp - 1]) break;
            const uint32_t n = st[sp - 1], e = gir_const(w, gir_esz(w->u->ir, k_)), q = w->next++, m = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i64 = div.u.nt %{}, %{}\n", PROVEN_ARG((unsigned)q), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)e));
            gir_bin(w, "mul", m, q, e);
            gir_trapif(w, gir_cmp1(w, "ne", m, n), 20);
            st[sp - 1] = q; w->sk[sp - 1] = (uint32_t)k_;
            break;
        }
        case IRW_LEN: w->sk[sp - 1] = 0; gir_fact(w, in, pc, st[sp - 1]); break;   /* [sp-1] 은 이미 원소 수다 */
        case IRW_INDEX: {
            const uint32_t i = st[--sp], n = st[sp - 1], p = st2[sp - 1];
            const int ek = w->sk[sp - 1];
            if (!(in->a & IR_POL_PROVEN)) gir_trapif(w, gir_cmp1(w, "uge", i, n), 13);
            const unsigned esz = gir_esz(w->u->ir, ek);
            const uint32_t a = gir_elem(w, p, i, esz);
            const int e_ = gir_ekind(ek);
            w->sk[sp - 1] = (uint32_t)e_;
            if (gir_is_struct(e_)) st[sp - 1] = a;
            else if (gir_is_slice(e_)) { st2[sp - 1] = a; st[sp - 1] = gir_const(w, esz / GIR_KSZ(e_)); }
            else st[sp - 1] = e_ == GIR_FLT ? gir_fload(w, a, esz) : gir_load(w, a, esz, (ek & 16) != 0);
            break;
        }
        case IRW_ALOAD: case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND: case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS: case IRW_AFENCE: case IRW_SFENCE:
            gir_atomic(w, in, &sp);
            break;
        case IRW_SAMESL: {       /* 같은 시작 · 같은 길이 */
            const uint32_t n = gir_cmp1(w, "eq", st[sp - 2], st[sp - 1]), p = gir_cmp1(w, "eq", st2[sp - 2], st2[sp - 1]), b = w->next++, r = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i1 = and %{}, %{}\n", PROVEN_ARG((unsigned)b), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)p));
            gir_pad(w); low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)b));
            sp -= 2; st[sp] = r; w->sk[sp++] = 0;
            break;
        }
        case IRW_ISTORE: {
            gir_nil(w, sp - 1, gir_ekind((int)w->sk[sp - 3]));
            uint32_t v = st[--sp];
            const uint32_t i = st[--sp], n = st[--sp], p = st2[sp];
            const unsigned esz = gir_esz(w->u->ir, (int)w->sk[sp]);
            const int e_ = gir_ekind((int)w->sk[sp]);
            if (!(in->a & IR_POL_PROVEN)) gir_trapif(w, gir_cmp1(w, "uge", i, n), 13);
            const uint32_t a = gir_elem(w, p, i, esz);
            if (gir_is_struct(e_)) { gir_copy(w, w->tmp[pc], v, esz); gir_copy(w, a, w->tmp[pc], esz); break; }   /* 같은 조각의 두 자리일 수 있다 — 겹친 memcpy 가 되지 않게 */
            if (e_ == GIR_FLT) { gir_fstore(w, a, v, esz); break; }
            if (esz < 8) {
                const uint32_t t = w->next++;
                gir_pad(w);
                low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)v));
                v = t;
            }
            gir_pad(w);
            low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a),
                    PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
            w->state = w->next++;
            break;
        }
        case IRW_SWAP: {         /* 두 원소를 맞바꾼다. 색인 검사는 VM 처럼 첫째 → 둘째, 값을 하나(0) 남긴다 */
            const uint32_t j = st[--sp], i = st[--sp], n = st[sp - 1], p = st2[sp - 1];
            const int sk_ = (int)w->sk[sp - 1];
            const unsigned esz = gir_esz(w->u->ir, sk_);
            if (!(in->a & IR_POL_PROVEN)) gir_trapif(w, gir_or1(w, gir_cmp1(w, "uge", i, n), gir_cmp1(w, "uge", j, n)), 13);
            const uint32_t a = gir_elem(w, p, i, esz), b = gir_elem(w, p, j, esz);
            for (unsigned at = 0; at < esz; ) {      /* 두 원소는 같거나 겹치지 않는다 — 조각마다 둘 다 읽고 둘 다 쓰면 i = j 여도 옳다 */
                const unsigned c = esz - at >= 8 ? 8 : esz - at >= 4 ? 4 : esz - at >= 2 ? 2 : 1;
                const uint32_t o_ = at ? gir_const(w, at) : 0, pa = at ? gir_elem(w, a, o_, 1) : a, pb = at ? gir_elem(w, b, o_, 1) : b;
                const uint32_t x = gir_rawload(w, pa, c), y = gir_rawload(w, pb, c);
                gir_rawstore(w, pa, y); gir_rawstore(w, pb, x);
                at += c;
            }
            st[sp - 1] = w->zero; w->sk[sp - 1] = 0;
            break;
        }
        case IRW_SUBSLICE: {
            const uint32_t hi = st[--sp], lo = st[--sp], n = st[sp - 1], p = st2[sp - 1];
            const unsigned esz = gir_esz(w->u->ir, (int)w->sk[sp - 1]);
            const uint32_t neg = gir_cmp1(w, "slt", lo, w->zero), back = gir_cmp1(w, "slt", hi, lo), past = gir_cmp1(w, "sgt", hi, n);
            gir_trapif(w, gir_or1(w, gir_or1(w, neg, back), past), 14);
            st2[sp - 1] = gir_elem(w, p, lo, esz);
            const uint32_t len = w->next++;
            gir_bin(w, "sub", len, hi, lo);
            st[sp - 1] = len;
            break;
        }
        case IRW_FIELD: {
            const low_ir_t *ir = w->u->ir;
            const proven_size_t si = (proven_size_t)gir_base((int)w->sk[sp - 1]);
            const low_ir_sfield_t *f = gir_field(ir, si, ir->fields[in->a]);
            if (!f) { w->bad = "a field this stage cannot read"; break; }
            const uint32_t a = gir_elem(w, st[sp - 1], gir_const(w, gir_foff(ir, si, f)), 1);
            if (gir_native(ir, si)) {
                const int fk = gir_fkind(ir, si, f);
                w->sk[sp - 1] = (uint32_t)fk;
                gir_get(w, a, fk, &st[sp - 1], &st2[sp - 1]);
                break;
            }
            if (f->sidx >= 0) { st[sp - 1] = a; w->sk[sp - 1] = (uint32_t)GIR_ST(f->sidx); break; }
            st[sp - 1] = gir_load_field(w, a, f);
            w->sk[sp - 1] = (uint32_t)gir_fkind(ir, si, f);
            break;
        }
        case IRW_FCONST: st[sp] = gir_bitsf(w, gir_const(w, (long long)in->a)); w->sk[sp++] = GIR_FLT; break;
        case IRW_BITCAST: st[sp - 1] = gir_bitcast(w, st[sp - 1], w->sk[sp - 1] == GIR_FLT, in->a); w->sk[sp - 1] = (in->a & IR_FLT_BIT) ? GIR_FLT : 0; break;
        case IRW_UNM: {          /* sqrt · abs — 정수의 abs 는 폭의 가장 작은 수에서 멈춘다 */
            const uint32_t x = st[sp - 1];
            if (w->sk[sp - 1] == GIR_FLT) { st[sp - 1] = gir_op1(w, (in->a & 0xf) ? "fabs" : "fsqrt", "f64", x); break; }
            const unsigned bits = (unsigned)((in->a >> 24) & 0xff);
            if ((in->a & 0x200000) && (in->a & 0x400000) && bits) gir_trapif(w, gir_cmp1(w, "eq", x, gir_const(w, bits < 64 ? gir_lo(bits, true) : INT64_MIN)), 1);
            const uint32_t r = w->next++;
            gir_bin(w, "sub", r, w->zero, x);
            st[sp - 1] = gir_select(w, gir_cmp1(w, "slt", x, w->zero), r, x);
            break;
        }
        case IRW_BINM: {         /* min · max — VM 의 `x < y ? x : y` 그대로(NaN 이 끼면 둘째) */
            const uint32_t b = st[--sp], a = st[sp - 1];
            const bool f = w->sk[sp - 1] == GIR_FLT, min = (in->a & 0xff) == 1;
            if (f) st[sp - 1] = gir_selty(w, "f64", gir_op2(w, min ? "fcmp.olt" : "fcmp.ogt", "i1", a, b), a, b);
            else {
                const uint32_t lt = gir_cmp1(w, (in->a & IR_BINM_UNS) ? "ult" : "slt", a, b);
                st[sp - 1] = min ? gir_select(w, lt, a, b) : gir_select(w, lt, b, a);
            }
            break;
        }
        case IRW_XCHK: {   /* `lw_xchk_b` 와 같은 뜻: 빈 조각은 안 겹치고, 「제자리」 짝은 같은 구간이면 된다. 트랩 15 */
            uint32_t a[2], len[2];
            sp -= 2;
            for (int z = 0; z < 2; z++) {
                const int sk_ = (int)w->sk[sp + z];
                const long own = gir_base(sk_);
                a[z] = own >= 0 ? st[sp + z] : st2[sp + z];
                if (own >= 0) len[z] = gir_const(w, (long long)gir_total(w->u->ir, (proven_size_t)own));
                else if (gir_esz(w->u->ir, sk_) > 1) { const uint32_t n = gir_const(w, gir_esz(w->u->ir, sk_)), m = w->next++; gir_bin(w, "mul", m, st[sp + z], n); len[z] = m; }
                else len[z] = st[sp + z];
            }
            const uint32_t e0 = gir_elem(w, a[0], len[0], 1), e1 = gir_elem(w, a[1], len[1], 1);
            uint32_t hit = gir_and1(w, gir_cmp1(w, "ne", len[0], w->zero), gir_cmp1(w, "ne", len[1], w->zero));
            hit = gir_and1(w, hit, gir_cmp1(w, "ult", a[0], e1));
            hit = gir_and1(w, hit, gir_cmp1(w, "ult", a[1], e0));
            if (in->a == IR_XCHK_IN) {
                const uint32_t same = gir_and1(w, gir_cmp1(w, "eq", a[0], a[1]), gir_cmp1(w, "eq", len[0], len[1]));
                const uint32_t x = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i1 = icmp.eq %{}, %{}\n", PROVEN_ARG((unsigned)x), PROVEN_ARG((unsigned)gir_wide(w, same)), PROVEN_ARG((unsigned)w->zero));
                hit = gir_and1(w, hit, x);
            }
            gir_trapif(w, hit, 15);
            st[sp] = w->zero; w->sk[sp] = 0; sp++;
            break;
        }
        case IRW_DROP:  sp--; break;
        case IRW_WRAP_SOME: case IRW_WRAP_OK: {
            const int p = (int)w->sk[sp - 1];
            gir_wrapv(w, p, in->w == IRW_WRAP_OK, &st[sp - 1], &st2[sp - 1]);
            w->sk[sp - 1] = (uint32_t)gir_wrapk(p, in->w == IRW_WRAP_OK);
            break;
        }
        case IRW_WRAP_NONE: case IRW_WRAP_ERR: {
            const int k_ = w->u->op[w->di].wk[pc];
            const bool err = in->w == IRW_WRAP_ERR;
            gir_empty(w, k_, err, err ? gir_const(w, (long long)in->a) : 0, &st[sp], &st2[sp]);
            w->sk[sp++] = (uint32_t)k_;
            break;
        }
        case IRW_STR: {
            const proven_size_t i = (proven_size_t)in->a;
            const uint32_t p = w->next++, n = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$s{}\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((size_t)i));
            gir_pad(w); low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)n), PROVEN_ARG((size_t)w->u->ir->strs[i].size));
            w->u->rt->str[i] = true;
            st[sp] = n; st2[sp] = p; w->sk[sp++] = GIR_K(1, 0);
            break;
        }
        case IRW_EXTERN: {
            const proven_size_t e = (proven_size_t)(in->a & 0xffff);
            const low_ir_def_t *x = &w->u->ir->defs[e];
            uint32_t arg[LOW_MAX_PARAMS] = { 0 };
            for (proven_size_t q = 0; q < x->nparams && q < LOW_MAX_PARAMS; q++) {
                if (((x->param_cap >> q) & 1u) || gir_is_slice((int)w->u->op[e].pk[q])) continue;
                arg[q] = w->val[q];
                const unsigned cw = gir_cparam(x, q);
                if (cw == 64 || w->u->op[e].pk[q]) continue;
                arg[q] = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)arg[q]), PROVEN_ARG(cw & 0xff), PROVEN_ARG((unsigned)w->val[q]));
            }
            const unsigned rw = gir_cret(x);
            const int xk = w->u->op[e].rk;
            const uint32_t r = gir_is_struct(xk) ? w->tmp[pc] : w->next++, ns = w->next++;
            gir_pad(w);
            if (xk == GIR_FLT) low_fpf(w->out, "%{}: f64, ", PROVEN_ARG((unsigned)r));
            else if (!gir_is_struct(xk)) low_fpf(w->out, "%{}: i{}, ", PROVEN_ARG((unsigned)r), PROVEN_ARG(rw & 0xff));
            low_fpf(w->out, "${} = call ", PROVEN_ARG((unsigned)ns));
            gir_symbol(w->out, x->link_name, 0, false, "");
            low_putc(w->out, '(');
            if (gir_is_struct(xk)) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)r));
            for (proven_size_t q = 0; q < x->nparams && q < LOW_MAX_PARAMS; q++) {
                if ((x->param_cap >> q) & 1u) continue;
                if (gir_is_slice((int)w->u->op[e].pk[q])) low_fpf(w->out, "%{}, %{}, ", PROVEN_ARG((unsigned)val2[q]), PROVEN_ARG((unsigned)w->val[q]));
                else low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)arg[q]));
            }
            low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            uint32_t v = r;
            if (!xk && (rw & 0xff) < 64) {
                v = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)v), proven_arg_cstr((rw & 0x100) ? "sext" : "zext"), PROVEN_ARG((unsigned)r));
            }
            st[sp] = v; w->sk[sp++] = (uint32_t)xk;
            break;
        }
        case IRW_ARGC: {
            const uint32_t a = w->next++, x = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$argc\n", PROVEN_ARG((unsigned)a));
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = load %{}, ${} align=8\n", PROVEN_ARG((unsigned)x), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->argc = true;
            st[sp] = x; w->sk[sp++] = 0;
            break;
        }
        case IRW_ARGV: {      /*  `(길이, 주소)` 를 내는 도우미 — 길이 -1 = none */
            const uint32_t len = w->next++, p = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i64, %{}: ptr, ${} = call @lw$", PROVEN_ARG((unsigned)len), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)ns));
            low_puts(w->out, "arg"); w->u->rt->lwarg = w->u->rt->argc = w->u->rt->strlen_ = true;
            low_fpf(w->out, "(%{}, ${})\n", PROVEN_ARG((unsigned)st[sp - 1]), PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            st[sp - 1] = len; st2[sp - 1] = p; w->sk[sp - 1] = GIR_OSL(GIR_K(1, 0));
            break;
        }
        case IRW_LBUF: case IRW_LBUFC: {
            const unsigned long long off = (unsigned long long)in->a & 0xffffffffull, hi = (unsigned long long)in->a >> 32;
            const unsigned long long len = in->w == IRW_LBUF ? hi : (unsigned long long)w->u->ir->strs[hi].size;
            const uint32_t n = gir_const(w, (long long)len), o = gir_const(w, (long long)off), p = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: ptr = ptradd %{}, %{}\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)w->lbuf), PROVEN_ARG((unsigned)o));
            gir_fill(w, p, in->w == IRW_LBUF ? -1 : (long long)hi, n);
            st[sp] = n; st2[sp] = p; w->sk[sp++] = GIR_K(1, 0);
            break;
        }
        case IRW_BFILL: {      /* 할당기가 준 바이트를 나열의 본으로 — 모자라면 멈춘다 */
            const unsigned long long len = (unsigned long long)in->a >> 32, si1 = (unsigned long long)in->a & 0xffffffffull;
            const uint32_t n = gir_const(w, (long long)len);
            gir_trapif(w, gir_cmp1(w, "ult", st[sp - 1], n), 29);
            gir_fill(w, st2[sp - 1], (long long)si1 - 1, n);
            st[sp - 1] = n; w->sk[sp - 1] = GIR_K(1, 0);
            break;
        }
        case IRW_SCOPY: {      /* 겹쳐도 옳게 — 두 조각의 바이트 수가 다르면 멈춘다 */
            const uint32_t db = gir_nbytes(w, sp - 2), sb = gir_nbytes(w, sp - 1), r = w->next++, ns = w->next++;
            gir_trapif(w, gir_cmp1(w, "ne", db, sb), 30);
            gir_pad(w); low_fpf(w->out, "%{}: ptr, ${} = call @memmove(%{}, %{}, %{}, ${})\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)st2[sp - 2]), PROVEN_ARG((unsigned)st2[sp - 1]), PROVEN_ARG((unsigned)db), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->memmove_ = true; sp -= 2;
            st[sp] = w->zero; w->sk[sp++] = 0;
            break;
        }
        case IRW_FINDBYTE: {
            const uint32_t r = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = call @lw$find(%{}, %{}, %{}, ${})\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)st2[sp - 2]), PROVEN_ARG((unsigned)st[sp - 2]), PROVEN_ARG((unsigned)st[sp - 1]), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->find = true; sp -= 2;
            st[sp] = r; w->sk[sp++] = 0;
            break;
        }
        case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK: {
            gir_rt *rt = w->u->rt;
            if (rt->cffi && in->w == IRW_FWRITE) {
                const uint32_t f = w->next++;
                gir_pad(w); low_fpf(w->out, "${} = call @lw$flush(${})\n", PROVEN_ARG((unsigned)f), PROVEN_ARG((unsigned)w->state));
                w->state = f;
            }
            const uint32_t n = in->w == IRW_FSEEK ? 3 : in->w == IRW_FCLOSE ? 1 : 2;
            uint32_t dev = st[sp - n];
            if (in->w != IRW_FOPEN && in->a) {      /* `cap file_system` 으로 부른 자리 */
                const uint32_t v = w->next++, ns = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = call @lw$io_file(%{}, ${})\n", PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)dev), PROVEN_ARG((unsigned)w->state));
                dev = v; w->state = ns; rt->iofile = true;
            }
            const uint32_t r = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = call @lw$io_{}(", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns),
                                proven_arg_cstr(in->w == IRW_FOPEN ? "open" : in->w == IRW_FREAD ? "read" : in->w == IRW_FWRITE ? "write" : in->w == IRW_FCLOSE ? "close" : "seek"));
            if (in->w == IRW_FOPEN) low_fpf(w->out, "%{}, %{}, %{}, ", PROVEN_ARG((unsigned)st2[sp - 2]), PROVEN_ARG((unsigned)st[sp - 2]), PROVEN_ARG((unsigned)st[sp - 1]));
            else low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)dev));
            if (in->w == IRW_FREAD || in->w == IRW_FWRITE) low_fpf(w->out, "%{}, %{}, ", PROVEN_ARG((unsigned)st2[sp - 1]), PROVEN_ARG((unsigned)st[sp - 1]));
            if (in->w == IRW_FSEEK) low_fpf(w->out, "%{}, %{}, ", PROVEN_ARG((unsigned)st[sp - 2]), PROVEN_ARG((unsigned)st[sp - 1]));
            low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
            *(in->w == IRW_FOPEN ? &rt->ioopen : in->w == IRW_FREAD ? &rt->ioread : in->w == IRW_FWRITE ? &rt->iowrite : in->w == IRW_FCLOSE ? &rt->ioclose : &rt->ioseek) = true;
            if (in->w == IRW_FWRITE) rt->write = true;
            w->state = ns; sp -= n;
            st[sp] = r; w->sk[sp++] = 0;
            break;
        }
        default: {      /* 도우미를 부르기만 하는 낱말 — 표가 안다 */
            const gir_leaf *lf = gir_leaf_of(in->w);
            if (!lf) break;      /* br · brz · switch · ret — 구조의 토큰이 낸다 */
            const uint32_t root = lf->in[0] == 'r' ? gir_const(w, in->a ? 1 : 0) : 0;
            const uint32_t r = lf->out == 'v' ? 0 : w->next++, r2 = lf->out == 's' || lf->out == 'o' ? w->next++ : 0, ns = w->next++;
            uint32_t n = 0;
            for (const char *c = lf->in; *c; c++) n += *c != 'r';
            sp -= n;
            gir_pad(w);
            if (lf->out != 'v') low_fpf(w->out, "%{}: i64, ", PROVEN_ARG((unsigned)r));
            if (r2) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)r2), proven_arg_cstr(lf->out == 's' ? "ptr" : "i64"));
            low_fpf(w->out, "${} = call @lw${}(", PROVEN_ARG((unsigned)ns), proven_arg_cstr(lf->fn ? lf->fn : lf->part));
            uint32_t at = sp;
            for (const char *c = lf->in; *c; c++) {
                if (*c == 'r') low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)root));
                else if (*c == 'b' || *c == 'w') { low_fpf(w->out, "%{}, %{}, ", PROVEN_ARG((unsigned)st2[at]), PROVEN_ARG((unsigned)st[at])); at++; }
                else low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)st[at++]));
            }
            low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            gir_rt_part(w->u->rt, lf->part);
            if (in->w == IRW_PSPAWN) w->u->rt->argc = true;      /* 환경은 인자 목록의 바로 뒤에 있다 */
            if (lf->out == 'v') break;
            st[sp] = r; st2[sp] = r2; w->sk[sp++] = lf->out == 's' ? (uint32_t)GIR_OSL(GIR_K(1, 0)) : lf->out == 'o' ? GIR_OPT : 0;
            break;
        }
        case IRW_WRITE: {
            if (w->u->rt->cffi) {
                const uint32_t f = w->next++;
                gir_pad(w); low_fpf(w->out, "${} = call @lw$flush(${})\n", PROVEN_ARG((unsigned)f), PROVEN_ARG((unsigned)w->state));
                w->state = f;
            }
            const uint32_t n = st[sp - 1], p = st2[sp - 1], fd = st[sp - 2], r = w->next++, ns = w->next++;
            sp -= 2;
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = call @lw$write(%{}, %{}, %{}, ${})\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)fd), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->lwwrite = w->u->rt->write = true;
            st[sp] = r; w->sk[sp++] = 0;
            break;
        }
        case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR: {
            const int k_ = (int)w->sk[sp - 1];
            if (gir_is_opt(k_)) st[sp - 1] = gir_cmp(w, "eq", st2[sp - 1], gir_const(w, in->w == IRW_ISSOME ? 1 : in->w == IRW_ISOK ? 3 : 4));
            else if (k_ == GIR_ROPT) st[sp - 1] = gir_cmp(w, in->w == IRW_ISOK ? "ne" : "eq", st2[sp - 1], gir_const(w, 4));
            else st[sp - 1] = gir_cmp(w, in->w == IRW_ISERR ? "slt" : "sge", st[sp - 1], w->zero);
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_HASVAL:    /* `value_or` 가 먼저 묻는 것 — 값이 있는 갈래인가 */
        case IRW_VALOR: {
            if (in->w == IRW_VALOR) { sp--; if (w->sk[sp - 1] == GIR_OPTW) gir_nil(w, sp, GIR_W128); }
            const int k_ = (int)w->sk[sp - 1];
            const uint32_t d1 = in->w == IRW_VALOR && w->sk[sp] == GIR_FLT ? gir_fbits(w, st[sp]) : st[sp], d2 = st2[sp];
            const uint32_t has = gir_is_opt(k_) ? gir_or1(w, gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 1)), gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 3)))
                                               : gir_cmp1(w, "sge", st[sp - 1], w->zero);
            if (in->w == IRW_HASVAL) { st[sp - 1] = gir_wide(w, has); w->sk[sp - 1] = 0; break; }
            st[sp - 1] = gir_selty(w, gir_k1ty(k_), has, st[sp - 1], d1);
            if (gir_is_len(k_)) st2[sp - 1] = gir_selty(w, "ptr", has, st2[sp - 1], d2);
            if (k_ == GIR_OPTF) st[sp - 1] = gir_bitsf(w, st[sp - 1]);
            w->sk[sp - 1] = k_ == GIR_OPTF ? GIR_FLT : k_ == GIR_OPTW ? GIR_W128 : k_ == GIR_OPT ? 0 : (uint32_t)(k_ & 0x3f);
            break;
        }
        case IRW_SOMEVAL: case IRW_OKVAL: case IRW_ERRVAL: {   /* VM 과 같이: 다른 갈래면 멈춘다 */
            const int k_ = (int)w->sk[sp - 1];
            const uint32_t a = st[sp - 1], b = st2[sp - 1];
            const unsigned code = in->w == IRW_SOMEVAL ? 16 : in->w == IRW_OKVAL ? 17 : 18;
            if (gir_is_opt(k_)) gir_trapif(w, gir_cmp1(w, "ne", b, gir_const(w, in->w == IRW_SOMEVAL ? 1 : in->w == IRW_OKVAL ? 3 : 4)), code);
            else if (k_ == GIR_ROPT) gir_trapif(w, gir_cmp1(w, in->w == IRW_OKVAL ? "eq" : "ne", b, gir_const(w, 4)), code);
            else gir_trapif(w, gir_cmp1(w, in->w == IRW_ERRVAL ? "sge" : "slt", a, w->zero), code);
            if (in->w == IRW_ERRVAL) { st[sp - 1] = gir_errcode(w, k_, a); w->sk[sp - 1] = 0; break; }
            gir_take(w, sp - 1, in->w == IRW_OKVAL);
            break;
        }
        case IRW_TRY: {   /* 오류면 여기서 그 오류를 돌려준다(VM 의 «propagate»), 아니면 알맹이 */
            const int k_ = (int)w->sk[sp - 1];
            const uint32_t c = gir_iserr(w, k_, st[sp - 1], st2[sp - 1]);
            gir_pad(w); low_fpf(w->out, "if %{} {{\n", PROVEN_ARG((unsigned)c));
            w->indent++;
            uint32_t a, b;
            const uint32_t before = w->state;       /* 돌아가는 갈래가 만든 상태는 그 갈래 밖에 없다 */
            gir_empty(w, w->rk, true, gir_errcode(w, k_, st[sp - 1]), &a, &b);
            gir_return(w, a, b);
            w->state = before;
            w->indent--;
            gir_pad(w); low_puts(w->out, "} else {\n");
            gir_pad(w); low_puts(w->out, "  yield\n");
            gir_pad(w); low_puts(w->out, "}\n");
            gir_take(w, sp - 1, true);
            break;
        }
        case IRW_ELSE_NONE: {  /* 오류를 버린다: error → none, ok → some */
            const int k_ = (int)w->sk[sp - 1];
            const uint32_t e = gir_iserr(w, k_, st[sp - 1], st2[sp - 1]);
            if (gir_is_opt(k_)) {
                st2[sp - 1] = gir_select(w, e, gir_const(w, 2), gir_const(w, 1));
                st[sp - 1] = k_ == GIR_OPTW ? gir_selty(w, "i128", e, gir_const128(w, 0, 0), st[sp - 1]) : gir_select(w, e, w->zero, st[sp - 1]);
            } else st[sp - 1] = gir_select(w, e, gir_const(w, -1), st[sp - 1]);
            w->sk[sp - 1] = (uint32_t)gir_wrapk(gir_unwrapk(k_, true), false);
            break;
        }
        case IRW_ELSE_ERR: {    /* 없음에 이름을 준다: none → error, some → ok */
            const int k_ = (int)w->sk[sp - 1];
            if (gir_is_opt(k_)) {
                const uint32_t e = gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 2));
                st2[sp - 1] = gir_select(w, e, gir_const(w, 4), gir_const(w, 3));
                st[sp - 1] = k_ == GIR_OPTW ? gir_selty(w, "i128", e, gir_const128(w, 0, (unsigned long long)in->a), st[sp - 1]) : gir_select(w, e, gir_const(w, (long long)in->a), st[sp - 1]);
            } else st[sp - 1] = gir_select(w, gir_cmp1(w, "slt", st[sp - 1], w->zero), gir_const(w, -1 - (long long)in->a), st[sp - 1]);
            w->sk[sp - 1] = (uint32_t)gir_wrapk(gir_unwrapk(k_, false), true);
            break;
        }
        case IRW_CONST:
            gir_pad(w);
            low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((long long)in->a));
            st[sp++] = w->next++;
            break;
        case IRW_NOT: { uint32_t a = st[--sp]; st[sp++] = gir_cmp(w, "eq", a, w->zero); break; }
        case IRW_AND: case IRW_OR: {
            uint32_t b = st[--sp], a = st[--sp];
            uint32_t x = gir_cmp(w, "ne", a, w->zero), y = gir_cmp(w, "ne", b, w->zero), r = w->next++;
            gir_bin(w, in->w == IRW_AND ? "and" : "or", r, x, y);
            st[sp++] = r;
            break;
        }
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: {
            uint32_t b = st[--sp], a = st[--sp], r = w->next++;
            gir_bin(w, in->w == IRW_BAND ? "and" : in->w == IRW_BOR ? "or" : "xor", r, a, b);
            st[sp++] = r;
            break;
        }
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: {
            /* VM 과 같이: 부호를 모르는 견줌은 부호 있게 */
            const bool sg = !(in->a & IR_TY_KNOWN) || (in->a & IR_TY_SIGNED);
            const char *p = in->w == IRW_EQ ? "eq" : in->w == IRW_NE ? "ne" : in->w == IRW_LT ? (sg ? "slt" : "ult")
                          : in->w == IRW_LE ? (sg ? "sle" : "ule") : in->w == IRW_GT ? (sg ? "sgt" : "ugt") : (sg ? "sge" : "uge");
            uint32_t b = st[--sp], a = st[--sp];
            st[sp++] = gir_cmp(w, p, a, b);
            break;
        }
        case IRW_DIV: case IRW_MOD: {   /* VM 의 차례: 0 → (부호 있으면) MIN / -1 → 몫 · 나머지. lowend 의 트랩에는 번호가 없어 앞에서 잰다. */
            const bool sg = !(in->a & IR_TY_KNOWN) || (in->a & IR_TY_SIGNED);
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            uint32_t b = st[--sp], a = st[--sp];
            gir_trapif(w, gir_cmp1(w, "eq", b, w->zero), in->w == IRW_DIV ? 6 : 7);
            uint32_t r;
            if (in->w == IRW_DIV) {
                if (sg) {
                    const uint32_t lo = gir_cmp1(w, "eq", a, gir_const(w, bits < 64 ? gir_lo(bits, true) : INT64_MIN));
                    gir_trapif(w, gir_and1(w, lo, gir_cmp1(w, "eq", b, gir_const(w, -1))), 1);
                }
                r = w->next++;
                gir_bin(w, sg ? "div.s.nt" : "div.u.nt", r, a, b);
            } else if (!sg) {
                r = w->next++;
                gir_bin(w, "rem.u.nt", r, a, b);
            } else {
                /* 제수 -1 은 1 로 바꿔 셈한다(답 0 은 같고 MIN % -1 이 없어진다). 나머지의 부호는 제수를 따른다. */
                const uint32_t d = gir_select(w, gir_cmp1(w, "eq", b, gir_const(w, -1)), gir_const(w, 1), b);
                const uint32_t m = w->next++;
                gir_bin(w, "rem.s.nt", m, a, d);
                const uint32_t nz = gir_cmp1(w, "ne", m, w->zero);
                const uint32_t x = w->next++;
                gir_bin(w, "xor", x, m, b);
                const uint32_t fix = gir_and1(w, nz, gir_cmp1(w, "slt", x, w->zero));
                const uint32_t sum = w->next++;
                gir_bin(w, "add", sum, m, b);
                r = gir_select(w, fix, sum, m);
            }
            st[sp++] = r;
            break;
        }
        case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: {   /* 양은 폭보다 작아야 한다(`wrap_*` 은 폭으로 가린다) */
            const bool sg = (in->a & IR_TY_SIGNED) != 0, left = in->w == IRW_SHL || in->w == IRW_WSHL;
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            uint32_t n = st[--sp], a = st[--sp];
            if (in->w == IRW_SHL || in->w == IRW_SHR) gir_trapif(w, gir_cmp1(w, "uge", n, gir_const(w, bits)), 8);
            else { const uint32_t m = gir_const(w, bits - 1), x = w->next++; gir_bin(w, "and", x, n, m); n = x; }
            if (!left && !sg) a = gir_wrap(w, a, bits, false);
            const uint32_t r = w->next++;
            gir_bin(w, left ? "shl" : sg ? "shr.s" : "shr.u", r, a, n);
            st[sp++] = gir_wrap(w, r, bits, sg);
            break;
        }
        case IRW_ROTL: case IRW_ROTR: {      /* lowend 의 `rotl` 은 양을 폭으로 가린다 — 오른쪽은 양의 부호를 뒤집은 왼쪽이다 */
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            char ty[8];
            low_bfmt(ty, sizeof ty, "i{}", PROVEN_ARG(bits));
            uint32_t n = st[--sp], a = st[sp - 1];
            if (in->w == IRW_ROTR) { const uint32_t m = w->next++; gir_bin(w, "sub", m, w->zero, n); n = m; }
            if (bits < 64) { a = gir_op1(w, "trunc", ty, a); n = gir_op1(w, "trunc", ty, n); }
            a = gir_op2(w, "rotl", ty, a, n);
            st[sp - 1] = bits < 64 ? gir_op1(w, (in->a & IR_TY_SIGNED) ? "sext" : "zext", "i64", a) : a;
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_CLZ: case IRW_CTZ: case IRW_POPCNT: case IRW_BSWAP: {
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            uint32_t a = st[sp - 1];
            if (in->w == IRW_BSWAP && bits == 8) break;
            const char *op = in->w == IRW_CLZ ? "clz" : in->w == IRW_CTZ ? "ctz" : in->w == IRW_POPCNT ? "popcnt" : "bswap";
            if (bits < 64) { const uint32_t t = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(bits), PROVEN_ARG((unsigned)a)); a = t; }
            uint32_t r = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i{} = {} %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG(bits), proven_arg_cstr(op), PROVEN_ARG((unsigned)a));
            if (bits < 64) { const uint32_t x = w->next++; gir_pad(w); low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)x),
                                proven_arg_cstr(in->w == IRW_BSWAP && (in->a & IR_TY_SIGNED) ? "sext" : "zext"), PROVEN_ARG((unsigned)r)); r = x; }
            st[sp - 1] = r;
            break;
        }
        case IRW_MULHI: { const uint32_t b = st[--sp], a = st[--sp], r = w->next++; gir_bin(w, "mulhi.u", r, a, b); st[sp++] = r; break; }
        case IRW_BNOT: {
            const bool sg = (in->a & IR_TY_SIGNED) != 0;
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            const uint32_t a = st[--sp], ones = gir_const(w, -1), r = w->next++;
            gir_bin(w, "xor", r, a, ones);
            st[sp++] = gir_wrap(w, r, bits, sg);
            break;
        }
        case IRW_ASSERT: {   /* 증명된 출구 검사는 C 뒤끝처럼 지운다. 들머리 `requires` 는 언제나 잰다. */
            const uint32_t v = st[--sp];
            if (!((in->a & 3) && (in->a & IR_POL_PROVEN)))
                gir_trapif(w, gir_cmp1(w, "eq", v, w->zero), (in->a & 10) ? 11 : (in->a & 16) ? 41 : (in->a & 1) ? 10 : 9);
            break;
        }
        case IRW_PANIC: break;   /* 블록의 끝 — 구조의 HALT 가 낸다 */
        case IRW_ADD: case IRW_SUB: case IRW_MUL: {
            const char *m = in->w == IRW_ADD ? "add" : in->w == IRW_SUB ? "sub" : "mul";
            const char *sg = (in->a & IR_TY_SIGNED) ? "s" : "u";
            uint32_t b = st[--sp], a = st[--sp];
            const unsigned bits = gir_untyped(in) ? 64 : (unsigned)(in->a & 0xff);
            const bool sign = (in->a & IR_TY_SIGNED) != 0, wrap = (in->a & IR_POL_WRAP) != 0;
            const bool chk = gir_checked(in), sat = !chk && !wrap && (in->a & IR_POL_SAT);
            if (!chk && (gir_untyped(in) || wrap || (in->a & IR_POL_PROVEN))) {      /* 검사 없는 자리 */
                uint32_t r = w->next++;
                gir_bin(w, m, r, a, b);
                st[sp++] = wrap ? gir_wrap(w, r, bits, sign) : r;
            } else {
                /* 좁은 폭은 i64 에서 셈하고 범위를 본다. 64 비트 넘침(u32·u32 가 그럴 수 있다)은 넘침 깃발로. */
                uint32_t r = w->next++, ov = w->next++;
                gir_pad(w);
                low_fpf(w->out, "%{}: i64, %{}: i1 = {}o.{} %{}, %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ov),
                        proven_arg_cstr(m), proven_arg_cstr(bits < 64 ? "s" : sg), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
                if (bits < 64) ov = gir_or1(w, ov, gir_outside(w, r, gir_lo(bits, sign), gir_hi(bits, sign)));
                if (chk) {
                    st2[sp] = gir_select(w, ov, gir_const(w, 2), gir_const(w, 1));
                    r = gir_select(w, ov, w->zero, r);
                } else if (sat) {        /* 끝값은 VM 과 같은 식으로 고른다 */
                    const uint32_t hi = gir_const(w, bits < 64 ? gir_hi(bits, sign) : sign ? INT64_MAX : -1), lo = gir_const(w, bits < 64 ? gir_lo(bits, sign) : sign ? INT64_MIN : 0);
                    uint32_t end = in->w == IRW_SUB ? lo : hi;
                    if (sign) {
                        if (in->w == IRW_ADD) end = gir_select(w, gir_cmp1(w, "sgt", a, w->zero), hi, lo);
                        else if (in->w == IRW_SUB) end = gir_select(w, gir_cmp1(w, "slt", a, b), lo, hi);
                        else { const uint32_t x = w->next++; gir_bin(w, "xor", x, a, b); end = gir_select(w, gir_cmp1(w, "slt", x, w->zero), lo, hi); }
                    }
                    r = gir_select(w, ov, end, r);
                } else gir_trapif(w, ov, 1);
                st[sp++] = r;
            }
            break;
        }
        case IRW_CAST: st[sp - 1] = gir_convert(w, st[sp - 1], in->a, &st2[sp - 1]); break;
        case IRW_NEG: {          /* 0 - x, 폭에 안 들면 트랩 */
            const bool known = (in->a & IR_TY_KNOWN) != 0, sign = !known || (in->a & IR_TY_SIGNED);
            const unsigned bits = known && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            const uint32_t x = st[sp - 1];
            gir_trapif(w, sign ? gir_cmp1(w, "eq", x, gir_const(w, bits < 64 ? gir_lo(bits, true) : INT64_MIN)) : gir_cmp1(w, "ne", x, w->zero), 1);
            const uint32_t r = w->next++;
            gir_bin(w, "sub", r, w->zero, x);
            st[sp - 1] = r;
            break;
        }
        case IRW_CALL: {
            const proven_size_t c = IR_CALL_IDX(in->a);
            const low_ir_def_t *t = &w->u->ir->defs[c];
            const bool counted = w->u->depth[c];
            if (counted && w->depth == GIR_UNDEF) { w->bad = "a counted callee under an uncounted caller"; break; }
            sp -= (uint32_t)t->nparams;
            const uint32_t *tk = w->u->op[c].pk;
            if (t->is_actor) { gir_nil(w, sp, (int)tk[0]); gir_nilcheck(w, st[sp], 43); }
            if (!(in->a & IR_POL_PROVEN))      /* 증명되지 않은 부름 — 타입 범위를 여기서 잰다(VM 과 같은 자리) */
                for (proven_size_t q = 0; q < t->nparams && q < LOW_MAX_PARAMS; q++)
                    if (t->prng[q].has_rng && !tk[q]) gir_trapif(w, gir_outside(w, st[sp + q], t->prng[q].rlo, t->prng[q].rhi), 4);
            const int rk = w->u->op[c].rk;
            uint32_t a, b;
            for (proven_size_t q = 0; q < t->nparams && q < LOW_MAX_PARAMS; q++) gir_nil(w, sp + (uint32_t)q, (int)tk[q]);
            if (in->a & IR_CALL_PD && gir_pd_open(w->u, w->di, pc, NULL) != GIR_UNDEF) {      /* `parallel do` 의 갈래 — 실어 두고 끝 갈래에서 함께 돌린다 */
                gir_pd_call(w, pc, c, st + sp, st2 + sp, &a);
                w->sk[sp] = (uint32_t)rk; st2[sp] = 0; st[sp++] = a;
                break;
            }
            gir_cut cut;
            if (gir_split(w->u, w->di, in, &cut)) a = gir_split_call(w, pc, c, &cut, st + sp, st2 + sp), b = 0;
            else if (t->is_actor) gir_send(w, pc, in, st + sp, st2 + sp, &a, &b);
            else gir_callop(w, c, w->depth, st + sp, st2 + sp, w->tmp[pc], &a, &b);
            w->sk[sp] = (uint32_t)(t->is_actor && (in->a & IR_CALL_TRY) ? gir_wrapk(rk, true) : rk);
            st2[sp] = b; st[sp++] = a;
            break;
        }
        }
        if (gir_makes_int(in->w)) w->sk[sp - 1] = gir_checked(in) ? GIR_OPT : 0;
        if ((in->w == IRW_SUBSLICE || in->w == IRW_FIELD || in->w == IRW_CALL) && sp && gir_is_slice((int)w->sk[sp - 1]) && in[1].w != IRW_LEN && gir_readables(w->u, w->di))
            gir_readable(w, st2[sp - 1], st[sp - 1], (int)w->sk[sp - 1]);
    }
    if (sp && k->end > k->first && w->d->code[k->end - 1].w == IRW_RET) gir_nil(w, sp - 1, w->rk);
    for (uint32_t q = 0; q < k->nsucc; q++)      /* 가는 블록이 128 비트로 받는 자리의 평범한 정수 */
        for (uint32_t i = 0, t = w->g->succ[k->succ_at + q]; i < sp && i < w->l->depth[t]; i++) gir_nil(w, i, gir_vkind(w, t, LOW_LIVE_STACK0 + i) == GIR_W128 ? GIR_W128 : 0);
    if (sp) { w->top = st[sp - 1]; w->top2 = st2[sp - 1]; }
}

/* 서명의 매개변수를 적고, 값 번호를 `len`(스칼라면 그 값) · `ptr` 에 담는다. 다음 빈 번호를 돌려준다. */
static uint32_t gir_params(low_out_t *out, const low_ir_def_t *d, const uint32_t *pk, uint32_t first, uint32_t *len, uint32_t *ptr) {
    for (proven_size_t q = 0; q < d->nparams; q++) {
        if (q < LOW_MAX_PARAMS && gir_is_struct((int)pk[q])) { low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)first)); len[q] = first++; continue; }
        if (q < LOW_MAX_PARAMS && gir_is_pair((int)pk[q])) { low_fpf(out, "%{}: {}, ", PROVEN_ARG((unsigned)first), proven_arg_cstr(gir_k2ty((int)pk[q]))); ptr[q] = first++; }
        low_fpf(out, "%{}: {}, ", PROVEN_ARG((unsigned)first), proven_arg_cstr(gir_k1ty(q < LOW_MAX_PARAMS ? (int)pk[q] : 0)));
        len[q] = first++;
    }
    return first;
}

/* `slice bool` 의 원소(와 구조체 조각의 `bool` 칸, 원소 안의 자리 off)는 0 · 1 — 입구의 반복 */
static void gir_bool_bytes(gir_w *w, uint32_t p, uint32_t n, unsigned esz, unsigned off) {
    const uint32_t zero = gir_const(w, 0), one = gir_const(w, 1), out = w->next++, i = w->next++, s = w->next++;
    gir_pad(w);
    low_fpf(w->out, "${} = loop (%{}: i64 = %{}, ${} = ${}) {{\n", PROVEN_ARG((unsigned)out), PROVEN_ARG((unsigned)i), PROVEN_ARG((unsigned)zero),
            PROVEN_ARG((unsigned)s), PROVEN_ARG((unsigned)w->state));
    w->indent++;
    w->state = s;
    const uint32_t done = gir_cmp1(w, "uge", i, n);
    gir_pad(w); low_fpf(w->out, "if %{} {{\n", PROVEN_ARG((unsigned)done));
    w->indent++; gir_pad(w); low_fpf(w->out, "exit 1, ${}\n", PROVEN_ARG((unsigned)s)); w->indent--;
    gir_pad(w); low_puts(w->out, "} else {\n");
    w->indent++; gir_pad(w); low_puts(w->out, "yield\n"); w->indent--;
    gir_pad(w); low_puts(w->out, "}\n");
    uint32_t at = gir_elem(w, p, i, esz);
    if (off) at = gir_elem(w, at, gir_const(w, off), 1);
    gir_trapif(w, gir_cmp1(w, "ugt", gir_load(w, at, 1, false), one), 4);
    const uint32_t j = w->next++;
    gir_bin(w, "add", j, i, one);
    gir_pad(w); low_fpf(w->out, "next %{}, ${}\n", PROVEN_ARG((unsigned)j), PROVEN_ARG((unsigned)w->state));
    w->indent--;
    gir_pad(w); low_puts(w->out, "}\n");
    w->state = out;
}

/* 구조체 인자의 `bool` 칸은 0 · 1 — 안에 든 구조체까지 */
static void gir_bool_fields(gir_w *w, const low_ir_t *ir, proven_size_t si, uint32_t p) {
    for (proven_size_t i = 0; i < ir->structs[si].nf; i++) {
        const low_ir_sfield_t *f = &ir->structs[si].f[i];
        if (f->arrn || f->boxed) continue;
        if (f->sidx >= 0) gir_bool_fields(w, ir, (proven_size_t)f->sidx, gir_elem(w, p, gir_const(w, f->off), 1));
        else if (gir_field_bool(f) && f->size == 1) {
            const uint32_t x = gir_load(w, gir_elem(w, p, gir_const(w, f->off), 1), 1, false);
            gir_trapif(w, gir_cmp1(w, "ugt", x, gir_const(w, 1)), 4);
        }
    }
}

/* 서명의 결과 자리 */
static const char *gir_rtypes(int rk) {
    if (gir_is_lanes(rk)) {
        const char *t = gir_lty(rk);
        static const char *const with[] = { "v16xi8, ", "v8xi16, ", "v4xi32, ", "v2xi64, ", "v4xf32, ", "v2xf64, " };
        for (size_t i = 0; i < sizeof with / sizeof with[0]; i++) if (!strncmp(with[i], t, 6)) return with[i];
    }
    return gir_is_struct(rk) ? "" : rk == GIR_OPTW ? "i64, i128, " : gir_is_tag(rk) ? "i64, i64, " : gir_is_len(rk) ? "i64, ptr, " : rk == GIR_FLT ? "f64, " : rk == GIR_W128 ? "i128, " : gir_is_ref(rk) ? "ptr, " : "i64, ";
}

/* 밖에서 부르는 이름 — 타입 범위를 재고, 깊이 0 으로 안쪽 판을 부른다. */
static void gir_entry(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_def_t *d = &u->ir->defs[di];
    const uint32_t n = (uint32_t)d->nparams;
    const uint32_t *pk = u->op[di].pk;
    uint32_t len[LOW_MAX_PARAMS] = { 0 }, ptr[LOW_MAX_PARAMS] = { 0 };
    low_puts(out, "\nfunc ");
    gir_symbol(out, d->name, di, u->op[di].twice, "");
    low_putc(out, '(');
    const int rk = u->op[di].rk;
    const bool pair = gir_is_tag(rk), osl = gir_is_len(rk), none = gir_is_struct(rk), sret = none || gir_is_boxst(rk);
    const bool ex = gir_c_export(u, di);
    if (sret && ex) low_fpf(out, "%0: ptr sret @lw$C{}, ", PROVEN_ARG((size_t)gir_sidx(rk)));
    else if (sret) low_puts(out, "%0: ptr, ");
    uint32_t st = sret ? 1 : 0;
    if (!ex) st = gir_params(out, d, pk, st, len, ptr);
    else for (proven_size_t q = 0; q < d->nparams; q++) {       /* C 의 서명 — 권한은 없고 좁은 수는 제 폭이다 */
        const int c = gir_c_narrow(d, q);
        if ((d->param_cap >> q) & 1u) continue;
        if (gir_is_pair((int)pk[q])) { low_fpf(out, "%{}: {}, ", PROVEN_ARG((unsigned)st), proven_arg_cstr(gir_k2ty((int)pk[q]))); ptr[q] = st++; }
        if (gir_is_struct((int)pk[q])) low_fpf(out, "%{}: ptr byval @lw$C{}, ", PROVEN_ARG((unsigned)st), PROVEN_ARG((size_t)gir_sidx((int)pk[q])));
        else if (c) low_fpf(out, "%{}: i{}, ", PROVEN_ARG((unsigned)st), PROVEN_ARG((int)(c < 0 ? -c : c)));
        else low_fpf(out, "%{}: {}, ", PROVEN_ARG((unsigned)st), proven_arg_cstr(gir_k1ty((int)pk[q])));
        len[q] = st++;
    }
    gir_w w = { .out = out, .indent = 1, .state = st, .next = st + 1 };
    low_fpf(out, "${}) -> ({}st) {}{{\n", PROVEN_ARG((unsigned)st), proven_arg_cstr(gir_rtypes(rk)), proven_arg_cstr(ex ? "export " : ""));
    if (ex) for (proven_size_t q = 0; q < d->nparams; q++) {
        const int c = gir_c_narrow(d, q);
        if ((d->param_cap >> q) & 1u) { len[q] = gir_const(&w, 0); continue; }
        if (!c) continue;
        const uint32_t x = w.next++;
        gir_pad(&w); low_fpf(out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)x), proven_arg_cstr(c < 0 ? "sext" : "zext"), PROVEN_ARG((unsigned)len[q]));
        len[q] = x;
    }
    for (uint32_t q = 0; q < n && q < LOW_MAX_PARAMS; q++) {
        if (gir_is_struct((int)pk[q])) { gir_bool_fields(&w, u->ir, pk[q] - 0x100, len[q]); continue; }
        if (gir_is_sst((int)pk[q])) {
            const proven_size_t si = pk[q] - 0x400000u;
            low_ir_cfield_t cf[64];
            const proven_size_t nc = low_ir_struct_cfields(u->ir, si, cf, 64);
            for (proven_size_t c = 0; c < nc; c++) if (cf[c].isbool) gir_bool_bytes(&w, ptr[q], len[q], (unsigned)u->ir->structs[si].total, cf[c].off);
            continue;
        }
        if (pk[q]) { if ((d->param_boolel >> q) & 1u) gir_bool_bytes(&w, ptr[q], len[q], 1, 0); continue; }
        if (gir_typed(d, q)) gir_trapif(&w, gir_outside(&w, len[q], d->ptype[q].rlo, d->ptype[q].rhi), 4);
        if (d->prng[q].has_rng) gir_trapif(&w, gir_outside(&w, len[q], d->prng[q].rlo, d->prng[q].rhi), 4);
    }
    const uint32_t zero = u->depth[di] ? gir_const(&w, 0) : 0, tag = pair ? w.next++ : 0, r = none ? 0 : w.next++, rp = osl ? w.next++ : 0, ns = w.next++;
    gir_pad(&w);
    if (pair) low_fpf(out, "%{}: i64, ", PROVEN_ARG((unsigned)tag));
    if (!none) low_fpf(out, "%{}: {}, ", PROVEN_ARG((unsigned)r), proven_arg_cstr(gir_k1ty(rk)));
    if (osl) low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)rp));
    low_fpf(out, "${} = call ", PROVEN_ARG((unsigned)ns));
    gir_symbol(out, d->name, di, u->op[di].twice, gir_tail(u, di));
    low_putc(out, '(');
    if (u->depth[di]) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)zero));
    if (sret) low_puts(out, "%0, ");
    for (uint32_t q = 0; q < n; q++) {
        if (q < LOW_MAX_PARAMS && gir_is_pair((int)pk[q])) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)ptr[q]));
        low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)len[q]));
    }
    low_fpf(out, "${})\n  return ", PROVEN_ARG((unsigned)w.state));
    if (pair) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)tag));
    if (!none) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)r));
    if (osl) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)rp));
    low_fpf(out, "${}\n", PROVEN_ARG((unsigned)ns));
    low_puts(out, "}\n");
}

bool cbe_sb_leaf(const low_ir_def_t *d);   /* low_cbe.c — 다른 op 을 안 부르는 op */
static uint32_t gir_slot(gir_w *w, proven_size_t si) {
    const low_ir_struct_t *g = &w->u->ir->structs[si];
    const unsigned tot = gir_total(w->u->ir, si);
    const uint32_t p = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: ptr, ${} = slot ${} size={} align={}\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)w->state),
            PROVEN_ARG(tot ? tot : 1u), PROVEN_ARG((unsigned)(g->align > 8 ? g->align : 8)));
    w->state = ns;
    return p;
}
/* 이 명령이 제 자리에 짓는 구조체 — 없으면 -1 */
static int gir_builds(const gir_unit *u, proven_size_t di, uint32_t pc) {
    const low_ir_ins_t *in = &u->ir->defs[di].code[pc];
    if (in->w == IRW_MAKE) { const int si = gir_make_struct(u->ir, in->a); return si >= 0 && u->ir->structs[si].is_actor_state ? -1 : si; }
    if (in->w == IRW_CALL) { const int rk = u->op[IR_CALL_IDX(in->a)].rk; return gir_is_struct(rk) || gir_is_boxst(rk) ? (int)gir_sidx(rk) : -1; }
    if (in->w == IRW_EXTERN) { const int rk = u->op[in->a & 0xffff].rk; return gir_is_struct(rk) ? (int)gir_sidx(rk) : -1; }
    if (in->w == IRW_FSTORE || in->w == IRW_ISTORE) return (int)u->op[di].fst[pc] - 1;
    return -1;
}

/* 가는 곳마다, 그리로 나가는 영역(과 그 블록이 머리인 루프) 안에서 저장되는 지역의 모임. 같은 곳으로 가는 영역이 여럿이면 합친다 —
 * 매개변수 · `next` · 결과 · 나가는 값이 모두 이 표 하나로 정해져야 목록이 같다. */
static bool gir_mark_set(const low_ir_def_t *d, const low_cfgraph_t *g, const low_struct_t *s, uint64_t *set) {
    uint32_t *open = (uint32_t *)low_alloc(((size_t)s->n + 1) * sizeof *open), n = 0;
    if (!open) return false;
    for (uint32_t i = 0; i < s->n; i++) {
        const low_stok *t = &s->tok[i];
        switch ((low_stok_kind)t->kind) {
        case LOW_S_BLOCK: case LOW_S_CONT: case LOW_S_LOOP: case LOW_S_IF: case LOW_S_SWITCH: case LOW_S_CASE: case LOW_S_DEFAULT: open[n++] = i; break;
        case LOW_S_END: n--; break;
        case LOW_S_CODE: {
            uint64_t m = 0;
            for (uint32_t pc = g->blocks[t->a].first; pc < g->blocks[t->a].end; pc++) if (d->code[pc].w == IRW_STORE) m |= 1ull << d->code[pc].a;
            for (uint32_t k = 0; m && k < n; k++) {
                const low_stok *r = &s->tok[open[k]];
                if (r->kind == LOW_S_BLOCK || r->kind == LOW_S_CONT || r->kind == LOW_S_LOOP) set[r->a] |= m;
                if (r->kind == LOW_S_LOOP && r->b != LOW_CFG_NONE) set[r->b] |= m;
            }
            break;
        }
        default: break;
        }
    }
    low_free(open);
    return true;
}

/* 한 함수. 짓지 못하면 까닭. */
static const char *gir_func(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_def_t *d = &u->ir->defs[di];
    const low_cfgraph_t *g = &u->op[di].g;
    const low_live_t *l = &u->op[di].l;
    const low_struct_t *s = &u->op[di].s;
    const uint32_t *pk = u->op[di].pk;
    const bool counted = u->depth[di];
    const uint32_t lead = counted ? 1 : 0;   /* 깊이 매개변수 */
    gir_w w = { .out = out, .d = d, .di = di, .g = g, .l = l, .u = u, .indent = 1, .top = 0, .depth = GIR_UNDEF, .kind = u->op[di].kind, .rk = u->op[di].rk };
    const bool sret = gir_is_struct(w.rk) || gir_is_boxst(w.rk);
    for (uint32_t pc = 0; pc < d->ncode; pc++) if (d->code[pc].w == IRW_ASSERT && !(d->code[pc].a & 0xf)) w.fact_from = pc + 1;   /* a = 0: 들머리의 요구(low_ir_contract.c) */
    w.val = (uint32_t *)low_zalloc((size_t)l->nvars * 2, sizeof *w.val);
    w.sk = (uint32_t *)low_zalloc((size_t)l->nvars, sizeof *w.sk);
    w.tmp = (uint32_t *)low_zalloc((size_t)d->ncode + 1, sizeof *w.tmp);
    w.buf = (uint32_t *)low_zalloc((size_t)d->ncode + 1, sizeof *w.buf);
    gir_rgn *rg = (gir_rgn *)low_zalloc((size_t)s->n + 1, sizeof *rg);
    const size_t vsz = (size_t)l->nvars * 2 * sizeof *w.val;
    const char *why = NULL;
    uint32_t nr = 0;
    uint64_t *set = (uint64_t *)low_zalloc((size_t)g->nblocks + 1, sizeof *set);
    w.set = set;
    if (!w.val || !w.sk || !w.tmp || !w.buf || !rg || !set || !gir_mark_set(d, g, s, set)) { why = "out of memory"; goto done; }

    if (*gir_tail(u, di)) gir_entry(u, di, out);
    if (g_gir_places && (w.mem = low_out_mem())) {
        w.real = out; w.out = out = w.mem;
        for (proven_size_t q = 0; q < d->ncode && !w.hfile; q++) w.hfile = d->code[q].fileid;
        w.pfile = w.hfile;
        for (proven_size_t q = 0; q < d->ncode && !w.pline; q++) w.pline = d->code[q].line;   /* 들머리의 멈춤(틀 바이트)은 첫 문장의 줄 */
        for (proven_size_t q = 0; counted && q < d->ncode; q++)      /* 깊이를 세는 op 이면 첫 부름의 줄 — 되부름이 한도를 넘은 자리이고 C 뒤끝도 그 줄을 말한다 */
            if (d->code[q].w == IRW_CALL && d->code[q].line) { w.pline = d->code[q].line; w.pfile = d->code[q].fileid; break; }
    }
    uint32_t len[LOW_MAX_PARAMS] = { 0 }, ptr[LOW_MAX_PARAMS] = { 0 };
    low_puts(out, "\nfunc ");
    gir_symbol(out, d->name, di, u->op[di].twice, gir_tail(u, di));
    low_putc(out, '(');
    if (counted) low_puts(out, "%0: i64, ");
    if (sret) { w.ret = lead; low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)w.ret)); }
    w.next = gir_params(out, d, pk, lead + (sret ? 1 : 0), len, ptr);   /* %0.. 는 (깊이 · 결과의 자리 ·) 매개변수 */
    w.state = w.next++;
    low_fpf(out, "${}) -> ({}st) {}{{\n", PROVEN_ARG((unsigned)w.state), proven_arg_cstr(gir_rtypes(w.rk)),
            proven_arg_cstr(!*gir_tail(u, di) && gir_c_export(u, di) ? "export " : ""));
    w.zero = w.next++;
    gir_pad(&w);
    low_fpf(out, "%{}: i64 = const 0\n", PROVEN_ARG((unsigned)w.zero));
    if (counted) {      /* 깊이 + 1 > 128 — VM 의 E-VM-DEPTH · C 의 «call depth limit exceeded» */
        const uint32_t one = w.next++, max = w.next++, over = w.next++, ns = w.next++;
        w.depth = w.next++;
        low_fpf(out, "  %{}: i64 = const 1\n  %{}: i64 = const 128\n  %{}: i64 = add %0, %{}\n", PROVEN_ARG((unsigned)one),
                PROVEN_ARG((unsigned)max), PROVEN_ARG((unsigned)w.depth), PROVEN_ARG((unsigned)one));
        low_fpf(out, "  %{}: i1 = icmp.ugt %{}, %{}\n", PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)w.depth), PROVEN_ARG((unsigned)max));
        low_fpf(out, "  ${} = trapif %{}, ${} code=3\n", PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)w.state));
        w.state = ns;
    }
    const size_t frame = (size_t)d->lbuf_size + (size_t)d->wbytes;
    if (frame) {        /* 호출 사슬 위의 틀 안 나열과 값 구조체의 합 — C 뒤끝의 `lw_sbytes` 와 같은 셈 · 같은 한도 */
        const uint32_t p = w.next++, old = w.next++, s0 = w.next++, add = w.next++, now = w.next++, max = w.next++, over = w.next++, s1 = w.next++, s2 = w.next++;
        low_fpf(out, "  %{}: ptr = symaddr @lw$sbytes\n  %{}: i64, ${} = load %{}, ${} align=8\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)old), PROVEN_ARG((unsigned)s0), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)w.state));
        low_fpf(out, "  %{}: i64 = const {}\n  %{}: i64 = add %{}, %{}\n", PROVEN_ARG((unsigned)add), PROVEN_ARG(frame), PROVEN_ARG((unsigned)now), PROVEN_ARG((unsigned)old), PROVEN_ARG((unsigned)add));
        low_fpf(out, "  %{}: i64 = const {}\n  %{}: i1 = icmp.ugt %{}, %{}\n", PROVEN_ARG((unsigned)max), PROVEN_ARG((long)LOW_SBUDGET_HOST), PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)now), PROVEN_ARG((unsigned)max));
        low_fpf(out, "  ${} = trapif %{}, ${} code=28\n", PROVEN_ARG((unsigned)s1), PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)s0));
        w.state = s1; u->rt->sbytes = true;
        if (!cbe_sb_leaf(d)) {
            low_fpf(out, "  ${} = store %{}, %{}, ${} align=8\n", PROVEN_ARG((unsigned)s2), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)now), PROVEN_ARG((unsigned)s1));
            w.state = s2; w.sbold = old;
        }
    }
    if (d->lbuf_size) {      /* 이 op 의 틀 안 나열은 모두 이 자리의 조각이다 */
        const uint32_t ns = w.next++;
        w.lbuf = w.next++;
        low_fpf(out, "  %{}: ptr, ${} = slot ${} size={} align=16\n", PROVEN_ARG((unsigned)w.lbuf), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)w.state), PROVEN_ARG((size_t)d->lbuf_size));
        w.state = ns;
    }
    if (u->op[di].refs) {
        w.nullp = gir_loadp(&w, gir_sym(&w, "lw$nil"));
        gir_rt_part(u->rt, "null");
        for (uint32_t pc = 0; pc < d->ncode && !w.mark; pc++) {
            const int si = d->code[pc].w == IRW_MAKE ? gir_make_struct(u->ir, d->code[pc].a) : -1;
            if (si >= 0 && u->ir->structs[si].is_actor_state) w.mark = gir_rtcall(&w, "actors", "acts_mark", "i64", 0, NULL);
        }
    }
    bool ptrs = gir_is_len(w.rk) || gir_is_boxst(w.rk);   /* 주소를 나르는 꼴이 있는데 가리킬 것이 아직 없는 자리(첫 값 · none · 오류)의 주소 */
    for (uint32_t v = (uint32_t)d->nparams; v < LOW_LIVE_STACK0; v++) ptrs = ptrs || gir_is_len((int)w.kind[v]) || gir_is_boxst((int)w.kind[v]);
    for (proven_size_t pc = 0; pc < d->ncode; pc++) ptrs = ptrs || u->op[di].wk[pc] >= 0x80;
    if (ptrs) {
        const uint32_t ns = w.next++;
        w.nowhere = w.next++;
        low_fpf(out, "  %{}: ptr, ${} = slot ${} size=8 align=8\n", PROVEN_ARG((unsigned)w.nowhere), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)w.state));
        w.state = ns;
    }
    for (uint32_t v = 0; v < l->nvars; v++) w.val[v] = w.zero, w.val[l->nvars + v] = w.kind && v < LOW_LIVE_STACK0 && gir_is_tag((int)w.kind[v]) ? w.zero : w.nowhere;   /* 매개변수가 아닌 지역은 0 으로 시작 */
    /* 구조체의 자리는 모두 들머리에서 잡는다 — 지역마다 하나, 구조체를 짓는 명령마다 하나 */
    for (uint32_t v = (uint32_t)d->nparams; v < LOW_LIVE_STACK0; v++) {
        if (gir_is_struct((int)w.kind[v])) w.val[v] = gir_slot(&w, gir_sidx((int)w.kind[v]));
        else if (w.kind[v] == GIR_FLT) w.val[v] = gir_fconst(&w, 0.0);
        else if (gir_is_ref((int)w.kind[v])) w.val[v] = w.nullp;
        else if (gir_is_lanes((int)w.kind[v])) w.val[v] = gir_vconst(&w, (int)w.kind[v], 0, 0);
        else if (gir_is_boxst((int)w.kind[v])) w.val[l->nvars + v] = gir_slot(&w, gir_sidx((int)w.kind[v]));
    }
    for (uint32_t b = 0; b < g->nblocks; b++)
        for (uint32_t pc = g->blocks[b].first; pc < g->blocks[b].end; pc++) {
            const int si = gir_builds(u, di, pc);
            if (si >= 0) w.tmp[pc] = gir_slot(&w, (proven_size_t)si);
            const unsigned tmp = gir_scratch(u, di, pc);
            if (!tmp) continue;
            const uint32_t ns = w.next++;
            w.buf[pc] = w.next++;
            low_fpf(out, "  %{}: ptr, ${} = slot ${} size={} align=16\n", PROVEN_ARG((unsigned)w.buf[pc]), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)w.state), PROVEN_ARG(tmp));
            w.state = ns;
        }
    for (uint32_t q = 0; q < d->nparams; q++) {
        w.val[q] = len[q];
        if (q < LOW_MAX_PARAMS && gir_is_pair((int)pk[q])) w.val[l->nvars + q] = ptr[q];
        /* 받은 구조체에 통째로 다시 담는 op — 부른 쪽의 자리를 건드리지 않게 제 자리로 옮겨 놓고 쓴다 */
        const int k = q < LOW_MAX_PARAMS ? (int)pk[q] : 0;
        bool set_ = false;
        for (proven_size_t pc = 0; (gir_is_struct(k) || gir_is_boxst(k)) && !((d->mutref_locals >> q) & 1u) && pc < d->ncode; pc++) set_ = set_ || (d->code[pc].w == IRW_STORE && (proven_size_t)d->code[pc].a == q);
        if (set_) {
            const uint32_t own = gir_slot(&w, gir_sidx(k));
            if (gir_is_struct(k)) { gir_copy(&w, own, w.val[q], gir_total(u->ir, gir_sidx(k))); w.val[q] = own; }
            else { gir_copy_if(&w, own, w.val[l->nvars + q], w.val[q], gir_total(u->ir, gir_sidx(k))); w.val[l->nvars + q] = own; }
        }
    }

    for (uint32_t q = 0; gir_readables(u, di) && q < d->nparams && q < LOW_MAX_PARAMS; q++) {     /* 되돌이 앞에서 거듭 적어도 빨라지지 않았다(2027-01-01, 함수 10 개) */
        bool used = false;
        for (proven_size_t pc = 0; gir_is_slice((int)pk[q]) && pc < d->ncode && !used; pc++) used = d->code[pc].w == IRW_LOAD && (proven_size_t)d->code[pc].a == q;
        if (used) gir_readable(&w, w.val[l->nvars + q], w.val[q], (int)pk[q]);
    }

    for (uint32_t i = 0; i < s->n; i++) {
        const low_stok *t = &s->tok[i];
        switch ((low_stok_kind)t->kind) {
        case LOW_S_BLOCK: case LOW_S_CONT: case LOW_S_LOOP: case LOW_S_IF: case LOW_S_SWITCH: case LOW_S_CASE: case LOW_S_DEFAULT: {
            gir_rgn *r = &rg[nr++];
            r->kind = t->kind;
            r->at = t->a;
            r->target = t->kind == LOW_S_BLOCK || t->kind == LOW_S_CONT ? t->a : t->kind == LOW_S_LOOP ? t->b : LOW_CFG_NONE;
            r->saved = (uint32_t *)low_alloc(vsz);
            if (!r->saved) { why = "out of memory"; nr--; goto done; }
            if (t->kind == LOW_S_IF) {
                uint32_t c = w.next++, v = w.top;
                gir_pad(&w);
                low_fpf(out, "%{}: i1 = icmp.ne %{}, %{}\n", PROVEN_ARG((unsigned)c), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w.zero));
                memcpy(r->saved, w.val, vsz); r->saved_state = w.state;
                gir_pad(&w);
                low_fpf(out, "if %{} {{\n", PROVEN_ARG((unsigned)c));
            } else {
                memcpy(r->saved, w.val, vsz); r->saved_state = w.state;
                if (t->kind == LOW_S_SWITCH) {
                    gir_pad(&w);
                    low_fpf(out, "switch %{} {{\n", PROVEN_ARG((unsigned)w.top));
                } else if (t->kind == LOW_S_CASE) {
                    gir_pad(&w);
                    low_fpf(out, "case {} {{\n", PROVEN_ARG((unsigned)t->a));
                } else if (t->kind == LOW_S_DEFAULT) {
                    gir_pad(&w); low_puts(out, "default {\n");
                } else if (t->kind == LOW_S_LOOP) {
                    /* 매개변수는 머리에서 살아 있는 것, 첫 값은 지금의 것. 결과는 나가는 자리에서 살아 있는 것. */
                    gir_pad(&w);
                    if (t->b != LOW_CFG_NONE) { r->res = gir_results(&w, t->b); low_puts(out, " = "); }
                    low_puts(out, "loop (");
                    for (uint32_t v = 0; v < l->nvars; v++)
                        if (gir_live(&w, t->a, v)) {
                            low_fpf(out, "%{}: {} = %{}, ", PROVEN_ARG((unsigned)w.next), proven_arg_cstr(gir_vty(&w, t->a, v)), PROVEN_ARG((unsigned)w.val[v]));
                            w.val[v] = w.next++;
                            if (gir_ispair(&w, t->a, v)) {
                                low_fpf(out, "%{}: {} = %{}, ", PROVEN_ARG((unsigned)w.next), proven_arg_cstr(gir_v2ty(&w, t->a, v)), PROVEN_ARG((unsigned)w.val[l->nvars + v]));
                                w.val[l->nvars + v] = w.next++;
                            }
                        }
                    low_fpf(out, "${} = ${}) {{\n", PROVEN_ARG((unsigned)w.next), PROVEN_ARG((unsigned)w.state));
                    w.state = w.next++;   /* `saved` 는 루프를 열기 **전** 것 그대로다 — 출구 없는 루프 뒤(`trap`)가 안쪽 이름을 쓰면 안 된다 */
                } else {
                    gir_pad(&w);
                    r->res = gir_results(&w, t->a);
                    low_puts(out, " = block {\n");
                }
            }
            w.indent++;
            break;
        }
        case LOW_S_ELSE:
            w.indent--;
            memcpy(w.val, rg[nr - 1].saved, vsz); w.state = rg[nr - 1].saved_state;
            gir_pad(&w); low_puts(out, "} else {\n");
            w.indent++;
            break;
        case LOW_S_END: {
            gir_rgn *r = &rg[--nr];
            w.indent--;
            gir_pad(&w); low_puts(out, "}\n");
            /* 영역 안에서 지은 값은 밖에서 못 본다 — 열 때의 표로 돌리고, 결과가 있으면 그 이름을 덮는다. */
            memcpy(w.val, r->saved, vsz); w.state = r->saved_state;
            if ((r->kind == LOW_S_BLOCK || r->kind == LOW_S_CONT || r->kind == LOW_S_LOOP) && r->target != LOW_CFG_NONE)
                gir_bind(&w, r->target, r->res);
            low_free(r->saved);
            break;
        }
        case LOW_S_CODE: gir_code(&w, t->a); break;
        case LOW_S_EXIT:
            gir_pad(&w);
            if (t->b) { low_fpf(out, "exit {}", PROVEN_ARG((unsigned)t->b)); gir_pass(&w, t->a, true); }
            else { low_puts(out, "yield"); gir_pass(&w, t->a, false); }
            low_putc(out, '\n');
            break;
        case LOW_S_YIELD: gir_pad(&w); low_puts(out, "yield\n"); break;
        case LOW_S_NEXT: {      /* t->a = 루프 머리 — cont 블록의 결과가 곧 다음 바퀴의 값이다 */
            gir_pad(&w); low_puts(out, "next"); gir_pass(&w, t->a, false); low_putc(out, '\n');
            break;
        }
        case LOW_S_RETURN:
            gir_return(&w, w.top, w.top2);
            break;
        case LOW_S_HALT: case LOW_S_UNREACHABLE:
{
                const low_ir_ins_t *stop = t->kind == LOW_S_HALT ? &d->code[w.g->blocks[t->a].end - 1] : NULL;
                const unsigned code = !stop || stop->w != IRW_PANIC ? 2u : stop->a == IR_PANIC_SINKFULL ? 38u : stop->a == IR_PANIC_ENUMCAST ? 39u : stop->a == IR_PANIC_NODEKIDS ? 40u : 12u;   /* 끝을 지남 · `panic` · 도구가 넣은 멈춤 */
                if (code == 12 && u->restart) (void)gir_rtcall(&w, "restart", "upanic", "", 0, NULL);      /* 지켜보는 부름 안이면 돌아오지 않는다 */
                gir_pad(&w);
                low_fpf(out, "trap ${} code={}\n", PROVEN_ARG((unsigned)w.state), PROVEN_ARG(code));
            }
            break;
        }
    }
    low_puts(out, "}\n");
    why = w.bad;
done:
    if (w.mem) { gir_place(&w); (void)low_out_close(w.mem); }
    while (nr) low_free(rg[--nr].saved);
    low_free(set); low_free(rg); low_free(w.val); low_free(w.sk); low_free(w.tmp); low_free(w.buf);
    return why;
}

/* 머리(타입)로 op 하나를 본다 — 부르는 쪽이 매개변수의 꼴을 알아야 해서 몸보다 먼저 전부 본다. */
static const char *gir_head(const low_parse_result_t *pr, const low_ir_t *ir, proven_size_t di, gir_op *o) {
    const low_ir_def_t *d = &ir->defs[di];
    if (d->is_test || !d->lowered || !d->code) return "not a plain op of the stack IR";
    if (d->bulk_id >= 0) {      /* `parallel bulk` 의 조각을 도는 op — 컴파일러가 지어 머리글이 없다. 꼴은 하강이 적은 표식과 들머리의 `VARRAY`(부호)에서 읽는다 */
        for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) {
            if ((d->param_slice >> q) & 1u) {
                bool sg = false;
                for (proven_size_t k = 0; k + 1 < d->ncode && k < 9; k += 3)
                    if (d->code[k].w == IRW_LOAD && d->code[k].a == (proven_i64)q && d->code[k + 1].w == IRW_VARRAY) sg = (d->code[k + 1].a & IR_SGN_BIT) != 0;
                const unsigned ez = d->param_esz[q];
                if (d->param_selem[q]) { if (!gir_struct_ok(ir, d->param_selem[q] - 1u)) return "a slice of structs with a field this stage cannot read"; o->pk[q] = (uint32_t)GIR_SST(d->param_selem[q] - 1); }
                else if (ez != 1 && ez != 2 && ez != 4 && ez != 8) return "a slice of elements wider than 64 bits";
                else o->pk[q] = (uint32_t)(GIR_K(ez, sg) | (((d->param_sflt >> q) & 1u) ? 32 : 0));
            } else if ((d->param_struct >> q) & 1u) {
                if (!gir_struct_ok(ir, d->param_sidx[q])) return "a struct with a field this stage cannot read";
                o->pk[q] = (uint32_t)gir_stk(ir, d->param_sidx[q]);
            } else if (((d->param_flt | d->param_f32) >> q) & 1u) o->pk[q] = GIR_FLT;
        }
        o->rk = 0;
        return NULL;
    }
    const low_cst_t *f = gir_form(pr, ir, d);
    if (!f) return "a header this stage cannot tell apart or find";
    low_op_header_t h = low_op_header(f);
    const proven_size_t self = d->is_actor ? 1 : 0;      /* 처리 코드의 첫 매개변수는 글에 없는 상태의 주소다 */
    if (h.np + self != d->nparams || h.too_many) return "parameters the header does not spell";
    if (self) { if (!gir_struct_ok(ir, d->param_sidx[0])) return "an actor whose state has a field this stage does not carry"; o->pk[0] = (uint32_t)GIR_ACT(d->param_sidx[0]); }
    for (proven_size_t i = 0; i < h.np; i++) {
        const proven_size_t q = i + self;
        /* 입력의 범위는 괄호 앞에서 끊긴다(`option (slice u8)` · `slice array 3 u16`) — 다음 절까지 잇는다 */
        while (h.p[i].te < f->nkids && (f->kids[h.p[i].te]->kind == LOW_CST_GROUP || (f->kids[h.p[i].te]->kind == LOW_CST_ATOM && !low_is_clause_word(f->kids[h.p[i].te]->tok.lex)))) h.p[i].te++;
        if (gir_scalar(f, h.p[i].ts, h.p[i].te)) continue;
        if (q < LOW_MAX_PARAMS && ((d->param_cap >> q) & 1u)) continue;   /* 권한은 값이 아니다 — 0 을 넘긴다(C 뒤끝의 런처와 같다) */
        if (q >= LOW_MAX_PARAMS) return "too many parameters";
        if (h.p[i].te == h.p[i].ts + 2 && h.p[i].te <= f->nkids && f->kids[h.p[i].ts]->kind == LOW_CST_ATOM && f->kids[h.p[i].ts + 1]->kind == LOW_CST_ATOM) {
            /* `mut_ref T` — 구조체면 부르는 쪽 자리의 주소 그대로다 */
            const int si = gir_is(f->kids[h.p[i].ts]->tok.lex, "mut_ref") ? gir_struct_named(ir, f->kids[h.p[i].ts + 1]->tok.lex) : -1;
            if (si >= 0 && !ir->structs[si].is_actor_state) { o->pk[q] = (uint32_t)GIR_ST(si); continue; }
        }
        if (((d->param_struct >> q) & 1u) && !((d->param_slice >> q) & 1u) && h.p[i].te == h.p[i].ts + 1 && !h.p[i].is_mut && gir_struct_ok(ir, d->param_sidx[q]) &&
            f->kids[h.p[i].ts]->kind == LOW_CST_ATOM && proven_u8str_view_eq(f->kids[h.p[i].ts]->tok.lex, ir->structs[d->param_sidx[q]].name)) {
            o->pk[q] = (uint32_t)gir_stk(ir, d->param_sidx[q]); continue;      /* 같은 이름의 구조체가 둘이어도 하강이 정한 번호를 안다 */
        }
        int k = gir_type(pr, ir, f, h.p[i].ts, h.p[i].te);
        bool by_ref = h.p[i].is_mut;
        if (k < 0 && h.p[i].ts + 1 < h.p[i].te && f->kids[h.p[i].ts]->kind == LOW_CST_ATOM && gir_is(f->kids[h.p[i].ts]->tok.lex, "mut")) {
            k = gir_type(pr, ir, f, h.p[i].ts + 1, h.p[i].te); by_ref = true;       /* `mut T` — 구조체만 */
            if (!gir_is_struct(k)) k = -2;
        }
        if (gir_is_slice(k) && (!((d->param_slice >> q) & 1u) || (d->param_selem[q] != 0) != gir_is_sst(k) || (gir_is_sst(k) && d->param_selem[q] != k - 0x400000 + 1) ||
                                (gir_is_srw(k) && ((d->param_boolel >> q) & 1u)) || (d->param_rowb[q] && !gir_is_srw(k)) || (((d->param_sflt >> q) & 1u) && !(k & 32)))) k = -2;
        if (gir_is_struct(k) && by_ref && !gir_native(ir, gir_sidx(k))) k = -2;
        if (gir_is_struct(k) && ((((d->param_struct >> q) & 1u) && d->param_sidx[q] != gir_sidx(k)))) k = -2;
        if (k < 0) return "a parameter this stage does not carry (a 128-bit integer, a vector, an enum, a handle, or a struct with a field it cannot read)";
        o->pk[q] = (uint32_t)k;
        if (by_ref && gir_is_struct(k)) o->pmut |= 1ull << q;
    }
    if (d->is_extern) {
        o->twice = true;          /* 감싸는 op 은 `이름$번호` — C 함수의 이름(`@이름`)과 겹치지 않는다 */
        return gir_extern_head(ir, d, o);
    }
    if (h.out_e == h.out_s + 1 && h.out_s < f->nkids && f->kids[h.out_s]->kind == LOW_CST_ATOM && gir_is(f->kids[h.out_s]->tok.lex, "void")) { o->is_void = true; return NULL; }
    o->rk = gir_type(pr, ir, f, h.out_s, h.out_e);
    if (o->rk >= 0) return NULL;
    o->rk = 0;
    return "a result this stage does not carry (a 128-bit integer, a vector, an enum, a handle, or a slice of structs inside an option or result)";
}

/* 자리 pc 앞에서 스택 꼭대기에 놓인 값을 **먹는 낱말**이 바라는 꼴 — 그 사이에 다른 값이 쌓여도 된다. 모르면 GIR_OPT. */
#define GIR_NOWORD (-3)      /* 이 블록 안에는 먹는 낱말이 없다 */
static int gir_wanted(const gir_unit *u, const gir_op *o, const low_ir_def_t *d, const int *var, int below, uint32_t pc, uint32_t end) {   /* below = 우리 값 바로 아래의 꼴 */
    static const signed char pops[IRW_OP_COUNT] = {
#define IRW_OP(id, name, pops_, pushes, trap, backends, flags) [id] = pops_,
#include "low_ir_ops.def"
#undef IRW_OP
    };
    static const signed char pushes_[IRW_OP_COUNT] = {
#define IRW_OP(id, name, pops_, pushes, trap, backends, flags) [id] = pushes,
#include "low_ir_ops.def"
#undef IRW_OP
    };
    int over = 0;                               /* 우리 값 위에 쌓인 값의 수 */
    for (; pc < end; pc++) {
        const low_ir_ins_t *in = &d->code[pc];
        int n = pops[in->w];
        const long to = in->w == IRW_CALL ? (long)IR_CALL_IDX(in->a) : gir_later(in);
        if (to >= 0) n = (int)u->ir->defs[to].nparams;
        else if (in->w == IRW_MAKE) n = (int)u->ir->makes[in->a].nfields;
        else if (n < 0) return GIR_OPT;
        if (n <= over) { over += pushes_[in->w] - n; continue; }
        const int q = n - 1 - over;             /* 이 낱말의 몇 번째 값인가 */
        if (in->w == IRW_RET) return o->rk;
        if (in->w == IRW_STORE) return var[in->a];
        if (to >= 0) return q < LOW_MAX_PARAMS ? (int)u->op[to].pk[q] : GIR_OPT;
        if (in->w == IRW_MAKE || (in->w == IRW_FSTORE && q == 1)) {
            const int si = in->w == IRW_MAKE ? gir_make_struct(u->ir, in->a) : (int)gir_base(below);
            const low_ir_sfield_t *f = si < 0 ? NULL : gir_field(u->ir, (proven_size_t)si, in->w == IRW_MAKE ? u->ir->makes[in->a].fields[q] : u->ir->fields[in->a]);
            if (f) return gir_fkind(u->ir, (proven_size_t)si, f);
        }
        return GIR_OPT;
    }
    return GIR_NOWORD;
}

/* 꼴이 want 인 자리에 got 을 놓을 수 있는가 — 적힌 0 은 빈 주소이고, 무엇을 담을지 모르는 통로는 어느 통로도 된다. org = 그 값이 온 곳. */
enum { GIR_ORG0 = 0x10000 };      /* 적힌 0. 그 밖의 양수는 지역의 번호 + 1 */
static bool gir_fits(int want, int got, int org) {
    return want == got || (gir_is_ref(want) && got == 0 && org == GIR_ORG0) || (gir_is_chan(want) && got == GIR_CHAN(0)) || (gir_is_job(want) && got == GIR_JOB(0)) || (want == GIR_W128 && got == 0) || want == -1;
}
static bool gir_vague(int k) { return k == GIR_CHAN(0) || k == GIR_JOB(0); }
/* 스택의 값 하나를 가리키는 값으로 쓴다 — 0 만 담아 본 지역(«아직 받지 않은 손잡이»)이거나 무엇을 담는지 모르는 것이면 그 지역의 꼴이 여기서 정해진다 */
static void gir_learn(int *var, int k, int org, int want, bool *moved) {
    if (gir_is_ref(want) && want != k && (k == 0 || gir_vague(k)) && org > 0 && org < GIR_ORG0) { var[org - 1] = want; *moved = true; }
}
/* 지역마다 꼴을 정한다 — 블록을 바뀜이 없을 때까지 흉내 낸다. 슬라이스는 가지를 건너 스택에 남지 않아야 한다. */
static const char *gir_kinds(const gir_unit *u, proven_size_t di) {
    gir_op *o = &u->op[di];
    const low_ir_def_t *d = &u->ir->defs[di];
    const uint32_t depth = o->l.nvars - LOW_LIVE_STACK0 + 1;
    int var[LOW_LIVE_STACK0];
    int *st = (int *)low_zalloc((size_t)depth * 2, sizeof *st), *const org = st + depth;
    const char *why = NULL;
    o->bk = (int *)low_alloc(((size_t)o->g.nblocks * depth + 1) * sizeof *o->bk);
    if (!st || !o->bk) { low_free(st); return "out of memory"; }
    for (size_t i = 0; i < (size_t)o->g.nblocks * depth; i++) o->bk[i] = -1;
    for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) var[v] = v < d->nparams ? (v < LOW_MAX_PARAMS ? (int)o->pk[v] : 0) : -1;
    bool guess = false;         /* 꼴을 끝내 모르는 `none` · `error` 는 정수의 것으로 본다 */
    for (bool moved = true, last = false; !why && (moved || !last); ) {
        if (!moved && !guess) guess = moved = true;
        last = !moved;          /* 바뀜이 없는 바퀴를 한 번 더 — 그때는 모르는 것 없이 잰다 */
        moved = false;
        for (uint32_t b = 0; !why && b < o->g.nblocks; b++) {
            uint32_t sp = o->l.depth[b];
            for (uint32_t i = 0; i < sp; i++) st[i] = o->bk[b * depth + i], org[i] = 0;
            for (uint32_t pc = o->g.blocks[b].first; !why && pc < o->g.blocks[b].end; pc++) {
                const low_ir_ins_t *in = &d->code[pc];
                uint32_t pop = 0;
                int push = -2;          /* -2 = 내놓지 않는다 */
                if (gir_vec_kind(in, st, sp, last, &pop, &push, &why) || gir_w128_kind(in, st, sp, last, &pop, &push, &why)) { sp -= pop; org[sp] = 0; st[sp++] = push; continue; }
                switch (in->w) {
                case IRW_LOAD:  push = var[in->a]; break;
                case IRW_STORE: {
                    const int k = st[--sp];
                    if (k == -1) break;
                    if (var[in->a] == -1 || (var[in->a] == 0 && (gir_is_ref(k) || (k == GIR_W128 && (proven_size_t)in->a >= d->nparams))) || (gir_vague(var[in->a]) && !gir_vague(k) && (gir_is_chan(var[in->a]) ? gir_is_chan(k) : gir_is_job(k)))) { var[in->a] = k; moved = true; }
                    else if (!gir_fits(var[in->a], k, org[sp])) why = "a local that holds two kinds of value";
                    if (gir_is_struct(k) || gir_is_boxst(k)) {
                        if ((proven_size_t)in->a < d->nparams && !((d->mutref_locals >> in->a) & 1u) && ((o->pmut >> in->a) & 1u)) why = "a store into a struct parameter";
                        for (uint32_t i = 0; i < sp; i++) if (gir_is_struct(st[i]) || gir_is_boxst(st[i])) why = "a struct held on the stack across a store into a struct";
                    }
                    break;
                }
                case IRW_CONST: push = 0; break;
                case IRW_MREF:
                    push = var[in->a];
                    if (last && !gir_is_struct(push)) why = "a `mut_ref` to something that is not a struct";
                    break;
                case IRW_MAKE: {
                    const int si = gir_make_struct(u->ir, in->a);
                    const low_ir_make_t *mk = &u->ir->makes[in->a];
                    if (si < 0) { why = "a struct literal with a field this stage does not carry"; break; }
                    for (proven_size_t q = 0; last && !why && q < mk->nfields; q++) {
                        const low_ir_sfield_t *f = gir_field(u->ir, (proven_size_t)si, mk->fields[q]);
                        if (!u->ir->structs[si].is_actor_state && !gir_fits(gir_fkind(u->ir, (proven_size_t)si, f), st[sp - mk->nfields + q], org[sp - mk->nfields + q])) why = "a struct field given a value of another kind";
                    }
                    pop = (uint32_t)mk->nfields; push = gir_stk(u->ir, si); break;
                }
                case IRW_FSTORE: {
                    const int k = st[sp - 2];
                    pop = 2;
                    const long si = gir_base(k);
                    if (si < 0) { if (last) why = "a field store into something this stage does not carry as a struct"; break; }
                    const low_ir_sfield_t *f = gir_field(u->ir, (proven_size_t)si, u->ir->fields[in->a]);
                    if (!f || f->perm != FP_RW || u->ir->structs[si].is_mmio) { why = "a field this stage cannot write"; break; }
                    const int fk = gir_fkind(u->ir, (proven_size_t)si, f);
                    if (last && !gir_fits(fk, st[sp - 1], org[sp - 1])) why = "a struct field given a value of another kind";
                    o->fst[pc] = gir_is_struct(fk) || gir_is_boxst(fk) ? (uint32_t)gir_sidx(fk) + 1 : 0;
                    break;
                }
                case IRW_STR:
                    if ((proven_size_t)in->a >= u->ir->nstrs || (u->ir->strew && u->ir->strew[in->a] > 1) || (u->ir->strrel && u->ir->strrel[in->a]))
                        why = "a wide string literal or a constant that holds addresses";
                    push = GIR_K(1, 0); break;
                case IRW_ARGC: push = 0; break;
                case IRW_EXTERN: push = u->op[in->a & 0xffff].rk; break;
                case IRW_ARGV: pop = 1; push = GIR_OSL(GIR_K(1, 0)); break;
                case IRW_LBUF: push = GIR_K(1, 0); break;
                case IRW_LBUFC: {
                    const proven_size_t si = (proven_size_t)((proven_u64)in->a >> 32);
                    if (si >= u->ir->nstrs || (u->ir->strrel && u->ir->strrel[si])) why = "a list whose constant holds addresses";
                    push = GIR_K(1, 0); break;
                }
                case IRW_BFILL: {
                    const proven_size_t si = (proven_size_t)((proven_u64)in->a & 0xffffffffu);
                    if (last && (!gir_is_slice(st[sp - 1]) || GIR_KSZ(st[sp - 1]) != 1)) why = "bytes filled through something this stage does not carry as bytes";
                    if (si && (si > u->ir->nstrs || (u->ir->strrel && u->ir->strrel[si - 1]))) why = "a list whose constant holds addresses";
                    pop = 1; push = GIR_K(1, 0); break;
                }
                case IRW_SCOPY:
                    if (last && (!gir_is_len(st[sp - 1]) || !gir_is_len(st[sp - 2]) || gir_is_tag(st[sp - 1]) || gir_is_tag(st[sp - 2]))) why = "a copy of something this stage does not carry as a slice";
                    pop = 2; push = 0; break;
                case IRW_FINDBYTE:
                    if (last && (!gir_is_slice(st[sp - 2]) || GIR_KSZ(st[sp - 2]) != 1 || st[sp - 1] != 0)) why = "a search in something this stage does not carry as bytes";
                    pop = 2; push = 0; break;
                case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: {
                    const int sl = st[sp - (in->w == IRW_FOPEN ? 2 : 1)], nu = st[sp - (in->w == IRW_FOPEN ? 1 : 2)];
                    if (last && (!gir_is_slice(sl) || GIR_KSZ(sl) != 1 || nu != 0)) why = "bytes read or written through something this stage does not carry as bytes";
                    pop = 2; push = 0; break;
                }
                case IRW_FCLOSE: pop = 1; push = 0; break;
                case IRW_FSEEK: pop = 3; push = 0; break;
                case IRW_WRITE:
                    if (last && (!gir_is_slice(st[sp - 1]) || GIR_KSZ(st[sp - 1]) != 1 || st[sp - 2] != 0)) why = "a write of something this stage does not carry as bytes";
                    pop = 2; push = 0; break;
                case IRW_WRAP_NONE: case IRW_WRAP_ERR: {   /* 무엇을 담는 자리의 것인지는 바로 뒤의 낱말이 안다 */
                    push = gir_wanted(u, o, d, var, sp ? st[sp - 1] : -1, pc + 1, o->g.blocks[b].end);
                    if (push == GIR_NOWORD) push = o->g.blocks[b].nsucc && sp < o->l.depth[o->g.succ[o->g.blocks[b].succ_at]] ? o->bk[o->g.succ[o->g.blocks[b].succ_at] * depth + sp] : GIR_OPT;   /* 갈림길 너머에서 쓰인다 */
                    if (push == -1 && guess) push = GIR_OPT;
                    const int in_ = gir_unwrapk(push, in->w == IRW_WRAP_ERR);
                    if (push != -1 && in_ == -2) why = "a `none` or an `error` where another kind of value goes";
                    o->wk[pc] = push < 0 ? 0 : push;
                    break;
                }
                case IRW_WRAP_SOME: case IRW_WRAP_OK:
                    pop = 1; push = gir_wrapk(st[sp - 1], in->w == IRW_WRAP_OK);
                    if (push == -2) { why = "an option or a result of something this stage does not carry"; push = -1; }
                    break;
                case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR:
                    if (last && gir_unwrapk(st[sp - 1], in->w != IRW_ISSOME) < 0) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; push = 0; break;
                case IRW_SOMEVAL: case IRW_OKVAL: case IRW_ERRVAL: case IRW_TRY: {
                    const int k = gir_unwrapk(st[sp - 1], in->w != IRW_SOMEVAL);
                    if (last && k < 0) why = "an option or result word on something this stage does not carry as one";
                    if (in->w == IRW_TRY && gir_unwrapk(o->rk, true) < 0) why = "`try` in an op that does not return a result";
                    pop = 1; push = in->w == IRW_ERRVAL ? 0 : k < 0 ? -1 : k; break;
                }
                case IRW_ELSE_NONE: case IRW_ELSE_ERR: {
                    const int k = gir_unwrapk(st[sp - 1], in->w == IRW_ELSE_NONE);
                    push = k < 0 ? -1 : gir_wrapk(k, in->w == IRW_ELSE_ERR);
                    if (push == -2) push = -1;
                    if (last && push < 0) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; break;
                }
                case IRW_HASVAL:
                    if (last && !gir_is_opt(st[sp - 1]) && !gir_is_osl(st[sp - 1]) && !gir_is_rsl(st[sp - 1])) why = "a `value_or` this stage does not carry";
                    pop = 1; push = 0; break;
                case IRW_VALOR: {   /* 둘째는 기본값이거나, `has.value` 뒤의 같은 option(그 갈래에서는 안 쓰인다) */
                    const int k = st[sp - 2], base = k == GIR_OPT ? 0 : k == GIR_OPTF ? GIR_FLT : k == GIR_OPTW ? GIR_W128 : gir_is_osl(k) || gir_is_rsl(k) ? k & 0x3f : -1;
                    if (last && (base < 0 || (!gir_fits(base, st[sp - 1], 0) && st[sp - 1] != k))) why = "a `value_or` this stage does not carry";
                    pop = 2; push = base; break;
                }
                case IRW_DROP:  sp--; break;
                case IRW_PANIC: case IRW_BR: break;
                case IRW_RET:
                    if (last && !gir_fits(o->rk, st[sp - 1], org[sp - 1])) why = "a result of another kind than the header says";
                    pop = 1; break;
                case IRW_BRZ: case IRW_SWITCH: case IRW_ASSERT: pop = 1; break;
                case IRW_CAST: {
                    const bool isf = st[sp - 1] == GIR_FLT;
                    if (isf && (in->a & 0xff) && !(in->a & (IR_POL_CHK | IR_POL_SAT)) && (in->a & IR_POL_WRAP)) why = "a float cut to the low bits of an integer";
                    if (last && !isf && st[sp - 1]) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 1; push = !(in->a & 0xff) ? GIR_FLT : gir_checked(in) ? GIR_OPT : 0; break;
                }
                case IRW_BITCAST: {
                    const unsigned sz = (unsigned)(in->a & 0xff);
                    const bool isf = st[sp - 1] == GIR_FLT;
                    if (sz > 8 || !sz || (sz & (sz - 1)) || ((isf || (in->a & IR_FLT_BIT)) && sz < 4)) why = "a `bit_cast` of another size than 8 to 64 bits";
                    if (last && !isf && st[sp - 1]) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 1; push = (in->a & IR_FLT_BIT) ? GIR_FLT : 0; break;
                }
                case IRW_FCONST: push = GIR_FLT; break;
                case IRW_NEG:
                    if (last && st[sp - 1] && st[sp - 1] != GIR_FLT) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 1; push = st[sp - 1] > 0 ? GIR_FLT : st[sp - 1]; break;
                case IRW_UNM: {
                    const int sel = (int)(in->a & 0xf), k = st[sp - 1];
                    if (sel > 1 || (last && k != GIR_FLT && (k || sel != 1))) why = "a math function lowend has no op for (`floor`, `sin`, …)";
                    pop = 1; push = k; break;
                }
                case IRW_BINM: {
                    const int sel = (int)(in->a & 0xff), k = st[sp - 2];
                    if ((sel != 1 && sel != 2) || (last && ((k && k != GIR_FLT) || st[sp - 1] != k))) why = "a math function lowend has no op for (`floor`, `sin`, …)";
                    pop = 2; push = k; break;
                }
                case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: {
                    const int a = st[sp - 2], b_ = st[sp - 1];
                    const bool f = a == GIR_FLT || b_ == GIR_FLT || (in->a & IR_TY_FLT);
                    const bool cmp = in->w != IRW_ADD && in->w != IRW_SUB && in->w != IRW_MUL && in->w != IRW_DIV;
                    if (last && (a != b_ || a != (f ? GIR_FLT : 0))) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 2; push = cmp ? 0 : f ? GIR_FLT : gir_checked(in) ? GIR_OPT : 0; break;
                }
                case IRW_NOT: case IRW_BNOT:
                    if (last && st[sp - 1] > 0) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 1; push = 0; break;
                case IRW_CLZ: case IRW_CTZ: case IRW_POPCNT: case IRW_BSWAP:
                    if (last && st[sp - 1] > 0) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 1; push = 0; break;
                case IRW_LEN:
                    if (last && !gir_is_slice(st[sp - 1])) why = "a length of something this stage does not carry as a slice";
                    pop = 0; st[sp - 1] = st[sp - 1] > 0 ? 0 : st[sp - 1]; break;
                case IRW_VARRAY: {       /* 진입의 타입 보기만: 꼴이 이미 같아야 한다 */
                    const int k = st[sp - 1], want = gir_viewk(u->ir, in->a);
                    if (want == -2 || (last && k != want && k != 1)) { why = "a typed view of bytes"; break; }
                    st[sp - 1] = k == -1 ? -1 : want;
                    break;
                }
                case IRW_INDEX:
                    if (last && !gir_is_slice(st[sp - 2])) why = "an element of something this stage does not carry as a slice";
                    pop = 2; push = gir_is_slice(st[sp - 2]) ? gir_ekind(st[sp - 2]) : -1; break;
                case IRW_ISTORE:
                    if (last && !gir_is_slice(st[sp - 3])) why = "an element store into something this stage does not carry as a slice";
                    else if (last && (gir_is_srw(st[sp - 3]) || !gir_fits(gir_ekind(st[sp - 3]), st[sp - 1], 0))) why = "an element given a value of another kind";
                    o->fst[pc] = gir_is_sst(st[sp - 3]) ? (uint32_t)(st[sp - 3] - 0x400000) + 1 : 0;
                    pop = 3; break;
                case IRW_ALOAD: case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND: case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS:
                    pop = in->w == IRW_ALOAD ? 2 : in->w == IRW_ACAS ? 4 : 3; push = 0;
                    if (last && (!gir_is_slice(st[sp - pop]) || gir_ekind(st[sp - pop]) != 0)) why = "an atomic operation on an element that is not an integer";
                    break;
                case IRW_AFENCE: case IRW_SFENCE: push = 0; break;
                case IRW_SAMESL:
                    if (last && (!gir_is_slice(st[sp - 2]) || !gir_is_slice(st[sp - 1]))) why = "`same_slice` of something this stage does not carry as a slice";
                    pop = 2; push = 0; break;
                case IRW_SWAP:
                    if (last && (!gir_is_slice(st[sp - 3]) || st[sp - 2] || st[sp - 1])) why = "a swap in something this stage does not carry as a slice";
                    else if (last && gir_esz(u->ir, st[sp - 3]) > 256) why = "a swap of elements larger than 256 bytes";
                    pop = 3; push = 0; break;
                case IRW_SUBSLICE: {
                    const int k = st[sp - 3];
                    if (last && !gir_is_slice(k)) why = "a part of something this stage does not carry as a slice";
                    pop = 3; push = k; break;
                }
                case IRW_FIELD: {
                    const int k = st[sp - 1];
                    pop = 1; push = -1;
                    const long si = gir_base(k);
                    if (si >= 0) {
                        const low_ir_sfield_t *f = gir_field(u->ir, (proven_size_t)si, u->ir->fields[in->a]);
                        if (f) push = gir_fkind(u->ir, (proven_size_t)si, f);
                        else why = "a field this stage cannot read";
                    } else if (last) why = "a field of something this stage does not carry as a struct";
                    break;
                }
                case IRW_CALL: case IRW_ASEND: case IRW_TASEND: case IRW_TSPAWN: {
                    const long to = gir_later(in);
                    const proven_size_t c = to >= 0 ? (proven_size_t)to : IR_CALL_IDX(in->a);
                    const low_ir_def_t *t = &u->ir->defs[c];
                    for (proven_size_t q = 0; !why && q < t->nparams; q++) {
                        const uint32_t at = sp - (uint32_t)t->nparams + (uint32_t)q;
                        const int want = q < LOW_MAX_PARAMS ? (int)u->op[c].pk[q] : 0;
                        gir_learn(var, st[at], org[at], want, &moved);
                        if (last && !gir_fits(want, st[at], org[at])) why = "an argument of another kind than the parameter";
                        if (to >= 0 && gir_is_lanes(want)) why = "a vector in a message";
                    }
                    pop = (uint32_t)t->nparams; push = u->op[c].rk;
                    if (in->w == IRW_ASEND) push = 0;
                    if (in->w == IRW_TASEND) push = GIR_OPT;
                    if (in->w == IRW_TSPAWN) push = gir_elk(push) < 0 ? -2 : GIR_JOB(gir_elk(push));
                    if (in->w == IRW_CALL && (in->a & IR_CALL_TRY)) push = gir_wrapk(push, true);
                    if (push == -2) { why = "a result this stage cannot put in a result or a task"; push = -1; }
                    break;
                }
                case IRW_SCHED: case IRW_YIELD: push = 0; break;
                case IRW_CANCELSCOPE: break;
                case IRW_CHNEW: push = GIR_CHAN(0); break;
                case IRW_DRAIN:
                    if (last && !gir_fits(GIR_ACT(0), gir_is_act(st[sp - 1]) ? GIR_ACT(0) : st[sp - 1], org[sp - 1])) why = "a `drain` of something that is not an actor";
                    pop = 1; push = 0; break;
                case IRW_CHSEND: {      /* 통로가 무엇을 담는지는 첫 `chsend` 가 말해 줄 수도 있다 */
                    const int c = st[sp - 2], k = st[sp - 1], e = gir_elk(k);
                    if (e > 0) gir_learn(var, c, org[sp - 2], GIR_CHAN(e), &moved);
                    const int want = gir_is_chan(c) ? gir_elof(c) : -1;
                    if (last && (!gir_fits(GIR_CHAN(0), gir_is_chan(c) ? GIR_CHAN(0) : c, org[sp - 2]) || !gir_fits(want, k, org[sp - 1]) || e < 0)) why = "a value of another kind than the channel carries";
                    o->wk[pc] = want >= 0 ? want : k < 0 ? 0 : k;
                    pop = 2; push = 0; break;
                }
                case IRW_CHRECV: case IRW_AWAIT: {
                    const bool ch = in->w == IRW_CHRECV;
                    const int k = st[sp - 1], none = ch ? GIR_CHAN(0) : GIR_JOB(0);
                    if (k == 0) gir_learn(var, k, org[sp - 1], none, &moved);
                    if (last && !gir_fits(none, (ch ? gir_is_chan(k) : gir_is_job(k)) ? none : k, org[sp - 1])) why = "a wait on something that is not a channel or a task";
                    pop = 1; push = gir_is_chan(k) || gir_is_job(k) ? gir_elof(k) : -1;
                    if (push == -1 && guess) push = 0;
                    o->wk[pc] = push < 0 ? 0 : push;
                    o->refs = true;
                    break;
                }
                default: {
                    const gir_leaf *lf = gir_leaf_of(in->w);
                    if (lf) {      /* 도우미를 부르기만 하는 낱말 — 표가 안다 */
                        for (const char *c = lf->in; *c; c++) pop += *c != 'r';
                        uint32_t at = sp - pop;
                        for (const char *c = lf->in; *c && last; c++)
                            if (*c != 'r') { const int k = st[at++]; if (*c == 'b' ? !gir_is_slice(k) || GIR_KSZ(k) != 1 : *c == 'w' ? !gir_is_slice(k) || GIR_KSZ(k) != 8 : k != 0) why = "a host word given something this stage does not carry as bytes or a number"; }
                        push = lf->out == 's' ? GIR_OSL(GIR_K(1, 0)) : lf->out == 'o' ? GIR_OPT : lf->out == 'v' ? -2 : 0;
                        break;
                    }
                    /* 두 값을 받아 하나를 내는 낱말 */
                    if (gir_pops(in->w) != 2 || sp < 2) { why = "a word whose operands this stage does not count"; break; }   /* 하나짜리를 여기로 흘리면 스택이 한 칸씩 어긋난다(2026-12-28 `trailing_zeros`) */
                    if (last && in->w != IRW_XCHK && (st[sp - 1] > 0 || st[sp - 2] > 0)) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 2; push = gir_checked(in) ? GIR_OPT : 0; break;
                }
                }
                /* 슬라이스를 값처럼 쓰는 자리 */
                if (!why && (in->w == IRW_BRZ || in->w == IRW_SWITCH || in->w == IRW_ASSERT) && st[sp - 1] > 0)
                    why = "a slice, a struct, an option or a result used as a plain value";
                sp -= pop;
                if (push != -2) { org[sp] = in->w == IRW_LOAD ? (int)in->a + 1 : in->w == IRW_CONST && !in->a ? GIR_ORG0 : 0; st[sp++] = push; o->refs = o->refs || gir_is_ref(push); }
            }
            for (uint32_t q = 0; !why && q < o->g.blocks[b].nsucc; q++)      /* 스택에 남은 값은 가는 블록이 받는다 — 오는 길마다 같은 꼴이어야 한다 */
                for (uint32_t i = 0, t = o->g.succ[o->g.blocks[b].succ_at + q]; i < sp && i < o->l.depth[t]; i++) {
                    int *to = &o->bk[t * depth + i];
                    if (st[i] == -1 || *to == st[i]) continue;
                    if (*to == GIR_W128 && !st[i] && o->g.blocks[b].nsucc == 1) continue;      /* 나가는 길에서 넓힌다 */
                    if (*to == -1 || (!*to && st[i] == GIR_W128)) { *to = st[i]; moved = true; }
                    else why = "a value held on the stack across a branch that is of one kind on one path and another on the other";
                }
        }
    }
    for (size_t i = 0; i < (size_t)o->g.nblocks * depth; i++) if (o->bk[i] < 0) o->bk[i] = 0;
    for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) o->refs = o->refs || gir_is_ref(var[v]);
    o->refs = o->refs || gir_is_ref(o->rk);
    if (!why) for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) o->kind[v] = (uint32_t)(var[v] > 0 ? var[v] : 0);
    low_free(st);
    return why;
}

/* 몸(낱말 · 분석)으로 op 하나를 본다. 부름의 대상은 여기서 보지 않는다. */
static const char *gir_look(const gir_unit *u, proven_size_t di) {
    const low_ir_t *ir = u->ir;
    const low_ir_def_t *d = &ir->defs[di];
    gir_op *o = &u->op[di];
    if (!low_cfg_build(d->code, d->ncode, &o->g)) return o->g.error;
    /* 닿는 명령만 본다 — 몸 끝의 덧붙인 `ret` 같은 것은 블록이 아니다 */
    for (uint32_t b = 0; b < o->g.nblocks; b++)
        for (uint32_t pc = o->g.blocks[b].first; pc < o->g.blocks[b].end; pc++) {
            const char *why = gir_word(&d->code[pc]);
            const gir_leaf *lf = gir_leaf_of(d->code[pc].w);
            if (!why && lf && gir_windows()) why = gir_not_windows(lf);
            if (why) return why;
        }
    if (!low_live_build(ir, d, &o->g, &o->l)) return o->l.error;
    if (o->l.skip) return o->l.skip;
    if (!low_struct_build(d->code, &o->g, &o->s)) return o->s.error;
    return NULL;
}

/* 못 내는 것을 부르면 못 낸다 — 더 빠질 것이 없을 때까지. */
static void gir_close_calls(const gir_unit *u) {
    for (bool moved = true; moved; ) {
        moved = false;
        for (proven_size_t i = 0; i < u->ir->ndefs; i++) {
            gir_op *o = &u->op[i];
            const low_ir_def_t *d = &u->ir->defs[i];
            for (uint32_t b = 0; !o->why && b < o->g.nblocks; b++)
                for (uint32_t pc = o->g.blocks[b].first; !o->why && pc < o->g.blocks[b].end; pc++) {
                    /* 가변인자 C 함수는 `IRW_CALL` 이 아니라 **부르는 자리**에서 `IRW_EXTERN` 을 바로 낸다. 받지 않는다 — 여기서 안 막으면
                     * 부르는 쪽의 입력을 C 함수의 인자로 넘긴다(2026-12-27 ASan 이 찾았다). */
                    if (d->code[pc].w == IRW_EXTERN && !d->is_extern) { o->why = "calls a variadic C function"; moved = true; continue; }
                    const long to = gir_later(&d->code[pc]);
                    if (d->code[pc].w != IRW_CALL && to < 0) continue;
                    const proven_size_t c = to >= 0 ? (proven_size_t)to : IR_CALL_IDX(d->code[pc].a);
                    if (c >= u->ir->ndefs || u->op[c].why) { o->why = "calls an op outside this stage"; moved = true; }
                }
        }
    }
}

/* C 뒤끝의 `cbe_mark_depth` 와 같은 그래프(부름 · 같은 심볼)에 같은 셈. 모자라면 모두 센다 — 답은 같다. */
static void gir_mark_depth(const gir_unit *u) {
    const low_ir_t *ir = u->ir;
    const size_t n = ir->ndefs;
    size_t ne = 0;
    for (size_t i = 0; i < n; i++)
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++) ne += ir->defs[i].code[k].w == IRW_CALL;
    size_t *off = (size_t *)low_alloc((n + 1) * sizeof *off), *dst = (size_t *)low_alloc((ne ? ne : 1) * sizeof *dst);
    size_t *canon = (size_t *)low_alloc((n ? n : 1) * sizeof *canon);
    if (!off || !dst || !canon) {
        for (size_t i = 0; i < n; i++) u->depth[i] = true;
    } else {
        size_t m = 0;
        for (size_t i = 0; i < n; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            off[i] = m;
            for (proven_size_t k = 0; k < d->ncode; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                const size_t c = IR_CALL_IDX(d->code[k].a);
                if (c >= n) u->depth[i] = true; else dst[m++] = c;
            }
            const low_ir_def_t *cd = (const low_ir_def_t *)d->canon_of;
            canon[i] = cd ? (size_t)(cd - ir->defs) : (size_t)-1;
        }
        off[n] = m;
        (void)low_depth_solve(n, off, dst, canon, u->depth);
    }
    low_free(off); low_free(dst); low_free(canon);
}

/* 같은 이름이 둘 이상인 op 표시 — 이름순으로 줄 세워 이웃을 본다. */
typedef struct { proven_u8str_view_t name; proven_size_t i; } gir_name;
static int gir_name_cmp(const void *a, const void *b) {
    const proven_u8str_view_t x = ((const gir_name *)a)->name, y = ((const gir_name *)b)->name;
    const int c = memcmp(x.ptr, y.ptr, x.size < y.size ? x.size : y.size);
    return c ? c : (x.size > y.size) - (x.size < y.size);
}

static void gir_hex_data(low_out_t *out, const char *name, proven_size_t no, const proven_byte_t *b, size_t n) {
    low_fpf(out, "data @lw${}{} x\"", proven_arg_cstr(name), PROVEN_ARG((size_t)no));
    for (size_t i = 0; i < n; i++) { low_putc(out, "0123456789abcdef"[b[i] >> 4]); low_putc(out, "0123456789abcdef"[b[i] & 15]); }
    if (!n) low_puts(out, "00");
    low_puts(out, "\" align=1\n");
}

/* 낸 몸이 쓴 실행 때 조각만 덧붙인다. C 뒤끝의 런타임과 같은 뜻: 쓸 수 있는 것은 1 · 2 번 통로뿐이고(그 밖은 멈춘다),
 * 인자는 0 부터이며 없는 자리는 none, 고정 창(`cap allocator`)은 LOW_FIXED_BYTES 를 넘기면 none. */
static void gir_runtime(const gir_unit *u, low_out_t *out) {
    const gir_rt *rt = u->rt;
    for (proven_size_t i = 0; i < u->ir->nstrs; i++)
        if (rt->str[i]) gir_hex_data(out, "s", i, u->ir->strs[i].ptr, u->ir->strs[i].size);
    low_putc(out, '\n');
    for (size_t i = 0; i < GIR_CFN_N; i++) if (rt->cfn[i]) low_fpf(out, "extern @{}{}\n", proven_arg_cstr(GIR_CFN[i].name), proven_arg_cstr(GIR_CFN[i].decl));
    for (size_t i = 0; i < GIR_WIN_N; i++) if (rt->win[i]) low_puts(out, GIR_WIN[i].text);
    for (size_t i = 0; i < GIR_RT_N; i++) if (rt->part[i]) { low_putc(out, '\n'); low_puts(out, GIR_RT[i].text); }
    if (rt->argc) low_puts(out, "\ndata @lw$argc x\"0000000000000000\" align=8\ndata @lw$argv x\"0000000000000000\" align=8\n");
    if (rt->lwarg)
        low_puts(out, "\nfunc @lw$arg(%0: i64, $1) -> (i64, ptr, st) {\n"
                      "  %2: ptr = symaddr @lw$argc\n  %3: i64, $4 = load %2, $1 align=8\n  %5: i1 = icmp.uge %0, %3\n"
                      "  if %5 {\n    %6: i64 = const -1\n    return %6, %2, $4\n  } else {\n    yield\n  }\n"
                      "  %7: ptr = symaddr @lw$argv\n  %8: ptr, $9 = load %7, $4 align=8\n  %10: i64 = const 8\n"
                      "  %11: i64 = mul %0, %10\n  %12: ptr = ptradd %8, %11\n  %13: ptr, $14 = load %12, $9 align=8\n"
                      "  %15: i64, $16 = call @strlen(%13, $14)\n  return %15, %13, $16\n}\n");
    if (rt->cffi)      /* C 함수가 stdio 에 모아 둔 글이 뒤에 나오지 않게 쓰기 전에 내보낸다(C 뒤끝은 같은 버퍼를 쓴다) */
        low_puts(out, "\ndata @lw$null x\"0000000000000000\" align=8\n"
                      "\nfunc @lw$flush($0) -> (st) {\n  %1: ptr = symaddr @lw$null\n  %2: ptr, $3 = load %1, $0 align=8\n"
                      "  %4: i32, $5 = call @fflush(%2, $3)\n  return $5\n}\n");
    if (rt->lwwrite)      /* fwrite 처럼 다 나갈 때까지 — 오류면 그때까지 나간 수 */
        low_puts(out, "\nfunc @lw$write(%0: i64, %1: ptr, %2: i64, $3) -> (i64, st) {\n"
                      "  %4: i64 = const 0\n  %5: i64 = const 1\n  %6: i64 = const 2\n"
                      "  %7: i1 = icmp.ne %0, %5\n  %8: i1 = icmp.ne %0, %6\n  %9: i1 = and %7, %8\n  $10 = trapif %9, $3 code=19\n"
                      "  %11: i32 = trunc %0\n"
                      "  %12: i64, $13 = loop (%14: i64 = %4, $15 = $10) {\n"
                      "    %16: i1 = icmp.uge %14, %2\n    if %16 {\n      exit 1, %14, $15\n    } else {\n      yield\n    }\n"
                      "    %17: ptr = ptradd %1, %14\n    %18: i64 = sub %2, %14\n"
                      "    %19: i64, $20 = call @write(%11, %17, %18, $15)\n"
                      "    %21: i1 = icmp.sle %19, %4\n    if %21 {\n      exit 1, %14, $20\n    } else {\n      yield\n    }\n"
                      "    %22: i64 = add %14, %19\n    next %22, $20\n  }\n"
                      "  return %12, $13\n}\n");
    if (rt->sbytes) low_puts(out, "\ndata @lw$sbytes x\"0000000000000000\" align=8\n");
    if (rt->find)      /* 처음 나온 자리, 없으면 길이 */
        low_puts(out, "\nfunc @lw$find(%0: ptr, %1: i64, %2: i64, $3) -> (i64, st) {\n"
                      "  %4: i64 = const 0\n  %5: i64 = const 1\n  %6: i8 = trunc %2\n"
                      "  %7: i64, $8 = loop (%9: i64 = %4, $10 = $3) {\n"
                      "    %11: i1 = icmp.uge %9, %1\n    if %11 {\n      exit 1, %1, $10\n    } else {\n      yield\n    }\n"
                      "    %12: ptr = ptradd %0, %9\n    %13: i8, $14 = load %12, $10 align=1\n    %15: i1 = icmp.eq %13, %6\n"
                      "    if %15 {\n      exit 1, %9, $14\n    } else {\n      yield\n    }\n"
                      "    %16: i64 = add %9, %5\n    next %16, $14\n  }\n  return %7, $8\n}\n");
    if (rt->iofile || rt->ioread || rt->iowrite || rt->ioopen || rt->ioclose || rt->ioseek) {
        low_puts(out, "\ndata @lw$iotab x\"");      /* 연 파일의 표: 칸마다 번호 + 1(0 = 빈 칸)과 세대 */
        for (int i = 0; i < GIR_IO_NFILE * 8; i++) low_puts(out, "00");
        low_puts(out, "\" align=8\n");
        low_puts(out, GIR_IO_BASE);
        if (rt->iofile) low_puts(out, GIR_IO_FILE);
        if (rt->ioread) low_puts(out, GIR_IO_READ);
        if (rt->iowrite) low_puts(out, GIR_IO_WRITE);
        if (rt->ioopen) low_puts(out, GIR_IO_OPEN);
        if (rt->ioclose) low_puts(out, GIR_IO_CLOSE);
        if (rt->ioseek) low_puts(out, GIR_IO_SEEK);
    }
}

/* `export` 한 C 모양의 `@main` — 종료 코드의 규칙은 C 뒤끝의 런처와 같다(RFC-0030 D3): 정수는 그 값의 아래 8 비트,
 * `result` 는 ok 0 · error 는 (번호 + 1) & 0xff(0 이면 255)와 표준 오류의 한 줄. */
static void gir_program_main(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_t *ir = u->ir;
    const low_ir_def_t *d = &ir->defs[di];
    const gir_op *o = &u->op[di];
    const bool opt = gir_is_opt(o->rk);
    const proven_size_t ne = opt ? ir->nerrs : 0;
    for (proven_size_t e = 0; e < ne; e++) {
        char msg[64];
        low_bfmt(msg, sizeof msg, "exit: error variant {}\n", PROVEN_ARG((size_t)e));
        gir_hex_data(out, "err", e, (const proven_byte_t *)msg, strlen(msg));
    }
    const bool mode = gir_windows() && u->rt->cffi;      /* C 라이브러리를 쓰는 Windows 프로그램: 표준 통로가 줄 끝을 바꾸지 않게 한다(C 뒤끝의 `lw_w_start` 와 같다) */
    if (mode)
        low_puts(out, "\nextern @_setmode(i32, i32, st) -> (i32, st)\nfunc @lw$bytes($0) -> (st) {\n  %b: i32 = const 32768\n  %z: i32 = const 0\n  %o: i32 = const 1\n  %e: i32 = const 2\n"
                      "  %r0: i32, $1 = call @_setmode(%z, %b, $0)\n  %r1: i32, $2 = call @_setmode(%o, %b, $1)\n  %r2: i32, $3 = call @_setmode(%e, %b, $2)\n  return $3\n}\n");
    low_puts(out, "\nfunc @main(%0: i32, %1: ptr, $2) -> (i32, st) export {\n");
    unsigned v = 3, s = 2;
    if (mode) { low_puts(out, "  $3 = call @lw$bytes($2)\n"); v = 4; s = 3; }
    if (u->rt->argc) {        /* 프로그램 이름을 뺀 수와 첫 인자의 자리 */
        low_fpf(out, "  %13: i64 = sext %0\n  %4: i64 = const 1\n  %5: i64 = sub %13, %4\n  %6: ptr = symaddr @lw$argc\n"
                      "  $7 = store %6, %5, ${} align=8\n  %8: i64 = const 8\n  %9: ptr = ptradd %1, %8\n  %10: ptr = symaddr @lw$argv\n"
                      "  $11 = store %10, %9, $7 align=8\n", PROVEN_ARG(s));
        v = 14; s = 11;
    }
    const unsigned zero = v;
    if (d->nparams) low_fpf(out, "  %{}: i64 = const 0\n", PROVEN_ARG(v++));
    const unsigned tag = opt ? v++ : 0, r = v++, after = v++;
    low_puts(out, "  ");
    if (opt) low_fpf(out, "%{}: i64, ", PROVEN_ARG(tag));
    low_fpf(out, "%{}: i64, ${} = call ", PROVEN_ARG(r), PROVEN_ARG(after));
    gir_symbol(out, d->name, di, o->twice, "");
    low_putc(out, '(');
    for (proven_size_t q = 0; q < d->nparams; q++) low_fpf(out, "%{}, ", PROVEN_ARG(zero));    /* 매개변수는 권한뿐이다(E-ENTRY-PARAMS) */
    low_fpf(out, "${})\n", PROVEN_ARG(s));
    s = after;
    if (ne && u->rt->cffi) {      /* 오류 한 줄은 C 가 모아 둔 글 뒤에 */
        low_fpf(out, "  ${} = call @lw$flush(${})\n", PROVEN_ARG(v), PROVEN_ARG(s));
        s = v++;
    }
    if (!opt) {
        low_fpf(out, "  %{}: i32 = trunc %{}\n  return %{}, ${}\n}}\n", PROVEN_ARG(v), PROVEN_ARG(r), PROVEN_ARG(v), PROVEN_ARG(s));
        return;
    }
    if (ne) {
        const unsigned four = v++, is = v++;
        low_fpf(out, "  %{}: i64 = const 4\n  %{}: i1 = icmp.eq %{}, %{}\n  if %{} {{\n", PROVEN_ARG(four), PROVEN_ARG(is), PROVEN_ARG(tag), PROVEN_ARG(four), PROVEN_ARG(is));
        for (proven_size_t e = 0; e < ne; e++) {
            const unsigned k = v, hit = v + 1, p = v + 2, n = v + 3, fd = v + 4, wr = v + 5, c = v + 6, ws = v + 7;
            v += 8;
            unsigned code = (unsigned)((e + 1) & 0xff);
            if (!code) code = 255;
            char msg[64];
            low_bfmt(msg, sizeof msg, "exit: error variant {}\n", PROVEN_ARG((size_t)e));
            low_fpf(out, "    %{}: i64 = const {}\n    %{}: i1 = icmp.eq %{}, %{}\n", PROVEN_ARG(k), PROVEN_ARG((size_t)e), PROVEN_ARG(hit), PROVEN_ARG(r), PROVEN_ARG(k));
            low_fpf(out, "    if %{} {{\n      %{}: ptr = symaddr @lw$err{}\n", PROVEN_ARG(hit), PROVEN_ARG(p), PROVEN_ARG((size_t)e));
            low_fpf(out, "      %{}: i64 = const {}\n      %{}: i32 = const 2\n", PROVEN_ARG(n), PROVEN_ARG(strlen(msg)), PROVEN_ARG(fd));
            low_fpf(out, "      %{}: i64, ${} = call @write(%{}, %{}, %{}, ${})\n", PROVEN_ARG(wr), PROVEN_ARG(ws), PROVEN_ARG(fd), PROVEN_ARG(p), PROVEN_ARG(n), PROVEN_ARG(s));
            low_fpf(out, "      %{}: i32 = const {}\n      return %{}, ${}\n    }} else {{\n      yield\n    }}\n",
                    PROVEN_ARG(c), PROVEN_ARG(code), PROVEN_ARG(c), PROVEN_ARG(ws));
        }
        low_fpf(out, "    %{}: i32 = const 255\n    return %{}, ${}\n  }} else {{\n    yield\n  }}\n", PROVEN_ARG(v), PROVEN_ARG(v), PROVEN_ARG(s));
        v++;
    }
    low_fpf(out, "  %{}: i32 = const 0\n  return %{}, ${}\n}}\n", PROVEN_ARG(v), PROVEN_ARG(v), PROVEN_ARG(s));
}

int low_gir_emit(const low_parse_result_t *pr, const low_ir_t *ir, low_out_t *out, bool program) {
    int emitted = 0;
    proven_size_t entry = ir->ndefs;
    g_gir_entry_name = NULL;
    if (program) {
        for (proven_size_t i = 0; i < ir->ndefs; i++)      /* C 뒤끝과 같은 고르기 */
            if (ir->defs[i].lowered && !ir->defs[i].is_test && ir->defs[i].name.size == 4 && !memcmp(ir->defs[i].name.ptr, "main", 4)) entry = i;
        if (entry == ir->ndefs) { low_fpf(low_stderr(), "lowentc: no `main` — a program needs an entry op\n"); return -1; }
        g_gir_entry_name = ir->defs[entry].name.ptr;
    }
    low_puts(out, "gir 1 ptrbits=64\ntrap 1 \"integer overflow at the declared width\" exit=70\ntrap 2 \"unreachable\" exit=70\n"
                  "trap 3 \"call depth limit exceeded\" exit=70\n"
                  "trap 4 \"a parameter's TYPE range was violated at the program boundary\" exit=70\n"
                  "trap 5 \"value does not fit the target width\" exit=70\n"
                  "trap 6 \"divide by zero\" exit=70\ntrap 7 \"modulo by zero\" exit=70\n"
                  "trap 8 \"the shift amount is not smaller than the type's width\" exit=70\n"
                  "trap 9 \"requires violated at entry\" exit=70\ntrap 10 \"ensures violated at exit\" exit=70\n"
                  "trap 11 \"errors clause violated\" exit=70\ntrap 12 \"the program called `panic`\" exit=70\n"
                  "trap 13 \"slice index out of bounds\" exit=70\ntrap 14 \"subslice out of bounds\" exit=70\n"
                  "trap 15 \"two slices overlap where one of them is written\" exit=70\n"
                  "trap 16 \"some_value of none\" exit=70\ntrap 17 \"ok_value of an error\" exit=70\ntrap 18 \"error_value of an ok\" exit=70\n"
                  "trap 19 \"only 1 (stdout) and 2 (stderr) are writable\" exit=70\n"
                  "trap 20 \"the bytes are not a whole number of elements\" exit=70\n"
                  "trap 21 \"this is not an open file (`cap file_system` reaches files, not the standard streams)\" exit=70\n"
                  "trap 22 \"not a readable device: 0 is the standard input, a file comes from an open\" exit=70\n"
                  "trap 23 \"not a writable device: 1 is the standard output, 2 the standard error, a file comes from an open\" exit=70\n"
                  "trap 24 \"open mode must be 0 (read), 1 (create), 2 (append) or 3 (create new)\" exit=70\n"
                  "trap 25 \"not an open device\" exit=70\ntrap 26 \"only an open file can be moved in\" exit=70\n"
                  "trap 27 \"seek whence must be 0 (set), 1 (cur) or 2 (end)\" exit=70\n"
                  "trap 28 \"the list literals and struct values living on this call chain need more than the stack budget\" exit=70\n"
                  "trap 29 \"the allocator gave fewer bytes than the list needs\" exit=70\n"
                  "trap 30 \"copy: the two slices are not the same length\" exit=70\n"
                  "trap 31 \"region reset needs its own mark\" exit=70\n"
                  "trap 32 \"not an open directory handle\" exit=70\ntrap 33 \"too many open directories\" exit=70\n"
                  "trap 34 \"not an open socket handle\" exit=70\ntrap 35 \"too many open sockets\" exit=70\n"
                  "trap 36 \"port out of range\" exit=70\ntrap 37 \"IPv4 address out of range\" exit=70\n"
                  "trap 38 \"" LW_SINKFULL_MSG "\" exit=70\ntrap 39 \"" LW_ENUMCAST_MSG "\" exit=70\n"
                  "trap 40 \"" LW_NODEKIDS_MSG "\" exit=70\ntrap 41 \"value outside the range of its type\" exit=70\n");
    bool rio = false, pd = false;
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        for (proven_size_t k = 0; ir->defs[i].code && k < ir->defs[i].ncode; k++)
            pd = pd || ir->defs[i].par_wrap || ir->defs[i].bulk_id >= 0 || (ir->defs[i].code[k].w == IRW_CALL && (ir->defs[i].code[k].a & IR_CALL_PD)), rio = rio || ir->defs[i].code[k].w == IRW_RNEW || ir->defs[i].code[k].w == IRW_RREAD || ir->defs[i].code[k].w == IRW_RWRITE;
    if (rio)
        low_puts(out, "trap 58 \"not a reactor handle\" exit=70\ntrap 59 \"not a file descriptor\" exit=70\n"
                  "trap 60 \"the reactor's backing bytes are ITS OWN: a read destination may not overlap them (RFC-0022 D-B)\" exit=70\n");
    bool later = false;
    for (proven_size_t i = 0; i < ir->ndefs; i++) later = later || ir->defs[i].is_actor;
    if (later || rio || pd || cbe_uses_conc(ir))
        low_puts(out, "trap 42 \"out of memory\" exit=70\ntrap 43 \"`send` on actor handle 0 \xe2\x80\x94 this actor was never spawned\" exit=70\n"
                  "trap 44 \"the actor's bounded mailbox is full\" exit=70\n"
                  "trap 45 \"the task/message queue is exhausted \xe2\x80\x94 too many messages and tasks wait at once (docs/runtime-pools.md)\" exit=70\n"
                  "trap 46 \"deadlock: a `send` waits for an actor that no flow will let go\" exit=70\n"
                  "trap 47 \"deadlock: every task waits on a channel or a task, and none can run\" exit=70\n"
                  "trap 48 \"`drain` of an actor that is handling a message\" exit=70\n"
                  "trap 49 \"`await` on handle 0 \xe2\x80\x94 this `task` was never given a flow\" exit=70\n"
                  "trap 50 \"the awaited task never completed\" exit=70\ntrap 51 \"the awaited task was cancelled\" exit=70\n"
                  "trap 52 \"channel pool exhausted \xe2\x80\x94 64 channels (docs/runtime-pools.md)\" exit=70\n"
                  "trap 53 \"`chsend` on handle 0 \xe2\x80\x94 this `chan` was never given a channel\" exit=70\n"
                  "trap 54 \"`chsend` on a full channel with no receiver\" exit=70\n"
                  "trap 55 \"`chrecv` on handle 0 \xe2\x80\x94 this `chan` was never given a channel\" exit=70\n"
                  "trap 56 \"`chrecv` on an empty channel with no sender\" exit=70\n"
                  "trap 57 \"`drain` on actor handle 0 \xe2\x80\x94 this actor was never spawned\" exit=70\n");
    for (proven_size_t i = 0; i < ir->nerrs; i++) {     /* 오류 값은 번호다 — 읽는 쪽을 위해 이름을 적어 둔다 */
        low_fpf(out, "; error {} ", PROVEN_ARG((size_t)i));
        low_write(out, ir->errs[i].ptr, ir->errs[i].size);
        low_putc(out, '\n');
    }
    g_gir_places = low_ir_mode_places_traps();
    low_out_t *const real = out;
    low_out_t *body = NULL;
    if (g_gir_places) {     /* 어느 파일이 쓰이는지는 몸을 다 적어야 안다 — 몸을 모아 두고 `file` 줄을 앞에 놓는다 */
        const size_t nf = ir->nfiles ? ir->nfiles : 1;
        g_gir_nf = 0; g_gir_fno = (uint32_t *)low_zalloc(nf, sizeof *g_gir_fno); g_gir_ford = (uint32_t *)low_zalloc(nf, sizeof *g_gir_ford);
        body = low_out_mem();
        if (!g_gir_fno || !g_gir_ford || !body) { g_gir_places = false; if (body) (void)low_out_close(body); body = NULL; }
        else out = body;
    }
    g_lay_pr = pr;
    g_lay = (gir_lay *)low_zalloc(ir->nstructs ? ir->nstructs : 1, sizeof *g_lay);
    const size_t n = ir->ndefs ? ir->ndefs : 1;
    gir_unit u = { .ir = ir, .op = (gir_op *)low_zalloc(n, sizeof(gir_op)), .depth = (bool *)low_zalloc(n, sizeof(bool)) };
    gir_rt rt = { .str = (bool *)low_zalloc(ir->nstrs ? ir->nstrs : 1, sizeof(bool)) };
    u.rt = &rt;
    u.conc = cbe_uses_conc(ir);
    g_nelk = 1;
    gir_name *names = (gir_name *)low_alloc(n * sizeof *names);
    if (!u.op || !u.depth || !names || !rt.str) { low_puts(out, "; skipped *: out of memory\n"); goto done; }
    for (proven_size_t i = 0; i < ir->ndefs; i++) names[i] = (gir_name){ ir->defs[i].name, i };
    qsort(names, ir->ndefs, sizeof *names, gir_name_cmp);
    for (proven_size_t i = 1; i < ir->ndefs; i++)
        if (!gir_name_cmp(&names[i - 1], &names[i])) u.op[names[i - 1].i].twice = u.op[names[i].i].twice = true;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {      /* 부르는 C 함수와 이름이 같은 op 은 번호를 단다(`stdio.write`) */
        for (size_t k = 0; k < GIR_CFN_N; k++) if (gir_is(ir->defs[i].name, GIR_CFN[k].name)) u.op[i].twice = true;
        for (size_t k = 0; gir_windows() && k < GIR_WIN_N; k++) if (gir_is(ir->defs[i].name, GIR_WIN[k].name)) u.op[i].twice = true;
        for (proven_size_t j = 0; !u.op[i].twice && j < ir->ndefs; j++)
            if (ir->defs[j].is_extern && gir_same_name(ir->defs[i].name, ir->defs[j].link_name)) u.op[i].twice = true;
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++) u.op[i].why = gir_head(pr, ir, i, &u.op[i]);
    for (proven_size_t i = 0; i < ir->ndefs; i++) if (!u.op[i].why) u.op[i].why = gir_look(&u, i);
    for (proven_size_t i = 0; i < ir->ndefs; i++)       /* 같은 C 이름의 선언이 갈리면 뒤의 것은 내지 않는다 */
        for (proven_size_t j = 0; ir->defs[i].is_extern && !u.op[i].why && j < i; j++)
            if (ir->defs[j].is_extern && !u.op[j].why && gir_same_name(ir->defs[i].link_name, ir->defs[j].link_name) && !gir_extern_same(&u, j, i))
                u.op[i].why = "a C name declared twice with different signatures";
    if (program && !u.op[entry].why && u.op[entry].rk && u.op[entry].rk != GIR_OPT) u.op[entry].why = "a `main` whose result is not an integer or a result";
    if (program && !u.op[entry].why && u.op[entry].is_void) u.op[entry].why = "a `main` with no result";
    gir_close_calls(&u);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {     /* 꼴은 부름의 대상이 정해진 뒤에 */
        if (u.op[i].why) continue;
        u.op[i].kind = (uint32_t *)low_zalloc(LOW_LIVE_STACK0, sizeof(uint32_t));
        u.op[i].wk = (int *)low_zalloc((size_t)ir->defs[i].ncode + 1, sizeof(int));
        u.op[i].fst = (uint32_t *)low_zalloc((size_t)ir->defs[i].ncode + 1, sizeof(uint32_t));
        u.op[i].why = u.op[i].kind && u.op[i].fst && u.op[i].wk ? gir_kinds(&u, i) : "out of memory";
    }
    gir_close_calls(&u);
    gir_mark_depth(&u);
    for (proven_size_t i = 0; i < ir->ndefs; i++) u.restart = u.restart || (!u.op[i].why && gir_supervised(&u, i));
    for (proven_size_t i = 0; i < ir->ndefs; i++) if (ir->defs[i].is_extern && !u.op[i].why) rt.cffi = true;
    gir_cstructs(&u, out);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const char *why = u.op[i].why;
        if (!why) why = gir_func(&u, i, out);
        if (why) {
            low_puts(out, "\n; skipped ");
            low_write(out, ir->defs[i].name.ptr, ir->defs[i].name.size);
            low_fpf(out, ": {}\n", proven_arg_cstr(why));
        } else emitted++;
    }
    gir_shells(&u, out);
    for (size_t k = 0; k < GIR_RT_N; k++) if (rt.part[k] && !strcmp(GIR_RT[k].name, "queue")) { gir_rt_part(&rt, u.restart ? "run_restart" : "run_plain"); break; }
    for (size_t k = 0; k < GIR_RT_N; k++) if (rt.part[k] && !strcmp(GIR_RT[k].name, "sched")) {      /* 입출력을 기다리는 태스크가 있을 수 있을 때만 `poll` 을 부른다 */
        bool io = false;
        for (size_t j = 0; j < GIR_RT_N; j++) io = io || (rt.part[j] && !strcmp(GIR_RT[j].name, "rio"));
        gir_rt_part(&rt, io ? "io_on" : "io_off");
        break;
    }
    for (size_t k = 0; k < GIR_RT_N; k++) if (rt.part[k] && !strcmp(GIR_RT[k].name, "conc_ctx")) rt.sbytes = true;
    if (program) {
        if (u.op[entry].why) {
            for (proven_size_t i = 0; i < ir->ndefs; i++)      /* 까닭의 사슬 — `main` 이 못 서면 못 낸 op 을 모두 말한다 */
                if (u.op[i].why) low_fpf(low_stderr(), "lowentc: skipped {}: {}\n", low_sv((const char *)ir->defs[i].name.ptr, (int)ir->defs[i].name.size), proven_arg_cstr(u.op[i].why));
            low_fpf(low_stderr(), "lowentc: the lowend backend cannot build this `main`: {}\n", proven_arg_cstr(u.op[entry].why));
            emitted = -1;
        }
    }
    if (program && emitted >= 0 && gir_is_opt(u.op[entry].rk) && ir->nerrs) rt.write = true;      /* 오류로 끝난 `main` 의 한 줄 */
    if (rt.write) gir_rt_cfn(&rt, "write");
    if (rt.strlen_) gir_rt_cfn(&rt, "strlen");
    if (rt.memmove_) gir_rt_cfn(&rt, "memmove");
    if (rt.cffi) gir_rt_cfn(&rt, "fflush");
    if (rt.iofile || rt.ioread || rt.iowrite || rt.ioopen || rt.ioclose || rt.ioseek) gir_rt_cfn(&rt, "__errno_location poll");
    if (rt.ioread) gir_rt_cfn(&rt, "read");
    if (rt.ioopen) gir_rt_cfn(&rt, "open");
    if (rt.ioclose) gir_rt_cfn(&rt, "close");
    if (rt.ioseek) gir_rt_cfn(&rt, "lseek");
    gir_extern_decls(&u, out);
    gir_runtime(&u, out);
    if (program && emitted >= 0 && !u.op[entry].why) {
        /* C 함수의 이름은 다른 op 의 기호나 실행 때 조각이 잇는 이름과 겹칠 수 없다 */
        for (proven_size_t i = 0; i < ir->ndefs && emitted >= 0; i++) {
            const proven_u8str_view_t c = ir->defs[i].link_name;
            if (!ir->defs[i].is_extern || u.op[i].why) continue;
            const char *why = NULL;
            for (proven_size_t j = 0; j < ir->ndefs && !why; j++)
                if (!ir->defs[j].is_extern && !u.op[j].why && gir_same_name(ir->defs[j].name, c)) why = "an op has the same name";
            for (size_t k = 0; k < GIR_CFN_N && !why; k++)
                if (rt.cfn[k] && gir_same_name(c, proven_u8str_view_from_cstr(GIR_CFN[k].name))) why = "the runtime takes it from C with its own signature";
            for (size_t k = 0; k < GIR_WIN_N && !why; k++)
                if (rt.win[k] && gir_same_name(c, proven_u8str_view_from_cstr(GIR_WIN[k].name))) why = "the runtime has its own for Windows";
            if (why) {
                low_fpf(low_stderr(), "lowentc: the lowend backend cannot build this `main`: the C function `{}` cannot be declared — {}\n",
                        low_sv((const char *)c.ptr, (int)c.size), proven_arg_cstr(why));
                emitted = -1;
            }
        }
        if (emitted >= 0) gir_program_main(&u, entry, out);
    }
done:
    for (proven_size_t q = 0; body && q < g_gir_nf; q++) {     /* 자리의 파일 — 사용자가 준 길 그대로 */
        const uint32_t i = g_gir_ford[q];
        low_fpf(real, "file {} \"", PROVEN_ARG((size_t)q + 1));
        const char *f0 = ir->files[i] ? ir->files[i] : "";
        static const struct { const char *at; size_t skip; } own[] = { { "/../../lib/", 7 }, { "/../std/", 4 }, { "/.lowent/lib/", 1 } };   /* 처리기가 스스로 찾은 모듈(main.c std_scan) — 이 기계의 길을 싣지 않는다 */
        for (size_t k = 0; k < 3; k++) { const char *at = strstr(f0, own[k].at); if (at) { f0 = at + own[k].skip; break; } }
        for (const char *f = f0; *f; f++) { if (*f == '"' || *f == '\\') low_putc(real, '\\'); low_putc(real, *f); }
        low_puts(real, "\"\n");
    }
    if (body) {
        const proven_u8str_view_t v = low_out_mem_view(body);
        low_write(real, v.ptr, v.size);
        (void)low_out_close(body);
    }
    low_free(g_gir_fno); low_free(g_gir_ford); g_gir_fno = g_gir_ford = NULL;
    g_gir_entry_name = NULL;
    for (proven_size_t i = 0; g_lay && i < ir->nstructs; i++) { low_free(g_lay[i].off); low_free(g_lay[i].kind); }
    low_free(g_lay); g_lay = NULL; g_lay_pr = NULL;
    for (proven_size_t i = 0; u.op && i < ir->ndefs; i++) {
        low_struct_free(&u.op[i].s);
        low_live_free(&u.op[i].l);
        low_cfg_free(&u.op[i].g);
        low_free(u.op[i].kind);
        low_free(u.op[i].bk);
        low_free(u.op[i].fst);
        low_free(u.op[i].wk);
    }
    low_free(u.op); low_free(u.depth); low_free(names); low_free(rt.str);
    return emitted;
}
