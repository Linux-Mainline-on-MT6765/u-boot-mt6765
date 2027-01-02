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
#include <asm/gpio.h>
#include <asm/io.h>
#include <command.h>
#include <cpu_func.h>
#include <dm.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <dm/ofnode.h>
#include <dm/uclass.h>
#include <dm/root.h>
#include <fdtdec.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <video.h>
#include <mipi_display.h>
#include <mipi_dsi.h>
#include <panel.h>
#include <power/regulator.h>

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

void mt6765_panel_set_brightness_pct(int pct)
{
	const struct mt6765_panel_desc *p = panel;

	if (!p || pct < 0)
		return;
	if (pct > 100)
		pct = 100;
	mt6765_set_brightness((u32)pct * p->bl_max / 100);
}

static int dsi_dcs_read(u8 cmd, u8 *out, int out_len);

static struct mipi_dsi_host mt6765_dsi_host;
static struct mipi_dsi_device mt6765_dsi_device;

static int mt6765_dsi_host_attach(struct mipi_dsi_host *host,
				  struct mipi_dsi_device *device)
{
	return 0;
}

static ssize_t mt6765_dsi_host_transfer(struct mipi_dsi_host *host,
					const struct mipi_dsi_msg *msg)
{
	u8 buf[16] = {0};
	int ret;
	u32 j;
	bool was_video = mt6765_video_on;

	if (was_video) {
		writel(0, A(DSI + 0x00));
		writel(~(u32)BIT(3), A(DSI + 0x0c));
		dsi_mask(0x14, 0, 0x3);
		for (j = 0; j < 50000; j++) {
			if (readl(A(DSI + 0x0c)) & BIT(3))
				break;
			udelay(10);
		}
		if (panel)
			mt6765_lane_ready(panel);
	}

	if (msg->flags & MIPI_DSI_MSG_REQ_ACK) {
		/* no-op */
	}

	if (msg->rx_len) {
		u8 cmd = msg->tx_len ? ((const u8 *)msg->tx_buf)[0] : 0;
		ret = dsi_dcs_read(cmd, buf, sizeof(buf));
		if (ret < 0)
			goto out;
		/* copy payload (skip header) */
		{
			u8 type = buf[0];
			u8 *src = buf + 1;
			size_t n = 0;

			if (type == 0x11 || type == 0x1a)
				n = 1;
			else if (type == 0x12 || type == 0x1c)
				n = 2;
			else if (type == 0x1e) {
				n = (buf[1] | (buf[2] << 8));
				src = buf + 4;
			}
			if (n > msg->rx_len)
				n = msg->rx_len;
			if (n)
				memcpy(msg->rx_buf, src, n);
			ret = n;
		}
	} else {
		ret = dsi_send(msg->tx_buf, msg->tx_len, false);
		if (ret == 0)
			ret = msg->tx_len;
	}

out:
	if (was_video) {
		dsi_mask(0x104, BIT(0), BIT(0));
		dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
		writel(0, A(DSI + 0x00));
		writel(1, A(DSI + 0x00));
	}
	return ret;
}

static const struct mipi_dsi_host_ops mt6765_dsi_host_ops = {
	.attach = mt6765_dsi_host_attach,
	.transfer = mt6765_dsi_host_transfer,
};

