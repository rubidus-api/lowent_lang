// low_doc.c — lowdoc prototype (RFC-0033 D12). Card fields → Markdown, deterministic
// section order. Reuses the shared front-end CST; no new parser.
//
//   (1) S4-aware:  requires/ensures grade badges [static|debug|assume]; calc = pure.
//   (2) output:    stdout, or <dir>/<module>.md + <dir>/llms.txt (--doc-out).
//   (3) prose:     a `lowdoc` clause, else adjacent `rem` comments rescanned from source.
#include "low_doc.h"
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/stat.h>

#include "low_token.h"
#include "low_diag.h"
#include "low_check.h"
#include "low_typecheck.h"
#include "low_contract.h"
#include "low_region.h"
#include "proven/array.h"

// one S4 diagnostic, attributed to an op by line
typedef struct { const char *code; const char *msg; proven_u32 line; } sd_t;
typedef struct { sd_t *v; proven_size_t n, cap; } sd_list_t;
static void sd_collect(proven_array_t *da, sd_list_t *l) {
    LOW_FIT(l->v, l->cap, l->n + da->len + 1);
    for (proven_size_t i = 0; i < da->len; i++) {
        const low_diag_t *d = PROVEN_ARRAY_GET(da, low_diag_t, i);
        l->v[l->n++] = (sd_t){ .code = d->code, .msg = low_diag_text(d), .line = d->line };
    }
}
static proven_u32 form_first_line(const low_cst_t *f) {
    if (f->kind == LOW_CST_FORM && f->nkids > 0) return f->kids[0]->tok.line;
    return f->tok.line;
}

static bool dv(proven_u8str_view_t v, const char *s) { return proven_u8str_view_eq(v, proven_u8str_view_from_cstr(s)); }
static void ev(low_out_t *o, proven_u8str_view_t v) { if (v.size) low_write(o, v.ptr, v.size); }

// the flat MVP clause vocabulary (+ the lowdoc prose clause) = clause boundaries
static bool is_clause(proven_u8str_view_t v) {
    return dv(v,"input")||dv(v,"output")||dv(v,"effects")||dv(v,"requires")||dv(v,"ensures")||
           dv(v,"errors")||dv(v,"access")||dv(v,"inplace")||dv(v,"invalidates")||dv(v,"disjoint")||dv(v,"origin")||dv(v,"tests")||dv(v,"caps")||dv(v,"allocation")||
           dv(v,"unsafe")||dv(v,"lowdoc");
}
static bool is_grade(proven_u8str_view_t v) { return dv(v,"static")||dv(v,"debug")||dv(v,"assume"); }
static bool clause_here(const low_cst_t *f, proven_size_t j, const char *kw) {
    return f->kids[j]->kind == LOW_CST_ATOM && dv(f->kids[j]->tok.lex, kw);
}
// render a value node inline (atom text, or a parenthesised group/form for `(len data)`)
static void emit_node(low_out_t *o, const low_cst_t *nd);
static void emit_seq(low_out_t *o, const low_cst_t *nd) {  // operands of a form (kids[0] IS the head), or a bare atom
    if (nd->kind == LOW_CST_ATOM) { ev(o, low_tok_body(&nd->tok)); return; }
    if (nd->kind == LOW_CST_FORM) { for (proven_size_t k = 0; k < nd->nkids; k++) { if (k) low_putc(o, ' '); emit_node(o, nd->kids[k]); } return; }
    emit_node(o, nd);
}
static void emit_node(low_out_t *o, const low_cst_t *nd) {
    if (nd->kind == LOW_CST_ATOM) { ev(o, low_tok_body(&nd->tok)); return; }
    if (nd->kind == LOW_CST_GROUP) { low_putc(o, '('); if (nd->nkids) emit_seq(o, nd->kids[0]); low_putc(o, ')'); return; }
    if (nd->kind == LOW_CST_FORM)  { low_putc(o, '('); emit_seq(o, nd); low_putc(o, ')'); }
}
static proven_size_t run_end(const low_cst_t *f, proven_size_t s) {  // next clause-kw atom / block
    proven_size_t j = s;
    while (j < f->nkids && f->kids[j]->kind != LOW_CST_BLOCK &&
           !(f->kids[j]->kind == LOW_CST_ATOM && is_clause(f->kids[j]->tok.lex))) j++;
    return j;
}
static void emit_run(low_out_t *o, const low_cst_t *f, proven_size_t s, proven_size_t e) {
    for (proven_size_t k = s; k < e; k++) { if (k > s) low_putc(o, ' '); emit_node(o, f->kids[k]); }
}

