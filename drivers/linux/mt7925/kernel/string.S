/* SPDX-License-Identifier: GPL-2.0-only */
/* Memory functions that the compiler and Linux both call. */
	.text
	.globl memcpy, __memcpy, memmove, __memmove, memset, __memset
memcpy:
__memcpy:
	movq	%rdi, %rax
	movq	%rdx, %rcx
	rep movsb
	ret
memmove:
__memmove:
	movq	%rdi, %rax
	movq	%rdx, %rcx
	movq	%rdi, %r8
	subq	%rsi, %r8
	cmpq	%rdx, %r8		/* copy backwards if the end overlaps */
	jb	1f
	rep movsb
	ret
1:	leaq	-1(%rdi, %rdx), %rdi
	leaq	-1(%rsi, %rdx), %rsi
	std
	rep movsb
	cld
	ret
memset:
__memset:
	movq	%rdi, %r8
	movl	%esi, %eax
	movq	%rdx, %rcx
	rep stosb
	movq	%r8, %rax
	ret
