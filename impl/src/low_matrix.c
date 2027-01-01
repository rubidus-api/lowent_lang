// low_matrix.c — `matrix` 를 나무 위에서 `array` · `subslice` 로 옮겨 적는다 (RFC-0144 §6-2 M10–M12, 소유자 2026-10-11).
//
// 첫 걸음(2026-10-10)은 이 일을 표면 패스(`low_closer.c`)가 토큰 위에서 했다. 토큰에는 타입이 없어 모양을 **이름**에만 붙일 수
// 있었고, 그래서 구조체의 칸 · 식의 결과 · 크기를 받는 op 가 막혀 있었다. 이 패스는 파스 뒤의 나무에서 돈다:
//
//   · 선언을 먼저 다 읽는다 — 구조체의 칸마다의 타입, op 마다의 입력과 결과. 파일의 차례에 기대지 않는다.
//   · 이름마다 **적힌 타입**을 블록 단위로 들고 걷는다(이 언어의 묶기는 타입을 늘 적는다 — 추론이 없다).
//   · 식의 타입은 그것으로 따라간다: 이름 · `field x. f .` · `idx xs. i .`(구조체의 나열) · matrix 를 내는 op 의 호출.
//
// 내는 나무는 첫 걸음이 내던 토큰을 파서가 읽은 것과 같다(뒤의 선언 차례 · 계약 · 검사 · 하강이 그대로 받는다):
//
//     matrix u32 2 3 4                 →  array u32 12                  (입력이면 뒤의 걸음이 slice + 진입 계약으로)
//     lit matrix u32 2 3 4 e… .        →  lit array u32 12 e… .
//     idx m. r. c. .                   →  idx (subslice (subslice m (mul r 4) 12) 0 4) c
//     row m. r. .                      →  subslice (subslice m (mul r 4) 12) 0 4
//     dim m. 1 .                       →  4            flat m. .  →  m
//
// 크기가 번역 시점의 값 입력의 이름이면(`input comptime r u64 . … input m matrix u32 2 r c .`) 그 이름으로 식을 짓는다 —
// `mul r c`. 단형화가 이름을 수로 바꾼다. 그런 모양은 입력에만 선다(나열 리터럴과 결과는 제 길이를 수로 적어야 한다).
#include "low_cst.h"
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "low_cst_priv.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MX_MAXRANK 8
#define MX_MAXP    LOW_HDR_MAXP

typedef struct { unsigned k; const low_cst_t *elem; const low_cst_t *d[MX_MAXRANK]; } mx_shape_t;
typedef enum { MT_NONE, MT_MATRIX, MT_STRUCT, MT_LIST } mx_kind_t;
typedef struct { mx_kind_t kind; mx_shape_t sh; proven_u8str_view_t sname; bool view; } mx_ty_t;   // sname: 구조체 이름(MT_LIST 면 원소의) · view: 면 보기(빌린 것 — D5)
typedef struct { proven_u8str_view_t sname, fname; mx_ty_t ty; } mx_field_t;
typedef struct {
    proven_u8str_view_t name; const low_cst_t *form; const char *file;
    unsigned np; proven_u8str_view_t pname[MX_MAXP]; bool pcomp[MX_MAXP]; mx_ty_t pty[MX_MAXP];
    mx_ty_t out; bool any;                               // any: 입력이나 결과에 matrix 가 있다
} mx_sig_t;
typedef struct { proven_u8str_view_t name; mx_ty_t ty; } mx_var_t;

typedef struct {
    low_parser_t p;
    void *tyc;                                           // 타입의 끝을 아는 쪽(low_using.c)
    mx_field_t *flds; proven_size_t nflds, cflds;
    proven_u8str_view_t *structs; proven_size_t nstructs, cstructs;
    mx_sig_t *sigs; proven_size_t nsigs, csigs;
    mx_var_t *env; proven_size_t nenv, cenv;
    const mx_sig_t *cur;                                 // 지금 걷는 op
    bool failed;
} mx_t;

// ── 작은 것들 ───────────────────────────────────────────────────────────────────────────────────────
static bool mx_atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }
static bool mx_is(const low_cst_t *n, const char *w) { return mx_atom(n) && n->tok.kind == LOW_TOK_IDENT && low_view_eq_cstr(n->tok.lex, w); }
static bool mx_name(const low_cst_t *n) { return mx_atom(n) && n->tok.kind == LOW_TOK_IDENT && n->tok.kw == LOW_KW_NONE; }
static proven_u8str_view_t mx_bare(proven_u8str_view_t v) { return low_view_after_last(v, '.'); }
static bool mx_veq(proven_u8str_view_t a, proven_u8str_view_t b) { return proven_u8str_view_eq(a, b); }
static bool mx_num(const low_cst_t *n, unsigned long long *out) {
    if (!mx_atom(n) || n->tok.kind != LOW_TOK_NUMBER || !n->tok.lex.size || n->tok.lex.size > 19) return false;
    unsigned long long v = 0;
    for (proven_size_t i = 0; i < n->tok.lex.size; i++) {
        if (n->tok.lex.ptr[i] < '0' || n->tok.lex.ptr[i] > '9') return false;
        v = v * 10 + (unsigned long long)(n->tok.lex.ptr[i] - '0');
    }
    *out = v;
    return true;
}
static const low_cst_t *mx_inner(const low_cst_t *n) {   // 꾸밈 괄호를 벗긴다
    while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    return n;
}
static void *mx_alloc(mx_t *c, proven_size_t bytes) {
    proven_result_mem_mut_t r = c->p.work.alloc_fn(c->p.work.ctx, bytes ? bytes : 1, alignof(max_align_t));
    return r.err == PROVEN_OK ? r.value.ptr : NULL;
}
static bool mx_grow(mx_t *c, void **arr, proven_size_t *cap, proven_size_t need, proven_size_t elem) {
    if (need <= *cap) return true;
    proven_size_t nc = *cap ? *cap * 2 : 32;
    while (nc < need) nc *= 2;
    void *n = mx_alloc(c, nc * elem);
    if (!n) return false;
    if (*cap) memcpy(n, *arr, *cap * elem);
    *arr = n; *cap = nc;
    return true;
}
// ★ W-20261112-0207 S2 — 서식은 proven 의 `{}` 이고 인자는 PROVEN_ARG 꼴로 받는다(전엔 printf 서식 + vsnprintf). 매크로가 인자 배열을 짓는다.
#define mx_fail(c, at, code, fmt, ...) mx_fail_(c, at, code, fmt, LOW_FMT_ARGS(__VA_ARGS__))
static void mx_fail_(mx_t *c, const low_cst_t *at, const char *code, const char *fmt, const proven_arg_t *args, proven_size_t nargs) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .line = at ? at->tok.line : 0, .col = at ? at->tok.col : 0, .file = at ? at->file : NULL };
    (void)low_bfmt_args(d.detail, sizeof d.detail, fmt, args, nargs);
    (void)proven_array_push(&c->p.out->diags, &d);
    c->p.out->ok = false; c->failed = true;
}

// ── 나무를 짓는다 ──────────────────────────────────────────────────────────────────────────────────
static low_cst_t *mx_word(mx_t *c, const low_cst_t *model, const char *w) {
    proven_size_t n = strlen(w);
    char *s = (char *)mx_alloc(c, n + 1);
    if (!s) return NULL;
    memcpy(s, w, n + 1);
    low_token_t t = model->tok;
    t.lex = (proven_u8str_view_t){ .ptr = (const proven_u8 *)s, .size = n };
    t.kind = (w[0] >= '0' && w[0] <= '9') ? LOW_TOK_NUMBER : LOW_TOK_IDENT;
    t.kw = t.kind == LOW_TOK_IDENT ? low_kw_lookup(t.lex) : LOW_KW_NONE;
    t.aux = (proven_u8str_view_t){ 0 };
    low_cst_t *a = low_node(&c->p, LOW_CST_ATOM, t);
    if (a) { a->synth = true; a->file = model->file; }
    return a;
}
static low_cst_t *mx_number(mx_t *c, const low_cst_t *model, unsigned long long v) {
    char b[32]; low_bfmt(b, sizeof b, "{}", PROVEN_ARG((unsigned long long)(v)));
    return mx_word(c, model, b);
}
static low_cst_t *mx_copy(mx_t *c, const low_cst_t *m) {   // 이름 · 수 하나를 베낀다(같은 마디를 두 자리에 걸지 않는다)
    low_cst_t *a = low_node(&c->p, m->kind, m->tok);
    if (!a) return NULL;
    a->file = m->file; a->qual_mod = m->qual_mod; a->closer = m->closer;
    if (m->nkids) {
        low_cst_t **kk = (low_cst_t **)mx_alloc(c, sizeof(low_cst_t *) * m->nkids);
        if (!kk) return NULL;
        for (proven_size_t i = 0; i < m->nkids; i++) kk[i] = mx_copy(c, m->kids[i]);
        (void)low_refit(&c->p, a, kk, m->nkids);
    }
    return a;
}
// (머리 인자…) — 괄호로 싼 폼 하나
static low_cst_t *mx_call(mx_t *c, const low_cst_t *model, const char *head, low_cst_t **args, proven_size_t n) {
    low_cst_t *kk[8];
    if (n + 1 > 8) return NULL;
    kk[0] = mx_word(c, model, head);
    for (proven_size_t i = 0; i < n; i++) kk[i + 1] = args[i];
    low_cst_t *f = low_node(&c->p, LOW_CST_FORM, kk[0] ? kk[0]->tok : model->tok);
    low_cst_t *g = low_node(&c->p, LOW_CST_GROUP, model->tok);
    if (!f || !g) return NULL;
    f->closer = LOW_TOK_EOF; f->file = model->file;
    (void)low_refit(&c->p, f, kk, n + 1);
    g->file = model->file;
    (void)low_refit(&c->p, g, &f, 1);
    return g;
}
// parent 의 자식 [s, e) 를 nk[0..n) 로 갈아 끼운다
static void mx_splice(mx_t *c, low_cst_t *parent, proven_size_t s, proven_size_t e, low_cst_t **nk, proven_size_t n) {
    proven_size_t total = parent->nkids - (e - s) + n;
    low_cst_t **kk = (low_cst_t **)mx_alloc(c, sizeof(low_cst_t *) * (total ? total : 1));
    if (!kk) return;
    proven_size_t w = 0;
    for (proven_size_t i = 0; i < s; i++) kk[w++] = parent->kids[i];
    for (proven_size_t i = 0; i < n; i++) kk[w++] = nk[i];
    for (proven_size_t i = e; i < parent->nkids; i++) kk[w++] = parent->kids[i];
    (void)low_refit(&c->p, parent, kk, total);
}

