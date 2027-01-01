/* g_ir.h - G-IR in memory: types, values, nodes, regions, symbols, and the builder.
 *
 * Internal header. Everything lives in one module and is reached by 32-bit numbers, never
 * by pointers, so the same input gives the same numbering and the same text. A module owns
 * one arena; g_mod_free releases it all at once.
 *
 * The builder checks only what it cannot leave to the verifier cheaply: operand and result
 * counts against the operation table, the state token in its place, numbers in range, and
 * nothing appended after a region's terminator. Types, dominance and region results are the
 * verifier's job.
 */
#ifndef G_IR_H
#define G_IR_H

#include "g_base.h"
#include "g_ops.h"

#include <stddef.h>
#include <stdint.h>

/* "No index": a handle whose number is G_NONE refers to nothing. */
#define G_NONE UINT32_MAX

/* Regions nest at most this deep inside a function body (the body itself not counted). The
 * reader refuses text past it and the verifier a module past it. */
#define G_MAX_DEPTH 256u

typedef struct { uint32_t i; } g_val;
typedef struct { uint32_t i; } g_node;
typedef struct { uint32_t i; } g_region;
typedef struct { uint32_t i; } g_sym;
typedef struct { uint32_t i; } g_trap;
typedef struct { uint32_t i; } g_ftype;
typedef struct { uint32_t i; } g_struct;

/* ---- types ------------------------------------------------------------------------------ */

#define G_TYPES(X) X(I1, "i1") X(I8, "i8") X(I16, "i16") X(I32, "i32") X(I64, "i64")        \
    X(I128, "i128") X(F32, "f32") X(F64, "f64") X(PTR, "ptr") X(ST, "st")                      \
    X(V16I8, "v16xi8") X(V8I16, "v8xi16") X(V4I32, "v4xi32") X(V2I64, "v2xi64")               \
    X(V4F32, "v4xf32") X(V2F64, "v2xf64")

#define G_ENUM_TY_(id, s) G_TY_##id,
typedef enum { G_TY_NONE, G_TYPES(G_ENUM_TY_) G_TY_COUNT } g_ty;
#undef G_ENUM_TY_

[[nodiscard]] const char *g_ty_name(g_ty t); /* "?" when out of range or G_TY_NONE */
[[nodiscard]] g_err g_ty_by_name(const char *s, size_t n, g_ty *out);
[[nodiscard]] static inline bool g_ty_is_int(g_ty t) { return t >= G_TY_I1 && t <= G_TY_I128; }
[[nodiscard]] static inline bool g_ty_is_float(g_ty t) { return t == G_TY_F32 || t == G_TY_F64; }
/* Lane types: 128 bits read as equal lanes, lane 0 the lowest bits (the first in memory). */
[[nodiscard]] static inline bool g_ty_is_lane(g_ty t) { return t >= G_TY_V16I8 && t <= G_TY_V2F64; }
/* The type of one lane; t itself when t has no lanes. */
[[nodiscard]] static inline g_ty g_ty_elem(g_ty t) {
    switch (t) {
    case G_TY_V16I8: return G_TY_I8;
    case G_TY_V8I16: return G_TY_I16;
    case G_TY_V4I32: return G_TY_I32;
    case G_TY_V2I64: return G_TY_I64;
    case G_TY_V4F32: return G_TY_F32;
    case G_TY_V2F64: return G_TY_F64;
    default: return t;
    }
}
/* How many lanes t has (1 for a type without lanes). */
[[nodiscard]] static inline unsigned g_ty_lanes(g_ty t) {
    return t == G_TY_V16I8 ? 16 : t == G_TY_V8I16 ? 8 : t == G_TY_V4I32 || t == G_TY_V4F32 ? 4 : g_ty_is_lane(t) ? 2 : 1;
}
/* The integer lane type of the same lanes: what comparing two t gives. */
[[nodiscard]] static inline g_ty g_ty_lane_mask(g_ty t) { return t == G_TY_V4F32 ? G_TY_V4I32 : t == G_TY_V2F64 ? G_TY_V2I64 : t; }
/* Bits of a value of type t; ptr is ptr_bits, st is 0. */
[[nodiscard]] unsigned g_ty_bits(g_ty t, unsigned ptr_bits);

