#define _POSIX_C_SOURCE 200809L   // open_memstream(3) — 프레임을 본문 보고 정하려고
// low_cbe.c — S5 C backend: shared helpers, analysis, planning, ABI header, parallel workers, driver (see low_cbe.h / low_cbe_priv.h).
#include "low_cbe_priv.h"
// The emitted runtime mirrors the VM's value model and rendering exactly.
// ★★★ **프리스탠딩 타깃은 호스트 헤더를 안 낸다** (2026-08-01 — 빌드 서버가 잡았다).
//
//   `--target cortex_m` 은 검사 단계에서는 floor 였다(alloc·float 을 막는다). 그런데 **방출은
//   호스트 그대로**였다: `pthread.h`·`dirent.h`·`sys/socket.h`·`netinet/in.h` 를 무조건 냈다.
//   그래서 arm-none-eabi-gcc 에서 **컴파일 자체가 안 됐다**(`<dirent.h> not supported`).
//   ⇒ *"floor 프로파일에서 초록"* 이 **검사기까지만** 참이었다. 실기 툴체인에 한 번 걸어 보는
//     기준(RFC-0088 §4.1 ②-d)이 없었으면 이 간극은 v1 뒤에도 남았을 것이다.
//
//   프리스탠딩에 남기는 것: 자립 헤더(stdint/stdalign/string/math) + newlib 가 주는 setjmp.
//   빼는 것: OS 가 있어야 뜻이 있는 전부(스레드·파일계·소켓·stdio/stdlib).

// ★ 계약 검사가 깨졌을 때 lw_panic 이 찍는 글(빠른 경로 · 태그 경로가 같은 글). `debug` · `test` · `audit` 이면 어느 op · 줄인지 붙인다
//   (2026-11-13 · W-20261113-1253 · RFC-0157 §8-16 · 정본 §6.4.7 (2) — VM 의 E-VM-CONTRACT 와 같은 꼬리). 돌려주는 글은 다음 부름까지 산다.
const char *cbe_assert_msg(const low_ir_def_t *d, const low_ir_ins_t *in) {
    const char *base = (in->a & 4) ? LW_EXPECT_MSG   // ★ 2026-09-27 — expect 는 계약이 아니다(VM 의 E-TEST-FAIL)
                     : (in->a & 8) ? "an errors `when` condition is TRUE but the op returned normally"
                     : (in->a & 2) ? "errors `when` condition is false on this error path"
                     : (in->a & 16) ? "value outside the range of its type"
                     : (in->a & 1) ? "ensures violated at exit" : "requires violated at entry";
    if ((in->a & 4) || !low_ir_mode_names_contracts()) return base;
    static char buf[320];
    low_bfmt(buf, sizeof buf, "{} -- in op `{}`, line {}", proven_arg_cstr(base), low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned)in->line));
    return buf;
}

// ★★★ **C 심볼 이름은 이름만으로는 유일하지 않다.**
//
//   자격 있는 op 이름(`rect.area`, RFC-0062)은 C 식별자가 될 수 없어서 점을 `_` 로 바꿔야
//   하는데 — 그러면 `rect.area` 와 `rect_area` 가 **둘 다 `rect_area`** 가 된다. **충돌한다.**
//   (사용자 지적. 그리고 옳다: **인코딩만으로는 당연히 충돌한다.**)
//
//   ⇒ 이름 뒤에 **그 이름의 해시**를 붙인다: `lw_op_rect_area__<h(“rect.area”)>`.
//     정제는 정보를 **잃지만** 해시는 안 잃는다 ⇒ **단사(injective)** 가 회복된다.
//
//   ★★ 처음엔 `iface_hash` 를 붙였다 — **틀렸다.** RFC-0012 는 이름을 **해싱하지 않는다**
//     (`name — surface name (metadata only — not hashed)`). 그래서 시그니처가 같은
//     `rect.area` 와 `rect_area` 가 **같은 해시**를 받아 C 가 **redefinition** 으로 거부했다.
//     ⇒ **내용 해시는 뜻의 것이고, 심볼 해시는 이름의 것이다. 둘은 다르다.**
// ★★★ **C 로 내보내는 이름은 C 가 부를 이름이다 — 그리고 그 이름은 저자의 것이다.**
//
//   `export` 는 C 가 우리를 부르는 자리이고, 그 이름은 헤더에 나가 **C 저자가 직접 타이핑**
//   한다. 즉 **다른 언어에 하는 약속**이다. 단계 U ③ 이 다른 모듈의 같은 이름을 허용하자
//   그 약속이 C 에서 부딪혔는데(C 이름공간은 평평하다), 한때 도구가 `<모듈>_<이름>` 으로
//   **지어냈다.** 그것이 틀렸다 — **도구는 공개 이름을 발명하지 않는다.**
//   ⇒ 저자가 `link "…" .` 로 정하고(RFC-0063, 이미 있던 절), 안 정했는데 겹치면 **거절**한다
//     (E-ABI-NAME-DUP, low_cbe 의 계획 단계). 여기서는 **정해진 것을 쓸 뿐**이다.
//   ☞ 내부 심볼(`put_sym`)은 반대다: C 저자가 볼 일이 없으니 도구가 지어도 된다.
// ★★★★ **RFC-0134 (2026-09-29, 소유자 결정) — 이제 이름 짓는 법이 정본의 규칙이다.** 위 판단의 흠은 도구가
//   **아무도 약속한 적 없는** 이름을 지어낸 것이었다. 규칙이 정본에 서면 그 이름이 곧 약속이다:
//     C 이름 = `lw` + 경로의 마디마다 `_<길이><마디>` — `lw_7listlit_6inside` · `lw_6shapes_4rect_4area`.
//   전엔 맨 이름을 그대로 내서 `inline`·`register`(C 예약어) · `printf`(방출 C 가 불러오는 헤더) · `lw_panic`
//   (런타임)이 네이티브 빌드를 깨뜨렸다(X-0078). 길이를 적으므로 밑줄이 어디 있어도 모호하지 않고, `lw_` 다음이
//   **숫자**라 런타임(`lw_` 다음이 글자)과 저절로 갈린다. 저자가 다른 이름을 원하면 `link "…" .`(그대로 쓴다).
proven_size_t cbe_export_cname(const low_ir_def_t *d, char *buf, proven_size_t cap) {
    if (d->link_name.size) {
        proven_size_t n = d->link_name.size < cap - 1 ? d->link_name.size : cap - 1;
        memcpy(buf, d->link_name.ptr, n); buf[n] = 0; return n;
    }
    proven_size_t o = 0;
    #define CN_PUT(...) do { int w_ = low_bfmt(buf + o, o < cap ? cap - o : 0, __VA_ARGS__); if (w_ > 0) o += (proven_size_t)w_; } while (0)
    CN_PUT("lw");
    if (d->owner_mod.size) CN_PUT("_{}{}", PROVEN_ARG((size_t)d->owner_mod.size), low_sv((const char *)d->owner_mod.ptr, (int)d->owner_mod.size));
    proven_size_t s = 0;
    for (proven_size_t i = 0; i <= d->name.size; i++)
        if (i == d->name.size || d->name.ptr[i] == (proven_u8)'.') {   // `rect.area` — 그릇이 한 마디 더
            CN_PUT("_{}{}", PROVEN_ARG((size_t)(i - s)), low_sv((const char *)d->name.ptr + s, (int)(i - s)));
            s = i + 1;
        }
    #undef CN_PUT
    if (o >= cap) o = cap - 1;
    buf[o] = 0;
    return o;
}
void cbe_put_export_name(low_out_t *o, const low_ir_def_t *d) {
    char nb[512];
    proven_size_t n = cbe_export_cname(d, nb, sizeof nb);
    low_write(o, nb, n);
}

// ★★★★★ **`#line` 을 낸다** (2026-09-10, REQ-0015 · WO-0196).
//   방출 C 에 자리표가 없어서 `gdb` 는 사람이 쓴 `.low` 가 아니라 **생성된 C** 를 보여 줬다.
//   이제 명령이 자기 줄을 들고 오므로(`low_ir_ins_t.line`), 자리가 바뀔 때마다 한 줄 찍는다.
//   ★ **실행 비용 0**: `#line` 은 디버그 정보만 바꾼다 — 명령 하나도 안 붙는다.
//   ★ 자리표가 없는 글루 코드는 **직전 자리에 붙는다**(다음 문장이 곧 고쳐 준다). 그것이
//     아무것도 안 말하는 것보다 낫다 — 완벽한 대응은 문장 단위 IR 이 아니라 표현식 단위
//     IR 을 요구하고, 그것은 이 항목의 일이 아니다.
//   ☞ *줄을 못 주면 이름이라도 준다. 그러나 줄을 줄 수 있으면 줄을 준다.*
void cbe_line(low_out_t *o, const low_ir_t *ir, const low_ir_ins_t *in,
                     proven_u32 *last_ln, proven_u16 *last_fid) {
    if (!in->line || !in->fileid || (proven_size_t)in->fileid >= ir->nfiles) return;
    // ★★★ **바뀔 때만 찍으면 안 된다** (2026-09-10, 실측으로 배웠다).
    //   `#line N` 은 *다음* C 줄을 N 으로 놓을 뿐이고 그 뒤는 N+1, N+2 … 로 **흘러간다**.
    //   한 `.low` 문장이 C 여러 줄로 펴지므로, 바뀔 때만 찍으면 뒤쪽 줄이 **없는 줄 번호**를
    //   가리킨다(9 줄짜리 파일에서 `12` 를 봤다). ⇒ **명령마다** 못 박는다.
    //   지시문은 컴파일 시각에만 사는 것이라 실행 비용은 여전히 0 이다.
    (void)last_ln; (void)last_fid;
    const char *f = ir->files[in->fileid];
    if (!f || !*f) return;
    low_fpf(o, "#line {} \"", PROVEN_ARG((unsigned)((unsigned)in->line)));
    for (const char *s = f; *s; s++) {
        if (*s == '"' || *s == '\\') low_putc(o, '\\');
        low_putc(o, *s);
    }
    low_puts(o, "\"\n");
}
bool cbe_places_traps(void) { return low_ir_mode_places_traps() && !low_ir_target()->no_heap; }
// RFC-0187 M3 (§6.3 4) — 패닉은 도우미 함수 안에서도 나므로 `#line` 만으로는 `.low` 줄을 모른다. 그래서 명령 앞에 자리를 적고, 패닉이 그것을 읽는다.
//   값도 분기도 만들지 않는 낱말은 건너뛴다. 계약 검사는 제 글에 op 과 줄을 이미 붙이므로 자리를 비운다(`expect` 는 아니다).
void cbe_at(low_out_t *o, const low_ir_t *ir, const low_ir_def_t *d, const low_ir_ins_t *in, bool fast) {
    if (!cbe_places_traps()) return;
    switch (in->w) {
        case IRW_CONST: case IRW_FCONST: case IRW_LOAD: case IRW_DROP: case IRW_BR: case IRW_BRZ:
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_AND: case IRW_OR: case IRW_NOT: return;
        default: break;
    }
    if (!in->line || (in->w == IRW_ASSERT && !(in->a & 4))) low_puts(o, fast ? "    lw_at = 0;\n" : "    lw_where = 0;\n");
    else low_fpf(o, "    {} = \"op `{}`, line {}{}\";\n", proven_arg_cstr(fast ? "lw_at" : "lw_where"), low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned)in->line),
                 proven_arg_cstr(in->gct ? ", while evaluating a contract" : ""));
    proven_u32 ln_ = 0; proven_u16 fid_ = 0;
    cbe_line(o, ir, in, &ln_, &fid_);   // 적은 줄만큼 밀린 `#line` 을 다시 못 박는다
}
// ★ 몸이 끝나면 자리표를 **되돌린다**. `#line` 은 전처리기 상태라 함수 경계를 안 지킨다 —
//   되돌리지 않으면 그 뒤의 **글루 코드**(FFI 감싸개·디스패처·`main`)가 앞 함수의 `.low`
//   파일에 **없는 줄 번호**로 붙는다(실측: 9 줄짜리 파일의 `149` 줄). 생성물은 생성물이라고
//   말하는 편이 남의 파일을 가리키는 것보다 정직하다.
void cbe_put_sym(low_out_t *o, const low_ir_def_t *d) {
    if (d->canon_of) d = (const low_ir_def_t *)d->canon_of;   // ★ 내용이 같은 def 은 **한 심볼**이다 (RFC-0012 dedup)
    for (proven_size_t i = 0; i < d->name.size; i++)
        // ★ `.`(이름공간) 과 `#`(단형화 인스턴스, RFC-0021) 둘 다 C 식별자에 못 온다.
        //   해시가 뒤에 붙으므로 정제로 잃은 단사성은 **회복된다**.
        low_putc(o, (d->name.ptr[i] == (proven_u8)'.' || d->name.ptr[i] == (proven_u8)'#' || d->name.ptr[i] == (proven_u8)':' || d->name.ptr[i] == (proven_u8)'~')
              ? '_' : (int)d->name.ptr[i]);   // ★ `:` — 로컬 op 의 `<바깥>::<로컬>`(RFC-0121)
    // ★★★ **액터 핸들러의 이름은 이름만으로 유일하지 않다.**
    //   IR 은 이미 그걸 안다 — `send` 는 핸들러를 **수신자의 타입 안에서** 찾는다(그게 아니면
    //   두 액터가 같은 이름의 핸들러를 조용히 공유한다). 그런데 **뒤끝은 그걸 몰랐다**:
    //   두 액터의 `init` 이 **한 C 심볼**이 되어 네이티브 빌드가 `redefinition` 으로 죽었다.
    //   앞이 고쳐진 병이 뒤에 남아 있었다 — **같은 뜻이 두 곳에서 읽히면 두 곳이 갈린다**(교훈 7).
    //   ⇒ 심볼 해시는 **이름 + 소속 액터**의 것이다.
    proven_u8 h[32];
    proven_u8 key[288];
    proven_size_t kn = 0;
    for (proven_size_t i = 0; i < d->name.size && kn < 256; i++) key[kn++] = (proven_u8)d->name.ptr[i];
    if (d->is_actor && d->nparams > 0) {
        key[kn++] = (proven_u8)'@';
        key[kn++] = (proven_u8)('0' + (d->param_sidx[0] % 10));
        key[kn++] = (proven_u8)('0' + ((d->param_sidx[0] / 10) % 10));
        // ★ W-20261210-0931 — 두 자리뿐이라 액터 5 번과 105 번의 같은 이름 핸들러가 **한 C 심볼**이 되어 네이티브가 redefinition 으로
        //   죽었다(구조체 표가 32 칸이던 동안은 닿지 않았다). 100 부터 남은 자리를 잇는다 — 100 미만의 심볼은 그대로다.
        for (unsigned long r_ = (unsigned long)d->param_sidx[0] / 100; r_; r_ /= 10) key[kn++] = (proven_u8)('0' + r_ % 10);
    }
    // ★★★ **그리고 이제 이름은 모듈 안에서만 유일하다** (RFC-0060 재개 · 단계 U ③, 2026-08-06).
    //   다른 모듈끼리 같은 이름을 허용했으므로, `qual_a.pick` 과 `qual_b.pick` 은 **다른 op** 이다.
    //   그런데 심볼 키가 이름(+액터)뿐이라 **한 C 심볼**이 되어 네이티브가 redefinition 으로 죽었다.
    //   ⇒ 위 액터 때와 **같은 병의 세 번째 얼굴**이다(앞: 자격 이름 정제 · 액터 핸들러):
    //     **앞이 가르는 것을 뒤끝도 갈라야 한다.** 골든의 차등 훑기가 그 자리를 잡았다.
    if (d->owner_mod.size) {
        key[kn++] = (proven_u8)'/';
        for (proven_size_t i = 0; i < d->owner_mod.size && kn < 280; i++)
            key[kn++] = (proven_u8)d->owner_mod.ptr[i];
    }
    low_blake3_256(key, kn, h);
    low_puts(o, "__");
    for (int i = 0; i < 8; i++) low_fpf(o, "{:02x}", PROVEN_ARG((unsigned)(h[i])));
}

// every IR word is emittable now; refs use release semantics (real C pointers,
// no frame-generation verifier — the VM owns dynamic verification)
// ★ C 에서 `-9223372036854775808ll` 은 **부호 없는 상수의 부정**이다(경고).
//   생성된 코드도 **경고 0** 이어야 한다 — 이 프로젝트가 자기 코드에 요구하는 것과 같다.
//   (세 번째 진짜 프로그램을 컴파일하다 드러났다: `--emit-c` 가 낸 C 가 경고를 여섯 개 냈다.)
void cbe_put_i64(low_out_t *out, proven_i64 v) {
    if (v == INT64_MIN) low_puts(out, "(-9223372036854775807ll - 1)");
    else low_fpf(out, "{}ll", PROVEN_ARG((long long)((long long)v)));
}
// ★★★★★ **이 뒤끝이 아직 못 내는 옵코드** (2026-08-07).
//
//   여기 없으면 태그 경로의 `switch` 가 그 명령을 **조용히 지나친다** — `default:` 가 없다.
//   그러면 스택이 어긋난 채로 다음 명령이 돌고, 프로그램은 **틀린 답을 내거나 패닉한다.**
//   실측(`tests/vm_tty.low`): VM 은 셋 다 0 인데 네이티브는 `tty_raw` 가 **1**(터미널이
//   아닌데 raw 진입 성공이라고 말한다)이고 `tty_size`·`tty_read` 는
//   *"panic: is_some needs an option"* 으로 죽었다 — 옵션을 낼 자리에 아무것도 안 밀었으니까.
//
//   ☞ 그리고 **컴파일러가 처음부터 말하고 있었다**: 이 파일을 빌드하면 gcc 가
//     `enumeration value 'IRW_TTYSIZE' not handled in switch [-Wswitch]` 를 낸다.
//     경고가 옳았고 아무도 안 읽었다. **읽히지 않는 경고는 없는 경고다.**
//
//   ⇒ 담고 있으면 그 op 을 **방출하지 않고 W-CBE-SKIP 으로 말한다**. 없는 것을 있는 척하지
//     않는 것이 이 저장소의 규율이고(PRINCIPLES.md §0 교훈 2), 그래야 차등 검증도 **못 본다는
//     사실을 본다**. 구현하는 것은 별개의 일이고, 그때 이 목록에서 지운다.
//   ★ 목록은 **실측이 있는 것만** 담는다. `IRW_RMARK`·`IRW_RRESET` 도 이 파일에 case 가
//     없지만(같은 -Wswitch 경고가 난다) **네이티브 region 은 실제로 옳은 답을 낸다**
//     (`vm_region.low`: reuse = 99000 · many 통과). 그래서 넣지 않았다 — 넣었더니 통과하던
//     비교가 *"네이티브에 없음"* 으로 바뀌었다. **경고가 곧 결함은 아니고, 결함인지는 돌려
//     봐야 안다.** 그 둘은 남은 관찰로 적어 둔다(vm_region.low 주석).
bool cbe_op_unsupported(low_irw_t w) {
    (void)w;
    return false;   // ★ 지금은 없다 — tty 셋은 2026-08-07 에 구현했다(위 lw_tty_* 참조)
}
bool cbe_emittable(const low_ir_def_t *d) {
    // ★★★ **크기는 방출 여부의 이유가 아니다** (X-0028 · WO-0205). 전에는 명령 4096 이 넘으면
    //   그 op 은 네이티브 빌드에서 **통째로 빠졌다** — VM 에서만 돌고, 두 백엔드의 대조(오라클)가
    //   그 자리를 아예 못 봤다. 그 수 역시 배열 크기였을 뿐이다(이제 명령 수만큼 잡는다).
    if (!d->lowered) return false;
    for (proven_size_t j = 0; j < d->ncode; j++)
        if (cbe_op_unsupported(d->code[j].w)) return false;
    return true;
}
// ★★★ **본문은 한 번만 찍는다** (RFC-0012 dedup) — 이름만 정본으로 바꾸면 같은 이름의 본문이 둘이 되어
//   C 가 redefinition 으로 죽는다. ★ 그러나 **디스패치 표에는 모든 op 이름이 남아야** 한다: 이름이 빠지면
//   네이티브가 그 op 을 못 부르고 **차등 검사가 그곳을 못 본다**(커버리지 게이트가 바로 그것을 잡았다).
//   표는 cbe_emittable 로, 본문 방출만 이 술어로 거른다 — 중복 이름은 정본 함수를 가리킨다.
bool cbe_emit_body(const low_ir_def_t *d) {
    return cbe_emittable(d) && !d->canon_of;
}


// ★ 레지스터 **클래스**(`reg`)와 **특정 레지스터**(`rax`…)를 GCC 제약으로 옮긴다.
//   모르는 레지스터는 **거절한다** — 조용히 `r` 로 떨어뜨리면 syscall 이 **틀린 레지스터**로 간다.
static const char *cbe_asm_constraint(proven_u8str_view_t r) {
    struct { const char *n, *c; } M[] = {
        { "reg", "r" }, { "rax", "a" }, { "rbx", "b" }, { "rcx", "c" },
        { "rdx", "d" }, { "rsi", "S" }, { "rdi", "D" },
    };
    for (proven_size_t i = 0; i < sizeof M / sizeof M[0]; i++)
        if (proven_u8str_view_eq(r, proven_u8str_view_from_cstr(M[i].n))) return M[i].c;
    return NULL;
}

// ★★★ **빌드 타깃과 대조한다** (RFC-0041, 2026-08-02 수리). 여기는 `"x86_64"` 를 **하드코딩**
//   하고 있었다 — 그래서 `--target cortex_m` 에서 옳은 asm 은 거절되고 x86 asm 은 통과했다.
//   앞단(low_ir)이 이미 같은 판정을 하므로 여기는 **백스톱**이다(두 곳이 같은 권위를 본다).
bool cbe_asm_target_ok(proven_u8str_view_t t) {
    return proven_u8str_view_eq(t, proven_u8str_view_from_cstr(low_ir_target()->name));
}

// 템플릿의 `{name}` → `%N`. GCC 는 **출력을 먼저** 센다.
void cbe_asm_tmpl(low_out_t *out, const low_ir_asm_t *A) {
    low_putc(out, '"');
    for (proven_size_t i = 0; i < A->tmpl.size; i++) {
        proven_byte_t ch = A->tmpl.ptr[i];
        if (ch == (proven_byte_t)'{' && i + 1 < A->tmpl.size &&
            A->tmpl.ptr[i + 1] == (proven_byte_t)'{') { low_putc(out, '{'); i++; continue; }
        if (ch == (proven_byte_t)'{') {
            proven_size_t j = i + 1;
            while (j < A->tmpl.size && A->tmpl.ptr[j] != (proven_byte_t)'}') j++;
            proven_u8str_view_t nm = { A->tmpl.ptr + i + 1, j - i - 1 };
            proven_size_t n = 0;
            for (proven_size_t k = 0; k < A->nops; k++) if (A->ops[k].is_out) {
                if (proven_u8str_view_eq(nm, A->ops[k].name)) goto found;
                n++;
            }
            for (proven_size_t k = 0; k < A->nops; k++) if (!A->ops[k].is_out) {
                if (proven_u8str_view_eq(nm, A->ops[k].name)) goto found;
                n++;
            }
        found:
            low_fpf(out, "%{}", PROVEN_ARG((size_t)((size_t)n)));
            i = j;
            continue;
        }
        // ★ Lowent 템플릿의 자리표시자는 **`{name}` 하나뿐**이다. 그러니 `%` 는 **글자 그대로**여야
        //   한다(`%cl` 같은 레지스터 이름). GCC 확장 asm 에서 그것은 `%%` 다 — **표기의 층은
        //   우리 것이고, 뒤끝의 철자는 뒤끝의 것이다.** 저자가 두 방언을 다 알 필요는 없다.
        if (ch == (proven_byte_t)'%')  { low_puts(out, "%%"); continue; }
        if (ch == (proven_byte_t)'\n') { low_puts(out, "\\n\\t"); continue; }
        if (ch == (proven_byte_t)'"')  { low_puts(out, "\\\""); continue; }
        if (ch == (proven_byte_t)'\\') { low_puts(out, "\\\\"); continue; }
        low_putc(out, (int)ch);
    }
    low_putc(out, '"');
}

void cbe_asm_stmt(low_out_t *out, const low_ir_asm_t *A) {
    low_puts(out, "    {\n");
    for (proven_size_t k = 0; k < A->nops; k++) {
        if (A->ops[k].is_out) low_fpf(out, "        unsigned long long a{} = 0;\n", PROVEN_ARG((size_t)((size_t)k)));
        else low_fpf(out, "        unsigned long long a{} = (unsigned long long)loc[{}].i;\n",
                     PROVEN_ARG((size_t)((size_t)k)), PROVEN_ARG((int)((int)A->ops[k].slot)));
    }
    low_puts(out, "        __asm__ __volatile__ (\n            ");
    cbe_asm_tmpl(out, A);
    low_puts(out, "\n            : ");
    { proven_size_t n = 0;
      for (proven_size_t k = 0; k < A->nops; k++) if (A->ops[k].is_out) {
          const char *cs = cbe_asm_constraint(A->ops[k].reg);
          // ★★★ **earlyclobber(`&`)** — 컴파일러는 템플릿을 **안 읽으므로**(low_ir.c: "asm 안을 못
          //   읽는다") 출력이 입력을 **다 읽기 전에** 쓰이는지 알 수 없다. `&` 없이 `"=r"` 이면 GCC 가
          //   출력 레지스터를 아직 살아있는 입력 레지스터에 겹쳐 할당할 수 있고, `mov {b},{r}` 같은
          //   write-before-read 템플릿이 그 입력을 뭉갠다(실측: `mov {b},{r}; add {a},{r}` 가 a+b 대신
          //   b+b). 출력을 항상 earlyclobber 로 내는 것이 보수적이고 **언제나 옳다**.
          low_fpf(out, "{}\"=&{}\"(a{})", proven_arg_cstr(n++ ? ", " : ""), proven_arg_cstr(cs ? cs : "r"), PROVEN_ARG((size_t)((size_t)k)));
      } }
    low_puts(out, "\n            : ");
    { proven_size_t n = 0;
      for (proven_size_t k = 0; k < A->nops; k++) if (!A->ops[k].is_out) {
          const char *cs = cbe_asm_constraint(A->ops[k].reg);
          low_fpf(out, "{}\"{}\"(a{})", proven_arg_cstr(n++ ? ", " : ""), proven_arg_cstr(cs ? cs : "r"), PROVEN_ARG((size_t)((size_t)k)));
      } }
    // ★ clobber 는 **프로그래머가 컴파일러에게 주는 약속**이다. 컴파일러는 그것을 **믿는다**
    //   (asm 안을 못 읽으니까). 틀리면 UB — asm 은 **검증 불가한 탈출구**다(RFC-0041 D7, 정직).
    low_puts(out, "\n            : ");
    { proven_size_t n = 0;
      for (proven_size_t k = 0; k < A->nclob; k++) {
          if (proven_u8str_view_eq(A->clob[k], proven_u8str_view_from_cstr("flags")))
              low_fpf(out, "{}\"cc\"", proven_arg_cstr(n++ ? ", " : ""));
          else low_fpf(out, "{}\"{}\"", proven_arg_cstr(n++ ? ", " : ""),
                       low_sv((const char *)A->clob[k].ptr, (int)A->clob[k].size));
      } }
    low_puts(out, ");\n");
    { bool has_out = false;
      for (proven_size_t k = 0; k < A->nops; k++) if (A->ops[k].is_out) {
          low_fpf(out, "        st[sp++] = lw_int((long long)a{});\n", PROVEN_ARG((size_t)((size_t)k)));
          has_out = true; break;
      }
      if (!has_out) low_puts(out, "        st[sp++] = lw_int(0);\n"); }
    low_puts(out, "    }\n");
}


