# memmove_x86-64-windows.s - memmove(to, from, count) as Windows calls it, for a program without a C library: the ways
# of memmove_x86-64.s in the registers a function may use there. Those are six of xmm: from 64 bytes on, 32 a round.
	.text
	.globl memmove
	.p2align 5
memmove:
	movq %rcx, %rax
	cmpq $16, %r8
	jb .Lunder16
	movups (%rdx), %xmm0
	movups -16(%rdx,%r8), %xmm1
	cmpq $32, %r8
	ja .Lover32
	movups %xmm0, (%rcx)
	movups %xmm1, -16(%rcx,%r8)
	ret
.Lover32:
	movups 16(%rdx), %xmm2
	movups -32(%rdx,%r8), %xmm3
	cmpq $64, %r8
	ja .Lover64
	movups %xmm0, (%rcx)
	movups %xmm2, 16(%rcx)
	movups %xmm3, -32(%rcx,%r8)
	movups %xmm1, -16(%rcx,%r8)
	ret
.Lover64:
	leaq (%rcx,%r8), %r11		# the end
	movq %rcx, %r9
	subq %rdx, %r9			# to - from, without a sign: below count when `to` lies inside the source
	subq %rcx, %rdx			# from - to
	cmpq %r8, %r9
	jb .Lback
	leaq 16(%rcx), %r9
	andq $-16, %r9
	leaq -32(%r11), %r10
	.p2align 5
.Lround:
	movups (%r9,%rdx), %xmm4
	movups 16(%r9,%rdx), %xmm5
	movaps %xmm4, (%r9)
	movaps %xmm5, 16(%r9)
	addq $32, %r9
	cmpq %r10, %r9
	jb .Lround
	movups %xmm3, -32(%r11)
	movups %xmm1, -16(%r11)
	movups %xmm0, (%rcx)
	ret
.Lback:
	movq %r11, %r9
	andq $-16, %r9
	leaq 32(%rcx), %r10
	.p2align 5
.Lround_back:
	subq $32, %r9
	movups 16(%r9,%rdx), %xmm4
	movups (%r9,%rdx), %xmm5
	movaps %xmm4, 16(%r9)
	movaps %xmm5, (%r9)
	cmpq %r10, %r9
	ja .Lround_back
	movups %xmm2, 16(%rcx)
	movups %xmm0, (%rcx)
	movups %xmm1, -16(%r11)
	ret

.Lunder16:
	cmpl $8, %r8d
	jb .Lunder8
	movq (%rdx), %r9
	movq -8(%rdx,%r8), %r10
	movq %r9, (%rcx)
	movq %r10, -8(%rcx,%r8)
	ret
.Lunder8:
	cmpl $4, %r8d
	jb .Lunder4
	movl (%rdx), %r9d
	movl -4(%rdx,%r8), %r10d
	movl %r9d, (%rcx)
	movl %r10d, -4(%rcx,%r8)
	ret
.Lunder4:
	testl %r8d, %r8d
	je .Lnone
	movzbl (%rdx), %r9d
	cmpl $1, %r8d
	je .Lone
	movzwl -2(%rdx,%r8), %r10d
	movw %r10w, -2(%rcx,%r8)
.Lone:
	movb %r9b, (%rcx)
.Lnone:
	ret