/* ---- what the module holds -------------------------------------------------------------- */

enum { G_NF_NT = 1u << 0, G_NF_VOLATILE = 1u << 1, G_NF_CABI = 1u << 2 }; /* g_nodeinfo.flags */

typedef struct {
    uint8_t op;       /* g_op */
    uint8_t sub;      /* compare predicate, memory order, RMW (g_ops.h); class; lane */
    uint8_t ty;       /* type of the first result, G_TY_NONE without results */
    uint8_t flags;    /* G_NF_* */
    uint32_t args;    /* first operand in the argument pool */
    uint32_t nargs;
    uint32_t res;     /* first result value; results are consecutive */
    uint32_t nres;
    uint32_t aux;     /* constant, symbol, trap, function type, alignment, exit depth ... */
    uint32_t sub_rgn; /* first of this node's regions (consecutive), G_NONE without */
    uint32_t nsub;
    uint32_t rgn;     /* the region holding this node */
    uint32_t prev, next; /* order inside the region, G_NONE at the ends */
    uint32_t loc;     /* G_NONE or an index of g_mod.locs */
} g_nodeinfo;

typedef enum {
    G_RK_FUNC,    /* a function body */
    G_RK_BLOCK,   /* the body of `block` */
    G_RK_THEN,    /* `if`, taken when the condition is 1 */
    G_RK_ELSE,    /* `if`, otherwise */
    G_RK_CASE,    /* `switch`, one per case value, then one default */
    G_RK_LOOP,    /* the body of `loop`, run once per round */
} g_rkind;

typedef struct {
    uint8_t kind;     /* g_rkind */
    uint32_t params;  /* first parameter value; parameters are consecutive */
    uint32_t nparams;
    uint32_t first, last; /* nodes, G_NONE when empty */
    uint32_t parent;  /* the node holding this region, G_NONE for a function body */
} g_regioninfo;

typedef enum { G_VD_RESULT, G_VD_PARAM } g_vdef;

typedef struct {
    uint8_t ty;   /* g_ty */
    uint8_t def;  /* g_vdef */
    uint32_t at;  /* the defining node or region */
    uint32_t idx; /* which result or parameter */
} g_valinfo;

typedef struct { uint64_t lo, hi; } g_const; /* bits; i128 uses hi; slot: size, align */

/* A field of a C struct or union layout (g_structinfo): `count` elements of `ty` at `off`.
 * Overlapping offsets are allowed (unions). */
typedef struct {
    uint64_t off;
    uint8_t ty;     /* g_ty */
    uint32_t count; /* >= 1 */
} g_sfield;

typedef struct {
    const char *name; /* in the module arena, NUL-ended */
    uint32_t len;
    uint64_t size;
    uint32_t align;
    uint32_t fields;  /* first in g_mod.sfields */
    uint32_t nfields;
} g_structinfo;

/* ABI modifier of a parameter (func/extern) or call argument (calli.c). */
typedef enum { G_PABI_NONE, G_PABI_BYVAL, G_PABI_SRET, G_PABI_COUNT } g_pabi_kind;

typedef struct {
    uint8_t ext;   /* g_ext (used on calli.c; G_EXT_NONE on sym pabi) */
    uint8_t kind;  /* g_pabi_kind */
    uint32_t st;   /* g_struct index when kind != G_PABI_NONE, else G_NONE */
} g_pabi;

typedef struct {
    uint32_t params, nparams; /* in g_mod.tys */
    uint32_t results, nres;
    const g_pabi *pabi;       /* null or nparams entries (calli.c) */
} g_ftypeinfo;

typedef enum { G_SK_FUNC, G_SK_EXTERN, G_SK_DATA } g_symkind;

/* How the C side of an extern widens a narrow integer (g_syminfo.ext): C takes a signed char
 * or short sign-extended to 32 bits, an unsigned one or a _Bool zero-extended. Written after
 * the type in the text: `extern @putc(i8 sext, ptr) -> (i32)`. */
