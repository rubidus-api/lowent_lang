/* The other side of the reactor programs on Windows: starts each one with pipes (or a console) and plays a slow, silent or stuck partner.
 * usage: win_reactor.exe <directory with the programs> — prints one line per case, and "ok N" at the end; exit 0 only if every case is right.
 * Built with mingw: x86_64-w64-mingw32-gcc -O2 -municode-free win_reactor.c -o win_reactor.exe */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *dir;
static int bad, count;
typedef struct { HANDLE in, out, err, p; } child;      /* our ends */

static int start(child *c, const char *name, HANDLE in, DWORD pipe, DWORD flags) {
    char cmd[1024]; STARTUPINFOA si; PROCESS_INFORMATION pi; SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE };
    HANDLE ir = in, ow, ew;
    memset(c, 0, sizeof *c); memset(&si, 0, sizeof si); si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES;
    if (!in) { if (!CreatePipe(&ir, &c->in, &sa, 65536)) return 0; SetHandleInformation(c->in, HANDLE_FLAG_INHERIT, 0); }
    if (!CreatePipe(&c->out, &ow, &sa, pipe) || !CreatePipe(&c->err, &ew, &sa, 4096)) return 0;
    SetHandleInformation(c->out, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(c->err, HANDLE_FLAG_INHERIT, 0);
    si.hStdInput = ir; si.hStdOutput = ow; si.hStdError = ew;
    snprintf(cmd, sizeof cmd, "\"%s\\%s.exe\"", dir, name);
    BOOL ok = CreateProcessA(0, cmd, 0, 0, TRUE, flags, 0, 0, &si, &pi);
    CloseHandle(ir); CloseHandle(ow); CloseHandle(ew);
    if (!ok) { printf("cannot start %s: %lu\n", cmd, GetLastError()); return 0; }
    CloseHandle(pi.hThread); c->p = pi.hProcess;
    return 1;
}
static size_t readn(HANDLE h, char *b, size_t n) { size_t d = 0; DWORD g; while (d < n && ReadFile(h, b + d, (DWORD)(n - d), &g, 0) && g) d += g; return d; }
static size_t drain(HANDLE h) { static char b[65536]; size_t t = 0; DWORD g; while (ReadFile(h, b, sizeof b, &g, 0)) t += g; return t; }
static void put(HANDLE h, const char *b, DWORD n) { DWORD w; WriteFile(h, b, n, &w, 0); }
static DWORD finish(child *c) {      /* exit code; 9999 = it had to be killed */
    DWORD rc = 9999;
    if (c->in) { CloseHandle(c->in); c->in = 0; }
    if (WaitForSingleObject(c->p, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(c->p, &rc); else TerminateProcess(c->p, 1);
    CloseHandle(c->p); CloseHandle(c->out); CloseHandle(c->err);
    return rc;
}
static void check(const char *what, int ok, const char *detail) { count++; if (!ok) bad++; printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, *detail ? ": " : "", detail); fflush(stdout); }
/* a watchdog: a child that never answers would hang our own read */
static DWORD WINAPI dog(LPVOID p) { Sleep(20000); TerminateProcess((HANDLE)p, 9998); return 0; }
static HANDLE guard(child *c) { HANDLE h; DuplicateHandle(GetCurrentProcess(), c->p, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS); return CreateThread(0, 0, dog, h, 0, 0); }
static void unguard(HANDLE t) { TerminateThread(t, 0); CloseHandle(t); }
static HANDLE file_in(const char *b, DWORD n) {
    char path[MAX_PATH], d[MAX_PATH]; SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE }; DWORD w;
    GetTempPathA(sizeof d, d); GetTempFileNameA(d, "lwr", 0, path);
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, 0);
    WriteFile(f, b, n, &w, 0); SetFilePointer(f, 0, 0, FILE_BEGIN);
    return f;
}
static HANDLE nul_in(void) { SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE }; return CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, 0); }

static char data[20000], back[20000];

