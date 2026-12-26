# rt_unwind.s - see rt_unwind.c.
	.text
	.globl pinned, pinned_call
	.type pinned,@function
pinned:
	.cfi_startproc
	stp x29, x30, [sp, #-16]!
	.cfi_def_cfa_offset 16
	.cfi_offset x29, -16
	.cfi_offset x30, -8
	mov x19, #1019
	mov x20, #1020
	mov x21, #1021
	mov x22, #1022
	mov x23, #1023
	mov x24, #1024
	mov x25, #1025
	mov x26, #1026
	mov x27, #1027
	mov x28, #1028
	bl unwound
pinned_call:
	udf #0
	.cfi_endproc
	.size pinned, .-pinned
	.section .note.GNU-stack,"",@progbits
