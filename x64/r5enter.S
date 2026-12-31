/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Entering 32-bit code from r5run's 64-bit Renku thread. Renku's GDT has a
 * flat 32-bit user code segment (0x1b) beside its 64-bit one (0x2b) and the
 * user data segment (0x23); an iretq to 0x1b runs in compatibility mode.
 * The way back is only through signals: the kernel starts each handler with
 * the thread's own TLS, and sigreturn reloads the 32-bit context. The idea
 * follows Neo98's Renku direct-CPU bridge (~/Projects/neo98-cpu/tools/
 * direct_bridge_renku.S), written anew here.
 */
	.text
	.p2align 4
/* void r5_enter32(uint32_t eip, uint32_t esp, uint32_t fsSelector) */
	.globl r5_enter32
	.type r5_enter32,@function
r5_enter32:
	movl	$0x23, %eax
	movw	%ax, %ds
	movw	%ax, %es
	movw	%dx, %fs
	movl	%esi, %esi
	movl	%edi, %edi
	pushq	$0x23			/* ss */
	pushq	%rsi			/* esp */
	pushq	$0x202			/* eflags: IF */
	pushq	$0x1b			/* cs: 32-bit user code */
	pushq	%rdi			/* eip */
	xorl	%eax, %eax
	xorl	%ebx, %ebx
	xorl	%ecx, %ecx
	xorl	%edx, %edx
	xorl	%esi, %esi
	xorl	%edi, %edi
	xorl	%ebp, %ebp
	iretq
	.size r5_enter32,.-r5_enter32

/* The 32-bit test of r5run --selftest (milestone 1), copied below 4 GB.
   It calls the R5-style stub `mov $0x7fff,%eax; int $0x25; ret` with
   arguments (41, count) count times, then calls 0x7ffe (exit) with the
   last result. Position independent. */
	.section .rodata
	.globl r5_selftest32, r5_selftest32_end
	.code32
r5_selftest32:
	movl	$0, %ecx
	movl	$0, %esi
1:	pushl	%ecx
	pushl	$41
	call	2f
	addl	$4, %esp
	popl	%ecx
	movl	%eax, %esi
	incl	%ecx
	cmpl	%ecx, %fs:0		/* the loop count is in TLS slot 0 */
	ja	1b
	pushl	%esi
	pushl	$0			/* fake return address */
	movl	$0x7ffe, %eax
	int	$0x25
	ud2
2:	movl	$0x7fff, %eax
	int	$0x25
	ret
r5_selftest32_end:

/* What R5's kernel exported to libroot (its _KERNEL_ image): libroot's
   memcpy and memset jump to these. Copied below 4 GB with the stubs. */
	.globl r5_kernel32, r5_kernel32_end, r5_memcpy32, r5_memset32
r5_kernel32:
r5_memcpy32:				/* memcpy_internal(dst, src, n) */
	pushl	%edi
	pushl	%esi
	movl	12(%esp), %edi
	movl	16(%esp), %esi
	movl	20(%esp), %ecx
	movl	%edi, %eax
	cld
	rep movsb
	popl	%esi
	popl	%edi
	ret
r5_memset32:				/* memset_internal(dst, c, n) */
	pushl	%edi
	movl	8(%esp), %edi
	movzbl	12(%esp), %eax
	movl	16(%esp), %ecx
	movl	%edi, %edx
	cld
	rep stosb
	movl	%edx, %eax
	popl	%edi
	ret
r5_kernel32_end:
	.code64
	.section .note.GNU-stack,"",@progbits
