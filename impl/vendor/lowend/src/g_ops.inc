/* g_ops.inc - the G-IR operation table. The one source of every fact about an operation.
 *
 * Include it with G_OP defined:
 *     G_OP(ID, "text name", KIND, SIG, SUBK, FLAGS, OPERANDS, ATTRS, RESULTS)
 *
 *   KIND   G_OPK_PLAIN (an ordinary node), G_OPK_REGION (a node holding regions),
 *          G_OPK_TERM (ends a region)
 *   SIG    the shape of the values, without the state token: see g_sig in g_ops.h
 *   SUBK   what the node's `sub` byte means: none, a compare predicate, a memory order,
 *          or a read-modify-write operation with its order
 *   FLAGS  G_OPF_* bits:
 *          PURE   no state token, never traps; may be numbered and moved freely
 *          STATE  takes and gives the state token
 *          TRAPS  may trap; such an operation always takes the state token, so it never
 *                 moves past a write, a call or a trap with another code
 *          NT     has a `.nt` form, legal only with a proof that it does not trap; that
 *                 form is pure
 *          MEM    reads or writes memory; such an operation always takes the state token
 *
 * The last three columns give the operation's `.gir` text form; the printer and the reader
 * follow them and have no code of their own for an operation that is not a region or a call.
 * Each is a comma-separated list, or "-" for none:
 *   OPERANDS  v      one value, `%name`
 *             lit    the constant, read in the type of the result
 *             sym    a symbol, `@name`
 *             call   `@name(args)`: callee and arguments, the state token among them
 *             icall  `%name(args)`: the address called, then the arguments; the function
 *                    type is the argument and result types
 *             inits  `(%name: T = %v, $name = $v, ...)`: loop parameters and initial values
 *             depth  the exit depth, 1 or more (`exit 0` is written `yield`)
 *             v*     any number of values, `%` or `$`
 *   ATTRS     key:kind  a `key=value` attribute; kind u8, u32 or u64 (a number), trap (a declared
 *                       trap code) or lit0 (a number in the type of operand 0); a trailing ! makes it required. A key alone is a flag,
 *                       written only when set. Attributes are written in this order.
 *   RESULTS   T      written by the text, of any type (the verifier checks it)
 *             =k     the type of value operand k
 *             i1 ptr f32 f64   that type
 *             T*     as many as the text writes, of any type (calls, regions)
 * The state token is not in these columns. An operation with STATE takes `$name` after its
 * operands and gives `$name` after its results (a terminator gives none), unless it is in
 * its `.nt` form; a call carries it among its arguments and results instead.
 *
 * The table's rules are checked by tests/ops_test.c. Adding a row is enough for the
 * enum, the names and the shapes; every switch over the signatures must then handle it.
 */

/*    ID          name        kind          sig              subk            flags
 *    text form:  OPERANDS    ATTRS                    RESULTS */
G_OP(CONST,      "const",    G_OPK_PLAIN,  G_SIG_CONST,     G_SUBK_NONE,    G_OPF_PURE,
     "lit",     "-",                     "T")

