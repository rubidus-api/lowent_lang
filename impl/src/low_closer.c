// low_closer.c — RFC-0142 §5-2: 새 표면 «이름은 열고, 점은 닫는다» 를 읽는다.
//
// ★★★ **이 단계는 선언을 읽지 않는다.** 쓰는 자리의 이름은 호출을 열고(`add a. b. .`), 점 하나가 가장 안쪽에 열린 것을
//   닫는다. 변수 `a` 는 곧바로 닫힌 호출 `a.` 이다. 그래서 식의 나무가 **글자만으로** 선다 — 인자 수(선언)는 나무를 세우는
//   재료가 아니라 나무를 세운 뒤의 검사가 된다.
//
//   하는 일은 토큰 열을 고쳐 쓰는 것 하나다: 새 표면의 토큰 열을, 뒤의 파서가 읽는 **괄호로 다 묶인** 토큰 열로 옮긴다.
//     add a. mul b. 2 . .        →   add a (mul b 2)          (값의 점 · 호출의 닫는 점을 지우고, 안쪽 호출을 괄호로 싼다)
//     if c. do … end .           →   if c do … end            (블록으로 끝난 것의 닫는 점을 지운다)
//     let v t f a. . else return 0 . .   →   let v t f a else return 0 .
//   뒤의 파서 · 검사 · 하강은 한 줄도 바뀌지 않는다(RFC-0141 의 `low_surface_lower` 와 같은 길이다 — 표면을 안쪽 꼴로 내린다).
//
//   글자만으로 정해지려면 **낱말 자리**(값이 아닌 자리)를 문법이 알아야 한다. 그것은 닫힌 어휘뿐이다:
//     · 문장 머리와 선언의 자리(`let <이름> <타입>` · `input <이름> <타입>` …)
//     · 기본 연산의 모양(`low_arity.h` 의 LOW_SHAPES · LOW_CLOSER_SHAPES — `cast <타입> <값>` · `field <값> <마디>*`)
//     · 타입 생성자(`slice` · `option` · `result` …). 인자를 받는 사용자 타입은 괄호로 싼다(`(box u64)`).
//   사용자 op 의 인자는 **전부 항**이다 — 타입을 넘길 때도(`max_of u64. a. b. .`).
#include "low_mem.h"   /* ★ W-20261112-0207 — proven 할당기 */
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "low_closer.h"
#include "low_arity.h"
#include "low_lex.h"
#include "low_check.h"
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

// 선언한 타입의 이름 → 그 이름의 낱말 번호. 열린 주소 해시다 — 구조체가 6 만 5 천 개인 글에서 낱말마다 목록을 훑으면 몇 분이 걸린다(check-bigstructs).
//   칸에는 번호 + 1 을 담는다(0 = 빈 칸). 같은 이름이 둘이면 먼저 선언한 것이다.
typedef struct { proven_size_t *slot, cap; } cl_names_t;
static proven_size_t cl_names_cap(proven_size_t ndecl) { proven_size_t cap = 8; while (cap < 2 * ndecl + 2) cap *= 2; return cap; }
// 그 이름이 든 칸, 없으면 들어갈 빈 칸. 칸은 언제나 반 넘게 비어 있다.
static proven_size_t *cl_names_at(const cl_names_t *m, const low_token_t *T, proven_u8str_view_t nm) {
    proven_u64 h = 1469598103934665603ull;
    for (proven_size_t z = 0; z < nm.size; z++) h = (h ^ (proven_u8)nm.ptr[z]) * 1099511628211ull;
    proven_size_t q = (proven_size_t)(h ^ (h >> 32)) & (m->cap - 1);
    while (m->slot[q] && !proven_u8str_view_eq(T[m->slot[q] - 1].lex, nm)) q = (q + 1) & (m->cap - 1);
    return &m->slot[q];
}
static void cl_names_add(cl_names_t *m, const low_token_t *T, proven_size_t i) { proven_size_t *at = cl_names_at(m, T, T[i].lex); if (!*at) *at = i + 1; }
typedef struct {
    low_token_t  *T;
    proven_size_t n;
    unsigned char *del;      // 이 토큰을 지운다
    unsigned char *tyw;      // 이 토큰에서 시작하는 타입 인자를 이미 쌌다(타입은 여러 번 잰다)
    unsigned short *lp, *rp; // 이 토큰 앞에 `(` · 뒤에 `)` 를 몇 개 끼우나
    proven_size_t *mate;     // 괄호 · do/end 의 짝 (없으면 SIZE_MAX)
    bool          ext;       // `extern` 선언 안인가
    unsigned      depth;     // 지금 몇 겹 안인가(값 + 블록) — 렉서의 괄호 한도와 같은 한도를 여기서도 지킨다
    jmp_buf       jb;
    low_diag_t    err;
    // ★ W-20261209-1712 — `cl_ty_try` 의 되돌리기 기록. 전엔 시도마다 `del` 을 **통째로** 떠 두었다(낱말 수만큼 ·
    //   op 머리마다 두 번) — op 이 N 개면 N² 바이트를 옮겼다. 이제 시도 안에서 0 → 1 로 바뀐 칸만 적고, 실패하면
    //   그 칸만 0 으로 되돌린다(답은 통째 복사와 같다 — `del` 에는 1 만 쓴다). 칸 하나는 한 번만 적히고 되돌리면
    //   지워지므로 기록은 낱말 수(`n`)를 넘지 않는다.
    proven_size_t *jl;       // 기록(칸 번호들)
    proven_size_t  jn;       // 기록의 길이
    unsigned       jdepth;   // 시도가 몇 겹인가(0 = 기록 안 함)
    // ★ RFC-0175 안 A — 문장 안에서 점이 빠진 안쪽 후보(예: `return add a mul b. 2 . . .` 의 `a`).
    proven_size_t  stmt_head;
    proven_size_t  cand_idx[16];
    unsigned       ncand;
    bool inner;                       // 액터 · 트레이트의 몸 안
    bool paren_bad;                   // 마지막 거절이 타입의 괄호 때문이다 — 되돌리는 시도(`cl_ty_past` · `cl_ty_try`)가 삼키지 않게
    cl_names_t own;                   // 이 글이 선언한 struct · enum 의 이름 — `cl_own_arity`
} cl_t;
// `del[j] = 1` 은 모두 여기로 — 시도 안이면 되돌릴 수 있게 적는다.
static inline void cl_del(cl_t *c, proven_size_t j) {
    if (c->del[j]) return;
    if (c->jdepth) c->jl[c->jn++] = j;
    c->del[j] = 1;
}

#define NOPE ((proven_size_t)-1)

// ══ RFC-0144 — `matrix <원소> <차원 수> <크기>…` ════════════════════════════════════════════════════════════
//   이 단계는 matrix 의 **글자 꼴**만 본다: 타입이 어디서 끝나는가(차원 수가 먼저 와서 타입이 제 끝을 안다), 차원 수와 크기가
//   제 범위 안인가. 옮겨 적기와 모양 견줌은 파스 뒤의 나무에서 `low_matrix.c` 가 한다(2026-10-11 — 첫 걸음은 여기서 토큰을
//   고쳐 적었고, 토큰에는 타입이 없어 모양을 이름에만 붙일 수 있었다).
#define MX_MAXRANK 8

static bool cl_eq(const low_token_t *t, const char *s) {
    proven_size_t n = strlen(s);
    return t->lex.size == n && memcmp(t->lex.ptr, s, n) == 0;
}
static bool cl_in(const low_token_t *t, const char *const *set) {
    for (proven_size_t i = 0; set[i]; i++) if (cl_eq(t, set[i])) return true;
    return false;
}
static int cl_builtin_arity(const low_token_t *t) {
    if (!t || t->kind != LOW_TOK_IDENT) return -1;
#define X(nm, w, a) if (cl_eq(t, #nm)) return (a);
    LOW_BUILTINS_CORE(X)
#undef X
    return -1;
}
static void cl_cand_add(cl_t *c, proven_size_t idx) {
    if (c->stmt_head == NOPE || c->ncand >= 16) return;
    for (unsigned k = 0; k < c->ncand; k++) if (c->cand_idx[k] == idx) return;
    c->cand_idx[c->ncand++] = idx;
}
[[noreturn]] static void cl_fail_edit(cl_t *c, proven_size_t i, const char *code, const char *what,
                                        low_edit_cert_t cert,
                                        proven_u32 fl, proven_u32 fc,
                                        proven_u32 tl, proven_u32 tc,
                                        const char *text) {
    const low_token_t *t = &c->T[i < c->n ? i : c->n - 1];
    c->err = (low_diag_t){ .sev = LOW_SEV_ERROR, .code = code, .line = t->line, .col = t->col };
    char open_buf[48] = "";
    char cand_buf[160] = "";
    if (strcmp(code, "E-DOT-MISSING") == 0 && c->stmt_head != NOPE && c->stmt_head < c->n) {
        const low_token_t *ht = &c->T[c->stmt_head];
        low_bfmt(open_buf, sizeof open_buf, " (opened at {}:{})", PROVEN_ARG((unsigned)ht->line), PROVEN_ARG((unsigned)ht->col));
        if (c->ncand > 0 && c->cand_idx[0] < c->n) {
            const low_token_t *ct = &c->T[c->cand_idx[0]];
            low_bfmt(cand_buf, sizeof cand_buf, "; possible missing `.` after `{}` at {}:{} — multiple candidate sites, not auto-fixed",
                     low_sv((const char *)ct->lex.ptr, (int)(ct->lex.size > 40 ? 40 : ct->lex.size)),
                     PROVEN_ARG((unsigned)ct->line), PROVEN_ARG((unsigned)ct->col));
            if (cert == LOW_EDIT_CERTAIN) cert = LOW_EDIT_GUESS;
        }
    }
    if (t->kind == LOW_TOK_EOF)
        low_bfmt(c->err.detail, sizeof c->err.detail, "{}{} — the file ends here (RFC-0142){}",
                 proven_arg_cstr(what), proven_arg_cstr(open_buf), proven_arg_cstr(cand_buf));
    else
        low_bfmt(c->err.detail, sizeof c->err.detail, "{}{} — found `{}` (RFC-0142: a name opens, a stop closes; a variable is written `a.`){}",
                 proven_arg_cstr(what), proven_arg_cstr(open_buf),
                 low_sv((const char *)t->lex.ptr, (int)(t->lex.size > 40 ? 40 : t->lex.size)),
                 proven_arg_cstr(cand_buf));
    if (cert != LOW_EDIT_NONE && text)
        low_diag_set_edit(&c->err, cert, fl, fc, tl, tc, text);
    longjmp(c->jb, 1);
}
[[noreturn]] static void cl_fail(cl_t *c, proven_size_t i, const char *code, const char *what) {
    cl_fail_edit(c, i, code, what, LOW_EDIT_NONE, 0, 0, 0, 0, NULL);
}
static proven_size_t cl_need_dot_edit(cl_t *c, proven_size_t i, const char *what) {
    const low_token_t *t = &c->T[i < c->n ? i : c->n - 1];
    if (t->kind == LOW_TOK_EOF)
        cl_fail_edit(c, i, "E-DOT-MISSING", what, LOW_EDIT_CERTAIN, t->line, t->col, t->line, t->col, "\n.\n");
    cl_fail_edit(c, i, "E-DOT-MISSING", what, LOW_EDIT_CERTAIN, t->line, t->col, t->line, t->col, ". ");
}
static const low_token_t *cl_tk(cl_t *c, proven_size_t i) {
    if (i >= c->n || c->T[i].kind == LOW_TOK_EOF) cl_fail(c, c->n - 1, "E-DOT-MISSING", "the form is not closed");
    return &c->T[i];
}
static bool cl_id(cl_t *c, proven_size_t i) { return i < c->n && c->T[i].kind == LOW_TOK_IDENT; }
static bool cl_kw(cl_t *c, proven_size_t i, const char *w) { return cl_id(c, i) && c->T[i].kw != LOW_KW_NONE && cl_eq(&c->T[i], w); }
static bool cl_word(cl_t *c, proven_size_t i, const char *w) { return cl_id(c, i) && cl_eq(&c->T[i], w); }
static bool cl_dot(cl_t *c, proven_size_t i) { return i < c->n && c->T[i].kind == LOW_TOK_DOT; }
static proven_size_t cl_need_dot(cl_t *c, proven_size_t i, const char *what) {
    if (i < c->n && c->T[i].kind == LOW_TOK_IDENT) {
        const char *why = low_removed_word_why(c->T[i].lex);
        if (why) cl_fail(c, i, "E-VOCAB-REMOVED", why);
    }
    if (!cl_dot(c, i)) (void)cl_need_dot_edit(c, i, what);
    return i;
}
static proven_size_t cl_mate(cl_t *c, proven_size_t i) {
    if (i < c->n && c->mate[i] == NOPE && c->T[i].kind == LOW_TOK_IDENT) cl_fail(c, i, "E-BLOCK-UNCLOSED", "this `do` has no `end`");
    if (i >= c->n || c->mate[i] == NOPE) cl_fail(c, i, "E-FORM-UNEXPECTED", "this `(` has no partner");
    return c->mate[i];
}
static void cl_wrap(cl_t *c, proven_size_t a, proven_size_t b) { c->lp[a]++; c->rp[b]++; }

// ── 닫힌 어휘 ────────────────────────────────────────────────────────────────────────────────────
static const char *const CL_T_ZERO[] = { "bool","u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","f32","f64",
                                         "void","self","str","string","char","byte","bytes_view", NULL };
static const char *const CL_T_PRE1[] = { "slice","mut","owned","ref","mut_ref","option","segments","stack","set","unsafe_ptr","nonzero","task","chan",   /* RFC-0148 S5 — 흐름의 핸들 · 채널(소유자 2026-10-14 «핸들·채널에 타입을») */
                                         
                                         "atomic","lock","rwlock","shared_read","view",
                                         "object",   /* RFC-0159 — `object <트레이트>`: 그 트레이트를 갖춘 어떤 타입의 값 */
                                         NULL };
static const char *const CL_T_CTOR[] = { "result","array","vec","matrix","bitset","mask","bits","cap","region","fn","unsafe_fn", NULL };
static const char *const CL_T_SIZED[] = { "bitset","mask","bits", NULL };   // 크기를 빼고 적을 수 있는 타입
static const char *const CL_T_NOARG[] = { "matrix","fn","unsafe_fn","cap","region","object", NULL };   // 저자의 타입에 인자로 못 준다(정본 §6.2.26 (4a))
bool low_ty_opens(proven_u8str_view_t w) { const low_token_t t = { .lex = w }; return cl_in(&t, CL_T_PRE1) || cl_in(&t, CL_T_CTOR); }
bool low_ty_noarg(proven_u8str_view_t w) { const low_token_t t = { .lex = w }; return cl_in(&t, CL_T_NOARG); }
static const char *const CL_QUAL[]   = { "mut","owned","ref","mut_ref", NULL };
static const char *const CL_GRADE[]  = { "assume","static","debug", NULL };
static const char *const CL_CLAUSE[] = { "input","using","output","effects","errors","tests","satisfies","access","parallel","reduce",
                                         "lowdoc","vector","priority","inplace","invalidates","disjoint","origin","absorbs","reference","why","strlen",
                                         "link","variadic","schedule","cap","state","on","layout","align","mmio","requires","ensures",
                                         "asm", NULL };
typedef struct { const char *name; const char *shape; } cl_shape_t;
static const cl_shape_t CL_SHAPES[] = {
#define X(n, w, a) { #n, (a) == 0 ? "" : (a) == 1 ? "V" : (a) == 2 ? "VV" : (a) == 3 ? "VVV" : (a) == 4 ? "VVVV" : "VVVVVV" },
    LOW_BUILTINS_CORE(X)
#undef X
#define X(n, sh) { #n, sh },
    LOW_SHAPES(X)
    LOW_NAMED_SHAPES(X)
    LOW_NAMED_SHAPES_KNOWN(X)
#undef X
};
// 파이프 단계: W = op 이름(낱말) · V = 값 · i = `into`. 그 뒤에 값이 더 올 수 있고(`filter gt 2`), `with <값>` 이 올 수 있다.
static const cl_shape_t CL_STAGES[] = {
    { "collect", "iV" }, { "compact", "iV" }, { "count", "" }, { "sort", "" }, { "take", "V" }, { "skip", "V" }, { "filter", "W" }, { "map", "W" },
    { "any", "W" }, { "all", "W" }, { "enumerate", "W" }, { "fold", "VW" }, { "reduce", "VW" }, { "scan", "VW" }, { "zip", "VW" },
};
static const char *cl_lookup(const cl_shape_t *tab, proven_size_t n, const low_token_t *t) {
    for (proven_size_t i = 0; i < n; i++) if (cl_eq(t, tab[i].name)) return tab[i].shape;
    return NULL;
}
#define CL_N(a) (sizeof(a) / sizeof(*(a)))

static proven_size_t cl_term(cl_t *c, proven_size_t i, bool wrap, bool keep);
static proven_size_t cl_stmt(cl_t *c, proven_size_t i);
static proven_size_t cl_block(cl_t *c, proven_size_t i);
static proven_size_t cl_op_decl(cl_t *c, proven_size_t i);

