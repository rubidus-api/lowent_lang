# start_x86-64-windows.s - where a program starts on Windows: the C library (the Universal CRT) reads the
# command line, main runs, and its value ends the program. lowend build puts it into a program that brings no
# mainCRTStartup.
	.text
	.globl mainCRTStartup
	.def mainCRTStartup; .scl 2; .type 32; .endef
	.seh_proc mainCRTStartup
mainCRTStartup:
	pushq %rbx
	.seh_pushreg %rbx
	subq $32, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movl $1, %ecx			# a console program: abort writes to stderr and opens no window
	call _set_app_type
	movl $1, %ecx			# the arguments as they are, * and ? not expanded
	call _configure_narrow_argv
	call _initialize_narrow_environment
	call __p___argv
	movq (%rax), %rbx
	call __p___argc
	movl (%rax), %ecx
	movq %rbx, %rdx
	call main
	movl %eax, %ecx
	call exit
	int3
	.seh_endproc
