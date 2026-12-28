// low_refs.c — 이름이 쓰이는 자리의 표. 짜임은 low_refs.h.
#include "low_refs.h"
#include "low_mem.h"
#include "low_fmt.h"
#include <string.h>
#include <stdlib.h>

bool g_refs_on;
typedef enum { SP_WORD, SP_FIELD, SP_METHOD, SP_LITFIELD, SP_DECLOP, SP_DECLTYPE, SP_DECLFIELD, SP_BIND, SP_NOTE } spot_t;   // SP_NOTE: 낱말이지만 op · 타입 · 칸의 이름이 아니다(빌트인 이름 · 순서 낱말 · 파이프 단)
typedef struct { proven_u8str_view_t file, mod, op, owner, name, qual; proven_u32 line, col; proven_u8 pos, kind; bool raw; } ref_t;
typedef struct { ref_t *p; proven_size_t n, cap; } tab_t;
static tab_t g_sv, g_nt;   // ① 조사 · ② 답

static proven_u8str_view_t cs(const char *s) { return proven_u8str_view_from_cstr(s ? s : ""); }
static bool eq(proven_u8str_view_t a, proven_u8str_view_t b) { return proven_u8str_view_eq(a, b); }
static bool is(proven_u8str_view_t a, const char *b) { return eq(a, cs(b)); }
static void put(tab_t *t, ref_t r) { LOW_FIT(t->p, t->cap, t->n + 1); t->p[t->n++] = r; }
static proven_u8str_view_t last(proven_u8str_view_t v, proven_u8str_view_t *pre) {   // `a.b.c` → c (앞은 pre)
    if (pre) *pre = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '#') { v.size = i; break; }   // 찍은 사본의 꼬리(`push#u64`)를 뗀다
    for (proven_size_t i = v.size; i > 1; i--) if (v.ptr[i - 1] == ':' && v.ptr[i - 2] == ':')
    {
        const proven_u8str_view_t t = { v.ptr + i, v.size - i };
        if (t.size == 8 && !memcmp(t.ptr, "parallel", 8)) return last((proven_u8str_view_t){ v.ptr, i - 2 }, pre);   // `total::parallel` 은 total 을 나눠 부른 것이다
        return t;
    }
    for (proven_size_t i = v.size; i > 0; i--) if (v.ptr[i - 1] == '.') {
        if (pre) *pre = (proven_u8str_view_t){ v.ptr, i - 1 };
        return (proven_u8str_view_t){ v.ptr + i, v.size - i };
    }
    return v;
}
static bool atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }
static bool word(const low_cst_t *n) { return atom(n) && n->tok.kind == LOW_TOK_IDENT; }
// 이 낱말의 **다음** 낱말은 정해진 말이다: `call_builtin sha256` · `order acquire`
static bool fixed_next(const low_cst_t *a, const low_cst_t *nx) {
    if (!word(nx)) return false;
    if (is(a->tok.lex, "call_builtin")) return true;
    if (!is(a->tok.lex, "order")) return false;           // `order` 는 타입 · 칸의 이름으로도 쓴다 — 뒤가 다섯 순서일 때만 순서다
    const proven_u8str_view_t w = nx->tok.lex;
    return is(w, "relaxed") || is(w, "acquire") || is(w, "release") || is(w, "acq_rel") || is(w, "seq_cst");
}
static bool pipe_head(const low_cst_t *n) { return n->kind == LOW_CST_FORM && n->nkids > 1 && atom(n->kids[0]) && is(n->kids[0]->tok.lex, "pipe") && n->kids[n->nkids - 1]->kind == LOW_CST_BLOCK; }