static proven_size_t cl_tyend(cl_t *c, proven_size_t i, bool top);
static bool cl_decimal(const low_token_t *t, unsigned long long *out) {   // 꾸밈 없는 십진 리터럴만
    if (t->kind != LOW_TOK_NUMBER || t->lex.size == 0 || t->lex.size > 18) return false;
    unsigned long long v = 0;
    for (proven_size_t q = 0; q < t->lex.size; q++) { if (t->lex.ptr[q] < '0' || t->lex.ptr[q] > '9') return false; v = v * 10 + (unsigned long long)(t->lex.ptr[q] - '0'); }
    *out = v; return true;
}
// ★★ 개수가 먼저다 (RFC-0155 §8-2 · 소유자 2026-10-29 «배열 타입과 벡터, 혹은 갯수를 받는 비슷한 타입이나 문법도 그렇게 바꾼다»).
//   `array <개수> <원소 타입>` · `vec <레인> <원소 타입>` · `matrix <차원 수 k> <크기 k 개> <원소 타입>`. 원소 타입이 맨 뒤라
//   괄호 없이 겹친다(`array 3 array 4 u8`). 뒤의 걸음은 안쪽 차례(타입이 먼저)를 읽는다 — 나무 위의 `low_order_lower` 가 옮겨 적는다.
//   옛 차례(개수 자리에 타입)는 `E-TYPE-ORDER` 로 거절한다. 서식기(`--fmt`)만은 옛 차례를 읽어 새 차례로 옮겨 찍는다.
static bool g_cl_lenient;
void low_closer_lenient(bool on) { g_cl_lenient = on; }
static bool cl_tystart(cl_t *c, proven_size_t i) {    // 이 자리가 타입으로 시작하는가(개수 자리에 오면 옛 차례다)
    if (i >= c->n) return false;
    const low_token_t *t = &c->T[i];
    if (t->kind == LOW_TOK_LPAREN) return true;
    return t->kind == LOW_TOK_IDENT && (cl_in(t, CL_T_ZERO) || cl_in(t, CL_T_PRE1) || cl_in(t, CL_T_CTOR));
}
static const char *cl_order_why(const low_token_t *t) {
    if (cl_eq(t, "matrix")) return "the count comes first: `matrix <number of dimensions> <one size per dimension> <element type>` — `matrix 2 3 4 u32` is 3 rows of 4. "
                                   "The old order `matrix u32 2 3 4` is no longer read; `lowentc --fmt` rewrites it";
    if (cl_eq(t, "vec")) return "the count comes first: `vec <lanes> <element type>` — `vec 4 u32`, `vec scalable u8`. The old order `vec u32 4` is no longer read; `lowentc --fmt` rewrites it";
    return "the count comes first: `array <count> <element type>` — `array 4 u8`, and an array of arrays is `array 3 array 4 u8`. "
           "The old order `array u8 4` is no longer read; `lowentc --fmt` rewrites it";
}
// `matrix <차원 수 k> <크기 k 개> <원소 타입>` — 차원 수가 먼저 와서 크기가 어디서 끝나는지 안다(크기는 입력의 이름일 수도 있다).
static proven_size_t cl_matrix_ty(cl_t *c, proven_size_t i) {
    static const char *const SHAPE = "`matrix <number of dimensions> <one size per dimension> <element type>` — `matrix 2 3 4 u32` is 3 rows of 4; "
                                     "the number of dimensions is 2 to 8 and every size is a plain decimal literal, 1 or more";
    if (cl_tystart(c, i + 1)) {
        if (!g_cl_lenient) cl_fail(c, i + 1, "E-TYPE-ORDER", cl_order_why(&c->T[i]));
        proven_size_t j = cl_tyend(c, i + 1, false);     // 서식기 — 옛 차례를 읽는다
        unsigned long long k = 0;
        if (j >= c->n || !cl_decimal(&c->T[j], &k) || k < 2 || k > MX_MAXRANK) cl_fail(c, j < c->n ? j : c->n - 1, "E-MATRIX-TYPE", SHAPE);
        return j + 1 + (proven_size_t)k;
    }
    proven_size_t j = i + 1;
    unsigned long long k = 0, total = 1, d = 0;
    if (j >= c->n || !cl_decimal(&c->T[j], &k) || k < 2 || k > MX_MAXRANK) cl_fail(c, j < c->n ? j : c->n - 1, "E-MATRIX-TYPE", SHAPE);
    for (unsigned q = 0; q < (unsigned)k; q++) {
        proven_size_t at = j + 1 + q;
        if (at < c->n && c->T[at].kind == LOW_TOK_IDENT && !cl_tystart(c, at)) continue;   // 크기가 번역 시점 입력의 이름이다(op 의 `input` 에서만 — 뒤의 걸음이 본다)
        if (at >= c->n || !cl_decimal(&c->T[at], &d) || d == 0) cl_fail(c, at < c->n ? at : c->n - 1, "E-MATRIX-TYPE", SHAPE);
        if (d > (1ull << 32) || total > (1ull << 32) / d) cl_fail(c, at, "E-MATRIX-TYPE", "this `matrix` holds more than 2^32 elements — more than this compiler lays out in one place");
        total *= d;
    }
    proven_size_t e = j + 1 + (proven_size_t)k;
    if (cl_word(c, e, "matrix") || cl_word(c, e, "array")) cl_fail(c, e, "E-MATRIX-TYPE", "the element of a `matrix` is a single value type — add a dimension instead of nesting");
    return cl_tyend(c, e, false);
}
// ── 타입의 괄호 (정본 §6.2.26 · W-20261230-0343 · 소유자 «괄호를 두는게 좋아 보입니다») ──
//   사용자 타입이 인자를 몇 개 받는지는 낱말만으로 모른다. 그래서 인자까지 괄호로 싼다. 이 글 안에 선언이 있으면 개수까지 견준다.
static const char *const CL_PAREN = "a type you declared that takes types is written in parentheses together with them — `(box u64)`, `option (box u64)`; "
                                    "a type that takes none has its stop right after its name";
static bool cl_tydecl(cl_t *c, proven_size_t i) { return (cl_word(c, i, "struct") || cl_word(c, i, "enum")) && cl_id(c, i + 1) && cl_word(c, i + 2, "do"); }
// 이 글이 선언한 타입이 받는 인자의 수. 이 글의 것이 아니면 -1.
static int cl_own_arity(cl_t *c, const low_token_t *t) {
    const proven_size_t at = *cl_names_at(&c->own, c->T, t->lex);
    if (!at) return -1;
    int k = 0;
    for (proven_size_t j = at + 1; cl_word(c, j, "input") && cl_word(c, j + 1, "comptime"); k++) {
        while (j < c->n && !cl_dot(c, j) && c->T[j].kind != LOW_TOK_EOF) j++;
        j++;
    }
    return k;
}
// `( <이름> <인자>… )` 의 인자 수를 선언과 견준다. i = 여는 괄호.
[[noreturn]] static void cl_pfail(cl_t *c, proven_size_t i, const char *what) { c->paren_bad = true; cl_fail(c, i, "E-FORM-UNEXPECTED", what); }
static void cl_preraise(cl_t *c) { if (c->paren_bad) longjmp(c->jb, 1); }   // 시도가 삼킨 괄호 거절을 다시 낸다(`err` 는 그대로 있다)
static void cl_arity_check(cl_t *c, proven_size_t i, proven_size_t j) {
    const low_token_t *h = &c->T[i + 1];
    if (!cl_in(h, CL_T_ZERO) && ((!cl_in(h, CL_T_PRE1) && !cl_in(h, CL_T_CTOR)) || cl_own_arity(c, h) >= 0)) {
        // ★★ 낱말 둘 이상인 내장 타입(`slice u8` · `option u64`)은 괄호로 싸서 넘긴다 — 단형화기는 인자 하나를 마디 하나로 읽는다.
        //   싸지 않으면 그 첫 낱말만 읽어 `(box slice u8)` 과 `(box slice u32)` 가 한 타입이 된다(ops/known-defects/compound-type-argument.md).
        if (j > i + 2 && c->T[j - 1].kind == LOW_TOK_IDENT && cl_own_arity(c, &c->T[j - 1]) < 0 && !cl_in(&c->T[j - 1], CL_T_SIZED) && !cl_in(&c->T[j - 1], CL_T_NOARG) &&
            (cl_in(&c->T[j - 1], CL_T_PRE1) || cl_in(&c->T[j - 1], CL_T_CTOR))) {
            c->paren_bad = true;
            cl_fail(c, j - 1, "E-FORM-UNEXPECTED", "this built-in type needs more words after it to be a complete type — `(box slice u8)`, `(box option u64)` (canon 6.2.26)");
        }
        bool value = false;      // 타입을 빠뜨린 바인딩의 값(`let x (add a. 1 .) .`) — 타입이 아니므로 재지 않는다
        for (proven_size_t q = i + 2; q < j; q++) value = value || cl_dot(c, q);
        for (proven_size_t q = i + 2; q < j && !value;) {
            if (c->T[q].kind == LOW_TOK_NUMBER) { q++; continue; }
            const proven_size_t e = cl_tyend(c, q, false);
            for (proven_size_t a = q; a < e && a < j; a++)
                if (c->T[a].kind == LOW_TOK_IDENT && cl_in(&c->T[a], CL_T_NOARG) && cl_own_arity(c, &c->T[a]) < 0) {
                    c->paren_bad = true;
                    cl_fail(c, a, "E-TYPE-UNBUILT", "this type cannot be the argument of a type you declared (canon 6.2.26 (4a)) — put it in a field of a struct of its own and give "
                                                    "that struct's name");
                }
            if (c->T[q].kind == LOW_TOK_IDENT && e > q + 1 && e <= j && !c->tyw[q]) { c->tyw[q] = 1; cl_wrap(c, q, e - 1); }
            q = e;
        }
    }
    int want = cl_own_arity(c, h);
    if (want < 0) return;
    int got = 0;
    for (proven_size_t q = i + 2; q < j; got++) {
        if (got == want) cl_pfail(c, q, want ? "these parentheses hold more types than the declaration takes" : "this type takes no types — write its name alone");
        q = c->T[q].kind == LOW_TOK_NUMBER ? q + 1 : cl_tyend(c, q, false);
    }
    if (got < want) cl_pfail(c, j, "these parentheses hold fewer types than the declaration takes — give one for each `input comptime`");
}
// 사용자 타입의 이름 하나로 끝난 타입 바로 뒤(e)에 타입 낱말이 섰다 — 괄호가 빠졌다. 값은 타입 낱말로 시작하지 않으므로 `let` 에서도 그렇다.
//   `let` 에서는 뒤가 점이면 그 이름의 변수다(`let p pt self. .`). slot = 타입 뒤에 점만 올 수 있는 자리.
static void cl_paren_missing(cl_t *c, proven_size_t e, bool slot) {
    if (e == 0 || e >= c->n || c->T[e - 1].kind != LOW_TOK_IDENT || c->T[e].kind != LOW_TOK_IDENT || c->T[e].kw != LOW_KW_NONE) return;
    const low_token_t *h = &c->T[e - 1];
    if (cl_in(h, CL_T_ZERO) || cl_in(h, CL_T_PRE1) || cl_in(h, CL_T_CTOR) || cl_in(&c->T[e], CL_CLAUSE)) return;
    // `let` 의 값은 `view gpio b.` · `object …` · `bits …` 로 시작할 수 있다 — 값이 될 수 없는 낱말만 본다
    static const char *const NOVAL[] = { "slice", "option", "result", "array", "mut", "owned", NULL };
    if (slot ? cl_tystart(c, e) : ((cl_in(&c->T[e], CL_T_ZERO) || cl_in(&c->T[e], NOVAL)) && !cl_dot(c, e + 1))) cl_pfail(c, e, CL_PAREN);
}
// 타입 하나의 끝. top: 맨 위의 `(사용자타입 인자…)` 는 괄호를 벗긴다 — 뒤의 파서가 그 자리(절 · 칸 · `lit` · 별칭)에서는 괄호를 받지 않는다.
static proven_size_t cl_tyend(cl_t *c, proven_size_t i, bool top) {
    const low_token_t *t = cl_tk(c, i);
    if (t->kind == LOW_TOK_LPAREN) {
        proven_size_t j = cl_mate(c, i);
        const low_token_t *h = &c->T[i + 1];
        if (h->kind == LOW_TOK_IDENT) cl_arity_check(c, i, j);
        if (top && h->kind == LOW_TOK_IDENT && ((!cl_in(h, CL_T_ZERO) && !cl_in(h, CL_T_PRE1) && !cl_in(h, CL_T_CTOR)) || cl_own_arity(c, h) >= 0)) { cl_del(c, i); cl_del(c, j); }
        if (h->kind == LOW_TOK_IDENT && cl_eq(h, "matrix") && cl_matrix_ty(c, i + 1) != j)   // `(matrix u32 2 3 4)` — 괄호 안도 같은 타입이다
            cl_fail(c, i + 1, "E-MATRIX-TYPE", "the parentheses hold one `matrix` type and nothing else");
        return j + 1;
    }
    if (t->kind != LOW_TOK_IDENT) cl_fail(c, i, "E-FORM-UNEXPECTED", "a type belongs here");
    if (cl_own_arity(c, t) > 0) cl_pfail(c, i, CL_PAREN);   // `vec` 처럼 내장 낱말과 이름이 같은 구조체도 그 구조체다
    if (cl_in(t, CL_T_ZERO)) return i + 1;
    if (cl_in(t, CL_T_PRE1)) return cl_tyend(c, i + 1, false);
    if (cl_eq(t, "result")) return cl_tyend(c, cl_tyend(c, i + 1, false), false);
    if (cl_eq(t, "array") || cl_eq(t, "vec")) {
        if (cl_tystart(c, i + 1)) {                      // 옛 차례 `array u8 4`
            if (!g_cl_lenient) cl_fail(c, i + 1, "E-TYPE-ORDER", cl_order_why(t));
            proven_size_t j = cl_tyend(c, i + 1, false);
            cl_tk(c, j);
            return c->T[j].kind == LOW_TOK_LPAREN ? cl_mate(c, j) + 1 : j + 1;
        }
        const low_token_t *n = cl_tk(c, i + 1);          // 개수 · 레인: 수 하나 또는 이름 하나(`scalable` · 번역 시점 입력)
        if (n->kind != LOW_TOK_NUMBER && n->kind != LOW_TOK_IDENT) cl_fail(c, i + 1, "E-TYPE-ORDER", cl_order_why(t));
        return cl_tyend(c, i + 2, false);
    }
    if (cl_eq(t, "matrix")) return cl_matrix_ty(c, i);
    if (cl_eq(t, "bitset") || cl_eq(t, "mask") || cl_eq(t, "bits")) return (i + 1 < c->n && c->T[i + 1].kind == LOW_TOK_NUMBER) ? i + 2 : i + 1;
    if (cl_eq(t, "cap") || cl_eq(t, "region")) return i + 2;
    return i + 1;                                        // 이름 하나 — 인자를 받는 사용자 타입은 괄호 안에 있다
}
static proven_size_t cl_tyq(cl_t *c, proven_size_t i) {  // 한정사 뒤의 맨 위 괄호도 벗긴다
    while (cl_id(c, i) && cl_in(&c->T[i], CL_QUAL)) i++;
    return cl_tyend(c, i, true);
}
// 타입으로 읽히면 읽고(괄호를 벗기고), 아니면 아무것도 하지 않는다. want != NOPE 면 그 자리에서 끝나야 한다.
static bool cl_ty_try(cl_t *c, proven_size_t i, proven_size_t want, bool qual) {
    jmp_buf saved; memcpy(saved, c->jb, sizeof saved);
    volatile proven_size_t jn0 = c->jn; volatile unsigned jd0 = c->jdepth;   // setjmp 을 건너 읽는다(-Wclobbered)
    c->jdepth = jd0 + 1;
    volatile bool ok = false;                            // setjmp 뒤에 읽는다(-Wclobbered)
    if (setjmp(c->jb) == 0) {
        proven_size_t j = qual ? cl_tyq(c, i) : cl_tyend(c, i, true);
        ok = want == NOPE || j == want;
    }
    c->jdepth = jd0;
    if (!ok) { while (c->jn > jn0) c->del[c->jl[--c->jn]] = 0; }   // 이 시도가 지운 칸만 되살린다
    if (!c->jdepth) c->jn = 0;                           // 바깥 시도가 없으면 기록은 더 쓸 데가 없다
    memcpy(c->jb, saved, sizeof saved);
    return ok;
}

// ── 선언은 제 꼴대로 끝난다 (RFC-0154 §8-23 · 2026-12-29 소유자 «2가» · W-20261229-1504) ──
//   전에는 선언의 점까지 남은 낱말을 읽지 않고 넘겼다: `module m zzz .` · `link f zzz .` · `v u64 zzz .` 이 모두 `check: ok` 였다.
//   적은 사람은 그 낱말이 뜻이 있다고 믿는다. 부록 A.10 의 꼴이 끝나는 자리에 점이 없으면 거절한다.
static void cl_shut(cl_t *c, proven_size_t j, const char *shape) {
    if (cl_dot(c, j)) return;
    if (j < c->n && low_removed_word_why(c->T[j].lex)) return;        // 지운 낱말은 그 까닭을 말하는 진단이 따로 있다(E-VOCAB-REMOVED)
    if (j < c->n && j > 0 && (c->T[j].kind == LOW_TOK_EOF || c->T[j].line != c->T[j - 1].line)) (void)cl_need_dot(c, j, shape);   // 줄이 바뀌었다 — 빠진 점이다
    if (cl_kw(c, j, "do") || cl_kw(c, j, "end") || (cl_id(c, j) && cl_in(&c->T[j], CL_CLAUSE))) (void)cl_need_dot(c, j, shape);   // 다음 절이나 몸이 열린다 — 역시 빠진 점이다
    cl_fail(c, j, "E-FORM-UNEXPECTED", shape);
}
// i 에서 시작하는 타입의 끝. 타입으로 안 읽히면 NOPE(그 잘못은 뒤의 검사가 말한다). 지운 칸은 되살린다 — 여기서는 재기만 한다.
static proven_size_t cl_ty_past(cl_t *c, proven_size_t i) {
    jmp_buf saved; memcpy(saved, c->jb, sizeof saved);
    volatile proven_size_t jn0 = c->jn, end = NOPE; volatile unsigned jd0 = c->jdepth;
    c->jdepth = jd0 + 1;
    if (setjmp(c->jb) == 0) {
        proven_size_t j = i;
        while (cl_id(c, j) && cl_in(&c->T[j], CL_QUAL)) j++;
        if (cl_word(c, j, "range")) {                    // `range [<정수 타입>] <첫 값> <끝 값>` — 이 자리의 타입 꼴이다
            j++;
            if (cl_id(c, j) && cl_in(&c->T[j], CL_T_ZERO)) j++;
            if (cl_dot(c, j) || cl_dot(c, j + 1)) { c->jdepth = jd0; memcpy(c->jb, saved, sizeof saved); cl_fail(c, j, "E-FORM-UNEXPECTED", "a range type is written with its first and last value: `range u8 0 10`"); }
            end = j + 2;
        } else {
            end = cl_tyq(c, j);
            if ((cl_word(c, j, "bitset") || cl_word(c, j, "mask") || cl_word(c, j, "bits")) && end == j + 1 && !cl_dot(c, end)) end++;   // 크기가 번역 시점의 이름이다
        }
    }
    c->jdepth = jd0;
    while (c->jn > jn0) c->del[c->jl[--c->jn]] = 0;
    if (!c->jdepth) c->jn = 0;
    memcpy(c->jb, saved, sizeof saved);
    return end;
}
static void cl_ty_shut(cl_t *c, proven_size_t i, const char *shape) {
    if (i >= c->n || cl_dot(c, i) || low_removed_word_why(c->T[i].lex)) return;
    c->paren_bad = false;
    proven_size_t e = cl_ty_past(c, i);
    if (e == NOPE) cl_preraise(c);
    if (e != NOPE) cl_paren_missing(c, e, true);
    if (e != NOPE && e < c->n) cl_shut(c, e, shape);
}
// 낱말 수가 정해진 절 — 이름 · 낱말 수 · 꼴.
static const struct { const char *w; unsigned n; const char *shape; } CL_FIXED[] = {
    { "link", 1, "`link` takes one C name and, if it needs one, a library: `link <name> [from <library>] .`" }, { "variadic", 0, "`variadic` takes nothing: `variadic .`" },
    { "layout", 1, "`layout` takes one word: `layout packed .`" }, { "align", 1, "`align` takes one value: `align 16 .`" },
    { "mmio", 1, "`mmio` takes one address: `mmio 0x40020000 .`" },
    { "vector", 1, "`vector` takes one number: `vector 6 .`" }, { "priority", 1, "`priority` takes one number: `priority 2 .`" },
    { "reduce", 2, "`reduce` takes a start and an op: `reduce 0 add .`" }, { "access", 2, "`access` takes an input and a mode: `access data sequential .`" },
    { "satisfies", 1, "`satisfies` takes one name: `satisfies <name> .`" }, { "inplace", 2, "`inplace` takes two inputs: `inplace <written> <read> .`" },
    { "absorbs", 2, "`absorbs` takes a word and a name: `absorbs machine <name> .`" }, { "reference", 1, "`reference` takes one op: `reference <op> .`" },
    { "why", 1, "`why` takes one string: `why \"<reason>\" .`" }, { "lowdoc", 1, "`lowdoc` takes one string: `lowdoc \"<text>\" .`" },
};
static void cl_fixed(cl_t *c, proven_size_t i) {
    for (proven_size_t q = 0; q < CL_N(CL_FIXED); q++)
        if (cl_eq(&c->T[i], CL_FIXED[q].w)) {
            if (cl_eq(&c->T[i], "link") && cl_word(c, i + 2, "from") && !cl_dot(c, i + 3)) { cl_shut(c, i + 4, "`link <name> from <library> .`"); return; }
            for (proven_size_t k = 1; k <= CL_FIXED[q].n; k++) if (cl_dot(c, i + k)) return;   // 모자란 것은 뒤의 검사가 말한다
            cl_shut(c, i + 1 + CL_FIXED[q].n, CL_FIXED[q].shape);
            return;
        }
}

