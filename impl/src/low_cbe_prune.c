/* low_cbe_prune.c — 생성된 C 에서 **쓰지 않는 앞머리**를 걷어 낸다 (RFC-0194 §4 B · 2026-12-28).
 *
 *   앞머리(실행 지원 함수 · 표 · 매크로)는 4 천 줄이 넘고 어느 프로그램에나 통째로 들어갔다. 한 줄짜리 op 하나도 C 3,600 줄이 되었고,
 *   앞머리를 한 줄 고치면 C 가 나오는 모든 시험의 글이 달라졌다.
 *
 *   하는 일: 나온 글을 맨 바깥 항목(함수 · 변수 · 타입 · `#define` · `#if` 묶음)으로 가르고, 프로그램 쪽에서 **이름으로 닿는 것만** 남긴다.
 *   C 를 이해할 필요가 없다 — 이름을 넉넉히 세면 남기는 쪽으로만 틀린다. 이름을 빠뜨리면 C 컴파일러가 «선언이 없다» 로 멈춘다:
 *   조용히 다른 프로그램이 되는 길은 하나뿐이고(`#if defined(X)` 의 X 를 지우는 것), 그래서 살아남은 `#if` 의 이름은 모두 쓴 것으로 친다.
 *   글이 예상한 모양이 아니면(괄호가 안 맞는다) 걷어 내지 않고 그대로 낸다.
 */
#include "low_cbe_priv.h"
#include "low_mem.h"
#include <string.h>

enum { PI_CODE, PI_DEFINE, PI_KEEP, PI_COND, PI_ELSE, PI_ENDIF, PI_EXTERN };
typedef struct {
    proven_size_t s, e;         // 글의 구간
    proven_u32 d0, d1;          // 정의하는 이름 [d0, d1) — defs[]
    proven_u32 r0, r1;          // 쓰는 이름 [r0, r1) — refs[]
    proven_i32 up;              // 감싸는 `#if` 항목(-1 = 없음)
    proven_i32 head;            // `#else` · `#endif` 가 닫는 `#if`
    proven_u8 kind;
    bool live;
} pr_item_t;
typedef struct { const char *p; proven_u32 n, first; bool is_static; } pr_name_t;   // first = 이 이름을 정의하는 항목의 사슬(link[] · 0 = 끝)
typedef struct { proven_u32 item, next; } pr_link_t;
typedef struct {
    const char *b; proven_size_t n;
    pr_item_t *it; proven_size_t nit, cit;
    pr_name_t *nm; proven_size_t nnm, cnm;
    proven_u32 *hash; proven_size_t nhash;
    proven_u32 *defs; proven_size_t ndefs, cdefs;
    proven_u32 *refs; proven_size_t nrefs, crefs;
} pr_t;

