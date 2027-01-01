/* l_asm.c - see l_asm.h. */
#include "l_asm.h"

#include "l_a64.h"
#include "l_a64_frame.h"
#include "l_late.h"
#include "l_x64.h"
#include "l_x64_frame.h"
#include "m_alloc.h"
#include "m_check.h"
#include "t_a64.h"
#include "t_x64.h"

#include <string.h>

void l_block_order(const m_func *f, uint32_t *order) {
    uint32_t n = 0;
    order[n++] = f->entry;
    for (int cold = 0; cold < 2; cold++)
        for (uint32_t b = 0; b < f->blocks.len; b++)
            if (b != f->entry && m_func_block(f, b)->cold == (cold != 0)) order[n++] = b;
}

typedef struct {
    const l_backend *t;
    const g_mod *g;
    const m_mod *m;
    g_sink *o;
    const bool *exported; /* by G-IR symbol, or null: all */
    const char *why;
    uint32_t *fileno; /* by G-IR file: its number in .file, 0 while unused */
    uint32_t nfiles;
    bool *rec;        /* by M-IR symbol: a record some function refers to */
    bool pairs;       /* two instructions may be written as one */
} W;

static void refuse(W *w, const char *why) {
    if (!w->why) w->why = why;
}

static void put_hex(g_sink *o, unsigned v) {
    static const char hex[] = "0123456789abcdef";
    char b[4] = {'0', 'x', hex[(v >> 4) & 15], hex[v & 15]};
    g_putn(o, b, 4);
}

/* A string for .file, in the escapes both assemblers read alike. */
static void put_string(g_sink *o, const char *s) {
    g_put(o, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') {
            char b[2] = {'\\', (char)*p};
            g_putn(o, b, 2);
        } else if (*p < 0x20 || *p == 0x7f) {
            char b[4] = {'\\', (char)('0' + (*p >> 6)), (char)('0' + ((*p >> 3) & 7)), (char)('0' + (*p & 7))};
            g_putn(o, b, 4);
        } else {
            g_putn(o, (const char *)p, 1);
        }
    }
    g_put(o, "\"");
}

static void put_name(W *w, uint32_t s) {
    const g_syminfo *si = g_mod_sym(w->g, (g_sym){s});
    w->t->put_sym(w->o, si->name, si->len);
}

static unsigned log2u(uint32_t v) {
    unsigned k = 0;
    while (v > 1) v >>= 1, k++;
    return k;
}

static void put_bytes(g_sink *o, const unsigned char *b, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        g_put(o, k % 16 ? ", " : k ? "\n\t.byte " : "\t.byte ");
        put_hex(o, b[k]);
    }
    if (n) g_put(o, "\n");
}

/* The files the instructions' locations use, numbered in order of first use, and the trap
 * records they refer to. */
static void scan(W *w, const m_func *f) {
    for (uint32_t i = 0; i < f->insts.len; i++) {
        const m_inst *in = m_func_inst(f, i);
        if (in->loc != M_NONE && in->loc < w->g->locs.len) {
            const g_locinfo *li = g_vec_at(&w->g->locs, in->loc);
            if (li->file < w->g->files.len && w->fileno[li->file] == 0) w->fileno[li->file] = ++w->nfiles;
        }
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *x = m_func_opnd(f, in->ops + k);
            if (x->kind != M_OK_MEM || x->reg >= f->mems.len) continue;
            uint32_t sym = m_func_mem(f, x->reg)->sym;
            if (sym == M_NONE || sym >= w->m->syms.len) continue;
            const m_sym *ms = m_mod_symbol(w->m, sym);
            if (ms->local || (w->t->coff && ms->kind == M_SK_EXTERN)) w->rec[sym] = true;
            for (uint32_t d = 0; d < ms->ndist; d++) w->rec[ms->dist[d].to] = true; /* these have none of their own */
        }
    }
}