// ── 모양 ───────────────────────────────────────────────────────────────────────────────────────────
// k[i] 가 `matrix` 일 때 모양을 읽고 타입의 끝을 돌려준다(틀렸으면 0 — 꼴은 표면 패스가 이미 보았다).
static proven_size_t mx_shape_read(low_cst_t *const *k, proven_size_t i, proven_size_t end, mx_shape_t *sh) {
    unsigned long long kk = 0;
    if (i + 3 >= end + 1 || !mx_is(k[i], "matrix") || i + 2 >= end || !mx_atom(k[i + 1]) || !mx_num(k[i + 2], &kk) || kk < 2 || kk > MX_MAXRANK) return 0;
    if (i + 3 + kk > end) return 0;
    sh->k = (unsigned)kk; sh->elem = k[i + 1];
    for (unsigned q = 0; q < sh->k; q++) {
        const low_cst_t *d = k[i + 3 + q];
        unsigned long long v = 0;
        if (!(mx_num(d, &v) && v > 0) && !mx_name(d)) return 0;
        sh->d[q] = d;
    }
    return i + 3 + (proven_size_t)kk;
}
static bool mx_literal(const mx_shape_t *sh) {            // 크기가 모두 수인가
    unsigned long long v;
    for (unsigned q = 0; q < sh->k; q++) if (!mx_num(sh->d[q], &v)) return false;
    return true;
}
static unsigned long long mx_total(const mx_shape_t *sh, unsigned from) {   // 크기가 모두 수일 때의 곱
    unsigned long long t = 1, v = 0;
    for (unsigned q = from; q < sh->k; q++) { (void)mx_num(sh->d[q], &v); t *= v; }
    return t;
}
static bool mx_dim_eq(const low_cst_t *a, const low_cst_t *b) {
    unsigned long long x, y;
    bool nx = mx_num(a, &x), ny = mx_num(b, &y);
    if (nx || ny) return nx && ny && x == y;
    return mx_atom(a) && mx_atom(b) && mx_veq(a->tok.lex, b->tok.lex);
}
static bool mx_same(const mx_shape_t *a, const mx_shape_t *b) {
    if (a->k != b->k) return false;
    for (unsigned q = 0; q < a->k; q++) if (!mx_dim_eq(a->d[q], b->d[q])) return false;
    return true;
}
static void mx_shape_text(const mx_shape_t *sh, char *buf, size_t cap) {
    size_t w = 0;
    w += (size_t)low_bfmt(buf + w, cap - w, "{}", PROVEN_ARG((unsigned)(sh->k)));
    for (unsigned q = 0; q < sh->k && w + 24 < cap; q++)
        w += (size_t)low_bfmt(buf + w, cap - w, " {}", low_sv((const char *)sh->d[q]->tok.lex.ptr, (int)(sh->d[q]->tok.lex.size > 20 ? 20 : sh->d[q]->tok.lex.size)));
}
// 차원 from 부터 끝까지의 크기의 곱 — 수 하나이거나 `(mul a (mul b c))`
static low_cst_t *mx_prod(mx_t *c, const low_cst_t *model, const mx_shape_t *sh, unsigned from) {
    unsigned long long lit = 1, v = 0; low_cst_t *sym = NULL;
    for (unsigned q = sh->k; q-- > from; ) {
        if (mx_num(sh->d[q], &v)) { lit *= v; continue; }
        low_cst_t *nm = mx_copy(c, sh->d[q]);
        if (!sym) sym = nm;
        else { low_cst_t *a[2] = { nm, sym }; sym = mx_call(c, model, "mul", a, 2); }
    }
    if (!sym) return mx_number(c, model, lit);
    if (lit == 1) return sym;
    low_cst_t *a[2] = { mx_number(c, model, lit), sym };
    return mx_call(c, model, "mul", a, 2);
}

// ── 타입을 읽는다 ──────────────────────────────────────────────────────────────────────────────────
static bool mx_struct_known(const mx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->nstructs; i++) if (mx_veq(c->structs[i], name)) return true;
    return false;
}
// k[s..e) 의 타입. matrix 이면 *at 에 `matrix` 의 자리, *end 에 그 끝을 적는다.
static mx_ty_t mx_ty_read(const mx_t *c, low_cst_t *const *k, proven_size_t s, proven_size_t e, proven_size_t *at, proven_size_t *end) {
    mx_ty_t t = { .kind = MT_NONE };
    while (s < e && (mx_is(k[s], "mut") || mx_is(k[s], "owned") || mx_is(k[s], "ref") || mx_is(k[s], "mut_ref"))) s++;
    if (s >= e) return t;
    if (mx_is(k[s], "matrix")) {
        proven_size_t z = mx_shape_read(k, s, e, &t.sh);
        if (z) { t.kind = MT_MATRIX; if (at) *at = s; if (end) *end = z; }
        return t;
    }
    if ((mx_is(k[s], "slice") || mx_is(k[s], "array")) && s + 1 < e && mx_name(k[s + 1]) && mx_struct_known(c, mx_bare(k[s + 1]->tok.lex))) {
        t.kind = MT_LIST; t.sname = mx_bare(k[s + 1]->tok.lex);
        return t;
    }
    if (mx_name(k[s]) && mx_struct_known(c, mx_bare(k[s]->tok.lex))) { t.kind = MT_STRUCT; t.sname = mx_bare(k[s]->tok.lex); }
    return t;
}

// ── 선언을 모은다 ──────────────────────────────────────────────────────────────────────────────────
static bool mx_is_op(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids >= 2 && mx_atom(f->kids[0]) &&
           (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC) && mx_atom(f->kids[1]);
}
static bool mx_is_struct(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids >= 3 && mx_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT &&
           mx_atom(f->kids[1]) && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK;
}
static void mx_collect_names(mx_t *c, const low_cst_t *n) {
    if (!n) return;
    if (mx_is_struct(n) && mx_grow(c, (void **)&c->structs, &c->cstructs, c->nstructs + 1, sizeof *c->structs))
        c->structs[c->nstructs++] = mx_bare(n->kids[1]->tok.lex);
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) mx_collect_names(c, n->kids[i]);
}
static void mx_collect(mx_t *c, const low_cst_t *n) {
    if (!n) return;
    if (mx_is_struct(n)) {
        const low_cst_t *blk = n->kids[n->nkids - 1];
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !mx_name(fl->kids[0])) continue;
            mx_ty_t t = mx_ty_read(c, fl->kids, 1, fl->nkids, NULL, NULL);
            if (t.kind == MT_NONE || !mx_grow(c, (void **)&c->flds, &c->cflds, c->nflds + 1, sizeof *c->flds)) continue;
            c->flds[c->nflds++] = (mx_field_t){ .sname = mx_bare(n->kids[1]->tok.lex), .fname = fl->kids[0]->tok.lex, .ty = t };
        }
    }
    if (mx_is_op(n) && mx_grow(c, (void **)&c->sigs, &c->csigs, c->nsigs + 1, sizeof *c->sigs)) {
        mx_sig_t *sg = &c->sigs[c->nsigs];
        memset(sg, 0, sizeof *sg);
        low_op_header_t h = low_op_header(n);
        sg->name = mx_bare(n->kids[1]->tok.lex); sg->form = n; sg->file = n->file;
        sg->np = (unsigned)(h.np > MX_MAXP ? MX_MAXP : h.np);
        for (unsigned q = 0; q < sg->np; q++) {
            sg->pname[q] = h.p[q].name; sg->pcomp[q] = h.p[q].is_comptime;
            sg->pty[q] = mx_ty_read(c, n->kids, h.p[q].ts, h.p[q].te, NULL, NULL);
            if (sg->pty[q].kind == MT_MATRIX) sg->any = true;
        }
        if (h.out_e > h.out_s) {
            sg->out = mx_ty_read(c, n->kids, h.out_s, h.out_e, NULL, NULL);
            if (sg->out.kind == MT_NONE && h.out_e > h.out_s + 1)       // 이름 붙은 결과 — `output t matrix …`
                sg->out = mx_ty_read(c, n->kids, h.out_s + 1, h.out_e, NULL, NULL);
            if (sg->out.kind == MT_MATRIX) sg->any = true;
        }
        c->nsigs++;
    }
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) mx_collect(c, n->kids[i]);
}
static const mx_sig_t *mx_sig_of(const mx_t *c, const low_cst_t *form) {
    for (proven_size_t i = 0; i < c->nsigs; i++) if (c->sigs[i].form == form) return &c->sigs[i];
    return NULL;
}

// ── 이름의 타입 ────────────────────────────────────────────────────────────────────────────────────
static void mx_bind(mx_t *c, proven_u8str_view_t name, mx_ty_t ty) {
    if (!mx_grow(c, (void **)&c->env, &c->cenv, c->nenv + 1, sizeof *c->env)) return;
    c->env[c->nenv++] = (mx_var_t){ .name = name, .ty = ty };
}
static mx_ty_t mx_lookup(const mx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = c->nenv; i-- > 0; ) if (mx_veq(c->env[i].name, name)) return c->env[i].ty;
    return (mx_ty_t){ .kind = MT_NONE };
}
static bool mx_bound(const mx_t *c, proven_u8str_view_t name) {   // 지역 이름인가(타입이 무엇이든) — op 의 이름을 가린다
    for (proven_size_t i = c->nenv; i-- > 0; ) if (mx_veq(c->env[i].name, name)) return true;
    return false;
}
// ★ W-20261115-0229 D5 (RFC-0144 §8-3 · 소유자 «matrix의 면 보기 … 지금 구현») — 색인 j 개를 앞에서 준 면: 남은 차원 k − j(2 이상)의 matrix.
static mx_ty_t mx_face_ty(const mx_shape_t *sh, unsigned j) {
    mx_ty_t t = { .kind = MT_MATRIX, .view = true };
    t.sh.k = sh->k - j; t.sh.elem = sh->elem;
    for (unsigned q = 0; q < t.sh.k; q++) t.sh.d[q] = sh->d[j + q];
    return t;
}
// 식의 타입 — 이름 · `field x f` · `idx xs i`(구조체의 나열) · matrix 를 내는 op 의 호출 · `face`. 그 밖은 «모른다».
static mx_ty_t mx_ty_of(const mx_t *c, const low_cst_t *n) {
    mx_ty_t none = { .kind = MT_NONE };
    n = mx_inner(n);
    if (!n) return none;
    if (mx_name(n)) {
        if (mx_bound(c, n->tok.lex)) return mx_lookup(c, n->tok.lex);
        for (proven_size_t i = 0; i < c->nsigs; i++)     // 인자 없는 호출 `mk .` 은 이름 하나로 온다
            if (c->sigs[i].out.kind == MT_MATRIX && c->sigs[i].np == 0 && mx_veq(c->sigs[i].name, mx_bare(n->tok.lex)) &&
                (n->tok.lex.size != c->sigs[i].name.size || c->sigs[i].file == n->file)) return c->sigs[i].out;
        return none;
    }
    if (n->kind != LOW_CST_FORM || !n->nkids || !mx_atom(n->kids[0])) return none;
    if (mx_is(n->kids[0], "field") && n->nkids == 3 && mx_atom(n->kids[2])) {
        mx_ty_t x = mx_ty_of(c, n->kids[1]);
        if (x.kind != MT_STRUCT) return none;
        for (proven_size_t i = 0; i < c->nflds; i++)
            if (mx_veq(c->flds[i].sname, x.sname) && mx_veq(c->flds[i].fname, n->kids[2]->tok.lex)) return c->flds[i].ty;
        return none;
    }
    if (mx_is(n->kids[0], "idx") && n->nkids == 3) {
        mx_ty_t x = mx_ty_of(c, n->kids[1]);
        if (x.kind == MT_LIST) return (mx_ty_t){ .kind = MT_STRUCT, .sname = x.sname };
        return none;
    }
    if (mx_is(n->kids[0], "face") && n->nkids >= 3) {    // D5 — `face m. i1 … ij .` 은 남은 차원의 matrix(빌린 것)
        mx_ty_t x = mx_ty_of(c, n->kids[1]);
        unsigned j = (unsigned)(n->nkids - 2);
        if (x.kind == MT_MATRIX && j >= 1 && j + 2 <= x.sh.k) return mx_face_ty(&x.sh, j);
        return none;
    }
    if (mx_name(n->kids[0]))
        for (proven_size_t i = 0; i < c->nsigs; i++)
            if (c->sigs[i].out.kind == MT_MATRIX && mx_veq(c->sigs[i].name, mx_bare(n->kids[0]->tok.lex))) return c->sigs[i].out;
    return none;
}
static bool mx_is_matrix(const mx_t *c, const low_cst_t *n, mx_shape_t *sh) {
    mx_ty_t t = mx_ty_of(c, n);
    if (t.kind != MT_MATRIX) return false;
    if (sh) *sh = t.sh;
    return true;
}

// ── 옮겨 적는다 ────────────────────────────────────────────────────────────────────────────────────
#define MX_RANK_MSG "`idx <matrix>. i1 … ik .` takes one index per dimension — as many indexes as the type has dimensions. One row is `row m. i. .`; all the elements as one row are `flat m. .`"
#define MX_ROW_MSG  "`row <matrix>. i1 … .` takes one index for every dimension but the last and gives that row as a slice — a matrix of k dimensions takes k-1 indexes"

