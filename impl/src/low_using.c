/* low_using.c — **객체마다 얼로케이터를 고른다**: `using` 절의 해석 (RFC-0112 D8 · WO-0214).
 *
 * ★★★★ 소유자 요청(2026-09-13): *"객체를 선언할 때, 기본 얼로케이터와 사용자 얼로케이터를 원하는
 *   대로 선택할 수 있는 문법과 구조가 있어야 하지 않을까. 따로 지정하지 않으면 상황에 맞춰 cap 또는
 *   effect로 제공되는 기본 얼로케이터를 디폴트로 쓰고."* · *"얼로케이터가 전역이면 안되고 매개변수로
 *   넘어가는게 안전한 구조가 아닐까요."*
 *
 * 두 쪽이 있다.
 *   · **받는 쪽** — op 머리의 `using <이름> <타입> .` 절. 그 op 이 깎아 쓰는 얼로케이터다. arity 에 **들지
 *     않는다**(부르는 쪽은 그 인자를 위치로 적지 않는다 — 한 개념 한 철자). `<타입>` 이 comptime 타입
 *     매개변수면 그 매개변수도 부르는 쪽이 적지 않는다(얼로케이터의 타입에서 온다).
 *   · **부르는 쪽** — 바인딩의 `using <출처>`(`let v using hb be T vecgen.open u32 16 .`), 아니면 기본값.
 *
 * 기본값 격자 — 위에서 처음 맞는 것(D8(4)):
 *   1. 바인딩의 `using <출처>`
 *   2. 이 op 의 `using` 절 이름(타입이 맞으면)
 *   3. 이 op 의 입력·바인딩 가운데 타입이 맞는 **유일한** 것
 *   4. 없으면 `E-ALLOC-NOSOURCE`, 둘 이상이면 `E-ALLOC-AMBIGUOUS`
 *   ★ 필드는 세지 않는다. **op 경계를 넘지 않는다** — 그것이 Odin/Jai 의 전역 컨텍스트와의 경계다.
 *
 * ★★ 왜 여기(나무 **뒤**, 단형화 **앞**)인가: 부르는 자리에 (타입 인자, 값 인자)를 **끼워 넣고**, 받는 쪽의
 *   `using` 절을 첫 실행 입력으로 **바꿔 적으면**, 그 뒤의 단형화·검사·하강은 오늘과 **같은 나무**를 본다.
 *   검사기에서 다시 쓰면 늦다 — 단형화가 먼저 돌아 인자 모자란 호출을 인스턴스로 찍어 버린다(검토단 F1).
 *   생략된 인자를 arity 정규화가 셀 수 없기 때문에 `using` 은 입력이 아니라 **절**이다(RFC-0112 §6 D8(2)).
 *
 * ★ 내장 `alloc_bytes capacity n`(뿌리 피연산자 생략)은 **열린 영역 블록 안에서만** 여기서 채운다(D8(7)):
 *   가장 안쪽 영역. 권한은 이름으로 적는다 — 뿌리 피연산자는 얼로케이터가 아니라 **권한**이다.
 */
#include "low_cst_priv.h"
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "low_cst.h"
#include "low_ir.h"
#include "low_arity.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define US_MAXSCOPE 256

/* 패스 로컬 작업 메모리 — 호출자가 heap 을 넘겨도 패스 끝에 한꺼번에 돌려준다(LSan 누수 0). */
typedef struct us_sblk { struct us_sblk *next; } us_sblk_t;
typedef struct { proven_allocator_t real; us_sblk_t *head; } us_scr_t;
static proven_result_mem_mut_t us_scr_alloc(void *ctx, proven_size_t size, proven_size_t align) {
    us_scr_t *s = (us_scr_t *)ctx;
    (void)align;
    proven_size_t hdr = (sizeof(us_sblk_t) + alignof(max_align_t) - 1) & ~(alignof(max_align_t) - 1);
    proven_result_mem_mut_t r = s->real.alloc_fn(s->real.ctx, hdr + (size ? size : 1), alignof(max_align_t));
    if (r.err != PROVEN_OK) return r;
    us_sblk_t *b = (us_sblk_t *)(void *)r.value.ptr;
    b->next = s->head;
    s->head = b;
    r.value.ptr = (proven_byte_t *)r.value.ptr + hdr;
    r.value.size = size;
    return r;
}
static proven_allocator_t us_scr_open(us_scr_t *s, proven_allocator_t real) {
    s->real = real;
    s->head = NULL;
    return (proven_allocator_t){ .ctx = s, .alloc_fn = us_scr_alloc, .realloc_fn = NULL, .free_fn = NULL };
}
static void us_scr_close(us_scr_t *s) {
    us_sblk_t *b = s->head;
    while (b) {
        us_sblk_t *nx = b->next;
        if (s->real.free_fn) s->real.free_fn(s->real.ctx, b);
        b = nx;
    }
    s->head = NULL;
}

typedef struct {
    const low_cst_t    *form;       // 받는 op (원래 머리)
    proven_u8str_view_t name;       // op 이름(bare)
    proven_u8str_view_t mod;        // 선언 모듈
    proven_u8str_view_t uname;      // using 이름
    proven_u8str_view_t utype;      // using 타입 낱말
    proven_u8str_view_t trait;      // `requires <trait> <utype>` 의 trait (utype 이 매개변수일 때)
    int                 tpos;       // utype 이 **접히는 comptime 매개변수**면 그 차례, 아니면 -1
    proven_size_t       nt;         // 접히는 comptime 매개변수 수(utype 포함)
} us_callee_t;

typedef struct { proven_u8str_view_t name, type; bool is_using; } us_bind_t;

typedef struct {
    low_parser_t p;
    us_callee_t *cal; proven_size_t ncal;
    // 지금 걷는 op 의 자리
    const low_cst_t *op;
    proven_u8str_view_t curmod;
    us_bind_t bind[US_MAXSCOPE]; proven_size_t nbind;
    proven_u8str_view_t rgn[16]; proven_size_t nrgn;
} us_ctx_t;

static bool us_eq(proven_u8str_view_t a, const char *s) { return low_view_eq_cstr(a, s); }
static bool us_atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }
static proven_u8str_view_t us_bare(proven_u8str_view_t v) { return low_view_after_last(v, '.'); }
static proven_u8str_view_t us_qual(proven_u8str_view_t v) {
    proven_size_t i = low_view_last(v, '.');
    return i == PROVEN_INDEX_NOT_FOUND ? (proven_u8str_view_t){ 0 } : (proven_u8str_view_t){ .ptr = v.ptr, .size = i };
}
static low_cst_t *us_atom_like(us_ctx_t *c, const low_cst_t *model, proven_u8str_view_t lex) {
    low_token_t t = model->tok;
    t.kind = LOW_TOK_IDENT; t.kw = LOW_KW_NONE; t.lex = lex; t.aux = (proven_u8str_view_t){ 0 };
    return low_node(&c->p, LOW_CST_ATOM, t);
}
// ★★★ **고정 길이 입력 `array <타입> <개수>`** (정본 §6.2.6 (1) · 2026-09-14 · 차례는 RFC-0132 C12 로 2026-09-27 뒤집음 —
//   SIMD `vec <타입> <레인>` 과 같은 차례).
//   처리기는 `array` 를 `slice` 의 다른 이름으로 다뤘다 — 바로 뒤 낱말을 원소 타입으로 읽고 **길이는 버렸다.**
//   그래서 정본 모양 `array 4 u64` 는 원소를 모르는 **바이트 슬라이스**가 됐고(`4` 가 원소 자리), 틀린 차례
//   `array u64 4` 는 길이 검사 없는 `slice u64` 였다. 둘 다 조용히 통과했다.
//   ⇒ 입력 자리의 `array T N` 을 **`slice T` + 진입 계약 `requires eq (len <이름>) N .`** 으로 바꿔 적는다.
//     «길이는 타입의 일부» 가 진입 검사로 선다(계약이므로 부르는 쪽이 상수를 주면 번역 시점에도 걸린다).
//   그 밖의 자리(출력·지역·칸·틀린 차례)는 바꾸지 않고 두어 검사기가 `E-TYPE-ARRAY` 로 거절한다.
static bool us_is_int_lit(const low_cst_t *n) {
    if (!n || n->kind != LOW_CST_ATOM || n->tok.kind != LOW_TOK_NUMBER || !n->tok.lex.size) return false;
    for (proven_size_t i = 0; i < n->tok.lex.size; i++)
        if (n->tok.lex.ptr[i] < '0' || n->tok.lex.ptr[i] > '9') return false;
    return true;
}
// ★ RFC-0155 §8-3 — 원소가 배열인 배열 `array 3 array 4 u8`(안쪽 꼴 `array (array u8 4) 3`)의 원소: 괄호 한 겹 안의 `array <타입> <수>`.
//   그런 입력은 줄의 나열과 같은 `slice (array u8 4)` 에 줄 수의 진입 계약이 붙는다.
//   ★ RFC-0155 §8-6 (2026-10-30) — 원소가 다시 줄이어도 된다(세 겹 이상 — `array (array (array u8 4) 3) 2` 의 원소).
static bool us_row_group(const low_cst_t *g) {
    if (!g || g->kind != LOW_CST_GROUP || g->nkids != 1) return false;
    const low_cst_t *f = g->kids[0];
    return f && f->kind == LOW_CST_FORM && f->nkids == 3 && us_atom(f->kids[0]) && us_eq(f->kids[0]->tok.lex, "array") &&
           (us_atom(f->kids[1]) || us_row_group(f->kids[1])) && us_is_int_lit(f->kids[2]);
}
static void us_arrays_one(us_ctx_t *c, low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !us_atom(f->kids[0]) ||
        (f->kids[0]->tok.kw != LOW_KW_FN && f->kids[0]->tok.kw != LOW_KW_PROC)) return;
    low_op_header_t h = low_op_header(f);
    enum { UA_MAX = LOW_HDR_MAXP };
    proven_size_t at[UA_MAX]; proven_u8str_view_t nm[UA_MAX]; proven_size_t na = 0;
    for (proven_size_t q = 0; q < h.np && na < UA_MAX; q++) {
        // 머리 읽기(`low_op_header`)는 괄호 마디에서 절을 끊는다 — 원소가 괄호로 싼 배열이면 그 마디와 개수는 범위 밖에 있다.
        proven_size_t te = h.p[q].te;
        if (te >= 1 && te + 1 < f->nkids && us_atom(f->kids[te - 1]) && us_eq(f->kids[te - 1]->tok.lex, "array") && us_row_group(f->kids[te])) te += 2;
        for (proven_size_t z = h.p[q].ts; z + 2 < te && z + 2 < f->nkids; z++)
            if (us_atom(f->kids[z]) && us_eq(f->kids[z]->tok.lex, "array") &&
                ((us_atom(f->kids[z + 1]) && !us_is_int_lit(f->kids[z + 1])) || us_row_group(f->kids[z + 1])) && us_is_int_lit(f->kids[z + 2])) {
                at[na] = z; nm[na] = h.p[q].name; na++;
                break;
            }
    }
    if (!na) return;
    // 넣을 자리 — 계약의 차례(정본 §6.4.1): `ensures`·`errors`·`tests`·`schedule` 앞, 없으면 몸 앞
    proven_size_t end = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->nkids - 1 : f->nkids;
    proven_size_t ins = end;
    for (proven_size_t i = 2; i < end; i++)
        if (us_atom(f->kids[i]) && (us_eq(f->kids[i]->tok.lex, "ensures") || us_eq(f->kids[i]->tok.lex, "errors") ||
                                    us_eq(f->kids[i]->tok.lex, "tests") || us_eq(f->kids[i]->tok.lex, "schedule"))) { ins = i; break; }
    proven_size_t n = f->nkids - na + 4 * na;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * n, alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    proven_size_t m = 0;
    for (proven_size_t i = 0; i <= f->nkids; i++) {
        if (i == ins)
            for (proven_size_t a = 0; a < na; a++) {
                const low_cst_t *model = f->kids[at[a]];
                low_cst_t *lenf = low_node(&c->p, LOW_CST_FORM, model->tok);
                low_cst_t *lk[2] = { us_atom_like(c, model, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"len", .size = 3 }),
                                     us_atom_like(c, model, nm[a]) };
                lenf->closer = LOW_TOK_EOF;
                (void)low_refit(&c->p, lenf, lk, 2);
                low_cst_t *grp = low_node(&c->p, LOW_CST_GROUP, model->tok);
                (void)low_refit(&c->p, grp, &lenf, 1);
                nk[m++] = us_atom_like(c, model, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"requires", .size = 8 });
                nk[m++] = us_atom_like(c, model, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"eq", .size = 2 });
                nk[m++] = grp;
                nk[m++] = f->kids[at[a] + 2];          // 개수 리터럴을 계약으로 옮긴다(RFC-0132 C12: `array <타입> <개수>`)
            }
        if (i == f->nkids) break;
        bool drop = false, swap = false;
        for (proven_size_t a = 0; a < na; a++) { if (i == at[a] + 2) drop = true; if (i == at[a]) swap = true; }
        if (drop) continue;
        nk[m++] = swap ? us_atom_like(c, f->kids[i], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"slice", .size = 5 })
                       : f->kids[i];
    }
    (void)low_refit(&c->p, f, nk, m);
}

static bool us_is_op(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) &&
           (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC);
}

// ── ① 받는 쪽을 모은다 ────────────────────────────────────────────────────────
static void us_collect_one(us_ctx_t *c, const low_cst_t *f, proven_u8str_view_t mod) {
    if (!us_is_op(f)) return;
    proven_size_t at = f->nkids;
    for (proven_size_t i = 2; i + 2 < f->nkids; i++)
        if (us_atom(f->kids[i]) && us_eq(f->kids[i]->tok.lex, "using")) {
            if (at != f->nkids) {
                low_pdiag(&c->p, "E-USING-DUP",
                          "an op draws from at most ONE allocator — this header has two `use` clauses. Take the "
                          "second one as an ordinary input (RFC-0112 D8)", f->kids[i]->tok.line, f->kids[i]->tok.col);
                return;
            }
            at = i;
        }
    if (at == f->nkids) return;
    if (!us_atom(f->kids[at + 1]) || !us_atom(f->kids[at + 2]) || low_is_clause_word(f->kids[at + 2]->tok.lex)) {
        low_pdiag(&c->p, "E-USING-FORM",
                  "a `use` clause names the allocator and its type: `use <name> <type> .` (RFC-0112 D8)",
                  f->kids[at]->tok.line, f->kids[at]->tok.col);
        return;
    }
    // ★ WO-0218 — `using` 의 자리(차례 4)는 **여기서** 본다. 검사기가 보는 머리는 이 패스가 `using` 을 `input` 으로
    //   바꿔 적은 뒤라서, `using` 을 comptime 입력 앞에 적어도 검사기는 못 본다(실측: vm_using.low 가 그랬고 초록이었다).
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (i == at || !us_atom(f->kids[i]) || !low_is_clause_word(f->kids[i]->tok.lex)) continue;
        proven_size_t e = i + 1;
        while (e < f->nkids && us_atom(f->kids[e]) && !low_is_clause_word(f->kids[e]->tok.lex)) e++;
        int r = us_eq(f->kids[i]->tok.lex, "input") ? low_input_rank(f, i, e) : low_clause_rank(f->kids[i]->tok.lex);
        if (r < 0) continue;
        if (i < at && r > 4) {
            low_pdiag(&c->p, "E-CLAUSE-ORDER",
                      "`use` comes after a clause that belongs behind it. `use` stands after the `comptime` and "
                      "capability/region inputs and before the data inputs, `output` and everything after them (WO-0217)",
                      f->kids[at]->tok.line, f->kids[at]->tok.col);
            break;
        }
        if (i > at && r < 4) {
            low_pdiag(&c->p, "E-CLAUSE-ORDER",
                      "`use` comes before a clause that belongs in front of it — a `comptime` input, a capability/region "
                      "input, `satisfies`/`lowdoc` or `vector`/`priority`. `use` stands after those and before the data inputs (WO-0217)",
                      f->kids[at]->tok.line, f->kids[at]->tok.col);
            break;
        }
    }
    us_callee_t *u = &c->cal[c->ncal++];
    *u = (us_callee_t){ .form = f, .name = us_bare(f->kids[1]->tok.lex), .mod = mod,
                        .uname = f->kids[at + 1]->tok.lex, .utype = f->kids[at + 2]->tok.lex, .tpos = -1 };
    low_op_header_t h = low_op_header(f);     // ★ 여기서는 using 이 **없는 척하지 않은** 머리 — np 에 타입 매개변수가 든다
    proven_size_t k = 0;
    for (proven_size_t q = 0; q < h.np; q++) {
        if (!h.p[q].is_comptime) continue;
        if (h.p[q].core < f->nkids && us_atom(f->kids[h.p[q].core]) && us_eq(f->kids[h.p[q].core]->tok.lex, "type")) {
            if (proven_u8str_view_eq(h.p[q].name, u->utype)) u->tpos = (int)k;
            k++;
        }
    }
    u->nt = k;
    // `requires <trait> <utype> .` — 매개변수의 경계
    for (proven_size_t i = 2; i + 2 < f->nkids; i++)
        if (us_atom(f->kids[i]) && us_eq(f->kids[i]->tok.lex, "requires") && us_atom(f->kids[i + 1]) &&
            us_atom(f->kids[i + 2]) && proven_u8str_view_eq(f->kids[i + 2]->tok.lex, u->utype))
            u->trait = us_bare(f->kids[i + 1]->tok.lex);
}

// ── ② 받는 쪽 머리를 바꿔 적는다: `using n T .` → 마지막 comptime 입력 뒤의 `input n T .` ──
static void us_rewrite_header(us_ctx_t *c, const us_callee_t *u) {
    low_cst_t *f = (low_cst_t *)u->form;
    proven_size_t at = f->nkids;
    for (proven_size_t i = 2; i + 2 < f->nkids; i++)
        if (us_atom(f->kids[i]) && us_eq(f->kids[i]->tok.lex, "using")) { at = i; break; }
    if (at == f->nkids) return;
    // ★ WO-0217 — 넣는 자리: 마지막 comptime·권한·영역 입력 절의 끝(없으면 이름 바로 뒤). 곧 데이터 입력의 앞이다 —
    //   `using` 이 선 자리(차례 4)와 같다. comptime 뒤에만 넣으면 권한 입력보다 앞에 서서 차례를 어긴다.
    //   ★ 2026-09-15 — `satisfies`·`lowdoc`·`vector` 도 그 앞에 서므로(차례 0~1) 그 끝까지 본다.
    proven_size_t ins = 2;
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (i == at || !us_atom(f->kids[i]) || !low_is_clause_word(f->kids[i]->tok.lex)) continue;
        proven_size_t e = i + 1;
        while (e < f->nkids && us_atom(f->kids[e]) && !low_is_clause_word(f->kids[e]->tok.lex)) e++;
        int r = us_eq(f->kids[i]->tok.lex, "input") ? low_input_rank(f, i, e) : low_clause_rank(f->kids[i]->tok.lex);
        if (r >= 0 && r <= 3 && e > ins) ins = e;
    }
    proven_size_t n = f->nkids;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + 1), alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    proven_size_t m = 0;
    low_cst_t *kw = us_atom_like(c, f->kids[at], proven_u8str_view_from_cstr("input"));
    kw->synth = true;   // ★ RFC-0182 — `--emit-ledger` / `--review` 가 원래 `use` 절이었음을 안다
    for (proven_size_t i = 0; i < n; i++) {
        if (i == ins) { nk[m++] = kw; nk[m++] = f->kids[at + 1]; nk[m++] = f->kids[at + 2]; }
        if (i >= at && i <= at + 2) continue;
        nk[m++] = f->kids[i];
    }
    if (ins >= n) { nk[m++] = kw; nk[m++] = f->kids[at + 1]; nk[m++] = f->kids[at + 2]; }
    (void)low_refit(&c->p, f, nk, m);
}

// ── ③ 부르는 쪽 ────────────────────────────────────────────────────────────────
static const us_callee_t *us_find_callee(us_ctx_t *c, proven_u8str_view_t head) {
    proven_u8str_view_t b = us_bare(head), q = us_qual(head);
    for (proven_size_t i = 0; i < c->ncal; i++) {
        if (!proven_u8str_view_eq(c->cal[i].name, b)) continue;
        if (q.size ? proven_u8str_view_eq(c->cal[i].mod, q) : proven_u8str_view_eq(c->cal[i].mod, c->curmod))
            return &c->cal[i];
    }
    return NULL;
}
// 그 타입이 trait 을 갖춘 actor 인가 · 또는 이 op 의 같은 경계를 가진 comptime 매개변수인가
static bool us_type_satisfies(us_ctx_t *c, proven_u8str_view_t ty, proven_u8str_view_t trait) {
    const low_parse_result_t *pr = c->p.out;
    proven_u8str_view_t b = us_bare(ty);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0]) ||
            (f->kids[0]->tok.kw != LOW_KW_ACTOR && f->kids[0]->tok.kw != LOW_KW_STRUCT) ||
            !us_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, b)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *s = blk->kids[j];
            if (s->kind == LOW_CST_FORM && s->nkids >= 2 && us_atom(s->kids[0]) && us_eq(s->kids[0]->tok.lex, "satisfies"))
                for (proven_size_t z = 1; z < s->nkids; z++)
                    if (us_atom(s->kids[z]) && proven_u8str_view_eq(us_bare(s->kids[z]->tok.lex), trait)) return true;
        }
    }
    // 이 op 의 comptime 타입 매개변수이고 같은 trait 경계를 가졌는가
    const low_cst_t *op = c->op;
    for (proven_size_t i = 2; i + 2 < op->nkids; i++)
        if (us_atom(op->kids[i]) && us_eq(op->kids[i]->tok.lex, "requires") && us_atom(op->kids[i + 1]) &&
            us_atom(op->kids[i + 2]) && proven_u8str_view_eq(op->kids[i + 2]->tok.lex, ty) &&
            proven_u8str_view_eq(us_bare(op->kids[i + 1]->tok.lex), trait)) return true;
    return false;
}
static bool us_type_fits(us_ctx_t *c, const us_callee_t *u, proven_u8str_view_t ty) {
    if (!ty.size) return false;
    if (u->tpos < 0) return proven_u8str_view_eq(us_bare(ty), us_bare(u->utype));
    return u->trait.size && us_type_satisfies(c, ty, u->trait);
}
// 바인딩 폼의 타입 첫 낱말(한정자 건너뜀)
static bool us_is_type_param(us_ctx_t *c, proven_u8str_view_t ty) {
    if (!c->op) return false;
    low_op_header_t h = low_op_header(c->op);
    for (proven_size_t q = 0; q < h.np; q++) if (h.p[q].is_comptime && proven_u8str_view_eq(h.p[q].name, ty)) return true;
    return false;
}
static bool us_has_word(const low_cst_t *n, const char *w) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) return us_eq(n->tok.lex, w);
    if (n->kind != LOW_CST_GROUP && n->kind != LOW_CST_FORM) return false;
    for (proven_size_t i = 0; i < n->nkids; i++) if (us_has_word(n->kids[i], w)) return true;
    return false;
}
static proven_u8str_view_t us_type_word(const low_cst_t *f, proven_size_t from) {
    for (proven_size_t q = from; q < f->nkids && us_atom(f->kids[q]); q++) {
        proven_u8str_view_t w = f->kids[q]->tok.lex;
        if (us_eq(w, "mut") || us_eq(w, "owned") || us_eq(w, "comptime")) continue;
        if (f->kids[q]->tok.kw == LOW_KW_BE || us_eq(w, "using")) break;
        return w;
    }
    return (proven_u8str_view_t){ 0 };
}
static void us_push_bind(us_ctx_t *c, proven_u8str_view_t name, proven_u8str_view_t type, bool is_using) {
    if (c->nbind < US_MAXSCOPE) c->bind[c->nbind++] = (us_bind_t){ .name = name, .type = type, .is_using = is_using };
}
static proven_u8str_view_t us_bind_type(us_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = c->nbind; i-- > 0; )
        if (proven_u8str_view_eq(c->bind[i].name, name)) return c->bind[i].type;
    return (proven_u8str_view_t){ 0 };
}

// 호출 폼 하나에 인자를 끼운다. `explicit_src` 가 있으면 그것, 없으면 격자.
static bool us_fill_call(us_ctx_t *c, low_cst_t *call, const us_callee_t *u, const low_cst_t *explicit_src) {
    proven_u8str_view_t src = { 0 }, srctype = { 0 };
    if (explicit_src) {
        src = explicit_src->tok.lex;
        srctype = us_bind_type(c, src);
        if (!srctype.size) {
            low_pdiag(&c->p, "E-ALLOC-NOSOURCE",
                      "`use` names something that is not an input or a binding of THIS op. The allocator an "
                      "object draws from must be visible in the op that creates it — a default never crosses the "
                      "op boundary (RFC-0112 D1(4))", explicit_src->tok.line, explicit_src->tok.col);
            return false;
        }
    } else {
        // 2. 이 op 의 using 이름
        for (proven_size_t i = 0; i < c->nbind; i++)
            if (c->bind[i].is_using && us_type_fits(c, u, c->bind[i].type)) { src = c->bind[i].name; srctype = c->bind[i].type; break; }
        // 3. 유일한 후보
        if (!src.size) {
            proven_size_t hits = 0;
            for (proven_size_t i = 0; i < c->nbind; i++)
                if (us_type_fits(c, u, c->bind[i].type)) {
                    bool dup = false;                       // 같은 이름이 가려진 경우는 하나로 센다
                    for (proven_size_t j = i + 1; j < c->nbind; j++)
                        if (proven_u8str_view_eq(c->bind[j].name, c->bind[i].name)) dup = true;
                    if (dup) continue;
                    hits++; src = c->bind[i].name; srctype = c->bind[i].type;
                }
            if (hits > 1) {
                low_pdiag(&c->p, "E-ALLOC-AMBIGUOUS",
                          "this call draws from an allocator, and MORE THAN ONE value of a fitting type is in scope — "
                          "the tool will not guess which one you meant. Say it on the binding: "
                          "`let <name> use <allocator> <type> …` (RFC-0112 D8(4))", call->kids[0]->tok.line, call->kids[0]->tok.col);
                return false;
            }
            if (!hits) {
                low_pdiag(&c->p, "E-ALLOC-NOSOURCE",
                          "this call draws from an allocator, but NO value of a fitting type is visible in this op — "
                          "no input, no binding, no `use` clause. There is no global allocator: take one as an "
                          "input, create one here, or declare `use <name> <type> .` on this op (RFC-0112 D8(4))",
                          call->kids[0]->tok.line, call->kids[0]->tok.col);
                return false;
            }
        }
    }
    // 끼운다: 타입 인자(매개변수일 때) · 값 인자(접히는 comptime 뒤)
    proven_size_t n = call->nkids;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + 2), alignof(low_cst_t *)).value.ptr;
    if (!nk) return false;
    proven_size_t m = 0;
    proven_size_t type_at = u->tpos >= 0 ? 1 + (proven_size_t)u->tpos : (proven_size_t)-1;
    proven_size_t val_at = 1 + u->nt;         // 끼운 뒤의 자리
    for (proven_size_t i = 0; i <= n; i++) {
        if (m == type_at) nk[m++] = us_atom_like(c, call->kids[0], srctype);
        if (m == val_at) nk[m++] = us_atom_like(c, call->kids[0], src);
        if (i < n) nk[m++] = call->kids[i];
    }
    (void)low_refit(&c->p, call, nk, m);
    return true;
}

