// low_region_view.c — 이름에 묶은 조각의 출처를 배타 검사에 잇는다 (RFC-0187 M1 · 정본 §8.12 (8f)).
//
// `low_region.c` 는 `ref` · `mut_ref` 와 배열 전체를 묶은 이름을 빌림으로 센다. 그 밖의 길 — 함수가 돌려준 조각, 구조체 칸에 담은
// 조각, `subslice` 로 자른 조각, 조각에서 낸 조각 — 로 만든 이름은 원본에 닿는데도 세지 않았다. 여기서 그 출처를 따라가 센다.
//
// 판정은 둘이다. 겹친다고 말할 수 있으면 `E-EXCL`, 겹치는지 번역 때 모르면 `W-EXCL-RANGE`(받아들인다).
//   · 구간을 모르는 것 = 잘라 낸 끝이 상수가 아닌 조각, 상수 구간 조각에 상수 아닌 첨자로 쓰기, 부름의 결과 둘이 같은 인자에서 온 것.
//   · 구조체 뷰(`view T`)는 빌림으로 세지 않는다(정본 §6.2.13 의 «쓰기 창 둘», 소유자 결정 2026-12-25). 출처는 기억한다 —
//     뷰의 칸에서 낸 조각은 원본을 빌리고, 뷰를 거친 쓰기는 원본에 대한 쓰기다.
//
// 보지 못하는 것: `match` 갈래에서 묶은 이름, op 경계를 넘는 저장, 모듈 `var`.
#include "low_check_priv.h"
#include "low_region.h"

#define XV_SRC 8          // 한 식 · 한 이름이 드는 출처 수
#define XV_ANC 64         // op 하나의 지역이 64 개를 넘지 못한다
#define XV_VIEW 256       // op 하나의 조각 이름 수
#define XV_BOR 256
#define XV_USE 4096
#define XV_WRITE 2048
#define XV_PATHD 8
#define XV_END (1LL << 62)   // 끝이 정해지지 않은 구간의 끝

typedef proven_u8str_view_t sv_t;
static bool sveq(sv_t a, sv_t b) { return proven_u8str_view_eq(a, b); }

typedef struct { proven_u16 ifid[XV_PATHD]; proven_u8 arm[XV_PATHD]; proven_u8 n; } xv_path_t;
static bool xv_compat(const xv_path_t *a, const xv_path_t *b) {
    for (proven_u8 i = 0; i < a->n; i++)
        for (proven_u8 j = 0; j < b->n; j++)
            if (a->ifid[i] == b->ifid[j] && a->arm[i] != b->arm[j]) return false;
    return true;
}

// 출처 한 곳: 저장소 `root`(그 배열 칸이면 `fld`)의 [lo, hi). `exact` = 그 구간이 바로 그 구간이다(아니면 «그 안의 어딘가»).
// `raw` = 구조체 뷰의 배열 칸: 그 칸이 원본 바이트의 어디인지 여기서는 모른다 — 같은 칸의 쓰기만 «겹친다» 고 말할 수 있다.
typedef struct { sv_t root, fld, via; long long lo, hi; bool exact, call, raw; } xv_src_t;
typedef struct { xv_src_t s[XV_SRC]; unsigned n; bool full; } xv_set_t;

typedef struct { sv_t name; xv_set_t src; sv_t anc[XV_ANC]; unsigned na; bool exempt, holder; } xv_view_t;   // exempt = 구조체 뷰 · holder = 조각을 칸에 든 구조체(제 타입은 조각이 아니다)
typedef struct { sv_t name, root, fld; long long lo, hi; bool exact, call, raw, mut, dead; proven_size_t c, l, ls; xv_path_t p; proven_u32 line; } xv_bor_t;
typedef struct { proven_size_t bor, t, ls; xv_path_t p; } xv_use_t;
typedef struct { sv_t root, fld, via; long long lo, hi; bool exact, call, soft; proven_size_t t, ls; xv_path_t p; proven_u32 line; } xv_write_t;

typedef struct {
    const low_parse_result_t *pr;
    const low_opinfo_t *tab; proven_size_t nt;
    const low_cst_t *form;
    xv_view_t views[XV_VIEW]; proven_size_t nviews;
    xv_bor_t bors[XV_BOR]; proven_size_t nbors;
    xv_use_t uses[XV_USE]; proven_size_t nuses;
    xv_write_t writes[XV_WRITE]; proven_size_t nwrites;
    proven_size_t tick; xv_path_t path; proven_u16 next_if;
    bool full;
    proven_array_t *diags; bool *ok; bool report;
} xv_t;

static const low_cst_t *xv_peel(const low_cst_t *n) { while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0]; return n; }
static bool xv_is(const low_cst_t *n, const char *s) { return n && n->kind == LOW_CST_ATOM && veq(n->tok.lex, s); }
static bool xv_control(const low_cst_t *f) {
    if (!f || f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) return false;
    low_kw_t k = f->kids[0]->tok.kw;
    return k == LOW_KW_IF || k == LOW_KW_WHILE || k == LOW_KW_FOR || k == LOW_KW_MATCH ||
           k == LOW_KW_CASE || k == LOW_KW_ELSE || k == LOW_KW_GUARD;
}

