# write_x86-64-windows.s - write(file, bytes, count) by the C library's _write, which counts in 32 bits.
	.text
	.globl write
	.def write; .scl 2; .type 32; .endef
	.seh_proc write
write:
	subq $40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	movl $0x40000000, %eax
	cmpq %rax, %r8
	cmovaq %rax, %r8
	call _write
	cltq
	addq $40, %rsp
	ret
	.seh_endproc
