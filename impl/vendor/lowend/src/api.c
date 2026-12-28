/* api.c - the public functions of lowend.h. */
#include "api.h"

#include "g_pass.h"
#include "g_text.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* What level 1 turns on past the G-IR passes. */
static const struct {
    const char *name;
    uint32_t flag;
} backend_passes[] = {{"isel", L_F_ISEL}, {"layout", L_F_LAYOUT}, {"unused", L_F_UNUSED}};
enum { NBACKEND = sizeof backend_passes / sizeof backend_passes[0] };

bool api_pass_known(const char *name, bool backend) {
    if (g_pass_known(name)) return true;
    for (size_t k = 0; backend && k < NBACKEND; k++)
        if (strcmp(name, backend_passes[k].name) == 0) return true;
    return false;
}

const l_backend *api_backend(const char *target) {
    if (!target || strcmp(target, l_x64_backend()->target()->name) == 0) return l_x64_backend();
    if (strcmp(target, l_x64w_backend()->target()->name) == 0) return l_x64w_backend();
    return strcmp(target, l_a64_backend()->target()->name) == 0 ? l_a64_backend() : nullptr;
}

/* Each line of text[0..n) to s, after "file:" (and a space when sep). */
static void put_lines(g_sink *s, const char *file, const g_memsink *t, bool sep) {
    size_t start = 0;
    for (size_t k = 0; k <= t->len; k++) {
        if (k < t->len && t->data[k] != '\n') continue;
        if (k > start) {
            g_put(s, file);
            g_put(s, sep ? ": " : ":");
            g_putn(s, t->data + start, k - start);
            g_put(s, "\n");
        }
        start = k + 1;
    }
}

/* The line "file: what: why", and the status that stands for e. */
static lowend_status fail(g_sink *msg, const char *file, const char *what, const char *why, g_err e) {
    g_put(msg, file);
    g_put(msg, ": ");
    if (what) {
        g_put(msg, what);
        g_put(msg, ": ");
    }
    g_put(msg, why ? why : g_err_name(e));
    g_put(msg, "\n");
    return e == G_ERR_NOMEM ? LOWEND_NO_MEMORY : e == G_ERR_OVERFLOW || e == G_OK ? LOWEND_UNSUPPORTED : LOWEND_INTERNAL;
}

lowend_status api_load(g_mod *m, const char *gir, size_t len, bool verify, const char *file, g_sink *msg) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink diag;
    g_memsink_init(&diag, &a);
    lowend_status st = LOWEND_OK;
    g_err e = g_parse_mod(m, gir, len, &diag.sink);
    bool read = e == G_OK;
    if (read && verify) e = g_verify(m, &diag.sink, nullptr);
    if (e != G_OK) {
        if (e != G_ERR_NOMEM) put_lines(msg, file, &diag, read);
        if (e == G_ERR_PARSE || e == G_ERR_VERIFY) st = g_sink_err(&diag.sink) == G_ERR_NOMEM ? LOWEND_NO_MEMORY : LOWEND_BAD_INPUT;
        else st = fail(msg, file, nullptr, nullptr, e);
    }
    g_arena_free(&a);
    return st;
}

lowend_status api_passes(g_mod *m, const lowend_options *o, const char *file, g_sink *msg) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink diag;
    g_memsink_init(&diag, &a);
    if (o->no_places) g_mod_no_places(m);
    g_pass_opts po = {.opt_level = (unsigned)o->level, .disabled = o->disabled, .ndisabled = o->ndisabled, .verify_each = true};
    g_pass_stats ps = {0};
    g_err e = g_pass_run(m, &po, &diag.sink, &ps);
    lowend_status st = LOWEND_OK;
    if (e != G_OK) {
        put_lines(msg, file, &diag, true);
        g_put(msg, file);
        g_put(msg, ": pass '");
        g_put(msg, ps.failed_pass ? ps.failed_pass : "?");
        st = fail(msg, "'", nullptr, nullptr, e);
    }
    g_arena_free(&a);
    return st;
}

lowend_status api_compile(const g_mod *m, const lowend_options *o, const bool *exported, uint32_t xflags,
                          const char *file, g_arena *a, g_sink *msg, g_sink *out) {
    for (size_t k = 0; o->level > 0 && k < NBACKEND; k++) {
        bool off = false;
        for (size_t j = 0; j < o->ndisabled; j++) off |= strcmp(o->disabled[j], backend_passes[k].name) == 0;
        if (!off) xflags |= backend_passes[k].flag;
    }
    const l_backend *t = api_backend(o->target);
    if (!t) return fail(msg, file, nullptr, nullptr, G_ERR_INVALID_ARG); /* take_options and the tool ask first */
    m_mod mm;
    g_err e = m_mod_init(&mm, t->target());
    if (e != G_OK) return fail(msg, file, nullptr, nullptr, e);
    const char *why = nullptr;
    uint32_t at = G_NONE;
    e = l_compile(t, m, &mm, exported, xflags, a, out, &why, &at);
    lowend_status st = LOWEND_OK;
    if (e != G_OK || why) {
        g_put(msg, file);
        g_put(msg, ": ");
        if (at != G_NONE && at < m->syms.len) {
            const g_syminfo *si = g_mod_sym(m, (g_sym){at});
            g_put(msg, "@");
            g_putn(msg, si->name, si->len);
            g_put(msg, ": ");
        }
        st = fail(msg, "not compiled", nullptr, why, e);
    }
    m_mod_free(&mm);
    return st;
}