/* ── 타입 낱말 ─────────────────────────────────────────────────────────── */
static bool xv_word(const low_cst_t *f, proven_size_t a, proven_size_t b, const char *w) {
    for (proven_size_t i = a; i < b && i < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_GROUP || k->kind == LOW_CST_FORM) { if (xv_word(k, 0, k->nkids, w)) return true; }
        else if (xv_is(k, w)) return true;
    }
    return false;
}
static const low_cst_t *xv_struct(const xv_t *x, sv_t nm) {
    for (proven_size_t i = 0; i < x->pr->nforms; i++) {
        const low_cst_t *f = x->pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 3 && xv_is(f->kids[0], "struct") && ck_atom(f->kids[1]) && sveq(f->kids[1]->tok.lex, nm)) return f;
    }
    return NULL;
}
// 조각(또는 조각 칸이 든 구조체)을 담는 타입인가
static bool xv_holds(const xv_t *x, const low_cst_t *f, proven_size_t a, proven_size_t b, int depth) {
    if (xv_word(f, a, b, "slice")) return true;
    if (depth > 3) return false;
    for (proven_size_t i = a; i < b && i < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_GROUP || k->kind == LOW_CST_FORM) { if (xv_holds(x, k, 0, k->nkids, depth)) return true; continue; }
        if (!ck_atom(k)) continue;
        const low_cst_t *s = xv_struct(x, k->tok.lex);
        if (!s) continue;
        for (proven_size_t j = 2; j < s->nkids; j++)
            if (s->kids[j]->kind == LOW_CST_BLOCK)
                for (proven_size_t q = 0; q < s->kids[j]->nkids; q++) {
                    const low_cst_t *d = s->kids[j]->kids[q];
                    if (d->kind == LOW_CST_FORM && xv_holds(x, d, 1, d->nkids, depth + 1)) return true;
                }
    }
    return false;
}
// ★ W-20261227-1943 — **타입만 봐도 이 인자의 조각은 결과로 흘러들 수 없는가.** 두 사실을 쓴다(정본 §6.2 가 둘 다 막는다):
//   ① 읽기 전용 조각은 `mut slice` 칸에 못 들어간다 ⇒ 결과가 든 조각이 모두 `mut` 이면 `slice T` 인자는 안 흐른다
//      (`set w. io.write k. w. io.item r. . . .` 의 `w` 는 `r` 의 버퍼를 들지 않는다).
//   ② 바이트를 수의 나열로 보는 길(`view_array`)은 있어도 그 반대는 없다 ⇒ u8 이 아닌 수의 조각은 원소가 다른 조각으로 안 흐른다.
//   모르는 낱말이 하나라도 있으면 «흐를 수 있다» 로 답한다.
typedef struct { sv_t el; bool ro, same, unk; } xv_ty_t;
static void xv_ty_walk(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t a, proven_size_t b, int depth, xv_ty_t *r) {
    static const char *OK[] = { "usize", "isize", "owned", "option", "result", "void", "array", "vec", "mask" };
    if (depth > 4) { r->unk = true; return; }
    for (proven_size_t i = a; i < b && i < f->nkids && !r->unk; i++) {
        const low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_GROUP || k->kind == LOW_CST_FORM) { xv_ty_walk(pr, k, 0, k->nkids, depth, r); continue; }
        if (!ck_atom(k)) { r->unk = true; return; }
        if (k->tok.kind == LOW_TOK_NUMBER || ck_type_word_scalar(k->tok.lex)) continue;
        if (veq(k->tok.lex, "mut")) { if (i + 1 >= b || !xv_is(f->kids[i + 1], "slice")) r->unk = true; continue; }
        if (veq(k->tok.lex, "slice")) {
            if (i == a || !xv_is(f->kids[i - 1], "mut")) r->ro = true;
            if (i + 1 >= f->nkids || !ck_atom(f->kids[i + 1]) || !ck_type_word_scalar(f->kids[i + 1]->tok.lex)) { r->unk = true; return; }
            if (sveq(f->kids[i + 1]->tok.lex, r->el)) r->same = true;
            continue;
        }
        bool known = false;
        for (proven_size_t z = 0; z < sizeof OK / sizeof OK[0]; z++) if (veq(k->tok.lex, OK[z])) known = true;
        for (proven_size_t q = 0; q < pr->nforms; q++) {      // 같은 이름의 선언이 여럿이면 모두 본다
            const low_cst_t *s = pr->forms[q];
            if (s->kind != LOW_CST_FORM || s->nkids < 3 || !ck_atom(s->kids[1]) || !sveq(s->kids[1]->tok.lex, k->tok.lex)) continue;
            if (xv_is(s->kids[0], "enum")) { known = true; continue; }
            if (!xv_is(s->kids[0], "struct")) continue;
            known = true;
            for (proven_size_t j = 2; j < s->nkids; j++)
                if (s->kids[j]->kind == LOW_CST_BLOCK)
                    for (proven_size_t d = 0; d < s->kids[j]->nkids; d++)
                        if (s->kids[j]->kids[d]->kind == LOW_CST_FORM) xv_ty_walk(pr, s->kids[j]->kids[d], 1, s->kids[j]->kids[d]->nkids, depth + 1, r);
        }
        if (!known) { r->unk = true; return; }
    }
}
bool ck_noflow_by_type(const low_parse_result_t *pr, const low_cst_t *form, const low_op_header_t *h, proven_size_t q) {
    if (!pr || !form || q >= h->np || h->out_s >= h->out_e) return false;
    proven_size_t t = h->p[q].ts; const proven_size_t e = h->p[q].te;
    const bool mut = t < e && xv_is(form->kids[t], "mut");
    if (mut) t++;
    if (t + 2 != e || !xv_is(form->kids[t], "slice") || !ck_atom(form->kids[t + 1]) || !ck_type_word_scalar(form->kids[t + 1]->tok.lex)) return false;
    xv_ty_t r = { .el = form->kids[t + 1]->tok.lex };
    xv_ty_walk(pr, form, h->out_s, h->out_e, 0, &r);
    if (r.unk) return false;
    return (!mut && !r.ro) || (!veq(r.el, "u8") && !r.same);
}
// 이 이름의 칸에 무엇이 들 수 있나 — 1 배열 · 2 조각 · 4 다른 것(수 하나가 아닌 것). 0 = 수 하나뿐(저장소를 바꾸지 않는다).
static int xv_field_kind(const xv_t *x, sv_t fl) {
    int r = 0; bool seen = false;
    for (proven_size_t i = 0; i < x->pr->nforms; i++) {
        const low_cst_t *f = x->pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !xv_is(f->kids[0], "struct")) continue;
        for (proven_size_t j = 2; j < f->nkids; j++)
            if (f->kids[j]->kind == LOW_CST_BLOCK)
                for (proven_size_t q = 0; q < f->kids[j]->nkids; q++) {
                    const low_cst_t *d = f->kids[j]->kids[q];
                    if (d->kind != LOW_CST_FORM || d->nkids < 2 || !ck_atom(d->kids[0]) || !sveq(d->kids[0]->tok.lex, fl)) continue;
                    seen = true;
                    if (xv_word(d, 1, d->nkids, "slice")) r |= 2;
                    else if (xv_word(d, 1, d->nkids, "array")) r |= 1;
                    else if (!(d->nkids == 2 && ck_atom(d->kids[1]) && ck_type_word_scalar(d->kids[1]->tok.lex))) r |= 4;
                }
    }
    return seen ? r : 4;
}

