/* o_import.c - see o_import.h. */
#include "o_import.h"

#include <string.h>

/* The old library, msvcrt.dll: C89 without the few a compiler must know of (setjmp), what x86-64 adds for
 * float, and the system calls of the DLL's own names. The msvcrt.dll of every x86-64 Windows exports them all. */
static const char *const msvcrt_names[] = {
    "__getmainargs", "__iob_func", "_atoi64", "_cexit", "_close", "_errno", "_exit", "_fileno", "_isatty", "_lseek", "_lseeki64",
    "_open", "_read", "_setmode", "_snprintf", "_strdup", "_stricmp", "_strnicmp", "_strtoi64", "_strtoui64", "_unlink", "_vsnprintf", "_write",
    "abort", "abs", "acos", "acosf", "asctime", "asin", "asinf", "atan", "atan2", "atan2f", "atanf", "atof", "atoi", "atol",
    "bsearch", "calloc", "ceil", "ceilf", "clearerr", "clock", "cos", "cosf", "cosh", "coshf", "div", "exit", "exp", "expf",
    "fabs", "fclose", "feof", "ferror", "fflush", "fgetc", "fgetpos", "fgets", "floor", "floorf", "fmod", "fmodf", "fopen",
    "fprintf", "fputc", "fputs", "fread", "free", "freopen", "frexp", "fscanf", "fseek", "fsetpos", "ftell", "fwrite", "getc",
    "getchar", "getenv", "isalnum", "isalpha", "iscntrl", "isdigit", "isgraph", "islower", "isprint", "ispunct", "isspace",
    "isupper", "isxdigit", "labs", "ldexp", "ldiv", "localeconv", "log", "log10", "log10f", "logf", "longjmp", "malloc", "mblen",
    "mbstowcs", "mbtowc", "memchr", "memcmp", "memcpy", "memmove", "memset", "modf", "modff", "perror", "pow", "powf", "printf",
    "putc", "putchar", "puts", "qsort", "raise", "rand", "realloc", "remove", "rename", "rewind", "scanf", "setbuf", "setlocale",
    "setvbuf", "signal", "sin", "sinf", "sinh", "sinhf", "sprintf", "sqrt", "sqrtf", "srand", "sscanf", "strcat", "strchr",
    "strcmp", "strcoll", "strcpy", "strcspn", "strerror", "strftime", "strlen", "strncat", "strncmp", "strncpy", "strpbrk",
    "strrchr", "strspn", "strstr", "strtod", "strtok", "strtol", "strtoul", "strxfrm", "system", "tan", "tanf", "tanh", "tanhf",
    "tmpfile", "tmpnam", "tolower", "toupper", "ungetc", "vfprintf", "vprintf", "vsprintf", "wcstombs", "wctomb",
};
const o_dll o_msvcrt = {"msvcrt.dll", "msvcrt.dll", msvcrt_names, sizeof msvcrt_names / sizeof msvcrt_names[0]};

/* The Universal CRT, by the DLL names Microsoft promises: what is above but for the printf family, which
 * src/rt/stdio_x86-64-windows.s makes from __stdio_common_*, the functions of C99, and what the headers of the
 * library turn C's names into. longjmp, memcpy and the like are in "private" there; Windows 10 and later have it. */