static bool pr_id0(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool pr_id(char c) { return pr_id0(c) || (c >= '0' && c <= '9'); }
static bool pr_eq(const char *p, proven_size_t n, const char *w) { return strlen(w) == n && memcmp(p, w, n) == 0; }

static proven_u32 pr_intern(pr_t *t, const char *p, proven_size_t n) {
    proven_u64 h = 1469598103934665603ull;
    for (proven_size_t i = 0; i < n; i++) h = (h ^ (unsigned char)p[i]) * 1099511628211ull;
    if (t->nnm * 2 >= t->nhash) {
        const proven_size_t nh = t->nhash ? t->nhash * 2 : 4096;
        proven_u32 *q = (proven_u32 *)low_alloc(nh * sizeof *q);
        memset(q, 0, nh * sizeof *q);
        for (proven_size_t k = 1; k < t->nnm; k++) {
            proven_u64 g = 1469598103934665603ull;
            for (proven_size_t i = 0; i < t->nm[k].n; i++) g = (g ^ (unsigned char)t->nm[k].p[i]) * 1099511628211ull;
            proven_size_t z = (proven_size_t)(g & (nh - 1));
            while (q[z]) z = (z + 1) & (nh - 1);
            q[z] = (proven_u32)k;
        }
        low_free(t->hash); t->hash = q; t->nhash = nh;
    }
    proven_size_t z = (proven_size_t)(h & (t->nhash - 1));
    while (t->hash[z]) {
        const pr_name_t *m = &t->nm[t->hash[z]];
        if (m->n == n && memcmp(m->p, p, n) == 0) return t->hash[z];
        z = (z + 1) & (t->nhash - 1);
    }
    if (!t->nnm) t->nnm = 1;   // 0 은 «없음»
    LOW_FIT(t->nm, t->cnm, t->nnm + 1);
    t->nm[t->nnm] = (pr_name_t){ .p = p, .n = (proven_u32)n };
    t->hash[z] = (proven_u32)t->nnm;
    return (proven_u32)t->nnm++;
}
static void pr_ref(pr_t *t, const char *p, proven_size_t n) { const proven_u32 k = pr_intern(t, p, n); LOW_FIT(t->refs, t->crefs, t->nrefs + 1); t->refs[t->nrefs++] = k; }
static void pr_def(pr_t *t, const char *p, proven_size_t n) { const proven_u32 k = pr_intern(t, p, n); LOW_FIT(t->defs, t->cdefs, t->ndefs + 1); t->defs[t->ndefs++] = k; }

// 주석 · 문자열 · 문자 리터럴이면 그 끝으로 건너뛴다(아니면 i 그대로).
static proven_size_t pr_skip(const pr_t *t, proven_size_t i) {
    const char *b = t->b; const proven_size_t n = t->n;
    if (b[i] == '/' && i + 1 < n && b[i + 1] == '*') { i += 2; while (i + 1 < n && !(b[i] == '*' && b[i + 1] == '/')) i++; return i + 2 < n ? i + 2 : n; }
    if (b[i] == '/' && i + 1 < n && b[i + 1] == '/') { while (i < n && b[i] != '\n') i++; return i; }
    if (b[i] == '"' || b[i] == '\'') { const char q = b[i++]; while (i < n && b[i] != q) i += b[i] == '\\' ? 2 : 1; return i < n ? i + 1 : n; }
    return i;
}
// 지시 줄 하나(이어 쓴 줄 포함)의 끝 — 개행 다음.
static proven_size_t pr_line_end(const pr_t *t, proven_size_t i) {
    while (i < t->n) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { i = j; continue; }
        if (t->b[i] == '\\' && i + 1 < t->n && t->b[i + 1] == '\n') { i += 2; continue; }
        if (t->b[i] == '\n') return i + 1;
        i++;
    }
    return t->n;
}
static void pr_refs_in(pr_t *t, proven_size_t s, proven_size_t e) {
    for (proven_size_t i = s; i < e;) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { i = j; continue; }
        if (pr_id0(t->b[i])) { proven_size_t k = i; while (k < e && pr_id(t->b[k])) k++; pr_ref(t, t->b + i, k - i); i = k; }
        else if (t->b[i] >= '0' && t->b[i] <= '9') { while (i < e && (pr_id(t->b[i]) || t->b[i] == '.')) i++; }
        else i++;
    }
}
static pr_item_t *pr_push(pr_t *t, proven_u8 kind, proven_size_t s, proven_size_t e, proven_i32 up) {
    LOW_FIT(t->it, t->cit, t->nit + 1);
    t->it[t->nit] = (pr_item_t){ .s = s, .e = e, .kind = kind, .up = up, .head = -1, .d0 = (proven_u32)t->ndefs, .r0 = (proven_u32)t->nrefs };
    return &t->it[t->nit++];
}

