// SPDX-License-Identifier: GPL-2.0
/* Experimental SM-S918U (kalama/DM3Q) ARM64 kexec module, ported from
 * Raibatsu/steamos-quest2-kexec. Insertion stages by default; all inputs are
 * regular files directly under /data/local/tmp. No partition/file writes and
 * no sysfs command interface.
 */
#include <linux/cpu.h>
#include <linux/crc32.h>
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/io.h>
#include <linux/kprobes.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mailbox_controller.h>
#include <linux/mailbox_client.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pageblock-flags.h>
#include <linux/pci.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/remoteproc.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <asm/cacheflush.h>
#include <asm/cputype.h>
#include <asm/memory.h>
#include <asm/pgtable.h>
#include <asm/sysreg.h>
#include <asm/unaligned.h>

/* SM-S918U (kalama): main non-reserved high RAM window is
 * 0x8c0000000-0x9d725ffff.  Use the 52 MiB movable-pageblock run at
 * 0x8dc400000-0x8df800000 (validated by validate_ram=1 on the phone).
 * Entry keeps the arm64 Image text_offset=512 KiB.  All bases are 4 MiB
 * aligned (pageblock order is 10 on this kernel).
 */
#define QKX_LO 0x8dc400000ULL
#define QKX_HI 0x8df800000ULL
#define QKX_ENTRY 0x8dc480000ULL
#define QKX_INITRD 0x8df400000ULL
#define QKX_DTB 0x8df600000ULL
#define QKX_BOARD_MODEL "Samsung DM3Q"
/* Includes held allocations that land inside the destination window. */
#define QKX_MAX_PAGES 32768
#define QKX_DESC_COUNT ((PAGE_SIZE - 16) / 16)
#define QKX_MIGRATETYPE_MASK ((1UL << PB_migratetype_bits) - 1)

struct qkx_desc {
	u64 next;
	u64 count;
	struct { u64 source, destination; } entry[QKX_DESC_COUNT];
};

static char *image = "/data/local/tmp/qkx-Image";
static char *initrd = "/data/local/tmp/qkx-initramfs";
static char *dtb = "/data/local/tmp/qkx-boot.dtb";
static bool execute;
static bool validate_ram;
static bool ram_diagnose;
static bool ram_scan;
static unsigned long long ram_base;
static unsigned long long ram_bytes;
static unsigned long long payload_base;
/* Linux RAM = destination + extra movable pageblocks claimed from Horizon. Pages Horizon can
 * migrate/allocate are HLOS-accessible; the rest of RAM may hold hyp/TZ-protected 2 MiB windows
 * that hang a core when Linux touches them after the jump. */
#define QKX_MAX_EXTRA 4000
#define QKX_MEM_MAGIC0 0x51a0c0deU
#define QKX_MEM_MAGIC1 0xc0de0000U
#define QKX_MEM_ENTRIES 4096
static unsigned int claim_mb;
static unsigned int claim_min_mb;	/* 0: all of claim_mb or nothing */
static unsigned int claim_keep_mb = 300;	/* stop when Android has less than this free */
static unsigned int jump_cpu = 1;
static unsigned int claim_step_kb = 4096;
static bool claim_relax;
static bool claim_cma;	/* also CMA blocks: only pages Android itself has free or can move away */
static unsigned int claim_passes = 1;
static unsigned int harvest_min_order = 6;      /* 0 disables; free chunks of 2^order pages and up are taken straight from the buddy allocator */
static unsigned int harvest_keep_mb = 96;      /* never harvest below this much free RAM: the payload staging and descriptors still need ~64 MiB */
#define QKX_MAX_HARVEST 12000
static struct { unsigned long pfn; unsigned int order; } harvested[QKX_MAX_HARVEST];
static unsigned int nr_harvested;
static unsigned int claim_retry_ms = 150;
static unsigned long long claim_lo = 0x80000000ULL, claim_hi = 0x200000000ULL;
static struct { u64 lo, hi; } claimed[QKX_MAX_EXTRA];
static unsigned int nr_claimed;
static void (*release_extra)(unsigned long, unsigned long);
static bool preserve_watchdog;
static bool watchdog_recovery;
static bool watchdog_control;
static bool test_transition;
static bool test_full_copy;
static unsigned int test_cpus;
static unsigned int phase_delay_ms;
static bool post_shutdown_probe;
static unsigned int preflight_only;
static unsigned int core_hang_control;
static unsigned int secure_watchdog_control;
static bool warm_reset_test;
static bool flush_rpmh;
static bool suspend_syncboss;
static bool disconnect_qmp;
static bool stage2_verified;
static bool diag_map;
static unsigned int page_class;
static bool clear_pan;
static bool map_4k;
static bool probe_data;
static bool probe_at;
static bool test_userpgd;
static bool map_module_text;
static bool patch_cpu_ops;
static bool inspect_msm;
static bool skip_msm_shutdown = true;
static bool skip_prepare;
static bool keep_watchdog;
static bool clear_pci_master = true;
static bool shutdown_dsps;
static bool qmp_channels_only = true;
module_param(image, charp, 0);
module_param(initrd, charp, 0);
module_param(dtb, charp, 0);
module_param(execute, bool, 0);
module_param(validate_ram, bool, 0);
MODULE_PARM_DESC(validate_ram, "SM-S918U one-window RAM claim/release test; no payload or shutdown");
module_param(ram_diagnose, bool, 0);
MODULE_PARM_DESC(ram_diagnose, "With validate_ram only: temporarily observe native allocator returns; never bypass refusal");
module_param(ram_scan, bool, 0);
MODULE_PARM_DESC(ram_scan, "Diagnostic: scan claim_lo..claim_hi pageblock migratetypes and log runs (no allocation)");
module_param(ram_base, ullong, 0);
MODULE_PARM_DESC(ram_base, "Diagnostic base with validate_ram only; zero selects the original fixed window; never relocates payloads");
module_param(ram_bytes, ullong, 0);
MODULE_PARM_DESC(ram_bytes, "With validate_ram only: aligned claim length, maximum 64 MiB; zero retains 52 MiB");
module_param(claim_mb, uint, 0);
MODULE_PARM_DESC(claim_mb, "Extra movable RAM (MiB) to claim from Horizon and hand to Linux via the DTB memory node placeholder");
module_param(claim_min_mb, uint, 0);
MODULE_PARM_DESC(claim_min_mb, "Go on with less than claim_mb, down to this much");
module_param(claim_keep_mb, uint, 0);
MODULE_PARM_DESC(claim_keep_mb, "Free RAM (MiB) at which the claim stops");
module_param(jump_cpu, uint, 0);
MODULE_PARM_DESC(jump_cpu, "Core that jumps: 0 or 1. Core 0 cannot be started again later, so only 0 gives Linux every core");
module_param(claim_step_kb, uint, 0);
MODULE_PARM_DESC(claim_step_kb, "Claim granularity in KiB (power of two, 512..4096); smaller recovers free chunks of refused pageblocks");
module_param(harvest_min_order, uint, 0);
MODULE_PARM_DESC(harvest_min_order, "After the pageblock claim, also take free chunks of 2^N pages and larger straight from the buddy allocator (0 = off, default 6 = 256 KiB)");
module_param(harvest_keep_mb, uint, 0);
MODULE_PARM_DESC(harvest_keep_mb, "Free RAM (MiB) left alone by the harvest");
module_param(claim_passes, uint, 0);
MODULE_PARM_DESC(claim_passes, "Retry passes over the whole RAM range (a refusal can be transient); stops early when a pass claims nothing new");
module_param(claim_retry_ms, uint, 0);
MODULE_PARM_DESC(claim_retry_ms, "Sleep between claim passes (ms)");
module_param(claim_relax, bool, 0);
MODULE_PARM_DESC(claim_relax, "Also try UNMOVABLE/RECLAIMABLE pageblocks (never CMA); pinned or in-use pages still make alloc_contig_range refuse");
module_param(claim_cma, bool, 0);
MODULE_PARM_DESC(claim_cma, "Also claim from CMA pageblocks");
module_param(claim_lo, ullong, 0);
module_param(claim_hi, ullong, 0);
module_param(payload_base, ullong, 0);
MODULE_PARM_DESC(payload_base, "Compact staging base; zero retains the fixed 52 MiB SM-S918U layout; does not enable handoff");
module_param(preserve_watchdog, bool, 0);
module_param(watchdog_recovery, bool, 0);
module_param(watchdog_control, bool, 0);
module_param(test_transition, bool, 0);
module_param(test_full_copy, bool, 0);
module_param(test_cpus, uint, 0);
module_param(phase_delay_ms, uint, 0);
module_param(post_shutdown_probe, bool, 0);
MODULE_PARM_DESC(post_shutdown_probe, "Run scratch physical roundtrip after shutdown before real jump");
module_param(preflight_only, uint, 0);
module_param(core_hang_control, uint, 0);
module_param(secure_watchdog_control, uint, 0);
module_param(warm_reset_test, bool, 0);
MODULE_PARM_DESC(warm_reset_test, "Unsupported on SM-S918U (no force_warm_reboot/PON path); rejected");
module_param(flush_rpmh, bool, 0);
MODULE_PARM_DESC(flush_rpmh, "Drain active TCS bits and call rpmh_write_sleep_and_wake() on the apps RSC regulator child before the final jump");
module_param(suspend_syncboss, bool, 0);
MODULE_PARM_DESC(suspend_syncboss, "Unsupported on SM-S918U (Quest syncboss device); rejected");
module_param(disconnect_qmp, bool, 0);
MODULE_PARM_DESC(disconnect_qmp, "Cleanly close Android AOP QMP channels (and optionally publish mcore LINK_DOWN) before kexec");
module_param(stage2_verified, bool, 0);
MODULE_PARM_DESC(stage2_verified, "Explicit SM-S918U full-shutdown/DMA-handoff opt-in (execute=1 only)");
module_param(diag_map, bool, 0);
MODULE_PARM_DESC(diag_map, "Print identity-map/CPU state and return without executing");
module_param(page_class, uint, 0);
MODULE_PARM_DESC(page_class, "0 any, 1 low <4G, 2 high >=32G code page");
module_param(clear_pan, bool, 0);
MODULE_PARM_DESC(clear_pan, "Clear PSTATE.PAN around physical transition tests");
module_param(map_4k, bool, 0);
MODULE_PARM_DESC(map_4k, "Map identity code page with a 4K PTE instead of a 2M block");
module_param(probe_data, bool, 0);
MODULE_PARM_DESC(probe_data, "Only verify identity-map translation with a data load");
module_param(probe_at, bool, 0);
MODULE_PARM_DESC(probe_at, "Only query AT S1E1R and AT S1E1W on the identity mapping");
module_param(test_userpgd, bool, 0);
MODULE_PARM_DESC(test_userpgd, "Test EL1 execution via a temporary PTE in current->mm");
module_param(map_module_text, bool, 0);
MODULE_PARM_DESC(map_module_text, "Identity-map the module text page instead of the scratch page");
module_param(patch_cpu_ops, bool, 0);
MODULE_PARM_DESC(patch_cpu_ops, "Temporarily patch cpu_ops[0] and cpu0 offline flags");
module_param(inspect_msm, bool, 0);
module_param(skip_msm_shutdown, bool, 0);
module_param(keep_watchdog, bool, 0);
MODULE_PARM_DESC(keep_watchdog, "Leave the hypervisor watchdog running; the new kernel must pet it");
module_param(skip_prepare, bool, 0);
MODULE_PARM_DESC(skip_prepare, "Skip reboot notifiers and device_shutdown before the jump");
MODULE_PARM_DESC(skip_msm_shutdown, "Bypass msm_drm platform .shutdown so the panel keeps scanning its buffer");
module_param(clear_pci_master, bool, 0);
MODULE_PARM_DESC(clear_pci_master, "Clear PCI Bus Master on active PCIe endpoints (CNSS WiFi) when CONFIG_KEXEC is unset");
module_param(shutdown_dsps, bool, 0);
MODULE_PARM_DESC(shutdown_dsps, "Shut down SPSS/ADSP/CDSP/MSS via remoteproc/PAS before AOP QMP disconnect");
module_param(qmp_channels_only, bool, 0);
MODULE_PARM_DESC(qmp_channels_only, "Close QMP channels via qmp_shutdown() without publishing unproven LINK_DOWN");
MODULE_PARM_DESC(core_hang_control, "0: untouched; 1: report secure core-hang registers; 2: clear enable bit");
MODULE_PARM_DESC(secure_watchdog_control, "0: untouched; 1: report SCM availability; 2: try supported secure-watchdog disable signatures");
MODULE_PARM_DESC(phase_delay_ms, "Pause at pre-freeze checkpoints, maximum 5000 ms");
MODULE_PARM_DESC(preflight_only, "1: preflight; 2: GPU rehearsal; 3: combined CPU/physical rehearsal");
MODULE_PARM_DESC(preserve_watchdog, "Unsupported on SM-S918U hypervisor virtual watchdog; rejected");
MODULE_PARM_DESC(watchdog_recovery, "Unsupported on SM-S918U; rejected");
MODULE_PARM_DESC(watchdog_control, "Unsupported on SM-S918U; rejected");
MODULE_PARM_DESC(execute, "Experimental irreversible jump after staging (default false)");

extern void qkx_enter(u64 pgd, u64 code, u64 descriptors, u64 entry, u64 fdt) __noreturn;
extern const char qkx_reloc_start[], qkx_reloc_end[];
extern const char qkx_probe_phys_start[], qkx_probe_phys_end[];
extern const char qkx_reloc_return_start[], qkx_reloc_return_end[];
extern unsigned long qkx_roundtrip(u64 pgd, u64 code, u64 descriptors,
				   u64 return_entry, u64 cookie);
extern unsigned long qkx_data_probe(u64 pgd, u64 addr);
extern void qkx_at_probe(u64 pgd, u64 addr, u64 *out);
extern unsigned long qkx_direct_exec(u64 target);
extern long qkx_phys_store(u64 pgd, u64 addr, u64 value);
extern void qkx_enter_probe(u64 pgd, u64 code);
static unsigned long (*lookup)(const char *);
static struct file *(*qkx_filp_open)(const char *, int, umode_t);
static ssize_t (*qkx_kernel_read)(struct file *, void *, size_t, loff_t *);
static struct page **owned;
static unsigned int nr_owned, nr_copies;
static bool destination_owned;
static u64 destination_lo = QKX_LO, destination_hi = QKX_HI;
static u64 payload_entry = QKX_ENTRY, payload_initrd = QKX_INITRD, payload_dtb = QKX_DTB;
static void (*release_destination)(unsigned long, unsigned long);

#define QKX_QMP_LINK_DOWN 0xFFFF0000
#define QKX_QMP_CH_DISCONNECTED 0xFFFF0000
#define QKX_QMP_LINK_CONNECTED 2

