#define _POSIX_C_SOURCE 200809L
// low_cbe_fast.c — C backend typed fast-path body emitter (see low_cbe_priv.h).
#include "low_cbe_priv.h"

// ★★★ **빠른 본문** — `lowv` 가 한 번도 안 나온다. 정수는 `long long`, 바이트 슬라이스는
//   `(포인터, 길이)`. 계약(범위·깊이·오버플로)은 **그대로 다** 있다 — 싸게 있을 뿐이다.
// ★ 반환 직전에 **구조체 파라미터를 되쓴다** — 참조로 받았으니 참조로 돌려줘야 한다.
static void cbe_wb(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out) {
    (void)ir;
    if (cbe_pmut(d)) {
        // ★ 되쓸 것이 없다 — 피호출자와 호출자가 **같은 바이트**를 본다.
    }
    // ★ 비트셋 파라미터는 **언제나** 되쓴다 — 참조로 받았으니 참조로 돌려준다(비용은 store 하나).
    { proven_size_t nb = 0;
      for (proven_size_t q = 0; q < d->nparams; q++)
          if ((d->param_bset >> q) & 1u)
              low_fpf(out, "    ab[{}] = loc[{}];\n", PROVEN_ARG((size_t)((size_t)nb++)), PROVEN_ARG((size_t)((size_t)q))); }
}

// ★ FFI 슬라이스 원소의 C 타입 — 전엔 폭에 상관없이 `unsigned char` 였다(`slice u32` 도!).
//   C 는 그것을 **잘못된 포인터 타입**으로 받았다(f64 반환과 같은 부류의 거짓말). 이제 폭으로
//   정직하게 낸다. 구조체 원소 슬라이스(param_selem)나 미지 폭은 바이트(unsigned char)로 둔다.
//   ★ 길이(.n)는 이미 **원소 수**다(경계에서 view_array 가 바이트를 폭으로 나눠 둔다) — 그대로 넘긴다.
const char *cbe_slice_ctype(proven_u8 ebits, proven_u16 selem) {
    if (selem) return "unsigned char";      // 구조체 슬라이스 — C 는 바이트로 본다
    switch (ebits) {
        case 8:   return "uint8_t";
        case 108: return "int8_t";
        case 16:  return "uint16_t";
        case 32:  return "uint32_t";
        case 64:  return "uint64_t";
        case 116: return "int16_t";          // ★ 부호형 다바이트도 정직하게 — 전엔 unsigned char 로
        case 132: return "int32_t";          //   폭·부호를 떨궈 --emit-h 헤더가 구현 불가능한 시그니처였다
        case 164: return "int64_t";          //   (slice i32 를 unsigned char* 로·길이는 원소수 → C 가 오독)
        default:  return "unsigned char";    // 미지 폭 — 바이트로 (거짓말하지 않는다)
    }
}

// ★★★ **extern 의 반환 C 타입을 폭으로 정직하게** (RFC-0068 후속 · f64→double 과 같은 규율).
//   ~~반환을 언제나 long long 으로 선언~~ 하던 것이 f64 를 잘못된 레지스터로 읽었고(그건 닫혔다),
//   **정수 폭도 같은 문제**다: `int printf(...)` 을 `long long printf(...)` 로 선언하면 **stdio.h 와
//   충돌해 컴파일이 안 된다** — 즉 실제 libc 심볼(printf·atoi·strcmp…)을 **직접 못 부른다**.
//   ⇒ 선언된 출력 폭 그대로 C 타입을 낸다. 값은 여전히 long long 슬롯으로 받는다(더 좁은 정수는
//   그 프로토타입 덕에 컴파일러가 부호/영 확장을 정확히 한다 — 반환 수신 코드는 안 바꾼다).
const char *cbe_ret_ctype(const low_ir_def_t *d) {
    if (d->out_ptr)    return "const char *";     // cstr — 널종단 char*
    if (cbe_ret_flt(d)) return "double ";          // f64/f32 (f32 도 double 로 — 기존 동작 유지)
    proven_u8str_view_t t = d->out_tyname;
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("i8")))    return "signed char ";
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("u8")))    return "unsigned char ";
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("i16")))   return "short ";
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("u16")))   return "unsigned short ";
    // ★ 32 비트는 `int32_t` — 호스트에서는 `int` 와 같은 타입이라 libc 원형과 부딪치지 않고, `int` 가 16 비트인 AVR 에서도 폭이 맞다(RFC-0054 §8-7 A2).
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("i32")))   return "int32_t ";
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("u32")))   return "uint32_t ";
    if (proven_u8str_view_eq(t, proven_u8str_view_from_cstr("u64"))
     || proven_u8str_view_eq(t, proven_u8str_view_from_cstr("usize"))) return "unsigned long long ";
    return "long long ";                            // i64 · idiff · 기본
}

static void cbe_scalar_body_raw(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out);
// ★★★ RFC-0150 §8-10 (2026-10-22) — **지역을 선언 폭의 C 타입으로** 낸다.
//   재 보니(§4.11 보탬) 값 스택(`st[sp++]`)은 gcc 가 이미 지운다 — 그것을 지역 변수로 바꿔도 0.608 → 0.608 ms.
//   느린 것은 누산기가 `long long` 칸에 살아 셈마다 폭을 다시 펴는 것이었다(`movl %eax, %eax` 가 의존 사슬에 든다 ·
//   벡터화기는 «reduction: unknown pattern»). 지역을 `uint32_t` 로 두면 검사판 0.604 → 0.318 ms(손으로 쓴 C 0.317),
//   감기판은 gcc 가 벡터화한다(0.09 ms).
//   ★ 건전성: 좁은 칸에 담으면 폭 밖의 값은 잘린다. 그래서 그 지역에 **쓰는 자리가 모두** 폭에 맞는 값을 담는다고
//     보일 때만 바꾼다 — 바로 앞 명령이 같은 폭 · 같은 부호의 셈(넘치면 멈춤 · 감기 · 포화 — 결과가 늘 폭 안)이거나
//     폭에 드는 상수이고, 그 저장이 갈래가 모이는 자리가 아닐 때. 방출된 본문에서 그 지역에 쓰는 글자를 다시 세어
//     (`loc[K] =` · `|=` · `&loc[K]` …) 그 수가 맞을 때만 이름을 바꾼다. 하나라도 모르는 쓰기가 있으면 옛 칸 그대로다.
static unsigned short g_fitn[64];     // 지역마다: 폭에 맞는다고 보인 저장의 수
unsigned short *g_wide;    // def 마다: 선언 폭이 좁은데 `long long` 으로 남은 지역의 수(`--why-slow`)
unsigned low_cbe_wide_of(proven_size_t i) { return i < g_optab_n ? g_wide[i] : 0; }
static bool cbe_fits_meta(long long v, unsigned m) {
    const int bits = (int)(m & 0xff); const bool sg = (m & IR_TY_SIGNED) != 0;
    if (sg) return v >= -(1ll << (bits - 1)) && v <= (1ll << (bits - 1)) - 1;
    return v >= 0 && v <= (long long)((1ull << bits) - 1);
}
// 폭 v(bits | 부호)의 값이 모두 폭 m 에 드는가.
static bool cbe_meta_within(unsigned v, unsigned m) {
    const unsigned b = v & 0xff, B = m & 0xff; const bool s = (v & IR_TY_SIGNED) != 0, S = (m & IR_TY_SIGNED) != 0;
    if (!b || !B) return false;
    return s ? (S && B >= b) : (S ? B > b : B >= b);
}
// 바로 앞 명령이 이 지역의 선언 폭에 맞는 값을 냈는가(그 저장이 갈래가 모이는 자리가 아닐 때만 묻는다).
//   idxm = 바로 앞 명령이 슬라이스 칸을 읽었으면 그 칸의 폭(아니면 0).
static bool cbe_store_fits(const low_ir_def_t *d, proven_size_t j, unsigned m, unsigned idxm) {
    if (!m || j == 0) return false;
    if (idxm) return cbe_meta_within(idxm, m);
    const low_ir_ins_t *pv = &d->code[j - 1];
    if (pv->w == IRW_CONST) return cbe_fits_meta((long long)pv->a, m);
    if (pv->w != IRW_ADD && pv->w != IRW_SUB && pv->w != IRW_MUL) return false;
    const long long a = (long long)pv->a;
    if (!(a & IR_TY_KNOWN) || (a & (IR_TY_FLT | IR_POL_CHK | IR_POL_PROVEN))) return false;
    return (a & 0xff) == (long long)(m & 0xff) && ((a & IR_TY_SIGNED) != 0) == ((m & IR_TY_SIGNED) != 0);
}
// 본문에서 `loc[K]` 에 쓰는 글자를 센다. 모르는 꼴(주소 · 증감)은 큰 수를 내서 바꾸지 못하게 한다.
static unsigned cbe_loc_writes(const char *body, int k) {
    char pat[24]; low_bfmt(pat, sizeof pat, "loc[{}]", PROVEN_ARG((int)(k)));
    const size_t ln = strlen(pat); unsigned n = 0;
    for (const char *p = body; (p = strstr(p, pat)); p += ln) {
        if (p != body) { char c = p[-1]; if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') continue; }
        if (p != body && (p[-1] == '&' || (p - body >= 2 && (p[-2] == '+' || p[-2] == '-') && p[-1] == p[-2]))) return 1000;
        const char *q = p + ln; while (*q == ' ') q++;
        if ((q[0] == '+' || q[0] == '-') && q[1] == q[0]) return 1000;
        if (q[0] == '=' && q[1] != '=') { n++; continue; }
        if (q[0] && strchr("+-*/%|&^", q[0]) && q[1] == '=') { n++; continue; }
        if ((q[0] == '<' || q[0] == '>') && q[1] == q[0] && q[2] == '=') { n++; continue; }
    }
    return n;
}

// ★★★ **프레임은 호출마다 0 으로 채워진다 — 그러니 안 쓰는 칸을 잡으면 그대로 비용이다** (2026-07-27).
//
//   전에는 지역이 n 개면 **여섯 종류 모두** n 칸씩 잡고 전부 0 초기화했다: `rloc[n][8]` 과
//   `vloc[n][8]` 만 해도 n×128 바이트다. fib 처럼 **정수만 쓰는 재귀**는 호출마다 1KB 넘는
//   memset 을 지고 돌았다(벤치에서 C 의 10배 — 그 절반이 이것이었다).
//
//   ⇒ **본문을 먼저 만들고, 본문이 실제로 만지는 종류만 잡는다.** 종류를 여기서 다시 추론하면
//     그 추론이 두 벌이 되고 두 벌은 반드시 갈린다(교훈 7) — 그래서 **방출된 글자**를 본다.
//     이것이 유일한 답이다: 본문이 `rloc[` 를 안 쓰면 `rloc` 는 없어도 된다.
static bool cbe_uses(const char *body, const char *name) {
    size_t ln = strlen(name);
    for (const char *p = body; (p = strstr(p, name)); p += ln) {
        // `loc[` 는 `sloc[`·`rloc[` … 의 꼬리이기도 하다 — 앞 글자가 이름의 일부면 건너뛴다.
        if (p != body) { char c = p[-1]; if ((c >= 'a' && c <= 'z') || c == '_') continue; }
        return true;
    }
    return false;
}
// ★★ 2026-12-07 (W-20261207-1056 · RFC-0169 §8-5) — **지역 배열은 그 종류가 쓰는 가장 높은 번호 + 1 칸만 잡는다.**
//   지역 번호는 종류를 가리지 않고 하나로 매겨진다(0 … n−1). 그런데 배열은 종류마다 n 칸씩 잡았다 — 그래서 정수 임시 하나가
//   늘면 레코드 칸(`rbuf` 64 B) · 결과 칸(`wloc`) · 슬라이스 칸(`sloc`)도 한 칸씩 늘었다. RVSDG 가 끌어올리고 합친 값을 새 정수
//   지역에 두자 `prog/grep.low` 의 가장 큰 빠른 틀이 2,816 → 3,408 B 로 컸던 까닭이다. 벡터 지역(`vloc_`)이 이미 쓰는 규칙을
//   다른 배열에도 쓴다: 번호가 전부 리터럴이면 본문에서 정확히 읽힌다. **리터럴이 아닌 색인이나 맨 이름**(`loc + k` · `sizeof loc`)이
//   하나라도 있으면 옛 크기 n 으로 물러난다(안전한 쪽).
static size_t cbe_span(const char *body, const char *name, size_t n) {
    size_t ln = strlen(name), hi = 0;
    bool any = false;
    for (const char *p = body; (p = strstr(p, name)); p += ln) {
        if (p != body) { char c = p[-1]; if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') continue; }
        char e = p[ln];
        if ((e >= 'a' && e <= 'z') || (e >= 'A' && e <= 'Z') || (e >= '0' && e <= '9') || e == '_') continue;   // 더 긴 이름의 머리
        if (e != '[') return n;                                    // 맨 이름 — 주소로 쓰일 수 있다
        const char *q = p + ln + 1;
        if (*q < '0' || *q > '9') return n;                        // 리터럴이 아닌 색인
        size_t v = 0;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (size_t)(*q - '0'); q++; if (v > n) return n; }
        if (*q != ']') return n;                                   // `loc[3 + k]` 같은 식
        if (v + 1 > hi) hi = v + 1;
        any = true;
    }
    if (!any) return n;
    return hi < n ? hi : n;
}
// 본문이 만지는 인자 배열을 읽는다. 못 읽으면 **전부 넘긴다**(안전한 쪽).
unsigned cbe_argmask_of(const char *body) {
    unsigned m = 0;
    if (cbe_uses(body, "ai[")) m |= LWA_AI;
    if (cbe_uses(body, "as[")) m |= LWA_AS;
    if (cbe_uses(body, "af[")) m |= LWA_AF;
    if (cbe_uses(body, "ar[")) m |= LWA_AR;
    if (cbe_uses(body, "ab[")) m |= LWA_AB;
    if (cbe_uses(body, "ao[")) m |= LWA_AO;
    if (cbe_uses(body, "av[")) m |= LWA_AV;
    if (cbe_uses(body, "rsl[")) m |= LWA_RSL;   // ★ 레코드의 슬라이스 필드(RFC-0106 단계 1)
    return m;
}
// 시그니처의 파라미터 목록 — 마스크가 고른 것만. 비면 `void`.
// ★★★★★ **호출 깊이 원장은 인자다** (2026-08-16, WO-0056 P3).
//   전에는 메모리 카운터(`_Thread_local int lw_depth`)를 호출마다 **읽고 썼다**. 그것이
//   fib(32) 에서 호출 비용의 **3분의 1** 이었다(×3.65 → ×2.40 실측).
//   ★ 원인 진단을 한 번 틀렸다: 처음엔 **TLS** 가 비싼 줄 알았는데, 평범한 `static` 전역으로
//     바꿔도 **똑같았다**(13.86 vs 14.01 ms). 비싼 것은 스레드지역이라는 것이 아니라
//     **메모리라는 것**이다 — 재귀 호출 사이에 읽기-수정-쓰기가 끼면 레지스터에 못 산다.
//   ⇒ 인자로 넘긴다. 이름을 그대로 `lw_depth` 로 두어 **본문 코드가 한 글자도 안 바뀐다**:
//     `++lw_depth > 128` 도 `lw_depth--` 도 그대로 서고, 다만 그 대상이 이 프레임의 것이 된다.
//     전역은 태그 경로(`lw_op_*`)가 계속 쓰고, 빠른 경로로 들어갈 때 **그 값을 이어받는다**
//     — 그래야 두 경로를 오가도 깊이가 과소평가되지 않는다(과소평가 = clean panic 대신 segfault).
//   ★★ 세는 규율은 **바뀌지 않는다**: 재귀가 불가능한 op 은 전에도 안 셌고 지금도 안 센다.
// ★★★ **아무도 읽을 수 없는 것은 넘기지 않는다** (2026-08-16, WO-0056 P3).
//   `g_needdepth` 는 이미 *"이 op 에서 재귀 가능한 op 에 닿을 수 있는가"* 의 **도달 폐포**다
//   (위 `cbe_mark_depth` 의 고정점). 거짓이면 그 op 도, 그 op 이 부르는 어떤 op 도 원장을
//   보지 않는다 — 그러면 인자를 뗀다.
//   ★ 건전성: 원장을 보는 op 을 부르는 쪽은 **반드시** 이 판정이 참이다(도달 폐포이므로).
//     즉 "받는 쪽은 원하는데 넘길 것이 없다" 는 경우가 **생길 수 없다**.
//   ★★ 값(실측 A/B, 같은 기계·같은 세션 3회 최선): 균일하게 모두에게 인자를 주면 호출이
//     잦은 프로그램이 값을 치른다 — http **+3.3%**. 뗀 뒤 **−0.2%** 로 돌아온다.
//     (sort 는 +5.0% 그대로다: 그 op 들이 전부 재귀에 닿아 어차피 인자를 받는다.)
//   ★★★ **여기서 한 번 틀렸다.** 처음엔 인자만 떼고 아래 그림자 지역을 안 남겨서, 반환 자리의
//     `lw_depth--` 가 **스레드지역 전역에 닿았다** — json 이 59.4 → 73.0 ms 로 무너졌다.
//     그리고 그 측정을 기계에 부하가 걸린 동안 해서 *"이 아이디어는 값이 없다"* 고 잘못
//     판정했다. **부하 중에 잰 수로 설계를 정하지 마라** — 조용해진 뒤 다시 재니 답이 뒤집혔다.
bool cbe_depparam(proven_size_t i) { return i >= g_optab_n || g_needdepth[i]; }
// ★★★ **작은 op 은 `inline` 이라고 말해 준다** (2026-08-29, WO-0140 — 실측이 골랐다).
//   방출된 빠른 경로는 C 컴파일러의 비용 모형에는 **커 보인다**: 스택 기계 모양이라 짧은 op 도
//   줄 수가 는다. 그래서 gcc 가 인라인을 포기하고, 원소마다 부르는 순회에서 그 값이 크게 나온다
//   — 같은 프로그램에서 op 하나에 `inline` 을 붙이자 **78 → 40 ms** 였다(같은 답 3067).
//   ★ `always_inline` 은 **안 쓴다**: 값은 같고(41 ms) 코드 팽창 위험만 진다. 여기서 하는 것은
//     *"이건 작다"* 고 말해 주는 것뿐이고, 무엇을 실제로 인라인할지는 C 컴파일러가 정한다.
//   ★★ 임계값을 두는 이유: 큰 op 까지 힌트를 주면 컴파일 시간과 코드 크기를 대가로 치른다.
//     이 저장소가 같은 부류(깊이 인자)에서 배운 것이다 — *균일하게 주면 호출이 잦은 프로그램이
//     값을 치른다*. 64 는 **측정 대상이 된 op 들이 들어오는 자리**이고, 넘으면 안 준다.
bool cbe_inline_hint(proven_size_t i) {
    if (i >= g_optab_n || !g_ir_for_inline) return false;
    const low_ir_def_t *d = &g_ir_for_inline->defs[i];
    // ★★ W-20261104-1345 — 입구의 겹침 검사(짝마다 네 낱말 · REQ-0036)는 **몸의 크기가 아니다.** 그것을 세었더니 `mont_mul` · `pmul` ·
    //   `q_pmul` 이 이 문턱을 넘어 `inline` 을 잃었다. 곡선 셈(vm_curve_by 네 폭, 각 3 회)에서 **어느 하나만으로는 안 돌아왔다**: 검사를
    //   지우기만 하면 425–444 ms(지운 자리가 낱말 수로 남아 문턱을 그대로 넘었다), 문턱만 고치면 428–433 ms(풀어 넣은 몸에 검사가 그대로다),
    //   둘 다 하면 368–375 ms(검사 전 364–377 · 검사 427–428). 지운 짝(`CONST 0 · DROP` 두 벌 — C 에는 아무것도 안 남는다)도 남은 짝도 빼고 센다.
    const proven_size_t xq = (proven_size_t)d->nxpairs * 4u;
    return d->lowered && (d->ncode > xq ? d->ncode - xq : 0) <= CBE_INLINE_MAX_CODE;
}
// ★★ RFC-0193 §8-7 (W-20261228-2220) — **루프에서 부르는 액터 처리기는 부르는 자리에 펼친다.** `inline` 이라고 적기만 해서는 gcc 가
//   `class_bytes` 의 `reserve` · `release` 를 안 펼쳤다(코드가 한 바이트도 안 바뀌었다). 규칙은 넷이고 모두 IR 만 본다:
//     ① 첫 인자가 액터의 상태다(처리기) ② 어느 op 의 루프 안에서 부른다 ③ 되부름에 안 닿는다(깊이를 안 세는 op)
//     ④ 부르는 자리 × 몸의 낱말이 CBE_FLAT_MAX_CODE 를 안 넘는다 — 코드가 늘 수 있는 양의 위 끝이다.
//   작은 기계(힙이 없는 타깃)에서는 코드 크기가 먼저라 하지 않는다. 답은 어느 쪽이든 같다.
void cbe_mark_flat(const low_ir_t *ir) {
    proven_size_t n = ir->ndefs < g_optab_n ? ir->ndefs : g_optab_n;
    for (proven_size_t i = 0; i < n; i++) g_flat[i] = 0;
    if (low_ir_target()->no_heap) return;
    for (proven_size_t i = 0; i < n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        proven_size_t loop_to = 0;               // 여기 앞의 낱말은 어느 루프 안이다(뒤로 뛰는 `br` 의 자리)
        if (!d->lowered || d->canon_of) continue;
        for (proven_size_t k = d->ncode; k-- > 0; ) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w == IRW_BR && in->a >= 0 && (proven_size_t)in->a <= k && (!loop_to || (proven_size_t)in->a < loop_to - 1)) loop_to = (proven_size_t)in->a + 1;
            if (in->w != IRW_CALL && in->w != IRW_ASEND) continue;
            proven_size_t c = IR_CALL_IDX(in->a);
            if (c >= n) continue;
            const low_ir_def_t *cd = (const low_ir_def_t *)ir->defs[c].canon_of;
            if (cd) c = (proven_size_t)(cd - ir->defs);
            if (c >= n) continue;
            if (g_flat[c] < 0x3fff) g_flat[c]++;
            if (loop_to && k + 1 >= loop_to) g_flat[c] |= 0x8000u;
        }
    }
    for (proven_size_t i = 0; i < n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        const proven_size_t sites = g_flat[i] & 0x3fffu;
        g_flat[i] = (g_flat[i] & 0x8000u) && cbe_sc_tab[i] && !cbe_depparam(i) && d->nparams && (d->param_struct & 1u) &&
                    (proven_size_t)d->param_sidx[0] < ir->nstructs && ir->structs[d->param_sidx[0]].is_actor_state &&
                    sites * d->ncode <= CBE_FLAT_MAX_CODE;
    }
}
const char *cbe_fn_hint(proven_size_t i) {
    if (i < g_optab_n && g_flat[i]) return "LW_FLAT ";
    return cbe_inline_hint(i) ? "static inline " : "static ";
}
void cbe_put_params(low_out_t *out, unsigned m, bool dep) {
    int n = 0;
    if (m & LWA_AI) { low_puts(out, n++ ? ", const long long *restrict ai" : "const long long *restrict ai"); }
    if (m & LWA_AS) { low_puts(out, n++ ? ", const lw_sl *restrict as" : "const lw_sl *restrict as"); }
    if (m & LWA_AF) { low_puts(out, n++ ? ", const double *restrict af" : "const double *restrict af"); }
    if (m & LWA_AR) { low_puts(out, n++ ? ", unsigned char *const *ar" : "unsigned char *const *ar"); }
    if (m & LWA_AB) { low_puts(out, n++ ? ", long long *restrict ab" : "long long *restrict ab"); }
    if (m & LWA_AO) { low_puts(out, n++ ? ", const lw_r *restrict ao" : "const lw_r *restrict ao"); }
    if (m & LWA_AV) { low_puts(out, n++ ? ", const lw_v *av" : "const lw_v *av"); }
    // ★★★★★ **`rsl` 은 읽기 전용이 아니다** (2026-08-31, WO-0162).
    //   파라미터의 평행 칸은 들어올 때 지역 칸으로 **한 방향 복사**됐고(`memcpy(rlocsl…)`),
    //   되쓰기는 `rsl` 을 읽는다 — 그래서 핸들러가 **자기 상태의 슬라이스 필드에 쓴 것이
    //   호출자에게 안 보였다**(스윕: `len needs a slice` 98 건).
    //   ⇒ `ar` 이 그러하듯 **쓸 수 있게** 한다. 구조체 파라미터는 참조로 오고, 그 참조에는
    //     바이트 자리뿐 아니라 **평행 칸도 딸려 있다**.
    //   ☞ *한 방향 복사는 「같은 것」이 아니라 「그때의 사본」이다.*
    if (m & LWA_RSL) { low_puts(out, n++ ? ", lw_sl *restrict rsl" : "lw_sl *restrict rsl"); }
    if (dep) low_puts(out, n++ ? ", int lw_depth" : "int lw_depth");
    if (!n) low_puts(out, "void");
}
// 호출 자리의 인자 목록 — **이름은 자리마다 다르다**: 호출자 지역은 `ci·cs·cf·car·cab·cao·cav`,
// 파라미터는 `ai·as·af·ar·ab·ao·av`. 한 접두사로 만들려다 `aab` 같은 없는 이름을 냈다(컴파일 실패).
// ⇒ 두 표를 **그대로** 적는다. 규칙을 짜맞추는 것보다 적어 두는 편이 안전하다.


