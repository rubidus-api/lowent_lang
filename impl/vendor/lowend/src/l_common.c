/* l_common.c - see l_common.h and l_ctx.h. */
#include "l_ctx.h"

#include "g_run.h"

#include <string.h>

/* ---- values ------------------------------------------------------------------------------ */

bool l_pair(l_ctx *x, uint32_t v, uint32_t *lo, uint32_t *hi) {
    if (x->vmap[v] == M_NONE) {
        uint32_t a = M_NONE, b = M_NONE;
        if (!ok(x, m_vreg_new(x->m, x->f, M_RC_INT, 8, &a)) || !ok(x, m_vreg_new(x->m, x->f, M_RC_INT, 8, &b))) return false;
        x->vmap[v] = a;
        x->vhi[v] = b;
    }
    *lo = x->vmap[v];
    *hi = x->vhi[v];
    return true;
}

uint32_t l_reg(l_ctx *x, uint32_t v, uint32_t node) {
    if (x->isel && x->lazy[v] != LZ_NO) return x->t->force(x, v);
    if (x->vmap[v] != M_NONE) return x->vmap[v];
    int n = bytes_of(ty_of(x, v));
    if (n < 0) {
        refuse(x, node, type_why(ty_of(x, v)));
        return M_NONE;
    }
    if (n == 0) return M_NONE;
    x->vmap[v] = newreg(x, (unsigned)n, in_xmm(ty_of(x, v)) ? M_RC_FLOAT : M_RC_INT);
    return x->vmap[v];
}

uint32_t l_regs_of(l_ctx *x, const uint32_t *vals, uint32_t n, uint32_t node, uint32_t *out) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ty_of(x, vals[i]) == G_TY_ST) continue;
        if (is_wide(ty_of(x, vals[i]))) {
            if (!l_pair(x, vals[i], &out[k], &out[k + 1])) return 0;
            k += 2;
            continue;
        }
        uint32_t r = l_reg(x, vals[i], node);
        if (r == M_NONE) return 0;
        out[k++] = r;
    }
    return k;
}

/* G-IR value v as parameters of block b: none for the state token, two for an i128. */
static void param(l_ctx *x, uint32_t b, uint32_t v, uint32_t node) {
    g_ty t = ty_of(x, v);
    if (t == G_TY_ST || failed(x)) return;
    if (is_wide(t)) {
        uint32_t lo, hi;
        if (l_pair(x, v, &lo, &hi)) ok(x, m_block_param(x->m, x->f, b, lo)), ok(x, m_block_param(x->m, x->f, b, hi));
        return;
    }
    uint32_t r = l_reg(x, v, node);
    if (r != M_NONE) ok(x, m_block_param(x->m, x->f, b, r));
}

static void jump(l_ctx *x, m_opnd to) { emit(x, x->t->jump, 0, 0, &to, 1); }
static void branch(l_ctx *x, unsigned cc, uint32_t fl, uint32_t to) {
    emit(x, x->t->branch, 0, cc, (const m_opnd[]){m_blockop(to, M_NONE, 0), m_flags_use(fl)}, 2);
}

/* ---- traps ------------------------------------------------------------------------------- */

/* The number in x->recs of the read-only data that holds bytes[0..n) and the distances d[0..nd),
 * made when the module has none that says the same; or M_NONE. */
