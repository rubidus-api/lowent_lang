/* g_print.c - writes a G-IR module as `.gir` text, in its one canonical form.
 *
 *   gir 1 ptrbits=64
 *   trap 1 "integer overflow" exit=101
 *   file 0 "down.low"
 *
 *   func @sum(%0: ptr, %1: i64, $2) -> (i64, st) {
 *     %3: i64 = const 0
 *     %5: i64, $6 = loop (%7: i64 = %3, $9 = $2) {
 *       !0:12
 *       %12: i8, $13 = load %11, $9 align=1
 *       $17 = trapif %16, $13 code=1
 *       next %18, $17
 *     }
 *     return %5, $6
 *   }
 *
 *   extern @abs(i32, st) -> (i32, st)
 *   data @lut x"0102" align=1
 *
 * A value is %<n>: <type> where it is defined and %<n> where it is used; the state token is
 * $<n> and never shows its type. Values are numbered per function from 0 in the order the
 * text defines them (parameters, then each line's results left to right, then a loop's
 * parameters), % and $ sharing one count, so the text does not depend on the module's
 * numbering. A value used before the text defines it (only in malformed input; the verifier
 * rejects that) is written %?<number>.
 *
 * A line is: results = word operands attributes [{]. A line !file:line gives the place of the
 * statements below it, and stands where it changes; !- stands before those without. The word is the
 * operation's name, then its predicate, RMW operation or memory order, then .nt; operands,
 * attributes and result types follow the operation's text form in g_ops.inc, and the state
 * token comes last among the operands and the results. Regions open a body: `if %c { } else
 * { }`, `switch %s { case N { } default { } }`, `loop (inits) { }`, `block { }`. Terminators:
 * `yield <vals>` (exit 0), `exit <k>, <vals>`, `next`, `return`, `trap $s code=<code>`,
 * `tailcall @f(<args>)`. Numbers, strings and symbol names are spelled as g_text.h says.
 * Files are numbered in the order the functions first use them.
 */
#include "g_ir.h"
#include "g_text.h"

#include <string.h>

typedef struct {
    const g_mod *m;
    g_sink *s;
    uint32_t *num;   /* module value -> text number, G_NONE before the text defines it */
    uint32_t next;   /* next text number in this function */
    uint32_t *given; /* the values that have one, by it */
    const g_syminfo *fn; /* the function being written */
    uint32_t held;   /* the place the last place line gave: an index of g_mod.locs, or G_NONE */
    uint32_t *fnum;  /* module file -> text file number, G_NONE when no node uses it */
} printer;

static void indent(printer *p, unsigned depth) {
    for (unsigned k = 0; k < depth; k++) g_put(p->s, "  ");
}

static g_ty val_ty(const printer *p, uint32_t v) {
    return v < p->m->vals.len ? (g_ty)g_mod_val(p->m, (g_val){v})->ty : G_TY_NONE;
}

static void put_name(printer *p, uint32_t v) {
    g_put(p->s, val_ty(p, v) == G_TY_ST ? "$" : "%");
    if (v < p->m->vals.len && p->num[v] != G_NONE) {
        g_put_u64(p->s, p->num[v]);
    } else {
        g_put(p->s, "?");
        g_put_u64(p->s, v);
    }
}

/* A definition: %n: type, or $n for the state token. */
static void def_val(printer *p, uint32_t v) {
    if (v < p->m->vals.len && p->num[v] == G_NONE) p->given[p->next] = v, p->num[v] = p->next++;
    put_name(p, v);
    g_ty t = val_ty(p, v);
    if (t != G_TY_ST) {
        g_put(p->s, ": ");
        g_put(p->s, g_ty_name(t));
    }
}

static void put_sym(printer *p, uint32_t sym) {
    if (sym >= p->m->syms.len) {
        g_put(p->s, "@?");
        g_put_u64(p->s, sym);
        return;
    }
    const g_syminfo *si = g_mod_sym(p->m, (g_sym){sym});
    g_text_put_sym(p->s, si->name, si->len);
}

static void put_struct(printer *p, uint32_t st) {
    if (st >= p->m->structs.len) {
        g_put(p->s, "@?");
        g_put_u64(p->s, st);
        return;
    }
    const g_structinfo *si = g_mod_structinfo(p->m, (g_struct){st});
    g_text_put_sym(p->s, si->name, si->len);
}