// ★★ **이 op 은 트랩할 수 없고 반드시 끝나는가(RFC-0164 · RFC-0165).**
//   `low_ir.c` 의 `low_ir_mark_notrap` 과 같은 진실을 읽는다 — 증명된 무트랩 + 역방향 분기/재귀 순환 없음.
static void cbe_mark_pure(const low_ir_t *ir, bool *pure) {
    low_ir_mark_notrap(ir, pure);
}


// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **우리는 타입을 다 아는데, 백엔드에서 그것을 버리고 있었다.**
//
//   `fn clamp255 input a u64 . output u64 .` 이 이렇게 방출됐다:
//     · 값 하나가 **48바이트 태그 구조체**(`lowv`: tag·i·p·n·box·q)
//     · 함수마다 **`lowv st[256]`** = **12KB 스택 프레임** + `memset`
//     · **런타임 태그 검사**(`lw_want_int`) — 타입체커가 **이미 정적으로 증명한 것**을 다시
//
//   자연스러운 C 는 `uint64_t clamp255(uint64_t)` 다. 그리고 이 차이는 **LLVM 으로 가도
//   안 고쳐진다** — IR 이 동적이면 백엔드가 무엇이든 마찬가지다. 병은 **표현**에 있다.
//
//   ⇒ **스칼라 전용 op** — 파라미터·중간값·결과가 전부 정수인 op — 은 `long long` 으로
//     내린다. 태그도, 박스도, 12KB 프레임도 없다. `lowv` 판본은 **얇은 어댑터**로 남는다
//     (디스패치 표·다른 호출자가 그대로 산다).
//
//   ★ 안전은 어디서 오나: **타입체커가 강제한 것**만 믿는다. 그리고 **차등 스윕**이
//     VM 과 네이티브의 답을 250 op × 2400 벡터로 대조한다. 틀리면 **즉시 고발된다.**
// ★ **대조 스위치** — `--no-fast` 는 타입 하강을 끈다(`--flat` 이 나무를 끄는 것과 같은 규율).
bool g_no_fast;
void low_cbe_set_no_fast(bool v) { g_no_fast = v; }
// ★★★ **RFC-0109 단계 1 — 빠른 경로 안의 슬라이스는 원소 단위다** (WO-0178, 2026-09-03).
//   전에는 파라미터 슬라이스를 **바이트**로 받고 본문 첫머리의 `view.array`(IR 이 진입에서 씌운다)가
//   호출마다 `n % w` 를 검사하고 `/= w` 로 나눴으며, 호출하는 쪽은 `*= w` 로 되돌렸다 — 슬라이스 셋이면
//   호출마다 아홉 연산이다(WO-0177 실측: 3.7× 가운데 줄 단위로 평평하게 깔린 부분).
//   ⇒ 파라미터 슬롯이 **처음부터 원소 폭**(lez = w)이고, 같은 폭으로 보는 `view.array` 는 **항등**이다
//     (방출 0). 바이트→원소 검사는 **바이트가 원소가 되는 자리**에서만 난다: 태그 어댑터(LWV_SLICE 가
//     들어올 때) · 빠른 호출 자리(슬롯이 아직 바이트일 때) · 사용자가 쓴 `view_array`. 검사는 옮겨졌지
//     없어지지 않았다(RFC-0109 I2). IR 은 그대로다(I1 — 해시 불변).
//   `--no-elemsl` 은 대조 스위치다(`--no-fast` 와 같은 규율): 끄면 옛 규약 그대로 낸다.
void low_cbe_set_no_elemsl(bool v) { g_kc.no_elemsl = v; }
// ★ `--no-main` — **라이브러리로 낸다**(RFC-0063 D3). C 프로그램이 `main` 을 갖는다.
bool g_no_main;
void low_cbe_set_no_main(bool v) { g_no_main = v; }





// ★ 각 def 이 **무엇을 돌려주는가**(정수인가 감싼 값인가) — 호출자가 스택을 고르려면
//   그것을 **정적으로** 알아야 한다. 시뮬레이터가 채운다.
proven_size_t g_cur_di = 0;   // ★ 지금 내리는 def — 반환 모양을 고르는 데 쓴다
// ★★★ **호출 규약: 안 쓰는 것은 넘기지 않는다** (2026-07-27 벤치).
//   빠른 경로는 늘 **일곱 개**의 배열 포인터를 넘겼다(ai·as·af·ar·ab·ao·av). 정수 하나만 받는
//   op 도 호출 자리마다 일곱 배열을 **짓고** 넘겼다 — 주소를 넘기니 그 배열들은 레지스터에
//   못 남고 메모리에 서야 한다. 재귀에서 그 값이 그대로 드러났다.
//   ⇒ **본문이 실제로 만지는 것만** 넘긴다. 여기서도 종류를 새로 추론하지 않는다 —
//     본문을 먼저 만들고 **방출된 글자**를 본다(교훈 7: 추론을 두 벌로 지으면 갈린다).
// ★★★★★ **여덟 번째 칸 — 레코드의 슬라이스 필드** (RFC-0106 단계 1).
//   스칼라 필드는 64 바이트 버퍼에, **슬라이스 필드는 이 평행 칸**에 산다.
//   `rsl[파라미터 * K_REC_MAX + 슬롯]` — 평평하게 둔다(C 시그니처가 단순해진다).
unsigned *g_argmask;   // ★ W-20261209-1712 — op 마다의 표는 g_optab_n 칸(low_kind.h · low_optabs_fit)
// ★★★ **울릴 수 없는 검사는 비용만이다** (2026-07-27 벤치).
//   호출 깊이 원장(`lw_depth`)은 진짜 보장이다 — 무한 재귀를 스택 붕괴 대신 **패닉**으로
//   바꾸고, 스레드마다 따로 센다(DRF). 골든이 그것을 지킨다(deep 5000 → 패닉). **안 없앤다.**
//   그러나 **재귀가 불가능한 op** 에서는 그 검사가 결코 울리지 않는다: 호출 그래프에 사이클이
//   없으면 사슬 길이는 def 개수로 정적으로 묶인다. 그런 자리의 증감은 순전히 비용이다
//   (게다가 메모리 의존 사슬이라 호출을 직렬화한다 — 실측 fib 의 격차 대부분이 이것이었다).
//   ⇒ **사이클에 속한 def 에만** 원장을 둔다. 판정을 못 하면(간접 호출 등) **두는 쪽**이다.
bool *g_needdepth;
proven_u16 *g_flat;   // 부르는 자리에 펼칠 처리기인가(cbe_mark_flat)
// ★ `cbe_inline_hint` 가 op 의 크기를 물어보려면 IR 이 필요하다 — 계획 단계에서 받아 둔다.
const low_ir_t *g_ir_for_inline;
// ★★★★★ **벡터 스택은 쓰는 만큼만** (2026-08-16, 메모리 축 측정이 찾았다).
//   `lw_v vs[16]` 은 **1024 바이트**다(`lw_v` = 64 B 공용체 × 16 칸). 4 레인 내적 하나가
//   프레임 **1,744 B** 를 쓰고 있었고 — 그 커널은 바로 전날 ×3.20 → ×1.12 로 빨라진 것이다.
//   **속도와 발자국이 반대로 움직였는데 축이 비어 있어서 안 보였다.**
//   ⇒ 이 함수가 **밀어 넣는 자리의 수**를 세어 그만큼만 잡는다.
//   ★ 건전성: 세는 것은 **밀어 넣는 자리의 수**이고, 스택 기계에서 동시에 살아 있는 벡터는
//     그보다 많을 수 없다(루프 안의 한 자리는 매 바퀴 밀고 빼므로 한 칸만 쓴다). 그래서
//     `g_vspush <= 16` 이면 이 크기는 **정확한 상계**이고 검사가 할 일이 없다.
//   ★★ 열여섯을 넘겨 **잘라 낸 함수에만** 넘침 검사를 낸다(`@@VSG@@` 자리표). 거기서는
//     상계가 아니므로 조용히 남의 바이트를 밟는 대신 **말하고 멈춰야** 한다 — 이 저장소가
//     가장 무서워하는 것이 *조용히 틀린 답*이고, 크기 최적화는 그것을 만들기 딱 좋은 자리다.
//     ☞ 검사를 **모든** 함수에 두었더니 simd 가 ×1.12 → ×1.17 로 느려졌다(루프 안의 분기
//       둘). 안 넘칠 수 있음을 아는 자리에까지 검사를 두는 것은 보수가 아니라 **낭비**다.
int g_vspush;
// ★★★★★ **칸 크기도 쓰는 만큼만** (2026-08-18 — 명령 수 축이 가리킨 자리).
//   `vs[]` 의 **칸 수**는 2026-08-16 에 줄였는데 **칸 크기**는 64 B 고정이었다:
//   `lw_v` 가 최대 폭(u8×64)에 맞춘 공용체라, `vec u32 4`(16 B)만 쓰는 프로그램도
//   칸마다 **네 배**를 잡는다. 그리고 그 크기가 속도까지 먹는다 — 64 B 원소 배열은
//   GCC 가 **스칼라 치환(SRA)을 포기**해서 값이 레지스터에 못 산다(§9-4 의 되돌린
//   시도가 가르쳐 준 것: 슬롯의 주소를 취하면 진다).
//   ⇒ 유닛이 **실제로 쓰는** 최대 폭으로 칸을 만든다. simd 처럼 16 B 면 칸이 16 B 다.
//   ★ 건전성: 벡터의 출처는 `splat`·`load`·벡터 파라미터뿐이고(나머지는 거기서 파생),
//     셋 다 폭이 **컴파일 시 상수**다. 그러니 이 최댓값은 상계가 아니라 **정확한 폭**이다.
//   ★★ 2의 거듭제곱으로 올린다(공용체 배열 길이가 정수여야 한다) · 하한 8 · 상한 64.
int g_vbytes = 64;
// ★★★★★ **레코드 풀도 쓰는 만큼만** (2026-08-18 — `lw_v` 와 **같은 수법**).
//   `lw_recs[4096]` 은 **1,605,632 B** 다(`lowrec` 392 B × 4096). 그리고 그것이
//   hosted 빌드 bss 1,736,704 B 의 **92%** 다 — 레코드를 하나도 안 만드는 프로그램도
//   그대로 짊어진다(메모리 문서 §2 가 적어 둔 그 수).
//   ★ 레코드를 만드는 것은 `lw_make` 뿐이고 그것은 **태그 경로**다. 유닛의 모든 op 이
//     하강했으면(`--why-slow` 가 0 을 찍는 그 상태) 도달할 수 없다.
//   ★★ 그래도 **가드에 기댄다**: `lw_nrec >= lw_reclim` 이 이미 있으므로, 내 판정이 틀려
//     누군가 레코드를 만들면 **조용히 남의 바이트를 밟는 대신 말하고 멈춘다**.
//     크기 최적화는 *조용히 틀린 답*을 만들기 딱 좋은 자리라 이 순서가 중요하다.
//   ★★★ 동시성 유닛은 **제외한다**: 워커마다 풀을 **서로소 구간으로 쪼개 쓰므로**
//     (`T->rb/rl`) 작은 풀은 그 분할을 못 견딘다. 판정을 못 하면 **두는 쪽**이다.

// ★★★ **argv 슬라이스 버퍼는 안 줄인다 — 세 봤고, 상계가 안 선다** (2026-08-18, 되돌림).
//   `sbufs[16][8192]` 은 131,072 B 라 레코드 풀 다음으로 큰 자리다. 그래서 칸 수를
//   *유닛의 슬라이스 파라미터 최대 개수*로 잡아 봤다(matmul 3 · simd 2). **차등 스윕이
//   즉시 잡았다**: `native cannot read argument: [128]`.
//   ☞ 이유가 구조적이다: **디스패처는 어느 op 을 부를지 모르는 채로 argv 를 읽는다.**
//     인자 변환이 op 선택보다 먼저이므로 "이 op 은 슬라이스를 둘만 받는다" 는 사실을
//     그 자리에서 쓸 수가 없다. 내 상계는 *op 별* 사실인데 버퍼는 *유닛 전체*의 것이었다.
//   ★★ 그리고 **실패가 조용하다**: 칸이 모자라면 `[128]` 이 아래 정수 분기로 떨어져
//     `strtoll("[128]")` = **0** 이 된다. 틀린 값을 조용히 넘기는 자리다 —
//     이 저장소가 가장 무서워하는 종류이고, 131 KB 는 그 값을 치를 만하지 않다.
//   ⇒ 줄이려면 먼저 **디스패처가 op 을 먼저 고르고 인자를 읽게** 바꿔야 한다. 별도 일감.
int g_recpool = 4096;
// ★ **박스 풀도 같은 판정**이다(2026-08-18). `lw_boxes[4096]` = 196,608 B 이고, 박스를
//   만드는 것은 `lw_wrap_some/ok` 등 **태그 경로**뿐이며 가드도 같은 모양으로 이미 있다
//   (`lw_nbox >= lw_boxlim` → panic). 그래서 판정을 나누지 않고 **한 곳에서** 정한다 —
//   나누면 두 벌이 되고, 두 벌은 갈린다(교훈 7).
int g_boxpool = (int)LOW_BOXPOOL;
static void cbe_mark_pools(const low_ir_t *ir, const bool *sc) {
    g_recpool = 4096; g_boxpool = (int)LOW_BOXPOOL;
    if (cbe_uses_conc(ir)) return;   // 워커가 풀을 **서로소 구간**으로 쪼갠다 — 작은 풀은 못 견딘다
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++)
        if (ir->defs[i].lowered && !sc[i]) return;      // 태그로 떨어진 op 이 하나라도 있으면 그대로
    g_recpool = 64; g_boxpool = 64;
}
static void cbe_mark_vbytes(const low_ir_t *ir) {
    int mx = 0;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (d->lowered && d->code)
            for (proven_size_t j = 0; j < d->ncode; j++) {
                low_irw_t w = d->code[j].w;
                if (w != IRW_SPLAT && w != IRW_VLOAD && w != IRW_VSTORE) continue;
                int ln = (int)((d->code[j].a >> 8) & 0xff), ez = (int)(d->code[j].a & 0xff);
                if (ln > 0 && ln <= 64 && ez > 0 && ez <= 8 && ln * ez > mx) mx = ln * ez;
            }
        for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++)
            if ((d->param_vec >> q) & 1u) {
                int ln = (int)d->param_vlanes[q], ez = (int)d->param_ebits[q];
                if (ln > 0 && ez > 0 && ln * ez > mx) mx = ln * ez;
            }
    }
    int p = 8; while (p < mx) p <<= 1;
    g_vbytes = p > 64 ? 64 : p;
}
// ★★ 2026-12-07 (W-20261207-2128 · 받은편지함 «zero-init» ②) — **아무것도 부르지 않는 op 은 스택 예산을 쓰지 않고 읽기만 한다.**
//   예산(lw_sbytes)은 «이 부름 사슬에 살아 있는 나열 · 구조체 바이트» 다. 더한 값은 이 op 이 부르는 쪽만 읽는다 — 부르는 것이
//   없으면 더하고 · 견주고 · 되돌리는 세 걸음은 «lw_sbytes + N > 한도» 를 보는 것과 **같은 판정**이다(멈추는 자리가 같다 · VM 그대로).
//   차이는 TLS **쓰기**가 없어지는 것: 쓰기는 C 컴파일러에게 전역 부작용이라, 답을 안 쓰는 순수 op 의 부름을 지우지 못하게 했다.
//   «부른다» 는 넓게 본다 — Lowent 코드가 이 흐름에서 돌 수 있는 낱말 모두(부름 · C 부름 · 함수 값 · 액터 · 과업 · 채널 · 양보 · asm).
bool cbe_sb_leaf(const low_ir_def_t *d) {
    for (proven_size_t k = 0; k < d->ncode; k++)
        switch (d->code[k].w) {
        case IRW_CALL: case IRW_EXTERN: case IRW_FNREF: case IRW_ASEND: case IRW_TASEND: case IRW_NSEND:
        case IRW_DRAIN: case IRW_SCHED: case IRW_TSPAWN: case IRW_YIELD: case IRW_AWAIT: case IRW_CHSEND:
        case IRW_CHRECV: case IRW_CANCELSCOPE: case IRW_ASM: case IRW_MANY: case IRW_MALL: case IRW_PSPAWN:
            return false;
        default: break;
        }
    return true;
}
void cbe_sb_enter(low_out_t *out, const low_ir_def_t *d, const char *ind) {
    const size_t nb = (size_t)d->lbuf_size + (size_t)d->wbytes;
    if (cbe_sb_leaf(d))
        low_fpf(out, "{}if (LW_UNLIKELY(lw_sbytes + {}L > LW_SBUDGET)) lw_panic(\"the list literals and struct values living on this call chain need more than the stack budget "
                     "(RFC-0135 · RFC-0132 P4e) — keep a recursion with local lists or structs shallow, or take them from an allocator\");\n",
                proven_arg_cstr(ind), PROVEN_ARG(nb));
    else
        low_fpf(out, "{}long lw_sbg_ __attribute__((cleanup(lw_sb_restore))) = lw_sbytes;\n"
                     "    if (LW_UNLIKELY((lw_sbytes += {}L) > LW_SBUDGET)) lw_panic(\"the list literals and struct values living on this call chain need more than the stack budget "
                     "(RFC-0135 · RFC-0132 P4e) — keep a recursion with local lists or structs shallow, or take them from an allocator\");\n",
                proven_arg_cstr(ind), PROVEN_ARG(nb));
}
void cbe_mark_depth(const low_ir_t *ir) {
    // ★★ W-20261209-1712 — 셈은 low_depth.c(그 머리 주석). 전에는 여기서 op × op 표에 도달 폐포를 지었다(N² 칸 · N³ 셈).
    //   옛 셈의 뜻은 그대로 셋이다: 재귀(자기에게 돌아온다)는 센다 · 세는 op 과 부름으로 이어진 덩어리는 위아래로 모두 센다
    //   (VM 은 사슬 전체를 센다 — W-20261110-2349 · 소유자 «가» · docs/known-defects/depth-leaf-call-off-by-one.md) ·
    //   내용이 같아 한 심볼이 되는 def(canon_of)는 같이 센다(골든 localop) · 재귀 없는 덩어리도 사슬이 128 을 넘을 수 있으면
    //   모두 센다(VM 의 한도). 옛 셈과 같은 답인지는 tests/run_tests.c 가 무작위 그래프로 맞댄다.
    proven_size_t n = ir->ndefs < g_optab_n ? ir->ndefs : g_optab_n;
    if (!n) return;
    size_t ne = 0;
    for (proven_size_t i = 0; i < n; i++)
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++) {
            const low_irw_t w_ = ir->defs[i].code[k].w;
            if (w_ == IRW_CALL || w_ == IRW_ASEND || w_ == IRW_TASEND) ne++;
        }
    size_t *off = (size_t *)low_alloc((n + 1) * sizeof *off), *dst = (size_t *)low_alloc((ne ? ne : 1) * sizeof *dst);
    size_t *canon = (size_t *)low_alloc(n * sizeof *canon);
    if (!off || !dst || !canon) {   // 모자라면 모두 센다(두는 쪽 — 답은 같고 느릴 뿐)
        for (proven_size_t i = 0; i < n; i++) g_needdepth[i] = true;
        low_free(off); low_free(dst); low_free(canon); return;
    }
    size_t m = 0;
    for (proven_size_t i = 0; i < n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        g_needdepth[i] = false; off[i] = m;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_irw_t w_ = d->code[k].w;
            // ★ 2026-11-10 (W-20261110-2349) — `drain` · `schedule` 은 처리 코드를 이 op 의 깊이 + 1 에서 돌린다(VM 과 같이).
            //   그 깊이를 전역에 적으려면 이 op 이 깊이를 알아야 한다 ⇒ 센다. `spawn send` 는 그 처리 코드로 가는 간선이다.
            if (w_ == IRW_DRAIN || w_ == IRW_SCHED) { g_needdepth[i] = true; continue; }
            if (w_ != IRW_CALL && w_ != IRW_ASEND && w_ != IRW_TASEND) continue;
            proven_size_t c = IR_CALL_IDX(d->code[k].a);
            if (c >= n) { g_needdepth[i] = true; continue; }   // 모르는 대상 = 있다고 친다
            dst[m++] = c;
        }
        const low_ir_def_t *cd = (const low_ir_def_t *)d->canon_of;
        canon[i] = cd ? (size_t)(cd - ir->defs) : (size_t)-1;
    }
    off[n] = m;
    (void)low_depth_solve(n, off, dst, canon, g_needdepth);   // 모자라면 모두 센다(위와 같다)
    low_free(off); low_free(dst); low_free(canon);
}
// ★★★ **정수만 돌려주는 op 은 정수로 돌려준다** (2026-07-27 벤치).
//
//   반환은 늘 `lw_r` 였다 — `long long v; double f; lw_sl s; long long r[8]; int tag;` = **104 바이트**.
//   그것을 **값으로** 돌려주니 호출마다 그 크기의 복사(그리고 숨은 반환 슬롯 포인터)가 섰다.
//   재귀가 잦은 코드에서 이게 지배적이었다: fib 가 C 의 **10.7배**였는데 반환만 스칼라로 바꾸니
//   **3.6배**가 됐다(같은 답, 같은 검사).
//   ⇒ 반환 종류는 이미 `g_kc.retk` 가 안다. **새 추론을 짓지 않고** 그것을 읽는다 — 정수면 정수로.
bool cbe_ret_scalar(proven_size_t di) { return di < g_optab_n && g_kc.retk[di] == K_INT; }
// ★★★★ 2026-12-28 (W-20261228-2009) — **싼 값 · 슬라이스 · 부동도 레지스터로 돌려준다.** 전엔 정수 말고는 모두 `lw_r`(88 바이트 안팎)로 돌려줬다: 숨은 자리에 적고, 부른 쪽이
//   통째로 두세 번 베꼈다. 8 바이트씩 방금 적은 것을 16 바이트씩 되읽으니 CPU 의 «적은 것 바로 넘겨받기» 가 빗나가, 할당기의 빠른 길에서 시간의 절반이 거기였다
//   (받고 돌려주기 2 천만 쌍: 0.600 → 0.299 초). ⇒ 답의 종류가 필요로 하는 칸만 싣는 꼴을 고른다. 레코드 · 겹 option · 128 비트는 그대로 `lw_r` 이다.
//   OS = 슬라이스(또는 마디의 뷰)를 싼 option: 주소가 `lw_none_b` 면 none — 어떤 슬라이스도 그 자리를 가리킬 수 없다.
//   OI = 수를 싼 option · result: (값, 태그).
cbe_rc_t cbe_ret_class(proven_size_t di) {
    if (di >= g_optab_n) return CBE_RC_FULL;
    const kind_t k = g_kc.retk[di];
    if (k == K_INT) return CBE_RC_INT;
    if (k == K_FLT) return CBE_RC_FL;
    if (k == K_OPTSL) return CBE_RC_OS;
    if (k == K_OPT) return g_kc.retnode[di] ? CBE_RC_OS : g_kc.retopt[di] ? CBE_RC_FULL : CBE_RC_OI;
    if (k == K_SL || k == K_ROWS || k >= K_VIEW) return CBE_RC_SL;
    return CBE_RC_FULL;
}
const char *cbe_rc_ctype(proven_size_t di) {
    switch (cbe_ret_class(di)) {
        case CBE_RC_INT: return "long long";
        case CBE_RC_FL:  return "double";
        case CBE_RC_OS: case CBE_RC_SL: return "lw_sl";
        case CBE_RC_OI:  return "lw_oi";
        default:         return "lw_r";
    }
}
// 부름의 앞뒤: 돌려받은 꼴을 `lw_r` 의 쓰는 칸에 펼친다. iv = 정수 답을 담을 이름(없으면 r 의 v 에). zero = 나머지 칸도 0 으로(경계 어댑터가 통째로 읽는다).
void cbe_put_ret_open(low_out_t *out, proven_size_t di, const char *iv, const char *r, bool zero) {
    const cbe_rc_t rc = cbe_ret_class(di);
    if (rc == CBE_RC_INT && iv) { low_fpf(out, "long long {} = lw_s_", proven_arg_cstr(iv)); return; }
    if (rc == CBE_RC_FULL) { low_fpf(out, "lw_r {} = lw_s_", proven_arg_cstr(r)); return; }
    low_fpf(out, "lw_r {}{}; ", proven_arg_cstr(r), proven_arg_cstr(zero ? " = {0}" : ""));
    if (rc == CBE_RC_INT) low_fpf(out, "{}.v = lw_s_", proven_arg_cstr(r));
    else if (rc == CBE_RC_FL) low_fpf(out, "{}.tag = 5; {}.f = lw_s_", proven_arg_cstr(r), proven_arg_cstr(r));
    else low_fpf(out, "{{ {} q_ = lw_s_", proven_arg_cstr(cbe_rc_ctype(di)));
}
void cbe_put_ret_close(low_out_t *out, proven_size_t di, const char *r) {
    const proven_arg_t R = proven_arg_cstr(r);
    switch (cbe_ret_class(di)) {
        case CBE_RC_OS: low_fpf(out, "; {}.v = 0; {}.s.p = q_.p; {}.s.n = q_.n; {}.tag = q_.p == lw_none_b ? 2 : 1; }}\n", R, R, R, R); break;
        case CBE_RC_OI: low_fpf(out, "; {}.v = q_.v; {}.tag = q_.tag; }}\n", R, R); break;
        case CBE_RC_SL: {
            const kind_t k = g_kc.retk[di];
            low_fpf(out, "; {}.v = {}; {}.s = q_; {}.tag = {}; }}\n", R, PROVEN_ARG((int)(k >= K_SVIEW ? k - K_SVIEW : k >= K_VIEW ? k - K_VIEW : 0)), R, R,
                    PROVEN_ARG((int)(k >= K_SVIEW ? 9 : k >= K_VIEW ? 8 : 6)));
            break; }
        default: low_puts(out, ";\n"); break;
    }
}
// 닿지 않는 끝 — 종류에 맞는 빈 답
void cbe_put_ret_zero(low_out_t *out, proven_size_t di) {
    switch (cbe_ret_class(di)) {
        case CBE_RC_OS: case CBE_RC_SL: low_puts(out, "    { lw_sl q_ = {0, 0}; lw_depth--; return q_; }\n"); break;
        case CBE_RC_OI: low_puts(out, "    { lw_oi q_ = {0, 0}; lw_depth--; return q_; }\n"); break;
        default:        low_puts(out, "    { lw_depth--; return 0; }\n"); break;
    }
}
// 싼 값 하나를 옮긴다 — 그 종류가 쓰는 칸만(통째로 옮기면 위의 까닭으로 느리다). ve · fl 은 그 자리의 표식(레코드 번호+1 · 뷰).
void cbe_put_opt_copy(low_out_t *out, const low_ir_t *ir, const char *to, const char *from, kind_t k, kx_t ve, unsigned char fl) {
    const proven_arg_t T = proven_arg_cstr(to), F = proven_arg_cstr(from);
    low_fpf(out, "{}.tag = {}.tag; {}.v = {}.v;", T, F, T, F);
    if (k == K_OPT2) low_fpf(out, " {}.t2 = {}.t2;", T, F);
    else if (k == K_OPTSL || (ve && fl)) low_fpf(out, " {}.s.p = {}.s.p; {}.s.n = {}.s.n;", T, F, T, F);
    else if (ve) low_fpf(out, " memcpy({}.r, {}.r, {});", T, F, PROVEN_ARG((unsigned)ir->structs[kc_sx_emit(ve - 1)].total));
}
// ★ 2026-11-03 (W-20261103-1518) — K_OPT 반환이 **마디의 뷰**(할당기 바이트 위 그림자 — cbe_nodeview)를 쌌으면 그 그림자 번호+1(0 = 아니다).
//   g_kc.retopt(레코드)와 따로 둔다: 받는 쪽이 그 값을 레코드로 벗기면 안 된다(2026-11-01 의 vm_vecgen `at`). 값은 lw_r 의 .s(주소, 바이트 수)다.
// ★★ 2026-10-31 (W-20261031-1610) — **돌려주는 슬라이스의 원소 폭 · 표식**(부동 · 부호). 전에는 폭 1 의 바이트 슬라이스만 돌려줄 수 있었다 — 받는 쪽이
//   폭을 몰라 `index` 가 바이트로 읽었기 때문이다(VM ≠ native). 이제 op 마다 적어 두고 부르는 쪽 · 경계 어댑터가 그것을 읽는다.
// ★★★ **도구는 자기가 못 하는 일을 말해야 한다.** 어떤 op 이 왜 느린 경로에 남았는지
//   물어볼 수 없으면, 그 목록은 **아무도 줄이지 못한다**(그리고 아무도 재지 않는다).
char (*g_why)[96];
const char **g_rv_why;
bool g_no_rvsdg;
bool g_why_on;
void low_cbe_why(bool on) { g_why_on = on; }
const char *low_cbe_why_of(proven_size_t i) { return (i < g_optab_n) ? g_why[i] : ""; }
void low_cbe_set_no_rvsdg(bool v) { g_no_rvsdg = v; }
const char *low_cbe_rv_why_of(proven_size_t i) { return (i < g_optab_n) ? g_rv_why[i] : NULL; }
// 호출을 타고 전파한다 — 변형 op 을 부르는(구조체 파라미터 있는) op 도 변형이다(고정점).
//   ★ **cbe_mark_scalar 보다 먼저** 돌려야 한다: 종류 시뮬레이터의 자격 판정(호출지의
//     "홈 없는 구조체 변형" 거절)이 이 술어를 읽으므로, 자격과 방출이 **같은 값**을 봐야
//     `rloc[-1]` 같은 방출을 막는다.
static void cbe_mark_pmut(const low_ir_t *ir) {
    g_kc.pmut_ir = ir;
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++)
        g_kc.pmut[i] = cbe_pmut_direct(&ir->defs[i]);
    for (bool changed = true; changed; ) {
        changed = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (g_kc.pmut[i] || !d->param_struct) continue;
            for (proven_size_t k = 0; k < d->ncode; k++) {
                // ★ 값 `send` = IRW_CALL(핸들러로 하강). 핸들러가 변형이면 이 op 도 변형이다.
                if (d->code[k].w != IRW_CALL) continue;
                proven_size_t c = IR_CALL_IDX(d->code[k].a);
                if (c < ir->ndefs && c < g_optab_n && g_kc.pmut[c]) { g_kc.pmut[i] = true; changed = true; break; }
            }
        }
    }
    g_kc.pmut_ready = true;
}


