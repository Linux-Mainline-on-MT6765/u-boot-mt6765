// SPDX-License-Identifier: GPL-2.0+
/*
 * Minimal self-contained display driver for MediaTek MT6765:
 * RDMA0 standalone memory mode -> MMSYS -> DSI0 -> MIPI D-PHY ->
 * Himax HX83102D panel (720x1600, 3 lanes, RGB888, sync-pulse video mode).
 * Framebuffer memory is taken from the /reserved-memory framebuffer node.
 */

#include <asm/global_data.h>
#include <asm/io.h>
#include <command.h>
#include <cpu_func.h>
#include <dm.h>
#include <fdtdec.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <video.h>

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
#define FB_WIDTH	720
#define FB_HEIGHT	1600
#define FB_SIZE		(FB_WIDTH * FB_HEIGHT * 4)

static u32 fb_base = FB_BASE;
static u32 fb_size = FB_SIZE;

static void mt6765_fb_from_dt(void)
{
	const void *blob = gd->fdt_blob;
	int off, sub;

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

static void mt6765_dphy_on(void)
{
	u64 rate = 690920000ULL;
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

#define DCS(...) do { \
	const u8 _s[] = { __VA_ARGS__ }; \
	dsi_send(_s, sizeof(_s), false); \
} while (0)

static int panel_init(void)
{
	int i;
	static const u8 z12[12] = { 0 };
	static const u8 z24[24] = { 0 };
	static const u8 z36[36] = { 0 };

	mt6765_gpio_out(45, 0);
	mdelay(1);
	mdelay(4);
	mt6765_gpio_out(150, 1);
	mdelay(3);
	mt6765_gpio_out(151, 1);
	mdelay(10);
	mt6765_gpio_out(45, 1);
	mdelay(150);

	DCS(0x51, 0x00, 0x00);
	DCS(0x53, 0x2c);
	DCS(0xbd, 0x00);
	DCS(0x11);
	mdelay(120);

	DCS(0xb9, 0x83, 0x10, 0x2d);
	DCS(0xb1, 0x22, 0x44, 0x31, 0x31, 0x22, 0x34, 0x2f, 0x57, 0x0d, 0x0d, 0x0d);
	DCS(0xb2, 0, 0, 6, 0x40, 0, 8, 0xbe, 0x37, 0, 0, 0, 1, 0x85, 0xe0);
	DCS(0xb4, 0x58, 0x4f, 0x58, 0x4f, 0x58, 0x52, 0x58, 0x4f, 5, 0xff, 3, 3, 0, 0xff);
	DCS(0xcc, 2);
	DCS(0xd3, 0, 0, 1, 1, 0, 8, 0, 0x47, 0, 0x43, 0x33, 0x0b, 0x0b,
	    0, 0, 0x32, 0x10, 7, 0, 7, 0x54, 0x15, 0xa8, 5, 0xa8);
	DCS(0xd5, 0x18, 0x18, 0x18, 0x18, 0x3a, 0x3a, 0x18, 0x18, 0x20, 0x21,
	    0x22, 0x23, 0x19, 0x19, 0x19, 0x19, 4, 5, 6, 7, 0, 1, 2, 3,
	    0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
	    0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18);
	DCS(0xd6, 0x18, 0x18, 0x19, 0x19, 0x3a, 0x3a, 0x18, 0x18, 0x23, 0x22,
	    0x21, 0x20, 0x18, 0x18, 0x19, 0x19, 3, 2, 1, 0, 7, 6, 5, 4,
	    0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
	    0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18);
	DCS(0xe7, 0xff, 0x0f);
	DCS(0xbd, 1);
	DCS(0xe7, 1);
	DCS(0xbd, 0);
	DCS(0xd8, z36[0], z36[1], z36[2], z36[3], z36[4], z36[5], z36[6], z36[7], z36[8], z36[9], z36[10], z36[11], z36[12], z36[13], z36[14], z36[15], z36[16], z36[17], z36[18], z36[19], z36[20], z36[21], z36[22], z36[23], z36[24], z36[25], z36[26], z36[27], z36[28], z36[29], z36[30], z36[31], z36[32], z36[33], z36[34], z36[35]);
	DCS(0xbd, 1);
	DCS(0xd8, z36[0], z36[1], z36[2], z36[3], z36[4], z36[5], z36[6], z36[7], z36[8], z36[9], z36[10], z36[11], z36[12], z36[13], z36[14], z36[15], z36[16], z36[17], z36[18], z36[19], z36[20], z36[21], z36[22], z36[23], z36[24], z36[25], z36[26], z36[27], z36[28], z36[29], z36[30], z36[31], z36[32], z36[33], z36[34], z36[35]);
	DCS(0xbd, 2);
	DCS(0xd8, z12[0], z12[1], z12[2], z12[3], z12[4], z12[5], z12[6], z12[7], z12[8], z12[9], z12[10], z12[11]);
	DCS(0xbd, 3);
	DCS(0xd8, z24[0], z24[1], z24[2], z24[3], z24[4], z24[5], z24[6], z24[7], z24[8], z24[9], z24[10], z24[11], z24[12], z24[13], z24[14], z24[15], z24[16], z24[17], z24[18], z24[19], z24[20], z24[21], z24[22], z24[23]);
	DCS(0xbd, 0);
	DCS(0xe0, 0, 2, 7, 0x0c, 0x10, 0x15, 0x2a, 0x31, 0x3b, 0x3a, 0x5a,
	    0x66, 0x72, 0x89, 0x8d, 0x9d, 0xa9, 0xc1, 0xc4, 0x62, 0x6b, 0x77, 0x7f,
	    0, 2, 7, 0x0c, 0x10, 0x15, 0x2a, 0x31, 0x3b, 0x3a, 0x5a, 0x66, 0x72,
	    0x89, 0x8d, 0x9d, 0xa9, 0xc1, 0xc4, 0x62, 0x6b, 0x77, 0x7f);
	DCS(0xba, 0x71, 0x23, 0xa8, 0x93, 0xb2, 0xc0, 0xc0, 1, 0x10, 0, 0, 0,
	    0x0d, 0x3d, 0x82, 0x77, 4, 1, 0);
	DCS(0xbf, 0xfc, 0, 4, 0x9e, 0xf6, 0, 0x51);
	DCS(0xcb, 0, 0x13, 0, 2, 0x58);
	DCS(0xc0, 0x32, 0x32, 0, 0, 0x19, 0x21);
	DCS(0xbd, 1);
	DCS(0xcb, 1);
	DCS(0xbd, 2);
	DCS(0xb4, 0x42, 0, 0x33, 0, 0x33, 0x88, 0xb3, 0);
	DCS(0xb1, 0x7f, 3, 0xf5);
	DCS(0xbd, 0);
	DCS(0xc1, 0);

	DCS(0x29);
	mdelay(20);
	DCS(0x35, 0);
	DCS(0xc9, 0x44, 8, 0x54, 1);
	DCS(0xe9, 0xd0);
	DCS(0xe4, 0x0f, 0x1e, 0x50, 0x50, 0, 0, 5, 1, 0x14);
	DCS(0xe9, 0x3f);
	DCS(0x51, 0x0f, 0xff);
	mdelay(20);
	mdelay(130);
	(void)i;
	return 0;
}

static bool mt6765_video_on;
static u32 mt6765_brightness = 0xfff;

static void mt6765_lane_ready(void)
{
	u32 i;

	dsi_mask(0x10, BIT(2), BIT(2));
	dsi_mask(0x10, 0, BIT(2));
	writel(~(u32)BIT(6), A(DSI + 0x0c));
	dsi_mask(0x108, BIT(3), BIT(3));
	dsi_mask(0x08, BIT(6), BIT(6));
	dsi_mask(0x18, 0x1c, 0x3c);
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

static int mt6765_set_brightness(u32 val)
{
	u8 b[3];
	u32 i;

	if (val > 0xfff)
		val = 0xfff;
	b[0] = 0x51;
	b[1] = (val >> 8) & 0x0f;
	b[2] = val & 0xff;
	mt6765_brightness = val;

	if (!mt6765_video_on)
		return dsi_send(b, sizeof(b), false);

	/* Stop video, switch to command mode and wait for VM_DONE */
	writel(0, A(DSI + 0x00));
	writel(~(u32)BIT(3), A(DSI + 0x0c));
	dsi_mask(0x14, 0, 0x3);
	for (i = 0; i < 50000; i++) {
		if (readl(A(DSI + 0x0c)) & BIT(3))
			break;
		udelay(10);
	}
	mt6765_lane_ready();
	dsi_send(b, sizeof(b), false);

	/* Restart sync-pulse video stream */
	dsi_mask(0x104, BIT(0), BIT(0));
	dsi_mask(0x14, 1, 0x3);
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));
	return 0;
}