// 색인 n 개로 차원을 앞에서부터 벗긴다: x → (subslice (subslice x (mul i s) 남은길이) 0 s) …  n 은 k-1 이하.
static low_cst_t *mx_peel(mx_t *c, const low_cst_t *model, const mx_shape_t *sh, low_cst_t *x, low_cst_t *const *ix, unsigned n) {
    low_cst_t *cur = x;
    for (unsigned q = 0; q < n; q++) {
        low_cst_t *m[2] = { ix[q], mx_prod(c, model, sh, q + 1) };
        low_cst_t *a1[3] = { cur, mx_call(c, model, "mul", m, 2), mx_prod(c, model, sh, q) };
        low_cst_t *a2[3] = { mx_call(c, model, "subslice", a1, 3), mx_number(c, model, 0), mx_prod(c, model, sh, q + 1) };
        cur = mx_call(c, model, "subslice", a2, 3);
    }
    return cur;
}
// 머리와 인자로 된 호출 하나(괄호 안이든 문장의 맨 위든). matrix 의 꼴이면 out[0..*nout) 에 바꿔 적을 마디를 낸다:
//   *nout == 1 이면 마디 하나(값), 그보다 많으면 머리부터의 평평한 호출. 손대지 않으면 false.
static bool mx_lower_call(mx_t *c, low_cst_t *head, low_cst_t *const *args, proven_size_t na, const bool *am, const mx_shape_t *as,
                          low_cst_t **out, proven_size_t *nout) {
    if (!mx_atom(head) || !na || !am[0]) return false;
    mx_shape_t sh = as[0];
    bool is_idx = mx_is(head, "idx"), is_row = mx_is(head, "row");
    if (mx_is(head, "face")) {                           // D5 — 색인 j 개(1 ≤ j ≤ k − 2): 남은 차원의 원소를 보는 조각(복사하지 않는다)
        unsigned j = (unsigned)(na - 1);
        if (j < 1 || j + 2 > sh.k) {
            mx_fail(c, head, "E-MATRIX-INDEX", "`face <matrix>. i1 … ij .` takes 1 to k-2 indexes for a matrix of k dimensions and gives the matrix of the dimensions that remain — "
                    "two or more; with k-1 indexes the rest is one row, `row m. i. .`");
            return false;
        }
        low_cst_t *cur = mx_peel(c, head, &sh, args[0], args + 1, j);
        if (!cur) return false;
        const low_cst_t *f = mx_inner(cur);
        for (proven_size_t i = 0; i < f->nkids; i++) out[i] = f->kids[i];
        *nout = f->nkids;
        return true;
    }
    if (is_idx || is_row) {
        unsigned want = is_idx ? sh.k : sh.k - 1;
        if (na - 1 != want) { mx_fail(c, head, "E-MATRIX-INDEX", "{}", proven_arg_cstr(is_idx ? MX_RANK_MSG : MX_ROW_MSG)); return false; }
        low_cst_t *cur = mx_peel(c, head, &sh, args[0], args + 1, sh.k - 1);
        if (!cur) return false;
        if (is_idx) { out[0] = head; out[1] = cur; out[2] = args[sh.k]; *nout = 3; }
        else {                                           // 줄 하나 — 벗긴 것이 곧 값이다(괄호를 벗겨 평평한 호출로 낸다)
            const low_cst_t *f = mx_inner(cur);
            for (proven_size_t i = 0; i < f->nkids; i++) out[i] = f->kids[i];
            *nout = f->nkids;
        }
        return true;
    }
    if (mx_is(head, "dim")) {
        unsigned long long j = 0;
        if (na != 2 || !mx_num(args[1], &j) || j >= sh.k) {
            mx_fail(c, head, "E-MATRIX-INDEX", "`dim <matrix>. <k> .` gives the size of dimension k — k is a plain decimal literal, counted from 0, below the number of dimensions");
            return false;
        }
        out[0] = mx_copy(c, sh.d[j]); *nout = 1;
        return out[0] != NULL;
    }
    if (mx_is(head, "flat")) {
        if (na != 1) { mx_fail(c, head, "E-MATRIX-USE", "`flat <matrix>. .` takes the matrix and nothing else — it is the same elements seen as one row"); return false; }
        out[0] = args[0]; *nout = 1;
        return true;
    }
    if (mx_is(head, "len")) {
        mx_fail(c, head, "E-MATRIX-USE", "`len` of a `matrix` could mean the first size or the element count, so it is not offered — `dim m. 0 .` is one size, `len flat m. . .` is the element count");
        return false;
    }
    return false;
}
// 부르는 자리의 matrix 인자와 받는 쪽의 입력을 견준다. 같은 이름의 op 가운데 하나와 맞으면 통과다.
static void mx_check_call(mx_t *c, const low_cst_t *head, low_cst_t *const *args, proven_size_t na, const bool *am, const mx_shape_t *as) {
    if (!mx_name(head)) {
        for (proven_size_t a = 0; a < na && a < MX_MAXP; a++)
            if (am[a]) {
                mx_fail(c, mx_inner(args[a])->kind == LOW_CST_ATOM ? mx_inner(args[a]) : head, "E-MATRIX-USE",
                        "a `matrix` stands whole only in these places: `idx m. i. j. .` (one index per dimension), `row m. i. .`, `dim m. 0 .`, `flat m. .`, an argument of an op whose input has the same shape, and the `return` of an op whose output has the same shape");
                return;
            }
        return;
    }
    bool any = false;
    for (proven_size_t a = 0; a < na && a < MX_MAXP; a++) any = any || am[a];
    proven_u8str_view_t nm = mx_bare(head->tok.lex);
    bool known = false, fits = false; const mx_sig_t *first = NULL;
    for (proven_size_t g = 0; g < c->nsigs && !fits; g++) {
        const mx_sig_t *sg = &c->sigs[g];
        if (!mx_veq(sg->name, nm)) continue;
        if (!known) first = sg;
        known = true;
        bool same = true;
        for (unsigned a = 0; a < MX_MAXP && same; a++) {
            bool ca = a < na && am[a], sa = a < sg->np && sg->pty[a].kind == MT_MATRIX;
            if (ca != sa) { same = false; break; }
            if (!ca) continue;
            const mx_shape_t *ps = &sg->pty[a].sh;
            if (ps->k != as[a].k) { same = false; break; }
            for (unsigned q = 0; q < ps->k && same; q++) {
                const low_cst_t *want = ps->d[q];
                if (mx_name(want))                       // 받는 쪽의 크기가 이름이면 부르는 쪽이 그 자리에 적은 값으로 읽는다
                    for (unsigned z = 0; z < sg->np && z < na; z++)
                        if (sg->pcomp[z] && mx_veq(sg->pname[z], want->tok.lex)) { want = mx_inner(args[z]); break; }
                if (!mx_dim_eq(want, as[a].d[q])) same = false;
            }
        }
        fits = same;
    }
    if (fits || (!known && !any) || (known && !any && !first->any)) return;
    if (known && !any) {                                 // matrix 를 받는 자리에 matrix 가 아닌 것을 주었다
        bool takes = false;
        for (unsigned a = 0; a < first->np; a++) if (first->pty[a].kind == MT_MATRIX) takes = true;
        if (!takes) return;
    }
    if (!known)
        mx_fail(c, head, "E-MATRIX-SHAPE", "a `matrix` is passed whole to `{}`, which declares no `matrix` input — read one element (`idx m. i. j. .`), one row (`row m. i. .`) or all elements as one row (`flat m. .`)",
                low_sv((const char *)nm.ptr, (int)(nm.size > 40 ? 40 : nm.size)));
    else
        mx_fail(c, head, "E-MATRIX-SHAPE", "the call of `{}` and its inputs disagree about a `matrix` — the number of dimensions and every size must be the same (`matrix 2 3 4 u32` is not `matrix 2 4 3 u32`, nor `array u32 12`)",
                low_sv((const char *)nm.ptr, (int)(nm.size > 40 ? 40 : nm.size)));
}

static void mx_stmt(mx_t *c, low_cst_t *f);
static void mx_block(mx_t *c, low_cst_t *blk);
static void mx_run(mx_t *c, low_cst_t *parent, proven_size_t s, proven_size_t *e, bool whole_ok);

