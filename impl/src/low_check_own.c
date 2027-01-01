// low_check_own.c — ownership, move, borrow, region, node, immutability, RO, excl-args, view-inval checks (see low_check_priv.h).
#include "low_check_priv.h"

//   SPEC-004 §4.8 은 이렇게 적어 뒀다:
//     "owned 값 = **affine 단일소유**(정확히 1회 drop 책임) · 이동(move) = 책임 이전 ·
//      **use-after-move = 컴파일 에러**"
//   그런데 **아무것도 강제되지 않았다.** 누수도, 중복 소비도, 이동 후 사용도 **전부 통과했다.**
//   그리고 `drop` 은 **어휘에도 없어서** "E-IR-UNDEF: 없는 이름" 이라 했다 — 명세에 있는 낱말인데.
//   ⇒ 교훈 1(믿는 코드 + 강제하지 않는 코드) + 교훈 5(오진). 둘 다다.
//
//   ★ 그리고 **가르는 선**(RFC-0058 의 결정):
//     · **release** = 자동 `drop`. **실패하지 않고 대기하지 않는** 최후의 회수.
//       그래서 스코프 끝에서 **조용히** 일어나도 된다 — 실패할 게 없으니까.
//     · **completion** = flush · commit · close handshake. **실패하거나 대기할 수 있다.**
//       ⇒ **명시적이어야 한다.** 암묵적 drop 에 실으면 **그 실패를 아무도 받지 못한다.**
//       이 언어에서 completion 은 **그냥 op 호출**이다(`owned` 를 값으로 받고 `result` 를 낸다) —
//       **새 어휘가 필요 없다.** 어휘는 작고 직교적이어야 한다(P1).
//
//   여기서 강제하는 것: `owned` 지역은 **정확히 한 번** 소비된다.
//     소비 = `drop x .`(release) 또는 **값으로 넘김**(transfer / completion).
typedef struct { proven_u8str_view_t name; int consumed; proven_u32 line; } own_t;

static bool ck_is_owned_decl(const low_cst_t *f) {
    // `var h be owned T …` / `let h be owned T …`
    if (f->kind != LOW_CST_FORM || f->nkids < 3 || f->kids[0]->kind != LOW_CST_ATOM) return false;
    low_kw_t kw = f->kids[0]->tok.kw;
    if (kw != LOW_KW_VAR && kw != LOW_KW_LET) return false;
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM) break;
        if (f->kids[i]->tok.kw == LOW_KW_BE) break;
        if (veq(f->kids[i]->tok.lex, "owned")) return true;
    }
    return false;
}

// ★★ affine 의 규칙은 단순하다: **`owned` 의 모든 사용은 이동이다.**
//   읽기만 하고 싶으면 **빌린다**(`ref h` / `mut_ref h`) — 그것이 빌림이 존재하는 이유다.
//   ⇒ 이름이 나타난 **횟수**를 센다. 0 = 누수 · 1 = 옳다 · 2 이상 = 이동 후 사용.
//
//   ★ 처음엔 "호출의 인자로 넘어가는가" 를 보려 했다 — **호출이 form 의 머리에 안 온다.**
//     이 문법은 호출을 괄호로 싸지 않는다(`return g h .` 의 머리는 `return`).
//     **효과 전파에서 이미 겪은 함정이다.** 같은 자리에서 두 번 넘어질 뻔했다.
// ★★ **소비가 무엇인지 정확히 말해야 한다.**
//   처음 쓴 규칙은 "owned 의 모든 언급은 이동" 이었다. 너무 거칠었다:
//   `if eq h 0 .` 는 **읽기**다. 그걸 이동으로 세면 멀쩡한 프로그램을 오진한다(교훈 5).
//
//   소비(consumption)는 셋 중 하나다 — 책임이 **떠나는** 자리:
//     (1) `drop h .`                    → 해제(release)
//     (2) 선언된 op 에 인자로 넘김       → 이전(transfer) · 완결(completion)
//     (3) `return` 에 실림               → 부르는 쪽으로 넘어간다
//   그 외의 언급(비교·조건·`deref`)은 **읽기**이고, `ref h` 는 **빌림**이다 — 둘 다 이동이 아니다.
//
//   ★ 이 분석은 **경로에 둔감하다**(path-insensitive): `if c do drop h . end` 는 소비로 센다.
//     그래서 누수를 **놓칠** 수는 있어도 멀쩡한 코드를 누수라 부르진 않는다.
//     이 한계를 여기 적어 둔다 — **도구는 자기가 확인한 것만 주장한다**(교훈 3).
// ★★★ **필드 장소** `(field <base> <fld>)` 인가 (RFC-0044 §9.1 — 정적으로 이름 붙는 아핀 필드).
//   소유 흐름은 여태 **원자 이름**만 봤다. 필드 단위 부분 이동을 보려면 이 **폼**을 하나의
//   장소로 인식해야 한다. 저자·정규화 괄호는 벗긴다.
static bool ck_is_fieldplace(const low_cst_t *k, proven_u8str_view_t name, proven_u8str_view_t fld) {
    if (!k || !fld.size) return false;
    while (k->kind == LOW_CST_GROUP && k->nkids == 1) k = k->kids[0];
    return k->kind == LOW_CST_FORM && k->nkids >= 3 &&
           k->kids[0]->kind == LOW_CST_ATOM && veq(k->kids[0]->tok.lex, "field") &&
           k->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(k->kids[1]->tok.lex, name) &&
           k->kids[2]->kind == LOW_CST_ATOM && proven_u8str_view_eq(k->kids[2]->tok.lex, fld);
}
static const low_cst_t *g_own_at;    // ★ RFC-0187 M5 — 마지막으로 잰 «첫 언급» 의 노드(칸 · 파일)
static proven_u32 g_own_mline;       //   그 이름을 옮겨 간 문장의 언급 줄(모르면 0)
static void ck_own_mentions(const low_cst_t *nd, proven_u8str_view_t name, proven_u8str_view_t fld,
                            proven_size_t *n, proven_u32 *line) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (fld.size && ck_is_fieldplace(nd, name, fld)) { if (!*n) { *line = nd->kids[0]->tok.line; g_own_at = nd->kids[0]; } (*n)++; return; }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (fld.size) {   // ★ 필드 모드 — 기반 이름이 아니라 **그 필드 장소**만 센다
            if (ck_is_fieldplace(k, name, fld)) { if (!*n) { *line = k->kids[0]->tok.line; g_own_at = k->kids[0]; } (*n)++; }
            else if (k->kind != LOW_CST_ATOM) ck_own_mentions(k, name, fld, n, line);
            continue;
        }
        if (k->kind != LOW_CST_ATOM) { ck_own_mentions(k, name, fld, n, line); continue; }
        // `ref h` / `mut_ref h` — 빌림. 이 문법은 괄호를 안 쓴다: `ref` 와 `h` 는 **형제**다.
        if (veq(k->tok.lex, "ref") || veq(k->tok.lex, "mut_ref")) { i++; continue; }
        if (proven_u8str_view_eq(k->tok.lex, name)) { if (!*n) { *line = k->tok.line; g_own_at = k; } (*n)++; }
    }
}

// ★★ RFC-0150 §6.0.6 — **마디 모드**: 스스로를 품는 마디(`option (owned <나>)` 칸을 가진 구조체)를 볼 때만 켠다. 그때는
//   `some x` · `some_value x` 가 옮김이고, `field x k` · 스칼라를 내는 머리(`is_some x`) 아래의 언급은 읽기다.
static bool g_own_node;
static proven_u8str_view_t g_own_ty;   // W-20261115-1055 — 지금 흐름을 보는 이름의 타입(덮어쓰기의 완결 검사)
bool ck_scalar_head(proven_u8str_view_t w);
static bool ck_own_consumes(const low_cst_t *nd, proven_u8str_view_t name, proven_u8str_view_t fld,
                            const low_opinfo_t *tab, proven_size_t nt, bool in_return) {
    if (!nd || nd->kind == LOW_CST_ATOM) return false;
    bool ret = in_return;
    // 마디 모드: 구조체 값 `lit node do … left a. … end` 의 칸에 쓰인 것은 그 값으로 옮겨 간다
    if (g_own_node && !fld.size && nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "lit")) {
        proven_size_t m = 0; proven_u32 l = 0;
        ck_own_mentions(nd, name, fld, &m, &l);
        if (m) return true;
    }
    if (nd->nkids && nd->kids[0]->kind == LOW_CST_ATOM) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        // (4) ★ **다른 이름에 묶는 것도 이동이다** — `var x be T h .` / `set x h .`
        //     가장 흔한 이동 형태인데 첫 판본이 놓쳤다. `check-live` 게이트가 잡았다:
        //     owned 를 두 번 묶는 프로그램이 owned 아닌 판과 **출력이 똑같았다** —
        //     즉 `owned` 가 그 자리에서 **아무것도 바꾸지 않고 있었다.**
        //     ★ 단, RHS 가 **h 그 자체**일 때만이다. `be expr h + 1 .` 은 값을 **읽는** 것이지
        //       자원을 옮기는 게 아니다 — 거기까지 이동이라 부르면 멀쩡한 코드를 오진한다(교훈 5).
        if (kw == LOW_KW_VAR || kw == LOW_KW_LET || kw == LOW_KW_SET) {
            proven_size_t be = nd->nkids;
            for (proven_size_t i = 1; i < nd->nkids; i++)
                if (nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_BE)
                    { be = i; break; }
            proven_size_t vs = (be < nd->nkids) ? be + 1 : 2;      // `set x h .` 는 be 가 없다
            if (vs + 1 == nd->nkids) {
                if (fld.size) { if (ck_is_fieldplace(nd->kids[vs], name, fld)) return true; }
                else if (nd->kids[vs]->kind == LOW_CST_ATOM &&
                         proven_u8str_view_eq(nd->kids[vs]->tok.lex, name)) return true;
            }
        }
        // (5) ★★ **`send` 는 소유를 이전한다** — RFC-0005 §6.9 B1–B3 이 **의미론은 이미 정했다**
        //     ("send = 배타적 move, 송신측 무효화"). 그런데 그걸 **쓸 문법이 없었다.**
        //     이제 메시지가 인자를 싣는다(DECISION-0011) ⇒ 그 인자는 **떠난다.**
        //     ★ 이것이 LowentDRF.v 가 증명한 격리(소유 이전이 **메시지로만** 일어난다)를
        //       도구가 실제로 주는 유일한 길이다. **증명해 놓고 강제하지 않으면 그것도 거짓말이다.**
        //     ★ `send` 는 form 의 **머리에 오지 않는다** — `var r be u64 send take h to x .` 에서
        //       머리는 `var` 다. 이 문법은 호출을 괄호로 싸지 않는다: `send`·`take` 는 **형제**다.
        //       **호출 전파·효과 전파·소유 이동에서 이미 세 번 넘어진 그 함정이다.** 형제를 훑는다.
        {
            bool sends = false;
            for (proven_size_t i = 0; i < nd->nkids; i++)
                if (nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_SEND)
                    sends = true;
            if (sends) {
                proven_size_t m = 0; proven_u32 l = 0;
                ck_own_mentions(nd, name, fld, &m, &l);
                if (m) return true;
            }
        }
        if (kw == LOW_KW_DROP || kw == LOW_KW_RETURN) {
            proven_size_t m = 0; proven_u32 l = 0;
            for (proven_size_t i = 1; i < nd->nkids; i++) ck_own_mentions(nd, name, fld, &m, &l);
            (void)l;
            if (kw == LOW_KW_DROP) { m = 0; ck_own_mentions(nd, name, fld, &m, &l); if (m) return true; }
            ret = true;                                  // `return` 안의 언급은 넘겨주는 것이다
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        bool isplace = fld.size && ck_is_fieldplace(k, name, fld);
        if (!isplace && k->kind != LOW_CST_ATOM) { if (ck_own_consumes(k, name, fld, tab, nt, ret)) return true; continue; }
        if (!isplace) {
            if (veq(k->tok.lex, "ref") || veq(k->tok.lex, "mut_ref")) { i++; continue; }
            if (fld.size || !proven_u8str_view_eq(k->tok.lex, name)) continue;
        }
        if (g_own_node && i > 0 && ck_atom(nd->kids[i - 1])) {
            proven_u8str_view_t pw = nd->kids[i - 1]->tok.lex;
            if (veq(pw, "some") || veq(pw, "some_value")) return true;            // 감싸기 · 꺼내기 = 옮김
            if ((!isplace && veq(pw, "field")) || ck_scalar_head(pw)) continue;    // 칸 읽기 · 스칼라 답(`is_some field t. left .`) = 읽기
        }
        if (ret) return true;                            // (3) return 에 실렸다
        // (2) 선언된 op 의 **인자 자리**인가? 호출은 괄호로 싸지 않는다 —
        //     그래서 "왼쪽 어딘가에 있는 op 이름" 을 찾는다.
        for (proven_size_t j = i; j-- > 0; ) {
            if (nd->kids[j]->kind != LOW_CST_ATOM) break;
            if (ck_is_op(tab, nt, nd->kids[j]->tok.lex)) {
                // ★ 그 op 의 **몇 번째 인자**인지 세어(op 이름 바로 뒤부터) 파라미터 타입을 본다.
                if (ck_param_moves(tab, nt, nd->kids[j], i - j - 1)) return true;
                break;                              // 복사다 — 이 언급은 이동이 아니다
            }
        }
    }
    return false;
}

// ★ W-20261227-1943 — **한 문장 안에서 옮긴 뒤에 다시 나오는 자리.** 위의 판정은 «이 문장이 옮기는가» 만 묻는다. 그래서
//   `two w. w. .` 가 지났다 — 한 값을 두 곳이 끝낸다. 피연산자는 적힌 차례로 셈해지므로 왼쪽부터 훑어, 인자로 옮긴 뒤의 첫 언급을
//   돌려준다. `fin add field w. a . 1 . w. .` 처럼 읽고 나서 옮기는 글은 해당이 없다. 블록과 실패 절은 흐름 분석이 따로 본다.
static const low_cst_t *ck_own_after_move(const low_cst_t *nd, proven_u8str_view_t name, proven_u8str_view_t fld,
                                          const low_opinfo_t *tab, proven_size_t nt, bool *moved) {
    if (!nd || nd->kind == LOW_CST_ATOM || nd->kind == LOW_CST_BLOCK) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_ELSE) return NULL;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        bool here = fld.size ? ck_is_fieldplace(k, name, fld)
                             : k->kind == LOW_CST_ATOM && proven_u8str_view_eq(k->tok.lex, name);
        if (!here) {
            const low_cst_t *r = ck_own_after_move(k, name, fld, tab, nt, moved);
            if (r) return r;
            continue;
        }
        if (*moved) return fld.size ? nd : k;
        for (proven_size_t j = i; j-- > 0; ) {
            if (nd->kids[j]->kind != LOW_CST_ATOM) break;
            if (ck_is_op(tab, nt, nd->kids[j]->tok.lex)) {
                if (ck_param_moves(tab, nt, nd->kids[j], i - j - 1)) *moved = true;
                break;
            }
        }
    }
    return NULL;
}

// ★★★ **provenance 는 전파되지만 *추출* 은 안 된다** (SPEC-004 §4.5: *"provenance 는 자동
//   전파 — subslice·ref 가 상속"*). region 슬라이스에서 **바이트 하나를 읽어** 나가는 것은
//   안전하다(스칼라 복사다). 새면 안 되는 것은 **자리를 가리키는 값** 자체다.
//   ★ 첫 판이 이 구별을 안 해서 `set t (narrow u64 (index b 0))` 를 거짓 거절했다 —
//     그러면 region 을 **쓸 수가 없다**(할당해 놓고 읽어 나올 수 없으니).
//   ⇒ 스칼라를 내는 머리 아래로는 provenance 가 **끊긴다**. 그 밖의 머리는 **보수적으로 잇는다**
//     (모르는 것은 잇는 쪽이 안전하다 — 놓치면 use-after-free 이고, 과하면 거절일 뿐이다).
bool ck_scalar_head(proven_u8str_view_t w) {
    static const char *S[] = { "idx","len","bitset_count","stack_count","is_some","is_none","is_ok","is_error",
                               "eq","ne","lt","le","gt","ge","add","sub","mul","div","mod",
                               "narrow","cast","bit_cast","and","or","not","neg" };
    for (proven_size_t i = 0; i < sizeof S / sizeof S[0]; i++) if (veq(w, S[i])) return true;
    return false;
}

// ★★★ **`borrow` — 빌린 것의 수명을 스코프로 못 박는다** (2026-07-19, 사용자 결정).
//
//   `lib/pool.low` 의 세대 검사는 **문에서 한 번** 돈다(`bytes`). 그 문을 지나면 나오는 것은
//   **평범한 슬라이스**이고, 그래서 기존 op 이 하나도 안 늘어난다 — 그것이 이 설계의 값이다.
//   ★★ 그런데 그 슬라이스를 **든 채** 블록을 해제하면 아무도 안 잡는다: 해제된 자리는 곧
//     남에게 다시 나가므로 **조용한 데이터 오염**이다. 이 프로젝트가 반복해서
//     *"조용히 틀린 답이 거절보다 나쁘다"* 고 적어 온 바로 그 범주다(fmt 의 전량-아니면-무,
//     read_file 이 자르는 대신 none 을 내는 것 — 전부 같은 문장에서 나왔다).
//   ⇒ 그래서 이것은 *"감수할 9%"* 가 아니라 **닫아야 할 자리**였다. 닫는 법이 이것이다.
//
//   규칙 둘. **둘 다 언어가 라이브러리를 모르는 채로** 성립한다:
//     ① 빌린 이름은 **블록 밖으로 못 나간다**(E-BORROW-ESCAPE) — region 과 같은 기계.
//     ② 식이 `send <P> …` 였다면 블록 안에서 **P 에게 다시 보낼 수 없다**(E-BORROW-EXCL).
//        빌려준 자에게 말을 걸면 빌린 것이 무효가 될 수 있으므로 — 이것이 곧
//        **readers-XOR-writer 를 actor 로 옮긴 것**이다.
//   ☞ ②는 **과엄격이다**(P 에게 읽기만 묻는 것도 막는다). 그런데 과엄격은 안전하고 구멍은
//     안전하지 않다 — 이 세션에서 이미 두 번 같은 저울을 썼다.
// ★★★★ **밖 이름에 대입해도 나가는 것이다** (결함 `borrow-escape-by-assignment`, 2026-09-21).
//   전엔 ①이 `return`/`give` 만 봤다. `set keep v .` · `set keep (subslice v 0 4) .` 는 빌림을 블록
//   밖 이름에 담는데 통과했다. region 의 같은 검사(E-REGION-ESCAPE)가 이미 하던 것을 옮긴다:
//     · 블록 안에서 **선언된** 이름은 안쪽이다(거기 담는 것은 나가는 게 아니다)
//     · 빌린 이름에서 나온 값을 받은 안쪽 이름도 **빌림을 든다**(오염이 번진다)
//     · 스칼라를 내는 식(`len`·`index`·`narrow` …)은 자리를 안 들고 나간다
static bool ck_name_in(const proven_u8str_view_t *v, proven_size_t n, proven_u8str_view_t w);
static bool ck_carries_taint(const low_cst_t *nd, const proven_u8str_view_t *t, proven_size_t nt);
bool ck_type_word_scalar(proven_u8str_view_t w);
#define CK_BW_NAMES 64
typedef struct { proven_u8str_view_t inner[CK_BW_NAMES]; proven_size_t ninner;
                 proven_u8str_view_t taint[CK_BW_NAMES + 1]; proven_size_t ntaint; } ck_bwctx_t;   // 오염 ⊆ 안쪽 이름 ∪ {빌린 이름}
static void ck_borrow_walk_in(low_check_result_t *out, const low_cst_t *nd,
                              proven_u8str_view_t nm, proven_u8str_view_t lender,
                              bool have_lender, bool inside, ck_bwctx_t *bc);
void ck_borrow_walk(low_check_result_t *out, const low_cst_t *nd,
                           proven_u8str_view_t nm, proven_u8str_view_t lender,
                           bool have_lender, bool inside) {
    ck_bwctx_t bc = { .ninner = 0, .ntaint = 0 };
    ck_borrow_walk_in(out, nd, nm, lender, have_lender, inside, &bc);
}
static void ck_borrow_walk_in(low_check_result_t *out, const low_cst_t *nd,
                              proven_u8str_view_t nm, proven_u8str_view_t lender,
                              bool have_lender, bool inside, ck_bwctx_t *bc) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    bool is_borrow = (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
                      veq(nd->kids[0]->tok.lex, "borrow") && ck_atom(nd->kids[1]));
    if (is_borrow) {
        const low_cst_t *blk = NULL;
        for (proven_size_t i = 0; i < nd->nkids; i++)
            if (nd->kids[i]->kind == LOW_CST_BLOCK) blk = nd->kids[i];
        if (!blk) {
            const low_cst_t *last = nd->kids[nd->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids &&
                last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK)
                blk = last->kids[last->nkids - 1];
        }
        if (blk) {
            // 빌려준 자를 찾는다: `be` 뒤의 식이 `send <P> …` 면 P 가 그 자다.
            proven_u8str_view_t lend = { 0 }; bool has = false;
            for (proven_size_t i = 2; i + 1 < nd->nkids; i++) {
                const low_cst_t *v = nd->kids[i];
                while (v && v->kind == LOW_CST_GROUP && v->nkids) v = v->kids[0];
                if (!v) continue;
                proven_u8str_view_t hd = { 0 };
                if (v->kind == LOW_CST_FORM && v->nkids && ck_atom(v->kids[0])) hd = v->kids[0]->tok.lex;
                else if (v->kind == LOW_CST_ATOM) hd = v->tok.lex;
                if (hd.size && veq(hd, "send")) {
                    const low_cst_t *tgt = (v->kind == LOW_CST_FORM && v->nkids > 1) ? v->kids[1]
                                         : ((i + 1 < nd->nkids) ? nd->kids[i + 1] : NULL);
                    if (tgt && ck_atom(tgt)) { lend = tgt->tok.lex; has = true; }
                }
            }
            // ★ 새 빌림 — 제 안쪽 이름과 오염을 새로 센다(빌린 이름 자신이 첫 오염이다)
            ck_bwctx_t sub = { .ninner = 0, .ntaint = 0 };
            sub.taint[sub.ntaint++] = nd->kids[1]->tok.lex;
            for (proven_size_t i = 0; i < blk->nkids; i++)
                ck_borrow_walk_in(out, blk->kids[i], nd->kids[1]->tok.lex, lend, has, true, &sub);
            return;
        }
    }
    if (inside && nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        // ⓪ 블록 안에서 선언된 이름 — 초기식이 빌림을 들면 그 이름도 빌림을 든다
        if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && ck_atom(nd->kids[1]) && bc->ninner >= CK_BW_NAMES) {
            emit(out, "E-IR-LIMIT",
                 "too many names declared inside this `borrow` block for the escape checker's table — "
                 "refused rather than checked partly. Split the block",
                 nd->kids[0]->tok.line);
            return;
        }
        if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && ck_atom(nd->kids[1])) {
            bc->inner[bc->ninner] = nd->kids[1]->tok.lex; bc->ninner += 1;
            proven_size_t be = nd->nkids;
            for (proven_size_t q = 2; q < nd->nkids; q++)
                if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
            bool scalar = (be == 3 && ck_atom(nd->kids[2]) && ck_type_word_scalar(nd->kids[2]->tok.lex));
            for (proven_size_t q = be + 1; q < nd->nkids && !scalar; q++)
                if (ck_carries_taint(nd->kids[q], bc->taint, bc->ntaint)) {
                    // ★ 오염 표는 안쪽 이름 표 + 빌린 이름 하나를 넘지 않는다(안쪽 이름만 오염된다) — 자리가 늘 있다
                    bc->taint[bc->ntaint] = nd->kids[1]->tok.lex; bc->ntaint += 1;
                    break;
                }
        }
        // ① 빌린 것이 블록 밖으로 나가나 — return · give · 밖 이름(또는 그 칸·원소)에 대입
        bool leaves = (kw == LOW_KW_RETURN || kw == LOW_KW_GIVE);
        if (kw == LOW_KW_SET) {
            const low_cst_t *tg = nd->kids[1];
            for (int hop = 0; tg && hop < 16; hop++) {           // `set (index s i) v` — 밑동 이름
                if (tg->kind == LOW_CST_GROUP) tg = tg->nkids ? tg->kids[0] : NULL;
                else if (tg->kind == LOW_CST_FORM && tg->nkids >= 2) tg = tg->kids[1];
                else break;
            }
            if (tg && ck_atom(tg)) {
                bool is_inner = ck_name_in(bc->inner, bc->ninner, tg->tok.lex) ||
                                proven_u8str_view_eq(tg->tok.lex, nm);
                leaves = !is_inner;
                if (is_inner && !ck_name_in(bc->taint, bc->ntaint, tg->tok.lex))
                    for (proven_size_t j = 2; j < nd->nkids; j++)
                        if (ck_carries_taint(nd->kids[j], bc->taint, bc->ntaint)) { bc->taint[bc->ntaint] = tg->tok.lex; bc->ntaint += 1; break; }
            }
        }
        if (leaves) {
            for (proven_size_t j = 1; j < nd->nkids; j++) {
                if (kw == LOW_KW_SET && j == 1) continue;       // 대상은 값이 아니다
                if (j > 1 && ck_atom(nd->kids[j]) && ck_atom(nd->kids[j - 1]) && ck_scalar_head(nd->kids[j - 1]->tok.lex))
                    continue;
                if (ck_carries_taint(nd->kids[j], bc->taint, bc->ntaint)) {
                    emit(out, "E-BORROW-ESCAPE",
                         "this borrow is being carried OUT of its `borrow` block. The borrow lives "
                         "for the block and not one statement longer — that is what makes it safe to "
                         "hand out a plain slice at all. Storing it in a name declared OUTSIDE the "
                         "block (or in that name's field or element) carries it out just as `return` "
                         "does. Copy what you need, or widen the block",
                         nd->kids[0]->tok.line);
                    return;
                }
            }
        }
        // ② 빌려준 자에게 다시 말을 거나
        if (have_lender && lender.size) {
            for (proven_size_t j = 0; j + 1 < nd->nkids; j++)
                if (ck_atom(nd->kids[j]) && veq(nd->kids[j]->tok.lex, "send") &&
                    ck_atom(nd->kids[j + 1]) &&
                    proven_u8str_view_eq(nd->kids[j + 1]->tok.lex, lender)) {
                    emit(out, "E-BORROW-EXCL",
                         "you are holding a borrow from this actor and sending it another message. "
                         "Anything it does could invalidate what it lent you — that is "
                         "readers-XOR-writer, moved from locals to actors. Finish with the borrow "
                         "first (close the block), then talk to it again",
                         nd->kids[j]->tok.line);
                    return;
                }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_borrow_walk_in(out, nd->kids[i], nm, lender, have_lender, inside, bc);
}

