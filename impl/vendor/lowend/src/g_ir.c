/* g_ir.c - the G-IR module: types, symbols, function types, traps, locations. */
#include "g_ir.h"

#include <string.h>

#define G_TY_NAME_(id, s) s,
static const char *const g_ty_names[G_TY_COUNT] = {"?", G_TYPES(G_TY_NAME_)};
#undef G_TY_NAME_

const char *g_ty_name(g_ty t) {
    return (t > G_TY_NONE && t < G_TY_COUNT) ? g_ty_names[t] : "?";
}

g_err g_ty_by_name(const char *s, size_t n, g_ty *out) {
    if (s == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    for (unsigned t = G_TY_NONE + 1; t < G_TY_COUNT; t++) {
        if (strlen(g_ty_names[t]) == n && memcmp(g_ty_names[t], s, n) == 0) {
            *out = (g_ty)t;
            return G_OK;
        }
    }
    return G_ERR_INVALID_ARG;
}

unsigned g_ty_bits(g_ty t, unsigned ptr_bits) {
    switch (t) {
    case G_TY_I1:    return 1;
    case G_TY_I8:    return 8;
    case G_TY_I16:   return 16;
    case G_TY_I32:   return 32;
    case G_TY_I64:   return 64;
    case G_TY_I128:  return 128;
    case G_TY_F32:   return 32;
    case G_TY_F64:   return 64;
    case G_TY_PTR:   return ptr_bits;
    case G_TY_ST:    return 0;
    case G_TY_V16I8:
    case G_TY_V8I16:
    case G_TY_V4I32:
    case G_TY_V2I64:
    case G_TY_V4F32:
    case G_TY_V2F64: return 128;
    case G_TY_NONE:  return 0;
    case G_TY_COUNT: return 0;
    }
    return 0;
}

g_err g_mod_init(g_mod *m, unsigned ptr_bits) {
    if (m == nullptr || (ptr_bits != 32 && ptr_bits != 64)) return G_ERR_INVALID_ARG;
    memset(m, 0, sizeof *m);
    g_arena_init(&m->arena, 0);
    m->ptr_bits = ptr_bits;
    g_vec_init(&m->nodes, sizeof(g_nodeinfo), alignof(g_nodeinfo));
    g_vec_init(&m->vals, sizeof(g_valinfo), alignof(g_valinfo));
    g_vec_init(&m->rgns, sizeof(g_regioninfo), alignof(g_regioninfo));
    g_vec_init(&m->args, sizeof(uint32_t), alignof(uint32_t));
    g_vec_init(&m->consts, sizeof(g_const), alignof(g_const));
    g_vec_init(&m->tys, sizeof(uint8_t), alignof(uint8_t));
    g_vec_init(&m->ftypes, sizeof(g_ftypeinfo), alignof(g_ftypeinfo));
    g_vec_init(&m->syms, sizeof(g_syminfo), alignof(g_syminfo));
    g_vec_init(&m->structs, sizeof(g_structinfo), alignof(g_structinfo));
    g_vec_init(&m->sfields, sizeof(g_sfield), alignof(g_sfield));
    g_vec_init(&m->traps, sizeof(g_trapinfo), alignof(g_trapinfo));
    g_vec_init(&m->facts, sizeof(g_factinfo), alignof(g_factinfo));
    g_vec_init(&m->drops, sizeof(g_dropinfo), alignof(g_dropinfo));
    g_vec_init(&m->disjoints, sizeof(g_disjoint), alignof(g_disjoint));
    g_vec_init(&m->files, sizeof(const char *), alignof(const char *));
    g_vec_init(&m->locs, sizeof(g_locinfo), alignof(g_locinfo));
    g_vec_init(&m->fnames, sizeof(g_name), alignof(g_name));
    return G_OK;
}

void g_mod_free(g_mod *m) {
    if (m == nullptr) return;
    g_arena_free(&m->arena);
    memset(m, 0, sizeof *m);
}

static bool ty_ok(g_ty t) { return t > G_TY_NONE && t < G_TY_COUNT; }

/* A NUL-ended copy in the module arena. */
static g_err copy_str(g_mod *m, const char *s, size_t len, const char **out) {
    if (len > G_INDEX_MAX) return G_ERR_OVERFLOW;
    void *p;
    g_err e = g_arena_alloc(&m->arena, len + 1, 1, &p);
    if (e != G_OK) return e;
    if (len > 0) memcpy(p, s, len);
    *out = p;
    return G_OK;
}

static g_err copy_pabi(g_mod *m, const g_pabi *pabi, uint32_t n, bool allow_ext, const g_pabi **out) {
    *out = nullptr;
    if (!pabi) return G_OK;
    bool any = false;
    for (uint32_t k = 0; k < n; k++) {
        if (pabi[k].ext >= G_EXT_COUNT || pabi[k].kind >= G_PABI_COUNT) return G_ERR_INVALID_ARG;
        if (!allow_ext && pabi[k].ext != G_EXT_NONE) return G_ERR_INVALID_ARG;
        any |= pabi[k].ext != G_EXT_NONE || pabi[k].kind != G_PABI_NONE;
    }
    if (!any) return G_OK;
    void *p;
    g_err e = g_arena_alloc(&m->arena, (size_t)n * sizeof(g_pabi), alignof(g_pabi), &p);
    if (e != G_OK) return e;
    memcpy(p, pabi, (size_t)n * sizeof(g_pabi));
    *out = p;
    return G_OK;
}

g_err g_mod_ftype_pabi(g_mod *m, const g_ty *params, uint32_t nparams, const g_ty *results,
                       uint32_t nres, const g_pabi *pabi, g_ftype *out) {
    if (m == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    if ((nparams > 0 && params == nullptr) || (nres > 0 && results == nullptr)) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < nparams; k++) if (!ty_ok(params[k])) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < nres; k++) if (!ty_ok(results[k])) return G_ERR_INVALID_ARG;
    const g_pabi *pcopy = nullptr;
    g_err e = copy_pabi(m, pabi, nparams, true, &pcopy);
    if (e != G_OK) return e;
    g_ftypeinfo f = {.params = m->tys.len, .nparams = nparams, .nres = nres, .pabi = pcopy};
    e = g_vec_reserve(&m->tys, &m->arena, (uint64_t)m->tys.len + nparams + nres);
    if (e != G_OK) return e;
    for (uint32_t k = 0; k < nparams; k++) {
        uint8_t t = (uint8_t)params[k];
        if ((e = g_vec_push(&m->tys, &m->arena, &t, nullptr)) != G_OK) return e;
    }
    f.results = m->tys.len;
    for (uint32_t k = 0; k < nres; k++) {
        uint8_t t = (uint8_t)results[k];
        if ((e = g_vec_push(&m->tys, &m->arena, &t, nullptr)) != G_OK) return e;
    }
    return g_vec_push(&m->ftypes, &m->arena, &f, &out->i);
}

