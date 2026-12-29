# start-none_x86-64.s - where a program without libc starts: main gets argc, argv and the environment from
# the stack the kernel made, and its value ends the program.
	.text
	.globl _start
	.type _start,@function
_start:
	xorl %ebp, %ebp
	movl (%rsp), %edi
	leaq 8(%rsp), %rsi
	leaq 8(%rsi,%rdi,8), %rdx
	andq $-16, %rsp
	call main
	movl %eax, %edi
	call __lw_exit
	hlt
	.size _start, .-_start
	.section .note.GNU-stack,"",@progbits