unsigned long long *g_aderef, *g_aunp; proven_size_t g_aderef_cap, g_aunp_cap;   // ★ W-20261210-2240 — op × g_kc.aw 낱말(액터 서수의 비트) · 액터 상태 sidx 의 비트 — 칸을 거쳐 말한다 · 풀어 든다(★ B1 — 방출기만 쓴다 · «담을 수 있다» 는 g_kc.acap)
// 풀어 든 사본과 칸을 거친 원본이 한 op 에서 같은 액터인가(아래 cbe_mark_aref).
bool cbe_aoverlap(proven_size_t i) {
    if (i >= g_kc.aops || !g_aunp || !g_aderef) return false;
    for (proven_size_t w_ = 0; w_ < g_kc.aw; w_++) if (g_aunp[i * g_kc.aw + w_] & g_aderef[i * g_kc.aw + w_]) return true;
    return false;
}
bool *g_abox;         // 이 op(이나 그것이 부르는 op)이 태그 쪽 액터 레코드를 짓는다(빠른 경로의 `spawn` — 아래 cbe_abox)
// ★★★ 2026-11-10 (W-20261110-1548 · 2 단계 2a, 소유자 «(b)») — **빠른 경로의 `spawn send`**. 이 op 이 띄운 액터(갓 띄운 지역 · CBE_FL_NOID)
//   앞으로 메시지를 넣으면 그 액터는 레코드 풀 밖의 자기 자리(프렐류드 lw_fa_mem)에 살고, 우편함 칸은 **그 바이트와 처리 코드의 빠른 판**을
//   든다(어댑터 lw_q_*). 태그 값 · 레코드 · 되쓰기가 없다. 고르는 차례는 그대로다(번호는 LW_RECPOOL 뒤 — 같은 줄 · 같은 busy).
//   g_kc.faloc — 이 op 에서 그렇게 사는 지역(비트) · g_kc.qthunk — 어댑터를 내야 하는 처리 코드 · g_mdel — 메시지를 배달할 수 있다(`schedule` ·
//   `drain` 이 몸에 있거나 부르는 op 에 있다 — 고정점).
bool *g_mdel;
// ★★ 2026-11-11 (W-20261111-2031 D2) — 처리 코드 `h` 의 액터를 다른 흐름이 **쥔 채 멈춰** 있을 수 있는가: 같은 액터 타입(첫 매개변수의 구조체)의
//   처리 코드 가운데 하나라도 멈출 수 있으면 그렇다. 모르면 그렇다고 본다.
static bool cbe_actor_holdable(const low_ir_t *ir, proven_size_t h) {
    if (h >= ir->ndefs || !ir->defs[h].is_actor || !ir->defs[h].nparams || !(ir->defs[h].param_struct & 1u)) return true;
    proven_size_t sx = (proven_size_t)ir->defs[h].param_sidx[0];
    for (proven_size_t e = 0; e < ir->ndefs; e++)
        if (ir->defs[e].is_actor && ir->defs[e].nparams && (ir->defs[e].param_struct & 1u) && (proven_size_t)ir->defs[e].param_sidx[0] == sx &&
            cbe_may_suspend(ir, e, 0)) return true;
    return false;
}

// ★ 이 구조체를 만드는 **make 자리**. 태그 런타임의 레코드는 **make 인덱스로 필드 이름을
//   찾는다**(lw_mk_fields[mk]) — 그러니 경계에서 레코드를 만들려면 그 자리를 알아야 한다.
//   없으면 **구조체를 돌려주는 op 을 안 내린다**(경계에서 되돌릴 방법이 없으니까).


// ★★ 2026-11-01 (W-20261101-1150) — 액터를 가리키는 칸의 **유닛 전체 판정**. 비트는 액터 상태 구조체의 서수다(★ W-20261210-2240 — 전엔 sidx 64 미만).
//   표는 여기서 이 유닛의 크기로 잡는다: aid_need 는 구조체 수, acap · g_aderef · g_aunp 는 op 수 × g_kc.aw 낱말.
//   g_kc.aid_need — 어떤 `make` 가 그 액터를 칸에 담는다(그러면 그 액터 레코드는 제 자리를 평행 칸 CBE_AID 에 나른다).
//   g_kc.acap   — 이 op(이나 그것이 부르는 op)이 그 액터를 칸에 담을 수 있다.
//   g_aderef — 이 op(이나 그것이 부르는 op)이 칸을 거쳐 그 액터에게 말한다(태그 쪽 레코드를 풀고, 부르고, 되쓴다).
//   g_aunp   — 이 op 이 그 액터를 **풀어 든다**(구조체 매개변수 · 빠른 경로의 `spawn`).
//   ★ 풀어 든 사본과 칸을 거친 원본이 한 op 안에서 함께 살면 둘이 갈린다(사본에 쓴 것을 원본이 모르고, 원본에 쓴 것을 사본이
//     모르며, 사본은 돌아갈 때 원본을 덮는다). 그래서 g_aunp & g_aderef 가 겹치는 op 은 태그 경로에 둔다 — 거기서는 둘이 같은 박스다.
static void cbe_mark_aref(const low_ir_t *ir) {
    const proven_size_t ns_ = ir->nstructs ? ir->nstructs : 1;
    LOW_FIT(g_kc.aid_need, g_kc.aid_cap, ns_); LOW_FIT(g_kc.aord, g_kc.aord_cap, ns_);
    proven_size_t na_ = 0;
    for (proven_size_t s = 0; s < ir->nstructs; s++) { g_kc.aid_need[s] = false; g_kc.aord[s] = ir->structs[s].is_actor_state ? (int)na_++ : -1; }
    g_kc.naid = ir->nstructs; g_kc.aw = na_ ? (na_ + 63) / 64 : 1; g_kc.aops = g_optab_n;
    const proven_size_t nt_ = g_optab_n * g_kc.aw;
    LOW_FIT(g_kc.acap, g_kc.acap_cap, nt_); LOW_FIT(g_aderef, g_aderef_cap, nt_); LOW_FIT(g_aunp, g_aunp_cap, nt_);
    for (proven_size_t i = 0; i < nt_; i++) g_kc.acap[i] = g_aderef[i] = g_aunp[i] = 0;
    for (proven_size_t i = 0; i < g_optab_n; i++) g_abox[i] = false;
    for (proven_size_t m = 0; m < ir->nmakes; m++) {
        const int sx = cbe_make_sidx(ir, (proven_i64)m);
        if (sx < 0) continue;
        for (proven_size_t z = 0; z < ir->structs[sx].nf; z++) {
            const int as_ = cbe_aref_sidx(ir, &ir->structs[sx].f[z]);
            if (as_ >= 0 && (proven_size_t)as_ < ir->nstructs) g_kc.aid_need[as_] = true;
        }
    }
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++)
            if (((d->param_struct >> q) & 1u) && (proven_size_t)d->param_sidx[q] < ir->nstructs &&
                ir->structs[d->param_sidx[q]].is_actor_state) kc_abit_set(g_aunp, i, d->param_sidx[q]);
        for (proven_size_t k = 0; k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w == IRW_MAKE) {
                const int sx = cbe_make_sidx(ir, in->a);
                if (sx < 0) continue;
                if (ir->structs[sx].is_actor_state) {
                    // ★ 컨테이너가 담는 액터를 이 op 이 띄우면 처음부터 태그 쪽 레코드로 짓는다(cbe_abox) — 풀어 든 사본이 없다.
                    if (g_kc.aid_need[sx] && ir->structs[sx].nf <= CBE_AID && cbe_make_zero(ir, d, k, sx, ir->makes[in->a].nfields)) g_abox[i] = true;
                    else kc_abit_set(g_aunp, i, sx);
                }
                for (proven_size_t z = 0; z < ir->structs[sx].nf; z++) {
                    const int as_ = cbe_aref_sidx(ir, &ir->structs[sx].f[z]);
                    if (as_ >= 0) kc_abit_set(g_kc.acap, i, as_);
                    if (cbe_obox_sidx(ir, &ir->structs[sx].f[z]) >= 0) g_abox[i] = true;   // ★ 소유 칸의 레코드를 짓는다
                }
            } else if (in->w == IRW_FIELD && in->a >= 0 && (proven_size_t)in->a < ir->nfields) {
                // 어느 구조체의 칸인지는 종류가 안다 — 여기서는 그 이름의 칸이 액터를 가리키는 구조체를 모두 센다(보수적).
                for (proven_size_t t = 0; t < ir->nstructs; t++)
                    for (proven_size_t z = 0; z < ir->structs[t].nf; z++)
                        if (proven_u8str_view_eq(ir->structs[t].f[z].name, ir->fields[in->a])) {
                            const int as_ = cbe_aref_sidx(ir, &ir->structs[t].f[z]);
                            if (as_ >= 0) kc_abit_set(g_aderef, i, as_);
                        }
            }
        }
    }
    for (bool changed = true; changed; ) {
        changed = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            for (proven_size_t k = 0; k < d->ncode; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                const proven_size_t c = IR_CALL_IDX(d->code[k].a);
                if (c >= ir->ndefs || c >= g_optab_n) continue;
                for (proven_size_t w_ = 0; w_ < g_kc.aw; w_++) {
                    unsigned long long *ci_ = &g_kc.acap[i * g_kc.aw + w_], *di_ = &g_aderef[i * g_kc.aw + w_];
                    const unsigned long long cap = *ci_ | g_kc.acap[c * g_kc.aw + w_], der = *di_ | g_aderef[c * g_kc.aw + w_];
                    if (cap != *ci_ || der != *di_) { *ci_ = cap; *di_ = der; changed = true; }
                }
                if (g_abox[c] && !g_abox[i]) { g_abox[i] = true; changed = true; }
            }
        }
    }
}
// ★★★ **평탄 슬롯(r_.r[base..]) → 태그 경로의 (중첩) 레코드 박스**를 재귀로 짓는다.
//   자식 박스를 **먼저** 할당하고(내부부터), 부모가 그 박스를 참조한다. `*nid` 로 고유 이름을 준다.
//   반환: 이 노드의 박스를 담은 C 변수 이름 접미(nid).
static void cbe_emit_recon_scalar(low_out_t *out, const low_ir_sfield_t *F, int me, size_t z, unsigned foff) {
    if (F->flt)
        low_fpf(out, "        rr_{}->f[{}] = lw_flt(lw_b2f(lw_ld_f(r_.r + {}, {}, {}), {}));\n",
                PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)(z)), PROVEN_ARG((unsigned)(foff)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)), PROVEN_ARG((int)((int)F->size)));
    else if (low_sfield_sgn(F) && F->size < 8)
        low_fpf(out, "        rr_{}->f[{}] = lw_int((long long)(lw_ld_f(r_.r + {}, {}, {}) << {}) >> {});\n",
                PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)(z)), PROVEN_ARG((unsigned)(foff)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)), PROVEN_ARG((int)(64 - 8 * (int)F->size)), PROVEN_ARG((int)(64 - 8 * (int)F->size)));
    else
        low_fpf(out, "        rr_{}->f[{}] = lw_int((long long)lw_ld_f(r_.r + {}, {}, {}));\n",
                PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)(z)), PROVEN_ARG((unsigned)(foff)), PROVEN_ARG((int)((int)F->size)), PROVEN_ARG((int)(F->be ? 1 : 0)));
}
int cbe_emit_rec_recon(low_out_t *out, const low_ir_t *ir, int sx, int base, int *nid) {
    const low_ir_struct_t *S = &ir->structs[sx];
    if (S->is_penum) {   // ★ 2026-11-04 — 짐을 싣는 열거: `$t` 로 갈래를 골라 그 갈래의 make 자리로 짓는다(cbe_penum_ok 가 모든 갈래의 자리를 보장했다)
        int me = (*nid)++;
        low_fpf(out, "        if (lw_nrec >= lw_reclim) lw_panic(\"record pool\");\n");
        low_fpf(out, "        int box_{} = lw_nrec++; lowrec *rr_{} = &lw_recs[box_{}];\n", PROVEN_ARG((int)(me)), PROVEN_ARG((int)(me)), PROVEN_ARG((int)(me)));
        low_fpf(out, "        switch ((int)lw_ld_f(r_.r + {}, 4, 0)) {{\n", PROVEN_ARG((unsigned)((unsigned)(base + (int)S->f[0].off))));
        for (unsigned v = 0; v < S->nvar; v++) {
            const int mv = cbe_penum_mk(ir, sx, v);
            const unsigned tv_ = (unsigned)S->vbase + v;   // `$t` 의 값 = 단위 전체의 갈래 번호
            if (mv < 0) { low_fpf(out, "        case {}: lw_panic(\"an enum variant this unit never builds\");\n", PROVEN_ARG((unsigned)(tv_))); continue; }
            low_fpf(out, "        case {}: rr_{}->mk = {}; rr_{}->nf = {};\n", PROVEN_ARG((unsigned)(tv_)), PROVEN_ARG((int)(me)), PROVEN_ARG((int)(mv)), PROVEN_ARG((int)(me)), PROVEN_ARG((int)((int)ir->makes[mv].nfields)));
            for (proven_size_t z = 0; z < ir->makes[mv].nfields; z++) {
                int sl = cbe_slot_by_name(ir, sx, ir->makes[mv].fields[z]);
                cbe_emit_recon_scalar(out, &S->f[sl], me, z, (unsigned)(base + (int)S->f[sl].off));
            }
            low_puts(out, "        break;\n");
        }
        low_puts(out, "        default: lw_panic(\"an enum value whose tag names no variant\"); }\n");
        return me;
    }
    int mk = cbe_make_for_struct(ir, sx);
    // ★ W-20261210-0931 — 칸마다 안쪽 레코드의 번호. 전엔 [16] 스택 배열이었다. 이 함수는 재귀라 호출마다 따로 잡는다(못 잡으면 low_fit 이 멈춘다).
    int *childnid = NULL; proven_size_t childcap = 0;
    LOW_FIT(childnid, childcap, S->nf ? S->nf : 1);
    for (proven_size_t z = 0; z < S->nf; z++) {
        childnid[z] = -1;
        if (S->f[z].sidx >= 0 && !cbe_f_place(ir, &S->f[z]))   // ★ 액터 칸 · 소유 칸은 새 박스를 짓지 않는다(2026-11-01)
            childnid[z] = cbe_emit_rec_recon(out, ir, (int)S->f[z].sidx, base + (int)S->f[z].off, nid);
    }
    int me = (*nid)++;
    low_fpf(out, "        if (lw_nrec >= lw_reclim) lw_panic(\"record pool\");\n");
    low_fpf(out, "        int box_{} = lw_nrec++; lowrec *rr_{} = &lw_recs[box_{}];\n", PROVEN_ARG((int)(me)), PROVEN_ARG((int)(me)), PROVEN_ARG((int)(me)));
    low_fpf(out, "        rr_{}->mk = {}; rr_{}->nf = {};\n", PROVEN_ARG((int)(me)), PROVEN_ARG((int)(mk)), PROVEN_ARG((int)(me)), PROVEN_ARG((int)((int)S->nf)));
    // 박스의 필드는 **make 순서** — 이름으로 슬롯을 찾는다.
    for (proven_size_t z = 0; z < ir->makes[mk].nfields; z++) {
        int sl = cbe_slot_by_name(ir, sx, ir->makes[mk].fields[z]);
        // ★★★★ **바이트 오프셋이다** (2026-08-03 — 표현 통합). 그전에는 평탄 슬롯 번호였다.
        //   ☞ 차등 스윕이 바로 이 자리를 고발했다: `vm_view.low` 의 `mk_hdr` 가 VM 에서는
        //     {0xDEADBEEF, 258, 7} 인데 네이티브가 {222, 173, 190} 을 냈다 — 0xDE·0xAD·0xBE,
        //     즉 **바이트 하나씩 연속으로** 읽은 것이다(슬롯 번호를 오프셋으로 썼으니까).
        //     저장소를 바꾸면 그 저장소를 **읽는 모든 자리**를 함께 바꿔야 한다.
        unsigned foff = (unsigned)(base + (int)S->f[sl].off);
        if (cbe_f_nopt(ir, &S->f[sl]) >= 0)   // ★ 2026-11-03 — 마디를 가리키는 칸: 주소 → 태그 값 option
            low_fpf(out, "        rr_{}->f[{}] = lw_nopt_out(r_.r + {}, {});\n", PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)((size_t)z)), PROVEN_ARG((unsigned)(foff)), PROVEN_ARG((int)(cbe_f_nopt(ir, &S->f[sl]))));
        else if (cbe_f_place(ir, &S->f[sl]))   // ★★ 2026-11-01 — 액터 칸 · 소유 칸: 같은 태그 쪽 레코드로 돌아간다
            low_fpf(out, "        rr_{}->f[{}] = lw_aref_out(r_.rs ? r_.rs[{}] : (lw_sl){{0,0}});\n", PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)((size_t)z)), PROVEN_ARG((int)(sl)));
        else if (S->f[sl].arrn)   // ★ 2026-11-01 (W-20261101-1828) — 배열 칸: 빠른 바이트를 보는 값을 두고, 아래 `lw_rec_arrs` 가 레코드의 제 바이트로 베낀다
            low_fpf(out, "        {{ lowv av_ = {{0}}; av_.p = r_.r + {}; av_.n = {}; if ({} == 1) av_.tag = LWV_SLICE; else {{ av_.tag = LWV_VARRAY; av_.box = {}; }}"
                         " rr_{}->f[{}] = av_; }}\n",
                    PROVEN_ARG((unsigned)(foff)), PROVEN_ARG((unsigned)(cbe_arr_len(&S->f[sl]))), PROVEN_ARG((unsigned)(cbe_arr_rb(&S->f[sl]) ? 0u : (unsigned)S->f[sl].arresz)),
                    PROVEN_ARG((unsigned)(cbe_arr_rb(&S->f[sl]) ? cbe_arr_rb(&S->f[sl]) : (unsigned)S->f[sl].arresz)), PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)((size_t)z)));   // ★ 줄 칸: 줄 수 × 줄 바이트(lw_rec_arrs 는 바이트 수만 본다)
        else if (S->f[sl].sidx >= 0)
            low_fpf(out, "        {{ lowv cv_ = {{0}}; cv_.tag = LWV_REC; cv_.box = box_{}; rr_{}->f[{}] = cv_; }}\n",
                    PROVEN_ARG((int)(childnid[sl])), PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)((size_t)z)));
        else if (S->f[sl].boxed && S->f[sl].elem)
            // ★★★★★ **경계 복원 — 슬라이스 필드** (RFC-0106 단계 4, 2026-08-30 소유자 결정).
            //   반환된 레코드를 태그 박스로 되지을 때, 슬라이스 필드는 바이트에 없다.
            //   빠른 프레임이 그 값을 `r_.rs[슬롯]` 으로 함께 돌려주고 여기서 태그 값으로
            //   되돌린다. 원소 폭이 1 이 아니면 태그 쪽은 **원소 수**를 기대하므로 나눈다.
            //   ☞ *쓰기는 읽기의 거울이 아니다 — 나가는 값은 **되돌려 주어야** 산다.*
            low_fpf(out, "        {{ lowv sv_ = {{0}}; lw_sl q_ = r_.rs ? r_.rs[{}] : (lw_sl){{0,0}}; sv_.p = q_.p;"
                         " if ({} > 1) {{ sv_.tag = LWV_VARRAY; sv_.n = q_.n / {}; sv_.box = {}; }}"
                         " else {{ sv_.tag = LWV_SLICE; sv_.n = q_.n; }}"
                         " if (q_.p == LW_UNINIT) sv_ = lw_int(0);"   /* ★ 안 세운 칸은 0 으로 돌아간다(태그 경로 · VM 의 모양) */
                         " rr_{}->f[{}] = sv_; }}\n",
                    PROVEN_ARG((int)(sl)), PROVEN_ARG((unsigned)((unsigned)S->f[sl].elem)), PROVEN_ARG((unsigned)((unsigned)S->f[sl].elem)), PROVEN_ARG((unsigned)((unsigned)S->f[sl].elem)),
                    PROVEN_ARG((int)(me)), PROVEN_ARG((size_t)((size_t)z)));
        else cbe_emit_recon_scalar(out, &S->f[sl], me, (size_t)z, foff);   // ★ 2026-10-31 — 부호 있는 칸은 부호를 늘린다(그 안에서)
    }
    {   bool arr_ = false;
        for (proven_size_t z = 0; z < S->nf; z++) if (S->f[z].arrn) arr_ = true;
        if (arr_) low_fpf(out, "        lw_rec_arrs(rr_{}, {});\n", PROVEN_ARG((int)(me)), PROVEN_ARG((int)(mk)));   // ★ 배열 칸의 바이트를 레코드의 것으로(태그 경로의 `lw_make` 와 같다)
    }
    low_free(childnid);
    return me;
}