static proven_size_t cl_args(cl_t *c, proven_size_t j) {
    while (!cl_dot(c, j)) j = cl_term(c, j, true, false);
    return j;
}
// 닫는 점의 자리 j 에서 마무리한다: 점을 지우고(keep 이 아니면), 인자 자리의 호출이면 괄호로 싼다.
static proven_size_t cl_done(cl_t *c, proven_size_t i, proven_size_t j, bool wrap, bool keep) {
    cl_need_dot(c, j, "a stop `.` must close this call");
    if (!keep) cl_del(c, j);
    if (wrap && !keep && j - 1 > i) cl_wrap(c, i, j - 1);
    return j + 1;
}
static void cl_island_inner(cl_t *c, proven_size_t j, proven_size_t e) {
    bool operand = true;
    while (j < e) {
        const low_token_t *x = &c->T[j];
        if (operand) {
            if (x->kind == LOW_TOK_LPAREN) { proven_size_t m = cl_mate(c, j); cl_island_inner(c, j + 1, m); j = m + 1; }
            else if (x->kind == LOW_TOK_OP) { j++; continue; }
            else j = cl_term(c, j, true, false);
            operand = false;
        } else { j++; operand = true; }
    }
}

// 항 하나. wrap: 인자 자리(뒤의 파서에게는 괄호로 싸서 넘긴다). keep: 닫는 점을 남긴다(호출 문장 — 그 점이 문장의 점이다).
// ★ 깊이 한도. 1.7 까지는 중첩이 괄호로만 깊어졌고 렉서가 그 괄호를 128 겹에서 끊었다(E-NEST-DEPTH). 이름·점의 표면에서는
//   괄호 없이도 `add 1 add 1 …` 로 얼마든지 깊어진다 — 그 나무를 뒤의 재귀 패스들이 따라 내려가다 스택을 넘긴다(1,000 겹에서
//   실측: 세그폴트). 그래서 같은 한도를 여기서 지킨다. 프로그램의 잘못이라기보다 처리기의 한계다 — 말은 렉서의 것과 같다.
#define CL_NEST_MAX 128
static proven_size_t cl_term_in(cl_t *c, proven_size_t i, bool wrap, bool keep);
static proven_size_t cl_term(cl_t *c, proven_size_t i, bool wrap, bool keep) {
    if (++c->depth > CL_NEST_MAX)
        cl_fail(c, i, "E-NEST-DEPTH", "nesting is deeper than this compiler tracks (128 levels of forms and blocks combined). Split the expression into named steps");
    proven_size_t r = cl_term_in(c, i, wrap, keep);
    c->depth--;
    return r;
}
static proven_size_t cl_term_in(cl_t *c, proven_size_t i, bool wrap, bool keep) {
    const low_token_t *t = cl_tk(c, i);
    if (t->kind == LOW_TOK_LPAREN) {
        proven_size_t j = cl_mate(c, i);
        proven_size_t k = cl_term(c, i + 1, false, false);
        if (k != j) cl_fail(c, k, "E-FORM-UNEXPECTED", "parentheses wrap exactly one term");
        return j + 1;
    }
    if (t->kind == LOW_TOK_NUMBER || t->kind == LOW_TOK_STRING || t->kind == LOW_TOK_CHAR || t->kind == LOW_TOK_TEXTLIT) return i + 1;
    if (t->kind != LOW_TOK_IDENT) cl_fail(c, i, "E-FORM-UNEXPECTED", "a value belongs here");
    {   const char *why = low_removed_word_why(t->lex);              // 버린 낱말 — 검사기와 같은 말로 거절한다
        if (why) cl_fail(c, i, "E-VOCAB-REMOVED", why);
    }
    if (t->kw != LOW_KW_NONE) {
        if (cl_eq(t, "true") || cl_eq(t, "false") || cl_eq(t, "none")) return i + 1;
        if (cl_eq(t, "lit")) {
            if (cl_kw(c, i + 1, "do")) cl_fail(c, i + 1, "E-FORM-UNEXPECTED", "`lit` is followed by a type");
            proven_size_t j = cl_tyend(c, i + 1, true);
            cl_paren_missing(c, j, false);
            if (cl_kw(c, j, "do")) {
                proven_size_t e = cl_mate(c, j), k = j + 1;
                while (k < e) {
                    k++;                                 // 칸 이름(또는 자리 · `_`)
                    k = cl_term(c, k, true, false);      // 칸의 값이 호출이면 괄호로 싸서 넘긴다 — 뒤의 분석(칸마다 가리는 출처)이 그 모양을 읽는다
                    k = cl_need_dot(c, k, "a stop `.` must close this field") + 1;
                }
                return cl_done(c, i, e + 1, wrap, keep);
            }
            proven_size_t k = j;                         // 나열 — 제 점을 그대로 갖는다
            while (!cl_dot(c, k)) {
                if (cl_word(c, k, "_")) { k++; continue; }
                k = cl_term(c, k, true, false);
            }
            if (wrap) cl_wrap(c, i, k);
            return k + 1;
        }
        if (cl_eq(t, "expr")) {
            proven_size_t j = i + 1; bool operand = true;
            for (;;) {
                const low_token_t *x = cl_tk(c, j);
                if (operand) {
                    if (x->kind == LOW_TOK_LPAREN) { proven_size_t m = cl_mate(c, j); cl_island_inner(c, j + 1, m); j = m + 1; }
                    else if (x->kind == LOW_TOK_OP) { j++; continue; }
                    else j = cl_term(c, j, true, false);
                    operand = false;
                } else {
                    if (x->kind == LOW_TOK_DOT) break;
                    j++; operand = true;
                }
            }
            return cl_done(c, i, j, wrap, keep);
        }
        if (cl_eq(t, "send")) {
            proven_size_t j = cl_term(c, i + 1, true, false);
            if (!cl_id(c, j)) cl_fail(c, j, "E-FORM-UNEXPECTED", "`send <actor> <handler> <arguments> .` — the handler name belongs here");
            return cl_done(c, i, cl_args(c, j + 1), wrap, keep);
        }
        if (cl_eq(t, "spawn")) {
            if (cl_kw(c, i + 1, "actor")) {
                proven_size_t j = i + 2;
                while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
                return cl_done(c, i, j, wrap, keep);
            }
            if (cl_kw(c, i + 1, "send")) return cl_done(c, i, cl_term(c, i + 1, false, false), wrap, keep);
            return cl_done(c, i, cl_args(c, i + 2), wrap, keep);
        }
        if (cl_eq(t, "dyn")) {                               // ★ RFC-0159 — dyn <값> <op 이름>. <인자>* .  (가상 테이블로 고른 op 을 부른다)
            proven_size_t j = cl_term(c, i + 1, true, false);
            if (cl_dot(c, j)) cl_fail(c, j, "E-DYN-FORM", "`dyn` needs a receiver and an op name: `dyn <value> <op name>. <arguments> .`");
            const low_token_t *s = cl_tk(c, j);
            if (s->kind != LOW_TOK_IDENT || !cl_dot(c, j + 1))
                cl_fail(c, j, "E-DYN-FORM", "`dyn <value> <op name>. <arguments> .` — the op name is a name closed by a stop, right after the value");
            cl_del(c, j + 1);                               // op 이름의 점
            c->T[j].aux = (proven_u8str_view_t){ .ptr = (const proven_byte_t *)".", .size = 1 };   // 서식기가 이 이름 뒤에 점을 다시 찍는다
            return cl_done(c, i, cl_args(c, j + 2), wrap, keep);
        }
        if (cl_eq(t, "try")) {
            proven_size_t j = cl_term(c, i + 1, true, false);
            while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
            return cl_done(c, i, j, wrap, keep);
        }
        if (cl_eq(t, "if")) cl_fail(c, i, "E-IF-VALUE", "`if` is a statement, not a value — bind the result in each branch (`var x T … . if c. do set x. … . end .`)");
        if (t->kw == LOW_KW_IN || t->kw == LOW_KW_TO) cl_fail(c, i, "E-VOCAB-REMOVED", "`in` and `to` between values are gone — read a slice with `idx <slice>. <i>. .`, loop with `for <name> <slice>. do … end .`");
        if (t->kw == LOW_KW_BE) cl_fail(c, i, "E-LET-BE", "`be` is gone — the type follows the name: `let x u8 4 .`");
        if (t->kw == LOW_KW_LOOP) cl_fail(c, i, "E-VOCAB-REMOVED", "`loop` is gone — write `while true do … end .`");
        if (cl_eq(t, "end") || cl_eq(t, "else") || cl_eq(t, "return") || cl_eq(t, "let") || cl_eq(t, "var") || cl_eq(t, "set") ||
            cl_eq(t, "guard") || cl_eq(t, "while") || cl_eq(t, "match") || cl_eq(t, "fn") || cl_eq(t, "proc") || cl_eq(t, "break") || cl_eq(t, "continue"))
            cl_fail_edit(c, i, "E-DOT-MISSING", "the form before this word is not closed — a stop `.` is missing",
                         LOW_EDIT_CERTAIN, t->line, t->col, t->line, t->col, ". ");
        cl_fail(c, i, "E-FORM-UNEXPECTED", "a value belongs here, not a reserved word");
    }
    if (cl_dot(c, i + 1)) {                              // 곧바로 닫힌 이름 — 값(또는 인자 없는 호출)
        if (!keep) cl_del(c, i + 1);
        return i + 2;
    }
    bool is_bulk = cl_eq(t, "bulk");
    bool is_par_bulk = cl_eq(t, "parallel") && cl_word(c, i + 1, "bulk");
    if (cl_eq(t, "pipe") || is_bulk || is_par_bulk) {
        proven_size_t j = cl_term(c, is_par_bulk ? i + 2 : i + 1, true, false);
        if ((is_bulk || is_par_bulk) && cl_word(c, j, "min")) j = cl_term(c, j + 1, true, false);
        const char *eh = is_par_bulk ? "`parallel bulk <source> [min <count>] do <stages> end .`"
                                     : (is_bulk ? "`bulk <source> do <stages> end .`" : "`pipe <source> do <stages> end .`");
        if (!cl_kw(c, j, "do")) cl_fail(c, j, "E-FORM-UNEXPECTED", eh);
        proven_size_t e = cl_mate(c, j), k = j + 1;
        while (k < e) {
            const char *sh = cl_id(c, k) ? cl_lookup(CL_STAGES, CL_N(CL_STAGES), &c->T[k]) : NULL;
            if (!sh) cl_fail(c, k, "E-PIPE-STAGE", "not a pipe stage");
            bool is_collect = cl_word(c, k, "collect");
            k++;
            if (is_collect && cl_word(c, k, "inplace")) {
                k++;
            } else {
                for (; *sh; sh++) {
                    if (*sh == 'V') k = cl_term(c, k, true, false);
                    else k++;
                }
            }
            while (!cl_dot(c, k) && !cl_word(c, k, "with")) k = cl_term(c, k, true, false);
            if (cl_word(c, k, "with")) {
                k = cl_term(c, k + 1, false, false);
                if (!cl_dot(c, k)) cl_fail(c, k, "E-PIPE-WITH", "`with` takes ONE value, and it is the last thing in the stage — `filter above with limit. .`");
            }
            k = cl_need_dot(c, k, "a stop `.` must close this stage") + 1;
        }
        return cl_done(c, i, e + 1, wrap, keep);
    }
    if (cl_eq(t, "_")) return i + 1;
    if (cl_eq(t, "call_builtin")) return cl_done(c, i, cl_args(c, i + 2), wrap, keep);
    if (cl_eq(t, "parallel") && cl_kw(c, i + 1, "do"))   // ★ RFC-0171 — `parallel do` 는 문장이다
        cl_fail(c, i, "E-FORM-UNEXPECTED", "`parallel do … end .` is a statement, not a value — bind each result with `let` inside it");
    if (cl_eq(t, "parallel") && cl_id(c, i + 1)) return cl_done(c, i, cl_args(c, i + 2), wrap, keep);   // ★ RFC-0163 — parallel <op> <인자>* .
    if (cl_eq(t, "alloc_bytes")) {
        proven_size_t j = i + 1;
        if (!cl_word(c, j, "capacity")) j = cl_term(c, j, true, false);
        if (!cl_word(c, j, "capacity")) cl_fail(c, j, "E-ALLOC-CAPACITY-MARK", "`alloc_bytes` spells its size with the `capacity` marker — `alloc_bytes al. capacity 16 .`");
        return cl_done(c, i, cl_term(c, j + 1, true, false), wrap, keep);
    }
    if (cl_eq(t, "pop")) {
        proven_size_t j = cl_term(c, i + 1, true, false);
        if (cl_word(c, j, "into")) j = cl_term(c, j + 1, true, false);
        return cl_done(c, i, j, wrap, keep);
    }
    if (cl_eq(t, "object") && cl_id(c, i + 1) && !cl_dot(c, i + 2)) {   // ★ RFC-0159 — object <트레이트> <값> .  (그 값을 트레이트의 값으로 싼다)
        proven_size_t j = cl_term(c, i + 2, true, false);
        if (!cl_dot(c, j)) cl_fail(c, j, "E-DYN-FORM", "`object <trait> <value> .` — one value, then the stop");
        return cl_done(c, i, j, wrap, keep);
    }
    if (cl_eq(t, "field")) {
        proven_size_t j = cl_term(c, i + 1, true, false);
        while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
        return cl_done(c, i, j, wrap, keep);
    }
    if (cl_eq(t, "method")) {                            // method <값> <마디>* <op 이름>. <인자>* .
        proven_size_t j = cl_term(c, i + 1, true, false);
        if (cl_dot(c, j)) cl_fail(c, j, "E-METHOD-RECV", "`method` needs a receiver and an op name: `method <value> <segments> <op name>. <arguments> .`");
        while (!cl_dot(c, j + 1)) {
            const low_token_t *s = cl_tk(c, j);
            if (s->kind != LOW_TOK_IDENT && s->kind != LOW_TOK_NUMBER)
                cl_fail(c, j, "E-FORM-UNEXPECTED", "`method <value> <segments> <op name>. <arguments> .` — the op name is the first name closed by a stop");
            j++;
        }
        cl_del(c, j + 1);                               // op 이름의 점
        c->T[j].aux = (proven_u8str_view_t){ .ptr = (const proven_byte_t *)".", .size = 1 };   // 서식기가 이 이름 뒤에 점을 다시 찍는다
        return cl_done(c, i, cl_args(c, j + 2), wrap, keep);
    }
    if (cl_eq(t, "stack_new") || cl_eq(t, "channel")) {  // 낱말의 나열(타입 · 표식) — 값이 아니다
        proven_size_t j = i + 1;
        while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
        return cl_done(c, i, j, wrap, keep);
    }
    if (cl_eq(t, "view")) {
        proven_size_t j = i + 2;
        if (!cl_dot(c, j)) j = cl_term(c, j, true, false);
        return cl_done(c, i, j, wrap, keep);
    }
    // 모양에 낱말 자리(W)가 있는 머리만 표를 따른다. 인자가 전부 값인 머리는 사용자 op 과 꼴이 같다 — 표 없이 읽는다
    // (같은 철자의 사용자 op 이 인자 수가 달라도 여기서는 갈리지 않는다. 인자 수는 뒤의 검사가 본다).
    const char *sh = cl_lookup(CL_SHAPES, CL_N(CL_SHAPES), t);
    if (sh && !strchr(sh, 'W')) sh = NULL;
    if (sh) {
        proven_size_t j = i + 1;
        for (; *sh; sh++) {
            if (*sh == 'V') j = cl_term(c, j, true, false);
            else if (*sh == 'W') {   // ★ 2026-10-29 — 낱말 자리에 괄호 친 타입 · 개수를 받는 타입(`view_array array 4 u8 b.`)
                if (c->T[j].kind == LOW_TOK_LPAREN) j = cl_mate(c, j) + 1;
                else if (cl_word(c, j, "array") || cl_word(c, j, "vec") || cl_word(c, j, "matrix")) j = cl_tyend(c, j, false);
                else { cl_tk(c, j); j++; }
            }
            else if (*sh == 'R') j = cl_args(c, j);
        }
        if (t->lex.size > 7 && memcmp(t->lex.ptr, "atomic_", 7) == 0 && cl_word(c, j, "order")) j += 2;
        return cl_done(c, i, j, wrap, keep);
    }
    if (t->lex.size > 7 && memcmp(t->lex.ptr, "atomic_", 7) == 0) {   // 원자 연산 — 끝에 `order <낱말>` 이 올 수 있다
        proven_size_t j = i + 1;
        while (!cl_dot(c, j)) {
            if (cl_word(c, j, "order") && !cl_dot(c, j + 1)) { j += 2; continue; }
            j = cl_term(c, j, true, false);
        }
        return cl_done(c, i, j, wrap, keep);
    }
    {   // 사용자 op — 인자는 모두 항이다
        proven_size_t j = i + 1; unsigned na = 0;
        int self_bar = cl_builtin_arity(t);
        bool absorbed_builtin = false;
        while (!cl_dot(c, j)) {
            if (self_bar < 0 && t->kw == LOW_KW_NONE && j < c->n && cl_builtin_arity(&c->T[j]) >= 0)
                absorbed_builtin = true;
            j = cl_term(c, j, true, false);
            na++;
        }
        if (absorbed_builtin) cl_cand_add(c, i);
        // matrix 의 `idx` 는 색인이 여럿이다 — 뒤의 파서가 인자 둘로 끊지 않게 괄호로 싸서 넘긴다(옮겨 적는 것은 low_matrix.c)
        if (cl_eq(t, "idx") && na > 2 && !wrap && !keep && cl_dot(c, j)) cl_wrap(c, i, j - 1);
        return cl_done(c, i, j, wrap, keep);
    }
}
static proven_size_t cl_endstop(cl_t *c, proven_size_t j, const char *what) {   // 블록으로 끝난 것의 닫는 점
    cl_need_dot(c, j, what); cl_del(c, j); return j + 1;
}
static proven_size_t cl_block_in(cl_t *c, proven_size_t i);
static proven_size_t cl_block(cl_t *c, proven_size_t i) {
    if (++c->depth > CL_NEST_MAX)
        cl_fail(c, i, "E-NEST-DEPTH", "nesting is deeper than this compiler tracks (128 levels of forms and blocks combined). Split the body into smaller ops");
    proven_size_t r = cl_block_in(c, i);
    c->depth--;
    return r;
}
static proven_size_t cl_block_in(cl_t *c, proven_size_t i) {
    if (cl_dot(c, i)) {
        const low_token_t *dt = &c->T[i];
        cl_fail_edit(c, i, "E-CLOSER-EXTRA", "this stop closes nothing — the value before it is already closed, and the block `do … end` comes next",
                     LOW_EDIT_GUESS, dt->line, dt->col, dt->line, dt->col + 1, "");
    }
    if (!cl_kw(c, i, "do")) cl_fail(c, i, "E-CTRL-NODO", "a block `do … end` belongs here");
    proven_size_t e = cl_mate(c, i), k = i + 1;
    if (cl_word(c, k, "asm") || c->T[k].kind == LOW_TOK_TEXTLIT) return e + 1;   // 기계어 몸 — 건드리지 않는다
    while (k < e) k = cl_stmt(c, k);
    if (k != e) cl_fail(c, k, "E-DOT-MISSING", "a statement runs past the end of its block");
    return e + 1;
}
// i = `else`. 실패 절과, 그 뒤에 오는 문장의 닫는 점까지.
static proven_size_t cl_fail_clause(cl_t *c, proven_size_t i) {
    proven_size_t j = i + 1;
    if (cl_kw(c, j, "do")) j = cl_block(c, j);
    else if (cl_word(c, j, "error") && cl_kw(c, j + 2, "do")) j = cl_block(c, j + 2);
    else {
        const low_token_t *t = cl_tk(c, j);
        if (cl_kw(c, j, "break") || cl_kw(c, j, "continue")) { j++; if (j < c->n && c->T[j].kind == LOW_TOK_NUMBER) j++; }   // RFC-0143: `break 2 .`
        else if (cl_kw(c, j, "return")) j = cl_dot(c, j + 1) ? j + 1 : cl_term(c, j + 1, false, false);
        else if (cl_eq(t, "panic")) j = cl_term(c, j + 1, false, false);
        else cl_fail(c, j, "E-GUARD-FALLTHROUGH", "after `else` comes a block or a leaving statement (`return` · `break` · `continue` · `panic`) — the `else` must leave");
        j = cl_need_dot(c, j, "a stop `.` must close the leaving statement") + 1;
    }
    return cl_endstop(c, j, "a stop `.` must close the statement after its `else` clause");
}

