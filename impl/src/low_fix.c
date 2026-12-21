// low_fix.c — RFC-0179 non-overlapping `certain` edit application engine.
#include "low_fix.h"
#include "low_fmt.h"
#include "low_mem.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    size_t      from_off;
    size_t      to_off;
    const char *text;
    size_t      text_len;
    const char *code;
    proven_u32  fl, fc, tl, tc;
    bool        overlap;
} fix_cand_t;

bool low_fix_linecol_to_off(const char *src, size_t len,
                            proven_u32 line, proven_u32 col,
                            size_t *out_off) {
    if (!out_off || line == 0 || col == 0) return false;
    if (!src && len > 0) return false;
    proven_u32 cur_line = 1;
    proven_u32 cur_col = 1;
    for (size_t i = 0; i <= len; i++) {
        if (cur_line == line && cur_col == col) {
            *out_off = i;
            return true;
        }
        if (i == len) break;
        if (src[i] == '\n') {
            if (cur_line == line) return false;
            cur_line++;
            cur_col = 1;
        } else {
            cur_col++;
        }
    }
    return false;
}

static int cand_cmp(const void *pa, const void *pb) {
    const fix_cand_t *a = (const fix_cand_t *)pa;
    const fix_cand_t *b = (const fix_cand_t *)pb;
    if (a->from_off != b->from_off) return a->from_off < b->from_off ? -1 : 1;
    if (a->to_off != b->to_off) return a->to_off < b->to_off ? -1 : 1;
    return 0;
}

static bool cands_overlap(const fix_cand_t *a, const fix_cand_t *b) {
    bool a_ins = (a->from_off == a->to_off);
    bool b_ins = (b->from_off == b->to_off);
    if (!a_ins && !b_ins) return a->from_off < b->to_off && b->from_off < a->to_off;
    if (a_ins && b_ins)   return a->from_off == b->from_off;
    if (a_ins)            return b->from_off < a->from_off && a->from_off < b->to_off;
    return a->from_off < b->from_off && b->from_off < a->to_off;
}

static void write_escaped(low_out_t *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\')      low_puts(out, "\\\\");
        else if (c == '"')  low_puts(out, "\\\"");
        else if (c == '\n') low_puts(out, "\\n");
        else if (c == '\r') low_puts(out, "\\r");
        else if (c == '\t') low_puts(out, "\\t");
        else                low_putc(out, c);
    }
}

low_fix_result_t low_fix_apply(const char *src, size_t len,
                               const low_diag_t *diags, size_t ndiags,
                               const char *target_file,
                               bool dry_run,
                               low_out_t *report) {
    low_fix_result_t res = { 0 };
    if (!diags || ndiags == 0) return res;

    fix_cand_t *cands = (fix_cand_t *)low_alloc(sizeof(fix_cand_t) * ndiags);
    if (!cands) { res.oom = true; return res; }
    size_t nc = 0;

    for (size_t i = 0; i < ndiags; i++) {
        const low_diag_t *d = &diags[i];
        if (d->edit.cert == LOW_EDIT_NONE) continue;
        if (d->file && target_file && strcmp(d->file, target_file) != 0) continue;
        if (d->edit.cert == LOW_EDIT_GUESS) {
            res.skipped_guess++;
            continue;
        }
        if (d->edit.cert != LOW_EDIT_CERTAIN) continue;

        size_t fo = 0, to = 0;
        if (!low_fix_linecol_to_off(src, len, d->edit.from_line, d->edit.from_col, &fo) ||
            !low_fix_linecol_to_off(src, len, d->edit.to_line, d->edit.to_col, &to) ||
            fo > to) {
            continue;
        }
        size_t tlen = strlen(d->edit.text);

        // Deduplicate exact identical edits.
        bool dup = false;
        for (size_t j = 0; j < nc; j++) {
            if (cands[j].from_off == fo && cands[j].to_off == to &&
                cands[j].text_len == tlen &&
                (tlen == 0 || memcmp(cands[j].text, d->edit.text, tlen) == 0)) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        cands[nc++] = (fix_cand_t){
            .from_off = fo,
            .to_off   = to,
            .text     = d->edit.text,
            .text_len = tlen,
            .code     = d->code ? d->code : "",
            .fl       = d->edit.from_line,
            .fc       = d->edit.from_col,
            .tl       = d->edit.to_line,
            .tc       = d->edit.to_col,
            .overlap  = false,
        };
    }

    if (nc == 0) {
        low_free(cands);
        return res;
    }

    qsort(cands, nc, sizeof(fix_cand_t), cand_cmp);

    // Refuse BOTH edits whenever any two edits overlap (RFC-0179 §6.2).
    for (size_t i = 0; i < nc; i++) {
        for (size_t j = i + 1; j < nc; j++) {
            if (cands_overlap(&cands[i], &cands[j])) {
                cands[i].overlap = true;
                cands[j].overlap = true;
            }
        }
    }

    const char *label = target_file ? target_file : "<source>";
    size_t delta_add = 0, delta_sub = 0;
    for (size_t i = 0; i < nc; i++) {
        if (cands[i].overlap) {
            res.skipped_overlap++;
            if (report) {
                low_fpf(report, "fix: skipped overlapping edit {}:{}:{}-{}:{} [{}]\n",
                        proven_arg_cstr(label),
                        PROVEN_ARG((unsigned)cands[i].fl), PROVEN_ARG((unsigned)cands[i].fc),
                        PROVEN_ARG((unsigned)cands[i].tl), PROVEN_ARG((unsigned)cands[i].tc),
                        proven_arg_cstr(cands[i].code));
            }
            continue;
        }
        res.applied++;
        delta_add += cands[i].text_len;
        delta_sub += cands[i].to_off - cands[i].from_off;
        if (report && dry_run) {
            low_fpf(report, "fix (dry-run): {}:{}:{}-{}:{} [{}] -> \"",
                    proven_arg_cstr(label),
                    PROVEN_ARG((unsigned)cands[i].fl), PROVEN_ARG((unsigned)cands[i].fc),
                    PROVEN_ARG((unsigned)cands[i].tl), PROVEN_ARG((unsigned)cands[i].tc),
                    proven_arg_cstr(cands[i].code));
            write_escaped(report, cands[i].text, cands[i].text_len);
            low_puts(report, "\"\n");
        }
    }

    if (dry_run || res.applied == 0) {
        low_free(cands);
        return res;
    }

    size_t new_len = len - delta_sub + delta_add;
    char *out = (char *)low_alloc(new_len + 1);
    if (!out) {
        low_free(cands);
        res.applied = 0;
        res.oom = true;
        return res;
    }

    // Build output in a single pass from strictly sorted disjoint spans.
    size_t src_pos = 0, dst_pos = 0;
    for (size_t i = 0; i < nc; i++) {
        if (cands[i].overlap) continue;
        size_t gap = cands[i].from_off - src_pos;
        if (gap > 0) {
            memcpy(out + dst_pos, src + src_pos, gap);
            dst_pos += gap;
        }
        if (cands[i].text_len > 0) {
            memcpy(out + dst_pos, cands[i].text, cands[i].text_len);
            dst_pos += cands[i].text_len;
        }
        src_pos = cands[i].to_off;
    }
    if (src_pos < len) {
        memcpy(out + dst_pos, src + src_pos, len - src_pos);
        dst_pos += len - src_pos;
    }
    out[dst_pos] = '\0';

    low_free(cands);
    res.out = out;
    res.out_len = dst_pos;
    return res;
}
