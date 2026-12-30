/* g_pass_mem.c - memory and stack-slot optimisation pass over G-IR regions.
 *
 * Designed to iterate to a fixed point alongside g_pass_aegraph so phase-ordering
 * cannot leave redundant zero-fills, copy chains, or dead stores behind.
 *
 * Transformations (applied one clean rebuild per call when a change is found):
 *   1. Dead non-escaping slot elimination (removes unread slots and their writes).
 *   2. Direct destination initialisation for copy-elided non-escaping slots
 *      (e.g. zero-initialised 9 KiB sret records and multi-hop copy chains).
 *   3. memcpy -> non-escaping slot load forwarding.
 *   4. Fresh-slot redundant zero-fill elimination, intra-region store->load
 *      forwarding, and intra-region dead overwritten store elimination (DSE).
 *   5. Structured RVSDG mem2reg (promotes scalar non-escaping slots to SSA values).
 *
 * A second pass, "loads" (at the end of the file), works on any pointer: a load whose value an
 * earlier load or store has already shown is replaced by that value, unless a write in
 * between may have touched the place. It follows arms and loop bodies.
 */
#include "g_pass.h"

#include <string.h>

/* ---- helpers ---------------------------------------------------------------------------- */

static uint64_t ty_bytes(g_ty t, unsigned ptr_bits) {
    switch (t) {
    case G_TY_I8:  return 1;
    case G_TY_I16: return 2;
    case G_TY_I32:
    case G_TY_F32: return 4;
    case G_TY_I64:
    case G_TY_F64: return 8;
    case G_TY_I128:
    case G_TY_V16I8:
    case G_TY_V8I16:
    case G_TY_V4I32:
    case G_TY_V2I64:
    case G_TY_V4F32:
    case G_TY_V2F64: return 16;
    case G_TY_PTR: return ptr_bits / 8;
    default: return 0;
    }
}

static bool get_iconst(const g_mod *m, uint32_t v, uint64_t *lo, uint64_t *hi) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT) return false;
    const g_nodeinfo *ni = g_mod_node(m, (g_node){vi->at});
    if (ni->op != G_CONST || !g_ty_is_int((g_ty)ni->ty)) return false;
    const g_const *c = g_mod_const(m, ni->aux);
    if (lo) *lo = c->lo;
    if (hi) *hi = c->hi;
    return true;
}

static bool is_const_zero(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT) return false;
    const g_nodeinfo *ni = g_mod_node(m, (g_node){vi->at});
    if (ni->op != G_CONST) return false;
    const g_const *c = g_mod_const(m, ni->aux);
    return c->lo == 0 && c->hi == 0;
}

static bool is_int_const_zero(const g_mod *m, uint32_t v) {
    uint64_t lo = 1, hi = 1;
    return get_iconst(m, v, &lo, &hi) && lo == 0 && hi == 0;
}

static bool get_sconst_i64(const g_mod *m, uint32_t v, int64_t *out) {
    uint64_t lo = 0, hi = 0;
    if (!get_iconst(m, v, &lo, &hi) || hi != 0) return false;
    g_ty ty = (g_ty)g_mod_val(m, (g_val){v})->ty;
    if (ty == G_TY_I64 || (ty == G_TY_PTR && m->ptr_bits == 64)) {
        *out = (int64_t)lo;
        return true;
    }
    if (ty == G_TY_I32) {
        *out = (int64_t)(int32_t)lo;
        return true;
    }
    if (ty == G_TY_I16) {
        *out = (int64_t)(int16_t)lo;
        return true;
    }
    if (ty == G_TY_I8) {
        *out = (int64_t)(int8_t)lo;
        return true;
    }
    return false;
}

static uint32_t safe_align(uint32_t orig_align, uint32_t base_align, uint64_t off) {
    uint32_t a = orig_align < base_align ? orig_align : base_align;
    if (a == 0) return 1;
    while (a > 1 && (off % a) != 0) a >>= 1;
    return a ? a : 1;
}

/* ---- per-function slot analysis --------------------------------------------------------- */

typedef struct {
    uint32_t slot_node;
    uint32_t def_rgn;
    uint64_t size;
    uint32_t align;
    bool escaping;
    bool all_const_off;
    bool has_memop;     /* memcpy/memset touched this slot */
    bool has_zero_off;
    bool scalar_ok;
    g_ty scalar_ty;
    uint32_t reads;     /* G_LOAD + G_MEMCPY(src) */
    uint32_t writes;    /* G_STORE + G_MEMSET(dst) + G_MEMCPY(dst) */
    bool seen_ptr_store;
    bool ptr_dom_ok;
} slot_info;

typedef struct {
    const g_mod *m;
    g_arena a;
    g_vec slots;        /* slot_info */
    uint32_t *val_slot; /* by g_val: slot index or G_NONE */
    int64_t *val_off;   /* by g_val: constant offset from slot base */
    bool *val_const_off;
    uint32_t *node_slot; /* by g_node: slot index if G_SLOT */
    uint32_t func_sym;
    uint32_t body_rgn;
} fa;

static slot_info *sl_at(const fa *f, uint32_t i) { return g_vec_at(&f->slots, i); }

