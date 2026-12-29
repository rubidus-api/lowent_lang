# start_aarch64.s - start_x86-64.s for aarch64 Linux: argc and argv from the stack and the loader's
# exit routine (x0) go to the C library's __libc_start_main, which calls main and exits with its value.
	.text
	.globl _start
	.type _start,@function
_start:
	mov x29, #0
	mov x30, #0
	mov x5, x0
	ldr x1, [sp]
	add x2, sp, #8
	mov x6, sp
	mov x3, #0
	mov x4, #0
	adrp x0, main
	add x0, x0, :lo12:main
	bl __libc_start_main
	udf #0
	.size _start, .-_start
	.section .note.GNU-stack,"",@progbits