// ★★★ W-20261124-2235 — C 가 돌려준 구조체(`cr_`)를 태그 경로의 레코드 박스로 지어 민다(`{` 는 부른 쪽이 열었다 · 여기서 닫는다).
//   바이트를 `lw_r` 의 레코드 칸에 옮기고, 빠른 경로가 레코드를 돌려줄 때와 같은 재구성(cbe_emit_rec_recon)을 쓴다 — 짓는 법은 하나다.
void cbe_ext_rec_push(low_out_t *out, const low_ir_t *ir, int sx) {
    low_fpf(out, "      _Static_assert(sizeof cr_ == {}, \"lw_sty layout\");\n"
                 "      lw_r r_ = {{0}}; _Static_assert(sizeof cr_ <= sizeof r_.r, \"lw_sty fits\"); memcpy(r_.r, &cr_, sizeof cr_);\n",
            PROVEN_ARG((unsigned)((unsigned)ir->structs[sx].total)));
    int nid = 0;
    int root = cbe_emit_rec_recon(out, ir, sx, 0, &nid);
    low_fpf(out, "        {{ lowv rv_ = {{0}}; rv_.tag = LWV_REC; rv_.box = box_{}; st[sp++] = rv_; }} }}\n", PROVEN_ARG((int)(root)));
}

unsigned cbe_arr_len(const low_ir_sfield_t *f) {
    const unsigned rb_ = cbe_arr_rb(f);
    return rb_ ? (unsigned)f->arrn * f->arresz / rb_ : (unsigned)f->arrn;
}


void cbe_emit_rec_in(low_out_t *out, const low_ir_t *ir, int sidx, size_t br, unsigned off0, const char *val, int depth) {
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t z = 0; z < S->nf; z++) {
        int fi = cbe_field_idx(ir, S->f[z].name);
        if (fi < 0) continue;   // 안 읽히는 칸은 전역 칸 표에 없다 — 칸은 이미 0 이다(평평한 칸과 같다)
        char v2[512];
        low_bfmt(v2, sizeof v2, "lw_field({}, {})", proven_arg_cstr(val), PROVEN_ARG((int)(fi)));
        if (S->f[z].sidx >= 0) { if (depth < 4) cbe_emit_rec_in(out, ir, S->f[z].sidx, br, off0 + S->f[z].off, v2, depth + 1); continue; }
        if (S->f[z].flt)
            low_fpf(out, "    {{ lowv fv_ = {}; if (fv_.tag != LWV_FLT) lw_panic(\"a float field\");\n"
                         "      lw_st_f(ar[{}] + {}, {}, {}, lw_f2b(lw_fval(fv_), {})); }}\n",
                    proven_arg_cstr(v2), PROVEN_ARG((size_t)(br)), PROVEN_ARG((unsigned)(off0 + (unsigned)S->f[z].off)), PROVEN_ARG((int)((int)S->f[z].size)), PROVEN_ARG((int)(S->f[z].be ? 1 : 0)), PROVEN_ARG((int)((int)S->f[z].size)));
        else
            low_fpf(out, "    lw_st_f(ar[{}] + {}, {}, {}, (unsigned long long)lw_want_int({}, \"ints (field {})\"));\n",
                    PROVEN_ARG((size_t)(br)), PROVEN_ARG((unsigned)(off0 + (unsigned)S->f[z].off)), PROVEN_ARG((int)((int)S->f[z].size)), PROVEN_ARG((int)(S->f[z].be ? 1 : 0)), proven_arg_cstr(v2),
                    low_sv((const char *)S->f[z].name.ptr, (int)S->f[z].name.size));
    }
}

// ★★ 2026-11-01 (W-20261101-1150) — **태그 값 레코드를 빠른 레코드로 푼다 / 되쓴다.** 경계 어댑터(매개변수 `a[q]`)와, 칸이 가리키는
//   액터에게 말하는 호출 자리(태그 쪽 레코드 하나)가 같은 코드를 쓴다. `val` 은 lowv 식, `buf` 는 바이트 버퍼 식, `rx` 는 평행 칸
//   배열의 이름(`rsl` · `crsl`), `q` 는 그 배열 안의 매개변수 자리다. `slots` 가 거짓이면 평행 칸이 없는 쪽이다(피호출자가 안 읽는다).
void cbe_emit_rec_unpack(low_out_t *out, const low_ir_t *ir, int sidx, const char *val, const char *buf, const char *rx, size_t q, bool slots) {
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t z = 0; z < S->nf; z++) {
        int fi = cbe_field_idx(ir, S->f[z].name);
        if (cbe_f_place(ir, &S->f[z])) {   // ★ 액터 칸 · 소유한 값 구조체 칸 — 태그 쪽 레코드의 자리
            if (fi >= 0 && slots) low_fpf(out, "    {}[{} * LW_RECF + {}] = lw_aref_in(lw_field({}, {}));\n", proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), proven_arg_cstr(val), PROVEN_ARG((int)(fi)));
            continue;
        }
        if (cbe_f_nopt(ir, &S->f[z]) >= 0) {   // ★ 2026-11-03 (W-20261103-1143) — 마디를 가리키는 칸: 태그 값 option → 주소(none = 0)
            if (fi >= 0)
                low_fpf(out, "    {{ lw_r o_ = lw_opt2r(lw_field({}, {})); const unsigned char *p_ = o_.tag == 1 ? o_.s.p : 0;"
                             " if (LW_UNLIKELY(o_.tag != 1 && o_.tag != 2)) lw_panic(\"a node field takes an option\"); memset({} + {}, 0, 8); memcpy({} + {}, &p_, sizeof p_); }}\n",
                        proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)));
            continue;
        }
        if (S->f[z].arrn) {   // ★ 2026-11-01 (W-20261101-1828) — 배열 칸: 태그 쪽 레코드의 바이트를 빠른 레코드 안에 베낀다
            const unsigned need_ = (unsigned)S->f[z].arrn * (unsigned)S->f[z].arresz;
            if (fi >= 0)
                low_fpf(out, "    {{ lowv fv_ = lw_field({}, {}); size_t h_ = fv_.tag == LWV_SLICE ? fv_.n : fv_.tag == LWV_VARRAY ? fv_.n * (size_t)fv_.box : (size_t)-1;\n"
                             "      if (LW_UNLIKELY(h_ != {}u)) lw_panic(\"an array field takes exactly its length of elements\"); memmove({} + {}, fv_.p, {}); }}\n",
                        proven_arg_cstr(val), PROVEN_ARG((int)(fi)), PROVEN_ARG((unsigned)(need_)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)), PROVEN_ARG((unsigned)(need_)));
            continue;
        }
        // ★★★ **슬라이스 필드는 바이트 칸이 아니라 평행 칸으로** (RFC-0106 단계 1).
        //   `lw_st_f` 로 정수처럼 넣으면 2026-07-19 의 `panic: ints` 가 돌아온다 —
        //   크기가 8 이라 스칼라와 구별되지 않기 때문이다. 여기서 갈라 넣는다.
        //   태그 쪽이 VARRAY 면 길이는 **원소 수**이므로 바이트로 되돌린다.
        if (S->f[z].boxed && S->f[z].elem) {
            if (fi >= 0 && slots)
                low_fpf(out,
                    "    {{ lowv fv_ = lw_field({}, {});\n"
                    "      if (fv_.tag == LWV_VARRAY) {{ {}[{} * LW_RECF + {}].p = fv_.p; {}[{} * LW_RECF + {}].n = fv_.n * {}; }}\n"
                    "      else if (fv_.tag == LWV_SLICE) {{ {}[{} * LW_RECF + {}].p = fv_.p; {}[{} * LW_RECF + {}].n = fv_.n; }}\n"
                    "      else {{ {}[{} * LW_RECF + {}].p = LW_UNINIT; {}[{} * LW_RECF + {}].n = 0; }} }}\n",   proven_arg_cstr(/* ★ 아직 안 세운 칸(갓 띄운 액터의 0) — 읽으면 멈춘다 */
                    val), PROVEN_ARG((int)(fi)),
                    proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), PROVEN_ARG((unsigned)((unsigned)S->f[z].elem)),
                    proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                    proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)));
            continue;
        }
        // ★ 안 읽히는 필드는 전역 필드표에 없다 — 그러면 경계에서도 안 읽는다(칸이 이미 0 이다).
        //   ★ 2026-11-04 — 짐을 싣는 열거의 칸은 그 갈래에만 있다: 없는 칸은 0 으로 둔다(`lw_field0`).
        if (fi >= 0)
            low_fpf(out, S->is_penum ? "    lw_st_f({} + {}, {}, {}, (unsigned long long)lw_want_int(lw_field0({}, {}), \"ints (field {})\"));\n"
                                     : "    lw_st_f({} + {}, {}, {}, (unsigned long long)lw_want_int(lw_field({}, {}), \"ints (field {})\"));\n",
                    proven_arg_cstr(buf), PROVEN_ARG((unsigned)S->f[z].off), PROVEN_ARG((int)S->f[z].size),
                    PROVEN_ARG((int)(S->f[z].be ? 1 : 0)), proven_arg_cstr(val), PROVEN_ARG((int)(fi)),
                    low_sv(S->f[z].name.ptr, (int)S->f[z].name.size));
    }
    // ★ 액터 상태 레코드의 **제 자리** — `make` 가 그 액터를 컨테이너의 칸에 담을 때 쓴다(CBE_AID).
    if (slots && S->is_actor_state && kc_aid(sidx) && S->nf <= CBE_AID)
        low_fpf(out, "    {}[{} * LW_RECF + LW_AIDX] = lw_aref_in({});\n", proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), proven_arg_cstr(val));
}
void cbe_emit_rec_writeback(low_out_t *out, const low_ir_t *ir, int sidx, const char *val, const char *buf, const char *rx, size_t q, bool slots) {
    const low_ir_struct_t *S = &ir->structs[sidx];
    for (proven_size_t z = 0; z < S->nf; z++) {
        int fi = cbe_field_idx(ir, S->f[z].name);
        if (fi < 0) continue;
        if (cbe_f_place(ir, &S->f[z])) {   // ★ 액터 칸 · 소유한 값 구조체 칸 — 가리키는 자리를 되쓴다
            if (slots) low_fpf(out, "    lw_fstore({}, {}, lw_aref_out({}[{} * LW_RECF + {}]));\n", proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)));
            continue;
        }
        // ★★★★★ **슬라이스 필드는 정수로 되쓰면 안 된다** (RFC-0106 단계 2).
        //   `lw_ld_f` 는 바이트 버퍼에서 **정수**를 읽는다 — 슬라이스 필드의 바이트 자리는 비어 있으므로 그 값은 **0** 이고,
        //   되쓰면 호출자의 슬라이스가 **지워진다**. ⇒ 평행 칸의 (포인터, 길이)를 **슬라이스 값으로** 되쓴다.
        //   ★ 원소 폭이 1 이 아니면 태그 쪽은 **원소 수**를 기대하므로 되돌린다.
        // ★★★★★ **원래 모양대로 되돌린다** (2026-08-30, WO-0155) — 원본을 복사한 뒤 **포인터와 길이만** 갈아 끼운다(WO-0156).
        // ★★★★★ **원래가 슬라이스가 아니었으면 태그를 새로 세운다** (2026-08-31, WO-0162) — 「썼는가」의 증인은 포인터다.
        if (cbe_f_nopt(ir, &S->f[z]) >= 0) {   // ★ 2026-11-03 — 마디를 가리키는 칸: 주소 → 태그 값 option(마디의 뷰 · 0 = none)
            low_fpf(out, "    lw_fstore({}, {}, lw_nopt_out({} + {}, {}));\n", proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)), PROVEN_ARG((int)(cbe_f_nopt(ir, &S->f[z]))));
            continue;
        }
        if (S->f[z].arrn) {   // ★ 2026-11-01 — 배열 칸: 빠른 레코드의 바이트를 태그 쪽 레코드의 제 바이트에 되쓴다(제자리 — `lw_fstore_arr` 와 같다)
            low_fpf(out, "    {{ lowv fv_ = lw_field({}, {}); memmove((unsigned char *)(void *)fv_.p, {} + {}, {}); }}\n",
                    proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)), PROVEN_ARG((unsigned)((unsigned)S->f[z].arrn * (unsigned)S->f[z].arresz)));
            continue;
        }
        if (S->f[z].boxed && S->f[z].elem) {
            if (!slots) continue;
            low_fpf(out,
                "    {{ lowv sv_ = lw_field({}, {});\n"
                "      if (sv_.tag != LWV_SLICE && sv_.tag != LWV_VARRAY) {{\n"
                "        if ({}[{} * LW_RECF + {}].p && {}[{} * LW_RECF + {}].p != LW_UNINIT)\n"
                "          sv_ = (lowv){{ .tag = LWV_SLICE, .p = {}[{} * LW_RECF + {}].p,\n"
                "                        .n = {}[{} * LW_RECF + {}].n }};\n"
                "      }} else {{\n"
                "        sv_.p = {}[{} * LW_RECF + {}].p;\n"
                "        if (sv_.tag == LWV_VARRAY) sv_.n = {}[{} * LW_RECF + {}].n / {};\n"
                "        else sv_.n = {}[{} * LW_RECF + {}].n;\n"
                "      }}\n"
                "      lw_fstore({}, {}, sv_); }}\n",
                proven_arg_cstr(val), PROVEN_ARG((int)(fi)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)), PROVEN_ARG((unsigned)((unsigned)S->f[z].elem)),
                proven_arg_cstr(rx), PROVEN_ARG((size_t)(q)), PROVEN_ARG((size_t)((size_t)z)),
                proven_arg_cstr(val), PROVEN_ARG((int)(fi)));
            continue;
        }
        if (low_sfield_sgn(&S->f[z]) && S->f[z].size < 8)   // ★ 2026-10-31 — 부호 있는 칸은 부호를 늘린다
            low_fpf(out, "    lw_fstore({}, {}, lw_int((long long)(lw_ld_f({} + {}, {}, {}) << {}) >> {}));\n",
                    proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)),
                    PROVEN_ARG((int)((int)S->f[z].size)), PROVEN_ARG((int)(S->f[z].be ? 1 : 0)), PROVEN_ARG((int)(64 - 8 * (int)S->f[z].size)), PROVEN_ARG((int)(64 - 8 * (int)S->f[z].size)));
        else
            low_fpf(out, "    lw_fstore({}, {}, lw_int((long long)lw_ld_f({} + {}, {}, {})));\n",
                    proven_arg_cstr(val), PROVEN_ARG((int)(fi)), proven_arg_cstr(buf), PROVEN_ARG((unsigned)((unsigned)S->f[z].off)),
                    PROVEN_ARG((int)((int)S->f[z].size)), PROVEN_ARG((int)(S->f[z].be ? 1 : 0)));
    }
}


// ★★★ **중첩 레코드는 평탄화한다** — 중첩 구조체 필드의 잎(leaf) 스칼라들을 **연속 슬롯**에
//   편다. `outerr{q pairr, tag}` → 슬롯 [q.a, q.b, tag]. 잎 수·필드의 평탄 오프셋을 센다.
int cbe_leaves(const low_ir_t *ir, int sidx) {
    if (sidx < 0 || (proven_size_t)sidx >= ir->nstructs) return -1;
    const low_ir_struct_t *S = &ir->structs[sidx];
    int n = 0;
    for (proven_size_t q = 0; q < S->nf; q++) {
        if (S->f[q].sidx >= 0) { int sub = cbe_leaves(ir, (int)S->f[q].sidx); if (sub < 0) return -1; n += sub; }
        else n++;
    }
    return n;
}
// 필드 z 의 평탄 슬롯 오프셋(앞선 필드들의 잎 수 합).
int cbe_flat_off(const low_ir_t *ir, int sidx, int z) {
    const low_ir_struct_t *S = &ir->structs[sidx];
    int off = 0;
    for (int q = 0; q < z; q++) {
        if (S->f[q].sidx >= 0) off += cbe_leaves(ir, (int)S->f[q].sidx);
        else off++;
    }
    return off;
}


// ★★★ 2026-11-02 (W-20261102-0024 O4) — **마디는 늘 바이트 위에 산다.** 스스로를 품는 칸(`left option (owned node) .`)이 있는
//   구조체를 이 단위의 어느 op 도 레코드로 짓지 않으면(`make` 가 없다 — `use al. option (owned node) lit node …` 는 할당기 바이트 위의
//   그림자 뷰를 낸다), 그 구조체의 값은 실행 중 언제나 그 그림자의 뷰다(VM 의 VMV_VIEW). 그러면 매개변수 · `option (owned …)` 매개변수 ·
//   반환을 뷰(K_VIEW + 그림자)로 나른다 — 바이트를 가리키는 주소 하나다. 레코드로 짓는 자리가 하나라도 있으면 값이 레코드일 수도
//   있으므로 −1(태그 경로) — 매개변수의 종류는 하나여야 한다. 그림자 번호를 돌려준다.



// 필드 이름 → 전역 필드표의 인덱스(어댑터가 `lw_field` 로 경계에서 한 번 읽는다)
int cbe_field_idx(const low_ir_t *ir, proven_u8str_view_t nm) {
    for (proven_size_t i = 0; i < ir->nfields; i++)
        if (proven_u8str_view_eq(ir->fields[i], nm)) return (int)i;
    return -1;
}



int cbe_def_esz(const low_ir_def_t *d) {
    int esz = 0;
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) {
        if (!((d->param_slice >> q) & 1u)) continue;
        // ★ 구조체 슬라이스는 **바이트로 실려** 오고(view.array 가 원소 배열로 본다) ⇒ 폭 갈림에 안 넣는다.
        if (d->param_selem[q]) continue;
        int e;
        switch (d->param_ebits[q]) {
            case 8:  e = 1; break;
            case 16: e = 2; break;
            case 32: e = 4; break;
            case 108: e = 1; break;            // ★ 부호 있는 원소도 폭은 같다(부호는 슬롯의 fl 이 싣는다)
            case 116: e = 2; break;
            case 132: e = 4; break;
            case 64: case 164: e = 8; break;   // ★ i64 도 8 바이트 그대로(위 cbe_ebits_w)
            default: return -1;   // f32/구조체 원소… 모르면 **안 내린다**
        }
        if (esz && esz != e) return -1;
        esz = e;
    }
    return esz;
}
// ★ base 필터용: 슬라이스 파라미터의 폭이 **전부 알려졌나**(혼합은 OK — byte-carry 로 슬롯마다
//   따라간다). cbe_def_esz 는 "한 폭" 을 요구하지만, 그 균일성 요구는 byte-carry 이후 낡았다.
static bool cbe_slices_known(const low_ir_def_t *d) {
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) {
        if (!((d->param_slice >> q) & 1u)) continue;
        if (d->param_selem[q]) continue;   // 구조체 슬라이스는 바이트로 실린다
        if (((d->param_sflt >> q) & 1u) && cbe_pslice_w(d, q)) continue;   // ★ 2026-11-01 — f32 · f64 원소
        if (d->param_rowb[q] && !g_kc.no_elemsl) continue;                      // ★ 2026-11-01 — 줄의 나열(K_ROWS)
        switch (d->param_ebits[q]) {
            case 8: case 16: case 32: case 64: case 108: case 116: case 132: case 164: break;
            default: return false;   // f32/f64/모르는 원소는 거절
        }
    }
    return true;
}

static bool cbe_arrpar_body_ok(const low_ir_t *ir, const low_ir_def_t *d, char *why, size_t wn) {
    for (proven_size_t k = 0; k < d->ncode; k++) {
        const low_ir_ins_t *in = &d->code[k];
        switch (in->w) {
            case IRW_CONST: case IRW_FCONST: case IRW_STR: case IRW_LOAD: case IRW_STORE: case IRW_DROP:
            case IRW_FIELD: case IRW_FSTORE: case IRW_INDEX: case IRW_ISTORE: case IRW_LEN: case IRW_SUBSLICE: case IRW_SCOPY: case IRW_XCHK:
            case IRW_LBUF: case IRW_VARRAY: case IRW_ELEMCK:
            case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_NEG:
            case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT: case IRW_SHL: case IRW_SHR: case IRW_ROTL: case IRW_ROTR:
            case IRW_CLZ: case IRW_CTZ: case IRW_POPCNT: case IRW_BSWAP:
            case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
            case IRW_AND: case IRW_OR: case IRW_NOT: case IRW_SELECT: case IRW_CAST: case IRW_BITCAST:
            case IRW_BR: case IRW_BRZ: case IRW_SWITCH: case IRW_RET: case IRW_ASSERT: case IRW_PANIC:
                break;
            case IRW_MAKE: {   // 슬라이스 칸 · 자리 칸이 없는 구조체만 — 칸 슬라이스를 담을 데가 없다
                const int sx = cbe_make_sidx(ir, in->a);
                if (sx < 0) return false;
                for (proven_size_t z = 0; z < ir->structs[sx].nf; z++) {
                    const low_ir_sfield_t *f = &ir->structs[sx].f[z];
                    if ((f->boxed && !f->arrn) || cbe_f_place(ir, f)) { low_bfmt(why, wn, "`make` of a struct with a slice field"); return false; }
                }
                break;
            }
            case IRW_CALL: {
                const proven_size_t c = IR_CALL_IDX(in->a);
                if (c >= ir->ndefs) return false;
                const low_ir_def_t *ce = &ir->defs[c];
                for (proven_size_t q = 0; q < ce->nparams && q < LOW_MAX_PARAMS; q++) {
                    if ((ce->param_slice >> q) & 1u) { low_bfmt(why, wn, "a call that takes a slice"); return false; }
                    if (((ce->param_struct >> q) & 1u) && !cbe_rec_ok(ir, (int)ce->param_sidx[q]) && !cbe_rec_arr_ok(ir, (int)ce->param_sidx[q])) {
                        low_bfmt(why, wn, "a call that takes a struct which could hold a slice"); return false; }
                }
                break;
            }
            default:
                low_bfmt(why, wn, "the word `{}`", proven_arg_cstr(low_irw_name((low_irw_t)in->w)));
                return false;
        }
    }
    return true;
}

// ★ 2026-11-01 — 이 op 이 `panic` 문장(lw_upanic — 슈퍼바이저가 잡는 그것)에 닿을 수 있나: 몸에 있거나 부르는 op 에 있거나(고정점).
//   유닛마다 `cbe_mark_upanic` 이 다시 센다(`cbe_mark_pmut` 과 같은 자리 — 한 처리 안에서 다음 유닛이 앞 유닛의 표를 읽지 않게).
bool *g_upanic;
bool *g_scbase_;   // cbe_mark_scalar 의 base(low_optabs_fit 이 잡는다)
static void cbe_mark_upanic(const low_ir_t *ir) {
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
        g_upanic[i] = false;
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++) {
            const low_ir_ins_t *in = &ir->defs[i].code[k];
            if (in->w == IRW_PANIC && in->a != IR_PANIC_SINKFULL && in->a != IR_PANIC_ENUMCAST && in->a != IR_PANIC_NODEKIDS) { g_upanic[i] = true; break; }
        }
    }
    for (bool ch = true; ch; ) {
        ch = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
            if (g_upanic[i]) continue;
            for (proven_size_t k = 0; k < ir->defs[i].ncode; k++)
                if (ir->defs[i].code[k].w == IRW_CALL) {
                    const proven_size_t c = IR_CALL_IDX(ir->defs[i].code[k].a);
                    if (c < ir->ndefs && c < g_optab_n && g_upanic[c]) { g_upanic[i] = true; ch = true; break; }
                }
        }
    }
}
bool cbe_may_upanic(const low_ir_t *ir, proven_size_t di) { (void)ir; return di >= g_optab_n || g_upanic[di]; }
static void cbe_mark_mdel(const low_ir_t *ir) {
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
        g_mdel[i] = false; g_kc.qthunk[i] = false;
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++)
            if (ir->defs[i].code[k].w == IRW_SCHED || ir->defs[i].code[k].w == IRW_DRAIN) { g_mdel[i] = true; break; }
    }
    for (bool ch = true; ch; ) {
        ch = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
            if (g_mdel[i]) continue;
            for (proven_size_t k = 0; k < ir->defs[i].ncode; k++)
                if (ir->defs[i].code[k].w == IRW_CALL) {
                    const proven_size_t c = IR_CALL_IDX(ir->defs[i].code[k].a);
                    if (c >= g_optab_n || (c < ir->ndefs && g_mdel[c])) { g_mdel[i] = true; ch = true; break; }
                }
        }
    }
}

