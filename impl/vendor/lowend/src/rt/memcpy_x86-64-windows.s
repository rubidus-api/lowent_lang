# memcpy_x86-64-windows.s - memcpy(to, from, count) as Windows calls it, for a program without a C library: the
# ways of memcpy_x86-64.s in the registers a function may use there, rax, rcx, rdx, r8 to r11 and xmm0 to xmm5.
	.text
	.globl memcpy
	.p2align 5
memcpy:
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
	movups 32(%rdx), %xmm4
	movups 48(%rdx), %xmm5
	leaq (%rcx,%r8), %r9		# the end
	leaq (%rdx,%r8), %r10
	movups %xmm0, (%rcx)
	movups %xmm2, 16(%rcx)
	movups %xmm4, 32(%rcx)
	movups %xmm5, 48(%rcx)
	cmpq $128, %r8
	jbe .Llast64
# The first 64 bytes are written; from the next 16-byte place of `to` on, 64 a round, until 64 or fewer are left.
	andq $-16, %rcx
	subq %rax, %rdx			# from - to
	addq $64, %rcx
	leaq -64(%r9), %r8
	.p2align 5
.Lround:
	movups (%rcx,%rdx), %xmm0
	movups 16(%rcx,%rdx), %xmm2
	movups 32(%rcx,%rdx), %xmm4
	movups 48(%rcx,%rdx), %xmm5
	movaps %xmm0, (%rcx)
	movaps %xmm2, 16(%rcx)
	movaps %xmm4, 32(%rcx)
	movaps %xmm5, 48(%rcx)
	addq $64, %rcx
	cmpq %r8, %rcx
	jb .Lround
.Llast64:
	movups -64(%r10), %xmm4
	movups -48(%r10), %xmm5
	movups %xmm4, -64(%r9)
	movups %xmm5, -48(%r9)
	movups %xmm3, -32(%r9)
	movups %xmm1, -16(%r9)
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