static void put_cfi(W *w, const m_func *f, const m_inst *in) {
    int64_t v[2] = {0, 0};
    for (uint32_t k = 0; k < in->nops && k < 2; k++) v[k] = m_func_opnd(f, in->ops + k)->imm;
    if (m_cfi_reg0(in->cc) && (v[0] < 0 || v[0] >= w->t->ngpr)) {
        refuse(w, "a frame note names a register that is not a general one");
        return;
    }
    switch ((m_cfi)in->cc) {
    case M_CFI_DEF_CFA:
        g_put(w->o, "\t.cfi_def_cfa ");
        g_put(w->o, w->t->gpr[v[0]]);
        g_put(w->o, ", ");
        g_put_i64(w->o, v[1]);
        break;
    case M_CFI_DEF_CFA_OFFSET:
        g_put(w->o, "\t.cfi_def_cfa_offset ");
        g_put_i64(w->o, v[0]);
        break;
    case M_CFI_DEF_CFA_REGISTER:
        g_put(w->o, "\t.cfi_def_cfa_register ");
        g_put(w->o, w->t->gpr[v[0]]);
        break;
    case M_CFI_OFFSET:
        g_put(w->o, "\t.cfi_offset ");
        g_put(w->o, w->t->gpr[v[0]]);
        g_put(w->o, ", ");
        g_put_i64(w->o, v[1]);
        break;
    case M_CFI_REMEMBER: g_put(w->o, "\t.cfi_remember_state"); break;
    case M_CFI_SEH_PUSH:
        g_put(w->o, "\t.seh_pushreg ");
        g_put(w->o, w->t->gpr[v[0]]);
        break;
    case M_CFI_SEH_ALLOC:
        g_put(w->o, "\t.seh_stackalloc ");
        g_put_i64(w->o, v[0]);
        break;
    case M_CFI_SEH_FRAME:
        g_put(w->o, "\t.seh_setframe ");
        g_put(w->o, w->t->gpr[v[0]]);
        g_put(w->o, ", 0");
        break;
    case M_CFI_SEH_END: g_put(w->o, "\t.seh_endprologue"); break;
    default: refuse(w, "a frame note of no known kind"); return;
    }
    g_put(w->o, "\n");
}

/* .globl NAME, for an exported symbol. */
static void put_globl(W *w, uint32_t s) {
    if (w->exported && !w->exported[s]) return;
    g_put(w->o, "\t.globl ");
    put_name(w, s);
    g_put(w->o, "\n");
}

static bool is_fallthrough_jmp(const m_target *t, const m_func *f, const m_inst *in, uint32_t next_b) {
    const m_instdesc *d = m_desc(t, in->op);
    if (next_b == M_NONE || !d || !(d->flags & M_IF_JUMP) || in->nops != 1) return false;
    const m_opnd *o = m_func_opnd(f, in->ops);
    return o->kind == M_OK_BLOCK && o->reg == next_b;
}

/* .type NAME,@what (and later .size), which ELF alone has; COFF says only what is a function. */
static void put_type(W *w, uint32_t s, bool func) {
    if (w->t->coff && !func) return;
    g_put(w->o, w->t->coff ? "\t.def " : "\t.type ");
    put_name(w, s);
    if (!w->t->coff) g_put(w->o, func ? ",@function\n" : ",@object\n");
    else g_put(w->o, !w->exported || w->exported[s] ? "; .scl 2; .type 32; .endef\n" : "; .scl 3; .type 32; .endef\n");
}

/* A debug section, and the place of a label in one, as the format has them. */
static void put_debug(W *w, const char *name) {
    g_put(w->o, "\t.section .debug_");
    g_put(w->o, name);
    g_put(w->o, w->t->coff ? ",\"dr\"\n" : ",\"\",@progbits\n");
}
static const char *debug_ref(const W *w) { return w->t->coff ? "\t.secrel32 " : "\t.4byte "; }

/* .Lfb7 and .Lfe7: where function 7 begins and ends, for the debug information. */
static void put_edge(W *w, const char *which, uint32_t s) {
    g_put(w->o, ".Lf");
    g_put(w->o, which);
    g_put_u64(w->o, s);
}

/* What a debugger needs to use the lines: the unit they belong to and its functions (DWARF 4).
 * Without it GNU as writes one of its own, with the working directory in it, and llvm-mc none.
 * The unit is as GNU as would describe it: assembly, since the front end's language is unknown. */