// ★★★ **region 에서 할당한 것은 그 블록을 벗어날 수 없다** (SPEC-004 §4.5 ESC · 2026-07-19).
//
//   어휘 `region` 블록은 끝에서 범프 커서를 **되돌린다**(범위 기반 일괄 free — 명세의 선택).
//   그래서 그 안에서 할당한 슬라이스가 밖으로 새면 **되돌리기가 곧 use-after-free** 다.
//   ★★ 이 검사가 없으면 이 기능은 **안전한 것(절대 free 안 함)을 위험한 것으로 바꾼다.**
//     `free` 를 안 넣은 이유가 그것이었고, 넣는 순간 값을 치러야 한다 — 이것이 그 값이다.
//
//   ★ 새는 길 둘만 본다(이 코어에서 관측 가능한 전부):
//     ① 블록 **밖**의 이름에 대입 — `set keep <region 슬라이스>` / `var keep be …`
//     ② `return` 에 실림
//   ☞ SPEC-004 는 세 지점(return · field-store · out-param write)을 말한다. field-store 는
//     region 슬라이스를 필드에 넣는 길인데 **struct 필드에 `mut slice` 를 못 넣으므로**
//     (A6 실측) 현재 도달 불가다 — 그 표면이 생기면 여기도 함께 늘어야 한다.
// ★ 이름이 이 부분트리 어딘가에 있나 — `set keep (some_value g)` 처럼 **괄호 안**에 있을 수
//   있으므로 직접 자식만 보면 놓친다(첫 판이 그렇게 놓쳤다).
// ★★★★ RFC-0112 D4·D5 (WO-0212) — 영역 검사를 **오염(taint)** 으로 다시 세운다.
//
//   전엔 «블록 안에서 선언된 이름» 이면 무엇이든 영역의 자리를 든 것으로 쳤다. 그래서
//     ① `let n be u64 5 . set keep n .` 이 **거짓 양성**이었다(스칼라는 자리를 안 든다 — 실측) 이고
//     ② `set (field h store) b .` 는 대상이 이름이 아니라 폼이라 **아예 안 봤다**(F5 — VM 55 / 네이티브 77).
//   이제 이름은 **그 값이 영역의 바이트를 들고 있을 때만** 오염된다: 타입이 스칼라가 아니고, 초기식이
//   `alloc_bytes`·`stack_new` 이거나 이미 오염된 이름을 싣는다(스칼라를 내는 머리 — `len`·`index`·… —
//   를 거치면 싣지 않는다).
//   ★ 그리고 두 규칙을 더한다:
//     · `E-ALLOC-NESTED` — 같은 뿌리의 영역이 안쪽에 열린 동안 **바깥 이름으로 깎는 것**(F4). 뿌리마다
//       커서가 하나라 안쪽 `end` 가 그 바이트를 걷는다. 영역 매개변수와 권한(`cap allocator`·`cap heap`)도
//       같은 뿌리의 블록이 열려 있으면 같은 이유로 거절한다.
//     · `E-ALLOC-OUTLIVES` — 오염된 값을 **영역 밖에서 태어난 actor** 에게 `send` 로 건네는 것(F6).
//       actor 가 그것을 저장하는지 번역 시점에 알 수 없으므로 보수적으로 막는다.
static bool ck_name_in(const proven_u8str_view_t *v, proven_size_t n, proven_u8str_view_t w) {
    for (proven_size_t i = 0; i < n; i++) if (proven_u8str_view_eq(v[i], w)) return true;
    return false;
}
// 오염된 이름을 싣는가 — 평평한 폼에서도: 스칼라 머리 **바로 뒤**의 이름은 싣지 않는다.
// ★★★★ 후속 ③ R1 (2026-09-22) — **칸마다 오염**. 부름의 결과가 구조체이고 피호출자의 요약이 칸마다 출처를 말하면,
//   오염된 칸만 적는다(`r.c` 는 영역 바이트, `r.h` 는 영역 밖 입력). `(field r h)` 는 그 칸이 오염됐을 때만 들고 나간다.
//   이름 `r` 을 통째로 쓰면 칸 하나라도 오염됐으면 오염이다(보수적).
struct ck_r1_sum_s; const low_opinfo_t *ck_r1_tab; proven_size_t ck_r1_nt;
static const low_opinfo_t *ck_find_callee(const low_opinfo_t *tab, proven_size_t nt, proven_u8str_view_t callee);
const low_opinfo_t *ck_find_callee_at(const low_opinfo_t *tab, proven_size_t nt, const low_cst_t *at);
bool ck_r1_flow_mask(const low_opinfo_t *op, unsigned long long *all);
#define CK_FT_MAX 64
static proven_u8str_view_t ck_ft_name[CK_FT_MAX], ck_ft_fld[CK_FT_MAX]; proven_size_t ck_ft_n; bool ck_ft_full;
static bool ck_ft_has_name(proven_u8str_view_t w) {
    for (proven_size_t i = 0; i < ck_ft_n; i++) if (proven_u8str_view_eq(ck_ft_name[i], w)) return true;
    return false;
}
static bool ck_ft_has(proven_u8str_view_t w, proven_u8str_view_t fl) {
    for (proven_size_t i = 0; i < ck_ft_n; i++)
        if (proven_u8str_view_eq(ck_ft_name[i], w) && proven_u8str_view_eq(ck_ft_fld[i], fl)) return true;
    return false;
}
static void ck_ft_add(proven_u8str_view_t w, proven_u8str_view_t fl) {
    if (ck_ft_has(w, fl)) return;
    if (ck_ft_n >= CK_FT_MAX) { ck_ft_full = true; return; }       // 넘침은 부른 쪽이 E-IR-LIMIT 로 말한다
    ck_ft_name[ck_ft_n] = w; ck_ft_fld[ck_ft_n] = fl; ck_ft_n += 1;
}
static bool ck_carries_taint(const low_cst_t *nd, const proven_u8str_view_t *t, proven_size_t nt) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return ck_name_in(t, nt, nd->tok.lex) || ck_ft_has_name(nd->tok.lex);
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "field") &&
        ck_atom(nd->kids[1]) && ck_atom(nd->kids[2]) && !ck_name_in(t, nt, nd->kids[1]->tok.lex) &&
        ck_ft_has_name(nd->kids[1]->tok.lex))
        return ck_ft_has(nd->kids[1]->tok.lex, nd->kids[2]->tok.lex);
    // ★ 후속 ③ R1 — 요약을 아는 op 의 부름은 **결과로 흐르는 인자만** 오염을 옮긴다(`pick_first a <영역 바이트>` 는 `a` 만).
    if (ck_r1_tab && nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE &&
        !ck_scalar_head(nd->kids[0]->tok.lex)) {
        const low_opinfo_t *op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, nd->kids[0]);
        unsigned long long all = 0;
        if (op && ck_r1_flow_mask(op, &all)) {
            for (proven_size_t q = 1; q < nd->nkids && q - 1 < 64; q++)
                if ((all >> (q - 1) & 1ull) && ck_carries_taint(nd->kids[q], t, nt)) return true;
            return false;
        }
    }
    if (nd->nkids && ck_atom(nd->kids[0]) && ck_scalar_head(nd->kids[0]->tok.lex)) return false;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        if (i > 0 && ck_atom(nd->kids[i]) && ck_atom(nd->kids[i - 1]) && ck_scalar_head(nd->kids[i - 1]->tok.lex))
            continue;
        if (ck_carries_taint(nd->kids[i], t, nt)) return true;
    }
    return false;
}
bool ck_type_word_scalar(proven_u8str_view_t w) {
    static const char *SC[] = { "u8","u16","u32","u64","u128","i8","i16","i32","i64","i128","bool","f32","f64" };
    for (proven_size_t i = 0; i < sizeof SC / sizeof SC[0]; i++) if (veq(w, SC[i])) return true;
    return false;
}
// ★ 2026-11-25 (RFC-0157 §8-1 · BTS simd_ops 를 잇다가 봄) — 나열 수명 검사가 «자리를 싣지 못하는 값» 으로 보는 타입. 전엔 낱말 하나의
//   스칼라만이었고, 그래서 `let r vec 4 u8 load xs. 0 . .` · `return r. .` 이 `E-LIT-ESCAPE` 였다 — 그런데 `vec` 은 레인을 **베껴 든 값**이다
//   (정본 §6.2.11 (1) «한 값으로 든다»). `vec <n> <스칼라>` · `mask <n>` 도 값이다. 조각 · 배열 · 구조체는 그대로 자리를 싣는다고 본다.
bool ck_lc_value_words(const low_cst_t *const *w, proven_size_t n) {
    for (proven_size_t i = 0; i < n; i++) if (!ck_atom(w[i])) return false;
    if (n == 1) return ck_type_word_scalar(w[0]->tok.lex);
    if (n == 3 && veq(w[0]->tok.lex, "vec"))   // CST 는 `vec <원소> <레인 수>` 차례로 나른다(소스는 레인 수가 먼저)
        return ck_type_word_scalar(w[1]->tok.lex) || ck_type_word_scalar(w[2]->tok.lex);
    if (n == 2 && veq(w[0]->tok.lex, "mask")) return true;
    if (n >= 2 && veq(w[0]->tok.lex, "option")) return ck_lc_value_words(w + 1, n - 1);   // 값 하나를 싸는 꼴도 값이다
    return false;
}
// 이 폼 어디에 `alloc_bytes`·`stack_new` 가 있나(영역의 바이트를 새로 받는 자리)
static bool ck_has_fresh_bytes(const low_cst_t *nd) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return veq(nd->tok.lex, "alloc_bytes") || veq(nd->tok.lex, "stack_new");
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_has_fresh_bytes(nd->kids[i])) return true;
    return false;
}
// 권한 입력의 종류: 1 = cap heap, 0 = cap allocator, -1 = 아님
static int ck_cap_root_of(const low_cst_t *f, proven_u8str_view_t name) {
    if (ck_param_cap_kind(f, name, "heap")) return 1;
    if (ck_param_cap_kind(f, name, "allocator")) return 0;
    return -1;
}
static void ck_nested_scan(low_check_result_t *out, const low_cst_t *nd, const ck_rgctx_t *rc) {
    if (!nd || nd->kind == LOW_CST_ATOM || !rc->nrgn) return;
    for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
        if (!ck_atom(nd->kids[j]) || !veq(nd->kids[j]->tok.lex, "alloc_bytes") || !ck_atom(nd->kids[j + 1])) continue;
        proven_u8str_view_t x = nd->kids[j + 1]->tok.lex;
        int root = -1; proven_size_t k = rc->nrgn;       // k = 그 이름의 영역 깊이(없으면 nrgn)
        for (proven_size_t q = rc->nrgn; q-- > 0; )
            if (proven_u8str_view_eq(rc->rgn[q], x)) { k = q; root = rc->root[q]; break; }
        if (k == rc->nrgn) {
            root = ck_cap_root_of(rc->opform, x);
            if (root < 0 && ck_is_region_param(rc->opform, x)) root = 0;
        }
        if (root < 0) continue;
        bool nested = false;
        for (proven_size_t m = (k == rc->nrgn ? 0 : k + 1); m < rc->nrgn; m++)
            if (rc->root[m] == (proven_u8)root) nested = true;
        if (nested)
            emit(out, "E-ALLOC-NESTED",
                 "this allocation names an OUTER source while a region of the SAME root is open inside it. "
                 "Each root (the fixed window, the heap) has ONE cursor, so the inner region's `end` rewinds "
                 "past these bytes and hands them to the next allocation — the value would silently change "
                 "under you (RFC-0112 D4). Allocate from the innermost region, move this allocation outside "
                 "the inner block, or open the inner region on the other root",
                 nd->kids[j]->tok.line);
    }
}
// ★★★★ 후속 ③ R1 — op 요약: 결과(와 결과 구조체의 칸마다)가 **어느 입력에서 오나**. `return` 식들을 읽는다.
//   식이 입력 아닌 지역 이름을 쓰면 «모른다» → 모든 입력(지금까지처럼 뭉뚱그림). 부름의 인자로 쓰인 입력은 결과로 흐른다고 본다.
#define CK_R1_FLD 12
typedef struct { unsigned long long all; bool struct_ok; proven_size_t nf;
                 proven_u8str_view_t fname[CK_R1_FLD]; unsigned long long fmask[CK_R1_FLD]; } ck_r1_sum_t;
static unsigned long long ck_r1_expr_mask(const low_cst_t *nd, const low_op_header_t *h, bool head, bool *unknown) {
    if (!nd) return 0;
    if (nd->kind == LOW_CST_ATOM) {
        if (head || nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE) return 0;
        for (proven_size_t q = 0; q < h->np && q < 64; q++) if (proven_u8str_view_eq(h->p[q].name, nd->tok.lex)) return 1ull << q;
        *unknown = true; return 0;                                 // 입력이 아닌 이름 — 모른다
    }
    unsigned long long m = 0;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        m |= ck_r1_expr_mask(nd->kids[i], h, nd->kind == LOW_CST_FORM && i == 0, unknown);
    return m;
}
static const low_cst_t *ck_r1_make_block(const low_cst_t *e) {
    while (e && e->kind == LOW_CST_GROUP && e->nkids == 1) e = e->kids[0];
    if (!e || e->kind != LOW_CST_FORM || e->nkids < 2 || !ck_atom(e->kids[0]) || e->kids[0]->tok.kw != LOW_KW_LIT) return NULL;
    for (proven_size_t i = 1; i < e->nkids; i++) {
        const low_cst_t *k = e->kids[i];
        if (k->kind == LOW_CST_BLOCK) return k;
        if (k->kind == LOW_CST_FORM && k->nkids && k->kids[k->nkids - 1]->kind == LOW_CST_BLOCK) return k->kids[k->nkids - 1];
    }
    return NULL;
}
static void ck_r1_scan(const low_cst_t *nd, const low_op_header_t *h, ck_r1_sum_t *s, bool *seen_nonmake, bool *seen_make) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_RETURN || nd->kids[0]->tok.kw == LOW_KW_GIVE)) {
        const low_cst_t *mb = (nd->nkids == 2) ? ck_r1_make_block(nd->kids[1]) : NULL;
        if (mb) {
            *seen_make = true;
            for (proven_size_t i = 0; i < mb->nkids; i++) {
                const low_cst_t *fe = mb->kids[i];
                if (fe->kind != LOW_CST_FORM || fe->nkids < 2 || !ck_atom(fe->kids[0])) { s->struct_ok = false; continue; }
                bool unk = false; unsigned long long m = 0;
                for (proven_size_t j = 1; j < fe->nkids; j++) m |= ck_r1_expr_mask(fe->kids[j], h, false, &unk);
                if (unk) m = ~0ull;
                s->all |= m;
                proven_size_t k = 0;
                while (k < s->nf && !proven_u8str_view_eq(s->fname[k], fe->kids[0]->tok.lex)) k++;
                if (k == s->nf) { if (s->nf >= CK_R1_FLD) { s->struct_ok = false; continue; } s->fname[s->nf] = fe->kids[0]->tok.lex; s->fmask[s->nf] = 0; s->nf++; }
                s->fmask[k] |= m;
            }
        } else {
            *seen_nonmake = true;
            bool unk = false; unsigned long long m = 0;
            for (proven_size_t j = 1; j < nd->nkids; j++) m |= ck_r1_expr_mask(nd->kids[j], h, false, &unk);
            s->all |= unk ? ~0ull : m;
        }
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_r1_scan(nd->kids[i], h, s, seen_nonmake, seen_make);
}
// 요약을 못 내면 false(부른 쪽은 지금처럼 뭉뚱그린다)
static bool ck_r1_summary(const low_opinfo_t *op, ck_r1_sum_t *s);
bool ck_r1_flow_mask(const low_opinfo_t *op, unsigned long long *all) {
    ck_r1_sum_t s;
    if (!ck_r1_summary(op, &s)) return false;
    *all = s.all;
    return true;
}
static bool ck_r1_summary(const low_opinfo_t *op, ck_r1_sum_t *s) {
    memset(s, 0, sizeof *s);
    if (!op) return false;
    low_op_header_t h = low_op_header(op->form);
    if (h.np > 64) return false;
    {
        unsigned long long omask = 0; bool has_orig = false;
        ck_parse_origin_mask(op->form, &h, &omask, &has_orig);
        if (has_orig) {
            s->all = omask;
            s->struct_ok = false;
            return true;
        }
    }
    if (!op->body) return false;
    s->struct_ok = true;
    bool nonmake = false, mk = false;
    ck_r1_scan(op->body, &h, s, &nonmake, &mk);
    if (nonmake || !mk) s->struct_ok = false;                        // 칸마다는 모든 return 이 make 일 때만
    return true;
}
void ck_region_walk(low_check_result_t *out, const low_cst_t *nd, ck_rgctx_t *rc,
                           proven_u8str_view_t *inner, proven_size_t *ninner,
                           proven_u8str_view_t *taint, proven_size_t *ntaint, bool inside) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    bool is_region = (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
                      veq(nd->kids[0]->tok.lex, "region"));
    if (is_region && rc->nrgn < CK_RG_MAX) {
        // 블록을 찾는다(직접 자식 또는 `<종류> do…end` 안)
        const low_cst_t *blk = NULL, *kind = nd->kids[2];
        for (proven_size_t i = 0; i < nd->nkids; i++)
            if (nd->kids[i]->kind == LOW_CST_BLOCK) blk = nd->kids[i];
        if (!blk) {
            const low_cst_t *last = nd->kids[nd->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids &&
                last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK)
                blk = last->kids[last->nkids - 1];
        }
        if (kind->kind == LOW_CST_FORM && kind->nkids) kind = kind->kids[0];
        if (blk && ck_atom(nd->kids[1])) {
            proven_u8str_view_t sub[CK_RG_NAMES], subt[CK_RG_NAMES]; proven_size_t nsub = 0, nsubt = 0;
            rc->rgn[rc->nrgn] = nd->kids[1]->tok.lex;
            rc->root[rc->nrgn] = (ck_atom(kind) && veq(kind->tok.lex, "heap")) ? 1 : 0;
            rc->nrgn++;
            for (proven_size_t i = 0; i < blk->nkids; i++)
                ck_region_walk(out, blk->kids[i], rc, sub, &nsub, subt, &nsubt, true);
            rc->nrgn--;
            return;
        }
    }
    if (nd->kind == LOW_CST_FORM) ck_nested_scan(out, nd, rc);
    if (inside && nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        // ① 이 블록 안에서 **선언된** 이름 — 오염은 타입과 초기식이 정한다.
        if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && ck_atom(nd->kids[1]) && *ninner < CK_RG_NAMES) {
            inner[(*ninner)++] = nd->kids[1]->tok.lex;
            proven_size_t be = nd->nkids;
            for (proven_size_t q = 2; q < nd->nkids; q++)
                if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
            bool scalar = (be == 3 && ck_atom(nd->kids[2]) && ck_type_word_scalar(nd->kids[2]->tok.lex));
            bool fresh = false;
            // ★ 후속 ③ R1 — 초기식이 **요약을 아는 op 의 부름 하나**면, 결과로 흐르는 인자만 본다(칸마다면 칸마다).
            bool r1_done = false;
            if (be + 2 == nd->nkids && ck_r1_tab) {
                const low_cst_t *call = nd->kids[be + 1];
                while (call && call->kind == LOW_CST_GROUP && call->nkids == 1) call = call->kids[0];
                if (call && call->kind == LOW_CST_FORM && call->nkids >= 2 && ck_atom(call->kids[0]) &&
                    call->kids[0]->tok.kw == LOW_KW_NONE && !ck_has_fresh_bytes(call)) {
                    const low_opinfo_t *op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, call->kids[0]);
                    ck_r1_sum_t sm;
                    if (op && ck_r1_summary(op, &sm)) {
                        unsigned long long targ = 0;
                        for (proven_size_t q = 1; q < call->nkids && q - 1 < 64; q++)
                            if (ck_carries_taint(call->kids[q], taint, *ntaint)) targ |= 1ull << (q - 1);
                        if (sm.struct_ok && sm.nf) {
                            for (proven_size_t k = 0; k < sm.nf; k++)
                                if (sm.fmask[k] & targ) ck_ft_add(nd->kids[1]->tok.lex, sm.fname[k]);
                        } else if (sm.all & targ) fresh = true;
                        r1_done = true;
                    }
                }
            }
            for (proven_size_t q = be; q < nd->nkids && !r1_done; q++) {
                if (ck_has_fresh_bytes(nd->kids[q])) fresh = true;
                if (q > be && ck_atom(nd->kids[q]) && ck_atom(nd->kids[q - 1]) && ck_scalar_head(nd->kids[q - 1]->tok.lex))
                    continue;
                if (ck_carries_taint(nd->kids[q], taint, *ntaint)) fresh = true;
            }
            if (!scalar && fresh && *ntaint < CK_RG_NAMES) taint[(*ntaint)++] = nd->kids[1]->tok.lex;
        }
        // ② 나가는 자리: return · 바깥 이름(또는 바깥 이름의 칸)에 대입
        bool leaves = (kw == LOW_KW_RETURN || kw == LOW_KW_GIVE);
        // ★ W-20261107-0151 — op 의 결과가 스칼라(정수 · bool · 부동)이면 `return` 은 영역의 바이트를 들고 나갈 수 없다(정본 §8.2 (4a) —
        //   스칼라 타입으로 묶인 것은 들고 나가지 아니한다). 전엔 식 안의 이름만 보아 `return put m. .`(put 은 u64 를 낸다)을 거절했고,
        //   `return add r1. put7 … .` 은 나무에서는 지나고 `--flat` 에서만 거절됐다(두 길이 갈렸다).
        if (kw == LOW_KW_RETURN && rc->opform)
            for (proven_size_t j = 1; j + 1 < rc->opform->nkids; j++)
                if (ck_atom(rc->opform->kids[j]) && veq(rc->opform->kids[j]->tok.lex, "output")) {
                    const low_cst_t *t = rc->opform->kids[j + 1];
                    while (t && t->kind != LOW_CST_ATOM && t->nkids) t = t->kids[0];
                    if (t && ck_atom(t) && ck_type_word_scalar(t->tok.lex)) leaves = false;
                    break;
                }
        if (kw == LOW_KW_SET) {
            const low_cst_t *tg = nd->kids[1];
            // `set (field h store) v` · `set (index s i) v` — 대상의 **밑동** 이름을 본다
            // (괄호는 GROUP 한 겹이다 — 벗긴다)
            for (int hop = 0; tg && hop < 16; hop++) {
                if (tg->kind == LOW_CST_GROUP) tg = tg->nkids ? tg->kids[0] : NULL;
                else if (tg->kind == LOW_CST_FORM && tg->nkids >= 2) tg = tg->kids[1];
                else break;
            }
            if (tg && ck_atom(tg)) {
                bool is_inner = ck_name_in(inner, *ninner, tg->tok.lex);
                leaves = !is_inner;
                if (is_inner && *ntaint < CK_RG_NAMES && !ck_name_in(taint, *ntaint, tg->tok.lex))
                    for (proven_size_t j = 2; j < nd->nkids; j++)
                        if (ck_carries_taint(nd->kids[j], taint, *ntaint)) { taint[(*ntaint)++] = tg->tok.lex; break; }
            }
        }
        if (leaves) {
            for (proven_size_t j = 1; j < nd->nkids; j++) {
                if (kw == LOW_KW_SET && j == 1) continue;       // 대상은 값이 아니다
                if (j > 1 && ck_atom(nd->kids[j]) && ck_atom(nd->kids[j - 1]) && ck_scalar_head(nd->kids[j - 1]->tok.lex))
                    continue;
                if (ck_carries_taint(nd->kids[j], taint, *ntaint)) {
                    emit(out, "E-REGION-ESCAPE",
                         "this value was allocated inside a `region` block and is being carried "
                         "OUT of it. The block RECLAIMS its memory at `end` (the "
                         "lifetime IS the scope — that is why there is no `free`), so the value "
                         "would point at bytes the next allocation hands to somebody else. "
                         "Copy what you need into memory that outlives the block, or move the "
                         "block outward so it covers every use",
                         nd->kids[0]->tok.line);
                    return;
                }
            }
        }
        // ③ 영역 밖에서 태어난 actor 에게 영역의 바이트를 건넨다
        for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
            if (!ck_atom(nd->kids[j]) || !veq(nd->kids[j]->tok.lex, "send") || !ck_atom(nd->kids[j + 1])) continue;
            if (ck_name_in(inner, *ninner, nd->kids[j + 1]->tok.lex)) continue;
            for (proven_size_t q = j + 2; q < nd->nkids; q++)
                if (ck_carries_taint(nd->kids[q], taint, *ntaint)) {
                    emit(out, "E-ALLOC-OUTLIVES",
                         "this hands bytes from a `region` block to an actor that was born OUTSIDE the block. "
                         "The actor outlives the region, and nothing here can see whether it keeps the slice — "
                         "if it does, it will read bytes the region's `end` gave to somebody else (RFC-0112 D5). "
                         "Create the actor inside the region, or give it memory that outlives it",
                         nd->kids[j]->tok.line);
                    return;
                }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_region_walk(out, nd->kids[i], rc, inner, ninner, taint, ntaint, inside);
}

// ★★ **해제(release)와 완결(completion)은 다르다** — RFC-0058.
//
//   해제는 **전면적이고 중단하지 않는다**: 언제나 성공하고, 기다리지 않는다.
//     그래서 스코프 끝에서 **조용히** 일어나도 된다(SPEC-004 §4.8 ① 자동 drop).
//   완결은 flush · commit · close 다: **실패할 수 있고, 기다릴 수 있다.**
//     그래서 조용히 일어나면 **안 된다** — 암묵적 drop 은 그 실패를 건네줄 자리가 없다.
//
//   ★ 처음 판본은 소비되지 않은 owned 를 전부 `E-OWN-LEAK` 이라 불렀다. **오진이다**(교훈 5):
//     명세가 자동 drop 을 **기본**이라고 못 박아 두었다. 도구가 명세를 어긴 것이다.
//
//   그러면 완결 타입을 무엇으로 아는가? **프로그램 자신의 선언으로.**
//     `owned T` 를 값으로 받고 `result` 를 돌려주는 op 가 있다 = "이걸 끝내는 건 실패할 수 있다"
//     고 이미 선언한 것이다. 그런 T 를 조용히 drop 하면 **그 실패를 삼킨다.**
//     새 어휘는 필요 없다(P1: 어휘는 작고 직교하게).
static bool ck_type_needs_completion(const low_parse_result_t *pr, proven_u8str_view_t ty);
// ★★★★ **자원을 품은 것은 그 자체가 자원이다** (2026-08-15, RFC-0075 Stage 4 Task 3B).
//
//   여기까지 이 물음은 *"이 타입을 `owned` 로 받고 `result` 를 내는 op 이 있는가"* **하나**였다.
//   그래서 `duo { a owned conn . b owned conn }` 를 만들고 **하나도 닫지 않아도** 통과했다:
//   `conn` 은 자원인데 `duo` 는 아니었고, `duo` 를 놓으면 그 안의 둘이 **조용히** 사라졌다.
//   (실측: 지역 `owned conn` 은 빨강, 같은 것을 필드에 넣으면 초록.)
//
//   ★ 범위를 좁게 둔다: **`owned` 로 선언한 필드만** 본다. 필드에 `owned` 를 적는 것이
//     *"이 struct 가 저 자원을 소유한다"* 는 선언이고, 안 적은 필드까지 물면 값을 **읽기만**
//     하는 struct 가 자원이 된다.
//   ★★ 품는 것은 몇 겹이든 따라간다. 본 타입은 다시 보지 않으므로 서로를 품는 struct 에서도 멈춘다.
//   ★ 전에는 부를 때마다 모든 op 을 훑었고(op 4,200 개에 20 초), 칸은 8 개 · 겹은 4 겹까지만 보았다 — 그 뒤의
//     자원은 새도 말하지 않았다(RFC-0197 P3-4).
static low_nidx_t      g_cmpl_ix;      // `owned T` 를 받고 `result` 를 내는 op 이 있는 T
static low_formidx_t   g_cmpl_fx;      // 이름 → 선언 폼
static bool            g_cmpl_built;
static proven_u8str_view_t *g_cmpl_q;  static proven_size_t g_cmpl_qcap;
void ck_completion_reset(void) {
    low_nidx_free(&g_cmpl_ix); low_formidx_free(&g_cmpl_fx); g_cmpl_built = false;
    low_free(g_cmpl_q); g_cmpl_q = NULL; g_cmpl_qcap = 0;
}
static void ck_completion_build(const low_parse_result_t *pr) {
    uint32_t n = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        bool fallible = false;
        for (proven_size_t j = 0; j + 1 < f->nkids; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "output") &&
                ck_atom(f->kids[j + 1]) && veq(f->kids[j + 1]->tok.lex, "result")) fallible = true;
        if (!fallible) continue;
        for (proven_size_t j = 0; j < f->nkids; j++) {
            if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "input")) continue;
            bool owned = false;
            for (proven_size_t e = j + 1; e < f->nkids && ck_atom(f->kids[e]) && !low_is_clause_word(f->kids[e]->tok.lex); e++) {
                if (veq(f->kids[e]->tok.lex, "owned")) owned = true;
                else if (owned) (void)low_nidx_add(&g_cmpl_ix, f->kids[e]->tok.lex, n++);
            }
        }
    }
    g_cmpl_built = true;
}
// `ty` 라는 struct 의 `owned` 칸이 든 타입을 줄에 더한다(이미 선 것은 빼고). 새 길이를 낸다.
static proven_size_t ck_completion_push(const low_parse_result_t *pr, proven_u8str_view_t ty, proven_size_t n) {
    const low_nidx_t *ix = low_formidx(&g_cmpl_fx, (low_cst_t *const *)pr->forms, pr->nforms);
    for (int64_t i = ix ? low_nidx_first(ix, ty) : -1; i >= 0; i = low_nidx_next(ix, i)) {
        const low_cst_t *f = pr->forms[i];
        if (!ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT || f->kids[f->nkids - 1]->kind != LOW_CST_BLOCK) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fl = blk->kids[q];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 3 || !ck_atom(fl->kids[0])) continue;
            for (proven_size_t z = 1; z + 1 < fl->nkids; z++) {
                if (!ck_atom(fl->kids[z]) || !veq(fl->kids[z]->tok.lex, "owned")) continue;
                if (!ck_atom(fl->kids[z + 1])) break;
                const proven_u8str_view_t t = fl->kids[z + 1]->tok.lex;
                bool had = false;
                for (proven_size_t y = 0; y < n; y++) if (proven_u8str_view_eq(g_cmpl_q[y], t)) had = true;
                if (!had) { LOW_FIT(g_cmpl_q, g_cmpl_qcap, n + 1); g_cmpl_q[n++] = t; }
                break;
            }
        }
    }
    return n;
}
static bool ck_type_needs_completion(const low_parse_result_t *pr, proven_u8str_view_t ty) {
    if (!ty.size) return false;
    if (!g_cmpl_built) ck_completion_build(pr);
    LOW_FIT(g_cmpl_q, g_cmpl_qcap, 1);
    g_cmpl_q[0] = ty;
    for (proven_size_t at = 0, n = 1; at < n; at++) {
        if (low_nidx_first(&g_cmpl_ix, g_cmpl_q[at]) >= 0) return true;
        n = ck_completion_push(pr, g_cmpl_q[at], n);
    }
    return false;
}