// 코드 항목 하나를 읽는다: 맨 바깥의 `;` 이나 함수 몸통의 `}` 까지. 정의하는 이름도 고른다. 0 = 못 읽었다.
static proven_size_t pr_code(pr_t *t, proven_size_t s, bool *extn) {
    const char *b = t->b; const proven_size_t n = t->n;
    int br = 0, pa = 0, sq = 0; int stk[16][3]; int nst = 0;
    proven_size_t last = 0, lastn = 0, fn = 0, fnn = 0;   // 마지막 이름 · 첫 `(` 앞의 이름
    char prev = 0; bool body = false, init = false, tdef = false, isenum = false, attr = false, stat = false, tag = false; int words = 0;
    for (proven_size_t i = s; i < n;) {
        const proven_size_t j = pr_skip(t, i);
        if (j != i) { if (b[i] == '"') prev = '"'; i = j; continue; }
        const char c = b[i];
        if (c == '#') {   // 항목 안의 지시 줄 — 갈래마다 괄호 깊이를 `#if` 의 것으로 되돌린다
            const proven_size_t e = pr_line_end(t, i); proven_size_t w = i + 1; while (w < e && (b[w] == ' ' || b[w] == '\t')) w++;
            proven_size_t x = w; while (x < e && pr_id(b[x])) x++;
            if (x - w >= 2 && b[w] == 'i' && b[w + 1] == 'f') { if (nst >= 16) return 0; stk[nst][0] = br; stk[nst][1] = pa; stk[nst][2] = sq; nst++; }
            else if (x - w >= 4 && b[w] == 'e' && b[w + 1] == 'l') { if (!nst) return 0; br = stk[nst - 1][0]; pa = stk[nst - 1][1]; sq = stk[nst - 1][2]; }
            else if (pr_eq(b + w, x - w, "endif")) { if (!nst) return 0; nst--; }
            pr_refs_in(t, w, e);
            i = e; continue;
        }
        if (pr_id0(c)) {
            proven_size_t k = i; while (k < n && pr_id(b[k])) k++;
            const char *p = b + i; const proven_size_t m = k - i;
            pr_ref(t, p, m);
            if (!br && !pa && !sq) {
                if (pr_eq(p, m, "typedef")) tdef = true;
                else if (pr_eq(p, m, "enum")) { isenum = true; tag = true; }
                else if (pr_eq(p, m, "struct") || pr_eq(p, m, "union")) tag = true;
                else if (pr_eq(p, m, "static")) stat = true;
                else if (pr_eq(p, m, "__attribute__") || pr_eq(p, m, "_Alignas") || pr_eq(p, m, "alignas") || pr_eq(p, m, "__declspec")) attr = true;
                else {
                    words++;
                    if (words == 1 || !stat) { const proven_u32 q = pr_intern(t, p, m); if (t->nm[q].is_static) stat = true; }   // `static` 을 품은 매크로(LW_HOT)
                    if (tag) { proven_size_t z = k; while (z < n && (b[z] == ' ' || b[z] == '\n')) z++; if (z < n && (b[z] == '{' || b[z] == ';')) pr_def(t, p, m); tag = false; }
                    if (!init) { last = i; lastn = m; }
                }
            } else if (isenum && br == 1 && !pa && (prev == '{' || prev == ',')) pr_def(t, p, m);
            else if (pa && !br && !fnn && prev == '*') { fn = i; fnn = m; }   // `R (*name)(…)`
            prev = 'a'; i = k; continue;
        }
        if (c >= '0' && c <= '9') { while (i < n && (pr_id(b[i]) || b[i] == '.')) i++; prev = '0'; continue; }
        if (c == '(') {
            if (!br && !pa && !sq && !init) {
                proven_size_t z = i + 1; while (z < n && b[z] == ' ') z++;
                if (!attr && !fnn && lastn && prev == 'a' && !(z < n && b[z] == '*')) { fn = last; fnn = lastn; }   // `R (*name)(…)` 의 이름은 안쪽에 있다
            }
            pa++;
        }
        else if (c == ')') { if (--pa < 0) return 0; if (!pa) attr = false; }
        else if (c == '[') { if (!br && !pa && !sq && !init && lastn) pr_def(t, b + last, lastn); sq++; }
        else if (c == ']') { if (--sq < 0) return 0; }
        else if (c == '{') { if (!br && !pa && !init && prev == ')') body = true; br++; }
        else if (c == '}') { if (--br < 0) return 0; if (!br && body && !nst) { i++; if (fnn) pr_def(t, b + fn, fnn); while (i < n && (b[i] == ' ' || b[i] == '\t')) i++; if (i < n && b[i] == '\n') i++; *extn = !stat; return i; } }
        else if (c == '=' && !br && !pa && !sq) { if (lastn) pr_def(t, b + last, lastn); init = true; }
        else if (c == ',' && !br && !pa && !sq) { if (!init && lastn) pr_def(t, b + last, lastn); init = false; }
        else if (c == ';' && !br && !pa && !sq && !nst) {
            if (fnn) pr_def(t, b + fn, fnn);
            else if (!init && lastn) pr_def(t, b + last, lastn);
            i++; { proven_size_t z = i; while (z < n && (b[z] == ' ' || b[z] == '\t')) z++; if (z < n && b[z] == '\n') i = z + 1; }
            *extn = false; (void)tdef;
            return i;
        }
        if (c != ' ' && c != '\n' && c != '\t' && c != '\r') prev = c;
        i++;
    }
    return 0;
}