typedef enum { G_EXT_NONE, G_EXT_ZERO, G_EXT_SIGN, G_EXT_COUNT } g_ext;

typedef struct {
    const char *name; /* in the module arena, NUL-ended */
    uint32_t len;
    uint8_t kind;     /* g_symkind */
    uint8_t conv;     /* calling convention, G_SK_EXTERN only; 0 = the platform C ABI */
    uint32_t ftype;   /* G_SK_FUNC, G_SK_EXTERN */
    uint32_t body;    /* G_SK_FUNC: the body region */
    uint32_t align;   /* G_SK_DATA */
    const unsigned char *bytes; /* G_SK_DATA, in the module arena */
    uint32_t nbytes;
    const uint8_t *ext; /* G_SK_EXTERN: g_ext of each parameter, then each result; null for none */
    const g_pabi *pabi; /* G_SK_FUNC/G_SK_EXTERN: nparams entries for byval/sret; null for none */
    bool exported;      /* G_SK_FUNC: marked export, for C to call by its prototype (`export`) */
    bool cabi;          /* G_SK_FUNC: marked cabi, local C-ABI function (callbacks) */
} g_syminfo;

static inline bool g_sym_is_cabi(const g_syminfo *s) { return s->exported || s->cabi; }

typedef struct {
    uint32_t code;    /* the front end's number */
    const char *msg;  /* in the module arena, NUL-ended */
    uint32_t msglen;
    int32_t exit_value;
} g_trapinfo;

/* Memory classes. A plain load or store may carry a class, 1 to 255, in its `sub` byte (0: none).
 * The front end states with `disjoint A B cert=N` that no byte touched under class A is, while its
 * object lives, touched under class B, unless neither access writes. The proof is the front end's,
 * under its number N; the interpreter stops at an access that breaks it, compiled code trusts it. */
typedef struct {
    uint8_t a, b; /* 0 < a < b */
    uint32_t cert;
} g_disjoint;

/* What `fact %v lo=L hi=H cert=N` states: where control reaches it, v is one of the values met
 * going up from L to H, past the largest back to 0: v - L <= H - L, both modulo 2^width. So -5 to
 * 5 and 0 to 200 of an i8 are written alike. v is an integer of at most 64 bits. The proof is the
 * front end's, under its number N; the interpreter stops where it is false, compiled code trusts it. */
typedef struct {
    uint64_t lo, hi;
    uint32_t cert;
} g_factinfo;

/* A check a pass left out, and on what evidence. Not part of the text form: g_pass_put_drops
 * writes them. */
#define G_DROPWHYS(X)                                                                          \
    X(CONST,  "its condition is the constant 0")                                               \
    X(PASSED, "the same condition has passed the trapif")                                      \
    X(ELSE,   "its condition is 0 where the if goes on")                                       \
    X(FACT,   "its condition is 0 by what is proved of its operands")                          \
    X(ORDER,  "its condition is 0 by the order of the values on every way to it")              \
    X(DEAD,   "no input reaches it: the if above it is decided")

#define G_ENUM_DROP_(id, s) G_DROP_##id,
typedef enum { G_DROPWHYS(G_ENUM_DROP_) G_DROP_COUNT } g_dropwhy;
#undef G_ENUM_DROP_

typedef struct {
    uint32_t sym, trap; /* the function and the trap (its index) */
    uint32_t loc;       /* of the check, G_NONE without */
    uint32_t by_loc;    /* of the node the evidence is, G_NONE without */
    uint8_t why;        /* g_dropwhy */
    uint8_t ncerts;     /* G_DROP_FACT: the proofs it rests on */
    uint32_t cert[2];
} g_dropinfo;

typedef struct { uint8_t bit[256][32]; } g_classmap; /* which classes are stated disjoint */

static inline bool g_op_has_class(g_op op) { return op == G_LOAD || op == G_STORE; }
/* Whether `sub` is the number of a lane (extract, insert). */
static inline bool g_op_has_lane(g_op op) { return op == G_EXTRACT || op == G_INSERT; }

