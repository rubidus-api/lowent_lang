/* low_gir_io.h — 바이트를 읽고 쓰는 부름의 G-IR 도우미. `low_hostio.inc` 와 같은 장치 번호 · 같은 까닭 번호 · 같은 멈춤을 낸다.
 * C 를 거치지 않는 뒤끝(lowend)이 쓴다: libc 의 `open` · `read` · `write` · `close` · `lseek` · `poll` 을 바로 부른다.
 * 수는 리눅스의 것이다(errno 번호 · open 깃발). `open` 은 C 에서 가변인자이지만 x86-64 · aarch64 리눅스에서는 인자 셋을 그냥 넘기면 맞는다.
 * 없는 것: 실패 주입(LOW_HOST_FAULT)과, 이름 있는 파이프를 연 파일에 쓸 때 끊김 신호를 막는 일. */
#ifndef LOW_GIR_IO_H
#define LOW_GIR_IO_H
#define GIR_IO_NFILE 64

/* 늘 함께 나가는 것: 까닭 · 다시 하기 · 장치 번호 풀기 */
static const char GIR_IO_BASE[] =
    "\nfunc @lw$io_errno($s) -> (i32, st) {\n"
    "  %p: ptr, $0 = call @__errno_location($s)\n  %e: i32, $1 = load %p, $0 align=4\n  return %e, $1\n}\n"
    /* errno → 까닭(-1 자리 없음 · -2 끊김 · -3 없음 · -4 권한 없음 · -5 이미 있음 · -9 그 밖) */
    "\nfunc @lw$io_why($s) -> (i64, st) {\n"
    "  %e: i32, $0 = call @lw$io_errno($s)\n"
    "  %n1: i32 = const 28\n  %n2: i32 = const 27\n  %n3: i32 = const 122\n"
    "  %a1: i1 = icmp.eq %e, %n1\n  %a2: i1 = icmp.eq %e, %n2\n  %a3: i1 = icmp.eq %e, %n3\n"
    "  %a4: i1 = or %a1, %a2\n  %a: i1 = or %a4, %a3\n"
    "  if %a {\n    %r1: i64 = const -1\n    return %r1, $0\n  } else {\n    yield\n  }\n"
    "  %n4: i32 = const 32\n  %n5: i32 = const 104\n  %b1: i1 = icmp.eq %e, %n4\n  %b2: i1 = icmp.eq %e, %n5\n  %b: i1 = or %b1, %b2\n"
    "  if %b {\n    %r2: i64 = const -2\n    return %r2, $0\n  } else {\n    yield\n  }\n"
    "  %n6: i32 = const 2\n  %n7: i32 = const 20\n  %c1: i1 = icmp.eq %e, %n6\n  %c2: i1 = icmp.eq %e, %n7\n  %c: i1 = or %c1, %c2\n"
    "  if %c {\n    %r3: i64 = const -3\n    return %r3, $0\n  } else {\n    yield\n  }\n"
    "  %n8: i32 = const 13\n  %n9: i32 = const 1\n  %n10: i32 = const 30\n"
    "  %d1: i1 = icmp.eq %e, %n8\n  %d2: i1 = icmp.eq %e, %n9\n  %d3: i1 = icmp.eq %e, %n10\n  %d4: i1 = or %d1, %d2\n  %d: i1 = or %d4, %d3\n"
    "  if %d {\n    %r4: i64 = const -4\n    return %r4, $0\n  } else {\n    yield\n  }\n"
    "  %n11: i32 = const 17\n  %f: i1 = icmp.eq %e, %n11\n"
    "  if %f {\n    %r5: i64 = const -5\n    return %r5, $0\n  } else {\n    yield\n  }\n"
    "  %r9: i64 = const -9\n  return %r9, $0\n}\n"
    /* 끊긴 호출이면 다시, 기다리지 않는 통로면 준비될 때까지 기다린 뒤 다시 (1 = 다시 한다). `ev` 는 POLLIN 1 · POLLOUT 4 */
    "\nfunc @lw$io_retry(%fd: i32, %ev: i32, $s) -> (i64, st) {\n"
    "  %e: i32, $0 = call @lw$io_errno($s)\n  %one: i64 = const 1\n  %zero: i64 = const 0\n"
    "  %n1: i32 = const 4\n  %a: i1 = icmp.eq %e, %n1\n  if %a {\n    return %one, $0\n  } else {\n    yield\n  }\n"
    "  %n2: i32 = const 11\n  %b: i1 = icmp.ne %e, %n2\n  if %b {\n    return %zero, $0\n  } else {\n    yield\n  }\n"
    "  %p: ptr, $1 = slot $0 size=8 align=4\n  $2 = store %p, %fd, $1 align=4\n  %four: i64 = const 4\n  %q: ptr = ptradd %p, %four\n  $3 = store %q, %ev, $2 align=4\n"
    "  %m: i32 = const -1\n  %r: i32, $4 = call @poll(%p, %one, %m, $3)\n  %z: i32 = const 0\n  %c: i1 = icmp.sge %r, %z\n"
    "  if %c {\n    return %one, $4\n  } else {\n    yield\n  }\n"
    "  %e2: i32, $5 = call @lw$io_errno($4)\n  %d: i1 = icmp.eq %e2, %n1\n  if %d {\n    return %one, $5\n  } else {\n    yield\n  }\n  return %zero, $5\n}\n"
    /* 장치 번호 → (운영체제의 번호, 표의 칸). -1 = 파일이 아니다 · -2 = 닫혔거나 지어낸 번호 */
    "\nfunc @lw$io_slot(%d: i64, $s) -> (i64, ptr, st) {\n"
    "  %t: ptr = symaddr @lw$iotab\n  %k16: i64 = const 16\n  %a: i1 = icmp.slt %d, %k16\n"
    "  if %a {\n    %m1: i64 = const -1\n    return %m1, %t, $s\n  } else {\n    yield\n  }\n"
    "  %x: i64 = sub %d, %k16\n  %k63: i64 = const 63\n  %i: i64 = and %x, %k63\n  %k6: i64 = const 6\n  %g: i64 = shr.u %x, %k6\n"
    "  %k8: i64 = const 8\n  %o: i64 = mul %i, %k8\n  %p: ptr = ptradd %t, %o\n  %f: i32, $0 = load %p, $s align=4\n"
    "  %k4: i64 = const 4\n  %pg: ptr = ptradd %p, %k4\n  %h: i32, $1 = load %pg, $0 align=4\n  %hh: i64 = zext %h\n"
    "  %z: i32 = const 0\n  %b1: i1 = icmp.ne %hh, %g\n  %b2: i1 = icmp.eq %f, %z\n  %b: i1 = or %b1, %b2\n"
    "  if %b {\n    %m2: i64 = const -2\n    return %m2, %p, $1\n  } else {\n    yield\n  }\n"
    "  %ff: i64 = sext %f\n  %one: i64 = const 1\n  %r: i64 = sub %ff, %one\n  return %r, %p, $1\n}\n";

