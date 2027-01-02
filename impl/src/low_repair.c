// low_repair.c — **코드별 수리 레지스트리** (REQ-0003 · 후속 I, 2026-08-04).
//
// ★★★ 규율 셋:
//   ① **코드가 수리를 결정할 때만** 여기 적는다. 문맥이 있어야 정해지는 것은 `NOREPAIR` 로
//      내리고 **왜 없는지**를 적는다 — 지어낸 수리는 없는 수리보다 나쁘다(읽는 쪽이 AI 라
//      그것을 그대로 실행한다).
//   ② 방출 자리가 `d->repair` 를 채웠으면 **그쪽이 이긴다.** 표는 나머지를 맡는다.
//   ③ 여기 없는 코드는 **없는 것이 아니라 분류가 빠진 것**이다 —
//      `scripts/check-repair.py` 가 컴파일러의 코드 전체와 양방향으로 대고 빨간불을 낸다.
//
// ☞ 수리 id 는 **안정 식별자**다. 문구가 아니라 이 id 가 계약이다. 여러 코드가 같은 id 를
//   가리키는 것은 정상이다 — 수리는 *종류*이지 코드마다 하나씩 있는 것이 아니다.
#include "low_repair.h"
#include <string.h>

typedef struct { const char *code; const char *repair; } low_repair_row_t;

