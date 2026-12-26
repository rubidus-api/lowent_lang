# stdio_x86-64-windows.s - printf, scanf and their family, which the Universal CRT has only under other
# names: its headers define them in the program, over four functions of the DLL. A va_list on Windows points at
# the arguments, 8 bytes each; the first four have places above the return address, where these put the ones
# that came in registers.
	.text
	.macro func name
	.globl \name
	.def \name; .scl 2; .type 32; .endef
\name:
	.endm

	.macro frame name		# func with room for a call of six arguments and two values
	func \name
	.seh_proc \name
	subq $72, %rsp
	.seh_stackalloc 72
	.seh_endprologue
	.endm

	.macro done
	addq $72, %rsp
	ret
	.seh_endproc
	.endm

# to a stream: (options, stream, format, locale, arguments)
	.macro stream name, inner, options
	frame \name
	movq %r8, 32(%rsp)
	xorl %r9d, %r9d
	movq %rdx, %r8
	movq %rcx, %rdx
	movl $\options, %ecx
	call \inner
	done
	.endm

# to or from stdin (0) or stdout (1): the stream first, then the function above
	.macro standard name, inner, number
	frame \name
	movq %rcx, 48(%rsp)
	movq %rdx, 56(%rsp)
	movl $\number, %ecx
	call __acrt_iob_func
	movq %rax, %rcx
	movq 48(%rsp), %rdx
	movq 56(%rsp), %r8
	call \inner
	done
	.endm

# in memory, (buffer, size, format, arguments): (options, buffer, size, format, locale, arguments)
	.macro memory name, inner, options
	frame \name
	movq %r9, 40(%rsp)
	movq $0, 32(%rsp)
	movq %r8, %r9
	movq %rdx, %r8
	movq %rcx, %rdx
	movl $\options, %ecx
	call \inner
	movl $-1, %ecx			# any failure is -1
	testl %eax, %eax
	cmovsl %ecx, %eax
	done
	.endm

	stream vfprintf, __stdio_common_vfprintf, 0
	stream vfscanf, __stdio_common_vfscanf, 0
	standard vprintf, vfprintf, 1
	standard vscanf, vfscanf, 0
	memory vsnprintf, __stdio_common_vsprintf, 2	# C's: ends with 0, gives the length it would take
	memory _vsnprintf, __stdio_common_vsprintf, 1	# the old one: -1 when it does not fit
	memory __lw_vsnscanf, __stdio_common_vsscanf, 0

	.macro unsized name, inner	# (buffer, format, arguments), whatever the size
	func \name
	movq %r8, %r9
	movq %rdx, %r8
	movq $-1, %rdx
	jmp \inner
	.endm
	unsized vsprintf, _vsnprintf
	unsized vsscanf, __lw_vsnscanf

	.macro dots1 name, inner	# (format, ...)
	func \name
	movq %rdx, 16(%rsp)
	movq %r8, 24(%rsp)
	movq %r9, 32(%rsp)
	leaq 16(%rsp), %rdx
	jmp \inner
	.endm
	dots1 printf, vprintf
	dots1 scanf, vscanf

	.macro dots2 name, inner	# (stream or buffer, format, ...)
	func \name
	movq %r8, 24(%rsp)
	movq %r9, 32(%rsp)
	leaq 24(%rsp), %r8
	jmp \inner
	.endm
	dots2 fprintf, vfprintf
	dots2 fscanf, vfscanf
	dots2 sprintf, vsprintf
	dots2 sscanf, vsscanf

	.macro dots3 name, inner	# (buffer, size, format, ...)
	func \name
	movq %r9, 32(%rsp)
	leaq 32(%rsp), %r9
	jmp \inner
	.endm
	dots3 snprintf, vsnprintf
	dots3 _snprintf, _vsnprintf
