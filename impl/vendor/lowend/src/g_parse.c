/* g_parse.c - reads `.gir` text (the form g_print.c writes) into a module.
 *
 * The text is cut into tokens, then walked three times. The first walk checks the syntax of
 * the whole text and builds nothing; only a text without syntax errors goes on. The second
 * reads the header and every trap, file, extern, data and function head, so a symbol, trap
 * code or file number may be used before the line that declares it; the third reads the
 * function bodies through the builder. So errors come in a fixed order: syntax in text order,
 * then declarations in text order, then bodies in text order. Inside a function a value is defined before it is used, and no name is defined
 * twice. Each line is read in two steps: its syntax (an LL(1) grammar: the first token of a
 * line or a part says what follows), then its meaning, following the operation's text form
 * in g_ops.inc.
 *
 * A line that is only a place (!0:12) gives it to the statements below, up to the next such line
 * or the end of the function, whatever regions open or close between; !- takes it away.
 *
 * Besides the canonical text the reader accepts a place at the end of a statement, for that
 * statement alone, any value names (%sum, $mem.1), any file
 * numbers that are used, spaces, blank lines and \r\n, `;` comments to the end of a line,
 * integers spelled in decimal or hex (g_text.h), and trap and file declarations anywhere
 * after the header. Everything else that is not canonical is refused, with the canonical
 * spelling when there is one ("write this name as @abs").
 *
 * Errors do not stop the reading: each is reported as "<line>:<col>: <reason>" (columns
 * count bytes). After a syntax error the reader skips the rest of the item (in a body, the
 * rest of the function); after an error of meaning it skips the line, or the rest of the
 * function when the line opens or closes a region. Lines that use a value whose line failed are skipped
 * without a report. At most G_PARSE_MAX_ERRORS are reported.
 */
#include "g_ir.h"
#include "g_text.h"

#include <stdarg.h>
#include <string.h>

#define G_PARSE_MAX_ERRORS 50u

/* ---- tokens ----------------------------------------------------------------------------- */

typedef enum {
    K_EOF, K_NL, K_NUM, K_STRING, K_BYTES, K_SYM, K_VALUE, K_STATE, K_TYPE, K_WORD,
    K_GIR, K_TRAP, K_DISJOINT, K_FILE, K_STRUCT, K_EXTERN, K_DATA, K_FUNC, K_ELSE, K_CASE, K_DEFAULT,
    K_ARROW, K_EQ, K_COMMA, K_COLON, K_LP, K_RP, K_LB, K_RB, K_BANG, K_NOPLACE, K_BAD,
} tkind;

#define B(k) (1u << (k))

typedef struct {
    uint8_t kind;
    uint32_t line, col;
    const char *s; /* the token's text in the source */
    uint32_t len;
} tok;

/* A name of the function being read. val is G_NONE while its line is being read and after
 * the line failed (then uses of it fail quietly). */
struct name { const char *s; uint32_t len; uint32_t val; };

/* A declared file number. */
struct file { uint32_t num; const char *name; uint32_t len; uint32_t tok; bool used; };

/* A function head read in pass 1: its "(" and its body's "{". */
struct fitem { g_sym sym; uint32_t lp, brace; };

typedef struct {
    g_mod *m;
    g_arena scratch;
    g_vec toks;   /* tok */
    uint32_t i;   /* current token */
    g_sink *diag;
    uint32_t nerr;
    bool syntax_only; /* the first walk: syntax of the whole text, no meaning */
    struct name *names;
    uint32_t names_cap;
    uint32_t depth;
    const g_syminfo *fn; /* the function being read */
    uint32_t held;       /* the place that the last place line gave, or G_NONE */
    struct file *held_file;
    g_vec funcs;  /* struct fitem */
    g_vec files;  /* struct file */
} parser;

static const tok *at(const parser *p, uint32_t i) {
    if (i >= p->toks.len) i = p->toks.len - 1; /* the last token is K_EOF */
    return g_vec_at(&p->toks, i);
}
static const tok *cur(const parser *p) { return at(p, p->i); }
static void adv(parser *p) { if (cur(p)->kind != K_EOF) p->i++; }
static bool in(const tok *t, uint32_t set) { return (B(t->kind) & set) != 0; }

/* ---- errors ----------------------------------------------------------------------------- */

/* Reports "<line>:<col>: <message>". The message's format knows %s (a C string), %t (a
 * token's text), %u (uint64_t) and %d (int64_t). An error at a token the lexer could not read
 * is counted but not reported again. */
static void err(parser *p, const tok *t, const char *fmt, ...) {
    p->nerr++;
    if (t->kind == K_BAD || p->diag == nullptr || p->nerr > G_PARSE_MAX_ERRORS) return;
    g_sink *d = p->diag;
    g_put_u64(d, t->line);
    g_put(d, ":");
    g_put_u64(d, t->col);
    g_put(d, ": ");
    va_list ap;
    va_start(ap, fmt);
    for (const char *f = fmt; *f; f++) {
        if (*f != '%' || f[1] == '\0') { g_putn(d, f, 1); continue; }
        f++;
        switch (*f) {
        case 's': g_put(d, va_arg(ap, const char *)); break;
        case 't': { const tok *x = va_arg(ap, const tok *); g_putn(d, x->s, x->len); break; }
        case 'u': g_put_u64(d, va_arg(ap, uint64_t)); break;
        case 'd': g_put_i64(d, va_arg(ap, int64_t)); break;
        case 'm': { const g_memsink *x = va_arg(ap, const g_memsink *); g_putn(d, x->data, x->len); break; }
        default: g_putn(d, f - 1, 2); break;
        }
    }
    va_end(ap);
    g_put(d, "\n");
    if (p->nerr == G_PARSE_MAX_ERRORS) g_put(d, "too many errors; stopping the report\n");
}

/* A syntax error: "expected <want>, found <the token>". */
static void syn(parser *p, const char *want) {
    const tok *t = cur(p);
    if (t->kind == K_NL) err(p, t, "expected %s, found the end of the line", want);
    else if (t->kind == K_EOF) err(p, t, "expected %s, found the end of the text", want);
    else err(p, t, "expected %s, found '%t'", want, t);
}

/* One token of kind k, named `name` in the message. */
static bool expect(parser *p, tkind k, const char *name) {
    if (cur(p)->kind == k) { adv(p); return true; }
    syn(p, name);
    return false;
}

/* ---- lexer ------------------------------------------------------------------------------ */

static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_alnum(char c) { return is_lower(c) || (c >= 'A' && c <= 'Z') || is_digit(c); }
static bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f'); }
static bool word_ch(char c) { return is_alnum(c) || c == '_' || c == '.'; }

typedef struct { const char *s; size_t n; } src;

static size_t run(src x, size_t k, bool (*ok)(char)) {
    size_t j = k;
    while (j < x.n && ok(x.s[j])) j++;
    return j - k;
}
static bool ends(src x, size_t k) { return k >= x.n || !word_ch(x.s[k]); }
static bool has(src x, size_t k, const char *w) {
    size_t n = strlen(w);
    return k + n <= x.n && memcmp(x.s + k, w, n) == 0;
}

/* "..." with \" \\ \xHH escapes and no control bytes; the length, or 0. */
static size_t m_string(src x, size_t i, bool nonempty) {
    if (i >= x.n || x.s[i] != '"') return 0;
    size_t k = i + 1;
    while (k < x.n) {
        unsigned char c = (unsigned char)x.s[k];
        if (c == '"') return nonempty && k == i + 1 ? 0 : k + 1 - i;
        if (c == '\\') {
            if (k + 1 < x.n && (x.s[k + 1] == '"' || x.s[k + 1] == '\\')) { k += 2; continue; }
            if (k + 3 < x.n && x.s[k + 1] == 'x' && is_hex(x.s[k + 2]) && is_hex(x.s[k + 3])) { k += 4; continue; }
            return 0;
        }
        if (c < 0x20 || c == 0x7F) return 0;
        k++;
    }
    return 0;
}

static size_t m_bytes(src x, size_t i) {
    if (!has(x, i, "x\"")) return 0;
    size_t k = i + 2;
    while (k + 1 < x.n && is_hex(x.s[k]) && is_hex(x.s[k + 1])) k += 2;
    return k < x.n && x.s[k] == '"' ? k + 1 - i : 0;
}

static bool sym_ch(char c) { return word_ch(c) || c == '$'; }

static size_t m_sym(src x, size_t i) {
    if (i >= x.n || x.s[i] != '@') return 0;
    size_t k = run(x, i + 1, sym_ch);
    if (k) return k + 1;
    size_t q = m_string(x, i + 1, true);
    return q ? q + 1 : 0;
}

static size_t m_name(src x, size_t i, char sigil) {
    if (i >= x.n || x.s[i] != sigil) return 0;
    size_t k = run(x, i + 1, word_ch);
    return k ? k + 1 : 0;
}

/* -?(hex float | 0xhex | digits | inf | nan(:0xhex)?), not followed by a word character. */
static size_t m_num(src x, size_t i) {
    size_t b = i < x.n && x.s[i] == '-' ? i + 1 : i;
    if (has(x, b, "0x")) {
        size_t h = run(x, b + 2, is_hex);
        if (h) {
            size_t e = b + 2 + h, f = e;
            if (f < x.n && x.s[f] == '.') {
                size_t h2 = run(x, f + 1, is_hex);
                if (h2) f = f + 1 + h2;
            }
            for (int pass = 0; pass < 2; pass++) { /* with the fraction, then without */
                size_t q = pass == 0 ? f : e;
                if (pass == 1 && f == e) break;
                if (q + 1 < x.n && x.s[q] == 'p' && (x.s[q + 1] == '+' || x.s[q + 1] == '-')) {
                    size_t d = run(x, q + 2, is_digit);
                    if (d && ends(x, q + 2 + d)) return q + 2 + d - i;
                }
            }
            if (ends(x, e)) return e - i;
        }
    }
    size_t d = run(x, b, is_digit);
    if (d && ends(x, b + d)) return b + d - i;
    if (has(x, b, "inf") && ends(x, b + 3)) return b + 3 - i;
    if (has(x, b, "nan")) {
        size_t e = b + 3;
        if (has(x, e, ":0x")) {
            size_t h = run(x, e + 3, is_hex);
            if (h && ends(x, e + 3 + h)) return e + 3 + h - i;
        }
        if (ends(x, e)) return e - i;
    }
    return 0;
}

static size_t m_type(src x, size_t i) {
    static const char *const names[] = {"i128", "i16", "i32", "i64", "i1", "i8", "f32", "f64", "ptr", "st",
                                        "v16xi8", "v8xi16", "v4xi32", "v2xi64", "v4xf32", "v2xf64"};
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        size_t n = strlen(names[k]);
        if (has(x, i, names[k]) && ends(x, i + n)) return n;
    }
    return 0;
}

static bool wordrest_ch(char c) { return is_lower(c) || is_digit(c) || c == '_' || c == '.'; }

static size_t m_word(src x, size_t i) {
    if (i >= x.n || !(is_lower(x.s[i]) || x.s[i] == '_')) return 0;
    return 1 + run(x, i + 1, wordrest_ch);
}

static tkind keyword(const char *s, size_t n) {
    static const struct { const char *w; tkind k; } kw[] = {
        {"gir", K_GIR}, {"trap", K_TRAP}, {"disjoint", K_DISJOINT}, {"file", K_FILE}, {"struct", K_STRUCT},
        {"extern", K_EXTERN}, {"data", K_DATA},
        {"func", K_FUNC}, {"else", K_ELSE}, {"case", K_CASE}, {"default", K_DEFAULT},
    };
    for (size_t k = 0; k < sizeof kw / sizeof kw[0]; k++)
        if (strlen(kw[k].w) == n && memcmp(kw[k].w, s, n) == 0) return kw[k].k;
    return K_WORD;
}