static void put_pabi(printer *p, const g_pabi *pa) {
    if (!pa) return;
    if (pa->kind == G_PABI_BYVAL) {
        g_put(p->s, " byval ");
        put_struct(p, pa->st);
    } else if (pa->kind == G_PABI_SRET) {
        g_put(p->s, " sret ");
        put_struct(p, pa->st);
    } else if (pa->kind != G_PABI_NONE) {
        g_put(p->s, " ?");
    } else if (pa->ext == G_EXT_SIGN) {
        g_put(p->s, " sext");
    } else if (pa->ext == G_EXT_ZERO) {
        g_put(p->s, " zext");
    } else if (pa->ext != G_EXT_NONE) {
        g_put(p->s, " ?");
    }
}

/* Types in parentheses, each with its extension/ABI modifier when ext or pabi gives one. */
static void put_types(printer *p, const uint8_t *tys, uint32_t n, const uint8_t *ext, const g_pabi *pabi) {
    g_put(p->s, "(");
    for (uint32_t k = 0; k < n; k++) {
        if (k) g_put(p->s, ", ");
        g_put(p->s, g_ty_name((g_ty)tys[k]));
        if (pabi && (pabi[k].kind != G_PABI_NONE || pabi[k].ext != G_EXT_NONE)) {
            put_pabi(p, &pabi[k]);
        } else if (ext && ext[k] == G_EXT_SIGN) g_put(p->s, " sext");
        else if (ext && ext[k] == G_EXT_ZERO) g_put(p->s, " zext");
        else if (ext && ext[k] != G_EXT_NONE) g_put(p->s, " ?");
    }
    g_put(p->s, ")");
}

static void put_num(printer *p, uint64_t lo, uint64_t hi, unsigned bits) {
    char buf[G_TEXT_NUM_MAX];
    size_t n = g_text_int(buf, lo, hi, bits);
    g_putn(p->s, buf, n);
}

static void put_const(printer *p, const g_nodeinfo *n) {
    if (n->aux >= p->m->consts.len) { g_put(p->s, "?"); return; }
    const g_const *c = g_mod_const(p->m, n->aux);
    g_ty t = (g_ty)n->ty;
    char buf[G_TEXT_NUM_MAX];
    size_t len;
    if (g_ty_is_float(t)) len = g_text_float(buf, c->lo, t == G_TY_F32 ? 32 : 64);
    else if (g_ty_is_int(t)) len = g_text_int(buf, c->lo, c->hi, g_ty_bits(t, p->m->ptr_bits));
    else len = g_text_int(buf, c->lo, c->hi, 128); /* malformed: a constant of no number type */
    g_putn(p->s, buf, len);
}

/* The function a place stands in: the one being written when the place names none. */
static g_name place_fn(const printer *p, uint32_t loc) {
    const g_name *fn = g_mod_loc_fn(p->m, loc);
    return fn ? *fn : (g_name){.s = p->fn->name, .len = p->fn->len};
}

/* Whether two places are written alike; the module may hold one name twice. */
static bool same_place(const printer *p, uint32_t a, uint32_t b) {
    if (a == b) return true;
    if (a == G_NONE || b == G_NONE) return false;
    const g_locinfo *x = g_vec_at(&p->m->locs, a), *y = g_vec_at(&p->m->locs, b);
    g_name f = place_fn(p, a), g = place_fn(p, b);
    return x->file == y->file && x->line == y->line && f.len == g.len && memcmp(f.s, g.s, f.len) == 0;
}

/* A place line when the node's place is not the one that holds. */
static void put_place(printer *p, const g_nodeinfo *n, unsigned depth) {
    uint32_t loc = n->loc < p->m->locs.len ? n->loc : G_NONE;
    if (same_place(p, loc, p->held)) return;
    p->held = loc;
    indent(p, depth);
    if (loc == G_NONE) { g_put(p->s, "!-\n"); return; }
    const g_locinfo *l = g_vec_at(&p->m->locs, loc);
    g_put(p->s, "!");
    g_put_u64(p->s, l->file < p->m->files.len ? p->fnum[l->file] : 0);
    g_put(p->s, ":");
    g_put_u64(p->s, l->line);
    g_name fn = place_fn(p, loc);
    if (!(fn.len == p->fn->len && memcmp(fn.s, p->fn->name, fn.len) == 0)) {
        g_put(p->s, " ");
        g_text_put_sym(p->s, fn.s, fn.len);
    }
    g_put(p->s, "\n");
}

