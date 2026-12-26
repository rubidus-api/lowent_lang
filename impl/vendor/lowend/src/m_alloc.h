/* m_alloc.h - the spill-everything register allocator.
 *
 * Internal header; no target is named here. Every integer and float vreg gets a spill slot of
 * its own (8 bytes, 16 for a value of 16); each instruction loads its uses into registers just before it and stores its
 * defs just after; a jump's passed values go slot to slot into the parameters' slots, as one
 * parallel move right before it (m_moves), through integer registers whatever the class (the
 * bits only). The registers used are the target's integer and float ones that are neither
 * reserved nor callee-saved, so nothing needs saving (frames come later). Moves are whole (8
 * bytes, by the move row of the register's class): narrow integers are kept zero-extended in
 * their registers; a 4-byte float's slot holds what lay above it in its register.
 *
 * The result is what m_check takes: the allocated function, a new function of m (so it is in
 * m->funcs too: the functions to write out are the ones the allocator returned, not that
 * list), origin and param_loc.
 */
#ifndef M_ALLOC_H
#define M_ALLOC_H

#include "m_check.h"

typedef struct {
    m_func *f2;          /* the allocated function */
    uint32_t *origin;    /* by instruction of f2 */
    m_loc *param_loc;    /* by pool entry of f */
    const char *refused; /* nullptr, or why the function was not allocated (f2 is then partial) */
} m_alloc_out;

/* m_alloc_spill flags. */
enum {
    /* Take the callee-saved integer registers first (all but the first one the target lists,
     * which a frame may need for itself): code that is correct either way, so that tests see
     * the frame save and restore them. */
    M_ALLOC_CALLEE_SAVED_FIRST = 1u << 0,
};

/* Allocates f (a function of m that passes the verifier). The arrays live in arena a. A
 * function the allocator cannot do (physical register operands, stack
 * operands, an instruction needing more registers than there are) is refused with a reason,
 * G_OK.
 * G_ERR_INVALID_ARG for a null argument, G_ERR_NOMEM. */
[[nodiscard]] g_err m_alloc_spill(m_mod *m, const m_func *f, unsigned flags, g_arena *a, m_alloc_out *out);

/* The linear-scan allocator (src/m_scan.c): each value in one register or one spill slot for
 * its whole life, registers taken over the live intervals in the order they start; the
 * target's scratch register (M_PR_SCRATCH) carries moves between slots, and one slot
 * breaks cycles of parallel moves. When some value has 16 bytes, one float-class register is
 * kept for moves of those between slots. The result is m_alloc_spill's, refused in the same cases. */
[[nodiscard]] g_err m_alloc_scan(m_mod *m, const m_func *f, g_arena *a, m_alloc_out *out);

#endif /* M_ALLOC_H */
