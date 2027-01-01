/* g_ops.c - lookups over the operation table (g_ops.inc). */
#include "g_ops.h"

#include <string.h>

typedef struct {
    const char *name;
    uint8_t kind, sig, subk, flags;
    const char *operands, *attrs, *results;
} g_opinfo;

/* "-" in a form column is the empty list. */
#define G_FORM_(s) (s[0] == '-' && s[1] == '\0' ? "" : s)

static const g_opinfo g_optab[G_OP_COUNT] = {
#define G_OP(id, nm, kd, sg, sk, fl, o, a, r) [G_##id] = {nm, kd, sg, sk, fl, G_FORM_(o), G_FORM_(a), G_FORM_(r)},
#include "g_ops.inc"
#undef G_OP
};

static const g_opinfo g_yield = {
#define G_OP(...)
#define G_YIELD(nm, o, a, r) nm, G_OPK_TERM, G_SIG_VALS, G_SUBK_NONE, 0, G_FORM_(o), G_FORM_(a), G_FORM_(r)
#include "g_ops.inc"
#undef G_YIELD
#undef G_OP
};

/* Every row of the table is one enumerator: the count of rows equals G_OP_COUNT. */
#define G_COUNT_ROW_(id, nm, kd, sg, sk, fl, o, a, r) +1
static_assert(0
#define G_OP G_COUNT_ROW_
#include "g_ops.inc"
#undef G_OP
                  == G_OP_COUNT,
              "g_ops.inc rows and g_op enumerators differ");
#undef G_COUNT_ROW_

static bool op_ok(g_op op) { return (unsigned)op < (unsigned)G_OP_COUNT; }

const char *g_op_name(g_op op) { return op_ok(op) ? g_optab[op].name : "?"; }
g_opkind g_op_kind(g_op op) { return op_ok(op) ? (g_opkind)g_optab[op].kind : G_OPK_PLAIN; }
g_sig g_op_sig(g_op op) { return op_ok(op) ? (g_sig)g_optab[op].sig : G_SIG_COUNT; }
g_subk g_op_subk(g_op op) { return op_ok(op) ? (g_subk)g_optab[op].subk : G_SUBK_NONE; }
unsigned g_op_flags(g_op op) { return op_ok(op) ? g_optab[op].flags : 0u; }

g_form g_op_form(g_op op) {
    if (op == G_OP_COUNT) return (g_form){g_yield.operands, g_yield.attrs, g_yield.results};
    if (!op_ok(op)) return (g_form){"", "", ""};
    return (g_form){g_optab[op].operands, g_optab[op].attrs, g_optab[op].results};
}

bool g_form_next(const char **list, const char **item, size_t *len) {
    const char *s = *list;
    if (s == nullptr || *s == '\0') return false;
    size_t n = 0;
    while (s[n] != '\0' && s[n] != ',') n++;
    *item = s;
    *len = n;
    *list = s[n] == ',' ? s + n + 1 : s + n;
    return true;
}

static bool name_is(const char *name, const char *s, size_t n) {
    return strlen(name) == n && memcmp(name, s, n) == 0;
}

