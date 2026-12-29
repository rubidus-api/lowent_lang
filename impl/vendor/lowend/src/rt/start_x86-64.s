# start_x86-64.s - where a program starts: the x86-64 System V entry point hands
# argc, argv and the loader's exit routine (rdx) to the C library's __libc_start_main, which calls
# main and exits with its value. lowend build puts it into a program that brings no _start.
	.text
	.globl _start
	.type _start,@function
_start:
	xorl %ebp, %ebp
	movq %rdx, %r9
	popq %rsi
	movq %rsp, %rdx
	andq $-16, %rsp
	pushq %rax
	pushq %rsp
	xorl %r8d, %r8d
	xorl %ecx, %ecx
	leaq main(%rip), %rdi
	call *__libc_start_main@GOTPCREL(%rip)
	hlt
	.size _start, .-_start
	.section .note.GNU-stack,"",@progbits