static uint32_t kept(l_ctx *x, const char *prefix, const char *bytes, size_t n, const m_dist *d, uint32_t nd) {
    trap_recs *R = x->recs;
    if (2 * (uint64_t)R->all.len >= R->cap) { /* at most half full */
        uint32_t cap = R->cap ? 2 * R->cap : 64;
        void *p;
        if (!ok(x, g_arena_alloc(x->a, (size_t)cap * sizeof *R->at, alignof(uint32_t), &p))) return M_NONE;
        R->at = p;
        R->cap = cap;
        for (uint32_t k = 0; k < R->all.len; k++) {
            uint32_t i = ((const trap_rec *)g_vec_at(&R->all, k))->hash & (cap - 1);
            while (R->at[i]) i = (i + 1) & (cap - 1);
            R->at[i] = k + 1;
        }
    }
    uint32_t h = 2166136261u; /* FNV-1a */
    for (size_t k = 0; k < n; k++) h = (h ^ (unsigned char)bytes[k]) * 16777619u;
    for (uint32_t k = 0; k < nd; k++) h = (h ^ d[k].to) * 16777619u;
    h ^= h >> 15; /* the low bits choose the place */
    uint32_t i = h & (R->cap - 1);
    for (; R->at[i]; i = (i + 1) & (R->cap - 1)) {
        const trap_rec *r = g_vec_at(&R->all, R->at[i] - 1);
        const m_sym *ms = g_vec_at(&x->m->syms, r->sym);
        bool same = r->hash == h && ms->nbytes == n && memcmp(ms->bytes, bytes, n) == 0 && ms->ndist == nd;
        for (uint32_t k = 0; same && k < nd; k++) same = ms->dist[k].at == d[k].at && ms->dist[k].to == d[k].to;
        if (same) return R->at[i] - 1;
    }
    g_memsink nm;
    g_memsink_init(&nm, x->a);
    g_put(&nm.sink, prefix);
    g_put_u64(&nm.sink, R->all.len);
    trap_rec made = {.sym = M_NONE, .hash = h, .func = G_NONE, .cold = M_NONE};
    if (n > UINT32_MAX) ok(x, G_ERR_OVERFLOW);
    if (failed(x) || !ok(x, g_sink_err(&nm.sink)) || !ok(x, m_mod_data(x->m, nm.data, nm.len, bytes, (uint32_t)n, 4, &made.sym)) ||
        !ok(x, m_mod_dist(x->m, made.sym, d, nd)) || !ok(x, g_vec_push(&R->all, x->a, &made, nullptr)))
        return M_NONE;
    R->at[i] = R->all.len;
    return R->all.len - 1;
}

static void put32(char *b, uint32_t v) {
    for (unsigned k = 0; k < 4; k++) b[k] = (char)(v >> (8 * k));
}

/* The symbol of the name s[0..n) in a trap record. */
static uint32_t name_sym(l_ctx *x, const char *s, size_t n) {
    g_memsink t;
    g_memsink_init(&t, x->a);
    char len[4];
    put32(len, (uint32_t)n);
    g_putn(&t.sink, len, 4);
    g_putn(&t.sink, s, n);
    if (!ok(x, g_sink_err(&t.sink))) return M_NONE;
    uint32_t k = kept(x, L_TRAP_NAME_PREFIX, t.data, t.len, nullptr, 0);
    return k == M_NONE ? M_NONE : l_trap_sym(x, k);
}

/* The record of a trap: trap (a g_trap, or G_NONE for div and rem) at node, as l_common.h
 * describes it above L_TRAP_RECORD_PREFIX. */
uint32_t l_trap_record(l_ctx *x, uint32_t trap, uint32_t node) {
    g_memsink t;
    g_memsink_init(&t, x->a);
    g_putn(&t.sink, "\0\0\0\0\0\0\0\0\0\0\0\0", 12);
    g_trap_why(x->g, trap, node, &t.sink);
    if (!ok(x, g_sink_err(&t.sink))) return M_NONE;
    uint32_t code = 0xffffffffu;
    int32_t exit = G_RUN_EXIT_NOCODE;
    if (trap != G_NONE) {
        const g_trapinfo *ti = g_mod_trapinfo(x->g, (g_trap){trap});
        code = ti->code, exit = ti->exit_value;
    }
    put32(t.data, code), put32(t.data + 4, (uint32_t)exit), put32(t.data + 8, (uint32_t)t.len - 12);
    uint32_t why = kept(x, L_TRAP_WHY_PREFIX, t.data, t.len, nullptr, 0);
    if (why == M_NONE) return M_NONE;
    char rec[16] = {0};
    m_dist d[3] = {{0, l_trap_sym(x, why)}};
    uint32_t nd = 1, loc = node != G_NONE && node < x->g->nodes.len ? g_mod_node(x->g, (g_node){node})->loc : G_NONE;
    if (loc < x->g->locs.len) {
        const g_locinfo *li = g_vec_at(&x->g->locs, loc);
        const char *file = li->file < x->g->files.len ? *(const char *const *)g_vec_at(&x->g->files, li->file) : "?";
        const g_name *fn = g_mod_loc_fn(x->g, loc);
        put32(rec + 8, li->line);
        d[nd++] = (m_dist){4, name_sym(x, file, strlen(file))};
        if (fn && !failed(x)) d[nd++] = (m_dist){12, name_sym(x, fn->s, fn->len)};
        if (failed(x)) return M_NONE;
    }
    return kept(x, L_TRAP_RECORD_PREFIX, rec, sizeof rec, d, nd);
}