typedef struct { proven_u8str_view_t file, mod, op, owner; bool raw; } sctx_t;
static void sv_put(const sctx_t *x, const low_cst_t *a, spot_t pos) {
    ref_t r = { .file = x->file, .mod = x->mod, .op = x->op, .owner = x->owner, .line = a->tok.line, .col = a->tok.col, .pos = (proven_u8)pos, .raw = x->raw };
    r.name = last(a->tok.lex, &r.qual);
    if (!r.qual.size) r.qual = a->qual_mod;
    put(&g_sv, r);
}
static void sv_walk(const sctx_t *x, const low_cst_t *n) {
    if (!n) return;
    if (word(n)) { sv_put(x, n, SP_WORD); return; }
    if (pipe_head(n)) {                                   // 파이프의 단 `map dbl .` — 첫 낱말은 단의 이름이다
        const low_cst_t *b = n->kids[n->nkids - 1];
        for (proven_size_t q = 1; q + 1 < n->nkids; q++) sv_walk(x, n->kids[q]);
        for (proven_size_t q = 0; q < b->nkids; q++)
            if (b->kids[q]->kind == LOW_CST_FORM && b->kids[q]->nkids && word(b->kids[q]->kids[0])) {
                low_cst_t t = *b->kids[q]; sv_put(x, t.kids[0], SP_NOTE); t.kids++; t.nkids--; sv_walk(x, &t);
            } else sv_walk(x, b->kids[q]);
        return;
    }
    proven_size_t i = 0;
    for (; i < n->nkids; i++) {
        const low_cst_t *a = n->kids[i];
        if (!word(a)) { sv_walk(x, a); continue; }
        const bool fld = is(a->tok.lex, "field") || is(a->tok.lex, "read_volatile"), met = is(a->tok.lex, "method");
        if ((fld || met) && i + 2 < n->nkids) {          // field <받는 것> <칸…> — 받는 것은 낱말 하나이거나 괄호로 묶인 식이다
            const low_cst_t *rv = n->kids[i + 1];
            sv_walk(x, rv);
            proven_size_t j = i + 2;
            for (; j < n->nkids && atom(n->kids[j]); j++)
                if (word(n->kids[j])) sv_put(x, n->kids[j], met ? SP_METHOD : SP_FIELD);
            i = j - 1;
            continue;
        }
        if (i + 1 < n->nkids && fixed_next(a, n->kids[i + 1])) { sv_put(x, a, SP_NOTE); sv_put(x, n->kids[++i], SP_NOTE); continue; }
        if (is(a->tok.lex, "offset_of") && i + 2 < n->nkids && word(n->kids[i + 1]) && word(n->kids[i + 2])) {   // offset_of <타입> <칸>
            sv_put(x, n->kids[i + 1], SP_WORD);
            sctx_t y = *x; y.owner = n->kids[i + 1]->tok.lex; sv_put(&y, n->kids[i + 2], SP_LITFIELD);
            i += 2; continue;
        }
        if (is(a->tok.lex, "lit") && i + 1 < n->nkids) {  // lit <타입> do 칸 값 . … end
            const low_cst_t *l = n->kids[i + 1];
            while (l && l->kind == LOW_CST_GROUP && l->nkids == 1) l = l->kids[0];
            const low_cst_t *b = l && l->kind == LOW_CST_FORM && l->nkids > 1 ? l->kids[l->nkids - 1] : NULL;
            const low_cst_t *th = b ? l->kids[0] : NULL;       // 타입의 머리 — `lit (gv t a) do …` 는 괄호 안에 있다
            while (th && !atom(th) && th->nkids) th = th->kids[0];
            if (b && b->kind == LOW_CST_BLOCK && word(th) && !is(th->tok.lex, "array")) {
                for (proven_size_t q = 0; q + 1 < l->nkids; q++) sv_walk(x, l->kids[q]);
                sctx_t y = *x; y.owner = th->tok.lex;
                for (proven_size_t q = 0; q < b->nkids; q++) {
                    const low_cst_t *f = b->kids[q];
                    if (f->kind == LOW_CST_FORM && f->nkids && word(f->kids[0])) {
                        sv_put(&y, f->kids[0], SP_LITFIELD);
                        for (proven_size_t z = 1; z < f->nkids; z++) sv_walk(x, f->kids[z]);
                    } else sv_walk(x, f);
                }
                i++; continue;
            }
        }
        const bool bind = a->tok.kw == LOW_KW_LET || a->tok.kw == LOW_KW_VAR || a->tok.kw == LOW_KW_FOR || is(a->tok.lex, "input");
        if (bind && i + 1 < n->nkids && word(n->kids[i + 1])) {
            proven_size_t j = i + 1;
            if (is(n->kids[j]->tok.lex, "comptime") && j + 1 < n->nkids && word(n->kids[j + 1])) j++;
            sv_put(x, n->kids[j], SP_BIND); i = j; continue;
        }
        sv_put(x, a, SP_WORD);
    }
}
static void sv_words(const sctx_t *x, const low_cst_t *n) {
    if (word(n)) { sv_put(x, n, SP_WORD); return; }
    for (proven_size_t i = 0; i < n->nkids; i++) if (n->kids[i]) sv_words(x, n->kids[i]);
}
void low_refs_walk_calls(const low_cst_t *n, void (*fn)(void *, const low_cst_t *, const low_cst_t *), void *ctx) {
    static const low_cst_t *top; static int deep; static bool stage;
    if (!deep) top = n;
    deep++;
    const bool pipe = stage; stage = false;
    for (proven_size_t i = 0; n && i < n->nkids; i++) {
        const low_cst_t *a = n->kids[i];
        if (!word(a)) {
            if (a && a->kind == LOW_CST_BLOCK && pipe_head(n))
                for (proven_size_t q = 0; q < a->nkids; q++) { stage = true; low_refs_walk_calls(a->kids[q], fn, ctx); stage = false; }
            else if (a) low_refs_walk_calls(a, fn, ctx);
            continue;
        }
        if (i + 1 < n->nkids && fixed_next(a, n->kids[i + 1])) { i++; continue; }
        if (!i && pipe) continue;
        if ((is(a->tok.lex, "field") || is(a->tok.lex, "read_volatile") || is(a->tok.lex, "method")) && i + 2 < n->nkids) {
            if (word(n->kids[i + 1])) fn(ctx, top, n->kids[i + 1]); else low_refs_walk_calls(n->kids[i + 1], fn, ctx);
            for (i += 2; i < n->nkids && atom(n->kids[i]); i++) {}
            i--; continue;
        }
        fn(ctx, top, a);
    }
    deep--;
}
static void sv_form(sctx_t *x, const low_cst_t *f) {
    if (f->kind != LOW_CST_FORM || f->nkids < 2 || !atom(f->kids[0])) return;
    const low_kw_t kw = f->kids[0]->tok.kw;
    const proven_u8str_view_t hd = f->kids[0]->tok.lex;
    if (kw == LOW_KW_MODULE) { x->mod = f->kids[1]->tok.lex; return; }
    if (x->raw && kw != LOW_KW_TEST) {   // 원문은 아직 나무가 아니다 — 낱말의 자리만 적는다
        x->op = f->kids[1]->kind == LOW_CST_ATOM ? f->kids[1]->tok.lex : hd;
        sv_words(x, f); return;
    }
    const bool op = kw == LOW_KW_FN || kw == LOW_KW_PROC, st = is(hd, "struct"), ty = st || is(hd, "enum") || is(hd, "type") || is(hd, "newtype") || is(hd, "trait") || kw == LOW_KW_ACTOR;
    proven_size_t i = 1;
    if (op || ty) {
        x->op = f->kids[1]->tok.lex; i = 2;
        if (word(f->kids[1])) sv_put(x, f->kids[1], op ? SP_DECLOP : SP_DECLTYPE);
    } else x->op = hd;
    if (st && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) {
        const low_cst_t *b = f->kids[f->nkids - 1];
        for (; i + 1 < f->nkids; i++) sv_walk(x, f->kids[i]);
        x->owner = f->kids[1]->tok.lex;
        for (proven_size_t q = 0; q < b->nkids; q++) {
            const low_cst_t *d = b->kids[q];
            if (d->kind != LOW_CST_FORM || d->nkids < 2 || !word(d->kids[0])) continue;
            if (is(d->kids[0]->tok.lex, "mmio") || is(d->kids[0]->tok.lex, "storage") || is(d->kids[0]->tok.lex, "layout") || is(d->kids[0]->tok.lex, "satisfies") || is(d->kids[0]->tok.lex, "input") || is(d->kids[0]->tok.lex, "align")) {
                for (proven_size_t z = 1; z < d->nkids; z++) sv_walk(x, d->kids[z]);   // 칸이 아니라 절이다
                continue;
            }
            sv_put(x, d->kids[0], SP_DECLFIELD);
            for (proven_size_t z = 1; z < d->nkids; z++) sv_walk(x, d->kids[z]);
        }
        x->owner = (proven_u8str_view_t){ 0 };
        return;
    }
    // 본문은 한 줄로 본다 — `input` · `let` 뒤의 이름을 묶는 자리로 가른다
    low_cst_t tail = *f; tail.kids = f->kids + i; tail.nkids = f->nkids - i;
    sv_walk(x, &tail);
}
void low_refs_survey(const low_parse_result_t *pr, bool raw) {
    sctx_t x = { .raw = raw };
    for (proven_size_t i = 0; i < pr->nforms; i++) { x.file = cs(pr->forms[i]->file); sv_form(&x, pr->forms[i]); }
}