static bool pr_split(pr_t *t, proven_size_t prog) {
    const char *b = t->b; const proven_size_t n = prog;
    proven_i32 up = -1; proven_i32 st[32]; int nst = 0;
    proven_size_t s = 0, i = 0;   // s = 이 항목의 시작(앞의 주석 · 빈 줄을 품는다)
    while (i < n) {
        if (b[i] == ' ' || b[i] == '\n' || b[i] == '\t' || b[i] == '\r' || b[i] == ';') { i++; continue; }
        const proven_size_t j = pr_skip(t, i);
        if (j != i && b[i] == '/') { i = j; continue; }
        if (b[i] == '#') {
            const proven_size_t e = pr_line_end(t, i); proven_size_t w = i + 1; while (w < e && (b[w] == ' ' || b[w] == '\t')) w++;
            proven_size_t x = w; while (x < e && pr_id(b[x])) x++;
            const char *p = b + w; const proven_size_t m = x - w;
            if (m >= 2 && p[0] == 'i' && p[1] == 'f') {
                if (nst >= 32) return false;
                pr_item_t *q = pr_push(t, PI_COND, s, e, up); pr_refs_in(t, x, e); q = &t->it[t->nit - 1]; q->d1 = (proven_u32)t->ndefs; q->r1 = (proven_u32)t->nrefs;
                st[nst++] = up; up = (proven_i32)t->nit - 1;
            } else if ((m >= 4 && p[0] == 'e' && p[1] == 'l') || pr_eq(p, m, "endif")) {
                if (!nst) return false;
                const bool end = p[1] == 'n';
                pr_item_t *q = pr_push(t, end ? PI_ENDIF : PI_ELSE, s, e, end ? st[nst - 1] : up);
                q->head = up; if (!end) pr_refs_in(t, x, e);
                q = &t->it[t->nit - 1]; q->d1 = (proven_u32)t->ndefs; q->r1 = (proven_u32)t->nrefs;
                if (end) up = st[--nst];
            } else if (pr_eq(p, m, "define") || pr_eq(p, m, "undef")) {
                while (x < e && (b[x] == ' ' || b[x] == '\t')) x++;
                proven_size_t y = x; while (y < e && pr_id(b[y])) y++;
                (void)pr_push(t, PI_DEFINE, s, e, up); pr_def(t, b + x, y - x);
                const proven_u32 me = t->defs[t->ndefs - 1]; const proven_size_t r0 = t->nrefs;
                pr_refs_in(t, y, e);
                for (proven_size_t k = r0; k < t->nrefs; k++) if (pr_eq(t->nm[t->refs[k]].p, t->nm[t->refs[k]].n, "static") || t->nm[t->refs[k]].is_static) t->nm[me].is_static = true;
                for (proven_size_t k = y; k + 1 < e; k++) if (b[k] == '#' && b[k + 1] == '#') return false;   // 이름을 이어 붙이는 매크로 — 세지 못한다
                pr_item_t *q = &t->it[t->nit - 1]; q->d1 = (proven_u32)t->ndefs; q->r1 = (proven_u32)t->nrefs;
            } else {   // include · pragma · error · line
                (void)pr_push(t, PI_KEEP, s, e, up); pr_refs_in(t, x, e);
                pr_item_t *q = &t->it[t->nit - 1]; q->d1 = (proven_u32)t->ndefs; q->r1 = (proven_u32)t->nrefs;
            }
            s = i = e; continue;
        }
        bool extn = false;
        (void)pr_push(t, PI_CODE, s, s, up);
        const proven_size_t e = pr_code(t, i, &extn);
        if (!e || e > n) return false;
        pr_item_t *q = &t->it[t->nit - 1]; q->e = e; q->d1 = (proven_u32)t->ndefs; q->r1 = (proven_u32)t->nrefs;
        if (q->d0 == q->d1) q->kind = PI_KEEP;   // 이름을 못 고른 항목은 늘 남긴다
        else if (pr_eq(t->nm[t->defs[q->d0]].p, t->nm[t->defs[q->d0]].n, "_Static_assert")) q->kind = PI_EXTERN;   // 아무도 부르지 않는다 — 재는 대상이 살아 있으면 함께 남긴다
        else if (extn) q->kind = PI_EXTERN;      // 밖(측정 도구)에서 부를 수 있는 함수 — 그것이 부르는 함수가 살아 있을 때 함께 남긴다
        s = i = e;
    }
    if (nst) return false;
    if (s < n) { (void)pr_push(t, PI_KEEP, s, n, -1); t->it[t->nit - 1].d1 = (proven_u32)t->ndefs; t->it[t->nit - 1].r1 = (proven_u32)t->nrefs; }
    return true;
}