/* Its symbol. */
uint32_t l_trap_sym(const l_ctx *x, uint32_t rec) { return ((const trap_rec *)g_vec_at(&x->recs->all, rec))->sym; }

void l_trap_when(l_ctx *x, unsigned cc, uint32_t fl, uint32_t trap, uint32_t node) {
    uint32_t rec = l_trap_record(x, trap, node), cold = M_NONE, go = newblock(x);
    if (failed(x)) return;
    trap_rec *r = g_vec_at(&x->recs->all, rec);
    if (r->func == x->f->sym) cold = r->cold;
    bool made = cold == M_NONE;
    if (made) {
        cold = newblock(x);
        if (failed(x)) return;
        r->func = x->f->sym;
        r->cold = cold;
        m_func_block(x->f, cold)->cold = true;
    }
    branch(x, cc, fl, cold);
    jump(x, m_blockop(go, M_NONE, 0));
    if (failed(x)) return;
    if (made) {
        x->b = cold;
        x->t->trap(x, rec);
    }
    x->b = go;
}

/* ---- what a value's neighbours say --------------------------------------------------------- */

bool l_next_tests(const l_ctx *x, const g_nodeinfo *ni, uint32_t o) {
    if (!x->isel || x->uses[o] != 1) return false;
    for (uint32_t n = ni->next; n != G_NONE;) {
        const g_nodeinfo *q = g_mod_node(x->g, (g_node){n});
        if (q->op == G_TRAPIF || q->op == G_IF) return g_mod_arg(x->g, q, 0) == o;
        if (q->nres == 0 || x->lazy[q->res] == LZ_NO || x->lazy[q->res] == LZ_SLOT) return false;
        n = q->next;
    }
    return false;
}

bool l_slot_overwritten(const g_mod *g, uint32_t slot_node, uint64_t size) {
    const g_nodeinfo *sn = g_mod_node(g, (g_node){slot_node});
    uint32_t ptr_v = sn->res;
    for (uint32_t q = sn->next; q != G_NONE; q = g_mod_node(g, (g_node){q})->next) {
        const g_nodeinfo *qn = g_mod_node(g, (g_node){q});
        g_op qo = (g_op)qn->op;
        if (qo == G_MEMCPY || qo == G_MEMSET) {
            uint32_t dp = g_mod_arg(g, qn, 0);
            uint32_t lv = g_mod_arg(g, qn, 2);
            const g_valinfo *lvi = g_mod_val(g, (g_val){lv});
            if (dp == ptr_v && lvi->def == G_VD_RESULT) {
                const g_nodeinfo *ln = g_mod_node(g, (g_node){lvi->at});
                if (ln->op == G_CONST) {
                    const g_const *lc = g_mod_const(g, ln->aux);
                    if (lc->hi == 0 && lc->lo == size) {
                        if (qo == G_MEMSET || g_mod_arg(g, qn, 1) != ptr_v) return true;
                    }
                }
            }
            return false;
        }
        if (g_op_flags(qo) & G_OPF_PURE) {
            /* Safe as long as ptr_v itself doesn't escape; only constants/unrelated pure ops precede. */
            for (uint32_t k = 0; k < qn->nargs; k++)
                if (g_mod_arg(g, qn, k) == ptr_v) return false;
            continue;
        }
        return false;
    }
    return false;
}

/* ---- regions ----------------------------------------------------------------------------- */

bool l_walk(l_ctx *x, uint32_t rg, g_vec *out) {
    for (uint32_t n = g_mod_rgn(x->g, (g_region){rg})->first; n != G_NONE;) {
        const g_nodeinfo *ni = g_mod_node(x->g, (g_node){n});
        if (!ok(x, g_vec_push(out, x->a, &n, nullptr))) return false;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (!l_walk(x, ni->sub_rgn + k, out)) return false;
        n = ni->next;
    }
    return true;
}