/* Private msm_qmp.c layouts from the SM-S918U 5.15.197 build (BTF verified).
 * They are used only to enumerate the live driver's mailboxes; state
 * transitions themselves go through the driver's qmp_shutdown() and
 * send_irq() implementations. send_irq()'s exact prototype names the struct
 * "qmp_device", so keep that tag name for CFI type compatibility.
 */
struct qkx_qmp_pkt {
	u32 size;
	void *data;
};

struct qkx_qmp_mbox {
	struct list_head list;
	struct mbox_controller ctrl;
	int priority;
	u32 num_assigned;
	u32 num_shutdown;
	u32 pad_0xa4;
	void __iomem *desc;
	bool rx_disabled;
	bool tx_sent;
	u8 pad_0xb2[2];
	u32 idx_in_flight;
	u32 mcore_mbox_offset;
	u32 mcore_mbox_size;
	u8 pad_0xc0[0x110 - 0xc0];
	int local_state;
};

struct qmp_device {
	struct device *dev;
	const char *name;
	struct list_head mboxes;
	void __iomem *msgram;
	void __iomem *tx_irq_reg;
	void __iomem *rx_reset_reg;
	u32 irq_mask;
	u32 rx_irq_line;
	u32 tx_irq_count;
	u32 rx_irq_count;
	struct mbox_client mbox_client;
	struct mbox_chan *mbox_chan;
	void *qmp;
	void *ilc;
	bool early_boot;
	bool ds_entry;
};

struct dwc3;
struct msm_watchdog_data;

static_assert(offsetof(struct qkx_qmp_mbox, ctrl) == 0x10);
static_assert(offsetof(struct qkx_qmp_mbox, num_assigned) == 0x9c);
static_assert(offsetof(struct qkx_qmp_mbox, desc) == 0xa8);
static_assert(offsetof(struct qkx_qmp_mbox, local_state) == 0x110);
static_assert(offsetof(struct qmp_device, name) == 0x8);
static_assert(offsetof(struct qmp_device, mboxes) == 0x10);
static_assert(offsetof(struct qmp_device, tx_irq_reg) == 0x28);
static_assert(offsetof(struct qmp_device, irq_mask) == 0x38);
static_assert(offsetof(struct qmp_device, tx_irq_count) == 0x40);
static_assert(offsetof(struct qmp_device, mbox_chan) == 0x80);
static_assert(sizeof(struct qmp_device) == 0xa0);

struct qkx_qmp_channel_desc {
	u32 link_state;
	u32 link_state_ack;
	u32 ch_state;
	u32 ch_state_ack;
	u32 mailbox_size;
	u32 mailbox_offset;
};

struct qkx_qmp_desc {
	u32 magic;
	u32 version;
	u32 features;
	struct qkx_qmp_channel_desc ucore;
	struct qkx_qmp_channel_desc mcore;
	u32 reserved;
};

static_assert(offsetof(struct qkx_qmp_desc, ucore) == 0x0c);
static_assert(offsetof(struct qkx_qmp_desc, mcore) == 0x24);
static_assert(offsetof(struct qkx_qmp_desc, reserved) == 0x3c);
static_assert(sizeof(struct qkx_qmp_desc) == 0x40);

static void qkx_copy_fromio32(void *dst, void __iomem *src, size_t len)
{
	u32 *d = dst;

	while (len >= sizeof(*d)) {
		*d++ = ioread32(src);
		src += sizeof(*d);
		len -= sizeof(*d);
	}
}

static void qkx_copy_toio32(void __iomem *dst, const void *src, size_t len)
{
	const u32 *s = src;

	while (len >= sizeof(*s)) {
		iowrite32(*s++, dst);
		dst += sizeof(*s);
		len -= sizeof(*s);
	}
}
static struct qkx_desc *first_desc, *last_desc;
static void *code_page, *pgd_page;
static phys_addr_t code_map_pa;
static bool ram_found;

static int qkx_resolve_probe(struct kretprobe_instance *ri,
			     struct pt_regs *regs)
{
	return 0;
}

static bool any_board;
module_param(any_board, bool, 0);
MODULE_PARM_DESC(any_board, "Go on although the device tree names another model; nothing here was tested there");

static bool qkx_board_match(void)
{
	const char *model;

	if (any_board) {
		pr_warn("quest_kexec: model check skipped\n");
		return true;
	}
	return !of_property_read_string(of_root, "model", &model) &&
	       !strncmp(model, QKX_BOARD_MODEL, sizeof(QKX_BOARD_MODEL) - 1);
}

/* register_kprobe is exported by the kernel but absent from the harvested
 * stock-module CRC list. register_kretprobe is present there, and it fills in
 * kp.addr after resolving kp.symbol_name, so use it to locate
 * kallsyms_lookup_name without importing an unversioned symbol.
 */
static int qkx_resolve(void)
{
	struct kretprobe rp = {
		.kp.symbol_name = "kallsyms_lookup_name",
		.handler = qkx_resolve_probe,
		.maxactive = 1,
	};
	int ret = register_kretprobe(&rp);

	if (ret)
		return ret;
	lookup = (void *)rp.kp.addr;
	unregister_kretprobe(&rp);
	if (!lookup)
		return -ENOENT;
	pr_info("quest_kexec: kallsyms_lookup_name resolved through kretprobe\n");
	return 0;
}

static int qkx_resolve_file_ops(void)
{
	qkx_filp_open = (void *)lookup("filp_open");
	qkx_kernel_read = (void *)lookup("kernel_read");
	pr_info("quest_kexec: filp_open=%s kernel_read=%s\n",
		qkx_filp_open ? "ok" : "missing",
		qkx_kernel_read ? "ok" : "missing");
	return qkx_filp_open && qkx_kernel_read ? 0 : -ENOENT;
}

/* Module functions called through a pointer must use the module's CFI jump
 * table stub, which kallsyms exposes as "<name>.cfi_jt".
 */
static void *qkx_lookup_cfi(const char *modname, const char *name)
{
	char buf[160];

	if (strlen(modname) + 1 + strlen(name) + sizeof(".cfi_jt") > sizeof(buf))
		return NULL;
	snprintf(buf, sizeof(buf), "%s:%s.cfi_jt", modname, name);
	return (void *)lookup(buf);
}

static struct device *qkx_find_dev(struct bus_type *bus, const char *name)
{
	return bus_find_device(bus, NULL, name, device_match_name);
}

static int qkx_select_destination(u64 base, u64 bytes)
{
	u64 alignment = max_t(unsigned long, MAX_ORDER_NR_PAGES,
			      pageblock_nr_pages) * PAGE_SIZE;

	if (!bytes || bytes > 0x4000000ULL || !IS_ALIGNED(base, alignment) ||
	    !IS_ALIGNED(bytes, alignment) || base > ~0ULL - bytes)
		return -EINVAL;
	destination_lo = base;
	destination_hi = base + bytes;
	return 0;
}

static int qkx_payload_layout(const u8 *kh, u64 ksize, u64 rsize, u64 dsize)
{
	u64 memory = get_unaligned_le64(kh + 16);
	u64 offset = get_unaligned_le64(kh + 8);
	u64 flags = get_unaligned_le64(kh + 24);
	u64 rd, dt, bytes;
	int ret;

	if (ksize < 64 || ksize > 0x4000000ULL || !rsize || rsize > 0x4000000ULL ||
	    dsize < 40 || dsize > SZ_2M || memcmp(kh + 56, "ARM\x64", 4) ||
	    memory < ksize || memory > 0x4000000ULL || offset >= SZ_2M ||
	    !IS_ALIGNED(offset, PAGE_SIZE) || (flags & ~0xfULL) ||
	    (flags & 1) || !(flags & 8) || ((flags & 6) != 0 && (flags & 6) != 2))
		return -EINVAL;
	if (!payload_base) {
		if (offset != SZ_512K || memory > QKX_INITRD - QKX_ENTRY || rsize > SZ_2M)
			return -EINVAL;
		ret = qkx_select_destination(QKX_LO, QKX_HI - QKX_LO);
		if (ret)
			return ret;
		payload_entry = QKX_ENTRY;
		payload_initrd = QKX_INITRD;
		payload_dtb = QKX_DTB;
		return 0;
	}
	/* Bounded sizes make these relative additions safe. The envelope includes
	 * page-rounded DTB copies, not just the DTB's exact file length.
	 */
	rd = PAGE_ALIGN(offset + memory);
	dt = PAGE_ALIGN(rd + rsize);
	bytes = ALIGN(dt + dsize, 0x400000ULL);
	ret = qkx_select_destination(payload_base, bytes);
	if (ret)
		return ret;
	payload_entry = payload_base + offset;
	payload_initrd = payload_base + rd;
	payload_dtb = payload_base + dt;
	return 0;
}

/* Bounded, canonical v17 FDT structure check and compact initrd contract.
 * Does not certify board compatibility, reservations or device shutdown.
 */
static int qkx_check_dtb(const u8 *b, u64 size, u64 rsize)
{
	u32 pos, end, strings, slen, reserve, depth = 0, seen = 0;
	bool root = false, chosen = false, chosen_seen = false, terminated = false;
	bool children[64] = { false };

	if (size < 40 || size > SZ_2M || get_unaligned_be32(b) != 0xd00dfeed ||
	    get_unaligned_be32(b + 4) != size || get_unaligned_be32(b + 20) != 17 ||
	    get_unaligned_be32(b + 24) > 17)
		return -EINVAL;
	pos = get_unaligned_be32(b + 8);
	strings = get_unaligned_be32(b + 12);
	reserve = get_unaligned_be32(b + 16);
	slen = get_unaligned_be32(b + 32);
	if (reserve < 40 || !IS_ALIGNED(reserve, 8) || reserve >= pos ||
	    !IS_ALIGNED(pos, 4) || pos > strings || strings > size || slen > size - strings ||
	    get_unaligned_be32(b + 36) > strings - pos)
		return -EINVAL;
	end = pos + get_unaligned_be32(b + 36);
	while (reserve + 16 <= pos) {
		u64 addr = get_unaligned_be64(b + reserve);
		u64 len = get_unaligned_be64(b + reserve + 8);

		reserve += 16;
		if (!addr && !len) { terminated = true; break; }
		if (!len || addr > ~0ULL - len)
			return -EINVAL;
	}
	if (!terminated)
		return -EINVAL;
	while (pos + 4 <= end) {
		u32 token = get_unaligned_be32(b + pos);

		pos += 4;
		if (token == 1) {
			u32 name = pos;

			while (pos < end && b[pos]) pos++;
			if (pos == end || depth >= 64 || (!depth && (root || pos != name)))
				return -EINVAL;
			if (depth) children[depth - 1] = true;
			children[depth] = false;
			if (!depth) root = true;
			if (depth == 1 && ((pos - name == 6 && !memcmp(b + name, "chosen", 6)) ||
			    (pos - name == 8 && !memcmp(b + name, "chosen@0", 8)))) {
				if (chosen_seen) return -EINVAL;
				chosen_seen = chosen = true;
			}
			depth++;
			pos = ALIGN(pos + 1, 4);
		} else if (token == 2) {
			if (!depth) return -EINVAL;
			if (depth == 2) chosen = false;
			depth--;
		} else if (token == 3) {
			u32 len, name, stop, bit = 0;
			u64 value;

			if (!depth || children[depth - 1] || end - pos < 8) return -EINVAL;
			len = get_unaligned_be32(b + pos);
			name = get_unaligned_be32(b + pos + 4);
			pos += 8;
			if (len > end - pos || name >= slen) return -EINVAL;
			stop = name;
			while (stop < slen && b[strings + stop]) stop++;
			if (stop == slen) return -EINVAL;
			if (chosen && depth == 2) {
				if (stop - name == 18 && !memcmp(b + strings + name, "linux,initrd-start", 18)) bit = 1;
				if (stop - name == 16 && !memcmp(b + strings + name, "linux,initrd-end", 16)) bit = 2;
			}
			if (bit) {
				if ((seen & bit) || (len != 4 && len != 8)) return -EINVAL;
				value = len == 8 ? get_unaligned_be64(b + pos) : get_unaligned_be32(b + pos);
				if (value != payload_initrd + (bit == 2 ? rsize : 0)) return -EINVAL;
				seen |= bit;
			}
			pos += ALIGN(len, 4);
		} else if (token == 9) {
			return root && !depth && seen == 3 && pos == end ? 0 : -EINVAL;
		} else if (token != 4) {
			return -EINVAL;
		}
	}
	return -EINVAL;
}

enum qkx_ram_stage {
	QKX_RAM_ISOLATE, QKX_RAM_UNMOVABLE, QKX_RAM_TEST, QKX_RAM_FREE,
	QKX_RAM_STAGES
};

struct qkx_ram_probe {
	struct kretprobe probe;
	unsigned int calls;
	unsigned long result, failed_block;
	bool failed;
};

static struct qkx_ram_probe qkx_ram_probes[] = {
	{ .probe.kp.symbol_name = "start_isolate_page_range" },
	{ .probe.kp.symbol_name = "has_unmovable_pages" },
	{ .probe.kp.symbol_name = "test_pages_isolated" },
	{ .probe.kp.symbol_name = "isolate_freepages_range" },
};
static struct task_struct *ram_diagnostic_task;
static void (*remove_ram_probe)(struct kretprobe *);
static unsigned int nr_ram_probes;

/* Observe only this synchronous caller. Never write the target's registers.
 * Probe allocations/timing can affect the attempt; this is not page ownership
 * attribution for an earlier uninstrumented refusal.
 */
static int qkx_ram_probe_entry(struct kretprobe_instance *instance,
			       struct pt_regs *regs)
{
	unsigned long pfn = 0;

	if (current != READ_ONCE(ram_diagnostic_task))
		return 1;
	if (get_kretprobe(instance) == &qkx_ram_probes[QKX_RAM_UNMOVABLE].probe) {
		pfn = page_to_pfn((struct page *)regs->regs[1]);
		if (pfn < destination_lo >> PAGE_SHIFT ||
		    pfn >= destination_hi >> PAGE_SHIFT)
			return 1;
	} else {
		unsigned long start = regs->regs[0], end = regs->regs[1];

		if (get_kretprobe(instance) == &qkx_ram_probes[QKX_RAM_FREE].probe) {
			start = regs->regs[1];
			end = regs->regs[2];
		}
		if (start != destination_lo >> PAGE_SHIFT ||
		    end != destination_hi >> PAGE_SHIFT)
			return 1;
	}
	*(unsigned long *)instance->data = pfn;
	return 0;
}

static int qkx_ram_probe_return(struct kretprobe_instance *instance,
				struct pt_regs *regs)
{
	struct qkx_ram_probe *state = container_of(get_kretprobe(instance),
						struct qkx_ram_probe, probe);

	state->calls++;
	state->result = regs_return_value(regs);
	if (state == &qkx_ram_probes[QKX_RAM_UNMOVABLE] &&
	    state->result && !state->failed) {
		/* 5.15 has_unmovable_pages() returns the offending page. */
		state->failed_block = page_to_pfn((struct page *)state->result);
		state->failed = true;
	}
	return 0;
}