// ── prose sources ─────────────────────────────────────────────────────────────
// a `lowdoc "…" | text …` clause value view (empty if none)
static proven_u8str_view_t lowdoc_clause(const low_cst_t *f) {
    for (proven_size_t j = 2; j + 1 < f->nkids; j++)
        if (clause_here(f, j, "lowdoc")) return low_tok_body(&f->kids[j + 1]->tok);
    return (proven_u8str_view_t){ 0 };
}
static proven_u8str_view_t trim_lead(proven_u8str_view_t v) {
    proven_size_t i = 0; while (i < v.size && (v.ptr[i] == ' ' || v.ptr[i] == '\t')) i++;
    return (proven_u8str_view_t){ v.ptr + i, v.size - i };
}
// source line `n` (1-based, no newline)
static proven_u8str_view_t line_at(proven_u8str_view_t src, proven_u32 n) {
    proven_u32 cur = 1; proven_size_t start = 0;
    for (proven_size_t i = 0; i <= src.size; i++) {
        if (i == src.size || src.ptr[i] == '\n') {
            if (cur == n) { proven_size_t e = i; if (e > start && src.ptr[e-1] == '\r') e--; return (proven_u8str_view_t){ src.ptr + start, e - start }; }
            cur++; start = i + 1;
        }
    }
    return (proven_u8str_view_t){ 0 };
}
// a `rem …` comment line → its content view (after "rem "); ok=false if not a rem line
static proven_u8str_view_t rem_content(proven_u8str_view_t line, bool *ok) {
    proven_u8str_view_t t = trim_lead(line);
    if (t.size >= 3 && t.ptr[0]=='r' && t.ptr[1]=='e' && t.ptr[2]=='m' && (t.size == 3 || t.ptr[3]==' ')) {
        *ok = true; proven_size_t o = (t.size > 3) ? 4 : 3; return (proven_u8str_view_t){ t.ptr + o, t.size - o };
    }
    *ok = false; return (proven_u8str_view_t){ 0 };
}
// adjacent `rem` lines above the op head, in source order; returns count
static proven_size_t collect_rem(const low_cst_t *f, proven_u8str_view_t src, proven_u8str_view_t *lines, proven_size_t cap) {
    proven_u32 head = f->kids[0]->tok.line;
    if (head < 2 || src.size == 0) return 0;
    proven_size_t n = 0;
    for (proven_u32 ln = head - 1; ln >= 1 && n < cap; ln--) {
        bool ok = false; proven_u8str_view_t c = rem_content(line_at(src, ln), &ok);
        if (!ok) break;
        lines[n++] = c;                              // bottom-up
    }
    for (proven_size_t i = 0; i < n / 2; i++) { proven_u8str_view_t t = lines[i]; lines[i] = lines[n-1-i]; lines[n-1-i] = t; }  // → source order
    return n;
}
// (content hash is FNV-1a, inlined in body_present — stand-in for the RFC-0012 hash)

// ── effect inference (declared vs actual) ─────────────────────────────────────
typedef struct { proven_u8str_view_t name, eff[32]; proven_size_t neff; } opeff_t;
static opeff_t *g_ops; static proven_size_t g_nops, g_ops_cap;
// ★ 정규화된 요약을 부르려면 **단위 전체**가 필요하다(효과가 호출을 타고 전파되므로).
static const low_parse_result_t *g_pr;