void low_refs_note_(low_ref_kind_t k, proven_u8str_view_t mod, proven_u8str_view_t owner, proven_u8str_view_t name,
                    const low_cst_t *form, const low_token_t *at) {
    ref_t r = { .file = cs(form ? form->file : NULL), .mod = mod, .line = at->line, .col = at->col, .kind = (proven_u8)k };
    if (form && form->nkids > 1 && atom(form->kids[1])) r.op = form->kids[1]->tok.lex;
    r.owner = last(owner, NULL); r.name = last(name, k == LOW_REF_CALL ? &r.owner : NULL);   // `counter.bump` — 앞은 타입이다
    put(&g_nt, r);
}

static int vcmp(proven_u8str_view_t a, proven_u8str_view_t b) {
    const proven_size_t m = a.size < b.size ? a.size : b.size;
    const int c = m ? memcmp(a.ptr, b.ptr, m) : 0;
    return c ? c : (a.size > b.size) - (a.size < b.size);
}
static int at_cmp(const ref_t *a, const ref_t *b) {
    const int c = vcmp(a->file, b->file);
    if (c) return c;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->col > b->col) - (a->col < b->col);
}
static int nt_cmp(const void *pa, const void *pb) {
    const ref_t *a = pa, *b = pb;
    int c = at_cmp(a, b);
    if (!c) c = vcmp(a->mod, b->mod);
    if (!c) c = vcmp(a->owner, b->owner);
    if (!c) c = vcmp(a->name, b->name);
    return c ? c : (int)b->kind - (int)a->kind;          // 같은 자리의 쓰기가 읽기보다 앞선다
}
static int sv_cmp(const void *a, const void *b) { const int c = at_cmp(a, b); return c ? c : (int)((const ref_t *)a)->raw - (int)((const ref_t *)b)->raw; }

