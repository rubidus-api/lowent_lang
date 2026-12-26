// low_check_target.c — toplevel, package, asm, FFI, capabilities, target/profile, MMIO/reserve/ISR checks (see low_check_priv.h).
#include "low_check_priv.h"

void ck_toplevel(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE || kw == LOW_KW_USE || kw == LOW_KW_FN || kw == LOW_KW_PROC ||
            kw == LOW_KW_STRUCT || kw == LOW_KW_ENUM || kw == LOW_KW_TYPE || kw == LOW_KW_NEWTYPE ||
            kw == LOW_KW_ACTOR || kw == LOW_KW_TRAIT || kw == LOW_KW_CONTRACT || kw == LOW_KW_TEST ||
            kw == LOW_KW_LET || kw == LOW_KW_VAR)   // ★ 모듈 수준 상수(`let`)/가변 전역(`var`)
            continue;   // ☞ 톱레벨 `var` 는 **여기서 안 잡는다** — 뒷단이 E-IR-UNSUP 으로
                        //   거절한다(가변 전역은 안전장치가 아직 없다, RFC-0029). 그 진단이
                        //   더 정확하므로 이 게이트가 가로채지 않는다.
        proven_u8str_view_t h = f->kids[0]->tok.lex;
        if (veq(h, "build") || veq(h, "package")) continue;   // 문맥 낱말(선언 자리 전용)
        // ★ `export let …` / `export test …` 는 **머리가 `export` 로 남는다** — 벗기기가
        //   fn·proc·struct·enum·type·newtype·actor·trait 만 벗기기 때문이다(low_cst.c).
        //   그때 위의 일반 문구는 «선언 머리로 시작하라» 고만 말해 **원인을 안 말한다**:
        //   쓴 사람은 선언 머리(`let`)를 이미 적었고, 틀린 것은 **거기에 `export` 를 붙인 것**이다
        //   (결함 노트 #76, 2026-09-16).
        // ★ 밀려난 것이 **문장**이면 원인은 «선언 머리를 안 썼다» 가 아니라 «앞의 `end` 가
        //   op 을 먼저 닫았다» 이다. 제어 머리는 `do` 없이도 **뒤따르는 한 문장**을 몸으로
        //   삼으므로(`if c . return 1 .` ≡ `if c . do return 1 . end`), `if` 에 `do` 를 안 쓰고
        //   `end` 를 적으면 그 `end` 가 **op 의 끝**이 된다 — 뒤 문장들이 통째로 밖으로 나온다.
        //   전에는 그 자리에서 이 진단과 `E-RETURN-PARTIAL` 만 나와 **원인을 아무도 말하지
        //   않았다**(결함 노트 #29, 2026-09-16).
        if (kw == LOW_KW_RETURN || kw == LOW_KW_SET || kw == LOW_KW_IF || kw == LOW_KW_WHILE ||
            kw == LOW_KW_GUARD || kw == LOW_KW_MATCH || kw == LOW_KW_BREAK ||
            kw == LOW_KW_CONTINUE) {
            emit(out, "E-TOPLEVEL",
                 "this is a STATEMENT, and it sits outside every op body — an `end` above it "
                 "closed the op earlier than you meant. The usual cause is a control head written "
                 "without `do`: `if <cond> .` alone takes the ONE statement that follows as its "
                 "body, so the `end` written for the `if` ends the OP instead. Write the body as "
                 "`if <cond> do … end` whenever it holds more than one statement",
                 f->line);
            continue;
        }
        if (veq(h, "export") || veq(h, "unsafe") || veq(h, "extern")) {
            emit(out, "E-TOPLEVEL",
                 "`export` · `unsafe` · `extern` attach to a DECLARATION that can be named from "
                 "another module — fn · proc · struct · enum · type · newtype · actor · trait. What "
                 "follows here is none of those. A module constant (`let`), a module variable (`var`) "
                 "and a `test` block CANNOT be exported: a constant is not part of the module surface "
                 "(hand it out through an op — `fn limit output u64 . do return 100 . end`), and a "
                 "test belongs to the module that owns it. Written this way the modifier stays as the "
                 "form's head and the declaration under it is never seen at all",
                 f->line);
            continue;
        }
        emit(out, "E-TOPLEVEL",
             "a top-level form must begin with a DECLARATION head — module · use · fn · "
             "proc · struct · enum · type · newtype · actor · trait · contract · test · "
             "let (module constant) · build · package. This one is none of those, so the tool "
             "would SILENTLY IGNORE it. That is how a `drop <T> …` written as a destructor "
             "(RFC-0026 has no such surface yet) gets swallowed with no error and no effect — a "
             "form the spec neither accepts-and-runs nor rejects is the lie PRINCIPLES.md §0 is about",
             f->line);
    }
}

void ck_package(low_check_result_t *out, const low_parse_result_t *pr) {
    static const char *KEYS[] = { "name", "version", "description", "date", "authors", "license" };
    bool any = false, has_name = false, has_ver = false;
    proven_u32 first_line = 0;
    bool dup[6] = { false, false, false, false, false, false };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) continue;
        if (!veq(f->kids[0]->tok.lex, "package")) continue;
        if (!any) { any = true; first_line = f->line; }
        if (f->nkids < 3 || !ck_atom(f->kids[1])) {
            emit(out, "E-PKG-FORM",
                 "the manifest form is `package <key> <value> .` — the same shape as "
                 "`build tier t0 .`, so there is ONE idiom for declarations, not two. "
                 "(RFC-0031 §6.1 drew it as a `package … end` block; that would need a new "
                 "KEYWORD, and the closed vocabulary is 43 for a reason)", f->line);
            continue;
        }
        proven_u8str_view_t k = f->kids[1]->tok.lex;
        proven_size_t ki = 6;
        for (proven_size_t q = 0; q < 6; q++) if (veq(k, KEYS[q])) ki = q;
        if (ki == 6) {
            emit(out, "E-PKG-KEY",
                 "unknown key in `package`. The manifest keys are a CLOSED set: name · version · "
                 "description · date · authors · license. A key nobody reads is a key nobody "
                 "checks — and this file exists precisely so a tool can trust it WITHOUT reading "
                 "the whole source (RFC-0031 §6.1)", f->line);
            continue;
        }
        if (dup[ki] && ki != 4)   // authors 는 여럿일 수 있다
            emit(out, "E-PKG-DUP",
                 "this manifest key is declared twice. An identity has ONE value — with two, every "
                 "tool that reads the manifest must pick, and they will not all pick the same one",
                 f->line);
        dup[ki] = true;
        if (ki == 0) has_name = true;
        if (ki == 1) {
            has_ver = true;
            if (!ck_semver(f->kids[2]->tok.lex))
                emit(out, "E-PKG-VERSION",
                     "`version` must be a semver triple like \"1.4.0\" (RFC-0023 requires a "
                     "VERIFIED semver — a version string nobody parses cannot ORDER releases, and "
                     "ordering releases is the only thing a version is for)", f->line);
        }
    }
    if (!any) return;            // 매니페스트가 없으면 아무것도 요구하지 않는다
    if (!has_name)
        emit(out, "E-PKG-NONAME",
             "this unit declares `package` keys but no `name`. An identity file with no identity "
             "is decoration", first_line);
    if (!has_ver)
        emit(out, "E-PKG-NOVERSION",
             "this unit declares `package` keys but no `version`. Without one nothing downstream "
             "can pin or order this package (RFC-0023)", first_line);
}



// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **할당 = 명시 권한** (RFC-0043 D1) — *ambient 힙은 없다*
//
//   대부분의 언어는 `new`/`malloc` 이 **암묵 전역 힙**에서 할당한다: 요청하지 않았고,
//   제어할 수 없고, **숨은 의존**이고, **ambient 권한**이다.
//
//   RFC-0043 D1: *"할당하려면 **allocator 를 인자로 받아야** 한다. 전역/ambient 힙 op 없음."*
//   그런데 **아무것도 강제되지 않았다**: `effects alloc` 이라 적고 **아무것도 안 받아도** 통과했다.
//   즉 **"이 op 은 할당한다" 는 선언만 있고, 어디서 할당하는지는 아무도 묻지 않았다.**
//
//   ⇒ `effects alloc` 인 op 은 **할당 권한을 인자로 받아야** 한다:
//        · `cap allocator`  — 명시 capability (D1)
//        · `region <r>`     — arena/bump (D7: *"region = allocator 종류 + 수명"*)
//      둘 다 *"어디서 할당하는가"* 를 말한다. 없으면 **E-ALLOC-NOCAP**.
//
//   ★ 그리고 **계층 게이트**(RFC-0039 D4)가 이미 t0/t1 에서 `alloc` 을 거부한다 ⇒
//     *"ATtiny 에 malloc"* 은 **이미 정적으로 차단**돼 있다(RFC-0043 D6).
// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **인라인 asm — 검증할 수 없는 탈출구다. 그래서 *격리* 한다.** (RFC-0041 D1/D7)
//
//   컴파일러는 템플릿 **안을 못 읽는다**(어셈블러의 몫). 즉 asm 안에서는 **모든 불변식이
//   깨질 수 있고, 도구는 그것을 볼 수 없다.** 볼 수 없으면 **가둔다**:
//
//     · `unsafe`      — 못 보는 것을 정직하게 표시한다
//     · `cap machine` — 기계 명령을 낼 **권리를 건네받는다**(주변적 권한이 아니다)
//     · `effects unsafe` — 그리고 **시그니처에 실린다**(호출자가 안다)
//     · target ISA    — 이식성이 **없다**. 도구는 있는 척하지 않는다.
//
//   ★ 그리고 `options pure` 는 **컴파일러에게 하는 약속**이다: "부작용 없음 — 지워도 되고
//     합쳐도 된다." 그런데 같은 op 이 `effects io`/`state` 를 선언했다면 **두 말이 서로를
//     부정한다.** 둘 중 하나는 거짓말이고, **검사되지 않는 중복은 거짓말로 썩는다**(§0).
// ★★★ **asm 은 op 의 절로도, 몸의 문장으로도 온다** (RFC-0042 D11) — 격리는 **같아야 한다.**
//   몸 안의 `asm <타깃> … .` 문장을 찾는다(그 다음 텍스트 리터럴이 템플릿이다 — low_ir 가 짝짓는다).
static const low_cst_t *ck_asm_stmt_find(const low_cst_t *nd) {
    if (!nd || nd->kind != LOW_CST_FORM) return NULL;
    if (nd->nkids > 0 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE &&
        veq(nd->kids[0]->tok.lex, "asm")) return nd;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (!k) continue;
        if (k->kind == LOW_CST_FORM || k->kind == LOW_CST_BLOCK) {
            const low_cst_t *hit = NULL;
            if (k->kind == LOW_CST_BLOCK) {
                for (proven_size_t j = 0; j < k->nkids && !hit; j++) hit = ck_asm_stmt_find(k->kids[j]);
            } else hit = ck_asm_stmt_find(k);
            if (hit) return hit;
        }
    }
    return NULL;
}

// ★★★★★ **op 이 `asm` 을 가지는가 — 절이든 문장이든** (2026-09-04, WO-0187).
//   `ck_asm` 은 그런 op 에 `effects unsafe` 를 **요구**하고(E-ASM-NOEFFECT), 효과 워크는 그것을
//   **세야** 한다. 그런데 워크는 **문장 자리의 `asm` 만** 봤다: 헤더 절로 쓴
//   `unsafe proc wait_irq . … effects unsafe . asm cortex_m .` 은 못 세어, 요구대로 선언한 op 이
//   *"선언했는데 안 한다"*(W-EFFECT-OVER)로 경고됐다 — **요구와 계수가 서로를 부정한다.**
//   ⇒ 같은 병의 **셋째 자리**다(문장 asm 2026-08 · 장치 레지스터 2026-09-04 · 여기).
//     그래서 이번엔 판정을 **함수 하나로 뽑아** 요구하는 쪽과 세는 쪽이 **같은 것**을 부른다.
//   ☞ *두 곳이 같은 사실을 따로 판정하면 언젠가 갈린다 — 세 번 갈렸으면 함수로 만든다.*
bool ck_op_has_asm(const low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) return false;
    for (proven_size_t j = 2; j < f->nkids; j++)
        if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "asm")) return true;   // 헤더 절
    low_op_header_t h = low_op_header((low_cst_t *)f);
    if (h.body)
        for (proven_size_t j = 0; j < h.body->nkids; j++)
            if (ck_asm_stmt_find(h.body->kids[j])) return true;                    // 몸의 문장
    return false;
}
void ck_asm(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        proven_size_t as = 0, ae = 0;
        for (proven_size_t j = 2; j < f->nkids; j++) {
            if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "asm")) continue;
            as = j + 1; ae = as;
            while (ae < f->nkids && ck_atom(f->kids[ae]) && !ck_clause_word(f->kids[ae]->tok.lex)) ae++;
            break;
        }
        low_op_header_t h = low_op_header(f);
        // ★ 절이 없으면 **몸**을 본다 — 문장 asm 도 같은 문을 지난다.
        const low_cst_t *stmt = NULL;
        if (as == 0 && h.body) {
            for (proven_size_t j = 0; j < h.body->nkids && !stmt; j++)
                stmt = ck_asm_stmt_find(h.body->kids[j]);
            if (!stmt) continue;
        } else if (as == 0) continue;
        proven_u32 ln = stmt ? stmt->kids[0]->tok.line : f->kids[1]->tok.line;

        if (!f->is_unsafe)
            emit(out, "E-ASM-NOUNSAFE",
                 "inline assembly without `unsafe`. The compiler does NOT read the template — "
                 "inside it, every invariant this language enforces can be broken and the tool "
                 "cannot see it. What cannot be checked must at least be MARKED", ln);

        bool has_cap = false, unsafe_eff = false, pure_opt = false, dirty_eff = false;
        for (proven_size_t q = 0; q < h.np; q++)
            for (proven_size_t z = h.p[q].ts; z < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "machine")) has_cap = true;
        // ★★★ **`vector N .` 이 곧 권한이다 — 여기서도** (RFC-0042 D5-b → D11, 2026-08-03).
        //
        //   ISR·리셋 진입은 **인자를 받을 수 없다**(E-ISR-PARAMS) ⇒ `cap machine` 을 영원히
        //   들 수 없다. 그리고 그것을 **건네받을 수도 없다**: D5-b 의 권한은 피호출자에게
        //   미치면 안 되므로(미치면 그 문이 샌다) `wait_irq k .` 같은 asm op 을 부를 길이 없다.
        //   ⇒ 리셋의 끝이 `while true . do end` — **바쁜 대기**였다. 배터리가 있는 기계에서
        //     `wfi` 와 그것의 차이가 전부다.
        //
        //   그래서 같은 논증을 그대로 세운다: **하드웨어가 불렀다는 사실이 그 권한이다.**
        //   ★ 그리고 이 권한도 **샐 수 없다** — 문이 정확히 하나 폭이다: 명령은 **그 op 의 몸
        //     안에서만** 나고, ISR 은 프로그램이 부를 수 없고(E-ISR-CALLED), 넘겨줄 인자가 없다.
        //   ★★ **보통 op 은 여전히 `cap machine` 을 받아야 한다** — 골든이 그 대칭을 검사한다.
        for (proven_size_t j = 2; j + 1 < f->nkids; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "vector")) has_cap = true;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++) {
            if (!ck_atom(f->kids[j])) continue;
            if (veq(f->kids[j]->tok.lex, "unsafe")) unsafe_eff = true;
            if (veq(f->kids[j]->tok.lex, "io") || veq(f->kids[j]->tok.lex, "state") ||
                veq(f->kids[j]->tok.lex, "device")) dirty_eff = true;
        }
        if (stmt) {
            for (proven_size_t j = 1; j < stmt->nkids; j++)
                if (ck_atom(stmt->kids[j]) && veq(stmt->kids[j]->tok.lex, "pure")) pure_opt = true;
        } else {
            for (proven_size_t j = as; j < ae; j++)
                if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "pure")) pure_opt = true;
        }

        if (!has_cap)
            emit(out, "E-ASM-NOCAP",
                 "this op emits raw machine instructions but receives NO right to do so. "
                 "Emitting instructions is a capability you are HANDED — `input k cap machine .` "
                 "— exactly like the heap (RFC-0043 D1) and the device bus (RFC-0042 D2). "
                 "An ambient escape hatch is one every caller silently inherits. (An INTERRUPT "
                 "handler or reset entry is the one exception and it is not ambient either: "
                 "`vector N .` IS the grant, because the hardware called you — RFC-0042 D5-b/D11)",
                 ln);
        if (!unsafe_eff)
            emit(out, "E-ASM-NOEFFECT",
                 "this op is assembly and does not declare `effects unsafe`. The effect row is how "
                 "a CALLER learns what it is taking on; assembly that hides in a clean signature is "
                 "the hidden cost this language exists to remove", ln);
        if (pure_opt && dirty_eff)
            emit(out, "E-ASM-OPTLIE",
                 "`options pure` tells the compiler this assembly has NO side effects — it may be "
                 "deleted, hoisted, or run once instead of twice. The effect row of the same op says "
                 "it touches io/state/device. Both cannot be true, and the compiler BELIEVES the "
                 "option (it cannot read the template). One of these two is a lie", ln);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **아무도 안 읽는 손잡이는 거짓말이다** (RFC-0036 D5)
//
//   `build option smp bool default true .` 는 사용자에게 **"이것은 당신이 고르는 것"** 이라
//   말한다. 그런데 코드에 `config smp` 가 **하나도 없으면** 그 손잡이는 **아무것도 안 한다.**
//   menuconfig 에는 뜨고, 끄면 아무 일도 안 일어난다 — 그리고 그 사실을 **아무도 모른다.**
//
//   ★ 이것은 이 언어의 서명 검사와 **같은 모양**이다: 검사되지 않는 중복은 거짓말로 썩는다.
//     (죽은 `test` 절 · 아무것도 안 바꾸는 `access` 절 · 안 쓰인 asm 피연산자 — 전부 한 병이다.)
static bool ck_reads_config(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM || nd->kind == LOW_CST_GROUP || nd->kind == LOW_CST_BLOCK)
        for (proven_size_t i = 0; i + 1 < nd->nkids; i++)
            if (ck_atom(nd->kids[i]) && veq(nd->kids[i]->tok.lex, "config") &&
                ck_atom(nd->kids[i + 1]) && proven_u8str_view_eq(nd->kids[i + 1]->tok.lex, name))
                return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_reads_config(nd->kids[i], name)) return true;
    return false;
}