// ★★★ **소유 흐름 분석** (RFC-0044 §9.3 JOIN1 · §9.4 FD2). 전엔 **경로에 둔감한 카운터**였다
//   (전체 본문의 소비 횟수: 0=누수·1=OK·2+=이동후사용) — **조건부 소비를 오진**했다: 한 가지에서 소비하고
//   다른 가지가 흘려보내면, 카운터는 1 로 세어 **누수를 놓치고**, `if c do return sink h . end drop h .`
//   같은 정상 코드는 2 로 세어 **오탐**했다. 이제 상태(LIVE/CONSUMED)를 경로별로 나르고 합류점에서 일치를 본다.
//   ★ 핵심: **발산 분기는 합류에 참여하지 않는다**(§9.4 FD2 — return/give/break/continue/fail/panic·guard 발산).
//     그래서 vm_own.low 의 `if eq h 0 . do return error . end`(발산) 은 살아남는다.
typedef enum { OWN_LIVE, OWN_CONSUMED } ck_own_state_t;

// ★★★ **되풀이를 떠나는 길도 상태를 나른다** (2026-10-10 · RFC-0143 §8-3 을 재다가 찾았다).
//   전엔 `break` · `continue` 를 «이 길은 여기서 끝난다» 로만 읽었다 ⇒ 되풀이 안에서 값을 옮기고 `break` 한 길이
//   되풀이 **뒤**에 닿는다는 것을 몰랐다: 뒤에서 그 값을 다시 옮겨도 통과했다(증인 known-defects/own-break-path).
//   `continue` 도 같다 — 옮기고 `continue` 하면 다음 바퀴가 use-after-move 인데 «몸의 끝» 만 보고 있었다.
//   ☞ 떠나는 자리의 상태를 **대상 되풀이의 칸**에 적어 두고, 그 되풀이를 다 읽은 뒤 합류시킨다. `break <n>` 은
//     n 겹 밖의 칸에 적는다.
#define CK_OWN_MAXLOOP 64
static proven_size_t g_own_ld;                                   // 지금 읽는 자리를 감싼(이 값의 범위 안의) 되풀이 수
static bool g_own_brk[CK_OWN_MAXLOOP], g_own_cnt[CK_OWN_MAXLOOP];
static void ck_own_note_leave(const low_cst_t *nd, ck_own_state_t st) {
    if (!nd || st != OWN_CONSUMED) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_WHILE || nd->kids[0]->tok.kw == LOW_KW_FOR)) return;   // 안의 되풀이는 제 칸을 가진다
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *a = nd->kids[i];
        if (ck_atom(a) && (a->tok.kw == LOW_KW_BREAK || a->tok.kw == LOW_KW_CONTINUE)) {
            proven_size_t n = 1;
            if (i + 1 < nd->nkids && ck_atom(nd->kids[i + 1]) && nd->kids[i + 1]->tok.kind == LOW_TOK_NUMBER) {
                proven_u8str_view_t lx = nd->kids[i + 1]->tok.lex; n = 0;
                for (proven_size_t z = 0; z < lx.size && lx.ptr[z] >= '0' && lx.ptr[z] <= '9' && n <= CK_OWN_MAXLOOP; z++) n = n * 10 + (proven_size_t)(lx.ptr[z] - '0');
            }
            if (n >= 1 && n <= g_own_ld && g_own_ld - n < CK_OWN_MAXLOOP)
                (a->tok.kw == LOW_KW_BREAK ? g_own_brk : g_own_cnt)[g_own_ld - n] = true;
        } else if (!ck_atom(a)) ck_own_note_leave(a, st);
    }
}
// ★★ RFC-0150 §6.0.6 — 마디 모드에서 문장 하나가 하는 일. 처리를 끝냈으면 true(흐름이 이 문장을 더 보지 않는다).
//   g_node_kind: 1 `owned S` · 2 `option (owned S)` · 3 `ref S` · 4 `mut_ref S`.
static int g_node_kind;
static bool ck_own_diverging_kw(low_kw_t kw) {
    return kw == LOW_KW_RETURN || kw == LOW_KW_GIVE || kw == LOW_KW_BREAK || kw == LOW_KW_CONTINUE || kw == LOW_KW_FAIL;
}
static bool g_node_ref_told;
static bool ck_own_node_stmt(low_check_result_t *out, const low_cst_t *s, proven_u8str_view_t name, proven_u8str_view_t fld,
                             const low_opinfo_t *tab, proven_size_t nt, ck_own_state_t *st, bool *reinit, proven_u32 decl_line) {
    (void)decl_line;
    if (s->kind != LOW_CST_FORM || !s->nkids || !ck_atom(s->kids[0])) return false;
    low_kw_t kw = s->kids[0]->tok.kw;
    proven_u32 ln = s->kids[0]->tok.line;
    if (kw == LOW_KW_GUARD) return false;   // `guard … else …` 의 else 는 갈라져 나가는 길이다 — 이어지는 흐름은 흐름이 본다
    proven_u8str_view_t nofld = { .ptr = NULL, .size = 0 };
    bool drop_me = kw == LOW_KW_DROP && s->nkids >= 2 && ck_atom(s->kids[1]) && proven_u8str_view_eq(s->kids[1]->tok.lex, name);
    bool drop_use = drop_me && s->nkids >= 4 && ck_atom(s->kids[2]) && veq(s->kids[2]->tok.lex, "use");
    if (fld.size) {
        // 칸 자리 `field <name> <fld>` — 다시 채우기 · 덮어쓰기
        if (kw == LOW_KW_SET && s->nkids >= 3 && ck_is_fieldplace(s->kids[1], name, fld)) {
            proven_size_t rm = 0; proven_u32 rl = 0;
            for (proven_size_t q = 2; q < s->nkids; q++) ck_own_mentions(s->kids[q], name, fld, &rm, &rl);
            if (!rm) {
                if (*st == OWN_LIVE && g_node_kind != 3)
                    emit(out, "E-OWN-INCOMPLETE",
                         "this OVERWRITES a child that is still in the node — the old subtree would be lost without being given "
                         "back to its allocator. Move the child out first (`let old option (owned node) field n. left . .`), "
                         "then put the new one in, and give the old one back with `drop old. use al. .` (RFC-0150 §6.0.6)", ln);
                *st = OWN_LIVE; *reinit = true;
                return true;
            }
        }
        if (drop_me) {
            if (drop_use && *st == OWN_LIVE)
                emit(out, "E-OWN-NODE-KIDS",
                     "this node is given back while its child is STILL IN IT — the subtree would be lost. Move each "
                     "`option (owned …)` field out first and give the children back (or keep them) — a deep tree is "
                     "torn down by a loop, not by one `drop` (RFC-0150 §6.0.6)", ln);
            *st = OWN_CONSUMED;   // 칸은 마디와 함께 떠났다
            return true;
        }
        bool compound = kw == LOW_KW_IF || kw == LOW_KW_MATCH || kw == LOW_KW_WHILE || kw == LOW_KW_LOOP || kw == LOW_KW_FOR;
        if (compound) return false;   // 갈래 · 되풀이는 흐름이 안으로 들어가 본다
        if (g_node_kind == 4 && kw == LOW_KW_RETURN && *st == OWN_CONSUMED)
            emit(out, "E-OWN-NODE-REF",
                 "this `return` leaves while a child taken out of a BORROWED node (`mut_ref`) is not back in it — the owner "
                 "would find a hole. Put it back with `set field n. left . …` before returning (RFC-0150 §6.0.6)", ln);
        // 마디 전체가 떠나면 칸도 함께 떠난다 — 이미 옮겨 낸 칸이 있었으면 받는 쪽이 구멍 난 마디를 받는다
        if (g_node_kind == 1 && ck_own_consumes(s, name, nofld, tab, nt, false)) {
            if (*st == OWN_CONSUMED)
                emit(out, "E-OWN-PARTIAL",
                     "this node is moved as a WHOLE after one of its children was moved out — the receiver would take a "
                     "node with a hole in it. Put the child back (`set field n. left . …`) before moving the node, or give "
                     "the node back with `drop n. use al. .` (RFC-0150 §6.0.6 · RFC-0044 §9.1 OS1)", ln);
            *st = OWN_CONSUMED;
            return !ck_own_diverging_kw(kw);   // `return x .` 은 흐름이 갈라져 나가는 것을 알아야 한다
        }
        if ((g_node_kind == 3 || g_node_kind == 4) && *st == OWN_LIVE && ck_own_consumes(s, name, fld, tab, nt, false)) {
            if (g_node_kind == 3 && !g_node_ref_told) {
                g_node_ref_told = true;
                emit(out, "E-OWN-NODE-REF",
                     "this takes a child out of a node that is only BORROWED (`ref`) — the child belongs to the owner, "
                     "who would find a hole. Test it with `is_some field n. left . .`, or take the node `mut_ref` and put "
                     "the child back before the op ends (RFC-0150 §6.0.6)", ln);
            }
            *st = OWN_CONSUMED;
            return !ck_own_diverging_kw(kw);
        }
        return false;
    }
    if (drop_me && !drop_use) {
        emit(out, "E-DROP-USE",
             "a self-owning node is given back to the allocator its bytes came from: write `drop n. use al. .`. "
             "A bare `drop` would lose those bytes (RFC-0150 §6.0.6)", ln);
        *st = OWN_CONSUMED;
        return true;
    }
    if (kw == LOW_KW_SET && s->nkids >= 3 && ck_atom(s->kids[1]) && proven_u8str_view_eq(s->kids[1]->tok.lex, name)) {
        proven_size_t rm = 0; proven_u32 rl = 0;
        for (proven_size_t q = 2; q < s->nkids; q++) ck_own_mentions(s->kids[q], name, nofld, &rm, &rl);
        if (!rm && *st == OWN_LIVE)
            emit(out, "E-OWN-INCOMPLETE",
                 "this OVERWRITES a node (or an option holding one) that is still owned here — the old one would be lost "
                 "without being given back to its allocator. Move it on or give it back with `drop n. use al. .` first "
                 "(RFC-0150 §6.0.6)", ln);
        if (!rm) { *st = OWN_LIVE; *reinit = true; return true; }
        // `set root. some place root. m. . .` — 오른쪽이 옛 값을 옮겨 가고 새 값이 자리에 든다(넘겨주고 다시 받기)
        if (ck_own_consumes(s, name, nofld, tab, nt, false)) {
            if (*st == OWN_CONSUMED)
                emit(out, "E-OWN-MOVED",
                     "this reads a node that was already moved — the right side hands on a value that is no longer here "
                     "(RFC-0150 §6.0.6)", ln);
            *st = OWN_LIVE; *reinit = true;
            return true;
        }
    }
    // 이른 `return` — 아직 쥔 마디를 내려놓고 떠난다
    if (kw == LOW_KW_RETURN && *st == OWN_LIVE && !ck_own_consumes(s, name, nofld, tab, nt, false)) {
        emit(out, "E-OWN-INCOMPLETE",
             "this `return` leaves while a self-owning node is still owned here — its bytes would never go back to "
             "the allocator. Return it, move it into a field, or give it back with `drop n. use al. .` first "
             "(RFC-0150 §6.0.6)", ln);
        *reinit = true;   // 한 번만 말한다 — 흐름은 이 return 에서 갈라져 나간다
        return false;
    }
    return false;
}
static ck_own_state_t ck_own_flow(low_check_result_t *out, const low_parse_result_t *pr,
                                  const low_cst_t **kids, proven_size_t nkids,
                                  proven_u8str_view_t name, proven_u8str_view_t fld,
                                  const low_opinfo_t *tab, proven_size_t nt,
                                  ck_own_state_t st, proven_u32 decl_line, bool *diverges) {
    *diverges = false;
    for (proven_size_t j = 0; j < nkids; j++) {
        const low_cst_t *s = kids[j];
        proven_size_t m = 0; proven_u32 l = decl_line;
        ck_own_mentions(s, name, fld, &m, &l);
        if (st == OWN_LIVE && m > 1 && !g_own_node) {
            bool mv = false;
            const low_cst_t *again = ck_own_after_move(s, name, fld, tab, nt, &mv);
            if (again)
                ck_emit_at(out, "E-OWN-MOVED",
                     "this statement already MOVED the value into a call further to the left, and names it again here — operands are "
                     "evaluated in the order they are written, so this is use-after-move and two places would finish one value. "
                     "Read what you need first (`let n … field w. a . .`), or hand it over and take the new value back "
                     "(`set w. f w. . .`) before using it again", again);
        }
        // ★★★ **`set <name> <expr>` 는 *재초기화* 다 — 사용이 아니다** (2026-07-19, lib/out.low 이 찾았다).
        //   전엔 소비된 이름이 **언급되기만 해도** E-OWN-MOVED 였다. 그런데 이동된 자리에
        //   **새 값을 넣는 것**은 use-after-move 가 아니라 그 자리를 다시 살리는 것이다
        //   (Rust 도 `x = new` 를 재초기화로 본다 — 이동은 *값* 이 떠난 것이지 *자리* 가 죽은 게 아니다).
        //   ⇒ 그래서 **소유값을 루프로 이어받는 모양이 아예 표현 불가능**했다:
        //       `let r be ... step p .`  `set p (ok_value r) .`   ← 여기서 거짓 거절
        //     그리고 그것이 버퍼링 라이터의 모양이다(RFC-0069 §3) — 핸들을 여러 번 쓰고 끝낸다.
        //   ★ **자기참조 재대입은 여전히 사용이다**: `set p (f p)` 는 오른쪽이 p 를 읽으므로 거절된다.
        //   ★ **필드 대입은 재초기화가 아니다**: `set (field p x) 0` 은 자리가 아니라 *그 안* 을
        //     만지는 것이라 p 가 살아 있어야 한다 — 대상이 **맨 이름**일 때만 재초기화다.
        bool reinit = false;
        if (s->kind == LOW_CST_FORM && s->nkids >= 3 && s->kids[0]->kind == LOW_CST_ATOM &&
            s->kids[0]->tok.kw == LOW_KW_SET &&
            s->kids[1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(s->kids[1]->tok.lex, name)) {
            proven_size_t rm = 0; proven_u32 rl = decl_line;
            for (proven_size_t q = 2; q < s->nkids; q++) ck_own_mentions(s->kids[q], name, fld, &rm, &rl);
            if (!rm) reinit = true;
            // ★ W-20261227-1943 — `set w. f … w. . .`: 오른쪽이 산 값을 옮겨 가고 새 값이 같은 자리에 든다(넘겨주고 되받기).
            //   읽기가 먼저이고 담기가 나중이므로 이 문장 뒤의 자리는 살아 있다. 전엔 오른쪽에 이름이 보이기만 해도 다음 쓰임을
            //   «옮긴 뒤의 쓰임»이라 거절했다. 마디 모드는 아래에서 같은 일을 이미 한다.
            else if (!g_own_node && !fld.size && st == OWN_LIVE) {
                if (ck_own_consumes(s, name, fld, tab, nt, false)) continue;
                reinit = true;   // 오른쪽이 읽기만 했다 — 옛 값을 덮어쓰는 `set` 이다(끝내기가 실패할 수 있는 타입이면 아래에서 거절한다)
            }
        }
        if (g_own_node && ck_own_node_stmt(out, s, name, fld, tab, nt, &st, &reinit, decl_line)) continue;
        // 마디 모드: 갈래 · 되풀이 안의 언급은 흐름이 안으로 들어가 본다(안에서 다시 채우는 것을 통째 언급으로 오판하지 않는다)
        bool node_compound_ = g_own_node && s->kind == LOW_CST_FORM && s->nkids && ck_atom(s->kids[0]) &&
                              (s->kids[0]->tok.kw == LOW_KW_IF || s->kids[0]->tok.kw == LOW_KW_MATCH || s->kids[0]->tok.kw == LOW_KW_WHILE ||
                               s->kids[0]->tok.kw == LOW_KW_LOOP || s->kids[0]->tok.kw == LOW_KW_FOR);
        if (st == OWN_CONSUMED && m && !reinit && !node_compound_) {
            const proven_size_t n0 = out->diags.len;
            ck_emit_at(out, "E-OWN-MOVED",
                 "this `owned` value was already MOVED (consumed) — using it again is "
                 "use-after-move, a compile error. To keep using it, either CONSUME AND PUT IT BACK "
                 "(`set <name> <new value>` re-initialises the place — that is how a handle "
                 "threads through a loop), or borrow it LOCALLY with `ref h`. ☞ borrowing across "
                 "an OP BOUNDARY is not lowered yet (E-IR-UNSUP says so at the call site), so "
                 "`f (ref h)` is not a way out today", g_own_at);
            if (g_own_mline && out->diags.len > n0) {
                low_diag_t *d = (low_diag_t *)out->diags.data + n0;
                low_bfmt(d->detail, sizeof d->detail, "`{}` was moved on line {} and is used again here — use-after-move. Put a new value "
                         "back first (`set {} <new value> .`), or borrow it locally with `ref`",
                         low_sv((const char *)name.ptr, (int)name.size), PROVEN_ARG((unsigned)g_own_mline),
                         low_sv((const char *)name.ptr, (int)name.size));
                d->msg = NULL;
            }
        }
        low_kw_t kw = (s->kind == LOW_CST_FORM && s->nkids && s->kids[0]->kind == LOW_CST_ATOM)
                        ? s->kids[0]->tok.kw : LOW_KW_NONE;
        bool head_panic = (s->kind == LOW_CST_FORM && s->nkids && s->kids[0]->kind == LOW_CST_ATOM &&
                           veq(s->kids[0]->tok.lex, "panic"));
        if (kw == LOW_KW_IF || kw == LOW_KW_MATCH) {
            // 각 arm 을 진입 상태 st 에서 재귀 → 발산 안 하는 arm 들 + fall-through 를 합류(JOIN1)
            int nlive = 0, ncons = 0;
            // ★ W-20261227-1943 — **조건도 옮긴다**: `if is_ok finish k. w. . . do … end` 의 `w` 는 갈래에 들기 전에 떠났다.
            //   전엔 갈래의 몸만 봐서, 끝내기를 조건에 적은 옳은 글을 «끝내지 않았다» 고 거절했고 그 뒤의 쓰임은 놓쳤다.
            if (!g_own_node && st == OWN_LIVE) {
                low_cst_t head = *s;
                head.nkids = 0;
                while (head.nkids < s->nkids && s->kids[head.nkids]->kind != LOW_CST_BLOCK) head.nkids++;
                proven_size_t hm = 0; proven_u32 hl = decl_line;
                ck_own_mentions(&head, name, fld, &hm, &hl);
                if (hm && ck_own_consumes(&head, name, fld, tab, nt, false)) { st = OWN_CONSUMED; g_own_mline = hl; }
            }
            if (kw == LOW_KW_IF) {
                proven_size_t bi = 0;
                while (bi < s->nkids && s->kids[bi]->kind != LOW_CST_BLOCK) bi++;
                if (bi < s->nkids) {
                    bool ad; const low_cst_t *tb = s->kids[bi];
                    ck_own_state_t ex = ck_own_flow(out, pr, (const low_cst_t **)tb->kids, tb->nkids, name, fld, tab, nt, st, decl_line, &ad);
                    if (!ad) { if (ex == OWN_LIVE) nlive++; else ncons++; }
                    if (bi + 1 < s->nkids) {                    // else: 블록 또는 else-if form
                        const low_cst_t *e = s->kids[bi + 1]; bool ad2; ck_own_state_t ex2;
                        if (e->kind == LOW_CST_BLOCK) ex2 = ck_own_flow(out, pr, (const low_cst_t **)e->kids, e->nkids, name, fld, tab, nt, st, decl_line, &ad2);
                        else { const low_cst_t *one[1] = { e }; ex2 = ck_own_flow(out, pr, one, 1, name, fld, tab, nt, st, decl_line, &ad2); }
                        if (!ad2) { if (ex2 == OWN_LIVE) nlive++; else ncons++; }
                    } else {                                    // else 없음 → fall-through 는 진입 상태 유지
                        if (st == OWN_LIVE) nlive++; else ncons++;
                    }
                }
            } else {                                            // MATCH (망라 가정 — fall-through 없음)
                const low_cst_t *arms = s->kids[s->nkids - 1];
                if (arms->kind == LOW_CST_BLOCK)
                    for (proven_size_t q = 0; q < arms->nkids; q++) {
                        const low_cst_t *cf = arms->kids[q];
                        if (cf->kind != LOW_CST_FORM || !cf->nkids || cf->kids[0]->kind != LOW_CST_ATOM ||
                            cf->kids[0]->tok.kw != LOW_KW_CASE) continue;
                        const low_cst_t *ab = cf->kids[cf->nkids - 1];
                        if (ab->kind != LOW_CST_BLOCK) continue;
                        bool ad; ck_own_state_t ex = ck_own_flow(out, pr, (const low_cst_t **)ab->kids, ab->nkids, name, fld, tab, nt, st, decl_line, &ad);
                        if (!ad) { if (ex == OWN_LIVE) nlive++; else ncons++; }
                    }
            }
            if (nlive > 0 && ncons > 0)
                emit(out, "E-OWN-JOIN",
                     "this `owned` value is CONSUMED on one path of this branch but still LIVE on "
                     "another where they merge — Lowent requires the ownership state to be STATICALLY "
                     "consistent at a join (RFC-0044 §9.3): no hidden drop-flag decides it at runtime. "
                     "Consume it on EVERY path, or make it conditionally owned (`?owned`)",
                     s->kids[0]->tok.line);
            if (nlive == 0 && ncons == 0) { *diverges = true; return st; }   // 모든 arm 발산 → 분기 발산
            st = (ncons > 0) ? OWN_CONSUMED : OWN_LIVE;
        } else if (kw == LOW_KW_WHILE || kw == LOW_KW_LOOP || kw == LOW_KW_FOR) {
            // ★★★ **루프 본문도 흐름 분석한다** (2026-07-19, lib/out.low 이 찾았다).
            //   전엔 `while` 전체를 **소비 문장 하나**로 봤다: 본문 어딘가에서 소비하면
            //   루프가 끝난 뒤 무조건 CONSUMED 였고, 본문 안의 **재초기화를 볼 수가 없었다.**
            //   ⇒ 소유값을 루프로 이어받는 모양(`step p` → `set p …`)이 표현 불가능했고,
            //     그것이 곧 버퍼링 라이터의 모양이다(RFC-0069 §3 — 핸들을 여러 번 쓰고 끝낸다).
            //   ★ 규칙은 **한 바퀴가 자기 자신과 맞아야 한다**: 진입 LIVE 로 본문을 돌려
            //     끝에도 LIVE 면 루프는 안전하다(다음 바퀴가 같은 상태에서 시작한다).
            //     끝이 CONSUMED 면 **두 번째 바퀴가 use-after-move** 다 — 거기서 잡는다.
            const low_cst_t *lb = (s->nkids && s->kids[s->nkids - 1]->kind == LOW_CST_BLOCK)
                                    ? s->kids[s->nkids - 1] : NULL;
            if (lb) {
                bool ad;
                proven_size_t ld = g_own_ld;
                if (ld < CK_OWN_MAXLOOP) { g_own_brk[ld] = false; g_own_cnt[ld] = false; }
                g_own_ld = ld + 1;
                // ★ W-20261227-1943 — 조건은 바퀴마다 돈다. `while gt fin w. . 9 . do …` 는 몸에 들어설 때도, 되풀이가 끝난 뒤에도 이미 옮긴 뒤다.
                //   몸이 다시 채우지 않으면 둘째 조건이 옮긴 값을 또 쓴다(아래의 `ex` 가 거절한다).
                bool by_cond = false;
                if (kw == LOW_KW_WHILE && !g_own_node && st == OWN_LIVE) {
                    low_cst_t head = *s;
                    head.nkids = s->nkids - 1;
                    proven_size_t hm = 0; proven_u32 hl = decl_line;
                    ck_own_mentions(&head, name, fld, &hm, &hl);
                    if (hm && ck_own_consumes(&head, name, fld, tab, nt, false)) { by_cond = true; g_own_mline = hl; }
                }
                ck_own_state_t ex = ck_own_flow(out, pr, (const low_cst_t **)lb->kids, lb->nkids,
                                                name, fld, tab, nt, by_cond ? OWN_CONSUMED : OWN_LIVE, decl_line, &ad);
                g_own_ld = ld;
                bool via_brk = ld < CK_OWN_MAXLOOP && g_own_brk[ld], via_cnt = ld < CK_OWN_MAXLOOP && g_own_cnt[ld];
                if (via_cnt && !(!ad && ex == OWN_CONSUMED))
                    emit(out, "E-OWN-MOVED",
                         "this `owned` value is CONSUMED inside a LOOP on a path that goes on to the NEXT "
                         "iteration with `continue` — that iteration would be a use-after-move. Consume it "
                         "and REASSIGN the place before `continue`, or move the consumption out of the loop",
                         s->kids[0]->tok.line);
                if (via_brk && st == OWN_LIVE) {
                    // 조건이 `true` 인 `while` 은 `break` 로만 끝난다 — 그때는 합류가 아니라 그 길의 상태가 곧 뒤의 상태다.
                    bool only_break = kw == LOW_KW_WHILE && s->nkids >= 2 && ck_atom(s->kids[1]) && veq(s->kids[1]->tok.lex, "true");
                    if (!only_break)
                        emit(out, "E-OWN-JOIN",
                             "this `owned` value is CONSUMED on a path that leaves this loop with `break`, "
                             "but still LIVE when the loop ends the ordinary way — the two meet after the "
                             "loop, and Lowent requires the ownership state to be STATICALLY consistent at "
                             "a join (RFC-0044 §9.3). Consume it on both, or on neither",
                             s->kids[0]->tok.line);
                    st = OWN_CONSUMED;
                }
                if (!ad && ex == OWN_CONSUMED) {
                    emit(out, "E-OWN-MOVED",
                         "this `owned` value is CONSUMED inside a LOOP and never put back — the "
                         "SECOND iteration would be a use-after-move. A loop body must end the way "
                         "it began: consume it and REASSIGN the place (`set <name> …`, which "
                         "re-initialises it), or move the consumption out of the loop",
                         s->kids[0]->tok.line);
                    st = OWN_CONSUMED;
                }
                if (by_cond) st = OWN_CONSUMED;
            } else if (st == OWN_LIVE && ck_own_consumes(s, name, fld, tab, nt, false)) {
                st = OWN_CONSUMED;   // 블록을 못 찾으면 종전대로 보수적으로
            }
        } else if (kw == LOW_KW_GUARD) {
            // guard 의 else 는 **발산**한다(§9.4 FD2) — 그 소비는 진행 경로에 반영하지 않는다.
            // ★ W-20261227-1943 — 조건은 `if` 와 같다: `guard is_ok finish k. w. . . else …` 는 두 길 모두에서 `w` 를 이미 옮겼다.
            if (!g_own_node && st == OWN_LIVE) {
                low_cst_t head = *s;
                head.nkids = 0;
                // 실패 절은 `(else …)` 한 묶음이다 — 조건은 그 앞까지
                #define CK_IS_ELSE(n) ((n)->kind == LOW_CST_FORM && (n)->nkids && ck_atom((n)->kids[0]) && (n)->kids[0]->tok.kw == LOW_KW_ELSE)
                while (head.nkids < s->nkids && !CK_IS_ELSE(s->kids[head.nkids])) head.nkids++;
                proven_size_t hm = 0; proven_u32 hl = decl_line;
                ck_own_mentions(&head, name, fld, &hm, &hl);
                if (hm && ck_own_consumes(&head, name, fld, tab, nt, false)) {
                    st = OWN_CONSUMED; g_own_mline = hl;
                    for (proven_size_t q = head.nkids; q < s->nkids; q++) {   // 실패 길에서 다시 쓰는 것도 «옮긴 뒤의 쓰임» 이다
                        const low_cst_t *e = s->kids[q]; bool ad;
                        if (!CK_IS_ELSE(e) || e->nkids < 2) continue;
                        if (e->kids[1]->kind == LOW_CST_BLOCK) (void)ck_own_flow(out, pr, (const low_cst_t **)e->kids[1]->kids, e->kids[1]->nkids, name, fld, tab, nt, st, decl_line, &ad);
                        else {
                            low_cst_t tail = *e; tail.kids = e->kids + 1; tail.nkids = e->nkids - 1;   // `else return X .` 의 `return X .`
                            const low_cst_t *one[1] = { &tail };
                            (void)ck_own_flow(out, pr, one, 1, name, fld, tab, nt, st, decl_line, &ad);
                        }
                    }
                }
                #undef CK_IS_ELSE
            }
            ck_own_note_leave(s, st);
            continue;
        } else {
            if (kw != LOW_KW_BREAK && kw != LOW_KW_CONTINUE) ck_own_note_leave(s, st);   // 실패 절의 `… else break .` — 이 문장 **앞**의 상태로 떠난다
            if (st == OWN_LIVE && ck_own_consumes(s, name, fld, tab, nt, false)) { st = OWN_CONSUMED; g_own_mline = m ? l : s->line; }
            // ★ W-20261115-1055 (BTS programs `overwrite-without-completion` · 정본 §8.5 (5)) — **살아 있는 값을 덮어쓰면 옛 값은 버려진다.**
            //   해제만 하면 되는 타입이면 그 버림은 조용한 해제다(스코프 끝과 같다). 그러나 끝내기가 실패할 수 있다고 이 프로그램이 선언한
            //   타입이면, 스코프 끝에서 거절하는 것과 같은 까닭으로 여기서도 거절한다 — 전엔 `set f. open . .` 이 첫 파일을 닫지 않고 지났다.
            if (reinit && st == OWN_LIVE && g_own_ty.size && ck_type_needs_completion(pr, g_own_ty))
                emit(out, "E-OWN-INCOMPLETE",
                     "this `set` OVERWRITES a value that is still live, and the program declares that finishing this type CAN FAIL "
                     "(an op takes it `owned` and returns a `result`) — the old value would be dropped without that finish, its "
                     "failure swallowed. Finish it first (call the op that takes it and handle the `result`), or `drop` it to say "
                     "that discarding it is meant, then `set` the new value (canon §8.5 (5))", s->kids[0]->tok.line);
            // ★ 재초기화는 자리를 **다시 살린다** — 그리고 새 값도 결국 완결돼야 한다
            //   (스코프 끝 검사가 그것을 요구한다). 그래서 LIVE 로 되돌린다.
            if (reinit) st = OWN_LIVE;
            if (kw == LOW_KW_BREAK || kw == LOW_KW_CONTINUE) ck_own_note_leave(s, st);
            if (kw == LOW_KW_RETURN || kw == LOW_KW_GIVE || kw == LOW_KW_BREAK ||
                kw == LOW_KW_CONTINUE || kw == LOW_KW_FAIL || head_panic) { *diverges = true; return st; }
        }
    }
    return st;
}

// ★★★ **아핀 필드 수집** (RFC-0044 §9.1) — 타입 이름의 struct 선언에서 `owned` 로 표시된
//   필드들을 모은다. 이것이 있어야 `p.a` 를 **정적으로 이름 붙는 place** 로 추적할 수 있다.
// 늘 **모두 센 수**를 낸다 — `cap` 칸까지만 적는다. 부르는 쪽은 먼저 세고 그만큼 잡는다.
static proven_size_t ck_struct_owned_fields(const low_parse_result_t *pr, proven_u8str_view_t ty,
                                            proven_u8str_view_t *outn, proven_size_t cap) {
    proven_size_t n = 0;
    if (!ty.size) return 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_STRUCT) continue;
        if (!ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *blk = NULL;
        for (proven_size_t z = 0; z < f->nkids; z++)
            if (f->kids[z]->kind == LOW_CST_BLOCK) blk = f->kids[z];
        if (!blk) continue;
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fl = blk->kids[q];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !ck_atom(fl->kids[0])) continue;
            for (proven_size_t z = 1; z < fl->nkids; z++)
                if (ck_atom(fl->kids[z]) && veq(fl->kids[z]->tok.lex, "owned"))
                    { if (n < cap) outn[n] = fl->kids[0]->tok.lex; n++; break; }
        }
    }
    return n;
}

