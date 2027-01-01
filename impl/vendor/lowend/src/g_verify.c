/* g_verify.c - the G-IR verifier: checks a module against the rules listed in g_ir.h.
 *
 * Up to three walks per function. The first checks the structure (numbers in range, links, one
 * terminator at the end of each region, nesting depth) and trusts nothing; a function whose
 * structure is broken gets no second walk. The second walks the function in text order with
 * the set of visible values: a region sees its own parameters, the results of the nodes
 * before the current one in its list, and what its parent node's region saw at that node;
 * a node's results become visible after its regions, and everything a region defined is
 * dropped when the region ends. On that walk each node is checked for its counts, the state
 * token's place, dominance, the types its value shape asks for, and what its terminator or
 * call must match. The shapes are switched over with no default (see g_ops.h). A function
 * that passes both gets a third walk that follows each path's use of the state tokens.
 *
 * A rule's check calls bad() with the rule; nothing else decides whether a rule is broken,
 * so turning a rule off (G_VERIFY_OFF, used by tests/mutants.sh) silences exactly it.
 */
#include "g_ir.h"
#include "g_text.h"

#include <stdarg.h>
#include <string.h>

#define G_VERIFY_MAX_REPORTS 50u

#define G_VR_NAME_(id, s) #id,
#define G_VR_TEXT_(id, s) s,
static const char *const g_vr_names[G_VR_COUNT] = {G_VRULES(G_VR_NAME_)};
static const char *const g_vr_texts[G_VR_COUNT] = {G_VRULES(G_VR_TEXT_)};
#undef G_VR_NAME_
#undef G_VR_TEXT_

const char *g_vrule_name(g_vrule r) { return (unsigned)r < G_VR_COUNT ? g_vr_names[r] : "?"; }
const char *g_vrule_text(g_vrule r) { return (unsigned)r < G_VR_COUNT ? g_vr_texts[r] : "?"; }

typedef struct {
    const g_mod *m;
    g_sink *diag;
    uint32_t nerr;
    g_vrule first;
    uint32_t fn;        /* the function being checked, G_NONE between functions */
    uint32_t stamp;     /* this function's mark in numfn / seen */
    const g_ftypeinfo *ft; /* its type, when valid */
    bool broken;        /* a structural rule failed in this function */
    bool any_broken;    /* ... in any function: unreached nodes are then not reported */
    uint32_t *seen;     /* node -> stamp of the function that reached it, 0 if none */
    uint32_t *ord;      /* node -> its number in its function, from 1 */
    uint32_t nord;
    uint8_t *vis;       /* value -> visible at the current node */
    uint32_t *num;      /* value -> text number in function numfn[value] */
    uint32_t *numfn;
    uint32_t next;      /* the next text number */
    uint32_t maxdepth;  /* the deepest region of this function */
    uint32_t nst;       /* state tokens this function defines */
    uint32_t *pos;      /* value -> its place on the token stack of the third walk */
    g_err err;          /* the verifier's own failure (memory) */
} verifier;

/* ---- reports ---------------------------------------------------------------------------- */

/* What gives or takes values in a report: a symbol (@name as the text spells it) or words. */
typedef struct {
    uint32_t sym;     /* G_NONE: use text */
    const char *text;
} who;

static g_ty vty(const verifier *v, uint32_t val) { return (g_ty)g_mod_val(v->m, (g_val){val})->ty; }

static const g_nodeinfo *node_at(const verifier *v, uint32_t n) { return g_mod_node(v->m, (g_node){n}); }

static const g_regioninfo *rgn_at(const verifier *v, uint32_t r) { return g_mod_rgn(v->m, (g_region){r}); }

static uint32_t arg(const verifier *v, const g_nodeinfo *ni, uint32_t k) { return g_mod_arg(v->m, ni, k); }

static void put_val(verifier *v, uint32_t val) {
    bool known = val < v->m->vals.len;
    g_put(v->diag, known && vty(v, val) == G_TY_ST ? "$" : "%");
    if (known && v->numfn[val] == v->stamp && v->stamp != 0) {
        g_put_u64(v->diag, v->num[val]);
    } else {
        g_put(v->diag, "?");
        g_put_u64(v->diag, val);
    }
}

static void put_word(verifier *v, uint32_t n) {
    const g_nodeinfo *ni = node_at(v, n);
    g_op op = (g_op)ni->op;
    if (op == G_EXIT && ni->aux == 0) { g_put(v->diag, "yield"); return; }
    g_put(v->diag, g_op_name(op));
    if ((unsigned)op < G_OP_COUNT && g_op_subk(op) != G_SUBK_NONE) {
        g_put(v->diag, ".");
        g_put(v->diag, g_sub_name(g_op_subk(op), ni->sub));
        if (g_op_subk(op) == G_SUBK_RMW) {
            g_put(v->diag, ".");
            g_put(v->diag, g_sub_name(G_SUBK_ORDER, g_rmw_sub_order(ni->sub)));
        }
    }
    if (ni->flags & G_NF_NT) g_put(v->diag, ".nt");
}

/* node <k> '<word>', with the node's source location when it has one */
static void put_node(verifier *v, uint32_t n) {
    g_put(v->diag, "node ");
    g_put_u64(v->diag, v->ord[n]);
    g_put(v->diag, " '");
    put_word(v, n);
    g_put(v->diag, "'");
    const g_nodeinfo *ni = node_at(v, n);
    if (ni->loc != G_NONE && ni->loc < v->m->locs.len) {
        const g_locinfo *l = g_vec_at(&v->m->locs, ni->loc);
        if (l->file < v->m->files.len) {
            const char *f = *(const char *const *)g_vec_at(&v->m->files, l->file);
            g_put(v->diag, " at ");
            g_text_put_str(v->diag, f, strlen(f));
            g_put(v->diag, ":");
            g_put_u64(v->diag, l->line);
        }
    }
}

/* Reports that `rule` is broken at node n (G_NONE: the function, or the module when no
 * function is being checked). The format knows %v (a value number, unsigned), %t (a g_ty,
 * int), %u (unsigned), %U (uint64_t), %s (a string), %n (another node, unsigned) and %w (a
 * const who *). */
static void bad(verifier *v, g_vrule rule, uint32_t n, const char *fmt, ...) {
#ifdef G_VERIFY_OFF
    if (rule == G_VERIFY_OFF) return;
#endif
    if (v->nerr++ == 0) v->first = rule;
    if (v->diag == nullptr || v->nerr > G_VERIFY_MAX_REPORTS) return;
    g_sink *d = v->diag;
    if (v->fn != G_NONE) {
        const g_syminfo *s = g_mod_sym(v->m, (g_sym){v->fn});
        g_text_put_sym(d, s->name, s->len);
        g_put(d, ": ");
    }
    if (n != G_NONE) {
        put_node(v, n);
        g_put(d, ": ");
    }
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { g_putn(d, p, 1); continue; }
        switch (*++p) {
        case 'v': put_val(v, va_arg(ap, unsigned)); break;
        case 't': g_put(d, g_ty_name((g_ty)va_arg(ap, int))); break;
        case 'u': g_put_u64(d, va_arg(ap, unsigned)); break;
        case 'U': g_put_u64(d, va_arg(ap, uint64_t)); break;
        case 's': g_put(d, va_arg(ap, const char *)); break;
        case 'n': put_node(v, va_arg(ap, unsigned)); break;
        case 'w': {
            const who *w = va_arg(ap, const who *);
            if (w->sym == G_NONE) {
                g_put(d, w->text);
            } else {
                const g_syminfo *s = g_mod_sym(v->m, (g_sym){w->sym});
                g_text_put_sym(d, s->name, s->len);
            }
            break;
        }
        default: g_putn(d, p, 1); break;
        }
    }
    va_end(ap);
    g_put(d, "\n");
    if (v->nerr == G_VERIFY_MAX_REPORTS) g_put(d, "too many errors; stopping the report\n");
}

/* ---- types ------------------------------------------------------------------------------ */

static bool ty_ok(g_ty t) { return t > G_TY_NONE && t < G_TY_COUNT; }

static unsigned bits(const verifier *v, g_ty t) { return g_ty_bits(t, v->m->ptr_bits); }

static g_ty ptr_int(const verifier *v) { return v->m->ptr_bits == 32 ? G_TY_I32 : G_TY_I64; }

/* A type memory holds: neither i1 (a byte in memory is i8) nor st. */
static bool int_lanes(g_ty t) { return g_ty_is_lane(t) && g_ty_is_int(g_ty_elem(t)); }
static bool flt_lanes(g_ty t) { return g_ty_is_lane(t) && g_ty_is_float(g_ty_elem(t)); }
/* The integer operations that take lanes. */
static bool lane_op(g_op op) { return op == G_ADD || op == G_SUB || op == G_MUL || op == G_AND || op == G_OR || op == G_XOR; }

static bool storable(g_ty t) { return t != G_TY_I1 && t != G_TY_ST; }

static bool atomic_ty(g_ty t) { return (t >= G_TY_I8 && t <= G_TY_I64) || t == G_TY_PTR; }

