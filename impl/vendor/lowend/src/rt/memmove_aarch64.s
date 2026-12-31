# memmove_aarch64.s - memmove(to, from, count) for a program without libc. As memmove_x86-64.s: the ends are read
# first and written last, what lies between goes from the front or from the back.
	.text
	.globl memmove
	.type memmove,@function
	.p2align 5
memmove:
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
	cmp x2, #128
	b.hi .Lover128
	stp q0, q2, [x0]
	stp q4, q5, [x0, #32]
	stp q6, q7, [x4, #-64]
	stp q3, q1, [x4, #-32]
	ret
.Lover128:
	sub x5, x0, x1			// to - from, without a sign: below count when `to` lies inside the source
	sub x1, x1, x0			// from - to
	cmp x5, x2
	b.lo .Lback
	add x5, x0, #16
	and x5, x5, #-16
	sub x6, x4, #64
	.p2align 5
.Lround:
	add x7, x5, x1
	ldp q16, q17, [x7]
	ldp q18, q19, [x7, #32]
	stp q16, q17, [x5]
	stp q18, q19, [x5, #32]
	add x5, x5, #64
	cmp x5, x6
	b.lo .Lround
	stp q6, q7, [x4, #-64]
	stp q3, q1, [x4, #-32]
	str q0, [x0]
	ret
.Lback:
	and x5, x4, #-16
	add x6, x0, #64
	.p2align 5
.Lround_back:
	sub x5, x5, #64
	add x7, x5, x1
	ldp q16, q17, [x7]
	ldp q18, q19, [x7, #32]
	stp q18, q19, [x5, #32]
	stp q16, q17, [x5]
	cmp x5, x6
	b.hi .Lround_back
	stp q4, q5, [x0, #32]
	stp q0, q2, [x0]
	str q1, [x4, #-16]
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
	.size memmove, .-memmove
	.section .note.GNU-stack,"",@progbits