typedef struct {
    uint32_t file;    /* index of g_mod.files */
    uint32_t line;
    uint32_t fn;      /* index of g_mod.fnames: the function the place stands in, also once inlined; or G_NONE */
} g_locinfo;

typedef struct { const char *s; uint32_t len; } g_name; /* any bytes: a zero byte does not end it */

typedef struct {
    g_arena arena;
    unsigned ptr_bits; /* 32 or 64 */
    g_vec nodes;   /* g_nodeinfo */
    g_vec vals;    /* g_valinfo */
    g_vec rgns;    /* g_regioninfo */
    g_vec args;    /* uint32_t value numbers */
    g_vec consts;  /* g_const */
    g_vec tys;     /* uint8_t g_ty, for function types */
    g_vec ftypes;  /* g_ftypeinfo */
    g_vec syms;    /* g_syminfo, in definition order */
    g_vec structs; /* g_structinfo, in definition order */
    g_vec sfields; /* g_sfield */
    g_vec traps;   /* g_trapinfo */
    g_vec disjoints; /* g_disjoint, each pair once */
    g_vec facts;   /* g_factinfo, one for each fact node (its aux) */
    g_vec drops;   /* g_dropinfo, in the order the passes left them out */
    g_vec files;   /* const char * */
    g_vec locs;    /* g_locinfo */
    g_vec fnames;  /* g_name; one name may stand here more than once */
} g_mod;

/* ptr_bits is 32 or 64. */
[[nodiscard]] g_err g_mod_init(g_mod *m, unsigned ptr_bits);
void g_mod_free(g_mod *m);

/* Accessors: the number must be in range (the caller's contract). */
static inline g_nodeinfo *g_mod_node(const g_mod *m, g_node n) { return g_vec_at(&m->nodes, n.i); }
static inline g_valinfo *g_mod_val(const g_mod *m, g_val v) { return g_vec_at(&m->vals, v.i); }
static inline g_regioninfo *g_mod_rgn(const g_mod *m, g_region r) { return g_vec_at(&m->rgns, r.i); }
static inline g_syminfo *g_mod_sym(const g_mod *m, g_sym s) { return g_vec_at(&m->syms, s.i); }
static inline g_trapinfo *g_mod_trapinfo(const g_mod *m, g_trap t) { return g_vec_at(&m->traps, t.i); }
static inline g_ftypeinfo *g_mod_ftypeinfo(const g_mod *m, g_ftype f) { return g_vec_at(&m->ftypes, f.i); }
static inline g_structinfo *g_mod_structinfo(const g_mod *m, g_struct s) { return g_vec_at(&m->structs, s.i); }
static inline const g_sfield *g_mod_sfield(const g_mod *m, const g_structinfo *s, uint32_t k) {
    return g_vec_at(&m->sfields, s->fields + k);
}
static inline const g_const *g_mod_const(const g_mod *m, uint32_t i) { return g_vec_at(&m->consts, i); }
static inline uint32_t g_mod_arg(const g_mod *m, const g_nodeinfo *n, uint32_t k) {
    return *(const uint32_t *)g_vec_at(&m->args, n->args + k);
}
static inline g_ty g_mod_ftype_param(const g_mod *m, const g_ftypeinfo *f, uint32_t k) {
    return (g_ty)*(const uint8_t *)g_vec_at(&m->tys, f->params + k);
}
static inline g_ty g_mod_ftype_result(const g_mod *m, const g_ftypeinfo *f, uint32_t k) {
    return (g_ty)*(const uint8_t *)g_vec_at(&m->tys, f->results + k);
}
static inline g_val g_node_result(const g_mod *m, g_node n, uint32_t k) {
    return (g_val){g_mod_node(m, n)->res + k};
}
static inline g_val g_region_param(const g_mod *m, g_region r, uint32_t k) {
    return (g_val){g_mod_rgn(m, r)->params + k};
}
static inline g_region g_node_region(const g_mod *m, g_node n, uint32_t k) {
    return (g_region){g_mod_node(m, n)->sub_rgn + k};
}

/* ---- module-level things ---------------------------------------------------------------- */

