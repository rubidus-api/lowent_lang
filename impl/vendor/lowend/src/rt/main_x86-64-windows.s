# main_x86-64-windows.s - __main, which gcc calls at the start of a C main to run the constructors of
# C++: there are none in what lowend build links.
	.text
	.globl __main
	.def __main; .scl 2; .type 32; .endef
__main:
	ret
