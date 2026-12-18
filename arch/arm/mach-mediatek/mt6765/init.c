// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <config.h>
#include <command.h>
#include <env.h>
#include <init.h>
#include <linux/arm-smccc.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <asm/armv8/cpu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>
#include <dm/device.h>

DECLARE_GLOBAL_DATA_PTR;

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

#define TOPRGU_BASE		0x10007000

static int do_socinfo(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	struct arm_smccc_res res;

	printf("EL%d\n", current_el());
	if (current_el() != 3) {
		arm_smccc_smc(0x84000000, 0, 0, 0, 0, 0, 0, 0, &res);
		printf("PSCI version: 0x%lx\n", (unsigned long)res.a0);
	}
	printf("TOPRGU MODE=%08x LEN=%08x SWRST=%08x\n",
	       readl((void *)TOPRGU_BASE), readl((void *)(TOPRGU_BASE + 4)),
	       readl((void *)(TOPRGU_BASE + 0x14)));
	return 0;
}

U_BOOT_CMD(socinfo, 1, 0, do_socinfo, "show exception level and PSCI state", "");

static int do_pscitest(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	struct arm_smccc_res res;

	puts("PSCI_FEATURES(CPU_SUSPEND): ");
	arm_smccc_smc(0x8400000a, 0x84000001, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES(SYSTEM_RESET): ");
	arm_smccc_smc(0x8400000a, 0x84000009, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("MIGRATE_INFO_TYPE: ");
	arm_smccc_smc(0x84000006, 0, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("AFFINITY_INFO(cpu0): ");
	arm_smccc_smc(0x84000004, 0, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	return 0;
}

U_BOOT_CMD(pscitest, 1, 0, do_pscitest, "probe individual PSCI calls", "");

void reset_cpu(void)
{
	u32 mode, r;

	if (current_el() == 3) {
		asm volatile("dsb sy\nisb\nmsr rmr_el3, %0\nisb"
			     : : "r"(3UL) : "memory");
	}

	/*
	 * Stock LK mtk_wdt_reset() sequence for TOPRGU on MT6765:
	 * reload, configure MODE and 0x24, program 0x48 if idle, wait
	 * 100 ms, then write the SWRST key.
	 */
	writel(0x1971, (void *)(TOPRGU_BASE + 0x08));
	writel((1 << 11) | 0x8, (void *)(TOPRGU_BASE + 0x04));
	mode = readl((void *)TOPRGU_BASE);
	mode &= ~0x58;
	mode |= 0x22000000 | 0x4 | 0x1;
	r = readl((void *)(TOPRGU_BASE + 0x24));
	r &= ~0x2000;
	writel(mode, (void *)TOPRGU_BASE);
	writel(r, (void *)(TOPRGU_BASE + 0x24));
	writel(0x1971, (void *)(TOPRGU_BASE + 0x08));
	if (readl((void *)(TOPRGU_BASE + 0x0c)) == 0) {
		r = readl((void *)(TOPRGU_BASE + 0x48));
		r &= ~0x20000;
		r |= 0x95000000;
		writel(r, (void *)(TOPRGU_BASE + 0x48));
	}
	mdelay(100);
	writel(0x1209, (void *)(TOPRGU_BASE + 0x14));
	while (1)
		mdelay(100);
}
