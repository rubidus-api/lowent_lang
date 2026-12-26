/* rt_wide.c - C functions taking and giving __int128 that lowend calls (tests/golden/native_wide.gir).
 *
 * c_wide gets an __int128 in the first two argument registers, a long long in the third and
 * another __int128 in the fourth and fifth (starting at an odd register); c_wide2 gets one
 * from the second and third. Both give theirs in rax:rdx. Unsigned arithmetic: wrapping, no
 * undefined behavior. tests/native_cli.sh holds the answers.
 */
unsigned __int128 c_wide(unsigned __int128 a, long long k, unsigned __int128 b);
unsigned __int128 c_wide2(long long k, unsigned __int128 a);

unsigned __int128 c_wide(unsigned __int128 a, long long k, unsigned __int128 b) { return a * (unsigned __int128)k - b; }

unsigned __int128 c_wide2(long long k, unsigned __int128 a) { return (a << 3) + (unsigned __int128)k; }
