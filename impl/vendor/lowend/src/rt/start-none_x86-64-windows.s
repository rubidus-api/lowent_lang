# start-none_x86-64-windows.s - where a program without a C library starts on Windows: main gets argc and argv,
# in UTF-8, from the line kernel32.dll gives, and its value ends the program.
	.text
	.globl mainCRTStartup
	.def mainCRTStartup; .scl 2; .type 32; .endef
	.seh_proc mainCRTStartup
mainCRTStartup:
	pushq %rbx
	.seh_pushreg %rbx
	pushq %rsi
	.seh_pushreg %rsi
	subq $40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	call GetCommandLineW
	movq %rax, %rbx
	movq $-1, %rsi
1:	incq %rsi			# its length, in units of 16 bits
	cmpw $0, (%rbx,%rsi,2)
	jne 1b
	xorl %ecx, %ecx			# VirtualAlloc(null, 7 * length + 17, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)
	imulq $7, %rsi, %rdx
	addq $17, %rdx
	movl $0x3000, %r8d
	movl $4, %r9d
	call VirtualAlloc
	movl $255, %ecx
	testq %rax, %rax
	je 2f
	movq %rbx, %rcx
	movq %rsi, %rdx
	movq %rax, %r8
	movq %rax, %rbx
	call __lw_args
	movl %eax, %ecx
	movq %rbx, %rdx
	xorl %r8d, %r8d
	call main
	movl %eax, %ecx
2:	call __lw_exit
	int3
	.seh_endproc
