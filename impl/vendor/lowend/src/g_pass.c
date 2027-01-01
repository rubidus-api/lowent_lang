/* g_pass.c - G-IR optimisation pass pipeline (see g_pass.h). */
#include "g_pass.h"
#include "g_text.h"

#include <string.h>

enum { G_PASS_DEFAULT_ROUNDS = 32 };

static const g_pass builtin_passes[] = {
    {"merge", false, g_pass_merge, G_PASS_EVERY},
    {"aegraph", false, g_pass_aegraph, G_PASS_EVERY},
    {"mem", false, g_pass_mem, G_PASS_EVERY},
    {"loads", false, g_pass_loads, G_PASS_EVERY},
    {"checks", true, g_pass_checks, G_PASS_EVERY},
    {"divc", false, g_pass_div, G_PASS_EVERY},
    {"order", true, g_pass_order, G_PASS_SETTLED},
    {"inline", false, g_pass_inline, G_PASS_SETTLED},
    {"sets", false, g_pass_sets, G_PASS_SETTLED},
    {"apart", false, g_pass_apart, G_PASS_SETTLED},
    {"skip", false, g_pass_skip, G_PASS_SETTLED},
    {"fill", false, g_pass_fill, G_PASS_SETTLED},
    {"literal", false, g_pass_literal, G_PASS_SETTLED},
    {"count", false, g_pass_count, G_PASS_SETTLED},
    {"strength", false, g_pass_strength, G_PASS_SETTLED},
    {"short", false, g_pass_short, G_PASS_LAST},
    {"ask", false, g_pass_ask, G_PASS_ONCE},
    {"seek", false, g_pass_seek, G_PASS_ASIDE},
    {"words", false, g_pass_words, G_PASS_ASIDE},
    {"lanes", false, g_pass_lanes, G_PASS_ASIDE},
    {"walk", false, g_pass_walk, G_PASS_ASIDE},
    {"facts", false, g_pass_facts, G_PASS_LAST},
    {"late", false, g_pass_late, G_PASS_AFTER},
};

const g_pass *g_pass_table(size_t *count) {
    if (count) *count = sizeof(builtin_passes) / sizeof(builtin_passes[0]);
    return builtin_passes;
}

