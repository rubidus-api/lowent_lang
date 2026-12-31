/* g_base.c - errors, arenas, vectors and output sinks. See g_base.h. */
#include "g_base.h"

#include <stdckdint.h>
#include <string.h>

#include "proven/arena.h"
#include "proven/heap.h"

/* ---- errors ---------------------------------------------------------------------------- */

const char *g_err_name(g_err e) {
    switch (e) {
    case G_OK: return "G_OK";
    case G_ERR_NOMEM: return "G_ERR_NOMEM";
    case G_ERR_OVERFLOW: return "G_ERR_OVERFLOW";
    case G_ERR_INVALID_ARG: return "G_ERR_INVALID_ARG";
    case G_ERR_IO: return "G_ERR_IO";
    case G_ERR_PARSE: return "G_ERR_PARSE";
    case G_ERR_VERIFY: return "G_ERR_VERIFY";
    }
    return "G_ERR_UNKNOWN";
}

static g_err from_proven(proven_err_t e) {
    switch (e) {
    case PROVEN_OK: return G_OK;
    case PROVEN_ERR_NOMEM: return G_ERR_NOMEM;
    case PROVEN_ERR_OVERFLOW: return G_ERR_OVERFLOW;
    default: return G_ERR_INVALID_ARG;
    }
}

/* ---- arena ----------------------------------------------------------------------------- */

enum { G_CHUNK_DEFAULT = 64 * 1024, G_ALIGN_MAX = 4096 };

/* A chunk is one heap block: this header, then the bytes a proven arena hands out. */
struct g_chunk {
    g_chunk *next;
    proven_arena_t bump;
    alignas(max_align_t) unsigned char bytes[];
};

void g_arena_init(g_arena *a, size_t chunk_size) {
    a->head = nullptr;
    a->chunk_size = chunk_size ? chunk_size : G_CHUNK_DEFAULT;
    a->refused = false;
}

void g_arena_free(g_arena *a) {
    proven_allocator_t heap = proven_heap_allocator();
    g_chunk *c = a->head;
    while (c) {
        g_chunk *next = c->next;
        heap.free_fn(heap.ctx, c);
        c = next;
    }
    a->head = nullptr;
    a->refused = false;
}

static g_err new_chunk(g_arena *a, size_t usable) {
    size_t total;
    if (ckd_add(&total, usable, sizeof(g_chunk))) return G_ERR_OVERFLOW;
    proven_allocator_t heap = proven_heap_allocator();
    proven_result_mem_mut_t r = heap.alloc_fn(heap.ctx, total, alignof(g_chunk));
    if (r.err != PROVEN_OK) {
        a->refused = true;
        return from_proven(r.err);
    }
    g_chunk *c = (g_chunk *)r.value.ptr;
    c->next = a->head;
    c->bump = proven_arena_create((proven_mem_mut_t){.ptr = c->bytes, .size = usable});
    a->head = c;
    return G_OK;
}

g_err g_arena_alloc_raw(g_arena *a, size_t size, size_t align, void **out) {
    *out = nullptr;
    if (size == 0 || align == 0 || (align & (align - 1)) != 0 || align > G_ALIGN_MAX) {
        return G_ERR_INVALID_ARG;
    }
    if (size > G_ALLOC_LIMIT) return G_ERR_OVERFLOW;

    if (a->head) {
        proven_result_mem_mut_t r = proven_arena_alloc_aligned(&a->head->bump, size, align);
        if (r.err == PROVEN_OK) {
            *out = r.value.ptr;
            return G_OK;
        }
        if (r.err != PROVEN_ERR_NOMEM) return from_proven(r.err);
    }

    /* The current chunk is full: start one that surely fits size + alignment padding. */
    size_t need = size + align; /* cannot overflow: size <= G_ALLOC_LIMIT, align <= 4096 */
    g_err e = new_chunk(a, need > a->chunk_size ? need : a->chunk_size);
    if (e != G_OK) return e;
    proven_result_mem_mut_t r = proven_arena_alloc_aligned(&a->head->bump, size, align);
    if (r.err != PROVEN_OK) return from_proven(r.err);
    *out = r.value.ptr;
    return G_OK;
}

g_err g_arena_alloc(g_arena *a, size_t size, size_t align, void **out) {
    g_err e = g_arena_alloc_raw(a, size, align, out);
    if (e == G_OK) memset(*out, 0, size);
    return e;
}

