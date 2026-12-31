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
	subl	%esi, %eax		/* dst above src and overlapping? */
	cmpl	%ecx, %eax
	jb	1f
	movl	%edi, %eax
	cld
	rep movsb
	popl	%esi
	popl	%edi
	ret
1:	/* copy backwards, as memmove: R5 callers may rely on it */
	movl	%edi, %eax
	leal	-1(%esi,%ecx), %esi
	leal	-1(%edi,%ecx), %edi
	std
	rep movsb
	cld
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

/* r5run --selftest-fast: the same loop as r5_selftest32, but each call
   is a far call into 64-bit code (no fault, no signal): an experiment in
   what a trap-free path would cost. The far pointer {offset, 0x2b} is at
   the copy's start + 0xf8 (filled in by r5_selftest_fast). */
	.globl r5_fasttest32, r5_fasttest32_end
r5_fasttest32:
	call	9f
9:	popl	%ebx
	movl	$0, %ecx
	movl	$0, %esi
1:	pushl	%ecx
	pushl	$41
	call	2f
	addl	$4, %esp
	popl	%ecx
	movl	%eax, %esi
	incl	%ecx
	cmpl	%ecx, %fs:0
	ja	1b
	pushl	%esi
	pushl	$0
	movl	$0x7ffe, %eax
	int	$0x25
	ud2
2:	movl	$0x7fff, %eax
	lcall	*(0xf8 - (9b - r5_fasttest32))(%ebx)
	ret
r5_fasttest32_end:
	.code64

/* The 64-bit landing of that far call, copied below 4 GB (a 32-bit far
   pointer can't reach r5run's own code). %fs still has R5's TLS base:
   %fs:1008 holds this thread's host stack. Calls
   uint64_t r5_fast_dispatch(uint32_t number, uint32_t* args), which gives
   back %eax in the low half and the %fs selector in the high half. */
	.globl r5_fastgate64, r5_fastgate64_end
r5_fastgate64:
	movl	%esp, %esp
	movq	%rsp, %r10
	movq	%fs:1008, %rsp
	pushq	%r10
	pushq	%rsi
	pushq	%rdi
	pushq	%rbx
	movl	%eax, %edi
	leaq	12(%r10), %rsi		/* CS:EIP of the lcall, the caller's return */
	movabsq	$r5_fast_dispatch, %rax
	call	*%rax
	movq	%rax, %rdx
	shrq	$32, %rdx
	movw	%dx, %fs
	popq	%rbx
	popq	%rdi
	popq	%rsi
	popq	%rsp
	lretl
r5_fastgate64_end:
	.section .note.GNU-stack,"",@progbits