/* ── 이름 ──────────────────────────────────────────────────────────────── */
static xv_view_t *xv_find(xv_t *x, sv_t nm) {
    for (proven_size_t i = x->nviews; i-- > 0;) if (sveq(x->views[i].name, nm)) return &x->views[i];
    return NULL;
}
// 이 op 이 쓸 수 있는 저장소인가: `mut` 이 아닌 매개변수만 아니면 된다(지역 · `mut` 매개변수 · 모듈의 이름)
static bool xv_writable(const xv_t *x, sv_t t) {
    const low_op_header_t h = low_op_header(x->form);
    for (proven_size_t q = 0; q < h.np; q++) if (sveq(h.p[q].name, t)) return ck_param_mutq(x->form, &h, q);
    return true;
}
static void xv_add(xv_set_t *s, xv_src_t v) {
    for (unsigned i = 0; i < s->n; i++)
        if (sveq(s->s[i].root, v.root) && sveq(s->s[i].fld, v.fld) && s->s[i].lo == v.lo && s->s[i].hi == v.hi) return;
    if (s->n >= XV_SRC) { s->full = true; return; }
    s->s[s->n++] = v;
}
static xv_src_t xv_whole(sv_t root) { return (xv_src_t){ .root = root, .lo = 0, .hi = XV_END, .exact = true }; }
static bool xv_num(const low_cst_t *n, long long *v) {
    n = xv_peel(n);
    if (!n || !ck_atom(n) || !n->tok.lex.size || n->tok.lex.size > 15) return false;
    const char *p = (const char *)n->tok.lex.ptr; long long r = 0;
    for (proven_size_t i = 0; i < n->tok.lex.size; i++) { if (p[i] < '0' || p[i] > '9') return false; r = r * 10 + (p[i] - '0'); }
    *v = r; return true;
}

// ★ 2026-12-28 (W-20261228-0229) — 끝이 **최상위 상수의 이름**(`let HEADS usize 1024 .`)이어도 수다. 이름 가리기가 없으므로(`E-NAME-SHADOW`)
//   이름이 같은 최상위 선언은 바로 그것이다. 선언이 둘(다른 모듈의 같은 이름)이거나 값이 수 하나가 아니면 모른다고 둔다.
static bool xv_const(const xv_t *x, const low_cst_t *n, long long *v) {
    if (xv_num(n, v)) return true;
    n = xv_peel(n);
    if (!n || !ck_atom(n) || !x->pr) return false;
    int hits = 0; bool good = false; long long r = 0;
    for (proven_size_t i = 0; i < x->pr->nforms; i++) {
        const low_cst_t *f = x->pr->forms[i];
        if (!f || ck_atom(f) || f->nkids < 3) continue;
        proven_size_t h = (ck_atom(f->kids[0]) && veq(f->kids[0]->tok.lex, "export")) ? 1 : 0;
        if (f->nkids < h + 3 || !ck_atom(f->kids[h]) || !ck_atom(f->kids[h + 1])) continue;
        if (!veq(f->kids[h]->tok.lex, "let") || !sveq(f->kids[h + 1]->tok.lex, n->tok.lex)) continue;
        hits++; good = f->nkids == h + 5 && xv_is(f->kids[h + 3], "be") && xv_num(f->kids[h + 4], &r);   // `let 이름 타입 be 수`
    }
    if (hits != 1 || !good) return false;
    *v = r; return true;
}

/* ── 식의 출처 ─────────────────────────────────────────────────────────── */
static void xv_sources(xv_t *x, const low_cst_t *nd, xv_set_t *out);
static void xv_run(xv_t *x, const low_cst_t *const *k, proven_size_t n, xv_set_t *out);