static void us_walk(us_ctx_t *c, low_cst_t *nd);

// `alloc_bytes capacity n` — 뿌리 피연산자를 채운다(D8(7))
static void us_fill_root(us_ctx_t *c, low_cst_t *nd) {
    for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
        if (!us_atom(nd->kids[j]) || !us_eq(nd->kids[j]->tok.lex, "alloc_bytes")) continue;
        if (!us_atom(nd->kids[j + 1]) || !us_eq(nd->kids[j + 1]->tok.lex, "capacity")) continue;
        // ★ 영역 블록만 채운다. 권한(`cap allocator`·`cap heap`)은 **이름으로 적어야** 한다 — 권한 하나를 서명에서
        //   골라 쥐여 주면 «이름 없이 뿌리에 닿는 길» 이 하나 생긴다(RFC-0043 D1 · 검토단 Q6 «위치 cap 하나만»).
        //   영역은 다르다: 블록이 **어휘로** 열려 있고 그 수명 안에서만 깎으므로 가장 안쪽이 곧 뜻이다.
        if (!c->nrgn) continue;
        proven_u8str_view_t src = c->rgn[c->nrgn - 1];
        proven_size_t n = nd->nkids, m = 0;
        low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + 1), alignof(low_cst_t *)).value.ptr;
        if (!nk) return;
        for (proven_size_t i = 0; i < n; i++) {
            nk[m++] = nd->kids[i];
            if (i == j) nk[m++] = us_atom_like(c, nd->kids[j], src);
        }
        (void)low_refit(&c->p, nd, nk, m);
        j++;
    }
}

static void us_walk_block(us_ctx_t *c, low_cst_t *blk) {
    proven_size_t save = c->nbind;
    for (proven_size_t i = 0; i < blk->nkids; i++) us_walk(c, blk->kids[i]);
    c->nbind = save;
}

static void us_walk(us_ctx_t *c, low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_BLOCK) { us_walk_block(c, nd); return; }
    // region 블록 — 이름을 쌓고 몸을 걷는다
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && us_atom(nd->kids[0]) && us_eq(nd->kids[0]->tok.lex, "region") &&
        us_atom(nd->kids[1]) && c->nrgn < 16) {
        c->rgn[c->nrgn++] = nd->kids[1]->tok.lex;
        for (proven_size_t i = 2; i < nd->nkids; i++) us_walk(c, nd->kids[i]);
        c->nrgn--;
        return;
    }
    if (nd->kind == LOW_CST_FORM) us_fill_root(c, nd);
    // ★★ RFC-0150 §6.0.6 (2026-10-24) — `drop n. use al. .` 스스로를 품는 마디를 그 얼로케이터에 돌려준다. 낱낱이 돌려주는
    //   얼로케이터(`freeing_allocator`)면 [send <al> release <n 의 바이트>] 를 다섯째 자식으로 붙인다 — 하강이 `n` 의 바이트를 담은
    //   숨은 자리로 마지막 원자를 읽는다(RFC-0135 S2 의 돌려주기와 같은 길). 돌려주지 못하는 얼로케이터는 바이트를 든 채 둔다.
    if (nd->kind == LOW_CST_FORM && nd->nkids == 4 && us_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_DROP &&
        us_atom(nd->kids[1]) && us_atom(nd->kids[2]) && us_eq(nd->kids[2]->tok.lex, "use") && us_atom(nd->kids[3])) {
        proven_u8str_view_t aty = us_bind_type(c, nd->kids[3]->tok.lex);
        // 타입 매개변수(`use al a .`)면 여기서는 모른다 — 붙여 두고, 단형화한 하강이 구체 타입에 `release` 가 있을 때만 쓴다
        bool generic_ = aty.size && us_is_type_param(c, aty);
        if (aty.size && (generic_ || us_type_satisfies(c, aty, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"freeing_allocator", .size = 17 }))) {
            low_cst_t **rk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 4, alignof(low_cst_t *)).value.ptr;
            low_cst_t **dk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 5, alignof(low_cst_t *)).value.ptr;
            low_cst_t *rf = low_node(&c->p, LOW_CST_FORM, nd->kids[3]->tok);
            low_cst_t *s0 = us_atom_like(c, nd->kids[3], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"send", .size = 4 });
            low_cst_t *s1 = us_atom_like(c, nd->kids[3], nd->kids[3]->tok.lex);
            low_cst_t *s2 = us_atom_like(c, nd->kids[3], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"release", .size = 7 });
            low_cst_t *s3 = us_atom_like(c, nd->kids[1], nd->kids[1]->tok.lex);
            // 넷째 자식은 값이어야 한다(`mut` 입력에 맨 이름을 주면 자리로 넘어간다) — (subslice <n> 0 (len <n>)) 로 싸고, 하강이 두 <n>
            //   (같은 원자)을 마디의 바이트를 담은 숨은 자리로 읽는다.
            low_cst_t **gk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 4, alignof(low_cst_t *)).value.ptr;
            low_cst_t **lk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
            low_cst_t **g1 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
            low_cst_t **g2 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
            low_cst_t *sf = low_node(&c->p, LOW_CST_FORM, nd->kids[1]->tok), *sg = low_node(&c->p, LOW_CST_GROUP, nd->kids[1]->tok);
            low_cst_t *lf = low_node(&c->p, LOW_CST_FORM, nd->kids[1]->tok), *lg = low_node(&c->p, LOW_CST_GROUP, nd->kids[1]->tok);
            low_cst_t *a0 = us_atom_like(c, nd->kids[1], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"subslice", .size = 8 });
            low_cst_t *a2 = us_atom_like(c, nd->kids[1], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"0", .size = 1 });
            low_cst_t *l0 = us_atom_like(c, nd->kids[1], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"len", .size = 3 });
            if (rk && dk && rf && s0 && s1 && s2 && s3 && gk && lk && g1 && g2 && sf && sg && lf && lg && a0 && a2 && l0) {
                s0->tok.kw = LOW_KW_SEND; s3->synth = true; a2->tok.kind = LOW_TOK_NUMBER;
                lk[0] = l0; lk[1] = s3; (void)low_refit(&c->p, lf, lk, 2); lf->synth = true;
                g1[0] = lf; (void)low_refit(&c->p, lg, g1, 1); lg->synth = true;
                gk[0] = a0; gk[1] = s3; gk[2] = a2; gk[3] = lg; (void)low_refit(&c->p, sf, gk, 4); sf->synth = true;
                g2[0] = sf; (void)low_refit(&c->p, sg, g2, 1); sg->synth = true;
                rk[0] = s0; rk[1] = s1; rk[2] = s2; rk[3] = sg; (void)low_refit(&c->p, rf, rk, 4); rf->synth = true;
                for (proven_size_t q = 0; q < 4; q++) dk[q] = nd->kids[q];
                dk[4] = rf; (void)low_refit(&c->p, nd, dk, 5);
            }
        }
        return;
    }
    // 바인딩: `let|var <이름> <타입…> [using <출처>] be <식>`
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && us_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && us_atom(nd->kids[1])) {
        proven_size_t be = nd->nkids, us = nd->nkids;
        for (proven_size_t i = 2; i < nd->nkids; i++) {
            if (us_atom(nd->kids[i]) && nd->kids[i]->tok.kw == LOW_KW_BE) { be = i; break; }
            if (us_atom(nd->kids[i]) && us_eq(nd->kids[i]->tok.lex, "using")) us = i;
        }
        const low_cst_t *explicit_src = NULL;
        bool explicit_src_told = false;                   // 이미 E-LIT-USING 으로 말했다
        bool keep = us < be && nd->kids[us]->is_keep;     // RFC-0135 D12 — 블록 끝에 돌려주지 않는다
        // ★★ RFC-0150 §6.0.6 — `owned` 로 묶은 값(스스로를 품는 마디)은 돌려줄 책임을 **값이 지고 다닌다**: 블록 끝에 돌려주지
        //   않고, 옮겨 간 곳에서 `drop … use <얼로케이터>` 로 돌려준다.
        for (proven_size_t q = 2; q < be && us < be && !keep; q++) if (us_has_word(nd->kids[q], "owned")) keep = true;
        if (us < be) {
            if (us + 2 != be || !us_atom(nd->kids[us + 1])) {
                low_pdiag(&c->p, "E-USING-FORM",
                          "a binding names its allocator right after its name: `let <name> use <allocator> <type> …` "
                          "(RFC-0112 D8(3))", nd->kids[us]->tok.line, nd->kids[us]->tok.col);
            } else explicit_src = nd->kids[us + 1];
            // `using <출처>` 두 낱말을 폼에서 뺀다 — 뒤의 모든 소비자는 오늘의 바인딩을 본다
            proven_size_t n = nd->nkids, m = 0;
            low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * n, alignof(low_cst_t *)).value.ptr;
            if (nk) {
                for (proven_size_t i = 0; i < n; i++) if (i != us && i != us + 1) nk[m++] = nd->kids[i];
                (void)low_refit(&c->p, nd, nk, m);
                be -= 2;
            }
        }
        // 초기식의 머리 호출
        low_cst_t *init = be + 1 < nd->nkids ? nd->kids[be + 1] : NULL;
        low_cst_t *call = init;
        while (call && call->kind == LOW_CST_GROUP && call->nkids) call = call->kids[0];
        const us_callee_t *u = NULL;
        if (call && call->kind == LOW_CST_FORM && call->nkids && us_atom(call->kids[0])) u = us_find_callee(c, call->kids[0]->tok.lex);
        else if (call && us_atom(call) && call == init && be + 1 < nd->nkids) {
            // ★ 인자 0 인 호출은 나무가 폼으로 안 묶는다(`be two_takes .`) — 얼로케이터를 끼울 자리를 만들려고
            //   폼 한 겹으로 싼다. 뜻은 같다(괄호 한 겹).
            u = us_find_callee(c, call->tok.lex);
            if (u) {
                low_cst_t *fm = low_node(&c->p, LOW_CST_FORM, call->tok);
                low_cst_t **one = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                if (fm && one) {
                    one[0] = call;
                    (void)low_refit(&c->p, fm, one, 1);
                    nd->kids[be + 1] = fm;
                    init = call = fm;
                } else u = NULL;
            }
        }
        // ★★ RFC-0132 §13.7 — 나열을 고른 할당자에서 받는다. 값을 [using, (send <출처> reserve <바이트>), <나열>] 로
        //   바꾼다(정규화가 만든 폼 — `synth`). 뒤의 모든 검사(효과 · send 대조)는 평범한 `send` 를 본다.
        {
            const low_cst_t *lg = init;
            while (lg && lg->kind == LOW_CST_GROUP && lg->nkids == 1) lg = lg->kids[0];
            bool is_list = lg && lg->kind == LOW_CST_FORM && lg->nkids >= 3 && us_atom(lg->kids[0]) && lg->kids[0]->tok.kw == LOW_KW_LIT &&
                           us_atom(lg->kids[1]) && (us_atom(lg->kids[2]) || us_eq(lg->kids[1]->tok.lex, "array") || us_eq(lg->kids[1]->tok.lex, "slice")) &&
                           (us_eq(lg->kids[1]->tok.lex, "array") || us_eq(lg->kids[1]->tok.lex, "slice") ||
                            (us_eq(lg->kids[1]->tok.lex, "vec") && lg->kids[lg->nkids - 1]->kind != LOW_CST_BLOCK));
            // ★ RFC-0135 S2a — `lit <구조체> do … end` 도 받는다: 바이트 수는 `size_of <구조체>`(번역 시점에 접힌다)
            const low_cst_t *sl = NULL;
            if (!is_list && lg && lg->kind == LOW_CST_FORM && lg->nkids == 2 && us_atom(lg->kids[0]) && lg->kids[0]->tok.kw == LOW_KW_LIT) {
                sl = lg->kids[1];
                while (sl && sl->kind == LOW_CST_GROUP && sl->nkids == 1) sl = sl->kids[0];
                if (!(sl && sl->kind == LOW_CST_FORM && sl->nkids == 2 && us_atom(sl->kids[0]) && sl->kids[1]->kind == LOW_CST_BLOCK)) sl = NULL;
            }
            if (keep && !(is_list || sl))
                low_pdiag(&c->p, "E-USING-FORM", "`keep` says bytes built from an allocator are not given back at the end of the "
                          "block — it goes on a list or struct literal: `var t keep al mut slice u8 lit … . else … .` "
                          "(RFC-0135 D12)", explicit_src ? explicit_src->tok.line : nd->kids[0]->tok.line,
                          explicit_src ? explicit_src->tok.col : nd->kids[0]->tok.col);
            if (explicit_src && (is_list || sl)) {
                bool opt = be > 2 && us_atom(nd->kids[2]) && us_eq(nd->kids[2]->tok.lex, "option");
                if ((is_list && us_eq(lg->kids[1]->tok.lex, "vec")) || !opt) {
                    explicit_src_told = true;
                    low_pdiag(&c->p, "E-LIT-USING", is_list && us_eq(lg->kids[1]->tok.lex, "vec")
                              ? "a SIMD value lives in lanes, not in bytes an allocator hands out — `use` does not apply to `lit vec`"
                              : sl ? "a struct built in an allocator's bytes can fail to get them — say what happens then: "
                                "`var q use al pt lit pt do … end else return … .`, or keep the option: "
                                "`let qo use al option pt lit pt do … end .` (RFC-0135 §4.2)"
                              : "a list built from an allocator can fail to get its bytes — say what happens then: "
                                "`var buf use al mut slice u8 lit array 16 u8 _ . else return … .`, or keep the option: "
                                "`let bo use al option mut slice u8 lit array 16 u8 _ . .` (RFC-0135 §4.2)",
                              explicit_src->tok.line, explicit_src->tok.col);
                } else {
                    bool row = is_list && !us_atom(lg->kids[2]);      // §13.10 — 줄의 나열: 원소 크기 = m × |T|
                    unsigned long long rowb = 0;
                    if (row) {
                        const low_cst_t *rt = lg->kids[2];
                        while (rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
                        if (rt->kind == LOW_CST_FORM && rt->nkids == 3 && us_atom(rt->kids[1]) && us_atom(rt->kids[2])) {
                            proven_u8str_view_t it = rt->kids[1]->tok.lex;
                            unsigned ie = us_eq(it, "u16") || us_eq(it, "i16") ? 2 : us_eq(it, "u32") || us_eq(it, "i32") || us_eq(it, "f32") ? 4 :
                                          us_eq(it, "usize") || us_eq(it, "idiff") ? (unsigned)(low_ir_target()->addr_bits / 8) : us_eq(it, "u64") || us_eq(it, "i64") || us_eq(it, "f64") ? 8 : us_eq(it, "u128") || us_eq(it, "i128") ? 16 : 1;
                            rowb = (unsigned long long)ie * strtoull((const char *)rt->kids[2]->tok.lex.ptr, NULL, 0);
                        }
                    }
                    proven_u8str_view_t ty = is_list && !row ? lg->kids[2]->tok.lex : (proven_u8str_view_t){ .ptr = (const proven_u8 *)"u8", .size = 2 };
                    unsigned esz = row ? (unsigned)rowb :
                                   us_eq(ty, "u16") || us_eq(ty, "i16") ? 2 : us_eq(ty, "u32") || us_eq(ty, "i32") || us_eq(ty, "f32") ? 4 :
                                   us_eq(ty, "usize") || us_eq(ty, "idiff") ? (unsigned)(low_ir_target()->addr_bits / 8) : us_eq(ty, "u64") || us_eq(ty, "i64") || us_eq(ty, "f64") ? 8 : us_eq(ty, "u128") || us_eq(ty, "i128") ? 16 : 1;
                    unsigned long long cnt = 0;
                    if (!is_list) cnt = 0;
                    else if (us_eq(lg->kids[1]->tok.lex, "array")) {
                        if (lg->nkids > 3 && us_atom(lg->kids[3])) cnt = strtoull((const char *)lg->kids[3]->tok.lex.ptr, NULL, 0);
                    } else for (proven_size_t q = 3; q < lg->nkids; q++) if (!(us_atom(lg->kids[q]) && us_eq(lg->kids[q]->tok.lex, "_"))) cnt++;
                    char *num = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, 24, 1).value.ptr;
                    low_cst_t **sk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 4, alignof(low_cst_t *)).value.ptr;
                    low_cst_t **uk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 3, alignof(low_cst_t *)).value.ptr;
                    low_cst_t **gk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                    low_cst_t *sf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok), *sg = low_node(&c->p, LOW_CST_GROUP, explicit_src->tok);
                    low_cst_t *uf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok);
                    if (num && sk && uk && gk && sf && sg && uf) {
                        low_bfmt(num, 24, "{}", PROVEN_ARG((unsigned long long)(cnt * esz)));
                        sk[0] = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"send", .size = 4 });
                        sk[1] = (low_cst_t *)explicit_src;
                        sk[2] = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"reserve", .size = 7 });
                        sk[3] = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)num, .size = strlen(num) });
                        // ★ RFC-0132 T2b-3d — 원소가 구조체인 나열: 바이트 수는 (mul <개수> (size_of <구조체>))
                        bool elem_struct = is_list && !row && !(us_eq(ty, "u8") || us_eq(ty, "i8") || us_eq(ty, "u16") || us_eq(ty, "i16") ||
                                           us_eq(ty, "u32") || us_eq(ty, "i32") || us_eq(ty, "u64") || us_eq(ty, "i64") || us_eq(ty, "f32") ||
                                           us_eq(ty, "f64") || us_eq(ty, "usize") || us_eq(ty, "idiff") || us_eq(ty, "bool") || us_eq(ty, "u128") || us_eq(ty, "i128"));
                        if (elem_struct && sk[3]) {
                            char *cn = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, 24, 1).value.ptr;
                            low_cst_t **mk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 3, alignof(low_cst_t *)).value.ptr;
                            low_cst_t **zk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
                            low_cst_t **g1 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                            low_cst_t **g2 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                            low_cst_t *mf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok), *mg = low_node(&c->p, LOW_CST_GROUP, explicit_src->tok);
                            low_cst_t *zf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok), *zg = low_node(&c->p, LOW_CST_GROUP, explicit_src->tok);
                            low_cst_t *m0 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"mul", .size = 3 });
                            low_cst_t *z0 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"size_of", .size = 7 });
                            low_cst_t *z1 = us_atom_like(c, lg->kids[2], ty);
                            if (cn && mk && zk && g1 && g2 && mf && mg && zf && zg && m0 && z0 && z1) {
                                low_bfmt(cn, 24, "{}", PROVEN_ARG((unsigned long long)(cnt)));
                                low_cst_t *m1 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)cn, .size = strlen(cn) });
                                if (m1) {
                                    m1->tok.kind = LOW_TOK_NUMBER;
                                    zk[0] = z0; zk[1] = z1; (void)low_refit(&c->p, zf, zk, 2); zf->synth = true;
                                    g1[0] = zf; (void)low_refit(&c->p, zg, g1, 1); zg->synth = true;
                                    mk[0] = m0; mk[1] = m1; mk[2] = zg; (void)low_refit(&c->p, mf, mk, 3); mf->synth = true;
                                    g2[0] = mf; (void)low_refit(&c->p, mg, g2, 1); mg->synth = true;
                                    sk[3] = mg;
                                }
                            }
                        }
                        if (sl && sk[3]) {                      // (size_of <구조체>)
                            low_cst_t **zk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
                            low_cst_t **zg = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                            low_cst_t *zf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok), *zgr = low_node(&c->p, LOW_CST_GROUP, explicit_src->tok);
                            low_cst_t *z0 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"size_of", .size = 7 });
                            low_cst_t *z1 = us_atom_like(c, sl->kids[0], sl->kids[0]->tok.lex);
                            if (z0) z0->synth = true;   // ★ RFC-0135 D13 — 하강이 그림자 배치의 크기를 답하는 표시
                            if (zk && zg && zf && zgr && z0 && z1) {
                                zk[0] = z0; zk[1] = z1; (void)low_refit(&c->p, zf, zk, 2); zf->synth = true;
                                zg[0] = zf; (void)low_refit(&c->p, zgr, zg, 1); zgr->synth = true;
                                sk[3] = zgr;
                            } else sk[3] = NULL;
                        }
                        if (sk[0] && sk[2] && sk[3]) {
                            if (!sl && sk[3]->kind == LOW_CST_ATOM) sk[3]->tok.kind = LOW_TOK_NUMBER;
                            sk[0]->tok.kw = LOW_KW_SEND;          // 파서가 `send` 에 붙이는 예약어 표시 그대로
                            (void)low_refit(&c->p, sf, sk, 4); sf->synth = true;
                            gk[0] = sf; (void)low_refit(&c->p, sg, gk, 1); sg->synth = true;
                            uk[0] = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"using", .size = 5 });
                            if (uk[0]) {
                                uk[0]->synth = true;
                                uk[1] = sg; uk[2] = init;
                                proven_size_t nuk = 3;
                                // ★★ RFC-0135 S2 (D11) — 낱낱이 돌려주는 할당기(`freeing_allocator`)면 **블록을 나갈 때 돌려준다**:
                                //   [send <출처> release (some_value <이름>)] 를 넷째 자식으로 붙인다. 하강이 그 바인딩의 블록 끝 ·
                                //   `return` · `break`/`continue` 에 넣는다(받지 못했으면 건너뛴다). 수명 검사는 그 바이트를 블록에 묶는다.
                                proven_u8str_view_t aty = us_bind_type(c, explicit_src->tok.lex);
                                if (!keep && aty.size && us_type_satisfies(c, aty, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"freeing_allocator", .size = 17 })) {
                                    low_cst_t **rk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 4, alignof(low_cst_t *)).value.ptr;
                                    low_cst_t **vk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
                                    low_cst_t **gk2 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                                    low_cst_t *rf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok), *vf = low_node(&c->p, LOW_CST_FORM, explicit_src->tok);
                                    low_cst_t *vg = low_node(&c->p, LOW_CST_GROUP, explicit_src->tok);
                                    low_cst_t *s0 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"send", .size = 4 });
                                    low_cst_t *s1 = us_atom_like(c, explicit_src, explicit_src->tok.lex);
                                    low_cst_t *s2 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"release", .size = 7 });
                                    low_cst_t *v0 = us_atom_like(c, explicit_src, (proven_u8str_view_t){ .ptr = (const proven_u8 *)"some_value", .size = 10 });
                                    low_cst_t *v1 = us_atom_like(c, nd->kids[1], nd->kids[1]->tok.lex);
                                    if (rk && vk && gk2 && rf && vf && vg && s0 && s1 && s2 && v0 && v1) {
                                        s0->tok.kw = LOW_KW_SEND;
                                        vk[0] = v0; vk[1] = v1; (void)low_refit(&c->p, vf, vk, 2); vf->synth = true;
                                        gk2[0] = vf; (void)low_refit(&c->p, vg, gk2, 1); vg->synth = true;
                                        rk[0] = s0; rk[1] = s1; rk[2] = s2; rk[3] = vg; (void)low_refit(&c->p, rf, rk, 4); rf->synth = true;
                                        low_cst_t **uk4 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 4, alignof(low_cst_t *)).value.ptr;
                                        if (uk4) { uk4[0] = uk[0]; uk4[1] = uk[1]; uk4[2] = uk[2]; uk4[3] = rf; uk = uk4; nuk = 4; }
                                    }
                                }
                                (void)low_refit(&c->p, uf, uk, nuk); uf->synth = true;
                                us_walk(c, init);
                                nd->kids[be + 1] = uf;
                                us_push_bind(c, nd->kids[1]->tok.lex, us_type_word(nd, 2), false);
                                return;
                            }
                        }
                    }
                }
            }
        }
        if (be + 1 < nd->nkids && us_atom(nd->kids[be + 1]) && us_eq(nd->kids[be + 1]->tok.lex, "option"))
            explicit_src_told = true;                     // `be option lit …` 을 선언 패스가 이미 말했다(E-LIT-USING)
        if (explicit_src && !u && !explicit_src_told) {
            low_pdiag(&c->p, "E-ALLOC-USING-UNUSED",
                      "this binding says which allocator to use, but the call it initialises does not draw from one "
                      "(no `use` clause on that op). An object that already carries its allocator — like "
                      "`vecgen.append` on a vector — does not take the caller's choice (RFC-0112 D8(5))",
                      explicit_src->tok.line, explicit_src->tok.col);
        }
        // 식 안쪽을 먼저 걷는다(안쪽 호출도 기본값을 받는다) — 머리 호출은 아래서 따로
        for (proven_size_t i = be + 1; i < nd->nkids; i++) {
            if (nd->kids[i] == init && u && call) {
                for (proven_size_t z = 1; z < call->nkids; z++) us_walk(c, call->kids[z]);
                (void)us_fill_call(c, call, u, explicit_src);
            } else us_walk(c, nd->kids[i]);
        }
        us_push_bind(c, nd->kids[1]->tok.lex, us_type_word(nd, 2), false);
        return;
    }
    // ★ 인자 0 인 using 호출이 식 자리에 원자로 서 있으면(`return two_takes .`) 폼 한 겹으로 싸서 채운다.
    if (nd->kind == LOW_CST_FORM || nd->kind == LOW_CST_GROUP) {
        for (proven_size_t i = (nd->kind == LOW_CST_FORM ? 1 : 0); i < nd->nkids; i++) {
            low_cst_t *a = nd->kids[i];
            if (!us_atom(a) || a->tok.kw != LOW_KW_NONE || us_bind_type(c, a->tok.lex).size) continue;
            const us_callee_t *u0 = us_find_callee(c, a->tok.lex);
            if (!u0) continue;
            low_op_header_t hh = low_op_header(u0->form);
            if (hh.np_call != 0) continue;
            low_cst_t *fm = low_node(&c->p, LOW_CST_FORM, a->tok);
            low_cst_t **one = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
            if (!fm || !one) continue;
            one[0] = a;
            (void)low_refit(&c->p, fm, one, 1);
            // 괄호 한 겹 = GROUP(FORM) — 저자가 `(take)` 로 적은 것과 같은 나무
            low_cst_t *gp = low_node(&c->p, LOW_CST_GROUP, a->tok);
            low_cst_t **one2 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
            if (!gp || !one2) continue;
            one2[0] = fm;
            (void)low_refit(&c->p, gp, one2, 1);
            nd->kids[i] = gp;          // ★ 채우는 것은 아래 되풀이가 이 폼을 만날 때 한 번만 한다
        }
    }
    // 일반 호출 폼
    if (nd->kind == LOW_CST_FORM && nd->nkids && us_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE) {
        const us_callee_t *u = us_find_callee(c, nd->kids[0]->tok.lex);
        for (proven_size_t i = 1; i < nd->nkids; i++) us_walk(c, nd->kids[i]);
        if (u) (void)us_fill_call(c, nd, u, NULL);
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) us_walk(c, nd->kids[i]);
}