static void qkx_ram_diag_stop(void)
{
	unsigned int i;

	WRITE_ONCE(ram_diagnostic_task, NULL);
	while (nr_ram_probes)
		remove_ram_probe(&qkx_ram_probes[--nr_ram_probes].probe);
	remove_ram_probe = NULL;
	for (i = 0; i < QKX_RAM_STAGES; i++) {
		struct qkx_ram_probe *state = &qkx_ram_probes[i];

		if (i == QKX_RAM_FREE || i == QKX_RAM_UNMOVABLE)
			pr_info("quest_kexec: RAM diagnostic %s calls=%u result=%lx nmissed=%d kprobe_nmissed=%lu\n",
				state->probe.kp.symbol_name, state->calls,
				state->result, state->probe.nmissed, state->probe.kp.nmissed);
		else
			pr_info("quest_kexec: RAM diagnostic %s calls=%u result=%d nmissed=%d kprobe_nmissed=%lu\n",
				state->probe.kp.symbol_name, state->calls,
				(int)state->result, state->probe.nmissed, state->probe.kp.nmissed);
		if (state->failed)
			pr_info("quest_kexec: RAM diagnostic unmovable block starts at PFN %lx; exact busy page/owner unknown\n",
				state->failed_block);
	}
}

static int qkx_ram_diag_start(void)
{
	int (*add)(struct kretprobe *) = (void *)lookup("register_kretprobe");
	unsigned int i;
	int ret;

	remove_ram_probe = (void *)lookup("unregister_kretprobe");
	if (!add || !remove_ram_probe)
		return -ENOENT;
	for (i = 0; i < QKX_RAM_STAGES; i++) {
		struct kretprobe *probe = &qkx_ram_probes[i].probe;

		probe->handler = qkx_ram_probe_return;
		probe->entry_handler = qkx_ram_probe_entry;
		probe->data_size = sizeof(unsigned long);
		probe->maxactive = 16;
		ret = add(probe);
		if (ret) {
			pr_err("quest_kexec: RAM diagnostic registration failed for %s: %d; no claim\n",
				probe->kp.symbol_name, ret);
			qkx_ram_diag_stop();
			return ret;
		}
		nr_ram_probes++;
	}
	WRITE_ONCE(ram_diagnostic_task, current);
	return 0;
}

static int qkx_claim_destination(void)
{
	int (*claim)(unsigned long, unsigned long, unsigned int, gfp_t) =
		(void *)lookup("alloc_contig_range");
	void (*release)(unsigned long, unsigned long) =
		(void *)lookup("free_contig_range");
	unsigned long (*block_flags)(const struct page *, unsigned long,
				     unsigned long) =
		(void *)lookup("get_pfnblock_flags_mask");
	unsigned long start = destination_lo >> PAGE_SHIFT, end = destination_hi >> PAGE_SHIFT;
	unsigned long alignment = max_t(unsigned long, MAX_ORDER_NR_PAGES,
					pageblock_nr_pages);
	unsigned long pfn;
	struct zone *zone = NULL;
	int ret;

	if (!claim || !release || !block_flags)
		return -ENOENT;
	/* Validate the entire isolation envelope, not just the payload pages.
	 * Reject CMA: claiming that pool also requires ownership of its bitmap.
	 * The native allocator handles allocation/migration races and busy pages;
	 * a System RAM resource or a free-page snapshot is not ownership.
	 */
	if (!IS_ALIGNED(start, alignment) || !IS_ALIGNED(end, alignment))
		return -EINVAL;
	for (pfn = start; pfn < end; pfn++) {
		struct page *page;
		unsigned long type;

		if (!pfn_valid(pfn)) {
			pr_err("quest_kexec: destination PFN %lx is not mapped\n", pfn);
			return -ERANGE;
		}
		page = pfn_to_page(pfn);
		if (PageReserved(page) || (zone && page_zone(page) != zone)) {
			pr_err("quest_kexec: destination PFN %lx is reserved or crosses zones\n", pfn);
			return -EBUSY;
		}
		zone = page_zone(page);
		type = block_flags(page, pfn, QKX_MIGRATETYPE_MASK);
		if (!(pfn & (pageblock_nr_pages - 1)))
			pr_info("quest_kexec: dest pageblock [%llx,%llx) type=%lu\n",
				(u64)pfn << PAGE_SHIFT,
				(u64)(pfn + pageblock_nr_pages) << PAGE_SHIFT, type);
		if (type != MIGRATE_MOVABLE &&
		    !(claim_relax && (type == MIGRATE_UNMOVABLE ||
				      type == MIGRATE_RECLAIMABLE))) {
			pr_err("quest_kexec: destination PFN %lx has unsupported pageblock type %lu\n", pfn, type);
			return -EBUSY;
		}
	}
	ret = claim(start, end, MIGRATE_MOVABLE, GFP_KERNEL);
	if (ret)
		return ret;
	release_destination = release;
	destination_owned = true;
	pr_info("quest_kexec: destination RAM allocated; DMA/secure handoff still unvalidated\n");
	return 0;
}

/* Claim extra RAM from Horizon (migrating Horizon's movable pages away, taking free chunks out of unmovable/reclaimable blocks when claim_relax). A step that holds a
 * pinned/protected page cannot be isolated, so it is skipped and never read. v2 (2026-11-26): steps down to 512 KiB, several retry passes (a refusal can be transient:
 * migration targets, pcp lists), a census of pageblock types and of refusal reasons, and trimming to what the DTB placeholder can describe. */
static int qkx_claim_extra(void)
{
	int (*claim)(unsigned long, unsigned long, unsigned int, gfp_t) =
		(void *)lookup("alloc_contig_range");
	void (*release)(unsigned long, unsigned long) =
		(void *)lookup("free_contig_range");
	unsigned long (*block_flags)(const struct page *, unsigned long,
				     unsigned long) =
		(void *)lookup("get_pfnblock_flags_mask");
	unsigned long step = (unsigned long)claim_step_kb >> (PAGE_SHIFT - 10);
	unsigned long dlo = destination_lo >> PAGE_SHIFT, dhi = destination_hi >> PAGE_SHIFT;
	unsigned long end = claim_hi >> PAGE_SHIFT, base_pfn, pfn, nbits, bit, *bm;
	unsigned long type;
	u64 target = (u64)claim_mb << 20, got = 0;
	unsigned int tried[4] = { 0 }, okc[4] = { 0 }, census[4] = { 0 }, e_busy = 0, e_nomem = 0, e_inval = 0, e_other = 0, skip_res = 0, pass, i;
	unsigned int limit = min_t(unsigned int, QKX_MAX_EXTRA, QKX_MEM_ENTRIES - 2);
	int ret;

	if (!claim || !release || !block_flags)
		return -ENOENT;
	if (claim_step_kb < 512 || claim_step_kb > 4096 || (claim_step_kb & (claim_step_kb - 1)))
		return -EINVAL;
	release_extra = release;
	base_pfn = ALIGN(claim_lo >> PAGE_SHIFT, step);
	nbits = end > base_pfn ? (end - base_pfn) / step + 1 : 1;
	bm = kvcalloc(BITS_TO_LONGS(nbits), sizeof(long), GFP_KERNEL);
	if (!bm)
		return -ENOMEM;

	for (pass = 0; pass < (claim_passes ? claim_passes : 1) && got < target; pass++) {
		u64 got_before = got;

		for (pfn = base_pfn; pfn + step <= end && got < target; pfn += step) {
			struct page *first, *last;

			bit = (pfn - base_pfn) / step;
			if (test_bit(bit, bm))
				continue;
			if (pfn < dhi && pfn + step > dlo)
				continue;
			if (!pfn_valid(pfn) || !pfn_valid(pfn + step - 1))
				continue;
			first = pfn_to_page(pfn);
			last = pfn_to_page(pfn + step - 1);
			if (PageReserved(first) || page_zone(first) != page_zone(last)) {
				if (!pass)
					skip_res++;
				continue;
			}
			type = block_flags(first, pfn, QKX_MIGRATETYPE_MASK);
			i = type == MIGRATE_MOVABLE ? 0 : type == MIGRATE_UNMOVABLE ? 1 : type == MIGRATE_RECLAIMABLE ? 2 : 3;
			if (!pass)
				census[i]++;
			if (type != MIGRATE_MOVABLE &&
			    !(claim_cma && type == MIGRATE_CMA) &&
			    !(claim_relax && (type == MIGRATE_UNMOVABLE || type == MIGRATE_RECLAIMABLE)))
				continue;
			if (!(tried[0] & 15)) {
				struct sysinfo si;

				si_meminfo(&si);
				if (((u64)si.freeram << PAGE_SHIFT) < ((u64)claim_keep_mb << 20)) {
					pr_info("quest_kexec: claim stops, Android has %llu MiB free\n", ((u64)si.freeram << PAGE_SHIFT) >> 20);
					pass = claim_passes;
					break;
				}
				cond_resched();
			}
			tried[i]++;
			ret = claim(pfn, pfn + step, type == MIGRATE_CMA ? MIGRATE_CMA : MIGRATE_MOVABLE, GFP_KERNEL | __GFP_NOWARN);
			if (ret) {
				if (ret == -EBUSY) e_busy++; else if (ret == -ENOMEM) e_nomem++; else if (ret == -EINVAL) e_inval++; else e_other++;
				continue;
			}
			okc[i]++;
			set_bit(bit, bm);
			got += (u64)step << PAGE_SHIFT;
		}
		pr_info("quest_kexec: claim pass %u: %llu MiB so far (+%llu MiB)\n", pass + 1, got >> 20, (got - got_before) >> 20);
		if (got == got_before)
			break;
		if (got < target && pass + 1 < claim_passes)
			msleep(claim_retry_ms);
	}

	/* harvest: free chunks that sit inside pageblocks the claim had to refuse (they hold a pinned page) come straight off the buddy free lists; every such page is
	 * one Horizon itself may hand to userspace, so it is HLOS-accessible. GFP_NOWAIT: no reclaim, no sleeping, only what is free. */
	if (harvest_min_order) {
		void (*split)(struct page *, unsigned int) = (void *)lookup("split_page");
		int o;

		for (o = 10; split && o >= (int)harvest_min_order && got < target; o--) {
			while (got < target && nr_harvested < QKX_MAX_HARVEST) {
				struct sysinfo si;
				struct page *pg;

				si_meminfo(&si);
				if (((u64)si.freeram << PAGE_SHIFT) < ((u64)harvest_keep_mb << 20))
					break;
				pg = alloc_pages(GFP_NOWAIT | __GFP_NOWARN | __GFP_NORETRY, o);
				if (!pg)	/* the movable lists and zone are asked separately */
					pg = alloc_pages((GFP_HIGHUSER_MOVABLE & ~__GFP_RECLAIM) | __GFP_NOWARN | __GFP_NORETRY, o);
				if (!pg)
					break;
				split(pg, o);
				harvested[nr_harvested].pfn = page_to_pfn(pg);
				harvested[nr_harvested].order = o;
				nr_harvested++;
				got += (u64)PAGE_SIZE << o;
			}
		}
		pr_info("quest_kexec: harvest: %u chunk(s), %llu MiB (orders %d..%u)\n", nr_harvested,
			({ u64 t = 0; unsigned int k; for (k = 0; k < nr_harvested; k++) t += (u64)PAGE_SIZE << harvested[k].order; t >> 20; }), 10, harvest_min_order);
	}

	/* union of the claimed steps (bitmap) and the harvested chunks -> sorted, merged range list */
	{
		static struct { u64 lo, hi; } iv[QKX_MAX_EXTRA + QKX_MAX_HARVEST + 8];
		unsigned int n = 0, k;

		for (bit = 0; bit < nbits; bit++) {
			u64 lo, hi;

			if (!test_bit(bit, bm))
				continue;
			lo = (u64)(base_pfn + bit * step) << PAGE_SHIFT;
			hi = lo + ((u64)step << PAGE_SHIFT);
			if (n && iv[n - 1].hi == lo)
				iv[n - 1].hi = hi;
			else if (n < QKX_MAX_EXTRA + QKX_MAX_HARVEST)
				iv[n].lo = lo, iv[n].hi = hi, n++;
		}
		for (k = 0; k < nr_harvested && n < QKX_MAX_EXTRA + QKX_MAX_HARVEST; k++) {
			iv[n].lo = (u64)harvested[k].pfn << PAGE_SHIFT;
			iv[n].hi = iv[n].lo + ((u64)PAGE_SIZE << harvested[k].order);
			n++;
		}
		for (k = 1; k < n; k++) {		/* insertion sort by lo: n is a few hundred */
			u64 lo = iv[k].lo, hi = iv[k].hi;
			int j = k - 1;

			while (j >= 0 && iv[j].lo > lo) { iv[j + 1] = iv[j]; j--; }
			iv[j + 1].lo = lo; iv[j + 1].hi = hi;
		}
		nr_claimed = 0;
		for (k = 0; k < n; k++) {
			if (nr_claimed && claimed[nr_claimed - 1].hi >= iv[k].lo) {
				if (iv[k].hi > claimed[nr_claimed - 1].hi)
					claimed[nr_claimed - 1].hi = iv[k].hi;
			} else if (nr_claimed < QKX_MAX_EXTRA) {
				claimed[nr_claimed].lo = iv[k].lo;
				claimed[nr_claimed].hi = iv[k].hi;
				nr_claimed++;
			} else {
				release(iv[k].lo >> PAGE_SHIFT, (iv[k].hi - iv[k].lo) >> PAGE_SHIFT);
				got -= iv[k].hi - iv[k].lo;
			}
		}
	}
	while (nr_claimed > limit) {
		unsigned int m = 0;

		for (i = 1; i < nr_claimed; i++)
			if (claimed[i].hi - claimed[i].lo < claimed[m].hi - claimed[m].lo)
				m = i;
		release(claimed[m].lo >> PAGE_SHIFT, (claimed[m].hi - claimed[m].lo) >> PAGE_SHIFT);
		got -= claimed[m].hi - claimed[m].lo;
		memmove(&claimed[m], &claimed[m + 1], (nr_claimed - m - 1) * sizeof(claimed[0]));
		nr_claimed--;
	}
	kvfree(bm);
	{
		struct sysinfo si;

		si_meminfo(&si);
		pr_info("quest_kexec: left to Android: %llu MiB free, cma tried/claimed %u/%u\n", ((u64)si.freeram << PAGE_SHIFT) >> 20, tried[3], okc[3]);
	}
	pr_info("quest_kexec: extra claim: %llu MiB in %u range(s) (step %u KiB, %u pass limit)\n", got >> 20, nr_claimed, claim_step_kb, claim_passes);
	pr_info("quest_kexec: census (steps): movable %u unmovable %u reclaimable %u other(cma/...) %u, reserved/zone-edge skipped %u\n", census[0], census[1], census[2], census[3], skip_res);
	pr_info("quest_kexec: tried/claimed: movable %u/%u unmovable %u/%u reclaimable %u/%u; refused: busy(pinned/in-use) %u nomem %u inval %u other %u\n",
		tried[0], okc[0], tried[1], okc[1], tried[2], okc[2], e_busy, e_nomem, e_inval, e_other);
	for (i = 0; i < nr_claimed; i++)
		pr_info("quest_kexec:   extra [%llx,%llx)\n", claimed[i].lo, claimed[i].hi);
	return got >= (claim_min_mb ? min(target, (u64)claim_min_mb << 20) : target) ? 0 : -ENOMEM;
}