// `lit matrix t k d… e… .` 를 `lit array t N e… .` 로. 모양을 *sh 에 적는다. matrix 리터럴이 아니면 false.
static bool mx_lit(mx_t *c, low_cst_t *f, mx_shape_t *sh) {
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !mx_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_LIT || !mx_is(f->kids[1], "matrix")) return false;
    proven_size_t e = mx_shape_read(f->kids, 1, f->nkids, sh);
    if (!e) { mx_fail(c, f->kids[1], "E-MATRIX-TYPE", "`lit matrix <number of dimensions> <one size per dimension> <element type> <elements>… .`"); return false; }
    if (!mx_literal(sh)) {
        mx_fail(c, f->kids[1], "E-MATRIX-TYPE", "a `lit matrix` writes every size as a number — a size that is a translation-time input stands only in an op's `input`");
        return false;
    }
    unsigned long long total = mx_total(sh, 0), have = f->nkids - e;
    bool fill = have && mx_is(f->kids[f->nkids - 1], "_");
    if (fill ? have - 1 >= total + 1 || have - 1 > total : have != total) {
        mx_fail(c, f->kids[0], "E-MATRIX-SHAPE", "a `lit matrix` lists exactly as many elements as its sizes multiply to, in row-major order — or fewer, followed by `_` to fill the rest with zero");
        return false;
    }
    low_cst_t *nk[3] = { mx_word(c, f->kids[1], "array"), f->kids[2], mx_number(c, f->kids[1], total) };
    mx_splice(c, f, 1, e, nk, 3);
    return true;
}
// 식 하나(괄호로 싼 폼이거나 잎). 안쪽부터 옮겨 적는다.
static void mx_expr(mx_t *c, low_cst_t **slot) {
    low_cst_t *n = *slot;
    if (!n || n->kind == LOW_CST_ATOM) return;
    if (n->kind == LOW_CST_BLOCK) { mx_block(c, n); return; }
    low_cst_t *f = n;
    while (f->kind == LOW_CST_GROUP && f->nkids == 1) f = f->kids[0];
    if (f->kind != LOW_CST_FORM || !f->nkids) { for (proven_size_t i = 0; i < f->nkids; i++) mx_expr(c, &f->kids[i]); return; }
    if (mx_atom(f->kids[0]) && f->kids[0]->tok.kw != LOW_KW_NONE && f->kids[0]->tok.kw != LOW_KW_LIT && f->kids[0]->tok.kw != LOW_KW_DYN) { mx_stmt(c, f); return; }   // `dyn` 은 값이다(RFC-0159)
    proven_size_t before = f->nkids, e = f->nkids;
    mx_run(c, f, 0, &e, false);
    if (before > 1 && f->nkids == 1) *slot = f->kids[0];   // `dim m. 1 .` → 4 · `flat m. .` → m: 폼이 값 하나가 됐다
}
// 구조체 리터럴의 몸 — 칸이 matrix 이면 그 값은 같은 모양의 `lit matrix`
static void mx_struct_lit(mx_t *c, proven_u8str_view_t sname, low_cst_t *blk) {
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        low_cst_t *fl = blk->kids[j];
        if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !mx_atom(fl->kids[0])) continue;
        const mx_field_t *fd = NULL;
        for (proven_size_t i = 0; i < c->nflds; i++)
            if (mx_veq(c->flds[i].sname, sname) && mx_veq(c->flds[i].fname, fl->kids[0]->tok.lex)) fd = &c->flds[i];
        low_cst_t *v = (low_cst_t *)mx_inner(fl->kids[1]);
        mx_shape_t sh;
        if (fd && fd->ty.kind == MT_MATRIX && fl->nkids == 2 && mx_lit(c, v, &sh)) {
            if (!mx_same(&sh, &fd->ty.sh))
                mx_fail(c, v->kids[0], "E-MATRIX-SHAPE", "the `lit matrix` has a different shape from the field it fills — the number of dimensions and every size must agree");
            continue;
        }
        proven_size_t e = fl->nkids;
        mx_run(c, fl, 1, &e, false);
    }
}
// ★★ W-20261115-0229 D6 (RFC-0144 §8-4 · M12 ⓑ · 소유자 «matrix의 … 크기 저절로 풀기는 지금 구현») — **부르는 쪽이 크기를 적지 않으면 인자의 모양에서 푼다.**
//   `fn sum input comptime r usize . input comptime c usize . input m matrix 2 r c u32 .` 를 `sum small. .` 로 부르면 `sum 2 2 small. .` 로 바꿔 적는다.
//   푸는 것은 matrix 입력의 크기로 쓰인 번역 시점 값 입력뿐이다(타입 입력 · 다른 값 입력은 적어야 한다). 그 넷을 **모두** 뺐을 때만 푼다 — 몇은 적고 몇은
//   빼면 어느 자리가 빠졌는지 글자로 갈리지 않는다. 같은 이름이 두 입력에 쓰이면(`a matrix 2 r c` · `b matrix 2 c r`) 첫 자리에서 풀고, 나머지는
//   아래의 견줌(mx_check_call)이 그 수로 본다 — 푸는 일이 검사를 지우지 않는다.
static void mx_infer_sizes(mx_t *c, low_cst_t *parent, proven_size_t s, proven_size_t *e) {
    proven_size_t na = *e - s - 1;
    proven_u8str_view_t nm = mx_bare(parent->kids[s]->tok.lex);
    const mx_sig_t *hit = NULL; unsigned nhit = 0;
    bool inf[MX_MAXP];
    for (proven_size_t g = 0; g < c->nsigs; g++) {
        const mx_sig_t *sg = &c->sigs[g];
        if (!sg->any || !mx_veq(sg->name, nm)) continue;
        unsigned ninf = 0;
        for (unsigned q = 0; q < sg->np; q++) {
            inf[q] = false;
            if (!sg->pcomp[q]) continue;
            for (unsigned p = 0; p < sg->np && !inf[q]; p++)
                if (sg->pty[p].kind == MT_MATRIX)
                    for (unsigned d = 0; d < sg->pty[p].sh.k; d++)
                        if (mx_name(sg->pty[p].sh.d[d]) && mx_veq(sg->pty[p].sh.d[d]->tok.lex, sg->pname[q])) { inf[q] = true; break; }
            ninf += inf[q];
        }
        if (ninf && na + ninf == sg->np) { hit = sg; nhit++; }
    }
    if (nhit != 1) return;
    const mx_sig_t *sg = hit;
    for (unsigned q = 0; q < sg->np; q++) {               // inf 를 hit 의 것으로 다시 잰다(위의 고리가 덮었다)
        inf[q] = false;
        if (!sg->pcomp[q]) continue;
        for (unsigned p = 0; p < sg->np && !inf[q]; p++)
            if (sg->pty[p].kind == MT_MATRIX)
                for (unsigned d = 0; d < sg->pty[p].sh.k; d++)
                    if (mx_name(sg->pty[p].sh.d[d]) && mx_veq(sg->pty[p].sh.d[d]->tok.lex, sg->pname[q])) { inf[q] = true; break; }
    }
    // 입력 차례 q → 부르는 쪽의 인자(빠진 자리는 -1)
    int map[MX_MAXP]; proven_size_t next = 0;
    for (unsigned q = 0; q < sg->np; q++) map[q] = inf[q] ? -1 : (int)(s + 1 + next++);
    low_cst_t *fill[MX_MAXP] = { NULL };
    for (unsigned q = 0; q < sg->np; q++) {
        if (!inf[q]) continue;
        for (unsigned p = 0; p < sg->np && !fill[q]; p++) {
            if (sg->pty[p].kind != MT_MATRIX || map[p] < 0) continue;
            mx_shape_t ash;
            if (!mx_is_matrix(c, parent->kids[map[p]], &ash) || ash.k != sg->pty[p].sh.k) continue;
            for (unsigned d = 0; d < ash.k; d++)
                if (mx_name(sg->pty[p].sh.d[d]) && mx_veq(sg->pty[p].sh.d[d]->tok.lex, sg->pname[q])) { fill[q] = mx_copy(c, ash.d[d]); break; }
        }
        if (!fill[q]) return;                                // 모양을 모르는 인자 — 풀지 않는다(아래의 견줌이 말한다)
    }
    low_cst_t *nk[MX_MAXP + 1];
    proven_size_t w = 0;
    for (unsigned q = 0; q < sg->np; q++) nk[w++] = inf[q] ? fill[q] : parent->kids[map[q]];
    mx_splice(c, parent, s + 1, *e, nk, w);
    *e = s + 1 + w;
}
// parent 의 자식 [s, *e) 가 값 하나다: 잎 하나이거나, 머리와 인자들의 평평한 호출. 옮겨 적으면 *e 가 바뀐다.
static void mx_run(mx_t *c, low_cst_t *parent, proven_size_t s, proven_size_t *e, bool whole_ok) {
    if (s >= *e) return;
    // ★ 2026-11-20 (W-20261120-1549 · RFC-0159 §9-12) — `dyn <받는 값> <op>. <인자>* .` 는 처리기가 지은 고르는 op `<트레이트>__object.<op>` 을
    //   받는 값과 인자로 부르는 것이다(옮겨 적기는 이 걸음 뒤에 돈다). 머리를 op 이름으로 · 인자를 [받는 값, 나머지] 로 보고 서명과 견준다 —
    //   그래야 `matrix` 를 받는 트레이트 op 에 행렬을 통째로 넘길 수 있다(전엔 E-MATRIX-USE).
    //   `method <받는 값> <op>. <인자>* .` 도 꼴이 같다 — 전엔 머리를 `method` 로 읽어 «matrix 를 받지 않는 op» 이라 거절했다(dyn 과 함께 고쳤다).
    if (mx_atom(parent->kids[s]) && (parent->kids[s]->tok.kw == LOW_KW_DYN || mx_is(parent->kids[s], "method")) && s + 2 < *e && mx_atom(parent->kids[s + 2])) {
        low_cst_t *args[MX_MAXP]; proven_size_t na = 0;
        bool am[MX_MAXP] = { false }; mx_shape_t as[MX_MAXP];
        for (proven_size_t i = s + 1; i < *e && na < MX_MAXP; i++) {
            if (i == s + 2) continue;                         // op 이름
            am[na] = mx_is_matrix(c, parent->kids[i], &as[na]);
            args[na++] = parent->kids[i];
        }
        for (proven_size_t i = s + 1; i < *e; i++) if (i != s + 2 && !mx_is_matrix(c, parent->kids[i], NULL)) mx_expr(c, &parent->kids[i]);
        if (c->failed) return;
        mx_check_call(c, parent->kids[s + 2], args, na, am, as);
        return;
    }
    // 구조체 리터럴 `lit <이름> do … end` 은 칸마다 본다
    if (mx_atom(parent->kids[s]) && parent->kids[s]->tok.kw == LOW_KW_LIT && s + 1 < *e && parent->kids[s + 1]->kind == LOW_CST_FORM &&
        parent->kids[s + 1]->nkids >= 2 && mx_name(parent->kids[s + 1]->kids[0]) &&
        parent->kids[s + 1]->kids[parent->kids[s + 1]->nkids - 1]->kind == LOW_CST_BLOCK) {
        low_cst_t *sl = parent->kids[s + 1];
        mx_struct_lit(c, mx_bare(sl->kids[0]->tok.lex), sl->kids[sl->nkids - 1]);
        return;
    }
    if (parent->kind == LOW_CST_FORM && s == 0 && mx_name(parent->kids[0]) && *e >= 2 && parent->kids[*e - 1]->kind == LOW_CST_BLOCK &&
        mx_struct_known(c, mx_bare(parent->kids[0]->tok.lex))) {   // 괄호 안의 `<이름> do … end`
        mx_struct_lit(c, mx_bare(parent->kids[0]->tok.lex), parent->kids[*e - 1]);
        return;
    }
    if (mx_name(parent->kids[s]) && !mx_bound(c, parent->kids[s]->tok.lex)) mx_infer_sizes(c, parent, s, e);
    // 인자가 matrix 인가는 **옮겨 적기 전에** 본다 — `total flat t. . .` 의 인자는 matrix 가 아니라 그것을 편 줄이다
    bool am[MX_MAXP] = { false }; mx_shape_t as[MX_MAXP];
    for (proven_size_t a = 0; s + 1 + a < *e && a < MX_MAXP; a++) am[a] = mx_is_matrix(c, parent->kids[s + 1 + a], &as[a]);
    for (proven_size_t i = s + 1; i < *e; i++) mx_expr(c, &parent->kids[i]);
    if (c->failed) return;
    if (*e - s == 1) {
        mx_expr(c, &parent->kids[s]);
        if (!whole_ok && mx_is_matrix(c, parent->kids[s], NULL) && mx_inner(parent->kids[s])->kind == LOW_CST_ATOM)
            mx_fail(c, mx_inner(parent->kids[s]), "E-MATRIX-USE",
                    "a `matrix` stands whole only in these places: `idx m. i. j. .` (one index per dimension), `row m. i. .`, `dim m. 0 .`, `flat m. .`, an argument of an op whose input has the same shape, and the `return` of an op whose output has the same shape");
        return;
    }
    low_cst_t *head = parent->kids[s];
    low_cst_t *out[16]; proven_size_t nout = 0;
    if (mx_lower_call(c, head, parent->kids + s + 1, *e - s - 1, am, as, out, &nout)) {
        mx_splice(c, parent, s, *e, out, nout);
        *e = s + nout;
        return;
    }
    if (c->failed) return;
    if (mx_atom(head)) mx_check_call(c, head, parent->kids + s + 1, *e - s - 1, am, as);
}
// 값의 머리가 op 의 호출(또는 맨 이름)이면 그 이름의 마디를 돌려준다
static const low_cst_t *mx_value_head(const low_cst_t *parent, proven_size_t s, proven_size_t e) {
    if (s >= e) return NULL;
    const low_cst_t *n = parent->kids[s];
    if (e - s == 1) { n = mx_inner(n); if (n && n->kind == LOW_CST_FORM && n->nkids) n = n->kids[0]; }
    return mx_name(n) ? n : NULL;
}
// 그 이름의 op 가 내는 matrix 의 모양. bare: 인자도 한정도 없는 이름 — 제 파일의 op 만 본다(지역 이름일 수 있다).
static bool mx_callee_out(const mx_t *c, const low_cst_t *head, bool bare, bool *known, bool *all_mx, mx_shape_t *first) {
    proven_u8str_view_t nm = mx_bare(head->tok.lex);
    bool k = false, all = true, got = false;
    for (proven_size_t g = 0; g < c->nsigs; g++) {
        const mx_sig_t *sg = &c->sigs[g];
        if (!mx_veq(sg->name, nm)) continue;
        if (bare && nm.size == head->tok.lex.size && sg->file != head->file) continue;
        k = true;
        if (sg->out.kind == MT_MATRIX) { if (!got) { *first = sg->out.sh; got = true; } }
        else all = false;
    }
    *known = k; *all_mx = k && all;
    return got;
}
static bool mx_callee_gives(const mx_t *c, const low_cst_t *head, const mx_shape_t *want) {
    proven_u8str_view_t nm = mx_bare(head->tok.lex);
    for (proven_size_t g = 0; g < c->nsigs; g++)
        if (mx_veq(c->sigs[g].name, nm) && c->sigs[g].out.kind == MT_MATRIX && mx_same(&c->sigs[g].out.sh, want)) return true;
    return false;
}
// matrix 타입의 낱말 [at, end) 를 `array t N` 으로
static bool mx_type_to_array(mx_t *c, low_cst_t *parent, proven_size_t at, proven_size_t end, const mx_shape_t *sh, const char *where) {
    if (!mx_literal(sh)) {
        mx_fail(c, parent->kids[at], "E-MATRIX-TYPE", "{} writes every size of a `matrix` as a number — a size that is a translation-time input stands only in an op's `input`", proven_arg_cstr(where));
        return false;
    }
    low_cst_t *nk[3] = { mx_word(c, parent->kids[at], "array"), parent->kids[at + 1], mx_number(c, parent->kids[at], mx_total(sh, 0)) };
    mx_splice(c, parent, at, end, nk, 3);
    return true;
}

