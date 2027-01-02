#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* main_say.c — 토큰과 진단을 찍는다(사람이 읽는 꼴 · `--diag-json`). */
#include "main_priv.h"

bool read_file(const char *path, proven_byte_t **out_buf, proven_size_t *out_len) {   // ★ W-20261113-1122 — proven 의 파일 읽기(전엔 fopen · fseek · fread)
    return low_read_file(path, 0, out_buf, out_len, NULL) == 0;
}

void dump_tokens(const low_lex_result_t *lex) {
    low_pf("== tokens ({}) ==\n", PROVEN_ARG((size_t)((size_t)lex->tokens.len)));
    for (proven_size_t i = 0; i < lex->tokens.len; i++) {
        const low_token_t *t = PROVEN_ARRAY_GET(&lex->tokens, low_token_t, i);
        low_pf("{:3}:{:<3} {:<8}", PROVEN_ARG((unsigned)(t->line)), PROVEN_ARG((unsigned)(t->col)), proven_arg_cstr(low_tok_kind_name(t->kind)));
        if (t->kw) low_pf(" kw#{}", PROVEN_ARG((int)((int)t->kw)));
        // ★ 렉심은 **비어 있어도 찍는다**(`''`). `if (size)` 로 생략하니 빈 문자열 리터럴 `""` 이
        //   렉심 없는 줄이 됐고, check-regexlex 의 줄 파서가 그 줄을 **조용히 버렸다** — 두 렉서가
        //   같은데 대조기가 발산을 보고했다. 빈 문자열을 쓴 첫 픽스처(vm_str)가 드러낸 잠복 결함.
        //   토큰이 있으면 렉심 자리도 있어야 한다 — 없음과 빈 것은 다르다.
        low_puts(low_stdout(), "  '"); { const proven_u8str_view_t b = low_tok_body(t); low_write(low_stdout(), b.ptr, b.size); } low_putc(low_stdout(), '\'');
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
bool g_diag_json = false;
const char *g_only_file = NULL;   // ★ RFC-0187 M5 — 단위가 파일 하나면 파일 없는 진단의 파일은 그것이다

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
void expl_json(const char *rule, const char *sev, const char *phase,
                      const char *file, unsigned line, unsigned col, const char *promise,
                      const char *fact, const char *relation, const char *msg,
                      const char *repair, const low_edit_t *edit) {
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
    if (edit && edit->cert != LOW_EDIT_NONE) {
        const char *cert_s = (edit->cert == LOW_EDIT_CERTAIN) ? "certain" : "guess";
        low_fpf(low_stderr(),
                ",\"edit\":{{\"from\":{{\"line\":{},\"col\":{}}},\"to\":{{\"line\":{},\"col\":{}}},\"text\":",
                PROVEN_ARG((unsigned)edit->from_line), PROVEN_ARG((unsigned)edit->from_col),
                PROVEN_ARG((unsigned)edit->to_line),   PROVEN_ARG((unsigned)edit->to_col));
        json_str(low_stderr(), edit->text);
        low_puts(low_stderr(), ",\"certainty\":");
        json_str(low_stderr(), cert_s);
        low_puts(low_stderr(), "}");
    }
    low_puts(low_stderr(), "}\n");
}

// ★ 한 파일에서 온 나무 전체에 그 파일 경로를 새긴다 (단계 V).
void cst_stamp_file(low_cst_t *nd, const char *file) {
    if (!nd) return;
    nd->file = file;
    for (proven_size_t i = 0; i < nd->nkids; i++) cst_stamp_file(nd->kids[i], file);
}

void dump_diags(const char *what, const proven_array_t *diags) {
    if (!diags->len) return;
    if (g_diag_json) {
        // phase = `what` 의 첫 낱말 ("parse diagnostics" → "parse").
        char phase[32]; (void)low_bcopy(phase, sizeof phase, what, strcspn(what, " "));
        for (proven_size_t i = 0; i < diags->len; i++) {
            const low_diag_t *d = PROVEN_ARRAY_GET(diags, low_diag_t, i);
            // ★ 규칙을 어긴 것이 진단이다 — relation 은 언제나 `violates`.
            // ★ 수리는 **한 곳에서** 온다: 방출 자리가 채웠으면 그것, 아니면 레지스트리.
            //   (`low_repair.c` — 코드가 수리를 결정하는 자리만 표에 있다.)
            expl_json(d->code, sev_name(d->sev), phase, d->file ? d->file : g_only_file, d->line, d->col,
                      NULL, NULL, "violates", low_diag_text(d),
                      d->repair ? d->repair : low_repair_for(d->code),
                      d->edit.cert != LOW_EDIT_NONE ? &d->edit : NULL);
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
