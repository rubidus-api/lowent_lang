/* rt_min.c - the minimal test runtime of executables lowend build makes.
 *
 *   EXE [ARG]...
 *
 * main reads one ARG per argument of the function lowend build was given (as __lw_entry_sig
 * describes it), calls the entry __lw_entry and prints each result on its own line, in the
 * spelling `lowend run` uses. __lw_trap writes "lowend: " and the trap record's text to stderr
 * and exits with the record's exit value, as `lowend run` does: the two must agree byte for
 * byte (tests/native_cli.sh).
 *
 * Integers of up to 128 bits: an argument written as the .gir text writes integers
 * (decimal, negative decimal, 0x hex), a result spelled as g_text_int spells it (decimal
 * below 65536, negative decimal down to -65536, else 0x and one hex digit per four bits).
 * Floats (f32, f64) in the .gir text's canonical spelling, both ways, as g_text_float spells
 * them (hex: 0x1.8p+0, 0x0p+0, subnormals 0x0.<frac>p-1022 (f32: p-126), inf, nan,
 * nan:0x<payload>, each with an optional -); an argument spelled any other way is refused
 * (`lowend run` also takes some other spellings). The runtime does not link lowend, so the
 * spelling is written again here; native_cli.sh holds the two to the same bytes.
 * Pointer results print as 0x and 16 digits (an address: not compared). Exit 2 for a wrong
 * count of arguments, an unreadable one, or a kind it does not take.
 *
 * Built with the C compiler as position-independent code and linked by lowend build, with
 * rt_start.s, against libc.so.6 alone: it uses only what libc.so.6 exports.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void __lw_entry(const void *in, void *out);
extern const unsigned char __lw_entry_sig[];

enum { SLOT = 16, MAX = 64, INT = 0, FLOAT = 1, PTR = 2, NOCODE_EXIT = 3 };

/* The record lowend hands the trap routine: i32 distances to the reason and the file's name, u32
 * line, i32 distance to the function's name (0: none). A reason: u32 code, i32 exit value, u32
 * length, text; a name: u32 length, text. */
static const unsigned char *far(const unsigned char *rec, int at) {
    int32_t d;
    memcpy(&d, rec + at, 4);
    return d ? rec + d : NULL;
}

static void put(const unsigned char *lentext) {
    uint32_t len;
    memcpy(&len, lentext, 4);
    fwrite(lentext + 4, 1, len, stderr);
}

void __lw_trap(const void *rec) {
    const unsigned char *r = rec, *why = far(r, 0), *file = far(r, 4), *func = far(r, 12);
    int32_t exit_value;
    uint32_t line;
    memcpy(&exit_value, why + 4, 4);
    memcpy(&line, r + 8, 4);
    fflush(stdout);
    fputs("lowend: ", stderr);
    put(why + 8);
    if (file) fputs(" at ", stderr), put(file), fprintf(stderr, ":%lu", (unsigned long)line);
    if (func) fputs(" in ", stderr), put(func);
    fputc('\n', stderr);
    exit(exit_value);
}