static bool is_op(const low_cst_t *f);  // fwd (defined below)
static void build_opeff(const low_parse_result_t *pr) {
    g_nops = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!is_op(f)) continue;
        LOW_FIT(g_ops, g_ops_cap, g_nops + 1);
        opeff_t *e = &g_ops[g_nops++];
        e->name = f->kids[1]->tok.lex; e->neff = 0;
        for (proven_size_t j = 2; j < f->nkids; j++) {
            if (!(f->kids[j]->kind == LOW_CST_ATOM && dv(f->kids[j]->tok.lex, "effects"))) continue;
            for (proven_size_t k = j + 1; k < f->nkids && f->kids[k]->kind == LOW_CST_ATOM &&
                 !is_clause(f->kids[k]->tok.lex) && e->neff < 32; k++)
                if (!dv(f->kids[k]->tok.lex, "none")) e->eff[e->neff++] = f->kids[k]->tok.lex;
            break;
        }
    }
}
static bool walk_mentions(const low_cst_t *nd, const char *name) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM)
        return proven_u8str_view_eq(nd->tok.lex, proven_u8str_view_from_cstr(name));
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (walk_mentions(nd->kids[i], name)) return true;
    return false;
}
// ★ 옛 walk_infer 는 **지웠다.** 두 번째 추론 경로가 존재하는 한, 그것은 언젠가 갈린다.
//   (실제로 갈렸다: 이 파일은 `print` 둘만 알았다.)

// ── per-op render ─────────────────────────────────────────────────────────────
static void render_prose(low_out_t *o, const low_cst_t *f, proven_u8str_view_t src, proven_u8str_view_t *out_summary) {
    proven_u8str_view_t cl = lowdoc_clause(f);          // (3) clause takes priority (D12: 절 > 인접)
    if (cl.size) {
        proven_size_t nl = 0; while (nl < cl.size && cl.ptr[nl] != '\n') nl++;
        low_putc(o, '\n'); low_write(o, cl.ptr, nl); low_putc(o, '\n');
        if (out_summary) *out_summary = (proven_u8str_view_t){ cl.ptr, nl };
        if (nl < cl.size) { low_putc(o, '\n'); low_write(o, cl.ptr + nl + 1, cl.size - nl - 1); low_putc(o, '\n'); }
        return;
    }
    // (3) rescan adjacent `rem` lines directly above the op head (source order)
    LOW_TABLE(proven_u8str_view_t, lines, f->kids[0]->tok.line); proven_size_t n = collect_rem(f, src, lines, lines_cap);
    if (n == 0) return;
    low_putc(o, '\n'); ev(o, lines[0]); low_putc(o, '\n');           // first line = summary
    if (out_summary) *out_summary = lines[0];
    if (n > 1) { low_putc(o, '\n'); for (proven_size_t k = 1; k < n; k++) { ev(o, lines[k]); low_putc(o, '\n'); } }
}
// description body only (matches body_present's hashed bytes); for details externalization
static void emit_body(low_out_t *o, const low_cst_t *f, proven_u8str_view_t src) {
    proven_u8str_view_t cl = lowdoc_clause(f);
    if (cl.size) {
        proven_size_t nl = 0;
        while (nl < cl.size && cl.ptr[nl] != '\n') nl++;
        if (nl + 1 < cl.size) low_write(o, cl.ptr + nl + 1, cl.size - nl - 1);
        return;
    }
    LOW_TABLE(proven_u8str_view_t, lines, f->kids[0]->tok.line); proven_size_t n = collect_rem(f, src, lines, lines_cap);
    for (proven_size_t k = 1; k < n; k++) { low_write(o, lines[k].ptr, lines[k].size); low_putc(o, '\n'); }
}
static bool body_present(const low_cst_t *f, proven_u8str_view_t src, unsigned *hash) {
    unsigned h = 2166136261u; bool any = false;
    proven_u8str_view_t cl = lowdoc_clause(f);
    if (cl.size) { proven_size_t nl = 0; while (nl < cl.size && cl.ptr[nl] != '\n') nl++;
        for (proven_size_t i = nl + 1; i < cl.size; i++) { h ^= cl.ptr[i]; h *= 16777619u; any = true; } }
    else { LOW_TABLE(proven_u8str_view_t, lines, f->kids[0]->tok.line); proven_size_t n = collect_rem(f, src, lines, lines_cap);
        for (proven_size_t k = 1; k < n; k++) { for (proven_size_t i = 0; i < lines[k].size; i++) { h ^= lines[k].ptr[i]; h *= 16777619u; } h ^= '\n'; h *= 16777619u; any = true; } }
    *hash = h; return any;
}

