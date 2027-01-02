## 6.2 타입 (Types)

(1) 모든 값은 정확히 하나의 ⟦타입|type⟧ 을 가진다. 타입은 그 값이 가질 수 있는 것과,
      그 값에 할 수 있는 일을 함께 정한다.

(2) 로우엔트의 모든 타입은 **크기와 표현이 정해져 있다.** 처리기가 기계에 따라 마음대로
      정하는 자리가 없다.

(2a) 처리기는 식마다 그 값의 타입을 정한다. 타입이 적힌 자리 — 묶는 이름 · 대입 · op 의 인자와 반환 · 줄의 원소 ·
      묶음의 칸 — 에 처리기가 타입을 정할 수 없는 값을 두면 번역이 거부된다(`E-TYPE-UNKNOWN`). 타입을 정하지 못한
      값은 검사할 수 없으므로, 그 자리를 «맞다» 로 지나가게 두지 아니한다.

```lowent-거부: 값을 내지 않는 낱말을 수로 묶는다 · E-TYPE-UNKNOWN
module ex_type_unknown .

fn f input s mut slice u64 . output u64 . do
  let x u64 swap s. 0 1 . .
  return x. .
end .
```

> [!산문]
> C 를 아는 사람에게: C 의 `int` 는 기계마다 크기가 다를 수 있다. 로우엔트에는 그런 타입이
> 없다 — `u32` 는 어디서나 32 비트다. 그래서 *"이 기계에서 몇 바이트지?"* 를 물을 일이 없다.

## 6.2.1 타입의 갈래

(1) 타입은 다음 갈래로 나뉜다.

