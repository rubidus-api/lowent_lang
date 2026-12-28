# memset_x86-64-windows.s - memset(to, byte, count) as Windows calls it, for a program without a C library; its
# ways are those of memset_x86-64.s.
	.text
	.globl memset
	.p2align 5
memset:
	movq %rcx, %rax
	movzbl %dl, %edx
	imull $0x01010101, %edx, %edx
	cmpq $16, %r8
	jb .Lunder16
	movd %edx, %xmm0
	pshufd $0, %xmm0, %xmm0
	leaq (%rcx,%r8), %r9		# the end
	movups %xmm0, (%rcx)
	movups %xmm0, -16(%r9)
	cmpq $32, %r8
	jbe .Lnone
	movups %xmm0, 16(%rcx)
	movups %xmm0, -32(%r9)
	cmpq $64, %r8
	jbe .Lnone
	movups %xmm0, 32(%rcx)
	movups %xmm0, 48(%rcx)
	movups %xmm0, -64(%r9)
	movups %xmm0, -48(%r9)
	cmpq $128, %r8
	jbe .Lnone
# The first and the last 64 bytes are written; the rest from a 16-byte place on, 64 a round.
	andq $-16, %rcx
	subq $64, %r9
	addq $64, %rcx
	.p2align 5
.Lround:
	movaps %xmm0, (%rcx)
	movaps %xmm0, 16(%rcx)
	movaps %xmm0, 32(%rcx)
	movaps %xmm0, 48(%rcx)
	addq $64, %rcx
	cmpq %r9, %rcx
	jb .Lround
.Lnone:
	ret

.Lunder16:
	cmpl $4, %r8d
	jb .Lunder4
	movl %r8d, %r9d
	andl $8, %r9d
	shrl $1, %r9d			# 4 from 8 bytes on, else 0
	movl %edx, (%rcx)
	movl %edx, -4(%rcx,%r8)
	movl %edx, (%rcx,%r9)
	negq %r9
	addq %r8, %r9
	movl %edx, -4(%rcx,%r9)
	ret
.Lunder4:
	testl %r8d, %r8d
	je .Lnone
	movb %dl, (%rcx)
	cmpl $1, %r8d
	je .Lnone
	movw %dx, -2(%rcx,%r8)
	ret