static int dsi_dcs_read(u8 cmd, u8 *out, int out_len)
{
	u32 i, v, rx[4];
	int n;

	if (dsi_wait_idle())
		return -1;
	writel(~0u, A(DSI + 0x0c));

	/* DCS read: short packet type 0x06, BTA, 1 param (DCS address). */
	dsi_mask(0x200, (0x06 << 8) | BIT(2), 0xffff); /* config: BTA|SHORT, type 0x06 */
	dsi_mask(0x200, (u32)cmd << 16, 0xff << 16);    /* data0 = DCS addr */
	dsi_mask(0x60, 1, 0x3f);
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));

	for (i = 0; i < 100000; i++) {
		v = readl(A(DSI + 0x0c));
		if (v & BIT(0)) /* LPRX_RD_RDY */
			break;
		udelay(10);
	}
	if (i >= 100000) {
		printf("dsi read timeout, INTSTA=0x%08x MODE=0x%08x\n",
		       readl(A(DSI + 0x0c)), readl(A(DSI + 0x14)));
		return -1;
	}

	for (i = 0; i < 4; i++)
		rx[i] = readl(A(DSI + 0x74 + i * 4));

	dsi_mask(0x84, BIT(0), BIT(0)); /* RACK */
	for (i = 0; i < 100000; i++) {
		if (readl(A(DSI + 0x0c)) & BIT(1)) /* CMD_DONE */
			break;
		udelay(10);
	}
	writel(~0u, A(DSI + 0x0c));

	{
		u8 *p = (u8 *)rx;
		u8 type = p[0];
		int total = 16;

		switch (type) {
		case 0x11:
		case 0x1a:
			total = 2; /* type + 1 byte */
			break;
		case 0x12:
		case 0x1c:
			total = 3; /* type + 2 bytes */
			break;
		case 0x1e:
			total = (p[1] | (p[2] << 8)) + 4; /* long resp */
			break;
		case 0x02:
			total = 4; /* ack+error */
			break;
		default:
			total = 16;
			break;
		}
		n = total < out_len ? total : out_len;
		memcpy(out, p, n);
	}
	return n;
}

static int do_dsiread(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	u8 cmd = 0x04; /* DCS get display id */
	u8 buf[16] = {0};
	int ret, i;
	u32 j;

	if (argc > 1)
		cmd = simple_strtoul(argv[1], NULL, 0);

	if (mt6765_video_on) {
		writel(0, A(DSI + 0x00));
		writel(~(u32)BIT(3), A(DSI + 0x0c));
		dsi_mask(0x14, 0, 0x3);
		for (j = 0; j < 50000; j++) {
			if (readl(A(DSI + 0x0c)) & BIT(3))
				break;
			udelay(10);
		}
		if (panel)
			mt6765_lane_ready(panel);
	}

	ret = dsi_dcs_read(cmd, buf, sizeof(buf));

	if (mt6765_video_on) {
		dsi_mask(0x104, BIT(0), BIT(0));
		dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
		writel(0, A(DSI + 0x00));
		writel(1, A(DSI + 0x00));
	}

	if (ret < 0) {
		printf("dsi read 0x%02x failed\n", cmd);
		return CMD_RET_FAILURE;
	}

	printf("dsi read 0x%02x: len=%d", cmd, ret);
	for (i = 0; i < ret; i++)
		printf(" %02x", buf[i]);
	printf("\n");
	return 0;
}

U_BOOT_CMD(dsiread, 2, 1, do_dsiread,
	   "read DCS register from panel",
	   "[reg]  (default 0x04 / get display id)");

static void mt6765_dsi_cmd_mode_enter(void)
{
	u32 j;

	if (!mt6765_video_on)
		return;
	writel(0, A(DSI + 0x00));
	writel(~(u32)BIT(3), A(DSI + 0x0c));
	dsi_mask(0x14, 0, 0x3);
	for (j = 0; j < 50000; j++) {
		if (readl(A(DSI + 0x0c)) & BIT(3))
			break;
		udelay(10);
	}
	if (panel)
		mt6765_lane_ready(panel);
}

static void mt6765_dsi_video_mode_enter(void)
{
	if (!mt6765_video_on)
		return;
	dsi_mask(0x104, BIT(0), BIT(0));
	dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));
}

