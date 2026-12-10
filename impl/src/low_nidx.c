/* low_nidx — 이름 → 번호들의 색인. 머리 주석은 low_nidx.h. */
#include "low_nidx.h"
#include "low_mem.h"

static uint32_t nx_hash(proven_u8str_view_t s) {
    uint32_t h = 2166136261u;
    for (proven_size_t i = 0; i < s.size; i++) { h ^= s.ptr[i]; h *= 16777619u; }
    return h;
}
static bool nx_eq(proven_u8str_view_t a, proven_u8str_view_t b) {
    if (a.size != b.size) return false;
    for (proven_size_t i = 0; i < a.size; i++) if (a.ptr[i] != b.ptr[i]) return false;
    return true;
}
static int64_t nx_slot_of(const low_nidx_t *ix, proven_u8str_view_t name, uint32_t h) {
    for (uint32_t m = ix->scap - 1, k = h & m;; k = (k + 1) & m) {
        if (!ix->slot[k]) return -(int64_t)k - 1;            // 빈 칸: 여기에 넣는다
        if (nx_eq(ix->key[ix->slot[k] - 1], name)) return k;  // 같은 이름의 칸
    }
}
static bool nx_grow_slots(low_nidx_t *ix) {
    uint32_t nc = ix->scap ? ix->scap * 2 : 64;
    uint32_t *ns = (uint32_t *)low_zalloc(nc, sizeof *ns);
    if (!ns) return false;
    for (uint32_t k = 0; k < ix->scap; k++) {
        if (!ix->slot[k]) continue;
        uint32_t h = nx_hash(ix->key[ix->slot[k] - 1]);
        for (uint32_t m = nc - 1, j = h & m;; j = (j + 1) & m) if (!ns[j]) { ns[j] = ix->slot[k]; break; }
    }
    low_free(ix->slot); ix->slot = ns; ix->scap = nc;
    return true;
}
static bool nx_grow_items(low_nidx_t *ix, uint32_t need) {
    uint32_t nc = ix->ncap ? ix->ncap : 64;
    while (nc <= need) nc *= 2;
    uint32_t *nn = (uint32_t *)low_realloc(ix->next, sizeof(uint32_t) * ix->ncap, sizeof(uint32_t) * nc);
    if (!nn) return false;
    ix->next = nn;
    uint32_t *nl = (uint32_t *)low_realloc(ix->last, sizeof(uint32_t) * ix->ncap, sizeof(uint32_t) * nc);
    if (!nl) return false;
    ix->last = nl;
    proven_u8str_view_t *nk = (proven_u8str_view_t *)low_realloc(ix->key, sizeof(proven_u8str_view_t) * ix->ncap, sizeof(proven_u8str_view_t) * nc);
    if (!nk) return false;
    ix->key = nk;
    for (uint32_t i = ix->ncap; i < nc; i++) { ix->next[i] = 0; ix->last[i] = 0; ix->key[i] = (proven_u8str_view_t){ 0 }; }
    ix->ncap = nc;
    return true;
}
bool low_nidx_add(low_nidx_t *ix, proven_u8str_view_t name, uint32_t i) {
    if (ix->broken) return false;
    if (!name.size || i == UINT32_MAX) return true;   // 이름 없는 것은 찾을 일이 없다
    if (i >= ix->ncap && !nx_grow_items(ix, i)) { ix->broken = true; return false; }
    if ((ix->nname + 1) * 2 > ix->scap && !nx_grow_slots(ix)) { ix->broken = true; return false; }
    ix->ok = true;
    ix->key[i] = name; ix->next[i] = 0;
    int64_t k = nx_slot_of(ix, name, nx_hash(name));
    if (k < 0) { ix->slot[-k - 1] = i + 1; ix->last[i] = i; ix->nname++; return true; }
    uint32_t head = ix->slot[k] - 1, tail = ix->last[head];
    ix->next[tail] = i + 1; ix->last[head] = i;
    return true;
}
int64_t low_nidx_first(const low_nidx_t *ix, proven_u8str_view_t name) {
    if (!ix->scap || !name.size) return -1;
    int64_t k = nx_slot_of(ix, name, nx_hash(name));
    return k < 0 ? -1 : (int64_t)ix->slot[k] - 1;
}
int64_t low_nidx_next(const low_nidx_t *ix, int64_t i) {
    if (i < 0 || (uint64_t)i >= ix->ncap) return -1;
    return (int64_t)ix->next[i] - 1;
}
void low_nidx_free(low_nidx_t *ix) {
    low_free(ix->slot); low_free(ix->next); low_free(ix->last); low_free(ix->key);
    *ix = (low_nidx_t){ 0 };
}

const low_nidx_t *low_formidx(low_formidx_t *fx, low_cst_t *const *forms, proven_size_t n) {
    if (!forms || !n || n >= UINT32_MAX) return NULL;
    if (fx->forms != forms || fx->n != n) {
        low_nidx_free(&fx->ix);
        fx->forms = forms; fx->n = n;
        for (proven_size_t i = 0; i < n; i++) {
            const low_cst_t *f = forms[i];
            if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !f->kids[1] || f->kids[1]->kind != LOW_CST_ATOM) continue;
            if (!low_nidx_add(&fx->ix, f->kids[1]->tok.lex, (uint32_t)i)) break;
        }
    }
    return low_nidx_usable(&fx->ix) ? &fx->ix : NULL;
}
void low_formidx_free(low_formidx_t *fx) { low_nidx_free(&fx->ix); *fx = (low_formidx_t){ 0 }; }
