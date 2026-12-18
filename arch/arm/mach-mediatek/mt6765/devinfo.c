// SPDX-License-Identifier: GPL-2.0+
/*
 * RMX2180 (MT6765) eFuse devinfo words for the Linux mtk-devinfo driver.
 *
 * Linux drivers/nvmem/mtk-devinfo.c expects /chosen "atag,devinfo" to be a
 * u32 word count followed by that many u32 eFuse words in CPU byte order,
 * where word N is the eFuse word at offset 4 * N of the eFuse block.
 */

#include <command.h>
#include <fdt_support.h>
#include <linux/libfdt.h>
#include <linux/types.h>
#include <asm/io.h>
#include <vsprintf.h>

#define MTK_EFUSE_BASE		0x11C50000UL
#define MTK_DEVINFO_WORDS	0x100U

static u32 mtk_devinfo[MTK_DEVINFO_WORDS];
static u32 mtk_devinfo_cnt;
static int mtk_devinfo_ready;

int mtk_devinfo_init(void)
{
	u32 i;

	if (mtk_devinfo_ready)
		return 0;

	for (i = 0; i < MTK_DEVINFO_WORDS; i++)
		mtk_devinfo[i] = readl(MTK_EFUSE_BASE + i * 4U);

	mtk_devinfo_cnt = MTK_DEVINFO_WORDS;
	mtk_devinfo_ready = 1;
	return 0;
}

const u32 *mtk_devinfo_words(u32 *count)
{
	mtk_devinfo_init();
	if (count)
		*count = mtk_devinfo_cnt;
	return mtk_devinfo;
}

int rmx2180_devinfo_fdt_fixup(void *blob)
{
	static u32 prop[MTK_DEVINFO_WORDS + 1];
	int chosen;
	u32 i;

	if (!blob || fdt_check_header(blob))
		return -1;

	chosen = fdt_path_offset(blob, "/chosen");
	if (chosen < 0)
		return chosen;

	mtk_devinfo_init();
	prop[0] = mtk_devinfo_cnt;
	for (i = 0; i < mtk_devinfo_cnt; i++)
		prop[i + 1] = mtk_devinfo[i];

	return fdt_setprop(blob, chosen, "atag,devinfo", prop,
			   (mtk_devinfo_cnt + 1U) * sizeof(u32));
}

static int do_devinfo(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	u32 i;

	mtk_devinfo_init();
	printf("devinfo: %u words @ 0x%08lx\n", mtk_devinfo_cnt,
	       (unsigned long)MTK_EFUSE_BASE);
	for (i = 0; i < mtk_devinfo_cnt; i++) {
		if (i % 4U == 0U)
			printf("%04x:", i);
		printf(" %08x", mtk_devinfo[i]);
		if (i % 4U == 3U)
			printf("\n");
	}
	if (mtk_devinfo_cnt % 4U)
		printf("\n");

	return 0;
}

U_BOOT_CMD(devinfo, 1, 0, do_devinfo,
	   "dump MT6765 eFuse devinfo words", "");