static void cbe_mark_scalar(const low_ir_t *ir, bool *sc) {
    // ★ 이유표는 **여기서** 비운다. 아래(종류 고정점)에서 비우면 **낱말 실패 이유가 지워진다**
    //   — 그리고 진단이 "느린 op 0개" 라고 **거짓말**을 한다. (그렇게 거짓말했다.)
    for (proven_size_t i = 0; i < g_optab_n; i++) g_why[i][0] = 0;
    if (g_no_fast) { for (proven_size_t i = 0; i < ir->ndefs; i++) sc[i] = false; return; }
    const bool uses_conc = cbe_uses_conc(ir);   // ★ W-20261209-1712 — IR 전체를 훑는다: op 마다 부르면 N² 였다(IR 은 여기서 안 바뀐다)
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        // ★ `parallel` op 도 **보통의 op** 이다 — 청크마다 `lw_op_`(어댑터)를 부르므로,
        //   본체를 내리면 **워커가 그대로 빨라진다.** 병렬 래퍼는 그대로 위에 얹힌다.
        // ★ extern 도 **합성 본문**(requires 검사 + extern.call)을 가지므로 하강한다 —
        //   그러면 그것을 부르는 op 이 계약째로 빠른 경로에 남는다(계약이 문을 지킨다).
        // ★★★ **크기는 이제 조건이 아니다** (X-0028 · WO-0205). 남은 기준은 하나다:
        //   *하강했는가(모든 값의 종류를 방출 시점에 못 박았는가)* — 그리고 러너 것이 아닌가.
        //   파라미터 한도는 언어가 이미 `E-IR-ARITY` 로 거절하므로 여기 다시 적지 않는다.
        sc[i] = d->lowered && !d->is_test;
        if (!sc[i]) {
            // ★ **하강 대상이 아닌 것**은 그렇게 말한다 — "못 따라간다" 가 아니라(교훈 5).
            if (i < g_optab_n && !g_why[i][0]) {
                if (d->is_test) low_bfmt(g_why[i], sizeof g_why[0],
                    "it is a `test` block — the runner owns it, not the native lowering");
                else if (d->is_extern) low_bfmt(g_why[i], sizeof g_why[0],
                    "its body is in C (`extern`) — there is nothing of ours to lower");
                else if (!d->lowered) low_bfmt(g_why[i], sizeof g_why[0],
                    "the IR could not lower this op at all (an unsupported construct upstream)");
                else low_bfmt(g_why[i], sizeof g_why[0],
                    "too many params/locals/instructions for the fast frame");
            }
            continue;
        }
        // ★★ 2026-11-01 (W-20261101-1828) — `failure restart` 액터의 핸들러가 `panic` 에 닿을 수 있으면 태그 경로에 둔다. 슈퍼바이저의 경계
        //   (`lw_restart_call` 의 setjmp)는 태그 경로의 `send` 만 세운다 — 빠른 `send` 는 핸들러를 바로 불러 `panic` 이 프로세스를 끝냈다
        //   (vm_restart 의 `recover` — VM 42). 전에는 `panic` 뒤의 `drop` 이 그런 op 을 모두 태그 경로에 두었다(우연히 맞았다).
        if (d->is_actor && d->nparams >= 1 && ((d->param_struct) & 1u) && (proven_size_t)d->param_sidx[0] < ir->nstructs &&
            (ir->structs[d->param_sidx[0]].failure_policy == 1 || ir->structs[d->param_sidx[0]].failure_policy == 3) &&
            cbe_may_upanic(ir, i)) {
            sc[i] = false;
            if (i < g_optab_n && !g_why[i][0])
                low_bfmt(g_why[i], sizeof g_why[0], "a handler of a `failure restart` actor that can reach `panic` (the supervisor's restart lives on the tagged path)");
            continue;
        }
        // ★★ 2a — 메시지를 배달할 수 있는 op(`schedule` · `drain` · 그것을 부르는 op)이 액터를 **사본으로** 들면(처리 코드 · 액터 매개변수:
        //   태그 쪽에서 들어올 때 바이트로 풀린다) 배달된 메시지가 레코드를 바꾸고 사본이 돌아갈 때 그것을 덮는다. 그런 op 은 태그 경로에 둔다.
        if (i < g_optab_n && g_mdel[i]) {
            bool acopy = d->is_actor;
            for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS && !acopy; q++)
                if (((d->param_struct >> q) & 1u) && (proven_size_t)d->param_sidx[q] < ir->nstructs && ir->structs[d->param_sidx[q]].is_actor_state) acopy = true;
            if (acopy) {
                sc[i] = false;
                if (!g_why[i][0])
                    low_bfmt(g_why[i], sizeof g_why[0], "it holds an actor as a copy (a handler or an actor parameter) and may deliver messages (`schedule` · `drain`) — the copy would overwrite what they did");
                continue;
            }
        }
        // ★★★ 2026-11-11 (W-20261111-0940 O7) — **넘겨받은 액터에게 기다리는 `send`** 를 하는 op 은 동시성을 쓰는 단위에서 태그 경로에 둔다.
        //   빠른 경로는 넘겨받은 액터를 바이트 사본으로 들고 끝에서 되쓴다 — 그 액터를 다른 흐름이 쥐고 멈춰 있으면 기다려야 하는데(정본 §10.5 (1b))
        //   사본을 든 채로는 기다릴 자리가 없고, 되쓰기가 멈춘 메시지의 일을 덮는다. 태그 경로의 부름이 기다린다(LW_SEND_ENTER).
        //   자기 인스턴스(처리 코드의 첫 매개변수)와 이 op 이 띄운 액터는 그대로 빠른 경로다 — 그것은 이 사슬이 쥔 것이다.
        if (uses_conc) {
            bool aparam_ = false, asend_ = false;
            for (proven_size_t q = d->is_actor ? 1 : 0; q < d->nparams && q < LOW_MAX_PARAMS && !aparam_; q++)
                if (((d->param_struct >> q) & 1u) && (proven_size_t)d->param_sidx[q] < ir->nstructs && ir->structs[d->param_sidx[q]].is_actor_state) aparam_ = true;
            // ★★ 2026-11-11 (W-20261111-2031 D2) — 기다릴 일이 **생길 수 있는** 액터에게 보낼 때만이다. 액터를 다른 흐름이 쥔 채 멈춰 있으려면
            //   그 흐름이 그 액터의 처리 코드 안에서 멈춰야 한다(협조적 스케줄 — 멈추지 않는 처리 코드는 끝까지 돈다 · 우편함을 만지는 태스크는
            //   진짜 스레드로 안 간다, cbe_needs_peer). 그 액터 타입의 처리 코드가 하나도 멈출 수 없으면(cbe_may_suspend) 기다리는 `send` 는
            //   기다리지 않는다 — 빠른 경로의 사본이 맞다. 전엔 이 op 을 모두 태그 경로에 두어 300 만 번 보내기가 3 → 106 ms 였다.
            for (proven_size_t k = 0; k < d->ncode && aparam_ && !asend_; k++)
                if (d->code[k].w == IRW_CALL && !(d->code[k].a & IR_CALL_TRY) && IR_CALL_IDX(d->code[k].a) < ir->ndefs &&
                    ir->defs[IR_CALL_IDX(d->code[k].a)].is_actor && cbe_actor_holdable(ir, IR_CALL_IDX(d->code[k].a))) asend_ = true;
            if (aparam_ && asend_) {
                sc[i] = false;
                if (i < g_optab_n && !g_why[i][0])
                    low_bfmt(g_why[i], sizeof g_why[0], "a waiting `send` to an actor it was given — in a unit with tasks it may have to wait for "
                             "another flow that holds that actor, and the fast path holds the actor as a copy");
                continue;
            }
        }
        // ★ 구조체 파라미터는 **필드가 전부 스칼라 정수**일 때만 내린다.
        int badq = -1;
        for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++)
            if ((d->param_struct >> q) & 1u && cbe_pnode(ir, d, q) < 0)
                if (!cbe_rec_slice_ok(ir, (int)d->param_sidx[q]) &&
                    !(!cbe_pmut(d) && cbe_rec_nested_ok(ir, (int)d->param_sidx[q], 0)) &&
                    !cbe_rec_arr_ok(ir, (int)d->param_sidx[q])) { sc[i] = false; badq = (int)q; break; }
        for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS && sc[i]; q++)   // ★ 2026-11-04 — 짐을 싣는 열거 매개변수: 되쓰기(액터)는 태그 경로가
            if ((d->param_struct >> q) & 1u && d->param_sidx[q] < ir->nstructs && ir->structs[d->param_sidx[q]].is_penum &&
                cbe_pmut(d)) { sc[i] = false; badq = (int)q; }
        if (sc[i] && cbe_def_arrpar(ir, d)) {   // ★ 2026-11-01 — 배열 칸 레코드 매개변수: 칸 슬라이스가 op 밖으로 못 나가는 몸만
            char w_[160] = {0};
            if (!cbe_arrpar_body_ok(ir, d, w_, sizeof w_)) {
                sc[i] = false;
                if (i < g_optab_n && !g_why[i][0])
                    low_bfmt(g_why[i], sizeof g_why[0], "a parameter is a struct with array fields and the body has {} (a field slice could outlive the caller's record)", proven_arg_cstr(w_[0] ? w_ : "a word outside the list"));
                continue;
            }
        }
        if (!sc[i]) {
            if (i < g_optab_n && !g_why[i][0]) {
                if (badq >= 0)
                    low_bfmt(g_why[i], sizeof g_why[0], "parameter {} is a struct the fast path cannot carry: {}",
                             PROVEN_ARG((int)(badq)), proven_arg_cstr(cbe_rec_why(ir, (int)d->param_sidx[badq])));
                else
                    low_bfmt(g_why[i], sizeof g_why[0], "not lowerable: a test, or too many locals");
            }
            continue;
        }
        // ★★ 2026-11-01 (W-20261101-1150) — 같은 액터를 **풀어 든 사본**과 **칸을 거친 원본**으로 함께 쓰는 op 은 태그 경로에 둔다
        //   (cbe_mark_aref — 둘이 갈린다). 그 둘이 한 박스인 곳은 태그 경로뿐이다.
        if (i < g_optab_n && cbe_aoverlap(i)) {
            sc[i] = false;
            low_bfmt(g_why[i], sizeof g_why[0], "it holds an actor unpacked (a parameter or a `spawn`) and also reaches an actor of "
                     "the same type through a container's field — the fast path would keep two copies that drift apart");
            continue;
        }
        // ★ 슬라이스의 **원소 폭**을 정적으로 알아야 한다 — 런타임 표현이 폭마다 다르다.
        if (!cbe_slices_known(d)) {
            sc[i] = false;
            if (i < g_optab_n) low_bfmt(g_why[i], sizeof g_why[0],
                                  "a slice parameter's element width is not one the fast path knows "
                                  "(f32/f64/struct elements)");
            continue;
        }
        // ★★ `view.array` 는 **바이트 길이 → 원소 수** 변환이다(`slice u32` 의 진입에 나온다).
        //   구조체·부동 원소는 빠른 경로가 아니다 — 그것들은 값이 정수가 아니다.
        // ★ 폭은 이제 **슬롯마다** 따라간다 — def 하나에 폭 하나를 강요하지 않는다.
        for (proven_size_t k = 0; k < d->ncode; k++) {
            if (d->code[k].w == IRW_CALL && (d->code[k].a & IR_CALL_TRY)) {   // ★ 2026-11-11 (O7) — `try send` 는 태그 경로에서만
                sc[i] = false;
                if (i < g_optab_n) low_bfmt(g_why[i], sizeof g_why[0], "`try send` is not lowered yet");
                break;
            }
            if (!cbe_fast_word(&d->code[k])) {
                sc[i] = false;
                if (i < g_optab_n) low_bfmt(g_why[i], sizeof g_why[0],
                                      "the word `{}` is not lowered yet", proven_arg_cstr(low_irw_name(d->code[k].w)));
                break;
            }
            // ★ RFC-0151 — 128 비트 정수는 태그 경로에만 살았다(빠른 길의 칸은 `long long` 하나였다).
            //   ★★ W-20261105-2304 (소유자 «128비트도 하기») — 이제 지역 · 셈 · 입력 · 결과 · 빠른 op 사이의 부름은 빠른 경로다(K_W128).
            //   남는 것은 칸에 든 128 비트 값(구조체 칸 · 배열 · 슬라이스 원소 · 스택 원소)과 값으로 «넘침» 을 알리는 `chk_*` · `narrow_try`
            //   — 종류 실행(cbe_w128_step)이 까닭을 말한다.
            if (cbe_w128_place(ir, d)) {
                sc[i] = false;
                if (i < g_optab_n) low_bfmt(g_why[i], sizeof g_why[0], "a 128-bit value in a struct field, array, slice or stack element stays on the tagged path");
                break;
            }
            // ★ 피연산자가 있는 asm 은 값을 **태그 프레임의 지역**에서 읽는다 — 빠른 프레임엔
            //   그 자리가 없다. 못 한다고 **말한다**(교훈 5: "못 따라간다" 가 아니라 이유를 댄다).
            if (d->code[k].w == IRW_ASM && (proven_size_t)d->code[k].a < ir->nasms &&
                ir->asms[d->code[k].a].nops > 0) {
                sc[i] = false;
                if (i < g_optab_n) low_bfmt(g_why[i], sizeof g_why[0],
                                      "an `asm` block with operands stays on the tagged path — its "
                                      "inputs and outputs live in the tagged frame");
                break;
            }
        }
    }
    for (bool ch = true; ch; ) {   // 호출을 타고 전파(고정점): 빠른 것만 빠른 것을 부른다
        ch = false;
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            if (!sc[i]) continue;
            const low_ir_def_t *d = &ir->defs[i];
            for (proven_size_t k = 0; k < d->ncode; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                proven_size_t c = IR_CALL_IDX(d->code[k].a);
                if (c >= ir->ndefs || !sc[c]) { sc[i] = false; ch = true; break; }
            }
        }
    }
    // ★★ 마지막으로 **종류 시뮬레이션**. 반환 종류(g_kc.retk)는 **피호출자를 먼저 봐야** 알므로
    //   **여러 패스**를 돈다: 패스마다 낱말 필터 결과에서 다시 시작하고, 알게 된 반환 종류가
    //   다음 패스의 호출자를 통과시킨다. (한 번만 돌면 호출 순서에 따라 **잘못 거절**한다.)
    bool *base = g_scbase_;   // ★ W-20261209-1712 — 전엔 함수 안의 [IR_MAXOPS] 칸
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) base[i] = sc[i];
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) g_kc.retk[i] = K_NONE;
    // ★★★ **먼저 반환 종류(g_kc.retk)를 안정될 때까지 예열한다.**
    //   g_kc.retk 는 **위로**(피호출자 → 호출자) 낙관적으로 채워지고, 아래의 base 축소는
    //   **아래로**(실패 → 영구 거절) 좁힌다. 예열 없이 둘을 섞으면 — 피호출자 인덱스가
    //   호출자보다 **높을 때**(전방 참조) 호출자가 먼저 평가돼 "반환 종류 모름" 으로
    //   실패하고 **영구 거절**된다. 다음 패스에 g_kc.retk 가 채워져도 되살아나지 못한다.
    //   (제네릭 단형화가 정확히 이 모양이었다 — twice#rect 가 뒤에 온 rect.area 를 부른다.)
    for (proven_size_t warm = 0; warm <= ir->ndefs; warm++) {
        bool grew = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++)
            if (base[i] && g_kc.retk[i] == K_NONE && cbe_kind_ok(ir, &ir->defs[i], base) && g_kc.retk[i] != K_NONE)
                grew = true;
        if (!grew) break;
    }
    for (int pass = 0; pass < 6; pass++) {
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) sc[i] = base[i];
        for (bool ch = true; ch; ) {   // 호출 전파
            ch = false;
            for (proven_size_t i = 0; i < ir->ndefs; i++) {
                if (!sc[i]) continue;
                const low_ir_def_t *d = &ir->defs[i];
                for (proven_size_t k = 0; k < d->ncode; k++) {
                    if (d->code[k].w != IRW_CALL) continue;
                    proven_size_t cc = IR_CALL_IDX(d->code[k].a);
                    if (cc >= ir->ndefs || !sc[cc]) {
                        sc[i] = false; ch = true;
                        if (i < g_optab_n && cc < ir->ndefs)
                            low_bfmt(g_why[i], sizeof g_why[0], "it calls `{}`, which is not lowered",
                                     low_sv((const char *)ir->defs[cc].name.ptr, (int)ir->defs[cc].name.size));
                        break;
                    }
                }
            }
        }
        for (proven_size_t i = 0; i < ir->ndefs; i++)
            if (sc[i] && !cbe_kind_ok(ir, &ir->defs[i], sc)) {
                sc[i] = false;
                // ★ `g_kc.kj < 0` 이면 **명령 자리에서 멈춘 것이 아니다**(입구에서 거절).
                //   그때 `\`ret\` at -1` 이라고 적으면 없는 자리를 가리키는 거짓말이 된다.
                if (i < g_optab_n) {
                    if (g_kc.kj < 0) low_bfmt(g_why[i], sizeof g_why[0], "{}",
                                           proven_arg_cstr(g_kc.sub[0] ? g_kc.sub : "the fast path refused this op before reading its code"));
                    else low_bfmt(g_why[i], sizeof g_why[0], "`{}` at {}{}{}",
                                  proven_arg_cstr(low_irw_name((low_irw_t)g_kc.kw)), PROVEN_ARG((int)(g_kc.kj)),
                                  proven_arg_cstr(g_kc.sub[0] ? " — " : ""), proven_arg_cstr(g_kc.sub[0] ? g_kc.sub : ""));
                }
            }
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++)
            if (!sc[i]) base[i] = false;   // 확정 거절만 남긴다
    }
}


// ★ 2026-11-01 (W-20261031-2053) — 이 option · result 가 **슬라이스 칸을 가진 레코드**를 쌌는가(ve = sidx+1 · fl 0).
//   그런 값의 슬라이스 칸은 `lw_r` 안에 없다 — 스택 자리마다 하나인 평행 칸 `wssl`, 지역마다 하나인 `wlocsl` 을 따라간다.
bool cbe_optrec_sl(const low_ir_t *ir, kind_t k, kx_t ve, unsigned char fl) {
    if (k != K_OPT || !ve || fl || (proven_size_t)(ve - 1) >= ir->nstructs) return false;
    return cbe_struct_has_sl(ir, ve - 1);
}
// ★★ W-20261105-2304 — 128 비트 값이 **칸 안에** 사는 op 인가(구조체 칸 · 배열 · 슬라이스 원소 · 뷰 · 스택 원소).
//   빠른 경로의 칸 읽기는 그런 칸을 8 바이트 수로 읽는다 — 128 비트 셈에 닿는 op 이 그런 칸을 만지면 태그 경로에 둔다(그 경로가 16 바이트를 안다).
//   128 비트에 닿지 않는 op 은 묻지 않는다(전과 같다).
bool cbe_w128_touch(const low_ir_def_t *d) {
    if (d->param_w128 || cbe_out_w128(d)) return true;
    for (proven_size_t k = 0; k < d->ncode; k++) if (cbe_is_w128(&d->code[k])) return true;
    return false;
}
static bool cbe_struct_w16(const low_ir_t *ir, int sx, int depth) {
    if (sx < 0 || (proven_size_t)sx >= ir->nstructs || depth > 8) return false;
    for (proven_size_t q = 0; q < ir->structs[sx].nf; q++) {
        const low_ir_sfield_t *f = &ir->structs[sx].f[q];
        if (f->size == 16 || (f->sidx >= 0 && cbe_struct_w16(ir, f->sidx, depth + 1))) return true;
    }
    return false;
}
bool cbe_w128_place(const low_ir_t *ir, const low_ir_def_t *d) {
    if (!cbe_w128_touch(d)) return false;
    bool w16s = false;
    for (proven_size_t sx = 0; sx < ir->nstructs && !w16s; sx++) w16s = cbe_struct_w16(ir, (int)sx, 0);
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) {
        if (((d->param_slice >> q) & 1u) && (d->param_esz[q] == 16 || d->param_rowe[q] == 16)) return true;
        if (((d->param_struct >> q) & 1u) && w16s) return true;
    }
    for (proven_size_t k = 0; k < d->ncode; k++) {
        const low_ir_ins_t *in = &d->code[k];
        switch (in->w) {
            case IRW_VARRAY: if (!(in->a & IR_STRUCT_BIT) && (in->a & 0xff) == 16) return true; break;
            case IRW_SNEW: case IRW_SPUSH: case IRW_SPOP: return true;
            case IRW_MAKE: case IRW_FIELD: case IRW_FSTORE: case IRW_VIEW: case IRW_TRYVIEW: case IRW_ENCODE:
                if (w16s) return true;
                break;
            default: break;
        }
    }
    return false;
}


// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **C ABI / FFI** (RFC-0063) — 이 언어를 **섬으로 두지 않는다.**
//
//   `extern` op 은 **몸이 C 에 있다.** 우리는 C 안을 못 본다 — 그러면 무엇을 하나?
//
//   ★★ **C 가 넘나드는 문을 지킨다.** `requires` 는 **부르기 전에**, `ensures` 는 **돌아온 뒤에**
//     검사된다(그 검사는 IR 이 이미 낸다 — 계약은 계약이다). 그래서 이 언어의 FFI 는
//     **계약을 가진 FFI** 다. 보통의 언어는 여기서 포기한다("unsafe 니까").
//
//   ★ 타입 사상은 **좁고 정직하다**: 정수 · f64 · `slice u8` → **포인터 + 길이**(인자 둘).
//     C 에는 슬라이스가 없다. **없는 것을 있는 척하지 않는다.**
// ★★ RFC-0054 §8-9 (2026-10-25 소유자 «다 추천대로») — **정수 인자도 선언 폭으로**(돌려주는 값과 같은 규율). 전엔 늘 `long long` 이라
//   `uint8_t` · `int` 를 받는 C 함수와 원형이 어긋났다 — x86-64 에서는 레지스터의 아래 절반이 우연히 맞고, AVR 에서는 자리가 틀린다.
//   8 · 16 · 32 비트 정수만 좁힌다(지역의 선언 폭 loc_meta — 매개변수는 첫 지역들이다). 64 비트 · bool · 열거는 그대로다.
const char *cbe_ctype(const low_ir_def_t *d, proven_size_t q) {
    if ((d->param_flt >> q) & 1u) return "double";
    const proven_u16 m = q < sizeof d->loc_meta / sizeof d->loc_meta[0] ? d->loc_meta[q] : 0;
    if (m & IR_TY_KNOWN) {
        const bool sg = (m & IR_TY_SIGNED) != 0; const unsigned b = m & 0xff;
        if (b == 8)  return sg ? "int8_t" : "uint8_t";
        if (b == 16) return sg ? "int16_t" : "uint16_t";
        if (b == 32) return sg ? "int32_t" : "uint32_t";
    }
    return "long long";
}

void cbe_extern_proto(const low_ir_t *ir, const low_ir_def_t *d, low_out_t *out) {
    (void)ir;
    low_puts(out, "extern ");
    // ★★★ **반환 타입을 폭으로 정직하게** — f64→double · cstr→`const char *` · 정수는 선언된 폭
    //   그대로(i32→int …). long long 으로 뭉뚱그리면 `int printf` 같은 실제 libc 심볼과 충돌해
    //   **직접 못 부른다**(f64→double fix 와 같은 규율 · cbe_ret_ctype).
    // ★★★ 2026-11-24 (W-20261124-2235) — 구조체를 돌려주는 C 함수는 **구조체로** 선언한다(전엔 `long long` — known-defects/ffi-import-struct-return).
    if (d->out_sidx1) low_fpf(out, "struct lw_sty_{} ", PROVEN_ARG((unsigned)(d->out_sidx1 - 1u)));
    else low_puts(out, cbe_ret_ctype(d));
    low_write(out, d->link_name.ptr, d->link_name.size);
    low_putc(out, '(');
    proven_size_t n = 0;
    for (proven_size_t q = 0; q < d->nparams; q++) {
        // ★★★ **능력은 C 로 안 넘어간다.** 그것은 **권리**이지 값이 아니다 — C 에는 그것을
        //   뜻하는 것이 없다. (FFI 를 짓다가 처음으로 그 질문을 하게 됐다.)
        if ((d->param_cap >> q) & 1u) continue;
        if ((d->param_uptr >> q) & 1u) {   // ★ `unsafe_ptr` — 구조체 바이트의 단일 생 포인터(길이 없음)
            low_fpf(out, "{}void *", proven_arg_cstr(n++ ? ", " : ""));   // void* 는 어떤 struct* 와도 ABI 호환
            continue;
        }
        if ((d->param_ufn >> q) & 1u) {    // ★ `unsafe_fn` — 콜백(함수 포인터). void* 로(어떤 fn* 와도 ABI 호환)
            low_fpf(out, "{}void *", proven_arg_cstr(n++ ? ", " : ""));
            continue;
        }
        if ((d->param_struct >> q) & 1u) {   // ★ 구조체 **by-value** — C 컴파일러가 SysV 분류
            low_fpf(out, "{}struct lw_sty_{}", proven_arg_cstr(n++ ? ", " : ""), PROVEN_ARG((unsigned)((unsigned)d->param_sidx[q])));
            continue;
        }
        if ((d->param_cstr >> q) & 1u) {   // ★ cstr — 널종단 char* 단일 포인터(길이 없음), RFC-0068 S4 · 안에서는 슬라이스 칸(RFC-0137 P3)
            low_fpf(out, "{}const char *", proven_arg_cstr(n++ ? ", " : ""));
            continue;
        }
        if ((d->param_slice >> q) & 1u) {
            // ★ 쓸 수 있는 슬라이스(`mut slice t`)는 `const` 없이 나간다 — C 가 그 칸에 쓴다(2026-10-11, extern-mut-slice-const).
            low_fpf(out, "{}{}{} *, size_t", proven_arg_cstr(n++ ? ", " : ""), proven_arg_cstr(((d->param_mutw >> q) & 1u) ? "" : "const "),
                    proven_arg_cstr(cbe_slice_ctype(d->param_ebits[q], d->param_selem[q])));   // ★ 폭으로 정직한 포인터 타입
            continue;
        }
        low_fpf(out, "{}{}", proven_arg_cstr(n++ ? ", " : ""), proven_arg_cstr(cbe_ctype(d, q)));
    }
    if (d->is_variadic) low_puts(out, n ? ", ..." : "...");   // ★ 가변인자 C 함수 (RFC-0063 §5)
    else if (!n) low_puts(out, "void");
    low_puts(out, ");\n");
}

