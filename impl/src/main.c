// lowentc — **Lowent 컴파일러**의 CLI.
//
// ★ 이름이 **화석이었다**: `lowmini` 는 옛 **트리워킹 인터프리터**(그리고 그것이 돌리던
//   *두 번째, 문서화되지 않은 언어*)의 이름이다. 그 인터프리터는 삭제됐고 — 아래 사용법이
//   그렇게 말하고 있었다 — 그런데 **산물은 계속 그 이름을 달고 있었다.**
//   이름이 실체와 다르면 그것은 검사되지 않는 중복이고, 검사되지 않는 중복은 썩는다(PRINCIPLES.md §0).
//
// 지금 이 도구가 하는 일: 렉스 → 점-닫개 CST → **arity 정규화(나무)** → 단형화 →
//   검사(계약·효과·소유·가시성·계층·능력) → 스택 IR → **① VM 실행**  **② C 방출(네이티브)**.
//   그 둘이 같은 답을 내는지는 차등 스윕이 매번 대조한다.
//
//   lowentc [-t] [--cst] <file.low>
//     (default)  lex → parse → evaluate
//     --cst      dump the CST and stop
//     -t         also dump the token stream
#define _POSIX_C_SOURCE 200809L   // readlink(2) — -std=c23 은 POSIX 선언을 숨긴다
#define _DEFAULT_SOURCE           // realpath(3) — 같은 이유(std 모듈끼리의 자기-가림 판정)
#include "low_hwm.h"
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdlib.h>

#include "proven/heap.h"
#include "low_mem.h"
#include "low_rvsdg.h"
// ★ 2026-10-02 (proven v0.6.0 `alloc_check.h`) — 이 처리기의 힙은 모두 한 자리에서 받는다(2026-11-12 부터 low_mem.c 의 `low_heap` —
//   파일마다 같은 할당기를 쓰게 옮겼다). `make alloccheck` 빌드에서는 블록을 아는 할당기로 감싼다.
#define lw_heap low_heap
#include "proven/arena.h"
#include "proven/version.h"
#include "proven/float_parse.h"
#include <errno.h>
#include "low_lex.h"
#include "low_repair.h"
#include "low_cst.h"
#include "low_closer.h"
#include "low_blake3.h"
#include "low_check.h"
#include "low_typecheck.h"
#include "low_contract.h"
#include "low_region.h"
#include "low_doc.h"
#include "low_version.h"
#include "low_ir.h"
#include "low_cbe.h"
#include "low_kind.h"   // ★ B1-6 — --emit-kinds
#include "low_pkg.h"
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>


// ★ W-20261113-0024 — 다른 프로그램을 띄우기 전에 표준 출력 · 오류를 비운다(그 프로그램의 글보다 먼저 쓴 글이 먼저 나가게). 전에는
//   stdio 가 비우지 않아 관(pipe)으로 보낼 때 처리기의 글이 자식의 글 뒤에 나올 수 있었다.
static int low_system(const char *cmd) { low_flush_std(); return system(cmd); }
static FILE *low_popen(const char *cmd, const char *mode) { low_flush_std(); return popen(cmd, mode); }

static bool g_stack_report_on;   /* RFC-0150 §8-11 — `--stack-report` 의 풀 상한 머리줄 */
static bool g_text_stdin;   // `--text-stdin` — 첫 파일의 글을 표준 입력에서 받는다(경로는 자리만 말한다)
static bool read_file(const char *path, proven_byte_t **out_buf, proven_size_t *out_len) {   // ★ W-20261113-1122 — proven 의 파일 읽기(전엔 fopen · fseek · fread)
    return low_read_file(path, 0, out_buf, out_len, NULL) == 0;
}

static void dump_tokens(const low_lex_result_t *lex) {
    low_pf("== tokens ({}) ==\n", PROVEN_ARG((size_t)((size_t)lex->tokens.len)));
    for (proven_size_t i = 0; i < lex->tokens.len; i++) {
        const low_token_t *t = PROVEN_ARRAY_GET(&lex->tokens, low_token_t, i);
        low_pf("{:3}:{:<3} {:<8}", PROVEN_ARG((unsigned)(t->line)), PROVEN_ARG((unsigned)(t->col)), proven_arg_cstr(low_tok_kind_name(t->kind)));
        if (t->kw) low_pf(" kw#{}", PROVEN_ARG((int)((int)t->kw)));
        // ★ 렉심은 **비어 있어도 찍는다**(`''`). `if (size)` 로 생략하니 빈 문자열 리터럴 `""` 이
        //   렉심 없는 줄이 됐고, check-regexlex 의 줄 파서가 그 줄을 **조용히 버렸다** — 두 렉서가
        //   같은데 대조기가 발산을 보고했다. 빈 문자열을 쓴 첫 픽스처(vm_str)가 드러낸 잠복 결함.
        //   토큰이 있으면 렉심 자리도 있어야 한다 — 없음과 빈 것은 다르다.
        low_puts(low_stdout(), "  '"); low_write(low_stdout(), t->lex.ptr, t->lex.size); low_putc(low_stdout(), '\'');
        low_putc(low_stdout(), '\n');
    }
}
// ★★ 진단은 **stderr** 로 간다. stdout 이 아니다.
//   `--emit-c` 는 **stdout 으로 C 소스를 낸다.** 그런데 진단도 stdout 으로 나가고 있어서,
//   경고 하나만 있어도 생성된 파일이 **오염**됐다:
//
//       $ lowentc --emit-c prog.low > prog.c && cc prog.c
//       prog.c:1:1: error: expected identifier before '==' token
//           == parse diagnostics (3) ==
//
//   즉 **경고가 하나라도 있는 프로그램은 네이티브로 빌드할 수가 없었다.**
//   (그리고 이번 세션에 W-NOT-YET 고지를 여럿 추가했으니 — 그만큼 더 많이 깨졌다.)
//   자동 차등 훑기를 쓰다 드러났다: **도구를 도구로 쓰면 도구의 결함이 보인다.**
// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **주 사용자가 AI 인데 출력이 산문이었다** (`--diag-json` · REQ-0003)
//
//   안정 코드는 **이미 있었다**(`E-EFFECT-NO-CAP`·`E-VM-BOUNDS` …). 없던 것은 그것을
//   **파싱 없이 읽을 형식**이다. 지금까지 도구가 이 컴파일러를 쓰려면 한국어/영어 산문을
//   정규식으로 뜯어야 했고, 그러면 **메시지 문구가 바뀔 때마다 도구가 깨진다.**
//
//   `--diag-json` 은 진단 하나를 JSON 한 줄로 낸다(JSONL — 스트리밍 가능):
//       {"sev":"error","phase":"parse","code":"E-DOT-DOUBLE","line":3,"col":7,"msg":"…"}
//   산문 렌더는 `msg` 에 그대로 남는다 — 사람이 읽을 것을 뺏지 않는다. **코드가 계약이고
//   msg 는 편의**라는 것이 이 형식의 요점이다.
//
//   **JSONL 은 stderr 로 간다.** stdout 은 `--emit-c` 가 C 를 찍는 곳이라 건드리지 않는다.
//   `--check` 의 판정도 `{"result":…,"exit":…}` 한 줄로 stderr 에 함께 낸다 — 진단만
//   구조화하고 결론은 산문에서 긁게 두면 그 절반이 도구를 깨뜨린다.
//
//   ⚠ 정직: `low_diag_t` 는 **파일 식별자를 안 갖는다**(line/col 뿐). 다중 파일 입력에서
//   어느 파일인지는 산문 출력에서도 이미 없다 — 여기서 지어내지 않고 그대로 비운다.
//   ★ **repair id 가 붙는다** (REQ-0003 닫힘 · 후속 I, 2026-08-04). 코드가 *"무엇이 틀렸나"* 를,
//   수리 id 가 *"무엇을 하면 되나"* 를 말한다 — 둘 다 안정 식별자이고 산문 파싱이 필요 없다.
//   출처는 `low_repair.c` **하나**이고, 방출 자리가 채운 값이 있으면 **그쪽이 이긴다**.
//   ⚠ 정직: 코드만으로 수리가 정해지지 않는 자리는 **비운다**(레지스트리의 NOREPAIR 목록에
//   이유가 적혀 있다). 지어낸 수리는 없는 수리보다 나쁘다 — 읽는 쪽이 그대로 실행한다.
static bool g_diag_json = false;

static void json_str(low_out_t *f, const char *s) {
    low_putc(f, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"':  low_puts(f, "\\\""); break;
            case '\\': low_puts(f, "\\\\"); break;
            case '\n': low_puts(f, "\\n");  break;
            case '\r': low_puts(f, "\\r");  break;
            case '\t': low_puts(f, "\\t");  break;
            default:
                if (*p < 0x20) low_fpf(f, "\\u{:04x}", PROVEN_ARG((unsigned)(*p)));
                else           low_putc(f, (int)*p);
        }
    }
    low_putc(f, '"');
}

static const char *sev_name(low_severity_t s) {
    switch (s) {
        case LOW_SEV_ERROR:   return "error";
        case LOW_SEV_WARNING: return "warning";
        default:              return "note";
    }
}

// ★★★ **설명은 한 모양으로 나온다** (RFC-0089 R5 · 단계 E, 2026-08-03).
//
//   도구는 *"왜"* 를 **세 곳**에서 말해 왔다: 진단(`--diag-json`) · 하강 이유(`--why-slow`) ·
//   방출 자격의 이유(R1 의 `plan.why`). 셋이 서로 다른 모양이면 그것을 읽는 쪽(CLI·IDE·AI)이
//   **세 번 파싱**해야 하고, 한 곳의 문구가 바뀌면 그 도구가 깨진다. 새 정보를 만드는 일이
//   아니라 **이미 아는 것의 출구를 하나로** 만드는 일이다.
//
//       {"rule":…, "sev":…, "phase":…, "span":{"line":L,"col":C},
//        "promise":…, "fact":…, "relation":…, "msg":…, "repair":…}
//
//   · rule     — **안정 식별자**(E-…/W-…). 이것이 계약이고 `msg` 는 편의다.
//   · span     — 어디인가. 모르는 자리는 0 이다(지어내지 않는다).
//   · promise  — 무엇이 약속됐는가(규칙이 말하는 것).
//   · fact     — 무엇이 실제인가(도구가 잰 것).
//   · relation — 그 둘의 관계: violates(어겼다) · unmet(못 지켰다) · absent(없다).
//
//   ⚠ **정직**: 보통의 진단에는 `promise`/`fact` 를 **안 붙인다.** 지금 도구가 그 둘을 따로
//     아는 자리는 하강 이유와 방출 자격뿐이고, 나머지에 대해 산문을 쪼개 지어내면 그것은
//     구조가 아니라 **꾸며낸 구조**다. 아는 자리에만 적고, 모르는 자리는 비운다.
static void expl_json(const char *rule, const char *sev, const char *phase,
                      const char *file, unsigned line, unsigned col, const char *promise,
                      const char *fact, const char *relation, const char *msg,
                      const char *repair) {
    low_puts(low_stderr(), "{\"rule\":");        json_str(low_stderr(), rule ? rule : "");
    low_puts(low_stderr(), ",\"sev\":");         json_str(low_stderr(), sev);
    low_puts(low_stderr(), ",\"phase\":");       json_str(low_stderr(), phase);
    if (file) { low_puts(low_stderr(), ",\"file\":"); json_str(low_stderr(), file); }   // ★ 2026-09-14 — 파일을 아는 진단은 파일도 싣는다
    low_fpf(low_stderr(), ",\"span\":{{\"line\":{},\"col\":{}}}", PROVEN_ARG((unsigned)(line)), PROVEN_ARG((unsigned)(col)));
    if (promise) { low_puts(low_stderr(), ",\"promise\":"); json_str(low_stderr(), promise); }
    if (fact)    { low_puts(low_stderr(), ",\"fact\":");    json_str(low_stderr(), fact); }
    low_puts(low_stderr(), ",\"relation\":");    json_str(low_stderr(), relation);
    low_puts(low_stderr(), ",\"msg\":");         json_str(low_stderr(), msg ? msg : "");
    if (repair)  { low_puts(low_stderr(), ",\"repair\":");  json_str(low_stderr(), repair); }
    low_puts(low_stderr(), "}\n");
}

// ★ 한 파일에서 온 나무 전체에 그 파일 경로를 새긴다 (단계 V).
static void cst_stamp_file(low_cst_t *nd, const char *file) {
    if (!nd) return;
    nd->file = file;
    for (proven_size_t i = 0; i < nd->nkids; i++) cst_stamp_file(nd->kids[i], file);
}

static void dump_diags(const char *what, const proven_array_t *diags) {
    if (!diags->len) return;
    if (g_diag_json) {
        // phase = `what` 의 첫 낱말 ("parse diagnostics" → "parse").
        char phase[32]; (void)low_bcopy(phase, sizeof phase, what, strcspn(what, " "));
        for (proven_size_t i = 0; i < diags->len; i++) {
            const low_diag_t *d = PROVEN_ARRAY_GET(diags, low_diag_t, i);
            // ★ 규칙을 어긴 것이 진단이다 — relation 은 언제나 `violates`.
            // ★ 수리는 **한 곳에서** 온다: 방출 자리가 채웠으면 그것, 아니면 레지스트리.
            //   (`low_repair.c` — 코드가 수리를 결정하는 자리만 표에 있다.)
            expl_json(d->code, sev_name(d->sev), phase, d->file, d->line, d->col,
                      NULL, NULL, "violates", low_diag_text(d),
                      d->repair ? d->repair : low_repair_for(d->code));
        }
        return;
    }
    low_fpf(low_stderr(), "== {} ({}) ==\n", proven_arg_cstr(what), PROVEN_ARG((size_t)((size_t)diags->len)));
    for (proven_size_t i = 0; i < diags->len; i++) {
        const low_diag_t *d = PROVEN_ARRAY_GET(diags, low_diag_t, i);
        // ★ 파일을 아는 진단은 **파일부터** 말한다 — 한 단위가 여러 파일이고 줄은 파일마다
        //   1 부터 다시 시작하기 때문이다(단계 V). 모르면 여태처럼 줄만 말한다: **없는 것을
        //   지어내지 않는다.**
        if (d->file) low_fpf(low_stderr(), "  {}:{}:{} {}: {}\n", proven_arg_cstr(d->file), PROVEN_ARG((unsigned)(d->line)), PROVEN_ARG((unsigned)(d->col)), proven_arg_cstr(d->code), proven_arg_cstr(low_diag_text(d)));
        else         low_fpf(low_stderr(), "  {}:{} {}: {}\n", PROVEN_ARG((unsigned)(d->line)), PROVEN_ARG((unsigned)(d->col)), proven_arg_cstr(d->code), proven_arg_cstr(low_diag_text(d)));
    }
}


// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **의존은 이름이 아니라 내용이다** (RFC-0032 D3/D4 · RFC-0023 내용주소화)
//
//   `use math from "lib/math.low" .` — `from` 이 **어디서 오는가**를 말한다.
//   그리고 락파일(`lowent.lock`)이 **그것이 무엇인가**를 말한다: **내용의 해시**.
//
//   ★ 요점은 이것이다: **미러를 신뢰하지 않아도 무결하다.** 어디서 받았든 —
//     공개 서버든, 사설 서버든, 남의 캐시든 — **해시가 같으면 같은 패키지다.**
//     Go 의 sumdb 가 푸는 문제를 내용주소화가 **구조적으로** 없앤다.
//
//   ★★ 그리고 해시가 다르면 **거절한다**. 조용히 새 버전을 쓰는 것이 바로 공급망 사고다.
typedef struct { char name[64]; char hex[65]; } lock_ent_t;
static lock_ent_t g_lock[64];
static int        g_nlock = 0;
static bool       g_have_lock = false;
static const char *g_pkg_path = NULL;   // --pkg <file> — 매니페스트 위치를 명시(발견 걷기 생략)
static low_out_t  *g_lock_out = NULL;   // --lock-write 가 pkg.lock **파일**에도 쓴다 (매니페스트가 있을 때)
static char        g_lock_path[600];    // ★ 2026-10-31 — 쓸 pkg.lock 의 자리(첫 항목을 적을 때 연다 — 적을 것이 없으면 파일을 만들지 않는다)
static char        g_pkg_real[4096];    // 매니페스트 폴더의 실경로(포함 파일의 잠금 이름이 그것에 상대적이다)

static void lock_load(const char *path) {
    proven_byte_t *fb_ = NULL; proven_size_t fn_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(path, 0, &fb_, &fn_, NULL) != 0) { low_fpf(low_stderr(), "cannot open lockfile: {}\n", proven_arg_cstr(path)); exit(2); }
    g_have_lock = true;
    char ln[256]; low_lines_t L_ = { fb_, fn_, 0 };
    while (low_lines_next(&L_, ln, sizeof ln) && g_nlock < 64) {
        if (ln[0] == '#' || ln[0] == '\n') continue;
        if (sscanf(ln, "%63s %64s", g_lock[g_nlock].name, g_lock[g_nlock].hex) == 2) g_nlock++;
    }
    low_free(fb_);
}

// ★ --lock-write 의 항목은 먼저 모은다. pkg.lock **파일**은 끝에서 쓴다 — 매니페스트가 의존을 선언했거나 단위가 `include_text` 로 파일을
//   읽을 때만(락은 선언된 입력의 그림자다 · 2026-10-31 — 의존 없는 루트 매니페스트 옆에 락이 생겨 모든 하위 컴파일이 그것을 읽었다).
static char g_lock_ents[256][4300]; static int g_nlock_ents;
static void lock_emit(const char *name, const char *hex) {
    low_pf("{} {}\n", proven_arg_cstr(name), proven_arg_cstr(hex));
    if (g_nlock_ents < 256) low_bfmt(g_lock_ents[g_nlock_ents++], sizeof g_lock_ents[0], "{} {}", proven_arg_cstr(name), proven_arg_cstr(hex));
}
static void lock_file_write(bool allowed) {
    if (!allowed || !g_lock_path[0]) return;
    g_lock_out = low_out_open(g_lock_path, "w");
    if (!g_lock_out) return;
    low_fpf(g_lock_out, "# pkg.lock — content hashes (BLAKE3) of every dependency and every file read by include_text.\n"
                        "# Regenerate with: lowentc --lock-write <entry.low>\n");
    for (int i = 0; i < g_nlock_ents; i++) low_fpf(g_lock_out, "{}\n", proven_arg_cstr(g_lock_ents[i]));
    if (low_out_close(g_lock_out) != 0)   // ★ W-20261113-0024 — 닫기가 쓰기가 닿았는지 답한다(전엔 그 답을 버렸다)
        low_fpf(low_stderr(), "lowentc: could not finish writing {}\n", proven_arg_cstr(g_lock_path));
    g_lock_out = NULL;
}
static void hash_hex(const proven_byte_t *b, proven_size_t n, char out[65]);
// ★★ RFC-0015 §6.4 · §8-3 (2026-10-31 · 소유자 «다른 것들 다 진행» · W-20261031-1421) — `include_text` 의 파일.
//   ① 그 소스 파일의 폴더 안에 머문다 — 실경로로 맞대므로 심볼릭 링크로 폴더 밖을 가리켜도 거절한다.
//   ② 잠금 파일이 있으면 의존과 같이 **내용**을 고정한다: 이름은 `include:<매니페스트 폴더에서 본 경로>`(매니페스트가 없으면 실경로),
//      값은 BLAKE3. 다른 해시 = E-DEP-HASH · 없는 항목 = E-DEP-UNLOCKED. `--lock-write` 가 그 항목을 적는다.
#define INC_MAX (1024u * 1024u)
static bool inc_resolve(const char *srcfile, const char *rel, char real[4096], char *why, size_t whycap) {
    char dir[4096], full[8300], dreal[4096];
    const char *sl = srcfile ? strrchr(srcfile, '/') : NULL;
    if (sl) low_bfmt(dir, sizeof dir, "{}", low_sv(srcfile, (int)(sl - srcfile))); else low_bfmt(dir, sizeof dir, ".");
    if (!dir[0]) low_bfmt(dir, sizeof dir, "/");
    low_bfmt(full, sizeof full, "{}/{}", proven_arg_cstr(dir), proven_arg_cstr(rel));
    if (!realpath(dir, dreal) || !realpath(full, real)) {
        low_bfmt(why, whycap, "`include_text`: cannot read `{:.200}` (read from the folder of this source file)", proven_arg_cstr(full));
        return false;
    }
    size_t dl = strlen(dreal);
    if (!(dl == 1 && dreal[0] == '/') && (strncmp(real, dreal, dl) != 0 || real[dl] != '/')) {
        low_bfmt(why, whycap, "`include_text \"{:.120}\"`: the path is read from the folder of this source file and stays inside it — "
                 "it leads outside through a link (RFC-0015 §6.4)", proven_arg_cstr(rel));
        return false;
    }
    return true;
}
static void inc_lock_name(const char *real, char *out, size_t cap) {
    size_t pl = strlen(g_pkg_real);
    if (pl && strncmp(real, g_pkg_real, pl) == 0 && real[pl] == '/') low_bfmt(out, cap, "include:{}", proven_arg_cstr(real + pl + 1));
    else low_bfmt(out, cap, "include:{}", proven_arg_cstr(real));
}
static bool inc_read(const char *real, proven_u8 **out, proven_size_t *n, char *why, size_t whycap) {
    proven_u8 *b = NULL; proven_size_t got = 0; bool err = false;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(real, INC_MAX + 1, &b, &got, &err) != 0) { low_bfmt(why, whycap, "`include_text`: cannot read `{:.200}`", proven_arg_cstr(real)); return false; }
    if (err || got > INC_MAX) {
        low_free(b);
        low_bfmt(why, whycap, err ? "`include_text`: reading `{:.200}` failed" : "`include_text`: `{:.200}` is larger than 1 MiB — a file read when translating holds at most that", proven_arg_cstr(real));
        return false;
    }
    *out = b; *n = got;
    return true;
}
static bool inc_reader(const char *srcfile, const char *rel, proven_u8 **out, proven_size_t *n, char *why, proven_size_t whycap) {
    char real[4096];
    if (!inc_resolve(srcfile, rel, real, why, whycap) || !inc_read(real, out, n, why, whycap)) return false;
    if (!g_have_lock) return true;
    char name[4200], hex[65];
    inc_lock_name(real, name, sizeof name);
    hash_hex(*out, *n, hex);
    for (int i = 0; i < g_nlock; i++) {
        if (strcmp(g_lock[i].name, name) != 0) continue;
        if (strcmp(g_lock[i].hex, hex) == 0) return true;
        low_bfmt(why, whycap, "E-DEP-HASH: `include_text \"{:.100}\"` does NOT match the lockfile (`{:.100}` locked {:.16}…, actual {:.16}…) — "
                 "the file changed since `--lock-write`; a pinned build does not read different bytes under the same name", proven_arg_cstr(rel), proven_arg_cstr(name), proven_arg_cstr(g_lock[i].hex), proven_arg_cstr(hex));
        low_free(*out); *out = NULL;
        return false;
    }
    low_bfmt(why, whycap, "E-DEP-UNLOCKED: `include_text \"{:.100}\"` has no entry in the lockfile (`{:.100}`) — run with --lock-write to record "
             "what you are building against", proven_arg_cstr(rel), proven_arg_cstr(name));
    low_free(*out); *out = NULL;
    return false;
}

static void hash_hex(const proven_byte_t *b, proven_size_t n, char out[65]) {
    proven_u8 h[32];
    low_blake3_256(b, n, h);
    for (int i = 0; i < 32; i++) low_bfmt(out + i * 2, 3, "{:02x}", PROVEN_ARG((unsigned)(h[i])));
    out[64] = 0;
}

// 의존을 **검증한다**. 락파일이 있으면: 없는 항목 = 거절 · 다른 해시 = 거절.
static bool dep_verify(const char *name, const char *path,
                       const proven_byte_t *buf, proven_size_t len, bool write_lock) {
    char hex[65];
    hash_hex(buf, len, hex);
    if (write_lock) { lock_emit(name, hex); return true; }
    if (!g_have_lock) return true;   // 락파일을 안 줬으면 고정할 것이 없다(그리고 그렇게 말하지 않는다)
    for (int i = 0; i < g_nlock; i++) {
        if (strcmp(g_lock[i].name, name) != 0) continue;
        if (strcmp(g_lock[i].hex, hex) == 0) return true;
        low_fpf(low_stderr(), "E-DEP-HASH: dependency `{}` ({}) does NOT match the lockfile.\n"
                "  locked  {}\n  actual  {}\n"
                "  The content changed. That is the whole point of pinning content and not names:\n"
                "  you do not have to trust WHERE it came from — only WHAT it is. A mirror that\n"
                "  serves different bytes under the same name is exactly the supply-chain attack\n"
                "  this refusal exists to stop.\n", proven_arg_cstr(name), proven_arg_cstr(path), proven_arg_cstr(g_lock[i].hex), proven_arg_cstr(hex));
        return false;
    }
    low_fpf(low_stderr(), "E-DEP-UNLOCKED: dependency `{}` ({}) has no entry in the lockfile.\n"
            "  An unpinned dependency is whatever the server felt like sending TODAY.\n"
            "  Run with --lock-write to record what you are actually building against.\n", proven_arg_cstr(name), proven_arg_cstr(path));
    return false;
}

// `use <name> from "<path>"` 를 **토큰에서** 읽는다 (문자열 스캔이 아니라 렉서에게 묻는다).
// ★ from-생략 `use <name> .` / `use <name> as <y> .` 도 잡는다 — paths_out = "" 로 표시하고
//   해소(예약 std → 매니페스트 → 형제 dir, RFC-0011 §6.3)는 호출자가 한다.
// ★★★★ **입력 파일이 조용히 사라졌다** (2026-09-09 · REQ-0012). 이 훑기는 `found == max` 에서
//   멈추기만 했다 — 열일곱 번째 `use … from` 은 **로드되지 않았고**, 그 파일의 틀린 몸통은
//   검사되지 않은 채 `--check` 가 초록으로 끝났다(경고 `W-USE-EXTERNAL` 하나만 남았다).
//   ⇒ 몇 개를 담았는지와 **몇 개가 있었는지**를 함께 말한다. 자르는 자리는 자른다고 말해야 한다.
//   ☞ *«못 담았다» 를 말하지 않는 자르기는 «없었다» 와 구별되지 않는다.*
#define MAX_DEPS_PER_FILE 32
static int deps_of(proven_allocator_t heap, const proven_byte_t *buf, proven_size_t len,
                   char names[][64], char paths_out[][256], int max, int *total) {
    proven_u8str_view_t sv = { .ptr = buf, .size = len };
    low_lex_result_t lx = low_lex(heap, sv);
    const low_token_t *t = (const low_token_t *)lx.tokens.data;
    proven_size_t n = lx.tokens.len;
    int found = 0;
    if (total) *total = 0;
    for (proven_size_t i = 0; i + 2 < n; i++) {
        if (t[i].kw != LOW_KW_USE) continue;
        if (t[i + 1].kind != LOW_TOK_IDENT) continue;
        proven_size_t nn = t[i + 1].lex.size < 63 ? t[i + 1].lex.size : 63;
        if (i + 3 < n && t[i + 2].kind == LOW_TOK_IDENT &&
            proven_u8str_view_eq(t[i + 2].lex, proven_u8str_view_from_cstr("from")) &&
            t[i + 3].kind == LOW_TOK_STRING) {
            if (total) (*total)++;
            if (found >= max) continue;              // 담지는 못해도 **세기는 한다**
            memcpy(names[found], t[i + 1].lex.ptr, nn); names[found][nn] = 0;
            proven_size_t pn = t[i + 3].lex.size < 255 ? t[i + 3].lex.size : 255;
            memcpy(paths_out[found], t[i + 3].lex.ptr, pn); paths_out[found][pn] = 0;
            found++;
        } else if (t[i + 2].kind == LOW_TOK_DOT ||
                   (t[i + 2].kind == LOW_TOK_IDENT &&
                    proven_u8str_view_eq(t[i + 2].lex, proven_u8str_view_from_cstr("as")))) {
            if (total) (*total)++;
            if (found >= max) continue;
            memcpy(names[found], t[i + 1].lex.ptr, nn); names[found][nn] = 0;
            paths_out[found][0] = 0;   // from-생략 — 3계층 해소 대상
            found++;
        }
    }
    return found;
}

// ── from-생략 1계층: **예약(표준) 모듈** — 도구 설치 dir 의 닫힌 집합 (RFC-0011 §6.3 ①) ──
//
// ★ 이름은 **파일 안의 `module` 선언**이다, 파일 이름이 아니다(lib/vec.low 의 모듈은 vecs).
//   그래서 std dir 을 한 번 훑어 이름→파일 지도를 만든다. ambient 환경변수 재지정은 없다
//   (2D: 예약 이름 해소의 뿌리는 **설치 자체**다 — 실행파일 기준 상대 경로).
#include <dirent.h>
typedef struct { char name[64]; char path[512]; bool tool; } std_mod_t;   // tool = 도구와 함께 온 표준 모듈(../std · ../../lib) — 사용자 스코프가 아니다(RFC-0160 §6 설치 3)
// ★★★ **칸이 모자라면 말한다** (2026-09-21). 전에는 64 칸이었고, 넘치면 `readdir` 루프가 **조용히**
//   멈췄다. 표준 라이브러리가 63 개로 자라자 사용자 스코프(`~/.lowent/lib`)에 남은 자리가 한 칸뿐이
//   되어, `lowentc install` 로 넣은 모듈이 **디렉터리 순서에 따라** 색인에서 사라졌다 — `use greeter .`
//   가 E-IR-UNDEF 로 호출자를 탓했다(골든 `install --user` 가 캐시가 풀린 날에만 빨갰다).
//   ⇒ 칸을 넉넉히 두고, 그래도 넘치면 버리는 대신 **한 번 소리 내어** 알린다.
#define LOW_STD_CAP 1024
static std_mod_t g_std[LOW_STD_CAP];
static int       g_nstd = -1;   // -1 = 아직 안 훑음

// 소스 바이트에서 `module <name> .` 을 읽는다 — std_scan_dir 과 **같은 규칙**(한 어휘, 한 자리).
static bool mod_name_of(const proven_byte_t *b, proven_size_t n, char *out, size_t cap) {
    if (!b || !n) return false;
    for (proven_size_t i = 0; i < n; ) {
        while (i < n && (b[i] == ' ' || b[i] == '\n' || b[i] == '\t' || b[i] == '\r')) i++;
        if (i + 7 <= n && memcmp(b + i, "module ", 7) == 0) {
            i += 7;
            proven_size_t s = i;
            while (i < n && b[i] != ' ' && b[i] != '\n' && b[i] != '.') i++;
            size_t ln = (size_t)(i - s);
            if (!ln || ln >= cap) return false;
            memcpy(out, b + s, ln); out[ln] = 0;
            return true;
        }
        while (i < n && b[i] != '\n') i++;
        if (i < n) i++;
    }
    return false;
}