/* The join block of an enclosing node, made with parameters for its results on first use. */
static uint32_t join_of(l_ctx *x, l_ctl *c) {
    if (c->join != M_NONE) return c->join;
    uint32_t n = c->node;
    const g_nodeinfo *ni = g_mod_node(x->g, (g_node){n});
    uint32_t j = newblock(x);
    for (uint32_t k = 0; k < ni->nres && !failed(x); k++) param(x, j, ni->res + k, n);
    c->join = j;
    return j;
}

static bool push(l_ctx *x, uint32_t n, uint32_t head) {
    if (x->nctl >= sizeof x->ctls / sizeof x->ctls[0]) return refuse(x, n, "regions nested too deep");
    x->ctls[x->nctl++] = (l_ctl){n, M_NONE, head};
    return true;
}

/* Ends a region node: the code after it goes on in its join block, if any exit made one. */
static bool pop(l_ctx *x) {
    x->b = x->ctls[--x->nctl].join;
    return true;
}

/* Runs region rg into a block of its own, b. */
static bool arm(l_ctx *x, uint32_t b, uint32_t rg) {
    x->b = b;
    return l_region(x, rg);
}

static bool lower_node(l_ctx *x, uint32_t n) {
    const g_nodeinfo *ni = g_mod_node(x->g, (g_node){n});
    x->loc = ni->loc; /* G_NONE is M_NONE */
    g_op op = (g_op)ni->op;
    uint32_t vals[2 * G_MAX_DEPTH], nv;
    switch (op) {
    case G_IF: {
        uint32_t fl;
        unsigned cc = x->t->cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        uint32_t th = newblock(x), el = newblock(x);
        if (failed(x)) return false;
        branch(x, cc, fl, th);
        jump(x, m_blockop(el, M_NONE, 0));
        if (!push(x, n, M_NONE)) return false;
        if (!arm(x, th, ni->sub_rgn) || !arm(x, el, ni->sub_rgn + 1)) return false;
        return pop(x);
    }
    case G_SWITCH: {
        g_ty st = ty_of(x, g_mod_arg(x->g, ni, 0));
        uint32_t s = M_NONE, sh = M_NONE;
        if (is_wide(st)) (void)l_pair(x, g_mod_arg(x->g, ni, 0), &s, &sh);
        else s = arg(x, ni, 0, n);
        uint32_t ncase = ni->nsub - 1;
        if (failed(x)) return false;
        uint32_t blocks[256];
        if (ni->nsub > 256) return refuse(x, n, "a switch with more than 255 cases (this version)");
        for (uint32_t k = 0; k < ni->nsub; k++) blocks[k] = newblock(x);
        for (uint32_t k = 0; k < ncase && !failed(x); k++) { /* a chain of comparisons */
            const g_const *c = g_mod_const(x->g, ni->aux + k);
            uint32_t fl = newreg(x, 0, M_RC_FLAGS), nx = newblock(x);
            x->t->is_case(x, st, s, sh, c, fl);
            branch(x, x->t->equal, fl, blocks[k]);
            jump(x, m_blockop(nx, M_NONE, 0));
            x->b = nx;
        }
        jump(x, m_blockop(blocks[ncase], M_NONE, 0));
        if (!push(x, n, M_NONE)) return false;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (!arm(x, blocks[k], ni->sub_rgn + k)) return false;
        return pop(x);
    }
    case G_LOOP: {
        const g_regioninfo *body = g_mod_rgn(x->g, (g_region){ni->sub_rgn});
        uint32_t head = newblock(x);
        for (uint32_t k = 0; k < body->nparams && !failed(x); k++) param(x, head, body->params + k, n);
        uint32_t init[G_MAX_DEPTH];
        if (ni->nargs > G_MAX_DEPTH) return refuse(x, n, "a loop with too many values");
        for (uint32_t k = 0; k < ni->nargs; k++) init[k] = g_mod_arg(x->g, ni, k);
        nv = l_regs_of(x, init, ni->nargs, n, vals);
        if (failed(x)) return false;
        jump(x, to_block(x, head, vals, nv));
        if (!push(x, n, head)) return false;
        if (!arm(x, head, ni->sub_rgn)) return false;
        return pop(x);
    }
    case G_BLOCK: {
        if (!push(x, n, M_NONE)) return false;
        if (!l_region(x, ni->sub_rgn)) return false;
        return pop(x);
    }
    case G_EXIT:
    case G_NEXT:
    case G_RETURN: {
        uint32_t all[G_MAX_DEPTH];
        if (ni->nargs > G_MAX_DEPTH) return refuse(x, n, "a terminator with too many values");
        for (uint32_t k = 0; k < ni->nargs; k++) all[k] = g_mod_arg(x->g, ni, k);
        nv = l_regs_of(x, all, ni->nargs, n, vals);
        if (failed(x)) return false;
        if (op == G_RETURN) {
            g_ty ty[G_MAX_DEPTH];
            uint32_t nt = 0;
            for (uint32_t k = 0; k < ni->nargs; k++)
                if (ty_of(x, all[k]) != G_TY_ST) ty[nt++] = ty_of(x, all[k]);
            return x->t->ret(x, n, ty, nt, vals);
        }
        if (op == G_NEXT) {
            uint32_t k = x->nctl;
            while (k > 0 && x->ctls[k - 1].head == M_NONE) k--; /* the verifier puts next in a loop */
            if (k == 0) return refuse(x, n, "a next outside a loop");
            jump(x, to_block(x, x->ctls[k - 1].head, vals, nv));
            return true;
        }
        if (ni->aux >= x->nctl) return refuse(x, n, "an exit past the function");
        uint32_t j = join_of(x, &x->ctls[x->nctl - 1 - ni->aux]);
        jump(x, to_block(x, j, vals, nv));
        return true;
    }
    case G_TRAP: x->t->trap(x, l_trap_record(x, ni->aux, n)); return true;
    case G_TAILCALL: {
        const g_syminfo *cs = g_mod_sym(x->g, (g_sym){ni->aux});
        if (cs->kind != G_SK_FUNC) return refuse(x, n, "a tail call to an extern (lowered in a later version)");
        if (g_sym_is_cabi(g_mod_sym(x->g, (g_sym){x->sym})) || g_sym_is_cabi(cs))
            return refuse(x, n, "a tail call involving a C-ABI function (this version)");
        return x->t->tailcall(x, n, ni);
    }
    default:
        if (g_op_kind(op) != G_OPK_PLAIN)
            return refuse(x, n, "the lowering has no case for a region or terminator (a bug)");
        if (x->isel && ni->nres > 0 && x->lazy[ni->res] != LZ_NO && x->lazy[ni->res] != LZ_SLOT) return true; /* at its uses */
        return x->t->plain(x, n, ni);
    }
}

