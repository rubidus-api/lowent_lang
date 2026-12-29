# memset_aarch64.s - memset(to, byte, count) for a program without libc; its ways are those of memcpy_aarch64.s.
	.text
	.globl memset
	.type memset,@function
	.p2align 5
memset:
	dup v0.16b, w1
	add x4, x0, x2			// the end
	cmp x2, #16
	b.lo .Lunder16
	str q0, [x0]
	str q0, [x4, #-16]
	cmp x2, #32
	b.ls .Lnone
	str q0, [x0, #16]
	str q0, [x4, #-32]
	cmp x2, #64
	b.ls .Lnone
	stp q0, q0, [x0, #32]
	stp q0, q0, [x4, #-64]
	cmp x2, #128
	b.ls .Lnone
// The first and the last 64 bytes are written; the rest from a 16-byte place on, 64 a round.
	and x5, x0, #-16
	sub x6, x4, #64
	add x5, x5, #64
	.p2align 5
.Lround:
	stp q0, q0, [x5]
	stp q0, q0, [x5, #32]
	add x5, x5, #64
	cmp x5, x6
	b.lo .Lround
.Lnone:
	ret

.Lunder16:
	tbz x2, #3, .Lunder8
	str d0, [x0]
	str d0, [x4, #-8]
	ret
.Lunder8:
	tbz x2, #2, .Lunder4
	str s0, [x0]
	str s0, [x4, #-4]
	ret
.Lunder4:
	cbz x2, .Lnone
	strb w1, [x0]
	tbz x2, #1, .Lnone
	str h0, [x4, #-2]
	ret
	.size memset, .-memset
	.section .note.GNU-stack,"",@progbits