// ── 수리가 코드로 정해지는 것들 ─────────────────────────────────────────────
static const low_repair_row_t REPAIR[] = {
    // 권한 — "무엇을 받아라"
    { "E-ALLOC-NOCAP",         "R-ADD-CAP-ALLOC" },
    { "E-ASM-NOCAP",           "R-ADD-CAP-MACHINE" },
    { "E-MMIO-NOCAP",          "R-ADD-CAP-MACHINE" },
    { "E-RESERVE-NOCAP",       "R-ADD-CAP-MACHINE" },
    { "E-FFI-NOCAP",           "R-ADD-CAP-C-ABI" },
    { "E-FFI-CAPKIND",         "R-ADD-CAP-C-ABI" },
    // ★ 호스트 잎에 **종류가 다른** 권한을 줬다 — 고침은 하나뿐이다: 그 잎이 이름하는 권리를 받는다.
    { "E-CAP-KIND",            "R-ADD-CAP" },
    { "E-CAP-MISSING",         "R-ADD-CAP" },
    // ★ RFC-0112 (WO-0211–0222) 에서 생긴 코드 — 2026-09-14 t4 게이트가 «분류 안 됨» 으로 잡았다(그 사이 t3 까지만 돌았다).
    { "E-CAP-FORGE",           "R-ADD-CAP" },            // 권한 칸 actor 를 띄우는 op 이 그 종류의 권한을 받는다
    { "E-ALLOC-CAPACITY-MARK", "R-ADD-CAPACITY-MARK" },  // 크기 앞에 `capacity` 를 적는다
    { "E-ALLOC-AMBIGUOUS",     "R-ADD-USING" },          // 바인딩에 `using <출처>` 를 적어 고른다(후보는 진단이 말한다)
    { "E-ALLOC-USING-UNUSED",  "R-DROP-USING" },         // 얼로케이터를 안 받는 호출이다 — 바인딩의 `using` 을 지운다
    { "E-USING-DUP",           "R-DROP-DUP-CLAUSE" },
    { "E-ENUM-DOT",            "R-CLOSE-VARIANT" },      // 갈래마다 `.` 을 붙인다   // ★ WO-0221 — 잎에 권한을 안 댔다: 받은 권한을 첫 피연산자로 적는다
    { "E-EFFECT-NO-CAP",       "R-ADD-CAP" },
    { "E-ENTRY-CAP",           "R-USE-SUPPORTED-CAP" },
    { "E-FN-CAP",              "R-DROP-CAP-PARAM" },

    // 영역 — "여덟 중 하나를 골라라"
    // ★ `region <이름> <종류>` 의 종류는 닫힌 어휘 여덟이다(2026-08-31, 원장 N-03).
    //   고침은 하나뿐이다: 여덟 중 뜻이 맞는 것으로 바꾼다. 그래서 수리가 있다.
    { "E-REGION-KIND",         "R-USE-REGION-KIND" },

    // 효과 — "무엇을 적어라 / 지워라"
    { "E-ASM-NOEFFECT",        "R-DECLARE-EFFECT-UNSAFE" },
    { "E-FFI-NOEFFECT",        "R-DECLARE-EFFECT-UNSAFE" },
    { "E-MMIO-NOEFFECT",       "R-DECLARE-EFFECT-DEVICE" },
    { "E-ISR-EFFECT",          "R-DECLARE-EFFECT-DEVICE" },
    { "E-RESERVE-NOEFFECT",    "R-DECLARE-EFFECT-STATE" },
    { "E-UNSAFE-UNDECLARED",   "R-MARK-UNSAFE" },
    { "E-ASM-NOUNSAFE",        "R-MARK-UNSAFE" },
    { "E-FFI-NOUNSAFE",        "R-MARK-UNSAFE" },
    { "E-UNSAFE-UNUSED",       "R-DROP-UNSAFE" },
    { "W-EFFECT-OVER",         "R-DROP-EFFECT" },
    { "E-EFFECT-REDUNDANT",    "R-DROP-EFFECT" },
    { "E-EFFECT-DUP",          "R-DROP-EFFECT" },
    { "E-TRAIT-EFFECT",        "R-DROP-EFFECT" },
    { "E-EFFECT-NONE-MIX",     "R-DROP-EFFECT-NONE" },
    { "E-EFFECT-UNDEF",        "R-USE-KNOWN-EFFECT" },
    { "E-EFFECT-CALC",         "R-CALC-TO-PROC" },
    { "E-EFFECT-PURITY",       "R-HANDLER-TO-PROC" },
    { "E-TIER-EFFECT",         "R-RAISE-TIER" },

    // 이름
    { "E-NAME-ASCII",          "R-RENAME-ASCII" },
    { "E-NAME-BUILTIN",        "R-RENAME" },
    { "E-NAME-DOTTED",         "R-RENAME" },
    { "E-NAME-DUP",            "R-RENAME" },
    { "E-NAME-KEYWORD",        "R-RENAME" },   // 낱말을 이름으로 — 답은 하나다: 다른 이름을 쓴다
    { "E-NAME-SHADOW",         "R-RENAME" },
    { "E-NAME-VENDOR-RESERVED","R-RENAME" },
    { "E-NAME-WILDCARD",       "R-RENAME" },
    { "E-NAME-COLLISION",      "R-RENAME-IMPORT" },
    { "E-NAME-QUALIFIER",      "R-QUALIFY-WITH-TYPE" },
    { "E-METHOD-UNDEF",        "R-SHORTEN-NAME" },

    // 없는 것을 선언하라
    { "E-TYPE-UNDEF",          "R-DECLARE-TYPE" },
    { "E-FN-UNDEF",            "R-DECLARE-OP" },
    { "E-CONTRACT-UNDEF",      "R-DECLARE-OP" },
    { "E-TRAIT-UNDEF",         "R-DECLARE-TRAIT" },
    // ★★ expr 섬(RFC-0091) — 둘 다 **수리가 코드로 정해진다**: 문맥을 볼 필요가 없다.
    //   `a lt b lt c` 는 언제나 `(a lt b) and (b lt c)` 로 갈라 쓰는 것이 답이고,
    //   `len d ge 4` 는 언제나 op 호출을 괄호로 묶는 것이 답이다.
    // ★★ bool (RFC-0092) — 둘 다 수리가 **코드로 정해진다**: 수를 조건/논리에 쓴 것이므로
    //   무엇을 견주는지 적으면 된다(`ne x 0`). 문맥을 볼 필요가 없다.
    // ★ 재귀 struct (RFC-0093) — 수리가 코드로 정해진다: 포인터가 없으니 **색인**을 쓴다.
    { "E-STRUCT-CYCLE",        "R-USE-INDEX" },
    // ★ 간접 순환도 지금의 수리는 같다(색인으로 짓는다). **이유가 다를 뿐**이다 —
    //   레이아웃이 아니라 수명 정책이라서, 언젠가 storage-ref 가 오면 이 수리가 바뀐다.
    //   (RFC-0104 §8-1 · §8-2. 그때 이 줄을 고치는 것이 신호다.)
    { "E-STRUCT-REF-UNMANAGED", "R-USE-INDEX" },
    { "E-TYPE-COND",           "R-USE-COMPARISON" },
    { "E-TYPE-LOGICAL",        "R-USE-COMPARISON" },
    { "E-EXPR-CHAIN",          "R-SPLIT-COMPARISON" },
    // ★ 섬에는 단항이 없다 — 고치는 법은 **접두 op 을 쓰는 것**이다(`neg`·`not`·`bit_not`).
    { "E-EXPR-UNARY",          "R-USE-PREFIX-OP" },
    { "E-REGION-UNDEF",        "R-ADD-REGION-PARAM" },
    { "E-OPT-DEPENDS",         "R-DECLARE-OPTION" },
    { "E-CONFIG-UNDEF",        "R-NAME-OPTION" },
    { "E-ERR-UNDEF",           "R-DECLARE-ERROR" },
    { "E-ERR-UNDECLARED",      "R-DECLARE-ERROR" },
    { "E-ENUM-NOVARIANT",      "R-USE-DECLARED-VARIANT" },
    { "E-MATCH-UNDEF",         "R-USE-DECLARED-VARIANT" },
    { "E-ENUM-NOFIELD",        "R-USE-DECLARED-FIELD" },
    { "E-TYPE-FIELD",          "R-USE-DECLARED-FIELD" },
    { "E-VISIBILITY",          "R-EXPORT-OP" },
    { "E-CFG-UNKNOWN-PROP",    "R-USE-KNOWN-PROP" },
    { "E-REQ-UNDEF",           "R-DECLARE-CONTRACT-NAME" },
    { "E-ENS-UNDEF",           "R-DECLARE-CONTRACT-NAME" },

    // 타입 — 변환·일치·가변성
    { "E-TYPE-MIX",            "R-CONVERT-EXPLICIT" },
    { "E-TYPE-NOMINAL",        "R-CONVERT-NEWTYPE" },
    // ★ 같은 틀의 **다른 인스턴스**(X-0009). 수리는 문맥 없이도 정해진다: 선언을 **값과 같은
    //   인스턴스**로 적는 것이다(변환이 아니다 — 레이아웃이 달라 변환할 것이 없다).
    { "E-TYPE-INSTANCE",       "R-MATCH-TYPE" },
    // ★ 브랜드 재사용(RFC-0104 §8-2). 수리는 문맥 없이 정해진다: **새 `newtype` 을 하나 더
    //   선언해 이 자리에 쓰는 것**이다. 브랜드는 자료를 안 나르므로 하나 더 두는 값이 0 이다.
    { "E-BRAND-REUSED",        "R-NEW-BRAND" },
    // ★ 서로 다른 명명 타입(X-0010). 수리는 같다 — **선언을 값의 타입으로** 적는 것이다.
    //   (표현이 같아도 뜻이 다르므로 "변환" 은 수리가 아니다: 무엇으로 변환할지는 사람이 정한다.)
    { "E-TYPE-STRUCT",         "R-MATCH-TYPE" },
    // ★ `option` ↔ `result`. 수리는 **받은 것을 풀거나 선언을 맞추는 것**이고, 둘 다
    //   "타입을 맞춰라" 의 실물이다 — 변환할 값이 따로 있는 것이 아니다.
    { "E-TYPE-WRAP",           "R-MATCH-TYPE" },
    { "E-TYPE-SIGN",           "R-WIDEN-SIGNED" },
    { "E-TYPE-ELEM",           "R-USE-VIEW-ARRAY" },     // 선언한 원소의 슬라이스를 주거나, 바이트 슬라이스를 `view_array` 로 본다
    { "E-TYPE-WIDTH",          "R-NARROW-EXPLICIT" },
    { "E-SHIFT-SIGNED",        "R-NARROW-EXPLICIT" },   // 2026-11-08 · 정본 §6.3.5 (4a) — 칸 수를 부호 없는 타입으로 명시적으로 바꾼다
    { "E-LIT-RANGE",           "R-SMALLER-LITERAL" },
    { "E-TYPE-KIND",           "R-USE-SELECT" },
    { "E-TYPE-ARG",            "R-MATCH-TYPE" },
    { "E-TYPE-RETURN",         "R-MATCH-TYPE" },
    { "E-TYPE-SET",            "R-MATCH-TYPE" },
    { "E-TYPE-VAR",            "R-MATCH-TYPE" },
    { "E-TYPE-MUT",            "R-DECLARE-MUT" },
    { "E-TYPE-ARGMUT",         "R-DECLARE-MUT" },
    { "E-TYPE-RETMUT",         "R-DECLARE-MUT" },
    { "E-TYPE-REF",            "R-DECLARE-MUTREF" },
    { "E-IMMUTABLE",           "R-LET-TO-VAR" },
    { "E-TYPE-TRY",            "R-USE-RESULT" },
    { "E-TYPE-MASK",           "R-USE-COMPARE" },
    { "E-TYPE-LANES",          "R-MATCH-LANES" },
    { "E-TYPE-ALIGN",          "R-USE-POW2-ALIGN" },
    // ★ 타깃 정렬이 공개 표면에 나왔다(RFC-0104 §8-7). 수리는 문맥 없이 정해진다:
    //   **경계 타입에는 리터럴 정렬**을 적는다(타깃 정렬이 필요하면 그 타입을 내부에 둔다).
    { "E-ABI-TARGET-ALIGN",    "R-USE-LITERAL-ALIGN" },
    // ★ 상수만으로 이미 거짓인 계약(RFC-0104 §8-3). 수리는 문맥 없이 정해진다:
    //   **그 자리의 상수를 계약이 허용하는 값으로 바꾼다**(bit 예산이면 합을 word 안으로).
    { "E-CONTRACT-IMPOSSIBLE",  "R-FIX-CONST-ARG" },
    { "E-TYPE-CYCLE",          "R-BREAK-ALIAS-CYCLE" },
    { "E-TYPE-DECL",           "R-USE-STRUCT-FORM" },
    { "E-TYPE-ITER",           "R-ITER-SLICE" },
    { "E-TYPE-LAYOUT",         "R-USE-KNOWN-LAYOUT" },
    { "E-TYPE-BITCAST",        "R-USE-PLAIN-TYPE" },
    { "E-TYPE-LIMIT",          "R-SPLIT-STRUCT" },
    { "E-TYPE-RANGE",          "R-FIX-RANGE" },
    { "E-BITOP-TYPE",          "R-USE-INTEGER" },
    { "E-SHIFT-RANGE",         "R-BOUND-SHIFT" },
    { "E-VEC-QUAL",            "R-DROP-QUALIFIER" },
    { "E-BOUND-UNSAT",         "R-SATISFY-BOUND" },
    { "E-ATOMIC-ORDER",        "R-USE-KNOWN-ORDER" },
    // ★ RFC-0150 재검토 §8-41 (2026-10-25) — 고침은 하나뿐이다: 이름 없는 구조체 값을 먼저 이름에 묶고 그 칸을 본다.
    { "E-VIEW-TEMP",           "R-NAME-THE-VALUE" },
    { "E-ACCESS-MODE",         "R-DECLARE-WRITE-ACCESS" },

    // 소유 · 차용
    { "E-OWN-MOVED",           "R-COPY-OR-REORDER" },
    { "E-OWN-JOIN",            "R-CONSUME-BOTH-PATHS" },
    { "E-OWN-PARTIAL",         "R-MOVE-WHOLE" },
    // ★ 낱말이 없다 — 수리는 **그 낱말을 적는 것**이다(값을 바꾸는 일이 아니다).
    { "E-OWN-BARE",            "R-DECLARE-OWNED" },
    { "E-OWN-INCOMPLETE",      "R-ADD-DROP" },
    { "E-BORROW-ESCAPE",       "R-KEEP-IN-BORROW" },
    { "E-BORROW-EXCL",         "R-END-BORROW-FIRST" },
    { "E-EXCL",                "R-END-BORROW-FIRST" },
    { "E-EXCL-MOVED",          "R-END-BORROW-FIRST" },
    { "E-ESCAPE",              "R-RETURN-VALUE" },
    // ★ `mut ref slice` 가 **유일하게** 더 주는 것은 호출자의 서술자를 갈아끼우는 일이고,
    //   그 뜻을 정직하게 말하는 길은 **반환값** 하나뿐이다(E-ESCAPE 와 같은 수리).
    //   ☞ "원소만 쓰려던 것이면 `mut slice`" 는 애초에 거절되지 않는 **다른 코드**이므로
    //     수리가 갈리지 않는다 — 지어낸 수리가 아니라 진단이 이미 말하던 것이다.
    { "E-MREF-SLICE",          "R-RETURN-VALUE" },
    { "E-REGION-ESCAPE",       "R-COPY-OUT-OF-REGION" },
    { "E-REG-WRITE",           "R-DECLARE-ALLOC-REGION" },
    { "E-REG-ORIGIN",          "R-DECLARE-ORIGIN-PARAM" },
    { "E-REG-DISJOINT",        "R-SEPARATE-DISJOINT-ARGS" },

    // match · enum
    { "E-MATCH-INEXHAUSTIVE",  "R-ADD-MISSING-CASE" },
    { "E-MATCH-REDUNDANT",     "R-DROP-CASE" },
    { "E-MATCH-ARITY",         "R-BIND-ONE-PAYLOAD" },
    { "E-MATCH-ORBIND",        "R-SAME-ENUM-ORBIND" },
    { "E-ENUM-UNCHECKED",      "R-GUARD-VARIANT" },
    { "E-ENUM-VARIANT",        "R-GUARD-VARIANT" },
    { "E-ENUM-ARITY",          "R-MATCH-PAYLOAD-ARITY" },
    { "E-ENUM-PAYLOAD",        "R-SINGLE-WORD-PAYLOAD" },
    { "E-ENUM-INFINITE",       "R-BREAK-RECURSION" },

    // 계약
    { "E-CONTRACT-DEAD",       "R-DROP-ERROR" },
    { "E-CONTRACT-MODE",       "R-USE-KNOWN-MODE" },
    { "E-REQ-UNSUP",           "R-SIMPLIFY-CONTRACT" },
    { "E-ENS-UNSUP",           "R-SIMPLIFY-CONTRACT" },
    { "E-GUARD-FALLTHROUGH",   "R-LEAVE-IN-ELSE" },
    { "W-UNBOUND",             "R-ADD-SATISFIES" },

    // 쪼개기(parallel)
    { "E-PAR-WRITE",           "R-OWN-ELEMENT-ONLY" },
    { "E-PAR-READ",            "R-OWN-ELEMENT-ONLY" },
    { "E-PAR-CARRY",           "R-OWN-ELEMENT-ONLY" },
    { "E-PAR-ASSOC",           "R-USE-ASSOCIATIVE" },
    { "E-PAR-FLOAT",           "R-DROP-PARALLEL" },
    { "E-PAR-NOLOOP",          "R-ADD-INDEX-LOOP" },

    // 동시성
    { "E-CONC-ALONE",          "R-ADD-PEER-TASK" },
    { "E-CONC-DEADLOCK",       "R-ADD-SENDER" },
    { "E-SPAWN-SCOPE",         "R-WRAP-TASK-GROUP" },
    { "E-CHAN-UNBOUNDED",      "R-BOUND-CHANNEL" },
    { "E-LOCK-NOTYET",         "R-USE-ACTOR" },
    { "E-ACTOR-FAILURE",       "R-DROP-DUP-CLAUSE" },
    { "E-ACTOR-MAILBOX",       "R-DROP-DUP-CLAUSE" },

    // 인터럽트
    { "E-ISR-CALLED",          "R-DROP-CALL" },
    { "E-ISR-PARAMS",          "R-DROP-PARAMS" },
    { "E-ISR-OUTPUT",          "R-VOID-OUTPUT" },

    // 어셈블리 · 명령어 집합
    { "E-ASM-BIND",            "R-BIND-OPERAND" },
    { "E-ASM-UNBOUND",         "R-BIND-OPERAND" },
    { "E-ASM-UNUSED",          "R-DROP-OPERAND" },
    { "E-ASM-OPERAND",         "R-USE-OPERAND-FORM" },
    { "E-ASM-BODY",            "R-ONE-TEXTLIT" },
    { "E-ASM-TARGET",          "R-NAME-ISET" },
    { "E-ASM-TARGET-UNKNOWN",  "R-USE-KNOWN-TARGET" },
    { "E-ASM-OPTLIE",          "R-DROP-OPTION-PURE" },
    { "E-TARGET-ISET",         "R-USE-KNOWN-ISET" },
    { "E-TARGET-INTRIN",       "R-CHANGE-TARGET" },

    // C 경계
    { "E-FFI-BODY",            "R-DROP-BODY" },
    { "E-FFI-TYPE",            "R-USE-ABI-TYPE" },
    { "E-FN-NOTEXPORT",        "R-EXPORT-EXTERN" },
    { "E-FN-VALUE",            "R-NAME-OP" },

    // 빌드 · 프로파일 · 매니페스트
    { "E-BUILD-MODE",          "R-USE-KNOWN-VALUE" },
    { "E-BUILD-TIER",          "R-USE-KNOWN-VALUE" },
    { "E-PROFILE-UNKNOWN",     "R-USE-KNOWN-VALUE" },
    { "E-PROFILE-LEVEL",       "R-RAISE-PROFILE" },
    { "E-CONFIG-DEPENDS",      "R-ENABLE-DEPENDENCY" },
    { "E-CONFIG-TYPE",         "R-USE-DECLARED-OPTION-TYPE" },
    { "E-OPT-TYPE",            "R-USE-DECLARED-OPTION-TYPE" },
    { "E-OPT-UNUSED",          "R-DROP-OPTION" },
    { "E-PKG-DUP",             "R-DROP-DUP-KEY" },
    { "E-PKG-FORM",            "R-USE-PACKAGE-FORM" },
    { "E-PKG-KEY",             "R-USE-KNOWN-KEY" },
    { "E-PKG-NONAME",          "R-ADD-PACKAGE-NAME" },
    { "E-PKG-NOVERSION",       "R-ADD-PACKAGE-VERSION" },
    { "E-PKG-VERSION",         "R-USE-SEMVER" },

    // 타깃이 못 하는 것 — 프로그램을 바꾸거나 타깃을 바꾼다
    { "E-HEAP-NOHOST",         "R-USE-FIXED-WINDOW" },
    { "E-HEAP-NOCAP",          "R-ADD-HEAP-CAP" },
    { "E-ATOMIC-NOCAP",        "R-ADD-ATOMIC-CAP" },
    { "E-FLOAT-NOFLOAT",       "R-USE-FIXED-POINT" },
    { "E-CAP-NOHOST",          "R-DROP-OS-CAP" },
    { "E-MMIO-NOHOST",         "R-CHANGE-TARGET" },
    { "E-RESERVE-NOHOST",      "R-CHANGE-TARGET" },
    { "E-MMIO-PERM",           "R-DROP-WRITE" },
    { "E-MMIO-NOBASE",         "R-ADD-BASE" },

    // 문법 · 어휘 — 닫아라 / 고쳐라
    { "E-BLOCK-UNCLOSED",      "R-ADD-END" },
    { "E-PAREN-UNCLOSED",      "R-CLOSE-PAREN" },
    { "E-PAREN-ESCAPE",        "R-CLOSE-PAREN" },
    { "E-PAREN-STRAY",         "R-DROP-PAREN" },
    // ★ X-0052 ⓐ — `end`·`do` 뒤의 점은 닫을 것이 없다. 수리는 하나: 지운다.
    // ★ 2026-09-25 — `end` 는 자기 `do` 만 닫는다: 닫히지 않은 문장은 자기 점을 받고, 머리 없는 블록은 머리를 받는다.
    { "E-DOT-MISSING",         "R-ADD-DOT" },
    { "E-BLOCK-NOHEAD",        "R-ADD-HEAD" },
    { "E-STR-UNTERM",          "R-CLOSE-STRING" },
    { "E-CHAR-UNTERM",         "R-CLOSE-STRING" },
    // ★ 구분자가 자릿수 사이가 아닌 자리에 있다 — 수리는 **하나뿐이다: 지운다.**
    //   («옮긴다» 가 아니다: 어디로 옮길지는 저자의 뜻이고, 지우면 언제나 같은 값이 남는다.)
    { "E-NUM-SEP",             "R-DROP-SEPARATOR" },
    // ★ 중첩이 처리기가 세는 깊이를 넘었다 — 수리는 **이름을 붙여 쪼개는 것**이다.
    //   («깊이를 줄여라» 가 아니라 «단계에 이름을 줘라»: 그래야 사람이 읽을 수도 있다.)
    { "E-NEST-DEPTH",          "R-SPLIT-INTO-STEPS" },
    // ★ 넓히기 표(§6.2.5)를 어긴 셋 — 수리는 **다른 낱말을 쓰는 것**이고 어느 낱말인지가
    //   위반의 종류로 정해진다. 갈래를 넘거나 부호를 바꾸려면 `cast`, 좁히려면 `narrow`.
    { "E-WIDEN-KIND",          "R-USE-CAST" },
    { "E-WIDEN-SIGN",          "R-USE-CAST" },
    { "E-WIDEN-NARROW",        "R-USE-NARROW" },
    { "E-STR-NEWLINE",         "R-CLOSE-STRING" },
    { "E-STR-ESCAPE",          "R-FIX-ESCAPE" },
    { "E-TEXTLIT-TERM",        "R-CLOSE-TEXTLIT" },
    { "E-TEXTLIT-UNTERM",      "R-CLOSE-TEXTLIT" },
    { "E-TEXTLIT-TAIL",        "R-CLOSE-TEXTLIT" },
    { "E-TEXTLIT-OPENER",      "R-CLOSE-TEXTLIT" },
    { "E-NOTE-TAIL",           "R-CLOSE-NOTE" },
    { "E-NOTE-TERM",           "R-CLOSE-NOTE" },
    { "E-NOTE-UNTERM",         "R-CLOSE-NOTE" },
    { "E-DOT-DOUBLE",          "R-USE-METHOD-FORM" },
    { "E-FIELD-GLUED",         "R-USE-FIELD-FORM" },
    { "E-LEX-UTF8",            "R-FIX-UTF8" },
    { "E-TOPLEVEL",            "R-USE-DECL-HEAD" },
    { "E-STMT-NODO",           "R-ADD-DO-END" },
    { "E-CTRL-NODO",           "R-ADD-DO-END" },   // RFC-0113 R4 — 한 폼 몸을 `do … end` 로 감싼다
    // ★ RFC-0141 — 옛 철자의 수리(`lowentc --migrate` 가 그대로 한다)
    { "E-LET-BE",              "R-DROP-BE" },      // `let n be u64 5 .` → `let n u64 5 .`
    { "E-USING-OLD",           "R-USE-KEEP" },     // `using al be` → `use al` · `using al keep be` → `keep al`
    { "E-FOR-OLD",             "R-LOOP-HEAD" },    // `for i count …` → `repeat` · `for i range …` → `range` · `for i be … while … next …` → `cycle`
    { "E-NOT-IS-SOME",         "R-USE-IS-NONE" },  // RFC-0113 O5 — `not is_some x` → `is_none x`
    { "E-EFFECT-MISSING",      "R-INSERT-INFERRED-EFFECTS" },   // RFC-0113 R1 — `--doc` 의 inferred 를 절로
    { "E-BITSET-ADD",          "R-ADD-TO-INSERT" },   // RFC-0113 R5 — `add s n` → `bitset_insert s n`
    { "W-PROC-PURE",           "R-PROC-TO-FN" },      // RFC-0113 O3 — `proc … effects none .` → `fn …`
    { "W-VAR-NEVER-SET",       "R-VAR-TO-LET" },      // RFC-0113 O4 — 안 바뀌는 `var` → `let`
    { "E-CLOSER-EXTRA",        "R-DROP-DOT" },        // RFC-0113 R6 — 아무것도 안 닫는 점을 지운다
    { "E-NAME-CLAUSE",         "R-RENAME" },          // RFC-0113 R6 — 절 낱말을 입력 이름으로
    { "E-METHOD-RECV",         "R-ADD-RECEIVER" },
    { "E-FIELD-FORM",          "R-USE-FIELD-FORM" },
    { "W-COL0",                "R-MOVE-TO-COL0" },

    // 파이프라인
    { "E-PIPE-NO-TERMINAL",    "R-MOVE-BEFORE-TERMINAL" },
    { "E-PIPE-STAGE",          "R-USE-COMPTIME-COUNT" },
    { "E-FOLD-OP",             "R-NAME-OP" },
    { "E-PIPE-WITH",           "R-DROP-OPERANDS" },      // RFC-0121 — op 이름 뒤에는 `with <식>` 하나만
    { "E-PIPE-CONTEXT-ARG",    "R-MATCH-TYPE" },         // 문맥 자리의 매개변수 수·타입을 맞춘다
    { "E-PIPE-CONTEXT-TYPE",   "R-MATCH-TYPE" },         // 참조 없는 값(수·bool·열거의 구조체)으로 문맥을 적는다
    { "E-LOCAL-CAPTURE",       "R-PASS-AS-INPUT" },      // RFC-0121 — 바깥 값은 매개변수로 건넨다
    { "E-LOCAL-PLACE",         "R-MOVE-TO-TOP" },        // 본문 바로 아래로, 아니면 최상위로
    { "E-LOCAL-EXPORT",        "R-MOVE-TO-TOP" },        // 밖에서 쓰려면 최상위 선언

    // comptime
    { "E-COMPTIME-ARG",        "R-USE-LITERAL" },
    { "E-COMPTIME-NONCONST",   "R-SIMPLIFY-COMPTIME" },
    { "E-CONST-NOTCOMPTIME",   "R-SIMPLIFY-COMPTIME" },

    // 트레이트
    { "E-TRAIT-MISSING",       "R-IMPLEMENT-OP" },
    { "E-TRAIT-RECV",          "R-SATISFIES-ON-TYPE" },
    { "E-TRAIT-SIG",           "R-MATCH-TRAIT-SIG" },

    // 진입점 · 한계
    { "E-ENTRY-OUTPUT",        "R-RETURN-EXIT-STATUS" },
    { "E-ENTRY-PARAMS",        "R-CAP-INPUTS-ONLY" },
    { "E-IR-ARITY",            "R-FEWER-PARAMS" },
    { "E-IR-LOCALS",           "R-SPLIT-OP" },
    { "E-PARSE-LIMIT",         "R-SPLIT-OP" },     // ★ 2026-09-27 — 노드 아레나가 찼다: 단위를 나눈다
    { "E-EXPECT-PLACE",        "R-USE-CONTRACT" }, // ★ X-0072 — 시험 밖 expect: requires/ensures 로(또는 panic)
    { "E-LET-NOTYPE",          "R-WRITE-TYPE" },   // ★ RFC-0132 T1 — `let x be u64 300 .`
    { "E-IR-UNSUP",            "R-SHORTEN-LITERAL" },
    { "E-IR-EXTRA",            "R-DROP-OPERANDS" },
    { "E-VOCAB-REMOVED",       "R-USE-REPLACEMENT" },
    { "E-DEF-OLD",             "R-USE-REPLACEMENT" },   // 타입 선언은 제 낱말로 시작한다 — `def` 를 지운다
    { "E-TYPE-ORDER",          "R-USE-REPLACEMENT" },   // RFC-0155 §8-2 — 옛 차례 `array u8 4` → `array 4 u8`(`--fmt` 가 옮긴다)
    { "W-USE-EXTERNAL",        "R-INLINE-MODULE" },
    { "W-TEST-NOT-RUN",        "R-RUN-TESTS" },

    // VM 트랩 중 **수리가 코드로 정해지는 것** — 나머지는 아래 NOREPAIR 다
    { "E-VM-BOXPOOL",          "R-REDUCE-LIVE-VALUES" },
    { "E-VM-RECPOOL",          "R-REDUCE-LIVE-VALUES" },
    { "E-VM-STKPOOL",          "R-REDUCE-LIVE-VALUES" },
    { "E-VM-BSETPOOL",         "R-REDUCE-LIVE-VALUES" },
    { "E-VM-CHAN",             "R-REUSE-HANDLE" },
    { "E-VM-MBOX",             "R-REUSE-HANDLE" },
    { "E-VM-FILEPOOL",         "R-CLOSE-HANDLE" },
    { "E-VM-SOCKPOOL",         "R-CLOSE-HANDLE" },
    { "E-VM-DIV0",             "R-GUARD-ZERO" },
    { "E-VM-SHIFT",            "R-BOUND-SHIFT" },
    { "E-VM-BOUNDS",           "R-GUARD-INDEX" },
    { "E-VM-NONE",             "R-MATCH-BEFORE-UNWRAP" },
    { "E-VM-ERR",              "R-MATCH-BEFORE-UNWRAP" },
    { "E-VM-READONLY",         "R-DECLARE-MUTREF" },
    { "E-VM-DEPTH",            "R-REDUCE-RECURSION" },
    { "E-VM-STACK-BUDGET",     "R-REDUCE-RECURSION" },
    { "E-VM-OOM",              "R-REDUCE-RECURSION" },
    { "E-VM-STACK",            "R-REDUCE-RECURSION" },
    { "E-VM-ASM",              "R-RUN-NATIVE" },
    { "E-VM-EXTERN",           "R-RUN-NATIVE" },
    { "E-VM-MMIO",             "R-RUN-NATIVE" },
    { "E-VM-CSTR",             "R-RUN-NATIVE" },
    { "E-VM-RESERVE",          "R-RUN-NATIVE" },
    { "E-VM-ARITY",            "R-MATCH-ARITY" },
    { "E-VM-UNDEF",            "R-DECLARE-OP" },
    { "E-VM-FMODE",            "R-USE-KNOWN-VALUE" },
    { "E-VM-FWHENCE",          "R-USE-KNOWN-VALUE" },
    { "E-VM-FD",               "R-USE-KNOWN-VALUE" },
    { "E-VM-CHAN-EMPTY",       "R-ADD-SENDER" },
    { "E-VM-CHAN-FULL",        "R-ADD-RECEIVER" },
    { "E-VM-DEADLOCK",         "R-ADD-SENDER" },
    { "E-VM-MAILBOX-FULL",     "R-BOUND-CHANNEL" },
    { "E-VM-AWAIT",            "R-USE-JOB-HANDLE" },
    { "E-VM-HANDLE-ZERO",      "R-USE-JOB-HANDLE" },   // 비워 둔 핸들(0) — 흐름 · 채널을 받은 핸들을 준다(정본 §10.3 (2d))
    { "E-VM-FHANDLE",          "R-USE-OPEN-HANDLE" },
    { "E-VM-SHANDLE",          "R-USE-OPEN-HANDLE" },
    { "E-VM-REACTOR",          "R-USE-OPEN-HANDLE" },
    { "E-VM-UNSUP",            "R-STAY-IN-CORE" },
    { "E-VM-EXCL",             "R-END-BORROW-FIRST" },
    { "E-VM-DANGLING",         "R-RETURN-VALUE" },
    { "E-VM-TYPE",             "R-USE-RESULT" },
    { "E-VM-FIELD",            "R-USE-DECLARED-FIELD" },
    { "E-VM-VIEW",             "R-MATCH-ELEM-SIZE" },
    { "E-VM-ALIGN",            "R-ALIGN-BASE" },
    { "E-VM-CONTRACT",         "R-FIX-ARGUMENT" },
    { "E-VM-OVERFLOW",         "R-WIDEN-SIGNED" },
    { "E-VM-SCHED-LOOP",       "R-STOP-RESENDING" },
    // ★ 2026-09-16 ~ 09-27 에 생긴 코드 — 2026-09-28 t4 게이트가 «분류 안 됨» 41 개로 잡았다(그 사이 t4 가 이 검사까지 못 갔다).
    //   고침이 하나로 정해지는 것만 여기에 둔다. 나머지는 NOREPAIR 에 이유와 함께.
    { "E-ABSORB-NOCONTRACT",   "R-ADD-REQUIRES" },       // 흡수 op 의 문에 `requires` 하나 이상
    { "E-ABSORB-NOREF",        "R-ADD-REFERENCE" },      // `reference <op> .` — 순수 Lowent 기준 구현
    { "E-ABSORB-NOWHY",        "R-ADD-WHY" },            // `why "…" .` — 비지 않은 이유
    { "E-ACTOR-FIELD",         "R-READ-BY-MESSAGE" },    // 상태를 돌려주는 op 을 actor 에 두고 메시지로 읽는다
    { "E-ACTOR-UNINIT",        "R-SEND-INIT-FIRST" },    // 그 칸을 `set` 하는 메시지를 먼저 보낸다
    { "E-BUILTIN-BARE",        "R-USE-CALL-BUILTIN" },   // `call_builtin <이름> …`
    { "E-BUILTIN-NAME",        "R-USE-KNOWN-BUILTIN" },  // 닫힌 집합의 이름을 첫 피연산자로
    { "E-CAP-LOCAL",           "R-PASS-CAP-PARAM" },     // 지역 이름 대신 받은 매개변수를 잎에 건넨다
    { "E-CAP-OUTPUT",          "R-PASS-CAP-PARAM" },     // 권한을 내놓지 않고, 쓰는 op 이 입력으로 받는다
    { "E-FFI-LINK",            "R-ADD-LINK" },           // `link "<C 이름>" .`
    { "E-FOLD-ORDER",          "R-MATCH-TYPE" },         // 첫 입력을 출력과 같은 타입으로
    { "E-INPLACE-FORM",        "R-USE-INPLACE-FORM" },   // `inplace <쓰는 mut 입력> <읽는 입력> .`
    { "E-INVALIDATES-FORM",    "R-USE-INVALIDATES-FORM" }, // `invalidates <입력 하나> .`
    { "E-MMIO-PLAIN",          "R-USE-VOLATILE" },       // `read_volatile` / `write_volatile`
    { "E-MONO-NOTYPE",         "R-ADD-TYPE-ARG" },       // 부르는 자리에 타입을 먼저 적는다
    { "E-NAME-SCOPE",          "R-DECLARE-BEFORE-BLOCK" }, // 블록 앞에서 선언하고 안에서 `set`
    { "E-PAR-CALL",            "R-DROP-PARALLEL" },        // 나누어 부를 수 없는 op — `parallel` 을 지우면 순차로 부른다(답은 그대로다)
    { "E-PAR-FORM",            "R-DROP-PARALLEL" },        // 나눌 수 있는 꼴이 아니다 — 절을 지우면 순차로 돈다(답은 그대로다)
    { "E-PAR-IDENTITY",        "R-START-FROM-IDENTITY" },  // 항등원에서 시작하고 치우침은 루프 뒤에 한 번
    // ★ RFC-0171 — `parallel do` 와 `end` 두 줄을 지우면 갈래가 적힌 차례대로 돈다. 답은 그대로다(VM 이 이미 그렇게 돈다) — 나란히 안 돌 뿐이다
    { "E-PARDO-ESCAPE",        "R-DROP-PARALLEL-DO" },
    { "E-PARDO-CONFLICT",      "R-DROP-PARALLEL-DO" },
    { "E-PARDO-MAY-TRAP",      "R-DROP-PARALLEL-DO" },
    { "E-PARDO-BREACH",        "R-DROP-PARALLEL-DO" },
    { "E-PIPE-PRED",           "R-USE-COMPARISON" },     // 물음을 비교로 적는다(`ne x 0`)
    { "E-BULK-SOURCE",         "R-MATCH-TYPE" },         // `bulk` 원천/짝을 `slice` 나 `array` 로 바꾼다
    { "E-BULK-ORDER",          "R-MOVE-BEFORE-TERMINAL" }, // `skip`/`take`/`enumerate` 를 `filter` 앞으로 옮긴다
    { "E-STMT-ELSE",           "R-MOVE-ELSE-INSIDE" },   // `if c . do … else … end`
    { "E-TYPE-REFVAL",         "R-DEREF" },              // `deref <이름>` 으로 읽는다
    { "E-ARRAY-SET",           "R-USE-INDEX" },          // 배열은 다시 묶지 않는다 — `set (index buf i) v`
    { "E-USE-ALIASED",         "R-USE-ALIAS-NAME" },     // `as` 로 붙인 이름으로 적는다
    { "E-VEC-SPLAT",           "R-BIND-OPERAND" },       // 레인 수를 적은 바인딩으로 먼저 묶는다
    { "E-VIEW-INVALIDATED",    "R-RETAKE-VIEW" },        // 그 호출 뒤에 뷰를 다시 얻는다
};

