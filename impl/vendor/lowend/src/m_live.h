/* m_live.h - the linear order of an M-IR function's blocks, liveness and live intervals.
 *
 * Internal header; no target is named here (the target description says which instructions
 * branch and which call).
 *
 * Positions. Blocks are laid out in reverse postorder from the entry (blocks the entry
 * cannot reach come last, in number order). Each block has an entry slot, where its
 * parameters are defined, and then one slot per instruction. Slot s has four positions, in
 * the order an instruction reads and writes:
 *
 *   4s + 0  early uses are read        4s + 2  late uses are read
 *   4s + 1  early defs are written     4s + 3  late defs are written
 *
 * A value is live at a position when some path from there reaches a use of it before any
 * def of it: an interval is a set of half-open ranges [start, end) of positions, a def at p
 * starting one at p (a def never used still covers p) and a use at p ending one at p + 1. So
 * a use and a def of one instruction do not overlap unless the def is early and the use
 * late, and a value live out of a block reaches the block's end. Operands in a jump's block
 * operand are uses at the jump; a memory operand's registers are uses wherever it stands.
 * Physical register operands are not values here. Nothing here needs a vreg to be defined
 * once: one defined twice gets a range from each def.
 */
#ifndef M_LIVE_H
#define M_LIVE_H

#include "m_ir.h"

typedef struct {
    uint32_t start, end; /* [start, end) */
} m_range;

typedef struct {
    uint32_t norder;
    uint32_t *order;      /* the blocks in linear order */
    uint32_t *block_from; /* by block: its first position (its entry slot's) */
    uint32_t *block_to;   /* by block: the position after its last instruction's */
    uint32_t *inst_slot;  /* by instruction: its slot */
    uint32_t npos;        /* positions are below this */

    uint32_t nvregs;
    uint32_t *rfirst, *rcount; /* by vreg: its ranges, ranges[rfirst .. rfirst + rcount), ascending, apart */
    m_range *ranges;
    uint32_t *ufirst, *ucount; /* by vreg: the positions of its uses, ascending, one per operand */
    uint32_t *uses;
    bool *crosses_call; /* by vreg: live at a call's early def and late def positions */

    uint32_t words;              /* 64-bit words per block set */
    uint64_t *live_in, *live_out; /* by block: words-long sets of vregs */
} m_live;

static inline uint32_t m_pos(uint32_t slot, unsigned k) { return 4 * slot + k; }

/* Builds the order, liveness and intervals of f (whose module is m) in arena a. f should
 * pass the verifier; G_ERR_INVALID_ARG for a null argument, G_ERR_NOMEM when memory runs out. */
[[nodiscard]] g_err m_live_build(const m_mod *m, const m_func *f, g_arena *a, m_live *out);

/* Whether vreg v is live at position p. */
[[nodiscard]] bool m_live_at(const m_live *l, uint32_t v, uint32_t p);

/* Whether vreg v is in block b's live-in (or live-out) set. */
static inline bool m_live_in(const m_live *l, uint32_t b, uint32_t v) {
    return (l->live_in[(size_t)b * l->words + v / 64] >> (v % 64)) & 1;
}
static inline bool m_live_out(const m_live *l, uint32_t b, uint32_t v) {
    return (l->live_out[(size_t)b * l->words + v / 64] >> (v % 64)) & 1;
}

#endif /* M_LIVE_H */