// ★★★ **빌린 뒤 옮기면 그 빌림은 죽는다** (RFC-0005 EXCL · RFC-0044 EXCL-F, 2026-07-23).
//   `ref x` **식 빌림**은 여태 이동에 대해 **전혀 추적되지 않았다**: 아래가 정적·런타임 모두
//   통과했다 — 옮겨간 자리를 빌림이 계속 읽는다.
//       let r be ref h ref p .
//       let z be h p .            ← p 가 떠났다
//       return field r fd .       ← 그런데 r 로 계속 읽는다
//   ck_borrow_walk 는 `borrow …do…end` **블록**만 봐서 이 모양을 못 봤다.
//   ⇒ 이 이름을 빌린 **별칭**들을 모으고, 이름이 **소비된 뒤** 별칭이 언급되면 거절한다.
//   ★ 보수적이지 않다(거짓양성 회피): 이동 **이전**의 빌림 사용은 그대로 통과한다.
static void ck_borrow_after_move(low_check_result_t *out, const low_cst_t *body,
                                 proven_u8str_view_t name, const proven_u8str_view_t *fns,
                                 proven_size_t nfn, const low_opinfo_t *tab, proven_size_t nt) {
    LOW_TABLE(proven_u8str_view_t, al, body->nkids); proven_size_t na = 0;
    proven_u8str_view_t nofld = { .ptr = NULL, .size = 0 };
    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *d = body->kids[i];
        if (d->kind != LOW_CST_FORM || d->nkids < 4 || !ck_atom(d->kids[0])) continue;
        low_kw_t kw = d->kids[0]->tok.kw;
        if ((kw != LOW_KW_VAR && kw != LOW_KW_LET) || !ck_atom(d->kids[1])) continue;
        for (proven_size_t j = 2; j + 1 < d->nkids; j++) {
            if (!ck_atom(d->kids[j]) || d->kids[j]->tok.kw != LOW_KW_BE) continue;
            // `be ref <name>` / `be mut_ref <name>` — **두 모양**이 다 온다: 형제 원자로 평평하게
            //   오기도 하고, 정규화가 GROUP(FORM(ref, name)) 으로 싸기도 한다. 둘 다 본다.
            {
                const low_cst_t *v = d->kids[j + 1];
                while (v && (v->kind == LOW_CST_GROUP || v->kind == LOW_CST_FORM) && v->nkids == 1)
                    v = v->kids[0];
                bool hit = false;
                if (v && v->kind == LOW_CST_FORM && v->nkids >= 2 &&
                    ck_atom(v->kids[0]) && ck_atom(v->kids[1]) &&
                    (veq(v->kids[0]->tok.lex, "ref") || veq(v->kids[0]->tok.lex, "mut_ref")) &&
                    proven_u8str_view_eq(v->kids[1]->tok.lex, name)) hit = true;
                if (!hit && j + 2 < d->nkids && ck_atom(d->kids[j + 1]) && ck_atom(d->kids[j + 2]) &&
                    (veq(d->kids[j + 1]->tok.lex, "ref") || veq(d->kids[j + 1]->tok.lex, "mut_ref")) &&
                    proven_u8str_view_eq(d->kids[j + 2]->tok.lex, name)) hit = true;
                if (hit) al[na++] = d->kids[1]->tok.lex;
            }
            break;
        }
    }
    if (!na) return;
    bool moved = false;
    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *st2 = body->kids[i];
        if (moved) {
            for (proven_size_t q = 0; q < na; q++) {
                proven_size_t m = 0; proven_u32 l = 0;
                ck_own_mentions(st2, al[q], nofld, &m, &l);
                if (m) {
                    emit(out, "E-EXCL-MOVED",
                         "this borrow outlived the value it borrows — the owner was MOVED and the "
                         "borrow is still used afterwards. A move ends every borrow of that place "
                         "(RFC-0005 EXCL: readers-XOR-writer, and a move is the ultimate write). "
                         "`ref x` expression borrows used to escape this check entirely — only "
                         "`borrow … do … end` BLOCKS were tracked — so a borrow could read a place "
                         "whose owner had already left. Finish with the borrow BEFORE moving the "
                         "owner, or take the borrow again after the move from its new owner", l);
                    return;
                }
            }
        }
        if (!moved && ck_own_consumes(st2, name, nofld, tab, nt, false)) moved = true;
        // ★ **EXCL-F**(RFC-0044) — 필드 하나를 옮기는 것도 그 집합의 빌림을 무효화한다.
        //   집합을 빌린 채 필드를 빼가면 빌림은 구멍 난 집합을 온전한 것으로 읽는다.
        if (!moved)
            for (proven_size_t q = 0; q < nfn; q++)
                if (ck_own_consumes(st2, name, fns[q], tab, nt, false)) { moved = true; break; }
    }
}

// ★★★★ **전부 옮겼으면 완결된 것이다** (2026-08-15, 소유자 결정 ②A).
//   `report` 가 거짓이면 *"흐름 끝에 살아 있다"* 를 **말하지 않는다**. 부르는 쪽이 그 집합의
//   `owned` 필드를 **하나도 빠짐없이** 옮겼다는 것을 이미 셌을 때만 거짓이 된다 — 그때 집합은
//   껍데기이고, 껍데기를 자동 해제하는 것은 아무것도 삼키지 않는다.
//   ☞ **부분** 이동은 여전히 오류다(아래 `E-OWN-PARTIAL`) — 하나만 옮기고 나머지를 잊는 것이
//     정확히 이 규율이 막으려는 것이기 때문이다.
static ck_own_state_t ck_own_linear_r(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *body,
                          proven_u8str_view_t name, proven_u8str_view_t fld,
                          proven_u8str_view_t ty, proven_u32 decl_line,
                          proven_size_t from, const low_opinfo_t *tab, proven_size_t nt, bool report) {
    bool diverges = false;
    g_own_ld = 0;
    proven_u8str_view_t save_ty = g_own_ty; g_own_ty = report ? ty : (proven_u8str_view_t){ 0 };
    g_own_mline = 0;
    ck_own_state_t st = ck_own_flow(out, pr, (const low_cst_t **)(body->kids + from), body->nkids - from,
                                    name, fld, tab, nt, OWN_LIVE, decl_line, &diverges);
    g_own_ty = save_ty;
    // 흐름 끝에서 **live** 로 남았다 = 그 출구에서의 **자동 해제**. `return 0`(값을 안 넘기는 발산)도
    //   포함이다 — h 를 소비하지 않고 나가면 return 직전에 h 가 자동 drop 된다. 그 자체는 옳다(해제는
    //   실패 안 함) — 실패할 수 있다고 이 프로그램이 스스로 선언한 타입이 아니라면. (`return h` 는 소비 →
    //   CONSUMED 라 여기 안 온다.)  (void)diverges;
    (void)diverges;
    if (report && st == OWN_LIVE && ty.size && ck_type_needs_completion(pr, ty))
        emit(out, "E-OWN-INCOMPLETE",
             "this value is dropped automatically at the end of scope — but the program itself "
             "declares an op that takes this type `owned` BY VALUE and returns a `result`: "
             "finishing it CAN FAIL. An automatic drop is a RELEASE (total, non-suspending), and "
             "it has nowhere to hand you that failure — it would SWALLOW it. A fallible finish "
             "(flush/commit/close) is a COMPLETION and must be EXPLICIT: call it and handle the "
             "`result`. If you really mean to discard the value and its failure, say so with "
             "`drop`. RFC-0058",
             decl_line);
    return st;
}
static ck_own_state_t ck_own_linear(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *body,
                          proven_u8str_view_t name, proven_u8str_view_t fld,
                          proven_u8str_view_t ty, proven_u32 decl_line,
                          proven_size_t from, const low_opinfo_t *tab, proven_size_t nt) {
    return ck_own_linear_r(out, pr, body, name, fld, ty, decl_line, from, tab, nt, true);
}

// ★★★ RFC-0150 §6.0.6 (2026-10-24) — **스스로를 품는 마디의 소유** (소유자: 나무 머리 + 마디 + 길 1 · «적어서 없앤다»).
//   마디 `struct node do … left option (owned node) . end .` 는 얼로케이터 바이트에 산다. 그 바이트를 돌려주는 것은
//   `drop n. use al. .` 하나뿐이므로, 마디는 **완결이 필요한 값**처럼 다룬다(정본 §8.5 (4)(5)):
//     · `owned node` · `option (owned node)` 를 버리거나(블록 끝 · 이른 return) 덮어쓰면 E-OWN-INCOMPLETE
//     · 자식 칸이 든 마디를 돌려주면 E-OWN-NODE-KIDS · 칸을 옮겨 낸 마디를 통째로 옮기면 E-OWN-PARTIAL
//     · `ref node` 에서 자식을 가져가면 E-OWN-NODE-REF · `mut_ref node` 는 끝나기 전에 돌려놓아야 한다
//     · 얼로케이터 없는 `drop` 은 E-DROP-USE
//   흐름은 ck_own_flow 그대로이고, 마디 모드(g_own_node)가 위의 문장들을 더 본다. 다른 소유 값은 그대로다.
bool ck_has_word(const low_cst_t *n, const char *w) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) return veq(n->tok.lex, w);
    if (n->kind != LOW_CST_GROUP && n->kind != LOW_CST_FORM) return false;
    for (proven_size_t i = 0; i < n->nkids; i++) if (ck_has_word(n->kids[i], w)) return true;
    return false;
}
static void ck_flat_words(const low_cst_t *n, proven_u8str_view_t *w, proven_size_t *nw, proven_size_t cap) {
    if (!n) return;
    if (n->kind == LOW_CST_ATOM) { if (*nw < cap) w[*nw] = n->tok.lex; (*nw)++; return; }
    if (n->kind != LOW_CST_GROUP && n->kind != LOW_CST_FORM) return;
    for (proven_size_t i = 0; i < n->nkids; i++) ck_flat_words(n->kids[i], w, nw, cap);
}
// 구조체 S 의 스스로를 품는 칸 이름들(없으면 0 — S 는 마디가 아니다)
static proven_size_t ck_node_fields(const low_parse_result_t *pr, proven_u8str_view_t S, proven_u8str_view_t *outn, proven_size_t cap) {
    proven_size_t n = 0;
    if (!S.size) return 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT) continue;
        if (!ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, S)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fl = blk->kids[q];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !ck_atom(fl->kids[0])) continue;
            proven_u8str_view_t w[6]; proven_size_t nw = 0;
            for (proven_size_t z = 1; z < fl->nkids; z++) ck_flat_words(fl->kids[z], w, &nw, 6);
            if (nw == 3 && veq(w[0], "option") && veq(w[1], "owned") && proven_u8str_view_eq(w[2], S)) { if (n < cap) outn[n] = fl->kids[0]->tok.lex; n++; }
        }
        break;
    }
    return n;
}
// 타입 낱말들 → 마디의 종류(0 = 마디가 아니다). S 에 마디 구조체 이름을 적는다.
static int ck_node_kind_of(const low_parse_result_t *pr, const proven_u8str_view_t *w, proven_size_t nw, proven_u8str_view_t *S) {
    proven_size_t z = 0;
    while (z < nw && veq(w[z], "mut")) z++;
    int k = 0;
    if (z + 2 == nw && veq(w[z], "owned")) k = 1;
    else if (z + 3 == nw && veq(w[z], "option") && veq(w[z + 1], "owned")) k = 2;
    else if (z + 2 == nw && veq(w[z], "ref")) k = 3;
    else if (z + 2 == nw && veq(w[z], "mut_ref")) k = 4;
    if (!k) return 0;
    proven_u8str_view_t nm = w[nw - 1], fn[1];
    if (!ck_node_fields(pr, nm, fn, 1)) return 0;
    *S = nm;
    return k;
}
static void ck_node_place(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t **kids, proven_size_t nk,
                          proven_u8str_view_t name, proven_u8str_view_t S, int kind, proven_u32 line,
                          const low_opinfo_t *tab, proven_size_t nt) {
    bool dv;
    proven_u8str_view_t nofld = { .ptr = NULL, .size = 0 };
    g_own_node = true; g_node_kind = kind; g_node_ref_told = false;
    if (kind == 1 || kind == 2) {
        g_own_ld = 0;
        g_own_mline = 0;
        ck_own_state_t st = ck_own_flow(out, pr, kids, nk, name, nofld, tab, nt, OWN_LIVE, line, &dv);
        if (st == OWN_LIVE && !dv)
            emit(out, "E-OWN-INCOMPLETE",
                 "this self-owning node (or an option holding one) is still owned when its scope ends — its bytes would "
                 "never go back to the allocator. Move it on (return it, put it in a field, pass it `owned`) or give it "
                 "back with `drop n. use al. .` (RFC-0150 §6.0.6 · canon §8.5 (5))", line);
    }
    if (kind != 2) {
        const proven_size_t nf = ck_node_fields(pr, S, NULL, 0);
        LOW_TABLE(proven_u8str_view_t, fn, nf); (void)ck_node_fields(pr, S, fn, nf);
        for (proven_size_t q = 0; q < nf; q++) {
            g_own_ld = 0; g_node_ref_told = false;
            g_own_mline = 0;
            ck_own_state_t st = ck_own_flow(out, pr, kids, nk, name, fn[q], tab, nt, OWN_LIVE, line, &dv);
            if (kind == 4 && st == OWN_CONSUMED && !dv)
                emit(out, "E-OWN-NODE-REF",
                     "a child was taken out of a node that is only BORROWED (`mut_ref`) and not put back before the op "
                     "ends — the owner would find a hole. Put it back with `set field n. left . …` (RFC-0150 §6.0.6)", line);
        }
    }
    g_own_node = false; g_node_kind = 0;
}
static void ck_node_block(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *blk,
                          const low_opinfo_t *tab, proven_size_t nt);
static void ck_node_nested(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *n,
                           const low_opinfo_t *tab, proven_size_t nt) {
    if (!n || n->kind == LOW_CST_ATOM) return;
    if (n->kind == LOW_CST_BLOCK) { ck_node_block(out, pr, n, tab, nt); return; }
    for (proven_size_t i = 0; i < n->nkids; i++) ck_node_nested(out, pr, n->kids[i], tab, nt);
}
static void ck_node_block(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *blk,
                          const low_opinfo_t *tab, proven_size_t nt) {
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *d = blk->kids[i];
        if (d->kind == LOW_CST_FORM && d->nkids >= 3 && ck_atom(d->kids[0]) &&
            (d->kids[0]->tok.kw == LOW_KW_VAR || d->kids[0]->tok.kw == LOW_KW_LET) && ck_atom(d->kids[1])) {
            proven_u8str_view_t w[8]; proven_size_t nw = 0;
            for (proven_size_t z = 2; z < d->nkids; z++) {
                if (ck_atom(d->kids[z]) && (d->kids[z]->tok.kw == LOW_KW_BE || veq(d->kids[z]->tok.lex, "using"))) break;
                ck_flat_words(d->kids[z], w, &nw, 8);
            }
            proven_u8str_view_t S = { 0 };
            int k = nw <= 8 ? ck_node_kind_of(pr, w, nw, &S) : 0;
            if (k) ck_node_place(out, pr, (const low_cst_t **)(blk->kids + i + 1), blk->nkids - i - 1, d->kids[1]->tok.lex, S, k,
                                 d->kids[0]->tok.line, tab, nt);
        }
        ck_node_nested(out, pr, d, tab, nt);
    }
}
static void ck_nodes(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *f,
                     const low_opinfo_t *tab, proven_size_t nt) {
    const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids - 1] : NULL;
    if (!body) return;
    low_op_header_t h = low_op_header(f);
    for (proven_size_t i = 0; i < h.np; i++) {
        proven_u8str_view_t w[8]; proven_size_t nw = 0;
        for (proven_size_t z = h.p[i].ts; z < f->nkids; z++) {
            const low_cst_t *k = f->kids[z];
            if (k->kind == LOW_CST_BLOCK) break;
            if (ck_atom(k) && low_is_clause_word(k->tok.lex)) break;
            ck_flat_words(k, w, &nw, 8);
        }
        proven_u8str_view_t S = { 0 };
        int k = nw <= 8 ? ck_node_kind_of(pr, w, nw, &S) : 0;
        if (k) ck_node_place(out, pr, (const low_cst_t **)body->kids, body->nkids, h.p[i].name, S, k, f->kids[0]->tok.line, tab, nt);
    }
    ck_node_block(out, pr, body, tab, nt);
}
static bool ck_is_node_type(const low_parse_result_t *pr, proven_u8str_view_t ty) {
    proven_u8str_view_t fn[1];
    return ty.size && ck_node_fields(pr, ty, fn, 1) > 0;
}

void ck_ownership(low_check_result_t *out, const low_parse_result_t *pr, const low_cst_t *f,
                         const low_opinfo_t *tab, proven_size_t nt) {
    const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
                              ? f->kids[f->nkids - 1] : NULL;
    if (!body) return;

    // ★ **값으로 받은 소유도 소유다.** `input h owned T .` 는 책임의 이전이다.
    //   지역 변수만 보면 **경계에서 새는** 선형성이 된다(교훈 1).
    //
    //   ★★ 전엔 이 자리가 **자기만의 `input` 스캐너**를 갖고 있었다 — 절을 자르고, `owned` 를
    //     찾고, 타입 낱말을 골랐다. 그리고 **여섯 소비자가 각자** 그랬다. 그 여섯이 조금씩
    //     다르게 틀렸고, actor 핸들러의 `input` 절은 **통째로 버려졌다**(그런데 `--check` 는
    //     초록불이었고 실행하면 **산술을 탓했다**).
    //   이제 `low_op_header()` 가 **유일한 답**이다(DECISION-0015).
    low_op_header_t h = low_op_header(f);
    if (h.too_many)
        emit(out, "E-IR-ARITY",
             "this op declares more parameters than the tool can carry a header for — refusing is "
             "the honest answer (a silently dropped parameter is a silently wrong program)",
             f->kids[0]->tok.line);
    ck_nodes(out, pr, f, tab, nt);   // ★ RFC-0150 §6.0.6 — 스스로를 품는 마디는 저쪽이 맡는다
    for (proven_size_t i = 0; i < h.np; i++) {
        if (!h.p[i].is_owned) continue;
        proven_u8str_view_t ty = (h.p[i].core < h.p[i].te && f->kids[h.p[i].core]->kind == LOW_CST_ATOM)
                                   ? f->kids[h.p[i].core]->tok.lex   // ★ 타입의 **알맹이**
                                   : (proven_u8str_view_t){ .ptr = NULL, .size = 0 };
        if (ck_is_node_type(pr, ty)) continue;
        proven_u8str_view_t nofld = { .ptr = NULL, .size = 0 };
        // ★ 필드를 **먼저** 센다(2026-08-15): 전부 옮겼는지 알아야 집합에 대해 말할지 정할 수 있다.
        const proven_size_t nfn0 = ck_struct_owned_fields(pr, ty, NULL, 0);
        LOW_TABLE(proven_u8str_view_t, fns0, nfn0); (void)ck_struct_owned_fields(pr, ty, fns0, nfn0);
        proven_size_t nmoved0 = 0;
        LOW_TABLE(bool, fst, nfn0);
        for (proven_size_t q = 0; q < nfn0; q++) {
            fst[q] = ck_own_linear(out, pr, body, h.p[i].name, fns0[q], ty,
                                   f->kids[0]->tok.line, 0, tab, nt) == OWN_CONSUMED;
            if (fst[q]) nmoved0++;
        }
        bool all_fields_moved = (nfn0 > 0 && nmoved0 == nfn0);
        ck_own_state_t base_st =
            ck_own_linear_r(out, pr, body, h.p[i].name, nofld, ty, f->kids[0]->tok.line, 0, tab, nt,
                            !all_fields_moved);
        // ★★★ **필드 단위 부분 이동**(RFC-0044 §9.1 OS3/OS4) — 이 소유 값이 아핀 필드를 가진
        //   구조체면 `p.a` 각각을 **따로** 추적한다. 한 필드를 옮기면 그 필드만 consumed 가 되고
        //   (partial), 다시 쓰면 use-after-move 로 잡힌다. 나머지 필드는 그대로 산다.
        //   ★ PM2(객체는 부분이동 금지)는 지금 **무의미**하다 — 전체-객체 drop op 이 아직 없다
        //     (destructor 선언은 거절된다) ⇒ 모든 집합이 plain 이라 PM1 이 보편 적용된다.
        {
            ck_borrow_after_move(out, body, h.p[i].name, fns0, nfn0, tab, nt);   // ★ 빌림 vs 이동/필드이동
            bool any_field_moved = false;
            for (proven_size_t q = 0; q < nfn0; q++) if (fst[q]) any_field_moved = true;
            // ★★★ **OS1 — 집합의 파생 상태**(RFC-0044 §9.1). 필드를 하나라도 옮겼으면 그 집합은
            //   **partial** 이다. partial 인 집합을 **통째로** 옮기면 이미 떠난 필드까지 넘기는
            //   셈이라 **이중 소유**가 된다 — 받는 쪽은 구멍 난 집합을 온전한 것으로 안다.
            //   ⇒ 필드 이동과 전체 이동이 **둘 다 일어나면** 거절한다(보수적·흐름 무관).
            //   ★ 반대 순서(전체 먼저·필드 나중)는 기반 흐름이 이미 E-OWN-MOVED 로 잡는다.
            if (any_field_moved && base_st == OWN_CONSUMED)
                emit(out, "E-OWN-PARTIAL",
                     "this aggregate is PARTIALLY MOVED — one of its `owned` fields was moved out — "
                     "and then the WHOLE aggregate is moved as well. The receiver would believe it "
                     "owns every field, including the one that already left: that is DOUBLE "
                     "OWNERSHIP (RFC-0044 §9.1 OS1 — a partially moved place is not whole-live and "
                     "cannot be consumed as a whole). Move the remaining fields individually, or do "
                     "not move the fields out if you mean to hand over the whole thing",
                     f->kids[0]->tok.line);
        }
    }

    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *d = body->kids[i];
        // ★★★★ **낱말을 빼면 책임도 빠진다** (2026-08-15, 소유자 결정 ①A).
        //   여기까지 규율은 *"자원은 완결해야 한다"* 가 아니라 *"자원이라고 **적은** 것은 완결해야
        //   한다"* 였다: `var f be files.handle …` 는 `owned` 한 낱말이 없다는 이유로 아무 말도
        //   듣지 않았고, 파일은 조용히 샜다. **잊기 가장 쉬운 낱말이 곧 안전장치**였던 셈이다.
        //   ⇒ 완결필요 타입을 맨 이름으로 묶으면 **적으라고 요구한다**. 추론해서 숨기지 않는 이유:
        //     소유는 비용이고, 이 언어가 파는 것은 **비용이 보이는 것**이다(P2).
        //   ★ 좁게: 선언의 **알맹이 낱말 하나**가 완결필요 타입일 때만 문다. `option handle` 이나
        //     `result void file_error` 는 아직 자원이 아니다(풀어야 자원이 나온다).
        if (!ck_is_owned_decl(d) && d->kind == LOW_CST_FORM && d->nkids >= 3 &&
            d->kids[0]->kind == LOW_CST_ATOM &&
            (d->kids[0]->tok.kw == LOW_KW_VAR || d->kids[0]->tok.kw == LOW_KW_LET) &&
            d->kids[2]->kind == LOW_CST_ATOM && d->kids[2]->tok.kw == LOW_KW_NONE &&
            !veq(d->kids[2]->tok.lex, "mut") && !veq(d->kids[2]->tok.lex, "ref") &&
            !veq(d->kids[2]->tok.lex, "mut_ref") &&
            (d->nkids == 3 || (d->kids[3]->kind == LOW_CST_ATOM && d->kids[3]->tok.kw == LOW_KW_BE)) &&
            ck_type_needs_completion(pr, d->kids[2]->tok.lex))
            emit(out, "E-OWN-BARE",
                 "this binds a value whose completion CAN FAIL, but the binding does not say "
                 "`owned` — and without that word nothing requires you to complete it. The type "
                 "already knows it is a resource (some op takes it `owned` and returns a `result`), "
                 "so the tool could infer this silently; it refuses to, because ownership is a COST "
                 "and this language sells costs you can see. Write `owned` and the compiler will "
                 "hold you to it; if you truly mean to let it go, take it `owned` and `drop` it. "
                 "RFC-0058",
                 d->kids[0]->tok.line);
        if (!ck_is_owned_decl(d)) continue;
        proven_u8str_view_t ty = { .ptr = NULL, .size = 0 };
        for (proven_size_t j = 2; j < d->nkids; j++)
            if (d->kids[j]->kind == LOW_CST_ATOM && veq(d->kids[j]->tok.lex, "owned") &&
                j + 1 < d->nkids && d->kids[j + 1]->kind == LOW_CST_ATOM)
                { ty = d->kids[j + 1]->tok.lex; break; }
        proven_u8str_view_t nofld2 = { .ptr = NULL, .size = 0 };
        if (ck_is_node_type(pr, ty)) continue;
        (void)ck_own_linear(out, pr, body, d->kids[1]->tok.lex, nofld2, ty,
                            d->kids[0]->tok.line, i + 1, tab, nt);
    }
}


