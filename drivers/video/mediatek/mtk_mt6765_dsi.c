// SPDX-License-Identifier: GPL-2.0+
/*
 * MediaTek MT6765 display driver:
 * RDMA0 standalone memory mode -> MMSYS -> DSI0 -> MIPI D-PHY -> panel.
 *
 * The host/RDMA/D-PHY/DSI setup is panel-agnostic and driven by a
 * struct mt6765_panel_desc (see mtk_mt6765_panel.h and mtk_mt6765_panels.c):
 * geometry, lane count, video timing, D-PHY timing, reset/power sequence,
 * DCS init commands and backlight parameters all come from the descriptor
 * matching the panel subnode of the DSI device tree node.
 * Framebuffer memory is taken from the /reserved-memory framebuffer node.
 */

#include <asm/global_data.h>
#include <asm/io.h>
#include <command.h>
#include <cpu_func.h>
#include <dm.h>
#include <dm/ofnode.h>
#include <fdtdec.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <video.h>

#include "mtk_mt6765_panel.h"

DECLARE_GLOBAL_DATA_PTR;

#define MMSYS		0x14000000
#define MUTEX		0x14001000
#define SMI_COMMON	0x14002000
#define SMI_LARB0	0x14003000
#define RDMA0		0x1400d000
#define DSI		0x14014000
#define DPHY		0x11c80000
#define APMIXED		0x1000c000
#define INFRACFG	0x10001000
#define SPM		0x10006000
#define PIO		0x10005000

#define FB_BASE		0x7ba10000

/* Video mode / sync-pulse DSI constants */
#define DSI_CMD_MODE		0
#define DSI_SYNC_PULSE_MODE	1
#define DSI_MEM_CONTI		0x3c

static u32 fb_base = FB_BASE;
static u32 fb_size;
static const struct mt6765_panel_desc *panel;
static u32 mt6765_brightness;
static bool mt6765_video_on;

static void mt6765_fb_from_dt(const struct mt6765_panel_desc *p)
{
	const void *blob = gd->fdt_blob;
	int off, sub;

	fb_size = (u32)p->width * p->height * 4;
	if (!blob)
		return;
	off = fdt_path_offset(blob, "/reserved-memory");
	if (off < 0)
		return;
	fdt_for_each_subnode(sub, blob, off) {
		const char *name = fdt_get_name(blob, sub, NULL);
		const fdt32_t *reg;
		int len;

		if (!name || strncmp(name, "framebuffer", 11))
			continue;
		reg = fdt_getprop(blob, sub, "reg", &len);
		if (reg && len >= 8) {
			if (len >= 16) {
				fb_base = fdt32_to_cpu(reg[1]);
				fb_size = fdt32_to_cpu(reg[3]);
			} else {
				fb_base = fdt32_to_cpu(reg[0]);
				fb_size = fdt32_to_cpu(reg[1]);
			}
		}
		break;
	}
}

static inline void __iomem *A(u32 addr)
{
	return (void __iomem *)(uintptr_t)addr;
}

static void dsi_mask(u32 off, u32 val, u32 mask)
{
	void __iomem *a = A(DSI + off);
	u32 t = readl(a) & ~mask;

	writel(t | (val & mask), a);
}

static int mt6765_gpio_out(int pin, int val)
{
	void __iomem *pio = A(PIO);
	int bank = pin / 8, bit = (pin % 8) * 4;
	int d = pin / 32, b = pin % 32;
	u32 v;

	v = readl(pio + 0x300 + 0x10 * bank);
	v &= ~(0xf << bit);
	writel(v, pio + 0x300 + 0x10 * bank);

	writel(readl(pio + 0x10 * d) | BIT(b), pio + 0x10 * d);

	v = readl(pio + 0x100 + 0x10 * d);
	if (val)
		v |= BIT(b);
	else
		v &= ~BIT(b);
	writel(v, pio + 0x100 + 0x10 * d);
	return 0;
}

