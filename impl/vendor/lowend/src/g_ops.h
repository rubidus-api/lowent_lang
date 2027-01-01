/* g_ops.h - G-IR operations, built from the one table in g_ops.inc.
 *
 * Internal header. The table says, for each operation, its text name, its kind, the shape
 * of its values, what the node's `sub` byte means, whether it is pure, takes the state
 * token, may trap, has a `.nt` form or touches memory, and its text form.
 */
#ifndef G_OPS_H
#define G_OPS_H

#include "g_base.h"

#include <stddef.h>
#include <stdint.h>

typedef enum { G_OPK_PLAIN, G_OPK_REGION, G_OPK_TERM } g_opkind;

/* Value shapes, without the state token (see g_op_shape). The printer, verifier and
 * interpreter switch over these with no default, so a new shape fails to build until
 * each of them handles it. */
typedef enum {
    G_SIG_CONST,    /* () -> T, the constant in aux */
    G_SIG_INT_BIN,  /* (iN, iN) -> iN */
    G_SIG_INT_OVF,  /* (iN, iN) -> (iN, i1) */
    G_SIG_INT_UN,   /* (iN) -> iN */
    G_SIG_FLT_BIN,  /* (fN, fN) -> fN */
    G_SIG_FLT_UN,   /* (fN) -> fN */
    G_SIG_ICMP,     /* (T, T) -> i1, T an integer or ptr */
    G_SIG_FCMP,     /* (fN, fN) -> i1 */
    G_SIG_SELECT,   /* (i1, T, T) -> T */
    G_SIG_EXT,      /* (iN) -> iM, M > N */
    G_SIG_TRUNC,    /* (iN) -> iM, M < N */
    G_SIG_FTOI,     /* (fN) -> iM */
    G_SIG_ITOF,     /* (iN) -> fM */
    G_SIG_FRESIZE,  /* (f32) -> f64 or (f64) -> f32 */
    G_SIG_BITCAST,  /* (T) -> U, same size, neither ptr */
    G_SIG_LOAD,     /* (ptr) -> T; width, alignment, byte order in aux */
    G_SIG_STORE,    /* (ptr, T) -> () */
    G_SIG_MEMCPY,   /* (ptr dst, ptr src, len) -> () */
    G_SIG_MEMSET,   /* (ptr, i8, len) -> () */
    G_SIG_SLOT,     /* () -> ptr; size and alignment in aux; created zero-filled */
    G_SIG_SYMADDR,  /* () -> ptr; symbol in aux */
    G_SIG_PTRADD,   /* (ptr, iN) -> ptr */
    G_SIG_ARMW,     /* (ptr, T) -> T */
    G_SIG_ACAS,     /* (ptr, expected, new) -> (old, i1) */
    G_SIG_FENCE,    /* () -> () */
    G_SIG_TRAPIF,   /* (i1) -> (); trap code in aux */
    G_SIG_FACT,     /* (iN) -> (), no token; index of the bounds in aux */
    G_SIG_READABLE, /* (ptr, i64) -> (), no token */
    G_SIG_NEWCTX,   /* (ptr place, ptr stack, len, ptr fn, ptr arg) -> () */
    G_SIG_SWAPCTX,  /* (ptr from, ptr to) -> () */
    G_SIG_LICMP,    /* (v, v) -> mask; lanes of integers */
    G_SIG_LFCMP,    /* (v, v) -> mask; lanes of floats */
    G_SIG_VSEL,     /* (mask, v, v) -> v */
    G_SIG_SPLAT,    /* (lane) -> v */
    G_SIG_EXTRACT,  /* (v) -> lane; the lane's number in sub */
    G_SIG_INSERT,   /* (v, lane) -> v; the lane's number in sub */
    G_SIG_SHUFFLE,  /* (v16xi8, v16xi8) -> v16xi8 */
    G_SIG_CALL,     /* (args...) -> (results...); callee in aux */
    G_SIG_CALLI,    /* (ptr, args...) -> (results...) */
    G_SIG_IF,       /* (i1) -> (results...) */
    G_SIG_SWITCH,   /* (iN) -> (results...) */
    G_SIG_LOOP,     /* (initial values...) -> (results...) */
    G_SIG_BLOCK,    /* () -> (results...) */
    G_SIG_VALS,     /* terminator carrying values: exit, next, return */
    G_SIG_TRAP,     /* terminator: trap code in aux */
    G_SIG_TAILCALL, /* terminator: (args...) */
    G_SIG_COUNT
} g_sig;

/* What the node's `sub` byte means. */
typedef enum {
    G_SUBK_NONE,
    G_SUBK_ICMP,  /* a g_icmp predicate */
    G_SUBK_FCMP,  /* a g_fcmp predicate */
    G_SUBK_ORDER, /* a g_order */
    G_SUBK_RMW,   /* g_rmw in the low four bits, g_order in the high four */
} g_subk;

enum {
    G_OPF_PURE  = 1u << 0,
    G_OPF_STATE = 1u << 1,
    G_OPF_TRAPS = 1u << 2,
    G_OPF_NT    = 1u << 3,
    G_OPF_MEM   = 1u << 4,
};

typedef enum {
#define G_OP(id, name, kind, sig, subk, flags, opnds, attrs, res) G_##id,
#include "g_ops.inc"
#undef G_OP
    G_OP_COUNT
} g_op;