bool l_region(l_ctx *x, uint32_t rg) {
    const g_regioninfo *ri = g_mod_rgn(x->g, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE && x->b != M_NONE; n = g_mod_node(x->g, (g_node){n})->next)
        if (!lower_node(x, n) || failed(x)) return false;
    return true;
}

/* ---- modules ----------------------------------------------------------------------------- */

static void pn_scan_symaddr(const g_mod *g, uint32_t rg, bool *pn) {
    const g_regioninfo *ri = g_mod_rgn(g, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(g, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(g, (g_node){n});
        if (ni->op == G_SYMADDR && ni->aux < g->syms.len) pn[ni->aux] = false;
        for (uint32_t k = 0; k < ni->nsub; k++) pn_scan_symaddr(g, ni->sub_rgn + k, pn);
    }
}

static bool pn_scan_tailcall(const g_mod *g, uint32_t rg, bool *pn) {
    bool changed = false;
    const g_regioninfo *ri = g_mod_rgn(g, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(g, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(g, (g_node){n});
        if (ni->op == G_TAILCALL && ni->aux < g->syms.len && pn[ni->aux]) {
            pn[ni->aux] = false;
            changed = true;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) changed |= pn_scan_tailcall(g, ni->sub_rgn + k, pn);
    }
    return changed;
}

static g_err compute_pn(const g_mod *g, const bool *exported, g_arena *a, bool **out) {
    uint32_t ns = g->syms.len;
    void *p;
    g_err e = g_arena_alloc(a, (size_t)ns + 1, 1, &p);
    if (e != G_OK) return e;
    bool *pn = p;
    for (uint32_t s = 0; s < ns; s++) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        pn[s] = si->kind == G_SK_FUNC && !g_sym_is_cabi(si) && !(exported && exported[s]);
    }
    pn[ns] = false;
    /* Internal functions whose address is taken may be called via calli (SysV/v0). */
    for (uint32_t s = 0; s < ns; s++) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        if (si->kind == G_SK_FUNC) pn_scan_symaddr(g, si->body, pn);
    }
    /* Fixed point: a non-pn function tail-calling a pn callee must not clobber r12..r15. */
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t s = 0; s < ns; s++) {
            const g_syminfo *si = g_mod_sym(g, (g_sym){s});
            if (si->kind == G_SK_FUNC && !pn[s]) changed |= pn_scan_tailcall(g, si->body, pn);
        }
    }
    *out = pn;
    return G_OK;
}