// 구조체 나열의 칸마다
static void xv_litfields(xv_t *x, const low_cst_t *nd, xv_set_t *out) {
    if (!nd || ck_atom(nd)) return;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (nd->kind == LOW_CST_BLOCK && k->kind == LOW_CST_FORM && k->nkids >= 2) xv_run(x, (const low_cst_t *const *)k->kids + 1, k->nkids - 1, out);
        else xv_litfields(x, k, out);
    }
}
static void xv_run(xv_t *x, const low_cst_t *const *k, proven_size_t n, xv_set_t *out) {
    if (!n) return;
    if (n == 1) { xv_sources(x, k[0], out); return; }
    const low_cst_t *h = k[0];
    if (!ck_atom(h)) { for (proven_size_t i = 0; i < n; i++) xv_sources(x, k[i], out); return; }
    const sv_t w = h->tok.lex;
    if (veq(w, "subslice") && n >= 4) {
        xv_set_t in = { 0 }; xv_sources(x, k[1], &in);
        long long a = 0, b = 0; const bool ka = xv_const(x, k[2], &a), kb = xv_const(x, k[3], &b);
        for (unsigned i = 0; i < in.n; i++) {
            xv_src_t s = in.s[i];
            if (s.exact && ka && kb && a <= b) {
                const long long base = s.lo;
                s.lo = base + a;
                if (base + b < s.hi) s.hi = base + b;
            } else {
                // 끝을 모른다 — 원래 구간 «안의 어딘가». 시작이 상수면 아래 끝만 좁힌다.
                if (s.exact && ka) s.lo += a;
                s.exact = false;
            }
            xv_add(out, s);
        }
        out->full |= in.full;
        return;
    }
    if (veq(w, "lit")) {                       // 배열 나열은 새 저장소, 구조체 나열은 칸이 든 것
        if (ck_atom(k[1]) && (veq(k[1]->tok.lex, "array") || veq(k[1]->tok.lex, "vec"))) return;
        for (proven_size_t i = 1; i < n; i++) xv_litfields(x, k[i], out);
        return;
    }
    if (veq(w, "idx") || veq(w, "len") || veq(w, "cast")) return;   // 값
    if (veq(w, "field") && n >= 3) {
        const low_cst_t *o = xv_peel(k[1]);
        if (!o || !ck_atom(o) || !ck_atom(k[2])) return;
        const int fk = xv_field_kind(x, k[2]->tok.lex);
        const xv_view_t *v = xv_find(x, o->tok.lex);
        if (v) {                               // 조각을 든 구조체, 또는 구조체 뷰 — 그 출처의 어딘가
            if (!(fk & 3)) return;
            for (unsigned q = 0; q < v->src.n; q++) {
                xv_src_t s = v->src.s[q];
                if (v->exempt) {
                    if (fk & 1) { s.fld = k[2]->tok.lex; s.raw = true; s.lo = 0; s.hi = XV_END; }
                    else s.exact = false;
                }
                s.via = v->name; xv_add(out, s);
            }
            return;
        }
        if (fk & 1) { xv_src_t s = xv_whole(o->tok.lex); s.fld = k[2]->tok.lex; xv_add(out, s); }   // 배열 칸 = 그 구조체의 저장소
        return;
    }
    if ((veq(w, "view") || veq(w, "try_view") || veq(w, "view_array")) && n >= 3) {
        xv_set_t in = { 0 }; xv_sources(x, k[2], &in);
        for (unsigned i = 0; i < in.n; i++) { xv_src_t s = in.s[i]; if (veq(w, "view_array") && !(s.lo == 0 && s.hi == XV_END)) s.exact = false; xv_add(out, s); }
        return;
    }
    if (veq(w, "some_value") || veq(w, "ok_value") || veq(w, "some") || veq(w, "ok") || veq(w, "try") || veq(w, "value_or")) {
        for (proven_size_t i = 1; i < n; i++) xv_sources(x, k[i], out);
        return;
    }
    // 부름: 결과가 조각을 담을 수 있으면, 결과로 흘러드는 인자(탈출 검사의 요약)의 출처
    const low_opinfo_t *op = ck_find_callee_at(x->tab, x->nt, h);
    if (!op) return;
    const low_op_header_t hh = low_op_header(op->form);
    if (!xv_holds(x, op->form, hh.out_s, hh.out_e, 0)) return;
    unsigned long long all = 0; const bool known = ck_r1_flow_mask(op, &all);
    for (proven_size_t q = 1; q < n && q - 1 < hh.np && q - 1 < 64; q++) {
        if (ck_noflow_by_type(x->pr, op->form, &hh, q - 1)) continue;
        const bool holds = xv_holds(x, op->form, hh.p[q - 1].ts, hh.p[q - 1].te, 0) || xv_word(op->form, hh.p[q - 1].ts, hh.p[q - 1].te, "array");
        if (!holds || (known && !(all >> (q - 1) & 1ull))) continue;
        xv_set_t in = { 0 }; xv_sources(x, k[q], &in);
        for (unsigned i = 0; i < in.n; i++) { xv_src_t s = in.s[i]; s.call = true; xv_add(out, s); }
        out->full |= in.full;
    }
}
static void xv_sources(xv_t *x, const low_cst_t *nd, xv_set_t *out) {
    nd = xv_peel(nd);
    if (!nd || nd->kind == LOW_CST_BLOCK) return;
    if (ck_atom(nd)) {
        if (nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE) return;
        const xv_view_t *v = xv_find(x, nd->tok.lex);
        if (v) { for (unsigned q = 0; q < v->src.n; q++) { xv_src_t s = v->src.s[q]; s.via = v->name; xv_add(out, s); } out->full |= v->src.full; return; }
        xv_add(out, xv_whole(nd->tok.lex));
        return;
    }
    xv_run(x, (const low_cst_t *const *)nd->kids, nd->nkids, out);
}

/* ── 사건 ──────────────────────────────────────────────────────────────── */
// `soft` = 조각을 든 구조체를 `mut` 자리에 넘긴 것 — 부른 op 이 그 바이트에 쓰는지는 여기서 모른다(경고까지만)
static void xv_write(xv_t *x, xv_src_t s, sv_t via, proven_size_t ls, proven_u32 line, bool soft) {
    if (!x->nbors) return;                              // 빌림보다 앞선 쓰기는 어느 빌림과도 만나지 않는다
    if (x->nwrites >= XV_WRITE) { x->full = true; return; }
    x->writes[x->nwrites++] = (xv_write_t){ .root = s.root, .fld = s.fld, .via = via, .lo = s.lo, .hi = s.hi, .exact = s.exact,
                                            .call = s.call, .soft = soft, .t = x->tick, .ls = ls, .p = x->path, .line = line };
}
static void xv_anc_add(xv_view_t *v, sv_t a) {
    if (!a.size || sveq(a, v->name)) return;
    for (unsigned i = 0; i < v->na; i++) if (sveq(v->anc[i], a)) return;
    if (v->na < XV_ANC) v->anc[v->na++] = a;
}
static bool xv_is_anc(xv_t *x, sv_t a, sv_t of) {
    const xv_view_t *v = xv_find(x, of);
    if (v) for (unsigned i = 0; i < v->na; i++) if (sveq(v->anc[i], a)) return true;
    return false;
}
// 이름 `name` 이 `set` 의 출처를 든다 — 조각이면 그 저장소들을 빌린다
static void xv_bind(xv_t *x, sv_t name, const xv_set_t *set, bool mut, bool exempt, bool holder, proven_size_t ls, proven_u32 line) {
    if (set->full) x->full = true;
    xv_view_t *v = xv_find(x, name);
    if (!v) {
        if (!set->n) return;
        if (x->nviews >= XV_VIEW) { x->full = true; return; }
        v = &x->views[x->nviews++]; memset(v, 0, sizeof *v); v->name = name; v->exempt = exempt; v->holder = holder;
    } else if (!v->src.n) { v->exempt = exempt; v->holder = holder; }     // 닫힌 블록의 이름을 다시 선언했다
    for (unsigned i = 0; i < set->n; i++) {
        xv_src_t s = set->s[i];
        if (!xv_writable(x, s.root) || sveq(s.root, name)) continue;      // 아무도 못 쓰는 저장소는 겹칠 것이 없다
        if (s.via.size) {
            const xv_view_t *from = xv_find(x, s.via);
            xv_anc_add(v, s.via);
            if (from) for (unsigned z = 0; z < from->na; z++) xv_anc_add(v, from->anc[z]);
        }
        xv_add(&v->src, s);
        if (exempt) continue;                                             // 구조체 뷰: 출처만 든다
        if (x->nbors >= XV_BOR) { x->full = true; return; }
        x->bors[x->nbors++] = (xv_bor_t){ .name = name, .root = s.root, .fld = s.fld, .lo = s.lo, .hi = s.hi, .exact = s.exact,
                                          .call = s.call, .raw = s.raw, .mut = mut, .c = x->tick, .l = x->tick, .ls = ls, .p = x->path, .line = line };
    }
}
// 식에 나온 조각 이름 = 그 빌림의 사용
static void xv_use(xv_t *x, const low_cst_t *nd, proven_size_t ls, const low_cst_t *skip) {
    if (!nd || nd == skip) return;
    if (ck_atom(nd)) {
        if (nd->tok.kind != LOW_TOK_IDENT) return;
        for (proven_size_t i = 0; i < x->nbors; i++) {
            xv_bor_t *b = &x->bors[i];
            if (b->dead || !sveq(b->name, nd->tok.lex)) continue;
            b->l = x->tick;
            if (x->nuses >= XV_USE) { x->full = true; return; }
            x->uses[x->nuses++] = (xv_use_t){ .bor = i, .t = x->tick, .ls = ls, .p = x->path };
        }
        return;
    }
    const bool ctrl = xv_control(nd);
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (k->kind == LOW_CST_BLOCK) {
            if (ctrl) continue;
            for (proven_size_t q = 0; q < k->nkids; q++) xv_use(x, k->kids[q], ls, skip);
            continue;
        }
        xv_use(x, k, ls, skip);
    }
}