/* Before an operand: a space before the first, a comma between the others. */
static void sep(printer *p, bool *first) {
    g_put(p->s, *first ? " " : ", ");
    *first = false;
}

static void put_word(printer *p, const g_nodeinfo *n) {
    g_op op = (g_op)n->op;
    if (op == G_EXIT && n->aux == 0) { g_put(p->s, "yield"); return; }
    g_put(p->s, g_op_name(op));
    switch (g_op_subk(op)) {
    case G_SUBK_NONE:
        break;
    case G_SUBK_ICMP:
    case G_SUBK_FCMP:
    case G_SUBK_ORDER:
        g_put(p->s, ".");
        g_put(p->s, g_sub_name(g_op_subk(op), n->sub));
        break;
    case G_SUBK_RMW:
        g_put(p->s, ".");
        g_put(p->s, g_sub_name(G_SUBK_RMW, n->sub));
        g_put(p->s, ".");
        g_put(p->s, g_sub_name(G_SUBK_ORDER, g_rmw_sub_order(n->sub)));
        break;
    }
    if (n->flags & G_NF_NT) g_put(p->s, ".nt");
    if (op == G_CALLI && (n->flags & G_NF_CABI)) g_put(p->s, ".c");
}

/* The values from operand a on, comma-separated. */
static void put_rest(printer *p, const g_nodeinfo *n, uint32_t *a, bool *first, bool lead) {
    for (; *a < n->nargs; (*a)++) {
        if (lead) sep(p, first);
        else if (!*first) g_put(p->s, ", ");
        *first = false;
        put_name(p, g_mod_arg(p->m, n, *a));
    }
}

/* Operands as the form says; what is left over (the state token) follows. */
static void put_operands(printer *p, const g_nodeinfo *n, g_form f) {
    const g_mod *m = p->m;
    uint32_t a = 0;
    bool first = true;
    const char *l = f.operands, *it;
    size_t len;
    while (g_form_next(&l, &it, &len)) {
        if (g_form_is(it, len, "v")) {
            if (a >= n->nargs) continue;
            sep(p, &first);
            put_name(p, g_mod_arg(m, n, a++));
        } else if (g_form_is(it, len, "lit")) {
            sep(p, &first);
            put_const(p, n);
        } else if (g_form_is(it, len, "sym")) {
            sep(p, &first);
            put_sym(p, n->aux);
        } else if (g_form_is(it, len, "call") || g_form_is(it, len, "icall")) {
            bool icall = g_form_is(it, len, "icall");
            sep(p, &first);
            if (!icall) put_sym(p, n->aux);
            else if (a < n->nargs) put_name(p, g_mod_arg(m, n, a++));
            g_put(p->s, "(");
            bool inner = true;
            const g_ftypeinfo *fi = (icall && (n->flags & G_NF_CABI) && n->aux < m->ftypes.len)
                                        ? g_mod_ftypeinfo(m, (g_ftype){n->aux})
                                        : nullptr;
            const g_pabi *pabi = fi ? fi->pabi : nullptr;
            for (uint32_t k = 0; a < n->nargs; k++, a++) {
                if (!inner) g_put(p->s, ", ");
                inner = false;
                put_name(p, g_mod_arg(m, n, a));
                if (pabi && k < fi->nparams) put_pabi(p, &pabi[k]);
            }
            g_put(p->s, ")");
        } else if (g_form_is(it, len, "inits")) {
            sep(p, &first);
            g_put(p->s, "(");
            const g_regioninfo *body = n->nsub ? g_mod_rgn(m, (g_region){n->sub_rgn}) : nullptr;
            for (uint32_t k = 0; a < n->nargs; a++, k++) {
                if (k) g_put(p->s, ", ");
                if (body && k < body->nparams) def_val(p, body->params + k);
                else g_put(p->s, "%?");
                g_put(p->s, " = ");
                put_name(p, g_mod_arg(m, n, a));
            }
            g_put(p->s, ")");
        } else if (g_form_is(it, len, "depth")) {
            sep(p, &first);
            g_put_u64(p->s, n->aux);
        } else if (g_form_is(it, len, "v*")) {
            put_rest(p, n, &a, &first, true);
        }
    }
    put_rest(p, n, &a, &first, true);
}

