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

/* Preloader boot registers captured in save_boot_params().
 * Must live in .data: crt0 clears .bss after relocation, which would wipe
 * the captured values before any command could read them.
 */
u64 mtk_boot_regs[8] __attribute__((section(".data"))) = { 0 };

/* Framebuffer window reserved by the stock bootloader (LK) */
#define BLOSSOM_FB_BASE		0x7ec50000
#define BLOSSOM_FB_SIZE		0x00fb0000
#define RMX2180_FB_BASE		0x7ba10000
#define RMX2180_FB_SIZE		0x0047e000

void mtk_setup_serialno(void);
phys_size_t mt6765_dram_size(void);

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
	/* SD card (mmc1): select 26 MHz on MSDC30_1 mux and ungate its clocks */
	writel(0x7 << 16, (void *)(0x10000000 + 0x78)); /* CFG_3_CLR: field=0 (clk26m) */
	writel(0, (void *)(0x10000000 + 0x74));
	writel(BIT(14), (void *)(0x10000000 + 0x04));
	mdelay(1);
	/* MTK set/clr gates: 1 in CLR reg enables the clock, 1 in SET disables */
	writel(BIT(4), (void *)(0x10001000 + 0x8c));           /* IFR3 clr: IFR_MSDC1 */
	writel(BIT(10) | BIT(1), (void *)(0x10001000 + 0xc4)); /* IFR5 clr: MSDC1_SRC/SELF */
	mdelay(1);
	/* SD power LDO enable: stock DTS cd-ldo-gpio = GPIO173, active high */
	clrbits_le32((void *)0x10005450, 0xf << 20); /* mode 0 = GPIO */
	setbits_le32((void *)0x10005150, BIT(13));   /* DO = 1 */
	setbits_le32((void *)0x10005050, BIT(13));   /* output */
	printf("sdclk: cfg3=%08x sta1=%08x sta3=%08x\n",
	       readl((void *)(0x10000000 + 0x70)),
	       readl((void *)(0x10001000 + 0x94)),
	       readl((void *)(0x10001000 + 0xc8)));
	return 0;
}