typedef struct { proven_u8str_view_t mod, owner, name; } want_t;
// `build/../../lib/x.low` → `../lib/x.low` (경로의 `이름/..` 을 접는다)
static void put_path(low_out_t *out, proven_u8str_view_t v) {
    char b[1024]; size_t n = 0;
    if (v.size >= sizeof b) { low_write(out, v.ptr, v.size); return; }
    for (proven_size_t i = 0; i < v.size; ) {
        proven_size_t j = i; while (j < v.size && v.ptr[j] != '/') j++;
        const size_t m = j - i;
        size_t k = n; if (k && b[k - 1] == '/') k--;
        size_t h = k; while (h && b[h - 1] != '/') h--;
        const bool up = m == 2 && v.ptr[i] == '.' && v.ptr[i + 1] == '.';
        if (up && k > h && !(k - h == 2 && b[h] == '.' && b[h + 1] == '.') && !(k - h == 1 && b[h] == '.')) n = h;
        else { memcpy(b + n, v.ptr + i, m); n += m; if (j < v.size) b[n++] = '/'; }
        i = j + 1;
    }
    low_write(out, b, n);
}
static void line_of(low_out_t *out, const char *kind, const ref_t *s, proven_u8str_view_t mod, proven_u8str_view_t owner, proven_u8str_view_t name) {
    low_puts(out, kind); low_putc(out, '\t');
    put_path(out, s->file); low_fpf(out, ":{}:{}\t", PROVEN_ARG((size_t)s->line), PROVEN_ARG((size_t)s->col));
    if (mod.size) { low_write(out, mod.ptr, mod.size); low_putc(out, '.'); }
    if (owner.size) { low_write(out, owner.ptr, owner.size); low_putc(out, '.'); }
    low_write(out, name.ptr, name.size); low_putc(out, '\t');
    if (s->mod.size) { low_write(out, s->mod.ptr, s->mod.size); low_putc(out, '.'); }
    low_write(out, s->op.ptr, s->op.size); low_putc(out, '\n');
}
static bool hit(const want_t *w, proven_u8str_view_t mod, proven_u8str_view_t owner, proven_u8str_view_t name) {
    return !w || (eq(w->name, name) && (!w->owner.size || eq(w->owner, owner)) && (!w->mod.size || eq(w->mod, mod)));
}
// 이 낱말이 선언된 것(op · 타입 · 칸)의 이름인가 — 전부를 낼 때 지역 이름을 거른다
static bool declared(proven_u8str_view_t n, spot_t pos, proven_u8str_view_t *mod, int *count) {
    *count = 0;
    for (proven_size_t i = 0; i < g_sv.n; i++) if (g_sv.p[i].pos == pos && eq(g_sv.p[i].name, n)) { if (!(*count)++) *mod = g_sv.p[i].mod; }
    return *count > 0;
}

