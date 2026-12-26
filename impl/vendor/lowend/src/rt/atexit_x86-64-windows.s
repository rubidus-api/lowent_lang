# atexit_x86-64-windows.s - what C compiled for the Universal CRT expects of the start and not of the DLL:
# atexit, and for mingw-w64's libucrt.a a word that says this is a program and no DLL.
	.text
	.globl atexit
	.def atexit; .scl 2; .type 32; .endef
atexit:
	jmp _crt_atexit

	.data
	.globl __mingw_module_is_dll
__mingw_module_is_dll:
	.byte 0
