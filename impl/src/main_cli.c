#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* main_cli.c — 명령줄을 읽는다: 짧은 이름(`build` · `run` …), 옵션, `--run` 의 인자, 쓰는 법. */
#include "main_priv.h"
#include "low_refs.h"

// ═══════════════════════════════════════════════════════════════════════════
// ★★ **서브커맨드 — 한 바이너리** (RFC-0033 D6). `lowentc check f.low` = `--check f.low`.
//   빌드 도구를 따로 만들지 않는다: 컴파일러가 이미 아는 것(의존·해시·링크 플래그)을
//   두 번째 도구에 다시 가르치면 그것이 곧 갈라지는 두 번째 표현이다(교훈 7).
static const char *sub_flag(const char *w) {
    if (strcmp(w, "check") == 0) return "--check";
    if (strcmp(w, "test") == 0)  return "--test";
    if (strcmp(w, "doc") == 0)   return "--doc";
    if (strcmp(w, "refs") == 0)  return "--refs";
    if (strcmp(w, "fmt") == 0)   return "--fmt";
    if (strcmp(w, "ir") == 0)    return "--ir";
    if (strcmp(w, "lock") == 0)  return "--lock-write";
    return NULL;
}

// ★ 사용법 — 기능만이 아니라 **읽는 곳**(환경변수·파일 위치·외부 도구)도 전부 말한다.
//   도구가 무엇을 참조하는지 말하지 않으면 사용자는 동작을 재현할 수도 감사할 수도 없다.
void print_usage(low_out_t *o, const char *argv0) {
    low_fpf(o,
        "usage: {} <mode> [options] <file.low>… [args…]\n"
        "\n  서브커맨드 (RFC-0033 — 같은 일의 짧은 이름; 플래그 언어도 그대로 산다)\n"
        "    check · test · doc · fmt · ir · lock   = 아래 같은 이름의 플래그\n"
        "    run [entry] [args…]    엔트리를 VM 으로 돌린다 (생략 = pkg.low entry → src/main.low)\n"
        "    build [entry] [--target T --config F] [--pad-branches] [--backend c|lowend]  네이티브 실행파일 (emit-c → cc, out/<이름>;\n"
        "                           --backend lowend = C 컴파일러 없이 lowend 로 (`--target` 은 x86_64 · arm64 리눅스와 win64; 그 뒤끝이 못 내리는 main 은 까닭을 말하고 짓지 않는다);\n"
        "                           증분 = 방출된 C 의 내용해시 캐시 ~/.lowent/cache/build/;\n"
        "                           --dev = 모듈마다 따로 짓고 바뀐 것만 다시 번역한다 (개발용: 빨리 지어지고 느리게 돈다. 답은 같다);\n"
        "                           --pad-branches = x86 에서 분기를 32 바이트 경계에서 비켜 놓는다 — Skylake 계열 Intel 의 JCC 정오표)\n"
        "    add <name> <source> [--hash H]  의존을 pkg.low 에 **해시 핀과 함께** 적는다 — <source> 는 경로나 URL.\n"
        "                           URL 은 터미널이면 받은 내용의 지문을 보여 주고 묻는다; 스크립트는 --hash 로 미리 준다\n"
        "    install <f> [--user|--system|--prefix D]  라이브러리 설치 (기본 ~/.lowent/lib) — 상대 경로 · 형제 · include_text 를\n"
        "                           끝까지 따라가 하위 폴더째 옮긴다; 소비자가 못 풀 의존 · 다른 내용의 기존 파일은 쓰기 전에 거절\n"
        "    fetch                  매니페스트의 URL 의존을 받아 캐시에 넣는다 (핀 검증; 무핀=해시 제시)\n"
        "    key new N | key list   ed25519 키 (비밀=~/.lowent/keys/private, 신뢰 루트=keys/official)\n"
        "    sign F [--key N]       분리 서명 F.sig 를 만든다 (발행자 = 진본의 답, RFC-0032 D7)\n"
        "    verify F               4층을 분리해 답한다: 무결(해시·핀) · 진본(서명·신뢰 키) · 전송 · 접근\n"
        "\n  무엇을 하나 (하나 고른다 — 기본 모드는 없다)\n"
        "    --check              검사만 한다 (계약·효과·소유·가시성·계층·능력)\n"
        "    --stack-report       검사하고, 진입 op·태스크마다 스택에 한꺼번에 사는 나열 바이트와 예산을 찍는다\n"
        "    --run OP [args…]     VM 으로 그 op 을 돌린다 (슬라이스 인자는 [a,b,c])\n"
        "    --run-batch          한 번 번역하고 표준 입력의 줄마다(`OP args…`) 돌린다 — 줄 끝마다 표시 줄을 적는다\n"
        "    --emit-c             C 를 찍는다 — **네이티브 빌드**(volatile·인라인 asm 이 여기서 진짜가 된다)\n"
        "    --test               `test` 블록을 모두 돌린다. `lowentc test` 는 지난번에 통과한 뒤 바뀌지 않은 시험을\n"
        "                         건너뛰고 `[same]` 이라고 적는다(파일 · 시계 · 작업에 닿는 시험은 늘 돌린다)\n"
        "    --fmt                정규형으로 찍는다 (괄호 = 렌더링 계층, RFC-0046 R5)\n"
        "    --fix [--dry-run]    확실한(certain) 수리 편집만 파일에 적용하고 다시 검사한다 (RFC-0179 · --fmt 와 별개)\n"
        "    --migrate            (물러났다) 1.6 → 1.7 을 옮기던 스위치다. 1.7 → 1.8 은 저장소의 옮김 도구가 한다 (RFC-0142)\n"
        "    --doc [--doc-out D]  문서를 낸다\n"
        "    --ir | --cst | -t | --ops    IR · 나무 · 토큰 · op 모양을 덤프한다\n"
        "\n  무엇으로 짓나\n"
        "    --config FILE        구성 해결본(lowent.config) — `config <opt>` 이 comptime 상수로 읽는다 (RFC-0036)\n"
        "    --lock FILE          의존을 **내용 해시**로 고정한다. 바이트가 바뀌면 거절 (RFC-0032)\n"
        "    --lock-write         지금 무엇을 상대로 빌드하는지 락파일로 찍는다 (매니페스트 옆 pkg.lock 에도)\n"
        "    --pkg FILE           pkg.low 매니페스트 위치를 명시한다 (기본: 첫 파일 dir 에서 위로 찾는다)\n"
        "    --target T           x86_64 | arm64 | riscv64 | mips_be | cortex_m | cortex_m0 | win64 | cheriot | atmega328p | atmega2560 | atmega32u4 | atmega4809 | word16(--check 까지만)  (machine.* 를 결정, RFC-0054)\n"
        "    --targets            대상 나무와 마디마다 펼친 값을 낸다(RFC-0054 §8-6)\n"
        "    --limb-bits N        큰 수 조각 폭 16 | 32 | 64 — 대상의 값과 pkg.low 의 `build limb_bits` 를 덮는다(machine.limb_bits · 큰 수 모듈 bigint, RFC-0152)\n"
        "    --comptime-steps N   번역 때 도는 `fn` 하나의 걸음 예산(기본 1000000) — pkg.low 의 `build comptime_steps` 를 덮는다(RFC-0015 §6.2)\n"
        "    --flat | --nest      arity 정규화를 끄는 **대조 스위치** / 그 계측을 보고한다\n"
        "    --emit-ldscript [--fixed-bytes N]  프리스탠딩 고정 창의 링커 스크립트 조각 (RFC-0112 D3)\n"
        "    --fixed-bytes N      VM 의 고정 창 크기 — 다른 보드를 흉내 낸다 (기본: 타깃이 정한다)\n"
        "    --hw none|auto|pclmul,aes,sse2,avx2,asm,vaes  기계 명령의 **범위** (기본 none — 소프트만; auto 는 vaes 까지 담는다)\n"
        "    --absorbs            `unsafe` 를 흡수한 자리를 한 줄씩 낸다 (RFC-0120)\n"
        "    --emit-h | --emit-ld | --emit-db | --emit-ledger | --review | --emit-rvsdg | --no-rvsdg | --no-fast | --no-elemsl | --no-carry | --conc-t0 | --no-main | --why-slow | --emit-kinds | --emit-gir | --emit-ir-key | --emit-cfg | --emit-live | --emit-struct | --zones  (C 방출 곁가지)\n"
        "    --refs NAME | --all  그 이름(op · 타입 · `타입.칸`)을 쓰는 자리마다 한 줄 — 못 푼 자리는 `unknown` 으로 낸다 (RFC-0174)\n"
        "\n  누가 읽나\n"
        "    --version | -V       도구가 자기 버전을 말한다 — 버그 보고가 재현 가능해진다\n"
        "    --diag-json          진단을 **JSON 한 줄씩**(JSONL) 낸다 — 산문을 정규식으로 뜯지\n"
        "                         않아도 되게. 코드가 계약이고 msg 는 편의다 (REQ-0003)\n"
        "\n  도구가 읽는 곳 (이 목록 밖은 읽지 않는다 — ambient 재지정 없음)\n"
        "    HOME                 사용자 루트의 유일한 환경변수. ~/.lowent/{{lib,keys/{{private,official}},cache,config}}\n"
        "    <install>            실행파일(/proc/self/exe) 기준 상대: ../std (표준 모듈) · ../config · ../keys/official\n"
        "                         (개발 트리에서는 ../../lib 도 본다)\n"
        "    pkg.low / pkg.lock   첫 파일의 dir 에서 **위로** 걸어 찾는다(≤8단; --pkg 로 명시)\n"
        "    ./lowpm.local        프로젝트 설정 — 사용자 config 를 이긴다 (우선순위: CLI > 프로젝트 > 사용자 > 전역)\n"
        "    설정 키              policy any|local-only|official-only · mirror <base>  (비밀·미러=소스 밖, RFC-0032 D5)\n"
        "    외부 도구 폴백       cc(build) · curl→wget(fetch · add) · openssl(key/sign/verify) — 없으면 없다고 말한다\n"
        "\n  여러 .low 를 주면 **하나의 컴파일 단위**로 잇는다. `use <n> from \"<path>\" .` 는\n"
        "  스스로 링크된다 — 경로는 **그것을 선언한 파일 기준**이다.\n",
        proven_arg_cstr(argv0));
}