static bool cut_ch(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == '(' || c == ')'; }

static g_err lex(parser *p, const char *s, size_t n) {
    g_vec_init(&p->toks, sizeof(tok), alignof(tok));
    src x = {s, n};
    size_t i = 0;
    uint32_t line = 1, col = 1;
    g_err e;
    while (i < n) {
        char c = s[i];
        size_t len = 0;
        tkind k = K_BAD;
        if (c == ' ' || c == '\t' || c == ';') {
            size_t j = i;
            if (c == ';') { while (j < n && s[j] != '\n') j++; }
            else { while (j < n && (s[j] == ' ' || s[j] == '\t')) j++; }
            col += (uint32_t)(j - i);
            i = j;
            continue;
        }
        if (c == '\n') { k = K_NL; len = 1; }
        else if (c == '\r' && i + 1 < n && s[i + 1] == '\n') { k = K_NL; len = 2; }
        else if ((len = m_bytes(x, i))) k = K_BYTES;
        else if ((len = m_string(x, i, false))) k = K_STRING;
        else if ((len = m_sym(x, i))) k = K_SYM;
        else if ((len = m_name(x, i, '%'))) k = K_VALUE;
        else if ((len = m_name(x, i, '$'))) k = K_STATE;
        else if (has(x, i, "->")) { k = K_ARROW; len = 2; }
        else if (c == '=') { k = K_EQ; len = 1; }
        else if (c == ',') { k = K_COMMA; len = 1; }
        else if (c == ':') { k = K_COLON; len = 1; }
        else if (c == '(') { k = K_LP; len = 1; }
        else if (c == ')') { k = K_RP; len = 1; }
        else if (c == '{') { k = K_LB; len = 1; }
        else if (c == '}') { k = K_RB; len = 1; }
        else if (has(x, i, "!-")) { k = K_NOPLACE; len = 2; }
        else if (c == '!') { k = K_BANG; len = 1; }
        else if ((len = m_num(x, i))) k = K_NUM;
        else if ((len = m_type(x, i))) k = K_TYPE;
        else if ((len = m_word(x, i))) k = keyword(s + i, len);
        if (k == K_BAD) {
            size_t j = i;
            while (j < n && !cut_ch(s[j])) j++;
            len = j > i ? j - i : 1;
        }
        if (len > UINT32_MAX) return G_ERR_OVERFLOW;
        tok t = {.kind = (uint8_t)k, .line = line, .col = col, .s = s + i, .len = (uint32_t)len};
        if ((e = g_vec_push(&p->toks, &p->scratch, &t, nullptr)) != G_OK) return e;
        if (k == K_BAD) err(p, &(tok){.kind = K_EOF, .line = line, .col = col}, "cannot read '%t'", &t);
        if (k == K_NL) { line++; col = 1; }
        else col += (uint32_t)len;
        i += len;
    }
    tok t = {.kind = K_EOF, .line = line, .col = col, .s = s + n, .len = 0};
    return g_vec_push(&p->toks, &p->scratch, &t, nullptr);
}

/* ---- names of values -------------------------------------------------------------------- */

static uint32_t name_hash(const char *s, uint32_t len) {
    uint32_t h = 2166136261u;
    for (uint32_t k = 0; k < len; k++) h = (h ^ (unsigned char)s[k]) * 16777619u;
    return h;
}

static bool names_reset(parser *p, uint32_t expect_n) {
    uint32_t cap = 64;
    while (cap < 2 * (uint64_t)expect_n + 16 && cap < (1u << 30)) cap *= 2;
    void *mem;
    if (g_arena_alloc(&p->scratch, (size_t)cap * sizeof(struct name), alignof(struct name), &mem) != G_OK)
        return false;
    p->names = mem; /* zero-filled: s == nullptr marks a free entry */
    p->names_cap = cap;
    return true;
}

static struct name *name_slot(parser *p, const tok *t) {
    uint32_t mask = p->names_cap - 1, h = name_hash(t->s, t->len) & mask;
    for (uint32_t k = 0; k < p->names_cap; k++) {
        struct name *e = &p->names[(h + k) & mask];
        if (e->s == nullptr || (e->len == t->len && memcmp(e->s, t->s, t->len) == 0)) return e;
    }
    return nullptr;
}

/* The value a use names. false: not defined (reported), or defined by a failed line (quiet). */
static bool use(parser *p, const tok *t, g_val *out) {
    struct name *e = name_slot(p, t);
    if (e == nullptr || e->s == nullptr) {
        err(p, t, "%t is not defined before this use", t);
        return false;
    }
    if (e->val == G_NONE) { p->nerr++; return false; }
    out->i = e->val;
    return true;
}

/* ---- strings, symbols, numbers ---------------------------------------------------------- */

/* The bytes of a "..." text (s, len, quotes included), into the scratch arena. */
static bool unquote(parser *p, const char *s, uint32_t len, const char **out, uint32_t *n) {
    void *mem;
    if (g_arena_alloc(&p->scratch, len + 1u, 1, &mem) != G_OK) return false;
    char *o = mem;
    uint32_t k = 0;
    for (uint32_t j = 1; j + 1 < len;) {
        if (s[j] == '\\' && s[j + 1] == 'x') {
            int hi = s[j + 2] <= '9' ? s[j + 2] - '0' : s[j + 2] - 'a' + 10;
            int lo = s[j + 3] <= '9' ? s[j + 3] - '0' : s[j + 3] - 'a' + 10;
            o[k++] = (char)(hi * 16 + lo);
            j += 4;
        } else if (s[j] == '\\') {
            o[k++] = s[j + 1];
            j += 2;
        } else {
            o[k++] = s[j++];
        }
    }
    *out = o;
    *n = k;
    return true;
}

/* Is "..." (s, len) the canonical spelling of its bytes? On false, *canon is that spelling. */
static bool canonical(parser *p, const char *s, uint32_t len, const char *b, uint32_t n, g_memsink *canon) {
    g_memsink_init(canon, &p->scratch);
    g_text_put_str(&canon->sink, b, n);
    return canon->len == len && memcmp(canon->data, s, len) == 0;
}

/* A string token's bytes, refused when not canonical. */
static bool str_value(parser *p, const tok *t, const char **b, uint32_t *n) {
    if (!unquote(p, t->s, t->len, b, n)) { p->nerr++; return false; }
    g_memsink c;
    if (!canonical(p, t->s, t->len, *b, *n, &c)) {
        err(p, t, "write this string as %m", &c);
        return false;
    }
    return true;
}

/* A symbol token's name, refused when not spelled canonically. */
static bool sym_name(parser *p, const tok *t, const char **b, uint32_t *n) {
    if (t->len > 1 && t->s[1] == '"') {
        if (!unquote(p, t->s + 1, t->len - 1, b, n)) { p->nerr++; return false; }
        g_memsink c;
        bool plain = g_text_sym_plain(*b, *n);
        if (plain || !canonical(p, t->s + 1, t->len - 1, *b, *n, &c)) {
            g_memsink w;
            g_memsink_init(&w, &p->scratch);
            g_text_put_sym(&w.sink, *b, *n);
            err(p, t, "write this name as %m", &w);
            return false;
        }
        if (memchr(*b, 0, *n)) { err(p, t, "a name holds no zero byte"); return false; }
        return true;
    }
    *b = t->s + 1;
    *n = t->len - 1;
    return true;
}

static bool u32_of(parser *p, const tok *t, uint32_t *out) {
    uint64_t lo, hi;
    if (t->len == 0 || t->s[0] == '-' || !g_text_int_value(t->s, t->len, 32, &lo, &hi)) {
        err(p, t, "expected a number from 0 to 4294967295");
        return false;
    }
    *out = (uint32_t)lo;
    return true;
}

/* ---- attributes ------------------------------------------------------------------------- */

#define MAX_ATTRS 16u
#define MAX_SCHEMA 4u

typedef struct {
    uint32_t key[MAX_ATTRS], val[MAX_ATTRS]; /* token indices; val G_NONE for a bare key */
    uint32_t n;
} attrs;

/* attr* up to a token in `stop` (want: the message when another token comes). */
static bool syn_attrs(parser *p, attrs *a, uint32_t stop, const char *want) {
    a->n = 0;
    while (cur(p)->kind == K_WORD) {
        uint32_t key = p->i, val = G_NONE;
        adv(p);
        if (cur(p)->kind == K_EQ) {
            adv(p);
            if (!in(cur(p), B(K_NUM) | B(K_WORD))) { syn(p, "NUM or WORD"); return false; }
            val = p->i;
            adv(p);
        } else if (!in(cur(p), B(K_BANG) | B(K_NL) | B(K_WORD) | B(K_LB))) {
            syn(p, "! or = or NL or WORD or {");
            return false;
        }
        if (a->n < MAX_ATTRS) {
            a->key[a->n] = key;
            a->val[a->n] = val;
            a->n++;
        }
    }
    if (!in(cur(p), stop)) { syn(p, want); return false; }
    return true;
}

/* One item of an attribute schema ("key", "key:kind" or "key:kind!"). */
typedef struct { char key[16]; char kind[8]; bool flag, req; } schema_item;

static uint32_t schema_read(const char *schema, schema_item *items, char *order, size_t order_cap) {
    uint32_t n = 0;
    size_t olen = 0;
    const char *l = schema, *it;
    size_t len;
    order[0] = '\0';
    while (n < MAX_SCHEMA && g_form_next(&l, &it, &len)) {
        schema_item *s = &items[n++];
        size_t k = 0;
        while (k < len && it[k] != ':' && k + 1 < sizeof s->key) { s->key[k] = it[k]; k++; }
        s->key[k] = '\0';
        s->flag = k == len;
        s->req = !s->flag && it[len - 1] == '!';
        size_t kn = s->flag ? 0 : len - k - 1 - (s->req ? 1 : 0);
        if (kn >= sizeof s->kind) kn = sizeof s->kind - 1;
        if (!s->flag) memcpy(s->kind, it + k + 1, kn);
        s->kind[kn] = '\0';
        size_t kl = strlen(s->key);
        if (olen + kl + 2 < order_cap) {
            if (olen) order[olen++] = ' ';
            memcpy(order + olen, s->key, kl);
            olen += kl;
            order[olen] = '\0';
        }
    }
    return n;
}

static bool tok_is(const tok *t, const char *s) { return strlen(s) == t->len && memcmp(t->s, s, t->len) == 0; }

/* A trap of the module by its code. */
static bool trap_by_code(const parser *p, uint64_t code, uint32_t *out) {
    for (uint32_t i = 0; i < p->m->traps.len; i++) {
        if (g_mod_trapinfo(p->m, (g_trap){i})->code == code) { *out = i; return true; }
    }
    return false;
}

static bool attr_value(parser *p, const char *kind, const tok *t, uint64_t *out) {
    if (t->kind != K_NUM) { err(p, t, "expected a number"); return false; }
    if (strcmp(kind, "lit0") == 0) { *out = 0; return true; } /* read once the operand is known */
    uint64_t lo, hi;
    if (strcmp(kind, "i32") == 0) {
        if (!g_text_int_value(t->s, t->len, 32, &lo, &hi)) { err(p, t, "out of range"); return false; }
        int64_t v = (lo >> 31) ? (int64_t)lo - (INT64_C(1) << 32) : (int64_t)lo;
        if (t->s[0] != '-' && v < 0) { err(p, t, "out of range"); return false; }
        *out = (uint64_t)v;
        return true;
    }
    if (t->s[0] == '-') { err(p, t, "must not be negative"); return false; }
    unsigned bits = strcmp(kind, "u64") == 0 ? 64 : strcmp(kind, "u8") == 0 ? 8 : 32;
    if (!g_text_int_value(t->s, t->len, bits, &lo, &hi)) { err(p, t, "out of range"); return false; }
    if (strcmp(kind, "ptrbits") == 0 && lo != 32 && lo != 64) { err(p, t, "ptrbits is 32 or 64"); return false; }
    if (strcmp(kind, "trap") == 0) {
        uint32_t ti;
        if (!trap_by_code(p, lo, &ti)) { err(p, t, "no trap has code %u", lo); return false; }
        lo = ti; /* the trap's index in the module */
    }
    *out = lo;
    return true;
}