static uint64_t mask(unsigned bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

static void spell_float(char *buf, uint64_t bits, unsigned width) {
    unsigned mb = width == 32 ? 23 : 52, eb = width == 32 ? 8 : 11;
    int bias = width == 32 ? 127 : 1023;
    uint64_t emax = (1ull << eb) - 1, e = (bits >> mb) & emax, frac = bits & ((1ull << mb) - 1);
    char *o = buf;
    if ((bits >> (width - 1)) & 1) *o++ = '-';
    if (e == emax) {
        if (frac == 0) strcpy(o, "inf");
        else if (frac == 1ull << (mb - 1)) strcpy(o, "nan");
        else sprintf(o, "nan:0x%llx", (unsigned long long)frac);
        return;
    }
    if (e == 0 && frac == 0) {
        strcpy(o, "0x0p+0");
        return;
    }
    unsigned digits = (mb + 3) / 4;
    char fd[17];
    sprintf(fd, "%0*llx", (int)digits, (unsigned long long)(frac << (digits * 4 - mb)));
    unsigned keep = digits;
    while (keep > 0 && fd[keep - 1] == '0') keep--;
    fd[keep] = 0;
    int exp = e == 0 ? 1 - bias : (int)e - bias;
    sprintf(o, "0x%c%s%sp%c%d", e == 0 ? '0' : '1', keep ? "." : "", fd, exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int hexval_any(char c) { return c >= 'A' && c <= 'F' ? c - 'A' + 10 : hexval(c); }

__extension__ typedef unsigned __int128 u128;

static void spell128(u128 u) {
    u128 mag = 0 - u;
    if (u < 65536) printf("%llu\n", (unsigned long long)u);
    else if (u >> 127 && mag <= 65536) printf("-%llu\n", (unsigned long long)mag);
    else printf("0x%016llx%016llx\n", (unsigned long long)(u >> 64), (unsigned long long)u);
}

/* An i128 argument: decimal (at most 2^128 - 1), negative decimal (down to -2^127), 0x hex. */
static bool read128(const char *s, u128 *out) {
    bool neg = s[0] == '-', hex = !neg && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    const char *c = s + (neg ? 1 : hex ? 2 : 0);
    if (!*c) return false;
    /* the limits are constants the compiler folds: no 128-bit division at run time (libgcc's
     * helper is not linked) */
    u128 v = 0, base = hex ? 16 : 10, lim = hex ? ~(u128)0 >> 4 : ~(u128)0 / 10;
    for (; *c; c++) {
        int d = hex ? hexval_any(*c) : (*c >= '0' && *c <= '9' ? *c - '0' : -1);
        if (d < 0 || v > lim) return false;
        v *= base;
        if (v + (u128)d < v) return false; /* past 2^128 - 1 */
        v += (u128)d;
    }
    if (neg) {
        if (v > (u128)1 << 127) return false;
        v = 0 - v;
    }
    *out = v;
    return true;
}

static void spell(uint64_t v, unsigned bits) {
    uint64_t u = v & mask(bits);
    if (u < 65536) {
        printf("%llu\n", (unsigned long long)u);
        return;
    }
    bool neg = bits > 1 && ((u >> (bits - 1)) & 1);
    uint64_t mag = (0 - u) & mask(bits);
    if (neg && mag <= 65536) {
        printf("-%llu\n", (unsigned long long)mag);
        return;
    }
    unsigned digits = bits / 4 ? bits / 4 : 1;
    printf("0x%0*llx\n", (int)digits, (unsigned long long)u);
}

static bool read_int(const char *s, unsigned bits, uint64_t *out) {
    char *end;
    if (!*s) return false;
    uint64_t v;
    if (s[0] == '-') {
        long long x = strtoll(s, &end, 10);
        v = (uint64_t)x;
        if (bits < 64 && (x < -(long long)(1ull << (bits - 1)))) return false;
    } else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        v = strtoull(s + 2, &end, 16);
        if (!s[2] || (bits < 64 && v > mask(bits))) return false;
    } else {
        v = strtoull(s, &end, 10);
        if (bits < 64 && v > mask(bits)) return false;
    }
    if (*end) return false;
    *out = v & mask(bits);
    return true;
}

/* The canonical spelling of float `bits` of `width` 32 or 64 into buf (at least 40 bytes). */

/* A float in its canonical spelling: read by the grammar, then spelled again and compared. */
static bool read_float(const char *s, unsigned width, uint64_t *out) {
    unsigned mb = width == 32 ? 23 : 52, eb = width == 32 ? 8 : 11;
    int bias = width == 32 ? 127 : 1023;
    uint64_t emax = (1ull << eb) - 1, v = 0;
    const char *b = s;
    if (*b == '-') v = 1ull << (width - 1), b++;
    if (strcmp(b, "inf") == 0) v |= emax << mb;
    else if (strcmp(b, "nan") == 0) v |= emax << mb | 1ull << (mb - 1);
    else if (strncmp(b, "nan:0x", 6) == 0) {
        uint64_t p = 0;
        if (strlen(b + 6) > 16) return false;
        for (const char *c = b + 6; *c; c++) {
            if (hexval(*c) < 0) return false;
            p = p << 4 | (unsigned)hexval(*c);
        }
        if (p == 0 || p >> mb) return false;
        v |= emax << mb | p;
    } else {
        if (b[0] != '0' || b[1] != 'x' || (b[2] != '0' && b[2] != '1')) return false;
        const char *c = b + 3;
        unsigned digits = (mb + 3) / 4, nd = 0;
        uint64_t frac = 0;
        if (*c == '.')
            for (c++; hexval(*c) >= 0; c++) {
                if (++nd > digits) return false;
                frac = frac << 4 | (unsigned)hexval(*c);
            }
        frac = (frac << 4 * (digits - nd)) >> (digits * 4 - mb);
        if (c[0] != 'p' || (c[1] != '+' && c[1] != '-') || !c[2] || strlen(c + 2) > 6) return false;
        int exp = 0;
        for (const char *d = c + 2; *d; d++) {
            if (*d < '0' || *d > '9') return false;
            exp = exp * 10 + (*d - '0');
        }
        if (c[1] == '-') exp = -exp;
        uint64_t e = 0;
        if (b[2] == '1') {
            int be = exp + bias;
            if (be <= 0 || (uint64_t)be >= emax) return false;
            e = (uint64_t)be;
        }
        v |= e << mb | frac;
    }
    char again[48];
    spell_float(again, v, width);
    if (strcmp(again, s) != 0) return false;
    *out = v;
    return true;
}

int main(int argc, char **argv) {
    unsigned na = __lw_entry_sig[0], nr = __lw_entry_sig[1];
    if ((unsigned)argc - 1 != na) {
        fprintf(stderr, "rt_min: %u argument(s), %d given\n", na, argc - 1);
        return 2;
    }
    static _Alignas(16) unsigned char in[MAX * SLOT], out[MAX * SLOT];
    for (unsigned k = 0; k < na; k++) {
        unsigned kind = __lw_entry_sig[2 + 2 * k], bits = __lw_entry_sig[3 + 2 * k];
        uint64_t v;
        if (kind == INT && bits == 128) {
            u128 w;
            if (!read128(argv[1 + k], &w)) {
                fprintf(stderr, "rt_min: argument %u '%s' is not an i128 value\n", k + 1, argv[1 + k]);
                return 2;
            }
            memcpy(in + SLOT * k, &w, 16);
            continue;
        }
        bool fl = kind == FLOAT && (bits == 32 || bits == 64);
        if (fl ? !read_float(argv[1 + k], bits, &v) : kind != INT || bits > 64 || !read_int(argv[1 + k], bits, &v)) {
            fprintf(stderr, "rt_min: argument %u '%s' is not an %c%u value\n", k + 1, argv[1 + k], fl ? 'f' : 'i', bits);
            return 2;
        }
        memcpy(in + SLOT * k, &v, bits <= 8 ? 1 : bits / 8); /* x86-64: little-endian */
    }
    __lw_entry(in, out);
    for (unsigned k = 0; k < nr; k++) {
        unsigned kind = __lw_entry_sig[2 + 2 * (na + k)], bits = __lw_entry_sig[3 + 2 * (na + k)];
        uint64_t v = 0;
        if (kind == PTR) {
            memcpy(&v, out + SLOT * k, 8);
            printf("0x%016llx\n", (unsigned long long)v);
        } else if (kind == FLOAT && (bits == 32 || bits == 64)) {
            char buf[48];
            memcpy(&v, out + SLOT * k, bits / 8);
            spell_float(buf, v, bits);
            puts(buf);
        } else if (kind == INT && bits == 128) {
            u128 w;
            memcpy(&w, out + SLOT * k, 16);
            spell128(w);
        } else if (kind == INT && bits <= 64) {
            memcpy(&v, out + SLOT * k, bits <= 8 ? 1 : bits / 8);
            spell(v, bits);
        } else {
            fprintf(stderr, "rt_min: result %u is of a kind it does not print\n", k + 1);
            return 2;
        }
    }
    return 0;
}