/* integer arithmetic: wraps at the width; mulhi gives the high half of the double-width product */
G_OP(ADD,        "add",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(SUB,        "sub",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(MUL,        "mul",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(MULHI_S,    "mulhi.s",  G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(MULHI_U,    "mulhi.u",  G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")

/* division: the quotient rounds toward zero and a signed remainder takes the sign of the
 * dividend. Both trap on zero and, signed, on MIN / -1 (rem.s too); that trap carries no
 * trap code. The .nt form is defined only where its proof says neither happens. */
G_OP(DIV_S,      "div.s",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v,v",     "-",                     "=0")
G_OP(DIV_U,      "div.u",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v,v",     "-",                     "=0")
G_OP(REM_S,      "rem.s",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v,v",     "-",                     "=0")
G_OP(REM_U,      "rem.u",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v,v",     "-",                     "=0")

/* overflow: (the wrapped value, i1 set when the exact result does not fit) */
G_OP(ADDO_S,     "addo.s",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")
G_OP(ADDO_U,     "addo.u",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")
G_OP(SUBO_S,     "subo.s",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")
G_OP(SUBO_U,     "subo.u",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")
G_OP(MULO_S,     "mulo.s",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")
G_OP(MULO_U,     "mulo.u",   G_OPK_PLAIN,  G_SIG_INT_OVF,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0,i1")

/* bits: shift and rotate counts are taken modulo the width; clz and ctz of 0 are the width;
 * popcnt counts set bits; bswap reverses the bytes and leaves i1 as it is */
G_OP(AND,        "and",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(OR,         "or",       G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(XOR,        "xor",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(SHL,        "shl",      G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(SHR_S,      "shr.s",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(SHR_U,      "shr.u",    G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(ROTL,       "rotl",     G_OPK_PLAIN,  G_SIG_INT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(CLZ,        "clz",      G_OPK_PLAIN,  G_SIG_INT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")
G_OP(CTZ,        "ctz",      G_OPK_PLAIN,  G_SIG_INT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")
G_OP(POPCNT,     "popcnt",   G_OPK_PLAIN,  G_SIG_INT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")
G_OP(BSWAP,      "bswap",    G_OPK_PLAIN,  G_SIG_INT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")

/* floating point: round to nearest, ties to even, never fused; NaN payload and sign are
 * free. fmin and fmax give NaN when either operand is NaN and take -0 as below +0. */
G_OP(FADD,       "fadd",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FSUB,       "fsub",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FMUL,       "fmul",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FDIV,       "fdiv",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FMIN,       "fmin",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FMAX,       "fmax",     G_OPK_PLAIN,  G_SIG_FLT_BIN,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")
G_OP(FSQRT,      "fsqrt",    G_OPK_PLAIN,  G_SIG_FLT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")
G_OP(FNEG,       "fneg",     G_OPK_PLAIN,  G_SIG_FLT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")
G_OP(FABS,       "fabs",     G_OPK_PLAIN,  G_SIG_FLT_UN,    G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "=0")

/* choosing */
G_OP(ICMP,       "icmp",     G_OPK_PLAIN,  G_SIG_ICMP,      G_SUBK_ICMP,    G_OPF_PURE,
     "v,v",     "-",                     "i1")
G_OP(FCMP,       "fcmp",     G_OPK_PLAIN,  G_SIG_FCMP,      G_SUBK_FCMP,    G_OPF_PURE,
     "v,v",     "-",                     "i1")
G_OP(SELECT,     "select",   G_OPK_PLAIN,  G_SIG_SELECT,    G_SUBK_NONE,    G_OPF_PURE,
     "v,v,v",   "-",                     "=1")

/* conversions: float to integer rounds toward zero and traps on NaN, infinity and a value
 * out of the integer's range (a fraction above -1 is 0 for fcvt.u); that trap carries no
 * trap code. Integer to float rounds to nearest, ties to even, and past the largest float
 * gives infinity (itof.u of the largest i128 to f32 is +inf). The others never trap. */
G_OP(ZEXT,       "zext",     G_OPK_PLAIN,  G_SIG_EXT,       G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(SEXT,       "sext",     G_OPK_PLAIN,  G_SIG_EXT,       G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(TRUNC,      "trunc",    G_OPK_PLAIN,  G_SIG_TRUNC,     G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(FCVT_S,     "fcvt.s",   G_OPK_PLAIN,  G_SIG_FTOI,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v",       "-",                     "T")
G_OP(FCVT_U,     "fcvt.u",   G_OPK_PLAIN,  G_SIG_FTOI,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_NT,
     "v",       "-",                     "T")
G_OP(ITOF_S,     "itof.s",   G_OPK_PLAIN,  G_SIG_ITOF,      G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(ITOF_U,     "itof.u",   G_OPK_PLAIN,  G_SIG_ITOF,      G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(FEXT,       "fext",     G_OPK_PLAIN,  G_SIG_FRESIZE,   G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "f64")
G_OP(FTRUNC,     "ftrunc",   G_OPK_PLAIN,  G_SIG_FRESIZE,   G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "f32")
G_OP(BITCAST,    "bitcast",  G_OPK_PLAIN,  G_SIG_BITCAST,   G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")

/* lanes: a lane type is 128 bits as equal lanes, lane 0 the lowest. add sub mul and or xor
 * take lanes of integers, and fadd fsub fmul fdiv fmin fmax fsqrt fneg fabs lanes of floats:
 * each lane by itself, as the operation on one lane. A comparison gives, in an integer lane
 * type of the same lanes, all ones where it holds and 0 where not. vsel takes each bit from
 * its second operand where the first has a 1, else from its third. shuffle gives in byte i
 * the byte of its first operand that byte i of the second numbers, 0 for a number past 15.
 * select, load, store and bitcast (also to and from i128) take a lane type whole. */
G_OP(VICMP,      "vicmp",    G_OPK_PLAIN,  G_SIG_LICMP,     G_SUBK_ICMP,    G_OPF_PURE,
     "v,v",     "-",                     "T")
G_OP(VFCMP,      "vfcmp",    G_OPK_PLAIN,  G_SIG_LFCMP,     G_SUBK_FCMP,    G_OPF_PURE,
     "v,v",     "-",                     "T")
G_OP(VSEL,       "vsel",     G_OPK_PLAIN,  G_SIG_VSEL,      G_SUBK_NONE,    G_OPF_PURE,
     "v,v,v",   "-",                     "=1")
G_OP(SPLAT,      "splat",    G_OPK_PLAIN,  G_SIG_SPLAT,     G_SUBK_NONE,    G_OPF_PURE,
     "v",       "-",                     "T")
G_OP(EXTRACT,    "extract",  G_OPK_PLAIN,  G_SIG_EXTRACT,   G_SUBK_NONE,    G_OPF_PURE,
     "v",       "lane:u8!",              "T")
G_OP(INSERT,     "insert",   G_OPK_PLAIN,  G_SIG_INSERT,    G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "lane:u8!",              "=0")
G_OP(SHUFFLE,    "shuffle",  G_OPK_PLAIN,  G_SIG_SHUFFLE,   G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")

/* memory: the address must lie inside a live object (a trusted precondition), at a
 * multiple of `align` (atomics: of their size). Values are kept little-endian, a ptr as its
 * address only, i1 never. A slot is created zero-filled; it lives until its function
 * returns or tail calls, or until the same slot node runs again in that call. Data symbols
 * are writable. ptradd wraps at the pointer width and may leave the object; only an access
 * is checked. icmp on ptr compares addresses: equal pointers are equal; the order of
 * pointers into different objects is the layout's, which no program should rely on.
 * memcpy between overlapping bytes breaks the precondition; memcpy and memset of 0 bytes
 * still need pointers into live objects. Reading unwritten slot bytes, by a load, an atomic
 * or the source of a memcpy, sees the zero fill (the interpreter counts each). A ptr loaded
 * from memory belongs to the live object around its address, whatever object it was made
 * from. */
G_OP(LOAD,       "load",     G_OPK_PLAIN,  G_SIG_LOAD,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_MEM,
     "v",       "align:u32!,class:u8,volatile", "T")
G_OP(STORE,      "store",    G_OPK_PLAIN,  G_SIG_STORE,     G_SUBK_NONE,    G_OPF_STATE | G_OPF_MEM,
     "v,v",     "align:u32!,class:u8,volatile", "-")
G_OP(MEMCPY,     "memcpy",   G_OPK_PLAIN,  G_SIG_MEMCPY,    G_SUBK_NONE,    G_OPF_STATE | G_OPF_MEM,
     "v,v,v",   "-",                     "-")
G_OP(MEMSET,     "memset",   G_OPK_PLAIN,  G_SIG_MEMSET,    G_SUBK_NONE,    G_OPF_STATE | G_OPF_MEM,
     "v,v,v",   "-",                     "-")
G_OP(SLOT,       "slot",     G_OPK_PLAIN,  G_SIG_SLOT,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_MEM,
     "-",       "size:u64!,align:u32!",  "ptr")
G_OP(SYMADDR,    "symaddr",  G_OPK_PLAIN,  G_SIG_SYMADDR,   G_SUBK_NONE,    G_OPF_PURE,
     "sym",     "-",                     "ptr")
G_OP(PTRADD,     "ptradd",   G_OPK_PLAIN,  G_SIG_PTRADD,    G_SUBK_NONE,    G_OPF_PURE,
     "v,v",     "-",                     "=0")

/* atomics */
G_OP(ALOAD,      "aload",    G_OPK_PLAIN,  G_SIG_LOAD,      G_SUBK_ORDER,   G_OPF_STATE | G_OPF_MEM,
     "v",       "-",                     "T")
G_OP(ASTORE,     "astore",   G_OPK_PLAIN,  G_SIG_STORE,     G_SUBK_ORDER,   G_OPF_STATE | G_OPF_MEM,
     "v,v",     "-",                     "-")
G_OP(ARMW,       "armw",     G_OPK_PLAIN,  G_SIG_ARMW,      G_SUBK_RMW,     G_OPF_STATE | G_OPF_MEM,
     "v,v",     "-",                     "=1")
G_OP(ACAS,       "acas",     G_OPK_PLAIN,  G_SIG_ACAS,      G_SUBK_ORDER,   G_OPF_STATE | G_OPF_MEM,
     "v,v,v",   "-",                     "=1,i1")
G_OP(FENCE,      "fence",    G_OPK_PLAIN,  G_SIG_FENCE,     G_SUBK_ORDER,   G_OPF_STATE | G_OPF_MEM,
     "-",       "-",                     "-")

/* traps: the code indexes the module's trap table */
G_OP(TRAPIF,     "trapif",   G_OPK_PLAIN,  G_SIG_TRAPIF,    G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS,
     "v",       "code:trap!",            "-")

/* What the front end has proved, under its number: here the value lies in lo..hi (g_factinfo in
 * g_ir.h). It gives nothing and takes no token, but keeps its place: it holds from there on. */
G_OP(FACT,       "fact",     G_OPK_PLAIN,  G_SIG_FACT,      G_SUBK_NONE,    0,
     "v",       "lo:lit0!,hi:lit0!,cert:u32!", "-")

/* What the front end knows: the bytes from the pointer on, as many as the i64 (unsigned) says, may be read
 * from here until a call that may reach C, or the end of their object. None: nothing is said. Another
 * thread may write them. It gives nothing and takes no token, but keeps its place. */
G_OP(READABLE,   "readable", G_OPK_PLAIN,  G_SIG_READABLE,  G_SUBK_NONE,    0,
     "v,v",     "-",                     "-")

/* stacks: a place is 64 bytes, a multiple of 16, whose inside is lowend's own. newctx makes one: from there
 * fn(arg), a cabi function (ptr, st) -> (st) that never returns, starts on the `size` bytes at stack, which are no
 * longer the program's; what ran there before is gone. swapctx keeps this place in the first and goes on from the
 * second, which is used up by that. In between anything may have run: to the optimiser both are calls of C. */
G_OP(NEWCTX,     "newctx",   G_OPK_PLAIN,  G_SIG_NEWCTX,    G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM,
     "v,v,v,v,v", "-",                   "-")
G_OP(SWAPCTX,    "swapctx",  G_OPK_PLAIN,  G_SIG_SWAPCTX,   G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM,
     "v,v",     "-",                     "-")

/* calls: the callee may trap and touch memory. calli must reach the start of a function
 * whose type is the call's; any other address breaks the memory precondition. */
G_OP(CALL,       "call",     G_OPK_PLAIN,  G_SIG_CALL,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM,
     "call",    "-",                     "T*")
G_OP(CALLI,      "calli",    G_OPK_PLAIN,  G_SIG_CALLI,     G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM,
     "icall",   "-",                     "T*")

/* regions */
G_OP(IF,         "if",       G_OPK_REGION, G_SIG_IF,        G_SUBK_NONE,    0,
     "v",       "-",                     "T*")
G_OP(SWITCH,     "switch",   G_OPK_REGION, G_SIG_SWITCH,    G_SUBK_NONE,    0,
     "v",       "-",                     "T*")
G_OP(LOOP,       "loop",     G_OPK_REGION, G_SIG_LOOP,      G_SUBK_NONE,    0,
     "inits",   "-",                     "T*")
G_OP(BLOCK,      "block",    G_OPK_REGION, G_SIG_BLOCK,     G_SUBK_NONE,    0,
     "-",       "-",                     "T*")

/* terminators: `exit 0` is written `yield` (G_YIELD below) */
G_OP(EXIT,       "exit",     G_OPK_TERM,   G_SIG_VALS,      G_SUBK_NONE,    0,
     "depth,v*", "-",                     "-")
G_OP(NEXT,       "next",     G_OPK_TERM,   G_SIG_VALS,      G_SUBK_NONE,    0,
     "v*",      "-",                     "-")
G_OP(RETURN,     "return",   G_OPK_TERM,   G_SIG_VALS,      G_SUBK_NONE,    0,
     "v*",      "-",                     "-")
G_OP(TRAP,       "trap",     G_OPK_TERM,   G_SIG_TRAP,      G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS,
     "-",       "code:trap!",            "-")
G_OP(TAILCALL,   "tailcall", G_OPK_TERM,   G_SIG_TAILCALL,  G_SUBK_NONE,    G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM,
     "call",    "-",                     "-")

/* `exit` at depth 0, written with its own word. Defined only by readers of the text form. */
#ifdef G_YIELD
G_YIELD("yield", "v*", "-", "-")
#endif