static bool xv_disjoint(long long al, long long ah, long long bl, long long bh) { return ah <= bl || bh <= al; }

static void xv_diag(xv_t *x, bool error, const char *msg, proven_u32 line) {
    if (!x->report) return;
    low_diag_t d = { .sev = error ? LOW_SEV_ERROR : LOW_SEV_WARNING, .code = error ? "E-EXCL" : "W-EXCL-RANGE", .msg = msg,
                     .line = line, .col = 0, .file = low_cst_file_for_line(x->form, line) };
    for (proven_size_t i = 0; i < x->diags->len; i++) {
        const low_diag_t *p = (const low_diag_t *)x->diags->data + i;
        if (p->line == line && p->file == d.file && (strcmp(p->code, d.code) == 0 || strcmp(p->code, "E-EXCL") == 0)) return;
    }
    (void)proven_array_push(x->diags, &d);
    if (error) *x->ok = false;
}
static const char *xv_msg(const char *fmt, sv_t a, sv_t b, proven_u32 n) {
    static char buf[64][400]; static unsigned used;
    if (used >= 64) return "a named slice and a write of its storage overlap (canon §8.12 (8f))";
    low_bfmt(buf[used], sizeof buf[0], fmt, low_sv(a.ptr, (int)a.size), low_sv(b.ptr, (int)b.size), PROVEN_ARG((unsigned)n));
    return buf[used++];
}

// ⓕ — 한 부름의 앞 인자로 만든 읽기 조각의 원본에 뒤 인자 속 부름이 쓴다.
// 그리고 `mut` 자리에 넘긴 저장소는 쓰기다.
static void xv_calls(xv_t *x, const low_cst_t *nd, proven_size_t ls, xv_set_t *written) {
    if (!nd || nd->kind == LOW_CST_BLOCK || ck_atom(nd)) return;
    const low_opinfo_t *op = NULL;
    if (nd->kind != LOW_CST_GROUP && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE)
        op = ck_find_callee_at(x->tab, x->nt, nd->kids[0]);
    if (!op) {
        const bool ctrl = xv_control(nd);
        for (proven_size_t i = 0; i < nd->nkids; i++) {
            const low_cst_t *k = nd->kids[i];
            if (k->kind == LOW_CST_BLOCK) { if (!ctrl) for (proven_size_t q = 0; q < k->nkids; q++) xv_calls(x, k->kids[q], ls, written); }
            else xv_calls(x, k, ls, written);
        }
        return;
    }
    const low_op_header_t h = low_op_header(op->form);
    const proven_u32 line = nd->kids[0]->tok.line;
    xv_set_t earlier = { 0 };
    for (proven_size_t q = 0; q + 1 < nd->nkids && q < h.np; q++) {
        const low_cst_t *a = nd->kids[q + 1];
        xv_set_t inner = { 0 };
        xv_calls(x, a, ls, &inner);
        for (unsigned i = 0; i < inner.n; i++) {
            const xv_src_t *w = &inner.s[i];
            for (unsigned e = 0; e < earlier.n; e++) {
                const xv_src_t *r = &earlier.s[e];
                if (!sveq(r->root, w->root) || (r->fld.size && w->fld.size && !sveq(r->fld, w->fld)) || xv_disjoint(r->lo, r->hi, w->lo, w->hi)) continue;
                const bool sure = r->exact && (w->exact || (r->lo == 0 && r->hi == XV_END));
                xv_diag(x, sure, sure
                    ? xv_msg("`{}` passes a read slice of `{}` in an earlier argument and a later argument writes it on line {} "
                             "while that slice is already made — readers XOR writer (canon §8.12 (8f)). Do the write in its own "
                             "statement, then make the call", op->name, w->root, line)
                    : xv_msg("`{}` passes a read slice of `{}` in an earlier argument and a later argument writes it (line {}); "
                             "whether the two ranges overlap cannot be told at compile time (canon §8.12 (8f))", op->name, w->root, line), line);
            }
            if (written) xv_add(written, *w);
        }
        xv_set_t s = { 0 };
        if (ck_param_mutq(op->form, &h, q)) {
            xv_sources(x, a, &s);
            const low_cst_t *pa = xv_peel(a);
            for (unsigned i = 0; i < s.n; i++) {
                xv_src_t t = s.s[i];
                if (!xv_writable(x, t.root)) continue;
                const xv_view_t *pv = (pa && ck_atom(pa)) ? xv_find(x, pa->tok.lex) : NULL;
                xv_write(x, t, pv ? pa->tok.lex : t.via, ls, line, pv && pv->holder && !pv->exempt);
                if (written) xv_add(written, t);
            }
        } else if (xv_word(op->form, h.p[q].ts, h.p[q].te, "slice")) {
            xv_sources(x, a, &s);
            for (unsigned i = 0; i < s.n; i++) xv_add(&earlier, s.s[i]);
        }
    }
}