static proven_size_t cl_stmt_in(cl_t *c, proven_size_t i);
static proven_size_t cl_stmt(cl_t *c, proven_size_t i) {
    proven_size_t prev_head = c->stmt_head;
    proven_size_t prev_cand[16];
    unsigned prev_ncand = c->ncand;
    if (prev_ncand) memcpy(prev_cand, c->cand_idx, prev_ncand * sizeof prev_cand[0]);
    c->stmt_head = i;
    c->ncand = 0;
    proven_size_t r = cl_stmt_in(c, i);
    c->stmt_head = prev_head;
    c->ncand = prev_ncand;
    if (prev_ncand) memcpy(c->cand_idx, prev_cand, prev_ncand * sizeof prev_cand[0]);
    return r;
}
static proven_size_t cl_stmt_in(cl_t *c, proven_size_t i) {
    const low_token_t *t = cl_tk(c, i);
    if (t->kind == LOW_TOK_OP && i + 1 < c->n && c->T[i + 1].kind == LOW_TOK_OP && t->lex.size == 1 && t->lex.ptr[0] == '/')
        cl_fail(c, i, "E-VOCAB-REMOVED", "`//` does not start a comment — a comment is `rem …` to the end of the line");
    if (t->kind == LOW_TOK_DOT)
        cl_fail_edit(c, i, "E-CLOSER-EXTRA", "this stop closes nothing — nothing is open here",
                     LOW_EDIT_GUESS, t->line, t->col, t->line, t->col + 1, "");
    if (t->kind != LOW_TOK_IDENT) cl_fail(c, i, "E-FORM-UNEXPECTED", "a statement belongs here");
    bool kw = t->kw != LOW_KW_NONE;
    if (kw && cl_eq(t, "for") && cl_word(c, i + 2, "in"))
        cl_fail(c, i + 2, "E-VOCAB-REMOVED", "`in` is gone — a loop over elements is `for <name> <slice>. do … end .`");
    if (kw && (cl_eq(t, "let") || cl_eq(t, "var"))) {
        proven_size_t j = i + 2;
        if (cl_id(c, i + 1) && c->T[i + 1].kw != LOW_KW_NONE) cl_fail(c, i + 1, "E-NAME-KEYWORD", "a reserved word cannot be a name — pick another one");
        cl_tk(c, j);
        if (cl_kw(c, j, "use") || cl_kw(c, j, "keep")) {
            if (!cl_dot(c, j + 2)) cl_fail(c, j, "E-USING-FORM", "`use` / `keep` is followed by the allocator, a variable — `let b use g. mut slice u8 … .`");
            cl_del(c, j + 2); j += 3;
        }
        if (cl_id(c, j) && c->T[j].kw == LOW_KW_BE) cl_fail(c, j, "E-LET-BE", "`be` is gone — the type follows the name: `let x u8 4 .`");
        if (cl_word(c, j, "using")) cl_fail(c, j, "E-USING-OLD", "the allocator clause is `use <allocator>.` or `keep <allocator>.` — `let b use g. mut slice u8 … .`");
        if (j < c->n && (c->T[j].kind == LOW_TOK_NUMBER || c->T[j].kind == LOW_TOK_STRING || c->T[j].kind == LOW_TOK_CHAR))
            cl_fail(c, j, "E-LET-NOTYPE", "a binding shows its type in front of the value — `let x u64 300 .`; the type is never guessed");
        bool paren_ty = j < c->n && c->T[j].kind == LOW_TOK_LPAREN;
        // `option lit …` is the removed second spelling (RFC-0135 D6): let it through so the binding pass names it (E-LIT-USING)
        if (cl_word(c, j, "option") && cl_kw(c, j + 1, "lit")) { cl_tk(c, j); j++; }
        else if (!cl_kw(c, j, "lit")) { j = cl_tyend(c, j, false); cl_paren_missing(c, j, false); }
        if (cl_dot(c, j) && paren_ty) cl_fail(c, j, "E-LET-NOTYPE", "a binding shows its type in front of the value — `let x u64 (add a. 1 .) .`; the type is never guessed");
        if (cl_dot(c, j) && j + 1 < c->n && c->T[j + 1].kind == LOW_TOK_NUMBER)
            cl_fail(c, j, "E-LET-NOVALUE", "a binding names its value, and this one has none — a LEADING DOT is a stop, not part of a number: `.5` reads as `.` then `5`. Write `0.5`");
        if (cl_dot(c, j)) cl_fail(c, j, "E-LET-NOVALUE", "a binding names its value — `let x f64 0.5 .` (a number needs a digit on both sides of its point)");
        j = cl_term(c, j, false, false);
        if (cl_kw(c, j, "else")) return cl_fail_clause(c, j);
        return cl_need_dot(c, j, "a stop `.` must close the binding") + 1;
    }
    if (kw && cl_eq(t, "guard")) {
        proven_size_t j = cl_term(c, i + 1, false, false);
        if (!cl_kw(c, j, "else")) cl_fail(c, j, "E-FORM-UNEXPECTED", "`guard <condition> else …`");
        return cl_fail_clause(c, j);
    }
    if (kw && cl_eq(t, "set")) {
        proven_size_t j = cl_term(c, i + 1, true, false);
        j = cl_term(c, j, false, false);
        return cl_need_dot(c, j, "a stop `.` must close `set`") + 1;
    }
    if (kw && cl_eq(t, "return")) {
        proven_size_t j = cl_dot(c, i + 1) ? i + 1 : cl_term(c, i + 1, false, false);
        return cl_need_dot(c, j, "a stop `.` must close `return`") + 1;
    }
    if (kw && (cl_eq(t, "break") || cl_eq(t, "continue"))) {      // RFC-0143: an optional count of loops — `break 2 .`
        proven_size_t j = (i + 1 < c->n && c->T[i + 1].kind == LOW_TOK_NUMBER) ? i + 2 : i + 1;
        return cl_need_dot(c, j, "a stop `.` must close this statement") + 1;
    }
    if (kw && cl_eq(t, "expect")) return cl_need_dot(c, cl_term(c, i + 1, false, false), "a stop `.` must close `expect`") + 1;
    if (kw && cl_eq(t, "drop")) {
        cl_del(c, cl_need_dot(c, i + 2, "the dropped name is a variable — write `drop x. .`"));
        if (cl_kw(c, i + 3, "use")) {   // ★ RFC-0150 §6.0.6 — `drop n. use al. .` 마디를 그 얼로케이터에 돌려준다
            cl_del(c, cl_need_dot(c, i + 5, "the allocator is a variable — write `drop n. use al. .`"));
            return cl_need_dot(c, i + 6, "a stop `.` must close `drop`") + 1;
        }
        return cl_need_dot(c, i + 3, "a stop `.` must close `drop`") + 1;
    }
    if (kw && cl_eq(t, "if")) {
        proven_size_t j = i;
        for (;;) {
            j = cl_term(c, j + 1, false, false); j = cl_block(c, j);
            if (cl_kw(c, j, "else")) {
                if (cl_kw(c, j + 1, "if")) { j++; continue; }
                j = cl_block(c, j + 1);
            }
            break;
        }
        return cl_endstop(c, j, "a stop `.` must close `if … end`");
    }
    if (kw && cl_eq(t, "while")) return cl_endstop(c, cl_block(c, cl_term(c, i + 1, false, false)), "a stop `.` must close `while … end`");
    // ★ RFC-0150 Q3 — 원천 이름이 `count` 인 `for x count do` 는 옛 꼴이 아니다(뒤가 `do` · `if` 다).
    if (kw && cl_eq(t, "for") && ((cl_word(c, i + 2, "count") || cl_word(c, i + 2, "range") || (cl_id(c, i + 2) && c->T[i + 2].kw == LOW_KW_BE)) && !cl_dot(c, i + 3) &&
        !(cl_word(c, i + 2, "count") && cl_id(c, i + 3) && (c->T[i + 3].kw == LOW_KW_DO || c->T[i + 3].kw == LOW_KW_IF))))
        cl_fail(c, i, "E-FOR-OLD", "`for` walks elements only — counting is `repeat <name> <type> <n>. do … end .`, a range is `range <name> <type> <a>. <b>. do … end .`");
    if (kw && (cl_eq(t, "for") || cl_eq(t, "repeat") || cl_eq(t, "range") || cl_eq(t, "cycle"))) {
        proven_size_t j = i + 2;                         // 뒤의 파서는 되풀이 머리의 식을 인자 수로 묶지 않는다 — 괄호로 싸서 넘긴다
        if (cl_eq(t, "for")) {
            if (cl_word(c, j, "mut")) j++;
            j = cl_term(c, j, true, false);
        } else {
            j = cl_tyend(c, j, false); j = cl_term(c, j, true, false);
            if (!cl_eq(t, "range") && cl_kw(c, j, "step")) cl_fail(c, j, "E-FOR-HEAD", "`step` belongs to `range` — `range <name> <type> <a>. <b>. step <k> do … end .`");
            if (cl_eq(t, "cycle") && cl_kw(c, j, "do")) cl_fail(c, j, "E-FOR-HEAD", "`cycle <name> <type> <start> while <condition> next <step> do … end .`");
            if (cl_eq(t, "range")) {
                j = cl_term(c, j, true, false);
                if (cl_kw(c, j, "step")) j = cl_term(c, j + 1, true, false);
            }
            if (cl_eq(t, "cycle")) {
                if (!cl_kw(c, j, "while")) cl_fail(c, j, "E-FOR-HEAD", "`cycle <name> <type> <start> while <condition> next <step> do … end .`");
                j = cl_term(c, j + 1, true, false);
                if (!cl_kw(c, j, "next")) cl_fail(c, j, "E-FOR-HEAD", "`cycle <name> <type> <start> while <condition> next <step> do … end .`");
                j = cl_term(c, j + 1, true, false);
            }
        }
        if (cl_kw(c, j, "if")) j = cl_term(c, j + 1, true, false);
        return cl_endstop(c, cl_block(c, j), "a stop `.` must close the loop");
    }
    if (kw && cl_eq(t, "match")) {
        proven_size_t j = cl_word(c, i + 1, "comptime") ? cl_term(c, i + 2, true, false) : cl_term(c, i + 1, false, false);
        if (!cl_kw(c, j, "do")) cl_fail(c, j, "E-FORM-UNEXPECTED", "`match <value> do <cases> end .`");
        proven_size_t e = cl_mate(c, j), k = j + 1;
        while (k < e) {
            if (cl_kw(c, k, "else")) { k = cl_block(c, k + 1); continue; }
            if (!cl_kw(c, k, "case")) cl_fail(c, k, "E-FORM-UNEXPECTED", "inside `match` comes `case <pattern> do … end .`");
            k++;
            while (!cl_kw(c, k, "do")) {                 // 갈래 — 낱말들이다(점이 없다)
                if (cl_dot(c, k)) cl_fail(c, k, "E-FORM-UNEXPECTED", "a case has one shape: `case <pattern> do … end .` (the one-statement body is gone, RFC-0142)");
                cl_tk(c, k); k++;
            }
            k = cl_endstop(c, cl_block(c, k), "a stop `.` must close `case … end`");
        }
        j = e + 1;
        if (cl_kw(c, j, "else")) j = cl_block(c, j + 1);
        return cl_endstop(c, j, "a stop `.` must close `match … end`");
    }
    if (cl_eq(t, "region") && cl_kw(c, i + 3, "do")) return cl_endstop(c, cl_block(c, i + 3), "a stop `.` must close `region … end`");
    if (cl_eq(t, "borrow") && cl_id(c, i + 1) && !cl_dot(c, i + 1) && !cl_dot(c, i + 2))
        return cl_endstop(c, cl_block(c, cl_term(c, i + 2, false, false)), "a stop `.` must close `borrow … end`");
    if (cl_eq(t, "task_group") && (cl_kw(c, i + 1, "do") || cl_kw(c, i + 2, "do")))
        return cl_endstop(c, cl_block(c, cl_kw(c, i + 1, "do") ? i + 1 : i + 2), "a stop `.` must close `task_group … end`");
    if (!kw && cl_eq(t, "parallel") && cl_kw(c, i + 1, "do"))   // ★ RFC-0171 — parallel do <문장>* end .
        return cl_endstop(c, cl_block(c, i + 1), "a stop `.` must close `parallel do … end`");
    if (kw && (cl_eq(t, "export") || cl_eq(t, "unsafe") || cl_eq(t, "extern")) && (cl_kw(c, i + 1, "fn") || cl_kw(c, i + 1, "proc")))
        cl_fail(c, i, "E-LOCAL-EXPORT", "a local op is never exported, `extern` or `unsafe` — it is visible only inside its owner. Declare it at the top level to share it (RFC-0121 §6.6)");
    if (kw && (cl_eq(t, "type") || cl_eq(t, "struct") || cl_eq(t, "enum") || cl_eq(t, "newtype") || cl_eq(t, "trait") || cl_eq(t, "test") || cl_eq(t, "module")))
        cl_fail(c, i, "E-LOCAL-PLACE", "only `fn` and `proc` may be declared inside an op's body — types, actors, traits, tests and modules are declared at the top level (RFC-0121 §6.6)");
    if (kw && (cl_eq(t, "fn") || cl_eq(t, "proc"))) return cl_op_decl(c, i);
    if (kw && cl_eq(t, "else"))
        cl_fail(c, i, "E-STMT-ELSE", "`else` belongs after the `end` of the block before it — `if c. do … end else do … end .`");
    if (kw && cl_eq(t, "do")) cl_fail(c, i, "E-BLOCK-NOHEAD", "a `do … end` block needs a head that owns it — `if … do`, `while … do`, `fn … do`, `lit T do` …");
    if (kw && (cl_eq(t, "end") || cl_eq(t, "case")))
        cl_fail(c, i, "E-FORM-UNEXPECTED", "a statement belongs here");
    if (!kw && ((cl_eq(t, "pipe") && !cl_dot(c, i + 1)) ||
                (cl_eq(t, "bulk") && !cl_dot(c, i + 1)) ||
                (cl_eq(t, "parallel") && cl_word(c, i + 1, "bulk"))))
        return cl_term(c, i, false, false);
    return cl_term(c, i, false, true);                   // 호출 문장 — 그 호출의 닫는 점이 문장의 점이다
}