/* Rewrite the DTB memory node's placeholder reg (64 x <addr size>, tagged with a magic) to the
 * real Linux RAM: the payload destination plus every claimed range. */
static int qkx_patch_memory(u8 *b, u64 size)
{
	u64 i;
	u8 *p = NULL;
	unsigned int n = 0;

	for (i = 0; i + 16 * QKX_MEM_ENTRIES <= size; i += 4) {
		if (get_unaligned_be32(b + i) == QKX_MEM_MAGIC0 &&
		    get_unaligned_be32(b + i + 4) == QKX_MEM_MAGIC1 &&
		    get_unaligned_be32(b + i + 16 * (QKX_MEM_ENTRIES - 1)) == QKX_MEM_MAGIC0) {
			p = b + i;
			break;
		}
	}
	if (!p)
		return -ENOENT;
	memset(p, 0, 16 * QKX_MEM_ENTRIES);
	put_unaligned_be64(destination_lo, p);
	put_unaligned_be64(destination_hi - destination_lo, p + 8);
	n = 1;
	for (i = 0; i < nr_claimed && n < QKX_MEM_ENTRIES; i++, n++) {
		put_unaligned_be64(claimed[i].lo, p + 16 * n);
		put_unaligned_be64(claimed[i].hi - claimed[i].lo, p + 16 * n + 8);
	}
	pr_info("quest_kexec: DTB memory node patched with %u range(s)\n", n);
	return 0;
}

/* Hold rejected pages until unload: do not allocate/free the same page forever. */
static void *qkx_page(void)
{
	while (nr_owned < QKX_MAX_PAGES) {
		struct page *page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_RETRY_MAYFAIL);
		phys_addr_t pa;
		if (!page)
			return NULL;
		owned[nr_owned++] = page;
		pa = page_to_phys(page);
		if (pa < destination_lo || pa >= destination_hi)
			return page_address(page);
	}
	return NULL;
}

static int qkx_add(void *source, u64 dest)
{
	unsigned int n;
	if (!last_desc || last_desc->count == QKX_DESC_COUNT) {
		struct qkx_desc *d = qkx_page();
		if (!d)
			return -ENOMEM;
		if (last_desc)
			last_desc->next = virt_to_phys(d);
		else
			first_desc = d;
		last_desc = d;
	}
	n = last_desc->count++;
	last_desc->entry[n].source = virt_to_phys(source);
	last_desc->entry[n].destination = dest;
	nr_copies++;
	return 0;
}

static struct file *qkx_open(const char *path)
{
	struct file *f;
	const char *base;
	int ret;
	if (strncmp(path, "/data/local/tmp/", 16))
		return ERR_PTR(-EPERM);
	base = path + 16;
	if (!*base || strchr(base, '/') || !strcmp(base, ".") || !strcmp(base, ".."))
		return ERR_PTR(-EPERM);
	f = qkx_filp_open(path, O_RDONLY | O_NOFOLLOW, 0);
	if (IS_ERR(f))
		return f;
	if (!S_ISREG(file_inode(f)->i_mode)) {
		filp_close(f, NULL);
		return ERR_PTR(-EINVAL);
	}
	/* Keep sizes, headers and staging reads under the same write exclusion. */
	ret = deny_write_access(f);
	if (ret) {
		filp_close(f, NULL);
		return ERR_PTR(ret);
	}
	return f;
}

static int qkx_read(struct file *f, void *buf, size_t size, loff_t *pos)
{
	while (size) {
		ssize_t n = qkx_kernel_read(f, buf, size, pos);
		if (n <= 0)
			return n < 0 ? n : -EIO;
		buf += n;
		size -= n;
	}
	return 0;
}

static int qkx_stage(struct file *f, u64 dest, u64 file_size, u64 mem_size,
		     const void *buffer)
{
	loff_t pos = 0;
	u64 off;
	u32 crc = ~0U;
	for (off = 0; off < mem_size; off += PAGE_SIZE) {
		void *page = qkx_page();
		int ret;
		if (!page)
			return -ENOMEM;
		if (off < file_size) {
			if (buffer) {
				memcpy(page, buffer + off, min_t(u64, PAGE_SIZE, file_size - off));
				ret = 0;
			} else {
				ret = qkx_read(f, page, min_t(u64, PAGE_SIZE, file_size - off), &pos);
			}
			if (ret)
				return ret;
			crc = crc32_le(crc, page, min_t(u64, PAGE_SIZE, file_size - off));
		}
		ret = qkx_add(page, dest + off);
		if (ret)
			return ret;
	}
	pr_info("quest_kexec: segment dest=%llx file=%llu memory=%llu crc32=%08x\n",
		dest, file_size, mem_size, crc ^ ~0U);
	return 0;
}

static int qkx_ram_cb(struct resource *res, void *arg)
{
	/* walk_system_ram_res uses inclusive ends. */
	if (res->start <= destination_lo && res->end >= destination_hi - 1)
		ram_found = true;
	return 0;
}

static void qkx_dcache_clean_poc(void *addr, size_t len)
{
	void (*clean_inval_poc)(unsigned long, unsigned long) =
		(void *)lookup("dcache_clean_inval_poc");

	if (clean_inval_poc)
		clean_inval_poc((unsigned long)addr, (unsigned long)addr + len);
	else
		flush_dcache_page(virt_to_page(addr));
}

static int qkx_write_kernel_word(void *target, u64 value)
{
	phys_addr_t pa;
	u64 *pgd = qkx_page(), *l2 = qkx_page();
	long ret;

	if (!pgd || !l2)
		return -ENOMEM;
	pa = __pa_symbol((unsigned long)target);
	pgd[(pa >> 30) & 511] = virt_to_phys(l2) | PUD_TYPE_TABLE;
	l2[(pa >> 21) & 511] = (pa & PMD_MASK) | PMD_TYPE_SECT |
		PMD_SECT_AF | PMD_SECT_S | PMD_SECT_PXN | PMD_SECT_UXN |
		PMD_ATTRINDX(MT_NORMAL);
	qkx_dcache_clean_poc(pgd, PAGE_SIZE);
	qkx_dcache_clean_poc(l2, PAGE_SIZE);
	preempt_disable();
	ret = qkx_phys_store(virt_to_phys(pgd), (u64)pa, value);
	preempt_enable();
	return ret;
}

static int qkx_patch_cpu_ops(void)
{
	void **cop = (void **)lookup("cpu_ops");
	void *ops = (void *)lookup("cpu_psci_ops");
	struct device *(*getdev)(unsigned int) =
		(void *)lookup("get_cpu_device");
	struct device *dev;
	struct cpu *cpu;
	int ret;

	BUILD_BUG_ON(sizeof(struct device) != 912);
	BUILD_BUG_ON(offsetof(struct device, release) != 0x330);
	BUILD_BUG_ON(sizeof(struct cpu) != 920);
	BUILD_BUG_ON(offsetof(struct cpu, dev) != 8);
	if (!cop || !ops || !getdev)
		return -ENOENT;
	pr_info("quest_kexec: PATCH cpu_ops=%px current0=%px psci_ops=%px\n",
		cop, cop[0], ops);
	if (!cop[0]) {
		ret = qkx_write_kernel_word(cop, (u64)ops);
		pr_info("quest_kexec: PATCH cpu_ops write ret=%d readback=%px\n",
			ret, cop[0]);
		if (ret)
			return ret;
	}
	dev = getdev(0);
	if (dev) {
		cpu = container_of(dev, struct cpu, dev);
		cpu->hotpluggable = 1;
		dev->offline_disabled = false;
		dev->offline = false;
		pr_info("quest_kexec: PATCH cpu0 hotpluggable=%d offline_disabled=%d offline=%d\n",
			cpu->hotpluggable, dev->offline_disabled, dev->offline);
	}
	return 0;
}

static void qkx_flush_icache(void *addr, size_t len)
{
	void (*clean_inval)(unsigned long, unsigned long) =
		(void *)lookup("caches_clean_inval_pou");

	if (clean_inval) {
		clean_inval((unsigned long)addr, (unsigned long)addr + len);
		isb();
	} else {
		asm volatile("dsb ish\n\tic iallu\n\tdsb ish\n\tisb" ::: "memory");
	}
}

static int qkx_identity_map(void)
{
	u64 *pgd, *pud;
	phys_addr_t pa;
	size_t len = qkx_reloc_end - qkx_reloc_start;
	BUILD_BUG_ON(PAGE_SIZE != 4096);
	BUILD_BUG_ON(CONFIG_ARM64_VA_BITS != 39);
	if (len > PAGE_SIZE)
		return -E2BIG;
	{
		unsigned int tries;
		for (tries = 0; tries < 16384; tries++) {
			phys_addr_t cpa;
			code_page = qkx_page();
			if (!code_page)
				return -ENOMEM;
			cpa = virt_to_phys(code_page);
			if (!page_class ||
			    (page_class == 1 && cpa < 0x100000000ULL) ||
			    (page_class == 2 && cpa >= 0x800000000ULL))
				break;
			code_page = NULL;
		}
		if (!code_page)
			return -ENOMEM;
	}
	pgd_page = qkx_page();
	pud = qkx_page();
	if (!code_page || !pgd_page || !pud)
		return -ENOMEM;
	pgd = pgd_page;
	pa = virt_to_phys(code_page);
	if (map_module_text) {
		struct page *(*v2p)(const void *) = (void *)lookup("vmalloc_to_page");
		struct page *mp = v2p ? v2p((const void *)qkx_probe_phys_start) : NULL;
		if (!mp)
			return -ENOENT;
		pa = page_to_phys(mp) + ((u64)qkx_probe_phys_start & ~PAGE_MASK);
	}
	code_map_pa = pa;
	/* 39-bit/4K: L1 table points to L2 table, which maps one 2M block. */
	pgd[(pa >> 30) & 511] = virt_to_phys(pud) | PUD_TYPE_TABLE;
	/* Match PROT_SECT_NORMAL_EXEC: kernel-executable mappings keep UXN
	 * set. With FEAT_EPAN, PAN=1 denies EL1 instruction fetch from any
	 * UXN=0 mapping, including this TTBR0 identity map.
	 */
	if (map_4k) {
		u64 *l3 = qkx_page();
		if (!l3)
			return -ENOMEM;
		pud[(pa >> 21) & 511] = virt_to_phys(l3) | PMD_TYPE_TABLE;
		l3[(pa >> 12) & 511] = (pa & PAGE_MASK) | PTE_TYPE_PAGE |
			PTE_AF | PTE_SHARED | PTE_UXN | PTE_RDONLY | PTE_NG;
	} else {
		pud[(pa >> 21) & 511] = (pa & PMD_MASK) | PMD_TYPE_SECT |
			PMD_SECT_AF | PMD_SECT_S | PMD_SECT_UXN |
			PMD_SECT_RDONLY | PMD_SECT_NG | PMD_ATTRINDX(MT_NORMAL);
	}
	memcpy(code_page, qkx_reloc_start, len);
	return 0;
}

static void qkx_release(void)
{
	while (nr_owned)
		__free_page(owned[--nr_owned]);
	vfree(owned);
	owned = NULL;
	first_desc = last_desc = NULL;
	while (nr_claimed) {
		nr_claimed--;
		if (release_extra)
			release_extra(claimed[nr_claimed].lo >> PAGE_SHIFT,
				      (claimed[nr_claimed].hi - claimed[nr_claimed].lo) >> PAGE_SHIFT);
	}
	if (destination_owned) {
		release_destination(destination_lo >> PAGE_SHIFT,
			(destination_hi - destination_lo) >> PAGE_SHIFT);
		destination_owned = false;
		release_destination = NULL;
	}
}

static int qkx_scan_pageblocks(void)
{
	unsigned long (*block_flags)(const struct page *, unsigned long,
				     unsigned long) =
		(void *)lookup("get_pfnblock_flags_mask");
	unsigned long pfn, end, run_pfn = 0, run_type = ~0UL;
	unsigned int run_len = 0, total[8] = {0}, max_run[8] = {0};
	unsigned int len;

	if (!block_flags)
		return -ENOENT;
	run_pfn = ALIGN_DOWN((unsigned long)(claim_lo >> PAGE_SHIFT),
			     pageblock_nr_pages);
	end = ALIGN((unsigned long)(claim_hi >> PAGE_SHIFT), pageblock_nr_pages);
	for (pfn = run_pfn; pfn < end; pfn += pageblock_nr_pages) {
		unsigned long type = 7;

		if (pfn_valid(pfn))
			type = block_flags(pfn_to_page(pfn), pfn,
					   QKX_MIGRATETYPE_MASK);
		if (type >= ARRAY_SIZE(total))
			type = 7;
		total[type]++;
		if (run_len && type == run_type) {
			run_len++;
			continue;
		}
		if (run_len) {
			if (run_len * (pageblock_nr_pages << PAGE_SHIFT) >= 32UL << 20)
				pr_info("quest_kexec: scan run [%llx,%llx) blocks=%u type=%lu\n",
					(u64)run_pfn << PAGE_SHIFT,
					(u64)(run_pfn + (u64)run_len * pageblock_nr_pages) << PAGE_SHIFT,
					run_len, run_type);
			if (run_len > max_run[run_type])
				max_run[run_type] = run_len;
		}
		run_pfn = pfn;
		run_type = type;
		run_len = 1;
	}
	if (run_len) {
		if (run_len * (pageblock_nr_pages << PAGE_SHIFT) >= 32UL << 20)
			pr_info("quest_kexec: scan run [%llx,%llx) blocks=%u type=%lu\n",
				(u64)run_pfn << PAGE_SHIFT,
				(u64)(run_pfn + (u64)run_len * pageblock_nr_pages) << PAGE_SHIFT,
				run_len, run_type);
		if (run_len > max_run[run_type])
			max_run[run_type] = run_len;
	}
	for (len = 0; len < ARRAY_SIZE(total); len++)
		if (total[len])
			pr_info("quest_kexec: scan type %u: blocks=%u max_run_blocks=%u (max run %u MiB)\n",
				len, total[len], max_run[len],
				max_run[len] * (pageblock_nr_pages << PAGE_SHIFT) >> 20);
	pr_info("quest_kexec: scan done range=[%llx,%llx) block=%lu KiB\n",
		claim_lo, claim_hi, (pageblock_nr_pages << PAGE_SHIFT) >> 10);
	return 0;
}