typedef struct {
    uint64_t v[MAX_SCHEMA];
    bool set[MAX_SCHEMA];
    uint32_t val[MAX_SCHEMA]; /* the value's token */
} attrvals;

/* The attributes against the schema: known keys, in its order, required ones present.
 * `first` is where a missing attribute is reported when nothing else is there. */
static bool check_attrs(parser *p, const char *schema, const attrs *a, const tok *first, attrvals *out) {
    schema_item items[MAX_SCHEMA];
    char order[96];
    uint32_t ns = schema_read(schema, items, order, sizeof order);
    memset(out, 0, sizeof *out);
    uint32_t i = 0;
    for (uint32_t k = 0; k < ns; k++) {
        const schema_item *s = &items[k];
        if (i < a->n && tok_is(at(p, a->key[i]), s->key)) {
            const tok *kt = at(p, a->key[i]);
            uint32_t vt = a->val[i++];
            if (s->flag) {
                if (vt != G_NONE) { err(p, at(p, vt), "'%s' takes no value", s->key); return false; }
                out->set[k] = true;
                out->v[k] = 1;
                continue;
            }
            if (vt == G_NONE) { err(p, kt, "'%s' needs a value", s->key); return false; }
            if (!attr_value(p, s->kind, at(p, vt), &out->v[k])) return false;
            out->set[k] = true;
            out->val[k] = vt;
        } else if (s->req) {
            bool later = false;
            for (uint32_t j = i; j < a->n; j++) later = later || tok_is(at(p, a->key[j]), s->key);
            if (later) {
                err(p, at(p, a->key[i]), "attribute '%t' is out of order (order: %s)", at(p, a->key[i]), order);
            } else {
                err(p, i < a->n ? at(p, a->key[i]) : first, "missing '%s=' (order: %s)", s->key, order);
            }
            return false;
        }
    }
    if (i < a->n) {
        const tok *t = at(p, a->key[i]);
        bool known = false;
        for (uint32_t k = 0; k < ns; k++) known = known || tok_is(t, items[k].key);
        if (known) err(p, t, "attribute '%t' is out of order or repeated (order: %s)", t, order);
        else err(p, t, "unknown attribute '%t'", t);
        return false;
    }
    return true;
}

/* ---- pass 1: the header and the declarations ------------------------------------------- */

/* Skips to the end of the item: the next line end outside braces. */
static void skip_item(parser *p) {
    uint32_t depth = 0;
    while (cur(p)->kind != K_EOF) {
        tkind k = (tkind)cur(p)->kind;
        if (k == K_LB) depth++;
        if (k == K_RB && depth > 0) depth--;
        adv(p);
        if (k == K_NL && depth == 0) return;
    }
}

/* "(" types? ")": the first type token in *first, their count in *n. */
static bool syn_tylist(parser *p, uint32_t *first, uint32_t *n) {
    if (!expect(p, K_LP, "(")) return false;
    *first = p->i;
    *n = 0;
    if (cur(p)->kind == K_TYPE) {
        for (;;) {
            adv(p);
            (*n)++;
            if (cur(p)->kind == K_COMMA) {
                adv(p);
                if (cur(p)->kind != K_TYPE) { syn(p, "TYPE"); return false; }
                continue;
            }
            if (cur(p)->kind == K_RP) break;
            syn(p, ") or ,");
            return false;
        }
    } else if (cur(p)->kind != K_RP) {
        syn(p, ") or TYPE");
        return false;
    }
    adv(p);
    return true;
}

/* Optional ABI modifier: WORD SYM?. */
static void syn_mod(parser *p, uint32_t *mw, uint32_t *ms) {
    *mw = *ms = G_NONE;
    if (cur(p)->kind == K_WORD) {
        *mw = p->i;
        adv(p);
        if (cur(p)->kind == K_SYM) {
            *ms = p->i;
            adv(p);
        }
    }
}

/* An extern's type list: types, each with an optional modifier (WORD SYM?). */
static bool syn_extlist(parser *p, uint32_t *first, uint32_t *n) {
    if (!expect(p, K_LP, "(")) return false;
    *first = p->i;
    *n = 0;
    if (cur(p)->kind == K_TYPE) {
        for (;;) {
            uint32_t mw, ms;
            adv(p);
            (*n)++;
            syn_mod(p, &mw, &ms);
            if (cur(p)->kind == K_COMMA) {
                adv(p);
                if (cur(p)->kind != K_TYPE) { syn(p, "TYPE"); return false; }
                continue;
            }
            if (cur(p)->kind == K_RP) break;
            syn(p, ms != G_NONE ? ") or ," : mw != G_NONE ? ") or , or SYM" : ") or , or WORD");
            return false;
        }
    } else if (cur(p)->kind != K_RP) {
        syn(p, ") or TYPE");
        return false;
    }
    adv(p);
    return true;
}

static g_ty ty_of(const tok *t) {
    g_ty ty = G_TY_NONE;
    if (g_ty_by_name(t->s, t->len, &ty) != G_OK) return G_TY_NONE;
    return ty;
}

/* The n types of a type list starting at token `first` (every other token is a comma). */
static bool types_of(parser *p, uint32_t first, uint32_t n, g_ty **out) {
    void *mem;
    if (g_arena_alloc(&p->scratch, (size_t)n * sizeof(g_ty) + 1, alignof(g_ty), &mem) != G_OK) return false;
    g_ty *t = mem;
    for (uint32_t k = 0; k < n; k++) t[k] = ty_of(at(p, first + 2 * k));
    *out = t;
    return true;
}

typedef enum { MOD_EXT_PARAM, MOD_EXT_RES, MOD_FUNC_PARAM } mod_place;

static bool parse_mod(parser *p, uint32_t mw, uint32_t ms, mod_place place, g_pabi *out) {
    *out = (g_pabi){.ext = G_EXT_NONE, .kind = G_PABI_NONE, .st = G_NONE};
    if (mw == G_NONE) return true;
    const tok *w = at(p, mw);
    bool is_ext = (w->len == 4 && memcmp(w->s, "sext", 4) == 0) || (w->len == 4 && memcmp(w->s, "zext", 4) == 0);
    bool is_st = (w->len == 5 && memcmp(w->s, "byval", 5) == 0) || (w->len == 4 && memcmp(w->s, "sret", 4) == 0);
    if (is_ext) {
        if (place == MOD_FUNC_PARAM) {
            err(p, w, "a function parameter takes byval or sret, not %t", w);
            return false;
        }
        if (ms != G_NONE) {
            err(p, at(p, ms), "'%t' takes no struct name", w);
            return false;
        }
        out->ext = w->s[0] == 's' ? G_EXT_SIGN : G_EXT_ZERO;
        return true;
    }
    if (is_st) {
        if (place == MOD_EXT_RES) {
            err(p, w, "a result takes sext or zext, not %t", w);
            return false;
        }
        if (ms == G_NONE) {
            err(p, w, "'%t' needs a struct (@name)", w);
            return false;
        }
        const char *name;
        uint32_t len;
        if (!sym_name(p, at(p, ms), &name, &len)) return false;
        g_struct s;
        if (g_mod_find_struct(p->m, name, len, &s) != G_OK) {
            err(p, at(p, ms), "no struct %t", at(p, ms));
            return false;
        }
        out->kind = w->s[0] == 'b' ? G_PABI_BYVAL : G_PABI_SRET;
        out->st = s.i;
        return true;
    }
    if (place == MOD_EXT_PARAM) err(p, w, "a parameter modifier is sext, zext, byval or sret");
    else if (place == MOD_EXT_RES) err(p, w, "an extension is sext or zext");
    else err(p, w, "a function parameter takes byval or sret, not %t", w);
    return false;
}

/* The types and modifiers of a list syn_extlist read. */
static bool exttypes_of(parser *p, uint32_t first, uint32_t n, mod_place place, g_ty **out, uint8_t *ext, g_pabi *pabi) {
    void *mem;
    if (g_arena_alloc(&p->scratch, (size_t)n * sizeof(g_ty) + 1, alignof(g_ty), &mem) != G_OK) return false;
    g_ty *t = mem;
    uint32_t i = first;
    for (uint32_t k = 0; k < n; k++) {
        t[k] = ty_of(at(p, i++));
        ext[k] = G_EXT_NONE;
        if (pabi) pabi[k] = (g_pabi){.ext = G_EXT_NONE, .kind = G_PABI_NONE, .st = G_NONE};
        uint32_t mw = G_NONE, ms = G_NONE;
        if (at(p, i)->kind == K_WORD) {
            mw = i++;
            if (at(p, i)->kind == K_SYM) ms = i++;
        }
        if (mw != G_NONE) {
            g_pabi pa;
            if (!parse_mod(p, mw, ms, place, &pa)) return false;
            ext[k] = pa.ext;
            if (pabi) pabi[k] = (g_pabi){.ext = G_EXT_NONE, .kind = pa.kind, .st = pa.st};
        }
        i++; /* the comma or the closing parenthesis */
    }
    *out = t;
    return true;
}

static bool declared_twice(parser *p, const tok *t, const char *name, uint32_t len) {
    g_sym s;
    g_struct st;
    if (g_mod_find_sym(p->m, name, len, &s) != G_OK && g_mod_find_struct(p->m, name, len, &st) != G_OK) return false;
    err(p, t, "%t declared twice", t);
    return true;
}

static void trapdecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t num = p->i;
    if (!expect(p, K_NUM, "NUM")) { skip_item(p); return; }
    uint32_t str = p->i;
    attrs a;
    if (!expect(p, K_STRING, "STRING") || !syn_attrs(p, &a, B(K_NL), "NL or WORD") || !expect(p, K_NL, "NL")) {
        skip_item(p);
        return;
    }
    if (p->syntax_only) return;
    uint32_t code, ti;
    const char *msg;
    uint32_t mlen;
    attrvals v;
    if (!u32_of(p, at(p, num), &code)) return;
    if (trap_by_code(p, code, &ti)) { err(p, at(p, num), "trap code %u declared twice", (uint64_t)code); return; }
    if (!str_value(p, at(p, str), &msg, &mlen)) return;
    if (!check_attrs(p, "exit:i32!", &a, kw, &v)) return;
    g_trap t;
    if (g_mod_trap(p->m, code, msg, mlen, (int32_t)(int64_t)v.v[0], &t) != G_OK) err(p, kw, "the module cannot hold this trap");
}

static void disjointdecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t first = p->i;
    attrs a;
    if (!expect(p, K_NUM, "NUM") || !expect(p, K_NUM, "NUM") || !syn_attrs(p, &a, B(K_NL), "NL or WORD") ||
        !expect(p, K_NL, "NL")) {
        skip_item(p);
        return;
    }
    if (p->syntax_only) return;
    uint32_t c[2];
    attrvals v;
    for (uint32_t k = 0; k < 2; k++) {
        if (!u32_of(p, at(p, first + k), &c[k])) return;
        if (c[k] == 0 || c[k] > 255) { err(p, at(p, first + k), "a class is a number from 1 to 255"); return; }
    }
    if (c[0] >= c[1]) { err(p, at(p, first), "write two different classes, the smaller one first"); return; }
    if (!check_attrs(p, "cert:u32!", &a, kw, &v)) return;
    for (uint32_t i = 0; i < p->m->disjoints.len; i++) {
        const g_disjoint *d = g_vec_at(&p->m->disjoints, i);
        if (d->a == c[0] && d->b == c[1]) { err(p, at(p, first), "this pair is stated twice"); return; }
    }
    if (g_mod_disjoint(p->m, c[0], c[1], (uint32_t)v.v[0]) != G_OK) p->nerr++;
}