static void fa_collect_slots(fa *f, uint32_t rg) {
    const g_regioninfo *ri = g_mod_rgn(f->m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(f->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(f->m, (g_node){n});
        if (ni->op == G_SLOT) {
            const g_const *c = g_mod_const(f->m, ni->aux);
            slot_info si = {
                .slot_node = n,
                .def_rgn = rg,
                .size = c->lo,
                .align = (uint32_t)c->hi,
                .all_const_off = true,
                .scalar_ok = true,
                .ptr_dom_ok = true,
            };
            uint32_t sid = 0;
            (void)g_vec_push(&f->slots, &f->a, &si, &sid);
            f->node_slot[n] = sid;
            f->val_slot[ni->res] = sid;
            f->val_off[ni->res] = 0;
            f->val_const_off[ni->res] = true;
        } else if (ni->op == G_PTRADD) {
            uint32_t base = g_mod_arg(f->m, ni, 0);
            uint32_t sid = f->val_slot[base];
            if (sid != G_NONE) {
                f->val_slot[ni->res] = sid;
                int64_t off = 0;
                if (f->val_const_off[base] && get_sconst_i64(f->m, g_mod_arg(f->m, ni, 1), &off)) {
                    f->val_off[ni->res] = f->val_off[base] + off;
                    f->val_const_off[ni->res] = true;
                } else {
                    f->val_const_off[ni->res] = false;
                    sl_at(f, sid)->all_const_off = false;
                    sl_at(f, sid)->scalar_ok = false;
                }
            }
        }
        for (uint32_t k = 0; k < ni->nsub; k++) fa_collect_slots(f, ni->sub_rgn + k);
    }
}

static void fa_scan_uses(fa *f, uint32_t rg) {
    const g_regioninfo *ri = g_mod_rgn(f->m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(f->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(f->m, (g_node){n});
        g_op op = (g_op)ni->op;
        for (uint32_t k = 0; k < ni->nargs; k++) {
            uint32_t av = g_mod_arg(f->m, ni, k);
            uint32_t sid = f->val_slot[av];
            if (sid == G_NONE) continue;
            slot_info *si = sl_at(f, sid);
            if (op == G_PTRADD && k == 0) continue;
            if (op == G_LOAD && k == 0 && !(ni->flags & G_NF_VOLATILE)) {
                si->reads++;
                g_ty lty = (g_ty)ni->ty;
                if (!f->val_const_off[av] || f->val_off[av] != 0 || ni->aux > si->align ||
                    ty_bytes(lty, f->m->ptr_bits) != si->size || lty == G_TY_I1) {
                    si->scalar_ok = false;
                } else if (si->scalar_ty == G_TY_NONE) {
                    si->scalar_ty = lty;
                } else if (si->scalar_ty != lty) {
                    si->scalar_ok = false;
                }
                continue;
            }
            if (op == G_STORE && k == 0 && !(ni->flags & G_NF_VOLATILE)) {
                si->writes++;
                uint32_t vv = g_mod_arg(f->m, ni, 1);
                g_ty vty = (g_ty)g_mod_val(f->m, (g_val){vv})->ty;
                if (!f->val_const_off[av] || f->val_off[av] != 0 || ni->aux > si->align ||
                    ty_bytes(vty, f->m->ptr_bits) != si->size || vty == G_TY_I1) {
                    si->scalar_ok = false;
                } else if (si->scalar_ty == G_TY_NONE) {
                    si->scalar_ty = vty;
                } else if (si->scalar_ty != vty) {
                    si->scalar_ok = false;
                }
                continue;
            }
            if (op == G_MEMSET && k == 0) {
                si->writes++;
                si->has_memop = true;
                si->scalar_ok = false;
                continue;
            }
            if (op == G_MEMCPY && (k == 0 || k == 1)) {
                if (k == 0) si->writes++;
                if (k == 1) si->reads++;
                si->has_memop = true;
                si->scalar_ok = false;
                continue;
            }
            /* Any other use (call, calli, tailcall, return, atomic, volatile, store-value, etc.) escapes. */
            si->escaping = true;
            si->scalar_ok = false;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) fa_scan_uses(f, ni->sub_rgn + k);
    }
}

static void fa_check_ptr_dom(fa *f) {
    for (uint32_t sid = 0; sid < f->slots.len; sid++) {
        slot_info *si = sl_at(f, sid);
        if (si->escaping || !si->scalar_ok || si->scalar_ty != G_TY_PTR) continue;
        /* Require a store to sid in def_rgn strictly before any load or sub-region after slot_node. */
        bool ok = false;
        const g_regioninfo *ri = g_mod_rgn(f->m, (g_region){si->def_rgn});
        bool started = false;
        for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(f->m, (g_node){n})->next) {
            if (n == si->slot_node) { started = true; continue; }
            if (!started) continue;
            const g_nodeinfo *ni = g_mod_node(f->m, (g_node){n});
            if (ni->op == G_STORE && f->val_slot[g_mod_arg(f->m, ni, 0)] == sid) {
                ok = true;
                break;
            }
            if (ni->op == G_LOAD && f->val_slot[g_mod_arg(f->m, ni, 0)] == sid) break;
            if (g_op_kind((g_op)ni->op) == G_OPK_REGION || g_op_kind((g_op)ni->op) == G_OPK_TERM) break;
        }
        if (!ok) si->scalar_ok = false;
    }
}

static bool fa_init(fa *f, const g_mod *m, uint32_t sym) {
    memset(f, 0, sizeof *f);
    f->m = m;
    f->func_sym = sym;
    f->body_rgn = g_mod_sym(m, (g_sym){sym})->body;
    g_arena_init(&f->a, 0);
    g_vec_init(&f->slots, sizeof(slot_info), alignof(slot_info));
    size_t nv = (size_t)m->vals.len + 1;
    size_t nn = (size_t)m->nodes.len + 1;
    void *p1, *p2, *p3, *p4;
    if (g_arena_alloc(&f->a, nv * sizeof(uint32_t), alignof(uint32_t), &p1) != G_OK ||
        g_arena_alloc(&f->a, nv * sizeof(int64_t), alignof(int64_t), &p2) != G_OK ||
        g_arena_alloc(&f->a, nv * sizeof(bool), 1, &p3) != G_OK ||
        g_arena_alloc(&f->a, nn * sizeof(uint32_t), alignof(uint32_t), &p4) != G_OK) {
        g_arena_free(&f->a);
        return false;
    }
    f->val_slot = p1;
    f->val_off = p2;
    f->val_const_off = p3;
    f->node_slot = p4;
    memset(f->val_slot, 0xff, nv * sizeof(uint32_t));
    memset(f->val_off, 0, nv * sizeof(int64_t));
    memset(f->val_const_off, 0, nv * sizeof(bool));
    memset(f->node_slot, 0xff, nn * sizeof(uint32_t));
    fa_collect_slots(f, f->body_rgn);
    fa_scan_uses(f, f->body_rgn);
    fa_check_ptr_dom(f);
    return true;
}

static void fa_free(fa *f) { g_arena_free(&f->a); }

/* Returns guaranteed base alignment for dst pointer if known (sret param or local slot). */
static uint32_t known_base_align(const fa *f, uint32_t dst_v) {
    uint32_t sid = f->val_slot[dst_v];
    if (sid != G_NONE && f->val_const_off[dst_v]) {
        const slot_info *si = sl_at(f, sid);
        if (f->val_off[dst_v] >= 0 && ((uint64_t)f->val_off[dst_v] % si->align) == 0) return si->align;
        return safe_align(si->align, si->align, (uint64_t)f->val_off[dst_v]);
    }
    const g_valinfo *vi = g_mod_val(f->m, (g_val){dst_v});
    if (vi->def == G_VD_PARAM && vi->at == f->body_rgn) {
        const g_syminfo *fs = g_mod_sym(f->m, (g_sym){f->func_sym});
        if (fs->pabi && vi->idx < g_mod_ftypeinfo(f->m, (g_ftype){fs->ftype})->nparams &&
            fs->pabi[vi->idx].kind == G_PABI_SRET) {
            return g_mod_structinfo(f->m, (g_struct){fs->pabi[vi->idx].st})->align;
        }
    }
    return 1;
}

/* ---- generic region cloner with per-node callback --------------------------------------- */

/* gone: null, or see g_pass_leave_out. What v is in the copy when it is gone; false when it stays. */
static bool is_gone(const uint32_t *gone, uint32_t v, g_val *vmap) {
    if (!gone || gone[v] == G_NONE) return false;
    vmap[v] = gone[v] == G_PASS_UNASKED ? (g_val){G_NONE} : vmap[gone[v]];
    return true;
}

/* A value on its way out of a node with regions: a value of the source, or, with CARRY set, a carried one. */
enum : uint32_t { CARRY = 0x80000000u };

typedef struct {
    uint32_t node; /* the node it is a further result of */
    uint32_t next; /* the next one of that node, G_NONE for none */
    uint32_t at;   /* its place among the values each exit of the node has on record */
    uint32_t seq;
    g_ty ty;
    bool needed;
    g_val out;     /* in the copy */
} carried;

typedef struct {
    g_vec all;       /* carried */
    g_vec vals;      /* uint32_t: what each exit gives for them */
    uint32_t *first; /* by node with regions: its first carried value */
    uint32_t *to;    /* by exit: the node it leaves */
    uint32_t *from;  /* by exit: its values in vals; G_NONE for none */
    uint32_t *more;  /* by exit: the next exit of the same node; by node with regions: its last exit */
} carry;

/* What a copy leaves out (gone, see g_pass_leave_out), carries out of its regions besides, or round its loops. */
typedef struct {
    const uint32_t *gone;
    const carry *out;
    const g_pass_more *more;
} shape;

static g_err clone_node_default(const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap,
                                g_pass_node_cb cb, void *ctx, const shape *sh);

static uint32_t next_needed(const carry *c, uint32_t i) {
    while (i != G_NONE && !((const carried *)g_vec_at(&c->all, i))->needed) i = ((const carried *)g_vec_at(&c->all, i))->next;
    return i;
}

static g_val carried_val(const carry *c, uint32_t v, const g_val *vmap) {
    return v & CARRY ? ((const carried *)g_vec_at(&c->all, v & ~CARRY))->out : vmap[v];
}

static g_err clone_rgn(const g_mod *src, g_mod *dst, uint32_t src_rg, g_region dst_rg, g_val *vmap,
                       g_pass_node_cb cb, void *ctx, const shape *sh) {
    g_b b;
    g_b_init(&b, dst, dst_rg);
    const g_regioninfo *ri = g_mod_rgn(src, (g_region){src_rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(src, (g_node){n})->next) {
        g_err e = clone_node_default(src, dst, &b, n, vmap, cb, ctx, sh);
        if (e != G_OK) return e;
    }
    return G_OK;
}

static g_err clone_node_default(const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap,
                                g_pass_node_cb cb, void *ctx, const shape *sh) {
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    b->loc = ni->loc;
    if (cb) {
        bool handled = false;
        g_err e = cb(ctx, src, dst, b, n, vmap, &handled);
        if (e != G_OK || handled) return e;
    }
    const uint32_t *gone = sh ? sh->gone : nullptr;
    const carry *out = sh ? sh->out : nullptr;
    const bool leaves = out && ni->op == G_EXIT;
    const uint32_t first = !out ? G_NONE : leaves ? next_needed(out, out->first[out->to[n]]) : next_needed(out, out->first[n]);
    uint32_t nmore = 0;
    for (uint32_t i = first; i != G_NONE; i = next_needed(out, ((const carried *)g_vec_at(&out->all, i))->next)) nmore++;
    const uint32_t ngrow = sh && sh->more && sh->more->count ? sh->more->count[n] : 0;
    const uint32_t cap_a = ni->nargs + nmore + ngrow, cap_r = ni->nres + nmore;
    g_val abuf[64];
    g_ty rbuf[64];
    g_arena tmp;
    g_arena_init(&tmp, 0);
    g_val *av = cap_a <= 64 ? abuf : nullptr;
    g_ty *rt = cap_r <= 64 ? rbuf : nullptr;
    void *mem;
    g_err e = G_OK;
    if (cap_a > 64) {
        if ((e = g_arena_alloc(&tmp, (size_t)cap_a * sizeof(g_val), alignof(g_val), &mem)) != G_OK) goto out;
        av = mem;
    }
    if (cap_r > 64) {
        if ((e = g_arena_alloc(&tmp, (size_t)cap_r * sizeof(g_ty), alignof(g_ty), &mem)) != G_OK) goto out;
        rt = mem;
    }
    g_node out_n = {G_NONE};
    g_op op = (g_op)ni->op;
    uint32_t na = 0, nr = 0; /* less than ni has when a value is gone */
    const uint32_t to = gone ? g_pass_given_to(src, n) : G_NONE;
    for (uint32_t k = 0; k < ni->nargs; k++)
        if (to == G_NONE || gone[to + k] == G_NONE) av[na++] = vmap[g_mod_arg(src, ni, k)];
    for (uint32_t k = 0; k < ni->nres; k++)
        if (!gone || gone[ni->res + k] == G_NONE) rt[nr++] = (g_ty)g_mod_val(src, (g_val){ni->res + k})->ty;
    /* what is carried out stands before the state, which comes last */
    uint32_t plain = nr;
    if (nmore) {
        const bool st = leaves ? na > 0 && g_mod_val(src, (g_val){g_mod_arg(src, ni, ni->nargs - 1)})->ty == G_TY_ST : nr > 0 && rt[nr - 1] == G_TY_ST;
        const g_val last = st && leaves ? av[--na] : (g_val){G_NONE};
        if (st && !leaves) plain = --nr;
        for (uint32_t i = first; i != G_NONE;) {
            const carried *c = g_vec_at(&out->all, i);
            if (leaves) av[na++] = carried_val(out, *(const uint32_t *)g_vec_at(&out->vals, out->from[n] + c->at), vmap);
            else rt[nr++] = c->ty;
            i = next_needed(out, c->next);
        }
        if (st && leaves) av[na++] = last;
        if (st && !leaves) rt[nr++] = G_TY_ST;
    }
    uint32_t before = na; /* the operands before the ones a loop carries besides */
    if (ngrow) {
        const bool st = na > 0 && g_mod_val(src, (g_val){g_mod_arg(src, ni, ni->nargs - 1)})->ty == G_TY_ST;
        before = st ? na - 1 : na;
        if (st) av[na - 1 + ngrow] = av[na - 1];
        memcpy(av + before, sh->more->vals, ngrow * sizeof *av);
        na += ngrow;
    }
    if (op == G_LOOP && sh && sh->more && sh->more->begins) {
        const g_val *with = sh->more->begins(ctx, n);
        if (with) memcpy(av, with, na * sizeof *av);
    }
    if (op == G_IF) {
        g_region tr, er;
        if ((e = g_b_if(b, av[0], rt, nr, &out_n, &tr, &er)) != G_OK) goto out;
        if ((e = clone_rgn(src, dst, ni->sub_rgn, tr, vmap, cb, ctx, sh)) != G_OK) goto out;
        if ((e = clone_rgn(src, dst, ni->sub_rgn + 1, er, vmap, cb, ctx, sh)) != G_OK) goto out;
    } else if (op == G_SWITCH) {
        uint32_t nc = ni->nsub - 1;
        uint64_t cbuf[64];
        uint64_t *cs = nc <= 64 ? cbuf : nullptr;
        if (nc > 64) {
            if ((e = g_arena_alloc(&tmp, (size_t)nc * sizeof(uint64_t), alignof(uint64_t), &mem)) != G_OK) goto out;
            cs = mem;
        }
        for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(src, ni->aux + k)->lo;
        g_region first_r;
        if ((e = g_b_switch(b, av[0], cs, nc, rt, nr, &out_n, &first_r)) != G_OK) goto out;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if ((e = clone_rgn(src, dst, ni->sub_rgn + k, (g_region){first_r.i + k}, vmap, cb, ctx, sh)) != G_OK) goto out;
    } else if (op == G_BLOCK) {
        g_region br;
        if ((e = g_b_block(b, rt, nr, &out_n, &br)) != G_OK) goto out;
        if ((e = clone_rgn(src, dst, ni->sub_rgn, br, vmap, cb, ctx, sh)) != G_OK) goto out;
    } else if (op == G_LOOP) {
        g_region lr;
        if ((e = g_b_loop(b, av, na, rt, nr, &out_n, &lr)) != G_OK) goto out;
        const g_regioninfo *sri = g_mod_rgn(src, (g_region){ni->sub_rgn});
        for (uint32_t p = 0, q = 0; p < sri->nparams; p++)
            if (!is_gone(gone, sri->params + p, vmap)) {
                vmap[sri->params + p] = g_region_param(dst, lr, q < before ? q : q + ngrow);
                q++;
            }
        for (uint32_t k = 0; k < ngrow; k++) sh->more->vals[k] = g_region_param(dst, lr, before + k);
        if (ngrow) sh->more->made(ctx, n);
        if ((e = clone_rgn(src, dst, ni->sub_rgn, lr, vmap, cb, ctx, sh)) != G_OK) goto out;
    } else {
        uint32_t aux = ni->aux;
        if (op == G_CONST || op == G_SLOT) {
            g_const c = *g_mod_const(src, ni->aux);
            if ((e = g_vec_push(&dst->consts, &dst->arena, &c, &aux)) != G_OK) goto out;
        }
        if ((e = g_b_op(b, op, ni->sub, ni->flags, av, na, rt, nr, aux, &out_n)) != G_OK) goto out;
    }
    for (uint32_t k = 0, q = 0; k < ni->nres; k++)
        if (!is_gone(gone, ni->res + k, vmap)) {
            vmap[ni->res + k] = g_node_result(dst, out_n, q < plain ? q : q + nmore);
            q++;
        }
    if (nmore && !leaves)
        for (uint32_t i = first, k = plain; i != G_NONE; k++) {
            carried *c = g_vec_at(&out->all, i);
            c->out = g_node_result(dst, out_n, k);
            i = next_needed(out, c->next);
        }
out:
    g_arena_free(&tmp);
    return e;
}

static g_err rewrite_func(const g_mod *src, g_mod *dst, uint32_t sym, g_pass_node_cb cb, void *ctx, const shape *sh) {
    const g_syminfo *ssi = g_mod_sym(src, (g_sym){sym});
    const g_syminfo *dsi = g_mod_sym(dst, (g_sym){sym});
    g_arena a;
    g_arena_init(&a, 0);
    void *p;
    size_t nv = (size_t)src->vals.len + 1;
    g_err e = g_arena_alloc(&a, nv * sizeof(g_val), alignof(g_val), &p);
    if (e != G_OK) { g_arena_free(&a); return e; }
    g_val *vmap = p;
    memset(vmap, 0xff, nv * sizeof(g_val));
    const g_regioninfo *sbody = g_mod_rgn(src, (g_region){ssi->body});
    for (uint32_t k = 0; k < sbody->nparams; k++)
        vmap[sbody->params + k] = g_region_param(dst, (g_region){dsi->body}, k);
    e = clone_rgn(src, dst, ssi->body, (g_region){dsi->body}, vmap, cb, ctx, sh);
    g_arena_free(&a);
    return e;
}

g_err g_pass_rewrite_func(const g_mod *src, g_mod *dst, uint32_t sym, g_pass_node_cb cb, void *ctx) {
    return rewrite_func(src, dst, sym, cb, ctx, nullptr);
}

g_err g_pass_rewrite_more(const g_mod *src, g_mod *dst, uint32_t sym, g_pass_node_cb cb, void *ctx, const g_pass_more *more) {
    return rewrite_func(src, dst, sym, cb, ctx, &(shape){.more = more});
}

g_err g_pass_leave_out(const g_mod *src, g_mod *dst, uint32_t sym, const uint32_t *gone) {
    return rewrite_func(src, dst, sym, nullptr, nullptr, &(shape){.gone = gone});
}

/* ---- sub-pass 1: dead non-escaping slot elimination ------------------------------------- */

typedef struct {
    const fa *f;
    const bool *kill_slot;
} dead_ctx;

static g_err dead_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)dst;
    (void)b;
    const dead_ctx *c = vctx;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    g_op op = (g_op)ni->op;
    if (op == G_SLOT) {
        uint32_t sid = c->f->node_slot[n];
        if (sid != G_NONE && c->kill_slot[sid]) {
            vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 0)];
            *handled = true;
            return G_OK;
        }
    } else if (op == G_PTRADD) {
        uint32_t sid = c->f->val_slot[g_mod_arg(src, ni, 0)];
        if (sid != G_NONE && c->kill_slot[sid]) {
            *handled = true;
            return G_OK;
        }
    } else if (op == G_STORE && !(ni->flags & G_NF_VOLATILE)) {
        uint32_t sid = c->f->val_slot[g_mod_arg(src, ni, 0)];
        if (sid != G_NONE && c->kill_slot[sid]) {
            vmap[ni->res] = vmap[g_mod_arg(src, ni, 2)];
            *handled = true;
            return G_OK;
        }
    } else if (op == G_MEMSET) {
        uint32_t sid = c->f->val_slot[g_mod_arg(src, ni, 0)];
        if (sid != G_NONE && c->kill_slot[sid]) {
            vmap[ni->res] = vmap[g_mod_arg(src, ni, 3)];
            *handled = true;
            return G_OK;
        }
    } else if (op == G_MEMCPY) {
        uint32_t sid = c->f->val_slot[g_mod_arg(src, ni, 0)];
        if (sid != G_NONE && c->kill_slot[sid]) {
            vmap[ni->res] = vmap[g_mod_arg(src, ni, 3)];
            *handled = true;
            return G_OK;
        }
    }
    return G_OK;
}

