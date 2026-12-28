// SPDX-License-Identifier: GPL-2.0+
//
// MT6765 / RMX2180 DRAM description for U-Boot.
// The real RAM layout comes from the preloader boot tags, whose pointer is
// passed in x4 and saved by save_boot_params() into mtk_boot_regs[].  The
// 4 GiB layout is kept as a fallback if the tags are missing or invalid.
#include <linux/sizes.h>
#include <asm/global_data.h>
#include <asm/io.h>

DECLARE_GLOBAL_DATA_PTR;

extern u64 mtk_boot_regs[8];

#define MT6765_DRAM_BASE	0x40000000ULL
#define MT6765_DRAM_SIZE	0x100000000ULL /* 4 GiB fallback */

#define PL_RAM_LO		0x40000000ULL
#define PL_RAM_HI		0x140000000ULL
#define BOOT_ARGUMENT_MAGIC	0x504c504c
#define BOOT_TAG_MEM		0x88610005
#define BOOT_TAG_EMI		0x88610020
#define MEM_ORIG_DRAM_INFO	22592

static bool pl_ram_ptr(u64 addr)
{
	return addr >= PL_RAM_LO && addr < PL_RAM_HI && !(addr & 3);
}

static u64 pl_u64(uintptr_t addr)
{
	return (u64)readl((void *)addr) |
	       ((u64)readl((void *)(addr + 4)) << 32);
}

static u64 pl_find_boottags(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		u64 v = mtk_boot_regs[i];
		u32 w0, tag;

		if (!pl_ram_ptr(v))
			continue;
		w0 = readl((void *)(uintptr_t)v);
		if (w0 == BOOT_ARGUMENT_MAGIC)
			continue;
		if (w0 < 2 || w0 > 0x4000)
			continue;
		tag = readl((void *)(uintptr_t)(v + 4));
		if ((tag & 0xffff0000u) == 0x88610000u)
			return v;
	}

	return 0;
}

static u64 pl_total_from_emi(uintptr_t p)
{
	u32 rk = readl((void *)(p + 8));
	u64 total = 0;
	u32 r;

	if (rk < 1 || rk > 2)
		return 0;
	for (r = 0; r < rk; r++) {
		u64 sz = pl_u64(p + 16 + r * 8);

		if (!sz || (sz & 0xfff))
			return 0;
		total += sz;
	}
	return total;
}

static u64 pl_total_from_orig(uintptr_t p)
{
	u32 rk = readl((void *)(p + MEM_ORIG_DRAM_INFO));
	u64 total = 0;
	u32 r;

	if (rk < 1 || rk > 4)
		return 0;
	for (r = 0; r < rk; r++) {
		u64 start = pl_u64(p + MEM_ORIG_DRAM_INFO + 8 + r * 16);
		u64 size = pl_u64(p + MEM_ORIG_DRAM_INFO + 16 + r * 16);

		if (!size || (start & 0xfff) || (size & 0xfff) ||
		    start < PL_RAM_LO || start + size > PL_RAM_HI)
			return 0;
		total += size;
	}
	return total;
}

static u64 pl_dram_total(void)
{
	u64 tags = pl_find_boottags();
	u64 emi_total = 0;
	u32 off = 0;
	int i;

	if (!tags)
		return 0;

	for (i = 0; i < 64; i++) {
		u32 size = readl((void *)(uintptr_t)(tags + off));
		u32 tag = readl((void *)(uintptr_t)(tags + off + 4));
		uintptr_t p = (uintptr_t)(tags + off + 8);

		if (!size)
			break;
		if (size < 2 || size > 0x4000)
			break;
		if (tag == BOOT_TAG_MEM && size >= 5676) {
			u64 total = pl_total_from_orig(p);

			if (total)
				return total;
		}
		if (tag == BOOT_TAG_EMI && !emi_total)
			emi_total = pl_total_from_emi(p);
		off += size * 4;
	}

	return emi_total;
}

phys_size_t mt6765_dram_size(void)
{
	u64 total = pl_dram_total();

	return total ? total : MT6765_DRAM_SIZE;
}

/* Keep U-Boot relocation/malloc away from all preloader/BL31 reservations.
 * The top of the low 2 GiB is NOT free: tee-secmem 0x7fc00000..0x7fe00000,
 * SSPM 0x7ff00000..0x7ffc0000, log_store 0x7ffc0000..0x80000000 (plus
 * tee-reserved 0x7ca00000..0x7fc00000 and the framebuffer 0x7ba10000..
 * 0x7be8e000).  The top of the free mblock is 0xbff30000 (above it are
 * atf-log 0xbff30000, atf-ramdump 0xbff70000, dramc-rk0 0xbffff000).
 * Relocate in the middle of the free region 0x80000000..0xbff30000 instead.
 */
phys_size_t board_get_usable_ram_top(phys_size_t total_size)
{
	return 0xb0000000ULL;
}