static const char *const u_convert[] = {
    "_atoi64", "_strtoi64", "_strtoui64", "atof", "atoi", "atol", "atoll", "mbstowcs", "mbtowc", "strtod", "strtof", "strtoimax",
    "strtol", "strtoll", "strtoul", "strtoull", "strtoumax", "wcstombs", "wctomb",
};
static const char *const u_environment[] = {
    "_putenv", "getenv",
};
static const char *const u_filesystem[] = {
    "_access", "_unlink", "remove", "rename",
};
static const char *const u_heap[] = {
    "_aligned_free", "_aligned_malloc", "_msize", "calloc", "free", "malloc", "realloc",
};
static const char *const u_locale[] = {
    "localeconv", "setlocale",
};
static const char *const u_math[] = {
    "_fdopen", "_fpclass", "acos", "acosf", "acosh", "acoshf", "asin", "asinf", "asinh", "asinhf", "atan", "atan2", "atan2f", "atanf",
    "atanh", "atanhf", "cbrt", "cbrtf", "ceil", "ceilf", "copysign", "copysignf", "cos", "cosf", "cosh", "coshf", "erf", "erfc",
    "erfcf", "erff", "exp", "exp2", "exp2f", "expf", "expm1", "expm1f", "fabs", "fdim", "fdimf", "floor", "floorf", "fma", "fmaf",
    "fmax", "fmaxf", "fmin", "fminf", "fmod", "fmodf", "frexp", "hypot", "ilogb", "ilogbf", "ldexp", "llrint", "llrintf", "llround",
    "llroundf", "log", "log10", "log10f", "log1p", "log1pf", "log2", "log2f", "logb", "logbf", "logf", "lrint", "lrintf", "lround",
    "lroundf", "modf", "modff", "nan", "nanf", "nearbyint", "nearbyintf", "nextafter", "nextafterf", "pow", "powf", "remainder",
    "remainderf", "remquo", "remquof", "rint", "rintf", "round", "roundf", "scalbln", "scalblnf", "scalbn", "scalbnf", "sin", "sinf",
    "sinh", "sinhf", "sqrt", "sqrtf", "tan", "tanf", "tanh", "tanhf", "tgamma", "tgammaf", "trunc", "truncf",
};
static const char *const u_private[] = {
    "longjmp", "memchr", "memcmp", "memcpy", "memmove", "strchr", "strrchr", "strstr",
};
static const char *const u_runtime[] = {
    "_Exit", "__p___argc", "__p___argv", "_beginthreadex", "_cexit", "_configure_narrow_argv", "_crt_atexit", "_endthreadex", "_errno",
    "_exit", "_initialize_narrow_environment", "_set_app_type", "_wassert", "abort", "exit", "perror", "raise", "signal", "strerror",
    "system",
};
static const char *const u_stdio[] = {
    "__acrt_iob_func", "__stdio_common_vfprintf", "__stdio_common_vfscanf", "__stdio_common_vsprintf", "__stdio_common_vsscanf",
    "_close", "_dup", "_dup2", "_fileno", "_fseeki64", "_ftelli64", "_get_osfhandle", "_isatty", "_lseek", "_lseeki64", "_open",
    "_read", "_setmode", "_write", "clearerr", "fclose", "feof", "ferror", "fflush", "fgetc", "fgetpos", "fgets", "fopen", "fputc",
    "fputs", "fread", "freopen", "fseek", "fsetpos", "ftell", "fwrite", "getc", "getchar", "putc", "putchar", "puts", "rewind",
    "setbuf", "setvbuf", "tmpfile", "tmpnam", "ungetc",
};
static const char *const u_string[] = {
    "_strdup", "_stricmp", "_strnicmp", "isalnum", "isalpha", "isblank", "iscntrl", "isdigit", "isgraph", "islower", "isprint",
    "ispunct", "isspace", "isupper", "isxdigit", "mblen", "memset", "strcat", "strcat_s", "strcmp", "strcoll", "strcpy", "strcpy_s",
    "strcspn", "strlen", "strncat", "strncmp", "strncpy", "strpbrk", "strspn", "strtok", "strxfrm", "tolower", "toupper",
};
static const char *const u_time[] = {
    "_ctime64", "_difftime64", "_gmtime64", "_localtime64", "_mktime64", "_time64", "asctime", "clock", "strftime",
};
static const char *const u_utility[] = {
    "abs", "bsearch", "div", "imaxabs", "imaxdiv", "labs", "ldiv", "llabs", "lldiv", "qsort", "rand", "srand",
};

#define DLL(x, member) {"api-ms-win-crt-" #x "-l1-1-0.dll", member ".dll", u_##x, sizeof u_##x / sizeof u_##x[0]}
const o_dll o_ucrt[] = {
    DLL(convert, "convert"),
    DLL(environment, "environ"),
    DLL(filesystem, "filesystem"),
    DLL(heap, "heap"),
    DLL(locale, "locale"),
    DLL(math, "math"),
    DLL(private, "private"),
    DLL(runtime, "runtime"),
    DLL(stdio, "stdio"),
    DLL(string, "string"),
    DLL(time, "time"),
    DLL(utility, "utility"),
};
const size_t o_ucrt_count = sizeof o_ucrt / sizeof o_ucrt[0];
#undef DLL

/* What Windows itself gives a program: files, memory, processes, threads and what they wait on, the console, time.
 * Of the functions that come in two spellings only those of UTF-16. */