static void us_walk_op(us_ctx_t *c, low_cst_t *f) {
    if (!us_is_op(f)) return;
    c->op = f; c->nbind = 0; c->nrgn = 0;
    low_op_header_t h = low_op_header(f);
    for (proven_size_t q = 0; q < h.np; q++) {
        proven_u8str_view_t ty = { 0 };
        for (proven_size_t z = h.p[q].core; z < h.p[q].te && z < f->nkids; z++)
            if (us_atom(f->kids[z])) { ty = f->kids[z]->tok.lex; break; }
        us_push_bind(c, h.p[q].name, ty, false);
    }
    for (proven_size_t i = 2; i + 2 < f->nkids; i++)        // 이 op 자신의 using 절(아직 안 바꿔 적었다)
        if (us_atom(f->kids[i]) && us_eq(f->kids[i]->tok.lex, "using") && us_atom(f->kids[i + 1]) && us_atom(f->kids[i + 2]))
            us_push_bind(c, f->kids[i + 1]->tok.lex, f->kids[i + 2]->tok.lex, true);
    if (h.body) us_walk(c, (low_cst_t *)h.body);
}

// ⓪ 고정 길이 입력(`array N T`)을 슬라이스 + 진입 계약으로 바꿔 적는다 — 아래 모든 소비자가 바뀐 머리를 본다
// ★ 2026-11-20 (W-20261120-1549 · RFC-0159 §9-12) — 트레이트 서명의 입력 `array <타입> <개수>` 도 `slice <타입>` 으로 적는다. 갖춘 타입의 op 은 위에서
//   `slice` + 길이 계약이 되므로 서명이 `array` 로 남으면 둘이 어긋났다(E-TRAIT-SIG) — 그리고 검사기가 서명의 `array` 를 E-TYPE-ARRAY 로 거절했다.
//   길이는 서명에 계약으로 둘 수 없다 — 갖춘 타입마다의 op 이 제 입구에서 진다(트레이트로 부르든 `dyn` 으로 부르든 그 op 을 거친다).
static void us_arrays_trait(us_ctx_t *c, low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_TRAIT ||
        f->kids[f->nkids - 1]->kind != LOW_CST_BLOCK) return;
    low_cst_t *blk = f->kids[f->nkids - 1];
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        low_cst_t *s = blk->kids[j];
        if (!s || s->kind != LOW_CST_FORM) continue;
        for (proven_size_t z = 2; z + 2 < s->nkids; z++)
            if (us_atom(s->kids[z - 2]) && us_eq(s->kids[z - 2]->tok.lex, "input") && us_atom(s->kids[z]) && us_eq(s->kids[z]->tok.lex, "array") &&
                ((us_atom(s->kids[z + 1]) && !us_is_int_lit(s->kids[z + 1])) || us_row_group(s->kids[z + 1])) && us_is_int_lit(s->kids[z + 2])) {
                low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * s->nkids, alignof(low_cst_t *)).value.ptr;
                if (!nk) return;
                proven_size_t m = 0;
                for (proven_size_t i = 0; i < s->nkids; i++) {
                    if (i == z + 2) continue;
                    nk[m++] = i == z ? us_atom_like(c, s->kids[i], (proven_u8str_view_t){ .ptr = (const proven_u8 *)"slice", .size = 5 }) : s->kids[i];
                }
                (void)low_refit(&c->p, s, nk, m);
            }
    }
}
static void us_arrays_all(us_ctx_t *c, low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        us_arrays_trait(c, f);
        us_arrays_one(c, f);
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR &&
            f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j < blk->nkids; j++) us_arrays_one(c, blk->kids[j]);
        }
    }
}
// ★ 대조 스위치 `--flat` 은 `low_using` 을 건너뛴다. 그러면 입력의 `array T N` 이 바뀌지 않은 채 검사기에 닿아 `E-TYPE-ARRAY` 로
//   거절됐다(2026-10-10 에 찾음 — docs/known-defects/flat-mode-array-input.md). 이 걸음만은 평면 모드도 지난다.
void low_using_arrays(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    us_arrays_all(c, pr);
    us_scr_close(&scr);
}

void low_using(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    c->cal = (us_callee_t *)sw.alloc_fn(sw.ctx, sizeof(us_callee_t) * (pr->nforms + 1), alignof(us_callee_t)).value.ptr;
    if (!c->cal) { us_scr_close(&scr); return; }
    us_arrays_all(c, pr);
    // ① 모은다
    proven_u8str_view_t mod = { 0 };
    bool any_using = false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) { mod = f->kids[1]->tok.lex; continue; }
        us_collect_one(c, f, mod);
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR) {
            const low_cst_t *blk = f->kids[f->nkids - 1];
            if (blk->kind == LOW_CST_BLOCK)
                for (proven_size_t j = 0; j < blk->nkids; j++) us_collect_one(c, blk->kids[j], mod);
        }
    }
    any_using = c->ncal > 0;
    // ② 부르는 쪽을 걷는다(받는 쪽 머리를 바꾸기 **전에** — 자기 using 이름을 봐야 한다)
    mod = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) { mod = f->kids[1]->tok.lex; continue; }
        c->curmod = mod;
        if (any_using || true) us_walk_op(c, f);
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR) {
            low_cst_t *blk = f->kids[f->nkids - 1];
            if (blk->kind == LOW_CST_BLOCK)
                for (proven_size_t j = 0; j < blk->nkids; j++) us_walk_op(c, blk->kids[j]);
        }
    }
    // ③ 받는 쪽 머리를 바꿔 적는다
    for (proven_size_t i = 0; i < c->ncal; i++) us_rewrite_header(c, &c->cal[i]);
    us_scr_close(&scr);
}

// ═══════════════════════════════════════════════════════════════════════════════════════════
// ★★★ **선언의 타입은 값 앞에 선다** — `var <이름> be <타입> <값> .` (RFC-0132 T1 · TV3 · 2026-09-28).
//   옛 모양 `var <이름> <타입> be <값> .` 의 타입을 소비자 모두가 이름 바로 뒤에서 읽는다. 그래서 새 모양은 여기서
//   **타입만 `be` 앞으로 옮겨** 옛 안쪽 모양으로 바꾼다 — 뒤의 모든 소비자(검사·타입·하강·서식 대조)는 바뀌지 않는다.
//   타입의 끝은 **타입 문법의 인자 수**로 안다: 내장 낱말은 정해진 수, 괄호 묶음은 하나, 사용자 타입은
//   선언이 받는 `input comptime <x> type` 의 수(제네릭·브랜드). 그래서 이 패스는 **링크 뒤·묶기 전**, 모든
//   파일의 타입 선언이 보일 때 돈다(`--flat` 과 나무 모드 둘 다).
//   strict 이면 타입 없는 묶기는 `E-LET-NOTYPE`(X-0074 — `let x be 300 .` 이 폭 검사를
//   빠져나갔다).
// ═══════════════════════════════════════════════════════════════════════════════════════════
typedef struct { proven_u8str_view_t name, mod; proven_size_t arity; const low_cst_t *form; } dt_tname_t;
typedef struct {
    low_parser_t p;
    dt_tname_t *tn; proven_size_t ntn, ctn;
    proven_u8str_view_t tp[32]; proven_size_t ntp;     // 지금 걷는 op/구조체의 comptime 타입 매개변수
    bool strict;
    bool migrate;                                       // `--fmt`: 옛 모양을 새 모양(표면)으로 옮긴다
    proven_u8str_view_t curmod;                         // 지금 걷는 폼의 모듈
    struct { proven_u8str_view_t mod, alias, target; } *al; proven_size_t nal, cal;   // `use <t> … as <a>`
    // ★ RFC-0132 P4b — 배열을 돌려주는 op(이름 · 모듈 · 원소 타입 · 길이). 부르는 자리를 몸을 걷기 전에 알아야 해서 먼저 모은다.
    struct { proven_u8str_view_t name, mod, n; const low_cst_t *t; } *ar; proven_size_t nar, car;   // t = 원소 마디(원자 · 또는 줄의 괄호 마디 — RFC-0155 §8-5)
    proven_size_t nplace;                               // 부르는 쪽의 숨은 묶기 이름 번호
    // ★ RFC-0132 P4c — 내 결과 자리와 같은 바이트를 볼 수 있는 이름(자리 자신 + 그것에서 나온 지역). `return g … .` 의 인자가 이 가운데
    //   하나라도 언급하면 겹칠 수 있다 — 임시 자리에 받고 한 번 베낀다.
    proven_u8str_view_t *ovl; proven_size_t novl, covl;
} dt_ctx_t;

static bool dt_in(proven_u8str_view_t v, const char *const *set) {
    for (proven_size_t i = 0; set[i]; i++) if (us_eq(v, set[i])) return true;
    return false;
}
static const char *const DT_ZERO[] = { "bool","u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","f32","f64",
                                       "void","self","str","string","char","byte","bytes_view", NULL };
static const char *const DT_PRE1[] = { "slice","mut","owned","ref","mut_ref","option","segments","stack","set","unsafe_ptr","nonzero","task","chan",   /* RFC-0148 S5 */
                                       
                                       "atomic","lock","rwlock","shared_read","view",
                                       "object",   /* RFC-0159 */
                                       NULL };
// ★ 이름은 **모듈과 함께** 맞춘다(check-lib-pairs 가 잡았다: `trust` 의 `files.handle` 이 `pool` 의 브랜드 타입 `handle`
//   (인자 하나)로 읽혀 다음 낱말을 삼켰다). `m.t` 는 모듈 m 의 t 만, 맨 `t` 는 **자기 모듈 것만**.
// ★★ 되짚기(«없으면 아무 모듈의 것») 를 좁혔다(2026-09-28, 코드 검토). 전엔 **링크 차례상 처음** 것을 집어, 같은
//   이름이 두 모듈에 있으면 차례에 따라 남의 제네릭 `box`(인자 하나)가 값의 다음 낱말을 타입 인자로 삼켰다.
//   남의 모듈 타입을 맨이름으로 쓰는 것은 어차피 오류(E-VISIBILITY — `m.t` 로 쓴다)라, 되짚기는 **어느 오류를
//   내는가** 만 정한다. 그래서 그 이름을 선언한 모듈이 **하나뿐일 때만** 집는다(그러면 뒤에서 E-VISIBILITY 가
//   제 원인을 말한다 — 매뉴얼 ch21 mistake_bare). 둘 이상이면 집지 않는다 — 링크 차례에 기대지 않는다.
static const low_cst_t *g_dt_hit_form;   // ★ 마지막 dt_tname 이 집은 선언 폼(매개변수면 NULL) — P4a 의 0 값이 칸을 읽는다
static bool dt_tname(dt_ctx_t *c, proven_u8str_view_t v, proven_size_t *arity) {
    g_dt_hit_form = NULL;
    proven_u8str_view_t b = us_bare(v), q = us_qual(v);
    for (proven_size_t i = 0; !q.size && i < c->ntp; i++) if (proven_u8str_view_eq(c->tp[i], b)) { *arity = 0; return true; }
    if (q.size) {
        proven_u8str_view_t qb = us_bare(q);                         // `a.b.t` 면 마지막 모듈 마디
        for (proven_size_t i = 0; i < c->nal; i++)                   // 가져오기 별칭(`use geom … as g`)을 푼다
            if (proven_u8str_view_eq(c->al[i].mod, c->curmod) && proven_u8str_view_eq(c->al[i].alias, qb)) { qb = c->al[i].target; break; }
        for (proven_size_t i = 0; i < c->ntn; i++)
            if (proven_u8str_view_eq(c->tn[i].name, b) && proven_u8str_view_eq(c->tn[i].mod, qb)) { *arity = c->tn[i].arity; g_dt_hit_form = c->tn[i].form; return true; }
        return false;
    }
    for (proven_size_t i = 0; i < c->ntn; i++)
        if (proven_u8str_view_eq(c->tn[i].name, b) && proven_u8str_view_eq(c->tn[i].mod, c->curmod)) { *arity = c->tn[i].arity; g_dt_hit_form = c->tn[i].form; return true; }
    proven_size_t hit = (proven_size_t)-1, nhit = 0;
    for (proven_size_t i = 0; i < c->ntn; i++)
        if (proven_u8str_view_eq(c->tn[i].name, b)) {
            bool same = hit != (proven_size_t)-1 && proven_u8str_view_eq(c->tn[hit].mod, c->tn[i].mod);
            if (!same) nhit++;
            hit = i;
        }
    if (nhit == 1) { *arity = c->tn[hit].arity; g_dt_hit_form = c->tn[hit].form; return true; }
    return false;
}
// kids[i..end) 에서 타입 하나가 끝나는 자리. 타입이 아니면 (proven_size_t)-1.
// head: 머리 자리(`be` 바로 뒤)면 아는 타입 이름만 타입이다. 타입 인자 자리(`result u64 <여기>`)에서는 모르는 이름도
//   타입으로 받는다 — 거기에는 타입밖에 올 수 없다(내장 오류 타입 `mailbox_full` 같은 것).
static proven_size_t dt_type_end_h(dt_ctx_t *c, low_cst_t *const *k, proven_size_t i, proven_size_t end, bool head);
static proven_size_t dt_type_end(dt_ctx_t *c, low_cst_t *const *k, proven_size_t i, proven_size_t end) {
    return dt_type_end_h(c, k, i, end, false);
}
static proven_size_t dt_type_end_h(dt_ctx_t *c, low_cst_t *const *k, proven_size_t i, proven_size_t end, bool head) {
    const proven_size_t NO = (proven_size_t)-1;
    if (i >= end) return NO;
    const low_cst_t *t = k[i];
    if (t->kind == LOW_CST_GROUP) return i + 1;                      // 괄호로 싼 타입(TV4)
    if (!us_atom(t) || t->tok.kind != LOW_TOK_IDENT) return NO;
    proven_u8str_view_t w = t->tok.lex; proven_size_t a = 0;
    if (dt_in(w, DT_ZERO)) return i + 1;
    if (dt_in(w, DT_PRE1)) return dt_type_end(c, k, i + 1, end);
    if (us_eq(w, "result")) { proven_size_t j = dt_type_end(c, k, i + 1, end); return j == NO ? NO : dt_type_end(c, k, j, end); }
    if (us_eq(w, "array")) {                                         // array <타입> <길이>(C12)
        proven_size_t j = dt_type_end(c, k, i + 1, end);
        return (j != NO && j < end && us_is_int_lit(k[j])) ? j + 1 : NO;
    }
    if (us_eq(w, "matrix")) {                                        // matrix <타입> <차원 수 k> <크기 k 개> — 서식 때만 여기 온다(RFC-0144)
        proven_size_t j = dt_type_end(c, k, i + 1, end);
        if (j == NO || j >= end || !us_is_int_lit(k[j])) return NO;
        proven_size_t dims = 0;
        for (proven_size_t z = 0; z < k[j]->tok.lex.size && z < 2; z++) dims = dims * 10 + (proven_size_t)(k[j]->tok.lex.ptr[z] - '0');
        for (proven_size_t z = 0; z < dims; z++) if (j + 1 + z >= end || !us_is_int_lit(k[j + 1 + z])) return NO;
        return j + 1 + dims;
    }
    if (us_eq(w, "vec")) {                                           // vec <타입> <레인 수 | scalable 같은 낱말>
        proven_size_t j = dt_type_end(c, k, i + 1, end);
        return (j != NO && j < end && us_atom(k[j])) ? j + 1 : NO;
    }
    if (us_eq(w, "bitset") || us_eq(w, "mask"))                     // 크기는 정수 리터럴일 때만(없이 쓰는 곳이 있다)
        return (i + 1 < end && us_is_int_lit(k[i + 1])) ? i + 2 : i + 1;
    if (us_eq(w, "cap"))
        return (i + 1 < end && us_atom(k[i + 1])) ? i + 2 : NO;
    if (dt_tname(c, w, &a)) {
        proven_size_t j = i + 1;
        for (proven_size_t q = 0; q < a; q++) { j = dt_type_end(c, k, j, end); if (j == NO) return NO; }
        return j;
    }
    return head ? NO : i + 1;
}
static void dt_collect(dt_ctx_t *c, const low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !us_atom(f->kids[0]) || !us_atom(f->kids[1])) return;
    low_kw_t kw = f->kids[0]->tok.kw;
    if (kw != LOW_KW_STRUCT && kw != LOW_KW_ENUM && kw != LOW_KW_TYPE && kw != LOW_KW_NEWTYPE && kw != LOW_KW_ACTOR) return;
    proven_size_t ar = 0;
    const low_cst_t *blk = f->kids[f->nkids - 1];
    if (kw == LOW_KW_STRUCT && blk->kind == LOW_CST_BLOCK)
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *m = blk->kids[j];
            for (proven_size_t q = 0; m->kind == LOW_CST_FORM && q + 2 < m->nkids; q++)
                if (us_atom(m->kids[q]) && us_eq(m->kids[q]->tok.lex, "comptime") && us_atom(m->kids[q + 2]) &&
                    us_eq(m->kids[q + 2]->tok.lex, "type")) ar++;
        }
    if (c->ntn == c->ctn) {
        proven_size_t nc = c->ctn ? c->ctn * 2 : 256;
        dt_tname_t *nt = (dt_tname_t *)c->p.work.alloc_fn(c->p.work.ctx, sizeof(dt_tname_t) * nc, alignof(dt_tname_t)).value.ptr;
        if (!nt) return;
        if (c->ntn) memcpy(nt, c->tn, sizeof(dt_tname_t) * c->ntn);
        c->tn = nt; c->ctn = nc;
    }
    c->tn[c->ntn].name = us_bare(f->kids[1]->tok.lex); c->tn[c->ntn].mod = c->curmod; c->tn[c->ntn].arity = ar;
    c->tn[c->ntn].form = f; c->ntn++;
}
static void dt_diag(dt_ctx_t *c, const low_cst_t *at, const char *code, const char *msg) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = at->tok.line, .col = at->tok.col, .file = at->file };
    (void)proven_array_push(&c->p.out->diags, &d);
    c->p.out->ok = false;
}
static void dt_decl_core(dt_ctx_t *c, low_cst_t *f);
// ★ RFC-0135 S1 — 끝 자식이 바인딩 `else` 면 떼어 두고 타입·값을 가른 뒤 다시 붙인다(값의 꼬리로 읽히지 않게).
static void dt_decl(dt_ctx_t *c, low_cst_t *f) {
    low_cst_t *els = NULL;
    if (f->nkids >= 3 && f->kids[f->nkids - 1]->kind == LOW_CST_FORM && f->kids[f->nkids - 1]->nkids &&
        us_atom(f->kids[f->nkids - 1]->kids[0]) && f->kids[f->nkids - 1]->kids[0]->tok.kw == LOW_KW_ELSE) {
        els = f->kids[f->nkids - 1];
        f->nkids--;
    }
    dt_decl_core(c, f);
    if (!els) return;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (f->nkids + 1), alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    for (proven_size_t i = 0; i < f->nkids; i++) nk[i] = f->kids[i];
    nk[f->nkids] = els;
    (void)low_refit(&c->p, f, nk, f->nkids + 1);
}
static void dt_decl_core(dt_ctx_t *c, low_cst_t *f) {
    proven_size_t b = 0;
    for (proven_size_t i = 2; i < f->nkids; i++) if (us_atom(f->kids[i]) && f->kids[i]->tok.kw == LOW_KW_BE) { b = i; break; }
    if (!b) return;
    // 이름과 `be` 사이: 비었거나 `using <이름>` 뿐이면 새 모양(또는 타입 없음), 타입이 있으면 옛 모양
    bool typeless_mid = (b == 2) ||
        (b == 4 && us_atom(f->kids[2]) && us_eq(f->kids[2]->tok.lex, "using")) ||
        (b == 5 && us_atom(f->kids[2]) && us_eq(f->kids[2]->tok.lex, "using") && us_atom(f->kids[4]) && us_eq(f->kids[4]->tok.lex, "keep"));   // RFC-0135 D12
    if (!typeless_mid && c->migrate) {
        // ★ `--fmt` 옮김(2026-09-28, 코드 검토): `var i u64 be 0 .` → `var i be u64 0 .`. 타입 뒤 점과 `using <x>` 는
        //   떼어 `be` 앞에 둔다. 타입의 끝이 문법으로 딱 떨어지지 않으면 괄호로 싼다(TV4 — migrate-decl-order.py 와 같다).
        low_cst_t *ty[64]; proven_size_t nty = 0; low_cst_t *us = NULL, *ux = NULL, *kp = NULL;
        for (proven_size_t i = 2; i < b; i++) {
            low_cst_t *k = f->kids[i];
            if (us_atom(k) && k->tok.kind == LOW_TOK_DOT) continue;
            if (us_atom(k) && us_eq(k->tok.lex, "using") && i + 1 < b) {
                us = k; ux = f->kids[++i];
                if (i + 1 < b && us_atom(f->kids[i + 1]) && us_eq(f->kids[i + 1]->tok.lex, "keep")) kp = f->kids[++i];   // RFC-0135 D12
                continue;
            }
            if (nty < 64) ty[nty++] = k;
        }
        if (!nty || nty == 64) return;
        low_cst_t *tnode = ty[0];
        if (nty > 1 || dt_type_end_h(c, ty, 0, nty, true) != nty) {
            if (!(nty == 1 && ty[0]->kind == LOW_CST_GROUP)) {
                low_cst_t *g = (low_cst_t *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, sizeof(low_cst_t), alignof(low_cst_t)).value.ptr;
                if (!g) return;
                *g = *ty[0];
                g->kind = LOW_CST_FORM; g->closer = LOW_TOK_EOF; g->synth = false;
                (void)low_refit(&c->p, g, ty, nty);
                if (nty == 1 || dt_type_end_h(c, ty, 0, nty, true) == nty) tnode = NULL;   // 딱 떨어지면 괄호 없이
                else tnode = g;
            }
        } else tnode = NULL;
        proven_size_t n = f->nkids;
        low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + 2), alignof(low_cst_t *)).value.ptr;
        if (!nk) return;
        proven_size_t m = 0;
        nk[m++] = f->kids[0]; nk[m++] = f->kids[1];
        if (us) { nk[m++] = us; nk[m++] = ux; if (kp) nk[m++] = kp; }
        nk[m++] = f->kids[b];
        if (tnode) nk[m++] = tnode; else for (proven_size_t i = 0; i < nty; i++) nk[m++] = ty[i];
        for (proven_size_t i = b + 1; i < n; i++) nk[m++] = f->kids[i];
        (void)low_refit(&c->p, f, nk, m);
        return;
    }
    if (c->migrate) {
        // 새 모양이면 그대로 찍는다. 타입이 없으면 서식기는 타입을 알 수 없다 — 알리고 실패로 끝낸다.
        const low_cst_t *h1 = b + 1 < f->nkids ? f->kids[b + 1] : NULL;
        if (h1 && h1->kind == LOW_CST_GROUP && h1->nkids == 1 && h1->kids[0]->kind == LOW_CST_FORM && h1->kids[0]->nkids)
            h1 = h1->kids[0]->kids[0];
        bool lit_head = h1 && us_atom(h1) && h1->tok.kw == LOW_KW_LIT;
        if (!lit_head && dt_type_end_h(c, f->kids, b + 1, f->nkids, true) == (proven_size_t)-1)
            dt_diag(c, f->kids[1], "E-LET-NOTYPE",
                      "a binding must show its type in front of the value — `let x u64 300 .`. `--fmt` cannot "
                      "guess it: write the type, then format again");
        return;
    }
    // ★ RFC-0141 — 이름과 `be` 사이에 타입이 선 꼴(`var x u64 be 0 .`)은 이제 원문에서 올 수 없다(`be` 는 어휘에서 빠졌고 안쪽 나무의 `be` 는
    //   이름 바로 뒤에 처리기가 넣는다). 단위 시험의 안쪽 모양 원문만 이 길로 온다 — 이미 안쪽 모양이므로 그대로 둔다.
    if (!typeless_mid) return;
    // ★ RFC-0132 L1 — `be lit <타입> …` 는 `lit` 가 타입을 보인다(§13.1): 따로 달지 않는다. 안쪽 모양에는 그 타입을
    //   선언 타입으로 복사해 넣는다(`let p be lit pt do … end .` → [let, p, pt, be, lit, pt do … end]).
    //   `lit pt do … end` 는 파서가 `pt do … end` 를 머리 붙은 블록 폼 하나로 이미 묶어 둔다.
    // `--fmt` 는 값을 괄호로 싸서 찍는다 — `be (lit pt do … end)` 도 같다.
    // ★★ RFC-0132 §13.7 (2026-09-30, 소유자 «넣습니다») — **고른 할당자에서 받는 나열**: `var bo using al be option
    //   lit array T N … .`. 값은 할당자가 준 바이트에 지은 나열이고, 할당이 실패할 수 있으므로 타입은 `option` 이다.
    //   안쪽 모양의 선언 타입은 `option mut slice T`. 값(나열)은 그대로 두고, using 패스가 할당과 채우기로 바꾼다.
    if (b + 3 == f->nkids && us_atom(f->kids[b + 1]) && us_eq(f->kids[b + 1]->tok.lex, "option") &&
        f->kids[b + 2]->kind == LOW_CST_GROUP && f->kids[b + 2]->nkids == 1 && f->kids[b + 2]->kids[0]->kind == LOW_CST_FORM) {
        const low_cst_t *lf = f->kids[b + 2]->kids[0];
        if (lf->nkids >= 3 && us_atom(lf->kids[0]) && lf->kids[0]->tok.kw == LOW_KW_LIT && us_atom(lf->kids[1]) && us_atom(lf->kids[2]) &&
            us_eq(lf->kids[1]->tok.lex, "vec") && lf->kids[lf->nkids - 1]->kind != LOW_CST_BLOCK) {
            dt_diag(c, f->kids[1], "E-LIT-USING", "a SIMD value lives in lanes, not in bytes an allocator hands out — "
                    "`option lit vec …` has no meaning (RFC-0132 §13.7)");
            return;
        }
        if (lf->nkids >= 3 && us_atom(lf->kids[0]) && lf->kids[0]->tok.kw == LOW_KW_LIT && us_atom(lf->kids[1]) && us_atom(lf->kids[2]) &&
            (us_eq(lf->kids[1]->tok.lex, "array") || us_eq(lf->kids[1]->tok.lex, "slice"))) {
            // ★ RFC-0135 D6 — 이 철자(`be option lit …`)는 §4.1·§4.2 의 모양과 같은 일을 하는 둘째 철자라 없앴다.
            dt_diag(c, f->kids[1], "E-LIT-USING", "`be option lit …` is gone (RFC-0135 D6) — take the list from the allocator with "
                    "`var buf use al mut slice T lit array N T … . else return … .`, or keep the option with its whole type: "
                    "`let bo use al option mut slice T lit array N T … .`");
            return;
        }
    }
    low_cst_t *const *vk = NULL; proven_size_t vn = 0;
    if (b + 2 < f->nkids && us_atom(f->kids[b + 1]) && f->kids[b + 1]->tok.kw == LOW_KW_LIT) {
        vk = f->kids + b + 2; vn = f->nkids - (b + 2);
    } else if (b + 1 < f->nkids && f->kids[b + 1]->kind == LOW_CST_GROUP && f->kids[b + 1]->nkids == 1) {
        const low_cst_t *in = f->kids[b + 1]->kids[0];
        if (in->kind == LOW_CST_FORM && in->nkids >= 2 && us_atom(in->kids[0]) && in->kids[0]->tok.kw == LOW_KW_LIT) {
            vk = in->kids + 1; vn = in->nkids - 1;
        }
    }
    if (vk) {
        low_cst_t *const *lk = NULL; proven_size_t ln = 0;
        low_cst_t *lbuf[16];
        // 블록은 타입의 **마지막 낱말**에 붙는다: `lit token b do … end` 는 [token, (b do … end)] 로 온다.
        proven_size_t j = 0;
        while (j < vn && us_atom(vk[j]) && j < 15) j++;
        const low_cst_t *v = j < vn ? vk[j] : NULL;
        if (v && v->kind == LOW_CST_FORM && v->nkids >= 2 && v->kids[v->nkids - 1]->kind == LOW_CST_BLOCK &&
            j + (v->nkids - 1) <= 16) {
            for (proven_size_t q = 0; q < j; q++) lbuf[ln++] = vk[q];
            for (proven_size_t q = 0; q + 1 < v->nkids; q++) lbuf[ln++] = v->kids[q];
            lk = lbuf;
        } else {
            proven_size_t le = dt_type_end_h(c, vk, 0, vn, true);
            if (le != (proven_size_t)-1) { lk = vk; ln = le; }
        }
        if (c->migrate) return;                        // 새 모양 그대로 찍는다
        if (ln) {
            proven_size_t n = f->nkids;
            low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + ln + 1), alignof(low_cst_t *)).value.ptr;
            if (!nk) return;
            proven_size_t m = 0;
            nk[m++] = f->kids[0]; nk[m++] = f->kids[1];
            // ★ RFC-0132 T2b-1 — `let` 에 묶은 상수 배열 리터럴은 읽기 전용 자리를 **보는 슬라이스**다(§13.2 ⓑ):
            //   선언 타입 `array T N` 을 `slice T` 로 적는다(입력 자리의 `array` 를 using 패스가 `slice` 로 적는 것과 같다 —
            //   길이는 리터럴 자신이 정한다). `var` 배열은 아래 T2b-2 의 틀 안 자리(ⓐ)다.
            bool as_slice = f->kids[0]->tok.kw == LOW_KW_LET && ln == 3 && us_atom(lk[0]) && us_eq(lk[0]->tok.lex, "array");
            // ★ RFC-0132 T2b-2 — `var` 에 묶은 나열(배열이든 슬라이스든)은 **쓸 수 있는 틀 안 자리**(§13.2 ⓐ)다:
            //   선언 타입을 `mut slice T` 로 적는다(`set (index buf i) v` 가 선다). 길이는 나열이 정한다.
            bool as_mslice = f->kids[0]->tok.kw == LOW_KW_VAR && us_atom(lk[0]) &&
                             ((ln == 3 && us_eq(lk[0]->tok.lex, "array")) || (ln == 2 && us_eq(lk[0]->tok.lex, "slice")));
            if (as_slice) ln = 2;
            if (as_mslice) {
                low_cst_t *mt = (low_cst_t *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, sizeof(low_cst_t), alignof(low_cst_t)).value.ptr;
                if (!mt) return;
                *mt = *lk[0]; mt->tok.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)"mut", .size = 3 };
                nk[m++] = mt;
                ln = 2;
            }
            for (proven_size_t i = 0; i < ln; i++) {          // 타입 낱말은 **복사본**으로 — 나무에서 한 노드가 두 자리에 서지 않게
                low_cst_t *cp = (low_cst_t *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, sizeof(low_cst_t), alignof(low_cst_t)).value.ptr;
                if (!cp) return;
                *cp = *lk[i];
                if ((as_slice || as_mslice) && i == 0) cp->tok.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)"slice", .size = 5 };
                nk[m++] = cp;
            }
            for (proven_size_t i = 2; i < n; i++) nk[m++] = f->kids[i];
            (void)low_refit(&c->p, f, nk, m);
            return;
        }
    }
    proven_size_t te = dt_type_end_h(c, f->kids, b + 1, f->nkids, true);
    // ★ 머리의 괄호 묶음 **뒤에 아무것도 없으면** 그 묶음은 타입이 아니라 값일 수 있다 — `let x be (add a 1) .`.
    //   전엔 묶음을 늘 타입으로 보아 «값이 없다»(E-LET-NOVALUE, 앞 점 소수 힌트까지)로 잘못 말했다(2026-09-28, 코드 검토).
    //   묶음 속이 타입 문법으로 딱 떨어질 때만 타입으로 두고(그러면 정말 값이 없는 것), 아니면 타입이 없는 것이다.
    if (te == f->nkids && te == b + 2 && f->kids[b + 1]->kind == LOW_CST_GROUP) {
        const low_cst_t *g = f->kids[b + 1];
        const low_cst_t *in = (g->nkids == 1 && g->kids[0]->kind == LOW_CST_FORM) ? g->kids[0] : g;
        // 묶음 속 첫 낱말이 타입 머리면 타입이다(`(result u64)` 처럼 괄호 안에서만 쓰는 짧은 모양도 있다).
        proven_size_t ar0 = 0;
        const low_cst_t *h0 = in->nkids ? in->kids[0] : NULL;
        bool thead = h0 && us_atom(h0) && h0->tok.kind == LOW_TOK_IDENT &&
            (dt_in(h0->tok.lex, DT_ZERO) || dt_in(h0->tok.lex, DT_PRE1) || us_eq(h0->tok.lex, "result") ||
             us_eq(h0->tok.lex, "array") || us_eq(h0->tok.lex, "vec") || us_eq(h0->tok.lex, "bitset") ||
             us_eq(h0->tok.lex, "mask") || us_eq(h0->tok.lex, "cap") || dt_tname(c, h0->tok.lex, &ar0));
        if (!thead) te = (proven_size_t)-1;
    }
    if (te == (proven_size_t)-1) {
        if (c->strict)
            dt_diag(c, f->kids[1], "E-LET-NOTYPE",
                      "a binding must show its type in front of the value — `let x u64 300 .`, not "
                      "`let x 300 .`. The type is never guessed (RFC-0132): a guessed type let a bare "
                      "literal skip the width check (X-0074)");
        return;
    }
    // 옮긴다: [kw, name, 타입…, (using x), be, 값…]
    proven_size_t n = f->nkids;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * n, alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    proven_size_t m = 0;
    nk[m++] = f->kids[0]; nk[m++] = f->kids[1];
    // ★ 괄호로 싼 머리 타입(`be (owned shard.token grid) …` · `be (result u64) …`)은 **풀어서** 옛 안쪽 모양으로 넘긴다.
    //   소비자들은 이름 뒤 낱말들에서 `owned`·`mut` 같은 한정어를 읽는다 — 묶음째 넘기면 그것을 못 보고 소유 검사가
    //   빠졌다(실측: E-OWN-MOVED 가 사라졌다). 안쪽 묶음(`option (pool.block_pool pf)`)은 원래대로 둔다.
    const low_cst_t *g0 = f->kids[b + 1];
    if (te == b + 2 && g0->kind == LOW_CST_GROUP && g0->nkids == 1 && g0->kids[0]->kind == LOW_CST_FORM) {
        const low_cst_t *in = g0->kids[0];
        low_cst_t **nk2 = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n + in->nkids),
                                                           alignof(low_cst_t *)).value.ptr;
        if (!nk2) return;
        nk = nk2;
        m = 0; nk[m++] = f->kids[0]; nk[m++] = f->kids[1];
        for (proven_size_t i = 0; i < in->nkids; i++) nk[m++] = in->kids[i];
    } else
    for (proven_size_t i = b + 1; i < te; i++) nk[m++] = f->kids[i];
    for (proven_size_t i = 2; i <= b; i++) nk[m++] = f->kids[i];
    for (proven_size_t i = te; i < n; i++) nk[m++] = f->kids[i];
    (void)low_refit(&c->p, f, nk, m);
}

