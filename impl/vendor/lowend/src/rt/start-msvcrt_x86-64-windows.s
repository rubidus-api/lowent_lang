# start-msvcrt_x86-64-windows.s - the start of a program that uses the old C library of Windows (msvcrt.dll):
# it reads the command line, main runs, and its value ends the program. lowend build puts it in when
# --libc asks for that library and the program brings no mainCRTStartup.
	.text
	.globl mainCRTStartup
	.def mainCRTStartup; .scl 2; .type 32; .endef
	.seh_proc mainCRTStartup
mainCRTStartup:
	subq $72, %rsp
	.seh_stackalloc 72
	.seh_endprologue
	leaq 48(%rsp), %rcx
	leaq 56(%rsp), %rdx
	leaq 64(%rsp), %r8
	xorl %r9d, %r9d
	leaq 40(%rsp), %rax
	movl %r9d, (%rax)
	movq %rax, 32(%rsp)
	call __getmainargs
	movl 48(%rsp), %ecx
	movq 56(%rsp), %rdx
	movq 64(%rsp), %r8
	call main
	movl %eax, %ecx
	call exit
	int3
	.seh_endproc