static void filedecl(parser *p) {
    adv(p);
    uint32_t num = p->i;
    if (!expect(p, K_NUM, "NUM")) { skip_item(p); return; }
    uint32_t str = p->i;
    if (!expect(p, K_STRING, "STRING") || !expect(p, K_NL, "NL")) { skip_item(p); return; }
    if (p->syntax_only) return;
    uint32_t k;
    if (!u32_of(p, at(p, num), &k)) return;
    for (uint32_t i = 0; i < p->files.len; i++) {
        if (((const struct file *)g_vec_at(&p->files, i))->num == k) {
            err(p, at(p, num), "file %u declared twice", (uint64_t)k);
            return;
        }
    }
    const char *name;
    uint32_t len;
    if (!str_value(p, at(p, str), &name, &len)) return;
    if (len == 0 || memchr(name, 0, len)) {
        err(p, at(p, str), "a file name is not empty and holds no zero byte");
        return;
    }
    struct file f = {.num = k, .name = name, .len = len, .tok = num};
    if (g_vec_push(&p->files, &p->scratch, &f, nullptr) != G_OK) p->nerr++;
}

static void structdecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t sym = p->i, first = 0, nf = 0;
    attrs a;
    if (!expect(p, K_SYM, "SYM") || !expect(p, K_LB, "{")) { skip_item(p); return; }
    first = p->i;
    if (cur(p)->kind == K_NUM) {
        for (;;) {
            if (!expect(p, K_NUM, "NUM") || !expect(p, K_COLON, ":") || !expect(p, K_TYPE, "TYPE")) {
                skip_item(p);
                return;
            }
            bool rep = false;
            if (cur(p)->kind == K_LP) {
                rep = true;
                adv(p);
                if (!expect(p, K_NUM, "NUM") || !expect(p, K_RP, ")")) { skip_item(p); return; }
            }
            nf++;
            if (cur(p)->kind == K_COMMA) {
                adv(p);
                if (cur(p)->kind != K_NUM) { syn(p, "NUM"); skip_item(p); return; }
                continue;
            }
            if (cur(p)->kind == K_RB) break;
            syn(p, rep ? ", or }" : "( or , or }");
            skip_item(p);
            return;
        }
    } else if (cur(p)->kind != K_RB) {
        syn(p, "NUM or }");
        skip_item(p);
        return;
    }
    adv(p); /* } */
    if (!syn_attrs(p, &a, B(K_NL), "NL or WORD") || !expect(p, K_NL, "NL")) { skip_item(p); return; }
    if (p->syntax_only) return;
    attrvals v;
    if (!check_attrs(p, "size:u64!,align:u32!", &a, kw, &v)) return;
    const char *name;
    uint32_t len;
    if (!sym_name(p, at(p, sym), &name, &len) || declared_twice(p, at(p, sym), name, len)) return;
    void *mem;
    if (g_arena_alloc(&p->scratch, (size_t)nf * sizeof(g_sfield) + 8, alignof(g_sfield), &mem) != G_OK) {
        p->nerr++;
        return;
    }
    g_sfield *fl = mem;
    uint32_t i = first;
    for (uint32_t k = 0; k < nf; k++) {
        uint64_t off, hi;
        const tok *ot = at(p, i++);
        if (ot->s[0] == '-' || !g_text_int_value(ot->s, ot->len, 64, &off, &hi)) {
            err(p, ot, "%t does not fit u64", ot);
            return;
        }
        i++; /* : */
        g_ty ty = ty_of(at(p, i++));
        uint32_t cnt = 1;
        if (at(p, i)->kind == K_LP) {
            i++;
            if (!u32_of(p, at(p, i++), &cnt)) return;
            i++; /* ) */
        }
        fl[k] = (g_sfield){.off = off, .ty = (uint8_t)ty, .count = cnt};
        i++; /* , or } */
    }
    g_struct st;
    if (g_mod_struct(p->m, name, len, v.v[0], (uint32_t)v.v[1], fl, nf, &st) != G_OK)
        err(p, kw, "the module cannot hold this struct");
}

static void externdecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t sym = p->i, pf, pn, rf, rn;
    attrs a;
    if (!expect(p, K_SYM, "SYM") || !syn_extlist(p, &pf, &pn) || !expect(p, K_ARROW, "->") ||
        !syn_extlist(p, &rf, &rn) || !syn_attrs(p, &a, B(K_NL), "NL or WORD") || !expect(p, K_NL, "NL")) {
        skip_item(p);
        return;
    }
    if (p->syntax_only) return;
    uint8_t *ext;
    g_pabi *pabi;
    void *em, *pm;
    g_ty *pt, *rt;
    if (g_arena_alloc(&p->scratch, (size_t)pn + rn + 1, 1, &em) != G_OK ||
        g_arena_alloc(&p->scratch, (size_t)pn * sizeof(g_pabi) + 8, alignof(g_pabi), &pm) != G_OK) {
        p->nerr++;
        return;
    }
    ext = em;
    pabi = pm;
    if (!exttypes_of(p, pf, pn, MOD_EXT_PARAM, &pt, ext, pabi) ||
        !exttypes_of(p, rf, rn, MOD_EXT_RES, &rt, ext + pn, nullptr))
        return;
    attrvals v;
    if (!check_attrs(p, "conv:u8", &a, kw, &v)) return;
    if (v.set[0] && v.v[0] == 0) { err(p, kw, "conv=0 is the default; leave it out"); return; }
    const char *name;
    uint32_t len;
    if (!sym_name(p, at(p, sym), &name, &len) || declared_twice(p, at(p, sym), name, len)) return;
    g_ftype ft;
    g_sym s;
    if (g_mod_ftype(p->m, pt, pn, rt, rn, &ft) != G_OK ||
        g_mod_extern(p->m, name, len, ft, (unsigned)v.v[0], ext, &s) != G_OK ||
        g_mod_sym_pabi(p->m, s, pn ? pabi : nullptr) != G_OK)
        err(p, kw, "the module cannot hold this extern");
}

static void datadecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t sym = p->i, bytes;
    attrs a;
    if (!expect(p, K_SYM, "SYM")) { skip_item(p); return; }
    bytes = p->i;
    if (!expect(p, K_BYTES, "BYTES") || !syn_attrs(p, &a, B(K_NL), "NL or WORD") || !expect(p, K_NL, "NL")) {
        skip_item(p);
        return;
    }
    if (p->syntax_only) return;
    attrvals v;
    if (!check_attrs(p, "align:u32!", &a, kw, &v)) return;
    if (v.v[0] == 0 || (v.v[0] & (v.v[0] - 1)) != 0) {
        err(p, at(p, v.val[0]), "the alignment of data is a power of two");
        return;
    }
    const char *name;
    uint32_t len;
    if (!sym_name(p, at(p, sym), &name, &len) || declared_twice(p, at(p, sym), name, len)) return;
    const tok *bt = at(p, bytes);
    uint32_t nb = (bt->len - 3) / 2;
    void *mem;
    if (g_arena_alloc(&p->scratch, nb + 1u, 1, &mem) != G_OK) { p->nerr++; return; }
    unsigned char *d = mem;
    for (uint32_t k = 0; k < nb; k++) {
        char h = bt->s[2 + 2 * k], l = bt->s[3 + 2 * k];
        d[k] = (unsigned char)(((h <= '9' ? h - '0' : h - 'a' + 10) << 4) | (l <= '9' ? l - '0' : l - 'a' + 10));
    }
    g_sym s;
    if (g_mod_data(p->m, name, len, (uint32_t)v.v[0], d, nb, &s) != G_OK) err(p, kw, "the module cannot hold this data");
}

static bool syn_body(parser *p);

/* binder: %name ":" TYPE | $name. */
static bool syn_binder(parser *p) {
    if (cur(p)->kind == K_STATE) { adv(p); return true; }
    if (cur(p)->kind != K_VALUE) { syn(p, "STATE or VALUE"); return false; }
    adv(p);
    return expect(p, K_COLON, ":") && expect(p, K_TYPE, "TYPE");
}

/* The tokens of a function: head, body skipped to its closing brace. */
static void funcdecl(parser *p) {
    const tok *kw = cur(p);
    adv(p);
    uint32_t sym = p->i, lp, rf, rn, np = 0;
    attrs a;
    if (!expect(p, K_SYM, "SYM")) { skip_item(p); return; }
    lp = p->i;
    if (!expect(p, K_LP, "(")) { skip_item(p); return; }
    if (in(cur(p), B(K_VALUE) | B(K_STATE))) {
        for (;;) {
            bool is_val = cur(p)->kind == K_VALUE;
            uint32_t mw = G_NONE, ms = G_NONE;
            if (!syn_binder(p)) { skip_item(p); return; }
            if (is_val) syn_mod(p, &mw, &ms);
            np++;
            if (cur(p)->kind == K_COMMA) { adv(p); continue; }
            if (cur(p)->kind == K_RP) break;
            syn(p, ms != G_NONE ? ") or ," : mw != G_NONE ? ") or , or SYM" : is_val ? ") or , or WORD" : ") or ,");
            skip_item(p);
            return;
        }
    } else if (cur(p)->kind != K_RP) {
        syn(p, ") or STATE or VALUE");
        skip_item(p);
        return;
    }
    if (!expect(p, K_RP, ")") || !expect(p, K_ARROW, "->") || !syn_tylist(p, &rf, &rn) ||
        !syn_attrs(p, &a, B(K_LB), "WORD or {")) {
        skip_item(p);
        return;
    }
    uint32_t brace = p->i;
    adv(p);
    if (!expect(p, K_NL, "NL")) { skip_item(p); return; }
    if (p->syntax_only) { /* a broken body is left at its closing brace */
        if (syn_body(p)) {
            adv(p);
            if (!expect(p, K_NL, "NL")) skip_item(p);
            return;
        }
        p->i = brace + 1;
    }
    /* the body is read in pass 2: find its closing brace */
    uint32_t depth = 1;
    while (cur(p)->kind != K_EOF) {
        if (cur(p)->kind == K_LB) depth++;
        if (cur(p)->kind == K_RB && --depth == 0) break;
        adv(p);
    }
    bool closed = cur(p)->kind == K_RB;
    if (closed) {
        adv(p);
        if (!expect(p, K_NL, "NL")) skip_item(p);
    }
    if (p->syntax_only) return;

    void *mem, *pm;
    if (g_arena_alloc(&p->scratch, (size_t)np * sizeof(g_ty) + 1, alignof(g_ty), &mem) != G_OK ||
        g_arena_alloc(&p->scratch, (size_t)np * sizeof(g_pabi) + 8, alignof(g_pabi), &pm) != G_OK) {
        p->nerr++;
        return;
    }
    g_ty *pt = mem;
    g_pabi *pabi = pm;
    uint32_t k = 0;
    for (uint32_t j = lp + 1; k < np;) {
        const tok *t = at(p, j);
        pabi[k] = (g_pabi){.ext = G_EXT_NONE, .kind = G_PABI_NONE, .st = G_NONE};
        if (t->kind == K_STATE) {
            pt[k++] = G_TY_ST;
            j++;
        } else if (t->kind == K_VALUE) {
            pt[k] = ty_of(at(p, j + 2));
            j += 3;
            uint32_t mw = G_NONE, ms = G_NONE;
            if (at(p, j)->kind == K_WORD) {
                mw = j++;
                if (at(p, j)->kind == K_SYM) ms = j++;
            }
            if (mw != G_NONE && !parse_mod(p, mw, ms, MOD_FUNC_PARAM, &pabi[k])) return;
            k++;
        } else {
            j++;
            continue;
        }
        if (at(p, j)->kind == K_COMMA) j++;
    }
    attrvals v;
    if (!check_attrs(p, "export,cabi", &a, kw, &v)) return;
    const char *name;
    uint32_t len;
    if (!sym_name(p, at(p, sym), &name, &len) || declared_twice(p, at(p, sym), name, len)) return;
    g_ty *rt;
    g_ftype ft;
    struct fitem f = {.lp = lp, .brace = brace};
    g_region body;
    if (!types_of(p, rf, rn, &rt) || g_mod_ftype(p->m, pt, np, rt, rn, &ft) != G_OK ||
        g_mod_func(p->m, name, len, ft, &f.sym, &body) != G_OK ||
        g_mod_sym_pabi(p->m, f.sym, np ? pabi : nullptr) != G_OK) {
        err(p, kw, "the module cannot hold this function");
        return;
    }
    g_mod_sym(p->m, f.sym)->exported = v.set[0];
    g_mod_sym(p->m, f.sym)->cabi = v.set[1];
    if (g_vec_push(&p->funcs, &p->scratch, &f, nullptr) != G_OK) p->nerr++;
}

