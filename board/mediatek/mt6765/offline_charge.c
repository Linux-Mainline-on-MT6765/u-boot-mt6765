// SPDX-License-Identifier: GPL-2.0+
/*
 * Offline (power-off) charging screen for MT6765 boards.
 *
 * Preloader selects this mode with boot_mode KERNEL_POWER_OFF_CHARGING_BOOT
 * (8) or LOW_POWER_OFF_CHARGING_BOOT (9) when the phone is off and a charger
 * is connected.  We enable BQ25890 charging with the safe limits, dim the
 * panel, draw a battery + percentage + power (W) screen into the framebuffer
 * and wait:
 *   - power key pressed and released -> restore brightness and boot normally
 *   - charger unplugged              -> power the PMIC off
 */

#include <command.h>
#include <cpu_func.h>
#include <dm.h>
#include <env.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/types.h>
#include <power/bq25890.h>
#include <power/mt6357.h>
#include <power/pmic.h>
#include <time.h>
#include <video.h>
#include <vsprintf.h>
#include <asm/global_data.h>
#include <asm/io.h>

#include "offline_charge.h"

DECLARE_GLOBAL_DATA_PTR;

extern u64 mtk_boot_regs[8];
extern int mtk_pm_poweroff(void);
extern void mt6765_panel_set_brightness_pct(int pct) __attribute__((weak));

/* Battery (6000 mAh) OCV table at 25 C: <mV, capacity %>. */
static const struct {
	int mv;
	int pct;
} board_ocv_table[] = {
	{ 4408, 100 }, { 4350, 95 }, { 4291, 90 }, { 4229, 85 },
	{ 4167, 80 }, { 4108, 75 }, { 4054, 70 }, { 4005, 65 },
	{ 3958, 60 }, { 3900, 55 }, { 3860, 50 }, { 3835, 45 },
	{ 3814, 40 }, { 3798, 35 }, { 3784, 30 }, { 3763, 25 },
	{ 3745, 20 }, { 3718, 15 }, { 3693, 10 }, { 3652, 5 },
	{ 2992, 0 },
};

int board_battery_soc(int mv)
{
	int i;

	if (mv >= board_ocv_table[0].mv)
		return 100;
	for (i = 0; i + 1 < (int)ARRAY_SIZE(board_ocv_table); i++) {
		int hi = board_ocv_table[i].mv;
		int lo = board_ocv_table[i + 1].mv;

		if (mv <= hi && mv >= lo) {
			int d = (mv - lo) * (board_ocv_table[i].pct -
					     board_ocv_table[i + 1].pct);

			return board_ocv_table[i + 1].pct + d / (hi - lo);
		}
	}
	return 0;
}

#define PL_RAM_LO		0x40000000ULL
#define PL_RAM_HI		0x140000000ULL
#define BOOT_TAG_BOOT_REASON	0x88610001
#define BOOT_TAG_BOOT_MODE	0x88610002
#define BOOT_REASON_USB		1
#define BOOT_MODE_KERNEL_CHARGE	8
#define BOOT_MODE_LOW_CHARGE	9
#define OFFLINE_BRIGHTNESS_PCT	20
#define UI_UPDATE_MS		2000

static bool pl_ram_ptr(u64 addr)
{
	return addr >= PL_RAM_LO && addr < PL_RAM_HI && !(addr & 3);
}

static u64 pl_find_tags(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		u64 v = mtk_boot_regs[i];
		u32 w0, tag;

		if (!pl_ram_ptr(v))
			continue;
		w0 = readl((void *)(uintptr_t)v);
		if (w0 < 2 || w0 > 0x4000)
			continue;
		tag = readl((void *)(uintptr_t)(v + 4));
		if ((tag & 0xffff0000u) == 0x88610000u)
			return v;
	}
	return 0;
}

u32 mt6765_pl_tag(u32 want)
{
	u64 tags = pl_find_tags();
	u32 off = 0;
	int i;

	if (!tags)
		return 0xffffffff;
	for (i = 0; i < 64; i++) {
		u32 size = readl((void *)(uintptr_t)(tags + off));
		u32 tag = readl((void *)(uintptr_t)(tags + off + 4));

		if (!size || size < 2 || size > 0x4000)
			break;
		if (tag == want)
			return readl((void *)(uintptr_t)(tags + off + 8));
		off += size * 4;
	}
	return 0xffffffff;
}

int mt6765_offline_charge_mode(void)
{
	u32 bm = mt6765_pl_tag(BOOT_TAG_BOOT_MODE);
	u32 br = mt6765_pl_tag(BOOT_TAG_BOOT_REASON);

	if (env_get("offline_charge_disable"))
		return 0;
	if (bm == BOOT_MODE_KERNEL_CHARGE || bm == BOOT_MODE_LOW_CHARGE)
		return 1;
	/*
	 * The preloader on this board does not pass boot_mode 8/9 when the
	 * phone is off and a charger is plugged: it reports a normal boot
	 * with boot_reason BR_USB.  Treat that as offline charging too
	 * (power key exits the charging loop and continues to normal boot).
	 */
	if (br == BOOT_REASON_USB && bm == 0)
		return 1;
	return 0;
}