// ★★ **`let` 은 불변이다.** 그전엔 `let x be u8 5 . set x 7 .` 이 **그냥 통과했다** —
//   즉 `let` 과 `var` 는 **완전한 동의어**였고, SPEC-002 §2.5 는 동의어를 금지한다.
//   두 낱말이 하나의 뜻을 가지면 어휘만 늘고 뜻은 안 는다. 이제 **두 낱말이 두 뜻을 갖는다.**
//   (그리고 이건 공짜가 아니다: 불변 바인딩은 재대입이 없으므로 **구간 분석이 사실을 잃지 않는다.**)
static void ck_immutable_block(low_check_result_t *out, const low_cst_t *blk) {
    if (!blk || blk->kind != LOW_CST_BLOCK) return;
    proven_u8str_view_t lets[64]; proven_size_t nl = 0;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *st = blk->kids[i];
        if (st->kind != LOW_CST_FORM || !st->nkids || st->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = st->kids[0]->tok.kw;
        if (kw == LOW_KW_LET && st->nkids >= 2 && st->kids[1]->kind == LOW_CST_ATOM && nl < 64)
            lets[nl++] = st->kids[1]->tok.lex;
        else if (kw == LOW_KW_SET && st->nkids >= 2 && st->kids[1]->kind == LOW_CST_ATOM) {
            for (proven_size_t j = 0; j < nl; j++)
                if (proven_u8str_view_eq(lets[j], st->kids[1]->tok.lex))
                    emit(out, "E-IMMUTABLE",
                         "this binding was made with `let`, which is IMMUTABLE — `set` cannot "
                         "reassign it. Until now `let` and `var` meant exactly the same thing "
                         "(two spellings, one meaning — and Lowent forbids synonyms). "
                         "Use `var` if you mean to reassign it",
                         st->kids[0]->tok.line);
        }
        for (proven_size_t j = 0; j < st->nkids; j++)
            if (st->kids[j]->kind == LOW_CST_BLOCK) ck_immutable_block(out, st->kids[j]);
    }
}
// ★★ **모듈 `let` 도 불변이다** — 당연하다. 그런데 `set LIMIT 5 .` 이
//   **"없는 이름"**(E-IR-UNDEF) 이라고 나왔다. **있는 이름인데.** 오진이다(교훈 5).
//   사용자는 오타를 찾으러 간다. 없는 오타를.
static void ck_module_const_set(low_check_result_t *out, const low_parse_result_t *pr,
                                const low_cst_t *blk) {
    if (!blk || blk->kind != LOW_CST_BLOCK) return;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *st = blk->kids[i];
        for (proven_size_t j = 0; j < st->nkids; j++)
            if (st->kids[j]->kind == LOW_CST_BLOCK) ck_module_const_set(out, pr, st->kids[j]);
        if (st->kind != LOW_CST_FORM || st->nkids < 2 || st->kids[0]->kind != LOW_CST_ATOM) continue;
        if (st->kids[0]->tok.kw != LOW_KW_SET || st->kids[1]->kind != LOW_CST_ATOM) continue;
        for (proven_size_t q = 0; q < pr->nforms; q++) {
            const low_cst_t *g = pr->forms[q];
            if (g->kind != LOW_CST_FORM || g->nkids < 2 || g->kids[0]->kind != LOW_CST_ATOM) continue;
            if (g->kids[0]->tok.kw != LOW_KW_LET || g->kids[1]->kind != LOW_CST_ATOM) continue;
            if (!proven_u8str_view_eq(g->kids[1]->tok.lex, st->kids[1]->tok.lex)) continue;
            emit(out, "E-IMMUTABLE",
                 "this is a module-level `let` — a NAMED CONSTANT. It is not a variable and it "
                 "cannot be assigned. (Its value is folded into the code at every use, so there "
                 "is nothing there to assign to.) A mutable module-level `var` is a MUTABLE GLOBAL: "
                 "RFC-0029 allows one, but only with the harms removed (escape-safe, a visible "
                 "`state` effect, a concurrency gate) — and none of that is enforced yet",
                 st->kids[0]->tok.line);
        }
    }
}
void ck_immutable(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids) continue;
        for (proven_size_t j = 0; j < f->nkids; j++)
            if (f->kids[j]->kind == LOW_CST_BLOCK) {
                ck_immutable_block(out, f->kids[j]);
                ck_module_const_set(out, pr, f->kids[j]);
            }
    }
}

// ★★ **`guard` 의 else 는 반드시 *나가야* 한다** (SPEC-002 D6).
//
//   ★ 용어: 명세는 이것을 **"발산(diverge)"** 이라 불렀다. 그건 타입 이론의 낱말이다(⊥ — 이
//     식은 정상적으로 돌아오지 않는다). **이 언어의 원칙에 안 맞는다**: 어휘는 작고 **쉬워야**
//     한다(P6). "발산" 은 **무엇이 잘못됐는지 말하지 않는다.**
//     결함의 이름은 **"떨어졌다(fall through)"** 다: else 가 나가지 않고 **그냥 아래로 떨어졌고**,
//     그러면 guard 뒤의 코드가 조건이 참이라고 **잘못 믿는다.** 그래서 `E-GUARD-FALLTHROUGH` 다.
//   명세가 그렇게 적어 두고 **강제하지 않았다.** 그래서 `guard` 는 사실상 `if not` 의
//   **동의어**였다 — §2.5 위반이고, 교훈 1(믿는 코드 + 강제하지 않는 코드)이다.
//   강제하면 `guard` 가 **진짜 다른 뜻**을 갖는다: **실패 경로를 먼저 갈라낸다.**
//   그래야 본문이 "여기서부터는 조건이 참이다" 를 **문법적으로** 보장받는다.
// ★ `else` 의 짐은 **블록일 수도, 그냥 나가는 form 일 수도** 있다:
//     guard C . else do return X . end     ← 블록
//     guard C . else return X .            ← 바로 발산 (D6 이 "발산-form" 이라 부른 그것)
//   둘 다 받아야 한다. 한쪽만 보면 멀쩡한 픽스처 일곱 개를 오진한다(실제로 그랬다).
static bool ck_leaves(const low_cst_t *nd) {   // 이 가지는 **나가는가** (return/break/continue/panic)
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) {
        low_kw_t kw = nd->tok.kw;
        return kw == LOW_KW_RETURN || kw == LOW_KW_BREAK || kw == LOW_KW_CONTINUE ||
               veq(nd->tok.lex, "panic");
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_leaves(nd->kids[i])) return true;
    return false;
}
// ★★ **정규화 층이 이미 붙여 놨다** (DECISION-0015): `else` 는 이제 guard 의 **마지막 자식**이다.
//   전엔 이 함수가 형제를 앞으로 훑으며 재조립했다 — 그리고 **여섯 소비자가 각자** 그랬다.
//   그 훑기가 세 번 틀렸다(블록으로 싸인 else · 몇 칸 뒤로 밀린 else · 맨 발산 form).
//   이제 **읽기만** 한다.
static void ck_guard_block(low_check_result_t *out, const low_cst_t *blk) {
    if (!blk || blk->kind != LOW_CST_BLOCK) return;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *st = blk->kids[i];
        for (proven_size_t j = 0; j < st->nkids; j++)
            if (st->kids[j]->kind == LOW_CST_BLOCK) ck_guard_block(out, st->kids[j]);
        if (st->kind != LOW_CST_FORM || !st->nkids || st->kids[0]->kind != LOW_CST_ATOM) continue;
        if (st->kids[0]->tok.kw != LOW_KW_GUARD) continue;
        const low_cst_t *eb = (st->nkids >= 2) ? st->kids[st->nkids - 1] : NULL;
        if (eb && !(eb->kind == LOW_CST_FORM && eb->nkids && eb->kids[0]->kind == LOW_CST_ATOM &&
                    eb->kids[0]->tok.kw == LOW_KW_ELSE)) eb = NULL;
        if (!ck_leaves(eb) && st->kids[0]->synth)          // RFC-0135 S1 — 바인딩 `else` 에서 온 guard
            emit(out, "E-GUARD-FALLTHROUGH",
                 "this binding's `else` FALLS THROUGH — it must LEAVE (`return` / `break` / `continue` / `panic`). "
                 "After the binding the name holds the value taken out of the option/result; if `else` came back "
                 "down there would be nothing to hold (RFC-0135 §4.2)", eb ? eb->kids[0]->tok.line : st->kids[0]->tok.line);
        else if (!ck_leaves(eb))
            emit(out, "E-GUARD-FALLTHROUGH",
                 "this `guard`'s `else` FALLS THROUGH — it must LEAVE (`return` / `break` / "
                 "`continue` / `panic`). If it falls through, the code AFTER the guard wrongly "
                 "believes the condition holds. Leaving is the WHOLE point of `guard`: it is what "
                 "lets the rest of the op assume the condition. (The language always said so and "
                 "nothing enforced it — which made `guard` an exact synonym of `if not`.) "
                 "If you do not mean to leave, write `if`",
                 st->kids[0]->tok.line);
    }
}

void ck_guard_diverges(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM) continue;
        for (proven_size_t j = 0; j < f->nkids; j++)
            if (f->kids[j]->kind == LOW_CST_BLOCK) ck_guard_block(out, f->kids[j]);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **안전지대 앵커** (RFC-0065) — 최상위 선언은 **열 0** 에서 시작한다.
//
//   최상위는 **선언 form 만** 담는다(RFC-0046). 그 머리가 열 0 이면, 프로그램의 **안전지대**
//   (모든 것이 초기화되는 바깥 섬)의 경계가 **정규식 한 줄**로 잡힌다 — 위로 스캔은 시작,
//   다음 열-0 머리 직전은 끝. 에디터·AI 가 파일을 **파싱하지 않고** 의미 단위로 자른다.
//
//   ★ **오류가 아니라 경고다.** 열-0 은 **표현이지 의미가 아니다**(같은 나무·같은 def 해시).
//     표현 위반을 컴파일 오류로 만들면 의미와 표현을 섞는 것이다 — 서식기가 보장한다(gofmt).
void ck_col0(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        // 최상위 **선언** 머리만 본다(수식자는 이미 벗겨져 안쪽 머리에 붙는다).
        bool is_decl = kw == LOW_KW_MODULE || kw == LOW_KW_STRUCT || kw == LOW_KW_ENUM ||
                       kw == LOW_KW_FN || kw == LOW_KW_PROC || kw == LOW_KW_ACTOR ||
                       kw == LOW_KW_TRAIT;
        if (!is_decl) continue;
        // col 은 1-based. 열 0(첫 칸)은 col == 1. **form 노드의 col** 을 본다 —
        //   수식자 벗기기가 바깥 수식자의 위치를 여기 물려주기 때문이다.
        proven_u32 col = f->col ? f->col : f->kids[0]->tok.col;
        if (col != 1)
            warn(out, "W-COL0",
                 "a top-level declaration does not start at column 0. The top level is the safe "
                 "zone — the outer island where everything is initialised — and a column-0 head "
                 "lets an editor or an AI find a declaration's bounds with ONE regex, scanning up "
                 "and down, WITHOUT parsing the file (RFC-0065). This is a WARNING, not an error: "
                 "column 0 is presentation, not meaning (same tree, same def hash). Run `--fmt`",
                 f->kids[0]->tok.line);
    }
}

// ★★★ RFC-0057 후속 — **호출 인자를 통한 세탁(laundering)을 막는다** (2026-07-22).
//
//   `fn`/공유 slice 의 "읽기 전용" 보증은 **직접** 쓰기(`set (index s …)`)에 대해서만
//   강제됐다(E-TYPE-MUT · E-EFFECT-PURITY). 그런데 그 s 를 **다른 op 의 `mut` 파라미터로 넘기면**
//   그 op 이 대신 써 준다 — 호출 지점에서 아무도 "이 인자가 정말 쓸 수 있는 장소인가" 를 안 봤다:
//
//       proc writer input s mut slice u8 . . output u8 . effects none . do set (index s 0) 99 . … end
//       fn sneaky input s slice u8 .        output u8 . effects none . do return writer s .    end
//                          ↑ 읽기 전용                                              ↑ mut 로 세탁된다
//
//   ⇒ **규칙(호출 지점):** 피호출자의 `mut`/`owned`/`mut_ref` 파라미터에 묶이는 인자는
//     **가변 장소(mutable place)** 여야 한다. `sneaky` 의 `s` 처럼 **공유(비-mut·비-owned)
//     파라미터**를 그 자리에 넘기면 거절한다.
//
//   ★ **왜 타입검사가 아니라 여기인가:** low_typecheck 의 `ty_t.is_mut` 는 **타입**의 mut 한정만
//     담는다 — `var b str_buf`(가변 장소지만 타입은 그냥 str_buf)와 공유 파라미터를 구별 못 한다.
//     바인딩의 **종류**(var/let/param mut/공유)는 여기 소유·빌림 패스만 정확히 안다.
//
//   ★★ **가변 장소(mutable place)의 정확한 술어** — 이제 두 좁힘을 모두 닫는다:
//     ① 인자가 **맨 이름**뿐 아니라 `ref X`/`mut_ref X`/`subslice X …`/`index X …` 로 감싼 식도
//        본다. `mut_ref X` = 가변 · `ref X` = 읽기 전용(거절) · `subslice`/`index` 는 X(kids[1])의
//        가변성으로 재귀한다. 그 밖의 form·리터럴은 보수적으로 통과시킨다(오탐 회피).
//     ② **지역 바인딩의 종류로 판정한다:** `var` = 항상 가변 장소 · `let` = **선언 타입 낱말**에
//        `mut`/`mut_ref` 가 있을 때만 가변(`let x mut slice u8`·`let r mut_ref pt` = 가변,
//        `let r ref pt`·`let x slice u8` = 읽기 전용). 파라미터는 `mut`/`owned`/`mut_ref` 만 가변.
//   ★★★ **왜 별도 코드(E-TYPE-ARGMUT)이고 nest 게이트에서 걸러지는가:** 호출 탐지는 괄호에
//        의존하므로 이 검사는 **정규화된 나무**에서만 운다 — `--flat`(정규화 생략)은 호출을 못 본다.
//        이는 nest 게이트가 단형화에 대해 이미 용인하는 **같은 한계**다(golden.sh 가 vm_generic
//        등을 뺀다: "--flat 은 단형화를 못 한다"). 그래서 **똑같이** 해소한다: 진단을 고유 코드
//        `E-TYPE-ARGMUT` 로 분리하고, nest 게이트의 flat↔tree 진단 대조에서 그 코드만 양쪽에서
//        걸러낸다 — 대신 아래 전용 게이트가 이 검사가 여전히 우는지 단언한다(조용히 죽을 수 없다).
bool ck_param_mutq(const low_cst_t *f, const low_op_header_t *h, proven_size_t q) {
    if (q >= h->np) return false;
    if (h->p[q].is_mut || h->p[q].is_owned) return true;
    for (proven_size_t z = h->p[q].ts; z < h->p[q].te; z++)
        if (f->kids[z]->kind == LOW_CST_ATOM && veq(f->kids[z]->tok.lex, "mut_ref")) return true;
    return false;
}



// 본체의 지역 `var`/`let` 바인딩을 모은다. **판정(위 좁힘 ②):** `var` 는 타입과 무관하게 항상
//   가변 장소다. `let` 은 **선언 타입 낱말**(이름과 `be` 사이)에 `mut`/`mut_ref` 가 있을 때만
//   가변이다 — `let x slice u8`(mut 없음) 은 읽기 전용, `let x mut slice u8`/`let r mut_ref pt` 는 가변.
void ck_collect_binds(const low_cst_t *nd, ck_bind_t *b, proven_size_t *nb, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        (nd->kids[0]->tok.kw == LOW_KW_VAR || nd->kids[0]->tok.kw == LOW_KW_LET) &&
        nd->kids[1]->kind == LOW_CST_ATOM && *nb < cap) {
        bool mut_place, ro_bytes = false;
        if (nd->kids[0]->tok.kw == LOW_KW_VAR) {
            mut_place = true;                                     // `var` — 가변 장소(다시 묶을 수 있다)
            // ★★★ W-20261105-2304 (소유자 «거부하기로 바꿈») — **`mut` 없는 슬라이스를 담은 `var` 는 칸을 쓸 자리가 아니다.**
            //   `var s slice u8 p. .` 의 `set idx s. 0 . 1 .` 은 E-TYPE-MUT 로 거절했는데, 같은 s 를 `mut slice` 입력에 넘기는 것은
            //   받았다 — 불린 op 이 부른 쪽의 읽기 전용 바이트(읽기 입력 · 문자열 리터럴)에 썼다. 리터럴이면 VM 은 다른 자리의 같은
            //   리터럴까지 바뀌었고(120) 네이티브는 아니었다(97). 정본 §6.2.6(7b): 쓸 수 없는 슬라이스를 다시 묶은 새 이름은 같은
            //   저장소다. ⇒ 타입 낱말이 `slice` · `view` 이고 `mut` 이 없으면 그 바이트는 쓸 자리가 아니다(ro_bytes — `lit array` 나열은 틀 안
            //   칸이라 그대로). 이름은 여전히 가변 장소다 — `set s. …` 로 다시 묶고 `mut_ref s` 로 빌려줄 수 있다.
            //   겹침 검사 건너뛰기의 «리터럴은 쓰는 조각과 겹칠 수 없다» 가 이것에 기댄다(low_ir_stmt.c ir_xwhy).
            bool sl = false, mu = false;
            for (proven_size_t z = 2; z < nd->nkids; z++) {
                const low_cst_t *k = nd->kids[z];
                if (k->kind != LOW_CST_ATOM) break;
                if (k->tok.kw == LOW_KW_BE) break;
                if (veq(k->tok.lex, "mut") || veq(k->tok.lex, "mut_ref")) mu = true;
                if (veq(k->tok.lex, "slice") || veq(k->tok.lex, "view")) { sl = true; break; }
                if (veq(k->tok.lex, "lit") || veq(k->tok.lex, "array")) break;
            }
            ro_bytes = sl && !mu;
        } else {
            mut_place = false;                                    // `let` — 타입에 mut/mut_ref 가 있어야
            for (proven_size_t z = 2; z < nd->nkids; z++) {
                const low_cst_t *k = nd->kids[z];
                if (k->kind != LOW_CST_ATOM) continue;
                if (k->tok.kw == LOW_KW_BE) break;                // 타입 낱말은 이름과 `be` 사이만
                if (veq(k->tok.lex, "mut") || veq(k->tok.lex, "mut_ref")) { mut_place = true; break; }
            }
        }
        b[*nb].name = nd->kids[1]->tok.lex; b[*nb].ro_bytes = ro_bytes; b[(*nb)++].is_mut_place = mut_place;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_collect_binds(nd->kids[i], b, nb, cap);
}

// 이름이 **확정적으로 읽기 전용 장소**인가 (가변 장소로 보이면 false — 이름공간이 평면이라
//   가림은 없지만, 혹시 겹치면 가변 쪽을 살려 오탐을 피한다).
bool ck_name_is_ro(const ck_bind_t *b, proven_size_t nb, proven_u8str_view_t nm) {
    bool found = false, any_mut = false;
    for (proven_size_t z = 0; z < nb; z++)
        if (proven_u8str_view_eq(b[z].name, nm)) { found = true; if (b[z].is_mut_place) any_mut = true; }
    return found && !any_mut;
}
// 그 이름으로 받은 슬라이스의 **바이트**가 확정적으로 읽기 전용인가 — 읽기 전용 이름이거나, 모든 묶기가 `mut` 없는 슬라이스의 `var` 다
bool ck_name_bytes_ro(const ck_bind_t *b, proven_size_t nb, proven_u8str_view_t nm) {
    bool found = false, any_w = false;
    for (proven_size_t z = 0; z < nb; z++)
        if (proven_u8str_view_eq(b[z].name, nm)) { found = true; if (b[z].is_mut_place && !b[z].ro_bytes) any_w = true; }
    return found && !any_w;
}

// ★★★ X-0082 (2026-09-30, RFC-0132 T2b-3b 를 짓다 드러남) — **레코드의 칸에 쓰려면 그 레코드가 쓸 수 있는 자리여야 한다.**
//   `set x …` 는 `let` 이면 거절했는데(`E-IMMUTABLE`), `set (field r x) …` 는 **이름만 보는 검사를 비껴갔다**: `let r` 의 칸도,
//   `mut` 아닌 매개변수의 칸도 써졌다. 레코드는 참조로 넘어가므로 순수 `fn` 이 **부른 쪽의 `let` 레코드를 바꿨다**(VM·네이티브
//   모두 같은 틀린 답이라 차등 검사도 못 봤다). 정본의 예(`input o mut outer`)가 이미 전제한 규칙이다.
//   · `set (field B …) v` — 칸 쓰기. · `set (index (field B … f) i) v` · `set (field B … f k) v` — f 가 **배열 칸**이면 레코드
//     바이트 쓰기(슬라이스 칸은 남의 바이트를 가리키므로 원소 쓰기는 그 슬라이스의 `mut` 이 정한다 — 이 검사 밖).
//   · 배열 칸을 `mut slice` 로 묶는 것도 쓰기다(`var v be mut slice u8 (field r w)`).
//   B 가 이 op 의 `let`(타입에 `mut` 없음)이면 `E-IMMUTABLE`. `mut` 아닌 **매개변수**는 지역 복사라 거절하지 않고 하강이 진입에서
//   베낀다(정본 §6.5.1 (2a) — 그 복사가 없어서 부른 쪽이 바뀌었다). 모르는 이름은 보지 않는다.
typedef struct { ck_bind_t b[256]; proven_size_t nb; const low_cst_t *f; low_op_header_t h; } rw_t;
static bool rw_is_let(const rw_t *x, proven_u8str_view_t nm) {          // 이 op 의 `let` 인가(모르는 이름 · 가변 · 매개변수는 아니다)
    bool found = false, any_mut = false;
    for (proven_size_t z = 0; z < x->nb; z++)
        if (proven_u8str_view_eq(x->b[z].name, nm)) { found = true; if (x->b[z].is_mut_place) any_mut = true; }
    if (found) return !any_mut;
    // 매개변수는 거절하지 않는다 — 값으로 받은 구조체는 이 op 의 지역 복사이고(정본 §6.5.1 (2a)), 몸이 안쪽에 쓰면
    //   하강이 진입에서 베낀다(`ir_param_written`). `mut` 매개변수는 부른 쪽의 것에 쓴다.
    return false;
}
static proven_u8str_view_t rw_base_type(const rw_t *x, proven_u8str_view_t nm) {   // 레코드의 타입 이름(첫 알맹이 낱말)
    for (proven_size_t q = 0; q < x->h.np; q++)
        if (proven_u8str_view_eq(x->h.p[q].name, nm) && x->h.p[q].core < x->f->nkids && ck_atom(x->f->kids[x->h.p[q].core]))
            return x->f->kids[x->h.p[q].core]->tok.lex;
    return (proven_u8str_view_t){ 0 };
}
static const low_cst_t *rw_unwrap(const low_cst_t *n) {
    while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    return n;
}
static proven_u8str_view_t rw_local_type(const low_cst_t *nd, proven_u8str_view_t nm) {   // 지역 `let|var nm <타입…> be` 의 알맹이
    if (!nd || nd->kind == LOW_CST_ATOM) return (proven_u8str_view_t){ 0 };
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && ck_atom(nd->kids[1]) &&
        proven_u8str_view_eq(nd->kids[1]->tok.lex, nm)) {
        for (proven_size_t z = 2; z < nd->nkids && ck_atom(nd->kids[z]) && nd->kids[z]->tok.kw != LOW_KW_BE; z++)
            if (!veq(nd->kids[z]->tok.lex, "mut") && !veq(nd->kids[z]->tok.lex, "owned") && !veq(nd->kids[z]->tok.lex, "ref") &&
                !veq(nd->kids[z]->tok.lex, "view") &&
                !veq(nd->kids[z]->tok.lex, "mut_ref")) return nd->kids[z]->tok.lex;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) { proven_u8str_view_t t = rw_local_type(nd->kids[i], nm); if (t.size) return t; }
    return (proven_u8str_view_t){ 0 };
}
static bool rw_is_array_field(const rw_t *x, proven_u8str_view_t base, proven_u8str_view_t fname) {
    proven_u8str_view_t ty = rw_base_type(x, base);
    if (!ty.size) ty = rw_local_type(x->f, base);
    return ty.size && ck_is_array_field(ty, fname);
}
static void rw_refuse(low_check_result_t *out, proven_u32 line) {
    emit(out, "E-IMMUTABLE", "this record was bound with `let`, which is IMMUTABLE — its fields (and the bytes of its array "
             "fields) cannot be written either. Use `var` if you mean to change it", line);
}
// 구조체 `ty` 의 배열 칸 `fname` 선언(`array T N`)의 T·N 낱말.
static bool ck_array_field_decl(proven_u8str_view_t ty, proven_u8str_view_t fname, const low_cst_t **t, const low_cst_t **n) {
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT ||
            !ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        for (proven_size_t j = 0; blk->kind == LOW_CST_BLOCK && j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 4 && ck_atom(fl->kids[0]) && ck_atom(fl->kids[1]) &&
                proven_u8str_view_eq(fl->kids[0]->tok.lex, fname) && veq(fl->kids[1]->tok.lex, "array")) {
                *t = fl->kids[2]; *n = fl->kids[3]; return true;
            }
        }
        return false;
    }
    return false;
}
// ★ T2b-3b — 배열 칸에 주는 **나열 리터럴**은 칸의 원소 타입·길이와 같아야 한다(번역 시점에 보인다 — 실행까지 미루지 않는다).
static void rw_field_lits(low_check_result_t *out, const low_cst_t *sf) {
    const low_cst_t *blk = sf->kids[sf->nkids - 1];
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *fl = blk->kids[j];
        if (fl->kind != LOW_CST_FORM || fl->nkids != 2 || !ck_atom(fl->kids[0])) continue;
        const low_cst_t *t = NULL, *n = NULL;
        if (!ck_array_field_decl(sf->kids[0]->tok.lex, fl->kids[0]->tok.lex, &t, &n)) continue;
        const low_cst_t *l = ck_lc_list(fl->kids[1]);
        if (!l || !ck_atom(t) || !ck_atom(n)) continue;
        bool same_t = ck_atom(l->kids[2]) && proven_u8str_view_eq(l->kids[2]->tok.lex, t->tok.lex);
        unsigned long long want = strtoull((const char *)n->tok.lex.ptr, NULL, 0), got = 0;
        if (veq(l->kids[1]->tok.lex, "array")) got = l->nkids > 3 && ck_atom(l->kids[3]) ? strtoull((const char *)l->kids[3]->tok.lex.ptr, NULL, 0) : 0;
        else if (veq(l->kids[1]->tok.lex, "slice"))
            for (proven_size_t q = 3; q < l->nkids; q++) got++;
        if (!same_t || got != want)
            emit(out, "E-TYPE-FIELD", "this list does not fit the array field — the field is `array <length> <type>` and the list "
                 "must carry the same element type and exactly that length", fl->kids[0]->tok.line);
    }
}
// `subslice` 와 `idx` 는 받은 자리를 그대로 가리킨다 — 그 받는 쪽을 따라 내려간다(RFC-0144: matrix 칸의 원소 · 줄이 이 꼴로 온다).
static const low_cst_t *rw_through_views(const low_cst_t *sv) {
    for (int hops = 0; hops < 64; hops++) {
        sv = rw_unwrap(sv);
        if (!sv || sv->kind != LOW_CST_FORM || sv->nkids < 3 || !ck_atom(sv->kids[0]) ||
            !(veq(sv->kids[0]->tok.lex, "subslice") || (veq(sv->kids[0]->tok.lex, "idx") && sv->nkids == 3))) break;
        sv = sv->kids[1];
    }
    return sv;
}
static void rw_walk(low_check_result_t *out, const rw_t *x, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK &&
        nd->kids[0]->tok.kw == LOW_KW_NONE && ck_struct_exists(nd->kids[0]->tok.lex)) rw_field_lits(out, nd);
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_SET) {
        const low_cst_t *pl = rw_unwrap(nd->kids[1]);
        proven_u32 ln = nd->kids[0]->tok.line;
        if (pl && pl->kind == LOW_CST_FORM && pl->nkids >= 3 && ck_atom(pl->kids[0])) {
            if (veq(pl->kids[0]->tok.lex, "field") && ck_atom(pl->kids[1])) {
                bool k = rw_is_let(x, pl->kids[1]->tok.lex);
                const low_cst_t *last = pl->kids[pl->nkids - 1];
                bool elem = ck_atom(last) && last->tok.kind == LOW_TOK_NUMBER;
                // 끝이 번호면 원소 쓰기 — 그 앞 칸이 배열 칸일 때만 레코드 쓰기다
                if (k && (!elem || (pl->nkids >= 4 && ck_atom(pl->kids[pl->nkids - 2]) &&
                                    rw_is_array_field(x, pl->kids[1]->tok.lex, pl->kids[pl->nkids - 2]->tok.lex))))
                    rw_refuse(out, ln);
            } else if (veq(pl->kids[0]->tok.lex, "idx")) {
                const low_cst_t *sv = rw_through_views(pl->kids[1]);
                if (sv && sv->kind == LOW_CST_FORM && sv->nkids == 3 && ck_atom(sv->kids[0]) && veq(sv->kids[0]->tok.lex, "field") &&
                    ck_atom(sv->kids[1]) && ck_atom(sv->kids[2])) {
                    bool k = rw_is_let(x, sv->kids[1]->tok.lex);
                    if (k && rw_is_array_field(x, sv->kids[1]->tok.lex, sv->kids[2]->tok.lex)) rw_refuse(out, ln);
                }
            }
        }
    }
    // `let|var v be mut slice T (field B f)` — 배열 칸을 쓸 수 있는 보기로 꺼낸다
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR)) {
        proven_size_t be = nd->nkids; bool mutw = false;
        for (proven_size_t z = 2; z < nd->nkids; z++) {
            if (ck_atom(nd->kids[z]) && nd->kids[z]->tok.kw == LOW_KW_BE) { be = z; break; }
            if (ck_atom(nd->kids[z]) && (veq(nd->kids[z]->tok.lex, "mut") || veq(nd->kids[z]->tok.lex, "mut_ref"))) mutw = true;
        }
        const low_cst_t *v = be + 2 == nd->nkids ? rw_through_views(nd->kids[be + 1]) : NULL;
        if (mutw && v && v->kind == LOW_CST_FORM && v->nkids == 3 && ck_atom(v->kids[0]) && veq(v->kids[0]->tok.lex, "field") &&
            ck_atom(v->kids[1]) && ck_atom(v->kids[2])) {
            bool k = rw_is_let(x, v->kids[1]->tok.lex);
            if (k && rw_is_array_field(x, v->kids[1]->tok.lex, v->kids[2]->tok.lex)) rw_refuse(out, nd->kids[0]->tok.line);
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) rw_walk(out, x, nd->kids[i]);
}
void ck_record_writes(low_check_result_t *out, const low_cst_t *f) {
    static rw_t x;
    memset(&x, 0, sizeof x);
    x.f = f; x.h = low_op_header(f);
    ck_collect_binds(f->kids[f->nkids - 1], x.b, &x.nb, 256);
    rw_walk(out, &x, f->kids[f->nkids - 1]);
}
// **필드 `fname` 이 (이 파일의 어느 struct 정의에서든) 확정적으로 비-mut 인가.**
//   ★★ **왜 필드는 subslice/index 처럼 구조체 장소로만 재귀하면 안 되는가:** 슬라이스 **필드**는
//     `mut slice u64` 로 선언될 수 있고(2026-07-20, vm_sfield.low), 그러면 **공유 구조체에서 꺼내도**
//     원소가 가변이다 — `step_bundled` 가 공유 파라미터 `p` 의 `field p xs`(mut slice)에 실제로 쓴다.
//     따라서 `field <공유> <mut-slice-필드>` 는 **합법**이고, 구조체 장소로만 재귀하면 그걸 오탐한다.
//     ⇒ 필드가 **확정적으로 비-mut** 일 때만(모든 정의에서 `mut`/`mut_ref` 없음, 그리고 적어도
//        하나에서 발견) 읽기 전용으로 본다. mut 로 선언된 자리가 **하나라도** 있으면 보수적으로 통과.
//     이름만으로 본다(장소의 정확한 struct 타입 추적 없이) — 그래서 서로 다른 struct 가 같은 필드명을
//     mut/비-mut 로 나눠 쓰면 보수적으로 통과한다(**건전**: 확정 비-mut 일 때만 거절). 파일 밖 struct
//     (import)면 발견 실패 → 통과. 어느 쪽도 합법 프로그램을 거절하지 않는다.
static bool ck_field_provably_nonmut(const low_parse_result_t *pr, proven_u8str_view_t fname) {
    bool found = false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        if (f->kids[0]->tok.kw != LOW_KW_STRUCT) continue;
        const low_cst_t *blk = NULL;
        for (proven_size_t z = 0; z < f->nkids; z++)
            if (f->kids[z]->kind == LOW_CST_BLOCK) blk = f->kids[z];
        if (!blk) continue;
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fld = blk->kids[q];
            if (fld->kind != LOW_CST_FORM || fld->nkids < 2 || fld->kids[0]->kind != LOW_CST_ATOM) continue;
            if (!proven_u8str_view_eq(fld->kids[0]->tok.lex, fname)) continue;
            found = true;
            for (proven_size_t z = 1; z < fld->nkids; z++)
                if (fld->kids[z]->kind == LOW_CST_ATOM &&
                    (veq(fld->kids[z]->tok.lex, "mut") || veq(fld->kids[z]->tok.lex, "mut_ref")))
                    return false;                                // 이 필드가 가변 → 확정 비-mut 아님
        }
    }
    return found;                                                // 발견됨 + 어디서도 mut 아님 → 확정 비-mut
}

