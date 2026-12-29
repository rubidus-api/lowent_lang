/* t_text.h - what the assembly text of every target shares: symbol names and labels.
 *
 * Internal header.
 */
#ifndef T_TEXT_H
#define T_TEXT_H

#include "g_base.h"

/* Whether a symbol name can be written so that the GNU and LLVM assemblers read it alike: not
 * empty, no quote, backslash or control byte (the two read escapes in a quoted name apart),
 * no @ (GNU as reads what follows as a relocation or symbol version), and not starting with
 * .L, which the assemblers take for a local label. */
[[nodiscard]] bool t_sym_ok(const char *name, uint32_t len);
/* Writes a name t_sym_ok takes: as it is when it is [A-Za-z_][A-Za-z0-9_.]*, else in
 * double quotes. */
void t_put_sym(g_sink *out, const char *name, uint32_t len);

/* The label of block `block` of function number `fidx`: .L<fidx>_<block>. */
void t_label(g_sink *out, uint32_t fidx, uint32_t block);

#endif /* T_TEXT_H */