/* The value an attribute takes from the node; false when the node has none. */
static bool attr_value(const printer *p, const g_nodeinfo *n, const char *key, size_t klen, uint64_t *v) {
    const g_mod *m = p->m;
    if (g_form_is(key, klen, "volatile")) { *v = (n->flags & G_NF_VOLATILE) != 0; return true; }
    if (g_form_is(key, klen, "lane")) { *v = n->sub; return true; }
    if (g_form_is(key, klen, "class")) { *v = n->sub; return n->sub != 0; }
    if (g_form_is(key, klen, "code")) {
        *v = n->aux < m->traps.len ? g_mod_trapinfo(m, (g_trap){n->aux})->code : n->aux;
        return true;
    }
    if ((g_op)n->op == G_FACT) { *v = n->aux < m->facts.len ? ((const g_factinfo *)g_vec_at(&m->facts, n->aux))->cert : 0; return true; }
    if ((g_op)n->op == G_SLOT) { /* size and alignment are a constant */
        if (n->aux >= m->consts.len) return false;
        const g_const *c = g_mod_const(m, n->aux);
        if (g_form_is(key, klen, "size")) { *v = c->lo; return true; }
        if (g_form_is(key, klen, "align")) { *v = c->hi; return true; }
        return false;
    }
    if (g_form_is(key, klen, "align")) { *v = n->aux; return true; }
    return false;
}

static void put_bound(printer *p, const g_nodeinfo *n, bool low) {
    if (n->aux >= p->m->facts.len || n->nargs == 0) { g_put(p->s, "?"); return; }
    const g_factinfo *f = g_vec_at(&p->m->facts, n->aux);
    g_ty t = (g_ty)g_mod_val(p->m, (g_val){g_mod_arg(p->m, n, 0)})->ty;
    char buf[G_TEXT_NUM_MAX];
    size_t len = g_text_int(buf, low ? f->lo : f->hi, 0, g_ty_is_int(t) ? g_ty_bits(t, p->m->ptr_bits) : 64);
    g_putn(p->s, buf, len);
}

static void put_attrs(printer *p, const g_nodeinfo *n, g_form f) {
    const char *l = f.attrs, *it;
    size_t len;
    while (g_form_next(&l, &it, &len)) {
        size_t klen = 0;
        while (klen < len && it[klen] != ':') klen++;
        uint64_t v;
        if (!attr_value(p, n, it, klen, &v)) continue;
        if (klen == len) { /* a flag, written only when set */
            if (v) { g_put(p->s, " "); g_putn(p->s, it, klen); }
            continue;
        }
        g_put(p->s, " ");
        g_putn(p->s, it, klen);
        g_put(p->s, "=");
        if (g_form_is(it + klen, len - klen, ":lit0!")) { /* fact's bounds, as its operand's type writes them */
            put_bound(p, n, g_form_is(it, klen, "lo"));
            continue;
        }
        g_put_u64(p->s, v); /* attributes, like codes and numbers of lines, are decimal */
    }
}

static void print_region(printer *p, g_region r, unsigned depth);