/* `cap file_system` 으로 부른 자리는 연 파일만 만진다 */
static const char GIR_IO_FILE[] =
    "\nfunc @lw$io_file(%d: i64, $s) -> (i64, st) {\n"
    "  %k: i64 = const 16\n  %a: i1 = icmp.slt %d, %k\n  $0 = trapif %a, $s code=21\n  return %d, $0\n}\n";

/* 읽기와 쓰기는 부르는 이름 · 표준 통로 · 기다릴 것만 다르다: {이름} {운영체제 이름} {표준 통로가 아닌 것을 가리는 줄} {멈춤 번호} {poll} */
#define GIR_IO_MOVE(NAME, SYS, STD, CODE, EV) \
    "\nfunc @lw$io_" NAME "(%d: i64, %p: ptr, %n: i64, $s) -> (i64, st) {\n" \
    "  %zero: i64 = const 0\n  %f: i64, %e: ptr, $0 = call @lw$io_slot(%d, $s)\n" \
    "  %m2: i64 = const -2\n  %b2: i1 = icmp.eq %f, %m2\n  $1 = trapif %b2, $0 code=" CODE "\n" \
    "  %std: i1 = icmp.slt %f, %zero\n  %one: i64 = const 1\n  %two: i64 = const 2\n" STD \
    "  %b3: i1 = and %std, %bad\n  $2 = trapif %b3, $1 code=" CODE "\n" \
    "  %fdw: i64 = select %std, %d, %f\n  %fd: i32 = trunc %fdw\n" \
    "  %max: i64 = const 1073741824\n  %big: i1 = icmp.ugt %n, %max\n  %m: i64 = select %big, %max, %n\n" \
    "  %none: i1 = icmp.eq %m, %zero\n  if %none {\n    return %zero, $2\n  } else {\n    yield\n  }\n" \
    "  %ev: i32 = const " EV "\n" \
    "  %r: i64, $3 = loop ($l = $2) {\n" \
    "    %g: i64, $4 = call @" SYS "(%fd, %p, %m, $l)\n    %ok: i1 = icmp.sge %g, %zero\n" \
    "    if %ok {\n      exit 1, %g, $4\n    } else {\n      yield\n    }\n" \
    "    %again: i64, $5 = call @lw$io_retry(%fd, %ev, $4)\n    %stop: i1 = icmp.eq %again, %zero\n" \
    "    if %stop {\n      %w: i64, $6 = call @lw$io_why($5)\n      exit 1, %w, $6\n    } else {\n      yield\n    }\n" \
    "    next $5\n  }\n  return %r, $3\n}\n"
