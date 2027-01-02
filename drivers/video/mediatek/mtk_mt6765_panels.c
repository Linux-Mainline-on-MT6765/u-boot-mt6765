// SPDX-License-Identifier: GPL-2.0+
/*
 * Panel descriptors for the MediaTek MT6765 DSI video driver.
 *
 * Add a new panel by defining its descriptor below and listing it in
 * mt6765_panels[].  The board DTS selects it through the compatible string
 * of the panel subnode of the DSI node; the first entry is the fallback.
 */

#include <linux/kernel.h>
#include <linux/string.h>

#include "mtk_mt6765_panel.h"

#define PANEL_DCS(...) { \
	.data = (const u8[]){ __VA_ARGS__ }, \
	.len = (u8)sizeof((const u8[]){ __VA_ARGS__ }), \
}

#define PANEL_DELAY(ms) { .data = NULL, .len = 0, .delay_ms = (ms) }

/* ---- Himax HX83102D, Realme C15 (RMX2180), 720x1600, 3 lanes RGB888 ---- */

/* DCS 0xD8 with N zero bytes (long packet: 0xD8 + N zeros). */
static const u8 hx83102d_d8_12[13] = { 0xd8 };
static const u8 hx83102d_d8_24[25] = { 0xd8 };
static const u8 hx83102d_d8_36[37] = { 0xd8 };

static const s16 hx83102d_reset_gpios[] = { 45, 150, 151 };

static const struct mtk_panel_gpio_step hx83102d_power_seq[] = {
	{ .gpio = 45,  .level = 0, .delay_ms = 1 },
	{ .gpio = -1,  .delay_ms = 4 },
	{ .gpio = 150, .level = 1, .delay_ms = 3 },
	{ .gpio = 151, .level = 1, .delay_ms = 10 },
	{ .gpio = 45,  .level = 1, .delay_ms = 150 },
};