static void render_contract_kind(low_out_t *o, const low_cst_t *f, const char *kw, const char *label, bool *hdr) {
    for (proven_size_t j = 2; j < f->nkids; j++) {
        if (!clause_here(f, j, kw)) continue;
        if (!*hdr) { low_puts(o, "\n### Contract\n\n"); *hdr = true; }
        proven_size_t e = run_end(f, j + 1), vs = j + 1;
        low_fpf(o, "- **{}** ", proven_arg_cstr(label));
        if (vs < e && f->kids[vs]->kind == LOW_CST_ATOM && is_grade(f->kids[vs]->tok.lex)) {  // (1) grade badge
            low_puts(o, "["); ev(o, f->kids[vs]->tok.lex); low_puts(o, "] "); vs++;
        }
        low_putc(o, '`'); emit_run(o, f, vs, e); low_puts(o, "`\n");
        if (strcmp(kw, "errors") == 0) return;  // errors: single line
    }
}

// 이 단위에 그 이름의 모듈이 들어와 있는가 (RFC-0147 — 오차 주석이 `math` 의 감싸개를 따라간다).
static bool doc_unit_has_module(const char *name) {
    if (!g_pr) return false;
    for (proven_size_t i = 0; i < g_pr->nforms; i++) {
        const low_cst_t *m = g_pr->forms[i];
        if (m && m->kind == LOW_CST_FORM && m->nkids >= 2 && m->kids[0]->kind == LOW_CST_ATOM && m->kids[0]->tok.kw == LOW_KW_MODULE &&
            m->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(m->kids[1]->tok.lex, proven_u8str_view_from_cstr(name)))
            return true;
    }
    return false;
}
static void render_op(low_out_t *o, const low_cst_t *f, proven_u8str_view_t src,
                      const sd_t *ds, proven_size_t nds, proven_u32 lo, proven_u32 hi) {
    proven_u8str_view_t name = f->kids[1]->tok.lex;
    bool calc = f->kids[0]->tok.kw == LOW_KW_FN;

    low_puts(o, "## "); ev(o, name); low_putc(o, '\n');
    low_fpf(o, "\n`{} op`{}\n", proven_arg_cstr(calc ? "calc" : "proc"), proven_arg_cstr(calc ? " · pure" : ""));   // (1) calc = pure

    render_prose(o, f, src, NULL);

    bool sig = false;                                                             // Signature
    for (proven_size_t j = 2; j < f->nkids; j++) {
        if (!clause_here(f, j, "input")) continue;
        if (!sig) { low_puts(o, "\n### Signature\n\n"); sig = true; }
        proven_size_t e = run_end(f, j + 1);
        low_puts(o, "- `"); if (j + 1 < e) ev(o, f->kids[j + 1]->tok.lex);
        low_puts(o, "` : `"); emit_run(o, f, j + 2, e); low_puts(o, "`\n");
    }
    for (proven_size_t j = 2; j < f->nkids; j++) {
        if (!clause_here(f, j, "output")) continue;
        if (!sig) { low_puts(o, "\n### Signature\n\n"); sig = true; }
        low_puts(o, "- **returns** `"); emit_run(o, f, j + 1, run_end(f, j + 1)); low_puts(o, "`\n");
        break;
    }

    bool con = false;                                                            // Contract
    render_contract_kind(o, f, "requires", "requires", &con);
    render_contract_kind(o, f, "ensures", "ensures", &con);
    render_contract_kind(o, f, "errors", "errors", &con);

    // ★★ `access` — **호출자의 버퍼에 무슨 짓을 하는가.** 이게 문서에 없었다.
    //   문서는 requires·ensures·effects 를 다 말하면서, "이 op 이 당신이 넘긴 슬라이스를
    //   **덮어쓴다**" 는 사실은 **한마디도 하지 않았다.** 그건 계약의 일부다 — 아니, 계약 중에서도
    //   호출자가 **가장 먼저** 알아야 하는 쪽이다. 검사기는 그것을 강제하고 있었는데(E-ACCESS-MODE)
    //   문서는 침묵했다: **하나의 뜻이 한 곳에서만 보였다**(교훈 7).
    render_contract_kind(o, f, "access", "access", &con);

    {   // RFC-0053 E5 / P2′ — **오차 가시**. 수치 오차는 숨은 비용이다: 본문이 쓰는 op 의
        // 오차 특성을 문서가 *반드시* 드러낸다. 이름만으로 구별되는 계열이라 더더욱 그렇다.
        static const struct { const char *op; const char *bound; } ERRB[] = {
            // ★ RFC-0147 — 이 둘은 빌트인 연산이 됐다. 안쪽 철자(`@…` — `call_builtin` 을 벗긴 것)와 감싸개를 부른 철자를 둘 다 본다.
            //   감싸개의 부름 `math.sum_seq` 은 이 단계에서 한정자가 벗겨진 맨 낱말이다 — 그래서 **이 단위에 모듈 `math` 가 들어와 있을 때만** 맨 낱말을 센다
            //   (그 철자는 이제 저자의 이름일 수도 있다).
            //   문서에는 저자가 적는 철자로 찍는다(아래 `+ (op[0] == '@')`).
            { "@sum_neumaier", "|result - Σxᵢ| ≤ 2ε·|Σ|xᵢ||   (Kahan-Babuška-Neumaier — **항의 개수에 무관**)" },
            { "sum_neumaier", "|result - Σxᵢ| ≤ 2ε·|Σ|xᵢ||   (Kahan-Babuška-Neumaier — **항의 개수에 무관**)" },
            { "@sum_seq",      "|result - Σxᵢ| ≤ n·ε·Σ|xᵢ|    (축차합 — 오차가 항의 개수에 **비례**한다)" },
            { "sum_seq",      "|result - Σxᵢ| ≤ n·ε·Σ|xᵢ|    (축차합 — 오차가 항의 개수에 **비례**한다)" },
            { "fma",       "단일 반올림(융합) — 명시 호출 시에만. fp-contraction 은 기본 off" },
        };
        const low_cst_t *b0 = (f->nkids && f->kids[f->nkids-1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids-1] : NULL;
        bool hdr = false;
        for (proven_size_t e = 0; e < sizeof ERRB / sizeof ERRB[0]; e++)
            if (b0 && (ERRB[e].op[0] == '@' || doc_unit_has_module("math")) && walk_mentions(b0, ERRB[e].op)) {
                if (!hdr) { low_puts(o, "\n### Numeric error\n\n"); hdr = true; }
                low_fpf(o, "- `{}`: {}\n", proven_arg_cstr(ERRB[e].op + (ERRB[e].op[0] == '@')), proven_arg_cstr(ERRB[e].bound));
            }
    }

    {   // ★★★ Effects — **정규화된 요약 하나만** 쓴다 (RFC-0057, DECISION-0009).
        //   전에는 이 파일이 **자기 추론**을 가지고 있었고, 아는 낱말이 `print` 둘뿐이었다.
        //   그래서 **검사기가 E-EFFECT 로 거절하는 op 을 문서는 "효과 없음" 이라 적었다** —
        //   **문서가 순수하다고 거짓말했다.** 경로가 갈리면 그중 하나는 반드시 썩는다.
        //   ⇒ 이제 `low_op_summary()` 를 부른다. **검사기와 같은 함수, 같은 답.**
        low_op_summary_t sum = low_op_summary(g_pr, f);
        static const unsigned BITS[] = { 1u, 2u, 4u, 8u, 16u };   // io alloc state panic unsafe
        low_puts(o, "\n### Effects\n\n- declared: `");
        {
            bool any = false;
            for (proven_size_t k = 0; k < sizeof BITS / sizeof BITS[0]; k++)
                if (sum.declared & BITS[k]) {
                    if (any) low_putc(o, ' ');
                    low_puts(o, low_effect_bit_name(BITS[k])); any = true;
                }
            if (!any) low_puts(o, "none");
        }
        low_puts(o, "`\n- inferred: `");
        {
            bool any = false;
            for (proven_size_t k = 0; k < sizeof BITS / sizeof BITS[0]; k++)
                if (sum.actual & BITS[k]) {
                    if (any) low_putc(o, ' ');
                    low_puts(o, low_effect_bit_name(BITS[k])); any = true;
                }
            if (!any) low_puts(o, "none");
        }
        low_puts(o, "`\n");
        for (proven_size_t k = 0; k < sizeof BITS / sizeof BITS[0]; k++)
            if ((sum.actual & BITS[k]) && !(sum.declared & BITS[k])) {
                low_puts(o, "- ⚠ inferred effect `");
                low_puts(o, low_effect_bit_name(BITS[k]));
                low_puts(o, "` is not in the declared set\n");
            }
        // ★ 관측적 순수성도 **같은 요약**에서 나온다 — 문서가 그것을 숨기지 않는다.
        if (sum.is_calc && sum.writes_caller)
            low_puts(o, "- ⚠ this `fn` WRITES through a `mut` parameter — that write is visible to "
                  "the caller, so it is **not pure** (RFC-0057)\n");
    }
    for (proven_size_t j = 2; j < f->nkids; j++) {                               // Examples
        if (!clause_here(f, j, "tests")) continue;
        low_puts(o, "\n### Examples\n\n- tests: `"); emit_run(o, f, j + 1, run_end(f, j + 1)); low_puts(o, "`\n");
        break;
    }

    // Checks — injected S4 verdict (effect · type · contract · region)
    bool bad = false;
    for (proven_size_t k = 0; k < nds; k++) {
        if (ds[k].line < lo || ds[k].line >= hi) continue;
        if (!bad) { low_puts(o, "\n### Checks\n\n"); bad = true; }
        low_fpf(o, "- ⚠ `{}` — {} (line {})\n", proven_arg_cstr(ds[k].code), proven_arg_cstr(ds[k].msg), PROVEN_ARG((unsigned)(ds[k].line)));
    }
    if (!bad) low_puts(o, "\n### Checks\n\n- ✓ effect · type · contract · region checks pass\n");
    low_putc(o, '\n');
}

// ── module + index ────────────────────────────────────────────────────────────
static proven_u8str_view_t module_name(const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && f->kids[0]->kind == LOW_CST_ATOM &&
            f->kids[0]->tok.kw == LOW_KW_MODULE) return f->kids[1]->tok.lex;
    }
    return proven_u8str_view_from_cstr("module");
}
static bool is_op(const low_cst_t *f) {
    return f->kind == LOW_CST_FORM && f->nkids >= 2 && f->kids[0]->kind == LOW_CST_ATOM &&
           (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC);
}
// ★ 2026-10-30 — 검사는 **번역하는 꼴**에서 돈다. 문서에 찍는 타입은 사람의 차례(개수가 먼저 — `low_order_lower` 2)로 올린 뒤인데, 그 나무에서
//   검사를 돌리면 `slice array 4 u8` 을 옛 차례로 읽어 없는 `E-TYPE-ARRAY` 를 찍었다(배열 안의 배열 입력마다). 부르는 쪽이 올리기 전에
//   `low_doc_prepare` 로 진단을 모아 두면 그것을 쓴다.
typedef struct { proven_array_t a[4]; } doc_diag_hold_t;   // 메시지 글은 이 배열들이 쥔다 — 다 찍은 뒤에 놓는다
static sd_list_t g_pre_ds; static bool g_pre_ok;
static void doc_diags(const low_parse_result_t *pr, proven_allocator_t work, sd_list_t *ds, doc_diag_hold_t *h) {
    low_check_result_t     cr = low_check(work, pr);
    low_typecheck_result_t tr = low_typecheck(work, pr);
    low_contract_result_t  kr = low_contract(work, pr);
    low_region_result_t    rr = low_region(work, pr);
    sd_collect(&cr.diags, ds); sd_collect(&tr.diags, ds);
    sd_collect(&kr.diags, ds); sd_collect(&rr.diags, ds);
    h->a[0] = cr.diags; h->a[1] = tr.diags; h->a[2] = kr.diags; h->a[3] = rr.diags;
}
static doc_diag_hold_t g_pre_hold;
void low_doc_prepare(const low_parse_result_t *pr, proven_allocator_t work) {
    g_pre_ds.n = 0; doc_diags(pr, work, &g_pre_ds, &g_pre_hold); g_pre_ok = true;
}
void low_doc_release(void) {
    if (!g_pre_ok) return;
    for (int q = 0; q < 4; q++) proven_array_destroy(&g_pre_hold.a[q]);
    g_pre_ok = false; low_free(g_pre_ds.v); g_pre_ds = (sd_list_t){ 0 };
}
static int render_module(low_out_t *o, const low_parse_result_t *pr, proven_u8str_view_t src, proven_allocator_t work) {
    build_opeff(pr);  // op → declared effects, for inference
    // run the S4 passes once; attribute each diagnostic to its op by line range
    sd_list_t mine = { 0 }; const sd_list_t *ds = &mine;
    doc_diag_hold_t hold; bool own = !g_pre_ok;
    if (g_pre_ok) ds = &g_pre_ds;
    else doc_diags(pr, work, &mine, &hold);

    low_puts(o, "# "); ev(o, module_name(pr)); low_puts(o, "\n\n");
    int n = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        if (!is_op(pr->forms[i])) continue;
        proven_u32 lo = form_first_line(pr->forms[i]);
        proven_u32 hi = (i + 1 < pr->nforms) ? form_first_line(pr->forms[i + 1]) : 0xFFFFFFFFu;
        render_op(o, pr->forms[i], src, ds->v, ds->n, lo, hi);
        n++;
    }
    if (own) for (int q = 0; q < 4; q++) proven_array_destroy(&hold.a[q]);
    low_free(mine.v);
    return n;
}
// llms.txt — curated root index (RFC-0014 §6.6): links + one-line summaries
static void render_llms(low_out_t *o, const low_parse_result_t *pr, proven_u8str_view_t src) {
    proven_u8str_view_t mod = module_name(pr);
    low_puts(o, "# "); ev(o, mod); low_puts(o, "\n\n> Lowent module API index (generated by lowdoc).\n\n## Ops\n\n");
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!is_op(f)) continue;
        proven_u8str_view_t name = f->kids[1]->tok.lex, sum = { 0 };
        // reuse the summary extraction (render to a throwaway sink)
        low_out_t *dev = low_out_null();   // 버리는 통로(전엔 /dev/null 을 열었다)
        if (dev) { render_prose(dev, f, src, &sum); (void)low_out_close(dev); }
        low_puts(o, "- ["); ev(o, name); low_puts(o, "]("); ev(o, mod); low_puts(o, ".md#"); ev(o, name); low_puts(o, ")");
        if (sum.size) { low_puts(o, " — "); ev(o, sum); }
        low_putc(o, '\n');
    }
}