static int do_bright(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	u32 val;

	if (argc < 2) {
		printf("brightness %u/255 (raw %u/4095)\n",
		       mt6765_brightness * 255 / 0xfff, mt6765_brightness);
		return 0;
	}
	val = simple_strtoul(argv[1], NULL, 0);
	if (val > 255)
		val = 255;
	mt6765_set_brightness(val * 0xfff / 255);
	return 0;
}

U_BOOT_CMD(bright, 2, 1, do_bright, "set HX83102D panel brightness", "[0-255]");

static int mt6765_dsi_probe(struct udevice *dev)
{
	struct video_priv *uc_priv = dev_get_uclass_priv(dev);
	u32 v, i;

	if (!(gd->flags & GD_FLG_RELOC))
		return 0;

	uc_priv->xsize = FB_WIDTH;
	uc_priv->ysize = FB_HEIGHT;
	uc_priv->bpix = VIDEO_BPP32;

	/* Clear the framebuffer to black and keep it flushed for RDMA DMA */
	memset((void *)(uintptr_t)fb_base, 0, fb_size);
	flush_dcache_range(fb_base, fb_base + fb_size);
	video_set_flush_dcache(dev, true);

	mt6765_gpio_out(45, 0);
	mt6765_gpio_out(150, 0);
	mt6765_gpio_out(151, 0);

	mt6765_disp_power_on();
	mt6765_smi_init();
	mt6765_mmsys_routes();
	mt6765_mutex_setup();
	mt6765_dphy_on();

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
	dsi_mask(0x14, 0, 0x3); /* CMD mode */
	writel(~0xb, A(DSI + 0x0c));

	/* MT6765 vendor PHY timings for 690.92 Mbps */
	writel(0x080b0707, A(DSI + 0x110));
	writel(0x0e230a1c, A(DSI + 0x114));
	writel(0x09210100, A(DSI + 0x118));
	writel(0x000e1006, A(DSI + 0x11c));

	/* 3 lanes, continuous clock, MEM_CONTI = 0x3c */
	writel(0x1c, A(DSI + 0x18));
	writel(0x3c, A(DSI + 0x90));

	/* PS control: 720 px RGB888 = 2160 bytes, packed 24-bit */
	writel(FB_HEIGHT, A(DSI + 0x2c));
	writel(0x00030870, A(DSI + 0x1c));

	/* VM command: VM_CMD_EN | TS_VFP_EN */
	dsi_mask(0x130, BIT(0) | BIT(5), BIT(0) | BIT(5));

	/* Video timing 720x1600: VSA=2, VBP=16, VFP=218, VACT=1600 */
	writel(2, A(DSI + 0x20));
	writel(16, A(DSI + 0x24));
	writel(218, A(DSI + 0x28));
	writel(FB_HEIGHT, A(DSI + 0x2c));
	writel((FB_HEIGHT << 16) | FB_WIDTH, A(DSI + 0x38));
	writel(40, A(DSI + 0x50)); /* HSA = ALIGN(16*3-10,4) */
	writel(80, A(DSI + 0x54)); /* HBP = ALIGN(30*3-10,4) */
	writel(44, A(DSI + 0x58)); /* HFP = ALIGN(18*3-12,4) */
	writel(0, A(DSI + 0x5c)); /* BLLP */
	writel(0x00030870, A(DSI + 0x1c));
	writel(0x0b, A(DSI + 0x08)); /* INTEN */

	/* Lane ready / ULPS leave */
	mt6765_lane_ready();

	panel_init();

	/* RDMA0 standalone memory mode, XRGB8888 720x1600, pitch 2880 */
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
	writel((v & ~0x00f21fff) | FB_WIDTH, A(RDMA0 + 0x14));
	v = readl(A(RDMA0 + 0x18));
	writel((v & ~GENMASK(19, 0)) | FB_HEIGHT, A(RDMA0 + 0x18));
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
	writel(FB_WIDTH * 4, A(RDMA0 + 0x2c));
	writel(0x18, A(RDMA0 + 0x00));
	writel(readl(A(RDMA0 + 0x10)) | BIT(1), A(RDMA0 + 0x10));
	writel(readl(A(RDMA0 + 0x10)) | BIT(0), A(RDMA0 + 0x10));

	/* Start video stream: sync-pulse mode, HS clock lane, start */
	dsi_mask(0x14, 1, 0x3);
	dsi_mask(0x104, BIT(0), BIT(0));
	writel(0, A(DSI + 0x00));
	writel(1, A(DSI + 0x00));
	mt6765_video_on = true;

	return 0;
}

static int mt6765_dsi_bind(struct udevice *dev)
{
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);

	mt6765_fb_from_dt();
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