// 인자가 **확정적으로 읽기 전용 장소**인가 — mut/owned/mut_ref 자리로 넘기면 거절해야 하는가.
//   맨 이름 → 바인딩 종류로 판정. `mut_ref X` → 가변(false) · `ref X` → 읽기 전용(true, 거절).
//   `subslice X …`/`index X …` → X(kids[1])로 재귀. `field X F` → 구조체 장소 X 가 읽기 전용이고
//   필드 F 가 **확정 비-mut** 일 때만 읽기 전용(위 ck_field_provably_nonmut 의 이유). 그 밖은 통과.
bool ck_arg_is_ro(const low_cst_t *arg, const ck_bind_t *binds, proven_size_t nb,
                         const low_parse_result_t *pr) {
    if (!arg) return false;
    // 저자·정규화가 만든 괄호(GROUP 하나짜리)를 벗긴다 — `(ref q)` 는 GROUP(FORM(ref, q)) 다.
    while (arg->kind == LOW_CST_GROUP && arg->nkids == 1) arg = arg->kids[0];
    if (arg->kind == LOW_CST_ATOM) {
        if (arg->tok.kind == LOW_TOK_IDENT && arg->tok.kw == LOW_KW_NONE) {
            // ★ RFC-0015 §6.3 (2026-10-30) — 지역이 아닌 이름이 배열 모듈 상수(`let CRC array … comptime f … .`)면 읽기 전용 상수 풀의 바이트다
            bool local = false;
            for (proven_size_t z = 0; z < nb && !local; z++) if (proven_u8str_view_eq(binds[z].name, arg->tok.lex)) local = true;
            if (!local && pr)
                for (proven_size_t i = 0; i < pr->nforms; i++) {
                    const low_cst_t *f = pr->forms[i];
                    if (f && f->kind == LOW_CST_FORM && f->nkids >= 4 && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_LET &&
                        ck_atom(f->kids[1]) && proven_u8str_view_eq(f->kids[1]->tok.lex, arg->tok.lex) && ck_atom(f->kids[2]) &&
                        veq(f->kids[2]->tok.lex, "slice")) return true;
                }
            return ck_name_bytes_ro(binds, nb, arg->tok.lex);    // 맨 이름(W-20261105-2304 — `mut` 없는 슬라이스의 `var` 도)
        }
        // ★★★★ **리터럴은 고칠 수 있는 자리가 아니다** (정본 §6.1.4(12) · §8.8 · 결함 노트 #84, 2026-09-16).
        //   문자열 리터럴을 `mut slice u8` 자리에 넘기는 것이 통과했다 — VM 은 그 바이트를 고치고
        //   네이티브는 안 고쳐(두 뒤끝이 갈렸다) 표준 라이브러리가 거기 쓰면 네이티브가 죽었다.
        if (arg->tok.kind == LOW_TOK_STRING || arg->tok.kind == LOW_TOK_TEXTLIT) return true;
        return false;                                            // 그 밖의 리터럴 — 보수적으로 통과
    }
    // ★ RFC-0132 T2b-2 — 나열 리터럴을 `mut` 자리에 넘기면 **틀 안 임시(ⓒ)** 로 지어진다(§13.2) — 쓸 수 있는 자리다.
    //   (T2b-1 에서는 상수 나열을 읽기 전용이라 거절했다. 이제 받는 쪽이 쓰는 것은 그 문장의 임시다.)
    if (arg->kind == LOW_CST_FORM && arg->nkids >= 1 &&
        arg->kids[0]->kind == LOW_CST_ATOM && arg->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t head = arg->kids[0]->tok.lex;
        if (veq(head, "mut_ref")) return false;                  // 가변 장소
        if (veq(head, "ref"))     return true;                   // 공유 참조 — 읽기 전용, 거절
        if (veq(head, "subslice") || veq(head, "idx"))         // 슬라이스 X 의 가변성으로 재귀
            return arg->nkids >= 2 ? ck_arg_is_ro(arg->kids[1], binds, nb, pr) : false;
        if (veq(head, "view_array") || veq(head, "view") || veq(head, "try_view"))   // RFC-0150 §8-28 · §8-30 — 뷰는 X 의 자리다(베끼지 않는다)
            return arg->nkids >= 3 ? ck_arg_is_ro(arg->kids[2], binds, nb, pr) : false;
        if (veq(head, "field")) {                                // `field X F` — 별칭 접근
            if (arg->nkids < 3 || arg->kids[2]->kind != LOW_CST_ATOM) return false;
            if (!ck_arg_is_ro(arg->kids[1], binds, nb, pr)) return false;  // 구조체 장소가 가변 → 통과
            return ck_field_provably_nonmut(pr, arg->kids[2]->tok.lex);    // 필드가 확정 비-mut 여야 거절
        }
    }
    return false;                                                // 그 밖의 form — 보수적으로 통과
}