// ★ `--run` 의 인자 하나를 받는다 — 명령줄의 낱말이든(`--run`) 묶음 줄의 낱말이든(`--run-batch`) 같은 규칙이다.
//   0 = 받았다 · 1 = 인자가 아니다(부른 쪽이 정한다) · 2 = 말하고 멈춘다.
#define LOW_ARGFILE_MAX (16u * 1024u * 1024u)   // `@file` 인자 한 개의 상한 — 정적 칸이 아니라 **읽어서 잡는다**(X-0034 ⓑ)
// ★ RFC-0151 §9.4.1 — 십진 정수를 128 비트까지 읽는다(32 비트 네 칸). 0 읽었다 · 1 128 비트를 넘는다 · 2 글자가 아니다.
//   음수는 2 의 보수로 싣는다(크기가 2^127 을 넘으면 1). 네이티브 lw_parse128 과 같은 셈이다.
static int low_parse128(const char *t, proven_u64 *lo, proven_u64 *hi, bool *neg) {
    bool ng = t[0] == '-'; const char *p = t + ng; unsigned int w[4] = { 0, 0, 0, 0 }; *neg = ng;
    if (!*p) return 2;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 2;
        unsigned long long c = (unsigned long long)(*p - '0');
        for (int k = 0; k < 4; k++) { c += (unsigned long long)w[k] * 10u; w[k] = (unsigned int)c; c >>= 32; }
        if (c) return 1;
    }
    proven_u64 l = ((proven_u64)w[1] << 32) | w[0], h = ((proven_u64)w[3] << 32) | w[2];
    if (ng) { if (h > 0x8000000000000000ull || (h == 0x8000000000000000ull && l)) return 1; l = ~l + 1; h = ~h + (l == 0); }
    *lo = l; *hi = h; return 0;
}
// 128 비트 십진(네이티브 lw_fmt16 과 같은 글자)
void low_print128(proven_u64 lo, proven_u64 hi, bool sgnd) {
    bool ng = sgnd && (proven_i64)hi < 0; if (ng) { lo = ~lo + 1; hi = ~hi + (lo == 0); }
    unsigned int w[4] = { (unsigned int)(hi >> 32), (unsigned int)hi, (unsigned int)(lo >> 32), (unsigned int)lo };
    char t[48]; int q = 47; t[q] = 0;
    do { unsigned long long r = 0; for (int k = 0; k < 4; k++) { unsigned long long c = (r << 32) | w[k]; w[k] = (unsigned int)(c / 10); r = c % 10; }
         t[--q] = (char)('0' + (int)r); } while (w[0] | w[1] | w[2] | w[3]);
    if (ng) t[--q] = '-';
    low_pf("{}", proven_arg_cstr(t + q));
}
// ★ 2026-11-02 (W-20261102-1435 · 2026-11-02 W-20261102-2330) — `--run` · `--run-batch` 의 부동 인자 하나를 읽는다. 십진도 십육진
//   (`0x1.8p1`)도 proven 의 `proven_parse_double_ascii`(v0.108.0) — 넘침은 PROVEN_ERR_OVERFLOW 로 따로 온다. 받는 것: 토큰 전체가 수이고 ·
//   앞에 공백이 없고 · f64 범위 안. 네이티브 머리말의
//   `lw_arg_float` 와 같은 집합이어야 한다 — 두 뒤끝이 같은 인자를 다르게 읽으면 그것은 «같은 인자, 두 해석» 이다.
// ★ 2026-11-02 (W-20261102-2330) — **부동 인자로 볼 토큰인가.** 십진은 `.` · `e` · `E` 가 있으면, 십육진(`0x…`)은 `.` · `p` · `P` 가 있으면.
//   전에는 십육진도 `e` 를 보았다 — `0x1e` 의 `e` 는 숫자다(14). 그래서 `u64` 매개변수에 준 `0x1e` 가 부동 30.0 이 되어 VM 에서는 정수 op 이 30.0 을
//   돌려주었고 네이티브는 «ints» 로 멈췄다. 점이 없는 십육진 부동(`0x1p-3`)은 부동으로 보지 않아 «읽을 수 없다» 였다. 네이티브 머리말의
//   `lw_arg_isflt` 와 같은 규칙이다.
static bool run_arg_looks_float(const char *tok) {
    const char *b = tok + (tok[0] == '-' || tok[0] == '+');
    if (b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) return strchr(b, '.') || strchr(b, 'p') || strchr(b, 'P');
    return strchr(tok, '.') || strchr(tok, 'e') || strchr(tok, 'E');
}
static bool run_arg_float(const char *tok, double *out) {
    if (!tok[0] || tok[0] == ' ' || (tok[0] >= '\t' && tok[0] <= '\r')) return false;
    const proven_size_t n = (proven_size_t)strlen(tok);
    const proven_parse_double_result_t r = proven_parse_double_ascii((proven_u8str_view_t){ (const proven_byte_t *)tok, n });
    if (r.err != PROVEN_OK || r.consumed != n) return false;
    *out = r.val;
    return true;
}
int run_arg_take(const char *tok, const char *run_op, run_args_t *ra) {
    static proven_u8 sbufs[LOW_HDR_MAXP][8192];   // `[..]` 인자의 바이트 — 칸 번호는 ra->shaped 의 차례다
    // ★ D2′ — 엔트리 실행(`--run main`)의 나머지 CLI 는 **프로그램 인자 원문**이다.
    //   다른 op 의 --run 인자 규칙(숫자·[슬라이스])은 그대로 둔다 — main 만 소비한다.
    if (strcmp(run_op, "main") == 0) {
        LOW_FIT(ra->raw, ra->raw_cap, ra->nraw + 1);
        ra->raw[ra->nraw++] = tok;
        return 0;
    }
    // ★★★★ **`@파일` — 배열 인자를 파일에서 읽는다** (X-0034 ⓑ, 소유자 선택 2026-09-19).
    //   브래킷 인자는 정적 칸(8192 B)에 담겨 **1024 조각**이 상한이었고, 그 벽이
    //   라이브러리의 자리 배치를 바꾸고 있었다 — `lib/p256.low` 의 머리글이 적어 둔 그대로다
    //   (*"처음엔 1400 을 요구했는데 그러면 --run 의 배열 인자 상한을 넘어 시험이 못 돈다"*).
    //   ⇒ 도구가 못 재서 코드를 줄이는 일을 끝낸다. 파일의 **바이트 그대로**가 조각이 된다.
    //   ☞ 자르지 않는다: 못 읽거나 너무 크면 **말하고 멈춘다**.
    if (tok[0] == '@' && tok[1] && ra->nshaped < LOW_HDR_MAXP) {
        const char *fp = tok + 1;
        // ★ W-20261113-1122 — proven 의 파일 읽기(전엔 fopen · fseek · ftell · fread) — 한도보다 한 바이트 더 읽어 넘는지 본다.
        if (!low_file_readable(fp)) {
            low_fpf(low_stderr(), "E-CLI-ARGFILE: cannot read `{}` — a `@file` argument is the "
                    "BYTES of that file, used as one slice argument\n", proven_arg_cstr(fp));
            return 2;
        }
        proven_u8 *ab = NULL; proven_size_t alen_ = 0; bool aerr_ = false;
        if (low_read_file(fp, LOW_ARGFILE_MAX + 1, &ab, &alen_, &aerr_) != 0) { low_fpf(low_stderr(), "E-CLI-ARGFILE: out of memory for `{}`\n", proven_arg_cstr(fp)); return 2; }
        long alen = (long)alen_;
        if ((unsigned long)alen > LOW_ARGFILE_MAX) {
            low_free(ab);
            low_fpf(low_stderr(), "E-CLI-ARGTOOBIG: `{}` is more than {} bytes, and this tool carries {} per "
                    "`@file` argument — refusing rather than truncating (a silently short slice "
                    "makes the program answer \"buffer too small\" and sends you hunting in your "
                    "own code)\n", proven_arg_cstr(fp), PROVEN_ARG((unsigned long long)((unsigned long long)LOW_ARGFILE_MAX)), PROVEN_ARG((unsigned long long)((unsigned long long)LOW_ARGFILE_MAX)));
            return 2;
        }
        if (aerr_) {
            low_free(ab);
            low_fpf(low_stderr(), "E-CLI-ARGFILE: short read on `{}` — a half-read argument is not an argument\n", proven_arg_cstr(fp));
            return 2;
        }
        ra->any_bracket = true;
        ra->shaped[ra->nshaped++] = (low_ir_arg_t){ .is_slice = true, .bytes = ab, .n = (proven_size_t)alen };
        return 0;
    }
    if (tok[0] == '[' && ra->nshaped < LOW_HDR_MAXP) {
        ra->any_bracket = true;
        proven_size_t k = ra->nshaped, n = 0;
        bool over = false;
        proven_u8 brk = 0;
        const char *p = tok + 1;
        while (*p && *p != ']') {
            if (*p == ',' || *p == ' ') { p++; continue; }
            char *e = NULL; long long v = strtoll(p, &e, 10);
            if (e == p || (*e && *e != ',' && *e != ' ' && *e != ']')) break;   // 수가 아닌 글자 — 아래에서 거절한다
            // ★★★ **조용히 자르지 않는다.** 전에는 `n < 8192` 를 루프 조건에 두어
            //   8192 바이트를 넘는 배열이 **말 없이 잘렸다** — 12000 을 주면 1024 개
            //   u64 가 들어오고, 프로그램은 *"버퍼가 짧다"* 며 0 을 답했다.
            //   그 0 을 보고 사람은 **자기 코드를 뒤진다.** 자름은 도구가 말해야 한다.
            if (n >= sizeof sbufs[0]) { over = true; break; }
            brk |= (proven_u8)(v < -128 || v > 255 ? 4 : v < 0 ? 1 : v > 127 ? 2 : 0);   // 넘친 수는 strtoll 이 끝값으로 — 4
            sbufs[k][n++] = (proven_u8)v; p = e;
        }
        if (!over && (p[0] != ']' || p[1])) {
            low_fpf(low_stderr(), "E-CLI-ARGLIST: `{}` is not a list of whole numbers written `[a,b,c]` — refusing rather than "
                    "reading only the part before the unreadable character\n", proven_arg_cstr(tok));
            return 2;
        }
        if (over) {
            low_fpf(low_stderr(),
                    "E-CLI-ARGTOOBIG: this `[...]` argument has more than {} elements — "
                    "refusing rather than truncating (a silently short slice makes the "
                    "program answer \"buffer too small\" and sends you hunting in your own "
                    "code). Split the run, or raise the limit in impl/src/main_cli.c.\n",
                    PROVEN_ARG((size_t)(sizeof sbufs[0])));
            return 2;
        }

        ra->shaped[ra->nshaped++] = (low_ir_arg_t){ .is_slice = true, .bytes = sbufs[k], .n = n, .brk = brk };
        return 0;
    }
    // ★ f64 인자. 예전엔 `.` 이 있어야만 부동소수로 봤다 — 그래서 **`1e10` 은
    //   파일 이름으로 읽혔고**(VM), 네이티브는 그것을 **조용히 1 로** 읽었다
    //   (strtoll 이 앞 글자만 먹는다). **같은 인자, 두 해석.** 차등 퍼저가 찾았다.
    //   ⇒ 규칙: **부동 읽기가 토큰을 끝까지 먹으면** 부동소수다(`.` 이든 지수든).
    //   ★ 2026-11-02 (W-20261102-1435) — 그 읽기가 proven 의 것이다(`run_arg_float`). 앞의 공백은 받지 않고 f64 를 넘으면 받지 않는다
    //     — 둘 다 전에는 strtod 가 받았다(넘침은 조용히 inf). 네이티브 머리말이 같은 규칙을 쓴다(low_cbe_prelude.c `lw_arg_float`).
    double dv;
    if (ra->nshaped < LOW_HDR_MAXP && tok[0] &&
             run_arg_looks_float(tok) && run_arg_float(tok, &dv)) {
        proven_i64 bits; memcpy(&bits, &dv, 8);
        ra->shaped[ra->nshaped++] = (low_ir_arg_t){ .is_flt = true, .v = bits };
        ra->any_bracket = true;   // 모양 있는 매핑으로 간다(평평한 매핑은 정수만 안다)
        return 0;
    }
    if (ra->nints < 64 &&
             strspn(tok, "-0123456789") == strlen(tok) && tok[0]) {
        // ★★★★ **u64 의 위쪽 절반도 인자다** (결함 노트 #19·#69, 2026-09-16).
        //   `strtoll` 은 18446744073709551615 를 **9223372036854775807 로 잘라** 넣었다 —
        //   조용히 다른 수를 준 것이고, 표시까지 그 잘린 수였다. 부호 없는 글자에는
        //   `strtoull` 을 쓰고 **비트 그대로** 싣는다(안쪽은 64 비트 두 해석을 같이 쓴다).
        proven_i64 av;
        if (tok[0] != '-') av = (proven_i64)strtoull(tok, NULL, 10);
        else                   av = (proven_i64)strtoll(tok, NULL, 10);
        ra->ints[ra->nints++] = av;
        proven_u64 lo_ = 0, hi_ = 0; bool ng_ = false;
        int pr_ = low_parse128(tok, &lo_, &hi_, &ng_);   // ★ RFC-0151 §9.4.1 — 128 비트 매개변수가 읽는다
        double fv_ = 0;
        const bool fok_ = run_arg_float(tok, &fv_);
        if (fv_ == 0) fv_ = 0.0;   // 정수로 적은 `-0` 은 0 이다 — 음의 0 은 `-0.0`
        if (ra->nshaped < LOW_HDR_MAXP)
            ra->shaped[ra->nshaped++] = (low_ir_arg_t){ .is_slice = false, .v = av, .vlo = lo_, .vhi = hi_, .fv = fv_,
                                                   .wide = (proven_u8)(pr_ == 2 ? 0 : 1 | (ng_ ? 2 : 0) | (pr_ == 1 ? 4 : 0) | 8 | (fok_ ? 0 : 16)) };
        return 0;
    }
    // ★ RFC-0197 F4 — 칸이 모자란 인자를 «파일 이름» 으로 넘기지 않는다(전엔 65 번째 수가 `cannot read '0'` 이었다).
    double over_;
    if (tok[0] == '[' || (tok[0] == '@' && tok[1]) || (tok[0] && strspn(tok, "-0123456789") == strlen(tok)) ||
        strcmp(run_op, "main") == 0 || (tok[0] && run_arg_looks_float(tok) && run_arg_float(tok, &over_))) {
        low_fpf(low_stderr(), "E-CLI-ARGLIST: too many arguments for `--run` at `{}` — it takes up to 64 plain numbers (or words for `main`) and up to {} "
                "`[a,b,c]` · `@file` · decimal arguments. Pass many bytes as one `[a,b,c]` or `@file`\n", proven_arg_cstr(tok), PROVEN_ARG((int)LOW_HDR_MAXP));
        return 2;
    }
    return 1;
}