/* ---- vectors --------------------------------------------------------------------------- */

void g_vec_init(g_vec *v, uint32_t elem_size, uint32_t elem_align) {
    *v = (g_vec){.elem_size = elem_size, .elem_align = elem_align ? elem_align : 1};
}

g_err g_vec_reserve(g_vec *v, g_arena *a, uint64_t cap) {
    if (cap <= v->cap) return G_OK;
    if (cap > G_INDEX_MAX) return G_ERR_OVERFLOW;
    uint64_t grown = (uint64_t)v->cap * 2;
    if (grown < 8) grown = 8;
    if (grown > G_INDEX_MAX) grown = G_INDEX_MAX;
    if (grown < cap) grown = cap;
    size_t bytes;
    if (ckd_mul(&bytes, (size_t)grown, (size_t)v->elem_size)) return G_ERR_OVERFLOW;
    if (bytes > G_ALLOC_LIMIT) {
        /* Retry at exactly the asked capacity before calling it an overflow. */
        if (ckd_mul(&bytes, (size_t)cap, (size_t)v->elem_size) || bytes > G_ALLOC_LIMIT) {
            return G_ERR_OVERFLOW;
        }
        grown = cap;
    }
    void *p = nullptr;
    g_err e = g_arena_alloc_raw(a, bytes, v->elem_align, &p);
    if (e != G_OK) return e;
    if (v->len) memcpy(p, v->data, (size_t)v->len * v->elem_size);
    v->data = p;
    v->cap = (uint32_t)grown;
    return G_OK;
}

g_err g_vec_push(g_vec *v, g_arena *a, const void *elem, uint32_t *index_out) {
    if (v->len >= G_INDEX_MAX) return G_ERR_OVERFLOW;
    if (v->len == v->cap) {
        g_err e = g_vec_reserve(v, a, (uint64_t)v->len + 1);
        if (e != G_OK) return e;
    }
    memcpy(v->data + (size_t)v->len * v->elem_size, elem, v->elem_size);
    if (index_out) *index_out = v->len;
    v->len++;
    return G_OK;
}

/* ---- sinks ----------------------------------------------------------------------------- */

void g_putn(g_sink *s, const char *p, size_t n) {
    if (s->err != G_OK || n == 0) return;
    s->err = s->write(s, p, n);
}

void g_put(g_sink *s, const char *str) { g_putn(s, str, strlen(str)); }

void g_put_u64(g_sink *s, uint64_t v) {
    char buf[20];
    size_t i = sizeof buf;
    do {
        buf[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    g_putn(s, buf + i, sizeof buf - i);
}

void g_put_i64(g_sink *s, int64_t v) {
    if (v < 0) {
        g_putn(s, "-", 1);
        g_put_u64(s, (uint64_t)0 - (uint64_t)v); /* exact for INT64_MIN too */
    } else {
        g_put_u64(s, (uint64_t)v);
    }
}

static g_err memsink_write(g_sink *s, const char *p, size_t n) {
    g_memsink *m = (g_memsink *)s;
    size_t want;
    if (ckd_add(&want, m->len, n)) return G_ERR_OVERFLOW;
    if (want > m->cap) {
        size_t cap = m->cap ? m->cap : 256;
        while (cap < want) {
            if (ckd_mul(&cap, cap, (size_t)2)) return G_ERR_OVERFLOW;
        }
        void *grown = nullptr;
        g_err e = g_arena_alloc(m->arena, cap, 1, &grown);
        if (e != G_OK) return e;
        if (m->len) memcpy(grown, m->data, m->len);
        m->data = grown;
        m->cap = cap;
    }
    memcpy(m->data + m->len, p, n);
    m->len = want;
    return G_OK;
}

void g_memsink_init(g_memsink *m, g_arena *a) {
    *m = (g_memsink){.sink = {.write = memsink_write, .err = G_OK}, .arena = a};
}

static g_err filesink_write(g_sink *s, const char *p, size_t n) {
    g_filesink *fs = (g_filesink *)s;
    return fwrite(p, 1, n, fs->f) == n ? G_OK : G_ERR_IO;
}

void g_filesink_init(g_filesink *fs, FILE *f) {
    *fs = (g_filesink){.sink = {.write = filesink_write, .err = G_OK}, .f = f};
}