static void put_unit(W *w, const bool *dropped) {
    /* tag, whether it has children, then each attribute and its form */
    static const char abbrev[] = ".Labbrev:\n"
        "\t.byte 1, 0x11, 1, 0x10, 0x17, 0x11, 0x01, 0x12, 0x07, 0x03, 0x08, 0x25, 0x08, 0x13, 0x05, 0, 0\n" /* unit: lines, pcs, name, producer, language */
        "\t.byte 2, 0x2e, 0, 0x03, 0x08, 0x11, 0x01, 0x12, 0x07, 0, 0\n"                                     /* function: name, pcs */
        "\t.byte 3, 0x2e, 0, 0x03, 0x08, 0x3f, 0x19, 0x11, 0x01, 0x12, 0x07, 0, 0\n"                         /* a global one */
        "\t.byte 0\n";
    g_put(w->o, "\t.text\n.Ltext_end:\n");
    put_debug(w, "abbrev");
    g_put(w->o, abbrev);
    put_debug(w, "info");
    g_put(w->o, "\t.4byte .Linfo_end-.Linfo\n.Linfo:\n\t.2byte 4\n");
    g_put(w->o, debug_ref(w));
    g_put(w->o, ".Labbrev\n\t.byte 8\n\t.byte 1\n");
    g_put(w->o, debug_ref(w));
    g_put(w->o, ".Lline\n\t.8byte .Ltext\n\t.8byte .Ltext_end-.Ltext\n\t.asciz ");
    for (uint32_t k = 0; k < w->g->files.len; k++)
        if (w->fileno[k] == 1) put_string(w->o, *(const char *const *)g_vec_at(&w->g->files, k));
    g_put(w->o, "\n\t.asciz \"lowend\"\n\t.2byte 0x8001\n");
    for (uint32_t s = 0; s < w->g->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(w->g, (g_sym){s});
        if (si->kind != G_SK_FUNC || (dropped && dropped[s])) continue;
        g_put(w->o, !w->exported || w->exported[s] ? "\t.byte 3\n\t.asciz " : "\t.byte 2\n\t.asciz ");
        put_string(w->o, si->name);
        g_put(w->o, "\n\t.8byte ");
        put_edge(w, "b", s);
        g_put(w->o, "\n\t.8byte ");
        put_edge(w, "e", s);
        g_put(w->o, "-");
        put_edge(w, "b", s);
        g_put(w->o, "\n");
    }
    g_put(w->o, "\t.byte 0\n.Linfo_end:\n\n");
}

/* The source place of an instruction, null without one. */
static const g_locinfo *place_of(const W *w, const m_inst *in) {
    const g_locinfo *li = in->loc != M_NONE && in->loc < w->g->locs.len ? g_vec_at(&w->g->locs, in->loc) : nullptr;
    return li && li->file < w->g->files.len ? li : nullptr;
}

static void put_loc(W *w, uint32_t file, uint32_t line) {
    g_put(w->o, "\t.loc ");
    g_put_u64(w->o, file);
    g_put(w->o, " ");
    g_put_u64(w->o, line);
    g_put(w->o, "\n");
}

/* So many instructions stay below 32 KiB: none of them takes more than five of the machine's. */
enum { NEAR = 1600 };

/* The notes from block b's first up to an epilogue's: a frame made in it. *whole: all of it, with a register of
 * its own, not just what a call that does not come back needs. */
static bool makes_frame(const m_func *f, uint32_t b, bool *whole) {
    bool any = false;
    *whole = false;
    for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
        const m_inst *in = m_func_inst(f, i);
        if (in->op != M_OP_CFI) continue;
        if (in->cc == M_CFI_REMEMBER) break;
        any = true;
        *whole |= in->cc == M_CFI_DEF_CFA_REGISTER;
    }
    return any;
}

/* What the unwinder knows between two blocks of a function some of whose blocks are bare. The state
 * without a frame is kept under the others, so it can always be taken back. */
typedef enum { KNOWS_BARE, KNOWS_BODY, KNOWS_OTHER } knows;

static void put_knows(W *w, const m_func *f, knows now, knows want) {
    if (now == want) return;
    if (now != KNOWS_BARE) g_put(w->o, "\t.cfi_restore_state\n\t.cfi_remember_state\n");
    bool whole = false;
    for (uint32_t b = 0; want == KNOWS_BODY && b < f->blocks.len; b++) {
        if (!m_func_block(f, b)->bare || !makes_frame(f, b, &whole) || !whole) continue;
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (in->op != M_OP_CFI) continue;
            if (in->cc == M_CFI_REMEMBER) return;
            put_cfi(w, f, in);
        }
        return;
    }
}