// ── .lowctx card (terse; RFC-0014 §6.2.2) — details body is externalised by hash ──
static void card_clause_line(low_out_t *o, const low_cst_t *f, const char *kw) {
    for (proven_size_t j = 2; j < f->nkids; j++)
        if (clause_here(f, j, kw)) { low_fpf(o, "{} ", proven_arg_cstr(kw)); emit_run(o, f, j + 1, run_end(f, j + 1)); low_putc(o, '\n'); }
}
static void render_card(low_out_t *o, const low_parse_result_t *pr, proven_u8str_view_t src) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!is_op(f)) continue;
        low_puts(o, "op "); ev(o, f->kids[1]->tok.lex); low_putc(o, '\n');
        low_fpf(o, "kind {}\n", proven_arg_cstr(f->kids[0]->tok.kw == LOW_KW_FN ? "calc" : "proc"));
        proven_u8str_view_t sum = { 0 }; low_out_t *dev = low_out_null();
        if (dev) { render_prose(dev, f, src, &sum); (void)low_out_close(dev); }
        if (sum.size) { low_puts(o, "summary "); ev(o, sum); low_putc(o, '\n'); }
        unsigned bh; if (body_present(f, src, &bh)) low_fpf(o, "details h:{:08x}\n", PROVEN_ARG((unsigned)(bh)));  // externalised
        card_clause_line(o, f, "input");   card_clause_line(o, f, "output");
        card_clause_line(o, f, "effects"); card_clause_line(o, f, "requires");
        card_clause_line(o, f, "ensures"); card_clause_line(o, f, "errors");
        card_clause_line(o, f, "tests");
        low_putc(o, '\n');
    }
}

