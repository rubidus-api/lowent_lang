/* o_import.h - the import library through which a Windows program finds the C library and kernel32.dll.
 *
 * Internal header. Windows programs name the functions they take from a DLL, and a linker learns
 * the names from an import library. lowend makes those of the C library itself - of the Universal CRT, which
 * Windows 10 and later have, and of the older msvcrt.dll - so that `lowend build` needs an assembler and a
 * linker and nothing else. The members are in the short form of the PE/COFF specification that GNU ld and lld
 * both read: one for each function, defining NAME (a jump) and __imp_NAME (its address), and three objects
 * that make up the DLL's entry.
 */
#ifndef O_IMPORT_H
#define O_IMPORT_H

#include "o_tool.h"

/* A DLL and the functions it gives. member names its parts in the library: 14 characters at most, another
 * for each DLL, and ending in .dll, or GNU ld does not put the parts of one DLL together in their order. */
typedef struct {
    const char *dll, *member;
    const char *const *names;
    size_t n;
} o_dll;

/* The C library a program built for Windows can use without more libraries: the Universal CRT, in several
 * DLLs, or the old one. */
extern const o_dll o_ucrt[];
extern const size_t o_ucrt_count;
extern const o_dll o_msvcrt;

/* The lowest DLL whose functions Microsoft promises: all that a program without a C library has. */
extern const o_dll o_kernel32;

/* The members of the import library of d, in the arena: d->n + 3 of them. */
[[nodiscard]] g_err o_import_members(const o_dll *d, g_arena *a, o_member **out);

#endif /* O_IMPORT_H */