static proven_size_t cl_clause(cl_t *c, proven_size_t i) {
    const low_token_t *t = cl_tk(c, i);
    if (t->kind == LOW_TOK_DOT)
        cl_fail_edit(c, i, "E-CLOSER-EXTRA", "this stop closes nothing — the clause before it is already closed",
                     LOW_EDIT_GUESS, t->line, t->col, t->line, t->col + 1, "");
    if (t->kind != LOW_TOK_IDENT) cl_fail(c, i, "E-FORM-UNEXPECTED", "a clause belongs here");
    if (cl_eq(t, "requires") || cl_eq(t, "ensures")) {
        proven_size_t j = i + 1;
        while (cl_id(c, j) && cl_in(&c->T[j], CL_GRADE) && !cl_dot(c, j + 1)) j++;
        return cl_need_dot(c, cl_term(c, j, false, false), "a stop `.` must close the clause") + 1;
    }
    if (cl_eq(t, "errors")) {                            // errors <갈래> [<조건>] . — 조건은 식이다(제 점으로 닫힌다)
        proven_size_t j = i + 2;
        cl_tk(c, i + 1);
        if (!cl_dot(c, j)) j = cl_term(c, j, false, false);
        return cl_need_dot(c, j, "a stop `.` must close the clause") + 1;
    }
    cl_fixed(c, i);
    if (cl_eq(t, "mailbox") && cl_word(c, i + 1, "bounded") && !cl_dot(c, i + 2)) cl_shut(c, i + 3, "`mailbox bounded <N> .`");
    if (cl_eq(t, "failure") && (cl_word(c, i + 2, "never") || cl_word(c, i + 2, "always"))) cl_shut(c, i + 3, "`failure restart never .` or `failure restart always .`");
    if (cl_eq(t, "input")) {
        proven_size_t j = i + 1;
        if (cl_word(c, j, "comptime")) j++;
        if (cl_word(c, j + 1, "type")) cl_shut(c, j + 2, "`input comptime <name> type .`");
        else cl_ty_shut(c, j + 1, "`input <name> <type> .` takes one type and then its stop (a generic type stands in parentheses: `input b (box t) .`)");
        if (!cl_word(c, j + 1, "type") && !cl_dot(c, j + 1)) (void)cl_ty_try(c, j + 1, NOPE, true);
    }
    if (cl_eq(t, "using")) cl_ty_shut(c, i + 2, "`use <name> <type> .`");
    if (cl_eq(t, "using") && !cl_dot(c, i + 2)) (void)cl_ty_try(c, i + 2, NOPE, true);
    if (cl_eq(t, "output") && !cl_dot(c, i + 1)) {
        proven_size_t d = i + 1;
        while (d < c->n && !cl_dot(c, d) && c->T[d].kind != LOW_TOK_EOF) d++;
        c->paren_bad = false;                            // `output box u64 .` 은 «이름이 box 인 u64» 로도 읽힌다 — 제네릭의 이름이면 괄호가 빠진 것이다
        if (!cl_ty_try(c, i + 1, d, true)) {
            cl_preraise(c);
            if (memchr(c->T[i + 1].lex.ptr, '.', c->T[i + 1].lex.size)) cl_paren_missing(c, i + 2, true);   // `output m.box u64 .` — 점이 든 낱말은 결과의 이름이 아니다
            if (!cl_ty_try(c, i + 2, d, true)) cl_preraise(c);
        }
    }
    if (cl_eq(t, "effects") && c->inner)                 // 액터의 op 과 트레이트의 서명 — 최상위 op 의 것은 뒤의 검사(E-EFFECT-UNDEF)가 본다
        for (proven_size_t j = i + 1; cl_id(c, j) || cl_kw(c, j, "state"); j++) {
            if (cl_kw(c, j, "state")) continue;           // `state` 는 예약어이면서 효과의 이름이다
            if (cl_word(c, j, "via") && cl_id(c, j + 1)) { j++; continue; }
            if (cl_in(&c->T[j], CL_CLAUSE)) break;
            if (!ck_effect_word_known(c->T[j].lex))
                cl_fail(c, j, "E-EFFECT-UNDEF", "unknown effect — the vocabulary is closed (annex A.2). A typo here would silently leave the effect undeclared");
        }
    if (cl_eq(t, "asm")) {
        static const char *const OPT[] = { "pure", "nomem", "readonly", "nostack", "preserves_flags", "clobber", NULL };
        for (proven_size_t q = i + 1; q < c->n && !cl_kw(c, q, "do") && !cl_kw(c, q, "end"); q++)
            if (cl_word(c, q, "options"))
                for (proven_size_t z = q + 1; cl_id(c, z) && !cl_eq(&c->T[z], "clobber") && !cl_kw(c, z, "do"); z++)
                    if (!cl_in(&c->T[z], OPT))
                        cl_fail(c, z, "E-FORM-UNEXPECTED", "`options` takes words from a closed set: pure · nomem · readonly · nostack · preserves_flags (section 6.9.1)");
        proven_size_t j = i;
        while (!cl_kw(c, j, "do") && !cl_kw(c, j, "end")) { cl_tk(c, j); j++; }
        return j;
    }
    proven_size_t j = i + 1;
    if (cl_eq(t, "input") && cl_id(c, i + 1) && c->T[i + 1].kw != LOW_KW_NONE)
        cl_fail(c, i + 1, "E-NAME-KEYWORD", "a reserved word cannot be a name — pick another one");
    for (;;) {
        const low_token_t *k = cl_tk(c, j);
        if (k->kind == LOW_TOK_LPAREN) { j = cl_mate(c, j) + 1; continue; }
        if (k->kind == LOW_TOK_DOT && j == i + 2 && cl_eq(t, "input") && j + 1 < c->n && c->T[j + 1].kind == LOW_TOK_IDENT && c->T[j + 1].kw == LOW_KW_NONE &&
            !cl_eq(&c->T[j + 1], "input") && !cl_eq(&c->T[j + 1], "output") && !cl_eq(&c->T[j + 1], "requires") && !cl_eq(&c->T[j + 1], "ensures") &&
            !cl_eq(&c->T[j + 1], "effects") && !cl_eq(&c->T[j + 1], "errors"))
            cl_fail_edit(c, j, "E-CLOSER-EXTRA", "this stop sits in the middle of a clause — `input <name> <type> .` closes once, after the type",
                         LOW_EDIT_GUESS, k->line, k->col, k->line, k->col + 1, "");
        if (k->kind == LOW_TOK_DOT) return j + 1;
        if (cl_kw(c, j, "do") || cl_kw(c, j, "end"))
            cl_fail_edit(c, i, "E-DOT-MISSING", "a stop `.` must close this clause",
                         LOW_EDIT_CERTAIN, k->line, k->col, k->line, k->col, ". ");
        if (k->kind == LOW_TOK_IDENT && (cl_eq(k, "input") || cl_eq(k, "output") || cl_eq(k, "requires") || cl_eq(k, "ensures") ||
                                         cl_eq(k, "effects") || cl_eq(k, "errors")))
            cl_fail_edit(c, i, "E-DOT-MISSING", "this header clause is not closed — each clause ends with its own stop (`input a u64 . output u64 .`)",
                         LOW_EDIT_CERTAIN, k->line, k->col, k->line, k->col, ". ");
        j++;
    }
}
static void cl_fields(cl_t *c, proven_size_t k, proven_size_t e) {
    while (k < e) {
        proven_size_t d = k;
        while (d < e && !cl_dot(c, d)) d++;
        if (cl_id(c, k)) {
            const char *const SHAPE = "a field is one name and one type: `<name> <type> .` (one of `big` · `little` · `rw` · `ro` · `wo` may follow the type)";
            if (cl_eq(&c->T[k], "layout") || cl_eq(&c->T[k], "align") || cl_eq(&c->T[k], "mmio")) cl_fixed(c, k);
            else if (cl_eq(&c->T[k], "input")) {         // 제네릭 구조체의 매개변수
                proven_size_t q = cl_word(c, k + 1, "comptime") ? k + 3 : k + 2;
                if (cl_word(c, q, "type")) cl_shut(c, q + 1, "`input comptime <name> type .`");
                else cl_ty_shut(c, q, "`input comptime <name> <type> .`");
            } else if (!cl_eq(&c->T[k], "comptime") && !cl_dot(c, k + 1)) {
                c->paren_bad = false;
                proven_size_t q = cl_ty_past(c, k + 1);
                if (q == NOPE) cl_preraise(c);
                if (q != NOPE) cl_paren_missing(c, q, true);
                while (q != NOPE && q < d && (cl_word(c, q, "big") || cl_word(c, q, "little") || cl_word(c, q, "rw") || cl_word(c, q, "ro") || cl_word(c, q, "wo"))) q++;
                if (q != NOPE && q < d && cl_id(c, q) && c->T[q].line == c->T[k].line && !cl_in(&c->T[q], CL_CLAUSE))
                    cl_fail(c, q, "E-FIELD-MARK", "unknown marker on a field — a field is one name and one type, and only `big` · `little` · `rw` · `ro` · `wo` may follow the type (section 6.2.15)");
                if (q != NOPE && q < c->n) cl_shut(c, q, SHAPE);
            }
        }
        if (cl_id(c, k) && !cl_eq(&c->T[k], "comptime") && !cl_eq(&c->T[k], "layout") && !cl_eq(&c->T[k], "align") && !cl_eq(&c->T[k], "mmio") && d > k + 1)
            (void)cl_ty_try(c, k + 1, d, true);
        k = d + 1;
    }
}
static proven_size_t cl_op_decl(cl_t *c, proven_size_t i) {
    proven_size_t j = i + 2;
    if (cl_kw(c, j, "do") && c->ext && cl_id(c, j + 1) && cl_in(&c->T[j + 1], CL_CLAUSE)) {   // extern — 블록 안에 절
        proven_size_t e = cl_mate(c, j), k = j + 1;
        while (k < e) k = cl_clause(c, k);
        return cl_endstop(c, e + 1, "a stop `.` must close the declaration");
    }
    while (!cl_kw(c, j, "do")) {
        if (cl_kw(c, j, "return") || cl_kw(c, j, "let") || cl_kw(c, j, "var") || cl_kw(c, j, "set") || cl_kw(c, j, "if") ||
            cl_kw(c, j, "while") || cl_kw(c, j, "guard") || cl_kw(c, j, "match") || cl_kw(c, j, "end"))
            cl_fail(c, j, "E-STMT-NODO", "an op's body is a block — `fn <name> <clauses> do … end .`");
        j = cl_clause(c, j);
    }
    return cl_endstop(c, cl_block(c, j), "a stop `.` must close the declaration (`fn … end .`)");
}
static proven_size_t cl_top(cl_t *c, proven_size_t i) {
    c->ext = false; c->inner = false;
    proven_size_t j = i;
    while (cl_kw(c, j, "export") || cl_kw(c, j, "extern") || cl_kw(c, j, "unsafe")) {
        if (cl_kw(c, j, "extern")) c->ext = true;
        j++;
        if (cl_word(c, j, "target")) j += 2;
    }
    const low_token_t *t = cl_tk(c, j);
    if (t->kind == LOW_TOK_DOT)
        cl_fail_edit(c, j, "E-CLOSER-EXTRA", "this stop closes nothing — the declaration before it is already closed",
                     LOW_EDIT_GUESS, t->line, t->col, t->line, t->col + 1, "");
    if (t->kind != LOW_TOK_IDENT) cl_fail(c, j, "E-TOPLEVEL", "a declaration belongs here");
    bool kw = t->kw != LOW_KW_NONE;
    if (cl_eq(t, "module") && !cl_dot(c, j + 1)) cl_shut(c, j + 2, "`module <name> .`");
    if (cl_eq(t, "package") && !cl_dot(c, j + 1) && !cl_dot(c, j + 2)) cl_shut(c, j + 3, "`package <key> <value> .`");
    if (cl_eq(t, "use") && !cl_dot(c, j + 1)) {
        proven_size_t k = j + 2;
        if (cl_word(c, k, "from") && !cl_dot(c, k + 1)) k += 2;
        if (cl_word(c, k, "hash") && !cl_dot(c, k + 1)) k += 2;
        if (cl_word(c, k, "as") && !cl_dot(c, k + 1)) k += 2;
        cl_shut(c, k, "`use <module> [from \"<file>\"] [as <name>] .`");
    }
    if (cl_eq(t, "build") && !cl_dot(c, j + 1)) {
        if (cl_word(c, j + 1, "option")) {               // build option <이름> <종류> [<고를 값>…] { default <값> | depends <이름> }
            proven_size_t k = j + 4;
            bool choice = cl_word(c, j + 3, "choice");
            while (k < c->n && !cl_dot(c, k) && !cl_dot(c, j + 2) && !cl_dot(c, j + 3)) {
                if ((cl_word(c, k, "default") || cl_word(c, k, "depends")) && !cl_dot(c, k + 1)) k += 2;
                else if (choice && (c->T[k].kind == LOW_TOK_NUMBER || cl_word(c, k, "true") || cl_word(c, k, "false"))) k++;
                else cl_shut(c, k, "`build option <name> bool|int|choice … default <value> [depends <option>] .`");
            }
        } else {
            static const char *const ONE[] = { "tier", "profile", "absorb", "entry", "target", "limb_bits", "comptime_steps", NULL };
            bool one = cl_id(c, j + 1) && cl_in(&c->T[j + 1], ONE);
            if (!one || !cl_dot(c, j + 2)) cl_shut(c, j + (one ? 3 : 2), one ? "`build <key> <value> .`" : "`build <mode> .`");
        }
    }
    if (cl_eq(t, "module") || cl_eq(t, "use") || cl_eq(t, "package") || cl_eq(t, "build")) {
        while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
        return j + 1;
    }
    // ★ RFC-0147 §7.1 (소유자 결정 2026-10-12 «def 뺍시다») — 타입 선언은 제 낱말로 시작한다: `struct` · `enum` · `type` · `newtype`.
    //   `def` 는 낱말이 아니다(저자의 이름이 될 수 있다). 옛 머리 `struct …` 는 그 꼴일 때만 알아보고 거절한다.
    if (!kw && cl_eq(t, "def") && (cl_kw(c, j + 1, "struct") || cl_kw(c, j + 1, "enum") || cl_kw(c, j + 1, "type") || cl_kw(c, j + 1, "newtype")))
        cl_fail(c, j, "E-DEF-OLD", "a type declaration starts with its own word — delete `def`: `struct <name> do … end .` · `enum <name> do … end .` · `type <name> <type> .` · `newtype <name> <type> .`");
    if (kw && (cl_eq(t, "type") || cl_eq(t, "newtype"))) {
        cl_ty_shut(c, j + 2, "`type <name> <type> .`");
        (void)cl_ty_try(c, j + 2, NOPE, false);
        while (!cl_dot(c, j)) { cl_tk(c, j); j++; }
        return j + 1;
    }
    if (kw && (cl_eq(t, "struct") || cl_eq(t, "enum"))) {
        if (!cl_kw(c, j + 2, "do")) cl_fail(c, j + 2, cl_dot(c, j + 2) ? "E-STMT-NODO" : "E-FORM-UNEXPECTED", "`struct <name> do … end .`");
        proven_size_t e = cl_mate(c, j + 2);
        if (cl_eq(t, "struct")) cl_fields(c, j + 3, e);
        else for (proven_size_t k = j + 3; k < e; k++) {   // 갈래 — `<이름> { <칸> <타입> } .`
            bool head = cl_word(c, k, "input") || cl_word(c, k, "layout") || cl_word(c, k, "align");
            if (cl_word(c, k, "input")) {
                proven_size_t q = cl_word(c, k + 1, "comptime") ? k + 3 : k + 2;
                if (cl_word(c, q, "type")) cl_shut(c, q + 1, "`input comptime <name> type .`");
            } else if (head) cl_fixed(c, k);
            while (!head && k < e && cl_id(c, k) && !cl_dot(c, k + 1)) {
                if (k + 1 < e && c->T[k + 1].line != c->T[k].line) break;      // 점 없이 줄을 바꿨다 — E-ENUM-DOT 이 말한다
                c->paren_bad = false;
                proven_size_t p = cl_id(c, k + 1) ? cl_ty_past(c, k + 2) : NOPE;
                if (p == NOPE) cl_preraise(c);
                if (p != NOPE && cl_dot(c, p + 1)) cl_paren_missing(c, p, true);
                if (cl_id(c, k + 1) && cl_dot(c, k + 2)) cl_shut(c, k + 1, "a variant is a name and then pairs of a field name and a type: `<variant> <field> <type> .`");
                if (p == NOPE || p >= e) break;
                k = p - 1;
                if (cl_dot(c, p)) break;
                if (!cl_id(c, p)) break;
            }
            while (k < e && !cl_dot(c, k)) k++;
        }
        return cl_endstop(c, e + 1, "a stop `.` must close the declaration (`struct … end .`)");
    }
    if (kw && (cl_eq(t, "fn") || cl_eq(t, "proc"))) return cl_op_decl(c, j);
    if (kw && cl_eq(t, "trait") && cl_kw(c, j + 2, "do")) {
        // 서명 = op 이름 + 절들. 절은 제 점으로 닫히고 그 안의 식도 제 점으로 닫히므로, 절의 점 다음에 오는 «절 낱말이 아닌 이름» 이
        // 곧 다음 서명의 이름이다 — 글자만으로 갈린다(1.7 에서는 갈리지 않던 자리다).
        proven_size_t e = cl_mate(c, j + 2), k = j + 3;
        c->inner = true;
        while (k < e) {
            if (cl_id(c, k) && cl_in(&c->T[k], CL_CLAUSE)) k = cl_clause(c, k);
            else if (cl_id(c, k)) {
                if (c->T[k].kw == LOW_KW_NONE && cl_id(c, k + 1) && k + 1 < e && !cl_in(&c->T[k + 1], CL_CLAUSE) && !low_removed_word_why(c->T[k + 1].lex))
                    cl_fail(c, k + 1, "E-FORM-UNEXPECTED", "a signature is one op name and its clauses: `<op name> input … . output … .`");
                k++;
            }
            else if (cl_dot(c, k)) k++;                  // 절 없는 서명(`area .`) — 그 꼴의 잘못은 뒤의 검사가 말한다
            else cl_fail(c, k, "E-FORM-UNEXPECTED", "inside `trait` come signatures: `<op name> <clauses>`");
        }
        return cl_endstop(c, e + 1, "a stop `.` must close the declaration (`trait … end .`)");
    }
    if (kw && cl_eq(t, "contract") && cl_kw(c, j + 2, "do")) {
        proven_size_t e = cl_mate(c, j + 2), k = j + 3;
        while (k < e) k = cl_clause(c, k);
        return cl_endstop(c, e + 1, "a stop `.` must close the declaration (`contract … end .`)");
    }
    if (kw && cl_eq(t, "actor") && cl_kw(c, j + 2, "do")) {
        proven_size_t e = cl_mate(c, j + 2), k = j + 3;
        c->inner = true;
        while (k < e) {
            if (cl_kw(c, k, "state") && cl_kw(c, k + 1, "do")) {
                proven_size_t m = cl_mate(c, k + 1);
                cl_fields(c, k + 2, m);
                k = cl_endstop(c, m + 1, "a stop `.` must close `state … end`");
            } else if (cl_kw(c, k, "fn") || cl_kw(c, k, "proc")) k = cl_op_decl(c, k);
            else if (cl_kw(c, k, "export") || cl_kw(c, k, "unsafe")) k++;
            else if (cl_word(c, k, "on")) cl_fail(c, k, "E-VOCAB-REMOVED", "`on` is gone — a handler inside an actor is written `fn` or `proc`");
            else k = cl_clause(c, k);
        }
        return cl_endstop(c, e + 1, "a stop `.` must close the declaration (`actor … end .`)");
    }
    if (kw && cl_eq(t, "test")) {
        proven_size_t k = j + 2;
        if (cl_word(c, k, "schedule") && !cl_dot(c, k + 1)) {
            proven_size_t q = k + 2;
            if (cl_word(c, q, "limit") && !cl_dot(c, q + 1)) q += 2;
            cl_shut(c, q, "`test <name> schedule explore_interleavings [limit <N>] . do … end .`");
        }
        if (cl_word(c, k, "schedule")) { while (!cl_dot(c, k)) { cl_tk(c, k); k++; } k++; }
        return cl_endstop(c, cl_block(c, k), "a stop `.` must close the declaration (`test … end .`)");
    }
    if (kw && (cl_eq(t, "let") || cl_eq(t, "var"))) return cl_stmt(c, j);
    {   const char *why = low_removed_word_why(t->lex);
        if (why) cl_fail(c, j, "E-VOCAB-REMOVED", why);
    }
    cl_fail(c, j, "E-TOPLEVEL", "this word does not start a declaration");
}