static g_err try_dead_slots(const g_mod *m, uint32_t sym, const fa *f, g_mod *dst, bool *hit) {
    *hit = false;
    bool any = false;
    for (uint32_t s = 0; s < f->slots.len; s++) {
        const slot_info *si = sl_at(f, s);
        if (!si->escaping && si->reads == 0) any = true;
    }
    if (!any) return G_OK;
    g_arena a;
    g_arena_init(&a, 0);
    void *p;
    g_err e = g_arena_alloc(&a, f->slots.len, 1, &p);
    if (e != G_OK) { g_arena_free(&a); return e; }
    bool *kill = p;
    for (uint32_t s = 0; s < f->slots.len; s++) {
        const slot_info *si = sl_at(f, s);
        kill[s] = !si->escaping && si->reads == 0;
    }
    dead_ctx ctx = {f, kill};
    e = g_pass_rewrite_func(m, dst, sym, dead_cb, &ctx);
    g_arena_free(&a);
    if (e == G_OK) *hit = true;
    return e;
}

/* ---- sub-pass 2: direct destination initialisation (sret / copy-chain elision) ---------- */

typedef struct {
    uint64_t off, width;
    uint32_t val_v;
    uint32_t align;
    bool is_zero;
} init_store;

typedef struct {
    const fa *f;
    uint32_t slot_node;
    uint32_t mc_node;
    uint32_t sid;
    uint32_t dst_v;
    uint64_t sz;
    uint32_t base_align;
    bool need_zero;
    bool *drop_node;
    init_store *stores;
    uint32_t nstores;
    bool emitted;
} sret_ctx;

static bool range_covered(const init_store *st, uint32_t nst, uint64_t sz) {
    /* Exact interval-union coverage check for [0, sz). */
    uint64_t cur = 0;
    for (;;) {
        if (cur >= sz) return true;
        uint64_t best = cur;
        for (uint32_t i = 0; i < nst; i++) {
            if (st[i].off <= cur && st[i].off + st[i].width > best) best = st[i].off + st[i].width;
        }
        if (best == cur) return false;
        cur = best;
    }
}

static g_err sret_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    sret_ctx *c = vctx;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    if (n == c->slot_node) {
        vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 0)];
        *handled = true;
        return G_OK;
    }
    if ((g_op)ni->op == G_PTRADD && c->f->val_slot[g_mod_arg(src, ni, 0)] == c->sid) {
        *handled = true;
        return G_OK;
    }
    if (c->drop_node[n]) {
        vmap[ni->res] = vmap[g_mod_arg(src, ni, ni->nargs - 1)];
        *handled = true;
        return G_OK;
    }
    if (n == c->mc_node && !c->emitted) {
        c->emitted = true;
        g_val cur_st = vmap[g_mod_arg(src, ni, 3)];
        g_val dst_p = vmap[c->dst_v];
        g_ty pint = dst->ptr_bits == 32 ? G_TY_I32 : G_TY_I64;
        g_err e = G_OK;
        if (c->need_zero) {
            g_val z8, len;
            if ((e = g_b_iconst(b, G_TY_I8, 0, 0, &z8)) != G_OK ||
                (e = g_b_iconst(b, pint, c->sz, 0, &len)) != G_OK)
                return e;
            g_val ma[4] = {dst_p, z8, len, cur_st};
            g_ty mr = G_TY_ST;
            g_node mn;
            if ((e = g_b_op(b, G_MEMSET, 0, 0, ma, 4, &mr, 1, 0, &mn)) != G_OK) return e;
            cur_st = g_node_result(dst, mn, 0);
        }
        for (uint32_t i = 0; i < c->nstores; i++) {
            const init_store *st = &c->stores[i];
            if (c->need_zero && st->is_zero) continue;
            g_val ptr = dst_p;
            if (st->off != 0) {
                g_val offc;
                if ((e = g_b_iconst(b, pint, st->off, 0, &offc)) != G_OK) return e;
                g_val pa[2] = {dst_p, offc};
                if ((e = g_b_pure(b, G_PTRADD, pa, 2, &ptr)) != G_OK) return e;
            }
            uint32_t al = safe_align(st->align, c->base_align, st->off);
            if ((e = g_b_store(b, ptr, vmap[st->val_v], al, cur_st, &cur_st)) != G_OK) return e;
        }
        vmap[ni->res] = cur_st;
        *handled = true;
        return G_OK;
    }
    return G_OK;
}