static int mt6765_disp_power_on(void)
{
	u32 v, i;
	const u32 smi_gates = BIT(19) | BIT(20) | BIT(21) | BIT(22);
	const u32 disp_gates = BIT(7) | BIT(8) | BIT(10) | BIT(12) | BIT(13) |
			       BIT(14) | BIT(15) | BIT(16) | BIT(17) | BIT(28);

	/* SPM: MTCMOS power-on for DIS */
	v = readl(A(SPM + 0x30c));
	writel(v | BIT(2) | BIT(3), A(SPM + 0x30c));
	for (i = 0; i < 100000; i++) {
		if ((readl(A(SPM + 0x180)) & BIT(3)) &&
		    (readl(A(SPM + 0x184)) & BIT(3)))
			break;
		udelay(10);
	}
	v = readl(A(SPM + 0x30c));
	v &= ~(BIT(4) | BIT(1));
	v |= BIT(0);
	writel(v, A(SPM + 0x30c));

	/* SMI clocks must be running before the SRAM/ISR ack */
	writel(smi_gates, A(MMSYS + 0x108));
	writel(0x0003ffff, A(MMSYS + 0x118));
	mdelay(1);

	v = readl(A(SPM + 0x30c)) & ~BIT(8);
	writel(v, A(SPM + 0x30c));
	for (i = 0; i < 100000; i++) {
		if (!(readl(A(SPM + 0x30c)) & BIT(12)))
			break;
		udelay(10);
	}

	/* Release infracfg bus protection (reverse order) */
	writel(0x6, A(INFRACFG + 0x2a4));
	writel(0xc00, A(INFRACFG + 0x2a4));
	writel(0x30000, A(INFRACFG + 0x2ac));
	writel(0x180000, A(INFRACFG + 0x2ac));

	writel(disp_gates, A(MMSYS + 0x108));
	return 0;
}

static void mt6765_smi_init(void)
{
	static const u32 ostd[8] = { 0x1f, 0x1f, 0x1f, 0x07,
				     0x07, 0x04, 0x04, 0x1f };
	int i;

	writel(0x0b, A(SMI_COMMON + 0x100));
	writel(0x0030c30c, A(SMI_COMMON + 0x228));
	writel(0x4fd, A(SMI_COMMON + 0x300));
	writel(0x30c30c, A(SMI_COMMON + 0x308));
	writel(0x30c30c, A(SMI_COMMON + 0x30c));
	writel(0x30c30c, A(SMI_COMMON + 0x318));
	writel(0x30c30c, A(SMI_COMMON + 0x31c));
	writel(1, A(SMI_COMMON + 0x444));
	writel(0x1ba5, A(SMI_COMMON + 0x104));
	writel(0x1000, A(SMI_COMMON + 0x108));
	writel(0x15d3, A(SMI_COMMON + 0x10c));
	writel(0x1000, A(SMI_COMMON + 0x110));
	writel(0x04, A(SMI_COMMON + 0x220));

	writel(0x370223, A(SMI_LARB0 + 0x24));
	writel(1, A(SMI_LARB0 + 0x40));
	for (i = 0; i < 8; i++)
		writel(ostd[i], A(SMI_LARB0 + 0x200 + 4 * i));

	/* Physical (PA) mode for display larb ports 0..3 */
	for (i = 0; i < 4; i++)
		writel(readl(A(SMI_LARB0 + 0x380 + 4 * i)) & ~BIT(0),
		       A(SMI_LARB0 + 0x380 + 4 * i));
}

static u32 mt6765_phy_pcw(u64 rate)
{
	return (u32)(((rate * 4) << 24) / 26000000ULL);
}

static void mt6765_dphy_on(u64 rate)
{
	u32 i;
	static const u32 swctl[5] = { 0x244, 0x444, 0x144, 0x544, 0x344 };

	writel(readl(A(APMIXED + 0x14)) | BIT(16), A(APMIXED + 0x14));
	mdelay(1);

	/* PLL: txdiv=4, posdiv=2 */
	writel(readl(A(DPHY + 0x3c)) & ~GENMASK(11, 10), A(DPHY + 0x3c));
	writel(readl(A(DPHY + 0x28)) | BIT(0), A(DPHY + 0x28));
	writel(readl(A(DPHY + 0x30)) & ~BIT(4), A(DPHY + 0x30));
	udelay(1);
	writel(readl(A(DPHY + 0x28)) & ~BIT(1), A(DPHY + 0x28));
	writel(mt6765_phy_pcw(rate), A(DPHY + 0x2c));
	writel(2 << 8, A(DPHY + 0x30));
	mdelay(1);
	writel((2 << 8) | BIT(4), A(DPHY + 0x30));
	mdelay(1);

	/* MT6765 power-on signal sequence */
	writel(0x3fff0180, A(DPHY + 0x0c));
	mdelay(1);
	writel(0x3fff0080, A(DPHY + 0x0c));
	for (i = 0; i < ARRAY_SIZE(swctl); i++)
		writel(readl(A(DPHY + swctl[i])) & ~BIT(0), A(DPHY + swctl[i]));
	writel(readl(A(DPHY + 0x328)) | BIT(0), A(DPHY + 0x328));
}

