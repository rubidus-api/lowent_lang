/* low_cbe_split.c — 생성된 C 하나를 **모듈마다 따로 지을 조각**으로 가른다 (`lowentc build --dev` · RFC-0194 §4 D · 2026-12-29).
 *
 *   통째로 지으면 한 줄을 고쳐도 C 전부를 다시 번역한다. 조각은 저마다 그 모듈의 op 과 거기서 닿는 것만 담는다 — 다른 모듈을 고쳐도 글이 안 바뀌고,
 *   글이 같으면 지난 목적 파일을 그대로 쓴다. 대신 모듈을 넘는 펼치기(inline)가 없어 느리게 돈다: 개발할 때만 쓴다.
 *
 *   맨 바깥 항목(low_cbe_prune.c 가 가른 것)마다 셋 가운데 하나다.
 *     겹침  타입 · 매크로 · 크기를 안 적은 상수 표 · 실행 지원 함수 — 닿는 조각마다 `static` 그대로 한 벌씩.
 *     집    op · 바뀌는 바깥 변수 · 안에 바뀌는 `static` 을 품은 함수 — 한 조각에만 몸이 있고 나머지에는 선언(원형 · `extern`)만 있다.
 *           op 의 집은 그 모듈의 조각이고 나머지의 집은 밑 조각이다.
 *     바뀌는 변수가 두 벌이 되면 조용히 틀린 프로그램이 된다. 상수도 주소로 알아보는 것이 있다(`LW_UNINIT` 은 어느 칸의 주소다 — 두 벌이면
 *     «아직 안 정한 조각» 을 못 알아본다). 그래서 변수는 상수까지 모두 집에 두고, 크기를 안 적은 상수 표만 겹친다.
 *   모르는 모양이면 false — 부르는 쪽이 통째로 한 조각을 낸다. 잘못 가른 조각은 C 컴파일러나 링커가 멈추고, 그러면 `build --dev` 가 통째로 짓는다.
 */
#include "low_cbe_priv.h"
#include "low_cbe_prune.h"
#include "low_mem.h"
#include <string.h>

enum { SK_DUP, SK_FN, SK_PROTO, SK_VAR };   // 겹침 · 집이 있는 함수 · 그 함수의 원형 · 집이 있는 변수
typedef struct {
    proven_u8 k;
    proven_i32 home;            // 집 조각(0 = 밑). 겹침은 -1
    proven_size_t sig;          // 함수: 몸 `{` 의 자리
    proven_u32 r0, r1;          // 선언만 낼 때 쓰는 이름
} sp_item_t;

static bool sp_word(const char *b, proven_size_t s, proven_size_t e, const char *w) { return e - s == strlen(w) && memcmp(b + s, w, e - s) == 0; }

