/* low_cbe_where.c — 멈춘 자리(op 과 줄)를 **드문 길에서만** 적는다 (RFC-0193 §8-6 · W-20261228-2220).
 *
 *   전에는 멈출 수 있는 명령마다 스레드 칸 `lw_where` 에 자리를 적었다. 받고 돌려주기만 하는 할당기에서 그 값이 12 % 였다.
 *   빠른 op 은 이제 자리를 **지역** `lw_at` 에 적고, 그 글 안의 멈춤이 그것을 인자로 넘긴다. C 컴파일러는 상수를 멈춤 자리로 옮기므로
 *   잦은 길에는 아무것도 안 남는다.
 *
 *   도우미 함수 안에서 나는 멈춤은 지역을 못 본다. 그래서 한 명령의 글이 **아는 이름 밖의 함수**를 부르면 스레드 칸에도 적는다.
 *   모르는 이름은 늘 «멈출 수 있다» 로 친다 — 틀리면 느린 쪽으로만 틀린다. 빠른 op 끼리의 부름은, 불린 op 이 제 자리를 적기 전에
 *   멈출 수 있을 때만(깊이 검사 등) 적는다.
 *
 *   방출기는 빠른 op 의 명령 앞에 `    lw_at = …;` 한 줄을 낸다(cbe_at). 여기서 그 줄과 다음 그 줄 사이를 그 명령의 글로 읽는다.
 */
#define _GNU_SOURCE   // memmem(3)
#include "low_cbe_priv.h"
#include "low_mem.h"
#include <string.h>