/* 짧은 이름을 풀어 옵션으로 바꾼다. 스스로 끝나는 명령이면 그 종료 코드, 아니면 -1. */
int cli_subcommand(cli_t *c, int *pargc, char ***pargv) {
    int argc = *pargc; char **argv = *pargv;
    char **xargv = NULL; int xargc = 0;
    if (argc >= 2 && argv[1][0] != '-') {
        const char *fl = sub_flag(argv[1]);
        if (fl) { c->keep_tests = strcmp(argv[1], "test") == 0; argv[1] = (char *)fl; }   // ★ RFC-0194 C — 짧은 이름만 지난 통과를 쓴다. `--test` 는 늘 전부 돈다
        else if (strcmp(argv[1], "build") == 0) return cmd_build(argc - 2, argv + 2);
        else if (strcmp(argv[1], "add") == 0) { cfg_load(); return cmd_add(argc - 2, argv + 2); }   // ★ RFC-0160 — URL 은 정책 · 미러를 읽는다
        else if (strcmp(argv[1], "install") == 0) return cmd_install(argc - 2, argv + 2);
        else if (strcmp(argv[1], "fetch") == 0) { cfg_load(); return cmd_fetch(); }
        else if (strcmp(argv[1], "key") == 0) return cmd_key(argc - 2, argv + 2);
        else if (strcmp(argv[1], "sign") == 0) return cmd_sign(argc - 2, argv + 2);
        else if (strcmp(argv[1], "verify") == 0) return cmd_verify(argc - 2, argv + 2);
        else if (strcmp(argv[1], "run") == 0) {
            // `lowentc run [entry] [args…]` → `--run main <entry> [args…]` (엔트리 생략 = 매니페스트/관례)
            static char entry[600]; char err[256]; static low_pkg_t pk;   // static — xargv 가 pk.limb_bits 를 가리킨다
            const char *earg = (argc >= 3 && strstr(argv[2], ".low")) ? argv[2] : NULL;
            if (!resolve_entry(earg, &pk, entry, err)) { low_fpf(low_stderr(), "lowentc run: {}\n", proven_arg_cstr(err)); return 2; }
            xargv = (char **)low_need((proven_size_t)argc + 9, sizeof *xargv);
            xargv[xargc++] = argv[0];
            // ★ RFC-0152 §8-12 — 최상위 매니페스트의 조각 폭(명령줄의 `--limb-bits` 가 뒤에 오면 그것이 덮는다)
            if (pk.found && pk.limb_bits[0]) { xargv[xargc++] = (char *)"--limb-bits"; xargv[xargc++] = pk.limb_bits; }
            if (pk.found && pk.comptime_steps[0]) { xargv[xargc++] = (char *)"--comptime-steps"; xargv[xargc++] = pk.comptime_steps; }
            xargv[xargc++] = (char *)"--run"; xargv[xargc++] = (char *)"main";
            xargv[xargc++] = entry;
            for (int q = earg ? 3 : 2; q < argc; q++) xargv[xargc++] = argv[q];
            xargv[xargc] = NULL;
            argv = xargv; argc = xargc;
        }
    }
    *pargc = argc; *pargv = argv;
    return -1;
}