static int do_dsi(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	if (argc < 2)
		return CMD_RET_USAGE;

	if (!strcmp(argv[1], "read")) {
		u8 cmd = argc > 2 ? (u8)simple_strtoul(argv[2], NULL, 16) : 0x04;
		u8 buf[16] = {0};
		int ret, i;

		printf("dsi read reg=0x%02x\n", cmd);
		mt6765_dsi_cmd_mode_enter();
		ret = dsi_dcs_read(cmd, buf, sizeof(buf));
		mt6765_dsi_video_mode_enter();
		if (ret < 0) {
			printf("dsi read 0x%02x failed\n", cmd);
			return CMD_RET_FAILURE;
		}
		printf("dsi read 0x%02x: len=%d", cmd, ret);
		for (i = 0; i < ret; i++)
			printf(" %02x", buf[i]);
		printf("\n");
		return 0;
	}

	if (!strcmp(argv[1], "write")) {
		u8 buf[64];
		int i, n = argc - 2;
		int ret;

		if (n <= 0 || n > (int)sizeof(buf))
			return CMD_RET_USAGE;
		for (i = 0; i < n; i++)
			buf[i] = (u8)simple_strtoul(argv[2 + i], NULL, 16);

		printf("dsi write len=%d:", n);
		for (i = 0; i < n; i++)
			printf(" %02x", buf[i]);
		printf("\n");

		mt6765_dsi_cmd_mode_enter();
		ret = dsi_send(buf, n, false);
		mt6765_dsi_video_mode_enter();
		if (ret) {
			printf("dsi write failed (%d)\n", ret);
			return CMD_RET_FAILURE;
		}
		printf("dsi write ok\n");
		return 0;
	}

	if (!strcmp(argv[1], "gpio")) {
		int gpio, val;

		if (argc < 4)
			return CMD_RET_USAGE;
		gpio = simple_strtoul(argv[2], NULL, 0);
		val = simple_strtoul(argv[3], NULL, 0);
		printf("dsi gpio %d = %d\n", gpio, val);
		mt6765_gpio_out(gpio, val);
		return 0;
	}

	if (!strcmp(argv[1], "tps")) {
		struct udevice *bus = NULL, *dev = NULL;
		ofnode node;
		int ret;

		node = ofnode_path("/i2c-lcd-bias/tps65132@3e");
		printf("tps node valid=%d\n", ofnode_valid(node));

		ret = uclass_get_device_by_name(UCLASS_I2C, "i2c-lcd-bias", &bus);
		if (ret) {
			printf("i2c-lcd-bias bus not found: %d\n", ret);
			return CMD_RET_FAILURE;
		}
		printf("i2c bus: %s seq=%d\n", bus->name, dev_seq(bus));

		ret = device_bind_driver_to_node(bus, "tps65132", "tps65132@3e",
						 node, &dev);
		if (ret) {
			printf("bind tps65132 failed: %d\n", ret);
			return CMD_RET_FAILURE;
		}
		printf("bound: %s\n", dev->name);

		ret = device_probe(dev);
		if (ret) {
			printf("probe tps65132 failed: %d\n", ret);
			return CMD_RET_FAILURE;
		}
		printf("tps65132 probed ok\n");
		return 0;
	}

	return CMD_RET_USAGE;
}

U_BOOT_CMD(dsi, 32, 1, do_dsi,
	   "DSI debug (read/write DCS, gpio, tps)",
	   "read <reg>\n"
	   "dsi write <b0> [b1 ... bN]\n"
	   "dsi gpio <num> <0|1>\n"
	   "dsi tps  (manual bind/probe TPS65132)");

static int do_panelinit(struct cmd_tbl *cmdtp, int flag, int argc,
			char *const argv[])
{
	u32 j;
	int ret;

	if (!panel) {
		printf("panel not selected\n");
		return CMD_RET_FAILURE;
	}

	if (mt6765_video_on) {
		writel(0, A(DSI + 0x00));
		writel(~(u32)BIT(3), A(DSI + 0x0c));
		dsi_mask(0x14, 0, 0x3);
		for (j = 0; j < 50000; j++) {
			if (readl(A(DSI + 0x0c)) & BIT(3))
				break;
			udelay(10);
		}
		mt6765_lane_ready(panel);
	}

	printf("panel: %s (%s)\n", panel->name, panel->compatible ? panel->compatible : "-");
	panel_power_on_seq(panel);
	ret = panel_init(panel);
	if (ret) {
		printf("panel init failed\n");
		return CMD_RET_FAILURE;
	}

	if (mt6765_video_on) {
		dsi_mask(0x104, BIT(0), BIT(0));
		dsi_mask(0x14, DSI_SYNC_PULSE_MODE, 0x3);
		writel(0, A(DSI + 0x00));
		writel(1, A(DSI + 0x00));
	}

	printf("panel init ok\n");
	return 0;
}