> [!표] 타입의 갈래
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*갈래*], [*무엇인가*],
> [정수], [`u8` `u16` `u32` `u64` `usize` `i8` `i16` `i32` `i64` `idiff`],
> [부동소수점], [`f32` `f64`],
> [참거짓], [`bool`],
> [묶음], [`struct`(이름 붙은 칸의 모음) · `enum`(여럿 중 하나)],
> [줄], [`array n t`(길이가 고정된 줄) · `slice t`(길이를 함께 갖는 구간) · `matrix k d… t`(크기가 고정된 여러 차원의 줄)],
> [답], [`result t e`(성공 값 또는 오류) · `option t`(값이 있거나 없음)],
> [가리킴], [`ref t`(읽기 참조) · `mut_ref t`(쓰기 참조) · `owned t`(소유)],
> [권한], [`cap k`(효과를 낼 자격, #cref("7.2"))],
> [흐름], [`task t`(흐름의 핸들 — 그 흐름이 낼 값의 타입이 `t`, #cref("10.3")) · `chan t`(채널 — 담는 값의 타입이 `t`, #cref("10.6"))],
> )

> [!참고]
> 이 목록에 **포인터가 없다**. `ref`·`slice`·`owned` 가 포인터가 하던 일을 갈라 맡는다 —
> *"무엇을 가리키는가"* 와 *"얼마나 있는가"* 와 *"누가 없앨 책임이 있는가"* 는 서로 다른
> 질문이고, 하나의 포인터가 셋을 다 답하려 하면 어느 것도 검사할 수 없게 된다.

## 6.2.2 정수 타입

(1) 정수 타입의 이름은 부호와 폭으로 이루어진다. `u` 는 부호 없음, `i` 는 부호 있음이며,
      뒤의 숫자가 비트 폭이다.

(2) 정수는 2 의 보수로 표현된다(⟦§5.3⟧).

(3) `usize` 와 `idiff` 는 주소 공간의 **크기와 첨자**를 셀 수 있을 만큼 넓은 정수다. 이 둘은 `u64`·`i64` 와 폭이
      같더라도 **다른 타입**이며, 서로 자동으로 바뀌지 아니한다. `usize` 는 길이와 첨자를, `idiff` 는 **두 위치의 차이**를
      적는 타입이다.

(3-1) `usize` 와 `idiff` 의 폭은 같고, **구현이 정한다**(구현 정의). 그 폭은 16 비트 이상이며, 그 구현이 갖는 가장 넓은
      정수 타입의 폭을 넘지 아니한다. 구현은 그 폭을 문서에 적는다. `usize` 는 부호가 없고 `idiff` 는 2 의 보수의 부호 있는
      정수이므로, `idiff` 가 담는 양수는 `usize` 가 담는 범위의 절반이다.

(3-2) `usize` · `idiff` 는 **다른 어떤 정수 타입과도 섞이지 아니한다.** 넓히기의 표(⟦§6.2.5⟧ (4))는 이 둘을 포함하지 아니하며 —
      `u8` 에서 `usize` 로도, `usize` 에서 `u64` 로도 자동 변환이 없다. 산술과 비교의 두 피연산자 가운데 하나만 `usize`(또는
      `idiff`)이면 번역이 거부된다(`E-TYPE-NOMINAL`). `usize` 와 `idiff` 사이도 같다. 수 리터럴은 자리의 타입을 따르므로
      이 규칙에 걸리지 아니한다.

(3-3) `usize` · `idiff` 와 다른 정수 타입 사이의 변환은 **`cast` 로 적는다**(⟦§6.2.16⟧ (2)). `cast` 는 값이 목표 타입에 들어가면
      그 값을 내고, 들어가지 않으면 트랩한다. `widen` 과 `narrow` 는 원천이나 목표가 `usize` · `idiff` 이면 번역이 거부된다
      (`E-TYPE-NOMINAL`) — 그 변환이 넓히는지 좁히는지가 구현의 폭에 달려 있어, 방향을 말하는 낱말로는 어느 구현에서나 참인
      글을 적을 수 없기 때문이다. 들어가지 않을 때의 처분을 이름이 고르는 `narrow_try` · `narrow_sat` · `narrow_wrap` 은
      `usize` · `idiff` 를 목표로 받는다.

(3-4) 리터럴이 그 구현의 `usize`(또는 `idiff`)에 들어가지 않으면 번역이 거부된다(`E-TYPE-WIDTH`). 이것은 **정수 변환에서**
      같은 글의 판정이 구현에 따라 달라지는 유일한 자리다 — 그 값은 그 구현의 주소 공간에 없는 크기이므로, 실행 중의 트랩보다 이르게
      거절한다. 대상이 갖지 못한 것을 쓴 글의 거절(⟦§5.6⟧ (4) · (4-2) — 힙 · 부동소수점 · 128 비트 정수 · 원자 폭)은 이 문장 밖이다.

> [!주의] `usize` 의 폭에 기대지 않는 글
> 같은 글이 16 · 32 · 64 비트 구현 어디서나 서려면 — ① 길이 · 첨자 · 바이트 수만 `usize` 로 적고, 파일 안의 위치 · 시각 ·
> 해시 · 프로토콜의 칸은 폭이 정해진 타입으로 둔다. ② 둘이 만나는 셈은 **넓은 쪽에서** 한다(`add off. cast u64 len b. . . .`).
> ③ 바깥에서 온 수를 `usize` 로 옮길 때는 `narrow_try` 로 받아, 들어가지 않는 것을 프로그램이 거절한다. ④ `usize` 의 셈은
> 그 폭에서 넘치므로(⟦§6.3⟧), 크기를 곱하는 자리는 `chk_mul` 로 받는다. ⑤ 구조체의 `usize` 칸은 구현마다 크기가 다르므로,
> 바깥으로 나가는 배치에는 두지 아니한다. ⑥ 두 위치의 차이를 `idiff` 로 받을 때 `cast idiff` 는 `usize` 범위의 위쪽 절반에서
> 트랩한다.

```lowent 예제: `usize` 와 다른 정수 사이는 `cast`
module ex_usize .

fn bucket input xs slice u8 . input h u64 . output u8 .
  requires gt len xs. . 0 . .
do
  let slot u64 mod h. cast u64 len xs. . . . .
  return idx xs. cast usize slot. . . .
end .

fn checked input want u64 . output usize . do
  let p option usize narrow_try usize want. . .
  guard is_some p. . else return 0 . .
  return some_value p. . .
end .
```

```lowent-거부: `usize` 와 `u64` 를 그대로 섞었다 · E-TYPE-NOMINAL
module ex_usize_mix .

fn end_of input start usize . input more u64 . output u64 . do
  return add start. more. . .
end .
```

```lowent-거부: `usize` 를 `widen` 으로 옮겼다 · E-TYPE-NOMINAL
module ex_usize_widen .

fn as_u64 input n usize . output u64 . do
  return widen u64 n. . .
end .
```

(3b) `u128` · `i128` 은 폭 128 의 정수다. 이 둘은 **128 비트 정수를 가진 구현의 대상에서만** 선다 — 그렇지 않은 대상에서 이 낱말을
      쓰면 번역이 거부된다(`E-INT128-TARGET`). 구현은 이 둘이 서는 대상을 문서에 적는다.

(3b-1) 다른 폭의 정수에서 128 비트 자리로는 **자동 넓히기가 없다** — `widen u128 …` · `widen i128 …` 으로 적는다(`E-TYPE-WIDTH`).
      산술 · 비교 · 비트 연산의 두 피연산자는 둘 다 128 비트이거나 둘 다 아니다. 수 리터럴은 자리의 타입을 따른다 — 64 비트를 넘는
      리터럴은 128 비트 자리에만 들어가고, 다른 자리에 오면 번역이 거부된다(`E-LIT-RANGE`, ⟦§6.1⟧).

(3b-2) 128 비트 정수는 스칼라 자리(지역 · 입력 · 결과 · `option` · `result` 의 알맹이)에 더해 구조체의 칸과 슬라이스 · 배열 · 뷰 ·
      스택의 원소에 선다. 그 바이트 배치는 대상의 C 컴파일러가 128 비트 정수에 주는 것과 같다 — 크기 16 바이트, 정렬 16 바이트,
      작은 끝이 먼저(`big` 을 적은 칸은 뒤집는다). 벡터(`vec` · `matrix`)의 원소와 `extern` 의 경계에 두면 번역이 거부된다
      (`E-INT128-PLACE`) — 128 비트 정수 레인을 가진 벡터 장치가 없고, C 경계의 ABI 는 아직 열지 아니하였다.

(3b-3) 명령줄로 받는 128 비트 입력은 적은 십진수 그대로다. 그 타입의 범위를 벗어나는 수(`u128` 의 음수 · 2#super[128] 이상, `i128` 의
      ±2#super[127] 밖)는 잘라 넣지 않고 거부된다 — 진입 경계의 타입 범위 검사와 같다.

```lowent 예제: 64 비트 두 수의 곱 전체를 128 비트로
module ex_u128 .

fn wide_mul input a u64 . input b u64 . output u128 . do
  let x u128 widen u128 a. . .
  let y u128 widen u128 b. . .
  return mul x. y. . .
end .

fn top_half input a u64 . input b u64 . output u64 . do
  return cast u64 shr wide_mul a. b. . 64 . . .
end .
```

```lowent 예제: 구조체의 칸에 128 비트 정수 — 배치는 C 와 같다
module ex_u128_field .

struct acc do
  lo u64 .
  big u128 .
end .

fn acc_bytes output usize . do
  return size_of acc . .
end .
```

```lowent-거부: C 경계에 128 비트 정수를 두었다 · E-INT128-PLACE
module ex_u128_extern .

export extern fn take input a u128 . output u64 . do
  return 0 .
end .
```

(3a) `usize` 는 **포인터를 담는 타입이 아니다.** 그 폭은 주소의 폭을 따르지만, 포인터 값은 주소보다 클 수 있고(⟦§5.3⟧ (4a))
      정수에서 되살릴 수 없다. 크기 · 길이 · 첨자에는 `usize` 를 쓰고, 가리키는 것은 슬라이스와 참조로 적는다.

> [!표] 정수 타입의 범위
> #table(columns: (auto, auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*타입*], [*폭*], [*범위*],
> [`u8`], [8], [0 … 255],
> [`u16`], [16], [0 … 65 535],
> [`u32`], [32], [0 … 4 294 967 295],
> [`u64`], [64], [0 … 2#super[64]−1],
> [`i8`], [8], [−128 … 127],
> [`i16`], [16], [−32 768 … 32 767],
> [`i32`], [32], [−2 147 483 648 … 2 147 483 647],
> [`i64`], [64], [−2#super[63] … 2#super[63]−1],
> [`u128`], [128 (대상에 따라 — (3b))], [0 … 2#super[128]−1],
> [`i128`], [128 (대상에 따라 — (3b))], [−2#super[127] … 2#super[127]−1],
> [`usize`/`idiff`], [16 이상(구현 정의)], [폭에 따른다 — (3-1)],
> )

## 6.2.3 참거짓 타입

(1) `bool` 은 참과 거짓 두 값만 갖는다. 표현은 1 바이트이며, 유효한 값은 0 과 1 뿐이다.

(2) `bool` 과 정수는 **서로 바뀌지 아니한다.** 정수를 조건 자리에 쓸 수 없고, `bool` 을
      숫자로 셈할 수 없다.

```lowent-거부: 정수를 조건 자리에 쓸 수 없다 · E-TYPE-COND
module ex_cond .

proc p input n u32 . output u8 . effects none .
do
  if n. do return 1 . end .     rem `n` 은 bool 이 아니다
  return 0 .
end .
```

> [!주의] 0 은 거짓이 아니다
> C 계열 언어는 0 을 거짓으로, 그 밖을 참으로 다룬다. 로우엔트는 그러지 아니한다.
> `if n. do` 처럼 정수를 조건에 쓰면 번역이 거부된다 — `if gt n. 0 . do` 처럼 **무엇을 묻는지**
> 적어야 한다. 묻는 바가 소스에 적히지 않으면, 읽는 사람이 그것을 짐작해야 한다.

## 6.2.4 부동소수점 타입

(1) `f32` 와 `f64` 는 각각 IEEE 754 의 이진 32 비트·64 비트 형식이다.

(2) 부동소수점 연산은 **피연산자의 폭에서** 일어난다. `f32` 끼리의 연산은 `f32` 로 계산하며,
      처리기가 몰래 더 넓은 정밀도로 계산하지 아니한다.

(2a) 셈 하나는 **반올림 한 번**이다. 처리기는 두 셈을 반올림 한 번으로 합치지 아니한다 — 곱하고 더하기(`add mul a. b. . c.`)를
      곱셈 · 덧셈 하나의 명령(FMA)으로 바꾸지 아니한다. 반올림은 «가장 가까운 값, 비기면 짝수» 하나이고, 프로그램이 바꿀 수 없다.
      C 로 낸 코드도 이 약속을 소스에 담는다 — 그 코드를 짓는 C 컴파일러가 스스로 합치지 않도록 지시를 적는다.

(3) 정수와 부동소수점 수는 서로 자동으로 바뀌지 아니한다. 바꾸려면 명시적으로 적어야 한다.

(4) 셈의 결과가 NaN 이면 그것이 NaN 이라는 것은 정해져 있다. 그 NaN 의 부호 비트와 나머지 비트는 ⟦자유 선택|free choice⟧ 이다(FC-0004).

> [!자유] FC-0004 — 셈이 낸 NaN 의 부호
> 부동소수점 셈(레인마다의 셈과 `reduce_*` 를 포함한다)의 결과가 NaN 일 때, 그 부호 비트와 나머지 비트는 처리기가 고른다. 결과가 NaN 이라는 것과, NaN 이 아닌 결과의 값은 어느 쪽에서도 같다.
> 차이가 드러나는 자리는 그 값을 찍을 때(`nan` 과 `-nan`)와 비트로 읽을 때다. IEEE 754 도 이 자리를 정하지 않고, 기계와 C 컴파일러가 NaN 둘이 만나는 자리나 `0.0 / 0.0` 에서 서로 다른 부호를 낸다. 한쪽으로 못 박으면 셈마다 고치는 명령이 붙는다.
> NaN 인지 알고 싶으면 `ne x. x.` 처럼 그 값 자신과 견준다 — 부호를 묻지 않는다.

## 6.2.5 타입 사이의 변환

(1) 로우엔트에는 **값을 잃는 암묵적 변환이 없다.** 좁아지는 자리는 언제나 소스에 적혀 있다. 처리기가 스스로 하는 변환은 아래의
      넓히기뿐이고, 그 밖의 변환을 적는 낱말은 `cast` 다(⟦§6.2.16⟧).

(2) 값을 잃지 않는 변환을 ⟦넓히기|widening⟧ 라 한다. 넓히기는 값을 바꾸지 않으므로
      처리기가 자동으로 할 수 있다 — `u8` 값을 `u32` 를 받는 자리에 그대로 넘길 수 있다.

(2a) 다만 **넓히기를 소스에 적을 수도 있다.** `widen u64 x. .` 는 `x` 를 `u64` 로 넓힌다.
      결과가 같더라도, 폭이 바뀌는 자리를 눈에 보이게 하고 싶을 때 쓴다.

(2b) 128 비트 정수(`u128` · `i128`)로의 넓히기는 **자동이 아니다** — 반드시 `widen` 으로 적는다(⟦§6.2.2⟧ (3b-1)).

> [!산문]
> 정리하면 이렇다 — **넓히는 쪽은 자동, 좁히는 쪽은 손으로.** 넓히기는 값이 그대로라
> 실수할 여지가 없지만, 좁히기는 값이 사라질 수 있어서 저자가 그것을 알고 있음을
> 소스에 남겨야 한다.

(3) 값을 잃을 수 있는 변환을 ⟦좁히기|narrowing⟧ 라 하며 `narrow` 로 적는다.
      좁히기는 값이 목표 타입에 들어가지 않으면 **트랩한다**. 조용히 잘리지 아니한다.

(4) 넓히기가 허용되는 관계는 다음과 같다. 여기 없는 조합은 넓히기가 아니며, 적으면
      번역이 거부된다(`E-WIDEN-KIND` · `E-WIDEN-SIGN` · `E-WIDEN-NARROW`).

> [!표] 넓히기가 허용되는 관계
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*관계*], [*설명*],
> [`uN` → `uM` (N ≤ M)], [부호 없는 정수를 더 넓은 부호 없는 정수로],
> [`iN` → `iM` (N ≤ M)], [부호 있는 정수를 더 넓은 부호 있는 정수로],
> [`uN` → `iM` (N < M)], [부호 없는 정수를 **더 넓은** 부호 있는 정수로],
> [`iN` → `uM`], [**허용되지 아니한다** — 음수가 표현되지 않는다],
> [`f32` → `f64`], [부동소수점 수를 더 넓은 부동소수점으로],
> [정수 ↔ 부동소수점], [**넓히기가 아니다** — 갈래가 다르면 명시적으로 바꿔야 한다],
> [`usize` · `idiff` ↔ 다른 정수], [**넓히기가 아니다** — 폭이 구현에 달려 있다. `cast` 로 적는다(⟦§6.2⟧ (3-3))],
> )

```도해: 넓히기 — 화살을 따라가면 값이 그대로 들어간다
 u8 ──▶ u16 ──▶ u32 ──▶ u64          f32 ──▶ f64
   ╲       ╲       ╲
    ▼       ▼       ▼
 i8 ──▶ i16 ──▶ i32 ──▶ i64
 같은 폭으로 내려가는 화살(u8 → i8)도, i 줄에서 u 줄로 가는 화살도 없다
 usize · idiff 는 이 그림에 없다 — 어느 쪽으로도 화살이 없고, 건너는 낱말은 cast 다
```

(4a) 리터럴도 이 표를 따른다. 리터럴에는 폭이 없지만 **값**은 번역할 때 정해져 있으므로, 그 값이 대상 타입에 들어가지 않으면
      넓히기가 아니다 — 음수 리터럴을 부호 없는 타입으로 넓히는 것은 `E-WIDEN-SIGN`, 대상의 범위를 넘는 리터럴은
      `E-WIDEN-NARROW` 로 거부된다(`widen u64 -1` · `widen u8 300`). 비트를 그대로 옮기려면 `narrow_wrap` 이나 `cast` 를 쓴다.

```lowent-거부: 음수 리터럴을 부호 없는 타입으로 넓혔다 · E-WIDEN-SIGN
module ex_widen_neg_lit .

fn all_ones output u64 . do
  return widen u64 -1 . .
end .
```

```lowent 예제: 넓히기와 좁히기
let small u8 200 .
let wide u64 widen u64 small. . .
let back u8 narrow u8 wide. . .
```

> [!주의] 음수를 부호 없는 타입으로 넓힐 수 없다
> `i8` 의 −1 을 `u64` 로 넓히면 값이 아주 큰 수로 뒤바뀐다. 그것은 넓히기가 아니라
> **다른 값이 되는 일**이므로 이 언어는 넓히기로 인정하지 아니한다.

## 6.2.6 줄 — 배열과 슬라이스

(1) `array n t` 은 타입 `t` 의 값이 정확히 `n` 개 놓인 줄이다. 길이는 타입의 일부이며
      번역 시점에 정해진다.

(1a) **길이 `n` 을 먼저 정수 리터럴로, 원소 타입을 뒤에** 적는다 — `vec n t` · `matrix k d… t` 와 같은 차례다. 원소 타입이
      맨 뒤에 오므로 타입이 제 끝을 스스로 안다. 반대로 적으면(`array t n` — 길이 자리에 타입) 거부된다(`E-TYPE-ORDER`.
      `lowentc --fmt` 가 새 차례로 옮긴다). 길이가 리터럴이 아니면 거부된다(`E-TYPE-ARRAY`) — 단 op 의 입력에서는 그 op 의
      `comptime` 입력 이름도 길이로 선다((1b-1)).

(1b) op 의 입력 `input x array n t .` 은 길이가 정확히 `n` 인 `slice t` 를 받는다는 뜻이며, 그 길이는
      `requires eq len x. . n. . .` 과 같이 **진입에서 검사된다**. 트레이트 서명(⟦§6.11⟧)의 입력에도 적을 수 있다 — 서명은 `slice t` 로
      읽히고, 길이는 그 트레이트를 갖춘 타입의 op 이 저마다 진입에서 검사한다.

(1b-1) 입력의 길이 자리에 같은 op 의 `input comptime <이름> usize .` 를 쓸 수 있다 — `fn total input comptime n usize . input a array n u8 .`.
      처리기는 쓰인 길이마다 실물을 만들고(⟦§6.8⟧ (2)), 실물의 입력은 (1b) 와 같이 그 수로 진입에서 검사된다. 부르는 쪽은 길이를 적거나
      (`total 4 a. .`), 길이로 쓰인 값 입력을 **모두 빼고** 부를 수 있다(`total a. .`) — 그러면 그 수는 인자의 적힌 타입에서 읽는다.
      읽을 수 있는 인자는 길이가 적힌 타입을 가진 이름(입력 · 지역)과 `lit array <수> …` 다. 같은 이름이 여러 입력의 길이에 쓰이면 앞의
      입력에서 읽고, 나머지 입력은 (1b) 의 진입 검사가 그 수로 견준다. 몇은 적고 몇은 빼는 것은 ⟦§6.2.6.1⟧ (3b) 와 같이 이 꼴이 아니다.

(1c) op 은 배열을 **돌려줄 수 있다** — `output array n t .` 또는 이름을 붙여 `output r array n t .`(⟦§6.4.1⟧ (3e)). 배열에는
      값으로 돌려주는 길이 없으므로 **부르는 쪽이 자리를 준다**:
      - 부르는 쪽은 결과를 이름에 묶는다 — `var x array n t f a … .`(`let` 도 같다). 그 이름의 틀 안 바이트가 결과의 자리이고,
        부름 받는 쪽은 거기에 바로 짓는다(베끼지 않는다).
      - 같은 배열을 돌려주는 op 안에서 `return g … .` 은 자기 자리를 그대로 넘긴다. 다만 `g` 에 건네는 인자가 그 자리와 같은 바이트를
        볼 수 있으면(이름 붙은 결과 자신이거나, 그것에서 나온 이름 — 초기식이나 `set` 의 오른쪽이 그것을 언급한 지역) 처리기는 **임시
        자리에 받아 한 번 베낀다** — `g` 가 쓰는 동안 읽는 쪽이 새 값을 보지 않으므로 답은 겹치지 않을 때와 같다. 겹치지 않는다고
        보일 때(인자가 그런 이름을 하나도 언급하지 않을 때)만 바로 넘긴다. 블록 밖의 `return`(`guard … else return …`)은 문장을 끼울
        자리가 없어 이 규칙이 서지 않는다 — 아래의 `E-RESULT-PLACE` 가 그대로다.
      - 그 밖의 자리(식의 한가운데 · 다른 부름의 인자 · `copy` 의 원천)에서 배열을 돌려주는 op 을 부르면 자리가 없으므로
        번역이 거부된다(`E-RESULT-PLACE`). 먼저 이름에 묶는다.
      - 이름 붙은 결과는 0 에서 시작한다(칸마다 0). 이름 없는 결과의 `return v. .` 는 `v` 를 자리에 베껴 돌려준다. 이것은 블록 안의
        `return` 이어야 한다 — `guard … else return v. . .` 처럼 블록 밖이면 거부된다(`E-RESULT-PLACE`). 그런 op 은 결과에 이름을 붙인다.
      - 원소는 수 타입이고 길이는 정수 리터럴이다(그 밖은 `E-TYPE-ARRAY`).

(1d) **배열 안의 배열** — 원소 타입이 다시 배열이어도 된다. `array n array m t` 는 길이 `m` 인 줄 `n` 개가 줄 우선으로 빈틈 없이
      놓인 줄이다(C 의 `t a[n][m]` 과 같은 배치). 원소 타입이 맨 뒤에 오므로 괄호가 들지 않는다((1a)).
      - `idx a. i. .` 는 줄 `i` 의 바이트를 **보는** `slice t`(길이 `m`, 복사 없음)다 — (9a) 의 줄의 나열과 같은 규칙을 따른다. 바깥이
        `mut` 이면 그 줄의 칸도 쓸 수 있고, 한 줄을 통째로 바꾸는 `set idx a. i. . <줄> .` 은 없다(`E-TYPE-SET`).
      - op 의 입력 `input x array n array m t .` 은 줄의 슬라이스 `slice array m t` 를 받으며 줄 수가 `n` 인지 **진입에서 검사된다**((1b)).
        줄의 나열도, 바이트 위의 줄 보기(⟦§8.7⟧ (7a))도 그대로 넘길 수 있다.
      - 구조체의 칸이면 원소 `n × m` 개의 바이트를 **레코드 안에** 가진다(⟦§6.2.7⟧ (1a) 의 배열 칸과 같다 — 구조체를 베끼면 함께 베껴진다).
      - 값은 `lit array n array m t <줄>… [_] .` 로 짓는다. 줄마다 `lit array m t …` 이고, 끝의 `_` 는 남은 줄을 0 으로 채운다((6a)).
      - 원소는 크기 있는 수와 `bool` 이다. 겹의 수에는 한도가 없다 — `array 2 array 3 array 4 u8` 은 길이 4 인 줄 3 개짜리 판 2 개(C 의
        `u8 a[2][3][4]`)이고, `idx a. i. .` 는 판 `i` 를 **보는** 줄의 슬라이스 `slice array 4 u8` 이다. 겹마다 `idx` 가 한 겹씩 벗긴다.
        줄의 나열 · 줄 보기의 줄도 배열 안의 배열일 수 있다(`slice array 3 array 4 u8` · `view_array array 3 array 4 u8 b.`).
      - 겹의 깊이는 타입의 일부다 — 깊이가 다른 줄의 슬라이스를 넘기거나 묶으면 거부된다(`E-TYPE-ARG` · `E-TYPE-LET`). 줄의 슬라이스는
        원소의 슬라이스 자리에도 들지 않는다(`idx` 가 수 대신 줄을 낸다).
      - op 은 배열 안의 배열도 **돌려줄 수 있다** — `output r array n array m t .`. (1c) 와 같이 부르는 쪽이 자리를 주고(`var x array n array m t f … .`),
        이름 붙은 결과는 0 인 줄들로 시작한다.

```lowent 예제: 배열 안의 배열
module ex_nested_array .

fn rowsum input g array 2 array 3 u8 . input r usize . output u64 .
  requires lt r. 2 . .
do
  var s u64 0 .
  for x idx g. r. . do
    set s. add s. widen u64 x. . . .
  end .
  return s. .
end .

export fn table output u64 . do
  var g lit array 2 array 3 u8 lit array 3 u8 1 2 3 . _ . .
  set idx idx g. 1 . 2 . 7 .
  return add mul rowsum g. 0 . 100 . rowsum g. 1 . . .
end .
```

```lowent 예제: 세 겹 — 겹마다 idx 가 아래 겹을 본다
module ex_nested_three .

export fn f output usize . do
  var g lit array 2 array 3 array 4 u8 _ . .
  set idx idx idx g. 1 . 2 . 3 . 9 .
  let plane slice array 4 u8 idx g. 1 . .
  return add len plane. . cast usize idx idx plane. 2 . 3 . . . .
end .
```

```lowent-거부: 깊이가 다른 줄의 슬라이스 · E-TYPE-ARG
module ex_nested_depth .

fn rows input g array 3 array 4 u8 . output usize . do
  return len g. . .
end .

export fn f output usize . do
  let c lit array 2 array 3 array 4 u8 _ . .
  return rows c. . .
end .
```

```lowent 예제: 배열을 돌려주는 op — 부르는 쪽이 자리를 준다
module ex_array_result .

fn squares input n u64 . output r array 3 u64 .
  requires le n. 1000 . .
do
  repeat i usize 3 do
    let v u64 add n. cast u64 i. . . .
    set idx r. i. . mul v. v. . .
  end .
  return r. .
end .

export fn total input n u64 . output u64 .
  requires le n. 1000 . .
do
  let s array 3 u64 squares n. . .
  return add add idx s. 0 . idx s. 1 . . idx s. 2 . . .
end .
```

```lowent-거부: 배열을 돌려주는 op 을 식 한가운데서 부른다 — 결과의 자리가 없다 · E-RESULT-PLACE
module ex_array_result_expr .

fn squares input n u64 . output r array 3 u64 .
  requires le n. 1000 . .
do
  return r. .
end .

export fn first input n u64 . output u64 .
  requires le n. 1000 . .
do
  return idx squares n. . 0 . .
end .
```

(2) `slice t` 는 타입 `t` 의 값이 연속으로 놓인 구간을 가리키는 것이며, **시작과 길이를
      함께 갖는다.**

(2a) **원소 타입이 다른 슬라이스는 다른 타입이다.** 원소의 폭 · 부호 · 부동 여부, 이름 붙은 원소 타입(구조체 · 열거), 줄의 모양이 다른
      슬라이스를 `slice t` 의 자리에 — 인자 · 묶기 · `set` · 반환 · 칸 · `option`/`result` 의 알맹이 — 두면 번역이 거부된다(`E-TYPE-ELEM`).
      같은 바이트를 다른 값으로 읽게 되기 때문이다. 바이트를 다른 타입으로 보려면 `view_array` 를 적는다(⟦§6.2.13⟧).

(2b) 문자열 리터럴도 (2a) 를 따른다. `"…"` · `r"…"` · 텍스트 리터럴은 `slice u8`, `u"…"` 는 `slice u16`, `U"…"` 는 `slice u32` 다. 원소가 다른
      슬라이스의 자리에 두면 거부된다(`E-TYPE-ELEM`) — op 의 인자로 바로 적든, `some` · `ok` 로 감싸든, `subslice` 로 자르든 같다. 바이트를 묶어
      수로 읽으려면 `view_array u32 "…" .` 로 적고, 글자마다 `u32` 하나를 원하면 `U"…"` 를 쓴다.

```lowent 예제: 문자열의 바이트를 수로 본다 · 결과: words() = 3 · points() = 131
module ex_string_as_words .

fn total input s slice u32 . output u64 . do
  var t u64 0 .
  for x s. do set t. add t. widen u64 x. . . . end .
  return t. .
end .

fn words output u64 . do return total view_array u32 "\x01\x00\x00\x00\x02\x00\x00\x00" . . . end .
fn points output u64 . do return total U"AB" . . end .
```

```lowent-거부: 문자열을 `slice u32` 의 자리에 두었다 · E-TYPE-ELEM
module ex_string_elem .

fn count input s slice u32 . output usize . do return len s. . . end .
fn bad output usize . do return count "abcdefgh" . . end .
```

(3) 슬라이스의 길이는 `len` 으로 읽는다. `len s. .` 는 `s` 의 원소 개수이고, 그 타입은 `usize` 다(⟦§6.2⟧ (3a)).
      `bitset_count` · `stack_count` 와 `capacity` 가 내는 수도 `usize` 다. 권한 `cap args` 에 쓴 `len` 은 받은 인자의 수다.

(3′) 첨자와 경계(`idx` 의 `i`, `subslice` 의 시작과 끝, 원자 연산의 첨자, `alloc_bytes` 의 `capacity`)는 `usize` **다**. 다른 정수
      타입의 값을 그 자리에 대면 번역이 거부된다(`E-TYPE-NOMINAL`). 정수 리터럴은 그대로 적는다. 길이가 아닌 수와 만날 때는
      변환을 적는다 — `cast u64 n. .` 는 `usize` 를 `u64` 로, `cast usize x. .` 는 `u64` 를 `usize` 로 옮기며, 어느 쪽이든
      들어가지 않으면 트랩한다(⟦§6.2⟧ (3-3)).

(3″) 원소에 쓰는 값은 그 슬라이스의 **원소 타입**이어야 한다 — `set idx s. i. . v .` 에서 `v` 가 원소 타입으로 넓혀지지 않으면
      번역이 거부된다(`E-TYPE-WIDTH` · `E-TYPE-SIGN` · `E-TYPE-NOMINAL`). `slice usize` 와 `slice u64` 는 원소의 폭이 같은
      구현에서도 **다른 타입**이다(`E-TYPE-NOMINAL`) — 위치만 담는 표는 `slice usize` 로 선언하고, 여러 뜻의 수를 함께 담는 표는
      고정 폭으로 두고 읽고 쓰는 자리에 `cast` 를 적는다.

(3‴) `usize` 는 **조각 하나의 것**을 센다: 그 길이 · 그 안의 첨자 · 한 번의 연산이 그 조각에서 읽거나 쓰거나 처리한 수. 그런 수는
      그 조각의 길이를 넘지 못하므로 어느 구현에서도 `usize` 에 들어간다. 여러 번에 걸쳐 쌓이는 **누계**와 기억 장소 밖의 크기 · 위치
      (파일의 크기와 위치 · 흐름으로 지나간 바이트의 합 · 메시지 전체의 비트 길이)는 주소 폭과 무관하게 클 수 있으므로 `usize` 가
      **아니다** — 고정 폭 정수(`u64`)로 둔다. 해시 값 · 검사값 · 난수는 길이가 아니다: 그 값의 폭으로 둔다.

(4) `idx s. i. .` 는 `s` 의 `i` 번째 원소다. 첫 원소의 번호는 0 이다.

(5) `i` 가 `len s. .` 보다 작지 않으면 **트랩한다**. 처리기가 그 조건이 언제나 참임을
      증명하면 그 검사는 사라진다(⟦§6.4.6⟧).

```도해: 슬라이스는 시작과 길이를 함께 든다
 memory   [ 10 ][ 20 ][ 30 ][ 40 ][ 50 ]
                  ^
 s = { start ─────┘ , len 3 }
 idx s 0 = 20 · idx s 2 = 40 · idx s 3 → trap (len s = 3)
```

```lowent 예제: 슬라이스
module ex_slice .

rem 슬라이스는 시작과 길이를 함께 갖는다.
export fn head input data slice u8 . output u8 .
  requires ge len data. . 1 . .
do
  return idx data. 0 . .
end .
```

```lowent-거부: 원소 타입을 길이 앞에 적었다 · E-TYPE-ORDER
module ex_array_order .

export fn last input xs array u64 4 . output u64 .
do
  return idx xs. 3 . .
end .
```

(6) **원소 나열 리터럴** — `lit array n t v₁ … vₖ .` 은 `array n t` 값, `lit slice t v₁ … vₖ .` 은 원소 `k` 개의
      `slice t` 값이다. 나열은 **제 마침표로 닫히는 폼**이다: 문장의 끝에 오면 나열의 점과 문장의 점이 잇달아
      오고(`let t lit array 4 u8 1 2 3 4 . .`), 한가운데 오면 점 하나로 닫고 다음 피연산자가 이어진다.
      `lit` 가 값의 타입을 보이므로 묶는 문장은 타입을 따로 적지 않는다.

(6a) 배열의 원소 수는 `n` 과 같아야 한다. 모자라면 나열의 **끝**에 `_` 를 적어 «나머지 칸은 0» 이라고 말해야 하며,
      넘치거나 `_` 가 끝이 아닌 자리에 있거나 슬라이스 나열에 `_` 가 있으면 거부된다(`E-LIT-COUNT`). 칸은 말없이
      채워지지 않는다.

(6a-1) 원소가 하나도 없는 슬라이스 나열 `lit slice t .` 는 **빈 조각**이다 — 길이는 0 이고, 시작점은 읽기 전용 자리 하나를 가리킨다
      (널이 아니다 — C 로 넘겨도 된다). 원소 타입이 구조체여도 같다. 빈 배열 나열은 없다(`lit array n t _ .` 이 0 인 칸들이다).

(6b) 각 원소는 `t` 에 들어가야 한다 — 부호 없는 `t` 에 음수도 들어가지 않는다(`E-TYPE-WIDTH`). `bool` 원소는
      `true`·`false` 만이다.

(6c) **칸 골라 채우기** — `lit array n t do <번호> <값> . … [_ <값> .] end .` 은 번호를 적은 칸에 그 값을 넣는다. 번호는
      0 부터 `n − 1` 까지의 정수 리터럴이고 한 번씩만 적는다. `_ <값> .` 은 끝에만 오며 «이름을 적지 않은 칸 모두»
      를 뜻한다. 모든 칸이 정해져야 한다 — 남는 칸이 있는데 `_ <값> .` 이 없거나, `_` 가 채울 칸이 없으면 거부된다
      (`E-LIT-COUNT`). 번호가 상수가 아니거나 길이 밖이거나 두 번 나오거나 `_` 가 끝이 아닌 자리에 있으면 거부된다
      (`E-LIT-INDEX`). 값은 식이어도 되며 적은 차례로 계산되고, `_` 의 값은 **한 번** 계산된다. 블록으로 적은 나열도 폼이라 제 점으로 닫힌다 —
      `let t lit array 8 u8 do 2 5 . _ 0 . end . .` 에서 첫 점은 나열을, 둘째 점은 `let` 을 닫는다. 원소를 늘어놓는 모양과 섞지 않는다

(6d) **SIMD 값** — `lit vec n t v₁ … [_] .` 은 `vec n t` 값이다. 원소 규칙은 배열 나열과 같고, 더해 `t` 는 크기 있는
      수(`bool` 이 아니다), `n` 은 1 부터 16 까지의 2 의 거듭제곱이다(`E-LIT-COUNT`). 값의 타입은 묶는 자리의 `vec`
      타입과 레인 수·원소 종류·폭이 모두 같아야 한다(`E-TYPE-LANES` · `E-TYPE-WIDTH`). 레인에 값을 싣는 것으로
      끝나므로 (7) 의 자리 규칙과 상관없다.

(6e) **별칭인 원소 타입** — `t` 에는 수의 별칭(`type u u32 .`)과 `range` 의 이름(`type r range 0 5 .`)도 적는다. 별칭은 그것이 가리키는 수와
      같다. `range` 이면 원소마다 그 범위를 확인한다(⟦§6.2.14⟧): 실행 중에 계산되는 원소와 `_ <값> .` 의 값이 범위를 벗어나면 멈추고
      (`E-VM-CONTRACT`), 범위 밖의 리터럴은 거부된다(`E-TYPE-RANGE`). 끝의 `_` 는 칸을 0 으로 채우므로, 0 이 범위 밖이면 그것도
      거부된다(`E-TYPE-RANGE`) — 값을 모두 적거나 `do … end` 로 나머지의 값을 적는다. `newtype` 의 이름, `range` 를 원소로 한 `lit vec` 와
      줄의 나열은 이 처리기가 아직 짓지 않으며 거부된다.

```lowent 예제: 나열의 원소마다 확인한다 — (6e) 를 보인다 · 결과: pick(5) = 5 · pick(9) → E-VM-CONTRACT (트랩) · rest(5) = 5 · rest(9) → E-VM-CONTRACT (트랩)
module ex_list_range .

type dial range 0 5 .

fn pick input y u8 . output u8 . do
  let t lit array 4 dial 1 y. _ . .
  return idx t. 1 . .
end .

fn rest input y u8 . output u8 . do
  let t lit array 4 dial do 0 1 . _ y. . end . .
  return idx t. 3 . .
end .
```

```lowent-거부: 0 이 없는 범위의 칸을 `_` 로 채울 수 없다 — (6e) 를 시험한다 · E-TYPE-RANGE
module ex_list_range_zero .

type temp range 10 20 .

fn f output u8 . do
  let t lit array 4 temp 12 _ . .
  return idx t. 0 . .
end .
```

(7) 나열이 **어디에 놓이고 얼마나 사는지**는 처리기가 번역 시점에 셋 중 하나로 정한다. 저자는 고르지 않는다.
      ⓐ `var` 에 묶은 나열과, 실행 중에 계산되는 원소가 든 `let` 나열은 그 op 의 틀 안에 **선언 자리마다 한 칸**을
      갖는다. 그 칸은 선언이 실행될 때마다 새로 채워지고(적지 않은 칸은 0), **선언이 든 블록**이 끝날 때까지 산다 —
      반복 안의 선언은 바퀴마다 다시 채워지고, 재귀한 부름은 저마다 제 칸을 갖는다.
      ⓑ 원소가 모두 번역 시점 상수이고 `let` 에 묶였거나 받는 자리 없이 읽기로만 쓰인 나열은 프로그램에 박힌
      **읽기 전용** 바이트다. 프로그램 끝까지 살므로 어디에 담아도 된다. 그것을 `mut` 인 이름에 묶거나(`set` 으로 다시 담는 것도 같다) `let` 에 묶은
      그 이름을 `mut`·`owned`·`mut_ref` 자리에 넘기면 거부된다(`E-TYPE-ARGMUT`). 내용이 같은 두 나열(문자열 리터럴도
      같다)이 **같은 자리인지는 ⟦자유 선택|free choice⟧ 이다**(⟦§4.3⟧ · FC-0003) — 처리기가 한 벌로 합칠 수도, 따로 둘 수도 있다. 그러니 두 쪽이 모두 이런 리터럴에서
      왔다는 것이 번역 시점에 보이는 `same_slice` 는 거부된다(`E-LIT-IDENTITY` — 리터럴 자신 · 그것에 `let` 으로 묶은
      이름 · 그것의 `subslice`). 부름을 건너 보이지 않는 경우는 거부되지 않지만, 그 답에 기대는 프로그램은 적합하지
      아니하다.
      ⓒ 받는 이름 없이 쓰인 나열 가운데 실행 중 원소가 들었거나 `mut`·`owned`·`mut_ref` 자리에 곧바로 넘긴 것은
      **그 문장이 끝날 때까지** 사는 틀 안 임시다. 받는 op 은 그 칸을 고쳐 써도 된다.

> [!자유] FC-0003 — 내용이 같은 읽기 전용 나열이 같은 자리인가
> 처리기는 내용이 같은 두 읽기 전용 나열(문자열 리터럴도 나열이다)을 **한 벌로 합쳐** 같은 자리에 둘 수도 있고 **따로** 둘 수도 있다. 고를 수 있는 범위는 그 둘뿐이다 — 나열의 내용과 길이, 그리고 프로그램 끝까지 산다는 것은 어느 쪽에서도 같다.
> 차이가 드러나는 자리는 하나다 — 두 나열이 같은 자리인지를 묻는 `same_slice`. 그래서 두 쪽이 모두 이런 리터럴에서 왔다는 것이 번역 시점에 보이면 그 물음은 거부되고(`E-LIT-IDENTITY`), 보이지 않는 경우에 그 답에 기대는 프로그램은 적합하지 아니하다.
> 같은 내용인지를 알고 싶으면 내용을 견준다 — 자리를 묻지 않는다.

(7a) ⓐ·ⓒ 의 칸을 보는 값이 그 수명보다 오래 가는 자리 — `return`, 선언 블록보다 바깥에 선언된 이름(매개변수와
      그 칸·원소를 포함한다), 선언 블록보다 바깥에 선언된 actor 에게 보내는 메시지 — 에 담기면 거부된다(`E-LIT-ESCAPE`).
      같은 블록이나 더 안쪽에 선언된 actor 에게는 건넬 수 있고, 그 뒤로 그 actor 가 주는 값도 같은 수명을 받는다. ⓒ 임시를 이름에
      담는 것도 거부된다 — 나열을 `var` 에 묶어 ⓐ 로 쓴다. 흐름은 부름을 건너 따라간다: 부름의 결과는 그 op 몸에서
      결과로 흘러드는 입력의 것만 들고, 스칼라를 돌려주는 부름은 아무것도 들고 나가지 않는다(⟦§8⟧ 영역 탈출과 같은
      가름이다).

(7a-1) **이름 없는 구조체 값**(부름의 결과 · `lit`)은 그 문장 끝에 끝난다. 그 값의 배열 칸을 보는 값을 이름 · `return` · 바깥 자리에
      담으면 거부된다(`E-VIEW-TEMP`) — 문장이 끝나면 그 바이트는 다음에 만든 값의 것이다. 그 자리에서 읽기만 하는 것(`len` · `idx` 로
      수를 꺼내는 것)은 적합하다. 칸을 오래 보려면 구조체를 먼저 이름에 묶는다(`let b T … .` 뒤 `field b. <칸> .`).

(7b) `var` 에 묶은 나열은 **쓸 수 있는** 슬라이스다 — 칸은 `set idx buf. i. . v. .` 로 쓴다. 그 이름을 다른 저장소로
      다시 묶는 `set buf …` 은 거부된다(`E-ARRAY-SET`). 각 원소는 (6b) 의 폭 규칙을 따르고, 실행 중 원소는 원소
      타입과 맞아야 한다(`E-TYPE-SET` · `E-TYPE-WIDTH`).
      `idx` 와 `subslice` 를 거쳐 닿은 칸도 같은 저장소다 — `set idx subslice buf. a. b. . i. . v. .` 에서 `buf` 가 쓸 수
      있는 이름이 아니면 거부된다(`E-TYPE-MUT`).
      쓸 수 없는 슬라이스를 `mut slice` 이름에 다시 묶지 못한다 — `let w mut slice u32 g. .` 와
      `let w mut slice u32 subslice g. a. b. . .` 는 `g` 가 쓸 수 있는 이름이 아니면 거부된다(`E-TYPE-MUT`) — `mut slice` 인 `var` 에
      `set w. g. .` 로 다시 담는 것도 같다. 새 이름은
      같은 저장소를 가리키므로, 그것으로 쓰는 것은 `g` 에 쓰는 것이다. 뷰 `view_array <타입> g.` 도 베끼지 않으므로 같다 —
      그것을 `mut` 이름에 묶거나, `mut` 입력에 넘기거나, 그것을 거쳐 `set` · `copy` · `store` 하면 `g` 가 쓸 수 있는 이름이어야
      한다(`E-TYPE-MUT` · `E-TYPE-ARGMUT`). `copy` 와 `store` 의 받는 쪽이 `subslice` 일 때도 그렇다.
      `mut` 없는 슬라이스(또는 뷰) 타입의 `var` 는 다른 슬라이스로 다시 묶을 수 있지만 칸을 쓰는 이름이 아니다 — 그 이름으로 칸에
      쓰면 `E-TYPE-MUT` 이고, `mut`·`owned` 입력에 넘기면 `E-TYPE-ARGMUT` 이다(무엇을 담았든 — 읽기 입력도 문자열 리터럴도).

(7b-1) **내용 복사** — `copy <받는 쪽> <주는 쪽> .` 는 주는 쪽 슬라이스의 내용을 받는 쪽에 베낀다. 받는 쪽은 쓸 수 있어야
      하고(`E-TYPE-MUT`), 두 원소 타입이 같아야 하며(`E-TYPE-SET`), 두 길이가 같아야 한다 — 번역 시점에 다르다고 알면
      거부되고(`E-COPY-LEN`), 실행 중에 다르면 멈춘다. 같은 줄의 두 조각이 겹쳐도 옳게 베낀다(앞뒤가 겹치는 이동과 같다).
      받는 쪽에 쓰는 것이므로 매개변수에 베끼는 `fn` 은 순수하지 않다(`E-EFFECT-PURITY`).

(7b-2) **맞바꾸기** — `swap <슬라이스> <i> <j> .` 는 두 칸의 값을 맞바꾼다. 칸에 쓰는 것이므로 그 슬라이스는 쓸 수 있어야 한다
      (`E-TYPE-MUT` — `let` 나열 · 문자열 · `mut` 아닌 매개변수 · 번역 때 지은 배열은 쓸 수 없다).

(7c) 한 op 의 ⓐ·ⓒ 칸을 모두 더한 크기에는 처리기가 밝히는 한도가 있고, 넘으면 거부된다(`E-FRAME-SIZE` — 조용히
      힙으로 옮기지 않는다). 이 처리기의 한도는 운영체제가 있는 기계 65,536 바이트 · 운영체제가 없는 기계 4,096 바이트다.
      그런 칸을 가진 op 이 자기 자신에게 (다른 op 을 거쳐서라도) 닿을 수 있으면 거부된다(`E-FRAME-RECURSIVE`) — 재귀 깊이만큼
      틀이 곱해지는데 그 깊이는 번역 시점에 모르므로, 스택이 모자라지 않음을 보일 수 없다. 재귀 안의 나열은 할당기에서
      받는다((7d)). 부르는 관계를 따라 가장 깊은 길에서 동시에 살아 있는 ⓐ·ⓒ 칸의 합이 아래 예산을 넘으면 번역이
      거부된다(`E-STACK-BUDGET`) — 진입(아무도 부르지 않는 op)마다 잰다. 태스크로 도는 op(`spawn <op>` · `spawn send`
      의 처리기)은 그린스레드 예산으로 따로 잰다. 실행 중에는 한 호출
      사슬 위에 **동시에 살아 있는** ⓐ·ⓒ 칸과 (7c-1) 의 구조체 칸의 합에도 처리기가 밝히는 예산이 있어, 넘치게 할 op 에는 들어가지 않고
      **멈춘다** — 스택이 넘쳐 조용히 망가지지 않는다. 이 처리기의 예산은 운영체제가 있는 기계 4 MiB · 그린스레드 64 KiB ·
      운영체제가 없는 기계 16 KiB 이고, 모든 뒤끝이 같은 수로 세어 같은 자리에서 멈춘다.

(7c-1) **구조체 값의 자리는 그 op 의 틀이다.** 처리기는 op 마다 구조체 값 `lit` 과 구조체를 돌려받는 부름이 쓸 틀 칸의
      수를 번역 때 정한다 — 칸이 모자라는 자리의 값은 ⟦§8.1⟧ (3a) 의 풀에 산다. 칸의 몫(칸마다 8 바이트 · 배열 칸은 그 바이트)은 (7c) 의
      예산에 든다. 틀이 끝나면 그 값도 끝나고, 돌려주는 값은 부른 쪽의 자리로 **베껴진다**. 틀 칸에는 재귀가 거부되지 않는다 — 깊이만큼
      틀이 쌓이고, 실행 중 (7c) 의 예산이 멈춘다. 재귀하지 않는 길에서 구조체 값이 가장 깊은 길을 예산 너머로 밀면 번역이 거부된다
      (`E-STACK-BUDGET`). 참조를 받거나 만드는 op 은 남의 자리에 쓸 수 있으므로 틀 칸을 쓰지 않는다(그 값은 풀에 산다).

(7d) **할당기에서 받는 나열** — `var <이름> use <할당기> mut slice t lit array n t … else <문장>`(`lit slice` 도 같다)은
      그 할당기에 나열의 바이트 수를 청하고(`send <할당기> reserve <바이트>`), 받으면 그 바이트를 (6)~(6c) 대로 채워 이름에
      묶고, 못 받으면 `else` 로 간다(⟦§6.5.1⟧ (5)). 실패를 `option` 째 들고 가려면 타입을 통째로 적는다 —
      `let <이름> use <할당기> option mut slice t lit … .`. `else` 도 `option` 도 없거나, `lit vec` 이면 거부된다
      (`E-LIT-USING`). 바인딩 타입의 원소가 나열의 원소 타입과 다르면 거부된다(`E-BIND-ELSE`). 바이트는 할당기의 것이라 (7e) 가
      아니면 (7a) 의 선언 블록 수명을 받지 않고 할당기의 수명을 따른다: 할당기가 ⓐ 칸을 뒤받침으로 받았다면
      (`send <할당기> init buf`) 그 할당기가 주는 바이트도 그 칸의 수명을 받는다.
      구조체 값도 같은 철자로 할당기 바이트에 짓는다: `var <이름> use <할당기>. s lit s do … end . else <문장> .` 은
      `size_of s .` 바이트를 청해, 받으면 0 으로 채우고 s 의 배치를 얹은 뒤(⟦§8.7.2⟧ 의 `view` 와 같은 표현) 적은 칸을 쓴다.
      바인딩 타입은 s 여야 한다(`E-BIND-ELSE`). **수의 슬라이스 칸**은 할당기 바이트 안에 (주소, 길이) 두 낱말로 놓인다 —
      C 의 `struct { const T *p; size_t n; }` 와 같고, 자리는 8 바이트에 맞춘다. 이 배치는 할당기에 짓는 구조체에만 있다:
      그런 구조체를 남의 바이트에 `view` 로 얹거나 `size_of` 로 크기를 묻는 것은 여전히 거부된다(바이트가 주소가 되면 안 된다).
      슬라이스 칸에 준 값이 틀 안 자리를 보면 그 구조체도 그 자리의 수명을 받는다 — `keep` 으로 남겨도 그 자리보다 오래
      나르면 거부된다(`E-LIT-ESCAPE`). `owned` · actor · 능력 칸, 원소가 수가 아닌 슬라이스 칸, 배치가 없는 안쪽 구조체를
      가진 구조체는 짓지 않는다(`E-LIT-UNBUILT`) — 그 바이트는 칸과 함께 끝을 맺어야 하기 때문이다.

(7e) **블록 끝에 돌려준다** — 할당기가 `freeing_allocator` 를 갖추면(⟦§8.13⟧ (6)), (7d) 로 받은 바이트는 그 이름을 선언한 블록을
      나갈 때 할당기에 돌려준다(`send <할당기> release <받은 조각>`). 블록 끝에 닿을 때 · `return` · 그 블록 안의
      `break`·`continue` 모두 그렇다. 한 블록에서 여럿을 받았으면 선언의 거꾸로 돌려주고, 받지 못한 것(`else` 로 간 것)은
      돌려줄 것이 없다. `release` 의 답은 쓰지 않는다 — 돌려받을지는 할당기의 정책이다. 그래서 이 바이트는 (7a) 의 선언
      블록 수명을 받는다: 블록 밖으로 나르면 거부된다(`E-LIT-ESCAPE`). `freeing_allocator` 가 아닌 할당기의 바이트는
      할당기에 남는다. `panic` 으로 멈출 때는 돌려주지 않는다 — 멈춤은 그 op 을 복구 단위에 넘긴다.
      저자는 `drop <이름> .` 으로 더 일찍 돌려줄 수 있다. 그러면 블록 끝에서는 다시 돌려주지 않는다. `drop` 은 그 이름을
      선언한 블록에서만 받고(안쪽 블록이면 `E-OWN-JOIN`), 그 뒤로 이름을 쓰면 거부된다(`E-OWN-MOVED`).

(7f) **남긴다** — `var <이름> keep <할당기> … else <문장>` 은 (7e) 를 끈다: 블록을 나가도 돌려주지
      않으므로 바이트는 할당기의 수명을 따르고(⟦§6.2.6⟧ (7d)), 블록 밖으로 — `return` 으로도 — 나를 수 있다. 돌려주는 일은
      저자가 한다(`send <할당기> release <조각>`). 아니면 할당기가 끝날 때 한꺼번에 돌아간다. `keep <할당기>` 는
      `use <할당기>` 의 자리(이름 바로 뒤)에 서고, 나열이나 구조체 리터럴을 받는 바인딩에만 쓴다(`E-USING-FORM`).

(8) `let` 에 묶은 배열 나열은 그 바이트를 **보는 슬라이스**다. 길이는 나열이 정한다.

(9) 나열의 원소는 바이트 배치가 있는 구조체여도 된다(칸이 모두 크기 있는 수 — ⟦§8.7.2⟧ 의 `view` 가 설 수 있는 구조체).
      원소는 준 값의 사본이고, 나열은 그 바이트 위에 `view_array` 와 같은 보기를 얹은 `slice s` 다. 원소의 칸은
      `set field <나열>. <자리> <칸> . v. .` 로 쓴다. 자리 · 수명 · `_` · 칸 골라 채우기 · 할당기 절은 수 원소와 같다. 원소 자리의
      값이 수이거나 참거짓이면 `E-TYPE-FIELD`, 다른 구조체이면 `E-TYPE-STRUCT` 로 거부된다. 이 처리기가 아직 짓지 않은
      나열 — 바이트 배치가 없는 구조체 · 칸이 구조체인 구조체 · 줄을 골라 채우기(`do … end`) — 은 무엇이 아직인지 말하며
      거부된다(`E-LIT-UNBUILT`). 구조체 안의 배열 칸은 ⟦§6.2.7⟧ (1a) 가 정한다.

(9-1) 칸이 크기 있는 수 · `bool` 과 **수의 슬라이스**뿐인 구조체도 나열의 원소가 된다. 원소 안에서 슬라이스 칸은 (가리키는 자리,
      길이) 두 낱말로 놓인다 — 할당기 바이트에 지은 구조체((7d))와 같은 배치다. 칸은 실행할 때 쓰므로 그런 나열은 ⓐ 의 틀 안 자리에
      선다. 같은 원소를 받는 `slice s` 입력과 배열 결과 `output r array n s .` 도 이 배치다. 슬라이스 칸은 남의 바이트를 가리킬 뿐이라,
      원소를 베껴도 가리키는 바이트는 베끼지 않는다.

(9a) **줄의 나열** — 원소가 고정 길이 배열 `(array m t)` 인 나열 `lit slice array m t <줄>… .` 의 타입은
      `slice array m t` 이다. 다른 슬라이스 나열처럼((6)) 줄의 수를 적지 않고 `_` 가 없다((6a)) — 0 인 줄은 `lit array m t _ .` 로
      적는다. 줄 수를 적은 `lit array n array m t <줄>… [_] .` 는 배열 안의 배열의 값이다((1d)). 이미 있는 바이트 위에는 `view_array array m t b.` 로 같은 타입의 줄 보기를 얹는다(⟦§8.7⟧ (7a)). `len` 은 줄 수이고, `idx g. r. .` 는 줄 r 의 바이트를 **보는** `slice t`(길이 m, 복사 없음)다 —
      바깥이 `mut` 이면 그 줄의 칸도 쓸 수 있다. 줄 값은 칸마다 베껴지고, 줄 리터럴의 모양이 `array m t` 과 다르면
      거부된다(`E-LIT-COUNT`). 한 줄을 통째로 바꾸는 `set idx g. r. . <줄> .` 은 없다(`E-TYPE-SET`) — 칸을 쓰거나 `copy` 로
      베낀다. 틀 안 나열의 줄(과 구조체 원소)은 그 틀의 바이트를 보므로 블록 밖으로 나르면 `E-LIT-ESCAPE` 다.

```lowent 예제: 원소 나열 리터럴
module ex_list_literal .

fn total input xs slice u32 . output u64 . do
  var s u64 0 .
  for x xs. do
    set s. add s. widen u64 x. . . .
  end .
  return s. .
end .

rem 배열 나열은 제 점으로 닫힌다 — 문장의 끝이면 점이 둘이다.
export fn f output u64 . do
  let t lit array 4 u32 10 20 30 _ . .
  return add total t. . total lit slice u32 1 2 . . . .
end .
```

```lowent 예제: var 배열을 반복으로 채운다
module ex_frame_list .

export fn squares input n usize . output u64 . do
  var buf lit array 8 u64 _ . .
  var i usize 0 .
  while lt i. 8 . do
    set idx buf. i. . cast u64 mul i. i. . . .
    set i. add i. 1 . .
  end .
  guard lt n. 8 . else return 0 . .
  return idx buf. n. . .
end .
```

```lowent 예제: 칸을 골라 채운다
module ex_cell_fill .

export fn pick input a u64 . input i usize . output u64 . do
  let t lit array 6 u64 do 0 100 . 5 mul a. 2 . . _ 1 . end . .
  guard lt i. 6 . else return 0 . .
  return idx t. i. . .
end .
```

```lowent-거부: 칸 번호를 두 번 적었다 · E-LIT-INDEX
module ex_cell_twice .

export fn f output u64 . do
  let t lit array 4 u8 do 1 1 . 1 2 . _ 0 . end . .
  return len t. . .
end .
```

```lowent-거부: 블록 안의 var 배열을 돌려준다 · E-LIT-ESCAPE
module ex_frame_escape .

export fn f output slice u8 . do
  var b lit array 2 u8 1 2 . .
  return b. .
end .
```

```lowent-거부: 원소가 길이보다 적은데 끝에 _ 가 없다 · E-LIT-COUNT
module ex_list_short .

export fn f output u64 . do
  let t lit array 4 u8 1 2 3 . .
  return len t. . .
end .
```

> [!산문]
> 포인터만 있는 언어에서는 *"이 포인터가 가리키는 곳에 몇 개가 있는가"* 를 사람이 따로
> 알고 있어야 한다. 그 지식은 소스에 안 적혀 있어서 틀리기 쉽고, 틀리면 남의 메모리를
> 읽는다. 슬라이스는 그 지식을 **값 안에 넣어** 그 문제를 없앤다.

## 6.2.6.1 여러 차원의 줄 — `matrix`

(1) `matrix k d1 … dk t` 는 타입 `t` 의 값이 `d1 × … × dk` 개 놓인, 차원이 `k` 개인 줄이다. 차원 수와 크기는 타입의
      일부이며 번역 시점에 정해진다. 차원 수나 크기가 하나라도 다르면 다른 타입이다 — `matrix 2 3 4 u32` 는
      `matrix 2 4 3 u32` 과도, `array 12 u32` 와도 다르다.

(1a) 차원 수를 먼저, 크기를 차원 수만큼 그다음에, 원소 타입을 맨 뒤에 적는다(⟦§6.2.6⟧ (1a) 와 같은 차례). 차원 수는
      2 이상 8 이하이고 크기는 1 이상이며, 모두 꾸밈 없는 십진 리터럴이다(op 의 입력에서는 크기가 번역 시점 값 입력의 이름일 수 있다 — (3a)).
      옛 차례(`matrix t k d…` — 원소 타입이 먼저)는 거부된다(`E-TYPE-ORDER`). 원소 수(크기들의 곱)는 2^32 를 넘지 못한다. 원소 타입에 `matrix` 나 `array` 를
      적지 못한다. 어기면 거부된다(`E-MATRIX-TYPE`).

> [!참고]
> 차원 수를 먼저 적으므로 크기가 어디서 끝나는지 글자만으로 안다(크기는 입력의 이름일 수도 있다). 뒤에 원소가 나열되어도(`lit matrix 2 2 3 u32 1 2 3 4 5 6 .`)
> 어디까지가 크기이고 어디부터가 원소인지 글자만으로 갈린다.

(2) **배치.** 원소는 한 덩어리로 이어 놓으며 줄 우선이다 — 마지막 색인이 가장 빨리 돈다. 크기와 정렬은
      `array n t`(`n` 은 크기들의 곱)과 같고, 덧붙는 머리는 없다.

> [!참고]
> 이 배치는 C 의 `t a[d1]…[dk]` 와 같다. `flat m. .` 을 `slice t` 입력을 가진 `extern` op 에 넘기면 C 는 포인터와 원소 수를
> 받고, 그 포인터를 `t (*)[d2]…[dk]` 로 읽어 같은 칸을 가리킨다.

(3) `matrix` 타입은 **이름을 짓는 자리**에 적는다 — `let` · `var` 의 타입, op 의 `input` 과 `output`, 트레이트 서명의 `input`, 구조체의 칸. 다른
      타입의 원소, 타입 인자, 별칭의 자리에는 적지 못한다(`E-MATRIX-USE`).

(3a) op 의 `input` 에 한하여, 크기 자리에 그 op 의 번역 시점 값 입력의 이름을 적을 수 있다 —
      `input comptime r u64 . input comptime c u64 . input m matrix 2 r c u32 .`. 부르는 쪽은 그 입력에 수를 적고
      (`sum 3 4 a. .`), 인자의 모양은 그 수로 읽은 모양과 같아야 한다(`E-MATRIX-SHAPE`). `let` · `var` · `output` · 구조체의
      칸과 `lit matrix` 의 크기는 수여야 한다(`E-MATRIX-TYPE`).

(3b) 부르는 쪽은 (3a) 의 크기 입력을 **모두 빼고** 부를 수 있다 — 그러면 그 수는 `matrix` 인자의 모양에서 읽는다(`sum a. .` 는
      `a` 가 `matrix 2 3 4 u32` 이면 `sum 3 4 a. .` 이다). 같은 이름이 여러 입력의 크기에 쓰이면 앞의 입력에서 읽고, 나머지 입력의 모양은
      (3a) 와 같이 그 수로 견준다. 몇은 적고 몇은 빼는 것은 이 꼴이 아니다 — 어느 자리가 빠졌는지 글자로 갈리지 않으므로 인자 수가 맞지
      않는 호출로 거부된다. 타입 입력과 크기로 쓰이지 않는 값 입력은 언제나 적는다(⟦§6.8⟧ (3)).

> [!참고]
> 크기를 이름으로 받는 입력에는 길이의 진입 계약이 붙지 않는다. 그 자리에 올 수 있는 것은 부르는 쪽에서 모양을 견준
> `matrix` 뿐이고, 원소를 읽고 쓰는 것은 (5) 의 검사를 그대로 받는다.

(4) **값.** `lit matrix k d1 … dk t <원소>… .` 는 원소를 줄 우선 차례로 나열한다. 원소 수는 크기들의 곱과 같아야 하며,
      모자라면 끝에 `_` 를 적어 나머지를 0 으로 채운다. 바인딩에 타입과 리터럴을 함께 적으면 둘의 모양이 같아야
      한다. 어기면 거부된다(`E-MATRIX-SHAPE`). 구조체 리터럴에서 `matrix` 칸의 값은 그 칸과 같은 모양의
      `lit matrix` 다.

(5) **읽기와 쓰기.** `idx m. i1 … ik .` 는 색인을 차원마다 하나씩 받는다. 색인 수가 차원 수와 다르면 거부된다
      (`E-MATRIX-INDEX`) — 색인을 덜 준 `idx` 가 줄을 뜻하지는 아니한다(줄은 (7a) 의 `row` 다). 색인은 저마다 **제 차원의 크기**로 검사한다: 어느
      하나라도 제 크기 이상이면 실행이 멈춘다. 색인 식은 적힌 차례로 한 번씩 계산한다.
      `set idx m. i1 … ik . v. .` 는 그 칸에 쓰며, `m` 은 쓸 수 있는 이름이어야 한다(`E-TYPE-MUT`).

(6) `dim m. j .` 는 차원 `j` 의 크기다(0 부터 센다). `j` 는 차원 수보다 작은 꾸밈 없는 십진 리터럴이어야 한다
      (`E-MATRIX-INDEX`). 그 값은 번역 시점의 상수다.

(7) `flat m. .` 는 같은 원소를 한 줄로 본 `slice t` 다. 복사하지 아니하며, 길이는 원소 수다.

(7a) `row m. i1 … i(k−1) .` 는 마지막 차원 하나를 남긴 **줄**이다 — 색인은 마지막을 뺀 차원마다 하나씩이고, 값은 그 줄의
      원소를 보는 `slice t` 다. 복사하지 아니하며 길이는 마지막 차원의 크기다. 색인 수가 다르면 거부되고(`E-MATRIX-INDEX`),
      색인은 (5) 와 같이 저마다 제 차원의 크기로 검사한다. `m` 이 쓸 수 있는 이름이면 그 줄을 `mut slice t` 이름에 묶어
      쓸 수 있고, 아니면 그렇게 묶지 못한다(`E-TYPE-MUT` · `let` 으로 묶은 구조체의 칸이면 `E-IMMUTABLE`).

(7c) `face m. i1 … ij .`(1 ≤ j ≤ k − 2)는 앞의 j 차원을 정한 **면** — 남은 k − j 차원(둘 이상)의 `matrix` 다. 크기는 남은 차원의
      크기 그대로이고, 원소는 `m` 의 것을 본다(복사하지 아니한다). 색인은 (5) 와 같이 저마다 제 차원의 크기로 검사하며, 색인 수가 그
      범위 밖이면 거부된다(`E-MATRIX-INDEX` — 하나만 남기는 것은 `row` 다). 면은 그 모양의 `matrix` 가 서는 자리((9))에 선다 — `idx` ·
      `row` · `dim` · `flat` · `face` 의 첫 인자, 같은 모양의 입력을 가진 op 의 인자. 이름에 묶을 때는 모양을 적어 `let` 으로 묶고
      (`let p matrix 2 3 4 u32 face c. 1 . .`), 그 이름으로 쓰려면 `mut matrix` 로 묶는다 — `m` 이 쓸 수 있는 이름일 때만(`E-TYPE-MUT`).
      면은 빌린 것이다: `var` 로 묶지 못하고, op 의 `return` 으로 내보내지 못한다(`E-MATRIX-USE`). 모양이 다른 이름에 묶으면
      `E-MATRIX-SHAPE`.

(7b) (5) · (6) · (7) · (7a) 의 `m` 자리에는 `matrix` 로 적힌 이름뿐 아니라 `matrix` 칸을 가리키는 `field x. g .` 도 선다 —
      `idx field b. g . r. c. .`.

(8) `len m. .` 과 `for x m. do … end .` 는 거부된다(`E-MATRIX-USE`). 차원 하나의 크기는 `dim` 으로, 모든 원소를 도는
      것은 `for x flat m. . do … end .` 로 적는다.

(9) `matrix` 이름을 통째로 적을 수 있는 자리는 `idx` · `row` · `dim` · `flat` · `face` 의 첫 인자, 같은 모양의 입력을 가진 op 의 인자(`method` · `dyn` 으로 부른 것도),
      같은 모양의 결과를 가진 op 의 `return` 이다. 그 밖의 자리는 거부된다(`E-MATRIX-USE`). 인자와 입력, 바인딩의
      타입과 부른 op 의 결과는 차원 수와 크기가 모두 같아야 한다(`E-MATRIX-SHAPE`).

(9a) 결과가 `matrix` 인 op 의 호출은 두 자리에만 놓인다 — 같은 모양의 `matrix` 이름을 짓는 바인딩의 값, 같은 모양의
      결과를 가진 op 의 `return` 의 값. 결과가 `matrix` 인 op 의 `return` 은 그 모양의 `matrix` 이름이나 그 모양을 내는
      op 의 호출을 준다. `array` 이름에 묶거나 `array` 를 내는 op 에서 돌려주는 것을 포함하여, 어기면 거부된다
      (`E-MATRIX-SHAPE`).

(10) 이 타입은 **자리**만 정한다. 행렬의 곱 같은 셈은 정하지 아니한다.

```lowent 예제: 3 줄 4 칸의 표를 채우고 한 줄을 더한다
module ex_matrix .

fn table output t matrix 2 3 4 u32 .
do
  repeat r usize dim t. 0 . do
    repeat c usize dim t. 1 . do
      set idx t. r. c. . cast u32 add mul r. 10 . c. . . .
    end .
  end .
  return t. .
end .

export fn row_sum input r usize . output u64 .
  requires lt r. 3 . .
do
  let t matrix 2 3 4 u32 table . .
  var s u64 0 .
  repeat c usize dim t. 1 . do
    set s. add s. widen u64 idx t. r. c. . . . .
  end .
  return s. .
end .
```

```lowent 예제: 구조체의 칸인 표, 줄 하나, 어떤 크기든 받는 op
module ex_matrix_more .

struct board do
  id u64 .
  g matrix 2 3 4 u32 .
end .

fn sum input comptime r usize . input comptime c usize . input m matrix 2 r c u32 . output u64 .
do
  var t u64 0 .
  repeat i usize dim m. 0 . do
    for x row m. i. . do set t. add t. widen u64 x. . . . end .
  end .
  return t. .
end .

export fn total output u64 .
do
  var b lit board do id 1 . g lit matrix 2 3 4 u32 1 2 3 4 5 6 7 8 9 10 11 12 . . end . .
  set idx field b. g . 0 0 . 100 .
  let small lit matrix 2 2 2 u32 1 2 3 4 . .
  return add widen u64 idx field b. g . 0 0 . . sum 2 2 small. . . .
end .
```

```lowent 예제: 면 보기와 크기를 적지 않은 호출 · 결과: f(0) = 138 · f(1) = 1222
module ex_matrix_face .

fn sum input comptime r usize . input comptime c usize . input m matrix 2 r c u32 . output u64 . do
  var t u64 0 .
  repeat i usize dim m. 0 . do
    for x row m. i. . do set t. add t. widen u64 x. . . . end .
  end .
  return t. .
end .

export fn f input k usize . output u64 . do
  var c lit matrix 3 2 3 4 u32 _ . .
  repeat a usize 2 do
    repeat b usize 3 do
      repeat d usize 4 do
        set idx c. a. b. d. . cast u32 add add mul a. 100 . mul b. 10 . . d. . . .
      end .
    end .
  end .
  let w mut matrix 2 3 4 u32 face c. 1 . .
  set idx w. 2 3 . 7 .
  let p matrix 2 3 4 u32 face c. k. . .
  return sum p. . .
end .
```

```lowent-거부: 면은 빌린 것이라 op 밖으로 내보내지 못한다 · E-MATRIX-USE
module ex_matrix_face_out .

fn first input c matrix 3 2 3 4 u32 . output matrix 2 3 4 u32 . do
  return face c. 0 . .
end .
```

```lowent-거부: 차원은 둘인데 색인을 하나만 주었다 · E-MATRIX-INDEX
module ex_matrix_row .

export fn f output u64 . do
  let m lit matrix 2 2 3 u32 1 2 3 4 5 6 . .
  return widen u64 idx m. 1 . . .
end .
```

```lowent-거부: 3 줄 4 칸을 받는 op 에 4 줄 3 칸을 넘긴다 · E-MATRIX-SHAPE
module ex_matrix_shape .

fn first input m matrix 2 3 4 u32 . output u32 . do
  return idx m. 0 0 . .
end .

export fn f output u32 . do
  let m lit matrix 2 4 3 u32 _ . .
  return first m. . .
end .
```

## 6.2.7 묶음 — struct 와 enum

(1) `struct` 는 이름 붙은 칸의 모음이다. 각 칸은 자기 타입을 갖는다.

(1a) **배열 칸** — 칸의 타입이 `array n t` 이면 그 칸은 원소 `n` 개의 바이트를 **레코드 안에** 가진다(길이가 타입에
      있으므로 자리가 정해진다). `t` 는 크기 있는 수나 `bool` 이다 — 구조체나 배열을 원소로 가진 칸은 이 처리기가 아직
      짓지 않았다(`E-LIT-UNBUILT`). 한 구조체의 배열 칸 바이트 합에는 틀과 같은 한도가 있다(`E-FRAME-SIZE`, ⟦§6.2.6⟧ (7c)).
      `field r. body .` 는 그 바이트를 보는 슬라이스이고, `set idx field r. body . i. . v. .` 가 레코드의 원소를 쓴다. 칸에 주는
      나열 리터럴은 칸과 원소 타입·길이가 같아야 한다(`E-TYPE-FIELD`). 바이트 배치(`view` · `encode` · `size_of` · C 쪽
      레이아웃)에서 배열 칸은 C 와 같이 **구조체 바이트 안에 그대로** 놓인다 — 크기는 `n × |t|`, 정렬은 `t` 의 것이다
      (`len u8 . body array 4 u8 . tail u16 .` 은 8 바이트 — `len` 은 0 번째 · `body` 는 1 번째 · `tail` 은 6 번째 바이트부터). 뷰의 배열 칸은 그 바이트를 보는
      슬라이스이고, 칸에 쓰면 그 자리에 베낀다.

(2) `enum` 은 여럿 중 하나다. 각 갈래는 이름을 가지며, 값을 함께 지닐 수 있다.

(2a) 갈래는 **하나마다 `.` 으로 닫는다.** 개행은 닫개가 아니므로, 점 없이 줄마다 적은 갈래는 한 갈래로
      이어지며 거부된다(`E-ENUM-DOT`). 갈래가 지니는 값은 `<칸 이름> <타입>` 짝으로 적는다 — 짝이 맞지
      않으면 거부된다(`E-ENUM-FIELD`).

(2b) 열거 값은 수가 아니다 — 갈래의 번호를 수로 쓰려면 `cast` 로 적는다(⟦§6.2.16⟧ (5)).

(2c) **갈래마다 번호가 있다.** 첫 갈래는 1 이고, 다음 갈래는 앞 갈래의 번호에 1 을 더한 것이다. 갈래 이름 뒤에 정수를 적으면
      (`ga 11 .`) 그 갈래의 번호가 되고, 다음 갈래는 거기서 이어 센다. 번호는 선언된 차례대로 **올라야** 한다 — 앞 갈래의 번호보다
      크지 않은 번호는 거부된다(`E-ENUM-NUMBER`). 번호는 값을 지닌 갈래가 없는 열거에만 적는다(`E-ENUM-NUMBER`). 0 은 첫 갈래의
      번호가 아니다 — 번호를 적지 않은 열거에서 0 은 어느 갈래도 아니다.

```lowent 예제: 갈래에 번호를 적는다 · 결과: total() = 226
module ex_enum_numbers .

enum hangul do
  ga 11 .
  na .
  da 101 .
  ra .
end .

fn n input h hangul . output u32 . do
  return cast u32 h. . .
end .

rem 11 + 12 + 101 + 102
fn total output u32 . do
  return add add n ga. . n na. . . add n da. . n ra. . . . .
end .
```

```lowent-거부: 번호가 오르지 않는다 · E-ENUM-NUMBER
module ex_enum_number_falls .

enum level do
  low 5 .
  mid .
  high 6 .
end .
```

(2d) **열거의 폭.** 갈래에 값을 지니지 않은 열거는 블록 안에 `layout <폭> .` 한 줄을 둘 수 있다. 폭은 `u8` · `u16` · `u32` ·
      `u64` 가운데 하나이고, 그 열거가 바이트 배치(⟦§6.2.13⟧)에 들어갈 때 차지하는 바이트 수다 — 바이트에는 갈래의 **번호**(2c)가
      든다. 이 줄은 갈래가 아니다. 폭을 적지 않은 열거에는 바이트 배치가 없다. 다음은 거부된다(`E-ENUM-LAYOUT`): 넷 밖의 폭,
      어느 갈래의 번호가 폭에 들어가지 않는 것, 값을 지닌 갈래가 있는 열거, `layout` 줄이 둘인 것.
      ☞ 폭을 저절로 고르지 않는 까닭: 갈래 하나를 더하는 일이 선이나 파일 너머의 배치를 말없이 바꾸면 안 된다.

```lowent 예제: 폭을 적은 열거는 한 바이트에 번호로 놓인다 · 결과: kind_of([7,0,3]) = 2 · kind_of([2,0,3]) = 0
module ex_enum_layout .

enum kind do
  layout u8 .
  ping .
  data 7 .
  close .
end .

struct hdr do
  layout packed .
  k kind .
  len u16 big .
end .

fn kind_of input b slice u8 . output u8 . do
  let o option view hdr try_view hdr b. . .
  guard is_some o. . else return 0 . .   rem 2 는 어느 갈래의 번호도 아니다
  let h view hdr some_value o. . .
  match field h. k . do
    case ping do return 1 . end .
    case data do return 2 . end .
    case close do return 3 . end .
  end .
end .
```

```lowent-거부: 번호가 폭에 들어가지 않는다 · E-ENUM-LAYOUT
module ex_enum_layout_fit .

enum code do
  layout u8 .
  ok .
  far 300 .
end .
```

(3) struct 는 **자기 자신을 칸으로 가질 수 없다.** 직접이든 다른 타입을 거쳐서든 순환하면
      번역이 거부된다.
      (`E-STRUCT-CYCLE`). 크기가 정해지지 아니하기 때문이다.

(3a) 참조를 거쳐 자기를 가리키면 크기는 정해진다. 다만 그 참조가 **누가 관리하는지
      알 수 없는 것**이면 거부된다(`E-STRUCT-REF-UNMANAGED`) — 크기가 있다고 수명이
      선 것은 아니다.

(3b) 칸의 타입이 꼭 `option (owned <그 struct>)` 이면 (3) 의 순환으로 보지 아니한다. 그 칸은 값이 아니라 얼로케이터 바이트에
      지은 다른 마디를 가리키는 **주소 한 칸**이고(비어 있으면 `none`), 그래서 크기가 정해진다. 이런 struct 를 스스로를 품는
      마디라 하며, 짓고 돌려주는 규칙은 ⟦§8.5⟧ (10)–(13) 이 정한다. `option` 없는 `owned <자기>` 와, 다른 struct 를 거쳐
      돌아오는 소유 순환은 여전히 (3) 에 걸린다.

```lowent 예제: struct 와 enum
module ex_shape .

struct point do
  x u32 .
  y u32 .
end .

enum color do
  red .
  green .
end .
```

(4) struct 값은 `lit` 로 만든다. 만들 때 **모든 칸을 채워야** 한다. 마지막 줄의 `_ <값> .` 은 적지 않은 칸 모두에 그 값을
      넣는다(`lit pt do y a. . _ 0 . end .`) — 값은 이름이나 리터럴 하나이고(`E-LIT-INDEX`), 그 값이 들어갈 수 없는 칸이 남으면
      그 칸 이름을 대며 거부되며(`E-TYPE-FIELD`), 채울 칸이 없으면 거부된다(`E-LIT-COUNT`).

(4a) **struct 는 값이다.** 만들거나 베낄 때(`var q point p. .`) 배열 칸의 바이트와, 칸에 든 다른 struct 값까지
      함께 베껴진다 — 베낀 쪽을 고쳐도 원본은 바뀌지 아니한다. actor 인스턴스(정체가 있는 것)와 `owned` 칸을 가진
      struct 는 베끼지 않고 같은 것을 가리킨다.

(4b) **칸에 쓰는 것은 그 레코드에 쓰는 것이다.** `set field r. x . v. .` 와 배열 칸의 원소 쓰기는 `r` 이 쓸 수 있는
      자리일 때만 받는다: `var` 이거나 `mut` 매개변수다. `let` 으로 묶은 레코드에 쓰면 거부된다(`E-IMMUTABLE`) —
      배열 칸을 쓸 수 있는 슬라이스(`mut slice`)로 꺼내는 것도 같다. 값으로 받은 매개변수의 칸에 쓰면 그 op 의 **지역
      복사**에 쓴다 — 부른 쪽의 레코드는 바뀌지 아니한다(⟦§6.5.1⟧ (2a)).

(5) 칸을 읽을 때는 `field <값> <칸 이름>` 을 쓴다. 값 뒤에 점과 칸 이름을 붙이는 모양은 없다
      (`E-FIELD-GLUED`) — 점은 모듈 한정·갈래 이름에 이미 쓰인다.

```lowent 예제: struct 를 만들고 읽는다
module ex_make .

struct point do
  x u32 .
  y u32 .
end .

export fn origin output point .
do
  return lit point do x 0 . y 0 . end . .
end .

export fn get_x input p point . output u32 .
do
  return field p. x . .
end .
```

```lowent 예제: 배열 칸을 가진 struct 를 베낀다
module ex_struct_array .

struct pkt do
  len u8 .
  body array 4 u8 .
end .

export fn copy_keeps input a u8 . output u64 . do
  var p lit pkt do len 2 . body lit array 4 u8 1 a. _ . . end . .
  var q pkt p. .
  set idx field q. body . 0 . 100 .
  return add widen u64 idx field p. body . 0 . . widen u64 idx field q. body . 0 . . . .
end .
```

```lowent-거부: let 으로 묶은 레코드의 배열 칸에 쓴다 · E-IMMUTABLE
module ex_struct_array_let .

struct pkt do
  body array 4 u8 .
end .

export fn f output u64 . do
  let p lit pkt do body lit array 4 u8 _ . . end . .
  set idx field p. body . 0 . 1 .
  return 0 .
end .
```

```lowent-거부: 갈래를 점으로 닫지 않았다 · E-ENUM-DOT
module ex_enum_dot .

enum color do
  red
  green
end .
```

> [!참고]
> 순환을 금지하는 이유는 크기 때문이다. 자기를 품는 struct 는 크기가 무한해진다.
> 나무 같은 자료 구조가 필요하면 **번호(색인)** 로 잇는다 — 그러면 크기가 정해지고,
> 경계 검사가 그대로 성립한다.

## 6.2.8 답을 담는 타입 — result 와 option

(1) `result t e` 는 성공한 값(`t`) 또는 오류(`e`) 중 하나를 담는다.

(2) `option t` 는 값이 있거나 없음을 담는다.

(3) 이 두 타입의 값은 **꺼내기 전에 어느 쪽인지 확인해야 한다.**

(3a) 꺼내는 연산은 **부분 연산**이다 — 확인하지 않고 꺼내는 것 자체는 번역이 거부하지
      아니하며, 실행 중에 없는 쪽을 꺼내면 **트랩한다**. 곧 확인은 번역이 대신해 주는 것이
      아니라 저자가 하는 것이다.

(3b) 담긴 값의 타입은 그 타입의 일부다. `option usize` 와 `option u64`, `result u32 e` 와 `result u64 e` 는 서로 다른
      타입이며, 한쪽을 다른 쪽의 자리에 대면 번역이 거부된다(`E-TYPE-NOMINAL` · `E-TYPE-WIDTH` · `E-TYPE-SIGN`). 꺼낸 값
      (`some_value` · `ok_value`)의 타입은 담긴 값의 타입이다. `some` · `ok` 가 리터럴을 감쌀 때는 받는 자리의 타입을 따른다.

(3c) `result` · `option` 의 값은 셈이나 견줌(`eq` · `lt` …)의 피연산자가 아니다(`E-TYPE-KIND`). 무엇을 묻는지 적는다 — `is_some` ·
      `is_ok` · `value_or`.

```lowent 예제: result 로 실패를 돌려준다
module ex_result .

enum err do
  too_small .
end .

rem 2 보다 작으면 반으로 나눌 수 없다고 알린다.
export fn half input n u32 . output result u32 err .
  errors too_small lt n. 2 . .
do
  guard ge n. 2 . else return error too_small . . .
  return ok div n. 2 . . .
end .
```

> [!산문]
> 실패를 나타내려고 −1 이나 널 포인터 같은 **특별한 값**을 쓰는 관습이 있다. 그러면
> *"이 −1 은 오류인가 그냥 −1 인가"* 를 소스만 보고는 알 수 없다. `result` 와 `option` 은
> 그 물음을 타입으로 옮겨서, 처리기가 대신 물어보게 만든다.

(4) 만드는 쪽은 `ok`(성공) `error`(오류) `some`(값이 있음) `none`(값이 없음) 으로 값을
      싼다.

(5) 받는 쪽은 먼저 어느 쪽인지 묻는다 — `is_error`(오류인가) `is_some`(값이 있는가).
      그 다음 꺼낸다 — `ok_value`(성공 값) `error_value`(오류) `some_value`(있는 값).

```도해: 싸고 · 묻고 · 꺼낸다
 ok v  | error e  ──▶ is_error r ── false ──▶ ok_value r    = v
                                 └─ true ──▶ error_value r = e
 some v | none    ──▶ is_some o  ── true  ──▶ some_value o  = v
                                 └─ false ─▶ some_value o  → trap
```

(6) `value_or` 는 값이 있으면 그 값을, 없으면 대신 줄 값을 낸다. 묻고 꺼내는 두 걸음을
      한 걸음으로 줄인다.

(7) `try` 는 `result` 를 받아 성공하면 값을 꺼내고 실패하면 그 오류를 **그대로 위로
      넘긴다**(⟦§6.5.7⟧).

(8) `result` 를 받고 **아무도 그것을 보지 아니하면** 처리기는 알린다
      (`W-RESULT-DISCARD`). 실패를 값으로 돌려준다는 설계는 받는 쪽이 그 값을 **볼 때만**
      지켜진다. 보지 않는 모양은 둘이다 --- op 을 **문장으로** 불러 값을 이름조차 없이
      버리는 것, 그리고 이름에 **담아 두고 한 번도 읽지 아니하는** 것.

(8a) 실패를 **일부러 넘기는** 자리는 `drop <이름> .` 으로 적는다. 그러면 알리지 아니한다.
      실패로 할 일이 정말 없는 자리가 있다 --- 오류 경로에서 자원을 닫고 나가는 자리가
      그렇다. `drop` 은 이미 «나는 이것을 여기서 끝낸다» 를 뜻하므로, 그 자리에 새 낱말을
      두지 아니한다.

> [!산문]
> 왜 거절이 아니라 알림인가. 실패를 무시하는 것이 **언제나** 잘못은 아니다 --- 잘못은
> **말없이** 무시하는 것이다. 그래서 이 조항이 요구하는 것은 «무시하지 말라» 가 아니라
> «무시한다고 적어라» 이고, 적어 두면 읽는 사람이 그것을 **저자의 판단**으로 읽는다.
> 적히지 않은 것은 판단인지 실수인지 아무도 모른다.

```lowent 예제: 확인하지 않고 꺼내면 실행 중에 멈춘다 · 결과: raw(2) = 20 · raw(7) → E-VM-NONE (트랩)
module ex_partial .

fn mk input k u8 . output option u8 .
do
  guard lt k. 3 . else return none . .
  return some mul k. 10 . . .
end .

rem 확인 없이 바로 꺼낸다 — 번역은 통과한다.
fn raw input k u8 . output u8 .
do
  return some_value mk k. . . .
end .
```

> [!산문]
> `raw(2)` 는 20 을 낸다. `raw(7)` 은 값이 없는데 꺼내므로 **멈춘다** — 조용히 0 을 내지
> 아니한다. 번역이 이것을 미리 막지 않는 까닭은, 어느 길에서 값이 있는지는 **저자가 아는
> 것**이고 처리기가 언제나 알 수는 없기 때문이다. 대신 틀렸을 때 **조용하지 않다.**

```lowent 예제: option — 만드는 쪽과 받는 쪽 · 결과: use_ask(2) = 20 · use_ask(7) = 255 · use_or(2) = 20 · use_or(7) = 99
module ex_option .

rem 만드는 쪽 — 값이 있으면 some, 없으면 none.
fn lookup input k u8 . output option u8 .
do
  guard lt k. 3 . else return none . .
  return some mul k. 10 . . .
end .

rem 받는 쪽 ① — 묻고 꺼낸다.
fn use_ask input k u8 . output u8 .
do
  let r option u8 lookup k. . .
  guard is_some r. . else return 255 . .
  return some_value r. . .
end .

rem 받는 쪽 ② — 없으면 대신 쓸 값을 준다.
fn use_or input k u8 . output u8 .
do
  return value_or lookup k. . 99 . .
end .
```

> [!산문]
> `output option u8 .` 의 점은 하나다 — `option` 은 타입을 **하나** 받으므로 그 인자 수에서 끝나고,
> 점은 `output` 절을 닫는다. 타입마다 점을 겹쳐 적던 옛 모양(`option u8 . .`)은 거부된다(⟦§6.1.6⟧ (2e)).

```lowent 예제: result — 묻고 꺼내기, 그리고 `try` 로 넘기기 · 결과: use_ask(100) = 50 · use_ask(250) = 0 · use_try(100) = ok 51
module ex_result_use .

enum io_error do
  too_big .
end .

rem 만드는 쪽 — 언제 실패하는지 계약으로 적는다.
fn halve input a u8 . output result u8 io_error .
  errors too_big gt a. 200 . .
do
  guard le a. 200 . else return error too_big . . .
  return ok div a. 2 . . .
end .

rem 받는 쪽 ① — 묻고 꺼낸다.
fn use_ask input a u8 . output u8 .
do
  let r result u8 io_error halve a. . .
  guard not is_error r. . . else return 0 . .
  return ok_value r. . .
end .

rem 받는 쪽 ② — try 는 실패를 그대로 위로 넘긴다.
fn use_try input a u8 . output result u8 io_error .
  errors too_big gt a. 200 . .
do
  let v u8 try halve a. . . .
  return ok add v. 1 . . .
end .
```

> [!산문]
> `use_try` 가 `errors` 를 자기도 적은 것에 주의한다. `try` 로 실패를 넘기려면
> **자기도 그 오류를 돌려줄 수 있어야** 하고, 그것을 계약에 적어야 한다. 실패가 조용히
> 사라지는 길이 없다.

## 6.2.9 이름 붙인 타입

(1) `type` 은 기존 타입에 다른 이름을 준다. 두 이름은 **같은 타입**이며 서로 바꿔 쓸 수 있다.

(2) `newtype` 은 기존 타입과 같은 표현을 갖되 **다른 타입**을 만든다. 서로 바꿔 쓸 수 없다.

(2a) 모양은 `type <이름> <타입> .` 과 `newtype <이름> <타입> .` 이다. 이름과 타입 사이에 낱말을 끼우지
      아니한다.

```lowent-거부: `newtype` 은 바탕 타입과 섞이지 아니한다 — (2) 를 시험한다 · E-TYPE-NOMINAL
module ex_newtype_mix .

newtype node_id u64 .

fn f input a node_id . input b u64 . output u64 . do
  return add a. b. . .
end .
```

(2b) `type` 과 `newtype` 의 타입은 **줄 타입** — `slice` · `array` · `matrix` — 그 자체일 수 없다. `mut` 를
      앞에 붙인 것도 같다. 줄 타입은 쓰는 자리에 그대로 적는다. 다른 타입 **안에** 든 줄 타입은 이름을 붙일 수
      있다(`type found option slice u8 .`). 제 이름을 가진 타입이 필요하면 구조체의 칸으로 둔다(⟦§6.2.7⟧).

> [!표] 줄 타입에 이름을 붙였을 때의 진단
> #table(columns: (1fr, auto), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*어긴 것*], [*진단*],
> [(2b) — 타입 전체가 `slice`], [`E-TYPE-ROWNAME`],
> [(2b) — 타입 전체가 `array`], [`E-TYPE-ARRAY`],
> [(2b) — 타입 전체가 `matrix`], [`E-MATRIX-USE`],
> )

```lowent-거부: 슬라이스에 다른 이름을 붙였다 — (2b) 를 시험한다 · E-TYPE-ROWNAME
module ex_rowname .

type bytes slice u8 .

fn f input b bytes . output u64 . do
  return len b. . .
end .
```

> [!산문]
> 줄 타입은 원소의 타입과 길이 · 차원이 낱말에 그대로 드러난다. 다른 이름 뒤에 숨기면 읽는 사람이 선언을
> 찾아가야 그것을 안다 — 같은 타입을 적는 길도 둘이 된다. 구조체의 칸은 다르다: 이름이 다르면 타입이 다르므로
> 그 이름은 숨기는 것이 아니라 **가르는** 것이다.

> [!참고]
> 둘을 가르는 이유는 실수를 막기 위해서다. 사용자 번호와 주문 번호가 둘 다 `u64` 라면
> 바꿔 넣어도 처리기가 모른다. `newtype` 으로 갈라 두면 처리기가 그 실수를 잡는다.

(2c) `newtype` 의 바탕은 **수**(정수 · 부동 · `usize` · `idiff` · `bits` · `range`), **`unsafe_ptr <타입>`**, **구조체** 가운데
      하나다. 이름을 바탕으로 적으면 그 이름이 끝에 가리키는 타입으로 가린다 — `type` 의 이름이든 다른 `newtype` 의
      이름이든, 앞에 선언했든 뒤에 선언했든 같다.

(2d) 그 밖의 바탕 — `option` · `result` · `bool` · 열거 · `vec` · `mask` · 액터, 그리고 `owned` · `mut` · `ref` 가 붙은
      타입 따위 — 은 거부된다(`E-NEWTYPE-BASE`). 제 이름을 가진 타입이 필요하면 구조체나 열거를 선언한다(⟦§6.2.7⟧).
      둘은 이름이 다르면 다른 타입이다. 돌고 돌아 자기를 가리키는 `newtype` 은 아무것도 뜻하지 않으므로 거부된다(`E-TYPE-CYCLE`).

> [!표] 거부되는 바탕과 대신 적는 꼴
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*거부되는 글*], [*대신 적는 글*],
> [`newtype reading option u8 .`], [`struct reading do value option u8 . end .`],
> [`newtype power bool .`], [`enum power do up . down . end .`],
> [`newtype hue col .` (`col` 은 열거)], [`enum hue do red . green . end .`],
> [`newtype px vec 4 u8 .`], [쓰는 자리에 `vec 4 u8` 을 적거나 `type px vec 4 u8 .` — 뒤엣것은 가르지 않는 다른 이름이다],
> )

```lowent-거부: `option` 을 `newtype` 의 바탕으로 적었다 — (2d) 를 시험한다 · E-NEWTYPE-BASE
module ex_newtype_base .

newtype reading option u8 .

fn f input r reading . output bool . do
  return is_some r. . .
end .
```

```lowent 예제: 감싼 것에 제 이름을 준다 · 결과: known() = 7 · missing() = 0
module ex_newtype_struct .

struct reading do value option u8 . end .

fn level input r reading . output u8 . do
  return value_or field r. value . 0 . .
end .
fn known output u8 . do return level lit reading do value some 7 . . end . . . end .
fn missing output u8 . do return level lit reading do value none . end . . . end .
```

(2e) 구조체를 바탕으로 한 `newtype` 의 값은 `lit` 에 `newtype` 의 이름이나 바탕의 이름을 적어 짓는다. 어느 이름으로 짓든 칸은
      바탕 구조체의 선언과 견준다 — 빠뜨린 칸 · 없는 칸 · 맞지 않는 값은 거부된다(⟦§6.2.7⟧).

```lowent-거부: `newtype` 의 이름으로 지어도 칸의 폭을 본다 — (2e) 를 시험한다 · E-TYPE-WIDTH
module ex_newtype_lit .

struct pt do x u8 . y u8 . end .
newtype spot pt .

fn f output u8 . do
  let s spot lit spot do x 700 . y 1 . end . .
  return field s. x . .
end .
```

> [!산문]
> `newtype` 의 값을 얻는 길은 둘이다. 수는 `cast` 로 건너고, 구조체는 `lit` 로 짓는다. 그 밖의 바탕에는 이 길이 없다 — `cast` 는
> 수를 옮기는 폼이고(⟦§6.2.16⟧), `some …` · `true` · 갈래의 이름은 이미 바탕의 타입을 가진 값이다. 그 값을 받아 주면 두 타입이 섞이고,
> 막으면 값을 지을 수 없다. 구조체와 열거에는 그 문제가 없다. 이름이 값을 짓는 글에 함께 적히기 때문이다.

(3) `newtype` 이 **저장소를 가르는 이름**(⟦상표|brand⟧)으로 쓰일 때, 한 상표는 저장소
      **하나**를 가리킨다. 같은 상표로 저장소를 두 번 여는 것은 거부된다
      (`E-BRAND-REUSED`) — 그러면 한 이름이 둘을 가리키게 되고, 서로 다른 저장소에서
      온 손잡이가 **같은 타입으로 보인다.** 그것은 상표가 막으려던 바로 그 혼동이다.
      갈라야 한다면 `newtype` 을 하나 더 선언한다.

## 6.2.10 값의 안을 읽는다 — field

(1) `field` 는 값의 안에 있는 것을 읽는 폼이다. 모양은
      `field <값> <마디> …` 이며, 마디는 **하나 이상**이다. 마디가 여럿이면
      왼쪽에서 오른쪽으로 한 칸씩 내려간다 — `field o. inner deep .` 은 `o` 의
      `inner`, 그 안의 `deep` 을 뜻한다.

(2) 마디는 두 가지 중 하나다. **이름**이면 struct 의 필드이고, **정수**이면
      줄(배열·슬라이스)의 자리다. 둘은 섞일 수 있다.

(3) `field` 는 ⟦자리|place⟧ 이기도 하다 — `set` 의 왼쪽에 올 수 있다.
      읽는 자리와 쓰는 자리가 **같은 철자**를 갖는다.

(4) 선언에 없는 필드를 적으면 처리기는 프로그램을 거절한다. 줄의 자리는
      ⟦§6.2.6⟧ 의 경계 규칙을 따른다.

```lowent 예제: 다단 필드 읽기와 쓰기
module ex_field .

struct inner do
  a u64 .
end .

struct outer do
  i inner .
end .

export fn read_deep input o outer . output u64 .
do
  return field o. i a . .
end .

export proc bump_deep input o mut outer .
  effects state .
do
  set field o. i a . 1 .
end .
```

> [!참고]
> 점을 붙여 적는 표기(`o.i.a`) 는 **없다**. 값에 대한 연산을 이름 경로처럼
> 보이게 하면, 읽는 사람이 `o` 가 값인지 모듈인지 알아야만 뜻이 정해진다 —
> 그리고 그것은 문법이 아니라 이름 해소의 일이다. 폼으로 적으면 **읽는
> 순간에** 정해진다.

## 6.2.11 레인을 가진 값 — `vec`

(1) `vec <레인 수> <원소 타입>` 은 같은 타입의 값 여럿을 **한 값으로** 든다(⟦§6.2.6⟧ (1a) 와 같은 차례 — 레인 수가 먼저다.
      옛 차례 `vec <원소 타입> <레인 수>` 는 `E-TYPE-ORDER`). 레인 수 자리에는 `scalable` 도 선다(`vec scalable u8`).
      레인 수는 번역 시점에 정해진 값이어야 한다(⟦§6.8⟧). op 의 입력 `input v vec n t .` 의 `n` 이 그 op 의 `comptime` 입력이면
      부르는 쪽은 ⟦§6.2.6⟧ (1b-1) 과 같이 그 수를 빼고 부를 수 있다 — 인자의 적힌 타입에서 읽는다.

(2) 레인 수가 다른 두 `vec` 은 서로 다른 타입이며 섞이지 아니한다.

(3) `vec` 에 대한 산술은 **레인마다** 따로 일어난다. 레인 사이에 값이 넘나들지 아니한다.

(3a) 레인마다의 산술은 `add` · `sub` · `mul` · `div` · `mod` · `neg` · `abs` · `min` · `max` 이다. 정수 레인의 넘침은 그 레인의 폭으로
      **감긴다**(스칼라와 다르다 — 부호 있는 레인의 가장 작은 값을 −1 로 나눈 몫과 그 `neg` · `abs` 는 그 값 자신이다). 정수 레인의
      `div` · `mod` 에서 나누는 수가 0 인 레인이 있으면 스칼라와 같이 멈춘다. 몫은 0 쪽으로 자르고, `mod` 는 나누는 수의 부호를
      따르며(⟦§6.3⟧), 부호 있는 레인의 `min` · `max` 는 부호로 견준다(2026-11-02). 부동소수점 레인에는 `mod` 가 없다 — 스칼라와 같이
      번역이 거부된다(⟦§6.3.3⟧ (2a) · `E-TYPE-KIND`).

(3b) 정수 레인에는 비트 연산도 레인마다 있다: `bit_and` · `bit_or` · `bit_xor` · `bit_not` · `wrap_shl` · `wrap_shr`(2026-11-25). 두 피연산자는 같은
      모양의 벡터다. 밀기의 칸 수도 같은 모양의 벡터이고, 레인마다 그 레인의 폭으로 가린 아랫 비트만 쓴다 — 스칼라 `wrap_shl` · `wrap_shr` 와 같다
      (⟦§6.3.5⟧). 부호 있는 레인의 `wrap_shr` 는 산술 밀기다. 멈추는 `shl` · `shr` 와 돌리기 `rotl` · `rotr` 는 벡터를 받지 않고, 부동소수점 레인에는
      비트 연산이 없다 — 번역이 거부된다(`E-TYPE-KIND`).

(3c) 두 벡터를 견주는 `eq` · `ne` · `lt` · `le` · `gt` · `ge` 의 값은 `bool` 이 아니라 **가림막**(`mask <레인 수>`)이다 — 레인마다 참거짓을 하나씩
      담은 값이며, 참인 레인을 «켜졌다» 고 한다. 가림막끼리의 논리는 비트 연산의 네 낱말로 적고, 레인마다 따로 셈한다(2026-12-29).

> [!표] 가림막의 논리
> #table(columns: (auto, auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*낱말*], [*모양*], [*결과의 레인이 켜지는 때*],
> [`bit_and`], [`bit_and <가림막> <가림막>`], [두 가림막의 그 레인이 모두 켜졌을 때],
> [`bit_or`], [`bit_or <가림막> <가림막>`], [둘 가운데 하나라도 켜졌을 때],
> [`bit_xor`], [`bit_xor <가림막> <가림막>`], [둘 가운데 하나만 켜졌을 때],
> [`bit_not`], [`bit_not <가림막>`], [그 레인이 꺼졌을 때],
> )

(3c-1) 결과는 레인 수가 같은 가림막이다. 그래서 가림막을 받는 자리(`lane_select` · `lane_any` · `lane_all` · `load_masked` · `store_masked`)와
      이 네 낱말의 피연산자 자리에 그대로 쓴다. 두 피연산자는 레인 수가 같은 가림막이다 — 레인 수가 다르면 `E-TYPE-LANES`, 한쪽이 수 · `bool` ·
      벡터이면 `E-TYPE-MASK` 로 번역이 거부된다. 견준 벡터의 원소 타입은 따지지 아니한다: `vec 4 u32` 의 견줌과 `vec 4 f32` 의 견줌은 모두
      `mask 4` 이고 서로 묶인다. 밀기와 돌리기는 가림막을 받지 않는다.

(3c-2) `and` · `or` · `not` 은 가림막을 받지 않는다(`E-TYPE-LOGICAL`, ⟦§6.3.10⟧ (1)). `and` 와 `or` 는 앞쪽만으로 답이 정해지면 뒤쪽을 계산하지
      아니하는데(⟦§6.3.3⟧ (4)), 가림막은 레인마다 답이 달라 «앞쪽만으로 정해졌다» 고 말할 수 없다. (3c) 의 네 낱말은 **두 피연산자를 늘 모두
      계산한다.** 뒤쪽의 계산이 멈출 수 있으면(정수 레인의 `div` 처럼) 앞쪽 가림막이 꺼진 레인에서도 멈춘다.

(3c-3) 가림막 전체에 대해 참거짓 하나를 물으려면 `lane_any`(하나라도 켜졌나) · `lane_all`(모두 켜졌나)로 묻는다. 그 답은 `bool` 이므로
      조건 자리와 `and` · `or` · `not` 에 쓴다: `and lane_any m. . ready. .`.

```lowent 예제: 레인마다 «그리고» 와 «아니다» · 결과: band() = 40 · outside() = 40
module ex_mask_bits .

fn band output u32 . do
  let v vec 4 u32 lit vec 4 u32 5 15 25 35 . .
  let lo vec 4 u32 splat 10 . .
  let hi vec 4 u32 splat 30 . .
  let zero vec 4 u32 splat 0 . .
  let above mask 4 gt v. lo. . .            rem 꺼짐 켜짐 켜짐 켜짐
  let under mask 4 lt v. hi. . .            rem 켜짐 켜짐 켜짐 꺼짐
  let both mask 4 bit_and above. under. . . rem 꺼짐 켜짐 켜짐 꺼짐 — 15 + 25
  return reduce_add lane_select both. v. zero. . . .
end .

fn outside output u32 . do
  let v vec 4 u32 lit vec 4 u32 5 15 25 35 . .
  let lo vec 4 u32 splat 10 . .
  let hi vec 4 u32 splat 30 . .
  let zero vec 4 u32 splat 0 . .
  let m mask 4 bit_not bit_and gt v. lo. . lt v. hi. . . . .   rem 켜짐 꺼짐 꺼짐 켜짐 — 5 + 35
  return reduce_add lane_select m. v. zero. . . .
end .
```

```lowent-거부: 가림막은 참거짓 하나가 아니다 — `bit_and` 로 묶는다 · E-TYPE-LOGICAL
module ex_mask_and .

fn f input a vec 4 u32 . input b vec 4 u32 . input z vec 4 u32 . output u32 . do
  let p mask 4 gt a. b. . .
  let q mask 4 lt a. z. . .
  let m mask 4 and p. q. . .
  return reduce_add lane_select m. a. b. . . .
end .
```

```lowent-거부: 레인 수가 다른 두 가림막 · E-TYPE-LANES
module ex_mask_lanes .

fn f input a vec 4 u32 . input b vec 8 u32 . output bool . do
  let p mask 4 gt a. a. . .
  let q mask 8 gt b. b. . .
  return lane_any bit_or p. q. . . .
end .
```

```lowent-거부: 가림막과 벡터는 묶이지 않는다 · E-TYPE-MASK
module ex_mask_vec .

fn f input a vec 4 u32 . input b vec 4 u32 . input z vec 4 u32 . output u32 . do
  let p mask 4 gt a. b. . .
  return reduce_add lane_select bit_and p. a. . a. b. . . .
end .
```

> [!산문]
> 왜 `and` 에 가림막의 뜻을 하나 더 주지 않았는가. 같은 낱말이 한 자리에서는 뒤쪽을 건너뛰고 다른 자리에서는 건너뛰지 않으면, 읽는 사람은
> 피연산자의 타입을 찾아보아야 뒤쪽이 계산되는지 안다. 비트 연산의 낱말은 본디 두 쪽을 모두 계산하므로 그 뜻이 그대로 맞는다 —
> 레인 하나를 참거짓 한 비트로 보면 `bit_and` 의 뜻은 정수에서와 같다.

```lowent 예제: 레인마다의 비트 연산 · 결과: lanes() = 254
module ex_vec_bits .

fn lanes output u64 . do
  let x vec 4 u8 lit vec 4 u8 12 10 255 1 . .
  let y vec 4 u8 lit vec 4 u8 10 6 15 3 . .
  let k vec 4 u8 lit vec 4 u8 1 9 7 0 . .
  let a vec 4 u8 bit_and x. y. . .
  let s vec 4 u8 wrap_shl a. k. . .
  let n vec 4 u8 bit_not s. . .
  return widen u64 reduce_max n. . . .
end .
```

> [!참고]
> 기계가 여러 레인을 한 번에 셈할 수 있으면 그렇게 하고, 못 하면 하나씩 셈한다.
> **어느 쪽이든 답은 같다** — 레인 수는 성능의 힌트가 아니라 타입의 일부다.

```lowent
module ex_vec_lanes .

export fn sum4 input xs slice u32 . output u32 .
  requires ge len xs. . 4 . .
do
  let v vec 4 u32 load xs. 0 . .
  return reduce_add v. . .
end .
```

```lowent-거부: 레인 수를 원소 타입 뒤에 적었다 · E-TYPE-ORDER
module ex_vec_order .

export fn sum4 input xs slice u32 . output u32 .
  requires ge len xs. . 4 . .
do
  let v vec u32 4 load xs. 0 . .
  return reduce_add v. . .
end .
```

## 6.2.12 비트로 이루어진 집합 — `bitset`

(1) `bitset <비트 수>` 는 0 부터 그 수 미만까지의 값이 들어 있는지 없는지를 담는다.
      비트 수는 번역 시점에 정해진 값이어야 한다.

(2) 범위 밖의 값을 넣거나 묻는 것은 적합하지 아니하다.

(3) `bitset` 은 **집합**이지 워드의 비트가 아니다. 워드의 비트를 다루는 것은 비트 연산이며
      (⟦§6.3⟧), 둘은 서로 다른 것이다.

(4) 원소를 넣는 것은 `bitset_insert <집합> <값> .`, 지우는 것은 `bitset_remove <집합> <값> .` 이다 — 둘 다 그 자리에서
      집합을 바꾼다. `add` 는 수의 덧셈만 뜻하므로 집합에 쓰는 것은 적합하지 아니하다(`E-BITSET-ADD`).

(4a) 집합에 든 원소의 수는 `bitset_count <집합>` 이고, 그 타입은 `usize` 다. 스택의 원소 수는 `stack_count <스택>` 이다.
      둘을 서로 바꿔 쓰거나 조각의 길이인 `len` 을 집합 · 스택에 쓰면 번역이 거부된다(`E-TYPE-ARG`).

```lowent 예제: 집합에 넣고 지운다 · 결과: members() = 1
module ex_bitset .

fn members output usize . do
  var s bitset 8 bitset_new 8 . .
  bitset_insert s. 3 .
  bitset_insert s. 5 .
  bitset_remove s. 3 .
  return bitset_count s. . .
end .
```

## 6.2.13 바이트 위에 얹는 눈 — 뷰

(1) 바이트 슬라이스를 **복사 없이** 다른 타입의 배열처럼 읽을 수 있다. 이것을 뷰(view)라
      한다.

(1a) `view_array t s` 의 `s` 는 **바이트 슬라이스**이거나 원소가 이미 `t` 인 슬라이스이다. 다른 타입의 원소를 가진 슬라이스이면 번역이
      거부된다(`E-TYPE-ELEM`).

(2) 뷰를 얻을 때 정렬과 길이의 계약이 확인된다. 계약이 깨지면 프로그램이 멈춘다.

(3) 뷰는 바이트를 **복사하지 아니한다.** 뷰를 통해 쓰면 원래 바이트가 바뀐다.

> [!주의] 뷰는 길이를 원소 수로 센다
> 바이트 슬라이스의 길이는 바이트 수이지만, 그것을 네 바이트짜리 원소의 배열로 보면
> 길이는 **원소 수**다. 같은 저장소를 두 눈으로 보면 `len` 이 다르게 답한다 — 다른 것을
> 세고 있기 때문이다.

(4) 뷰의 반대는 `encode` 다. `encode <짜임> <값>` 은 그 값을 짜임이 정한 배치대로
      **바이트에 적는다.** 얹어 읽는 것이 `view` 라면, 적어 내리는 것이 `encode` 다.

(4a) `encode_canonical <짜임> <값>` 은 그 값의 **정규 바이트**를 적는다 — 같은 값이면 어느 처리기 · 어느 기계에서나 같은 바이트다.
      칸을 선언한 차례대로 **틈 없이** 잇고(안에 든 구조체도 그렇게), 수는 리틀엔디언으로 적으며, 부동소수점의 −0 은 +0 으로, 모든
      NaN 은 한 꼴(`f32` `7fc00000` · `f64` `7ff8000000000000`)로 적는다. `bool` 은 0 · 1, 폭을 적은 열거는 갈래의 번호다. `encode` 는
      배치(틈 · 칸의 엔디언 · 비트 그대로)를 적고 이것은 정규 꼴을 적는다 — 둘은 다른 바이트를 낼 수 있다. 받는 짜임은 `encode` 와 같다(8).

(5) **구조체 위에 얹는 뷰는 창이다.** `view <구조체> <바이트>` 는 바이트 슬라이스 위에 그 구조체의 배치를 얹은 **창**을 준다.
      창의 칸을 읽으면 그 자리의 바이트를 읽고, 칸에 쓰면 그 자리의 바이트에 쓴다 — 베낀 사본이 아니다. 창의 타입은
      `view T`(읽기 창) 또는 `mut view T`(쓰기 창)이고, 구조체 값의 타입 `T` 와 다르다. `try_view` 는 같은 일을 하되 길이 ·
      정렬이 맞지 않거나 칸이 맞지 않으면(9a) `none` 을 준다 — 그 타입은 `option view T` · `option mut view T` 이고 `some_value`
      는 창이다. 길이와 정렬의 조건은 §8.7.2 가 정한다.

(6) **창과 값은 섞이지 않는다.** 창을 구조체 이름 `T` · `option T` 의 자리에 두면 — 묶기 · 돌려주기 · 창 이름에 구조체 값을
      통째로 넣기 — 번역이 거부된다(`E-VIEW-COPY`). 바이트와 따로 사는 **사본**은 `cast T <창> .` 으로 짓는다(⟦§6.2.16⟧ — 명시적
      변환은 `cast` 다). 창을 다른 창 이름에 묶으면 같은 바이트를 본다. 값을 받는 입력(`input p T .`)에는 창도 넘길 수 있다 — 받는
      쪽은 읽기만 한다.

> [!표] 창과 값
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*적은 것*], [*무엇인가*],
> [`let h view pt view pt b. .`], [`b` 위의 읽기 창. 칸을 읽으면 `b` 를 읽는다],
> [`let h mut view pt view pt b. .`], [`b` 위의 쓰기 창. `set field h. y . 9 .` 는 `b` 를 바꾼다 — `b` 가 쓸 수 있어야 한다],
> [`let k mut view pt h. .`], [같은 바이트를 보는 또 하나의 쓰기 창],
> [`var k pt cast pt h. . .`], [`h` 의 칸을 베낀 구조체 값. `k` 에 써도 `b` 는 그대로다],
> [`put h. .` (`put` 의 입력이 `mut pt`)], [`b` 의 바이트. 받는 쪽이 칸에 쓰면 `b` 가 바뀐다 — 쓰기 창이어야 한다],
> [`output view pt` · `output mut view pt`], [입력의 바이트를 보는 창을 돌려준다],
> )

