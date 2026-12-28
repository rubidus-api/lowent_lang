---
name: lowent
description: >
  Write, check, run, and build Lowent — a contract-centric, cost-visible systems
  language whose primary author is an AI agent. Load this when a task asks you to
  read or write `.low` code, run `lowentc`, interpret its diagnostics, or generate
  a module's machine-readable API index. Triggers on: ".low", "lowent", "lowentc",
  "fn", "proc", "--diag-json", "--emit-c".
---

# Lowent

Lowent is a small, single-paradigm systems language. Its distinguishing bet is that
**contracts are the interface and costs are visible** — an op declares what it
requires, what it ensures, which effects it has, and which capabilities it needs, and
the compiler checks all of it. The primary author is an agent, so the toolchain is
built to be read by a program, not only a human.

**This skill is the how-to. The normative truth is the standard** — the clause canon
`docs/spec/canon/*.md`. When this file and the canon disagree, the canon wins — tell the user,
don't paper over it.

## The one rule that saves you time

`lowentc` **has no default mode.** You must pick exactly one of `--check`, `--run`,
`--emit-c`, `--test`, `--fmt`, `--doc`, or a dump (`--ir`/`--cst`/`-t`/`--ops`).
Running `lowentc file.low` with no mode prints usage and exits 2.

## Read diagnostics as data, not prose

Always pass **`--diag-json`** when a program (you) will consume the output. Each
diagnostic is one JSON line on **stderr**, and the verdict is one more line:

```
$ lowentc --check --diag-json prog.low
{"rule":"E-CHAR","sev":"error","phase":"lex","file":"prog.low","span":{"line":3,"col":12},"relation":"violates","msg":"unexpected character"}
{"result":"violations","exit":1}
```

- `rule` is the **stable** code (`E-EFFECT-NO-CAP`, `E-VM-BOUNDS`, `E-CHAR`, …) — branch on it,
  never on `msg`. `msg` is a human convenience and its wording is not a contract.
- `repair`, when present, is a stable **repair id** (`R-ADD-CAP`, `R-DROP-EFFECT`, …) — the kind
  of fix the code determines. No `repair` means the fix depends on intent.
- `phase` is the pass that spoke (`lex`, `parse`, `check`, `ir`, …).
- The `{"result":…,"exit":…}` line means: don't scrape the prose verdict.
- Without `--diag-json` the same information is printed as `== phase (N) ==` headers
  plus `line:col CODE: msg` — fine for a human, awkward for a parser.

`file` names the source the diagnostic belongs to. It is absent only when the tool does not
know which file of a multi-file unit it was — don't guess one. `col` is 0 when the column is
unknown. An `edit` marked `"certainty":"guess"` (for example the similar name offered for
`E-IR-UNDEF`) is a suggestion: `--fix` does not apply it, so check it before you do.

## The loop

```sh
# 1. static check — contracts, effects, ownership, visibility, capabilities
lowentc --check --diag-json prog.low

# 2. run one op on the VM (slice args are [a,b,c]; scalars are bare)
lowentc --run main prog.low
lowentc --run sum prog.low [1,2,3,4]

# 3. run the `test` blocks
lowentc --test prog.low            # every test; `lowentc test prog.low` skips tests unchanged since they passed

# 4. build native — emits C on stdout, then hand it to a C compiler
lowentc --emit-c prog.low > prog.c && cc -O2 prog.c -lm -o prog

# 5. generate the machine-readable API index (see below)
lowentc --doc-out out/ prog.low
```

Multiple `.low` files on one command line join into **one compilation unit**.
A source states its own dependencies with `use <name> from "<path>" .` — the path is
relative to the file that declares it, and it links itself.

## Emitting docs for the next agent (REQ-0006 — this is why the skill exists)

`--doc-out DIR` writes an agent-facing bundle, following the **llms.txt** convention:

- `llms.txt` — curated index: `# module`, a one-line `>` summary, then a linked
  `## Ops` list. The token-efficient entry point.
- `<module>.md` — one Model-Card-style section per op (kind, signature, effects,
  capabilities, `requires`/`ensures`, errors, def-hash, and tests collected as
  examples).
- `llms-full.txt` — the whole thing inlined, when a reader wants it in one file.
- `<module>.lowctx` — the compact machine card (`--doc` also prints to stdout).

So when a downstream agent needs to *use* a Lowent module, run `--doc-out` and give it
the `llms.txt` — that is the intended handoff.

## Anatomy of an op

