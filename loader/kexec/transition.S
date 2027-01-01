/* SPDX-License-Identifier: GPL-2.0 */
/* SM-S918U: EL1, 4K pages, 39-bit VA. No stack use after TTBR0 switch.
 * The relocation loop follows Linux arm64's relocate_kernel.S cache rules.
 */
#include <linux/linkage.h>
#include <asm/assembler.h>
#include <asm/sysreg.h>

/* 5.15 arm64 no longer defines SCTLR_ELx_FLAGS; this is M|A|C|SA|I. */
#ifndef SCTLR_ELx_FLAGS
#define SCTLR_ELx_FLAGS 0x100f
#endif

.text
.align 4
/* x0: private identity PGD, x1: physical control page, x2: descriptor head,
 * x3: Image entry, x4: DTB. The high module mapping remains in TTBR1.
 */
SYM_FUNC_START(qkx_enter)
	msr daifset, #0xf
	/* First invalidate the old TTBR0 translations with walks disabled. */
	mrs x9, tcr_el1
	orr x9, x9, #(1 << 7)
	msr tcr_el1, x9
	isb
	dsb ishst
	tlbi vmalle1
	dsb ish
	/* Cortex-A510 erratum 2441009 (and other repeat-TLBI errata):
	 * repeat the invalidation after a dsb before using the new TTBR0.
	 */
	tlbi vmalle1
	dsb ish
	isb
	msr ttbr0_el1, x0
	/* T0SZ=25, TG0=4K; preserve cacheability/shareability and TTBR1. */
	bic x9, x9, #0x3f
	mov x10, #25
	orr x9, x9, x10
	bic x9, x9, #(3 << 14)
	bic x9, x9, #(1 << 37)
	bic x9, x9, #(1 << 7)
	msr tcr_el1, x9
	isb
	br x1
SYM_FUNC_END(qkx_enter)

/* Copied to a separately allocated physical page. No external references. */
.align 4
SYM_CODE_START(qkx_reloc_start)
	bti jc
	mov x17, x3
	mov x18, x4
	mov x19, x2
	mrs x9, sctlr_el1
	ldr x10, =SCTLR_ELx_FLAGS
	bic x9, x9, x10
	pre_disable_mmu_workaround
	msr sctlr_el1, x9
	isb
	raw_dcache_line_size x15, x9
1:
	cbz x19, 5f
	/* Descriptor pages: { next, count, { source, destination }[255] }. */
	ldp x20, x21, [x19]
	add x19, x19, #16
2:
	cbz x21, 4f
	ldp x22, x23, [x19], #16
	mov x9, x23
	add x10, x23, #4096
3:
	dc ivac, x9
	add x9, x9, x15
	cmp x9, x10
	b.lo 3b
	dsb sy
	/* PAGE_SIZE bytes, both addresses page-aligned and nonoverlapping. */
	mov x11, #256
6:
	ldp x9, x10, [x22], #16
	stp x9, x10, [x23], #16
	subs x11, x11, #1
	b.ne 6b
	sub x21, x21, #1
	b 2b
4:
	mov x19, x20
	b 1b
5:
	dsb sy
	ic iallu
	dsb sy
	isb
	mov x0, x18
	mov x1, xzr
	mov x2, xzr
	mov x3, xzr
	br x17
	.ltorg
qkx_reloc_end:
SYM_CODE_END(qkx_reloc_start)
.global qkx_reloc_end

/* Reversible test of the very same TTBR0/physical/MMU-off transition.
 * x0..x4 are passed through to the physical code. The relocation loop uses
 * x17..x23, so preserve every callee-saved register and keep the translation
 * state in x24..x27 until the original SCTLR is restored and control returns
 * high. Keep all asynchronous exceptions masked through that interval and
 * retain the caller's DAIF in x28 until its translation context is restored.
 */