static const char *const kernel32_names[] = {
    "AcquireSRWLockExclusive", "AcquireSRWLockShared", "AddVectoredExceptionHandler", "AllocConsole", "AttachConsole", "CancelIoEx",
    "CloseHandle", "CompareFileTime", "ConnectNamedPipe", "CopyFileW", "CreateDirectoryW", "CreateEventW", "CreateFileMappingW",
    "CreateFileW", "CreateHardLinkW", "CreateIoCompletionPort", "CreateMutexW", "CreateNamedPipeW", "CreatePipe", "CreateProcessW",
    "CreateSemaphoreW", "CreateSymbolicLinkW", "CreateThread", "CreateWaitableTimerW", "DeleteCriticalSection", "DeleteFileW",
    "DeviceIoControl", "DisconnectNamedPipe", "DuplicateHandle", "EnterCriticalSection", "ExitProcess", "ExitThread",
    "ExpandEnvironmentStringsW", "FileTimeToSystemTime", "FillConsoleOutputCharacterW", "FindClose", "FindFirstFileW",
    "FindNextFileW", "FlushFileBuffers", "FlushInstructionCache", "FlushViewOfFile", "FormatMessageW", "FreeConsole",
    "FreeEnvironmentStringsW", "FreeLibrary", "GetACP", "GetCommandLineW", "GetConsoleCP", "GetConsoleMode", "GetConsoleOutputCP",
    "GetConsoleScreenBufferInfo", "GetCurrentDirectoryW", "GetCurrentProcess", "GetCurrentProcessId", "GetCurrentThread",
    "GetCurrentThreadId", "GetEnvironmentStringsW", "GetEnvironmentVariableW", "GetExitCodeProcess", "GetExitCodeThread",
    "GetFileAttributesExW", "GetFileAttributesW", "GetFileInformationByHandle", "GetFileInformationByHandleEx", "GetFileSizeEx",
    "GetFileTime", "GetFileType", "GetFinalPathNameByHandleW", "GetFullPathNameW", "GetLastError", "GetLocalTime",
    "GetLogicalDrives", "GetModuleFileNameW", "GetModuleHandleExW", "GetModuleHandleW", "GetNativeSystemInfo",
    "GetNumberOfConsoleInputEvents", "GetOverlappedResult", "GetProcAddress", "GetProcessHeap", "GetProcessTimes",
    "GetQueuedCompletionStatus", "GetStartupInfoW", "GetStdHandle", "GetSystemDirectoryW", "GetSystemInfo", "GetSystemTime",
    "GetSystemTimeAsFileTime", "GetSystemTimePreciseAsFileTime", "GetTempFileNameW", "GetTempPathW", "GetThreadTimes",
    "GetTickCount64", "GetTimeZoneInformation", "GetVersionExW", "GlobalMemoryStatusEx", "HeapAlloc", "HeapCreate", "HeapDestroy",
    "HeapFree", "HeapReAlloc", "HeapSize", "InitOnceExecuteOnce", "InitializeConditionVariable", "InitializeCriticalSection",
    "InitializeSRWLock", "IsDebuggerPresent", "IsProcessorFeaturePresent", "LeaveCriticalSection", "LoadLibraryExW", "LoadLibraryW",
    "LocalFree", "LockFileEx", "MapViewOfFile", "MoveFileExW", "MultiByteToWideChar", "OpenProcess", "OutputDebugStringA",
    "OutputDebugStringW", "PostQueuedCompletionStatus", "QueryPerformanceCounter", "QueryPerformanceFrequency", "QueueUserAPC",
    "RaiseException", "ReadConsoleInputW", "ReadConsoleW", "ReadDirectoryChangesW", "ReadFile", "ReleaseMutex",
    "ReleaseSRWLockExclusive", "ReleaseSRWLockShared", "ReleaseSemaphore", "RemoveDirectoryW", "RemoveVectoredExceptionHandler",
    "ResetEvent", "ResumeThread", "SetConsoleCP", "SetConsoleCtrlHandler", "SetConsoleCursorPosition", "SetConsoleMode",
    "SetConsoleOutputCP", "SetConsoleTextAttribute", "SetCurrentDirectoryW", "SetEndOfFile", "SetEnvironmentVariableW",
    "SetErrorMode", "SetEvent", "SetFileAttributesW", "SetFileInformationByHandle", "SetFilePointerEx", "SetFileTime",
    "SetHandleInformation", "SetLastError", "SetStdHandle", "SetThreadPriority", "SetUnhandledExceptionFilter", "SetWaitableTimer",
    "Sleep", "SleepConditionVariableSRW", "SleepEx", "SuspendThread", "SwitchToThread", "SystemTimeToFileTime", "TerminateProcess",
    "TlsAlloc", "TlsFree", "TlsGetValue", "TlsSetValue", "TryAcquireSRWLockExclusive", "TryAcquireSRWLockShared",
    "TryEnterCriticalSection", "UnlockFileEx", "UnmapViewOfFile", "VirtualAlloc", "VirtualFree", "VirtualLock", "VirtualProtect",
    "VirtualQuery", "VirtualUnlock", "WaitForMultipleObjects", "WaitForSingleObject", "WaitForSingleObjectEx",
    "WakeAllConditionVariable", "WakeConditionVariable", "WideCharToMultiByte", "WriteConsoleW", "WriteFile",
};
const o_dll o_kernel32 = {"KERNEL32.dll", "kernel32.dll", kernel32_names, sizeof kernel32_names / sizeof kernel32_names[0]};