```lowent
module sorted_search .

rem  line comment. block comment is:  note END ... END

fn sorted                         rem  fn = pure (never write `effects`). proc = effectful.
  input xs slice u8 .
  output bool .
  requires ge len xs. . 1 . .        rem  contract flows into the caller
do
  var i usize 1 .                     rem  a length or an index is `usize`
  while lt i. len xs. . . do
    guard le idx xs. sub i. 1 . . idx xs. i. . . else return false . .
    set i. add i. 1 . .
  end .
  return true .
end .
```

Shape rules you will hit immediately:
- **A name opens, a stop closes.** `ge len xs. . 1 .` is `ge(len(xs), 1)`: `xs.` is the variable,
  the next stop closes `len`, the last one closes `ge`. A variable is always written with its stop
  (`xs.`). Literals and `true`/`false`/`none` take none, and neither do names being *defined*
  (`let x`, `input n`, type names, names in a `case` pattern). **Arity does not end a form — only
  its stop does.** Parentheses are optional decoration: `ge (len xs. .) 1 .` means the same.
- **Single-word identifiers.** No multi-word names; snake_case by convention
  (`mut_ref`, `file_system`).
- **`.` closes every form** — values, statements, clauses, declarations, each enum variant, and
  block forms after their `end` (`if c. do … end .`, `fn … end .`; an `else` chain takes one stop,
  at the very end). One stop too few is `E-DOT-MISSING`, one too many `E-CLOSER-EXTRA`. A newline
  is just whitespace: it never closes anything. Glued *inside* a name, `.` qualifies it
  (`vecgen.open`, `err.too_short`); there is no `p.x` field access — write `field p. x .`.
- **Sizes are `usize`, and nothing converts by itself.** `len` / `bitset_count` / `stack_count` / `capacity` / `size_of` and the
  byte counts of I/O give `usize`; an index, a bound and an `alloc_bytes` capacity must be `usize`
  (`E-TYPE-NOMINAL`). `usize` (and its signed partner `idiff`, the difference of two positions) mixes
  with no other integer in arithmetic or comparison: write `cast u64 len xs. . .` or
  `cast usize n. .` at the seam (`widen` / `narrow` refuse `usize`). «None» is `option usize`, never a
  sentinel. `usize` is as wide as the target's addresses, so a literal past 65,535 in a `usize` place
  does not translate for a 16-bit target.
- **Arithmetic stops at the declared width** — of a field, a payload, an element or a call's result
  too: a `u8` field squared stops past 255. Cast to the wide type first, or say `wrap_mul` / `sat_mul`.
  `cast` across the sign is checked (`cast u64` of `-1` stops); `bit_cast` reinterprets bits.
- **Every value in a typed place has a type the checker knows.** A value whose type cannot be settled
  is refused where it is bound, assigned, passed or returned (`E-TYPE-UNKNOWN`); a struct value and a
  number never take each other's place. A flow's handle is `task T` (`let h task u64 spawn f 5 . .`,
  `await h. .` gives `T`) and a channel is `chan T` (`var ch chan u64 channel u64 . .`) — not `u64`.
  A handle, a channel or an actor may start at literal `0` (empty); using an empty one stops
  (`E-VM-HANDLE-ZERO`). No other number goes into those places.
- **An enum value is not a number.** Variants are numbered from 1 (`ga 11 .` fixes one, the next count
  on; numbers must rise — `E-ENUM-NUMBER`). Cross with `cast u8 v. .` and `cast color n. .` (a number
  with no variant stops). Two values of one enum compare with `eq` and by order (`lt` …); anything else
  that mixes an enum with a number is refused. Any conversion that could be read two ways is a `cast`.
- **Raw strings**: `r"\d+\.\d+"` keeps every backslash; it ends at the next `"` and has no escapes.
- **`map` · `filter` · `fold` · `count` · `seg` · `segs` are ordinary names** (1.13). Inside `pipe` they are still
  stages and terminals. To copy, keep or fold a slice, write a `pipe` (`map f with k. .` then
  `collect into out. .`): it passes a run-time value, can change the element type, and needs no wrapper. The
  module `collection` (a one-field struct that `satisfies collection.mappable .` …) is only for generic code
  where the element type carries the work — usually not needed. A bitset's size is
  `bitset_count s. .`, a stack's `stack_count s. .`, the arguments' `len k. .` on `cap args`; pieces of a
  `segments` view are `segview.piece_at` / `piece_count`.