// ── **수리가 없다** — 그리고 왜 없는지 (게이트가 이 목록도 읽는다) ──────────────
// ☞ 이 목록에 있는 것은 *"아직 안 적었다"* 가 아니라 *"코드만으로는 정할 수 없다"* 이다.
static const low_repair_row_t NOREPAIR[] = {
    { "E-CONTRACT-STATIC",  "인자의 범위를 알려 줄지(`guard` · 자기 `requires`), `static` 을 떼고 실행 검사에 맡길지는 쓴 사람만 정한다(정본 §6.4)" },
    { "E-IR-UNDEF",         "한 코드가 여러 뜻을 낸다(없는 이름 · 없는 타입 · 받지 않는 메시지). 메시지를 받지 않는 자리만 방출할 때 `R-DECLARE-HANDLER` 를 싣고, 비슷한 이름이 있으면 `edit` 가 따로 간다" },
    // ★ RFC-0159 (2026-11-19) — `object` · `dyn`. 고칠 꼴이 저자의 뜻에 달렸다(어느 트레이트 · 어느 타입 · 효과를 적을지).
    { "E-DYN-EFFECT",       "`effects … dyn .` 을 적을지(실행 중에 고른다고 서명에 밝힌다), 아니면 트레이트 경계(`input comptime t type .` + `requires <트레이트> t.`)로 번역 때 고를지는 저자의 뜻이다(RFC-0159)" },
    { "E-DYN-RECV",         "받는 값을 `object <트레이트>` 로 적은 이름에 담을지, 타입을 알고 있으니 `method` 로 부를지는 저자의 뜻이다(RFC-0159)" },
    { "E-DYN-OP",           "트레이트에 op 을 더할지, 다른 이름을 부를지는 저자의 뜻이다(RFC-0159)" },
    { "E-DYN-NOTSAT",       "그 타입에 `satisfies <트레이트> .` 와 op 들을 더할지, 다른 값을 담을지는 저자의 뜻이다(RFC-0159)" },
    { "E-DYN-LIT",          "값을 타입을 적은 이름에 먼저 묶어야 한다 — 어느 타입으로 적을지는 저자가 안다(타입은 짐작하지 않는다 · RFC-0159)" },
    { "E-DYN-TRAIT",        "트레이트의 서명을 바꿀지(첫 입력 `self` · 낱말 하나의 타입), `object` 대신 트레이트 경계로 번역 때 고를지는 저자의 뜻이다(RFC-0159 D3)" },
    { "E-DYN-NOIMPL",       "어느 타입이 그 트레이트를 갖출지는 저자의 뜻이다(RFC-0159)" },
    { "E-DYN-MODULE",       "갖춘 타입을 트레이트의 모듈로 옮길지는 저자의 뜻이다 — 이 판의 테두리다(RFC-0159 §5)" },
    { "E-DYN-NAME",         "그 이름은 처리기가 `object <트레이트>` 의 값에 준다 — 저자의 이름을 무엇으로 바꿀지는 저자가 정한다(RFC-0159)" },
    { "E-DYN-FFI",          "C 가 돌려주는 값은 태그를 검사할 수 없다 — Lowent 이 만든 값을 C 가 채우게 하거나, 칸을 받아 이쪽에서 `object` 를 만든다(RFC-0159 §9-12)" },
    { "E-DYN-FIELD",        "칸을 슬라이스 · 배열 · 구조체로 둘지는 저자의 설계다 — 이 판의 `object` 는 칸을 나란히 두는 기록이라 0 값을 적을 수 있는 칸만 받는다(RFC-0159 §9-14)" },
    { "E-DYN-FORM",         "`dyn <값> <op 이름>. <인자> .` · `object <트레이트> <값> .` 가운데 무엇을 뜻했는지 기계로 정해지지 않는다(RFC-0159)" },
    { "W-FLOAT-UNTESTED",   "경고다 — 프로그램에 고칠 것이 없다. 그 대상의 소프트웨어 `f32` 를 실행해 재는 것은 처리기의 일이다(RFC-0157 §8-8). 답이 이상하면 개발자에게 알린다" },
    { "E-FLOAT-NOTYET",     "진짜 고침은 처리기가 그 대상의 소프트웨어 `f32` 를 짓는 것이다(RFC-0157 §8-8). 그 전에 대상을 바꿀지 · 고정소수점으로 셀지는 프로그램의 뜻이라 기계로 고칠 수 없다" },
    { "E-VM-ARG",           "고칠 것은 소스가 아니라 명령줄의 인자다 — 정수 매개변수에 `1.5` 를 줬다. 정수를 줄지, 매개변수를 부동으로 바꿀지는 쓰는 사람의 뜻이다(정본 §6.2.4 (3) · 2026-11-02)" },
    { "E-INCLUDE-PLACE",    "그 바이트를 어느 번역 때 도는 `fn` 에 먹일지(같은 바이트를 돌려주는 `fn` 에 넣어 상수로 둘지, 표를 짓는 `fn` 에 줄지)는 저자의 뜻이라 기계로 한 가지가 정해지지 않는다(RFC-0015 §6.4)" },
    { "E-ATOMIC-TARGET",    "더 좁은 원소로 바꿀지 · 잠금을 쓸지 · 대상을 바꿀지는 프로그램의 뜻이라 기계로 고칠 수 없다(RFC-0054 §8-8)" },
    { "E-INT128-TARGET",    "대상을 바꿀지 · 수를 `u64` 둘로 나를지는 프로그램의 뜻이라 기계로 고칠 수 없다(RFC-0151)" },
    { "E-INT128-PLACE",     "그 칸 · 원소를 두 `u64` 로 나눌지 · 구조를 바꿀지는 프로그램의 뜻이라 기계로 고칠 수 없다(RFC-0151 §9.4)" },
    { "E-TYPE-UNBUILT",     "그 타입 낱말은 정본 §6.2.25(원소로 쓴 `bits` 는 §6.2.24 (7) · 저자의 타입에 준 `matrix` · `fn` · `cap` 들은 §6.2.26 (4c))가 뜻만 정하고 아직 짓지 않았다 — 무엇으로 바꿀지(정수 · 바이트 조각 · 값을 담는 열거)는 프로그램의 뜻이라 기계로 한 가지가 정해지지 않는다(2026-11-12)" },
    { "E-UNSAFE-UNBUILT",   "그 낱말은 정본 §6.9.4 가 뜻만 정하고 아직 짓지 않았다 — 무엇으로 바꿀지(조각 · 창 · `extern` op)는 프로그램의 뜻이라 기계로 한 가지가 정해지지 않는다(2026-11-12)" },
    { "E-TYPE-NONZERO",     "제수가 0 일 때 무엇을 할지(멈출지 `div` · 갈래를 나눌지 `nonzero_of` 로 묻기)는 프로그램의 뜻이라 기계로 한 가지가 정해지지 않는다(정본 §6.3.6 (2) · 2026-11-11)" },
    { "W-POOL-LOOP",        "고칠 자리는 반복을 참조가 없는 op 으로 옮기는 것인데, 어디서 자를지는 저자의 뜻이라 기계로 한 가지가 정해지지 않는다(RFC-0150 §8-11)" },
    { "E-POOL-BOUND",       "줄일 값이 어느 것인지(부름을 나눌지 · 값을 다시 쓸지)는 프로그램의 뜻이라 기계로 고칠 수 없다(RFC-0150 §8-11)" },
    { "W-BUILTIN-APP",      "감싼 op 이 있으면 진단이 그 이름을 대지만 인자의 차례 · 권한 · 답의 모양(`bool` · `option` · `result`)이 감싸개마다 달라 기계로 한 가지 고침이 정해지지 않는다. 감싼 op 이 없으면 고칠 것은 라이브러리 쪽이다(RFC-0140 §8-1)" },
    { "E-VALUE-DISCARDED",  "길이 둘이다 — 값을 이름에 `set` 하려던 것인지, 문장을 지우려던 것인지는 저자의 뜻이다(RFC-0113 R5)" },
    // ★ RFC-0112 (WO-0211–0222) 에서 생긴 코드 — 고칠 길이 여럿이고 어느 쪽인지는 저자의 뜻이다
    { "E-ALLOC-NOROOT",     "어느 뿌리에서 깎을지는 저자의 뜻이다 — 권한 입력(`cap allocator`·`cap heap`)을 받을 수도, 영역 매개변수를 받을 수도, 영역 블록을 열어 그 안에서 생략형을 쓸 수도 있다" },
    { "E-ALLOC-NESTED",     "길이 둘이다 — 할당을 안쪽 영역의 이름으로 옮기거나, 안쪽 영역을 할당 뒤로 옮긴다. 어느 쪽이 뜻인지는 값의 수명이 정한다" },
    { "E-ALLOC-OUTLIVES",   "길이 둘이다 — 받는 actor 를 영역 안에서 띄우거나, 영역 밖에서 얻은 바이트를 건넨다. 수명의 뜻은 저자가 안다" },
    { "E-ALLOC-SHARED",     "길이 둘이다 — `reserve` 가 `atomic` 인 얼로케이터로 바꾸거나, 태스크마다 제 얼로케이터를 준다" },
    { "E-ALLOC-TASK",       "태스크 안의 할당을 어디로 옮길지는 구조의 선택이다 — 부르는 쪽에서 미리 깎아 건네거나, 태스크마다 제 영역을 준다" },
    { "E-ALLOC-NOSOURCE",   "어느 얼로케이터를 줄지는 저자의 뜻이다 — 입력으로 받거나, 바인딩으로 만들거나, 받는 쪽 서명을 바꾼다" },
    { "E-CLAUSE-ORDER",     "입력이 아닌 절은 `--fmt` 가 옮기지만 **입력끼리** 어긋나면 호출 자리의 인자 차례까지 바뀐다 — 코드만으로 한 가지 수리가 정해지지 않는다(진단 문구가 어느 쪽인지 말한다)" },
    { "E-IF-VALUE",         "갈래마다 값을 정하는 모양이 여럿이다 — 이름에 `set` 하거나, 갈래마다 `return` 하거나, 식을 op 로 뺀다" },
    { "E-USING-FORM",       "무엇이 모자랐는지가 자리마다 다르다(이름·타입·자리) — 진단 문구가 그것을 말한다" },
    { "E-ENUM-FIELD",       "남은 낱말이 타입이 빠진 칸인지, 갈래 뒤에 빠진 점인지는 저자의 뜻이다" },
    { "E-VIEW-COPY",        "창으로 쓸지(`view` · `mut view`) 바이트와 따로 사는 사본으로 쓸지(`cast T h`)는 저자의 뜻이다 — 둘은 다른 프로그램이다" },
    { "E-ENUM-LAYOUT",      "폭을 넓힐지 번호를 다시 매길지, 값을 지닌 갈래를 뺄지는 저자의 뜻이다 — 폭은 선 너머의 약속일 수 있다" },
    { "E-ENUM-NUMBER",      "어느 번호를 고칠지(앞 갈래 · 이 갈래 · 차례), 또는 값을 지닌 갈래와 번호 중 무엇을 뺄지는 저자의 뜻이다 — 번호는 파일 · 선 너머의 약속일 수 있다" },
    { "E-RESULT-NOZERO",    "길이 둘이다 — 결과의 이름을 빼고 값을 돌려주거나, 0 이 정해진 타입(수 · bool · option · 그런 칸만 가진 구조체)으로 바꾼다. 어느 쪽이 뜻인지는 저자가 안다" },
    { "E-RESULT-PLACE",     "결과를 어느 이름에 묶을지(새 `let` 인지, 있던 배열인지)와 블록 밖 `return` 을 이름 붙은 결과로 바꿀지는 저자의 뜻이다" },
    { "E-RESULT-NAMED",     "몸이 없는 op 의 결과에서 이름을 뺄지, 몸을 가진 op 으로 감쌀지는 저자의 뜻이다" },
    { "E-TYPE-ARRAY",       "길이가 둘 중 어디 있는지(차례가 틀렸나, 자리가 틀렸나)는 진단이 말하고, 고칠 모양(`slice` + 계약으로 적을지)은 저자가 고른다" },
    { "E-BITS-WIDTH",       "몇 비트가 필요한지는 저자가 안다 — 1 부터 64 까지의 수 하나를 적는다" },
    { "E-NEWTYPE-BASE",     "구조체의 칸으로 감쌀지, 열거를 선언할지, 타입을 그대로 적을지는 저자가 고른다" },
    { "E-TYPE-ROWNAME",     "별칭을 지우고 쓰는 자리마다 줄 타입을 적을지, 구조체의 칸으로 둘지는 저자가 고른다" },
    { "E-USING-UNRESOLVED", "**프로그램의 잘못이 아니다** — 나무를 세우지 않는 대조 방식(`--flat`)으로 검사해서 `use` 절이 안 풀렸다. 나무 방식으로 검사하면 된다" },
    { "E-TYPE-CYCLE-LIMIT", "**프로그램의 잘못이 아니다** — 순환 탐지기가 걸을 수 있는 것보다 struct 그래프가 크다. 저자가 고칠 것은 없고(단위를 나누는 것은 수리가 아니라 회피다), 고칠 자리는 컴파일러다." },
    { "E-VM-CHAIN-LIMIT",  "**프로그램의 잘못이 아니다** — VM 활성 사슬이 되감기 등록 한도를 넘었다. 자르면 살아 있는 값이 회수될 수 있어 거절한다. 저자가 적을 수리가 없다." },
    { "E-MONO-FIXPOINT",   "**프로그램의 잘못이 아니다** — 단형화의 고정점 되풀이가 예산 안에 안 끝났다는 뜻이고, 그것은 컴파일러의 한계다. 저자가 고칠 것이 없으므로 수리도 없다. (2026-08-30: 여기 있던 고정 표 셋을 없애고 남긴 **말하는 상한** 하나다 — 자르지 않고 거절한다.)" },
    { "E-CHAR-WIDTH",      "**넓히느냐 좁히느냐가 저자의 뜻**이다 — `u8` 을 `U`(코드포인트)로 넓힐 수도, 문자 대신 **문자열**로 바꿀 수도 있다. 둘은 다른 타입이고 쓰는 자리가 정한다. 도구가 하나를 고르면 그것은 수리가 아니라 **추측을 값으로 바꾸는 일**이다" },
    { "E-CHAR-EMPTY",      "빈 리터럴이 무엇을 뜻하려 했는지는 코드가 모른다 — 문자를 넣으려던 것일 수도, 빈 **문자열**을 적으려던 것일 수도 있다" },
    { "E-CHAR-NEWLINE",    "줄이 끝나기 전에 닫으려던 것인지, 개행을 값으로 넣으려던 것인지(`'\\n'`) 자리마다 다르다" },
    { "E-STR-PREFIX",      "어느 접두사를 **뜻했는지**는 저자만 안다 — `u8`(바이트)·`u`(UTF-16)·`U`(코드포인트)는 서로 **다른 타입**을 내고, 접두사를 지우는 것 또한 뜻이 다르다. 코드가 하나를 고르면 그것은 수리가 아니라 **추측을 값으로 바꾸는 일**이다. ☞ 진단 문구가 닫힌 집합 셋을 그대로 나열한다 — 고를 사람은 저자다" },
    { "E-CHAR",            "**지어낸 수리였다**(2026-08-04) — 뜻밖의 문자는 지울 수도, 바꿀 수도, 이스케이프할 수도 있다. 코드가 정하지 못한다. ☞ 이 자리를 **기존 골든 증인이 지키고 있었고**(`repair id: absent when unknown`), 레지스트리를 처음 채운 날 그 증인이 나를 잡았다" },
    { "E-LET-NOVALUE",    "고칠 길이 **둘**이고 어느 쪽인지는 저자의 뜻이다 — 빠진 값을 적는 것과, `.5` 처럼 앞선 점 때문에 값이 사라진 것이라면 `0.5` 로 고쳐 적는 것. **어떤 값**인지는 코드가 모른다. 다만 진단이 두 길을 **둘 다 말해 준다** — 그것이 이 자리에서 도구가 할 수 있는 전부다" },
    { "E-RETURN-PARTIAL",  "고칠 길이 **둘**이고 어느 쪽인지는 저자의 뜻이다 — 빠진 길에 `return <값>` 을 적는 것과, 이 op 이 정말 값을 안 낸다면 `output void` 로 고쳐 적는 것. 게다가 앞쪽을 고른다 해도 **어떤 값**인지는 코드가 모른다. 도구가 하나를 고르면 그것은 수리가 아니라 **추측을 값으로 바꾸는 일**이다(`E-CHAR` 에서 이미 한 번 배웠다)" },
    { "E-VM-DRAIN-BUSY",   "그 액터가 메시지를 처리하는 중에 그 액터를 `drain` 했다(정본 §10.5 (2a)). `drain` 을 그 처리 코드 밖으로 옮길지 · 다른 액터에서 부를지 · 그 메시지가 끝난 뒤에 부를지는 프로그램의 뜻이라 기계로 고칠 수 없다" },
    { "E-VM-PANIC",        "프로그램이 **일부러** 멈춘 것이다 — 고칠 것이 있는지는 그 프로그램의 뜻에 달렸다" },
    // ★ RFC-0150 §6.0.6 (2026-10-24) — 스스로를 품는 마디. 고칠 길은 자리마다 다르다(어느 자식을 어디로 옮길지 · 어느 얼로케이터인지는 저자가 안다)
    { "E-OWN-NODE-KIDS",   "자식을 **어디로** 옮길지(돌려줄지 · 남에게 넘길지 · 되풀이로 허물지)는 저자의 뜻이다 — 진단이 길을 말한다" },
    { "E-OWN-NODE-REF",    "빌린 마디에서 자식을 가져가지 않는 길이 **둘**이다 — 읽기만 하거나(`is_some`), 머리를 `mut_ref` 로 받아 되돌려 놓는 것. 어느 쪽인지는 저자의 뜻이다" },
    { "E-DROP-USE",        "**어느 얼로케이터**에 돌려줄지는 코드가 모른다 — 마디를 지은 얼로케이터를 저자가 적는다(`drop n. use al. .`). 마디가 아닌 값이면 `use` 를 지운다" },
    { "E-VM-NODE-KIDS",    "실행 중에야 드러난 자리다 — 번역 때의 같은 진단(E-OWN-NODE-KIDS)과 같이 자식을 먼저 옮긴다. 어디로 옮길지는 저자의 뜻이다" },
    { "E-FORM-UNEXPECTED", "무엇이 와야 했는지는 **자리마다 다르다** — 파서가 그 자리에서 아는 것이고 코드가 아니다" },
    { "E-TEST-FAIL",       "고칠 자리가 **프로그램일 수도 기대값일 수도** 있다 — 어느 쪽인지는 도구가 모른다" },
    { "E-VM-ANALYSIS",     "**컴파일러의 결함**이다(구간 분석이 불건전) — 사용자가 고칠 것이 없다" },
    { "E-IR-SURFACE",      "**컴파일러의 결함**이다(표면 패스가 파서가 받지 않는 모양을 내려 줬다 — RFC-0142) — 사용자가 고칠 것이 없다" },
    { "E-VM-BUDGET",       "오라클 실행의 스텝 예산일 뿐 — 프로그램의 결함이 아니다" },
    { "E-VM-CAST",         "메시지가 자리마다 달라 코드만으로 수리가 정해지지 않는다" },
    { "E-IR-LIMIT",        "무엇이 한계를 넘었는지가 자리마다 다르다 — 진단 문구가 그것을 말한다" },
    { "E-IR-TYPE-SPLIT",   "처리기의 결함이다(검사층과 하강층의 답이 갈렸다) — 글을 고쳐서 될 일이 아니다. 알려 주는 것이 고침이다" },
    { "E-TYPE-UNKNOWN",    "타입을 정하지 못한 까닭이 자리마다 다르다(값을 내지 않는 낱말 · 처리기가 결과 타입을 모르는 낱말) — 진단이 그 낱말을 댄다" },
    // ★ 2026-09-07 — 고칠 길이 **둘**이고 어느 쪽인지는 저자의 뜻이다:
    //   ① 절을 진입 검사가 아는 모양으로 다시 적는다(그러면 강제된다)
    //   ② 그대로 두고 `guard` 로 **값을 답한다**(폭이 실행 시각에 정해지면 이쪽뿐이다)
    //   코드만으로는 어느 쪽인지 정해지지 않는다 — 그래서 수리를 지어내지 않는다.
    // ★ 값은 **한 문자열 리터럴**이어야 한다 — 표를 읽는 게이트(check-repair)가 이어붙인 것을
    //   행으로 못 읽는다(실측: 두 조각으로 적었더니 «분류되지 않은 코드» 로 걸렸다).
    { "E-CONTRACT-EXPR",   "계약이 무엇을 말하려 했는지에 달렸다 — 읽고 셈하는 식과 순수한 `fn` 부름으로 다시 적거나, 그 일을 몸에서 하고 답을 검사한다" },
    { "E-CONTRACT-CYCLE",  "어느 부름을 빼야 뜻이 남는지는 쓴 사람만 안다 — 계약이 부르는 `fn` 이 이 op 로 돌아오지 않게 조건을 다시 적는다" },
    { "E-EFFECT",          "옛 총칭 코드 — 구체 코드(E-EFFECT-*)로 갈라져 있고 수리는 그쪽에 있다" },
    { "E-FIELD-MARK",      "표식의 종류마다 고칠 것이 달라 코드만으로 정해지지 않는다" },
    { "E-TYPE-LET",        "`let` 자리의 무엇이 어긋났는지가 자리마다 다르다" },
    { "E-UPTR-TYPE",       "생 포인터가 어떤 자리에서 어긋났는지에 달렸다 — 코드가 정하지 못한다" },
    { "E-MMIO-BASE",       "기저 주소의 무엇이 문제인지(없음·겹침·정렬)가 자리마다 다르다" },
    { "E-MMIO-BYVALUE",    "레지스터를 값으로 나른 자리마다 고칠 모양이 다르다" },
    { "E-MMIO-FIELD",      "필드 정의의 무엇이 어긋났는지가 자리마다 다르다" },
    { "W-EXPORT-NOSYM",    "심볼이 안 나오는 **이유가 여럿**이고(하강 안 됨·이름·반환 모양) 그 이유마다 수리가 다르다 — `plan.why` 가 그 자리에서 말한다" },
    { "W-CBE-SLOW",        "느린 이유가 op 마다 다르다 — `--why-slow` 가 그 자리에서 말한다" },
    { "W-PAR-OK",          "**결함이 아니다** — 쪼갤 수 있다는 알림이다" },
    { "N-MONO-SITE",       "**결함이 아니다** — 단형화가 어디서 일어났는지 알리는 주석이다" },
    { "W-NOT-YET",         "도구가 아직 안 하는 일이다 — 프로그램에 고칠 것이 없다" },
    { "W-RFC-PENDING",     "설계가 아직 RFC 단계다 — 프로그램에 고칠 것이 없다" },
    // ★ 2026-09-28 — 위 REPAIR 의 같은 묶음. 고칠 길이 여럿이거나 사람이 정할 일이다.
    { "E-ABSORB-IMPURE",    "길이 둘이다 — 효과가 있는 부분을 다른 op 으로 떼어 내거나, 흡수를 그만두고 `unsafe` 를 호출자에게 보인다" },
    { "E-ABSORB-PLACE",     "누가 보증할 수 있는지는 사람이 정한다 — pkg.low 의 `build absorb` 줄과 흡수 장부의 서명은 도구가 대신 적을 것이 아니다" },
    { "E-ABSORB-SCOPE",     "경우가 둘이다 — 모양이 틀렸으면 `absorbs machine <이름> .` 으로, 세상에 닿는 권한이면 흡수 대신 권한 입력으로 받는다" },
    { "E-ACTOR-STATE-REF",  "길이 둘이다 — 값을 복사해 상태에 두거나, actor 가 받아 수명 내내 가진 슬라이스를 둔다" },
    { "E-BORROW-FIELD",     "길이 둘이다 — 필드를 지역으로 복사해 그것을 빌리거나, 값 전체를 `mut` 로 건넨다" },
    { "E-COLLECT-FULL",     "길이 둘이다 — 자리를 키우거나 넣는 원소를 줄인다. 어느 쪽 길이가 뜻인지는 저자가 안다" },
    { "E-CONTRACT-UNSAT",   "두 전제 가운데 어느 것이 뜻한 것인지는 쓴 사람만 안다" },
    { "E-ERRORS-STATE",     "조건을 어떤 입력으로 다시 쓸지는 op 의 뜻에 달렸다 — 바뀌는 것은 몸 안의 guard 로 옮긴다" },
    { "E-EXCL-INPLACE",     "겹치지 않게 저장소를 나누는 방법은 호출자의 배치에 달렸다" },
    { "W-EXCL-RANGE",       "겹치는지 번역 때 모른다는 경고다 — 구간을 상수로 나눌지, 차례를 바꿀지, 그대로 둘지는 저자가 안다(RFC-0187 M1)" },
    { "E-INPLACE-UNPROVEN", "길이 둘이다 — 몸을 증명되는 두 모양 가운데 하나로 바꾸거나, `inplace` 선언을 지운다" },
    { "E-LOOP-OUTSIDE",     "뜻이 둘이다 — 루프가 빠졌거나 `return` 을 뜻했다. 어느 쪽인지는 쓴 사람만 안다" },
    { "E-LOOP-COUNT",       "몇 겹을 벗어나려 했는지는 쓴 사람만 안다 — 수가 틀렸을 수도, 감싸는 되풀이가 빠졌을 수도 있다" },
    { "E-MATRIX-TYPE",      "차원 수와 크기는 저자가 정하는 것이다 — 처리기가 고를 수 있는 값이 없다" },
    { "E-MATRIX-INDEX",     "어느 색인이 빠졌거나 남았는지는 글자로 알 수 없다 — 차원마다의 뜻은 저자만 안다" },
    { "E-ENUM-GENERIC",     "어느 인스턴스인지(타입 인자)는 저자만 안다 — 그 타입을 적은 이름에 먼저 묶는 것이 고침이고, 그 타입은 처리기가 고를 수 없다(W-20261115-0229)" },
    { "E-MATRIX-USE",       "고칠 꼴이 여럿이다(`idx` · `dim` · `flat` · 다른 타입으로 적기) — 뜻하는 것에 따라 저자가 고른다" },
    { "E-MATRIX-SHAPE",     "두 모양 가운데 어느 쪽이 옳은지는 저자만 안다 — 호출을 고칠지 선언을 고칠지 처리기가 정하지 않는다" },
    { "E-NUM-EMPTY",        "빠진 숫자가 무엇인지는 쓴 사람만 안다(0 이면 `0x0`)" },
    { "E-NUM-SUFFIX",       "원인이 셋이다 — 접미사, 8진, 밑 밖의 숫자. 경우마다 고침이 다르다" },
    { "E-TRY-NORESULT",     "길이 둘이다 — 출력을 `result` 로 바꾸거나, 실패를 그 자리에서 처리한다" },
    { "E-TYPE-COLLECT",     "길이 둘이다 — 앞에 좁히는 `map`(어떤 좁힘인지 골라야 한다)을 두거나, 받는 버퍼를 넓힌다" },
    { "W-CONFIG-DEPENDS",   "길이 셋이다 — 그 코드를 의존 옵션으로 감싸거나, 설정 줄을 지우거나, `depends` 를 지운다" },
    { "W-ERRORS-UNRAISED",  "뜻이 둘이다 — 쓸데없는 절이면 지우고, 몸이 그 실패를 내야 했다면 몸을 고친다" },
    { "W-REG-OVER",         "선언이 과하다 — 쓰지 않는 `alloc(r)` 이나 반환될 수 없는 `origin` 매개변수를 지우거나 본문을 맞춘다" },
    { "W-EXPORT-HIDDEN",    "길이 둘이다 — 타입도 내보내거나, 밖에서 이름할 수 있는 타입으로 서명을 바꾼다" },
    { "W-RESULT-DISCARD",   "길이 셋이다 — 묶어서 살피거나, `try` 로 넘기거나, 버리는 이유를 코드에 적는다" },
    // ★ RFC-0132 T2b-1 (2026-09-29)
    { "E-LIT-COUNT",        "길이 셋이다 — 원소를 더하거나 빼거나, 모자란 칸이 0 이어도 되면 끝에 `_` 를 적는다. 어느 것이 뜻인지는 저자가 안다" },
    { "E-VM-COPY",          "`copy` 의 두 조각 길이를 같게 한다 — 받는 쪽이나 주는 쪽을 `subslice` 로 잘라 맞춘다" },
    { "E-COPY-LEN",         "두 나열의 길이를 같게 하거나, 받는 쪽을 `subslice` 로 잘라 길이를 맞춘다" },
    { "E-FOR-HEAD",         "셈 이름이나 머리가 읽은 이름을 몸에서 바꾸지 말고 다른 이름에 담는다. `for x mut buf` 이면 몸에서는 `x` 로만 칸을 만진다" },
    { "E-FOR-STEP",         "셈의 타입을 정수로 적고(`range i u64 3 10`), `step` 은 0 이 아닌 수로 적는다" },
    { "E-BIND-ELSE",        "길이 둘이다 — 값이 option/result 가 아니면 `else` 를 빼고, 알맹이 타입이 다르면 바인딩에 적은 타입을 알맹이의 타입으로 고친다. 모르는 식이면 먼저 타입을 적어 묶는다" },
    { "E-LIT-USING",        "길이 둘이다 — 할당자에서 받는 나열이면 `use <할당자>` 와 타입 `option` 을 함께 적고, 아니면 둘 다 뺀다(틀 안 자리)" },
    { "E-LIT-IDENTITY",     "길이 둘이다 — 자리가 아니라 내용을 견주거나(원소를 차례로), 한쪽을 `var` 나열로 받아 제 자리를 갖게 한다. 무엇을 알고 싶었는지는 저자가 안다" },
    { "E-LIT-INDEX",        "길이 여럿이다 — 번호를 길이 안의 상수로 고치거나, 두 번 적은 칸 하나를 지우거나, `_ <값> .` 을 끝으로 옮긴다. 어느 칸에 무엇이 뜻인지는 저자가 안다" },
    { "E-LIT-ESCAPE",       "길이 둘이다 — 필요한 것을 블록보다 오래 사는 저장소로 복사하거나, 나열을 더 바깥 블록에서 선언한다. 어느 쪽인지는 값의 수명이 정한다" },
    { "E-FRAME-SIZE",       "길이 둘이다 — 큰 표는 상수 `let`(읽기 전용, 틀을 안 쓴다)로 두거나, 영역(region)에서 받는다" },
    { "E-FRAME-RECURSIVE",  "길이 둘이다 — 재귀 안의 나열은 할당기에서 받거나(`use … else`), op 을 재귀하지 않게 고친다" },
    { "E-STACK-BUDGET",     "길이 둘이다 — 큰 나열을 할당기에서 받거나, 부르는 길을 나눠 한 번에 스택에 살아 있는 나열을 줄인다" },
    { "E-LINK-NAME",        "길이 둘이다 — `link` 이름을 C 가 받을 수 있는 이름으로 바꾸거나, `link` 를 지워 기본 이름(`lw_<길이>…`)을 쓴다" },
    { "E-LIT-UNBUILT",      "도구가 아직 짓지 않은 모양이다(RFC-0132 T2b-3) — 프로그램에 고칠 것이 아니라 다른 모양으로 적거나 기다린다" },
    // ★ RFC-0165 (`bulk` · `parallel bulk`) — 어느 대안(스테이지 교체 vs 순차 `pipe` 전환 등)인지는 저자가 정한다
    { "E-BULK-STAGE",          "길이 둘이다 — `bulk` 가 지원하는 스테이지(`reduce`/`compact` 등)로 고치거나 순차 `pipe` 로 바꾼다. 어느 쪽인지는 저자가 정한다(RFC-0165)" },
    { "E-BULK-COLLECT-FILTER", "길이 둘이다 — `filter` 뒤에 모으려면 2패스 `compact into` 를 쓰거나 순차 `pipe` 를 쓴다" },
    { "E-BULK-IMPURE",         "길이 둘이다 — 스테이지/판정 op 을 순수 `fn` 으로 고치거나 순차 `pipe` 로 바꾼다. 어느 쪽인지는 저자가 정한다" },
    { "E-BULK-MIN",            "길이 둘이다 — 순차 `bulk` 면 `min` 을 지우거나 `parallel bulk` 로 바꾸고, `min` 값이면 1 이상의 정수를 적는다" },
    { "E-BULK-MAY-TRAP",       "길이 둘이다 — `any`/`all` 의 스테이지·판정 op 에서 트랩 가능 연산을 없애거나 순차 `pipe` 를 쓴다. 어느 쪽인지는 저자의 뜻이다" },
};

/* RFC-0179: codes that may emit a `certain` edit (verified by scripts/check-repair.py). */
static const char *const CERTAIN_EDIT_CODES[] = {
    "E-CLAUSE-ORDER",
    "E-DOT-MISSING",
    "E-EFFECT-DUP",
    "E-EFFECT-REDUNDANT",
};

const char *low_repair_for(const char *code) {
    (void)NOREPAIR;
    (void)CERTAIN_EDIT_CODES;
    if (!code) return 0;
    for (unsigned i = 0; i < sizeof REPAIR / sizeof REPAIR[0]; i++)
        if (strcmp(REPAIR[i].code, code) == 0) return REPAIR[i].repair;
    return 0;   // NOREPAIR 이거나 분류 밖 — 게이트가 후자를 잡는다
}
