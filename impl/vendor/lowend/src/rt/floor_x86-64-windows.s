# floor_x86-64-windows.s - x86-64 Windows by kernel32.dll: what stands for the functions of the C library that
# lowend's own trap routine and main call, when a program has no such library.
	.macro func name
	.globl \name
	.def \name; .scl 2; .type 32; .endef
\name:
	.endm

	.text
	.seh_proc __lw_write
	func __lw_write			# (file 1 or 2, bytes, count): how many it wrote, or -1
	pushq %rbx
	.seh_pushreg %rbx
	pushq %rsi
	.seh_pushreg %rsi
	subq $56, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	movq %rdx, %rbx
	movl $0x40000000, %esi		# WriteFile counts in 32 bits
	cmpq %rsi, %r8
	cmovbq %r8, %rsi
	negl %ecx
	subl $10, %ecx			# STD_OUTPUT_HANDLE is -11, STD_ERROR_HANDLE -12
	call GetStdHandle
	movq %rax, %rcx
	movq %rbx, %rdx
	movl %esi, %r8d
	leaq 48(%rsp), %r9
	movq $0, 32(%rsp)
	call WriteFile
	testl %eax, %eax
	movl 48(%rsp), %ecx
	movq $-1, %rax
	cmovneq %rcx, %rax
	addq $56, %rsp
	popq %rsi
	popq %rbx
	ret
	.seh_endproc

	.seh_proc __lw_exit
	func __lw_exit			# nothing is held back that would be written now
	func __lw__exit
	subq $40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	call ExitProcess
	int3
	.seh_endproc

	func __lw_fflush
	xorl %eax, %eax
	ret

	func __lw_strlen
	xorl %eax, %eax
1:	cmpb $0, (%rcx,%rax)
	je 2f
	incq %rax
	jmp 1b
2:	ret