static void std_scan_dir(const char *dir, bool tool) {
    low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기(전엔 opendir · readdir)
    if (!low_dir_open(&d, dir)) return;
    char dn_[256];
    while (low_dir_next(&d, dn_, sizeof dn_)) {
        if (g_nstd >= LOW_STD_CAP) {
            static bool told;
            if (!told) low_fpf(low_stderr(), "lowentc: ★ module index is full ({}) — modules under {} were NOT indexed; "
                                       "`use <name> .` for them will fail. Raise LOW_STD_CAP.\n", PROVEN_ARG((int)(LOW_STD_CAP)), proven_arg_cstr(dir));
            told = true;
            break;
        }
        size_t ln = strlen(dn_);
        if (ln < 5 || strcmp(dn_ + ln - 4, ".low") != 0) continue;
        char fp[600]; low_bfmt(fp, sizeof fp, "{}/{}", proven_arg_cstr(dir), proven_arg_cstr(dn_));
        proven_byte_t *fbuf_ = NULL; proven_size_t fn_ = 0;
        if (!read_file(fp, &fbuf_, &fn_)) continue;
        // 줄 머리의 `module <name> .` 을 찾는다 (rem 줄은 건너뛴다).
        // ★★★ **파일 전체를 훑는다** (2026-09-04, 라이브러리 보안 검토).
        //   전에는 **앞 4096 바이트만** 읽었다. 머리말이 그보다 길면 `module` 선언을 못 보고,
        //   그 모듈은 표준 색인에서 **조용히 사라졌다**. 그러면 `use <이름> .`(경로 생략)이
        //   해소되지 않고 부르는 쪽에는 `E-IR-UNDEF`(undefined name) 만 남는다 — 도구가
        //   **호출자를 탓한다**(교훈 5: 틀린 것은 도구인데 네 프로그램이 틀렸다고 말한다).
        //   실측: `lib/pool.low` 은 머리말이 7458 바이트라 **이미 사라져 있었다**(아무도 못 봤다 —
        //   픽스처가 모두 `from "…"` 경로 형태로 불렀기 때문이다). `lib/regex.low` 은 머리말이
        //   한 줄 늘자 4096 을 넘어 그날로 사라졌고, 그제야 픽스처가 빨간불이 되어 보였다.
        //   ⇒ 한 줄씩 읽어 **길이와 무관하게** 찾는다. 파일당 한 번, 시작할 때뿐이다.
        //   ★ W-20261113-0024 — 파일을 proven 힙의 버퍼로 한 번에 읽고(read_file) 줄을 그 안에서 짚는다. 전엔 getline 이 C 의 버퍼를
        //     주었고 그것을 C 의 free 로 돌려줬다(처리기에 남은 마지막 libc 할당 짝이었다).
        for (proven_size_t ls_ = 0; ls_ < fn_; ) {
            proven_size_t le_ = ls_; while (le_ < fn_ && fbuf_[le_] != '\n') le_++;
            const char *p = (const char *)fbuf_ + ls_, *end_ = (const char *)fbuf_ + le_;
            ls_ = le_ + 1;
            while (p < end_ && (*p == ' ' || *p == '\t')) p++;
            if (end_ - p < 7 || strncmp(p, "module ", 7) != 0) continue;
            p += 7;
            const char *q = p; while (q < end_ && *q && *q != ' ' && *q != '\r' && *q != '.') q++;
            size_t mn = (size_t)(q - p);
            if (mn > 0 && mn < 64) {
                low_bfmt(g_std[g_nstd].name, 64, "{}", low_sv(p, (int)mn));
                low_bfmt(g_std[g_nstd].path, 512, "{}", proven_arg_cstr(fp));
                g_std[g_nstd].tool = tool;
                g_nstd++;
            }
            break;
        }
        low_free(fbuf_);
    }
    low_dir_close(&d);
}

static void std_scan(const char *argv0) {
    if (g_nstd >= 0) return;
    g_nstd = 0;
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r <= 0) low_bfmt(exe, sizeof exe, "{}", proven_arg_cstr(argv0));
    char *sl = strrchr(exe, '/');
    if (sl) *sl = 0; else low_bfmt(exe, sizeof exe, ".");
    char d1[600], d2[600];
    low_bfmt(d1, sizeof d1, "{}/../std", proven_arg_cstr(exe));        // 설치 레이아웃 <install>/{bin,std}
    low_bfmt(d2, sizeof d2, "{}/../../lib", proven_arg_cstr(exe));     // 개발 트리 impl/build → lowent_lang/lib
    std_scan_dir(d1, true);
    std_scan_dir(d2, true);
    // ★ 사용자 스코프 (RFC-0033 D4) — 관리자 아니어도 설치·해소가 된다. 전역(std)이 먼저
    //   훑리므로 사용자 lib 은 예약 이름을 **가릴 수 없다**(std_find 는 첫 항목이 이긴다).
    const char *home = getenv("HOME");
    if (home) {
        char du[600];
        low_bfmt(du, sizeof du, "{}/.lowent/lib", proven_arg_cstr(home));
        std_scan_dir(du, false);
    }
}

static const std_mod_t *std_find_ent(const char *name, bool tool_only) {
    for (int i = 0; i < g_nstd; i++)
        if (strcmp(g_std[i].name, name) == 0 && (g_std[i].tool || !tool_only)) return &g_std[i];
    return NULL;
}

// ★★ RFC-0160 §6 설치 1 (2026-11-27 · W-20261127-0025) — **`use` 하나를 어디서 찾는가를 한 자리에서 정한다.** 빌드와 설치가 같은 판정을 쓴다 —
//   설치가 따로 걸으면 «작성자의 빌드는 찾는데 설치본은 못 찾는» 두 번째 규칙이 생긴다(그것이 RFC-0160 §2 의 누락이었다).
//   decl = 그 `use` 를 적은 파일 · path = `from "…"` 의 글자(생략이면 "") · pkg = 단위의 매니페스트(없으면 NULL).
//   from-생략은 3계층(예약 std → 매니페스트 → 형제 파일, RFC-0011 §6.3), 경로는 **그것을 적은 파일 기준**이다.
//   USE_MANIFEST 의 URL 은 out 을 비워 두고 부른 쪽이 받는다(받기 · 핀 · 정책은 빌드의 일이다).
//   tool_only = 도구와 함께 온 표준 모듈만 예약으로 본다(설치의 계획 — `~/.lowent/lib` 의 다른 설치본은 소비자의 기계에 없을 수 있다).
typedef enum { USE_STD, USE_MANIFEST, USE_SIBLING, USE_PATH, USE_NONE, USE_ERR } use_kind_t;
static bool is_url(const char *s);
static use_kind_t use_classify(const char *argv0, const char *decl, const char *name, const char *path, const low_pkg_t *pkg,
                               char out[512], const low_pkg_dep_t **mdep_out, const std_mod_t **std_out, bool tool_only) {
    const char *slash = strrchr(decl, '/');
    out[0] = 0; *mdep_out = NULL; *std_out = NULL;
    if (path[0]) {
        if (path[0] != '/' && slash) low_bfmt(out, 512, "{}{}", low_sv(decl, (int)(slash - decl + 1)), proven_arg_cstr(path));
        else low_bfmt(out, 512, "{}", proven_arg_cstr(path));
        return USE_PATH;
    }
    std_scan(argv0);
    const std_mod_t *se = std_find_ent(name, tool_only);   // tool_only = 설치의 계획: 사용자 스코프(다른 설치본)는 소비자에게 없을 수 있다
    char sib[600];
    if (slash) low_bfmt(sib, sizeof sib, "{}{}.low", low_sv(decl, (int)(slash - decl + 1)), proven_arg_cstr(name));
    else        low_bfmt(sib, sizeof sib, "{}.low", proven_arg_cstr(name));
    bool sib_ok = low_file_readable(sib);   // ★ W-20261113-1122 — proven 의 파일 읽기
    const low_pkg_dep_t *mdep = pkg ? low_pkg_dep_find(pkg, name) : NULL;
    if (se) {
        // ★★★ **자기 자신은 가림이 아니다** (2026-07-26).
        //   std 모듈이 **다른 std 모듈**을 부르면(예: `growvec` 이 `gvec` 을),
        //   그 "형제 파일" 은 곧 **std 파일 자신**이다. 그것을 가림으로 읽어
        //   E-NAME-RESERVED 를 내면 **표준 라이브러리끼리 서로 못 부른다** —
        //   *네 프로그램이 틀렸다* 고 말하지만 틀린 것은 도구다(교훈 5).
        //   ⇒ 실경로가 같으면 조용히 통과시킨다. 다르면 규칙은 그대로 문다.
        if (sib_ok) {
            char r1[PATH_MAX], r2[PATH_MAX];
            if (realpath(sib, r1) && realpath(se->path, r2) && strcmp(r1, r2) == 0)
                sib_ok = false;
        }
        if (mdep || sib_ok) {
            low_fpf(low_stderr(), "E-NAME-RESERVED: `use {} .` — this is a RESERVED (standard) "
                    "module name, and {} also provides it. A local file must not shadow a "
                    "standard module: rename it, or import it explicitly with "
                    "`use {} from \"<path>\" .` so the choice is written down (RFC-0011 §6.3)\n",
                    proven_arg_cstr(name), proven_arg_cstr(mdep ? "the manifest" : "a sibling file"), proven_arg_cstr(name));
            return USE_ERR;
        }
        low_bfmt(out, 512, "{}", proven_arg_cstr(se->path));
        *std_out = se;
        return USE_STD;
    }
    if (mdep) {
        *mdep_out = mdep;
        if (is_url(mdep->source)) return USE_MANIFEST;
        if (mdep->source[0] == '/') low_bfmt(out, 512, "{}", proven_arg_cstr(mdep->source));
        else low_bfmt(out, 512, "{}/{}", proven_arg_cstr(pkg->dir), proven_arg_cstr(mdep->source));
        return USE_MANIFEST;
    }
    if (sib_ok) { low_bfmt(out, 512, "{}", proven_arg_cstr(sib)); return USE_SIBLING; }
    return USE_NONE;
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★ **서브커맨드 — 한 바이너리** (RFC-0033 D6). `lowentc check f.low` = `--check f.low`.
//   빌드 도구를 따로 만들지 않는다: 컴파일러가 이미 아는 것(의존·해시·링크 플래그)을
//   두 번째 도구에 다시 가르치면 그것이 곧 갈라지는 두 번째 표현이다(교훈 7).
static const char *sub_flag(const char *w) {
    if (strcmp(w, "check") == 0) return "--check";
    if (strcmp(w, "test") == 0)  return "--test";
    if (strcmp(w, "doc") == 0)   return "--doc";
    if (strcmp(w, "fmt") == 0)   return "--fmt";
    if (strcmp(w, "ir") == 0)    return "--ir";
    if (strcmp(w, "lock") == 0)  return "--lock-write";
    return NULL;
}

static bool file_exists(const char *p) { return low_file_readable(p); }   // ★ W-20261113-1122 — proven 의 파일 읽기

// ★★★★★ RFC-0120 §5.2-10 — **누가 흡수해도 되는지는 매니페스트가 정한다.**
//   소스 파일이 있는 자리에서 위로 걸어 `pkg.low` 를 찾고, `build absorb <모듈> .` 을 읽어
//   검사기에 넘긴다. 못 찾으면 **아무도 못 한다**(기본값이 허락 없음이다).
static void feed_absorb_allow(const char *src)
{
    char dir[600] = ".";
    if (src) {
        low_bfmt(dir, sizeof dir, "{}", proven_arg_cstr(src));
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0; else low_bfmt(dir, sizeof dir, ".");
    }
    low_pkg_t pk = { 0 };
    const char *allow[16]; int n = 0;
    if (low_pkg_find(dir, &pk)) {
        proven_allocator_t heap2 = lw_heap();
        char perr[512];
        if (low_pkg_load(heap2, &pk, perr))
            for (int i = 0; i < pk.nabsorb && n < 16; i++) allow[n++] = pk.absorb[i];
    }
    low_check_set_absorb_allow(allow, n);
}

// 엔트리를 정한다: 명시 인자 > 매니페스트 `build entry` > 관례(src/main.low → main.low, RFC-0033 D9).
static bool resolve_entry(const char *arg, low_pkg_t *pkg, char out[600], char err[256]) {
    if (arg) { low_bfmt(out, 600, "{}", proven_arg_cstr(arg)); return true; }
    if (low_pkg_find(".", pkg)) {
        proven_allocator_t heap = lw_heap();
        char perr[512];
        if (!low_pkg_load(heap, pkg, perr)) { low_bfmt(err, 256, "{}", proven_arg_cstr(perr)); return false; }
        if (pkg->entry[0]) {
            low_bfmt(out, 600, "{}/{}", proven_arg_cstr(pkg->dir), proven_arg_cstr(pkg->entry));
            if (file_exists(out)) return true;
            low_bfmt(err, 256, "manifest names entry \"{}\" but {} does not exist", proven_arg_cstr(pkg->entry), proven_arg_cstr(out));
            return false;
        }
        char c1[600]; low_bfmt(c1, sizeof c1, "{}/src/main.low", proven_arg_cstr(pkg->dir));
        if (file_exists(c1)) { low_bfmt(out, 600, "{}", proven_arg_cstr(c1)); return true; }
        low_bfmt(c1, sizeof c1, "{}/main.low", proven_arg_cstr(pkg->dir));
        if (file_exists(c1)) { low_bfmt(out, 600, "{}", proven_arg_cstr(c1)); return true; }
        low_bfmt(err, 256, "no entry: give a file, or add `build entry \"<file>\" .` to {}, or use the src/main.low convention", proven_arg_cstr(pkg->path));
        return false;
    }
    if (file_exists("src/main.low")) { low_bfmt(out, 600, "src/main.low"); return true; }
    if (file_exists("main.low")) { low_bfmt(out, 600, "main.low"); return true; }
    low_bfmt(err, 256, "no entry: give a .low file, or run inside a project (pkg.low / src/main.low)");
    return false;
}

// `lowentc build [entry.low]` — C 방출 → cc → 실행 파일. 도구가 이미 아는 것만 잇는다:
//   emit-c(코드) · emit-ld(링크 플래그, 손으로 -lm 을 37곳에 적던 그 교훈) · 매니페스트(이름).
static int cmd_build(int nargs, char **args) {
    // ★ 크로스빌드 손잡이(RFC-0031)는 **컴파일러에게 그대로 넘긴다** — 도구가 두 번째로
    //   해석하면 그것이 곧 갈라지는 두 번째 표현이다. build 는 잇기만 한다.
    const char *arg = NULL;
    char pass[1024] = { 0 };
    bool pad = false;   // ★ RFC-0150 §8-45 ⓑ (소유자 2026-11-19) — `--pad-branches`: cc 에 분기 경계 완화를 준다(켜야 켜진다)
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--pad-branches") == 0) { pad = true; continue; }
        if ((strcmp(args[i], "--target") == 0 || strcmp(args[i], "--config") == 0 || strcmp(args[i], "--limb-bits") == 0) && i + 1 < nargs) {
            size_t n = strlen(pass);
            low_bfmt(pass + n, sizeof pass - n, " {} {}", proven_arg_cstr(args[i]), proven_arg_cstr(args[i + 1]));
            i++;
        } else if (strcmp(args[i], "--profile") == 0 && i + 1 < nargs) {
            // ★ profile 은 **소스가 선언한다**(`build profile <이름> .`) — CLI 플래그가 아니다.
            //   여기서 조용히 삼키면 "지정했는데 안 먹었다" 가 되고, 몰래 지어내 넘기면 컴파일러가
            //   모르는 낱말을 받는다. ⇒ 어느 쪽도 아니라고 **말한다**.
            low_fpf(low_stderr(), "lowentc build: `--profile` is not a compiler flag — the PROFILE is declared "
                            "in the source (`build profile {} .`) or in pkg.low, so that what you build "
                            "is written down, not passed on a command line (RFC-0031)\n", proven_arg_cstr(args[i + 1]));
            return 2;
        } else if (strncmp(args[i], "--", 2) == 0) {
            size_t n = strlen(pass);
            low_bfmt(pass + n, sizeof pass - n, " {}", proven_arg_cstr(args[i]));
        } else if (!arg) arg = args[i];
    }
    low_pkg_t pkg = { 0 };
    char entry[600], err[256];
    if (!resolve_entry(arg, &pkg, entry, err)) { low_fpf(low_stderr(), "lowentc build: {}\n", proven_arg_cstr(err)); return 2; }
    // 매니페스트의 target 은 CLI 가 없을 때만 쓴다(설정 우선순위 그대로).
    // (profile 은 소스 선언이라 여기서 넘기지 않는다 — 위 참조.)
    if (pkg.found && !strstr(pass, "--target") && pkg.target[0]) {
        size_t n = strlen(pass);
        low_bfmt(pass + n, sizeof pass - n, " --target {}", proven_arg_cstr(pkg.target));
    }
    // ★ RFC-0152 §8-12 — 조각 폭도 같은 차례다: 명령줄이 있으면 명령줄, 없으면 최상위 매니페스트.
    if (pkg.found && !strstr(pass, "--limb-bits") && pkg.limb_bits[0]) {
        size_t n = strlen(pass);
        low_bfmt(pass + n, sizeof pass - n, " --limb-bits {}", proven_arg_cstr(pkg.limb_bits));
    }
    // ★ RFC-0015 §6.2 — 번역 때 도는 `fn` 의 걸음 예산도 같은 차례다.
    if (pkg.found && !strstr(pass, "--comptime-steps") && pkg.comptime_steps[0]) {
        size_t n = strlen(pass);
        low_bfmt(pass + n, sizeof pass - n, " --comptime-steps {}", proven_arg_cstr(pkg.comptime_steps));
    }
    char self[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", self, sizeof self - 1);
    if (r <= 0) low_bfmt(self, sizeof self, "lowentc");
    const char *name = pkg.found && pkg.name[0] ? pkg.name : NULL;
    char nb[128];
    if (!name) {
        const char *sl = strrchr(entry, '/');
        low_bfmt(nb, sizeof nb, "{}", proven_arg_cstr(sl ? sl + 1 : entry));
        char *dot = strrchr(nb, '.');
        if (dot) *dot = 0;
        name = nb;
    }
    char outdir[600];
    if (pkg.found) { low_bfmt(outdir, sizeof outdir, "{}/out", proven_arg_cstr(pkg.dir)); mkdir(outdir, 0755); }
    else low_bfmt(outdir, sizeof outdir, ".");
    char cfile[736], bin[736], cmd[4096], ld[512] = { 0 };
    // ★★★ **거절할 프로그램을 `build` 가 짓고 있었다** (X-0069, 2026-09-26).
    //   `--run`·`--test` 는 결함 노트 #86 에서 `--check` 와 같은 검사를 먼저 돌게 됐는데, `build` 는
    //   `--emit-c` 만 불러서 `return true .`(u8 자리) 같은 프로그램도 실행 파일이 되어 돌았다(실측).
    //   ⇒ 짓기 전에 **같은 손잡이로** `--check` 를 부르고, 거절하면 그 진단을 보이고 짓지 않는다.
    //   ☞ `--emit-c` 자체는 그대로 둔다 — 오라클이 거절 픽스처의 실행을 재는 데 쓴다.
    low_bfmt(cmd, sizeof cmd, "\"{}\"{} --check \"{}\" 2>&1", proven_arg_cstr(self), proven_arg_cstr(pass), proven_arg_cstr(entry));
    FILE *cp = low_popen(cmd, "r");
    if (!cp) { low_fpf(low_stderr(), "lowentc build: could not run the checks for {}\n", proven_arg_cstr(entry)); return 1; }
    char *clog = NULL; size_t clen = 0, ccap = 0;
    for (char chunk[1024]; ; ) {
        size_t k = fread(chunk, 1, sizeof chunk, cp);
        if (!k) break;
        if (clen + k + 1 > ccap) {
            size_t occ_ = ccap; ccap = (clen + k + 1) * 2;
            char *g = (char *)low_realloc(clog, occ_, ccap);   // ★ W-20261112-0207 — proven 힙(옛 크기를 넘긴다)
            if (!g) { low_free(clog); pclose(cp); low_fpf(low_stderr(), "lowentc build: out of memory\n"); return 1; }
            clog = g;
        }
        memcpy(clog + clen, chunk, k); clen += k;
    }
    int crc = pclose(cp);
    if (crc != 0) {
        if (clog) { clog[clen] = 0; low_puts(low_stdout(), clog); }
        low_free(clog);
        low_pf("   ^ `build` REFUSED this unit: it does not pass the same checks as `--check`. "
               "A program the language rejects must not be built — that is the whole of the promise.\n");
        return 2;
    }
    low_free(clog);
    low_bfmt(cfile, sizeof cfile, "{}/.{}.c", proven_arg_cstr(outdir), proven_arg_cstr(name));
    low_bfmt(bin, sizeof bin, "{}/{}", proven_arg_cstr(outdir), proven_arg_cstr(name));
    low_bfmt(cmd, sizeof cmd, "\"{}\"{} --emit-c \"{}\" > \"{}\"", proven_arg_cstr(self), proven_arg_cstr(pass), proven_arg_cstr(entry), proven_arg_cstr(cfile));
    if (low_system(cmd) != 0) { low_fpf(low_stderr(), "lowentc build: emit failed for {}\n", proven_arg_cstr(entry)); return 1; }
    low_bfmt(cmd, sizeof cmd, "\"{}\"{} --emit-ld \"{}\"", proven_arg_cstr(self), proven_arg_cstr(pass), proven_arg_cstr(entry));
    FILE *lp = low_popen(cmd, "r");
    if (lp) { if (!fgets(ld, sizeof ld, lp)) ld[0] = 0; pclose(lp); }
    char *nl = strchr(ld, '\n'); if (nl) *nl = 0;
    // ★★★ **증분은 내용주소다** (RFC-0031 · RFC-0012). 타임스탬프가 아니라 **방출된 C 의
    //   해시**(+링크 플래그)가 열쇠다: 소스가 바뀌어도 C 가 같으면(주석·순서만 달라졌으면)
    //   같은 산물이고, 시계가 거꾸로 가도 틀리지 않는다. make 의 mtime 이 못 하는 두 가지다.
    proven_byte_t *cb = NULL; proven_size_t cn = 0;
    char key[65] = { 0 };
    if (read_file(cfile, &cb, &cn)) {
        // 링크 플래그도 정체의 일부다 — 같은 C 를 다른 라이브러리로 링크하면 다른 산물이다.
        proven_byte_t *mix = (proven_byte_t *)low_alloc(cn + sizeof ld + 1);
        if (mix) {
            memcpy(mix, cb, cn);
            memcpy(mix + cn, ld, sizeof ld);
            mix[cn + sizeof ld] = pad ? 'P' : 'p';   // ★ `--pad-branches` 도 산물의 정체다 — 같은 C 를 다른 옵션으로 지으면 다른 산물이다
            hash_hex(mix, cn + sizeof ld + 1, key);
            low_free(mix);
        }
        low_free(cb);
    }
    const char *home = getenv("HOME");
    char cache[736] = { 0 };
    if (key[0] && home) {
        char base[600];
        low_bfmt(base, sizeof base, "{}/.lowent", proven_arg_cstr(home)); mkdir(base, 0755);
        low_bfmt(base, sizeof base, "{}/.lowent/cache", proven_arg_cstr(home)); mkdir(base, 0755);
        low_bfmt(base, sizeof base, "{}/.lowent/cache/build", proven_arg_cstr(home)); mkdir(base, 0755);
        low_bfmt(cache, sizeof cache, "{}/.lowent/cache/build/{}", proven_arg_cstr(home), proven_arg_cstr(key));
        if (file_exists(cache)) {
            low_bfmt(cmd, sizeof cmd, "cp \"{}\" \"{}\" && chmod +x \"{}\"", proven_arg_cstr(cache), proven_arg_cstr(bin), proven_arg_cstr(bin));
            if (low_system(cmd) == 0) {
                remove(cfile);
                low_pf("built {} (cache hit {:.12}…)\n", proven_arg_cstr(bin), proven_arg_cstr(key));
                return 0;
            }
        }
    }
    // ★★ RFC-0150 §8-45 ⓑ — `--pad-branches`: Skylake 계열 Intel(2015–2020)의 마이크로코드는 32 바이트 경계에 걸친 분기를 해독 캐시에
    //   두지 않는다(JCC 정오표). 뜨거운 고리의 분기가 거기 걸리면 같은 코드가 20–35 % 느리다(RFC-0150 §4.14). 어셈블러가 분기를 비켜 놓게 한다 —
    //   코드는 3–7 % 커지고, 그 결함이 없는 CPU 에서의 값은 아직 재지 않아서 **켜야 켜진다**. cc 가 받지 않으면 말없이 넘어가지 않고 거절한다.
    const char *padf = "";
    if (pad) {
        static const char *const cand[] = { "-Wa,-mbranches-within-32B-boundaries", "-mbranches-within-32B-boundaries" };   // gcc(as) · clang
        for (size_t q = 0; q < sizeof cand / sizeof cand[0] && !padf[0]; q++) {
            char probe[256];
            low_bfmt(probe, sizeof probe, "printf 'int main(void){{return 0;}}\\n' | cc {} -Werror -x c - -o /dev/null >/dev/null 2>&1", proven_arg_cstr(cand[q]));
            if (low_system(probe) == 0) padf = cand[q];
        }
        if (!padf[0]) {
            low_fpf(low_stderr(), "lowentc build: `--pad-branches` — this C compiler takes neither `-Wa,-mbranches-within-32B-boundaries` (gcc) "
                                  "nor `-mbranches-within-32B-boundaries` (clang). The padding exists only for x86 (RFC-0150 §8-45); build without it\n");
            remove(cfile);
            return 2;
        }
    }
    low_bfmt(cmd, sizeof cmd, "cc -O2 -w -ffp-contract=off {} \"{}\" -o \"{}\" {} -lm", proven_arg_cstr(padf), proven_arg_cstr(cfile), proven_arg_cstr(bin), proven_arg_cstr(ld));   // 정본 §6.2.4 (2a) — 생성 C 머리의 지시와 같은 뜻
    if (low_system(cmd) != 0) { low_fpf(low_stderr(), "lowentc build: cc failed ({})\n", proven_arg_cstr(cfile)); return 1; }
    remove(cfile);
    if (cache[0]) {
        low_bfmt(cmd, sizeof cmd, "cp \"{}\" \"{}\"", proven_arg_cstr(bin), proven_arg_cstr(cache));
        (void)low_system(cmd);
    }
    low_pf("built {}\n", proven_arg_cstr(bin));
    return 0;
}

// ── **설정** (RFC-0033 D3 · 2D) — 우선순위: CLI > 프로젝트(./lowpm.local) > 사용자(~/.lowent/config)
//    > 전역(<install>/config). 비밀·미러는 **소스 밖**이다(RFC-0032 D5) — 소스는 무엇(이름·해시)만
//    말하고, 어디서·어떻게(미러·토큰)는 기계의 설정이 말한다. 그래서 소스는 공유해도 안전하다.
typedef struct {
    char mirror[8][256]; int nmirror;   // content-addressed 미러: <base>/<hash>.low
    char policy[24];                    // any | local-only | official-only
} low_cfg_t;
static low_cfg_t g_cfg;
static void cfg_read(const char *p) {
    proven_byte_t *fb_ = NULL; proven_size_t fn_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(p, 0, &fb_, &fn_, NULL) != 0) return;
    char ln[512]; low_lines_t L_ = { fb_, fn_, 0 };
    while (low_lines_next(&L_, ln, sizeof ln)) {
        char k[32], v[400];
        if (ln[0] == '#' || ln[0] == '\n') continue;
        if (sscanf(ln, "%31s %399s", k, v) != 2) continue;
        if (strcmp(k, "mirror") == 0 && g_cfg.nmirror < 8) low_bfmt(g_cfg.mirror[g_cfg.nmirror++], 256, "{}", proven_arg_cstr(v));
        else if (strcmp(k, "policy") == 0) low_bfmt(g_cfg.policy, sizeof g_cfg.policy, "{}", proven_arg_cstr(v));
    }
    low_free(fb_);
}
static void cfg_load(void) {
    // 낮은 우선순위부터 읽는다 — 나중 파일이 policy 를 덮는다(mirror 는 앞에서부터 누적·시도 순).
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r > 0) {
        char *sl = strrchr(exe, '/');
        if (sl) { *sl = 0; char p[600]; low_bfmt(p, sizeof p, "{}/../config", proven_arg_cstr(exe)); cfg_read(p); }
    }
    const char *home = getenv("HOME");
    if (home) { char p[600]; low_bfmt(p, sizeof p, "{}/.lowent/config", proven_arg_cstr(home)); cfg_read(p); }
    cfg_read("./lowpm.local");
    if (!g_cfg.policy[0]) low_bfmt(g_cfg.policy, sizeof g_cfg.policy, "any");
}

// ── **서명 = 진본** (RFC-0032 D7 · 2C ②층) — 해시(③ 무결)와 **다른 질문**이다:
//    해시는 "바이트가 그대로인가", 서명은 "**그 발행자가 낸 것**인가"를 답한다.
//    프리미티브는 ed25519, 실행은 openssl(시스템 도구 폴백 — cc·curl 과 같은 패턴). 없으면 없다고 말한다.
static bool have_openssl(void) { return low_system("openssl version >/dev/null 2>&1") == 0; }
static bool sig_verify_with(const char *pub, const char *file, const char *sig) {
    char cmd[2048];
    low_bfmt(cmd, sizeof cmd, "openssl pkeyutl -verify -pubin -inkey \"{}\" -rawin -in \"{}\" -sigfile \"{}\" >/dev/null 2>&1",
             proven_arg_cstr(pub), proven_arg_cstr(file), proven_arg_cstr(sig));
    return low_system(cmd) == 0;
}
// 신뢰 키(공식 루트) = **폴더의 공개키 파일들** (RFC-0033 D7): ~/.lowent/keys/official/*.pub + <install>/keys/official/*.pub.
// 어느 키가 검증했는지 keyname 에 담는다. 못 하면 false.
static bool sig_verify_trusted(const char *file, const char *sig, char keyname[128]) {
    char dirs[2][600]; int nd = 0;
    const char *home = getenv("HOME");
    if (home) low_bfmt(dirs[nd++], 600, "{}/.lowent/keys/official", proven_arg_cstr(home));
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r > 0) { char *sl = strrchr(exe, '/'); if (sl) { *sl = 0; low_bfmt(dirs[nd++], 600, "{}/../keys/official", proven_arg_cstr(exe)); } }
    for (int i = 0; i < nd; i++) {
        low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기
        if (!low_dir_open(&d, dirs[i])) continue;
        char dn_[256];
        while (low_dir_next(&d, dn_, sizeof dn_)) {
            size_t ln = strlen(dn_);
            if (ln < 5 || strcmp(dn_ + ln - 4, ".pub") != 0) continue;
            char pp[736]; low_bfmt(pp, sizeof pp, "{}/{}", proven_arg_cstr(dirs[i]), proven_arg_cstr(dn_));
            if (sig_verify_with(pp, file, sig)) {
                low_bfmt(keyname, 128, "{}", low_sv(dn_, (int)(ln - 4)));
                low_dir_close(&d);
                return true;
            }
        }
        low_dir_close(&d);
    }
    return false;
}

// `lowentc key new <name>` / `key list` — 키는 **폴더의 파일**이다(RFC-0033 D7): 비밀키는
//   ~/.lowent/keys/private/<n>.pem(0600), 공개키는 ~/.lowent/keys/official/<n>.pub — 제 키는 제
//   신뢰 뿌리에 들어간다(남의 키를 신뢰하는 것은 그 .pub 파일을 그 폴더에 **직접 넣는** 행위다:
//   신뢰가 곧 눈에 보이는 파일이라, 무엇을 믿고 있는지 ls 가 말해 준다).
static int cmd_key(int n, char **a) {
    const char *home = getenv("HOME");
    if (!home) { low_fpf(low_stderr(), "lowentc key: no HOME\n"); return 2; }
    char kd[600], pd[600], od[600];
    low_bfmt(kd, sizeof kd, "{}/.lowent", proven_arg_cstr(home)); mkdir(kd, 0755);
    low_bfmt(kd, sizeof kd, "{}/.lowent/keys", proven_arg_cstr(home)); mkdir(kd, 0755);
    low_bfmt(pd, sizeof pd, "{}/private", proven_arg_cstr(kd)); mkdir(pd, 0700);
    low_bfmt(od, sizeof od, "{}/official", proven_arg_cstr(kd)); mkdir(od, 0755);
    if (n >= 2 && strcmp(a[0], "new") == 0) {
        if (!have_openssl()) { low_fpf(low_stderr(), "lowentc key: openssl not found — the signature layer needs it (same fallback pattern as cc/curl)\n"); return 1; }
        char priv[736], pub[736], cmd[2048];
        low_bfmt(priv, sizeof priv, "{}/{}.pem", proven_arg_cstr(pd), proven_arg_cstr(a[1]));
        low_bfmt(pub, sizeof pub, "{}/{}.pub", proven_arg_cstr(od), proven_arg_cstr(a[1]));
        if (file_exists(priv)) { low_fpf(low_stderr(), "lowentc key: {} already exists — a silently replaced key would orphan every signature it made\n", proven_arg_cstr(priv)); return 1; }
        low_bfmt(cmd, sizeof cmd, "openssl genpkey -algorithm ed25519 -out \"{}\" >/dev/null 2>&1 && chmod 600 \"{}\" && openssl pkey -in \"{}\" -pubout -out \"{}\" >/dev/null 2>&1", proven_arg_cstr(priv), proven_arg_cstr(priv), proven_arg_cstr(priv), proven_arg_cstr(pub));
        if (low_system(cmd) != 0) { low_fpf(low_stderr(), "lowentc key: openssl keygen failed\n"); return 1; }
        low_pf("key {}:\n  private  {}  (0600 — never leaves this machine)\n  public   {}  (your own trust root; give THIS file to people who should trust your signatures)\n", proven_arg_cstr(a[1]), proven_arg_cstr(priv), proven_arg_cstr(pub));
        return 0;
    }
    if (n >= 1 && strcmp(a[0], "list") == 0) {
        for (int which = 0; which < 2; which++) {
            const char *dd = which ? pd : od;
            low_pf("{}:\n", proven_arg_cstr(which ? "private (yours)" : "official (trusted roots)"));
            low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기
            if (low_dir_open(&d, dd)) { char dn_[256]; int c = 0;
                while (low_dir_next(&d, dn_, sizeof dn_)) if (dn_[0] != '.') { low_pf("  {}\n", proven_arg_cstr(dn_)); c++; }
                low_dir_close(&d);
                if (!c) low_pf("  (none)\n");
            } else low_pf("  (none)\n");
        }
        return 0;
    }
    low_fpf(low_stderr(), "usage: lowentc key new <name> | key list\n");
    return 2;
}