// ★★★★★ **권위는 종류로 온다 — 그리고 그 말은 `--check` 가 해야 한다** (RFC-0077 §P1-2).
//
//   전엔 호스트 잎의 종류 검사가 **하강에만** 있었다. 그래서 잘못된 종류를 든 프로그램이
//   `--check` 를 **통과했다**: 오류는 `E-IR-UNSUP`("지원 안 함")으로 나고, 요약은
//   *"1 op 은 정적 검사를 다 통과했지만 하강할 수 없다"* 는 **주석**을 달고 `ok` 를 찍었다.
//   ⇒ **권위 문제가 미구현 문제로 보고되고 있었다.** 그 둘은 다른 것이다: 하나는 *"이 기능이
//     아직 없다"*, 다른 하나는 *"당신은 그럴 권리가 없다"*. FFI 는 이미 검사층에서 문다
//     (`E-FFI-CAPKIND`) — 호스트 잎만 예외였다.
//   ★ 표는 하강에서 빌려 온다(`low_ir_leaf_cap_kind`) — 두 벌이면 갈린다.
void ck_capkind_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *def_form) {
    if (!nd) return;
    // ★ CST 는 평평하다 — `return time_now k .` 은 **한 폼**(kids = [return, time_now, k])이다.
    //   그래서 머리만 보면 잎을 못 본다: 모든 자리를 훑는다(첫판에 이것 때문에 안 물었다).
    for (proven_size_t z = 0; z + 1 < nd->nkids; z++) {
        if (nd->kids[z]->kind != LOW_CST_ATOM) continue;
        const char *kind = low_ir_leaf_cap_kind(nd->kids[z]->tok.lex);
        if (kind && nd->kids[z + 1]->kind == LOW_CST_ATOM) {
            proven_u8str_view_t want = { 0 };
            low_op_header_t h = low_op_header(def_form);
            for (proven_size_t q = 0; q < h.np; q++) {
                proven_size_t cw = h.p[q].core;
                if (cw + 1 < h.p[q].te && cw + 1 < def_form->nkids &&
                    ck_atom(def_form->kids[cw]) && ck_atom(def_form->kids[cw + 1]) &&
                    veq(def_form->kids[cw]->tok.lex, "cap") &&
                    veq(def_form->kids[cw + 1]->tok.lex, kind)) { want = h.p[q].name; break; }
            }
            proven_u8str_view_t given = nd->kids[z + 1]->tok.lex;
            // ★★★★ **이름이 곧 답이다** (RFC-0112 D5(4) · F8). 전엔 그 종류의 **첫** 권한만 `want` 로 삼아
            //   같은 종류의 둘째 권한을 대면 «종류가 틀렸다» 고 오진했다. 이제 댄 이름의 종류를 본다.
            //   그리고 `alloc_bytes` 는 두 종류를 받는다 — `cap allocator`(고정 창) · `cap heap`(힙).
            for (proven_size_t q = 0; q < h.np; q++) {
                proven_size_t cw = h.p[q].core;
                if (!proven_u8str_view_eq(h.p[q].name, given)) continue;
                if (cw + 1 < h.p[q].te && cw + 1 < def_form->nkids &&
                    ck_atom(def_form->kids[cw]) && ck_atom(def_form->kids[cw + 1]) &&
                    veq(def_form->kids[cw]->tok.lex, "cap") &&
                    (veq(def_form->kids[cw + 1]->tok.lex, kind) ||
                     (low_ir_leaf_cap_alt(nd->kids[z]->tok.lex) && veq(def_form->kids[cw + 1]->tok.lex, low_ir_leaf_cap_alt(nd->kids[z]->tok.lex))) ||
                     (strcmp(kind, "allocator") == 0 && veq(def_form->kids[cw + 1]->tok.lex, "heap"))))
                    want = given;
                break;
            }
            bool holds_any_cap = false;
            for (proven_size_t q = 0; q < h.np; q++)
                if (proven_u8str_view_eq(h.p[q].name, given)) {
                    proven_size_t cw = h.p[q].core;
                    if (cw < def_form->nkids && ck_atom(def_form->kids[cw]) &&
                        veq(def_form->kids[cw]->tok.lex, "cap")) holds_any_cap = true;
                    break;
                }
            if (holds_any_cap && !(want.size && proven_u8str_view_eq(want, given)))
                emit(out, "E-CAP-KIND",
                     "this host leaf was handed a capability of the WRONG KIND. Authority is by "
                     "KIND, not by mere presence: an unrelated right (io, net, …) does not "
                     "authorize the clock, the filesystem, the socket or the OS entropy "
                     "(RFC-0083 L3 · RFC-0077 §P1-2). Take the right this leaf names — the FFI "
                     "boundary has always been checked this way (E-FFI-CAPKIND); the host leaves "
                     "used to be refused only at lowering, where a WRONG RIGHT was reported as an "
                     "UNSUPPORTED FEATURE",
                     nd->kids[z]->tok.line);
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_capkind_walk(out, nd->kids[i], def_form);
}

// ★★★ **한 저장소를 쓰기 자리와 다른 자리에 함께 넘길 수 없다** (정본 §8.4 · §8.12 · 결함 노트 #9).
//   `copy_into buf buf` 는 같은 바이트를 **쓰는 쪽과 읽는 쪽**으로 동시에 건넨다. `mut_ref` 를
//   두 번 넘기면 `E-EXCL` 인데 이 모양은 통과했다 — 배타 규칙은 «쓰기 하나 **또는** 읽기 여럿»
//   이지 «쓰기 하나와 읽기 하나» 가 아니다.
// ★★★★ **«같은 이름» 이 아니라 «같은 저장소»** (결함 `excl-same-storage-by-alias`, 2026-09-21).
//   정본 §8.12(6) 은 같은 **저장소**를 `mut` 자리 둘에 넘기는 것을 거절한다. 전엔 같은 **이름**만
//   봐서 `var x be buf` 뒤 `two buf x`, `two (subslice buf 0 4) (subslice buf 0 4)` 가 통과했다 —
//   뒤 쓰기가 앞 쓰기를 조용히 덮었다. 이제 인자마다 **저장소 열쇠**(밑동 이름 + 구간)를 낸다:
//     · 이름 — 이 op 안의 별칭(`let/var x be … <이름>` · `be subslice <이름> a b`)을 따라 밑동으로
//     · `subslice E a b` — a·b 가 **수 리터럴**이면 구간을 안다(별칭의 구간과 합친다)
//   겹침 판정: 밑동이 같고, 한쪽이 전체이거나 두 상수 구간이 겹치면 `E-EXCL`.
//   ☞ 구간이 **상수가 아니면** 가르지 않는다(거절하지 않는다) — 그것은 RFC-0116 D2(동적 범위)의 몫이다.
//     작업 버퍼를 상수 구간으로 서로소하게 잘라 쓰는 모양(코퍼스 ~300 줄)은 그대로 통과한다.
//   ☞ 통째로 다시 대입되는 이름(`set x …`)은 별칭으로 믿지 않는다 — 흐름을 안 따라가는 대신 좁게 본다.
#define CK_SK_MAX 96
// ★★★ **칸 경로도 저장소다** (결함 `field-path-exclusivity`, 2026-09-22 · RFC-0116 D3). `(field s a)` 를 `mut` 입력에
//   넘기면 칸 **자리**가 넘어간다 — 그래서 같은 칸 두 번 · 전체와 그 칸은 쓰기 둘이다. 열쇠에 경로를 더한다:
//   경로가 갈라지면(`a` 와 `b`) 서로소, 한쪽이 다른 쪽의 앞부분이면(같은 칸 · 부모와 자식) 겹친다.
#define CK_SK_PATH 4
typedef struct { proven_u8str_view_t root; bool whole, known; unsigned long long a, b;
                 proven_u8str_view_t path[CK_SK_PATH]; unsigned np; } ck_skey_t;
typedef struct { proven_u8str_view_t name; ck_skey_t key; } ck_salias_t;
typedef struct { ck_salias_t v[CK_SK_MAX]; proven_size_t n;
                 proven_u8str_view_t reset[CK_SK_MAX]; proven_size_t nreset; bool full; } ck_sctx_t;

static bool ck_num_lit(const low_cst_t *nd, unsigned long long *out) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (!nd || nd->kind != LOW_CST_ATOM || nd->tok.kind != LOW_TOK_NUMBER) return false;
    unsigned long long v = 0;
    if (!nd->tok.lex.size || nd->tok.lex.size > 19) return false;
    for (proven_size_t i = 0; i < nd->tok.lex.size; i++) {
        unsigned c = nd->tok.lex.ptr[i];
        if (c < '0' || c > '9') return false;            // 10 진 리터럴만 — 나머지는 «모른다»
        v = v * 10 + (c - '0');
    }
    *out = v; return true;
}
static bool ck_sk_reset(const ck_sctx_t *c, proven_u8str_view_t n) {
    for (proven_size_t i = 0; i < c->nreset; i++) if (proven_u8str_view_eq(c->reset[i], n)) return true;
    return false;
}
// kids[from..to) 를 한 식으로 보고 저장소 열쇠를 낸다(root.size == 0 → 저장소를 모른다)
static ck_skey_t ck_skey_seq(const ck_sctx_t *c, const low_cst_t *const *k, proven_size_t from, proven_size_t to, int depth) {
    ck_skey_t z = { 0 };
    if (depth > 8 || from >= to) return z;
    if (to - from == 1) {
        const low_cst_t *nd = k[from];
        while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
        if (!nd) return z;
        if (nd->kind == LOW_CST_ATOM) {
            if (nd->tok.kind != LOW_TOK_IDENT) return z;
            for (proven_size_t i = 0; i < c->n; i++)
                if (proven_u8str_view_eq(c->v[i].name, nd->tok.lex)) return c->v[i].key;
            z.root = nd->tok.lex; z.whole = true; return z;
        }
        if ((nd->kind == LOW_CST_FORM || nd->kind == LOW_CST_GROUP) && nd->nkids)
            return ck_skey_seq(c, (const low_cst_t *const *)nd->kids, 0, nd->nkids, depth + 1);
        return z;
    }
    // ★★ `field <값> <마디> …` — 정본 §6.2 의 철자는 **여러 마디 하나**다(`field s a x`). 괄호로 겹친 꼴
    //   `(field (field s a) x)` 도 같은 경로로 읽는다. 2026-09-22 첫 판은 한 마디만 읽어서 정본 철자의 깊은 칸
    //   (`two (field s a x) (field s a x)`)이 통과했다 — **철자가 둘이면 둘 다 가르친다.**
    if (to - from >= 3 && ck_atom(k[from]) && veq(k[from]->tok.lex, "field")) {
        ck_skey_t base = ck_skey_seq(c, k, from + 1, from + 2, depth + 1);
        // ★ 조각을 잘라 낸 뒤의 칸(`field (subslice …) f`)은 뜻이 없다 · 경로가 표보다 깊으면 «모른다»(가르지 않는다)
        if (!base.root.size || !base.whole) return z;
        for (proven_size_t m = from + 2; m < to; m++) {
            if (!ck_atom(k[m]) || base.np >= CK_SK_PATH) return z;
            base.path[base.np++] = k[m]->tok.lex;       // 이름 마디 · 정수 마디(자리) 모두 경로다
        }
        return base;
    }
    if (to - from == 4 && ck_atom(k[from]) && veq(k[from]->tok.lex, "subslice")) {
        ck_skey_t base = ck_skey_seq(c, k, from + 1, from + 2, depth + 1);
        if (!base.root.size) return z;
        unsigned long long a, b;
        if (!(ck_num_lit(k[from + 2], &a) && ck_num_lit(k[from + 3], &b)) || b < a) {
            base.whole = false; base.known = false; return base;      // 구간을 모른다
        }
        if (base.whole) { base.whole = false; base.known = true; base.a = a; base.b = b; return base; }
        if (base.known) { base.a += a; base.b = base.a + (b - a); return base; }
        return base;                                                  // 밑이 이미 모르는 구간
    }
    return z;
}
static void ck_sk_collect(ck_sctx_t *c, const low_cst_t *nd, bool resets) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        if (resets && kw == LOW_KW_SET && ck_atom(nd->kids[1]) && !ck_sk_reset(c, nd->kids[1]->tok.lex)) {   // ★ 이름마다 한 번(600 문장 몸이 표를 넘쳤다 — vm_bigbody)
            if (c->nreset >= CK_SK_MAX) c->full = true;
            else { c->reset[c->nreset] = nd->kids[1]->tok.lex; c->nreset += 1; }
        }
        if (!resets && (kw == LOW_KW_LET || kw == LOW_KW_VAR) && ck_atom(nd->kids[1]) &&
            !ck_sk_reset(c, nd->kids[1]->tok.lex)) {
            proven_size_t be = nd->nkids;
            for (proven_size_t q = 2; q < nd->nkids; q++)
                if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
            if (be + 1 < nd->nkids) {
                ck_skey_t k = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, be + 1, nd->nkids, 0);
                // ★ 별칭은 **이름이나 subslice** 에서만 선다 — 부름의 결과는 새 저장소일 수 있다
                const low_cst_t *h = nd->kids[be + 1];
                while (h && h->kind == LOW_CST_GROUP && h->nkids == 1) h = h->kids[0];
                bool shape = (be + 2 == nd->nkids && h && h->kind == LOW_CST_ATOM) ||
                             (h && ck_atom(h) && (veq(h->tok.lex, "subslice") || veq(h->tok.lex, "field"))) ||
                             (h && h->kind == LOW_CST_FORM && h->nkids && ck_atom(h->kids[0]) &&
                              (veq(h->kids[0]->tok.lex, "subslice") || veq(h->kids[0]->tok.lex, "field")));
                if (k.root.size && shape && !proven_u8str_view_eq(k.root, nd->kids[1]->tok.lex)) {
                    if (c->n >= CK_SK_MAX) c->full = true;
                    else { c->v[c->n].name = nd->kids[1]->tok.lex; c->v[c->n].key = k; c->n += 1; }
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_sk_collect(c, nd->kids[i], resets);
}
static bool ck_sk_overlap(ck_skey_t x, ck_skey_t y) {
    if (!x.root.size || !y.root.size || !proven_u8str_view_eq(x.root, y.root)) return false;
    unsigned m = x.np < y.np ? x.np : y.np;
    for (unsigned i = 0; i < m; i++)
        if (!proven_u8str_view_eq(x.path[i], y.path[i])) return false;     // 갈라진 칸 — 서로소
    if (x.np != y.np) return true;                                         // 부모와 자식 — 겹친다
    if (x.whole && y.whole) return true;
    if (x.whole) return y.known && y.b > y.a;
    if (y.whole) return x.known && x.b > x.a;
    if (!x.known || !y.known) return false;                           // 모르는 구간 — D2 의 몫
    unsigned long long lo = x.a > y.a ? x.a : y.a, hi = x.b < y.b ? x.b : y.b;
    return lo < hi;
}
// 한정 호출(`m.f`)은 그 모듈의 op 을, 맨이름은 이름으로 찾는다(op_declared_q 와 같은 규율)
// ★ X-0076 — 좁혀진 자격 부름(`files.close` → `close` + qual_mod `files`)은 **그 모듈의** op 을 먼저 찾는다.
//   맨이름만 보면 같은 단위의 다른 모듈이 내보낸 `close` 를 집어, 소유를 옮기는 부름을 못 알아봤다(math+trust).
const low_opinfo_t *ck_find_callee_at(const low_opinfo_t *tab, proven_size_t nt, const low_cst_t *at) {
    if (!at) return NULL;
    if (at->qual_mod.size)
        for (proven_size_t t = 0; t < nt; t++)
            if (tab[t].form && proven_u8str_view_eq(tab[t].name, at->tok.lex) && proven_u8str_view_eq(tab[t].mod, at->qual_mod))
                return &tab[t];
    return ck_find_callee(tab, nt, at->tok.lex);
}
static const low_opinfo_t *ck_find_callee(const low_opinfo_t *tab, proven_size_t nt, proven_u8str_view_t callee) {
    proven_size_t dot = callee.size;
    for (proven_size_t i = 0; i < callee.size; i++) if (callee.ptr[i] == '.') { dot = i; break; }
    if (dot < callee.size) {
        proven_u8str_view_t head = { callee.ptr, dot }, tail = { callee.ptr + dot + 1, callee.size - dot - 1 };
        for (proven_size_t t = 0; t < nt; t++)
            if (tab[t].form && proven_u8str_view_eq(tab[t].name, tail) && proven_u8str_view_eq(tab[t].mod, head))
                return &tab[t];
        return NULL;
    }
    for (proven_size_t t = 0; t < nt; t++)
        if (tab[t].form && proven_u8str_view_eq(tab[t].name, callee)) return &tab[t];
    return NULL;
}

// 이 op 머리에 `inplace <w> <r> .` 이 있나
static bool ck_has_inplace(const low_cst_t *form, proven_u8str_view_t w, proven_u8str_view_t r) {
    if (!form) return false;
    for (proven_size_t i = 0; i + 2 < form->nkids; i++) {
        if (form->kids[i]->kind == LOW_CST_BLOCK) break;
        if (!(ck_atom(form->kids[i]) && veq(form->kids[i]->tok.lex, "inplace"))) continue;
        if (ck_atom(form->kids[i + 1]) && ck_atom(form->kids[i + 2]) &&
            proven_u8str_view_eq(form->kids[i + 1]->tok.lex, w) && proven_u8str_view_eq(form->kids[i + 2]->tok.lex, r))
            return true;
    }
    return false;
}
static void ck_excl_args_walk2(low_check_result_t *out, const low_cst_t *nd,
                               const low_opinfo_t *tab, proven_size_t nt, const ck_sctx_t *c) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_NONE) {
        // ★★ **쓰는 자리 둘에 같은 저장소** — §8.12 는 «쓰는 쪽 하나, 아니면 읽는 쪽 여럿» 이다.
        //   ☞ **쓰는 자리 하나 + 읽는 자리**(`mont_mul acc acc r2 …`)는 여기서 안 문다 — 정본 §8.12(7) ·
        //     RFC-0115 §8-15 ⓒ(작성자 의무) · RFC-0116 D2(현행 유지, 2026-09-21 소유자 결정).
        const low_opinfo_t *op = ck_find_callee_at(tab, nt, nd->kids[0]);
        if (op) {
            low_op_header_t h = low_op_header(op->form);
            bool hit = false;
            for (proven_size_t q = 1; q < nd->nkids && !hit; q++) {
                proven_size_t ai = q - 1;
                if (ai >= h.np || !h.p[ai].is_mut) continue;
                ck_skey_t kq = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, q, q + 1, 0);
                if (!kq.root.size) continue;
                for (proven_size_t r = q + 1; r < nd->nkids; r++) {
                    proven_size_t bi = r - 1;
                    if (bi >= h.np || !h.p[bi].is_mut) continue;
                    ck_skey_t kr = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, r, r + 1, 0);
                    if (!ck_sk_overlap(kq, kr)) continue;
                    emit(out, "E-EXCL",
                         "the same storage is handed to this op in TWO places it writes. The rule is "
                         "one writer or many readers (§8.12), never two writers at once: which write "
                         "survives depends on the order of statements inside the op you called, not "
                         "on anything written here. (Two names that alias one buffer, or two subslices "
                         "whose constant ranges overlap, are the same storage.) Give each `mut` "
                         "position its own storage",
                         nd->kids[0]->tok.line);
                    hit = true; break;
                }
            }
            // ★★★★ **쓰는 자리 하나 + 읽는 자리 — 선언한 짝만** (RFC-0116 D2 B1, 소유자 결정 ⓑ 2026-09-22).
            //   전엔 이 모양을 아무도 안 봤다(RFC-0115 §8-15 ⓒ — 지은 이의 의무). 이제 피호출자가
            //   `inplace <쓰기> <읽기> .` 로 그 짝을 허락했을 때만 같거나 겹치는 저장소를 받는다. 허락 없는 op 이
            //   몸 가운데서 그 자리에 먼저 쓰면 뒤의 읽기가 **바뀐 값**을 읽는다 — 진단이 아니라 틀린 답이다.
            //   ☞ 겹침 판정은 위와 같은 저장소 열쇠다. 구간이 상수가 아니면 가르지 않는다.
            for (proven_size_t q = 1; q < nd->nkids && !hit; q++) {
                proven_size_t ai = q - 1;
                if (ai >= h.np || !h.p[ai].is_mut) continue;
                ck_skey_t kq = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, q, q + 1, 0);
                if (!kq.root.size) continue;
                for (proven_size_t r = 1; r < nd->nkids; r++) {
                    proven_size_t bi = r - 1;
                    if (r == q || bi >= h.np || h.p[bi].is_mut) continue;
                    ck_skey_t kr = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, r, r + 1, 0);
                    if (!ck_sk_overlap(kq, kr)) continue;
                    // ★ `inplace` 는 «**같은 구간**이어도 된다» 만 허락한다. 부분 겹침(어긋난 구간 · 버퍼 전체와 그 일부)은
                    //   선언으로도 안 된다 — 원소마다 읽고 쓰는 몸(`madd` 꼴)은 같은 구간에서만 옳고, 부르는 쪽은 피호출자가
                    //   버퍼의 **어디에** 쓰는지 모른다. 저장소를 겹치지 않게 잘라 넘긴다(RFC-0116 §6.2 의 세 경우).
                    bool same = kq.np == kr.np && ((kq.whole && kr.whole) || (kq.known && kr.known && kq.a == kr.a && kq.b == kr.b));   // ★ 부모와 자식은 같은 구간이 아니다
                    if (same && ck_has_inplace(op->form, h.p[ai].name, h.p[bi].name)) continue;
                    if (!same) {
                        emit(out, "E-EXCL-INPLACE",
                             "the storage this op WRITES overlaps, but is not the same range as, storage it READS (shifted "
                             "ranges, or a whole buffer and a piece of it). No declaration allows that: an op that reads and "
                             "writes element by element is right only on the SAME range, and the caller cannot see where in "
                             "the buffer the op writes. Hand the op storage that does not overlap — carve the workspace so "
                             "the input lives outside the piece it writes (RFC-0116 D2 · §6.2)",
                             nd->kids[0]->tok.line);
                        hit = true; break;
                    }
                    // ★ 문구에 **피호출자와 두 입력 이름**을 싣는다 — 고칠 자리(`inplace <w> <r> .`)를 그대로 말한다.
                    //   진단은 문구를 가리키므로 버퍼는 한 번씩만 쓴다. 다 쓰면 일반 문구로 돌아간다(덮어쓰지 않는다).
                    static char ibuf[256][460]; static unsigned ibn;
                    const char *msg =
                         "the same storage is handed to this op in a position it WRITES and a position it READS, and "
                         "the op does not say it can take that. If its body writes before it has finished reading, the "
                         "later read sees the new value — a wrong answer, not a diagnostic. The op must declare the pair "
                         "(`inplace <written> <read> .`, RFC-0116 D2), or give the output its own storage";
                    if (ibn < 256) {
                        proven_u8str_view_t cn = nd->kids[0]->tok.lex, wn = h.p[ai].name, rn = h.p[bi].name;
                        low_bfmt(ibuf[ibn], sizeof ibuf[0],
                                 "the same storage goes to `{}`'s WRITTEN input `{}` and its READ input `{}`, and the op "
                                 "does not say it can take that — if its body writes before it has finished reading, the read "
                                 "sees the new value (a wrong answer, not a diagnostic). Declare `inplace {} {} .` on the op "
                                 "if its body reads first (RFC-0116 D2), or give the output its own storage",
                                 low_sv((const char *)cn.ptr, (int)cn.size), low_sv((const char *)wn.ptr, (int)wn.size),
                                 low_sv((const char *)rn.ptr, (int)rn.size), low_sv((const char *)wn.ptr, (int)wn.size),
                                 low_sv((const char *)rn.ptr, (int)rn.size));
                        msg = ibuf[ibn++];
                    }
                    emit(out, "E-EXCL-INPLACE", msg, nd->kids[0]->tok.line);
                    hit = true; break;
                }
            }
            // ★ RFC-0170 — `disjoint a b .`: 읽기 전용 쌍이라도 겹치는 저장소를 넘기면 E-REG-DISJOINT.
            for (proven_size_t q = 1; q < nd->nkids && !hit; q++) {
                proven_size_t ai = q - 1;
                if (ai >= h.np) continue;
                ck_skey_t kq = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, q, q + 1, 0);
                if (!kq.root.size) continue;
                for (proven_size_t r = q + 1; r < nd->nkids; r++) {
                    proven_size_t bi = r - 1;
                    if (bi >= h.np) continue;
                    if (!ck_has_disjoint(op->form, h.p[ai].name, h.p[bi].name)) continue;
                    ck_skey_t kr = ck_skey_seq(c, (const low_cst_t *const *)nd->kids, r, r + 1, 0);
                    if (!ck_sk_overlap(kq, kr)) continue;
                    emit(out, "E-REG-DISJOINT",
                         "this call passes overlapping storage to parameters marked `disjoint` (RFC-0170)",
                         nd->kids[0]->tok.line);
                    hit = true; break;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_excl_args_walk2(out, nd->kids[i], tab, nt, c);
}
// ★★★★ **struct 에서 빌린 동안 빌려준 저장소에 쓰지 않는다** (RFC-0116 D1 (iii), 소유자 결정 2026-09-21).
//   §8.12(4) 는 액터에게서 빌린 채 그 액터에게 말 거는 것을 막는다(`E-BORROW-EXCL`, `borrow … be send P …`).
//   그런데 풀은 2026-08-28 봉인(RFC-0104 §8-2)에서 **struct** 가 됐고, 그날부터 그 규칙이 풀을 못 지켰다 —
//   `borrow v be … do pool.release pa p hh . set (index v 0) 5 . end` 가 통과해 반환된 블록에 썼다.
//   ⇒ 빌림 머리 식에 나온 **저장소 이름**(`some_value (pool.bytes pa p hh)` 의 `p` 등)을 빌려준 자로 본다.
//     빌림 동안 ⓐ 그 이름을 부름의 `mut` 자리에 넘기거나 그 이름(의 칸·원소)에 직접 쓰는 것,
//     ⓑ 그 이름을 머리에 둔 **두 번째 빌림**을 여는 것 — 둘 다 `E-BORROW-EXCL` 이다.
//   ☞ 과엄격이다: 빌림 동안 같은 풀에서 **다른 블록**을 받거나 빌리는 것도 막는다(과엄격은 안전하다).
//   ☞ 못 막는 것(정직히): 빌림 **전에** `let bv be … bytes …` 로 뷰를 묶어 두면 식에 풀 이름이 없다.
//     그 모양은 라이브러리 규약(«`bytes` 는 빌림 머리에서만»)으로 막고, 규칙으로 막는 것은 D4(출처)의 몫이다.
#define CK_LEND_MAX 32
static proven_u8str_view_t ck_arg_root(const low_cst_t *nd, int depth) {
    proven_u8str_view_t z = { 0 };
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (!nd || depth > 8) return z;
    if (nd->kind == LOW_CST_ATOM) return nd->tok.kind == LOW_TOK_IDENT ? nd->tok.lex : z;
    if ((nd->kind == LOW_CST_FORM || nd->kind == LOW_CST_GROUP) && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        (veq(nd->kids[0]->tok.lex, "subslice") || veq(nd->kids[0]->tok.lex, "field") ||
         veq(nd->kids[0]->tok.lex, "idx")))
        return ck_arg_root(nd->kids[1], depth + 1);
    return z;
}
static void ck_lend_names(const low_cst_t *nd, proven_u8str_view_t *v, proven_size_t *n, bool head_of_form, bool *full) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (head_of_form || nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE) return;
        if (ck_name_in(v, *n, nd->tok.lex)) return;
        if (*n >= CK_LEND_MAX) { *full = true; return; }      // ★ 넘침은 아래에서 E-IR-LIMIT 로 말한다
        v[*n] = nd->tok.lex; *n += 1;
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_lend_names(nd->kids[i], v, n, nd->kind == LOW_CST_FORM && i == 0, full);
}
void ck_borrow_lend_walk(low_check_result_t *out, const low_cst_t *nd,
                                const low_opinfo_t *tab, proven_size_t nt,
                                const proven_u8str_view_t *lend, proven_size_t nlend) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    bool is_borrow = (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
                      veq(nd->kids[0]->tok.lex, "borrow") && ck_atom(nd->kids[1]));
    if (is_borrow) {
        proven_size_t bi = nd->nkids;
        const low_cst_t *blk = NULL;
        for (proven_size_t i = 0; i < nd->nkids; i++)
            if (nd->kids[i]->kind == LOW_CST_BLOCK) { blk = nd->kids[i]; bi = i; }
        if (!blk) {
            const low_cst_t *last = nd->kids[nd->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids &&
                last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK) { blk = last->kids[last->nkids - 1]; bi = nd->nkids - 1; }
        }
        if (blk) {
            proven_u8str_view_t mine[CK_LEND_MAX]; proven_size_t nm = 0; bool full = false;
            for (proven_size_t i = 2; i < bi; i++)
                if (!(ck_atom(nd->kids[i]) && nd->kids[i]->tok.kw == LOW_KW_BE))
                    ck_lend_names(nd->kids[i], mine, &nm, false, &full);
            if (bi == nd->nkids - 1 && blk != nd->kids[bi]) {       // `be <식> do…end` 가 한 폼으로 붙은 모양
                const low_cst_t *last = nd->kids[bi];
                for (proven_size_t i = 0; i + 1 < last->nkids; i++) ck_lend_names(last->kids[i], mine, &nm, i == 0, &full);
            }
            // ⓑ 바깥 빌림의 빌려준 자로 두 번째 빌림을 연다
            for (proven_size_t i = 0; i < nm; i++)
                if (ck_name_in(lend, nlend, mine[i])) {
                    emit(out, "E-BORROW-EXCL",
                         "this opens a SECOND borrow from storage that is already lent out by an enclosing "
                         "`borrow`. Two live borrows of one storage are two writers (§8.12(1)) — each can "
                         "change what the other is reading. Close the outer borrow first, or take both "
                         "views in one borrow (RFC-0116 D1)",
                         nd->kids[0]->tok.line);
                    return;
                }
            // ★ 표가 차면 **자르지 않고 거절한다** — 잘린 빌려준 자는 검사가 안 도는 자리다(check-limits).
            if (full || nlend + nm > CK_LEND_MAX * 2) {
                emit(out, "E-IR-LIMIT",
                     "too many storage names in this borrow head (or in the borrows around it) for the "
                     "checker's lender table. Rather than check some of them and silently skip the rest, "
                     "this is refused — split the expression, or narrow the nesting",
                     nd->kids[0]->tok.line);
                return;
            }
            proven_u8str_view_t all[CK_LEND_MAX * 2]; proven_size_t na = 0;
            for (proven_size_t i = 0; i < nlend; i++) all[na++] = lend[i];
            for (proven_size_t i = 0; i < nm; i++) all[na++] = mine[i];
            for (proven_size_t i = 0; i < blk->nkids; i++) ck_borrow_lend_walk(out, blk->kids[i], tab, nt, all, na);
            return;
        }
    }
    if (nlend && nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        // ⓐ-1 빌려준 저장소(의 칸·원소)에 직접 쓴다
        if (nd->kids[0]->tok.kw == LOW_KW_SET) {
            proven_u8str_view_t r = ck_arg_root(nd->kids[1], 0);
            if (r.size && ck_name_in(lend, nlend, r)) {
                emit(out, "E-BORROW-EXCL",
                     "this writes to storage that is lent out by the enclosing `borrow`. While the borrow "
                     "lives, the lender has exactly one writer — the borrow (§8.12(1)). Write through the "
                     "borrowed name, or close the block first (RFC-0116 D1)",
                     nd->kids[0]->tok.line);
                return;
            }
        }
        // ⓐ-2 빌려준 저장소를 부름의 `mut` 자리에 넘긴다(`pool.release pa p hh` — 반환이 빌린 뷰를 무효로 만든다)
        if (nd->kids[0]->tok.kw == LOW_KW_NONE) {
            const low_opinfo_t *op = ck_find_callee_at(tab, nt, nd->kids[0]);
            if (op) {
                low_op_header_t h = low_op_header(op->form);
                for (proven_size_t q = 1; q < nd->nkids; q++) {
                    proven_size_t ai = q - 1;
                    if (ai >= h.np || !h.p[ai].is_mut) continue;
                    proven_u8str_view_t r = ck_arg_root(nd->kids[q], 0);
                    if (!r.size || !ck_name_in(lend, nlend, r)) continue;
                    emit(out, "E-BORROW-EXCL",
                         "this hands storage that is lent out by the enclosing `borrow` to a position the "
                         "callee WRITES. Whatever it does — release a block, grow, reset — can invalidate the "
                         "view you are holding, and nothing would say so: the view is a plain slice. "
                         "Finish with the borrow first (close the block), then call this. For a pool: take "
                         "the view in the borrow head and release after the block (RFC-0116 D1)",
                         nd->kids[0]->tok.line);
                    return;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_borrow_lend_walk(out, nd->kids[i], tab, nt, lend, nlend);
}

// ★★★★★ **무효화된 출처에서 나온 뷰를 쓰지 않는다** (RFC-0116 D4 I, 소유자 결정 2026-09-22).
//   풀의 `bytes` 가 준 슬라이스는 평범한 `{ptr, len}` 이라 반환을 모른다 — 빌림 **전에** 이름에 묶어 두면
//   `release` 뒤에도 쓸 수 있었고, 그 쓰기가 다음 주인의 블록과 자유 목록 링크를 덮었다(결함
//   `pool-view-outlives-release`). D1 (iii) 은 빌림 머리에서 꺼낸 뷰만 지켰다.
//   ⇒ op 몸 안에서 **뷰 지역**(타입에 `slice` 가 든 `let`/`var`/`borrow` 이름)마다 출처 — 초기식에 나온 저장소 이름,
//     뷰 이름이면 그 출처를 이어받는다 — 를 들고 다닌다. `invalidates <입력> .` 을 선언한 op 을 부르면 그 자리에
//     넘긴 저장소에서 나온 뷰가 모두 무효가 되고, 그 뒤 그 이름을 쓰면 `E-VIEW-INVALIDATED` 다.
//   ☞ 흐름: 문장 차례대로. 갈래(`if`·`match`)는 갈래마다 따로 보고 «어느 한 갈래에서라도 무효» 로 합친다.
//     반복(`while`·`for`)은 몸을 두 번 훑어 다음 바퀴로 넘어가는 무효화도 본다. 이름을 통째로 다시 대입하면
//     새 출처로 되살아난다.
//   ☞ 핸들·수 같은 **값**은 뷰가 아니다 — 반환 뒤의 핸들로 `alive`/`bytes` 를 묻는 것은 정상이다(세대가 답한다).
//   ☞ 출처는 뭉뚱그린다(부름의 결과는 인자 모두에서 나온다) — 과엄격한 쪽이다. 칸마다 출처(R1)는 수요가 생길 때.
#define CK_VT_MAX 64
#define CK_VT_SRC 8
// ★★★★ 후속 ① (2026-09-22) — **같은 부름 열쇠의 쓰기 뷰 둘**. 효과 없는 op(같은 인자면 같은 것을 돌려주는 접근자 —
//   `pool.bytes pa p hh`)을 이름·수 인자로 부른 결과는 «부름 열쇠» 를 든다. 같은 열쇠의 **쓰기 뷰**가 또 생기면 앞의 뷰는
//   쓰는 이가 둘이 된 것이다(§8.12(1)) — 그 뒤 앞의 뷰를 쓰면 `E-EXCL`. 효과가 있는 부름(`alloc_bytes`)은 매번 새 저장소라 뺀다.
#define CK_VT_KEY 10
typedef struct { proven_u8str_view_t name; proven_u8str_view_t src[CK_VT_SRC]; unsigned ns;
                 bool invalid, told; proven_u32 inval_line;
                 bool mutv, aliased; proven_u32 alias_line; proven_u8str_view_t key[CK_VT_KEY]; unsigned nk;
                 bool isfld; proven_u8str_view_t fld; } ck_view_t;   // isfld: `set (field name fld) <뷰>` 로 칸에 담은 뷰
typedef struct { ck_view_t v[CK_VT_MAX]; proven_size_t n; bool full; } ck_vstate_t;

static ck_view_t *ck_vt_find(ck_vstate_t *s, proven_u8str_view_t nm) {
    for (proven_size_t i = s->n; i-- > 0; ) if (!s->v[i].isfld && proven_u8str_view_eq(s->v[i].name, nm)) return &s->v[i];
    return NULL;
}
static ck_view_t *ck_vt_find_fld(ck_vstate_t *s, proven_u8str_view_t nm, proven_u8str_view_t fl) {
    for (proven_size_t i = s->n; i-- > 0; )
        if (s->v[i].isfld && proven_u8str_view_eq(s->v[i].name, nm) && proven_u8str_view_eq(s->v[i].fld, fl)) return &s->v[i];
    return NULL;
}
static void ck_vt_addsrc(ck_vstate_t *s, ck_view_t *d, proven_u8str_view_t w) {
    for (unsigned k = 0; k < d->ns; k++) if (proven_u8str_view_eq(d->src[k], w)) return;
    if (d->ns >= CK_VT_SRC) { s->full = true; return; }
    d->src[d->ns++] = w;
}
// 식에 나온 저장소 이름을 출처로 모은다(부름의 머리 낱말 · 예약어 · 수는 빼고, 뷰 이름은 그 출처를 잇는다)
static void ck_vt_sources(ck_vstate_t *s, ck_view_t *d, const low_cst_t *nd, bool head) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (head || nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE) return;
        ck_view_t *o = ck_vt_find(s, nd->tok.lex);
        if (o) { for (unsigned k = 0; k < o->ns; k++) ck_vt_addsrc(s, d, o->src[k]); return; }
        ck_vt_addsrc(s, d, nd->tok.lex);
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_vt_sources(s, d, nd->kids[i], nd->kind == LOW_CST_FORM && i == 0);
}
static bool ck_vt_is_view_type(const low_cst_t *f, proven_size_t from, proven_size_t to) {
    for (proven_size_t i = from; i < to; i++) {
        const low_cst_t *k = f->kids[i];
        if (ck_atom(k) && (veq(k->tok.lex, "slice") || veq(k->tok.lex, "view"))) return true;
        if (k->kind == LOW_CST_GROUP || k->kind == LOW_CST_FORM)
            if (ck_vt_is_view_type(k, 0, k->nkids)) return true;
    }
    return false;
}
static ck_view_t *ck_vt_new(ck_vstate_t *s, proven_u8str_view_t nm) {
    if (s->n >= CK_VT_MAX) { s->full = true; return NULL; }
    ck_view_t *d = &s->v[s->n++];
    memset(d, 0, sizeof *d); d->name = nm;
    return d;
}
// 쓰인 이름 가운데 무효가 된 뷰가 있으면 말한다(통째 대입의 대상 자리는 쓰기가 아니라 새 출처라 뺀다)
static void ck_vt_uses(low_check_result_t *out, ck_vstate_t *s, const low_cst_t *nd, const low_cst_t *skip) {
    if (!nd || nd == skip) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind != LOW_TOK_IDENT) return;
        ck_view_t *v = ck_vt_find(s, nd->tok.lex);
        if (v && !v->invalid && v->aliased && !v->told) {
            static char abuf[64][360]; static unsigned abn;
            const char *msg = "this write view shares its storage with a second write view taken later from the same "
                              "accessor call — two writers of one storage (§8.12(1)); either can change what the other "
                              "holds. Take one view, or take the second only after you are done with the first";
            if (abn < 64) {
                low_bfmt(abuf[abn], sizeof abuf[0],
                         "`{}` is a write view, and line {} took a SECOND write view of the same storage from the same "
                         "accessor call — two writers of one storage (§8.12(1)); either can change what the other holds. "
                         "Use one view, or take the second only after you are done with the first",
                         low_sv((const char *)v->name.ptr, (int)v->name.size), PROVEN_ARG((unsigned)((unsigned)v->alias_line)));
                msg = abuf[abn++];
            }
            emit(out, "E-EXCL", msg, nd->tok.line);
            v->told = true;
        }
        if (v && v->invalid && !v->told) {
            static char vbuf[128][360]; static unsigned vbn;
            const char *msg = "this view came from storage that a call above made INVALID (it released a block, grew and "
                              "moved, or rewound — the callee says so with `invalidates`). The view is a plain slice and "
                              "does not know: reading it sees stale bytes, writing it lands in memory someone else now owns. "
                              "Take the view again after the call (RFC-0116 D4)";
            if (vbn < 128) {
                low_bfmt(vbuf[vbn], sizeof vbuf[0],
                         "`{}` is a view whose storage was made INVALID by the call on line {} (the callee declares "
                         "`invalidates`: it released, moved or rewound that storage). The view does not know — reading it "
                         "sees stale bytes, writing it lands in memory someone else now owns. Take the view again after "
                         "that call (RFC-0116 D4)",
                         low_sv((const char *)v->name.ptr, (int)v->name.size), PROVEN_ARG((unsigned)((unsigned)v->inval_line)));
                msg = vbuf[vbn++];
            }
            emit(out, "E-VIEW-INVALIDATED", msg, nd->tok.line);
            v->told = true;
        }
        return;
    }
    // ★ 후속 ② — 칸에 담은 뷰: `(field h f)` 를 읽으면 그 칸의 출처를 본다
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "field") &&
        ck_atom(nd->kids[1]) && ck_atom(nd->kids[2])) {
        ck_view_t *v = ck_vt_find_fld(s, nd->kids[1]->tok.lex, nd->kids[2]->tok.lex);
        if (v && v->invalid && !v->told) {
            emit(out, "E-VIEW-INVALIDATED",
                 "this field holds a view (stored with `set (field …) <view>`) whose storage a call above made INVALID — "
                 "the callee releases, moves or rewinds it (declared with `invalidates`, or inferred from a call it makes). "
                 "The field still points at the old place. Store a fresh view after that call (RFC-0116 D4)",
                 nd->kids[0]->tok.line);
            v->told = true;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_vt_uses(out, s, nd->kids[i], skip);
}
// ★★★★ 후속 ② (2026-09-22) — **무효화도 op 경계를 넘는다.** `invalidates` 를 적지 않았어도 몸 안에서 무효화 op 에
//   자기 입력을 넘기는 op(감싼 함수)은 그 입력을 무효로 만든다. 입력마다 한 비트 — 재귀는 고정점까지 돈다.
static const low_opinfo_t *ck_inv_tab; static proven_size_t ck_inv_nt;
static unsigned long long *ck_inv_mask; static unsigned char *ck_inv_state; static proven_size_t ck_inv_mcap, ck_inv_scap;   // 0 모름 · 1 도는 중 · 2 앎
static unsigned long long ck_inv_params(const low_opinfo_t *op);
static void ck_inv_scan(const low_cst_t *nd, const low_op_header_t *mine, unsigned long long *mask) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_inv_scan(nd->kids[i], mine, mask);
    if (nd->kind != LOW_CST_FORM || nd->nkids < 2 || !ck_atom(nd->kids[0]) || nd->kids[0]->tok.kw != LOW_KW_NONE) return;
    const low_opinfo_t *callee = ck_find_callee_at(ck_inv_tab, ck_inv_nt, nd->kids[0]);
    if (!callee) return;
    unsigned long long cm = ck_inv_params(callee);
    if (!cm) return;
    for (proven_size_t q = 0; q < 64 && q + 1 < nd->nkids; q++) {
        if (!(cm >> q & 1ull)) continue;
        proven_u8str_view_t r = ck_arg_root(nd->kids[q + 1], 0);
        if (!r.size) continue;
        for (proven_size_t m = 0; m < mine->np && m < 64; m++)
            if (proven_u8str_view_eq(mine->p[m].name, r)) *mask |= 1ull << m;
    }
}
static unsigned long long ck_inv_params(const low_opinfo_t *op) {
    proven_size_t idx = (proven_size_t)(op - ck_inv_tab);
    if (!ck_inv_tab || idx >= ck_inv_nt) return 0;
    if (ck_inv_state[idx] == 2 || ck_inv_state[idx] == 1) return ck_inv_mask[idx];   // 도는 중이면 지금까지 안 것
    ck_inv_state[idx] = 1;
    low_op_header_t h = low_op_header(op->form);
    unsigned long long m = 0;
    const low_cst_t *form = op->form;
    for (proven_size_t i = 0; i + 1 < form->nkids; i++) {             // 선언한 것
        if (form->kids[i]->kind == LOW_CST_BLOCK) break;
        if (ck_atom(form->kids[i]) && veq(form->kids[i]->tok.lex, "invalidates") && ck_atom(form->kids[i + 1]))
            for (proven_size_t q = 0; q < h.np && q < 64; q++)
                if (proven_u8str_view_eq(h.p[q].name, form->kids[i + 1]->tok.lex)) m |= 1ull << q;
    }
    ck_inv_mask[idx] = m;
    if (op->body) ck_inv_scan(op->body, &h, &m);                        // 추론한 것
    ck_inv_mask[idx] = m;
    ck_inv_state[idx] = 2;
    return m;
}
static void ck_inv_prepare(const low_opinfo_t *tab, proven_size_t nt) {
    if (ck_inv_tab == tab && ck_inv_nt == nt) return;
    ck_inv_tab = tab; ck_inv_nt = nt;
    LOW_FIT(ck_inv_mask, ck_inv_mcap, nt + 1); LOW_FIT(ck_inv_state, ck_inv_scap, nt + 1);
    memset(ck_inv_state, 0, nt); memset(ck_inv_mask, 0, nt * sizeof *ck_inv_mask);
    // ★ 고정점: 재귀 사슬에서 «도는 중» 으로 읽힌 부분 답이 있을 수 있으므로 바뀌지 않을 때까지 다시 돈다
    for (int round = 0; round < 8; round++) {
        unsigned long long before = 0, after = 0;
        for (proven_size_t i = 0; i < nt; i++) before += ck_inv_mask[i] * (i + 1);
        for (proven_size_t i = 0; i < nt; i++) ck_inv_state[i] = 0;
        for (proven_size_t i = 0; i < nt; i++) (void)ck_inv_params(&tab[i]);
        for (proven_size_t i = 0; i < nt; i++) after += ck_inv_mask[i] * (i + 1);
        if (before == after) break;
    }
}
// 이 식 안의 부름 가운데 `invalidates` 를 선언한 것이 있으면 그 자리의 저장소에서 나온 뷰를 무효로 만든다
static void ck_vt_invalidate(ck_vstate_t *s, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_vt_invalidate(s, nd->kids[i], tab, nt);
    if (nd->kind != LOW_CST_FORM || nd->nkids < 2 || !ck_atom(nd->kids[0]) || nd->kids[0]->tok.kw != LOW_KW_NONE) return;
    const low_opinfo_t *op = ck_find_callee_at(tab, nt, nd->kids[0]);
    if (!op) return;
    unsigned long long cm = ck_inv_params(op);                          // 선언 + 추론(후속 ②)
    for (proven_size_t q = 0; q < 64 && q + 1 < nd->nkids; q++) {
        if (!(cm >> q & 1ull)) continue;
        proven_u8str_view_t r = ck_arg_root(nd->kids[q + 1], 0);
        if (!r.size) continue;
        for (proven_size_t k = 0; k < s->n; k++)
            for (unsigned m = 0; m < s->v[k].ns; m++)
                if (proven_u8str_view_eq(s->v[k].src[m], r) && !s->v[k].invalid) {
                    s->v[k].invalid = true; s->v[k].inval_line = nd->kids[0]->tok.line; break;
                }
    }
}
// 초기식이 «효과 없는 op 을 이름·수 인자로 부른 것» 이면 그 부름 열쇠를 적는다(`some_value` 겹은 벗긴다).
//   돌려주는 것이 `mut` 뷰인지도 함께 답한다(피호출자의 `output` 절에 `mut` 이 있나).
static bool ck_vt_key(ck_view_t *d, const low_cst_t *const *k, proven_size_t from, proven_size_t to,
                      const low_opinfo_t *tab, proven_size_t nt, bool *out_mut) {
    for (int hop = 0; hop < 4; hop++) {
        if (to - from == 1) {
            const low_cst_t *n = k[from];
            while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
            if (!n || n->kind == LOW_CST_ATOM) return false;
            k = (const low_cst_t *const *)n->kids; from = 0; to = n->nkids;
            continue;
        }
        if (ck_atom(k[from]) && veq(k[from]->tok.lex, "some_value")) { from++; continue; }
        break;
    }
    if (to - from < 2 || !ck_atom(k[from]) || to - from > CK_VT_KEY) return false;
    const low_opinfo_t *op = ck_find_callee_at(tab, nt, k[from]);
    if (!op || op->declared != 0) return false;                       // 효과 없는 접근자만
    for (proven_size_t i = from + 1; i < to; i++) if (!ck_atom(k[i])) return false;
    d->nk = 0;
    for (proven_size_t i = from; i < to; i++) d->key[d->nk++] = k[i]->tok.lex;
    bool m = false; const low_cst_t *form = op->form;
    for (proven_size_t i = 0; i < form->nkids; i++) {
        if (form->kids[i]->kind == LOW_CST_BLOCK) break;
        if (ck_atom(form->kids[i]) && veq(form->kids[i]->tok.lex, "output")) {
            for (proven_size_t j = i + 1; j < form->nkids && ck_atom(form->kids[j]) && !ck_clause_word(form->kids[j]->tok.lex); j++)
                if (veq(form->kids[j]->tok.lex, "mut")) m = true;
            break;
        }
    }
    *out_mut = m;
    return true;
}
static bool ck_vt_same_key(const ck_view_t *a, const ck_view_t *b) {
    if (!a->nk || a->nk != b->nk) return false;
    for (unsigned i = 0; i < a->nk; i++) if (!proven_u8str_view_eq(a->key[i], b->key[i])) return false;
    return true;
}
// 새 쓰기 뷰 d 와 같은 열쇠를 가진, 아직 살아 있는 쓰기 뷰에 «쓰는 이가 둘» 표시
static void ck_vt_mark_alias(ck_vstate_t *s, ck_view_t *d, proven_u32 line) {
    if (!d->mutv || !d->nk) return;
    for (proven_size_t i = 0; i < s->n; i++) {
        ck_view_t *o = &s->v[i];
        if (o == d || !o->mutv || o->invalid || o->aliased) continue;
        if (ck_vt_same_key(o, d)) { o->aliased = true; o->alias_line = line; }
    }
}
static void ck_vt_block(low_check_result_t *out, ck_vstate_t *s, const low_cst_t *blk,
                        const low_opinfo_t *tab, proven_size_t nt);