(7) **고칠 수 있음은 타입에 적힌다**(§8.8 (2)). 쓰기 창은 쓸 수 있는 바이트에서만 나온다 — 공유 입력, `mut` 없이 묶은 슬라이스,
      문자열 리터럴, 읽기 창, 읽기 창을 내는 op 의 결과에서 쓰기 창을 묶으면 거부된다(`E-TYPE-MUT`). 읽기 창으로 칸에 쓰거나
      `write_volatile` 하면 `E-TYPE-MUT`, 읽기 창을 `mut` 입력에 넘기면 `E-TYPE-ARGMUT`, 출력이 `mut view T` 인데 읽기 전용 바이트의
      창을 돌려주면 `E-TYPE-RETMUT` 이다. `fn` 이 `mut` 으로 받은 바이트의 창에 쓰면 — 직접 얹은 것이든 다른 op 이 돌려준 것이든 —
      부른 쪽에 보이므로 순수하지 않다(`E-EFFECT-PURITY`, §7.3 (6)).

(8) 뷰를 얹을 수 있는 구조체는 **바이트 배치가 정해진** 구조체다. 칸마다 폭이 정해진 수(`u8`…`u64` · `i8`…`i64` ·
      `f32` · `f64`), `bool`, 폭을 적은 열거(⟦§6.2.7⟧ (2d)), 그런 것들의 고정 배열, 또는 그런 칸으로 된 구조체여야 한다.
      폭을 적지 않은 열거 · 슬라이스 · `option` · 소유 핸들 칸은 정해진 바이트가 없으므로 그 구조체에는 뷰도 `encode` 도 쓸 수
      없다(`E-IR-UNDEF`).

