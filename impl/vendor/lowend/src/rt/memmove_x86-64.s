# memmove_x86-64.s - memmove(to, from, count) for a program without libc: memcpy where the two may lie over each other.
# Up to 128 bytes everything is read before anything is written. Above that the ends are read first and written last,
# and what lies between goes 64 bytes a round, from the front, or from the back when `to` begins inside the source:
# so no round writes what a later one reads.
	.text
	.globl memmove
	.type memmove,@function
	.p2align 5
memmove:
	movq %rdi, %rax
	cmpq $16, %rdx
	jb .Lunder16
	movups (%rsi), %xmm0
	movups -16(%rsi,%rdx), %xmm1
	cmpq $32, %rdx
	ja .Lover32
	movups %xmm0, (%rdi)
	movups %xmm1, -16(%rdi,%rdx)
	ret
.Lover32:
	movups 16(%rsi), %xmm2
	movups -32(%rsi,%rdx), %xmm3
	cmpq $64, %rdx
	ja .Lover64
	movups %xmm0, (%rdi)
	movups %xmm2, 16(%rdi)
	movups %xmm3, -32(%rdi,%rdx)
	movups %xmm1, -16(%rdi,%rdx)
	ret
.Lover64:
	movups 32(%rsi), %xmm4
	movups 48(%rsi), %xmm5
	movups -64(%rsi,%rdx), %xmm6
	movups -48(%rsi,%rdx), %xmm7
	leaq (%rdi,%rdx), %r8		# the end
	cmpq $128, %rdx
	ja .Lover128
	movups %xmm0, (%rdi)
	movups %xmm2, 16(%rdi)
	movups %xmm4, 32(%rdi)
	movups %xmm5, 48(%rdi)
	movups %xmm6, -64(%r8)
	movups %xmm7, -48(%r8)
	movups %xmm3, -32(%r8)
	movups %xmm1, -16(%r8)
	ret
.Lover128:
	movq %rdi, %rcx
	subq %rsi, %rcx			# to - from, without a sign: below count when `to` lies inside the source
	subq %rdi, %rsi			# from - to
	cmpq %rdx, %rcx
	jb .Lback
	leaq 16(%rdi), %rcx
	andq $-16, %rcx
	leaq -64(%r8), %rdx
	.p2align 5
.Lround:
	movups (%rcx,%rsi), %xmm8
	movups 16(%rcx,%rsi), %xmm9
	movups 32(%rcx,%rsi), %xmm10
	movups 48(%rcx,%rsi), %xmm11
	movaps %xmm8, (%rcx)
	movaps %xmm9, 16(%rcx)
	movaps %xmm10, 32(%rcx)
	movaps %xmm11, 48(%rcx)
	addq $64, %rcx
	cmpq %rdx, %rcx
	jb .Lround
	movups %xmm6, -64(%r8)
	movups %xmm7, -48(%r8)
	movups %xmm3, -32(%r8)
	movups %xmm1, -16(%r8)
	movups %xmm0, (%rdi)
	ret
.Lback:
	movq %r8, %rcx
	andq $-16, %rcx
	leaq 64(%rdi), %rdx
	.p2align 5
.Lround_back:
	subq $64, %rcx
	movups 48(%rcx,%rsi), %xmm8
	movups 32(%rcx,%rsi), %xmm9
	movups 16(%rcx,%rsi), %xmm10
	movups (%rcx,%rsi), %xmm11
	movaps %xmm8, 48(%rcx)
	movaps %xmm9, 32(%rcx)
	movaps %xmm10, 16(%rcx)
	movaps %xmm11, (%rcx)
	cmpq %rdx, %rcx
	ja .Lround_back
	movups %xmm5, 48(%rdi)
	movups %xmm4, 32(%rdi)
	movups %xmm2, 16(%rdi)
	movups %xmm0, (%rdi)
	movups %xmm1, -16(%r8)
	ret

.Lunder16:
	cmpl $8, %edx
	jb .Lunder8
	movq (%rsi), %rcx
	movq -8(%rsi,%rdx), %rsi
	movq %rcx, (%rdi)
	movq %rsi, -8(%rdi,%rdx)
	ret
.Lunder8:
	cmpl $4, %edx
	jb .Lunder4
	movl (%rsi), %ecx
	movl -4(%rsi,%rdx), %esi
	movl %ecx, (%rdi)
	movl %esi, -4(%rdi,%rdx)
	ret
.Lunder4:
	testl %edx, %edx
	je .Lnone
	movzbl (%rsi), %ecx
	cmpl $1, %edx
	je .Lone
	movzwl -2(%rsi,%rdx), %esi
	movw %si, -2(%rdi,%rdx)
.Lone:
	movb %cl, (%rdi)
.Lnone:
	ret
	.size memmove, .-memmove
	.section .note.GNU-stack,"",@progbits