static void mt6765_mmsys_routes(void)
{
	writel(readl(A(MMSYS + 0xf48)) & ~BIT(0), A(MMSYS + 0xf48));
	writel(readl(A(MMSYS + 0xf60)) & ~BIT(0), A(MMSYS + 0xf60));
	writel(readl(A(MMSYS + 0xf4c)) & ~0x3, A(MMSYS + 0xf4c));
	writel(readl(A(MMSYS + 0xf68)) & ~BIT(0), A(MMSYS + 0xf68));
	/* keep OVL off the RDMA path */
	writel(readl(A(MMSYS + 0xf3c)) & ~0xf, A(MMSYS + 0xf3c));
	writel(readl(A(MMSYS + 0xf40)) & ~0x7, A(MMSYS + 0xf40));
	writel(readl(A(MMSYS + 0xf54)) & ~0x3, A(MMSYS + 0xf54));
}

static void mt6765_mutex_setup(void)
{
	u32 i;

	writel((BIT(9) | BIT(16)), A(MUTEX + 0x30)); /* MOD0: RDMA0|DSI0 */
	writel(0, A(MUTEX + 0x34));
	writel(0x41, A(MUTEX + 0x2c)); /* SOF0: DSI0 EOF */
	writel(1, A(MUTEX + 0x20)); /* EN */
	writel(1, A(MUTEX + 0x24)); /* acquire */
	for (i = 0; i < 1000; i++) {
		if (readl(A(MUTEX + 0x24)) & BIT(0))
			break;
		udelay(10);
	}
}

static int dsi_wait_idle(void)
{
	int i;

	for (i = 0; i < 100000; i++) {
		if (!(readl(A(DSI + 0x0c)) & BIT(31)))
			return 0;
		udelay(10);
	}
	return -1;
}

/*
 * Send a raw DCS packet: buf[0] is the DCS command.  len >= 3 -> long
 * packet (0x39), len == 2 -> short write 1 param (0x15), len == 1 ->
 * short write 0 param (0x05).  DCS init is sent in LP (hs == false).
 */
static int dsi_send(const u8 *buf, int len, bool hs)
{
	u32 config, type, cmdq_size, cmdq_off, reg_val, mask;
	u32 i, shift;

	if (dsi_wait_idle())
		return -1;

	writel(~(u32)BIT(1), A(DSI + 0x0c)); /* W0C clear CMD_DONE */

	if (len > 2) {
		type = 0x39; /* DCS long write */
		config = 2; /* LONG_PACKET */
		cmdq_size = 1 + (len + 3) / 4;
		cmdq_off = 4;
		reg_val = ((u32)len << 16) | (type << 8) | config;
		mask = 0xffffffff;
	} else {
		type = (len == 2) ? 0x15 : 0x05;
		config = 0; /* SHORT_PACKET */
		cmdq_size = 1;
		cmdq_off = 2;
		reg_val = (type << 8) | config;
		mask = 0xffff;
	}
	if (hs)
		reg_val |= BIT(3); /* HSTX */

	for (i = 0; i < len; i++) {
		shift = ((i + cmdq_off) & 3) * 8;
		dsi_mask(0x200 + ((cmdq_off + i) & ~3),
			 (u32)buf[i] << shift, 0xff << shift);
	}
	dsi_mask(0x200, reg_val, mask);
	dsi_mask(0x60, cmdq_size, 0x3f);

	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));

	for (i = 0; i < 100000; i++) {
		if (readl(A(DSI + 0x0c)) & BIT(1))
			break;
		udelay(10);
	}
	writel(~(u32)BIT(1), A(DSI + 0x0c));
	if (i >= 100000) {
		dsi_mask(0x10, BIT(0), BIT(0));
		dsi_mask(0x10, 0, BIT(0));
		return -1;
	}
	return 0;
}