static void put_func(W *w, uint32_t s, const m_func *f, uint32_t *order, const l_layout *lay) {
    g_put(w->o, "\t.text\n");
    g_put(w->o, w->t->align);
    put_globl(w, s);
    put_type(w, s, true);
    put_name(w, s);
    g_put(w->o, ":\n");
    if (w->nfiles) {
        put_edge(w, "b", s);
        g_put(w->o, ":\n");
    }
    if (w->t->coff) {
        g_put(w->o, "\t.seh_proc ");
        put_name(w, s);
        g_put(w->o, "\n");
    } else {
        g_put(w->o, "\t.cfi_startproc\n");
    }
    uint32_t nb = lay ? lay->n : f->blocks.len;
    if (lay) order = lay->order;
    else l_block_order(f, order);
    uint32_t last_file = 0, last_line = UINT32_MAX; /* none written yet in this function */
    bool placed = false; /* the entry has the first line, so that a debugger can stop at the function */
    for (uint32_t k = 0; w->nfiles && k < nb && !placed; k++)
        for (uint32_t i = m_func_block(f, order[k])->first; i != M_NONE && !placed; i = m_func_inst(f, i)->next) {
            const g_locinfo *li = place_of(w, m_func_inst(f, i));
            if ((placed = li != nullptr)) put_loc(w, w->fileno[li->file], li->line);
        }
    bool bares = false, notes = false, whole = false; /* bares: the notes say more than one frame */
    for (uint32_t k = 0; k < nb; k++) bares |= m_func_block(f, order[k])->bare, notes |= makes_frame(f, order[k], &whole);
    if (!notes) bares = false;
    if (bares) g_put(w->o, "\t.cfi_remember_state\n");
    knows now = KNOWS_BARE;
    for (uint32_t k = 0; k < nb && !w->why; k++) {
        uint32_t b = order[k];
        if (bares) {
            const knows want = m_func_block(f, b)->bare ? KNOWS_BARE : KNOWS_BODY;
            put_knows(w, f, now, want);
            now = !makes_frame(f, b, &whole) ? want : whole ? KNOWS_BODY : KNOWS_OTHER;
        }
        uint32_t next_b = (k + 1 < nb) ? order[k + 1] : M_NONE;
        const m_block *bk = m_func_block(f, b);
        w->t->label(w->o, s, b);
        g_put(w->o, ":\n");
        bool remember = false;
        for (uint32_t i = bk->first; i != M_NONE && !w->why; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (in->op == M_OP_ARGS) continue;
            if (in->op == M_OP_CFI) {
                remember |= in->cc == M_CFI_REMEMBER;
                put_cfi(w, f, in);
                continue;
            }
            if (l_noop_move(w->m->target, f, in) || is_fallthrough_jmp(w->m->target, f, in, next_b)) continue;
            /* the place of each instruction; one without a place gets line 0 (none), so that
             * it does not take the line of the code written before it */
            const g_locinfo *li = place_of(w, in);
            if (w->nfiles) {
                uint32_t fn = li ? w->fileno[li->file] : 1;
                uint32_t ln = li ? li->line : 0;
                if ((li || last_file != 0) && (fn != last_file || ln != last_line)) {
                    put_loc(w, fn, ln);
                    last_file = fn;
                    last_line = ln;
                }
            }
            g_put(w->o, "\t");
            const m_inst *after = w->pairs && in->next != M_NONE ? m_func_inst(f, in->next) : nullptr;
            bool one = false;
            if (after && after->op >= M_OP_TARGET && after->loc == in->loc) {
                if (w->t->pair_text(w->m, f, s, in, after, f->insts.len < NEAR, w->o, &one) != G_OK) refuse(w, "two instructions the target's text cannot spell as one");
                if (one) i = in->next;
            }
            if (!one && w->t->inst_text(w->m, f, s, in, w->o) != G_OK) refuse(w, "an instruction the target's text cannot spell");
            g_put(w->o, "\n");
        }
        if (remember) g_put(w->o, "\t.cfi_restore_state\n");
    }
    g_put(w->o, w->t->coff ? "\t.seh_endproc\n" : "\t.cfi_endproc\n");
    if (w->nfiles) {
        put_edge(w, "e", s);
        g_put(w->o, ":\n");
    }
    if (!w->t->coff) {
        g_put(w->o, "\t.size ");
        put_name(w, s);
        g_put(w->o, ", .-");
        put_name(w, s);
        g_put(w->o, "\n");
    }
    g_put(w->o, "\n");
}

