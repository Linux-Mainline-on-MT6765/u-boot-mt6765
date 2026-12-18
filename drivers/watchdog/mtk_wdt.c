// SPDX-License-Identifier: GPL-2.0
/*
 * Watchdog driver for MediaTek SoCs
 *
 * Copyright (C) 2018 MediaTek Inc.
 * Author: Ryder Lee <ryder.lee@mediatek.com>
 */

#include <dm.h>
#include <wdt.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>

#define MTK_WDT_MODE			0x00
#define MTK_WDT_LENGTH			0x04
#define MTK_WDT_RESTART			0x08
#define MTK_WDT_STATUS			0x0c
#define MTK_WDT_INTERVAL		0x10
#define MTK_WDT_SWRST			0x14
#define MTK_WDT_SWSYSRST		0x18
#define MTK_WDT_REQ_MODE		0x30
#define MTK_WDT_DEBUG_CTL		0x40

#define WDT_MODE_KEY			(0x22 << 24)
#define WDT_MODE_EN			BIT(0)
#define WDT_MODE_EXTPOL			BIT(1)
#define WDT_MODE_EXRST_EN		BIT(2)
#define WDT_MODE_IRQ_EN			BIT(3)
#define WDT_MODE_AUTO_START		BIT(4)
#define WDT_MODE_IRQ_LEVEL_EN		BIT(5)
#define WDT_MODE_DUAL_EN		BIT(6)
#define WDT_MODE_CNT_SEL		BIT(8)

#define WDT_LENGTH_KEY			0x8
#define WDT_LENGTH_TIMEOUT(n)		((n) << 5)

#define WDT_RESTART_KEY			0x1971
#define WDT_SWRST_KEY			0x1209

/*
 * 32.768 kHz watchdog clock: one LENGTH count is 512 ticks (15.625 ms),
 * i.e. LENGTH value = seconds << 6. The field holds up to 31 seconds.
 */
#define MTK_WDT_MAX_TIMEOUT_MS		31000

struct mtk_wdt_priv {
	void __iomem *base;
	bool disable_extrst;
};

static int mtk_wdt_reset(struct udevice *dev)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);

	/* Reload watchdog duration */
	writel(WDT_RESTART_KEY, priv->base + MTK_WDT_RESTART);

	return 0;
}

static int mtk_wdt_stop(struct udevice *dev)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);

	clrsetbits_le32(priv->base + MTK_WDT_MODE,
			WDT_MODE_EN | WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN,
			WDT_MODE_KEY);

	return 0;
}

static int mtk_wdt_expire_now(struct udevice *dev, ulong flags)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);

	/* Enable reset output in case only IRQ/dual mode was configured */
	clrsetbits_le32(priv->base + MTK_WDT_MODE,
			WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN,
			WDT_MODE_KEY | WDT_MODE_EN | WDT_MODE_EXRST_EN);

	writel(WDT_RESTART_KEY, priv->base + MTK_WDT_RESTART);

	/* Same sequence as the Linux restart handler */
	for (;;) {
		writel(WDT_SWRST_KEY, priv->base + MTK_WDT_SWRST);
		mdelay(5);
	}

	return 0;
}

static void mtk_wdt_set_timeout(struct udevice *dev, u64 timeout_ms)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);
	u64 timeout_us;
	u32 timeout_cc;

	if (timeout_ms > MTK_WDT_MAX_TIMEOUT_MS)
		timeout_ms = MTK_WDT_MAX_TIMEOUT_MS;
	if (timeout_ms == 0)
		timeout_ms = 1;

	/* Round up to 15.625 ms (512 ticks of 32.768 kHz) counts */
	timeout_us = timeout_ms * 1000;
	timeout_cc = (15624 + timeout_us) / 15625;
	if (timeout_cc == 0)
		timeout_cc = 1;

	writel(WDT_LENGTH_TIMEOUT(timeout_cc) | WDT_LENGTH_KEY,
	       priv->base + MTK_WDT_LENGTH);
}

static int mtk_wdt_start(struct udevice *dev, u64 timeout_ms, ulong flags)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);
	u32 mode;

	mtk_wdt_set_timeout(dev, timeout_ms);

	mtk_wdt_reset(dev);

	/* Match Linux mtk_wdt_start(): reset output, no IRQ/bark phase */
	mode = WDT_MODE_KEY | WDT_MODE_EN;
	if (!priv->disable_extrst)
		mode |= WDT_MODE_EXRST_EN;
	clrsetbits_le32(priv->base + MTK_WDT_MODE,
			WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN | WDT_MODE_EXTPOL,
			mode);

	return 0;
}

static int mtk_wdt_probe(struct udevice *dev)
{
	struct mtk_wdt_priv *priv = dev_get_priv(dev);

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -ENOENT;

	priv->disable_extrst = dev_read_bool(dev, "mediatek,disable-extrst");

	/* Clear pending IRQ/status bits and stop the watchdog initially */
	clrsetbits_le32(priv->base + MTK_WDT_MODE,
			WDT_MODE_IRQ_EN | WDT_MODE_EXTPOL, WDT_MODE_KEY);
	mtk_wdt_stop(dev);

	return 0;
}

static const struct wdt_ops mtk_wdt_ops = {
	.start = mtk_wdt_start,
	.reset = mtk_wdt_reset,
	.stop = mtk_wdt_stop,
	.expire_now = mtk_wdt_expire_now,
};

static const struct udevice_id mtk_wdt_ids[] = {
	{ .compatible = "mediatek,wdt" },
	{ .compatible = "mediatek,mt6589-wdt" },
	{ .compatible = "mediatek,mt6765-wdt" },
	{ .compatible = "mediatek,mt7986-wdt" },
	{ .compatible = "mediatek,mt8188-wdt" },
	{ .compatible = "mediatek,mt8195-wdt" },
	{ }
};

U_BOOT_DRIVER(mtk_wdt) = {
	.name = "mtk_wdt",
	.id = UCLASS_WDT,
	.of_match = mtk_wdt_ids,
	.priv_auto = sizeof(struct mtk_wdt_priv),
	.probe = mtk_wdt_probe,
	.ops = &mtk_wdt_ops,
	.flags = DM_FLAG_PRE_RELOC,
};