g_err g_op_by_name(const char *s, size_t n, g_op *out) {
    if (s == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    for (unsigned i = 0; i < G_OP_COUNT; i++) {
        if (name_is(g_optab[i].name, s, n)) {
            *out = (g_op)i;
            return G_OK;
        }
    }
    return G_ERR_INVALID_ARG;
}

/* Value operands and results of a shape, the state token not counted. No default: a new
 * shape does not build until it is given here. */
static void sig_counts(g_sig sig, int16_t *nargs, int16_t *nres) {
    int a = 0, r = 0;
    switch (sig) {
    case G_SIG_CONST:    a = 0;  r = 1;  break;
    case G_SIG_INT_BIN:  a = 2;  r = 1;  break;
    case G_SIG_INT_OVF:  a = 2;  r = 2;  break;
    case G_SIG_INT_UN:   a = 1;  r = 1;  break;
    case G_SIG_FLT_BIN:  a = 2;  r = 1;  break;
    case G_SIG_FLT_UN:   a = 1;  r = 1;  break;
    case G_SIG_ICMP:     a = 2;  r = 1;  break;
    case G_SIG_FCMP:     a = 2;  r = 1;  break;
    case G_SIG_SELECT:   a = 3;  r = 1;  break;
    case G_SIG_EXT:      a = 1;  r = 1;  break;
    case G_SIG_TRUNC:    a = 1;  r = 1;  break;
    case G_SIG_FTOI:     a = 1;  r = 1;  break;
    case G_SIG_ITOF:     a = 1;  r = 1;  break;
    case G_SIG_FRESIZE:  a = 1;  r = 1;  break;
    case G_SIG_BITCAST:  a = 1;  r = 1;  break;
    case G_SIG_LOAD:     a = 1;  r = 1;  break;
    case G_SIG_STORE:    a = 2;  r = 0;  break;
    case G_SIG_MEMCPY:   a = 3;  r = 0;  break;
    case G_SIG_MEMSET:   a = 3;  r = 0;  break;
    case G_SIG_SLOT:     a = 0;  r = 1;  break;
    case G_SIG_SYMADDR:  a = 0;  r = 1;  break;
    case G_SIG_PTRADD:   a = 2;  r = 1;  break;
    case G_SIG_ARMW:     a = 2;  r = 1;  break;
    case G_SIG_ACAS:     a = 3;  r = 2;  break;
    case G_SIG_FENCE:    a = 0;  r = 0;  break;
    case G_SIG_TRAPIF:   a = 1;  r = 0;  break;
    case G_SIG_FACT:     a = 1;  r = 0;  break;
    case G_SIG_READABLE: a = 2;  r = 0;  break;
    case G_SIG_NEWCTX:   a = 5;  r = 0;  break;
    case G_SIG_SWAPCTX:  a = 2;  r = 0;  break;
    case G_SIG_LICMP:    a = 2;  r = 1;  break;
    case G_SIG_LFCMP:    a = 2;  r = 1;  break;
    case G_SIG_VSEL:     a = 3;  r = 1;  break;
    case G_SIG_SPLAT:    a = 1;  r = 1;  break;
    case G_SIG_EXTRACT:  a = 1;  r = 1;  break;
    case G_SIG_INSERT:   a = 2;  r = 1;  break;
    case G_SIG_SHUFFLE:  a = 2;  r = 1;  break;
    case G_SIG_CALL:     a = -1; r = -1; break;
    case G_SIG_CALLI:    a = -1; r = -1; break;
    case G_SIG_IF:       a = 1;  r = -1; break;
    case G_SIG_SWITCH:   a = 1;  r = -1; break;
    case G_SIG_LOOP:     a = -1; r = -1; break;
    case G_SIG_BLOCK:    a = 0;  r = -1; break;
    case G_SIG_VALS:     a = -1; r = 0;  break;
    case G_SIG_TRAP:     a = 0;  r = 0;  break;
    case G_SIG_TAILCALL: a = -1; r = 0;  break;
    case G_SIG_COUNT:    a = 0;  r = 0;  break;
    }
    *nargs = (int16_t)a;
    *nres = (int16_t)r;
}

g_shape g_op_shape(g_op op, bool nt) {
    g_shape s = {.ok = false};
    if (!op_ok(op)) return s;
    unsigned f = g_optab[op].flags;
    if (nt && !(f & G_OPF_NT)) return s;
    s.ok = true;
    s.state = (f & G_OPF_STATE) && !nt;
    sig_counts((g_sig)g_optab[op].sig, &s.nargs, &s.nres);
    return s;
}

bool g_op_is_pure(g_op op, bool nt) {
    unsigned f = g_op_flags(op);
    return (f & G_OPF_PURE) || (nt && (f & G_OPF_NT));
}

/* ---- sub names ------------------------------------------------------------------------- */

#define G_NAME_(id, s) s,
static const char *const g_icmp_names[] = {G_ICMP_PREDS(G_NAME_)};
static const char *const g_fcmp_names[] = {G_FCMP_PREDS(G_NAME_)};
static const char *const g_order_names[] = {G_ORDERS(G_NAME_)};
static const char *const g_rmw_names[] = {G_RMWS(G_NAME_)};
#undef G_NAME_

static void sub_table(g_subk k, const char *const **names, unsigned *count) {
    *names = nullptr;
    *count = 0;
    switch (k) {
    case G_SUBK_NONE:  break;
    case G_SUBK_ICMP:  *names = g_icmp_names;  *count = G_ICMP_COUNT;  break;
    case G_SUBK_FCMP:  *names = g_fcmp_names;  *count = G_FCMP_COUNT;  break;
    case G_SUBK_ORDER: *names = g_order_names; *count = G_ORDER_COUNT; break;
    case G_SUBK_RMW:   *names = g_rmw_names;   *count = G_RMW_COUNT;   break;
    }
}

const char *g_sub_name(g_subk k, unsigned sub) {
    const char *const *names;
    unsigned count;
    sub_table(k, &names, &count);
    if (names == nullptr) return k == G_SUBK_NONE ? "" : "?";
    if (k == G_SUBK_RMW) sub &= 0xFu;
    return sub < count ? names[sub] : "?";
}

g_err g_sub_by_name(g_subk k, const char *s, size_t n, unsigned *out) {
    if (s == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    const char *const *names;
    unsigned count;
    sub_table(k, &names, &count);
    for (unsigned i = 0; i < count; i++) {
        if (name_is(names[i], s, n)) {
            *out = i;
            return G_OK;
        }
    }
    return G_ERR_INVALID_ARG;
}