bool low_closer_lower(proven_allocator_t heap, proven_array_t *tokens, proven_array_t *diags) {
    cl_t c = { .T = (low_token_t *)tokens->data, .n = tokens->len, .stmt_head = NOPE };
    if (c.n == 0) return true;
    // ★ W-20261112-0207 — 이 패스의 작업 배열 다섯은 한 아레나에서(끝에서 한 번에 돌려준다)
    low_scratch_t sc_;
    proven_size_t ndecl = 0;
    for (proven_size_t i = 0; i + 2 < c.n; i++) ndecl += cl_tydecl(&c, i);
    c.own.cap = cl_names_cap(ndecl);
    (void)low_scratch_open(&sc_, 2 * low_scratch_need(c.n, 1) + 2 * low_scratch_need(c.n, sizeof(unsigned short)) + 3 * low_scratch_need(c.n, sizeof(proven_size_t)) +
                                 low_scratch_need(c.own.cap, sizeof(proven_size_t)));
    c.del = (unsigned char *)low_scratch_zalloc(&sc_, c.n, 1);
    c.tyw = (unsigned char *)low_scratch_zalloc(&sc_, c.n, 1);
    c.lp = (unsigned short *)low_scratch_zalloc(&sc_, c.n, sizeof *c.lp);
    c.rp = (unsigned short *)low_scratch_zalloc(&sc_, c.n, sizeof *c.rp);
    c.mate = (proven_size_t *)low_scratch_zalloc(&sc_, c.n, sizeof *c.mate);
    proven_size_t *st = (proven_size_t *)low_scratch_zalloc(&sc_, c.n, sizeof *st);
    c.jl = (proven_size_t *)low_scratch_zalloc(&sc_, c.n, sizeof *c.jl);   // ★ W-20261209-1712 — 되돌리기 기록
    volatile bool ok = false;                            // setjmp 뒤에 읽는다(-Wclobbered)
    c.own.slot = (proven_size_t *)low_scratch_zalloc(&sc_, c.own.cap, sizeof *c.own.slot);
    if (c.del && c.tyw && c.lp && c.rp && c.mate && st && c.jl && c.own.slot) {
        for (proven_size_t i = 0; i + 2 < c.n; i++)      // 선언한 타입들
            if (cl_tydecl(&c, i)) cl_names_add(&c.own, c.T, i + 1);
        proven_size_t np = 0, nd = 0;                    // 괄호 · do/end 의 짝 — 두 벌의 더미를 한 배열의 양끝에 둔다
        for (proven_size_t i = 0; i < c.n; i++) c.mate[i] = NOPE;
        for (proven_size_t i = 0; i < c.n; i++) {
            const low_token_t *t = &c.T[i];
            if (t->kind == LOW_TOK_LPAREN) st[np++] = i;
            else if (t->kind == LOW_TOK_RPAREN) { if (np) { proven_size_t j = st[--np]; c.mate[j] = i; c.mate[i] = j; } }
            else if (cl_kw(&c, i, "do")) st[c.n - 1 - nd++] = i;
            else if (cl_kw(&c, i, "end")) { if (nd) { proven_size_t j = st[c.n - nd--]; c.mate[j] = i; } }
        }
        if (setjmp(c.jb) == 0) {
            // ★ RFC-0155 §8-2 — 옛 차례는 어느 자리에 적혔든(절 · 칸 · 괄호 안) 이 단계에서 거절한다. `vec` 라는 구조체를 짓는 파일
            //   (lib/vecgen.low)의 `vec` 는 그 구조체다.
            if (!g_cl_lenient) {
                bool own_vec = false;
                for (proven_size_t i = 0; i + 1 < c.n; i++) if (cl_word(&c, i, "struct") && cl_word(&c, i + 1, "vec")) own_vec = true;
                for (proven_size_t i = 0; i + 1 < c.n; i++)
                    if ((cl_word(&c, i, "array") || cl_word(&c, i, "matrix") || (!own_vec && cl_word(&c, i, "vec"))) && cl_tystart(&c, i + 1) &&
                        !(i > 0 && cl_word(&c, i - 1, "struct")))
                        cl_fail(&c, i + 1, "E-TYPE-ORDER", cl_order_why(&c.T[i]));
            }
            proven_size_t i = 0;
            while (i < c.n && c.T[i].kind != LOW_TOK_EOF) i = cl_top(&c, i);
            ok = true;
        } else {
            (void)proven_array_push(diags, &c.err);
        }
    }
    if (ok) {
        proven_size_t extra = 0;
        for (proven_size_t i = 0; i < c.n; i++) extra += c.lp[i] + c.rp[i];
        proven_array_t out = PROVEN_ARRAY_INIT(heap, low_token_t, c.n + extra + 1).value;
        for (proven_size_t i = 0; i < c.n; i++) {
            low_token_t t = c.T[i];
            for (unsigned q = 0; q < c.lp[i]; q++) {
                low_token_t p = { .kind = LOW_TOK_LPAREN, .lex = { .ptr = (const proven_byte_t *)"(", .size = 1 }, .line = t.line, .col = t.col };
                (void)proven_array_push(&out, &p);
            }
            if (!c.del[i]) (void)proven_array_push(&out, &t);
            for (unsigned q = 0; q < c.rp[i]; q++) {
                low_token_t p = { .kind = LOW_TOK_RPAREN, .lex = { .ptr = (const proven_byte_t *)")", .size = 1 }, .line = t.line, .col = t.col };
                (void)proven_array_push(&out, &p);
            }
        }
        proven_array_destroy(tokens);
        *tokens = out;
    }
    low_scratch_close(&sc_);
    return ok;
}



// ════════════════════════════════════════════════════════════════════════════════════════════════
// ★★★ **거꾸로 — 서식기가 찍은 글을 새 표면으로 올린다** (`--fmt`).
//
//   서식기는 안쪽 나무를 걸어 «호출마다 괄호로 싼» 글을 찍는다(RFC-0046 R5 — 괄호 = 렌더링 계층). 그 글에서는 호출의 끝이
//   괄호로 정해지므로, 새 표면으로 올리는 데에도 선언이 필요 없다: 괄호를 벗기고 닫는 점을 찍고(`(add a b)` → `add a. b. .`),
//   값 자리의 이름에 점을 붙이고, 블록으로 끝난 것 뒤에 점을 찍는다. 위의 내림(`low_closer_lower`)의 정확한 역이다 —
//   같은 닫힌 어휘를 읽는다. 줄바꿈과 들여쓰기는 서식기가 찍은 그대로 둔다(글자를 끼우고 지울 뿐이다).
//
//   `method` 의 op 이름은 글자로는 마디와 갈리지 않으므로, 내림이 그 토큰에 표시(aux = ".")를 남기고 서식기가 그 이름 뒤에
//   점을 붙여 찍는다. 여기서는 «이름에 붙은 점» 을 그 표시로 읽는다.
typedef struct {
    low_token_t  *T;
    proven_size_t n;
    unsigned char *del, *dot;         // 지운다 · 뒤에 붙은 점 하나
    unsigned short *close, *lp, *rp;  // 뒤에 ` .` 몇 개 · 앞에 `(` · 뒤에 `)`
    proven_size_t *mate;
    cl_names_t gen;                   // 이 글이 선언한 제네릭 struct · enum 의 이름 — `up_generic`
    bool ext;
    proven_size_t cur;                // 마지막으로 본 자리(못 올렸을 때 어디였는지 말한다)
    jmp_buf jb;
} up_t;

static bool up_id(up_t *u, proven_size_t i) { return i < u->n && u->T[i].kind == LOW_TOK_IDENT; }
static bool up_kw(up_t *u, proven_size_t i, const char *w) { return up_id(u, i) && u->T[i].kw != LOW_KW_NONE && cl_eq(&u->T[i], w); }
static bool up_word(up_t *u, proven_size_t i, const char *w) { return up_id(u, i) && cl_eq(&u->T[i], w); }
static bool up_dot(up_t *u, proven_size_t i) { return i < u->n && u->T[i].kind == LOW_TOK_DOT; }
[[noreturn]] static void up_fail(up_t *u) { longjmp(u->jb, 1); }
static const low_token_t *up_tk(up_t *u, proven_size_t i) { if (i < u->n) u->cur = i; if (i >= u->n || u->T[i].kind == LOW_TOK_EOF) up_fail(u); return &u->T[i]; }
static proven_size_t up_mate(up_t *u, proven_size_t i) { if (i >= u->n || u->mate[i] == NOPE) up_fail(u); return u->mate[i]; }
static bool up_stop(up_t *u, proven_size_t i) {
    if (i >= u->n) return true;
    const low_token_t *t = &u->T[i];
    if (t->kind == LOW_TOK_DOT || t->kind == LOW_TOK_RPAREN || t->kind == LOW_TOK_EOF) return true;
    return t->kind == LOW_TOK_IDENT && t->kw != LOW_KW_NONE &&
           (cl_eq(t, "do") || cl_eq(t, "else") || cl_eq(t, "end") || cl_eq(t, "if") || cl_eq(t, "step") || cl_eq(t, "while") || cl_eq(t, "next"));
}
// 이름에 붙은 점(서식기가 `method` 의 op 이름 뒤에 찍은 표시)인가
static bool up_glued(up_t *u, proven_size_t j) {
    return j > 0 && up_dot(u, j) && u->T[j - 1].kind == LOW_TOK_IDENT && u->T[j - 1].line == u->T[j].line &&
           u->T[j - 1].col + u->T[j - 1].lex.size == u->T[j].col;
}
static bool up_island_op(const low_token_t *t) {
    static const char *const W[] = { "eq","ne","lt","le","gt","ge","and","or", NULL };
    return t->kind == LOW_TOK_OP || (t->kind == LOW_TOK_IDENT && cl_in(t, W));
}
static proven_size_t up_item(up_t *u, proven_size_t i);
static void up_call(up_t *u, proven_size_t h, proven_size_t e);
static proven_size_t up_stmt(up_t *u, proven_size_t i);
static proven_size_t up_block(up_t *u, proven_size_t i);
static proven_size_t up_op_decl(up_t *u, proven_size_t i);

