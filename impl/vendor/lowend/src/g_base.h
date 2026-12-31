/* g_base.h - lowend's base: errors, arenas, vectors with 32-bit indices, output sinks.
 *
 * Internal header: clients never include it (they include lowend.h). No mutable global
 * state lives here; every piece of state is reached through a caller-owned object.
 */
#ifndef G_BASE_H
#define G_BASE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- errors: returned as values ------------------------------------------------------ */

typedef enum {
    G_OK = 0,
    G_ERR_NOMEM,       /* the system allocator refused */
    G_ERR_OVERFLOW,    /* a size, count or index passed its limit; never a silent wrap */
    G_ERR_INVALID_ARG, /* the caller broke a precondition */
    G_ERR_IO,          /* an output sink failed */
    G_ERR_PARSE,       /* input text is malformed; the diagnostics say where */
    G_ERR_VERIFY,      /* the module breaks a G-IR rule; the diagnostics say which */
} g_err;

[[nodiscard]] const char *g_err_name(g_err e);

/* ---- arena: chunked bump allocation, freed all at once ------------------------------- */

/* The largest single allocation an arena attempts; past it the answer is G_ERR_OVERFLOW. */
#define G_ALLOC_LIMIT                                                                      \
    ((size_t)(SIZE_MAX > 0xFFFFFFFFu ? (size_t)((uint64_t)1 << 40) : (SIZE_MAX >> 2)))

typedef struct g_chunk g_chunk;

typedef struct {
    g_chunk *head;     /* newest chunk first */
    size_t chunk_size; /* bytes per ordinary chunk */
    bool refused;      /* the system allocator has refused a chunk since g_arena_init or _free */
} g_arena;

/* chunk_size 0 means the default (64 KiB). */
void g_arena_init(g_arena *a, size_t chunk_size);
/* Releases every chunk; the arena is empty and usable again afterwards. */
void g_arena_free(g_arena *a);
/* size > 0, align a power of two (<= 4096). The memory is zero-filled. */
[[nodiscard]] g_err g_arena_alloc(g_arena *a, size_t size, size_t align, void **out);
/* The same with whatever the memory held: for a large table of which little is used. */
[[nodiscard]] g_err g_arena_alloc_raw(g_arena *a, size_t size, size_t align, void **out);

/* ---- vectors: arena-backed, indexed by 32-bit numbers -------------------------------- */

/* Indices are uint32_t; UINT32_MAX is kept free as "no index". */
#define G_INDEX_MAX (UINT32_MAX - 1u)

typedef struct {
    unsigned char *data;
    uint32_t len;
    uint32_t cap;
    uint32_t elem_size;
    uint32_t elem_align;
} g_vec;

void g_vec_init(g_vec *v, uint32_t elem_size, uint32_t elem_align);
/* Makes room for at least `cap` elements; past G_INDEX_MAX is G_ERR_OVERFLOW. */
[[nodiscard]] g_err g_vec_reserve(g_vec *v, g_arena *a, uint64_t cap);
/* Copies one element in; its index goes to *index_out (may be null). */
[[nodiscard]] g_err g_vec_push(g_vec *v, g_arena *a, const void *elem, uint32_t *index_out);
/* i < v->len; no check in release builds beyond the caller's contract. */
static inline void *g_vec_at(const g_vec *v, uint32_t i) {
    return v->data + (size_t)i * v->elem_size;
}

/* ---- output sinks: where text goes; the first error sticks --------------------------- */

typedef struct g_sink g_sink;
struct g_sink {
    g_err (*write)(g_sink *s, const char *p, size_t n);
    g_err err; /* the first failure; later writes do nothing */
};

void g_putn(g_sink *s, const char *p, size_t n);
void g_put(g_sink *s, const char *str);
void g_put_u64(g_sink *s, uint64_t v);
void g_put_i64(g_sink *s, int64_t v);
[[nodiscard]] static inline g_err g_sink_err(const g_sink *s) { return s->err; }

/* In-memory sink, growing inside an arena. data[0..len) holds the text (not NUL-ended). */
typedef struct {
    g_sink sink; /* first member: &m->sink converts back to the memsink */
    g_arena *arena;
    char *data;
    size_t len;
    size_t cap;
} g_memsink;

void g_memsink_init(g_memsink *m, g_arena *a);

/* Sink over a stdio stream owned by the caller. */
typedef struct {
    g_sink sink;
    FILE *f;
} g_filesink;

void g_filesink_init(g_filesink *fs, FILE *f);

#endif /* G_BASE_H */
