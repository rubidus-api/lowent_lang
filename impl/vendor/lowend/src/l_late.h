/* l_late.h - the frame made late: only on the ways through a function that need one.
 *
 * Internal header; no target is named here. A block needs a frame when it calls, touches a stack
 * slot or names a register the function has to give back as it was; whatever a block with a frame
 * goes to has one too. The other blocks are bare (m_block.bare): they run with the stack pointer
 * and every such register as the caller left them, so a return among them only returns.
 *
 * l_late runs between the allocator and m_check, which then checks what it did. The allocator
 * keeps a value in one register for its whole life, so what must outlive a call is moved to a
 * register to give back at the top of the function, before anything is asked. In the bare blocks
 * l_late has such a value stay in a register no bare block uses otherwise (where it came in, when
 * that is left alone), and moves it where the frame is made.
 *
 * Where that is (l_late_plan):
 *   - at the head of a framed block that only bare blocks go to;
 *   - or at the end of a bare block (m_block.makes), before its jump and what l_late moves there, when the framed block it goes to has
 *     framed blocks before it too, or takes values;
 *   - a block that never comes back (a trap's call) is given only what the call needs, and is
 *     written twice when both bare and framed blocks go to it.
 */
#ifndef L_LATE_H
#define L_LATE_H

#include "m_alloc.h"

enum { L_AT_NONE, L_AT_HEAD, L_AT_LIGHT };

typedef struct {
    bool any;       /* some block is bare; else at and twin are null, and the entry makes the frame */
    uint8_t *at;    /* by block: what its head makes: nothing, the frame, or enough for a call that
                     * does not come back */
    bool *twin;     /* by block: framed blocks go to it as it is, bare ones to a copy that is L_AT_LIGHT */
} l_late_plan_t;

/* Chooses the bare blocks of ao->f2, the allocation of f, and changes it so. keeps: the registers
 * (bit k: preg k) the function has to give back. Nothing is bare when no way to a return is. The
 * arrays live in arena a. G_OK, G_ERR_INVALID_ARG, G_ERR_NOMEM. */
[[nodiscard]] g_err l_late(m_mod *m, const m_func *f, m_alloc_out *ao, uint64_t keeps, g_arena *a);

/* For the frame passes: where the frame of f2 is made. *why is null, or how the marks of f2 cannot
 * be followed (a bare block that needs a frame, a framed one before a bare one). */
[[nodiscard]] g_err l_late_plan(const m_mod *m, const m_func *f2, uint64_t keeps, g_arena *a, l_late_plan_t *out,
                                const char **why);

/* Whether in, of f2, names a register of keeps: in a block that makes the frame, the first that does
 * comes after it. */
[[nodiscard]] bool l_late_names(const m_func *f2, const m_inst *in, uint64_t keeps);

#endif /* L_LATE_H */