static bool pow2(uint64_t a) { return a != 0 && (a & (a - 1)) == 0 && a <= (1u << 30); }

/* Are function type f's lists inside the type list? Silent: the symbol's own check reports. */
static bool ftype_sound(const g_mod *m, uint32_t f) {
    if (f >= m->ftypes.len) return false;
    const g_ftypeinfo *fi = g_mod_ftypeinfo(m, (g_ftype){f});
    return (uint64_t)fi->params + fi->nparams <= m->tys.len && (uint64_t)fi->results + fi->nres <= m->tys.len;
}

/* Is function type f well formed? Reports at node n when it is not. */
/* An extern's extensions: each i1, i8 and i16 has one (i1 zext), no other type has one. */
static void check_ext_one(verifier *v, uint32_t node, g_ty t, unsigned e, const char *what, uint32_t at) {
    bool narrow = t == G_TY_I1 || t == G_TY_I8 || t == G_TY_I16;
    if (e >= G_EXT_COUNT) bad(v, G_VR_EXT, node, "%s %u has no known extension", what, at);
    else if (narrow && e == G_EXT_NONE) bad(v, G_VR_EXT, node, "%s %u (%s) says no extension: write sext or zext", what, at, g_ty_name(t));
    else if (!narrow && e != G_EXT_NONE) bad(v, G_VR_EXT, node, "%s %u (%s) is not narrow and takes no extension", what, at, g_ty_name(t));
    else if (t == G_TY_I1 && e == G_EXT_SIGN) bad(v, G_VR_EXT, node, "%s %u (i1) takes zext, not sext", what, at);
}

static void check_ext(verifier *v, const g_syminfo *si) {
    const g_ftypeinfo *fi = g_mod_ftypeinfo(v->m, (g_ftype){si->ftype});
    for (uint32_t k = 0; k < fi->nparams + fi->nres; k++) {
        bool res = k >= fi->nparams;
        uint32_t at = res ? k - fi->nparams : k;
        g_ty t = res ? g_mod_ftype_result(v->m, fi, at) : g_mod_ftype_param(v->m, fi, at);
        unsigned e = si->ext ? si->ext[k] : G_EXT_NONE;
        check_ext_one(v, G_NONE, t, e, res ? "result" : "parameter", at);
    }
}

/* C functions pass no lanes (this version). */
static void check_no_lanes(verifier *v, uint32_t node, const g_ftypeinfo *fi) {
    for (uint32_t k = 0; k < fi->nparams + fi->nres; k++) {
        bool res = k >= fi->nparams;
        uint32_t at = res ? k - fi->nparams : k;
        g_ty t = res ? g_mod_ftype_result(v->m, fi, at) : g_mod_ftype_param(v->m, fi, at);
        if (g_ty_is_lane(t)) bad(v, G_VR_TY_LANE, node, "%s %u is %t; a C function takes and gives no lanes", res ? "result" : "parameter", at, (int)t);
    }
}

static uint32_t non_st_results(const g_mod *m, const g_ftypeinfo *fi) {
    uint32_t nv = 0;
    if ((uint64_t)fi->results + fi->nres > m->tys.len) return 0;
    for (uint32_t k = 0; k < fi->nres; k++)
        nv += g_mod_ftype_result(m, fi, k) != G_TY_ST;
    return nv;
}

static void check_struct(verifier *v, uint32_t si) {
    const g_mod *m = v->m;
    const g_structinfo *s = g_mod_structinfo(m, (g_struct){si});
    if (s->size == 0) bad(v, G_VR_STRUCT, G_NONE, "struct size is 0; a struct holds at least one byte");
    else if (!pow2(s->align)) bad(v, G_VR_STRUCT, G_NONE, "struct align=%u is not a power of two up to 2^30", s->align);
    else if (s->size % s->align != 0) bad(v, G_VR_STRUCT, G_NONE, "struct size=%U is not a multiple of align=%u", s->size, s->align);
    if (s->nfields == 0) {
        bad(v, G_VR_STRUCT, G_NONE, "struct has no fields");
        return;
    }
    if ((uint64_t)s->fields + s->nfields > m->sfields.len) {
        bad(v, G_VR_STRUCT, G_NONE, "struct fields lie outside the field list");
        return;
    }
    for (uint32_t k = 0; k < s->nfields; k++) {
        const g_sfield *fl = g_mod_sfield(m, s, k);
        g_ty ty = (g_ty)fl->ty;
        if (!ty_ok(ty) || ty == G_TY_ST || g_ty_is_lane(ty)) {
            bad(v, G_VR_STRUCT, G_NONE, "struct field %u has invalid type %t", k, (int)ty);
            continue;
        }
        if (fl->count == 0) {
            bad(v, G_VR_STRUCT, G_NONE, "struct field %u has count 0", k);
            continue;
        }
        uint64_t esz = (bits(v, ty) + 7) / 8;
        if (s->size != 0 && (fl->off > s->size || fl->count > (s->size - fl->off) / esz))
            bad(v, G_VR_STRUCT, G_NONE, "struct field %u lies past size=%U", k, s->size);
    }
}

static void check_pabi(verifier *v, uint32_t node, const g_ftypeinfo *fi, const g_pabi *pabi, bool allow_ext) {
    const g_mod *m = v->m;
    if (!pabi) return;
    for (uint32_t k = 0; k < fi->nparams; k++) {
        const g_pabi *pa = &pabi[k];
        if (!allow_ext && pa->ext != G_EXT_NONE)
            bad(v, G_VR_STRUCT, node, "parameter %u carries an extension here", k);
        if (pa->kind >= G_PABI_COUNT) {
            bad(v, G_VR_STRUCT, node, "parameter %u has no known ABI modifier", k);
            continue;
        }
        if (pa->kind == G_PABI_NONE) {
            if (pa->st != G_NONE) bad(v, G_VR_STRUCT, node, "parameter %u names a struct without byval or sret", k);
            continue;
        }
        g_ty t = g_mod_ftype_param(m, fi, k);
        if (t != G_TY_PTR) bad(v, G_VR_STRUCT, node, "parameter %u is %t; byval and sret take ptr", k, (int)t);
        if (pa->st >= m->structs.len) bad(v, G_VR_STRUCT, node, "parameter %u names struct %u, which does not exist", k, pa->st);
        if (pa->ext != G_EXT_NONE) bad(v, G_VR_STRUCT, node, "parameter %u cannot have both an extension and byval/sret", k);
        if (pa->kind == G_PABI_SRET) {
            if (k != 0) bad(v, G_VR_STRUCT, node, "sret must be parameter 0, not %u", k);
            uint32_t nv = non_st_results(m, fi);
            if (nv != 0) bad(v, G_VR_STRUCT, node, "a signature with sret gives no value besides st, not %u", nv);
        }
    }
}

static bool ftype_ok(verifier *v, uint32_t f, uint32_t n) {
    if (f >= v->m->ftypes.len) {
        bad(v, G_VR_FTYPE, n, "function type %u does not exist", f);
        return false;
    }
    const g_ftypeinfo *fi = g_mod_ftypeinfo(v->m, (g_ftype){f});
    if ((uint64_t)fi->params + fi->nparams > v->m->tys.len ||
        (uint64_t)fi->results + fi->nres > v->m->tys.len) {
        bad(v, G_VR_FTYPE, n, "function type %u lies outside the type list", f);
        return false;
    }
    for (int side = 0; side < 2; side++) {
        uint32_t cnt = side ? fi->nres : fi->nparams;
        for (uint32_t k = 0; k < cnt; k++) {
            g_ty t = side ? g_mod_ftype_result(v->m, fi, k) : g_mod_ftype_param(v->m, fi, k);
            const char *what = side ? "result" : "parameter";
            if (!ty_ok(t)) {
                bad(v, G_VR_FTYPE, n, "%s %u of the function type is not a type", what, k + 1);
                return false;
            }
            if (t == G_TY_ST && k + 1 != cnt) {
                bad(v, G_VR_FTYPE, n, "%s %u of the function type is st but not the last", what, k + 1);
                return false;
            }
        }
    }
    return true;
}

/* ---- the first walk: structure ---------------------------------------------------------- */

static const char *region_name(g_rkind k) {
    switch (k) {
    case G_RK_FUNC: return "body";
    case G_RK_BLOCK: return "block body";
    case G_RK_THEN: return "then region";
    case G_RK_ELSE: return "else region";
    case G_RK_CASE: return "case region";
    case G_RK_LOOP: return "loop body";
    }
    return "region";
}

static bool sub_ok(g_op op, unsigned sub) {
    switch (g_op_subk(op)) {
    case G_SUBK_NONE: return sub == 0 || g_op_has_class(op) || g_op_has_lane(op);
    case G_SUBK_ICMP: return sub < G_ICMP_COUNT;
    case G_SUBK_FCMP: return sub < G_FCMP_COUNT;
    case G_SUBK_ORDER: return sub < G_ORDER_COUNT;
    case G_SUBK_RMW: return g_rmw_sub_op((uint8_t)sub) < G_RMW_COUNT && g_rmw_sub_order((uint8_t)sub) < G_ORDER_COUNT;
    }
    return false;
}