[[nodiscard]] g_err g_mod_ftype(g_mod *m, const g_ty *params, uint32_t nparams,
                                const g_ty *results, uint32_t nres, g_ftype *out);
[[nodiscard]] g_err g_mod_ftype_pabi(g_mod *m, const g_ty *params, uint32_t nparams,
                                     const g_ty *results, uint32_t nres, const g_pabi *pabi, g_ftype *out);
/* A C struct/union layout. Names are unique across structs and symbols. */
[[nodiscard]] g_err g_mod_struct(g_mod *m, const char *name, size_t len, uint64_t size, uint32_t align,
                                 const g_sfield *fields, uint32_t nfields, g_struct *out);
[[nodiscard]] g_err g_mod_find_struct(const g_mod *m, const char *name, size_t len, g_struct *out);
/* A function: its body region gets one parameter per parameter type. Names are unique
 * across functions, externs, data and structs. */
[[nodiscard]] g_err g_mod_func(g_mod *m, const char *name, size_t len, g_ftype ft,
                               g_sym *out, g_region *body);
/* An extern; ext is null or holds a g_ext for each parameter and then each result of ft. */
[[nodiscard]] g_err g_mod_extern(g_mod *m, const char *name, size_t len, g_ftype ft,
                                 unsigned conv, const uint8_t *ext, g_sym *out);
/* Sets parameter ABI modifiers (byval/sret) on a function or extern; pabi is null or
 * nparams entries of its function type (ext must be G_EXT_NONE). */
[[nodiscard]] g_err g_mod_sym_pabi(g_mod *m, g_sym s, const g_pabi *pabi);
[[nodiscard]] g_err g_mod_data(g_mod *m, const char *name, size_t len, uint32_t align,
                               const void *bytes, uint32_t nbytes, g_sym *out);
[[nodiscard]] g_err g_mod_find_sym(const g_mod *m, const char *name, size_t len, g_sym *out);
/* Trap codes are unique in a module. */
[[nodiscard]] g_err g_mod_trap(g_mod *m, uint32_t code, const char *msg, size_t len,
                               int32_t exit_value, g_trap *out);
/* States that classes a and b (a < b) never touch the same byte, by the front end's proof cert. */
[[nodiscard]] g_err g_mod_disjoint(g_mod *m, uint32_t a, uint32_t b, uint32_t cert);
[[nodiscard]] g_err g_mod_drop(g_mod *m, const g_dropinfo *d);
void g_mod_classmap(const g_mod *m, g_classmap *map);
static inline bool g_classes_disjoint(const g_classmap *map, uint8_t a, uint8_t b) {
    return (map->bit[a][b / 8] >> (b % 8)) & 1;
}
/* A place in no function; g_mod_loc_in: in function fn, an index g_mod_fname gave, or G_NONE. */
[[nodiscard]] g_err g_mod_loc(g_mod *m, const char *file, size_t len, uint32_t line, uint32_t *out);
[[nodiscard]] g_err g_mod_loc_in(g_mod *m, const char *file, size_t len, uint32_t line, uint32_t fn, uint32_t *out);
[[nodiscard]] g_err g_mod_fname(g_mod *m, const char *name, size_t len, uint32_t *out);
/* Takes every place out of the module, as if its text had none. */
void g_mod_no_places(g_mod *m);
/* The function place loc stands in, or nullptr. */
const g_name *g_mod_loc_fn(const g_mod *m, uint32_t loc);
/* " at FILE:LINE", and " in FUNCTION" when the place has one; nothing for G_NONE. */
void g_put_loc(const g_mod *m, uint32_t loc, g_sink *s);

/* ---- the builder ----------------------------------------------------------------------- */

/* Where the numbers of one function lie, each from lo up to below hi: the body and its parameters are given
 * out with the declarations, everything else when the body is built. Numbers of others may lie between. */
typedef struct {
    uint32_t body, params, nparams;
    uint32_t vlo, vhi, nlo, nhi, rlo, rhi; /* values, nodes, regions */
} g_span;
[[nodiscard]] g_span g_mod_span(const g_mod *m, uint32_t sym);
/* Sets the function's own entries of a table by value, `size` bytes each. */
void g_span_fill(const g_span *s, void *by_val, size_t size, int fill);