/* The options to use into *o; or false, having said what is wrong with them. */
static bool take_options(const lowend_options *given, lowend_options *o, g_sink *msg) {
    *o = (lowend_options){.size = sizeof *o, .level = 1, .file_name = "input"};
    if (!given) return true;
    const char *why = nullptr, *name = nullptr;
    if (given->size < sizeof *o && given->size != offsetof(lowend_options, target) &&
        given->size != offsetof(lowend_options, no_places)) { /* earlier ones ended there */
        why = "options: size is not sizeof(lowend_options)";
    } else {
        /* members this version does not know: fine as long as they ask for nothing */
        const unsigned char *b = (const unsigned char *)given;
        for (size_t k = sizeof *o; k < given->size && !why; k++)
            if (b[k]) why = "options: a member this version of lowend does not know is set";
    }
    if (!why) {
        memcpy(o, given, given->size < sizeof *o ? given->size : sizeof *o); /* what an older caller lacks stays unset */
        o->size = sizeof *o;
        if (!o->file_name) o->file_name = "input";
        if (o->level != 0 && o->level != 1) why = "options: level is neither 0 nor 1";
        else if (o->no_places != 0 && o->no_places != 1) why = "options: no_places is neither 0 nor 1";
        else if (o->ndisabled && !o->disabled) why = "options: disabled is null";
        for (size_t k = 0; !why && k < o->ndisabled; k++) {
            if (!o->disabled[k]) why = "options: a disabled pass is null";
            else if (!api_pass_known(o->disabled[k], true)) {
                why = "options: unknown pass ";
                name = o->disabled[k];
            }
        }
    }
    if (!why && !api_backend(o->target)) {
        why = "options: unknown target ";
        name = o->target;
    }
    if (!why) return true;
    g_put(msg, why);
    if (name) {
        g_put(msg, "'");
        g_put(msg, name);
        g_put(msg, "'");
    }
    g_put(msg, "\n");
    return false;
}

/* A copy of t for the caller, null when t is empty and need not be there. */
static bool copy_out(const g_memsink *t, bool always, char **out, size_t *len) {
    if (t->sink.err != G_OK) return false;
    if (!t->len && !always) return true;
    char *p = malloc(t->len + 1);
    if (!p) return false;
    if (t->len) memcpy(p, t->data, t->len);
    p[t->len] = '\0';
    *out = p;
    if (len) *len = t->len;
    return true;
}

lowend_status api_go(api_goal goal, const char *gir, size_t len, const lowend_options *given, uint32_t xflags,
                     lowend_result *r) {
    if (!r) return LOWEND_BAD_ARGUMENT;
    *r = (lowend_result){0};
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink msg, drops, text;
    g_memsink_init(&msg, &a);
    g_memsink_init(&drops, &a);
    g_memsink_init(&text, &a);
    lowend_options o;
    lowend_status st = LOWEND_OK;
    if (!gir) {
        g_put(&msg.sink, "the G-IR text is null\n");
        st = LOWEND_BAD_ARGUMENT;
    } else if (!take_options(given, &o, &msg.sink)) {
        st = LOWEND_BAD_ARGUMENT;
    } else {
        g_mod m;
        st = api_load(&m, gir, len, true, o.file_name, &msg.sink);
        if (st == LOWEND_OK && goal != API_CHECK) {
            st = api_passes(&m, &o, o.file_name, &msg.sink);
            if (st == LOWEND_OK) g_pass_put_drops(&m, &drops.sink);
            if (st == LOWEND_OK && goal == API_OPTIMIZE) {
                g_err e = g_print_mod(&m, &text.sink);
                if (e != G_OK) st = fail(&msg.sink, o.file_name, "cannot print", nullptr, text.sink.err ? text.sink.err : e);
            } else if (st == LOWEND_OK) {
                st = api_compile(&m, &o, nullptr, xflags, o.file_name, &a, &msg.sink, &text.sink);
            }
        }
        g_mod_free(&m);
    }
    bool whole = st != LOWEND_OK || (copy_out(&text, goal != API_CHECK, &r->text, &r->len) && copy_out(&drops, false, &r->drops, nullptr));
    if (!whole) {
        lowend_result_free(r);
        st = LOWEND_NO_MEMORY;
    }
    if (!copy_out(&msg, false, &r->messages, nullptr) && st != LOWEND_BAD_ARGUMENT) {
        lowend_result_free(r);
        st = LOWEND_NO_MEMORY;
    }
    g_arena_free(&a);
    return st;
}

lowend_status lowend_check(const char *gir, size_t len, const lowend_options *options, lowend_result *result) {
    return api_go(API_CHECK, gir, len, options, 0, result);
}

lowend_status lowend_optimize(const char *gir, size_t len, const lowend_options *options, lowend_result *result) {
    return api_go(API_OPTIMIZE, gir, len, options, 0, result);
}

lowend_status lowend_assemble(const char *gir, size_t len, const lowend_options *options, lowend_result *result) {
    return api_go(API_ASSEMBLE, gir, len, options, 0, result);
}

void lowend_result_free(lowend_result *result) {
    if (!result) return;
    free(result->text);
    free(result->messages);
    free(result->drops);
    *result = (lowend_result){0};
}

#define STR(x) #x
#define DOTTED(a, b, c) STR(a) "." STR(b) "." STR(c)
const char *lowend_version(void) {
    return DOTTED(LOWEND_VERSION_MAJOR, LOWEND_VERSION_MINOR, LOWEND_VERSION_PATCH);
}