// ★★★ **`lowent.h`** — C 가 우리를 부르려면 **선언이 필요하다**(RFC-0063 D3).
//   그 헤더를 **도구가 낸다**: 손으로 적으면 그것이 곧 **두 번째 표현**이고, 갈린다(교훈 7).
// ★★★ **C 로 나갈 수 있는 이름인가.** `rect.area` 는 **C 식별자가 아니다**(점).
//   그리고 이름을 정제해서 내보내면 그것이 곧 **두 번째 이름**이다 — 갈린다.
//   ⇒ **평범한 이름만** 내보낸다. 나머지는 `export extern` 을 쓰라고 하면 된다.
static bool cbe_c_name_ok(proven_u8str_view_t n) {
    if (!n.size) return false;
    for (proven_size_t i = 0; i < n.size; i++) {
        proven_byte_t c = n.ptr[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
                  (i && c >= '0' && c <= '9');
        if (!ok) return false;
    }
    return true;
}

// ★★★ **판정은 한 번 계산되고 여러 번 읽힌다** (RFC-0089 R1 · 단계 C, 2026-08-03).
//
//   ☞ 그 전에는 *"이 export op 이 실제로 C 심볼을 내는가"* 가 **세 곳에서 각자** 재구성됐다:
//     `--emit-h`(헤더) · export 래퍼 방출 · 그 래퍼의 전방 선언. 헤더 쪽은 `cbe_sc_tab`·`g_kc.retk`
//     (= 하강 여부·반환 종류)를 **볼 수가 없어서** 조건을 두 벌로 적었고, 갈렸다:
//     실측 — `export fn mk … output slice u32` 에 대해 헤더는 `long long mk(…)` 를 약속하는데
//     방출된 C 에는 `mk` 가 **없다**. 믿고 링크하면 undefined reference 다(리뷰 B-01).
//   ⇒ 여기서 **한 번** 계산해 `low_ir_plan_t` 에 적고, 세 자리는 그것을 **읽는다**.
bool *cbe_pure_tab, *cbe_sc_tab;
low_ir_plan_t *g_plan;
char          (*g_plan_why)[400];   // ★ 2026-10-31 — 160 바이트가 한글 까닭을 글자 가운데에서 잘라 --diag-json 이 UTF-8 이 아닌 줄을 냈다
const low_ir_t *g_planned_for;   // 같은 IR 이면 다시 안 센다(계산은 부작용이 크다)
// ★ C 이름이 겹쳤는가 — 계획이 판정하고, 방출 시작점이 그것을 읽어 **멈춘다**(단계 W).
bool g_abi_dup;
char g_abi_dup_msg[320];

// ★ RFC-0132 P4d — 내보내는 C 심볼의 서명은 **한 곳**에서 적는다. 헤더 · 앞 선언 · 정의가 이것을 부른다(전엔 세 자리가 따로 적었다).
//   named = 정의(매개변수 이름을 붙인다).
void cbe_put_export_sig(low_out_t *out, const low_ir_def_t *d, const low_ir_plan_t *pl, bool named) {
    if (pl->ret_sty1) low_fpf(out, "struct lw_sty_{} ", PROVEN_ARG((int)(pl->ret_sty1 - 1)));
    else low_puts(out, pl->ret_flt ? "double " : "long long ");
    put_export_name(out, d);
    low_putc(out, '(');
    proven_size_t n = 0;
    for (proven_size_t q = 0; q < d->nparams; q++) {
        if ((d->param_cap >> q) & 1u) continue;   // 능력은 C 에 없다
        const char *sep = n++ ? ", " : "";
        if ((d->param_slice >> q) & 1u) {
            if (named) low_fpf(out, "{}const unsigned char *p{}, size_t n{}", proven_arg_cstr(sep), PROVEN_ARG((size_t)((size_t)q)), PROVEN_ARG((size_t)((size_t)q)));
            else low_fpf(out, "{}const unsigned char *, size_t", proven_arg_cstr(sep));
        } else if ((d->param_flt >> q) & 1u) {
            if (named) low_fpf(out, "{}double x{}", proven_arg_cstr(sep), PROVEN_ARG((size_t)((size_t)q))); else low_fpf(out, "{}double", proven_arg_cstr(sep));
        } else if ((d->param_struct >> q) & 1u) {
            if (named) low_fpf(out, "{}struct lw_sty_{} s{}", proven_arg_cstr(sep), PROVEN_ARG((unsigned)((unsigned)d->param_sidx[q])), PROVEN_ARG((size_t)((size_t)q)));
            else low_fpf(out, "{}struct lw_sty_{}", proven_arg_cstr(sep), PROVEN_ARG((unsigned)((unsigned)d->param_sidx[q])));
        } else {   // ★ RFC-0054 §8-9 — 선언 폭(cbe_ctype)
            if (named) low_fpf(out, "{}{} x{}", proven_arg_cstr(sep), proven_arg_cstr(cbe_ctype(d, q)), PROVEN_ARG((size_t)((size_t)q))); else low_fpf(out, "{}{}", proven_arg_cstr(sep), proven_arg_cstr(cbe_ctype(d, q)));
        }
    }
    if (!n) low_puts(out, "void");
    low_putc(out, ')');
}
// ★ 2026-12-28 (W-20261228-1544 · known-defects/ffi-callback-no-fast) — 태그 경로에 남은 op 을 C 가 콜백으로 부를 수 있는가.
//   콜백의 주소(`unsafe_fn <op>`)는 C 이름을 쓰는데 태그 경로 op 은 그 이름을 내지 않아, `--no-fast` 로 낸 C 가 번역되지 않았다.
//   정수 · `bool` · 실수만 오가는 op 은 태그 몸을 부르는 껍데기를 낸다. 다른 모양은 까닭을 말하고 멈춘다(IRW_FNREF 의 `#error`).
static bool cbe_tagged_door_ok(const low_ir_t *ir, proven_size_t i) {
    const low_ir_def_t *d = &ir->defs[i];
    bool used = false;
    for (proven_size_t k = 0; k < ir->ndefs && !used; k++)
        for (proven_size_t c = 0; c < ir->defs[k].ncode && !used; c++)
            used = ir->defs[k].code[c].w == IRW_FNREF && (proven_size_t)(ir->defs[k].code[c].a & 0xffff) == i;
    if (!used) return false;
    if (d->param_slice | d->param_struct | d->param_vec | d->param_opt | d->param_bset | d->param_cstr |
        d->param_uptr | d->param_ufn | d->param_w128) return false;
    static const char *const scalar[] = { "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize", "idiff", "bool", "f32", "f64" };
    for (proven_size_t k = 0; k < sizeof scalar / sizeof *scalar; k++)
        if (proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr(scalar[k]))) return true;
    return false;
}

void low_cbe_plan(const low_ir_t *ir) {
    low_optabs_fit(ir->ndefs);
    g_ir_for_inline = ir;
    if (g_planned_for == ir) return;
    for (proven_size_t i = 0; i < g_optab_n; i++) {
        cbe_pure_tab[i] = false; cbe_sc_tab[i] = false;
        g_plan[i] = (low_ir_plan_t){ 0 }; g_plan_why[i][0] = 0;
    }
    cbe_mark_pure(ir, cbe_pure_tab);
    // ★★★ **변형(pmut) 전이 폐포를 먼저** — 종류 시뮬레이터의 자격 판정이 cbe_pmut 을 읽는다.
    cbe_mark_pmut(ir); cbe_mark_upanic(ir); cbe_mark_mdel(ir);
    cbe_mark_aref(ir);             // ★ 2026-11-01 — 액터를 가리키는 칸(담기 · 칸을 거친 말 · 풀어 든 사본) — 자격 판정이 읽는다
    cbe_mark_scalar(ir, cbe_sc_tab);   // ★ g_kc.retk(반환 종류)도 여기서 채워진다
    cbe_mark_vbytes(ir);           // ★ 이 유닛이 실제로 쓰는 최대 벡터 폭 — 칸 크기를 정한다
    cbe_mark_pools(ir, cbe_sc_tab);    // ★ 전부 하강한 유닛은 레코드·박스 풀이 필요 없다(가드가 지킨다)
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        low_ir_plan_t *pl = &g_plan[i];
        pl->valid     = true;
        pl->lowered   = cbe_sc_tab[i];
        pl->emittable = cbe_emittable(d);
        pl->ret_flt   = (g_kc.retk[i] == K_FLT);
        // **외부 심볼이 실제로 나오는가** — 이 한 줄이 곧 헤더가 약속해도 되는 조건이다.
        const char *why = NULL;
        if (!d->is_export || d->is_extern)   why = NULL;              // 애초에 내보내는 op 이 아니다
        else if (!pl->emittable)             why = d->lowered ? "본문이 C 백엔드에 담기엔 크다(ncode > 4096)"
                                                             : "본문이 S5 코어 밖이라 하강되지 않았다";
        // ★ RFC-0134: 점 이름(`rect.area`)도 경로 이름을 갖는다. 남는 것은 `link` 이름이 C 식별자가 아닌 경우와
        //   단형화 인스턴스(`op#T` — 틀의 이름으로 내보내지 않는다)뿐이다.
        else if (d->link_name.size && !cbe_c_name_ok(d->link_name))
                                             why = "`link` 이름이 C 식별자가 아니다";
        else if (memchr(d->name.ptr, '#', d->name.size))
                                             why = "단형화 인스턴스다 — 틀의 이름으로는 C 심볼을 내지 않는다";
        // ★★★ WO-0222 — `main` 은 C 의 진입점이 이미 쓰는 이름이다. 진입 op 이 **빠른 경로로 내려가면** 그 C 심볼이
        //   `long long main(void)` 로 나가 런처의 `int main(int, char **)` 와 부딪혔다(태그 경로 main 은 심볼을 안 내서 가려져 있었다).
        //   진입 op 은 런처가 이름표로 부른다 — C 로 따로 내보낼 이유가 없다.
        else if (d->name.size == 4 && memcmp(d->name.ptr, "main", 4) == 0)
                                             why = "이름이 C 의 `main` 과 겹친다 — 진입 op 은 런처가 부른다";
        else if (!cbe_sc_tab[i] && cbe_tagged_door_ok(ir, i)) { pl->tagged_door = true; pl->ret_flt = cbe_ret_flt(d); }
        else if (!cbe_sc_tab[i])                 why = "타입 하강이 안 됐다 — 태그 경로 op 은 C 심볼을 내지 않는다(`--why-slow` 가 그 이유를 말한다)";
        else if (d->param_w128 || cbe_out_w128(d))   // ★ W-20261105-2304 — 128 비트가 빠른 경로에 선 뒤에도 C 경계는 넘지 않는다
                                             why = "입력이나 결과가 128 비트 정수다 — C 경계를 넘지 않는다(RFC-0151 §9.4.1)";
        else if (g_kc.retk[i] != K_INT && g_kc.retk[i] != K_FLT && !(g_kc.retk[i] >= K_REC && g_kc.retk[i] < K_VIEW && cbe_sty_ok(ir, (proven_size_t)(g_kc.retk[i] - K_REC))))
                                             why = "반환이 정수 · 부동 · C 구조체가 아니다 — C 경계로 낼 모양이 아직 없다(슬라이스 · option 반환, 바이트 배치가 없는 구조체)";
        // ★★★ RFC-0132 P4d (2026-10-24) — 매개변수도 C 로 낼 모양이 있어야 한다. 전엔 구조체 · 벡터 · option · 비트셋 매개변수가
        //   C 서명에 `long long` 으로 나갔고, 감싸개는 그 값을 버린 채 0 으로 채운 칸에서 읽었다 — C 에서 무엇을 넘기든 답이 같았다
        //   (조용히 틀린 답). 이제 구조체는 `struct lw_sty_N` 으로 받고, 나머지는 심볼을 내지 않고 까닭을 말한다.
        if (!why && d->is_export && !d->is_extern)
            for (proven_size_t q = 0; q < d->nparams && !why; q++) {
                if ((d->param_cap >> q) & 1u) continue;
                if (((d->param_vec >> q) & 1u) || ((d->param_opt >> q) & 1u) || ((d->param_bset >> q) & 1u))
                    why = "매개변수가 벡터 · option · 비트셋이다 — C 경계로 낼 모양이 아직 없다";
                else if (((d->param_struct >> q) & 1u) && !cbe_sty_ok(ir, d->param_sidx[q]))
                    why = "구조체 매개변수에 C 구조체(바이트 배치)가 없다 — 슬라이스 · owned 칸을 가진 구조체";
            }
        pl->ret_sty1 = (!why && g_kc.retk[i] >= K_REC && g_kc.retk[i] < K_VIEW) ? (int)(g_kc.retk[i] - K_REC) + 1 : 0;
        pl->exported_symbol = (d->is_export && !d->is_extern && why == NULL && !d->par_wrap);   // ★ RFC-0163 — 지은 감싸개는 모듈 밖에 보이되 C 이름은 없다
        if (why && d->is_export && !d->is_extern && !d->par_wrap) {
            low_bfmt(g_plan_why[i], sizeof g_plan_why[0], "{}", proven_arg_cstr(why));
            {   // 넘쳐 잘렸으면 글자 경계까지 물린다(이어지는 바이트 10xxxxxx 를 남기지 않는다)
                size_t L_ = strlen(g_plan_why[i]);
                if (L_ + 1 >= sizeof g_plan_why[0]) {
                    while (L_ && ((unsigned char)g_plan_why[i][L_ - 1] & 0xC0) == 0x80) L_--;
                    if (L_ && (unsigned char)g_plan_why[i][L_ - 1] >= 0xC0) L_--;
                    g_plan_why[i][L_] = 0;
                }
            }
            pl->why = g_plan_why[i];
        }
    }
    // ★★★ **C 이름이 겹치면 거절한다 — 도구는 이름을 발명하지 않는다** (단계 W).
    //   C 의 이름공간은 평평하다: 한 심볼이 두 op 을 뜻할 수 없다. 단계 U ③ 이 다른 모듈의
    //   같은 이름을 허용했으므로 이 자리는 **실제로 일어난다**(`qual_a.pick` · `qual_b.pick`).
    //   ⇒ 저자가 `link "…" .` 로 가르거나(RFC-0063), 아니면 여기서 멈춘다.
    //   ☞ 조용히 지어내면 그 이름은 **아무도 약속한 적 없는 공개 이름**이 된다.
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
        if (!g_plan[i].exported_symbol) continue;
        // ★ RFC-0134: **최종 C 이름**으로 댄다. 경로 이름끼리는 한 이름 통(X-0079) 덕에 겹칠 수 없고,
        //   겹침은 `link` 이름끼리나 `link` 이름과 경로 이름 사이에서만 난다.
        char cbi[512]; proven_size_t li = cbe_export_cname(&ir->defs[i], cbi, sizeof cbi);
        proven_u8str_view_t ni = { .ptr = (const proven_u8 *)cbi, .size = li };
        for (proven_size_t j = i + 1; j < ir->ndefs && j < g_optab_n; j++) {
            if (!g_plan[j].exported_symbol) continue;
            char cbj[512]; proven_size_t lj = cbe_export_cname(&ir->defs[j], cbj, sizeof cbj);
            proven_u8str_view_t nj = { .ptr = (const proven_u8 *)cbj, .size = lj };
            if (!proven_u8str_view_eq(ni, nj)) continue;
            g_abi_dup = true;
            low_bfmt(g_abi_dup_msg, sizeof g_abi_dup_msg,
                     "two exports would be the SAME C symbol `{}` (from modules `{}` and "
                     "`{}`) — C's namespace is FLAT, and the tool will not invent a name for "
                     "you: a C symbol is a promise to another language. Give one an explicit "
                     "name: `link \"…\" .`",
                     low_sv((const char *)ni.ptr, (int)ni.size),
                     low_sv((const char *)ir->defs[i].owner_mod.ptr, (int)ir->defs[i].owner_mod.size),
                     low_sv((const char *)ir->defs[j].owner_mod.ptr, (int)ir->defs[j].owner_mod.size));
            break;
        }
        if (g_abi_dup) break;
    }
    g_planned_for = ir;
}
// ★ 읽는 쪽 — **없는 판정은 없다고 말한다**(범위 밖 def 은 심볼을 안 낸다).
const low_ir_plan_t *low_cbe_plan_of(proven_size_t di) {
    static const low_ir_plan_t none = { 0 };
    return di < g_optab_n ? &g_plan[di] : &none;
}
// ★★★ **구조체 by-value 경계가 쓰는 struct 의 C 정의를 헤더에 낸다** (2026-07-23 · RFC-0132 P4d 2026-10-24 에 내보내는 쪽을 더했다).
//   extern 이 받는 구조체와, 내보내는 C 심볼이 받거나 돌려주는 구조체. 헤더의 **내보내는 선언보다 먼저** 낸다(전엔 뒤에 있어 쓸 자리에서
//   타입이 없었다). 생성 C 의 struct 정의와 **같은 폭·순서**다 — 두 번역단위가 같은 `struct lw_sty_N` 을 보므로 갈리면 컴파일 에러다.
//   phase 0 = 내보내는 심볼이 쓰는 구조체(그 선언보다 먼저) · phase 1 = extern 만 쓰는 구조체(원래 자리 — 기준선 헤더의 글이 그대로다).
static bool cbe_hdr_struct_used(const low_ir_t *ir, proven_size_t s, bool exports) {
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        const low_ir_plan_t *pl = low_cbe_plan_of(i);
        bool on = exports ? pl->exported_symbol : (d->is_extern && (d->param_struct || d->out_sidx1) && cbe_c_name_ok(d->link_name));
        if (!on) continue;
        if (exports && pl->ret_sty1 == (int)s + 1) return true;
        if (!exports && d->out_sidx1 == s + 1) return true;   // ★ W-20261124-2235 — C 가 돌려주는 구조체
        for (proven_size_t q = 0; q < d->nparams; q++)
            if (((d->param_struct >> q) & 1u) && d->param_sidx[q] == s) return true;
    }
    return false;
}
// ★★ 2026-12-07 (W-20261207-2128) — **C 구조체 하나를 낸다 — 중첩 칸은 그 구조체 타입으로, 그 타입을 먼저.**
//   전에는 칸마다 폭으로 정수 타입을 골랐다: 구조체 칸(`a pt .`, 24 B)이 `int64_t` 한 칸(8 B)이 되어 `pair` 가 16 B 로 나갔고,
//   그런 구조체를 돌려주는 내보낸 op 은 방출한 C 가 번역되지 않았다(`_Static_assert … "lw_sty layout"`). `vm_zero_init.low` 의
//   `zf` 가 찾았다. 한 번 낸 타입은 다시 내지 않는다(헤더의 두 단계 · 본문이 같은 표를 쓴다 — cbe_sty_reset).
//   ★ W-20261209-2214 — 낸 표는 구조체 표의 칸 수만큼이다(전엔 1024 칸이고, 넘는 구조체는 정의 없이 쓰여 cc 가 «불완전한 타입» 이라 했다).
bool *g_sty_done; proven_size_t g_sty_n;
void cbe_sty_reset(void) { if (g_sty_done) memset(g_sty_done, 0, g_sty_n * sizeof *g_sty_done); }
void cbe_put_sty(low_out_t *out, const low_ir_t *ir, proven_size_t s) {
    if (s >= ir->nstructs) return;
    if (g_sty_n < ir->nstructs) {
        bool *nd = low_zalloc(ir->nstructs, sizeof *nd);
        if (!nd) { low_puts(low_stderr(), "lowentc: out of memory (struct types)\n"); return; }
        if (g_sty_done) { memcpy(nd, g_sty_done, g_sty_n * sizeof *nd); low_free(g_sty_done); }
        g_sty_done = nd; g_sty_n = ir->nstructs;
    }
    if (g_sty_done[s]) return;
    g_sty_done[s] = true;
    for (proven_size_t i = 0; i < ir->structs[s].nf; i++) {
        const low_ir_sfield_t *fi_ = &ir->structs[s].f[i];
        if (!fi_->arrn && fi_->sidx >= 0) cbe_put_sty(out, ir, (proven_size_t)fi_->sidx);
    }
    low_fpf(out, "struct lw_sty_{} {{ ", PROVEN_ARG((size_t)(s)));
    for (proven_size_t i = 0; i < ir->structs[s].nf; i++) {
        const low_ir_sfield_t *fi_ = &ir->structs[s].f[i];
        if (!fi_->arrn && fi_->sidx >= 0) {
            low_fpf(out, "struct lw_sty_{} f{}; ", PROVEN_ARG((int)(fi_->sidx)), PROVEN_ARG((size_t)(i)));
            continue;
        }
        proven_u8 sz = fi_->arrn ? fi_->arresz : fi_->size;   // ★ T2b-3d ⓓ — 배열 칸은 C 배열(`int8_t f1[4];`)
        bool fl_ = fi_->arrn ? (fi_->arrmeta & IR_FLT_BIT) != 0 : fi_->flt;
        const char *ct = fl_ ? (sz == 4 ? "float" : "double")
                       : sz == 1 ? "int8_t" : sz == 2 ? "int16_t" : sz == 4 ? "int32_t" : "int64_t";
        if (fi_->arrn) low_fpf(out, "{} f{}[{}]; ", proven_arg_cstr(ct), PROVEN_ARG((size_t)(i)), PROVEN_ARG((unsigned)((unsigned)fi_->arrn)));
        else low_fpf(out, "{} f{}; ", proven_arg_cstr(ct), PROVEN_ARG((size_t)(i)));
    }
    low_puts(out, "};\n");
}
void cbe_hdr_structs(low_out_t *out, const low_ir_t *ir, int phase) {
    for (proven_size_t s = 0; s < ir->nstructs; s++) {
        bool ex = cbe_hdr_struct_used(ir, s, true);
        bool used = phase == 0 ? ex : (!ex && cbe_hdr_struct_used(ir, s, false));
        if (!used) continue;
        cbe_put_sty(out, ir, s);
    }
}

