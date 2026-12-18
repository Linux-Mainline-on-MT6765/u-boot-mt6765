// SPDX-License-Identifier: GPL-2.0+
/*
 * MediaTek MT6357 PMIC RTC driver (accessed over the pwrap PMIC uclass)
 */

#include <dm.h>
#include <rtc.h>
#include <power/pmic.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/errno.h>

#define MT6357_RTC_BBPU		0x0588
#define MT6357_RTC_WRTGR	0x05c2
#define MT6357_RTC_TC_SEC	0x0592
#define MT6357_RTC_REG_STEP	2

#define RTC_BBPU_KEY		0x4300
#define RTC_BBPU_CBUSY		BIT(6)

#define MT6357_RTC_MIN_YEAR	1968
#define MT6357_RTC_MAX_YEAR	2095
#define MT6357_RTC_OFFSET_COUNT	7

struct mt6357_rtc_priv {
	struct udevice *pmic;
};

static int mt6357_rtc_write_trigger(struct udevice *pmic)
{
	int i, ret;

	ret = pmic_reg_write(pmic, MT6357_RTC_WRTGR, 1);
	if (ret)
		return ret;

	for (i = 0; i < 20000; i++) {
		ret = pmic_reg_read(pmic, MT6357_RTC_BBPU);
		if (ret < 0)
			return ret;
		if (!(ret & RTC_BBPU_CBUSY))
			return 0;
		udelay(10);
	}

	return -ETIMEDOUT;
}

static int mt6357_rtc_get(struct udevice *dev, struct rtc_time *tm)
{
	struct mt6357_rtc_priv *priv = dev_get_priv(dev);
	u16 data[MT6357_RTC_OFFSET_COUNT];
	int i, sec, sec2, ret;

	do {
		for (i = 0; i < MT6357_RTC_OFFSET_COUNT; i++) {
			ret = pmic_reg_read(priv->pmic,
					    MT6357_RTC_TC_SEC + i * MT6357_RTC_REG_STEP);
			if (ret < 0)
				return ret;
			data[i] = ret;
		}
		sec = data[0] & 0x7f;
		ret = pmic_reg_read(priv->pmic, MT6357_RTC_TC_SEC);
		if (ret < 0)
			return ret;
		sec2 = ret & 0x7f;
	} while (sec2 < sec);

	tm->tm_sec = sec;
	tm->tm_min = data[1] & 0x7f;
	tm->tm_hour = data[2] & 0x3f;
	tm->tm_mday = data[3] & 0x3f;
	tm->tm_wday = (data[4] & 0x7) - 1;
	tm->tm_mon = data[5] & 0x0f;
	tm->tm_year = (data[6] & 0x7f) + MT6357_RTC_MIN_YEAR;
	tm->tm_yday = 0;
	tm->tm_isdst = 0;

	return 0;
}

static int mt6357_rtc_set(struct udevice *dev, const struct rtc_time *tm)
{
	struct mt6357_rtc_priv *priv = dev_get_priv(dev);
	u16 data[MT6357_RTC_OFFSET_COUNT];
	int i, bbpu, ret;

	if (tm->tm_year < MT6357_RTC_MIN_YEAR ||
	    tm->tm_year > MT6357_RTC_MAX_YEAR)
		return -EINVAL;

	data[0] = tm->tm_sec;
	data[1] = tm->tm_min;
	data[2] = tm->tm_hour;
	data[3] = tm->tm_mday;
	data[4] = tm->tm_wday + 1;
	data[5] = tm->tm_mon;
	data[6] = tm->tm_year - MT6357_RTC_MIN_YEAR;

	/* Match LK: make sure the RTC BBPU holds the 0x43 key before writing */
	bbpu = pmic_reg_read(priv->pmic, MT6357_RTC_BBPU);
	if (bbpu < 0)
		return bbpu;
	if ((bbpu & 0xff00) != RTC_BBPU_KEY) {
		ret = pmic_reg_write(priv->pmic, MT6357_RTC_BBPU,
				     (bbpu & 0x3f) | RTC_BBPU_KEY);
		if (ret)
			return ret;
	}

	for (i = 0; i < MT6357_RTC_OFFSET_COUNT; i++) {
		ret = pmic_reg_write(priv->pmic,
				     MT6357_RTC_TC_SEC + i * MT6357_RTC_REG_STEP,
				     data[i]);
		if (ret)
			return ret;
	}

	return mt6357_rtc_write_trigger(priv->pmic);
}

static int mt6357_rtc_probe(struct udevice *dev)
{
	struct mt6357_rtc_priv *priv = dev_get_priv(dev);
	int ret;

	ret = uclass_get_device(UCLASS_PMIC, 0, &priv->pmic);
	if (ret) {
		printf("mt6357_rtc: no PMIC device (%d)\n", ret);
		return ret;
	}

	return 0;
}

static const struct rtc_ops mt6357_rtc_ops = {
	.get = mt6357_rtc_get,
	.set = mt6357_rtc_set,
};

static const struct udevice_id mt6357_rtc_ids[] = {
	{ .compatible = "mediatek,mt6357-rtc" },
	{ }
};

U_BOOT_DRIVER(mt6357_rtc) = {
	.name = "mt6357_rtc",
	.id = UCLASS_RTC,
	.of_match = mt6357_rtc_ids,
	.ops = &mt6357_rtc_ops,
	.probe = mt6357_rtc_probe,
	.priv_auto = sizeof(struct mt6357_rtc_priv),
};