static const struct mtk_dsi_cmd hx83102d_init_seq[] = {
	PANEL_DCS(0x51, 0x00, 0x00),
	PANEL_DCS(0x53, 0x2c),
	PANEL_DCS(0xbd, 0x00),
	PANEL_DCS(0x11),
	PANEL_DELAY(120),
	PANEL_DCS(0xb9, 0x83, 0x10, 0x2d),
	PANEL_DCS(0xb1, 0x22, 0x44, 0x31, 0x31, 0x22, 0x34, 0x2f, 0x57, 0x0d, 0x0d, 0x0d),
	PANEL_DCS(0xb2, 0, 0, 6, 0x40, 0, 8, 0xbe, 0x37, 0, 0, 0, 1, 0x85, 0xe0),
	PANEL_DCS(0xb4, 0x58, 0x4f, 0x58, 0x4f, 0x58, 0x52, 0x58, 0x4f, 5, 0xff, 3, 3, 0, 0xff),
	PANEL_DCS(0xcc, 2),
	PANEL_DCS(0xd3, 0, 0, 1, 1, 0, 8, 0, 0x47, 0, 0x43, 0x33, 0x0b, 0x0b,
		  0, 0, 0x32, 0x10, 7, 0, 7, 0x54, 0x15, 0xa8, 5, 0xa8),
	PANEL_DCS(0xd5, 0x18, 0x18, 0x18, 0x18, 0x3a, 0x3a, 0x18, 0x18, 0x20, 0x21,
		  0x22, 0x23, 0x19, 0x19, 0x19, 0x19, 4, 5, 6, 7, 0, 1, 2, 3,
		  0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
		  0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18),
	PANEL_DCS(0xd6, 0x18, 0x18, 0x19, 0x19, 0x3a, 0x3a, 0x18, 0x18, 0x23, 0x22,
		  0x21, 0x20, 0x18, 0x18, 0x19, 0x19, 3, 2, 1, 0, 7, 6, 5, 4,
		  0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
		  0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18),
	PANEL_DCS(0xe7, 0xff, 0x0f),
	PANEL_DCS(0xbd, 0x01),
	PANEL_DCS(0xe7, 0x01),
	PANEL_DCS(0xbd, 0x00),
	{ .data = hx83102d_d8_36, .len = sizeof(hx83102d_d8_36) },
	PANEL_DCS(0xbd, 0x01),
	{ .data = hx83102d_d8_36, .len = sizeof(hx83102d_d8_36) },
	PANEL_DCS(0xbd, 0x02),
	{ .data = hx83102d_d8_12, .len = sizeof(hx83102d_d8_12) },
	PANEL_DCS(0xbd, 0x03),
	{ .data = hx83102d_d8_24, .len = sizeof(hx83102d_d8_24) },
	PANEL_DCS(0xbd, 0x00),
	PANEL_DCS(0xe0, 0, 2, 7, 0x0c, 0x10, 0x15, 0x2a, 0x31, 0x3b, 0x3a, 0x5a,
		  0x66, 0x72, 0x89, 0x8d, 0x9d, 0xa9, 0xc1, 0xc4, 0x62, 0x6b, 0x77, 0x7f,
		  0, 2, 7, 0x0c, 0x10, 0x15, 0x2a, 0x31, 0x3b, 0x3a, 0x5a, 0x66, 0x72,
		  0x89, 0x8d, 0x9d, 0xa9, 0xc1, 0xc4, 0x62, 0x6b, 0x77, 0x7f),
	PANEL_DCS(0xba, 0x71, 0x23, 0xa8, 0x93, 0xb2, 0xc0, 0xc0, 1, 0x10, 0, 0, 0,
		  0x0d, 0x3d, 0x82, 0x77, 4, 1, 0),
	PANEL_DCS(0xbf, 0xfc, 0, 4, 0x9e, 0xf6, 0, 0x51),
	PANEL_DCS(0xcb, 0, 0x13, 0, 2, 0x58),
	PANEL_DCS(0xc0, 0x32, 0x32, 0, 0, 0x19, 0x21),
	PANEL_DCS(0xbd, 0x01),
	PANEL_DCS(0xcb, 0x01),
	PANEL_DCS(0xbd, 0x02),
	PANEL_DCS(0xb4, 0x42, 0, 0x33, 0, 0x33, 0x88, 0xb3, 0),
	PANEL_DCS(0xb1, 0x7f, 3, 0xf5),
	PANEL_DCS(0xbd, 0x00),
	PANEL_DCS(0xc1, 0),
	PANEL_DCS(0x29),
	PANEL_DELAY(20),
	PANEL_DCS(0x35, 0),
	PANEL_DCS(0xc9, 0x44, 8, 0x54, 1),
	PANEL_DCS(0xe9, 0xd0),
	PANEL_DCS(0xe4, 0x0f, 0x1e, 0x50, 0x50, 0, 0, 5, 1, 0x14),
	PANEL_DCS(0xe9, 0x3f),
	PANEL_DCS(0x51, 0x0f, 0xff),
	PANEL_DELAY(20),
	PANEL_DELAY(130),
};

static const struct mt6765_panel_desc hx83102d = {
	.name		= "Himax HX83102D",
	.compatible	= "realme,rmx2180-hx83102d",
	.width		= 720,
	.height		= 1600,
	.lanes		= 3,
	.bpp		= 3,
	.ps_sel		= 3,	/* PACKED_PS_24BIT_RGB888 */
	.bitrate_hz	= 690920000ULL,
	.vsa		= 2,
	.vbp		= 16,
	.vfp		= 218,
	.hsa_px		= 16,
	.hbp_px		= 30,
	.hfp_px		= 18,
	.phy_timecon	= { 0x080b0707, 0x0e230a1c, 0x09210100, 0x000e1006 },
	.reset_gpios	= hx83102d_reset_gpios,
	.reset_gpio_count = ARRAY_SIZE(hx83102d_reset_gpios),
	.power_seq	= hx83102d_power_seq,
	.power_seq_count = ARRAY_SIZE(hx83102d_power_seq),
	.init_seq	= hx83102d_init_seq,
	.init_seq_count	= ARRAY_SIZE(hx83102d_init_seq),
	.bl_cmd		= 0x51,
	.bl_bytes	= 2,
	.bl_max		= 0xfff,
	.bl_initial	= 0xfff,
};

