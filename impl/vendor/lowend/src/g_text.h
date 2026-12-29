/* g_text.h - spellings of the `.gir` text shared by the printer and the reader.
 *
 * Internal header. Each value has one canonical spelling, which the printer writes; the
 * reader accepts that spelling and, for integers only, a few others (see g_text_int_value).
 *
 *   integer  below 2^16: unsigned decimal; else, down to -2^16: negative decimal; else
 *            0x and bits/4 lowercase hex digits (i64 100000 is 0x00000000000186a0)
 *   float    hex: 0x1.8p+0, 0x1p-1, 0x0p+0, subnormals 0x0.<frac>p-1022 (f32: p-126),
 *            inf, nan (the quiet NaN), nan:0x<payload> for any other NaN; a leading - for a
 *            set sign bit
 *   string   "..." holding UTF-8 as is; ", \, bytes below 0x20, 0x7f and bytes that do not
 *            start a valid UTF-8 character are written \", \\ and \xHH
 *   symbol   @name when the name is ASCII letters, digits, _ . $ only; else @"..."
 */
#ifndef G_TEXT_H
#define G_TEXT_H

#include "g_base.h"

#include <stddef.h>
#include <stdint.h>

/* Room for the longest integer (i128 in hex) or float spelling, with a terminator. */
#define G_TEXT_NUM_MAX 48

/* The canonical spelling of the low `bits` bits of hi:lo (bits 1 to 128) into buf. */
size_t g_text_int(char buf[G_TEXT_NUM_MAX], uint64_t lo, uint64_t hi, unsigned bits);
/* The canonical spelling of a float of `width` 32 or 64 bits. */
size_t g_text_float(char buf[G_TEXT_NUM_MAX], uint64_t bits, unsigned width);

/* The integer spelled by s[0..n) in a type of `bits` bits, as its bit pattern in hi:lo.
 * Accepted: decimal without leading zeros from -2^(bits-1) to 2^bits - 1 (a negative value
 * is its two's complement), and 0x with 1 to ceil(bits/4) lowercase hex digits below 2^bits.
 * False when it is not such a spelling or does not fit. */
[[nodiscard]] bool g_text_int_value(const char *s, size_t n, unsigned bits, uint64_t *lo, uint64_t *hi);
/* The float spelled canonically by s[0..n); false for any other spelling. */
[[nodiscard]] bool g_text_float_value(const char *s, size_t n, unsigned width, uint64_t *bits);
/* A float written another way that still names one value of this width exactly: a hex float
 * in any form, or a hex or decimal integer. For the reader's hint only. */
[[nodiscard]] bool g_text_float_loose(const char *s, size_t n, unsigned width, uint64_t *bits);

/* Bytes in the UTF-8 character at s[0..n): 1 to 4, or 0 when the bytes do not start a valid
 * character (overlong forms, surrogates and values above U+10FFFF are not valid). */
size_t g_text_utf8_len(const unsigned char *s, size_t n);

/* "..." for the bytes s[0..n). */
void g_text_put_str(g_sink *out, const char *s, size_t n);
/* Is s[0..n) a symbol name written without quotes? */
[[nodiscard]] bool g_text_sym_plain(const char *s, size_t n);
/* @name or @"..." */
void g_text_put_sym(g_sink *out, const char *s, size_t n);

#endif /* G_TEXT_H */