// 함수 몸 안에 바뀌는 `static` 이 있는가 — `static const` 는 괜찮다.
static bool sp_local_static(const pr_t *t, proven_size_t i, proven_size_t e) {
    while (i < e) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { i = j; continue; }
        if (!pr_id0(t->b[i])) { i++; continue; }
        proven_size_t k = i; while (k < e && pr_id(t->b[k])) k++;
        if (sp_word(t->b, i, k, "static")) return true;
        i = k;
    }
    return false;
}
// [s, e) 를 내되 맨 바깥의 `static` · `inline` 을 뺀다. noinit 이면 처음 값도 뺀다(`= …` 부터 그 깊이의 `,` · `;` 앞까지).
static void sp_put(const pr_t *t, low_out_t *out, proven_size_t s, proven_size_t e, bool noinit) {
    int d = 0; bool cut = false;
    for (proven_size_t i = s; i < e;) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { if (!cut) low_write(out, t->b + i, j - i); i = j; continue; }
        const char c = t->b[i];
        if (pr_id0(c)) {
            proven_size_t k = i; while (k < e && pr_id(t->b[k])) k++;
            const bool drop = !d && (sp_word(t->b, i, k, "static") || sp_word(t->b, i, k, "inline"));
            if (!cut && !drop) low_write(out, t->b + i, k - i);
            i = k; continue;
        }
        if (noinit && !d && c == '=') cut = true;
        if (cut && !d && (c == ',' || c == ';')) cut = false;
        if (c == '(' || c == '[' || c == '{') d++; else if (c == ')' || c == ']' || c == '}') d--;
        if (!cut) low_putc(out, c);
        i++;
    }
}
// 이 코드 항목이 무엇인가.
static bool sp_class(pr_t *t, const pr_item_t *it, bool prog, sp_item_t *o) {
    const char *b = t->b; int d = 0; proven_size_t brace = 0, eq = 0; char prev = 0;
    bool stat = false, cons = false, star = false, type = false, tdef = false, par = false, fptr = false, decl = false, extn = false, loose = false, attr = false, open = false;
    *o = (sp_item_t){ .k = SK_DUP, .home = -1 };
    for (proven_size_t i = it->s; i < it->e;) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { i = j; continue; }
        const char c = b[i];
        if (c == '#') return false;                       // 항목 안의 지시 줄은 다루지 않는다 — 아래에서 겹침으로 친다
        if (pr_id0(c)) {
            proven_size_t k = i; while (k < it->e && pr_id(b[k])) k++;
            attr = sp_word(b, i, k, "__attribute__") || sp_word(b, i, k, "_Alignas") || sp_word(b, i, k, "__declspec");
            if (!d && !eq && !attr) {
                if (sp_word(b, i, k, "static")) stat = true;
                else if (sp_word(b, i, k, "const")) cons = true;
                else if (sp_word(b, i, k, "typedef")) tdef = true;
                else if (sp_word(b, i, k, "extern")) extn = true;
                else if (sp_word(b, i, k, "struct") || sp_word(b, i, k, "union") || sp_word(b, i, k, "enum")) type = true;
                else { const proven_u32 q = pr_intern(t, b + i, k - i); if (t->nm[q].is_static && !stat) loose = true; decl = true; }   // `static` 을 품은 매크로(LW_FLAT)
            }
            prev = 'a'; i = k; continue;
        }
        if (!d && !eq) {
            if (c == '*') star = true;
            if (c == '(') { proven_size_t z = i + 1; while (z < it->e && b[z] == ' ') z++; if (z < it->e && b[z] == '*') fptr = true; else if (prev == 'a' && !attr) par = true; }
            if (c == '{') { if (prev == ')' && par) { brace = i; break; } decl = false; }
            if (c == '=') eq = i;
            if (c == ']' && prev == '[') open = true;
        }
        if (c == '(' || c == '[' || c == '{') d++; else if (c == ')' || c == ']' || c == '}') d--;
        if (c != ' ' && c != '\n' && c != '\t') prev = c;
        i++;
    }
    if (tdef || extn) return true;
    if (brace) {                                          // 함수
        o->sig = brace;
        if (loose) return !sp_local_static(t, brace, it->e) || !prog;   // 꼭 펼치라는 op — 닿는 조각마다 한 벌
        if (prog || !stat || sp_local_static(t, brace, it->e)) { o->k = SK_FN; o->home = 0; }
        return true;
    }
    if (par && !fptr && !eq) { o->k = SK_PROTO; return true; }   // 집은 그 함수의 것(아래에서 맞춘다)
    if (type && !decl) return true;                       // `struct x { … };`
    if (cons && !star && !fptr && open) return true;      // 크기를 안 적은 상수 표(`x[] = …`) — 선언만으로는 `sizeof` 를 못 잰다. 주소로 알아보는 것이 아니다
    if (loose) return false;
    o->k = SK_VAR; o->home = 0;
    return true;
}