/* Adds the functions region rg calls or takes the address of to work, each once. */
static void reach(const g_mod *g, uint32_t rg, bool *dropped, uint32_t *work, uint32_t *nwork) {
    for (uint32_t n = g_mod_rgn(g, (g_region){rg})->first; n != G_NONE; n = g_mod_node(g, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(g, (g_node){n});
        if ((ni->op == G_CALL || ni->op == G_TAILCALL || ni->op == G_SYMADDR) && ni->aux < g->syms.len && dropped[ni->aux]) {
            dropped[ni->aux] = false;
            work[(*nwork)++] = ni->aux;
        }
        for (uint32_t k = 0; k < ni->nsub; k++) reach(g, ni->sub_rgn + k, dropped, work, nwork);
    }
}

/* *out: which functions nothing visible reaches, or null to keep all (see L_F_UNUSED). */
static g_err find_unused(const g_mod *g, const bool *exported, g_arena *a, bool **out) {
    uint32_t ns = g->syms.len, nwork = 0;
    void *p;
    g_err e = g_arena_alloc(a, (size_t)ns + 1, 1, &p);
    if (e != G_OK) return e;
    bool *dropped = p;
    if ((e = g_arena_alloc(a, ((size_t)ns + 1) * sizeof(uint32_t), alignof(uint32_t), &p)) != G_OK) return e;
    uint32_t *work = p;
    for (uint32_t s = 0; s < ns; s++) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        bool fn = si->kind == G_SK_FUNC, seen = exported ? exported[s] : si->exported;
        dropped[s] = fn && !seen;
        if (fn && seen) work[nwork++] = s;
    }
    if (nwork == 0) return G_OK;
    while (nwork > 0) reach(g, g_mod_sym(g, (g_sym){work[--nwork]})->body, dropped, work, &nwork);
    *out = dropped;
    return G_OK;
}