/* ---- simple framebuffer UI ---- */

#define COL_BG		0x000000
#define COL_FG		0xffffff
#define COL_GREEN	0x00e000
#define COL_YELLOW	0xffc000
#define COL_RED		0xff2020

struct charge_fb {
	u32 *fb;
	int w;
	int h;
	int stride;
};

/* 5x7 font: 0-9, '%', '.', 'W'. */
static const u8 charge_font[13][7] = {
	{ 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e }, /* 0 */
	{ 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e }, /* 1 */
	{ 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f }, /* 2 */
	{ 0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e }, /* 3 */
	{ 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 }, /* 4 */
	{ 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e }, /* 5 */
	{ 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e }, /* 6 */
	{ 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 7 */
	{ 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e }, /* 8 */
	{ 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c }, /* 9 */
	{ 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 }, /* % */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c }, /* . */
	{ 0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11 }, /* W */
};

static void cf_rect(const struct charge_fb *c, int x0, int y0, int x1, int y1,
		    u32 col)
{
	int x, y;

	if (x0 < 0)
		x0 = 0;
	if (y0 < 0)
		y0 = 0;
	if (x1 > c->w)
		x1 = c->w;
	if (y1 > c->h)
		y1 = c->h;
	for (y = y0; y < y1; y++) {
		u32 *p = (u32 *)((u8 *)c->fb + (u32)y * c->stride);

		for (x = x0; x < x1; x++)
			p[x] = col;
	}
}

static void cf_glyph(const struct charge_fb *c, int x, int y, int gi, int s,
		     u32 col)
{
	int r, b;

	for (r = 0; r < 7; r++)
		for (b = 0; b < 5; b++)
			if (charge_font[gi][r] & (1 << (4 - b)))
				cf_rect(c, x + b * s, y + r * s,
					x + (b + 1) * s, y + (r + 1) * s, col);
}

static void cf_text(const struct charge_fb *c, int x, int y, const int *g,
		    int n, int s, u32 col)
{
	int i;

	for (i = 0; i < n; i++)
		cf_glyph(c, x + i * 6 * s, y, g[i], s, col);
}

static void charge_draw(struct udevice *vdev, int soc, int power_mw)
{
	struct video_priv *v = dev_get_uclass_priv(vdev);
	struct charge_fb c = { v->fb, v->xsize, v->ysize, v->line_length };
	int bw, bh, bx, by, fill, i, x, y;
	int pct_g[4], np = 0, pwr_g[6], nw = 0, s, tw;
	int tenths, ipart, tmp;
	u32 fcol;

	if (soc < 0)
		soc = 0;
	if (soc > 100)
		soc = 100;
	if (power_mw < 0)
		power_mw = 0;

	cf_rect(&c, 0, 0, c.w, c.h, COL_BG);

	bw = c.w * 45 / 100;
	if (bw < 140)
		bw = 140;
	bh = bw * 45 / 100;
	bx = (c.w - bw) / 2;
	by = c.h / 2 - bh;

	/* Battery outline, inner void and terminal nub. */
	cf_rect(&c, bx, by, bx + bw, by + bh, COL_FG);
	cf_rect(&c, bx + 8, by + 8, bx + bw - 8, by + bh - 8, COL_BG);
	cf_rect(&c, bx + bw, by + bh / 4, bx + bw + bw / 14,
		by + bh - bh / 4, COL_FG);

	fill = (bw - 20) * soc / 100;
	fcol = soc <= 10 ? COL_RED : soc <= 20 ? COL_YELLOW : COL_GREEN;
	if (fill > 0)
		cf_rect(&c, bx + 10, by + 10, bx + 10 + fill, by + bh - 10,
			fcol);

	/* Percentage digits. */
	if (soc >= 100) {
		pct_g[np++] = 1;
		pct_g[np++] = 0;
		pct_g[np++] = 0;
		pct_g[np++] = 10;
	} else if (soc >= 10) {
		pct_g[np++] = soc / 10;
		pct_g[np++] = soc % 10;
		pct_g[np++] = 10;
	} else {
		pct_g[np++] = soc;
		pct_g[np++] = 10;
	}
	s = 14;
	tw = np * 6 * s - s;
	x = (c.w - tw) / 2;
	y = by + bh + 36;
	cf_text(&c, x, y, pct_g, np, s, COL_FG);

	/* Charging power in watts, e.g. "4.8W". */
	tenths = (power_mw + 50) / 100;
	ipart = tenths / 10;
	if (ipart > 99)
		ipart = 99;
	if (ipart >= 10) {
		pwr_g[nw++] = ipart / 10;
		pwr_g[nw++] = ipart % 10;
	} else {
		pwr_g[nw++] = ipart;
	}
	pwr_g[nw++] = 11; /* . */
	pwr_g[nw++] = tenths % 10;
	pwr_g[nw++] = 12; /* W */
	(void)tmp;
	s = 8;
	tw = nw * 6 * s - s;
	x = (c.w - tw) / 2;
	y += 7 * 14 + 36;
	cf_text(&c, x, y, pwr_g, nw, s, COL_FG);

	flush_dcache_range((ulong)v->fb, (ulong)v->fb + v->fb_size);
	(void)i;
}

