# memset_x86-64.s - memset(to, byte, count) for a program without libc; its ways are those of memcpy_x86-64.s.
	.text
	.globl memset
	.type memset,@function
	.p2align 5
memset:
	movq %rdi, %rax
	movzbl %sil, %esi
	imull $0x01010101, %esi, %esi
	cmpq $16, %rdx
	jb .Lunder16
	movd %esi, %xmm0
	pshufd $0, %xmm0, %xmm0
	leaq (%rdi,%rdx), %rcx		# the end
	movups %xmm0, (%rdi)
	movups %xmm0, -16(%rcx)
	cmpq $32, %rdx
	jbe .Lnone
	movups %xmm0, 16(%rdi)
	movups %xmm0, -32(%rcx)
	cmpq $64, %rdx
	jbe .Lnone
	movups %xmm0, 32(%rdi)
	movups %xmm0, 48(%rdi)
	movups %xmm0, -64(%rcx)
	movups %xmm0, -48(%rcx)
	cmpq $128, %rdx
	jbe .Lnone
# The first and the last 64 bytes are written; the rest from a 16-byte place on, 64 a round.
	andq $-16, %rdi
	subq $64, %rcx
	addq $64, %rdi
	.p2align 5
.Lround:
	movaps %xmm0, (%rdi)
	movaps %xmm0, 16(%rdi)
	movaps %xmm0, 32(%rdi)
	movaps %xmm0, 48(%rdi)
	addq $64, %rdi
	cmpq %rcx, %rdi
	jb .Lround
.Lnone:
	ret

.Lunder16:
	cmpl $4, %edx
	jb .Lunder4
	movl %edx, %ecx
	andl $8, %ecx
	shrl $1, %ecx			# 4 from 8 bytes on, else 0
	movl %esi, (%rdi)
	movl %esi, -4(%rdi,%rdx)
	movl %esi, (%rdi,%rcx)
	negq %rcx
	addq %rdx, %rcx
	movl %esi, -4(%rdi,%rcx)
	ret
.Lunder4:
	testl %edx, %edx
	je .Lnone
	movb %sil, (%rdi)
	cmpl $1, %edx
	je .Lnone
	movw %si, -2(%rdi,%rdx)
	ret
	.size memset, .-memset
	.section .note.GNU-stack,"",@progbits
