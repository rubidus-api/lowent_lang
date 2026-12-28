# floor_x86-64.s - x86-64 Linux by its system calls. __lw_syscall is for programs; the others stand for
# the functions of libc that lowend's own trap routine and main call, when a program has no libc.
	.macro func name
	.globl \name
	.type \name,@function
\name:
	.endm

	.text
# i64 __lw_syscall(i64 number, i64 a, b, c, d, e, f): what the kernel gives, -errno for an error
	func __lw_syscall
	movq %rdi, %rax
	movq %rsi, %rdi
	movq %rdx, %rsi
	movq %rcx, %rdx
	movq %r8, %r10
	movq %r9, %r8
	movq 8(%rsp), %r9
	syscall
	ret
	.size __lw_syscall, .-__lw_syscall

	func __lw_write			# (file, bytes, count)
	movl $1, %eax
	syscall
	ret
	.size __lw_write, .-__lw_write

	func __lw_exit			# nothing is held back that would be written now
	func __lw__exit
	movl $231, %eax			# exit_group: every thread
	syscall
	hlt
	.size __lw__exit, .-__lw__exit

	func __lw_fflush
	xorl %eax, %eax
	ret
	.size __lw_fflush, .-__lw_fflush

	func __lw_strlen
	xorl %eax, %eax
1:	cmpb $0, (%rdi,%rax)
	je 2f
	incq %rax
	jmp 1b
2:	ret
	.size __lw_strlen, .-__lw_strlen
	.section .note.GNU-stack,"",@progbits