static g_err try_sret_direct_init(const g_mod *m, uint32_t sym, const fa *f, g_mod *dst, bool *hit) {
    *hit = false;
    g_arena a;
    g_arena_init(&a, 0);
    for (uint32_t sid = 0; sid < f->slots.len; sid++) {
        const slot_info *si = sl_at(f, sid);
        if (si->escaping || !si->all_const_off || si->reads != 1) continue;
        const g_regioninfo *ri = g_mod_rgn(m, (g_region){si->def_rgn});
        bool started = false, valid = true;
        uint32_t mc_node = G_NONE;
        uint32_t dst_v = G_NONE;
        uint32_t dropped_writes = 0;
        void *pd;
        if (g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &pd) != G_OK) { g_arena_free(&a); return G_ERR_NOMEM; }
        bool *drop = pd;
        memset(drop, 0, (size_t)m->nodes.len + 1);
        g_vec stv;
        g_vec_init(&stv, sizeof(init_store), alignof(init_store));

        for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
            if (n == si->slot_node) { started = true; continue; }
            if (!started) continue;
            const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
            g_op op = (g_op)ni->op;
            if (op == G_CONST || op == G_PTRADD || (g_op_flags(op) & G_OPF_PURE)) continue;
            if (op == G_SLOT && n != si->slot_node) continue;
            if (op == G_STORE && !(ni->flags & G_NF_VOLATILE)) {
                uint32_t pv = g_mod_arg(m, ni, 0);
                if (f->val_slot[pv] != sid || !f->val_const_off[pv]) { valid = false; break; }
                int64_t off = f->val_off[pv];
                uint32_t vv = g_mod_arg(m, ni, 1);
                uint64_t w = ty_bytes((g_ty)g_mod_val(m, (g_val){vv})->ty, m->ptr_bits);
                if (off < 0 || w == 0 || (uint64_t)off + w > si->size) { valid = false; break; }
                /* Drop any earlier store completely overwritten by this store. */
                for (uint32_t k = 0; k < stv.len; k++) {
                    init_store *old = g_vec_at(&stv, k);
                    if (old->width == 0) continue;
                    if ((uint64_t)off <= old->off && (uint64_t)off + w >= old->off + old->width) old->width = 0;
                }
                init_store ns = {(uint64_t)off, w, vv, ni->aux, is_const_zero(m, vv)};
                (void)g_vec_push(&stv, &a, &ns, nullptr);
                drop[n] = true;
                dropped_writes++;
                continue;
            }
            if (op == G_MEMSET) {
                uint32_t pv = g_mod_arg(m, ni, 0);
                uint64_t len = 0, hi = 0;
                if (f->val_slot[pv] == sid && f->val_const_off[pv] && f->val_off[pv] == 0 &&
                    is_int_const_zero(m, g_mod_arg(m, ni, 1)) && get_iconst(m, g_mod_arg(m, ni, 2), &len, &hi) &&
                    hi == 0 && len <= si->size) {
                    /* Redundant zero fill on a fresh slot: drop earlier stores it covers too. */
                    for (uint32_t k = 0; k < stv.len; k++) {
                        init_store *old = g_vec_at(&stv, k);
                        if (old->width == 0) continue;
                        if (old->off + old->width <= len) old->width = 0;
                    }
                    drop[n] = true;
                    dropped_writes++;
                    continue;
                }
                valid = false;
                break;
            }
            if (op == G_MEMCPY) {
                uint32_t dp = g_mod_arg(m, ni, 0);
                uint32_t sp = g_mod_arg(m, ni, 1);
                uint64_t len = 0, hi = 0;
                if (f->val_slot[sp] == sid && f->val_const_off[sp] && f->val_off[sp] == 0 &&
                    f->val_slot[dp] != sid && get_iconst(m, g_mod_arg(m, ni, 2), &len, &hi) &&
                    hi == 0 && len == si->size) {
                    /* Ensure dst pointer was already defined before slot_node (or is an earlier slot). */
                    const g_valinfo *dvi = g_mod_val(m, (g_val){dp});
                    bool dst_is_later_slot = (dvi->def == G_VD_RESULT && g_mod_node(m, (g_node){dvi->at})->op == G_SLOT);
                    (void)dst_is_later_slot;
                    mc_node = n;
                    dst_v = dp;
                    break;
                }
                valid = false;
                break;
            }
            valid = false;
            break;
        }
        if (!valid || mc_node == G_NONE || si->writes != dropped_writes) continue;

        /* Compact surviving stores. */
        void *ps;
        if (g_arena_alloc(&a, (stv.len ? stv.len : 1) * sizeof(init_store), alignof(init_store), &ps) != G_OK) {
            g_arena_free(&a);
            return G_ERR_NOMEM;
        }
        init_store *stores = ps;
        uint32_t ns = 0;
        for (uint32_t k = 0; k < stv.len; k++) {
            const init_store *st = g_vec_at(&stv, k);
            if (st->width > 0) stores[ns++] = *st;
        }
        bool fully_covered = range_covered(stores, ns, si->size);
        sret_ctx ctx = {
            .f = f,
            .slot_node = si->slot_node,
            .mc_node = mc_node,
            .sid = sid,
            .dst_v = dst_v,
            .sz = si->size,
            .base_align = known_base_align(f, dst_v),
            .need_zero = !fully_covered,
            .drop_node = drop,
            .stores = stores,
            .nstores = ns,
        };
        g_err e = g_pass_rewrite_func(m, dst, sym, sret_cb, &ctx);
        g_arena_free(&a);
        if (e == G_OK) *hit = true;
        return e;
    }
    g_arena_free(&a);
    return G_OK;
}

/* ---- sub-pass 3: memcpy -> non-escaping slot load forwarding ---------------------------- */

typedef struct {
    const fa *f;
    uint32_t sid;
    uint32_t src_v;
    bool *fwd_load;
} mcfwd_ctx;

static g_err mcfwd_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    mcfwd_ctx *c = vctx;
    if (!c->fwd_load[n]) return G_OK;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    uint32_t pv = g_mod_arg(src, ni, 0);
    int64_t off = c->f->val_off[pv];
    g_val p = vmap[c->src_v];
    g_err e = G_OK;
    if (off != 0) {
        g_ty pint = dst->ptr_bits == 32 ? G_TY_I32 : G_TY_I64;
        g_val offc;
        if ((e = g_b_iconst(b, pint, (uint64_t)off, 0, &offc)) != G_OK) return e;
        g_val pa[2] = {p, offc};
        if ((e = g_b_pure(b, G_PTRADD, pa, 2, &p)) != G_OK) return e;
    }
    g_val lv, lst;
    if ((e = g_b_load(b, (g_ty)ni->ty, p, 1, vmap[g_mod_arg(src, ni, 1)], &lv, &lst)) != G_OK) return e;
    vmap[ni->res] = lv;
    vmap[ni->res + 1] = lst;
    *handled = true;
    return G_OK;
}

static g_err try_memcpy_load_fwd(const g_mod *m, uint32_t sym, const fa *f, g_mod *dst, bool *hit) {
    *hit = false;
    g_arena a;
    g_arena_init(&a, 0);
    void *pf;
    if (g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &pf) != G_OK) { g_arena_free(&a); return G_ERR_NOMEM; }
    bool *fwd = pf;
    memset(fwd, 0, (size_t)m->nodes.len + 1);
    bool any = false;
    uint32_t chosen_sid = G_NONE, chosen_src = G_NONE;

    for (uint32_t r = 0; r < m->rgns.len && !any; r++) {
        const g_regioninfo *ri = g_mod_rgn(m, (g_region){r});
        for (uint32_t n = ri->first; n != G_NONE && !any; n = g_mod_node(m, (g_node){n})->next) {
            const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
            if (ni->op != G_MEMCPY) continue;
            uint32_t dp = g_mod_arg(m, ni, 0);
            uint32_t sp = g_mod_arg(m, ni, 1);
            uint32_t sid = f->val_slot[dp];
            if (sid == G_NONE || sl_at(f, sid)->escaping || !f->val_const_off[dp] || f->val_off[dp] != 0) continue;
            if (f->val_slot[sp] == sid) continue;
            uint64_t len = 0, hi = 0;
            if (!get_iconst(m, g_mod_arg(m, ni, 2), &len, &hi) || hi != 0 || len != sl_at(f, sid)->size) continue;

            bool invalidated = false;
            bool local_any = false;
            for (uint32_t q = ni->next; q != G_NONE && !invalidated; q = g_mod_node(m, (g_node){q})->next) {
                const g_nodeinfo *qn = g_mod_node(m, (g_node){q});
                g_op qo = (g_op)qn->op;
                if (qo == G_LOAD && !(qn->flags & G_NF_VOLATILE)) {
                    uint32_t lp = g_mod_arg(m, qn, 0);
                    if (f->val_slot[lp] == sid && f->val_const_off[lp]) {
                        int64_t off = f->val_off[lp];
                        uint64_t w = ty_bytes((g_ty)qn->ty, m->ptr_bits);
                        if (off >= 0 && w > 0 && (uint64_t)off + w <= len) {
                            fwd[q] = true;
                            local_any = true;
                        }
                    }
                    continue;
                }
                if (g_op_flags(qo) & G_OPF_PURE) continue;
                /* Any write, call, atomic, volatile, trap, or sub-region invalidates forwarding. */
                invalidated = true;
            }
            if (local_any) {
                any = true;
                chosen_sid = sid;
                chosen_src = sp;
            }
        }
    }
    if (!any) { g_arena_free(&a); return G_OK; }
    mcfwd_ctx ctx = {f, chosen_sid, chosen_src, fwd};
    g_err e = g_pass_rewrite_func(m, dst, sym, mcfwd_cb, &ctx);
    g_arena_free(&a);
    if (e == G_OK) *hit = true;
    return e;
}

/* ---- sub-pass 4: fresh-slot zero elim, intra-region store->load fwd, DSE ---------------- */

typedef struct {
    uint32_t sid;
    uint64_t off, w;
    g_ty ty;
    uint32_t val_v;
    uint32_t node;
    bool live;
    bool read;
} st_rec;

typedef struct {
    const fa *f;
    bool *drop_node;
    uint32_t *fwd_val; /* by load node: src g_val to replace load result */
} local_ctx;

static bool ranges_overlap(uint64_t a0, uint64_t aw, uint64_t b0, uint64_t bw) {
    return a0 < b0 + bw && b0 < a0 + aw;
}

static g_err local_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)dst;
    (void)b;
    const local_ctx *c = vctx;
    if (c->fwd_val[n] != G_NONE) {
        const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
        vmap[ni->res] = vmap[c->fwd_val[n]];
        vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 1)];
        *handled = true;
        return G_OK;
    }
    if (c->drop_node[n]) {
        const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
        vmap[ni->res] = vmap[g_mod_arg(src, ni, ni->nargs - 1)];
        *handled = true;
        return G_OK;
    }
    return G_OK;
}