void ck_option(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 4 || !ck_atom(f->kids[0])) continue;
        if (!veq(f->kids[0]->tok.lex, "build") || !ck_atom(f->kids[1])) continue;
        if (!veq(f->kids[1]->tok.lex, "option") || !ck_atom(f->kids[2])) continue;
        proven_u8str_view_t nm = f->kids[2]->tok.lex;
        bool read = false;
        for (proven_size_t j = 0; j < pr->nforms && !read; j++)
            if (pr->forms[j] != f && ck_reads_config(pr->forms[j], nm)) read = true;
        if (!read)
            emit(out, "E-OPT-UNUSED",
                 "this build option is declared and NO code reads it (`config <name>`). It shows up "
                 "in the configuration, the user turns it off — and nothing happens. A knob that "
                 "does nothing is worse than no knob: it is a decision that LOOKS like it was made",
                 f->line);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **C ABI / FFI** (RFC-0063) — **이 언어를 섬으로 두지 않는다.**
//
//   C 를 부르는 순간 **모든 불변식이 깨질 수 있다.** 보통의 언어는 여기서 포기한다
//   ("unsafe 니까"). **우리는 포기하지 않는다:**
//
//     ★ **계약이 경계를 지킨다** — `requires` 는 **C 를 부르기 전에**, `ensures` 는 **돌아온 뒤에**.
//       **C 안은 못 보지만, C 가 넘나드는 문은 우리 것이다.**
//
//   그리고 못 보는 것은 **가둔다**(인라인 asm 과 **같은 규율**):
//     unsafe(표시) · `cap c_abi`(건네받는 권리) · effects(호출자가 안다).
// ★★ **내보낸 op 의 서명에 감춘 타입을 쓸 수 없다** (결함 노트 #55, 2026-09-16).
//   `export fn make_secret output secret .` 에서 `secret` 이 `export` 가 아니면, 들여온 쪽은
//   `k4.secret` 을 적는 순간 `E-VISIBILITY` 라 **결과를 받을 이름을 지을 수가 없다** — 쓸 수 없는
//   export 다. 그런데 거절은 **들여온 쪽에서만** 났다: 내보내는 쪽은 초록이었다. 자기 서명의
//   결함은 자기가 알아야 한다.
static bool ck_type_is_exported(const low_parse_result_t *pr, proven_u8str_view_t ty, bool *found,
                                const char *same_file) {
    *found = false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *g = pr->forms[i];
        if (!(g->kind == LOW_CST_FORM && g->nkids >= 2 && ck_atom(g->kids[0]) && ck_atom(g->kids[1])))
            continue;
        low_kw_t k = g->kids[0]->tok.kw;
        if (k != LOW_KW_STRUCT && k != LOW_KW_ENUM && k != LOW_KW_NEWTYPE &&
            k != LOW_KW_ACTOR) continue;   // ★ `type` 별칭은 **투명**하다 — 쓰는 쪽이 바탕 타입을 적으면 된다
        if (!proven_u8str_view_eq(g->kids[1]->tok.lex, ty)) continue;
        // ★ **같은 모듈**의 타입만 따진다. 한 번역 단위에 여러 파일이 들어오고, 제네릭이
        //   단형화되면 **부르는 쪽의 타입 이름**이 내보낸 서명에 실려 온다 — 그것은 감춘 것이
        //   아니라 애초에 그 모듈의 것이다(lib/sortgen.low 의 `sort_by` 가 그 자리다).
        if (same_file && g->file && g->file != same_file) continue;
        if (same_file && !g->file) continue;
        *found = true;
        return g->is_export;
    }
    return false;
}
// ★★ **제네릭 op 은 타입 인자를 앞자리에 받는다 — 빠뜨리면 그렇게 말해야 한다**
//   (결함 노트 #57, 2026-09-16). 전에는 `E-IR-UNDEF: undefined name max_of` 였다 — op 은 분명히
//   있는데 «없다» 고 말하는 진단이다. 단형화가 타입 인자로 인스턴스를 만들므로, 인자가 없으면
//   만들 인스턴스가 없어 이름이 안 풀린 것뿐이다. 원인은 «없음» 이 아니라 «앞자리가 비었음» 이다.
static bool ck_is_type_word(const low_parse_result_t *pr, proven_u8str_view_t w) {
    static const char *PRIM[] = { "u8","u16","u32","u64","u128","usize","i8","i16","i32","i64","i128",
                                  "f32","f64","bool","str","void","slice","option","result" };
    for (size_t i = 0; i < sizeof PRIM / sizeof PRIM[0]; i++) if (veq(w, PRIM[i])) return true;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *g = pr->forms[i];
        if (!(g->kind == LOW_CST_FORM && g->nkids >= 2 && ck_atom(g->kids[0]) && ck_atom(g->kids[1])))
            continue;
        low_kw_t k = g->kids[0]->tok.kw;
        if ((k == LOW_KW_STRUCT || k == LOW_KW_ENUM || k == LOW_KW_TYPE || k == LOW_KW_NEWTYPE ||
             k == LOW_KW_ACTOR) && proven_u8str_view_eq(g->kids[1]->tok.lex, w)) return true;
    }
    return false;
}
// ★★ **`splat` 은 레인 수를 문맥에서 받는다** (결함 노트 #73, 2026-09-16).
//   `var m be mask 4 gt v (splat 5) .` 처럼 식 **안**에 바로 쓰면 몇 레인짜리를 지어야 하는지
//   알 자리가 없어 스칼라로 읽히고, 진단은 `E-TYPE-VAR: expected mask, found bool` 이라
//   **원인을 말하지 않았다**. 쓸 수 있는 자리는 하나다: `var lim be vec u32 4 splat 5 .`
//   — 선언된 벡터 타입이 레인 수를 말해 주는 자리.
void ck_splat_walk(low_check_result_t *out, const low_cst_t *nd,
                          const low_cst_t *parent, proven_size_t idx) {
    if (!nd) return;
    bool is_splat = (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) &&
                     nd->kids[0]->tok.kw == LOW_KW_NONE && veq(nd->kids[0]->tok.lex, "splat")) ||
                    (nd->kind == LOW_CST_ATOM && nd->tok.kw == LOW_KW_NONE &&
                     veq(nd->tok.lex, "splat") && idx != 0);   // ★ 제 폼의 머리 자리는 제 자신이다
    if (is_splat && parent && parent->kind == LOW_CST_FORM && ck_atom(parent->kids[0])) {
        bool ok = false;
        low_kw_t k0 = parent->kids[0]->tok.kw;
        if (k0 == LOW_KW_LET || k0 == LOW_KW_VAR) {
            for (proven_size_t b = 1; b < parent->nkids; b++)
                if (ck_atom(parent->kids[b]) && parent->kids[b]->tok.kw == LOW_KW_BE && b + 1 == idx)
                    ok = true;                                   // `… be splat <값> .`
        } else if (k0 == LOW_KW_BE && idx == 1) ok = true;        // 갈라진 바인딩의 뒷줄
        if (!ok)
            emit(out, "E-VEC-SPLAT",
                 "`splat` fills every lane of a vector, and how many lanes there are comes from the "
                 "declared type — inside an expression there is nothing to say it, so the value is "
                 "read as a plain scalar and the surrounding comparison stops matching its `mask` "
                 "type. Bind it first, with the lane count written down: `var lim vec 4 u32 splat "
                 "5 .`, then use `lim`",
                 nd->line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *ch = nd->kids[i];
        // 저자가 적은 괄호는 자리만 감싼다 — 부모는 그대로 물려준다.
        if (ch && ch->kind == LOW_CST_GROUP && ch->nkids == 1)
            ck_splat_walk(out, ch->kids[0], parent && nd->kind == LOW_CST_GROUP ? parent : nd, i);
        else
            ck_splat_walk(out, ch, nd, i);
    }
}

typedef struct { proven_u8str_view_t name, mod; const char *file; } ck_tpl_t;
// 이 파일이 선언한 모듈 이름 (없으면 빈 것).
proven_u8str_view_t ck_module_of_file(const low_parse_result_t *pr, const char *file) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *g = pr->forms[i];
        if (g->kind == LOW_CST_FORM && g->nkids >= 2 && ck_atom(g->kids[0]) &&
            g->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(g->kids[1]) && g->file == file)
            return g->kids[1]->tok.lex;
    }
    return (proven_u8str_view_t){ 0 };
}
static void ck_typearg_walk(low_check_result_t *out, const low_cst_t *nd,
                            const low_parse_result_t *pr, const ck_tpl_t *tpl,
                            proven_size_t ntpl) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM)
        for (proven_size_t z = 0; z + 1 < nd->nkids; z++) {
            if (nd->kids[z]->kind != LOW_CST_ATOM || nd->kids[z]->tok.kw != LOW_KW_NONE) continue;
            // ★ **이름만으로 고르지 않는다.** 두 모듈이 같은 이름의 op 을 가질 수 있고
            //   (`vecgen.open` 은 틀, `growvec.open` 은 아니다), 그때 이름만 보면 남의 틀을
            //   이 부름에 씌운다 — 실측으로 골든 여섯이 그렇게 거짓 거절됐다.
            bool is_tpl = false;
            proven_u8str_view_t qm = nd->kids[z]->qual_mod;
            for (proven_size_t q = 0; q < ntpl; q++) {
                if (!proven_u8str_view_eq(tpl[q].name, nd->kids[z]->tok.lex)) continue;
                if (qm.size) { if (tpl[q].mod.size && proven_u8str_view_eq(qm, tpl[q].mod)) is_tpl = true; }
                else if (nd->file == tpl[q].file) is_tpl = true;   // 맨이름은 제 모듈 안에서만
            }
            if (!is_tpl) continue;
            const low_cst_t *a = nd->kids[z + 1];
            if (a->kind == LOW_CST_ATOM && a->tok.kw == LOW_KW_NONE &&
                ck_is_type_word(pr, a->tok.lex)) continue;                 // 타입 인자가 있다
            emit(out, "E-MONO-NOTYPE",
                 "this op takes a TYPE as its first input (`input comptime t type .`) and the call "
                 "does not give one. Nothing is inferred from the argument types here: what is being "
                 "built has to be visible at the call — write the type first, as in `max_of score a "
                 "b`. (Without it the instance is never built, which is why the tool used to say the "
                 "op did not exist)",
                 nd->kids[z]->tok.line);
        }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_typearg_walk(out, nd->kids[i], pr, tpl, ntpl);
}
void ck_typeargs(low_check_result_t *out, const low_parse_result_t *pr) {
    ck_tpl_t tpl[64]; proven_size_t ntpl = 0;
    // ★ 단형화는 **인스턴스가 하나도 없는 틀**을 폼 목록에서 뺀다(`pr->gforms` 에 남긴다) —
    //   타입 인자를 빠뜨린 부름이 정확히 그 경우다. 그래서 두 목록을 함께 훑는다.
    for (int pass = 0; pass < 2 && ntpl < 64; pass++) {
        low_cst_t *const *fs = pass ? pr->gforms : pr->forms;
        proven_size_t nfs = pass ? pr->ngforms : pr->nforms;
        for (proven_size_t i = 0; i < nfs && ntpl < 64; i++) {
            const low_cst_t *f = fs[i];
            if (!(f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) && ck_atom(f->kids[1])))
                continue;
            low_kw_t k = f->kids[0]->tok.kw;
            if (k != LOW_KW_FN && k != LOW_KW_PROC) continue;
            if (low_is_generic_template(f)) {
                tpl[ntpl].name = f->kids[1]->tok.lex; tpl[ntpl].file = f->file;
                tpl[ntpl].mod = ck_module_of_file(pr, f->file); ntpl++;
            }
        }
    }
    if (!ntpl) return;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]))) continue;
        low_kw_t k = f->kids[0]->tok.kw;
        if (k != LOW_KW_FN && k != LOW_KW_PROC) continue;
        if (low_is_generic_template(f)) continue;        // 틀 안에서는 `t` 가 타입 이름이다
        low_op_header_t h = low_op_header(f);
        if (h.body) ck_typearg_walk(out, h.body, pr, tpl, ntpl);
    }
}

void ck_export_surface(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]))) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if ((kw != LOW_KW_FN && kw != LOW_KW_PROC) || !f->is_export) continue;
        low_op_header_t h = low_op_header(f);
        proven_size_t spans[LOW_HDR_MAXP + 1][2]; proven_size_t ns = 0;
        for (proven_size_t q = 0; q < h.np && ns < LOW_HDR_MAXP; q++) {
            spans[ns][0] = h.p[q].ts; spans[ns][1] = h.p[q].te; ns++;
        }
        if (h.out_s) { spans[ns][0] = h.out_s; spans[ns][1] = h.out_e; ns++; }
        for (proven_size_t z = 0; z < ns; z++)
            for (proven_size_t w = spans[z][0]; w < spans[z][1] && w < f->nkids; w++) {
                if (!ck_atom(f->kids[w]) || f->kids[w]->tok.kw != LOW_KW_NONE) continue;
                bool found = false;
                bool exported = ck_type_is_exported(pr, f->kids[w]->tok.lex, &found, f->file);
                if (!found || exported) continue;
                // ★ 경고다 — 프로그램 자체는 옳고(한 모듈만 있는 자리에서는 아무 문제가 없다),
                //   **다른 모듈이 쓸 수 없다**는 사실을 내보내는 쪽에 알리는 것이 이 자리의 일이다.
                warn(out, "W-EXPORT-HIDDEN",
                     "this op is exported and its signature names a type this module keeps to "
                     "itself. An importing module cannot write that type, so it has nowhere to put "
                     "the value and the export cannot be used from outside (§6.10.1). Export the "
                     "type too, or give the op a signature made of types the other side can name",
                     f->kids[w]->tok.line);
            }
    }
}

void ck_ffi(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        if (!f->is_extern) continue;
        proven_u32 ln = f->kids[1]->tok.line;
        low_op_header_t h = low_op_header(f);

        // ★★★ **`export extern` 은 반대 방향이다**: 몸은 **우리 것**이고 **C 가 그것을 부른다**.
        //   그러면 unsafe 도 cap 도 필요 없다 — 우리가 C 를 부르는 게 아니니까.
        //   ★ 대신 **ABI 로 나를 수 있는 타입**이어야 한다(그건 아래에서 함께 본다).
        if (f->is_export) {
            if (!h.body)
                emit(out, "E-FFI-BODY",
                     "an `export extern` op has NO body. This is the OTHER direction — C calls US, "
                     "so the body is OURS. (`extern` alone means the body is in C.)", ln);
            // 타입 사상만 확인하고 넘어간다
            for (proven_size_t q = 0; q < h.np; q++)
                for (proven_size_t z = h.p[q].core; z < h.p[q].te; z++)
                    if (ck_atom(f->kids[z])) {
                        proven_u8str_view_t t = f->kids[z]->tok.lex;
                        if (veq(t, "option") || veq(t, "result") || veq(t, "vec") ||
                            veq(t, "stack") || veq(t, "bitset"))
                            emit(out, "E-FFI-TYPE",
                                 "this signature carries a type the C ABI cannot express — C cannot "
                                 "receive it, so we will not pretend it can", ln);
                    }
            continue;
        }

        // ★ 몸이 둘일 수는 없다.
        if (h.body)
            emit(out, "E-FFI-BODY",
                 "an `extern` op has a body. Its body is IN C — that is what `extern` MEANS. "
                 "Two bodies is not a program, it is a question nobody can answer", ln);

        // ★★★ **C 심볼의 이름은 저자가 적는다 — 도구가 op 이름에서 지어내지 않는다**
        //   (RFC-0063 · 결함 노트 #67, 2026-09-16). `link` 절이 없으면 하강이 op 이름을 C 심볼로
        //   삼았다. 그러면 op 의 이름을 바꾸는 순간 **다른 C 함수를 부르게 되고**, 그 사실이
        //   소스 어디에도 안 적혀 있다. 약속은 적힌 것이어야 한다.
        {
            bool has_link = false;
            for (proven_size_t z = 2; z + 1 < f->nkids; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "link")) has_link = true;
            if (!has_link)
                emit(out, "E-FFI-LINK",
                     "an `extern` op does not say which C symbol it calls. Write `link \"strlen\" .` "
                     "(and `link \"sin\" from \"m\" .` when it lives in a library). The C name is a "
                     "promise made to another language, so the author writes it: derived from the op "
                     "name it would change the moment the op is renamed, with nothing in the source "
                     "saying so (RFC-0063)", ln);
        }

        if (!f->is_unsafe)
            emit(out, "E-FFI-NOUNSAFE",
                 "calling C without `unsafe`. Inside that C function every invariant this language "
                 "enforces can be broken, and the tool cannot see it. What cannot be checked must "
                 "at least be MARKED (RFC-0063 D1)", ln);

        // ★★★ RFC-0083 L3 (RFC-0077 §P1-2) — FFI 는 cap 이 **있는지**가 아니라 **종류가 `c_abi` 인지**를
        //   본다. `cap allocator` 가 C 를 인가하면 안 된다(무관한 권위). 격자 판정 `cap ⊑ c_abi`:
        //   `cap` 다음 낱말이 kind 다(`input k cap c_abi .`). c-권위를 정확히 요구한다.
        bool has_cap = false, has_cap_c = false, has_eff = false, bad_ty = false;
        for (proven_size_t q = 0; q < h.np; q++)
            for (proven_size_t z = h.p[q].ts; z < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "cap")) {
                    has_cap = true;
                    if (z + 1 < h.p[q].te && ck_atom(f->kids[z + 1]) && veq(f->kids[z + 1]->tok.lex, "c_abi"))
                        has_cap_c = true;
                }
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && !veq(f->kids[j]->tok.lex, "none")) has_eff = true;

        // ★ 타입 사상은 **좁고 정직하다**. 못 나르는 것은 **안 나른다**.
        for (proven_size_t q = 0; q < h.np; q++)
            for (proven_size_t z = h.p[q].core; z < h.p[q].te; z++)
                if (ck_atom(f->kids[z])) {
                    proven_u8str_view_t t = f->kids[z]->tok.lex;
                    if (veq(t, "option") || veq(t, "result") || veq(t, "vec") ||
                        veq(t, "stack") || veq(t, "bitset")) bad_ty = true;
                }
        for (proven_size_t j = h.out_s; j < h.out_e; j++)
            if (ck_atom(f->kids[j])) {
                proven_u8str_view_t t = f->kids[j]->tok.lex;
                if (veq(t, "option") || veq(t, "result") || veq(t, "vec")) bad_ty = true;
            }

        if (!has_cap)
            emit(out, "E-FFI-NOCAP",
                 "this op calls C but receives NO right to do so. Calling into C is a capability you "
                 "are HANDED — `input k cap c_abi .` — exactly like the heap (RFC-0043), the device bus "
                 "(RFC-0042) and raw machine instructions (RFC-0041). An ambient door into C is one "
                 "every caller silently inherits", ln);
        else if (!has_cap_c)
            emit(out, "E-FFI-CAPKIND",
                 "this op calls C but the capability it receives is NOT `cap c_abi` — an UNRELATED "
                 "capability (allocator, file_system, …) does NOT authorize the C boundary. Authority "
                 "is by KIND, not by mere presence: the FFI right is exactly `input k cap c_abi .` "
                 "(RFC-0083 L3 · RFC-0077 §P1-2). A cap of another kind opening C would be ambient "
                 "authority in disguise. (This right was spelled `c` before language 1.43: write `c_abi`)", ln);
        if (!has_eff)
            emit(out, "E-FFI-NOEFFECT",
                 "this op calls C and declares no effect. The effect row is how a CALLER learns what "
                 "it is taking on; C that hides in a clean signature is the hidden cost this language "
                 "exists to remove (declare at least `effects unsafe`)", ln);
        if (bad_ty)
            emit(out, "E-FFI-TYPE",
                 "this signature carries a type the C ABI cannot express (option / result / vector / "
                 "container). C has no such thing, and the tool will not PRETEND it does: pass "
                 "integers, f64, or a byte slice (which becomes a POINTER and a LENGTH — two C "
                 "arguments, because that is what a slice honestly IS in C)", ln);
    }
}