g_err g_mod_ftype(g_mod *m, const g_ty *params, uint32_t nparams, const g_ty *results,
                  uint32_t nres, g_ftype *out) {
    return g_mod_ftype_pabi(m, params, nparams, results, nres, nullptr, out);
}

g_err g_mod_find_sym(const g_mod *m, const char *name, size_t len, g_sym *out) {
    if (m == nullptr || name == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < m->syms.len; i++) {
        const g_syminfo *s = g_vec_at(&m->syms, i);
        if (s->len == len && memcmp(s->name, name, len) == 0) {
            out->i = i;
            return G_OK;
        }
    }
    return G_ERR_INVALID_ARG;
}

g_err g_mod_find_struct(const g_mod *m, const char *name, size_t len, g_struct *out) {
    if (m == nullptr || name == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < m->structs.len; i++) {
        const g_structinfo *s = g_vec_at(&m->structs, i);
        if (s->len == len && memcmp(s->name, name, len) == 0) {
            out->i = i;
            return G_OK;
        }
    }
    return G_ERR_INVALID_ARG;
}

static bool name_ok(const char *name, size_t len) {
    if (name == nullptr || len == 0) return false;
    for (size_t k = 0; k < len; k++) if (name[k] == '\0') return false;
    return true;
}

static bool name_taken(const g_mod *m, const char *name, size_t len) {
    g_sym s;
    g_struct st;
    return g_mod_find_sym(m, name, len, &s) == G_OK || g_mod_find_struct(m, name, len, &st) == G_OK;
}

