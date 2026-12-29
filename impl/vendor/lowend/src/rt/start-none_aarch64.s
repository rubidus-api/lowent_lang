# start-none_aarch64.s - start-none_x86-64.s for aarch64 Linux: main gets argc, argv and the environment from
# the stack the kernel made, and its value ends the program.
	.text
	.globl _start
	.type _start,@function
_start:
	mov x29, #0
	mov x30, #0
	ldr x0, [sp]
	add x1, sp, #8
	add x2, x1, x0, lsl #3
	add x2, x2, #8
	bl main
	bl __lw_exit
	udf #0
	.size _start, .-_start
	.section .note.GNU-stack,"",@progbits