// ★★★★ RFC-0112 D6 (WO-0213) — **권한을 든 actor 는 권한이 보이는 자리에서만 태어난다** (`E-CAP-FORGE`).
//   권한 칸(`h cap heap .`)은 실행 중 값이 아니다 — 그 칸이 뜻을 갖는 것은 `spawn` 자리가 같은 종류의 권한을
//   **이미 쥐고 있을** 때뿐이다. 안 그러면 권한 하나 없는 op 이 `spawn actor heap_bytes` 한 줄로 힙을 지어낸다.
static void ck_forge_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *op) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t j = 0; j + 2 < nd->nkids; j++) {
        if (!ck_atom(nd->kids[j]) || nd->kids[j]->tok.kw != LOW_KW_SPAWN) continue;
        if (!ck_atom(nd->kids[j + 1]) || nd->kids[j + 1]->tok.kw != LOW_KW_ACTOR || !ck_atom(nd->kids[j + 2])) continue;
        const low_cst_t *act = ck_actor_named(nd->kids[j + 2]->tok.lex);
        static const char *K[] = { "allocator", "heap" };
        for (proven_size_t k = 0; k < 2; k++) {
            if (!ck_actor_has_capkind(act, K[k])) continue;
            bool held = false;
            low_op_header_t h = low_op_header(op);
            for (proven_size_t q = 0; q < h.np && !held; q++) {
                proven_size_t cw = h.p[q].core;
                if (cw + 1 < h.p[q].te && cw + 1 < op->nkids && ck_atom(op->kids[cw]) && ck_atom(op->kids[cw + 1]) &&
                    veq(op->kids[cw]->tok.lex, "cap") && veq(op->kids[cw + 1]->tok.lex, K[k])) held = true;
            }
            if (!held) held = ck_actor_has_capkind(ck_enclosing_actor(op), K[k]);
            if (!held)
                emit(out, "E-CAP-FORGE",
                     "this spawns an actor whose state HOLDS a capability (`cap allocator` / `cap heap`), but the "
                     "op spawning it holds no capability of that kind. A capability field means nothing at run "
                     "time — it is only real because the place that creates the actor already had the right. "
                     "Without that, one `spawn` would forge authority out of thin air (RFC-0112 D6). Take the "
                     "capability as an input of this op",
                     nd->kids[j]->tok.line);
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_forge_walk(out, nd->kids[i], op);
}
static bool ck_spawns_actor(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd || nd->kind == LOW_CST_ATOM) return false;
    for (proven_size_t j = 0; j + 2 < nd->nkids; j++)
        if (ck_atom(nd->kids[j]) && nd->kids[j]->tok.kw == LOW_KW_SPAWN &&
            ck_atom(nd->kids[j + 1]) && nd->kids[j + 1]->tok.kw == LOW_KW_ACTOR && ck_atom(nd->kids[j + 2]) &&
            proven_u8str_view_eq(ck_bare_name(nd->kids[j + 2]->tok.lex), name)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_spawns_actor(nd->kids[i], name)) return true;
    return false;
}
static void ck_actor_caps(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_FN || kw == LOW_KW_PROC) { ck_forge_walk(out, f, f); continue; }
        if (kw != LOW_KW_ACTOR || f->nkids < 3) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *op = blk->kids[j];
            if (op->kind == LOW_CST_FORM && op->nkids >= 2 && ck_atom(op->kids[0]) &&
                (op->kids[0]->tok.kw == LOW_KW_PROC || op->kids[0]->tok.kw == LOW_KW_FN))
                ck_forge_walk(out, op, op);
        }
        // 베어메탈: 힙 칸을 든 actor 와, 힙을 적은 actor op 은 거절(E-HEAP-NOHOST — 세 자리와 같은 규칙)
        // ★ 단, 이 단위 어디서도 **띄우지 않는** actor 는 묻지 않는다 — 라이브러리가 호스티드용 얼로케이터를
        //   함께 담았다는 이유로 그 라이브러리의 베어메탈 쪽(범프·고정 창)까지 못 쓰게 되면 안 된다.
        bool spawned = false;
        for (proven_size_t q = 0; q < pr->nforms && !spawned; q++)
            spawned = ck_spawns_actor(pr->forms[q], f->kids[1]->tok.lex);
        if (!spawned) continue;
        if (low_ir_target()->no_heap && ck_actor_has_capkind(f, "heap"))
            emit(out, "E-HEAP-NOHOST",
                 "this actor's state holds `cap heap` — the GROWING root — but the build target is FREESTANDING "
                 "(`machine.no_heap`). A bare-metal board cannot hand out more memory at run time; hold "
                 "`cap allocator` (the fixed window) instead (RFC-0112 D2)", f->kids[1]->tok.line);
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *op = blk->kids[j];
            if (op->kind != LOW_CST_FORM || op->nkids < 2 || !ck_atom(op->kids[0])) continue;
            if (op->kids[0]->tok.kw != LOW_KW_PROC && op->kids[0]->tok.kw != LOW_KW_FN) continue;
            if (!low_ir_target()->no_heap) continue;
            low_op_header_t h = low_op_header(op);
            for (proven_size_t z = h.eff_s; z < h.eff_e; z++)
                if (ck_atom(op->kids[z]) && veq(op->kids[z]->tok.lex, "heap"))
                    emit(out, "E-HEAP-NOHOST",
                         "this actor op declares the `heap` effect — the GROWING root — but the build target is "
                         "FREESTANDING (`machine.no_heap`). Carve the fixed window with `alloc` instead (RFC-0112 D2)",
                         op->kids[1]->tok.line);
        }
    }
}