g_err g_mod_struct(g_mod *m, const char *name, size_t len, uint64_t size, uint32_t align,
                   const g_sfield *fields, uint32_t nfields, g_struct *out) {
    if (m == nullptr || out == nullptr || (nfields > 0 && fields == nullptr)) return G_ERR_INVALID_ARG;
    if (!name_ok(name, len) || name_taken(m, name, len)) return G_ERR_INVALID_ARG;
    g_structinfo si = {.len = (uint32_t)len, .size = size, .align = align, .fields = m->sfields.len, .nfields = nfields};
    g_err e = copy_str(m, name, len, &si.name);
    if (e != G_OK) return e;
    if ((e = g_vec_reserve(&m->sfields, &m->arena, (uint64_t)m->sfields.len + nfields)) != G_OK) return e;
    for (uint32_t k = 0; k < nfields; k++) {
        if ((e = g_vec_push(&m->sfields, &m->arena, &fields[k], nullptr)) != G_OK) return e;
    }
    return g_vec_push(&m->structs, &m->arena, &si, &out->i);
}

static g_err new_sym(g_mod *m, const char *name, size_t len, g_syminfo *s, g_sym *out) {
    if (!name_ok(name, len) || name_taken(m, name, len)) return G_ERR_INVALID_ARG;
    g_err e = copy_str(m, name, len, &s->name);
    if (e != G_OK) return e;
    s->len = (uint32_t)len;
    return g_vec_push(&m->syms, &m->arena, s, &out->i);
}

g_err g_mod_func(g_mod *m, const char *name, size_t len, g_ftype ft, g_sym *out, g_region *body) {
    if (m == nullptr || out == nullptr || body == nullptr || ft.i >= m->ftypes.len) return G_ERR_INVALID_ARG;
    if (!name_ok(name, len) || name_taken(m, name, len)) return G_ERR_INVALID_ARG;
    const g_ftypeinfo f = *g_mod_ftypeinfo(m, ft);
    g_err e = g_vec_reserve(&m->vals, &m->arena, (uint64_t)m->vals.len + f.nparams);
    if (e != G_OK) return e;
    uint32_t r = m->rgns.len;
    g_regioninfo ri = {.kind = G_RK_FUNC, .params = m->vals.len, .nparams = f.nparams,
                       .first = G_NONE, .last = G_NONE, .parent = G_NONE};
    if ((e = g_vec_push(&m->rgns, &m->arena, &ri, nullptr)) != G_OK) return e;
    for (uint32_t k = 0; k < f.nparams; k++) {
        g_valinfo v = {.ty = (uint8_t)g_mod_ftype_param(m, &f, k), .def = G_VD_PARAM, .at = r, .idx = k};
        if ((e = g_vec_push(&m->vals, &m->arena, &v, nullptr)) != G_OK) return e;
    }
    g_syminfo s = {.kind = G_SK_FUNC, .ftype = ft.i, .body = r};
    if ((e = new_sym(m, name, len, &s, out)) != G_OK) return e;
    body->i = r;
    return G_OK;
}

g_err g_mod_extern(g_mod *m, const char *name, size_t len, g_ftype ft, unsigned conv, const uint8_t *ext, g_sym *out) {
    if (m == nullptr || out == nullptr || ft.i >= m->ftypes.len || conv > 255) return G_ERR_INVALID_ARG;
    g_syminfo s = {.kind = G_SK_EXTERN, .conv = (uint8_t)conv, .ftype = ft.i, .body = G_NONE};
    if (ext) {
        const g_ftypeinfo *f = g_mod_ftypeinfo(m, ft);
        uint32_t n = f->nparams + f->nres;
        bool any = false;
        for (uint32_t k = 0; k < n; k++) {
            if (ext[k] >= G_EXT_COUNT) return G_ERR_INVALID_ARG;
            any |= ext[k] != G_EXT_NONE;
        }
        if (any) {
            void *p;
            g_err e = g_arena_alloc(&m->arena, n, 1, &p);
            if (e != G_OK) return e;
            memcpy(p, ext, n);
            s.ext = p;
        }
    }
    return new_sym(m, name, len, &s, out);
}

