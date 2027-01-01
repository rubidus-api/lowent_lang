/* g_run.h - the G-IR interpreter. Internal header.
 *
 * Runs a function of a module that passes g_verify, without lowering it, so a wrong answer
 * further down can be traced to the layer that made it. It runs every operation but calls
 * to externs (directly or through calli), which stop the run as unsupported.
 *
 * Memory is a set of objects: each slot run, each data symbol, each object the host makes
 * with g_run_alloc, and one empty object per function and extern for symaddr. Objects get
 * addresses of the interpreter's own, never reused and never the host's, so a run gives the
 * same answers on every machine. A ptr value carries its address in g_word.lo and the
 * object it was made from in g_word.hi (0: none); in memory only the address is kept, and a
 * ptr loaded back belongs to the live object around its address. Every access is checked:
 * the object must be live, the bytes inside it and the address aligned; a break of the
 * memory precondition ends the run with G_RUN_MEMORY and says which in `why`. A slot dies
 * when its function returns or tail calls, and when the same slot node runs again in the
 * same call. newctx and swapctx run, each place with stacks of its own; the bytes a stack is made
 * of are not used. Bytes of a slot not yet written read as zero, and each such read is counted
 * (g_run_zero_reads): a pass that drops the zero fill must not drop it there.
 *
 * The interpreter keeps its own stacks for calls, regions, values and memory, so neither
 * deep recursion in the program nor deep nesting uses the C stack; a run ends after at
 * most max_steps nodes, max_calls nested calls and max_bytes bytes of live objects.
 */
#ifndef G_RUN_H
#define G_RUN_H

#include "g_ir.h"

/* The bits of one value, low 64 first; bits above the value's width are zero, except that
 * a ptr carries its object in hi (see above). A state token has no bits. */
typedef struct {
    uint64_t lo, hi;
} g_word;

#define G_RUN_ENDS(X)                                                                        \
    X(RETURNED,    "returned")                                                               \
    X(TRAPPED,     "trapped")                                                                \
    X(STEPS,       "ran out of steps")                                                       \
    X(CALLS,       "nested calls past the limit")                                            \
    X(NT_FALSE,    "a .nt operation met the case its proof ruled out")                       \
    X(FACT,        "a fact is false")                                                        \
    X(MEMORY,      "broke the memory precondition")                                          \
    X(BYTES,       "live objects past the byte limit")                                       \
    X(UNSUPPORTED, "an operation this interpreter does not run (a call to an extern)")

/* Why a run ended with G_RUN_MEMORY. */
#define G_RUN_WHYS(X)                                                                        \
    X(NONE,      "-")                                                                        \
    X(NO_OBJECT, "the pointer belongs to no object")                                         \
    X(DEAD,      "the object is no longer live")                                             \
    X(NOT_DATA,  "the object is a function, not memory")                                     \
    X(BOUNDS,    "the bytes are not all inside the object")                                  \
    X(ALIGN,     "the address is not aligned as the operation says")                         \
    X(OVERLAP,   "memcpy between overlapping bytes")                                         \
    X(CLASS,     "its class is stated disjoint from one that has touched these bytes")           \
    X(CALLEE,    "calli to an address that is not a function of that type")                  \
    X(PLACE,     "no place is kept there, or it was gone on from already")                    \
    X(STACK,     "the stack of a place is too small, in use, or gone")                        \
    X(START,     "a place starts at an address that is not a cabi function (ptr, st) -> (st)") \
    X(ENDED,     "the function a place started has returned")

#define G_ENUM_RUN_(id, s) G_RUN_##id,
typedef enum { G_RUN_ENDS(G_ENUM_RUN_) G_RUN_END_COUNT } g_run_end;
#undef G_ENUM_RUN_

[[nodiscard]] const char *g_run_end_name(g_run_end e); /* "returned" ...; "?" out of range */

