/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Panel description for the MediaTek MT6765 DSI video driver.
 *
 * The DSI host/RDMA/DPHY code is panel-agnostic; a panel is described by a
 * single struct mt6765_panel_desc (geometry, video timing, D-PHY timing,
 * power/reset sequence, init command list and backlight parameters).
 * To port a new panel add one descriptor to mtk_mt6765_panels.c and point the
 * panel node in the board DTS at it via its "compatible" string.
 */

#ifndef _MTK_MT6765_PANEL_H
#define _MTK_MT6765_PANEL_H

#include <linux/types.h>

/* One DCS write (or pure delay when len == 0) in a panel init sequence. */
struct mtk_dsi_cmd {
	const u8 *data;		/* DCS command byte + parameters, may be NULL */
	u8 len;			/* number of bytes in data */
	u16 delay_ms;		/* delay after the command */
};

/* One GPIO / delay step of a panel power or reset sequence. */
struct mtk_panel_gpio_step {
	s16 gpio;		/* -1: only delay; MT6765 GPIOs go up to ~190 */
	u8 level;
	u16 delay_ms;
};

struct mt6765_panel_desc {
	const char *name;
	const char *compatible;	/* DT panel compatible; NULL = fallback only */

	/* Geometry and DSI link */
	u16 width;
	u16 height;
	u8 lanes;
	u8 bpp;			/* bytes per pixel: 3 = RGB888, 2 = RGB565 */
	u8 ps_sel;		/* DSI_PS_SEL encoding (3 = packed RGB888) */
	u32 bitrate_hz;		/* D-PHY bit rate per lane */

	/* Video mode timing (pixel units, active low porches) */
	u16 vsa;
	u16 vbp;
	u16 vfp;
	u16 hsa_px;
	u16 hbp_px;
	u16 hfp_px;
	/*
	 * Optional explicit HSA/HBP/HFP word counts.  Zero means derive from
	 * the pixel porches using the vendor MTK DSI formula (ALIGN(px*bpp -
	 * 10, 4) for HSA/HBP and -12 for HFP).
	 */
	u32 hsa_wc;
	u32 hbp_wc;
	u32 hfp_wc;

	/* D-PHY vendor timing registers 0x110..0x11c (MTK HQA tuning) */
	u32 phy_timecon[4];

	/* GPIOs driven low before the display domain is powered up */
	const s16 *reset_gpios;
	u8 reset_gpio_count;

	/* Panel power-on / reset sequence */
	const struct mtk_panel_gpio_step *power_seq;
	u8 power_seq_count;

	/* Panel init command list */
	const struct mtk_dsi_cmd *init_seq;
	u16 init_seq_count;

	/* Backlight (DCS brightness command, e.g. 0x51, 12-bit value) */
	u8 bl_cmd;
	u8 bl_bytes;		/* parameter bytes: 1 (0..255) or 2 (12-bit) */
	u16 bl_max;
	u16 bl_initial;
};

const struct mt6765_panel_desc *mt6765_panel_find(const char *compatible);
const struct mt6765_panel_desc *mt6765_panel_default(void);

#endif /* _MTK_MT6765_PANEL_H */
