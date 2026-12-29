/* rt_crt_win.c - C compiled for the Universal CRT beside lowend's code, on Windows: both use one C library,
 * so a FILE * and memory from malloc go from one to the other. main is here; tests/golden/native_crt.gir
 * is lowend's part. What it prints is compared with tests/cross_native.sh's text. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int say(FILE *to, const char *text); /* fputs, by lowend's code */
char *twice(char *text);             /* a new string, of text freed, by lowend's code */

static void bye(void) { puts("bye"); }

static int listed(char *b, size_t n, const char *f, ...) {
    va_list a;
    va_start(a, f);
    int r = vsnprintf(b, n, f, a);
    va_end(a);
    return r;
}

int main(int argc, char **argv) {
    char b[8], word[9];
    int n, i;
    double d;
    long long q;
    if (atexit(bye) != 0) return 1;
    printf("%d %s|%zu %lld %.3f %g %d%d%d%d\n", argc, argv[1], (size_t)-1, -5000000000LL, 1.5, 1e10, 1, 2, 3, 4);
    n = snprintf(b, sizeof b, "%s %d", "abcdefgh", 7);
    printf("%d [%s]", n, b);
    n = snprintf(NULL, 0, "%d%s", 12345, "678901");
    printf(" %d", n);
    n = _snprintf(b, 4, "%s", "abcdefgh");
    printf(" %d %.4s", n, b);
    n = sprintf(b, "%d-%d", 12, 34);
    printf(" %d %s", n, b);
    n = listed(b, sizeof b, "%.2f%c%s", 2.25, '/', "xyz");
    printf(" %d %s\n", n, b);
    n = sscanf("12 0x1p3 word 99", "%d %lf %8s %lld", &i, &d, word, &q);
    printf("%d %d %g %s %lld\n", n, i, d, word, q);
    FILE *f = tmpfile();
    if (f == NULL) return 1;
    fprintf(f, "%x %s", 48879, "end");
    rewind(f);
    n = fscanf(f, "%x %8s", (unsigned *)&i, word);
    printf("%d %d %s\n", n, i, word);
    if (fclose(f) != 0 || time(NULL) < 1700000000) return 1;
    char *m = malloc(6);
    if (m == NULL) return 1;
    m = twice(strcpy(m, "heap "));
    if (say(stdout, m) < 0 || say(stderr, "to stderr\n") < 0) return 1;
    free(m);
    printf("%g\n", round(2.5));
    return 7;
}