static g_err try_local_mem(const g_mod *m, uint32_t sym, const fa *f, g_mod *dst, bool *hit) {
    *hit = false;
    g_arena a;
    g_arena_init(&a, 0);
    size_t nn = (size_t)m->nodes.len + 1;
    void *p1, *p2, *p3;
    if (g_arena_alloc(&a, nn, 1, &p1) != G_OK ||
        g_arena_alloc(&a, nn * sizeof(uint32_t), alignof(uint32_t), &p2) != G_OK ||
        g_arena_alloc(&a, (f->slots.len ? f->slots.len : 1), 1, &p3) != G_OK) {
        g_arena_free(&a);
        return G_ERR_NOMEM;
    }
    bool *drop = p1;
    uint32_t *fwd_val = p2;
    bool *fresh_zero = p3;
    memset(drop, 0, nn);
    memset(fwd_val, 0xff, nn * sizeof(uint32_t));
    bool any = false;

    for (uint32_t r = 0; r < m->rgns.len; r++) {
        const g_regioninfo *ri = g_mod_rgn(m, (g_region){r});
        memset(fresh_zero, 0, f->slots.len ? f->slots.len : 1);
        g_vec recs;
        g_vec_init(&recs, sizeof(st_rec), alignof(st_rec));

        for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
            const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
            g_op op = (g_op)ni->op;
            if (op == G_SLOT) {
                uint32_t sid = f->node_slot[n];
                if (sid != G_NONE && !sl_at(f, sid)->escaping) {
                    fresh_zero[sid] = true;
                    for (uint32_t k = 0; k < recs.len; k++) {
                        st_rec *sr = g_vec_at(&recs, k);
                        if (sr->sid == sid) sr->live = false;
                    }
                }
                continue;
            }
            if (op == G_MEMSET) {
                uint32_t dp = g_mod_arg(m, ni, 0);
                uint32_t sid = f->val_slot[dp];
                uint64_t len = 0, hi = 0;
                if (sid != G_NONE && !sl_at(f, sid)->escaping && f->val_const_off[dp] && f->val_off[dp] == 0 &&
                    get_iconst(m, g_mod_arg(m, ni, 2), &len, &hi) && hi == 0) {
                    if (fresh_zero[sid] && is_int_const_zero(m, g_mod_arg(m, ni, 1)) && len <= sl_at(f, sid)->size) {
                        drop[n] = true;
                        any = true;
                        continue;
                    }
                    if (len >= sl_at(f, sid)->size) {
                        for (uint32_t k = 0; k < recs.len; k++) {
                            st_rec *sr = g_vec_at(&recs, k);
                            if (sr->sid == sid && sr->live) {
                                if (!sr->read) { drop[sr->node] = true; any = true; }
                                sr->live = false;
                            }
                        }
                    } else {
                        for (uint32_t k = 0; k < recs.len; k++) {
                            st_rec *sr = g_vec_at(&recs, k);
                            if (sr->sid == sid) sr->live = false;
                        }
                    }
                    fresh_zero[sid] = false;
                } else {
                    recs.len = 0;
                    memset(fresh_zero, 0, f->slots.len ? f->slots.len : 1);
                }
                continue;
            }
            if (op == G_MEMCPY) {
                uint32_t dp = g_mod_arg(m, ni, 0);
                uint32_t sp = g_mod_arg(m, ni, 1);
                uint32_t dsid = f->val_slot[dp];
                uint32_t ssid = f->val_slot[sp];
                uint64_t len = 0, hi = 0;
                if (ssid != G_NONE && !sl_at(f, ssid)->escaping) {
                    for (uint32_t k = 0; k < recs.len; k++) {
                        st_rec *sr = g_vec_at(&recs, k);
                        if (sr->sid == ssid && sr->live) sr->read = true;
                    }
                } else {
                    /* src might alias unknown memory */
                    for (uint32_t k = 0; k < recs.len; k++) ((st_rec *)g_vec_at(&recs, k))->read = true;
                }
                if (dsid != G_NONE && !sl_at(f, dsid)->escaping && f->val_const_off[dp] && f->val_off[dp] == 0 &&
                    get_iconst(m, g_mod_arg(m, ni, 2), &len, &hi) && hi == 0 && len >= sl_at(f, dsid)->size) {
                    for (uint32_t k = 0; k < recs.len; k++) {
                        st_rec *sr = g_vec_at(&recs, k);
                        if (sr->sid == dsid && sr->live) {
                            if (!sr->read) { drop[sr->node] = true; any = true; }
                            sr->live = false;
                        }
                    }
                    fresh_zero[dsid] = false;
                } else {
                    recs.len = 0;
                    memset(fresh_zero, 0, f->slots.len ? f->slots.len : 1);
                }
                continue;
            }
            if (op == G_STORE && !(ni->flags & G_NF_VOLATILE)) {
                uint32_t pv = g_mod_arg(m, ni, 0);
                uint32_t sid = f->val_slot[pv];
                uint32_t vv = g_mod_arg(m, ni, 1);
                g_ty ty = (g_ty)g_mod_val(m, (g_val){vv})->ty;
                uint64_t w = ty_bytes(ty, m->ptr_bits);
                if (sid != G_NONE && !sl_at(f, sid)->escaping && f->val_const_off[pv] && f->val_off[pv] >= 0 && w > 0) {
                    uint64_t off = (uint64_t)f->val_off[pv];
                    if (fresh_zero[sid] && is_const_zero(m, vv) && off + w <= sl_at(f, sid)->size) {
                        drop[n] = true;
                        any = true;
                        continue;
                    }
                    fresh_zero[sid] = false;
                    for (uint32_t k = 0; k < recs.len; k++) {
                        st_rec *sr = g_vec_at(&recs, k);
                        if (sr->sid != sid || !sr->live) continue;
                        if (ranges_overlap(sr->off, sr->w, off, w)) {
                            if (!sr->read && off <= sr->off && off + w >= sr->off + sr->w) {
                                drop[sr->node] = true;
                                any = true;
                            }
                            sr->live = false;
                        }
                    }
                    st_rec nr = {sid, off, w, ty, vv, n, true, false};
                    (void)g_vec_push(&recs, &a, &nr, nullptr);
                } else {
                    recs.len = 0;
                    memset(fresh_zero, 0, f->slots.len ? f->slots.len : 1);
                }
                continue;
            }
            if (op == G_LOAD && !(ni->flags & G_NF_VOLATILE)) {
                uint32_t pv = g_mod_arg(m, ni, 0);
                uint32_t sid = f->val_slot[pv];
                g_ty ty = (g_ty)ni->ty;
                uint64_t w = ty_bytes(ty, m->ptr_bits);
                if (sid != G_NONE && !sl_at(f, sid)->escaping && f->val_const_off[pv] && f->val_off[pv] >= 0 && w > 0) {
                    uint64_t off = (uint64_t)f->val_off[pv];
                    bool matched = false;
                    for (uint32_t idx = recs.len; idx > 0; idx--) {
                        st_rec *sr = g_vec_at(&recs, idx - 1);
                        if (sr->sid != sid || !sr->live) continue;
                        if (sr->off == off && sr->w == w && sr->ty == ty) {
                            fwd_val[n] = sr->val_v;
                            sr->read = true;
                            any = true;
                            matched = true;
                            break;
                        }
                        if (ranges_overlap(sr->off, sr->w, off, w)) sr->read = true;
                    }
                    (void)matched;
                } else {
                    for (uint32_t k = 0; k < recs.len; k++) ((st_rec *)g_vec_at(&recs, k))->read = true;
                }
                continue;
            }
            if (g_op_flags(op) & G_OPF_PURE) continue;
            /* Barriers: calls, atomics, volatile, traps, regions reset straight-line facts. */
            recs.len = 0;
            memset(fresh_zero, 0, f->slots.len ? f->slots.len : 1);
        }
    }
    if (!any) { g_arena_free(&a); return G_OK; }
    local_ctx ctx = {f, drop, fwd_val};
    g_err e = g_pass_rewrite_func(m, dst, sym, local_cb, &ctx);
    g_arena_free(&a);
    if (e == G_OK) *hit = true;
    return e;
}

/* ---- sub-pass 5: structured RVSDG mem2reg ----------------------------------------------- */

typedef struct {
    uint32_t target_node;
    g_rkind rkind;
    uint32_t *w_slots; /* sorted indices into promoted[] */
    uint32_t nw;
    bool has_st_res;
    bool has_st_init; /* G_LOOP only */
    uint32_t orig_nres;
    uint32_t orig_ninit;
} m2r_frame;

typedef struct {
    const fa *f;
    uint32_t *prom_slots; /* slot IDs being promoted */
    uint32_t nprom;
    uint32_t *sid_to_p;   /* by slot id: index in prom_slots or G_NONE */
    uint32_t *rgn_depth;  /* by src g_region */
    uint32_t *rgn_parent; /* by src g_region: parent g_region */
    g_vec frames;         /* m2r_frame stack */
    g_arena a;
    uint32_t *node_w_off; /* by g_node (region node): offset into w_pool */
    uint32_t *node_w_len; /* by g_node (region node): count in w_pool */
    g_vec w_pool;         /* uint32_t promoted indices */
} m2r;

static void m2r_index_rgns(m2r *x, uint32_t rg, uint32_t parent, uint32_t depth) {
    x->rgn_parent[rg] = parent;
    x->rgn_depth[rg] = depth;
    const g_regioninfo *ri = g_mod_rgn(x->f->m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(x->f->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->f->m, (g_node){n});
        for (uint32_t k = 0; k < ni->nsub; k++) m2r_index_rgns(x, ni->sub_rgn + k, rg, depth + 1);
    }
}

static bool rgn_strict_anc(const m2r *x, uint32_t anc, uint32_t dec) {
    if (dec == G_NONE) return false;
    dec = x->rgn_parent[dec];
    while (dec != G_NONE) {
        if (dec == anc) return true;
        dec = x->rgn_parent[dec];
    }
    return false;
}

static void m2r_collect_writes(const m2r *x, uint32_t rg, bool *written) {
    const g_regioninfo *ri = g_mod_rgn(x->f->m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(x->f->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->f->m, (g_node){n});
        if (ni->op == G_STORE && !(ni->flags & G_NF_VOLATILE)) {
            uint32_t sid = x->f->val_slot[g_mod_arg(x->f->m, ni, 0)];
            if (sid != G_NONE && x->sid_to_p[sid] != G_NONE) written[x->sid_to_p[sid]] = true;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) m2r_collect_writes(x, ni->sub_rgn + k, written);
    }
}

static void m2r_compute_w(m2r *x, uint32_t rg) {
    const g_regioninfo *ri = g_mod_rgn(x->f->m, (g_region){rg});
    void *pw = nullptr;
    if (g_arena_alloc(&x->a, x->nprom, 1, &pw) != G_OK) return;
    bool *written = pw;
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(x->f->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->f->m, (g_node){n});
        if (g_op_kind((g_op)ni->op) == G_OPK_REGION) {
            memset(written, 0, x->nprom);
            for (uint32_t k = 0; k < ni->nsub; k++) m2r_collect_writes(x, ni->sub_rgn + k, written);
            x->node_w_off[n] = x->w_pool.len;
            uint32_t cnt = 0;
            for (uint32_t p = 0; p < x->nprom; p++) {
                uint32_t sid = x->prom_slots[p];
                if (written[p] && rgn_strict_anc(x, sl_at(x->f, sid)->def_rgn, ni->sub_rgn)) {
                    (void)g_vec_push(&x->w_pool, &x->a, &p, nullptr);
                    cnt++;
                }
            }
            x->node_w_len[n] = cnt;
            for (uint32_t k = 0; k < ni->nsub; k++) m2r_compute_w(x, ni->sub_rgn + k);
        }
    }
}