/* ---- a small COFF object ------------------------------------------------------------------- */

enum { FILE_HEAD = 20, SECTION_HEAD = 40, RELOC = 10, SYMBOL = 18, AMD64 = 0x8664, ADDR32NB = 3 };
enum { EXTERNAL = 2, STATIC = 3, SECTION = 104 }; /* storage classes */

typedef struct {
    const char *name;
    const void *bytes; /* null: zeros */
    uint32_t size, align;
} sect;
typedef struct {
    const char *name;
    uint8_t section; /* from 1; 0: elsewhere */
    uint8_t cls;
} symb;
typedef struct {
    uint32_t at, sym; /* of the first section */
} reloc;

static char *le(char *o, uint32_t v, unsigned n) {
    for (unsigned k = 0; k < n; k++) *o++ = (char)(v >> (8 * k) & 0xff);
    return o;
}

static uint32_t log2_of(uint32_t v) {
    uint32_t k = 0;
    while (v > 1) v >>= 1, k++;
    return k;
}

static g_err coff(const sect *s, uint32_t ns, const reloc *r, uint32_t nr, const symb *y, uint32_t ny, g_arena *a, o_member *m) {
    uint32_t at = FILE_HEAD + ns * SECTION_HEAD, strings = 4;
    uint32_t total = at + nr * RELOC + ny * SYMBOL;
    for (uint32_t k = 0; k < ns; k++) total += s[k].size;
    for (uint32_t k = 0; k < ny; k++) strings += strlen(y[k].name) > 8 ? (uint32_t)strlen(y[k].name) + 1 : 0;
    void *p;
    g_err e = g_arena_alloc(a, total + strings, 1, &p);
    if (e != G_OK) return e;
    memset(p, 0, total + strings);
    char *base = p, *o = base;
    o = le(le(le(o, AMD64, 2), ns, 2), 0, 4);
    o = le(le(le(le(o, total - ny * SYMBOL, 4), ny, 4), 0, 2), 0, 2);
    for (uint32_t k = 0; k < ns; k++) {
        uint32_t rel = k == 0 ? nr : 0;
        memcpy(o, s[k].name, strlen(s[k].name)); /* 8 at most, as all are here */
        o = le(le(le(o + 16, s[k].size, 4), at, 4), rel ? at + s[k].size : 0, 4);
        o = le(le(le(o, 0, 4), rel, 2), 0, 2);
        o = le(o, 0xc0000040u | (log2_of(s[k].align) + 1) << 20, 4); /* data, read and written */
        if (s[k].bytes) memcpy(base + at, s[k].bytes, s[k].size);
        at += s[k].size;
        for (uint32_t i = 0; i < rel; i++, at += RELOC) (void)le(le(le(base + at, r[i].at, 4), r[i].sym, 4), ADDR32NB, 2);
    }
    char *names = base + total;
    uint32_t off = 4;
    for (uint32_t k = 0; k < ny; k++, at += SYMBOL) {
        size_t len = strlen(y[k].name);
        if (len > 8) {
            (void)le(base + at + 4, off, 4);
            memcpy(names + off, y[k].name, len + 1);
            off += (uint32_t)len + 1;
        } else {
            memcpy(base + at, y[k].name, len);
        }
        (void)le(le(le(le(base + at + 12, y[k].section, 2), 0, 2), y[k].cls, 1), 0, 1);
    }
    (void)le(names, off, 4);
    m->bytes = base;
    m->len = total + strings;
    return G_OK;
}