// `set <자리> <값>` 의 자리가 쓰는 저장소
static void xv_set_place(xv_t *x, const low_cst_t *f, proven_size_t ls) {
    const low_cst_t *pl = xv_peel(f->kids[1]);
    if (!pl) return;
    if (ck_atom(pl)) {                                  // 이름 통째 — 조각 이름이면 새 출처, 저장소면 통째 쓰기
        if (xv_find(x, pl->tok.lex) || !xv_writable(x, pl->tok.lex)) return;
        xv_write(x, xv_whole(pl->tok.lex), (sv_t){ 0 }, ls, pl->line, false);
        return;
    }
    if (pl->nkids < 2 || !(xv_is(pl->kids[0], "idx") || xv_is(pl->kids[0], "field"))) return;
    const bool isidx = xv_is(pl->kids[0], "idx");
    const low_cst_t *o = xv_peel(pl->kids[1]);
    sv_t fl = { 0 };
    if (!isidx && pl->nkids >= 3 && ck_atom(pl->kids[2])) {
        const int fk = xv_field_kind(x, pl->kids[2]->tok.lex);
        if (!(fk & 5)) return;                          // 수 칸 · 조각 칸을 바꾸는 것은 남의 바이트를 바꾸지 않는다
        fl = pl->kids[2]->tok.lex;
    }
    bool nested = false;
    while (o && !ck_atom(o) && o->nkids >= 2 && (xv_is(o->kids[0], "idx") || xv_is(o->kids[0], "field"))) {
        if (xv_is(o->kids[0], "field") && o->nkids >= 3 && ck_atom(o->kids[2])) fl = o->kids[2]->tok.lex;
        o = xv_peel(o->kids[1]); nested = true;
    }
    if (!o || !ck_atom(o)) return;
    long long ix = 0; const bool kx = isidx && !nested && pl->nkids >= 3 && xv_const(x, pl->kids[2], &ix);
    const xv_view_t *v = xv_find(x, o->tok.lex);
    if (v) {
        for (unsigned z = 0; z < v->src.n; z++) {
            xv_src_t s = v->src.s[z];
            if (kx && s.exact && !v->exempt) { s.lo += ix; s.hi = s.lo + 1; }
            else s.exact = false;
            if (v->exempt) s.fld = fl;                  // 뷰의 칸 — 뷰를 만든 원본의 어딘가
            xv_write(x, s, o->tok.lex, ls, o->line, false);
        }
        return;
    }
    if (!xv_writable(x, o->tok.lex)) return;
    xv_src_t s = xv_whole(o->tok.lex); s.fld = fl;
    if (kx) { s.lo = ix; s.hi = ix + 1; } else s.exact = false;
    xv_write(x, s, (sv_t){ 0 }, ls, o->line, false);
}