int low_cbe_emit_header(const low_ir_t *ir, low_out_t *out) {
    low_optabs_fit(ir->ndefs);
    int n = 0, nx = 0;
    cbe_sty_reset();   // ★ 2026-12-07 — 구조체 타입은 헤더 한 장에 한 번(두 단계가 같은 표)
    // ★★★ **헤더도 같은 판정을 쓴다** (RFC-0089 R1) — 그러려면 그 판정이 여기서도 **계산돼 있어야**
    //   한다. 전에는 헤더 경로가 하강 분석을 아예 안 돌려서 `cbe_sc_tab`·`g_kc.retk` 를 **볼 수가 없었고**,
    //   그래서 조건을 두 벌로 적게 됐다. 계산은 한 번이고(같은 IR 이면 재사용), 독자는 셋이다.
    low_cbe_plan(ir);
    // ★★★ **헤더가 자기 눈금을 적는다** (호환성 epoch · 2026-08-05).
    //   이 종이를 받아 가는 사람은 우리 저장소를 안 읽는다 — 읽는 것은 **이 파일뿐**이다.
    //   그러니 *"이것이 어느 원점의 표면이고, 그 원점이 무엇을 약속하는가"* 를 여기 적는다.
    //   ☞ 그리고 이 줄은 기준선(`docs/abi-surface.h`)에도 그대로 들어가므로, epoch 를 옮기면
    //     `check-abi` 가 **표면 diff 로** 그것을 본다 — 눈금은 조용히 움직일 수 없다.
    low_puts(out, "/* generated by lowentc --emit-h — do not edit.\n"
          "   ★ 이 헤더는 **도구가 낸다**: 손으로 적으면 시그니처가 두 곳에 살고, 갈린다.\n"
          "\n"
          "   lowent ABI epoch: " LOW_ABI_EPOCH " (" LOW_ABI_EPOCH_STATUS ")\n"
          "     PROMISED:  this surface is recorded and gated — it cannot change SILENTLY.\n"
          "     NOT YET:   that it will not change. The language is still in development,\n"
          "                so the surface MAY still move; it will be ANNOUNCED when it does.\n"
          "     ☞ an epoch is the ORIGIN you measure compatibility from — hence a date. */\n");
    // ★ RFC-0134 N2 — 헤더 가드도 모듈마다: `LW_<길이><모듈>_H`. 전엔 모두 `LOWENT_H` 라 두 Lowent 헤더를 함께
    //   넣으면 둘째가 통째로 사라졌다. 모듈은 내보내는 op 의 첫 모듈(없으면 첫 def 의 모듈)이다.
    {
        proven_u8str_view_t gm = { 0 };
        for (proven_size_t i = 0; i < ir->ndefs && !gm.size; i++)
            if (low_cbe_plan_of(i)->exported_symbol) gm = ir->defs[i].owner_mod;
        for (proven_size_t i = 0; i < ir->ndefs && !gm.size; i++) gm = ir->defs[i].owner_mod;
        if (gm.size) low_fpf(out, "#ifndef LW_{}{}_H\n#define LW_{}{}_H\n", PROVEN_ARG((size_t)((size_t)gm.size)), low_sv((const char *)gm.ptr, (int)gm.size), PROVEN_ARG((size_t)((size_t)gm.size)), low_sv((const char *)gm.ptr, (int)gm.size));
        else low_puts(out, "#ifndef LW_H\n#define LW_H\n");
    }
    low_puts(out, "#include <stddef.h>\n#include <stdint.h>\n"
          "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n");
    cbe_hdr_structs(out, ir, 0);   // ★ RFC-0132 P4d — 내보내는 심볼의 구조체는 그 선언보다 먼저
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        // ★★★ **헤더와 오브젝트는 같은 판별자를 써야 한다** (2026-08-02 실측 수리).
        //   여기는 `is_export && !is_extern` 만 봤고, **래퍼를 실제로 내는 자리**(아래 6257 근처)는
        //   거기에 `cbe_emittable(d)` 를 **하나 더** 걸고 있었다. 두 조건이 갈리면 헤더가
        //   **오브젝트에 없는 심볼을 약속한다** — 믿고 링크하면 실패한다.
        //   ☞ 실측: `blink.low` 의 `export proc start`(cap 을 받는다)에 대해
        //     `--emit-h` 는 `long long start(void);` 를 냈는데 `--emit-c` 는 정의를 안 냈다.
        //   ⇒ 같은 술어를 쓴다. 헤더가 약속하는 것과 오브젝트가 주는 것은 **한 뜻**이어야 한다.
        // ★★★ **헤더는 판정을 읽는다 — 다시 세지 않는다** (RFC-0089 R1 · 단계 C).
        //   그 전에는 여기서 `is_export && !is_extern && cbe_emittable` 만 봤고, 래퍼를 실제로
        //   내는 자리는 거기에 **하강 여부와 반환 종류를 더** 걸었다 ⇒ 헤더가 오브젝트에 없는
        //   심볼을 약속했다. 이제 **한 기록**이 그 판정이고, 세 자리가 그것을 읽는다.
        const low_ir_plan_t *pl = low_cbe_plan_of(i);
        if (!pl->exported_symbol) {
            // ☞ **조용히 빠지지 않는다**: export 라고 적었는데 심볼이 안 나오면 그 사실과 이유를 말한다.
            if (d->is_export && !d->is_extern && pl->why) {
                low_puts(out, "/* not exported: ");
                low_write(out, d->name.ptr, d->name.size);
                low_fpf(out, " \u2014 {} */\n", proven_arg_cstr(pl->why));
                low_puts(low_stderr(), "lowentc: W-EXPORT-NOSYM: op '");
                low_write(low_stderr(), d->name.ptr, d->name.size);
                low_fpf(low_stderr(), "' is `export` but NO C symbol is emitted for it \u2014 {}. "
                                "The header therefore does NOT declare it: a header that promises a "
                                "symbol the object does not define fails at LINK time\n", proven_arg_cstr(pl->why));
            }
            continue;
        }
        // ★★★ float 반환은 **double** 로 선언한다 — 전엔 언제나 `long long` 이라, `output f64` 인
        //   export op 이 헤더엔 `long long`(정수 레지스터)·정의엔 `double`(부동 레지스터)로 갈렸다.
        //   헤더를 믿는 C 소비자(콜백 등록 포함)가 정수 레지스터에서 반환을 읽어 쓰레기를 냈다.
        //   래퍼(g_kc.retk==K_FLT?double)·정의는 정직했는데 헤더만 빠졌다 — 시그니처가 두 곳에 살고 갈렸다.
        cbe_put_export_sig(out, d, pl, false);   // ★ RFC-0132 P4d — 서명은 한 곳에서
        low_puts(out, ";\n");
        n++;
    }

    // ★★★ **그리고 `extern` 도 낸다 — 이 헤더가 존재하는 이유가 바로 여기다** (2026-07-20).
    //
    //   ☞ **전엔 `extern` 을 헤더에서 빼고 있었다**(`!d->is_export || d->is_extern` 로 걸렀다).
    //     그래서 C 쪽 정의를 쓰는 사람에게는 **포함할 것이 없었고**, 시그니처가 갈려도
    //     아무도 몰랐다. 실측(2026-07-20): `lw_c_add(long long, long long)` 을 인자 **하나**로
    //     선언하니 `check: ok` + `cc` 경고 0 + **실행마다 달라지는 쓰레기 값**이 나왔다.
    //     ⇒ 이 저장소에서 **조용히 틀린 답이 나오는 유일한 자리**였다.
    //
    //   ★★★ 그리고 이 함수의 머리 주석이 그 원칙을 **이미** 적어 두고 있었다:
    //     *"손으로 적으면 시그니처가 두 곳에 살고, 갈린다"*. 정확히 그 일이 났다 —
    //     원칙은 있었고, **물리는 방향에만 적용을 안 했다.** (교훈 7 이 자기 자리에서 물렸다.)
    //
    //   ⇒ 이제 C 쪽 정의 파일이 이 헤더를 **include 하면** 불일치가 **컴파일 에러**가 된다.
    //     ☞ 정직히: **include 를 강제할 수는 없다.** C 는 번역 단위를 건너 검사하지 않는다.
    //       도구가 할 수 있는 것은 **검사받을 수단을 주는 것**까지이고, 그것을 여기서 한다.
    //       (libc 처럼 표준 헤더에 이미 있는 심볼은 생성 C 가 그 헤더를 포함하므로 **이미** 잡힌다.)
    // ★★★ **구조체 by-value extern 이 쓰는 struct 의 C 정의를 헤더에 낸다** (2026-07-23).
    //   ☞ 전엔 이 정의가 없어(생성 C 에만 있었다) struct by-value extern 을 통째로 건너뛰고
    //     "이 경계는 검사받지 못한다"고 주석만 달았다. 그런데 **viewable 구조체는 필드가 전부
    //     sized 스칼라**(경계에서 바이트로 짓는 규칙 · line ~1339)라, 그 정의는 stdint/float/double
    //     뿐이고 **헤더 안전**하다(중첩·내부 타입 없음). ⇒ 정의를 내면 struct by-value extern 도
    //     다른 extern 과 똑같이 include 로 시그니처가 검사된다 — 헤더가 존재하는 바로 그 이유다.
    //   생성 C 의 struct 정의(line ~4332)와 **같은 폭·순서**로 낸다(두 곳이 갈리면 안 되지만, C
    //     컴파일러가 두 번역단위에서 같은 `struct lw_sty_N` 를 보므로 불일치는 컴파일 에러가 된다).
    cbe_hdr_structs(out, ir, 1);   // extern 만 쓰는 구조체(내보내는 쪽이 쓰는 것은 위에서 이미 냈다 — RFC-0132 P4d)
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->is_extern) continue;
        if (!cbe_c_name_ok(d->link_name)) continue;
        if (!nx) low_puts(out, "\n/* ── `extern` op: C 쪽 정의는 이 헤더를 include 하라 ──\n"
                       "   그러면 시그니처 불일치가 컴파일 에러가 된다. 안 하면 아무도 안 잡는다. */\n");
        cbe_extern_proto(ir, d, out);
        nx++;
    }
    low_puts(out, "\n#ifdef __cplusplus\n}\n#endif\n#endif\n");
    return n + nx;
}



// ★★ RFC-0197 P8-3 — 프로세스에 하나뿐인 자리를 잠금 없이 고치는 낱말. 이런 태스크는 진짜 스레드로 안 보낸다(협조적으로 돌면 답은 같다).
//   상자 · 레코드는 여기 없다 — 워커마다 제 구간을 받는다(LW_PRELUDE 의 lw_schedule). 스택 · 비트셋 · 벡터 풀, 두 뿌리(고정 창 · 힙),
//   소켓 · 자식 프로세스의 표, 터미널 설정은 나눠져 있지 않다.
static bool cbe_shared_state(low_irw_t w) {
    switch (w) {
        case IRW_SNEW: case IRW_BNEW: case IRW_BUNION: case IRW_BINTER: case IRW_BDIFF: case IRW_BCOMPL:
        case IRW_SPLAT: case IRW_VLOAD: case IRW_VLOADM: case IRW_BITCAST:
        case IRW_ALLOCB: case IRW_GROWB: case IRW_RMARK: case IRW_RRESET:
        case IRW_NPAIR: case IRW_NLISTEN: case IRW_NCONNECT: case IRW_NACCEPT: case IRW_NCLOSE:
        case IRW_PSPAWN: case IRW_PREAD: case IRW_PPOLL: case IRW_PWAIT: case IRW_PWAITANY: case IRW_PKILL:
        case IRW_TTYRAW: return true;
        default: return false;
    }
}
bool cbe_needs_peer(const low_ir_t *ir, proven_size_t d, int depth) {
    if (depth > 8 || d >= ir->ndefs) return true;          // 모르면 **안전한 쪽**(협조적)으로
    for (proven_size_t i = 0; i < ir->defs[d].ncode; i++) {
        low_irw_t w = ir->defs[d].code[i].w;
        if (w == IRW_CHRECV || w == IRW_CHSEND || w == IRW_AWAIT) return true;
        // ★★★ 2026-11-11 (W-20261111-0940 O4) — **우편함을 만지는 태스크도 진짜 스레드로 안 보낸다.** 우편함(lw_ambox · lw_amb_*)과
        //   빠른 액터의 자리(lw_fa_mem · lw_fa_own)는 프로세스에 하나다 — 워커 둘이 같이 넣고 빼면 줄이 깨진다. 실측(64 태스크가
        //   저마다 띄운 액터에 `spawn send` + `drain`, LOWENT_THREADS=1): 10 번 중 2 번 죽었고, 더 긴 판은 6 번 중 5 번 죽고 1 번은
        //   틀린 답이었다. 액터에게 기다리는 `send`(처리 코드 부름)도 같다 — 넘겨받은 액터를 두 워커가 같이 고친다. «다르게 굴 수 있는
        //   것은 안 보낸다»(cancel_on_error 와 같은 규율) — 답은 협조적 실행의 답 그대로다.
        if (w == IRW_ASEND || w == IRW_TASEND || w == IRW_DRAIN || w == IRW_SCHED || w == IRW_TSPAWN) return true;
        if (cbe_shared_state(w)) return true;
        if (w == IRW_CALL) {
            proven_size_t c = IR_CALL_IDX(ir->defs[d].code[i].a);
            if (c < ir->ndefs && ir->defs[c].is_actor) return true;
            if (cbe_needs_peer(ir, c, depth + 1)) return true;
        }
    }
    return false;
}

bool cbe_uses_proc(const low_ir_t *ir) {   // ★ RFC-0136 — 프로세스 잎을 쓰는가
    for (proven_size_t d = 0; d < ir->ndefs; d++)
        for (proven_size_t i = 0; i < ir->defs[d].ncode; i++) {
            low_irw_t w = ir->defs[d].code[i].w;
            if (w == IRW_PSPAWN || w == IRW_PREAD || w == IRW_PPOLL || w == IRW_PWAIT || w == IRW_PWAITANY || w == IRW_PKILL) return true;
        }
    return false;
}
bool cbe_uses_reactor(const low_ir_t *ir) {
    for (proven_size_t d = 0; d < ir->ndefs; d++)
        for (proven_size_t i = 0; i < ir->defs[d].ncode; i++)
            if (ir->defs[d].code[i].w == IRW_RNEW || ir->defs[d].code[i].w == IRW_RREAD ||
                ir->defs[d].code[i].w == IRW_RWRITE) return true;
    return false;
}

// ★ 이 def 이 **벡터 슬롯을 쓸 수 있는가**. 아니면 되감기 코드를 **한 줄도 안 낸다** —
//   안 그러면 벡터를 안 쓰는 프리스탠딩 op 이 `lw_vec_outside` 를 통해 박스·레코드·스택 풀을
//   **끌고 들어온다**(bss 0 이 계약인 자리에서 그것은 회귀다). 벡터는 splat/load·벡터 파라미터·
//   벡터 반환으로만 들어온다 — 셋 다 정적으로 보인다.
// ★ 이 def 에 **풀 되감기**를 낼 수 있는가(F1). C 는 호출자의 `loc[]` 를 훑을 수 없으므로,
//   `mut_ref` 로 남의 지역에 써 넣을 수 있는 op 에는 **아예 안 낸다** — 유일한 안전 구멍을
//   정적으로 막는다(그 대가로 그런 op 은 옛 규율 그대로 단조 증가한다: 정직한 보수).
bool cbe_pool_gc_ok(const low_ir_def_t *d) {
    if (d->takes_ref_arg) return false;
    for (proven_size_t j = 0; j < d->ncode; j++)
        if (d->code[j].w == IRW_REF || d->code[j].w == IRW_MREF) return false;
    return true;
}
static bool cbe_uses_vec_1(const low_ir_def_t *d) {
    if (d->param_vec) return true;
    for (proven_size_t j = 0; j < d->ncode; j++)
        switch (d->code[j].w) {
            case IRW_SPLAT: case IRW_VLOAD: case IRW_VLOADM: case IRW_VSTORE: case IRW_VSTOREM:
            case IRW_VAVG:  case IRW_SELECT: case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE: case IRW_VLOOKUP:
            case IRW_RADD:  case IRW_RMUL: case IRW_RMIN: case IRW_RMAX: case IRW_MANY: case IRW_MALL:
                return true;
            default: break;
        }
    return false;
}
// ★★★ **판정은 호출 그래프의 고정점이다** (RFC-0089 후속 F2, 2026-08-04).
//   단계 B 는 이 판정을 **한 단계**만 봤다: 벡터를 **그냥 통과시키기만** 하는 op(부르고 돌려주고,
//   자기는 벡터 낱말을 하나도 안 쓰는)이 루프에 끼면 그 프레임은 안 되감았다 — 안전하지만
//   완전하지 않았고, RFC-0089 §9-2 에 그렇게 적어 두었다. 이제 **부르는 쪽으로 전파**한다.
bool *g_vecfn; const low_ir_t *g_vecfn_for;
void cbe_vecfn_all(const low_ir_t *ir) {
    if (g_vecfn_for == ir) return;
    for (proven_size_t i = 0; i < g_optab_n; i++) g_vecfn[i] = false;
    for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) g_vecfn[i] = cbe_uses_vec_1(&ir->defs[i]);
    for (bool moved = true; moved; ) {          // 고정점: 부르는 쪽으로 번진다
        moved = false;
        for (proven_size_t i = 0; i < ir->ndefs && i < g_optab_n; i++) {
            if (g_vecfn[i]) continue;
            const low_ir_def_t *d = &ir->defs[i];
            for (proven_size_t j = 0; j < d->ncode; j++)
                if (d->code[j].w == IRW_CALL && IR_CALL_IDX(d->code[j].a) < g_optab_n && g_vecfn[IR_CALL_IDX(d->code[j].a)]) {
                    g_vecfn[i] = true; moved = true; break;
                }
        }
    }
    g_vecfn_for = ir;
}
const low_ir_t *g_vecfn_ir;   // 방출 중인 IR(고정점 표를 읽으려면 필요하다)
bool cbe_uses_vec(const low_ir_def_t *d) {
    if (!g_vecfn_ir) return cbe_uses_vec_1(d);
    proven_size_t i = (proven_size_t)(d - g_vecfn_ir->defs);
    return (i < g_optab_n && i < g_vecfn_ir->ndefs) ? g_vecfn[i] : cbe_uses_vec_1(d);
}
bool cbe_uses_conc(const low_ir_t *ir) {
    for (proven_size_t d = 0; d < ir->ndefs; d++)
        for (proven_size_t i = 0; i < ir->defs[d].ncode; i++)
            switch (ir->defs[d].code[i].w) {
                case IRW_ASEND: case IRW_TASEND: case IRW_DRAIN: case IRW_SCHED:
                case IRW_TSPAWN: case IRW_YIELD: case IRW_CHNEW: case IRW_CHSEND:
                case IRW_CHRECV: case IRW_AWAIT: case IRW_CANCELSCOPE:
                    return true;
                default: break;
            }
    return false;
}

