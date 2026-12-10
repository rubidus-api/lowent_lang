/* low_depth — 머리 주석은 low_depth.h. */
#include "low_depth.h"
#include "low_mem.h"

static size_t dp_uf_find(size_t *uf, size_t x) {
    while (uf[x] != x) { uf[x] = uf[uf[x]]; x = uf[x]; }
    return x;
}
bool low_depth_solve(size_t n, const size_t *off, const size_t *dst, const size_t *canon, bool *nd) {
    if (!n) return true;
    size_t *idx = (size_t *)low_alloc(n * sizeof *idx), *lowl = (size_t *)low_alloc(n * sizeof *lowl);
    size_t *stk = (size_t *)low_alloc(n * sizeof *stk), *cs = (size_t *)low_alloc(n * sizeof *cs), *ce = (size_t *)low_alloc(n * sizeof *ce);
    size_t *uf = (size_t *)low_alloc(n * sizeof *uf); int *ht = (int *)low_alloc(n * sizeof *ht);
    bool *on = (bool *)low_alloc(n * sizeof *on); bool *hit = (bool *)low_alloc(n * sizeof *hit);
    bool ok = idx && lowl && stk && cs && ce && uf && ht && on && hit;
    if (ok) {
        const size_t NONE = (size_t)-1;
        for (size_t i = 0; i < n; i++) { idx[i] = NONE; on[i] = false; uf[i] = i; hit[i] = false; }
        // ① Tarjan(되풀이 없이)
        size_t next = 0, sp = 0;
        for (size_t r = 0; r < n; r++) {
            if (idx[r] != NONE) continue;
            size_t cp = 0; cs[cp] = r; ce[cp] = off[r]; cp++;
            idx[r] = lowl[r] = next++; stk[sp++] = r; on[r] = true;
            while (cp) {
                size_t v = cs[cp - 1];
                if (ce[cp - 1] < off[v + 1]) {
                    size_t w = dst[ce[cp - 1]++];
                    if (w == v) { nd[v] = true; continue; }            // 자기 간선 = 재귀
                    if (idx[w] == NONE) { idx[w] = lowl[w] = next++; stk[sp++] = w; on[w] = true; cs[cp] = w; ce[cp] = off[w]; cp++; }
                    else if (on[w] && idx[w] < lowl[v]) lowl[v] = idx[w];
                } else {
                    cp--;
                    if (cp) { size_t u = cs[cp - 1]; if (lowl[v] < lowl[u]) lowl[u] = lowl[v]; }
                    if (lowl[v] == idx[v]) {
                        size_t k = sp; while (stk[k - 1] != v) k--; k--;   // 성분 = stk[k..sp)
                        if (sp - k > 1) for (size_t q = k; q < sp; q++) nd[stk[q]] = true;
                        for (size_t q = k; q < sp; q++) on[stk[q]] = false;
                        sp = k;
                    }
                }
            }
        }
        // ② 방향을 잊은 덩어리(합집합 찾기)
        for (size_t i = 0; i < n; i++) {
            for (size_t e = off[i]; e < off[i + 1]; e++) { size_t a = dp_uf_find(uf, i), b = dp_uf_find(uf, dst[e]); if (a != b) uf[a] = b; }
            if (canon[i] != NONE && canon[i] < n) { size_t a = dp_uf_find(uf, i), b = dp_uf_find(uf, canon[i]); if (a != b) uf[a] = b; }
        }
        for (size_t i = 0; i < n; i++) if (nd[i]) hit[dp_uf_find(uf, i)] = true;
        for (size_t i = 0; i < n; i++) if (hit[dp_uf_find(uf, i)]) nd[i] = true;
        // ③ 높이(순환 없는 덩어리) — 되풀이 없는 깊이 우선, 0 = 아직
        bool deep = false;
        for (size_t i = 0; i < n; i++) ht[i] = 0;
        for (size_t r = 0; r < n && !deep; r++) {
            if (nd[r] || ht[r]) continue;
            size_t cp = 0; cs[cp] = r; ce[cp] = off[r]; cp++; ht[r] = -2;   // -2 = 도는 중
            while (cp) {
                size_t v = cs[cp - 1];
                if (ce[cp - 1] < off[v + 1]) {
                    size_t w = dst[ce[cp - 1]++];
                    if (!ht[w]) { ht[w] = -2; cs[cp] = w; ce[cp] = off[w]; cp++; }
                } else {
                    int h = 1;
                    for (size_t e = off[v]; e < off[v + 1]; e++) if (ht[dst[e]] + 1 > h) h = ht[dst[e]] + 1;
                    ht[v] = h; cp--;
                    if (h > 128) deep = true;
                }
            }
        }
        if (deep) for (size_t i = 0; i < n; i++) nd[i] = true;
    } else for (size_t i = 0; i < n; i++) nd[i] = true;
    low_free(idx); low_free(lowl); low_free(stk); low_free(cs); low_free(ce); low_free(uf); low_free(ht); low_free(on); low_free(hit);
    return ok;
}