static void xv_block(xv_t *x, const low_cst_t *blk, proven_size_t ls);
static void xv_if(xv_t *x, const low_cst_t *f, proven_size_t ls) {
    const proven_u16 id = x->next_if++;
    proven_u8 arm = 0;
    const bool deep = x->path.n >= XV_PATHD;
    for (proven_size_t j = 0; j < f->nkids; j++) {
        const low_cst_t *k = f->kids[j];
        const bool elif = k->kind == LOW_CST_FORM && k->nkids && ck_atom(k->kids[0]) && k->kids[0]->tok.kw == LOW_KW_IF;
        if (k->kind != LOW_CST_BLOCK && !elif) continue;
        if (!deep) { x->path.ifid[x->path.n] = id; x->path.arm[x->path.n] = arm; x->path.n++; }
        if (elif) { x->tick++; xv_use(x, k, ls, NULL); xv_calls(x, k, ls, NULL); xv_if(x, k, ls); }
        else xv_block(x, k, ls);
        if (!deep) x->path.n--;
        arm++;
    }
}
static void xv_block(xv_t *x, const low_cst_t *blk, proven_size_t ls) {
    if (!blk) return;
    const proven_size_t b0 = x->nbors;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *f = blk->kids[i];
        if (f->kind != LOW_CST_FORM || f->nkids == 0 || !ck_atom(f->kids[0])) continue;
        x->tick++;                                      // ★ 차례 번호는 `low_region.c` 의 것과 같게 센다(`--emit-events`)
        const low_kw_t kw = f->kids[0]->tok.kw;
        if ((kw == LOW_KW_VAR || kw == LOW_KW_LET) && f->nkids >= 2 && ck_atom(f->kids[1])) {
            const low_cst_t *vf = f;
            proven_size_t be = 0; while (be < f->nkids && !(ck_atom(f->kids[be]) && f->kids[be]->tok.kw == LOW_KW_BE)) be++;
            proven_size_t vstart = (be < f->nkids) ? be + 1 : 2;
            if (be == f->nkids)
                for (proven_size_t j = i + 1; j < blk->nkids && j <= i + 3; j++) {
                    const low_cst_t *nx = blk->kids[j];
                    if (nx->kind != LOW_CST_FORM || nx->nkids < 2 || !ck_atom(nx->kids[0])) break;
                    if (nx->kids[0]->tok.kw != LOW_KW_BE) continue;
                    vf = nx; vstart = 1; i = j;
                    break;
                }
            const proven_size_t te = (be < f->nkids) ? be : f->nkids;
            const sv_t name = f->kids[1]->tok.lex;
            xv_calls(x, vf, ls, NULL);
            xv_use(x, vf, ls, f->kids[1]);
            const bool slice = xv_holds(x, f, 2, te, 0);
            const bool sview = !slice && xv_word(f, 2, te, "view");
            if ((slice || sview) && vstart < vf->nkids) {
                xv_set_t s = { 0 };
                xv_run(x, (const low_cst_t *const *)vf->kids + vstart, vf->nkids - vstart, &s);
                xv_bind(x, name, &s, xv_word(f, 2, te, "mut"), sview, !xv_word(f, 2, te, "slice"), ls, f->kids[1]->tok.line);
            }
            continue;
        }
        xv_calls(x, f, ls, NULL);
        if (kw == LOW_KW_SET && f->nkids >= 3) {
            const low_cst_t *pl = xv_peel(f->kids[1]);
            xv_use(x, f, ls, pl && ck_atom(pl) ? f->kids[1] : NULL);
            xv_set_place(x, f, ls);
            // 조각 이름을 다시 대입하거나 구조체 칸에 조각을 담으면 그 이름이 새 출처를 든다
            sv_t into = { 0 };
            if (pl && ck_atom(pl) && xv_find(x, pl->tok.lex)) into = pl->tok.lex;
            else if (pl && !ck_atom(pl) && pl->nkids >= 3 && xv_is(pl->kids[0], "field") && ck_atom(pl->kids[2]) &&
                     (xv_field_kind(x, pl->kids[2]->tok.lex) & 2)) {
                const low_cst_t *o = xv_peel(pl->kids[1]);
                if (o && ck_atom(o) && xv_writable(x, o->tok.lex)) into = o->tok.lex;
            }
            if (into.size) {
                xv_set_t s = { 0 };
                xv_run(x, (const low_cst_t *const *)f->kids + 2, f->nkids - 2, &s);
                const xv_view_t *v = xv_find(x, into);
                const bool exempt = v && v->exempt;
                bool mut = false;
                for (proven_size_t b = 0; b < x->nbors; b++) if (sveq(x->bors[b].name, into)) mut |= x->bors[b].mut;
                if (pl && ck_atom(pl) && x->path.n == 0 && ls == 0)       // 곧은 줄의 다시 대입 — 옛 빌림은 여기서 끝난다
                    for (proven_size_t b = 0; b < x->nbors; b++) if (sveq(x->bors[b].name, into)) x->bors[b].dead = true;
                xv_bind(x, into, &s, mut, exempt, v && v->holder, ls, f->kids[0]->tok.line);
            }
            continue;
        }
        xv_use(x, f, ls, f->kids[0]);
        if (kw == LOW_KW_IF) { xv_if(x, f, ls); continue; }
        for (proven_size_t j = 0; j < f->nkids; j++)
            if (f->kids[j]->kind == LOW_CST_BLOCK)
                xv_block(x, f->kids[j], (kw == LOW_KW_WHILE || kw == LOW_KW_FOR) ? x->tick : ls);
    }
    // ★ W-20261227-1943 — **블록이 닫히면 거기서 선언한 이름도 끝난다.** 전엔 이름만 보고 이어서, 갈래마다 `let o …` 를 새로 선언하면
    //   뒤 갈래의 `o` 를 앞 갈래의 `o` 가 쓰인 것으로 세어 옳은 글을 `E-EXCL` 로 거절했다.
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *f = blk->kids[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_LET && f->kids[0]->tok.kw != LOW_KW_VAR) continue;
        for (proven_size_t b = b0; b < x->nbors; b++) if (sveq(x->bors[b].name, f->kids[1]->tok.lex)) x->bors[b].dead = true;
        xv_view_t *v = xv_find(x, f->kids[1]->tok.lex);
        if (v) { v->src.n = 0; v->src.full = false; }
    }
}

/* ── 판정 ──────────────────────────────────────────────────────────────── */
static void xv_judge(xv_t *x) {
    // 빌림 ↔ 빌림 (적어도 하나가 쓰기)
    for (proven_size_t i = 0; i < x->nbors; i++)
        for (proven_size_t j = i + 1; j < x->nbors; j++) {
            const xv_bor_t *a = &x->bors[i], *b = &x->bors[j];
            if (!sveq(a->root, b->root) || !(a->mut || b->mut) || sveq(a->name, b->name)) continue;
            if (a->fld.size && b->fld.size && !sveq(a->fld, b->fld)) continue;
            if (xv_is_anc(x, a->name, b->name) || xv_is_anc(x, b->name, a->name)) continue;
            if (xv_disjoint(a->lo, a->hi, b->lo, b->hi)) continue;
            for (proven_size_t u = 0; u < x->nuses; u++) {
                const xv_use_t *uu = &x->uses[u];
                if (uu->bor != i || uu->t <= b->c) continue;
                if (!((uu->ls > 0 && b->c < uu->ls) || xv_compat(&uu->p, &b->p))) continue;
                const bool sure = a->exact && b->exact && !(a->call && b->call);
                xv_diag(x, sure, sure
                    ? xv_msg("`{}` and `{}` (line {}) are two names into the same storage, one of them writable, and both live — "
                             "readers XOR writer (canon §8.12 (8f)). Finish with one before taking the other, or cut two ranges "
                             "that do not overlap", a->name, b->name, b->line)
                    : xv_msg("`{}` and `{}` (line {}) may view the same storage, one of them writable; whether they overlap "
                             "cannot be told at compile time (canon §8.12 (8f))", a->name, b->name, b->line), b->line);
                break;
            }
        }
    // 쓰기 ↔ 빌림 — 빌림 하나에 말 하나(겹친다고 말할 수 있는 쓰기를 먼저 고른다)
    for (proven_size_t i = 0; i < x->nbors; i++) {
        const xv_bor_t *b = &x->bors[i];
        const xv_write_t *unsure = NULL, *found = NULL;
        for (proven_size_t o = 0; o < x->nwrites && !found; o++) {
            const xv_write_t *w = &x->writes[o];
            if (!sveq(w->root, b->root)) continue;
            // 제 이름이나 제게서 낸 이름을 거친 쓰기는 그 빌림의 쓰기다
            if (w->via.size && (sveq(w->via, b->name) || xv_is_anc(x, b->name, w->via))) continue;
            // 서로 남남인 부름 결과 둘 — 위의 빌림 짝이 이미 말했다. 쓴 이름에서 낸 조각(자식)이면 남남이 아니다.
            if (w->call && b->call && w->via.size && !xv_is_anc(x, w->via, b->name)) continue;
            if (w->fld.size && b->fld.size && !sveq(w->fld, b->fld)) continue;
            if (xv_disjoint(w->lo, w->hi, b->lo, b->hi)) continue;
            if (w->t <= b->c && !(w->ls > 0 && b->c < w->ls)) continue;
            bool hit = w->ls > 0 && b->c < w->ls && b->l >= w->ls;      // 반복 안의 쓰기, 반복 앞에서 온 조각
            for (proven_size_t u = 0; u < x->nuses && !hit && w->t > b->c; u++) {
                const xv_use_t *uu = &x->uses[u];
                if (uu->bor == i && uu->t > w->t && xv_compat(&uu->p, &w->p)) hit = true;
            }
            if (!hit) continue;
            const bool sure = !w->soft && b->exact && (w->exact || (b->lo == 0 && b->hi == XV_END)) && !(b->raw && !sveq(w->fld, b->fld));
            if (sure) found = w; else if (!unsure) unsure = w;
        }
        if (found)
            xv_diag(x, true, xv_msg("`{}` views `{}` and is used later, but that storage is written on line {} — readers XOR writer "
                                    "(canon §8.12 (8f)). Finish with the slice before the write, or take it again after",
                                    b->name, b->root, found->line), found->line);
        else if (unsure)
            xv_diag(x, false, xv_msg("`{}` views `{}` and is used later, and that storage is written on line {}; whether the write "
                                     "touches the viewed range cannot be told at compile time (canon §8.12 (8f))",
                                     b->name, b->root, unsure->line), unsure->line);
    }
}

