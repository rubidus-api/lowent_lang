/* rt_threads.c - threads that call lowend's atomics at once (tests/golden/native_threads.gir).
 *
 * c_race(k) runs test k and gives back how many times lowend's atomics went wrong: 0 when
 * they held. lowend's @race passes k in and the count out; tests/native_cli.sh wants 0.
 *
 *   0  four threads add 1 N times each (lock xadd): the cell ends at 4N
 *   1  two threads add, two subtract (lock xadd of the negation): the cell ends at 0
 *   2  four threads toggle a bit of their own in one 64-bit cell (the lock cmpxchg loop of
 *      xor): each sees its own bit as it left it, and the cell ends at 0
 *   3  the same with or and and on a 32-bit cell
 *   4  four threads add 1 through a compare-and-swap loop written in G-IR: the cell ends at 4N
 *   5  store buffering: two threads each store 1 (seq_cst) to their own cell, then load the
 *      other's (seq_cst); both loads seeing 0 is what seq_cst forbids and a plain mov allows
 *   6  the same with a relaxed store, a seq_cst fence and a relaxed load
 *
 * Tests 0 - 4 show atomicity: a lost update shows as soon as two threads meet in the same
 * cell. Tests 5 and 6 can only catch a missing order when the two threads happen to run at the
 * same moment: passing them is no proof of the order, failing them is proof of its absence.
 * The threads start together, spinning on a flag; on a loaded host they meet less often.
 */
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <stdatomic.h>
#include <stdint.h>

void x_add(int64_t *, int64_t);
void x_sub(int64_t *, int64_t);
int64_t x_toggle(int64_t *, int64_t, int64_t);
int64_t x_orand(int32_t *, int32_t, int64_t);
void x_cas(int32_t *, int64_t);
int32_t x_sb(int32_t *, int32_t *);
int32_t x_sbf(int32_t *, int32_t *);

enum { T = 4, N = 200000, ROUNDS = 50000 };

static int64_t cell64;
static int32_t cell32;
static int64_t bad[T];
static int kind;
static atomic_int go;

/* store buffering: round r starts when `start` reaches r; each thread's answer goes to seen */
static int32_t sx, sy;
static int32_t seen[2];
static atomic_int start, done;

#ifdef _WIN32
typedef HANDLE thread;
static DWORD WINAPI worker(void *arg);
static int begin(thread *t, void *arg) { return (*t = CreateThread(0, 0, worker, arg, 0, 0)) == 0; }
static void join(thread t) { WaitForSingleObject(t, INFINITE), CloseHandle(t); }
static DWORD WINAPI worker(void *arg) {
#else
typedef pthread_t thread;
static void *worker(void *arg);
static int begin(thread *t, void *arg) { return pthread_create(t, 0, worker, arg); }
static void join(thread t) { pthread_join(t, 0); }
static void *worker(void *arg) {
#endif
    int t = (int)(intptr_t)arg;
    while (!atomic_load(&go)) {
    }
    switch (kind) {
    case 0: x_add(&cell64, N); break;
    case 1: (t % 2 ? x_sub : x_add)(&cell64, N); break;
    case 2: bad[t] = x_toggle(&cell64, (int64_t)1 << (t * 20), N); break;
    case 3: bad[t] = x_orand(&cell32, (int32_t)1 << (t * 9), N); break;
    case 4: x_cas(&cell32, N); break;
    default: { /* 5, 6: two threads */
        int32_t *mine = t ? &sy : &sx, *other = t ? &sx : &sy;
        for (int r = 1; r <= ROUNDS; r++) {
            while (atomic_load(&start) != r) {
            }
            seen[t] = kind == 5 ? x_sb(mine, other) : x_sbf(mine, other);
            atomic_fetch_add(&done, 1);
        }
        break;
    }
    }
    return 0;
}

int64_t c_race(int64_t k);
int64_t c_race(int64_t k) {
    if (k < 0 || k > 6) return -1;
    kind = (int)k;
    cell64 = 0;
    cell32 = 0;
    int nt = k >= 5 ? 2 : T;
    thread th[T];
    for (int t = 0; t < nt; t++)
        if (begin(&th[t], (void *)(intptr_t)t) != 0) return -2;
    atomic_store(&go, 1);
    int64_t wrong = 0;
    if (k >= 5) {
        for (int r = 1; r <= ROUNDS; r++) {
            sx = sy = 0;
            atomic_store(&done, 0);
            atomic_store(&start, r);
            while (atomic_load(&done) != 2) {
            }
            wrong += seen[0] == 0 && seen[1] == 0;
        }
    }
    for (int t = 0; t < nt; t++) join(th[t]);
    atomic_store(&go, 0);
    atomic_store(&start, 0);
    for (int t = 0; t < T; t++) wrong += bad[t], bad[t] = 0;
    switch (k) {
    case 0:
    case 4: return wrong + ((k == 0 ? cell64 : cell32) != (int64_t)T * N);
    case 1:
    case 2: return wrong + (cell64 != 0);
    case 3: return wrong + (cell32 != 0);
    default: return wrong;
    }
}