.align 4
SYM_FUNC_START(qkx_roundtrip)
	stp x19, x20, [sp, #-96]!
	stp x21, x22, [sp, #16]
	stp x23, x24, [sp, #32]
	stp x25, x26, [sp, #48]
	stp x27, x28, [sp, #64]
	str x30, [sp, #80]
	str x18, [sp, #88]
	mrs x28, daif
	msr daifset, #0xf
	mrs x25, ttbr0_el1
	mrs x26, sctlr_el1
	adr x27, .Lroundtrip_return
	/* Keep the kernel TCR (T0SZ/TG0 already match the 39-bit identity VA).
	 * Preserve the process ASID and set CnP like a normal TTBR0 load, then
	 * invalidate both the specific identity VA and the whole local TLB
	 * (with the Cortex-A510 repeat-TLBI workaround) plus the I-cache before
	 * branching into the physical alias.
	 */
	orr x11, x0, #1
	and x12, x25, #0xff00000000000000
	orr x11, x11, x12
	lsr x13, x1, #12
	msr ttbr0_el1, x11
	isb
	dsb ishst
	tlbi vaae1is, x13
	dsb ish
	tlbi vaae1is, x13
	dsb ish
	tlbi vmalle1is
	dsb ish
	tlbi vmalle1is
	dsb ish
	ic ialluis
	dsb ish
	isb
	br x1
.Lroundtrip_return:
	bti jc
	msr ttbr0_el1, x25
	isb
	dsb ishst
	tlbi vmalle1
	dsb nsh
	tlbi vmalle1
	dsb nsh
	ic ialluis
	dsb ish
	isb
	msr daif, x28
	ldr x18, [sp, #88]
	ldr x30, [sp, #80]
	ldp x27, x28, [sp, #64]
	ldp x25, x26, [sp, #48]
	ldp x23, x24, [sp, #32]
	ldp x21, x22, [sp, #16]
	ldp x19, x20, [sp], #96
	ret
SYM_FUNC_END(qkx_roundtrip)

.align 4
SYM_CODE_START(qkx_probe_phys_start)
	bti jc
	mrs x9, sctlr_el1
	/* Do not pool this mask: the assembler can reuse a literal in the
	 * separately copied relocation range, outside this probe's copy.
	 */
	.if (SCTLR_ELx_FLAGS >> 32)
	.error "qkx probe SCTLR mask exceeds 32 bits"
	.endif
	movz x10, #(SCTLR_ELx_FLAGS & 0xffff)
	movk x10, #(SCTLR_ELx_FLAGS >> 16), lsl #16
	bic x9, x9, x10
	pre_disable_mmu_workaround
	msr sctlr_el1, x9
	isb
	mrs x0, sctlr_el1
	and x0, x0, x10
	/* Result zero proves the cleared flags were read back while physical. */
	msr sctlr_el1, x26
	isb
	br x27
	.ltorg
.global qkx_probe_phys_end
qkx_probe_phys_end:
SYM_CODE_END(qkx_probe_phys_start)

/* Appended to the copied relocation code for its reversible scratch test.
 * qkx_reloc_start leaves the completion value in x0, restores SCTLR here,
 * then returns through the high mapping saved by qkx_roundtrip.
 */
.align 4
SYM_CODE_START(qkx_reloc_return_start)
	bti jc
	msr sctlr_el1, x26
	isb
	br x27
.global qkx_reloc_return_end
qkx_reloc_return_end:
SYM_CODE_END(qkx_reloc_return_start)

/* Diagnostic: switch TTBR0 to the identity map and read an 8-byte word
 * from the physical-code virtual address using a data access, then restore
 * the original TTBR0/TCR and return in the high mapping. x0=pgd phys,
 * x1=address to read. Returns the loaded value in x0.
 */
.align 4
SYM_FUNC_START(qkx_data_probe)
	stp x19, x20, [sp, #-48]!
	stp x21, x22, [sp, #16]
	stp x23, x30, [sp, #32]
	mrs x19, tcr_el1
	mrs x20, ttbr0_el1
	mrs x21, daif
	msr daifset, #0xf
	orr x9, x19, #(1 << 7)
	msr tcr_el1, x9
	isb
	dsb ishst
	tlbi vmalle1
	dsb ish
	tlbi vmalle1
	dsb ish
	isb
	msr ttbr0_el1, x0
	bic x9, x9, #0x3f
	mov x10, #25
	orr x9, x9, x10
	bic x9, x9, #(3 << 14)
	bic x9, x9, #(1 << 37)
	bic x9, x9, #(1 << 7)
	msr tcr_el1, x9
	isb
	ldr x22, [x1]
	mrs x9, tcr_el1
	orr x9, x9, #(1 << 7)
	msr tcr_el1, x9
	isb
	msr ttbr0_el1, x20
	dsb ishst
	tlbi vmalle1
	dsb ish
	tlbi vmalle1
	dsb ish
	isb
	msr tcr_el1, x19
	isb
	msr daif, x21
	mov x0, x22
	ldp x23, x30, [sp, #32]
	ldp x21, x22, [sp, #16]
	ldp x19, x20, [sp], #48
	ret
SYM_FUNC_END(qkx_data_probe)

/* Diagnostic: switch TTBR0 to the identity pgd and query AT S1E1R and
 * AT S12E1R for addr, storing the two PAR_EL1 values into out[0..1].
 * x0=pgd phys, x1=va, x2=out pointer.
 */
.align 4
SYM_FUNC_START(qkx_at_probe)
	stp x19, x20, [sp, #-64]!
	stp x21, x22, [sp, #16]
	stp x23, x24, [sp, #32]
	stp x25, x30, [sp, #48]
	mrs x20, ttbr0_el1
	mrs x21, daif
	mov x22, x2
	msr daifset, #0xf
	msr ttbr0_el1, x0
	isb
	dsb ishst
	tlbi vmalle1is
	dsb ish
	tlbi vmalle1is
	dsb ish
	isb
	at s1e1r, x1
	isb
	mrs x23, par_el1
	at s1e1w, x1
	isb
	mrs x24, par_el1
	msr ttbr0_el1, x20
	isb
	dsb ishst
	tlbi vmalle1is
	dsb ish
	tlbi vmalle1is
	dsb ish
	isb
	msr daif, x21
	stp x23, x24, [x22]
	ldp x25, x30, [sp, #48]
	ldp x23, x24, [sp, #32]
	ldp x21, x22, [sp, #16]
	ldp x19, x20, [sp], #64
	ret
SYM_FUNC_END(qkx_at_probe)

/* Execute code at a low VA (already executable at EL1 in the active mm)
 * using the SCTLR-save convention of qkx_probe_phys_start. Returns x0.
 */
.align 4
SYM_FUNC_START(qkx_direct_exec)
	stp x26, x27, [sp, #-32]!
	stp x28, x30, [sp, #16]
	mov x1, x0
	mrs x28, daif
	msr daifset, #0xf
	mrs x26, sctlr_el1
	adr x27, 1f
	br x1
1:
	bti jc
	msr daif, x28
	ldp x28, x30, [sp, #16]
	ldp x26, x27, [sp], #32
	ret
SYM_FUNC_END(qkx_direct_exec)

/* Safely store an 8-byte value through a temporary TTBR0 mapping.
 * x0=pgd phys, x1=address to write, x2=value. Returns 0 or -EFAULT if
 * the store faults (including a synchronous external abort).
 */
.align 4
SYM_FUNC_START(qkx_phys_store)
	stp x19, x20, [sp, #-64]!
	stp x21, x22, [sp, #16]
	stp x23, x30, [sp, #32]
	mrs x22, ttbr0_el1
	mrs x23, daif
	mov x20, x1
	mov x21, x2
	msr daifset, #0xf
	msr ttbr0_el1, x0
	isb
	dsb ishst
	tlbi vmalle1is
	dsb ish
	tlbi vmalle1is
	dsb ish
	isb
	mov x0, #0
1:
	str x21, [x20]
	dsb ish
	b 2f
.Lphys_fault:
	mov x0, #-14
2:
	msr ttbr0_el1, x22
	isb
	dsb ishst
	tlbi vmalle1is
	dsb ish
	tlbi vmalle1is
	dsb ish
	isb
	msr daif, x23
	ldp x23, x30, [sp, #32]
	ldp x21, x22, [sp, #16]
	ldp x19, x20, [sp], #64
	ret
	.section __ex_table, "a"
	.align 3
	.long 1b - ., .Lphys_fault - .
	.previous
SYM_FUNC_END(qkx_phys_store)

/* Reversible test of the exact qkx_enter TTBR0 switch. x0=identity pgd phys,
 * x1=low physical code address (must branch to x2). Switches TCR/TTBR0 as
 * qkx_enter does, branches to the physical code, returns through x2 into the
 * high mapping, then restores the original TCR/TTBR0/DAIF.
 */
.align 4
SYM_FUNC_START(qkx_enter_probe)
	stp x29, x30, [sp, #-96]!
	stp x19, x20, [sp, #16]
	stp x21, x22, [sp, #32]
	stp x23, x24, [sp, #48]
	stp x25, x26, [sp, #64]
	stp x27, x28, [sp, #80]
	mrs x19, ttbr0_el1
	mrs x20, tcr_el1
	mrs x21, daif
	adr x2, .Lenter_probe_return
	mov x3, xzr
	mov x4, xzr
	bl qkx_enter
.Lenter_probe_return:
	bti jc
	msr daifset, #0xf
	msr ttbr0_el1, x19
	isb
	dsb ishst
	tlbi vmalle1
	dsb ish
	tlbi vmalle1
	dsb ish
	isb
	msr tcr_el1, x20
	isb
	msr daif, x21
	ldp x27, x28, [sp, #80]
	ldp x25, x26, [sp, #64]
	ldp x23, x24, [sp, #48]
	ldp x21, x22, [sp, #32]
	ldp x19, x20, [sp, #16]
	ldp x29, x30, [sp], #96
	ret
SYM_FUNC_END(qkx_enter_probe)
