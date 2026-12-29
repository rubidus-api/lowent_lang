# memcpy_aarch64.s - memcpy(to, from, count) for a program without libc. As memcpy_x86-64.s: up to 128 bytes
# without a loop, by moves from the front and from the back that meet or overlap in the middle.
	.text
	.globl memcpy
	.type memcpy,@function
	.p2align 5
memcpy:
	add x3, x1, x2			// the ends
	add x4, x0, x2
	cmp x2, #16
	b.lo .Lunder16
	ldr q0, [x1]
	ldr q1, [x3, #-16]
	cmp x2, #32
	b.hi .Lover32
	str q0, [x0]
	str q1, [x4, #-16]
	ret
.Lover32:
	ldr q2, [x1, #16]
	ldr q3, [x3, #-32]
	cmp x2, #64
	b.hi .Lover64
	stp q0, q2, [x0]
	stp q3, q1, [x4, #-32]
	ret
.Lover64:
	ldp q4, q5, [x1, #32]
	ldp q6, q7, [x3, #-64]
	stp q0, q2, [x0]
	stp q4, q5, [x0, #32]
	cmp x2, #128
	b.ls .Llast64
// The first 64 bytes are written; from the next 16-byte place of `to` on, 64 a round, until 64 or fewer are left.
	and x5, x0, #-16
	sub x1, x1, x0			// from - to
	add x5, x5, #64
	sub x6, x4, #64
	.p2align 5
.Lround:
	add x7, x5, x1
	ldp q0, q2, [x7]
	ldp q4, q5, [x7, #32]
	stp q0, q2, [x5]
	stp q4, q5, [x5, #32]
	add x5, x5, #64
	cmp x5, x6
	b.lo .Lround
.Llast64:
	stp q6, q7, [x4, #-64]
	stp q3, q1, [x4, #-32]
	ret

.Lunder16:
	tbz x2, #3, .Lunder8
	ldr x5, [x1]
	ldr x6, [x3, #-8]
	str x5, [x0]
	str x6, [x4, #-8]
	ret
.Lunder8:
	tbz x2, #2, .Lunder4
	ldr w5, [x1]
	ldr w6, [x3, #-4]
	str w5, [x0]
	str w6, [x4, #-4]
	ret
.Lunder4:
	cbz x2, .Lnone
	ldrb w5, [x1]
	tbz x2, #1, .Lone
	ldrh w6, [x3, #-2]
	strh w6, [x4, #-2]
.Lone:
	strb w5, [x0]
.Lnone:
	ret
	.size memcpy, .-memcpy
	.section .note.GNU-stack,"",@progbits