/* ---- BOE/Helitai FT8006S, Xiaomi dandelion/angelican, 720x1600, 4 lanes ---- */
/* Init from linux-mt6765-true/drivers/gpu/drm/panel/panel-helitai.c (FT8006S). */

static const s16 helitai_reset_gpios[] = { 45 };

static const struct mtk_panel_gpio_step helitai_power_seq[] = {
	/* Bias/regulator GPIOs (direct control). */
	{ .gpio = 178, .level = 1, .delay_ms = 1 },	/* ldo18 */
	{ .gpio = 168, .level = 1, .delay_ms = 1 },	/* AVDD ENP */
	{ .gpio = 173, .level = 1, .delay_ms = 5 },	/* AVEE ENN */
	/* Backlight controller enable (panel-owned BL path). */
	{ .gpio = 154, .level = 1, .delay_ms = 1 },
	/* Reset: deassert, assert 1ms, deassert 35ms (raw GPIO, active-low panel). */
	{ .gpio = 45,  .level = 1, .delay_ms = 1 },
	{ .gpio = 45,  .level = 0, .delay_ms = 1 },
	{ .gpio = 45,  .level = 1, .delay_ms = 35 },
};

static const struct mtk_dsi_cmd helitai_ft8006s_init[] = {
	PANEL_DCS(0x41, 0x5a, 0x19),
	PANEL_DCS(0xa0, 0x05, 0x05, 0x02, 0x00),
	PANEL_DCS(0x41, 0x5a, 0x24),
	PANEL_DCS(0x42, 0x24),
	PANEL_DCS(0x8d, 0x5a),
	PANEL_DCS(0x41, 0x5a, 0x2f),
	PANEL_DCS(0x19, 0x01),
	PANEL_DCS(0x4c, 0x03),
	PANEL_DCS(0x11),
	PANEL_DELAY(120),
	PANEL_DCS(0x29),
	PANEL_DCS(0x51, 0x00, 0x00),
	PANEL_DCS(0x53, 0x2c),
	PANEL_DCS(0x55, 0x00),
	PANEL_DELAY(10),
};

static const struct mt6765_panel_desc helitai_blossom = {
	.name		= "helitai-ft8006s-blossom",
	.compatible	= "boe,helitai",
	.width		= 720,
	.height		= 1600,
	.lanes		= 4,
	.bpp		= 3,
	.ps_sel		= 3,	/* RGB888 */
	.bitrate_hz	= 570000000,
	/*
	 * Timing from panel-helitai.c helitai_mode:
	 * H: 720 + 48(fp) + 16(sa) + 45(bp) = 829
	 * V: 1600 + 115(fp) + 8(sa) + 45(bp) = 1768
	 */
	.hsa_px = 16, .hbp_px = 45, .hfp_px = 48,
	.vsa = 8, .vbp = 45, .vfp = 115,
	.phy_timecon = { 0x160d0f05, 0x1e120f06, 0x2d052612, 0x1a },
	.reset_gpios = helitai_reset_gpios,
	.reset_gpio_count = ARRAY_SIZE(helitai_reset_gpios),
	.power_seq = helitai_power_seq,
	.power_seq_count = ARRAY_SIZE(helitai_power_seq),
	.init_seq = helitai_ft8006s_init,
	.init_seq_count = ARRAY_SIZE(helitai_ft8006s_init),
	.bl_cmd = 0x51,
	.bl_bytes = 2,
	.bl_max = 0x0fff,
	.bl_initial = 0x0fff,
};

static const struct mt6765_panel_desc * const mt6765_panels[] = {
	&hx83102d,
	&helitai_blossom,
};

const struct mt6765_panel_desc *mt6765_panel_find(const char *compatible)
{
	int i;

	if (!compatible)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(mt6765_panels); i++)
		if (mt6765_panels[i]->compatible &&
		    !strcmp(mt6765_panels[i]->compatible, compatible))
			return mt6765_panels[i];
	return NULL;
}

const struct mt6765_panel_desc *mt6765_panel_default(void)
{
	return mt6765_panels[0];
}
