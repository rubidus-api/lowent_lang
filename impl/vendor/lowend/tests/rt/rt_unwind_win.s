# rt_unwind_win.s - see rt_unwind_win.c.
	.text
	.globl pinned, pinned_call
	.def pinned; .scl 2; .type 32; .endef
	.seh_proc pinned
pinned: # pinned(function, eleven 64-bit arguments, or'ed into the flags)
	pushq %rbp
	.seh_pushreg %rbp
	pushq %rbx
	.seh_pushreg %rbx
	pushq %rsi
	.seh_pushreg %rsi
	pushq %rdi
	.seh_pushreg %rdi
	pushq %r12
	.seh_pushreg %r12
	pushq %r13
	.seh_pushreg %r13
	pushq %r14
	.seh_pushreg %r14
	pushq %r15
	.seh_pushreg %r15
	subq $1192, %rsp
	.seh_stackalloc 1192
	.irp k, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	movaps %xmm\k, 1024 + 16 * (\k - 6)(%rsp)
	.seh_savexmm %xmm\k, 1024 + 16 * (\k - 6)
	.endr
	.seh_endprologue
	movq %rsp, pinned_sp(%rip)
	movq %rcx, %rax
	movq %rdx, %r10
	movq %r8, %rdi
	.irp k, 4, 5, 6, 7, 8, 9, 10
	movq 8 * \k(%r10), %r11
	movq %r11, 8 * \k(%rsp)
	.endr
	.irp k, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	movaps pinned_x + 16 * (\k - 6)(%rip), %xmm\k
	.endr
	movq (%r10), %rcx
	movq 8(%r10), %rdx
	movq 16(%r10), %r8
	movq 24(%r10), %r9
	movq $1003, %rbx
	movq $1005, %rbp
	movq $1006, %rsi
	movq $1012, %r12
	movq $1013, %r13
	movq $1014, %r14
	movq $1015, %r15
	pushfq
	orq %rdi, (%rsp)
	movq $1007, %rdi
	popfq
	call *%rax
pinned_call:
	movq %rbx, pinned_got(%rip)
	movq %rbp, pinned_got + 8(%rip)
	movq %rsi, pinned_got + 16(%rip)
	movq %rdi, pinned_got + 24(%rip)
	movq %r12, pinned_got + 32(%rip)
	movq %r13, pinned_got + 40(%rip)
	movq %r14, pinned_got + 48(%rip)
	movq %r15, pinned_got + 56(%rip)
	movq %rsp, pinned_got + 64(%rip)
	.irp k, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	movaps %xmm\k, pinned_gotx + 16 * (\k - 6)(%rip)
	movaps 1024 + 16 * (\k - 6)(%rsp), %xmm\k
	.endr
	addq $1192, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rdi
	popq %rsi
	popq %rbx
	popq %rbp
	ret
	.seh_endproc