(9) `view` 와 `view_array` 로 읽는 구조체의 칸은 모두 `plain` 이어야 한다(§8.7.1 (2)). `bool` 칸은 0 · 1 아닌 바이트를 받으면
      참도 거짓도 아닌 값이 되고, 열거 칸은 어느 갈래의 것도 아닌 번호를 받으면 어느 갈래도 아닌 값이 되므로, 그런 칸이 (안에 든
      구조체까지) 하나라도 있으면 거부된다(`E-TYPE-BITCAST`) — `bit_cast bool` 을 거부하는 것과 같은 까닭이다. `view_array bool`
      도 같다. 값을 바이트로 적어 내리는 `encode` 에는 이 제한이 없다.

(9a) `try_view` 는 그런 칸을 **잰다** — `bool` 칸의 바이트가 0 · 1 이 아니거나 열거 칸의 번호가 그 열거의 어느 갈래의 번호도
      아니면 `none` 을 준다. 안에 든 구조체의 칸도 잰다. 그렇게 얻은 값의 열거 칸을 읽으면 그 번호의 갈래가, 열거 칸에 쓰면 그
      갈래의 번호가 바이트에 든다. 잰 뒤에 아래 바이트가 다른 길로 바뀌어 어느 갈래의 번호도 아니게 되면 그 칸을 읽는 순간 실행이
      멈춘다.

