# rt_export.s - a C-ABI caller of lowend's exported functions (tests/golden/native_export.gir),
# written in assembly so that it does what a C caller may and a C compiler might not: leave
# the bits above narrow arguments set, and look at every callee-saved register afterwards.
# Taken by GNU as and llvm-mc alike.

	.text

# a_drive(k): calls a function lowend compiled and marked export (tests/golden/native_export.gir)
# as a C caller may: the bits above each narrow argument dirty, a marker in every callee-saved
# register (rbx rbp r12-r15), the stack aligned. Returns the callee's answer, or -77 when a
# callee-saved register came back changed. k = 0: x_mix with i8 0x85, i16 0x8001,
# i32 0x80000001, i1 1, i64 5, i8 -1, each but the i64 with every bit above it set; k = 1-4:
# x_al1-x_al4 (frames of different sizes; each asks c_aligned) with 0 for each argument.
	.globl a_drive
	.type a_drive,@function
a_drive:
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	subq $8, %rsp
	movq %rdi, %rax
	movabsq $0x0b0b0b0b0b0b0b01, %rbx
	movabsq $0x0b0b0b0b0b0b0b02, %rbp
	movabsq $0x0b0b0b0b0b0b0b03, %r12
	movabsq $0x0b0b0b0b0b0b0b04, %r13
	movabsq $0x0b0b0b0b0b0b0b05, %r14
	movabsq $0x0b0b0b0b0b0b0b06, %r15
	xorl %edi, %edi
	xorl %esi, %esi
	cmpq $1, %rax
	je 1f
	cmpq $2, %rax
	je 2f
	cmpq $3, %rax
	je 3f
	cmpq $4, %rax
	je 4f
	movq $-123, %rdi
	movabsq $0xdeadbeef00008001, %rsi
	movabsq $0xffffffff80000001, %rdx
	movabsq $0xabcdef0000000001, %rcx
	movl $5, %r8d
	movabsq $0x12345678abcdefff, %r9
	call x_mix@PLT
	jmp 5f
1:	call x_al1@PLT
	jmp 5f
2:	call x_al2@PLT
	jmp 5f
3:	call x_al3@PLT
	jmp 5f
4:	call x_al4@PLT
5:	movabsq $0x0b0b0b0b0b0b0b01, %rcx
	cmpq %rcx, %rbx
	jne 6f
	movabsq $0x0b0b0b0b0b0b0b02, %rcx
	cmpq %rcx, %rbp
	jne 6f
	movabsq $0x0b0b0b0b0b0b0b03, %rcx
	cmpq %rcx, %r12
	jne 6f
	movabsq $0x0b0b0b0b0b0b0b04, %rcx
	cmpq %rcx, %r13
	jne 6f
	movabsq $0x0b0b0b0b0b0b0b05, %rcx
	cmpq %rcx, %r14
	jne 6f
	movabsq $0x0b0b0b0b0b0b0b06, %rcx
	cmpq %rcx, %r15
	je 7f
6:	movq $-77, %rax
7:	addq $8, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	ret
	.size a_drive, .-a_drive

	.section .note.GNU-stack,"",@progbits
