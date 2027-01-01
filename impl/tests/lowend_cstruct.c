/* lowend_cstruct.low 의 짝 — 구조체를 값으로 주고받는 C 쪽(W-20270101-1139). `-DREF` 로 지으면 Lowent 없이 도는 견줄 답이다. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct tiny { uint8_t a, b, c; };
struct two { long long x, y; };
struct mix { int32_t a; double f; };
struct flt { float a, b, c; };
struct big { long long p; uint32_t q; int16_t r; double s; uint8_t t; };
struct nest { uint8_t h; struct tiny i; long long t; };
struct flag { bool up; int32_t n; };

struct tiny tc_tiny(struct tiny v, uint8_t d) { return (struct tiny){ (uint8_t)(v.a + d), (uint8_t)(v.b * 2), v.c }; }
struct two tc_two(struct two v) { return (struct two){ v.y, v.x - 1 }; }
struct mix tc_mix(struct mix v) { return (struct mix){ -v.a, v.f * 3 }; }
struct flt tc_flt(struct flt v) { return (struct flt){ v.c, v.a + 0.5f, v.b }; }
struct big tc_big(long long n, struct big v, int32_t m) { v.p += n; v.q ^= 1; v.r = (int16_t)(v.r * m); v.s /= 4; v.t++; return v; }
struct nest tc_nest(struct nest v) { return (struct nest){ v.i.c, { v.i.b, v.i.a, v.h }, -v.t }; }
double tc_half(double x) { return x / 2; }
long long tc_many(long long a, long long b, long long c, long long d, long long e, struct two v, long long f) { return a + 10 * b + 100 * c + 1000 * d + 10000 * e + 7 * v.x + 11 * v.y + 13 * f; }

#ifdef REF      /* 같은 일을 C 로 적은 것 — 견줄 답 */
#define DEF(...) { return __VA_ARGS__; }
#else
#define DEF(...) ;
void __lw_trap(void) { puts("trap"); _Exit(99); }      /* `lowend build` 가 넣어 주는 멈춤 — 여기서는 C 링커로 잇는다 */
#endif
struct tiny l_tiny(struct tiny v) DEF((v = tc_tiny(v, 3), (struct tiny){ v.c, v.a, v.b }))
struct two l_two(struct two v) DEF(tc_two(tc_two(v)))
struct mix l_mix(struct mix v) DEF((v = tc_mix(v), (struct mix){ v.a, tc_half(v.f) }))
struct flt l_flt(struct flt v) DEF(tc_flt(v))
struct big l_big(long long n, struct big v) DEF(tc_big(n, v, 7))
struct nest l_nest(struct nest v) DEF(tc_nest(v))
long long l_many(struct two v, long long n) DEF(tc_many(1, 2, 3, 4, 5, v, n))
struct big l_make(long long a, int32_t b) DEF((struct big){ a, 9, (int16_t)b, 1.5, 200 })
long long l_flag(struct flag v) DEF(v.up ? v.n : 0)

int main(void) {
    for (int i = 0; i < 3; i++) {
        const long long k = i * 1000000007LL - 5;
        struct tiny t = l_tiny((struct tiny){ (uint8_t)(250 + i), (uint8_t)(i * 77), 9 });
        struct two w = l_two((struct two){ k, -k * 3 });
        struct mix m = l_mix((struct mix){ i - 1, 0.1 * i + 2 });
        struct flt f = l_flt((struct flt){ 1.25f * (float)i, -2.5f, 3e10f });
        struct big b = l_big(i, (struct big){ k, 4000000000u, (int16_t)(-300 * i), 7.75, 255 }), c = l_make(k, -i);
        struct nest n = l_nest((struct nest){ 1, { 2, 3, 4 }, k });
        printf("%d %d %d | %lld %lld | %d %.17g | %.9g %.9g %.9g\n", t.a, t.b, t.c, w.x, w.y, m.a, m.f, (double)f.a, (double)f.b, (double)f.c);
        printf("%lld %u %d %.17g %d | %lld %u %d %.17g %d | %d %d %d %d %lld | %lld %lld\n", b.p, b.q, b.r, b.s, b.t, c.p, c.q, c.r, c.s, c.t,
               n.h, n.i.a, n.i.b, n.i.c, n.t, l_many((struct two){ k, i }, k), l_flag((struct flag){ i & 1, 40 + i }));
    }
    return 0;
}