static bool has_attr(g_op op, const char *key) {
    const char *list = g_op_form(op).attrs, *it;
    size_t len;
    while (g_form_next(&list, &it, &len)) if (g_form_is(it, len, key)) return true;
    return false;
}

/* The regions an operation holds, and their kinds. */
static bool regions_fit(g_op op, uint32_t nsub, uint32_t k, g_rkind kind) {
    switch (op) {
    case G_IF: return nsub == 2 && kind == (k == 0 ? G_RK_THEN : G_RK_ELSE);
    case G_LOOP: return nsub == 1 && kind == G_RK_LOOP;
    case G_BLOCK: return nsub == 1 && kind == G_RK_BLOCK;
    case G_SWITCH: return nsub >= 1 && kind == G_RK_CASE;
    default: return nsub == 0;
    }
}

static void s_region(verifier *v, uint32_t r, uint32_t parent, uint32_t depth);

/* One node's own fields; false when its regions may not be walked. */
static bool s_node(verifier *v, uint32_t n, uint32_t depth) {
    const g_mod *m = v->m;
    const g_nodeinfo *ni = node_at(v, n);
    g_op op = (g_op)ni->op;
    if ((unsigned)op >= G_OP_COUNT) {
        bad(v, G_VR_NODE, n, "operation %u does not exist", (unsigned)op);
        return false;
    }
    if (ni->flags & ~(unsigned)(G_NF_NT | G_NF_VOLATILE | G_NF_CABI)) {
        bad(v, G_VR_NODE, n, "unknown flags %u", (unsigned)ni->flags);
        return false;
    }
    if ((ni->flags & G_NF_CABI) && op != G_CALLI) {
        bad(v, G_VR_NODE, n, "'%s' cannot be calli.c", g_op_name(op));
        return false;
    }
    if ((ni->flags & G_NF_NT) && !g_op_shape(op, true).ok) {
        bad(v, G_VR_NODE, n, "'%s' has no .nt form", g_op_name(op));
        return false;
    }
    if ((ni->flags & G_NF_VOLATILE) && !has_attr(op, "volatile")) {
        bad(v, G_VR_NODE, n, "'%s' cannot be volatile", g_op_name(op));
        return false;
    }
    if (!sub_ok(op, ni->sub)) {
        bad(v, G_VR_NODE, n, "sub byte %u means nothing here", (unsigned)ni->sub);
        return false;
    }

    if ((uint64_t)ni->args + ni->nargs > m->args.len) {
        bad(v, G_VR_OPERANDS, n, "its operands lie outside the operand list");
        return false;
    }
    for (uint32_t k = 0; k < ni->nargs; k++) {
        if (arg(v, ni, k) >= m->vals.len) {
            bad(v, G_VR_OPERANDS, n, "operand %u is value %u, which does not exist", k + 1, arg(v, ni, k));
            return false;
        }
    }
    if ((uint64_t)ni->res + ni->nres > m->vals.len) {
        bad(v, G_VR_RESULTS, n, "its results lie outside the value list");
        return false;
    }
    for (uint32_t k = 0; k < ni->nres; k++) {
        const g_valinfo *vi = g_mod_val(m, (g_val){ni->res + k});
        if (vi->def != G_VD_RESULT || vi->at != n || vi->idx != k) {
            bad(v, G_VR_RESULTS, n, "result %u is not defined by this node", k + 1);
            return false;
        }
        if (!ty_ok((g_ty)vi->ty)) {
            bad(v, G_VR_VALTYPE, n, "result %u has no type", k + 1);
            return false;
        }
    }
    if (ni->ty != (ni->nres ? g_mod_val(m, (g_val){ni->res})->ty : G_TY_NONE))
        bad(v, G_VR_RESULTS, n, "the node's type is not its first result's");

    bool region = g_op_kind(op) == G_OPK_REGION;
    if (region != (ni->nsub > 0) || (ni->nsub > 0 && (uint64_t)ni->sub_rgn + ni->nsub > m->rgns.len)) {
        bad(v, G_VR_REGIONS, n, "holds %u regions", ni->nsub);
        return false;
    }
    if (ni->nsub > 0 && depth >= G_MAX_DEPTH) {
        bad(v, G_VR_DEPTH, n, "its regions nest deeper than %u", G_MAX_DEPTH);
        return false;
    }
    for (uint32_t k = 0; k < ni->nsub; k++) {
        uint32_t r = ni->sub_rgn + k;
        const g_regioninfo *ri = rgn_at(v, r);
        if (!regions_fit(op, ni->nsub, k, (g_rkind)ri->kind) || ri->parent != n) {
            bad(v, G_VR_REGIONS, n, "region %u is not one of its regions", k + 1);
            return false;
        }
    }
    for (uint32_t k = 0; k < ni->nsub; k++) s_region(v, ni->sub_rgn + k, n, depth + 1);
    return true;
}

/* Parameters of region r, a function body when parent is G_NONE. */
static bool s_params(verifier *v, uint32_t r, uint32_t parent) {
    const g_regioninfo *ri = rgn_at(v, r);
    g_vrule rule = parent == G_NONE ? G_VR_BODY : G_VR_REGIONS;
    if (ri->nparams > 0 && ri->kind != G_RK_FUNC && ri->kind != G_RK_LOOP) {
        bad(v, rule, parent, "its %s has parameters", region_name((g_rkind)ri->kind));
        return false;
    }
    if ((uint64_t)ri->params + ri->nparams > v->m->vals.len) {
        bad(v, rule, parent, "the parameters of its %s lie outside the value list", region_name((g_rkind)ri->kind));
        return false;
    }
    for (uint32_t k = 0; k < ri->nparams; k++) {
        const g_valinfo *vi = g_mod_val(v->m, (g_val){ri->params + k});
        if (vi->def != G_VD_PARAM || vi->at != r || vi->idx != k) {
            bad(v, rule, parent, "parameter %u of its %s is not defined by it", k + 1, region_name((g_rkind)ri->kind));
            return false;
        }
        if (!ty_ok((g_ty)vi->ty)) {
            bad(v, G_VR_VALTYPE, parent, "parameter %u of its %s has no type", k + 1, region_name((g_rkind)ri->kind));
            return false;
        }
    }
    return true;
}

static void s_region(verifier *v, uint32_t r, uint32_t parent, uint32_t depth) {
    const g_mod *m = v->m;
    const g_regioninfo *ri = rgn_at(v, r);
    if (depth > v->maxdepth) v->maxdepth = depth;
    const char *what = region_name((g_rkind)ri->kind);
    if (!s_params(v, r, parent)) { v->broken = true; return; }
    uint32_t prev = G_NONE;
    for (uint32_t n = ri->first; n != G_NONE;) {
        if (n >= m->nodes.len) {
            bad(v, G_VR_LINK, prev == G_NONE ? parent : prev, "the %s continues to node number %u, which does not exist",
                what, n);
            v->broken = true;
            return;
        }
        const g_nodeinfo *ni = node_at(v, n);
        if (v->seen[n] != 0) {
            bad(v, G_VR_LINK, prev == G_NONE ? parent : prev, "the %s reaches a node twice", what);
            v->broken = true;
            return;
        }
        v->seen[n] = v->stamp;
        v->ord[n] = ++v->nord;
        if (ni->rgn != r || ni->prev != prev) {
            bad(v, G_VR_LINK, n, "does not link back to its %s and the node before it", what);
            v->broken = true;
            return;
        }
        if (!s_node(v, n, depth)) { v->broken = true; return; }
        bool term = g_op_kind((g_op)ni->op) == G_OPK_TERM;
        if (term && ni->next != G_NONE) {
            bad(v, G_VR_TERM, n, "a terminator must end its %s", what);
            v->broken = true;
            return;
        }
        prev = n;
        n = ni->next;
    }
    if (prev == G_NONE) {
        bad(v, G_VR_TERM, parent, "its %s is empty; it must end with a terminator", what);
        v->broken = true;
    } else if (g_op_kind((g_op)node_at(v, prev)->op) != G_OPK_TERM) {
        bad(v, G_VR_TERM, prev, "the %s ends here without a terminator", what);
        v->broken = true;
    } else if (ri->last != prev) {
        bad(v, G_VR_LINK, prev, "the %s's last node is not the end of its list", what);
        v->broken = true;
    }
}

/* ---- the second walk: values ------------------------------------------------------------ */

static void number(verifier *v, uint32_t val) {
    v->num[val] = v->next++;
    v->numfn[val] = v->stamp;
    if (vty(v, val) == G_TY_ST) v->nst++;
}

/* `operand k (%v) is <t>, expected <what>` unless ok. */
static bool want(verifier *v, g_vrule rule, uint32_t n, uint32_t k, uint32_t val, bool ok, const char *what) {
    if (!ok) bad(v, rule, n, "operand %u (%v) is %t, expected %s", k + 1, val, (int)vty(v, val), what);
    return ok;
}

static bool want_ty(verifier *v, g_vrule rule, uint32_t n, uint32_t k, uint32_t val, g_ty t) {
    bool ok = vty(v, val) == t;
    if (!ok) bad(v, rule, n, "operand %u (%v) is %t, expected %t", k + 1, val, (int)vty(v, val), (int)t);
    return ok;
}