#define G_ENUM_WHY_(id, s) G_RUN_WHY_##id,
typedef enum { G_RUN_WHYS(G_ENUM_WHY_) G_RUN_WHY_COUNT } g_run_why;
#undef G_ENUM_WHY_

[[nodiscard]] const char *g_run_why_text(g_run_why w); /* "?" out of range */

typedef struct {
    g_run_end end;
    uint32_t node;  /* TRAPPED, NT_FALSE, MEMORY, BYTES, UNSUPPORTED: the node; else G_NONE */
    uint32_t trap;  /* TRAPPED: the trap (g_mod_trapinfo) or G_NONE for div, rem and fcvt,
                       which trap without a code */
    g_run_why why;  /* MEMORY: which part of the precondition broke */
    uint64_t steps; /* nodes run */
} g_run_out;

/* The text of a trap, the one source of it for `lowend run` (after "lowend: ") and for the
 * records compiled code hands the trap routine: "trap <code>: <message>" for trap (a g_trap),
 * or, for G_NONE (div, rem and fcvt), "'<op>' trapped (no trap code)" with the op of node;
 * then " at <file>:<line> in <function>" when node has a place (g_put_loc). */
void g_trap_text(const g_mod *m, uint32_t trap, uint32_t node, g_sink *s);
/* Its first part, without the place. */
void g_trap_why(const g_mod *m, uint32_t trap, uint32_t node, g_sink *s);

/* The exit value of a trap without a code, in `lowend run` and in compiled code alike. */
#define G_RUN_EXIT_NOCODE 3

/* The limits when none is given, so endless recursion or a huge slot ends the run before
 * the host's memory does. */
#define G_RUN_MAX_CALLS 100000u
#define G_RUN_MAX_BYTES (64u << 20)

typedef struct {
    uint64_t max_steps; /* 0: no limit */
    uint32_t max_calls; /* nested calls, the first one counted; 0: G_RUN_MAX_CALLS */
    uint32_t max_bytes; /* bytes of live objects, data and the host's included; 0:
                           G_RUN_MAX_BYTES */
} g_run_limits;

/* An object: [addr, addr + size) at bytes[at ..] of the memory stack. */
typedef struct {
    uint64_t id;    /* the g_word.hi of its pointers; never reused */
    uint64_t addr;
    uint64_t size;
    uint64_t at;
    uint32_t node;  /* slot: the slot node; data, function, extern: the symbol; else G_NONE */
    uint32_t call;  /* slot: the depth of the call that made it */
    uint32_t ctx;   /* slot: whose call, by g_runner.ctxs */
    uint8_t kind;   /* g_run_objkind */
} g_run_obj;

typedef enum { G_RUN_OBJ_SLOT, G_RUN_OBJ_DATA, G_RUN_OBJ_HOST, G_RUN_OBJ_FUNC } g_run_objkind;

/* Reads of slot bytes not yet written, one record per slot node and reading node. */
typedef struct {
    uint32_t slot;  /* the slot node */
    uint32_t node;  /* the load, memcpy or atomic that read */
    uint64_t bytes; /* unwritten bytes read, over all its runs */
    uint64_t times; /* runs that read at least one */
} g_run_zero;

/* What runs on one stack, number 0 on the one the run began with. The one that runs now has its
 * stacks in g_runner, the others here. */
typedef struct {
    void *vals, *frames;
    uint32_t *ctl;
    uint32_t vcap, fcap, ccap, nf, nctl, vtop;
    uint64_t stack, lo, hi;  /* the object its stack lies in, and from where to where */
    uint64_t place, at;      /* the number of the place it goes on from (0: none), kept at this address */
    uint64_t arg, arg_obj;
    uint32_t node;           /* the swapctx to go on after; G_NONE: starts with fn(arg) */
    uint32_t fn;
    bool live;
} g_run_ctx;