U_BOOT_CMD(panelinit, 1, 0, do_panelinit,
	   "run panel power/reset + DCS init sequence",
	   "");

static int do_panel_anbernicinit(struct cmd_tbl *cmdtp, int flag, int argc,
				 char *const argv[])
{
	struct udevice *dsi_dev = NULL;
	struct udevice *panel_dev = NULL;
	struct mipi_dsi_panel_plat *mplat;
	struct mipi_dsi_device *dsi;
	ofnode panel_node;
	u8 panel_id[4] = {0};
	int ret;

	/* Anbernic-style path: bind dummy panel, then read ID via MIPI DSI. */
	ret = uclass_first_device_err(UCLASS_VIDEO, &dsi_dev);
	if (ret) {
		printf("video device not found: %d (continuing)\n", ret);
		dsi_dev = NULL;
	}

	panel_node = ofnode_path("/dsi@14014000/panel@0");
	if (!ofnode_valid(panel_node) && dsi_dev) {
		ofnode_for_each_subnode(panel_node, dev_ofnode(dsi_dev))
			if (ofnode_device_is_compatible(panel_node, "boe,helitai"))
				break;
	}

	if (ofnode_valid(panel_node)) {
		ret = device_bind_driver_to_node(dsi_dev ? dsi_dev : dm_root(),
						 "blossom_dummy_panel",
						 "blossom_dummy_panel",
						 panel_node, &panel_dev);
		if (ret)
			printf("bind dummy panel: %d (may already exist)\n", ret);
	}

	ret = uclass_first_device_err(UCLASS_PANEL, &panel_dev);
	if (ret) {
		printf("UCLASS_PANEL not found: %d\n", ret);
		return CMD_RET_FAILURE;
	}
	printf("panel device: %s\n", panel_dev->name);

	mplat = dev_get_plat(panel_dev);
	if (!mplat) {
		printf("no mipi_dsi panel plat\n");
		return CMD_RET_FAILURE;
	}
	printf("plat lanes=%u format=%u mode=0x%lx\n",
	       mplat->lanes, mplat->format, (unsigned long)mplat->mode_flags);

	dsi = mplat->device;
	if (dsi) {
		mipi_dsi_set_maximum_return_packet_size(dsi, sizeof(panel_id));
		ret = mipi_dsi_dcs_read(dsi, MIPI_DCS_GET_DISPLAY_ID, panel_id,
					sizeof(panel_id));
		if (ret < 0) {
			printf("MIPI_DCS_GET_DISPLAY_ID failed: %d\n", ret);
		} else {
			printf("panel id:");
			for (int i = 0; i < ret; i++)
				printf(" %02x", panel_id[i]);
			printf("\n");
		}
	} else {
		/* No DM mipi_dsi host wired; fallback to direct MT6765 DSI read. */
		u8 buf[16] = {0};
		int n;

		printf("no mipi_dsi device (custom MT6765 host), fallback to direct DCS read\n");
		n = dsi_dcs_read(0x04, buf, sizeof(buf));
		if (n < 0) {
			printf("direct DCS 0x04 read failed\n");
		} else {
			printf("panel id (direct):");
			for (int i = 0; i < n; i++)
				printf(" %02x", buf[i]);
			printf("\n");
		}
	}

	ret = panel_enable_backlight(panel_dev);
	if (ret)
		printf("panel_enable_backlight: %d\n", ret);
	else
		printf("panel_enable_backlight: ok\n");

	return 0;
}