// 타입 자리 [a, b): 한정사 뒤에 낱말이 둘 이상이고 머리가 생성자가 아니면 «인자를 받는 사용자 타입» 이다 — 괄호로 싼다.
// 이 낱말이 제네릭 타입의 이름인가 — 이 글이 `struct`/`enum <이름> do input …` 으로 선언했거나(`vec` 처럼 내장 낱말과 같은 이름도), 다른 모듈의
//   이름(`m.box`)이다(점이 든 낱말은 결과의 이름이 되지 못한다). 서식기가 타입의 괄호를 되돌려 적을 때 본다(정본 §6.2.26).
static bool up_generic(up_t *u, proven_size_t a) {
    if (memchr(u->T[a].lex.ptr, '.', u->T[a].lex.size)) return true;
    return *cl_names_at(&u->gen, u->T, u->T[a].lex) != 0;
}
static bool up_gendecl(up_t *u, proven_size_t i) {
    return (up_word(u, i, "struct") || up_word(u, i, "enum")) && up_id(u, i + 1) && up_word(u, i + 2, "do") && up_word(u, i + 3, "input");
}
static bool up_builtin_ty(up_t *u, proven_size_t a) {         // 언어에 든 타입의 첫 낱말
    const low_token_t *h = &u->T[a];
    return (cl_in(h, CL_T_ZERO) || cl_in(h, CL_T_PRE1) || cl_in(h, CL_T_CTOR)) && !up_generic(u, a);
}
static proven_size_t up_tyend(up_t *u, proven_size_t i);
// 타입 [a, b) 안에서 저자의 타입이 받는 내장 타입의 괄호를 지운다 — 내림이 싼 것이다(`(box (slice u8))` → `(box slice u8)`, 정본 §6.2.26).
//   오류를 적지 않은 `(result u64)` 의 괄호는 남긴다.
static void up_ty_args(up_t *u, proven_size_t a, proven_size_t b) {
    for (proven_size_t q = a; q < b; q++) {
        if (!up_id(u, q) || up_builtin_ty(u, q) || !(q == a || u->T[q - 1].kind == LOW_TOK_LPAREN)) continue;
        const proven_size_t e = q == a ? b : up_mate(u, q - 1);
        for (proven_size_t r = q + 1; r < e; r++) {
            if (u->T[r].kind != LOW_TOK_LPAREN) continue;
            const proven_size_t m = up_mate(u, r);
            if (up_id(u, r + 1) && up_builtin_ty(u, r + 1) && (!cl_eq(&u->T[r + 1], "result") || up_tyend(u, r + 2) < m)) { u->del[r] = 1; u->del[m] = 1; }
            r = m;
        }
    }
}
static void up_type_span(up_t *u, proven_size_t a, proven_size_t b) {
    while (a < b && up_id(u, a) && cl_in(&u->T[a], CL_QUAL)) a++;
    up_ty_args(u, a, b);
    if (b <= a + 1 || !up_id(u, a)) return;
    if (up_builtin_ty(u, a)) return;
    u->lp[a]++; u->rp[b - 1]++;
}
static proven_size_t up_tyend(up_t *u, proven_size_t i) {     // 글자만으로 끝나는 타입(바인딩 · 되풀이의 자리)
    const low_token_t *t = up_tk(u, i);
    if (t->kind == LOW_TOK_LPAREN) { up_ty_args(u, i + 1, up_mate(u, i)); return up_mate(u, i) + 1; }
    if (t->kind != LOW_TOK_IDENT) up_fail(u);
    if (cl_in(t, CL_T_ZERO)) return i + 1;
    if (cl_in(t, CL_T_PRE1)) return up_tyend(u, i + 1);
    if (cl_eq(t, "result")) return up_tyend(u, up_tyend(u, i + 1));
    if (cl_eq(t, "array") || cl_eq(t, "vec")) { up_tk(u, i + 1); return up_tyend(u, i + 2); }   // RFC-0155 §8-2 — 개수 · 원소 타입(서식기는 새 차례로 찍는다)
    if (cl_eq(t, "matrix")) {                            // RFC-0144 · RFC-0155 §8-2 — 차원 수 k · 크기 k 개 · 원소 타입
        unsigned long long k = 0;
        if (i + 1 >= u->n || !cl_decimal(&u->T[i + 1], &k) || k > MX_MAXRANK) up_fail(u);
        for (unsigned long long q = 0; q < k; q++) up_tk(u, i + 2 + (proven_size_t)q);
        return up_tyend(u, i + 2 + (proven_size_t)k);
    }
    if (cl_eq(t, "bitset") || cl_eq(t, "mask") || cl_eq(t, "bits")) return (i + 1 < u->n && u->T[i + 1].kind == LOW_TOK_NUMBER) ? i + 2 : i + 1;
    if (cl_eq(t, "cap") || cl_eq(t, "region")) return i + 2;
    return i + 1;
}
static void up_island(up_t *u, proven_size_t j, proven_size_t e) {
    bool operand = true;
    while (j < e) {
        const low_token_t *x = &u->T[j];
        if (operand) {
            if (x->kind == LOW_TOK_LPAREN) {
                proven_size_t m = up_mate(u, j);
                if (j + 2 < m && up_island_op(&u->T[u->T[j + 1].kind == LOW_TOK_LPAREN ? up_mate(u, j + 1) + 1 : j + 2])) up_island(u, j + 1, m);
                else up_call(u, j + 1, m);               // 괄호로 싼 호출 — 섬 안에서는 괄호를 남긴다
                j = m + 1;
            }
            else if (x->kind == LOW_TOK_OP) { j++; continue; }
            else j = up_item(u, j);
            operand = false;
        } else { j++; operand = true; }
    }
}
static proven_size_t up_top(up_t *u, proven_size_t i);
// 서식기는 타입 인자를 받는 구조체 값을 `(lit <이름>) <타입 인자>… do … end` 로 찍는다. 그 꼴이면 읽고 끝 자리를 돌려준다(아니면 NOPE).
static proven_size_t up_generic_lit(up_t *u, proven_size_t i) {
    if (!(i + 3 < u->n && u->T[i].kind == LOW_TOK_LPAREN && up_kw(u, i + 1, "lit") && u->mate[i] == i + 3)) return NOPE;
    proven_size_t j = i + 4;
    while (j < u->n && !up_kw(u, j, "do")) {
        if (u->T[j].kind == LOW_TOK_LPAREN) { j = up_mate(u, j) + 1; continue; }
        if (u->T[j].kind != LOW_TOK_IDENT || u->T[j].kw != LOW_KW_NONE) return NOPE;
        j++;
    }
    if (j >= u->n || j == i + 4) return NOPE;
    u->del[i] = 1; u->del[i + 3] = 1;
    up_ty_args(u, i + 2, j);
    u->lp[i + 2]++; u->rp[j - 1]++;                      // `lit (nest (nest u32)) do …`
    proven_size_t m = up_mate(u, j), k = j + 1;
    while (k < m) { k++; k = up_top(u, k); if (!up_dot(u, k)) up_fail(u); k++; }
    u->close[m]++;
    return m + 1;
}
// 값 자리의 한 마디: 리터럴 · 이름(→ `a.`) · 괄호로 싼 호출(→ 괄호를 벗기고 닫는 점).
static proven_size_t up_item(up_t *u, proven_size_t i) {
    const low_token_t *t = up_tk(u, i);
    if (t->kind == LOW_TOK_LPAREN) {
        proven_size_t g = up_generic_lit(u, i);
        if (g != NOPE) return g;
        proven_size_t j = up_mate(u, i);
        if (j == i + 1) up_fail(u);
        u->del[i] = 1; u->del[j] = 1;
        up_call(u, i + 1, j);
        // 서식기는 원자 연산의 `order <낱말>` 을 괄호 밖에 찍는다 — 그 낱말까지가 호출이다(닫는 점을 그 뒤로 옮긴다).
        if (up_id(u, i + 1) && u->T[i + 1].lex.size > 7 && memcmp(u->T[i + 1].lex.ptr, "atomic_", 7) == 0 &&
            up_word(u, j + 1, "order") && up_id(u, j + 2) && u->close[j - 1]) {
            u->close[j - 1]--; u->close[j + 2]++;
            return j + 3;
        }
        return j + 1;
    }
    if (t->kind == LOW_TOK_NUMBER || t->kind == LOW_TOK_STRING || t->kind == LOW_TOK_CHAR || t->kind == LOW_TOK_TEXTLIT) return i + 1;
    if (t->kind != LOW_TOK_IDENT) up_fail(u);
    if (t->kw != LOW_KW_NONE) {
        if (cl_eq(t, "true") || cl_eq(t, "false") || cl_eq(t, "none")) return i + 1;
        up_fail(u);
    }
    if (cl_eq(t, "_")) return i + 1;
    u->dot[i] = 1;
    return i + 1;
}
static proven_size_t up_open_end(up_t *u, proven_size_t i);
// 인자 자리의 한 마디 — 서식기가 괄호 없이 찍는 값(`lit … do … end` · 섬 · `send` …)도 받는다. 그것은 제 끝까지가 한 항이다.
static proven_size_t up_arg(up_t *u, proven_size_t j, proven_size_t e) {
    const low_token_t *t = up_tk(u, j);
    bool open = t->kind == LOW_TOK_IDENT &&
                ((t->kw != LOW_KW_NONE && (cl_eq(t, "lit") || cl_eq(t, "expr") || cl_eq(t, "send") || cl_eq(t, "spawn") || cl_eq(t, "try") || cl_eq(t, "dyn"))) ||
                 (t->kw == LOW_KW_NONE && ((cl_eq(t, "pipe") || cl_eq(t, "bulk")) && j + 1 < e)) ||
                 (t->kw == LOW_KW_NONE && cl_eq(t, "parallel") && j + 2 < e && up_word(u, j + 1, "bulk")));
    if (!open) return up_item(u, j);
    proven_size_t x = up_open_end(u, j);
    if (x > e) x = e;
    up_call(u, j, x);
    return x;
}
static void up_items(up_t *u, proven_size_t j, proven_size_t e) { while (j < e) j = up_arg(u, j, e); }
// 값이 시작하는 자리 i 에서 괄호 없이 적힌 값의 끝(다음 토큰의 번호)을 찾는다.
static proven_size_t up_open_end(up_t *u, proven_size_t i) {
    const low_token_t *t = up_tk(u, i);
    if (t->kind == LOW_TOK_IDENT && t->kw != LOW_KW_NONE && cl_eq(t, "lit")) {
        proven_size_t j = i + 1;
        while (j < u->n && !up_kw(u, j, "do") && !up_dot(u, j) && u->T[j].kind != LOW_TOK_RPAREN && u->T[j].kind != LOW_TOK_EOF) {
            if (u->T[j].kind == LOW_TOK_LPAREN) j = up_mate(u, j);
            j++;
        }
        if (up_kw(u, j, "do")) return up_mate(u, j) + 1;
        return up_dot(u, j) ? j + 1 : j;                 // 나열 — 제 점까지
    }
    proven_size_t j = i;
    while (j < u->n) {
        if (u->T[j].kind == LOW_TOK_LPAREN) { j = up_mate(u, j) + 1; continue; }
        if (up_kw(u, j, "do") &&
            (((up_word(u, i, "pipe") || up_word(u, i, "bulk")) && u->T[i].kw == LOW_KW_NONE) ||
             (up_word(u, i, "parallel") && u->T[i].kw == LOW_KW_NONE && i + 1 < j && up_word(u, i + 1, "bulk")))) {
            j = up_mate(u, j) + 1; break;
        }
        if (up_glued(u, j)) { j++; continue; }
        if (up_kw(u, j, "lit")) {                        // 괄호로 끝난 타입 인자를 가진 구조체 값 — `some lit box (slice u8) do … end`: 그 블록까지 한 항이다
            proven_size_t d = j + 1;
            while (d < u->n && !up_stop(u, d)) d = u->T[d].kind == LOW_TOK_LPAREN ? up_mate(u, d) + 1 : d + 1;
            if (up_kw(u, d, "do")) { j = up_mate(u, d) + 1; continue; }
        }
        if (up_stop(u, j)) break;
        j++;
    }
    return j;
}
// 맨 위의 값(문장 · 절 · 칸의 값). 괄호 없이 적힌 호출도 받는다.
static proven_size_t up_top(up_t *u, proven_size_t i) {
    const low_token_t *t = up_tk(u, i);
    if (t->kind == LOW_TOK_LPAREN) return up_item(u, i);
    proven_size_t e = up_open_end(u, i);
    if (e == i + 1) return up_item(u, i);
    up_call(u, i, e);
    return e;
}
// 호출 하나: 머리 h, 그 범위 [h, e). 끝에 닫는 점을 찍는다(인자가 없으면 값의 점).
static void up_call(up_t *u, proven_size_t h, proven_size_t e) {
    const low_token_t *t = up_tk(u, h);
    if (e <= h) up_fail(u);
    if (e == h + 1) { (void)up_item(u, h); return; }     // `(x)` — 값 하나
    if (t->kind != LOW_TOK_IDENT) {                      // `(1 …)` 같은 것은 호출이 아니다
        if (t->kind == LOW_TOK_LPAREN && up_mate(u, h) == e - 1) { (void)up_item(u, h); return; }
        up_fail(u);
    }
    proven_size_t last = e - 1;
    if (t->kw != LOW_KW_NONE) {
        if (cl_eq(t, "lit")) {
            proven_size_t j = h + 1;
            while (j < e && !up_kw(u, j, "do") && !up_dot(u, j)) { if (u->T[j].kind == LOW_TOK_LPAREN) j = up_mate(u, j); j++; }
            if (j < e && up_kw(u, j, "do")) {
                up_type_span(u, h + 1, j);
                proven_size_t m = up_mate(u, j), k = j + 1;
                while (k < m) {
                    k++;
                    k = up_top(u, k);
                    if (!up_dot(u, k)) up_fail(u);
                    k++;
                }
                u->close[m]++;
                return;
            }
            proven_size_t k = up_tyend(u, h + 1);         // 나열 — 닫힌 어휘의 타입이다
            while (k < e && !up_dot(u, k)) k = up_item(u, k);
            if (!(k < e && up_dot(u, k))) u->close[last]++;   // 괄호가 닫던 나열 — 제 점을 찍는다
            return;
        }
        if (cl_eq(t, "expr")) { up_island(u, h + 1, e); u->close[last]++; return; }
        if (cl_eq(t, "send")) { proven_size_t j = up_item(u, h + 1); up_items(u, j + 1, e); u->close[last]++; return; }
        if (cl_eq(t, "spawn")) {
            if (up_kw(u, h + 1, "actor")) { u->close[last]++; return; }
            if (up_kw(u, h + 1, "send")) { up_call(u, h + 1, e); u->close[last]++; return; }
            up_items(u, h + 2, e); u->close[last]++; return;
        }
        if (cl_eq(t, "try")) { (void)up_item(u, h + 1); u->close[last]++; return; }
        if (cl_eq(t, "dyn")) {                           // ★ RFC-0159 — 서식기가 op 이름 뒤에 점을 붙여 찍었다(`method` 와 같다)
            proven_size_t j = up_item(u, h + 1);
            while (j < e && !up_dot(u, j)) j++;
            if (j >= e) up_fail(u);
            up_items(u, j + 1, e);
            u->close[last]++; return;
        }
        if (cl_eq(t, "true") || cl_eq(t, "false") || cl_eq(t, "none")) up_fail(u);
        up_fail(u);
    }
    bool pbulk = cl_eq(t, "parallel") && h + 1 < e && up_word(u, h + 1, "bulk");
    if (cl_eq(t, "pipe") || cl_eq(t, "bulk") || pbulk) {
        proven_size_t j = up_item(u, pbulk ? h + 2 : h + 1);
        if ((cl_eq(t, "bulk") || pbulk) && up_word(u, j, "min")) j = up_item(u, j + 1);
        if (!up_kw(u, j, "do")) up_fail(u);
        proven_size_t m = up_mate(u, j), k = j + 1;
        while (k < m) {
            const char *sh = up_id(u, k) ? cl_lookup(CL_STAGES, CL_N(CL_STAGES), &u->T[k]) : NULL;
            if (!sh) up_fail(u);
            bool is_collect = up_word(u, k, "collect");
            k++;
            if (is_collect && up_word(u, k, "inplace")) k++;
            else for (; *sh; sh++) { if (*sh == 'V') k = up_item(u, k); else k++; }
            while (!up_dot(u, k) && !up_word(u, k, "with")) k = up_item(u, k);
            if (up_word(u, k, "with")) k = up_top(u, k + 1);
            if (!up_dot(u, k)) up_fail(u);
            k++;
        }
        u->close[m]++;
        return;
    }
    if (cl_eq(t, "call_builtin") || (cl_eq(t, "parallel") && h + 1 < e)) { up_items(u, h + 2, e); u->close[last]++; return; }
    if (cl_eq(t, "alloc_bytes")) {
        proven_size_t j = h + 1;
        if (!up_word(u, j, "capacity")) j = up_item(u, j);
        if (!up_word(u, j, "capacity")) up_fail(u);
        (void)up_item(u, j + 1); u->close[last]++; return;
    }
    if (cl_eq(t, "pop")) {
        proven_size_t j = up_item(u, h + 1);
        if (up_word(u, j, "into")) (void)up_item(u, j + 1);
        u->close[last]++; return;
    }
    if (cl_eq(t, "object")) { (void)up_item(u, h + 2); u->close[last]++; return; }   // ★ RFC-0159
    if (cl_eq(t, "field")) { (void)up_item(u, h + 1); u->close[last]++; return; }
    if (cl_eq(t, "dyn")) {                               // ★ RFC-0159 — 서식기가 op 이름 뒤에 점을 붙여 찍었다
        proven_size_t j = up_item(u, h + 1);
        while (j < e && !up_dot(u, j)) j++;
        if (j >= e) up_fail(u);
        up_items(u, j + 1, e);
        u->close[last]++; return;
    }
    if (cl_eq(t, "method")) {                            // 서식기가 op 이름 뒤에 점을 붙여 찍었다
        proven_size_t j = up_item(u, h + 1);
        while (j < e && !up_dot(u, j)) j++;
        if (j >= e) up_fail(u);
        up_items(u, j + 1, e);
        u->close[last]++; return;
    }
    if (cl_eq(t, "stack_new")) { u->close[last]++; return; }
    if (cl_eq(t, "view")) { if (h + 2 < e) (void)up_item(u, h + 2); u->close[last]++; return; }
    const char *sh = cl_lookup(CL_SHAPES, CL_N(CL_SHAPES), t);
    if (sh && !strchr(sh, 'W')) sh = NULL;
    if (sh) {
        proven_size_t j = h + 1;
        for (; *sh && j < e; sh++) {
            if (*sh == 'V') j = up_item(u, j);
            else if (*sh == 'W') j = (u->T[j].kind == LOW_TOK_LPAREN) ? up_mate(u, j) + 1
                                   : (up_word(u, j, "array") || up_word(u, j, "vec") || up_word(u, j, "matrix")) ? up_tyend(u, j) : j + 1;
            else if (*sh == 'R') { up_items(u, j, e); j = e; }
        }
        u->close[last]++; return;
    }
    proven_size_t j = h + 1;
    while (j < e) {
        if (t->lex.size > 7 && memcmp(t->lex.ptr, "atomic_", 7) == 0 && up_word(u, j, "order")) { j += 2; continue; }
        j = up_arg(u, j, e);
    }
    u->close[last]++;
}