typedef struct {
    g_mod *m;
    g_region at;  /* nodes are appended at the end of this region */
    uint32_t loc; /* given to every new node; G_NONE by default */
} g_b;

void g_b_init(g_b *b, g_mod *m, g_region at);
static inline void g_b_at(g_b *b, g_region r) { b->at = r; }
static inline void g_b_set_loc(g_b *b, uint32_t loc) { b->loc = loc; }

/* Appends one plain node or terminator. The state token, when the operation takes it, is
 * the last operand and (except for terminators) the last result, of type st. rtys gives
 * every result type including the state token. node_flags is G_NF_*. */
[[nodiscard]] g_err g_b_op(g_b *b, g_op op, unsigned sub, unsigned node_flags,
                           const g_val *args, uint32_t nargs, const g_ty *rtys, uint32_t nres,
                           uint32_t aux, g_node *out);

[[nodiscard]] g_err g_b_iconst(g_b *b, g_ty ty, uint64_t lo, uint64_t hi, g_val *out);
[[nodiscard]] g_err g_b_fconst(g_b *b, g_ty ty, uint64_t bits, g_val *out);
/* A pure operation whose result has the type of its first operand (arithmetic, bits,
 * unary, floating point, ptradd). */
[[nodiscard]] g_err g_b_pure(g_b *b, g_op op, const g_val *args, uint32_t nargs, g_val *out);
/* addo / subo / mulo: (value, overflow). */
[[nodiscard]] g_err g_b_ovf(g_b *b, g_op op, g_val x, g_val y, g_val *v, g_val *o);
/* div / rem in their trapping form: takes and gives the state token. */
[[nodiscard]] g_err g_b_divst(g_b *b, g_op op, g_val x, g_val y, g_val st, g_val *v, g_val *st_out);
/* div / rem in their `.nt` form: pure; the caller holds the proof that it cannot trap. */
[[nodiscard]] g_err g_b_divnt(g_b *b, g_op op, g_val x, g_val y, g_val *v);
[[nodiscard]] g_err g_b_icmp(g_b *b, g_icmp pred, g_val x, g_val y, g_val *out);
[[nodiscard]] g_err g_b_fcmp(g_b *b, g_fcmp pred, g_val x, g_val y, g_val *out);
[[nodiscard]] g_err g_b_select(g_b *b, g_val c, g_val x, g_val y, g_val *out);
/* zext, sext, trunc, itof.*, fext, ftrunc, bitcast: to type `to`. */
[[nodiscard]] g_err g_b_conv(g_b *b, g_op op, g_val x, g_ty to, g_val *out);
/* fcvt.s / fcvt.u, trapping form. */
[[nodiscard]] g_err g_b_fcvt(g_b *b, g_op op, g_val x, g_ty to, g_val st, g_val *v, g_val *st_out);
[[nodiscard]] g_err g_b_load(g_b *b, g_ty ty, g_val p, uint32_t align, g_val st, g_val *v, g_val *st_out);
[[nodiscard]] g_err g_b_store(g_b *b, g_val p, g_val v, uint32_t align, g_val st, g_val *st_out);
/* A slot of `size` bytes aligned to `align`, created zero-filled. */
[[nodiscard]] g_err g_b_slot(g_b *b, uint64_t size, uint64_t align, g_val st, g_val *p, g_val *st_out);
[[nodiscard]] g_err g_b_symaddr(g_b *b, g_sym s, g_val *out);
/* A place, 64 bytes, from which fn(arg) starts on `size` bytes of stack; and: keep this place, go on from that. */
[[nodiscard]] g_err g_b_newctx(g_b *b, g_val place, g_val stack, g_val size, g_val fn, g_val arg, g_val st, g_val *st_out);
[[nodiscard]] g_err g_b_swapctx(g_b *b, g_val from, g_val to, g_val st, g_val *st_out);
[[nodiscard]] g_err g_b_readable(g_b *b, g_val p, g_val n); /* n bytes at p may be read; n is an i64 */
[[nodiscard]] g_err g_b_fact(g_b *b, g_val v, uint64_t lo, uint64_t hi, uint32_t cert);
[[nodiscard]] g_err g_b_trapif(g_b *b, g_val cond, g_trap t, g_val st, g_val *st_out);
/* A direct call: results follow the callee's function type (its last result is st). */
[[nodiscard]] g_err g_b_call(g_b *b, g_sym callee, const g_val *args, uint32_t nargs, g_node *out);
/* An indirect call through `fn` with function type ft. */
[[nodiscard]] g_err g_b_calli(g_b *b, g_ftype ft, g_val fn, const g_val *args, uint32_t nargs,
                              g_node *out);