static void panel_power_on_seq(const struct mt6765_panel_desc *p)
{
	int i;

	for (i = 0; i < p->power_seq_count; i++) {
		const struct mtk_panel_gpio_step *s = &p->power_seq[i];

		if (s->gpio >= 0)
			mt6765_gpio_out(s->gpio, s->level);
		if (s->delay_ms)
			mdelay(s->delay_ms);
	}
}

/* Run the panel init command list (each command followed by its delay). */
static int panel_init(const struct mt6765_panel_desc *p)
{
	int i;

	for (i = 0; i < p->init_seq_count; i++) {
		const struct mtk_dsi_cmd *c = &p->init_seq[i];

		if (c->len && c->data && dsi_send(c->data, c->len, false))
			return -1;
		if (c->delay_ms)
			mdelay(c->delay_ms);
	}
	return 0;
}

static void mt6765_lane_ready(const struct mt6765_panel_desc *p)
{
	u32 i, lanes = ((1 << p->lanes) - 1) << 2;

	dsi_mask(0x10, BIT(2), BIT(2));
	dsi_mask(0x10, 0, BIT(2));
	writel(~(u32)BIT(6), A(DSI + 0x0c));
	dsi_mask(0x108, BIT(3), BIT(3));
	dsi_mask(0x08, BIT(6), BIT(6));
	dsi_mask(0x18, lanes, 0x3c);
	dsi_mask(0x14, BIT(20), BIT(20));
	writel(0x55, A(DSI + 0xa0));
	dsi_mask(0x00, BIT(2), BIT(2));
	for (i = 0; i < 200000; i++) {
		if (readl(A(DSI + 0x0c)) & BIT(6))
			break;
		udelay(10);
	}
	dsi_mask(0x08, 0, BIT(6));
	dsi_mask(0x00, 0, BIT(2));
	dsi_mask(0x14, 0, BIT(20));
	writel(~(u32)BIT(6), A(DSI + 0x0c));
	dsi_mask(0x10, BIT(0), BIT(0));
	dsi_mask(0x10, 0, BIT(0));
	dsi_mask(0x104, 0, BIT(0));
}

static void mt6765_bl_packet(const struct mt6765_panel_desc *p, u32 val,
			     u8 *b, int *len)
{
	b[0] = p->bl_cmd;
	if (p->bl_bytes >= 2) {
		b[1] = (val >> 8) & 0x0f;
		b[2] = val & 0xff;
		*len = 3;
	} else {
		b[1] = val & 0xff;
		*len = 2;
	}
}

static int mt6765_set_brightness(u32 val)
{
	const struct mt6765_panel_desc *p = panel;
	u8 b[3];
	int len;
	u32 i;

	if (!p)
		return 0;
	if (val > p->bl_max)
		val = p->bl_max;
	mt6765_brightness = val;
	mt6765_bl_packet(p, val, b, &len);

	if (!mt6765_video_on)
		return dsi_send(b, len, false);

	/* Stop video, switch to command mode and wait for VM_DONE */
	writel(0, A(DSI + 0x00));
	writel(~(u32)BIT(3), A(DSI + 0x0c));
	dsi_mask(0x14, 0, 0x3);
	for (i = 0; i < 50000; i++) {
		if (readl(A(DSI + 0x0c)) & BIT(3))
			break;
		udelay(10);
	}
	mt6765_lane_ready(p);
	dsi_send(b, len, false);

	/* Restart sync-pulse video stream */
	dsi_mask(0x104, BIT(0), BIT(0));
	dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));
	return 0;
}

static int do_bright(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	u32 val;

	if (!panel)
		return CMD_RET_FAILURE;
	if (argc < 2) {
		printf("brightness %u/255 (raw %u/%u)\n",
		       mt6765_brightness * 255 / panel->bl_max,
		       mt6765_brightness, panel->bl_max);
		return 0;
	}
	val = simple_strtoul(argv[1], NULL, 0);
	if (val > 255)
		val = 255;
	mt6765_set_brightness(val * panel->bl_max / 255);
	return 0;
}

U_BOOT_CMD(bright, 2, 1, do_bright, "set panel brightness", "[0-255]");