typedef struct {
    const g_mod *m;
    g_arena arena;   /* the tables below and the stacks; the stacks grow by doubling */
    uint32_t *loc;   /* value -> its slot in its function's frame */
    uint32_t *nloc;  /* symbol -> slots in a frame of that function */
    void *vals;      /* value stack */
    uint32_t vcap;
    void *frames;    /* call stack */
    uint32_t fcap;
    uint32_t *ctl;   /* region nodes entered, innermost last */
    uint32_t ccap;
    void *tmp;       /* values in flight between a terminator and their new place */
    uint32_t tcap;
    g_run_obj *objs; /* live objects by rising id and address */
    uint32_t nobj, ocap;
    uint32_t nkeep;  /* objects that outlive a run: data, functions, the host's */
    unsigned char *bytes;  /* the memory stack */
    unsigned char *shadow; /* per byte: 1 once written (slot bytes start at 0) */
    uint32_t nbytes, bcap;
    /* memory classes, only when the module states some disjoint (ncls > 0): per byte the set of
     * classes that read it, then the set that wrote it, clsw bytes each */
    unsigned char *marks;
    uint32_t mcap, ncls, clsw;
    uint8_t clsix[256];    /* class -> 1 + its bit, 0 for a class no statement names */
    unsigned char *clsfoe; /* per bit: the set of the classes stated disjoint from it */
    uint64_t next_id, next_addr, live_bytes;
    g_run_ctx *ctxs;
    uint32_t nctx, xcap, cur; /* nctx is 0 until a run makes a place */
    uint64_t next_place;
    g_run_zero *zero;
    uint32_t nzero, zcap;
} g_runner;

/* Verifies m once (G_ERR_VERIFY when it breaks a rule) and prepares to run it. m must stay
 * alive and unchanged while the runner is used. */
[[nodiscard]] g_err g_run_init(g_runner *r, const g_mod *m);
/* The same, with objects placed from address `first` up (g_run_init: 0x10000). Two runners
 * at different addresses give the same answers unless the module looks at an address as a
 * number, which is how a test tells such a module apart. G_ERR_INVALID_ARG unless first is
 * a nonzero multiple of 2^30 below 2^62. */
[[nodiscard]] g_err g_run_init_at(g_runner *r, const g_mod *m, uint64_t first);
void g_run_free(g_runner *r);

/* Runs function fn with args, one per parameter of its type (a state token's word is
 * zero), and on RETURNED writes one word per result into res. A ptr word is an address in
 * lo and an object id or 0 in hi. G_ERR_INVALID_ARG when fn is not a function of the
 * module, a count differs, a word has bits above its type's width or names an object that
 * was never made; G_ERR_NOMEM when the stacks cannot grow. Any other end is in *out. Data
 * and the host's objects keep what a run wrote; a run's slots are gone after it. */
[[nodiscard]] g_err g_run_call(g_runner *r, g_sym fn, const g_word *args, uint32_t nargs, g_word *res,
                               uint32_t nres, const g_run_limits *lim, g_run_out *out);

/* A new object of the host's, `size` bytes (1 or more) aligned to `align` (a power of two
 * up to 2^30), zero and counted as written; *p gets a pointer to its first byte. */
[[nodiscard]] g_err g_run_alloc(g_runner *r, uint64_t size, uint32_t align, g_word *p);
/* The address of symbol s: its bytes for data, an empty object for a function or extern. */
[[nodiscard]] g_err g_run_symaddr(const g_runner *r, g_sym s, g_word *p);
/* The n bytes at p, for the host to read or write between runs; G_ERR_INVALID_ARG unless
 * they lie inside one live object that is not a function. Valid until the next call into
 * the runner. */
[[nodiscard]] g_err g_run_bytes(g_runner *r, g_word p, uint64_t n, unsigned char **out);
/* The reads of unwritten slot bytes so far, over every run of this runner. */
[[nodiscard]] const g_run_zero *g_run_zero_reads(const g_runner *r, uint32_t *n);

#endif /* G_RUN_H */