int cli_options(cli_t *c, int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-t") == 0) c->want_tokens = true;
        else if (strcmp(argv[i], "--cst") == 0) c->want_cst = true;
        else if (strcmp(argv[i], "--fmt") == 0) c->want_fmt = true;
        else if (strcmp(argv[i], "--fix") == 0) { c->want_fix = true; c->want_check = true; }
        else if (strcmp(argv[i], "--dry-run") == 0) c->want_dry_run = true;
        else if (strcmp(argv[i], "--migrate") == 0) {
            // ★ RFC-0142 (1.8) — `--migrate` 는 1.6 의 글을 1.7 로 옮기던 스위치다. 그 결과는 이제 한 판 전의 글이라 이 도구가 읽지 않는다.
            //   조용히 옛 글을 내는 것보다 물러났다고 말하는 편이 낫다(1.6 → 1.7 은 lowentc 1.7.0 이, 1.7 → 1.8 은 옮김 도구가 한다).
            low_fpf(low_stderr(), "lowentc: `--migrate` is retired — it moved 1.6 text to 1.7, and 1.7 is no longer what this compiler reads.\n"
                            "  1.6 → 1.7: run `lowentc --migrate` of release 1.7.0.  1.7 → 1.8: the migration tool in the repository (RFC-0142).\n");
            return 2;
        }
        else if (strcmp(argv[i], "--check") == 0) c->want_check = true;
        else if (strcmp(argv[i], "--stack-report") == 0) { c->want_check = true; low_check_set_stack_report(true); low_ir_set_pool_report(true); c->stack_report = true; }   // RFC-0135 S3
        else if (strcmp(argv[i], "--diag-json") == 0) g_diag_json = true;
        // ★ RFC-0150 §8-9 (2026-10-22) — 첫 파일의 **글**을 표준 입력에서 받는다. 경로는 그대로 그 파일이 사는 자리라 의존은 거기서 찾는다.
        //   편집기(lowent-lsp)가 저장하지 않은 글 — 고치기 제안을 적용해 본 글 — 을 그 자리에서 검사하려고 둔다.
        else if (strcmp(argv[i], "--text-stdin") == 0) c->text_stdin = true;
        else if (strcmp(argv[i], "--refs") == 0 && i + 1 < argc) { c->refs_what = argv[++i]; g_refs_on = true; }
        else if (strcmp(argv[i], "--doc") == 0) c->want_doc = true;
        else if (strcmp(argv[i], "--doc-out") == 0 && i + 1 < argc) { c->want_doc = true; c->doc_out = argv[++i]; }
        // ★★★ `--config <file>` — **해결본**(RFC-0036 D5: `lowent.config`, 생성물·기계 소유).
        //   평평한 `name value` 줄들이다. 손잡이는 프로그램이 **선언**하고(`build option …`),
        //   값은 **여기서** 고른다. 그리고 `config <name>` 이 그것을 comptime 상수로 읽는다.
        else if (strcmp(argv[i], "--lock") == 0 && i + 1 < argc) lock_load(argv[++i]);
        else if (strcmp(argv[i], "--lock-write") == 0) c->want_lock_write = true;
        else if (strcmp(argv[i], "--pkg") == 0 && i + 1 < argc) c->pkg_path = argv[++i];
        // ★ `--hw <집합>` — 이 바이너리가 담을 기계 명령의 **범위**(RFC-0119 §9-3).
        //   none(기본) 소프트만 · pclmul 기계 명령만(검사 없음) · auto 둘 다 담고 시작할 때 한 번 고른다.
        else if (strcmp(argv[i], "--hw") == 0 && i + 1 < argc) {
            // ★ **범위는 빌드가 정한다**(RFC-0119 §9-3): 담을 명령 집합을 쉼표로 늘어놓는다.
            //   `none` 소프트만 · `auto` 담고 시작할 때 한 번 고른다 · 이름을 적으면 그 명령만(검사 없음).
            const char *v = argv[++i];
            // ★★★ **없는 기계에 담으라면 거절한다**(정본 §5.6(5b)) — 조용히 평범한 코드로
            //   바꾸지 않는다. 무엇이 돌지 짓는 사람이 알아야 한다.
            if (strcmp(v, "none") != 0 && strcmp(v, "auto") != 0) {
                const low_target_t *tg = low_ir_target();
                // ★ X-0055 곁 (2026-09-27) — `win64` 도 x86-64 기계다. 이름만 보고 막아서, 윈도용 측정 도구는
                //   `--hw auto` 로만 지을 수 있었다(명령 집합을 적으면 E-HW-TARGET).
                if (!tg || !tg->name || (strcmp(tg->name, "x86_64") != 0 && strcmp(tg->name, "win64") != 0)) {
                    low_fpf(low_stderr(),
                            "lowentc: E-HW-TARGET: `--hw {}` names instruction sets this machine (`{}`) does "
                            "not have. The tool does NOT quietly fall back — pick `--hw none` (plain code "
                            "everywhere) or `--hw auto` (carry both and choose once at start)\n",
                            proven_arg_cstr(v), proven_arg_cstr((tg && tg->name) ? tg->name : "?"));
                    return 2;
                }
            }
            low_cbe_set_hw_vaes(0);
            if (strcmp(v, "none") == 0) { low_cbe_set_hw_clmul(0); low_cbe_set_hw_aes(0);
                                          low_cbe_set_hw_simd(0); low_cbe_set_hw_avx2(0); low_cbe_set_hw_asm(0); }
            // ★ X-0055 (2026-09-27, 소유자 «auto 에 넣는다») — VAES 도 auto 에 든다. 소유자 기기(Zen 3+)에서 aes_ctr 1.53 배·자체 시험 3/3 PASS.
            //   시작할 때 CPU 와 자체 시험으로 고르고, 어긋나면 AES-NI 로 내려간다.
            else if (strcmp(v, "auto") == 0) { low_cbe_set_hw_vaes(1); low_cbe_set_hw_clmul(2); low_cbe_set_hw_aes(2);
                                               low_cbe_set_hw_simd(2); low_cbe_set_hw_avx2(2); low_cbe_set_hw_asm(2); }
            else {
                char buf[128]; size_t bn = strlen(v);
                if (bn >= sizeof buf) { low_fpf(low_stderr(), "lowentc: --hw list is too long\n"); return 2; }
                (void)low_bcopy(buf, sizeof buf, v, bn);
                low_cbe_set_hw_clmul(0); low_cbe_set_hw_aes(0);
                low_cbe_set_hw_simd(0); low_cbe_set_hw_avx2(0); low_cbe_set_hw_asm(0);
                for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
                    if (strcmp(tok, "pclmul") == 0) low_cbe_set_hw_clmul(1);
                    else if (strcmp(tok, "aes") == 0) low_cbe_set_hw_aes(1);
                    else if (strcmp(tok, "sse2") == 0) low_cbe_set_hw_simd(1);
                    else if (strcmp(tok, "avx2") == 0) { low_cbe_set_hw_simd(1); low_cbe_set_hw_avx2(1); }
                    // ★ 셋째 층 — 손으로 쓴 지름길. 내장함수 판을 **대신**하는 것이 아니라
                    //   같은 갈림에 후보로 선다: 없으면 내장함수, 그것도 없으면 셈 판.
                    else if (strcmp(tok, "asm") == 0) low_cbe_set_hw_asm(1);
                    // ★ X-0055 — VAES 를 담으면 AES·PCLMUL 도 담는다(VAES 판 GCM·GHASH 가 그 위에 선다).
                    //   VAES 가 없는 CPU 에서는 AES-NI·PCLMUL 로, 그것도 없으면 소프트로 내려간다 — 시작할 때 한 번 고른다.
                    else if (strcmp(tok, "vaes") == 0) { low_cbe_set_hw_vaes(1); low_cbe_set_hw_aes(2); low_cbe_set_hw_clmul(2); }
                    else {
                        low_fpf(low_stderr(), "lowentc: --hw takes none | auto | a comma list of "
                                        "pclmul,aes,sse2,avx2,asm,vaes (got `{}`)\n", proven_arg_cstr(tok));
                        return 2;
                    }
                }
            }
        }
        else if (strcmp(argv[i], "--no-fast") == 0) low_cbe_set_no_fast(true);
        else if (strcmp(argv[i], "--no-rvsdg") == 0) low_cbe_set_no_rvsdg(true);
        else if (strcmp(argv[i], "--no-elemsl") == 0) low_cbe_set_no_elemsl(true);
        else if (strcmp(argv[i], "--no-carry") == 0) low_cbe_set_no_carry(true);
        else if (strcmp(argv[i], "--conc-t0") == 0) low_cbe_set_conc_t0(true);
        else if (strcmp(argv[i], "--why-slow") == 0) { c->want_why = true; c->want_emitc = true; }
        else if (strcmp(argv[i], "--emit-gir") == 0) { c->want_gir = true; c->want_emitc = true; low_ir_set_ranges(true); }   // G-IR 글(첫 관통)
        else if (strcmp(argv[i], "--emit-gir-program") == 0) { c->want_gir = c->gir_program = true; c->want_emitc = true; low_ir_set_ranges(true); }   // `build --backend lowend` 가 쓴다 — `export` 한 `@main` 까지
        else if (strcmp(argv[i], "--emit-ir-key") == 0) { c->want_irkey = true; c->want_emitc = true; }   // 시험 도구의 열쇠(RFC-0194 §4 A)
        else if (strcmp(argv[i], "--emit-kinds") == 0) { c->want_kinds = true; c->want_emitc = true; }   // ★ B1-6 — 종류의 자료(새 뒤끝이 읽는다)
        else if (strcmp(argv[i], "--no-main") == 0) low_cbe_set_no_main(true);
        else if (strcmp(argv[i], "--emit-h") == 0) { c->want_emith = true; c->want_emitc = true; }
        // ★★★ **`--emit-ld`** — 이 프로그램을 링크하려면 무엇이 필요한가 (2026-07-20).
        //   ☞ 전엔 언어가 그것을 **말할 수 없었고**, 골든이 `-lm` 을 37 곳에서 손으로 붙였다.
        //     손으로 적은 것은 곧 **두 번째 표현**이고 갈린다 — `--emit-h` 를 도구가 내게
        //     만든 것과 **같은 논증**이다(교훈 7).
        //   ⇒ `cc $(lowentc --emit-ld f.low) …` 로 쓴다.
        else if (strcmp(argv[i], "--emit-ld") == 0) { c->want_emitld = true; c->want_emitc = true; }
        // ★★★ `--emit-db` — 내용주소 해시를 사이드파일로 (RFC-0012). 증분 빌드의 **전제**다.
        else if (strcmp(argv[i], "--emit-db") == 0) { c->want_emitdb = true; c->want_emitc = true; }
        // ★★★ `--emit-proof` — **증명 운반 검사**(RFC-0086). 지운 검사마다 규칙 id 와 그 규칙이
        //   쓴 수를 낸다. 신뢰 대상을 *분석기 수천 줄* 에서 *독립 검증기 수백 줄* 로 줄인다.
        else if (strcmp(argv[i], "--emit-proof") == 0) { c->want_emitproof = true; }
        // ★★★ `--emit-ledger` — 검사 원장(RFC-0162 §8-6 · 162-Q6). 요약 해시 + 검사 자리 + 규칙을 한 줄씩 낸다.
        else if (strcmp(argv[i], "--emit-ledger") == 0) { c->want_emitledger = true; }
        else if (strcmp(argv[i], "--review") == 0) { c->want_review = true; }
        else if (strcmp(argv[i], "--emit-rvsdg") == 0) { c->want_emitrvsdg = true; }
        // ★★★ `--emit-events` — **모델의 입력을 IR 에서 뽑는다**(16장 ⑥′). 차용 이벤트를 낸다.
        //   유계 전수 모델 체크는 **합성한** 열을 돌린다 ⇒ 진짜 프로그램의 열을 같은 모델에
        //   먹이면 모델↔구현 간극이 **이 방출 함수 하나**로 줄어든다.
        else if (strcmp(argv[i], "--emit-events") == 0) { c->want_emitevents = true; }
        else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            proven_byte_t *cb_ = NULL; proven_size_t cn_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
            if (low_read_file(argv[++i], 0, &cb_, &cn_, NULL) != 0) { low_fpf(low_stderr(), "cannot open config: {}\n", proven_arg_cstr(argv[i])); return 2; }
            char ln[256]; low_lines_t L_ = { cb_, cn_, 0 };
            low_ir_config_reset();
            while (low_lines_next(&L_, ln, sizeof ln)) {
                char nm[64], vl[64];
                if (ln[0] == '#' || ln[0] == '\n') continue;
                if (sscanf(ln, "%63s %63s", nm, vl) == 2) low_ir_config_add(nm, vl);
            }
            low_free(cb_);
        }
        // ★★★ **도구가 자기 버전을 말한다** (2026-08-01, v1 선언과 함께 신설).
        //   그전까지 `lowentc --version` 은 *"cannot read '--version'"* 이라고 답했다 —
        //   파일 이름인 줄 안 것이다. 버전을 못 말하는 도구는 **버그 보고를 받을 수 없다**:
        //   무엇이 그 답을 냈는지 재현할 수가 없다. 릴리스를 선언하는 순간 이건 결함이다.
        //   ☞ 숫자는 `LOW_VERSION` 한 곳에서 온다 — 문서와 도구가 어긋나면 게이트가 잡는다.
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {   // ★ RFC-0187 M5 — 물어본 사용법은 표준 출력 · 0
            print_usage(low_stdout(), argv[0]);
            return 0;
        }
        else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            low_pf("lowentc {} (Lowent {}) — on {}\n",
                   proven_arg_cstr(LOW_VERSION), proven_arg_cstr(LOW_VERSION), proven_arg_cstr(PROVEN_VERSION_STRING));
            // ★★★ **"버전" 한 낱말이 네 가지를 뜻하고 있었다** (RFC-0089 R4 · 단계 E).
            //   `1.0.0` 은 안에서는 *"RFC-0088 증거 기준 통과"* 인데 밖에서는 **호환성 약속**으로
            //   읽힌다. 네 축을 각자 부르고, **안 얼린 것은 안 얼렸다고 말한다.**
            // ★★★ **epoch 는 이제 열려 있다 — 잠정으로**(2026-08-05, 소유자 선언).
            //   여기서 **가장 조심할 것은 반올림**이다: 사람은 "열렸다" 를 "얼었다" 로 읽는다.
            //   ⇒ 약속하는 것과 **아직 약속하지 않는 것**을 같은 크기로 적는다.
            low_pf("  release (lowentc)   {}   — RFC-0088 evidence bar passed (NOT \"finished\")\n"
                   "  language revision   {}   — surface/semantics; moves when keywords/builtins change\n"
                   "  compatibility epoch {} ({})\n"
                   "                              ★ OPEN, PROVISIONALLY. An epoch is the ORIGIN you\n"
                   "                              start measuring compatibility from — hence a date.\n"
                   "                              PROMISED TODAY:  the ABI surface is recorded\n"
                   "                                (docs/abi-surface.h) and gated, so it can no\n"
                   "                                longer change SILENTLY. A change is ANNOUNCED.\n"
                   "                              NOT YET PROMISED:  that it will not change. The\n"
                   "                                language is still in development; the surface MAY\n"
                   "                                still move. `provisional` is exactly that gap\n"
                   "  maturity            {}   — (not stable-core)\n"
                   "  ☞ 수(키워드·빌트인·골든…)는 STATUS.md 에 있다 — 도구가 재고 게이트가 지킨다\n",
                   proven_arg_cstr(LOW_RELEASE), proven_arg_cstr(LOW_LANG_REV), proven_arg_cstr(LOW_ABI_EPOCH), proven_arg_cstr(LOW_ABI_EPOCH_STATUS), proven_arg_cstr(LOW_MATURITY));
            return 0;
        }
        // ★ `--no-smt` — SMT 백엔드를 끈다. **측정용 대조군**이다(후속 M): 같은 바이너리로
        //   켠 판/끈 판을 재야 그 이득이 실측이 된다. 끄면 느려질 뿐 틀리지 않는다.
        else if (strcmp(argv[i], "--no-smt") == 0) low_ir_set_smt(false);
        // ★ `--emit-smt` — SMT 백엔드가 던진 질의를 **표준 형식(SMT-LIB2)** 으로 낸다.
        //   외부 솔버(Z3·CVC5)가 같은 답을 내는지 대조하는 게이트의 재료다.
        else if (strcmp(argv[i], "--emit-smt") == 0) low_ir_set_smt_emit(true);
        else if (strcmp(argv[i], "--ir") == 0) c->want_ir = true;
        else if (strcmp(argv[i], "--emit-cfg") == 0) { c->want_cfg = true; c->want_ir = true; }   // 제어 흐름 그래프 — `--ir` 과 같은 IR 에서
        else if (strcmp(argv[i], "--emit-live") == 0) { c->want_live = true; c->want_cfg = true; c->want_ir = true; }   // 합류 자리의 매개변수
        else if (strcmp(argv[i], "--emit-struct") == 0) { c->want_struct = true; c->want_cfg = true; c->want_ir = true; }   // 구조로 되살린 것
        else if (strcmp(argv[i], "--emit-c") == 0) c->want_emitc = true;
        else if (strcmp(argv[i], "--emit-c-parts") == 0) { c->want_emitc = true; g_cbe_parts = true; }   // RFC-0194 §4 D — `build --dev` 가 부른다
        else if (strcmp(argv[i], "--run") == 0 && i + 1 < argc) c->run_op = argv[++i];
        // ★ `--run-batch` — **한 번 번역하고 여러 번 돌린다** (RFC-0146). 표준 입력의 한 줄이 `--run` 한 번이다
        //   (`<op> <인자>…`). 줄마다 프로세스를 갈라(fork) 돌리므로 한 줄이 남긴 것은 다음 줄에 닿지 않는다.
        else if (strcmp(argv[i], "--run-batch") == 0) c->run_batch = true;
        else if (strcmp(argv[i], "--batch-limit") == 0 && i + 1 < argc) c->batch_limit_s = proven_strtod(argv[++i], NULL);
        else if (strcmp(argv[i], "--unchecked") == 0) c->run_unchecked = true;
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            // ★ 정본 §5.6 (3) — 기계의 이름은 닫힌 집합이다. 모르는 이름을 받아 주면 조용히 호스트로 짓는다.
            if (!low_ir_set_target(argv[++i])) {
                // ★ RFC-0054 §8-6 — 묶음 마디(`avr` · `riscv32`)는 나무의 가지이지 기계가 아니다. 그 아래 이름을 고른다.
                if (low_ir_target_is_group(argv[i]))
                    low_fpf(low_stderr(), "E-CLI-TARGET: `{}` is a group in the target tree, not a target — pick a name under it "
                                    "(`--targets` shows the tree). The names are a closed set:", proven_arg_cstr(argv[i]));
                else
                low_fpf(low_stderr(), "E-CLI-TARGET: `{}` is not a build target — the names are a closed set:", proven_arg_cstr(argv[i]));
                for (proven_size_t t = 0; t < low_ir_target_count(); t++) low_fpf(low_stderr(), " {}", proven_arg_cstr(low_ir_target_name(t)));
                low_putc(low_stderr(), '\n');
                return 2;
            }
        }
        // ★ RFC-0152 (2026-10-23, 소유자 «사용자가 원하면 추가 옵션으로 변경 가능») — 프로그램 전체의 **큰 수 조각 폭**을 바꾼다.
        //   `machine.limb_bits` 의 값이 되고, 큰 수 모듈 `bigint` 를 쓰는 라이브러리가 모두 그 폭으로 돈다. 받는 값은 16 · 32 · 64 뿐이다.
        //   곱셈기 폭(`machine.mul_bits`)은 대상의 사실이라 바꾸지 않는다.
        else if (strcmp(argv[i], "--limb-bits") == 0 && i + 1 < argc) {
            const char *mv = argv[++i];
            if (strcmp(mv, "16") && strcmp(mv, "32") && strcmp(mv, "64")) {
                low_fpf(low_stderr(), "E-CLI-LIMBBITS: --limb-bits takes 16, 32 or 64 (the limb widths the big-number modules have), got `{}`\n", proven_arg_cstr(mv));
                return 2;
            }
            low_ir_set_limb_bits((unsigned)atoi(mv));
        }
        // ★ RFC-0015 §6.2 (2026-10-31 · W-20261031-0048) — 번역 때 도는 `fn` 하나의 **걸음 예산**(기본 IR_CTFE_STEPS). pkg.low 의 `build comptime_steps` 를 덮는다.
        else if (strcmp(argv[i], "--comptime-steps") == 0 && i + 1 < argc) {
            char *e = NULL; const char *mv = argv[++i]; unsigned long long v = strtoull(mv, &e, 10);
            if (!*mv || *e || v == 0 || v > 1000000000000ull) {
                low_fpf(low_stderr(), "E-CLI-COMPTIMESTEPS: --comptime-steps takes a whole number of VM steps from 1 to 10^12, got `{}`\n", proven_arg_cstr(mv));
                return 2;
            }
            low_ctfe_set_steps((proven_u64)v);
        }
        // ★★★★ **고정 창의 크기** (RFC-0112 D3(5) · WO-0211) — VM 이 다른 보드를 흉내 낸다.
        //   안 주면 타깃이 정한다(호스티드 64 KiB · 프리스탠딩은 `--emit-ldscript` 가 적는 기본 크기).
        else if (strcmp(argv[i], "--fixed-bytes") == 0 && i + 1 < argc) {
            char *e = NULL; unsigned long long v = strtoull(argv[++i], &e, 10);
            if (!e || *e || v == 0) {
                low_fpf(low_stderr(), "E-CLI-FIXED: --fixed-bytes wants a positive byte count, got `{}`\n", proven_arg_cstr(argv[i]));
                return 2;
            }
            low_ir_set_fixed_bytes((proven_size_t)v);
        }
        // ★★★★ **링커 스크립트 조각** (RFC-0112 D3(2) · 소유자 결정 2ⓑ). 프리스탠딩 프로그램의 고정 창은
        //   실행 파일에 크기가 박히지 않는다 — 보드의 링커 스크립트가 두 경계 기호를 정하고, 부팅하면 그
        //   사이가 쓰인다. 이 조각은 그 기본값이다: 보드 스크립트의 `SECTIONS` 안(RAM 영역의 `.bss` 뒤)에
        //   `INCLUDE` 하고, 크기는 보드에 맞게 고친다. 프로그램 없이 낸다.
        else if (strcmp(argv[i], "--emit-ldscript") == 0) {
            unsigned long long fb = 0;
            for (int j = 1; j < argc; j++)
                if (strcmp(argv[j], "--fixed-bytes") == 0 && j + 1 < argc) fb = strtoull(argv[j + 1], NULL, 10);
            if (!fb) fb = LOW_FIXED_BYTES_BOARD;
            low_pf("/* lowentc --emit-ldscript — the FIXED WINDOW of a freestanding Lowent program (RFC-0112 D3).\n"
                   " * INCLUDE this inside SECTIONS of your board's linker script, in a RAM region after .bss.\n"
                   " * The program carves `cap allocator` / `effects alloc` / region blocks from between the two\n"
                   " * symbols; it never learns the size at build time, so change it here for your board. */\n"
                   ".lw_fixed (NOLOAD) : ALIGN(8)\n"
                   "{{\n"
                   "    __lw_fixed_start = .;\n"
                   "    . = . + {};\n"
                   "    __lw_fixed_end = .;\n"
                   "}}\n", PROVEN_ARG((unsigned long long)(fb)));
            return 0;
        }
        else if (strcmp(argv[i], "--test") == 0) c->want_test = true;
        else if (strcmp(argv[i], "--ops") == 0) c->want_ops = true;
        // ★ RFC-0054 §8-6 (2026-10-24 소유자 «나무 + 축 값» — «도구가 펼친 값을 보여 준다») — 대상 나무와 마디마다 펼친 값을 낸다.
        else if (strcmp(argv[i], "--targets") == 0) { low_ir_print_targets(low_stdout()); return 0; }
        else if (strcmp(argv[i], "--absorbs") == 0) c->want_absorbs = true;
        else if (strcmp(argv[i], "--zones") == 0) c->want_zones = true;
        // ★ **def 마다의 지우기 계수** (RFC-0053 §8-9). `--ir` 의 사람 읽는 요약은
        //   파일 합계인데, `--ir` 은 딸려온 모듈까지 낮추므로 그 합계는 **수입-가중**이다
        //   (공유 라이브러리가 소비자 수만큼 다시 세어진다). 세는 쪽이 def 해시로 중복을
        //   없앨 수 있게, 한 줄에 하나씩 기계가 읽는 모양으로 낸다.
        else if (strcmp(argv[i], "--erasure") == 0) { c->want_erasure = true; c->want_ir = true; }
        // ★ arity 단일화의 **대조 스위치**. 나무를 세운 뒤 IR 을 내면 def 해시가
        //   **한 비트도 달라선 안 된다**(RFC-0012 내용주소화). 골든이 매번 그것을 잰다.
        else if (strcmp(argv[i], "--nest") == 0) c->want_nest = true;
        // ★ 나무를 **끈다** — 대조용. 세 오라클(해시·진단·런타임)이 이 둘을 매번 맞대 본다.
        else if (strcmp(argv[i], "--flat") == 0) c->want_flat = true;
        else if (c->run_op && c->npaths &&
                 ({ int t_ = run_arg_take(argv[i], c->run_op, &c->ra);
                    if (t_ == 2) return 2;
                    t_ == 0; })) { }
        else if (c->npaths < MAX_FILES) c->paths[c->npaths++] = argv[i];
        // ★★★ **넘치는 인자를 조용히 버리지 않는다** (2026-09-09 · REQ-0012).
        //   전에는 서른세 번째 파일이 그냥 사라졌고, 그 파일의 틀린 몸통은 검사되지 않은 채
        //   `--check` 가 초록으로 끝났다. 요청을 반만 들어주고 «됐다» 고 말하면 안 된다.
        else {
            low_fpf(low_stderr(), "E-DEP-LIMIT: more than {} input files were given; the rest would be "
                    "IGNORED and their code would go unchecked. Refusing is the honest answer "
                    "(compile in parts, or raise MAX_FILES and say why)\n", PROVEN_ARG((int)(MAX_FILES)));
            return 1;
        }
    }
    return -1;
}