g_err g_mod_sym_pabi(g_mod *m, g_sym s, const g_pabi *pabi) {
    if (m == nullptr || s.i >= m->syms.len) return G_ERR_INVALID_ARG;
    g_syminfo *si = g_mod_sym(m, s);
    if (si->kind != G_SK_FUNC && si->kind != G_SK_EXTERN) return G_ERR_INVALID_ARG;
    const g_ftypeinfo *f = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
    const g_pabi *pcopy = nullptr;
    g_err e = copy_pabi(m, pabi, f->nparams, false, &pcopy);
    if (e != G_OK) return e;
    si->pabi = pcopy;
    return G_OK;
}

g_err g_mod_data(g_mod *m, const char *name, size_t len, uint32_t align, const void *bytes,
                 uint32_t nbytes, g_sym *out) {
    if (m == nullptr || out == nullptr || align == 0 || (align & (align - 1)) != 0) return G_ERR_INVALID_ARG;
    if (nbytes > 0 && bytes == nullptr) return G_ERR_INVALID_ARG;
    g_syminfo s = {.kind = G_SK_DATA, .ftype = G_NONE, .body = G_NONE, .align = align, .nbytes = nbytes};
    if (nbytes > 0) {
        void *p;
        g_err e = g_arena_alloc(&m->arena, nbytes, 1, &p);
        if (e != G_OK) return e;
        memcpy(p, bytes, nbytes);
        s.bytes = p;
    }
    return new_sym(m, name, len, &s, out);
}

g_err g_mod_disjoint(g_mod *m, uint32_t a, uint32_t b, uint32_t cert) {
    if (m == nullptr || a == 0 || a >= b || b > 255) return G_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < m->disjoints.len; i++) {
        const g_disjoint *d = g_vec_at(&m->disjoints, i);
        if (d->a == a && d->b == b) return G_ERR_INVALID_ARG;
    }
    g_disjoint d = {(uint8_t)a, (uint8_t)b, cert};
    return g_vec_push(&m->disjoints, &m->arena, &d, nullptr);
}

g_err g_mod_drop(g_mod *m, const g_dropinfo *d) {
    if (m == nullptr || d == nullptr || d->sym >= m->syms.len || d->trap >= m->traps.len || d->why >= G_DROP_COUNT)
        return G_ERR_INVALID_ARG;
    return g_vec_push(&m->drops, &m->arena, d, nullptr);
}

void g_mod_classmap(const g_mod *m, g_classmap *map) {
    memset(map, 0, sizeof *map);
    for (uint32_t i = 0; i < m->disjoints.len; i++) {
        const g_disjoint *d = g_vec_at(&m->disjoints, i);
        map->bit[d->a][d->b / 8] |= (uint8_t)(1u << (d->b % 8));
        map->bit[d->b][d->a / 8] |= (uint8_t)(1u << (d->a % 8));
    }
}

g_err g_mod_trap(g_mod *m, uint32_t code, const char *msg, size_t len, int32_t exit_value, g_trap *out) {
    if (m == nullptr || out == nullptr || (len > 0 && msg == nullptr)) return G_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < m->traps.len; i++) {
        if (((const g_trapinfo *)g_vec_at(&m->traps, i))->code == code) return G_ERR_INVALID_ARG;
    }
    g_trapinfo t = {.code = code, .msglen = (uint32_t)len, .exit_value = exit_value};
    g_err e = copy_str(m, msg ? msg : "", len, &t.msg);
    if (e != G_OK) return e;
    return g_vec_push(&m->traps, &m->arena, &t, &out->i);
}

g_err g_mod_loc_in(g_mod *m, const char *file, size_t len, uint32_t line, uint32_t fn, uint32_t *out) {
    if (m == nullptr || out == nullptr || !name_ok(file, len) || (fn != G_NONE && fn >= m->fnames.len)) return G_ERR_INVALID_ARG;
    uint32_t f = G_NONE;
    for (uint32_t i = 0; i < m->files.len; i++) {
        const char *s = *(const char *const *)g_vec_at(&m->files, i);
        if (strlen(s) == len && memcmp(s, file, len) == 0) { f = i; break; }
    }
    g_err e;
    if (f == G_NONE) {
        const char *copy;
        if ((e = copy_str(m, file, len, &copy)) != G_OK) return e;
        if ((e = g_vec_push(&m->files, &m->arena, &copy, &f)) != G_OK) return e;
    }
    g_locinfo l = {.file = f, .line = line, .fn = fn};
    return g_vec_push(&m->locs, &m->arena, &l, out);
}