// 글 [0, n) 을 낸다. [prog, n) 은 프로그램 — 통째로 남고, 앞의 항목은 거기서 닿을 때만 남는다.
void cbe_prune_write(const char *b, proven_size_t n, proven_size_t prog, low_out_t *out) {
    pr_t t = { .b = b, .n = n };
    pr_link_t *ln = NULL; proven_size_t nln = 1, cln = 0; proven_u32 *todo = NULL; proven_size_t ntodo = 0, ctodo = 0; bool *seen = NULL;
    if (prog && prog <= n && pr_split(&t, prog)) {
        const proven_size_t r0 = t.nrefs;
        pr_refs_in(&t, prog, n);
        for (proven_size_t k = 0; k < t.nit; k++)
            for (proven_u32 q = t.it[k].d0; q < t.it[k].d1; q++) {
                LOW_FIT(ln, cln, nln + 1);
                ln[nln] = (pr_link_t){ (proven_u32)k, t.nm[t.defs[q]].first };
                t.nm[t.defs[q]].first = (proven_u32)nln++;
            }
        seen = (bool *)low_alloc(t.nnm + 1); memset(seen, 0, t.nnm + 1);
        #define PR_NAME(k_) do { const proven_u32 k__ = (k_); if (!seen[k__]) { seen[k__] = true; LOW_FIT(todo, ctodo, ntodo + 1); todo[ntodo++] = k__; } } while (0)
        #define PR_LIVE(i_) do { for (proven_i32 z_ = (proven_i32)(i_); z_ >= 0 && !t.it[z_].live; z_ = t.it[z_].up) { \
                t.it[z_].live = true; for (proven_u32 r_ = t.it[z_].r0; r_ < t.it[z_].r1; r_++) PR_NAME(t.refs[r_]); } } while (0)
        for (proven_size_t r = r0; r < t.nrefs; r++) PR_NAME(t.refs[r]);
        for (proven_size_t k = 0; k < t.nit; k++) if (t.it[k].kind == PI_KEEP) PR_LIVE(k);
        for (bool more = true; more;) {
            while (ntodo) for (proven_u32 l = t.nm[todo[--ntodo]].first; l; l = ln[l].next) PR_LIVE(ln[l].item);
            more = false;
            for (proven_size_t k = 0; k < t.nit; k++)   // 살아남은 `#if` 의 `#else` · `#endif`
                if (t.it[k].head >= 0 && t.it[t.it[k].head].live && !t.it[k].live) { PR_LIVE(k); more = true; }
                else if (t.it[k].kind == PI_EXTERN && !t.it[k].live)
                    for (proven_u32 r = t.it[k].r0; r < t.it[k].r1 && !t.it[k].live; r++)
                        for (proven_u32 l = t.nm[t.refs[r]].first; l; l = ln[l].next)
                            if (t.it[ln[l].item].kind == PI_CODE && t.it[ln[l].item].live) { PR_LIVE(k); more = true; break; }
        }
        char last = '\n';
        for (proven_size_t k = 0; k < t.nit; k++) {
            if (!t.it[k].live || t.it[k].e == t.it[k].s) continue;
            if (last != '\n' && b[t.it[k].s] != '\n') low_putc(out, '\n');   // 사이의 항목이 빠져 줄이 이어지면 지시 줄이 깨진다
            low_write(out, b + t.it[k].s, t.it[k].e - t.it[k].s);
            last = b[t.it[k].e - 1];
        }
        if (last != '\n') low_putc(out, '\n');
        low_write(out, b + prog, n - prog);
        #undef PR_NAME
        #undef PR_LIVE
    } else low_write(out, b, n);
    low_free(ln); low_free(todo); low_free(seen); low_free(t.it); low_free(t.nm); low_free(t.hash); low_free(t.defs); low_free(t.refs);
}