```lowent 예제: 뷰의 칸에 쓰면 바이트가 바뀌고, 이름에서 이름으로 묶으면 베낀다 · 결과: write_through([1,2]) = 9 · copy_by_name([1,2]) = 2
module ex_struct_view .

struct pt do
  x u8 .
  y u8 .
end .

proc write_through input b mut slice u8 . output u8 . effects none . do
  let h mut view pt view pt b. . .
  set field h. y . 9 .     rem b 가 [1,9] 가 된다
  return idx b. 1 . .
end .

proc copy_by_name input b mut slice u8 . output u8 . effects none . do
  let h view pt view pt b. . .
  var k pt cast pt h. . .  rem 구조체 값의 사본
  set field k. y . 7 .
  return idx b. 1 . .      rem b 는 그대로다
end .
```

```lowent-거부: 읽기 전용으로 받은 바이트에서 쓰기 창을 묶는다 · E-TYPE-MUT
module ex_struct_view_ro .

struct pt do
  x u8 .
  y u8 .
end .

proc f input b slice u8 . output u8 . effects none . do
  let h mut view pt view pt b. . .  rem 칸에 쓰면 부른 쪽의 b 가 바뀐다
  set field h. y . 9 .
  return 0 .
end .
```

```lowent-거부: 창을 구조체 값의 자리에 묶는다 · E-VIEW-COPY
module ex_struct_view_copy .

struct pt do
  x u8 .
  y u8 .
end .

fn f input b slice u8 . output u8 . do
  let h pt view pt b. . .  rem 창인가 사본인가 — `view pt` 또는 `cast pt`
  return field h. y . .
end .
```