void cbe_put_args(low_out_t *out, unsigned m, bool caller, const char *dep) {   // dep = NULL 이면 안 넘긴다
    static const char *cn[8] = { "ci", "cs", "cf", "car", "cab", "cao", "cav", "crsl" };
    static const char *pn[8] = { "ai", "as", "af", "ar",  "ab",  "ao",  "av", "rsl" };
    static const unsigned bit[8] = { LWA_AI, LWA_AS, LWA_AF, LWA_AR, LWA_AB, LWA_AO, LWA_AV, LWA_RSL };
    int n = 0;
    for (int q = 0; q < 8; q++)
        if (m & bit[q]) low_fpf(out, "{}{}", proven_arg_cstr(n++ ? ", " : ""), proven_arg_cstr(caller ? cn[q] : pn[q]));
    // ★ 깊이는 **자리마다 출처가 다르다**: 빠른 경로 안의 호출은 자기 깊이를 이어 주고,
    //   태그 래퍼는 전역 원장을(이미 자기 몫을 세어 두었다), 바깥 C 진입점은 0 에서 시작한다.
    if (dep) low_fpf(out, "{}{}", proven_arg_cstr(n ? ", " : ""), proven_arg_cstr(dep));
}
void cbe_scalar_body(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out) {
    // ★ W-20261113-0024 — 본문을 proven 메모리 통로에 모은다(전엔 open_memstream · 그 버퍼는 C 의 free 로 돌려줬다).
    low_out_t *m = low_out_mem();
    if (!m) { cbe_scalar_body_raw(ir, d, out); return; }   // 못 잡으면 옛길 — 느릴 뿐 틀리지 않는다
    cbe_scalar_body_raw(ir, d, m);
    if (low_out_failed(m)) { (void)low_out_close(m); cbe_scalar_body_raw(ir, d, out); return; }   // 메모리가 모자랐다 — 옛길
    const char *buf = low_out_mem_cstr(m);   // ★ NUL 을 스스로 붙인다 — proven 0.137 의 u8str 은 붙이지 않는다(RFC-0077)
    const char *mark = strstr(buf, "@@LWFRAME@@\n");
    if (!mark) { low_puts(out, buf); (void)low_out_close(m); return; }
    low_write(out, buf, (size_t)(mark - buf));
    size_t n = d->nlocals ? d->nlocals : 1;
    const char *body = mark + strlen("@@LWFRAME@@\n");
    // ★ RFC-0150 §8-10 — 폭에 맞는 값만 담는다고 보인 지역은 `loc[K]` 를 그 폭의 C 지역 `nlocK_` 로 바꾼다(위 g_fitn).
    char *nbody = NULL; unsigned narrowed[64] = {0}; unsigned nwide = 0;
    {
        const proven_size_t di = (proven_size_t)(d - ir->defs);
        bool any = false;
        for (proven_size_t k = 0; k < d->nlocals && k < 64; k++) {
            if (!d->loc_meta[k]) continue;
            char pat[24]; low_bfmt(pat, sizeof pat, "loc[{}]", PROVEN_ARG((int)((int)k)));
            bool used = false;
            for (const char *p = body; (p = strstr(p, pat)); p += strlen(pat))
                if (p == body || !((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= 'A' && p[-1] <= 'Z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_')) { used = true; break; }
            if (!used) continue;
            if (g_fitn[k] && cbe_loc_writes(body, (int)k) == g_fitn[k]) { narrowed[k] = d->loc_meta[k]; any = true; }
            else if (k >= d->nparams) nwide++;   // 파라미터는 들어올 때 한 번 쓰인다 — 그것은 세지 않는다
        }
        if (di < g_optab_n) g_wide[di] = (unsigned short)nwide;
        if (any) {
            size_t bl = strlen(body), cap = bl + bl / 4 + 64, o = 0;
            nbody = (char *)low_alloc(cap);   // ★ W-20261112-0207 — proven 힙
            for (const char *p = body; nbody && *p; ) {
                if (o + 32 >= cap) { size_t oc_ = cap; cap *= 2; char *t = (char *)low_realloc(nbody, oc_, cap); if (!t) { low_free(nbody); nbody = NULL; break; } nbody = t; }
                if (p[0] == 'l' && p[1] == 'o' && p[2] == 'c' && p[3] == '[' &&
                    (p == body || !((p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= 'A' && p[-1] <= 'Z') || (p[-1] >= '0' && p[-1] <= '9') || p[-1] == '_'))) {
                    char *e; unsigned long k = strtoul(p + 4, &e, 10);
                    if (e != p + 4 && *e == ']' && k < 64 && narrowed[k]) { o += (size_t)low_bfmt(nbody + o, cap - o, "nloc{}_", PROVEN_ARG((unsigned long long)(k)));   /* 전엔 sprintf — 칸은 위에서 32 바이트 남겨 둔다 */ p = e + 1; continue; }
                }
                nbody[o++] = *p++;
            }
            if (nbody) { nbody[o] = 0; body = nbody; }
            else memset(narrowed, 0, sizeof narrowed);
        }
    }
    low_puts(out, "    ");
    for (size_t k = 0; k < 64; k++) if (narrowed[k])
        low_fpf(out, "{}int{}_t nloc{}_ = 0; ", proven_arg_cstr((narrowed[k] & IR_TY_SIGNED) ? "" : "u"), PROVEN_ARG((unsigned)(narrowed[k] & 0xffu)), PROVEN_ARG((size_t)(k)));
    if (cbe_uses(body, "loc["))  low_fpf(out, "long long loc[{}] = {{0}}; ", PROVEN_ARG((size_t)(cbe_span(body, "loc", n))));
    if (cbe_uses(body, "sloc[")) low_fpf(out, "lw_sl sloc[{}] = {{{{0,0}}}}; ", PROVEN_ARG((size_t)(cbe_span(body, "sloc", n))));
    // ★ 2026-10-31 — 틀 안 나열의 바이트 줄과 스택 예산(태그 경로 · VM 과 같은 수 — 부를 때마다 새것, 재귀도 안전)
    // ★★ 2026-10-31 (W-20261031-2053) — 예산은 **틀 안 나열 + 값 구조체 틀 창**(lbuf_size + wbytes)이다. VM(low_vm.c)과 태그 경로가 그렇게 센다.
    //   빠른 경로는 틀 창을 짓지 않지만(레코드는 C 틀의 rbuf 에 산다) 같은 수를 센다 — 그래야 깊은 되부름이 같은 자리에서 멈춘다.
    //   전에는 나열 몫만 셌고(값 구조체만 짓는 op 은 아무것도 안 셌다), 그래서 둘을 다 가진 op 을 태그 경로로 보냈다.
    if (d->lbuf_size && cbe_uses(body, "lw_lb"))
        low_fpf(out, "unsigned char lw_lb[{}] __attribute__((aligned(16))); ", PROVEN_ARG((size_t)((size_t)d->lbuf_size)));
    if (d->lbuf_size || d->wbytes) { cbe_sb_enter(out, d, ""); low_puts(out, "    "); }
    // ★★★★ **레코드 지역은 이제 "어디를 가리키나" 다** (RFC-0039 §9-4 단계 2, 2026-08-03).
    //   구조체 파라미터는 **호출자의 바이트를 그대로 가리킨다** — 복사가 없고, 피호출자가
    //   쓰면 호출자에게 **즉시** 보이므로 되쓰기도 없다. 스스로 만든 레코드만 `rbuf` 에 산다.
    //   ☞ `rloc[q]` 라는 **글자는 그대로**다(포인터 + 오프셋도 `rloc[q] + off`) — 그래서
    //     이 큰 전환이 사용처를 거의 안 건드린다. 바이트로 합쳐 둔 값이 여기서 나온다.
    if (cbe_uses(body, "rloc[")) low_fpf(out, "unsigned char *rloc[{}] = {{0}}; _Alignas(8) unsigned char rbuf[{}][LW_RECB] = {{{{0}}}}; ", PROVEN_ARG((size_t)(cbe_span(body, "rloc", n))), PROVEN_ARG((size_t)(cbe_uses(body, "rbuf[") ? cbe_span(body, "rbuf", n) : 1)));
    // ★ 2a — 빠른 경로가 띄워 메시지를 받는 액터의 번호. op 을 떠날 때(어느 return 이든) «죽었다» 고 적는다 — 남은 메시지가 끝나면 자리가 돌아간다.
    { const proven_size_t di_ = (proven_size_t)(d - ir->defs);
      if (di_ < g_optab_n) for (int k = 0; k < 64; k++) if ((g_kc.faloc[di_] >> k) & 1u)
          low_fpf(out, "int fa{}_ __attribute__((cleanup(lw_fa_cleanup))) = -1; ", PROVEN_ARG((int)(k))); }
    if (cbe_uses(body, "rlocsl[")) low_fpf(out, "lw_sl rlocsl[{}][LW_RECF]; (void)rlocsl; ", PROVEN_ARG((size_t)(cbe_span(body, "rlocsl", n))));
    if (cbe_uses(body, "floc[")) low_fpf(out, "double floc[{}] = {{0}}; ", PROVEN_ARG((size_t)(cbe_span(body, "floc", n))));
    if (cbe_uses(body, "lw_hloc[")) low_fpf(out, "lw_u128 lw_hloc[{}] = {{0}}; ", PROVEN_ARG((size_t)(cbe_span(body, "lw_hloc", n))));   // ★ W-20261105-2304 — 128 비트 지역
    if (cbe_uses(body, "lw_hs[")) low_puts(out, "lw_u128 lw_hs[16]; int lw_hsp = 0; (void)lw_hsp; ");
    if (cbe_uses(body, "wloc[")) low_fpf(out, "lw_r wloc[{}] = {{{{0,0,{{0,0}},{{0}},0}}}}; ", PROVEN_ARG((size_t)(cbe_span(body, "wloc", n))));
    if (cbe_uses(body, "wlocsl[")) low_fpf(out, "lw_sl wlocsl[{}][LW_RECF]; (void)wlocsl; ", PROVEN_ARG((size_t)(cbe_span(body, "wlocsl", n))));
    if (cbe_uses(body, "wssl[")) low_puts(out, "lw_sl wssl[16][LW_RECF]; (void)wssl; ");
    // ★ 벡터 지역도 **본문이 실제로 쓰는 자리까지만**. 다른 지역 배열과 달리 여기는 칸 하나가
    //   **64 바이트**(`lw_v` = 최대 폭 u32×16 공용체)라, 안 쓰는 슬롯 하나가 곧 64 B 다.
    //   ☞ 슬롯 번호는 그대로 둔다(빽빽하게 다시 매기면 방출 자리 전부를 고쳐야 한다) —
    //     **가장 높은 번호 + 1** 까지만 잡는다. 색인이 전부 리터럴이라 본문에서 정확히 읽힌다.
    // ★ RFC-0150 §8-37 (2026-11-18 W-20261118-2346) — 벡터 지역은 **배열이 아니라 이름 붙은 지역 하나씩**(`vloc_3`)이다.
    //   배열(`lw_v vloc[8]`)이면 gcc 가 칸을 레지스터로 풀지 못해 반복마다 스택에 썼다(`simd` 0.51 → 0.39 ms).
    //   번호는 전부 리터럴이라 본문에서 정확히 읽힌다 — 쓰는 번호만 선언한다.
    if (cbe_uses(body, "vloc_")) {
        unsigned char *seen = (unsigned char *)low_zalloc(n ? n : 1, 1);   // 지역 번호는 n 아래다(옛 배열의 크기)
        if (!seen) { low_puts(out, "lw_v vloc_oom_; "); } else {
        for (const char *q = body; (q = strstr(q, "vloc_")); q += 5) {
            if (q != body && ((q[-1] >= 'a' && q[-1] <= 'z') || q[-1] == '_')) continue;
            char *e; unsigned long ix = strtoul(q + 5, &e, 10);
            if (e != q + 5 && ix < n) seen[ix] = 1;
        }
        for (size_t ix = 0; ix < n; ix++)
            if (seen[ix]) low_fpf(out, "lw_v vloc_{} = {{{{0}}}}; ", PROVEN_ARG((size_t)ix));
        low_free(seen); }
    }
    low_puts(out, "\n");
    // ★ 벡터 스택의 칸 수를 여기서 박는다 — **증가만 센 값**이라 상계이고, 넘침은 방출된
    //   검사가 잡는다. 바닥은 2(한 칸짜리 연산도 있다), 천장은 옛 값 16(더 커지지 않는다).
    {
        int vsn = g_vspush < 2 ? 2 : (g_vspush > 16 ? 16 : g_vspush);
        const bool clamped = g_vspush > 16;      // 잘라 냈으면 상계가 아니다 ⇒ 검사를 낸다
        char want[32]; low_bfmt(want, sizeof want, "{}", PROVEN_ARG((int)(vsn)));
        const char *guard = clamped
            ? "    if (LW_UNLIKELY(vsp >= (int)(sizeof vs / sizeof vs[0])))"
              " lw_panic(\"vector stack overflow\");\n"
            : "";
        // ★★★★★ **평행 칸도 쓰는 자리에만 낸다** (2026-08-30, WO-0158 — `check-frames` 가 잡았다).
        //   `rssl[16][16]` 은 **4 KB** 다. 늘 내면 슬라이스 레코드를 안 쓰는 op 의 프레임까지
        //   커진다(실측: `grep.low` 2704 → 8896 B, +229%). RFC-0106 §6 이 예고한 위험이다.
        //   ⇒ 본문이 `rssl[` 를 쓸 때만 16 칸, 아니면 **1 칸**(C 는 0 칸 배열을 안 받는다).
        //   ☞ *기능을 더할 때 드는 값은 그 기능을 **안 쓰는 자리**에서 가장 아프다.*
        const char *rn = strstr(body, "rssl[rsp") || strstr(body, "rssl[%d")
                       || strstr(body, "memcpy(rssl") ? "16" : "1";
        for (const char *q = body; *q; ) {
            const char *hn = strstr(q, "@@VSN@@"), *hg = strstr(q, "@@VSG@@");
            const char *hr = strstr(q, "@@RSSLN@@");
            const char *hit = NULL;
            for (const char *c2 = hn; c2; c2 = NULL) hit = c2;
            if (hg && (!hit || hg < hit)) hit = hg;
            if (hr && (!hit || hr < hit)) hit = hr;
            if (!hit) { low_puts(out, q); break; }
            low_write(out, q, (size_t)(hit - q));
            if (hit == hr) { low_puts(out, rn); q = hit + 9; continue; }
            low_puts(out, hit == hn ? want : guard);
            q = hit + 7;
        }
    }
    low_free(nbody);
    (void)low_out_close(m);   // 메모리 통로와 그 글을 proven 힙에 돌려준다
}

// ★★★★ **앞 바퀴 값 들고 가기** (RFC-0111 §8-22 ⓑ, WO-0200 — 스칼라 치환).
//   `s[k]` 를 쓰고 다음 바퀴에 `s[k-1]` 을 읽는 루프(dp 의 `cur`)에서 GCC 는 그 값을 레지스터로
//   넘기는 predictive commoning 을 **루프 안에 경계 검사가 있으면 서지 않는다**(§8-21 — 손 C 도 같다).
//   ⇒ 방출기가 대신한다: 루프 머리 **앞**(흘러드는 길)에서 `k-1` 을 한 번 검사하고 `s[k-1]` 을
//   미리 읽어 `cc` 에 두고(`cv` = 경계 안인가), 저장 뒤에 `cc = v`. 읽는 자리는 `cv` 면 `cc` 를,
//   아니면 **원래 그대로** 검사하고 읽는다 — 그러면 첫 바퀴에서 원래와 같은 자리에서 패닉한다.
//   ☞ **의미는 그대로다**: 검사는 없어지지 않았고(첫 바퀴의 `k-1` 은 머리 앞에서, 뒤 바퀴의 `k-1` 은
//     바로 앞 바퀴의 저장이 이미 검사했다), 루프 안의 메모리 쓰기는 그 저장 하나뿐이다.
//   ☞ 모양은 **정확히 이것만** 받는다(넓히지 않는다 — 좁아야 안전 논증이 읽힌다):
//     L = `load s; load k; const 1; sub; index` · S = `load s; load k; load v; index.store` ·
//     I = `load k; const 1; add; store k`(S 뒤) · 가장 안쪽 루프 · 머리로 오는 길은 흘러듦과 뒤 간선뿐 ·
//     L 이 S 앞 · 몸 안 가지는 빠져나가거나 S 앞으로 · 허용 낱말(호출 없음) · `s` 를 다시 안 씀.
//   손으로 입혀 잰 값(2026-09-11, arch-dev): dp ×2.20 → **×1.79**(소스 탐침 `left` ×1.80 과 같다).
//   처음 입힌 모양(`cv` 를 0 에서 시작해 저장 뒤 1)은 ×2.08 에 그쳤다 — 바퀴마다 바뀌는 깃발이면
//   GCC 가 사슬을 못 편다. 머리 앞에서 정한 깃발은 루프 안에서 **안 바뀐다**.
typedef struct { int h, L, S, s, k, esz; bool on; } cbe_carry_t;
#define CBE_NCARRY 8
bool g_no_carry;
// ★ 기계 암호 명령의 **범위**는 빌드가 정한다(RFC-0119 §9-3): 0 소프트만 · 1 기계 명령만 · 2 둘 담고 시작할 때 한 번 고른다.
int g_hw_clmul;
void low_cbe_set_hw_clmul(int v) { g_hw_clmul = v; }
int g_hw_aes;
void low_cbe_set_hw_aes(int v) { g_hw_aes = v; }
int g_hw_simd;
void low_cbe_set_hw_simd(int v) { g_hw_simd = v; }
int g_hw_avx2;
void low_cbe_set_hw_avx2(int v) { g_hw_avx2 = v; }
int g_hw_asm;
void low_cbe_set_hw_asm(int v) { g_hw_asm = v; }
int g_hw_vaes;
void low_cbe_set_hw_vaes(int v) { g_hw_vaes = v; }   /* ★ X-0055 — `--hw vaes` 로만 켠다(auto 에 안 든다) */
/* g_kc.conc_t0 — --conc-t0: 호스트에서도 T0 런타임 (WO-0206) · 선언은 위(2a 가 먼저 읽는다) */
void low_cbe_set_no_carry(bool v) { g_no_carry = v; }
void low_cbe_set_conc_t0(bool v) { g_kc.conc_t0 = v; }
static bool cbe_ld_is(const low_ir_ins_t *c, int slot) { return c->w == IRW_LOAD && c->a == slot; }
static bool cbe_is_target(const low_ir_def_t *d, int lo, int hi) {   // [lo,hi] 안을 가리키는 가지가 있나
    for (proven_size_t q = 0; q < d->ncode; q++)
        if ((d->code[q].w == IRW_BR || d->code[q].w == IRW_BRZ) && d->code[q].a >= lo && d->code[q].a <= hi) return true;
    return false;
}
static int cbe_carry_scan(const low_ir_def_t *d, const kind_t *lk, cbe_carry_t *cy) {
    const int n = (int)d->ncode; const low_ir_ins_t *c = d->code;
    if (g_no_carry || d->ncode > 4096) return 0;
    for (int q = 0; q < n; q++) if (c[q].w == IRW_SWITCH) return 0;   // 표 점프는 과녁을 셀 수 없다
    int ncy = 0;
    for (int B = 0; B < n && ncy < CBE_NCARRY; B++) {
        if (c[B].w != IRW_BR || c[B].a < 1 || c[B].a >= B) continue;
        const int h = (int)c[B].a;
        if (c[h-1].w == IRW_BR || c[h-1].w == IRW_RET) continue;       // 흘러들어오지 않는다
        bool bad = false; int S = -1, I = -1, L = -1;
        for (int q = 0; q < n && !bad; q++) {
            const bool jmp = c[q].w == IRW_BR || c[q].w == IRW_BRZ;
            if (jmp && c[q].a == h && q != B) bad = true;                // 머리로 오는 둘째 길(`continue` 등)
            if (jmp && (q < h || q > B) && c[q].a > h && c[q].a <= B) bad = true;   // 몸 가운데로 들어오는 길
            if (q < h || q > B) continue;
            switch (c[q].w) {
                case IRW_CONST: case IRW_LOAD: case IRW_STORE: case IRW_DROP:
                case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_NEG:
                case IRW_AND: case IRW_OR: case IRW_NOT:
                case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
                case IRW_RET: case IRW_LEN: case IRW_INDEX: break;
                case IRW_CAST: break;   // RFC-0149 — 첨자(`usize`)를 값과 셈하려면 `cast` 가 낀다. 값 하나를 값 하나로 바꿀 뿐 메모리는 건드리지 않는다
                case IRW_BR: case IRW_BRZ:
                    if (q != B && c[q].a >= h && c[q].a <= q) bad = true;    // 안쪽 루프 — 가장 안쪽만
                    break;
                case IRW_ISTORE: if (S >= 0) bad = true; S = q; break;       // 메모리 쓰기는 하나뿐
                default: bad = true;                                        // 호출 · 맞바꿈 · 자르기 …
            }
        }
        if (bad || S < h + 3) continue;
        if (!(c[S-3].w == IRW_LOAD && c[S-2].w == IRW_LOAD && c[S-1].w == IRW_LOAD)) continue;
        const int s = (int)c[S-3].a, k = (int)c[S-2].a, v = (int)c[S-1].a;
        if (s < 0 || s >= 32 || k < 0 || k >= 32 || v < 0 || v >= 32 || s == k) continue;
        if (lk[s] != K_SL || lk[k] != K_INT || lk[v] != K_INT) continue;
        if (cbe_is_target(d, S - 2, S)) continue;
        for (int q = h; q <= B && !bad; q++) {
            if (c[q].w != IRW_STORE) continue;
            if (c[q].a == s) bad = true;                                    // 슬라이스를 루프에서 다시 쓴다
            else if (c[q].a == k) {
                if (I >= 0 || q < S + 4 || !cbe_ld_is(&c[q-3], k) || c[q-2].w != IRW_CONST ||
                    c[q-2].a != 1 || c[q-1].w != IRW_ADD) bad = true;       // 한 바퀴에 정확히 +1, S 뒤
                I = q;
            }
        }
        if (bad || I < 0 || cbe_is_target(d, I - 2, I)) continue;
        for (int q = h; q < B && !bad; q++)                                 // S 는 매 바퀴 돈다
            if ((c[q].w == IRW_BR || c[q].w == IRW_BRZ) && c[q].a >= h && c[q].a <= B &&
                (q >= S - 3 || c[q].a > S - 3)) bad = true;
        if (bad) continue;
        for (int q = h + 4; q < S - 3 && L < 0; q++)
            if (c[q].w == IRW_INDEX && cbe_ld_is(&c[q-4], s) && cbe_ld_is(&c[q-3], k) &&
                c[q-2].w == IRW_CONST && c[q-2].a == 1 && c[q-1].w == IRW_SUB && !cbe_is_target(d, q - 3, q)) L = q;
        if (L < 0) continue;
        cy[ncy++] = (cbe_carry_t){ h, L, S, s, k, 0, false };
    }
    return ncy;
}

// ★ RFC-0171 — `parallel do` 나눔의 상태(정의는 cbe_emit_par 곁)

int g_pd_n, g_pd_j, g_pd_id, g_pd_cur;
proven_size_t g_pd_close;
proven_i64 g_pd_slot[64];
#ifdef LOW_KIND_CHECK
// ★ B1-3 · B1-4 (W-20261209-1058) — 검사 판만. 명령 앞의 스택(g_kc.snap)을 자료의 꼴로 바꿨다 되돌려도 같은가(`kind-shape:`),
//   그리고 어느 낱말을 지났나(`kind-seen:` — scripts/check-kind-trace.py 가 모아 낱말마다의 덮음을 본다).
//   ☞ B1-3 에서는 방출기 제 `ks` 와도 칸마다 맞댔다 — B1-4 에서 방출기가 제 `ks` 를 나르지 않게 되어 그 맞댐은 뜻을 잃었다.
static void cbe_kind_check(const low_ir_def_t *d, proven_size_t j) {
    const kstack_t *s = &g_kc.snap[j];
    kstack_t r = *s; int q;
    for (int i = 0; i < s->n; i++) { low_kind_slot sl; low_kind_slot_from(&sl, s, i); low_kind_slot_to(&r, i, &sl); }
    if (low_kind_cmp(s, &r, &q))
        low_fpf(low_stderr(), "kind-shape: {} j={} slot={} kind={}\n", low_sv((const char *)d->name.ptr, (int)d->name.size),
                PROVEN_ARG((size_t)j), PROVEN_ARG(q), PROVEN_ARG((int)s->k[q]));
    low_fpf(low_stderr(), "kind-seen: {} w={}\n", PROVEN_ARG((size_t)j), proven_arg_cstr(low_irw_name((low_irw_t)d->code[j].w)));
}
#endif
static void cbe_scalar_body_raw(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out) {
    g_vspush = 0;                     // ★ 이 함수가 벡터를 몇 번 밀어 넣는지 센다
    g_pd_n = 0; g_pd_j = 0; g_pd_id = 0; g_pd_cur = 0;   // ★ RFC-0171
    memset(g_fitn, 0, sizeof g_fitn);
    proven_size_t idx_at = (proven_size_t)-1; unsigned idx_m = 0;   // ★ §8-10 — 마지막으로 정수 칸을 읽은 자리와 그 칸의 폭
    kstack_t *at = cbe_at_ensure(0, d->ncode);
    if (!at || !cbe_lbuf_ensure(d->nlocals)) { low_puts(out, "    lw_panic(\"compiler out of memory\");\n"); return; }
    kind_t *lk = g_kc.lb.lk, *slot = g_kc.lb.slot;
    for (proven_size_t i = 0; i < d->ncode; i++) at[i].set = false;
    for (proven_size_t i = 0; i < g_kc.lb.cap; i++) slot[i] = K_NONE;
    cbe_local_kinds(d, lk, g_kc.lb.cap);
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++) slot[q] = lk[q];
    kind_t rk_ = K_NONE; kx_t *lez = g_kc.lb.lez; unsigned char *rmap = g_kc.lb.rmap, *lln = g_kc.lb.lln, *lfl = g_kc.lb.lfl;
    for (proven_size_t q = 0; q < g_kc.lb.cap; q++) { rmap[q] = 0xff; lez[q] = 0; lln[q] = 0; lfl[q] = 0; }
    cbe_nodeview_seed(ir, d, lk, lez, lfl, g_kc.lb.cap);   // ★ 2026-11-02 — 마디의 뷰 매개변수(kind_ok 와 같다)
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++) slot[q] = lk[q];
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++)   // ★ 2026-11-01 — option(슬라이스) 파라미터의 원소 폭(vn — 1 이면 0)
        if (((d->param_opt >> q) & 1u) && d->param_optsl[q] > 1) lln[q] = d->param_optsl[q];
    for (proven_size_t q = 0; q < d->nparams && q < g_kc.lb.cap; q++) {
        // ★★★ 슬라이스 파라미터는 **바이트로 반입**된다(lez=1) — kind_ok 와 **같은 규약**이어야
        //   한다. 원소 폭으로 두면 본문의 view_array 가 이 pre-pass 에서 **실패**하고(ve≠1),
        //   그러면 그 뒤 지역(벡터·타입 슬라이스)의 종류가 안 채워져 **정수로 로드**된다
        //   (pass_vec 이 벡터를 정수로 넘겨 쓰레기를 읽었다 — 차분 스윕이 놓친 자리).
        if ((d->param_slice >> q) & 1u) {
            lez[q] = g_kc.no_elemsl ? 1 : d->param_selem[q] ? 0 : (unsigned char)cbe_pslice_w(d, q);   // ★ 단계 1 — kind_ok 와 같은 규약
            if (!d->param_selem[q] && d->param_ebits[q] > 100 && d->param_ebits[q] < 164) lfl[q] = 2;   // ★ kind_ok 와 같은 부호 표식
            if (!d->param_selem[q] && ((d->param_sflt >> q) & 1u)) lfl[q] = CBE_FL_FLT;   // ★ kind_ok 와 같은 부동 표식(2026-11-01)
            if (!d->param_selem[q] && d->param_rowb[q] && !g_kc.no_elemsl) { lez[q] = d->param_rowe[q]; lln[q] = d->param_rowb[q]; lfl[q] = (unsigned char)(d->param_rowfl[q] | (d->param_rowsub[q] << 2)); }   // ★ 줄의 나열
        }
        else if ((d->param_vec >> q) & 1u) {   // ★ 벡터 파라미터 — 원소 폭·레인 수
            lez[q] = d->param_ebits[q]; lln[q] = d->param_vlanes[q];
            lfl[q] = ((d->param_vflt >> q) & 1u) ? CBE_FL_FLT : ((d->param_vsgn >> q) & 1u) ? CBE_FL_SGN : 0;   // ★ 2026-11-01 — 레인의 부동 · 부호
        }
    }
    // ★★ 2026-10-31 (W-20261031-2053) — 반환 표식을 **비우고** 돌린다(cbe_kind_ok 와 같게). 전에는 앞서 잰 다른 op 의 값(`g_kc.ret_optrec`)이
    //   남아 있어서, 그 값을 보는 규칙(슬라이스 option · 겹 option 의 `return error …` 맞추기)이 여기서만 다르게 갈렸고, 그러면 추적이
    //   중간에 멈춘 채(답을 버렸다) 지역 종류표가 반만 찬 C 가 나갔다 — `lib/pem.low` 의 `unwrap` 이 겹 option 지역을 수로 읽었다
    //   (네이티브 «is_ok needs a result», VM 은 멀쩡했다). 판정 때 통과한 op 이 여기서 멈추면 처리기의 결함이다 — 그렇게 말한다.
    g_kc.ret_optrec = 0; g_kc.ret_optnode = 0; g_kc.ret_veset = false; g_kc.ret_ve = 1; g_kc.ret_fl = 0; g_kc.ret_rb = 0;
    // ★ B1-4 (W-20261209-1058) — 종류 실행이 명령마다의 스택을 남기고(g_kc.snap), 아래 방출은 명령마다 그것을 읽는다.
    const bool kc_ok_ = low_kind_snap_ensure(d->ncode);
    g_kc.snap_on = kc_ok_;
    const bool kr_ok_ = cbe_kind_run(ir, d, NULL, at, lk, slot, &rk_, rmap, lez, lln, lfl);
    g_kc.snap_on = false;
    if (!kr_ok_)   // lk/slot/rmap/lez 를 채운다
        low_fpf(low_stderr(), "lowentc: internal: the fast path's kind trace stopped while emitting `{}` (it passed when the op was judged){}{}\n",
                low_sv((const char *)d->name.ptr, (int)d->name.size), proven_arg_cstr(g_kc.sub[0] ? " — " : ""), proven_arg_cstr(g_kc.sub));
    cbe_carry_t cy[CBE_NCARRY];
    const int ncy = cbe_carry_scan(d, lk, cy);   // ★ §8-22 ⓑ — 앞 바퀴 값을 들고 갈 루프

    // ★ 분기 목표 표도 **명령 수만큼** 잡는다(X-0028) — 4096 은 판단이 아니라 배열 크기였다.
    bool *target = (bool *)low_zalloc(d->ncode + 1, sizeof *target);   // ★ W-20261112-0207 — proven 힙
    if (!target) { low_puts(out, "    lw_panic(\"compiler out of memory\");\n"); return; }
    for (proven_size_t j = 0; j < d->ncode; j++)
        if (d->code[j].w == IRW_BR || d->code[j].w == IRW_BRZ)
            if (d->code[j].a >= 0 && (proven_size_t)d->code[j].a < d->ncode) target[d->code[j].a] = true;

    // ★ 프레임 선언은 **본문을 보고** 정한다 — 아래 감싸개가 이 표식을 바꿔 넣는다.
    //   여기서 종류를 미리 추론하면 그 추론이 **두 벌**이 되고, 두 벌은 갈린다(교훈 7).
    low_puts(out, "@@LWFRAME@@\n");
    // ★ encode 자리마다 **프레임 버퍼** 하나. 태그 경로의 **8칸 풀**이 여기서 사라진다.
    {
        int nenc = 0;
        for (proven_size_t j = 0; j < d->ncode; j++) if (d->code[j].w == IRW_ENCODE) nenc++;
        // ★★★ **버퍼는 반환보다 오래 살아야 한다.** 처음엔 프레임에 뒀고, 그러자 `encode` 가
        //   돌려준 슬라이스가 **반환과 함께 늘어졌다**(쓰레기 바이트). 태그 경로가 풀을 쓴
        //   이유가 정확히 그것이다. ⇒ **스레드 지역 정적** 버퍼. 스레드마다 자기 것을 갖는다
        //   (전역이면 `parallel` 워커들이 서로의 버퍼를 밟는다 — DRF 를 지킨다).
        if (nenc) low_fpf(out, "    static _Thread_local unsigned char encb[{}][64];"
                               " (void)encb;\n", PROVEN_ARG((int)(nenc)));
    }
    // ★ 스택 지역만 배열을 받는다 — 전부 주면 프레임이 32KB 가 된다(재귀에서 치명적).
    int *smap = g_kc.lb.smap; int nstk = 0;
    for (proven_size_t q = 0; q < g_kc.lb.cap; q++) smap[q] = -1;
    for (proven_size_t q = 0; q < d->nlocals && q < g_kc.lb.cap; q++)
        if (lk[q] == K_STK) smap[q] = nstk++;
    if (nstk) {
        low_fpf(out, "    long long sstk[{}][{}]; int sn[{}] = {{0}}; (void)sstk;\n",
                PROVEN_ARG((int)(nstk)), PROVEN_ARG((int)(K_STK_CAP)), PROVEN_ARG((int)(nstk)));
        // ★ 스택별 선언 capacity(SNEW 가 담고 SPUSH 가 본다). 기본은 상한(안전).
        low_fpf(out, "    long long scap[{}]; for (int q_ = 0; q_ < {}; q_++) scap[q_] = {}; (void)scap;\n",
                PROVEN_ARG((int)(nstk)), PROVEN_ARG((int)(nstk)), PROVEN_ARG((int)(K_STK_CAP)));
    }
    { proven_size_t ni = 0, ns = 0, nf2 = 0, nr = 0, nb2 = 0, nao2 = 0, nav2 = 0;
      for (proven_size_t q = 0; q < d->nparams; q++) {
          if ((d->param_slice >> q) & 1u) low_fpf(out, "    sloc[{}] = as[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)ns++)));
          else if ((d->param_struct >> q) & 1u) {
              // ★★★ 구조체 파라미터는 **참조**로 온다(`ar`) — 액터 핸들러가 인스턴스의 필드를
              //   올리면 그 쓰기가 **호출자에게 보여야** 하기 때문이다.
              // ★ 파라미터의 슬라이스 칸을 **지역 칸으로 옮긴다**(RFC-0106 단계 3).
              //   그러면 `field` 읽기는 파라미터든 지역이든 **한 자리**만 본다.
              if (cbe_pnode(ir, d, q) >= 0)   // ★ 2026-11-02 — 마디의 뷰: 바이트를 가리키는 주소 하나(지역은 슬라이스 칸에 산다)
                  low_fpf(out, "    sloc[{}].p = ar[{}]; sloc[{}].n = {};\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nr++)), PROVEN_ARG((size_t)((size_t)q)),
                          PROVEN_ARG((unsigned)((unsigned)ir->structs[cbe_pnode(ir, d, q)].total)));
              else if (cbe_struct_has_sl(ir, (int)d->param_sidx[q]))
                  low_fpf(out, "    rloc[{}] = ar[{}]; memcpy(rlocsl[{}], &rsl[{} * LW_RECF], sizeof rlocsl[0]);\n",
                          PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nr++)), PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)q)));
              else low_fpf(out, "    rloc[{}] = ar[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nr++)));
          }
          else if ((d->param_opt >> q) & 1u) low_fpf(out, "    wloc[{}] = ao[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nao2++)));  // ★ option·result 파라미터
          else if ((d->param_vec >> q) & 1u) low_fpf(out, "    vloc_{} = av[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nav2++)));  // ★ 벡터 파라미터
          else if ((d->param_flt >> q) & 1u) low_fpf(out, "    floc[{}] = af[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nf2++)));
          else if ((d->param_bset >> q) & 1u) {
              // ★★★ 비트셋 파라미터는 **참조**로 온다 — BFS 의 `visited` 집합처럼,
              //   피호출자가 세운 비트가 **호출자에게 보여야** 하기 때문이다.
              low_fpf(out, "    loc[{}] = ab[{}];\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)nb2++)));
          }
          else if ((d->param_w128 >> q) & 1u) {   // ★ W-20261105-2304 — 128 비트 입력은 정수 칸 둘(아래 · 위)로 온다
              low_fpf(out, "    lw_hloc[{}] = LW_WOF(ai[{}], ai[{}]);\n", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)ni)), PROVEN_ARG((size_t)((size_t)ni + 1))); ni += 2; }
          else                            low_fpf(out, "    loc[{}] = ai[{}];\n",  PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)ni++)));
      } }
    if (g_cur_di >= g_optab_n || g_needdepth[g_cur_di])
        low_puts(out, "    if (LW_UNLIKELY(++lw_depth > 128)) lw_panic(\"call depth limit exceeded\");\n");
    else
        // ★ 재귀가 불가능한 op — **세지 않는다**(전에도 그랬다). 이제 원장이 파라미터라
        // ★ **가릴 것은 반드시 가린다.** 반환 자리들은 여전히 `lw_depth--` 를 낸다:
        //   인자를 받았으면 그 파라미터가 줄고(죽은 감소 — 컴파일러가 지운다), 인자를 안
        //   받았으면 **가릴 지역이 없으면 스레드지역 전역에 닿는다**. 실측으로 그 구멍이
        //   json 을 59.4 → 73.0 ms 로 무너뜨렸다 — 세지도 않는 함수가 반환마다 TLS 에 썼다.
        //   표현은 하나, 비용은 0 이려면 **두 경우 다** 지역이 있어야 한다.
        low_puts(out, cbe_depparam(g_cur_di) ? "    (void)lw_depth;\n"
                                      : "    int lw_depth = 0; (void)lw_depth;\n");
    for (int q = 0; q < ncy; q++)
        low_fpf(out, "    long long lw_cv{} = 0, lw_cc{} = 0; (void)lw_cv{}; (void)lw_cc{};\n", PROVEN_ARG((int)(q)), PROVEN_ARG((int)(q)), PROVEN_ARG((int)(q)), PROVEN_ARG((int)(q)));
    low_puts(out, /* ★★★★ **구조체 스택도 "어디를 가리키나" 다** (RFC-0039 §9-4, 2026-08-03).
 *   지역을 그렇게 바꾼 뒤에도 스택은 저장이라, 필드 하나 읽으려고 `memcpy(rs[rsp++], rloc[0], 8)`
 *   로 **복사했다가 다시 읽었다** — 그 복사가 세 라이브러리 op 마다 `memcpy` 호출로 남았다
 *   (`post` 78 B · `take` 80 B · `pending` 92 B — 필드 하나 만지는 op 치고 터무니없다).
 *   ⇒ 지역에서 밀 때는 **가리키기만** 한다. 스스로 만든 것만 뒷집(`rsb`)에 산다. */
"    long long st[64]; lw_sl ss[16]; unsigned char *rs[16]; _Alignas(8) unsigned char rsb[16][LW_RECB];\n"
        /* ★★★★★ RFC-0106 단계 3 — 레코드의 **슬라이스 필드**는 바이트 버퍼가 아니라
           이 평행 칸에 산다. 스택 자리마다 하나(`rssl`), 지역마다 하나(`rlocsl`). */
        "    lw_sl rssl[@@RSSLN@@][LW_RECF]; (void)rssl;\n"
"    lw_r ws[16]; double fs[64];\n"
          // ★ 자리표 — 본문을 다 내고 나서야 몇 칸이 필요한지 안다(위 g_vspush 주석).
          "    lw_v vs[@@VSN@@];\n"
          "    int sp = 0, ssp = 0, rsp = 0, wsp = 0, fsp = 0, vsp = 0;\n"
          "    (void)vs; (void)vsp;\n"
          "    (void)st; (void)ss; (void)rs; (void)rsb; (void)ws; (void)fs;\n"
          "    (void)sp; (void)ssp; (void)rsp; (void)wsp; (void)fsp;\n");

    // 종류를 다시 돌리며 방출한다 — 어느 스택에서 꺼낼지는 시뮬레이터가 안다.
    kstack_t ks = { {0},{0},{0},{0},{0}, 0, true };
    int encn = 0;
    // ★ B1-4 (W-20261209-1058) — 명령 앞의 종류도, 그 명령에 닿는지도 종류 실행의 자료(g_kc.snap · snap_live)가 말한다.
    //   전에는 방출기가 제 `ks` 를 앞으로 나르고 분기 목표마다 따로 맡겼다(종류 추론의 두 번째 벌). 자료가 없으면 낼 수 없다:
    //   자리를 못 잡았으면 메모리 부족, 종류 실행이 도중에 멈췄으면(위에서 내부 오류를 찍었다) 이 본문은 패닉으로 낸다.
    //   ☞ 2026-12-09 실측: 코퍼스 573 단위 × 6 모드에서 «멈췄다» 는 0 번이다.
    if (kc_ok_ && kr_ok_) low_kind_dump_def(ir, d, lk, lez, lln, lfl, g_kc.lb.cap);   // ★ B1-6 — `--emit-kinds` 일 때만 쓴다(op 마다 한 번)
    if (!kc_ok_ || !kr_ok_) {
        low_free(target);
        low_puts(out, kc_ok_ ? "    lw_panic(\"compiler internal: the kind trace stopped\");\n" : "    lw_panic(\"compiler out of memory\");\n");
        return;
    }

    proven_u32 lastln_ = 0; proven_u16 lastfid_ = 0;
    for (proven_size_t j = 0; j < d->ncode; j++) {
        const low_ir_ins_t *in = &d->code[j];
        cbe_line(out, ir, in, &lastln_, &lastfid_);
        // ★★★ **도달 불가 코드는 찍지 않는다.** 시뮬레이터는 건너뛰는데 방출기는 계속 찍었고,
        //   그러자 종류 스택이 **음수**로 내려가 쓰레기 종류가 구조체 배열을 **벗어난 인덱스**로
        //   쓰였다 — **컴파일러가 조용히 죽었다**(json.low). 두 층이 **같은 규칙**을 봐야 한다.
        if (!g_kc.snap_live[j]) continue;   // 종류 실행이 닿지 않은 명령(RET · BR 뒤의 죽은 글)은 찍지 않는다
        ks = g_kc.snap[j];
#ifdef LOW_KIND_CHECK
        cbe_kind_check(d, j);   // ★ B1-3 — 꼴로 바꿨다 되돌려도 같은가 · 어느 낱말을 지났나
        { const char *ku_ = getenv("LOW_KIND_USE");   // 검사 판만: X = 자료를 일부러 틀리게(음성 대조 — 방출이 바뀌어야 한다)
          if (ku_ && ku_[0] == 'X' && ks.n > 0 && ks.k[ks.n-1] == K_INT) ks.k[ks.n-1] = K_FLT; }
#endif
        // ★ §8-22 ⓑ — 머리 **앞**(흘러드는 길에서만 지난다): `k-1` 을 한 번 검사하고 `s[k-1]` 을 미리 읽는다.
        for (int q = 0; q < ncy; q++) if ((int)j == cy[q].h) {
            const int ez = lez[cy[q].s] <= 0 ? 1 : lez[cy[q].s];
            cy[q].on = lfl[cy[q].s] == 0 && (ez == 1 || ez == 2 || ez == 4 || ez == 8);
            if (!cy[q].on) continue;
            cy[q].esz = ez;
            low_fpf(out, "    {{ unsigned long long u_ = (unsigned long long)loc[{}] - 1ull; lw_sl s_ = sloc[{}];\n"
                         "      lw_cv{} = u_ < (unsigned long long)s_.n;\n", PROVEN_ARG((int)(cy[q].k)), PROVEN_ARG((int)(cy[q].s)), PROVEN_ARG((int)(q)));
            if (ez == 1) low_fpf(out, "      lw_cc{} = lw_cv{} ? (long long)s_.p[u_] : 0; }}\n", PROVEN_ARG((int)(q)), PROVEN_ARG((int)(q)));
            else low_fpf(out, "      lw_cc{} = lw_cv{} ? (long long)lw_ld_le(s_.p + (size_t)u_ * {}, {}) : 0; }}\n",
                         PROVEN_ARG((int)(q)), PROVEN_ARG((int)(q)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
        }
        if (target[j]) low_fpf(out, "L{}:\n", PROVEN_ARG((size_t)((size_t)j)));
        cbe_at(out, ir, d, in, true);
        { const int w128_ = cbe_w128_step(&ks, in, out);   // ★ W-20261105-2304 — 128 비트 낱말(종류 실행과 같은 함수)
          if (w128_ == 1) continue;
          if (w128_ == 0) { low_puts(out, "    lw_panic(\"fast path: a 128-bit word the kind run did not accept\");\n"); continue; } }
        switch (in->w) {
            case IRW_CONST: low_fpf(out, "    st[sp++] = {}ll;\n", PROVEN_ARG((long long)((long long)in->a))); break;
            case IRW_LOAD:
                // ★★ 2026-11-02 (W-20261102-0024) — 종류 실행처럼 **모든** 갈래가 지역의 표식을 먼저 읽는다(갈래가 고쳐 쓸 수는 있다).
                //   정수 · 가림막 갈래가 이것을 안 해서 가림막의 레인 수가 그 칸의 옛 값이었다(`store` 뒤 `lane_all` 이 늘 참).
                if (lk[in->a] == K_SL || lk[in->a] == K_ROWS || lk[in->a] == K_AREF || lk[in->a] >= K_VIEW) {
                    low_fpf(out, "    ss[ssp++] = sloc[{}];\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                else if (lk[in->a] == K_FLT) {
                    low_fpf(out, "    fs[fsp++] = floc[{}];\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                else if (lk[in->a] == K_W128) {   // ★ W-20261105-2304
                    low_fpf(out, "    lw_hs[lw_hsp++] = lw_hloc[{}];\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                else if (lk[in->a] == K_REF) {
                    low_puts(out, "    /* ref local: a name — nothing to load */\n");
                }
                else if (lk[in->a] == K_VEC) {
                    // ★ 벡터도 **지역에 담긴다**(`var va be vec u32 4 load …`).
                    //   이 자리가 없어서 벡터가 **정수 스택**에서 꺼내졌다 — 조용히 틀린 레인.
                    // ★★★ **값의 실제 폭만 나른다** (RFC-0040 §9-4, 2026-08-02 실측).
                    //   칸은 가장 넓은 벡터에 맞춰 64바이트다. 통째로 대입하면 `vec u32 4`
                    //   (16바이트) 하나를 옮기는 데 **64바이트를 복사한다** — 네 배 대역이고,
                    //   그 크기 때문에 컴파일러가 레지스터에 얹지 못하고 스택으로 돌린다.
                    //   레인 수·폭은 컴파일 시각에 알려져 있으니 그만큼만 옮긴다.
                    g_vspush++;
                    low_puts(out, "@@VSG@@");
                    low_fpf(out, "    vs[vsp++] = vloc_{};\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                else if (lk[in->a] == K_OPT || lk[in->a] == K_OPTSL || lk[in->a] == K_OPT2) {
                    // ★ option·result 도 **지역에 담긴다** — `var r be result u8 e g n .`
                    //   이 자리가 없어서 감싼 값이 **정수 스택**에서 꺼내졌다(스택 붕괴).
                    if (cbe_optrec_sl(ir, lk[in->a], lez[in->a], lfl[in->a]))
                        low_fpf(out, "    memcpy(wssl[wsp], wlocsl[{}], sizeof wssl[0]); ws[wsp++] = wloc[{}];\n", PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)));
                    else
                    { char f_[40]; low_bfmt(f_, sizeof f_, "wloc[{}]", PROVEN_ARG((long long)in->a));
                      low_puts(out, "    "); cbe_put_opt_copy(out, ir, "ws[wsp]", f_, lk[in->a], lez[in->a], lfl[in->a]); low_puts(out, " wsp++;\n"); }
                }
                else if (lk[in->a] >= K_REC) {
                    // ★ 그 타입의 **실제 크기**만 옮긴다 — 칸이 64 라고 64 를 나를 이유가 없다.
                    if (cbe_struct_has_sl(ir, lk[in->a] - K_REC))
                        low_fpf(out, "    memcpy(rssl[rsp], rlocsl[{}], sizeof rssl[0]); rs[rsp++] = rloc[{}];\n",
                                PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)));
                    else low_fpf(out, "    rs[rsp++] = rloc[{}];\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                else if (lk[in->a] == K_STK) {
                    // ★ 스택은 **집이 곧 그 자신**이다 — 실을 값이 없다. 자리만 민다.
                    low_puts(out, "    st[sp++] = 0;\n");
                }
                else {
                    // ★ 정수와 **비트셋**은 같은 곳(`loc`)에 산다 — 그러나 **종류는 다르다.**
                    //   여기서 K_INT 로 밀어 넣었더니 `add b k`(비트 세우기)가 **정수 덧셈**이 됐다.
                    //   (그리고 그것을 **비트셋 픽스처를 만들자마자** 잡았다 — 교훈 6.)
                    low_fpf(out, "    st[sp++] = loc[{}];\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                break;
            case IRW_STORE: {
                kind_t kk = ks.k[--ks.n];
                if (kk == K_INT && in->a >= 0 && in->a < 64 && ((d->loc_w128 >> in->a) & 1u)) {   // ★ W-20261105-2304 — 종류 실행과 짝
                    low_puts(out, "    lw_hs[lw_hsp++] = (lw_u128)(unsigned long long)st[--sp];\n"); kk = K_W128; }
                // ★★★ **지역이 원소폭을 기억해야 한다.** 이 방출기는 여태 `lez` 를 파라미터에만
                //   채웠다 — 그래서 `let b be slice u16 u"AB" .` 처럼 **타입 있는 슬라이스를
                //   지역에 담았다가 다시 꺼내면** 폭이 1 로 되돌아가고 `index` 가 바이트를 읽었다.
                //   (실측: VM 42 · 네이티브 94 — 같은 결함 부류가 이 저장소에 이미 있었다.)
                //   ☞ 시뮬레이터(`cbe_kind_run`)는 이 규약을 이미 지키고 있었다. **두 반쪽이
                //     같은 것을 다르게 알고 있었고**, 방출기 쪽이 덜 알았다.
                if (kk == K_SL || kk == K_ROWS || kk == K_VEC || kk == K_MASK || kk >= K_VIEW || kk == K_OPT || kk == K_OPTSL || kk == K_AREF) {
                    lez[in->a] = ks.ve[ks.n]; lln[in->a] = ks.vn[ks.n]; lfl[in->a] = ks.fl[ks.n];
                }
                if (kk == K_SL || kk == K_ROWS || kk == K_AREF || kk >= K_VIEW) low_fpf(out, "    sloc[{}] = ss[--ssp];\n", PROVEN_ARG((long long)((long long)in->a)));
                else if (kk == K_FLT) low_fpf(out, "    floc[{}] = fs[--fsp];\n", PROVEN_ARG((long long)((long long)in->a)));
                else if (kk == K_W128) low_fpf(out, "    lw_hloc[{}] = lw_hs[--lw_hsp];\n", PROVEN_ARG((long long)((long long)in->a)));   // ★ W-20261105-2304
                else if (kk == K_VEC) low_fpf(out, "    vloc_{} = vs[--vsp];\n", PROVEN_ARG((long long)((long long)in->a)));
                else if (cbe_optrec_sl(ir, kk, ks.ve[ks.n], ks.fl[ks.n]))
                    low_fpf(out, "    wloc[{}] = ws[--wsp]; memcpy(wlocsl[{}], wssl[wsp], sizeof wlocsl[0]);\n", PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)));
                else if (kk == K_OPT || kk == K_OPTSL || kk == K_OPT2) { char t_[40]; low_bfmt(t_, sizeof t_, "wloc[{}]", PROVEN_ARG((long long)in->a));
                      low_puts(out, "    --wsp; "); cbe_put_opt_copy(out, ir, t_, "ws[wsp]", kk, ks.ve[ks.n], ks.fl[ks.n]); low_puts(out, "\n"); }
                else if (kk == K_REF) low_puts(out, "    /* ref stored: the name is static */\n");
                else if (kk >= K_REC && cbe_struct_has_sl(ir, kk - K_REC)) low_fpf(out, "    rloc[{}] = rbuf[{}]; memcpy(rloc[{}], rs[--rsp], {});"
                                              " memcpy(rlocsl[{}], rssl[rsp], sizeof rssl[0]);\n",
                                              PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)),
                                              PROVEN_ARG((unsigned)((unsigned)ir->structs[kk - K_REC].total)), PROVEN_ARG((long long)((long long)in->a)));
                else if (kk >= K_REC && g_cur_di < g_optab_n && in->a < 64 && ((g_kc.faloc[g_cur_di] >> in->a) & 1u))   // ★ 2a — 그 액터는 자기 자리에 산다
                    low_fpf(out, "    lw_fa_home(&fa{}_, &rloc[{}]); memcpy(rloc[{}], rs[--rsp], {});\n",
                            PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((unsigned)((unsigned)ir->structs[kk - K_REC].total)));
                else if (kk >= K_REC) low_fpf(out, "    rloc[{}] = rbuf[{}]; memcpy(rloc[{}], rs[--rsp], {});\n",
                                              PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)),
                                              PROVEN_ARG((unsigned)((unsigned)ir->structs[kk - K_REC].total)));
                else if (kk == K_STK) low_fpf(out, "    scap[{}] = st[sp-1]; sp--; sn[{}] = 0;\n", PROVEN_ARG((int)(smap[in->a])), PROVEN_ARG((int)(smap[in->a])));
                else {
                    low_fpf(out, "    loc[{}] = st[--sp];\n", PROVEN_ARG((long long)((long long)in->a)));
                    if (kk == K_INT && in->a >= 0 && in->a < 64 && (proven_size_t)in->a < d->nlocals && lk[in->a] == K_INT &&
                        !target[j] && cbe_store_fits(d, j, d->loc_meta[in->a], (j > 0 && idx_at == j - 1) ? idx_m : 0) &&
                        g_fitn[in->a] < 60000)
                        g_fitn[in->a]++;
                }
                break;
            }
            case IRW_LEN:
                low_puts(out, "    st[sp++] = (long long)ss[--ssp].n;\n");
                break;
            // ★★★ **내용 계약 검사** (RFC-0111 §8-11) — 진입에서 슬라이스를 한 번 훑는다.
            //   태그 경로의 `lw_elemck` 와 **같은 뜻**이어야 한다: 원소는 리틀엔디언으로 조립하고
            //   부호 있는 정수로 견준다(u64 의 최상위 비트가 선 값은 음수로 보인다 — VM 도 그렇다).
            //   ★ 비용을 숨기지 않는다: **O(원소 수)** 이고 op 진입마다 한 번이다. 그 대신
            //     안쪽 루프의 넘침 검사가 사라진다 — 그 거래가 이 절의 값이다.
            case IRW_ELEMCK: {
                int esz_ = (int)ks.ve[ks.n-2]; if (esz_ <= 0) esz_ = 1;
                int cmp_ = (int)(in->a & 3);
                const char *rel_ = cmp_ == 0 ? "<" : cmp_ == 1 ? "<=" : cmp_ == 2 ? ">" : ">=";
                low_fpf(out,
                    "    {{ long long n_ = st[--sp]; lw_sl s_ = ss[--ssp]; long long ok_ = 1;\n"
                    "      for (size_t q_ = 0; q_ < s_.n; q_++) {{\n"
                    "        long long e_ = (long long)lw_ld_le(s_.p + q_ * {}, {});\n"
                    "        if (!(e_ {} n_)) {{ ok_ = 0; break; }}\n"
                    "      }}\n"
                    "      st[sp++] = ok_; }}\n", PROVEN_ARG((int)(esz_)), PROVEN_ARG((int)(esz_)), proven_arg_cstr(rel_));
                break;
            }
            case IRW_CSTR2STR:
                // ★★★ **cstr → str** (RFC-0068 S4 · C2) — 포인터 스칼라(정수 스택)를 뷰 슬라이스로.
                //   길이를 몰라 strlen 으로 스캔한다(O(n) — 이름이 비용을 말한다). **복사 0**(뷰다).
                //   ★ RFC-0137 P3 — cstr 는 슬라이스 칸에 포인터로 실려 온다(정수를 거치지 않는다). 길이만 다시 센다.
                low_puts(out, "    { const char *p_ = (const char *)ss[ssp-1].p;\n"
                      "      ss[ssp-1].n = p_ ? strlen(p_) : 0; }\n");
                break;
            case IRW_STR2CSTR:
                // ★★★ **str_buf → cstr** (RFC-0068 S4 · C4) — 바이트 버퍼의 base 포인터를 cstr 로.
                //   **O(1)·복사 0**(널종단은 sb_as_cstr 가 봉인해 뒀다·D2). 정수 스칼라로 실린다.
                //   ★ RFC-0137 P3 — 슬라이스 칸에 그대로 남는다(포인터를 정수에 싣지 않는다). 방출 0.
                break;
            case IRW_INDEX: {
                if (ks.k[ks.n-2] == K_ROWS) {   // ★ 줄 하나를 보는 슬라이스 — 포인터를 i × 줄 바이트만큼 옮기고 길이는 줄 안 원소 수
                    const unsigned rb_ = ks.vn[ks.n-2], ez_ = ks.ve[ks.n-2] ? ks.ve[ks.n-2] : 1;
                    low_puts(out, "    { long long i_ = st[--sp]; lw_sl s_ = ss[ssp-1];\n");
                    if (!(in->a & IR_POL_PROVEN))
                        low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n)) lw_panic(\"slice index out of bounds\");\n");
                    const unsigned sub_ = CBE_FL_RSUB(ks.fl[ks.n-2]);
                    if (sub_) {   // ★ 2026-11-02 — 아래 줄의 나열: 길이는 줄 수(줄 바이트 / 아래 줄 바이트) · 종류 실행과 같다
                        const unsigned crb_ = ir->rowsh_rb[sub_];
                        low_fpf(out, "      ss[ssp-1].p = s_.p + (size_t)i_ * {}u; ss[ssp-1].n = {}u; }}\n", PROVEN_ARG((unsigned)(rb_)), PROVEN_ARG((unsigned)(rb_ / crb_)));
                        ks.n--; ks.vn[ks.n-1] = (unsigned char)crb_;
                        ks.fl[ks.n-1] = (unsigned char)((ks.fl[ks.n-1] & CBE_FL_MARK) | (ir->rowsh_sub[sub_] << 2)); ks.o[ks.n-1] = -1;
                        break;
                    }
                    low_fpf(out, "      ss[ssp-1].p = s_.p + (size_t)i_ * {}u; ss[ssp-1].n = {}u; }}\n", PROVEN_ARG((unsigned)(rb_)), PROVEN_ARG((unsigned)(rb_ / ez_)));
                    ks.n--; ks.k[ks.n-1] = K_SL; ks.vn[ks.n-1] = 0; ks.o[ks.n-1] = -1;
                    break;
                }
                if (ks.k[ks.n-2] >= K_SVIEW) {
                    // ★★★ 구조체 배열의 원소 = **구조체 뷰**(무복사). 오프셋 = i × stride.
                    int sx = ks.k[ks.n-2] - K_SVIEW;
                    int stride = (int)ir->structs[sx].total;
                    low_puts(out, "    { long long i_ = st[--sp]; lw_sl s_ = ss[ssp-1];\n");
                    if (!(in->a & IR_POL_PROVEN))
                        low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n))"
                              " lw_panic(\"slice index out of bounds\");\n");
                    low_fpf(out, "      ss[ssp-1].p = s_.p + (size_t)i_ * {}; ss[ssp-1].n = {}; }}\n",
                            PROVEN_ARG((int)(stride)), PROVEN_ARG((int)(stride)));
                    ks.n--; ks.k[ks.n-1] = (kind_t)(K_VIEW + kc_sx_emit(sx)); ks.o[ks.n-1] = -1;
                    break;
                }
                int esz = (int)ks.ve[ks.n-2]; if (esz <= 0) esz = 1;
                bool eflt = ks.fl[ks.n-2] == CBE_FL_FLT;   // ★ float 원소(view_array f32/f64) — fs 스택으로 내야
                bool esgn = ks.fl[ks.n-2] == CBE_FL_SGN;   // ★ 부호 있는 원소(i8·i16·i32) — 읽고 부호를 늘린다(태그 경로 lw_index 와 같은 뜻)
                int cq = -1;   // ★ §8-22 ⓑ — 앞 바퀴가 이 값을 들고 왔으면 그것을 민다
                for (int q = 0; q < ncy; q++)
                    if ((int)j == cy[q].L && cy[q].on && !eflt && ks.k[ks.n-2] == K_SL &&
                        ks.o[ks.n-2] == cy[q].s && esz == cy[q].esz) cq = q;
                low_puts(out, "    { long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n");
                if (cq >= 0) low_fpf(out, "      if (LW_UNLIKELY(!lw_cv{})) {{\n", PROVEN_ARG((int)(cq)));
                if (!(in->a & IR_POL_PROVEN))
                    low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n))"
                          " lw_panic(\"slice index out of bounds\");\n");
                if (esz == 1) low_puts(out, esgn ? "      st[sp++] = (long long)(signed char)s_.p[i_];\n"
                                         : "      st[sp++] = (long long)s_.p[i_];\n");
                else {
                    // ★ 런타임(VARRAY)은 원소를 **리틀엔디언으로 조립**한다. 같은 뜻을 같은
                    //   방식으로 낸다 — 그러면 **어느 호스트에서도** 답이 같고, LE 기계에서는
                    //   gcc 가 이것을 **한 번의 로드**로 접는다(공짜다).
                    low_fpf(out, "      unsigned long long x_ = lw_ld_le(s_.p + (size_t)i_ * {}, {});\n",
                            PROVEN_ARG((int)(esz)), PROVEN_ARG((int)(esz)));
                    // ★ float 원소는 **fs 스택**으로 — 태그 경로 lw_index 와 같은 lw_b2f. 안 그러면 raw
                    //   정수 비트를 정수 스택에 밀어 VM≠native(index(view_array f32)=1.5 대신 비트값).
                    if (eflt) low_fpf(out, "      fs[fsp++] = lw_b2f(x_, {});\n", PROVEN_ARG((int)(esz)));
                    else if (esgn) low_fpf(out, "      st[sp++] = (long long)(int{}_t)x_;\n", PROVEN_ARG((int)(esz * 8)));
                    else      low_puts(out, "      st[sp++] = (long long)x_;\n");
                }
                if (!eflt && (esz == 1 || esz == 2 || esz == 4)) {   // 읽은 값은 그 칸의 폭에 든다(부호 있는 칸은 부호를 늘렸다)
                    idx_at = j; idx_m = (unsigned)(IR_TY_KNOWN | (esgn ? IR_TY_SIGNED : 0) | (esz * 8));
                }
                if (cq >= 0) low_fpf(out, "      }} else st[sp++] = lw_cc{};\n", PROVEN_ARG((int)(cq)));
                low_puts(out, "    }\n");
                // ★ index 는 **둘 빼고 하나 민다**(net −1). 여기서 −2 로 적었더니 `wrap.ok` 가
                //   **아래 슬롯을 덮었고**, `result` 를 돌려주는 op 이 **정수 0** 을 돌려줬다.
                ks.n--; ks.k[ks.n-1] = eflt ? K_FLT : K_INT; ks.o[ks.n-1] = -1; ks.ve[ks.n-1] = 0; ks.fl[ks.n-1] = 0;
                break;
            }
            // ★★★★★ **해시 — 빠른 경로 방출** (2026-08-18, 위 종류 시뮬레이터의 짝).
            //   태그 경로와 **같은 함수**를 부른다(`lw_sha256`) — 두 뒤끝이 같은 답을 내는
            //   가장 확실한 방법은 같은 코드를 부르는 것이다. 다른 것은 값이 오는 자리뿐:
            //   태그는 `lowv`, 여기는 `ss[]`(포인터+길이 그대로).
            //   ★ 쓰기 대상의 const 를 벗긴다 — 빠른 경로가 `index.store` 에서 이미 하는 일이다.
            case IRW_AESCTR: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], s_ = ss[--ssp], c_ = ss[--ssp], k_ = ss[--ssp];\n"
                      "      st[sp++] = lw_aes_ctr_x(k_.p, k_.n, (void *)c_.p, c_.n, s_.p, s_.n,"
                      " (void *)d_.p, d_.n); }\n");
                break;
            }
            case IRW_CHACHA20: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], s_ = ss[--ssp], c_ = ss[--ssp], k_ = ss[--ssp];\n"
                      "      st[sp++] = lw_chacha20_x(k_.p, k_.n, (void *)c_.p, c_.n, s_.p, s_.n,"
                      " (void *)d_.p, d_.n); }\n");
                break;
            }
            case IRW_POLY1305: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], t_ = ss[--ssp];\n"
                      "      st[sp++] = lw_poly1305_x((void *)t_.p, t_.n, d_.p, d_.n); }\n");
                break;
            }
            case IRW_AESGCM: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], s_ = ss[--ssp], z_ = ss[--ssp],\n"
                      "            h_ = ss[--ssp], c_ = ss[--ssp], k_ = ss[--ssp];\n"
                      "      st[sp++] = lw_aes_gcm_x(k_.p, k_.n, (void *)c_.p, c_.n, h_.p, h_.n,\n"
                      "                              (void *)z_.p, z_.n, s_.p, s_.n, (void *)d_.p, d_.n); }\n");
                break;
            }
            case IRW_CHAPOLY: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], s_ = ss[--ssp], t_ = ss[--ssp],\n"
                      "            c_ = ss[--ssp], k_ = ss[--ssp];\n"
                      "      st[sp++] = lw_chacha_poly_x(k_.p, k_.n, (void *)c_.p, c_.n,\n"
                      "                                  (void *)t_.p, t_.n, s_.p, s_.n, (void *)d_.p, d_.n); }\n");
                break;
            }
            case IRW_AESROUND: case IRW_AESLAST: {
                low_fpf(out, "    {{ lw_sl r_ = ss[--ssp], t_ = ss[--ssp];\n"
                             "      st[sp++] = lw_aes_round_x((void *)t_.p, t_.n, r_.p, r_.n, {}); }}\n",
                        PROVEN_ARG((int)(in->w == IRW_AESLAST ? 1 : 0)));
                break;
            }
            case IRW_GHASH: {
                low_puts(out, "    { lw_sl d_ = ss[--ssp], z_ = ss[--ssp], h_ = ss[--ssp];\n"
                      "      st[sp++] = lw_ghash_x(h_.p, h_.n, (void *)z_.p, z_.n, d_.p, d_.n); }\n");
                break;
            }
            case IRW_SHA256: case IRW_SHA512: case IRW_SHA384: {
                const char *fn = in->w == IRW_SHA256 ? "lw_sha256"
                               : (in->w == IRW_SHA384 ? "lw_sha384" : "lw_sha512");
                low_fpf(out, "    {{ lw_sl d_ = ss[--ssp], s_ = ss[--ssp];\n"
                             "      st[sp++] = {}(s_.p, s_.n, (unsigned char *)d_.p, d_.n); }}\n", proven_arg_cstr(fn));
                break;
            }
            case IRW_SAMESL:
                low_puts(out, "    { lw_sl b_ = ss[--ssp]; lw_sl a_ = ss[--ssp]; st[sp++] = (a_.p == b_.p && a_.n == b_.n) ? 1 : 0; }\n");
                break;
            case IRW_OFFIN:
                low_puts(out, "    { lw_sl b_ = ss[--ssp]; lw_sl a_ = ss[--ssp]; st[sp++] = (long long)lw_offin((const unsigned char *)a_.p, a_.n, (const unsigned char *)b_.p, b_.n); }\n");
                break;
            case IRW_FINDBYTE:
                low_puts(out, "    { lw_sl s_ = ss[--ssp]; st[sp-1] = (long long)lw_findbyte(s_.p, s_.n, st[sp-1]); }\n");
                break;
            case IRW_CRC32: case IRW_HASH64:
                low_fpf(out, "    {{ lw_sl s_ = ss[--ssp]; st[sp++] = (long long){}(s_.p, s_.n); }}\n",
                        proven_arg_cstr(in->w == IRW_CRC32 ? "lw_crc32" : "lw_hash64"));
                break;
            // ★ 난수·시계 — 잎 하나를 부를 뿐이다. 태그와 **같은 함수**라 값이 같다.
            //   (권한은 **진입점**이 검사한다 — op 자리의 일이 아니다. `vm_capdet` 이 그 증인.)
            case IRW_RANDBYTES:
                // ★★★ **이 자리는 넉 달 동안 C 로 안 내려갔다** (2026-09-07 수리).
                //   부르는 이름이 `lw_randbytes`(인자 셋)인데 프렐류드가 정의한 것은
                //   `lw_rand_bytes`(인자 둘)다 — 즉 `random.bytes` 를 쓰는 프로그램은
                //   **네이티브 빌드가 아예 안 됐다**(VM 으로는 잘 돌아서 아무도 몰랐다).
                //   같은 파일의 다른 자리(vec 채우기)는 옳은 이름을 쓴다 — **한 뜻이 두 곳에서
                //   갈린 것**이고, 갈린 쪽에 시험이 없었다(교훈 7).
                //   ⇒ 골든이 이제 `prog/mcpi.low` 를 **실제로 cc 에 건다**.
                low_puts(out, "    { lw_sl d_ = ss[--ssp];\n"
                      "      st[sp++] = lw_rand_bytes((unsigned char *)d_.p, d_.n); }\n");
                break;
            // ★ 레인 순열 — `lw_vperm` 의 정의를 그대로 옮긴다(0 reverse · 1 rotate · 2 shuffle).
            //   제자리로 못 한다(원본 레인을 읽으면서 쓰므로) ⇒ 칸 하나를 빌려 옮기고 되돌린다.
            case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE: {
                int ln = (int)ks.vn[ks.n-1], ez = (int)ks.ve[ks.n-1];
                const char *m = lw_vmem((unsigned)ez);
                low_fpf(out, "    {{ lw_v t_ = vs[vsp-1];\n"
                             "      for (int k_ = 0; k_ < {}; k_++) {{\n", PROVEN_ARG((int)(ln)));
                if (in->w == IRW_VREVERSE)
                    low_fpf(out, "        int s_ = {} - 1 - k_;\n", PROVEN_ARG((int)(ln)));
                else if (in->w == IRW_VROTATE)
                    low_fpf(out, "        int s_ = (int)(((unsigned long long)k_ + {}ull) % {}u);\n",
                            PROVEN_ARG((unsigned long long)((unsigned long long)in->a)), PROVEN_ARG((int)(ln)));
                else
                    low_fpf(out, "        int s_ = (int)(({}ll >> (4 * k_)) & 0xf);\n"
                                 "        if (LW_UNLIKELY(s_ >= {})) lw_panic(\"shuffle lane index out of range\");\n",
                            PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(ln)));
                low_fpf(out, "        vs[vsp-1].{}[k_] = t_.{}[s_]; }} }}\n", proven_arg_cstr(m), proven_arg_cstr(m));
                break;
            }
            // ★ 평균 — `lw_vavg` 의 정의 그대로 `(a+b+1)>>1`. 레인이 제 폭의 칸에 담기므로
            //   태그 경로가 손으로 하던 `& em` 되자르기는 **C 의 대입이 공짜로** 해 준다.
            //   다만 **더할 때는 넓혀서** 더한다 — u8 레인 둘의 합이 칸을 넘친다.
            // ★ 마스크 적재 — **켜진 레인만** 읽고 나머지는 통과 벡터 그대로다. 통과 벡터가
            //   이미 `vs[vsp-1]` 에 있으므로 **제자리에서** 켜진 레인만 덮어쓴다.
            //   ☞ 경계 검사는 **켜진 레인마다** 한다(태그 helper 와 같은 규율): 꺼진 레인은
            //     읽지 않으므로 경계 밖이어도 된다 — 그것이 마스크 적재의 존재 이유다.
            case IRW_VLOADM: {
                int ln = (int)((in->a >> 8) & 0xff), ez = (int)(in->a & 0xff);
                const char *m = lw_vmem((unsigned)ez);
                low_fpf(out, "    {{ long long m_ = st[--sp], i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n"
                             "      for (int k_ = 0; k_ < {}; k_++) {{\n"
                             "        if (!((m_ >> k_) & 1)) continue;\n"
                             "        if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ + (unsigned long long)k_ >= s_.n))"
                             " lw_panic(\"load_masked active lane out of bounds\");\n"
                             "        vs[vsp-1].{}[k_] = lw_ld_le(s_.p + ((size_t)i_ + (size_t)k_) * {}, {}); }} }}\n",
                        PROVEN_ARG((int)(ln)), proven_arg_cstr(m), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
                break;
            }
            case IRW_VSTOREM: {
                int ln = (int)ks.vn[ks.n-2], ez = (int)ks.ve[ks.n-2];
                if (ez <= 0) ez = 1;
                const char *m = lw_vmem((unsigned)ez);
                const bool mbyte_ = ks.ve[ks.n-4] <= 1 && ks.fl[ks.n-4] == 0 && ez > 1;   // ★ 2026-11-01 — 바이트 슬라이스(종류 실행과 같다)
                low_fpf(out, "    {{ long long m_ = st[--sp]; lw_v v_ = vs[--vsp];"
                             " long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];{}\n"
                             "      for (int k_ = 0; k_ < {}; k_++) {{\n"
                             "        if (!((m_ >> k_) & 1)) continue;\n"
                             "        if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ + (unsigned long long)k_ >= s_.n))"
                             " lw_panic(\"store_masked active lane out of bounds\");\n"
                             "        lw_st_le((unsigned char *)s_.p + ((size_t)i_ + (size_t)k_) * {}, {},"
                             " (unsigned long long)v_.{}[k_]); }}\n"
                             "      st[sp++] = 0; }}\n", proven_arg_cstr(mbyte_ ? (ez == 2 ? " s_.n /= 2;" : ez == 4 ? " s_.n /= 4;" : " s_.n /= 8;") : ""), PROVEN_ARG((int)(ln)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), proven_arg_cstr(m));
                break;
            }
            case IRW_VLOOKUP:   // ★ 2026-11-25 (RFC-0157 §8-19) — 표를 먼저 베낀다(결과가 표의 자리를 덮는다)
                low_puts(out, "    { vsp--; lw_v t_ = vs[vsp-1]; for (int k_ = 0; k_ < 16; k_++) {\n"
                              "        unsigned ix_ = vs[vsp].u8[k_]; vs[vsp-1].u8[k_] = ix_ < 16u ? t_.u8[ix_] : 0; } }\n");
                break;
            case IRW_VAVG: {
                int ln = (int)ks.vn[ks.n-1];
                const char *m = lw_vmem((unsigned)ks.ve[ks.n-1]);
                low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                             "        vs[vsp-1].{}[k_] = (unsigned long long)((unsigned long long)vs[vsp-1].{}[k_]"
                             " + (unsigned long long)vs[vsp].{}[k_] + 1ull) >> 1; }}\n", PROVEN_ARG((int)(ln)), proven_arg_cstr(m), proven_arg_cstr(m), proven_arg_cstr(m));
                break;
            }
            case IRW_RNGNEXT:
                low_puts(out, "    st[sp-1] = lw_rng_next(st[sp-1]);\n"); break;
            case IRW_TIMESLEEP:
                low_puts(out, "    st[sp-1] = lw_time_sleep(st[sp-1]);\n"); break;
            case IRW_TIMENOW:
                low_puts(out, "    st[sp++] = lw_time_now();\n");
                break;
            case IRW_TIMELOCAL:
                low_puts(out, "    st[sp++] = lw_time_local();\n");
                break;
            // ★★★ **호스트 잎** (2026-10-31 · W-20261031-2053) — 태그 경로와 같은 함수(`lw_h_*`)를 부른다.
            //   option 은 (태그, 값) 쌍이다: 1 = some · 2 = none. 바이트 슬라이스 option 은 `ws[].s`.
