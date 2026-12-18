/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * bool start(const struct wifi_host *, struct wifi_calls *), Microsoft calling
 * convention, at offset 0. The image may run at any address, so first apply
 * its own relocations, which are all "base plus constant".
 */
	.section .head.text, "ax"
	.globl image_head
image_head:
	jmp	1f
	.balign 8
	.quad	0x3149464957494f43	/* "COIWIFI1" */
	.quad	image_end - image_head	/* bytes in memory, zeroed after the file */
1:	pushq	%rsi
	pushq	%rdi
	leaq	image_head(%rip), %rax
	leaq	image_relocations(%rip), %rsi
	leaq	image_relocations_end(%rip), %rdi
2:	cmpq	%rdi, %rsi
	jae	3f
	cmpl	$8, 8(%rsi)		/* R_X86_64_RELATIVE */
	jne	4f
	movq	(%rsi), %r10
	movq	16(%rsi), %r11
	addq	%rax, %r11
	movq	%r11, (%rax, %r10)
	addq	$24, %rsi
	jmp	2b
3:	popq	%rdi
	popq	%rsi
	jmp	image_start
4:	popq	%rdi
	popq	%rsi
	xorl	%eax, %eax
	ret