static g_err joined(g_arena *a, const char *x, const char *y, size_t ny, const char *z, const char **out) {
    size_t nx = strlen(x), nz = strlen(z);
    void *p;
    g_err e = g_arena_alloc(a, nx + ny + nz + 1, 1, &p);
    if (e != G_OK) return e;
    char *s = p;
    memcpy(s, x, nx), memcpy(s + nx, y, ny), memcpy(s + nx + ny, z, nz + 1);
    *out = s;
    return G_OK;
}

/* ---- the members --------------------------------------------------------------------------- */

/* One function, in the short form: a head and two names. */
static g_err one(const o_dll *d, const char *name, uint32_t hint, g_arena *a, o_member *m) {
    const char *dll = d->dll;
    size_t nn = strlen(name) + 1, nd = strlen(dll) + 1;
    void *p;
    const char *imp;
    g_err e = g_arena_alloc(a, 20 + nn + nd, 1, &p);
    if (e != G_OK || (e = joined(a, "__imp_", name, nn - 1, "", &imp)) != G_OK) return e;
    char *o = p;
    o = le(le(le(le(o, 0, 2), 0xffff, 2), 0, 2), AMD64, 2);
    o = le(le(le(o, 0, 4), (uint32_t)(nn + nd), 4), hint, 2);
    o = le(o, 1u << 2, 2); /* code, imported by its name */
    memcpy(o, name, nn);
    memcpy(o + nn, dll, nd);
    *m = (o_member){.name = d->member, .sym = name, .sym2 = imp, .bytes = p, .len = 20 + nn + nd};
    return G_OK;
}

g_err o_import_members(const o_dll *d, g_arena *a, o_member **out) {
    if (d == nullptr) return G_ERR_INVALID_ARG;
    const char *dll = d->dll, *const *names = d->names;
    size_t n = d->n;
    if (dll == nullptr || d->member == nullptr || (names == nullptr && n > 0) || a == nullptr || out == nullptr || n > 0xffff) return G_ERR_INVALID_ARG;
    void *p;
    g_err e = g_arena_alloc(a, (n + 3) * sizeof(o_member), alignof(o_member), &p);
    if (e != G_OK) return e;
    o_member *m = p;
    const char *dot = strrchr(dll, '.'), *entry, *thunk;
    size_t stem = dot ? (size_t)(dot - dll) : strlen(dll);
    static const char last[] = "__NULL_IMPORT_DESCRIPTOR";
    if ((e = joined(a, "__IMPORT_DESCRIPTOR_", dll, stem, "", &entry)) != G_OK ||
        (e = joined(a, "\177", dll, stem, "_NULL_THUNK_DATA", &thunk)) != G_OK)
        return e;
    /* the DLL's entry in the import directory: where its two lists and its name are */
    const sect dir[] = {{".idata$2", nullptr, 20, 4}, {".idata$6", dll, (uint32_t)strlen(dll) + 1, 2}};
    const symb dsym[] = {{entry, 1, EXTERNAL}, {".idata$2", 1, SECTION}, {".idata$6", 2, STATIC}, {".idata$4", 0, SECTION},
                         {".idata$5", 0, SECTION}, {last, 0, EXTERNAL}, {thunk, 0, EXTERNAL}};
    const reloc drel[] = {{12, 2}, {0, 3}, {16, 4}};
    m[0] = (o_member){.name = d->member, .sym = entry};
    if ((e = coff(dir, 2, drel, 3, dsym, 7, a, &m[0])) != G_OK) return e;
    /* the entry of zeros that ends the directory, and the zeros that end the DLL's two lists */
    const sect end[] = {{".idata$3", nullptr, 20, 4}};
    const symb esym[] = {{last, 1, EXTERNAL}};
    m[1] = (o_member){.name = d->member, .sym = last};
    if ((e = coff(end, 1, nullptr, 0, esym, 1, a, &m[1])) != G_OK) return e;
    const sect ends[] = {{".idata$5", nullptr, 8, 8}, {".idata$4", nullptr, 8, 8}};
    const symb tsym[] = {{thunk, 1, EXTERNAL}};
    m[2] = (o_member){.name = d->member, .sym = thunk};
    if ((e = coff(ends, 2, nullptr, 0, tsym, 1, a, &m[2])) != G_OK) return e;
    for (size_t k = 0; k < n; k++)
        if ((e = one(d, names[k], (uint32_t)k, a, &m[3 + k])) != G_OK) return e;
    *out = m;
    return G_OK;
}