/* ── 드나드는 문 ───────────────────────────────────────────────────────── */
static xv_t g_xv;
static low_opinfo_t *g_tab; static proven_size_t g_ntab, g_captab; static proven_allocator_t g_alloc;

static bool xv_tab_add(const low_cst_t *f, sv_t mod) {
    if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1])) return true;
    const low_kw_t k = f->kids[0]->tok.kw;
    if (k != LOW_KW_FN && k != LOW_KW_PROC) return true;
    if (g_tab) g_tab[g_ntab] = (low_opinfo_t){ .name = f->kids[1]->tok.lex, .form = f, .mod = mod,
                                              .body = f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK ? f->kids[f->nkids - 1] : NULL };
    g_ntab++;
    return true;
}
static void xv_tab_walk(const low_parse_result_t *pr) {
    sv_t mod = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) continue;
        const low_kw_t k = f->kids[0]->tok.kw;
        if (k == LOW_KW_MODULE && f->nkids >= 2 && ck_atom(f->kids[1])) { mod = f->kids[1]->tok.lex; continue; }
        if (k == LOW_KW_ACTOR && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
            const low_cst_t *blk = f->kids[f->nkids - 1];
            for (proven_size_t q = 0; q < blk->nkids; q++) (void)xv_tab_add(blk->kids[q], mod);
            continue;
        }
        (void)xv_tab_add(f, mod);
    }
}
bool low_region_view_begin(proven_allocator_t work, const low_parse_result_t *pr) {
    g_alloc = work; g_tab = NULL; g_ntab = 0;
    xv_tab_walk(pr);                                   // 먼저 센다
    g_captab = g_ntab;
    proven_result_mem_mut_t m = work.alloc_fn(work.ctx, (g_captab ? g_captab : 1) * sizeof *g_tab, _Alignof(low_opinfo_t));
    if (m.err != PROVEN_OK) return false;
    g_tab = (low_opinfo_t *)m.value.ptr; g_ntab = 0;
    xv_tab_walk(pr);
    return true;
}
void low_region_view_end(void) {
    if (g_tab) g_alloc.free_fn(g_alloc.ctx, g_tab);
    g_tab = NULL; g_ntab = 0;
}

void low_region_view_op(const low_parse_result_t *pr, const low_cst_t *form, proven_array_t *diags, bool *ok,
                        bool report, bool emit, proven_size_t bor_base) {
    xv_t *x = &g_xv;
    memset(x, 0, sizeof *x);
    x->pr = pr; x->tab = g_tab; x->nt = g_ntab; x->form = form; x->diags = diags; x->ok = ok; x->report = report;
    const low_cst_t *body = (form->kids[form->nkids - 1]->kind == LOW_CST_BLOCK) ? form->kids[form->nkids - 1] : NULL;
    xv_block(x, body, 0);
    xv_judge(x);
    if (x->full && report) {
        low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT", .line = form->line, .col = 0, .file = low_cst_file_for_line(form, form->line),
                         .msg = "this op has more named slices or writes than the exclusivity checker's table — refused rather than "
                                "checked partly (canon §8.12 (8f))" };
        (void)proven_array_push(diags, &d);
        *ok = false;
    }
    if (!emit) return;
    // 모형(`check-events-model.py`)에는 구간이 없다 — 저장소 전체를 읽는 빌림만 낸다(잘라 낸 조각의 «겹치지 않음» 을 모형은 모른다).
    const sv_t opn = form->kids[1]->tok.lex;
    proven_size_t map[XV_BOR]; proven_size_t n = bor_base;
    for (proven_size_t i = 0; i < x->nbors; i++) {
        const xv_bor_t *b = &x->bors[i];
        map[i] = (proven_size_t)-1;
        if (b->mut || !b->exact || b->lo != 0 || b->hi != XV_END || b->fld.size) continue;
        map[i] = n++;
        low_pf("E {} C {} {} {}\n", low_sv(opn.ptr, (int)opn.size), low_sv(b->root.ptr, (int)b->root.size),
               PROVEN_ARG((int)0), PROVEN_ARG((size_t)b->c));
    }
    for (proven_size_t u = 0; u < x->nuses; u++)
        if (map[x->uses[u].bor] != (proven_size_t)-1)
            low_pf("U {} {} {} {}\n", low_sv(opn.ptr, (int)opn.size), PROVEN_ARG((size_t)map[x->uses[u].bor]),
                   PROVEN_ARG((int)0), PROVEN_ARG((size_t)x->uses[u].t));
    for (proven_size_t w = 0; w < x->nwrites; w++)
        if (!x->writes[w].via.size && !x->writes[w].fld.size)
            low_pf("O {} {} {} {}\n", low_sv(opn.ptr, (int)opn.size), low_sv(x->writes[w].root.ptr, (int)x->writes[w].root.size),
                   PROVEN_ARG((int)1), PROVEN_ARG((size_t)x->writes[w].t));
}