static const char GIR_IO_READ[] = GIR_IO_MOVE("read", "read", "  %bad: i1 = icmp.ne %d, %zero\n", "22", "1");
static const char GIR_IO_WRITE[] =
    GIR_IO_MOVE("write", "write", "  %x1: i1 = icmp.ne %d, %one\n  %x2: i1 = icmp.ne %d, %two\n  %bad: i1 = and %x1, %x2\n", "23", "4");

static const char GIR_IO_OPEN[] =
    "\nfunc @lw$io_open(%path: ptr, %n: i64, %mode: i64, $s) -> (i64, st) {\n"
    "  %zero: i64 = const 0\n  %one: i64 = const 1\n  %two: i64 = const 2\n  %k3: i64 = const 3\n  %absent: i64 = const -3\n"
    "  %bm: i1 = icmp.ugt %mode, %k3\n  $0 = trapif %bm, $s code=24\n"
    "  %n1: i64 = sub %n, %one\n  %lim: i64 = const 4095\n  %bn: i1 = icmp.uge %n1, %lim\n"
    "  if %bn {\n    return %absent, $0\n  } else {\n    yield\n  }\n"
    /* 경로를 0 으로 끝나는 글로 베낀다 — 안에 0 이 있으면 없는 파일이다 */
    "  %buf: ptr, $1 = slot $0 size=4096 align=8\n  %z8: i8 = const 0\n"
    "  %nul: i64, $2 = loop (%i: i64 = %zero, $l = $1) {\n"
    "    %end: i1 = icmp.uge %i, %n\n    if %end {\n      exit 1, %zero, $l\n    } else {\n      yield\n    }\n"
    "    %a: ptr = ptradd %path, %i\n    %c: i8, $3 = load %a, $l align=1\n    %cz: i1 = icmp.eq %c, %z8\n"
    "    if %cz {\n      exit 1, %one, $3\n    } else {\n      yield\n    }\n"
    "    %b: ptr = ptradd %buf, %i\n    $4 = store %b, %c, $3 align=1\n    %j: i64 = add %i, %one\n    next %j, $4\n  }\n"
    "  %hasnul: i1 = icmp.ne %nul, %zero\n  if %hasnul {\n    return %absent, $2\n  } else {\n    yield\n  }\n"
    "  %last: ptr = ptradd %buf, %n\n  $5 = store %last, %z8, $2 align=1\n"
    /* 빈 칸을 찾는다 */
    "  %t: ptr = symaddr @lw$iotab\n  %k8: i64 = const 8\n  %z32: i32 = const 0\n  %max: i64 = const 64\n"
    "  %k: i64, $6 = loop (%q: i64 = %zero, $m = $5) {\n"
    "    %full: i1 = icmp.uge %q, %max\n    if %full {\n      exit 1, %q, $m\n    } else {\n      yield\n    }\n"
    "    %qo: i64 = mul %q, %k8\n    %qp: ptr = ptradd %t, %qo\n    %qf: i32, $7 = load %qp, $m align=4\n    %free: i1 = icmp.eq %qf, %z32\n"
    "    if %free {\n      exit 1, %q, $7\n    } else {\n      yield\n    }\n    %q1: i64 = add %q, %one\n    next %q1, $7\n  }\n"
    "  %failed: i64 = const -9\n  %nofree: i1 = icmp.uge %k, %max\n  if %nofree {\n    return %failed, $6\n  } else {\n    yield\n  }\n"
    /* 0 읽기 · 1 새로 씀 · 2 이어 씀 · 3 없을 때만 — 모두 O_CLOEXEC | O_NOCTTY */
    "  %f0: i32 = const 524544\n  %f1: i32 = const 525121\n  %f2: i32 = const 525633\n  %f3: i32 = const 524737\n"
    "  %m1: i1 = icmp.eq %mode, %one\n  %m2: i1 = icmp.eq %mode, %two\n  %m3: i1 = icmp.eq %mode, %k3\n"
    "  %g1: i32 = select %m1, %f1, %f0\n  %g2: i32 = select %m2, %f2, %g1\n  %fl: i32 = select %m3, %f3, %g2\n  %perm: i32 = const 438\n  %intr: i32 = const 4\n"
    "  %fd: i32, $8 = loop ($o = $6) {\n"
    "    %h: i32, $9 = call @open(%buf, %fl, %perm, $o)\n    %good: i1 = icmp.sge %h, %z32\n    if %good {\n      exit 1, %h, $9\n    } else {\n      yield\n    }\n"
    "    %en: i32, $10 = call @lw$io_errno($9)\n    %other: i1 = icmp.ne %en, %intr\n    if %other {\n      exit 1, %h, $10\n    } else {\n      yield\n    }\n    next $10\n  }\n"
    "  %bad: i1 = icmp.slt %fd, %z32\n  if %bad {\n    %w: i64, $11 = call @lw$io_why($8)\n    return %w, $11\n  } else {\n    yield\n  }\n"
    "  %ko: i64 = mul %k, %k8\n  %kp: ptr = ptradd %t, %ko\n  %o32: i32 = const 1\n  %fd1: i32 = add %fd, %o32\n  $12 = store %kp, %fd1, $8 align=4\n"
    "  %k4: i64 = const 4\n  %gp: ptr = ptradd %kp, %k4\n  %gen: i32, $13 = load %gp, $12 align=4\n  %gw: i64 = zext %gen\n"
    "  %gm: i64 = mul %gw, %max\n  %k16: i64 = const 16\n  %r1: i64 = add %gm, %k\n  %r2: i64 = add %r1, %k16\n  return %r2, $13\n}\n";