int board_late_init(void)
{
	mtk_setup_serialno();

	printf("dram: %llu MiB\n",
	       (unsigned long long)(mt6765_dram_size() >> 20));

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

/* Preloader -> LK/U-Boot boot tags (lk platform/mt6765/include/platform/boot_mode.h) */
#define BOOT_ARGUMENT_MAGIC	0x504c504c
#define PL_RAM_LO		0x40000000ULL
#define PL_RAM_HI		0x140000000ULL

static bool pl_ram_ptr(u64 addr)
{
	return addr >= PL_RAM_LO && addr < PL_RAM_HI && !(addr & 3);
}

static void pl_words(uintptr_t addr, u32 n)
{
	u32 i;

	for (i = 0; i < n; i++) {
		if (!(i & 7))
			printf("\n    +%02x:", i * 4);
		printf(" %08x", readl((void *)(addr + i * 4)));
	}
	printf("\n");
}

static u64 pl_u64(uintptr_t a)
{
	return (u64)readl((void *)a) | ((u64)readl((void *)(a + 4)) << 32);
}

static void pl_tags(u64 base)
{
	uintptr_t addr = (uintptr_t)base;
	u32 off = 0;
	int i;

	for (i = 0; i < 64; i++) {
		u32 size = readl((void *)(addr + off));
		u32 tag = readl((void *)(addr + off + 4));
		uintptr_t p = addr + off + 8;

		if (!size) {
			printf("  end at +0x%x\n", off);
			return;
		}
		if (size < 2 || size > 0x4000) {
			printf("  bad size %u at +0x%x\n", size, off);
			return;
		}
		printf("  tag %08x size=%u", tag, size);
		switch (tag) {
		case 0x88610001:
			printf(" boot_reason=%u", readl((void *)p));
			break;
		case 0x88610002:
			printf(" boot_mode=%u", readl((void *)p));
			break;
		case 0x88610003:
			printf(" meta type=%u id=%u uart=%u logdis=%u gpio=%u",
			       readl((void *)p), readl((void *)(p + 4)),
			       readl((void *)(p + 8)), readl((void *)(p + 12)),
			       readl((void *)(p + 16)));
			break;
		case 0x88610004:
			printf(" log port=%u baud=%u en=%u dyn=%u",
			       readl((void *)p), readl((void *)(p + 4)),
			       readl((void *)(p + 8)), readl((void *)(p + 12)));
			break;
		case 0x88610005: {
			u32 ranks = readl((void *)p);
			u32 mbn = readl((void *)(p + 40));
			u32 rsv = readl((void *)(p + 3128));
			u32 r;

			printf(" ranks=%u", ranks);
			for (r = 0; r < ranks && r < 4; r++)
				printf(" r%u=0x%llx", r,
				       (unsigned long long)pl_u64(p + 8 + r * 8));
			printf(" mblocks=%u ver=%u reserved=%u", mbn,
			       readl((void *)(p + 3124)), rsv);
			for (r = 0; r < mbn && r < 12; r++) {
				uintptr_t mb = p + 48 + r * 24;

				printf("\n    mb[%u] %llx+%llx rank=%u", r,
				       (unsigned long long)pl_u64(mb),
				       (unsigned long long)pl_u64(mb + 8),
				       readl((void *)(mb + 16)));
			}
			for (r = 0; r < rsv && r < 32; r++) {
				uintptr_t rv = p + 3136 + r * 152;

				printf("\n    rsv[%u] %llx+%llx map=%u %.32s", r,
				       (unsigned long long)pl_u64(rv),
				       (unsigned long long)pl_u64(rv + 8),
				       readl((void *)(rv + 16)),
				       (const char *)(uintptr_t)(rv + 20));
			}
			{
				u32 ork = readl((void *)(p + 22592));
				u32 o;

				printf("\n    orig rank_num=%u", ork);
				for (o = 0; o < ork && o < 4; o++)
					printf(" r%u=%llx+%llx", o,
					       (unsigned long long)pl_u64(p + 22600 + o * 16),
					       (unsigned long long)pl_u64(p + 22608 + o * 16));
			}
			printf("\n    lca %llx+%llx tee %llx+%llx",
			       (unsigned long long)pl_u64(p + 22664),
			       (unsigned long long)pl_u64(p + 22672),
			       (unsigned long long)pl_u64(p + 22680),
			       (unsigned long long)pl_u64(p + 22688));
			break;
		}
		case 0x88610006:
			printf(" md_type=%u,%u,%u,%u", readl((void *)p),
			       readl((void *)(p + 4)), readl((void *)(p + 8)),
			       readl((void *)(p + 12)));
			break;
		case 0x88610007:
			printf(" boot_time=%u", readl((void *)p));
			break;
		case 0x8861000c:
			printf(" eflag=%08x", readl((void *)p));
			break;
		case 0x88610011:
			printf(" opt smc=%u lk=%u kernel=%u", readl((void *)p),
			       readl((void *)(p + 4)), readl((void *)(p + 8)));
			break;
		case 0x88610012:
			printf(" sram addr=%08x size=%08x", readl((void *)p),
			       readl((void *)(p + 4)));
			break;
		case 0x88610016:
			printf(" max_cpus=%u", readl((void *)p));
			break;
		case 0x88610018:
			printf(" charger_type=%u", readl((void *)p));
			break;
		case 0x88610019:
			printf(" boot_voltage=%u shutdown_time=%u",
			       readl((void *)p), readl((void *)(p + 4)));
			break;
		case 0x8861001c:
			printf(" ram_console addr=%08x size=%08x type=%u off=%u",
			       readl((void *)p), readl((void *)(p + 4)),
			       readl((void *)(p + 8)), readl((void *)(p + 12)));
			break;
		case 0x88610020: {
			u32 rk = readl((void *)(p + 8));
			u32 r;

			printf(" emi type=%08x ch=%u rk=%u", readl((void *)p),
			       readl((void *)(p + 4)), rk);
			for (r = 0; r < rk && r < 2; r++)
				printf(" rs%u=0x%llx", r,
				       (unsigned long long)pl_u64(p + 16 + r * 8));
			break;
		}
		case 0x88610021:
			printf(" socid:");
			pl_words(p, size > 2 ? min_t(u32, size - 2, 8) : 0);
			break;
		default:
			printf(" raw:");
			pl_words(p, size > 2 ? min_t(u32, size - 2, 8) : 0);
			break;
		}
		printf("\n");
		off += size * 4;
	}
}

static void pl_dump(u64 addr)
{
	u32 w0 = readl((void *)addr);

	printf("preloader args @%llx: first=%08x\n",
	       (unsigned long long)addr, w0);
	if (w0 == BOOT_ARGUMENT_MAGIC) {
		printf("  BOOT_ARGUMENT boot_mode=%u e_flag=%08x log_port=%u baud=%u log_en=%u part=%u rank=%u\n",
		       readl((void *)(addr + 4)), readl((void *)(addr + 8)),
		       readl((void *)(addr + 12)), readl((void *)(addr + 16)),
		       readl((void *)(addr + 20)) & 0xff,
		       readl((void *)(addr + 28)) & 0xff,
		       readl((void *)(addr + 32)));
		printf("  raw:");
		pl_words((uintptr_t)addr, 48);
		return;
	}
	if (w0 >= 2 && w0 <= 0x400)
		pl_tags(addr);
	else
		printf("  not a boot arg / tag chain\n");
}

static int do_boottags(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	int i;

	if (argc > 1) {
		u64 addr = hextoul(argv[1], NULL);

		if (!pl_ram_ptr(addr)) {
			printf("bad address %llx\n",
			       (unsigned long long)addr);
			return CMD_RET_FAILURE;
		}
		pl_dump(addr);
		return 0;
	}

	for (i = 0; i < 8; i++) {
		u64 v = mtk_boot_regs[i];
		u32 w0;

		if (!v) {
			printf("boot x%d = 0\n", i);
			continue;
		}
		printf("boot x%d = %016llx", i, (unsigned long long)v);
		if (!pl_ram_ptr(v)) {
			printf(" (not ram)\n");
			continue;
		}
		w0 = readl((void *)v);
		printf(" first=%08x\n", w0);
		if (w0 == BOOT_ARGUMENT_MAGIC ||
		    (w0 >= 2 && w0 <= 0x4000 &&
		     (readl((void *)(v + 4)) & 0xffff0000) == 0x88610000))
			pl_dump(v);
	}
	return 0;
}

U_BOOT_CMD(boottags, 2, 0, do_boottags,
	   "dump preloader boot args/tags passed in boot registers",
	   "[addr] - dump at addr, or scan saved x0..x7");

static int do_sdstate(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	printf("clk: cfg3=%08x upd=%08x ifr3sta=%08x ifr5sta=%08x\n",
	       readl((void *)(0x10000000 + 0x70)),
	       readl((void *)(0x10000000 + 0x04)),
	       readl((void *)(0x10001000 + 0x94)),
	       readl((void *)(0x10001000 + 0xc8)));
	printf("pins: mode29_31=%08x mode32_34=%08x\n",
	       readl((void *)0x10005330), readl((void *)0x10005340));
	printf("iocfg4: ies=%08x pupd=%08x r0=%08x r1=%08x\n",
	       readl((void *)0x10002420), readl((void *)0x10002450),
	       readl((void *)0x10002470), readl((void *)0x10002480));
	printf("msdc1:");
	pl_words(0x11240000, 16);
	printf("top1:");
	pl_words(0x11c90000, 4);
	return 0;
}

U_BOOT_CMD(sdstate, 1, 0, do_sdstate,
	   "dump MSDC1 clock/pin/register state", "");

/* GPIO173 = stock DTS "cd-ldo-gpio" of msdc1 (gpio bank 5, bit 13) */
static int do_sdldo(struct cmd_tbl *cmdtp, int flag, int argc,
		    char *const argv[])
{
	void *mode = (void *)0x10005450;
	void *dir = (void *)0x10005050;
	void *dout = (void *)0x10005150;
	void *din = (void *)0x10005250;

	if (argc > 1) {
		unsigned long on = hextoul(argv[1], NULL);

		clrbits_le32(mode, 0xf << 20); /* func 0 = GPIO */
		if (on)
			setbits_le32(dout, BIT(13));
		else
			clrbits_le32(dout, BIT(13));
		setbits_le32(dir, BIT(13));
	}
	printf("gpio173: mode=%08x dir=%08x do=%08x di=%08x\n",
	       readl(mode), readl(dir), readl(dout), readl(din));
	return 0;
}

U_BOOT_CMD(sdldo, 2, 0, do_sdldo,
	   "set/test GPIO173 (cd-ldo-gpio) for SD card", "[0|1]");

static int do_pscitest(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	struct arm_smccc_res res;

	/* Same PSCI queries the Linux PSCI 1.0 init issues at boot. */
	puts("PSCI_FEATURES(SMCCC_VERSION 0x80000000): ");
	arm_smccc_smc(0x8400000a, 0x80000000, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(CPU_SUSPEND 0xc4000001): ");
	arm_smccc_smc(0x8400000a, 0xc4000001, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(CPU_ON 0xc4000003): ");
	arm_smccc_smc(0x8400000a, 0xc4000003, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(SYSTEM_SUSPEND 0xc400000e): ");
	arm_smccc_smc(0x8400000a, 0xc400000e, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
	puts("PSCI_FEATURES64(SYSTEM_RESET2 0xc4000028): ");
	arm_smccc_smc(0x8400000a, 0xc4000028, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx\n", (unsigned long)res.a0);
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
	/* NOTE: this MTK_SIP call hangs the monitor on this BL31; keep it last. */
	puts("MTK_SIP_GET_BL31_REGION: ");
	arm_smccc_smc(0x82000300, 0, 0, 0, 0, 0, 0, 0, &res);
	printf("0x%lx 0x%lx 0x%lx\n", (unsigned long)res.a0,
	       (unsigned long)res.a1, (unsigned long)res.a2);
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