bool cbe_split_write(const low_ir_t *ir, const char *b, proven_size_t n, proven_size_t prog, low_out_t *out) {
    pr_t t = { .b = b, .n = n };
    sp_item_t *sp = NULL; proven_u32 *first = NULL, *lnk = NULL, *lit = NULL, *todo = NULL; proven_i32 *homeof = NULL; proven_u8 *live = NULL; bool *seen = NULL;
    proven_u8str_view_t *mods = NULL; proven_size_t nm0 = 1; bool ok = false;
    low_out_t *syms = low_out_mem();
    if (!syms || !pr_split(&t, n)) goto done;
    // op 의 이름 → 모듈
    mods = (proven_u8str_view_t *)low_alloc((ir->ndefs + 1) * sizeof *mods);
    proven_size_t *at = (proven_size_t *)low_alloc((ir->ndefs + 1) * 2 * sizeof *at); proven_i32 *dm = (proven_i32 *)low_alloc((ir->ndefs + 1) * sizeof *dm);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = ir->defs[i].canon_of ? (const low_ir_def_t *)ir->defs[i].canon_of : &ir->defs[i];
        proven_size_t m = 1; while (m < nm0 && !proven_u8str_view_eq(mods[m], d->owner_mod)) m++;
        if (m == nm0) mods[nm0++] = d->owner_mod;
        dm[i] = (proven_i32)m;
        at[2 * i] = low_out_count(syms); low_puts(syms, "lw_s_"); put_sym(syms, d); low_putc(syms, ' ');
        at[2 * i + 1] = low_out_count(syms); low_puts(syms, "lw_op_"); put_sym(syms, d); low_putc(syms, ' ');
    }
    const proven_u8str_view_t sv = low_out_mem_view(syms);
    // 갈래 정하기. 선언만 낼 때 쓰는 이름도 따로 센다.
    sp = (sp_item_t *)low_alloc((t.nit + 1) * sizeof *sp);
    for (proven_size_t k = 0; k < t.nit; k++) {
        const pr_item_t it = t.it[k];
        sp[k] = (sp_item_t){ .k = SK_DUP, .home = -1 };
        if ((it.kind == PI_CODE || it.kind == PI_EXTERN) && it.d1 > it.d0 && !(it.kind == PI_EXTERN && t.nm[t.defs[it.d0]].n == 14 && memcmp(t.nm[t.defs[it.d0]].p, "_Static_assert", 14) == 0)) {
            if (!sp_class(&t, &it, it.s >= prog, &sp[k])) {
                // 지시 줄을 품은 항목: 바뀌는 `static` 이 없고 이름이 붙은 실행 지원 함수면 겹쳐도 된다. 프로그램 쪽이면 못 가른다.
                if (it.s >= prog || sp_local_static(&t, it.s, it.s) || it.kind == PI_EXTERN) goto done;
                proven_size_t z = it.s; bool one = false; int d = 0;
                for (; z < it.e; z++) { const proven_size_t j = pr_skip(&t, z); if (j != z) { z = j - 1; continue; } if (b[z] == '{') { d++; if (d == 1 && sp_local_static(&t, z + 1, it.e)) one = true; break; } }
                if (one || z == it.e) goto done;
                sp[k] = (sp_item_t){ .k = SK_DUP, .home = -1 };
            }
        }
    }
    homeof = (proven_i32 *)low_alloc((t.nnm + 4 * ir->ndefs + 8) * sizeof *homeof);
    for (proven_size_t q = 0; q < t.nnm + 4 * ir->ndefs + 8; q++) homeof[q] = -1;
    for (proven_size_t k = 0; k < t.nit; k++) if (sp[k].k == SK_FN || sp[k].k == SK_VAR) for (proven_u32 q = t.it[k].d0; q < t.it[k].d1; q++) homeof[t.defs[q]] = 0;
    for (proven_size_t i = 0; i < 2 * ir->ndefs; i++) {
        const char *p = (const char *)sv.ptr + at[i]; proven_size_t m = 0; while (p[m] != ' ') m++;
        const proven_u32 q = pr_intern(&t, p, m);
        if (homeof[q] == 0) homeof[q] = dm[i / 2];
    }
    for (proven_size_t k = 0; k < t.nit; k++) {
        if (sp[k].k == SK_DUP) continue;
        proven_i32 h = -1; for (proven_u32 q = t.it[k].d0; q < t.it[k].d1; q++) if (homeof[t.defs[q]] >= 0) h = homeof[t.defs[q]];
        if (sp[k].k == SK_PROTO && h < 0) { sp[k].k = SK_DUP; continue; }   // 겹치는 함수의 원형
        sp[k].home = h; sp[k].r0 = (proven_u32)t.nrefs;
        if (sp[k].k == SK_FN) pr_refs_in(&t, t.it[k].s, sp[k].sig);
        else if (sp[k].k == SK_PROTO) pr_refs_in(&t, t.it[k].s, t.it[k].e);
        else {   // 변수: 처음 값을 뺀 글의 이름
            int d = 0; bool cut = false; proven_size_t from = t.it[k].s;
            for (proven_size_t i = t.it[k].s; i < t.it[k].e;) {
                const proven_size_t j = pr_skip(&t, i); if (j != i) { i = j; continue; }
                if (!d && b[i] == '=' && !cut) { pr_refs_in(&t, from, i); cut = true; }
                if (!d && (b[i] == ',' || b[i] == ';') && cut) { cut = false; from = i; }
                if (b[i] == '(' || b[i] == '[' || b[i] == '{') d++; else if (b[i] == ')' || b[i] == ']' || b[i] == '}') d--;
                i++;
            }
            if (!cut) pr_refs_in(&t, from, t.it[k].e);
        }
        sp[k].r1 = (proven_u32)t.nrefs;
    }
    // 이름 → 그것을 정의하는 항목들
    first = (proven_u32 *)low_alloc((t.nnm + 1) * sizeof *first); memset(first, 0, (t.nnm + 1) * sizeof *first);
    lnk = (proven_u32 *)low_alloc((t.ndefs + 2) * sizeof *lnk); lit = (proven_u32 *)low_alloc((t.ndefs + 2) * sizeof *lit);
    { proven_u32 z = 1; for (proven_size_t k = 0; k < t.nit; k++) for (proven_u32 q = t.it[k].d0; q < t.it[k].d1; q++, z++) { lit[z] = (proven_u32)k; lnk[z] = first[t.defs[q]]; first[t.defs[q]] = z; } }
    live = (proven_u8 *)low_alloc(t.nit + 1); seen = (bool *)low_alloc(t.nnm + 1); todo = (proven_u32 *)low_alloc((t.nnm + 1) * sizeof *todo);
    for (proven_size_t m = 0; m < nm0; m++) {
        bool any = m == 0;
        for (proven_size_t k = 0; k < t.nit && !any; k++) any = sp[k].k == SK_FN && sp[k].home == (proven_i32)m;
        if (!any) continue;
        memset(live, 0, t.nit + 1); memset(seen, 0, t.nnm + 1);
        proven_size_t nt = 0;
        #define SP_LIVE(i_) do { for (proven_i32 z_ = (proven_i32)(i_); z_ >= 0 && !live[z_]; z_ = t.it[z_].up) { \
                const bool full_ = sp[z_].k == SK_DUP || (sp[z_].k != SK_PROTO && sp[z_].home == (proven_i32)m); live[z_] = full_ ? 2 : 1; \
                for (proven_u32 r_ = full_ ? t.it[z_].r0 : sp[z_].r0; r_ < (full_ ? t.it[z_].r1 : sp[z_].r1); r_++) if (!seen[t.refs[r_]]) { seen[t.refs[r_]] = true; todo[nt++] = t.refs[r_]; } } } while (0)
        for (proven_size_t k = 0; k < t.nit; k++) {
            const bool code = t.it[k].kind == PI_CODE || t.it[k].kind == PI_EXTERN;
            if (code ? (sp[k].k != SK_DUP && sp[k].k != SK_PROTO && sp[k].home == (proven_i32)m) || (m == 0 && sp[k].k == SK_DUP && t.it[k].kind == PI_EXTERN) : t.it[k].kind == PI_KEEP) SP_LIVE(k);
        }
        for (bool more = true; more;) {
            while (nt) for (proven_u32 l = first[todo[--nt]]; l; l = lnk[l]) SP_LIVE(lit[l]);
            more = false;
            for (proven_size_t k = 0; k < t.nit; k++) if (t.it[k].head >= 0 && live[t.it[k].head] && !live[k]) { SP_LIVE(k); more = true; }
        }
        #undef SP_LIVE
        low_puts(out, LOW_CBE_PART " ");
        if (m == 0) low_puts(out, "base"); else if (mods[m].size) low_write(out, mods[m].ptr, mods[m].size); else low_puts(out, "main");
        low_puts(out, "*/\n");
        for (proven_size_t k = 0; k < t.nit; k++) {
            const pr_item_t *it = &t.it[k];
            if (!live[k] || it->e == it->s) continue;
            if (it->kind == PI_KEEP) {   // 맨 바깥의 `#line` 은 줄 번호가 뒤섞이니 뺀다(op 의 몸 안에는 제 것이 있다)
                proven_size_t i = it->s; while (i < it->e && b[i] != '#') i++;
                if (i + 5 < it->e && memcmp(b + i, "#line", 5) == 0) continue;
            }
            if (sp[k].k == SK_DUP) low_write(out, b + it->s, it->e - it->s);
            else if (sp[k].k == SK_PROTO) sp_put(&t, out, it->s, it->e, false);
            else if (live[k] == 2) sp_put(&t, out, it->s, it->e, false);
            else if (sp[k].k == SK_FN) { sp_put(&t, out, it->s, sp[k].sig, false); low_puts(out, ";"); }
            else { low_puts(out, "extern "); sp_put(&t, out, it->s, it->e, true); }
            low_putc(out, '\n');
        }
    }
    ok = true;
done:
    if (syms) (void)low_out_close(syms);
    if (mods) { low_free(at); low_free(dm); }
    low_free(mods); low_free(sp); low_free(homeof); low_free(first); low_free(lnk); low_free(lit); low_free(live); low_free(seen); low_free(todo);
    low_free(t.it); low_free(t.nm); low_free(t.hash); low_free(t.defs); low_free(t.refs);
    return ok;
}