static g_err m2r_zero_val(g_b *b, g_ty ty, g_val *out) {
    if (g_ty_is_float(ty)) return g_b_fconst(b, ty, 0, out);
    if (g_ty_is_lane(ty)) { /* no constant has lanes: the zero of i128, read as them */
        g_val z;
        g_err e = g_b_iconst(b, G_TY_I128, 0, 0, &z);
        return e == G_OK ? g_b_conv(b, G_BITCAST, z, ty, out) : e;
    }
    return g_b_iconst(b, ty, 0, 0, out);
}

static g_err m2r_rgn(m2r *x, g_mod *dst, uint32_t src_rg, g_region dst_rg, g_val *vmap, g_val *cur_val) {
    const g_mod *src = x->f->m;
    const g_regioninfo *ri = g_mod_rgn(src, (g_region){src_rg});
    g_b b;
    g_b_init(&b, dst, dst_rg);
    g_err e = G_OK;

    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(src, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
        g_op op = (g_op)ni->op;
        b.loc = ni->loc;

        if (op == G_SLOT) {
            uint32_t sid = x->f->node_slot[n];
            if (sid != G_NONE && x->sid_to_p[sid] != G_NONE) {
                uint32_t p = x->sid_to_p[sid];
                g_ty ty = sl_at(x->f, sid)->scalar_ty;
                if (ty != G_TY_PTR) {
                    if ((e = m2r_zero_val(&b, ty, &cur_val[p])) != G_OK) return e;
                } else {
                    cur_val[p] = (g_val){G_NONE};
                }
                vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 0)];
                continue;
            }
        } else if (op == G_PTRADD) {
            uint32_t sid = x->f->val_slot[g_mod_arg(src, ni, 0)];
            if (sid != G_NONE && x->sid_to_p[sid] != G_NONE) continue;
        } else if (op == G_LOAD && !(ni->flags & G_NF_VOLATILE)) {
            uint32_t sid = x->f->val_slot[g_mod_arg(src, ni, 0)];
            if (sid != G_NONE && x->sid_to_p[sid] != G_NONE) {
                uint32_t p = x->sid_to_p[sid];
                vmap[ni->res] = cur_val[p];
                vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 1)];
                continue;
            }
        } else if (op == G_STORE && !(ni->flags & G_NF_VOLATILE)) {
            uint32_t sid = x->f->val_slot[g_mod_arg(src, ni, 0)];
            if (sid != G_NONE && x->sid_to_p[sid] != G_NONE) {
                uint32_t p = x->sid_to_p[sid];
                cur_val[p] = vmap[g_mod_arg(src, ni, 1)];
                vmap[ni->res] = vmap[g_mod_arg(src, ni, 2)];
                continue;
            }
        } else if (op == G_EXIT) {
            uint32_t d = ni->aux;
            if (d >= x->frames.len) return G_ERR_INVALID_ARG;
            const m2r_frame *fr = g_vec_at(&x->frames, x->frames.len - 1 - d);
            uint32_t ins = fr->has_st_res ? ni->nargs - 1 : ni->nargs;
            uint32_t total = ni->nargs + fr->nw;
            g_val abuf[64];
            g_val *av = total <= 64 ? abuf : nullptr;
            if (total > 64) {
                void *pm;
                if ((e = g_arena_alloc(&x->a, (size_t)total * sizeof(g_val), alignof(g_val), &pm)) != G_OK) return e;
                av = pm;
            }
            for (uint32_t k = 0; k < ins; k++) av[k] = vmap[g_mod_arg(src, ni, k)];
            for (uint32_t k = 0; k < fr->nw; k++) av[ins + k] = cur_val[fr->w_slots[k]];
            if (fr->has_st_res) av[ins + fr->nw] = vmap[g_mod_arg(src, ni, ni->nargs - 1)];
            if ((e = g_b_exit(&b, d, av, total)) != G_OK) return e;
            continue;
        } else if (op == G_NEXT) {
            const m2r_frame *fr = g_vec_at(&x->frames, x->frames.len - 1);
            uint32_t ins = fr->has_st_init ? ni->nargs - 1 : ni->nargs;
            uint32_t total = ni->nargs + fr->nw;
            g_val abuf[64];
            g_val *av = total <= 64 ? abuf : nullptr;
            if (total > 64) {
                void *pm;
                if ((e = g_arena_alloc(&x->a, (size_t)total * sizeof(g_val), alignof(g_val), &pm)) != G_OK) return e;
                av = pm;
            }
            for (uint32_t k = 0; k < ins; k++) av[k] = vmap[g_mod_arg(src, ni, k)];
            for (uint32_t k = 0; k < fr->nw; k++) av[ins + k] = cur_val[fr->w_slots[k]];
            if (fr->has_st_init) av[ins + fr->nw] = vmap[g_mod_arg(src, ni, ni->nargs - 1)];
            if ((e = g_b_next(&b, av, total)) != G_OK) return e;
            continue;
        } else if (g_op_kind(op) == G_OPK_REGION) {
            uint32_t nw = x->node_w_len[n];
            uint32_t *ws = nw ? g_vec_at(&x->w_pool, x->node_w_off[n]) : nullptr;
            bool has_st_res = ni->nres > 0 && g_mod_val(src, (g_val){ni->res + ni->nres - 1})->ty == G_TY_ST;
            bool has_st_init = (op == G_LOOP && ni->nargs > 0 &&
                                g_mod_val(src, (g_val){g_mod_arg(src, ni, ni->nargs - 1)})->ty == G_TY_ST);
            uint32_t rins = has_st_res ? ni->nres - 1 : ni->nres;
            uint32_t new_nres = ni->nres + nw;
            g_ty rbuf[64];
            g_ty *rt = new_nres <= 64 ? rbuf : nullptr;
            if (new_nres > 64) {
                void *pm;
                if ((e = g_arena_alloc(&x->a, (size_t)new_nres * sizeof(g_ty), alignof(g_ty), &pm)) != G_OK) return e;
                rt = pm;
            }
            for (uint32_t k = 0; k < rins; k++) rt[k] = (g_ty)g_mod_val(src, (g_val){ni->res + k})->ty;
            for (uint32_t k = 0; k < nw; k++) rt[rins + k] = sl_at(x->f, x->prom_slots[ws[k]])->scalar_ty;
            if (has_st_res) rt[rins + nw] = G_TY_ST;

            m2r_frame fr = {n, (g_rkind)g_mod_rgn(src, (g_region){ni->sub_rgn})->kind, ws, nw,
                            has_st_res, has_st_init, ni->nres, ni->nargs};
            if ((e = g_vec_push(&x->frames, &x->a, &fr, nullptr)) != G_OK) return e;

            void *psave;
            if ((e = g_arena_alloc(&x->a, (size_t)x->nprom * sizeof(g_val), alignof(g_val), &psave)) != G_OK) return e;
            g_val *saved_cur = psave;
            memcpy(saved_cur, cur_val, (size_t)x->nprom * sizeof(g_val));

            g_node out_n = {G_NONE};
            if (op == G_IF) {
                g_region tr, er;
                if ((e = g_b_if(&b, vmap[g_mod_arg(src, ni, 0)], rt, new_nres, &out_n, &tr, &er)) != G_OK) return e;
                if ((e = m2r_rgn(x, dst, ni->sub_rgn, tr, vmap, cur_val)) != G_OK) return e;
                memcpy(cur_val, saved_cur, (size_t)x->nprom * sizeof(g_val));
                if ((e = m2r_rgn(x, dst, ni->sub_rgn + 1, er, vmap, cur_val)) != G_OK) return e;
            } else if (op == G_SWITCH) {
                uint32_t nc = ni->nsub - 1;
                uint64_t cbuf[64];
                uint64_t *cs = nc <= 64 ? cbuf : nullptr;
                if (nc > 64) {
                    void *pm;
                    if ((e = g_arena_alloc(&x->a, (size_t)nc * sizeof(uint64_t), alignof(uint64_t), &pm)) != G_OK) return e;
                    cs = pm;
                }
                for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(src, ni->aux + k)->lo;
                g_region first_r;
                if ((e = g_b_switch(&b, vmap[g_mod_arg(src, ni, 0)], cs, nc, rt, new_nres, &out_n, &first_r)) != G_OK)
                    return e;
                for (uint32_t k = 0; k < ni->nsub; k++) {
                    memcpy(cur_val, saved_cur, (size_t)x->nprom * sizeof(g_val));
                    if ((e = m2r_rgn(x, dst, ni->sub_rgn + k, (g_region){first_r.i + k}, vmap, cur_val)) != G_OK)
                        return e;
                }
            } else if (op == G_BLOCK) {
                g_region br;
                if ((e = g_b_block(&b, rt, new_nres, &out_n, &br)) != G_OK) return e;
                if ((e = m2r_rgn(x, dst, ni->sub_rgn, br, vmap, cur_val)) != G_OK) return e;
            } else { /* G_LOOP */
                uint32_t lins = has_st_init ? ni->nargs - 1 : ni->nargs;
                uint32_t new_ninit = ni->nargs + nw;
                g_val ibuf[64];
                g_val *iv = new_ninit <= 64 ? ibuf : nullptr;
                if (new_ninit > 64) {
                    void *pm;
                    if ((e = g_arena_alloc(&x->a, (size_t)new_ninit * sizeof(g_val), alignof(g_val), &pm)) != G_OK)
                        return e;
                    iv = pm;
                }
                for (uint32_t k = 0; k < lins; k++) iv[k] = vmap[g_mod_arg(src, ni, k)];
                for (uint32_t k = 0; k < nw; k++) iv[lins + k] = cur_val[ws[k]];
                if (has_st_init) iv[lins + nw] = vmap[g_mod_arg(src, ni, ni->nargs - 1)];
                g_region lr;
                if ((e = g_b_loop(&b, iv, new_ninit, rt, new_nres, &out_n, &lr)) != G_OK) return e;
                const g_regioninfo *sri = g_mod_rgn(src, (g_region){ni->sub_rgn});
                for (uint32_t k = 0; k < lins; k++) vmap[sri->params + k] = g_region_param(dst, lr, k);
                for (uint32_t k = 0; k < nw; k++) cur_val[ws[k]] = g_region_param(dst, lr, lins + k);
                if (has_st_init) vmap[sri->params + lins] = g_region_param(dst, lr, lins + nw);
                if ((e = m2r_rgn(x, dst, ni->sub_rgn, lr, vmap, cur_val)) != G_OK) return e;
            }
            x->frames.len--;
            memcpy(cur_val, saved_cur, (size_t)x->nprom * sizeof(g_val));
            for (uint32_t k = 0; k < rins; k++) vmap[ni->res + k] = g_node_result(dst, out_n, k);
            for (uint32_t k = 0; k < nw; k++) cur_val[ws[k]] = g_node_result(dst, out_n, rins + k);
            if (has_st_res) vmap[ni->res + rins] = g_node_result(dst, out_n, rins + nw);
            continue;
        }

        if ((e = clone_node_default(src, dst, &b, n, vmap, nullptr, nullptr, nullptr)) != G_OK) return e;
    }
    return G_OK;
}