static void pass_declare(parser *p) {
    while (cur(p)->kind == K_NL) adv(p);
    if (cur(p)->kind != K_GIR) {
        syn(p, "NL or gir");
        skip_item(p);
    } else {
        const tok *g = cur(p);
        adv(p);
        uint32_t ver = p->i;
        attrs a;
        if (!expect(p, K_NUM, "NUM") || !syn_attrs(p, &a, B(K_NL), "NL or WORD") || !expect(p, K_NL, "NL")) {
            skip_item(p);
        } else if (p->syntax_only) {
        } else if (!tok_is(at(p, ver), "1")) {
            err(p, at(p, ver), "unsupported version %t", at(p, ver));
        } else {
            attrvals v;
            if (check_attrs(p, "ptrbits:ptrbits!", &a, g, &v)) p->m->ptr_bits = (unsigned)v.v[0];
        }
    }
    for (;;) {
        if (p->nerr >= G_PARSE_MAX_ERRORS) return;
        switch ((tkind)cur(p)->kind) {
        case K_EOF: return;
        case K_NL: adv(p); break;
        case K_TRAP: trapdecl(p); break;
        case K_DISJOINT: disjointdecl(p); break;
        case K_FILE: filedecl(p); break;
        case K_STRUCT: structdecl(p); break;
        case K_EXTERN: externdecl(p); break;
        case K_DATA: datadecl(p); break;
        case K_FUNC: funcdecl(p); break;
        default:
            syn(p, "EOF or NL or data or disjoint or extern or file or func or struct or trap");
            skip_item(p);
            break;
        }
    }
}

/* ---- pass 2: a line's syntax ------------------------------------------------------------ */

typedef struct { uint32_t name, type; } binder; /* token indices; type G_NONE for $name */

typedef struct {
    uint32_t tok;      /* its first token */
    uint8_t kind;      /* K_VALUE, K_STATE, K_SYM, K_NUM or K_LP */
    bool call;         /* a value or symbol with (arguments) */
    uint32_t first, n; /* call: n uses from line.uses[first]; K_LP: n inits from line.inits[first] */
} operand;

typedef struct { uint32_t tok, mod_word, mod_sym; } callarg;
typedef struct { binder b; uint32_t use; } init;

/* A place in the text, as tokens: file G_NONE without one, fn G_NONE without a name. */
typedef struct { uint32_t file, line, fn; } place;

typedef struct {
    uint32_t start;    /* the line's first token */
    g_vec res;         /* binder */
    uint32_t word;
    g_vec ops;         /* operand */
    g_vec uses;        /* uint32_t token indices */
    g_vec inits;       /* init */
    attrs at;
    place place;
    uint32_t lb;       /* the "{" opening a body, G_NONE without */
} line;

#define FIRST_OPERAND (B(K_LP) | B(K_NUM) | B(K_STATE) | B(K_SYM) | B(K_VALUE))
#define AFTER_OPERANDS (B(K_BANG) | B(K_NL) | B(K_WORD) | B(K_LB))

static bool push(parser *p, g_vec *v, const void *x) {
    if (g_vec_push(v, &p->scratch, x, nullptr) == G_OK) return true;
    p->nerr++;
    return false;
}

static bool syn_binder_into(parser *p, g_vec *v) {
    binder b = {.name = p->i, .type = G_NONE};
    if (cur(p)->kind == K_VALUE) b.type = p->i + 2;
    return syn_binder(p) && push(p, v, &b);
}

/* callarg ("," callarg)* ")" after "(", or just ")". */
static bool syn_uses(parser *p, line *L, operand *o) {
    o->first = L->uses.len;
    if (in(cur(p), B(K_STATE) | B(K_VALUE))) {
        for (;;) {
            bool is_val = cur(p)->kind == K_VALUE;
            callarg ca = {.tok = p->i, .mod_word = G_NONE, .mod_sym = G_NONE};
            adv(p);
            if (is_val) syn_mod(p, &ca.mod_word, &ca.mod_sym);
            if (!push(p, &L->uses, &ca)) return false;
            o->n++;
            if (cur(p)->kind == K_COMMA) {
                adv(p);
                if (!in(cur(p), B(K_STATE) | B(K_VALUE))) { syn(p, "STATE or VALUE"); return false; }
                continue;
            }
            if (cur(p)->kind == K_RP) break;
            syn(p, ca.mod_sym != G_NONE ? ") or ," : ca.mod_word != G_NONE ? ") or , or SYM" : is_val ? ") or , or WORD" : ") or ,");
            return false;
        }
    } else if (cur(p)->kind != K_RP) {
        syn(p, ") or STATE or VALUE");
        return false;
    }
    adv(p);
    return true;
}

static bool syn_operand(parser *p, line *L) {
    operand o = {.tok = p->i, .kind = cur(p)->kind};
    switch ((tkind)o.kind) {
    case K_VALUE:
    case K_SYM:
        adv(p);
        if (cur(p)->kind == K_LP) {
            adv(p);
            o.call = true;
            if (!syn_uses(p, L, &o)) return false;
        } else if (!in(cur(p), B(K_BANG) | B(K_COMMA) | B(K_NL) | B(K_WORD) | B(K_LB))) {
            syn(p, "! or ( or , or NL or WORD or {");
            return false;
        }
        break;
    case K_STATE:
    case K_NUM:
        adv(p);
        break;
    case K_LP:
        adv(p);
        o.first = L->inits.len;
        if (in(cur(p), B(K_STATE) | B(K_VALUE))) {
            for (;;) {
                init x = {.b = {.name = p->i, .type = cur(p)->kind == K_VALUE ? p->i + 2 : G_NONE}};
                if (!syn_binder(p) || !expect(p, K_EQ, "=")) return false;
                if (!in(cur(p), B(K_STATE) | B(K_VALUE))) { syn(p, "STATE or VALUE"); return false; }
                x.use = p->i;
                adv(p);
                if (!push(p, &L->inits, &x)) return false;
                o.n++;
                if (cur(p)->kind == K_COMMA) {
                    adv(p);
                    if (!in(cur(p), B(K_STATE) | B(K_VALUE))) { syn(p, "STATE or VALUE"); return false; }
                    continue;
                }
                if (cur(p)->kind == K_RP) break;
                syn(p, ") or ,");
                return false;
            }
        } else if (cur(p)->kind != K_RP) {
            syn(p, ") or STATE or VALUE");
            return false;
        }
        adv(p);
        break;
    default:
        syn(p, "( or NUM or STATE or SYM or VALUE");
        return false;
    }
    return push(p, &L->ops, &o);
}

/* !file:line and perhaps a function's name. */
static bool syn_place(parser *p, place *at) {
    adv(p);
    at->file = p->i;
    at->fn = G_NONE;
    if (!expect(p, K_NUM, "NUM") || !expect(p, K_COLON, ":")) return false;
    at->line = p->i;
    if (!expect(p, K_NUM, "NUM")) return false;
    if (cur(p)->kind == K_SYM) {
        at->fn = p->i;
        adv(p);
    }
    return true;
}

/* A line that is only a place, or only !- (file G_NONE). */
static bool syn_place_line(parser *p, place *at) {
    at->file = at->fn = G_NONE;
    if (cur(p)->kind == K_NOPLACE) {
        adv(p);
        return expect(p, K_NL, "NL");
    }
    return syn_place(p, at) && expect(p, K_NL, at->fn == G_NONE ? "NL or SYM" : "NL");
}

/* A statement line up to its end, or up to "{" and the line end after it. */
static bool syn_line(parser *p, line *L) {
    memset(L, 0, sizeof *L);
    L->start = p->i;
    L->place.file = L->lb = G_NONE;
    g_vec_init(&L->res, sizeof(binder), alignof(binder));
    g_vec_init(&L->ops, sizeof(operand), alignof(operand));
    g_vec_init(&L->uses, sizeof(callarg), alignof(callarg));
    g_vec_init(&L->inits, sizeof(init), alignof(init));
    if (in(cur(p), B(K_VALUE) | B(K_STATE))) {
        for (;;) {
            if (!syn_binder_into(p, &L->res)) return false;
            if (cur(p)->kind == K_COMMA) { adv(p); continue; }
            if (cur(p)->kind == K_EQ) break;
            syn(p, ", or =");
            return false;
        }
        if (!expect(p, K_EQ, "=")) return false;
        if (!in(cur(p), B(K_WORD) | B(K_TRAP))) { syn(p, "WORD or trap"); return false; }
    }
    L->word = p->i;
    adv(p);
    if (in(cur(p), FIRST_OPERAND)) {
        for (;;) {
            if (!syn_operand(p, L)) return false;
            if (cur(p)->kind == K_COMMA) {
                adv(p);
                if (!in(cur(p), FIRST_OPERAND)) { syn(p, "( or NUM or STATE or SYM or VALUE"); return false; }
                continue;
            }
            if (in(cur(p), AFTER_OPERANDS)) break;
            syn(p, "! or , or NL or WORD or {");
            return false;
        }
    } else if (!in(cur(p), AFTER_OPERANDS)) {
        syn(p, "! or ( or NL or NUM or STATE or SYM or VALUE or WORD or {");
        return false;
    }
    if (!syn_attrs(p, &L->at, B(K_BANG) | B(K_NL) | B(K_LB), "! or NL or WORD or {")) return false;
    if (cur(p)->kind == K_BANG && !syn_place(p, &L->place)) return false;
    if (cur(p)->kind == K_LB) {
        L->lb = p->i;
        adv(p);
        return expect(p, K_NL, "NL");
    }
    if (L->place.file != G_NONE && cur(p)->kind != K_NL) { syn(p, L->place.fn == G_NONE ? "NL or SYM or {" : "NL or {"); return false; }
    return expect(p, K_NL, "NL");
}

/* The syntax of a body up to its closing "}" (not consumed). Past the nesting limit the rest
 * is skipped by its braces; the second walk reports the depth. */