#define CBE_KSET(i_, k_) do { ks.k[(i_)] = (k_); ks.o[(i_)] = -1; ks.ve[(i_)] = 0; ks.vn[(i_)] = 0; ks.fl[(i_)] = 0; } while (0)
#define CBE_WSOPT(call_) "      if (" call_ ") { ws[wsp].v = r_; ws[wsp].tag = 1; } else { ws[wsp].v = 0; ws[wsp].tag = 2; } wsp++; }\n"
// 같은 글을 proven 서식(low_fpf) 안에서 쓸 때 — 중괄호를 두 겹으로(`{{` `}}` 가 글자 `{` `}` 다).
#define CBE_WSOPT_F(call_) "      if (" call_ ") {{ ws[wsp].v = r_; ws[wsp].tag = 1; }} else {{ ws[wsp].v = 0; ws[wsp].tag = 2; }} wsp++; }}\n"
            case IRW_ARGC:
                low_puts(out, "    st[sp++] = (long long)lw_g_nargs;\n");
                break;
            case IRW_ARGV:
                low_puts(out, "    { long long i_ = st[--sp]; lw_sl s_ = { 0, 0 };\n"
                      "      if (lw_h_argv(i_, &s_)) { ws[wsp].s = s_; ws[wsp].v = 0; ws[wsp].tag = 1; } else { ws[wsp].v = 0; ws[wsp].tag = 2; } wsp++; }\n");
                break;
            case IRW_ENVGET:
                low_puts(out, "    { lw_sl n_ = ss[--ssp]; lw_sl s_ = { 0, 0 };\n"
                      "      if (lw_h_envget(n_.p, n_.n, &s_)) { ws[wsp].s = s_; ws[wsp].v = 0; ws[wsp].tag = 1; } else { ws[wsp].v = 0; ws[wsp].tag = 2; } wsp++; }\n");
                break;
            case IRW_WRITE:
                low_puts(out, "    { lw_sl b_ = ss[--ssp]; long long f_ = st[--sp]; st[sp++] = lw_h_write(f_, b_.p, b_.n); }\n");
                break;
            case IRW_RDIN: case IRW_DREAD: case IRW_NRECV:
                low_fpf(out, "    {{ lw_sl b_ = ss[--ssp]; long long h_ = st[--sp]; long long r_ = 0;\n"
                             CBE_WSOPT_F("{}(h_, (unsigned char *)b_.p, b_.n, &r_)"),
                        proven_arg_cstr(in->w == IRW_RDIN ? "lw_h_rdin" : in->w == IRW_DREAD ? "lw_h_dread" : "lw_h_nrecv"));
                break;
            case IRW_NSEND:
                low_puts(out, "    { lw_sl b_ = ss[--ssp]; long long h_ = st[--sp]; long long r_ = 0;\n"
                      CBE_WSOPT("lw_h_nsend(h_, b_.p, b_.n, &r_)"));
                break;
            // ★ RFC-0191 D8 — 답이 정수 하나다(음수 = 까닭). `cap file_system` 으로 부른 자리(a = 1)는 파일만 만진다.
            case IRW_FREAD:
                low_fpf(out, "    {{ lw_sl b_ = ss[--ssp]; st[sp-1] = lw_io_read({}(st[sp-1]), (unsigned char *)(uintptr_t)b_.p, b_.n); }}\n", proven_arg_cstr(in->a ? "lw_io_file" : ""));
                break;
            case IRW_FWRITE:
                low_fpf(out, "    {{ lw_sl b_ = ss[--ssp]; st[sp-1] = lw_io_write({}(st[sp-1]), b_.p, b_.n); }}\n", proven_arg_cstr(in->a ? "lw_io_file" : ""));
                break;
            case IRW_FOPEN:
                low_puts(out, "    { lw_sl p_ = ss[--ssp]; st[sp-1] = lw_io_open(p_.p, p_.n, st[sp-1]); }\n");
                break;
            case IRW_DOPEN: case IRW_NRESOLVE:
                low_fpf(out, "    {{ lw_sl p_ = ss[--ssp]; long long r_ = 0;\n"
                             CBE_WSOPT_F("{}(p_.p, p_.n, &r_)"),
                        proven_arg_cstr(in->w == IRW_DOPEN ? "lw_h_dopen" : "lw_h_nresolve"));
                break;
            // ★★ 2026-11-01 (W-20261101-1150) — 터미널 · 자식 프로세스 · prefetch. 런타임은 태그 경로의 것 그대로(`lw_tty_*` · `lw_proc_*`),
            //   다만 option 을 박스로 싸지 않고 (태그, 값) 쌍으로 낸다 — 되풀이 안에서 불러도 박스 풀을 안 쓴다.
            case IRW_TTYRAW:
                low_puts(out, "    st[sp-1] = lw_tty_raw(st[sp-1]);\n");
                break;
            case IRW_TTYREAD: case IRW_TTYSIZE:
                low_fpf(out, "    {{ {}\n      if (g_ < 0) {{ ws[wsp].v = 0; ws[wsp].tag = 2; }} else {{ ws[wsp].v = g_; ws[wsp].tag = 1; }} wsp++; }}\n",
                        proven_arg_cstr(in->w == IRW_TTYSIZE ? "long long g_ = lw_h_ttysize();" : "lw_sl b_ = ss[--ssp]; long long g_ = lw_h_ttyread((unsigned char *)(uintptr_t)b_.p, b_.n);"));
                break;
            case IRW_PSPAWN:
                low_puts(out, "    { lw_sl a_ = ss[--ssp]; long long h_ = lw_proc_spawn(a_.p, a_.n);\n"
                      "      if (h_ < 0) { ws[wsp].v = 0; ws[wsp].tag = 2; } else { ws[wsp].v = h_; ws[wsp].tag = 1; } wsp++; }\n");
                break;
            case IRW_PREAD:
                low_puts(out, "    { lw_sl d_ = ss[--ssp]; long long h_ = st[--sp]; long long r_ = lw_proc_read(h_, (unsigned char *)(uintptr_t)d_.p, d_.n);\n"
                      "      if (r_ < 0) { ws[wsp].v = 0; ws[wsp].tag = 2; } else { ws[wsp].v = r_; ws[wsp].tag = 1; } wsp++; }\n");
                break;
            case IRW_PPOLL: case IRW_PWAIT:
                low_fpf(out, "    {{ long long h_ = st[--sp]; unsigned long long s_ = 0; int r_ = {}(h_, &s_);\n"
                             "      if (r_ < 0) {{ ws[wsp].v = 0; ws[wsp].tag = 2; }} else {{ if (r_ == 0) s_ = 0xFFFFFFFFFFFFFFFFull;"
                             " ws[wsp].v = (long long)s_; ws[wsp].tag = 1; }} wsp++; }}\n",
                        proven_arg_cstr(in->w == IRW_PPOLL ? "lw_proc_poll" : "lw_proc_wait"));
                break;
            case IRW_PWAITANY:
                low_puts(out, "    { long long m_ = st[--sp]; lw_sl h_ = ss[--ssp]; long long r_ = lw_proc_wait_any(h_.p, h_.n, (unsigned long long)m_);\n"
                      "      if (r_ < 0) { ws[wsp].v = 0; ws[wsp].tag = 2; } else { ws[wsp].v = r_; ws[wsp].tag = 1; } wsp++; }\n");
                break;
            case IRW_PKILL:
                low_puts(out, "    st[sp-1] = lw_proc_kill(st[sp-1]) ? 1 : 0;\n");
                break;
            case IRW_PREFETCH:
                low_puts(out, "    { long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n"
                      "      if (s_.p && (unsigned long long)i_ < s_.n) __builtin_prefetch(s_.p + i_, 0, 1);\n"
                      "      st[sp++] = 0; }\n");
                break;
            case IRW_FTYPE: case IRW_LTYPE:
                low_fpf(out, "    {{ lw_sl p_ = ss[--ssp]; long long r_ = 0;\n"
                             CBE_WSOPT_F("lw_h_ftype(p_.p, p_.n, {}, &r_)"),
                        PROVEN_ARG((int)(in->w == IRW_LTYPE ? 1 : 0)));
                break;
            case IRW_DMAKE: case IRW_PREMOVE:
                low_fpf(out, "    {{ lw_sl p_ = ss[--ssp]; st[sp++] = {}(p_.p, p_.n); }}\n",
                        proven_arg_cstr(in->w == IRW_DMAKE ? "lw_h_dmake" : "lw_h_premove"));
                break;
            case IRW_PRENAME:
                low_puts(out, "    { lw_sl n_ = ss[--ssp]; lw_sl o_ = ss[--ssp]; st[sp++] = lw_h_prename(o_.p, o_.n, n_.p, n_.n); }\n");
                break;
            case IRW_FCLOSE:
                low_fpf(out, "    st[sp-1] = lw_io_close({}(st[sp-1]));\n", proven_arg_cstr(in->a ? "lw_io_file" : ""));
                break;
            case IRW_DCLOSE: case IRW_NCLOSE:
                low_fpf(out, "    st[sp-1] = {}(st[sp-1]);\n",
                        proven_arg_cstr(in->w == IRW_DCLOSE ? "lw_h_dclose" : "lw_h_nclose"));
                break;
            case IRW_NLISTEN: case IRW_NPORT: case IRW_NACCEPT:
                low_fpf(out, "    {{ long long h_ = st[--sp]; long long r_ = 0;\n"
                             CBE_WSOPT_F("{}(h_, &r_)"),
                        proven_arg_cstr(in->w == IRW_NLISTEN ? "lw_h_nlisten" : in->w == IRW_NPORT ? "lw_h_nport" : "lw_h_naccept"));
                break;
            case IRW_NCONNECT:
                low_puts(out, "    { long long p_ = st[--sp]; long long a_ = st[--sp]; long long r_ = 0;\n"
                      CBE_WSOPT("lw_h_nconnect(a_, p_, &r_)"));
                break;
            case IRW_FSEEK:
                low_fpf(out, "    sp -= 2; st[sp-1] = lw_io_seek({}(st[sp-1]), st[sp], st[sp+1]);\n", proven_arg_cstr(in->a ? "lw_io_file" : ""));
                break;
            case IRW_NPAIR:
                low_puts(out, "    { long long r_ = 0;\n"
                      CBE_WSOPT("lw_h_npair(&r_)"));
                break;
            case IRW_HASVAL:
                low_puts(out, "    { int t_ = ws[--wsp].tag; st[sp++] = (t_ == 1 || t_ == 3) ? 1 : 0; }\n");
                break;
            case IRW_VALOR:
                if (ks.k[ks.n-2] == K_OPTSL) {   // 바이트 슬라이스 — 기본값은 슬라이스이거나 같은 option
                    if (ks.k[ks.n-1] == K_OPTSL)
                        low_puts(out, "    { const lw_r *d_ = &ws[--wsp]; const lw_r *r_ = &ws[--wsp]; ss[ssp++] = (r_->tag == 1) ? r_->s : d_->s; }\n");
                    else
                        low_puts(out, "    { lw_sl d_ = ss[--ssp]; const lw_r *r_ = &ws[--wsp]; ss[ssp++] = (r_->tag == 1) ? r_->s : d_; }\n");
                    { const unsigned char w_ = ks.vn[ks.n-2] ? ks.vn[ks.n-2] : 1, f_ = ks.fl[ks.n-2];
                      ks.n--; CBE_KSET(ks.n-1, K_SL); ks.ve[ks.n-1] = w_; ks.fl[ks.n-1] = f_; }
                    break;
                }
                if (ks.k[ks.n-1] == K_OPT)
                    low_puts(out, "    { const lw_r *d_ = &ws[--wsp]; const lw_r *r_ = &ws[--wsp]; st[sp++] = (r_->tag == 1 || r_->tag == 3) ? r_->v : d_->v; }\n");
                else
                    low_puts(out, "    { long long d_ = st[--sp]; const lw_r *r_ = &ws[--wsp]; st[sp++] = (r_->tag == 1 || r_->tag == 3) ? r_->v : d_; }\n");
                break;