// 이 나무에서 입력·`let`·`var` 로 묶인 이름의 타입이 권한 칸을 가진 actor(또는 그 이름을 `#` 뒤에 담은
// 단형화 인스턴스)면 그 칸의 종류를 켠다.
static void ck_mark_actor_kind(proven_u8str_view_t tw, bool *fixed, bool *heap) {
    const low_cst_t *a = ck_actor_named(tw);
    if (!a) {                                     // `vec#u32#allocs.heap_bytes` — 마지막 `#` 뒤
        if (low_view_last(tw, '#') != PROVEN_INDEX_NOT_FOUND) a = ck_actor_named(low_view_after_last(tw, '#'));
    }
    if (!a) return;
    if (ck_actor_has_capkind(a, "allocator")) *fixed = true;
    if (ck_actor_has_capkind(a, "heap")) *heap = true;
}
static void ck_held_actor_caps(const low_cst_t *nd, const low_cst_t *op, bool *fixed, bool *heap) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i + 2 < nd->nkids; i++) {
        const low_cst_t *k0 = nd->kids[i];
        bool binder = k0->kind == LOW_CST_ATOM &&
                      (veq(k0->tok.lex, "input") || k0->tok.kw == LOW_KW_LET || k0->tok.kw == LOW_KW_VAR);
        if (!binder || nd->kids[i + 1]->kind != LOW_CST_ATOM) continue;
        for (proven_size_t q = i + 2; q < nd->nkids && nd->kids[q]->kind == LOW_CST_ATOM; q++) {
            proven_u8str_view_t w = nd->kids[q]->tok.lex;
            if (veq(w, "mut") || veq(w, "owned") || veq(w, "option")) continue;
            ck_mark_actor_kind(w, fixed, heap);
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_held_actor_caps(nd->kids[i], op, fixed, heap);
}

// ★★★★ RFC-0112 D11 · F18 (WO-0216) — **태스크와 뿌리.**
//
//   뿌리(고정 창 · 힙)의 커서는 **실행 흐름 사이에 나뉘지 않는다**. 두 태스크가 영역을 열고 번갈아 깎으면 한쪽의
//   `end` 가 다른 쪽의 바이트를 되감는다 — VM 의 그린 스레드에서 실측(`region reset needs its own mark`), 네이티브는
//   진짜 스레드라 경합이다. 잠금으로도 못 막는다: 영역의 되감기는 **차례(LIFO)** 에 기대는데 두 흐름이 섞이면 차례가 없다.
//   ⇒ 규칙 둘:
//     · `E-ALLOC-TASK` — 태스크로 띄우는 op 은 뿌리에서 깎지 않는다(효과에 `alloc`·`heap` 이 없다). 태스크는 빌린 바이트
//       위의 얼로케이터를 받아 쓴다.
//     · `E-ALLOC-SHARED` — 태스크에 얼로케이터 actor 를 인자로 건네려면 그 `reserve` 가 `atomic` 을 적어야 한다(원자적으로
//       커서를 민다). `lock` 은 아직 원시어가 없어 **지켜졌는지 검사할 수 없으므로** 인정하지 않는다 — 원시어가 생기면 넓힌다.
static const low_cst_t *ck_top_op_named(const low_parse_result_t *pr, proven_u8str_view_t name) {
    proven_u8str_view_t b = ck_bare_name(name);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
            (f->kids[0]->tok.kw == LOW_KW_PROC || f->kids[0]->tok.kw == LOW_KW_FN) && ck_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, b)) return f;
    }
    return NULL;
}
static bool ck_actor_is_allocator(const low_cst_t *actor) {
    if (!actor) return false;
    const low_cst_t *blk = actor->kids[actor->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK) return false;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *s = blk->kids[j];
        if (s->kind == LOW_CST_FORM && s->nkids >= 2 && ck_atom(s->kids[0]) && veq(s->kids[0]->tok.lex, "satisfies"))
            for (proven_size_t z = 1; z < s->nkids; z++) {
                if (!ck_atom(s->kids[z])) continue;
                proven_u8str_view_t t = ck_bare_name(s->kids[z]->tok.lex);
                if (veq(t, "byte_allocator") || veq(t, "freeing_allocator")) return true;
            }
    }
    return false;
}
static void ck_task_walk(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *nd, const low_cst_t *op) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
        if (!ck_atom(nd->kids[j]) || nd->kids[j]->tok.kw != LOW_KW_SPAWN) continue;
        const low_cst_t *pn = nd->kids[j + 1];
        if (!ck_atom(pn) || pn->tok.kw == LOW_KW_ACTOR) continue;
        const low_cst_t *callee = ck_top_op_named(pr, pn->tok.lex);
        if (callee) {
            bool fd = false;
            if (decl_effect(callee, &fd) & (EFF_ALLOC | EFF_HEAP))
                emit(out, "E-ALLOC-TASK",
                     "this spawns a TASK whose op takes memory from a ROOT (its effects include `alloc` or `heap`). A root "
                     "has one cursor, and regions rewind it in order — two tasks interleaving would rewind each other's "
                     "bytes (measured on the VM's green threads: `region reset needs its own mark`; native tasks are real "
                     "threads). Give the task an allocator over borrowed bytes instead (RFC-0112 D11)",
                     nd->kids[j]->tok.line);
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_task_walk(out, pr, nd->kids[i], op);
}
// ★ 한 이름이 이 나무 어딘가에 몇 번 나오나 — 「그 얼로케이터를 다른 데서도 쓰는가」를 잰다.
static proven_size_t ck_name_uses(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd) return 0;
    if (ck_atom(nd)) return (nd->tok.kind == LOW_TOK_IDENT &&
                             proven_u8str_view_eq(nd->tok.lex, nm)) ? 1 : 0;
    proven_size_t n = 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) n += ck_name_uses(nd->kids[i], nm);
    return n;
}
// ★★★★ **나눠 쓰는 것이 문제다 — 건네는 것 자체가 아니다** (결함 노트 #75, 2026-09-16).
//
//   `E-ALLOC-SHARED` 는 「태스크마다 제 얼로케이터를 줘라」고 권하면서, **따로 띄운** 얼로케이터
//   둘을 태스크 둘에 하나씩 건네도 같은 진단으로 거절했다 — 얼로케이터를 태스크에 넘기는 것
//   자체를 막았기 때문이다. 진단이 권하는 해법이 통하지 않으면 그 진단은 길을 막을 뿐이다.
//   ⇒ 재는 것을 **경합**으로 바꾼다: 한 블록 안에서 같은 얼로케이터 이름이
//     ⓐ 태스크 **둘 이상**에 건네지거나 ⓑ 태스크에 건네진 채 그 블록에서 **또 쓰이면** 문다.
//     이름이 하나씩 짝지어 나뉘면 커서가 하나씩이므로 경합이 없다.
static void ck_alloc_shared_blk(low_check_result_t *out, const low_parse_result_t *pr,
                                const low_cst_t *blk, const low_cst_t *op) {
    if (!blk || ck_atom(blk)) return;
    proven_u8str_view_t nm[16]; proven_size_t cnt[16], nn = 0; proven_i64 ln[16];
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *sf = blk->kids[j];
        if (!sf || sf->kind != LOW_CST_FORM || sf->nkids < 3 || !ck_atom(sf->kids[0])) continue;
        if (sf->kids[0]->tok.kw != LOW_KW_SPAWN) continue;
        if (!ck_atom(sf->kids[1]) || sf->kids[1]->tok.kw == LOW_KW_ACTOR) continue;
        for (proven_size_t q = 2; q < sf->nkids; q++) {
            if (!ck_atom(sf->kids[q]) || sf->kids[q]->tok.kind != LOW_TOK_IDENT) continue;
            proven_u8str_view_t a = sf->kids[q]->tok.lex;
            proven_u8str_view_t tw = ck_name_type_word(op, a);
            const low_cst_t *act = tw.size ? ck_actor_named(tw) : NULL;
            if (!ck_actor_is_allocator(act)) continue;
            const low_cst_t *rs = ck_actor_proc(act, proven_u8str_view_from_cstr("reserve"));
            bool fd = false;
            if (rs && (decl_effect(rs, &fd) & EFF_ATOMIC)) continue;   // 원자적이면 나눠 써도 된다
            proven_size_t s = 0;
            while (s < nn && !proven_u8str_view_eq(nm[s], a)) s++;
            if (s == nn) { if (nn >= 16) continue; nm[nn] = a; cnt[nn] = 0; ln[nn] = sf->kids[0]->tok.line; nn++; }
            cnt[s]++;
        }
    }
    for (proven_size_t s = 0; s < nn; s++) {
        proven_size_t uses = ck_name_uses(blk, nm[s]);
        if (cnt[s] < 2 && uses <= cnt[s]) continue;     // 태스크 하나에만, 다른 데서 안 쓴다 — 경합 없음
        emit(out, "E-ALLOC-SHARED",
             "the same ALLOCATOR is in play in two places at once here, and its `reserve` does not move "
             "its cursor atomically (no `atomic` effect): it is handed to more than one task, or handed "
             "to a task and still used beside it. Two of them reserving race on one cursor. Give each "
             "task its OWN allocator over its own bytes — two `spawn actor` instances, each `init`ed on "
             "a disjoint slice — or use one whose `reserve` is atomic (RFC-0112 D11)",
             ln[s]);
    }
    for (proven_size_t i = 0; i < blk->nkids; i++) ck_alloc_shared_blk(out, pr, blk->kids[i], op);
}
// ★★★★ **갓 띄운 액터의 상태 칸은 아직 아무것도 아니다** (결함 노트 #53, 2026-09-16).
//
//   `spawn actor allocs.bump_bytes` 는 상태 칸을 **0 으로** 채운다. 그런데 `mem mut slice u8 .`
//   같은 칸에 0 은 슬라이스가 아니다 — `init` 없이 `reserve` 를 보내면 **VM 은 멈추고
//   (`E-VM-TYPE: len needs a slice`) 네이티브는 `none` 을 냈다.** 두 뒤끝이 갈렸고, `--check` 는
//   둘 다 통과시켰다. 어느 쪽이 옳은지를 정하기 전에, **그 자리에 닿지 못하게** 한다.
//   ⇒ 한 블록 안에서 `spawn actor` 로 묶은 이름에 **처음 보내는 말**은, 그 액터의 슬라이스 칸을
//     **읽기만 하는** 핸들러여서는 안 된다. 곧은 문장 차례만 본다(그래서 놓칠지언정 헛맞지 않는다).
static bool ck_body_writes_field(const low_cst_t *nd, proven_u8str_view_t fld) {
    if (!nd || ck_atom(nd)) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_SET) {
        const low_cst_t *t = nd->kids[1];
        while (t && (t->kind == LOW_CST_GROUP || t->kind == LOW_CST_FORM) && t->nkids == 1) t = t->kids[0];
        if (t && ck_atom(t) && proven_u8str_view_eq(t->tok.lex, fld)) return true;
        if (t && t->kind == LOW_CST_FORM && t->nkids >= 2 && ck_atom(t->kids[1]) &&
            proven_u8str_view_eq(t->kids[1]->tok.lex, fld)) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_body_writes_field(nd->kids[i], fld)) return true;
    return false;
}
// 이 액터(`act`)에 갓 띄운 뒤 처음 보내는 말이 핸들러 `hname` 이면 — 그 핸들러가 슬라이스 칸을 **쓰지 않으면서 읽는가**.
static bool ck_handler_reads_unset(const low_cst_t *act, proven_u8str_view_t hname) {
    if (!act) return false;
    const low_cst_t *h = ck_actor_proc(act, hname);
    if (!h) return false;
    const low_cst_t *hb = h->kids[h->nkids - 1];
    if (!hb || hb->kind != LOW_CST_BLOCK) return false;
    const low_cst_t *ab = act->kids[act->nkids - 1];
    if (!ab || ab->kind != LOW_CST_BLOCK) return false;
    for (proven_size_t i = 0; i < ab->nkids; i++) {
        const low_cst_t *sf = ab->kids[i];
        if (sf->kind != LOW_CST_FORM || !sf->nkids || !ck_atom(sf->kids[0]) ||
            sf->kids[0]->tok.kw != LOW_KW_STATE) continue;
        const low_cst_t *sb = sf->kids[sf->nkids - 1];
        if (!sb || sb->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < sb->nkids; q++) {
            const low_cst_t *fl = sb->kids[q];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !ck_atom(fl->kids[0])) continue;
            bool is_slice = false;
            for (proven_size_t w = 1; w < fl->nkids; w++)
                if (ck_atom(fl->kids[w]) && (veq(fl->kids[w]->tok.lex, "slice") ||
                                             veq(fl->kids[w]->tok.lex, "ref"))) is_slice = true;
            if (!is_slice) continue;
            proven_u8str_view_t fname = fl->kids[0]->tok.lex;
            if (ck_body_writes_field(hb, fname)) continue;          // 이 말이 그 칸을 세운다
            if (!ck_name_uses(hb, fname)) continue;                 // 읽지도 않는다
            return true;
        }
    }
    return false;
}
// 문장 하나에서 `send <이름> <op>` 꼴을 찾는다 — 문장의 끝 갈래를 따라 네 겹까지(곧은 차례).
static const low_cst_t *ck_stmt_send(const low_cst_t *st) {
    const low_cst_t *sd = st;
    for (proven_size_t d = 0; d < 4 && sd; d++) {
        if (sd->kind == LOW_CST_FORM && sd->nkids >= 3 && ck_atom(sd->kids[0]) &&
            sd->kids[0]->tok.kw == LOW_KW_SEND) break;
        sd = (sd->nkids) ? sd->kids[sd->nkids - 1] : NULL;
    }
    if (!sd || sd->kind != LOW_CST_FORM || sd->nkids < 3 || !ck_atom(sd->kids[0]) ||
        sd->kids[0]->tok.kw != LOW_KW_SEND || !ck_atom(sd->kids[1]) || !ck_atom(sd->kids[2])) return NULL;
    return sd;
}
// 이름 그대로(단형화한 `open#u8#allocs.bump_bytes` 따위)를 먼저, 없으면 한정을 벗긴 이름으로 찾는다.
static const low_cst_t *ck_op_exact_or_bare(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
            (f->kids[0]->tok.kw == LOW_KW_PROC || f->kids[0]->tok.kw == LOW_KW_FN) && ck_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return f;
    }
    for (proven_size_t k = 0; k < name.size; k++) if (name.ptr[k] == '#') return NULL;   // 단형화 이름은 그대로만
    return ck_top_op_named(pr, name);
}
// 문장 안에서 이름 `nm` 을 **인자로 받는 사용자 op 호출**을 찾는다 — (그 op, 인자 자리).
static const low_cst_t *ck_stmt_call_arg(const low_cst_t *nd, proven_u8str_view_t nm, proven_size_t *argi) {
    if (!nd || ck_atom(nd)) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kind == LOW_TOK_IDENT) {
        const low_cst_t *cal = g_ck_pr ? ck_op_exact_or_bare(g_ck_pr, nd->kids[0]->tok.lex) : NULL;
        if (cal)
            for (proven_size_t i = 1; i < nd->nkids; i++)
                if (ck_atom(nd->kids[i]) && nd->kids[i]->tok.kind == LOW_TOK_IDENT &&
                    proven_u8str_view_eq(nd->kids[i]->tok.lex, nm)) { *argi = i - 1; return cal; }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *c = ck_stmt_call_arg(nd->kids[i], nm, argi);
        if (c) return c;
    }
    return NULL;
}
// ★ 2026-11-01 (W-20261101-1150 · 소유자 «모두 진행») — **도우미 op 안으로 따라간다.** 갓 띄운 액터를 op 에 넘기면, 그 op 의
//   매개변수 `pn` 에 처음 닿는 문장을 본다: `send pn <h>` 면 그 핸들러를, 또 다른 op 에 넘기면 그 op 을(네 겹까지).
//   답: 1 = 처음 보내는 말이 안 세운 슬라이스 칸을 읽는다 · 0 = 세우거나 알 수 없다(멈춘다) · 2 = 그 op 이 이 매개변수를 안 쓴다.
static int ck_uninit_follow(const low_cst_t *op, proven_u8str_view_t pn, const low_cst_t *act, int depth) {
    if (!op || depth > 4) return 0;
    const low_cst_t *body = op->kids[op->nkids - 1];
    if (!body || body->kind != LOW_CST_BLOCK) return 0;
    for (proven_size_t j = 0; j < body->nkids; j++) {
        const low_cst_t *st = body->kids[j];
        if (!st || !ck_name_uses(st, pn)) continue;
        const low_cst_t *sd = ck_stmt_send(st);
        if (sd && proven_u8str_view_eq(sd->kids[1]->tok.lex, pn))
            return ck_handler_reads_unset(act, sd->kids[2]->tok.lex) ? 1 : 0;
        proven_size_t ai = 0;
        const low_cst_t *cal = ck_stmt_call_arg(st, pn, &ai);
        if (!cal || cal == op) return 0;                   // 다른 쓰임(담기 · 되부름) — 여기서 멈춘다
        low_op_header_t h = low_op_header(cal);
        if (ai >= h.np) return 0;
        int r = ck_uninit_follow(cal, h.p[ai].name, act, depth + 1);
        if (r != 2) return r;
    }
    return 2;
}
static void ck_actor_uninit_blk(low_check_result_t *out, const low_cst_t *blk) {
    if (!blk || ck_atom(blk)) return;
    proven_u8str_view_t lname[8], lact[8]; proven_size_t nl = 0; bool spoke[8] = { 0 };
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *st = blk->kids[j];
        if (!st || ck_atom(st)) continue;
        // ① `var|let <이름> <타입>… be (spawn actor <A>)` — 묶은 이름과 액터를 적어 둔다.
        if (st->kind == LOW_CST_FORM && st->nkids >= 4 && ck_atom(st->kids[0]) &&
            (st->kids[0]->tok.kw == LOW_KW_VAR || st->kids[0]->tok.kw == LOW_KW_LET) &&
            ck_atom(st->kids[1])) {
            const low_cst_t *rhs = st->kids[st->nkids - 1];
            while (rhs && rhs->kind == LOW_CST_GROUP && rhs->nkids == 1) rhs = rhs->kids[0];
            if (rhs && rhs->kind == LOW_CST_FORM && rhs->nkids >= 3 && ck_atom(rhs->kids[0]) &&
                rhs->kids[0]->tok.kw == LOW_KW_SPAWN && ck_atom(rhs->kids[1]) &&
                rhs->kids[1]->tok.kw == LOW_KW_ACTOR && ck_atom(rhs->kids[2]) && nl < 8) {
                lname[nl] = st->kids[1]->tok.lex; lact[nl] = rhs->kids[2]->tok.lex; nl++;
                continue;
            }
        }
        // ② 이 문장 안의 첫 `send <이름> <op>` — 그 이름이 위에서 띄운 것이면 본다.
        const low_cst_t *sd = ck_stmt_send(st);
        proven_size_t s = 0;
        if (sd) {
            while (s < nl && !proven_u8str_view_eq(lname[s], sd->kids[1]->tok.lex)) s++;
            if (s < nl && !spoke[s]) {
                spoke[s] = true;                               // 이 이름에 **처음** 보내는 말이다
                if (ck_handler_reads_unset(ck_actor_named(lact[s]), sd->kids[2]->tok.lex))
                    emit(out, "E-ACTOR-UNINIT",
                         "this is the FIRST message sent to an actor that was just spawned, and the handler "
                         "READS a state field that holds a slice without setting it. A fresh actor's state "
                         "is all zeroes, and zero is not a slice: the VM stops (`len needs a slice`) while "
                         "native quietly answers `none` — the two back ends disagree, which means one of "
                         "them is lying. Send the message that sets it up first (the one whose handler "
                         "`set`s that field, typically `init`)",
                         sd->kids[0]->tok.line);
                continue;
            }
        }
        // ③ 띄운 이름을 **도우미 op 에 넘기는** 문장 — 그 안으로 따라간다(canon §10.3 (1c) · 2026-11-01).
        for (s = 0; s < nl; s++) {
            if (spoke[s] || !ck_name_uses(st, lname[s])) continue;
            proven_size_t ai = 0;
            const low_cst_t *cal = ck_stmt_call_arg(st, lname[s], &ai);
            if (!cal) continue;
            low_op_header_t h = low_op_header(cal);
            if (ai >= h.np) { spoke[s] = true; continue; }
            int r = ck_uninit_follow(cal, h.p[ai].name, ck_actor_named(lact[s]), 1);
            if (r == 2) continue;                              // 그 op 은 이 액터를 안 쓴다 — 계속 본다
            spoke[s] = true;
            if (r == 1)
                emit(out, "E-ACTOR-UNINIT",
                     "an actor that was just spawned is handed to an op here, and the FIRST message that op "
                     "(or an op it hands the actor on to) sends it READS a state field that holds a slice "
                     "without setting it. A fresh actor's state is all zeroes, and zero is not a slice — "
                     "reading it before it is set is not conforming (canon 10.3 (1c)). Send the message "
                     "that sets it up first (the one whose handler `set`s that field, typically `init`)",
                     st->kind == LOW_CST_FORM && st->nkids && ck_atom(st->kids[0]) ? st->kids[0]->tok.line : 0);
        }
    }
    for (proven_size_t i = 0; i < blk->nkids; i++) ck_actor_uninit_blk(out, blk->kids[i]);
}
static void ck_task_alloc(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw == LOW_KW_PROC || f->kids[0]->tok.kw == LOW_KW_FN) {
            ck_task_walk(out, pr, f, f); ck_alloc_shared_blk(out, pr, f, f);
            ck_actor_uninit_blk(out, f); continue; }
        if (f->kids[0]->tok.kw != LOW_KW_ACTOR || f->nkids < 3) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *o = blk->kids[j];
            if (o->kind == LOW_CST_FORM && o->nkids >= 2 && ck_atom(o->kids[0]) &&
                (o->kids[0]->tok.kw == LOW_KW_PROC || o->kids[0]->tok.kw == LOW_KW_FN)) {
                ck_task_walk(out, pr, o, o); ck_alloc_shared_blk(out, pr, o, o);
                ck_actor_uninit_blk(out, o); }
        }
    }
}

// ★★★★ **머리 절의 차례** (WO-0217 · 소유자 결정 ⓑ). 차례를 어긴 절 하나를 이름으로 말한다.
static const char *ck_rank_name(int r) {
    switch (r) {
        case 0: return "`satisfies`/`lowdoc`"; case 1: return "`vector`/`priority`"; case 2: return "a `comptime` input";
        case 3: return "a capability/region input"; case 4: return "`use`"; case 5: return "a data input";
        case 6: return "`output`"; case 7: return "`effects`"; case 8: return "`link`/`variadic`"; case 9: return "`asm`";
        case 10: return "`access`/`inplace`/`invalidates`/`disjoint`/`origin`/`parallel`/`reduce`"; case 11: return "`requires`"; case 12: return "`ensures`";
        case 13: return "`errors`"; case 14: return "`tests`"; case 15: return "`schedule`"; default: return "a clause";
    }
}
static void ck_clause_order_one(low_check_result_t *out, const low_cst_t *f, proven_size_t from) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) return;
    if (f->kids[0]->tok.kw != LOW_KW_FN && f->kids[0]->tok.kw != LOW_KW_PROC) return;
    int maxr = -1;
    for (proven_size_t i = from; i < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM || !low_is_clause_word(f->kids[i]->tok.lex)) continue;
        proven_size_t e = i + 1;
        while (e < f->nkids && (f->kids[e]->kind == LOW_CST_GROUP ||
               (f->kids[e]->kind == LOW_CST_ATOM && !low_is_clause_word(f->kids[e]->tok.lex)))) e++;
        int r = veq(f->kids[i]->tok.lex, "input") ? low_input_rank(f, i, e) : low_clause_rank(f->kids[i]->tok.lex);
        if (r < 0) continue;
        if (r < maxr) {
            // ★ 진단은 문구를 **가리킨다**(복사하지 않는다) — 버퍼 하나를 돌려쓰면 앞 op 의 문구가 덮인다(실측:
            //   두 머리가 같은 «`output` comes after `requires`» 를 말했다). 짝마다 제 칸을 둔다.
            static char msgs[17][17][520];
            char *buf = msgs[r][maxr];
            low_bfmt(buf, sizeof msgs[0][0],
                     "{} comes after {}. An op header has ONE order: `satisfies`/`lowdoc` · `vector`/`priority` · `comptime` inputs · "
                     "capability/region inputs · `use` · data inputs · `output` · `effects` · `link`/`variadic` · `asm` · "
                     "`access`/`inplace`/`invalidates`/`disjoint`/`origin`/`parallel`/`reduce` · `requires` · `ensures` · `errors` · `tests` (`--fmt` moves the non-input "
                     "clauses for you; inputs are call positions, so reorder those and their call sites yourself)",
                     proven_arg_cstr(ck_rank_name(r)), proven_arg_cstr(ck_rank_name(maxr)));
            emit_at(out, "E-CLAUSE-ORDER", buf, f->kids[i]);
            // RFC-0179: attach a `certain` reorder edit using the shared `low_hdr_clause_order` helper
            // when the op has a `do` body, is not monomorphized, inputs are already ordered, and
            // source pointers are strictly ascending verbatim slices.
            if (f->nkids >= 3 && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
                const low_cst_t *body = f->kids[f->nkids - 1];
                bool is_mono = false;
                for (proven_size_t qi = 0; qi < f->kids[1]->tok.lex.size; qi++)
                    if (f->kids[1]->tok.lex.ptr[qi] == '#') { is_mono = true; break; }
                if (!is_mono && body->tok.lex.ptr && body->tok.lex.size == 2 &&
                    memcmp(body->tok.lex.ptr, "do", 2) == 0) {
                    proven_size_t st[64], en[64], ord[64];
                    int rk[64];
                    bool inputs_ok = false;
                    proven_size_t ns = low_hdr_clause_order(f, from, f->nkids - 1, st, en, rk, 64, ord, &inputs_ok);
                    if (ns >= 2 && inputs_ok) {
                        const char *ptrs[65];
                        bool pos_ok = true;
                        for (proven_size_t s = 0; s < ns; s++) {
                            const low_token_t t0 = f->kids[st[s]]->tok;
                            if (t0.line == 0 || t0.col == 0 || !t0.lex.ptr) { pos_ok = false; break; }
                            ptrs[s] = (const char *)t0.lex.ptr;
                            if (s > 0) {
                                const low_token_t tp = f->kids[st[s - 1]]->tok;
                                if ((uintptr_t)ptrs[s] <= (uintptr_t)ptrs[s - 1]) { pos_ok = false; break; }
                                if (t0.line < tp.line || (t0.line == tp.line && t0.col <= tp.col)) { pos_ok = false; break; }
                            }
                        }
                        if (pos_ok) {
                            ptrs[ns] = (const char *)body->tok.lex.ptr;
                            const low_token_t tlast = f->kids[st[ns - 1]]->tok;
                            if ((uintptr_t)ptrs[ns] <= (uintptr_t)ptrs[ns - 1] ||
                                body->line < tlast.line || (body->line == tlast.line && body->col <= tlast.col) ||
                                (size_t)((uintptr_t)ptrs[ns] - (uintptr_t)ptrs[0]) >= 1000) {
                                pos_ok = false;
                            }
                        }
                        if (pos_ok) {
                            const char *sl_end[64];
                            bool multiline = (body->line > f->kids[st[0]]->tok.line);
                            for (proven_size_t s = 0; s < ns; s++) {
                                const char *se = ptrs[s + 1];
                                while (se > ptrs[s] && (se[-1] == ' ' || se[-1] == '\t' || se[-1] == '\r' || se[-1] == '\n'))
                                    se--;
                                sl_end[s] = se;
                                size_t sln = (size_t)(se - ptrs[s]);
                                if (memchr(ptrs[s], '\n', sln) != NULL) multiline = true;
                                for (size_t qi = 0; qi + 3 <= sln; qi++) {
                                    if (memcmp(ptrs[s] + qi, "rem", 3) == 0 &&
                                        (qi == 0 || ptrs[s][qi - 1] == ' ' || ptrs[s][qi - 1] == '\t' || ptrs[s][qi - 1] == '\n') &&
                                        (qi + 3 == sln || ptrs[s][qi + 3] == ' ' || ptrs[s][qi + 3] == '\t' || ptrs[s][qi + 3] == '\n')) {
                                        multiline = true;
                                        break;
                                    }
                                }
                            }
                            // Compute exclusive (end_line, end_col) of trimmed last clause.
                            proven_u32 el = f->kids[st[ns - 1]]->tok.line;
                            proven_u32 ec = f->kids[st[ns - 1]]->tok.col;
                            for (const char *p = ptrs[ns - 1]; p < sl_end[ns - 1]; p++) {
                                if (*p == '\n') { el++; ec = 1; } else { ec++; }
                            }
                            char rbuf[1024];
                            size_t rlen = 0;
                            bool fits = true;
                            proven_u32 ind = f->kids[st[0]]->tok.col > 0 ? f->kids[st[0]]->tok.col - 1 : 0;
                            for (proven_size_t k = 0; k < ns; k++) {
                                if (k > 0) {
                                    if (multiline) {
                                        if (rlen + 1 + ind >= sizeof rbuf) { fits = false; break; }
                                        rbuf[rlen++] = '\n';
                                        for (proven_u32 qi = 0; qi < ind; qi++) rbuf[rlen++] = ' ';
                                    } else {
                                        if (rlen + 1 >= sizeof rbuf) { fits = false; break; }
                                        rbuf[rlen++] = ' ';
                                    }
                                }
                                proven_size_t s = ord[k];
                                size_t sln = (size_t)(sl_end[s] - ptrs[s]);
                                if (rlen + sln >= sizeof rbuf) { fits = false; break; }
                                memcpy(rbuf + rlen, ptrs[s], sln);
                                rlen += sln;
                            }
                            if (fits) {
                                rbuf[rlen] = '\0';
                                ck_last_set_edit(out, LOW_EDIT_CERTAIN,
                                                 f->kids[st[0]]->tok.line, f->kids[st[0]]->tok.col,
                                                 el, ec, rbuf);
                            }
                        }
                    }
                }
            }
            return;
        }
        if (r > maxr) maxr = r;
        i = e - 1;
    }
}
static void ck_clause_order(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if ((f->kids[0]->tok.kw == LOW_KW_ACTOR || f->kids[0]->tok.kw == LOW_KW_TRAIT) && f->nkids >= 3 &&
            f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            // actor 안의 proc 과 **trait 의 메서드 서명**(`reserve input s self . … effects state via self .`)도 같은 차례
            const low_cst_t *blk = f->kids[f->nkids - 1];
            if (f->kids[0]->tok.kw != LOW_KW_TRAIT) {
                for (proven_size_t j = 0; j < blk->nkids; j++) ck_clause_order_one(out, blk->kids[j], 2);
                continue;
            }
            // trait 의 서명은 **점마다 form 하나**다: `get input s self .` 가 이름과 첫 절, 뒤따르는 `effects state .`·
            //   `output u64 .` 는 절 낱말로 시작하는 form 이다. 이름으로 시작하는 form 이 새 서명을 연다.
            int maxr = -1;
            bool told = false;                       // 한 서명에 한 번만(WO-0219 — 전엔 99 를 넣어 뒤 절마다 다시 울렸다)
            for (proven_size_t j = 0; j < blk->nkids; j++) {
                const low_cst_t *m = blk->kids[j];
                if (!m || m->kind != LOW_CST_FORM || m->nkids < 1 || !ck_atom(m->kids[0])) continue;
                proven_size_t at = 0;
                if (!low_is_clause_word(m->kids[0]->tok.lex)) {
                    maxr = -1;
                    told = false;
                    if (m->nkids < 2 || !ck_atom(m->kids[1]) || !low_is_clause_word(m->kids[1]->tok.lex)) continue;
                    at = 1;
                }
                if (told) continue;
                int r = veq(m->kids[at]->tok.lex, "input") ? low_input_rank(m, at, m->nkids) : low_clause_rank(m->kids[at]->tok.lex);
                if (r < 0) continue;
                if (r < maxr) {
                    static char tmsgs[17][17][520];
                    char *buf = tmsgs[r][maxr];
                    low_bfmt(buf, sizeof tmsgs[0][0],
                             "{} comes after {} in a trait method signature. It has the same ONE order as an op header "
                             "(`--fmt` moves the non-input clauses for you; inputs pair with the implementation's inputs, so reorder those yourself)",
                             proven_arg_cstr(ck_rank_name(r)), proven_arg_cstr(ck_rank_name(maxr)));
                    emit_at(out, "E-CLAUSE-ORDER", buf, m->kids[at]);
                    told = true;
                    continue;
                }
                if (r > maxr) maxr = r;
            }
        } else ck_clause_order_one(out, f, 2);
    }
}

