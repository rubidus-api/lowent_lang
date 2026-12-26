/* bool_boundary.low 의 내보낸 함수를 C 에서 부른다. argv: <어느 입구> <검사받는 바이트>. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
struct pair { unsigned char n; unsigned char live; };
long long lw_13bool_boundary_6from_c(long long, long long);
long long lw_13bool_boundary_11from_c_list(const unsigned char *, size_t);
long long lw_13bool_boundary_11from_c_pair(struct pair);
long long lw_13bool_boundary_12from_c_pairs(const unsigned char *, size_t);
long long lw_13bool_boundary_11from_c_rows(const unsigned char *, size_t);
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    int k = atoi(argv[1]);
    unsigned char b = (unsigned char)atoi(argv[2]);
    unsigned char a[4] = { 1, 0, 1, b };
    if (k == 0) printf("%lld\n", lw_13bool_boundary_6from_c(b, 9));
    if (k == 1) printf("%lld\n", lw_13bool_boundary_11from_c_list(a, 4));
    if (k == 2) printf("%lld\n", lw_13bool_boundary_11from_c_pair((struct pair){ 5, b }));
    if (k == 3) printf("%lld\n", lw_13bool_boundary_12from_c_pairs(a, 2));
    if (k == 4) printf("%lld\n", lw_13bool_boundary_11from_c_rows(a, 2));
    return 0;
}
