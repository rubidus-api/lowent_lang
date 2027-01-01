/* g_pass.h - G-IR optimisation pass pipeline with fixed-point iteration and verification.
 *
 * Internal header. Passes are registered in an immutable table (no mutable global state).
 * g_pass_run_list iterates the pass list until no pass reports *changed == true or
 * opts->max_rounds is reached, running g_verify after every pass that modified the module
 * when opts->verify_each is true.
 */
#ifndef G_PASS_H
#define G_PASS_H

#include "g_ir.h"

#include <stddef.h>

/* When a pass runs. The passes of every round may come in any order and end at the same text; what a
 * settled pass is given is that text, or what the settled ones before it made of it. */
typedef enum {
    G_PASS_EVERY,   /* in every round */
    G_PASS_SETTLED, /* in a round in which no pass of every round changed anything */
    G_PASS_LAST,    /* in a round in which nothing before it changed anything */
    G_PASS_ONCE,    /* the first such round alone: another pass may undo what it did for nothing */
    G_PASS_ASIDE,   /* likewise, and what it changes keeps none of those after it waiting for another round */
    G_PASS_AFTER    /* once, behind the last round: another pass would undo it */
} g_pass_when;

typedef struct {
    const char *name;
    bool drops_check; /* true if the pass removes runtime checks (requires certificates) */
    g_err (*run)(g_mod *m, bool *changed);
    uint8_t settled;  /* g_pass_when */
} g_pass;

typedef struct {
    unsigned opt_level;        /* 0: run nothing; >= 1: run enabled passes */
    const char *const *disabled;
    size_t ndisabled;
    uint32_t max_rounds;       /* 0 uses the default (16) */
    bool verify_each;          /* run g_verify after every pass that reports changed */
} g_pass_opts;

typedef struct {
    uint32_t rounds;           /* fixed-point rounds executed */
    uint32_t runs;             /* individual pass invocations executed */
    uint32_t changed_runs;     /* invocations that reported *changed == true */
    bool hit_limit;            /* true if max_rounds was reached while still changing */
    const char *failed_pass;   /* pass whose output failed g_verify or returned an error */
} g_pass_stats;

/* Immutable table of built-in passes. Sets *count to its length (0 when none registered). */
const g_pass *g_pass_table(size_t *count);

/* Returns true when name matches a built-in pass. */
bool g_pass_known(const char *name);

/* Runs passes[0..npasses) over m according to opts. When opts is null, runs at -O1 with
 * default max_rounds and verify_each = true. Diagnostics on verification failure go to diag. */
[[nodiscard]] g_err g_pass_run_list(g_mod *m, const g_pass *passes, size_t npasses, const g_pass_opts *opts,
                                    g_sink *diag, g_pass_stats *stats);

/* Runs the built-in pass table over m according to opts. */
[[nodiscard]] g_err g_pass_run(g_mod *m, const g_pass_opts *opts, g_sink *diag, g_pass_stats *stats);

/* Helpers shared by rebuild-and-swap optimisation passes. */
/* Clones declarations (types, structs, traps, files, locs, symbols with empty func bodies)
 * preserving exact 1:1 indices from src into freshly initialised dst. */
[[nodiscard]] g_err g_pass_clone_decls(const g_mod *src, g_mod *dst);
/* Whether two modules have the same canonical text; writes it only where walking both does not tell. */
[[nodiscard]] g_err g_pass_same_text(const g_mod *a, const g_mod *b, bool *yes);

/* Tables of a pass that works function by function, with an entry for every value, node or region of the
 * module: only those of the function's own numbers are set to `fill`, the others hold anything, so that the
 * time goes with the size of the function, not of the module. Freed with the arena.
 * size: of an entry, which is also its alignment. */
[[nodiscard]] g_err g_pass_by_val(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out);
[[nodiscard]] g_err g_pass_by_node(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out);
[[nodiscard]] g_err g_pass_by_rgn(g_arena *a, const g_mod *m, const g_span *s, size_t size, int fill, void **out);

/* Compares canonical printed text of *dst and *rebuilt. Replaces *dst with *rebuilt and sets
 * *changed = true only when the canonical text differs; otherwise frees *rebuilt. */
[[nodiscard]] g_err g_pass_commit_if_changed(g_mod *dst, g_mod *rebuilt, bool *changed);

/* Copies the body of function sym from src into dst, a clone of its declarations. cb, when not
 * null, is asked at every node first: it may write something else through b, name the values the
 * node's results stand for in vmap (by src value) and set *handled. */
typedef g_err (*g_pass_node_cb)(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap,
                                bool *handled);
[[nodiscard]] g_err g_pass_rewrite_func(const g_mod *src, g_mod *dst, uint32_t sym, g_pass_node_cb cb, void *ctx);
/* From within cb: one region of src copied to the end of dst_rgn, cb asked at each of its nodes. */
[[nodiscard]] g_err g_pass_copy_rgn(const g_mod *src, g_mod *dst, uint32_t rgn, g_region dst_rgn, g_val *vmap, g_pass_node_cb cb, void *ctx);
/* The same copy with loops that carry more: loop and next n are given count[n] further values, which
 * cb, asked at n, has put into vals; they stand before the state token. Once the loop is made vals holds
 * its new parameters, and made(ctx, n) is called before anything of its body is copied. count may be null:
 * nothing more is carried. begins, when not null, may give the values loop n begins with in place of its own. */