void ck_alloc_cap(low_check_result_t *out, const low_parse_result_t *pr) {
    ck_clause_order(out, pr);
    ck_actor_caps(out, pr);
    ck_task_alloc(out, pr);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        // ★★★ **OS 가 없는 기계엔 OS 능력이 없다** (RFC-0038 · RFC-0030 D4 — 2026-08-01).
        //
        //   `E-HEAP-NOHOST`(자라는 뿌리)·`E-FLOAT-NOFLOAT`(부동소수)의 **형제**다. 힙과 FPU 는 막으면서
        //   **파일·소켓·터미널·인자·환경은 안 막고 있었다** — 그런데 프리스탠딩 프로파일에는
        //   그것들을 줄 OS 자체가 없다. RFC-0030 D4 가 이미 그렇게 적어 두었다:
        //   *"프리스탠딩(embedded): OS 없음 → args/env/exit 없음. 플랫폼 cap(mmio/device)만."*
        //
        //   ☞ 실측(2026-08-01, 빌드 서버): `tests/prog/greet.low`(cap io 로 인사말을 찍는다)가
        //     `--target cortex_m --check` 에서 **초록**이었고, 방출된 C 는 `printf` 를 부르는데
        //     프리스탠딩 헤더엔 `<stdio.h>` 가 없다 ⇒ 실기 툴체인에서 **컴파일 불가**.
        //     즉 검사기가 통과시킨 프로그램을 백엔드가 지을 수 없었다. **둘 중 하나는 거짓말이다.**
        //   ⇒ 남기는 것: `cap machine`·`cap device`(하드웨어는 거기 있다) · `cap c_abi`(C 호출은
        //     베어메탈에서도 뜻이 있다) · `cap allocator`(alloc 효과는 위에서 이미 막힌다).
        if (low_ir_target()->no_heap) {
            static const char *hostcaps[] = { "io", "file_system", "net", "process", "tty", "args", "env", "clock", "random" };
            for (proven_size_t q = 0; q < h.np; q++)
                for (proven_size_t z = h.p[q].ts; z + 1 < h.p[q].te; z++) {
                    if (!ck_atom(f->kids[z]) || !veq(f->kids[z]->tok.lex, "cap")) continue;
                    if (!ck_atom(f->kids[z + 1])) continue;
                    for (proven_size_t c = 0; c < sizeof hostcaps / sizeof hostcaps[0]; c++)
                        if (veq(f->kids[z + 1]->tok.lex, hostcaps[c]))
                            emit(out, "E-CAP-NOHOST",
                                 "this op asks for an OPERATING SYSTEM capability, but the build target "
                                 "is FREESTANDING (`machine.no_heap` — a bare-metal profile like "
                                 "cortex_m). There is no filesystem, no socket, no terminal, no argv "
                                 "and no environment there: the capability is not merely unavailable, "
                                 "it does not exist. Sibling of E-HEAP-NOHOST and E-FLOAT-NOFLOAT. "
                                 "On bare metal you get the hardware instead — `cap device` (MMIO), "
                                 "`cap machine` (instructions), `cap c_abi` (call into C). RFC-0038 · RFC-0030 D4",
                                 f->kids[1]->tok.line);
                }
        }
        bool alloc = false, heap = false;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++) {
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "alloc")) alloc = true;
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "heap"))  heap = true;
        }
        // 권한 입력의 종류와 영역 블록의 종류를 센다 — 둘 다 두 뿌리 가운데 하나를 연다.
        bool cap_fixed = false, cap_heap = false, rparam = false;
        for (proven_size_t q = 0; q < h.np; q++)
            for (proven_size_t z = h.p[q].ts; z < h.p[q].te; z++) {
                if (!ck_atom(f->kids[z])) continue;
                if (veq(f->kids[z]->tok.lex, "region")) rparam = true;
                if (veq(f->kids[z]->tok.lex, "cap") && z + 1 < h.p[q].te && ck_atom(f->kids[z + 1])) {
                    if (veq(f->kids[z + 1]->tok.lex, "allocator")) cap_fixed = true;
                    if (veq(f->kids[z + 1]->tok.lex, "heap"))      cap_heap = true;
                }
            }
        bool blk_heap = ck_has_region_kind(f, true), blk_fixed = ck_has_region_kind(f, false);
        // ★★★★ RFC-0112 D6 (WO-0213) — **권한을 든 값도 권한이다.** 권한 칸을 가진 actor(또는 그것을 담은
        //   단형화 인스턴스 `vec#u32#allocs.heap_bytes`)를 입력·지역으로 쥔 op 은, 그 actor 를 띄운 자리가 이미
        //   권한을 쥐고 있었으므로(`E-CAP-FORGE`) 같은 종류의 권한을 받은 것과 같다. `via` 를 적은 제네릭 op 도
        //   권한을 타입 인자로부터 받는다.
        {
            bool via = false;
            for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
                if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "via")) via = true;
            if (via) { cap_fixed = true; cap_heap = true; }
            if (!cap_heap || !cap_fixed) ck_held_actor_caps(f, f, &cap_fixed, &cap_heap);
        }
        // ★★★★ **자라는 뿌리는 호스티드에만 있다** (RFC-0112 D2(3) · WO-0211 — `E-ALLOC-NOHEAP` 을 대신한다).
        //   전엔 no_heap 타깃에서 `alloc` **전체**를 막았다(F3) — 고정 창에서 깎는 일까지. 그런데
        //   베어메탈이 못 하는 것은 *자라는 것* 하나다. 그래서 막는 것도 그 하나다: `heap` 효과 ·
        //   `cap heap` 입력 · `region <이름> heap` 블록. 셋 중 어느 자리로 들어와도 같은 진단이다.
        if (low_ir_target()->no_heap && (heap || cap_heap || blk_heap)) {
            emit(out, "E-HEAP-NOHOST",
                 "this op asks for the GROWING root — the `heap` effect, a `cap heap` input or a "
                 "`region <name> heap` block — but the build target is FREESTANDING (`machine.no_heap`, "
                 "e.g. cortex_m). A bare-metal board has no allocator that can hand out more memory at "
                 "run time. What it DOES have is the fixed window its linker script reserves: carve from "
                 "that with `cap allocator` / `effects alloc` or any other region kind (RFC-0112 D2 · "
                 "RFC-0038 — the gate is on what the MACHINE cannot do, and only that)",
                 f->kids[1]->tok.line);
            continue;
        }
        if (heap && !cap_heap && !blk_heap)
            emit(out, "E-HEAP-NOCAP",
                 "this op declares the `heap` effect but receives NO right to grow the root. There is "
                 "no ambient heap in this language: to take memory that can grow you must be HANDED it "
                 "— `input h cap heap .` — or open a `region <name> heap do … end` block (RFC-0112 D2). "
                 "`cap allocator` is the FIXED window and does not authorize growth",
                 f->kids[1]->tok.line);
        if (!alloc) continue;
        bool has_cap = cap_fixed || rparam || blk_fixed;
        // ★★★ **어휘 `region` 블록도 할당 권한이다**(SPEC-004 §4.5 도입형태 ①) — 고정 창의 블록이면.
        //   ★ 본문 **어디든** 있으면 된다 — 루프 안에 있을 수도 있다(첫 판이 최상위만 봐서 놓쳤다).
        if (!has_cap)
            emit(out, "E-ALLOC-NOCAP",
                 "this op declares the `alloc` effect but receives NO allocation capability. "
                 "There is no ambient heap in this language (RFC-0043 D1): to allocate you must be "
                 "HANDED the right — `input a cap allocator .` or `input r region <name> . .` "
                 "(a region IS an arena allocator, RFC-0043 D7). An allocation nobody granted is "
                 "exactly the hidden dependency this model removes",
                 f->kids[1]->tok.line);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **MMIO 도 권한이다** (RFC-0042 D2/D7) — 할당과 **같은 규율**