// `lowentc sign <file> [--key <name>]` — 분리 서명 `<file>.sig` (ed25519, 바이트 전체).
static int cmd_sign(int n, char **a) {
    const char *file = NULL, *key = "default";
    for (int i = 0; i < n; i++) {
        if (strcmp(a[i], "--key") == 0 && i + 1 < n) key = a[++i];
        else if (!file) file = a[i];
    }
    if (!file) { low_fpf(low_stderr(), "usage: lowentc sign <file> [--key <name>]\n"); return 2; }
    const char *home = getenv("HOME");
    if (!home) { low_fpf(low_stderr(), "lowentc sign: no HOME\n"); return 2; }
    if (!have_openssl()) { low_fpf(low_stderr(), "lowentc sign: openssl not found\n"); return 1; }
    char priv[736], sig[736], cmd[3072];
    low_bfmt(priv, sizeof priv, "{}/.lowent/keys/private/{}.pem", proven_arg_cstr(home), proven_arg_cstr(key));
    if (!file_exists(priv)) { low_fpf(low_stderr(), "lowentc sign: no key {} — make one: lowentc key new {}\n", proven_arg_cstr(priv), proven_arg_cstr(key)); return 1; }
    low_bfmt(sig, sizeof sig, "{}.sig", proven_arg_cstr(file));
    low_bfmt(cmd, sizeof cmd, "openssl pkeyutl -sign -inkey \"{}\" -rawin -in \"{}\" -out \"{}\" 2>/dev/null", proven_arg_cstr(priv), proven_arg_cstr(file), proven_arg_cstr(sig));
    if (low_system(cmd) != 0) { low_fpf(low_stderr(), "lowentc sign: signing failed (readable file? valid key?)\n"); return 1; }
    low_pf("signed {} → {} (key {})\n", proven_arg_cstr(file), proven_arg_cstr(sig), proven_arg_cstr(key));
    return 0;
}

// `lowentc verify <file>` — 4층을 **분리해서** 답한다(RFC-0032 D7 · 2C). 섞으면 아무것도 답이 아니다.
static int cmd_verify(int n, char **a) {
    if (n < 1) { low_fpf(low_stderr(), "usage: lowentc verify <file>\n"); return 2; }
    const char *file = a[0];
    proven_byte_t *b = NULL; proven_size_t ln = 0;
    if (!read_file(file, &b, &ln)) { low_fpf(low_stderr(), "lowentc verify: cannot read {}\n", proven_arg_cstr(file)); return 1; }
    char hex[65];
    hash_hex(b, ln, hex);
    low_free(b);
    int rc = 0;
    low_pf("verify {}\n", proven_arg_cstr(file));
    low_pf("  [3 integrity]     BLAKE3 {}\n", proven_arg_cstr(hex));
    // 락/핀과 대조 — 이 내용을 무엇이 알고 있는가
    low_pkg_t pkg = { 0 };
    bool pinned = false;
    if (low_pkg_find(".", &pkg)) {
        proven_allocator_t heap = lw_heap();
        char perr[512];
        if (low_pkg_load(heap, &pkg, perr)) {
            for (int i = 0; i < pkg.ndeps; i++)
                if (pkg.deps[i].hash[0] && strcmp(pkg.deps[i].hash, hex) == 0) {
                    low_pf("                    = manifest pin `{}` ({})\n", proven_arg_cstr(pkg.deps[i].name), proven_arg_cstr(pkg.path));
                    pinned = true;
                }
            char lp[700]; low_bfmt(lp, sizeof lp, "{}/pkg.lock", proven_arg_cstr(pkg.dir));
            proven_byte_t *lb_ = NULL; proven_size_t ln_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
            if (low_read_file(lp, 0, &lb_, &ln_, NULL) == 0) {
                char l2[256], nm[64], hx[80]; low_lines_t L_ = { lb_, ln_, 0 };
                while (low_lines_next(&L_, l2, sizeof l2))
                    if (l2[0] != '#' && sscanf(l2, "%63s %79s", nm, hx) == 2 && strcmp(hx, hex) == 0) {
                        low_pf("                    = pkg.lock entry `{}`\n", proven_arg_cstr(nm));
                        pinned = true;
                    }
                low_free(lb_);
            }
        }
    }
    if (!pinned) low_pf("                    (no manifest pin / lock entry matches this content)\n");
    // ② 진본 — 분리 서명
    char sig[736];
    low_bfmt(sig, sizeof sig, "{}.sig", proven_arg_cstr(file));
    if (file_exists(sig)) {
        if (!have_openssl()) { low_pf("  [2 authenticity]  {} exists but openssl is missing — CANNOT CHECK (that is an answer, not a pass)\n", proven_arg_cstr(sig)); rc = 1; }
        else {
            char kn[128];
            if (sig_verify_trusted(file, sig, kn))
                low_pf("  [2 authenticity]  OFFICIAL — signature verifies against trusted key `{}` (keys/official)\n", proven_arg_cstr(kn));
            else { low_pf("  [2 authenticity]  FAIL — a signature exists but NO trusted key verifies it. Either you do not trust the publisher yet (drop their .pub into keys/official) or the file is not what they signed\n"); rc = 1; }
        }
    } else low_pf("  [2 authenticity]  unsigned — LOCAL (development) grade. Fine for your own tree; an OFFICIAL source would be refused without a signature\n");
    low_pf("  [1 transport]     TLS is the fetcher's layer (curl) — it says who the SERVER is, never what the BYTES are\n");
    low_pf("  [4 access]        auth (tokens/mTLS) lives in tool config, outside the source — it grants ACCESS, not integrity\n");
    low_pf("  note: a hash pin fixes CONTENT, not IDENTITY — the first pin (TOFU) and the decision to trust a key remain HUMAN acts\n");
    return rc;
}

// ── **페처** (RFC-0032 D4 · RFC-0033 D5) — 내려받되, **내용이 신뢰의 전부다.** ──
//
// ★ URL 의존은 **핀 없이는 안 내려받는다**(E-DEP-UNPINNED-URL): 핀 없는 다운로드는
//   "오늘 서버가 준 것"을 믿는 것이고, 그것이 바로 공급망 사고의 문장이다.
//   핀이 있으면 미러가 어디든 상관없다 — 해시가 같으면 같은 패키지다(content-addressing).
// ★ 캐시는 **내용 주소**다: `~/.lowent/cache/<hash>.low`. 같은 바이트는 한 번만 산다.
static bool is_url(const char *s) {
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0 ||
           strncmp(s, "file://", 7) == 0;
}
// ★ RFC-0160 §6 URL 추가 (2026-11-27) — 주소는 다운로드 도구의 **인자 하나**로 넘긴다. 전엔 셸 명령 문자열 안의 큰따옴표에 넣었다 —
//   `$` · 백틱 · `"` 가 든 주소는 셸이 먼저 읽었다. 주소가 매니페스트에서만 오던 때에도 그랬고, `add <URL>` 은 그것을 명령 줄에서 받는다.
#include <spawn.h>
extern char **environ;
static int run_argv_quiet(char *const argv[]) {
    low_flush_std();
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) return -1;
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    int st;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static bool fetch_url(const char *url, const char *to) {
    char *c1[] = { "curl", "-fsSL", "-o", (char *)to, "--", (char *)url, NULL };
    if (run_argv_quiet(c1) == 0) return true;
    char *c2[] = { "wget", "-qO", (char *)to, "--", (char *)url, NULL };
    return run_argv_quiet(c2) == 0;
}
// 핀된 URL 을 캐시에서 얻거나(없으면) 받아 검증해 넣는다. 성공 시 out 에 캐시 경로.
static bool cache_fetch(const char *name, const char *url, const char *pin, char out[600]) {
    const char *home = getenv("HOME");
    if (!home) { low_fpf(low_stderr(), "E-PKG-FETCH: no HOME — nowhere to keep the content cache\n"); return false; }
    char base[600], cdir[600];
    low_bfmt(base, sizeof base, "{}/.lowent", proven_arg_cstr(home)); mkdir(base, 0755);
    low_bfmt(cdir, sizeof cdir, "{}/.lowent/cache", proven_arg_cstr(home)); mkdir(cdir, 0755);
    low_bfmt(out, 600, "{}/{}.low", proven_arg_cstr(cdir), proven_arg_cstr(pin));
    if (file_exists(out)) return true;   // 내용 주소 — 이름이 곧 검증된 정체다
    char tmp[700];
    low_bfmt(tmp, sizeof tmp, "{}.fetch.{}", proven_arg_cstr(out), PROVEN_ARG((int)((int)getpid())));
    // ★ 미러 먼저 (RFC-0033 D5) — 미러는 **내용 주소 저장소**다: <base>/<hash>.low.
    //   해시는 어차피 아래에서 대조하므로 미러는 **신뢰가 필요 없다**(trustless).
    bool got = false;
    for (int m = 0; m < g_cfg.nmirror && !got; m++) {
        char mu[900];
        low_bfmt(mu, sizeof mu, "{}/{}.low", proven_arg_cstr(g_cfg.mirror[m]), proven_arg_cstr(pin));
        got = fetch_url(mu, tmp);
    }
    if (!got && !fetch_url(url, tmp)) {
        remove(tmp);
        low_fpf(low_stderr(), "E-PKG-FETCH: cannot download `{}` from {}{} (curl/wget failed) — check the "
                        "URL, or vendor the file and point `from` at the local copy\n",
                proven_arg_cstr(name), proven_arg_cstr(url), proven_arg_cstr(g_cfg.nmirror ? " (and no mirror had it)" : ""));
        return false;
    }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(tmp, &b, &n)) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: fetched but cannot read {}\n", proven_arg_cstr(tmp)); return false; }
    char hex[65];
    hash_hex(b, n, hex);
    low_free(b);
    if (strcmp(hex, pin) != 0) {
        remove(tmp);
        low_fpf(low_stderr(), "E-DEP-HASH: `{}` fetched from {} does NOT match the pin.\n"
                "  pinned  {}\n  actual  {}\n"
                "  A server that returns different bytes under a pinned name is exactly the "
                "supply-chain attack the pin exists to stop. Nothing was installed.\n",
                proven_arg_cstr(name), proven_arg_cstr(url), proven_arg_cstr(pin), proven_arg_cstr(hex));
        return false;
    }
    if (rename(tmp, out) != 0) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: cannot place {} into the cache\n", proven_arg_cstr(name)); return false; }
    return true;
}

// ★ official-only (2C ②층): 해시(무결)로는 부족하다 — **발행자의 서명**이
//   신뢰 키로 검증돼야 한다. 서명은 <url>.sig 의 분리 서명이다. 빌드와 `add <url>` 이 같은 판정을 쓴다(RFC-0160 §6).
static bool policy_sig_ok(const char *name, const char *url, const char *cp) {
    if (strcmp(g_cfg.policy, "official-only") != 0) return true;
    char su[900], st[736], kn[128];
    low_bfmt(su, sizeof su, "{}.sig", proven_arg_cstr(url));
    low_bfmt(st, sizeof st, "{}.sig", proven_arg_cstr(cp));
    if (!file_exists(st) && !fetch_url(su, st)) remove(st);
    if (!file_exists(st) || !sig_verify_trusted(cp, st, kn)) {
        low_fpf(low_stderr(), "E-POLICY-UNSIGNED: policy is official-only, and `{}` "
                "has no signature a TRUSTED key verifies ({}.sig). The hash pin "
                "proves the bytes are unchanged; it cannot prove WHO published "
                "them — that is the signature's question (RFC-0032 D7)\n",
                proven_arg_cstr(name), proven_arg_cstr(url));
        return false;
    }
    return true;
}

// `lowentc fetch` — 매니페스트의 URL 의존을 전부 내려받아 캐시에 넣는다(핀 검증).
//   핀이 없는 것은 **받아서 해시만 보여 준다** — 그 줄을 매니페스트에 적는 것(TOFU 의 승인)은
//   사람 몫이다. 도구가 몰래 핀을 적으면 그것은 확인이 아니라 눈감기다.
static int cmd_fetch(void) {
    low_pkg_t pkg = { 0 };
    if (!low_pkg_find(".", &pkg)) { low_fpf(low_stderr(), "lowentc fetch: no pkg.low found\n"); return 2; }
    proven_allocator_t heap = lw_heap();
    char perr[512];
    if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    int nurl = 0, bad = 0;
    for (int i = 0; i < pkg.ndeps; i++) {
        const low_pkg_dep_t *d = &pkg.deps[i];
        if (!is_url(d->source)) continue;
        nurl++;
        if (d->hash[0]) {
            char cp[600];
            if (cache_fetch(d->name, d->source, d->hash, cp)) low_pf("fetched {} → {}\n", proven_arg_cstr(d->name), proven_arg_cstr(cp));
            else bad++;
        } else {
            char tmp[700];
            const char *home = getenv("HOME");
            low_bfmt(tmp, sizeof tmp, "{}/.lowent-fetch.{}", proven_arg_cstr(home ? home : "/tmp"), PROVEN_ARG((int)((int)getpid())));
            if (!fetch_url(d->source, tmp)) { remove(tmp); low_fpf(low_stderr(), "lowentc fetch: cannot download {} ({})\n", proven_arg_cstr(d->name), proven_arg_cstr(d->source)); bad++; continue; }
            proven_byte_t *b = NULL; proven_size_t n = 0;
            if (read_file(tmp, &b, &n)) {
                char hex[65];
                hash_hex(b, n, hex);
                low_free(b);
                low_pf("UNPINNED {} — the server sent bytes hashing to:\n  {}\n"
                       "  pin it in {}:\n  use {} from \"{}\" hash \"{}\" .\n",
                       proven_arg_cstr(d->name), proven_arg_cstr(hex), proven_arg_cstr(pkg.path), proven_arg_cstr(d->name), proven_arg_cstr(d->source), proven_arg_cstr(hex));
            }
            remove(tmp);
        }
    }
    if (!nurl) low_pf("lowentc fetch: no URL dependencies in {}\n", proven_arg_cstr(pkg.path));
    return bad ? 1 : 0;
}

// `lowentc install <file.low> [--user|--system|--prefix <dir>]` — 라이브러리를 스코프에 넣는다
//   (RFC-0033 D4). 기본 = **--user**(`~/.lowent/lib`, 권한 불요). 이름은 파일 이름이 아니라
//   **파일 안의 `module` 선언**이다.
// ★★★ RFC-0160 §6 설치 (2026-11-27 · 소유자 «RFC160 에 따라 진행 바랍니다. 구현 시작.» · W-20261127-0025) —
//   **설치의 완료 기준은 소비자의 동작이다.** 전에는 본체를 먼저 쓰고 본체에 적힌 의존만 옮겼다: 하위 폴더 경로는 건너뛰었고,
//   의존의 의존(A → B → C 의 C)은 옮기지 않았고, 복사가 실패해도 경고만 내고 0 으로 끝났다. 작성자의 폴더에서는 돌던 A 가
//   다른 폴더의 소비자에게는 `E-DEP-MISSING` 이었다(1.44.0 에서 실측).
//   ⇒ ① 계획: 빌드와 같은 판정(use_classify)으로 의존을 끝까지 따라가 «무엇을 어디에» 를 먼저 다 정한다 — 상대 경로 · 형제 파일 ·
//        `include_text` 는 옮기고(하위 폴더 그대로), 도구와 함께 온 표준 모듈은 그대로 참조하고, 소비자가 찾을 수 없는 것(매니페스트
//        전용 · URL · 절대 경로 · 어디서도 안 풀리는 이름)은 **쓰기 전에** 그 선언과 사슬을 말하고 멈춘다.
//      ② 목적지 검사: 같은 자리에 다른 내용이 있으면 거절하고 그 파일을 둔다 · 같은 내용이면 함께 쓴다(다시 설치 · 중단 뒤 재시도).
//      ③ 쓰기: 목적지 폴더를 잠그고(flock — 같은 목적지의 두 설치가 줄을 선다), 같은 폴더의 임시 파일에 쓴 뒤 이름을 바꾼다.
//        의존부터, 소비자가 찾는 본체는 **마지막에** — 본체가 보이면 의존은 이미 있다. 본체 직전에 의존을 다시 해시로 맞춘다.
//      ④ 실패하면 **이번 호출이 새로 놓은 것만** 치운다. 완료 메시지와 0 은 그 뒤에만 낸다.
#include <sys/file.h>
#define INST_MAX 256
typedef struct {
    char rel[512];            // 설치 루트 기준 목적 경로 — **소비자가 찾는 철자**(글자로 정규화; 실경로가 아니다)
    char src[PATH_MAX];       // 원본 실경로
    char hex[65];
    char mod[64];             // `module` 선언 — include_text 파일은 ""
    proven_byte_t *buf; proven_size_t len;
    int  parent;              // 이 파일을 요구한 항목(본체는 -1) — 막힌 사슬을 말하려고
    char decl[300];           // 어떤 선언으로 들어왔나
    bool text;                // include_text 로 읽히는 파일(의존을 훑지 않는다)
    bool shared;              // 목적지에 같은 내용이 이미 있다 — 쓰지 않는다
    bool replace;             // ★ RFC-0160 §8-3 ⓐ — `--replace`: 이 패키지가 놓았던 옛 내용을 바꾼다(옛 바이트는 old 에 — 되돌릴 때 쓴다)
    proven_byte_t *old; proven_size_t oldlen;
} inst_item_t;
static inst_item_t g_inst[INST_MAX];
static int g_ninst;

// 사슬: 본체 → … → 그 파일 (+ 막힌 선언)
static void inst_chain(int at, const char *decl) {
    int ch[INST_MAX], n = 0;
    for (int k = at; k >= 0 && n < INST_MAX; k = g_inst[k].parent) ch[n++] = k;
    low_fpf(low_stderr(), "  chain:");
    for (int q = n - 1; q >= 0; q--) low_fpf(low_stderr(), " {}{}", proven_arg_cstr(q == n - 1 ? "" : "→ "), proven_arg_cstr(g_inst[ch[q]].rel));
    if (decl && decl[0]) low_fpf(low_stderr(), " → {}", proven_arg_cstr(decl));
    low_fpf(low_stderr(), "\n  Nothing was installed.\n");
}

// declrel 의 폴더 + p 를 글자로 정규화한다(`.` 은 지우고 `..` 은 한 칸 올라간다). 루트 위로 올라가면 false.
static bool inst_join(const char *declrel, const char *p, char out[512]) {
    char tmp[1100];
    const char *sl = strrchr(declrel, '/');
    if (sl) low_bfmt(tmp, sizeof tmp, "{}/{}", low_sv(declrel, (int)(sl - declrel)), proven_arg_cstr(p));
    else low_bfmt(tmp, sizeof tmp, "{}", proven_arg_cstr(p));
    char *seg[128]; int ns = 0; char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
        if (strcmp(t, ".") == 0) continue;
        if (strcmp(t, "..") == 0) { if (!ns) return false; ns--; continue; }
        if (ns >= 128) return false;
        seg[ns++] = t;
    }
    if (!ns) return false;
    size_t o = 0; out[0] = 0;
    for (int i = 0; i < ns; i++) {
        size_t l = strlen(seg[i]);
        if (o + l + 2 > 512) return false;
        if (i) out[o++] = '/';
        memcpy(out + o, seg[i], l); o += l; out[o] = 0;
    }
    return true;
}

static bool inst_inside(const char *real, const char *root) {
    size_t rl = strlen(root);
    if (rl == 1 && root[0] == '/') return true;
    return strncmp(real, root, rl) == 0 && real[rl] == '/';
}