static bool syn_body_lines(parser *p) {
    for (;;) {
        const tok *t = cur(p);
        if (t->kind == K_NL) { adv(p); continue; }
        if (t->kind == K_RB) return true;
        if (in(t, B(K_BANG) | B(K_NOPLACE))) {
            place at;
            if (!syn_place_line(p, &at)) return false;
            continue;
        }
        if (t->kind == K_CASE || t->kind == K_DEFAULT) {
            adv(p);
            if (t->kind == K_CASE && !expect(p, K_NUM, "NUM")) return false;
            if (!expect(p, K_LB, "{") || !expect(p, K_NL, "NL") || !syn_body(p)) return false;
            adv(p);
            if (!expect(p, K_NL, "NL")) return false;
        } else if (in(t, B(K_VALUE) | B(K_STATE) | B(K_WORD) | B(K_TRAP))) {
            line L;
            if (!syn_line(p, &L)) return false;
            if (L.lb == G_NONE) continue;
            if (!syn_body(p)) return false;
            adv(p);
            if (cur(p)->kind == K_ELSE) {
                adv(p);
                if (!expect(p, K_LB, "{") || !expect(p, K_NL, "NL") || !syn_body(p)) return false;
                adv(p);
                if (!expect(p, K_NL, "NL")) return false;
            } else if (cur(p)->kind != K_NL) {
                syn(p, "NL or else");
                return false;
            } else {
                adv(p);
            }
        } else {
            syn(p, "! or !- or NL or STATE or VALUE or WORD or case or default or trap or }");
            return false;
        }
    }
}

static bool syn_body(parser *p) {
    bool ok = true;
    if (++p->depth > G_MAX_DEPTH) {
        uint32_t depth = 0;
        while (cur(p)->kind != K_EOF && !(cur(p)->kind == K_RB && depth == 0)) {
            if (cur(p)->kind == K_LB) depth++;
            if (cur(p)->kind == K_RB) depth--;
            adv(p);
        }
        if (cur(p)->kind == K_EOF) { syn(p, "}"); ok = false; }
    } else {
        ok = syn_body_lines(p);
    }
    p->depth--;
    return ok;
}

/* ---- pass 2: a line's meaning ----------------------------------------------------------- */

typedef enum { R_OK, R_FAIL, R_ABANDON } result;

typedef struct {
    g_node node;
    g_region first;   /* the first arm's region */
    uint32_t narms;   /* arms the body holds */
    uint32_t ncases;  /* case values the node holds: narms - 1 */
    uint32_t j;       /* arms read so far */
    bool deflt;       /* the last arm read was `default` */
} swctx;

static result parse_body(parser *p, g_b *b, g_region r, swctx *sw);

/* An operation word: name[.sub][.order][.nt], `calli.c`, or `yield`. */
typedef struct { g_op op; bool yield, nt, cabi; unsigned sub; } word;

static void sub_names(parser *p, g_subk k, g_memsink *out) {
    g_memsink_init(out, &p->scratch);
    unsigned count = k == G_SUBK_ICMP ? G_ICMP_COUNT : k == G_SUBK_FCMP ? G_FCMP_COUNT
                   : k == G_SUBK_RMW ? G_RMW_COUNT : G_ORDER_COUNT;
    for (unsigned i = 0; i < count; i++) {
        if (i) g_put(&out->sink, "|");
        g_put(&out->sink, g_sub_name(k, i));
    }
}

static bool sem_word(parser *p, const tok *w, word *out) {
    memset(out, 0, sizeof *out);
    if (tok_is(w, "yield")) { out->op = G_EXIT; out->yield = true; return true; }
    /* the longest run of dotted parts that names an operation */
    uint32_t cut = w->len;
    for (;;) {
        if (g_op_by_name(w->s, cut, &out->op) == G_OK) break;
        while (cut > 0 && w->s[cut - 1] != '.') cut--;
        if (cut == 0) { err(p, w, "unknown operation '%t'", w); return false; }
        cut--;
    }
    const char *name = g_op_name(out->op);
    uint32_t k = cut; /* at the '.' before the next part, or the end */
    g_subk seq[2] = {g_op_subk(out->op), G_SUBK_NONE};
    if (seq[0] == G_SUBK_RMW) seq[1] = G_SUBK_ORDER;
    static const char *const what[] = {"", "a predicate", "a predicate", "a memory order", "an rmw operation"};
    unsigned rmw = 0;
    for (int s = 0; s < 2 && seq[s] != G_SUBK_NONE; s++) {
        uint32_t e = k + 1;
        while (e < w->len && w->s[e] != '.') e++;
        unsigned v;
        if (k >= w->len || g_sub_by_name(seq[s], w->s + k + 1, e - k - 1, &v) != G_OK) {
            g_memsink names;
            sub_names(p, seq[s], &names);
            err(p, w, "'%s' needs %s in its word: %t.<%m>", name, what[seq[s]], w, &names);
            return false;
        }
        if (seq[0] == G_SUBK_RMW && s == 0) rmw = v;
        else if (seq[0] == G_SUBK_RMW) out->sub = g_rmw_sub((g_rmw)rmw, (g_order)v);
        else out->sub = v;
        k = e;
    }
    if (k < w->len) { /* the next part may be nt, or .c on calli */
        uint32_t e = k + 1;
        while (e < w->len && w->s[e] != '.') e++;
        if (e - k - 1 == 2 && memcmp(w->s + k + 1, "nt", 2) == 0) {
            if (!(g_op_flags(out->op) & G_OPF_NT)) { err(p, w, "'%s' has no .nt form", name); return false; }
            out->nt = true;
            k = e;
        } else if (out->op == G_CALLI && e - k - 1 == 1 && w->s[k + 1] == 'c') {
            out->cabi = true;
            k = e;
        }
    }
    if (k < w->len) {
        tok rest = {.kind = K_WORD, .s = w->s + k, .len = w->len - k};
        err(p, w, "unexpected '%t' in '%t'", &rest, w);
        return false;
    }
    return true;
}

static const operand *opnd(const line *L, uint32_t k) { return g_vec_at(&L->ops, k); }
static const callarg *callarg_at(const line *L, uint32_t k) { return g_vec_at(&L->uses, k); }
static const init *init_at(const line *L, uint32_t k) { return g_vec_at(&L->inits, k); }
static const binder *res_at(const line *L, uint32_t k) { return g_vec_at(&L->res, k); }

static g_ty val_ty(const parser *p, g_val v) { return (g_ty)g_mod_val(p->m, v)->ty; }
static g_ty binder_ty(const parser *p, const binder *b) {
    return b->type == G_NONE ? G_TY_ST : ty_of(at(p, b->type));
}

/* The next operand, which must satisfy `ok`; else "needs <what>" or "expected <what>". */
typedef enum { O_VALUE, O_NUM, O_SYM, O_CALL, O_ICALL, O_INITS, O_STATE } want_kind;

static const operand *take(parser *p, const line *L, uint32_t *oi, const tok *w, want_kind k, const char *what) {
    if (*oi >= L->ops.len) { err(p, w, "'%t' needs %s", w, what); return nullptr; }
    const operand *o = opnd(L, (*oi)++);
    bool ok = false;
    switch (k) {
    case O_VALUE: ok = o->kind == K_VALUE && !o->call; break;
    case O_NUM:   ok = o->kind == K_NUM; break;
    case O_SYM:   ok = o->kind == K_SYM && !o->call; break;
    case O_CALL:  ok = o->kind == K_SYM && o->call; break;
    case O_ICALL: ok = o->kind == K_VALUE && o->call; break;
    case O_INITS: ok = o->kind == K_LP; break;
    case O_STATE: ok = o->kind == K_STATE; break;
    }
    if (!ok) { err(p, at(p, o->tok), "expected %s", what); return nullptr; }
    return o;
}

/* A symbol named by an operand: its index; data is refused where a function is called. */
static bool symref(parser *p, const tok *t, bool callable, uint32_t *out) {
    const char *name;
    uint32_t len;
    if (!sym_name(p, t, &name, &len)) return false;
    g_sym s;
    if (g_mod_find_sym(p->m, name, len, &s) != G_OK) { err(p, t, "no symbol %t", t); return false; }
    if (callable && g_mod_sym(p->m, s)->kind == G_SK_DATA) { err(p, t, "%t cannot be used here", t); return false; }
    *out = s.i;
    return true;
}

static bool push_val(parser *p, g_vec *v, const tok *t) {
    g_val x;
    return use(p, t, &x) && push(p, v, &x);
}

/* Names of a failed line stay defined, so that their uses fail quietly. */
static void poison(parser *p, const binder *b) {
    struct name *e = name_slot(p, at(p, b->name));
    if (e != nullptr && e->s == nullptr) {
        e->s = at(p, b->name)->s;
        e->len = at(p, b->name)->len;
        e->val = G_NONE;
    }
}

static void poison_line(parser *p, const line *L) {
    for (uint32_t k = 0; k < L->res.len; k++) poison(p, res_at(L, k));
    for (uint32_t k = 0; k < L->inits.len; k++) poison(p, &init_at(L, k)->b);
}

/* A definition: %name: T (never st) or $name; not defined before. Leaves the name defined to
 * G_NONE until the line's node exists. */
static bool bind(parser *p, const binder *b) {
    const tok *t = at(p, b->name);
    if (b->type != G_NONE && ty_of(at(p, b->type)) == G_TY_ST) {
        err(p, at(p, b->type), "a state value is written $name, without a type");
        return false;
    }
    struct name *e = name_slot(p, t);
    if (e == nullptr) { err(p, t, "too many names"); return false; }
    if (e->s != nullptr) { err(p, t, "%t is defined twice", t); return false; }
    e->s = t->s;
    e->len = t->len;
    e->val = G_NONE;
    return true;
}

static void define(parser *p, const binder *b, g_val v) {
    struct name *e = name_slot(p, at(p, b->name));
    if (e != nullptr) e->val = v.i;
}

static uint32_t form_count(const char *list) {
    uint32_t n = 0;
    const char *it;
    size_t len;
    while (g_form_next(&list, &it, &len)) n++;
    return n;
}

/* The results the text names against what the operation gives. */
static bool check_results(parser *p, const line *L, const word *wd, g_form f, const g_val *args, const tok *w) {
    uint32_t nres = L->res.len;
    unsigned fl = g_op_flags(wd->op);
    bool state = (fl & G_OPF_STATE) && !wd->nt && g_op_kind(wd->op) == G_OPK_PLAIN;
    g_sig sig = g_op_sig(wd->op);
    if (sig == G_SIG_CALL || sig == G_SIG_CALLI) { /* the state token is the last declared result */
        if (nres == 0 || binder_ty(p, res_at(L, nres - 1)) != G_TY_ST) {
            err(p, nres ? at(p, res_at(L, nres - 1)->name) : w, "'%t' gives the state token ($name) last", w);
            return false;
        }
        return true;
    }
    if (state && (nres == 0 || binder_ty(p, res_at(L, nres - 1)) != G_TY_ST)) {
        err(p, nres ? at(p, res_at(L, nres - 1)->name) : w, "'%t' gives the state token ($name) last", w);
        return false;
    }
    if (strcmp(f.results, "T*") == 0) return true;
    uint32_t want = form_count(f.results), data = nres - (state ? 1 : 0);
    if (data != want) {
        uint32_t gives = want + (state ? 1 : 0);
        err(p, nres ? at(p, res_at(L, 0)->name) : w, "'%t' gives %u result%s, the text names %u", w,
            (uint64_t)gives, gives == 1 ? "" : "s", (uint64_t)nres);
        return false;
    }
    const char *l = f.results, *it;
    size_t len;
    for (uint32_t k = 0; g_form_next(&l, &it, &len); k++) {
        g_ty exp;
        if (g_form_is(it, len, "T")) continue;
        if (it[0] == '=') exp = val_ty(p, args[it[1] - '0']);
        else if (g_ty_by_name(it, len, &exp) != G_OK) continue;
        const binder *b = res_at(L, k);
        g_ty got = binder_ty(p, b);
        if (got != exp) {
            err(p, at(p, b->type != G_NONE ? b->type : b->name), "result %u of '%t' is %s, not %s", (uint64_t)k, w,
                g_ty_name(exp), g_ty_name(got));
            return false;
        }
    }
    return true;
}