//
//   디바이스 레지스터를 만지려면 **`cap mmio` 를 건네받아야** 하고, **`device` 효과**를
//   선언해야 한다. 그렇지 않으면 그것은 **ambient 하드웨어 접근**이다 — 요청하지 않았고,
//   제어할 수 없고, 숨은 의존이다. **allocator 와 정확히 같은 문제**다(RFC-0043 D1).
//
//   ★ 그리고 `raw`/`addr` 로 만지면 **`unsafe`** 다(D7). 그 규율은 이미 강제된다.
// ★★★ **effect ↔ capability LINK — io 편** (RFC-0007 §6.7). cap-effect = { io, device }.
//   device 는 ck_mmio(E-MMIO-NOCAP)가 잡는다. io 도 같은 불변식: `effects io` 를 선언하면
//   **io 를 인가하는 capability 값**을 시그니처에 하나라도 들고 있어야 한다(`input … cap … .`).
//   없으면 E-EFFECT-NO-CAP. (LINK 는 §6.7 대로 **소유 불변식**만 — 어느 cap 이 io 를 인가하는지의
//   타입 매핑은 RFC-0011. 그래서 여기선 `cap` 토큰 보유만 본다; region 은 alloc 권한이라 제외.)
// ★★★★ **`atomic` 도 권한 효과다** (2026-09-15, 소유자 결정 — *"cap atomic 요구하게 하고"*). 권한 표에는 `cap atomic` 이
//   있었는데 `effects atomic` 은 그것 없이 통과했다 — 짝의 한쪽이 비어 있었다. io·alloc·heap 과 같은 규칙:
//   효과 줄에 `atomic` 을 적으면 `input … cap atomic .` 을 받아야 한다. `via` 로 효과를 타입 인자에게서 받는 제네릭 op 은
//   권한도 그쪽에서 온다(alloc 과 같은 처방).
void ck_atomic_cap(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        bool atomic = false, via = false;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++) {
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "atomic")) atomic = true;
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "via")) via = true;
        }
        if (!atomic || via) continue;
        bool has_cap = false;
        for (proven_size_t q = 0; q < h.np && !has_cap; q++)
            for (proven_size_t z = h.p[q].ts; z + 1 < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "cap") &&
                    ck_atom(f->kids[z + 1]) && veq(f->kids[z + 1]->tok.lex, "atomic")) has_cap = true;
        if (!has_cap)
            emit(out, "E-ATOMIC-NOCAP",
                 "this op declares the `atomic` effect but receives NO `cap atomic`. Like `io`, `alloc` and `heap`, "
                 "`atomic` is an effect you are HANDED the right to: `input k cap atomic .` (§7.2 (6))",
                 f->kids[1]->tok.line);
    }
}
void ck_io_cap(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        bool io = false;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "io")) io = true;
        if (!io) continue;
        bool has_cap = false;
        // ★★★ **`region` 블록은 여기서 세지 않는다** (2026-07-20 — 구멍을 막는다).
        //
        //   ☞ 여기 `ck_alloc_cap` 에서 복사해 온 블록이 있었다: *"어휘 region 블록도 할당
        //     권한이다"* — **할당 검사에서는 맞는 말이고, io 검사에서는 틀린 말이다.**
        //     그 결과 `region r arena do … end` 한 줄이 `effects io` 를 **능력 없이 통과**시켰다:
        //
        //         proc no_cap_io … effects io . do  region r arena do … end  return 1 . end
        //         → check: ok          (region 을 빼면 E-EFFECT-NO-CAP)
        //
        //   ★★★ **할당할 권리가 입출력을 인가했다.** 그리고 **바로 위 이 함수의 머리 주석이
        //     "region 은 alloc 권한이라 제외" 라고 적어 두고 있었다** — 주석과 코드가 한 줄
        //     사이에서 어긋나 있었고, 아무 픽스처도 `region` 과 `effects io` 를 같이 쓰지
        //     않아서 여태 안 보였다(교훈 6).
        //   ⇒ 복사해 온 검사는 **원래 자리의 전제까지 함께 오지 않는다.** 지운다.
        // ★★★ **어느 cap 인지도 본다** (2026-07-20 — SPEC-010 §31 이 규범으로 요구한다:
        //   *"effect 클래스 X 를 행사하려면 `cap X` 를 보유해야 한다"*).
        //
        //   ☞ 전엔 **`cap` 토큰이 하나라도 있으면** 통과였다. 그래서 이런 것이 초록이었다:
        //         input k cap args .  … effects io .        → check: ok
        //         input k cap teleporter . … effects io .    → check: ok
        //     ★★★ **`cap teleporter` 는 이 저장소가 "이미 거절한다" 고 적어 둔 바로 그 예시다**
        //       — 진입점(E-ENTRY-CAP)에서만 거절했고, 그 밖에서는 io 를 인가하고 있었다.
        //     ⇒ 능력 규율의 값은 *"권한을 가진 자만 한다"* 인데, **아무 권한이나** 되면
        //       그 값이 통째로 사라진다. 그런데 시그니처는 여전히 검사받은 것처럼 읽힌다.
        //
        //   ★ **io 를 인가하는 cap 은 닫힌 집합**이다 — 실측으로 정한다:
        //       `cap io`          `lib/out.low`·`lib/fmt.low`
        //       `cap file_system` `lib/file.low` 이 `effects io` 와 함께 쓴다(정당하다)
        //     ⇒ 그 둘만 센다. 새 종류가 생기면 **여기서 막히고, 그때 답한다**(조용히 늘지 않는다).
        //   ☞ `asm` 은 이미 자기 클래스(`machine`)를 검사한다 — io 만 안 하고 있었다.
        for (proven_size_t q = 0; q < h.np && !has_cap; q++)
            for (proven_size_t z = h.p[q].ts; z + 1 < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "cap") &&
                    ck_atom(f->kids[z + 1]) &&
                    (veq(f->kids[z + 1]->tok.lex, "io") ||
                     veq(f->kids[z + 1]->tok.lex, "file_system") ||
                     veq(f->kids[z + 1]->tok.lex, "net") ||
                     veq(f->kids[z + 1]->tok.lex, "process") ||   // ★ RFC-0136 — 프로그램을 띄우는 것도 바깥과의 대화다
                     veq(f->kids[z + 1]->tok.lex, "tty") ||
                     // ★ 시계도 io 를 인가한다 (RFC-0090 N1) — 시계를 읽는 것은 **바깥을 보는
                     //   일**이다. 값을 만들지 않고 관찰만 하지만, 그 관찰이 결정성을 깬다.
                     veq(f->kids[z + 1]->tok.lex, "clock") ||
                     // ★ `cap random` 도 `io` 효과를 인가한다 — OS 에게 엔트로피를 청하는
                     //   것은 바깥과의 대화다(시계와 같은 자리, RFC-0090 N3b).
                     veq(f->kids[z + 1]->tok.lex, "random"))) has_cap = true;
        if (!has_cap)
            emit(out, "E-EFFECT-NO-CAP",
                 "this op declares the `io` effect but receives NO capability that authorizes it. "
                 "`io` is a cap-effect (RFC-0007 §6.7): I/O is a RIGHT you are HANDED, not an ambient "
                 "power — `input fs cap file_system .` (or another `cap …` input). An effect you "
                 "declare but hold no capability for is a claim the signature cannot back",
                 f->kids[1]->tok.line);
    }
}
// ★★★ **권한은 머리 줄에서 머리 줄로만 건넨다** (RFC-0147 §5.3 · 2026-10-12 소유자 «1번 c … 3번 막으세요» · 정본 §7.2.1 (1b) · (1d)).
//   ① 권한을 **지역 이름에 옮겨 담는 줄** 자체를 거절한다(`let k cap io out.` → `E-CAP-LOCAL`). 전엔 담는 줄은 서고 그 이름을
//      쓰는 자리에서 거절했다 — 잘못은 담는 줄에 있으므로 그 줄을 가리킨다. (쓰는 자리의 검사는 `low_ir.c` 에 그대로 남는다.)
//   ② 권한을 **내놓는 op** 을 거절한다(`output cap io .` → `E-CAP-OUTPUT`). 권한은 받는 것이지 op 이 지어 돌려주는 값이 아니다.
//      출력 절에 적힌 타입을 본다(`option cap io` · 괄호 안도). 권한 칸을 가진 구조체 · actor 는 여기서 보지 않는다(`E-CAP-FORGE` 의 자리).
static bool ck_span_has_cap(const low_cst_t *nd) {
    if (!nd) return false;
    if (ck_atom(nd)) return veq(nd->tok.lex, "cap");
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_span_has_cap(nd->kids[i])) return true;
    return false;
}
static void ck_cap_carry_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd || ck_atom(nd)) return;
    if (nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(nd->kids[1]) && ck_atom(nd->kids[2]) && veq(nd->kids[2]->tok.lex, "cap") && ck_atom(nd->kids[3]))
        emit(out, "E-CAP-LOCAL",
             "a capability is copied into a LOCAL name here. A capability is not a value you carry in a local: "
             "only an input of this op names a right it was handed. Delete this binding and write the input's own "
             "name wherever the capability is needed (RFC-0030 D2)",
             nd->kids[0]->tok.line);
    if (nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_FN || nd->kids[0]->tok.kw == LOW_KW_PROC)) {
        low_op_header_t h = low_op_header(nd);
        for (proven_size_t j = h.out_s; j < h.out_e && j < nd->nkids; j++)
            if (ck_span_has_cap(nd->kids[j])) {
                emit(out, "E-CAP-OUTPUT",
                     "this op's `output` is a capability. A capability is HANDED IN — from the entry point, input to "
                     "input — and no op gives one back: an op that returned a right would be a second source of it, "
                     "one the signatures of its callers do not show. Take the capability as an `input` where it is "
                     "needed (RFC-0030 D2)",
                     nd->kids[0]->tok.line);
                break;
            }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_cap_carry_walk(out, nd->kids[i]);
}
void ck_cap_carry(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) { ck_cur_form = pr->forms[i]; ck_cap_carry_walk(out, pr->forms[i]); }
}
// ★★★ **no_float 타깃의 부동** (RFC-0038 D5 — 임베디드 floor; E-HEAP-NOHOST 의 형제). 처음 판(2026-08)은 `f32` · `f64` 를
//   둘 다 «존재하지 않는다» 로 거절했다. 아래가 2026-11-08 판이다.
// ★★★ 2026-11-08 (RFC-0156 §8-10 · 정본 §5.6 (4-1) · (4-2) · BTS R1.3) — `f32` 는 **어느 대상에나 있는** 타입이다. 부동소수점 장치가 없는
//   대상은 C 컴파일러의 소프트웨어 부동으로 낸다 — 잰 대상(`soft_f32`: AVR, QEMU 에서 VM 과 같은 비트)에서는 받는다.
//   아직 재지 못한 대상(`cortex_m` · `cheriot` · `word16`)에서는 **정책이 아니라 도구의 한계**로 거절한다(E-FLOAT-NOTYET).
//   `f64` 는 선택이다 — 장치 없는 대상에서는 그대로 E-FLOAT-NOFLOAT(avr-gcc 의 `double` 은 기본 32 비트라 정직하게 낼 수 없다).
//   타입 낱말 없는 부동 리터럴은 `f64` 로 읽히므로 `f64` 와 같이 다룬다.
static void ck_float_words(const low_cst_t *nd, bool *w32, bool *w64, bool *lit) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        proven_u8str_view_t w = nd->tok.lex;
        if (veq(w, "f32")) *w32 = true;
        else if (veq(w, "f64")) *w64 = true;
        else if (w.size >= 2 && w.ptr[0] >= '0' && w.ptr[0] <= '9')
            for (proven_size_t z = 1; z < w.size; z++) if (w.ptr[z] == '.') { *lit = true; break; }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_float_words(nd->kids[i], w32, w64, lit);
}
void ck_float_target(low_check_result_t *out, const low_parse_result_t *pr) {
    const low_target_t *t = low_ir_target();
    if (!t->no_float) return;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC && kw != LOW_KW_STRUCT &&
            kw != LOW_KW_TYPE && kw != LOW_KW_NEWTYPE) continue;
        bool w32 = false, w64 = false, lit = false;
        ck_float_words(f, &w32, &w64, &lit);
        const proven_u32 ln = (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM) ? f->kids[1]->tok.line : f->line;
        if (w64 || (lit && !w32))
            emit(out, "E-FLOAT-NOFLOAT",
                 "this declaration uses `f64` (or a float literal with no `f32` in sight, which reads as `f64`), but the build "
                 "target has no floating-point unit (`machine.no_float`). `f64` is optional and this target does not have it — "
                 "the C compiler's software `double` is not a 64-bit IEEE value everywhere (avr-gcc's is 32 bits). Use `f32`, "
                 "fixed-point integers, or a target with float", ln);
        else if (w32 && t->soft_f32 == 2)
            // ★ 2026-11-13 (W-20261113-1253 · RFC-0157 §8-8 · 소유자 «소프트웨어 f32는 테스트 없이 일단 만들어만 두고, 제대로 동작하지 않는 것을
            //   경고하는 번역 메시지를 써 놓읍시다. 개발자에게 연락하라고 해 주세요») — 받되, 실행해 확인하지 않았다고 알린다.
            warn(out, "W-FLOAT-UNTESTED",
                 "this declaration uses `f32` on a target with no floating-point unit. Software `f32` is built for this target, "
                 "but it has not been run and checked against the other back ends, so it may not work correctly. If a result looks "
                 "wrong, please contact the Lowent developer: https://github.com/rubidus-api/lowent_lang/issues", ln);
        else if (w32 && !t->soft_f32)
            emit(out, "E-FLOAT-NOTYET",
                 "this declaration uses `f32`. `f32` is on every target (canon 5.6 (4-1)), computed in software where there is no "
                 "floating-point unit — but this tool has not yet built and measured software `f32` for this target (RFC-0157). "
                 "It is a limit of the tool, not of the language: the AVR targets have it today", ln);
    }
}
// ★★ RFC-0151 Q1 ⓑ (2026-10-22) — **128 비트 정수는 될 수 있는 대상에서, 될 수 있는 자리에만** 선다.
//   ① 대상이 128 비트 정수를 갖지 않으면(32 비트 셋 · `word16`) 그 낱말이 어디 있든 E-INT128-TARGET.
//   ② 첫 판은 스칼라만이다 — 지역 · 입력 · 결과 · 셈 · 견줌 · 비트 · 넓히기 · 좁히기. 구조체 칸 · 슬라이스 · 배열 · 뷰 · 벡터의 원소와
//      C 경계(`extern`)는 E-INT128-PLACE 로 거절한다 — 그 자리는 바이트 배치 · C ABI 를 정해야 선다(RFC-0151 §9.4).
static bool ck_is_w128(const low_cst_t *a) { return ck_atom(a) && (veq(a->tok.lex, "u128") || veq(a->tok.lex, "i128")); }
static void ck_int128_walk(low_check_result_t *out, const low_cst_t *nd, int in_struct, int in_extern) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) return;
    // ★ RFC-0151 §9.4.1 (2026-10-24) — 이 폼 자신이 `extern` 을 지니면 그 머리의 낱말도 C 경계다. 전엔 자식을 다 본 **뒤에** 셈해서,
    //   `export extern fn f input a u128 .` 처럼 한 겹 안쪽 폼이 되는 선언의 128 비트 입력이 거절되지 않았다(RFC 와 진단은 «거절» 이라 말했다).
    if (nd->kind == LOW_CST_FORM)
        for (proven_size_t j = 0; j < nd->nkids; j++) if (ck_atom(nd->kids[j]) && veq(nd->kids[j]->tok.lex, "extern")) in_extern = 1;
    for (proven_size_t j = 0; j < nd->nkids; j++) {
        const low_cst_t *a = nd->kids[j];
        if (!ck_is_w128(a)) continue;
        if (!low_ir_target()->int128) {
            emit(out, "E-INT128-TARGET", "`u128` / `i128` are not on this target — it has no 128-bit integer (the 32-bit targets and `word16`; "
                 "the emitted C would need `__int128`). Build for a 64-bit target, or carry the number in two `u64` (RFC-0151)", a->tok.line);
            continue;
        }
        const low_cst_t *prev = j ? nd->kids[j - 1] : NULL;
        // ★ RFC-0151 §9.4.1 (소유자 2026-10-24) — 구조체 칸 · 슬라이스 · 배열 · 뷰 · 스택의 원소는 연다(배치는 C 컴파일러를 따른다 —
        //   크기 16 · 정렬 16 · 작은 끝이 먼저). SIMD 레인(`vec` · `matrix`)과 C 경계는 그대로 닫혀 있다.
        const bool lane = prev && ck_atom(prev) && (veq(prev->tok.lex, "vec") || veq(prev->tok.lex, "matrix"));
        (void)in_struct;
        if (lane || in_extern)
            emit(out, "E-INT128-PLACE", in_extern ? "a 128-bit integer does not cross the C boundary (`extern`) — its C ABI is not opened; pass two `u64` (RFC-0151 §9.4.1)"
                 : "a 128-bit integer cannot be a SIMD lane (`vec` · `matrix`) — no target's vector unit has 128-bit integer lanes (RFC-0151 §9.4.1)", a->tok.line);
    }
    int s2 = in_struct, e2 = in_extern;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0])) {
        if (nd->kids[0]->tok.kw == LOW_KW_STRUCT) s2 = 1;
        for (proven_size_t j = 0; j < nd->nkids; j++) if (ck_atom(nd->kids[j]) && veq(nd->kids[j]->tok.lex, "extern")) e2 = 1;
    }
    for (proven_size_t j = 0; j < nd->nkids; j++) if (nd->kids[j]->kind != LOW_CST_ATOM) ck_int128_walk(out, nd->kids[j], s2, e2);   // `extern` 의 머리는 블록 안에 있기도 하다(블록 머리) — C 경계로 본다
}
// 구조체 `ty` 가 (안쪽 구조체를 거쳐서라도) 128 비트 정수 칸을 갖는가
static bool ck_struct_has_w128(const low_parse_result_t *pr, proven_u8str_view_t ty, int depth) {
    if (depth > 8) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT) continue;
        if (!ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fl = blk->kids[q];
            if (fl->kind != LOW_CST_FORM) continue;
            for (proven_size_t z = 1; z < fl->nkids; z++) {
                if (ck_is_w128(fl->kids[z])) return true;
                if (ck_atom(fl->kids[z]) && fl->kids[z]->tok.kind == LOW_TOK_IDENT && ck_struct_has_w128(pr, fl->kids[z]->tok.lex, depth + 1)) return true;
            }
        }
        return false;
    }
    return false;
}
void ck_int128(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        int ex = 0;
        if (f->kind == LOW_CST_FORM)
            for (proven_size_t j = 0; j < f->nkids; j++) if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "extern")) ex = 1;
        // ★ RFC-0151 §9.4.1 (2026-10-24) — `export extern fn …` 은 낱말 `extern` 이 폼에서 빠지고 `is_extern` 표시로만 남는다. 전엔 낱말만
        //   찾아서 C 경계의 128 비트 입력 · 결과가 **거절되지 않았다**(RFC-0151 §9.4 와 진단은 «거절» 이라 말했다). 머리의 낱말만 본다 —
        //   몸(블록) 안은 C 경계가 아니다.
        if (f->kind == LOW_CST_FORM && f->is_extern && !ex && low_ir_target()->int128)
            for (proven_size_t j = 0; j < f->nkids; j++)
                if (ck_is_w128(f->kids[j]))
                    emit(out, "E-INT128-PLACE", "a 128-bit integer does not cross the C boundary (`extern`) — its C ABI is not opened; pass two `u64` (RFC-0151 §9.4.1)",
                         f->kids[j]->tok.line);
        // ★ RFC-0151 §9.4.1 · RFC-0132 P4d — 128 비트 칸을 가진 구조체도 C 경계를 넘지 않는다(그 칸의 C 배치를 열지 않았다). C 를 부르는
        //   extern 의 머리(입력 · 결과)가 그런 구조체를 이름 대면 거절한다 — 안 그러면 `struct lw_sty_N` 이 그 칸을 64 비트로 적는다.
        if (f->kind == LOW_CST_FORM && (f->is_extern || ex) && low_ir_target()->int128) {
            low_op_header_t hx = low_op_header(f);
            for (proven_size_t j = 0; j < f->nkids; j++) {
                const low_cst_t *k = f->kids[j];
                if (k->kind == LOW_CST_BLOCK) break;
                if (hx.body && k == hx.body) break;
                if (ck_atom(k) && k->tok.kind == LOW_TOK_IDENT && ck_struct_has_w128(pr, k->tok.lex, 0))
                    emit(out, "E-INT128-PLACE", "this struct holds a 128-bit integer field, and a 128-bit integer does not cross the C boundary "
                         "(`extern`) — split the field into two `u64` for the C side (RFC-0151 §9.4.1)", k->tok.line);
            }
        }
        // 머리의 낱말(입력 · 결과)은 그 폼의 아이들에 바로 있다 — 몸(블록)은 C 경계가 아니다
        ck_int128_walk(out, f, f->kind == LOW_CST_FORM && f->nkids && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT, ex);
    }
}
// ★★★ **벡터/마스크는 순수 값이다 — 소유·빌림 수식자가 붙을 수 없다** (RFC-0040; PRINCIPLES.md §0).
//   `vec`/`mask` 는 SIMD **레지스터 값**이다: 레인이 숫자이고 값으로 **복사**되며(rvalue), `drop` 도 완결도
//   없는 자원 아닌 값. 그래서 `owned`(선형 소유)·`ref`/`mut_ref`(빌림)·`mut`(쓰기 접근)는 **아무것도 바꾸지
//   못하는 장식**이다 — 심지어 `owned vec` 은 복사 가능 값에 선형성을 **잘못** 강제할 수 있다. 배열/슬라이스는
//   주소 있는 **메모리**라 이 수식자들이 정상이지만(그건 안 건드린다), 벡터엔 무의미하므로 **거절**한다.
void ck_vec_value(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        for (proven_size_t q = 0; q < h.np; q++) {
            // 수식자를 직접 벗겨 **진짜 타입 head** 를 찾는다. low_op_header 는 mut/owned/unsafe_ptr 만
            // core 로 벗기고 ref/mut_ref 는 core 에 남기므로(borrow 수식자), 여기서 함께 스킵한다.
            // head 가 vec/mask 이면서 그 앞에 소유·빌림 수식자가 있으면 거절 — `mut slice vec`(head=slice,
            // 벡터는 원소)처럼 벡터가 **집합체의 원소**인 정상 케이스는 head 로 걸러져 오검출되지 않는다.
            proven_size_t z = h.p[q].ts; bool qual = false;
            for (; z < h.p[q].te && f->kids[z]->kind == LOW_CST_ATOM; z++) {
                proven_u8str_view_t m = f->kids[z]->tok.lex;
                if (veq(m, "owned") || veq(m, "mut") || veq(m, "ref") || veq(m, "mut_ref")) qual = true;
                else if (veq(m, "unsafe_ptr") || veq(m, "comptime")) { /* 소유·빌림 아님 — 넘김 */ }
                else break;   // head
            }
            if (z >= h.p[q].te || f->kids[z]->kind != LOW_CST_ATOM) continue;
            proven_u8str_view_t ct = f->kids[z]->tok.lex;
            if (qual && (veq(ct, "vec") || veq(ct, "mask")))
                emit(out, "E-VEC-QUAL",
                     "a `vec`/`mask` is a pure VALUE (an SIMD register — its lanes are numbers, copied "
                     "by value, never a resource with `drop`). `owned`/`ref`/`mut` are meaningless on it "
                     "(RFC-0040; PRINCIPLES.md §0 forbids a qualifier that changes nothing — `owned` would even "
                     "impose linearity on a copyable value). A vector is not addressable memory like a "
                     "slice/array; pass it by value: `input <name> vec <T> <n> .`",
                     f->kids[z]->tok.line);
        }
    }
}
// ★★★ **`unsafe target <iset>` — target-intrinsic 격리 게이트** (RFC-0040 D5). target intrinsic 은 VM 이 실행
//   못 하므로 **오라클(diff-sweep) 밖**이다(할당처럼). 그래서 지금은 **격리 스캐폴드**만 싣는다 — intrinsic 몸통은
//   없고, 이 op 이 (1) **아는 명령셋**을 대고(E-TARGET-ISET, 폐집합) (2) 그 명령셋을 **주는 target 에서만** 컴파일
//   되게(E-TARGET-INTRIN) 강제한다. 검증 불가한 건 하나도 안 실린다 — 나중에 intrinsic 이 이 게이트 안으로 들어온다.
// ★ 몸통 어딘가에서 그 낱말을 머리로 쓰는가 (intrinsic 사용 탐지)
bool ck_uses_head(const low_cst_t *nd, const char *w) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, w)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_uses_head(nd->kids[i], w)) return true;
    return false;
}
void ck_target_intrin(low_check_result_t *out, const low_parse_result_t *pr) {
    static const struct { const char *iset; const char *tgt; } ISETS[] = {
        { "x86_sse2", "x86_64" }, { "x86_avx2", "x86_64" }, { "x86_avx512", "x86_64" },
        { "arm_neon", "arm64" },  { "arm_sve", "arm64" },   { "riscv_v", "riscv64" },
    };
    // ★★★ **`avg` 의 격리를 푼다** (결함 노트 #70 · RFC-0115 §8-8, 2026-09-17).
    //   여기 있던 것: `avg` 를 «x86 PAVGB / ARM VRHADD 가 있어야 뜻이 서는 기계 붙박이» 로 보고
    //   `unsafe target <iset>` 안에서만 쓰게 막았다(`E-INTRIN-OUTSIDE` · `E-INTRIN-ISET`).
    //   ☞ 그런데 **정본 §6.3.7 은 `avg` 를 보통 레인 op 으로 적는다**. 그리고 실제로 두 뒤끝 모두
    //     기계 명령이 아니라 **넓힌 정수 산술**로 낸다(VM: u64 로 넓혀 더함 · 씨: 같은 식을 그대로
    //     찍는다). 곧 이 op 은 이미 어느 기계에서나 같은 값을 내고 오라클 안에 있다 —
    //     막고 있던 것은 **있지도 않은 기계 의존**이었다. 글과 도구가 갈린 자리에서 **글을 따른다.**
    //   ★ 잃지 않아야 할 지식: 뒷날 이 op 을 기계 명령으로 내리려는 처리기는 그 명령이 정확히
    //     (a+b+1)>>1 인지 확인해야 한다 — RISC-V 의 vaaddu 는 반올림이 vxrm CSR 에 달려 있어
    //     비트-정확이 보장되지 않는다. 그 사실은 정본 §6.3.7 의 [!주의] 로 옮겨 적었다.
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        if (!f->target_iset.size) continue;
        const char *need_tgt = NULL;
        for (proven_size_t z = 0; z < sizeof ISETS / sizeof ISETS[0]; z++)
            if (veq(f->target_iset, ISETS[z].iset)) { need_tgt = ISETS[z].tgt; break; }
        if (!need_tgt) {
            emit(out, "E-TARGET-ISET",
                 "`unsafe target <iset>` names an instruction set the compiler does not know (RFC-0040 D5). "
                 "The set is CLOSED, like the keyword vocabulary: x86_sse2 / x86_avx2 / x86_avx512 · arm_neon / "
                 "arm_sve · riscv_v. An unknown iset would be a silent no-op — refused instead", f->line);
            continue;
        }
        if (strcmp(low_ir_target()->name, need_tgt) != 0)
            emit(out, "E-TARGET-INTRIN",
                 "this `unsafe target <iset>` op needs an instruction set the BUILD TARGET does not provide — a "
                 "target-specific intrinsic op only compiles for its own target (RFC-0040 D5, RFC-0037 acceptance "
                 "bar): it breaks portability, so its target is visible and enforced. Build for the matching "
                 "target, or guard this op out on others (it is not a value this machine can compute)", f->line);
    }
}
// ★★★ **profile 이 동시성 상한을 게이팅한다** (RFC-0009 §105·§139).
//   `build profile <p>` 는 이 모듈이 **어떤 기계 위에서 살 것인가**를 말한다. 그 기계가 줄 수 없는
//   동시성을 쓰면 그것은 **컴파일 시에 알 수 있는 거짓말**이다:
//     freestanding = 동시성 0 · embedded = 정적 task graph · native = job/green thread · server = actor
//   level 은 **선언하지 않는다** — 쓴 구문에서 계산되고(§131) profile 이 상한을 건다.
//   ★ profile 을 **안 적으면 게이팅하지 않는다**(오늘 동작 유지) — 적은 사람만 그 약속에 매인다.
static int ck_conc_level_of(const low_cst_t *nd) {
    if (!nd) return 0;
    int lv = 0;
    if (nd->kind == LOW_CST_ATOM || (nd->kind == LOW_CST_FORM && nd->nkids && nd->kids[0]->kind == LOW_CST_ATOM)) {
        proven_u8str_view_t w = (nd->kind == LOW_CST_ATOM) ? nd->tok.lex : nd->kids[0]->tok.lex;
        // ★ **레벨 3(actor)은 `actor` 선언으로만 판정한다.** `send` 는 **채널 송신에도 쓰이고**
        //   (vm_tgroup), `drain` 은 아예 **사용자 op 이름**이기도 하다(vm_stackfast) — 낱말만 보고
        //   레벨을 올리면 **엉뚱한 프로그램을 고발한다**. 낱말이 두 뜻이면 그 낱말로 판정하지 않는다.
        // ★★★★★ **`spawn` 은 한 낱말이 두 등급이다** (2026-08-19, 소유자 결정 — 표를 다시 봄).
        //   RFC-0009 §6.1 은 level 1(data-parallel)의 opt-in 트리거로 **`spawn`/`task_group`** 을
        //   적어 두었고, 그 줄의 profile 칸이 바로 *"embedded = 정적 graph만"* 이다.
        //   level 2(actor)의 트리거는 `actor`·`channel`·**`spawn actor`**·`on` 이다.
        //   그런데 이 검사기는 **낱말만 보고** `spawn` 을 통째로 2 로 올렸다 ⇒ `task_group` 안의
        //   구조적 job spawn 이 모듈을 2 로 밀어 올려 **embedded 가 자기 것을 못 썼다.**
        //   ☞ 그래서 백로그에 *"spawn 이 level 2 라 embedded 는 한계"* 라고 적혀 있었는데,
        //     그것은 **표가 아니라 구현**의 상태였다. 표는 처음부터 허용하고 있었다.
        //   ⇒ 낱말이 두 뜻이면 **모양으로** 가른다(바로 위 문단이 `send`·`drain` 에 대해 이미
        //     내린 결론이다): `spawn actor …` · `spawn send …` 만 actor 급이고, 나머지
        //     `spawn <op> [args…]` 는 **구조적 job = level 1** 이다.
        if (veq(w, "spawn")) {
            lv = 1;
            if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[1]->kind == LOW_CST_ATOM &&
                (veq(nd->kids[1]->tok.lex, "actor") || veq(nd->kids[1]->tok.lex, "send")))
                lv = 2;
        }
        else if (veq(w, "spawn_task") || veq(w, "green_thread") ||
                 veq(w, "channel") || veq(w, "await") || veq(w, "schedule") || veq(w, "send")) lv = 2;
        else if (veq(w, "task_group")) lv = 1;                                // 정적 task graph
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        int c = ck_conc_level_of(nd->kids[i]);
        if (c > lv) lv = c;
    }
    return lv;
}
void ck_profile(low_check_result_t *out, const low_parse_result_t *pr) {
    static const struct { const char *name; int cap; } PROF[] = {
        { "freestanding", 0 }, { "embedded", 1 }, { "native", 2 }, { "server", 3 },
    };
    int cap = -1; proven_u32 pline = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1]) ||
            !veq(f->kids[0]->tok.lex, "build") || !veq(f->kids[1]->tok.lex, "profile")) continue;
        if (!ck_atom(f->kids[2])) continue;
        pline = f->kids[0]->tok.line;
        for (proven_size_t z = 0; z < sizeof PROF / sizeof PROF[0]; z++)
            if (veq(f->kids[2]->tok.lex, PROF[z].name)) { cap = PROF[z].cap; break; }
        if (cap < 0)
            emit(out, "E-PROFILE-UNKNOWN",
                 "the build PROFILE is a CLOSED set: freestanding · embedded · native · server "
                 "(RFC-0009 §105). The profile says what MACHINE this module will live on, and it "
                 "gates which concurrency features may exist — an unknown one would gate nothing "
                 "while looking like it gated something", pline);
    }
    if (cap < 0) return;   // profile 을 안 적었으면 게이팅하지 않는다
    int lv = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        int c = 0;
        if (f->kind == LOW_CST_FORM && f->nkids && ck_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_ACTOR) c = 3;      // actor 선언 자체가 server 급이다
        int b = ck_conc_level_of(f);
        if (b > c) c = b;
        if (c > lv) lv = c;
    }
    if (lv > cap)
        emit(out, "E-PROFILE-LEVEL",
             "this module uses a CONCURRENCY FEATURE its build profile does not provide "
             "(RFC-0009 §105/§139): freestanding has no concurrency at all, embedded has a static "
             "task graph, native adds jobs/green threads, server adds actors. The level is not "
             "declared — it is COMPUTED from the constructs you used — and the profile caps it. "
             "Either raise the profile or stop using the feature", pline);
}
// ☞ 옛 전위 `map` · `filter` 의 받는 자리 검사(`E-MAP-SINK`)는 그 연산과 함께 갔다(RFC-0150 Q3) — `collection.map` 의 받는 자리는
//   `mut slice` 매개변수이므로 보통 규칙이 본다.
// ★★★ **plain `field`/`set` 도 MMIO 접근이다** (RFC-0042 건전성 구멍). `read_volatile`/`write_volatile`
//   만 MMIO 로 보던 탓에, 같은 레지스터를 `field g idr` / `set (field g idr) …` / 붙임점 `g.idr` 로
//   만지면 cap·effect 게이트를 통째로 우회했다. 여기서는 **타입으로** 판정한다: 접근의 base 가
//   **mmio 로 표시된 struct 를 뷰하는 지역**일 때만 MMIO 로 센다(동명 필드 오탐 금지).
static bool ck_is_mmio_struct(const low_parse_result_t *pr, proven_u8str_view_t name) {
    if (!name.size) return false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_STRUCT || !ck_atom(f->kids[1])) continue;
        if (!proven_u8str_view_eq(f->kids[1]->tok.lex, name)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fld = blk->kids[j];
            if (fld->kind == LOW_CST_FORM && fld->nkids >= 1 && ck_atom(fld->kids[0]) &&
                veq(fld->kids[0]->tok.lex, "mmio")) return true;
        }
        return false;
    }
    return false;
}
typedef struct { proven_u8str_view_t name, ty; } ck_mm_bind_t;
// op 안의 var/let 바인딩을 name→타입이름 으로 모은다(한정자 mut/owned/ref/mut_ref 는 벗긴다).
static void ck_mm_collect_binds(const low_cst_t *nd, ck_mm_bind_t *b, proven_size_t *nb, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_VAR || nd->kids[0]->tok.kw == LOW_KW_LET) &&
        ck_atom(nd->kids[1])) {
        proven_size_t tw = 2;
        while (tw < nd->nkids && ck_atom(nd->kids[tw]) &&
               (veq(nd->kids[tw]->tok.lex, "mut") || veq(nd->kids[tw]->tok.lex, "owned") || veq(nd->kids[tw]->tok.lex, "view") ||
                veq(nd->kids[tw]->tok.lex, "ref") || veq(nd->kids[tw]->tok.lex, "mut_ref")))
            tw++;
        if (tw < nd->nkids && ck_atom(nd->kids[tw]) && nd->kids[tw]->tok.kw != LOW_KW_BE &&
            *nb < cap) {
            b[*nb].name = nd->kids[1]->tok.lex;
            b[*nb].ty   = nd->kids[tw]->tok.lex;
            (*nb)++;
        }
    }
    // ★★★ **파라미터도 이름이다** (2026-08-03). `input q mut tickq .` 의 `q` 를 안 모으면
    //   라이브러리 op 의 volatile 대상이 *"모르는 이름"* 이 되고, 보수 판정이 `cap mmio` 를
    //   요구한다 — 그게 리액터의 큐 조작을 막았다. 잡는 모양은 `var` 와 같다.
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_mm_collect_binds(nd->kids[i], b, nb, cap);
}
// ★★★ **파라미터도 이름이다 — 다만 volatile 판정에만 쓴다** (2026-08-03).
//   `ck_field_touches_mmio` 에까지 먹이면 **by-value mmio 파라미터**가 검사기에서 먼저
//   울어(E-MMIO-NOCAP) 하강이 내는 **더 정확한 진단**(E-MMIO-BYVALUE — 그 파라미터는 애초에
//   가질 수 없다)에 못 닿는다. 골든이 그것을 잡았다. ⇒ 넓힘은 **필요한 자리에만** 준다.
//   ☞ 파라미터는 폼이 아니라 **평평한 형제 원자**다(괄호 없는 전위 표기).
static void ck_mm_collect_params(const low_cst_t *nd, ck_mm_bind_t *b, proven_size_t *nb, proven_size_t cap) {
    if (!nd) return;
    for (proven_size_t i = 0; i + 2 < nd->nkids; i++) {
        if (!ck_atom(nd->kids[i]) || !veq(nd->kids[i]->tok.lex, "input")) continue;
        if (!ck_atom(nd->kids[i + 1])) continue;
        proven_size_t tw = i + 2;
        while (tw < nd->nkids && ck_atom(nd->kids[tw]) &&
               (veq(nd->kids[tw]->tok.lex, "mut") || veq(nd->kids[tw]->tok.lex, "owned") || veq(nd->kids[tw]->tok.lex, "view") ||
                veq(nd->kids[tw]->tok.lex, "ref") || veq(nd->kids[tw]->tok.lex, "mut_ref")))
            tw++;
        if (tw < nd->nkids && ck_atom(nd->kids[tw]) && *nb < cap) {
            b[*nb].name = nd->kids[i + 1]->tok.lex;
            b[*nb].ty   = nd->kids[tw]->tok.lex;
            (*nb)++;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_mm_collect_params(nd->kids[i], b, nb, cap);
}
static bool ck_local_is_mmio(const low_parse_result_t *pr, const ck_mm_bind_t *b, proven_size_t nb,
                             proven_u8str_view_t local) {
    for (proven_size_t i = 0; i < nb; i++)
        if (proven_u8str_view_eq(b[i].name, local))
            return ck_is_mmio_struct(pr, b[i].ty);
    return false;
}
static bool ck_field_mmio_walk(const low_parse_result_t *pr, const low_cst_t *nd,
                               const ck_mm_bind_t *b, proven_size_t nb) {
    if (!nd) return false;
    // canonical: (field <local> <reg>) — `set (field …)` 의 안쪽도 이 형태다
    if (nd->kind == LOW_CST_FORM && nd->nkids == 3 && ck_atom(nd->kids[0]) &&
        veq(nd->kids[0]->tok.lex, "field") && ck_atom(nd->kids[1]) &&
        ck_local_is_mmio(pr, b, nb, nd->kids[1]->tok.lex)) return true;
    // 붙임점 원자: <local>.<reg> (읽기 `g.idr` · `set g.idr …` 양쪽)
    if (nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_IDENT) {
        proven_u8str_view_t v = nd->tok.lex;
        proven_size_t dot = 0;
        for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') { dot = i; break; }
        if (dot && dot + 1 < v.size) {
            proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
            if (ck_local_is_mmio(pr, b, nb, head)) return true;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_field_mmio_walk(pr, nd->kids[i], b, nb)) return true;
    return false;
}
bool ck_field_touches_mmio(const low_parse_result_t *pr, const low_cst_t *f) {
    ck_mm_bind_t b[64]; proven_size_t nb = 0;
    ck_mm_collect_binds(f, b, &nb, 64);
    return ck_field_mmio_walk(pr, f, b, nb);
}
// ★★★★ **예약된 정적 블록도 권한이다** (RFC-0039 §9-2 갈래①, 2026-08-02).
//   `storage reserved .` 는 *"내 저장소는 링커가 준다"* 이고, 그것을 아무나 열 수 있으면 그 순간
//   **전역 변수**다 — 아무도 건네주지 않은 권한이고, 이 언어가 유일하게 안 가진 것이다.
//   ⇒ 여는 데 권한이 필요하다: **ISR 이거나**(`vector N .` — 하드웨어가 불렀다는 사실이 곧
//     권한, D5-b 의 논증 그대로) **`cap machine` 을 건네받았거나**.
//   ★ 새 cap 낱말 0 — 정적 저장소는 기계의 자원이고 `wfi` 를 부를 권한과 같은 종류다.
//   ☞ 좁게 잡는다: `reserve` 타입 이름이 `view` 뒤에 나오기만 해도 권한을 요구한다.
//     `view T <바이트>` 는 권한이 필요 없지만, 둘을 여기서 가르려면 CST 에서 "피연산자가
//     없다" 를 재야 하고 그건 하강이 하는 일이다. **넓게 요구하고 좁게 푸는** 편이 안전하다.
static bool ck_is_reserve_struct(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_STRUCT) continue;
        if (!ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, name)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 1 && ck_atom(fl->kids[0])
                && fl->nkids >= 2 && veq(fl->kids[0]->tok.lex, "storage")
                && ck_atom(fl->kids[1]) && veq(fl->kids[1]->tok.lex, "reserved")) return true;
        }
        return false;
    }
    return false;
}
// ☞ 괄호 없는 전위 표기라 `be view qq .` 의 `view` 와 `qq` 는 **중첩 폼이 아니라 평평한
//   형제 원자 쌍**이다(처음에 중첩으로 찾다가 아무것도 못 잡았다 — 골든이 그것을 잡았다).
static bool ck_opens_reserve(const low_parse_result_t *pr, const low_cst_t *nd) {
    if (!nd) return false;
    for (proven_size_t i = 0; i + 1 < nd->nkids; i++)
        if (ck_atom(nd->kids[i]) && veq(nd->kids[i]->tok.lex, "view")
            && ck_atom(nd->kids[i + 1])
            && ck_is_reserve_struct(pr, nd->kids[i + 1]->tok.lex)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_opens_reserve(pr, nd->kids[i])) return true;
    return false;
}
void ck_reserve(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        if (!ck_opens_reserve(pr, f)) continue;
        low_op_header_t h = low_op_header(f);
        bool ok = false;
        for (proven_size_t q = 0; q < h.np && !ok; q++)
            for (proven_size_t z = h.p[q].ts; z < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "machine")) { ok = true; break; }
        for (proven_size_t j = 2; j + 1 < f->nkids && !ok; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "vector")) ok = true;
        // ★★★★ **예약 블록을 만지면 `state` 다** (RFC-0029 · RFC-0039 §9-7, 2026-08-03 소유자 결정).
        //   `state` 의 정의가 이미 정확히 이것이다: *"모듈 가변 전역 접근을 표시하는 13번째
        //   atom — 전역 상태가 escape·은닉·레이스를 일으키지 않음을 effect 로 가시화한다"*.
        //   예약 블록은 **링커가 잡아 주는, 프로그램 수명 내내 사는, 권한이 있어야 열리는
        //   모듈 가변 전역**이다. 권한을 뺀 나머지는 전역 변수가 맞다.
        //   ☞ 그전까지 큐 조작 op 들이 `effects none` 이었다 — 순수하다는 뜻이고, **거짓말**이다
        //     (effect 는 계약이고 지키지 않는 계약은 정직하지 않다, RFC-0007).
        //   ★ 그래서 `fn`(순수)은 예약 블록을 못 만진다. 그게 맞다: ISR 이 바꾸는 값을 읽는
        //     것은 순수가 아니다.
        bool has_state = false;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "state")) has_state = true;
        if (!has_state)
            emit(out, "E-RESERVE-NOEFFECT",
                 "this op opens a `storage reserved .` block but does not declare `effects state`. "
                 "That block is MODULE-LEVEL MUTABLE GLOBAL storage — the linker hands it out and it "
                 "lives for the whole program — and `state` is exactly the atom that makes touching "
                 "such storage visible (RFC-0029). Declaring `none` here says the op is pure while it "
                 "mutates a global an interrupt also writes; an effect you perform but never declare "
                 "is the mirror of one you declare but never do, and both make the clause a lie "
                 "(RFC-0007). A `fn` therefore cannot touch one, which is correct: reading a value an "
                 "ISR changes underneath you is not a pure calculation",
                 f->kids[1]->tok.line);
        if (!ok)
            emit(out, "E-RESERVE-NOCAP",
                 "this op opens a `storage reserved .` block — storage the LINKER hands the type — but it was "
                 "handed no authority. Either be an INTERRUPT HANDLER (`vector N .` IS the grant: the "
                 "hardware called you, RFC-0042 D5-b) or receive `cap machine`. Static storage anyone "
                 "may open is a global variable, and a global variable is authority NOBODY HANDED "
                 "YOU — the one thing this language does not have (RFC-0039 §9-2)",
                 f->kids[1]->tok.line);
    }
}
// ★★★★ **volatile 은 장치의 것만이 아니다** (RFC-0039 §9-6, 2026-08-03).
//   `read_volatile`/`write_volatile` 은 *"이 메모리는 내 밑에서 바뀐다 — 접기지 말라"* 는 말이고,
//   그 사실은 **장치 레지스터에만** 있는 게 아니다: ISR 이 게시하는 잡 큐가 정확히 그렇다.
//   그런데 이 게이트는 op 이 volatile 을 **쓰기만 하면** `cap mmio` 를 요구했다 — 그래서
//   T1 리액터의 폴링 루프가 **평범한 메모리를 volatile 로 읽을 길이 없었다**(RFC-0039 §9-4).
//   ⇒ **대상을 본다.** 모든 volatile 접근이 *알려진 비-mmio 지역*을 향하면 이 게이트는 비켜선다.
//     ☞ 모르면 **요구한다**(대상을 못 읽는 형태는 보수적으로 장치로 본다) — 넓게 요구하고
//       좁게 푸는 편이 안전하다.
static bool ck_vol_walk(const low_parse_result_t *pr, const low_cst_t *nd,
                        const ck_mm_bind_t *b, proven_size_t nb) {
    if (!nd) return false;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (!ck_atom(k)) continue;
        if (!veq(k->tok.lex, "read_volatile") && !veq(k->tok.lex, "write_volatile")) continue;
        if (i + 1 >= nd->nkids || !ck_atom(nd->kids[i + 1])) return true;   // 대상을 못 읽는다
        proven_u8str_view_t tgt = nd->kids[i + 1]->tok.lex;
        bool known = false;
        for (proven_size_t z = 0; z < nb; z++)
            if (proven_u8str_view_eq(b[z].name, tgt)) { known = true; break; }
        if (!known) return true;                       // 지역이 아니면 보수적으로
        if (ck_local_is_mmio(pr, b, nb, tgt)) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_vol_walk(pr, nd->kids[i], b, nb)) return true;
    return false;
}
bool ck_volatile_is_device(const low_parse_result_t *pr, const low_cst_t *f) {
    ck_mm_bind_t b[64]; proven_size_t nb = 0;
    ck_mm_collect_binds(f, b, &nb, 64);
    ck_mm_collect_params(f, b, &nb, 64);
    return ck_vol_walk(pr, f, b, nb);
}
// ★★★★★ **예약 블록을 만지는 것은 `state` 다** (2026-09-06 — 요구와 경고가 서로를 부정하던
//   **네 번째** 자리).
//
//   `E-RESERVE-NOEFFECT` 는 예약 블록(`storage reserved .`)을 여는 op 에 **`effects state` 를
//   요구한다** — 그 메시지가 이유까지 적는다: *"그 블록은 모듈 수준 가변 전역이고, `state` 가
//   바로 그것을 만지는 일을 보이게 하는 원자다(RFC-0029)"*. 그런데 효과를 **세는** 쪽은
//   그 사실을 안 셌다 ⇒ 요구대로 선언한 op 이 곧바로 *"선언했는데 안 한다"* 로 경고됐다
//   (`prog/reactor.low` 의 큐 조작 셋: `post`·`pending`·`take`).
//   ⇒ mmio 와 **같은 모양**으로 센다: 대상의 타입이 예약 블록이면 그 접근은 모듈 상태다.
//     요구하는 쪽과 세는 쪽이 **같은 판정**을 쓴다.
//   ☞ *한 사실을 두 곳이 다르게 판정하면 둘 중 하나는 반드시 거짓말이 된다* — 이 파일이
//     mmio 자리에 적어 둔 그 문장을 여기서 한 번 더 쓴다.
static bool ck_local_is_reserved(const low_parse_result_t *pr, const ck_mm_bind_t *b,
                                 proven_size_t nb, proven_u8str_view_t local) {
    for (proven_size_t i = 0; i < nb; i++)
        if (proven_u8str_view_eq(b[i].name, local))
            return ck_is_reserve_struct(pr, b[i].ty);
    return false;
}
static bool ck_res_walk(const low_parse_result_t *pr, const low_cst_t *nd,
                        const ck_mm_bind_t *b, proven_size_t nb) {
    if (!nd) return false;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (!ck_atom(k)) continue;
        if (!veq(k->tok.lex, "read_volatile") && !veq(k->tok.lex, "write_volatile")) continue;
        if (i + 1 < nd->nkids && ck_atom(nd->kids[i + 1]) &&
            ck_local_is_reserved(pr, b, nb, nd->kids[i + 1]->tok.lex)) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_res_walk(pr, nd->kids[i], b, nb)) return true;
    return false;
}
bool ck_touches_reserved(const low_parse_result_t *pr, const low_cst_t *f) {
    ck_mm_bind_t b[64]; proven_size_t nb = 0;
    ck_mm_collect_binds(f, b, &nb, 64);
    ck_mm_collect_params(f, b, &nb, 64);
    return ck_res_walk(pr, f, b, nb);
}
void ck_mmio(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        // ★ read_volatile/write_volatile 뿐 아니라, mmio 뷰를 `field`/`set`/붙임점으로 만지는
        //   것도 MMIO 접근이다 — cap·effect 게이트는 그 전부에 걸린다(RFC-0042 D2/D7).
        if (!ck_volatile_is_device(pr, f) && !ck_field_touches_mmio(pr, f)) continue;
        low_op_header_t h = low_op_header(f);
        bool has_cap = false, has_dev = false;
        for (proven_size_t q = 0; q < h.np; q++)
            for (proven_size_t z = h.p[q].ts; z < h.p[q].te; z++)
                if (ck_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "mmio")) has_cap = true;
        // ★★★ **`vector N .` 이 곧 권한이다** (RFC-0042 D5-b · 2026-08-01).
        //
        //   실측으로 드러난 막다른 길: ISR 은 **인자를 받을 수 없다**(E-ISR-PARAMS — 하드웨어는
        //   인자를 안 넘긴다). 그러면 `cap mmio` 를 **영원히 들 수 없다.** 그런데 ISR 이
        //   존재하는 이유가 바로 디바이스다 ⇒ **존재 이유가 표현 불가능**했다.
        //   (RFC-0042 의 예제 ISR 이 `return 0` 뿐이었던 것이 그 증거다.)
        //
        //   답: **하드웨어가 불렀다는 사실이 그 권한이다.** 이것은 예외가 아니라 이 저장소가
        //   이미 쓰는 논증이다 — `export extern`(씨가 우리를 부른다)도 **문 앞에서 계약을
        //   검사하고 문 안을 우리 것으로 삼는다**(RFC-0055 D6). ISR 은 하드웨어의 콜백이고,
        //   그 권위는 **벡터 테이블에 실렸다는 사실**에서 온다.
        //
        //   ★ 그리고 이 권한은 **샐 수 없다**: ISR 은 프로그램이 부를 수 없고(E-ISR-CALLED)
        //     인자가 없으므로 남에게 건넬 것도 없다. 권한이 그 함수 안에 갇힌다.
        for (proven_size_t j = 2; j + 1 < f->nkids; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "vector")) has_cap = true;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "device")) has_dev = true;
        if (!has_cap)
            emit(out, "E-MMIO-NOCAP",
                 "this op touches DEVICE REGISTERS (`read_volatile`/`write_volatile`) but receives "
                 "no `cap mmio`. Hardware access is a RIGHT you are HANDED, not an ambient power "
                 "(RFC-0042 D2) — exactly like allocation (RFC-0043 D1). (An INTERRUPT HANDLER is "
                 "the one exception and it is not ambient either: `vector N .` IS the grant, "
                 "because the hardware called you — RFC-0042 D5-b)",
                 f->kids[1]->tok.line);
        if (!has_dev)
            emit(out, "E-MMIO-NOEFFECT",
                 "this op touches device registers but does not declare `effects device`. A volatile "
                 "access is a SIDE EFFECT — each one happens exactly once, in the order written, and "
                 "the caller must be able to SEE that in the signature",
                 f->kids[1]->tok.line);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **ISR — 하드웨어가 부르는 진입** (RFC-0042 D5)