/* ══ RFC-0132 P4a — 이름 붙은 결과 `output r T .` (소유자 결정 P4-1 · 2026-10-01, 구현 2026-10-04) ══════════════════════════════
 * 가름(C9): output 절이 통째로 타입이면 이름 없는 결과다. 첫 낱말이 **타입이 아니고** 나머지가 **타입 하나**면 그 낱말이 결과의
 * 이름이다(이름 공간이 하나다 — 타입 이름이 아니면 이름). 이 패스는 링크 뒤라 모든 파일의 타입 선언이 보인다.
 * 뜻(§7 리뷰 5): 이름 붙은 결과는 **0 으로 시작하는 지역**이고, 몸이 그것에 쓰고 `return r .` 로 돌려준다. 그래서 펼친다:
 *     output r T .   →   output T .   +   몸 첫머리에   var r be T <T 의 0> .
 * 뒤의 소비자(검사 · 타입 · 하강 · 두 뒤끝 · 계약)는 바뀌지 않는다 — 하강은 지금의 값 반환이다(P4b 가 결과 자리를 준다).
 * 0: 정수 `0` · 부동 `0.0` · `bool` 은 `false` · `option` 은 `none` · 구조체는 칸마다 0(제네릭 · 배열 칸 · 0 없는 칸이면 거절).
 * 0 이 없는 타입(슬라이스 · result · owned · enum · newtype …)은 `E-RESULT-NOZERO`. 배열 결과는 P4b 의 몫이라 `E-TYPE-ARRAY`.
 * `ensures` 는 여전히 `ret` 으로 결과를 가리킨다 — `r` 은 몸의 지역이다. `--fmt` 는 이 패스를 지나지 않아 원래 표면을 찍는다. */
static low_cst_t *dt_word(dt_ctx_t *c, const low_cst_t *model, const char *w) {
    low_token_t t = model->tok;
    t.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)w, .size = strlen(w) };
    t.kind = (w[0] >= '0' && w[0] <= '9') ? LOW_TOK_NUMBER : LOW_TOK_IDENT;
    t.kw = t.kind == LOW_TOK_IDENT ? low_kw_lookup(t.lex) : LOW_KW_NONE;
    t.aux = (proven_u8str_view_t){ 0 };
    low_cst_t *a = low_node(&c->p, LOW_CST_ATOM, t);
    if (a) a->synth = true;
    return a;
}
static low_cst_t *dt_deep(dt_ctx_t *c, const low_cst_t *m, proven_u32 line) {
    if (!m) return NULL;
    low_token_t t = m->tok; t.line = line;
    low_cst_t *n = low_node(&c->p, m->kind, t);
    if (!n) return NULL;
    n->closer = m->closer; n->synth = true; n->qual_mod = m->qual_mod;
    if (m->nkids) {
        low_cst_t **kk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * m->nkids, alignof(low_cst_t *)).value.ptr;
        if (!kk) return NULL;
        for (proven_size_t i = 0; i < m->nkids; i++) { kk[i] = dt_deep(c, m->kids[i], line); if (!kk[i]) return NULL; }
        (void)low_refit(&c->p, n, kk, m->nkids);
    }
    return n;
}
static low_cst_t *dt_mk(dt_ctx_t *c, low_cst_kind_t kind, const low_cst_t *model, low_cst_t **k, proven_size_t n) {
    low_cst_t *f = low_node(&c->p, kind, model->tok);
    if (!f) return NULL;
    low_cst_t **kk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n ? n : 1), alignof(low_cst_t *)).value.ptr;
    if (!kk) return NULL;
    for (proven_size_t i = 0; i < n; i++) kk[i] = k[i];
    (void)low_refit(&c->p, f, kk, n);
    f->synth = true;
    if (kind == LOW_CST_FORM) { f->closer = LOW_TOK_DOT; f->regen = true; }
    return f;
}
// k[ts..te) 타입의 0 을 out[*n..] 에 덧붙인다. 0 이 없으면 false.
static bool dt_zero(dt_ctx_t *c, low_cst_t *const *k, proven_size_t ts, proven_size_t te, const low_cst_t *model,
                    low_cst_t **out, proven_size_t cap, proven_size_t *n, int depth) {
    static const char *const INTS[] = { "u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","byte", NULL };
    if (depth > 8 || ts >= te || *n + 2 > cap || !us_atom(k[ts]) || k[ts]->tok.kind != LOW_TOK_IDENT) return false;
    proven_u8str_view_t w = k[ts]->tok.lex;
    if (te == ts + 1 && dt_in(w, INTS)) { out[(*n)++] = dt_word(c, model, "0"); return true; }
    if (te == ts + 1 && (us_eq(w, "f32") || us_eq(w, "f64"))) { out[(*n)++] = dt_word(c, model, "0.0"); return true; }
    if (te == ts + 1 && us_eq(w, "bool")) { out[(*n)++] = dt_word(c, model, "false"); return true; }
    if (us_eq(w, "option")) { out[(*n)++] = dt_word(c, model, "none"); return true; }
    proven_size_t ar = 0;
    if (te != ts + 1 || !dt_tname(c, w, &ar) || ar != 0 || !g_dt_hit_form) return false;
    const low_cst_t *df = g_dt_hit_form;
    low_kw_t dk = df->kids[0]->tok.kw;
    if (dk == LOW_KW_TYPE) {                                          // `type a <타입>` — 별칭은 그 타입의 0
        proven_size_t e = dt_type_end(c, df->kids, 2, df->nkids);
        return e != (proven_size_t)-1 && dt_zero(c, df->kids, 2, e, model, out, cap, n, depth + 1);
    }
    if (dk != LOW_KW_STRUCT) return false;                            // enum · newtype · actor — 정해진 0 이 없다
    const low_cst_t *blk = df->kids[df->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK || !blk->nkids) return false;
    low_cst_t *fields[64]; proven_size_t nf = 0;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *m = blk->kids[j];
        if (m->kind != LOW_CST_FORM || m->nkids < 2 || !us_atom(m->kids[0]) || nf >= 64) return false;
        proven_size_t e = dt_type_end(c, m->kids, 1, m->nkids);
        if (e == (proven_size_t)-1 || (us_atom(m->kids[1]) && us_eq(m->kids[1]->tok.lex, "array"))) return false;
        low_cst_t *fk[64]; proven_size_t fn_ = 0;
        fk[fn_++] = dt_deep(c, m->kids[0], model->tok.line);
        if (!fk[0]) return false;
        if (!dt_zero(c, m->kids, 1, e, model, fk, 64, &fn_, depth + 1)) return false;
        fields[nf++] = dt_mk(c, LOW_CST_FORM, model, fk, fn_);
    }
    low_cst_t *bk = dt_mk(c, LOW_CST_BLOCK, model, fields, nf);
    low_cst_t *sk[2] = { dt_deep(c, k[ts], model->tok.line), bk };
    low_cst_t *lf = dt_mk(c, LOW_CST_FORM, model, sk, 2);
    if (!bk || !lf || !sk[0]) return false;
    lf->closer = LOW_TOK_EOF;                                         // `lit S do … end` — 블록이 제 `end` 를 가져온다
    out[(*n)++] = dt_word(c, model, "lit");
    out[(*n)++] = lf;
    return true;
}
// 머리에서 결과의 이름을 뺀다 — 거절할 때도 뺀다(남겨 두면 검사기가 그 이름을 «모르는 타입» 으로 한 번 더 말한다).
static void dt_drop_out_name(dt_ctx_t *c, low_cst_t *f, proven_size_t at) {
    low_cst_t **hk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * f->nkids, alignof(low_cst_t *)).value.ptr;
    if (!hk) return;
    proven_size_t m = 0;
    for (proven_size_t q = 0; q < f->nkids; q++) if (q != at) hk[m++] = f->kids[q];
    (void)low_refit(&c->p, f, hk, m);
}

/* ══ RFC-0132 P4b — 배열을 돌려주는 op (2026-10-04, 소유자 «P4b 까지 하고 냄») ═══════════════════════════════════════════════
 * 배열에는 «값으로 돌려주기» 가 없다 — 부른 쪽이 자리를 준다(§14.2 P4b). 같은 선언 패스에서 펼친다:
 *   부름 받는 쪽  `output r array T N .`  →  마지막 입력 `input r mut slice T .` · `output slice T .` · `requires eq (len r) N .`
 *                 · 몸 첫머리 `copy r (lit array T N _ .) .`(이름 붙은 결과는 0 에서 시작한다).
 *                 이름이 없으면(`output array T N .`) 숨은 이름 `$res` 를 쓰고 0 으로 채우지 않는다.
 *                 `return <이름> .` 은 그대로 · `return g … .`(같은 모양의 배열을 내는 op)은 내 자리를 넘긴다 ·
 *                 그 밖의 `return v .` 는 `copy <자리> v .` + `return <자리> .`(블록 안에서만 — 아니면 E-RESULT-PLACE).
 *   부르는 쪽     `var|let x be array T N f a … .`  →  `var x be lit array T N _ .` + `let $pK be slice T f a … x .`
 *                 그 밖의 자리에서 배열을 내는 op 을 부르면 E-RESULT-PLACE(이름에 묶으라고 말한다).
 * 자리 매개변수의 `mut` 은 끼운 낱말(synth)이라 fn 의 순수성 검사(E-EFFECT-PURITY)가 보지 않는다 — 그 자리는 부른 쪽이 결과로
 * 받는 것이고, 돌아오기 전에는 아무도 볼 수 없다. 원소는 수만(그 밖은 E-TYPE-ARRAY — bool 은 지역 배열의 `idx` 가 수를 내는 기존 제약 때문에 뒤로). */