#define WH_MARK "    lw_at = "
static bool wh_id0(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool wh_id(char c) { return wh_id0(c) || (c >= '0' && c <= '9'); }
static bool wh_is(const char *p, proven_size_t n, const char *w) { return strlen(w) == n && memcmp(p, w, n) == 0; }
static bool wh_pre(const char *p, const char *e, const char *w) { const proven_size_t n = strlen(w); return (proven_size_t)(e - p) >= n && memcmp(p, w, n) == 0; }

// 멈추지 않는 이름 — 앞머리에서 lw_panic · LW_DIE 에 닿지 않는 것만 적는다(골든 `where-cold` 가 앞머리의 글과 견준다).
static bool wh_calm(const char *p, proven_size_t n) {
    static const char *const W[] = {
        "if", "while", "for", "switch", "return", "sizeof", "defined", "_Alignas", "int", "long", "char", "size_t",
        "LW_UNLIKELY", "LW_LIKELY", "memcpy", "memset", "memmove", "memcmp",
        "lw_ld_f", "lw_st_f", "lw_ld_le", "lw_st_le", "lw_ty_signed", "lw_lo", "lw_hi", "lw_fits", "lw_wrap", "lw_satv", "lw_arith_raw", "lw_cast_fits",
        "LW_NOFIT", "lw_cmps_i", "lw_aref_in", "lw_aref_out", "lw_bitcast_fi", "lw_bitcast_if", "lw_bitcast_ii", "lw_cast_sat", "lw_findbyte", "lw_fround", "lw_int",
        "lw_narrow_fits", "lw_narrow_fits_f", "lw_offin",
        "lw_panic", "lw_arith_i", "lw_divs_i", "lw_mods_i", "lw_negs_i", "lw_cast_i", "lw_bit2", "lw_xchk_b",   // 이 여덟은 자리를 받는 판이 있다
        "__builtin_add_overflow", "__builtin_sub_overflow", "__builtin_mul_overflow", "__builtin_clzll", "__builtin_ctzll", "__builtin_popcountll", "__builtin_bswap64",
    };
    for (proven_size_t k = 0; k < sizeof W / sizeof W[0]; k++) if (wh_is(p, n, W[k])) return true;
    return false;
}
// 자리를 인자로 받는 판으로 바꿔 부를 이름
static const char *wh_at_name(const char *p, proven_size_t n) {
    return wh_is(p, n, "lw_panic") ? "lw_panic_at" : wh_is(p, n, "lw_arith_i") ? "lw_arith_at" : wh_is(p, n, "lw_divs_i") ? "lw_divs_at"
         : wh_is(p, n, "lw_mods_i") ? "lw_mods_at" : wh_is(p, n, "lw_negs_i") ? "lw_negs_at"
         : wh_is(p, n, "lw_cast_i") ? "lw_cast_at" : wh_is(p, n, "lw_bit2") ? "lw_bit2_at" : wh_is(p, n, "lw_xchk_b") ? "lw_xchk_at" : NULL;
}

typedef struct { const char *p; proven_size_t n; bool early; } wh_op_t;   // 빠른 op — early: 제 자리를 적기 전에(또는 적지 않고) 멈출 수 있다
typedef struct { wh_op_t *op; proven_size_t nop, cop; proven_u32 *h; proven_size_t nh; } wh_t;

static proven_size_t wh_hash(const char *p, proven_size_t n) { proven_size_t h = 1469598103u; for (proven_size_t k = 0; k < n; k++) h = (h ^ (unsigned char)p[k]) * 16777619u; return h; }
static wh_op_t *wh_find(const wh_t *t, const char *p, proven_size_t n) {
    if (!t->nh) return NULL;
    for (proven_size_t k = wh_hash(p, n) & (t->nh - 1); t->h[k]; k = (k + 1) & (t->nh - 1)) {
        wh_op_t *o = &t->op[t->h[k] - 1];
        if (o->n == n && memcmp(o->p, p, n) == 0) return o;
    }
    return NULL;
}
// 줄 끝(다음 줄의 시작)
static const char *wh_nl(const char *p, const char *e) { const char *q = memchr(p, '\n', (proven_size_t)(e - p)); return q ? q + 1 : e; }
// 다음 토큰을 지난다. 글자 · 문자열 · 주석 안은 통째로 넘긴다. 이름이면 *n 에 길이를 준다.
static const char *wh_tok(const char *p, const char *e, proven_size_t *n) {
    *n = 0;
    if (wh_id0(*p)) { const char *q = p; while (q < e && wh_id(*q)) q++; *n = (proven_size_t)(q - p); return q; }
    if (*p >= '0' && *p <= '9') { while (p < e && wh_id(*p)) p++; return p; }
    if (*p == '"' || *p == '\'') { const char c = *p++; while (p < e && *p != c) p += *p == '\\' && p + 1 < e ? 2 : 1; return p < e ? p + 1 : e; }
    if (*p == '/' && p + 1 < e && p[1] == '/') return wh_nl(p, e);
    if (*p == '/' && p + 1 < e && p[1] == '*') { for (p += 2; p + 1 < e && !(p[0] == '*' && p[1] == '/'); p++) {} return p + 1 < e ? p + 2 : e; }
    return p + 1;
}
static bool wh_calls(const char *q, const char *e) { while (q < e && *q == ' ') q++; return q < e && *q == '('; }
// [p, e) 가 자리를 스레드 칸에서 읽을 수 있는가
static bool wh_loud(const wh_t *t, const char *p, const char *e) {
    while (p < e) {
        if (*p == '#') { p = wh_nl(p, e); continue; }   // 이 글의 지시 줄은 `#line` 과 `#if` 뿐이다 — 부름이 없다
        proven_size_t n; const char *q = wh_tok(p, e, &n);
        if (n && wh_calls(q, e) && !wh_calm(p, n)) { const wh_op_t *o = wh_find(t, p, n); if (!o || o->early) return true; }
        if (n && !wh_calls(q, e) && wh_find(t, p, n)) return true;   // 이름만 쓴다(콜백) — 누가 부를지 모른다
        p = q;
    }
    return false;
}
// 함수 하나의 끝: 줄 머리의 `}`
static const char *wh_end(const char *p, const char *e) { while (p < e) { const bool z = *p == '}'; p = wh_nl(p, e); if (z) return p; } return e; }
// q 가 함수 머리 줄(칸을 안 띄운 줄) 바로 다음인가
static bool wh_top(const char *b, const char *q) { const char *l = q - 1; while (l > b && l[-1] != '\n') l--; return *l != ' ' && *l != '#' && *l != '}'; }
static bool wh_mark(const char *p, const char *e) { return wh_pre(p, e, WH_MARK); }

// [p, e) 를 자리를 받는 이름으로 바꿔 쓴다
static void wh_put(const char *p, const char *e, low_out_t *out) {
    const char *from = p;
    while (p < e) {
        if (*p == '#') { p = wh_nl(p, e); continue; }
        proven_size_t n; const char *q = wh_tok(p, e, &n);
        const char *w = n && wh_calls(q, e) ? wh_at_name(p, n) : NULL;
        if (w) {
            low_write(out, from, (size_t)(p - from)); low_puts(out, w); low_puts(out, "(lw_at, ");
            while (*q == ' ') q++;
            from = q + 1; q++;
        }
        p = q;
    }
    low_write(out, from, (size_t)(p - from));
}

void cbe_where_write(const char *b, proven_size_t n, proven_size_t prog, low_out_t *out) {
    const char *e = b + n, *p = b + prog;
    wh_t t = { 0 };
    bool any = false;
    // ① 빠른 op 의 이름과, 첫 자리를 적기 전에 멈추는가
    for (const char *q = p; q < e; ) {
        const char *ln = wh_nl(q, e);
        if (*q != ' ' && *q != '#' && *q != '\n' && ln - q > 2 && ln[-2] == '{') {
            const char *o = memchr(q, '(', (proven_size_t)(ln - q)), *fe = wh_end(ln, e), *m = ln;
            while (o && o > q && wh_pre(o, ln, "(") && !wh_id(o[-1])) o = memchr(o + 1, '(', (proven_size_t)(ln - o - 1));   // `__attribute__((…))` 뒤의 진짜 이름
            while (m < fe && !wh_mark(m, fe)) m = wh_nl(m, fe);
            if (o && m < fe) {
                const char *s = o; while (s > q && wh_id(s[-1])) s--;
                LOW_FIT(t.op, t.cop, t.nop + 1);
                t.op[t.nop++] = (wh_op_t){ s, (proven_size_t)(o - s), wh_loud(&(wh_t){ 0 }, ln, m) || memmem(ln, (size_t)(m - ln), "lw_panic", 8) != NULL };
                any = true;
            }
            q = fe; continue;
        }
        q = ln;
    }
    if (!any) { low_write(out, b, n); low_free(t.op); return; }
    for (t.nh = 64; t.nh < t.nop * 2; t.nh *= 2) {}
    t.h = (proven_u32 *)low_alloc(t.nh * sizeof *t.h); memset(t.h, 0, t.nh * sizeof *t.h);
    for (proven_size_t k = 0; k < t.nop; k++) { proven_size_t z = wh_hash(t.op[k].p, t.op[k].n) & (t.nh - 1); while (t.h[z]) z = (z + 1) & (t.nh - 1); t.h[z] = (proven_u32)k + 1; }
    // ② 다시 쓴다
    low_write(out, b, prog);
    const char *from = p;
    while (p < e) {
        if (!wh_mark(p, e)) { p = wh_nl(p, e); continue; }
        const char *fe = wh_end(p, e);
        // 지역을 몸의 첫 줄 앞에 세운다 — 갈래표의 `goto` 가 선언을 건너뛰지 않는다
        const char *top = p; while (top > b + prog && !(top[-1] == '\n' && top[-2] == '{' && *top == ' ' && wh_top(b + prog, top))) top--;
        low_write(out, from, (size_t)(top - from)); low_puts(out, "    const char *lw_at = 0; (void)lw_at;\n");
        low_write(out, top, (size_t)(p - top));
        while (p < fe) {   // p 는 자리 줄이다
            const char *body = wh_nl(p, fe), *m = body;
            while (m < fe && !wh_mark(m, fe)) m = wh_nl(m, fe);
            low_puts(out, wh_loud(&t, body, m) ? "    lw_where = lw_at = " : WH_MARK);
            low_write(out, p + sizeof WH_MARK - 1, (size_t)(body - p) - (sizeof WH_MARK - 1));
            wh_put(body, m, out);
            p = m;
        }
        from = p = fe;
    }
    low_write(out, from, (size_t)(e - from));
    low_free(t.op); low_free(t.h);
}