//
//   `vector <n> .` 절이 op 을 **인터럽트 핸들러**로 만든다. 새 키워드 **0개** —
//   절 낱말은 키워드가 아니다.
//
//   ISR 은 **보통 op 이 아니다**:
//     · **하드웨어가 부른다** ⇒ Lowent 코드가 부르면 안 된다 (E-ISR-CALLED)
//     · **인자가 없다** (하드웨어 컨텍스트) · **반환이 없다** (`output void`)
//     · **`device` 효과**를 선언한다 — 무엇을 만지는지 시그니처에 보인다
//     · **짧아야 한다**: 디바이스 읽고 → 큐에 게시 → 처리는 태스크에서(RFC-0039 D1c)
//       (그 "짧음" 은 아직 강제하지 않는다 — **못 한다고 말한다.**)
static void ck_isr_walk(low_check_result_t *out, const low_cst_t *nd,
                        const proven_u8str_view_t *isr, proven_size_t nisr) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE)
        for (proven_size_t i = 0; i < nisr; i++)
            if (proven_u8str_view_eq(isr[i], nd->tok.lex)) {
                emit(out, "E-ISR-CALLED",
                     "nobody calls an interrupt handler — the HARDWARE does. Calling it from Lowent "
                     "code runs it on the wrong stack, at the wrong priority, with interrupts in the "
                     "wrong state (RFC-0042 D5)",
                     nd->tok.line);
                break;
            }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_isr_walk(out, nd->kids[i], isr, nisr);
}