/* 함께 쓸 수 없는 옵션과 빠진 파일 — 괜찮으면 -1 */
int cli_refuse(const cli_t *c, char **argv) {
    if (c->want_fix && c->want_fmt) {
        low_fpf(low_stderr(), "lowentc: --fix and --fmt are separate modes (RFC-0179 §8-2) — run them one at a time\n");
        return 2;
    }
    if (c->want_dry_run && !c->want_fix) {
        low_fpf(low_stderr(), "lowentc: --dry-run is only valid with --fix\n");
        return 2;
    }
    if (c->want_fix && c->npaths != 1) {
        low_fpf(low_stderr(), "lowentc: --fix takes exactly one source file\n");
        return 2;
    }
    // ★★ RFC-0149 §6.14 — 번역까지만 재는 대상(`word16`)은 내지도 돌리지도 않는다. 잰 적 없는 폭의 C 나 답을 내는 것보다 거절이 낫다.
    if (low_ir_target()->check_only && (c->want_emitc || c->run_op || c->run_batch || c->want_test || c->want_ir || c->want_emitproof || c->want_emitledger || c->want_emitevents)) {
        low_fpf(low_stderr(), "E-CLI-TARGET: `{}` is a check-only target — `--check` translates and checks a text at that address width, "
                        "but nothing is emitted or run for it (no machine of that width has been measured).\n", proven_arg_cstr(low_ir_target()->name));
        return 2;
    }
    if (!c->npaths) {
        low_fpf(low_stderr(), "lowentc {} — the Lowent compiler (VM + C back end) — on {}\n",
                proven_arg_cstr(LOW_VERSION), proven_arg_cstr(PROVEN_VERSION_STRING));
        // ★ 사용법이 **가진 기능의 절반을 안 적고 있었다**(`--emit-c`·`--config`·`--lock`·`--ops`).
        //   도구가 자기가 할 수 있는 일을 말하지 않으면, 그 기능은 **없는 것과 같다** —
        //   그리고 아무도 그것을 재지 않는다(교훈 4: 도구가 표현 못 하는 것은 아무도 실행하지 않는다).
        //   같은 논증이 **읽는 곳**에도 선다: 도구가 어떤 환경변수·파일 위치를 참조하는지
        //   말하지 않으면, 사용자는 도구의 동작을 재현할 수도 감사할 수도 없다.
        print_usage(low_stderr(), argv[0]);
        return 2;
    }

    return -1;
}