static bool want_res(verifier *v, g_vrule rule, uint32_t n, uint32_t k, g_ty t) {
    const g_nodeinfo *ni = node_at(v, n);
    uint32_t val = ni->res + k;
    bool ok = vty(v, val) == t;
    if (!ok) bad(v, rule, n, "result %u (%v) is %t, expected %t", k + 1, val, (int)vty(v, val), (int)t);
    return ok;
}

static bool want_res_is(verifier *v, g_vrule rule, uint32_t n, uint32_t k, bool ok, const char *what) {
    const g_nodeinfo *ni = node_at(v, n);
    uint32_t val = ni->res + k;
    if (!ok) bad(v, rule, n, "result %u (%v) is %t, expected %s", k + 1, val, (int)vty(v, val), what);
    return ok;
}

/* Values vals[0..cnt) against types tys[0..want) (from a function type or a node's results
 * or a region's parameters); `whose` names what gave the types. */
typedef struct {
    const g_mod *m;
    const uint8_t *ftys;   /* types from a function type, or */
    uint32_t first;        /* the first value whose types are wanted */
    uint32_t cnt;
} tylist;

static g_ty tl_at(const tylist *l, uint32_t k) {
    if (l->ftys) return (g_ty)l->ftys[k];
    return (g_ty)g_mod_val(l->m, (g_val){l->first + k})->ty;
}

static tylist tl_params(const g_mod *m, const g_ftypeinfo *f) {
    return (tylist){m, f->nparams ? g_vec_at(&m->tys, f->params) : nullptr, 0, f->nparams};
}

static tylist tl_results(const g_mod *m, const g_ftypeinfo *f) {
    return (tylist){m, f->nres ? g_vec_at(&m->tys, f->results) : nullptr, 0, f->nres};
}

static tylist tl_vals(const g_mod *m, uint32_t first, uint32_t cnt) { return (tylist){m, nullptr, first, cnt}; }

/* Operands [from, from + cnt) of node n against `want`; `noun` is what one operand is,
 * `whose` and `verb` what wants them ("the function", "returns"). */
static void match_args(verifier *v, g_vrule rule, uint32_t n, uint32_t from, uint32_t cnt, tylist want_l,
                       const char *noun, const who *whose, const char *verb) {
    const g_nodeinfo *ni = node_at(v, n);
    if (cnt != want_l.cnt) {
        bad(v, rule, n, "%s count is %u, %w %s %u", noun, cnt, whose, verb, want_l.cnt);
        return;
    }
    for (uint32_t k = 0; k < cnt; k++) {
        uint32_t val = arg(v, ni, from + k);
        g_ty t = tl_at(&want_l, k);
        if (vty(v, val) != t) {
            bad(v, rule, n, "%s %u (%v) is %t, %w %s %t", noun, k + 1, val, (int)vty(v, val), whose, verb, (int)t);
            return;
        }
    }
}

static void callee_results(verifier *v, uint32_t n, tylist want_l, const who *whose) {
    const g_nodeinfo *ni = node_at(v, n);
    if (ni->nres != want_l.cnt) {
        bad(v, G_VR_CALL_SIG, n, "result count is %u, %w gives %u", ni->nres, whose, want_l.cnt);
        return;
    }
    for (uint32_t k = 0; k < ni->nres; k++) {
        g_ty t = tl_at(&want_l, k);
        if (vty(v, ni->res + k) != t) {
            bad(v, G_VR_CALL_SIG, n, "result %u (%v) is %t, %w gives %t", k + 1, ni->res + k,
                (int)vty(v, ni->res + k), whose, (int)t);
            return;
        }
    }
}

/* The callee of call / tailcall: a function or extern whose type is valid; null otherwise. */
static const g_ftypeinfo *callee(verifier *v, uint32_t n) {
    const g_nodeinfo *ni = node_at(v, n);
    if (ni->aux >= v->m->syms.len) {
        bad(v, G_VR_SYMBOL, n, "symbol %u does not exist", ni->aux);
        return nullptr;
    }
    const g_syminfo *s = g_mod_sym(v->m, (g_sym){ni->aux});
    if (s->kind != G_SK_FUNC && s->kind != G_SK_EXTERN) {
        bad(v, G_VR_SYMBOL, n, "calls data, not a function");
        return nullptr;
    }
    if (!ftype_sound(v->m, s->ftype)) return nullptr; /* reported with the symbol */
    return g_mod_ftypeinfo(v->m, (g_ftype){s->ftype});
}

static void check_switch(verifier *v, uint32_t n, g_ty sel) {
    const g_nodeinfo *ni = node_at(v, n);
    uint32_t ncases = ni->nsub - 1;
    if ((uint64_t)ni->aux + ncases > v->m->consts.len) {
        bad(v, G_VR_SWITCH, n, "its case values lie outside the constant list");
        return;
    }
    unsigned b = g_ty_is_int(sel) ? bits(v, sel) : 128;
    for (uint32_t k = 0; k < ncases; k++) {
        const g_const *c = g_mod_const(v->m, ni->aux + k);
        bool fits = b >= 128 || (c->hi == 0 && (b >= 64 || (c->lo >> b) == 0));
        if (!fits) {
            bad(v, G_VR_SWITCH, n, "case %u does not fit %t", k + 1, (int)sel);
            return;
        }
        for (uint32_t j = 0; j < k; j++) {
            const g_const *d = g_mod_const(v->m, ni->aux + j);
            if (c->lo == d->lo && c->hi == d->hi) {
                char buf[G_TEXT_NUM_MAX];
                buf[g_text_int(buf, c->lo, c->hi, b)] = '\0';
                bad(v, G_VR_SWITCH, n, "case %s appears twice", buf);
                return;
            }
        }
    }
}

static void check_trap(verifier *v, uint32_t n) {
    const g_nodeinfo *ni = node_at(v, n);
    if (ni->aux >= v->m->traps.len) bad(v, G_VR_TRAP, n, "trap %u does not exist", ni->aux);
}

static void check_const(verifier *v, uint32_t n) {
    const g_nodeinfo *ni = node_at(v, n);
    g_ty t = (g_ty)ni->ty;
    if (!g_ty_is_int(t) && !g_ty_is_float(t)) {
        bad(v, G_VR_CONST, n, "a constant of type %t", (int)t);
        return;
    }
    if (ni->aux >= v->m->consts.len) {
        bad(v, G_VR_CONST, n, "constant %u does not exist", ni->aux);
        return;
    }
    const g_const *c = g_mod_const(v->m, ni->aux);
    unsigned b = g_ty_is_int(t) ? bits(v, t) : (t == G_TY_F32 ? 32 : 64);
    bool fits = b == 128 || (c->hi == 0 && (b == 64 || (c->lo >> b) == 0));
    if (!fits) bad(v, G_VR_CONST, n, "the constant does not fit %t", (int)t);
}

/* The type the operation's text form fixes for result k, G_TY_NONE when it fixes none. */
static g_ty form_result(g_op op, uint32_t k) {
    const char *list = g_op_form(op).results, *it;
    size_t len;
    for (uint32_t i = 0; g_form_next(&list, &it, &len); i++) {
        if (i != k) continue;
        g_ty t;
        return g_ty_by_name(it, len, &t) == G_OK ? t : G_TY_NONE;
    }
    return G_TY_NONE;
}

/* Values of a terminator against the results of node `to` (exit) or the parameters of a
 * loop body (next) or the function's results (return). */
static void check_term(verifier *v, uint32_t n, uint32_t r) {
    const g_mod *m = v->m;
    const g_nodeinfo *ni = node_at(v, n);
    g_op op = (g_op)ni->op;
    if (op == G_EXIT) {
        uint32_t t = r;
        for (uint32_t k = 0; k < ni->aux; k++) {
            uint32_t pn = rgn_at(v, t)->parent;
            if (pn == G_NONE) {
                bad(v, G_VR_EXIT, n, "exit %u leaves the function; return ends it", ni->aux);
                return;
            }
            t = node_at(v, pn)->rgn;
        }
        const g_regioninfo *ti = rgn_at(v, t);
        if (ti->kind == G_RK_FUNC) {
            bad(v, G_VR_EXIT, n, "exit %u ends the function body; return ends it", ni->aux);
            return;
        }
        const g_nodeinfo *to = node_at(v, ti->parent);
        const g_nodeinfo *self = ni;
        if (self->nargs != to->nres) {
            bad(v, G_VR_EXIT_VALS, n, "value count is %u, %n gives %u", self->nargs, ti->parent, to->nres);
            return;
        }
        for (uint32_t k = 0; k < self->nargs; k++) {
            uint32_t val = arg(v, self, k);
            g_ty want_t = (g_ty)g_mod_val(m, (g_val){to->res + k})->ty;
            if (vty(v, val) != want_t) {
                bad(v, G_VR_EXIT_VALS, n, "value %u (%v) is %t, %n gives %t", k + 1, val,
                    (int)vty(v, val), ti->parent, (int)want_t);
                return;
            }
        }
    } else if (op == G_NEXT) {
        const g_regioninfo *ri = rgn_at(v, r);
        if (ri->kind != G_RK_LOOP) {
            bad(v, G_VR_NEXT, n, "next must end a loop body, not a %s", region_name((g_rkind)ri->kind));
            return;
        }
        const who body = {G_NONE, "the loop body"};
        match_args(v, G_VR_NEXT, n, 0, ni->nargs, tl_vals(m, ri->params, ri->nparams), "value", &body, "takes");
    } else if (op == G_RETURN) {
        const who fn = {G_NONE, "the function"};
        if (v->ft) match_args(v, G_VR_RETURN, n, 0, ni->nargs, tl_results(m, v->ft), "value", &fn, "returns");
    }
}

