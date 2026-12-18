// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <config.h>
#include <env.h>
#include <init.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <asm/armv8/cpu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>
#include <dm/device.h>

DECLARE_GLOBAL_DATA_PTR;

#define TOPRGU_BASE		0x10007000
#define TOPRGU_WDT_MODE		(TOPRGU_BASE + 0x00)
#define TOPRGU_WDT_LENGTH	(TOPRGU_BASE + 0x04)
#define TOPRGU_WDT_RST		(TOPRGU_BASE + 0x08)
#define TOPRGU_WDT_SWRST	(TOPRGU_BASE + 0x14)
#define TOPRGU_SWRST_KEY	0x1209
#define TOPRGU_WDT_RST_KEY	0x1971
#define TOPRGU_WDT_LENGTH_KEY	0x8
#define TOPRGU_WDT_MODE_KEY	0x22000000
#define WDT_MODE_EN		BIT(0)
#define WDT_MODE_EXRST_EN	BIT(2)
#define WDT_MODE_IRQ_EN		BIT(3)
#define WDT_MODE_DUAL_EN	BIT(6)

/* Framebuffer window reserved by the stock bootloader (LK) */
#define BLOSSOM_FB_BASE		0x7ec50000
#define BLOSSOM_FB_SIZE		0x00fb0000
#define RMX2180_FB_BASE		0x7ba10000
#define RMX2180_FB_SIZE		0x0047e000

void mtk_setup_serialno(void);

int dram_init(void)
{
	gd->ram_base = 0x40000000;
	gd->ram_size = 0x80000000;

	return 0;
}

int dram_init_banksize(void)
{
	phys_addr_t fb_base, fb_size, fb_end;

	if (of_machine_is_compatible("realme,rmx2180")) {
		fb_base = RMX2180_FB_BASE;
		fb_size = RMX2180_FB_SIZE;
	} else {
		fb_base = BLOSSOM_FB_BASE;
		fb_size = BLOSSOM_FB_SIZE;
	}
	fb_end = fb_base + fb_size;

	// bank 0: start of dram up to the framebuffer
	gd->dram[0].start = 0x40000000;
	gd->dram[0].size  = fb_base - 0x40000000;

	// bank 1: from the end of the framebuffer to the end of dram
	gd->dram[1].start = fb_end;
	gd->dram[1].size  = 0xc0000000 - fb_end;

	return 0;
}

int board_init(void)
{
	return 0;
}

int board_late_init(void)
{
	mtk_setup_serialno();

	if (of_machine_is_compatible("xiaomi,blossom"))
		env_set("board", "xiaomi-blossom");

	if (of_machine_is_compatible("realme,rmx2180"))
		env_set("board", "realme-rmx2180");

	return 0;
}

int print_cpuinfo(void)
{
	u32 midr = read_midr();

	printf("CPU:   MediaTek MT6765 / MT6762, 8x Cortex-A53 r%up%u (EL%u)\n",
	       (midr >> 20) & 0xf, midr & 0xf, current_el());

	return 0;
}

void reset_cpu(void)
{
	u32 reg = readl(TOPRGU_WDT_MODE);

	/*
	 * Arm the watchdog for a system reset (as the kernel mtk_wdt driver
	 * does): enable WDT, enable external reset, set a 1 s timeout
	 * (length = (1 << 6) << 5), reload, then trigger SW reset.
	 */
	reg &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	reg |= WDT_MODE_EN | WDT_MODE_EXRST_EN | TOPRGU_WDT_MODE_KEY;
	writel((1 << 11) | TOPRGU_WDT_LENGTH_KEY, TOPRGU_WDT_LENGTH);
	writel(TOPRGU_WDT_RST_KEY, TOPRGU_WDT_RST);
	writel(reg, TOPRGU_WDT_MODE);

	while (1) {
		writel(TOPRGU_SWRST_KEY, TOPRGU_WDT_SWRST);
		mdelay(5);
	}
}