// ── ★★★ RFC-0163 — **나누어 부른다** (2026-12-01 · W-20261201-2000) ──────────────────────────────
//   일꾼 무리는 프로세스에 하나이고 처음 나눌 때 지어 남긴다(부를 때마다 스레드를 지으면 16 조각에 0.3 ms — 잰 값은
//   `ops/benchmark/RESULTS-2026-12-01-PAR-CALL.md`). 부른 쪽도 조각을 집는다. 무리를 다른 흐름이 쓰고 있으면 기다리지 않고
//   혼자 돈다 ⇒ 교착이 없다. 스레드를 못 지어도 부른 쪽이 모든 조각을 돈다. 답은 조각의 수에 기대지 않는다(DET-1).
//   ★ 나누는 것은 **빠른 판으로 내려간 op** 뿐이다: 태그 경로의 몸은 프로세스에 하나인 풀(상자 · 레코드 …)을 만져 여럿이 함께 돌 수 없다.
bool cbe_par_ok(const low_ir_t *ir, proven_size_t i) {
    const low_ir_def_t *d = &ir->defs[i];
    if (i >= g_optab_n || !cbe_sc_tab[i] || !cbe_emittable(d) || !d->is_par || d->canon_of || d->par_bulk) return false;
    if (d->par_param >= d->nparams || !((d->param_slice >> d->par_param) & 1u)) return false;
    if (g_argmask[i] & ~(unsigned)(LWA_AI | LWA_AS | LWA_AF)) return false;
    return cbe_ret_scalar(i) || g_kc.retk[i] == K_INT;
}
bool cbe_bulk_ok(const low_ir_t *ir, proven_size_t i) {
    const low_ir_def_t *d = &ir->defs[i];
    if (i >= g_optab_n || !cbe_sc_tab[i] || !cbe_emittable(d) || d->bulk_id < 0 || d->bulk_id >= (proven_i32)ir->nbulks || d->canon_of) return false;
    if (g_argmask[i] & ~(unsigned)(LWA_AI | LWA_AS | LWA_AF)) return false;
    return cbe_ret_scalar(i) || g_kc.retk[i] == K_INT;
}
static void cbe_par_fold_op(low_out_t *out, proven_u8 red_op, unsigned bits, bool sgn, bool is_usize) {   // x = 앞까지 · y = 조각의 답 → x
    const char *ty = sgn ? "long long" : "unsigned long long";
    low_fpf(out, "{{ {} X = ({})x, Y = ({})y, Z; ", proven_arg_cstr(ty), proven_arg_cstr(ty), proven_arg_cstr(ty));
    if (!red_op || red_op == 1) {   // reduce 가 없으면 조각의 길이를 더한다
        low_puts(out, "Z = X + Y; ");
        if (red_op) {
            low_puts(out, "if (Z < X");
            if (bits < 64) low_fpf(out, " || (Z >> {})", PROVEN_ARG((unsigned)bits));
            else if (is_usize) low_puts(out, " || Z > (unsigned long long)SIZE_MAX");
            low_puts(out, ") lw_panic(\"integer overflow at the declared width\"); ");
        }
    } else if (red_op == 8 || red_op == 9) {
        low_fpf(out, "unsigned long long u_ = (unsigned long long)X {} (unsigned long long)Y; ",
                proven_arg_cstr(red_op == 8 ? "+" : "*"));
        if (bits < 64) {
            low_fpf(out, "unsigned long long m_ = (1ULL << {}) - 1ULL; u_ &= m_; ", PROVEN_ARG((unsigned)bits));
            if (sgn) low_fpf(out, "if (u_ & (1ULL << {})) u_ |= ~m_; ", PROVEN_ARG((unsigned)(bits - 1)));
        }
        low_fpf(out, "Z = ({})u_; ", proven_arg_cstr(ty));
    } else
        low_fpf(out, "Z = {}; ", proven_arg_cstr(red_op == 3 ? "X < Y ? X : Y" : red_op == 4 ? "X > Y ? X : Y"
                     : red_op == 5 ? "X & Y" : red_op == 6 ? "X | Y" : "X ^ Y"));
    low_puts(out, "x = (long long)Z; }\n");
}
static void cbe_par_fold(low_out_t *out, const low_ir_def_t *d) {
    proven_u8str_view_t ot = d->out_tyname;
    bool sgn = ot.size && ot.ptr[0] == (proven_byte_t)'i';
    unsigned bits = ot.size == 2 ? 8u : (ot.size == 3 && ot.ptr[1] == (proven_byte_t)'1') ? 16u
                  : (ot.size == 3 && ot.ptr[1] == (proven_byte_t)'3') ? 32u : 64u;
    cbe_par_fold_op(out, d->red_op, bits, sgn, ot.size == 5 && ot.ptr[0] == (proven_byte_t)'u');
}
// ── ★★★ RFC-0171 — `parallel do` 의 갈래를 일꾼 무리에 나눈다 (2026-12-07 · W-20261206-2240) ─────────────────────────────
//   하강이 갈래 부름에 단 표시(IR_CALL_PD*)와 꼴(<읽기>* CALL STORE)을 읽는다. 갈래의 인자는 부르는 쪽이 적힌 차례대로 모으고(VM 과 같은
//   자리에서), 부름만 미뤘다가 끝 갈래의 STORE 뒤에 한꺼번에 나눠 돌린 다음 답을 각 `let` 칸에 옮긴다. 갈래는 무트랩 `fn` 이고 쓰는 곳은 제
//   답 칸 하나뿐이므로(하강 · E-PARDO-*) 차례를 바꿔도 답이 같다.
//   ★ 나누는 것은 빠른 판으로 내려간 받는 op 이고 답이 수일 때뿐이다(cbe_par_ok 와 같은 까닭 — 태그 경로의 몸은 프로세스에 하나인 풀을 만진다).
//     아니면 그 블록은 적힌 차례대로 돈다 — 답은 같고, `--why-slow` 가 그렇다고 말한다.
//   ★ 일꾼은 부른 쪽의 깊이(lw_depth)와 스택 예산(lw_sbytes)을 이어받는다 — 순차로 돌 때와 같은 자리에서 한도에 닿게.
static bool cbe_pd_callee_ok(const low_ir_t *ir, proven_size_t ci) {
    if (ci >= ir->ndefs || ci >= g_optab_n || !cbe_sc_tab[ci] || !cbe_emittable(&ir->defs[ci])) return false;
    if (g_argmask[ci] & ~(unsigned)(LWA_AI | LWA_AS | LWA_AF)) return false;
    if (g_abox[ci] || cbe_pmut(&ir->defs[ci])) return false;
    return cbe_ret_scalar(ci);
}
// k = 첫 갈래(OPEN) 부름의 자리. 끝 갈래(CLOSE)까지 모두 나눌 수 있으면 갈래 수, 아니면 0 · 그 까닭
int cbe_pd_region(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t k, proven_size_t *close_at, const char **why) {
    int n = 0;
    const char *w_ = "the block's shape changed after lowering";
    for (proven_size_t i = k; i < d->ncode; i++) {
        const low_ir_ins_t *in = &d->code[i];
        if (in->w == IRW_BR || in->w == IRW_BRZ || in->w == IRW_SWITCH || in->w == IRW_RET || in->w == IRW_PANIC) break;
        if (in->w != IRW_CALL) continue;
        if (!(in->a & IR_CALL_PD) || i + 1 >= d->ncode || d->code[i + 1].w != IRW_STORE) break;
        const proven_i64 s_ = d->code[i + 1].a;
        if (s_ < 0 || (proven_size_t)s_ >= d->nlocals || (s_ < 64 && ((d->loc_w128 >> s_) & 1u))) break;
        if (!cbe_pd_callee_ok(ir, IR_CALL_IDX(in->a))) {
            w_ = "a branch calls an op whose answer is not an integer, or that the native fast path does not lower";
            break;
        }
        n++;
        if (in->a & IR_CALL_PDCLOSE) {
            if (close_at) *close_at = i;
            if (n < 2) { if (why) *why = "the block has one branch"; return 0; }
            if (why) *why = NULL;
            return n <= 64 ? n : 0;
        }
    }
    if (why) *why = w_;
    return 0;
}
bool cbe_pd_def(const low_ir_t *ir, proven_size_t i) {   // 이 op 의 빠른 판이 나누는 `parallel do` 가 있는가
    if (i >= ir->ndefs || i >= g_optab_n || !cbe_sc_tab[i] || !cbe_emittable(&ir->defs[i]) || ir->defs[i].canon_of) return false;
    const low_ir_def_t *d = &ir->defs[i];
    for (proven_size_t k = 0; k < d->ncode; k++)
        if (d->code[k].w == IRW_CALL && (d->code[k].a & IR_CALL_PDOPEN) && cbe_pd_region(ir, d, k, NULL, NULL)) return true;
    return false;
}
const char *low_cbe_pd_why(const low_ir_t *ir, proven_size_t i) {   // 빠른 판인데 `parallel do` 를 차례대로 도는 까닭(없으면 NULL)
    low_optabs_fit(ir->ndefs);
    if (i >= ir->ndefs || i >= g_optab_n || !cbe_sc_tab[i] || ir->defs[i].canon_of) return NULL;
    const low_ir_def_t *d = &ir->defs[i];
    for (proven_size_t k = 0; k < d->ncode; k++) {
        if (d->code[k].w != IRW_CALL || !(d->code[k].a & IR_CALL_PDOPEN)) continue;
        const char *w = NULL;
        if (!cbe_pd_region(ir, d, k, NULL, &w) && w) return w;
    }
    return NULL;
}
void cbe_emit_par(const low_ir_t *ir, low_out_t *out) {
    bool any = false;
    for (proven_size_t i = 0; i < ir->ndefs; i++) if (cbe_par_ok(ir, i) || cbe_bulk_ok(ir, i) || cbe_pd_def(ir, i)) { any = true; break; }
    if (!any) return;
    low_puts(out,
      "#if !defined(LW_FREESTANDING) && !defined(LW_NOPOSIX)\n"
      "#ifndef LW_HAS_NCPU\n#define LW_HAS_NCPU 1\n"
      "static int lw_ncpu(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); if (n < 1) n = 1; if (n > 64) n = 64; return (int)n; }\n"
      "#endif\n"
      "static struct { pthread_mutex_t m, busy; pthread_cond_t go, fin; int nth, next, K, left; void (*f)(void *); char *ts; size_t sz; } lw_pp ="
      " { PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, 0, 0, 0, 0 };\n"
      "static void lw_pp_take(void) {\n"     // m 을 쥔 채 들어와 쥔 채 나간다
      "    int c = lw_pp.next++; void (*f)(void *) = lw_pp.f; char *t = lw_pp.ts + (size_t)c * lw_pp.sz;\n"
      "    pthread_mutex_unlock(&lw_pp.m); f(t); pthread_mutex_lock(&lw_pp.m);\n"
      "    if (--lw_pp.left == 0) pthread_cond_signal(&lw_pp.fin);\n"
      "}\n"
      "static void *lw_pp_main(void *u) { (void)u; pthread_mutex_lock(&lw_pp.m);\n"
      "    for (;;) { while (lw_pp.next >= lw_pp.K) pthread_cond_wait(&lw_pp.go, &lw_pp.m); lw_pp_take(); } return 0; }\n"
      "static void lw_pp_run(void (*f)(void *), void *ts, size_t sz, int K) {\n"
      "    if (K < 2 || pthread_mutex_trylock(&lw_pp.busy)) { for (int c = 0; c < K; c++) f((char *)ts + (size_t)c * sz); return; }\n"
      "    pthread_mutex_lock(&lw_pp.m);\n"
      "    lw_pp.f = f; lw_pp.ts = ts; lw_pp.sz = sz; lw_pp.K = lw_pp.left = K; lw_pp.next = 0;\n"
      "    while (lw_pp.nth < K - 1) { pthread_t h; if (pthread_create(&h, 0, lw_pp_main, 0)) break; pthread_detach(h); lw_pp.nth++; }\n"
      "    for (int c = 1; c < K; c++) pthread_cond_signal(&lw_pp.go);\n"
      "    while (lw_pp.next < lw_pp.K) lw_pp_take();\n"
      "    while (lw_pp.left) pthread_cond_wait(&lw_pp.fin, &lw_pp.m);\n"
      "    pthread_mutex_unlock(&lw_pp.m); pthread_mutex_unlock(&lw_pp.busy);\n"
      "}\n"
      "static int lw_pp_k(size_t n, size_t mn) {\n"
      "    if (mn && n / mn < 2) return 1;\n"
      "    int K = lw_ncpu(); const char *e = getenv(\"LOWENT_WORKERS\"); if (e) { int w = atoi(e); if (w >= 1) K = w; }\n"
      "    if (K > 64) K = 64; if (mn && n / mn < (size_t)K) K = (int)(n / mn); if ((size_t)K > n) K = (int)n; return K < 1 ? 1 : K;\n"
      "}\n"
      "#else\n"     // 스레드가 없다 — 순차가 올바른 구현이다
      "static void lw_pp_run(void (*f)(void *), void *ts, size_t sz, int K) { for (int c = 0; c < K; c++) f((char *)ts + (size_t)c * sz); }\n"
      "static int lw_pp_k(size_t n, size_t mn) { (void)n; (void)mn; return 1; }\n"
      "#endif\n");
    // ★ RFC-0171 — 갈래 n 개를 일꾼 K 개(LOWENT_WORKERS · 코어 수 · n 중 작은 것)에 나눈다. 일꾼 c 는 갈래 c, c+K, … 를 돈다. K 가 1 이면 부른 쪽이 차례대로 돈다.
    { bool anypd = false;
      for (proven_size_t i = 0; i < ir->ndefs; i++) if (cbe_pd_def(ir, i)) { anypd = true; break; }
      if (anypd)
        low_puts(out,
          "typedef struct { void (*f)(void *); char *ts; size_t sz; int n, k, c; } lw_pdc;\n"
          "static void lw_pd_chunk(void *p_) { lw_pdc *q = p_; for (int j = q->c; j < q->n; j += q->k) q->f(q->ts + (size_t)j * q->sz); }\n"
          "static void lw_pd_run(void (*f)(void *), void *ts, size_t sz, int n) {\n"
          "    int K = lw_pp_k((size_t)n, 1);\n"
          "    if (K < 2) { for (int j = 0; j < n; j++) f((char *)ts + (size_t)j * sz); return; }\n"
          "    lw_pdc q[64]; for (int c = 0; c < K; c++) { q[c].f = f; q[c].ts = (char *)ts; q[c].sz = sz; q[c].n = n; q[c].k = K; q[c].c = c; }\n"
          "    lw_pp_run(lw_pd_chunk, q, sizeof q[0], K);\n"
          "}\n"); }
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (!cbe_pd_def(ir, i)) continue;
        const low_ir_def_t *d = &ir->defs[i];
        int id = 0;
        for (proven_size_t k = 0; k < d->ncode; k++) {
            if (d->code[k].w != IRW_CALL || !(d->code[k].a & IR_CALL_PDOPEN)) continue;
            const int myid = id++;
            proven_size_t ca = 0;
            const int n = cbe_pd_region(ir, d, k, &ca, NULL);
            if (!n) continue;
            proven_size_t mi = 1, ms = 1, mf = 1;   // 칸의 크기 — 부르는 자리의 ci · cs · cf 와 같은 셈(아래 IRW_CALL)
            for (proven_size_t p = k; p <= ca; p++) {
                if (d->code[p].w != IRW_CALL) continue;
                const low_ir_def_t *ce = &ir->defs[IR_CALL_IDX(d->code[p].a)];
                proven_size_t ni = 0, ns = 0, nfl = 0;
                for (proven_size_t q = 0; q < ce->nparams; q++) {
                    if ((ce->param_slice >> q) & 1u) ns++;
                    else if ((ce->param_flt >> q) & 1u) nfl++;
                    else if ((ce->param_w128 >> q) & 1u) ni += 2;
                    else if (!((ce->param_struct >> q) & 1u) && !((ce->param_bset >> q) & 1u) && !((ce->param_opt >> q) & 1u) && !((ce->param_vec >> q) & 1u)) ni++;
                }
                if (ni > mi) { mi = ni; }
                if (ns > ms) { ms = ns; }
                if (nfl > mf) { mf = nfl; }
            }
            low_puts(out, "struct lw_pdt_"); put_sym(out, d);
            low_fpf(out, "_{} {{ _Alignas(64) int j; int dep; long sb; long long ci[{}]; lw_sl cs[{}]; double cf[{}]; long long r; }};\n",
                    PROVEN_ARG(myid), PROVEN_ARG((size_t)mi), PROVEN_ARG((size_t)ms), PROVEN_ARG((size_t)mf));
            low_puts(out, "static void lw_pdw_"); put_sym(out, d); low_fpf(out, "_{}(void *p_) {{\n    struct lw_pdt_", PROVEN_ARG(myid));
            put_sym(out, d);
            low_fpf(out, "_{} *t = p_; int dep0_ = lw_depth_tls(); long sb0_ = lw_sbytes; lw_depth_tls_set(t->dep); lw_sbytes = t->sb;\n"
                         "    long long *ci = t->ci; lw_sl *cs = t->cs; double *cf = t->cf; (void)ci; (void)cs; (void)cf;\n"
                         "    switch (t->j) {{\n", PROVEN_ARG(myid));
            int j = 0;
            for (proven_size_t p = k; p <= ca; p++) {
                if (d->code[p].w != IRW_CALL) continue;
                const proven_size_t ci = IR_CALL_IDX(d->code[p].a);
                low_fpf(out, "    case {}: t->r = lw_s_", PROVEN_ARG(j++)); put_sym(out, &ir->defs[ci]); low_puts(out, "(");
                cbe_put_args(out, g_argmask[ci], true, cbe_depparam(ci) ? "t->dep" : NULL);
                low_puts(out, "); break;\n");
            }
            low_puts(out, "    default: break;\n    }\n    lw_depth_tls_set(dep0_); lw_sbytes = sb0_;\n}\n");
        }
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (!cbe_par_ok(ir, i)) continue;
        const low_ir_def_t *d = &ir->defs[i];
        unsigned m = g_argmask[i];
        proven_size_t ns = 0, sp = 0;
        for (proven_size_t q = 0; q < d->nparams; q++) if ((d->param_slice >> q) & 1u) { if (q == d->par_param) sp = ns; ns++; }
        bool sc = cbe_ret_scalar(i), dep = cbe_depparam(i);
        unsigned esz = d->param_esz[d->par_param] ? d->param_esz[d->par_param] : 1u;
        unsigned step = g_kc.no_elemsl ? esz : 1u;      // 슬라이스 칸의 길이가 바이트인 판에서는 원소의 배수로 가른다
        unsigned cl = low_ir_target()->cache_line ? (unsigned)low_ir_target()->cache_line : 64u;
        unsigned cl_units = (cl + esz - 1u) / esz;
        if (!cl_units) cl_units = 1u;
        low_puts(out, "struct lw_pt_"); put_sym(out, d);
        low_fpf(out, " {{ _Alignas(64) const long long *ai; const double *af; lw_sl as[{}]; long long r; }};\n", PROVEN_ARG((size_t)ns));
        low_puts(out, "static void lw_pw_"); put_sym(out, d); low_puts(out, "(void *p_) { struct lw_pt_"); put_sym(out, d);
        low_puts(out, " *t = p_; t->r = lw_s_"); put_sym(out, d); low_puts(out, "(");
        { int n = 0;
          if (m & LWA_AI) low_puts(out, n++ ? ", t->ai" : "t->ai");
          if (m & LWA_AS) low_puts(out, n++ ? ", t->as" : "t->as");
          if (m & LWA_AF) low_puts(out, n++ ? ", t->af" : "t->af");
          if (dep) low_puts(out, n++ ? ", 0" : "0"); }
        low_puts(out, sc ? "); }\n" : ").v; }\n");
        low_puts(out, "static long long lw_spar_"); put_sym(out, d); low_puts(out, "(const long long *ai, const lw_sl *as, const double *af) {\n");
        low_fpf(out, "    lw_sl s = as[{}]; size_t n = s.n / {}u; int K = lw_pp_k(n, {}u); struct lw_pt_", PROVEN_ARG((size_t)sp), PROVEN_ARG((unsigned)step), PROVEN_ARG((unsigned long long)d->par_min));
        put_sym(out, d); low_puts(out, " t[64];\n    size_t prev_ = 0;\n");
        low_fpf(out, "    for (int c = 0; c < K; c++) {{ t[c].ai = ai; t[c].af = af; memcpy(t[c].as, as, sizeof t[c].as);\n"
                     "        size_t lo = prev_, hi;\n"
                     "        if (c == K - 1) hi = n;\n"
                     "        else {{\n"
                     "            hi = (size_t)((unsigned long long)n * (unsigned)(c + 1) / (unsigned)K);\n"
                     "            if (K > 1 && {}u > 1u && n >= (size_t)K * {}u) {{\n"
                     "                hi = ((hi + {}u / 2u) / {}u) * {}u;\n"
                     "                size_t mn_ = lo + {}u, mx_ = ((n - (size_t)(K - 1 - c) * {}u) / {}u) * {}u;\n"
                     "                if (hi < mn_) hi = mn_; if (hi > mx_) hi = mx_;\n"
                     "            }}\n"
                     "        }}\n"
                     "        prev_ = hi;\n"
                     "        t[c].as[{}].p = s.p + lo * {}u; t[c].as[{}].n = (hi - lo) * {}u; }}\n",
                PROVEN_ARG(cl_units), PROVEN_ARG(cl_units),
                PROVEN_ARG(cl_units), PROVEN_ARG(cl_units), PROVEN_ARG(cl_units),
                PROVEN_ARG(cl_units), PROVEN_ARG(cl_units), PROVEN_ARG(cl_units), PROVEN_ARG(cl_units),
                PROVEN_ARG((size_t)sp), PROVEN_ARG((unsigned)esz), PROVEN_ARG((size_t)sp), PROVEN_ARG((unsigned)step));
        low_fpf(out, "    if (K == 1) t[0].as[{}] = s;\n", PROVEN_ARG((size_t)sp));
        low_puts(out, "    lw_pp_run(lw_pw_"); put_sym(out, d); low_puts(out, ", t, sizeof t[0], K);\n    long long x = t[0].r;\n    for (int c = 1; c < K; c++) { long long y = t[c].r; ");
        cbe_par_fold(out, d);
        low_puts(out, "    }\n    return x;\n}\n");
    }
    // ── RFC-0165 — parallel bulk 합성 워커 병렬 디스패처 (`_Alignas(64)` 캐시 줄 정렬) ──
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (!cbe_bulk_ok(ir, i)) continue;
        const low_ir_def_t *d = &ir->defs[i];
        const low_ir_bulk_t *bk = &ir->bulks[d->bulk_id];
        unsigned m = g_argmask[i];
        bool sc = cbe_ret_scalar(i), dep = cbe_depparam(i);
        proven_size_t ni = 0, ns = 0;
        proven_size_t ni_lo = 0, ni_hi = 0, ni_mode = 0, ni_off = 0, ns_dst = 0;
        for (proven_size_t q = 0; q < d->nparams; q++) {
            if ((d->param_slice >> q) & 1u) {
                if (bk->has_dst && q == bk->dst_param) ns_dst = ns;
                ns++;
            } else if ((d->param_flt >> q) & 1u) {
                /* float params are not indexed here */
            } else {
                if (q == bk->lo_param) ni_lo = ni;
                else if (q == bk->hi_param) ni_hi = ni;
                else if (q == bk->mode_param) ni_mode = ni;
                else if (q == bk->off_param) ni_off = ni;
                ni++;
            }
        }
        unsigned dstep = 1u, desz = 1u;
        if (bk->has_dst) {
            desz = d->param_selem[bk->dst_param]
                 ? (unsigned)ir->structs[d->param_selem[bk->dst_param] - 1].total
                 : (d->param_esz[bk->dst_param] ? (unsigned)d->param_esz[bk->dst_param] : 1u);
            if (!desz) desz = 1u;
            dstep = g_kc.no_elemsl ? desz : 1u;
        }
        unsigned cl_b = low_ir_target()->cache_line ? (unsigned)low_ir_target()->cache_line : 64u;
        unsigned cl_elems = (cl_b + desz - 1u) / desz;
        if (!cl_elems) cl_elems = 1u;
        low_puts(out, "struct lw_bt_"); put_sym(out, d);
        low_fpf(out, " {{ _Alignas(64) long long ai[{}]; lw_sl as[{}]; const double *af; long long r; }};\n",
                PROVEN_ARG((size_t)(ni ? ni : 1)), PROVEN_ARG((size_t)(ns ? ns : 1)));
        low_puts(out, "static void lw_bw_"); put_sym(out, d); low_puts(out, "(void *p_) { struct lw_bt_"); put_sym(out, d);
        low_puts(out, " *t = p_; t->r = lw_s_"); put_sym(out, d); low_puts(out, "(");
        { int n = 0;
          if (m & LWA_AI) low_puts(out, n++ ? ", t->ai" : "t->ai");
          if (m & LWA_AS) low_puts(out, n++ ? ", t->as" : "t->as");
          if (m & LWA_AF) low_puts(out, n++ ? ", t->af" : "t->af");
          if (dep) low_puts(out, n++ ? ", 0" : "0"); }
        low_puts(out, sc ? "); }\n" : ").v; }\n");

        low_puts(out, "static long long lw_sbulk_"); put_sym(out, d);
        low_puts(out, "(const long long *ai, const lw_sl *as, const double *af) {\n");
        low_fpf(out, "    size_t lo = (size_t)ai[{}], hi = (size_t)ai[{}]; size_t eff_n = (hi > lo) ? (hi - lo) : 0;\n",
                PROVEN_ARG((size_t)ni_lo), PROVEN_ARG((size_t)ni_hi));
        low_fpf(out, "    int K = lw_pp_k(eff_n, {}u); struct lw_bt_", PROVEN_ARG((unsigned long long)bk->min_chunk));
        put_sym(out, d); low_puts(out, " t[64];\n");
        if (bk->term_kind == 1 || bk->term_kind == 2) {
            low_puts(out, "    if (K == 1) {\n");
            if (ni) low_fpf(out, "        if (ai) memcpy(t[0].ai, ai, sizeof t[0].ai); else memset(t[0].ai, 0, sizeof t[0].ai);\n");
            if (ns) low_fpf(out, "        if (as) memcpy(t[0].as, as, sizeof t[0].as); else memset(t[0].as, 0, sizeof t[0].as);\n");
            low_fpf(out, "        t[0].af = af; t[0].ai[{}] = 0; t[0].ai[{}] = 0;\n",
                    PROVEN_ARG((size_t)ni_mode), PROVEN_ARG((size_t)ni_off));
            low_puts(out, "        lw_bw_"); put_sym(out, d); low_puts(out, "(&t[0]); return t[0].r;\n    }\n");
        }
        low_puts(out, "    size_t prev_off_ = 0;\n");
        low_puts(out, "    for (int c = 0; c < K; c++) {\n");
        if (ni) low_puts(out, "        if (ai) memcpy(t[c].ai, ai, sizeof t[c].ai); else memset(t[c].ai, 0, sizeof t[c].ai);\n");
        if (ns) low_puts(out, "        if (as) memcpy(t[c].as, as, sizeof t[c].as); else memset(t[c].as, 0, sizeof t[c].as);\n");
        low_fpf(out, "        t[c].af = af;\n"
                     "        size_t off_lo_ = prev_off_, off_hi_;\n"
                     "        if (c == K - 1) off_hi_ = eff_n;\n"
                     "        else {{\n"
                     "            off_hi_ = (size_t)((unsigned long long)eff_n * (unsigned)(c + 1) / (unsigned)K);\n"
                     "            if (K > 1 && {}u > 1u && eff_n >= (size_t)K * {}u) {{\n"
                     "                off_hi_ = ((off_hi_ + {}u / 2u) / {}u) * {}u;\n"
                     "                size_t mn_ = off_lo_ + {}u, mx_ = ((eff_n - (size_t)(K - 1 - c) * {}u) / {}u) * {}u;\n"
                     "                if (off_hi_ < mn_) off_hi_ = mn_; if (off_hi_ > mx_) off_hi_ = mx_;\n"
                     "            }}\n"
                     "        }}\n"
                     "        prev_off_ = off_hi_;\n"
                     "        size_t clo = lo + off_lo_, chi = lo + off_hi_;\n",
                PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems),
                PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems),
                PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems), PROVEN_ARG(cl_elems));
        low_fpf(out, "        t[c].ai[{}] = (long long)clo; t[c].ai[{}] = (long long)chi;\n",
                PROVEN_ARG((size_t)ni_lo), PROVEN_ARG((size_t)ni_hi));
        if (bk->term_kind == 1) {
            low_fpf(out, "        t[c].ai[{}] = 1; t[c].ai[{}] = (long long)(clo - lo);\n    }}\n",
                    PROVEN_ARG((size_t)ni_mode), PROVEN_ARG((size_t)ni_off));
            low_fpf(out, "    size_t dcap = as[{}].n / {}u; if (eff_n > dcap) lw_panic(\"collect into: sink slice is full\");\n",
                    PROVEN_ARG((size_t)ns_dst), PROVEN_ARG((unsigned)dstep));
            low_puts(out, "    lw_pp_run(lw_bw_"); put_sym(out, d); low_puts(out, ", t, sizeof t[0], K);\n    return (long long)eff_n;\n");
        } else if (bk->term_kind == 2) {
            low_fpf(out, "        t[c].ai[{}] = 1; t[c].ai[{}] = 0;\n    }}\n",
                    PROVEN_ARG((size_t)ni_mode), PROVEN_ARG((size_t)ni_off));
            low_puts(out, "    lw_pp_run(lw_bw_"); put_sym(out, d); low_puts(out, ", t, sizeof t[0], K);\n"
                          "    size_t off = 0;\n"
                          "    for (int c = 0; c < K; c++) { t[c].ai[");
            low_fpf(out, "{}", PROVEN_ARG((size_t)ni_off));
            low_puts(out, "] = (long long)off; off += (size_t)t[c].r; t[c].ai[");
            low_fpf(out, "{}", PROVEN_ARG((size_t)ni_mode));
            low_puts(out, "] = 2; }\n");
            low_fpf(out, "    size_t dcap = as[{}].n / {}u; if (off > dcap) lw_panic(\"collect into: sink slice is full\");\n",
                    PROVEN_ARG((size_t)ns_dst), PROVEN_ARG((unsigned)dstep));
            low_puts(out, "    lw_pp_run(lw_bw_"); put_sym(out, d); low_puts(out, ", t, sizeof t[0], K);\n    return (long long)off;\n");
        } else {
            low_puts(out, "    }\n");
            low_puts(out, "    lw_pp_run(lw_bw_"); put_sym(out, d); low_puts(out, ", t, sizeof t[0], K);\n");
            if (bk->term_kind == 4) {
                low_puts(out, "    for (int c = 0; c < K; c++) if (t[c].r) return 1;\n    return 0;\n");
            } else if (bk->term_kind == 5) {
                low_puts(out, "    for (int c = 0; c < K; c++) if (!t[c].r) return 0;\n    return 1;\n");
            } else if (bk->term_kind == 3) {
                unsigned obits = bk->out_esz ? (unsigned)bk->out_esz * 8u : 64u;
                low_puts(out, "    long long x = t[0].r;\n    for (int c = 1; c < K; c++) { long long y = t[c].r; ");
                cbe_par_fold_op(out, bk->red_op, obits, bk->out_sign, false);
                low_puts(out, "    }\n    return x;\n");
            } else {
                low_puts(out, "    long long x = 0;\n    for (int c = 0; c < K; c++) x += t[c].r;\n    return x;\n");
            }
        }
        low_puts(out, "}\n");
    }
}
/* RFC-0169 (`169-Q1 ⓐ`): lift + optimize Stack IR through RVSDG before C emission unless `--no-rvsdg`. */
static int cbe_emit_whole(const low_ir_t *ir, low_out_t *out) {
    if (!ir || !out) return -1;
    low_optabs_fit(ir->ndefs);
    for (proven_size_t i = 0; i < g_optab_n; i++) g_rv_why[i] = NULL;
    if (g_no_rvsdg || ir->ndefs == 0) return cbe_emit_impl(ir, out);

    low_rv_unit_t *rv = low_rv_build(low_heap(), ir);
    if (!rv) return cbe_emit_impl(ir, out);
    low_rv_optimize(low_heap(), rv);
    for (proven_size_t i = 0; i < rv->ndefs && i < g_optab_n; i++)
        g_rv_why[i] = rv->defs[i].ok ? NULL : rv->defs[i].fallback_why;

    bool any_opt = false;
    for (proven_size_t i = 0; i < rv->ndefs; i++) {
        if (rv->defs[i].opt_applied) { any_opt = true; break; }
    }
    if (!any_opt) {
        low_rv_free(low_heap(), rv);
        return cbe_emit_impl(ir, out);
    }

    low_ir_t opt_ir = *ir;
    low_ir_def_t *opt_defs = (low_ir_def_t *)low_alloc(ir->ndefs * sizeof(low_ir_def_t));
    if (!opt_defs) {
        low_rv_free(low_heap(), rv);
        return cbe_emit_impl(ir, out);
    }
    memcpy(opt_defs, ir->defs, ir->ndefs * sizeof(low_ir_def_t));
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (ir->defs[i].canon_of) {
            proven_ptrdiff_t idx = (const low_ir_def_t *)ir->defs[i].canon_of - ir->defs;
            if (idx >= 0 && (proven_size_t)idx < ir->ndefs)
                opt_defs[i].canon_of = &opt_defs[idx];
        }
        if (rv->defs[i].opt_applied) {
            opt_defs[i].code = rv->defs[i].opt_code;
            opt_defs[i].ncode = rv->defs[i].opt_ncode;
            opt_defs[i].nlocals = rv->defs[i].opt_nlocals;
        }
    }
    opt_ir.defs = opt_defs;
    g_planned_for = NULL;
    g_ir_for_inline = NULL;
    int r = cbe_emit_impl(&opt_ir, out);
    g_planned_for = NULL;
    g_ir_for_inline = NULL;
    low_free(opt_defs);
    low_rv_free(low_heap(), rv);
    return r;
}

// ★ RFC-0194 §4 B — 먼저 메모리에 통째로 내고, 프로그램이 닿지 않는 앞머리를 걷어 낸 글을 쓴다(low_cbe_prune.c).
proven_size_t g_prog_at;
bool g_cbe_parts;
int low_cbe_emit(const low_ir_t *ir, low_out_t *out) {
    low_out_t *mem = out ? low_out_mem() : NULL;
    if (!mem) return cbe_emit_whole(ir, out);
    g_prog_at = 0;
    const int r = cbe_emit_whole(ir, mem);
    proven_u8str_view_t v = low_out_mem_view(mem);
    if (r >= 0 && g_prog_at && cbe_places_traps()) {   // 멈춘 자리를 드문 길로(low_cbe_where.c) — 앞머리의 길이는 그대로다
        low_out_t *m2 = low_out_mem();
        if (m2) { cbe_where_write((const char *)v.ptr, v.size, g_prog_at, m2); (void)low_out_close(mem); mem = m2; v = low_out_mem_view(mem); }
    }
    low_out_t *m3 = r >= 0 && g_cbe_parts ? low_out_mem() : NULL;
    if (m3) {   // 모듈마다 따로 지을 조각으로 (`--emit-c-parts` · RFC-0194 §4 D). 못 가르면 통째로 한 조각이다
        const proven_size_t at = cbe_prune_write((const char *)v.ptr, v.size, g_prog_at, m3);
        const proven_u8str_view_t w = low_out_mem_view(m3);
        if (!at || !cbe_split_write(ir, (const char *)w.ptr, w.size, at, out)) { low_puts(out, LOW_CBE_PART " whole*/\n"); low_write(out, w.ptr, w.size); }
        (void)low_out_close(m3);
    } else if (r >= 0) (void)cbe_prune_write((const char *)v.ptr, v.size, g_prog_at, out);
    else low_write(out, v.ptr, v.size);
    (void)low_out_close(mem);
    return r;
}

// ★ W-20261209-1712 — op 마다의 표를 함께 n 칸 이상으로(low_kind.h 의 g_optab_n). 방출의 입구마다 부른다 —
//   전엔 [IR_MAXOPS] 고정 칸이라 한도를 올리면 작은 프로그램도 그만큼(65536 이면 수십 MB)을 비우고 잡았다.
void low_optabs_fit(proven_size_t n) {
    if (n <= g_optab_n && g_argmask) return;
    proven_size_t nc = g_optab_n ? g_optab_n : 64;
    while (nc < n) nc *= 2;
    #define CGROW(t) do { proven_size_t c_ = g_optab_n; (t) = low_fit((t), &c_, nc, sizeof *(t)); } while (0)
    CGROW(g_argmask); CGROW(g_needdepth); CGROW(g_flat); CGROW(g_why); CGROW(g_rv_why);   // ★ W-20261210-2240 — g_aderef · g_aunp 는 cbe_mark_aref 가 잡는다
   
    CGROW(g_abox); CGROW(g_mdel); CGROW(g_upanic); CGROW(g_scbase_); CGROW(g_wide); CGROW(cbe_pure_tab); CGROW(cbe_sc_tab);
    CGROW(g_plan); CGROW(g_plan_why); CGROW(g_vecfn);
    #undef CGROW
    low_kind_optabs_grow(nc);
    g_optab_n = nc;
}