typedef struct {
    const uint32_t *count;
    g_val *vals;
    void (*made)(void *ctx, uint32_t n);
    const g_val *(*begins)(void *ctx, uint32_t n);
} g_pass_more;
[[nodiscard]] g_err g_pass_rewrite_more(const g_mod *src, g_mod *dst, uint32_t sym, g_pass_node_cb cb, void *ctx, const g_pass_more *more);
/* The values an exit, a next or a loop gives its operands to, one after another: the results of the
 * region left, or the parameters of the loop. G_NONE for any other node. */
[[nodiscard]] uint32_t g_pass_given_to(const g_mod *m, uint32_t n);
/* The same copy without the loop parameters and results of regions v with gone[v] != G_NONE: what asks
 * for v asks for the value gone[v] instead, which is not itself gone and is seen where v is given; nothing
 * that stays asks for a v with gone[v] == G_PASS_UNASKED. */
enum : uint32_t { G_PASS_UNASKED = G_NONE - 1 };
[[nodiscard]] g_err g_pass_leave_out(const g_mod *src, g_mod *dst, uint32_t sym, const uint32_t *gone);
/* Writes the checks the passes left out, one line each: `drop: @f trapif code=1 at a.c:3: WHY`. */
void g_pass_put_drops(const g_mod *m, g_sink *s);

/* What g_pass_order knows of the order of values, for another pass. g_orders_tell walks the functions `which` marks and
 * calls visit before each node; there visit may ask of values made before it. */
typedef struct g_orders g_orders;
typedef void (*g_orders_visit)(void *ctx, g_orders *o, uint32_t n);
[[nodiscard]] g_err g_orders_tell(const g_mod *m, const bool *which, g_orders_visit visit, void *ctx);
bool g_orders_known(g_orders *o, uint32_t a, uint32_t b, int64_t w); /* a <= b + w, as unsigned numbers that do not go round */
uint64_t g_orders_least(g_orders *o, uint32_t v); /* v is at least this */

/* An address taken apart: base + by + at, by G_NONE for none. */
typedef struct { uint32_t base, by; uint64_t at; } g_place;
g_place g_place_of(const g_mod *m, uint32_t p);

/* What `readable` says. g_reads_tell calls visit at each node marked in `asked` (by node) where some statement holds;
 * there visit may ask. */
typedef struct g_reads g_reads;
typedef g_err (*g_reads_visit)(void *ctx, const g_reads *r, uint32_t n);
bool g_reads_any(const g_mod *m); /* whether to ask at all */
[[nodiscard]] g_err g_reads_tell(const g_mod *m, const bool *asked, g_reads_visit visit, void *ctx);
bool g_reads_bytes(const g_reads *r, uint32_t p, uint32_t len);          /* the len bytes at p may be read */
bool g_reads_row(const g_reads *r, uint32_t p, uint64_t at, uint32_t n); /* the bytes p + at + i for every i < n may be */

/* Built-in passes. */
[[nodiscard]] g_err g_pass_merge(g_mod *m, bool *changed); /* parameters and results of one value */
[[nodiscard]] g_err g_pass_aegraph(g_mod *m, bool *changed);
[[nodiscard]] g_err g_pass_mem(g_mod *m, bool *changed);
[[nodiscard]] g_err g_pass_loads(g_mod *m, bool *changed);
[[nodiscard]] g_err g_pass_skip(g_mod *m, bool *changed); /* past a question the way there has answered */
[[nodiscard]] g_err g_pass_short(g_mod *m, bool *changed); /* an if on what the if before it decided */
[[nodiscard]] g_err g_pass_ask(g_mod *m, bool *changed); /* what a function asks first, asked before it calls itself */
[[nodiscard]] g_err g_pass_checks(g_mod *m, bool *changed);
[[nodiscard]] g_err g_pass_apart(g_mod *m, bool *changed); /* trapif a or b: trapif a, trapif b */
[[nodiscard]] g_err g_pass_order(g_mod *m, bool *changed); /* checks the order of values decides */
[[nodiscard]] g_err g_pass_sets(g_mod *m, bool *changed); /* one value held against several constants, asked at once */
[[nodiscard]] g_err g_pass_div(g_mod *m, bool *changed); /* division by a constant */
[[nodiscard]] g_err g_pass_fill(g_mod *m, bool *changed); /* a loop that writes one byte over and over: memset */
[[nodiscard]] g_err g_pass_lanes(g_mod *m, bool *changed); /* what a loop does to rows of numbers, 16 bytes at a time */
[[nodiscard]] g_err g_pass_seek(g_mod *m, bool *changed); /* a byte looked for 16 at a time, within `readable` */
[[nodiscard]] g_err g_pass_literal(g_mod *m, bool *changed); /* bytes nobody writes, and short loops over them */
[[nodiscard]] g_err g_pass_words(g_mod *m, bool *changed); /* bytes compared one by one: by words, within `readable` */
[[nodiscard]] g_err g_pass_count(g_mod *m, bool *changed); /* x + 1 if c, x otherwise: x + zext c */
[[nodiscard]] g_err g_pass_strength(g_mod *m, bool *changed); /* n * counter as a sum carried round the loop */
[[nodiscard]] g_err g_pass_walk(g_mod *m, bool *changed); /* an address made of a sum each round: a pointer that walks */
[[nodiscard]] g_err g_pass_late(g_mod *m, bool *changed); /* a sum only the ways out ask for: made there */
[[nodiscard]] g_err g_pass_facts(g_mod *m, bool *changed); /* takes the facts out; run it last */
[[nodiscard]] g_err g_pass_inline(g_mod *m, bool *changed);

#endif /* G_PASS_H */