/* Checks one node; operand counts and kinds were checked by the first walk. */
static void check_node(verifier *v, uint32_t n, uint32_t r) {
    const g_mod *m = v->m;
    const g_nodeinfo *ni = node_at(v, n);
    g_op op = (g_op)ni->op;
    bool nt = (ni->flags & G_NF_NT) != 0;
    g_shape sh = g_op_shape(op, nt);
    uint32_t st = sh.state ? 1u : 0u;
    bool term = g_op_kind(op) == G_OPK_TERM;

    bool counts = sh.nargs >= 0 ? ni->nargs == (uint32_t)sh.nargs + st : ni->nargs >= st;
    if (!counts) {
        if (sh.nargs >= 0) bad(v, G_VR_ARITY, n, "operand count is %u, expected %u", ni->nargs, (unsigned)sh.nargs + st);
        else bad(v, G_VR_ARITY, n, "operand count is %u, expected at least %u", ni->nargs, st);
    }
    bool rcounts = term ? ni->nres == 0 : sh.nres >= 0 ? ni->nres == (uint32_t)sh.nres + st : ni->nres >= st;
    if (!rcounts) {
        uint32_t want_r = term ? 0 : sh.nres >= 0 ? (uint32_t)sh.nres + st : st;
        bad(v, G_VR_ARITY, n, sh.nres >= 0 || term ? "result count is %u, expected %u" : "result count is %u, expected at least %u",
            ni->nres, want_r);
    }

    for (uint32_t k = 0; k < ni->nargs; k++) {
        uint32_t val = arg(v, ni, k);
        if (!v->vis[val]) bad(v, G_VR_DOM, n, "uses %v, which is not visible here", val);
    }
    if (!counts || !rcounts) return;

    if (st) {
        uint32_t last = arg(v, ni, ni->nargs - 1);
        if (vty(v, last) != G_TY_ST) {
            bad(v, G_VR_STATE, n, "its last operand (%v) is %t, expected the state token", last, (int)vty(v, last));
            return;
        }
        if (!term && vty(v, ni->res + ni->nres - 1) != G_TY_ST) {
            bad(v, G_VR_STATE, n, "its last result (%v) is %t, expected the state token", ni->res + ni->nres - 1,
                (int)vty(v, ni->res + ni->nres - 1));
            return;
        }
    }

    uint32_t a0 = ni->nargs > 0 ? arg(v, ni, 0) : G_NONE;
    uint32_t a1 = ni->nargs > 1 ? arg(v, ni, 1) : G_NONE;
    uint32_t a2 = ni->nargs > 2 ? arg(v, ni, 2) : G_NONE;
    g_ty t0 = a0 != G_NONE ? vty(v, a0) : G_TY_NONE;
    g_ty r0 = ni->nres > 0 ? vty(v, ni->res) : G_TY_NONE;
    g_ty pint = ptr_int(v);

    switch (g_op_sig(op)) {
    case G_SIG_CONST:
        check_const(v, n);
        break;
    case G_SIG_INT_BIN:
    case G_SIG_INT_OVF:
        if (int_lanes(t0) && lane_op(op)) { /* each lane by itself */
            if (want_ty(v, G_VR_TY_INT, n, 1, a1, t0)) (void)want_res(v, G_VR_TY_INT, n, 0, t0);
            break;
        }
        if (!want(v, G_VR_TY_INT, n, 0, a0, g_ty_is_int(t0), lane_op(op) ? "an integer or lanes of integers" : "an integer")) break;
        if (!want_ty(v, G_VR_TY_INT, n, 1, a1, t0)) break;
        if (!want_res(v, G_VR_TY_INT, n, 0, t0)) break;
        if (g_op_sig(op) == G_SIG_INT_OVF) (void)want_res(v, G_VR_TY_INT, n, 1, G_TY_I1);
        break;
    case G_SIG_INT_UN:
        if (!want(v, G_VR_TY_INT, n, 0, a0, g_ty_is_int(t0), "an integer")) break;
        (void)want_res(v, G_VR_TY_INT, n, 0, t0);
        break;
    case G_SIG_FLT_BIN:
        if (!want(v, G_VR_TY_FLOAT, n, 0, a0, g_ty_is_float(t0) || flt_lanes(t0), "a float or lanes of floats")) break;
        if (!want_ty(v, G_VR_TY_FLOAT, n, 1, a1, t0)) break;
        (void)want_res(v, G_VR_TY_FLOAT, n, 0, t0);
        break;
    case G_SIG_FLT_UN:
        if (!want(v, G_VR_TY_FLOAT, n, 0, a0, g_ty_is_float(t0) || flt_lanes(t0), "a float or lanes of floats")) break;
        (void)want_res(v, G_VR_TY_FLOAT, n, 0, t0);
        break;
    case G_SIG_ICMP:
        if (!want(v, G_VR_TY_CMP, n, 0, a0, g_ty_is_int(t0) || t0 == G_TY_PTR, "an integer or ptr")) break;
        if (!want_ty(v, G_VR_TY_CMP, n, 1, a1, t0)) break;
        (void)want_res(v, G_VR_TY_CMP, n, 0, G_TY_I1);
        break;
    case G_SIG_FCMP:
        if (!want(v, G_VR_TY_CMP, n, 0, a0, g_ty_is_float(t0), "a float")) break;
        if (!want_ty(v, G_VR_TY_CMP, n, 1, a1, t0)) break;
        (void)want_res(v, G_VR_TY_CMP, n, 0, G_TY_I1);
        break;
    case G_SIG_SELECT: {
        if (!want_ty(v, G_VR_TY_SELECT, n, 0, a0, G_TY_I1)) break;
        g_ty t1 = vty(v, a1);
        if (!want(v, G_VR_TY_SELECT, n, 1, a1, t1 != G_TY_ST, "a value that is not st")) break;
        if (!want_ty(v, G_VR_TY_SELECT, n, 2, a2, t1)) break;
        (void)want_res(v, G_VR_TY_SELECT, n, 0, t1);
        break;
    }
    case G_SIG_EXT:
    case G_SIG_TRUNC: {
        if (!want(v, G_VR_TY_CONV, n, 0, a0, g_ty_is_int(t0), "an integer")) break;
        bool wider = g_op_sig(op) == G_SIG_EXT;
        bool ok = g_ty_is_int(r0) && (wider ? bits(v, r0) > bits(v, t0) : bits(v, r0) < bits(v, t0));
        (void)want_res_is(v, G_VR_TY_CONV, n, 0, ok, wider ? "a wider integer" : "a narrower integer");
        break;
    }
    case G_SIG_FTOI:
        if (!want(v, G_VR_TY_CONV, n, 0, a0, g_ty_is_float(t0), "a float")) break;
        (void)want_res_is(v, G_VR_TY_CONV, n, 0, g_ty_is_int(r0), "an integer");
        break;
    case G_SIG_ITOF:
        if (!want(v, G_VR_TY_CONV, n, 0, a0, g_ty_is_int(t0), "an integer")) break;
        (void)want_res_is(v, G_VR_TY_CONV, n, 0, g_ty_is_float(r0), "a float");
        break;
    case G_SIG_FRESIZE: {
        g_ty to = form_result(op, 0);
        if (!want_ty(v, G_VR_TY_CONV, n, 0, a0, to == G_TY_F64 ? G_TY_F32 : G_TY_F64)) break;
        (void)want_res(v, G_VR_TY_CONV, n, 0, to);
        break;
    }
    case G_SIG_BITCAST: {
        bool in = t0 != G_TY_PTR && t0 != G_TY_ST;
        if (!want(v, G_VR_TY_CONV, n, 0, a0, in, "a type that is not ptr or st")) break;
        bool out = r0 != G_TY_PTR && r0 != G_TY_ST && r0 != t0 && bits(v, r0) == bits(v, t0);
        (void)want_res_is(v, G_VR_TY_CONV, n, 0, out, "another type of the same width, not ptr or st");
        break;
    }
    case G_SIG_LOAD:
    case G_SIG_STORE: {
        bool atomic = g_op_subk(op) == G_SUBK_ORDER;
        bool load = g_op_sig(op) == G_SIG_LOAD;
        g_vrule rule = atomic ? G_VR_TY_ATOMIC : G_VR_TY_MEM;
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        g_ty t = load ? r0 : vty(v, a1);
        bool ok = atomic ? atomic_ty(t) : storable(t);
        const char *what = atomic ? "i8, i16, i32, i64 or ptr" : "a type memory holds, not i1 or st";
        if (load ? !want_res_is(v, rule, n, 0, ok, what) : !want(v, rule, n, 1, a1, ok, what)) break;
        if (atomic) {
            g_order o = (g_order)ni->sub;
            bool bad_o = load ? (o == G_ORDER_RELEASE || o == G_ORDER_ACQ_REL)
                              : (o == G_ORDER_ACQUIRE || o == G_ORDER_ACQ_REL);
            if (bad_o) bad(v, G_VR_TY_ATOMIC, n, "an atomic %s cannot be %s", load ? "load" : "store",
                           g_sub_name(G_SUBK_ORDER, o));
        } else if (!pow2(ni->aux)) {
            bad(v, G_VR_ALIGN, n, "align=%u is not a power of two up to 2^30", ni->aux);
        }
        break;
    }
    case G_SIG_MEMCPY:
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        if (!want_ty(v, G_VR_TY_MEM, n, 1, a1, G_TY_PTR)) break;
        (void)want_ty(v, G_VR_TY_MEM, n, 2, a2, pint);
        break;
    case G_SIG_MEMSET:
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        if (!want_ty(v, G_VR_TY_MEM, n, 1, a1, G_TY_I8)) break;
        (void)want_ty(v, G_VR_TY_MEM, n, 2, a2, pint);
        break;
    case G_SIG_NEWCTX:
        for (uint32_t k = 0; k < 5; k++)
            if (!want_ty(v, G_VR_TY_MEM, n, k, g_mod_arg(m, ni, k), k == 2 ? pint : G_TY_PTR)) break;
        break;
    case G_SIG_SWAPCTX:
        if (want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) (void)want_ty(v, G_VR_TY_MEM, n, 1, a1, G_TY_PTR);
        break;
    case G_SIG_SLOT: {
        if (!want_res(v, G_VR_TY_MEM, n, 0, G_TY_PTR)) break;
        if (ni->aux >= m->consts.len) {
            bad(v, G_VR_ALIGN, n, "its size and alignment (constant %u) do not exist", ni->aux);
            break;
        }
        const g_const *c = g_mod_const(m, ni->aux);
        if (c->lo == 0) bad(v, G_VR_ALIGN, n, "size=0; a slot holds at least one byte");
        else if (!pow2(c->hi)) bad(v, G_VR_ALIGN, n, "align=%U is not a power of two up to 2^30", c->hi);
        break;
    }
    case G_SIG_SYMADDR:
        if (ni->aux >= m->syms.len) bad(v, G_VR_SYMBOL, n, "symbol %u does not exist", ni->aux);
        else (void)want_res(v, G_VR_TY_MEM, n, 0, G_TY_PTR);
        break;
    case G_SIG_PTRADD:
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        if (!want_ty(v, G_VR_TY_MEM, n, 1, a1, pint)) break;
        (void)want_res(v, G_VR_TY_MEM, n, 0, G_TY_PTR);
        break;
    case G_SIG_ARMW: {
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        g_ty t = vty(v, a1);
        bool xchg = g_rmw_sub_op(ni->sub) == G_RMW_XCHG;
        bool ok = xchg ? atomic_ty(t) : atomic_ty(t) && t != G_TY_PTR;
        if (!want(v, G_VR_TY_ATOMIC, n, 1, a1, ok, xchg ? "i8, i16, i32, i64 or ptr" : "i8, i16, i32 or i64")) break;
        (void)want_res(v, G_VR_TY_ATOMIC, n, 0, t);
        break;
    }
    case G_SIG_ACAS: {
        if (!want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) break;
        g_ty t = vty(v, a1);
        if (!want(v, G_VR_TY_ATOMIC, n, 1, a1, atomic_ty(t), "i8, i16, i32, i64 or ptr")) break;
        if (!want_ty(v, G_VR_TY_ATOMIC, n, 2, a2, t)) break;
        if (!want_res(v, G_VR_TY_ATOMIC, n, 0, t)) break;
        (void)want_res(v, G_VR_TY_ATOMIC, n, 1, G_TY_I1);
        break;
    }
    case G_SIG_FENCE:
        break;
    case G_SIG_TRAPIF:
        (void)want_ty(v, G_VR_TY_COND, n, 0, a0, G_TY_I1);
        check_trap(v, n);
        break;
    case G_SIG_FACT: {
        unsigned w = g_ty_is_int(t0) ? g_ty_bits(t0, m->ptr_bits) : 0;
        if (!want(v, G_VR_FACT, n, 0, a0, w != 0 && w <= 64, "an integer of at most 64 bits")) break;
        if (ni->aux >= m->facts.len) { bad(v, G_VR_FACT, n, "its bounds (%u) do not exist", ni->aux); break; }
        const g_factinfo *f = g_vec_at(&m->facts, ni->aux);
        if (w < 64 && (f->lo >> w || f->hi >> w)) bad(v, G_VR_FACT, n, "its bounds do not fit %t", (int)t0);
        break;
    }
    case G_SIG_READABLE:
        if (want_ty(v, G_VR_TY_MEM, n, 0, a0, G_TY_PTR)) (void)want_ty(v, G_VR_TY_MEM, n, 1, a1, G_TY_I64);
        break;
    case G_SIG_IF:
        (void)want_ty(v, G_VR_TY_COND, n, 0, a0, G_TY_I1);
        break;
    case G_SIG_SWITCH:
        if (want(v, G_VR_TY_COND, n, 0, a0, g_ty_is_int(t0), "an integer")) check_switch(v, n, t0);
        break;
    case G_SIG_LICMP:
    case G_SIG_LFCMP: {
        bool fl = g_op_sig(op) == G_SIG_LFCMP;
        if (!want(v, G_VR_TY_LANE, n, 0, a0, fl ? flt_lanes(t0) : int_lanes(t0), fl ? "lanes of floats" : "lanes of integers")) break;
        if (!want_ty(v, G_VR_TY_LANE, n, 1, a1, t0)) break;
        (void)want_res(v, G_VR_TY_LANE, n, 0, g_ty_lane_mask(t0));
        break;
    }
    case G_SIG_VSEL: {
        g_ty t1 = vty(v, a1);
        if (!want(v, G_VR_TY_LANE, n, 1, a1, g_ty_is_lane(t1), "a lane type")) break;
        if (!want_ty(v, G_VR_TY_LANE, n, 0, a0, g_ty_lane_mask(t1))) break;
        if (!want_ty(v, G_VR_TY_LANE, n, 2, a2, t1)) break;
        (void)want_res(v, G_VR_TY_LANE, n, 0, t1);
        break;
    }
    case G_SIG_SPLAT:
        if (!want_res_is(v, G_VR_TY_LANE, n, 0, g_ty_is_lane(r0), "a lane type")) break;
        (void)want_ty(v, G_VR_TY_LANE, n, 0, a0, g_ty_elem(r0));
        break;
    case G_SIG_EXTRACT:
    case G_SIG_INSERT:
        if (!want(v, G_VR_TY_LANE, n, 0, a0, g_ty_is_lane(t0), "a lane type")) break;
        if (ni->sub >= g_ty_lanes(t0)) bad(v, G_VR_TY_LANE, n, "lane=%u, %t has %u lanes", (unsigned)ni->sub, (int)t0, g_ty_lanes(t0));
        if (g_op_sig(op) == G_SIG_INSERT && !want_ty(v, G_VR_TY_LANE, n, 1, a1, g_ty_elem(t0))) break;
        (void)want_res(v, G_VR_TY_LANE, n, 0, g_op_sig(op) == G_SIG_INSERT ? t0 : g_ty_elem(t0));
        break;
    case G_SIG_SHUFFLE:
        if (!want_ty(v, G_VR_TY_LANE, n, 0, a0, G_TY_V16I8)) break;
        if (!want_ty(v, G_VR_TY_LANE, n, 1, a1, G_TY_V16I8)) break;
        (void)want_res(v, G_VR_TY_LANE, n, 0, G_TY_V16I8);
        break;
    case G_SIG_CALL:
    case G_SIG_TAILCALL: {
        const g_ftypeinfo *f = callee(v, n);
        if (f == nullptr) break;
        const who w = {ni->aux, nullptr};
        match_args(v, G_VR_CALL_SIG, n, 0, ni->nargs, tl_params(m, f), "argument", &w, "takes");
        if (op == G_CALL) {
            callee_results(v, n, tl_results(m, f), &w);
        } else if (v->ft) {
            tylist mine = tl_results(m, v->ft), its = tl_results(m, f);
            bool same = mine.cnt == its.cnt;
            for (uint32_t k = 0; same && k < mine.cnt; k++) same = tl_at(&mine, k) == tl_at(&its, k);
            if (!same) bad(v, G_VR_TAILCALL, n, "%w does not give the function's results", &w);
        }
        break;
    }
    case G_SIG_CALLI: {
        if (!want(v, G_VR_CALL_SIG, n, 0, a0, t0 == G_TY_PTR, "ptr (the address called)")) break;
        if (!ftype_ok(v, ni->aux, n)) break;
        const g_ftypeinfo *f = g_mod_ftypeinfo(m, (g_ftype){ni->aux});
        const who w = {G_NONE, "its function type"};
        match_args(v, G_VR_CALL_SIG, n, 1, ni->nargs - 1, tl_params(m, f), "argument", &w, "takes");
        callee_results(v, n, tl_results(m, f), &w);
        if (ni->flags & G_NF_CABI) {
            check_no_lanes(v, n, f);
            for (uint32_t k = 0; k < f->nparams; k++) {
                g_ty pt = g_mod_ftype_param(m, f, k);
                unsigned e = f->pabi ? f->pabi[k].ext : G_EXT_NONE;
                check_ext_one(v, n, pt, e, "argument", k);
            }
            if (f->pabi) check_pabi(v, n, f, f->pabi, true);
            uint32_t nv = non_st_results(m, f);
            if (nv > 1)
                bad(v, G_VR_CALL_SIG, n, "calli.c gives at most one value besides st (C returns one), not %u", nv);
        } else if (f->pabi != nullptr) {
            bad(v, G_VR_STRUCT, n, "only calli.c carries argument ABI modifiers");
        }
        break;
    }
    case G_SIG_LOOP: {
        const g_regioninfo *body = rgn_at(v, ni->sub_rgn);
        const who w = {G_NONE, "the loop body"};
        match_args(v, G_VR_LOOP, n, 0, ni->nargs, tl_vals(m, body->params, body->nparams), "initial value", &w,
                   "takes");
        break;
    }
    case G_SIG_BLOCK:
        break;
    case G_SIG_VALS:
        check_term(v, n, r);
        break;
    case G_SIG_TRAP:
        check_trap(v, n);
        break;
    case G_SIG_COUNT:
        break;
    }
}