static proven_size_t up_block(up_t *u, proven_size_t i) {
    if (!up_kw(u, i, "do")) up_fail(u);
    proven_size_t e = up_mate(u, i), k = i + 1;
    if (up_word(u, k, "asm") || u->T[k].kind == LOW_TOK_TEXTLIT) return e + 1;
    while (k < e) k = up_stmt(u, k);
    if (k != e) up_fail(u);
    return e + 1;
}
// i = `else`. 실패 절을 읽고, 그것을 품은 문장의 닫는 점을 찍는다.
static proven_size_t up_fail_clause(up_t *u, proven_size_t i) {
    proven_size_t j = i + 1;
    if (up_kw(u, j, "do")) { j = up_block(u, j); u->close[j - 1]++; return j; }
    if (up_word(u, j, "error") && up_kw(u, j + 2, "do")) { j = up_block(u, j + 2); u->close[j - 1]++; return j; }
    if (up_kw(u, j, "break") || up_kw(u, j, "continue")) { j++; if (j < u->n && u->T[j].kind == LOW_TOK_NUMBER) j++; }
    else if (up_kw(u, j, "return")) j = up_dot(u, j + 1) ? j + 1 : up_top(u, j + 1);
    else if (up_word(u, j, "panic")) j = up_top(u, j + 1);
    else up_fail(u);
    if (!up_dot(u, j)) up_fail(u);
    u->close[j]++;
    return j + 1;
}
static proven_size_t up_stmt(up_t *u, proven_size_t i) {
    const low_token_t *t = up_tk(u, i);
    if (t->kind != LOW_TOK_IDENT) up_fail(u);
    bool kw = t->kw != LOW_KW_NONE;
    if (kw && (cl_eq(t, "let") || cl_eq(t, "var"))) {
        proven_size_t j = i + 2;
        if (up_kw(u, j, "use") || up_kw(u, j, "keep")) { u->dot[j + 1] = 1; j += 2; }
        // 값이 `lit` 로 시작하면 타입을 적지 않는다(서식기는 그 값도 괄호로 싸서 찍는다)
        if (!up_kw(u, j, "lit") && !(j < u->n && u->T[j].kind == LOW_TOK_LPAREN && up_kw(u, j + 1, "lit"))) j = up_tyend(u, j);
        if ((up_dot(u, j) || up_kw(u, j, "else")) && u->T[j - 1].kind == LOW_TOK_RPAREN && !(up_kw(u, i + 2, "use") || up_kw(u, i + 2, "keep") ? false : u->mate[j - 1] == i + 2 && up_kw(u, i + 3, "lit"))) {
            // 서식기는 `view <타입>` 으로 끝나는 타입 뒤의 값을 `(view <타입> <값>)` 으로 한데 묶어 찍는다(`view` 가 연산의 이름이기도
            // 하다). 그 괄호를 벗기면 타입과 값이 제자리로 간다.
            proven_size_t m = up_mate(u, j - 1);
            if (!up_word(u, m + 1, "view") || m + 3 >= j - 1) up_fail(u);
            u->del[m] = 1; u->del[j - 1] = 1;
            if (up_item(u, m + 3) != j - 1) up_fail(u);
        } else
        j = up_top(u, j);
        if (up_kw(u, j, "else")) return up_fail_clause(u, j);
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    if (kw && cl_eq(t, "guard")) {
        proven_size_t j = up_top(u, i + 1);
        if (!up_kw(u, j, "else")) up_fail(u);
        return up_fail_clause(u, j);
    }
    if (kw && cl_eq(t, "set")) {
        proven_size_t j = up_item(u, i + 1);
        j = up_top(u, j);
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    if (kw && cl_eq(t, "return")) {
        proven_size_t j = up_dot(u, i + 1) ? i + 1 : up_top(u, i + 1);
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    if (kw && (cl_eq(t, "break") || cl_eq(t, "continue"))) {
        proven_size_t j = (i + 1 < u->n && u->T[i + 1].kind == LOW_TOK_NUMBER) ? i + 2 : i + 1;
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    if (kw && cl_eq(t, "expect")) { proven_size_t j = up_top(u, i + 1); if (!up_dot(u, j)) up_fail(u); return j + 1; }
    if (kw && cl_eq(t, "drop")) {
        if (up_kw(u, i + 2, "use")) { u->dot[i + 1] = 1; u->dot[i + 3] = 1; if (!up_dot(u, i + 4)) up_fail(u); return i + 5; }   // RFC-0150 §6.0.6
        u->dot[i + 1] = 1; if (!up_dot(u, i + 2)) up_fail(u); return i + 3;
    }
    if (kw && cl_eq(t, "if")) {
        proven_size_t j = i;
        for (;;) {
            j = up_top(u, j + 1); j = up_block(u, j);
            if (up_kw(u, j, "else")) {
                if (up_kw(u, j + 1, "if")) { j++; continue; }
                j = up_block(u, j + 1);
            }
            break;
        }
        u->close[j - 1]++;
        return j;
    }
    if (kw && cl_eq(t, "while")) { proven_size_t j = up_block(u, up_top(u, i + 1)); u->close[j - 1]++; return j; }
    if (kw && (cl_eq(t, "for") || cl_eq(t, "repeat") || cl_eq(t, "range") || cl_eq(t, "cycle"))) {
        proven_size_t j = i + 2;
        if (cl_eq(t, "for")) { if (up_word(u, j, "mut")) j++; j = up_item(u, j); }
        else {
            j = up_tyend(u, j); j = up_item(u, j);
            if (cl_eq(t, "range")) { j = up_item(u, j); if (up_kw(u, j, "step")) j = up_item(u, j + 1); }
            if (cl_eq(t, "cycle")) { j = up_item(u, j + 1); j = up_item(u, j + 1); }
        }
        if (up_kw(u, j, "if")) j = up_item(u, j + 1);
        j = up_block(u, j); u->close[j - 1]++;
        return j;
    }
    if (kw && cl_eq(t, "match")) {
        proven_size_t j = up_word(u, i + 1, "comptime") ? up_item(u, i + 2) : up_top(u, i + 1);
        if (!up_kw(u, j, "do")) up_fail(u);
        proven_size_t e = up_mate(u, j), k = j + 1;
        while (k < e) {
            if (up_kw(u, k, "else")) {
                k = up_block(u, k + 1);
                if (up_dot(u, k)) { u->del[k] = 1; k++; }   // 서식기는 블록 안의 `else` 를 폼으로 닫아 찍는다 — 새 표면에는 그 점이 없다
                continue;
            }
            k++;
            while (k < e && !up_kw(u, k, "do")) { if (up_dot(u, k)) up_fail(u); k++; }
            k = up_block(u, k); u->close[k - 1]++;
        }
        j = e + 1;
        if (up_kw(u, j, "else")) j = up_block(u, j + 1);
        u->close[j - 1]++;
        return j;
    }
    if (cl_eq(t, "region") && up_kw(u, i + 3, "do")) { proven_size_t j = up_block(u, i + 3); u->close[j - 1]++; return j; }
    if (cl_eq(t, "borrow") && up_id(u, i + 1) && !up_dot(u, i + 1) && !up_dot(u, i + 2)) {
        proven_size_t j = up_block(u, up_top(u, i + 2)); u->close[j - 1]++; return j;
    }
    if (cl_eq(t, "task_group") && (up_kw(u, i + 1, "do") || up_kw(u, i + 2, "do"))) {
        proven_size_t j = up_block(u, up_kw(u, i + 1, "do") ? i + 1 : i + 2); u->close[j - 1]++; return j;
    }
    if (!kw && cl_eq(t, "parallel") && up_kw(u, i + 1, "do")) {   // ★ RFC-0171
        proven_size_t j = up_block(u, i + 1); u->close[j - 1]++; return j;
    }
    if (kw && (cl_eq(t, "fn") || cl_eq(t, "proc"))) return up_op_decl(u, i);
    if (kw && !cl_eq(t, "send") && !cl_eq(t, "spawn") && !cl_eq(t, "try") && !cl_eq(t, "lit") && !cl_eq(t, "expr") && !cl_eq(t, "dyn")) up_fail(u);
    // 호출 문장 — 문장의 점이 그 호출의 닫는 점이다(따로 찍지 않는다).
    proven_size_t e = up_open_end(u, i);
    if (!kw && ((cl_eq(t, "pipe") || cl_eq(t, "bulk")) || (cl_eq(t, "parallel") && i + 1 < e && up_word(u, i + 1, "bulk"))) && e > i + 1) { up_call(u, i, e); return e; }
    if (!up_dot(u, e)) up_fail(u);
    if (e > i + 1) { up_call(u, i, e); u->close[e - 1]--; }
    return e + 1;
}
static proven_size_t up_clause(up_t *u, proven_size_t i) {
    const low_token_t *t = up_tk(u, i);
    if (t->kind != LOW_TOK_IDENT) up_fail(u);
    if (cl_eq(t, "requires") || cl_eq(t, "ensures")) {
        proven_size_t j = i + 1;
        while (up_id(u, j) && cl_in(&u->T[j], CL_GRADE) && !up_dot(u, j + 1)) j++;
        j = up_top(u, j);
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    if (cl_eq(t, "errors") && !up_dot(u, i + 2)) {
        proven_size_t j = up_top(u, i + 2);
        if (!up_dot(u, j)) up_fail(u);
        return j + 1;
    }
    proven_size_t d = i + 1;
    if (cl_eq(t, "asm")) { while (!up_kw(u, d, "do") && !up_kw(u, d, "end")) { up_tk(u, d); d++; } return d; }
    for (;;) {
        const low_token_t *k = up_tk(u, d);
        if (k->kind == LOW_TOK_LPAREN) { d = up_mate(u, d) + 1; continue; }
        if (k->kind == LOW_TOK_DOT) break;
        if (up_kw(u, d, "do") || up_kw(u, d, "end")) up_fail(u);
        d++;
    }
    if (cl_eq(t, "input")) {
        proven_size_t j = i + 1;
        if (up_word(u, j, "comptime")) j++;
        if (!up_word(u, j + 1, "type")) up_type_span(u, j + 1, d);
    } else if (cl_eq(t, "using")) up_type_span(u, i + 2, d);
    else if (cl_eq(t, "output") && d > i + 1) {
        // output [<이름>] <타입> — 첫 낱말이 글자만으로 끝나는 타입이면 이름이 없다
        proven_size_t a = i + 1;
        jmp_buf saved; memcpy(saved, u->jb, sizeof saved);
        bool whole = false;
        if (setjmp(u->jb) == 0) { proven_size_t q = a; while (up_id(u, q) && cl_in(&u->T[q], CL_QUAL)) q++; whole = up_tyend(u, q) == d; }
        memcpy(u->jb, saved, sizeof saved);
        if (!whole) {
            const low_token_t *h = &u->T[a];
            bool tyhead = h->kind == LOW_TOK_IDENT && (up_builtin_ty(u, a) || cl_in(h, CL_QUAL));
            if (tyhead) up_type_span(u, a, d);
            else {                                       // 이름이 있는가 — 둘째부터가 글자만으로 끝나는 타입이면 그렇다
                volatile bool named = false;
                memcpy(saved, u->jb, sizeof saved);
                if (setjmp(u->jb) == 0) { proven_size_t q = a + 1; while (up_id(u, q) && cl_in(&u->T[q], CL_QUAL)) q++; named = d > a + 1 && up_tyend(u, q) == d; }
                memcpy(u->jb, saved, sizeof saved);
                if (named && !up_generic(u, a)) { /* 이름 + 타입 하나 — 싸지 않는다 */ }
                else up_type_span(u, a, d);
            }
        }
    }
    return d + 1;
}
static void up_fields(up_t *u, proven_size_t k, proven_size_t e) {
    while (k < e) {
        proven_size_t d = k;
        while (d < e && !up_dot(u, d)) d++;
        if (up_word(u, k, "input") && d > k + 2) { k = up_clause(u, k); continue; }   // 제네릭 구조체의 매개변수 — 절이지 칸이 아니다(전에는 `input (comptime t type) .` 를 냈다)
        if (up_id(u, k) && !cl_eq(&u->T[k], "comptime") && !cl_eq(&u->T[k], "layout") && !cl_eq(&u->T[k], "align") && !cl_eq(&u->T[k], "mmio") && d > k + 1)
            up_type_span(u, k + 1, d);
        k = d + 1;
    }
}
static proven_size_t up_op_decl(up_t *u, proven_size_t i) {
    proven_size_t j = i + 2;
    if (up_kw(u, j, "do") && u->ext && up_id(u, j + 1) && cl_in(&u->T[j + 1], CL_CLAUSE)) {
        proven_size_t e = up_mate(u, j), k = j + 1;
        while (k < e) k = up_clause(u, k);
        u->close[e]++;
        return e + 1;
    }
    while (!up_kw(u, j, "do")) j = up_clause(u, j);
    j = up_block(u, j); u->close[j - 1]++;
    return j;
}
static proven_size_t up_topform(up_t *u, proven_size_t i) {
    u->ext = false;
    proven_size_t j = i;
    for (;;) {
        if (up_kw(u, j, "export") || up_kw(u, j, "unsafe")) j++;
        else if (up_kw(u, j, "extern")) { u->ext = true; j++; }
        else if (up_word(u, j, "target") && up_id(u, j + 1) && (up_kw(u, j + 2, "fn") || up_kw(u, j + 2, "proc") || up_kw(u, j + 2, "extern") || up_kw(u, j + 2, "unsafe") || up_kw(u, j + 2, "export"))) j += 2;
        else break;
    }
    const low_token_t *t = up_tk(u, j);
    if (t->kind != LOW_TOK_IDENT) up_fail(u);
    bool kw = t->kw != LOW_KW_NONE;
    if (cl_eq(t, "module") || cl_eq(t, "use") || cl_eq(t, "package") || cl_eq(t, "build")) { while (!up_dot(u, j)) { up_tk(u, j); j++; } return j + 1; }
    if (kw && (cl_eq(t, "type") || cl_eq(t, "newtype"))) {
        proven_size_t d = j + 2;
        while (!up_dot(u, d)) { up_tk(u, d); if (u->T[d].kind == LOW_TOK_LPAREN) d = up_mate(u, d); d++; }
        up_type_span(u, j + 2, d);
        return d + 1;
    }
    if (kw && (cl_eq(t, "struct") || cl_eq(t, "enum"))) {
        if (!up_kw(u, j + 2, "do")) up_fail(u);
        proven_size_t e = up_mate(u, j + 2);
        if (cl_eq(t, "struct")) up_fields(u, j + 3, e);
        u->close[e]++;
        return e + 1;
    }
    if (kw && (cl_eq(t, "fn") || cl_eq(t, "proc"))) return up_op_decl(u, j);
    if (kw && (cl_eq(t, "trait") || cl_eq(t, "contract")) && up_kw(u, j + 2, "do")) {
        proven_size_t e = up_mate(u, j + 2), k = j + 3;
        while (k < e) {
            if (up_id(u, k) && cl_in(&u->T[k], CL_CLAUSE)) k = up_clause(u, k);
            else if (cl_eq(t, "trait") && up_id(u, k)) k++;
            else up_fail(u);
        }
        u->close[e]++;
        return e + 1;
    }
    if (kw && cl_eq(t, "actor") && up_kw(u, j + 2, "do")) {
        proven_size_t e = up_mate(u, j + 2), k = j + 3;
        while (k < e) {
            if (up_kw(u, k, "state") && up_kw(u, k + 1, "do")) { proven_size_t m = up_mate(u, k + 1); up_fields(u, k + 2, m); u->close[m]++; k = m + 1; }
            else if (up_kw(u, k, "fn") || up_kw(u, k, "proc")) k = up_op_decl(u, k);
            else if (up_kw(u, k, "export") || up_kw(u, k, "unsafe")) k++;
            else k = up_clause(u, k);
        }
        u->close[e]++;
        return e + 1;
    }
    if (kw && cl_eq(t, "test")) {
        proven_size_t k = j + 2;
        if (up_word(u, k, "schedule")) { while (!up_dot(u, k)) { up_tk(u, k); k++; } k++; }
        k = up_block(u, k); u->close[k - 1]++;
        return k;
    }
    if (kw && (cl_eq(t, "let") || cl_eq(t, "var"))) return up_stmt(u, j);
    up_fail(u);
}

// 서식기가 찍은 글(text, n 바이트)을 새 표면으로 올려 `out` 에 쓴다. 올리지 못하면 false — 그때는 아무것도 쓰지 않는다.
bool low_closer_raise_text(proven_allocator_t heap, const char *text, proven_size_t n, low_out_t *out) {
    low_lex_result_t lx = low_lex(heap, (proven_u8str_view_t){ .ptr = (const proven_byte_t *)text, .size = n });
    up_t u = { .T = (low_token_t *)lx.tokens.data, .n = lx.tokens.len };
    bool ok = false;
    proven_size_t *ls = NULL, *st = NULL, nl = 0;
    // ★ W-20261112-0207 — 이 패스의 작업 배열 아홉은 한 아레나에서(끝에서 한 번에 돌려준다)
    low_scratch_t su_;
    proven_size_t ngen = 0;
    for (proven_size_t i = 0; i + 3 < u.n; i++) ngen += up_gendecl(&u, i);
    u.gen.cap = cl_names_cap(ngen);
    (void)low_scratch_open(&su_, 2 * low_scratch_need(u.n + 1, 1) + 3 * low_scratch_need(u.n + 1, sizeof(unsigned short)) +
                                 2 * low_scratch_need(u.n + 1, sizeof(proven_size_t)) + low_scratch_need(n + 2, sizeof(proven_size_t)) +
                                 low_scratch_need(u.gen.cap, sizeof(proven_size_t)));
    u.del = (unsigned char *)low_scratch_zalloc(&su_, u.n + 1, 1); u.dot = (unsigned char *)low_scratch_zalloc(&su_, u.n + 1, 1);
    u.close = (unsigned short *)low_scratch_zalloc(&su_, u.n + 1, sizeof *u.close);
    u.lp = (unsigned short *)low_scratch_zalloc(&su_, u.n + 1, sizeof *u.lp); u.rp = (unsigned short *)low_scratch_zalloc(&su_, u.n + 1, sizeof *u.rp);
    u.mate = (proven_size_t *)low_scratch_zalloc(&su_, u.n + 1, sizeof *u.mate);
    st = (proven_size_t *)low_scratch_zalloc(&su_, u.n + 1, sizeof *st);
    ls = (proven_size_t *)low_scratch_zalloc(&su_, n + 2, sizeof *ls);
    u.gen.slot = (proven_size_t *)low_scratch_zalloc(&su_, u.gen.cap, sizeof *u.gen.slot);
    if (lx.ok && u.n && u.del && u.dot && u.close && u.lp && u.rp && u.mate && st && ls && u.gen.slot) {
        for (proven_size_t i = 0; i + 3 < u.n; i++)
            if (up_gendecl(&u, i)) cl_names_add(&u.gen, u.T, i + 1);
        proven_size_t np = 0, nd = 0;
        for (proven_size_t i = 0; i < u.n; i++) u.mate[i] = NOPE;
        for (proven_size_t i = 0; i < u.n; i++) {
            const low_token_t *t = &u.T[i];
            if (t->kind == LOW_TOK_LPAREN) st[np++] = i;
            else if (t->kind == LOW_TOK_RPAREN) { if (np) { proven_size_t j = st[--np]; u.mate[j] = i; u.mate[i] = j; } }
            else if (up_kw(&u, i, "do")) st[u.n - 1 - nd++] = i;
            else if (up_kw(&u, i, "end")) { if (nd) { proven_size_t j = st[u.n - nd--]; u.mate[j] = i; } }
        }
        if (setjmp(u.jb) == 0) {
            proven_size_t i = 0;
            while (i < u.n && u.T[i].kind != LOW_TOK_EOF) i = up_topform(&u, i);
            ok = true;
        } else if (u.cur < u.n) {
            low_fpf(low_stderr(), "lowentc: --fmt: the printed form could not be raised near its line {}, `{}`\n", PROVEN_ARG((unsigned)((unsigned)u.T[u.cur].line)),
                    low_sv((const char *)u.T[u.cur].lex.ptr, (int)(u.T[u.cur].lex.size > 30 ? 30 : u.T[u.cur].lex.size)));
        }
    }
    if (ok) {
        ls[nl++] = 0;
        for (proven_size_t q = 0; q < n; q++) if (text[q] == '\n') ls[nl++] = q + 1;
        proven_size_t at = 0;
        for (proven_size_t i = 0; i < u.n && u.T[i].kind != LOW_TOK_EOF; i++) {
            const low_token_t *t = &u.T[i];
            proven_size_t off = ls[t->line - 1] + t->col - 1;
            // 이 토큰의 끝 = 다음 토큰의 처음에서 빈칸을 거슬러 올라간 자리
            proven_size_t nxt = (i + 1 < u.n && u.T[i + 1].kind != LOW_TOK_EOF) ? ls[u.T[i + 1].line - 1] + u.T[i + 1].col - 1 : n;
            proven_size_t end = nxt;
            while (end > off && (text[end - 1] == ' ' || text[end - 1] == '\n' || text[end - 1] == '\t' || text[end - 1] == '\r')) end--;
            if (t->kind == LOW_TOK_IDENT || t->kind == LOW_TOK_NUMBER) { proven_size_t e2 = off + (t->kw == LOW_KW_NONE && cl_eq(t, "using") ? 3 : t->lex.size);   /* 머리의 `use` — 안쪽 낱말은 `using` 이다(RFC-0147) */ if (e2 < end) end = e2; }
            if (t->kind == LOW_TOK_LPAREN || t->kind == LOW_TOK_RPAREN || t->kind == LOW_TOK_DOT) end = off + 1;
            low_write(out, text + at, off - at);
            for (unsigned q = 0; q < u.lp[i]; q++) low_putc(out, '(');
            if (!u.del[i]) low_write(out, text + off, end - off);
            for (unsigned q = 0; q < u.rp[i]; q++) low_putc(out, ')');
            if (u.dot[i]) low_putc(out, '.');
            if (t->kind == LOW_TOK_TEXTLIT && u.close[i]) {      // 닫는 꼬리표의 줄에는 아무것도 못 온다 — 다음 토큰 앞에 찍는다
                low_write(out, text + end, nxt - end); end = nxt;
                for (unsigned q = 0; q < u.close[i]; q++) low_puts(out, ". ");
            } else
            for (unsigned q = 0; q < u.close[i]; q++) low_puts(out, " .");
            at = end;
        }
        low_write(out, text + at, n - at);
    }
    low_scratch_close(&su_);
    proven_array_destroy(&lx.diags); proven_array_destroy(&lx.tokens);
    return ok;
}