/* A C-ABI indirect call (`calli.c`) through `fn` with function type ft (and its pabi). */
[[nodiscard]] g_err g_b_calli_c(g_b *b, g_ftype ft, g_val fn, const g_val *args, uint32_t nargs,
                                g_node *out);

/* Regions. The new regions are empty; build into them with g_b_at. */
[[nodiscard]] g_err g_b_if(g_b *b, g_val cond, const g_ty *rtys, uint32_t nres, g_node *out,
                           g_region *then_r, g_region *else_r);
/* ncases case values, then one default: *first is the first of ncases + 1 consecutive
 * regions (case k is first.i + k, the default is first.i + ncases). */
[[nodiscard]] g_err g_b_switch(g_b *b, g_val sel, const uint64_t *cases, uint32_t ncases,
                               const g_ty *rtys, uint32_t nres, g_node *out, g_region *first);
/* The body gets one parameter per initial value, of the same type. */
[[nodiscard]] g_err g_b_loop(g_b *b, const g_val *init, uint32_t ninit, const g_ty *rtys,
                             uint32_t nres, g_node *out, g_region *body);
[[nodiscard]] g_err g_b_block(g_b *b, const g_ty *rtys, uint32_t nres, g_node *out, g_region *body);

/* Terminators. */
[[nodiscard]] g_err g_b_exit(g_b *b, uint32_t depth, const g_val *vals, uint32_t n); /* 0: yield */
[[nodiscard]] g_err g_b_next(g_b *b, const g_val *vals, uint32_t n);
[[nodiscard]] g_err g_b_return(g_b *b, const g_val *vals, uint32_t n);
[[nodiscard]] g_err g_b_trap(g_b *b, g_trap t, g_val st);
[[nodiscard]] g_err g_b_tailcall(g_b *b, g_sym callee, const g_val *args, uint32_t nargs);

/* ---- text ------------------------------------------------------------------------------ */

/* Writes the module as `.gir` text (the form is described in g_print.c). Values are numbered
 * %0, %1, ... ($n for state tokens) per function in text order, so the same module always
 * gives the same text: the canonical text. Returns the sink's first error. */
[[nodiscard]] g_err g_print_mod(const g_mod *m, g_sink *s);

/* Reads `.gir` text into m, which it initialises (free it with g_mod_free whatever the
 * result). Errors go to diag (may be null) as "<line>:<col>: <reason>" lines, syntax errors
 * of the whole text first, then declarations, then bodies; reading goes on after an error.
 * Printing what it read gives the canonical text. G_OK when the text had no error,
 * G_ERR_PARSE otherwise. The text must stay alive only during the call. */
[[nodiscard]] g_err g_parse_mod(g_mod *m, const char *text, size_t n, g_sink *diag);

/* ---- the verifier ----------------------------------------------------------------------- */

/* The verifier's rules, each with the line that states it. A broken rule is reported as
 * "@<function>: node <k> '<word>'[ at "<file>":<line>]: <reason>": k counts the function's
 * nodes from 1 in text order, the location is the node's when it has one, and values are
 * named %n / $n as the printer numbers them (%?<module number> for a value the function's
 * text does not define). Rules of the whole module drop the node, or the function too. */