#undef CBE_WSOPT
#undef CBE_KSET
            case IRW_ISTORE: {
                int esz = (int)ks.ve[ks.n-3]; if (esz <= 0) esz = 1;
                if (ks.k[ks.n-3] >= K_SVIEW) {   // ★ 2026-11-01 — 구조체 배열의 한 칸 ← 구조체 값(레코드 바이트 · 뷰 바이트)
                    const int ex_ = ks.k[ks.n-3] - K_SVIEW, stride_ = (int)ir->structs[ex_].total;
                    if (ks.k[ks.n-1] >= K_VIEW) low_puts(out, "    { const unsigned char *v_ = ss[--ssp].p;");
                    else low_puts(out, "    { const unsigned char *v_ = rs[--rsp];");
                    low_puts(out, " long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n");
                    if (!(in->a & IR_POL_PROVEN))
                        low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n))"
                              " lw_panic(\"slice index out of bounds\");\n");
                    low_fpf(out, "      memmove((unsigned char *)s_.p + (size_t)i_ * {}, v_, {}); }}\n", PROVEN_ARG((int)(stride_)), PROVEN_ARG((int)(stride_)));
                    break;
                }
                if (ks.k[ks.n-1] == K_FLT) {   // ★ 2026-11-01 — 부동 값을 그 폭의 비트로(VM 과 같게 f32 는 f32 로 반올림 — lw_f2b)
                    low_puts(out, "    { double v_ = fs[--fsp]; long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n");
                    if (!(in->a & IR_POL_PROVEN))
                        low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n))"
                              " lw_panic(\"slice index out of bounds\");\n");
                    low_fpf(out, "      lw_st_le((unsigned char *)s_.p + (size_t)i_ * {}, {}, lw_f2b(v_, {})); }}\n", PROVEN_ARG((int)(esz)), PROVEN_ARG((int)(esz)), PROVEN_ARG((int)(esz)));
                    break;
                }
                low_puts(out, "    { long long v_ = st[--sp], i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n");
                if (!(in->a & IR_POL_PROVEN))
                    low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n))"
                          " lw_panic(\"slice index out of bounds\");\n");
                // ★★★ **쓰기도 읽기와 같은 근거로 증명된다** (2026-07-30).
                //   IR 은 `index` 와 `index.store` 를 **같은 관계 사실**로 증명한다(RFC-0055 D5 ·
                //   `idx_no_check` Qed): `i < len(s)` 이고 `i ≥ 0` 이면 안전하다. **태그 경로는
                //   이미 그것을 쓰고 있었다**(`lw_istore_nc`) — 빠른 경로만 표시를 버렸다.
                //
                //   ★ 어제 이 자리를 고쳤다가 차분 스윕 10건 발산을 보고 "`a` 가 필드 번호와
                //     비트를 다툰다" 고 적고 되돌렸다. **그 진단이 틀렸다**: `ir_glued_place` 는
                //     인덱스 쓰기에서 `*fid = 0` 을 주므로 ISTORE 의 `a` 는 **언제나 0** 이고,
                //     그 발산의 진짜 원인은 같은 커밋에 있던 `wrap_*` 변경(폭 미상 → 0 마스킹)이었다.
                //     ⇒ 원인을 하나만 바꿔 확인하지 않고 **두 변경을 함께 보고 결론**을 냈다.
                //     같은 픽스처로 다시 재 보니 이 변경의 방출 차분은 **0** 이다.
                if (esz == 1) low_puts(out, "      ((unsigned char *)s_.p)[i_] = (unsigned char)v_;\n");
                else
                    low_fpf(out, "      lw_st_le((unsigned char *)s_.p + (size_t)i_ * {}, {},"
                                 " (unsigned long long)v_);\n", PROVEN_ARG((int)(esz)), PROVEN_ARG((int)(esz)));
                // ★ §8-22 ⓑ — 방금 쓴 값이 다음 바퀴의 `s[k-1]` 이다(읽는 쪽 `index` 가 내는 값 그대로:
                //   원소 폭으로 잘린 부호 없는 값). 폭이 어긋나면 들고 가지 않는다 — 읽는 쪽이 원래대로 읽는다.
                for (int q = 0; q < ncy; q++) if ((int)j == cy[q].S && cy[q].on) {
                    if (esz != cy[q].esz) low_fpf(out, "      lw_cv{} = 0;\n", PROVEN_ARG((int)(q)));
                    else if (esz == 8)   low_fpf(out, "      lw_cc{} = v_;\n", PROVEN_ARG((int)(q)));
                    else low_fpf(out, "      lw_cc{} = (long long)((unsigned long long)v_ & 0x{:x}ull);\n",
                                 PROVEN_ARG((int)(q)), PROVEN_ARG((unsigned long long)((1ull << (esz * 8)) - 1)));
                }
                low_puts(out, "    }\n");
                break;
            }
            case IRW_VARRAY: {
                if (in->a & 0x80000) {   // ★ 줄의 배열(K_ROWS · 종류 실행과 짝) — 바이트 길이를 줄 바이트로 나눈다
                    const unsigned rb_ = (unsigned)(((proven_u64)in->a >> 32) & 0xffffffu), ez_ = (unsigned)(in->a & 0xff);
                    const unsigned sub_ = (unsigned)(((proven_u64)in->a & IR_ROWSUB_MASK) >> IR_ROWSUB_SHIFT);
                    const unsigned char fl_ = (unsigned char)(((in->a & 0x10000) ? CBE_FL_FLT : ((in->a & 0x20000) && ez_ < 8) ? CBE_FL_SGN : 0) | (sub_ << 2));
                    if (ks.k[ks.n-1] == K_ROWS && ks.vn[ks.n-1] == rb_ && ks.ve[ks.n-1] == ez_ && ks.fl[ks.n-1] == fl_) break;
                    low_fpf(out, "    if (LW_UNLIKELY(ss[ssp-1].n % {}u)) lw_panic(\"an array of rows needs a whole number of rows\");\n"
                                 "    ss[ssp-1].n /= {}u;\n", PROVEN_ARG((unsigned)(rb_)), PROVEN_ARG((unsigned)(rb_)));
                    ks.k[ks.n-1] = K_ROWS; ks.ve[ks.n-1] = (unsigned char)ez_; ks.vn[ks.n-1] = (unsigned char)rb_; ks.fl[ks.n-1] = fl_;
                    break;
                }
                // ★ RFC-0109 단계 1 — 이미 그 모양이면 **방출 0**(시뮬레이터와 같은 규칙).
                if (!g_kc.no_elemsl && (in->a & 0x40000) && ks.k[ks.n-1] == (kind_t)(K_SVIEW + kc_sx_emit(((in->a >> 20) & IR_SIDX_MASK)))) break;
                if (!g_kc.no_elemsl && !(in->a & 0x40000) && ks.k[ks.n-1] == K_SL && ks.ve[ks.n-1] > 1 &&
                    ks.ve[ks.n-1] == (unsigned char)(in->a & 0xff)) {
                    if (in->a & 0x10000) ks.fl[ks.n-1] = CBE_FL_FLT;
                    else if ((in->a & 0x20000) && (in->a & 0xff) < 8) ks.fl[ks.n-1] = CBE_FL_SGN;   // ★ 시뮬레이터와 같은 규칙
                    break;
                }
                if (in->a & 0x40000) {
                    // ★★★ **구조체 배열** — 바이트 길이를 **원소(구조체) 크기**로 나눈다.
                    int sx = (int)((in->a >> 20) & IR_SIDX_MASK);
                    int stride = (int)ir->structs[sx].total;
                    low_fpf(out, "    if (LW_UNLIKELY(ss[ssp-1].n % {}u))"
                                 " lw_panic(\"view_array: slice length is not a multiple of the element size\");\n"
                                 "    ss[ssp-1].n /= {}u;\n", PROVEN_ARG((int)(stride)), PROVEN_ARG((int)(stride)));
                    ks.k[ks.n-1] = (kind_t)(K_SVIEW + kc_sx_emit(sx)); ks.ve[ks.n-1] = 0;
                    break;
                }
                // ★★★ 바이트 슬라이스를 **타입 배열**로 본다: 길이가 **원소 수**가 된다.
                int ez = (int)(in->a & 0xff);
                low_fpf(out, "    if (LW_UNLIKELY(ss[ssp-1].n % {}u))"
                             " lw_panic(\"view_array: slice length is not a multiple of the element size\");\n"
                             "    ss[ssp-1].n /= {}u;\n", PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
                ks.ve[ks.n-1] = (unsigned char)ez;
                if (in->a & 0x10000) ks.fl[ks.n-1] = CBE_FL_FLT;   // ★ 부동 원소 표식
                else if ((in->a & 0x20000) && ez < 8) ks.fl[ks.n-1] = CBE_FL_SGN;   // ★ 부호 있는 원소 표식
                break;
            }
            case IRW_SCOPY: {
                // ★★ 2026-10-31 (W-20261031-1610) — 내용 복사(겹쳐도 옳게): 두 쪽의 **바이트 수**가 같아야 한다(태그 경로 lw_scopy · VM 과 같은 뜻).
                //   바이트 수 = 원소 수 × 폭 — 폭은 슬롯이 안다(슬라이스 ve · 구조체 배열 배치 크기 · 줄 바이트).
                unsigned w_[2];
                for (int z = 0; z < 2; z++) {
                    kind_t kk_ = ks.k[ks.n - 1 - z];
                    w_[z] = kk_ >= K_SVIEW ? (unsigned)ir->structs[kk_ - K_SVIEW].total : kk_ == K_ROWS ? (unsigned)ks.vn[ks.n - 1 - z]
                          : (ks.ve[ks.n - 1 - z] ? (unsigned)ks.ve[ks.n - 1 - z] : 1u);
                }
                low_fpf(out, "    {{ lw_sl s_ = ss[--ssp], d_ = ss[--ssp]; size_t sb_ = s_.n * {}u, db_ = d_.n * {}u;\n"
                             "      if (LW_UNLIKELY(sb_ != db_)) lw_panic(\"copy: the two slices are not the same length\");\n"
                             "      memmove((void *)d_.p, s_.p, db_); st[sp++] = 0; }}\n", PROVEN_ARG((unsigned)(w_[0])), PROVEN_ARG((unsigned)(w_[1])));
                ks.n -= 2; ks.o[ks.n] = -1; ks.k[ks.n] = K_INT; ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0; ks.n++;
                break;
            }
            case IRW_XCHK: {
                // ★★★ REQ-0036 — 두 조각의 **바이트 자리**를 견준다(태그 경로 lw_xchk · VM 과 같은 뜻). 바이트 수 = 원소 수 × 폭 —
                //   폭은 슬롯이 안다(슬라이스 ve · 구조체 배열 배치 크기 · 줄 바이트 · 뷰는 바이트).
                unsigned w_[2];
                for (int z = 0; z < 2; z++) {
                    kind_t kk_ = ks.k[ks.n - 1 - z];
                    w_[z] = kk_ >= K_SVIEW ? (unsigned)ir->structs[kk_ - K_SVIEW].total : kk_ >= K_VIEW ? 1u
                          : kk_ == K_ROWS ? (unsigned)ks.vn[ks.n - 1 - z] : (ks.ve[ks.n - 1 - z] ? (unsigned)ks.ve[ks.n - 1 - z] : 1u);
                }
                low_fpf(out, "    {{ lw_sl y_ = ss[--ssp], x_ = ss[--ssp];"
                             " lw_xchk_b((uintptr_t)x_.p, x_.n * {}u, (uintptr_t)y_.p, y_.n * {}u, {}); st[sp++] = 0; }}\n",
                        PROVEN_ARG((unsigned)(w_[1])), PROVEN_ARG((unsigned)(w_[0])), PROVEN_ARG((int)((int)in->a)));
                ks.n -= 2; ks.o[ks.n] = -1; ks.k[ks.n] = K_INT; ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0; ks.n++;
                break;
            }
            case IRW_SWAP: {
                // ★ 맞바꾸기 — 원소 크기(ve)만큼 바이트를 바꾼다. 임시 복사 없이 제자리다.
                unsigned ez = (ks.n >= 3 && ks.ve[ks.n-3]) ? ks.ve[ks.n-3] : 1;
                if (ks.n >= 3 && ks.k[ks.n-3] >= K_SVIEW) ez = (unsigned)ir->structs[ks.k[ks.n-3] - K_SVIEW].total;   // ★ 구조체 배열 — 보폭은 구조체 크기
                // ★ 구간 분석이 두 색인을 `i < len(s)` 로 증명했으면(IR_POL_PROVEN) 검사를 내지 않는다 — `index` 와 같다.
                low_puts(out, "    { long long j_ = st[--sp], i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n");
                if (!(in->a & IR_POL_PROVEN))
                    low_puts(out, "      if (LW_UNLIKELY(i_ < 0 || j_ < 0 || (unsigned long long)i_ >= s_.n || (unsigned long long)j_ >= s_.n))"
                          " lw_panic(\"swap index out of bounds\");\n");
                low_fpf(out, "      unsigned char *a_ = (unsigned char *)s_.p + (size_t)i_ * {}u;\n"
                             "      unsigned char *b_ = (unsigned char *)s_.p + (size_t)j_ * {}u;\n"
                             "      unsigned char t_[{}u]; memcpy(t_, a_, {}u); memmove(a_, b_, {}u); memcpy(b_, t_, {}u); }}\n",
                        PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
                // ★★ 바이트를 하나씩 바꾸던 고리를 크기 고정 복사로 바꿨다 (2026-10-03). a_ 와 b_ 는 같을 수
                //   있어서(i = j) gcc 가 그 고리를 낱말 하나로 합치지 못했다 — 8바이트 원소 맞바꾸기가 바이트
                //   읽기·쓰기 16번이었고, 퀵정렬이 손으로 쓴 맞바꾸기보다 ×2.6 느렸다(같은 세션 실측).
                //   memmove 가 i = j 를 바르게 다루고, 상수 크기라 gcc 가 낱말 읽기·쓰기로 접는다.
                low_puts(out, "    st[sp++] = 0;\n");   // ★ 뒤따르는 drop 과 짝을 맞춘다
                break;
            }
            case IRW_SUBSLICE: {
                // ★ 부분 슬라이스는 **포인터 산술**이다 — 복사가 아니다.
                //   ★★ 원소 폭을 곱한다(`.n` 은 원소 수, 포인터는 바이트) — 색인과 같은 규약.
                const bool svw_ = ks.k[ks.n-3] >= K_SVIEW;   // 구조체 원소 — 보폭은 배치의 크기(종류 실행과 짝)
                const bool vw_ = ks.k[ks.n-3] >= K_VIEW && !svw_;   // ★ 2026-11-03 — 그림자의 뷰 → 바이트 슬라이스(종류 실행과 짝)
                int sez = svw_ ? (int)ir->structs[ks.k[ks.n-3] - K_SVIEW].total : vw_ ? 1 : (int)ks.ve[ks.n-3]; if (sez <= 0) sez = 1;
                low_puts(out, "    { long long hi_ = st[--sp], lo_ = st[--sp]; lw_sl s_ = ss[ssp-1];\n"
                      "      if (LW_UNLIKELY(lo_ < 0 || hi_ < lo_ || (unsigned long long)hi_ > s_.n))"
                      " lw_panic(\"subslice out of bounds\");\n");
                if (sez == 1)
                    low_puts(out, "      ss[ssp-1].p = s_.p + lo_; ss[ssp-1].n = (size_t)(hi_ - lo_); }\n");
                else
                    low_fpf(out, "      ss[ssp-1].p = s_.p + (size_t)lo_ * {};"
                                 " ss[ssp-1].n = (size_t)(hi_ - lo_); }}\n", PROVEN_ARG((int)(sez)));
                ks.n -= 2; if (!svw_) ks.k[ks.n-1] = K_SL; if (vw_) { ks.ve[ks.n-1] = 1; ks.vn[ks.n-1] = 0; ks.fl[ks.n-1] = 0; } ks.o[ks.n-1] = -1; break;
            }
            case IRW_BAND: case IRW_BOR: case IRW_BXOR:
            case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
            case IRW_ROTL: case IRW_ROTR: case IRW_CLMULLO: case IRW_CLMULHI: case IRW_MULHI: {
                if (ks.n >= 2 && ks.k[ks.n-1] == K_VEC && ks.k[ks.n-2] == K_VEC) {   // ★ 2026-11-25 (RFC-0157 §8-17) — 레인마다(태그 경로 lw_vbit2 와 같다)
                    const int ln = (int)ks.vn[ks.n-1], ez = (int)ks.ve[ks.n-1];
                    const char *m_ = lw_vmem((unsigned)ez);
                    const char *si_ = ez == 1 ? "int8_t" : ez == 2 ? "int16_t" : ez == 4 ? "int32_t" : "int64_t";
                    if (in->w == IRW_WSHL) {
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = vs[vsp-1].{}[k_] << (unsigned)(vs[vsp].{}[k_] & {}u); }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(m_), proven_arg_cstr(m_), proven_arg_cstr(m_), PROVEN_ARG((int)(8 * ez - 1)));
                    } else if (in->w == IRW_WSHR && ks.fl[ks.n-1] == CBE_FL_SGN) {   // 부호 있는 레인 — 산술 시프트
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = ({}_t)(({})vs[vsp-1].{}[k_] >> (unsigned)(vs[vsp].{}[k_] & {}u)); }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(m_), proven_arg_cstr(ez == 1 ? "uint8" : ez == 2 ? "uint16" : ez == 4 ? "uint32" : "uint64"),
                                proven_arg_cstr(si_), proven_arg_cstr(m_), proven_arg_cstr(m_), PROVEN_ARG((int)(8 * ez - 1)));
                    } else if (in->w == IRW_WSHR) {
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = vs[vsp-1].{}[k_] >> (unsigned)(vs[vsp].{}[k_] & {}u); }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(m_), proven_arg_cstr(m_), proven_arg_cstr(m_), PROVEN_ARG((int)(8 * ez - 1)));
                    } else {
                        const char *o_ = in->w == IRW_BAND ? "&" : in->w == IRW_BOR ? "|" : "^";
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = vs[vsp-1].{}[k_] {} vs[vsp].{}[k_]; }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(m_), proven_arg_cstr(m_), proven_arg_cstr(o_), proven_arg_cstr(m_));
                    }
                    break;
                }
                if (ks.n >= 2 && ks.k[ks.n-1] == K_MASK && ks.k[ks.n-2] == K_MASK) {   // ★ 2026-12-29 (정본 §6.2.11 (3c)) — `st[]` 위의 비트마스크 둘
                    low_fpf(out, "    st[sp-2] = st[sp-2] {} st[sp-1]; sp--;\n", proven_arg_cstr(in->w == IRW_BAND ? "&" : in->w == IRW_BOR ? "|" : "^"));
                    break;
                }
                int op2 = in->w == IRW_BAND ? 0 : in->w == IRW_BOR ? 1 : in->w == IRW_BXOR ? 2
                        : in->w == IRW_SHL ? 3 : in->w == IRW_SHR ? 4 : in->w == IRW_WSHL ? 5
                        : in->w == IRW_WSHR ? 6 : in->w == IRW_ROTL ? 7
                        : in->w == IRW_CLMULLO ? 9 : in->w == IRW_CLMULHI ? 10 : in->w == IRW_MULHI ? 11 : 8;
                low_fpf(out, "    st[sp-2] = lw_bit2({}, {}, st[sp-2], st[sp-1]); sp--;\n",
                        PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(op2)));
                break;
            }
            case IRW_BNOT: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP: {
                if (in->w == IRW_BNOT && ks.n >= 1 && ks.k[ks.n-1] == K_MASK) {   // ★ 2026-12-29 — 있는 레인의 비트만 뒤집는다
                    const unsigned ln_ = ks.vn[ks.n-1];
                    low_fpf(out, "    st[sp-1] = (long long)(~(unsigned long long)st[sp-1] & {}ull);\n",
                            PROVEN_ARG((unsigned long long)(ln_ >= 64 ? ~0ull : ((1ull << ln_) - 1))));
                    break;
                }
                if (in->w == IRW_BNOT && ks.n >= 1 && ks.k[ks.n-1] == K_VEC) {   // ★ 2026-11-25 (RFC-0157 §8-17) — 레인마다
                    const char *m_ = lw_vmem((unsigned)ks.ve[ks.n-1]);
                    low_fpf(out, "    {{ for (int k_ = 0; k_ < {}; k_++) vs[vsp-1].{}[k_] = ~vs[vsp-1].{}[k_]; }}\n",
                            PROVEN_ARG((int)(ks.vn[ks.n-1])), proven_arg_cstr(m_), proven_arg_cstr(m_));
                    break;
                }
                int op1 = in->w == IRW_BNOT ? 0 : in->w == IRW_POPCNT ? 1 : in->w == IRW_CLZ ? 2
                        : in->w == IRW_CTZ ? 3 : 4;
                low_fpf(out, "    st[sp-1] = lw_bit1({}, {}, st[sp-1]);\n", PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(op1)));
                break;
            }
            // ★★★ **level-3 atomic** (RFC-0018) — 슬라이스는 ss[], 인덱스/값은 st[].
            //   esz 는 슬롯의 ve[](구조체 슬라이스면 stride, 아니면 원소 폭). 기본 8.
            case IRW_ALOAD: {
                int e = (int)ks.ve[ks.n-2]; if (e <= 0) e = 8;
                int mo = (int)(in->a & 7);
                low_fpf(out, "    {{ long long i_=st[--sp]; lw_sl s_=ss[--ssp]; if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n)) lw_panic(\"atomic index out of bounds\");"
                             " st[sp++]=lw_at_rmw((unsigned char*)s_.p,i_,{},0,0,{}); }}\n", PROVEN_ARG((int)(e)), PROVEN_ARG((int)(mo)));
                break;
            }
            case IRW_ASTORE: case IRW_AADD: case IRW_ASUB: case IRW_AAND:
            case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: {
                int op2 = in->w==IRW_ASTORE?1:in->w==IRW_AADD?2:in->w==IRW_ASUB?3:in->w==IRW_AAND?4
                        :in->w==IRW_AOR?5:in->w==IRW_AXOR?6:7;
                int e = (int)ks.ve[ks.n-3]; if (e <= 0) e = 8;
                int mo = (int)(in->a & 7);
                low_fpf(out, "    {{ long long v_=st[--sp], i_=st[--sp]; lw_sl s_=ss[--ssp]; if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n)) lw_panic(\"atomic index out of bounds\");"
                             " st[sp++]=lw_at_rmw((unsigned char*)s_.p,i_,{},{},v_,{}); }}\n", PROVEN_ARG((int)(e)), PROVEN_ARG((int)(op2)), PROVEN_ARG((int)(mo)));
                break;
            }
            case IRW_ACAS: {
                int e = (int)ks.ve[ks.n-4]; if (e <= 0) e = 8;
                int mo = (int)(in->a & 7);
                low_fpf(out, "    {{ long long d_=st[--sp], x_=st[--sp], i_=st[--sp]; lw_sl s_=ss[--ssp]; if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ >= s_.n)) lw_panic(\"atomic index out of bounds\");"
                             " st[sp++]=lw_at_cas((unsigned char*)s_.p,i_,{},x_,d_,{}); }}\n", PROVEN_ARG((int)(e)), PROVEN_ARG((int)(mo)));
                break;
            }
            case IRW_AFENCE: case IRW_SFENCE:
                // ★★★★★ **fence 도 자리 하나를 민다** (2026-08-07).
                //   이 IR 의 규약은 *"모든 op 은 무언가를 민다"* 이고, 문장 자리에서는 호출자가
                //   `IRW_DROP` 으로 그것을 버린다. `AFENCE` 만 **아무것도 안 밀었다** ⇒
                //   문장으로 쓰면 네이티브가 밀지도 않은 것을 빼서 **스택이 한 칸 어긋났다**
                //   (실측: `atomic_store 21 · fence · atomic_load` 가 VM 21 · 네이티브 **0**).
                //   ☞ VM 은 `case IRW_DROP: if (sp) sp--;` 로 **가드가 있어 견뎠다** — 그
                //     가드가 불균형을 **가리고 있었다.** 두 뒤끝이 같은 IR 을 다르게 견디면,
                //     견디는 쪽이 결함을 숨긴다.
                low_fpf(out, (in->w == IRW_SFENCE) ? "    atomic_signal_fence(lw_mo({}));\n" : "    atomic_thread_fence(lw_mo({}));\n", PROVEN_ARG((int)((int)(in->a & 7))));
                low_puts(out, "    st[sp++] = 0;\n");
                break;
            case IRW_BITCAST: {
                if (ks.k[ks.n-1] == K_VEC) {   // ★ 2026-11-25 (RFC-0157 §8-18) — 레인 0 이 가장 아랫 비트. 레인 하나의 자리는 늘 64 미만이다(합이 8 바이트 이하)
                    const int ln = (int)ks.vn[ks.n-1], ez = (int)ks.ve[ks.n-1];
                    low_fpf(out, "    {{ vsp--; unsigned long long b_ = 0; for (int k_ = 0; k_ < {}; k_++) b_ |= (unsigned long long)vs[vsp].{}[k_] << ({} * k_);\n"
                                 "      st[sp++] = (long long)b_; }}\n", PROVEN_ARG((int)ln), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(8 * ez)));
                    break;
                }
                bool out_f = (in->a & 0x10000) != 0;
                bool in_f  = (ks.k[ks.n-1] == K_FLT);
                if (in_f && out_f) { /* f64→f64: 항등 (폭 안 바꿈) */ }
                else if (in_f && !out_f) {
                    low_fpf(out, "    st[sp++] = lw_bitcast_fi({}, fs[--fsp]);\n", PROVEN_ARG((long long)((long long)in->a)));
                    ks.k[ks.n-1] = K_INT;
                } else if (!in_f && out_f) {
                    low_fpf(out, "    fs[fsp++] = lw_bitcast_if({}, st[--sp]);\n", PROVEN_ARG((long long)((long long)in->a)));
                    ks.k[ks.n-1] = K_FLT;
                } else {
                    low_fpf(out, "    st[sp-1] = lw_bitcast_ii({}, st[sp-1]);\n", PROVEN_ARG((long long)((long long)in->a)));
                }
                break;
            }
            case IRW_SNEW:
                // ★ 새 스택 — 집(홈 지역)은 바로 다음 STORE 가 정한다. 여기선 용량 상한만 본다.
                //   선언 capacity 는 값-스택에 남겨 STORE 가 scap[집] 에 정착시킨다(VM 과 대칭).
                low_fpf(out, "    if (LW_UNLIKELY(st[sp-1] > {})) lw_panic(\"stack capacity exceeded\");\n",
                             PROVEN_ARG((int)(K_STK_CAP)));
                break;
            case IRW_SPUSH: {
                int hs = smap[ks.o[ks.n-2]];
                low_fpf(out, "    {{ long long x_ = st[--sp]; sp--;"
                             " if (LW_UNLIKELY(sn[{}] >= scap[{}])) lw_panic(\"stack capacity exceeded\");"
                             " sstk[{}][sn[{}]++] = x_; st[sp++] = 0; }}\n", PROVEN_ARG((int)(hs)), PROVEN_ARG((int)(hs)), PROVEN_ARG((int)(hs)), PROVEN_ARG((int)(hs)));
                break;
            }
            case IRW_SPOP_INTO: {
                int hs = smap[ks.o[ks.n-1]];
                low_fpf(out, "    {{ sp--; if (sn[{}] == 0) st[sp++] = 0;"
                             " else {{ loc[{}] = sstk[{}][--sn[{}]]; st[sp++] = 1; }} }}\n",
                        PROVEN_ARG((int)(hs)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(hs)), PROVEN_ARG((int)(hs)));
                break;
            }
            case IRW_ENCODE: {
                int sx = (int)(in->a & 0xffff);
                const low_ir_struct_t *S = &ir->structs[sx];
                if (S->canon) {
                    // ★★ 2026-11-18 (W-20261118-2346) — **정규 바이트를 칸마다 적는다**(태그 길의 lw_encode 와 같은 뜻): 틈 없이 · 리틀엔디언 ·
                    //   부동의 −0 은 +0 · NaN 은 한 꼴. 레코드는 원래 구조체의 배치 바이트다 — `be` 칸은 뒤집어 옮긴다.
                    const int o_ = cbe_canon_src(ir, sx);
                    const low_ir_struct_t *R = &ir->structs[o_ < 0 ? sx : o_];
                    low_fpf(out, "    {{ unsigned char *e_ = encb[{}]; const unsigned char *r_ = rs[--rsp];\n", PROVEN_ARG((int)(encn)));
                    for (proven_size_t q = 0; q < S->nf; q++) {
                        const unsigned z = S->f[q].size, co = S->f[q].off, ro = R->f[q].off;
                        if (R->f[q].be) low_fpf(out, "      for (int k_ = 0; k_ < {}; k_++) e_[{} + k_] = r_[{} + {} - 1 - k_];\n", PROVEN_ARG(z), PROVEN_ARG(co), PROVEN_ARG(ro), PROVEN_ARG(z));
                        else low_fpf(out, "      memcpy(e_ + {}, r_ + {}, {});\n", PROVEN_ARG(co), PROVEN_ARG(ro), PROVEN_ARG(z));
                        if (S->f[q].flt && z == 4)
                            low_fpf(out, "      {{ unsigned long long x_ = lw_ld_le(e_ + {}, 4); if ((x_ & 0x7f800000ull) == 0x7f800000ull && (x_ & 0x7fffffull)) x_ = 0x7fc00000ull;"
                                         " else if (x_ == 0x80000000ull) x_ = 0; for (int k_ = 0; k_ < 4; k_++) e_[{} + k_] = (unsigned char)(x_ >> (8 * k_)); }}\n", PROVEN_ARG(co), PROVEN_ARG(co));
                        else if (S->f[q].flt && z == 8)
                            low_fpf(out, "      {{ unsigned long long x_ = lw_ld_le(e_ + {}, 8); if ((x_ & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (x_ & 0xfffffffffffffull)) x_ = 0x7ff8000000000000ull;"
                                         " else if (x_ == 0x8000000000000000ull) x_ = 0; for (int k_ = 0; k_ < 8; k_++) e_[{} + k_] = (unsigned char)(x_ >> (8 * k_)); }}\n", PROVEN_ARG(co), PROVEN_ARG(co));
                    }
                    low_fpf(out, "      ss[ssp].p = e_; ss[ssp].n = {}; ssp++; }}\n", PROVEN_ARG((unsigned)((unsigned)S->total)));
                    encn++;
                    ks.k[ks.n-1] = K_SL; ks.o[ks.n-1] = -1; ks.ve[ks.n-1] = 1;
                    break;
                }
                // ★★★★ **encode 도 구간 복사 하나가 됐다** (2026-08-03 — 표현 통합).
                //   레코드가 이미 그 타입의 **바이트 레이아웃**이므로, 직렬화할 것이 없다.
                //   그전에는 필드마다 슬롯에서 꺼내 바이트로 흩뿌렸다 — 같은 값을 두 표현
                //   사이에서 옮기는 일이었고, 표현이 하나가 되면서 그 일 자체가 사라졌다.
                low_fpf(out, "    {{ unsigned char *e_ = encb[{}]; rsp--;\n", PROVEN_ARG((int)(encn)));
                low_fpf(out, "      memcpy(e_, rs[rsp], {});\n", PROVEN_ARG((unsigned)((unsigned)S->total)));
                low_fpf(out, "      ss[ssp].p = e_; ss[ssp].n = {}; ssp++; }}\n", PROVEN_ARG((unsigned)((unsigned)S->total)));
                encn++;
                // ★ encode 결과는 **바이트 슬라이스** → ve=1. 시뮬레이터(2217)는 박는데 이미터가 빠뜨려,
                //   이 슬롯에 앞서 있던 `slice u64`(ve=8)의 원소폭을 물려받아 뒤 op 인자에서 n*=8 로
                //   길이가 뻥튀기됐다(VM≠native: blen(encode …) 이 2 대신 16). IRW_STR(3604)과 같은 부류.
                ks.k[ks.n-1] = K_SL; ks.o[ks.n-1] = -1; ks.ve[ks.n-1] = 1;
                break;
            }
            case IRW_REF: case IRW_MREF:
                // ★★★ 참조는 **이름**이다 — 실을 값이 없다. 대상은 종류가 기억한다.
                low_puts(out, "    /* ref: a name for a local — nothing to load */\n");
                break;
            case IRW_DEREF:
                low_fpf(out, "    st[sp++] = loc[{}];\n", PROVEN_ARG((int)((int)ks.o[ks.n-1])));
                break;
            case IRW_SPLAT: {
                // ★ splat — 한 값이 모든 레인에.
                int ln = (int)((in->a >> 8) & 0xff);
                if (in->a & 0x10000) {
                    // ★ 부동 splat — f64 스택 값을 원소 폭 비트로 눌러 모든 레인에.
                    int ez = (int)(in->a & 0xff);
                    g_vspush++; low_puts(out, "@@VSG@@");
                    low_fpf(out, "    {{ unsigned long long x_ = lw_f2b(fs[--fsp], {});"
                                 " for (int k_ = 0; k_ < {}; k_++) vs[vsp].{}[k_] = x_; vsp++; }}\n",
                            PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)ez)));
                } else {
                    g_vspush++; low_puts(out, "@@VSG@@");
                    low_fpf(out, "    {{ unsigned long long x_ = (unsigned long long)st[--sp];"
                                 " for (int k_ = 0; k_ < {}; k_++) vs[vsp].{}[k_] = x_; vsp++; }}\n",
                            PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)(in->a & 0xff))));
                }
                break;
            }
            case IRW_VLOAD: {
                // ★★★ **벡터 적재 = 레인만큼의 로드.** 태그 경로는 여기서 **32칸짜리 벡터 풀**을
                //   쓴다 — **여섯 번째 유한 풀**이다. 여기서는 프레임의 배열이다.
                int ln = (int)((in->a >> 8) & 0xff), ez = (int)(in->a & 0xff);
                int dz = cbe_def_esz(d) > 0 ? cbe_def_esz(d) : 1;
                // ★★★★★ **증명됐으면 재지 않는다** (2026-08-16, WO-0056 P2 · RFC-0053).
                //   구간 분석이 `i ≥ 0 ∧ i + L ≤ len(s)` 를 증명하면 IR 에 `IR_POL_PROVEN` 이
                //   붙는다 — `index` 가 이미 그렇게 하고 있었고, 벡터 경로만 못 받고 있었다.
                //   ★ 증명이 안 서면 검사는 **그대로 남는다**: 빌드 모드로 끄는 것이 아니다
                //     (RFC-0052 P3 — 모드가 아니라 계약이 증명하면 제거).
                const bool vproven = (in->a & IR_POL_PROVEN) != 0;
                char vchk[128];
                if (vproven) vchk[0] = 0;
                else low_bfmt(vchk, sizeof vchk,
                              "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ + {} > limit_))"
                              " lw_panic(\"vector load out of bounds\");\n", PROVEN_ARG((int)(ln)));
                g_vspush++; low_puts(out, "@@VSG@@");
                const bool vbyte_ = ks.ve[ks.n-2] <= 1 && ks.fl[ks.n-2] == 0 && ez > 1;   // ★ 2026-11-01 — 종류 실행과 같다
                char vlim[48]; if (vbyte_) low_bfmt(vlim, sizeof vlim, " limit_ /= {};", PROVEN_ARG((int)(ez))); else vlim[0] = 0;
                low_fpf(out, "    {{ long long i_ = st[--sp]; lw_sl s_ = ss[--ssp];\n"
                             "      size_t limit_ = s_.n; (void)limit_;{}\n"
                             "{}"
                             // ★★★ **레인마다 바이트를 세지 않는다** (2026-08-02 실측 수리).
                             //   전에는 레인마다 `for (b_ = esz; b_--;) x_ = (x_<<8)|p_[b_]` 였다 —
                             //   4레인 u32 로드 하나가 **바이트 16번 + 시프트**였다. 그래서
                             //   명시적 벡터 커널이 **평범한 스칼라 C 보다 ×16.29 느렸다**
                             //   (내적 1M: C 0.546ms · LOW 8.886ms). 2026-07-29 에 스칼라 원소
                             //   읽기는 `lw_ld_le`(LE 호스트에선 memcpy 하나)로 고쳤는데
                             //   **벡터 경로만 그 수리를 못 받았다** — 같은 결함이 두 곳에 있었고
                             //   한 곳만 고쳐졌다. 리틀엔디언 표현은 규범(RFC-0025)이고 바꾸지
                             //   않는다; 바꾸는 것은 **그 값을 얻는 방법**뿐이다.
                             // ★★ 그리고 **레인이 제 폭에 담기면서**(RFC-0040 §9) 대상 배열이
                             //   원본과 **같은 레이아웃**이 됐다.
                             //
                             // ★★★★ **그런데 "컴파일러가 통째로 접는다" 는 틀렸다** (2026-08-16 실측).
                             //   여기 있던 주석이 그렇게 적어 두었지만, 디스어셈블을 보면 GCC 는
                             //   레인별 4바이트 memcpy 를 **연속한 16바이트 로드로 보지 못한다**:
                             //   `movd` 넷 + `punpcklqdq` 둘 + `shufps` 하나로 벡터를 **조립한다**.
                             //   ⇒ 그 조립이 simd 내적의 **29%** 였다(1.010 → 0.719 ms).
                             //   *경고를 적는 것과 지키는 것이 다르듯, 최적화를 기대하는 것과
                             //    최적화가 일어나는 것도 다르다 — 재기 전에는 모른다.*
                             //
                             //   ⇒ 리틀엔디안에서는 **통째로 옮긴다**. 레인 배치가 메모리 배치와
                             //   같으므로 `memcpy` 한 번이 위 루프와 **바이트가 동일**하다. 빅엔디안
                             //   에서는 옛 길 그대로다 — `lw_ld_le` 와 **똑같은 갈림**이고, 그래서
                             //   어디서 컴파일해도 답이 같다(RFC-0025 는 표현의 규범이지 *얻는
                             //   방법*의 규범이 아니다). 벗어난 레인 자리는 두 길 모두 안 건드린다.
                             "#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__\n"
                             "      memcpy(vs[vsp].u8, s_.p + (size_t)i_ * {}, {});\n"
                             "#else\n"
                             "      for (int k_ = 0; k_ < {}; k_++)\n"
                             "        vs[vsp].{}[k_] = lw_ld_le(s_.p + ((size_t)i_ + (size_t)k_) * {}, {});\n"
                             "#endif\n"
                             "      vsp++; }}\n",
                        proven_arg_cstr(vlim),
                        proven_arg_cstr(vchk),
                        PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ln * ez)), PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
                (void)dz;
                break;
            }
            case IRW_VSTORE: {
                // ★★★ **`VLOAD` 의 거울** (2026-08-17, SIMD-0001). 레인/폭은 벡터가 실어 온다.
                //   여기가 없어서 벡터를 쓰는 op 은 통째로 태그 경로였다.
                int ln = (int)ks.vn[ks.n-1], ez = (int)ks.ve[ks.n-1];
                if (ez <= 0) ez = 1;
                // ★ 증명됐으면 재지 않는다 — 읽기와 **같은 여백 규칙**(RFC-0053 부록 B).
                //   ☞ 쓰기는 읽기보다 위험하다(남의 바이트를 밟는다). 그래서 증명이 **안 서면**
                //     검사는 그대로 남고, 그 두 짝을 골든이 증인으로 잡는다.
                const bool sproven = (in->a & IR_POL_PROVEN) != 0;
                char schk[128];
                if (sproven) schk[0] = 0;
                else low_bfmt(schk, sizeof schk,
                              "      if (LW_UNLIKELY(i_ < 0 || (unsigned long long)i_ + {} > limit_))"
                              " lw_panic(\"vector store out of bounds\");\n", PROVEN_ARG((int)(ln)));
                const bool vsbyte_ = ks.ve[ks.n-3] <= 1 && ks.fl[ks.n-3] == 0 && ez > 1;   // ★ 2026-11-01 — 바이트 슬라이스(종류 실행과 같다)
                low_fpf(out, "    {{ lw_v v_ = vs[--vsp]; long long i_ = st[--sp];"
                             " lw_sl s_ = ss[--ssp];\n"
                             "      size_t limit_ = s_.n{}; (void)limit_;\n"
                             "{}"
                             // 리틀엔디안이면 레인 배치가 메모리 배치와 같다 ⇒ 바이트가 동일하다.
                             "#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__\n"
                             "      memcpy((unsigned char *)s_.p + (size_t)i_ * {}, v_.u8, {});\n"
                             "#else\n"
                             "      for (int k_ = 0; k_ < {}; k_++)\n"
                             "        lw_st_le((unsigned char *)s_.p + ((size_t)i_ + (size_t)k_) * {},"
                             " {}, (unsigned long long)v_.{}[k_]);\n"
                             "#endif\n"
                             "    }}\n"
                             // ★ 그리고 **0 을 남긴다** — 뒤에 `drop` 이 온다(위 시뮬레이터 주석).
                             "    st[sp++] = 0;\n",
                        proven_arg_cstr(vsbyte_ ? (ez == 2 ? " / 2" : ez == 4 ? " / 4" : " / 8") : ""), proven_arg_cstr(schk), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ln * ez)), PROVEN_ARG((int)(ln)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), proven_arg_cstr(lw_vmem((unsigned)ez)));
                break;
            }
            case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX: {
                int ln = (int)ks.vn[ks.n-1];
                if (ks.fl[ks.n-1] == CBE_FL_FLT) {
                    // ★★★ **부동 벡터 축약 → f64.** 레인 비트를 double 로 보고 접는다.
                    int ez = (int)ks.ve[ks.n-1]; if (ez != 4 && ez != 8) ez = 4;
                    const char *finit = in->w == IRW_RMUL ? "1.0" : "0.0";
                    low_fpf(out, "    {{ vsp--; double a_ = {};\n"
                                 "      for (int k_ = 0; k_ < {}; k_++) {{ double x_ = lw_b2f(vs[vsp].{}[k_], {});\n",
                            proven_arg_cstr((in->w == IRW_RMIN || in->w == IRW_RMAX) ? "0.0" : finit), PROVEN_ARG((int)(ln)),
                            proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(ez)));
                    if (in->w == IRW_RADD) low_puts(out, "        a_ += x_;");
                    else if (in->w == IRW_RMUL) low_puts(out, "        a_ *= x_;");
                    else if (in->w == IRW_RMIN) low_puts(out, "        if (k_ == 0 || x_ < a_) a_ = x_;");
                    else low_puts(out, "        if (k_ == 0 || x_ > a_) a_ = x_;");
                    low_puts(out, " }\n      fs[fsp++] = a_; }\n");
                    ks.k[ks.n-1] = K_FLT; ks.o[ks.n-1] = -1; ks.fl[ks.n-1] = 0;
                    break;
                }
                if (ks.fl[ks.n-1] == CBE_FL_SGN) {
                    // ★★ 2026-11-01 (W-20261101-1828) — 부호 있는 레인: 부호를 늘려 접는다 · 합 · 곱이 레인 타입에 안 들어가면 멈춘다(VM 과 같다).
                    const int ez_ = (int)ks.ve[ks.n-1];
                    const char *rm_ = lw_vmem((unsigned)ez_), *sc_ = ez_ == 1 ? "int8_t" : ez_ == 2 ? "int16_t" : ez_ == 4 ? "int32_t" : "int64_t";
                    low_fpf(out, "    {{ long long a_ = {}; vsp--;\n      for (int k_ = 0; k_ < {}; k_++) {{ long long x_ = (long long)({})vs[vsp].{}[k_];\n",
                            proven_arg_cstr(in->w == IRW_RMUL ? "1" : "0"), PROVEN_ARG((int)(ln)), proven_arg_cstr(sc_), proven_arg_cstr(rm_));
                    if (in->w == IRW_RMIN) low_puts(out, "        if (k_ == 0 || x_ < a_) a_ = x_; }\n");
                    else if (in->w == IRW_RMAX) low_puts(out, "        if (k_ == 0 || x_ > a_) a_ = x_; }\n");
                    else {
                        const unsigned bw_ = (unsigned)ez_ * 8u;
                        char rng_[96] = "";
                        if (bw_ < 64) low_bfmt(rng_, sizeof rng_, " || a_ < -(1ll << {}) || a_ > (1ll << {}) - 1", PROVEN_ARG((unsigned)(bw_ - 1)), PROVEN_ARG((unsigned)(bw_ - 1)));
                        low_fpf(out, "        if (__builtin_{}_overflow(a_, x_, &a_){}) lw_panic(\"integer overflow at the declared width\"); }}\n",
                                proven_arg_cstr(in->w == IRW_RADD ? "add" : "mul"), proven_arg_cstr(rng_));
                    }
                    low_puts(out, "      st[sp++] = a_; }\n");
                    ks.k[ks.n-1] = K_INT; ks.o[ks.n-1] = -1; ks.fl[ks.n-1] = 0;
                    break;
                }
                const char *init = in->w == IRW_RMUL ? "1ull"
                                 : in->w == IRW_RMIN ? "~0ull" : "0ull";
                const char *rm = lw_vmem((unsigned)ks.ve[ks.n-1]);
                low_fpf(out, "    {{ unsigned long long a_ = {}; vsp--;\n", proven_arg_cstr(init));
                // ★ 결과의 타입은 레인의 타입이다(정본 §6.3.7 (2)) — 합 · 곱이 그 폭에 안 들어가면 멈춘다(VM 과 같다)
                if (in->w == IRW_RADD || in->w == IRW_RMUL) {
                    unsigned bw = (unsigned)ks.ve[ks.n-1] * 8u;
                    low_fpf(out, "      for (int k_ = 0; k_ < {}; k_++) {{ if (__builtin_{}_overflow(a_, (unsigned long long)vs[vsp].{}[k_], &a_){}) lw_panic(\"integer overflow at the declared width\"); }}\n",
                            PROVEN_ARG((int)(ln)), proven_arg_cstr(in->w == IRW_RADD ? "add" : "mul"), proven_arg_cstr(rm), proven_arg_cstr(bw < 64 ? (bw == 8 ? " || (a_ >> 8)" : bw == 16 ? " || (a_ >> 16)" : " || (a_ >> 32)") : ""));
                }
                else if (in->w == IRW_RMIN)
                    low_fpf(out, "      for (int k_ = 0; k_ < {}; k_++) if (vs[vsp].{}[k_] < a_) a_ = vs[vsp].{}[k_];\n", PROVEN_ARG((int)(ln)), proven_arg_cstr(rm), proven_arg_cstr(rm));
                else
                    low_fpf(out, "      for (int k_ = 0; k_ < {}; k_++) if (vs[vsp].{}[k_] > a_) a_ = vs[vsp].{}[k_];\n", PROVEN_ARG((int)(ln)), proven_arg_cstr(rm), proven_arg_cstr(rm));
                low_puts(out, "      st[sp++] = (long long)a_; }\n");
                ks.k[ks.n-1] = K_INT; ks.o[ks.n-1] = -1;
                break;
            }
            case IRW_MANY: case IRW_MALL: {
                int ln = (int)ks.vn[ks.n-1];
                if (in->w == IRW_MANY)
                    low_puts(out, "    st[sp-1] = (st[sp-1] != 0);\n");
                else
                    low_fpf(out, "    st[sp-1] = ((st[sp-1] & ((1ll << {}) - 1))"
                                 " == ((1ll << {}) - 1));\n", PROVEN_ARG((int)(ln)), PROVEN_ARG((int)(ln)));
                break;
            }
            case IRW_UNM:
                // ★ 수치 프렐류드 — 정수와 f64 가 **정적으로 갈린다**(태그 디스패치가 없다).
                if (ks.k[ks.n-1] == K_VEC) {   // ★ 2026-11-03 (W-20261103-2113) — 레인마다(lw_vun 과 같다): 부동은 libm · 정수 abs 는 감는다(D8) · 정수 floor/ceil 은 항등
                    const int ln_ = (int)ks.vn[ks.n-1], ez_ = (int)ks.ve[ks.n-1], sel_ = (int)(in->a & 0xf); const char *m_ = lw_vmem((unsigned)ez_);
                    if (ks.fl[ks.n-1] == CBE_FL_FLT) {
                        const char *fn_ = sel_ == 0 ? "sqrt" : sel_ == 1 ? "fabs" : sel_ == 2 ? "floor" : "ceil";
                        low_fpf(out, "    for (int k_ = 0; k_ < {}; k_++) vs[vsp-1].{}[k_] = lw_f2b({}(lw_b2f(vs[vsp-1].{}[k_], {})), {});\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(m_), proven_arg_cstr(fn_), proven_arg_cstr(m_), PROVEN_ARG((int)(ez_)), PROVEN_ARG((int)(ez_)));
                    } else if (sel_ == 1 && ks.fl[ks.n-1] == CBE_FL_SGN) {
                        const char *sc_ = ez_ == 1 ? "int8_t" : ez_ == 2 ? "int16_t" : ez_ == 4 ? "int32_t" : "int64_t";
                        low_fpf(out, "    for (int k_ = 0; k_ < {}; k_++) if (({})vs[vsp-1].{}[k_] < 0) vs[vsp-1].{}[k_] = 0ull - (unsigned long long)vs[vsp-1].{}[k_];\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(sc_), proven_arg_cstr(m_), proven_arg_cstr(m_), proven_arg_cstr(m_));
                    }   // 부호 없는 abs · 정수 floor · ceil 은 그대로다
                    ks.o[ks.n-1] = -1;
                    break;
                }
                if ((in->a & 0xf) == 5 || (in->a & 0xf) == 6) {
                    // ★★★ **부동 슬라이스 축약** — sum(Neumaier 보정) / sum_fast(축차).
                    //   슬라이스는 이미 view_array 로 **원소 수**가 됐다(ss.n). 원소를 리틀엔디언
                    //   으로 읽어 lw_b2f 로 double 로 본다. VM 과 **같은 알고리즘**이다.
                    int ez = (int)ks.ve[ks.n-1]; if (ez != 4 && ez != 8) ez = 8;
                    low_fpf(out, "    {{ lw_sl s_ = ss[--ssp]; double acc_ = 0.0, comp_ = 0.0;\n"
                                 "      for (size_t k_ = 0; k_ < s_.n; k_++) {{\n"
                                 "        unsigned long long raw_ = 0; const unsigned char *pb_ = s_.p + k_ * {};\n"
                                 "        for (int b_ = {}; b_-- > 0; ) raw_ = (raw_ << 8) | pb_[b_];\n"
                                 "        double x_ = lw_b2f(raw_, {});\n", PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ez)));
                    if ((in->a & 0xf) == 6)
                        low_puts(out, "        acc_ += x_; }\n");   // 축차 — O(n·ε)
                    else
                        low_puts(out, "        double t_ = acc_ + x_;\n"
                              "        comp_ += (fabs(acc_) >= fabs(x_)) ? (acc_ - t_) + x_ : (x_ - t_) + acc_;\n"
                              "        acc_ = t_; }\n");   // Kahan-Babuška-Neumaier
                    low_fpf(out, "      fs[fsp++] = {}; }}\n", proven_arg_cstr((in->a & 0xf) == 6 ? "acc_" : "acc_ + comp_"));
                    ks.k[ks.n-1] = K_FLT; ks.o[ks.n-1] = -1; ks.fl[ks.n-1] = 0;
                } else if ((in->a & 0xf) == 4) {   // nonzero_of: 0 → none · 그 밖 → some(v)
                    low_puts(out, "    { long long v_ = st[--sp];"
                          " if (v_ == 0) { ws[wsp].v = 0; ws[wsp].tag = 2; }"
                          " else { ws[wsp].v = v_; ws[wsp].tag = 1; } wsp++; }\n");
                    ks.k[ks.n-1] = K_OPT; ks.o[ks.n-1] = -1;
                } else if (ks.k[ks.n-1] == K_FLT) {
                    // ★ 초월 함수 여섯(RFC-0090 N2)이 여기 붙는다 — libm 이 준다.
                    //   방출 C 는 이미 `-lm` 으로 링크한다(`cc file.c -lm`).
                    int sel_ = (int)(in->a & 0xf);
                    const char *fn = sel_ == 0 ? "sqrt" : sel_ == 1 ? "fabs"
                                   : sel_ == 2 ? "floor" : sel_ == 3 ? "ceil"
                                   : sel_ == 7 ? "sin" : sel_ == 8 ? "cos"
                                   : sel_ == 9 ? "exp" : sel_ == 10 ? "log"
                                   : sel_ == 11 ? "round" : "ceil";
                    low_fpf(out, "    fs[fsp-1] = {}(fs[fsp-1]);\n", proven_arg_cstr(fn));
                } else if ((in->a & 0xf) == 1) {   // abs (정수)
                    // ★ abs(폭-MIN) 은 그 폭에 안 맞는다 — 폭을 알 때만 트랩(태그 경로와 같은 규율).
                    if ((in->a & 0x200000) && (in->a & 0x400000)) {
                        int wb = (int)((in->a >> 24) & 0xff);
                        if (wb) low_fpf(out, "    if (st[sp-1] == {}ll)"
                                             " lw_panic(\"abs overflow: |MIN| does not fit the declared width\");\n",
                                        PROVEN_ARG((long long)((long long)(wb >= 64 ? INT64_MIN : -((long long)1 << (wb - 1))))));
                    }
                    low_puts(out, "    if (st[sp-1] < 0) st[sp-1] = (long long)(0ull -"
                          " (unsigned long long)st[sp-1]);\n");
                }   // floor/ceil 은 정수에서 항등이다(태그 경로와 같다)
                break;
            case IRW_BINM:
                // ★★★★ **`in->a == 1 ? "<" : ">"` 는 갈래가 둘뿐이라고 가정한다.**
                //   `pow`(3)를 더하자 그것이 조용히 **max 로 떨어졌다**: VM 은 1024,
                //   네이티브는 10 — 두 뒤끝이 갈렸다(실측으로 잡았다). 삼항의 `else` 가
                //   **나머지 전부**를 삼키는 자리는 새 갈래가 늘 때마다 거짓말이 된다.
                //   ⇒ 갈래를 이름으로 적는다.
                if (ks.k[ks.n-1] == K_VEC) {   // ★ 2026-11-03 (W-20261103-2113) — 레인마다(lw_vbinm 과 같다): 정수는 부호 표식대로 견준다
                    const int ln_ = (int)ks.vn[ks.n-1], ez_ = (int)ks.ve[ks.n-1], sel_ = (int)(in->a & 0xff); const char *m_ = lw_vmem((unsigned)ez_);
                    if (ks.fl[ks.n-1] == CBE_FL_FLT) {
                        const char *ex_ = sel_ == 0 ? "fmod(p_, q_)" : sel_ == 3 ? "pow(p_, q_)" : sel_ == 1 ? "(p_ < q_ ? p_ : q_)" : "(p_ > q_ ? p_ : q_)";
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++) {{ double p_ = lw_b2f(vs[vsp-1].{}[k_], {}), q_ = lw_b2f(vs[vsp].{}[k_], {});\n"
                                     "        vs[vsp-1].{}[k_] = lw_f2b({}, {}); }} }}\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(m_), PROVEN_ARG((int)(ez_)), proven_arg_cstr(m_), PROVEN_ARG((int)(ez_)), proven_arg_cstr(m_), proven_arg_cstr(ex_), PROVEN_ARG((int)(ez_)));
                    } else {
                        const char *sc_ = ks.fl[ks.n-1] == CBE_FL_SGN ? (ez_ == 1 ? "int8_t" : ez_ == 2 ? "int16_t" : ez_ == 4 ? "int32_t" : "int64_t") : "unsigned long long";
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++) {{ const int lt_ = ({})vs[vsp-1].{}[k_] < ({})vs[vsp].{}[k_];\n"
                                     "        if ({}lt_) vs[vsp-1].{}[k_] = vs[vsp].{}[k_]; }} }}\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(sc_), proven_arg_cstr(m_), proven_arg_cstr(sc_), proven_arg_cstr(m_), proven_arg_cstr(sel_ == 1 ? "!" : ""), proven_arg_cstr(m_), proven_arg_cstr(m_));
                    }
                    ks.n--; ks.o[ks.n-1] = -1;
                    break;
                }
                if (ks.k[ks.n-1] == K_FLT) {
                    if ((in->a & 0xff) == 0) low_puts(out, "    fs[fsp-2] = fmod(fs[fsp-2], fs[fsp-1]); fsp--;\n");
                    else if ((in->a & 0xff) == 3) low_puts(out, "    fs[fsp-2] = pow(fs[fsp-2], fs[fsp-1]); fsp--;\n");
                    else low_fpf(out, "    fs[fsp-2] = (fs[fsp-2] {} fs[fsp-1]) ? fs[fsp-2] : fs[fsp-1];"
                                      " fsp--;\n", proven_arg_cstr((in->a & 0xff) == 1 ? "<" : ">"));
                } else if ((in->a & IR_BINM_UNS) && !(in->a & IR_BINM_SGNOK))   // ★ RFC-0151 §8-9 · SGNOK = 두 값이 2^63 아래(RFC-0150 §8-42) — 부호 없는 정수는 부호 없이 견준다(u64 의 위쪽 절반)
                    low_fpf(out, "    st[sp-2] = ((unsigned long long)st[sp-2] {} (unsigned long long)st[sp-1]) ? st[sp-2] : st[sp-1]; sp--;\n",
                            proven_arg_cstr((in->a & 0xff) == 1 ? "<" : ">"));
                else
                    low_fpf(out, "    st[sp-2] = (st[sp-2] {} st[sp-1]) ? st[sp-2] : st[sp-1]; sp--;\n",
                            proven_arg_cstr((in->a & 0xff) == 1 ? "<" : ">"));
                break;
            case IRW_BNEW:
                // ★ 비트셋 = **빈 마스크**. 박스도 풀도 없다.
                low_puts(out, "    if (LW_UNLIKELY(st[sp-1] > 64)) lw_panic(\"bitset width > 64\");\n"
                      "    st[sp-1] = 0;\n");
                break;
            case IRW_CONTAINS: {
                int cw = (in->a & 0x800000) ? (int)(in->a & 0x7f) : 64;   // ★ 선언 폭(로워링이 구움)
                low_fpf(out, "    {{ long long k_ = st[--sp];"
                      " if (LW_UNLIKELY(k_ < 0 || k_ >= {})) lw_panic(\"bitset element out of range\");"
                      " st[sp-1] = (long long)((((unsigned long long)st[sp-1]) >> k_) & 1ull); }}\n", PROVEN_ARG((int)(cw)));
                break;
            }
            // ★ 집합 연산 — 전부 **분기 없는 워드 연산**(RFC-0010 §6.7.1 S2). VM 과 같은 규칙.
            case IRW_BREMOVE: {
                // ★ add 와 대칭 — **출신 지역**의 마스크에서 비트를 지운다(값 복사본이 아니라).
                int rw = (in->a & 0x800000) ? (int)(in->a & 0x7f) : 64;   // ★ 선언 폭
                low_fpf(out, "    {{ long long k_ = st[--sp]; sp--;"
                             " if (LW_UNLIKELY(k_ < 0 || k_ >= {})) lw_panic(\"bitset element out of range\");"
                             " loc[{}] = (long long)((unsigned long long)loc[{}] & ~(1ull << k_)); st[sp++] = 0; }}\n",
                        PROVEN_ARG((int)(rw)), PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((int)((int)ks.o[ks.n-2])));
                break;
            }
            case IRW_BUNION:
                low_puts(out, "    { unsigned long long y_ = (unsigned long long)st[--sp];"
                      " st[sp-1] = (long long)(((unsigned long long)st[sp-1]) | y_); }\n");
                break;
            case IRW_BINTER:
                low_puts(out, "    { unsigned long long y_ = (unsigned long long)st[--sp];"
                      " st[sp-1] = (long long)(((unsigned long long)st[sp-1]) & y_); }\n");
                break;
            case IRW_BDIFF:
                low_puts(out, "    { unsigned long long y_ = (unsigned long long)st[--sp];"
                      " st[sp-1] = (long long)(((unsigned long long)st[sp-1]) & ~y_); }\n");
                break;
            case IRW_BSUBSET:
                low_puts(out, "    { unsigned long long y_ = (unsigned long long)st[--sp];"
                      " st[sp-1] = (long long)((((unsigned long long)st[sp-1]) & ~y_) == 0ull); }\n");
                break;
            case IRW_BEMPTY:
                low_puts(out, "    st[sp-1] = (long long)(((unsigned long long)st[sp-1]) == 0ull);\n");
                break;
            case IRW_BCOMPL:
                // ★ 폭은 **하강이 박아 준 immediate** 다 — 네이티브는 런타임에 폭을 모른다.
                if ((long long)in->a >= 64 || (long long)in->a <= 0)
                    low_puts(out, "    st[sp-1] = (long long)(~(unsigned long long)st[sp-1]);\n");
                else
                    low_fpf(out, "    st[sp-1] = (long long)((~(unsigned long long)st[sp-1]) & ((1ull << {}) - 1ull));\n",
                            PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_COUNT:
                if (ks.k[ks.n-1] == K_STK)
                    low_fpf(out, "    st[sp-1] = sn[{}];\n", PROVEN_ARG((int)(smap[ks.o[ks.n-1]])));
                else
                    low_puts(out, "    st[sp-1] = (long long)__builtin_popcountll((unsigned long long)st[sp-1]);\n");
                break;
            case IRW_FCONST:
                // ★ f64 리터럴 — **비트를 그대로** 심는다(정확히 같은 값).
                low_fpf(out, "    {{ unsigned long long b_ = {}ull; double d_;"
                             " memcpy(&d_, &b_, 8); fs[fsp++] = d_; }}\n",
                        PROVEN_ARG((unsigned long long)((unsigned long long)in->a)));
                break;
            case IRW_ADD: case IRW_SUB: case IRW_MUL: vecdiv_:
                if (ks.n >= 2 && ks.k[ks.n-1] == K_VEC && ks.k[ks.n-2] == K_VEC) {
                    int ln = (int)ks.vn[ks.n-1], ez = (int)ks.ve[ks.n-1];
                    const char *o2 = in->w == IRW_ADD ? "+" : in->w == IRW_SUB ? "-" : in->w == IRW_DIV ? "/" : "*";
                    if (ks.fl[ks.n-1] == CBE_FL_FLT) {   // ★ 2026-11-01 — 부동 표식만(부호 표식 2 를 부동으로 읽지 않는다)
                        // ★★★ **부동 레인 산술** — 비트를 double 로 보고 연산해 다시 비트로.
                        const char *fm = lw_vmem((unsigned)ez);
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++) {{\n"
                                     "        double r_ = lw_b2f(vs[vsp-1].{}[k_], {}) {} lw_b2f(vs[vsp].{}[k_], {});\n"
                                     "        vs[vsp-1].{}[k_] = lw_f2b(r_, {}); }} }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(fm), PROVEN_ARG((int)(ez)), proven_arg_cstr(o2), proven_arg_cstr(fm), PROVEN_ARG((int)(ez)), proven_arg_cstr(fm), PROVEN_ARG((int)(ez)));
                        ks.n--; ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (in->w == IRW_DIV) {   // ★ 2026-11-02 (W-20261102-0024 ⓐ) — 정수 레인의 `div` 는 레인마다 스칼라 `div`(0 · MIN / -1 은 멈춘다 · VM 과 같다)
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = lw_vdiv1(vs[vsp-1].{}[k_], vs[vsp].{}[k_], {}, {}); }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)ez)), proven_arg_cstr(lw_vmem((unsigned)ez)), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ks.fl[ks.n-1] == CBE_FL_SGN)));
                        ks.n--; ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (in->a & IR_POL_SAT) {   // ★ 2026-11-14 (BTS simd_ops) — `sat_*` 는 레인마다 끝값에서 멈춘다(전엔 감았다)
                        low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                     "        vs[vsp-1].{}[k_] = lw_vsat1({}, vs[vsp-1].{}[k_], vs[vsp].{}[k_], {}, {}); }}\n",
                                PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(in->w == IRW_ADD ? 0 : in->w == IRW_SUB ? 1 : 2)),
                                proven_arg_cstr(lw_vmem((unsigned)ez)), proven_arg_cstr(lw_vmem((unsigned)ez)), PROVEN_ARG((int)(ez)), PROVEN_ARG((int)(ks.fl[ks.n-1] == CBE_FL_SGN)));
                        ks.n--; ks.o[ks.n-1] = -1;
                        break;
                    }
                    // ★ 정수 레인별 산술 — 원소 폭으로 **감싼다**(태그 경로와 같은 뜻).
                    //   ★★ 그 감싸기가 이제 **공짜다**(RFC-0040 §9): 레인이 제 폭의 칸에 담기니
                    //     C 의 대입이 자르고, 손으로 붙이던 `& ((1<<8*ez)-1)` 이 사라진다.
                    low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                 "        vs[vsp-1].{}[k_] = vs[vsp-1].{}[k_] {} vs[vsp].{}[k_]; }}\n",
                            PROVEN_ARG((int)(ln)), proven_arg_cstr(lw_vmem((unsigned)ez)), proven_arg_cstr(lw_vmem((unsigned)ez)), proven_arg_cstr(o2), proven_arg_cstr(lw_vmem((unsigned)ez)));
                    ks.n--; ks.o[ks.n-1] = -1;
                    break;
                }
                if (in->w == IRW_ADD && ks.k[ks.n-2] == K_BSET) {
                    // ★★★ `add b k` 는 **b 를 바꾼다** — 그 **출신 지역**의 마스크에 비트를 세운다.
                    //   (태그 경로는 박스를 통해 그렇게 한다. 값 복사본에 세우면 사라진다.)
                    int aw = (in->a & 0x800000) ? (int)(in->a & 0x7f) : 64;   // ★ 선언 폭
                    low_fpf(out, "    {{ long long k_ = st[--sp]; sp--;"
                                 " if (LW_UNLIKELY(k_ < 0 || k_ >= {})) lw_panic(\"bitset element out of range\");"
                                 " loc[{}] = (long long)((unsigned long long)loc[{}] | (1ull << k_)); st[sp++] = 0; }}\n",
                            PROVEN_ARG((int)(aw)), PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((int)((int)ks.o[ks.n-2])));
                    ks.n--; ks.k[ks.n-1] = K_INT; ks.o[ks.n-1] = -1;
                    break;
                }
                if (ks.k[ks.n-1] == K_FLT)
                    low_fpf(out, "    fs[fsp-2] = lw_fround({}, fs[fsp-2] {} fs[fsp-1]); fsp--;\n",
                            PROVEN_ARG((long long)((long long)in->a)),
                            proven_arg_cstr(in->w == IRW_ADD ? "+" : in->w == IRW_SUB ? "-" : "*"));
                else if (in->a & 0x40000) {
                    // ★ chk_* 는 오버플로를 **값으로** 낸다 — some(합) | none. lw_arith_raw 가 ovf 를 준다.
                    low_fpf(out, "    {{ int ov_; long long r_ = lw_arith_raw({}, {}, st[sp-2], st[sp-1], &ov_); sp -= 2;"
                                 " if (ov_) {{ ws[wsp].tag = 2; ws[wsp].v = 0; }}"
                                 " else {{ ws[wsp].tag = 1; ws[wsp].v = r_; }} wsp++; }}\n",
                            PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(in->w == IRW_ADD ? 0 : in->w == IRW_SUB ? 1 : 2)));
                    ks.n--; ks.k[ks.n-1] = K_OPT; ks.o[ks.n-1] = -1;
                    ks.ve[ks.n-1] = 0; ks.vn[ks.n-1] = 0; ks.fl[ks.n-1] = 0;   // ★ 종류 실행과 같다(2026-11-01)
                    break;
                }
                // ★★★★★ **증명한 것을 방출이 안 쓰고 있었다** (2026-08-18).
                //   구간 분석이 3,117 개의 산술 검사를 지웠는데(소진 래칫), 빠른 경로는
                //   `IR_POL_PROVEN` 을 **한 번도 안 봤다** — 증명된 곱도 `lw_arith_i` 를 불렀다.
                //   ☞ 그 함수는 넘침을 **찾고** 나서 `!ovf` 면 값을 낸다. 그러니 증명은
                //     *검사를 지운 것*이 아니라 *지웠다고 IR 에 적어 둔 것*이었다.
                //   ★★ 그리고 그것이 **LICM 을 막는다**: 넘치면 `lw_panic` 이므로 그 연산은
                //     부작용이 있고, GCC 는 부작용 있는 연산을 루프 밖으로 못 끌어올린다.
                //     `matmul` 의 `i*n` 이 안쪽 루프에서 매 바퀴 다시 곱해지던 이유다.
                //   ★★★ 건전성: 증명은 *"선언 폭에서 넘치지 않는다"* 이므로 수학적 결과가
                //     그 폭에 담긴다 ⇒ u64 로 계산하고 되돌려도 **비트가 같다**(부호·폭 무관).
                //     u64 로 하는 이유는 부호형 오버플로가 UB 라서다 — 증명이 있어도
                //     **UB 를 적지 않는다**(증명이 틀렸을 때 컴파일러가 무엇이든 할 자유를
                //     주는 것과, 틀린 수를 내는 것은 다르다. 뒤쪽이 낫다).
                // ☘ **증명된 산술을 raw 로 내는 길은 재 보고 되돌렸다**(2026-08-18). ±1% 였다
        //   (matmul 11.96/12.09 · tsp 13.86/13.77 · sort 3.42/3.42 · sieve 3.71/3.86,
        //    `wrap` 판은 5.011/5.018 로 사실상 동일). GCC 가 `lw_arith_i` 를 인라인하고
        //   상수 meta 로 가지를 접는다 — **얻는 것 없이 산술 의미가 두 곳에 생긴다.**
        //   VM≡native 오라클이 지키는 자리를 굳이 둘로 늘리지 않는다.
                else
                    low_fpf(out, "    st[sp-2] = lw_arith_i({}, {}, st[sp-2], st[sp-1]); sp--;\n",
                            PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((int)(in->w == IRW_ADD ? 0 : in->w == IRW_SUB ? 1 : 2)));
                break;
            case IRW_MAKE: {
                // ★★★ **박스가 없다.** 필드 값이 스택에서 곧장 슬롯으로 들어간다.
                //   (태그 경로는 여기서 **64개짜리 풀**에서 레코드를 할당한다 — 루프에서
                //    구조체를 만들면 **고갈된다**. 값이어야 할 것이 박스였다.)
                // ★ `make` 의 필드 **순서**와 구조체 선언의 **슬롯 순서**는 다를 수 있다.
                //   이름으로 맞춘다 — 그리고 그 이름은 **여기서 사라진다**.
                int sx = cbe_make_sidx(ir, in->a);
                proven_size_t nf = ir->makes[in->a].nfields;
                if (cbe_abox(ir, d, j, sx, nf)) {   // ★ 2026-11-01 — 태그 쪽 레코드로 짓는다(칸은 모두 0 — 태그 경로의 `spawn` 과 같다)
                    low_fpf(out, "    {{ static const lowv z_[{}]; sp -= {}; ss[ssp++] = lw_aref_in(lw_make({}, {}, z_)); }}\n",
                            PROVEN_ARG((size_t)(nf ? nf : (proven_size_t)1)), PROVEN_ARG((size_t)(nf)), PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((size_t)(nf)));
                    ks.n -= (int)nf; ks.o[ks.n] = -1; ks.k[ks.n] = K_AREF; ks.ve[ks.n] = (kx_t)(kc_sx_emit(sx) + 1); ks.vn[ks.n] = 0; ks.fl[ks.n] = 0; ks.n++;
                    break;
                }
                // ★★★ **평탄 임시 버퍼**에 필드를 놓고 마지막에 레코드로 민다. 중첩 필드는 그
                //   잎들을 **연속 슬롯**에 복사한다(rs[] 스택에서 pop). 부동은 fs[], 정수는 st[].
                //   역순 pop — 두 스택의 내부 순서가 유지되므로.
                // ★ `LW_RECB` 다 — 아래가 `sizeof tmp_` 만큼 `rsb`(역시 LW_RECB) 로 복사한다. 64 로 두면 넘친다(WO-0177).
                // ★★ 2026-12-07 (W-20261207-2128 · 받은편지함 «zero-init» ①) — **레코드 스택 칸에 곧장 짓는다** — 채우는 동안 레코드 스택을
                //   꺼내지 않고(중첩 · 소유 · 액터 칸이 없다) 다른 바이트를 베껴 오지 않으면(배열 칸이 없다 — 그 원천이 바로 이 칸을 가리킬 수
                //   있다). 그러면 임시 칸을 0 으로 채우고 · 짓고 · 64 B 를 다시 베끼는 세 걸음이 «칸을 0 으로 · 짓기» 둘이 된다.
                bool direct_ = !cbe_make_zero(ir, d, j, sx, nf);
                for (proven_size_t q = 0; direct_ && q < nf; q++) {
                    int sl = cbe_slot_by_name(ir, sx, ir->makes[in->a].fields[q]);
                    const low_ir_sfield_t *F = &ir->structs[sx].f[sl];
                    if (F->arrn || F->sidx >= 0 || cbe_obox_sidx(ir, F) >= 0 || cbe_aref_sidx(ir, F) >= 0) direct_ = false;
                }
                if (direct_) low_puts(out, "    { unsigned char *tmp_ = rsb[rsp]; memset(tmp_, 0, LW_RECB);\n");
                else low_puts(out, "    { _Alignas(8) unsigned char tmp_[LW_RECB] = {0};\n");
                // ★ 2026-11-01 — 평행 칸도 임시 칸에 모았다가 마지막에 민다: 액터 레코드를 꺼내면(`rsp--`) 스택 자리가 옮겨 가므로
                //   그 사이에 `rssl[rsp]` 에 바로 쓰면 다른 자리에 쓴다.
                const bool msl_ = cbe_struct_has_sl(ir, sx) && !cbe_make_zero(ir, d, j, sx, nf);
                if (msl_) low_puts(out, "      lw_sl tsl_[LW_RECF] = {{0,0}};\n");
                if (cbe_make_zero(ir, d, j, sx, nf)) {   // ★ `spawn actor` — 상수 0 을 버리고 수 칸은 0 바이트 · 슬라이스 칸은 «아직 안 세움» 표지
                    low_fpf(out, "      sp -= {};\n", PROVEN_ARG((size_t)((size_t)nf)));
                    for (proven_size_t q = 0; q < nf; q++) {
                        int sl = cbe_slot_by_name(ir, sx, ir->makes[in->a].fields[q]);
                        if (sl >= 0 && ir->structs[sx].f[sl].boxed && ir->structs[sx].f[sl].elem)
                            low_fpf(out, "      rssl[rsp][{}].p = LW_UNINIT; rssl[rsp][{}].n = 0;\n", PROVEN_ARG((int)(sl)), PROVEN_ARG((int)(sl)));
                    }
                    if (cbe_struct_has_sl(ir, sx) && kc_aid(sx))   // 제 자리가 없다(종류 실행이 CBE_FL_NOID 로 막는다)
                        low_puts(out, "      rssl[rsp][LW_AIDX].p = 0; rssl[rsp][LW_AIDX].n = 0;\n");
                } else
                for (proven_size_t q = nf; q-- > 0; ) {
                    int sl = cbe_slot_by_name(ir, sx, ir->makes[in->a].fields[q]);
                    // ★★★★ **바이트 오프셋이다** (2026-08-03 — 표현 통합). 그전에는 `flat`,
                    //   즉 잎을 편 **슬롯 번호**였다. 바이트가 되면 중첩은 그냥 **구간**이라
                    //   잎을 세는 일(`cbe_leaves`)도, 슬롯을 펴는 일(`cbe_flat_off`)도 없다.
                    const low_ir_sfield_t *F = &ir->structs[sx].f[sl];
                    if (cbe_obox_sidx(ir, F) >= 0) {   // ★ 2026-11-01 — 소유 칸: 빠른 레코드로 태그 쪽 레코드를 새로 짓는다(VM 이 `make` 에서 베끼는 것과 같다)
                        const int ob_ = cbe_obox_sidx(ir, F);
                        const int omk_ = cbe_make_for_struct(ir, ob_);
                        const low_ir_struct_t *T_ = &ir->structs[ob_];
                        low_fpf(out, "      rsp--; {{ lowv ov_[{}];\n", PROVEN_ARG((size_t)((size_t)(T_->nf ? T_->nf : 1))));
                        for (proven_size_t z2 = 0; z2 < ir->makes[omk_].nfields; z2++) {
                            const int s2 = cbe_slot_by_name(ir, ob_, ir->makes[omk_].fields[z2]);
                            const low_ir_sfield_t *G = &T_->f[s2];
                            if (cbe_obox_sidx1(ir, G, false) >= 0)   // ★ 2026-11-02 — 안쪽의 소유 칸: 그 레코드의 평행 칸에 든 자리를 넘긴다
                                low_fpf(out, "        ov_[{}] = lw_aref_out(rssl[rsp][{}]);\n", PROVEN_ARG((size_t)((size_t)z2)), PROVEN_ARG((int)(s2)));
                            else if (low_sfield_sgn(G) && G->size < 8)
                                low_fpf(out, "        ov_[{}] = lw_int((long long)(lw_ld_f(rs[rsp] + {}, {}, {}) << {}) >> {});\n",
                                        PROVEN_ARG((size_t)((size_t)z2)), PROVEN_ARG((unsigned)((unsigned)G->off)), PROVEN_ARG((int)((int)G->size)), PROVEN_ARG((int)(G->be ? 1 : 0)), PROVEN_ARG((int)(64 - 8 * (int)G->size)), PROVEN_ARG((int)(64 - 8 * (int)G->size)));
                            else
                                low_fpf(out, "        ov_[{}] = lw_int((long long)lw_ld_f(rs[rsp] + {}, {}, {}));\n",
                                        PROVEN_ARG((size_t)((size_t)z2)), PROVEN_ARG((unsigned)((unsigned)G->off)), PROVEN_ARG((int)((int)G->size)), PROVEN_ARG((int)(G->be ? 1 : 0)));
                        }
                        low_fpf(out, "        tsl_[{}] = lw_aref_in(lw_make({}, {}, ov_)); }}\n", PROVEN_ARG((int)(sl)), PROVEN_ARG((int)(omk_)), PROVEN_ARG((size_t)((size_t)ir->makes[omk_].nfields)));
                        continue;
                    }
                    if (cbe_f_nopt(ir, F) >= 0) {   // ★ 2026-11-03 (W-20261103-1143) — 마디를 가리키는 칸: option(마디의 뷰)이면 그 주소, none 이면 0
                        low_fpf(out, "      {{ const lw_r *w_ = &ws[--wsp]; const unsigned char *p_ = w_->tag == 1 ? w_->s.p : 0; memcpy(tmp_ + {}, &p_, sizeof p_); }}\n", PROVEN_ARG((unsigned)((unsigned)F->off)));
                        continue;
                    }
                    if (cbe_aref_sidx(ir, F) >= 0) {   // ★ 2026-11-01 — 액터를 가리키는 칸: 칸에서 읽은 자리 그대로, 또는 액터 레코드의 제 자리
                        if (ks.k[ks.n - nf + q] == K_AREF) low_fpf(out, "      tsl_[{}] = ss[--ssp];\n", PROVEN_ARG((int)(sl)));
                        else low_fpf(out, "      rsp--; tsl_[{}] = rssl[rsp][LW_AIDX];\n", PROVEN_ARG((int)(sl)));
                        continue;
                    }
                    if (F->arrn) {   // ★ 2026-11-01 (W-20261101-1828) — 배열 칸: 그 바이트를 레코드 안에 베낀다(VM 의 `vm_arr_copy` — 길이가 꼭 같아야 한다)
                        const unsigned need_ = (unsigned)F->arrn * (unsigned)F->arresz;
                        const unsigned ve_ = ks.k[ks.n - nf + q] == K_ROWS ? (unsigned)ks.vn[ks.n - nf + q]                 // 줄의 나열의 `n` 은 줄 수다
                                           : ks.ve[ks.n - nf + q] ? ks.ve[ks.n - nf + q] : 1u;   // 슬라이스의 `n` 은 원소 수다
                        low_fpf(out, "      {{ lw_sl a_ = ss[--ssp]; if (LW_UNLIKELY(a_.n * {}u != {}u)) lw_panic(\"an array field takes exactly its length of elements\");"
                                     " memmove(tmp_ + {}, a_.p, {}); }}\n", PROVEN_ARG((unsigned)(ve_)), PROVEN_ARG((unsigned)(need_)), PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((unsigned)(need_)));
                    } else if (F->sidx >= 0) {   // ★ 중첩 레코드 필드 — 그 구간을 통째로 놓는다
                        low_fpf(out, "      rsp--; memcpy(tmp_ + {}, rs[rsp], {});\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((unsigned)((unsigned)ir->structs[F->sidx].total)));
                    } else if (F->boxed && F->elem) {
                        // ★★★★★ **만든 레코드의 슬라이스 필드**는 바이트가 아니라 평행 칸에
                        //   담는다(RFC-0106 단계 3). 바이트 자리는 비워 둔다 — 아무도 안 읽는다.
                        low_fpf(out, msl_ ? "      tsl_[{}] = ss[--ssp];\n" : "      rssl[rsp][{}] = ss[--ssp];\n", PROVEN_ARG((int)(sl)));
                    } else if (ks.k[ks.n - nf + q] == K_FLT)
                        low_fpf(out, "      lw_st_f(tmp_ + {}, {}, {}, lw_f2b(fs[--fsp], {}));\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)), PROVEN_ARG((int)((int)F->size)));
                    else
                        low_fpf(out, "      lw_st_f(tmp_ + {}, {}, {}, (unsigned long long)st[--sp]);\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)));
                }
                if (msl_) low_puts(out, "      memcpy(rssl[rsp], tsl_, sizeof tsl_);\n");
                low_puts(out, direct_ ? "      rs[rsp] = tmp_; rsp++; }\n" : "      rs[rsp] = rsb[rsp]; memcpy(rs[rsp], tmp_, sizeof tmp_); rsp++; }\n");
                ks.n -= (int)nf; ks.o[ks.n] = -1; ks.k[ks.n++] = (kind_t)(K_REC + kc_sx_emit(sx));
                break;
            }
            case IRW_FIELD: {
                // ★★★ **이름이 컴파일 시점에 슬롯 번호(레코드) 또는 오프셋(뷰)이 된다** —
                //   런타임 `strcmp` 가 사라진다.
                kind_t fk = ks.k[ks.n-1];
                // ★★★★★ **슬라이스 필드를 읽는다** (RFC-0106 단계 1). 그 값은 바이트 버퍼가
                //   아니라 **평행 칸**에 있다. 어느 파라미터의 레코드인지는 종류 실행이
                //   이미 확인했다(`ks.o` 가 파라미터 번호).
                if (fk >= K_REC && fk < K_VIEW) {
                    int sx0 = fk - K_REC;
                    int sl0 = cbe_rec_slot(ir, sx0, in->a);
                    const int ob0 = sl0 >= 0 ? cbe_obox_sidx(ir, &ir->structs[sx0].f[sl0]) : -1;
                    if (ob0 >= 0) {   // ★ 2026-11-01 — 소유 칸: 태그 쪽 레코드를 빠른 레코드로 베껴 낸다(옮겨 내는 것 — 되쓸 것이 없다)
                        if (ks.o[ks.n-1] >= 0) low_fpf(out, "    rsp--; {{ lowv ob_ = lw_aref_out(rlocsl[{}][{}]);\n", PROVEN_ARG((int)((int)ks.o[ks.n-1])), PROVEN_ARG((int)(sl0)));
                        else low_fpf(out, "    rsp--; {{ lowv ob_ = lw_aref_out(rssl[rsp][{}]);\n", PROVEN_ARG((int)(sl0)));
                        low_puts(out, "      if (LW_UNLIKELY(ob_.tag != LWV_REC)) lw_panic(\"field needs a record\");\n"
                              "      rs[rsp] = rsb[rsp]; memset(rs[rsp], 0, LW_RECB);\n");
                        if (cbe_obox_inner2_ok(ir, ob0)) cbe_emit_rec_unpack(out, ir, ob0, "ob_", "rs[rsp]", "rssl[rsp]", 0, true);   // ★ 안쪽의 소유 칸 자리도(2026-11-02)
                        else cbe_emit_rec_unpack(out, ir, ob0, "ob_", "rs[rsp]", "rssl", 0, false);
                        low_puts(out, "      rsp++; }\n");
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n] = (kind_t)(K_REC + kc_sx_emit(ob0)); ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0;
                        ks.n++;
                        break;
                    }
                    const int no0 = sl0 >= 0 ? cbe_f_nopt(ir, &ir->structs[sx0].f[sl0]) : -1;
                    if (no0 >= 0) {   // ★ 2026-11-03 (W-20261103-1143) — 마디를 가리키는 칸: 0 이면 none, 아니면 그 마디의 뷰를 싼 option(종류 실행과 짝)
                        low_fpf(out, "    rsp--; {{ const unsigned char *p_; memcpy(&p_, rs[rsp] + {}, sizeof p_);"
                                     " if (p_) {{ ws[wsp].s.p = p_; ws[wsp].s.n = {}; ws[wsp].v = 0; ws[wsp].tag = 1; }} else {{ ws[wsp].v = 0; ws[wsp].tag = 2; }} wsp++; }}\n",
                                PROVEN_ARG((unsigned)((unsigned)ir->structs[sx0].f[sl0].off)), PROVEN_ARG((unsigned)((unsigned)ir->structs[no0].total)));
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n] = K_OPT; ks.ve[ks.n] = (kx_t)(kc_sx_emit(no0) + 1); ks.vn[ks.n] = 0; ks.fl[ks.n] = 1;
                        ks.n++;
                        break;
                    }
                    const int as0 = sl0 >= 0 ? cbe_aref_sidx(ir, &ir->structs[sx0].f[sl0]) : -1;
                    if (as0 >= 0) {   // ★ 2026-11-01 — 액터를 가리키는 칸: 평행 칸의 자리를 그대로 꺼낸다
                        if (ks.o[ks.n-1] >= 0) low_fpf(out, "    rsp--; ss[ssp++] = rlocsl[{}][{}];\n", PROVEN_ARG((int)((int)ks.o[ks.n-1])), PROVEN_ARG((int)(sl0)));
                        else low_fpf(out, "    rsp--; ss[ssp++] = rssl[rsp][{}];\n", PROVEN_ARG((int)(sl0)));
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n] = K_AREF; ks.ve[ks.n] = (kx_t)(kc_sx_emit(as0) + 1); ks.vn[ks.n] = 0; ks.fl[ks.n] = 0;
                        ks.n++;
                        break;
                    }
                    if (sl0 >= 0 && ir->structs[sx0].f[sl0].arrn) {   // ★ 2026-11-01 — 배열 칸: 지역 레코드의 바이트를 보는 슬라이스(무복사 — VM 의 `vm_arr_view`)
                        const low_ir_sfield_t *FA = &ir->structs[sx0].f[sl0];
                        low_fpf(out, "    rsp--; ss[ssp].p = rs[rsp] + {}; ss[ssp].n = {}; ssp++;\n",
                                PROVEN_ARG((unsigned)((unsigned)FA->off)), PROVEN_ARG((unsigned)(cbe_arr_len(FA))));   // `n` 은 원소 수(줄이면 줄 수) · 폭은 ve
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n] = cbe_arr_k(FA); ks.ve[ks.n] = FA->arresz; ks.vn[ks.n] = (unsigned char)cbe_arr_rb(FA); ks.fl[ks.n] = cbe_arr_fl(FA);
                        ks.n++;
                        break;
                    }
                    if (sl0 >= 0 && ir->structs[sx0].f[sl0].boxed && ir->structs[sx0].f[sl0].elem) {
                        if (ks.o[ks.n-1] >= 0)
                            low_fpf(out, "    rsp--; ss[ssp++] = rlocsl[{}][{}];\n",
                                    PROVEN_ARG((int)((int)ks.o[ks.n-1])), PROVEN_ARG((int)(sl0)));
                        else   // 방금 만든 레코드 — 슬라이스는 **스택 칸**에 있다
                            low_fpf(out, "    rsp--; ss[ssp++] = rssl[rsp][{}];\n", PROVEN_ARG((int)(sl0)));
                        // ★ 2026-10-31 — 아직 안 세운 칸(갓 띄운 액터의 0)을 읽으면 VM 처럼 멈춘다(정본 §10.3 (1c) — 세우기 전에 읽는 것은 적합하지 않다).
                        low_puts(out, "    if (LW_UNLIKELY(ss[ssp-1].p == LW_UNINIT)) lw_panic(\"len needs a slice — a slice field of an actor was read before it was set (canon 10.3 (1c))\");\n");
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n] = K_SL;
                        ks.ve[ks.n] = ir->structs[sx0].f[sl0].elem; ks.vn[ks.n] = 0; ks.fl[ks.n] = cbe_sf_fl(&ir->structs[sx0].f[sl0]);
                        ks.n++;
                        break;
                    }
                }
                if (fk >= K_VIEW) {
                    int sx = fk - K_VIEW;
                    const low_ir_struct_t *S = &ir->structs[sx];
                    int sl = cbe_view_slot(ir, sx, in->a);
                    if (S->f[sl].sidx >= 0) {
                        // ★★★ 중첩 뷰 — 포인터만 오프셋만큼 옮기고 길이를 중첩 크기로 좁힌다.
                        int isx = (int)S->f[sl].sidx;
                        low_fpf(out, "    ss[ssp-1].p += {}; ss[ssp-1].n = {};\n",
                                PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((int)((int)ir->structs[isx].total)));
                        ks.k[ks.n-1] = (kind_t)(K_VIEW + kc_sx_emit(isx)); ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (S->f[sl].arrn) {   // ★ 2026-11-01 — 뷰의 배열 칸: 오프셋만 옮기고 길이를 원소 수로(종류 실행과 짝)
                        low_fpf(out, "    ss[ssp-1].p += {}; ss[ssp-1].n = {};\n", PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((unsigned)(cbe_arr_len(&S->f[sl]))));
                        ks.k[ks.n-1] = cbe_arr_k(&S->f[sl]); ks.ve[ks.n-1] = S->f[sl].arresz; ks.vn[ks.n-1] = (unsigned char)cbe_arr_rb(&S->f[sl]); ks.fl[ks.n-1] = cbe_arr_fl(&S->f[sl]); ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (S->is_shadow && S->f[sl].bxs1) {
                        // ★★ 2026-11-02 (W-20261102-0024 O4) — 마디의 주소 칸: 0 이면 none, 아니면 그 마디의 뷰를 싼 option(종류 실행과 짝 · VM 의 FIELD 와 같다)
                        low_fpf(out, "    {{ const unsigned char *p_; memcpy(&p_, ss[--ssp].p + {}, sizeof p_);"
                                     " if (p_) {{ ws[wsp].s.p = p_; ws[wsp].s.n = {}; ws[wsp].v = 0; ws[wsp].tag = 1; }} else {{ ws[wsp].v = 0; ws[wsp].tag = 2; }} wsp++; }}\n",
                                PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((unsigned)((unsigned)ir->structs[S->f[sl].bxs1 - 1].total)));
                        ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = (kx_t)S->f[sl].bxs1; ks.fl[ks.n-1] = 1; ks.vn[ks.n-1] = 0; ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (S->is_shadow && S->f[sl].slmeta) {
                        // ★★ 그림자 배치의 슬라이스 칸 — (주소, 길이)를 그 자리에서 읽어 슬라이스 칸으로 바꾼다(종류 실행과 짝 · 2026-10-31).
                        //   주소 자리의 너비는 처리기의 것(low_ptr_slot)이고 주소는 그 앞머리에 든다 — VM · 재배치 상수와 같은 배치다.
                        const unsigned ez_ = (unsigned)(S->f[sl].slmeta & 0xff);
                        low_fpf(out, "    {{ const unsigned char *q_ = ss[ssp-1].p + {}; const unsigned char *p_; unsigned long long n_;\n"
                                     "      memcpy(&p_, q_, sizeof p_); memcpy(&n_, q_ + {}, 8); ss[ssp-1].p = p_; ss[ssp-1].n = (size_t)n_; }}\n",
                                PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((unsigned)(low_ptr_slot())));
                        ks.k[ks.n-1] = K_SL; ks.ve[ks.n-1] = (unsigned char)ez_; ks.vn[ks.n-1] = 0; ks.o[ks.n-1] = -1;
                        ks.fl[ks.n-1] = (S->f[sl].slmeta & IR_FLT_BIT) ? CBE_FL_FLT : ((S->f[sl].slmeta & IR_SGN_BIT) && ez_ < 8) ? CBE_FL_SGN : 0;
                        break;
                    }
                    if (S->is_mmio) {
                        // ★ 디바이스 레지스터 — **폭이 맞는 volatile 접근 한 번**(RFC-0042 D1).
                        low_fpf(out, "    {{ unsigned long long x_ = lw_vld(ss[--ssp].p + {}, {}u);\n",
                                PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((unsigned)((unsigned)S->f[sl].size)));
                        if (S->f[sl].flt)
                            low_fpf(out, "      fs[fsp++] = lw_b2f(x_, {}); }}\n", PROVEN_ARG((int)((int)S->f[sl].size)));
                        else
                            low_puts(out, "      st[sp++] = (long long)x_; }\n");
                        ks.n--; ks.o[ks.n] = -1; ks.k[ks.n++] = S->f[sl].flt ? K_FLT : K_INT;
                        break;
                    }
                    low_fpf(out, "    {{ const unsigned char *q_ = ss[--ssp].p + {}; unsigned long long x_ = 0;\n",
                            PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)));
                    if (S->f[sl].be)
                        low_fpf(out, "      for (int b_ = 0; b_ < {}; b_++) x_ = (x_ << 8) | q_[b_];\n",
                                PROVEN_ARG((int)((int)S->f[sl].size)));
                    else
                        low_fpf(out, "      for (int b_ = {}; b_-- > 0; ) x_ = (x_ << 8) | q_[b_];\n",
                                PROVEN_ARG((int)((int)S->f[sl].size)));
                    if (S->f[sl].flt)   // ★ 부동 필드 — 비트를 f64 로 본다.
                        low_fpf(out, "      fs[fsp++] = lw_b2f(x_, {}); }}\n", PROVEN_ARG((int)((int)S->f[sl].size)));
                    else if (low_sfield_sgn(&S->f[sl]) && S->f[sl].size < 8)   // ★ 부호 있는 칸은 부호를 늘린다(2026-10-31)
                        low_fpf(out, "      st[sp++] = (long long)(x_ << {}) >> {}; }}\n", PROVEN_ARG((int)(64 - 8 * (int)S->f[sl].size)), PROVEN_ARG((int)(64 - 8 * (int)S->f[sl].size)));
                    else
                        low_puts(out, "      st[sp++] = (long long)x_; }\n");
                    ks.n--; ks.o[ks.n] = -1; ks.k[ks.n++] = S->f[sl].flt ? K_FLT : K_INT;
                    break;
                } else {
                    int sx = fk - K_REC;
                    int sl = cbe_rec_slot(ir, sx, in->a);
                    const low_ir_sfield_t *F = &ir->structs[sx].f[sl];   // ★ 오프셋은 타입이 안다
                    if (F->sidx >= 0) {
                        // ★★★ 중첩 레코드 필드 — 그 **구간을 앞으로 옮겨** 서브레코드로 만든다.
                        //   (바이트가 되면서 "잎을 센다" 는 개념 자체가 없어졌다.)
                        // ★★★★ **가리키는 곳을 옮긴다** (2026-08-03). 전에는 잎을 앞으로
                        //   `memmove` 했는데, 스택이 포인터가 된 지금 그것은 **원본을 고치는**
                        //   짓이다(별칭이니까). 중첩은 부모 바이트의 한 구간이므로 **주소만**
                        //   옮기면 된다 — 더 맞고, 복사가 아예 없다.
                        low_fpf(out, "    rs[rsp-1] = rs[rsp-1] + {};\n", PROVEN_ARG((unsigned)((unsigned)F->off)));
                        ks.k[ks.n-1] = (kind_t)(K_REC + kc_sx_emit(F->sidx)); ks.o[ks.n-1] = -1;
                        break;
                    }
                    if (F->flt)   // ★ 부동 필드 — 비트를 f64 로 본다.
                        low_fpf(out, "    fs[fsp++] = lw_b2f(lw_ld_f(rs[--rsp] + {}, {}, {}), {});\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)), PROVEN_ARG((int)((int)F->size)));
                    else if (low_sfield_sgn(F) && F->size < 8)   // ★ 부호 있는 칸은 부호를 늘린다(2026-10-31 — `i32` 칸의 −5 가 4294967291 이었다)
                        low_fpf(out, "    st[sp++] = (long long)(lw_ld_f(rs[--rsp] + {}, {}, {}) << {}) >> {};\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)), PROVEN_ARG((int)(64 - 8 * (int)F->size)), PROVEN_ARG((int)(64 - 8 * (int)F->size)));
                    else
                        low_fpf(out, "    st[sp++] = (long long)lw_ld_f(rs[--rsp] + {}, {}, {});\n",
                                PROVEN_ARG((unsigned)((unsigned)F->off)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)));
                    ks.n--; ks.o[ks.n] = -1; ks.k[ks.n++] = ir->structs[sx].f[sl].flt ? K_FLT : K_INT;
                    break;
                }
            }
            case IRW_FSTORE: if ((ks.k[ks.n-1] == K_SL || ks.k[ks.n-1] == K_ROWS) && ks.k[ks.n-2] >= K_REC && ks.k[ks.n-2] < K_VIEW) {   // ★ 줄의 나열은 배열 칸에만(종류 실행이 지킨다)
                // ★ 슬라이스 필드에 쓰기 — 평행 칸에 담는다(RFC-0106 단계 4).
                int sxw = ks.k[ks.n-2] - K_REC;
                int slw = cbe_rec_slot(ir, sxw, in->a);
                if (ir->structs[sxw].f[slw].arrn) {   // ★ 2026-11-01 — 배열 칸에 쓰기: 지역 레코드의 그 자리에 바이트를 베낀다(VM 처럼 제자리)
                    const low_ir_sfield_t *FA = &ir->structs[sxw].f[slw];
                    const unsigned need_ = (unsigned)FA->arrn * (unsigned)FA->arresz;
                    const unsigned ve_ = ks.k[ks.n-1] == K_ROWS ? (unsigned)ks.vn[ks.n-1] : ks.ve[ks.n-1] ? ks.ve[ks.n-1] : 1u;   // 슬라이스의 `n` 은 원소 수다(줄이면 줄 수)
                    low_fpf(out, "    {{ lw_sl a_ = ss[--ssp]; rsp--; if (LW_UNLIKELY(a_.n * {}u != {}u)) lw_panic(\"an array field takes exactly its length of elements\");"
                                 " memmove(rloc[{}] + {}, a_.p, {}); }}\n", PROVEN_ARG((unsigned)(ve_)), PROVEN_ARG((unsigned)(need_)), PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((unsigned)((unsigned)FA->off)), PROVEN_ARG((unsigned)(need_)));
                    ks.n -= 2;
                    break;
                }
                low_fpf(out, "    rlocsl[{}][{}] = ss[--ssp]; rsp--;\n", PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((int)(slw)));
                // ★★★★★ **지역 q 는 파라미터 q 다** (진입에서 `rloc[q] = ar[q]` 로 맺어진다).
                //   그러니 파라미터 레코드의 슬라이스 필드에 쓴 것은 **파라미터 칸에도** 남겨야
                //   호출자의 되쓰기가 본다. 안 그러면 핸들러가 쓴 슬라이스가 그 함수와 함께 죽는다.
                {   int lq_ = (int)ks.o[ks.n-2];
                    if (lq_ >= 0 && (proven_size_t)lq_ < d->nparams &&
                        ((d->param_struct >> lq_) & 1u))
                        low_fpf(out, "    rsl[{} * LW_RECF + {}] = rlocsl[{}][{}];\n",
                                PROVEN_ARG((int)(lq_)), PROVEN_ARG((int)(slw)), PROVEN_ARG((int)(lq_)), PROVEN_ARG((int)(slw)));
                }
                ks.n -= 2;
                break;
            } else if ((ks.k[ks.n-1] == K_SL || ks.k[ks.n-1] == K_ROWS) && ks.k[ks.n-2] >= K_VIEW && ks.k[ks.n-2] < K_SVIEW) {
                // ★ 2026-11-01 — 그림자 뷰의 슬라이스 칸: (주소, 길이)를 그 자리에 적는다(주소 자리는 low_ptr_slot · 길이는 그 뒤 8 바이트 — VM 의 배치)
                const int vsx_ = ks.k[ks.n-2] - K_VIEW;
                const int vsl_ = cbe_view_slot(ir, vsx_, in->a);
                if (ir->structs[vsx_].f[vsl_].arrn) {   // ★ 뷰의 배열 칸에 쓰기 — 길이가 같아야 하고 제자리에 베낀다(VM 의 vm_arr_copy)
                    const low_ir_sfield_t *FA = &ir->structs[vsx_].f[vsl_];
                    const unsigned need_ = (unsigned)FA->arrn * (unsigned)FA->arresz, ve_ = ks.k[ks.n-1] == K_ROWS ? (unsigned)ks.vn[ks.n-1] : ks.ve[ks.n-1] ? ks.ve[ks.n-1] : 1u;
                    low_fpf(out, "    {{ lw_sl v_ = ss[--ssp]; unsigned char *q_ = (unsigned char *)ss[--ssp].p + {};\n"
                                 "      if (LW_UNLIKELY(v_.n * {}u != {}u)) lw_panic(\"an array field takes exactly its length of elements\"); memmove(q_, v_.p, {}); }}\n",
                            PROVEN_ARG((unsigned)((unsigned)FA->off)), PROVEN_ARG((unsigned)(ve_)), PROVEN_ARG((unsigned)(need_)), PROVEN_ARG((unsigned)(need_)));
                    ks.n -= 2;
                    break;
                }
                low_fpf(out, "    {{ lw_sl v_ = ss[--ssp]; unsigned char *q_ = (unsigned char *)ss[--ssp].p + {}; unsigned long long n_ = (unsigned long long)v_.n;\n"
                             "      memcpy(q_, &v_.p, sizeof v_.p); memcpy(q_ + {}, &n_, 8); }}\n",
                        PROVEN_ARG((unsigned)((unsigned)ir->structs[vsx_].f[vsl_].off)), PROVEN_ARG((unsigned)(low_ptr_slot())));
                ks.n -= 2;
                break;
            } else if (ks.k[ks.n-1] == K_OPT && ks.k[ks.n-2] >= K_VIEW && ks.k[ks.n-2] < K_SVIEW) {
                // ★★ 2026-11-02 (W-20261102-0024 O4) — 마디의 주소 칸에 쓴다: some 이면 그 마디의 주소, none 이면 0(VM 의 FSTORE 와 같다)
                const int vsx_ = ks.k[ks.n-2] - K_VIEW, vsl_ = cbe_view_slot(ir, vsx_, in->a);
                low_fpf(out, "    {{ const lw_r *w_ = &ws[--wsp]; const unsigned char *p_ = w_->tag == 1 ? w_->s.p : 0; memcpy((unsigned char *)ss[--ssp].p + {}, &p_, sizeof p_); }}\n",
                        PROVEN_ARG((unsigned)((unsigned)ir->structs[vsx_].f[vsl_].off)));
                ks.n -= 2;
                break;
            } else if (ks.k[ks.n-1] == K_OPT && ks.k[ks.n-2] >= K_REC && ks.k[ks.n-2] < K_VIEW) {
                // ★★ 2026-11-03 (W-20261103-1143) — 레코드의 «마디를 가리키는 칸»에 쓴다: 지역 레코드의 바이트 자리에 주소(none = 0 — 종류 실행과 짝)
                const int sxn_ = ks.k[ks.n-2] - K_REC, sln_ = cbe_rec_slot(ir, sxn_, in->a);
                low_fpf(out, "    {{ const lw_r *w_ = &ws[--wsp]; const unsigned char *p_ = w_->tag == 1 ? w_->s.p : 0; memcpy(rloc[{}] + {}, &p_, sizeof p_); rsp--; }}\n",
                        PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((unsigned)((unsigned)ir->structs[sxn_].f[sln_].off)));
                ks.n -= 2;
                break;
            } else if (ks.k[ks.n-2] >= K_VIEW) {
                // ★ 뷰에 쓰는 것은 **바이트 버퍼에 쓰는 것**이다 — 포인터가 곧 그 자리다.
                int sx = ks.k[ks.n-2] - K_VIEW;
                const low_ir_struct_t *S = &ir->structs[sx];
                int sl = cbe_view_slot(ir, sx, in->a);
                if (S->is_mmio) {
                    // ★ 디바이스 레지스터 — **폭이 맞는 volatile 쓰기 한 번**(RFC-0042 D1).
                    low_fpf(out, "    {{ long long v_ = st[--sp];"
                                 " lw_vst((unsigned char *)ss[--ssp].p + {}, {}u, (unsigned long long)v_); }}\n",
                            PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)), PROVEN_ARG((unsigned)((unsigned)S->f[sl].size)));
                    ks.n -= 2;
                    break;
                }
                low_fpf(out, "    {{ long long v_ = st[--sp]; unsigned char *q_ = (unsigned char *)ss[--ssp].p + {};\n",
                        PROVEN_ARG((unsigned)((unsigned)S->f[sl].off)));
                if (S->f[sl].be)
                    low_fpf(out, "      for (int b_ = 0; b_ < {}; b_++)"
                                 " q_[b_] = (unsigned char)((unsigned long long)v_ >> (8 * ({} - 1 - b_)));\n",
                            PROVEN_ARG((int)((int)S->f[sl].size)), PROVEN_ARG((int)((int)S->f[sl].size)));
                else
                    low_fpf(out, "      for (int b_ = 0; b_ < {}; b_++)"
                                 " q_[b_] = (unsigned char)((unsigned long long)v_ >> (8 * b_));\n",
                            PROVEN_ARG((int)((int)S->f[sl].size)));
                low_puts(out, "    }\n");
                ks.n -= 2;
                break;
            } else {
                // ★★★ **지역에 직접 쓴다.** 태그 경로의 레코드는 **박스(참조)** 이므로
                //   `set (field q x) v .` 가 지역 `q` 에 보인다 — 값 복사본에 쓰면 **사라진다**.
                //   (그리고 그것을 **차등 스윕이 즉시 고발했다**: VM 은 f(2)=4, 네이티브는 3.)
                int sxw = ks.k[ks.n-2] - K_REC;
                int sl = cbe_rec_slot(ir, sxw, in->a);
                const low_ir_sfield_t *FW = &ir->structs[sxw].f[sl];
                low_fpf(out, "    lw_st_f(rloc[{}] + {}, {}, {}, (unsigned long long)st[--sp]); rsp--;\n",
                        PROVEN_ARG((int)((int)ks.o[ks.n-2])), PROVEN_ARG((unsigned)((unsigned)FW->off)), PROVEN_ARG((int)((int)FW->size)), PROVEN_ARG((int)(FW->be ? 1 : 0)));
                ks.n -= 2;
                break;
            }
            case IRW_VIEW: {
                // ★★★ **바이트 위의 무복사 구조체 뷰** — 헤더 파싱·MMIO 의 기본 모양.
                //   포인터는 그대로 두고, **계약(정렬·길이)만 확인**한다. 복사는 0바이트다.
                int sx = (int)(in->a & 0xffff);
                const low_ir_struct_t *S = &ir->structs[sx];
                if (S->align > 1)
                    low_fpf(out, "    if (LW_UNLIKELY((uintptr_t)ss[ssp-1].p % {}u))"
                                 " lw_panic(\"view: base address violates the struct's align contract\");\n",
                            PROVEN_ARG((unsigned)((unsigned)S->align)));
                low_fpf(out, "    if (LW_UNLIKELY(ss[ssp-1].n < {}u))"
                             " lw_panic(\"view: slice shorter than the layout\");\n", PROVEN_ARG((unsigned)((unsigned)S->total)));
                break;
            }
            case IRW_TRYVIEW: {
                // ★ try_view — 정렬·길이 계약을 **트랩 대신 값으로** 검사한다: some(view) | none.
                int sx = (int)(in->a & 0xffff);
                const low_ir_struct_t *S = &ir->structs[sx];
                low_puts(out, "    { lw_sl b_ = ss[--ssp];\n");
                if (S->align > 1)
                    low_fpf(out, "      if (b_.n < {}u || ((uintptr_t)b_.p % {}u)", PROVEN_ARG((unsigned)((unsigned)S->total)), PROVEN_ARG((unsigned)((unsigned)S->align)));
                else
                    low_fpf(out, "      if (b_.n < {}u", PROVEN_ARG((unsigned)((unsigned)S->total)));
                {   // ★ RFC-0150 §8-31 — `bool` 칸의 바이트가 0 · 1 이 아니면 none(길이를 먼저 봤으므로 읽어도 된다 — `||` 는 차례대로).
                    //   폭을 적은 열거 칸이 있는 구조체는 빠른 길에 오지 않는다(cbe_view_ok) — 태그 경로의 lw_tryview 가 번호를 잰다.
                    LOW_CFIELDS(cf, nc, ir, (proven_size_t)sx);
                    for (proven_size_t q = 0; q < nc; q++) if (cf[q].isbool) low_fpf(out, " || ((const unsigned char *)b_.p)[{}] > 1", PROVEN_ARG((unsigned)((unsigned)cf[q].off)));
                }
                low_puts(out, ")");
                low_puts(out, " { ws[wsp].tag = 2; wsp++; }\n"
                      "      else { ws[wsp].s = b_; ws[wsp].tag = 1; wsp++; } }\n");
                ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = (kx_t)(kc_sx_emit(sx) + 1); ks.fl[ks.n-1] = 1;
                ks.o[ks.n-1] = -1;
                break;
            }
            case IRW_EXTERN: {
                // ★★★ **extern.call** — C 함수를 직접 부른다. 파라미터를 지역(loc/sloc/floc)에서
                //   읽어 넘긴다(슬라이스는 포인터+길이, cap 은 안 넘긴다). 반환은 st[] 로.
                const low_ir_def_t *E = &ir->defs[in->a & 0xffff];
                bool eflt = cbe_ret_flt(E);   // ★ 반환이 f64 면 double 로 받아 부동 스택으로
                bool eptr = E->out_ptr;       // ★ 반환이 생 포인터(cstr)면 const char* 로 받아 스칼라로
                const int esx = (int)E->out_sidx1 - 1;   // ★ W-20261124-2235 — 구조체 반환(-1 = 아니다)
                if (esx >= 0) low_fpf(out, "    {{ struct lw_sty_{} cr_ = ", PROVEN_ARG((int)(esx)));
                else
                low_fpf(out, "    {{ {} cr_ = ", proven_arg_cstr(eptr ? "const char *" : eflt ? "double" : "long long"));
                low_write(out, E->link_name.ptr, E->link_name.size);
                low_putc(out, '(');
                { proven_size_t nn = 0;
                  for (proven_size_t q = 0; q < E->nparams; q++) {
                      if ((E->param_cap >> q) & 1u) continue;   // cap 은 C 로 안 간다
                      if ((E->param_uptr >> q) & 1u)            // ★ unsafe_ptr — 단일 생 포인터(길이 없음)
                          low_fpf(out, "{}(void *)sloc[{}].p", proven_arg_cstr(nn++ ? ", " : ""), PROVEN_ARG((size_t)((size_t)q)));
                      else if ((E->param_cstr >> q) & 1u)       // ★ cstr — 널종단 char* (슬라이스 칸의 포인터, RFC-0137 P3)
                          low_fpf(out, "{}(const char *)sloc[{}].p", proven_arg_cstr(nn++ ? ", " : ""), PROVEN_ARG((size_t)((size_t)q)));
                      else if ((E->param_slice >> q) & 1u)
                          low_fpf(out, "{}({}{} *)sloc[{}].p, sloc[{}].n", proven_arg_cstr(nn++ ? ", " : ""), proven_arg_cstr(((E->param_mutw >> q) & 1u) ? "" : "const "),
                                  proven_arg_cstr(cbe_slice_ctype(E->param_ebits[q], E->param_selem[q])), PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)q)));
                      else if ((E->param_flt >> q) & 1u)
                          low_fpf(out, "{}floc[{}]", proven_arg_cstr(nn++ ? ", " : ""), PROVEN_ARG((size_t)((size_t)q)));
                      else
                          low_fpf(out, "{}loc[{}]", proven_arg_cstr(nn++ ? ", " : ""), PROVEN_ARG((size_t)((size_t)q)));
                  } }
                // ★ 부동 반환은 **부동 스택**(fs)으로, 생 포인터·정수 반환은 정수 스택(st)으로 —
                //   포인터는 기계어 한 칸이라 정수 스칼라로 실린다(K_INT). str_from_cstr 가 그것을 읽는다.
                if (esx >= 0)  { low_fpf(out, "); _Static_assert(sizeof cr_ == {} && sizeof cr_ <= LW_RECB, \"lw_sty layout\");"
                                             " rs[rsp] = rsb[rsp]; memset(rs[rsp], 0, LW_RECB); memcpy(rs[rsp], &cr_, sizeof cr_); rsp++; }}\n",
                                         PROVEN_ARG((unsigned)((unsigned)ir->structs[esx].total)));
                                 ks.o[ks.n] = -1; ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0; ks.k[ks.n++] = (kind_t)(K_REC + kc_sx_emit(esx)); }
                else if (eflt) { low_puts(out, "); fs[fsp++] = cr_; }\n"); ks.o[ks.n] = -1; ks.k[ks.n++] = K_FLT; }
                else if (eptr) { low_puts(out, "); ss[ssp].p = (const unsigned char *)cr_; ss[ssp].n = 0; ssp++; }\n");   // ★ RFC-0137 P3 — 포인터 칸
                                 ks.o[ks.n] = -1; ks.ve[ks.n] = 1; ks.fl[ks.n] = 0; ks.k[ks.n++] = K_SL; }
                else           { low_puts(out, "); st[sp++] = cr_; }\n"); ks.o[ks.n] = -1; ks.k[ks.n++] = K_INT; }
                break;
            }
            case IRW_BFILL: {   // ★ 할당기 바이트를 나열의 본으로(태그 경로와 같은 뜻 · 같은 멈춤)
                unsigned long long len = (unsigned long long)in->a >> 32, si1 = (unsigned long long)in->a & 0xffffffffull;
                low_fpf(out, "    {{ if (LW_UNLIKELY(ss[ssp-1].n < {}ULL)) lw_upanic(\"the allocator gave fewer bytes than the list needs\"); ", PROVEN_ARG((unsigned long long)(len)));
                if (si1) low_fpf(out, "memcpy((void *)ss[ssp-1].p, lw_strs[{}].p, {}); ", PROVEN_ARG((unsigned long long)(si1 - 1)), PROVEN_ARG((unsigned long long)(len)));
                else low_fpf(out, "memset((void *)ss[ssp-1].p, 0, {}); ", PROVEN_ARG((unsigned long long)(len)));
                low_fpf(out, "ss[ssp-1].n = {}; }}\n", PROVEN_ARG((unsigned long long)(len)));
                break;
            }
            case IRW_LBUF: {   // ★ 틀 안 나열 자리(종류 실행과 짝) — 0 으로 채운 바이트
                unsigned long long off = (unsigned long long)in->a & 0xffffffffull, len = (unsigned long long)in->a >> 32;
                low_fpf(out, "    memset(lw_lb + {}, 0, {}); ss[ssp].p = lw_lb + {}; ss[ssp].n = {}; ssp++;\n", PROVEN_ARG((unsigned long long)(off)), PROVEN_ARG((unsigned long long)(len)), PROVEN_ARG((unsigned long long)(off)), PROVEN_ARG((unsigned long long)(len)));
                break;
            }
            case IRW_LBUFC: {  // ★ 틀 안 자리를 상수 본으로 채운다
                unsigned long long off = (unsigned long long)in->a & 0xffffffffull, si = (unsigned long long)in->a >> 32;
                unsigned long long len = (unsigned long long)ir->strs[si].size;
                low_fpf(out, "    memcpy(lw_lb + {}, lw_strs[{}].p, {}); ss[ssp].p = lw_lb + {}; ss[ssp].n = {}; ssp++;\n", PROVEN_ARG((unsigned long long)(off)), PROVEN_ARG((unsigned long long)(si)), PROVEN_ARG((unsigned long long)(len)), PROVEN_ARG((unsigned long long)(off)), PROVEN_ARG((unsigned long long)(len)));
                break;
            }
            case IRW_STR: {
                // ★ 문자열 리터럴은 슬라이스다 — 태그도 박스도 없다.
                low_fpf(out, "    ss[ssp].p = lw_strs[{}].p; ss[ssp].n = lw_strs[{}].n; ssp++;\n",
                        PROVEN_ARG((long long)((long long)in->a)), PROVEN_ARG((long long)((long long)in->a)));
                // ★ 원소폭을 **박는다**. 이걸 안 박으면 슬롯에 남은 **낡은 ve**(예: u64
                //   슬라이스의 8)를 물려받아, op 호출 인자에서 `cs.n *= 8` 로 길이가 뻥튀기된다
                //   (slice-unit-divergence: rehash 뒤 sm_get("apple") 가 리터럴 끝을 넘어 읽음).
                //   ★ 접두 리터럴(`u"…"`·`U"…"`)이 오면서 이 값이 **1 고정이 아니게 됐다** —
                //     그 결함이 다시 살아날 수 있는 정확한 자리다.
                //   ☞ B1-4 (2026-12-09) — 그 폭(ir->strew)은 이제 종류 실행이 적는다(low_kind.c 의 `ew_`); 방출기는 자료를 읽는다.
                break;
            }
            case IRW_RESBLK:
                // ★★★★ RFC-0039 §9-2 갈래① — 블록은 **링커가 잡아 준 칸**에서 선다.
                //   `mmio` 가 주소를 **적는다**면 이쪽은 주소를 **받는다**. 둘 다 호출자가
                //   줄 것이 없다는 점이 같고, 그래서 ISR 이 쓸 수 있다.
                low_fpf(out, "    ss[ssp].p = lw_res_{}; ss[ssp].n = {}u; ssp++;\n",
                        PROVEN_ARG((size_t)((size_t)in->a)), PROVEN_ARG((unsigned)((unsigned)ir->structs[in->a].total)));
                break;
            case IRW_MMIOBLK:
                // ★★★ RFC-0042 §8-2 — 블록은 **타입이 아는 주소**에서 선다. 호출자가 줄 것이 없다.
                //   `volatile` 은 접근 지점(read_volatile/write_volatile)이 이미 붙인다 — 여기서는
                //   포인터만 낸다. 주소는 컴파일 상수라 한 칸도 안 쓴다.
                //   ★ RFC-0137 P4 — 능력 기계에서는 블록 크기로 경계까지 좁힌다(LW_MMIO_SPAN). 그 밖에서는 LW_MMIO_PTR 과 같다.
                low_fpf(out, "    ss[ssp].p = LW_MMIO_SPAN({}ULL, {}u); ss[ssp].n = {}u; ssp++;\n",
                        PROVEN_ARG((unsigned long long)((unsigned long long)ir->structs[in->a].mmio_base)),
                        PROVEN_ARG((unsigned)((unsigned)ir->structs[in->a].total)),
                        PROVEN_ARG((unsigned)((unsigned)ir->structs[in->a].total)));
                break;
            case IRW_DROP: {
                // ★ **어느 스택에서 버리는가**는 슬롯의 종류가 안다.
                kind_t dk = ks.k[--ks.n];
                if (dk == K_SL || dk == K_ROWS || dk == K_AREF || dk >= K_VIEW) low_puts(out, "    ssp--;\n");
                else if (dk == K_FLT) low_puts(out, "    fsp--;\n");
                else if (dk == K_W128) low_puts(out, "    lw_hsp--;\n");   // ★ W-20261105-2304
                else if (dk == K_VEC) low_puts(out, "    vsp--;\n");
                else if (dk == K_REF) low_puts(out, "    /* ref dropped: nothing on a stack */\n");
                else if (dk == K_OPT || dk == K_OPTSL || dk == K_OPT2) low_puts(out, "    wsp--;\n");
                else if (dk >= K_REC) low_puts(out, "    rsp--;\n");
                else low_puts(out, "    sp--;\n");
                break;
            }
            // ★★★ 2a — 빠른 `spawn send`: 칸에 처리 코드의 빠른 판(어댑터) · 그 액터의 바이트 · 정수 인자를 넣는다(cbe_kind_run 이 모양을 보였다).
            //   검사의 차례와 말은 태그 경로(아래 IRW_ASEND)와 같다 — 묶인 우편함이 찼나, 칸이 다 찼나.
            case IRW_ASEND: {
                const proven_size_t c_ = IR_CALL_IDX(in->a);
                const low_ir_def_t *h_ = &ir->defs[c_];
                const int np_ = (int)h_->nparams, b_ = ks.n - np_, home_ = ks.o[b_];
                const low_ir_struct_t *S_ = &ir->structs[h_->param_sidx[0]];
                low_fpf(out, "    {{ int box_ = fa{}_;\n"
                             "      if (LW_UNLIKELY(box_ < 0)) lw_panic(\"internal: an actor spawned on the fast path has no home (2a)\");\n", PROVEN_ARG((int)(home_)));
                if (S_->mailbox_kind == 1)
                    low_fpf(out, "      if (lw_amb_pend(box_) >= {}ll) lw_panic(\"the actor's bounded mailbox is full — "
                                 "`spawn send` would exceed `mailbox bounded N` pending messages (drain it first, or raise N)\");\n",
                            PROVEN_ARG((long long)((long long)S_->mailbox_cap)));
                low_puts(out, "      if (lw_amb_full())"
                      " lw_panic(\"the task/message queue is exhausted — too many messages and tasks wait at once"
                      " (docs/runtime-pools.md; on the freestanding floor raise it with -DLW_T0_MBOX=N)\");\n");
                low_puts(out, "      int qi_ = lw_amb_push(box_); lw_ambox[qi_].qf = lw_q_"); put_sym(out, h_);
                low_fpf(out, "; lw_ambox[qi_].nargs = {}; LW_SET_NOY(qi_, 1);\n", PROVEN_ARG((int)(np_ - 1)));
                for (int g = 0; g + 1 < np_; g++)
                    low_fpf(out, "      lw_ambox[qi_].args[{}] = lw_int(st[sp-{}]);\n", PROVEN_ARG((int)(g)), PROVEN_ARG((int)(np_ - 1 - g)));
                low_fpf(out, "      sp -= {}; lw_ambox[qi_].self = rs[--rsp]; }}\n    st[sp++] = 0;\n", PROVEN_ARG((int)(np_ - 1)));
                ks.n = b_; ks.o[ks.n] = -1; ks.k[ks.n] = K_INT; ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0; ks.n++;
                break;
            }
            case IRW_DRAIN: {
                const int home_ = ks.o[ks.n - 1];
                // ★ 처리 코드는 이 op 의 깊이 + 1 에서 돈다(VM 의 depth + 1) — 전역에 지역 깊이를 적어 둔다(W-20261110-2349)
                low_fpf(out, "    rsp--; {{ int dsv_ = lw_depth_tls(); lw_depth_tls_set(lw_depth); lw_drain(fa{}_); lw_depth_tls_set(dsv_); }} st[sp++] = 0;\n", PROVEN_ARG((int)(home_)));
                break;
            }
            case IRW_SCHED:
                low_puts(out, "    { int dsv_ = lw_depth_tls(); lw_depth_tls_set(lw_depth); lw_schedule(); lw_depth_tls_set(dsv_); } st[sp++] = 0;\n");
                break;
            case IRW_WRAP_SOME:
                if (ks.k[ks.n-1] >= K_REC && ks.k[ks.n-1] < K_VIEW) {   // ★ 레코드를 감싼다 → ws[].r
                    int wsx = ks.k[ks.n-1] - K_REC;
                    if (cbe_optrec_sl(ir, K_OPT, (kx_t)(kc_sx_emit(wsx) + 1), 0))   // ★ 슬라이스 칸도 함께 싼다(평행 칸 wssl)
                        low_fpf(out, "    memcpy(ws[wsp].r, rs[--rsp], sizeof ws[0].r); memcpy(wssl[wsp], rssl[rsp], sizeof wssl[0]); ws[wsp].tag = 1; wsp++;\n");
                    else
                    low_fpf(out, "    memcpy(ws[wsp].r, rs[--rsp], sizeof ws[0].r); ws[wsp].tag = 1; wsp++;\n");
                    // ★ 레코드를 감싼 option 은 **뷰가 아니다** → fl=0. 안 지우면 슬롯에 남은 낡은 fl(예:
                    //   `len view_array f32` 가 남긴 fl=1)을 물려받아 some_value 가 뷰 분기(ss[])로 새어
                    //   레코드 첫 필드를 포인터로 역참조한다(native SEGV · VM≠native). 시뮬레이터도 동일.
                    ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = (kx_t)(kc_sx_emit(wsx) + 1); ks.fl[ks.n-1] = 0;
                    break;
                }
                if (ks.k[ks.n-1] >= K_VIEW && ks.k[ks.n-1] < K_SVIEW) {   // ★ 2026-11-01 — 구조체 뷰를 감싼다(`try.view` 와 같은 모양)
                    const int vsx_ = ks.k[ks.n-1] - K_VIEW;
                    low_puts(out, "    ws[wsp].s = ss[--ssp]; ws[wsp].v = 0; ws[wsp].tag = 1; wsp++;\n");
                    ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = (kx_t)(kc_sx_emit(vsx_) + 1); ks.fl[ks.n-1] = 1; ks.vn[ks.n-1] = 0; ks.o[ks.n-1] = -1;
                    break;
                }
                if (ks.k[ks.n-1] == K_SL) {   // ★ WO-0222 — 슬라이스를 감싼다(폭 · 표식은 vn · fl 로 — 시뮬레이터와 같다)
                    low_puts(out, "    ws[wsp].s = ss[--ssp]; ws[wsp].v = 0; ws[wsp].tag = 1; wsp++;\n");
                    { const kx_t w_ = ks.ve[ks.n-1] ? ks.ve[ks.n-1] : 1;
                      ks.k[ks.n-1] = K_OPTSL; ks.ve[ks.n-1] = 0; ks.vn[ks.n-1] = (unsigned char)(w_ > 1 ? w_ : 0); ks.o[ks.n-1] = -1; }
                    break;
                }
                if (ks.k[ks.n-1] == K_OPT && ks.ve[ks.n-1] == 0 && ks.fl[ks.n-1] == 0) {   // ★ 겹 — 안 태그를 t2 로
                    low_puts(out, "    ws[wsp-1].t2 = ws[wsp-1].tag; ws[wsp-1].tag = 1;\n");
                    break;
                }
                low_puts(out, "    ws[wsp].v = st[--sp]; ws[wsp].tag = 1; wsp++;\n");
                break;
            // ★★★★ WO-0222 — 뿌리에서 깎는다. 태그 경로와 **같은 함수**(`lw_root_take`)·같은 규칙(음수 → none, 못 얻으면 none).
            //   박스 풀을 안 쓰므로 박스 가드도 없다.
            case IRW_ALLOCB:
                low_fpf(out, "    {{ long long n_ = st[--sp]; unsigned char *b_ = (n_ < 0 || LW_NOFIT(n_)) ? 0 : lw_root_take({}, (size_t)n_);\n"
                             "      if (!b_) {{ ws[wsp].v = 0; ws[wsp].tag = 2; }}\n"
                             "      else {{ ws[wsp].s.p = b_; ws[wsp].s.n = (size_t)n_; ws[wsp].v = 0; ws[wsp].tag = 1; }} wsp++; }}\n",
                        PROVEN_ARG((int)((int)in->a)));
                break;
            case IRW_GROWB:   // RFC-0193 A
                low_fpf(out, "    {{ long long n_ = st[--sp]; lw_sl o_ = ss[--ssp]; unsigned char *b_ = (n_ < 0 || LW_NOFIT(n_)) ? 0 : lw_root_grow({}, (const unsigned char *)o_.p, o_.n, (size_t)n_);\n"
                             "      if (!b_) {{ ws[wsp].v = 0; ws[wsp].tag = 2; }}\n"
                             "      else {{ ws[wsp].s.p = b_; ws[wsp].s.n = (size_t)n_; ws[wsp].v = 0; ws[wsp].tag = 1; }} wsp++; }}\n",
                        PROVEN_ARG((int)((int)in->a)));
                break;
            case IRW_RMARK:
                low_fpf(out, "    st[sp++] = (long long)lw_root_open({});\n", PROVEN_ARG((int)((int)in->a)));
                break;
            case IRW_RRESET:
                low_fpf(out, "    lw_root_reset({}, (size_t)st[--sp]);\n", PROVEN_ARG((int)((int)in->a)));
                break;
            case IRW_WRAP_OK:
                if (ks.k[ks.n-1] >= K_REC && ks.k[ks.n-1] < K_VIEW) {   // ★ 레코드를 감싼다 → ws[].r
                    int wsx = ks.k[ks.n-1] - K_REC;
                    if (cbe_optrec_sl(ir, K_OPT, (kx_t)(kc_sx_emit(wsx) + 1), 0))   // ★ 슬라이스 칸도 함께 싼다(평행 칸 wssl)
                        low_fpf(out, "    memcpy(ws[wsp].r, rs[--rsp], sizeof ws[0].r); memcpy(wssl[wsp], rssl[rsp], sizeof wssl[0]); ws[wsp].tag = 3; wsp++;\n");
                    else
                    low_fpf(out, "    memcpy(ws[wsp].r, rs[--rsp], sizeof ws[0].r); ws[wsp].tag = 3; wsp++;\n");
                    // ★ 레코드를 감싼 result 도 뷰가 아니다 → fl=0(WRAP_SOME 과 같은 이유·같은 SEGV).
                    ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = (kx_t)(kc_sx_emit(wsx) + 1); ks.fl[ks.n-1] = 0;
                    break;
                }
                if (ks.k[ks.n-1] == K_OPT && ks.ve[ks.n-1] == 0 && ks.fl[ks.n-1] == 0) {   // ★ 겹 — 안 태그를 t2 로
                    low_puts(out, "    ws[wsp-1].t2 = ws[wsp-1].tag; ws[wsp-1].tag = 3;\n");
                    break;
                }
                low_puts(out, "    ws[wsp].v = st[--sp]; ws[wsp].tag = 3; wsp++;\n");
                break;
            case IRW_WRAP_NONE:
                low_puts(out, "    ws[wsp].v = 0; ws[wsp].tag = 2; wsp++;\n");
                break;
            case IRW_WRAP_ERR:
                low_fpf(out, "    ws[wsp].v = {}ll; ws[wsp].tag = 4; wsp++;\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_ISSOME:
                low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                      " if (LW_UNLIKELY(w_->tag != 1 && w_->tag != 2)) lw_panic(\"is_some needs an option\");"
                      " st[sp++] = (w_->tag == 1); }\n");
                break;
            case IRW_ISOK: case IRW_ISERR:
                low_fpf(out, "    {{ const lw_r *w_ = &ws[--wsp];"
                             " if (LW_UNLIKELY(w_->tag != 3 && w_->tag != 4)) lw_panic(\"{} needs a result\");"
                             " st[sp++] = (w_->tag == {}); }}\n",
                        proven_arg_cstr(in->w == IRW_ISOK ? "is_ok" : "is_error"), PROVEN_ARG((int)(in->w == IRW_ISOK ? 3 : 4)));
                break;
            case IRW_SOMEVAL:
                // ★★★ 2026-11-02 (W-20261102-0024) — 벗긴 값은 **스택 임시**다(종류 실행과 같다 — st.o = -1). 전에는 감싼 값이 든 지역 번호를
                //   물려받아, 그 값을 넘기는 부름이 그 번호의 레코드 칸(`rloc[o]` — 채운 적 없는 NULL)을 넘겼다: kvstore 의 `bench` 가
                //   `pool.release kv_bench_rec. p. some_value h. .` 에서 세그폴트로 죽었다(v1.25.1 · 그 전부터).
                if (ks.k[ks.n-1] == K_OPT2) {   // ★ 겹을 벗긴다 — 안 태그가 바깥이 된다
                    low_puts(out, "    { lw_r *w_ = &ws[wsp-1];"
                          " if (LW_UNLIKELY(w_->tag == 2)) lw_panic(\"some_value of none\");"
                          " if (LW_UNLIKELY(w_->tag != 1)) lw_panic(\"some_value needs an option\");"
                          " w_->tag = w_->t2; w_->t2 = 0; }\n");
                    break;
                }
                if (ks.k[ks.n-1] == K_OPTSL) {   // ★ WO-0222 — 바이트 슬라이스를 꺼낸다
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                          " if (LW_UNLIKELY(w_->tag == 2)) lw_panic(\"some_value of none\");"
                          " if (LW_UNLIKELY(w_->tag != 1)) lw_panic(\"some_value needs an option\");"
                          " ss[ssp++] = w_->s; }\n");
                    break;
                }
                if (ks.ve[ks.n-1] && ks.fl[ks.n-1]) {   // ★ 뷰를 감쌌으면 ss[] 로 꺼낸다
                    kind_t vx = (kind_t)(K_VIEW + kc_sx_emit(ks.ve[ks.n-1] - 1));
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                          " if (LW_UNLIKELY(w_->tag == 2)) lw_panic(\"some_value of none\");"
                          " if (LW_UNLIKELY(w_->tag != 1)) lw_panic(\"some_value needs an option\");"
                          " ss[ssp++] = w_->s; }\n");
                    (void)vx; break;
                }
                if (ks.ve[ks.n-1]) {   // ★ 레코드를 감쌌으면 rs[] 로 꺼낸다
                    kind_t rx = (kind_t)(K_REC + kc_sx_emit(ks.ve[ks.n-1] - 1));
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                          " if (LW_UNLIKELY(w_->tag == 2)) lw_panic(\"some_value of none\");"
                          " if (LW_UNLIKELY(w_->tag != 1)) lw_panic(\"some_value needs an option\");"
                          " rs[rsp] = rsb[rsp]; memcpy(rs[rsp], w_->r, LW_RECB); rsp++; }\n");
                    if (cbe_optrec_sl(ir, K_OPT, ks.ve[ks.n-1], 0))   // ★ 싼 레코드의 슬라이스 칸을 벗긴 자리로(방금 꺼낸 ws 자리 = wsp)
                        low_puts(out, "    memcpy(rssl[rsp-1], wssl[wsp], sizeof rssl[0]);\n");
                    (void)rx; break;
                }
                low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                      " if (LW_UNLIKELY(w_->tag == 2)) lw_panic(\"some_value of none\");"
                      " if (LW_UNLIKELY(w_->tag != 1)) lw_panic(\"some_value needs an option\");"
                      " st[sp++] = w_->v; }\n");
                break;
            case IRW_OKVAL:
                if (ks.k[ks.n-1] == K_OPT2) {   // ★ 겹을 벗긴다 — 안 태그가 바깥이 된다
                    low_puts(out, "    { lw_r *w_ = &ws[wsp-1];"
                          " if (LW_UNLIKELY(w_->tag == 4)) lw_panic(\"ok_value of an error\");"
                          " if (LW_UNLIKELY(w_->tag != 3)) lw_panic(\"ok_value needs a result\");"
                          " w_->tag = w_->t2; w_->t2 = 0; }\n");
                    break;
                }
                if (ks.ve[ks.n-1] && ks.fl[ks.n-1]) {   // ★ 뷰를 감쌌으면 ss[] 로 꺼낸다
                    kind_t vx = (kind_t)(K_VIEW + kc_sx_emit(ks.ve[ks.n-1] - 1));
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                          " if (LW_UNLIKELY(w_->tag == 4)) lw_panic(\"ok_value of an error\");"
                          " if (LW_UNLIKELY(w_->tag != 3)) lw_panic(\"ok_value needs a result\");"
                          " ss[ssp++] = w_->s; }\n");
                    (void)vx; break;
                }
                if (ks.ve[ks.n-1]) {   // ★ 레코드를 감쌌으면 rs[] 로 꺼낸다
                    kind_t rx = (kind_t)(K_REC + kc_sx_emit(ks.ve[ks.n-1] - 1));
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                          " if (LW_UNLIKELY(w_->tag == 4)) lw_panic(\"ok_value of an error\");"
                          " if (LW_UNLIKELY(w_->tag != 3)) lw_panic(\"ok_value needs a result\");"
                          " rs[rsp] = rsb[rsp]; memcpy(rs[rsp], w_->r, LW_RECB); rsp++; }\n");
                    if (cbe_optrec_sl(ir, K_OPT, ks.ve[ks.n-1], 0))
                        low_puts(out, "    memcpy(rssl[rsp-1], wssl[wsp], sizeof rssl[0]);\n");
                    (void)rx; break;
                }
                low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                      " if (LW_UNLIKELY(w_->tag == 4)) lw_panic(\"ok_value of an error\");"
                      " if (LW_UNLIKELY(w_->tag != 3)) lw_panic(\"ok_value needs a result\");"
                      " st[sp++] = w_->v; }\n");
                break;
            case IRW_ERRVAL:
                low_puts(out, "    { const lw_r *w_ = &ws[--wsp];"
                      " if (LW_UNLIKELY(w_->tag == 3)) lw_panic(\"error_value of an ok\");"
                      " if (LW_UNLIKELY(w_->tag != 4)) lw_panic(\"error_value needs a result\");"
                      " st[sp++] = w_->v; }\n");
                break;
            case IRW_ELSE_NONE:
                low_puts(out, "    if (ws[wsp-1].tag == 4) { ws[wsp-1].tag = 2; ws[wsp-1].v = 0; }"
                      " else ws[wsp-1].tag = 1;\n");
                break;
            case IRW_ELSE_ERR:
                low_fpf(out, "    if (ws[wsp-1].tag == 2) {{ ws[wsp-1].tag = 4; ws[wsp-1].v = {}ll; }}"
                             " else ws[wsp-1].tag = 3;\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_TRY:
                // ★★★ **오류를 조기 반환한다 — 그리고 깊이 원장을 되돌린다.**
                //   태그 경로는 그것을 **안 했다**: 오류를 128번 넘게 전파하면 죽었다.
                //   같은 실수를 여기서 반복하지 않는다(그리고 게이트가 지킨다).
                if (ks.k[ks.n-1] == K_OPT) {
                    low_puts(out, "    { const lw_r *w_ = &ws[--wsp]; if (w_->tag == 4) { lw_depth--; ");
                    switch (cbe_ret_class(g_cur_di)) {
                        case CBE_RC_OI: low_puts(out, "lw_oi q_; q_.v = w_->v; q_.tag = 4; return q_;"); break;
                        case CBE_RC_FULL: low_puts(out, "return *w_;"); break;
                        default: low_puts(out, "lw_panic(\"`try` in an op that does not return a result\");"); break;
                    }
                    low_puts(out, " } st[sp++] = w_->v; }\n");
                }
                break;
            case IRW_ASSERT:
                // ★★★ **계약은 빠른 경로에서도 계약이다** — 그리고 여기서도 **차갑다**.
                //   증명된 출구 검사는 **실제로 지운다**(그것이 계약이 사 주는 성능이다).
                if ((in->a & 3) && (in->a & IR_POL_PROVEN)) low_puts(out, "    sp--;\n");
                else low_fpf(out, "    if (LW_UNLIKELY(!st[sp-1])) lw_panic(\"{}\"); sp--;\n",
                             proven_arg_cstr(cbe_assert_msg(d, in)));
                break;
            case IRW_PANIC:
                if (in->a == IR_PANIC_SINKFULL) { low_puts(out, "    lw_panic(\"" LW_SINKFULL_MSG "\");\n"); break; } // ★ X-0065
                if (in->a == IR_PANIC_ENUMCAST) { low_puts(out, "    lw_panic(\"" LW_ENUMCAST_MSG "\");\n"); break; }
                if (in->a == IR_PANIC_NODEKIDS) { low_puts(out, "    lw_panic(\"" LW_NODEKIDS_MSG "\");\n"); break; }
                low_puts(out, "    lw_upanic(\"the program called `panic`\");\n"); break;
            // ★★★ **asm 문장 — 빠른 경로** (RFC-0042 D11). 피연산자 없는 형태만 여기 온다
            //   (있으면 cbe_mark_scalar 가 이 def 을 태그 경로로 보내며 **이유를 말한다**).
            //   ☞ 타깃 대조는 이미 검사 단계가 했다(RFC-0041 D9) — 여기는 백스톱이다.
            case IRW_ASM: {
                const low_ir_asm_t *A = &ir->asms[in->a];
                // ★ 이 자리는 값을 돌려줄 수 없다(void 이미터). 그래서 백스톱은 **C 가 거절하게**
                //   만든다 — 조용히 다른 ISA 의 명령을 싣느니 `#error` 로 서게 한다.
                if (!cbe_asm_target_ok(A->target)) {
                    low_fpf(low_stderr(), "E-ASM-TARGET: this asm is written for `{}` and this build "
                            "targets `{}`\n",
                            low_sv((const char *)A->target.ptr, (int)A->target.size), proven_arg_cstr(low_ir_target()->name));
                    low_puts(out, "\n#error \"E-ASM-TARGET: assembly for another target reached emission\"\n");
                }
                low_puts(out, "    __asm__ __volatile__ (\n        ");
                cbe_asm_tmpl(out, A);
                low_puts(out, "\n        : : : ");
                { proven_size_t n = 0;
                  for (proven_size_t k = 0; k < A->nclob; k++) {
                      if (proven_u8str_view_eq(A->clob[k], proven_u8str_view_from_cstr("flags")))
                          low_fpf(out, "{}\"cc\"", proven_arg_cstr(n++ ? ", " : ""));
                      else low_fpf(out, "{}\"{}\"", proven_arg_cstr(n++ ? ", " : ""),
                                   low_sv((const char *)A->clob[k].ptr, (int)A->clob[k].size));
                  } }
                low_puts(out, ");\n    st[sp++] = 0;\n");
                ks.o[ks.n] = -1; ks.k[ks.n++] = K_INT;
                break;
            }
            case IRW_CAST:
                if ((in->a & 0xff) == 0) {                 // → f64 · f32(IR_CAST_F32)
                    // ★ RFC-0157 §8-13 — f32 가 대상이면 한 번에 f32 로 반올림한다(VM 의 IRW_CAST 와 같은 식)
                    const bool to32 = (in->a & IR_CAST_F32) != 0;
                    if (ks.k[ks.n-1] == K_INT) {
                        const bool uns_ = (in->a & IR_SRC_UNS) != 0;   // ★ RFC-0157 §8-14 — 부호 없는 원천은 부호 없이 읽는다(VM 과 같다)
                        low_puts(out, uns_ ? (to32 ? "    fs[fsp++] = (double)(float)(unsigned long long)st[--sp];\n" : "    fs[fsp++] = (double)(unsigned long long)st[--sp];\n")
                                   : (to32 ? "    fs[fsp++] = (double)(float)st[--sp];\n" : "    fs[fsp++] = (double)st[--sp];\n"));
                        ks.k[ks.n-1] = K_FLT;
                        if (in->a & IR_CAST_NARROW)   // ★ RFC-0157 §8-15 — 정수 원천은 유한하다: 무한대가 되면 넘친 것이다
                            low_puts(out, "    if (LW_UNLIKELY(fs[fsp-1] > 3.4028234663852886e38 || fs[fsp-1] < -3.4028234663852886e38)) lw_panic(\"" IR_NARROW_F32_MSG "\");\n");
                    } else if (to32 && (in->a & IR_CAST_NARROW))   // ★ §8-15 — 유한한 f64 가 f32 를 넘치면 멈춘다(무한대 · NaN 은 그대로)
                        low_puts(out, "    { double s_ = fs[fsp-1], r_ = (double)(float)s_; if (LW_UNLIKELY((r_ > 3.4028234663852886e38 || r_ < -3.4028234663852886e38) && s_ == s_ && s_ <= 1.7976931348623157e308 && s_ >= -1.7976931348623157e308)) lw_panic(\"" IR_NARROW_F32_MSG "\"); fs[fsp-1] = r_; }\n");
                    else if (to32) low_puts(out, "    fs[fsp-1] = (double)(float)fs[fsp-1];\n");   // 이미 f64 면 항등
                } else if (in->a & 0x40000) {              // narrow_try → some|none (ws[])
                    if (ks.k[ks.n-1] == K_FLT)   // ★ 2026-11-11 — 부동 원천은 참값으로 잰다(lw_narrow_fits_f · VM 과 같다)
                        low_fpf(out, "    {{ long long x_; if (lw_narrow_fits_f({}, fs[--fsp], &x_)) {{ ws[wsp].tag = 1; ws[wsp].v = x_; }}"
                                     " else {{ ws[wsp].tag = 2; ws[wsp].v = 0; }} wsp++; }}\n", PROVEN_ARG((long long)((long long)in->a)));
                    else
                    low_fpf(out, "    {{ long long x_ = st[--sp];"
                                 " if (lw_narrow_fits({}, x_)) {{ ws[wsp].tag = 1; ws[wsp].v = x_; }}"
                                 " else {{ ws[wsp].tag = 2; ws[wsp].v = 0; }} wsp++; }}\n", PROVEN_ARG((long long)((long long)in->a)));
                    ks.k[ks.n-1] = K_OPT; ks.ve[ks.n-1] = 0; ks.vn[ks.n-1] = 0; ks.fl[ks.n-1] = 0;
                } else if (ks.k[ks.n-1] == K_FLT) {        // f64 → 정수 폭
                    low_fpf(out, "    st[sp++] = lw_cast_fi({}, fs[--fsp]);\n", PROVEN_ARG((long long)((long long)in->a)));   /* ★ 2026-11-11 — 참값으로 잰다 */
                    ks.k[ks.n-1] = K_INT;
                } else
                    low_fpf(out, "    st[sp-1] = lw_cast_i({}, st[sp-1]);\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_NEG:
                if (ks.k[ks.n-1] == K_VEC) {   // ★ 2026-11-03 (W-20261103-2113) — 레인마다: 정수는 감는다(제 폭의 칸에 담으면 C 가 자른다) · 부동은 부호를 뒤집는다
                    const int ln_ = (int)ks.vn[ks.n-1], ez_ = (int)ks.ve[ks.n-1]; const char *m_ = lw_vmem((unsigned)ez_);
                    if (ks.fl[ks.n-1] == CBE_FL_FLT)
                        low_fpf(out, "    for (int k_ = 0; k_ < {}; k_++) vs[vsp-1].{}[k_] = lw_f2b(-lw_b2f(vs[vsp-1].{}[k_], {}), {});\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(m_), proven_arg_cstr(m_), PROVEN_ARG((int)(ez_)), PROVEN_ARG((int)(ez_)));
                    else
                        low_fpf(out, "    for (int k_ = 0; k_ < {}; k_++) vs[vsp-1].{}[k_] = 0ull - (unsigned long long)vs[vsp-1].{}[k_];\n", PROVEN_ARG((int)(ln_)), proven_arg_cstr(m_), proven_arg_cstr(m_));
                    ks.o[ks.n-1] = -1;
                    break;
                }
                if (ks.k[ks.n-1] == K_FLT) low_puts(out, "    fs[fsp-1] = -fs[fsp-1];\n");
                else low_fpf(out, "    st[sp-1] = lw_negs_i({}, st[sp-1]);\n", PROVEN_ARG((long long)((long long)in->a)));   // 넘치면 멈춘다 (RFC-0052 D4)
                break;
            case IRW_DIV:
                if (ks.n >= 2 && ks.k[ks.n-1] == K_VEC && ks.k[ks.n-2] == K_VEC) goto vecdiv_;   // ★ 2026-11-01 — 부동 레인의 나눗셈(전에는 정수 나눗셈으로 떨어졌다)
                if (ks.k[ks.n-1] == K_FLT)
                    low_fpf(out, "    fs[fsp-2] = lw_fround({}, fs[fsp-2] / fs[fsp-1]); fsp--;\n",
                            PROVEN_ARG((long long)((long long)in->a)));
                else
                    low_fpf(out, "    st[sp-2] = lw_divs_i({}, st[sp-2], st[sp-1]); sp--;\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_MOD:
                if (ks.n >= 2 && ks.k[ks.n-1] == K_VEC && ks.k[ks.n-2] == K_VEC) {   // ★ 2026-11-03 — 레인마다 스칼라 `mod`(종류 실행과 짝 · lw_vmod1 은 태그 경로와 같은 함수)
                    const int ln_ = (int)ks.vn[ks.n-1], ez_ = (int)ks.ve[ks.n-1]; const char *m_ = lw_vmem((unsigned)ez_);
                    low_fpf(out, "    {{ vsp--; for (int k_ = 0; k_ < {}; k_++)\n"
                                 "        vs[vsp-1].{}[k_] = lw_vmod1(vs[vsp-1].{}[k_], vs[vsp].{}[k_], {}, {}); }}\n",
                            PROVEN_ARG((int)(ln_)), proven_arg_cstr(m_), proven_arg_cstr(m_), proven_arg_cstr(m_), PROVEN_ARG((int)(ez_)), PROVEN_ARG((int)(ks.fl[ks.n-1] == CBE_FL_SGN)));
                    break;
                }
                low_fpf(out, "    st[sp-2] = lw_mods_i({}, st[sp-2], st[sp-1]); sp--;\n", PROVEN_ARG((long long)((long long)in->a))); break;
            case IRW_EQ: case IRW_NE:
                if (ks.k[ks.n-1] == K_VEC) goto veccmp_;   // ★ 2026-11-01 — 벡터의 `eq` · `ne` 도 마스크다(전에는 정수 비교로 떨어져 엉뚱한 칸을 견줬다)
                if (ks.k[ks.n-1] == K_FLT)
                    low_fpf(out, "    st[sp++] = (fs[fsp-2] {} fs[fsp-1]); fsp -= 2;\n",
                            proven_arg_cstr(in->w == IRW_EQ ? "==" : "!="));
                else
                    low_fpf(out, "    st[sp-2] = (st[sp-2] {} st[sp-1]); sp--;\n",
                            proven_arg_cstr(in->w == IRW_EQ ? "==" : "!="));
                break;
            case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
                if (ks.k[ks.n-1] == K_VEC) {
                  veccmp_:;
                    int ln = (int)ks.vn[ks.n-1], ez_ = (int)ks.ve[ks.n-1];
                    const char *c2 = in->w == IRW_LT ? "<" : in->w == IRW_LE ? "<="
                                   : in->w == IRW_GT ? ">" : in->w == IRW_GE ? ">=" : in->w == IRW_EQ ? "==" : "!=";
                    const char *cm = lw_vmem((unsigned)ez_);
                    // ★★ 2026-11-01 (W-20261101-1828) — 레인을 그 표식대로 읽는다(VM 과 같다): 부동이면 비트를 double 로(전에는 비트를 무부호로 견줘
                    //   −1.0 < 0 이 거짓이었다), 부호 있는 레인이면 부호를 늘려서.
                    char la_[96], lb_[96];
                    if (ks.fl[ks.n-1] == CBE_FL_FLT) {
                        low_bfmt(la_, sizeof la_, "lw_b2f(vs[vsp].{}[k_], {})", proven_arg_cstr(cm), PROVEN_ARG((int)(ez_))); low_bfmt(lb_, sizeof lb_, "lw_b2f(vs[vsp+1].{}[k_], {})", proven_arg_cstr(cm), PROVEN_ARG((int)(ez_)));
                    } else if (ks.fl[ks.n-1] == CBE_FL_SGN) {
                        const char *sc_ = ez_ == 1 ? "int8_t" : ez_ == 2 ? "int16_t" : ez_ == 4 ? "int32_t" : "int64_t";
                        low_bfmt(la_, sizeof la_, "(long long)({})vs[vsp].{}[k_]", proven_arg_cstr(sc_), proven_arg_cstr(cm)); low_bfmt(lb_, sizeof lb_, "(long long)({})vs[vsp+1].{}[k_]", proven_arg_cstr(sc_), proven_arg_cstr(cm));
                    } else {
                        low_bfmt(la_, sizeof la_, "vs[vsp].{}[k_]", proven_arg_cstr(cm)); low_bfmt(lb_, sizeof lb_, "vs[vsp+1].{}[k_]", proven_arg_cstr(cm));
                    }
                    low_fpf(out, "    {{ long long m_ = 0; vsp -= 2;\n"
                                 "      for (int k_ = 0; k_ < {}; k_++)"
                                 " if ({} {} {}) m_ |= 1ll << k_;\n"
                                 "      st[sp++] = m_; }}\n", PROVEN_ARG((int)(ln)), proven_arg_cstr(la_), proven_arg_cstr(c2), proven_arg_cstr(lb_));
                    { unsigned char lnn = ks.vn[ks.n-1];
                      ks.n--; ks.k[ks.n-1] = K_MASK; ks.vn[ks.n-1] = lnn; ks.o[ks.n-1] = -1; }
                    break;
                }
                if (ks.k[ks.n-1] == K_FLT)
                    low_fpf(out, "    st[sp++] = (fs[fsp-2] {} fs[fsp-1]); fsp -= 2;\n",
                            proven_arg_cstr(in->w == IRW_LT ? "<" : in->w == IRW_LE ? "<=" : in->w == IRW_GT ? ">" : ">="));
                else
                    low_fpf(out, "    st[sp-2] = lw_cmps_i({}, {}, st[sp-2], st[sp-1]); sp--;\n",
                            PROVEN_ARG((long long)((long long)in->a)),
                            PROVEN_ARG((int)(in->w == IRW_LT ? 2 : in->w == IRW_LE ? 3 : in->w == IRW_GT ? 4 : 5)));
                break;
            case IRW_AND:   low_puts(out, "    st[sp-2] = (st[sp-2] && st[sp-1]); sp--;\n"); break;
            case IRW_OR:    low_puts(out, "    st[sp-2] = (st[sp-2] || st[sp-1]); sp--;\n"); break;
            case IRW_NOT:   low_puts(out, "    st[sp-1] = !st[sp-1];\n"); break;
            case IRW_SELECT:
                if (ks.k[ks.n-1] == K_VEC && ks.k[ks.n-3] == K_MASK) {
                    int ln = (int)ks.vn[ks.n-1];
                    const char *sm = lw_vmem((unsigned)ks.ve[ks.n-1]);
                    low_fpf(out, "    {{ long long m_ = st[--sp]; vsp -= 2;\n"
                                 "      for (int k_ = 0; k_ < {}; k_++)\n"
                                 "        vs[vsp].{}[k_] = (m_ >> k_) & 1 ? vs[vsp].{}[k_] : vs[vsp+1].{}[k_];\n"
                                 "      vsp++; }}\n", PROVEN_ARG((int)(ln)), proven_arg_cstr(sm), proven_arg_cstr(sm), proven_arg_cstr(sm));
                    break;
                }
                low_puts(out, "    st[sp-3] = st[sp-3] ? st[sp-2] : st[sp-1]; sp -= 2;\n"); break;
            case IRW_BR:
                low_fpf(out, "    goto L{};\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_BRZ:
                low_fpf(out, "    if (st[--sp] == 0) goto L{};\n", PROVEN_ARG((long long)((long long)in->a)));
                break;
            case IRW_SWITCH: {   // ★ MM9-B2 빠른 경로 — 점프 테이블 = typed C switch. 뒤 BR 런(span+1)을
                //   소비하고, 각 본문 타깃에 팝된 종류 상태를 전파한다(BR 을 안 찍으므로 직접).
                long long span = in->a;
                if (ks.n > 0) ks.n--;   // switch 값 pop
                low_puts(out, "    switch (st[--sp]) {\n");
                for (long long c = 0; c < span && (proven_size_t)(j + 1 + c) < d->ncode; c++) {
                    proven_i64 tgt = d->code[j + 1 + c].a;
                    low_fpf(out, "      case {}ll: goto L{};\n", PROVEN_ARG((long long)(c)), PROVEN_ARG((long long)((long long)tgt)));
                }
                if ((proven_size_t)(j + 1 + span) < d->ncode) {
                    proven_i64 dtgt = d->code[j + 1 + span].a;
                    low_fpf(out, "      default: goto L{};\n", PROVEN_ARG((long long)((long long)dtgt)));
                }
                low_puts(out, "    }\n");
                j += (proven_size_t)span + 1;   // 테이블 BR 소비
                break;
            }
            case IRW_RET:
                cbe_wb(ir, d, out);
                if (ks.n && cbe_optrec_sl(ir, ks.k[ks.n-1], ks.ve[ks.n-1], ks.fl[ks.n-1]))   // ★ 싼 레코드의 슬라이스 칸 → 반환 칸
                    low_puts(out, "    memcpy(lw_ret_rsl, wssl[wsp-1], sizeof lw_ret_rsl); ws[wsp-1].rs = lw_ret_rsl; lw_depth--; return ws[wsp-1];\n");
                else if (ks.n && (ks.k[ks.n-1] == K_OPT || ks.k[ks.n-1] == K_OPTSL || ks.k[ks.n-1] == K_OPT2))
                    low_puts(out, cbe_ret_class(g_cur_di) == CBE_RC_OS
                                      ? "    { lw_sl q_; if (ws[wsp-1].tag == 1) { q_.p = ws[wsp-1].s.p; q_.n = ws[wsp-1].s.n; } else { q_.p = lw_none_b; q_.n = 0; } lw_depth--; return q_; }\n"
                                  : cbe_ret_class(g_cur_di) == CBE_RC_OI
                                      ? "    { lw_oi q_; q_.v = ws[wsp-1].v; q_.tag = ws[wsp-1].tag; lw_depth--; return q_; }\n"
                                      : "    lw_depth--; return ws[wsp-1];\n");
                else if (cbe_ret_class(g_cur_di) == CBE_RC_FL && ks.n && ks.k[ks.n-1] == K_FLT)
                    low_puts(out, "    { lw_depth--; return fs[fsp-1]; }\n");
                else if (cbe_ret_class(g_cur_di) == CBE_RC_SL && ks.n && (ks.k[ks.n-1] == K_SL || ks.k[ks.n-1] == K_ROWS || ks.k[ks.n-1] >= K_VIEW))
                    low_puts(out, "    { lw_depth--; return ss[ssp-1]; }\n");
                else if (ks.n && ks.k[ks.n-1] == K_FLT)
                    low_puts(out, "    { lw_r r_; r_.v = 0; r_.f = fs[fsp-1]; r_.tag = 5; lw_depth--; return r_; }\n");
                else if (ks.n && ks.k[ks.n-1] == K_W128)   // ★ W-20261105-2304 — 128 비트는 바이트 칸으로(tag 11 · 받는 쪽이 memcpy 로 되읽는다)
                    low_puts(out, "    { lw_r r_ = {0}; lw_u128 w_ = lw_hs[lw_hsp-1]; memcpy(r_.r, &w_, sizeof w_); r_.tag = 11; lw_depth--; return r_; }\n");
                else if (ks.n && ks.k[ks.n-1] == K_INT && cbe_out_w128(d))   // 수 상수를 돌려준다 — 위 절반 0(종류 실행과 짝)
                    low_puts(out, "    { lw_r r_ = {0}; lw_u128 w_ = (lw_u128)(unsigned long long)st[sp-1]; memcpy(r_.r, &w_, sizeof w_); r_.tag = 11; lw_depth--; return r_; }\n");
                else if (ks.n && (ks.k[ks.n-1] == K_SL || ks.k[ks.n-1] == K_ROWS))   // ★ 줄의 나열도 (포인터, 줄 수) — 경계가 줄 모양으로 되짓는다(2026-11-01)
                    low_puts(out, "    { lw_r r_; r_.v = 0; r_.f = 0; r_.s = ss[ssp-1]; r_.tag = 6;"
                          " lw_depth--; return r_; }\n");
                else if (ks.n && ks.k[ks.n-1] >= K_VIEW && ks.k[ks.n-1] < K_SVIEW)
                    // ★ 구조체 뷰 반환 — (포인터,길이)는 r_.s 로, sidx 는 r_.v 로(태그 8).
                    low_fpf(out, "    {{ lw_r r_; r_.v = {}; r_.f = 0; r_.s = ss[ssp-1]; r_.tag = 8;"
                                 " lw_depth--; return r_; }}\n", PROVEN_ARG((int)((int)(ks.k[ks.n-1] - K_VIEW))));
                else if (ks.n && ks.k[ks.n-1] >= K_SVIEW)
                    // ★ 구조체 슬라이스 반환 — (포인터, 원소 수)는 r_.s 로, sidx 는 r_.v 로(태그 9).
                    low_fpf(out, "    {{ lw_r r_; r_.v = {}; r_.f = 0; r_.s = ss[ssp-1]; r_.tag = 9;"
                                 " lw_depth--; return r_; }}\n", PROVEN_ARG((int)((int)(ks.k[ks.n-1] - K_SVIEW))));
                else if (ks.n && ks.k[ks.n-1] >= K_REC && ks.k[ks.n-1] < K_VIEW) {
                    // ★ 반환하는 레코드가 **슬라이스 필드를 들 때만** 그 칸을 가리킨다
                    //   (RFC-0106 단계 4). 아무 레코드에나 `rssl` 을 쓰면 그 이름 때문에
                    //   16 칸이 잡히고, `check-frames` 가 +345% 로 문다 — 실제로 물렸다.
                    //   ☞ *참조하는 것만으로도 값이 든다: 안 쓰는 자리에서 이름을 꺼내지 않는다.*
                    const bool has_sl = cbe_struct_has_sl(ir, ks.k[ks.n-1] - K_REC);
                    // ★★ 2026-10-31 (W-20261031-2053) — 칸을 **스레드마다 하나인 반환 칸**(`lw_ret_rsl`)에 베껴 두고 그것을 가리킨다.
                    //   전에는 이 함수의 `rssl` 을 가리켰다 — 돌아오면 사라지는 자리다. 빠른 경로의 부른 쪽은 그 칸을 아예 안 읽어
                    //   레코드의 슬라이스 칸이 빈 채로 이어졌다(VM 8 · 네이티브 5 — 빠른 함수끼리 이런 레코드를 돌려줄 때, v1.24.0 에도 있었다).
                    //   부른 쪽은 돌아온 **바로 다음에** 제 칸으로 옮기므로(다른 부름보다 먼저) 하나로 넉넉하다.
                    // ★★ 2026-12-07 (W-20261207-2128 · 받은편지함 «zero-init» ①) — 레코드 칸(r)은 곧바로 통째로 덮으므로 `lw_r r_ = {0}` 로
                    //   전체(약 120 B)를 먼저 0 으로 채우지 않는다 — 글의 «memset 뒤 곧 덮어쓰기» 모양이다. 나머지 칸만 0(LW_R_HEAD0).
                    if (has_sl)
                        low_puts(out, "    { lw_r r_; LW_R_HEAD0(r_); memcpy(r_.r, rs[rsp-1], sizeof r_.r); memcpy(lw_ret_rsl, rssl[rsp-1], sizeof lw_ret_rsl);"
                              " r_.rs = lw_ret_rsl; r_.tag = 7; lw_depth--; return r_; }\n");
                    else
                        low_puts(out, "    { lw_r r_; LW_R_HEAD0(r_); memcpy(r_.r, rs[rsp-1], sizeof r_.r); r_.tag = 7;"
                              " lw_depth--; return r_; }\n");
                }
                else
                    if (cbe_ret_scalar(g_cur_di))
                        low_puts(out, "    { lw_depth--; return sp ? st[sp-1] : 0; }\n");
                    else if (cbe_ret_class(g_cur_di) != CBE_RC_FULL) cbe_put_ret_zero(out, g_cur_di);
                    else
                        low_puts(out, "    { lw_r r_; r_.v = sp ? st[sp-1] : 0; r_.f = 0; r_.tag = 0; lw_depth--; return r_; }\n");
                break;
            case IRW_CALL: {
                const low_ir_def_t *ce = &ir->defs[IR_CALL_IDX(in->a)];
                if ((in->a & IR_CALL_PDOPEN) && !d->canon_of) {   // ★ RFC-0171 — 첫 갈래: 이 블록을 나눌 수 있으면 갈래 칸을 짓는다
                    g_pd_cur = g_pd_id++;
                    proven_size_t ca_ = 0;
                    g_pd_n = cbe_pd_region(ir, d, j, &ca_, NULL); g_pd_j = 0; g_pd_close = ca_;
                    if (g_pd_n) {
                        low_puts(out, "    struct lw_pdt_"); put_sym(out, d);
                        low_fpf(out, "_{} pd{}_[{}];\n", PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_n));
                    }
                }
                const bool pd_defer_ = g_pd_n > 0 && (in->a & IR_CALL_PD) && j <= g_pd_close && g_pd_j < g_pd_n;
                proven_size_t ni = 0, ns = 0, nfl = 0, nbs = 0, nao = 0, nav = 0;
                for (proven_size_t q = 0; q < ce->nparams; q++) {
                    if ((ce->param_slice >> q) & 1u) ns++;
                    else if ((ce->param_struct >> q) & 1u) { /* ★ 레코드는 `car` 로 간다 */ }
                    else if ((ce->param_bset >> q) & 1u) nbs++;   // ★ 비트셋은 `cab` 로 (참조)
                    else if ((ce->param_flt >> q) & 1u) nfl++;
                    else if ((ce->param_opt >> q) & 1u) nao++;    // ★ option·result 는 `cao` 로
                    else if ((ce->param_vec >> q) & 1u) nav++;    // ★ 벡터는 `cav` 로
                    else if ((ce->param_w128 >> q) & 1u) ni += 2;  // ★ W-20261105-2304 — 128 비트는 정수 칸 둘
                    else ni++;
                }
                // ★★★ **계약은 빠른 경로에서도 계약이다** (RFC-0055 D3).
                if (!(in->a & IR_POL_PROVEN))
                    for (proven_size_t pi = 0; pi < ce->nparams && pi < LOW_MAX_PARAMS; pi++) {
                        if (!ce->prng[pi].has_rng || ((ce->param_slice >> pi) & 1u)) continue;
                        proven_size_t back = 0;
                        for (proven_size_t q = pi + 1; q < ce->nparams; q++)
                            if (!((ce->param_slice >> q) & 1u) && !((ce->param_w128 >> q) & 1u)) back++;   // ★ 128 비트는 `st` 에 없다
                        low_fpf(out,
                            "    if (LW_UNLIKELY(st[sp-{}] < {}ll || st[sp-{}] > {}ll))"
                            " lw_panic(\"argument is outside the parameter's declared range\");\n",
                            PROVEN_ARG((size_t)((size_t)(back + 1))), PROVEN_ARG((long long)((long long)ce->prng[pi].rlo)),
                            PROVEN_ARG((size_t)((size_t)(back + 1))), PROVEN_ARG((long long)((long long)ce->prng[pi].rhi)));
                    }
                proven_size_t nrs = 0;
                for (proven_size_t q = 0; q < ce->nparams; q++)
                    if ((ce->param_struct >> q) & 1u) nrs++;
                proven_size_t cidx0 = IR_CALL_IDX(in->a);
                unsigned cam = (cidx0 < g_optab_n) ? g_argmask[cidx0] : LWA_ALL;
                low_puts(out, "    {");
                if (cam & LWA_AI) low_fpf(out, " long long ci[{}]; (void)ci;", PROVEN_ARG((size_t)((size_t)(ni ? ni : 1))));
                if (cam & LWA_AS) low_fpf(out, " lw_sl cs[{}]; (void)cs;", PROVEN_ARG((size_t)((size_t)(ns ? ns : 1))));
                if (cam & LWA_AF) low_fpf(out, " double cf[{}]; (void)cf;", PROVEN_ARG((size_t)((size_t)(nfl ? nfl : 1))));
                if (cam & LWA_AR) low_fpf(out, " unsigned char *car[{}]; (void)car;", PROVEN_ARG((size_t)((size_t)(nrs ? nrs : 1))));
                if (cam & LWA_AB) low_fpf(out, " long long cab[{}]; (void)cab;", PROVEN_ARG((size_t)((size_t)(nbs ? nbs : 1))));
                if (cam & LWA_AO) low_fpf(out, " lw_r cao[{}]; (void)cao;", PROVEN_ARG((size_t)((size_t)(nao ? nao : 1))));
                if (cam & LWA_AV) low_fpf(out, " lw_v cav[{}]; (void)cav;", PROVEN_ARG((size_t)((size_t)(nav ? nav : 1))));
                // ★ 레코드의 슬라이스 칸(RFC-0106) — 호출자도 지어 넘긴다. 레코드 인자를
                //   넘기는 자리는 아래에서 이 칸을 채운다(안 채우면 0 이고, 그 자리는
                //   슬라이스 필드를 안 읽는 op 이다).
                // ★ 2026-10-31 — 칸의 자리는 **매개변수 번호**다(피호출자는 `rsl[q * LW_RECF]` 를 읽고 쓴다 · 경계 어댑터도 q 로 채운다).
                //   전에는 레코드 인자의 차례(br)로 채웠다 — 레코드가 첫 매개변수가 아니면 엇갈렸을 자리다(슬라이스 칸 레코드는 이 길이 막혀 있었다).
                if (cam & LWA_RSL) low_fpf(out, " lw_sl crsl[{} * LW_RECF] = {{{{0,0}}}}; (void)crsl;",
                                           PROVEN_ARG((size_t)((size_t)(ce->nparams ? ce->nparams : 1))));
                // ★★ 2026-11-01 (W-20261101-1150) — 칸이 가리키는 액터에게 말한다: 그 태그 쪽 레코드(`cbv`)를 이 자리의 버퍼(`cbx`)로 풀어 부르고 되쓴다.
                for (proven_size_t q = 0; q < ce->nparams; q++)
                    if (((ce->param_struct >> q) & 1u) && ks.k[ks.n - ce->nparams + q] == K_AREF)
                        low_fpf(out, " _Alignas(8) unsigned char cbx{}_[LW_RECB] = {{0}}; lowv cbv{}_;", PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)q)));
                low_puts(out, "\n");
                { proven_size_t bi = ni, bs = ns, bf = nfl, bb = nbs, bao = nao, bav = nav;
                  for (proven_size_t q = ce->nparams; q-- > 0; ) {
                      if ((ce->param_vec >> q) & 1u) {
                          // ★ 벡터 인자 — vs[] 레인을 그대로 넘긴다. 폭은 **피호출자의 선언**이
                          //   말한다(§9-4: 칸 전체가 아니라 값의 크기만 나른다).
                          low_fpf(out, "      vsp--; cav[{}] = vs[vsp];\n", PROVEN_ARG((size_t)((size_t)(--bav))));
                          continue;
                      }
                      if ((ce->param_opt >> q) & 1u) {
                          // ★ option·result 인자 — ws[] 의 (태그,값) 쌍을 그대로 넘긴다.
                          low_fpf(out, "      cao[{}] = ws[--wsp];\n", PROVEN_ARG((size_t)((size_t)(--bao))));
                          continue;
                      }
                      if ((ce->param_slice >> q) & 1u) {
                          // ★★★ 피호출자는 슬라이스를 **바이트로** 받아 view.array 로 원소 배열을 만든다.
                          //   그런데 우리 ss[]는 이미 view.array 된 **원소 수**일 수 있다 ⇒ 원소폭을
                          //   곱해 **바이트로 되돌린다**(안 하면 피호출자가 또 나눠 트랩한다 —
                          //   `pass_typed → take_typed` 에서 차등 스윕이 잡은 결함).
                          kind_t ak = ks.k[ks.n - ce->nparams + q];
                          kx_t sve = ks.ve[ks.n - ce->nparams + q];
                          if (!g_kc.no_elemsl) {
                              // ★ RFC-0109 단계 1 — 피호출자는 **원소 단위**로 받는다. 우리 슬롯이 이미 그 모양이면
                              //   그대로, 아직 바이트(레코드 필드에서 꺼낸 것 따위)면 **여기가 경계**다: 검사하고 나눈다.
                              if (ce->param_selem[q]) {
                                  int sx_ = ce->param_selem[q] - 1, stride_ = (int)ir->structs[sx_].total;
                                  proven_size_t b_ = --bs;   // ★ 인자 평가 순서에 기대지 않는다(-Wsequence-point 가 잡았다, WO-0179)
                                  if (ak == (kind_t)(K_SVIEW + kc_sx_emit(sx_)))
                                      low_fpf(out, "      cs[{}] = ss[--ssp];\n", PROVEN_ARG((size_t)(b_)));
                                  else
                                      low_fpf(out, "      cs[{}] = ss[--ssp]; if (LW_UNLIKELY(cs[{}].n % {}u))"
                                                   " lw_panic(\"view_array: slice length is not a multiple of the element size\"); cs[{}].n /= {}u;\n",
                                              PROVEN_ARG((size_t)(b_)), PROVEN_ARG((size_t)(b_)), PROVEN_ARG((int)(stride_)), PROVEN_ARG((size_t)(b_)), PROVEN_ARG((int)(stride_)));
                              } else {
                                  int w_ = cbe_pslice_w(ce, q); if (w_ <= 0) w_ = 1;
                                  proven_size_t b_ = --bs;
                                  if (w_ <= 1 || sve == (unsigned char)w_)
                                      low_fpf(out, "      cs[{}] = ss[--ssp];\n", PROVEN_ARG((size_t)(b_)));
                                  else
                                      low_fpf(out, "      cs[{}] = ss[--ssp]; if (LW_UNLIKELY(cs[{}].n % {}u))"
                                                   " lw_panic(\"view_array: slice length is not a multiple of the element size\"); cs[{}].n /= {}u;\n",
                                              PROVEN_ARG((size_t)(b_)), PROVEN_ARG((size_t)(b_)), PROVEN_ARG((int)(w_)), PROVEN_ARG((size_t)(b_)), PROVEN_ARG((int)(w_)));
                              }
                              continue;
                          }
                          proven_size_t b0_ = --bs;   // ★ 같은 병(인자 평가 순서) — 옛 규약 자리도 고친다
                          if (ak >= K_SVIEW) {   // ★ 구조체 슬라이스 — stride 로 바이트 복원
                              int stride = (int)ir->structs[ak - K_SVIEW].total;
                              low_fpf(out, "      cs[{}] = ss[--ssp]; cs[{}].n *= {};\n", PROVEN_ARG((size_t)(b0_)), PROVEN_ARG((size_t)(b0_)), PROVEN_ARG((int)(stride)));
                          } else if (sve > 1)
                              low_fpf(out, "      cs[{}] = ss[--ssp]; cs[{}].n *= {};\n", PROVEN_ARG((size_t)(b0_)), PROVEN_ARG((size_t)(b0_)), PROVEN_ARG((unsigned)((unsigned)sve)));
                          else
                              low_fpf(out, "      cs[{}] = ss[--ssp];\n", PROVEN_ARG((size_t)(b0_)));
                      }
                      else if ((ce->param_bset >> q) & 1u) {
                          // ★ 비트셋의 **집**에서 마스크를 싣는다(그리고 호출 뒤 되받는다).
                          int home = (int)ks.o[ks.n - ce->nparams + q];
                          low_fpf(out, "      sp--; cab[{}] = loc[{}];\n", PROVEN_ARG((size_t)((size_t)(--bb))), PROVEN_ARG((int)(home)));
                      }
                      else if ((ce->param_flt >> q) & 1u) low_fpf(out, "      cf[{}] = fs[--fsp];\n", PROVEN_ARG((size_t)((size_t)(--bf))));
                      else if ((ce->param_struct >> q) & 1u) {
                          // ★ 레코드가 그대로 인자가 된다 — 박스도 없다.
                          //   (callee 가 그 필드에 쓰는 op 이면 위에서 이미 거절했다.)
                          proven_size_t br = 0;
                          for (proven_size_t z = 0; z < q; z++) if ((ce->param_struct >> z) & 1u) br++;
                          kind_t ak = ks.k[ks.n - ce->nparams + q];
                          if (ak == K_AREF) {
                              // ★★ 2026-11-01 — 칸이 가리키는 액터: 비워 둔 손잡이(0)면 VM 처럼 멈춘다(정본 §10.2 (1d)).
                              char v0[32], b0[32];
                              low_bfmt(v0, sizeof v0, "cbv{}_", PROVEN_ARG((size_t)((size_t)q))); low_bfmt(b0, sizeof b0, "cbx{}_", PROVEN_ARG((size_t)((size_t)q)));
                              low_fpf(out, "      {} = lw_aref_out(ss[--ssp]);"
                                           " if (LW_UNLIKELY({}.tag != LWV_REC)) lw_panic(\"`send` on actor handle 0 — this actor was never spawned\");"
                                           " car[{}] = {};\n", proven_arg_cstr(v0), proven_arg_cstr(v0), PROVEN_ARG((size_t)((size_t)br)), proven_arg_cstr(b0));
                              cbe_emit_rec_unpack(out, ir, (int)ce->param_sidx[q], v0, b0, "crsl", (size_t)q, (cam & LWA_RSL) != 0);
                          } else if (ak >= K_VIEW && ak < K_SVIEW) {
                              // ★★★★ **경계가 사라졌다** (2026-08-03 — 표현 통합).
                              //   레코드도 이제 바이트이므로 뷰를 "푸는" 일이 없다: 같은
                              //   레이아웃의 **구간 복사 하나**다. 그전에는 필드마다 읽고,
                              //   부른 뒤 필드마다 되썼다 — reactor 에서 그 코드가 340 B 였다.
                              // ★★★★ **복사가 없다** — 뷰의 바이트를 그대로 가리킨다(단계 2).
                              low_fpf(out, "      car[{}] = (unsigned char *)ss[--ssp].p;\n", PROVEN_ARG((size_t)((size_t)br)));
                          } else
                              // ★★★ 피호출자가 바꾸는 레코드는 **집을 직접 가리켜야** 한다.
                              //   스택의 복사본을 가리키면 그 쓰기를 호출자의 지역이 못 본다 —
                              //   차등 스윕이 즉시 고발했다(`vm_tier.low:both` VM 21 · native 0).
                              //   되쓰기를 없앤 대가로 **무엇을 가리키느냐**가 뜻을 지게 됐다.
                              { int rhome = (int)ks.o[ks.n - ce->nparams + q];
                                // ★★★★★ **슬라이스 칸도 함께 넘긴다** (RFC-0106 단계 4).
                                //   레코드의 바이트만 넘기면 피호출자는 슬라이스 필드를
                                //   **빈 칸**으로 읽는다. 집이 있으면 그 지역 칸에서,
                                //   없으면 스택 칸에서 옮긴다.
                                const bool asl_ = cbe_struct_has_sl(ir, ak - K_REC);
                                if (cbe_pmut(ce) && rhome >= 0) {
                                    low_fpf(out, "      rsp--; car[{}] = rloc[{}];\n", PROVEN_ARG((size_t)((size_t)br)), PROVEN_ARG((int)(rhome)));
                                    if (asl_)
                                        low_fpf(out, "      memcpy(&crsl[{} * LW_RECF], rlocsl[{}], sizeof rlocsl[0]);\n",
                                                PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((int)(rhome)));
                                } else {
                                    low_fpf(out, "      rsp--; car[{}] = rs[rsp];\n", PROVEN_ARG((size_t)((size_t)br)));
                                    if (asl_) {
                                        if (rhome >= 0)
                                            low_fpf(out, "      memcpy(&crsl[{} * LW_RECF], rlocsl[{}], sizeof rlocsl[0]);\n",
                                                    PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((int)(rhome)));
                                        else
                                            low_fpf(out, "      memcpy(&crsl[{} * LW_RECF], rssl[rsp], sizeof rssl[0]);\n",
                                                    PROVEN_ARG((size_t)((size_t)q)));
                                    }
                                } }
                      }
                      else if ((ce->param_w128 >> q) & 1u) {   // ★ W-20261105-2304 — 아래 64 · 위 64 비트(받는 쪽 LW_WOF)
                          bi -= 2;
                          if (ks.k[ks.n - ce->nparams + q] == K_INT)   // 수 인자 — 위 절반 0(종류 실행과 짝)
                              low_fpf(out, "      ci[{}] = st[--sp]; ci[{}] = 0;\n", PROVEN_ARG((size_t)((size_t)bi)), PROVEN_ARG((size_t)((size_t)bi + 1)));
                          else
                          low_fpf(out, "      {{ lw_u128 w_ = lw_hs[--lw_hsp]; ci[{}] = LW_WLO(w_); ci[{}] = LW_WHI(w_); }}\n", PROVEN_ARG((size_t)((size_t)bi)), PROVEN_ARG((size_t)((size_t)bi + 1)));
                      }
                      else                             low_fpf(out, "      ci[{}] = st[--sp];\n",  PROVEN_ARG((size_t)((size_t)(--bi))));
                  } }
                proven_size_t cidx = IR_CALL_IDX(in->a);
                bool cwrapped = (cidx < g_optab_n && (g_kc.retk[cidx] == K_OPT || g_kc.retk[cidx] == K_OPTSL || g_kc.retk[cidx] == K_OPT2));
                bool cflt = (cidx < g_optab_n && g_kc.retk[cidx] == K_FLT);
                bool csl  = (cidx < g_optab_n && (g_kc.retk[cidx] == K_SL || g_kc.retk[cidx] == K_ROWS));   // ★ 줄의 나열도 (포인터, 줄 수)(2026-11-01)
                bool cview = (cidx < g_optab_n && g_kc.retk[cidx] >= K_VIEW && g_kc.retk[cidx] < K_SVIEW);
                bool cstsl = (cidx < g_optab_n && g_kc.retk[cidx] >= K_SVIEW);   // 구조체 슬라이스 반환
                bool crec = (cidx < g_optab_n && g_kc.retk[cidx] >= K_REC && g_kc.retk[cidx] < K_VIEW);
                bool cw128 = (cidx < g_optab_n && g_kc.retk[cidx] == K_W128);   // ★ W-20261105-2304
                bool cscal = cbe_ret_scalar((proven_size_t)cidx);
                // ★ 2026-11-01 — 피호출자가 태그 쪽 액터 레코드를 짓고(g_abox) 수를 돌려주면, 그 레코드는 아무도 못 본다 — VM 처럼(rec_wm)
                //   부른 뒤 풀을 되감는다. 안 그러면 되풀이 안에서 부른 op 이 풀을 다 쓴다(VM 은 되감아 계속 돈다).
                const bool crwm_ = cidx < g_optab_n && g_abox[cidx] && (cscal || cflt || g_kc.retk[cidx] == K_INT);
                if (crwm_) low_puts(out, "      int rwm_ = lw_nrec; unsigned rwf_ = lw_refw;\n");
                if (pd_defer_) {   // ★ RFC-0171 — 인자를 갈래 칸에 옮기고 부름은 미룬다(끝 갈래 뒤에 한꺼번에 돈다)
                    low_fpf(out, "      pd{}_[{}].j = {}; pd{}_[{}].dep = lw_depth; pd{}_[{}].sb = lw_sbytes;",
                            PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j), PROVEN_ARG(g_pd_j), PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j),
                            PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j));
                    if (cam & LWA_AI) low_fpf(out, " memcpy(pd{}_[{}].ci, ci, sizeof ci);", PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j));
                    if (cam & LWA_AS) low_fpf(out, " memcpy(pd{}_[{}].cs, cs, sizeof cs);", PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j));
                    if (cam & LWA_AF) low_fpf(out, " memcpy(pd{}_[{}].cf, cf, sizeof cf);", PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_j));
                    low_puts(out, "\n      long long crv_ = 0;\n");
                    g_pd_slot[g_pd_j++] = (j + 1 < d->ncode) ? d->code[j + 1].a : 0;
                } else
                if (d->par_wrap && cbe_par_ok(ir, cidx)) {        // ★ RFC-0163 — 감싸개의 몸: 여기서 나눈다
                    low_puts(out, cscal ? "      long long crv_ = lw_spar_" : "      lw_r cr_ = {0}; cr_.v = lw_spar_");
                    put_sym(out, ce);
                    low_fpf(out, "({}, {}, {});\n", proven_arg_cstr(cam & LWA_AI ? "ci" : "0"), proven_arg_cstr(cam & LWA_AS ? "cs" : "0"), proven_arg_cstr(cam & LWA_AF ? "cf" : "0"));
                } else if (ce->bulk_id >= 0 && cbe_bulk_ok(ir, cidx)) {   // ★ RFC-0165 — parallel bulk 합성 워커
                    low_puts(out, cscal ? "      long long crv_ = lw_sbulk_" : "      lw_r cr_ = {0}; cr_.v = lw_sbulk_");
                    put_sym(out, ce);
                    low_fpf(out, "({}, {}, {});\n", proven_arg_cstr(cam & LWA_AI ? "ci" : "0"), proven_arg_cstr(cam & LWA_AS ? "cs" : "0"), proven_arg_cstr(cam & LWA_AF ? "cf" : "0"));
                } else {
                low_puts(out, "      "); cbe_put_ret_open(out, (proven_size_t)cidx, "crv_", "cr_", false);
                put_sym(out, ce); low_puts(out, "(");
                cbe_put_args(out, cam, true, cbe_depparam((proven_size_t)cidx) ? "lw_depth" : NULL);
                low_puts(out, ")"); cbe_put_ret_close(out, (proven_size_t)cidx, "cr_");
                }
                if (crwm_) low_puts(out, "      if (lw_refw == rwf_) LW_REC_REWIND(rwm_);\n");
                if (cbe_pmut(ce))   // ★ 2026-11-01 — 칸이 가리키는 액터에 쓴 것을 그 태그 쪽 레코드로 되쓴다
                    for (proven_size_t q = 0; q < ce->nparams; q++)
                        if (((ce->param_struct >> q) & 1u) && ks.k[ks.n - ce->nparams + q] == K_AREF) {
                            char v0[32], b0[32];
                            low_bfmt(v0, sizeof v0, "cbv{}_", PROVEN_ARG((size_t)((size_t)q))); low_bfmt(b0, sizeof b0, "cbx{}_", PROVEN_ARG((size_t)((size_t)q)));
                            cbe_emit_rec_writeback(out, ir, (int)ce->param_sidx[q], v0, b0, "crsl", (size_t)q, (cam & LWA_RSL) != 0);
                        }
                // ★★★★ **되쓸 것이 없다** (RFC-0039 §9-4 단계 2, 2026-08-03).
                //   피호출자와 호출자가 **같은 바이트**를 본다 — 인자로 넘긴 것이 주소이기
                //   때문이다. 그전에는 복사해 넣고, 부르고, 되썼다: 그 왕복이 reactor 에서
                //   340 B 였다. 배타성(EXCL)이 별칭을 막으므로 "즉시 보인다" 와 "반환 때
                //   보인다" 는 관측상 같아야 하고, **그것을 차등 스윕이 확인한다.**
                // ★★★ **되받는다** — 피호출자가 세운 비트가 호출자에게 보여야 한다.
                { proven_size_t bw = 0;
                  for (proven_size_t q = 0; q < ce->nparams; q++)
                      if ((ce->param_bset >> q) & 1u) {
                          int home = (int)ks.o[ks.n - ce->nparams + q];
                          low_fpf(out, "      loc[{}] = cab[{}];\n", PROVEN_ARG((int)(home)), PROVEN_ARG((size_t)((size_t)bw++)));
                      } }
                // ★★ 2026-10-31 (W-20261031-2053) — **레코드의 슬라이스 칸도 되받는다.** 바이트는 주소로 넘어가 피호출자의 쓰기가 곧 보이지만,
                //   슬라이스 칸은 `crsl` 에 베껴 넘긴 값이다. 바꾸는 피호출자(액터 핸들러 · mut 매개변수)가 그 칸에 쓴 것을 호출자의 집으로 옮기고,
                //   그 집이 이 op 의 매개변수면 이 op 의 `rsl` 에도 남긴다(그래야 한 겹 위의 호출자도 본다).
                if (cbe_pmut(ce) && (cam & LWA_RSL))
                    for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++) {
                        if (!((ce->param_struct >> q) & 1u)) continue;
                        const kind_t ak2 = ks.k[ks.n - ce->nparams + q];
                        const int home2 = (int)ks.o[ks.n - ce->nparams + q];
                        if (ak2 < K_REC || ak2 >= K_VIEW || home2 < 0) continue;
                        if (!cbe_struct_has_sl(ir, ak2 - K_REC)) continue;
                        low_fpf(out, "      memcpy(rlocsl[{}], &crsl[{} * LW_RECF], sizeof rlocsl[0]);\n", PROVEN_ARG((int)(home2)), PROVEN_ARG((size_t)((size_t)q)));
                        if ((proven_size_t)home2 < d->nparams && ((d->param_struct >> home2) & 1u))
                            low_fpf(out, "      memcpy(&rsl[{} * LW_RECF], rlocsl[{}], sizeof rlocsl[0]);\n", PROVEN_ARG((int)(home2)), PROVEN_ARG((int)(home2)));
                    }
                if (cwrapped && cidx < g_optab_n && cbe_optrec_sl(ir, K_OPT, g_kc.retopt[cidx], 0))   // ★ 돌려받은 싼 레코드의 슬라이스 칸
                    low_puts(out, "      if ((cr_.tag == 1 || cr_.tag == 3) && cr_.rs) memcpy(wssl[wsp], cr_.rs, sizeof wssl[0]); else memset(wssl[wsp], 0, sizeof wssl[0]); ws[wsp++] = cr_; }\n");
                else if (cwrapped) {
                    low_puts(out, "      ");
                    cbe_put_opt_copy(out, ir, "ws[wsp]", "cr_", g_kc.retnode[cidx] ? K_OPTSL : g_kc.retk[cidx], g_kc.retopt[cidx], 0);
                    low_puts(out, " wsp++; }\n"); }
                else if (cflt)  low_puts(out, "      fs[fsp++] = cr_.f; }\n");
                else if (cw128) low_puts(out, "      { lw_u128 w_; memcpy(&w_, cr_.r, sizeof w_); lw_hs[lw_hsp++] = w_; } }\n");
                else if (csl)   low_puts(out, "      ss[ssp++] = cr_.s; }\n");
                else if (cview) low_puts(out, "      ss[ssp++] = cr_.s; }\n");   // ★ 구조체 뷰 반환 = 슬라이스로 받는다
                else if (cstsl) low_puts(out, "      ss[ssp++] = cr_.s; }\n");   // ★ 구조체 슬라이스 반환
                else if (crec) {
                    // ★ 2026-10-31 — 돌려받은 레코드의 슬라이스 칸을 제 칸으로 옮긴다(피호출자가 `lw_ret_rsl` 에 둔 것 — 위 RET).
                    const bool rsl_ = cbe_struct_has_sl(ir, g_kc.retk[cidx] - K_REC);
                    if (rsl_) low_puts(out, "      rs[rsp] = rsb[rsp]; memcpy(rs[rsp], cr_.r, LW_RECB);"
                                    " if (cr_.rs) memcpy(rssl[rsp], cr_.rs, sizeof rssl[0]); else memset(rssl[rsp], 0, sizeof rssl[0]); rsp++; }\n");
                    else low_puts(out, "      rs[rsp] = rsb[rsp]; memcpy(rs[rsp], cr_.r, LW_RECB); rsp++; }\n");
                }
                else if (cscal) low_puts(out, "      st[sp++] = crv_; }\n");
                else            low_puts(out, "      st[sp++] = cr_.v; }\n");
                ks.n -= (int)ce->nparams;
                ks.o[ks.n] = -1;
                if (cview || cstsl) { ks.k[ks.n] = g_kc.retk[cidx]; ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.n++; }
                else {
                    // ★★★ 호출 결과는 스택 잔재를 물려받으면 안 된다 — 시뮬레이터(cbe_kind_run)와
                    //   **동일하게** 정규화한다: ve/vn/fl 을 지우고, option 이 **레코드를 감쌌으면**
                    //   ve=g_kc.retopt(sidx+1) · 반환 슬라이스는 ve=1. 전엔 csl 만 ve=1 을 박아 나머지가
                    //   낡은 부가정보를 물려받았다 — 특히 **K_OPT-레코드 반환을 round-trip 없이 바로
                    //   소비**하면(`field (ok_value (mkres v)) x`) 낡은 ve(0)로 some_value/ok_value 가
                    //   스칼라 추출로 새어 뒤 field 가 rs[-1] 을 읽었다(ASan OOB · VM≠native).
                    ks.ve[ks.n] = 0; ks.vn[ks.n] = 0; ks.fl[ks.n] = 0;
                    if (cwrapped && cidx < g_optab_n) ks.ve[ks.n] = g_kc.retopt[cidx];
                    if (cwrapped && cidx < g_optab_n && g_kc.retk[cidx] == K_OPT && g_kc.retnode[cidx] && cidx != (proven_size_t)(d - ir->defs)) { ks.ve[ks.n] = g_kc.retnode[cidx]; ks.fl[ks.n] = 1; }   // ★ 2026-11-03 — 종류 실행과 짝
                    if (cidx < g_optab_n && g_kc.retk[cidx] == K_OPTSL) {   // ★ 슬라이스 option 의 폭 · 표식(2026-11-01)
                        ks.ve[ks.n] = 0; ks.vn[ks.n] = (unsigned char)(g_kc.retve[cidx] > 1 ? g_kc.retve[cidx] : 0); ks.fl[ks.n] = g_kc.retfl[cidx]; }
                    else if (csl && g_kc.retk[cidx] == K_ROWS) { ks.ve[ks.n] = g_kc.retve[cidx]; ks.vn[ks.n] = g_kc.retrb[cidx]; ks.fl[ks.n] = g_kc.retfl[cidx]; }
                    else if (csl) { ks.ve[ks.n] = g_kc.retve[cidx] ? g_kc.retve[cidx] : 1; ks.fl[ks.n] = g_kc.retfl[cidx]; }
                    ks.k[ks.n++] = cwrapped ? g_kc.retk[cidx] : cflt ? K_FLT : cw128 ? K_W128 : csl ? g_kc.retk[cidx]
                             : crec ? g_kc.retk[cidx] : K_INT;
                }
                break;
            }
            default: low_puts(out, "    lw_panic(\"fast path: unreachable word\");\n"); break;
        }
        if (g_pd_n && j == g_pd_close + 1) {   // ★ RFC-0171 — 끝 갈래의 STORE 뒤: 나눠 돌리고 답을 `let` 칸에 옮긴다
            low_puts(out, "    lw_pd_run(lw_pdw_"); put_sym(out, d);
            low_fpf(out, "_{}, pd{}_, sizeof pd{}_[0], {});\n", PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_cur), PROVEN_ARG(g_pd_n));
            for (int q = 0; q < g_pd_j; q++)
                low_fpf(out, "    loc[{}] = pd{}_[{}].r;\n", PROVEN_ARG((long long)g_pd_slot[q]), PROVEN_ARG(g_pd_cur), PROVEN_ARG(q));
            g_pd_n = 0;
        }
    }
    cbe_wb(ir, d, out);
    if (cbe_ret_scalar(g_cur_di)) low_puts(out, "    { lw_depth--; return 0; }\n");
    else if (cbe_ret_class(g_cur_di) != CBE_RC_FULL) cbe_put_ret_zero(out, g_cur_di);
    else low_puts(out, "    { lw_r r_; r_.v = 0; r_.f = 0; r_.tag = 0; lw_depth--; return r_; }\n");
    cbe_line_end(out);
    low_free(target);
}

