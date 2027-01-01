// SPDX-License-Identifier: GPL-2.0
/* Android's memory protection (SMMU) still translates the audio processor's sound buffers through Android's tables.
 * Plain load: only looks and prints. go=1: switches translation off for that one context bank, like qkx_s23 does for
 * USB, storage and PCIe; but only if no foreign stream uses the same bank. Unloading with go=1 puts the old value back. */
#include <linux/io.h>
#include <linux/module.h>
#define SMMU 0x15000000
static bool go;
module_param(go, bool, 0400);
static void __iomem *b, *bank;
static u32 old;
static bool changed;

static int __init look_init(void)
{
	u32 id0, id1, smr, s2cr, shift; int i, j, n, cb = -1, others = 0;

	b = ioremap(SMMU, 0x100000);
	if (!b)
		return -ENOMEM;
	id0 = readl(b + 0x20); id1 = readl(b + 0x24);
	shift = id1 & BIT(31) ? 16 : 12;
	n = min_t(int, id0 & 0xff, 128);
	for (i = 0; i < n; i++) {
		smr = readl(b + 0x800 + 4 * i);
		if (!(smr & BIT(31)))
			continue;
		s2cr = readl(b + 0xc00 + 4 * i);
		for (j = 0; j < 3; j++) {
			static const u32 sid[] = { 0x1001, 0x1081, 0x1061 };

			if (((smr & 0x7fff) ^ sid[j]) & ~((smr >> 16) & 0x7fff))
				continue;
			pr_info("qkx_asmmu: stream %x: entry %d smr=%08x s2cr=%08x\n", sid[j], i, smr, s2cr);
			if (!(s2cr >> 16 & 3))
				cb = s2cr & 0xff;
		}
	}
	if (cb < 0) {
		pr_info("qkx_asmmu: no translated audio stream found\n");
		goto out;
	}
	for (i = 0; i < n; i++) {
		smr = readl(b + 0x800 + 4 * i);
		s2cr = readl(b + 0xc00 + 4 * i);
		if (!(smr & BIT(31)) || (s2cr >> 16 & 3) || (s2cr & 0xff) != cb)
			continue;
		j = smr & 0x7fff;
		if (j != 0x1001 && j != 0x1081 && j != 0x1061)
			others++;
		pr_info("qkx_asmmu: bank %d is used by stream %x mask %x\n", cb, j, smr >> 16 & 0x7fff);
	}
	bank = b + ((unsigned long)(1 << ((id1 >> 28 & 7) + 1)) << shift) + ((unsigned long)cb << shift);
	if (bank + 0x1000 > b + 0x100000)
		goto out;
	old = readl(bank);
	pr_info("qkx_asmmu: bank %d sctlr=%x fsr=%x foreign streams=%d\n", cb, old, readl(bank + 0x58), others);
	if (go && !others) {
		writel(old & ~BIT(0), bank);
		writel(readl(bank + 0x58), bank + 0x58);
		changed = true;
		pr_info("qkx_asmmu: translation off, sctlr now %x\n", readl(bank));
	}
	return 0;
out:
	iounmap(b);
	b = NULL;
	return go ? -ENODEV : 0;
}
static void __exit look_exit(void)
{
	if (!b)
		return;
	pr_info("qkx_asmmu: leaving, sctlr=%x fsr=%x\n", readl(bank), readl(bank + 0x58));
	if (changed)
		writel(old, bank);
	iounmap(b);
}
module_init(look_init);
module_exit(look_exit);
MODULE_DESCRIPTION("S23 audio stream memory protection");
MODULE_LICENSE("GPL");