static void print_node(printer *p, uint32_t idx, unsigned depth) {
    const g_mod *m = p->m;
    const g_nodeinfo *n = g_mod_node(m, (g_node){idx});
    g_op op = (g_op)n->op;
    g_form f = g_op_form(op == G_EXIT && n->aux == 0 ? G_OP_COUNT : op);
    put_place(p, n, depth);
    indent(p, depth);
    for (uint32_t k = 0; k < n->nres; k++) {
        if (k) g_put(p->s, ", ");
        def_val(p, n->res + k);
    }
    if (n->nres) g_put(p->s, " = ");
    put_word(p, n);
    put_operands(p, n, f);
    put_attrs(p, n, f);
    if (g_op_kind(op) != G_OPK_REGION) {
        g_put(p->s, "\n");
        return;
    }
    g_put(p->s, " {\n");
    for (uint32_t k = 0; k < n->nsub; k++) {
        g_region r = {n->sub_rgn + k};
        if (op == G_SWITCH) {
            indent(p, depth + 1);
            if (k + 1 < n->nsub) {
                g_put(p->s, "case ");
                uint32_t c = n->aux + k;
                if (c < m->consts.len) put_num(p, g_mod_const(m, c)->lo, 0, 64);
                else g_put(p->s, "?");
            } else {
                g_put(p->s, "default");
            }
            g_put(p->s, " {\n");
            print_region(p, r, depth + 2);
            indent(p, depth + 1);
            g_put(p->s, "}\n");
        } else {
            if (op == G_IF && k == 1) {
                indent(p, depth);
                g_put(p->s, "} else {\n");
            }
            print_region(p, r, depth + 1);
        }
    }
    indent(p, depth);
    g_put(p->s, "}\n");
}

static void print_region(printer *p, g_region r, unsigned depth) {
    if (r.i >= p->m->rgns.len) return;
    for (uint32_t n = g_mod_rgn(p->m, r)->first; n != G_NONE; n = g_mod_node(p->m, (g_node){n})->next)
        print_node(p, n, depth);
}

static void print_func(printer *p, const g_syminfo *si, uint32_t sym) {
    const g_mod *m = p->m;
    p->held = G_NONE;
    p->fn = si;
    g_put(p->s, "func ");
    put_sym(p, sym);
    g_put(p->s, "(");
    const g_regioninfo *body = g_mod_rgn(m, (g_region){si->body});
    for (uint32_t k = 0; k < body->nparams; k++) {
        if (k) g_put(p->s, ", ");
        def_val(p, body->params + k);
        if (si->pabi && k < g_mod_ftypeinfo(m, (g_ftype){si->ftype})->nparams) put_pabi(p, &si->pabi[k]);
    }
    g_put(p->s, ") -> ");
    const g_ftypeinfo *f = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
    put_types(p, (const uint8_t *)g_vec_at(&m->tys, f->results), f->nres, nullptr, nullptr);
    if (si->exported) g_put(p->s, " export");
    if (si->cabi) g_put(p->s, " cabi");
    g_put(p->s, " {\n");
    print_region(p, (g_region){si->body}, 1);
    g_put(p->s, "}\n");
    while (p->next > 0) p->num[p->given[--p->next]] = G_NONE; /* no value of the next function */
}

/* Numbers the files in the order the functions' nodes first use them. */
static void number_files(printer *p, g_region r, uint32_t *next) {
    const g_mod *m = p->m;
    if (r.i >= m->rgns.len) return;
    for (uint32_t i = g_mod_rgn(m, r)->first; i != G_NONE; i = g_mod_node(m, (g_node){i})->next) {
        const g_nodeinfo *n = g_mod_node(m, (g_node){i});
        if (n->loc != G_NONE && n->loc < m->locs.len) {
            uint32_t f = ((const g_locinfo *)g_vec_at(&m->locs, n->loc))->file;
            if (f < m->files.len && p->fnum[f] == G_NONE) p->fnum[f] = (*next)++;
        }
        for (uint32_t k = 0; k < n->nsub; k++) number_files(p, (g_region){n->sub_rgn + k}, next);
    }
}