static void walk_region(verifier *v, uint32_t r) {
    const g_regioninfo *ri = rgn_at(v, r);
    for (uint32_t k = 0; k < ri->nparams; k++) v->vis[ri->params + k] = 1;
    for (uint32_t n = ri->first; n != G_NONE; n = node_at(v, n)->next) {
        const g_nodeinfo *ni = node_at(v, n);
        for (uint32_t k = 0; k < ni->nres; k++) number(v, ni->res + k);
        if (ni->op == G_LOOP) {
            const g_regioninfo *body = rgn_at(v, ni->sub_rgn);
            for (uint32_t k = 0; k < body->nparams; k++) number(v, body->params + k);
        }
        check_node(v, n, r);
        for (uint32_t k = 0; k < ni->nsub; k++) walk_region(v, ni->sub_rgn + k);
        for (uint32_t k = 0; k < ni->nres; k++) v->vis[ni->res + k] = 1;
    }
    for (uint32_t k = 0; k < ri->nparams; k++) v->vis[ri->params + k] = 0;
    for (uint32_t n = ri->first; n != G_NONE; n = node_at(v, n)->next) {
        const g_nodeinfo *ni = node_at(v, n);
        for (uint32_t k = 0; k < ni->nres; k++) v->vis[ni->res + k] = 0;
    }
}