static int qkx_validate_ram(void)
{
	int (*walk_ram)(u64, u64, void *, int (*)(struct resource *, void *));
	u64 start, elapsed;
	int ret;

	if (!qkx_board_match())
		return -ENODEV;
	ret = qkx_select_destination(ram_base ? ram_base : QKX_LO,
				     ram_bytes ? ram_bytes : QKX_HI - QKX_LO);
	if (ret)
		return ret;
	ret = qkx_resolve();
	if (ret)
		return ret;
	ret = qkx_resolve_file_ops();
	if (ret)
		return ret;
	walk_ram = (void *)lookup("walk_system_ram_res");
	if (!walk_ram)
		return -ENOENT;
	ret = walk_ram(destination_lo, destination_hi - 1, NULL, qkx_ram_cb);
	if (ret || !ram_found)
		return -ERANGE;
	if (ram_diagnose) {
		ret = qkx_ram_diag_start();
		if (ret)
			return ret;
	}
	/* One selected-range allocation attempt. No payload, CPU or PM operations.
	 * The native allocator may migrate/reclaim pages; never bypass refusal.
	 */
	start = ktime_get_ns();
	pr_info("quest_kexec: RAM validation range=[%llx,%llx)\n", destination_lo, destination_hi);
	ret = qkx_claim_destination();
	elapsed = ktime_get_ns() - start;
	pr_info("quest_kexec: RAM validation result=%d elapsed_ns=%llu owned=%u\n",
		ret, elapsed, destination_owned);
	qkx_release();
	if (ram_diagnose)
		qkx_ram_diag_stop();
	if (!ret)
		pr_info("quest_kexec: RAM validation released destination; no payload or shutdown\n");
	return ret;
}

static int qkx_test_transition(void);

static int qkx_test_cpu0_hotplug(void)
{
	int (*down)(unsigned int) = (void *)lookup("remove_cpu");
	int (*up)(unsigned int) = (void *)lookup("add_cpu");
	int (*affinity)(struct task_struct *, const struct cpumask *) =
		(void *)lookup("set_cpus_allowed_ptr");
	cpumask_t saved;
	int ret = 0, up_ret = 0, target = 1;

	if (!down || !up || !affinity)
		return -ENOENT;
	if (!cpu_online(1)) {
		for (target = 1; target < nr_cpu_ids; target++)
			if (cpu_online(target))
				break;
		if (target >= nr_cpu_ids)
			return -ENODEV;
	}
	cpumask_copy(&saved, &current->cpus_mask);
	ret = affinity(current, cpumask_of(target));
	if (ret)
		return ret;
	pr_info("quest_kexec: CPU0 hotplug test begins on cpu%d; online=%u cpu0_online=%d\n",
		raw_smp_processor_id(), num_online_cpus(), cpu_online(0));
	ret = down(0);
	pr_info("quest_kexec: remove_cpu(0)=%d; online=%u cpu0_online=%d\n",
		ret, num_online_cpus(), cpu_online(0));
	if (!ret) {
		up_ret = up(0);
		pr_info("quest_kexec: add_cpu(0)=%d; online=%u cpu0_online=%d\n",
			up_ret, num_online_cpus(), cpu_online(0));
	}
	affinity(current, &saved);
	return ret ? ret : up_ret;
}

static int qkx_test_enter_switch(void)
{
	unsigned long irq_flags;

	memset(code_page, 0, PAGE_SIZE);
	/* br x2 */
	((u32 *)code_page)[0] = 0xd61f0040;
	qkx_dcache_clean_poc(code_page, PAGE_SIZE);
	qkx_flush_icache(code_page, PAGE_SIZE);
	pr_info("quest_kexec: testing exact qkx_enter TTBR0 switch on cpu%d\n",
		raw_smp_processor_id());
	preempt_disable();
	local_irq_save(irq_flags);
	qkx_enter_probe(virt_to_phys(pgd_page), virt_to_phys(code_page));
	local_irq_restore(irq_flags);
	preempt_enable();
	pr_info("quest_kexec: exact qkx_enter TTBR0 switch returned\n");
	return 0;
}

static int qkx_test_cpu1_transition(void)
{
	int (*down)(unsigned int) = (void *)lookup("remove_cpu");
	int (*up)(unsigned int) = (void *)lookup("add_cpu");
	int (*affinity)(struct task_struct *, const struct cpumask *) =
		(void *)lookup("set_cpus_allowed_ptr");
	cpumask_t saved, removed;
	unsigned int cpu;
	int ret, up_ret;

	if (!down || !up || !affinity)
		return -ENOENT;
	if (!cpu_online(1))
		return -ENODEV;
	ret = qkx_patch_cpu_ops();
	if (ret)
		return ret;
	cpumask_copy(&saved, &current->cpus_mask);
	cpumask_clear(&removed);
	ret = affinity(current, cpumask_of(1));
	if (ret)
		return ret;
	pr_info("quest_kexec: CPU1 transition test begins on cpu%d; online=%u\n",
		raw_smp_processor_id(), num_online_cpus());
	for_each_online_cpu(cpu) {
		if (cpu == 1)
			continue;
		ret = down(cpu);
		pr_info("quest_kexec: cpu_down(%u)=%d online=%u\n",
			cpu, ret, num_online_cpus());
		if (ret)
			break;
		cpumask_set_cpu(cpu, &removed);
	}
	if (!ret) {
		if (num_online_cpus() != 1 || raw_smp_processor_id() != 1)
			ret = -EBUSY;
		else {
			ret = qkx_test_transition();
			if (!ret)
				ret = qkx_test_enter_switch();
		}
		pr_info("quest_kexec: CPU1 transition result=%d online=%u\n",
			ret, num_online_cpus());
	}
	for_each_cpu(cpu, &removed) {
		up_ret = up(cpu);
		pr_info("quest_kexec: cpu_up(%u)=%d online=%u\n",
			cpu, up_ret, num_online_cpus());
		if (up_ret && !ret)
			ret = up_ret;
	}
	affinity(current, &saved);
	pr_info("quest_kexec: CPU1 transition test restoration online=%u result=%d\n",
		num_online_cpus(), ret);
	return ret;
}

static int qkx_test_cpus(void)
{
	int (*freeze)(int) = (void *)lookup("freeze_secondary_cpus");
	void (*restore)(void) = (void *)lookup("thaw_secondary_cpus");
	int (*down)(unsigned int) = (void *)lookup("remove_cpu");
	int (*up)(unsigned int) = (void *)lookup("add_cpu");
	int (*affinity)(struct task_struct *, const struct cpumask *) =
		(void *)lookup("set_cpus_allowed_ptr");
	cpumask_t saved, online, removed;
	int ret, affinity_ret, cpu;
	if (!freeze || !restore || !affinity || !down || !up)
		return -ENOENT;
	cpumask_copy(&saved, &current->cpus_mask);
	cpumask_copy(&online, cpu_online_mask);
	cpumask_clear(&removed);
	if (!cpu_online(0))
		return -ENODEV;
	ret = affinity(current, cpumask_of(0));
	if (ret)
		return ret;
	pr_info("quest_kexec: reversible CPU offline test begins; online=%u\n",
		num_online_cpus());
	if (test_cpus == 1) {
		ret = freeze(0);
	} else {
		for_each_cpu(cpu, &online) {
			if (!cpu)
				continue;
			ret = down(cpu);
			pr_info("quest_kexec: cpu_down(%d)=%d\n", cpu, ret);
			if (ret)
				break;
			cpumask_set_cpu(cpu, &removed);
		}
	}
	pr_info("quest_kexec: CPU freeze returned %d; online=%u\n", ret,
		num_online_cpus());
	if (!ret && preflight_only == 3) {
		if (num_online_cpus() != 1)
			ret = -EBUSY;
		else
			ret = qkx_test_transition();
	}
	/* Required even if freeze partially fails: balances hotplug disable. */
	if (test_cpus == 1) {
		restore();
	} else {
		for_each_cpu(cpu, &removed) {
			int up_ret = up(cpu);
			pr_info("quest_kexec: cpu_up(%d)=%d\n", cpu, up_ret);
			if (up_ret && !ret)
				ret = up_ret;
		}
	}
	if (!cpumask_equal(&online, cpu_online_mask) && !ret)
		ret = -EIO;
	affinity_ret = affinity(current, &saved);
	pr_info("quest_kexec: CPU restoration complete; online=%u affinity=%d result=%d\n",
		num_online_cpus(), affinity_ret, ret);
	return ret ? ret : affinity_ret;
}

static int qkx_test_full_copy(void)
{
	struct qkx_desc *src, *head = NULL, *prev = NULL, *d;
	unsigned int i, pages = 0, lists = 0;
	unsigned long flags, result;
	u64 start, elapsed;
	size_t len = qkx_reloc_end - qkx_reloc_start;
	size_t off = ALIGN(len, 16);
	size_t end_len = qkx_reloc_return_end - qkx_reloc_return_start;
	const unsigned long cookie = 0x514b5846554c4cUL;
	if (off + end_len > PAGE_SIZE || read_sysreg(CurrentEL) != 4)
		return -EINVAL;
	/* Clone the production descriptor chain but replace EVERY destination
	 * with a separately owned page. Original source/target descriptors stay
	 * untouched; the real boot destination is never accessed here.
	 */
	for (src = first_desc; src; src = src->next ? phys_to_virt(src->next) : NULL) {
		d = qkx_page();
		if (!d)
			return -ENOMEM;
		if (prev)
			prev->next = virt_to_phys(d);
		else
			head = d;
		prev = d;
		lists++;
		for (i = 0; i < src->count; i++) {
			void *dst = qkx_page();
			const u8 *s = phys_to_virt(src->entry[i].source);
			unsigned int j;
			if (!dst)
				return -ENOMEM;
			/* Every byte initially differs, including zero-filled tails. */
			for (j = 0; j < PAGE_SIZE; j++)
				((u8 *)dst)[j] = s[j] ^ 0xff;
			d->entry[i].source = src->entry[i].source;
			d->entry[i].destination = virt_to_phys(dst);
			d->count++;
			pages++;
		}
	}
	if (pages != nr_copies || !head)
		return -EINVAL;
	memset(code_page, 0, PAGE_SIZE);
	memcpy(code_page, qkx_reloc_start, len);
	memcpy(code_page + off, qkx_reloc_return_start, end_len);
	for (i = 0; i < nr_owned; i++)
		qkx_dcache_clean_poc(page_address(owned[i]), PAGE_SIZE);
	qkx_flush_icache(code_page, PAGE_SIZE);
	pr_emerg("quest_kexec: full scratch relocation starts: %u pages, %u descriptor pages\n",
		pages, lists);
	preempt_disable();
	local_irq_save(flags);
	start = ktime_get_ns();
	result = qkx_roundtrip(virt_to_phys(pgd_page), virt_to_phys(code_page),
		virt_to_phys(head), virt_to_phys(code_page) + off, cookie);
	elapsed = ktime_get_ns() - start;
	local_irq_restore(flags);
	preempt_enable();
	if (result != cookie)
		return -EIO;
	for (d = head; d; d = d->next ? phys_to_virt(d->next) : NULL)
		for (i = 0; i < d->count; i++)
			if (memcmp(phys_to_virt(d->entry[i].source),
				   phys_to_virt(d->entry[i].destination), PAGE_SIZE)) {
				pr_err("quest_kexec: full scratch copy mismatch\n");
				return -EIO;
			}
	pr_emerg("quest_kexec: full scratch relocation VERIFIED: %u pages, %u bytes, %llu us\n",
		pages, pages * (unsigned int)PAGE_SIZE, elapsed / 1000);
	return 0;
}

static int qkx_fb_shutdown_bypass(bool patch)
{
	struct device *dev;
	struct device_driver *drv;
	struct platform_driver *pdrv;

	dev = qkx_find_dev(&platform_bus_type, "ae00000.qcom,mdss_mdp");
	if (!dev) {
		pr_err("quest_kexec: msm_drm platform device not found\n");
		return -ENODEV;
	}
	drv = dev->driver;
	if (!drv) {
		pr_err("quest_kexec: msm_drm device has no driver\n");
		put_device(dev);
		return -ENODEV;
	}
	pdrv = to_platform_driver(drv);
	pr_info("quest_kexec: MSM device=%s driver=%px name=%s shutdown=%px patch=%d\n",
		dev_name(dev), drv, pdrv->driver.name, pdrv->shutdown, patch);
	if (strcmp(pdrv->driver.name, "msm_drm")) {
		pr_err("quest_kexec: unexpected msm driver name\n");
		put_device(dev);
		return -EINVAL;
	}
	if (patch && pdrv->shutdown) {
		WRITE_ONCE(pdrv->shutdown, NULL);
		pr_info("quest_kexec: MSM shutdown pointer cleared, readback=%px\n",
			READ_ONCE(pdrv->shutdown));
	}
	put_device(dev);
	return 0;
}

