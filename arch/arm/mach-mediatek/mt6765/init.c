// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <config.h>
#include <init.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <asm/armv8/cpu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>

DECLARE_GLOBAL_DATA_PTR;

/* Preloader boot registers captured in save_boot_params().
 * Must live in .data: crt0 clears .bss after relocation, which would wipe
 * the captured values before any command could read them.
 */
u64 mtk_boot_regs[8] __attribute__((section(".data"))) = { 0 };

int print_cpuinfo(void)
{
	u32 midr = read_midr();

	printf("CPU:   MediaTek MT6765 / MT6762, 8x Cortex-A53 r%up%u (EL%u)\n",
	       (midr >> 20) & 0xf, midr & 0xf, current_el());

	return 0;
}

#define TOPRGU_BASE		0x10007000

static void mtk_wdt_reset(void)
{
	void __iomem *rgu = (void __iomem *)TOPRGU_BASE;
	u32 mode, r;

	if (current_el() == 3) {
		asm volatile("dsb sy\nisb\nmsr rmr_el3, %0\nisb"
			     : : "r"(3UL) : "memory");
	}

	/* Known-working TOPRGU sequence (meant for cp cortex-a53 reset) */
	writel(0x1971, rgu + 0x08);
	writel((1 << 11) | 0x8, rgu + 0x04);
	mode = readl(rgu);
	mode &= ~0x58u;
	mode |= 0x22000000u | 0x4u | 0x1u;
	r = readl(rgu + 0x24);
	r &= ~0x2000u;
	writel(mode, rgu);
	writel(r, rgu + 0x24);
	writel(0x1971, rgu + 0x08);
	if (readl(rgu + 0x0c) == 0) {
		r = readl(rgu + 0x48);
		r &= ~0x20000u;
		r |= 0x95000000u;
		writel(r, rgu + 0x48);
	}
	mdelay(100);
	writel(0x1209, rgu + 0x14);
	while (1)
		mdelay(100);
}

void reset_cpu(void)
{
	mtk_wdt_reset();
}