g_err g_mod_loc(g_mod *m, const char *file, size_t len, uint32_t line, uint32_t *out) {
    return g_mod_loc_in(m, file, len, line, G_NONE, out);
}

g_err g_mod_fname(g_mod *m, const char *name, size_t len, uint32_t *out) {
    if (m == nullptr || out == nullptr || name == nullptr || len == 0) return G_ERR_INVALID_ARG;
    for (uint32_t i = m->fnames.len, k = 0; i > 0 && k < 8; i--, k++) { /* places of one function come together */
        const g_name *x = g_vec_at(&m->fnames, i - 1);
        if (x->len == len && memcmp(x->s, name, len) == 0) { *out = i - 1; return G_OK; }
    }
    g_name x = {.len = (uint32_t)len};
    g_err e = copy_str(m, name, len, &x.s);
    return e != G_OK ? e : g_vec_push(&m->fnames, &m->arena, &x, out);
}

void g_mod_no_places(g_mod *m) {
    for (uint32_t n = 0; n < m->nodes.len; n++) ((g_nodeinfo *)g_vec_at(&m->nodes, n))->loc = G_NONE;
    m->locs.len = m->files.len = m->fnames.len = 0;
}

const g_name *g_mod_loc_fn(const g_mod *m, uint32_t loc) {
    if (loc >= m->locs.len) return nullptr;
    uint32_t fn = ((const g_locinfo *)g_vec_at(&m->locs, loc))->fn;
    return fn < m->fnames.len ? g_vec_at(&m->fnames, fn) : nullptr;
}

void g_put_loc(const g_mod *m, uint32_t loc, g_sink *s) {
    if (loc >= m->locs.len) return;
    const g_locinfo *li = g_vec_at(&m->locs, loc);
    g_put(s, " at ");
    g_put(s, li->file < m->files.len ? *(const char *const *)g_vec_at(&m->files, li->file) : "?");
    g_put(s, ":");
    g_put_u64(s, li->line);
    const g_name *fn = g_mod_loc_fn(m, loc);
    if (!fn) return;
    g_put(s, " in ");
    g_putn(s, fn->s, fn->len);
}

/* ---- the numbers of one function ---------------------------------------------------------- */

static void span_rgn(const g_mod *m, uint32_t rg, g_span *s) {
    for (uint32_t n = g_mod_rgn(m, (g_region){rg})->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if (n < s->nlo) s->nlo = n;
        if (n >= s->nhi) s->nhi = n + 1;
        if (ni->nres > 0) {
            if (ni->res < s->vlo) s->vlo = ni->res;
            if (ni->res + ni->nres > s->vhi) s->vhi = ni->res + ni->nres;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) {
            const uint32_t r = ni->sub_rgn + k;
            const g_regioninfo *ri = g_mod_rgn(m, (g_region){r});
            if (r < s->rlo) s->rlo = r;
            if (r >= s->rhi) s->rhi = r + 1;
            if (ri->nparams > 0) {
                if (ri->params < s->vlo) s->vlo = ri->params;
                if (ri->params + ri->nparams > s->vhi) s->vhi = ri->params + ri->nparams;
            }
            span_rgn(m, r, s);
        }
    }
}

g_span g_mod_span(const g_mod *m, uint32_t sym) {
    const uint32_t body = g_mod_sym(m, (g_sym){sym})->body;
    const g_regioninfo *ri = g_mod_rgn(m, (g_region){body});
    g_span s = {.body = body, .params = ri->params, .nparams = ri->nparams, .vlo = G_NONE, .nlo = G_NONE, .rlo = G_NONE};
    span_rgn(m, body, &s);
    if (s.vlo > s.vhi) s.vlo = s.vhi;
    if (s.nlo > s.nhi) s.nlo = s.nhi;
    if (s.rlo > s.rhi) s.rlo = s.rhi;
    return s;
}

void g_span_fill(const g_span *s, void *by_val, size_t size, int fill) {
    unsigned char *p = by_val;
    if (s->vhi > s->vlo) memset(p + (size_t)s->vlo * size, fill, (size_t)(s->vhi - s->vlo) * size);
    if (s->nparams > 0) memset(p + (size_t)s->params * size, fill, (size_t)s->nparams * size);
}