static void qkx_dump_map(void)
{
	phys_addr_t pa = code_map_pa ? code_map_pa : virt_to_phys(code_page);
	phys_addr_t ppa = virt_to_phys(pgd_page);
	u64 pgde = ((u64 *)pgd_page)[(pa >> 30) & 511];
	u64 *l2 = (pgde & 3) ? __va(pgde & ~0xfffULL) : NULL;
	u64 pmde = l2 ? l2[(pa >> 21) & 511] : 0;

	pr_info("quest_kexec: DIAG cpu=%u midr=%08x code=%llx pgd=%llx pgde=%016llx l2=%llx pmde=%016llx mair=%016llx tcr=%016llx sctlr=%016llx ttbr0=%016llx ttbr1=%016llx mmfr1=%016llx actlr=%016llx ctr=%016llx pfr0=%016llx mmfr0=%016llx mmfr2=%016llx mdscr=%016llx cpacr=%016llx\n",
		raw_smp_processor_id(), (u32)read_cpuid_id(),
		(unsigned long long)pa, (unsigned long long)ppa,
		pgde, (unsigned long long)(l2 ? virt_to_phys(l2) : 0), pmde,
		read_sysreg(mair_el1), read_sysreg(tcr_el1),
		read_sysreg(sctlr_el1), read_sysreg(ttbr0_el1),
		read_sysreg(ttbr1_el1),
		read_sysreg_s(SYS_ID_AA64MMFR1_EL1),
		read_sysreg_s(SYS_ACTLR_EL1),
		read_sysreg_s(SYS_CTR_EL0),
		read_sysreg_s(SYS_ID_AA64PFR0_EL1),
		read_sysreg_s(SYS_ID_AA64MMFR0_EL1),
		read_sysreg_s(SYS_ID_AA64MMFR2_EL1),
		read_sysreg(mdscr_el1), read_sysreg(cpacr_el1));
	{
		u64 *t0sz = (void *)lookup("idmap_t0sz");
		u64 *ptrs = (void *)lookup("idmap_ptrs_per_pgd");
		u64 *pgd = (void *)lookup("idmap_pg_dir");
		u64 *res = (void *)lookup("reserved_pg_dir");
		u64 *swap = (void *)lookup("swapper_pg_dir");
		u8 *ng = (void *)lookup("arm64_use_ng_mappings");
		u64 ids = (u64)lookup("__idmap_text_start");
		u64 ide = (u64)lookup("__idmap_text_end");
		u64 pgde0 = 0, l2e = 0;
		phys_addr_t idpa = (phys_addr_t)__pa_symbol((unsigned long)pgd);
		if (pgd) {
			int idx = (__pa_symbol(ids) >> 30) & 511;
			pgde0 = pgd[idx];
			if (pgde0 & 3) {
				u64 *l2 = __va(pgde0 & ~0xfffULL);
				l2e = l2[(__pa_symbol(ids) >> 21) & 511];
			}
		}
		{
			struct page *(*v2p)(const void *) =
				(void *)lookup("vmalloc_to_page");
			struct page *mp = v2p ? v2p((const void *)qkx_test_transition) : NULL;
			pr_info("quest_kexec: MODPHYS qkx_test_transition=%llx mp=%llx\n",
				(unsigned long long)(u64)qkx_test_transition,
				(unsigned long long)(mp ? page_to_phys(mp) : 0));
		}
		{
			int *rc = (void *)lookup("resident_cpu");
			u32 *bcm = (void *)lookup("__boot_cpu_mode");
			bool (*tos)(int) = (void *)lookup("psci_tos_resident_on");
			pr_info("quest_kexec: RESIDENT resident_cpu=%d mode0=%x mode1=%x tos0=%d tos1=%d tos7=%d\n",
				rc ? *rc : -99, bcm ? bcm[0] : 0, bcm ? bcm[1] : 0,
				tos ? tos(0) : -1, tos ? tos(1) : -1,
				tos ? tos(7) : -1);
		}
		pr_info("quest_kexec: IDMAP t0sz=%llu ptrs=%llu ng=%u pgd=%llx idpa=%llx pgde=%016llx l2e=%016llx ids=%llx(idpa=%llx) ide=%llx(idpa=%llx) res=%llx swap=%llx\n",
			t0sz ? *t0sz : ~0ULL, ptrs ? *ptrs : ~0ULL,
			ng ? (unsigned int)*ng : 9,
			(unsigned long long)(u64)pgd, (unsigned long long)idpa,
			pgde0, l2e, (unsigned long long)ids,
			(unsigned long long)__pa_symbol(ids),
			(unsigned long long)ide,
			(unsigned long long)__pa_symbol(ide),
			(unsigned long long)__pa_symbol((unsigned long)res),
			(unsigned long long)__pa_symbol((unsigned long)swap));
	}
}

static int qkx_test_transition(void)
{
	unsigned long irq_flags, result;
	unsigned int i;
	size_t probe_len = qkx_probe_phys_end - qkx_probe_phys_start;
	size_t reloc_len = qkx_reloc_end - qkx_reloc_start;
	size_t return_len = qkx_reloc_return_end - qkx_reloc_return_start;
	size_t return_off = ALIGN(reloc_len, 16);
	struct qkx_desc *desc;
	void *source, *destination;
	const unsigned long cookie = 0x514b5852454c4f43UL; /* QKXRELOC */
	if (probe_len > PAGE_SIZE || return_off + return_len > PAGE_SIZE ||
	    read_sysreg(CurrentEL) != 4)
		return -EINVAL;
	memset(code_page, 0, PAGE_SIZE);
	memcpy(code_page, qkx_probe_phys_start, probe_len);
	for (i = 0; i < nr_owned; i++)
		qkx_dcache_clean_poc(page_address(owned[i]), PAGE_SIZE);
	qkx_flush_icache(code_page, PAGE_SIZE);
	qkx_dump_map();
	if (probe_data) {
		unsigned long got = qkx_data_probe(virt_to_phys(pgd_page),
						   virt_to_phys(code_page));
		pr_info("quest_kexec: data probe read %016lx expected %016llx\n",
			got, *(u64 *)code_page);
		return 0;
	}
	if (probe_at) {
		u64 par[2] = { 0, 0 };
		qkx_at_probe(virt_to_phys(pgd_page), virt_to_phys(code_page), par);
		pr_info("quest_kexec: AT probe s1e1r=%016llx s1e1w=%016llx\n",
			par[0], par[1]);
		return 0;
	}
	if (test_userpgd) {
		phys_addr_t cpa = virt_to_phys(code_page);
		unsigned int idx1 = (cpa >> 30) & 511;
		unsigned int idx2 = (cpa >> 21) & 511;
		unsigned int idx3 = (cpa >> 12) & 511;
		u64 *l2 = qkx_page(), *l3 = qkx_page();
		u64 *mmg = (u64 *)current->mm->pgd;
		u64 old = mmg[idx1];
		u64 vaop = cpa >> 12;
		unsigned long result;
		if (!l2 || !l3)
			return -ENOMEM;
		l2[idx2] = virt_to_phys(l3) | PMD_TYPE_TABLE;
		l3[idx3] = (cpa & PAGE_MASK) | PTE_TYPE_PAGE | PTE_AF |
			PTE_SHARED | PTE_UXN | PTE_RDONLY | PTE_NG;
		qkx_dcache_clean_poc(l2, PAGE_SIZE);
		qkx_dcache_clean_poc(l3, PAGE_SIZE);
		WRITE_ONCE(mmg[idx1], virt_to_phys(l2) | PUD_TYPE_TABLE);
		asm volatile("dsb ishst\n\ttlbi vaae1is, %0\n\tdsb ish\n\tisb"
			     :: "r"(vaop) : "memory");
		asm volatile("ic iallu\n\tdsb ish\n\tisb" ::: "memory");
		pr_info("quest_kexec: USERPGD map va=%llx oldpgde=%016llx l2=%llx l3=%llx l3e=%016llx\n",
			(unsigned long long)cpa, old,
			(unsigned long long)virt_to_phys(l2),
			(unsigned long long)virt_to_phys(l3),
			l3[idx3]);
		if (clear_pan)
			set_pstate_pan(0);
		result = qkx_direct_exec(cpa);
		if (clear_pan)
			set_pstate_pan(1);
		WRITE_ONCE(mmg[idx1], old);
		asm volatile("dsb ishst\n\ttlbi vaae1is, %0\n\tdsb ish\n\tisb"
			     :: "r"(vaop) : "memory");
		asm volatile("ic iallu\n\tdsb ish\n\tisb" ::: "memory");
		pr_info("quest_kexec: USERPGD direct exec returned %lu\n", result);
		return result ? -EIO : 0;
	}
	{
		u64 exec_pa = virt_to_phys(code_page);
		if (map_module_text) {
			struct page *(*v2p)(const void *) = (void *)lookup("vmalloc_to_page");
			struct page *mp = v2p ? v2p((const void *)qkx_probe_phys_start) : NULL;
			if (!mp)
				return -ENOENT;
			exec_pa = page_to_phys(mp) + ((u64)qkx_probe_phys_start & ~PAGE_MASK);
		}
		pr_info("quest_kexec: testing reversible MMU-off roundtrip exec_pa=%llx\n",
			(unsigned long long)exec_pa);
		preempt_disable();
		local_irq_save(irq_flags);
		if (clear_pan)
			set_pstate_pan(0);
		result = qkx_roundtrip(virt_to_phys(pgd_page), exec_pa, 0, 0, 0);
		if (clear_pan)
			set_pstate_pan(1);
		local_irq_restore(irq_flags);
		preempt_enable();
	}
	pr_info("quest_kexec: physical roundtrip returned; disabled SCTLR flags=%lx\n", result);
	if (result)
		return -EIO;
	if (map_module_text)
		return 0;

	source = qkx_page();
	destination = qkx_page();
	desc = qkx_page();
	if (!source || !destination || !desc)
		return -ENOMEM;
	for (i = 0; i < PAGE_SIZE; i++)
		((u8 *)source)[i] = (u8)(i * 131 + 17);
	memset(destination, 0xa5, PAGE_SIZE);
	desc->count = 1;
	desc->entry[0].source = virt_to_phys(source);
	desc->entry[0].destination = virt_to_phys(destination);

	memset(code_page, 0, PAGE_SIZE);
	memcpy(code_page, qkx_reloc_start, reloc_len);
	memcpy(code_page + return_off, qkx_reloc_return_start, return_len);
	for (i = 0; i < nr_owned; i++)
		qkx_dcache_clean_poc(page_address(owned[i]), PAGE_SIZE);
	qkx_flush_icache(code_page, PAGE_SIZE);
	pr_info("quest_kexec: testing physical relocation loop on one scratch page\n");
	preempt_disable();
	local_irq_save(irq_flags);
	if (clear_pan)
		set_pstate_pan(0);
	result = qkx_roundtrip(virt_to_phys(pgd_page), virt_to_phys(code_page),
		virt_to_phys(desc), virt_to_phys(code_page) + return_off, cookie);
	if (clear_pan)
		set_pstate_pan(1);
	local_irq_restore(irq_flags);
	preempt_enable();
	if (result != cookie) {
		pr_err("quest_kexec: relocation returned wrong cookie: %lx\n", result);
		return -EIO;
	}
	if (memcmp(source, destination, PAGE_SIZE)) {
		pr_err("quest_kexec: scratch relocation data mismatch\n");
		return -EIO;
	}
	pr_info("quest_kexec: physical relocation loop returned and copied scratch page correctly\n");
	return 0;
}

/* This path is deliberately separate from staging. It mirrors the SM-S918U
 * vendor shutdown paths reviewed from the 5.15.197 source release; full DMA
 * ownership across the jump still requires stage2_verified=1.
 */
static void qkx_phase(unsigned int phase, const char *message, bool may_pause)
{
	pr_emerg("quest_kexec: PHASE %02u: %s\n", phase, message);
	if (may_pause && phase_delay_ms)
		msleep(phase_delay_ms);
}

/* Local copy of msm_qmp.c's static send_irq(); it has no CFI jump table entry
 * so it cannot be called indirectly from another module.
 */
static void qkx_qmp_send_irq(struct qmp_device *mdev)
{
	wmb();
	if (mdev->mbox_chan) {
		mbox_send_message(mdev->mbox_chan, NULL);
		mbox_client_txdone(mdev->mbox_chan, 0);
	} else {
		writel_relaxed(mdev->irq_mask, mdev->tx_irq_reg);
	}
	mdev->tx_irq_count++;
}

static int qkx_disconnect_aop_qmp(struct device *dev,
		void (*shutdown)(struct mbox_chan *))
{
	struct qmp_device *mdev = dev_get_drvdata(dev);
	struct qkx_qmp_mbox *mbox;
	unsigned int i, wait;

	if (!mdev || !shutdown || !mdev->name)
		return -ENOENT;
	if (list_empty(&mdev->mboxes))
		return -ENODEV;

	list_for_each_entry(mbox, &mdev->mboxes, list) {
		u32 assigned = READ_ONCE(mbox->num_assigned);
		struct qkx_qmp_desc desc;

		/* SM-S918U's soc:qcom,qmp-aop is a qmp-mbox shim over the AOSS
		 * qmp driver (mbox->desc is never mapped). Its shim shutdown op is
		 * a no-op and local_state is not used, so running the legacy
		 * shared-memory state machine here would only time out.
		 */
		if (!mbox->desc) {
			pr_emerg("quest_kexec: QMP %s shim mode (%u channels assigned); skipping legacy link close\n",
				 mdev->name, assigned);
			continue;
		}
		if (assigned > mbox->ctrl.num_chans)
			return -EINVAL;
		pr_emerg("quest_kexec: QMP %s closing %u assigned channels state=%d\n",
			 mdev->name, assigned, READ_ONCE(mbox->local_state));
		for (i = 0; i < assigned; i++)
			shutdown(&mbox->ctrl.chans[i]);

		/* qmp_shutdown() completes asynchronously in the driver's RX worker. */
		for (wait = 0; wait < 100; wait++) {
			if (READ_ONCE(mbox->local_state) == QKX_QMP_LINK_CONNECTED)
				break;
			msleep(10);
		}
		if (READ_ONCE(mbox->local_state) != QKX_QMP_LINK_CONNECTED)
			return -ETIMEDOUT;

		if (qmp_channels_only) {
			pr_emerg("quest_kexec: QMP %s channels cleanly disconnected (LINK_CONNECTED)\n",
				 mdev->name);
			continue;
		}

		qkx_copy_fromio32(&desc, mbox->desc, sizeof(desc));
		desc.mcore.link_state = QKX_QMP_LINK_DOWN;
		desc.mcore.ch_state = QKX_QMP_CH_DISCONNECTED;
		desc.mcore.ch_state_ack = QKX_QMP_CH_DISCONNECTED;
		qkx_copy_toio32(mbox->desc + offsetof(struct qkx_qmp_desc, mcore),
				&desc.mcore, sizeof(desc.mcore));
		qkx_qmp_send_irq(mdev);

		for (wait = 0; wait < 100; wait++) {
			if (ioread32(mbox->desc +
			    offsetof(struct qkx_qmp_desc, mcore.link_state_ack)) ==
			    QKX_QMP_LINK_DOWN)
				break;
			msleep(10);
		}
		qkx_copy_fromio32(&desc, mbox->desc, sizeof(desc));
		pr_emerg("quest_kexec: QMP %s down result mlink=%08x mack=%08x mch=%08x mcack=%08x\n",
			 mdev->name, desc.mcore.link_state,
			 desc.mcore.link_state_ack, desc.mcore.ch_state,
			 desc.mcore.ch_state_ack);
		if (desc.mcore.link_state_ack != QKX_QMP_LINK_DOWN)
			return -ETIMEDOUT;
	}
	return 0;
}

static int qkx_dma_gate(void)
{
	const char *model;

	if (of_property_read_string(of_root, "model", &model))
		return -ENODEV;
	if (!any_board && strncmp(model, QKX_BOARD_MODEL, sizeof(QKX_BOARD_MODEL) - 1)) {
		pr_err("quest_kexec: unsupported board model %s\n", model);
		return -ENODEV;
	}
	/* SM-S918U: GPU/USB/watchdog/RPMh/AOP actions are adapted, but the rest
	 * of the DMA masters (display, camera, Wi-Fi, UFS, ...) have not been
	 * audited for a kexec handoff yet. No experimental path bypasses this.
	 */
	if (!stage2_verified) {
		pr_err("quest_kexec: SM-S918U full shutdown/DMA handoff requires stage2_verified=1; refusing\n");
		return -EOPNOTSUPP;
	}
	pr_emerg("quest_kexec: SM-S918U stage2_verified=1 opt-in active\n");
	return 0;
}