static void ck_vt_stmt(low_check_result_t *out, ck_vstate_t *s, const low_cst_t *nd,
                       const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_BLOCK) { ck_vt_block(out, s, nd, tab, nt); return; }
    if (nd->kind != LOW_CST_FORM || !nd->nkids || !ck_atom(nd->kids[0])) { ck_vt_uses(out, s, nd, NULL); ck_vt_invalidate(s, nd, tab, nt); return; }
    low_kw_t kw = nd->kids[0]->tok.kw;
    bool has_block = false;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (nd->kids[i]->kind == LOW_CST_BLOCK) has_block = true;
    // borrow <이름> be <식> do … end — 빌린 이름도 뷰다(머리 식의 출처를 잇는다)
    if (ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "borrow") && nd->nkids >= 4 && ck_atom(nd->kids[1])) {
        const low_cst_t *blk = NULL; proven_size_t bi = nd->nkids;
        for (proven_size_t i = 0; i < nd->nkids; i++) if (nd->kids[i]->kind == LOW_CST_BLOCK) { blk = nd->kids[i]; bi = i; }
        // ★ 머리 식과 블록이 한 폼으로 붙는 꼴 `borrow v be FORM[<식…> BLOCK]` 이 흔하다(다른 빌림 검사도 이 꼴을 본다)
        const low_cst_t *glued = NULL;
        if (!blk) {
            const low_cst_t *last = nd->kids[nd->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids && last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK) {
                blk = last->kids[last->nkids - 1]; bi = nd->nkids - 1; glued = last;
            }
        }
        for (proven_size_t i = 2; i < bi; i++) { ck_vt_uses(out, s, nd->kids[i], NULL); ck_vt_invalidate(s, nd->kids[i], tab, nt); }
        if (glued) for (proven_size_t i = 0; i + 1 < glued->nkids; i++) { ck_vt_uses(out, s, glued->kids[i], NULL); ck_vt_invalidate(s, glued->kids[i], tab, nt); }
        proven_size_t keep = s->n;
        ck_view_t *d = ck_vt_new(s, nd->kids[1]->tok.lex);
        if (d) {
            for (proven_size_t i = 2; i < bi; i++) ck_vt_sources(s, d, nd->kids[i], false);
            if (glued) for (proven_size_t i = 0; i + 1 < glued->nkids; i++) ck_vt_sources(s, d, glued->kids[i], i == 0 && glued->nkids > 2);
            bool omut = false, hk = false;
            if (glued) hk = ck_vt_key(d, (const low_cst_t *const *)glued->kids, 0, glued->nkids - 1, tab, nt, &omut);
            else if (bi > 3) hk = ck_vt_key(d, (const low_cst_t *const *)nd->kids, 3, bi, tab, nt, &omut);
            if (hk) { d->mutv = omut; ck_vt_mark_alias(s, d, nd->kids[0]->tok.line); }
        }
        if (blk) ck_vt_block(out, s, blk, tab, nt);
        // 빌린 이름은 블록과 함께 끝난다 — 바깥 뷰의 무효 표시는 남긴다
        s->n = keep;
        return;
    }
    if (has_block) {
        // 조건·머리(블록 아닌 조각) 먼저
        for (proven_size_t i = 1; i < nd->nkids; i++)
            if (nd->kids[i]->kind != LOW_CST_BLOCK) { ck_vt_uses(out, s, nd->kids[i], NULL); ck_vt_invalidate(s, nd->kids[i], tab, nt); }
        bool loop = (kw == LOW_KW_WHILE || kw == LOW_KW_FOR);
        if (loop) {
            // 두 번째 바퀴는 첫 바퀴가 상태를 바꿨을 때만 새 답을 낸다 — 안 바꿨으면 돌지 않는다(늘 두 번 돌면 겹친 반복마다 시간이 배가 된다).
            LOW_TABLE(ck_view_t, was, s->n);
            const proven_size_t n0 = s->n; const bool full0 = s->full;
            memcpy(was, s->v, n0 * sizeof *was);
            for (int pass = 0; pass < 2; pass++) {
                for (proven_size_t i = 1; i < nd->nkids; i++)
                    if (nd->kids[i]->kind == LOW_CST_BLOCK) ck_vt_block(out, s, nd->kids[i], tab, nt);
                if (s->n == n0 && s->full == full0 && memcmp(was, s->v, n0 * sizeof *was) == 0) break;
            }
            return;
        }
        // 갈래 — 갈래마다 앞 상태의 사본으로 보고, 무효 표시를 합친다
        static ck_vstate_t pre[16]; static int depth;
        if (depth >= 16) { s->full = true; return; }
        ck_vstate_t *p0 = &pre[depth++];
        *p0 = *s;
        ck_vstate_t acc = *s;
        for (proven_size_t i = 1; i < nd->nkids; i++) {
            if (nd->kids[i]->kind != LOW_CST_BLOCK) continue;
            ck_vstate_t br = *p0;
            ck_vt_block(out, &br, nd->kids[i], tab, nt);
            for (proven_size_t k = 0; k < p0->n && k < br.n; k++) {
                if (br.v[k].invalid && !acc.v[k].invalid) { acc.v[k].invalid = true; acc.v[k].inval_line = br.v[k].inval_line; }
                if (br.v[k].told) acc.v[k].told = true;
            }
            if (br.full) acc.full = true;
        }
        depth--;
        *s = acc;
        return;
    }
    // ★ 후속 ② — `set (field h f) <식>` : 식이 뷰를 들면 그 칸이 뷰의 출처를 든다(칸에 담은 뷰)
    if (kw == LOW_KW_SET && nd->nkids >= 3) {
        const low_cst_t *tg = nd->kids[1];
        while (tg && tg->kind == LOW_CST_GROUP && tg->nkids == 1) tg = tg->kids[0];
        if (tg && tg->kind == LOW_CST_FORM && tg->nkids == 3 && ck_atom(tg->kids[0]) && veq(tg->kids[0]->tok.lex, "field") &&
            ck_atom(tg->kids[1]) && ck_atom(tg->kids[2])) {
            for (proven_size_t i = 2; i < nd->nkids; i++) { ck_vt_uses(out, s, nd->kids[i], NULL); ck_vt_invalidate(s, nd->kids[i], tab, nt); }
            ck_view_t tmp; memset(&tmp, 0, sizeof tmp);
            bool holds_view = false;
            for (proven_size_t i = 2; i < nd->nkids; i++) {
                const low_cst_t *v = nd->kids[i];
                while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
                if (v && ck_atom(v) && ck_vt_find(s, v->tok.lex)) holds_view = true;
                ck_vt_sources(s, &tmp, nd->kids[i], false);
            }
            ck_view_t *d = ck_vt_find_fld(s, tg->kids[1]->tok.lex, tg->kids[2]->tok.lex);
            if (holds_view) {
                if (!d) d = ck_vt_new(s, tg->kids[1]->tok.lex);
                if (d) { proven_u8str_view_t nm = tg->kids[1]->tok.lex, fl = tg->kids[2]->tok.lex;
                         *d = tmp; d->name = nm; d->fld = fl; d->isfld = true; }
            } else if (d) {                                          // 뷰가 아닌 것을 담으면 그 칸은 더 뷰가 아니다
                d->invalid = false; d->ns = 0; d->told = true;
            }
            return;
        }
    }
    // 통째 대입 `set <뷰 이름> <식>` — 새 출처로 되살린다
    if (kw == LOW_KW_SET && nd->nkids >= 3 && ck_atom(nd->kids[1]) && ck_vt_find(s, nd->kids[1]->tok.lex)) {
        for (proven_size_t i = 2; i < nd->nkids; i++) { ck_vt_uses(out, s, nd->kids[i], NULL); ck_vt_invalidate(s, nd->kids[i], tab, nt); }
        ck_view_t *d = ck_vt_find(s, nd->kids[1]->tok.lex);
        ck_view_t fresh; memset(&fresh, 0, sizeof fresh); fresh.name = d->name;
        for (proven_size_t i = 2; i < nd->nkids; i++) ck_vt_sources(s, &fresh, nd->kids[i], false);
        *d = fresh;
        return;
    }
    ck_vt_uses(out, s, nd, NULL);
    ck_vt_invalidate(s, nd, tab, nt);
    // let/var <이름> <타입…> be <식> — 타입에 slice 가 들면 뷰로 따라간다
    if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && nd->nkids >= 4 && ck_atom(nd->kids[1])) {
        proven_size_t be = nd->nkids;
        for (proven_size_t q = 2; q < nd->nkids; q++)
            if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
        if (be < nd->nkids && ck_vt_is_view_type(nd, 2, be)) {
            ck_view_t *d = ck_vt_new(s, nd->kids[1]->tok.lex);
            if (d) {
                for (proven_size_t q = be + 1; q < nd->nkids; q++) ck_vt_sources(s, d, nd->kids[q], false);
                bool tmut = false;
                for (proven_size_t q = 2; q < be; q++) if (ck_atom(nd->kids[q]) && veq(nd->kids[q]->tok.lex, "mut")) tmut = true;
                bool omut = false;
                if (ck_vt_key(d, (const low_cst_t *const *)nd->kids, be + 1, nd->nkids, tab, nt, &omut)) {
                    d->mutv = tmut;
                    ck_vt_mark_alias(s, d, nd->kids[0]->tok.line);
                }
            }
        }
    }
}
static void ck_vt_block(low_check_result_t *out, ck_vstate_t *s, const low_cst_t *blk,
                        const low_opinfo_t *tab, proven_size_t nt) {
    proven_size_t keep = s->n;
    for (proven_size_t i = 0; i < blk->nkids; i++) ck_vt_stmt(out, s, blk->kids[i], tab, nt);
    s->n = keep;          // 블록 안에서 난 이름은 블록과 함께 끝난다
}
void ck_view_inval_walk(low_check_result_t *out, const low_cst_t *body,
                               const low_opinfo_t *tab, proven_size_t nt) {
    if (!body || body->kind != LOW_CST_BLOCK) return;
    static ck_vstate_t s;
    s.n = 0; s.full = false;
    ck_inv_prepare(tab, nt);
    ck_vt_block(out, &s, body, tab, nt);
    if (s.full)                              // ★ 표가 차면 자르지 않고 거절한다(check-limits)
        emit(out, "E-IR-LIMIT",
             "this op holds more views (or view sources, or nested branches) — or the program more ops — than the invalidation tracker's table — "
             "refused rather than tracked partly, which would let a stale view through. Split the op (RFC-0116 D4)",
             body->nkids && body->kids[0]->kind != LOW_CST_ATOM && body->kids[0]->nkids && ck_atom(body->kids[0]->kids[0])
                 ? body->kids[0]->kids[0]->tok.line : 0);
}

// ★★★★★ 후속 ④ B2 (2026-09-22) — **`inplace w r` 선언이 참인지 몸에서 본다.** 선언은 «같은 구간이어도 옳다» 는 약속이고,
//   이제 처리기가 두 모양 가운데 하나를 요구한다(못 보이면 `E-INPLACE-UNPROVEN`):
//     ⓐ 읽기 먼저 — `r`(과 그 별칭)을 마지막으로 읽는 윗문장 L 보다 **앞의** 윗문장은 `w`(와 그 별칭)에 쓰지 않는다. L 뒤는 자유.
//     ⓑ 원소별 — L 자신이 `w` 에 쓰면: L 안의 `r` 읽기는 모두 `(index r V)`, `w` 쓰기는 모두 `set (index w V) …` 이고 V 는
//        **한 낱말**로 같다. L 이 반복이면 그 몸의 윗문장 차례에서 `r` 읽기가 `w` 쓰기보다 뒤에 오지 않는다.
//   ☞ 위임: `w`·`r` 을 **그대로** 받는 부름이 피호출자의 선언한 짝(`inplace X Y`)으로 넘기면 그 부름은 ⓑ 를 만족한 쓰기로 본다.
//   ☞ `w` 를 부름의 `mut` 자리에 넘기는 것은 쓰기, `r` 을 어디든 넘기는 것은 읽기다. 뷰 별칭(`let x be subslice r …`)은 따라간다.
#define CK_B2_NAMES 16
typedef struct { proven_u8str_view_t r[CK_B2_NAMES], w[CK_B2_NAMES]; proven_size_t nr, nw; bool full; } ck_b2_t;
static bool ck_b2_in(const proven_u8str_view_t *v, proven_size_t n, proven_u8str_view_t x) {
    for (proven_size_t i = 0; i < n; i++) if (proven_u8str_view_eq(v[i], x)) return true;
    return false;
}
static bool ck_b2_mentions(const low_cst_t *nd, const proven_u8str_view_t *v, proven_size_t n) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return nd->tok.kind == LOW_TOK_IDENT && ck_b2_in(v, n, nd->tok.lex);
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_b2_mentions(nd->kids[i], v, n)) return true;
    return false;
}
// 별칭 모으기: `let/var x be … <식>` 의 식이 r(w) 이름을 쓰고 x 가 뷰 타입이면 x 도 r(w) 다
static void ck_b2_aliases(const low_cst_t *nd, ck_b2_t *b) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && ck_atom(nd->kids[1])) {
        proven_size_t be = nd->nkids;
        for (proven_size_t q = 2; q < nd->nkids; q++) if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
        if (be < nd->nkids && ck_vt_is_view_type(nd, 2, be)) {
            for (proven_size_t q = be + 1; q < nd->nkids; q++) {
                if (ck_b2_mentions(nd->kids[q], b->r, b->nr) && !ck_b2_in(b->r, b->nr, nd->kids[1]->tok.lex)) {
                    if (b->nr >= CK_B2_NAMES) b->full = true; else b->r[b->nr++] = nd->kids[1]->tok.lex;
                }
                if (ck_b2_mentions(nd->kids[q], b->w, b->nw) && !ck_b2_in(b->w, b->nw, nd->kids[1]->tok.lex)) {
                    if (b->nw >= CK_B2_NAMES) b->full = true; else b->w[b->nw++] = nd->kids[1]->tok.lex;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_b2_aliases(nd->kids[i], b);
}
// r 을 읽나(쓰기 대상 자리 밖에서 r 이름이 나오나)
static bool ck_b2_reads_r(const low_cst_t *nd, const ck_b2_t *b) { return ck_b2_mentions(nd, b->r, b->nr); }
// w 에 쓰는 자리를 훑는다. 모양 ⓑ 를 만족하는 쓰기(색인 V, 또는 위임)만 있으면 *ok, 아니면 *bad. 쓰기가 하나라도 있으면 *any.
static void ck_b2_writes(const low_cst_t *nd, const ck_b2_t *b, const low_opinfo_t *tab, proven_size_t nt,
                         proven_u8str_view_t *var, bool *any, bool *bad) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        if (kw == LOW_KW_SET) {
            const low_cst_t *tg = nd->kids[1];
            while (tg && tg->kind == LOW_CST_GROUP && tg->nkids == 1) tg = tg->kids[0];
            proven_u8str_view_t root = ck_arg_root(tg, 0);
            if (root.size && ck_b2_in(b->w, b->nw, root)) {
                *any = true;
                bool idx_ok = tg && tg->kind == LOW_CST_FORM && tg->nkids == 3 && ck_atom(tg->kids[0]) &&
                              veq(tg->kids[0]->tok.lex, "idx") && ck_atom(tg->kids[1]) && ck_atom(tg->kids[2]);
                if (!idx_ok) *bad = true;
                else if (!var->size) *var = tg->kids[2]->tok.lex;
                else if (!proven_u8str_view_eq(*var, tg->kids[2]->tok.lex)) *bad = true;
            }
        } else if (kw == LOW_KW_NONE) {
            const low_opinfo_t *op = ck_find_callee_at(tab, nt, nd->kids[0]);
            if (op) {
                low_op_header_t h = low_op_header(op->form);
                for (proven_size_t q = 0; q + 1 < nd->nkids && q < h.np; q++) {
                    if (!h.p[q].is_mut) continue;
                    proven_u8str_view_t root = ck_arg_root(nd->kids[q + 1], 0);
                    if (!root.size || !ck_b2_in(b->w, b->nw, root)) continue;
                    *any = true;
                    // 위임: w 를 그대로 받은 자리 X 에 대해, r 을 받은 모든 자리 Y 가 선언된 짝이면 좋다
                    const low_cst_t *wa = nd->kids[q + 1];
                    while (wa && wa->kind == LOW_CST_GROUP && wa->nkids == 1) wa = wa->kids[0];
                    bool whole_w = wa && ck_atom(wa);
                    bool deleg = whole_w;
                    for (proven_size_t y = 0; y + 1 < nd->nkids && y < h.np && deleg; y++) {
                        if (y == q || !ck_b2_mentions(nd->kids[y + 1], b->r, b->nr)) continue;
                        const low_cst_t *ra = nd->kids[y + 1];
                        while (ra && ra->kind == LOW_CST_GROUP && ra->nkids == 1) ra = ra->kids[0];
                        if (!(ra && ck_atom(ra)) || !ck_has_inplace(op->form, h.p[q].name, h.p[y].name)) deleg = false;
                    }
                    if (!deleg) *bad = true;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_b2_writes(nd->kids[i], b, tab, nt, var, any, bad);
}
// r 읽기가 모두 `(index r V)` 인가(V 가 정해졌으면 같아야 한다)
static bool ck_b2_reads_indexed(const low_cst_t *nd, const ck_b2_t *b, proven_u8str_view_t var) {
    if (!nd) return true;
    if (nd->kind == LOW_CST_ATOM) return !(nd->tok.kind == LOW_TOK_IDENT && ck_b2_in(b->r, b->nr, nd->tok.lex));
    if (nd->kind == LOW_CST_FORM && nd->nkids == 3 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "idx") &&
        ck_atom(nd->kids[1]) && ck_b2_in(b->r, b->nr, nd->kids[1]->tok.lex))
        return ck_atom(nd->kids[2]) && (!var.size || proven_u8str_view_eq(var, nd->kids[2]->tok.lex));
    // `set (index w V) …` 의 대상 자리는 읽기가 아니다
    for (proven_size_t i = 0; i < nd->nkids; i++) if (!ck_b2_reads_indexed(nd->kids[i], b, var)) return false;
    return true;
}
static bool ck_b2_pair_ok(const low_cst_t *body, proven_u8str_view_t w, proven_u8str_view_t r,
                          const low_opinfo_t *tab, proven_size_t nt, bool *full);
// ★ 2026-10-23 (RFC-0152 R3) — **`return` 으로 끝나는 갈래는 제 몸으로 본다.** `if <조건> do … return … end .` 의 몸이 w 에 쓰더라도
//   그 갈래를 지나면 op 이 끝나므로 뒤의 r 읽기는 그 쓰기를 보지 않는다. 그 몸이 그 자체로 두 모양 가운데 하나이고 조건이 w 에
//   쓰지 않으면 앞 문장으로 받아 준다. 기계가 폭을 고르는 `bigint` 의 갈래(`if eq machine.limb_bits. 16 . do return bigint16.mont_mul … end .`)가 이 꼴이다.
//   ☞ 보수적으로: 별칭이 없을 때(이름이 w · r 둘뿐)만. 별칭이 있으면 갈래 안에서 다시 모은 별칭이 바깥 것과 같다고 보일 수 없다.
static bool ck_b2_exit_branch_ok(const low_cst_t *st, const ck_b2_t *b, proven_u8str_view_t w, proven_u8str_view_t r,
                                 const low_opinfo_t *tab, proven_size_t nt) {
    if (b->nr != 1 || b->nw != 1) return false;
    if (!st || st->kind != LOW_CST_FORM || st->nkids < 2 || !ck_atom(st->kids[0]) || st->kids[0]->tok.kw != LOW_KW_IF) return false;
    const low_cst_t *blk = st->kids[st->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK || !blk->nkids) return false;
    const low_cst_t *last = blk->kids[blk->nkids - 1];
    if (last->kind != LOW_CST_FORM || !last->nkids || !ck_atom(last->kids[0]) || last->kids[0]->tok.kw != LOW_KW_RETURN) return false;
    for (proven_size_t q = 1; q + 1 < st->nkids; q++) {               // 조건은 w 에 쓰지 않는다
        proven_u8str_view_t v = { 0 }; bool any = false, bad = false;
        ck_b2_writes(st->kids[q], b, tab, nt, &v, &any, &bad);
        if (any) return false;
    }
    bool full = false;
    return ck_b2_pair_ok(blk, w, r, tab, nt, &full) && !full;
}
static bool ck_b2_pair_ok(const low_cst_t *body, proven_u8str_view_t w, proven_u8str_view_t r,
                          const low_opinfo_t *tab, proven_size_t nt, bool *full) {
    ck_b2_t b; memset(&b, 0, sizeof b);
    b.r[b.nr++] = r; b.w[b.nw++] = w;
    for (int k = 0; k < 3; k++) ck_b2_aliases(body, &b);             // 별칭의 별칭
    if (b.full) { *full = true; return false; }
    proven_size_t L = body->nkids;                                     // r 을 마지막으로 읽는 윗문장
    for (proven_size_t i = body->nkids; i-- > 0; ) if (ck_b2_reads_r(body->kids[i], &b)) { L = i; break; }
    if (L == body->nkids) return true;                                 // r 을 안 읽는다
    for (proven_size_t i = 0; i < L; i++) {                            // ⓐ L 앞은 w 에 안 쓴다
        proven_u8str_view_t v = { 0 }; bool any = false, bad = false;
        ck_b2_writes(body->kids[i], &b, tab, nt, &v, &any, &bad);
        if (any && !ck_b2_exit_branch_ok(body->kids[i], &b, w, r, tab, nt)) return false;
    }
    const low_cst_t *S = body->kids[L];
    proven_u8str_view_t v = { 0 }; bool any = false, bad = false;
    ck_b2_writes(S, &b, tab, nt, &v, &any, &bad);
    if (!any) return true;                                             // ⓐ
    if (bad) return false;
    if (!v.size) return true;                                          // 위임만 있는 문장
    if (!ck_b2_reads_indexed(S, &b, v)) return false;                  // ⓑ 같은 색인 하나
    // 반복이면 그 몸의 윗문장 차례에서 r 읽기가 w 쓰기 뒤에 오지 않는다
    const low_cst_t *blk = NULL;
    if (S->kind == LOW_CST_FORM) for (proven_size_t i = 0; i < S->nkids; i++) if (S->kids[i]->kind == LOW_CST_BLOCK) blk = S->kids[i];
    if (blk) {
        bool wrote = false;
        for (proven_size_t i = 0; i < blk->nkids; i++) {
            proven_u8str_view_t v2 = { 0 }; bool a2 = false, b2 = false;
            ck_b2_writes(blk->kids[i], &b, tab, nt, &v2, &a2, &b2);
            bool rd = ck_b2_reads_r(blk->kids[i], &b);
            if (wrote && rd) return false;
            if (a2) wrote = true;
        }
    }
    return true;
}
void ck_inplace_body_check(low_check_result_t *out, const low_cst_t *form, const low_cst_t *body,
                                  const low_opinfo_t *tab, proven_size_t nt) {
    if (!form || !body || body->kind != LOW_CST_BLOCK) return;
    for (proven_size_t i = 0; i + 2 < form->nkids; i++) {
        if (form->kids[i]->kind == LOW_CST_BLOCK) break;
        if (!(ck_atom(form->kids[i]) && veq(form->kids[i]->tok.lex, "inplace") && ck_atom(form->kids[i + 1]) && ck_atom(form->kids[i + 2])))
            continue;
        bool full = false;
        if (ck_b2_pair_ok(body, form->kids[i + 1]->tok.lex, form->kids[i + 2]->tok.lex, tab, nt, &full)) continue;
        if (full) { emit(out, "E-IR-LIMIT", "too many view aliases for the `inplace` body check's table — refused rather than "
                         "checked partly (RFC-0116 B2)", form->kids[i]->tok.line); continue; }
        static char pbuf[64][460]; static unsigned pbn;
        const char *msg = "this op declares `inplace`, but its body is not one of the two shapes the processor can show "
                          "right on the SAME range: ⓐ every read of the read input comes before any write to the written "
                          "input, or ⓑ in the last statement that reads it, reads and writes are element by element with ONE "
                          "index and each read comes before the write. Reshape the body, or drop the declaration (RFC-0116 B2)";
        if (pbn < 64) {
            proven_u8str_view_t w = form->kids[i + 1]->tok.lex, r = form->kids[i + 2]->tok.lex;
            low_bfmt(pbuf[pbn], sizeof pbuf[0],
                     "`inplace {} {}` is declared, but the body is not one of the two shapes the processor can show "
                     "right on the SAME range: ⓐ every read of `{}` before any write to `{}`, or ⓑ in the last statement "
                     "that reads `{}`, element-by-element reads and writes with ONE index, each read before the write. "
                     "Reshape the body, or drop the declaration (RFC-0116 B2)",
                     low_sv((const char *)w.ptr, (int)w.size), low_sv((const char *)r.ptr, (int)r.size), low_sv((const char *)r.ptr, (int)r.size),
                     low_sv((const char *)w.ptr, (int)w.size), low_sv((const char *)r.ptr, (int)r.size));
            msg = pbuf[pbn++];
        }
        emit(out, "E-INPLACE-UNPROVEN", msg, form->kids[i]->tok.line);
    }
}

void ck_excl_args_walk(low_check_result_t *out, const low_cst_t *nd,
                              const low_opinfo_t *tab, proven_size_t nt) {
    static ck_sctx_t c;                       // op 하나씩 — 다시 부를 때 비운다
    c.n = 0; c.nreset = 0; c.full = false;
    ck_sk_collect(&c, nd, true);              // ① 통째로 다시 대입되는 이름
    ck_sk_collect(&c, nd, false);             // ② 별칭(이름·subslice)
    if (c.full) {                             // ★ 별칭 표가 차면 자르지 않고 거절한다(check-limits)
        emit(out, "E-IR-LIMIT",
             "this op declares more slice aliases (or whole-name reassignments) than the exclusivity "
             "checker's table holds. Rather than miss an alias and let two writers through, this is "
             "refused — split the op",
             nd && nd->kind != LOW_CST_ATOM && nd->nkids && ck_atom(nd->kids[0]) ? nd->kids[0]->tok.line : 0);
        return;
    }
    ck_excl_args_walk2(out, nd, tab, nt, &c);
}

// ★★★★★ **권한은 건네받는 것이지 지어내는 것이 아니다** (RFC-0030 D2 · 결함 노트 #49, 2026-09-16).
//   `input k cap io .` 을 받는 op 을 `say 0` 으로 부르면 — 권한 자리에 **수 리터럴** — `--check` 가
//   통과했고 VM·네이티브 모두 출력을 냈다. 권한을 하나도 안 받은 `main` 이 그렇게 바깥에 닿았다.
//   자리표 `0` 은 **도구의 입구**(`--run`)에서만 뜻이 있다 — 프로그램 안에서는 아니다.
void ck_capforge_walk(low_check_result_t *out, const low_cst_t *nd,
                             const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t callee = nd->kids[0]->tok.lex;
        proven_u8str_view_t qmod = nd->kids[0]->qual_mod;
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, callee)) continue;
            if (qmod.size && !proven_u8str_view_eq(tab[i].mod, qmod)) continue;
            if (!tab[i].form) break;
            low_op_header_t ch = low_op_header(tab[i].form);
            // ★ 인자가 모자라면 «지어냈다» 가 아니라 «빠뜨렸다» 다 — 첫 자리의 리터럴은 다음 인자가 당겨진 것이다.
            //   그 진단(`E-CAP-MISSING`)은 낮추기가 낸다. 전엔 `return` 바로 뒤면 MISSING, 감싸이면 FORGE 로 갈렸다(W-20261228-0229).
            if (nd->nkids - 1 < ch.np) break;
            for (proven_size_t q = 0; q < ch.np && q + 1 < nd->nkids; q++) {
                proven_size_t cw = ch.p[q].core;
                if (cw >= tab[i].form->nkids || !ck_atom(tab[i].form->kids[cw]) ||
                    !veq(tab[i].form->kids[cw]->tok.lex, "cap")) continue;
                const low_cst_t *arg = nd->kids[q + 1];
                while (arg && arg->kind == LOW_CST_GROUP && arg->nkids == 1) arg = arg->kids[0];
                if (!arg || arg->kind != LOW_CST_ATOM) continue;
                bool literal = arg->tok.kind == LOW_TOK_NUMBER || arg->tok.kind == LOW_TOK_STRING ||
                               arg->tok.kind == LOW_TOK_TEXTLIT ||
                               arg->tok.kw == LOW_KW_TRUE || arg->tok.kw == LOW_KW_FALSE;
                if (literal)
                    emit(out, "E-CAP-FORGE",
                         "a LITERAL was passed where a capability is taken. A capability is handed "
                         "over, never conjured: it can only be a name you were given (an `input … "
                         "cap …`) or an actor's capability field (RFC-0030 D2). Passing a number "
                         "here would let an op that received NO right reach the outside, and then "
                         "the entry point no longer tells what the program can touch. The "
                         "placeholder `0` means something only at the tool's door (`--run`)",
                         arg->tok.line);
            }
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_capforge_walk(out, nd->kids[i], tab, nt);
}