```lowent-거부: `bool` 칸은 0 · 1 아닌 바이트를 받을 수 있다 · E-TYPE-BITCAST
module ex_struct_view_bool .

struct flag do
  active bool .
  n u8 .
end .

fn f input b slice u8 . output u8 . do
  let h view flag view flag b. . .
  return field h. n . .
end .
```

## 6.2.14 값의 범위를 좁힌 타입 — `range`

(1) 매개변수의 타입 자리에 `range <아래> <위>` 를 적으면, 그 매개변수는 두 끝을 포함한
      그 사이의 값만 받는다.

(2) 부르는 쪽이 그 범위 안임을 증명하지 못하면 번역이 거부된다. 프로그램 **바깥**에서
      들어온 값(진입점의 인자 따위)은 증명할 부르는 쪽이 없으므로, **경계에서** 확인되며
      범위를 벗어나면 프로그램이 멈춘다.

(2a) 부르는 쪽의 타입이 그 범위보다 **넓으면** 그것만으로 거부된다(`E-TYPE-WIDTH`). 폭이
      같아 그 검사에 걸리지 않는 값은 **op 의 진입에서** 범위를 확인하며, 벗어나면 멈춘다
      (`E-VM-CONTRACT`) — `requires ge <이름> <아래> .` 와 `requires le <이름> <위> .` 를 적은
      것과 같은 검사다.

(2b) `range` 타입의 자리는 매개변수만이 아니다. 다음 자리에 들어가는 값도 그때 범위를 확인하며, 벗어나면 멈춘다(`E-VM-CONTRACT`):
      `return` 이 `output` 으로 내는 값, `let` · `var` 로 묶고 `set` 으로 바꾸는 값, 구조체와 액터 상태의 칸, 갈래의 짐,
      슬라이스의 원소, `cast` 의 답, C 함수가 돌려준 값. `option` 과 `result` 의 알맹이가 `range` 이면 값이 들어 있을 때
      그 알맹이를 확인한다. 별칭과 `newtype` 의 바탕이 `range` 인 타입도 같다.

(2c) 확인을 거치지 않고 놓인 값은 **읽을 때** 확인한다. 바이트에 창을 씌운 구조체의 칸, `slice u8` 을 `slice r` 로 받아 읽는
      원소가 그렇다. `range` 이름을 `mut_ref` 로 넘긴 부름이 끝나면 그 이름의 값을 다시 확인한다 — 부른 op 은 그 자리를 `mut_ref u8` 로
      받아 다른 값을 적을 수 있다.

(2d) 값이 범위 안임이 증명되면 확인은 남지 않는다. 증명되지 않으면 어느 빌드 모드(⟦§6.4.7⟧)에서도 남는다. 번역할 때 이미 어긋남을 아는 것은
      멈추지 않고 거부한다: 범위 밖의 리터럴은 `E-TYPE-RANGE`, 폭이 넓은 타입은 `E-TYPE-WIDTH` 다. 넓은 값은 `cast r x. .` 로 넣는다.
      `narrow` 와 `widen` 의 대상에는 `range` 이름을 적지 않는다.

(2e) 액터의 상태는 0 에서 시작한다. 상태의 칸이 0 을 담지 않는 `range` 이면 그 칸은 **읽을 때** 확인한다: 값을 넣기 전에 읽으면 멈춘다
      (`E-VM-CONTRACT`). 그런 칸을 선언하는 것은 적합하다 — 읽기 전에 먼저 값을 넣으면 된다.

(3) 선언한 범위는 ⟦§6.4⟧ 의 계약과 같은 자격으로 쓰인다 — 검사기가 그것을 사실로
      삼아 뒤따르는 검사를 지울 수 있다.

> [!산문]
> (3) 이 (2a) 를 **필요하게 만든다**. 검사기가 범위를 사실로 삼아 경계 검사를 지우는데
> 그 사실을 아무도 지키지 않으면, 지워진 검사 자리로 범위 밖의 값이 지나간다. 2026-09-16
> 까지 폭이 같은 `range` 매개변수는 어느 층에서도 확인되지 않았다(결함 노트 #10) —
> **믿을 것은 검사되는 것뿐이다.**
>
> (2b) 도 같은 까닭이다. 1.60.0 까지는 매개변수에서만 확인해서, `fn f input y u8 . output r .` 이 200 을 `r` 로 내도 말이 없었다.
> 서명이 «0 부터 5» 라고 말하면 읽는 사람은 그것을 믿는다. 번역에서 거부하지 않고 실행 중에 확인하는 것은, `u8` 값이 범위를
> 지키는지는 대개 실행해 봐야 알고, 지키는 프로그램까지 거부할 까닭이 없기 때문이다.

```lowent-거부: 부르는 쪽의 타입이 범위보다 넓다 · E-TYPE-WIDTH
module ex_range_wide .

fn scale input a range 0 100 . output u8 .
do
  return narrow u8 a. . .
end .

fn call_scale input x u64 . output u8 .
do
  return scale x. . .    rem `u64` 는 0 … 100 보다 넓다 — 범위 안임을 보이지 않았다
end .
```

```lowent 예제: 들어가는 자리마다 확인한다 — (2b) 를 보인다 · 결과: out(5) = 5 · out(9) → E-VM-CONTRACT (트랩) · slot(5) = 5 · slot(9) → E-VM-CONTRACT (트랩) · conv(5) = 5 · conv(9) → E-VM-CONTRACT (트랩)
module ex_range_places .

type dial range 0 5 .
struct knob do at dial . end .

fn out input y u8 . output dial . do return y. . end .

fn slot input y u8 . output u8 . do
  var k knob lit knob do at 0 . end . .
  set field k. at . y. .
  return field k. at . .
end .

fn conv input y u32 . output u8 . do return cast dial y. . . end .
```

```lowent-거부: 번역할 때 아는 것은 거부한다 — (2d) 를 시험한다 · E-TYPE-RANGE
module ex_range_lit .

type dial range 0 5 .

fn f output dial . do return 9 . end .
```

> [!참고]
> 같은 일을 `requires` 로도 적을 수 있다. 다른 점은 **어디에 적히는가**다. 범위를
> 타입 자리에 적으면 그 제약이 매개변수의 **생김새**가 되어, 부르는 쪽이 서명만 보고도
> 안다. 계약절로 적으면 계약을 읽어야 안다.

## 6.2.15 바이트 배치를 못 박는다 — `layout` 과 `align`

(1) 구조체의 선언 안에 배치를 적을 수 있다. 적지 아니하면 필드는 **선언 차례대로** 놓이고, 각 필드는 제 타입의
      정렬에 맞춰 놓인다(그 사이의 채움은 정렬이 요구하는 만큼). 처리기는 차례를 바꾸지 아니한다.

(2) `layout packed .` 은 필드 사이에 **채움(padding)을 두지 아니한다** — 필드가 선언 차례로
      맞붙는다.

(2a) 배치의 낱말은 닫힌 둘이다 — `packed` 와 `native`. 그 밖은 거부된다
      (`E-TYPE-LAYOUT`).

(3) `align <n> .` 은 그 구조체가 시작하는 자리의 정렬을 못 박는다. n 은 2 의 거듭제곱이어야 한다.
      정렬은 **2 의 거듭제곱**이어야 한다(`E-TYPE-ALIGN`) — 그 밖의 수는 어떤 기계도
      지킬 수 없다.

> [!용어] 표지 (marker)
> 필드 뒤에 붙여 그 필드가 **어떻게 놓이고 어떻게 닿을 수 있는지**를 정하는 낱말.
> 타입이 아니므로 값의 크기를 바꾸지 아니하며, 바이트 순서(byte order)와 닿는 법만 정한다.

(4) 필드 뒤에는 ⟦표지|marker⟧ 를 붙일 수 있다. 표지는 다음 다섯이 전부이며, 그 밖의
      낱말을 적으면 번역이 거부된다(`E-FIELD-MARK`).

> [!표] 필드 표지 — 닫힌 집합 다섯
> #table(columns: (auto, auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*표지*], [*무엇을 정하나*], [*뜻*],
> [`big`], [바이트 순서], [**빅 엔디언(big-endian)**으로 놓는다],
> [`little`], [바이트 순서], [**리틀 엔디언(little-endian)**으로 놓는다],
> [`rw`], [닿는 법], [읽고 쓸 수 있다],
> [`ro`], [닿는 법], [**읽기만** 한다 — 쓰면 번역이 거부된다],
> [`wo`], [닿는 법], [**쓰기만** 한다 — 읽으면 번역이 거부된다],
> )

(4a) 바이트 순서를 적지 아니하면 그 기계의 순서를 따른다(⟦§5.6⟧).

(4b) 닿는 법은 **장치 레지스터를 비추는 구조체**(⟦§7.6⟧)에서만 강제된다. 어긴 것은
      실행할 때가 아니라 **번역할 때** 거부된다(`E-MMIO-PERM`).

> [!산문]
> `wo` 를 읽는 것이 왜 오류인가. 쓰기 전용 레지스터는 읽으면 쓰레기가 나오거나, 읽는
> 행위 자체가 장치를 움직인다. 곧 그 읽기는 **쓸모없는 것이 아니라 틀린 것**이다.
> 장치가 무엇을 받아들이는지 말했으면, 타입이 그것을 되말한다.

```lowent 예제: 선으로 나가는 머리 — 채움 없이, 빅 엔디언으로
module ex_layout .

struct wire_header do
  layout packed .
  magic u32 big .
  length u16 big .
  kind u8 .
end .

fn hdr_kind input b slice u8 . output u64 . do
  let v view wire_header view wire_header b. . .
  return widen u64 field v. kind . . .
end .

```

> [!참고]
> **배치를 못 박는 것과 안 박는 것은 다른 값을 산다.** 안 박으면 처리기가 기계에 맞게
> 고를 수 있어 빠르다. 못 박으면 그 바이트가 **밖에서도 같은 뜻**이 된다 — 선으로
> 나가거나 장치가 읽는 것은 그래야 한다. 그러니 필요한 자리에만 박는다.

## 6.2.16 명시적 변환 — `cast`

(1) **값을 다른 타입으로 읽는 일은 소스에 적힌 곳에서만 일어난다.** 처리기가 스스로 하는 변환은 넓히기(⟦§6.2.5⟧ (2)) 하나이며,
      그 밖의 변환은 모두 저자가 낱말로 적는다. 그 낱말의 중심이 `cast <타입> <값>` 이다 — **`cast` 는 이 언어에서 명시적 변환을
      맡는 낱말이다.** `widen` 은 **값이 변하지 않는** 자리에만 쓰고, 값이 변할 수 있는 변환은 `cast` 로 적는다 — 부호를 바꾸거나,
      갈래를 넘거나, 좁히는 자리다.

(1a) 변환을 적는 낱말은 셋이며 각자 맡은 자리가 다르다.

> [!표] 변환을 적는 세 낱말
> #table(columns: (auto, 1fr, auto), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*낱말*], [*맡는 자리*], [*값이 안 맞으면*],
> [`widen`], [값이 **그대로** 들어가는 넓히기(⟦§6.2.5⟧ (4) 의 표). 처리기가 스스로도 한다 — 적는 것은 눈에 보이게 하려는 것이다], [일어나지 않는다],
> [`narrow`], [같은 갈래 안에서 폭을 줄인다(정수 → 더 좁은 정수)], [트랩한다],
> [`cast`], [**그 밖의 모든 변환** — 부호를 바꾼다 · 정수와 부동소수점 사이 · 폭이 구현에 달린 `usize` · `idiff` 와 다른 정수 사이 · 참거짓 → 정수 · 열거 ↔ 정수], [트랩한다],
> )

(1a-1) `narrow` 가 갈래를 넘으면(정수 ↔ 부동소수점) 번역이 거부되고(`E-TYPE-KIND`), 대상이 값보다 넓으면 거부된다(`E-TYPE-WIDTH` —
      그 낱말은 `widen` 이다).

(1a-2) `narrow f32` 는 `f64` 값을 `f32` 로 **한 번** 반올림한다((3-1) 과 같은 반올림이다). 유한한 값이 `f32` 의 가장 큰 유한값을 넘어
      반올림되면 — 그 값이 `f32` 에 들어가지 않으므로 — 실행이 멈춘다. 무한대와 NaN 은 그대로 넘어간다. 넘친 값을 같은 부호의 무한대로
      받으려면 `cast f32` 를 쓴다.

(1a-3) 멈추지 않는 좁히기 셋 — `narrow_wrap` · `narrow_sat` · `narrow_try`(⟦§6.3.6⟧ (3)) — 은 정수뿐 아니라 **부동소수점 값도**
      받아 **정수 타입**으로 줄인다. 먼저 (3) 과 같이 0 쪽으로 버린다. 버린 정수가 대상에 들어가면 그 값이고, 들어가지 않으면
      이름이 고른 처분을 한다. NaN 과 무한대는 어느 정수 타입에도 들어가지 않는 값으로 본다.

> [!표] 부동소수점 값을 정수 타입으로 줄일 때 — 들어가지 않으면
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*낱말*], [*값*],
> [`narrow_sat`], [가까운 끝값 — 위로 넘치면(`+∞` 포함) 대상의 가장 큰 값, 아래로 넘치면(`−∞` 포함) 가장 작은 값. NaN 은 `0`],
> [`narrow_wrap`], [버린 정수를 2^N(N 은 대상의 비트 수)으로 나눈 나머지 — 정확히 센다. 대상이 부호 있으면 그 나머지를 2 의 보수로 읽는다. NaN 과 무한대는 `0`],
> [`narrow_try`], [`none`],
> )

      대상이 부동소수점 타입이면 번역이 거부된다(`E-TYPE-KIND`) — 감기 · 끝값 · 실패는 정수의 처분이다. 부동소수점 대상은
      `narrow f32`((1a-2)) 와 `cast f32`((3-1)) 로 적는다.