/* The node keeps its operation in one byte. */
static_assert(G_OP_COUNT <= 256, "g_nodeinfo.op is a uint8_t");

[[nodiscard]] const char *g_op_name(g_op op); /* "?" when op is out of range */
[[nodiscard]] g_opkind g_op_kind(g_op op);
[[nodiscard]] g_sig g_op_sig(g_op op);
[[nodiscard]] g_subk g_op_subk(g_op op);
[[nodiscard]] unsigned g_op_flags(g_op op);
/* Finds an operation by its text name (n bytes, no terminator needed). */
[[nodiscard]] g_err g_op_by_name(const char *s, size_t n, g_op *out);

/* The text form of an operation: the OPERANDS, ATTRS and RESULTS columns of g_ops.inc, each
 * a comma-separated list ("" for "-"). g_op_form(G_OP_COUNT) is the form of `yield`. */
typedef struct {
    const char *operands;
    const char *attrs;
    const char *results;
} g_form;

[[nodiscard]] g_form g_op_form(g_op op);

/* The next item of a form list: sets *item and *len and moves *list past it; false at the
 * end. */
[[nodiscard]] bool g_form_next(const char **list, const char **item, size_t *len);
[[nodiscard]] static inline bool g_form_is(const char *item, size_t len, const char *s) {
    size_t k = 0;
    while (k < len && s[k] == item[k]) k++;
    return k == len && s[k] == '\0';
}

/* A node of `op`, in its `.nt` form when nt is true. The `.nt` form exists only for
 * operations with G_OPF_NT; it is pure. */
typedef struct {
    bool ok;       /* false: the `.nt` form was asked of an operation without one */
    bool state;    /* takes the state token (and gives it back unless a terminator) */
    int16_t nargs; /* value operands, the state token not counted; -1 = variable */
    int16_t nres;  /* results, the state token not counted; -1 = variable */
} g_shape;

[[nodiscard]] g_shape g_op_shape(g_op op, bool nt);
[[nodiscard]] bool g_op_is_pure(g_op op, bool nt);
/* Whether it only states something: no code, no result, and it holds from its place on. */
static inline bool g_op_is_said(g_op op) { return op == G_FACT || op == G_READABLE; }

/* ---- what `sub` holds ------------------------------------------------------------------ */

#define G_ICMP_PREDS(X) X(EQ, "eq") X(NE, "ne") X(SLT, "slt") X(SLE, "sle") X(SGT, "sgt")    \
    X(SGE, "sge") X(ULT, "ult") X(ULE, "ule") X(UGT, "ugt") X(UGE, "uge")
/* o*: ordered (false if either is NaN); u*: unordered (true if either is NaN). */
#define G_FCMP_PREDS(X) X(OEQ, "oeq") X(ONE, "one") X(OLT, "olt") X(OLE, "ole")              \
    X(OGT, "ogt") X(OGE, "oge") X(ORD, "ord") X(UEQ, "ueq") X(UNE, "une") X(ULT, "ult")    \
    X(ULE, "ule") X(UGT, "ugt") X(UGE, "uge") X(UNO, "uno")
#define G_ORDERS(X) X(RELAXED, "relaxed") X(ACQUIRE, "acquire") X(RELEASE, "release")         \
    X(ACQ_REL, "acq_rel") X(SEQ_CST, "seq_cst")
#define G_RMWS(X) X(ADD, "add") X(SUB, "sub") X(AND, "and") X(OR, "or") X(XOR, "xor")         \
    X(XCHG, "xchg")

#define G_ENUM_ICMP_(id, s) G_ICMP_##id,
#define G_ENUM_FCMP_(id, s) G_FCMP_##id,
#define G_ENUM_ORDER_(id, s) G_ORDER_##id,
#define G_ENUM_RMW_(id, s) G_RMW_##id,
typedef enum { G_ICMP_PREDS(G_ENUM_ICMP_) G_ICMP_COUNT } g_icmp;
typedef enum { G_FCMP_PREDS(G_ENUM_FCMP_) G_FCMP_COUNT } g_fcmp;
typedef enum { G_ORDERS(G_ENUM_ORDER_) G_ORDER_COUNT } g_order;
typedef enum { G_RMWS(G_ENUM_RMW_) G_RMW_COUNT } g_rmw;
#undef G_ENUM_ICMP_
#undef G_ENUM_FCMP_
#undef G_ENUM_ORDER_
#undef G_ENUM_RMW_

static_assert(G_ICMP_COUNT <= 256 && G_FCMP_COUNT <= 256, "sub is a uint8_t");
static_assert(G_RMW_COUNT <= 16 && G_ORDER_COUNT <= 16, "an RMW sub packs both in one byte");

/* Name of a `sub` value under kind k ("?" when out of range; "" for G_SUBK_NONE), and the
 * reverse. G_SUBK_RMW names and finds only the operation part. */
[[nodiscard]] const char *g_sub_name(g_subk k, unsigned sub);
[[nodiscard]] g_err g_sub_by_name(g_subk k, const char *s, size_t n, unsigned *out);

static inline uint8_t g_rmw_sub(g_rmw r, g_order o) { return (uint8_t)((unsigned)r | ((unsigned)o << 4)); }
static inline g_rmw g_rmw_sub_op(uint8_t sub) { return (g_rmw)(sub & 0xFu); }
static inline g_order g_rmw_sub_order(uint8_t sub) { return (g_order)(sub >> 4); }

#endif
