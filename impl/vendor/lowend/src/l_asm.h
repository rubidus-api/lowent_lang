/* l_asm.h - a lowered, allocated and framed module as assembly text.
 *
 * Internal header. l_asm writes the text the GNU and the LLVM assembler both take, in
 * the directives they share: .text, .data, .section, .p2align, .globl, .type, .size, .byte,
 * .file, .loc and .cfi_*. The same module gives the same text, byte for byte, every time
 * and in every process: nothing of the host (time, path, address) goes in.
 *
 *   - Functions come in the order of their symbols, each aligned to 16 bytes, on x86-64
 *     with int3 between them (the assemblers' own nops differ), with its frame notes as
 *     .cfi_* directives that name registers (the assembler turns them into DWARF numbers).
 *     Its blocks come as l_block_order puts them: the cold ones (a trap's call) last;
 *     with L_F_LAYOUT, as l_layout_func does.
 *   - Data symbols are writable, in .data; the trap records lowering made are read-only
 *     and local, in .rodata, and only those a function refers to are written.
 *   - Which functions and data are global, the caller says (all of them by default); the
 *     others stay local to the object.
 *   - A module that uses newctx or swapctx brings the routines they call, local to it (l_context.c).
 *   - A source location becomes .loc; the files used are numbered 1, 2, ... in the order
 *     they are first used.
 *   - Within the module, calls and addresses are pc-relative; an extern's address is loaded
 *     from the GOT, so the code links into a PIE.
 *
 * What it cannot write it refuses with a reason, and the text written so far is not to be
 * used: a function without a framed body, a name the two assemblers would read apart, with
 * an @, or as a local label (sym_ok), a module that defines memcpy or memset, or __lw_trap as
 * anything but the exported function traps call (its calls would reach that definition), an instruction the target's text cannot spell.
 */
#ifndef L_ASM_H
#define L_ASM_H

#include "g_ir.h"
#include "l_common.h"
#include "l_layout.h"
#include "m_ir.h"

/* What the text of a target needs. */
typedef struct {
    const m_target *(*target)(void);
    const l_lowering *(*lowering)(void);
    g_err (*frame)(m_mod *m, const m_func *f2, uint32_t flags, g_arena *a, l_frame_out *out);
    bool (*sym_ok)(const char *name, uint32_t len);             /* a name both assemblers read alike */
    void (*put_sym)(g_sink *out, const char *name, uint32_t len);
    void (*label)(g_sink *out, uint32_t fidx, uint32_t block);
    g_err (*inst_text)(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *in, g_sink *out);
    /* two instructions that follow each other written as one, when *one says so; null for a target without
     * such. near: the function is too short for any of its branches to go 32 KiB */
    g_err (*pair_text)(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *a, const m_inst *b, bool near, g_sink *out, bool *one);
    const char *const *gpr; /* the registers frame notes name, by number */
    int64_t ngpr;
    uint64_t keeps, pn_free; /* the registers a function gives back as they were; those of them an internal
                              * callee need not (L_F_PRESERVE_NONE); no keeps: every frame is made at the top */
    const char *align;      /* the line that aligns a function */
    bool coff;              /* the object is COFF: its directives, .seh_* notes, and a word for the
                             * address of each extern the code takes (T_REF_PREFIX) */
} l_backend;

const l_backend *l_x64_backend(void);
const l_backend *l_x64w_backend(void); /* x86-64 Windows, for the GNU and LLVM tools */
const l_backend *l_a64_backend(void);

const char *l_context_text(const l_backend *t); /* the routines newctx and swapctx call */

/* The order in which f's blocks are written into order[0 .. f->blocks.len): the entry first,
 * then every other block that is not cold, by number, then the cold ones, by number. The
 * frame notes hold in this order. */
void l_block_order(const m_func *f, uint32_t *order);

/* Writes module g, lowered into m, with framed[s] the framed body of each function symbol s
 * of g (the frame pass's f3), to out. exported (by symbol of g, or null for all) says which
 * functions and data are global; the others stay local to the object. *why is null when the
 * text is whole, else the reason for refusing it (and G_OK is still returned); scratch is
 * for its tables. The blocks go as lay[s] puts them (l_layout_func; null: as l_block_order
 * does), and the functions s with dropped[s] (null: none), which have no framed body, are left
 * out. With L_F_ISEL in flags the target may write two instructions as one (pair_text). G_ERR_NOMEM when memory runs out, G_ERR_INVALID_ARG for a null argument. */
[[nodiscard]] g_err l_asm(const l_backend *t, const g_mod *g, const m_mod *m, m_func *const *framed, const bool *exported,
                          const l_layout *lay, const bool *dropped, uint32_t flags, g_arena *scratch, g_sink *out, const char **why);

/* The whole way from G-IR to text: lowers g into m (made by the caller for t->target()),
 * and for each function verifies the M-IR, allocates it (linear scan),
 * checks the allocation with m_check (no allocation reaches the text unchecked), frames it,
 * then writes the module with l_asm. *why is null when the text is whole, else why not,
 * with *at_sym the function concerned (G_NONE when it is the module). When one of lowend's own
 * checks refuses what lowend made, *why says so and the answer is G_ERR_VERIFY. */
[[nodiscard]] g_err l_compile(const l_backend *t, const g_mod *g, m_mod *m, const bool *exported, uint32_t flags,
                              g_arena *a, g_sink *out, const char **why, uint32_t *at_sym);

#endif /* L_ASM_H */