int low_doc(const low_parse_result_t *pr, proven_u8str_view_t src, proven_allocator_t work) {
    g_pr = pr;
    return render_module(low_stdout(), pr, src, work);
}
int low_doc_write(const low_parse_result_t *pr, proven_u8str_view_t src, proven_allocator_t work, const char *dir) {
    g_pr = pr;
    (void)mkdir(dir, 0755);   // ignore EEXIST
    proven_u8str_view_t mod = module_name(pr);
    char path[1024];
    low_bfmt(path, sizeof path, "{}/{}.md", proven_arg_cstr(dir), low_sv((const char *)mod.ptr, (int)mod.size));
    // ★ 쓴 파일을 닫을 때 쓰기가 닿았는지 본다(W-20261113-0024) — 하나라도 안 닿았으면 -1(전엔 fclose 의 답을 버렸다)
    bool lost = false;
    low_out_t *md = low_out_open(path, "w"); if (!md) return -1;
    int n = render_module(md, pr, src, work); if (low_out_close(md) != 0) lost = true;

    // (1) terse card + externalised details bodies (content-hash keyed)
    low_bfmt(path, sizeof path, "{}/{}.lowctx", proven_arg_cstr(dir), low_sv((const char *)mod.ptr, (int)mod.size));
    low_out_t *card = low_out_open(path, "w"); if (card) { render_card(card, pr, src); if (low_out_close(card) != 0) lost = true; }
    low_bfmt(path, sizeof path, "{}/details", proven_arg_cstr(dir)); (void)mkdir(path, 0755);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; unsigned bh;
        if (!is_op(f) || !body_present(f, src, &bh)) continue;
        low_bfmt(path, sizeof path, "{}/details/h-{:08x}.md", proven_arg_cstr(dir), PROVEN_ARG((unsigned)(bh)));
        low_out_t *b = low_out_open(path, "w"); if (b) { emit_body(b, f, src); if (low_out_close(b) != 0) lost = true; }
    }

    low_bfmt(path, sizeof path, "{}/llms.txt", proven_arg_cstr(dir));            // (curated index)
    low_out_t *idx = low_out_open(path, "w"); if (!idx) return -1;
    render_llms(idx, pr, src); if (low_out_close(idx) != 0) lost = true;

    low_bfmt(path, sizeof path, "{}/llms-full.txt", proven_arg_cstr(dir));       // (3) full-body bundle
    low_out_t *full = low_out_open(path, "w"); if (full) { render_module(full, pr, src, work); if (low_out_close(full) != 0) lost = true; }
    return lost ? -1 : n;
}