static int mt6765_dsi_probe(struct udevice *dev)
{
	struct video_priv *uc_priv = dev_get_uclass_priv(dev);
	const struct mt6765_panel_desc *p;
	u32 v, i, hsa, hbp, hfp, psctrl;
	u32 rdma_pitch;

	if (!(gd->flags & GD_FLG_RELOC))
		return 0;

	p = panel ? panel : mt6765_panel_default();
	panel = p;

	uc_priv->xsize = p->width;
	uc_priv->ysize = p->height;
	uc_priv->bpix = VIDEO_BPP32;

	/* Clear the framebuffer to black and keep it flushed for RDMA DMA */
	memset((void *)(uintptr_t)fb_base, 0, fb_size);
	flush_dcache_range(fb_base, fb_base + fb_size);
	video_set_flush_dcache(dev, true);

	for (i = 0; i < p->reset_gpio_count; i++)
		mt6765_gpio_out(p->reset_gpios[i], 0);

	mt6765_disp_power_on();
	mt6765_smi_init();
	mt6765_mmsys_routes();
	mt6765_mutex_setup();
	mt6765_dphy_on(p->bitrate_hz);

	/* DSI host reset (mmsys SW0_RST_B bit17) */
	writel(readl(A(MMSYS + 0x140)) & ~BIT(17), A(MMSYS + 0x140));
	mdelay(1);
	writel(readl(A(MMSYS + 0x140)) | BIT(17), A(MMSYS + 0x140));
	mdelay(1);

	writel(0, A(DSI + 0x08)); /* INTEN */
	writel(3, A(DSI + 0x190)); /* shadow: force commit | bypass */
	dsi_mask(0x10, BIT(0), BIT(0));
	dsi_mask(0x10, 0, BIT(0));
	writel(0, A(DSI + 0x00)); /* START */
	dsi_mask(0x14, DSI_CMD_MODE, 0x3); /* CMD mode */
	writel(~0xb, A(DSI + 0x0c));

	/* Panel specific D-PHY timing (MTK HQA tuned values) */
	for (i = 0; i < ARRAY_SIZE(p->phy_timecon); i++)
		writel(p->phy_timecon[i], A(DSI + 0x110 + 4 * i));

	/* Lanes, continuous clock, MEM_CONTI */
	writel(((1 << p->lanes) - 1) << 2, A(DSI + 0x18));
	writel(DSI_MEM_CONTI, A(DSI + 0x90));

	/* PS control: line byte count + pixel format */
	psctrl = ((u32)p->ps_sel << 16) | ((u32)p->width * p->bpp);
	writel(p->height, A(DSI + 0x2c));
	writel(psctrl, A(DSI + 0x1c));

	/* VM command: VM_CMD_EN | TS_VFP_EN */
	dsi_mask(0x130, BIT(0) | BIT(5), BIT(0) | BIT(5));

	/* Video timing: VSA/VBP/VFP/VACT, active size and porch word counts */
	writel(p->vsa, A(DSI + 0x20));
	writel(p->vbp, A(DSI + 0x24));
	writel(p->vfp, A(DSI + 0x28));
	writel(p->height, A(DSI + 0x2c));
	writel(((u32)p->height << 16) | p->width, A(DSI + 0x38));
	hsa = p->hsa_wc ? p->hsa_wc :
	      ALIGN((u32)p->hsa_px * p->bpp - 10, 4);
	hbp = p->hbp_wc ? p->hbp_wc :
	      ALIGN((u32)p->hbp_px * p->bpp - 10, 4);
	hfp = p->hfp_wc ? p->hfp_wc :
	      ALIGN((u32)p->hfp_px * p->bpp - 12, 4);
	writel(hsa, A(DSI + 0x50));
	writel(hbp, A(DSI + 0x54));
	writel(hfp, A(DSI + 0x58));
	writel(0, A(DSI + 0x5c)); /* BLLP */
	writel(psctrl, A(DSI + 0x1c));
	writel(0x0b, A(DSI + 0x08)); /* INTEN */

	/* Lane ready / ULPS leave */
	mt6765_lane_ready(p);

	/* Panel power/reset sequence and DCS init */
	panel_power_on_seq(p);
	panel_init(p);

	/* RDMA0 standalone memory mode, XRGB8888, pitch = width * 4 */
	rdma_pitch = (u32)p->width * 4;
	writel(0, A(RDMA0 + 0x00));
	writel(0xffffffff, A(RDMA0 + 0x04));
	writel(readl(A(RDMA0 + 0x10)) | BIT(4), A(RDMA0 + 0x10));
	for (i = 0; i < 10000; i++) {
		if ((readl(A(RDMA0 + 0x10)) & 0x700) != 0x100)
			break;
		udelay(10);
	}
	writel(readl(A(RDMA0 + 0x10)) & ~BIT(4), A(RDMA0 + 0x10));
	for (i = 0; i < 10000; i++) {
		if ((readl(A(RDMA0 + 0x10)) & 0x700) == 0x100)
			break;
		udelay(10);
	}
	writel(readl(A(RDMA0 + 0x10)) & ~BIT(0), A(RDMA0 + 0x10));
	v = readl(A(RDMA0 + 0x14));
	writel((v & ~0x00f21fff) | p->width, A(RDMA0 + 0x14));
	v = readl(A(RDMA0 + 0x18));
	writel((v & ~GENMASK(19, 0)) | p->height, A(RDMA0 + 0x18));
	v = readl(A(RDMA0 + 0x10)) & ~BIT(1);
	writel(v, A(RDMA0 + 0x10));
	v = readl(A(RDMA0 + 0x24)) & ~GENMASK(8, 4);
	writel(v, A(RDMA0 + 0x24));
	writel(0, A(RDMA0 + 0xf00));
	writel(0, A(RDMA0 + 0x2c));
	writel(0, A(RDMA0 + 0xa0));
	writel(0, A(RDMA0 + 0xa4));
	writel(0x80770066, A(RDMA0 + 0x30));
	writel(0x80660044, A(RDMA0 + 0x34));
	writel(0xff, A(RDMA0 + 0x3c));
	writel(0x81800000, A(RDMA0 + 0x40));
	writel(0x00770099, A(RDMA0 + 0xa8));
	writel(0x00660066, A(RDMA0 + 0xac));
	writel(0x00010000, A(RDMA0 + 0xc0));
	writel(0x00990088, A(RDMA0 + 0xd0));
	writel(0x00880066, A(RDMA0 + 0xd4));
	writel(0x003c0033, A(RDMA0 + 0xd8));
	writel(0x003c0033, A(RDMA0 + 0xdc));
	writel(0x003c0033, A(RDMA0 + 0xe8));
	writel(0, A(RDMA0 + 0xb0));
	/* memory-mode layer config */
	writel(0x20, A(RDMA0 + 0x24));
	writel(fb_base, A(RDMA0 + 0xf00));
	writel(rdma_pitch, A(RDMA0 + 0x2c));
	writel(0x18, A(RDMA0 + 0x00));
	writel(readl(A(RDMA0 + 0x10)) | BIT(1), A(RDMA0 + 0x10));
	writel(readl(A(RDMA0 + 0x10)) | BIT(0), A(RDMA0 + 0x10));

	/* Start video stream: sync-pulse mode, HS clock lane, start */
	dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
	dsi_mask(0x104, BIT(0), BIT(0));
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));
	mt6765_video_on = true;

	mt6765_brightness = p->bl_initial;
	printf("MTK MT6765 DSI: %s %ux%u %u-lanes\n",
	       p->name, p->width, p->height, p->lanes);

	return 0;
}

static int mt6765_dsi_bind(struct udevice *dev)
{
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);
	const struct mt6765_panel_desc *p = NULL;
	ofnode child;

	ofnode_for_each_subnode(child, dev_ofnode(dev)) {
		const char *compat = ofnode_read_string(child, "compatible");

		p = mt6765_panel_find(compat);
		if (p)
			break;
	}
	if (!p)
		p = mt6765_panel_default();
	panel = p;

	mt6765_fb_from_dt(p);
	plat->base = fb_base;
	plat->size = fb_size;

	return 0;
}

static const struct udevice_id mt6765_dsi_ids[] = {
	{ .compatible = "mediatek,mt6765-dsi" },
	{ }
};

U_BOOT_DRIVER(mtk_mt6765_dsi) = {
	.name = "mtk_mt6765_dsi",
	.id = UCLASS_VIDEO,
	.of_match = mt6765_dsi_ids,
	.bind = mt6765_dsi_bind,
	.probe = mt6765_dsi_probe,
	.flags = DM_FLAG_PRE_RELOC,
};