static dt_ctx_t *g_dt_ar;   // 지금 걷는 단위(구조체 이름을 묻는다 — dt_run 이 세운다)
static bool dt_ar_struct_name(proven_u8str_view_t w) {
    if (!g_dt_ar) return false;
    for (proven_size_t i = 0; i < g_dt_ar->ntn; i++) {
        const low_cst_t *f = g_dt_ar->tn[i].form;
        if (proven_u8str_view_eq(g_dt_ar->tn[i].name, us_bare(w)) && f && f->kind == LOW_CST_FORM && f->nkids >= 1 && us_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_STRUCT) return true;
    }
    return false;
}
static bool dt_ar_elem_ok(const low_cst_t *t) {
    // ★ 2026-10-31 (W-20261031-0048) — `bool` 도 받는다: `slice bool` 의 `idx` 가 이제 `bool` 이다(검사층의 원소 폭 칸 1).
    static const char *const OK[] = { "u8","i8","u16","i16","u32","i32","u64","i64","usize","idiff","f32","f64","bool", NULL };
    // ★ 2026-10-31 (W-20261031-0342 · 소유자 «추천대로») — **구조체 원소도 받는다**: `output r array 4 pt .`. 자리는 `mut slice pt` 이고 부르는 쪽은
    //   `lit array 4 pt _ .` 을 준다(0 으로 채운 칸들). 원소에 바이트 배치가 있어야 한다는 것은 나열 리터럴의 규칙이 그대로 본다(E-LIT-UNBUILT).
    if (us_atom(t)) return dt_in(t->tok.lex, OK) || dt_ar_struct_name(t->tok.lex);
    // ★ RFC-0155 §8-5 (2026-10-30 · W-20261030-1054) — 원소가 배열이면(`output r array 2 array 3 u8 .` 의 안쪽 꼴 `array (array u8 3) 2`)
    //   그 원소는 괄호 한 겹 안의 `array <원소> <수>` 다. 자리는 줄의 슬라이스 `mut slice (array u8 3)` 이 되고 0 채우기는 줄의 나열 펼치기가 한다.
    if (!t || t->kind != LOW_CST_GROUP || t->nkids != 1) return false;
    const low_cst_t *f = t->kids[0];
    return f && f->kind == LOW_CST_FORM && f->nkids == 3 && us_atom(f->kids[0]) && us_eq(f->kids[0]->tok.lex, "array") &&
           dt_ar_elem_ok(f->kids[1]) && us_is_int_lit(f->kids[2]);
}
// 두 원소 마디가 같은 타입을 적는가(원자는 낱말 · 괄호 마디는 겹마다).
static bool dt_ar_same(const low_cst_t *a, const low_cst_t *b) {
    if (!a || !b || a->kind != b->kind || a->nkids != b->nkids) return false;
    if (a->kind == LOW_CST_ATOM) return proven_u8str_view_eq(a->tok.lex, b->tok.lex);
    for (proven_size_t i = 0; i < a->nkids; i++) if (!dt_ar_same(a->kids[i], b->kids[i])) return false;
    return true;
}
// 이 op 머리가 배열 결과면 (이름 자리 · 원소 · 길이) 를 낸다. 이름이 없으면 *named=false.
static bool dt_ar_header(dt_ctx_t *c, const low_cst_t *f, proven_size_t *s, proven_size_t *e, bool *named) {
    low_op_header_t h = low_op_header(f);
    if (!h.form || !h.body) return false;
    *s = h.out_s; *e = h.out_e;
    low_cst_t *const *k = f->kids;
    if (h.out_e == h.out_s + 3 && us_atom(k[h.out_s]) && us_eq(k[h.out_s]->tok.lex, "array")) { *named = false; }
    else if (h.out_e == h.out_s + 4 && us_atom(k[h.out_s]) && k[h.out_s]->tok.kind == LOW_TOK_IDENT && k[h.out_s]->tok.kw == LOW_KW_NONE &&
             dt_type_end_h(c, k, h.out_s, h.out_e, true) == (proven_size_t)-1 &&
             us_atom(k[h.out_s + 1]) && us_eq(k[h.out_s + 1]->tok.lex, "array")) { *named = true; }
    else return false;
    proven_size_t t = *e - 2;
    return dt_ar_elem_ok(k[t]) && us_is_int_lit(k[t + 1]);
}
static void dt_ar_collect(dt_ctx_t *c, const low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !us_atom(f->kids[0]) ||
        (f->kids[0]->tok.kw != LOW_KW_FN && f->kids[0]->tok.kw != LOW_KW_PROC) || !us_atom(f->kids[1])) return;
    proven_size_t s, e; bool named;
    if (!dt_ar_header(c, f, &s, &e, &named)) return;
    LOW_FIT(c->ar, c->car, c->nar + 1);
    c->ar[c->nar].name = us_bare(f->kids[1]->tok.lex); c->ar[c->nar].mod = c->curmod;
    c->ar[c->nar].t = f->kids[e - 2]; c->ar[c->nar].n = f->kids[e - 1]->tok.lex; c->nar++;
}
// 원자 `a` 가 배열을 내는 op 의 이름이면 그 칸(없으면 -1). 같은 모듈 것 먼저, 아니면 하나뿐일 때.
static long dt_ar_find(dt_ctx_t *c, const low_cst_t *a) {
    if (!us_atom(a) || a->tok.kind != LOW_TOK_IDENT || a->tok.kw != LOW_KW_NONE) return -1;
    proven_u8str_view_t b = us_bare(a->tok.lex), q = us_qual(a->tok.lex);
    long hit = -1; int nhit = 0;
    for (proven_size_t i = 0; i < c->nar; i++) {
        if (!proven_u8str_view_eq(c->ar[i].name, b)) continue;
        if (q.size ? proven_u8str_view_eq(c->ar[i].mod, us_bare(q)) : proven_u8str_view_eq(c->ar[i].mod, c->curmod)) return (long)i;
        hit = (long)i; nhit++;
    }
    return nhit == 1 ? hit : -1;
}
static bool dt_ar_has_call(dt_ctx_t *c, const low_cst_t *n) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) return dt_ar_find(c, n) >= 0;
    for (proven_size_t i = 0; i < n->nkids; i++) if (dt_ar_has_call(c, n->kids[i])) return true;
    return false;
}
static low_cst_t *dt_ar_lit(dt_ctx_t *c, const low_cst_t *model, const low_cst_t *t, proven_u8str_view_t n) {
    low_cst_t *tk = dt_deep(c, t, model->tok.line); low_cst_t *nk = dt_word(c, model, "0");
    if (!tk || !nk) return NULL;
    nk->tok.lex = n;
    low_cst_t *k[5] = { dt_word(c, model, "lit"), dt_word(c, model, "array"), tk, nk, dt_word(c, model, "_") };
    for (int i = 0; i < 5; i++) if (!k[i]) return NULL;
    low_cst_t *f = dt_mk(c, LOW_CST_FORM, model, k, 5);
    if (f) f->closer = LOW_TOK_EOF;
    return f;
}
// ★ RFC-0132 P4c (소유자 2026-10-24 «P4c 부터 시작») — 이 마디가 겹침 이름(c->ovl) 가운데 하나를 언급하는가.
static bool dt_ovl_mentions(dt_ctx_t *c, const low_cst_t *n) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) {
        for (proven_size_t i = 0; i < c->novl; i++) if (proven_u8str_view_eq(n->tok.lex, c->ovl[i])) return true;
        return false;
    }
    for (proven_size_t i = 0; i < n->nkids; i++) if (dt_ovl_mentions(c, n->kids[i])) return true;
    return false;
}
// 몸 전체에서 자리와 같은 바이트를 볼 수 있는 지역을 모은다 — 초기식이나 `set` 의 오른쪽이 겹침 이름을 언급하는 묶기(흐름을 보지 않는다:
//   어느 길에서든 그럴 수 있으면 넣는다). 더 늘지 않을 때까지 되풀이한다.
static void dt_ovl_scan(dt_ctx_t *c, const low_cst_t *n, bool *grew) {
    if (!n || n->kind == LOW_CST_ATOM) return;
    if (n->kind == LOW_CST_FORM && n->nkids >= 3 && us_atom(n->kids[0]) && us_atom(n->kids[1]) &&
        (n->kids[0]->tok.kw == LOW_KW_LET || n->kids[0]->tok.kw == LOW_KW_VAR || n->kids[0]->tok.kw == LOW_KW_SET)) {
        proven_u8str_view_t nm = n->kids[1]->tok.lex;
        bool have = false;
        for (proven_size_t i = 0; i < c->novl; i++) if (proven_u8str_view_eq(nm, c->ovl[i])) have = true;
        if (!have) {
            bool m = false;
            for (proven_size_t q = 2; q < n->nkids && !m; q++) if (dt_ovl_mentions(c, n->kids[q])) m = true;
            if (m) { LOW_FIT(c->ovl, c->covl, c->novl + 1); c->ovl[c->novl++] = nm; *grew = true; }
        }
    }
    for (proven_size_t i = 0; i < n->nkids; i++) dt_ovl_scan(c, n->kids[i], grew);
}
// ★★ RFC-0015 §6.3 (2026-10-30 · W-20261030-2243) — `let x be array T N comptime f … .`(f 가 같은 모양의 배열을 낸다)는 자리를 받지 않는다:
//   `f` 는 번역할 때 돌고(low_ctfe_calls_prepare) 그 바이트가 읽기 전용 상수 풀에 들어간다(`lit array` 의 상수 꼴 ⓑ 와 같은 자리).
//   타입 `array T N` 을 `slice T` 로 적은 새 폼을 낸다 — 지역의 배열 타입은 검사기가 거절하고(E-TYPE-ARRAY) 상수 `lit array` 도 그 타입이다.
//   길이는 그 `fn` 의 자리 계약이 돌 때 잰다. 몸 안의 `let` 과 모듈 상수가 함께 쓴다. 그런 꼴이 아니면 NULL.
static low_cst_t *dt_ar_comptime_let(dt_ctx_t *c, const low_cst_t *st) {
    if (!st || st->kind != LOW_CST_FORM || st->nkids != 8 || !us_atom(st->kids[0]) || st->kids[0]->tok.kw != LOW_KW_LET || !us_atom(st->kids[1])) return NULL;
    // 몸 안에서는 `be` 가 이름 바로 뒤(dt_decl 이 옮겼다) · 모듈 맨 위에서는 타입 뒤다 — 둘 다 받고 그 차례를 지킨다
    const proven_size_t b = us_atom(st->kids[2]) && st->kids[2]->tok.kw == LOW_KW_BE ? 2 : 5, t0 = b == 2 ? 3 : 2;
    if (!us_atom(st->kids[b]) || st->kids[b]->tok.kw != LOW_KW_BE || !us_atom(st->kids[t0]) || !us_eq(st->kids[t0]->tok.lex, "array") ||
        !us_atom(st->kids[t0 + 2]) || !us_atom(st->kids[6]) || !us_eq(st->kids[6]->tok.lex, "comptime")) return NULL;
    const low_cst_t *cw = st->kids[7];   // 입력이 있으면 부르는 폼 `(f a …)` · 없으면 낱말 `f`
    while (cw && cw->kind == LOW_CST_GROUP && cw->nkids == 1) cw = cw->kids[0];
    if (cw && cw->kind == LOW_CST_FORM && cw->nkids) cw = cw->kids[0];
    long ci = dt_ar_find(c, cw);
    if (ci < 0 || !dt_ar_same(c->ar[ci].t, st->kids[t0 + 1]) || !proven_u8str_view_eq(c->ar[ci].n, st->kids[t0 + 2]->tok.lex)) return NULL;
    low_cst_t *sw = dt_word(c, st->kids[t0], "slice"), *ew = dt_deep(c, st->kids[t0 + 1], st->kids[t0]->tok.line);
    if (!sw || !ew) return NULL;
    // 입력이 없는 부름(낱말 하나)은 괄호로 닫는다 — 바꿔 적힌 `f` 는 자리 입력을 하나 더 가지므로, 열린 낱말이면 arity 정규화가 인자가
    //   모자란다고 그 구간을 평평하게 둔다(golden `nest gives up`)
    low_cst_t *cv = st->kids[7];
    if (us_atom(cv)) { low_cst_t *gk[1] = { cv }; cv = dt_mk(c, LOW_CST_GROUP, cv, gk, 1); if (!cv) return NULL; }
    low_cst_t *lk[7] = { st->kids[0], st->kids[1], st->kids[2], sw, ew, st->kids[6], cv };
    if (b == 5) { lk[2] = sw; lk[3] = ew; lk[4] = st->kids[5]; }
    return dt_mk(c, LOW_CST_FORM, st->kids[0], lk, 7);
}
// ★ RFC-0015 §6.3 — 이 문장(안쪽 블록 말고)이 `comptime <배열을 내는 op> …` 을 품는가(거절 메시지를 그 자리에 맞춘다).
static bool dt_ar_comptime_call(dt_ctx_t *c, const low_cst_t *n) {
    if (!n || n->kind == LOW_CST_ATOM || n->kind == LOW_CST_BLOCK) return false;
    for (proven_size_t i = 0; i < n->nkids; i++) {
        const low_cst_t *k = n->kids[i];
        if (us_atom(k) && us_eq(k->tok.lex, "comptime") && i + 1 < n->nkids) {
            const low_cst_t *w = n->kids[i + 1];
            while (w && w->kind == LOW_CST_GROUP && w->nkids == 1) w = w->kids[0];
            if (w && w->kind == LOW_CST_FORM && w->nkids) w = w->kids[0];
            if (dt_ar_find(c, w) >= 0) return true;
        }
        if (dt_ar_comptime_call(c, k)) return true;
    }
    return false;
}
// 몸의 블록들에서 부르는 자리를 고친다. place(배열 결과 op 안이면 내 자리의 이름 원자 · 아니면 NULL)와 그 모양.
static void dt_ar_block(dt_ctx_t *c, low_cst_t *blk, const low_cst_t *place, const low_cst_t *pt, proven_u8str_view_t pn, bool named) {
    if (!blk || blk->kind != LOW_CST_BLOCK) return;
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (blk->nkids * 2 + 1), alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    proven_size_t m = 0; bool changed = false;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        low_cst_t *st = blk->kids[i];
        bool done = false;
        // 부르는 쪽: var|let x be array T N f … .
        if (st->kind == LOW_CST_FORM && st->nkids >= 7 && us_atom(st->kids[0]) &&
            (st->kids[0]->tok.kw == LOW_KW_LET || st->kids[0]->tok.kw == LOW_KW_VAR) && us_atom(st->kids[1]) &&
            us_atom(st->kids[2]) && st->kids[2]->tok.kw == LOW_KW_BE && us_atom(st->kids[3]) && us_eq(st->kids[3]->tok.lex, "array") &&
            (us_atom(st->kids[4]) || st->kids[4]->kind == LOW_CST_GROUP) && us_atom(st->kids[5])) {
            low_cst_t *const *vk = st->kids + 6; proven_size_t vn = st->nkids - 6;
            if (vn == 1 && st->kids[6]->kind == LOW_CST_GROUP && st->kids[6]->nkids == 1 && st->kids[6]->kids[0]->kind == LOW_CST_FORM) {
                vk = st->kids[6]->kids[0]->kids; vn = st->kids[6]->kids[0]->nkids;
            }
            long ai = vn ? dt_ar_find(c, vk[0]) : -1;
            // ★ RFC-0015 §6.3 — `let x be array T N comptime f … .` 는 자리를 받지 않는다(dt_ar_comptime_let)
            if (st->kids[0]->tok.kw == LOW_KW_LET) {
                low_cst_t *s0 = dt_ar_comptime_let(c, st);
                if (s0) { nk[m++] = s0; done = changed = true; }
            }
            if (!done && ai >= 0 && dt_ar_same(c->ar[ai].t, st->kids[4]) && proven_u8str_view_eq(c->ar[ai].n, st->kids[5]->tok.lex)) {
                const low_cst_t *x = st->kids[1];
                low_cst_t *lit1 = dt_ar_lit(c, x, st->kids[4], st->kids[5]->tok.lex);
                low_cst_t *g1k[1] = { lit1 };
                low_cst_t *g1 = lit1 ? dt_mk(c, LOW_CST_GROUP, x, g1k, 1) : NULL;
                low_cst_t *k1[4] = { dt_word(c, x, "var"), dt_deep(c, x, x->tok.line), dt_word(c, x, "be"), g1 };
                low_cst_t *s1 = dt_mk(c, LOW_CST_FORM, x, k1, 4);
                char nmb[24]; low_bfmt(nmb, sizeof nmb, "$p{}", PROVEN_ARG((size_t)(++c->nplace)));
                char *nmh = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, strlen(nmb) + 1, 1).value.ptr;
                LOW_TABLE(low_cst_t *, k2, vn + 6); proven_size_t n2 = 0;
                if (nmh) memcpy(nmh, nmb, strlen(nmb) + 1);
                k2[n2++] = dt_word(c, x, "let"); k2[n2++] = nmh ? dt_word(c, x, nmh) : NULL; k2[n2++] = dt_word(c, x, "be");
                k2[n2++] = dt_word(c, x, "slice"); k2[n2++] = dt_deep(c, st->kids[4], x->tok.line);
                for (proven_size_t q = 0; q < vn; q++) k2[n2++] = vk[q];
                k2[n2++] = dt_deep(c, x, x->tok.line);
                bool ok = s1 != NULL;
                for (proven_size_t q = 0; q < n2; q++) if (!k2[q]) ok = false;
                for (int q = 0; q < 4 && ok; q++) if (!k1[q]) ok = false;
                if (ok) {
                    k1[0]->synth = true; k2[0]->synth = true;
                    nk[m++] = s1; nk[m++] = dt_mk(c, LOW_CST_FORM, x, k2, n2);
                    done = changed = true;
                }
            }
        }
        // 배열 결과 op 안의 `return …`
        if (!done && place && st->kind == LOW_CST_FORM && st->nkids >= 2 && us_atom(st->kids[0]) && st->kids[0]->tok.kw == LOW_KW_RETURN) {
            long ai = dt_ar_find(c, st->kids[1]);
            if (st->nkids == 2 && us_atom(st->kids[1]) && proven_u8str_view_eq(st->kids[1]->tok.lex, place->tok.lex)) {
                // return <자리> . — 그대로
            } else if (ai >= 0 && dt_ar_same(c->ar[ai].t, pt) && proven_u8str_view_eq(c->ar[ai].n, pn) && named &&
                       ({ bool m_ = false;
                          for (proven_size_t q = 1; q < st->nkids && !m_; q++) { if (dt_ovl_mentions(c, st->kids[q])) m_ = true; }
                          m_; })) {
                // ★ RFC-0132 P4c — 인자가 내 자리와 같은 바이트를 볼 수 있다: g 가 쓰는 동안 읽는 쪽이 새 값을 본다. 임시 자리에 받고 한 번 베낀다.
                //   var $tK be (lit array T N _) .  ·  let $pK be slice T g … $tK .  ·  copy <자리> $tK .  ·  return <자리> .
                const low_cst_t *r0 = st->kids[0];
                char tnb[24]; low_bfmt(tnb, sizeof tnb, "$t{}", PROVEN_ARG((size_t)(++c->nplace)));
                char pnb[24]; low_bfmt(pnb, sizeof pnb, "$p{}", PROVEN_ARG((size_t)(++c->nplace)));
                char *tnh = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, strlen(tnb) + 1, 1).value.ptr;
                char *pnh = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, strlen(pnb) + 1, 1).value.ptr;
                if (tnh) memcpy(tnh, tnb, strlen(tnb) + 1);
                if (pnh) memcpy(pnh, pnb, strlen(pnb) + 1);
                low_cst_t *lit1 = dt_ar_lit(c, r0, pt, pn);
                low_cst_t *g1k[1] = { lit1 };
                low_cst_t *g1 = lit1 ? dt_mk(c, LOW_CST_GROUP, r0, g1k, 1) : NULL;
                low_cst_t *k1[4] = { dt_word(c, r0, "var"), tnh ? dt_word(c, r0, tnh) : NULL, dt_word(c, r0, "be"), g1 };
                LOW_TABLE(low_cst_t *, k2, st->nkids + 6); proven_size_t n2 = 0;
                k2[n2++] = dt_word(c, r0, "let"); k2[n2++] = pnh ? dt_word(c, r0, pnh) : NULL; k2[n2++] = dt_word(c, r0, "be");
                k2[n2++] = dt_word(c, r0, "slice"); k2[n2++] = dt_deep(c, pt, r0->tok.line);
                for (proven_size_t q = 1; q < st->nkids; q++) k2[n2++] = st->kids[q];
                k2[n2++] = tnh ? dt_word(c, r0, tnh) : NULL;
                low_cst_t *k3[3] = { dt_word(c, r0, "copy"), dt_deep(c, place, r0->tok.line), tnh ? dt_word(c, r0, tnh) : NULL };
                low_cst_t *k4[2] = { dt_deep(c, r0, r0->tok.line), dt_deep(c, place, r0->tok.line) };
                bool ok = g1 != NULL;
                for (int q = 0; q < 4; q++) if (!k1[q]) ok = false;
                for (proven_size_t q = 0; q < n2; q++) if (!k2[q]) ok = false;
                for (int q = 0; q < 3; q++) if (!k3[q]) ok = false;
                if (!k4[0] || !k4[1]) ok = false;
                if (ok) {
                    k1[0]->synth = true; k2[0]->synth = true; k3[0]->synth = true;
                    low_cst_t *s1 = dt_mk(c, LOW_CST_FORM, r0, k1, 4), *s2 = dt_mk(c, LOW_CST_FORM, r0, k2, n2);
                    low_cst_t *s3 = dt_mk(c, LOW_CST_FORM, r0, k3, 3), *s4 = dt_mk(c, LOW_CST_FORM, r0, k4, 2);
                    if (s1 && s2 && s3 && s4) { nk[m++] = s1; nk[m++] = s2; nk[m++] = s3; nk[m++] = s4; done = changed = true; }
                }
                if (!done) { nk[m++] = st; done = true; }   // 짓지 못했으면 그대로 둔다 — 배타 검사(E-EXCL-INPLACE)가 막는다
            } else if (ai >= 0 && dt_ar_same(c->ar[ai].t, pt) && proven_u8str_view_eq(c->ar[ai].n, pn)) {
                low_cst_t **rk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (st->nkids + 1), alignof(low_cst_t *)).value.ptr;
                if (rk) {
                    for (proven_size_t q = 0; q < st->nkids; q++) rk[q] = st->kids[q];
                    rk[st->nkids] = dt_deep(c, place, st->kids[0]->tok.line);
                    (void)low_refit(&c->p, st, rk, st->nkids + 1);
                    st->regen = true;
                }
                nk[m++] = st; done = changed = true;
            } else if (!dt_ar_has_call(c, st)) {
                const low_cst_t *r0 = st->kids[0];
                LOW_TABLE(low_cst_t *, ck, st->nkids + 2); proven_size_t nc = 0;
                ck[nc++] = dt_word(c, r0, "copy"); ck[nc++] = dt_deep(c, place, r0->tok.line);
                for (proven_size_t q = 1; q < st->nkids; q++) ck[nc++] = st->kids[q];
                low_cst_t *rk[2] = { dt_deep(c, r0, r0->tok.line), dt_deep(c, place, r0->tok.line) };
                low_cst_t *c1 = dt_mk(c, LOW_CST_FORM, r0, ck, nc), *c2 = (rk[0] && rk[1]) ? dt_mk(c, LOW_CST_FORM, r0, rk, 2) : NULL;
                if (c1 && c2) { c1->kids[0]->synth = true; nk[m++] = c1; nk[m++] = c2; done = changed = true; }
            }
        }
        if (!done) {
            if (dt_ar_has_call(c, st) || (place && !named && st->kind == LOW_CST_FORM && 0)) {
                // 안쪽 블록은 그 블록에서 따로 고친다 — 이 문장 자신(블록 밖)의 부름만 거절한다.
                bool own = false;
                for (proven_size_t q = 0; q < st->nkids && !own; q++)
                    if (st->kids[q]->kind != LOW_CST_BLOCK && dt_ar_has_call(c, st->kids[q])) own = true;
                if (own && dt_ar_comptime_call(c, st))
                    dt_diag(c, st->kids[0], "E-RESULT-PLACE", "the answer of `comptime f …` where `f` returns an array is read-only data placed when "
                            "translating, and it is bound by `let x array <length> <type> comptime f … .` — the same length and element type as "
                            "`f`'s result — then read through `x` (RFC-0015 §6.3). A `var` cannot hold it: to change it, copy it into a `var` "
                            "made with `lit array <length> <type> _ .`");
                else if (own)
                    dt_diag(c, st->kids[0], "E-RESULT-PLACE", "an op that returns an array is called where there is no place for the result — "
                            "bind it to a name first: `var x array <length> <type> f … .` (or `return f … .` inside an op that returns the "
                            "same array). The caller gives the place; an expression has none (RFC-0132 P4b)");
            }
            nk[m++] = st;
        }
    }
    if (changed) (void)low_refit(&c->p, blk, nk, m);
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        low_cst_t *st = blk->kids[i];
        for (proven_size_t q = 0; q < st->nkids; q++) {
            low_cst_t *kq = st->kids[q];
            if (kq->kind == LOW_CST_BLOCK) dt_ar_block(c, kq, place, pt, pn, named);
            else if (kq->kind == LOW_CST_FORM)   // `else do … end` · `case … do … end` 처럼 폼에 매달린 블록
                for (proven_size_t z = 0; z < kq->nkids; z++) if (kq->kids[z]->kind == LOW_CST_BLOCK) dt_ar_block(c, kq->kids[z], place, pt, pn, named);
        }
    }
}
// ★ 마지막 그물 — 배열 결과 op 안의 모든 `return` 은 «내 자리» 를 돌려주거나 같은 모양의 배열 op 을 내 자리로 불러야 한다.
//   블록 밖의 `return`(guard 의 `else return v .`)은 위에서 고치지 못한다 — 그대로 두면 이 op 의 틀 안 바이트를 돌려준다(떠난 틀).
static void dt_ar_check_returns(dt_ctx_t *c, const low_cst_t *n, const low_cst_t *place) {
    if (!n || n->kind == LOW_CST_ATOM) return;
    if (n->kind == LOW_CST_FORM) {
        proven_size_t r = (proven_size_t)-1;
        if (n->nkids >= 1 && us_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_RETURN) r = 0;
        else if (n->nkids >= 2 && us_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_ELSE && us_atom(n->kids[1]) && n->kids[1]->tok.kw == LOW_KW_RETURN) r = 1;
        if (r != (proven_size_t)-1) {
            bool ok = false;
            if (n->nkids == r + 2 && us_atom(n->kids[r + 1]) && proven_u8str_view_eq(n->kids[r + 1]->tok.lex, place->tok.lex)) ok = true;
            else if (n->nkids >= r + 3 && dt_ar_find(c, n->kids[r + 1]) >= 0 && us_atom(n->kids[n->nkids - 1]) &&
                     proven_u8str_view_eq(n->kids[n->nkids - 1]->tok.lex, place->tok.lex)) ok = true;
            if (!ok)
                dt_diag(c, n->kids[r], "E-RESULT-PLACE", "in an op that returns an array, a `return` here must give the result's place back "
                        "(`return <name> .`) — this one is not inside a block, so the value cannot be copied into the place. Name the "
                        "result (`output r array <length> <type> .`), write into it and `return r .` (RFC-0132 P4b)");
        }
    }
    for (proven_size_t i = 0; i < n->nkids; i++) dt_ar_check_returns(c, n->kids[i], place);
}
// ★ `return (g … ) .` 은 `return g … .` 와 같은 뜻이다 — 서식기(`--fmt`)가 돌려주는 값을 괄호로 싼다. 괄호를 벗겨
//   «자리를 넘기는 return» 으로 알아보게 한다(벗기지 않으면 서식이 뜻을 바꿨다: E-RESULT-PLACE, 2026-10-05 check-fmt-roundtrip).
static void dt_ar_unwrap_returns(dt_ctx_t *c, low_cst_t *n) {
    if (!n || n->kind == LOW_CST_ATOM) return;
    if (n->kind == LOW_CST_FORM && n->nkids >= 2) {
        proven_size_t r = (proven_size_t)-1;
        if (us_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_RETURN) r = 0;
        else if (n->nkids >= 3 && us_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_ELSE && us_atom(n->kids[1]) && n->kids[1]->tok.kw == LOW_KW_RETURN) r = 1;
        if (r != (proven_size_t)-1 && n->nkids == r + 2) {
            const low_cst_t *g = n->kids[r + 1];
            if (g->kind == LOW_CST_GROUP && g->nkids == 1 && g->kids[0]->kind == LOW_CST_FORM && g->kids[0]->nkids >= 1 &&
                dt_ar_find(c, g->kids[0]->kids[0]) >= 0) {
                const low_cst_t *fm = g->kids[0];
                low_cst_t **rk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (r + 1 + fm->nkids), alignof(low_cst_t *)).value.ptr;
                if (rk) {
                    for (proven_size_t q = 0; q <= r; q++) rk[q] = n->kids[q];
                    for (proven_size_t q = 0; q < fm->nkids; q++) rk[r + 1 + q] = fm->kids[q];
                    (void)low_refit(&c->p, n, rk, r + 1 + fm->nkids);
                }
            }
        }
    }
    for (proven_size_t i = 0; i < n->nkids; i++) dt_ar_unwrap_returns(c, n->kids[i]);
}
// 부름 받는 쪽 머리 · 몸을 펼친다. 배열 결과가 아니면 부르는 자리만 고친다.
static void dt_array_result(dt_ctx_t *c, low_cst_t *f) {
    if (c->migrate) return;
    low_op_header_t h0 = low_op_header(f);
    if (!h0.form || !h0.body) return;
    proven_size_t s, e; bool named;
    if (!dt_ar_header(c, f, &s, &e, &named)) { if (c->nar) dt_ar_block(c, (low_cst_t *)h0.body, NULL, NULL, (proven_u8str_view_t){0}, false); return; }
    low_cst_t *const *k = f->kids;
    const low_cst_t *outw = k[s - 1];
    low_cst_t *tt = k[e - 2], *nn = k[e - 1];
    low_cst_t *place = named ? k[s] : dt_word(c, outw, "$res");
    if (!place) return;
    // 새 머리: [.. output 앞] input <자리> mut slice T  output slice T  [나머지 절 — requires 를 ensures/errors/tests 앞에] 몸
    low_cst_t **hk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (f->nkids + 16), alignof(low_cst_t *)).value.ptr;
    if (!hk) return;
    proven_size_t m = 0;
    for (proven_size_t q = 0; q + 1 < s; q++) hk[m++] = k[q];                  // `output` 앞까지
    low_cst_t *mutw = dt_word(c, outw, "mut");
    if (mutw) mutw->synth = true;
    hk[m++] = dt_word(c, outw, "input"); hk[m++] = dt_deep(c, place, outw->tok.line); hk[m++] = mutw;
    hk[m++] = dt_word(c, outw, "slice"); hk[m++] = dt_deep(c, tt, outw->tok.line);
    hk[m++] = k[s - 1]; hk[m++] = dt_word(c, outw, "slice"); hk[m++] = dt_deep(c, tt, outw->tok.line);
    proven_size_t body_at = f->nkids - 1, req_at = body_at;
    for (proven_size_t q = e; q < body_at; q++)
        if (us_atom(k[q]) && (us_eq(k[q]->tok.lex, "ensures") || us_eq(k[q]->tok.lex, "errors") || us_eq(k[q]->tok.lex, "tests"))) { req_at = q; break; }
    for (proven_size_t q = e; q < req_at; q++) hk[m++] = k[q];
    {   // requires eq (len <자리>) N
        low_cst_t *lk[2] = { dt_word(c, outw, "len"), dt_deep(c, place, outw->tok.line) };
        low_cst_t *lf = (lk[0] && lk[1]) ? dt_mk(c, LOW_CST_FORM, outw, lk, 2) : NULL;
        if (lf) lf->closer = LOW_TOK_EOF;
        low_cst_t *gk[1] = { lf };
        low_cst_t *gr = lf ? dt_mk(c, LOW_CST_GROUP, outw, gk, 1) : NULL;
        hk[m++] = dt_word(c, outw, "requires"); hk[m++] = dt_word(c, outw, "eq"); hk[m++] = gr; hk[m++] = dt_deep(c, nn, outw->tok.line);
    }
    for (proven_size_t q = req_at; q < f->nkids; q++) hk[m++] = k[q];
    for (proven_size_t q = 0; q < m; q++) if (!hk[q]) return;
    low_cst_t *body = (low_cst_t *)h0.body;
    const low_cst_t *tl = tt; proven_u8str_view_t nl = nn->tok.lex;
    (void)low_refit(&c->p, f, hk, m);
    // 몸: 이름 붙은 결과는 0 에서 시작한다 — copy <자리> (lit array T N _ .) .
    if (named) {
        low_cst_t *lit = dt_ar_lit(c, outw, tl, nl);
        low_cst_t *gk[1] = { lit };
        low_cst_t *gr = lit ? dt_mk(c, LOW_CST_GROUP, outw, gk, 1) : NULL;
        low_cst_t *ck[3] = { dt_word(c, outw, "copy"), dt_deep(c, place, outw->tok.line), gr };
        low_cst_t *z = (ck[0] && ck[1] && gr) ? dt_mk(c, LOW_CST_FORM, outw, ck, 3) : NULL;
        low_cst_t **bk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (body->nkids + 1), alignof(low_cst_t *)).value.ptr;
        if (!z || !bk) return;
        z->kids[0]->synth = true;
        bk[0] = z;
        for (proven_size_t q = 0; q < body->nkids; q++) bk[q + 1] = body->kids[q];
        (void)low_refit(&c->p, body, bk, body->nkids + 1);
    }
    dt_ar_unwrap_returns(c, body);
    // ★ RFC-0132 P4c — 겹침 이름: 이름 붙은 결과 자리와, 그것에서 나온 지역(이름 없는 `$res` 는 몸이 부를 수 없으니 겹칠 길이 없다)
    c->novl = 0;
    if (named) {
        LOW_FIT(c->ovl, c->covl, 1);
        c->ovl[c->novl++] = place->tok.lex;
        bool grew = true;
        for (int it = 0; grew && it < 64; it++) { grew = false; dt_ovl_scan(c, body, &grew); }
    }
    dt_ar_block(c, body, place, tl, nl, named);
    c->novl = 0;
    dt_ar_check_returns(c, body, place);
}

static void dt_named_result(dt_ctx_t *c, low_cst_t *f) {
    if (c->migrate) return;
    low_op_header_t h = low_op_header(f);
    if (!h.form || h.out_e < h.out_s + 2) return;
    const proven_size_t NO = (proven_size_t)-1;
    low_cst_t *nm = f->kids[h.out_s];
    if (!us_atom(nm) || nm->tok.kind != LOW_TOK_IDENT || nm->tok.kw != LOW_KW_NONE) return;
    if (dt_type_end_h(c, f->kids, h.out_s, h.out_e, true) != NO) return;      // 첫 낱말이 타입이다 — 이름 없는 결과(또는 검사기의 몫)
    if (dt_type_end_h(c, f->kids, h.out_s + 1, h.out_e, true) != h.out_e) return;  // 나머지가 타입 하나가 아니다 — 검사기가 말한다
    if (!h.body) {
        dt_diag(c, nm, "E-RESULT-NAMED", "a named result (`output <name> <type> .`) is a local of the op's body, starting at zero — an op "
                "without a body (an `extern`, a trait method) has nowhere to keep it. Write the type alone: `output <type> .` (RFC-0132 P4a)");
        dt_drop_out_name(c, f, h.out_s);
        return;
    }
    if (us_atom(f->kids[h.out_s + 1]) && us_eq(f->kids[h.out_s + 1]->tok.lex, "array")) {
        dt_diag(c, nm, "E-TYPE-ARRAY", "an array result (`output <name> array <length> <type> .`) takes numbers as elements and a "
                "literal length (RFC-0132 P4b) — for other elements take a `mut slice` input and fill it (with a length contract)");
        dt_drop_out_name(c, f, h.out_s);
        return;
    }
    low_cst_t *z[256]; proven_size_t nz = 0;
    if (!dt_zero(c, f->kids, h.out_s + 1, h.out_e, nm, z, 256, &nz, 0)) {
        dt_diag(c, nm, "E-RESULT-NOZERO", "a named result starts at ZERO (RFC-0132 §7 review 5) and this type has no zero — a number is 0, "
                "a `bool` false, an `option` none, a struct all its fields' zeros; a slice, `result`, `owned`, enum, newtype or generic "
                "has none. Write the type alone (`output <type> .`) and return a value");
        dt_drop_out_name(c, f, h.out_s);
        return;
    }
    // var <name> be <타입> <0> .
    LOW_TABLE(low_cst_t *, sk, 3 + h.out_e - h.out_s + nz); proven_size_t ns = 0;
    sk[ns++] = dt_word(c, nm, "var");
    sk[ns++] = dt_deep(c, nm, nm->tok.line);
    sk[ns++] = dt_word(c, nm, "be");
    for (proven_size_t q = h.out_s + 1; q < h.out_e; q++) sk[ns++] = dt_deep(c, f->kids[q], nm->tok.line);
    for (proven_size_t q = 0; q < nz; q++) sk[ns++] = z[q];
    for (proven_size_t q = 0; q < ns; q++) if (!sk[q]) return;
    low_cst_t *st = dt_mk(c, LOW_CST_FORM, nm, sk, ns);
    if (!st) return;
    st->kids[0]->synth = true;
    // 머리에서 이름을 빼고, 몸 첫머리에 끼운다
    low_cst_t *body = (low_cst_t *)h.body;
    low_cst_t **bk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (body->nkids + 1), alignof(low_cst_t *)).value.ptr;
    if (!bk) return;
    dt_drop_out_name(c, f, h.out_s);
    bk[0] = st;
    for (proven_size_t q = 0; q < body->nkids; q++) bk[q + 1] = body->kids[q];
    (void)low_refit(&c->p, body, bk, body->nkids + 1);
}

