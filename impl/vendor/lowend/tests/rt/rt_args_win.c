/* rt_args_win.c - what a program makes of its command line, without a C library and by the Universal CRT of the
 * Windows it runs on.
 *
 *   built with -DCHILD, for lowend build --libc none: writes argc and the arguments its main gets;
 *   built with -DCHILD -DUCRT: the same from the arguments ucrtbase.dll makes of the line, in UTF-8;
 *   else ONE.exe OTHER.exe: starts both with each of some hundred lines and compares what they write.
 *
 * Wine's ucrtbase.dll takes \" and "" in the program's name for a quote; Microsoft's description says that a name
 * has no such rule. So under wine such lines are left out, and on Windows they are not. */
#include <windows.h>

#ifdef CHILD
static char out[1 << 17];

int main(int argc, char **argv) {
    unsigned n = 0;
    DWORD wrote;
#ifdef UCRT
    HMODULE crt = LoadLibraryW(L"ucrtbase.dll");
    int (*configure)(int) = (int (*)(int))(void *)GetProcAddress(crt, "_configure_wide_argv");
    int *(*count)(void) = (int *(*)(void))(void *)GetProcAddress(crt, "__p___argc");
    wchar_t ***(*args)(void) = (wchar_t ***(*)(void))(void *)GetProcAddress(crt, "__p___wargv");
    if (configure(1) != 0) return 1;
    argc = *count();
    wchar_t **wide = *args();
    (void)argv;
#endif
    out[n++] = (char)('0' + argc / 10 % 10), out[n++] = (char)('0' + argc % 10);
    for (int k = 0; k < argc; k++) {
        out[n++] = '\n', out[n++] = '[';
#ifdef UCRT
        n += (unsigned)WideCharToMultiByte(CP_UTF8, 0, wide[k], -1, out + n, (int)(sizeof out - n), 0, 0) - 1;
#else
        for (const char *p = argv[k]; *p; p++) out[n++] = *p;
#endif
        out[n++] = ']';
    }
    return !WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out, n, &wrote, 0) || wrote != n;
}
#else
#include <stdio.h>
#include <string.h>

static DWORD run(const wchar_t *exe, const wchar_t *line, char *out, DWORD room) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, 0, TRUE};
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, 1 << 17)) return 0;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = w, .hStdError = w};
    PROCESS_INFORMATION pi;
    wchar_t text[400];
    wcscpy(text, line);
    if (!CreateProcessW(exe, text, 0, 0, TRUE, 0, 0, 0, &si, &pi)) return 0;
    CloseHandle(w);
    DWORD n = 0, got, code = 1;
    while (n < room && ReadFile(r, out + n, room - n, &got, 0) && got) n += got;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(r), CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return code == 0 ? n : 0;
}

static BOOL rule_in_name(const wchar_t *p) {
    for (BOOL in = FALSE; *p && (in || (*p != L' ' && *p != L'\t')); p++) {
        if (*p == L'"') in = !in;
        if ((*p == L'\\' || *p == L'"') && p[1] == L'"') return TRUE;
    }
    return FALSE;
}

int main(int argc, char **argv) {
    BOOL wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != 0;
    static const wchar_t *const known[] = {
        L"p", L"p a b", L"p  a\t b ", L"\"p q\" a", L"p\"q r\"s a", L"p\\\"q\" a", L"p \"a b\" c", L"p \"\" b", L"p a\"b c\"d", L"p \"a\"\"b\" c", L"p \"a\"\"\" b", L"p \"\"\"a b\"\"\" c",
        L"p a\\b", L"p a\\\\b", L"p a\\\"b c", L"p a\\\\\"b c\" d", L"p a\\\\\\\"b c", L"p \"a\\\\\" b", L"p \"a\\\" b", L"p \"a b", L"p \\", L"p \"\\\\\\\\\"", L"p \xd55c\xae00 \"\xd83d\xde00 \xe9\"", L"p \xd800 a\xdc00", L" p a", L"p * ?.c"};
    static const wchar_t some[] = L"ab \t\"\\\"\\ \xd55c";
    wchar_t exe[2][300], line[300];
    static char out[2][1 << 17];
    unsigned long n = 0, left = 0, seed = 7;
    if (argc != 3) return 2;
    for (int k = 0; k < 2; k++) MultiByteToWideChar(CP_ACP, 0, argv[1 + k], -1, exe[k], 300);
    for (; n < sizeof known / sizeof known[0] + 200; n++) {
        if (n < sizeof known / sizeof known[0]) {
            wcscpy(line, known[n]);
        } else {
            size_t len = 2 + n % 23;
            for (size_t k = 0; k < len; k++) seed = seed * 1103515245 + 12345, line[k] = k == 0 ? L'p' : some[(seed >> 16) % (sizeof some / sizeof some[0] - 1)];
            line[len] = 0;
        }
        if (wine && rule_in_name(line)) {
            left++;
            continue;
        }
        DWORD a = run(exe[0], line, out[0], sizeof out[0]), b = run(exe[1], line, out[1], sizeof out[1]);
        if (a == 0 || a != b || memcmp(out[0], out[1], a) != 0) {
            char text[1200];
            WideCharToMultiByte(CP_UTF8, 0, line, -1, text, sizeof text, 0, 0);
            printf("FAIL line {%s}:\n%.*s\nand by the Universal CRT\n%.*s\n", text, (int)a, out[0], (int)b, out[1]);
            return 1;
        }
    }
    printf("%lu lines, %lu left out\n", n - left, left);
    return 0;
}
#endif