static void mx_let(mx_t *c, low_cst_t *f) {
    proven_size_t b = 0, n = f->nkids;
    for (proven_size_t i = 2; i < n; i++) if (mx_atom(f->kids[i]) && f->kids[i]->tok.kw == LOW_KW_BE) { b = i; break; }
    if (!b || !mx_atom(f->kids[1])) { for (proven_size_t i = 1; i < n; i++) mx_expr(c, &f->kids[i]); return; }
    proven_size_t ve = n;
    if (ve > b + 1 && f->kids[ve - 1]->kind == LOW_CST_FORM && f->kids[ve - 1]->nkids && mx_atom(f->kids[ve - 1]->kids[0]) &&
        f->kids[ve - 1]->kids[0]->tok.kw == LOW_KW_ELSE) ve--;
    proven_size_t ts = b + 1, te = ts, at = 0;
    mx_ty_t decl = mx_ty_read(c, f->kids, ts, ve, &at, &te);
    if (decl.kind != MT_MATRIX) {
        proven_size_t z = low_tyctx_type_end(c->tyc, f->kids, ts, ve);
        te = (z == (proven_size_t)-1 || z >= ve) ? ts : z;   // 끝까지가 타입이면 값이 없다 — 그것은 타입이 아니라 값이다
        if (te > ts && decl.kind == MT_NONE) decl = mx_ty_read(c, f->kids, ts, te, NULL, NULL);
        if (te == ts) decl.kind = MT_NONE;
    }
    proven_size_t vs = te;
    mx_shape_t lsh; bool has_lit = false;
    low_cst_t *litf = NULL;
    if (ve - vs == 1) {                                  // 나열 리터럴은 파서가 괄호로 싸서 준다
        litf = (low_cst_t *)mx_inner(f->kids[vs]);
        if (!litf || litf->kind != LOW_CST_FORM || !litf->nkids) litf = NULL;
    }
    if (litf && litf->nkids >= 2 && mx_atom(litf->kids[0]) && litf->kids[0]->tok.kw == LOW_KW_LIT && mx_is(litf->kids[1], "matrix"))
        has_lit = mx_lit(c, litf, &lsh);
    if (c->failed) return;
    mx_ty_t bound = decl;
    const low_cst_t *vh0 = mx_value_head(f, vs, ve);
    if (vh0 && mx_is(vh0, "face")) {                     // D5 — 면 보기를 이름에 묶는다: `let f [mut] matrix k' d… t face m. i… . .`
        mx_ty_t fty = { .kind = MT_NONE };
        if (ve - vs == 1) fty = mx_ty_of(c, f->kids[vs]);
        else if (ve - vs >= 3) {
            mx_ty_t x = mx_ty_of(c, f->kids[vs + 1]);
            unsigned j = (unsigned)(ve - vs - 2);
            if (x.kind == MT_MATRIX && j >= 1 && j + 2 <= x.sh.k) fty = mx_face_ty(&x.sh, j);
        }
        if (fty.kind != MT_MATRIX) {
            const low_cst_t *fa = ve - vs == 1 ? mx_inner(f->kids[vs]) : NULL;
            const low_cst_t *m0 = fa ? (fa->kind == LOW_CST_FORM && fa->nkids >= 2 ? fa->kids[1] : NULL) : (ve - vs >= 2 ? f->kids[vs + 1] : NULL);
            if (m0 && mx_is_matrix(c, m0, NULL)) {
                mx_fail(c, vh0, "E-MATRIX-INDEX", "`face <matrix>. i1 … ij .` takes 1 to k-2 indexes for a matrix of k dimensions and gives the matrix of the dimensions that remain — "
                        "two or more; with k-1 indexes the rest is one row, `row m. i. .`");
                return;
            }
        }
        if (fty.kind == MT_MATRIX) {
            if (f->kids[0]->tok.kw == LOW_KW_VAR) {
                mx_fail(c, f->kids[0], "E-MATRIX-USE", "a `face` borrows the matrix it looks into, so it is bound with `let` (`let f [mut] matrix … face m. i. . .`) — a `var` would be a second owner of the same elements");
                return;
            }
            if (decl.kind != MT_MATRIX) {
                mx_fail(c, vh0, "E-MATRIX-SHAPE", "a `face` is a matrix — bind it to a name declared with its shape: `let f matrix <dimensions left> <their sizes> <element> face m. i. . .` (`mut matrix` to write through it)");
                return;
            }
            if (!mx_same(&decl.sh, &fty.sh)) {
                char want[48], got[48]; mx_shape_text(&decl.sh, want, sizeof want); mx_shape_text(&fty.sh, got, sizeof got);
                mx_fail(c, vh0, "E-MATRIX-SHAPE", "this name has shape `{}`, and the `face` gives shape `{}` — the dimensions that remain after the indexes, with their sizes",
                        proven_arg_cstr(want), proven_arg_cstr(got));
                return;
            }
            proven_size_t e2 = ve;
            if (ve - vs > 1) mx_run(c, f, vs, &e2, true); else mx_expr(c, &f->kids[vs]);
            if (c->failed) return;
            low_cst_t *nk[2] = { mx_word(c, f->kids[at], "slice"), f->kids[at + 1] };   // 빌린 줄 — `mut` 이 앞에 있으면 `mut slice`
            mx_splice(c, f, at, te, nk, 2);
            bound = decl; bound.view = true;
            mx_bind(c, f->kids[1]->tok.lex, bound);
            return;
        }
    }
    if (decl.kind == MT_MATRIX) {
        const low_cst_t *vh = mx_value_head(f, vs, ve);
        if (has_lit) {
            if (!mx_same(&decl.sh, &lsh)) { mx_fail(c, litf->kids[0], "E-MATRIX-SHAPE", "the `lit matrix` has a different shape from the type written before it — the number of dimensions and every size must agree"); return; }
            mx_splice(c, f, at, te, NULL, 0);            // 뒤의 걸음은 나열 리터럴의 타입을 리터럴에서 읽는다
        } else {
            if (litf && mx_atom(litf->kids[0]) && litf->kids[0]->tok.kw == LOW_KW_LIT) {
                mx_fail(c, litf->kids[0], "E-MATRIX-SHAPE", "this name is a `matrix`, so its value is a `lit matrix` of the same shape (or an op that returns that shape)"); return;
            }
            if (vh && ve - vs == 1 && mx_atom(f->kids[vs]) && mx_lookup(c, vh->tok.lex).kind == MT_MATRIX) {
                mx_fail(c, vh, "E-MATRIX-USE", "a `matrix` is not copied by binding it to another name — pass it to an op, or build the new one with `lit matrix … _ .` and fill it"); return;
            }
            if (!vh) { mx_fail(c, f->kids[vs < ve ? vs : b], "E-MATRIX-SHAPE", "the value of a `matrix` name is a `lit matrix` of the same shape, or a call of an op whose output is that shape"); return; }
            if (!mx_callee_gives(c, vh, &decl.sh)) {
                bool known, all; mx_shape_t fs; char want[48] = "", got[48] = "";
                bool has = mx_callee_out(c, vh, false, &known, &all, &fs);
                mx_shape_text(&decl.sh, got, sizeof got);
                if (has) mx_shape_text(&fs, want, sizeof want);
                mx_fail(c, vh, "E-MATRIX-SHAPE", "this `matrix` name has shape `{}`, but its value `{}` {}{}{} — the shapes must be the same", proven_arg_cstr(got),
                        low_sv((const char *)vh->tok.lex.ptr, (int)(vh->tok.lex.size > 40 ? 40 : vh->tok.lex.size)),
                        proven_arg_cstr(!known ? "is neither a `matrix` name here nor an op of this program" : has ? "returns shape `" : "does not return a `matrix`"),
                        proven_arg_cstr(has ? want : ""), proven_arg_cstr(has ? "`" : ""));
                return;
            }
            proven_size_t e2 = ve;
            if (ve - vs > 1) { mx_run(c, f, vs, &e2, true); }
            else mx_expr(c, &f->kids[vs]);
            if (c->failed) return;
            if (!mx_type_to_array(c, f, at, te, &decl.sh, "a binding")) return;
        }
    } else if (decl.kind == MT_NONE && ve - vs >= 2 && mx_atom(f->kids[vs]) && f->kids[vs]->tok.kw == LOW_KW_LIT &&
               f->kids[vs + 1]->kind == LOW_CST_FORM && f->kids[vs + 1]->nkids && mx_name(f->kids[vs + 1]->kids[0]) &&
               mx_struct_known(c, mx_bare(f->kids[vs + 1]->kids[0]->tok.lex))) {
        // 타입을 안 적은 구조체 리터럴 — `var z lit board do … end .`: 이름의 타입은 그 구조체다
        bound = (mx_ty_t){ .kind = MT_STRUCT, .sname = mx_bare(f->kids[vs + 1]->kids[0]->tok.lex) };
        proven_size_t e2 = ve;
        mx_run(c, f, vs, &e2, false);
    } else if (decl.kind == MT_NONE && litf && litf->nkids >= 3 && mx_atom(litf->kids[0]) && litf->kids[0]->tok.kw == LOW_KW_LIT &&
               (mx_is(litf->kids[1], "array") || mx_is(litf->kids[1], "slice")) && mx_name(litf->kids[2]) &&
               mx_struct_known(c, mx_bare(litf->kids[2]->tok.lex))) {
        // 타입을 안 적은 구조체의 나열 — `let bs lit array board 2 a. b. .`: 이름의 타입은 그 구조체의 줄이다
        bound = (mx_ty_t){ .kind = MT_LIST, .sname = mx_bare(litf->kids[2]->tok.lex) };
        mx_expr(c, &f->kids[vs]);
    } else if (has_lit) {
        bound = (mx_ty_t){ .kind = MT_MATRIX, .sh = lsh };
        if (te > ts) { mx_fail(c, f->kids[ts], "E-MATRIX-SHAPE", "the value is a `lit matrix`, and the type written before it is not a `matrix` of that shape"); return; }
    } else {
        const low_cst_t *vh = mx_value_head(f, vs, ve);
        bool known = false, all = false; mx_shape_t fs;
        if (vh && !mx_bound(c, vh->tok.lex) && mx_callee_out(c, vh, ve - vs == 1 && mx_atom(f->kids[vs]), &known, &all, &fs) && all) {
            char shs[48]; mx_shape_text(&fs, shs, sizeof shs);
            mx_fail(c, vh, "E-MATRIX-SHAPE", "`{}` returns a `matrix` (shape `{}`), and this place is not a `matrix` of that shape — bind it to a name declared with that shape, or return it from an op whose `output` is that shape",
                    low_sv((const char *)vh->tok.lex.ptr, (int)(vh->tok.lex.size > 40 ? 40 : vh->tok.lex.size)), proven_arg_cstr(shs));
            return;
        }
        proven_size_t e2 = ve;
        mx_run(c, f, vs, &e2, false);
    }
    if (f->nkids && f->kids[f->nkids - 1]->kind == LOW_CST_FORM && f->kids[f->nkids - 1]->nkids && mx_atom(f->kids[f->nkids - 1]->kids[0]) &&
        f->kids[f->nkids - 1]->kids[0]->tok.kw == LOW_KW_ELSE) mx_stmt(c, f->kids[f->nkids - 1]);
    mx_bind(c, f->kids[1]->tok.lex, bound);
}
static void mx_return(mx_t *c, low_cst_t *f) {
    proven_size_t s = 1, e = f->nkids;
    bool mo = c->cur && c->cur->out.kind == MT_MATRIX;
    if (s >= e) return;
    const low_cst_t *vh = mx_value_head(f, s, e);
    mx_shape_t vsh = { 0 };
    bool single = e - s == 1;
    const low_cst_t *v0 = single ? mx_inner(f->kids[s]) : NULL;
    bool name_mx = v0 && mx_name(v0) && mx_lookup(c, v0->tok.lex).kind == MT_MATRIX && mx_is_matrix(c, v0, &vsh);
    bool field_mx = v0 && v0->kind == LOW_CST_FORM && v0->nkids && mx_is(v0->kids[0], "field") && mx_is_matrix(c, v0, &vsh);
    const low_cst_t *litn = single ? mx_inner(f->kids[s]) : f->kids[s];
    bool is_lit = litn && ((litn->kind == LOW_CST_FORM && litn->nkids && mx_atom(litn->kids[0]) && litn->kids[0]->tok.kw == LOW_KW_LIT) || (mx_atom(litn) && litn->tok.kw == LOW_KW_LIT));
    if ((name_mx && mx_lookup(c, v0->tok.lex).view) || (vh && mx_is(vh, "face"))) {   // D5
        mx_fail(c, vh ? vh : f->kids[0], "E-MATRIX-USE", "a `face` borrows the matrix it looks into and does not leave the op — return a matrix name of the op's own, or pass the face to an op whose input has its shape");
        return;
    }
    if (name_mx || field_mx) {
        if (!mo || !mx_same(&c->cur->out.sh, &vsh)) mx_fail(c, mx_inner(f->kids[s])->kind == LOW_CST_ATOM ? mx_inner(f->kids[s]) : f->kids[0], "E-MATRIX-SHAPE", "this `return` gives a `matrix`, and the op's `output` does not declare the same shape");
        return;
    }
    if (mo && !is_lit) {
        if (!vh) { mx_fail(c, f->kids[0], "E-MATRIX-SHAPE", "this op's `output` is a `matrix`, so `return` gives a `matrix` name of that shape or a call of an op that returns that shape"); return; }
        if (!mx_callee_gives(c, vh, &c->cur->out.sh)) {
            bool known, all; mx_shape_t fs; char want[48] = "", got[48] = "";
            bool has = mx_callee_out(c, vh, false, &known, &all, &fs);
            mx_shape_text(&c->cur->out.sh, got, sizeof got);
            if (has) mx_shape_text(&fs, want, sizeof want);
            mx_fail(c, vh, "E-MATRIX-SHAPE", "this op's `output` is a `matrix` of shape `{}`, but its value `{}` {}{}{} — the shapes must be the same", proven_arg_cstr(got),
                    low_sv((const char *)vh->tok.lex.ptr, (int)(vh->tok.lex.size > 40 ? 40 : vh->tok.lex.size)),
                    proven_arg_cstr(!known ? "is neither a `matrix` name here nor an op of this program" : has ? "returns shape `" : "does not return a `matrix`"),
                    proven_arg_cstr(has ? want : ""), proven_arg_cstr(has ? "`" : ""));
            return;
        }
        mx_run(c, f, s, &e, true);
        return;
    }
    if (!mo && vh && !mx_bound(c, vh->tok.lex)) {
        bool known = false, all = false; mx_shape_t fs;
        if (mx_callee_out(c, vh, single && mx_atom(f->kids[s]), &known, &all, &fs) && all) {
            char shs[48]; mx_shape_text(&fs, shs, sizeof shs);
            mx_fail(c, vh, "E-MATRIX-SHAPE", "`{}` returns a `matrix` (shape `{}`), and this place is not a `matrix` of that shape — bind it to a name declared with that shape, or return it from an op whose `output` is that shape",
                    low_sv((const char *)vh->tok.lex.ptr, (int)(vh->tok.lex.size > 40 ? 40 : vh->tok.lex.size)), proven_arg_cstr(shs));
            return;
        }
    }
    mx_run(c, f, s, &e, false);
}
static proven_size_t mx_run_end(const low_cst_t *f, proven_size_t s) {   // 값이 끝나는 자리 — 블록이나 실패 절 앞
    proven_size_t e = s;
    while (e < f->nkids && f->kids[e]->kind != LOW_CST_BLOCK &&
           !(f->kids[e]->kind == LOW_CST_FORM && f->kids[e]->nkids && mx_atom(f->kids[e]->kids[0]) && f->kids[e]->kids[0]->tok.kw != LOW_KW_NONE &&
             f->kids[e]->kids[0]->tok.kw != LOW_KW_LIT) &&
           !(mx_atom(f->kids[e]) && (f->kids[e]->tok.kw == LOW_KW_ELSE || f->kids[e]->tok.kw == LOW_KW_DO))) e++;
    return e;
}
static void mx_op(mx_t *c, low_cst_t *f);
static void mx_stmt(mx_t *c, low_cst_t *f) {
    if (!f || c->failed) return;
    if (f->kind != LOW_CST_FORM || !f->nkids) { mx_expr(c, &f); return; }
    if (mx_is_op(f)) { mx_op(c, f); return; }
    if (mx_is_struct(f)) return;                         // 칸은 이미 옮겨 적었다
    low_cst_t *h = f->kids[0];
    low_kw_t kw = mx_atom(h) ? h->tok.kw : LOW_KW_NONE;
    if (kw == LOW_KW_LET || kw == LOW_KW_VAR) { mx_let(c, f); return; }
    if (kw == LOW_KW_RETURN) { mx_return(c, f); return; }
    proven_size_t mark = c->nenv, s = 1;
    if (kw == LOW_KW_FOR) {
        if (f->nkids >= 2 && mx_atom(f->kids[1])) mx_bind(c, f->kids[1]->tok.lex, (mx_ty_t){ .kind = MT_NONE });
        for (proven_size_t i = 2; i < f->nkids; i++) {
            if (f->kids[i]->kind == LOW_CST_BLOCK) continue;
            if (mx_inner(f->kids[i])->kind == LOW_CST_ATOM && mx_is_matrix(c, f->kids[i], NULL)) {
                mx_fail(c, mx_inner(f->kids[i]), "E-MATRIX-USE", "`for` does not walk a `matrix` — count the dimensions (`repeat r u64 dim m. 0 . do …`), walk one row (`for x row m. r. . do …`) or all the elements as one row (`for x flat m. . do …`)");
                return;
            }
        }
        s = 2;
    } else if (kw == LOW_KW_SET) {
        if (f->nkids >= 2) {
            if (mx_inner(f->kids[1])->kind == LOW_CST_ATOM && mx_is_matrix(c, f->kids[1], NULL)) {
                mx_fail(c, mx_inner(f->kids[1]), "E-MATRIX-USE", "`set` writes one element of a `matrix` — `set idx m. i. j. . v .`; a whole matrix is not assigned");
                return;
            }
            mx_expr(c, &f->kids[1]);
        }
        s = 2;
    } else if ((kw == LOW_KW_NONE || kw == LOW_KW_DYN) && mx_atom(h)) s = 0;   // 문장으로 선 호출(`dyn o. f. m. .` 도 — RFC-0159)
    proven_size_t e = mx_run_end(f, s);
    if (kw == LOW_KW_FOR) { for (proven_size_t i = s; i < e; i++) mx_expr(c, &f->kids[i]); }
    else if (e > s) { proven_size_t e2 = e; mx_run(c, f, s, &e2, false); e = e2; }
    for (proven_size_t i = e; i < f->nkids && !c->failed; i++) {
        low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_BLOCK) mx_block(c, k);
        else if (k->kind == LOW_CST_FORM) mx_stmt(c, k);
        else if (k->kind == LOW_CST_GROUP) mx_expr(c, &f->kids[i]);
    }
    c->nenv = mark;
}
static void mx_block(mx_t *c, low_cst_t *blk) {
    proven_size_t mark = c->nenv;
    for (proven_size_t i = 0; i < blk->nkids && !c->failed; i++) {
        if (blk->kids[i]->kind == LOW_CST_FORM) mx_stmt(c, blk->kids[i]);
        else mx_expr(c, &blk->kids[i]);
    }
    c->nenv = mark;
}
// op 하나 — 머리의 matrix 타입을 옮겨 적고, 입력과 이름 붙은 결과를 묶은 채로 몸을 걷는다
static void mx_op(mx_t *c, low_cst_t *f) {
    const mx_sig_t *sg = mx_sig_of(c, f), *save = c->cur;
    proven_size_t mark = c->nenv, tmark = low_tyctx_enter(c->tyc, f);
    low_op_header_t h = low_op_header(f);
    if (sg) {
        for (unsigned q = 0; q < sg->np; q++) mx_bind(c, sg->pname[q], sg->pty[q]);
        if (sg->out.kind == MT_MATRIX && h.out_e > h.out_s + 1 && mx_name(f->kids[h.out_s]) && !mx_is(f->kids[h.out_s], "matrix"))
            mx_bind(c, f->kids[h.out_s]->tok.lex, sg->out);
    }
    c->cur = sg;
    for (proven_size_t i = 2; i < f->nkids && !c->failed; i++)           // 계약 안의 `dim m. 0 .` · `idx …` — 아래에서 짓는 계약보다 먼저
        if (f->kids[i]->kind == LOW_CST_GROUP) mx_expr(c, &f->kids[i]);
    // 뒤에서부터 옮겨 적는다 — 앞의 자리가 밀리지 않는다
    struct { proven_size_t s, e; int q; } sp[MX_MAXP + 1]; unsigned nsp = 0;
    for (proven_size_t q = 0; q < h.np && q < MX_MAXP; q++) { sp[nsp].s = h.p[q].ts; sp[nsp].e = h.p[q].te; sp[nsp].q = (int)q; nsp++; }
    if (h.out_e > h.out_s) { sp[nsp].s = h.out_s; sp[nsp].e = h.out_e; sp[nsp].q = -1; nsp++; }
    for (unsigned a = 0; a < nsp; a++)
        for (unsigned b = a + 1; b < nsp; b++)
            if (sp[b].s > sp[a].s) { __typeof__(sp[0]) t = sp[a]; sp[a] = sp[b]; sp[b] = t; }
    for (unsigned a = 0; a < nsp && !c->failed; a++) {
        proven_size_t at = 0, end = 0;
        mx_ty_t t = mx_ty_read(c, f->kids, sp[a].s, sp[a].e, &at, &end);
        if (t.kind != MT_MATRIX && sp[a].q < 0 && sp[a].e > sp[a].s + 1) t = mx_ty_read(c, f->kids, sp[a].s + 1, sp[a].e, &at, &end);
        if (t.kind != MT_MATRIX) continue;
        if (mx_literal(&t.sh) || sp[a].q < 0) { (void)mx_type_to_array(c, f, at, end, &t.sh, "an op's `output`"); continue; }
        // 크기가 이름인 입력 — `slice t`. 길이의 진입 계약은 짓지 않는다: 이 자리에 올 수 있는 것은 부르는 쪽에서 모양을 견준 matrix
        //   뿐이고(다른 것은 `E-MATRIX-SHAPE`), 원소 읽기는 `subslice` 가 실제 길이로 검사한다. 계약으로 적으면 단형화 뒤에
        //   `eq (len m) (mul 3 4)` 가 되는데 진입 검사는 그 식을 짓지 못한다(`W-CONTRACT-IGNORED`).
        low_cst_t *nk[2] = { mx_word(c, f->kids[at], "slice"), f->kids[at + 1] };
        mx_splice(c, f, at, end, nk, 2);
    }
    for (proven_size_t i = 2; i < f->nkids && !c->failed; i++)
        if (f->kids[i]->kind == LOW_CST_BLOCK) mx_block(c, f->kids[i]);
    c->cur = save; c->nenv = mark;
    low_tyctx_leave(c->tyc, tmark);
}
// 구조체의 칸 — `g matrix u32 2 3 4 .` → `g array u32 12 .`
static void mx_struct_fields(mx_t *c, low_cst_t *n) {
    if (!n) return;
    if (mx_is_struct(n)) {
        low_cst_t *blk = n->kids[n->nkids - 1];
        for (proven_size_t j = 0; j < blk->nkids && !c->failed; j++) {
            low_cst_t *fl = blk->kids[j];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2) continue;
            proven_size_t at = 0, end = 0;
            mx_ty_t t = mx_ty_read(c, fl->kids, 1, fl->nkids, &at, &end);
            if (t.kind == MT_MATRIX) (void)mx_type_to_array(c, fl, at, end, &t.sh, "a struct field");
        }
        return;
    }
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) mx_struct_fields(c, n->kids[i]);
}
// 남은 `matrix` 타입 — 받아 주는 자리가 아닌 곳에 적혔다
static void mx_sweep(mx_t *c, const low_cst_t *n) {
    if (!n || c->failed) return;
    unsigned long long k;
    for (proven_size_t i = 0; i + 2 < n->nkids; i++)
        if (mx_is(n->kids[i], "matrix") && mx_atom(n->kids[i + 1]) && mx_num(n->kids[i + 2], &k)) {
            mx_fail(c, n->kids[i], "E-MATRIX-USE", "a `matrix` type is written where a NAME is made — `let` / `var`, an op's `input`, an op's `output`, a struct field. It is not an element type, a type argument or an alias, and a `lit matrix` is the value of a binding or of a struct field");
            return;
        }
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) mx_sweep(c, n->kids[i]);
}