/* ---- the third walk: state tokens ------------------------------------------------------- */

/* Each path of a function uses each state token at most once, and uses it before the path
 * leaves the region that defines the token. The walk follows the regions in text order. Where
 * paths meet (after a region node) it keeps two sets of used tokens: any, used on some path
 * that arrives, for LINEAR (one more use is a second use on that path); all, used on every
 * path that arrives, for DROP (a token missing from it is unused on some path). Tokens get
 * places on a stack as they are defined and give them back when their region ends, so a set
 * needs only as many bits as the deepest stack. Per region depth d: any and all of the path
 * inside the region at d; their joins over the paths that leave the region at d (yield, or an
 * exit from deeper) and go on after its node, unreached until one does; and ent, any when a
 * loop body at d begins. A loop's next goes back to ent: a token from outside the body used
 * since then would be used again on the next round. Values defined in the body are new each
 * round. While STATE and CALL_SIG hold, every node that takes a token gives one back, so only
 * one token is live at a time and any and all agree; all is kept so DROP does not rest on
 * those rules. */
typedef struct {
    uint32_t words;     /* per set */
    uint64_t *sets;     /* (maxdepth + 1) * T_SETS sets */
    bool *reach;        /* depth -> the joins were reached */
    uint32_t *mark;     /* depth -> stack height when its region began */
    uint32_t *stack;    /* place -> value */
    uint32_t top;
} tokens;

#define T_ANY 0u
#define T_ALL 1u
#define T_JANY 2u
#define T_JALL 3u
#define T_ENT 4u
#define T_SETS 5u

static uint64_t *t_set(tokens *t, uint32_t depth, unsigned which) {
    return t->sets + ((size_t)depth * T_SETS + which) * t->words;
}

static bool t_has(const uint64_t *set, uint32_t p) { return (set[p / 64] >> (p % 64)) & 1u; }
static void t_put(uint64_t *set, uint32_t p) { set[p / 64] |= 1ull << (p % 64); }
static void t_copy(tokens *t, uint64_t *to, const uint64_t *from) { memcpy(to, from, t->words * sizeof(uint64_t)); }

static void t_push(verifier *v, tokens *t, uint32_t depth, uint32_t val) {
    if (vty(v, val) != G_TY_ST) return;
    uint32_t p = t->top++;
    t->stack[p] = val;
    v->pos[val] = p;
    t_set(t, depth, T_ANY)[p / 64] &= ~(1ull << (p % 64));
    t_set(t, depth, T_ALL)[p / 64] &= ~(1ull << (p % 64));
}

/* Marks the node's token operands used; a second use on some path is reported once. */
static void t_use(verifier *v, tokens *t, uint32_t depth, uint32_t n) {
    const g_nodeinfo *ni = node_at(v, n);
    uint64_t *any = t_set(t, depth, T_ANY), *all = t_set(t, depth, T_ALL);
    bool told = false;
    for (uint32_t k = 0; k < ni->nargs; k++) {
        uint32_t val = arg(v, ni, k);
        if (vty(v, val) != G_TY_ST) continue;
        uint32_t p = v->pos[val];
        if (v->numfn[val] != v->stamp || p >= t->top || t->stack[p] != val) continue; /* DOM's report */
        if (t_has(any, p) && !told) {
            bad(v, G_VR_LINEAR, n, "uses %v, which this path has used already", val);
            told = true;
        }
        t_put(any, p);
        t_put(all, p);
    }
}

/* The path leaves the regions from depth `to` to here: their tokens must have been used. */
static void t_leave(verifier *v, tokens *t, uint32_t depth, uint32_t n, uint32_t to) {
    const uint64_t *all = t_set(t, depth, T_ALL);
    for (uint32_t p = t->mark[to]; p < t->top; p++) {
        if (!t_has(all, p)) {
            bad(v, G_VR_DROP, n, "leaves %v unused on this path", t->stack[p]);
            return;
        }
    }
}

/* The path goes on after the node of the region at depth `to`; only the places below the
 * region's mark (tokens defined outside it) carry over. */
static void t_join(tokens *t, uint32_t depth, uint32_t to) {
    const uint64_t *any = t_set(t, depth, T_ANY), *all = t_set(t, depth, T_ALL);
    uint64_t *jany = t_set(t, to, T_JANY), *jall = t_set(t, to, T_JALL);
    uint32_t keep = t->mark[to];
    for (uint32_t w = 0; w < t->words; w++) {
        uint64_t m = (uint64_t)w * 64 >= keep ? 0 : keep - (uint64_t)w * 64 >= 64 ? ~0ull : (1ull << (keep - w * 64)) - 1;
        jany[w] |= any[w] & m;
        jall[w] = t->reach[to] ? jall[w] & all[w] & m : all[w] & m;
    }
    t->reach[to] = true;
}

static void t_region(verifier *v, tokens *t, uint32_t r, uint32_t depth) {
    const g_regioninfo *ri = rgn_at(v, r);
    t->mark[depth] = t->top;
    for (uint32_t k = 0; k < ri->nparams; k++) t_push(v, t, depth, ri->params + k);
    if (ri->kind == G_RK_LOOP) t_copy(t, t_set(t, depth, T_ENT), t_set(t, depth, T_ANY));
    for (uint32_t n = ri->first; n != G_NONE; n = node_at(v, n)->next) {
        const g_nodeinfo *ni = node_at(v, n);
        g_op op = (g_op)ni->op;
        t_use(v, t, depth, n);
        if (g_op_kind(op) == G_OPK_TERM) {
            uint32_t to = depth;
            if (op == G_EXIT) to = ni->aux <= depth ? depth - ni->aux : 0; /* EXIT reports the rest */
            else if (op != G_NEXT) to = 0;
            if (op == G_NEXT) {
                const uint64_t *any = t_set(t, depth, T_ANY), *ent = t_set(t, depth, T_ENT);
                for (uint32_t p = 0; p < t->mark[depth]; p++) {
                    if (t_has(any, p) && !t_has(ent, p)) {
                        bad(v, G_VR_LINEAR, n, "goes round again after using %v, which comes from outside the loop",
                            t->stack[p]);
                        break;
                    }
                }
            }
            t_leave(v, t, depth, n, to);
            if (op == G_EXIT) t_join(t, depth, to);
            break;
        }
        if (ni->nsub > 0) {
            uint32_t d = depth + 1;
            memset(t_set(t, d, T_JANY), 0, t->words * sizeof(uint64_t));
            t->reach[d] = false;
            for (uint32_t k = 0; k < ni->nsub; k++) {
                t_copy(t, t_set(t, d, T_ANY), t_set(t, depth, T_ANY));
                t_copy(t, t_set(t, d, T_ALL), t_set(t, depth, T_ALL));
                t_region(v, t, ni->sub_rgn + k, d);
            }
            if (!t->reach[d]) break; /* no path goes on after the node */
            t_copy(t, t_set(t, depth, T_ANY), t_set(t, d, T_JANY));
            t_copy(t, t_set(t, depth, T_ALL), t_set(t, d, T_JALL));
        }
        for (uint32_t k = 0; k < ni->nres; k++) t_push(v, t, depth, ni->res + k);
    }
    t->top = t->mark[depth];
}