/* Whether a symbol is a trap routine written in G-IR: what a trap calls, with the record's address. */
static bool takes_record(const g_mod *g, const g_syminfo *si) {
    if (si->kind != G_SK_FUNC || !si->exported) return false;
    const g_ftypeinfo *f = g_mod_ftypeinfo(g, (g_ftype){si->ftype});
    return f->nparams == 2 && f->nres == 1 && g_mod_ftype_param(g, f, 0) == G_TY_PTR && g_mod_ftype_param(g, f, 1) == G_TY_ST &&
           g_mod_ftype_result(g, f, 0) == G_TY_ST;
}

g_err l_asm(const l_backend *t, const g_mod *g, const m_mod *m, m_func *const *framed, const bool *exported,
            const l_layout *lay, const bool *dropped, uint32_t flags, g_arena *scratch, g_sink *out, const char **why) {
    if (t == nullptr || g == nullptr || m == nullptr || framed == nullptr || scratch == nullptr || out == nullptr || why == nullptr)
        return G_ERR_INVALID_ARG;
    *why = nullptr;
    W w = {.t = t, .g = g, .m = m, .o = out, .exported = exported, .pairs = t->pair_text && (flags & L_F_ISEL)};
    void *p;
    g_err e;
    if ((e = g_arena_alloc(scratch, ((size_t)g->files.len + 1) * sizeof(uint32_t), alignof(uint32_t), &p)) != G_OK) return e;
    w.fileno = p;
    memset(p, 0, ((size_t)g->files.len + 1) * sizeof(uint32_t));
    if ((e = g_arena_alloc(scratch, (size_t)m->syms.len + 1, 1, &p)) != G_OK) return e;
    w.rec = p;
    memset(p, 0, (size_t)m->syms.len + 1);
    uint32_t maxb = 1;
    static const char *const own[] = {L_TRAP_NAME, "memcpy", "memset"};
    for (uint32_t s = 0; s < g->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        if (!t->sym_ok(si->name, si->len))
            refuse(&w, "a name the GNU and LLVM assemblers would read apart, or as a local label (.L...)");
        for (unsigned k = 0; k < 3 && si->kind != G_SK_EXTERN; k++)
            if (si->len == strlen(own[k]) && memcmp(si->name, own[k], si->len) == 0 && !(k == 0 && takes_record(g, si)))
                refuse(&w, k ? "the module defines memcpy or memset, which the code it compiles to calls"
                             : "the module defines __lw_trap, which traps call, other than as `func @__lw_trap(%r: ptr, $s) -> (st) export`");
        if (si->kind != G_SK_FUNC || (dropped && dropped[s])) continue;
        if (!framed[s] || framed[s]->sym != s) {
            refuse(&w, "a function without a framed body (it was refused on the way)");
            continue;
        }
        scan(&w, framed[s]);
        if (framed[s]->blocks.len > maxb) maxb = framed[s]->blocks.len;
    }
    if (w.why) {
        *why = w.why;
        return G_OK;
    }
    if ((e = g_arena_alloc(scratch, (size_t)maxb * sizeof(uint32_t), alignof(uint32_t), &p)) != G_OK) return e;
    uint32_t *order = p;
    for (uint32_t n = 1; n <= w.nfiles; n++) /* the files, by number */
        for (uint32_t k = 0; k < g->files.len; k++)
            if (w.fileno[k] == n) {
                g_put(out, "\t.file ");
                g_put_u64(out, n);
                g_put(out, " ");
                put_string(out, *(const char *const *)g_vec_at(&g->files, k));
                g_put(out, "\n");
            }
    if (w.nfiles) {
        put_debug(&w, "line");
        g_put(out, ".Lline:\n\t.text\n.Ltext:\n");
    }
    for (uint32_t s = 0; s < g->syms.len && !w.why; s++)
        if (g_mod_sym(g, (g_sym){s})->kind == G_SK_FUNC && !(dropped && dropped[s])) put_func(&w, s, framed[s], order, lay ? &lay[s] : nullptr);
    for (uint32_t s = g->syms.len; s < m->syms.len; s++) {
        const m_sym *ms = m_mod_symbol(m, s);
        if (ms->len == strlen(L_CTX_SWAP) && memcmp(ms->name, L_CTX_SWAP, ms->len) == 0) g_put(out, l_context_text(t));
    }
    if (w.nfiles) put_unit(&w, dropped);
    for (uint32_t s = 0; s < g->syms.len; s++) { /* data: writable, global */
        const g_syminfo *si = g_mod_sym(g, (g_sym){s});
        if (si->kind != G_SK_DATA) continue;
        g_put(out, "\t.data\n\t.p2align ");
        g_put_u64(out, log2u(si->align));
        g_put(out, "\n");
        put_globl(&w, s);
        put_type(&w, s, false);
        put_name(&w, s);
        g_put(out, ":\n");
        put_bytes(out, si->bytes, si->nbytes);
        if (!t->coff) {
            g_put(out, "\t.size ");
            put_name(&w, s);
            g_put(out, ", ");
            g_put_u64(out, si->nbytes);
            g_put(out, "\n");
        }
        g_put(out, "\n");
    }
    for (uint32_t s = g->syms.len; s < m->syms.len; s++) { /* trap records, their reasons and names: read-only, local */
        const m_sym *ms = m_mod_symbol(m, s);
        if (!ms->local || !w.rec[s]) continue;
        g_put(out, t->coff ? "\t.section .rdata,\"dr\"\n\t.p2align " : "\t.section .rodata\n\t.p2align ");
        g_put_u64(out, log2u(ms->align));
        g_put(out, "\n");
        g_putn(out, ms->name, ms->len);
        g_put(out, ":\n");
        uint32_t from = 0;
        for (uint32_t d = 0; d < ms->ndist; d++) { /* within one section: the assembler knows them */
            const m_sym *to = m_mod_symbol(m, ms->dist[d].to);
            put_bytes(out, ms->bytes + from, ms->dist[d].at - from);
            g_put(out, "\t.long ");
            g_putn(out, to->name, to->len);
            g_put(out, " - ");
            g_putn(out, ms->name, ms->len);
            g_put(out, "\n");
            from = ms->dist[d].at + 4;
        }
        put_bytes(out, ms->bytes + from, ms->nbytes - from);
        g_put(out, "\n");
    }
    for (uint32_t s = 0; t->coff && s < m->syms.len; s++) { /* the addresses of externs the code takes */
        const m_sym *ms = m_mod_symbol(m, s);
        if (ms->local || !w.rec[s]) continue;
        g_put(out, "\t.section .rdata,\"dr\"\n\t.p2align 3\n" T_REF_PREFIX);
        g_put_u64(out, s);
        g_put(out, ":\n\t.quad ");
        t->put_sym(out, ms->name, ms->len);
        g_put(out, "\n\n");
    }
    if (!t->coff) g_put(out, "\t.section .note.GNU-stack,\"\",@progbits\n");
    *why = w.why;
    return g_sink_err(out);
}