// 낱말 `matrix` 가 하나도 없으면 할 일이 없다 — 거의 모든 프로그램이 그렇다
static bool mx_mentions(const low_cst_t *n) {
    if (!n) return false;
    if (mx_is(n, "matrix")) return true;
    for (proven_size_t i = 0; i < n->nkids; i++) if (mx_mentions(n->kids[i])) return true;
    return false;
}
bool low_matrix_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    bool any = false;
    for (proven_size_t i = 0; i < pr->nforms && !any; i++) any = mx_mentions(pr->forms[i]);
    if (!any) return true;
    mx_t *c = (mx_t *)work.alloc_fn(work.ctx, sizeof(mx_t), alignof(mx_t)).value.ptr;
    if (!c) return true;
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = work, .out = pr };
    c->tyc = low_tyctx_open(pr, node_alloc, work);
    if (!c->tyc) return true;
    for (proven_size_t i = 0; i < pr->nforms; i++) mx_collect_names(c, pr->forms[i]);
    for (proven_size_t i = 0; i < pr->nforms; i++) mx_collect(c, pr->forms[i]);
    for (proven_size_t i = 0; i < pr->nforms && !c->failed; i++) mx_struct_fields(c, pr->forms[i]);
    for (proven_size_t i = 0; i < pr->nforms && !c->failed; i++) {
        // ★ 2026-11-20 (W-20261120-1549 · RFC-0159 §9-12) — 트레이트 블록의 줄은 서명이지 부름이 아니다. 문장으로 걸어 `tot input s self . input m matrix …` 를
        //   `tot` 의 부름으로 읽고 E-MATRIX-SHAPE 로 거절했다 — 트레이트 서명에 `matrix` 입력을 둘 수 없었다.
        low_cst_t *tf = pr->forms[i];
        if (tf && tf->kind == LOW_CST_FORM && tf->nkids && mx_atom(tf->kids[0]) && tf->kids[0]->tok.kw == LOW_KW_TRAIT) {
            // 서명의 `input <이름> matrix <원소> <k> <크기 k 개>` 는 op 머리와 같은 꼴 `slice <원소>` 로 적는다(길이 계약은 갖춘 타입의 op 이 진다)
            low_cst_t *blk = tf->kids[tf->nkids - 1];
            for (proven_size_t j = 0; blk && blk->kind == LOW_CST_BLOCK && j < blk->nkids; j++) {
                low_cst_t *sg = blk->kids[j];
                if (!sg || sg->kind != LOW_CST_FORM) continue;
                for (proven_size_t z = 2; z + 2 < sg->nkids; z++) {
                    unsigned long long kk = 0;
                    if (!(mx_is(sg->kids[z - 2], "input") && mx_is(sg->kids[z], "matrix") && mx_atom(sg->kids[z + 1]) && mx_num(sg->kids[z + 2], &kk))) continue;
                    if (z + 3 + kk > sg->nkids) continue;
                    low_cst_t **nk = (low_cst_t **)mx_alloc(c, sizeof(low_cst_t *) * sg->nkids);
                    if (!nk) continue;
                    proven_size_t m = 0;
                    for (proven_size_t q = 0; q < sg->nkids; q++) {
                        if (q > z + 1 && q < z + 3 + kk) continue;      // k 와 크기들을 뗀다
                        nk[m++] = q == z ? mx_word(c, sg->kids[q], "slice") : sg->kids[q];
                    }
                    (void)low_refit(&c->p, sg, nk, m);
                }
            }
            continue;
        }
        low_tyctx_form(c->tyc, pr->forms[i]);
        c->nenv = 0; c->cur = NULL;
        mx_stmt(c, pr->forms[i]);
    }
    for (proven_size_t i = 0; i < pr->nforms && !c->failed; i++) mx_sweep(c, pr->forms[i]);
    return !c->failed;
}

