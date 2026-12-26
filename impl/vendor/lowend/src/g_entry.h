/* g_entry.h - an entry function, through which C calls a G-IR function.
 *
 * Internal header. g_entry_add adds to a module, for its function f, the function
 *
 *     @name(%in: ptr, %out: ptr, $s) -> (st)
 *
 * which reads f's arguments from memory, calls f and writes its results to memory: argument
 * k (state tokens not counted) from in + 16k, result k to out + 16k, each at its own width
 * and aligned to it (an i1 travels as one byte, 0 or 1). A G-IR call passes a state token in and
 * out: a function f without one, in which nothing can depend on the state, is given one that
 * every return hands back, which changes neither its answers nor its code. Its state comes from $s. With two
 * pointers and no results, the entry is called alike under lowend's convention and the
 * platform C one, so C code calls it as `void name(const void *in, void *out)`.
 *
 * It also adds a data symbol sig_name describing f to whoever calls the entry: one byte for
 * the number of arguments, one for the number of results (state tokens not counted), then
 * for each argument and then each result its kind (G_ENTRY_INT, _FLOAT, _PTR) and its bits.
 * Both are added as module symbols; the caller decides which are exported.
 */
#ifndef G_ENTRY_H
#define G_ENTRY_H

#include "g_ir.h"

enum { G_ENTRY_SLOT = 16, G_ENTRY_MAX = 64 };
enum { G_ENTRY_INT = 0, G_ENTRY_FLOAT = 1, G_ENTRY_PTR = 2 };

/* Adds the entry name and the description sig_name for function f. *why is null when they
 * were added, else why not (f is not a function, has a state token on one side only, a name is
 * taken, more than G_ENTRY_MAX arguments or results); G_OK either way, and then nothing
 * was added. G_ERR_NOMEM when memory runs out. */
[[nodiscard]] g_err g_entry_add(g_mod *m, g_sym f, const char *name, const char *sig_name, g_sym *entry,
                                const char **why);

#endif /* G_ENTRY_H */