// 계획에 한 파일을 넣는다. 돌려주는 값 = 항목 번호, 실패 = -1(말한 뒤).
static int inst_add(const char *rootreal, const char *rel, const char *path, int parent, const char *decl, bool text) {
    char real[PATH_MAX];
    if (!realpath(path, real)) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: `{}` — cannot read {}. A file the installed copy needs and the installer "
                "cannot see would be missing for every consumer\n", proven_arg_cstr(decl), proven_arg_cstr(path));
        inst_chain(parent, decl);
        return -1;
    }
    if (!inst_inside(real, rootreal)) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` reaches {}, outside the package folder {} (the folder of the file "
                "being installed). The installer copies only what lives under that folder — a path that leaves it, by `..` or through a "
                "link, would be copied from or to a place nobody chose\n", proven_arg_cstr(decl), proven_arg_cstr(real), proven_arg_cstr(rootreal));
        inst_chain(parent, decl);
        return -1;
    }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(real, &b, &n)) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: `{}` — cannot read {}\n", proven_arg_cstr(decl), proven_arg_cstr(real));
        inst_chain(parent, decl);
        return -1;
    }
    char hex[65]; hash_hex(b, n, hex);
    for (int i = 0; i < g_ninst; i++) {
        if (strcmp(g_inst[i].rel, rel) != 0) continue;
        if (strcmp(g_inst[i].hex, hex) == 0) { low_free(b); return i; }   // 같은 자리 · 같은 내용 = 하나다(여러 모듈이 같은 파일을 쓴다)
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: two files would be installed at the same place `{}` — {} "
                "(blake3 {:.16}…) and {} (blake3 {:.16}…). One place holds one content\n",
                proven_arg_cstr(rel), proven_arg_cstr(g_inst[i].src), proven_arg_cstr(g_inst[i].hex), proven_arg_cstr(real), proven_arg_cstr(hex));
        low_free(b);
        inst_chain(parent, decl);
        return -1;
    }
    if (g_ninst >= INST_MAX) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-LIMIT: the package reaches more than {} files, which is all the installer carries — "
                "installing part of it would leave an incomplete package on disk\n", PROVEN_ARG((int)(INST_MAX)));
        low_free(b);
        return -1;
    }
    inst_item_t *it = &g_inst[g_ninst];
    memset(it, 0, sizeof *it);
    low_bfmt(it->rel, sizeof it->rel, "{}", proven_arg_cstr(rel));
    low_bfmt(it->src, sizeof it->src, "{}", proven_arg_cstr(real));
    low_bfmt(it->hex, sizeof it->hex, "{}", proven_arg_cstr(hex));
    low_bfmt(it->decl, sizeof it->decl, "{}", proven_arg_cstr(decl));
    it->buf = b; it->len = n; it->parent = parent; it->text = text;
    if (!text && mod_name_of(b, n, it->mod, sizeof it->mod)) {
        // ★ 같은 모듈 이름 · 다른 바이트 = 빌드가 E-PKG-DIAMOND 로 거절하는 단위다 — 설치도 거절한다(RFC-0160 §6 설치 2)
        for (int i = 0; i < g_ninst; i++)
            if (g_inst[i].mod[0] && strcmp(g_inst[i].mod, it->mod) == 0 && strcmp(g_inst[i].hex, hex) != 0) {
                low_fpf(low_stderr(), "lowentc install: E-PKG-DIAMOND: module `{}` would be installed twice with DIFFERENT bytes — {} and {}. "
                        "A build of the installed package would refuse it, so the install refuses first\n",
                        proven_arg_cstr(it->mod), proven_arg_cstr(g_inst[i].src), proven_arg_cstr(real));
                low_free(b);
                inst_chain(parent, decl);
                return -1;
            }
    } else it->mod[0] = 0;
    return g_ninst++;
}

static void inst_free(void) { for (int i = 0; i < g_ninst; i++) { low_free(g_inst[i].buf); if (g_inst[i].old) low_free(g_inst[i].old); } g_ninst = 0; }

// 같은 폴더의 임시 파일에 쓰고 이름을 바꾼다 — 읽는 쪽은 옛 파일이나 새 파일을 보고, 반쯤 쓴 파일은 보지 않는다.
static bool inst_put(const char *target, const proven_byte_t *b, proven_size_t n) {
    char tmp[1400];
    const char *sl = strrchr(target, '/');
    low_bfmt(tmp, sizeof tmp, "{}.{}.install-{}", low_sv(target, (int)(sl - target + 1)), proven_arg_cstr(sl + 1), PROVEN_ARG((int)getpid()));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return false;
    proven_size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, b + off, n - off);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(fd); remove(tmp); return false; }
        off += (proven_size_t)w;
    }
    if (fsync(fd) != 0) { close(fd); remove(tmp); return false; }
    if (close(fd) != 0) { remove(tmp); return false; }
    if (rename(tmp, target) != 0) { remove(tmp); return false; }
    return true;
}

static bool inst_same(const char *path, const char *hex) {
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(path, &b, &n)) return false;
    char h[65]; hash_hex(b, n, h); low_free(b);
    return strcmp(h, hex) == 0;
}

#define INST_MADE 1024
static char g_made[INST_MADE][1100];   // 이번 호출이 새로 놓은 파일 · 폴더(되돌릴 때 이것만 치운다)
static bool g_made_dir[INST_MADE];
static int  g_nmade;
static bool inst_put(const char *target, const proven_byte_t *b, proven_size_t n);
static void inst_rollback(void) {
    for (int i = g_nmade - 1; i >= 0; i--) { if (g_made_dir[i]) rmdir(g_made[i]); else remove(g_made[i]); }
    g_nmade = 0;
}

// ★★ RFC-0160 §8-3 ⓐ (2026-12-07 · W-20261207-1056 · 소유자 «3A» — 설치 이력 + 명시적 교체, `uninstall` 은 두지 않는다).
//   설치기는 «다른 내용의 파일은 다른 꾸러미의 것일 수 있다» 는 까닭으로 덮어쓰지 않았다. 그래서 같은 라이브러리의 다음 판도
//   E-INSTALL-CONFLICT 였고 사용자가 옛 파일을 손으로 지웠다. 덮어써도 되는지 알려면 «이 파일은 내가 놓았다» 는 기록이 있어야 한다:
//   · 설치가 끝날 때마다 목적지의 `.lowent-install/<모듈>.list` 에 놓은 파일과 그 지문을 적는다(`owned` = 이 꾸러미가 놓았다 ·
//     `found` = 이미 같은 내용으로 있었다 — 남의 것일 수 있다).
//   · `install <파일> --replace` 는 **이 꾸러미의 기록에 `owned` 로 있고 지금 바이트가 기록한 지문과 같은** 파일만 바꾼다.
//     손으로 고친 파일 · `found` 파일 · 다른 꾸러미의 파일 · 기록이 없는 옛 설치는 여전히 거절한다(아무것도 안 바뀐다).
//   · 새 판에 없는 옛 파일도 같은 조건일 때만 치운다. 실패하면 바꾼 파일은 옛 바이트로 되돌린다.
#define INST_REC_MAX 512
typedef struct { char rel[512]; char hex[65]; bool owned; } inst_rec_t;
static inst_rec_t g_rec[INST_REC_MAX];
static int g_nrec;
static bool g_rec_found;   // 기록 파일이 있었다
static void inst_rec_path(char *out, size_t cap, const char *droot, const char *mod) {
    low_bfmt(out, cap, "{}/.lowent-install/{}.list", proven_arg_cstr(droot), proven_arg_cstr(mod));
}
static void inst_rec_read(const char *droot, const char *mod) {
    g_nrec = 0; g_rec_found = false;
    char rp[1200]; inst_rec_path(rp, sizeof rp, droot, mod);
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(rp, &b, &n)) return;
    g_rec_found = true;
    proven_size_t i = 0;
    while (i < n && g_nrec < INST_REC_MAX) {
        proven_size_t e = i; while (e < n && b[e] != '\n') e++;
        if (e > i && b[i] != '#') {
            // <hex>\t<owned|found>\t<rel>
            char line[700]; size_t ln = (size_t)(e - i) < sizeof line - 1 ? (size_t)(e - i) : sizeof line - 1;
            memcpy(line, b + i, ln); line[ln] = 0;
            char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            if (t1 && t2 && t1 - line == 64) {
                *t1 = 0; *t2 = 0;
                inst_rec_t *r = &g_rec[g_nrec++];
                low_bfmt(r->hex, sizeof r->hex, "{}", proven_arg_cstr(line));
                r->owned = strcmp(t1 + 1, "owned") == 0;
                low_bfmt(r->rel, sizeof r->rel, "{}", proven_arg_cstr(t2 + 1));
            }
        }
        i = e + 1;
    }
    low_free(b);
}
static const inst_rec_t *inst_rec_find(const char *rel) {
    for (int i = 0; i < g_nrec; i++) if (strcmp(g_rec[i].rel, rel) == 0) return &g_rec[i];
    return NULL;
}
static bool inst_in_plan(const char *rel) {
    for (int i = 0; i < g_ninst; i++) if (strcmp(g_inst[i].rel, rel) == 0) return true;
    return false;
}
// 바꾼 파일을 옛 바이트로 되돌린다(되돌리기의 짝 — 새로 놓은 파일은 inst_rollback 이 치운다)
static void inst_unreplace(const char *droot) {
    for (int i = 0; i < g_ninst; i++) {
        if (!g_inst[i].replace || !g_inst[i].old) continue;
        char t[1100]; low_bfmt(t, sizeof t, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_inst[i].rel));
        (void)inst_put(t, g_inst[i].old, g_inst[i].oldlen);
    }
}
// 새 기록을 쓴다 — 실패해도 설치는 이미 끝났다(경고만: 다음 `--replace` 가 그 사실을 다시 말한다)
static void inst_rec_write(const char *droot, const char *mod) {
    char dir[1100]; low_bfmt(dir, sizeof dir, "{}/.lowent-install", proven_arg_cstr(droot));
    mkdir(dir, 0755);
    static char o[INST_MAX * 720 + 256];
    size_t on = 0;
    low_bfmt(o, sizeof o, "# lowentc install record v1 — module {} (RFC-0160 §8-3). Do not edit: `install --replace` trusts it.\n", proven_arg_cstr(mod));
    on = strlen(o);
    for (int i = 0; i < g_ninst && on + 720 < sizeof o; i++) {
        const inst_rec_t *r = inst_rec_find(g_inst[i].rel);
        bool owned = !g_inst[i].shared || (r && r->owned);
        low_bfmt(o + on, sizeof o - on, "{}\t{}\t{}\n", proven_arg_cstr(g_inst[i].hex), proven_arg_cstr(owned ? "owned" : "found"), proven_arg_cstr(g_inst[i].rel));
        on += strlen(o + on);
    }
    char rp[1200]; inst_rec_path(rp, sizeof rp, droot, mod);
    if (!inst_put(rp, (const proven_byte_t *)o, on))
        low_fpf(low_stderr(), "lowentc install: warning: could not write the install record {} — a later `install --replace` of `{}` will refuse "
                "until it is there\n", proven_arg_cstr(rp), proven_arg_cstr(mod));
}

static int cmd_install(int nargs, char **args) {
    const char *src = NULL, *prefix = NULL;
    bool sys = false, replace = false;
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--user") == 0) { }
        else if (strcmp(args[i], "--replace") == 0) replace = true;   // ★ RFC-0160 §8-3 ⓐ
        else if (strcmp(args[i], "--system") == 0) sys = true;
        else if (strcmp(args[i], "--prefix") == 0 && i + 1 < nargs) prefix = args[++i];
        else if (!src) src = args[i];
    }
    if (!src) { low_fpf(low_stderr(), "usage: lowentc install <file.low> [--user | --system | --prefix <dir>] [--replace]\n"); return 2; }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(src, &b, &n)) { low_fpf(low_stderr(), "lowentc install: cannot read {}\n", proven_arg_cstr(src)); return 1; }
    char mod[64] = { 0 };
    bool named = mod_name_of(b, n, mod, sizeof mod);   // 빌드의 색인과 같은 규칙
    low_free(b);
    if (!named) { low_fpf(low_stderr(), "lowentc install: {} declares no `module` — there is nothing to name the installation after\n", proven_arg_cstr(src)); return 1; }

    // ── ① 계획 (원본 쪽) ──
    char sreal[PATH_MAX], root[PATH_MAX];
    if (!realpath(src, sreal)) { low_fpf(low_stderr(), "lowentc install: cannot read {}\n", proven_arg_cstr(src)); return 1; }
    low_bfmt(root, sizeof root, "{}", proven_arg_cstr(sreal));
    { char *sl = strrchr(root, '/'); if (sl == root) root[1] = 0; else if (sl) *sl = 0; }
    low_pkg_t pkg = { 0 };   // 작성자의 매니페스트 — 그것이 푸는 의존은 소비자가 못 읽는다(아래에서 거절)
    proven_allocator_t heap = lw_heap();
    if (low_pkg_find(root, &pkg)) {
        char perr[512];
        if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    }
    char mainrel[512]; low_bfmt(mainrel, sizeof mainrel, "{}.low", proven_arg_cstr(mod));
    g_ninst = 0;
    if (inst_add(root, mainrel, sreal, -1, "", false) < 0) return 1;
    static char dn[MAX_DEPS_PER_FILE][64], dpp[MAX_DEPS_PER_FILE][256];
    for (int i = 0; i < g_ninst; i++) {
        if (g_inst[i].text) continue;
        int dtotal = 0;
        int nd = deps_of(heap, g_inst[i].buf, g_inst[i].len, dn, dpp, MAX_DEPS_PER_FILE, &dtotal);
        if (dtotal > nd) {
            low_fpf(low_stderr(), "lowentc install: E-DEP-LIMIT: {} declares {} dependencies and the installer carries {} per file — installing "
                    "only part of them would put an INCOMPLETE package on disk\n", proven_arg_cstr(g_inst[i].src), PROVEN_ARG((int)(dtotal)), PROVEN_ARG((int)(nd)));
            inst_free(); return 1;
        }
        for (int d = 0; d < nd; d++) {
            char decl[300], out[512], rel[512];
            if (dpp[d][0]) low_bfmt(decl, sizeof decl, "use {} from \"{}\"", proven_arg_cstr(dn[d]), proven_arg_cstr(dpp[d]));
            else low_bfmt(decl, sizeof decl, "use {} .", proven_arg_cstr(dn[d]));
            const low_pkg_dep_t *md = NULL; const std_mod_t *se = NULL;
            use_kind_t uk = use_classify("lowentc", g_inst[i].src, dn[d], dpp[d], pkg.found ? &pkg : NULL, out, &md, &se, true);
            const char *why = NULL;
            if (uk == USE_ERR) { inst_chain(i, decl); inst_free(); return 1; }
            if (uk == USE_STD) continue;   // 도구와 함께 온 표준 모듈 — 소비자의 도구가 같은 자리에서 찾는다(RFC-0160 §6 설치 3)
            if (uk == USE_MANIFEST) why = "it is resolved by the source package's manifest (pkg.low), which a consumer's build does not read";
            else if (uk == USE_NONE) why = "it names neither a standard module shipped with the tool nor a file next to the declaring file, so a consumer could not find it";
            else if (uk == USE_PATH && strstr(dpp[d], "://")) why = "a URL is not copied by the installer — add it to the consumer's manifest with `lowentc add` instead";
            else if (uk == USE_PATH && dpp[d][0] == '/') why = "an absolute path names a place on THIS machine, which the installed copy cannot carry";
            if (why) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-UNSUPPORTED: `{}` in {} — {}. The first edition installs relative "
                        "paths, sibling files and standard modules (RFC-0160 §6 설치 3)\n", proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(why));
                inst_chain(i, decl); inst_free(); return 1;
            }
            char p[300];
            if (uk == USE_SIBLING) low_bfmt(p, sizeof p, "{}.low", proven_arg_cstr(dn[d]));
            else low_bfmt(p, sizeof p, "{}", proven_arg_cstr(dpp[d]));
            if (!inst_join(g_inst[i].rel, p, rel)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` in {} climbs above the package folder {}\n",
                        proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(root));
                inst_chain(i, decl); inst_free(); return 1;
            }
            if (inst_add(root, rel, out, i, decl, false) < 0) { inst_free(); return 1; }
        }
        // `include_text "<경로>"` 의 파일도 설치본이 읽는다 — 빌드와 같은 규칙(그 소스 파일의 폴더 안)으로 찾는다
        low_lex_result_t ix = low_lex(heap, (proven_u8str_view_t){ .ptr = g_inst[i].buf, .size = g_inst[i].len });
        const low_token_t *t = (const low_token_t *)ix.tokens.data;
        bool iok = true;
        for (proven_size_t q = 0; q + 1 < ix.tokens.len && iok; q++) {
            if (t[q].kind != LOW_TOK_IDENT || !proven_u8str_view_eq(t[q].lex, PROVEN_LIT("include_text")) || t[q + 1].kind != LOW_TOK_STRING) continue;
            char p[402], real[4096], why[400], decl[440], rel[512];
            low_bfmt(p, sizeof p, "{}", low_sv((const char *)t[q + 1].lex.ptr, (int)t[q + 1].lex.size));
            low_bfmt(decl, sizeof decl, "include_text \"{}\"", proven_arg_cstr(p));
            if (!inc_resolve(g_inst[i].src, p, real, why, sizeof why)) {
                low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: {}\n", proven_arg_cstr(why));
                inst_chain(i, decl); iok = false; break;
            }
            if (!inst_join(g_inst[i].rel, p, rel) || inst_add(root, rel, real, i, decl, true) < 0) {
                if (iok) low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` in {} climbs above the package folder\n", proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel));
                iok = false; break;
            }
        }
        proven_array_destroy(&ix.diags); proven_array_destroy(&ix.tokens);
        if (!iok) { inst_free(); return 1; }
    }

    // ── 목적지 ──
    char dest[600];
    if (prefix) low_bfmt(dest, sizeof dest, "{}", proven_arg_cstr(prefix));
    else if (sys) {
        char self[512] = { 0 };
        ssize_t r = readlink("/proc/self/exe", self, sizeof self - 1);
        if (r <= 0) low_bfmt(self, sizeof self, ".");
        char *sl = strrchr(self, '/'); if (sl) *sl = 0;
        low_bfmt(dest, sizeof dest, "{}/../std", proven_arg_cstr(self));
    } else {
        const char *home = getenv("HOME");
        if (!home) { inst_free(); low_fpf(low_stderr(), "lowentc install: no HOME — use --prefix <dir>\n"); return 1; }
        char base[600];
        low_bfmt(base, sizeof base, "{}/.lowent", proven_arg_cstr(home)); mkdir(base, 0755);
        low_bfmt(dest, sizeof dest, "{}/.lowent/lib", proven_arg_cstr(home));
    }
    mkdir(dest, 0755);
    char droot[PATH_MAX];
    int lfd = -1;
    if (!realpath(dest, droot) || (lfd = open(droot, O_RDONLY | O_DIRECTORY)) < 0) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot open the destination folder {} (need --prefix or permissions?)\n", proven_arg_cstr(dest));
        inst_free(); return 1;
    }
    // ★ 같은 목적지의 설치는 줄을 선다 — 폴더 자체를 잠근다(잠금 파일을 남기지 않고, 이름 바꾸기와 무관하다)
    if (flock(lfd, LOCK_EX) != 0) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot lock {}\n", proven_arg_cstr(droot));
        close(lfd); inst_free(); return 1;
    }
    int rc = 1;
    g_nmade = 0;
    inst_rec_read(droot, mod);   // ★ RFC-0160 §8-3 ⓐ — 이 꾸러미가 전에 놓은 것(없으면 기록 없음)
    if (replace && !g_rec_found) {
        char rp_[1200]; inst_rec_path(rp_, sizeof rp_, droot, mod);
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-NO-RECORD: `--replace` needs the record of an earlier install of `{}` at {} — there is "
                "none ({}). Installs by lowentc 1.48.1 or older, or files put there by hand, have no record; remove the old files on purpose "
                "once, and installs from then on keep a record. Nothing was changed\n", proven_arg_cstr(mod), proven_arg_cstr(droot), proven_arg_cstr(rp_));
        goto done;
    }
    // ── ② 목적지 검사 — 아무것도 쓰기 전에 전부 ──
    std_scan("lowentc");
    for (int i = 0; i < g_ninst; i++) {
        inst_item_t *it = &g_inst[i];
        char target[1100], cur[1100];
        low_bfmt(target, sizeof target, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(it->rel));
        // 이미 있는 윗 폴더는 폴더여야 하고, 링크로 목적지 밖을 가리키면 안 된다
        low_bfmt(cur, sizeof cur, "{}", proven_arg_cstr(droot));
        char relcp[512]; low_bfmt(relcp, sizeof relcp, "{}", proven_arg_cstr(it->rel));
        char *save = NULL, *seg = strtok_r(relcp, "/", &save);
        while (seg) {
            char *next = strtok_r(NULL, "/", &save);
            if (!next) break;   // 마지막 조각은 파일
            size_t cl = strlen(cur);
            low_bfmt(cur + cl, sizeof cur - cl, "/{}", proven_arg_cstr(seg));
            struct stat st;
            if (stat(cur, &st) != 0) break;   // 없다 — 쓸 때 만든다(그 아래도 없다)
            char cr[PATH_MAX];
            if (!S_ISDIR(st.st_mode)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: {} is needed as a folder for `{}`, but it is not a folder — nothing "
                        "was changed\n", proven_arg_cstr(cur), proven_arg_cstr(it->rel));
                goto done;
            }
            if (!realpath(cur, cr) || !inst_inside(cr, droot)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: {} leads outside the destination {} through a link — nothing was changed\n",
                        proven_arg_cstr(cur), proven_arg_cstr(droot));
                goto done;
            }
            seg = next;
        }
        struct stat ts;
        if (lstat(target, &ts) == 0) {
            char tr[PATH_MAX];
            if (S_ISLNK(ts.st_mode) && (!realpath(target, tr) || !inst_inside(tr, droot))) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: {} is a link that leads outside the destination — nothing was changed\n", proven_arg_cstr(target));
                goto done;
            }
            if (inst_same(target, it->hex)) { it->shared = true; continue; }
            const inst_rec_t *rc_ = inst_rec_find(it->rel);
            const bool mine_ = rc_ && rc_->owned && !S_ISLNK(ts.st_mode) && inst_same(target, rc_->hex);   // 이 꾸러미가 놓은 그대로다
            if (replace && mine_) {
                if (!read_file(target, &it->old, &it->oldlen)) {
                    low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot read {} to keep a copy before replacing it — nothing was changed\n", proven_arg_cstr(target));
                    goto done;
                }
                it->replace = true;
                continue;
            }
            low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: {} already exists with DIFFERENT content (installing {:.16}…). ", proven_arg_cstr(target), proven_arg_cstr(it->hex));
            if (mine_)
                low_fpf(low_stderr(), "An earlier install of `{}` put it there and it is unchanged — pass `--replace` to replace it with this version. "
                        "Nothing was changed\n", proven_arg_cstr(mod));
            else if (rc_ && rc_->owned)
                low_fpf(low_stderr(), "An earlier install of `{}` put it there, but it was CHANGED since (blake3 differs from the record) — the "
                        "installer does not overwrite an edited file, even with `--replace`. It was kept; nothing was changed\n", proven_arg_cstr(mod));
            else
                low_fpf(low_stderr(), "The installer does not replace another file — it may belong to another package (the install record of `{}` "
                        "does not list it as its own). It was kept; nothing was changed. Remove it on purpose to replace it\n", proven_arg_cstr(mod));
            goto done;
        }
        // 맨 윗자리의 모듈은 이름으로 찾힌다 — 같은 폴더의 다른 파일이 같은 모듈 이름의 다른 내용을 갖고 있거나,
        //   그 이름이 도구의 표준 모듈이면 `use <이름> .` 이 이 파일을 찾지 않는다
        if (!strchr(it->rel, '/') && it->mod[0]) {
            const std_mod_t *se = std_find_ent(it->mod, true);
            char sr[PATH_MAX];
            if (se && !(realpath(se->path, sr) && strcmp(sr, target) == 0)) {
                low_fpf(low_stderr(), "lowentc install: E-NAME-RESERVED: module `{}` ({}) has the name of a standard module shipped with the tool "
                        "({}) — `use {} .` would find the standard one, not this. Rename the module — nothing was changed\n",
                        proven_arg_cstr(it->mod), proven_arg_cstr(it->rel), proven_arg_cstr(se->path), proven_arg_cstr(it->mod));
                goto done;
            }
            low_dir_t dd;
            if (low_dir_open(&dd, droot)) {
                char nm[256]; bool clash = false;
                while (!clash && low_dir_next(&dd, nm, sizeof nm)) {
                    size_t ln = strlen(nm);
                    if (ln < 5 || strcmp(nm + ln - 4, ".low") != 0 || strcmp(nm, it->rel) == 0 || nm[0] == '.') continue;
                    char fp[1400]; low_bfmt(fp, sizeof fp, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(nm));
                    {   const inst_rec_t *or_ = inst_rec_find(nm);   // ★ §8-3 ⓐ — 이 꾸러미의 옛 파일이고 새 판에 없으면 아래에서 치운다
                        if (replace && or_ && or_->owned && !inst_in_plan(nm) && inst_same(fp, or_->hex)) continue; }
                    proven_byte_t *ob = NULL; proven_size_t on = 0; char om[64];
                    if (!read_file(fp, &ob, &on)) continue;
                    if (mod_name_of(ob, on, om, sizeof om) && strcmp(om, it->mod) == 0) {
                        char oh[65]; hash_hex(ob, on, oh);
                        if (strcmp(oh, it->hex) != 0) {
                            low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: {} already holds module `{}` with DIFFERENT content — "
                                    "`use {} .` could find either. It was kept; nothing was changed\n", proven_arg_cstr(fp), proven_arg_cstr(it->mod), proven_arg_cstr(it->mod));
                            clash = true;
                        }
                    }
                    low_free(ob);
                }
                low_dir_close(&dd);
                if (clash) goto done;
            }
        }
    }
    // ── ③ 쓰기: 의존부터(항목 1…), 본체(항목 0)는 마지막 ──
    for (int k = 1; k <= g_ninst; k++) {
        int i = k == g_ninst ? 0 : k;
        inst_item_t *it = &g_inst[i];
        char target[1100];
        low_bfmt(target, sizeof target, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(it->rel));
        if (i == 0) {
            // ★ 본체를 공개하기 직전에 의존을 다시 맞춘다 — 본체가 보이는 순간 의존은 이미 그 내용이어야 한다
            for (int j = 1; j < g_ninst; j++) {
                char dt[1100]; low_bfmt(dt, sizeof dt, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_inst[j].rel));
                if (!inst_same(dt, g_inst[j].hex)) {
                    low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: {} does not hold the content just written — the main file was not "
                            "published; this call's files were removed\n", proven_arg_cstr(dt));
                    inst_unreplace(droot); inst_rollback(); goto done;
                }
            }
        }
        if (it->shared) continue;
        errno = 0;
        // 윗 폴더를 만든다(만든 것은 되돌릴 목록에)
        char cur[1100]; low_bfmt(cur, sizeof cur, "{}", proven_arg_cstr(droot));
        char relcp[512]; low_bfmt(relcp, sizeof relcp, "{}", proven_arg_cstr(it->rel));
        char *save = NULL, *seg = strtok_r(relcp, "/", &save);
        bool ok = true;
        while (seg && ok) {
            char *next = strtok_r(NULL, "/", &save);
            if (!next) break;
            size_t cl = strlen(cur);
            low_bfmt(cur + cl, sizeof cur - cl, "/{}", proven_arg_cstr(seg));
            if (mkdir(cur, 0755) == 0) {
                if (g_nmade < INST_MADE) { low_bfmt(g_made[g_nmade], sizeof g_made[0], "{}", proven_arg_cstr(cur)); g_made_dir[g_nmade++] = true; }
            } else if (errno != EEXIST) ok = false;
            else { struct stat st; if (stat(cur, &st) != 0 || !S_ISDIR(st.st_mode)) ok = false; }
            seg = next;
        }
        struct stat ts;
        if (ok && it->replace) ok = inst_put(target, it->buf, it->len);   // ★ §8-3 ⓐ — 같은 자리에서 이름 바꾸기로 바꾼다(옛 바이트는 it->old)
        else if (ok && lstat(target, &ts) == 0) ok = inst_same(target, it->hex);   // 잠근 뒤 나타난 파일 — 같은 내용만 받는다
        else if (ok) {
            ok = inst_put(target, it->buf, it->len);
            if (ok && g_nmade < INST_MADE) { low_bfmt(g_made[g_nmade], sizeof g_made[0], "{}", proven_arg_cstr(target)); g_made_dir[g_nmade++] = false; }
        }
        if (!ok) {
            low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot write {} ({}) — this call's files were removed; files that were "
                    "already there are untouched\n", proven_arg_cstr(target), proven_arg_cstr(errno ? strerror(errno) : "different content appeared"));
            inst_unreplace(droot); inst_rollback(); goto done;
        }
    }
    // ★ §8-3 ⓐ — 옛 판에만 있던 이 꾸러미의 파일: 기록한 그대로일 때만 치운다(고친 파일은 두고 말한다)
    int nstale = 0; (void)nstale;
    if (replace)
        for (int r = 0; r < g_nrec; r++) {
            if (!g_rec[r].owned || inst_in_plan(g_rec[r].rel)) continue;
            char sp_[1100]; low_bfmt(sp_, sizeof sp_, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_rec[r].rel));
            struct stat ss_;
            if (lstat(sp_, &ss_) != 0) continue;
            if (!S_ISLNK(ss_.st_mode) && inst_same(sp_, g_rec[r].hex) && remove(sp_) == 0) { nstale++; low_pf("removed old {} (not in this version)\n", proven_arg_cstr(sp_)); }
            else low_fpf(low_stderr(), "lowentc install: warning: {} belonged to the earlier version but was changed since — it was kept\n", proven_arg_cstr(sp_));
        }
    inst_rec_write(droot, mod);
    {
        int nnew = 0, nshare = 0, nrep = 0;
        for (int i = 0; i < g_ninst; i++) { if (g_inst[i].replace) nrep++; else if (g_inst[i].shared) nshare++; else nnew++; }
        if (nrep) low_pf("replaced {} file(s) an earlier install of {} had put there\n", PROVEN_ARG((int)nrep), proven_arg_cstr(mod));
        for (int i = 1; i < g_ninst; i++)
            low_pf("installed dep {} → {}/{}{}\n", proven_arg_cstr(g_inst[i].mod[0] ? g_inst[i].mod : g_inst[i].rel), proven_arg_cstr(droot),
                   proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(g_inst[i].shared ? " (already there, same content)" : ""));
        low_pf("installed {} → {}/{} ({:.12}…) — {} file(s) written, {} already there\n", proven_arg_cstr(mod), proven_arg_cstr(droot),
               proven_arg_cstr(g_inst[0].rel), proven_arg_cstr(g_inst[0].hex), PROVEN_ARG((int)nnew), PROVEN_ARG((int)nshare));
    }
    rc = 0;
done:
    flock(lfd, LOCK_UN);
    close(lfd);
    inst_free();
    return rc;
}

// `lowentc add <name> <source> [--hash <BLAKE3>]` — 의존을 매니페스트에 **해시 핀과 함께** 적는다.
//   적는 순간이 곧 고정하는 순간이다: 핀 없는 추가는 "오늘 서버가 준 것"을 믿는 것이다.
// ★★ RFC-0160 §6 URL 추가 (2026-11-27 · W-20261127-0025) — 주소도 받는다. 전에는 `add webop https://…` 가 주소를 로컬 경로로 열다
//   실패했고, 사용자는 매니페스트를 손으로 고친 뒤 `fetch` 가 보여 준 지문을 다시 손으로 적었다.
//   · 처음 보는 지문(TOFU)은 **사람이 확인한다**: 터미널이면 이름 · 주소 · 받은 내용의 지문을 보여 주고 묻는다. 자동화는 미리 확보한
//     지문을 `--hash` 로 준다. 터미널도 지문도 없으면 **아무것도 받지 않고** 사용법을 말하고 멈춘다(입력을 기다리지 않는다).
//   · 확인한 **바로 그 바이트**를 내용 주소 캐시에 둔다 — 다시 받지 않는다(두 번째 다운로드는 다른 바이트일 수 있다).
//   · 받은 파일의 `module` 선언이 요청한 이름과 같아야 한다 · local-only 는 받기 전에 거절 · official-only 는 서명을 확인한다(지문을
//     사람이 받아들여도 서명 정책은 그대로다).
//   · 매니페스트는 잠근 뒤 **다시 읽어** 합치고, 같은 폴더의 임시 파일을 기존 파서로 읽어 본 뒤 이름을 바꾼다. 같은 이름 · 주소 · 지문의
//     재시도는 줄 하나로 끝난다. 실패 · 취소면 매니페스트와 잠금 파일의 바이트가 그대로다(`pkg.lock` 은 `lock` 의 일이다).
static bool add_name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 64) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z') || s[0] == '_')) return false;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return false;
    return true;
}
// 매니페스트의 문자열 칸에 그대로 적을 수 있는가 — 출력 가능한 ASCII 이고 `"` · `\` · 공백이 없다. 칸은 255 바이트다.
static bool add_source_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 256) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\\') return false; }
    return true;
}
// 로컬 경로는 전과 같이 넓게 받는다(공백 · UTF-8) — 매니페스트의 문자열 칸이 담지 못하는 `"` · `\` · 제어 문자만 거절한다.
static bool add_path_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 256) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (c < 0x20 || c == 0x7f || c == '"' || c == '\\') return false; }
    return true;
}
static bool add_hex_ok(char *h) {
    if (strlen(h) != 64) return false;
    for (int i = 0; i < 64; i++) {
        char c = h[i];
        if (c >= 'A' && c <= 'F') h[i] = (char)(c - 'A' + 'a');
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}
static void add_usage(void) {
    low_fpf(low_stderr(), "usage: lowentc add <name> <path>                     a local file, pinned by its content hash\n"
                          "       lowentc add <name> <URL>                      on a terminal: shows the content hash and asks before recording it\n"
                          "       lowentc add <name> <URL> --hash <BLAKE3>      for scripts: the hash you already have; the download must match it\n");
}

// 잠근 매니페스트에 줄 하나를 더한다. 0 = 적었다 · 3 = 같은 줄이 이미 있다 · 1 = 실패(말한 뒤).
static int add_write(const char *pkgpath, const char *pkgdir, const char *name, const char *source, const char *hex) {
    int dfd = open(pkgdir, O_RDONLY | O_DIRECTORY);
    if (dfd < 0 || flock(dfd, LOCK_EX) != 0) {
        low_fpf(low_stderr(), "lowentc add: cannot lock {} — nothing was changed\n", proven_arg_cstr(pkgdir));
        if (dfd >= 0) close(dfd);
        return 1;
    }
    int rc = 1;
    proven_allocator_t heap = lw_heap();
    char perr[512], tmp[700];
    tmp[0] = 0; perr[0] = 0;
    // 잠근 뒤 **다시 읽는다** — 그 사이 다른 `add` 가 적은 줄을 잃지 않는다
    low_pkg_t cur = { 0 };
    low_bfmt(cur.path, sizeof cur.path, "{}", proven_arg_cstr(pkgpath));
    low_bfmt(cur.dir, sizeof cur.dir, "{}", proven_arg_cstr(pkgdir));
    cur.found = true;
    proven_byte_t *ob = NULL; proven_size_t on = 0;
    struct stat pst;
    if (!low_pkg_load(heap, &cur, perr) || !read_file(pkgpath, &ob, &on) || stat(pkgpath, &pst) != 0) {
        low_fpf(low_stderr(), "lowentc add: cannot read {} again under the lock{}{} — nothing was changed\n", proven_arg_cstr(pkgpath),
                proven_arg_cstr(perr[0] ? ": " : ""), proven_arg_cstr(perr[0] ? perr : ""));
        goto out;
    }
    const low_pkg_dep_t *ex = low_pkg_dep_find(&cur, name);
    if (ex) {
        if (strcmp(ex->source, source) == 0 && strcmp(ex->hash, hex) == 0) { rc = 3; goto out; }
        low_fpf(low_stderr(), "lowentc add: E-PKG-DUP: `{}` is already declared in {} (line {}: from \"{}\"{}{}{}) — a second declaration "
                "for one name means every reader must pick. Nothing was changed; edit the existing line on purpose\n",
                proven_arg_cstr(name), proven_arg_cstr(pkgpath), PROVEN_ARG((unsigned)ex->line), proven_arg_cstr(ex->source),
                proven_arg_cstr(ex->hash[0] ? " hash \"" : ""), proven_arg_cstr(ex->hash), proven_arg_cstr(ex->hash[0] ? "\"" : ""));
        goto out;
    }
    if (cur.ndeps >= (int)(sizeof cur.deps / sizeof cur.deps[0])) {
        low_fpf(low_stderr(), "lowentc add: E-DEP-LIMIT: {} already declares {} dependencies, which is all a manifest holds — nothing was changed\n",
                proven_arg_cstr(pkgpath), PROVEN_ARG((int)cur.ndeps));
        goto out;
    }
    low_bfmt(tmp, sizeof tmp, "{}/.pkg.low.add-{}", proven_arg_cstr(pkgdir), PROVEN_ARG((int)getpid()));
    {
        int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, pst.st_mode & 07777);
        if (fd < 0) { low_fpf(low_stderr(), "lowentc add: cannot write {} — nothing was changed\n", proven_arg_cstr(tmp)); tmp[0] = 0; goto out; }
        char line[700];
        low_bfmt(line, sizeof line, "{}use {} from \"{}\" hash \"{}\" .\n", proven_arg_cstr(on && ob[on - 1] != '\n' ? "\n" : ""),
                 proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex));
        bool ok = true;
        proven_size_t off = 0;
        while (ok && off < on) { ssize_t w = write(fd, ob + off, on - off); if (w > 0) off += (proven_size_t)w; else if (!(w < 0 && errno == EINTR)) ok = false; }
        size_t ll = strlen(line), lo = 0;
        while (ok && lo < ll) { ssize_t w = write(fd, line + lo, ll - lo); if (w > 0) lo += (size_t)w; else if (!(w < 0 && errno == EINTR)) ok = false; }
        if (ok && fsync(fd) != 0) ok = false;
        if (close(fd) != 0) ok = false;
        if (!ok) { low_fpf(low_stderr(), "lowentc add: cannot write {} — nothing was changed\n", proven_arg_cstr(tmp)); goto out; }
    }
    {   // 기존 파서로 읽어 본다 — 그 줄이 그 뜻으로 읽혀야 바꿔 놓는다
        low_pkg_t chk = { 0 };
        low_bfmt(chk.path, sizeof chk.path, "{}", proven_arg_cstr(tmp));
        low_bfmt(chk.dir, sizeof chk.dir, "{}", proven_arg_cstr(pkgdir));
        chk.found = true;
        const low_pkg_dep_t *nd = NULL;
        perr[0] = 0;
        if (!low_pkg_load(heap, &chk, perr) || !(nd = low_pkg_dep_find(&chk, name)) || strcmp(nd->source, source) != 0 || strcmp(nd->hash, hex) != 0 ||
            chk.ndeps != cur.ndeps + 1) {
            low_fpf(low_stderr(), "lowentc add: the new manifest did not read back as written{}{} — nothing was changed\n",
                    proven_arg_cstr(perr[0] ? ": " : ""), proven_arg_cstr(perr[0] ? perr : ""));
            goto out;
        }
    }
    if (rename(tmp, pkgpath) != 0) { low_fpf(low_stderr(), "lowentc add: cannot replace {} — nothing was changed\n", proven_arg_cstr(pkgpath)); goto out; }
    tmp[0] = 0;
    rc = 0;
out:
    if (tmp[0]) remove(tmp);
    low_free(ob);
    flock(dfd, LOCK_UN);
    close(dfd);
    return rc;
}