g_err g_print_mod(const g_mod *m, g_sink *s) {
    if (m == nullptr || s == nullptr) return G_ERR_INVALID_ARG;
    g_arena scratch;
    g_arena_init(&scratch, 0);
    printer p = {.m = m, .s = s};
    void *mem;
    g_err e = g_arena_alloc(&scratch, (2 * (size_t)m->vals.len + m->files.len + 1) * sizeof(uint32_t),
                            alignof(uint32_t), &mem);
    if (e != G_OK) { g_arena_free(&scratch); return e; }
    p.num = mem;
    p.given = p.num + m->vals.len;
    p.fnum = p.given + m->vals.len;
    for (uint32_t v = 0; v < m->vals.len; v++) p.num[v] = G_NONE;
    for (uint32_t k = 0; k < m->files.len; k++) p.fnum[k] = G_NONE;
    uint32_t nfiles = 0;
    for (uint32_t i = 0; i < m->syms.len; i++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){i});
        if (si->kind == G_SK_FUNC) number_files(&p, (g_region){si->body}, &nfiles);
    }

    g_put(s, "gir 1 ptrbits=");
    g_put_u64(s, m->ptr_bits);
    g_put(s, "\n");
    for (uint32_t i = 0; i < m->traps.len; i++) {
        const g_trapinfo *t = g_mod_trapinfo(m, (g_trap){i});
        g_put(s, "trap ");
        g_put_u64(s, t->code);
        g_put(s, " ");
        g_text_put_str(s, t->msg, t->msglen);
        g_put(s, " exit=");
        g_put_i64(s, t->exit_value);
        g_put(s, "\n");
    }
    for (uint32_t i = 0; i < m->disjoints.len; i++) {
        const g_disjoint *d = g_vec_at(&m->disjoints, i);
        g_put(s, "disjoint ");
        g_put_u64(s, d->a);
        g_put(s, " ");
        g_put_u64(s, d->b);
        g_put(s, " cert=");
        g_put_u64(s, d->cert);
        g_put(s, "\n");
    }
    for (uint32_t k = 0; k < nfiles; k++) {
        for (uint32_t f = 0; f < m->files.len; f++) {
            if (p.fnum[f] != k) continue;
            const char *name = *(const char *const *)g_vec_at(&m->files, f);
            g_put(s, "file ");
            g_put_u64(s, k);
            g_put(s, " ");
            g_text_put_str(s, name, strlen(name));
            g_put(s, "\n");
        }
    }
    for (uint32_t i = 0; i < m->structs.len; i++) {
        const g_structinfo *st = g_mod_structinfo(m, (g_struct){i});
        g_put(s, "struct ");
        put_struct(&p, i);
        g_put(s, " {");
        if ((uint64_t)st->fields + st->nfields <= m->sfields.len && st->nfields > 0) {
            g_put(s, " ");
            for (uint32_t k = 0; k < st->nfields; k++) {
                if (k) g_put(s, ", ");
                const g_sfield *fl = g_mod_sfield(m, st, k);
                g_put_u64(s, fl->off);
                g_put(s, ": ");
                g_put(s, g_ty_name((g_ty)fl->ty));
                if (fl->count != 1) {
                    g_put(s, "(");
                    g_put_u64(s, fl->count);
                    g_put(s, ")");
                }
            }
            g_put(s, " ");
        }
        g_put(s, "} size=");
        g_put_u64(s, st->size);
        g_put(s, " align=");
        g_put_u64(s, st->align);
        g_put(s, "\n");
    }
    bool after_func = false; /* a blank line separates a function from what follows */
    for (uint32_t i = 0; i < m->syms.len; i++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){i});
        if (after_func && si->kind != G_SK_FUNC) g_put(s, "\n");
        after_func = si->kind == G_SK_FUNC;
        switch ((g_symkind)si->kind) {
        case G_SK_EXTERN: {
            g_put(s, "extern ");
            put_sym(&p, i);
            const g_ftypeinfo *f = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
            put_types(&p, (const uint8_t *)g_vec_at(&m->tys, f->params), f->nparams, si->ext, si->pabi);
            g_put(s, " -> ");
            put_types(&p, (const uint8_t *)g_vec_at(&m->tys, f->results), f->nres, si->ext ? si->ext + f->nparams : nullptr, nullptr);
            if (si->conv != 0) { g_put(s, " conv="); g_put_u64(s, si->conv); }
            g_put(s, "\n");
            break;
        }
        case G_SK_DATA:
            g_put(s, "data ");
            put_sym(&p, i);
            g_put(s, " x\"");
            for (uint32_t k = 0; k < si->nbytes; k++) {
                char h[2] = {"0123456789abcdef"[si->bytes[k] >> 4], "0123456789abcdef"[si->bytes[k] & 0xF]};
                g_putn(s, h, 2);
            }
            g_put(s, "\" align=");
            g_put_u64(s, si->align);
            g_put(s, "\n");
            break;
        case G_SK_FUNC:
            g_put(s, "\n");
            print_func(&p, si, i);
            break;
        }
    }
    g_arena_free(&scratch);
    return g_sink_err(s);
}