static void dt_walk(dt_ctx_t *c, low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && us_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR)) dt_decl(c, nd);
    proven_size_t save = c->ntp;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && us_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_FN || nd->kids[0]->tok.kw == LOW_KW_PROC || nd->kids[0]->tok.kw == LOW_KW_STRUCT))
        for (proven_size_t q = 0; q + 2 < nd->nkids && c->ntp < 32; q++)
            if (us_atom(nd->kids[q]) && us_eq(nd->kids[q]->tok.lex, "comptime") && us_atom(nd->kids[q + 1]) &&
                us_atom(nd->kids[q + 2]) && us_eq(nd->kids[q + 2]->tok.lex, "type"))
                c->tp[c->ntp++] = nd->kids[q + 1]->tok.lex;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && us_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_FN || nd->kids[0]->tok.kw == LOW_KW_PROC)) { dt_array_result(c, nd); dt_named_result(c, nd); }
    // ★ 시험 블록 안에서도 배열을 내는 op 을 이름에 묶어 부른다(P4b)
    if (!c->migrate && c->nar && nd->kind == LOW_CST_FORM && nd->nkids >= 2 && us_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_TEST &&
        nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK)
        dt_ar_block(c, nd->kids[nd->nkids - 1], NULL, NULL, (proven_u8str_view_t){0}, false);
    for (proven_size_t i = 0; i < nd->nkids; i++) dt_walk(c, nd->kids[i]);
    c->ntp = save;
}
static void dt_run(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool strict, bool migrate);
void low_decl_order(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool strict) {
    dt_run(pr, node_alloc, work, strict, false);
}
// `--fmt` 용 — 옛 모양을 새 모양으로 **표면에서** 옮긴다(안쪽 모양으로 바꾸는 low_decl_order 의 반대 방향).
void low_decl_migrate(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    dt_run(pr, node_alloc, work, false, true);
}
static void dt_run(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool strict, bool migrate) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    dt_ctx_t *c = (dt_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(dt_ctx_t), alignof(dt_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    c->strict = strict; c->migrate = migrate;
    g_dt_ar = c;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) c->curmod = f->kids[1]->tok.lex;
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 4 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_USE &&
            us_atom(f->kids[1])) {
            for (proven_size_t q = 2; q + 1 < f->nkids; q++)
                if (us_atom(f->kids[q]) && us_eq(f->kids[q]->tok.lex, "as") && us_atom(f->kids[q + 1])) {
                    LOW_FIT(c->al, c->cal, c->nal + 1);
                    c->al[c->nal].mod = c->curmod; c->al[c->nal].alias = f->kids[q + 1]->tok.lex;
                    c->al[c->nal].target = us_bare(f->kids[1]->tok.lex); c->nal++;
                    break;
                }
        }
        dt_collect(c, f);
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR &&
            f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            const low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j < blk->nkids; j++) dt_collect(c, blk->kids[j]);
        }
    }
    c->curmod = (proven_u8str_view_t){ 0 };
    if (!migrate)
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
                us_atom(f->kids[1])) c->curmod = f->kids[1]->tok.lex;
            dt_ar_collect(c, f);
            if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR &&
                f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
                for (proven_size_t j = 0; j < f->kids[f->nkids - 1]->nkids; j++) dt_ar_collect(c, f->kids[f->nkids - 1]->kids[j]);
        }
    c->curmod = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) c->curmod = f->kids[1]->tok.lex;
        dt_walk(c, pr->forms[i]);
        // ★ RFC-0015 §6.3 — 배열 모듈 상수 `let CRC array 256 u32 comptime crc_table . . .`(RFC-0015 §6.5 의 예) — 몸 안의 `let` 과 같은 바꿔 적기
        if (!migrate && c->nar) { low_cst_t *s0 = dt_ar_comptime_let(c, pr->forms[i]); if (s0) pr->forms[i] = s0; }
    }
    low_free(c->al); low_free(c->ar); low_free(c->ovl);
    us_scr_close(&scr);
}


// ── 타입의 끝을 묻는 문 (RFC-0144 §6-2) ─────────────────────────────────────────────────────────────
// `low_matrix.c` 는 선언 차례 패스 **앞**에서 돈다(이 패스의 배열 결과 · 이름 붙은 결과 풀이가 `array` 를 보아야 한다). 그 자리의
// 묶기는 `let <이름> be <타입> <값>` 이라 타입이 어디서 끝나는지를 알아야 값이 보인다. 그 답은 이 파일이 이미 안다.
void *low_tyctx_open(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    (void)work;
    dt_ctx_t *c = (dt_ctx_t *)node_alloc.alloc_fn(node_alloc.ctx, sizeof(dt_ctx_t), alignof(dt_ctx_t)).value.ptr;
    if (!c) return NULL;
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = node_alloc, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) c->curmod = f->kids[1]->tok.lex;
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 4 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_USE &&
            us_atom(f->kids[1])) {
            for (proven_size_t q = 2; q + 1 < f->nkids; q++)
                if (us_atom(f->kids[q]) && us_eq(f->kids[q]->tok.lex, "as") && us_atom(f->kids[q + 1])) {
                    LOW_FIT(c->al, c->cal, c->nal + 1);
                    c->al[c->nal].mod = c->curmod; c->al[c->nal].alias = f->kids[q + 1]->tok.lex;
                    c->al[c->nal].target = us_bare(f->kids[1]->tok.lex); c->nal++;
                    break;
                }
        }
        dt_collect(c, f);
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR &&
            f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            const low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j < blk->nkids; j++) dt_collect(c, blk->kids[j]);
        }
    }
    c->curmod = (proven_u8str_view_t){ 0 };
    return c;
}
void low_tyctx_form(void *x, const low_cst_t *f) {       // 맨 위 폼을 차례로 알려 준다 — 지금의 모듈을 따라간다
    dt_ctx_t *c = (dt_ctx_t *)x;
    if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
        us_atom(f->kids[1])) c->curmod = f->kids[1]->tok.lex;
}
proven_size_t low_tyctx_enter(void *x, const low_cst_t *nd) {   // op 에 들어선다 — 그 op 의 타입 매개변수가 타입 이름이 된다
    dt_ctx_t *c = (dt_ctx_t *)x;
    proven_size_t save = c->ntp;
    for (proven_size_t q = 0; q + 2 < nd->nkids && c->ntp < 32; q++)
        if (us_atom(nd->kids[q]) && us_eq(nd->kids[q]->tok.lex, "comptime") && us_atom(nd->kids[q + 1]) &&
            us_atom(nd->kids[q + 2]) && us_eq(nd->kids[q + 2]->tok.lex, "type"))
            c->tp[c->ntp++] = nd->kids[q + 1]->tok.lex;
    return save;
}
void low_tyctx_leave(void *x, proven_size_t mark) { ((dt_ctx_t *)x)->ntp = mark; }
proven_size_t low_tyctx_type_end(void *x, low_cst_t *const *k, proven_size_t i, proven_size_t end) {
    return dt_type_end_h((dt_ctx_t *)x, k, i, end, true);
}


/* ══ RFC-0135 S1 — 바인딩 `else` ══════════════════════════════════════════════════════════════════════════
 * `let n be T v . else S` 는 값 v 가 option/result 일 때 알맹이를 꺼내 n 에 묶고, 비었으면 S(반드시 벗어난다)로 간다.
 * 모든 뒤따르는 소비자(검사 · 타입 · 하강 · 두 뒤끝)가 이미 아는 모양으로 **펼친다**:
 *     let $n [using a] be <$wrapof|option> T v .        ← 숨은 임시(타입은 아래 풀이가 채운다)
 *     guard $has $n . else S                             ← guard 의 규칙(E-GUARD-FALLTHROUGH)을 그대로 받는다
 *     let|var n be T $take $n .                          ← 알맹이
 * 풀이(`low_bind_else`, 단형화 뒤)가 v 의 타입(부르는 op 의 출력 · 지역·매개변수의 선언 · send 처리기 · `alloc_bytes`)을 보고
 * `$wrapof` → option|result(+오류 타입), `$has` → is_some|is_ok, `$take` → some_value|ok_value 로 바꾼다. 알 수 없으면 거절한다.
 * 할당기 나열(`using` + `lit`)은 펼칠 때 곧바로 `option` 이다(RFC-0132 §13.7 · RFC-0135 §4.3). */
static bool be_is_else(const low_cst_t *n) {
    return n && n->kind == LOW_CST_FORM && n->nkids && us_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_ELSE;
}
static low_cst_t *be_copy(us_ctx_t *c, const low_cst_t *m) {
    low_cst_t *cp = (low_cst_t *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, sizeof(low_cst_t), alignof(low_cst_t)).value.ptr;
    if (cp) *cp = *m;
    return cp;
}
static low_cst_t *be_word(us_ctx_t *c, const low_cst_t *model, const char *w, low_kw_t kw) {
    low_cst_t *a = us_atom_like(c, model, (proven_u8str_view_t){ .ptr = (const proven_u8 *)w, .size = strlen(w) });
    if (a) { a->tok.kw = kw; a->synth = true; }
    return a;
}
static low_cst_t *be_form(us_ctx_t *c, const low_cst_t *model, low_cst_t **k, proven_size_t n) {
    low_cst_t *f = low_node(&c->p, LOW_CST_FORM, model->tok);
    if (!f) return NULL;
    low_cst_t **kk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (n ? n : 1), alignof(low_cst_t *)).value.ptr;
    if (!kk) return NULL;
    for (proven_size_t i = 0; i < n; i++) kk[i] = k[i];
    (void)low_refit(&c->p, f, kk, n);
    f->synth = true; f->closer = model->closer;
    return f;
}
static void be_expand_block(us_ctx_t *c, low_cst_t *blk) {
    bool any = false;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *f = blk->kids[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 4 && us_atom(f->kids[0]) &&
            (f->kids[0]->tok.kw == LOW_KW_LET || f->kids[0]->tok.kw == LOW_KW_VAR) && be_is_else(f->kids[f->nkids - 1])) any = true;
    }
    if (any) {
        proven_size_t cap = blk->nkids * 3;
        low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * cap, alignof(low_cst_t *)).value.ptr;
        if (!nk) return;
        proven_size_t m = 0;
        for (proven_size_t i = 0; i < blk->nkids; i++) {
            low_cst_t *f = blk->kids[i];
            bool is_bind = f->kind == LOW_CST_FORM && f->nkids >= 4 && us_atom(f->kids[0]) &&
                           (f->kids[0]->tok.kw == LOW_KW_LET || f->kids[0]->tok.kw == LOW_KW_VAR) && us_atom(f->kids[1]) &&
                           be_is_else(f->kids[f->nkids - 1]);
            proven_size_t be = 0, us = 0;
            if (is_bind) for (proven_size_t q = 2; q + 1 < f->nkids; q++) {
                if (us_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
                if (us_atom(f->kids[q]) && us_eq(f->kids[q]->tok.lex, "using")) us = q;
            }
            proven_size_t tend = us ? us : be;
            if (!is_bind || !be || tend <= 2 || be + 1 >= f->nkids - 1) {
                if (is_bind) low_pdiag(&c->p, "E-BIND-ELSE", "a binding with `else` needs a type and a value: `let n u64 find xs 3 else return 0 .` "
                                       "(RFC-0135 §4.2)", f->kids[0]->tok.line, f->kids[0]->tok.col);
                nk[m++] = f; continue;
            }
            low_cst_t *els = f->kids[f->nkids - 1];
            const low_cst_t *nm = f->kids[1];
            char *tn = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, nm->tok.lex.size + 2, 1).value.ptr;
            if (!tn) { nk[m++] = f; continue; }
            tn[0] = '$'; memcpy(tn + 1, nm->tok.lex.ptr, nm->tok.lex.size); tn[nm->tok.lex.size + 1] = 0;
            // ★★ RFC-0141 §9 (RFC-0135 D4 의 답) — `else error <이름> do … end`: 오류 값을 이름에 묶어 블록 안에서 본다.
            //   블록의 첫 문장으로 `let <이름> be <오류 타입> error_value $n .` 을 넣는다 — 타입과 꺼내는 op 은 아래 풀이가 채운다
            //   (`$errtype` · `$errtake`). 그 뒤는 보통의 `else do … end` 다(벗어나야 한다 · 이름은 블록 안에서만 산다).
            if (els->nkids == 4 && us_atom(els->kids[1]) && us_eq(els->kids[1]->tok.lex, "error") && us_atom(els->kids[2]) &&
                els->kids[3]->kind == LOW_CST_BLOCK) {
                const low_cst_t *en = els->kids[2];
                low_cst_t *lk[6] = { be_word(c, en, "let", LOW_KW_LET), be_copy(c, en), be_word(c, en, "$errtype", LOW_KW_NONE),
                                     be_word(c, en, "be", LOW_KW_BE), be_word(c, en, "$errtake", LOW_KW_NONE), be_word(c, en, tn, LOW_KW_NONE) };
                low_cst_t *lf = be_form(c, els, lk, 6);
                low_cst_t *ob = els->kids[3];
                low_cst_t *nb = be_copy(c, ob);
                low_cst_t **bk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (ob->nkids + 1), alignof(low_cst_t *)).value.ptr;
                if (lf && nb && bk) {
                    lf->synth = false; lf->closer = LOW_TOK_DOT;
                    lf->tok = lk[0]->tok;
                    bk[0] = lf;
                    for (proven_size_t q = 0; q < ob->nkids; q++) bk[q + 1] = ob->kids[q];
                    (void)low_refit(&c->p, nb, bk, ob->nkids + 1);
                    low_cst_t *ek[2] = { els->kids[0], nb };
                    low_cst_t *ne = be_form(c, els, ek, 2);
                    if (ne) els = ne;
                }
            }
            // 할당기 나열이면 임시의 타입은 곧바로 option(using 패스가 `option` 을 보고 할당 · 채우기로 바꾼다)
            bool using_lit = false, using_row = false;
            if (us && be + 2 == f->nkids - 1) {
                const low_cst_t *v = f->kids[be + 1];
                while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
                using_lit = v && v->kind == LOW_CST_FORM && v->nkids >= 3 && us_atom(v->kids[0]) && v->kids[0]->tok.kw == LOW_KW_LIT &&
                            us_atom(v->kids[1]) && (us_eq(v->kids[1]->tok.lex, "array") || us_eq(v->kids[1]->tok.lex, "slice"));
                using_row = using_lit && !us_atom(v->kids[2]);   // §13.10 — 줄의 나열: 바인딩 타입은 `[mut] slice (array T M)`
            }
            // ★ RFC-0135 S2a (D9) — 구조체도 할당기 바이트에 짓는다: `var q using al be pt lit pt do … end . else …`
            bool using_struct = false;
            if (us && !using_lit && (be + 2 == f->nkids - 1 || be + 3 == f->nkids - 1)) {
                // 값은 한 폼(`(lit pt do … end)`)이거나, 아직 묶이기 전의 두 낱말(`lit` · `pt do … end`)이다
                const low_cst_t *v = f->kids[be + 1], *sv = NULL;
                while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
                if (be + 2 == f->nkids - 1)
                    sv = v && v->kind == LOW_CST_FORM && v->nkids == 2 && us_atom(v->kids[0]) && v->kids[0]->tok.kw == LOW_KW_LIT ? v->kids[1] : NULL;
                else if (v && us_atom(v) && v->tok.kw == LOW_KW_LIT) sv = f->kids[be + 2];
                while (sv && sv->kind == LOW_CST_GROUP && sv->nkids == 1) sv = sv->kids[0];
                if (sv && sv->kind == LOW_CST_FORM && sv->nkids == 2 && us_atom(sv->kids[0]) && sv->kids[1]->kind == LOW_CST_BLOCK) {
                    using_lit = using_struct = true;
                    bool ok = tend == 3 && us_atom(f->kids[2]) && proven_u8str_view_eq(f->kids[2]->tok.lex, sv->kids[0]->tok.lex);
                    if (!ok) low_pdiag(&c->p, "E-BIND-ELSE", "a struct built in an allocator's bytes binds as that struct — write "
                                       "`<struct> lit <struct> do … end else …` (RFC-0135 §4.5)",
                                       f->kids[0]->tok.line, f->kids[0]->tok.col);
                }
            }
            if (using_lit && !using_struct && !using_row) {   // 바인딩 타입은 `[mut] slice <나열의 원소 타입>` 이어야 한다
                const low_cst_t *v = f->kids[be + 1];
                while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
                proven_size_t q = 2;
                while (q < tend && us_atom(f->kids[q]) && us_eq(f->kids[q]->tok.lex, "mut")) q++;
                bool ok = tend - q == 2 && us_atom(f->kids[q]) && us_eq(f->kids[q]->tok.lex, "slice") && us_atom(f->kids[q + 1]) &&
                          proven_u8str_view_eq(f->kids[q + 1]->tok.lex, v->kids[2]->tok.lex);
                if (!ok) low_pdiag(&c->p, "E-BIND-ELSE", "a list taken from an allocator is a slice of its element type — write "
                                   "`mut slice <element type> lit array <element type> … . else …` (RFC-0135 §4.2)",
                                   f->kids[0]->tok.line, f->kids[0]->tok.col);
            }
            LOW_TABLE(low_cst_t *, tk, f->nkids + 4); proven_size_t tnk = 0;
            // ① 임시: [let, $n, $wrapof|option, T…, (using x), be, v…]
            tk[tnk++] = be_word(c, f->kids[0], "let", LOW_KW_LET);
            tk[tnk++] = be_word(c, nm, tn, LOW_KW_NONE);
            tk[tnk++] = be_word(c, nm, using_lit ? "option" : "$wrapof", LOW_KW_NONE);
            for (proven_size_t q = 2; q < tend; q++) tk[tnk++] = be_copy(c, f->kids[q]);
            for (proven_size_t q = tend; q + 1 < f->nkids; q++) tk[tnk++] = f->kids[q];   // using x · be · 값(옮긴다 — 한 자리에만)
            low_cst_t *tmp = be_form(c, f, tk, tnk);
            // ② guard $has $n . else S
            low_cst_t *gk[4] = { be_word(c, f->kids[0], "guard", LOW_KW_GUARD), be_word(c, nm, "$has", LOW_KW_NONE),
                                 be_word(c, nm, tn, LOW_KW_NONE), els };
            low_cst_t *gd = be_form(c, f, gk, 4);
            // ③ [kw, n, T…, be, $take, $n]
            LOW_TABLE(low_cst_t *, fk, f->nkids + 4); proven_size_t fnk = 0;
            fk[fnk++] = f->kids[0]; fk[fnk++] = f->kids[1];
            for (proven_size_t q = 2; q < tend; q++) fk[fnk++] = f->kids[q];
            fk[fnk++] = be_copy(c, f->kids[be]);
            fk[fnk++] = be_word(c, nm, "$take", LOW_KW_NONE);
            fk[fnk++] = be_word(c, nm, tn, LOW_KW_NONE);
            low_cst_t *fin = be_form(c, f, fk, fnk);
            if (!tmp || !gd || !fin) { nk[m++] = f; continue; }
            fin->synth = false;          // 저자가 쓴 이름의 바인딩 — 검사는 보통 바인딩처럼 한다
            nk[m++] = tmp; nk[m++] = gd; nk[m++] = fin;
        }
        (void)low_refit(&c->p, blk, nk, m);
    }
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        low_cst_t *k = blk->kids[i];
        for (proven_size_t j = 0; j < k->nkids; j++) if (k->kids[j]->kind == LOW_CST_BLOCK) be_expand_block(c, k->kids[j]);
            else if (k->kids[j]->kind == LOW_CST_FORM)
                for (proven_size_t z = 0; z < k->kids[j]->nkids; z++) if (k->kids[j]->kids[z]->kind == LOW_CST_BLOCK) be_expand_block(c, k->kids[j]->kids[z]);
    }
}
static void be_expand_any(us_ctx_t *c, low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_BLOCK) { be_expand_block(c, nd); return; }
    for (proven_size_t i = 0; i < nd->nkids; i++) be_expand_any(c, nd->kids[i]);
}
// ══ RFC-0141 — 새 표면 → 안쪽 나무 ═══════════════════════════════════════════════════════════════════
// 파서는 새 표면 그대로 나무를 세운다(`--fmt` 이 그대로 찍는다):
//     let n u64 v .   let b use al T v …   var t keep al T v …   borrow b <값> do … end
//     repeat i T n …  range i T a b step k …  cycle i T v while c next e …  for x xs if c …
// 뒤의 단계(선언 차례 · 검사 · 타입 · 하강 — `be` 의 자리를 보는 곳만 쉰 넷이다)는 옛 안쪽 나무를 안다:
//     let n be u64 v .   let b using al be T v …(들고 나가면 `using` 원자에 is_keep)   borrow b be <값> do … end
//     for i count T n …  for i range T a b step k …  for i be T v while c next e …  for x xs where c …
// 여기서 한 번 되돌린다. 저자는 `be` 를 적을 수 없으므로(어휘에서 빠졌다) 안쪽 나무의 `be` 는 모두 이 단계가 넣은 것이다.
static void sl_insert(us_ctx_t *c, low_cst_t *nd, proven_size_t at, low_cst_t *a) {
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (nd->nkids + 1), alignof(low_cst_t *)).value.ptr;
    if (!nk || !a) return;
    proven_size_t m = 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) { if (i == at) nk[m++] = a; nk[m++] = nd->kids[i]; }
    if (at >= nd->nkids) nk[m++] = a;
    (void)low_refit(&c->p, nd, nk, m);
}
static low_cst_t *sl_word(us_ctx_t *c, const low_cst_t *model, const char *w, low_kw_t kw) {
    low_cst_t *a = us_atom_like(c, model, (proven_u8str_view_t){ .ptr = (const proven_u8 *)w, .size = strlen(w) });
    if (a) a->tok.kw = kw;
    return a;
}
static void sl_walk(us_ctx_t *c, low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && us_atom(nd->kids[0]) && nd->kids[0]->tok.kind == LOW_TOK_IDENT) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if (k == LOW_KW_LET || k == LOW_KW_VAR) {
            proven_size_t at = 2;
            if (nd->nkids > 3 && us_atom(nd->kids[2]) && nd->kids[2]->tok.kind == LOW_TOK_IDENT &&
                (nd->kids[2]->tok.kw == LOW_KW_USE || nd->kids[2]->tok.kw == LOW_KW_KEEP)) {
                low_cst_t *u = sl_word(c, nd->kids[2], "using", LOW_KW_NONE);
                if (u) { u->is_keep = nd->kids[2]->tok.kw == LOW_KW_KEEP; nd->kids[2] = u; }
                at = 4;
            }
            // 파서가 `be` 를 걸러 낸다(저자는 적을 수 없다) — 안쪽 나무의 `be` 는 모두 여기서 넣는 것이다
            if (at <= nd->nkids) sl_insert(c, nd, at, sl_word(c, nd->kids[at - 1], "be", LOW_KW_BE));
        } else if (k == LOW_KW_NONE && us_eq(nd->kids[0]->tok.lex, "borrow") && nd->nkids >= 3) {
            sl_insert(c, nd, 2, sl_word(c, nd->kids[1], "be", LOW_KW_BE));
        } else if (k == LOW_KW_FOR || k == LOW_KW_REPEAT || k == LOW_KW_RANGE || k == LOW_KW_CYCLE) {
            proven_size_t nwhile = 0, nnext = 0, nstep = 0, nif = 0;
            bool order = true;
            for (proven_size_t i = 2; i < nd->nkids; i++) {
                low_cst_t *a = nd->kids[i];
                if (!us_atom(a) || a->tok.kind != LOW_TOK_IDENT) continue;
                if (a->tok.kw == LOW_KW_IF) { nif++; nd->kids[i] = sl_word(c, a, "where", LOW_KW_NONE); }
                else if (a->tok.kw == LOW_KW_NEXT) { nnext++; if (!nwhile || nif) order = false; nd->kids[i] = sl_word(c, a, "next", LOW_KW_NONE); }
                else if (a->tok.kw == LOW_KW_STEP) { nstep++; if (nif) order = false; nd->kids[i] = sl_word(c, a, "step", LOW_KW_NONE); }
                else if (a->tok.kw == LOW_KW_WHILE) { nwhile++; if (nnext || nif) order = false; }
            }
            const char *bad = NULL;
            if (nif > 1) bad = "a loop head takes one filter — `if <condition>` right before `do`";
            else if (k == LOW_KW_CYCLE && (nwhile != 1 || nnext != 1 || nstep || !order))
                bad = "`cycle` is `cycle <name> <type> <first> while <condition> next <next value> [if <filter>] do … end` — "
                      "one `while`, then one `next`";
            else if (k == LOW_KW_RANGE && (nwhile || nnext || nstep > 1 || !order))
                bad = "`range` is `range <name> <type> <from> <to> [step <k>] [if <filter>] do … end` (both ends included)";
            else if (k == LOW_KW_REPEAT && (nwhile || nnext || nstep))
                bad = "`repeat` is `repeat <name> <type> <n> [if <filter>] do … end` — n times from 0. A stride is `range … step <k>`, "
                      "your own next value is `cycle … while … next …`";
            else if (k == LOW_KW_FOR && (nwhile || nnext || nstep))
                bad = "`for` walks the elements of a source: `for <name> [mut] <source> [if <filter>] do … end`. Counting is `repeat`, "
                      "an interval is `range`, your own next value is `cycle`";
            if (bad) low_pdiag(&c->p, "E-FOR-HEAD", bad, nd->kids[0]->tok.line, nd->kids[0]->tok.col);
            if (k != LOW_KW_FOR) {
                low_cst_t *h = sl_word(c, nd->kids[0], "for", LOW_KW_FOR);
                if (h) { nd->kids[0] = h; nd->tok = h->tok; }
                sl_insert(c, nd, 2, k == LOW_KW_REPEAT ? sl_word(c, nd->kids[1], "count", LOW_KW_NONE)
                                  : k == LOW_KW_RANGE  ? sl_word(c, nd->kids[1], "range", LOW_KW_NONE)
                                                       : sl_word(c, nd->kids[1], "be", LOW_KW_BE));
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) sl_walk(c, nd->kids[i]);
}
void low_surface_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) sl_walk(c, pr->forms[i]);
    us_scr_close(&scr);
}
static void dr_walk(us_ctx_t *c, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    // ★ 줄 타입에는 이름을 붙이지 않는다(소유자 결정 2026-10-12) — `type` · `newtype` 선언의 **맨 위**가 `slice` 면 거절한다.
    //   `array` 는 검사기가(`E-TYPE-ARRAY`), `matrix` 는 `low_matrix` 가(`E-MATRIX-USE`) 이미 거절한다. 안에 든 것(`option slice u8`)은 둔다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && us_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_TYPE || nd->kids[0]->tok.kw == LOW_KW_NEWTYPE)) {
        const low_cst_t *t = nd->kids[2];
        const low_cst_t *const *row = (const low_cst_t *const *)&nd->kids[2];
        proven_size_t n = nd->nkids - 2;
        while (t->kind == LOW_CST_GROUP && t->nkids == 1) t = t->kids[0];
        if (t->kind == LOW_CST_FORM && t->nkids) { row = (const low_cst_t *const *)t->kids; n = t->nkids; }
        proven_size_t q = 0;
        while (q < n && us_atom(row[q]) && us_eq(row[q]->tok.lex, "mut")) q++;
        if (q < n && us_atom(row[q]) && us_eq(row[q]->tok.lex, "slice"))
            low_pdiag(&c->p, "E-TYPE-ROWNAME", "a row type — `slice`, `array`, `matrix` — is not given another name: `type` and "
                      "`newtype` do not take one as the whole type. Write `slice <type>` where it is used; to give a row a name "
                      "of its own, make it a struct field (`struct name do bytes slice u8 . end .`). A row INSIDE another "
                      "type may be named (`type maybe option slice u8 .`)", row[q]->tok.line, row[q]->tok.col);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) dr_walk(c, nd->kids[i]);
}
// ★★★★★ RFC-0127 ⓒ — 권한 잎(`file_*`·`dir_*`·`path_*`·`link_type`·`net_*`)은 `call_builtin <이름> …` 뒤에서만 선다.
//   검사기·타입·하강이 이 잎들을 **머리 이름**으로 알아보므로, 여기서 `call_builtin` 원자를 한 번 벗겨 옛 나무를 넘긴다
//   (계산 잎은 하강이 이름을 푼다 — 그쪽은 IR 표에 있어 그럴 수 있다). 맨몸으로 온 이름은 `E-BUILTIN-BARE`.
//   묶기(`low_nest`) 앞이라 `--flat` 과 나무 모드가 같은 나무를 받는다. `--fmt` 은 이 길을 안 지나므로 원문을 그대로 찍는다.
static bool ch_host(const low_cst_t *n) {
    if (!us_atom(n) || n->tok.kind != LOW_TOK_IDENT) return false;
#define X(w) if (us_eq(n->tok.lex, #w)) return true;
    LOW_CALL_HOST(X)
#undef X
    return false;
}
static void ch_walk(us_ctx_t *c, low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    proven_size_t drop = 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (!ch_host(k)) continue;
        const low_cst_t *pv = i ? nd->kids[i - 1] : NULL;
        if (pv && us_atom(pv) && us_eq(pv->tok.lex, "call_builtin")) {
            // ★ 이름공간을 가른다(2026-10-09): 벗기면서 **안쪽 철자**(`@net_send`)로 바꾼다. 저자는 `@` 를 적을 수 없으므로
            //   뒤의 단계가 머리 이름으로 알아보는 것은 `call_builtin` 을 거쳐 온 것뿐이다. 맨 `net_send` 는 저자의 이름이다.
#define X(w) if (us_eq(k->tok.lex, #w)) nd->kids[i]->tok.lex = (proven_u8str_view_t){ .ptr = (const proven_byte_t *)"@" #w, .size = sizeof("@" #w) - 1 };
            LOW_CALL_HOST(X)
#undef X
            drop++;
        }
    }
    if (drop) {
        low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * nd->nkids, alignof(low_cst_t *)).value.ptr;
        if (nk) {
            proven_size_t m = 0;
            for (proven_size_t i = 0; i < nd->nkids; i++) {
                if (i + 1 < nd->nkids && us_atom(nd->kids[i + 1]) && nd->kids[i + 1]->tok.lex.size && nd->kids[i + 1]->tok.lex.ptr[0] == (proven_u8)'@' && us_atom(nd->kids[i]) && us_eq(nd->kids[i]->tok.lex, "call_builtin"))
                    continue;
                nk[m++] = nd->kids[i];
            }
            (void)low_refit(&c->p, nd, nk, m);
            if (nd->kind == LOW_CST_FORM && m) nd->tok = nd->kids[0]->tok;   // 머리 토큰도 옛 나무와 같게
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ch_walk(c, nd->kids[i]);
}
void low_call_host_strip(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) ch_walk(c, pr->forms[i]);
    us_scr_close(&scr);
}
void low_def_require(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) dr_walk(c, pr->forms[i]);
    us_scr_close(&scr);
}
static void lr_drop(us_ctx_t *c, low_cst_t *blk, proven_size_t at);
// ★★★ RFC-0150 §8-31 (소유자 2026-10-18 «열거에 폭을 적는다») — 열거 선언 안의 `layout u8 .`(u8 · u16 · u32 · u64)은 그 열거가 바이트
//   배치에 들어갈 때의 폭이다. 갈래가 아니므로 블록에서 떼어 내고 폭만 표에 적는다(뒤의 걸음은 갈래만 본다). 번호가 폭을 넘거나,
//   값을 지닌 갈래가 있거나, 줄이 둘이거나, 폭 낱말이 넷이 아니면 거절한다(`E-ENUM-LAYOUT`). `--fmt` 은 이 걸음을 거치지 않는다.
static struct { proven_u8str_view_t name; proven_u8 width; } *g_enum_layout;
static proven_size_t g_nenum_layout, g_enum_layout_cap;
proven_u8 low_enum_layout_width(proven_u8str_view_t name) {
    name = low_view_after_last(name, '.');
    for (proven_size_t i = 0; i < g_nenum_layout; i++)
        if (proven_u8str_view_eq(g_enum_layout[i].name, name)) return g_enum_layout[i].width;
    return 0;
}
void low_enum_layout(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    g_nenum_layout = 0;
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_ENUM ||
            !us_atom(f->kids[1]) || f->kids[f->nkids - 1]->kind != LOW_CST_BLOCK) continue;
        low_cst_t *blk = f->kids[f->nkids - 1];
        proven_size_t at = blk->nkids; proven_u8 width = 0; bool bad = false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *vf = blk->kids[j];
            if (vf->kind != LOW_CST_FORM || !vf->nkids || !us_atom(vf->kids[0]) || !us_eq(vf->kids[0]->tok.lex, "layout")) continue;
            if (at != blk->nkids) {
                low_pdiag(&c->p, "E-ENUM-LAYOUT", "an enum has one `layout` line", vf->kids[0]->tok.line, vf->kids[0]->tok.col);
                bad = true; break;
            }
            at = j;
            proven_u8str_view_t w = vf->nkids == 2 && us_atom(vf->kids[1]) ? vf->kids[1]->tok.lex : (proven_u8str_view_t){ 0 };
            width = us_eq(w, "u8") ? 1 : us_eq(w, "u16") ? 2 : us_eq(w, "u32") ? 4 : us_eq(w, "u64") ? 8 : 0;
            if (!width) {
                low_pdiag(&c->p, "E-ENUM-LAYOUT", "an enum's `layout` is the width its number takes in bytes: `layout u8 .`, `u16`, `u32` "
                          "or `u64` (canon 6.2.7 (2d))", vf->kids[0]->tok.line, vf->kids[0]->tok.col);
                bad = true; break;
            }
        }
        if (at == blk->nkids) continue;
        const low_cst_t *lf = blk->kids[at];
        if (!bad) {   // 번호를 세어 폭에 드는지 본다 — 첫 갈래 1, 적지 않으면 앞 + 1(정본 §6.2.7 (2c)). 값을 지닌 갈래가 있으면 폭이 뜻이 없다
            proven_u64 next = 1, maxn = 0; bool payload = false;
            for (proven_size_t j = 0; j < blk->nkids; j++) {
                const low_cst_t *vf = blk->kids[j];
                if (j == at || vf->kind != LOW_CST_FORM || !vf->nkids || !us_atom(vf->kids[0]) || vf->kids[0]->tok.kw == LOW_KW_SATISFIES) continue;
                if (vf->nkids == 2 && us_atom(vf->kids[1]) && vf->kids[1]->tok.kind == LOW_TOK_NUMBER) {
                    proven_u64 v = 0; bool okn = true;
                    for (proven_size_t q = 0; q < vf->kids[1]->tok.lex.size && okn; q++) {
                        char ch = (char)vf->kids[1]->tok.lex.ptr[q];
                        if (ch == '_') continue;
                        if (ch < '0' || ch > '9' || v > (UINT64_MAX - 9) / 10) okn = false; else v = v * 10 + (proven_u64)(ch - '0');
                    }
                    if (okn) next = v;
                } else if (vf->nkids >= 3) payload = true;
                if (next > maxn) maxn = next;
                next++;
            }
            proven_u64 lim = width == 8 ? UINT64_MAX : ((1ull << (8 * width)) - 1);
            if (payload) {
                low_pdiag(&c->p, "E-ENUM-LAYOUT", "an enum whose variants carry values has no byte layout — `layout` is for an enum of numbered "
                          "variants only (canon 6.2.7 (2d))", lf->kids[0]->tok.line, lf->kids[0]->tok.col);
            } else if (maxn > lim) {
                low_pdiag(&c->p, "E-ENUM-LAYOUT", "a variant's number does not fit the enum's `layout` width — widen the layout or renumber "
                          "(canon 6.2.7 (2d))", lf->kids[0]->tok.line, lf->kids[0]->tok.col);
            } else {
                LOW_FIT(g_enum_layout, g_enum_layout_cap, g_nenum_layout + 1);
                g_enum_layout[g_nenum_layout].name = f->kids[1]->tok.lex;
                g_enum_layout[g_nenum_layout++].width = width;
            }
        }
        // `layout` 줄은 모두 뗀다(둘째 줄이 남으면 갈래로 읽혀 엉뚱한 진단이 하나 더 붙는다) — 뒤에서부터
        for (proven_size_t j = blk->nkids; j-- > 0; ) {
            const low_cst_t *vf = blk->kids[j];
            if (vf->kind == LOW_CST_FORM && vf->nkids && us_atom(vf->kids[0]) && us_eq(vf->kids[0]->tok.lex, "layout")) lr_drop(c, blk, j);
        }
    }
    us_scr_close(&scr);
}

