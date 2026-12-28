# floor_aarch64.s - floor_x86-64.s for aarch64 Linux: __lw_syscall for programs, and what stands for the
# functions of libc that lowend's own trap routine and main call.
	.macro func name
	.globl \name
	.type \name,@function
\name:
	.endm

	.text
# i64 __lw_syscall(i64 number, i64 a, b, c, d, e, f): what the kernel gives, -errno for an error
	func __lw_syscall
	mov x8, x0
	mov x0, x1
	mov x1, x2
	mov x2, x3
	mov x3, x4
	mov x4, x5
	mov x5, x6
	svc #0
	ret
	.size __lw_syscall, .-__lw_syscall

	func __lw_write			// (file, bytes, count)
	mov x8, #64
	svc #0
	ret
	.size __lw_write, .-__lw_write

	func __lw_exit			// nothing is held back that would be written now
	func __lw__exit
	mov x8, #94			// exit_group: every thread
	svc #0
	udf #0
	.size __lw__exit, .-__lw__exit

	func __lw_fflush
	mov w0, #0
	ret
	.size __lw_fflush, .-__lw_fflush

	func __lw_strlen
	mov x1, x0
1:	ldrb w2, [x1], #1
	cbnz w2, 1b
	sub x0, x1, x0
	sub x0, x0, #1
	ret
	.size __lw_strlen, .-__lw_strlen
	.section .note.GNU-stack,"",@progbits
