ENTRY(_head)
SECTIONS
{
	. = 0;
	.text : { *(.text.head) *(.text*) }
	.rodata : { *(.rodata*) }
	.data : { *(.data*) }
	. = ALIGN(16);
	_bss_start = .;
	.bss : { *(.bss*) *(COMMON) *(.el2stack) PROVIDE(_el2_stack_top = .); }
	. = ALIGN(16);
	_bss_end = .;
	. += 0x8000;
	. = ALIGN(16);
	_stack_top = .;
	. = ALIGN(4096);
	_sec_stacks = .;
	. += 8 * 0x1000;
	/* --gpu-fw only (gs201): the MCU scratch, > 1 MiB, kept out of .bss so start.S's adr reaches _bss_end/_stack_top; NOT zeroed by start.S
	 * (gpufw.c zeroes it). Empty in every other build. */
	.gpufw (NOLOAD) : ALIGN(4096) { *(.gpufw) }
	_end = .;
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