#define CHARGE_HIST_N		8
#define CHARGE_POLL_MS		250

void mt6765_offline_charge_run(int timeout_sec, int auto_mode)
{
	struct udevice *vdev = NULL, *pmic = NULL;
	int vbat = -1, soc = -1, power_mw = 0;
	int soc_hist[CHARGE_HIST_N] = { 0 };
	int pwr_hist[CHARGE_HIST_N] = { 0 };
	int hist_n = 0, hist_pos = 0, sum_soc = 0, sum_pwr = 0;
	int disp_soc = -1, disp_pwr_tenths = -1;
	int unplug = 0, poweroff_tried = 0;
	bool charging = false, vbus = false, pwr_seen = false;
	bool seen_vbus = false;
	ulong t0 = get_timer(0), last_draw = 0;

	if (uclass_get_device(UCLASS_VIDEO, 0, &vdev))
		vdev = NULL;
	uclass_get_device(UCLASS_PMIC, 0, &pmic);

	bq25890_offline_start();
	if (vdev && mt6765_panel_set_brightness_pct)
		mt6765_panel_set_brightness_pct(OFFLINE_BRIGHTNESS_PCT);

	for (;;) {
		if (!bq25890_offline_poll(&vbat, &soc, &power_mw,
					  &charging, &vbus)) {
			if (soc >= 0) {
				if (hist_n < CHARGE_HIST_N) {
					soc_hist[hist_pos] = soc;
					pwr_hist[hist_pos] = power_mw;
					sum_soc += soc;
					sum_pwr += power_mw;
					hist_n++;
				} else {
					sum_soc -= soc_hist[hist_pos];
					sum_pwr -= pwr_hist[hist_pos];
					soc_hist[hist_pos] = soc;
					pwr_hist[hist_pos] = power_mw;
					sum_soc += soc;
					sum_pwr += power_mw;
				}
				hist_pos = (hist_pos + 1) % CHARGE_HIST_N;
			}

			if (hist_n > 0 && vdev) {
				int avg_soc = sum_soc / hist_n;
				int avg_pwr = sum_pwr / hist_n;
				int pwr_tenths = (avg_pwr + 50) / 100;
				ulong now = get_timer(0);

				if (disp_soc < 0 ||
				    (now - last_draw >= UI_UPDATE_MS &&
				     (avg_soc != disp_soc ||
				      pwr_tenths != disp_pwr_tenths))) {
					charge_draw(vdev, avg_soc, avg_pwr);
					disp_soc = avg_soc;
					disp_pwr_tenths = pwr_tenths;
					last_draw = now;
				}
			}

			if (vbus)
				seen_vbus = true;
			if (!vbus) {
				if (auto_mode && seen_vbus && !poweroff_tried &&
				    ++unplug >= 5) {
					poweroff_tried = 1;
					printf("offline: charger removed, powering off\n");
					mtk_pm_poweroff();
				}
			} else {
				unplug = 0;
				poweroff_tried = 0;
			}
		}

		if (pmic) {
			int ts = pmic_reg_read(pmic, MT6357_TOPSTATUS);
			bool pressed = ts >= 0 &&
				       !(ts & MT6357_TOPSTATUS_PWRKEY_MASK);

			if (pressed) {
				pwr_seen = true;
			} else if (pwr_seen) {
				printf("offline: power key, continue boot\n");
				break;
			}
		}

		if (timeout_sec > 0 &&
		    get_timer(t0) >= (ulong)timeout_sec * 1000)
			break;
		/* False BR_USB trigger without a real charger: don't hang. */
		if (auto_mode && !seen_vbus && get_timer(t0) >= 5000)
			break;
		mdelay(CHARGE_POLL_MS);
	}

	if (vdev && mt6765_panel_set_brightness_pct)
		mt6765_panel_set_brightness_pct(100);
}

static int do_offline_charge(struct cmd_tbl *cmdtp, int flag, int argc,
			     char *const argv[])
{
	int secs = 0;

	if (argc > 1)
		secs = simple_strtoul(argv[1], NULL, 0);
	printf("offline_charge: boot_mode=%u boot_reason=%u (power key exits)\n",
	       mt6765_pl_tag(BOOT_TAG_BOOT_MODE),
	       mt6765_pl_tag(BOOT_TAG_BOOT_REASON));
	mt6765_offline_charge_run(secs, 0);
	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(
	offline_charge, 2, 0, do_offline_charge,
	"offline charging screen (BQ25890 + battery UI)",
	"[timeout_sec] - enter charging UI, power key exits"
);