static int qkx_shutdown_one_rproc(struct bus_type *platform_bus, const char *name)
{
	struct device *dev = qkx_find_dev(platform_bus, name);
	struct device_node *np;
	const void *prop;
	int len = 0, after;
	u32 phandle = 0;
	struct rproc *rproc;

	if (!dev) {
		pr_emerg("quest_kexec: remoteproc device %s not found; skipping\n", name);
		return 0;
	}
	np = dev->of_node;
	if (np) {
		prop = of_get_property(np, "phandle", &len);
		if (!prop || len != sizeof(u32))
			prop = of_get_property(np, "linux,phandle", &len);
		if (prop && len == sizeof(u32))
			phandle = get_unaligned_be32(prop);
	}
	put_device(dev);
	if (!phandle) {
		pr_emerg("quest_kexec: %s has no DT phandle; cannot find rproc\n", name);
		return -ENOENT;
	}
	rproc = rproc_get_by_phandle(phandle);
	if (!rproc) {
		pr_emerg("quest_kexec: no rproc for %s phandle %u\n", name, phandle);
		return -ENODEV;
	}
	pr_emerg("quest_kexec: remoteproc %s (%s) state=%u power=%d\n",
		 rproc->name, name, rproc->state, atomic_read(&rproc->power));
	if (rproc->state == RPROC_RUNNING) {
		int n = atomic_read(&rproc->power);

		if (n < 1)
			n = 1;
		while (n-- > 0 && rproc->state == RPROC_RUNNING)
			rproc_shutdown(rproc);
	}
	after = rproc->state;
	pr_emerg("quest_kexec: remoteproc %s after shutdown state=%d power=%d\n",
		 rproc->name, after, atomic_read(&rproc->power));
	rproc_put(rproc);
	return after == RPROC_RUNNING ? -EBUSY : 0;
}

static int qkx_shutdown_remoteprocs(struct bus_type *platform_bus)
{
	static const char * const rproc_devs[] = {
		"188101c.remoteproc-spss",
		"3000000.remoteproc-adsp",
		"32300000.remoteproc-cdsp",
		"4080000.remoteproc-mss",
	};
	unsigned int i;
	int ret, first = 0;

	for (i = 0; i < ARRAY_SIZE(rproc_devs); i++) {
		ret = qkx_shutdown_one_rproc(platform_bus, rproc_devs[i]);
		pr_emerg("quest_kexec: %s shutdown result=%d\n", rproc_devs[i], ret);
		if (ret && !first)
			first = ret;
	}
	return first;
}

static int __maybe_unused qkx_execute(void)
{
	void (*prepare)(char *) = (void *)lookup("kernel_restart_prepare");
	void (*migrate)(void) = (void *)lookup("migrate_to_reboot_cpu");
	void (*hotplug_enable)(void) = (void *)lookup("cpu_hotplug_enable");
	void (*shutdown_cpus)(void) = (void *)lookup("machine_shutdown");
	bool *kexec_progress = (void *)lookup("kexec_in_progress");
	bool (*stuck)(void) = (void *)lookup("cpus_are_stuck_in_kernel");
	const u32 *mode = (void *)lookup("__boot_cpu_mode");
	int (*freeze_users)(void) = (void *)lookup("freeze_processes");
	void (*thaw_users)(void) = (void *)lookup("thaw_processes");
	void (*sleep_lock)(void) = (void *)lookup("lock_system_sleep");
	void (*sleep_unlock)(void) = (void *)lookup("unlock_system_sleep");
	int (*gpu_suspend)(struct device *) = qkx_lookup_cfi("msm_kgsl", "adreno_pm_suspend");
	int (*gpu_resume)(struct device *) = qkx_lookup_cfi("msm_kgsl", "adreno_pm_resume");
	ssize_t (*watchdog_disable)(struct device *, struct device_attribute *,
		const char *, size_t) = qkx_lookup_cfi("qcom_wdt_core", "qcom_wdt_disable_set");
	struct bus_type *platform_bus = (void *)lookup("platform_bus_type");
	int (*suspend_dwc3_gadget)(struct dwc3 *) =
		(void *)lookup("dwc3_gadget_suspend");
	void (*sync_irq_fn)(unsigned int) = (void *)lookup("synchronize_irq");
	int (*rpmh_flush_fn)(const struct device *) =
		qkx_lookup_cfi("qcom_rpmh", "rpmh_write_sleep_and_wake");
	void (*qmp_shutdown_fn)(struct mbox_chan *) =
		qkx_lookup_cfi("msm_qmp", "qmp_shutdown");
	struct device *gpu, *watchdog, *usb_core = NULL, *rpmh_dev = NULL;
	struct device *qmp_dev = NULL;
	bool gpu_attempted = false, users_frozen = false;
	bool sleep_locked = false;
	unsigned int i;
	int ret;

	if (!preflight_only && !destination_owned) {
		pr_err("quest_kexec: refusing jump without destination RAM ownership\n");
		return -EPERM;
	}
	if (!preflight_only) {
		ret = qkx_dma_gate();
		if (ret)
			return ret;
	}
	qkx_phase(1, "symbol lookups returned", true);
	if (!prepare || !migrate || !hotplug_enable || !shutdown_cpus ||
	    !stuck || !mode)
		return -ENOENT;
	pr_emerg("quest_kexec: native shutdown symbols ready; kexec_in_progress=%s\n",
		 kexec_progress ? "available" : "compiled out");
	if (!freeze_users || !thaw_users || !sleep_lock || !sleep_unlock ||
	    !gpu_suspend || !gpu_resume ||
	    !watchdog_disable || !platform_bus ||
	    !suspend_dwc3_gadget || !sync_irq_fn)
		return -ENOENT;
	if (disconnect_qmp && !qmp_shutdown_fn) {
		pr_err("quest_kexec: requested AOP qmp_shutdown CFI stub is unavailable\n");
		return -ENOENT;
	}
	if (flush_rpmh && !rpmh_flush_fn) {
		pr_err("quest_kexec: rpmh_write_sleep_and_wake lookup failed\n");
		return -ENOENT;
	}
	/* No EL2 recovery/HVC assumptions: this implementation supports EL1 boot. */
	if (read_sysreg(CurrentEL) != 4 || mode[0] != 0xe11 || mode[1] != 0xe11)
		return -EOPNOTSUPP;
	if (stuck())
		return -EBUSY;
	qkx_phase(2, "EL1 and CPU checks passed; looking up GPU", true);
	gpu = qkx_find_dev(platform_bus, "3d00000.qcom,kgsl-3d0");
	qkx_phase(3, "GPU lookup returned; looking up watchdog", true);
	watchdog = qkx_find_dev(platform_bus, "hypervisor:qcom,gh-watchdog");
	usb_core = qkx_find_dev(platform_bus, "a600000.dwc3");
	if (disconnect_qmp)
		qmp_dev = qkx_find_dev(platform_bus, "soc:qcom,qmp-aop");
	if (flush_rpmh)
		rpmh_dev = qkx_find_dev(platform_bus,
			"17a00000.apps_rsc:drv@2:rpmh-regulator-mmcxlvl");
	if (flush_rpmh && !rpmh_dev) {
		pr_err("quest_kexec: flush_rpmh requested but regulator child not found; refusing\n");
		ret = -ENOENT;
		goto release_devices;
	}
	if (!gpu || !watchdog || !usb_core || !dev_get_drvdata(usb_core) ||
	    !dev_get_drvdata(watchdog) ||
	    (disconnect_qmp && (!qmp_dev || !dev_get_drvdata(qmp_dev))) ||
	    (rpmh_dev && (!rpmh_dev->parent || !dev_get_drvdata(rpmh_dev->parent)))) {
		put_device(gpu);
		put_device(watchdog);
		put_device(usb_core);
		put_device(rpmh_dev);
		put_device(qmp_dev);
		return -ENODEV;
	}
	qkx_phase(4, "devices found; preflight checks", true);
	qkx_phase(6, "preflight complete; next operation freezes userspace", true);
	if (preflight_only == 1) {
		pr_emerg("quest_kexec: preflight-only test complete; returning without shutdown\n");
		ret = 0;
		goto release_devices;
	}
	qkx_phase(7, "acquiring system-sleep lock before freezing userspace", false);
	sleep_lock();
	sleep_locked = true;
	/* A wakeup/freezer failure is a real abort while rollback is possible.
	 * Do not race the freezer by overwriting shared wakeup state.
	 */
	ret = freeze_users();
	pr_emerg("quest_kexec: PHASE 08: freeze_processes returned %d\n", ret);
	/* freeze_processes already thaws everything on failure. */
	if (ret) {
		goto release_devices;
	}
	users_frozen = true;
	qkx_phase(9, "calling GPU suspend", false);
	gpu_attempted = true;
	ret = gpu_suspend(gpu);
	pr_emerg("quest_kexec: PHASE 10: GPU suspend returned %d\n", ret);
	if (ret) {
		goto release_devices;
	}
	if (preflight_only >= 2) {
		if (preflight_only == 3)
			ret = qkx_test_cpus();
		goto release_devices;
	}
	/* Irreversible boundary: no return-to-apps path after PCIe/USB are stopped.
	 * Watchdog and later shutdown operations cannot promise full rollback.
	 */
	if (clear_pci_master) {
		struct pci_dev *pdev = NULL;

		qkx_phase(105, "clearing PCI Bus Master on active endpoints", false);
		for_each_pci_dev(pdev) {
			if (pdev->hdr_type == PCI_HEADER_TYPE_NORMAL &&
			    pdev->current_state <= PCI_D3hot) {
				pr_emerg("quest_kexec: pci_clear_master on %s\n",
					 pci_name(pdev));
				pci_clear_master(pdev);
			}
		}
	}

	/* Stop gadget traffic and controller Run/Stop; dwc3_gadget_suspend()
	 * takes dwc->lock itself, performs soft disconnect and returns the
	 * controller halt status. Then sync the gadget IRQ. */
	qkx_phase(10, "suspending Android DWC3 gadget", false);
	{
		struct dwc3 *dwc = dev_get_drvdata(usb_core);
		u32 dwc_irq = *(u32 *)((char *)dwc + 0x434);

		ret = suspend_dwc3_gadget(dwc);
		if (!ret && dwc_irq)
			sync_irq_fn(dwc_irq);
	}
	pr_emerg("quest_kexec: DWC3 gadget suspend returned %d (irq_gadget offset 0x434)\n", ret);
	if (ret)
		panic("quest_kexec: DWC3 gadget suspend failed (%d)", ret);
	put_device(usb_core);
	usb_core = NULL;

	/* Shut down ADSP/CDSP/SPSS/MSS via remoteproc/PAS before AOP QMP
	 * disconnect, because pil_shutdown() notifies AOP ("off").
	 */
	if (shutdown_dsps) {
		qkx_phase(108, "shutting down remoteprocs via PAS", false);
		ret = qkx_shutdown_remoteprocs(platform_bus);
		pr_emerg("quest_kexec: remoteproc shutdown returned %d\n", ret);
		if (ret)
			panic("quest_kexec: remoteproc shutdown failed (%d)", ret);
	}

	/* Invoke the driver's complete operation: secure SCM call, disable mutex,
	 * application watchdog, IRQ and timer teardown. No sysfs write is used.
	 */
	if (keep_watchdog) {
		pr_emerg("quest_kexec: hypervisor watchdog left running\n");
		ret = 1;
	} else {
		pr_emerg("quest_kexec: disabling secure and hypervisor watchdogs\n");
		ret = watchdog_disable(watchdog, NULL, "1", 1);
	}
	if (ret != 1)
		panic("quest_kexec: watchdog disable failed after USB shutdown (%d)", ret);
	if (disconnect_qmp) {
		qkx_phase(109, "cleanly disconnecting Android AOP QMP", false);
		ret = qkx_disconnect_aop_qmp(qmp_dev, qmp_shutdown_fn);
		pr_emerg("quest_kexec: AOP QMP disconnect returned %d\n", ret);
		if (ret)
			panic("quest_kexec: AOP QMP disconnect failed (%d)", ret);
	}
	put_device(qmp_dev);
	qmp_dev = NULL;
	put_device(gpu);
	put_device(watchdog);
	/* Match kernel_kexec(): advertise kexec before device shutdown so PCI
	 * and any other kexec-aware shutdown callbacks choose the right path. */
	if (kexec_progress)
		WRITE_ONCE(*kexec_progress, true);
	if (skip_prepare) {
		int *sysstate = (int *)lookup("system_state");
		if (sysstate)
			WRITE_ONCE(*sysstate, 6); /* SYSTEM_RESTART */
		pr_emerg("quest_kexec: skip_prepare=1: bypassing reboot notifiers and device_shutdown (system_state=%d)\n",
			sysstate ? *sysstate : -1);
	} else {
		if (skip_msm_shutdown) {
			int sret = qkx_fb_shutdown_bypass(true);
			pr_emerg("quest_kexec: msm_drm shutdown bypass result=%d\n", sret);
		}
		qkx_phase(11, "calling kernel_restart_prepare; irreversible shutdown", false);
		prepare(NULL);
	}
	qkx_phase(12, "shutdown preparation skipped/returned; migrating to the jump CPU", false);
	{
		int *reboot_cpu_ptr = (int *)lookup("reboot_cpu");
		if (!reboot_cpu_ptr) {
			pr_err("quest_kexec: reboot_cpu symbol missing; refusing CPU0 transition\n");
			panic("quest_kexec: reboot_cpu missing");
		}
		WRITE_ONCE(*reboot_cpu_ptr, jump_cpu);
		pr_emerg("quest_kexec: reboot_cpu set to %d before migrate\n", *reboot_cpu_ptr);
	}
	migrate();
	/* migrate_to_reboot_cpu() disables hotplug; native kernel_kexec()
	 * reenables it immediately before machine_shutdown(). */
	hotplug_enable();
	/* Past the point of no return: Horizon will never resume. A wakeup event
	 * that arrived since the suspend service armed events_check_enabled
	 * (USB/charger/prox noise) makes freeze_secondary_cpus() abort with
	 * "Wakeup pending. Abort CPU freeze" and this module then panics. Clear
	 * the PM wakeup-abort state so the CPU offline cannot be vetoed by it. */
	{
		bool *evchk = (void *)lookup("events_check_enabled");
		atomic_t *pmabort = (void *)lookup("pm_abort_suspend");

		if (evchk)
			WRITE_ONCE(*evchk, false);
		if (pmabort)
			atomic_set(pmabort, 0);
		pr_emerg("quest_kexec: cleared PM wakeup-abort state (events_check_enabled %s, pm_abort_suspend %s)\n",
			 evchk ? "found" : "MISSING", pmabort ? "found" : "MISSING");
	}
	qkx_phase(13, "calling native machine_shutdown", false);
	shutdown_cpus();
	qkx_phase(14, "native machine_shutdown returned", false);
	if (num_online_cpus() != 1 || stuck())
		panic("quest_kexec: native CPU shutdown failed");
	if (rpmh_dev) {
		int rpmh_ret;
		struct device *drv_dev = rpmh_dev->parent;
		void *rsc_drv = dev_get_drvdata(drv_dev);
		spinlock_t *rsc_lock = (spinlock_t *)((char *)rsc_drv + 0x310);
		unsigned long rflags, tcs_bm = ~0UL;
		unsigned int w;

		for (w = 0; w < 500; w++) {
			spin_lock_irqsave(rsc_lock, rflags);
			tcs_bm = *(unsigned long *)((char *)rsc_drv + 0x308);
			spin_unlock_irqrestore(rsc_lock, rflags);
			if (!tcs_bm)
				break;
			udelay(1000);
		}
		pr_emerg("quest_kexec: APPS_RSC active-TCS drain done bm=0x%lx wait_ms=%u\n",
			 tcs_bm, w);

		qkx_phase(140, "flushing RPMh votes to RSC before final jump", false);
		rpmh_ret = rpmh_flush_fn(rpmh_dev);
		pr_emerg("quest_kexec: rpmh flush returned %d\n", rpmh_ret);
		if (rpmh_ret)
			panic("quest_kexec: requested RPMh flush failed (%d)", rpmh_ret);
		qkx_phase(141, "rpmh flush returned", false);
		put_device(rpmh_dev);
		rpmh_dev = NULL;
	}
	if (post_shutdown_probe) {
		qkx_phase(16, "post-shutdown physical scratch probe begins", false);
		msleep(50);
		ret = qkx_test_transition();
		pr_emerg("quest_kexec: PHASE 17: post-shutdown physical scratch result=%d\n", ret);
		msleep(50);
		if (ret)
			panic("quest_kexec: post-shutdown scratch probe failed (%d)", ret);
		/* Probe appended a return stub; restore the production code image. */
		memset(code_page, 0, PAGE_SIZE);
		memcpy(code_page, qkx_reloc_start, qkx_reloc_end - qkx_reloc_start);
	}
	qkx_phase(15, "single CPU; flushing payload and entering physical trampoline", false);
	/* Let the direct USB reader observe CPU7 completion and this checkpoint
	 * before interrupts are masked. This is not an acknowledgment protocol.
	 */
	msleep(50);
	local_irq_disable();
	preempt_disable();
	/* Everything the physical code reads must be clean to PoC. */
	for (i = 0; i < nr_owned; i++)
		qkx_dcache_clean_poc(page_address(owned[i]), PAGE_SIZE);
	qkx_flush_icache(code_page, PAGE_SIZE);
	qkx_enter(virt_to_phys(pgd_page), virt_to_phys(code_page),
		virt_to_phys(first_desc), payload_entry, payload_dtb);
release_devices:
	/* Call PM resume in reverse order before thawing user processes.
	 * Adreno suspend can partially change state on error, so resume attempts.
	 */
	if (gpu_attempted && gpu_resume(gpu))
		panic("quest_kexec: GPU rollback failed; refusing to thaw apps");
	if (users_frozen)
		thaw_users();
	if (sleep_locked)
		sleep_unlock();
	put_device(gpu);
	put_device(watchdog);
	put_device(usb_core);
	put_device(rpmh_dev);
	put_device(qmp_dev);
	return ret;
}

