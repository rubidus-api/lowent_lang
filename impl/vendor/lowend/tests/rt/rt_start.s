# rt_start.s - the start of a test executable: the x86-64 System V entry point hands
# argc, argv and the loader's exit routine (rdx) to glibc's __libc_start_main, which calls
# main and exits with its value. The test runtime's own; lowend's back end knows no runtime.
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