void ck_isr(low_check_result_t *out, const low_parse_result_t *pr) {
    proven_u8str_view_t isr[32]; proven_size_t nisr = 0;
    for (proven_size_t i = 0; i < pr->nforms && nisr < 32; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        bool has_vec = false;
        for (proven_size_t j = 2; j < f->nkids; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "vector")) has_vec = true;
        if (!has_vec) continue;
        low_op_header_t h = low_op_header(f);
        isr[nisr++] = h.name;
        if (h.np != 0)
            emit(out, "E-ISR-PARAMS",
                 "an interrupt handler takes NO parameters — the HARDWARE calls it, and hardware "
                 "does not pass arguments. Shared state goes through the priority/queue discipline "
                 "(RFC-0039 D1c), not through a parameter list",
                 f->kids[1]->tok.line);
        bool voidout = false, dev = false;
        for (proven_size_t j = h.out_s; j < h.out_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "void")) voidout = true;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "device")) dev = true;
        if (!voidout)
            emit(out, "E-ISR-OUTPUT",
                 "an interrupt handler returns NOTHING (`output void .`) — there is nobody to return "
                 "to: the hardware resumed you, and the hardware will resume what you interrupted",
                 f->kids[1]->tok.line);
        if (!dev)
            emit(out, "E-ISR-EFFECT",
                 "an interrupt handler must declare `effects device` — it exists because the device "
                 "asked for it", f->kids[1]->tok.line);
    }
    if (!nisr) return;
    // ★ 아무도 ISR 을 **부르면 안 된다** — 하드웨어가 부른다.
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        const low_cst_t *body = f->kids[f->nkids - 1];
        if (body->kind != LOW_CST_BLOCK) continue;
        ck_isr_walk(out, body, isr, nisr);
    }
}

// ★ 이 이름이 **명명 계약**인가(trait 이 아니라). 계약이면 **강제된다**(IR 이 진입 검사를 낸다) —
//   그러니 "구조적 충족은 아직" 이라는 고지를 붙이면 **거짓말**이다.
bool ck_is_contract(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        if (f->kids[0]->tok.kw != LOW_KW_CONTRACT || f->kids[1]->kind != LOW_CST_ATOM) continue;
        if (proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return true;
    }
    return false;
}
// ★ 이 나무 어딘가에서 `machine.*` 를 쓰는가 — **정본이 아직 말하지 않은** 속성만 센다.
//   ★ 2026-10-23 (RFC-0152 R1) — 정본 §5.3 (4a) · (4c) 는 주소 · 포인터의 속성(`machine.addr_bits` · `ptr_bytes` · `ptr_align` · `ptr_caps`,
//     옛 이름 `ptr_width`)과 곱셈기 폭(`machine.mul_bits`)을 «번역 시점에 묻는다» 고 적는다. 정본이 보증하는 것을 «보증하지 않는다» 고
//     말하면 그것도 틀린 말이다 — 그리고 큰 수 모듈 `bigint` 를 쓰는 모든 프로그램이 그 말을 듣게 된다. 나머지(`cache_line` …)는 그대로 센다.
static bool ck_machine_sanctioned(proven_u8str_view_t v) {
    static const char *const ok[] = { "machine.addr_bits", "machine.ptr_width", "machine.ptr_bytes", "machine.ptr_align",
                                      "machine.ptr_caps", "machine.mul_bits", "machine.limb_bits" };
    for (proven_size_t i = 0; i < sizeof ok / sizeof *ok; i++) if (veq(v, ok[i])) return true;
    return false;
}
bool ck_uses_machine(const low_cst_t *nd) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) {
        proven_u8str_view_t v = nd->tok.lex;
        return v.size >= 8 && memcmp(v.ptr, "machine.", 8) == 0 && !ck_machine_sanctioned(v);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_uses_machine(nd->kids[i])) return true;
    return false;
}

// ★★★ RFC-0058 (채택) — **release 와 completion 을 가른다.**
//
