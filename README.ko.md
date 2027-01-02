**한국어** | [English](README.md) — **Lowent v1.66.0** — [Pages](https://rubidus-api.github.io/lowent_lang/) — [릴리스 노트](https://github.com/rubidus-api/lowent_lang/releases/tag/v1.66.0) · [PDF 매뉴얼(ko)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf) · [PDF 매뉴얼(en)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf) · [PDF 명세(ko)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf)

# Lowent (로우엔트)

<img src="docs/assets/icon.svg" alt="Lowent (로우엔트) icon" width="128" height="128" align="right"> Lowent 는 **엔트로피가 낮은** 시스템 프로그래밍 언어입니다. 함수의 머리(서명)만 읽어도 그 함수가 무엇을 받고, 무엇을 돌려주고, 바깥 세상에 무엇을 할 수 있는지 알 수 있게 하는 것이 목표입니다. 짐작할 자리가 적은 코드는 사람도 AI 도 틀리지 않고 읽고 고칠 수 있습니다.

> [!WARNING]
> **Lowent 는 아직 개발 중이며, 언어 설계도 계속 바뀌고 있습니다.**
> 문법, 표준 라이브러리, 진단 코드, 명령줄 옵션이 예고 없이 바뀔 수 있습니다. 아직 호환성을 약속하지 않으며, 실제 서비스에 쓸 단계가 아닙니다.

**매뉴얼:** [웹에서 읽기](https://rubidus-api.github.io/lowent_lang/ko/manual/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf) · [English web](https://rubidus-api.github.io/lowent_lang/en/manual/) · [English PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf)  
**명세:** [웹](https://rubidus-api.github.io/lowent_lang/ko/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf) — **영어판**(옮긴 것이며 한국어판이 정본입니다): [웹](https://rubidus-api.github.io/lowent_lang/en/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-en.pdf)  
**소스 코드:** [zip](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent_lang-v1.66.0-src.zip) — 그 태그의 이 저장소와 같은 파일입니다

```lowent
module stats .

rem 순수 함수입니다: 입출력도, 할당도, 숨은 상태도 없습니다. 계약은 검사됩니다.
fn mean input xs slice u8 . output usize .
  requires gt len xs. . 0 . .
do
  var total usize 0 .
  for x xs. do
    set total. add total. cast usize x. . . .
  end .
  return div total. len xs. . . .
end .
```

```text
$ lowentc --run mean stats.low '[3,4,8]'
mean([3,4,8]) = 5
$ lowentc --run mean stats.low '[]'
  0:0 E-VM-CONTRACT: `requires` violated at entry — the caller broke the contract
```

C 의 기계 모델(값의 배치, 포인터 크기, 비용이 보이는 코드)은 그대로 두었습니다. 대신 C 가 오래 안고 온 함정을 걷어 내고, 그 자리에 컴파일러가 직접 **검사하는** 약속 넷을 두었습니다. 계약, 효과, 권한, 소유입니다.

---

## 배경

시스템 프로그래밍 언어는 오랫동안 같은 문제를 안고 왔습니다.

1. **코드가 말하지 않은 일을 합니다.** C 에서 정수는 몰래 넓어지거나 좁아지고, 넘치면 미정의 동작이 됩니다. 한 줄의 덧셈이 무슨 일을 할지 알려면 타입 승급 규칙을 외워야 합니다.
2. **서명이 거짓말을 합니다.** `int parse(const char *s)` 는 파일을 열 수도, 네트워크에 닿을 수도, 전역 힙에서 메모리를 가져올 수도 있습니다. 서명만 보고는 알 수 없고, 결국 본문을 끝까지 읽어야 합니다.
3. **메모리 수명은 둘 중 하나를 고르라고 합니다.** 가비지 컬렉터(GC)에 맡기면 멈춤과 런타임을 감수해야 하고, 손으로 관리하면 해제 누락, 두 번 해제, 해제 뒤 사용이 따라옵니다.
4. **문서, 시험, 코드가 따로 놉니다.** 주석에 적은 «이 값은 0 보다 커야 한다» 는 아무도 검사하지 않고, 코드가 바뀌면 조용히 거짓이 됩니다.
5. **문법이 짐작을 요구합니다.** 연산자 우선순위, 문맥에 따라 뜻이 바뀌는 기호, 같은 일을 하는 여러 철자. 사람은 익숙해지면 넘어가지만, 코드를 쓰는 AI 는 이런 자리에서 가장 자주 틀립니다.

## 빠른 사용

```sh
cd impl
make                                         # → build/lowentc
build/lowentc --check hello.low              # 검사만 합니다
build/lowentc --run main hello.low           # VM 으로 실행합니다
build/lowentc --fix --dry-run hello.low      # 확실한 자동 수리를 미리 봅니다
```

## 기능

### 1. 정수는 적은 대로만 움직입니다

저절로 일어나는 변환은 값을 잃을 수 없는 넓히기(`u8` 을 `i16` 으로)뿐입니다. 좁히기나 부호가 바뀌는 변환처럼 값을 잃을 수 있는 일은 `narrow` 같은 낱말로 직접 적어야 하고, 적지 않으면 컴파일러가 거절합니다. 넘침도 미정의 동작이 아닙니다. 멈출지(기본), 한 바퀴 돌지(`wrap_*`), 끝에서 멈출지(`sat_*`) 직접 고릅니다.

```lowent
module overflow .

fn bump input a u8 . output u8 .
do
  return add a. 1 . .
end .

fn bump_wrap input a u8 . output u8 .
do
  return wrap_add a. 1 . .
end .

fn bump_sat input a u8 . output u8 .
do
  return sat_add a. 1 . .
end .
```

```text
$ lowentc --run bump overflow.low 255
  0:0 E-VM-OVERFLOW: integer overflow at the declared width (use wrap_*/sat_*, or prove the range)
$ lowentc --run bump_wrap overflow.low 255
bump_wrap(255) = 0
$ lowentc --run bump_sat overflow.low 255
bump_sat(255) = 255
```

값의 범위가 증명되는 자리에서는 컴파일러가 넘침 검사를 지웁니다. 증명된 안전에는 실행 비용이 들지 않습니다.

### 2. 서명이 곧 약속입니다

함수는 둘로 나뉩니다. `fn` 은 순수합니다. 같은 입력이면 늘 같은 출력을 내고, 바깥에 흔적을 남기지 않습니다. `proc` 은 바깥에 영향을 줄 수 있지만, 무엇을 하는지 **효과**(effect, 입출력·할당·상태 변경처럼 함수가 바깥에 남기는 자국)로 적어야 합니다. 그리고 그 일을 할 **권한**(capability, 파일이나 출력에 닿을 자격)을 인자로 건네받아야 합니다. 어디서나 몰래 쓸 수 있는 전역 출력이나 전역 힙은 없습니다.

```lowent
module hello .

use io .

proc main input out cap io . output u8 . effects io .
do
  let n bool is_ok io.write_all out. 1 "hello, entropy!\n" . . .
  return 0 .
end .
```

순수하다고 적은 `fn` 이 몰래 출력을 하려 들면 컴파일되지 않습니다.

```lowent-거부: 순수 fn 이 입출력을 한다 · E-EFFECT-CALC
module leak .

use io .

fn shout input out cap io . output bool .
do
  return is_ok io.write_all out. 1 "hi\n" . . .
end .
```

```text
$ lowentc --check leak.low
  leak.low:6:1 E-EFFECT-CALC: this fn is declared pure but performs `io` — make it a `proc` with `effects …`, or remove the effect
```

그래서 머리만 보고도 «이 함수는 네트워크에 닿지 않는다», «이 함수는 메모리를 할당하지 않는다» 를 알 수 있습니다. 코드 리뷰도, 보안 점검도, AI 가 코드를 고치는 일도 본문 전체가 아니라 머리에서 시작할 수 있습니다.

### 3. GC 없이, 손 관리 없이 메모리를 지킵니다

값의 수명은 **영역**(region, 블록이 끝날 때 한꺼번에 걷히는 메모리)과 **소유**로 정해집니다. 빌려 쓸 때는 «쓰는 쪽은 하나, 읽는 쪽은 여럿» 이라는 규칙을 컴파일러가 검사합니다. 바깥으로 새는 참조, 겹친 쓰기, 옮긴 값을 다시 쓰는 일은 컴파일할 때 거절됩니다.

한 걸음 더 나아가, 없애는 일이 **실패할 수 있는** 값은 조용히 없애지 않습니다. 파일은 닫다가도 실패할 수 있으므로(디스크가 가득 차면 마지막 버퍼를 못 씁니다), 열어 놓고 닫지 않은 프로그램은 컴파일되지 않습니다.

```lowent-거부: 파일을 열고 닫지 않는다 · E-OWN-INCOMPLETE
module forgot .

use files .

proc leak input fs cap file_system . output u8 . effects io .
do
  let o result files.handle files.file_error files.open fs. "notes.txt" 0 . .
  guard is_ok o. . else return 1 . .
  var h owned files.handle ok_value o. . .
  return 0 .
end .
```

운영체제가 없는 작은 보드를 위해서는 자라지 않는 고정 메모리 창만 쓰는 길이 따로 있습니다. 그런 보드를 대상으로 지으면 힙이 필요한 코드는 거절됩니다.

### 4. 계약은 문서이자 검사이자 최적화의 근거입니다

`requires`(부르는 쪽이 지킬 조건), `ensures`(돌려줄 때 보장하는 것), `errors`(어떤 조건에서 어떤 실패를 내는지)를 서명에 적습니다. 값이 컴파일 시점에 정해져 있으면 그때 검사하고, 아니면 실행할 때 경계에서 검사합니다. 증명된 계약은 본문의 검사를 지웁니다. 아무것도 검사하지 않는 죽은 계약은 오히려 거절됩니다. 적어 둔 약속이 거짓이 될 틈을 주지 않으려는 것입니다.

### 5. 한 뜻에는 한 표기만 둡니다

폼은 이름으로 열리고 점(`.`)으로 닫힙니다. `total + x` 가 아니라 `add total. x. .` 입니다. 변수는 이름에 점을 붙여 `total.` 로 적고, 점 하나가 가장 안쪽에 열린 폼을 닫습니다. 그래서 괄호도 연산자 우선순위도 필요 없습니다. 긴 수식은 `expr` 안에서만 중위로 쓸 수 있고, 뜻은 전위 표기와 똑같습니다. 키워드는 **50 개**로 닫혀 있고, 같은 일을 하는 두 번째 철자는 두지 않습니다.

이 규칙 덕분에 문법 전체를 정규식만으로 칠할 수 있고(에디터 하이라이터가 근사치가 아니라 정확합니다), 특수문자가 거의 없어 스마트폰 자판으로도 편하게 칠 수 있습니다. 진단에는 바뀌지 않는 코드가 붙고, `--diag-json` 을 주면 도구와 AI 에이전트가 읽기 좋은 JSON 한 줄로 나옵니다.

## 다른 점: 지운 검사를 검산할 수 있습니다

안전한 언어는 검사를 넣고, 빠른 컴파일러는 그 검사를 지웁니다. 지운 것이 옳은지는 보통 컴파일러를 믿는 수밖에 없습니다. Lowent 의 컴파일러는 검사를 지울 때 **어느 규칙으로, 어떤 수를 써서** 지웠는지를 증명서로 냅니다.

```lowent
module bounds .

fn kept input xs slice u8 . input i usize . output u8 .
  requires lt i. len xs. . . .
do
  return idx xs. i. . .
end .
```

```text
$ lowentc --emit-proof bounds.low
lowproof 1
# proven 1 certified 1
kept 7 index R-IDX-LENLT 0 281474976710655
```

`idx` 의 경계 검사가 `requires` 덕분에 사라졌고, 그 근거(`i < len xs`)가 한 줄로 남았습니다. 따로 짠 검증기가 컴파일러의 분석 코드를 거치지 않고 이 줄의 산술을 다시 합니다. 규칙 가운데 여럿은 옳다는 것이 Coq 로 증명되어 있고, 그 증명된 함수로 직접 판정하기도 합니다.

| 저장소의 시험 프로그램 448 개에서 | 수 |
|---|---|
| 지운 검사 | 12,749 |
| 증명서 | 12,749 |
| 산술을 처음부터 다시 해 확인한 것 | 10,670 |
| 산술은 확인하고, 전제가 되는 사실은 믿은 것 | 2,079 |
| Coq 에서 증명된 함수가 직접 판정한 것 | 6,359 |

증명서의 수를 거짓으로 고치면 검증기가 거절합니다. 잡지 못하는 것도 있습니다. 전제가 된 사실 자체가 틀린 경우와 컴파일러가 지운 검사의 수를 잘못 센 경우는 이 검증기가 보지 못하고, 생성된 C 와 C 컴파일러는 대상이 아닙니다. 증명서를 검산한다는 생각은 1990년대의 증명 운반 코드(proof-carrying code)에서 왔습니다. Lowent 는 그것을 날마다 쓰는 컴파일러의 선택지와 회귀 시험으로 들였습니다.

### 머리만 읽고 믿을 수 있습니다

증명의 재료는 함수의 머리에 있습니다. **무엇에 닿는지, 어떤 값을 받는지, 어디서 메모리를 얻는지, 간접 호출을 하는지가 모두 머리에 있고, 컴파일러가 검사합니다.** 하나하나는 다른 언어에도 있습니다. Lowent 가 하려는 것은 이것들을 한 서명에 모아 함께 검사하는 일입니다.

```lowent
module report .

use io .

trait shape do
  area input s self . output u64 .
end .

struct rect do
  satisfies shape .
  w u32 .
  h u32 .
end .

fn rect.area input s rect . output u64 .
do
  return wrap_mul widen u64 field s. w . . widen u64 field s. h . . . .
end .

proc show
  input out cap io .
  input mem cap allocator .
  input s object shape .
  input copies range 1 100 .
  output u64 .
  effects io alloc dyn .
do
  let b option mut slice u8 alloc_bytes mem. capacity 16 . .
  guard is_some b. . else return 0 . .
  let n bool is_ok io.write_all out. 1 "area\n" . . .
  return wrap_mul dyn s. area. . cast u64 copies. . . .
end .
```

본문을 보지 않아도 알 수 있습니다. 이 op 은 `out` 으로 출력하고, `mem` 에서 메모리를 얻으며, 어느 `area` 를 부를지는 실행 중에 고르고, `copies` 는 1 에서 100 사이입니다. 머리가 본문보다 적게 말하면 컴파일되지 않습니다.

| 머리에서 이렇게 하면 | 컴파일러의 답 |
|---|---|
| `proc` 에 `effects` 를 아예 적지 않는다 | `E-EFFECT-MISSING` |
| `effects` 에서 `io` 를 뺀다 | `E-EFFECT` |
| `effects` 에서 `alloc` 을 뺀다 | `E-EFFECT` |
| `effects` 에서 `dyn` 을 뺀다 | `E-DYN-EFFECT` |
| `input out cap io` 를 뺀다 | `E-EFFECT-NO-CAP` |
| `input mem cap allocator` 를 뺀다 | `E-ALLOC-NOCAP` |
| 부르는 쪽이 `copies` 에 101 을 건넨다 | `E-TYPE-RANGE` |

머리가 말하지 않는 것도 있습니다. 얼마나 걸리는지, 넘침이나 계약 위반으로 멈추는지는 머리에 없습니다. 그리고 `unsafe` 와 C 함수의 안쪽은 컴파일러가 들여다보지 못하므로, 적은 사람의 말을 믿습니다.

### 할당자를 바꾸어도 코드는 그대로입니다

할당자를 받도록 적은 코드는 힙 위에서도, 자라지 않는 고정 창 위에서도 한 글자도 고치지 않고 돕니다. 어느 쪽인지는 부르는 쪽의 효과와 권한에 드러납니다.

```lowent
module heapswap .

use allocs .

proc two_from
  input comptime a type .
  use al a .
  output u64 .
  effects state via a .
  requires allocs.byte_allocator a. . .
do
  let p option mut slice u8 send al. reserve 3 . .
  guard is_some p. . else return 91 . .
  return cast u64 send al. used . . .
end .

proc on_heap input k cap heap . output u64 . effects heap state .
do
  var h allocs.heap_bytes spawn actor allocs.heap_bytes . .
  let n use h. u64 two_from. .
  return n. .
end .

proc on_window input k cap allocator . output u64 . effects alloc state .
do
  var h allocs.fixed_bytes spawn actor allocs.fixed_bytes . .
  let n use h. u64 two_from. .
  return n. .
end .
```

### `pipe` 의 한 번 훑기는 최적화가 아니라 뜻입니다

단계를 한 줄씩 적어도 자료를 한 번만 훑고 중간 배열을 만들지 않습니다. 명세가 `pipe` 를 그렇게 정했기 때문에, 코드를 조금 고쳤다고 느린 길로 떨어지지 않습니다.

```lowent
module flow .

fn big input a u32 . output bool .
do
  return gt a. 10 . .
end .

fn sq input a u32 . output u64 .
do
  return wrap_mul widen u64 a. . widen u64 a. . . .
end .

fn plus input s u64 . input a u64 . output u64 .
do
  return wrap_add s. a. . .
end .

fn by_pipe input xs slice u32 . output u64 .
do
  return pipe xs. do
    filter big .
    map sq .
    fold 0 plus .
  end . .
end .
```

### 점 하나로 닫는 문법

코드는 영문자, 숫자, 밑줄, 점으로 이루어지고, 중괄호도 세미콜론도 쉼표도 없습니다. 휴대전화 자판에서 기호판을 오갈 일을 줄이고, 사람과 AI 가 짐작할 자리를 줄이려는 설계입니다. 표준 라이브러리와 매뉴얼 예제에서 문자열과 주석 줄을 빼고 세면 점이 글자의 13.3%, 밑줄이 1.4% 이고, 그 밖의 기호는 모두 합쳐 0.2% 가 안 됩니다. 낯설다는 값은 치릅니다.

## 지킨 것: C 에서 잃지 않으려 한 것

여기 있는 것은 새롭지 않습니다. 시스템 언어라면 있어야 할 것을, 안전을 더하면서도 잃지 않았다는 목록입니다.

- **구조체의 배치.** 칸은 적은 차례대로 놓이고 컴파일러가 바꾸지 않습니다. `layout packed`, `align`, 칸마다의 바이트 순서(`big`, `little`)를 적을 수 있습니다.
- **슬라이스와 뷰.** 부분을 넘길 때 할당도 복사도 없습니다. 뷰는 바이트 위에 구조체의 배치를 얹어 그 자리에서 읽습니다. 길이나 정렬이 어긋나면 멈추고, 사본은 `cast` 로 적어야 생깁니다.
- **정수의 폭과 부호.** 저절로 일어나는 변환은 값을 잃지 않는 넓히기뿐이고, `range` 로 받을 범위를 적습니다.
- **트레이트와 `dyn`.** 기본은 컴파일할 때 타입마다 전용 코드를 만드는 것이고, 실행 중에 골라야 할 때만 `dyn` 을 씁니다.
- **리터럴.** `0x2A`, `0b1010`, `1_000_000`, `0x1p3` 을 씁니다. `0755` 는 팔진수가 아니라 755 이고, 문자열은 접두사(`u`, `U`, `r`)가 원소를 정합니다.
- **여러 줄 글과 주석.** 셸의 heredoc 에서 영향을 받은 `text` 와 `note` 입니다. 정한 태그로 닫고, 본문은 적힌 그대로입니다.

```lowent
module packet .

struct header do
  layout packed .
  kind u8 .
  size u16 big .
end .

fn size_of_packet input b slice u8 . output u64 .
do
  let h view header view header b. . .
  return widen u64 field h. size . . .
end .

fn body_sum input b slice u8 . output u64 .
do
  var t u64 0 .
  for x subslice b. 3 len b. . . do
    set t. add t. widen u64 x. . . .
  end .
  return t. .
end .
```

## 설계의 바탕

- **날렵함.** 작고 직교하는 코어 위에 넉넉한 표준 라이브러리를 둡니다. 새 기능은 «기존 원칙에서 저절로 나오는가, 새 축을 더하는가» 를 묻고, 새 축이면 넣지 않습니다.
- **비용이 보입니다.** 숨은 할당, 숨은 제어 흐름, 숨은 동시성이 없습니다. 느린 길에 남은 함수는 `--why-slow` 가 이유와 함께 알려 줍니다.
- **머리만 읽고 압니다.** 한 함수를 서명과 계약만으로 이해하고, 만들고, 검증할 수 있어야 합니다.
- **두 백엔드가 서로를 검사합니다.** 컴파일러는 같은 중간 표현을 VM 으로도 돌리고 C 로도 내보냅니다. 둘의 답이 다르면 사용자 잘못이 아니라 컴파일러 결함입니다. 컴파일러를 고칠 때마다 이 대조를 수만 건씩 돌립니다.
- **하드웨어의 현실에 맞춥니다.** 힙이 없는 32 비트 보드까지 대상으로 삼고, 크기 타입은 주소 폭 16 비트에서도 검사합니다(번역까지만). 이식 가능한 SIMD, 인라인 어셈블리, MMIO 레지스터, 인터럽트 처리기, 양방향 C FFI 를 언어가 직접 다룹니다.
- **안 된 것은 안 됐다고 말합니다.** 이름만 받아 두고 아직 뜻이 없는 기능은 조용히 무시하지 않고 `W-NOT-YET` 으로 경고합니다.
- **90 / 9 / 1.** 저수준의 일을 세 갈래로 다룹니다. 90% 는 안전한 기본 기능으로, 9% 는 배치가 고정되고 추가 비용이 없는 등 여섯 조건을 모두 지키는 특례로, 1% 는 포기하거나(컴파일 오류) `unsafe` 로 경계를 드러내거나 한계로 적습니다. 잰 비율이 아니라 방침입니다.

## 없는 것 대신 이렇게 합니다

| 익숙한 도구 | Lowent 에서는 | 이유 |
|---|---|---|
| 클래스 상속 | 값을 지닌 `enum` 과 `match`, 여러 타입이 지키는 약속인 **트레이트**, 타입에 붙인 함수 | 부모를 거슬러 올라가며 뜻을 찾을 필요가 없습니다. `match` 는 빠진 갈래를 컴파일러가 잡아 줍니다 |
| 가상 함수 | 컴파일 시점 제네릭(쓰인 타입마다 전용 코드), 실행 중에 골라야 하면 `dyn` | 제네릭에는 간접 호출이 없고, `dyn` 부름은 효과로 서명에 보입니다 |
| 람다 | 이름 붙인 함수를 `pipe` 에 건넵니다 | 이름이 곧 설명이 되고, 무엇을 붙잡는지 숨지 않습니다 |
| 예외 | `result`·`option` 으로 실패를 값으로 돌려주고, `errors` 절로 어떤 실패가 나는지 서명에 적습니다 | 실패가 제어 흐름 뒤로 숨지 않고, 처리하지 않은 실패는 보입니다 |
| 가비지 컬렉터 | 영역, 소유, 빌리기, 할당기 | 멈춤도 런타임도 없이, 언제 걷히는지가 코드에 보입니다 |
| 전역 힙·전역 입출력 | 권한을 인자로 건네받습니다 | 무엇에 닿는지가 서명에 보입니다 |
| 스레드와 락 | 태스크, 채널, 액터, 병렬 되풀이 | 규율이 메모리 모델의 어려움을 대신 떠맡습니다 |

상속 대신 쓰는 두 가지를 짧게 보여 드리면 이렇습니다. 먼저 값을 지닌 `enum` 입니다.

```lowent
module shapes .

enum shape do
  circle r u32 .
  rect w u32 h u32 .
  dot .
end .

fn area input s shape . output u32 .
do
  match s. do
    case circle r do return mul 3 mul r. r. . . . end .
    case rect w h do return mul w. h. . . end .
    case dot do return 0 . end .
  end .
end .
```

여러 타입이 같은 약속을 지키게 하려면 트레이트를 씁니다. 어느 함수가 불릴지는 컴파일할 때 정해집니다.

```lowent
module why .

trait shape do
  area input s self . output u64 .
end .

struct rect do
  satisfies shape .
  w u64 .
  h u64 .
end .

fn rect.area input s rect . output u64 .
do
  return mul field s. w . field s. h . . .
end .

fn double_area input comptime t type . input s t . output u64 .
  requires shape t. . .
do
  return mul 2 method s. area. . . .
end .
```

람다 대신 이름 붙인 함수를 `pipe` 에 건넵니다. 중간 배열 없이 한 번에 흐릅니다.

```lowent
module lambda_fixed .

fn over2 input a u8 . output bool .
do
  return gt a. 2 . .
end .

fn count_big input xs slice u8 . output u64 .
do
  return pipe xs. do
    filter over2 .
    count .
  end . .
end .
```

## 하지 않는 것

### 포인터

보통의 코드에는 포인터가 없습니다. 주소를 얻거나 셈하는 연산도, 널도 없습니다. 이것은 공짜로 얻는 장점이 아니라 **고른 제약**입니다. 서로를 가리키는 자료구조를 마음대로 짜지 못하고, 손잡이(번호)나 소유로 다시 설계해야 합니다. 대신 빠져나갈 구멍이 좁습니다. C 에 구조체의 바이트를 넘기는 `unsafe_ptr`, 장치 레지스터를 다루는 `mmio` 처럼 이름이 눈에 띄는 자리뿐입니다.

### 감수하셔야 할 것

Lowent 는 몇 가지를 일부러 포기했습니다. 고르시기 전에 아시는 편이 좋습니다.

- **낯선 겉모습.** 전위 표기와 점으로 닫는 폼은 처음엔 어색합니다. `a + b * c` 대신 `add a. mul b. c. . .` 라고 쓰는 데 익숙해지는 시간이 필요합니다.
- **말이 깁니다.** 효과, 권한, 폭 변환을 모두 적으므로 같은 일을 하는 C 코드보다 길어집니다. 그 대가로 읽는 쪽이 짐작할 일이 줄어듭니다.
- **상속, 람다, 예외가 없습니다.** 익숙한 도구가 빠져 있습니다. 대신 쓰는 방법은 바로 앞 마디에 정리했습니다.
- **동적 디스패치는 골라 쓰고, 드러납니다.** `object <트레이트>` 타입의 값을 `dyn` 으로 부릅니다(1.42.0 부터). 그렇게 부르는 op 은 `dyn` 효과를 선언해야 하므로 간접 부름이 서명에 보입니다. 한 번 부르는 데 트레이트 경계로 부를 때의 두 배쯤 듭니다(2.6 ns 대 1.2 ns, 잰 값). 여러 타입을 다루는 기본 수단은 여전히 컴파일 시점 제네릭이라, 쓰인 조합마다 코드가 만들어져 바이너리가 커질 수 있습니다.
- **C 보다 느린 자리가 있습니다.** `pipe` 로 거르고 제곱해 더하는 작은 시험(원소 65,536 개, x86-64, `cc -O2`)에서 원소당 1.1 ns 로, 손으로 쓴 C 는 0.7~0.8 ns 였습니다. 같은 일을 하는 Lowent 반복문과는 같았습니다. 확인한 순수함과 겹치지 않음을 뒤의 C 컴파일러에 알려 더 빠르게 하는 길은 아직 거의 쓰지 않습니다.
- **`pipe` 는 순차로 돕니다.** 한 명령으로 여러 값을 다루는 SIMD 는 `vec` 로 따로 적습니다.
- **`parallel` 이 받는 글은 좁고, 빨라진다는 약속은 없습니다.** 나눈 답이 순차의 답과 같다는 것이 글에서 바로 보이는 꼴만 받고 나머지는 거절합니다. 부르는 쪽이 `parallel total data. .` 처럼 적어야 나뉘며, 작은 슬라이스는 나누면 오히려 느립니다. `parallel do … end .` 는 서로 기대지 않는 부름을 나란히 돌리는데, 컴파일러가 트랩 없음을 증명한 순수한 `fn` 의 부름을 `let` 에 묶은 것만 받고 나머지는 거절합니다.
- **증명서가 다 말하지는 않습니다.** 시험 프로그램에서 지운 검사의 16% 는 전제가 된 사실을 믿습니다.
- **`object` 는 값을 복사해 담습니다.** 담은 뒤 원래 타입을 되찾는 길은 없습니다.
- **생태계가 작습니다.** 패키지 저장소가 아직 없고, 편집기 도구(`tools/` 의 문법 강조와 낱말 설명 수준의 언어 서버)는 기초적이며, 표준 라이브러리 밖의 라이브러리도 적습니다.
- **호환성을 약속하지 않습니다.** 언어 개정마다 깨지는 변경이 있을 수 있습니다. 바뀐 철자는 대개 새 철자를 알려 주는 진단으로 거절되고, 릴리스 노트에 옮기는 표를 둡니다. `--fix` 는 확실한 기계적 편집 넷(`E-CLAUSE-ORDER`, `E-DOT-MISSING`, `E-EFFECT-DUP`, `E-EFFECT-REDUNDANT`)만 고칩니다.

## 상태

Lowent 는 설계 문서에서 끝나지 않고, 실제로 도는 컴파일러와 함께 자라고 있습니다(컴파일러 1.66.0, 언어 개정 1.49).

- **컴파일러 `lowentc`** 는 C23 으로 쓰였고, 외부 의존은 들여온 라이브러리 하나(`proven_c_lib`, MIT)뿐입니다. 네이티브 코드는 C 로 내보내 시스템의 C 컴파일러로 짓습니다. 대상은 `x86_64`·`arm64`·`riscv64`·`mips_be`·`cortex_m`·`cortex_m0`, AVR 칩 `atmega328p`·`atmega2560`(avr-gcc 로 짓고 QEMU 에서 돌린다)·`atmega32u4`·`atmega4809`(짓는 데까지), `win64`(MinGW 로 교차해서 짓습니다. 파일·폴더·시계·소켓·터미널·작업까지 됩니다), 그리고 짓기만 하는 `cheriot` 입니다. `lowentc --targets` 가 나무로 보여 줍니다.
- **컴파일할 때 막는 것**: 효과와 권한 위반, 차용·수명 위반, 옮긴 값 재사용, 완결되지 않은 자원, 값을 잃을 수 있는 정수 변환, 모순되거나 죽은 계약.
- **실행할 때 막는 것**: 증명되지 않은 자리의 경계 검사, 넘침, 계약 위반. VM 과 네이티브가 같은 자리에서 같은 진단으로 멈춥니다.
- **증명된 것**: 순차 단편의 메모리 안전(해제 뒤 사용·매달린 참조 없음)과 데이터 경합 없음이 Coq 로 기계 증명되어 있습니다(공리·`admit` 없음). 다만 이 증명은 언어의 **모델**에 대한 것이고, 구현이 모델을 따르는지는 회귀 시험과 유계 모델 검사로 확인합니다. 무엇을 증명하지 **않았는지**도 매뉴얼의 한 장으로 따로 정리해 두었습니다.
- **검증 규모**: 회귀 시험 2,404 개, 표준 라이브러리 78 개 모듈. 매뉴얼의 모든 예제는 두 백엔드로 돌려 출력이 같은지 확인한 것입니다.

### 앞으로 나아갈 길

지금 계획에 올라 있는 일들입니다. 날짜는 약속하지 않습니다.

- **문서 정리**: 매뉴얼과 명세의 어려운 장을 쉬운 설명과 도해로 다시 씁니다.
- **`pipe` 의 표현력**: 바깥 값을 함께 건네는 지역 함수를 들여, 지금 `while` 로 쓰는 반복을 더 많이 `pipe` 로 옮길 수 있게 합니다.
- **선택형 런타임**: 필요한 프로그램만 골라 쓰는 작은 동적 런타임을 둡니다. (동적 디스패치 `dyn` 자체는 이미 언어에 있습니다.)
- **비동기 입출력**: 지금의 reactor(poll·epoll·POSIX AIO)에 io_uring·IOCP 백엔드와 워크 스틸링(work-stealing) 스케줄러를 더합니다.
- **증명의 폭**: 약한 메모리 순서(atomics)까지 증명을 넓힙니다.

### 지향점

Lowent 가 끝내 닿고 싶은 곳은 **머리만 읽고 믿을 수 있는 코드**입니다. 함수의 서명이 그 함수가 할 수 있는 일의 전부를 말하고, 그 말이 거짓이 되면 컴파일러가 멈추는 언어입니다. 그런 코드는 사람이 짐작 없이 읽을 수 있고, AI 가 한 함수씩 안전하게 고칠 수 있으며, 작은 마이크로컨트롤러부터 서버까지 같은 규칙으로 돌아갑니다.

안전은 과장하지 않고 등급으로 말합니다. 증명된 것, 컴파일 때 막는 것, 실행 때 막는 것, 아직 막지 못하는 것을 나누어 적고, 그 경계를 조금씩 앞으로 옮기는 것이 이 프로젝트의 일입니다.

## 문서

| 자리 | 무엇 |
|---|---|
| [`docs/manual/`](docs/manual/README.md) | **Lowent 매뉴얼** — 책 형식의 안내서입니다(한국어·영어). 언어, 표준 라이브러리(모듈마다 한 쪽), 증명과 그 한계를 다룹니다. [웹](https://rubidus-api.github.io/lowent_lang/ko/manual/)·[PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf)로 읽을 수 있고(영어판: [웹](https://rubidus-api.github.io/lowent_lang/en/manual/)·[PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf)), 모든 예제는 두 백엔드로 돌려 확인했습니다 |
| [`docs/spec/canon/`](docs/spec/canon/) | 규범 명세입니다([웹](https://rubidus-api.github.io/lowent_lang/ko/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf)). 매뉴얼과 명세가 어긋나면 명세가 우선합니다 |
| [`docs/spec/canon-en/`](docs/spec/canon-en/) | 명세의 영어판입니다. 조항과 문단 번호가 같습니다([웹](https://rubidus-api.github.io/lowent_lang/en/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-en.pdf)). 옮긴 것이므로 한국어판과 어긋나면 한국어판이 옳습니다 |
| [`docs/example/`](docs/example/) | 완결된 예제 |
| [`impl/`](impl/README.md) | 컴파일러 `lowentc` (C23) |
| [`lib/`](lib/) | 표준 라이브러리 (Lowent 로 작성) |
| [`skills/`](skills/) | AI 에이전트가 Lowent 코드를 쓸 때 읽는 안내 |

## 빌드

C23 컴파일러(gcc 또는 clang)와 POSIX 셸만 있으면 됩니다. 다른 의존은 없습니다.

```sh
cd impl
make                  # → build/lowentc
make check            # 회귀 시험

build/lowentc --check hello.low              # 검사만 합니다
build/lowentc --run main hello.low           # VM 으로 실행합니다
build/lowentc --emit-c hello.low > hello.c   # 네이티브 빌드를 위해 C 로 내보냅니다
cc -O2 -o hello hello.c -lm -lpthread && ./hello
```

프로젝트라면 뿌리에 `pkg.low` 매니페스트를 두고 `lowentc run`·`lowentc build` 를 쓰시면 됩니다. 둘 다 검사를 통과하지 못한 프로그램은 돌리지도 짓지도 않습니다. 개발하는 동안에는 바뀐 모듈만 다시 짓는 `lowentc build --dev` 와 바뀐 시험만 돌리는 `lowentc test` 가 빠릅니다.

함께 담은 [lowend](impl/vendor/VENDORED-lowend.md) 뒤끝으로 C 컴파일러 없이도 지을 수 있습니다. x86-64 와 aarch64 리눅스, 64 비트 Windows 용으로 짓습니다(`as` 와 `ld` 가 필요하고, 리눅스용은 C 라이브러리도 필요합니다).

```sh
make -C impl lowend                              # → build/lowend/lowend
build/lowentc build hello.low --backend lowend   # → ./hello
build/lowentc build hello.low --backend lowend --target arm64   # → aarch64 리눅스용 ./hello
build/lowentc build hello.low --backend lowend --target win64   # → ./hello.exe
```

이 뒤끝이 다루는 범위는 C 뒤끝보다 좁습니다. `main` 은 정수나 `result` 를 내야 합니다. 권한 입력은 명령줄 인자(`cap args`), 표준 출력·오류(`cap io`), 할당 창과 힙, 파일, 소켓, 시계, 자식 프로세스, C 함수 호출(`cap c_abi` — 정수, 정수 조각, `f64`, 값으로 넘기는 구조체)까지 됩니다. 액터, 태스크(입출력을 기다리는 것도), 통로, `parallel` 꼴들도 됩니다. `parallel` 꼴들은 여러 스레드로 돌고, 원자 연산도 됩니다. `main` 이 부르는 op 은 모두 이 뒤끝이 내릴 수 있는 것이어야 합니다. 그렇지 않으면 까닭을 말하고 아무것도 짓지 않습니다. 종료 코드는 C 뒤끝으로 지은 것과 같습니다.

다른 기계용으로 지으려면 그 기계의 교차 어셈블러와 링커가 있어야 합니다(`aarch64-linux-gnu-as` · `-ld`, `x86_64-w64-mingw32-as` · `-ld`). aarch64 는 그쪽 C 라이브러리도 필요합니다. C 함수를 부르지 않는 Windows 프로그램은 `kernel32.dll` 만 있으면 돕니다. Windows 에서는 소켓, 자식 프로세스, 입력을 기다리는 태스크가 아직 안 됩니다.

## 저작권과 라이선스

Copyright (c) 2026 rubidus <rubidus [at] gmail.com>

코드는 MIT 입니다 — [`LICENSE`](LICENSE). 들여온 [`proven_c_lib`](impl/vendor/proven/VENDORED.md) 도 MIT 입니다. 매뉴얼 본문은 CC BY-NC-SA 4.0 입니다 — [`docs/manual/LICENSE-NOTICE.md`](docs/manual/LICENSE-NOTICE.md).