int main(int argc, char **argv) {
    char m[256]; child c; HANDLE g; DWORD rc; size_t n, k;
    if (argc < 2) return 2;
    dir = argv[1];
    for (n = 0; n < sizeof data; n++) data[n] = (char)(n * 7 + n / 251);

    /* the same bytes come back, from a file and from a pipe that is filled slowly, with an empty write in the middle */
    for (int pipe = 0; pipe < 2; pipe++) {
        if (!start(&c, "rcat", pipe ? 0 : file_in(data, 10000), 65536, 0)) return 2;
        g = guard(&c);
        if (pipe) { put(c.in, data, 3000); Sleep(60); put(c.in, data, 0); Sleep(60); put(c.in, data + 3000, 5000); Sleep(60); put(c.in, data + 8000, 2000); CloseHandle(c.in); c.in = 0; }
        n = readn(c.out, back, sizeof back); rc = finish(&c); unguard(g);
        snprintf(m, sizeof m, "%u bytes, exit %lu", (unsigned)n, rc);
        check(pipe ? "copy a slow pipe" : "copy a file", n == 10000 && !memcmp(data, back, n) && rc == 0, m);
    }
    /* how much a read answers at the edges */
    static const struct { DWORD n; DWORD rc; } edge[] = { { 0, 50 }, { 4095, 10 }, { 4096, 100 }, { 4097, 101 } };
    for (size_t e = 0; e < 4; e++) for (int pipe = 0; pipe < 2; pipe++) {
        if (!start(&c, "rread_edge", pipe ? 0 : file_in(data, edge[e].n), 65536, 0)) return 2;
        if (pipe && edge[e].n) put(c.in, data, edge[e].n);
        rc = finish(&c);
        snprintf(m, sizeof m, "%lu bytes, exit %lu", edge[e].n, rc);
        check(pipe ? "read edge, pipe" : "read edge, file", rc == edge[e].rc, m);
    }
    if (!start(&c, "rread_edge", nul_in(), 65536, 0)) return 2;
    rc = finish(&c); snprintf(m, sizeof m, "exit %lu", rc); check("read the NUL device", rc == 50, m);

    /* a reader that waits lets its sibling run */
    static const char *const yields[] = { "io_yield", "starve" };
    for (int y = 0; y < 2; y++) {
        if (!start(&c, yields[y], 0, 65536, 0)) return 2;
        g = guard(&c);
        n = readn(c.out, back, 5);
        put(c.in, data, 32); rc = finish(&c); unguard(g);
        snprintf(m, sizeof m, "%u bytes, exit %lu", (unsigned)n, rc);
        check(yields[y], n == 5 && !memcmp(back, "MARK\n", 5) && rc == 0, m);
    }
    /* a waiting read is cancelled when its sibling fails, though the pipe stays open and silent */
    for (int r = 0; r < 20; r++) {
        if (!start(&c, "iocancel", 0, 65536, 0)) return 2;
        g = guard(&c);
        n = readn(c.out, back, 10);
        DWORD w = WaitForSingleObject(c.p, 10000);      /* our end of its input is still open here */
        rc = finish(&c); unguard(g);
        snprintf(m, sizeof m, "round %d: %u bytes, exit %lu%s", r, (unsigned)n, rc, w ? ", did not end by itself" : "");
        if (!(n == 10 && !memcmp(back, "FAIL\nDONE\n", 10) && rc == 0 && !w) || r == 19) { check("cancel a waiting read", n == 10 && rc == 0 && !w, m); break; }
    }
    /* the bytes a cancelled read had taken are lost, so the next read on that input says so (none -> 72) */
    if (!start(&c, "rread_cancel", 0, 65536, 0)) return 2;
    put(c.in, data, 60); n = readn(c.err, back, 5); put(c.in, data, 40);
    rc = finish(&c); snprintf(m, sizeof m, "exit %lu", rc); check("a cancelled read leaves its input unusable", rc == 72, m);

    /* a full pipe: we read only after the sibling has spoken */
    for (int small = 0; small < 2; small++) {
        if (!start(&c, "rwrite_full", nul_in(), small ? 512 : 65536, 0)) return 2;
        g = guard(&c);
        n = readn(c.err, back, 5); k = drain(c.out); rc = finish(&c); unguard(g);
        snprintf(m, sizeof m, "%u bytes, exit %lu", (unsigned)k, rc);
        check(small ? "write to a small full pipe" : "write to a full pipe", n == 5 && k == 409600 && rc == 0, m);
    }
    /* the reader goes away while the program is writing: it answers, it does not hang */
    if (!start(&c, "rwrite_full", nul_in(), 4096, 0)) return 2;
    n = readn(c.err, back, 5); CloseHandle(c.out); c.out = 0; rc = finish(&c);
    snprintf(m, sizeof m, "exit %lu", rc); check("the reader goes away", rc != 0 && rc != 9999, m);

    /* two tasks on one input take turns */
    if (!start(&c, "tworead", 0, 65536, 0)) return 2;
    for (k = 0; k < 10; k += 2) { Sleep(20); put(c.in, data, 2); }
    rc = finish(&c); snprintf(m, sizeof m, "exit %lu", rc); check("two readers of one input", rc == 10, m);
    if (!start(&c, "vm_rwrite", nul_in(), 65536, 0)) return 2;
    rc = finish(&c); snprintf(m, sizeof m, "exit %lu", rc); check("counts of r_write", rc == 42, m);

    /* a console: cancel a read nobody answers, then answer one by typing */
    FreeConsole();
    if (AllocConsole()) {
        SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE };
        ShowWindow(GetConsoleWindow(), SW_HIDE);
        HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, 0), dup;
        DuplicateHandle(GetCurrentProcess(), in, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS);
        if (!start(&c, "iocancel", dup, 65536, 0)) return 2;
        g = guard(&c); n = readn(c.out, back, 10); rc = finish(&c); unguard(g);
        snprintf(m, sizeof m, "%u bytes, exit %lu", (unsigned)n, rc); check("cancel a console read", n == 10 && rc == 0, m);
        FlushConsoleInputBuffer(in);
        if (!start(&c, "starve", in, 65536, 0)) return 2;       /* start() closes `in` */
        g = guard(&c); n = readn(c.out, back, 5);
        in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
        for (k = 0; k < 40; k++) {
            INPUT_RECORD r[2]; DWORD w; memset(r, 0, sizeof r);
            r[0].EventType = r[1].EventType = KEY_EVENT; r[0].Event.KeyEvent.bKeyDown = TRUE;
            r[0].Event.KeyEvent.wRepeatCount = r[1].Event.KeyEvent.wRepeatCount = 1;
            r[0].Event.KeyEvent.uChar.AsciiChar = r[1].Event.KeyEvent.uChar.AsciiChar = k == 39 ? '\r' : 'a';
            r[0].Event.KeyEvent.wVirtualKeyCode = r[1].Event.KeyEvent.wVirtualKeyCode = k == 39 ? VK_RETURN : 'A';
            WriteConsoleInputA(in, r, 2, &w);
        }
        rc = finish(&c); unguard(g); CloseHandle(in);
        snprintf(m, sizeof m, "%u bytes, exit %lu", (unsigned)n, rc); check("typed input wakes the reader", n == 5 && rc == 0, m);
    } else check("a console", 0, "none could be made");
    printf("%s %d\n", bad ? "bad" : "ok", bad ? bad : count);
    return bad != 0;
}
