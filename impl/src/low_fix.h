// low_fix.h — apply non-overlapping `certain` diagnostic edits (RFC-0179).
#ifndef LOW_FIX_H
#define LOW_FIX_H

#include <stdbool.h>
#include <stddef.h>
#include "low_diag.h"
#include "low_out.h"

typedef struct {
    char  *out;             // heap buffer (free with low_free) when applied > 0 && !dry_run
    size_t out_len;         // byte length (excluding NUL)
    size_t applied;         // number of non-overlapping certain edits (counted in dry_run too)
    size_t skipped_overlap; // number of certain edits refused because of overlap
    size_t skipped_guess;   // number of guess edits ignored
    bool   oom;
} low_fix_result_t;

// Convert 1-based (line, col) byte coordinates to a 0-based byte offset in [0, len].
// Allows exact EOF position (last_line, last_col) where col == line_len + 1.
bool low_fix_linecol_to_off(const char *src, size_t len,
                            proven_u32 line, proven_u32 col,
                            size_t *out_off);

// Collect and apply non-overlapping LOW_EDIT_CERTAIN edits belonging to target_file.
// Never applies LOW_EDIT_GUESS. If any two edits overlap, skips BOTH.
low_fix_result_t low_fix_apply(const char *src, size_t len,
                               const low_diag_t *diags, size_t ndiags,
                               const char *target_file,
                               bool dry_run,
                               low_out_t *report);

#endif // LOW_FIX_H