static int cmd_add(int nargs, char **args) {
    const char *name = NULL, *source = NULL;
    char hexarg[80] = { 0 };
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--hash") == 0) {
            if (i + 1 >= nargs) { add_usage(); return 2; }
            low_bfmt(hexarg, sizeof hexarg, "{}", proven_arg_cstr(args[++i]));
        }
        else if (!name) name = args[i];
        else if (!source) source = args[i];
        else { add_usage(); return 2; }
    }
    if (!name || !source) { add_usage(); return 2; }
    if (!add_name_ok(name)) {
        low_fpf(low_stderr(), "lowentc add: `{}` is not a module name (a letter or `_`, then letters, digits or `_`; at most 63) — nothing was changed\n", proven_arg_cstr(name));
        return 2;
    }
    if (is_url(source) ? !add_source_ok(source) : !add_path_ok(source)) {
        low_fpf(low_stderr(), "lowentc add: the source cannot be written into the manifest as it is — {}. Nothing was changed\n",
                proven_arg_cstr(is_url(source) ? "a URL must be printable ASCII without spaces, `\"` or `\\`, at most 255 bytes"
                                               : "a path must not hold `\"`, `\\` or control characters, and is at most 255 bytes"));
        return 2;
    }
    if (hexarg[0] && !add_hex_ok(hexarg)) {
        low_fpf(low_stderr(), "lowentc add: `--hash` takes the 64 hex digits of a BLAKE3 hash (what `lowentc verify <file>` shows) — nothing was changed\n");
        return 2;
    }
    bool url = is_url(source);
    if (url && strncmp(source, "file://", 7) != 0 && strncmp(source, "http://", 7) != 0 && strncmp(source, "https://", 8) != 0) { add_usage(); return 2; }
    low_pkg_t pkg = { 0 };
    if (!low_pkg_find(".", &pkg)) {
        low_fpf(low_stderr(), "lowentc add: no pkg.low found — a dependency needs a manifest to live in. "
                        "Create pkg.low first (package name/version)\n");
        return 2;
    }
    proven_allocator_t heap = lw_heap();
    char perr[512];
    if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    char hex[65] = { 0 };
    if (!url) {
        char sp[600];
        if (source[0] == '/') low_bfmt(sp, sizeof sp, "{}", proven_arg_cstr(source));
        else low_bfmt(sp, sizeof sp, "{}/{}", proven_arg_cstr(pkg.dir), proven_arg_cstr(source));
        proven_byte_t *db = NULL; proven_size_t dl = 0;
        if (!read_file(sp, &db, &dl)) {
            low_fpf(low_stderr(), "lowentc add: cannot read {} — a dependency the tool cannot see is a "
                            "dependency nobody checked (E-DEP-MISSING)\n", proven_arg_cstr(sp));
            return 1;
        }
        hash_hex(db, dl, hex);
        low_free(db);
        if (hexarg[0] && strcmp(hexarg, hex) != 0) {
            low_fpf(low_stderr(), "lowentc add: E-DEP-HASH: {} hashes to {}, not the `--hash` given ({}) — nothing was changed\n",
                    proven_arg_cstr(sp), proven_arg_cstr(hex), proven_arg_cstr(hexarg));
            return 1;
        }
    } else {
        // 같은 이름 · 주소 · 지문이 이미 있으면 받을 것도 없다
        const low_pkg_dep_t *ex = low_pkg_dep_find(&pkg, name);
        if (ex && strcmp(ex->source, source) == 0 && ex->hash[0] && (!hexarg[0] || strcmp(ex->hash, hexarg) == 0)) {
            low_pf("{} is already declared from \"{}\" (pinned {:.12}…) in {} — nothing to add\n", proven_arg_cstr(name), proven_arg_cstr(source),
                   proven_arg_cstr(ex->hash), proven_arg_cstr(pkg.path));
            return 0;
        }
        if (ex) {
            low_fpf(low_stderr(), "lowentc add: E-PKG-DUP: `{}` is already declared in {} (line {}: from \"{}\") — nothing was downloaded or "
                    "changed; edit the existing line on purpose\n", proven_arg_cstr(name), proven_arg_cstr(pkg.path), PROVEN_ARG((unsigned)ex->line), proven_arg_cstr(ex->source));
            return 1;
        }
        if (strcmp(g_cfg.policy, "local-only") == 0) {
            low_fpf(low_stderr(), "lowentc add: E-POLICY-LOCAL: `{}` is a URL and the policy is local-only (lowpm.local / ~/.lowent/config) — "
                    "nothing was downloaded. Vendor the file and add its path, or change the policy on purpose\n", proven_arg_cstr(source));
            return 1;
        }
        bool tty = isatty(0) != 0;
        if (!hexarg[0] && !tty) {
            low_fpf(low_stderr(), "lowentc add: a URL dependency is recorded with its content hash, and the FIRST hash is a person's "
                    "decision — there is no terminal to ask on, so nothing was downloaded. Give the hash you already have:\n");
            add_usage();
            return 2;
        }
        char cp[600];
        if (hexarg[0]) {
            if (!cache_fetch(name, source, hexarg, cp)) return 1;   // 미러 · 원본 · 해시 대조 — 맞는 바이트만 캐시에 든다
            low_bfmt(hex, sizeof hex, "{}", proven_arg_cstr(hexarg));
        } else {
            const char *home = getenv("HOME");
            if (!home) { low_fpf(low_stderr(), "E-PKG-FETCH: no HOME — nowhere to keep the content cache\n"); return 1; }
            char base[600], tmp[700];
            low_bfmt(base, sizeof base, "{}/.lowent", proven_arg_cstr(home)); mkdir(base, 0755);
            low_bfmt(base, sizeof base, "{}/.lowent/cache", proven_arg_cstr(home)); mkdir(base, 0755);
            low_bfmt(tmp, sizeof tmp, "{}/.add.{}", proven_arg_cstr(base), PROVEN_ARG((int)getpid()));
            if (!fetch_url(source, tmp)) {
                remove(tmp);
                low_fpf(low_stderr(), "E-PKG-FETCH: cannot download `{}` from {} (curl/wget failed) — nothing was changed\n", proven_arg_cstr(name), proven_arg_cstr(source));
                return 1;
            }
            proven_byte_t *b = NULL; proven_size_t n = 0;
            if (!read_file(tmp, &b, &n)) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: downloaded but cannot read {}\n", proven_arg_cstr(tmp)); return 1; }
            hash_hex(b, n, hex);
            char mn[64] = { 0 };
            bool hasmod = mod_name_of(b, n, mn, sizeof mn);
            low_free(b);
            if (!hasmod || strcmp(mn, name) != 0) {
                remove(tmp);
                low_fpf(low_stderr(), "lowentc add: E-ADD-NAME: {} declares {}{}{} — you asked for `{}`. Nothing was recorded\n", proven_arg_cstr(source),
                        proven_arg_cstr(hasmod ? "`module " : "no module"), proven_arg_cstr(hasmod ? mn : ""), proven_arg_cstr(hasmod ? "`" : ""), proven_arg_cstr(name));
                return 1;
            }
            low_fpf(low_stderr(), "  name    {}\n  source  {}\n  BLAKE3  {}\n"
                    "  This is the first time this content is pinned: nothing yet says who published it — only that these are the bytes the\n"
                    "  server sent now. Record it in {}? [y/N] ", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path));
            low_flush_std();
            char ans[16]; size_t an = 0; char c;
            while (low_stdin_read(&c, 1) == 1 && c != '\n') if (an + 1 < sizeof ans) ans[an++] = c;
            ans[an] = 0;
            if (!(strcmp(ans, "y") == 0 || strcmp(ans, "Y") == 0 || strcmp(ans, "yes") == 0)) {
                remove(tmp);
                low_fpf(low_stderr(), "\nlowentc add: not recorded — {} and the lock file are unchanged\n", proven_arg_cstr(pkg.path));
                return 1;
            }
            low_bfmt(cp, sizeof cp, "{}/{}.low", proven_arg_cstr(base), proven_arg_cstr(hex));
            if (file_exists(cp)) remove(tmp);   // 내용 주소 — 같은 이름이면 같은 바이트다
            else if (rename(tmp, cp) != 0) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: cannot place {} into the cache\n", proven_arg_cstr(name)); return 1; }
        }
        // 받은 (확인한) 바이트의 모듈 이름 — `--hash` 길도 같은 질문을 한다
        proven_byte_t *cb = NULL; proven_size_t cn = 0; char mn[64] = { 0 };
        if (!read_file(cp, &cb, &cn)) { low_fpf(low_stderr(), "E-PKG-FETCH: cannot read {}\n", proven_arg_cstr(cp)); return 1; }
        bool hasmod = mod_name_of(cb, cn, mn, sizeof mn);
        low_free(cb);
        if (!hasmod || strcmp(mn, name) != 0) {
            low_fpf(low_stderr(), "lowentc add: E-ADD-NAME: {} declares {}{}{} — you asked for `{}`. Nothing was recorded\n", proven_arg_cstr(source),
                    proven_arg_cstr(hasmod ? "`module " : "no module"), proven_arg_cstr(hasmod ? mn : ""), proven_arg_cstr(hasmod ? "`" : ""), proven_arg_cstr(name));
            return 1;
        }
        if (!policy_sig_ok(name, source, cp)) return 1;
    }
    int w = add_write(pkg.path, pkg.dir, name, source, hex);
    if (w == 3) { low_pf("{} is already declared from \"{}\" (pinned {:.12}…) in {} — nothing to add\n", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path)); return 0; }
    if (w != 0) return 1;
    low_pf("added {} from \"{}\" (pinned {:.12}…) to {}\n", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path));
    return 0;
}