// ★★ RFC-0132 P3 (§5 · Q3 · MK4) — 구조체 값의 **나머지** `lit T do <칸> <값> . … _ <값> . end`: `_ <값> .` 을 선언에 있고 적지 않은
//   칸마다 `<칸> <값> .` 으로 펼친다(값을 칸마다 다시 적는 것과 같다 — 그래서 값은 이름 하나 또는 리터럴 하나만 받는다). 넣을 수
//   없는 칸(수 리터럴인데 칸이 수가 아니다)이 남으면 그 칸 이름을 대며 거절한다. 남은 칸이 없으면 `_` 가 채우는 것이 없다고 말한다.
static const low_cst_t *lr_struct_block(us_ctx_t *c, proven_u8str_view_t ty) {
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < c->p.out->nforms; i++) {
        const low_cst_t *f = c->p.out->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT &&
            us_atom(f->kids[1]) && proven_u8str_view_eq(f->kids[1]->tok.lex, ty) && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
            return f->kids[f->nkids - 1];
    }
    return NULL;
}
static bool lr_scalar_word(proven_u8str_view_t w) {
    static const char *S[] = { "u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","f32","f64","bool" };
    for (proven_size_t i = 0; i < sizeof S / sizeof S[0]; i++) if (us_eq(w, S[i])) return true;
    return false;
}
static void lr_drop(us_ctx_t *c, low_cst_t *blk, proven_size_t at) {   // 거절한 `_ <값> .` 줄은 빼 둔다(뒤 검사가 «없는 칸» 을 덧붙이지 않게)
    low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (blk->nkids ? blk->nkids : 1), alignof(low_cst_t *)).value.ptr;
    if (!nk) return;
    proven_size_t m = 0;
    for (proven_size_t i = 0; i < blk->nkids; i++) if (i != at) nk[m++] = blk->kids[i];
    (void)low_refit(&c->p, blk, nk, m);
}
static void lr_fill(us_ctx_t *c, low_cst_t *sf) {                 // sf = FORM[T, BLOCK]
    low_cst_t *blk = sf->kids[sf->nkids - 1];
    proven_size_t ri = blk->nkids;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *fl = blk->kids[i];
        if (fl->kind == LOW_CST_FORM && fl->nkids >= 2 && us_atom(fl->kids[0]) && us_eq(fl->kids[0]->tok.lex, "_")) { ri = i; break; }
    }
    if (ri == blk->nkids) return;
    low_cst_t *rf = blk->kids[ri];
    if (ri + 1 != blk->nkids) { low_pdiag(&c->p, "E-LIT-INDEX", "`_ <value> .` («every remaining field») comes LAST in a struct value (RFC-0132 §5)", rf->kids[0]->tok.line, rf->kids[0]->tok.col); lr_drop(c, blk, ri); return; }
    if (rf->nkids != 2 || !us_atom(rf->kids[1])) {
        low_pdiag(&c->p, "E-LIT-INDEX", "the value after `_` fills every remaining field, so it is written once as a name or a literal — "
                  "bind an expression to a name first (RFC-0132 §5)", rf->kids[0]->tok.line, rf->kids[0]->tok.col);
        lr_drop(c, blk, ri);
        return;
    }
    const low_cst_t *decl = us_atom(sf->kids[0]) ? lr_struct_block(c, sf->kids[0]->tok.lex) : NULL;
    if (!decl) return;                                             // 모르는 타입 — 뒤의 검사가 말한다
    const low_cst_t *v = rf->kids[1];
    bool vnum = v->tok.kind == LOW_TOK_NUMBER || v->tok.kw == LOW_KW_TRUE || v->tok.kw == LOW_KW_FALSE;
    LOW_TABLE(low_cst_t *, nk, blk->nkids + decl->nkids); proven_size_t m = 0;
    for (proven_size_t i = 0; i < ri; i++) nk[m++] = blk->kids[i];
    proven_size_t added = 0;
    for (proven_size_t j = 0; j < decl->nkids; j++) {
        const low_cst_t *df = decl->kids[j];
        if (df->kind != LOW_CST_FORM || df->nkids < 2 || !us_atom(df->kids[0])) continue;
        proven_u8str_view_t fn = df->kids[0]->tok.lex;
        if (us_eq(fn, "layout") || us_eq(fn, "align") || us_eq(fn, "mmio") || us_eq(fn, "storage") || us_eq(fn, "input") || us_eq(fn, "satisfies")) continue;
        bool listed = false;
        for (proven_size_t i = 0; i < ri; i++) {
            const low_cst_t *fl = blk->kids[i];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 1 && us_atom(fl->kids[0]) && proven_u8str_view_eq(fl->kids[0]->tok.lex, fn)) listed = true;
        }
        if (listed) continue;
        if (vnum && !(us_atom(df->kids[1]) && lr_scalar_word(df->kids[1]->tok.lex))) {
            char msg[200];
            low_bfmt(msg, sizeof msg, "`_ <value> .` cannot fill the field `{}` — the value is a number and that field is not "
                     "(RFC-0132 §5). Write that field yourself", low_sv((const char *)fn.ptr, (int)fn.size));
            char *keep = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, strlen(msg) + 1, 1).value.ptr;
            if (keep) { memcpy(keep, msg, strlen(msg) + 1); low_pdiag(&c->p, "E-TYPE-FIELD", keep, rf->kids[0]->tok.line, rf->kids[0]->tok.col); }
            lr_drop(c, blk, ri);
            return;
        }
        low_cst_t **fk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
        low_cst_t *ff = low_node(&c->p, LOW_CST_FORM, rf->tok);
        low_cst_t *a0 = us_atom_like(c, rf->kids[0], fn), *a1 = be_copy(c, v);
        if (!fk || !ff || !a0 || !a1) return;
        fk[0] = a0; fk[1] = a1; (void)low_refit(&c->p, ff, fk, 2); ff->closer = rf->closer;
        nk[m++] = ff; added++;
    }
    if (!added) { low_pdiag(&c->p, "E-LIT-COUNT", "`_ <value> .` fills no field here — every field is already written. Drop it (RFC-0132 §5)", rf->kids[0]->tok.line, rf->kids[0]->tok.col); lr_drop(c, blk, ri); return; }
    low_cst_t **keep = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * m, alignof(low_cst_t *)).value.ptr;
    if (!keep) return;
    for (proven_size_t i = 0; i < m; i++) keep[i] = nk[i];
    (void)low_refit(&c->p, blk, keep, m);
}
static void lr_walk(us_ctx_t *c, low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i + 1 < nd->nkids; i++) {
        if (!us_atom(nd->kids[i]) || nd->kids[i]->tok.kw != LOW_KW_LIT) continue;
        low_cst_t *sf = nd->kids[i + 1];
        while (sf->kind == LOW_CST_GROUP && sf->nkids == 1) sf = sf->kids[0];
        if (sf->kind == LOW_CST_FORM && sf->nkids == 2 && us_atom(sf->kids[0]) && sf->kids[1]->kind == LOW_CST_BLOCK &&
            !us_eq(sf->kids[0]->tok.lex, "array") && !us_eq(sf->kids[0]->tok.lex, "slice") && !us_eq(sf->kids[0]->tok.lex, "vec"))
            lr_fill(c, sf);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) lr_walk(c, nd->kids[i]);
}
void low_bind_else_expand(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) lr_walk(c, pr->forms[i]);        // ★ RFC-0132 P3 — 구조체 값의 나머지
    for (proven_size_t i = 0; i < pr->nforms; i++) be_expand_any(c, pr->forms[i]);
    us_scr_close(&scr);
}

/* 풀이: v 의 타입의 첫 낱말(option/result)과 result 의 오류 타입 낱말. */
static const low_cst_t *br_op_form(const low_parse_result_t *pr, proven_u8str_view_t name) {
    proven_u8str_view_t bare = us_bare(name);
    const low_cst_t *hit = NULL;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0]) || !us_atom(f->kids[1])) continue;
        low_kw_t k = f->kids[0]->tok.kw;
        if (k != LOW_KW_FN && k != LOW_KW_PROC) continue;
        if (proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return f;
        if (!hit && proven_u8str_view_eq(us_bare(f->kids[1]->tok.lex), bare)) hit = f;
    }
    return hit;
}
typedef struct { low_cst_t *const *w; proven_size_t n; } br_words_t;
static br_words_t br_out_words(const low_cst_t *opf) {
    low_op_header_t h = low_op_header(opf);
    br_words_t r = { 0 };
    if (h.out_e > h.out_s) { r.w = opf->kids + h.out_s; r.n = h.out_e - h.out_s; }
    return r;
}
static br_words_t br_local_words(const low_cst_t *op, const low_cst_t *body, proven_u8str_view_t nm) {
    br_words_t r = { 0 };
    low_op_header_t h = low_op_header(op);
    for (proven_size_t q = 0; q < h.np; q++)
        if (proven_u8str_view_eq(h.p[q].name, nm)) { r.w = op->kids + h.p[q].core; r.n = h.p[q].te - h.p[q].core; return r; }
    // 몸의 바인딩(안쪽 모양: [kw, 이름, 타입…, (using x), be, …])
    __attribute__((cleanup(low_free_at))) const low_cst_t **stack = NULL; proven_size_t sp = 0, stcap = 0;
    if (body) { LOW_FIT(stack, stcap, 1); stack[sp++] = body; }
    while (sp) {
        const low_cst_t *n = stack[--sp];
        if (n->kind == LOW_CST_FORM && n->nkids >= 3 && us_atom(n->kids[0]) &&
            (n->kids[0]->tok.kw == LOW_KW_LET || n->kids[0]->tok.kw == LOW_KW_VAR) && us_atom(n->kids[1]) &&
            proven_u8str_view_eq(n->kids[1]->tok.lex, nm)) {
            proven_size_t e = 2;
            while (e < n->nkids && !(us_atom(n->kids[e]) && (n->kids[e]->tok.kw == LOW_KW_BE || us_eq(n->kids[e]->tok.lex, "using")))) e++;
            proven_size_t s = 2;
            while (s < e && us_atom(n->kids[s]) && (us_eq(n->kids[s]->tok.lex, "mut") || us_eq(n->kids[s]->tok.lex, "owned"))) s++;
            r.w = n->kids + s; r.n = e - s; return r;
        }
        for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) { LOW_FIT(stack, stcap, sp + 1); stack[sp++] = n->kids[i]; }
    }
    return r;
}
// 타입 낱말 줄의 종류: 1 = option · 2 = result(오류 타입 낱말을 *err 에) · -1 = 둘 다 아님 · 0 = 모른다
static int br_words_kind(br_words_t w, const low_cst_t **err) {
    if (!w.n) return 0;
    const low_cst_t *w0 = w.w[0];
    while (w0 && w0->kind == LOW_CST_GROUP && w0->nkids) w0 = w0->kids[0];
    if (w0 && w0->kind == LOW_CST_FORM && w0->nkids) {                  // `(result u64 e)` 처럼 괄호로 싼 타입
        if (us_atom(w0->kids[0]) && us_eq(w0->kids[0]->tok.lex, "result") && w0->nkids >= 3) { *err = w0->kids[w0->nkids - 1]; return 2; }
        w0 = w0->kids[0];
    }
    if (!w0 || !us_atom(w0)) return 0;
    if (us_eq(w0->tok.lex, "option")) return 1;
    if (us_eq(w0->tok.lex, "result")) { *err = w.w[w.n - 1]; return 2; }
    return -1;
}
static int br_value_kind(const low_parse_result_t *pr, const low_cst_t *op, const low_cst_t *body,
                         low_cst_t *const *v, proven_size_t nv, const low_cst_t **err, br_words_t *wout) {
    if (!nv) return 0;
    const low_cst_t *h = v[0];
    low_cst_t *const *args = v + 1; proven_size_t na = nv - 1;
    while (nv == 1 && h && h->kind == LOW_CST_GROUP && h->nkids == 1) h = h->kids[0];
    if (nv == 1 && h && h->kind == LOW_CST_FORM && h->nkids) { args = h->kids + 1; na = h->nkids - 1; h = h->kids[0]; }
    if (!h || !us_atom(h)) return 0;
    if (na == 0 && h->tok.kind == LOW_TOK_IDENT) {                       // 이름 하나 — 매개변수·지역의 선언
        br_words_t lw = br_local_words(op, body, h->tok.lex);
        int k = br_words_kind(lw, err);
        if (k) { *wout = lw; return k; }
    }
    if (h->tok.kind == LOW_TOK_NUMBER || h->tok.kind == LOW_TOK_STRING) return -1;
    if (us_eq(h->tok.lex, "alloc_bytes")) return 1;                      // option mut slice u8
    if (us_eq(h->tok.lex, "send") && na >= 2 && us_atom(args[0]) && us_atom(args[1])) {   // send <actor> <처리기> …
        br_words_t at = br_local_words(op, body, args[0]->tok.lex);
        if (!at.n || !us_atom(at.w[0])) return 0;
        proven_u8str_view_t an = us_bare(at.w[0]->tok.lex);
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_ACTOR ||
                !us_atom(f->kids[1]) || !proven_u8str_view_eq(us_bare(f->kids[1]->tok.lex), an)) continue;
            const low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; blk->kind == LOW_CST_BLOCK && j < blk->nkids; j++) {
                const low_cst_t *hf = blk->kids[j];
                if (hf->kind == LOW_CST_FORM && hf->nkids >= 3 && us_atom(hf->kids[1]) &&
                    proven_u8str_view_eq(hf->kids[1]->tok.lex, args[1]->tok.lex)) { *wout = br_out_words(hf); return br_words_kind(*wout, err); }
            }
        }
        return 0;
    }
    const low_cst_t *opf = br_op_form(pr, h->tok.lex);
    if (opf) { *wout = br_out_words(opf); return br_words_kind(*wout, err); }
    // 내장 op 가운데 비어 있을 수 있는 값을 내는 것은 위의 것뿐이다 — 나머지 내장은 option/result 가 아니다
    if (low_ir_is_builtin_name(h->tok.lex) && !us_eq(h->tok.lex, "try_view") && !us_eq(h->tok.lex, "pop")) return -1;
    return 0;
}
// 타입 낱말 줄을 펼쳐 낱말 목록으로(괄호 한 겹은 벗긴다 · 앞의 `mut` 는 뺀다 — `mut slice` 를 `slice` 로 받아도 된다)
static proven_size_t br_flat(low_cst_t *const *w, proven_size_t n, proven_u8str_view_t *out, proven_size_t cap) {
    proven_size_t m = 0;
    for (proven_size_t i = 0; i < n && m < cap; i++) {
        const low_cst_t *x = w[i];
        if (x->kind == LOW_CST_GROUP || x->kind == LOW_CST_FORM) { m += br_flat(x->kids, x->nkids, out + m, cap - m); continue; }
        if (us_atom(x)) out[m++] = us_bare(x->tok.lex);
    }
    return m;
}
// 값 타입 W(option P / result P E)의 알맹이 P 와 바인딩 타입 T 가 같은가. 모르면 참(묻지 않는다).
static bool br_payload_ok(br_words_t w, int kind, low_cst_t *const *t, proven_size_t nt) {
    if (!w.n) return true;
    proven_u8str_view_t a[64], b[64];
    proven_size_t na = br_flat(w.w, w.n, a, 64), nb = br_flat(t, nt, b, 64);
    if (na < 2) return true;
    proven_size_t s0 = 1, e0 = kind == 2 ? na - 1 : na;               // [option|result] P… [E]
    while (s0 < e0 && low_view_eq_cstr(a[s0], "mut")) s0++;
    proven_size_t s1 = 0;
    while (s1 < nb && low_view_eq_cstr(b[s1], "mut")) s1++;
    if (e0 - s0 != nb - s1) return false;
    for (proven_size_t i = 0; i < e0 - s0; i++) if (!proven_u8str_view_eq(a[s0 + i], b[s1 + i])) return false;
    return true;
}
typedef struct { proven_u8str_view_t name; int kind; const low_cst_t *err; } br_tmp_t;   // kind 1 = option · 2 = result(+오류 타입 낱말)
// ★ 바인딩 else 가 옮겨 적는 오류 타입 낱말은 **부른 op 의 모듈**에서 온다. 그 모듈이 부르는 쪽과 다르면 맨이름으로 옮기면
//   부르는 쪽이 남의 이름을 맨이름으로 쓰는 꼴이 된다(E-VISIBILITY — 벤치 탐침 crypto_probe 가 드러냈다). 선언한 모듈을 찾아
//   `<모듈>.<이름>` 으로 적는다 — 사람이 적을 철자와 같다.
static proven_u8str_view_t g_br_curmod;
static bool br_holds(const low_cst_t *f, const low_cst_t *x) {   // 머리(몸 밖)에 그 노드가 있나 · actor 면 처리기 머리까지
    if (!f) return false;
    if (f == x) return true;
    if (f->kind == LOW_CST_ATOM) return false;
    for (proven_size_t i = 0; i < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_BLOCK && i + 1 == f->nkids && f->kind == LOW_CST_FORM && us_atom(f->kids[0]) &&
            f->kids[0]->tok.kw != LOW_KW_ACTOR) continue;                 // op 몸은 보지 않는다
        if (br_holds(k, x)) return true;
    }
    return false;
}
static const low_cst_t *br_qualify(us_ctx_t *c, const low_cst_t *err) {
    if (!us_atom(err)) return err;
    proven_u8str_view_t w = err->tok.lex;
    for (proven_size_t i = 0; i < w.size; i++) if (w.ptr[i] == '.') return err;
    proven_u8str_view_t mod = { 0 }, decl = { 0 };
    // ① 이 낱말은 부른 op 의 머리(출력 절)에서 온 노드다 — 그 폼의 모듈이 곧 답이다
    for (proven_size_t i = 0; i < c->p.out->nforms; i++) {
        const low_cst_t *f = c->p.out->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !us_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw == LOW_KW_MODULE && us_atom(f->kids[1])) { mod = f->kids[1]->tok.lex; continue; }
        if (br_holds(f, err)) {
            if (!mod.size || proven_u8str_view_eq(mod, g_br_curmod)) return err;
            decl = mod;
            goto qualify;
        }
    }
    // ② 못 찾으면 그 이름을 선언한 모듈(제 모듈에 있으면 맨이름 그대로)
    mod = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < c->p.out->nforms; i++) {
        const low_cst_t *f = c->p.out->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !us_atom(f->kids[0]) || !us_atom(f->kids[1])) continue;
        low_kw_t k = f->kids[0]->tok.kw;
        if (k == LOW_KW_MODULE) { mod = f->kids[1]->tok.lex; continue; }
        if ((k == LOW_KW_ENUM || k == LOW_KW_STRUCT || us_eq(f->kids[0]->tok.lex, "type") || us_eq(f->kids[0]->tok.lex, "newtype")) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, w)) { decl = mod; if (proven_u8str_view_eq(mod, g_br_curmod)) return err; }
    }
    if (!decl.size || proven_u8str_view_eq(decl, g_br_curmod)) return err;