g_err l_compile(const l_backend *t, const g_mod *g, m_mod *m, const bool *exported, uint32_t flags, g_arena *a,
                g_sink *out, const char **why, uint32_t *at_sym) {
    if (t == nullptr || g == nullptr || m == nullptr || a == nullptr || out == nullptr || why == nullptr || at_sym == nullptr)
        return G_ERR_INVALID_ARG;
    *why = nullptr;
    *at_sym = G_NONE;
    l_out lo;
    g_err e = l_lower(t->lowering(), g, m, exported, flags, a, &lo);
    if (e != G_OK) return e;
    if (lo.nrefused) {
        *why = lo.refused[0].why;
        *at_sym = lo.refused[0].sym;
        return G_OK;
    }
    void *p;
    if ((e = g_arena_alloc(a, ((size_t)g->syms.len + 1) * sizeof(m_func *), alignof(m_func *), &p)) != G_OK) return e;
    m_func **framed = p;
    l_layout *lay = nullptr;
    if (flags & L_F_LAYOUT) {
        if ((e = g_arena_alloc(a, ((size_t)g->syms.len + 1) * sizeof *lay, alignof(l_layout), &p)) != G_OK) return e;
        lay = p;
        memset(p, 0, ((size_t)g->syms.len + 1) * sizeof *lay);
    }
    for (uint32_t s = 0; s < g->syms.len; s++) {
        framed[s] = nullptr;
        if (!lo.funcs[s]) continue;
        *at_sym = s;
        m_alloc_out ao;
        l_frame_out fo;
        if ((e = m_verify_func(m, lo.funcs[s], false, nullptr, nullptr)) != G_OK) {
            if (e != G_ERR_VERIFY) return e;
            *why = "the lowered function breaks an M-IR rule (a fault of lowend)";
            return e;
        }
        if ((e = m_alloc_scan(m, lo.funcs[s], a, &ao)) != G_OK) return e;
        if (ao.refused) {
            *why = ao.refused;
            return G_OK;
        }
        const bool pn = lo.pn && lo.pn[s];
        if ((flags & L_F_ISEL) && t->keeps && (e = l_late(m, lo.funcs[s], &ao, t->keeps & ~(pn ? t->pn_free : 0), a)) != G_OK) return e;
        /* no allocation reaches the text unchecked */
        if ((e = m_check(m, lo.funcs[s], ao.f2, ao.origin, ao.param_loc, nullptr, nullptr)) != G_OK) {
            if (e != G_ERR_VERIFY) return e;
            *why = "the allocation checker refused the allocation (a fault of lowend)";
            return e;
        }
        uint32_t fflags = (pn ? L_F_PRESERVE_NONE : 0u) | (flags & L_F_ISEL);
        if ((e = t->frame(m, ao.f2, fflags, a, &fo)) != G_OK) return e;
        if (fo.refused) {
            *why = fo.refused;
            return G_OK;
        }
        framed[s] = fo.f3;
        if (lay && (e = l_layout_func(m, fo.f3, a, &lay[s])) != G_OK) return e;
    }
    *at_sym = G_NONE;
    return l_asm(t, g, m, framed, exported, lay, lo.dropped, flags, a, out, why);
}