/* 닫기는 다시 하지 않는다(끊겨도 이미 닫혔다) */
static const char GIR_IO_CLOSE[] =
    "\nfunc @lw$io_close(%d: i64, $s) -> (i64, st) {\n"
    "  %zero: i64 = const 0\n  %f: i64, %e: ptr, $0 = call @lw$io_slot(%d, $s)\n  %m2: i64 = const -2\n  %b2: i1 = icmp.eq %f, %m2\n"
    "  $1 = trapif %b2, $0 code=25\n  %std: i1 = icmp.slt %f, %zero\n  %two: i64 = const 2\n  %b3: i1 = icmp.ugt %d, %two\n  %b4: i1 = and %std, %b3\n"
    "  $2 = trapif %b4, $1 code=25\n  if %std {\n    return %zero, $2\n  } else {\n    yield\n  }\n"
    "  %z32: i32 = const 0\n  $3 = store %e, %z32, $2 align=4\n  %k4: i64 = const 4\n  %gp: ptr = ptradd %e, %k4\n  %g: i32, $4 = load %gp, $3 align=4\n"
    "  %one: i32 = const 1\n  %g1: i32 = add %g, %one\n  $5 = store %gp, %g1, $4 align=4\n  %fd: i32 = trunc %f\n  %r: i32, $6 = call @close(%fd, $5)\n"
    "  %ok: i1 = icmp.eq %r, %z32\n  if %ok {\n    return %zero, $6\n  } else {\n    yield\n  }\n"
    "  %en: i32, $7 = call @lw$io_errno($6)\n  %intr: i32 = const 4\n  %i: i1 = icmp.eq %en, %intr\n  if %i {\n    return %zero, $7\n  } else {\n    yield\n  }\n"
    "  %w: i64, $8 = call @lw$io_why($7)\n  return %w, $8\n}\n";

static const char GIR_IO_SEEK[] =
    "\nfunc @lw$io_seek(%d: i64, %off: i64, %wh: i64, $s) -> (i64, st) {\n"
    "  %zero: i64 = const 0\n  %f: i64, %e: ptr, $0 = call @lw$io_slot(%d, $s)\n  %b: i1 = icmp.slt %f, %zero\n  $1 = trapif %b, $0 code=26\n"
    "  %two: i64 = const 2\n  %bw: i1 = icmp.ugt %wh, %two\n  $2 = trapif %bw, $1 code=27\n  %fd: i32 = trunc %f\n  %w32: i32 = trunc %wh\n"
    "  %r: i64, $3 = call @lseek(%fd, %off, %w32, $2)\n  %ok: i1 = icmp.sge %r, %zero\n  if %ok {\n    return %r, $3\n  } else {\n    yield\n  }\n"
    "  %w: i64, $4 = call @lw$io_why($3)\n  return %w, $4\n}\n";
#endif