qualify:;
    char *q = (char *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, decl.size + w.size + 2, 1).value.ptr;
    if (!q) return err;
    memcpy(q, decl.ptr, decl.size); q[decl.size] = '.'; memcpy(q + decl.size + 1, w.ptr, w.size); q[decl.size + w.size + 1] = 0;
    low_cst_t *a = us_atom_like(c, err, (proven_u8str_view_t){ .ptr = (const proven_u8 *)q, .size = decl.size + w.size + 1 });
    return a ? a : err;
}
static const low_cst_t *br_last_err = NULL;   // 방금 푼 `$wrapof` 의 오류 타입 낱말(RFC-0141 §9 — `else error <이름>` 이 쓴다)
static void br_walk(us_ctx_t *c, const low_cst_t *op, low_cst_t *body, low_cst_t *nd, br_tmp_t *t, proven_size_t *nt) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && us_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LET &&
        us_atom(nd->kids[1]) && nd->kids[1]->tok.lex.size > 1 && nd->kids[1]->tok.lex.ptr[0] == '$' && us_atom(nd->kids[2])) {
        int kind = 0;
        if (us_eq(nd->kids[2]->tok.lex, "option")) kind = 1;
        else if (us_eq(nd->kids[2]->tok.lex, "$wrapof")) {
            proven_size_t be = 0;
            for (proven_size_t q = 3; q < nd->nkids; q++) if (us_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
            const low_cst_t *err = NULL; br_words_t vw = { 0 };
            kind = be ? br_value_kind(c->p.out, op, body, nd->kids + be + 1, nd->nkids - be - 1, &err, &vw) : 0;
            proven_size_t tend = 3;
            while (tend < nd->nkids && !(us_atom(nd->kids[tend]) && (nd->kids[tend]->tok.kw == LOW_KW_BE || us_eq(nd->kids[tend]->tok.lex, "using")))) tend++;
            if (kind > 0 && !br_payload_ok(vw, kind, nd->kids + 3, tend - 3))
                low_pdiag(&c->p, "E-BIND-ELSE", "the value holds a different type than this binding takes — the type written in the binding "
                          "is what comes OUT of the option/result, and it must be that content's type (RFC-0135 §4.2)",
                          nd->kids[0]->tok.line, nd->kids[0]->tok.col);
            if (kind <= 0) {
                low_pdiag(&c->p, "E-BIND-ELSE", kind < 0
                    ? "`else` on a binding takes a value that can be empty — an `option` or a `result`. This value is neither: "
                      "bind it plainly, without `else` (RFC-0135 §4.2)"
                    : "cannot tell here whether this value is an `option` or a `result` — `else` works on calls, names and "
                      "`send`; bind the value with its type first (`let r option u64 … .`) and `guard` it (RFC-0135 §4.2)",
                    nd->kids[0]->tok.line, nd->kids[0]->tok.col);
                kind = 1;
            }
            nd->kids[2]->tok.lex = kind == 2 ? (proven_u8str_view_t){ .ptr = (const proven_u8 *)"result", .size = 6 }
                                             : (proven_u8str_view_t){ .ptr = (const proven_u8 *)"option", .size = 6 };
            if (kind == 2 && err) err = br_qualify(c, err);              // ★ 남의 모듈의 오류 타입이면 `<모듈>.<이름>` 으로 적는다
            br_last_err = kind == 2 ? err : NULL;
            if (kind == 2 && err) {                                      // 오류 타입 낱말을 T 뒤(using/be 앞)에 끼운다
                proven_size_t at = 3;
                while (at < nd->nkids && !(us_atom(nd->kids[at]) && (nd->kids[at]->tok.kw == LOW_KW_BE || us_eq(nd->kids[at]->tok.lex, "using")))) at++;
                low_cst_t **nk = (low_cst_t **)c->p.work.alloc_fn(c->p.work.ctx, sizeof(low_cst_t *) * (nd->nkids + 1), alignof(low_cst_t *)).value.ptr;
                if (nk) {
                    proven_size_t m = 0;
                    for (proven_size_t q = 0; q < nd->nkids; q++) { if (q == at) nk[m++] = be_copy(c, err); nk[m++] = nd->kids[q]; }
                    (void)low_refit(&c->p, nd, nk, m);
                }
            }
        }
        if (kind && *nt < 256) { t[*nt].name = nd->kids[1]->tok.lex; t[*nt].kind = kind; t[*nt].err = kind == 2 ? br_last_err : NULL; (*nt)++; }
    }
    // ★ RFC-0141 §9 — `else error <이름>` 이 넣은 `let <이름> be $errtype $errtake $n .`: 오류 타입을 채운다. option 에는 받을 오류가 없다.
    if (nd->kind == LOW_CST_FORM && nd->nkids == 6 && us_atom(nd->kids[2]) && us_eq(nd->kids[2]->tok.lex, "$errtype") && us_atom(nd->kids[5])) {
        const low_cst_t *err = NULL; int kind = 0;
        for (proven_size_t z = *nt; z-- > 0; ) if (proven_u8str_view_eq(t[z].name, nd->kids[5]->tok.lex)) { kind = t[z].kind; err = t[z].err; break; }
        if (kind == 2 && err) nd->kids[2] = be_copy(c, err);
        else {
            if (kind) low_pdiag(&c->p, "E-BIND-ELSE", "`else error <name>` reads the error of a `result` — this value is an `option`, which has no "
                                "error to bind. Write `else do … end` or `else <escape> .` (RFC-0141 §9)",
                                nd->kids[1]->tok.line, nd->kids[1]->tok.col);
            nd->kids[2]->tok.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)"u64", .size = 3 };
        }
        nd->kids[4]->tok.lex = kind == 2 ? (proven_u8str_view_t){ .ptr = (const proven_u8 *)"error_value", .size = 11 }
                                         : (proven_u8str_view_t){ .ptr = (const proven_u8 *)"some_value", .size = 10 };
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        low_cst_t *k = nd->kids[i];
        if (us_atom(k) && (us_eq(k->tok.lex, "$has") || us_eq(k->tok.lex, "$take")) && i + 1 < nd->nkids && us_atom(nd->kids[i + 1])) {
            int kind = 1;
            for (proven_size_t z = *nt; z-- > 0; ) if (proven_u8str_view_eq(t[z].name, nd->kids[i + 1]->tok.lex)) { kind = t[z].kind; break; }
            bool has = us_eq(k->tok.lex, "$has");
            const char *w = has ? (kind == 2 ? "is_ok" : "is_some") : (kind == 2 ? "ok_value" : "some_value");
            k->tok.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)w, .size = strlen(w) };
            continue;
        }
        br_walk(c, op, body, k, t, nt);
    }
}
void low_bind_else(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    static br_tmp_t t[256];
    g_br_curmod = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE &&
            us_atom(f->kids[1])) { g_br_curmod = f->kids[1]->tok.lex; continue; }
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !us_atom(f->kids[0])) continue;
        low_kw_t k = f->kids[0]->tok.kw;
        if (k == LOW_KW_FN || k == LOW_KW_PROC) {
            proven_size_t nt = 0;
            low_cst_t *body = f->kids[f->nkids - 1];
            if (body->kind == LOW_CST_BLOCK) br_walk(c, f, body, body, t, &nt);
        } else if (k == LOW_KW_ACTOR && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j < blk->nkids; j++) {
                low_cst_t *hf = blk->kids[j];
                if (hf->kind == LOW_CST_FORM && hf->nkids >= 3 && hf->kids[hf->nkids - 1]->kind == LOW_CST_BLOCK) {
                    proven_size_t nt = 0; br_walk(c, hf, hf->kids[hf->nkids - 1], hf->kids[hf->nkids - 1], t, &nt);
                }
            }
        }
    }
    us_scr_close(&scr);
}

// ══ RFC-0121 P3·P4 — 캡처 없는 **로컬 op** ═══════════════════════════════════════════════════════════
//   op 의 몸 바로 아래에 적은 `fn`/`proc` 선언은 그 op 안에서만 보이는 op 이다. 바깥의 인자·지역·region·빌림·cap 을
//   **몰래 읽지 않는다** — 그래서 실행 캡처가 없고, 모듈 자리로 끌어올려도 뜻이 같다. 이 패스가 그 끌어올림이다:
//   이름을 `<바깥>::<로컬>` 로 바꾸고(밖에서는 적을 수 없는 이름 — `:` 는 이름 글자가 아니다), 바깥 op 의 몸과 형제 로컬의
//   몸에서 그 이름을 가리키는 낱말을 함께 바꾼 뒤, 선언을 바깥 op **바로 뒤** 최상위 폼으로 옮긴다(자리가 곧 모듈 소속).
//   뒤의 모든 층(이름 찾기 · 효과 · 계약 · 단형화 · IR · VM · C)은 보통 op 으로 본다 — 지역 정의 목록이 하나다(§6.7).
typedef struct { proven_u8str_view_t *v; proven_size_t n, cap; } ll_names_t;
static void ll_free(ll_names_t *s) { low_free(s->v); }
#define LL_NAMES(name) __attribute__((cleanup(ll_free))) ll_names_t name = { 0 }
static void ll_add(ll_names_t *s, proven_u8str_view_t v) { if (!v.size) return; LOW_FIT(s->v, s->cap, s->n + 1); s->v[s->n++] = v; }
static bool ll_has(const ll_names_t *s, proven_u8str_view_t v) {
    for (proven_size_t i = 0; i < s->n; i++) if (proven_u8str_view_eq(s->v[i], v)) return true;
    return false;
}
static bool ll_is_opdecl(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) &&
           (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC);
}
// 이 나무가 묶는 이름 — let/var · for 의 이름 · region · borrow (로컬 선언의 몸은 건너뛴다: 그 이름은 그 op 의 것이다)
static void ll_binds(const low_cst_t *nd, ll_names_t *s, bool skip_locals) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (skip_locals && ll_is_opdecl(nd)) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && us_atom(nd->kids[0]) && us_atom(nd->kids[1])) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if (k == LOW_KW_LET || k == LOW_KW_VAR || k == LOW_KW_FOR ||
            (k == LOW_KW_NONE && (us_eq(nd->kids[0]->tok.lex, "region") || us_eq(nd->kids[0]->tok.lex, "borrow"))))
            ll_add(s, nd->kids[1]->tok.lex);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ll_binds(nd->kids[i], s, skip_locals);
}
static void ll_params(const low_cst_t *opf, ll_names_t *s) {
    low_op_header_t h = low_op_header(opf);
    for (proven_size_t i = 0; i < h.np; i++) ll_add(s, h.p[i].name);
}
// 칸 이름 자리인가 — `field <값> <칸>…` 의 칸들, `lit T do <칸> <값> . … end` 의 칸 이름. 이름 바꾸기·캡처 검사가 건너뛴다.
static void ll_walk_names(us_ctx_t *c, low_cst_t *nd, proven_u8str_view_t from, proven_u8str_view_t to,
                          const ll_names_t *outer, const ll_names_t *own, bool rename, bool lit_block) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE) return;
        if (rename) { if (proven_u8str_view_eq(nd->tok.lex, from)) nd->tok.lex = to; return; }
        if (ll_has(outer, nd->tok.lex) && !ll_has(own, nd->tok.lex)) {
            low_pdiag(&c->p, "E-LOCAL-CAPTURE",
                      "a local op does not see the enclosing op's parameters, locals, regions or borrows — it is an ordinary op "
                      "declared close to its use, with no hidden capture. Pass the value in as an input (RFC-0121 §6.6)",
                      nd->tok.line, nd->tok.col);
        }
        return;
    }
    bool fieldf = nd->kind == LOW_CST_FORM && nd->nkids >= 1 && us_atom(nd->kids[0]) && us_eq(nd->kids[0]->tok.lex, "field");
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        low_cst_t *k = nd->kids[i];
        if (fieldf && i >= 2) continue;                                   // 칸 이름
        if (lit_block && nd->kind == LOW_CST_FORM && i == 0) continue;    // `lit T do <칸> <값> . end` 의 칸
        bool next_lit = k && k->kind == LOW_CST_BLOCK && i >= 2 && us_atom(nd->kids[i - 2]) && nd->kids[i - 2]->tok.kw == LOW_KW_LIT;
        if (next_lit) { for (proven_size_t q = 0; q < k->nkids; q++) ll_walk_names(c, k->kids[q], from, to, outer, own, rename, true); continue; }
        ll_walk_names(c, k, from, to, outer, own, rename, false);
    }
}
// 몸 안의 자리 아닌 선언 — if/while/블록 안 · 로컬 op 안 · fn/proc 이 아닌 선언
static void ll_misplaced(us_ctx_t *c, const low_cst_t *nd, bool top) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids && us_atom(nd->kids[0])) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if ((k == LOW_KW_FN || k == LOW_KW_PROC) && !top)
            low_pdiag(&c->p, "E-LOCAL-PLACE", "a local op is declared DIRECTLY in its owner's body — not inside an `if`, a loop, "
                      "a block, or another local op (RFC-0121 §6.5)", nd->kids[0]->tok.line, nd->kids[0]->tok.col);
        else if (k == LOW_KW_STRUCT || k == LOW_KW_ENUM || k == LOW_KW_TYPE || k == LOW_KW_NEWTYPE || k == LOW_KW_ACTOR ||
                 k == LOW_KW_TRAIT || k == LOW_KW_TEST || k == LOW_KW_MODULE || k == LOW_KW_CONTRACT)
            low_pdiag(&c->p, "E-LOCAL-PLACE", "only `fn` and `proc` may be declared inside an op's body — types, actors, traits, "
                      "tests and modules are declared at the top level (RFC-0121 §6.6)", nd->kids[0]->tok.line, nd->kids[0]->tok.col);
        else if ((k == LOW_KW_EXPORT || k == LOW_KW_UNSAFE || k == LOW_KW_EXTERN) && nd->nkids >= 2 && ll_is_opdecl(nd->kids[1]))
            low_pdiag(&c->p, "E-LOCAL-EXPORT", "a local op is never exported, `extern` or `unsafe` — it is visible only inside its "
                      "owner. Declare it at the top level to share it (RFC-0121 §6.6)", nd->kids[0]->tok.line, nd->kids[0]->tok.col);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ll_misplaced(c, nd->kids[i], false);
}
// 한 op 의 로컬을 끌어올린다. out 에 끌어올린 폼을 쌓는다.
static void ll_lift_op(us_ctx_t *c, low_cst_t *opf, proven_u8str_view_t owner, const ll_names_t *modnames,
                       low_cst_t **out, proven_size_t *nout, proven_size_t cap) {
    if (!opf || opf->kind != LOW_CST_FORM || opf->nkids < 3) return;
    low_cst_t *blk = opf->kids[opf->nkids - 1];
    if (!blk || blk->kind != LOW_CST_BLOCK) return;
    bool any = false;
    for (proven_size_t i = 0; i < blk->nkids; i++) if (ll_is_opdecl(blk->kids[i])) any = true;
    if (!any) return;
    LL_NAMES(outer);
    ll_params(opf, &outer);
    ll_binds(blk, &outer, true);
    LL_NAMES(locs);
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        low_cst_t *lf = blk->kids[i];
        if (!ll_is_opdecl(lf) || !us_atom(lf->kids[1])) continue;
        proven_u8str_view_t nm = lf->kids[1]->tok.lex;
        proven_u32 ln = lf->kids[1]->tok.line, col = lf->kids[1]->tok.col;
        if (ll_has(&locs, nm))
            low_pdiag(&c->p, "E-NAME-DUP", "two local ops of one owner share a name (RFC-0121 §6.5)", ln, col);
        else if (proven_u8str_view_eq(nm, owner) || ll_has(&outer, nm) || ll_has(modnames, nm))
            low_pdiag(&c->p, "E-NAME-SHADOW", "a local op's name may not hide its owner, the owner's parameters or locals, or a "
                      "name the module already has (RFC-0121 §6.5 — the first edition refuses every shadowing)", ln, col);
        else if (low_ir_is_builtin_name(nm))
            low_pdiag(&c->p, "E-NAME-BUILTIN", "a local op may not take the name of a core op — every use of that word in the "
                      "owner would change meaning", ln, col);
        ll_add(&locs, nm);
        // 캡처: 로컬의 머리 절과 몸에서 바깥 이름을 보는가(자기 매개변수·지역은 제외)
        LL_NAMES(own);
        ll_params(lf, &own);
        ll_binds(lf, &own, false);
        for (proven_size_t q = 2; q < lf->nkids; q++) ll_walk_names(c, lf->kids[q], nm, nm, &outer, &own, false, false);
    }
    // 이름 바꾸기: `<바깥>::<로컬>` — 바깥 몸 전체(형제 로컬의 몸 포함)
    for (proven_size_t li = 0; li < locs.n; li++) {
        proven_u8str_view_t nm = locs.v[li];
        proven_size_t sz = owner.size + 2 + nm.size;
        proven_u8 *buf = (proven_u8 *)c->p.node_alloc.alloc_fn(c->p.node_alloc.ctx, sz, 1).value.ptr;
        if (!buf) return;
        memcpy(buf, owner.ptr, owner.size); buf[owner.size] = ':'; buf[owner.size + 1] = ':'; memcpy(buf + owner.size + 2, nm.ptr, nm.size);
        proven_u8str_view_t to = { .ptr = buf, .size = sz };
        for (proven_size_t i = 0; i < blk->nkids; i++) {
            low_cst_t *s = blk->kids[i];
            if (ll_is_opdecl(s) && us_atom(s->kids[1]) && proven_u8str_view_eq(s->kids[1]->tok.lex, nm)) { s->kids[1]->tok.lex = to; }
            ll_walk_names(c, s, nm, to, NULL, NULL, true, false);
        }
    }
    // 옮기기: 몸에서 빼고 out 에 쌓는다
    proven_size_t m = 0;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        low_cst_t *s = blk->kids[i];
        if (ll_is_opdecl(s) && *nout < cap) { s->col = 1; out[(*nout)++] = s; continue; }   // 최상위 자리 — W-COL0 이 보는 열
        blk->kids[m++] = s;
    }
    blk->nkids = m;
}
void low_local_lift(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, proven_size_t *nforms0) {
    us_scr_t scr; proven_allocator_t sw = us_scr_open(&scr, work);
    us_ctx_t *c = (us_ctx_t *)sw.alloc_fn(sw.ctx, sizeof(us_ctx_t), alignof(us_ctx_t)).value.ptr;
    if (!c) { us_scr_close(&scr); return; }
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = sw, .out = pr };
    // ★ 자리 아닌 선언은 로컬이 하나도 없는 op 에서도 말한다(if 안의 fn · 몸 안의 타입 선언).
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        LOW_TABLE(const low_cst_t *, ops, f->nkids ? f->kids[f->nkids - 1]->nkids + 1 : 1); proven_size_t no = 0;
        if (ll_is_opdecl(f)) ops[no++] = f;
        else if (f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR) {
            const low_cst_t *ab = f->kids[f->nkids - 1];
            for (proven_size_t q = 0; ab && ab->kind == LOW_CST_BLOCK && q < ab->nkids; q++) if (ll_is_opdecl(ab->kids[q])) ops[no++] = ab->kids[q];
        }
        for (proven_size_t o = 0; o < no; o++) {
            const low_cst_t *blk = ops[o]->kids[ops[o]->nkids - 1];
            if (!blk || blk->kind != LOW_CST_BLOCK) continue;
            for (proven_size_t q = 0; q < blk->nkids; q++) {
                const low_cst_t *s = blk->kids[q];
                if (ll_is_opdecl(s)) { const low_cst_t *lb = s->kids[s->nkids - 1];
                    if (lb && lb->kind == LOW_CST_BLOCK) for (proven_size_t z = 0; z < lb->nkids; z++) ll_misplaced(c, lb->kids[z], false); }
                else ll_misplaced(c, s, true);
            }
        }
    }
    bool any = false;
    for (proven_size_t i = 0; i < pr->nforms && !any; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!ll_is_opdecl(f) && !(f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR)) continue;
        const low_cst_t *b = f->kids[f->nkids - 1];
        if (!b || b->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < b->nkids && !any; q++) {
            const low_cst_t *s = b->kids[q];
            if (ll_is_opdecl(f)) { if (ll_is_opdecl(s) || (s->kind == LOW_CST_FORM && s->nkids && us_atom(s->kids[0]) &&
                                   (s->kids[0]->tok.kw == LOW_KW_EXPORT || s->kids[0]->tok.kw == LOW_KW_UNSAFE || s->kids[0]->tok.kw == LOW_KW_EXTERN))) any = true; }
            else if (ll_is_opdecl(s)) { const low_cst_t *hb = s->kids[s->nkids - 1];
                for (proven_size_t z = 0; hb && hb->kind == LOW_CST_BLOCK && z < hb->nkids; z++) if (ll_is_opdecl(hb->kids[z])) any = true; }
        }
    }
    if (!any) { us_scr_close(&scr); return; }   // ★ 로컬이 없으면 폼 배열을 건드리지 않는다(옛 프로그램의 바이트가 그대로)
    LL_NAMES(modn);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && us_atom(f->kids[0]) && us_atom(f->kids[1]) && f->kids[0]->tok.kw != LOW_KW_MODULE &&
            f->kids[0]->tok.kw != LOW_KW_USE) ll_add(&modn, f->kids[1]->tok.lex);
    }
    proven_array_t nf = PROVEN_ARRAY_INIT(work, low_cst_t *, pr->nforms + 16).value;
    proven_size_t n0 = nforms0 ? *nforms0 : 0, add0 = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        (void)PROVEN_ARRAY_PUSH(&nf, low_cst_t *, f);
        proven_size_t maxl = 0, nl = 0;                 // 끌어올릴 로컬의 상한: 몸(액터면 처리기 몸들)의 문장 수
        const low_cst_t *fb = f->nkids ? f->kids[f->nkids - 1] : NULL;
        if (fb && fb->kind == LOW_CST_BLOCK) {
            maxl = fb->nkids;
            for (proven_size_t q = 0; q < fb->nkids; q++) { const low_cst_t *h = fb->kids[q]; if (h->nkids) maxl += h->kids[h->nkids - 1]->nkids; }
        }
        LOW_TABLE(low_cst_t *, lifted, maxl);
        if (ll_is_opdecl(f) && us_atom(f->kids[1])) ll_lift_op(c, f, f->kids[1]->tok.lex, &modn, lifted, &nl, lifted_cap);
        else if (f->kind == LOW_CST_FORM && f->nkids >= 3 && us_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR && us_atom(f->kids[1])) {
            const low_cst_t *ab = f->kids[f->nkids - 1];
            for (proven_size_t q = 0; ab && ab->kind == LOW_CST_BLOCK && q < ab->nkids; q++) {
                low_cst_t *hf = ab->kids[q];
                if (!ll_is_opdecl(hf) || !us_atom(hf->kids[1])) continue;
                // 핸들러 이름은 액터마다 겹칠 수 있다 — `<액터>:<핸들러>` 를 주인 이름으로
                proven_u8str_view_t an = f->kids[1]->tok.lex, hn = hf->kids[1]->tok.lex;
                proven_u8 *b2 = (proven_u8 *)node_alloc.alloc_fn(node_alloc.ctx, an.size + 1 + hn.size, 1).value.ptr;
                if (!b2) continue;
                memcpy(b2, an.ptr, an.size); b2[an.size] = ':'; memcpy(b2 + an.size + 1, hn.ptr, hn.size);
                ll_lift_op(c, hf, (proven_u8str_view_t){ .ptr = b2, .size = an.size + 1 + hn.size }, &modn, lifted, &nl, lifted_cap);
            }
        }
        for (proven_size_t q = 0; q < nl; q++) { (void)PROVEN_ARRAY_PUSH(&nf, low_cst_t *, lifted[q]); if (i < n0) add0++; }
    }
    pr->forms = (low_cst_t **)nf.data;
    pr->nforms = nf.len;
    if (nforms0) *nforms0 += add0;
    us_scr_close(&scr);
}