g_err l_lower(const l_lowering *t, const g_mod *g, m_mod *m, const bool *exported, uint32_t flags,
              g_arena *a, l_out *out) {
    if (t == nullptr || g == nullptr || m == nullptr || a == nullptr || out == nullptr || m->target != t->target())
        return G_ERR_INVALID_ARG;
    if (g->ptr_bits != 64) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    uint32_t ns = g->syms.len;
    void *p;
    g_err e;
    if ((e = g_arena_alloc(a, ((size_t)ns + 1) * sizeof(m_func *), 8, &p)) != G_OK) return e;
    out->funcs = p;
    memset(p, 0, ((size_t)ns + 1) * sizeof(m_func *));
    if ((e = g_arena_alloc(a, ((size_t)ns + 1) * sizeof(l_refusal), 8, &p)) != G_OK) return e;
    out->refused = p;
    if ((flags & L_F_UNUSED) && (e = find_unused(g, exported, a, &out->dropped)) != G_OK) return e;
    if (flags & L_F_PRESERVE_NONE) {
        if ((e = compute_pn(g, exported, a, &out->pn)) != G_OK) return e;
    }
    if ((e = g_arena_alloc(a, ((size_t)g->vals.len + 1) * sizeof(uint32_t), 8, &p)) != G_OK) return e;
    uint32_t *vmap = p;
    if ((e = g_arena_alloc(a, ((size_t)g->vals.len + 1) * sizeof(uint32_t), 8, &p)) != G_OK) return e;
    uint32_t *vhi = p;
    /* symbols in the same order, then the trap routine */
    for (uint32_t s = 0; s < ns; s++) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        m_symkind k = si->kind == G_SK_FUNC ? M_SK_FUNC : si->kind == G_SK_DATA ? M_SK_DATA : M_SK_EXTERN;
        uint32_t ms;
        if ((e = m_mod_sym(m, si->name, si->len, k, &ms)) != G_OK) return e;
    }
    uint8_t *lazy = nullptr;
    uint32_t *tab[4] = {nullptr, nullptr, nullptr, nullptr}; /* kb, slotk, uses, folds */
    if (flags & L_F_ISEL) {
        if ((e = g_arena_alloc(a, (size_t)g->vals.len + 1, 1, &p)) != G_OK) return e;
        lazy = p;
        for (unsigned k = 0; k < 4; k++) {
            if ((e = g_arena_alloc(a, ((size_t)g->vals.len + 1) * sizeof(uint32_t), 8, &p)) != G_OK) return e;
            tab[k] = p;
        }
    }
    uint32_t trap_sym, memcpy_sym, memset_sym;
    if ((e = m_mod_sym(m, L_TRAP_NAME, strlen(L_TRAP_NAME), M_SK_EXTERN, &trap_sym)) != G_OK ||
        (e = m_mod_sym(m, "memcpy", 6, M_SK_EXTERN, &memcpy_sym)) != G_OK ||
        (e = m_mod_sym(m, "memset", 6, M_SK_EXTERN, &memset_sym)) != G_OK)
        return e;
    uint32_t ctx_sym = M_NONE;
    for (uint32_t n = 0; n < g->nodes.len && ctx_sym == M_NONE; n++) {
        const g_op op = (g_op)g_mod_node(g, (g_node){n})->op;
        if (op != G_NEWCTX && op != G_SWAPCTX) continue;
        uint32_t at;
        if ((e = m_mod_sym(m, L_CTX_STACK, strlen(L_CTX_STACK), M_SK_FUNC, &ctx_sym)) != G_OK ||
            (e = m_mod_sym(m, L_CTX_START, strlen(L_CTX_START), M_SK_FUNC, &at)) != G_OK ||
            (e = m_mod_sym(m, L_CTX_SWAP, strlen(L_CTX_SWAP), M_SK_FUNC, &at)) != G_OK)
            return e;
        for (at = ctx_sym; at < m->syms.len; at++) ((m_sym *)g_vec_at(&m->syms, at))->local = true;
    }
    trap_recs recs = {0};
    g_vec_init(&recs.all, sizeof(trap_rec), alignof(trap_rec));
    for (uint32_t s = 0; s < ns; s++) {
        if (g_mod_sym(g, (g_sym){s})->kind != G_SK_FUNC || (out->dropped && out->dropped[s])) continue;
        const g_span span = g_mod_span(g, s);
        g_span_fill(&span, vmap, sizeof *vmap, 0xff);
        g_span_fill(&span, vhi, sizeof *vhi, 0xff);
        l_ctx x = {.t = t, .g = g, .m = m, .sym = s, .trap_sym = trap_sym, .memcpy_sym = memcpy_sym, .memset_sym = memset_sym, .ctx_sym = ctx_sym, .vmap = vmap, .vhi = vhi,
               .loc = M_NONE, .out = M_NONE, .in = M_NONE, .pn = out->pn,
               .cabi_sret = G_NONE, .cabi_sret_reg = M_NONE, .cabi_sret_slot = M_NONE, .a = a, .recs = &recs,
               .isel = lazy != nullptr, .lazy = lazy, .kb = tab[0], .slotk = tab[1], .uses = tab[2], .folds = tab[3],
               .of_val = G_NONE};
        bool done = true;
        if (x.isel) {
            g_span_fill(&span, lazy, sizeof *lazy, LZ_NO);
            for (unsigned k = 0; k < 4; k++) g_span_fill(&span, tab[k], sizeof *tab[k], k < 2 ? 0xff : 0);
            done = t->mark_lazy(&x, g_mod_sym(g, (g_sym){s})->body);
        }
        done = done && t->func(&x, s);
        if (done && x.isel && t->finish && x.err == G_OK) x.err = t->finish(m, x.f);
        if (x.err != G_OK) return x.err;
        if (done) out->funcs[s] = x.f;
        else out->refused[out->nrefused++] = (l_refusal){s, x.why_node, x.why ? x.why : "not lowered"};
    }
    return G_OK;
}