/* The constant of `const` in the type of its result. */
static bool literal(parser *p, const tok *t, g_ty ty, uint64_t *lo, uint64_t *hi) {
    if (g_ty_is_float(ty)) {
        unsigned width = ty == G_TY_F32 ? 32 : 64;
        *hi = 0;
        if (g_text_float_value(t->s, t->len, width, lo)) return true;
        uint64_t bits;
        if (g_text_float_loose(t->s, t->len, width, &bits)) {
            char buf[G_TEXT_NUM_MAX];
            g_text_float(buf, bits, width);
            err(p, t, "write this %s as %s", g_ty_name(ty), buf);
        } else {
            err(p, t, "not a %s value", g_ty_name(ty));
        }
        return false;
    }
    if (!g_ty_is_int(ty)) { err(p, t, "a constant cannot be %s", g_ty_name(ty)); return false; }
    if (!g_text_int_value(t->s, t->len, g_ty_bits(ty, p->m->ptr_bits), lo, hi)) {
        err(p, t, "%t does not fit %s", t, g_ty_name(ty));
        return false;
    }
    return true;
}

/* Arms of a switch body that starts at the current token. */
static uint32_t count_arms(const parser *p) {
    uint32_t depth = 0, n = 0;
    for (uint32_t j = p->i; j < p->toks.len; j++) {
        tkind k = (tkind)at(p, j)->kind;
        if (k == K_EOF) break;
        if (k == K_LB) depth++;
        if (k == K_RB) { if (depth == 0) break; depth--; }
        if (depth == 0 && (k == K_CASE || k == K_DEFAULT)) n++;
    }
    return n;
}

static result region_body(parser *p, g_b *b, g_region r, swctx *sw) {
    if (++p->depth > G_MAX_DEPTH) {
        err(p, cur(p), "regions nested too deeply");
        p->depth--;
        return R_ABANDON;
    }
    result res = parse_body(p, b, r, sw);
    p->depth--;
    if (res != R_OK) return res;
    return cur(p)->kind == K_RB ? R_OK : R_ABANDON;
}

/* The meaning of a line whose syntax was read, building its node. */
/* The module's place for one in the text; none for !-. */
static bool place_of(parser *p, const place *at_, uint32_t *loc, struct file **file) {
    *loc = G_NONE;
    *file = nullptr;
    if (at_->file == G_NONE) return true;
    uint32_t fno, lno, fn;
    if (!u32_of(p, at(p, at_->file), &fno) || !u32_of(p, at(p, at_->line), &lno)) return false;
    for (uint32_t k = 0; k < p->files.len; k++) {
        struct file *x = g_vec_at(&p->files, k);
        if (x->num == fno) *file = x;
    }
    if (*file == nullptr) { err(p, at(p, at_->file), "no file %u", (uint64_t)fno); return false; }
    const char *fname = p->fn->name;
    uint32_t flen = p->fn->len;
    if (at_->fn != G_NONE && !sym_name(p, at(p, at_->fn), &fname, &flen)) return false;
    if (g_mod_fname(p->m, fname, flen, &fn) != G_OK || g_mod_loc_in(p->m, (*file)->name, (*file)->len, lno, fn, loc) != G_OK) {
        p->nerr++;
        return false;
    }
    return true;
}

static result sem_line(parser *p, g_b *b, g_region r, line *L) {
    const tok *w = at(p, L->word);
    word wd;
    if (!sem_word(p, w, &wd)) return R_FAIL;
    g_op op = wd.op;
    g_form f = g_op_form(wd.yield ? G_OP_COUNT : op);
    unsigned fl = g_op_flags(op);
    bool calls = strstr(f.operands, "call") != nullptr;
    bool state = (fl & G_OPF_STATE) && !wd.nt && !calls;

    g_vec args;
    g_vec_init(&args, sizeof(g_val), alignof(g_val));
    uint32_t oi = 0, aux = 0, sym = G_NONE, ninits = 0, inits0 = 0;
    const g_pabi *call_pabi = nullptr;
    const tok *lit = nullptr;
    const char *l = f.operands, *it;
    size_t len;
    while (g_form_next(&l, &it, &len)) {
        const operand *o;
        if (g_form_is(it, len, "v")) {
            if (!(o = take(p, L, &oi, w, O_VALUE, "a value (%name)")) || !push_val(p, &args, at(p, o->tok))) return R_FAIL;
        } else if (g_form_is(it, len, "lit")) {
            if (!(o = take(p, L, &oi, w, O_NUM, "a number"))) return R_FAIL;
            lit = at(p, o->tok);
        } else if (g_form_is(it, len, "depth")) {
            if (!(o = take(p, L, &oi, w, O_NUM, "an exit depth")) || !u32_of(p, at(p, o->tok), &aux)) return R_FAIL;
            if (aux == 0) { err(p, at(p, o->tok), "exit 0 is written yield"); return R_FAIL; }
        } else if (g_form_is(it, len, "sym")) {
            if (!(o = take(p, L, &oi, w, O_SYM, "a symbol (@name)")) || !symref(p, at(p, o->tok), false, &sym)) return R_FAIL;
        } else if (g_form_is(it, len, "call") || g_form_is(it, len, "icall")) {
            bool direct = g_form_is(it, len, "call");
            if (!(o = take(p, L, &oi, w, direct ? O_CALL : O_ICALL, "a call target with (arguments)"))) return R_FAIL;
            if (direct ? !symref(p, at(p, o->tok), true, &sym) : !push_val(p, &args, at(p, o->tok))) return R_FAIL;
            g_pabi *pa = nullptr;
            if (wd.cabi && o->n) {
                void *pm;
                if (g_arena_alloc(&p->scratch, (size_t)o->n * sizeof(g_pabi), alignof(g_pabi), &pm) != G_OK) {
                    p->nerr++;
                    return R_FAIL;
                }
                pa = pm;
            }
            for (uint32_t k = 0; k < o->n; k++) {
                const callarg *ca = callarg_at(L, o->first + k);
                if (!push_val(p, &args, at(p, ca->tok))) return R_FAIL;
                if (ca->mod_word != G_NONE && !wd.cabi) {
                    err(p, at(p, ca->mod_word), "argument modifiers are allowed only on calli.c");
                    return R_FAIL;
                }
                if (wd.cabi && !parse_mod(p, ca->mod_word, ca->mod_sym, MOD_EXT_PARAM, &pa[k])) return R_FAIL;
            }
            call_pabi = pa;
        } else if (g_form_is(it, len, "inits")) {
            if (!(o = take(p, L, &oi, w, O_INITS, "(loop parameters)"))) return R_FAIL;
            inits0 = o->first;
            ninits = o->n;
            for (uint32_t k = 0; k < o->n; k++)
                if (!push_val(p, &args, at(p, init_at(L, o->first + k)->use))) return R_FAIL;
        } else if (g_form_is(it, len, "v*")) {
            while (oi < L->ops.len && (opnd(L, oi)->kind == K_VALUE || opnd(L, oi)->kind == K_STATE) &&
                   !opnd(L, oi)->call) {
                if (!push_val(p, &args, at(p, opnd(L, oi)->tok))) return R_FAIL;
                oi++;
            }
        }
    }
    if (state) {
        const operand *o = take(p, L, &oi, w, O_STATE, "the state token ($name) last");
        if (!o || !push_val(p, &args, at(p, o->tok))) return R_FAIL;
    }
    g_val *av = args.len ? g_vec_at(&args, 0) : nullptr;
    if ((fl & G_OPF_STATE) && calls) {
        uint32_t skip = strstr(f.operands, "icall") ? 1 : 0;
        if (args.len <= skip || val_ty(p, av[args.len - 1]) != G_TY_ST) {
            err(p, w, "'%t' needs the state token ($name) last", w);
            return R_FAIL;
        }
    }
    if (oi < L->ops.len) { err(p, at(p, opnd(L, oi)->tok), "too many operands for '%t'", w); return R_FAIL; }

    attrvals v;
    if (!check_attrs(p, f.attrs, &L->at, w, &v)) return R_FAIL;
    uint32_t loc = p->held;
    struct file *file = p->held_file;
    if (L->place.file != G_NONE && !place_of(p, &L->place, &loc, &file)) return R_FAIL;
    if (loc != G_NONE) file->used = true;
    for (uint32_t k = 0; k < L->res.len; k++) if (!bind(p, res_at(L, k))) return R_FAIL;
    for (uint32_t k = 0; k < ninits; k++) if (!bind(p, &init_at(L, inits0 + k)->b)) return R_FAIL;
    if (!check_results(p, L, &wd, f, av, w)) return R_FAIL;
    uint64_t clo = 0, chi = 0;
    if (lit && !literal(p, lit, binder_ty(p, res_at(L, 0)), &clo, &chi)) return R_FAIL;

    g_opkind kind = g_op_kind(op);
    if (kind == G_OPK_REGION && L->lb == G_NONE) { err(p, w, "'%s' needs a { } body", g_op_name(op)); return R_FAIL; }
    if (kind != G_OPK_REGION && L->lb != G_NONE) { err(p, at(p, L->lb), "'%t' has no body", w); return R_ABANDON; }

    /* the node */
    uint32_t nres = L->res.len;
    void *mem;
    if (g_arena_alloc(&p->scratch, (size_t)nres * sizeof(g_ty) + 1, alignof(g_ty), &mem) != G_OK) { p->nerr++; return R_FAIL; }
    g_ty *rt = mem;
    for (uint32_t k = 0; k < nres; k++) rt[k] = binder_ty(p, res_at(L, k));
    bool vol = (op == G_LOAD || op == G_STORE) && v.set[2];
    unsigned nflags = (wd.nt ? G_NF_NT : 0) | (vol ? G_NF_VOLATILE : 0) | (wd.cabi ? G_NF_CABI : 0);
    if (g_op_has_class(op)) {
        aux = (uint32_t)v.v[0];
        if (v.set[1] && v.v[1] == 0) { err(p, at(p, v.val[1]), "a class is a number from 1 to 255"); return R_FAIL; }
        wd.sub = (uint8_t)v.v[1];
    }
    if (g_op_has_lane(op)) wd.sub = (uint8_t)v.v[0];
    if (op == G_TRAPIF || op == G_TRAP) aux = (uint32_t)v.v[0];
    if (op == G_FACT) {
        g_ty t = val_ty(p, av[0]);
        if (!g_ty_is_int(t) || g_ty_bits(t, p->m->ptr_bits) > 64) {
            err(p, w, "a fact is about an integer of at most 64 bits, not %s", g_ty_name(t));
            return R_FAIL;
        }
        g_factinfo fi = {.cert = (uint32_t)v.v[2]};
        uint64_t none;
        if (!literal(p, at(p, v.val[0]), t, &fi.lo, &none) || !literal(p, at(p, v.val[1]), t, &fi.hi, &none)) return R_FAIL;
        if (g_vec_push(&p->m->facts, &p->m->arena, &fi, &aux) != G_OK) { p->nerr++; return R_FAIL; }
    }
    if (sym != G_NONE) aux = sym;
    g_node node = {G_NONE};
    g_region sub = {G_NONE};
    swctx sw = {0};
    g_err e = G_OK;
    g_b_set_loc(b, loc);
    if (op == G_CONST) {
        g_val cv;
        e = g_ty_is_float(rt[0]) ? g_b_fconst(b, rt[0], clo, &cv) : g_b_iconst(b, rt[0], clo, chi, &cv);
        if (e == G_OK) node.i = g_mod_val(p->m, cv)->at;
    } else if (op == G_IF) {
        g_region other;
        e = g_b_if(b, av[0], rt, nres, &node, &sub, &other);
    } else if (op == G_SWITCH) {
        sw.narms = count_arms(p);
        sw.ncases = sw.narms ? sw.narms - 1 : 0;
        if (g_arena_alloc(&p->scratch, (size_t)sw.ncases * sizeof(uint64_t) + 8, alignof(uint64_t), &mem) != G_OK) {
            e = G_ERR_NOMEM;
        } else {
            uint64_t *cv = mem; /* distinct stand-ins; each arm writes its own value */
            for (uint32_t k = 0; k < sw.ncases; k++) cv[k] = k;
            e = g_b_switch(b, av[0], cv, sw.ncases, rt, nres, &node, &sw.first);
        }
        sw.node = node;
    } else if (op == G_LOOP) {
        e = g_b_loop(b, av, (uint32_t)args.len, rt, nres, &node, &sub);
        for (uint32_t k = 0; e == G_OK && k < ninits; k++) /* the parameter types the text names */
            g_mod_val(p->m, g_region_param(p->m, sub, k))->ty = (uint8_t)binder_ty(p, &init_at(L, inits0 + k)->b);
    } else if (op == G_BLOCK) {
        e = g_b_block(b, rt, nres, &node, &sub);
    } else {
        if (op == G_SLOT) {
            g_const c = {v.v[0], v.v[1]};
            e = g_vec_push(&p->m->consts, &p->m->arena, &c, &aux);
        } else if (op == G_CALLI) {
            g_ftype ft;
            uint32_t na = (uint32_t)args.len - 1;
            g_ty *pt = nullptr;
            if (g_arena_alloc(&p->scratch, (size_t)na * sizeof(g_ty) + 1, alignof(g_ty), &mem) != G_OK) e = G_ERR_NOMEM;
            else pt = mem;
            for (uint32_t k = 0; e == G_OK && k < na; k++) pt[k] = val_ty(p, av[k + 1]);
            if (e == G_OK) e = g_mod_ftype_pabi(p->m, pt, na, rt, nres, wd.cabi ? call_pabi : nullptr, &ft);
            aux = ft.i;
        }
        if (e == G_OK)
            e = g_b_op(b, op, wd.sub, nflags, av, (uint32_t)args.len, rt, nres, aux, &node);
    }
    g_b_set_loc(b, G_NONE);
    if (e != G_OK) { err(p, w, "the module cannot hold this line"); return kind == G_OPK_REGION ? R_ABANDON : R_FAIL; }
    for (uint32_t k = 0; k < nres; k++) define(p, res_at(L, k), g_node_result(p->m, node, k));
    for (uint32_t k = 0; k < ninits; k++) define(p, &init_at(L, inits0 + k)->b, g_region_param(p->m, sub, k));
    if (kind != G_OPK_REGION) return R_OK;

    /* the body, after "{" and its line end */
    result res;
    if (op == G_SWITCH) {
        res = region_body(p, b, (g_region){G_NONE}, &sw);
    } else {
        res = region_body(p, b, sub, nullptr);
    }
    g_b_at(b, r);
    if (res != R_OK) return R_ABANDON;
    const tok *rb = cur(p);
    adv(p); /* } */
    bool has_else = false;
    const tok *else_tok = cur(p);
    if (cur(p)->kind == K_ELSE) {
        has_else = true;
        adv(p);
        if (!expect(p, K_LB, "{") || !expect(p, K_NL, "NL")) return R_ABANDON;
        if (op != G_IF) { err(p, else_tok, "only 'if' has an else part"); return R_ABANDON; }
        res = region_body(p, b, g_node_region(p->m, node, 1), nullptr);
        g_b_at(b, r);
        if (res != R_OK) return R_ABANDON;
        adv(p); /* } */
    } else if (cur(p)->kind != K_NL) {
        syn(p, "NL or else");
        return R_ABANDON;
    }
    if (op == G_IF && !has_else) { err(p, rb, "'if' needs '} else {'"); return R_ABANDON; }
    if (op == G_SWITCH && !sw.deflt) { err(p, rb, "a switch ends with a default arm"); return R_ABANDON; }
    if (!expect(p, K_NL, "NL")) return R_ABANDON;
    return R_OK;
}

