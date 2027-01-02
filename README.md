[한국어](README.ko.md) | **English** — **Lowent v1.66.0** — [Pages](https://rubidus-api.github.io/lowent_lang/) — [Release notes](https://github.com/rubidus-api/lowent_lang/releases/tag/v1.66.0) · [PDF manual(en)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf) · [PDF manual(ko)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf) · [PDF spec(ko)](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf)

# Lowent

<img src="docs/assets/icon.svg" alt="Lowent icon" width="128" height="128" align="right"> Lowent is a **low-entropy** systems programming language. The idea is simple: you should be able to read a function's signature and know what it takes, what it returns, and what it is allowed to do to the outside world. Code that leaves little to guess is code that people and AI can both read and change without breaking it.

> [!WARNING]
> **Lowent is under active development, and the language design is still changing.**
> Syntax, the standard library, diagnostic codes and command-line flags can change without notice. There is no compatibility promise yet, and it is not ready for production use.

**Manual:** [read on the web](https://rubidus-api.github.io/lowent_lang/en/manual/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf) · [한국어판 웹](https://rubidus-api.github.io/lowent_lang/ko/manual/) · [한국어판 PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf)  
**Specification** (Korean, normative): [web](https://rubidus-api.github.io/lowent_lang/ko/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf) — **English edition** (a translation; the Korean text prevails): [web](https://rubidus-api.github.io/lowent_lang/en/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-en.pdf)  
**Source code:** [zip](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent_lang-v1.66.0-src.zip) — the same files as this repository at that tag

```lowent
module stats .

rem Pure: no I/O, no allocation, no hidden state. The contract is checked.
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

Lowent keeps C's machine model: you still control layout, pointer width and what every line costs. What it drops are C's traps. In their place are four promises the compiler actually checks: the contract, the effect (what a function does to the world), the capability (the right to do it) and ownership. Each is explained below.

---

## Background

Systems languages have been carrying the same baggage for decades.

1. **Code does things it never says.** In C, integers widen and narrow behind your back, and overflow is undefined behavior. To know what a single `+` does, you have to remember the promotion rules.
2. **Signatures don't tell the truth.** `int parse(const char *s)` might open a file, touch the network or grab memory from a global heap. Nothing in the signature says so, and the only way to find out is to read the whole body.
3. **Memory makes you pick your poison.** A garbage collector brings pauses and a runtime. Manual management brings leaks, double frees and use-after-free.
4. **Docs, tests and code drift apart.** A comment that says "must be positive" is checked by no one, and it quietly turns false the day the code changes.
5. **Syntax asks you to guess.** Operator precedence, symbols whose meaning depends on context, three spellings for the same thing. People get used to it. AI models writing code trip over exactly these spots.

## Quick start

```sh
cd impl
make                                         # → build/lowentc
build/lowentc --check hello.low              # check only
build/lowentc --run main hello.low           # run on the VM
build/lowentc --fix --dry-run hello.low      # preview certain auto-fixes
```

## Features

### 1. Integers do only what you write

The only conversion that happens on its own is widening that can't lose a value, like `u8` into `i16`. Anything that could lose information, narrowing or a change of sign, has to be written out with `narrow` and its relatives, or the compiler refuses it. Overflow is never undefined: you choose what happens, whether that's stop (the default), wrap around (`wrap_*`) or clamp (`sat_*`).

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

Where the compiler can prove a value stays in range, it removes the overflow check. Safety you can prove costs nothing at run time.

### 2. The signature is the contract

Functions come in two kinds. A `fn` is pure: same input, same output, no trace left behind. A `proc` may touch the world, but it has to declare its effect (what it does to the outside world: I/O, allocation, state) and receive a capability (the right to do that, passed in as a value) for each thing it touches. There is no global stdout and no global heap to reach for.

```lowent
module hello .

use io .

proc main input out cap io . output u8 . effects io .
do
  let n bool is_ok io.write_all out. 1 "hello, entropy!\n" . . .
  return 0 .
end .
```

A `fn` that sneaks in some I/O doesn't compile:

```lowent-거부: a pure fn does I/O · E-EFFECT-CALC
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

So the header alone tells you "this never touches the network" or "this never allocates." Code review, security audits and AI-assisted edits can all start from the signature instead of the whole body.

### 3. Memory safety without a GC or manual frees

Lifetimes come from regions (memory released all at once when a block ends) and ownership. Borrowing follows one rule the compiler enforces: one writer or many readers. References that escape, overlapping writes and use-after-move are all compile-time errors.

Lowent goes one step further: a value whose cleanup **can fail** is never cleaned up silently. Closing a file can fail (a full disk can refuse the last buffer), so a program that opens a file and never closes it doesn't compile.

```lowent-거부: a file is opened and never closed · E-OWN-INCOMPLETE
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

For small boards with no operating system, there is a separate path that allocates only from a fixed window that never grows. Build for such a target and any code that needs a heap is rejected.

### 4. Contracts are documentation, checks and optimization hints at once

You write `requires` (what the caller must guarantee), `ensures` (what the function promises on return) and `errors` (which failures happen, and when) right in the signature. If a value is known at compile time, the check happens then; otherwise it runs at the boundary. A proven contract removes the checks inside the body, and a contract that checks nothing at all is rejected. A written promise gets no chance to go stale.

### 5. One meaning, one spelling

Every form is opened by a name and closed by a period: `add total. x. .`, not `total + x`. A variable is written with its period glued on (`total.`), and one period closes the innermost open form, so no parentheses and no operator precedence are needed. Long arithmetic can go infix inside `expr`, with exactly the same meaning. There are **50 keywords**, and the set is closed. No second spelling for the same thing.

This buys some unusual properties. The whole grammar can be highlighted with plain regular expressions, so an editor's highlighter is exact rather than approximate. There's almost no punctuation, so it's comfortable to type even on a phone keyboard. Every diagnostic carries a stable code, and `--diag-json` emits one JSON line per diagnostic for tools and AI agents.

## What's different: removed checks can be checked

A safe language puts checks in, and a fast compiler takes them out. Whether the ones it took out were safe to remove is usually something you take the compiler's word for. When Lowent's compiler removes a check, it writes a certificate saying **which rule it used, and with which numbers**.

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

The bounds check on `idx` is gone because of `requires`, and the reason (`i < len xs`) is left as one line. A separately written checker redoes the arithmetic of that line without going through the compiler's analysis. Many of the rules are proven sound in Coq, and the proven function is also used to judge certificates directly.

| In the repository's 448 test programs | Count |
|---|---|
| checks removed | 12,749 |
| certificates | 12,749 |
| arithmetic redone from scratch | 10,670 |
| arithmetic checked, the fact it starts from trusted | 2,079 |
| judged directly by the function proven in Coq | 6,359 |

Change a number in a certificate and the checker refuses it. Some things it cannot catch: a starting fact that is itself wrong, a compiler that miscounts the checks it removed, and anything in the generated C or the C compiler. Checking certificates is an idea from proof-carrying code in the 1990s. Lowent makes it an option of the everyday compiler and part of its regression tests.

### You can trust the head

The material for those proofs is in a function's head. **What it touches, which values it accepts, where its memory comes from and whether it calls indirectly are all in the head, and the compiler checks them.** Each of these exists in other languages. What Lowent sets out to do is put them in one signature and check them together.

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

You know this without reading the body: the op writes to `out`, takes memory from `mem`, chooses which `area` to call at run time, and `copies` is between 1 and 100. A head that says less than the body does not compile.

| Do this to the head | The compiler answers |
|---|---|
| write no `effects` on a `proc` at all | `E-EFFECT-MISSING` |
| drop `io` from `effects` | `E-EFFECT` |
| drop `alloc` from `effects` | `E-EFFECT` |
| drop `dyn` from `effects` | `E-DYN-EFFECT` |
| drop `input out cap io` | `E-EFFECT-NO-CAP` |
| drop `input mem cap allocator` | `E-ALLOC-NOCAP` |
| have a caller pass 101 for `copies` | `E-TYPE-RANGE` |

There are things the head does not say: how long the op takes, and whether it stops on overflow or a broken contract. And the compiler cannot look inside `unsafe` code or C functions, so there it takes the author at their word.

### Swap the allocator, keep the code

Code written to receive an allocator runs on the heap or on a fixed window that never grows, without changing a character. Which one it is shows in the caller's effects and capabilities.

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

### One pass is what `pipe` means, not an optimization

You write one step per line, yet the data is read once and no intermediate array is built. The specification defines `pipe` that way, so a small edit cannot drop you onto a slow path.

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

### A syntax closed by a period

Code is made of English letters, digits, underscores and periods: no braces, no semicolons, no commas. The point is fewer trips to the symbol page of a phone keyboard, and less for people and AI to guess. Counted over the standard library and the manual's examples, without strings and comment lines, periods are 13.3% of the characters and underscores 1.4%; all other symbols together stay under 0.2%. The price is that it looks unfamiliar.

## What's kept: things C had

Nothing in this list is new. It is what a systems language ought to have, kept while adding safety.

- **Struct layout.** Fields sit in the order written and the compiler does not move them. `layout packed`, `align` and a byte order per field (`big`, `little`) can be written.
- **Slices and views.** Passing on a part allocates and copies nothing. A view lays a struct's layout over bytes and reads them in place. A wrong length or alignment stops the program, and a copy exists only where `cast` is written.
- **Integer width and sign.** The only conversion that happens on its own is a widening that cannot lose a value, and `range` states the values accepted.
- **Traits and `dyn`.** The default generates code for each type at compile time; `dyn` is for when the choice must wait until run time.
- **Literals.** `0x2A`, `0b1010`, `1_000_000`, `0x1p3`. `0755` is 755, not octal, and a string's prefix (`u`, `U`, `r`) decides its elements.
- **Text and comments over several lines.** `text` and `note`, influenced by the shell's heredoc: closed by your own tag, the body taken as written.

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

## Design principles

- **Lean.** A small, orthogonal core with a generous standard library around it. Every new feature has to answer one question: does it follow from the existing principles, or does it add a new axis? If it adds a new axis, it stays out.
- **Costs are visible.** No hidden allocation, no hidden control flow, no hidden concurrency. `--why-slow` tells you which functions are stuck on the slow path, and why.
- **Local reasoning.** You should be able to understand, write and verify a function from its signature and contract alone.
- **Two back ends keep each other honest.** The compiler runs the same intermediate representation on a VM and also emits C. If the two ever disagree, that's a compiler bug, not yours. Every compiler change is checked against tens of thousands of cases this way.
- **Built for real hardware.** Targets go down to 32-bit boards with no heap, and the size types are checked at a 16-bit address width too (translation only). Portable SIMD, inline assembly, MMIO registers, interrupt handlers and a two-way C FFI are part of the language.
- **Unfinished features say so.** A feature whose name is reserved but whose meaning isn't implemented yet raises `W-NOT-YET` instead of being silently ignored.
- **90 / 9 / 1.** Low-level work is split three ways: 90% by the safe defaults, 9% by special forms that meet all six conditions (a fixed layout and no added cost among them), and 1% given up as a compile error, marked `unsafe` with a visible boundary, or recorded as a limit. A policy, not a measurement.

## Living without inheritance, lambdas and exceptions

| If you're used to | In Lowent you use | Why |
|---|---|---|
| Class inheritance | `enum`s that carry data plus `match`; **traits** (one promise kept by many types); functions attached to a type | You never climb a parent chain to find what something means, and `match` makes the compiler catch a missing case |
| Virtual methods | Compile-time generics, specialized for each type used; `dyn` where the call must be chosen at run time | Generics make no indirect call, and a `dyn` call shows as an effect in the signature |
| Lambdas | Named functions passed to `pipe` | The name documents the intent, and nothing is captured behind your back |
| Exceptions | `result` and `option` return failure as a value; the `errors` clause lists failures in the signature | Failure never hides behind control flow, and unhandled failures show up |
| Garbage collection | Regions, ownership, borrowing and allocators | No pauses, no runtime, and you can see in the code when memory goes away |
| A global heap and global I/O | Capabilities passed in as arguments | What a function can touch is right there in its signature |
| Threads and locks | Tasks, channels, actors and parallel loops | The discipline carries the weight a memory model would otherwise put on you |

Here is what replaces inheritance in practice. First, an `enum` that carries data:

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

When many types should keep the same promise, use a trait. Which function gets called is decided at compile time.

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

Instead of a lambda, give the condition a name and pass it to `pipe`. The data flows through once, with no intermediate arrays.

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

## Non-goals

### Pointers

Ordinary code has no pointers: nothing takes an address or does arithmetic on one, and there is no null. This is not a free advantage but **a chosen restriction**. You cannot build structures that point at each other at will; they have to be redesigned with handles (numbers) or ownership. In return the ways out are narrow, and their names stand out: `unsafe_ptr` for handing a struct's bytes to C, `mmio` for device registers.

### Trade-offs

Lowent makes some deliberate trade-offs. You should know them before you pick it.

- **It looks unfamiliar.** Prefix notation and forms closed by periods feel odd at first. Writing `add a. mul b. c. . .` instead of `a + b * c` takes some getting used to.
- **It's wordy.** Effects, capabilities and width conversions are all written out, so code runs longer than the equivalent C. In exchange, the reader has less to guess.
- **No inheritance, no lambdas, no exceptions.** Familiar tools are missing. The previous section shows what to use instead.
- **Dynamic dispatch is opt-in and visible.** A value of type `object <trait>` is called with `dyn` (since 1.42.0), and an op that does so must declare the `dyn` effect, so the indirect call shows in its signature. A call costs about twice a call through a trait bound (2.6 ns against 1.2 ns, measured). The usual tool is still compile-time generics, which generate code for every combination used, so binaries can grow.
- **Some code is slower than C.** In a small test that filters, squares and sums through `pipe` (65,536 elements, x86-64, `cc -O2`), it took 1.1 ns per element and hand-written C 0.7 to 0.8 ns. A Lowent loop doing the same work was equal. Telling the C compiler behind it what was established as pure or non-overlapping, so that it can go faster, is hardly done yet.
- **A `pipe` runs sequentially.** SIMD, several values in one instruction, is written separately with `vec`.
- **`parallel` accepts a narrow form and promises no speed.** Only code in which it is plain that the split answer equals the sequential one is accepted; the rest is refused. A call is split only where the caller writes `parallel total data. .`, and splitting a small slice makes it slower. `parallel do … end .` runs independent calls side by side, but only calls to a pure `fn` the compiler proves trap-free, each bound to a `let`; anything else is refused.
- **Certificates do not say everything.** In the test programs, 16% of the removed checks trust the fact they start from.
- **An `object` holds a copy.** The original type cannot be recovered from it.
- **A small ecosystem.** There is no package registry yet, the editor tooling (`tools/`: syntax highlighting and a language server that explains words) is basic, and there are few libraries beyond the standard one.
- **No compatibility promise.** A language revision may break existing code. A changed spelling is usually refused with a diagnostic that names the new one, and the release notes carry a migration table. `--fix` applies only the four certain mechanical edits (`E-CLAUSE-ORDER`, `E-DOT-MISSING`, `E-EFFECT-DUP`, `E-EFFECT-REDUNDANT`).

## Status

Lowent is not just a design document. It grows together with a working compiler (compiler 1.66.0, language revision 1.49).

- **The compiler, `lowentc`,** is written in C23. Its only external dependency is one vendored library (`proven_c_lib`, MIT). Native code goes out as C and is built by your system's C compiler. Targets: `x86_64`, `arm64`, `riscv64`, `mips_be`, `cortex_m`, `cortex_m0`, the AVR chips `atmega328p` and `atmega2560` (built with avr-gcc and run under QEMU), `atmega32u4` and `atmega4809` (built only), `win64` (cross-built with MinGW; files, folders, clock, sockets, terminal and tasks), and, built but not run, `cheriot`. `lowentc --targets` prints them as a tree.
- **Caught at compile time:** effect and capability violations, borrow and lifetime errors, use-after-move, unfinished resources, integer conversions that could lose a value, and contradictory or dead contracts.
- **Caught at run time:** bounds checks where nothing was proven, overflow, and contract violations. The VM and native code stop at the same place with the same diagnostic.
- **Proven:** memory safety for the sequential fragment (no use-after-free, no dangling references) and freedom from data races are machine-checked in Coq, with no axioms and no `admit`. These proofs are about the language's **model**. Whether the implementation follows the model is checked by the regression suite and bounded model checking. What has *not* been proven gets its own chapter in the manual.
- **Scale:** 2,404 regression checks and 78 standard library modules. Every example in the manual is run on both back ends and must produce the same output.

### Where it's headed

These items are on the plan today. No dates are promised.

- **Documentation:** rewriting the hardest chapters of the manual and the specification with plainer explanations and diagrams.
- **A more expressive `pipe`:** local functions that carry outside values with them, so more of today's `while` loops can become pipelines.
- **An optional runtime:** a small dynamic runtime that only programs asking for it pull in. (Dynamic dispatch itself, `dyn`, is already in the language.)
- **Async I/O:** adding io_uring and IOCP back ends and a work-stealing scheduler to today's reactor (poll, epoll and POSIX AIO).
- **Wider proofs:** extending the proofs to weak memory ordering (atomics).

### The goal

Where Lowent wants to end up is **code you can trust from its signature alone**: a language where a function's signature says everything the function can do, and the compiler stops you the moment that stops being true. Code like that can be read without guesswork, changed one function at a time by an AI without collateral damage, and run under the same rules from a tiny microcontroller up to a server.

Safety is stated in grades, never oversold: what is proven, what the compiler stops, what the runtime stops, and what nothing stops yet. The work of this project is to keep moving that line forward.

## Documentation

| Where | What |
|---|---|
| [`docs/manual/`](docs/manual/README.md) | **The Lowent manual**, a book in English and Korean: the language, the standard library (one page per module) and what has been proven, with its limits. Read it on the [web](https://rubidus-api.github.io/lowent_lang/en/manual/) or as a [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-en.pdf) (Korean: [web](https://rubidus-api.github.io/lowent_lang/ko/manual/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-manual-v1.66.0-ko.pdf)); every example is run on both back ends |
| [`docs/spec/canon/`](docs/spec/canon/) | The normative specification (in Korean), also as [web](https://rubidus-api.github.io/lowent_lang/ko/spec/) and [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-ko.pdf). When the manual and the specification disagree, the specification wins |
| [`docs/spec/canon-en/`](docs/spec/canon-en/) | The English edition of the specification, clause for clause — [web](https://rubidus-api.github.io/lowent_lang/en/spec/) · [PDF](https://github.com/rubidus-api/lowent_lang/releases/download/v1.66.0/lowent-spec-v0.0.32-en.pdf). It is a translation: where it and the Korean text differ, the Korean text is right |
| [`docs/example/`](docs/example/) | Complete examples |
| [`impl/`](impl/README.md) | The compiler, `lowentc` (C23) |
| [`lib/`](lib/) | The standard library, written in Lowent |
| [`skills/`](skills/) | Guides for AI agents writing Lowent |

## Build

All you need is a C23 compiler (gcc or clang) and a POSIX shell. There are no other dependencies.

```sh
cd impl
make                  # → build/lowentc
make check            # regression suite

build/lowentc --check hello.low              # check only
build/lowentc --run main hello.low           # run on the VM
build/lowentc --emit-c hello.low > hello.c   # emit C for a native build
cc -O2 -o hello hello.c -lm -lpthread && ./hello
```

For a project, put a `pkg.low` manifest at the root and use `lowentc run` and `lowentc build`. Neither will run or build a program that fails the checks. While you develop, `lowentc build --dev` rebuilds only the modules that changed and `lowentc test` runs only the tests that changed.

`lowentc build` can also build without a C compiler, through the vendored [lowend](impl/vendor/VENDORED-lowend.md) back end, for x86-64 and aarch64 Linux and for 64-bit Windows (it needs `as` and `ld`, and on Linux a C library):

```sh
make -C impl lowend                              # → build/lowend/lowend
build/lowentc build hello.low --backend lowend   # → ./hello
build/lowentc build hello.low --backend lowend --target arm64   # → ./hello for aarch64 Linux
build/lowentc build hello.low --backend lowend --target win64   # → ./hello.exe
```

This back end covers less of the language than the C one: `main` must give an integer or a `result`, its capability inputs work for command-line arguments (`cap args`), standard output and error (`cap io`), allocation windows and the heap, files, sockets, clocks, child processes and C calls (`cap c_abi`: integers, integer slices, `f64` and structs by value), actors, tasks (also those that wait for input or output), channels and the `parallel` forms work, and every op it reaches must be one the back end can lower. The `parallel` forms run on several threads and atomic operations work too. Otherwise it says why and builds nothing. The exit status is the same as with the C back end.

From another machine, the last two lines need the cross assembler and linker (`aarch64-linux-gnu-as` and `-ld`, `x86_64-w64-mingw32-as` and `-ld`); aarch64 also needs that machine's C library. A Windows program that calls no C functions needs nothing but `kernel32.dll`. Sockets, child processes and waiting for input work there too; the sockets come from `ws2_32.dll`, which the program loads when it first uses one.

## Copyright and license

Copyright (c) 2026 rubidus <rubidus [at] gmail.com>

The code is MIT, see [`LICENSE`](LICENSE); the vendored [`proven_c_lib`](impl/vendor/proven/VENDORED.md) is MIT as well. The manual's text is CC BY-NC-SA 4.0, see [`docs/manual/LICENSE-NOTICE.md`](docs/manual/LICENSE-NOTICE.md).