```lowent 예제: 부동소수점 값을 정수로 줄이는 세 처분 · 결과: s(300.5) = 255 · w(300.5) = 44 · w(1e30) = 0 · t(-0.5) = 0
module ex_narrow_float .

export fn s input x f64 . output u8 . do return narrow_sat u8 x. . . end .
export fn w input x f64 . output u8 . do return narrow_wrap u8 x. . . end .
export fn t input x f64 . output u8 . do
  let r option u8 narrow_try u8 x. . .
  guard is_some r. . else return 99 . .
  return some_value r. . .
end .
```

```lowent-거부: 감는 좁히기의 대상은 정수다 · E-TYPE-KIND
module ex_narrow_wrap_float .
fn f input x f64 . output f32 . do return narrow_wrap f32 x. . . end .
```

(1b) **어느 쪽으로 읽을지 갈릴 수 있는 변환은 저절로 일어나지 아니하며 `cast` 를 거친다.** 같은 비트가 두 가지 수로 읽힐 수 있거나,
      대상 기계에 따라 넓히기도 되고 좁히기도 되거나, 값의 갈래가 바뀌는 변환이 그렇다. 이 규칙은 앞으로 언어에 들어오는 타입과
      변환에도 적용된다 — 새 변환이 애매하면 그 철자는 `cast` 이고, 암묵 변환을 늘리는 쪽으로 정하지 아니한다.

> [!산문]
> 변환이 소스에 적혀 있으면 읽는 사람은 **값이 바뀔 수 있는 자리를 모두 눈으로 찾을 수 있다.** `cast` 를 찾아 읽으면 그 프로그램에서
> 타입이 바뀌는 곳을 다 본 것이다. 처리기가 몰래 바꾸는 자리가 하나라도 있으면 그 약속은 깨진다. 그래서 이 언어는 편의를 위한 암묵
> 변환을 두지 않는다. 적는 품은 조금 들지만, 읽을 때 «여기서 무엇이 바뀌었나» 를 추측할 일이 없다.

(2) `cast` 는 **값이 목표 타입에 들어가지 아니하면 트랩한다.** 조용히 잘리지 아니한다.
      곧 `cast` 는 «아무 일이나 해도 된다» 는 표시가 아니라 *"값이 변할 수 있는 자리임을
      내가 안다"* 는 표시다.

(3) 부동소수점 수를 정수로 바꾸면 **0 쪽으로 버린다** — `7.9` 는 `7` 이 되고 `-2.9` 는 `-2` 가
      된다. 버려지는 것은 소수부뿐이며, 정수부가 목표 타입에 안 들어가면 (2) 대로 트랩한다.

> [!주의]
> 소수부가 버려지는 것은 **트랩하지 아니한다.** 그러므로 `cast` 는 §6.2.5 (1) 의
> *"값을 잃는 암묵적 변환이 없다"* 를 어기지 않는다 — 그 변환은 **암묵적이지 않기**
> 때문이다. 저자가 `cast` 라고 적었고, 그 낱말이 곧 «여기서 값이 변할 수 있다» 는 표시다.

(3-1) **부동소수점 타입으로 가는 `cast`** 는 — 정수에서든 다른 부동소수점 타입에서든 — 대상 타입에서 **가장 가까운 값**을 내고,
      둘이 똑같이 가까우면 끝자리가 짝수인 쪽을 낸다. 반올림은 **한 번**이다 — 정수를 `f32` 로 바꿀 때 `f64` 를 거쳐 두 번
      반올림하지 아니한다. 대상 타입의 가장 큰 유한값을 넘어 반올림되는 값은 같은 부호의 무한대가 되고, NaN 은 NaN 이다.
      이 변환은 (2) 의 트랩을 하지 아니한다 — 부동소수점 타입에는 넘친 값이 갈 무한대가 있다. `f32` 에서 `f64` 로는 값이
      그대로다. `cast f32 <f64 1e300>` 은 `+∞` 이고, `cast f32 <u64 16777217>` 은 `16777216` 이다.

(3a) **`usize` · `idiff` 와 다른 정수 타입 사이**는 `cast` 로만 건넌다(⟦§6.2⟧ (3-3)). 이 변환은 구현의 폭에 따라 넓히기이기도
      좁히기이기도 하므로 `cast` 가 그 철자다 — 값이 들어가면 그대로 내고, 들어가지 않으면 (2) 대로 트랩한다. 폭이 같거나
      넓어지는 구현에서 이 `cast` 는 검사를 남기지 아니한다.

(4) **참거짓에서 정수로**는 `cast` 로 간다 — `cast <정수 타입> <참거짓>` 은 참이면 `1`, 거짓이면 `0` 이다. 그 값은 어느
      정수 타입에도 들어가므로 (2) 의 트랩은 일어나지 아니한다. 부동소수점 타입은 이 변환의 대상이 아니다(`E-TYPE-KIND`).

(4a) **정수에서 참거짓으로** 가는 `cast` 는 없다 — `bool` 은 `cast` 의 대상이 될 수 없다(`E-TYPE-KIND`). 무엇을 묻는지를
      적는다: `ne n. 0 .` 또는 `eq n. 0 .`. 수의 어느 값이 참인지는 그 물음이 정한다.

(4b) 참거짓은 `widen` 의 표(⟦§6.2.5⟧ (4))에 없다 — `widen <정수 타입> <참거짓>` 은 거부된다(`E-WIDEN-KIND`). 참거짓을 수로
      바꾸는 철자는 `cast` 하나다.

```lowent 예제: 참거짓을 수로 · 결과: big(5) = 1 · big(1) = 0 · count_big(5, 7) = 2
module ex_bool_cast .

fn big input a u64 . output u8 . do
  return cast u8 gt a. 2 . . .
end .

fn count_big input a u64 . input b u64 . output u64 . do
  return add cast u64 gt a. 2 . . cast u64 gt b. 2 . . . .
end .
```

```lowent-거부: 수를 참거짓으로 바꾸는 cast 는 없다 · E-TYPE-KIND
module ex_cast_to_bool .
fn nonzero input n u64 . output bool . do
  return cast bool n. . .     rem 무엇을 묻는지 적는다 — `ne n. 0 .`
end .
```

(5) **열거 값은 수가 아니다.** 수를 받는 자리 — 수로 선언된 이름 · 칸 · 인자 · 반환, 셈, 수와의 견줌, 첨자, 비트 연산, 넓히기 ·
      좁히기 — 에 열거 값을 두면 번역이 거부되고(`E-TYPE-KIND` · `E-TYPE-LET` · `E-TYPE-RETURN` · `E-TYPE-ARG` · `E-WIDEN-KIND`), 열거를
      받는 자리에 수를 두는 것도 리터럴까지 거부된다. 갈래의 번호(⟦§6.2.7⟧ (2c))가 필요하면 `cast <정수 타입> <열거 값>` 으로 적는다 —
      번호가 그 타입에 들어가지 않으면 (2) 대로 트랩한다. 같은 열거의 두 값은 `eq` · `ne` 로, 그리고 `lt` · `le` · `gt` · `ge` 로 견줄 수
      있다 — 크기는 번호의 차례이고, 번호는 선언된 차례대로 오르므로 선언의 차례와 같다. 다른 열거의 값끼리는 견주지 아니한다(`E-TYPE-KIND`).

(5a) **수에서 열거로**는 `cast <열거> <정수>` 로 간다 — 그 번호를 가진 갈래를 낸다. 어느 갈래의 번호도 아닌 수이면 **트랩한다**
      (`E-VM-CAST`). 파일이나 선에서 읽은 수를 열거로 되돌리는 자리가 이것이다. 원천은 정수여야 한다(`E-TYPE-KIND`).

(5b) 값을 지닌 갈래(⟦§6.2.19⟧)가 하나라도 있는 열거는 `cast` 의 원천도 대상도 될 수 없다(`E-TYPE-KIND`). 번호 하나로는 그 값이 다
      말해지지 않는다 — 어느 갈래인지는 `isa` · `match` 로 묻고, 값은 `<열거>.<갈래> …` 로 짓는다.

```lowent 예제: 갈래의 번호는 cast 로 읽는다 · 결과: code_of_blue() = 3 · same() = 1
module ex_enum_cast .

enum color do
  red .
  green .
  blue .
end .

fn code input c color . output u8 . do
  return cast u8 c. . .
end .

fn code_of_blue output u8 . do
  return code blue. . .
end .

fn same output u8 . do
  return cast u8 eq green. green. . . .
end .
```

```lowent-거부: 열거 값을 수로 낸다 · E-TYPE-RETURN
module ex_enum_as_number .

enum color do
  red .
  green .
end .

fn code input c color . output u8 . do
  return c. .     rem 갈래의 번호는 `cast u8 c. .` 로 읽는다
end .
```

```lowent 예제: 읽은 수를 열거로 되돌리고 범위로 거른다 · 결과: kind_of(12) = 1 · kind_of(21) = 2 · round_trip(102) = 102
module ex_enum_from_number .

enum item do
  weapon_start 10 .
  sword .
  stick .
  weapon_end .
  tool_start 20 .
  hammer .
  tool_end .
end .

rem 1 = 무기 · 2 = 도구 — 같은 열거의 값은 크기로 견준다
fn kind_of input n u8 . output u8 . do
  let it item cast item n. . .
  if and gt it. weapon_start. . lt it. weapon_end. . . do return 1 . end .
  if and gt it. tool_start. . lt it. tool_end. . . do return 2 . end .
  return 0 .
end .

enum hangul do
  ga 11 .
  na .
  da 101 .
  ra .
end .

fn round_trip input n u32 . output u32 . do
  return cast u32 cast hangul n. . . .
end .
```

```lowent-거부: 다른 열거의 값끼리 견준다 · E-TYPE-KIND
module ex_enum_cross_order .

enum color do
  red .
  green .
end .

enum size do
  small .
  large .
end .

fn f input c color . input s size . output bool . do
  return lt c. s. . .
end .
```

```lowent-거부: 열거로 셈한다 · E-TYPE-KIND
module ex_enum_arith .

enum level do
  low .
  high .
end .

fn next input l level . output u8 . do
  return add l. 1 . .
end .
```

## 6.2.17 글자를 담는 것 — 문자열은 타입이 아니다

(1) 이 언어에는 **문자열 타입이 없다.** 글자를 담는 것은 바이트의 조각(`slice u8`)이며,
      그것이 전부다.

(2) 그러므로 **길이가 진실이다.** 문자열의 끝을 알려 주는 표식(널 바이트)은 값의 일부가
      아니며, 길이를 세기 위해 바이트를 훑는 일은 일어나지 아니한다.

> [!산문]
> 널로 끝나는 문자열은 길이를 **값 안에 숨긴** 설계다. 그래서 길이를 알려면 훑어야 하고,
> 훑다가 표식이 없으면 그 너머를 읽는다 — 실제로 가장 흔한 메모리 사고가 여기서 났다.
> 조각은 길이를 **밖에 들고 다니므로** 그 사고가 설 자리가 없다.

(3) 씨와 만나는 자리에서만 널로 끝나는 꼴이 필요하다(⟦§6.9.2⟧). 그것은 **경계에서 짓는
      모양**이지 이 언어가 지닌 타입이 아니다.

(4) 글자의 다룸 — 자르기·찾기·이어 붙이기·유니코드 검사 — 은 **라이브러리의 일**이다
      (⟦§9.5⟧). 처리기는 조각과 바이트만 안다.

## 6.2.18 뜻이 없는 타입 이름

(1) 어떤 이름은 **받아들여지되 뜻이 없다.** 그런 이름을 시그니처에 적으면 처리기는
      경고한다(`W-NOT-YET`). 그 이름들은 부록 A.9 (2) 에 모여 있다 — `byte` · `char` · `str` ·
      `string` · `bytes_view` · `atomic` 과 같은 것들이다.

(2) 뜻이 없다는 것은 **처리기가 그 이름이 담는 값의 모양을 모른다**는 말이다. 크기도, 배치도,
      그 값에 할 수 있는 일도 정해지지 않았으므로, 그 이름에 기대는 검사는 **서지 아니한다**.

> [!주의]
> 이 자리가 **말해야 하는** 까닭이 여기에 있다. 번역은 통과하고 답도 나오므로, 서지 않은
> 검사는 어디에도 드러나지 않는다. **조용히 빠진 것은 아무도 못 찾는다** — 그래서 처리기가 말한다.

(3) 이름에 뜻을 주는 길은 둘이다. **바탕이 되는 타입을 직접 적거나**, 그 이름을 선언하는
      것이다(`type str option u64 .`). 선언한 뒤에는 뜻이 있으므로 경고하지 아니한다.

```lowent 예제: 뜻 없는 이름은 경고를 받되 거절되지는 않는다 · 결과: f() = 1
module ex_name_only .

rem `str` 은 내장이 아니다 — 뜻을 주지 않으면 W-NOT-YET 을 받는다. 여기서는 선언하여 뜻을 주었다.
type str option u64 .

fn f input s str . output u8 . do return 1 . end .
```

## 6.2.19 값을 지닌 갈래 — 짓기와 해체

(1) `enum` 의 갈래는 값을 지닐 수 있다. 갈래를 적을 때 지닐 것의 이름과 타입을 함께
      적는다.

(2) 그런 값을 짓는 모양은 `<열거>.<갈래>` 이며, 갈래가 지니기로 한 것을 **모두** 준다.
      모자라면 거부된다(`E-ENUM-ARITY`) — 조용히 반만 지은 값을 만들지 아니한다.

(2a) 준 값은 저마다 그 갈래가 적은 타입이어야 한다 — op 의 인자와 같이 견준다(`E-TYPE-ARG` · 리터럴이 들어가지 않으면
      `E-TYPE-WIDTH`). `u8` 을 지니는 갈래에 `300` 을 주면 거부된다.

(3) 값을 지닌 열거를 다루는 길은 둘이다.

> [!표] 값을 지닌 갈래를 다루는 두 op
> #table(columns: (auto, auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*op*], [*모양*], [*무엇을 하나*],
> [`isa`], [`isa <값> <갈래>`], [지금 그 갈래인가를 묻는다],
> [`payload`], [`payload <값> <갈래> <이름>`], [그 갈래가 지닌 것을 읽는다],
> )

(4) 없는 갈래를 부르면 거부되고(`E-ENUM-NOVARIANT`), 그 갈래가 지니지 않는 이름을
      읽으려 하면 거부된다(`E-ENUM-NOFIELD`). 둘 다 **번역할 때** 판정된다 — 갈래와
      이름은 소스에 적혀 있으므로 실행을 기다릴 까닭이 없다.

(5) 갈래가 여럿인 열거에서 `payload` 는 **먼저 그 갈래임이 좁혀진 뒤에만** 쓸 수 있다
      (`E-ENUM-UNCHECKED`). 좁히는 것은 `isa` 이며, 보통 `guard isa <값> <갈래> else …`
      로 적는다.

(5a) 이미 **다른 갈래**로 좁혀진 자리에서 `payload` 을 쓰는 것도 거부된다
      (`E-ENUM-VARIANT`) — 그 자리에서는 다른 갈래임이 이미 증명되었으므로, 그 `payload` 는
      **틀린 것을 읽는다.**

(5b) 갈래가 지니는 것의 타입은 **낱말 하나로 적는다**(`E-ENUM-PAYLOAD`). 갈래 한 줄에는 칸 사이를 가르는 표시가
      없어서, 여러 낱말로 적는 타입(`slice u8` · `option t` · `owned t` · `ref t`)은 어디서 끊기는지 정해지지
      아니하기 때문이다. 이것은 철자의 제한이지 크기의 제한이 아니다 — 지니는 값의 크기는 묻지 아니한다.
      여러 낱말 타입은 그것을 칸으로 가진 구조체에 이름을 붙여 그 이름으로 적는다.

> [!산문]
> (5) 가 하는 일은 「없는 것을 읽는 일」을 막는 것이다. 좁히지 않고 읽으면 그 값이 그
> 갈래일 때만 맞고 아닐 때는 **엉뚱한 바이트**를 읽는다 — 그것은 답이 틀리는 것이 아니라
> 답이 **어쩌다 맞는** 것이며, 이 언어가 가장 싫어하는 모양이다.

```lowent 예제: 여러 낱말 타입은 이름 붙인 구조체로 지닌다 · 결과: f([1,2,3]) = 3 · g() = 10
module ex_enum_named_payload .

struct bytes do
  b slice u8 .
end .

struct pt do
  x u64 .
  y u64 .
  z u64 .
end .

enum msg do
  data d bytes .
  dot p pt .
  blank .
end .

fn size_of_data input m msg . output usize . do
  guard isa m. data . else return 0 . .
  let d bytes payload m. data d . .
  return len field d. b . . .
end .

export fn f input s slice u8 . output usize . do
  let m msg msg.data lit bytes do b s. . end . . .
  return size_of_data m. . .
end .

export fn g output u64 . do
  let m msg msg.dot lit pt do x 1 . y 2 . z 7 . end . . .
  guard isa m. dot . else return 0 . .
  let p pt payload m. dot p . .
  return add add field p. x . field p. y . . field p. z . . .
end .
```

(6) 열거가 자기 자신을 값으로 지니면 크기가 정해지지 아니하므로 거부된다
      (`E-ENUM-INFINITE`). 되풀이되는 구조는 **사이에 무언가를 두어** 짓는다.

> [!산문]
> 값을 지닌 갈래는 새 짜임이 아니다. 갈래를 가리키는 칸 하나와 갈래가 지닌 것을 담은
> 묶음이 있을 뿐이며, 짓는 것은 묶음 짓기이고 읽는 것은 칸 읽기다. 그래서 이 기능은
> **새 기계 명령을 하나도 늘리지 아니했다** — 이미 있던 것으로 낮아지므로 두 뒤끝
> 모두에서 저절로 돌았다.

(7) **타입 매개변수를 받는 열거.** 구조체와 같이(⟦§6.8⟧) 열거도 블록의 첫 줄들에 `input comptime <이름> type .` 을 적어 타입을
      매개변수로 받는다. 갈래가 지니는 것의 타입 자리에 그 이름을 쓴다. 타입 자리에서는 열거의 이름과 타입 인자를 괄호로 싸서 적는다 —
      `(pick u64)` · `(either u8 pt)` · `(pick (pick u8))`. 타입 인자가 다르면 다른 타입이다(`E-TYPE-INSTANCE`).

(7a) 짓는 낱말 `<열거>.<갈래>` 에는 타입 인자를 적지 아니한다. 어느 타입인지는 **값이 놓이는 자리에 적힌 타입**이 정한다 — 그 타입을 적은
      바인딩의 값, 그 타입을 `output` 으로 적은 op 의 `return`, 그 타입의 `input` 에 주는 인자, 그 타입으로 묶은 이름의 `set`, 그 타입을 지니는
      갈래에 주는 값, 그 타입으로 선언된 구조체 칸에 `lit <구조체> do … end` 로 주는 값. 준 값의 타입에서 되짚지 아니한다(⟦§6.8⟧ (3)). 그 밖의 자리에 놓인 짓는 낱말은 거부된다(`E-ENUM-GENERIC`) — 이름에 먼저
      묶는다.

(7b) `isa` · `payload` · `match` 는 갈래의 이름을 그대로 쓴다. 한 열거의 인스턴스들은 갈래의 이름과 차례를 함께 갖는다.

(7c) 타입 인자를 받는 op(⟦§6.8⟧)에 이 타입을 인자로 줄 때는 인자 자리의 꼴로 적는다 — 낱말 하나인 타입을 `u8.` 로 주듯
      `get_or pick u8. . c. d. .` 이다. 이것은 타입 자리의 `(pick u8)` 과 같은 타입이다.

(7d) 갈래의 이름이 `some` · `none` · `ok` · `error` 여도 그 열거의 갈래다. `match` 가 가르는 값이 그 이름의 갈래를 가진 열거면
      `case some …` 은 그 갈래를 고르고, `option` · `result` 의 꼴로 읽지 아니한다.

```lowent 예제: 타입 인자를 받는 열거 · 결과: f(5) = 11 · f(0) = 1
module ex_enum_generic .

enum pick do
  input comptime t type .
  has v t .
  nothing .
end .

fn val input p (pick u64) . output u64 . do
  guard isa p. has . else return 0 . .
  return payload p. has v . .
end .

fn mk input x u64 . output (pick u64) . do
  guard gt x. 0 . else return pick.nothing . . .
  return pick.has x. . .
end .

export fn f input x u64 . output u64 . do
  var q (pick u64) mk x. . .
  set q. pick.has add x. 1 . . .
  return add val q. . val pick.has x. . . . .
end .
```

```lowent-거부: 짓는 낱말이 놓인 자리가 타입을 말하지 않는다 · E-ENUM-GENERIC
module ex_enum_generic_where .

enum pick do
  input comptime t type .
  has v t .
  nothing .
end .

fn f output bool . do
  return isa pick.has 3 . has . .
end .
```

## 6.2.20 흩어진 조각을 하나로 보기 — `segments`

(1) 이어져 있지 않은 여러 조각을 **하나의 눈**으로 볼 수 있다. 뒤에 놓인 바이트와,
      그 안에서 어디부터 얼마인지를 적은 서술자 둘로 이루어진다.

> [!표] 흩어진 조각을 다루는 op
> #table(columns: (auto, auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*op*], [*모양*], [*무엇을 하나*],
> [`view_segments`], [`view_segments <바이트> <서술자>`], [둘을 묶어 하나의 눈을 만든다],
> [`segview.piece_count`], [`segview.piece_count <눈>`], [조각이 몇인지 센다(표준 모듈 `segview`)],
> [`segview.piece_at`], [`segview.piece_at <눈> <번호>`], [그 번호의 조각을 조각(slice)으로 준다(표준 모듈 `segview`)],
> )

(1a) 눈은 칸 `back`(뒤의 바이트)과 `descs`(서술자)를 든 묶음이다. 조각의 수와 번호의 조각은 그 칸을 읽고 잘라내는 것으로
      쓰이므로 언어의 연산이 아니라 표준 모듈 `segview` 의 op 이다(⟦§9.3⟧).

(2) 서술자는 「어디부터」와 「얼마」의 짝을 담은 조각이다. 그러므로 이 셋은 **새 타입도
      새 기계 명령도 늘리지 아니한다** — 묶음 짓기와 칸 읽기와 잘라내기로 낮아진다.

> [!산문]
> 흩어진 조각을 다루는 길이 없으면, 쓰는 사람은 그것을 **한 자리에 모으는** 수밖에 없다.
> 모으는 일은 베끼는 일이고, 베끼지 않아도 되는 곳에서 베끼는 것이 이 언어가 없애려는
> 비용이다. 눈을 주면 베낌이 사라진다.

## 6.2.21 미리 끌어오기 — `prefetch`

(1) `prefetch <조각> <번호>` 는 그 자리의 바이트를 **곧 쓸 것**이라고 기계에 알린다.

