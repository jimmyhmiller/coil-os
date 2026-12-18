/* SPDX-License-Identifier: GPL-2.0-only */
/* A flat image that head.S relocates to wherever it was loaded. */
ENTRY(image_head)
SECTIONS
{
	. = 0;
	.text : {
		KEEP(*(.head.text))
		*(.text .text.* .init.text .init.text.* .exit.text .exit.text.*)
		*(.noinstr.text .entry.text .altinstr_aux .meminit.text .ref.text)
	}
	.rodata : ALIGN(64) {
		*(.rodata .rodata.* .init.rodata .init.rodata.* .data.rel.ro .data.rel.ro.*)
		*(__param)
	}
	.initcalls : ALIGN(8) {
		image_initcalls = .;
		/* Linux start-up order */
		KEEP(*(.initcallearly.init))
		KEEP(*(.initcall0.init))
		KEEP(*(.initcall0s.init))
		KEEP(*(.initcall1.init))
		KEEP(*(.initcall1s.init))
		KEEP(*(.initcall2.init))
		KEEP(*(.initcall2s.init))
		KEEP(*(.initcall3.init))
		KEEP(*(.initcall3s.init))
		KEEP(*(.initcall4.init))
		KEEP(*(.initcall4s.init))
		KEEP(*(.initcall5.init))
		KEEP(*(.initcall5s.init))
		KEEP(*(.initcallrootfs.init))
		KEEP(*(.initcall6.init))
		KEEP(*(.initcall6s.init))
		KEEP(*(.initcall7.init))
		KEEP(*(.initcall7s.init))
		image_initcalls_end = .;
	}
	.rela.dyn : ALIGN(8) {
		image_relocations = .;
		*(.rela .rela.*)
		image_relocations_end = .;
	}
	.data : ALIGN(64) {
		*(.data .data.* .init.data .init.data.* .ref.data)
		const_pcpu_hot = pcpu_hot;
	}
	.bss : ALIGN(64) {
		*(.bss .bss.* COMMON)
		. = ALIGN(4096);
	}
	image_end = .;
	/DISCARD/ : {
		*(.discard .discard.* .comment .note .note.* .modinfo .modinfo.*)
		*(__bug_table __ex_table .altinstructions .altinstr_replacement .smp_locks)
		*(.exitcall.exit .export_symbol .eh_frame .llvm_addrsig .dynamic .dynsym
		  .dynstr .gnu.hash .hash)
	}
}