// ── 줄의 나열의 철자 (2026-10-29 · W-20261029-1531 · 소유자 «(가)로 권고대로 해 주세요. 관련 부분 다 고쳐주세요») ──
//   줄의 나열(RFC-0132 §13.10 · 정본 §6.2 (9a))의 값은 `slice (array t m)` 다. 그런데 철자는 `lit array (array t m) n <줄>… [_] .` 이라
//   머리가 `array` 를 말했다 — 정본 §6.2 (6) 의 «`lit array` 는 배열 값 · `lit slice` 는 슬라이스 값» 과 어긋났다. 이제 철자는
//   `lit slice (array t m) <줄>… .` 이다: 다른 슬라이스 나열처럼 개수를 적지 않고 `_` 가 없다(§6.2 (6a) — 0 인 줄은 `lit array t m _ .`).
//   이 패스는 새 철자를 뒤의 걸음이 아는 안쪽 꼴(`lit array (array t m) <줄 수> <줄>…` — 머리 낱말에 synth 표시)로 옮겨 적는다.
//   ★ 같은 날 RFC-0155 §8-3(배열 안의 배열) — 사람이 줄 수를 적은 `lit array n array m t <줄>… [_] .` 은 배열 안의 배열의 값이다(첫 판은
//   이 꼴을 옛 철자라 `E-LIT-ROWS-OLD` 로 거절했다). 안쪽 꼴이 같으므로 남은 줄 `_` 만 0 인 줄로 펼친다. 서식기는 그대로 둔다.
static bool rw_rowtype(const low_cst_t *n) {
    n = mx_inner(n);
    return n && n->kind == LOW_CST_FORM && n->nkids == 3 && mx_is(n->kids[0], "array");
}
static low_cst_t *rw_zero_row(mx_t *c, const low_cst_t *lit, const low_cst_t *rowty) {
    const low_cst_t *rt = mx_inner(rowty);
    low_cst_t *kk[5] = { mx_copy(c, lit->kids[0]), mx_word(c, lit->kids[1], "array"), mx_copy(c, rt->kids[1]), mx_copy(c, rt->kids[2]), mx_word(c, lit->kids[1], "_") };
    for (int i = 0; i < 5; i++) if (!kk[i]) return NULL;
    low_cst_t *f = low_node(&c->p, LOW_CST_FORM, lit->kids[0]->tok);
    if (!f) return NULL;
    f->file = lit->file; f->closer = lit->closer;
    (void)low_refit(&c->p, f, kk, 5);
    return f;
}
static void rw_walk(mx_t *c, low_cst_t *n, bool migrate) {
    if (!n || c->failed) return;
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]->kind != LOW_CST_ATOM) rw_walk(c, n->kids[i], migrate);
    if (n->kind != LOW_CST_FORM || n->nkids < 3 || !mx_atom(n->kids[0]) || n->kids[0]->tok.kw != LOW_KW_LIT ||
        mx_atom(n->kids[2]) || !rw_rowtype(n->kids[2])) return;
    if (mx_is(n->kids[1], "array") && !n->kids[1]->synth) {
        // ★ RFC-0155 §8-3 (2026-10-29 · 소유자 «배열 안의 배열도 넣는다») — `lit array 3 array 4 u8 <줄>… [_] .` 은 배열 안의 배열의 값이다
        //   (1.20 의 첫 판은 이 꼴을 «옛 줄의 나열» 이라 `E-LIT-ROWS-OLD` 로 거절했다). 안쪽 꼴은 줄의 나열과 같다 — 남은 줄 `_` 는 0 인 줄로 펼친다.
        if (migrate) return;
        unsigned long long cnt;
        if (n->nkids < 4 || !mx_num(n->kids[3], &cnt)) return;           // 꼴이 틀렸다 — 그대로 두고 검사가 말하게 한다
        proven_size_t e = n->nkids; bool tail = mx_is(n->kids[e - 1], "_");
        unsigned long long given = (unsigned long long)(e - 4 - (tail ? 1 : 0));
        if (given > cnt || (!tail && given != cnt)) return;
        unsigned long long zeros = tail ? cnt - given : 0;
        if (zeros > 4096) return;
        proven_size_t total = 4 + (proven_size_t)given + (proven_size_t)zeros;
        low_cst_t **kk = (low_cst_t **)mx_alloc(c, sizeof(low_cst_t *) * total);
        if (!kk) return;
        proven_size_t w = 0;
        kk[w++] = n->kids[0]; kk[w++] = mx_word(c, n->kids[1], "array"); kk[w++] = n->kids[2]; kk[w++] = n->kids[3];
        for (proven_size_t q = 4; q < 4 + (proven_size_t)given; q++) kk[w++] = n->kids[q];
        for (unsigned long long z = 0; z < zeros; z++) { kk[w] = rw_zero_row(c, n, n->kids[2]); if (!kk[w]) return; w++; }
        if (!kk[1]) return;
        (void)low_refit(&c->p, n, kk, w);              // 머리 낱말은 synth — 뒤의 걸음이 줄의 나열과 같은 안쪽 꼴로 읽는다
        return;
    }
    if (migrate || !mx_is(n->kids[1], "slice")) return;
    for (proven_size_t q = 3; q < n->nkids; q++)
        if (mx_is(n->kids[q], "_")) {
            mx_fail(c, n->kids[q], "E-LIT-COUNT",
                    "a list of rows is a slice list, and a slice list has no `_` — write each zero row as `lit array <m> <type> _ .`");
            return;
        }
    low_cst_t *nk[3] = { mx_word(c, n->kids[1], "array"), n->kids[2], mx_number(c, n->kids[1], (unsigned long long)(n->nkids - 3)) };
    if (!nk[0] || !nk[2]) return;
    mx_splice(c, n, 1, 3, nk, 3);
}
static bool rw_mentions(const low_cst_t *n) {
    if (!n) return false;
    if (n->kind == LOW_CST_FORM && n->nkids >= 3 && mx_atom(n->kids[0]) && n->kids[0]->tok.kw == LOW_KW_LIT &&
        !mx_atom(n->kids[2]) && rw_rowtype(n->kids[2])) return true;
    for (proven_size_t i = 0; i < n->nkids; i++) if (rw_mentions(n->kids[i])) return true;
    return false;
}
bool low_rows_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool migrate) {
    bool any = false;
    for (proven_size_t i = 0; i < pr->nforms && !any; i++) any = rw_mentions(pr->forms[i]);
    if (!any) return true;
    mx_t *c = (mx_t *)work.alloc_fn(work.ctx, sizeof(mx_t), alignof(mx_t)).value.ptr;
    if (!c) return true;
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = work, .out = pr };
    for (proven_size_t i = 0; i < pr->nforms && !c->failed; i++) rw_walk(c, pr->forms[i], migrate);
    return !c->failed;
}


// ══ 개수가 먼저다 (RFC-0155 §8-2 · 소유자 2026-10-29 «배열 타입과 벡터, 혹은 갯수를 받는 비슷한 타입이나 문법도 그렇게 바꾼다») ══
//   사람이 적는 차례는 `array <개수> <원소>` · `vec <레인> <원소>` · `matrix <k> <크기 k 개> <원소>` 다. 원소가 맨 뒤라 괄호 없이 겹친다
//   (`array 3 array 4 u8`). 뒤의 걸음(표면 내림 · matrix · 줄의 나열 · 검사 · 하강)은 **안쪽 차례**(원소가 먼저)를 읽는다 — 이 패스가
//   파스 바로 뒤에 옮겨 적는다. 원소가 낱말 하나가 아니면(겹친 배열) 괄호 한 겹으로 싸고, 앞이 타입 생성자(`slice` · `option` …)나
//   낱말 자리를 받는 머리(`view_array` · `size_of` …)면 배열 타입 전체도 싼다 — 뒤의 걸음이 그 자리에 마디 하나를 기대한다.
//     array 4 u8                →  array u8 4
//     array 3 array 4 u8        →  array (array u8 4) 3
//     lit slice array 4 u8 …    →  lit slice (array u8 4) …
//     view_array array 4 u8 b   →  view_array (array u8 4) b
//     matrix 2 3 4 u32          →  matrix u32 2 3 4
//   서식기는 같은 패스를 거꾸로(안쪽 → 사람의 차례) 돌린 나무를 찍는다(raise). 그래서 옛 차례로 적은 글도 `--fmt` 를 거치면 새 차례가 된다.
//   글자만으로 갈리지 않는 꼴이 하나 있다: 개수 자리도 원소 자리도 이름인 `array T N`. 새 차례로 읽는다(옛 글이면 타입 검사가 운다).
//   `lib/vecgen.low` 처럼 `vec` 라는 구조체를 스스로 짓는 파일에서는 `vec` 를 그 구조체로 둔다.
static const char *const OR_TYW[] = { "bool","u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","f32","f64",
                                      "void","self","str","string","char","byte","bytes_view",
                                      "slice","mut","owned","ref","mut_ref","option","segments","stack","set","unsafe_ptr","nonzero","task","chan",
                                      "atomic","lock","rwlock","shared_read","view","object",
                                      "result","array","vec","matrix","bitset","mask","bits","cap","region","fn","unsafe_fn", NULL };
static const char *const OR_WRAP[] = { "slice","option","segments","stack","set","unsafe_ptr","nonzero","task","chan","atomic","lock","rwlock",
                                       "shared_read","view","result","array","vec",
                                       "view_array","size_of","bit_cast","cast","try_view","encode","widen","narrow", NULL };