// ★ 사용법 — 기능만이 아니라 **읽는 곳**(환경변수·파일 위치·외부 도구)도 전부 말한다.
//   도구가 무엇을 참조하는지 말하지 않으면 사용자는 동작을 재현할 수도 감사할 수도 없다.
static void print_usage(const char *argv0) {
    low_fpf(low_stderr(),
        "usage: {} <mode> [options] <file.low>… [args…]\n"
        "\n  서브커맨드 (RFC-0033 — 같은 일의 짧은 이름; 플래그 언어도 그대로 산다)\n"
        "    check · test · doc · fmt · ir · lock   = 아래 같은 이름의 플래그\n"
        "    run [entry] [args…]    엔트리를 VM 으로 돌린다 (생략 = pkg.low entry → src/main.low)\n"
        "    build [entry] [--target T --config F] [--pad-branches]  네이티브 실행파일 (emit-c → cc, out/<이름>;\n"
        "                           증분 = 방출된 C 의 내용해시 캐시 ~/.lowent/cache/build/;\n"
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
        "    --test               `test` 블록을 돌린다\n"
        "    --fmt                정규형으로 찍는다 (괄호 = 렌더링 계층, RFC-0046 R5)\n"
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
        "    --emit-h | --emit-ld | --emit-db | --emit-ledger | --emit-rvsdg | --no-rvsdg | --no-fast | --no-elemsl | --no-carry | --conc-t0 | --no-main | --why-slow | --emit-kinds | --zones  (C 방출 곁가지)\n"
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
static void low_print128(proven_u64 lo, proven_u64 hi, bool sgnd) {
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
static int run_arg_take(const char *tok, const char *run_op,
                        proven_i64 *run_args, proven_size_t *nrun_args,
                        low_ir_arg_t *shaped, proven_size_t *nshaped, bool *any_bracket,
                        const char **rawargs, proven_size_t *nraw, proven_u8 (*sbufs)[8192]) {
    // ★ D2′ — 엔트리 실행(`--run main`)의 나머지 CLI 는 **프로그램 인자 원문**이다.
    //   다른 op 의 --run 인자 규칙(숫자·[슬라이스])은 그대로 둔다 — main 만 소비한다.
    if (strcmp(run_op, "main") == 0 && (*nraw) < 64) {
        rawargs[(*nraw)++] = tok;
        return 0;
    }
    // ★★★★ **`@파일` — 배열 인자를 파일에서 읽는다** (X-0034 ⓑ, 소유자 선택 2026-09-19).
    //   브래킷 인자는 정적 칸(8192 B)에 담겨 **1024 조각**이 상한이었고, 그 벽이
    //   라이브러리의 자리 배치를 바꾸고 있었다 — `lib/p256.low` 의 머리글이 적어 둔 그대로다
    //   (*"처음엔 1400 을 요구했는데 그러면 --run 의 배열 인자 상한을 넘어 시험이 못 돈다"*).
    //   ⇒ 도구가 못 재서 코드를 줄이는 일을 끝낸다. 파일의 **바이트 그대로**가 조각이 된다.
    //   ☞ 자르지 않는다: 못 읽거나 너무 크면 **말하고 멈춘다**.
    if (tok[0] == '@' && tok[1] && (*nshaped) < LOW_HDR_MAXP) {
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
        (*any_bracket) = true;
        shaped[(*nshaped)++] = (low_ir_arg_t){ .is_slice = true, .bytes = ab, .n = (proven_size_t)alen };
        return 0;
    }
    if (tok[0] == '[' && (*nshaped) < LOW_HDR_MAXP) {
        (*any_bracket) = true;
        proven_size_t k = (*nshaped), n = 0;
        bool over = false;
        for (const char *p = tok + 1; *p && *p != ']'; ) {
            if (*p == ',' || *p == ' ') { p++; continue; }
            char *e = NULL; long long v = strtoll(p, &e, 10);
            if (e == p) break;
            // ★★★ **조용히 자르지 않는다.** 전에는 `n < 8192` 를 루프 조건에 두어
            //   8192 바이트를 넘는 배열이 **말 없이 잘렸다** — 12000 을 주면 1024 개
            //   u64 가 들어오고, 프로그램은 *"버퍼가 짧다"* 며 0 을 답했다.
            //   그 0 을 보고 사람은 **자기 코드를 뒤진다.** 자름은 도구가 말해야 한다.
            if (n >= sizeof sbufs[0]) { over = true; break; }
            sbufs[k][n++] = (proven_u8)v; p = e;
        }
        if (over) {
            low_fpf(low_stderr(),
                    "E-CLI-ARGTOOBIG: this `[...]` argument has more than {} elements — "
                    "refusing rather than truncating (a silently short slice makes the "
                    "program answer \"buffer too small\" and sends you hunting in your own "
                    "code). Split the run, or raise the limit in impl/src/main.c.\n",
                    PROVEN_ARG((size_t)(sizeof sbufs[0])));
            return 2;
        }

        shaped[(*nshaped)++] = (low_ir_arg_t){ .is_slice = true, .bytes = sbufs[k], .n = n };
        return 0;
    }
    // ★ f64 인자. 예전엔 `.` 이 있어야만 부동소수로 봤다 — 그래서 **`1e10` 은
    //   파일 이름으로 읽혔고**(VM), 네이티브는 그것을 **조용히 1 로** 읽었다
    //   (strtoll 이 앞 글자만 먹는다). **같은 인자, 두 해석.** 차등 퍼저가 찾았다.
    //   ⇒ 규칙: **부동 읽기가 토큰을 끝까지 먹으면** 부동소수다(`.` 이든 지수든).
    //   ★ 2026-11-02 (W-20261102-1435) — 그 읽기가 proven 의 것이다(`run_arg_float`). 앞의 공백은 받지 않고 f64 를 넘으면 받지 않는다
    //     — 둘 다 전에는 strtod 가 받았다(넘침은 조용히 inf). 네이티브 머리말이 같은 규칙을 쓴다(low_cbe_prelude.c `lw_arg_float`).
    double dv;
    if ((*nshaped) < LOW_HDR_MAXP && tok[0] &&
             run_arg_looks_float(tok) && run_arg_float(tok, &dv)) {
        proven_i64 bits; memcpy(&bits, &dv, 8);
        shaped[(*nshaped)++] = (low_ir_arg_t){ .is_flt = true, .v = bits };
        (*any_bracket) = true;   // 모양 있는 매핑으로 간다(평평한 매핑은 정수만 안다)
        return 0;
    }
    if ((*nrun_args) < 64 &&
             strspn(tok, "-0123456789") == strlen(tok) && tok[0]) {
        // ★★★★ **u64 의 위쪽 절반도 인자다** (결함 노트 #19·#69, 2026-09-16).
        //   `strtoll` 은 18446744073709551615 를 **9223372036854775807 로 잘라** 넣었다 —
        //   조용히 다른 수를 준 것이고, 표시까지 그 잘린 수였다. 부호 없는 글자에는
        //   `strtoull` 을 쓰고 **비트 그대로** 싣는다(안쪽은 64 비트 두 해석을 같이 쓴다).
        proven_i64 av;
        if (tok[0] != '-') av = (proven_i64)strtoull(tok, NULL, 10);
        else                   av = (proven_i64)strtoll(tok, NULL, 10);
        run_args[(*nrun_args)++] = av;
        proven_u64 lo_ = 0, hi_ = 0; bool ng_ = false;
        int pr_ = low_parse128(tok, &lo_, &hi_, &ng_);   // ★ RFC-0151 §9.4.1 — 128 비트 매개변수가 읽는다
        if ((*nshaped) < LOW_HDR_MAXP)
            shaped[(*nshaped)++] = (low_ir_arg_t){ .is_slice = false, .v = av, .vlo = lo_, .vhi = hi_,
                                                   .wide = (proven_u8)(pr_ == 2 ? 0 : 1 | (ng_ ? 2 : 0) | (pr_ == 1 ? 4 : 0)) };
        return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    // `--lex <파일>` — 그 파일 하나의 토큰만 찍는다(의존을 찾지 않는다). 글자만 보는 도구(옮김 스크립트 · 편집기)가 쓴다.
    if (argc == 3 && strcmp(argv[1], "--lex") == 0) {
        proven_byte_t *lbuf = NULL; proven_size_t llen = 0;
        if (!read_file(argv[2], &lbuf, &llen)) { low_fpf(low_stderr(), "lowentc: cannot read '{}'\n", proven_arg_cstr(argv[2])); return 1; }
        low_lex_result_t llx = low_lex(lw_heap(), (proven_u8str_view_t){ .ptr = lbuf, .size = llen });
        dump_tokens(&llx);
        return 0;
    }

    atexit(low_hwm_dump);   // ★ 고정 표의 최고수위 — `LOW_HWM=1` 일 때만 찍는다
    low_ir_set_include_reader(inc_reader);   // ★ RFC-0015 §6.4 · §8-3 — `include_text` 는 앞단이 읽는다(폴더 · 잠금 파일)
    // ── 서브커맨드 번역 (RFC-0033 D6) — 플래그 언어는 그대로 살아 있다(스크립트·골든 호환) ──
    static char *xargv[80]; int xargc = 0;
    if (argc >= 2 && argv[1][0] != '-') {
        const char *fl = sub_flag(argv[1]);
        if (fl) argv[1] = (char *)fl;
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
            xargv[xargc++] = argv[0];
            // ★ RFC-0152 §8-12 — 최상위 매니페스트의 조각 폭(명령줄의 `--limb-bits` 가 뒤에 오면 그것이 덮는다)
            if (pk.found && pk.limb_bits[0]) { xargv[xargc++] = (char *)"--limb-bits"; xargv[xargc++] = pk.limb_bits; }
            if (pk.found && pk.comptime_steps[0]) { xargv[xargc++] = (char *)"--comptime-steps"; xargv[xargc++] = pk.comptime_steps; }
            xargv[xargc++] = (char *)"--run"; xargv[xargc++] = (char *)"main";
            xargv[xargc++] = entry;
            for (int q = earg ? 3 : 2; q < argc && xargc < 79; q++) xargv[xargc++] = argv[q];
            xargv[xargc] = NULL;
            argv = xargv; argc = xargc;
        }
    }
    bool want_migrate = false;   // RFC-0141 — 옛 철자를 새 철자로 옮겨 찍는다
    bool want_tokens = false, want_cst = false, want_fmt = false, want_check = false, want_doc = false,
         want_ir = false, want_emitc = false;
    // ★★ **모듈 링크** — S5 코어의 마지막 벽.
    //   지금까지 파일 **하나**만 받았다. 그래서 `use <mod>` 가 아무것과도 대조되지 않았고
    //   (W-NOT-YET 가 정직하게 그렇게 말했다), `tests` 절이 다른 파일의 op 을 걸 수도 없었다.
    //   이제 여러 .low 를 **하나의 컴파일 단위**로 잇는다: 파일마다 렉스·파스하고
    //   **폼 배열을 합친다.** 이름은 단위 전체에서 보인다.
    #define MAX_FILES 32
    const char *paths[MAX_FILES]; int npaths = 0;
    bool want_lock_write = false, want_why = false, want_emith = false, want_emitld = false, want_kinds = false;
    bool want_emitdb = false;
    bool want_emitproof = false;
    bool want_emitledger = false;
    bool want_emitrvsdg = false;
    bool want_emitevents = false;
    const char *doc_out = NULL, *run_op = NULL;
    bool run_batch = false;       // ★ `--run-batch` — 표준 입력의 줄마다 `--run` 한 번(RFC-0146)
    double batch_limit_s = 0;     //   한 줄의 시간 한도(초) — 0 이면 없다
    bool run_unchecked = false;   // ★ `--unchecked` — 거절당한 단위를 일부러 돌린다(오라클 픽스처)
    bool run_refused = false;     // ★ 검사가 거절했다 — 돌리지 않는다
    bool want_test = false, want_ops = false, want_nest = false, want_flat = false;
    // ★★★★★ RFC-0120 §5.2-12 — **못 보는 구역은 보이게 둔다.** 흡수한 자리를 한 줄씩 낸다.
    bool want_absorbs = false;
    bool want_zones = false;
    bool want_erasure = false;   // RFC-0053 §8-9 — def 마다의 지우기 계수
    proven_i64 run_args[64]; proven_size_t nrun_args = 0;
    // ★ 모양 있는 인자 — `[a,b,c]` 는 **슬라이스 하나**다. 하나라도 있으면 모양 있는 매핑을
    //   쓴다(슬라이스가 둘인 op 도 실행할 수 있다). 없으면 옛 평평한 매핑 그대로다.
    // ★★★ **여기 16 은 파라미터 한도의 낡은 사본이었다** (WO-0207). `--run` 이 인자를 담는 칸이
    //   16 이라, 파라미터가 그보다 많은 op 은 **부를 수가 없었다**(`E-VM-ARITY`) — 한도를 32 로
    //   올려 놓고 그것을 시험할 길이 없던 셈이다. 차등 퍼저가 «닿을 수 없는 op» 으로 신고해 드러났다.
    //   ☞ *한도를 올릴 때는 그 한도를 **쓰는** 길도 함께 봐야 한다.*
    low_ir_arg_t shaped[LOW_HDR_MAXP]; proven_size_t nshaped = 0; bool any_bracket = false;
    const char *rawargs[64]; proven_size_t nraw = 0;   // ★ D2′ — 엔트리 실행용 원문 인자
    // ★ 브래킷 인자 상한 — 256 바이트였다. `slice u64` 는 8 바이트가 한 원소라 **32 원소**가
    //   상한이었고, 스크래치를 명령 수에 비례해 받는 op(regex 의 캡처 슬롯 ni×16)은 그 벽에
    //   막혀 **CLI 로 시험할 수가 없었다.** 도구가 못 재는 것은 아무도 안 재게 된다(교훈 4).
    static proven_u8 sbufs[16][8192];
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-t") == 0) want_tokens = true;
        else if (strcmp(argv[i], "--cst") == 0) want_cst = true;
        else if (strcmp(argv[i], "--fmt") == 0) want_fmt = true;
        else if (strcmp(argv[i], "--migrate") == 0) {
            // ★ RFC-0142 (1.8) — `--migrate` 는 1.6 의 글을 1.7 로 옮기던 스위치다. 그 결과는 이제 한 판 전의 글이라 이 도구가 읽지 않는다.
            //   조용히 옛 글을 내는 것보다 물러났다고 말하는 편이 낫다(1.6 → 1.7 은 lowentc 1.7.0 이, 1.7 → 1.8 은 옮김 도구가 한다).
            low_fpf(low_stderr(), "lowentc: `--migrate` is retired — it moved 1.6 text to 1.7, and 1.7 is no longer what this compiler reads.\n"
                            "  1.6 → 1.7: run `lowentc --migrate` of release 1.7.0.  1.7 → 1.8: the migration tool in the repository (RFC-0142).\n");
            return 2;
        }
        else if (strcmp(argv[i], "--check") == 0) want_check = true;
        else if (strcmp(argv[i], "--stack-report") == 0) { want_check = true; low_check_set_stack_report(true); low_ir_set_pool_report(true); g_stack_report_on = true; }   // RFC-0135 S3
        else if (strcmp(argv[i], "--diag-json") == 0) g_diag_json = true;
        // ★ RFC-0150 §8-9 (2026-10-22) — 첫 파일의 **글**을 표준 입력에서 받는다. 경로는 그대로 그 파일이 사는 자리라 의존은 거기서 찾는다.
        //   편집기(lowent-lsp)가 저장하지 않은 글 — 고치기 제안을 적용해 본 글 — 을 그 자리에서 검사하려고 둔다.
        else if (strcmp(argv[i], "--text-stdin") == 0) g_text_stdin = true;
        else if (strcmp(argv[i], "--doc") == 0) want_doc = true;
        else if (strcmp(argv[i], "--doc-out") == 0 && i + 1 < argc) { want_doc = true; doc_out = argv[++i]; }
        // ★★★ `--config <file>` — **해결본**(RFC-0036 D5: `lowent.config`, 생성물·기계 소유).
        //   평평한 `name value` 줄들이다. 손잡이는 프로그램이 **선언**하고(`build option …`),
        //   값은 **여기서** 고른다. 그리고 `config <name>` 이 그것을 comptime 상수로 읽는다.
        else if (strcmp(argv[i], "--lock") == 0 && i + 1 < argc) lock_load(argv[++i]);
        else if (strcmp(argv[i], "--lock-write") == 0) want_lock_write = true;
        else if (strcmp(argv[i], "--pkg") == 0 && i + 1 < argc) g_pkg_path = argv[++i];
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
        else if (strcmp(argv[i], "--why-slow") == 0) { want_why = true; want_emitc = true; }
        else if (strcmp(argv[i], "--emit-kinds") == 0) { want_kinds = true; want_emitc = true; }   // ★ B1-6 — 종류의 자료(새 뒤끝이 읽는다)
        else if (strcmp(argv[i], "--no-main") == 0) low_cbe_set_no_main(true);
        else if (strcmp(argv[i], "--emit-h") == 0) { want_emith = true; want_emitc = true; }
        // ★★★ **`--emit-ld`** — 이 프로그램을 링크하려면 무엇이 필요한가 (2026-07-20).
        //   ☞ 전엔 언어가 그것을 **말할 수 없었고**, 골든이 `-lm` 을 37 곳에서 손으로 붙였다.
        //     손으로 적은 것은 곧 **두 번째 표현**이고 갈린다 — `--emit-h` 를 도구가 내게
        //     만든 것과 **같은 논증**이다(교훈 7).
        //   ⇒ `cc $(lowentc --emit-ld f.low) …` 로 쓴다.
        else if (strcmp(argv[i], "--emit-ld") == 0) { want_emitld = true; want_emitc = true; }
        // ★★★ `--emit-db` — 내용주소 해시를 사이드파일로 (RFC-0012). 증분 빌드의 **전제**다.
        else if (strcmp(argv[i], "--emit-db") == 0) { want_emitdb = true; want_emitc = true; }
        // ★★★ `--emit-proof` — **증명 운반 검사**(RFC-0086). 지운 검사마다 규칙 id 와 그 규칙이
        //   쓴 수를 낸다. 신뢰 대상을 *분석기 수천 줄* 에서 *독립 검증기 수백 줄* 로 줄인다.
        else if (strcmp(argv[i], "--emit-proof") == 0) { want_emitproof = true; }
        // ★★★ `--emit-ledger` — 검사 원장(RFC-0162 §8-6 · 162-Q6). 요약 해시 + 검사 자리 + 규칙을 한 줄씩 낸다.
        else if (strcmp(argv[i], "--emit-ledger") == 0) { want_emitledger = true; }
        else if (strcmp(argv[i], "--emit-rvsdg") == 0) { want_emitrvsdg = true; }
        // ★★★ `--emit-events` — **모델의 입력을 IR 에서 뽑는다**(16장 ⑥′). 차용 이벤트를 낸다.
        //   유계 전수 모델 체크는 **합성한** 열을 돌린다 ⇒ 진짜 프로그램의 열을 같은 모델에
        //   먹이면 모델↔구현 간극이 **이 방출 함수 하나**로 줄어든다.
        else if (strcmp(argv[i], "--emit-events") == 0) { want_emitevents = true; }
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
        else if (strcmp(argv[i], "--ir") == 0) want_ir = true;
        else if (strcmp(argv[i], "--emit-c") == 0) want_emitc = true;
        else if (strcmp(argv[i], "--run") == 0 && i + 1 < argc) run_op = argv[++i];
        // ★ `--run-batch` — **한 번 번역하고 여러 번 돌린다** (RFC-0146). 표준 입력의 한 줄이 `--run` 한 번이다
        //   (`<op> <인자>…`). 줄마다 프로세스를 갈라(fork) 돌리므로 한 줄이 남긴 것은 다음 줄에 닿지 않는다.
        else if (strcmp(argv[i], "--run-batch") == 0) run_batch = true;
        else if (strcmp(argv[i], "--batch-limit") == 0 && i + 1 < argc) batch_limit_s = proven_strtod(argv[++i], NULL);
        else if (strcmp(argv[i], "--unchecked") == 0) run_unchecked = true;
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
        else if (strcmp(argv[i], "--test") == 0) want_test = true;
        else if (strcmp(argv[i], "--ops") == 0) want_ops = true;
        // ★ RFC-0054 §8-6 (2026-10-24 소유자 «나무 + 축 값» — «도구가 펼친 값을 보여 준다») — 대상 나무와 마디마다 펼친 값을 낸다.
        else if (strcmp(argv[i], "--targets") == 0) { low_ir_print_targets(low_stdout()); return 0; }
        else if (strcmp(argv[i], "--absorbs") == 0) want_absorbs = true;
        else if (strcmp(argv[i], "--zones") == 0) want_zones = true;
        // ★ **def 마다의 지우기 계수** (RFC-0053 §8-9). `--ir` 의 사람 읽는 요약은
        //   파일 합계인데, `--ir` 은 딸려온 모듈까지 낮추므로 그 합계는 **수입-가중**이다
        //   (공유 라이브러리가 소비자 수만큼 다시 세어진다). 세는 쪽이 def 해시로 중복을
        //   없앨 수 있게, 한 줄에 하나씩 기계가 읽는 모양으로 낸다.
        else if (strcmp(argv[i], "--erasure") == 0) { want_erasure = true; want_ir = true; }
        // ★ arity 단일화의 **대조 스위치**. 나무를 세운 뒤 IR 을 내면 def 해시가
        //   **한 비트도 달라선 안 된다**(RFC-0012 내용주소화). 골든이 매번 그것을 잰다.
        else if (strcmp(argv[i], "--nest") == 0) want_nest = true;
        // ★ 나무를 **끈다** — 대조용. 세 오라클(해시·진단·런타임)이 이 둘을 매번 맞대 본다.
        else if (strcmp(argv[i], "--flat") == 0) want_flat = true;
        else if (run_op && npaths &&
                 ({ int t_ = run_arg_take(argv[i], run_op, run_args, &nrun_args, shaped, &nshaped, &any_bracket,
                                          rawargs, &nraw, sbufs);
                    if (t_ == 2) return 2;
                    t_ == 0; })) { }
        else if (npaths < MAX_FILES) paths[npaths++] = argv[i];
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
    const char *path = npaths ? paths[0] : NULL;
    // ★★ RFC-0149 §6.14 — 번역까지만 재는 대상(`word16`)은 내지도 돌리지도 않는다. 잰 적 없는 폭의 C 나 답을 내는 것보다 거절이 낫다.
    if (low_ir_target()->check_only && (want_emitc || run_op || run_batch || want_test || want_ir || want_emitproof || want_emitledger || want_emitevents)) {
        low_fpf(low_stderr(), "E-CLI-TARGET: `{}` is a check-only target — `--check` translates and checks a text at that address width, "
                        "but nothing is emitted or run for it (no machine of that width has been measured).\n", proven_arg_cstr(low_ir_target()->name));
        return 2;
    }
    if (!path) {
        low_fpf(low_stderr(), "lowentc {} — the Lowent compiler (VM + C back end) — on {}\n",
                proven_arg_cstr(LOW_VERSION), proven_arg_cstr(PROVEN_VERSION_STRING));
        // ★ 사용법이 **가진 기능의 절반을 안 적고 있었다**(`--emit-c`·`--config`·`--lock`·`--ops`).
        //   도구가 자기가 할 수 있는 일을 말하지 않으면, 그 기능은 **없는 것과 같다** —
        //   그리고 아무도 그것을 재지 않는다(교훈 4: 도구가 표현 못 하는 것은 아무도 실행하지 않는다).
        //   같은 논증이 **읽는 곳**에도 선다: 도구가 어떤 환경변수·파일 위치를 참조하는지
        //   말하지 않으면, 사용자는 도구의 동작을 재현할 수도 감사할 수도 없다.
        print_usage(argv[0]);
        return 2;
    }

    proven_allocator_t heap = lw_heap();
    proven_byte_t *bufs[MAX_FILES] = { 0 };
    proven_size_t lens[MAX_FILES] = { 0 };
    proven_size_t total = 0;
    for (int fi = 0; fi < npaths; fi++) {
        if (fi == 0 && g_text_stdin) {
            proven_size_t cap = 1 << 16, blen = 0;
            proven_byte_t *b = low_alloc(cap);
            for (size_t got; b && (got = low_stdin_read(b + blen, cap - blen - 1)) > 0; ) {   // ★ proven 의 stdin 읽기 도구
                blen += got;
                if (cap - blen < 2) { proven_byte_t *nb = low_realloc(b, cap, cap * 2); if (!nb) { low_free(b); b = NULL; break; } b = nb; cap *= 2; }
            }
            if (!b) { low_fpf(low_stderr(), "lowentc: out of memory reading the text from standard input\n"); return 1; }
            b[blen] = 0;
            bufs[0] = b; lens[0] = blen; total += blen;
            continue;
        }
        if (!read_file(paths[fi], &bufs[fi], &lens[fi])) {
            low_fpf(low_stderr(), "lowentc: cannot read '{}'\n", proven_arg_cstr(paths[fi]));
            return 1;
        }
        total += lens[fi];
    }
    // ── **pkg.low 매니페스트** (RFC-0032/0033 · 2A) — 첫 파일의 dir 에서 위로 걸어 찾는다. ──
    //   찾으면: ① 옆의 pkg.lock 을 자동 로드(--lock 이 이기고) ② from-생략 2계층(선언 의존)의
    //   근거가 되고 ③ --lock-write 가 pkg.lock **파일**을 쓴다.
    low_pkg_t pkg = { 0 };
    cfg_load();   // 2D: CLI > 프로젝트(lowpm.local) > 사용자(~/.lowent/config) > 전역(<install>/config)
    {
        char sdir[512];
        if (g_pkg_path) {
            low_bfmt(pkg.path, sizeof pkg.path, "{}", proven_arg_cstr(g_pkg_path));
            low_bfmt(pkg.dir, sizeof pkg.dir, "{}", proven_arg_cstr(g_pkg_path));
            char *sl = strrchr(pkg.dir, '/');
            if (sl) *sl = 0; else low_bfmt(pkg.dir, sizeof pkg.dir, ".");
            pkg.found = true;
        } else {
            low_bfmt(sdir, sizeof sdir, "{}", proven_arg_cstr(path));
            char *sl = strrchr(sdir, '/');
            if (sl) *sl = 0; else low_bfmt(sdir, sizeof sdir, ".");
            (void)low_pkg_find(sdir, &pkg);
        }
        if (pkg.found) {
            char perr[512];
            if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
            if (!g_have_lock && !want_lock_write) {
                char lp[600]; low_bfmt(lp, sizeof lp, "{}/pkg.lock", proven_arg_cstr(pkg.dir));
                if (low_file_readable(lp)) lock_load(lp);   // ★ W-20261113-1122 — proven 의 파일 읽기
            }
            // ★ --lock-write: 매니페스트가 **의존을 선언할 때만** pkg.lock 파일을 쓴다 —
            //   락은 의존 선언의 그림자다. 정체만 적은 매니페스트(이 저장소의 루트 pkg.low 같은)
            //   옆에 락을 만들면, 발견 걷기가 그것을 **모든 하위 컴파일에** 자동 적용해 버린다.
            // ★ 2026-10-31 — `include_text` 의 파일도 적는다. 파일은 첫 항목을 적을 때 연다(lock_emit) — 적을 것이 없으면 만들지 않는다.
            if (want_lock_write) low_bfmt(g_lock_path, sizeof g_lock_path, "{}/pkg.lock", proven_arg_cstr(pkg.dir));
            if (!realpath(pkg.dir, g_pkg_real)) g_pkg_real[0] = 0;
        }
    }

    // ★★★ **`use … from "…"` 를 실제로 로드한다** (RFC-0032 D3) — 그리고 **해시로 고정한다**(D4).
    //   지금까지 `use` 는 **같은 CLI 에 준 파일들** 안에서만 풀렸다. 즉 의존을 **소스가 말하지
    //   못했다** — 빌드 명령이 말했다. 이제 **프로그램이 자기 의존을 말하고**, 도구가 그것을
    //   따라가서 **내용을 확인한다.**
    {
        static char dnames[MAX_DEPS_PER_FILE][64], dpaths[MAX_DEPS_PER_FILE][256];
        static bool std_origin[MAX_FILES] = { false };   // 이 파일이 예약(std)에서 왔는가 — 전이 의존까지 락 제외
        int scanned = 0;
        while (scanned < npaths) {
            int fi = scanned++;
            int dtotal = 0;
            int nd = deps_of(heap, bufs[fi], lens[fi], dnames, dpaths, MAX_DEPS_PER_FILE, &dtotal);
            // ★★★ **자르지 않는다 — 말한다** (REQ-0012). 전에는 열일곱 번째 `use` 부터 **로드가
            //   안 됐고**, 그 파일의 틀린 몸통은 검사되지 않은 채 `--check` 가 초록으로 끝났다.
            if (dtotal > nd) {
                low_fpf(low_stderr(), "E-DEP-LIMIT: `{}` declares {} dependencies and this tool loads {} "
                        "per file. Loading only part of them would type-check only part of the "
                        "program and still report success — so it refuses instead. Split the file, "
                        "or raise MAX_DEPS_PER_FILE and say why\n", proven_arg_cstr(paths[fi]), PROVEN_ARG((int)(dtotal)), PROVEN_ARG((int)(nd)));
                return 1;
            }
            for (int d = 0; d < nd; d++) {
                // ★ 단위 전체의 파일 수도 같은 규율이다: 넘치면 **거절한다**(조용히 빼지 않는다).
                if (npaths >= MAX_FILES) {
                    low_fpf(low_stderr(), "E-DEP-LIMIT: this compilation unit reaches {} files, which is "
                            "all the tool carries — the rest would be left out and the missing code "
                            "would go unchecked. Refusing is the honest answer\n", PROVEN_ARG((int)(MAX_FILES)));
                    return 1;
                }
                // ★★★ **의존 경로는 그것을 선언한 파일 기준이다.**
                //   CWD 기준이면 **어디서 컴파일하느냐에 따라 프로그램의 뜻이 달라진다** —
                //   같은 소스가 두 가지를 뜻하게 된다. (그리고 실제로 그랬다: 저장소 루트에서
                //   부르면 의존을 못 찾았다. 정규식-렉싱 게이트가 그것을 잡았다.)
                // ★ 2026-11-25 (X-0092 · `make asan`) — 전엔 `[16]` 이었다. 한 파일의 의존은 MAX_DEPS_PER_FILE(32)까지 받으므로
                //   열일곱 번째 `use` 가 이 표 끝을 넘어 옆 전역(`loaded`)을 덮었다(ASan global-buffer-overflow, 골든 안에서).
                static char resolved[MAX_DEPS_PER_FILE][512];
                const char *base = paths[fi];
                const low_pkg_dep_t *mdep = NULL;   // 매니페스트 선언 의존으로 해소됐는가 (해시 핀)
                bool via_std = std_origin[fi];      // 예약(std) 해소 — 신뢰 뿌리는 설치다, 프로젝트 락이 아니다
                const low_pkg_dep_t *cdep = NULL; const std_mod_t *cstd = NULL;
                use_kind_t uk = use_classify(argv[0], base, dnames[d], dpaths[d], pkg.found ? &pkg : NULL, resolved[d], &cdep, &cstd, false);
                if (uk == USE_ERR) return 1;
                if (uk == USE_NONE) continue;   // 미해소 — 단위 안에 있거나(W 불요) 밖이면 W-USE-EXTERNAL 이 말한다
                if (uk == USE_STD) via_std = true;
                if (uk == USE_MANIFEST) {
                    mdep = cdep;
                    if (is_url(mdep->source)) {
                        // ★ 정책(2D · RFC-0033 D8): local-only 는 네트워크 자체를 거절한다.
                        if (strcmp(g_cfg.policy, "local-only") == 0) {
                            low_fpf(low_stderr(), "E-POLICY-LOCAL: dependency `{}` points at a URL ({}) but "
                                    "the policy is local-only (lowpm.local / ~/.lowent/config) — vendor "
                                    "the file, or change the policy on purpose\n", proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source));
                            return 1;
                        }
                        // ★ URL 은 **핀 없이는 안 받는다** — 핀 없는 다운로드는 "오늘 서버가
                        //   준 것"을 믿는 것이다. 핀이 있으면 content-addressed 캐시가 산다.
                        if (!mdep->hash[0]) {
                            low_fpf(low_stderr(), "E-DEP-UNPINNED-URL: dependency `{}` points at a URL ({}) "
                                    "with NO hash pin — that would mean trusting whatever the server "
                                    "sends today. Run `lowentc fetch` to see the content hash, then "
                                    "pin it: `use {} from \"{}\" hash \"<hex>\" .` (RFC-0032 D4)\n",
                                    proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source), proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source));
                            return 1;
                        }
                        char cp[600];
                        if (!cache_fetch(dnames[d], mdep->source, mdep->hash, cp)) return 1;
                        if (!policy_sig_ok(dnames[d], mdep->source, cp)) return 1;
                        low_bfmt(resolved[d], sizeof resolved[d], "{}", proven_arg_cstr(cp));
                    }
                }
                char *dp = resolved[d];
                bool dup = false;
                for (int q = 0; q < npaths; q++) if (strcmp(paths[q], dp) == 0) dup = true;
                if (dup) continue;
                proven_byte_t *db = NULL; proven_size_t dl = 0;
                if (!read_file(dp, &db, &dl)) {
                    if (want_migrate) continue;   // 옮기기는 이 파일의 글자만 본다 — 의존이 없어도 옮긴다
                    low_fpf(low_stderr(), "E-DEP-MISSING: `use {} from \"{}\"` — cannot read that source. "
                            "A dependency the tool cannot see is a dependency nobody checked\n",
                            proven_arg_cstr(dnames[d]), proven_arg_cstr(dp));
                    return 1;
                }
                // ★ 매니페스트의 `hash "<hex>"` 핀 — lock 과 같은 계약, 선언 자리만 다르다.
                if (mdep && mdep->hash[0]) {
                    char hex[65];
                    hash_hex(db, dl, hex);
                    if (strcmp(hex, mdep->hash) != 0) {
                        low_fpf(low_stderr(), "E-DEP-HASH: dependency `{}` ({}) does NOT match the manifest pin.\n"
                                "  pinned  {}\n  actual  {}\n"
                                "  The manifest promised specific BYTES; these are different bytes.\n",
                                proven_arg_cstr(dnames[d]), proven_arg_cstr(dp), proven_arg_cstr(mdep->hash), proven_arg_cstr(hex));
                        return 1;
                    }
                }
                // ★ 예약(std) 모듈은 프로젝트 락의 대상이 아니다 — 신뢰 뿌리는 **설치 자체**다
                //   (2D: impl dir 고정/서명. 프로젝트 락에 std 를 적으면 도구 업그레이드마다
                //    모든 프로젝트의 락이 "변조" 로 붉어진다 — 락은 프로젝트의 의존만 세라).
                if (!via_std && !dep_verify(dnames[d], dp, db, dl, want_lock_write)) return 1;
                // ★★★ 경로는 **적재 파일별 안정 버퍼**에 산다. `resolved[d]` 를 그대로 가리키게
                //   했더니 — 다음 파일 스캔의 d=0 이 그 문자열을 **덮어썼고**, dup 검사가
                //   (같은 포인터끼리 비교돼) 전이 의존을 **조용히 건너뛰었다.** vec→alloc 같은
                //   2단 사슬이 파일 하나로는 안 드러나던 잠복 결함이다.
                // ★★★ **다이아몬드: 같은 모듈 이름이 다른 바이트로 두 번 들어온다** (2026-07-26).
                //
                //   `ext_a` 가 `base` v1 을, `ext_b` 가 `base` v2 를 부르면 한 단위에 `module base`
                //   가 둘 있게 된다. 전에는 그 결과가 **조용히 틀린 프로그램**이었다:
                //   `--check` 는 `E-NAME-DUP`(=*"네가 이름을 두 번 선언했다"*)이라 **엉뚱한 것을
                //   탓했고**, `--run` 은 **먼저 들어온 쪽으로 둘 다 묶어** 답을 냈다 —
                //   ext_b 는 자기가 v1 을 쓰고 있다는 것을 알 길이 없었다.
                //
                //   ★ 버전 통일(Cargo 식 그래프 해소)은 아직 없다. 그래서 **고르지 않는다** —
                //     고를 수 없을 때 하나를 조용히 고르는 것이 바로 그 조용한 오답이다.
                //     ⇒ **거절하고, 둘 다 이름을 말한다.** 없는 기능을 있는 척하지 않는다.
                //   ☞ 같은 **바이트**면 충돌이 아니다(같은 것을 두 경로로 벤더링한 흔한 경우) —
                //     그건 진짜 공유이고 조용히 합친다.
                bool same_bytes_already = false;   // ★ 같은 모듈·같은 바이트가 **이미 단위에 있다**
                {
                    char mn[64] = { 0 };
                    if (mod_name_of(db, dl, mn, sizeof mn) && mn[0]) {
                        for (int q = 0; q < npaths; q++) {
                            char pn[64] = { 0 };
                            if (!mod_name_of(bufs[q], lens[q], pn, sizeof pn)) continue;
                            if (strcmp(pn, mn) != 0) continue;
                            // ★★★★★ **같은 바이트 = 공유. 그러면 정말로 합쳐야 한다** (2026-08-07).
                            //   이 줄은 여태 **오류만 건너뛰고 파일은 그대로 또 실었다** — 주석은
                            //   *"조용히 합친다"* 라고 적어 두었는데 동작은 합치지 않았다.
                            //   ⇒ 같은 파일이 **두 철자**로 오면(내가 적은 경로 + 표준 위치에서
                            //     찾은 `…/impl/build/../../lib/alloc.low`) 아래 경로 문자열 dup
                            //     검사가 못 잡고, 모듈의 **모든 선언이 두 벌**이 됐다.
                            //   실측: `lib/alloc.low` 을 쓰는 모듈끼리 짝지으면 `E-NAME-DUP:
                            //     \`allocs\` (module) is declared twice` — 이름 충돌처럼 보이지만
                            //     **같은 파일을 두 번 읽은 것**이었다. 아픈 쌍 7 이 이 하나였다.
                            //   ☞ **약속을 적어 두고 지키지 않으면, 그 주석이 다음 사람을 속인다.**
                            if (lens[q] == dl && memcmp(bufs[q], db, dl) == 0) { same_bytes_already = true; break; }
                            char h1[65], h2[65];
                            hash_hex(bufs[q], lens[q], h1);
                            hash_hex(db, dl, h2);
                            low_fpf(low_stderr(),
                                "E-PKG-DIAMOND: module `{}` arrives TWICE with DIFFERENT bytes — the build "
                                "would have to pick one, and picking silently is how the wrong program gets "
                                "built (it used to: the second copy was dropped and its callers were bound to "
                                "the first without being told).\n"
                                "  already loaded  {}\n    blake3 {}\n"
                                "  now required    {}\n    blake3 {}\n"
                                "  There is no version unification yet (no semver graph resolution), so the "
                                "tool does NOT choose. Make the two agree — vendor one copy, or pin both "
                                "requesters to the same source in the manifest.\n",
                                proven_arg_cstr(mn), proven_arg_cstr(paths[q]), proven_arg_cstr(h1), proven_arg_cstr(dp), proven_arg_cstr(h2));
                            return 1;
                        }
                    }
                }
                if (same_bytes_already) continue;   // ★ 이미 단위에 있다 — 두 번 싣지 않는다
                static char loaded[MAX_FILES][512];
                low_bfmt(loaded[npaths], sizeof loaded[npaths], "{}", proven_arg_cstr(dp));
                std_origin[npaths] = via_std;
                paths[npaths] = loaded[npaths];
                bufs[npaths] = db;
                lens[npaths] = dl;
                total += dl;
                npaths++;
            }
        }
        if (want_lock_write) {   // 락을 찍는 것이 이번 실행의 전부다
            // ★ 2026-10-31 — 단위의 파일마다 `include_text "<경로>"` 를 낱말에서 찾아 그 파일의 내용 해시를 적는다(같은 파일은 한 번)
            static char seen[64][4200]; int nseen = 0; bool iok = true;
            for (int fi = 0; fi < npaths && iok; fi++) {
                low_lex_result_t ix = low_lex(heap, (proven_u8str_view_t){ .ptr = bufs[fi], .size = lens[fi] });
                const low_token_t *t = (const low_token_t *)ix.tokens.data;
                for (proven_size_t q = 0; q + 1 < ix.tokens.len && iok; q++) {
                    if (t[q].kind != LOW_TOK_IDENT || !proven_u8str_view_eq(t[q].lex, PROVEN_LIT("include_text")) || t[q + 1].kind != LOW_TOK_STRING) continue;
                    char rel[402], real[4096], why[400], name[4200], hex[65];
                    low_bfmt(rel, sizeof rel, "{}", low_sv((const char *)t[q + 1].lex.ptr, (int)t[q + 1].lex.size));
                    proven_u8 *b = NULL; proven_size_t bn = 0;
                    if (!inc_resolve(paths[fi], rel, real, why, sizeof why) || !inc_read(real, &b, &bn, why, sizeof why)) {
                        low_fpf(low_stderr(), "{}:{}: {}\n", proven_arg_cstr(paths[fi]), PROVEN_ARG((unsigned)(t[q].line)), proven_arg_cstr(why)); iok = false; break;
                    }
                    inc_lock_name(real, name, sizeof name);
                    bool dup = false;
                    for (int z = 0; z < nseen; z++) if (!strcmp(seen[z], name)) dup = true;
                    if (!dup && nseen < 64) { low_bfmt(seen[nseen++], sizeof seen[0], "{}", proven_arg_cstr(name)); hash_hex(b, bn, hex); lock_emit(name, hex); }
                    low_free(b);
                }
                proven_array_destroy(&ix.diags); proven_array_destroy(&ix.tokens);
            }
            if (iok) lock_file_write(pkg.ndeps > 0 || nseen > 0);
            return iok ? 0 : 1;
        }
    }
    // ★★ RFC-0140 §8-1 ⓑ — 어느 파일이 표준 라이브러리 폴더에서 왔는가(실경로로 맞댄다 — `use x from "../lib/x.low"`
    //   로 부른 라이브러리 파일도 라이브러리다). 검사기가 그 밖의 `call_builtin` 에 경고한다.
    {
        std_scan(argv[0]);
        static const char *libs[MAX_FILES]; int nlib = 0;   // 단위의 파일 수만큼 — 자르지 않는다
        for (int fi = 0; fi < npaths; fi++) {
            char rp[PATH_MAX];
            if (!realpath(paths[fi], rp)) continue;
            for (int i = 0; i < g_nstd; i++) {
                char rs[PATH_MAX];
                if (realpath(g_std[i].path, rs) && strcmp(rp, rs) == 0) { libs[nlib++] = paths[fi]; break; }
            }
        }
        low_check_set_library_files(libs, nlib);
    }

    proven_byte_t *buf = bufs[0];
    proven_size_t len = lens[0];
    proven_u8str_view_t src = { .ptr = buf, .size = len };   // --doc / --fmt 는 첫 파일 기준

    // node arena (CST) — must outlive evaluation
    // ★ 2026-09-27 — 바이트당 64 는 모자랐다: `set x expr x + 1 . .` 처럼 짧은 낱말이 빽빽하면 줄마다 노드가 열 개를
    //   넘어, 381 줄에서 아레나가 찼다. 256 배로 잡는다(큰 malloc 은 쓴 만큼만 실제 메모리가 된다). 그래도 차면
    //   파서가 E-PARSE-LIMIT 로 말한다.
    proven_size_t node_bytes = total * 256 + (proven_size_t)(1u << 20);
    void *node_mem = low_alloc(node_bytes);
    proven_arena_t node_arena = proven_arena_create((proven_mem_mut_t){ .ptr = node_mem, .size = node_bytes });
    proven_allocator_t nodes0 = proven_arena_as_allocator(&node_arena);

    // ★ 파일마다 렉스·파스하고 **폼을 합친다** — 하나의 컴파일 단위.
    low_lex_result_t lex = { 0 };
    low_parse_result_t pr = { 0 };
    proven_size_t nforms0 = 0;   // 첫 파일의 폼 수
    {
        // ★ 2026-10-02 — 끝에서 `heap.free_fn` 으로 푸는 배열이므로 **같은 할당기에서** 받는다(전엔 malloc — 힙이 malloc 이라
        //   우연히 맞았다. `make alloccheck` 의 블록 검사가 «남의 블록 해제» 로 잡았다).
        low_cst_t **all = (low_cst_t **)heap.alloc_fn(heap.ctx, sizeof(low_cst_t *) * 4096, alignof(low_cst_t *)).value.ptr;
        if (!all) { low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
        proven_size_t nall = 0, nallcap = 4096;
        bool ok = true;
        proven_result_array_t da = PROVEN_ARRAY_INIT(heap, low_diag_t, 8);
        proven_array_t diags = da.value;
        for (int fi = 0; fi < npaths; fi++) {
            proven_u8str_view_t s2 = { .ptr = bufs[fi], .size = lens[fi] };
            low_lex_result_t lx = low_lex(heap, s2);
            // ★★ X-0064 (2026-09-27) — **가져온 파일**의 렉스·파스 진단에 그 파일 이름을 싣는다.
            //   노드에는 아래에서 파일을 새기지만, 렉서·파서의 진단은 그보다 **먼저** 찍혀 줄만 들고 나갔다.
            //   그래서 `lib/x509.low` 133 줄의 잘못이 `lowget.low` 를 검사할 때 `133:27 E-DOT-MISSING` 으로만
            //   나왔다 — 부르는 파일에는 133 줄이 없기도 했다. 첫 파일(fi == 0)은 전처럼 둔다(출력 모양 그대로).
            if (fi != 0)
                for (proven_size_t q = 0; q < lx.diags.len; q++) {
                    low_diag_t *dq = &((low_diag_t *)lx.diags.data)[q];
                    if (!dq->file) dq->file = paths[fi];
                }
            // ★ 토큰 덤프도 **파일의 것**이다 — 의존까지 찍으면 그것은 단위의 덤프다.
            //   (`--fmt` 와 같은 규칙: 파일 도구는 파일을 찍는다.)
            if (want_tokens && fi == 0) dump_tokens(&lx);
            dump_diags("lex diagnostics", &lx.diags);
            // ★★★ **렉스 오류도 오류다** (2026-08-01). 여기서 `lx.ok` 를 안 보아서, 렉서만
            //   잡는 진단(E-LIT-RANGE 가 첫 사례)이 붙은 파일이 진단을 **찍으면서**
            //   `check: ok` 를 인쇄했다 — 종료코드는 1 인데 화면은 초록이라 말했다.
            //   게이트가 `grep "check: ok"` 로 읽으므로 그 한 줄은 **거짓말**이 된다.
            if (!lx.ok) ok = false;
            // ★★★ RFC-0142 (1.8) — 표면은 «이름은 열고, 점은 닫는다» 하나다. 파서가 읽는 꼴로 내린다(토큰 열을 고쳐 쓴다).
            //   `--migrate`(RFC-0141 의 옛 철자 옮김)만은 내리지 않는다 — 그것은 1.7 이전의 글을 글자 그대로 읽는다.
            if (!want_migrate) {
                proven_size_t d0 = lx.diags.len;
                // 글자 오류가 난 글은 내릴 수 없다. 그대로 파서에 넘기면 뒤따르는 진단이 전부 헛것이므로 끝 토큰만 남긴다.
                if (!lx.ok) {
                    if (lx.tokens.len > 1) {
                        low_token_t *tk = (low_token_t *)lx.tokens.data;
                        tk[0] = tk[lx.tokens.len - 1];
                        lx.tokens.len = 1;
                    }
                } else
                if ((low_closer_lenient(want_fmt), !low_closer_lower(heap, &lx.tokens, &lx.diags))) {   // ★ RFC-0155 §8-2 — 서식기만 옛 차례를 받는다
                    for (proven_size_t q = d0; q < lx.diags.len; q++) {
                        low_diag_t *dq = &((low_diag_t *)lx.diags.data)[q];
                        if (!dq->file && fi != 0) dq->file = paths[fi];
                    }
                    proven_array_t tail = lx.diags;
                    tail.data = (proven_byte_t *)lx.diags.data + d0 * sizeof(low_diag_t);
                    tail.len = lx.diags.len - d0;
                    dump_diags("surface diagnostics", &tail);
                    ok = false;
                    // 내리지 못한 토큰 열을 파서에 넘기면 뒤따르는 진단은 전부 헛것이다 — 끝 토큰만 남긴다.
                    if (lx.tokens.len > 1) {
                        low_token_t *tk = (low_token_t *)lx.tokens.data;
                        tk[0] = tk[lx.tokens.len - 1];
                        lx.tokens.len = 1;
                    }
                }
            }
            low_parse_lenient(want_fmt || want_migrate);   // ★ RFC-0141 — 옮기는 도구는 옛 철자를 받아 새 철자로 낸다
            low_parse_result_t p2 = low_parse(nodes0, heap, &lx.tokens);
            if (want_migrate && fi == 0) {
                // ★ RFC-0141 `--migrate` — 파서가 적어 둔 «고칠 글자» 만 원문에 적용한다. 나머지 글자 · 줄바꿈 · 주석은 그대로다.
                proven_size_t nfx = 0;
                const low_fix_t *fx = low_parse_fixes(&nfx);
                proven_size_t *ls = (proven_size_t *)low_alloc(sizeof(proven_size_t) * (s2.size + 2));
                proven_size_t nl = 0;
                if (!ls) { low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
                ls[nl++] = 0;
                for (proven_size_t q = 0; q < s2.size; q++) if (s2.ptr[q] == '\n') ls[nl++] = q + 1;
                proven_size_t at = 0;
                for (proven_size_t q = 0; q < nfx; q++) {      // 파서는 왼쪽에서 오른쪽으로 가지만 머리말 바꾸기는 뒤늦게 적힌다 — 자리순으로 고른다
                    proven_size_t best = nfx; proven_size_t bo = (proven_size_t)-1;
                    for (proven_size_t z = 0; z < nfx; z++) {
                        if (!fx[z].line || fx[z].line > nl) continue;
                        proven_size_t o = ls[fx[z].line - 1] + fx[z].col - 1;
                        if (o >= at && o < bo) { bo = o; best = z; }
                    }
                    if (best == nfx) break;
                    proven_size_t e = bo + fx[best].del;
                    const bool ins = fx[best].ins && fx[best].ins[0];
                    bool drop_prev = false;                     // 지운 낱말 곁의 빈칸 하나도 함께 지운다
                    if (!ins) {
                        if (e < s2.size && s2.ptr[e] == ' ') e++;
                        else if (bo > at && s2.ptr[bo - 1] == ' ' && (e >= s2.size || s2.ptr[e] == '\n')) drop_prev = true;
                    }
                    // ★ W-20261113-0024 — 앞 빈칸은 쓰기 **전에** 뺀다. 전엔 쓰고 나서 `fseek(stdout, -1)` 로 되감았는데, 출력이 관(pipe)이면
                    //   되감기가 조용히 실패해 빈칸이 남았다(파일로 보낼 때와 관으로 보낼 때 글이 달랐다).
                    low_write(low_stdout(), s2.ptr + at, bo - at - (drop_prev ? 1 : 0));
                    if (ins) low_puts(low_stdout(), fx[best].ins);
                    at = e;
                    ((low_fix_t *)fx)[best].line = 0;           // 썼다
                }
                low_write(low_stdout(), s2.ptr + at, s2.size - at);
                low_free(ls);
                low_fpf(low_stderr(), "migrate: {} edit(s)\n", PROVEN_ARG((size_t)((size_t)nfx)));
                return 0;
            }
            if (fi != 0)   // ★ X-0064 — 위와 같다(가져온 파일의 파스 진단)
                for (proven_size_t q = 0; q < p2.diags.len; q++) {
                    low_diag_t *dq = &((low_diag_t *)p2.diags.data)[q];
                    if (!dq->file) dq->file = paths[fi];
                }
            dump_diags("parse diagnostics", &p2.diags);
            if (!p2.ok) ok = false;
            // ★★★ **이 파일에서 온 노드에 파일을 새긴다** (단계 V). 파일마다 줄이 1 부터 다시
            //   시작하므로, 줄만 실은 진단은 다중 파일 단위에서 **어느 파일인지 말하지 못한다.**
            for (proven_size_t q = 0; q < p2.nforms; q++) cst_stamp_file(p2.forms[q], paths[fi]);
            // ★★ W-20261209-1712 — 전에는 `nall < 4096` 에서 **말없이 멈췄다**: 4096 번째 뒤의 폼(가져온 파일 포함)이
            //   진단 하나 없이 사라졌고, op 8000 개 단위가 «check: ok» 로 4095 op 만 남겼다(2026-12-09 실측 — op 한도
            //   512 가 먼저 걸려 그때까지 안 보였다). 이제 모자라면 늘린다.
            if (nall + p2.nforms > nallcap) {
                proven_size_t nc = nallcap;
                while (nc < nall + p2.nforms) nc *= 2;
                proven_result_mem_mut_t g = heap.realloc_fn(heap.ctx, all, sizeof(low_cst_t *) * nallcap, sizeof(low_cst_t *) * nc, alignof(low_cst_t *));
                if (!proven_is_ok(g.err) || !g.value.ptr) { low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
                all = (low_cst_t **)g.value.ptr; nallcap = nc;
            }
            for (proven_size_t q = 0; q < p2.nforms; q++) all[nall++] = p2.forms[q];
            if (fi == 0) nforms0 = nall;   // ★ 첫 파일이 어디서 끝나는가 — 서식이 그것만 찍는다
            if (fi == 0) lex = lx;                 // --fmt 는 첫 파일의 토큰을 쓴다
            else { proven_array_destroy(&lx.diags); proven_array_destroy(&lx.tokens); }
            if (p2.forms && fi != 0) heap.free_fn(heap.ctx, p2.forms);
            proven_array_destroy(&p2.diags);
        }
        pr.forms = all; pr.nforms = nall; pr.diags = diags; pr.ok = ok;
    }

    // ★★★ **나무가 기본이다** (2026-07-14). 파서는 여전히 arity 를 모른다(구조=문자열,
    //   RFC-0046) — 나무는 **파스 다음에** 선다. `--flat` 은 그것을 끄는 **대조 스위치**이고,
    //   골든이 매 실행마다 둘을 맞대 본다: **해시가 같고 · 진단이 같고 · 답이 같다.**
    // ★★★ RFC-0132 T1 — `var <이름> be <타입> <값> .` 의 타입을 `be` 앞(안쪽 모양)으로 옮긴다. 링크 뒤·묶기 전이라
    //   모든 파일의 타입 선언이 보이고, `--flat` 과 나무 모드가 같은 나무를 받는다. 서식은 반대로 옛 모양을 새 표면으로 옮긴다.
    {
        proven_size_t nd0 = pr.diags.len;
        // ★ `--fmt` 는 옛 모양을 새 모양으로 **옮겨** 찍는다(2026-09-28, 코드 검토 — 전엔 그대로 찍고 rc=0 이라
        //   공개 저장소의 사용자가 옮길 길이 없었다). 타입 없는 묶기는 알리고 실패로 끝난다.
        // ★ RFC-0155 §8-2 — 개수가 먼저인 사람의 차례(`array 4 u8`)를 뒤의 걸음이 읽는 안쪽 차례로. 옛 차례는 거절(서식기는 받는다).
        if (!low_order_lower(&pr, nodes0, heap, want_fmt ? 1 : 0)) pr.nforms = 0;
        if (want_fmt) { low_surface_lower(&pr, nodes0, heap);   // ★ RFC-0141 — 서식기도 안쪽 나무에서 값을 묶는다(찍는 것은 새 표면)
                        (void)low_rows_lower(&pr, nodes0, heap, true);   // ★ 2026-10-29 — 옛 줄의 나열을 새 철자로 옮겨 찍는다
                        low_decl_migrate(&pr, nodes0, heap); }
        else { low_surface_lower(&pr, nodes0, heap);
               if (!low_dyn_generate(&pr, nodes0, heap, &nforms0)) pr.nforms = 0;   // ★ RFC-0159 ⓐ — `object T` 의 열거 · 고르는 op 을 짓는다(거절하면 뒤는 헛것)
               // ★ RFC-0144 §6-2 — `matrix` 를 `array` · `subslice` 로. 뒤의 걸음(이름 붙은 결과 · 배열 결과 · 입력 배열의 계약)이
               //   옮겨 적힌 것을 본다. 거절했으면 뒤따르는 진단은 전부 헛것이라 폼을 비운다(표면 패스가 토큰을 비우는 것과 같다).
               if (!low_matrix_lower(&pr, nodes0, heap)) pr.nforms = 0;
               // ★ 2026-10-29 — 줄의 나열은 `lit slice (array t m) <줄>… .` 이다. 안쪽 꼴로 옮겨 적고 옛 철자는 거절한다.
               if (!low_rows_lower(&pr, nodes0, heap, false)) pr.nforms = 0;
       // ★ RFC-0141 — 새 표면(`be` 없음 · `use`/`keep` · 네 되풀이)을 안쪽 나무로
               low_def_require(&pr, nodes0, heap);         // ★ RFC-0132 §5.2 — 타입 선언은 `def` 로 시작한다
               low_enum_layout(&pr, nodes0, heap);         // ★ RFC-0150 §8-31 — 열거의 `layout uN .` 은 갈래가 아니라 폭이다
               low_call_host_strip(&pr, nodes0, heap);     // ★ RFC-0127 ⓒ — 권한 잎은 `call_builtin` 뒤에서만
               low_local_lift(&pr, nodes0, heap, &nforms0);  // ★ RFC-0121 — 몸 안의 fn/proc 을 `<바깥>::<로컬>` 로 끌어올린다
               low_par_calls(&pr, nodes0, heap, &nforms0);   // ★ RFC-0163 — 나눔의 부름
               low_pardo_flatten(&pr, nodes0, heap);         // ★ RFC-0171 — `parallel do` 를 펴고 갈래에 표시를 남긴다
               low_decl_order(&pr, nodes0, heap, true);   // 옛 모양·타입 생략은 거절(한 단계 전환)
               if (!low_dyn_rewrite(&pr, nodes0, heap)) pr.nforms = 0;   // ★ RFC-0159 ⓑ — `object T` · `object T v` · `dyn x. m.` 을 옮겨 적는다
               low_bind_else_expand(&pr, nodes0, heap); }   // ★ RFC-0135 S1 — 바인딩 `else` 를 숨은 임시 · guard · 꺼내기로
        if (pr.diags.len > nd0) {
            proven_array_t tail = pr.diags;
            tail.data = (proven_byte_t *)pr.diags.data + nd0 * sizeof(low_diag_t);
            tail.len = pr.diags.len - nd0;
            dump_diags("parse diagnostics", &tail);
        }
    }
    low_check_set_flat(want_flat);
    if (!want_flat) {
        proven_size_t nested = 0, gave_up = 0;
        low_nest_set_report_limit(nforms0);   // ★ 보고는 이 파일의 것이다
        low_nest(&pr, nodes0, heap, &nested, &gave_up);
        // ★ 계측기는 **명시적으로 물었을 때만** 말한다. 처음엔 늘 stderr 에 찍었고,
        //   그 한 줄이 골든의 출력 비교 **114개를 깨뜨렸다** — 도구가 멀쩡한데
        //   **계측기가 측정을 망쳤다.** 하마터면 "소비자가 나무를 못 견딘다" 고 오진할 뻔했다.
        // ★★★ **단형화** — 나무가 선 **다음**에 온다(호출 자리를 나무에서 찾는다).
        //   RFC-0021: 제네릭 = comptime 타입 파라미터. 호출마다 구체 op 을 만든다.
        // ★ **서식 경로에서는 단형화하지 않는다** — `--fmt` 은 **원본**을 찍어야 한다.
        //   인스턴스 이름(`twice#rect`)의 `#` 은 렉서가 못 읽는다: 찍으면 **다시 못 읽는다.**
        //   (def-해시 대조가 즉시 잡았다 — 서식기가 **뜻을 바꿨다**.)
        if (!want_fmt) {
            proven_size_t ninst = 0, nsub = 0;
            // ★★★★ RFC-0112 D8 — 객체마다 고른 얼로케이터를 먼저 채운다. 단형화는 **다 채워진** 호출을 본다.
            proven_size_t nd_before = pr.diags.len;
            low_using(&pr, nodes0, heap);
            low_mono(&pr, nodes0, heap, &ninst, &nsub);
            // ★ W-20261116-1135 (RFC-0144 §8-4) — 찍은 사본의 입력 `array T <수>` 도 슬라이스 + 진입 계약이 된다(틀에서는 개수가 아직 이름이라 바꿔 적지 못했다)
            if (ninst) low_using_arrays(&pr, nodes0, heap);
            // ★ 파스 뒤에 붙은 진단(using · 단형화)도 **찍는다** — 전엔 `E-MONO-FIXPOINT` 가 여기서 쌓이고
            //   화면에는 안 나왔다(종료 코드만 1). 조용한 거절은 거절이 아니다.
            if (pr.diags.len > nd_before) {
                proven_array_t tail = pr.diags;
                tail.data = (proven_byte_t *)pr.diags.data + nd_before * sizeof(low_diag_t);
                tail.len = pr.diags.len - nd_before;
                dump_diags("unit diagnostics", &tail);
            }
            if (want_nest && ninst)
                low_fpf(low_stderr(), "mono: {} instance(s) from {} call site(s) — the back end never "
                                "sees a generic (RFC-0021)\n", PROVEN_ARG((size_t)((size_t)ninst)), PROVEN_ARG((size_t)((size_t)nsub)));
        }
        if (want_nest) {
            char why[512]; low_nest_report(why, sizeof why);
            low_fpf(low_stderr(), "nest: {} form(s) bracketed, {} region(s) left flat"
                            "{}{}\n  (a wrong tree is worse than no tree — this list shrinking IS the progress)\n",
                    PROVEN_ARG((size_t)((size_t)nested)), PROVEN_ARG((size_t)((size_t)gave_up)), proven_arg_cstr(why[0] ? " — blame: " : ""), proven_arg_cstr(why));
        }
    } else if (!want_fmt) {
        low_using_arrays(&pr, nodes0, heap);   // ★ 입력의 `array T N` 은 평면 모드에서도 슬라이스 + 진입 계약이 된다
        low_flat_drop_uncalled(&pr);           // ★ RFC-0152 §8-10 — 부르지 않는 제네릭 틀은 나무 모드처럼 검사기에 닿지 않는다
    }

    // ★ RFC-0135 S1 — 바인딩 `else` 의 숨은 임시에 타입(option/result)을 채운다. 단형화 뒤라 부르는 op 의 출력이 구체다.
    //   `--flat` 도 여기를 지난다(나무 · 단형화는 건너뛰어도 이 풀이는 필요하다).
    if (!want_fmt) {
        proven_size_t nd_be = pr.diags.len;
        low_bind_else(&pr, nodes0, heap);
        if (pr.diags.len > nd_be) {
            proven_array_t tail = pr.diags;
            tail.data = (proven_byte_t *)pr.diags.data + nd_be * sizeof(low_diag_t);
            tail.len = pr.diags.len - nd_be;
            dump_diags("unit diagnostics", &tail);
        }
    }

    int rc = 0;
    if (want_doc) {
        low_doc_prepare(&pr, heap);                    // 검사는 번역하는 꼴에서(올리기 전)
        (void)low_order_lower(&pr, nodes0, heap, 2);   // ★ RFC-0155 §8-2 — 문서에 찍는 타입은 사람의 차례(개수가 먼저)
        if (doc_out) {
            int n = low_doc_write(&pr, src, heap, doc_out);
            if (n < 0) low_fpf(low_stderr(), "lowdoc: write failed under '{}'\n", proven_arg_cstr(doc_out));
            else low_fpf(low_stderr(), "lowdoc: wrote {} op(s) → {}/<module>.md + {}/llms.txt\n", PROVEN_ARG((int)(n)), proven_arg_cstr(doc_out), proven_arg_cstr(doc_out));
        } else {
            (void)low_doc(&pr, src, heap);
        }
        low_doc_release();
    } else if (want_fmt) {
        // ★★★ **서식은 파일을 찍는다 — 컴파일 단위가 아니다.**
        //   의존을 진짜로 링크하기 시작하자(RFC-0032) 서식기가 **의존 모듈까지 같이 찍었다.**
        //   그러면 그 출력에는 `use …` 와 **그 모듈의 본문이 둘 다** 있고, 다시 읽으면
        //   의존이 **두 번** 들어온다 — 그리고 그것을 **서식 오라클이 즉시 고발했다**
        //   ("서식이 뜻을 바꿨다"). 파일에 있던 것만 찍는다.
        low_parse_result_t p0 = pr;
        p0.nforms = nforms0;
        {
            // ★ RFC-0142 — 서식기는 «호출마다 괄호» 로 찍는다. 그 글을 받아 새 표면으로 올려 낸다(괄호를 벗기고 닫는 점을 찍는다).
            // ★ W-20261113-1122 — 서식기의 출력을 proven 메모리 통로로 받는다(전엔 fd 1 을 tmpfile 로 바꿔치기하고 다시 읽었다).
            low_out_t *cap_ = low_out_mem();
            if (!cap_) { low_fpf(low_stderr(), "lowentc: cannot open a scratch buffer for --fmt\n"); return 1; }
            low_out_t *prev_ = low_stdout_redirect(cap_);
            (void)low_order_lower(&p0, nodes0, heap, 2);   // ★ RFC-0155 §8-2 — 찍는 것은 사람의 차례(개수가 먼저)
            low_cst_fmt(&p0);
            (void)low_stdout_redirect(prev_);
            if (low_out_failed(cap_)) { (void)low_out_close(cap_); low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
            proven_u8str_view_t cv_ = low_out_mem_view(cap_);
            char *fbuf = (char *)low_alloc(cv_.size + 1);
            if (!fbuf) { (void)low_out_close(cap_); low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
            memcpy(fbuf, cv_.ptr, cv_.size); fbuf[cv_.size] = 0;
            size_t got = cv_.size;
            (void)low_out_close(cap_);
            if (getenv("LOW_FMT_RAW")) { low_write(low_stdout(), fbuf, got); low_free(fbuf); return 0; }   /* 디버그 — 올리기 전의 글 */
            if (!low_closer_raise_text(heap, fbuf, got, low_stdout())) {
                low_fpf(low_stderr(), "lowentc: --fmt could not print this file in the one-closer surface (RFC-0142) — nothing was written\n");
                low_free(fbuf);
                return 1;
            }
            low_free(fbuf);
        }
    } else if (want_zones) {
        // ★★★ **안전지대 경계** (RFC-0065 §5) — 최상위 선언마다 이름·시작 줄·끝 줄.
        //   `--ops` 가 op 의 **모양**을 말하듯, `--zones` 는 각 선언의 **경계**를 말한다.
        //   에디터·AI 가 파일을 **파싱하지 않고** 의미 단위로 자를 수 있다.
        for (proven_size_t i = 0; i < pr.nforms; i++) {
            const low_cst_t *f = pr.forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            const char *what = kw == LOW_KW_MODULE ? "module" : kw == LOW_KW_STRUCT ? "struct"
                             : kw == LOW_KW_ENUM ? "enum" : kw == LOW_KW_FN ? "fn"
                             : kw == LOW_KW_PROC ? "proc" : kw == LOW_KW_ACTOR ? "actor"
                             : kw == LOW_KW_TRAIT ? "trait" : NULL;
            if (!what) continue;
            proven_u32 start = f->kids[0]->tok.line;
            // ★ 끝 = **다음 최상위 선언의 시작 직전 줄**. 그것이 안전지대의 정의다 —
            //   열-0 규칙이 보장하는 바로 그 경계다(RFC-0065). form 내부 토큰 줄에 안 기댄다
            //   (정규화가 그 줄 정보를 지울 수 있다 — 경계는 **표면의 성질**이지 나무의 것이 아니다).
            proven_u32 end = start;
            for (proven_size_t j = i + 1; j < pr.nforms; j++) {
                const low_cst_t *g = pr.forms[j];
                if (g->kind != LOW_CST_FORM || !g->nkids || g->kids[0]->kind != LOW_CST_ATOM) continue;
                low_kw_t gk = g->kids[0]->tok.kw;
                if (gk == LOW_KW_MODULE || gk == LOW_KW_STRUCT || gk == LOW_KW_ENUM ||
                    gk == LOW_KW_FN || gk == LOW_KW_PROC || gk == LOW_KW_ACTOR ||
                    gk == LOW_KW_TRAIT) {
                    end = g->kids[0]->tok.line > start ? g->kids[0]->tok.line - 1 : start;
                    break;
                }
            }
            const low_cst_t *nm = (f->kids[1]->kind == LOW_CST_ATOM) ? f->kids[1] : NULL;
            low_pf("{} {} {} {}\n", proven_arg_cstr(what),
                   low_sv(nm ? (const char *)nm->tok.lex.ptr : "?", nm ? (int)nm->tok.lex.size : 1),
                   PROVEN_ARG((unsigned)(start)), PROVEN_ARG((unsigned)(end)));
        }
    } else if (want_absorbs) {
        // ★★★★★ RFC-0120 §5.2-12 — **어디서 흡수가 일어났나**를 도구가 말한다.
        //   못 보는 구역을 숨기지 않는 것이 이 기능의 전부다: 한 줄에 하나, 자리와 근거까지.
        //   ☞ `--why-slow` 와 같은 규율이다 — 도구가 아는 것을 사람이 소스를 뒤져 다시 알아내게 하지 않는다.
        int nab = 0;
        for (proven_size_t fi = 0; fi < pr.nforms; fi++) {
            const low_cst_t *f = pr.forms[fi];
            if (!f || f->kind != LOW_CST_FORM || f->nkids < 3) continue;
            const low_cst_t *nm = NULL; proven_u8str_view_t kind = { 0 }, bound = { 0 }, ref = { 0 }, why = { 0 };
            for (proven_size_t k = 0; k + 1 < f->nkids; k++) {
                const low_cst_t *a = f->kids[k];
                if (!a || a->kind != LOW_CST_ATOM) continue;
                if (a->tok.kw == LOW_KW_PROC || a->tok.kw == LOW_KW_FN) {
                    if (!nm && f->kids[k + 1]->kind == LOW_CST_ATOM) nm = f->kids[k + 1];
                } else if ((a->tok.lex.size == 7 && memcmp(a->tok.lex.ptr, "absorbs", 7) == 0) && k + 2 < f->nkids) {
                    kind = f->kids[k + 1]->tok.lex; bound = f->kids[k + 2]->tok.lex;
                } else if ((a->tok.lex.size == 9 && memcmp(a->tok.lex.ptr, "reference", 9) == 0)) {
                    ref = f->kids[k + 1]->tok.lex;
                } else if ((a->tok.lex.size == 3 && memcmp(a->tok.lex.ptr, "why", 3) == 0)) {
                    why = f->kids[k + 1]->tok.lex;
                }
            }
            if (!kind.size) continue;
            nab++;
            low_pf("  {:<24}  absorbs {} as `{}`  ref={}  line {}\n",
                   low_sv(nm ? (const char *)nm->tok.lex.ptr : "?", nm ? (int)nm->tok.lex.size : 1),
                   low_sv((const char *)kind.ptr, (int)kind.size),
                   low_sv((const char *)bound.ptr, (int)bound.size),
                   low_sv(ref.size ? (const char *)ref.ptr : "-", ref.size ? (int)ref.size : 1),
                   PROVEN_ARG((unsigned)(f->line)));
            if (why.size) low_pf("      why: {}\n", low_sv((const char *)why.ptr, (int)why.size));
        }
        low_pf("absorbs: {} op(s) stop `unsafe` here\n", PROVEN_ARG((int)(nab)));
        rc = 0;
    } else if (want_cst) {
        low_cst_dump(&pr);
    } else if (want_emitproof) {
        // ★★★ 증명 운반 검사 — 분석을 돌린 뒤 **왜 지웠는지**를 낸다(RFC-0086).
        //   `--ir` 처럼 사람용 산문을 섞지 않는다: 이 출력은 **검증기가 읽는 것**이다.
        low_ir_t ir = low_ir_build(heap, &pr);
        int n = low_ir_emit_proof(&ir, low_stdout());
        rc = (n >= 0 && ir.ok) ? 0 : 1;
    } else if (want_emitledger) {
        low_ir_t ir = low_ir_build(heap, &pr);
        int n = low_ir_emit_ledger(&ir, low_stdout());
        rc = (n >= 0 && ir.ok) ? 0 : 1;
    } else if (want_emitrvsdg) {
        low_ir_t ir = low_ir_build(heap, &pr);
        low_rv_unit_t *rv = low_rv_build(heap, &ir);
        if (rv) {
            low_rv_optimize(heap, rv);
            low_rv_emit_dump(rv, low_stdout());
            low_rv_free(heap, rv);
        }
        low_ir_free(heap, &ir);
        rc = ir.ok ? 0 : 1;
    } else if (want_ir || want_emitc || run_op || run_batch || want_test || want_ops) {
        // ★ `--ir` 은 **사람이 읽는 덤프**다 — 저자를 향한 경고를 여기서도 켠다.
        //   `--run`/`--emit-c`/`--test` 는 켜지 않는다: 그 출력은 답이거나 C 소스이고,
        //   VM 과 네이티브를 **바이트로** 견주는 검사들이 그것을 읽는다.
        low_ir_set_author_warnings(want_ir);
        // ★★★★★ **거절할 프로그램을 도구가 그대로 돌리고 있었다** (결함 노트 #86, 2026-09-16).
        //
        //   `--check` 가 `E-EFFECT-PURITY` 로 거절하는 단위를 `--run` 은 **검사 한 번 없이** 돌려
        //   답을 냈다. 언어의 약속은 「거절당한 프로그램은 돌지 않는다」인데, 도구의 가장 흔한
        //   입구가 그 약속 밖에 있었다 — 처음 쓰는 사람은 `--run` 으로 돌려 보고 「된다」고 믿는다.
        //   ⇒ `--run` 은 이제 `--check` 와 **같은 검사**를 먼저 돌리고, 거절하면 돌지 않는다.
        //   ☞ 오라클 픽스처는 「거절당한 프로그램이 실행에서는 무엇을 하는가」를 재야 하므로
        //     `--unchecked` 로 **일부러** 그 문을 연다. 기본이 안전하고, 예외는 적어야 보인다.
        //   ☞ 2026-09-17 (RFC-0115 §8-22): **`--test` 도 같은 문을 쓴다.** `--run` 만 고쳤더니
        //     `--test` 가 거절당한 단위를 그대로 돌리고 「1 passed」까지 냈다(실측) — 시험이
        //     초록이라는 사실은 «이 프로그램은 성하다» 로 읽히므로 `--run` 보다 해롭다.
        // ★ 2026-09-27 (X-0071 실측 중) — **렉스·파스 오류가 있는 단위도 돌고 있었다.** 파일별 파스 진단은 찍고 버리며
        //   단위에는 `pr.ok = false` 만 남는데, 이 문은 `pr.diags.len` 만 보아 «오류 없음» 으로 읽고 검사째 건너뛰었다.
        //   `fn f output u8 do …`(E-DOT-MISSING)이 `--check` 는 거절, `--run` 은 `f() = 1` · 종료 0, `--test` 는 «1 passed».
        // ★★ 2026-10-03 — **`--emit-c` 도 같은 문을 쓴다.** `--check` 가 E-TYPE-WIDTH 로 거절한 단위(`return add c 256 .`,
        //   c 는 u8)를 `--emit-c` 는 아무 말 없이 C 로 내고 종료 0 이었다 — 그 C 를 짓고 돌리면 «선언 폭 넘침» 으로 멈춘다(벤치를
        //   새로 짜다 실측). C 를 내는 것은 돌리는 것의 앞 단계다: 거절당한 프로그램의 C 를 내 주면 #86 의 약속이 한 단계 뒤로 샌다.
        const bool gate_unit = run_op || run_batch || want_test || (want_emitc && !want_ir && !want_why);   // ★ --ir · --why-slow 는 진단이라 문 밖이다
        const char *gate_flag = (run_op || run_batch) ? "--run" : want_test ? "--test" : want_emitdb ? "--emit-db" : want_emith ? "--emit-h" : want_emitld ? "--emit-ld" : "--emit-c";
        if (gate_unit && !run_unchecked && !pr.ok) {
            low_pf("   ^ `{}` REFUSED this unit: it has lex/parse errors (above), so `--check` rejects it too. "
                   "A program the language rejects must not run — that is the whole of the promise. "
                   "(To measure what a rejected program DOES at run time, ask for it: `--unchecked`.)\n",
                   proven_arg_cstr(gate_flag));
            run_refused = true;
            rc = 2;
        } else if (gate_unit && !run_unchecked && !lex.diags.len && !pr.diags.len) {
            feed_absorb_allow(path);
            low_check_result_t rcr = low_check(heap, &pr);
            low_typecheck_result_t rtr = low_typecheck(heap, &pr);
            low_contract_result_t rkr = low_contract(heap, &pr);
            low_region_result_t rrr = low_region(heap, &pr);
            if (!(rcr.ok && rtr.ok && rkr.ok && rrr.ok)) {
                dump_diags("effect diagnostics", &rcr.diags);
                dump_diags("type diagnostics", &rtr.diags);
                dump_diags("contract diagnostics", &rkr.diags);
                dump_diags("region diagnostics", &rrr.diags);
                low_pf("   ^ `{}` REFUSED this unit: it does not pass the same checks as `--check`. "
                       "A program the language rejects must not run — that is the whole of the promise. "
                       "(To measure what a rejected program DOES at run time, ask for it: `--unchecked`.)\n",
                       proven_arg_cstr(gate_flag));
                run_refused = true;
                rc = 2;
            } else {
                // ★ 2026-11-13 (W-20261113-1253 · 소유자 «제대로 동작하지 않는 것을 경고하는 번역 메시지를 써 놓읍시다. 개발자에게 연락하라고
                //   해 주세요») — 실행해 보지 않은 소프트웨어 `f32` 의 경고는 **번역할 때도** 말한다(표준 오류 — 방출하는 C 와 섞이지 않게).
                //   다른 경고는 전처럼 `--check` 에서만 보인다.
                for (proven_size_t i = 0; i < rcr.diags.len; i++) {
                    const low_diag_t *d = PROVEN_ARRAY_GET(&rcr.diags, low_diag_t, i);
                    if (d->code && strcmp(d->code, "W-FLOAT-UNTESTED") == 0)
                        low_fpf(low_stderr(), "lowentc: warning {}:{}: W-FLOAT-UNTESTED: {}\n", proven_arg_cstr(d->file ? d->file : path),
                                PROVEN_ARG((unsigned)d->line), proven_arg_cstr(low_diag_text(d)));
                }
            }
        }
        // ★ 2026-12-07 (W-20261207-0800 · RFC-0171): **`--ir` · `--why-slow` 도 검사를 먼저 돌린다 — 다만 거절하지 않고 말도 하지 않는다.**
        //   검사(`low_check` · `low_typecheck` · `low_contract` · `low_region`)는 진단만 내는 게 아니라 트리에 사실(예: `for x buf.` 의
        //   범위)을 적고, 하강은 그것을 읽는다. 위 문은 이 둘을 «진단이라 문 밖» 으로 두어 검사를 건너뛰었고, 그래서 `--check` 가 받는
        //   `parallel do`(루프가 있는 `fn` 을 부르는 갈래)에 `E-PARDO-MAY-TRAP` 을 거짓으로 내고 종료 1 이었다(v1.48.0 노트의 «알려진 것»).
        //   진단 모드는 검사 결과를 보여 줄 자리가 아니므로 결과는 버린다 — 거절은 여전히 `--check` 와 `--emit-c` 의 몫이다.
        if ((want_ir || want_why) && !gate_unit && !run_unchecked && pr.ok && !lex.diags.len && !pr.diags.len) {
            feed_absorb_allow(path);
            (void)low_check(heap, &pr);
            (void)low_typecheck(heap, &pr);
            (void)low_contract(heap, &pr);
            (void)low_region(heap, &pr);
        }
        low_narrow_qualified(&pr);          // ★ 하강도 좁혀진 이름을 본다 (결함 노트 #77)
        low_ir_t ir = low_ir_build(heap, &pr);
        low_ir_set_author_warnings(false);
        if (want_ir && low_ir_build_dropped())
            low_pf("-- build mode: {} contract check(s) DROPPED by the mode (RFC-0008 §6.5). "
                   "A mode that removes checks SILENTLY is not an optimisation — it is the "
                   "quiet death of a guarantee. --\n", PROVEN_ARG((size_t)((size_t)low_ir_build_dropped())));
        if (want_ir) {
            low_ir_dump(&ir);
            // ★ RFC-0008 §6.4/Q6 — 계약에서 뽑은 경계값 테스트. **계약이 오라클도 준다.**
            low_ir_ctest_t ct = low_ir_contract_tests(&ir, heap, false);
            low_pf("\n-- contract-derived boundary tests (RFC-0008 §6.4 · Q6) --\n");
            low_pf("   {} op(s) with a contract to derive from → {} case(s)\n", PROVEN_ARG((size_t)(ct.ops)), PROVEN_ARG((size_t)(ct.cases)));
            low_pf("     value axis  : {} admitted · {} rejected  (range / requires bounds)\n",
                   PROVEN_ARG((size_t)(ct.admitted)), PROVEN_ARG((size_t)(ct.rejected)));
            low_pf("     shape  axis : {} case(s)  (slices/structs varied ONE AT A TIME — this is "
                   "where the WRITE ops live: encode(src, mut dst). They were outside the oracle)\n",
                   PROVEN_ARG((size_t)((size_t)ct.shape_cases)));
            low_pf("     length axis : {} case(s)  (0/1/2/3/4/8 — the EMPTY slice is a boundary too — plus every constant the contract names in `len …`)\n",
                   PROVEN_ARG((size_t)(ct.len_cases)));
            // ★ 표가 차서 못 만든 길이 케이스도 **말한다**(RFC-0077 P1-5): 자르고 침묵하면
            //   덜 검사한 것이 안 보인다. 0 이면 아무 말도 안 한다(소음이 아니라 신호여야 한다).
            if (ct.len_dropped)
                low_pf("     ★ 길이 케이스 {} 개를 표가 차서 **못 만들었다** — 그만큼 덜 검사했다\n",
                       PROVEN_ARG((size_t)(ct.len_dropped)));
            if (ct.world_skips)
                low_pf("     ☞ {} op(s) NOT RUN — they reach the network or the file system (net_* · file_* · dir_* · path_*), "
                       "directly or through a call. Fed boundary values they would really open ports and write files, and "
                       "the oracle would change the machine it measures (X-0041). Their contracts are still checked at "
                       "translation\n", PROVEN_ARG((size_t)(ct.world_skips)));
            if (ct.budget_skips)
                low_pf("     ★ {} case(s) SKIPPED by the budget — the op's COST is an INPUT: either a "
                       "trip count (a boundary value of 2^64-1 would never finish) or a WAIT "
                       "(`time_sleep`, which the step budget cannot see at all — one step, sixty "
                       "seconds). Skipped, not silently passed: the oracle says what it did not "
                       "check\n", PROVEN_ARG((size_t)(ct.budget_skips)));
            // ★★★ **여유를 숫자로 말한다** (2026-08-14). 예산은 *"정직한 케이스가 끝나는 자리"*
            //   여야 한다. 그 여유가 얼마나 남았는지 안 보이면, 다음 픽스처 하나가 벼랑을 넘어도
            //   **조용히 건너뛴 채** 초록이 된다. 그래서 완주한 케이스의 최대 걸음을 함께 찍는다.
            if (ct.cases)
                low_pf("     걸음 여유    : 완주한 케이스의 최대 {} 걸음 / 예산 {} "
                       "(정직한 케이스가 예산에 닿으면 그때부터 조용히 건너뛰어진다)\n",
                       PROVEN_ARG((unsigned long long)((unsigned long long)ct.steps_max_ok)), PROVEN_ARG((unsigned long long)((unsigned long long)ct.step_budget)));
            low_pf("   {} oracle failure(s)", PROVEN_ARG((size_t)(ct.failures)));
            if (!ct.failures)
                low_pf("  — every admitted input is accepted, every rejected input traps");
            low_pf("\n");
            // ★ **못 잰 것을 말한다.** 이 수가 0 이 아니면 그 자리에서 오라클은
            //   *아무 말도 하지 않은* 것이다 — 초록도 빨강도 아니다.
            if (ct.unmodelled)
                low_pf("\n   ? {} case(s) the oracle could NOT model — a struct argument is filled "
                       "with one repeated byte, so a field-path `requires` cannot be satisfied. "
                       "These are NOT failures of the program: they are places the oracle said nothing",
                       PROVEN_ARG((size_t)(ct.unmodelled)));
            if (ct.admitted_traps)
                low_pf("   ! {} admitted input(s) trapped in the body — the contract admits "
                       "inputs the op cannot handle\n", PROVEN_ARG((size_t)(ct.admitted_traps)));
            if (ct.mode_dropped)
                low_pf("   ★ ({} op(s) NOT verifiable: the BUILD MODE dropped their contract "
                       "checks (RFC-0008 §6.5). That is not the program's fault — the mode said so. "
                       "The oracle verifies the CONTRACT, not the BUILD: verify in `debug`)\n",
                       PROVEN_ARG((size_t)((size_t)ct.mode_dropped)));
            if (ct.unbuildable)
                low_pf("   ★ ({} op(s) NOT derived: the value axis can only build SCALARS, and these "
                       "take a struct/slice. The oracle used to put 0/1 there and then BLAME THE "
                       "CONTRACT when the body trapped — a MISDIAGNOSIS. It now says it cannot, "
                       "instead of accusing the program)\n", PROVEN_ARG((size_t)((size_t)ct.unbuildable)));
            if (ct.skipped)
                low_pf("   ({} op(s) skipped: no contract tighter than the declared types — "
                       "nothing to derive)\n", PROVEN_ARG((size_t)(ct.skipped)));
            // ★★★ **match 비용 가시** (RFC-0081 B1) — Rust 는 match 의 디스패치 비용을 저자에게
            //   보여주지 않는다. 여기서는 말한다: 몇 자리인지, 최악 몇 번 비교하는지. 현재 하강은
            //   선형 사슬이라 최악 = arm 수(작은 match 는 Rust 와 동일; 큰 조밀 match 의 결정트리 =
            //   MM9-B2 후속). "재지 않은 비용은 숨은 비용"이라는 규율(RFC-0054)을 match 에도 편다.
            if (ir.match_sites)
                low_pf("-- match: {} site(s), {} arm(s) total, worst-case {} sequential tag "
                       "compare(s) in a linear match; {} match(es) lowered to an O(1) JUMP TABLE "
                       "(IRW_SWITCH) — dense & large enough (RFC-0081 MM9-B2). Rust builds decision "
                       "trees but never shows this; here the cost is visible. --\n",
                       PROVEN_ARG((size_t)(ir.match_sites)), PROVEN_ARG((size_t)(ir.match_arms)), PROVEN_ARG((size_t)(ir.match_worst)), PROVEN_ARG((size_t)(ir.match_jt)));
        }
        if (want_emitc && !run_refused) {
            if (want_emitdb) {
                int n = low_ir_emit_db(&ir, low_stdout());
                rc = (n >= 0 && ir.ok) ? 0 : 1;
            } else if (want_emitld) {
                // ★ 중복 없이 한 번씩. 순서는 선언 순서다(재현 가능해야 한다).
                proven_u8str_view_t seen[64]; proven_size_t nseen = 0;
                for (proven_size_t q = 0; q < ir.ndefs; q++) {
                    proven_u8str_view_t L = ir.defs[q].link_lib;
                    if (!ir.defs[q].is_extern || !L.size) continue;
                    bool dup = false;
                    for (proven_size_t z = 0; z < nseen; z++)
                        if (proven_u8str_view_eq(seen[z], L)) dup = true;
                    if (dup || nseen >= 64) continue;
                    seen[nseen++] = L;
                    low_pf("{}-l{}", proven_arg_cstr(nseen > 1 ? " " : ""), low_sv((const char *)L.ptr, (int)L.size));
                }
                if (nseen) low_pf("\n");
                rc = ir.ok ? 0 : 1;
            } else if (want_emith) {
                int n = low_cbe_emit_header(&ir, low_stdout());
                // ★★★ **같은 설명 기록으로**(RFC-0089 R5) — `export` 인데 심볼이 안 나오는 자리는
                //   헤더가 주석으로도 말하지만, 도구가 읽을 출구는 **하나**여야 한다.
                //   ☞ 판정은 단계 C 의 기록(`low_ir_plan_t`)에서 **읽기만** 한다.
                if (g_diag_json) {
                    low_cbe_plan(&ir);
                    for (proven_size_t q = 0; q < ir.ndefs; q++) {
                        const low_ir_plan_t *pl = low_cbe_plan_of(q);
                        if (!ir.defs[q].is_export || ir.defs[q].is_extern || !pl->why) continue;
                        char nm[128]; (void)low_bcopy(nm, sizeof nm, ir.defs[q].name.ptr, ir.defs[q].name.size);
                        expl_json("W-EXPORT-NOSYM", "warning", "emit-h", NULL, 0, 0,
                                  "`export` means C can call this op: the object defines that symbol",
                                  pl->why, "absent", nm, NULL);
                    }
                }
                rc = (n >= 0 && ir.ok) ? 0 : 1;
            } else if (want_kinds) {
                // ★ B1-6 (뒤끝 분리 계획 §6.4 · W-20261209-1058) — 종류 실행이 op 마다 · 명령마다 남긴 자료를 글로 낸다.
                //   C 는 버리는 통로로 낸다(방출이 곧 자료를 만든다 — 두 번째 길을 짓지 않는다). 꼴은 low_kind.h 의 머리 주석.
                low_out_t *nul = low_out_null();
                low_cbe_why(true);
                low_kind_dump_begin(low_stdout());
                int n = low_cbe_emit(&ir, nul ? nul : low_stdout());
                if (nul) (void)low_out_close(nul);
                low_kind_dump_end(&ir, low_cbe_why_of);
                rc = (n >= 0 && ir.ok) ? 0 : 1;
            } else if (want_why) {
                // ★★★ **못 하는 일을 말한다.** 어떤 op 이 왜 느린 경로에 남았는지 묻지 못하면,
                //   그 목록은 아무도 줄이지 못한다 — 그리고 아무도 재지 않는다.
                low_out_t *nul = low_out_null();   // 버리는 통로(전엔 /dev/null 을 열었다)
                low_cbe_why(true);
                int n = low_cbe_emit(&ir, nul ? nul : low_stdout());
                if (nul) (void)low_out_close(nul);
                proven_size_t slow = 0;
                for (proven_size_t q = 0; q < ir.ndefs; q++) {
                    const char *w = low_cbe_why_of(q);
                    if (!w || !w[0]) continue;
                    slow++;
                    // ★★★ **설명은 한 모양으로 나온다**(RFC-0089 R5): 하강 이유도 진단과 같은
                    //   기록이다 — 여기서는 도구가 **약속과 사실을 둘 다** 안다.
                    if (g_diag_json) {
                        char nm[128]; (void)low_bcopy(nm, sizeof nm, ir.defs[q].name.ptr, ir.defs[q].name.size);
                        expl_json("W-CBE-SLOW", "note", "lower", NULL, 0, 0,
                                  "this op lowers to the fast path (natural C: no tag, no box, no 12KB frame)",
                                  w, "unmet", nm, NULL);
                    } else
                    low_pf("  {:<24}  {}\n", low_sv((const char *)ir.defs[q].name.ptr, (int)ir.defs[q].name.size), proven_arg_cstr(w));
                }
                // ★ RFC-0150 §8-3 (2026-10-22) — 빠른 길(태그 없음)도 **모양**이 느릴 수 있다. 재 보니 값 스택은 gcc 가
                //   지우고, 남는 값은 선언 폭이 좁은 지역이 `long long` 칸에 사는 것이었다(§4.11 보탬). 그 수를 따로 말한다.
                //   ☞ 마지막 줄(요약)은 그대로 둔다 — 골든과 check-tagged 가 그 줄을 읽는다.
                proven_size_t wops = 0, wloc = 0;
                for (proven_size_t q = 0; q < ir.ndefs; q++) {
                    const char *w = low_cbe_why_of(q);
                    const unsigned nw = low_cbe_wide_of(q);
                    if ((w && w[0]) || !nw) continue;
                    wops++; wloc += nw;
                    if (!g_diag_json)
                        low_pf("  {:<24}  fast path, but {} local(s) stay 64-bit: a store into them was not shown to fit the declared width\n",
                               low_sv((const char *)ir.defs[q].name.ptr, (int)ir.defs[q].name.size), PROVEN_ARG((unsigned)(nw)));
                }
                // ★ RFC-0171 — `parallel do` 를 나누지 못해 차례대로 도는 op(답은 같다 — 나란히 안 돌 뿐이다). «fast path, but» 줄이다(위와 같은 결).
                for (proven_size_t q = 0; q < ir.ndefs && !g_diag_json; q++) {
                    const char *w = low_cbe_why_of(q);
                    const char *pw = low_cbe_pd_why(&ir, q);
                    if ((w && w[0]) || !pw) continue;
                    low_pf("  {:<24}  fast path, but its `parallel do` runs the branches in order: {}\n",
                           low_sv((const char *)ir.defs[q].name.ptr, (int)ir.defs[q].name.size), proven_arg_cstr(pw));
                }
                if (wops)
                    low_pf("why-slow: {} op(s) on the fast path keep {} narrow local(s) at 64 bits\n", PROVEN_ARG((size_t)((size_t)wops)), PROVEN_ARG((size_t)((size_t)wloc)));
                low_pf("why-slow: {} / {} op(s) still on the tagged path\n",
                       PROVEN_ARG((size_t)((size_t)slow)), PROVEN_ARG((size_t)((size_t)ir.ndefs)));
                rc = (n >= 0 && ir.ok) ? 0 : 1;
            } else {
            int n = low_cbe_emit(&ir, low_stdout());
            rc = (n > 0 && ir.ok) ? 0 : 1;
            }
        }
        // ★★ `--ops` — op 마다 **파라미터의 모양**을 말한다: i=정수 · f=f64 · s=슬라이스 · t=구조체.
        //   자동 차등 퍼저가 인자를 맞추려면 **모양을 물어볼 수 있어야 한다.**
        //   물어볼 방법이 없어서 세 op 에 닿지 못했다 — PRINCIPLES.md §0 교훈 4 그대로:
        //   **도구가 표현 못 하는 모양은 아무도 실행하지 않는다.** 그러면 검증도 못 한다.
        if (want_ops) {
            for (proven_size_t i = 0; i < ir.ndefs; i++) {
                const low_ir_def_t *d = &ir.defs[i];
                if (!d->lowered || d->is_test) continue;
                low_pf("{}", low_sv((const char *)d->name.ptr, (int)d->name.size));
                for (proven_size_t p = 0; p < d->nparams; p++)
                    low_pf(" {}", proven_arg_char((char)(((d->param_struct >> p) & 1u) ? 't'
                                : ((d->param_slice  >> p) & 1u) ? 's'
                                : ((d->param_flt    >> p) & 1u) ? 'f' : 'i')));
                low_pf("\n");
            }
            rc = ir.ok ? 0 : 1;
        }

        // ★ def 마다의 지우기 계수 — 세는 쪽이 def 해시로 중복을 없앤다(RFC-0053 §8-9).
        //   `--ir` 요약은 파일 합계이고, 그 합계는 딸려온 모듈까지 세므로 **수입-가중**이다.
        if (want_erasure) {
            low_pf("\n-- erasure by def (RFC-0053 §8-9) --\n");
            for (proven_size_t i = 0; i < ir.ndefs; i++) {
                const low_ir_def_t *d = &ir.defs[i];
                if (!d->lowered) continue;
                char dh[17];
                for (int b = 0; b < 8; b++)
                    low_bfmt(dh + b * 2, 3, "{:02x}", PROVEN_ARG((unsigned)((unsigned)d->def_hash[b])));
                low_pf("erasure {} {} {} {}\n", proven_arg_cstr(dh),
                       low_sv((const char *)d->name.ptr, (int)d->name.size),
                       PROVEN_ARG((size_t)((size_t)d->checks_proven)), PROVEN_ARG((size_t)((size_t)d->checks_total)));
            }
        }

        // ★★★ R2 — `parallel` op 을 **진짜로 쪼개어 돌리고 순차와 비교한다**(DET-1).
        if (want_ir) {
            low_ir_par_t pr2 = low_ir_par_check(&ir, heap, true);
            if (pr2.ops)
                low_pf("\n-- parallel split (RFC-0009 DET-1 · LowentPar.v: parallel == sequential) --\n"
                       "   {} op(s) · {} split schedule(s) run and compared BIT-FOR-BIT with the "
                       "sequential run\n   {} divergence(s)  — a divergence means the `parallel` "
                       "declaration is a LIE (overlapping writes), or the reduction is NOT "
                       "associative (DET-3)\n",
                       PROVEN_ARG((size_t)((size_t)pr2.ops)), PROVEN_ARG((size_t)((size_t)pr2.splits)), PROVEN_ARG((size_t)((size_t)pr2.failures)));
            if (pr2.failures) rc = 1;
        }

        // ★★ 테스트 러너 — `test N do … end` 이 **드디어 실행된다.**
        if (want_test && !run_refused) {
            low_ir_test_result_t tr = low_ir_run_tests(&ir, heap, true);
            low_pf("== tests: {} run, {} passed, {} FAILED ==\n",
                   PROVEN_ARG((size_t)((size_t)tr.total)), PROVEN_ARG((size_t)((size_t)tr.passed)), PROVEN_ARG((size_t)((size_t)tr.failed)));
            if (tr.total == 0)
                low_pf("   (no `test` blocks in this unit — nothing was run, and this says so)\n");
            rc = tr.failed ? 1 : 0;
        }
        // ★★ RFC-0146 — `--run-batch`. 여기까지(읽기 · 검사 · 하강)는 **한 번** 했다. 이제 표준 입력의 줄마다 프로세스를
        //   갈라, 갈린 쪽이 그 줄을 `--run <op> <인자>…` 로 삼아 아래의 여느 길을 그대로 걷고 끝난다. 그래서 한 줄의 출력은
        //   `--run` 을 따로 부른 것의 «여기부터» 와 바이트가 같고, 트랩 · 풀 · 스케줄러의 상태는 줄 사이에 새지 않는다
        //   (새지 않게 걷어 낸 것이 아니라 프로세스가 다르다). 어미는 줄이 끝날 때마다 두 흐름에 같은 표시 줄을 적는다:
        //     `\x1e<차례> rc=<종료 코드>` · `\x1e<차례> sig=<신호>` · `\x1e<차례> timeout`.
        //   첫 줄을 돌리기 전에는 `\x1ebegin` 을 적는다 — 그 앞은 번역하며 나온 말이다.
        if (run_batch && !run_op && !run_refused && !lex.diags.len && !pr.diags.len) {
            proven_size_t cap = 1 << 16, blen = 0;
            char *all = (char *)low_alloc(cap);
            for (size_t got; all && (got = low_stdin_read(all + blen, cap - blen - 1)) > 0; ) {   // ★ proven 의 stdin 읽기 도구
                blen += got;
                if (cap - blen < 2) { char *na_ = (char *)low_realloc(all, cap, cap * 2); if (!na_) { low_free(all); all = NULL; break; } all = na_; cap *= 2; }
            }
            if (!all) { low_fpf(low_stderr(), "E-CLI-BATCH: out of memory reading the batch\n"); return 2; }
            all[blen] = '\0';
            low_pf("\n\x1e" "begin\n"); low_fpf(low_stderr(), "\n\x1e" "begin\n");
            static char *btok[80];
            bool child = false;
            proven_size_t seq = 0;
            for (char *line = all, *nl; *line; line = nl) {
                nl = strchr(line, '\n');
                if (nl) *nl++ = '\0'; else nl = line + strlen(line);
                proven_size_t nt = 0;
                for (char *q = strtok(line, " \t\r"); q && nt < 80; q = strtok(NULL, " \t\r")) btok[nt++] = q;
                if (!nt) continue;
                low_flush(low_stdout()); low_flush(low_stderr());
                pid_t kid = fork();
                if (kid < 0) { low_fpf(low_stderr(), "E-CLI-BATCH: cannot fork\n"); return 2; }
                if (kid == 0) {
                    { int nf_ = open("/dev/null", O_RDONLY); if (nf_ >= 0) { (void)dup2(nf_, 0); close(nf_); } }   // 읽을 것이 없다 — fd 0 을 /dev/null 로(stdio 의 freopen 대신)
                    run_op = btok[0];
                    for (proven_size_t t = 1; t < nt; t++) {
                        int t_ = run_arg_take(btok[t], run_op, run_args, &nrun_args, shaped, &nshaped, &any_bracket,
                                              rawargs, &nraw, sbufs);
                        if (t_ == 2) { low_flush(low_stderr()); _exit(2); }
                        if (t_ == 1) {
                            low_fpf(low_stderr(), "E-CLI-BATCH: `{}` is not a `--run` argument (a batch line is "
                                    "`<op> <argument>…`, split on spaces)\n", proven_arg_cstr(btok[t]));
                            low_flush(low_stderr()); _exit(2);
                        }
                    }
                    child = true;
                    break;
                }
                int st = 0; bool timed_out = false;
                if (batch_limit_s > 0) {
                    struct timespec t0, now; clock_gettime(CLOCK_MONOTONIC, &t0);
                    for (;;) {
                        pid_t w = waitpid(kid, &st, WNOHANG);
                        if (w == kid || w < 0) break;
                        clock_gettime(CLOCK_MONOTONIC, &now);
                        if ((double)(now.tv_sec - t0.tv_sec) + (double)(now.tv_nsec - t0.tv_nsec) / 1e9 > batch_limit_s) {
                            kill(kid, SIGKILL); waitpid(kid, &st, 0); timed_out = true; break;
                        }
                        nanosleep(&(struct timespec){ .tv_nsec = 300000 }, NULL);
                    }
                } else {
                    waitpid(kid, &st, 0);
                }
                char mark[64];
                if (timed_out)            low_bfmt(mark, sizeof mark, "timeout");
                else if (WIFSIGNALED(st)) low_bfmt(mark, sizeof mark, "sig={}", PROVEN_ARG((int)(WTERMSIG(st))));
                else                      low_bfmt(mark, sizeof mark, "rc={}", PROVEN_ARG((int)(WEXITSTATUS(st))));
                low_pf("\n\x1e{} {}\n", PROVEN_ARG((size_t)((size_t)seq)), proven_arg_cstr(mark)); low_fpf(low_stderr(), "\n\x1e{} {}\n", PROVEN_ARG((size_t)((size_t)seq)), proven_arg_cstr(mark));
                seq++;
            }
            if (!child) {
                low_flush(low_stdout()); low_flush(low_stderr());
                low_free(all);
                low_ir_free(heap, &ir);
                return 0;
            }
        } else if (run_batch && !run_op) {
            rc = rc ? rc : 1;   // 거절됐다 — 위에서 까닭을 말했다. 줄은 하나도 돌리지 않는다
        }
        if (run_op && !run_refused && !lex.diags.len && !pr.diags.len) {
            // ★ RFC-0030 D2′ — 엔트리(main)가 cap 파라미터를 선언했으면 CLI 의 나머지는
            //   **프로그램 인자**다: cap 자리는 불투명 토큰으로 채우고, 원문 문자열이
            //   `count`/`arg` 가 읽는 목록이 된다. 다른 op 의 --run 규칙은 불변.
            // ★★★★ **권한 자리는 어느 op 에서든 채운다** (X-0033 ⓐ, 소유자 선택 2026-09-19).
            //   전에는 `main` 에서만 채웠다. 그래서 `cap` 을 받는 **증인 프로그램**은 VM 으로
            //   부를 수가 없었고(`E-VM-ARITY`), 이 저장소의 오라클 — 두 뒤끝이 같은 답을 내는가 —
            //   이 인증서 검증 경로에서 **통째로 끊겨 있었다**(certverify·x509dump·anchorfind 셋은
            //   네이티브로만 돌려 봤다 = VM 쪽은 아무도 안 봤다).
            //   ☞ 파라미터 종류표(`param_cap` 비트마스크)가 **이미** 어느 자리가 권한인지 안다.
            //     권한 없는 op 은 아래 옛 길을 그대로 타므로 골든의 `--run` 자리들은 안 바뀐다.
            const low_ir_def_t *run_d = NULL;
            {
                proven_size_t rl = strlen(run_op);
                for (proven_size_t q = 0; q < ir.ndefs; q++)
                    if (ir.defs[q].name.size == rl &&
                        memcmp(ir.defs[q].name.ptr, run_op, rl) == 0) { run_d = &ir.defs[q]; break; }
            }
            bool is_main = strcmp(run_op, "main") == 0;
            const low_ir_def_t *entry_d = (is_main && run_d) ? run_d : NULL;
            bool entry_caps = entry_d && entry_d->param_cap;
            // ★★★ **모자랄 때만 채운다.** 옛 규칙은 CLI 인자를 파라미터에 **자리대로** 실었고,
            //   권한 자리에도 그렇게 실렸다(그 값은 안 쓰인다). 그 규칙을 그대로 두지 않으면
            //   이미 있는 부름 695 자리와 차등 훑기가 **다른 뜻**이 된다 — 실제로 한 번
            //   그렇게 갈라졌다(2026-09-19: VM 은 남는 인자를 조용히 버리고 네이티브는 거절했다).
            //   ⇒ 인자를 **덜 준 경우에만** 권한 자리를 채운다. 그러면 옛 부름은 한 글자도 안 바뀐다.
            // ★ RFC-0151 §9.4.1 — 128 비트 매개변수를 가진 op 은 모양 있는 길로 간다(그 길의 인자가 128 비트 읽기를 싣는다)
            if (!is_main && run_d && run_d->param_w128 && !any_bracket) any_bracket = true;
            proven_size_t given_n = any_bracket ? nshaped : nrun_args;
            bool op_caps = !is_main && run_d && run_d->param_cap && given_n < run_d->nparams;
            proven_u8str_view_t pargs[64];
            low_ir_arg_t captoks[LOW_HDR_MAXP];
            low_ir_arg_t mixed[LOW_HDR_MAXP];
            proven_size_t nmixed = 0;
            if (entry_caps) {
                for (proven_size_t q = 0; q < nraw && q < 64; q++)
                    pargs[q] = proven_u8str_view_from_cstr(rawargs[q]);
                memset(captoks, 0, sizeof captoks);
            }
            if (op_caps) {
                // 파라미터를 왼쪽부터 걸으며 권한 자리는 **빈 토큰**으로, 나머지는 CLI 인자로 채운다.
                memset(mixed, 0, sizeof mixed);
                proven_size_t take = 0;
                for (proven_size_t p = 0; p < run_d->nparams && p < LOW_HDR_MAXP; p++) {
                    if ((run_d->param_cap >> p) & 1u) { nmixed++; continue; }   // 권한 = 0 토큰
                    if (any_bracket) {
                        if (take < nshaped) mixed[nmixed] = shaped[take++];
                    } else if (take < nrun_args) {
                        mixed[nmixed] = (low_ir_arg_t){ .is_slice = false, .v = run_args[take++] };
                    }
                    nmixed++;
                }
            }
            low_ir_run_result_t rr =
                entry_caps
                  ? low_ir_run_argv(&ir, proven_u8str_view_from_cstr(run_op),
                                    captoks, entry_d->nparams, heap, &ir.diags, pargs, nraw)
                  : op_caps
                  ? low_ir_run_argv(&ir, proven_u8str_view_from_cstr(run_op),
                                    mixed, nmixed, heap, &ir.diags, NULL, 0)
                  : any_bracket
                  ? low_ir_run_argv(&ir, proven_u8str_view_from_cstr(run_op),
                                    shaped, nshaped, heap, &ir.diags, NULL, 0)
                  : low_ir_run_written(&ir, proven_u8str_view_from_cstr(run_op),
                                       run_args, nrun_args, shaped, nshaped, heap, &ir.diags);   // 적힌 수를 곁들인다(RFC-0151 §8-8)
            if (rr.ok) {
                low_pf("{}(", proven_arg_cstr(run_op));
                if (entry_caps) {
                    for (proven_size_t q = 0; q < nraw; q++) low_pf("{}{}", proven_arg_cstr(q ? ", " : ""), proven_arg_cstr(rawargs[q]));
                } else if (any_bracket) {
                    for (proven_size_t i = 0; i < nshaped; i++) {
                        if (i) low_pf(", ");
                        if (shaped[i].is_flt) {   // 비트가 아니라 **값**을 찍는다(`.0` 을 지킨다)
                            double dv; memcpy(&dv, &shaped[i].v, 8);
                            char fb[40]; int fn = low_bfmt(fb, sizeof fb, "{:g}", PROVEN_ARG((double)(dv)));   /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
                            bool dot = false;
                            for (int q = 0; q < fn; q++)
                                if (fb[q] == '.' || fb[q] == 'e' || fb[q] == 'n' || fb[q] == 'i') dot = true;
                            low_pf("{}{}", proven_arg_cstr(fb), proven_arg_cstr(dot ? "" : ".0")); continue;
                        }
                        // ★ 부호 없는 매개변수의 인자는 **부호 없이** 되비춘다(결함 노트 #19) —
                        //   값은 옳은데 메아리가 `-1` 이면 읽는 사람이 값을 의심한다.
                        if (!shaped[i].is_slice && run_d && i < LOW_MAX_PARAMS && ((run_d->param_w128 >> i) & 1u) && (shaped[i].wide & 1)) {
                            low_print128(shaped[i].vlo, shaped[i].vhi, ((run_d->param_w128s >> i) & 1u) != 0);   // ★ RFC-0151 §9.4.1
                            continue;
                        }
                        if (!shaped[i].is_slice) {
                            bool u_ = false;
                            for (proven_size_t q = 0; q < ir.ndefs && i < LOW_MAX_PARAMS; q++)
                                if (ir.defs[q].name.size == strlen(run_op) &&
                                    memcmp(ir.defs[q].name.ptr, run_op, ir.defs[q].name.size) == 0) {
                                    u_ = ((ir.defs[q].param_u64 >> i) & 1u) != 0; break;
                                }
                            if (u_ && shaped[i].v < 0) low_pf("{}", PROVEN_ARG((unsigned long long)((unsigned long long)shaped[i].v)));
                            else                       low_pf("{}", PROVEN_ARG((long long)((long long)shaped[i].v)));
                            continue;
                        }
                        low_pf("[");
                        for (proven_size_t j = 0; j < shaped[i].n; j++)
                            low_pf("{}{}", proven_arg_cstr(j ? "," : ""), PROVEN_ARG((unsigned)((unsigned)shaped[i].bytes[j])));
                        low_pf("]");
                    }
                } else {
                    for (proven_size_t i = 0; i < nrun_args; i++) {
                        bool u_ = false;   // ★ 부호 없는 매개변수는 부호 없이 되비춘다 (#19)
                        for (proven_size_t q = 0; q < ir.ndefs && i < LOW_MAX_PARAMS; q++)
                            if (ir.defs[q].name.size == strlen(run_op) &&
                                memcmp(ir.defs[q].name.ptr, run_op, ir.defs[q].name.size) == 0) {
                                u_ = ((ir.defs[q].param_u64 >> i) & 1u) != 0; break;
                            }
                        if (u_ && run_args[i] < 0)
                            low_pf("{}{}", proven_arg_cstr(i ? ", " : ""), PROVEN_ARG((unsigned long long)((unsigned long long)run_args[i])));
                        else
                            low_pf("{}{}", proven_arg_cstr(i ? ", " : ""), PROVEN_ARG((long long)((long long)run_args[i])));
                    }
                }
                low_pf(") = {}\n", proven_arg_cstr(rr.text));
                // ★ mut 슬라이스로 **쓴 값**을 되보여 준다 — 안 보이면 쓰기 op 는 검증할 수가 없다.
                //   (C 백엔드도 똑같이 찍는다: 골든의 차등 검사가 두 텍스트를 그대로 비교한다.)
                for (proven_size_t i = 0; i < nshaped && any_bracket; i++) {
                    if (!shaped[i].is_slice) continue;
                    low_pf("  arg{} (written) = [", PROVEN_ARG((size_t)((size_t)i)));
                    for (proven_size_t j = 0; j < shaped[i].n; j++)
                        low_pf("{}{}", proven_arg_cstr(j ? "," : ""), PROVEN_ARG((unsigned)((unsigned)shaped[i].bytes[j])));
                    low_pf("]\n");
                }
            }
            rc = rr.ok ? 0 : 1;
        } else if (want_ir) {
            rc = ir.ok ? 0 : 1;
        }
        dump_diags("ir diagnostics", &ir.diags);
        low_ir_free(heap, &ir);
    } else if (want_emitevents) {
        // ★ 차용 이벤트만 낸다 — 진단은 stderr 로 가고, **표준출력은 사실만** 나른다.
        low_region_set_emit_events(true);
        low_region_result_t rr = low_region(heap, &pr);
        rc = rr.ok ? 0 : 1;
    } else if (want_check) {
        feed_absorb_allow(path);
        low_check_result_t cr = low_check(heap, &pr);
        low_typecheck_result_t tr = low_typecheck(heap, &pr);
        low_contract_result_t kr = low_contract(heap, &pr);
        low_region_result_t rr = low_region(heap, &pr);
        dump_diags("effect diagnostics", &cr.diags);
        dump_diags("type diagnostics", &tr.diags);
        dump_diags("contract diagnostics", &kr.diags);
        dump_diags("region diagnostics", &rr.diags);
        // ★★★ **파싱조차 못 한 프로그램에 초록불을 주고 있었다.**
        //   `if c . return 1 .` 은 E-STMT-NODO(파스 **오류**)를 인쇄한 다음
        //   `== check: ok ==` 와 **종료코드 0** 을 냈다. 도구가 자기가 못 읽은 것을
        //   "검사했다" 고 말한 것이다 — 이 언어가 금지하는 거짓말의 가장 순수한 형태다.
        //   렉스/파스 진단은 **모든 뒤 단계의 전제**다. 그것이 깨지면 뒤의 초록불은 무의미하다.
        bool ok = cr.ok && tr.ok && kr.ok && rr.ok && pr.ok;

        // ★ 정직성: --check 는 **타입·effect·계약·영역**을 본다. 그것이 초록불이어도
        //   op 이 **낮아지지 않으면 실행되지 않는다**(S5 코어 밖). 지금까지 --check 는
        //   그것을 말하지 않았다 — 도구가 검사한 것보다 **많이 주장하고 있었다.**
        //   이 언어가 금지하는 바로 그것이다. 이제 말한다.
        if (ok) {
            low_ir_set_author_warnings(true);          // ★ 저자를 향한 경고는 `--check` 에서 켠다
            if (g_stack_report_on) low_pf("pool-report: op · values made on the deepest path before a reclaim / pool (RFC-0150 §8-11)\n");
            low_ir_t ir2 = low_ir_build(heap, &pr);
            low_ir_set_author_warnings(false);
            proven_size_t nlow = 0;
            for (proven_size_t i = 0; i < ir2.ndefs; i++) if (!ir2.defs[i].lowered) nlow++;
            // ★★ IR 이 **단위 자체를 거절했다면**(E-IR-LIMIT — op 이 너무 많다) --check 는
            //   초록불일 수 없다. 그런데 그랬다: 앞의 256 개가 멀쩡히 낮아지고 나머지는 그냥
            //   **사라지므로** nlow == 0 이 되고, 거절 진단이 **한 번도 인쇄되지 않았다.**
            //   도구가 내부적으로 거절해 놓고 "ok" 라고 말했다 — 검사한 것보다 **많이 주장했다.**
            //   ★ 단 **단위 거절(E-IR-LIMIT)만** 이다. E-IR-UNSUP 은 "도구가 아직 못 한다" 이지
            //     "네 프로그램이 틀렸다" 가 아니다 — 그것까지 오류로 만들면 **오진**이 된다(교훈 5).
            // ★★ 규칙을 **정직하게 일반화한다**: `E-IR-UNSUP` 만이 "도구가 아직 못 한다" 이고,
            //   나머지 IR 오류는 전부 **프로그램이 틀렸다** 이다 ⇒ --check 는 초록불일 수 없다.
            //   ★ 전엔 `E-IR-LIMIT` 하나만 거절 신호로 봤다. 그래서 `E-FIELD-MARK`(구조체 필드의
            //     모르는 표기) 같은 새 오류가 나면 IR 은 거절하는데 `--check` 는 **ok 라고 말했다.**
            //     예외 목록을 손으로 유지하는 검사는 **반드시 뒤처진다.**
            bool refused = false;
            for (proven_size_t i = 0; i < ir2.diags.len; i++) {
                const low_diag_t *d2 = PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i);
                if (d2->sev == LOW_SEV_ERROR && strcmp(d2->code, "E-IR-UNSUP") != 0) refused = true;
            }
            if (refused) {
                dump_diags("lowering diagnostics", &ir2.diags);
                low_pf("   ^ the tool REFUSED this compilation unit. `--check` cannot be green on a "
                       "unit the compiler will not take.\n");
                ok = false;
            } else if (nlow) {
                // ★ 두 가지를 **가른다** — 이 구분이 중요하다:
                //   E-IR-UNDEF  = 이름이 없다 → **프로그램이 틀렸다.** 오류다.
                //   그 밖(UNSUP) = 구현이 아직 못 한다 → **주의**다. 프로그램은 옳을 수 있다.
                bool undef = false;
                for (proven_size_t i = 0; i < ir2.diags.len; i++)
                    if (strcmp(PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i)->code, "E-IR-UNDEF") == 0)
                        undef = true;
                dump_diags("lowering diagnostics", &ir2.diags);
                if (undef) {
                    low_pf("   ^ an undefined name is not a missing feature — the program is wrong.\n");
                    ok = false;
                } else {
                    low_pf("   note: {} op(s) pass every static check but CANNOT be lowered "
                           "(outside the S5 core) — they will not run. `--ir` names them.\n", PROVEN_ARG((size_t)(nlow)));
                }
            } else {
                // ★★★ **낮춤의 «주의» 도 `--check` 가 보여 준다** (2026-09-07).
                //   여기까지 오면 거절도 없고 못 낮춘 op 도 없다 — 그런데 그때 **경고는
                //   한 줄도 안 보였다.** `W-CONTRACT-IGNORED`(진입 계약이 못 세우는 절)가
                //   `--ir` 에서만 보이면, 그 경고가 향하는 사람은 **못 본다**: 저자는 보통
                //   `--check` 를 부른다.
                //   ☞ *경고는 그것을 읽어야 할 사람의 눈앞에 나와야 한다. 안 보이는 경고는 없는 것이다.*
                proven_size_t nwarn = 0;
                for (proven_size_t i = 0; i < ir2.diags.len; i++)
                    if (PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i)->sev == LOW_SEV_WARNING) nwarn++;
                if (nwarn) dump_diags("lowering diagnostics", &ir2.diags);
            }
            low_ir_free(heap, &ir2);
        }
        low_pf("== check: {} ==\n", proven_arg_cstr(ok ? "ok" : "violations"));
        // ★ JSON 모드에서는 **판정도 한 줄**로 낸다. 진단만 기계가 읽고 결론은 산문에서
        //   긁어야 한다면 절반만 구조화한 것이다 — 그 절반이 도구를 깨뜨린다.
        if (g_diag_json)
            low_fpf(low_stderr(), "{{\"result\":\"{}\",\"exit\":{}}}\n", proven_arg_cstr(ok ? "ok" : "violations"), PROVEN_ARG((int)(ok ? 0 : 1)));
        rc = ok ? 0 : 1;
        proven_array_destroy(&cr.diags);
        proven_array_destroy(&tr.diags);
        proven_array_destroy(&kr.diags);
        proven_array_destroy(&rr.diags);
    } else {
        // ★★ 기본 모드는 **옛 트리워킹 인터프리터**(low_eval.c, 1422 줄)를 돌렸다.
        //   그리고 그것이 돌리는 것은 **명세에 없는 두 번째 언어**였다:
        //     let a 6 ; let b 7        ← `be` 가 없다
        //     return fn x to expr …    ← fn 람다
        //     print · record · list · map · `;`
        //   SPEC-002 어휘 목록에 **하나도 없다.** 명세는 한 언어를 말하고, 도구의 **기본 모드**는
        //   다른 언어를 실행하고 있었다 — 한 저장소 안의 **검사되지 않는 두 언어**.
        //   이 프로젝트가 금지하는 것의 가장 큰 사례다(PRINCIPLES.md §0).
        //   ★ 그리고 그것이 `fn`·`as`·`fail`·`give`·`unit` 이 살아 있던 **유일한 이유**였다.
        //   지웠다. 이제 무엇을 할지 **말해야** 한다 — 도구가 마음대로 고르지 않는다.
        low_fpf(low_stderr(),
                "{}: say what you want done — there is no default mode any more.\n"
                "  the old tree-walking interpreter (and the second, undocumented language it ran)\n"
                "  has been deleted: THE LANGUAGE IS ONE. use --check / --run OP / --ir / --test / --doc.\n\n",
                proven_arg_cstr(argv[0]));
        print_usage(argv[0]);   // ★ 무엇을 잘못했는지 말했으면, 무엇이 가능한지도 말한다
        rc = 2;
    }
    if ((lex.diags.len || pr.diags.len || !pr.ok) && rc != 2) rc = 1;   // ★ 파스 오류는 `pr.ok` 에만 남는다(위 2026-09-27)

    if (pr.forms) heap.free_fn(heap.ctx, pr.forms);
    proven_array_destroy(&pr.diags);
    low_free(node_mem);
    proven_array_destroy(&lex.tokens);
    proven_array_destroy(&lex.diags);
    low_free(buf);
    return rc;
}