(2) 이것은 **힌트일 뿐**이다. 값을 남기지 아니하고, 프로그램의 뜻을 바꾸지 아니하며,
      기계가 무시해도 답은 같다.

> [!주의]
> 힌트는 **틀려도 프로그램이 틀리지 않는** 것만 힌트다. 뜻을 바꾸는 것은 힌트가 아니라
> 명령이며, 그런 것은 이 자리에 오지 아니한다.

## 6.2.22 타입이 맞는다는 것

(1) 값을 두는 모든 자리에서 값의 타입은 그 자리가 적은 타입과 **같아야** 한다.

> [!표] 타입이 어긋나는 자리
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*진단*], [*어디에서*],
> [`E-TYPE-LET`], [`let` 으로 묶을 때 — 주는 값이 적은 타입과 다르다],
> [`E-TYPE-VAR`], [`var` 로 묶을 때 — 같은 어긋남이되 자리가 다르다],
> [`E-TYPE-SET`], [고쳐 쓸 때 — 새 값이 그 이름의 타입과 다르다],
> [`E-TYPE-RETURN`], [돌려줄 때 — 돌려주는 것이 op 이 적은 것과 다르다],
> [`E-TYPE-ARG`], [건넬 때 — 인자가 매개변수와 다르다],
> [`E-TYPE-FIELD`], [**만들 때** — 없는 칸을 주거나, 칸의 값이 적은 타입과 다르거나, 칸을 빠뜨렸다],
> [`E-TYPE-TRY`], [`try` 할 때 — 벗겨 낼 것이 없는 값이다],
> )

(2) 묶음과 열거는 `struct <이름> do … end .` · `enum <이름> do … end .` 로 선언한다. 다른 모양으로
      선언하려 하면 거부된다(`E-TYPE-DECL`).

(3) 칸의 배치가 같아도 **이름이 다르면 다른 묶음**이다(`E-TYPE-STRUCT`, ⟦§8.9⟧).

> [!산문]
> 이 표의 일곱은 모두 같은 문장의 다른 자리다 — *"여기 오는 것의 타입은 이것이다"* 를
> 소스가 적었고, 처리기는 그 적힌 것과 실제를 견준다. 자리마다 진단을 따로 두는 까닭은
> **어디에서 어긋났는지**가 고치는 사람에게 가장 필요한 사실이기 때문이다.

## 6.2.23 칸을 적는 꼴

(1) 묶음의 칸은 **이름 다음에 타입**이다(`x u64 .`). 그 꼴이 아니면 거부된다
      (`E-FIELD-FORM`).

(2) 칸을 읽을 때는 `field <값> <이름> …` 으로 적는다. 점을 붙여 읽는 옛 철자는
      이 언어에 없다(`E-FIELD-GLUED`).

(3) `vec` 과 가림막은 **값 그 자체**이며, 가리키거나 빌리는 표지를 붙일 수 없다
      (`E-VEC-QUAL`). 그 레인들은 낱말 안의 자리이지 메모리의 자리가 아니다.

```lowent-거부: 칸은 이름 다음에 타입이다 · E-FIELD-FORM
module ex_field_form .

struct p do
  x .              rem 타입이 없다
end .

fn f output u8 . do return 1 . end .
```

## 6.2.24 임의 폭 정수 — `bits`

(1) `type <이름> bits <수> .` 은 그 수만큼의 비트를 가진 정수 타입을 만든다. 폭은
      **1 부터 64 까지**다. 폭이 없거나 이 밖의 수이면 거부된다(`E-BITS-WIDTH`).

(2) 폭은 2 의 거듭제곱일 필요가 없다 — `bits 3` 도 `bits 10` 도 선다.

(3) `bits N` 은 **부호 없는 정수**이고, 그 값은 0 부터 2^N − 1 까지다. 폭이 같은 두 `bits` 는 이름이 달라도 같은 타입이다. `bits 8` ·
      `bits 16` · `bits 32` · `bits 64` 는 `u8` · `u16` · `u32` · `u64` 와 같은 타입이다. 이름만 다르고 뜻까지 갈라야 하면 `newtype k bits 10 .`
      으로 적는다(⟦§6.2.9⟧ (2c)).

(4) 정수의 규칙은 폭 자리에 N 을 넣은 그대로다. 값을 잃지 않는 쪽 — 더 넓은 부호 없는 정수, N 보다 넓은 부호 있는 정수 — 으로는 그대로
      들어가고(⟦§6.2.5⟧), 더 좁은 자리에는 들어가지 않는다(`E-TYPE-WIDTH`). 리터럴은 값이 0 부터 2^N − 1 안이어야 한다. 셈은 N 비트로
      하며, 넘치면 `u8` 이 넘칠 때와 같다(⟦§6.3.6⟧).

(5) 변환의 대상이 `bits N` 이면 «들어가는가» 를 N 비트로 잰다(⟦§6.2.16⟧). `cast` 와 `narrow` 는 들어가지 않으면 멈추고, `narrow_wrap` 은
      아래 N 비트를 남기고, `narrow_sat` 은 0 이나 2^N − 1 을 주고, `narrow_try` 는 `none` 을 준다.

> [!표] `type ten bits 10 .` 의 자리에 값을 넣을 때
> #table(columns: (auto, 1fr), stroke: 0.5pt + rgb("#bbb"), inset: 6pt,
> [*적은 것*], [*답*],
> [`let a ten 1023 .`], [선다. 1024 는 거부된다(`E-TYPE-WIDTH`)],
> [`let a ten x. .` (`x` 는 `u8`)], [선다 — `u8` 의 값은 모두 열 비트에 든다],
> [`let a ten x. .` (`x` 는 `u16`)], [거부된다(`E-TYPE-WIDTH`) — 5000 일 수 있다],
> [`let a ten narrow ten x. . .` (`x` 는 `u16`)], [선다. 300 이면 300 이고, 1024 이상이면 멈춘다],
> [`let a ten narrow_wrap ten x. . .`], [3000 이면 952 (3000 을 1024 로 나눈 나머지)],
> [`let a ten narrow_sat ten x. . .`], [3000 이면 1023],
> )

```lowent 예제: 열 비트에 담는다 — 좁히는 낱말마다 답이 다르다 · 결과: put(300) = 300 · low(3000) = 952 · top(3000) = 1023 · or0(3000) = 0 · inc(1023) = 0
module ex_bits .

type ten bits 10 .

fn put input x u16 . output ten . do return narrow ten x. . . end .
fn low input x u16 . output ten . do return narrow_wrap ten x. . . end .
fn top input x u16 . output ten . do return narrow_sat ten x. . . end .
fn or0 input x u16 . output ten . do return value_or narrow_try ten x. . 0 . . end .
fn inc input a ten . output ten . do return wrap_add a. 1 . . end .
```

```lowent-거부: 더 넓은 정수는 그대로 들어가지 않는다 — (4) 를 시험한다 · E-TYPE-WIDTH
module ex_bits_wide .

type ten bits 10 .

fn f input x u16 . output ten . do return x. . end .      rem x 는 5000 일 수 있다
```

```lowent-거부: 리터럴도 잰다 — (4) 를 시험한다 · E-TYPE-WIDTH
module ex_bits_lit .

type ten bits 10 .

fn f output ten . do return 1024 . end .
```

```lowent-거부: 폭은 1 부터 64 까지다 — (1) 을 시험한다 · E-BITS-WIDTH
module ex_bits_range .

type big bits 65 .

fn f input a big . output big . do return a. . end .
```

(6) 구조체의 칸은 `bits N` 일 수 있다. 다만 N 이 8 · 16 · 32 · 64 가 아니면 그 칸에는 정해진 바이트 표현이 없다. 그런 칸이 있는 구조체에는
      `view` · `encode` · `size_of` 를 쓰지 못한다(`E-IR-UNDEF` · ⟦§6.2.13⟧ (8)).

(7) N 이 8 · 16 · 32 · 64 가 아닌 `bits N` 을 줄 · 벡터 · 채널의 원소로 쓰는 것 — `slice ten` · `array 4 ten` · `vec 4 ten` — 은 **아직 짓지
      않았다.** 적으면 거부된다(`E-TYPE-UNBUILT`). 원소는 그 값을 담는 기계 정수(`slice u16`)로 두고, 꺼낼 때 `narrow ten` 을 적는다.

```lowent-거부: `bits` 를 원소로 쓰는 것은 아직 짓지 않았다 — (7) 을 시험한다 · E-TYPE-UNBUILT
module ex_bits_elem .

type ten bits 10 .

fn f input s slice ten . output usize . do return len s. . . end .
```

> [!산문]
> 바이트를 `bits 10` 으로 바로 읽지 못하는 까닭은 `bool` 과 같다. 두 바이트에는 65535 까지 들어 있을 수 있는데 `bits 10` 의 값은 1023 까지다.
> 그대로 읽으면 그 타입에 없는 값이 생긴다. `u16` 으로 읽고 `narrow` 를 적으면 그 자리에서 잰다.

> [!주의]
> 폭이 기계의 낱말과 어긋나면 **빠름은 보장되지 아니한다.** 이 언어가 보장하는 것은
> **정확함**이다 — `bits 10` 은 열 비트로 셈한 답을 주되, 그것이 열여섯 비트 셈보다
> 빠르다고 말하지 아니한다. 비용이 보이지 않는 자리를 만들지 않으려면, 보장하지
> 않는 것을 **보장하지 않는다고 적어야** 한다.

## 6.2.25 정했으되 짓지 않은 타입 낱말 — `c8`…`c64` · `b8`…`b128` · `list` · 겹치는 합 · 자식 영역

(1) 이 조항의 낱말은 ⟦§6.9.4⟧ 의 넷처럼 **뜻이 정해져 있되 처리기가 아직 짓지 않은** 것이다. 철자가 정해진 셋(아래 (2) ~ (4))은
      타입 자리에 쓰면 번역이 거부된다(`E-TYPE-UNBUILT`) — 받아서 뜻 없는 이름으로 두거나 다른 타입으로 돌리지 아니한다. 셋 모두
      예약어가 아니다: 저자가 그 이름의 타입을 선언하면(`type c8 u8 .`) 그 선언이 서고, 같은 이름의 지역 · op 도 선다.

(2) `c8` · `c16` · `c32` · `c64` 는 **글자의 부호 단위**(code unit)다 — 그 수만큼의 비트로 된, 어떤 인코딩의 한 단위. 수가 아니므로
      셈하지 아니한다. 정수와 오가는 것은 `cast` 로만이다(⟦§6.2.16⟧).

(3) `b8` · `b16` · `b32` · `b64` · `b128` 은 **속을 모르는 바이트 덩이**다 — 그 수만큼의 바이트이고, 정렬은 크기다. 셈도 견줌도 없이
      옮기고 베끼기만 한다. 수나 구조로 읽으려면 창(⟦§6.2.13⟧)을 거친다.

(4) `list` 는 **원소마다 타입이 다를 수 있는 목록**이다. 원소마다 그 타입의 표지와 값의 자리를 지니며, 핸들로만 닿는다(값으로 놓이는
      확정 타입이 아니다). 그 목록의 원소를 쓰는 op 은 표지로 갈래를 고른다.

(5) **겹치는 합** — 같은 자리에 갈래 가운데 하나를 놓는 타입이며, 크기는 가장 큰 갈래의 것이다. 철자는 짓을 때 정한다: 원안의 `union`
      은 언어가 짧은 낱말을 저자에게 남긴다는 규칙(⟦§6.3.3⟧ (1e) — 집합의 합도 `bitset_union` 이다)과 부딪친다. 그래서 이 갈래는 낱말로
      거부되지 않는다.

(6) **자식 영역** — 다른 영역에서 깎아 낸 영역이며, 부모가 끝날 때 함께 끝난다(어휘 블록이 끝날 때가 아니다). 깎아 내는 것은 새
      메모리를 얻지 않으므로 `alloc` 효과가 아니다(⟦§8.13⟧). 원안의 철자(`child_of`)는 지금 문법에 자리가 없으므로, 철자는 짓을 때 정한다.

(7) **유예.** 이 낱말들은 쓰임이 나올 때 짓는다. 다른 길이 그 쓰임을 다 채워 **필요 없다고 보이면 버린다.** 지금 그 쓰임을 맡은 것:
      부호 단위는 정수(`u8` · `u16` · `u32`)와 라이브러리 `utf8` · `utf16` · 바이트 덩이는 `slice u8` · `array N u8` 과 창 · `list` 는
      값을 담는 열거(⟦§6.2.7⟧) · 겹치는 합은 값을 담는 열거 · 자식 영역은 얼로케이터(⟦§8.13⟧). 짓을지 버릴지는 소유자가 정한다. 그때까지
      이 조항은 남고 처리기는 (2) ~ (4) 의 낱말을 계속 알아본다.

```lowent-거부: 아직 짓지 않은 타입 낱말 · E-TYPE-UNBUILT
module ex_unbuilt_type .

fn f input x c8 . output u64 . do
  return 0 .
end .
```

> [!참고]
> 출처는 RFC-0002 §T3 · §S · §LIST(부호 단위 · 바이트 덩이 · 겹치는 합 · 이질 목록)와 RFC-0004(자식 영역)다. 두 RFC 는 채택된 뒤 보관됐는데,
> 이 낱말들은 정본으로 옮겨지지 않았다(2026-11-11 훑기 F5). 소유자는 ⟦§6.9.4⟧ 와 같이 «정식으로 넣되, 차후 불필요하게 되면 버린다고 명시해서
> 계속 추적» 하기로 했다(2026-11-12). RFC-0002 스스로 «`union` 이 정말로 필요한 자리가 나오는지(지금은 값을 담는 열거가 그 자리를 덮는다)»
> 를 남은 물음으로 적었다.

## 6.2.26 타입에 괄호를 쓰는 자리와 쓰지 않는 자리

(1) 타입에는 끝을 알리는 점이 없다(⟦§6.1.6⟧ (2e)). 그래서 타입이 어디서 끝나는지는 그 낱말들만으로 정해져야 한다.
      **저자가 선언한 타입이 타입 인자를 받으면, 이름과 인자를 함께 괄호로 싼다.** 그 밖의 타입에는 괄호가 들지 않는다.

| 타입 | 괄호 | 적는 법 |
|---|---|---|
| 낱말 하나인 타입 — 내장 타입 · 인자를 받지 않는 저자의 타입 | 쓰지 않는다 | `u64` · `bool` · `point` |
| 내장 생성자로 지은 타입 | 쓰지 않는다 | `slice u8` · `option u64` · `result u64 perr` · `array 3 array 4 u8` · `mut slice u8` |
| 인자를 받는 저자의 타입 | **쓴다** | `(box u64)` · `(pair u64 u8)` · 다른 모듈의 것은 `(vecgen.vec u32 allocs.heap_bytes)` |
| 그 타입이 다른 타입 안에 들 때 | **쓴다** — 겹마다 | `option (box u64)` · `mut (box u64)` · `(pair (box u64) u8)` |
| 오류 타입을 적지 않은 `result` 뒤에 값이나 다른 타입이 올 때 | **쓴다** | `let r (result u64) k. .` |
| 값 자리에 적는 타입 인자 | 쓰지 않는다 — **점으로 닫는다** | `bytes_of u64. .` · `bytes_of box u64. . .` |

(2) (1) 은 타입이 서는 모든 자리에서 같다: `input` · `output` · `let` · `var` · `lit` · 구조체의 칸 · 열거의 갈래 · `type` · `newtype` ·
      트레이트의 서명. 뒤에 점이 와서 글만으로 뜻이 정해지는 자리(`input b box u64 .`)에서도 괄호를 뺄 수 없다. 괄호가 없거나, 괄호 안의
      인자 수가 선언과 다르면 적합하지 아니하다(`E-FORM-UNEXPECTED`).

(2a) 처리기는 같은 파일에 선언된 타입의 인자 수를 견준다. 다른 모듈의 타입이면 모자란 인자는 모르는 타입으로(`E-TYPE-UNDEF`) 거부된다.
      남는 인자는 지금의 처리기가 잡지 못할 수 있다.

(3) 괄호를 써도 되는 타입에 괄호를 두르는 것(`(slice u8)` · `(option (box u64))`)은 적합하며 뜻이 같다.

(4) 저자의 타입에 주는 인자는 **온전한 타입 하나**다. 낱말이 여럿인 내장 타입도 그대로 적는다: `(box slice u8)` · `(box option u64)` ·
      `(pair u8 slice u8)`. 내장 타입은 낱말마다 뒤에 올 것이 정해져 있으므로 인자가 어디서 끝나는지 글만으로 안다. 안쪽에 괄호를 더한
      `(box (slice u8))` 은 같은 타입이다((3)). 덜 적은 타입(`(box slice)`)은 적합하지 아니하다(`E-FORM-UNEXPECTED`).

(4a) 인자의 낱말이 하나라도 다르면 **다른 타입이다**. `(box slice u8)` 의 값은 `(box slice u32)` 나 `(box mut slice u8)` 의 자리에 가지 못한다
      (`E-TYPE-INSTANCE`). `type` 으로 붙인 이름을 준 것은 그 이름대로 하나의 타입이다: `type maybe_u64 option u64 .` 일 때
      `(box maybe_u64)` 와 `(box option u64)` 는 서로 다르다. 낱말 하나인 타입의 이름도 같다.

(4b) op 을 부를 때 값 자리에 주는 타입 인자는 낱말마다 점으로 닫는다: `put slice u8. . s. .` · `put result slice u8. . perr. . r. .`. 크기를 묻는
      내장 연산(`size_of`)에 크기가 정해지지 않은 타입이 인자로 들어오면, 손으로 적은 때와 같이 거부된다(`E-IR-UNDEF`).

(4c) **아직 지원하지 않는 것** — `matrix` · `fn` · `unsafe_fn` · `cap` · `region` · `object` 로 시작하는 타입은 인자로 줄 수 없다
      (`E-TYPE-UNBUILT`). 그 타입의 칸을 가진 구조체를 선언하고 그 구조체의 이름을 준다.

```lowent 예제: 괄호가 드는 타입과 들지 않는 타입 · 결과: all() = 84
module ex_type_paren .

struct point do
  x u64 .
  y u64 .
end .

struct box do
  input comptime t type .
  v t .
end .

fn bytes_of input comptime t type . output u64 . do
  return cast u64 size_of t . . .
end .

fn first input p point . input xs slice u8 . output u64 . do
  return add field p. x . widen u64 idx xs. 0 . . . .
end .

fn open_box input b (box u64) . output u64 . do
  return field b. v . .
end .

fn all output u64 . do
  let p point lit point do x 1 . y 2 . end . .
  let b (box u64) lit (box u64) do v 10 . end . .
  let r u64 add first p. "A" . open_box b. . . .
  return add r. bytes_of box u64. . . . .
end .
```

```lowent-거부: 인자를 받는 타입에 괄호가 없다 · E-FORM-UNEXPECTED
module ex_type_no_paren .

struct box do
  input comptime t type .
  v t .
end .

fn open_box input b box u64 . output u64 . do
  return field b. v . .
end .
```

```lowent-거부: `output` 에서도 같다 — 괄호가 없으면 «이름이 box 인 u64» 로 읽힐 글이다 · E-FORM-UNEXPECTED
module ex_type_output_name .

struct box do
  input comptime t type .
  v t .
end .

fn make output box u64 . do
  return lit (box u64) do v 7 . end . .
end .
```

```lowent 예제: 이름을 하나 주어 넘긴다 — (4a) 의 길 · 결과: total() = 10
module ex_type_arg_wrap .

struct box do
  input comptime t type .
  v t .
end .

struct text_ref do
  bytes slice u8 .
end .

type maybe_u64 option u64 .

fn text_len input b (box text_ref) . output u64 . do
  return cast u64 len field field b. v . bytes . . . .
end .

fn or_zero input b (box maybe_u64) . output u64 . do
  return value_or field b. v . 0 . .
end .

fn total output u64 . do
  let r text_ref lit text_ref do bytes "abc" . end . .
  let t (box text_ref) lit (box text_ref) do v r. . end . .
  let m (box maybe_u64) lit (box maybe_u64) do v some 7 . . end . .
  return add text_len t. . or_zero m. . . .
end .
```

```lowent 예제: 낱말 여럿인 내장 타입을 인자로 준다 · 결과: both() = 10
module ex_type_compound_arg .

struct box do
  input comptime t type .
  v t .
end .

fn put input comptime t type . input a t . output (box t) . do
  return lit (box t) do v a. . end . .
end .

fn both output u64 . do
  let b (box slice u8) lit (box slice u8) do v "abc" . end . .
  let m (box option u64) put option u64. . some 7 . . .
  return add cast u64 len field b. v . . . value_or field m. v . 0 . . .
end .
```

```lowent-거부: 낱말 하나만 달라도 다른 타입이다 · E-TYPE-INSTANCE
module ex_type_compound_other .

struct box do
  input comptime t type .
  v t .
end .

fn count input b (box slice u32) . output u64 . do
  return 0 .
end .

fn g output u64 . do
  let b (box slice u8) lit (box slice u8) do v "abcd" . end . .
  return count b. . .
end .
```

> [!참고]
> 1.59.0 부터 1.65.0 까지는 낱말 여럿인 내장 타입을 인자로 주면 거부했고, 그 전에는 첫 낱말만 읽어 `(box slice u8)` 과 `(box slice u32)` 가 같은
> 타입이 되었다. 그때 이름을 붙여 적은 글은 그대로 선다.

> [!산문]
> **왜 이렇게 정했나.** 내장 생성자는 닫힌 어휘다. `slice` 뒤에는 타입이 하나, `result` 뒤에는 둘이 온다는 것을 언어가 정해 두었으므로
> 읽는 쪽은 언제나 끝을 안다. 저자의 타입은 그렇지 않다. `box` 가 인자를 몇 개 받는지는 선언을 찾아보아야 알고, 그 선언은 다른 파일에
> 있을 수 있다. 괄호가 없으면 세 가지가 흐려진다.
>
> - `let b box u64 mk. .` — `u64` 가 `box` 의 인자인지 값의 시작인지.
> - `input p pair box u64 u8 .` — `box` 가 `u64` 만 받는지 `u64 u8` 을 다 받는지.
> - `output box u64 .` — 타입 `(box u64)` 인지, 이름이 `box` 인 결과 `u64` 인지(⟦§6.4.1⟧ (3e)). 전의 처리기는 말없이 뒤의 뜻으로 읽었다.
>
> 괄호가 있으면 사람도 처리기도 그 줄만 보고 읽는다. 점이 바로 뒤에 오는 자리에서만 괄호를 빼 주면 짧아지지만, 같은 타입을 자리마다
> 다르게 적게 되고, `input` 의 타입을 `let` 으로 옮길 때 고쳐야 한다. 규칙 하나가 더 싸다.
> 값 자리에서 괄호가 들지 않는 까닭도 같다 — 거기서는 점이 끝을 말한다.