- **A view is a window, and its type says so.** `let h view pt view pt b. .` is a read window, `let h mut view pt
  view pt b. .` a write window — a field write through it writes `b`, so `b` must be writable (`E-TYPE-MUT`). A window
  never sits where the struct type `pt` goes (`E-VIEW-COPY`); a copy apart from the bytes is `cast pt h. .`.
  `try_view` gives `option view pt` / `option mut view pt`. A read window cannot go to a `mut` input (`E-TYPE-ARGMUT`);
  an op returning a window says `output view pt`. A viewed struct has only `plain` fields — `bool` and enum fields are
  read with `try_view`, which checks them; an enum in bytes declares its width (`layout u8 .`). A `fn` may not write
  its `mut` input through a window, a local alias or a `proc` (`E-EFFECT-PURITY`).
- **Statements you will write constantly**: `let n u64 add a. 1 . .` (the call's stop, then the
  binding's) · `set i. add i. 1 . .` (the place is a value too) · `return x. .` ·
  `guard gt n. 0 . else return 0 . .` · `method o. name. arg. .` · `payload v. variant field .`.
- **Clauses have one order**: `satisfies` right after the name, then `comptime` inputs,
  capability/region inputs, data inputs, then `output`, `effects`, `link`, then `requires`,
  `ensures`, `errors`, `tests` (`E-CLAUSE-ORDER`). Each clause closes with its own stop:
  `proc save input fs cap file_system . input name slice u8 . output u64 . effects io . do … end .`.
- **Every body is `do … end`**: op bodies, control blocks AND block declarations —
  `struct p do x u8 . end .`, `enum e do a . end .`,
  `trait t do area input s self . output u64 . end .`,
  `actor c do state do v u64 . end . … end .` (`struct p .` / a bare line break → `E-STMT-NODO`).
  A trait signature has no `fn`/`proc`; its `effects` line says what the op may do.
- **Capabilities are named at the use site**: an op that needs a capability takes it as the first
  operand (`io.write_all out. 1 s. .`, `alloc_bytes al. capacity n. .`); holding it is not enough
  (`E-CAP-MISSING`). Pass the parameter you received. A capability is never bound to a local
  (`let k cap io out.` is `E-CAP-LOCAL` at that line) and never returned (`output cap io .` is
  `E-CAP-OUTPUT`): it travels from input to input only.
- **I/O, clock, terminal, arguments and float functions live in the library**: `use io .` then
  `io.write_all`; likewise `args.get`, `env.get`, `clock.now_ns`, `tty.raw`, `random.bytes`,
  `math.sqrt` / `math.sin` / `math.floor` …. The bare names (`write_out`, `sqrt`) are builtin ops that
  stand only after `call_builtin` and answer `E-BUILTIN-BARE` otherwise.
- **Reading and writing go through `io`**: open with `io.open_reader 0 buf. .` / `io.open_writer 1 buf. .`, or for files
  `files.open_reader fs. path. buf. .` / `files.create …` (a `result`). Hand over and take back: `set w. io.write k. w. s. . .`,
  `set r. io.next_line k. r. . .` then `while io.got r. . do … io.item r. . …`. Failures are remembered and reported once by
  `io.finish k. w. .` / `io.finish_read k. r. .`; forgetting to finish is `E-OWN-INCOMPLETE`. A one-off message is
  `io.write_all k. 2 "…" .`. Do not loop over `files.read`/`files.write` with small pieces: each call reaches the OS.
- **Infix arithmetic only inside `expr`** (`+ - * /`), and the island closes with its own stop:
  `expr a. + b. * 2 .`. Everywhere else it is prefix (`add sub mul div mod`). Comparisons/logic
  are always prefix words (`eq ne lt le gt ge and or not`).
- `fn` promises **no effects**; an `fn` that does IO is `E-EFFECT-CALC`, and writing
  `effects none` on an `fn` is `E-EFFECT-REDUNDANT`. Effectful work is `proc` with a declared
  `effects …` set and the capabilities it needs.

## When something won't build

- `--check` is green but `--emit-c` says an op **cannot be lowered**: it passed every
  static check but is outside the runnable core (`--ir` names those ops). It will not
  run; that is a real limit, not a warning to ignore.
- An `E-IR-UNDEF` is not a missing feature — the program names something that isn't
  defined. Fix the program.

## Don't

- Don't parse `msg`. Branch on `code`.
- Don't expect a default mode.
- Don't treat this skill as normative. If it drifts from the canon, the canon is right —
  say so.