static bool or_in(const low_cst_t *n, const char *const *set) {
    if (!mx_atom(n) || n->tok.kind != LOW_TOK_IDENT) return false;
    for (proven_size_t i = 0; set[i]; i++) if (low_view_eq_cstr(n->tok.lex, set[i])) return true;
    return false;
}
typedef struct { mx_t *c; int mode; const char **skipvec; proven_size_t nskip; } or_t;   // mode 0 번역 · 1 서식(옛 차례를 받는다) · 2 올림
static bool or_skip(const or_t *o, const low_cst_t *n) {
    if (!mx_is(n, "vec")) return false;
    for (proven_size_t i = 0; i < o->nskip; i++) if (n->file == o->skipvec[i]) return true;
    return false;
}
static bool or_head(const or_t *o, const low_cst_t *n) {   // 개수를 받는 타입의 머리
    return (mx_is(n, "array") || mx_is(n, "vec") || mx_is(n, "matrix")) && !or_skip(o, n);
}
static bool or_old(const low_cst_t *n) {                    // 개수 자리에 타입이 왔다 — 옛 차례
    return n && (n->kind == LOW_CST_GROUP || n->kind == LOW_CST_FORM || or_in(n, OR_TYW));
}
static proven_size_t or_nt_end(const or_t *o, low_cst_t *const *k, proven_size_t i, proven_size_t n);
static proven_size_t or_nt_end(const or_t *o, low_cst_t *const *k, proven_size_t i, proven_size_t n) {   // 사람의 차례로 적힌 타입 하나의 끝
    const proven_size_t NO = (proven_size_t)-1;
    if (i >= n) return NO;
    const low_cst_t *t = k[i];
    if (!mx_atom(t)) return t->kind == LOW_CST_GROUP ? i + 1 : NO;
    if (t->tok.kind != LOW_TOK_IDENT) return NO;
    if (or_head(o, t) && !mx_is(t, "matrix")) return (i + 1 < n && mx_atom(k[i + 1])) ? or_nt_end(o, k, i + 2, n) : NO;
    if (mx_is(t, "matrix")) {
        unsigned long long d = 0;
        if (!mx_num(k[i + 1 < n ? i + 1 : i], &d) || i + 1 >= n || d > MX_MAXRANK) return NO;
        return or_nt_end(o, k, i + 2 + (proven_size_t)d, n);
    }
    if (mx_is(t, "result")) { proven_size_t j = or_nt_end(o, k, i + 1, n); return j == NO ? NO : or_nt_end(o, k, j, n); }
    if (or_in(t, OR_TYW) && !mx_is(t, "bitset") && !mx_is(t, "mask") && !mx_is(t, "bits") && !mx_is(t, "cap") && !mx_is(t, "region") &&
        !mx_is(t, "fn") && !mx_is(t, "unsafe_fn")) {
        static const char *const ZERO[] = { "bool","u8","i8","u16","i16","u32","i32","u64","i64","u128","i128","usize","idiff","f32","f64",
                                            "void","self","str","string","char","byte","bytes_view", NULL };
        return or_in(t, ZERO) ? i + 1 : or_nt_end(o, k, i + 1, n);
    }
    if (mx_is(t, "bitset") || mx_is(t, "mask") || mx_is(t, "bits")) return (i + 1 < n && mx_atom(k[i + 1]) && k[i + 1]->tok.kind == LOW_TOK_NUMBER) ? i + 2 : i + 1;
    if (mx_is(t, "cap") || mx_is(t, "region")) return i + 2 <= n ? i + 2 : NO;
    return i + 1;
}
static low_cst_t *or_group(or_t *o, const low_cst_t *model, low_cst_t **kk, proven_size_t n) {   // (kk…) — 괄호 한 겹
    low_cst_t *f = low_node(&o->c->p, LOW_CST_FORM, kk[0]->tok);
    low_cst_t *g = low_node(&o->c->p, LOW_CST_GROUP, model->tok);
    low_cst_t **cp = (low_cst_t **)mx_alloc(o->c, sizeof(low_cst_t *) * n);
    if (!f || !g || !cp) return NULL;
    memcpy(cp, kk, sizeof(low_cst_t *) * n);
    f->closer = LOW_TOK_EOF; f->file = model->file; g->file = model->file;
    (void)low_refit(&o->c->p, f, cp, n);
    (void)low_refit(&o->c->p, g, &f, 1);
    return g;
}
static proven_size_t or_size(const low_cst_t *n) {        // 나무 안의 마디 수(괄호를 다 벗겨도 이보다 길어지지 않는다)
    proven_size_t s = 1;
    for (proven_size_t i = 0; n && i < n->nkids; i++) s += or_size(n->kids[i]);
    return s;
}
static void or_node(or_t *o, low_cst_t *n);
// 자식 열 [0, n) 을 옮겨 적는다. 결과는 새 배열(*out, *nout).
static bool or_seq(or_t *o, low_cst_t *const *k, proven_size_t n, low_cst_t ***out, proven_size_t *nout) {
    proven_size_t cap = n + 16;                           // 올림은 괄호를 벗겨 열이 길어질 수 있다
    for (proven_size_t q = 0; q < n; q++) if (k[q]->kind == LOW_CST_GROUP) cap += or_size(k[q]);
    low_cst_t **w = (low_cst_t **)mx_alloc(o->c, sizeof(low_cst_t *) * cap);
    if (!w) return false;
    proven_size_t m = 0, i = 0;
    while (i < n && !o->c->failed) {
        low_cst_t *t = k[i];
        if (!mx_atom(t)) {
            or_node(o, t);
            // 올림: 괄호로 싼 «개수를 받는 타입» 은 괄호를 벗긴다(새 차례는 괄호 없이 겹친다)
            const low_cst_t *in = mx_inner(t);
            if (o->mode == 2 && t->kind == LOW_CST_GROUP && in && in->kind == LOW_CST_FORM && in->nkids >= 2 && or_head(o, in->kids[0]) &&
                !(in->nkids >= 2 && mx_is(in->kids[0], "vec") && in->kids[in->nkids - 1]->kind == LOW_CST_BLOCK)) {
                for (proven_size_t q = 0; q < in->nkids; q++) w[m++] = in->kids[q];
            } else w[m++] = t;
            i++; continue;
        }
        if (!or_head(o, t) || i + 1 >= n) { w[m++] = t; i++; continue; }
        bool mat = mx_is(t, "matrix");
        if (o->mode == 2) {                                // 안쪽 → 사람: [머리 원소 개수…] → [머리 개수… 원소…]
            low_cst_t *el = k[i + 1];
            proven_size_t nc = 1;
            if (mat) { unsigned long long d = 0; if (i + 2 >= n || !mx_num(k[i + 2], &d) || i + 3 + d > n) { w[m++] = t; i++; continue; } nc = 1 + (proven_size_t)d; }
            if (i + 1 + nc >= n) { w[m++] = t; i++; continue; }
            low_cst_t **sub = NULL; proven_size_t ns = 0;
            if (!or_seq(o, &el, 1, &sub, &ns)) return false;    // 원소(괄호로 싼 배열이면 벗겨진다)
            w[m++] = t;
            for (proven_size_t q = 0; q < nc; q++) w[m++] = k[i + 2 + q];
            for (proven_size_t q = 0; q < ns; q++) w[m++] = sub[q];
            i += 2 + nc; continue;
        }
        if (or_old(k[i + 1])) {                            // 옛 차례
            if (o->mode == 0) {
                if (mat) mx_fail(o->c, k[i + 1], "E-TYPE-ORDER",
                        "the count comes first: `matrix <number of dimensions> <one size per dimension> <element type>` — `matrix 2 3 4 u32`. "
                        "The old order `matrix u32 2 3 4` is no longer read; `lowentc --fmt` rewrites it");
                else mx_fail(o->c, k[i + 1], "E-TYPE-ORDER",
                        "the count comes first: `{0} <count> <element type>` — `{0} 4 u8`, and an array of arrays is `array 3 array 4 u8`. "
                        "The old order `{0} u8 4` is no longer read; `lowentc --fmt` rewrites it",
                        low_sv((const char *)t->tok.lex.ptr, (int)t->tok.lex.size));
                return false;
            }
            w[m++] = t; i++; continue;                      // 서식기 — 안쪽 차례 그대로 둔다(찍을 때 새 차례로 올린다)
        }
        proven_size_t nc = 1;
        if (mat) { unsigned long long d = 0; if (!mx_num(k[i + 1], &d) || d > MX_MAXRANK) { w[m++] = t; i++; continue; } nc = 1 + (proven_size_t)d; }
        proven_size_t te = or_nt_end(o, k, i + 1 + nc, n);
        if (te == (proven_size_t)-1 || te > n) { w[m++] = t; i++; continue; }   // 꼴이 틀렸다 — 검사가 말하게 둔다
        low_cst_t **sub = NULL; proven_size_t ns = 0;
        if (!or_seq(o, k + i + 1 + nc, te - (i + 1 + nc), &sub, &ns)) return false;
        low_cst_t *el = ns == 1 ? sub[0] : or_group(o, t, sub, ns);
        if (!el) return false;
        // ★ RFC-0155 §8-3 · §8-6 (2026-10-30 · W-20261030-1054) — 배열 안의 배열은 몇 겹이든 같은 안쪽 꼴이다(`array (array (array u8 4) 3) 2`).
        //   두 겹까지만 짓고 세 겹 · 줄의 슬라이스의 원소가 다시 배열인 꼴을 거절하던 자리다 — 이제 줄 꼴 표(IR 의 rowsh)가 겹마다 줄 바이트를 나른다.
        low_cst_t *tri[2 + MX_MAXRANK + 1];
        proven_size_t nt = 0;
        tri[nt++] = t; tri[nt++] = el;
        for (proven_size_t q = 0; q < nc; q++) tri[nt++] = k[i + 1 + q];
        if (m > 0 && or_in(w[m - 1], OR_WRAP)) { low_cst_t *g = or_group(o, t, tri, nt); if (!g) return false; w[m++] = g; }
        else for (proven_size_t q = 0; q < nt; q++) w[m++] = tri[q];
        i = te;
    }
    *out = w; *nout = m;
    return !o->c->failed;
}
static void or_node(or_t *o, low_cst_t *n) {
    if (!n || n->kind == LOW_CST_ATOM || o->c->failed) return;
    if (n->kind == LOW_CST_ACCESS) { for (proven_size_t i = 0; i < n->nkids; i++) or_node(o, n->kids[i]); return; }
    if (n->kind == LOW_CST_GROUP) {                        // 괄호 안은 그 자체로 한 열이다
        for (proven_size_t i = 0; i < n->nkids; i++) or_node(o, n->kids[i]);
        return;
    }
    low_cst_t **nk = NULL; proven_size_t nn = 0;
    if (n->kind == LOW_CST_FORM) {
        // FORM 의 머리가 곧 타입의 머리일 수 있다(괄호로 싼 `(array 4 u8)` 는 FORM 하나다)
        if (!or_seq(o, n->kids, n->nkids, &nk, &nn)) return;
    } else {
        if (!or_seq(o, n->kids, n->nkids, &nk, &nn)) return;
    }
    // ★ nn == 0 이면 견주지 않는다 — 그때 nk 가 NULL 일 수 있고, 크기 0 이어도 memcmp 에 NULL 은 정의되지 않은 동작이다
    //   (2026-12-16 ASan/UBSan 이 grep.low 에서 잡았다 · ops/known-defects/asan-build-differs.md ②).
    if (nn != n->nkids || (nn && memcmp(nk, n->kids, sizeof(low_cst_t *) * nn) != 0)) (void)low_refit(&o->c->p, n, nk, nn);
}
bool low_order_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, int mode) {
    mx_t *c = (mx_t *)work.alloc_fn(work.ctx, sizeof(mx_t), alignof(mx_t)).value.ptr;
    if (!c) return true;
    memset(c, 0, sizeof *c);
    c->p = (low_parser_t){ .node_alloc = node_alloc, .work = work, .out = pr };
    or_t o = { .c = c, .mode = mode };
    const char *skip[16]; proven_size_t ns = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {      // `vec` 라는 구조체를 스스로 짓는 파일(lib/vecgen.low)
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 2 && mx_is(f->kids[0], "struct") && mx_is(f->kids[1], "vec") && ns < 16) {
            bool seen = false;
            for (proven_size_t q = 0; q < ns; q++) seen |= skip[q] == f->file;
            if (!seen) skip[ns++] = f->file;
        }
    }
    o.skipvec = skip; o.nskip = ns;
    for (proven_size_t i = 0; i < pr->nforms && !c->failed; i++) or_node(&o, pr->forms[i]);
    const bool ok = !c->failed;
    work.free_fn(work.ctx, c);
    return ok;
}
