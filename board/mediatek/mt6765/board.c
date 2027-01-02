// SPDX-License-Identifier: GPL-2.0+
// Copyright (c) 2026 knukima <knukima@proton.me>

#include <config.h>
#include <env.h>
#include <init.h>
#include <dm/device.h>
#include <fdtdec.h>
#include <linux/delay.h>
#include <linux/libfdt.h>
#include <linux/sizes.h>
#include <asm/global_data.h>
#include <asm/io.h>

#if IS_ENABLED(CONFIG_BQ25890)
#include "offline_charge.h"
#endif

DECLARE_GLOBAL_DATA_PTR;

void mtk_setup_serialno(void);
phys_size_t mt6765_dram_size(void);

static void board_framebuffer_region(phys_addr_t *base, phys_size_t *size)
{
	int rsv, node, ac, sc;
	const char *name;
	const fdt32_t *reg;
	int len;

	*base = 0;
	*size = 0;

	rsv = fdt_path_offset(gd->fdt_blob, "/reserved-memory");
	if (rsv < 0)
		return;
	ac = fdt_address_cells(gd->fdt_blob, rsv);
	sc = fdt_size_cells(gd->fdt_blob, rsv);
	if (ac != 1 || sc != 1)
		return;

	for (node = fdt_first_subnode(gd->fdt_blob, rsv); node >= 0;
	     node = fdt_next_subnode(gd->fdt_blob, node)) {
		name = fdt_get_name(gd->fdt_blob, node, NULL);
		if (!name || strncmp(name, "framebuffer@", 12))
			continue;
		reg = fdt_getprop(gd->fdt_blob, node, "reg", &len);
		if (!reg || len < 2 * (int)sizeof(fdt32_t))
			continue;
		*base = fdt32_to_cpu(reg[0]);
		*size = fdt32_to_cpu(reg[1]);
		return;
	}
}

int dram_init(void)
{
	gd->ram_base = 0x40000000;
	gd->ram_size = mt6765_dram_size();

	return 0;
}

int dram_init_banksize(void)
{
	phys_addr_t fb_base, fb_end;
	phys_size_t fb_size, dram_end;

	dram_end = 0x40000000 + mt6765_dram_size();
	board_framebuffer_region(&fb_base, &fb_size);

	if (!fb_size) {
		gd->dram[0].start = 0x40000000;
		gd->dram[0].size = dram_end - 0x40000000;
		return 0;
	}

	fb_end = fb_base + fb_size;

	/* bank 0: start of DRAM up to the reserved framebuffer */
	gd->dram[0].start = 0x40000000;
	gd->dram[0].size = fb_base - 0x40000000;

	/* bank 1: from the end of the framebuffer to the end of DRAM */
	gd->dram[1].start = fb_end;
	gd->dram[1].size = dram_end - fb_end;

	return 0;
}

/*
 * Keep U-Boot relocation/malloc away from the preloader/BL31 reservations
 * at the top of the low 2 GiB (TEE, SSPM, log, framebuffer, ATF logs).
 */
phys_size_t board_get_usable_ram_top(phys_size_t total_size)
{
	return 0xb0000000ULL;
}

int board_init(void)
{
	/* SD card (mmc1): select 26 MHz on MSDC30_1 mux and ungate clocks */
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

	return 0;
}

int board_late_init(void)
{
	mtk_setup_serialno();

	if (of_machine_is_compatible("xiaomi,blossom"))
		env_set("board", "xiaomi-blossom");

	if (of_machine_is_compatible("realme,rmx2180")) {
		env_set("board", "realme-rmx2180");

#if IS_ENABLED(CONFIG_BQ25890)
		if (mt6765_offline_charge_mode()) {
			printf("offline charging mode (boot_mode=%u boot_reason=%u)\n",
			       mt6765_pl_tag(0x88610002),
			       mt6765_pl_tag(0x88610001));
			mt6765_offline_charge_run(0, 1);
		}
#endif
	}

	return 0;
}
