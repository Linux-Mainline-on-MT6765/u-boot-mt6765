// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <config.h>
#include <command.h>
#include <env.h>
#include <init.h>
#include <linux/arm-smccc.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <vsprintf.h>
#include <asm/armv8/cpu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <asm/system.h>
#include <dm/device.h>

DECLARE_GLOBAL_DATA_PTR;

/* Preloader boot registers captured in save_boot_params() */
u64 mtk_boot_regs[8] = { 0 };

/* Framebuffer window reserved by the stock bootloader (LK) */
#define BLOSSOM_FB_BASE		0x7ec50000
#define BLOSSOM_FB_SIZE		0x00fb0000
#define RMX2180_FB_BASE		0x7ba10000
#define RMX2180_FB_SIZE		0x0047e000

void mtk_setup_serialno(void);

int dram_init(void)
{
	phys_size_t mt6765_dram_size(void);

	gd->ram_base = 0x40000000;
	gd->ram_size = mt6765_dram_size();

	return 0;
}

int dram_init_banksize(void)
{
	phys_addr_t fb_base, fb_size, fb_end, dram_end;
	phys_size_t mt6765_dram_size(void);

	dram_end = 0x40000000 + mt6765_dram_size();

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
	gd->dram[1].size  = dram_end - fb_end;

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
	int i;

	printf("EL%d\n", current_el());
	if (current_el() != 3) {
		arm_smccc_smc(0x84000000, 0, 0, 0, 0, 0, 0, 0, &res);
		printf("PSCI version: 0x%lx\n", (unsigned long)res.a0);
	}
	printf("TOPRGU MODE=%08x LEN=%08x SWRST=%08x\n",
	       readl((void *)TOPRGU_BASE), readl((void *)(TOPRGU_BASE + 4)),
	       readl((void *)(TOPRGU_BASE + 0x14)));
	for (i = 0; i < 8; i++)
		printf("boot x%d = %016llx\n", i,
		       (unsigned long long)mtk_boot_regs[i]);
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
	puts("MTK_SIP_GET_BL31_REGION: ");
	arm_smccc_smc(0x82000300, 0, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx 0x%lx 0x%lx\n", (unsigned long)res.a0,
	       (unsigned long)res.a1, (unsigned long)res.a2);
	puts("PSCI_FEATURES64(CPU_SUSPEND 0xc4000001): ");
	arm_smccc_smc(0x8400000a, 0xc4000001, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(CPU_ON 0xc4000003): ");
	arm_smccc_smc(0x8400000a, 0xc4000003, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(SYSTEM_RESET2 0xc4000028): ");
	arm_smccc_smc(0x8400000a, 0xc4000028, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(SYSTEM_SUSPEND 0xc400000e): ");
	arm_smccc_smc(0x8400000a, 0xc400000e, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	return 0;
}

U_BOOT_CMD(pscitest, 1, 0, do_pscitest, "probe individual PSCI calls", "");

static int do_rgutest(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	void __iomem *rgu = (void __iomem *)TOPRGU_BASE;
	u32 mode = readl(rgu);
	u32 r24 = readl(rgu + 0x24);
	u32 r48 = readl(rgu + 0x48);
	u32 r0c = readl(rgu + 0x0c);

	printf("RGU before: MODE=%08x LEN=%08x r0c=%08x r24=%08x r48=%08x\n",
	       mode, readl(rgu + 4), r0c, r24, r48);

	/* Test whether non-secure writes to TOPRGU stick */
	writel((mode & ~0x59u) | 0x22000000u | 0x4u, rgu);
	printf("RGU MODE after EXRST_EN: %08x\n", readl(rgu));
	writel((mode & ~0x58u) | 0x22000000u | 0x5u, rgu);
	printf("RGU MODE after EN|EXRST: %08x\n", readl(rgu));
	writel((mode & ~0x59u) | 0x22000000u, rgu);
	printf("RGU MODE after disable:  %08x\n", readl(rgu));

	writel(r24 ^ 0x2000u, rgu + 0x24);
	printf("RGU r24 after toggle:    %08x\n", readl(rgu + 0x24));
	writel(r24, rgu + 0x24);
	printf("RGU r24 restored:        %08x\n", readl(rgu + 0x24));
	return 0;
}

U_BOOT_CMD(rgutest, 1, 0, do_rgutest, "probe TOPRGU register write access", "");

static void mtk_wdt_reset(u32 bit13)
{
	void __iomem *rgu = (void __iomem *)TOPRGU_BASE;
	u32 mode, r;

	if (current_el() == 3) {
		asm volatile("dsb sy\nisb\nmsr rmr_el3, %0\nisb"
			     : : "r"(3UL) : "memory");
	}

	/* Known-working TOPRGU sequence (reset worked in 19:34 build). */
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
	/* All LK reboot callers pass arg 1 (sets 0x10007024 bit13). */
	mtk_wdt_reset(1);
}

static int do_wdttest(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	void __iomem *rgu = (void __iomem *)TOPRGU_BASE;
	u32 len = 0x8000;	/* 32768 ticks ~ 1 s at 32 kHz */
	u32 mode, r;
	int i;

	if (argc > 1)
		len = simple_strtoul(argv[1], NULL, 0);

	printf("wdttest: before MODE=%08x LEN=%08x r24=%08x r0c=%08x r48=%08x\n",
	       readl(rgu), readl(rgu + 4), readl(rgu + 0x24),
	       readl(rgu + 0x0c), readl(rgu + 0x48));
	writel(0x1971, rgu + 0x08);
	writel(len, rgu + 4);
	mode = readl(rgu);
	mode &= ~0x58u;
	mode |= 0x22000000u | 0x4u | 0x1u;	/* KEY | EXRST | EN */
	r = readl(rgu + 0x24) | 0x2000u;
	writel(mode, rgu);
	writel(r, rgu + 0x24);
	printf("wdttest: armed MODE=%08x LEN=%08x (no SWRST)\n",
	       readl(rgu), readl(rgu + 4));
	for (i = 0; i < 100; i++) {
		mdelay(100);
		if ((i % 10) == 9)
			printf("wdttest: alive %d ms MODE=%08x SWRST=%08x\n",
			       (i + 1) * 100, readl(rgu),
			       readl(rgu + 0x14));
	}
	puts("wdttest: WDT did not reset in 10 s, clearing EN\n");
	writel(readl(rgu) & ~1u, rgu);
	return 0;
}

U_BOOT_CMD(wdttest, 2, 0, do_wdttest,
	   "arm TOPRGU watchdog without SWRST",
	   "[len]  raw WDT_LEN value (default 0x8000 = 1 s)");

static int do_wdtreset(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	u32 arg = 1;

	if (argc > 1)
		arg = simple_strtoul(argv[1], NULL, 0);
	printf("wdtreset: arg=%u (r24 bit13 %s)\n", arg,
	       arg ? "set" : "clear");
	mtk_wdt_reset(arg);
	return 0;
}

U_BOOT_CMD(wdtreset, 2, 0, do_wdtreset,
	   "run LK TOPRGU reset sequence with given arg",
	   "[arg]  non-zero sets 0x10007024 bit13 (default 1)");