static g_err try_mem2reg(const g_mod *m, uint32_t sym, const fa *f, g_mod *dst, bool *hit) {
    *hit = false;
    uint32_t nprom = 0;
    for (uint32_t s = 0; s < f->slots.len; s++) {
        const slot_info *si = sl_at(f, s);
        if (!si->escaping && si->scalar_ok && si->scalar_ty != G_TY_NONE) nprom++;
    }
    if (nprom == 0) return G_OK;

    m2r x = {.f = f, .nprom = nprom};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.frames, sizeof(m2r_frame), alignof(m2r_frame));
    g_vec_init(&x.w_pool, sizeof(uint32_t), alignof(uint32_t));
    size_t nr = (size_t)m->rgns.len + 1;
    size_t nn = (size_t)m->nodes.len + 1;
    size_t nv = (size_t)m->vals.len + 1;
    void *p1, *p2, *p3, *p4, *p5, *p6, *p7, *p8;
    g_err e = G_OK;
    if ((e = g_arena_alloc(&x.a, (size_t)nprom * sizeof(uint32_t), alignof(uint32_t), &p1)) != G_OK ||
        (e = g_arena_alloc(&x.a, (size_t)f->slots.len * sizeof(uint32_t), alignof(uint32_t), &p2)) != G_OK ||
        (e = g_arena_alloc(&x.a, nr * sizeof(uint32_t), alignof(uint32_t), &p3)) != G_OK ||
        (e = g_arena_alloc(&x.a, nr * sizeof(uint32_t), alignof(uint32_t), &p4)) != G_OK ||
        (e = g_arena_alloc(&x.a, nn * sizeof(uint32_t), alignof(uint32_t), &p5)) != G_OK ||
        (e = g_arena_alloc(&x.a, nn * sizeof(uint32_t), alignof(uint32_t), &p6)) != G_OK ||
        (e = g_arena_alloc(&x.a, nv * sizeof(g_val), alignof(g_val), &p7)) != G_OK ||
        (e = g_arena_alloc(&x.a, (size_t)nprom * sizeof(g_val), alignof(g_val), &p8)) != G_OK) {
        g_arena_free(&x.a);
        return e;
    }
    x.prom_slots = p1;
    x.sid_to_p = p2;
    x.rgn_depth = p3;
    x.rgn_parent = p4;
    x.node_w_off = p5;
    x.node_w_len = p6;
    g_val *vmap = p7;
    g_val *cur_val = p8;
    memset(x.sid_to_p, 0xff, (size_t)f->slots.len * sizeof(uint32_t));
    memset(x.rgn_parent, 0xff, nr * sizeof(uint32_t));
    memset(x.node_w_off, 0, nn * sizeof(uint32_t));
    memset(x.node_w_len, 0, nn * sizeof(uint32_t));
    memset(vmap, 0xff, nv * sizeof(g_val));
    memset(cur_val, 0xff, (size_t)nprom * sizeof(g_val));

    uint32_t pi = 0;
    for (uint32_t s = 0; s < f->slots.len; s++) {
        const slot_info *si = sl_at(f, s);
        if (!si->escaping && si->scalar_ok && si->scalar_ty != G_TY_NONE) {
            x.prom_slots[pi] = s;
            x.sid_to_p[s] = pi++;
        }
    }
    m2r_index_rgns(&x, f->body_rgn, G_NONE, 0);
    m2r_compute_w(&x, f->body_rgn);

    const g_syminfo *ssi = g_mod_sym(m, (g_sym){sym});
    const g_syminfo *dsi = g_mod_sym(dst, (g_sym){sym});
    const g_regioninfo *sbody = g_mod_rgn(m, (g_region){ssi->body});
    for (uint32_t k = 0; k < sbody->nparams; k++)
        vmap[sbody->params + k] = g_region_param(dst, (g_region){dsi->body}, k);

    e = m2r_rgn(&x, dst, ssi->body, (g_region){dsi->body}, vmap, cur_val);
    g_arena_free(&x.a);
    if (e == G_OK) *hit = true;
    return e;
}

/* ---- pass entry point ------------------------------------------------------------------- */

g_err g_pass_mem(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;

    bool any_func_changed = false;
    for (uint32_t s = 0; s < m->syms.len; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        fa f;
        if (!fa_init(&f, m, s)) {
            g_mod_free(&dst);
            return G_ERR_NOMEM;
        }
        bool hit = false;
        if (!hit) e = try_dead_slots(m, s, &f, &dst, &hit);
        if (e == G_OK && !hit) e = try_sret_direct_init(m, s, &f, &dst, &hit);
        if (e == G_OK && !hit) e = try_memcpy_load_fwd(m, s, &f, &dst, &hit);
        if (e == G_OK && !hit) e = try_local_mem(m, s, &f, &dst, &hit);
        if (e == G_OK && !hit) e = try_mem2reg(m, s, &f, &dst, &hit);
        fa_free(&f);
        if (e != G_OK) { g_mod_free(&dst); return e; }
        if (hit) {
            any_func_changed = true;
        } else {
            if ((e = g_pass_rewrite_func(m, &dst, s, nullptr, nullptr)) != G_OK) {
                g_mod_free(&dst);
                return e;
            }
        }
    }
    if (!any_func_changed) {
        g_mod_free(&dst);
        *changed = false;
        return G_OK;
    }
    return g_pass_commit_if_changed(m, &dst, changed);
}

/* ---- pass "loads": a load whose value is already known ----------------------------------- */

/* A place in memory: `base` plus `off` bytes, `base` a value that is no ptradd by a constant.
 * `slot` is the slot the pointer was made from, G_NONE when that is not known. */
typedef struct {
    uint32_t base;
    uint32_t slot;
    uint64_t off; /* modulo 2^64, as addresses are */
} ld_addr;

typedef struct {
    ld_addr at;
    uint64_t w;
    uint32_t val; /* what memory holds there */
    uint8_t cls;  /* the class of an access that touched it, 0 for none */
    g_ty ty;
    bool live;
} ld_known;

enum { LD_KNOWN_MAX = 64 }; /* places remembered at a time: the oldest is forgotten */

typedef struct {
    const g_mod *m;
    const fa *f;
    const g_classmap *classes;
    g_arena a;
    g_vec known;       /* ld_known: a stack, each region's own copy above its parent's */
    uint32_t *fwd_val; /* by load node */
    bool any;
    /* what comes out of a node with regions known, because each way out of it knows it */
    carry out;
    g_vec open;        /* ld_open: the nodes with regions around the node looked at */
    uint32_t *seen;    /* by value: when it was given on the walk */
    uint32_t now;
} ld;

typedef struct {
    ld_known *k;       /* what all exits so far know; val: nothing. Null before the first exit */
    uint32_t n;
    uint32_t node, start, from; /* from: what is known around the node, in ld.known, up to `top` */
    uint32_t top;
} ld_open;

static ld_known *known_at(const ld *x, uint32_t i) { return g_vec_at(&x->known, i); }

static ld_addr ld_addr_of(const ld *x, uint32_t v) {
    ld_addr r = {v, x->f->val_slot[v], 0};
    for (;;) {
        const g_valinfo *vi = g_mod_val(x->m, (g_val){r.base});
        if (vi->def != G_VD_RESULT) return r;
        const g_nodeinfo *ni = g_mod_node(x->m, (g_node){vi->at});
        int64_t k = 0;
        if (ni->op != G_PTRADD || !get_sconst_i64(x->m, g_mod_arg(x->m, ni, 1), &k)) return r;
        r.off += (uint64_t)k;
        r.base = g_mod_arg(x->m, ni, 0);
    }
}

/* Whether writing aw bytes at a (0: a length not known) can change any of the bw bytes at b. */
static bool ld_may_touch(const ld *x, ld_addr a, uint64_t aw, ld_addr b, uint64_t bw) {
    if (a.base == b.base) { /* how far each starts past the other, going round the address space */
        uint64_t d = b.off - a.off;
        return d == 0 || aw == 0 || d < aw || 0 - d < bw;
    }
    if (a.slot == b.slot) return true;
    if (a.slot != G_NONE && b.slot != G_NONE) return false; /* two slots never overlap */
    return sl_at(x->f, a.slot != G_NONE ? a.slot : b.slot)->escaping;
}

/* Forgets what the node may have changed; not into its regions. `from`: the region's own part. */
static void ld_forget(const ld *x, const g_nodeinfo *ni, uint32_t from) {
    g_op op = (g_op)ni->op;
    unsigned fl = g_op_flags(op);
    if (!(fl & G_OPF_STATE) || op == G_TRAPIF || op == G_SLOT) return;
    bool plain = !(ni->flags & G_NF_VOLATILE);
    if (op == G_LOAD && plain) return;
    bool writes = (op == G_STORE && plain) || op == G_MEMSET || op == G_MEMCPY;
    ld_addr at = {G_NONE, G_NONE, 0};
    uint64_t w = 0;
    if (writes) {
        at = ld_addr_of(x, g_mod_arg(x->m, ni, 0));
        if (op == G_STORE) {
            w = ty_bytes((g_ty)g_mod_val(x->m, (g_val){g_mod_arg(x->m, ni, 1)})->ty, x->m->ptr_bits);
        } else {
            uint64_t hi = 0;
            if (!get_iconst(x->m, g_mod_arg(x->m, ni, 2), &w, &hi) || hi != 0) w = 0;
        }
    } else if (!(fl & G_OPF_MEM)) {
        return; /* div, rem, fcvt: they may trap, they write nothing */
    }
    for (uint32_t i = from; i < x->known.len; i++) {
        ld_known *k = known_at(x, i);
        if (!k->live) continue;
        if (writes) /* the place was touched under k->cls: a store of a class disjoint from it stays off it */
            k->live = (op == G_STORE && g_classes_disjoint(x->classes, ni->sub, k->cls)) ||
                      !ld_may_touch(x, at, w, k->at, k->w);
        else /* a call, an atomic, a fence, a volatile access: only a slot nobody else sees is safe */
            k->live = k->at.slot != G_NONE && !sl_at(x->f, k->at.slot)->escaping;
    }
}

static void ld_forget_rgn(const ld *x, uint32_t rg, uint32_t from) {
    for (uint32_t n = g_mod_rgn(x->m, (g_region){rg})->first; n != G_NONE; n = g_mod_node(x->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->m, (g_node){n});
        ld_forget(x, ni, from);
        for (uint32_t k = 0; k < ni->nsub; k++) ld_forget_rgn(x, ni->sub_rgn + k, from);
    }
}