g_err g_pass_clone_decls(const g_mod *src, g_mod *dst) {
    if (!src || !dst) return G_ERR_INVALID_ARG;
    g_err e = g_mod_init(dst, src->ptr_bits);
    if (e != G_OK) return e;
    for (uint32_t i = 0; i < src->structs.len; i++) {
        const g_structinfo *s = g_mod_structinfo(src, (g_struct){i});
        const g_sfield *fl = s->nfields ? g_vec_at(&src->sfields, s->fields) : nullptr;
        g_struct out;
        if ((e = g_mod_struct(dst, s->name, s->len, s->size, s->align, fl, s->nfields, &out)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->ftypes.len; i++) {
        const g_ftypeinfo *f = g_mod_ftypeinfo(src, (g_ftype){i});
        const uint8_t *pt = f->nparams ? g_vec_at(&src->tys, f->params) : nullptr;
        const uint8_t *rt = f->nres ? g_vec_at(&src->tys, f->results) : nullptr;
        g_ty pbuf[128], rbuf[128];
        g_ty *ps = f->nparams <= 128 ? pbuf : nullptr;
        g_ty *rs = f->nres <= 128 ? rbuf : nullptr;
        void *mem;
        if (f->nparams > 128) {
            if ((e = g_arena_alloc(&dst->arena, (size_t)f->nparams * sizeof(g_ty), alignof(g_ty), &mem)) != G_OK)
                goto fail;
            ps = mem;
        }
        if (f->nres > 128) {
            if ((e = g_arena_alloc(&dst->arena, (size_t)f->nres * sizeof(g_ty), alignof(g_ty), &mem)) != G_OK)
                goto fail;
            rs = mem;
        }
        for (uint32_t k = 0; k < f->nparams; k++) ps[k] = (g_ty)pt[k];
        for (uint32_t k = 0; k < f->nres; k++) rs[k] = (g_ty)rt[k];
        g_ftype out;
        if ((e = g_mod_ftype_pabi(dst, ps, f->nparams, rs, f->nres, f->pabi, &out)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->traps.len; i++) {
        const g_trapinfo *t = g_mod_trapinfo(src, (g_trap){i});
        g_trap out;
        if ((e = g_mod_trap(dst, t->code, t->msg, t->msglen, t->exit_value, &out)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->disjoints.len; i++) {
        const g_disjoint *d = g_vec_at(&src->disjoints, i);
        if ((e = g_mod_disjoint(dst, d->a, d->b, d->cert)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->facts.len; i++) /* the nodes keep their index */
        if ((e = g_vec_push(&dst->facts, &dst->arena, g_vec_at(&src->facts, i), nullptr)) != G_OK) goto fail;
    for (uint32_t i = 0; i < src->files.len; i++) {
        const char *fn = *(const char *const *)g_vec_at(&src->files, i);
        size_t fl = strlen(fn);
        void *cp;
        if ((e = g_arena_alloc(&dst->arena, fl + 1, 1, &cp)) != G_OK) goto fail;
        memcpy(cp, fn, fl + 1);
        const char *p = cp;
        if ((e = g_vec_push(&dst->files, &dst->arena, &p, nullptr)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->fnames.len; i++) {
        g_name x = *(const g_name *)g_vec_at(&src->fnames, i);
        void *cp;
        if ((e = g_arena_alloc(&dst->arena, (size_t)x.len + 1, 1, &cp)) != G_OK) goto fail;
        memcpy(cp, x.s, x.len);
        x.s = cp;
        if ((e = g_vec_push(&dst->fnames, &dst->arena, &x, nullptr)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->locs.len; i++) {
        const g_locinfo *l = g_vec_at(&src->locs, i);
        if ((e = g_vec_push(&dst->locs, &dst->arena, l, nullptr)) != G_OK) goto fail;
    }
    for (uint32_t i = 0; i < src->syms.len; i++) {
        const g_syminfo *s = g_mod_sym(src, (g_sym){i});
        g_sym out;
        if (s->kind == G_SK_FUNC) {
            g_region body;
            if ((e = g_mod_func(dst, s->name, s->len, (g_ftype){s->ftype}, &out, &body)) != G_OK) goto fail;
            g_syminfo *ds = g_mod_sym(dst, out);
            ds->exported = s->exported;
            ds->cabi = s->cabi;
            if (s->pabi && (e = g_mod_sym_pabi(dst, out, s->pabi)) != G_OK) goto fail;
        } else if (s->kind == G_SK_EXTERN) {
            if ((e = g_mod_extern(dst, s->name, s->len, (g_ftype){s->ftype}, s->conv, s->ext, &out)) != G_OK)
                goto fail;
            if (s->pabi && (e = g_mod_sym_pabi(dst, out, s->pabi)) != G_OK) goto fail;
        } else {
            if ((e = g_mod_data(dst, s->name, s->len, s->align, s->bytes, s->nbytes, &out)) != G_OK) goto fail;
        }
    }
    for (uint32_t i = 0; i < src->drops.len; i++)
        if ((e = g_mod_drop(dst, g_vec_at(&src->drops, i))) != G_OK) goto fail;
    return G_OK;
fail:
    g_mod_free(dst);
    return e;
}

/* A table of n entries, set from lo to hi and the m entries from `at` on. */
static g_err table(g_arena *a, uint32_t n, uint32_t lo, uint32_t hi, uint32_t at, uint32_t m, size_t size, int fill, void **out) {
    g_err e = g_arena_alloc_raw(a, ((size_t)n + 1) * size, size, out);
    if (e != G_OK) return e;
    unsigned char *p = *out;
    if (hi > lo) memset(p + (size_t)lo * size, fill, (size_t)(hi - lo) * size);
    if (m > 0) memset(p + (size_t)at * size, fill, (size_t)m * size);
    return G_OK;
}

g_err g_pass_by_val(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out) {
    g_err e = g_arena_alloc_raw(a, ((size_t)m->vals.len + 1) * size, size, out);
    if (e == G_OK) g_span_fill(s, *out, size, fill);
    return e;
}

g_err g_pass_by_node(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out) {
    return table(a, m->nodes.len, s->nlo, s->nhi, 0, 0, size, fill, out);
}

g_err g_pass_by_rgn(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out) {
    return table(a, m->rgns.len, s->rlo, s->rhi, s->body, 1, size, fill, out);
}

g_err g_pass_commit_if_changed(g_mod *dst, g_mod *rebuilt, bool *changed) {
    if (!dst || !rebuilt || !changed) return G_ERR_INVALID_ARG;
    bool same;
    g_err e = g_pass_same_text(dst, rebuilt, &same);
    if (e != G_OK) {
        g_mod_free(rebuilt);
        return e;
    }
    if (same) {
        g_mod_free(rebuilt);
        *changed = false;
    } else {
        g_mod_free(dst);
        *dst = *rebuilt;
        *changed = true;
    }
    return G_OK;
}

static void put_at(const g_mod *m, uint32_t loc, g_sink *s) {
    if (loc >= m->locs.len) return;
    const g_locinfo *li = g_vec_at(&m->locs, loc);
    g_put(s, " at ");
    g_put(s, li->file < m->files.len ? *(const char *const *)g_vec_at(&m->files, li->file) : "?");
    g_put(s, ":");
    g_put_u64(s, li->line);
}

void g_pass_put_drops(const g_mod *m, g_sink *s) {
#define G_DROP_TEXT_(id, text) text,
    static const char *const why[G_DROP_COUNT] = {G_DROPWHYS(G_DROP_TEXT_)};
#undef G_DROP_TEXT_
    for (uint32_t i = 0; i < m->drops.len; i++) {
        const g_dropinfo *d = g_vec_at(&m->drops, i);
        const g_syminfo *f = g_mod_sym(m, (g_sym){d->sym});
        g_put(s, "drop: ");
        g_text_put_sym(s, f->name, f->len);
        g_put(s, " trapif code=");
        g_put_u64(s, g_mod_trapinfo(m, (g_trap){d->trap})->code);
        put_at(m, d->loc, s);
        g_put(s, ": ");
        g_put(s, why[d->why]);
        put_at(m, d->by_loc, s);
        for (uint32_t k = 0; k < d->ncerts; k++) {
            g_put(s, " cert=");
            g_put_u64(s, d->cert[k]);
        }
        g_put(s, "\n");
    }
}

bool g_pass_known(const char *name) {
    if (!name) return false;
    size_t n = 0;
    const g_pass *tbl = g_pass_table(&n);
    for (size_t i = 0; i < n; i++)
        if (strcmp(tbl[i].name, name) == 0) return true;
    return false;
}

static bool is_disabled(const g_pass_opts *opts, const char *name) {
    if (!opts || !opts->disabled) return false;
    for (size_t i = 0; i < opts->ndisabled; i++)
        if (opts->disabled[i] && strcmp(opts->disabled[i], name) == 0) return true;
    return false;
}

g_err g_pass_run_list(g_mod *m, const g_pass *passes, size_t npasses, const g_pass_opts *opts, g_sink *diag,
                      g_pass_stats *stats) {
    if (!m || (npasses > 0 && !passes)) return G_ERR_INVALID_ARG;
    g_pass_stats st = {0};
    g_pass_opts eff = {.opt_level = 1, .max_rounds = G_PASS_DEFAULT_ROUNDS, .verify_each = true};
    if (opts) {
        eff = *opts;
        if (eff.max_rounds == 0) eff.max_rounds = G_PASS_DEFAULT_ROUNDS;
    }
    if (eff.opt_level == 0 || npasses == 0) {
        if (stats) *stats = st;
        return G_OK;
    }
    bool settled = false; /* the last round changed nothing */
    size_t once = 0; /* the passes before this one that run once have run */
    for (bool after = false; !after;) {
        after = settled || st.rounds == eff.max_rounds;
        bool round_changed = false, waits = false, unsettled = false; /* by any pass; by any but one aside; by one that runs in every round */
        if (after) st.hit_limit = !settled;
        else st.rounds++;
        for (size_t i = 0; i < npasses; i++) {
            const g_pass *p = &passes[i];
            if (!p->name || !p->run) return G_ERR_INVALID_ARG;
            if (is_disabled(&eff, p->name)) continue;
            if (after != (p->settled == G_PASS_AFTER)) continue;
            if (p->settled >= G_PASS_LAST ? waits : p->settled && unsettled) continue;
            if (p->settled == G_PASS_ONCE) {
                if (i < once) continue;
                once = i + 1;
            }
            bool changed = false;
            st.runs++;
            g_err e = p->run(m, &changed);
            if (e != G_OK) {
                st.failed_pass = p->name;
                if (stats) *stats = st;
                return e;
            }
            if (!changed) continue;
            st.changed_runs++;
            round_changed = true;
            waits = waits || p->settled != G_PASS_ASIDE;
            unsettled = unsettled || !p->settled;
            if (eff.verify_each) {
                e = g_verify(m, diag, nullptr);
                if (e != G_OK) {
                    st.failed_pass = p->name;
                    if (stats) *stats = st;
                    return e;
                }
            }
        }
        settled = !round_changed;
    }
    if (stats) *stats = st;
    return G_OK;
}

g_err g_pass_run(g_mod *m, const g_pass_opts *opts, g_sink *diag, g_pass_stats *stats) {
    size_t n = 0;
    const g_pass *tbl = g_pass_table(&n);
    return g_pass_run_list(m, tbl, n, opts, diag, stats);
}