#define G_VRULES(X)                                                                            \
    X(FTYPE,     "a function type holds types only, st at most once and last")                \
    X(BODY,      "a function has a body region whose parameters match its type")              \
    X(LINK,      "nodes are in range, link to their neighbours and region, reached once")     \
    X(UNREACHED, "every node belongs to a function")                                          \
    X(TERM,      "a region is not empty and ends with its only terminator")                   \
    X(NODE,      "operation, flags and sub byte are known and allowed together")              \
    X(OPERANDS,  "operands are values of the module")                                         \
    X(RESULTS,   "results are values defined by their node, the node's type the first")       \
    X(REGIONS,   "a region node holds the regions of its operation, which point back")        \
    X(DEPTH,     "regions nest at most G_MAX_DEPTH deep")                                     \
    X(VALTYPE,   "every value has a type")                                                    \
    X(ARITY,     "operand and result counts fit the operation")                               \
    X(STATE,     "an operation with the state token takes it last and gives it last")         \
    X(DOM,       "a value is used only where its definition is visible")                      \
    X(LINEAR,    "a state token is used at most once on each path, outside tokens not per round") \
    X(DROP,      "a state token is used before its path leaves the region that defines it")  \
    X(TY_INT,    "integer operations take and give one integer type")                         \
    X(TY_FLOAT,  "floating-point operations take and give one float type")                    \
    X(TY_CMP,    "a comparison takes two values of one type and gives i1")                    \
    X(TY_SELECT, "select takes i1 and two values of one type that is not st")                 \
    X(TY_CONV,   "a conversion goes between the kinds and widths it names")                   \
    X(TY_MEM,    "memory operations take ptr, a pointer-wide length and types memory holds")  \
    X(TY_ATOMIC, "atomics hold i8 to i64 or ptr and use an order their operation allows")     \
    X(TY_COND,   "a condition is i1 and a switch selector an integer")                        \
    X(TY_LANE,   "a lane operation keeps the lanes and their type, and no C function or struct has lanes") \
    X(CONST,     "a constant is an integer or float that fits its type")                      \
    X(ALIGN,     "alignments are powers of two up to 2^30 and a slot is not empty")           \
    X(SYMBOL,    "symaddr names a symbol, a call a function or an extern")                    \
    X(TRAP,      "trapif and trap name a trap the module declares")                           \
    X(FACT,      "a fact bounds an integer of at most 64 bits by two numbers of its type")      \
    X(CALL_SIG,  "a call's address is ptr and its values match the callee's type")            \
    X(SWITCH,    "case values fit the selector and differ")                                   \
    X(LOOP,      "a loop body's parameters match the loop's initial values")                  \
    X(EXIT,      "exit ends a region inside the function, not the function body")             \
    X(EXIT_VALS, "yield and exit give the results of the region they end")                    \
    X(NEXT,      "next ends a loop body and passes its parameters")                           \
    X(RETURN,    "return gives the function's results")                                       \
    X(TAILCALL,  "a tail call's callee gives the function's results")                        \
    X(EXT,       "an extern's i1, i8 and i16 say their extension (i1 zext only), no other type does") \
    X(EXPORT,    "only a function is marked export or cabi (not both), and it gives at most one value besides st") \
    X(STRUCT,    "a struct has nonzero size divisible by its alignment, valid fields inside it, and byval/sret name one on ptr")

#define G_ENUM_VR_(id, s) G_VR_##id,
typedef enum { G_VRULES(G_ENUM_VR_) G_VR_COUNT } g_vrule;
#undef G_ENUM_VR_

[[nodiscard]] const char *g_vrule_name(g_vrule r); /* "FTYPE" ...; "?" when out of range */
[[nodiscard]] const char *g_vrule_text(g_vrule r); /* the rule's line */

/* Checks m against every rule. Reports go to diag (may be null), one line each, at most 50.
 * *first (may be null) gets the rule of the first report, G_VR_COUNT when none. G_OK when
 * no rule is broken, G_ERR_VERIFY when one is, G_ERR_NOMEM when the verifier's own memory
 * runs out. Any module is safe to give, however it is broken. */
[[nodiscard]] g_err g_verify(const g_mod *m, g_sink *diag, g_vrule *first);

#endif /* G_IR_H */