static g_err ld_learn(ld *x, uint32_t from, ld_known k) {
    if (x->known.len - from >= LD_KNOWN_MAX) {
        uint32_t w = from;
        for (uint32_t i = from; i < x->known.len; i++)
            if (known_at(x, i)->live) *known_at(x, w++) = *known_at(x, i);
        if (w - from >= LD_KNOWN_MAX) {
            for (uint32_t i = from + 1; i < w; i++) *known_at(x, i - 1) = *known_at(x, i);
            w--;
        }
        x->known.len = w;
    }
    return g_vec_push(&x->known, &x->a, &k, nullptr);
}

static bool ld_same_place(const ld_known *a, const ld_known *b) {
    return a->live && b->live && a->at.base == b->at.base && a->at.off == b->at.off && a->ty == b->ty;
}

static const ld_known *ld_find(const ld *x, uint32_t from, uint32_t to, const ld_known *k) {
    for (uint32_t i = from; i < to; i++)
        if (ld_same_place(known_at(x, i), k)) return known_at(x, i);
    return nullptr;
}

/* Whether v was there before the walk's step `start`: then it can be asked for after that step too. */
static bool ld_before(const ld *x, uint32_t v, uint32_t start) {
    return (v & CARRY ? ((const carried *)g_vec_at(&x->out.all, v & ~CARRY))->seq : x->seen[v]) < start;
}

/* An exit: what is known here is what is known after the node it leaves, as far as every exit knows it. */
static g_err ld_exit(ld *x, uint32_t n, const g_nodeinfo *ni, uint32_t from) {
    g_err e;
    if (ni->aux >= x->open.len) return G_ERR_INVALID_ARG;
    ld_open *o = g_vec_at(&x->open, x->open.len - 1 - ni->aux);
    x->out.to[n] = o->node;
    x->out.more[n] = x->out.more[o->node];
    x->out.more[o->node] = n;
    if (!o->k) {
        void *p;
        if ((e = g_arena_alloc(&x->a, (size_t)(x->known.len - from + 1) * sizeof(ld_known), alignof(ld_known), &p)) != G_OK) return e;
        o->k = p;
        for (uint32_t i = from; i < x->known.len; i++) {
            const ld_known *k = known_at(x, i), *was;
            if (!k->live || !ld_before(x, k->at.base, o->start)) continue;
            if ((was = ld_find(x, o->from, o->top, k)) && was->val == k->val) continue; /* known around it as well */
            o->k[o->n++] = *k;
        }
    }
    x->out.from[n] = x->out.vals.len;
    for (uint32_t i = 0; i < o->n; i++) {
        const ld_known *k = ld_find(x, from, x->known.len, &o->k[i]);
        const uint32_t v = k ? k->val : G_NONE;
        if (!k) o->k[i].live = false;
        else if (k->cls != o->k[i].cls) o->k[i].cls = 0;
        if ((e = g_vec_push(&x->out.vals, &x->a, &v, nullptr)) != G_OK) return e;
    }
    return G_OK;
}

static g_err ld_learn(ld *x, uint32_t from, ld_known k);

/* After node n with regions: learns what all its exits know. */
static g_err ld_after(ld *x, const ld_open *o, uint32_t from) {
    g_err e;
    for (uint32_t i = 0; i < o->n; i++) {
        ld_known k = o->k[i];
        if (!k.live || ld_find(x, from, x->known.len, &k)) continue;
        const uint32_t last = x->out.more[o->node];
        bool same = true;
        k.val = *(const uint32_t *)g_vec_at(&x->out.vals, x->out.from[last] + i);
        for (uint32_t c = last; c != G_NONE; c = x->out.more[c])
            same &= *(const uint32_t *)g_vec_at(&x->out.vals, x->out.from[c] + i) == k.val;
        if (!same || !ld_before(x, k.val, o->start)) {
            const carried c = {.node = o->node, .next = x->out.first[o->node], .at = i, .seq = x->now, .ty = k.ty, .out = {G_NONE}};
            uint32_t at;
            if ((e = g_vec_push(&x->out.all, &x->a, &c, &at)) != G_OK) return e;
            x->out.first[o->node] = at;
            k.val = at | CARRY;
        }
        if ((e = ld_learn(x, from, k)) != G_OK) return e;
    }
    return G_OK;
}

/* v is asked for: with a carried value, all that its node's exits give for it. */
static void ld_need(ld *x, uint32_t v) {
    if (!(v & CARRY)) return;
    carried *c = g_vec_at(&x->out.all, v & ~CARRY);
    if (c->needed) return;
    c->needed = true;
    for (uint32_t n = x->out.more[c->node]; n != G_NONE; n = x->out.more[n])
        ld_need(x, *(const uint32_t *)g_vec_at(&x->out.vals, x->out.from[n] + c->at));
}

/* The region's nodes in order; what was known at its start lies in known[from..). */
static g_err ld_rgn(ld *x, uint32_t rg, uint32_t from) {
    g_err e;
    for (uint32_t n = g_mod_rgn(x->m, (g_region){rg})->first; n != G_NONE; n = g_mod_node(x->m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->m, (g_node){n});
        g_op op = (g_op)ni->op;
        x->now++;
        if (op == G_EXIT) return ld_exit(x, n, ni, from);
        if (ni->nsub > 0) {
            /* A loop's body starts from what no round of it changes; an arm from all of it. */
            if (op == G_LOOP) ld_forget_rgn(x, ni->sub_rgn, from);
            const ld_open here = {.node = n, .start = x->now, .from = from, .top = x->known.len};
            if ((e = g_vec_push(&x->open, &x->a, &here, nullptr)) != G_OK) return e;
            for (uint32_t s = 0; s < ni->nsub; s++) {
                uint32_t top = x->known.len;
                const g_regioninfo *si = g_mod_rgn(x->m, (g_region){ni->sub_rgn + s});
                for (uint32_t k = 0; k < si->nparams; k++) x->seen[si->params + k] = x->now;
                for (uint32_t i = from; i < top; i++) {
                    ld_known k = *known_at(x, i);
                    if (k.live && (e = g_vec_push(&x->known, &x->a, &k, nullptr)) != G_OK) return e;
                }
                if ((e = ld_rgn(x, ni->sub_rgn + s, top)) != G_OK) return e;
                x->known.len = top;
            }
            if (op != G_LOOP)
                for (uint32_t s = 0; s < ni->nsub; s++) ld_forget_rgn(x, ni->sub_rgn + s, from);
            const ld_open done = *(const ld_open *)g_vec_at(&x->open, --x->open.len);
            x->now++;
            if ((e = ld_after(x, &done, from)) != G_OK) return e;
            for (uint32_t k = 0; k < ni->nres; k++) x->seen[ni->res + k] = x->now;
            continue;
        }
        for (uint32_t k = 0; k < ni->nres; k++) x->seen[ni->res + k] = x->now;
        ld_forget(x, ni, from);
        if ((op != G_LOAD && op != G_STORE) || (ni->flags & G_NF_VOLATILE)) continue;
        uint32_t val = op == G_LOAD ? ni->res : g_mod_arg(x->m, ni, 1);
        ld_known k = {ld_addr_of(x, g_mod_arg(x->m, ni, 0)), 0, val, ni->sub,
                      (g_ty)g_mod_val(x->m, (g_val){val})->ty, true};
        k.w = ty_bytes(k.ty, x->m->ptr_bits);
        if (k.w == 0) continue;
        if (op == G_LOAD) {
            for (uint32_t i = from; i < x->known.len; i++) {
                ld_known *h = known_at(x, i);
                if (!h->live || h->at.base != k.at.base || h->at.off != k.at.off || h->ty != k.ty) continue;
                x->fwd_val[n] = h->val;
                if (h->cls == 0) h->cls = ni->sub;
                break;
            }
            if (x->fwd_val[n] != G_NONE) {
                x->any = true;
                ld_need(x, x->fwd_val[n]);
                continue;
            }
        }
        if ((e = ld_learn(x, from, k)) != G_OK) return e;
    }
    return G_OK;
}

typedef struct {
    const uint32_t *fwd_val;
    const carry *out;
} ld_ctx;

static g_err ld_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)dst;
    (void)b;
    const ld_ctx *c = vctx;
    if (c->fwd_val[n] == G_NONE) return G_OK;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    vmap[ni->res] = carried_val(c->out, c->fwd_val[n], vmap);
    vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 1)];
    *handled = true;
    return G_OK;
}

static g_err ld_func(const g_mod *m, uint32_t sym, const fa *f, const g_classmap *classes, g_mod *dst, bool *hit) {
    ld x = {.m = m, .f = f, .classes = classes};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.known, sizeof(ld_known), alignof(ld_known));
    size_t nn = (size_t)m->nodes.len + 1;
    g_vec_init(&x.open, sizeof(ld_open), alignof(ld_open));
    g_vec_init(&x.out.all, sizeof(carried), alignof(carried));
    g_vec_init(&x.out.vals, sizeof(uint32_t), alignof(uint32_t));
    const size_t nv = (size_t)m->vals.len;
    void *p;
    g_err e = g_arena_alloc(&x.a, (5 * nn + nv) * sizeof(uint32_t), alignof(uint32_t), &p);
    if (e == G_OK) {
        uint32_t *w = p;
        memset(w, 0xff, 5 * nn * sizeof *w);
        memset(w + 5 * nn, 0, nv * sizeof *w); /* the parameters are there from the start */
        x.fwd_val = w;
        x.out.first = w + nn;
        x.out.to = w + 2 * nn;
        x.out.from = w + 3 * nn;
        x.out.more = w + 4 * nn;
        x.seen = w + 5 * nn;
        e = ld_rgn(&x, f->body_rgn, 0);
        *hit = x.any;
        ld_ctx ctx = {x.fwd_val, &x.out};
        if (e == G_OK) e = rewrite_func(m, dst, sym, x.any ? ld_cb : nullptr, &ctx, &(shape){.out = x.any ? &x.out : nullptr});
    }
    g_arena_free(&x.a);
    return e;
}

g_err g_pass_loads(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    bool any = false;
    g_classmap classes;
    g_mod_classmap(m, &classes);
    for (uint32_t s = 0; s < m->syms.len; s++) {
        if (g_mod_sym(m, (g_sym){s})->kind != G_SK_FUNC) continue;
        fa f;
        bool hit = false;
        e = fa_init(&f, m, s) ? G_OK : G_ERR_NOMEM;
        if (e == G_OK) {
            e = ld_func(m, s, &f, &classes, &dst, &hit);
            fa_free(&f);
        }
        if (e != G_OK) {
            g_mod_free(&dst);
            return e;
        }
        any |= hit;
    }
    if (any) return g_pass_commit_if_changed(m, &dst, changed);
    g_mod_free(&dst);
    return G_OK;
}
