# memcpy_x86-64.s - memcpy(to, from, count) for a program without libc, in what every x86-64 has (SSE2).
# Up to 128 bytes without a loop: the first and the last bytes are copied by moves that meet or overlap in the
# middle, so every length of a range takes the same way. Nothing outside the count bytes is read or written.
	.text
	.globl memcpy
	.type memcpy,@function
	.p2align 5
memcpy:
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
	leaq (%rdi,%rdx), %rcx		# the end
	movups %xmm0, (%rdi)
	movups %xmm2, 16(%rdi)
	movups %xmm4, 32(%rdi)
	movups %xmm5, 48(%rdi)
	cmpq $128, %rdx
	jbe .Llast64
# The first 64 bytes are written; from the next 16-byte place of `to` on, 64 a round, until 64 or fewer are left.
	andq $-16, %rdi
	subq %rax, %rsi			# from - to
	addq $64, %rdi
	leaq -64(%rcx), %rdx
	.p2align 5
.Lround:
	movups (%rdi,%rsi), %xmm0
	movups 16(%rdi,%rsi), %xmm2
	movups 32(%rdi,%rsi), %xmm4
	movups 48(%rdi,%rsi), %xmm5
	movaps %xmm0, (%rdi)
	movaps %xmm2, 16(%rdi)
	movaps %xmm4, 32(%rdi)
	movaps %xmm5, 48(%rdi)
	addq $64, %rdi
	cmpq %rdx, %rdi
	jb .Lround
.Llast64:
	movups %xmm6, -64(%rcx)
	movups %xmm7, -48(%rcx)
	movups %xmm3, -32(%rcx)
	movups %xmm1, -16(%rcx)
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
	.size memcpy, .-memcpy
	.section .note.GNU-stack,"",@progbits