static void check_tokens(verifier *v, uint32_t body) {
    if (v->nst == 0) return;
    g_arena a;
    g_arena_init(&a, 0);
    uint32_t levels = v->maxdepth + 1;
    tokens t = {.words = (v->nst + 63) / 64};
    size_t nsets = (size_t)levels * T_SETS * t.words;
    void *p[4];
    g_err e;
    if ((e = g_arena_alloc(&a, nsets * sizeof(uint64_t), 8, &p[0])) != G_OK ||
        (e = g_arena_alloc(&a, levels * sizeof(bool), 8, &p[1])) != G_OK ||
        (e = g_arena_alloc(&a, levels * sizeof(uint32_t), 8, &p[2])) != G_OK ||
        (e = g_arena_alloc(&a, (size_t)v->nst * sizeof(uint32_t), 8, &p[3])) != G_OK) {
        v->err = e;
        g_arena_free(&a);
        return;
    }
    t.sets = p[0];
    t.reach = p[1];
    t.mark = p[2];
    t.stack = p[3];
    memset(t.sets, 0, nsets * sizeof(uint64_t));
    t_region(v, &t, body, 0);
    g_arena_free(&a);
}

/* ---- functions and the module ----------------------------------------------------------- */

static void check_func(verifier *v, uint32_t s) {
    const g_mod *m = v->m;
    const g_syminfo *si = g_mod_sym(m, (g_sym){s});
    v->fn = s;
    v->stamp = s + 1;
    v->broken = false;
    v->nord = 0;
    v->next = 0;
    v->maxdepth = 0;
    v->nst = 0;
    v->ft = ftype_ok(v, si->ftype, G_NONE) ? g_mod_ftypeinfo(m, (g_ftype){si->ftype}) : nullptr;
    if (si->body >= m->rgns.len) {
        bad(v, G_VR_BODY, G_NONE, "its body region %u does not exist", si->body);
        v->any_broken = true;
        return;
    }
    const g_regioninfo *body = rgn_at(v, si->body);
    if (body->kind != G_RK_FUNC || body->parent != G_NONE) {
        bad(v, G_VR_BODY, G_NONE, "its body is not a function region");
        v->any_broken = true;
        return;
    }
    if (v->ft) {
        if (body->nparams != v->ft->nparams) {
            bad(v, G_VR_BODY, G_NONE, "parameter count of its body is %u, of its type %u", body->nparams, v->ft->nparams);
            v->broken = true;
        } else if ((uint64_t)body->params + body->nparams <= m->vals.len) {
            for (uint32_t k = 0; k < body->nparams; k++) {
                g_ty want_t = g_mod_ftype_param(m, v->ft, k);
                g_ty t = (g_ty)g_mod_val(m, (g_val){body->params + k})->ty;
                if (t != want_t && ty_ok(t)) {
                    bad(v, G_VR_BODY, G_NONE, "parameter %u is %t, its type says %t", k + 1, (int)t, (int)want_t);
                    v->broken = true;
                    break;
                }
            }
        }
    }
    s_region(v, si->body, G_NONE, 0);
    if (v->broken) {
        v->any_broken = true;
        return;
    }
    for (uint32_t k = 0; k < body->nparams; k++) number(v, body->params + k);
    uint32_t before = v->nerr;
    walk_region(v, si->body);
    if (v->nerr == before) check_tokens(v, si->body); /* on a function whose values are sound */
}

static g_err alloc(g_arena *a, size_t n, size_t size, void **out) {
    return g_arena_alloc(a, (n ? n : 1) * size, 8, out);
}

g_err g_verify(const g_mod *m, g_sink *diag, g_vrule *first) {
    if (first) *first = G_VR_COUNT;
    if (m == nullptr) return G_ERR_INVALID_ARG;
    g_arena a;
    g_arena_init(&a, 0);
    verifier v = {.m = m, .diag = diag, .first = G_VR_COUNT, .fn = G_NONE};
    void *p[6];
    g_err e;
    if ((e = alloc(&a, m->nodes.len, sizeof(uint32_t), &p[0])) != G_OK ||
        (e = alloc(&a, m->nodes.len, sizeof(uint32_t), &p[1])) != G_OK ||
        (e = alloc(&a, m->vals.len, sizeof(uint8_t), &p[2])) != G_OK ||
        (e = alloc(&a, m->vals.len, sizeof(uint32_t), &p[3])) != G_OK ||
        (e = alloc(&a, m->vals.len, sizeof(uint32_t), &p[4])) != G_OK ||
        (e = alloc(&a, m->vals.len, sizeof(uint32_t), &p[5])) != G_OK) {
        g_arena_free(&a);
        return e;
    }
    v.seen = p[0];
    v.ord = p[1];
    v.vis = p[2];
    v.num = p[3];
    v.numfn = p[4];
    v.pos = p[5];

    for (uint32_t k = 0; k < m->structs.len; k++) {
        v.fn = G_NONE;
        check_struct(&v, k);
    }
    for (uint32_t s = 0; s < m->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){s});
        if (si->kind == G_SK_FUNC) {
            check_func(&v, s);
            if (si->ftype < m->ftypes.len && ftype_sound(m, si->ftype)) {
                const g_ftypeinfo *fi = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
                if (fi->pabi != nullptr) bad(&v, G_VR_STRUCT, G_NONE, "a function type carrying argument modifiers belongs to calli.c");
                if (si->pabi != nullptr) {
                    if (!g_sym_is_cabi(si)) bad(&v, G_VR_STRUCT, G_NONE, "only a function marked export or cabi takes byval or sret");
                    else check_pabi(&v, G_NONE, fi, si->pabi, false);
                }
            }
        } else if (si->kind == G_SK_EXTERN) {
            v.fn = s;
            v.stamp = 0;
            if (ftype_ok(&v, si->ftype, G_NONE)) {
                const g_ftypeinfo *fi = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
                check_ext(&v, si);
                check_no_lanes(&v, G_NONE, fi);
                if (fi->pabi != nullptr) bad(&v, G_VR_STRUCT, G_NONE, "a function type carrying argument modifiers belongs to calli.c");
                if (si->pabi != nullptr) check_pabi(&v, G_NONE, fi, si->pabi, false);
            }
        } else if (si->pabi != nullptr) {
            v.fn = s;
            bad(&v, G_VR_STRUCT, G_NONE, "only a function or extern takes byval or sret");
        }
        if (si->kind != G_SK_EXTERN && si->ext != nullptr) bad(&v, G_VR_EXT, G_NONE, "only an extern says extensions");
        v.fn = s;
        if (si->exported && si->kind != G_SK_FUNC) bad(&v, G_VR_EXPORT, G_NONE, "only a function is marked export");
        else if (si->cabi && si->kind != G_SK_FUNC) bad(&v, G_VR_EXPORT, G_NONE, "only a function is marked cabi");
        else if (si->exported && si->cabi) bad(&v, G_VR_EXPORT, G_NONE, "export already uses the C ABI; leave cabi out");
        else if ((si->exported || si->cabi) && si->ftype < m->ftypes.len) {
            const g_ftypeinfo *fi = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
            if (ftype_sound(m, si->ftype)) check_no_lanes(&v, G_NONE, fi);
            uint32_t nv = non_st_results(m, fi);
            if (nv > 1)
                bad(&v, G_VR_EXPORT, G_NONE, "a function marked %s gives at most one value besides st (C returns one), not %u",
                    si->exported ? "export" : "cabi", nv);
        }
        v.fn = G_NONE;
    }
    v.stamp = 0;
    for (uint32_t n = 0; n < m->nodes.len && !v.any_broken; n++) {
        if (v.seen[n] == 0) {
            const g_nodeinfo *ni = node_at(&v, n);
            bad(&v, G_VR_UNREACHED, G_NONE, "node number %u ('%s') belongs to no function", n, g_op_name((g_op)ni->op));
        }
    }
    g_arena_free(&a);
    if (first) *first = v.first;
    if (v.err != G_OK) return v.err;
    return v.nerr ? G_ERR_VERIFY : G_OK;
}