int low_refs_print(const char *what, low_out_t *out) {
    want_t w = { 0 }; const want_t *wp = NULL;
    bool wf = false, wo = false, wt = false;               // 물은 것이 칸 · op · 타입
    if (g_nt.n) qsort(g_nt.p, g_nt.n, sizeof *g_nt.p, nt_cmp);
    if (g_sv.n) qsort(g_sv.p, g_sv.n, sizeof *g_sv.p, sv_cmp);
    if (what) {
        proven_u8str_view_t pre, p2; w.name = last(cs(what), &pre);
        // 앞마디가 타입이면 칸(또는 타입에 딸린 op), 아니면 모듈이다
        for (int round = 0; round < 2 && !wp; round++) {
            for (proven_size_t i = 0; i < g_sv.n; i++) {
                const ref_t *s = &g_sv.p[i];
                if (!eq(s->name, w.name)) continue;
                proven_u8str_view_t own = last(pre, &p2);
                if (s->pos == SP_DECLFIELD && pre.size && eq(last(s->owner, NULL), own) && (!p2.size || eq(p2, s->mod))) { wf = true; w.owner = own; w.mod = p2; }
                if (s->pos == SP_DECLOP && s->qual.size && eq(last(s->qual, NULL), own) && (!p2.size || eq(p2, s->mod))) { wo = true; w.owner = own; w.mod = p2; }
                if (s->pos == SP_DECLOP && !s->qual.size && (!pre.size || eq(pre, s->mod))) { wo = true; w.mod = pre; }
                if (s->pos == SP_DECLTYPE && (!pre.size || eq(pre, s->mod))) { wt = true; w.mod = pre; }
            }
            wp = &w;
        }
        if (!wf && !wo && !wt) { low_fpf(low_stderr(), "refs: `{}` — no operation, type or `type.field` of that name is declared in this unit\n", proven_arg_cstr(what)); return 1; }
    }
    static const char *const KN[] = { "read", "write", "init", "match", "call" };
    proven_size_t nhit = 0, nunk = 0, ndecl = 0;
    proven_size_t q = 0;
    for (proven_size_t i = 0; i < g_sv.n; i++) {
        ref_t one = g_sv.p[i]; const ref_t *s = &one;
        const bool first = !i || at_cmp(&g_sv.p[i - 1], s);
        for (proven_size_t z = i + 1; first && z < g_sv.n && !at_cmp(&g_sv.p[z], s); z++)
            if (g_sv.p[z].raw && !one.raw) { one.name = g_sv.p[z].name; if (g_sv.p[z].qual.size) one.qual = g_sv.p[z].qual; break; }   // 이름은 원문이 적은 대로
        // `rect.area` · `모듈.타입.op` 의 앞마디가 타입이면 그 타입을 쓴 것이다
        if (first && s->qual.size && (!wp || wt)) {
            proven_u8str_view_t tm = { 0 }, qm; int tc = 0; const proven_u8str_view_t ty = last(s->qual, &qm);
            if ((!wp || eq(w.name, ty)) && declared(ty, SP_DECLTYPE, &tm, &tc)) {
                if (qm.size) tm = qm;
                if (tc == 1 || qm.size) { if (hit(wp, tm, (proven_u8str_view_t){ 0 }, ty)) { line_of(out, "type", s, tm, (proven_u8str_view_t){ 0 }, ty); nhit++; } }
                else { line_of(out, "unknown", s, cs("?"), (proven_u8str_view_t){ 0 }, ty); nunk++; }
            }
        }
        while (q < g_nt.n && at_cmp(&g_nt.p[q], s) < 0) q++;
        if (!first) continue;
        if (s->pos == SP_DECLOP || s->pos == SP_DECLTYPE || s->pos == SP_DECLFIELD) {
            const bool f = s->pos == SP_DECLFIELD;
            const proven_u8str_view_t own = f ? last(s->owner, NULL) : s->qual;
            if (hit(wp, s->mod, own, s->name) && (!wp || (f ? wf : s->pos == SP_DECLOP ? wo : wt))) { line_of(out, "decl", s, s->mod, own, s->name); ndecl++; }
            continue;
        }
        if (s->pos == SP_BIND || s->pos == SP_NOTE) continue;
        if (!first) continue;
        bool local = false;                                // 이 op 안에서 묶은 이름이면 op 의 부름이 아니다
        if (s->pos == SP_WORD && !s->qual.size)
            for (proven_size_t z = i; z-- > 0 && !local && eq(g_sv.p[z].file, s->file) && eq(g_sv.p[z].op, s->op); )
                local = g_sv.p[z].pos == SP_BIND && eq(g_sv.p[z].name, s->name);
        for (proven_size_t z = q; local && z < g_nt.n && !at_cmp(&g_nt.p[z], s); z++) local = g_nt.p[z].kind == LOW_REF_CALL;   // 칸으로 풀린 자리는 칸이다
        if (local) continue;
        bool any = false; const ref_t *pv = NULL;
        for (proven_size_t z = q; z < g_nt.n && !at_cmp(&g_nt.p[z], s); z++) {
            const ref_t *r = &g_nt.p[z];
            any = true;
            if (pv && eq(pv->mod, r->mod) && eq(pv->owner, r->owner) && eq(pv->name, r->name)) continue;
            pv = r;
            if (!hit(wp, r->mod, r->owner, r->name) || (wp && (r->kind == LOW_REF_CALL ? !wo : !wf))) continue;
            line_of(out, KN[r->kind], s, r->mod, r->owner, r->name); nhit++;
        }
        if (any) continue;
        // 타입 검사기가 답하지 않은 낱말
        const bool fpos = s->pos == SP_FIELD || s->pos == SP_LITFIELD;
        proven_u8str_view_t m = { 0 }; int c = 0;
        if (s->owner.size && s->pos == SP_LITFIELD) {     // 타입을 글로 적은 자리 — 그 이름의 구조체가 하나이고 그 칸이 있으면 풀렸다
            proven_u8str_view_t oq, on = last(s->owner, &oq); const ref_t *d = NULL; int nd = 0;
            for (proven_size_t z = 0; z < g_sv.n; z++)
                if (g_sv.p[z].pos == SP_DECLFIELD && eq(g_sv.p[z].name, s->name) && eq(last(g_sv.p[z].owner, NULL), on) && (!oq.size || eq(oq, g_sv.p[z].mod))) { d = &g_sv.p[z]; nd++; }
            if (nd == 1) {
                if (hit(wp, d->mod, on, s->name) && (!wp || wf)) { line_of(out, "init", s, d->mod, on, s->name); nhit++; }
                continue;
            }
        }
        if (fpos || (s->raw && declared(s->name, SP_DECLFIELD, &m, &c))) {   // 다시 쓰면서 사라진 자리(`dim field …`)도 낸다
            if (wp ? (wf && eq(w.name, s->name)) : declared(s->name, SP_DECLFIELD, &m, &c)) { line_of(out, "unknown", s, (proven_u8str_view_t){ 0 }, cs("?"), s->name); nunk++; }
            continue;
        }
        if (wp && !eq(w.name, s->name)) continue;
        if ((!wp || wt) && s->pos == SP_WORD && declared(s->name, SP_DECLTYPE, &m, &c)) {
            const bool mine = !s->qual.size && c > 1;        // 여러 모듈의 같은 타입 이름을 한정 없이 적었다
            bool here = false;
            if (mine) for (proven_size_t z = 0; z < g_sv.n && !here; z++) here = g_sv.p[z].pos == SP_DECLTYPE && eq(g_sv.p[z].name, s->name) && eq(g_sv.p[z].mod, s->mod);
            const proven_u8str_view_t tm = s->qual.size ? s->qual : here ? s->mod : m;
            if (mine && !here) { line_of(out, "unknown", s, cs("?"), (proven_u8str_view_t){ 0 }, s->name); nunk++; }
            else if (hit(wp, tm, (proven_u8str_view_t){ 0 }, s->name)) { line_of(out, "type", s, tm, (proven_u8str_view_t){ 0 }, s->name); nhit++; }
            continue;
        }
        if ((!wp || wo) && declared(s->name, SP_DECLOP, &m, &c)) {
            if (wp && w.mod.size && s->qual.size && !eq(s->qual, w.mod) && !w.owner.size) continue;   // 다른 모듈을 또렷이 가리킨다
            line_of(out, "unknown", s, s->qual, (proven_u8str_view_t){ 0 }, s->name); nunk++;
        }
    }
    if (what) low_fpf(low_stderr(), "refs: `{}` — {} declaration(s), {} use(s), {} place(s) this tool could not resolve{}\n", proven_arg_cstr(what),
                      PROVEN_ARG((size_t)ndecl), PROVEN_ARG((size_t)nhit), PROVEN_ARG((size_t)nunk),
                      proven_arg_cstr(nunk ? " (`unknown` — look at them by hand: it is not «not used»)" : ""));
    return nunk ? 3 : 0;
}