U_BOOT_CMD(panel_anbernicinit, 1, 0, do_panel_anbernicinit,
	   "test Anbernic-style DM MIPI DSI panel init/read path",
	   "");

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

	/* Expose a minimal mipi_dsi_host for Anbernic-style DM panel path. */
	mt6765_dsi_host.dev = (struct device *)dev;
	mt6765_dsi_host.ops = &mt6765_dsi_host_ops;
	mt6765_dsi_device.dev = dev;
	mt6765_dsi_device.host = &mt6765_dsi_host;
	mt6765_dsi_device.lanes = p->lanes;
	mt6765_dsi_device.format = MIPI_DSI_FMT_RGB888;
	mt6765_dsi_device.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
				      MIPI_DSI_MODE_LPM;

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
	{
		ofnode pn = ofnode_first_subnode(dev_ofnode(dev));
		struct udevice *reg;
		struct gpio_desc rst;
		u32 ph;
		int r;

		if (ofnode_valid(pn)) {
			if (!ofnode_read_u32(pn, "avdd-supply", &ph)) {
				if (!uclass_get_device_by_phandle_id(UCLASS_REGULATOR, ph, &reg)) {
					r = regulator_set_enable(reg, true);
					printf("avdd-supply enable: %d\n", r);
				} else {
					printf("avdd-supply regulator not found\n");
				}
			}
			if (!ofnode_read_u32(pn, "avee-supply", &ph)) {
				if (!uclass_get_device_by_phandle_id(UCLASS_REGULATOR, ph, &reg)) {
					r = regulator_set_enable(reg, true);
					printf("avee-supply enable: %d\n", r);
				} else {
					printf("avee-supply regulator not found\n");
				}
			}

			r = gpio_request_by_name_nodev(pn, "reset-gpios", 0, &rst,
						       GPIOD_IS_OUT);
			if (!r) {
				/* assert (logical 1), then deassert; DT polarity respected */
				dm_gpio_set_value(&rst, 1);
				mdelay(1);
				dm_gpio_set_value(&rst, 0);
				mdelay(35);
				printf("panel reset via DT gpio\n");
			}
		}
	}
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

/* Dummy DM panel for Anbernic-style DSI path testing. */
static const struct display_timing blossom_dummy_timing = {
	.pixelclock.typ		= 69000000,
	.hactive.typ		= 720,
	.hfront_porch.typ	= 40,
	.hback_porch.typ	= 60,
	.hsync_len.typ		= 10,
	.vactive.typ		= 1600,
	.vfront_porch.typ	= 90,
	.vback_porch.typ	= 20,
	.vsync_len.typ		= 10,
	.flags			= DISPLAY_FLAGS_HSYNC_LOW |
				  DISPLAY_FLAGS_VSYNC_LOW,
};

static int blossom_dummy_panel_get_timing(struct udevice *dev,
					  struct display_timing *timings)
{
	memcpy(timings, &blossom_dummy_timing, sizeof(*timings));
	return 0;
}

static int blossom_dummy_panel_enable_backlight(struct udevice *dev)
{
	return 0;
}

static int blossom_dummy_panel_set_backlight(struct udevice *dev, int percent)
{
	return 0;
}

static int blossom_dummy_panel_probe(struct udevice *dev)
{
	struct mipi_dsi_panel_plat *plat = dev_get_plat(dev);

	plat->lanes = panel ? panel->lanes : 4;
	plat->format = MIPI_DSI_FMT_RGB888;
	plat->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
			   MIPI_DSI_MODE_LPM;

	/* Wire up to our MT6765 DSI host for Anbernic-style DM path. */
	mt6765_dsi_device.lanes = plat->lanes;
	mt6765_dsi_device.format = plat->format;
	mt6765_dsi_device.mode_flags = plat->mode_flags;
	plat->device = &mt6765_dsi_device;
	mt6765_dsi_device.host = &mt6765_dsi_host;
	return 0;
}

static const struct panel_ops blossom_dummy_panel_ops = {
	.enable_backlight = blossom_dummy_panel_enable_backlight,
	.set_backlight = blossom_dummy_panel_set_backlight,
	.get_display_timing = blossom_dummy_panel_get_timing,
};

U_BOOT_DRIVER(blossom_dummy_panel) = {
	.name		= "blossom_dummy_panel",
	.id		= UCLASS_PANEL,
	.ops		= &blossom_dummy_panel_ops,
	.probe		= blossom_dummy_panel_probe,
	.plat_auto	= sizeof(struct mipi_dsi_panel_plat),
};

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