/* case N { ... } or default { ... }, the next arm of sw. */
static result parse_arm(parser *p, g_b *b, swctx *sw) {
    const tok *head = cur(p);
    adv(p);
    const tok *num = cur(p);
    if (head->kind == K_CASE && !expect(p, K_NUM, "NUM")) return R_ABANDON;
    if (!expect(p, K_LB, "{") || !expect(p, K_NL, "NL")) return R_ABANDON;
    if (sw->deflt) { err(p, head, "nothing may follow the default arm"); return R_ABANDON; }
    if (sw->j >= sw->narms) { p->nerr++; return R_ABANDON; } /* not reached: the arms were counted */
    if (head->kind == K_CASE) {
        uint64_t lo, hi;
        if (!g_text_int_value(num->s, num->len, 64, &lo, &hi)) {
            err(p, num, "case value out of range");
            return R_ABANDON;
        }
        if (sw->j < sw->ncases) ((g_const *)g_vec_at(&p->m->consts, g_mod_node(p->m, sw->node)->aux + sw->j))->lo = lo;
    } else {
        sw->deflt = true;
    }
    g_region r = {sw->first.i + sw->j++};
    result res = region_body(p, b, r, nullptr);
    if (res != R_OK) return R_ABANDON;
    adv(p); /* } */
    return expect(p, K_NL, "NL") ? R_OK : R_ABANDON;
}

/* Does the line starting at token `start` hold a brace? */
static bool line_has_brace(const parser *p, uint32_t start) {
    for (uint32_t j = start;; j++) {
        const tok *t = at(p, j);
        if (t->kind == K_NL || t->kind == K_EOF) return false;
        if (t->kind == K_LB || t->kind == K_RB) return true;
    }
}

static void skip_line(parser *p) {
    while (cur(p)->kind != K_NL && cur(p)->kind != K_EOF) adv(p);
    adv(p);
}

static bool region_closed(const parser *p, g_region r, const char **last) {
    if (r.i == G_NONE) return false;
    const g_regioninfo *ri = g_mod_rgn(p->m, r);
    if (ri->last == G_NONE) return false;
    const g_nodeinfo *n = g_mod_node(p->m, (g_node){ri->last});
    if (g_op_kind((g_op)n->op) != G_OPK_TERM) return false;
    *last = n->op == G_EXIT && n->aux == 0 ? "yield" : g_op_name((g_op)n->op);
    return true;
}

/* Lines up to the closing "}" (not consumed). In a switch body (sw) only arms. */
static result parse_body(parser *p, g_b *b, g_region r, swctx *sw) {
    for (;;) {
        if (p->nerr >= G_PARSE_MAX_ERRORS) return R_ABANDON;
        g_b_at(b, r);
        const tok *t = cur(p);
        uint32_t start = p->i;
        result res;
        const char *last;
        if (t->kind == K_NL) { adv(p); continue; }
        if (t->kind == K_RB) return R_OK;
        if (in(t, B(K_BANG) | B(K_NOPLACE))) {
            place at;
            if (!syn_place_line(p, &at)) return R_ABANDON;
            if (!place_of(p, &at, &p->held, &p->held_file)) p->held = G_NONE;
            continue;
        }
        if (t->kind == K_CASE || t->kind == K_DEFAULT) {
            if (sw == nullptr) { err(p, t, "'%t' outside a switch", t); return R_ABANDON; }
            res = parse_arm(p, b, sw);
        } else if (in(t, B(K_VALUE) | B(K_STATE) | B(K_WORD) | B(K_TRAP))) {
            if (sw != nullptr) { err(p, t, "a switch holds only case and default arms"); return R_ABANDON; }
            line L;
            if (!syn_line(p, &L)) {
                res = R_FAIL;
                p->i = start;
                if (line_has_brace(p, start)) return R_ABANDON;
                skip_line(p);
                continue;
            }
            if (region_closed(p, r, &last)) {
                err(p, t, "nothing may follow '%s' in its region", last);
                res = L.lb != G_NONE ? R_ABANDON : R_FAIL;
            } else {
                res = sem_line(p, b, r, &L);
            }
            if (res != R_OK) poison_line(p, &L);
            if (res == R_FAIL && L.lb != G_NONE) res = R_ABANDON;
        } else {
            syn(p, "! or !- or NL or STATE or VALUE or WORD or case or default or trap or }");
            return R_ABANDON;
        }
        if (res == R_ABANDON) return R_ABANDON;
    }
}

/* ---- pass 2: function bodies ------------------------------------------------------------ */

static uint32_t body_tokens(const parser *p, uint32_t brace) {
    uint32_t depth = 0, n = 0;
    for (uint32_t j = brace; j < p->toks.len; j++, n++) {
        const tok *t = at(p, j);
        if (t->kind == K_EOF) break;
        if (t->kind == K_LB) depth++;
        if (t->kind == K_RB && --depth == 0) break;
    }
    return n;
}

static void pass_bodies(parser *p) {
    for (uint32_t k = 0; k < p->funcs.len; k++) {
        if (p->nerr >= G_PARSE_MAX_ERRORS) return;
        const struct fitem *f = g_vec_at(&p->funcs, k);
        if (!names_reset(p, body_tokens(p, f->brace) + f->brace - f->lp)) { p->nerr++; return; }
        p->fn = g_mod_sym(p->m, f->sym);
        g_region body = {p->fn->body};
        bool ok = true;
        uint32_t np = 0;
        for (uint32_t j = f->lp + 1; at(p, j)->kind != K_RP; j++) {
            const tok *t = at(p, j);
            if (t->kind != K_VALUE && t->kind != K_STATE) continue;
            binder bd = {.name = j, .type = t->kind == K_VALUE ? j + 2 : G_NONE};
            if (bind(p, &bd)) define(p, &bd, g_region_param(p->m, body, np));
            else ok = false;
            np++;
            if (t->kind == K_VALUE) j += 2;
        }
        if (!ok) continue;
        p->i = f->brace + 2; /* past "{" and its line end */
        g_b b;
        g_b_init(&b, p->m, body);
        p->depth = 0;
        p->held = G_NONE;
        (void)parse_body(p, &b, body, nullptr); /* errors are counted */
    }
}

g_err g_parse_mod(g_mod *m, const char *text, size_t n, g_sink *diag) {
    if (m == nullptr || (text == nullptr && n > 0)) return G_ERR_INVALID_ARG;
    g_err e = g_mod_init(m, 64);
    if (e != G_OK) return e;
    parser p = {.m = m, .diag = diag};
    g_arena_init(&p.scratch, 0);
    g_vec_init(&p.funcs, sizeof(struct fitem), alignof(struct fitem));
    g_vec_init(&p.files, sizeof(struct file), alignof(struct file));
    e = lex(&p, text ? text : "", n);
    if (e == G_OK) {
        /* errors come in a fixed order: syntax of the whole text, then the declarations in
         * text order, then the function bodies in text order */
        p.i = 0;
        p.syntax_only = true;
        pass_declare(&p);
        p.syntax_only = false;
        p.depth = 0;
        if (p.nerr == 0) {
            p.i = 0;
            pass_declare(&p);
            if (p.nerr < G_PARSE_MAX_ERRORS) pass_bodies(&p);
        }
        if (p.nerr == 0) {
            for (uint32_t k = 0; k < p.files.len; k++) {
                const struct file *f = g_vec_at(&p.files, k);
                if (!f->used)
                    err(&p, at(&p, f->tok), "file %u is never used (it would not survive a round trip)", (uint64_t)f->num);
            }
        }
    }
    /* an error seen after memory ran out may be its doing, not the text's */
    if (p.scratch.refused || m->arena.refused) e = G_ERR_NOMEM;
    g_arena_free(&p.scratch);
    if (e != G_OK) return e;
    return p.nerr ? G_ERR_PARSE : G_OK;
}
