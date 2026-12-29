/* rt_export.c - C calls functions lowend compiled and marked export (tests/golden/native_export.gir)
 * by their prototypes, directly, as SysV x86-64 says.
 *
 * c_drive(k) makes call k and gives back what it got, as an int64_t; lowend's @drive passes k
 * in and the answer out. Built by gcc and by clang in turn (tests/native_cli.sh): each widens
 * narrow arguments its own way - a signed char goes as 32 sign-extended bits in a register,
 * as 64 dirty bits on the stack - which the callee must not trust past the type's width. The
 * answers are written in native_cli.sh, and checked against `lowend run` of the same function
 * where the result is 64 bits wide.
 */
#include <stdbool.h>
#include <stdint.h>

int64_t x_mix(int8_t, int16_t, int32_t, bool, int64_t, int8_t);
int64_t x_many(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int8_t, int16_t, bool, int32_t);
int8_t x_neg8(int8_t);
uint16_t x_twice16(uint16_t);
bool x_isneg(int64_t);
char *x_at(char *, int64_t);
void x_put(int32_t *, int32_t);
int32_t x_al1(void);
int32_t x_al2(int64_t);

int64_t c_drive(int64_t k);
int64_t c_drive(int64_t k) {
    switch (k) {
    case 0: return x_mix(-1, -2, -3, true, 5, -1);
    case 1: return x_mix(127, 32767, INT32_MAX, false, -9, 127);
    case 2: return x_many(1, 2, 3, 4, 5, 6, -1, -1, true, -1);
    case 3: return x_many(-1, -2, -3, -4, -5, -6, 127, 32767, false, INT32_MAX);
    case 4: return x_neg8(5);
    case 5: return x_neg8(-128);
    case 6: return x_twice16(0x9000);
    case 7: return x_isneg(-3) * 10 + x_isneg(3);
    case 8: {
        char buf[8];
        return x_at(buf, 3) - buf;
    }
    case 9: {
        int32_t v = 0;
        x_put(&v, -7);
        return v;
    }
    case 10: return x_al1() + 10 * x_al2(0);
    default: return -999;
    }
}