static int qkx_core_hang_configure(void)
{
	/* qcom,chd-percpu-info from /soc/qcom,chd on SM-S918U (DM3Q):
	 * CPU ids 0x17..0x1e with threshold/config pairs.  Only config is
	 * touched; bit 1 is the PMU core-hang enable bit.
	 */
	static const phys_addr_t config[] = {
		0x17800060, 0x17810060, 0x17820060, 0x17830060,
		0x17840060, 0x17850060, 0x17860060, 0x17870060,
	};
	int (*secure_read)(phys_addr_t, unsigned int *) =
		qkx_lookup_cfi("qcom_scm", "qcom_scm_io_readl");
	int (*secure_write)(phys_addr_t, unsigned int) =
		qkx_lookup_cfi("qcom_scm", "qcom_scm_io_writel");
	unsigned int i;

	if (!secure_read || (core_hang_control == 2 && !secure_write))
		return -ENOENT;
	for (i = 0; i < ARRAY_SIZE(config); i++) {
		unsigned int before = 0, after;
		int ret = secure_read(config[i], &before);

		if (ret) {
			pr_emerg("quest_kexec: core-hang cpu%u config=%pa read ret=%d\n",
				 i, &config[i], ret);
			return ret;
		}
		after = before;
		if (core_hang_control == 2 && (before & BIT(1))) {
			ret = secure_write(config[i], before & ~BIT(1));
			if (!ret)
				ret = secure_read(config[i], &after);
			else
				after = before;
		}
		pr_emerg("quest_kexec: core-hang cpu%u config=%pa before=%08x after=%08x write=%d\n",
			i, &config[i], before, after, ret);
		if (ret || (core_hang_control == 2 && (after & BIT(1))))
			return ret ? ret : -EIO;
	}
	return 0;
}

static int qkx_secure_watchdog_configure(void)
{
	bool (*is_available)(void) = qkx_lookup_cfi("qcom_scm", "qcom_scm_is_available");
	bool (*trigger_available)(void) =
		qkx_lookup_cfi("qcom_scm", "qcom_scm_is_secure_wdog_trigger_available");
	int (*deactivate)(void) = qkx_lookup_cfi("qcom_scm", "qcom_scm_sec_wdog_deactivate");
	bool avail;
	int trig = -1, ret;

	if (!is_available || !deactivate)
		return -ENOENT;
	avail = is_available();
	if (trigger_available)
		trig = trigger_available() ? 1 : 0;
	pr_emerg("quest_kexec: qcom_scm available=%d secure-wdog-trigger-call=%d\n",
		 avail ? 1 : 0, trig);
	if (secure_watchdog_control != 2)
		return avail ? 0 : -ENODEV;
	ret = deactivate();
	pr_emerg("quest_kexec: secure-watchdog deactivate ret=%d\n", ret);
	return ret;
}

static int __init qkx_init(void)
{
	struct file *kf = NULL, *rf = NULL, *df = NULL;
	u8 kh[64], dh[40];
	u64 ksize, rsize, dsize, image_size;
	void *dbuf = NULL;
	loff_t pos = 0;
	int ret;
	int (*walk_ram)(u64, u64, void *, int (*)(struct resource *, void *));

	pr_info("quest_kexec: SM-S918U loader init validate_ram=%d execute=%d ram_base=%llx ram_bytes=%llx\n",
		validate_ram, execute, ram_base, ram_bytes);
	if (jump_cpu > 1 || test_cpus > 4 || preflight_only > 3 || core_hang_control > 2 ||
	    secure_watchdog_control > 2 || phase_delay_ms > 5000 ||
	    (preflight_only && !execute) || (post_shutdown_probe && !execute) ||
	    (watchdog_recovery && (!execute || !preserve_watchdog)) ||
	    (watchdog_control && !watchdog_recovery))
		return -EINVAL;
	if ((execute && (test_transition || test_cpus)) || (test_transition && test_cpus))
		return -EINVAL;
	if (test_full_copy && (execute || test_transition || test_cpus))
		return -EINVAL;
	if ((ram_base || ram_bytes || ram_diagnose) && !validate_ram)
		return -EINVAL;
	if (ram_scan && (validate_ram || execute || test_transition ||
	    test_full_copy || test_cpus || preflight_only))
		return -EINVAL;
	if (payload_base && validate_ram)
		return -EINVAL;
	if (claim_mb && (!payload_base || claim_mb > 8192))
		return -EINVAL;
	if (validate_ram && (execute || preserve_watchdog || watchdog_recovery ||
	    watchdog_control || test_transition || test_full_copy || test_cpus ||
	    phase_delay_ms || post_shutdown_probe || preflight_only ||
	    core_hang_control || secure_watchdog_control || warm_reset_test ||
	    flush_rpmh || suspend_syncboss || disconnect_qmp))
		return -EINVAL;
	if (preserve_watchdog || watchdog_recovery || watchdog_control ||
	    warm_reset_test || suspend_syncboss) {
		pr_err("quest_kexec: preserve_watchdog/watchdog_recovery/watchdog_control/warm_reset_test/suspend_syncboss are not supported on SM-S918U\n");
		return -EOPNOTSUPP;
	}
#ifndef QKX_ENABLE_EXPERIMENTAL_JUMP
	if (execute || test_transition || test_full_copy || test_cpus ||
	    warm_reset_test || core_hang_control || secure_watchdog_control ||
	    preserve_watchdog || flush_rpmh || suspend_syncboss || disconnect_qmp) {
		pr_err("quest_kexec: hardware actions disabled in this staging build; board shutdown is unvalidated\n");
		return -EOPNOTSUPP;
	}
#endif
	if (!qkx_board_match())
		return -ENODEV;
	if (ram_scan) {
		ret = qkx_resolve();
		if (ret)
			return ret;
		return qkx_scan_pageblocks();
	}
	if (validate_ram)
		return qkx_validate_ram();
	if (payload_base) {
		if (!qkx_board_match())
			return -ENODEV;
	}
	if (execute && !preflight_only) {
		ret = qkx_dma_gate();
		if (ret)
			return ret;
	}
	ret = qkx_resolve();
	if (ret)
		return ret;
	ret = qkx_resolve_file_ops();
	if (ret)
		return ret;
	if (core_hang_control) {
		ret = qkx_core_hang_configure();
		if (ret)
			return ret;
	}
	if (secure_watchdog_control) {
		ret = qkx_secure_watchdog_configure();
		if (ret)
			return ret;
	}
	walk_ram = (void *)lookup("walk_system_ram_res");
	if (!walk_ram)
		return -ENOENT;
	kf = qkx_open(image);
	if (IS_ERR(kf)) { ret = PTR_ERR(kf); kf = NULL; goto out; }
	rf = qkx_open(initrd);
	if (IS_ERR(rf)) { ret = PTR_ERR(rf); rf = NULL; goto out; }
	df = qkx_open(dtb);
	if (IS_ERR(df)) { ret = PTR_ERR(df); df = NULL; goto out; }
	ksize = i_size_read(file_inode(kf));
	rsize = i_size_read(file_inode(rf));
	dsize = i_size_read(file_inode(df));
	ret = -EINVAL;
	if (ksize < sizeof(kh) || ksize > 0x4000000ULL || !rsize ||
	    rsize > 0x4000000ULL || dsize < sizeof(dh) || dsize > SZ_2M)
		goto out;
	ret = qkx_read(kf, kh, sizeof(kh), &pos);
	if (ret)
		goto out;
	image_size = get_unaligned_le64(kh + 16);
	ret = qkx_payload_layout(kh, ksize, rsize, dsize);
	if (ret)
		goto out;
	ret = walk_ram(destination_lo, destination_hi - 1, NULL, qkx_ram_cb);
	if (ret)
		goto out;
	if (!ram_found) {
		ret = -ERANGE;
		goto out;
	}
	pos = 0;
	ret = qkx_read(df, dh, sizeof(dh), &pos);
	if (ret)
		goto out;
	ret = -EINVAL;
	if (get_unaligned_be32(dh) != 0xd00dfeed || get_unaligned_be32(dh + 4) != dsize)
		goto out;
	/* Claim destination RAM before allocating unmovable vzalloc buffers (owned/dbuf),
	 * otherwise vzalloc() can place unmovable pages inside [destination_lo, destination_hi)
	 * and cause alloc_contig_range() to fail with -EBUSY (-16).
	 */
	if (execute && !preflight_only) {
		ret = qkx_claim_destination();
		if (ret)
			goto out;
	}
	if (claim_mb) {
		ret = qkx_claim_extra();
		pr_info("quest_kexec: DBG claim_extra ret=%d nr_claimed=%u nr_harvested=%u\n",
			ret, nr_claimed, nr_harvested);
		if (ret)
			goto out;
	}
	owned = vzalloc(QKX_MAX_PAGES * sizeof(*owned));
	pr_info("quest_kexec: DBG owned=%px\n", owned);
	if (!owned) {
		ret = -ENOMEM;
		goto out;
	}
	if (payload_base) {
		dbuf = vzalloc(dsize);
		pr_info("quest_kexec: DBG dbuf=%px dsize=%llu\n", dbuf, dsize);
		if (!dbuf) { ret = -ENOMEM; goto out; }
		pos = 0;
		ret = qkx_read(df, dbuf, dsize, &pos);
		pr_info("quest_kexec: DBG read df ret=%d\n", ret);
		if (!ret) ret = qkx_check_dtb(dbuf, dsize, rsize);
		pr_info("quest_kexec: DBG check_dtb ret=%d\n", ret);
		if (!ret && claim_mb) ret = qkx_patch_memory(dbuf, dsize);
		pr_info("quest_kexec: DBG patch_memory ret=%d\n", ret);
		if (ret) goto out;
	}
	ret = qkx_stage(kf, payload_entry, ksize, PAGE_ALIGN(image_size), NULL);
	pr_info("quest_kexec: DBG stage image ret=%d nr_owned=%u\n", ret, nr_owned);
	if (!ret)
		ret = qkx_stage(rf, payload_initrd, rsize, PAGE_ALIGN(rsize), NULL);
	pr_info("quest_kexec: DBG stage initrd ret=%d nr_owned=%u\n", ret, nr_owned);
	if (!ret)
		ret = qkx_stage(df, payload_dtb, dsize, PAGE_ALIGN(dsize), dbuf);
	pr_info("quest_kexec: DBG stage dtb ret=%d nr_owned=%u\n", ret, nr_owned);
	if (!ret)
		ret = qkx_identity_map();
out:
	vfree(dbuf);
	if (kf) {
		allow_write_access(kf);
		filp_close(kf, NULL);
	}
	if (rf) {
		allow_write_access(rf);
		filp_close(rf, NULL);
	}
	if (df) {
		allow_write_access(df);
		filp_close(df, NULL);
	}
	if (!ret) {
		pr_info("quest_kexec: staged %u copy pages, %u allocations; entry=%llx dtb=%llx; execute=%u\n",
			nr_copies, nr_owned, payload_entry, payload_dtb, execute);
		if (patch_cpu_ops || execute) {
			ret = qkx_patch_cpu_ops();
			if (ret)
				goto out;
		}
		if (inspect_msm)
			qkx_fb_shutdown_bypass(true);
		if (diag_map)
			qkx_dump_map();
		if (test_transition && !diag_map)
			ret = qkx_test_transition();
		if (test_full_copy)
			ret = qkx_test_full_copy();
		if (test_cpus == 3)
			ret = qkx_test_cpu0_hotplug();
		else if (test_cpus == 4)
			ret = qkx_test_cpu1_transition();
		else if (test_cpus)
			ret = qkx_test_cpus();
#ifdef QKX_ENABLE_EXPERIMENTAL_JUMP
		if (execute) {
			qkx_phase(0, "entering execute path; resolving shutdown symbols", true);
			ret = qkx_execute();
		}
#endif
	}
	if (diag_map)
		return 0;
	if (ret) {
		pr_err("quest_kexec: staging/validation failed: %d\n", ret);
		qkx_release();
	}
	return ret;
}

static void __exit qkx_exit(void)
{
	qkx_release();
	pr_info("quest_kexec: unloaded; staging memory released\n");
}
module_init(qkx_init);
module_exit(qkx_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental SM-S918U ARM64 kexec staging and EL1 transition");