/* ---- x86-64 ------------------------------------------------------------------------------ */

static const char *const x64_gpr[16] = {"%rax", "%rcx", "%rdx", "%rbx", "%rsp", "%rbp", "%rsi", "%rdi",
                                        "%r8",  "%r9",  "%r10", "%r11", "%r12", "%r13", "%r14", "%r15"};

const l_backend *l_x64w_backend(void) {
    static const l_backend t = {
        .target = t_x64w_target, .lowering = l_x64w_lowering, .frame = l_x64_frame_ex, .sym_ok = t_sym_ok,
        .put_sym = t_put_sym, .label = t_label, .inst_text = t_x64_inst_text, .gpr = x64_gpr, .ngpr = 16,
        .align = "\t.p2align 4, 0xcc\n", .coff = true,
    };
    return &t;
}

const l_backend *l_x64_backend(void) {
    static const l_backend t = {
        .target = t_x64_target, .lowering = l_x64_lowering, .frame = l_x64_frame_ex, .sym_ok = t_sym_ok,
        .put_sym = t_put_sym, .label = t_label, .inst_text = t_x64_inst_text, .gpr = x64_gpr, .ngpr = 16,
        .keeps = 1ull << T_RBX | L_X64_PN_FREE, .pn_free = L_X64_PN_FREE,
        .align = "\t.p2align 4, 0xcc\n", /* int3, not nops each assembler picks */
    };
    return &t;
}

/* ---- aarch64 ----------------------------------------------------------------------------- */

const l_backend *l_a64_backend(void) {
    static const char *const gpr[32] = {"x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",  "x8",  "x9",  "x10",
                                        "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21",
                                        "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x29", "x30", "sp"};
    static const l_backend t = {
        .target = t_a64_target, .lowering = l_a64_lowering, .frame = l_a64_frame, .sym_ok = t_sym_ok,
        .put_sym = t_a64_put_sym, .label = t_label, .inst_text = t_a64_inst_text, .pair_text = t_a64_pair_text, .gpr = gpr, .ngpr = 32,
        .keeps = 0x3ffull << 19, /* x19 to x28 */
        .align = "\t.p2align 4\n", /* both assemblers fill with nop here, whatever is asked */
    };
    return &t;
}
