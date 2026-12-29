/* g_text.c - spellings of the `.gir` text shared by the printer and the reader (g_text.h). */
#include "g_text.h"

#include <string.h>

/* ---- 128-bit helpers ------------------------------------------------------------------- */

typedef struct { uint64_t lo, hi; } u128;

static u128 mask_bits(unsigned bits) {
    if (bits >= 128) return (u128){UINT64_MAX, UINT64_MAX};
    if (bits >= 64) return (u128){UINT64_MAX, bits == 64 ? 0 : (UINT64_MAX >> (128 - bits))};
    return (u128){(UINT64_C(1) << bits) - 1, 0};
}

static bool u_le(u128 a, u128 b) { return a.hi < b.hi || (a.hi == b.hi && a.lo <= b.lo); }

static u128 u_neg(u128 a) {
    u128 r = {~a.lo + 1, ~a.hi + (a.lo == 0 ? 1 : 0)};
    return r;
}

/* a = a * m + d; false when the result passes 128 bits. m <= 16. */
static bool mul_add(u128 *a, unsigned m, unsigned d) {
    uint64_t l0 = a->lo & 0xFFFFFFFFu, l1 = a->lo >> 32;
    uint64_t p0 = l0 * m + d;
    uint64_t p1 = l1 * m + (p0 >> 32);
    uint64_t h0 = a->hi & 0xFFFFFFFFu, h1 = a->hi >> 32;
    uint64_t q0 = h0 * m + (p1 >> 32);
    uint64_t q1 = h1 * m + (q0 >> 32);
    a->lo = (p0 & 0xFFFFFFFFu) | (p1 << 32);
    a->hi = (q0 & 0xFFFFFFFFu) | (q1 << 32);
    return (q1 >> 32) == 0;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static const char hexdig[] = "0123456789abcdef";

static size_t put_dec(char *buf, uint64_t v) {
    char tmp[24];
    size_t n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (size_t k = 0; k < n; k++) buf[k] = tmp[n - 1 - k];
    return n;
}

static size_t put_hex(char *buf, uint64_t v, unsigned digits) {
    for (unsigned k = 0; k < digits; k++) buf[k] = hexdig[(v >> (4 * (digits - 1 - k))) & 0xFu];
    return digits;
}

/* ---- integers --------------------------------------------------------------------------- */

size_t g_text_int(char buf[G_TEXT_NUM_MAX], uint64_t lo, uint64_t hi, unsigned bits) {
    if (bits < 1) bits = 1;
    if (bits > 128) bits = 128;
    u128 m = mask_bits(bits);
    u128 u = {lo & m.lo, hi & m.hi};
    size_t n = 0;
    if (u.hi == 0 && u.lo < 65536) {
        n = put_dec(buf, u.lo);
    } else {
        bool neg = bits > 1 && (bits > 64 ? (u.hi >> (bits - 65)) & 1 : (u.lo >> (bits - 1)) & 1);
        u128 mag = u_neg(u);
        mag.lo &= m.lo;
        mag.hi &= m.hi;
        if (neg && mag.hi == 0 && mag.lo <= 65536) {
            buf[n++] = '-';
            n += put_dec(buf + n, mag.lo);
        } else {
            unsigned digits = bits / 4 ? bits / 4 : 1;
            buf[n++] = '0';
            buf[n++] = 'x';
            if (digits > 16) {
                n += put_hex(buf + n, u.hi, digits - 16);
                n += put_hex(buf + n, u.lo, 16);
            } else {
                n += put_hex(buf + n, u.lo, digits);
            }
        }
    }
    buf[n] = '\0';
    return n;
}

bool g_text_int_value(const char *s, size_t n, unsigned bits, uint64_t *lo, uint64_t *hi) {
    if (s == nullptr || lo == nullptr || hi == nullptr || bits < 1 || bits > 128) return false;
    bool neg = n > 0 && s[0] == '-';
    const char *b = s + neg;
    size_t bn = n - neg;
    u128 m = mask_bits(bits), v = {0, 0};
    if (bn >= 2 && b[0] == '0' && b[1] == 'x') {
        size_t digits = bn - 2, most = (bits + 3) / 4;
        if (neg || digits == 0 || digits > (most ? most : 1)) return false;
        for (size_t k = 2; k < bn; k++) {
            int d = hexval(b[k]);
            if (d < 0) return false;
            (void)mul_add(&v, 16, (unsigned)d); /* at most 32 digits: never passes 128 bits */
        }
        if ((v.lo & ~m.lo) || (v.hi & ~m.hi)) return false;
    } else {
        if (bn == 0 || (bn > 1 && b[0] == '0')) return false;
        for (size_t k = 0; k < bn; k++) {
            if (!is_digit(b[k]) || !mul_add(&v, 10, (unsigned)(b[k] - '0'))) return false;
        }
        if (neg) {
            if (bits == 1) return false;
            u128 lim = bits > 64 ? (u128){0, UINT64_C(1) << (bits - 65)} : (u128){UINT64_C(1) << (bits - 1), 0};
            if (!u_le(v, lim)) return false; /* down to -2^(bits-1) */
            v = u_neg(v);
            v.lo &= m.lo;
            v.hi &= m.hi;
        } else if ((v.lo & ~m.lo) || (v.hi & ~m.hi)) {
            return false;
        }
    }
    *lo = v.lo;
    *hi = v.hi;
    return true;
}

/* ---- floats ----------------------------------------------------------------------------- */

typedef struct { unsigned width, mbits, ebits; int bias; } fmt;

static fmt fmt_of(unsigned width) {
    return width == 32 ? (fmt){32, 23, 8, 127} : (fmt){64, 52, 11, 1023};
}

size_t g_text_float(char buf[G_TEXT_NUM_MAX], uint64_t bits, unsigned width) {
    fmt f = fmt_of(width);
    uint64_t emax = (UINT64_C(1) << f.ebits) - 1;
    bool sign = (bits >> (f.width - 1)) & 1;
    uint64_t e = (bits >> f.mbits) & emax;
    uint64_t frac = bits & ((UINT64_C(1) << f.mbits) - 1);
    size_t n = 0;
    if (sign) buf[n++] = '-';
    if (e == emax) {
        if (frac == 0) {
            memcpy(buf + n, "inf", 3);
            n += 3;
        } else if (frac == UINT64_C(1) << (f.mbits - 1)) {
            memcpy(buf + n, "nan", 3);
            n += 3;
        } else {
            memcpy(buf + n, "nan:0x", 6);
            n += 6;
            unsigned d = 1;
            while (d < 16 && (frac >> (4 * d)) != 0) d++;
            n += put_hex(buf + n, frac, d);
        }
        buf[n] = '\0';
        return n;
    }
    if (e == 0 && frac == 0) {
        memcpy(buf + n, "0x0p+0", 6);
        n += 6;
        buf[n] = '\0';
        return n;
    }
    unsigned digits = (f.mbits + 3) / 4;
    uint64_t shifted = frac << (digits * 4 - f.mbits);
    char fd[16];
    put_hex(fd, shifted, digits);
    unsigned keep = digits;
    while (keep > 0 && fd[keep - 1] == '0') keep--;
    int exp = e == 0 ? 1 - f.bias : (int)e - f.bias;
    buf[n++] = '0';
    buf[n++] = 'x';
    buf[n++] = e == 0 ? '0' : '1';
    if (keep) {
        buf[n++] = '.';
        memcpy(buf + n, fd, keep);
        n += keep;
    }
    buf[n++] = 'p';
    buf[n++] = exp < 0 ? '-' : '+';
    n += put_dec(buf + n, (uint64_t)(exp < 0 ? -exp : exp));
    buf[n] = '\0';
    return n;
}

static bool same_text(const char *s, size_t n, uint64_t bits, unsigned width) {
    char buf[G_TEXT_NUM_MAX];
    size_t k = g_text_float(buf, bits, width);
    return k == n && memcmp(buf, s, n) == 0;
}

bool g_text_float_value(const char *s, size_t n, unsigned width, uint64_t *bits) {
    if (s == nullptr || bits == nullptr || (width != 32 && width != 64)) return false;
    fmt f = fmt_of(width);
    uint64_t emax = (UINT64_C(1) << f.ebits) - 1;
    bool neg = n > 0 && s[0] == '-';
    const char *b = s + neg;
    size_t bn = n - neg;
    uint64_t v = neg ? UINT64_C(1) << (f.width - 1) : 0;
    if (bn == 3 && memcmp(b, "inf", 3) == 0) {
        v |= emax << f.mbits;
    } else if (bn == 3 && memcmp(b, "nan", 3) == 0) {
        v |= (emax << f.mbits) | (UINT64_C(1) << (f.mbits - 1));
    } else if (bn > 6 && memcmp(b, "nan:0x", 6) == 0) {
        if (bn - 6 > 16) return false;
        uint64_t p = 0;
        for (size_t k = 6; k < bn; k++) {
            int d = hexval(b[k]);
            if (d < 0) return false;
            p = p << 4 | (unsigned)d;
        }
        if (p == 0 || (p >> f.mbits) != 0) return false;
        v |= (emax << f.mbits) | p;
    } else {
        /* 0x[01](.hex)?p[+-]dec */
        if (bn < 6 || b[0] != '0' || b[1] != 'x' || (b[2] != '0' && b[2] != '1')) return false;
        size_t k = 3;
        unsigned digits = (f.mbits + 3) / 4, nd = 0;
        uint64_t frac = 0;
        if (k < bn && b[k] == '.') {
            k++;
            while (k < bn && hexval(b[k]) >= 0) {
                if (++nd > digits) return false;
                frac = frac << 4 | (unsigned)hexval(b[k]);
                k++;
            }
            if (nd == 0) return false;
        }
        frac <<= 4 * (digits - nd);
        frac >>= digits * 4 - f.mbits;
        if (k + 2 >= bn || b[k] != 'p' || (b[k + 1] != '+' && b[k + 1] != '-')) return false;
        bool eneg = b[k + 1] == '-';
        k += 2;
        if (k >= bn || bn - k > 6) return false;
        int exp = 0;
        for (; k < bn; k++) {
            if (!is_digit(b[k])) return false;
            exp = exp * 10 + (b[k] - '0');
        }
        if (eneg) exp = -exp;
        uint64_t e;
        if (b[2] == '1') {
            int be = exp + f.bias;
            if (be <= 0 || (uint64_t)be >= emax) return false;
            e = (uint64_t)be;
        } else {
            e = 0;
            if (frac == 0 ? exp != 0 : exp != 1 - f.bias) return false;
        }
        v |= (e << f.mbits) | frac;
    }
    if (!same_text(s, n, v, width)) return false;
    *bits = v;
    return true;
}

bool g_text_float_loose(const char *s, size_t n, unsigned width, uint64_t *bits) {
    if (s == nullptr || bits == nullptr || (width != 32 && width != 64)) return false;
    fmt f = fmt_of(width);
    bool neg = n > 0 && s[0] == '-';
    const char *b = s + neg;
    size_t bn = n - neg, k = 0;
    u128 m = {0, 0};
    long e2 = 0; /* the value is m * 2^e2 */
    bool any = false;
    if (bn >= 2 && b[0] == '0' && b[1] == 'x') {
        k = 2;
        for (; k < bn && hexval(b[k]) >= 0; k++, any = true)
            if (!mul_add(&m, 16, (unsigned)hexval(b[k]))) return false;
        if (k < bn && b[k] == '.') {
            k++;
            for (; k < bn && hexval(b[k]) >= 0; k++, any = true) {
                if (!mul_add(&m, 16, (unsigned)hexval(b[k]))) return false;
                e2 -= 4;
            }
        }
        if (k < bn) {
            if (b[k] != 'p' || k + 2 >= bn || (b[k + 1] != '+' && b[k + 1] != '-')) return false;
            bool eneg = b[k + 1] == '-';
            long ex = 0;
            size_t j = k + 2;
            if (j >= bn || bn - j > 6) return false;
            for (; j < bn; j++) {
                if (!is_digit(b[j])) return false;
                ex = ex * 10 + (b[j] - '0');
            }
            e2 += eneg ? -ex : ex;
        }
    } else {
        for (; k < bn; k++, any = true)
            if (!is_digit(b[k]) || !mul_add(&m, 10, (unsigned)(b[k] - '0'))) return false;
    }
    if (!any) return false;
    uint64_t v = neg ? UINT64_C(1) << (f.width - 1) : 0;
    if (m.lo == 0 && m.hi == 0) { *bits = v; return true; }
    while ((m.lo & 1) == 0) { /* odd mantissa */
        m.lo = (m.lo >> 1) | (m.hi << 63);
        m.hi >>= 1;
        e2++;
    }
    int nb = 0; /* bit length of m */
    for (u128 t = m; t.lo || t.hi; nb++) { t.lo = (t.lo >> 1) | (t.hi << 63); t.hi >>= 1; }
    if (nb > (int)f.mbits + 1) return false; /* more bits than the format holds */
    long h = e2 + nb - 1, emin = 1 - f.bias;
    if (h > f.bias) return false;
    if (h >= emin) {
        uint64_t frac = (m.lo << ((int)f.mbits + 1 - nb)) & ((UINT64_C(1) << f.mbits) - 1);
        v |= ((uint64_t)(h + f.bias) << f.mbits) | frac;
    } else {
        long low = emin - (long)f.mbits; /* the exponent of the lowest subnormal bit */
        if (e2 < low) return false;
        v |= m.lo << (e2 - low);
    }
    *bits = v;
    return true;
}

/* ---- strings and symbols ---------------------------------------------------------------- */

size_t g_text_utf8_len(const unsigned char *s, size_t n) {
    if (n == 0) return 0;
    unsigned c = s[0];
    if (c < 0x80) return 1;
    size_t len;
    unsigned lo = 0x80, hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) len = 2;
    else if (c >= 0xE0 && c <= 0xEF) {
        len = 3;
        if (c == 0xE0) lo = 0xA0;
        if (c == 0xED) hi = 0x9F;
    } else if (c >= 0xF0 && c <= 0xF4) {
        len = 4;
        if (c == 0xF0) lo = 0x90;
        if (c == 0xF4) hi = 0x8F;
    } else {
        return 0;
    }
    if (n < len) return 0;
    if (s[1] < lo || s[1] > hi) return 0;
    for (size_t k = 2; k < len; k++)
        if (s[k] < 0x80 || s[k] > 0xBF) return 0;
    return len;
}

void g_text_put_str(g_sink *out, const char *s, size_t n) {
    const unsigned char *u = (const unsigned char *)s;
    g_put(out, "\"");
    for (size_t k = 0; k < n;) {
        unsigned c = u[k];
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            g_putn(out, e, 2);
            k++;
            continue;
        }
        size_t len = c < 0x20 || c == 0x7F ? 0 : g_text_utf8_len(u + k, n - k);
        if (len == 0) {
            char e[4] = {'\\', 'x', hexdig[c >> 4], hexdig[c & 0xF]};
            g_putn(out, e, 4);
            k++;
        } else {
            g_putn(out, s + k, len);
            k += len;
        }
    }
    g_put(out, "\"");
}

bool g_text_sym_plain(const char *s, size_t n) {
    if (n == 0) return false;
    for (size_t k = 0; k < n; k++) {
        char c = s[k];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' ||
                  c == '.' || c == '$';
        if (!ok) return false;
    }
    return true;
}

void g_text_put_sym(g_sink *out, const char *s, size_t n) {
    g_put(out, "@");
    if (g_text_sym_plain(s, n)) g_putn(out, s, n);
    else g_text_put_str(out, s, n);
}
