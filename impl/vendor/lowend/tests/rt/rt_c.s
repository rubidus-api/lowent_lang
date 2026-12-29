# rt_c.s - C-ABI functions written in assembly for lowend to call (tests/golden/native_c.gir).
#
# Written by hand, not by a C compiler, so that nothing the callee does by habit hides a
# mistake of the caller: a C compiler may widen a narrow argument itself, or leave the bits
# above a narrow result clean. Each function does what SysV x86-64 allows and no more.
# Taken by GNU as and llvm-mc alike.

	.text

# c_s8, c_z8, c_s16, c_z16, c_b: return the 32 bits of the first argument as they came. SysV
# has the caller widen a char, short or _Bool argument to 32 bits; this shows how it did.
	.globl c_s8
	.globl c_z8
	.globl c_s16
	.globl c_z16
	.globl c_b
	.type c_s8,@function
	.type c_z8,@function
	.type c_s16,@function
	.type c_z16,@function
	.type c_b,@function
c_s8:
c_z8:
c_s16:
c_z16:
c_b:
	movl %edi, %eax
	ret
	.size c_s8, .-c_s8
	.size c_z8, .-c_z8
	.size c_s16, .-c_s16
	.size c_z16, .-c_z16
	.size c_b, .-c_b

# c_dirty8, c_dirty16, c_dirty32, c_dirty1: a narrow result (0x85, 0x8001, 0x80000001, 1)
# with every bit above it set. SysV leaves those bits undefined (bits 1 to 7 of a _Bool too
# are the callee's to clear, so c_dirty1 clears them and dirties only from bit 8 up).
	.globl c_dirty8
	.type c_dirty8,@function
c_dirty8:
	movq $-123, %rax
	ret
	.size c_dirty8, .-c_dirty8

	.globl c_dirty16
	.type c_dirty16,@function
c_dirty16:
	movq $-32767, %rax
	ret
	.size c_dirty16, .-c_dirty16

	.globl c_dirty32
	.type c_dirty32,@function
c_dirty32:
	movabsq $0xffffffff80000001, %rax
	ret
	.size c_dirty32, .-c_dirty32

	.globl c_dirty1
	.type c_dirty1,@function
c_dirty1:
	movq $-255, %rax
	ret
	.size c_dirty1, .-c_dirty1

# c_aligned: 1 when the stack was aligned as SysV says on entry (rsp + 8 a multiple of 16),
# else 0.
	.globl c_aligned
	.type c_aligned,@function
c_aligned:
	leaq 8(%rsp), %rax
	testl $15, %eax
	sete %al
	movzbl %al, %eax
	ret
	.size c_aligned, .-c_aligned

# c_clobber: returns its first argument plus one, having overwritten every register SysV lets
# a callee overwrite: rax rcx rdx rsi rdi r8-r11 and xmm0-xmm15.
	.globl c_clobber
	.type c_clobber,@function
c_clobber:
	leaq 1(%rdi), %rax
	movabsq $0x5a5a5a5a5a5a5a5a, %rcx
	movq %rcx, %rdx
	movq %rcx, %rsi
	movq %rcx, %rdi
	movq %rcx, %r8
	movq %rcx, %r9
	movq %rcx, %r10
	movq %rcx, %r11
	pcmpeqd %xmm0, %xmm0
	pcmpeqd %xmm1, %xmm1
	pcmpeqd %xmm2, %xmm2
	pcmpeqd %xmm3, %xmm3
	pcmpeqd %xmm4, %xmm4
	pcmpeqd %xmm5, %xmm5
	pcmpeqd %xmm6, %xmm6
	pcmpeqd %xmm7, %xmm7
	pcmpeqd %xmm8, %xmm8
	pcmpeqd %xmm9, %xmm9
	pcmpeqd %xmm10, %xmm10
	pcmpeqd %xmm11, %xmm11
	pcmpeqd %xmm12, %xmm12
	pcmpeqd %xmm13, %xmm13
	pcmpeqd %xmm14, %xmm14
	pcmpeqd %xmm15, %xmm15
	ret
	.size c_clobber, .-c_clobber

	.section .note.GNU-stack,"",@progbits
