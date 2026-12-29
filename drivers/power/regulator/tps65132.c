// SPDX-License-Identifier: GPL-2.0+
/*
 * TI TPS65132 LCD bias regulator (U-Boot, minimal).
 */

#include <dm.h>
#include <dm/device_compat.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <dm/ofnode.h>
#include <errno.h>
#include <asm/gpio.h>
#include <i2c.h>
#include <linux/bitops.h>
#include <power/regulator.h>
#include <string.h>

#define TPS65132_REG_VPOS	0x00
#define TPS65132_REG_VNEG	0x01
#define TPS65132_VOUT_MASK	0x1f
#define TPS65132_VOUT_MIN_UV	4000000
#define TPS65132_VOUT_STEP_UV	100000
#define TPS65132_VOUT_N		21

struct tps65132_priv {
	struct gpio_desc en_pos;
	struct gpio_desc en_neg;
};

static bool tps65132_is_neg(struct udevice *dev)
{
	const char *name = ofnode_get_name(dev_ofnode(dev));

	return name && (strstr(name, "outn") || strstr(name, "neg"));
}

static int tps65132_reg_get_value(struct udevice *dev)
{
	uint reg = tps65132_is_neg(dev) ? TPS65132_REG_VNEG : TPS65132_REG_VPOS;
	int sel = dm_i2c_reg_read(dev->parent, reg);

	if (sel < 0)
		return sel;
	return TPS65132_VOUT_MIN_UV + (sel & TPS65132_VOUT_MASK) * TPS65132_VOUT_STEP_UV;
}

static int tps65132_reg_set_value(struct udevice *dev, int uv)
{
	uint reg = tps65132_is_neg(dev) ? TPS65132_REG_VNEG : TPS65132_REG_VPOS;
	int sel;

	if (uv < TPS65132_VOUT_MIN_UV)
		return -EINVAL;
	sel = (uv - TPS65132_VOUT_MIN_UV) / TPS65132_VOUT_STEP_UV;
	if (sel >= TPS65132_VOUT_N)
		return -EINVAL;
	return dm_i2c_reg_clrset(dev->parent, reg, TPS65132_VOUT_MASK, sel);
}

static int tps65132_reg_set_enable(struct udevice *dev, bool enable)
{
	struct tps65132_priv *priv = dev_get_priv(dev->parent);
	struct gpio_desc *gpio = tps65132_is_neg(dev) ? &priv->en_neg : &priv->en_pos;
	int ret;

	if (dm_gpio_is_valid(gpio)) {
		ret = dm_gpio_set_value(gpio, enable);
		if (ret)
			return ret;
	}

	/* Also ensure voltage is programmed when enabling. */
	if (enable) {
		struct dm_regulator_uclass_plat *uc = dev_get_uclass_plat(dev);
		int uv = uc->max_uV ? uc->max_uV : 5900000;

		tps65132_reg_set_value(dev, uv);
	}
	return 0;
}

static int tps65132_reg_get_enable(struct udevice *dev)
{
	struct tps65132_priv *priv = dev_get_priv(dev->parent);
	struct gpio_desc *gpio = tps65132_is_neg(dev) ? &priv->en_neg : &priv->en_pos;

	if (dm_gpio_is_valid(gpio))
		return dm_gpio_get_value(gpio);
	return -ENOSYS;
}

static const struct dm_regulator_ops tps65132_reg_ops = {
	.get_value	= tps65132_reg_get_value,
	.set_value	= tps65132_reg_set_value,
	.get_enable	= tps65132_reg_get_enable,
	.set_enable	= tps65132_reg_set_enable,
};

static int tps65132_probe(struct udevice *dev)
{
	struct tps65132_priv *priv = dev_get_priv(dev);
	ofnode child;
	int ret;

	ofnode_for_each_subnode(child, dev_ofnode(dev)) {
		const char *name = ofnode_get_name(child);
		struct gpio_desc *desc = NULL;

		if (!name)
			continue;
		if (strstr(name, "outp") || strstr(name, "pos"))
			desc = &priv->en_pos;
		else if (strstr(name, "outn") || strstr(name, "neg"))
			desc = &priv->en_neg;
		if (!desc)
			continue;
		ret = gpio_request_by_name_nodev(child, "enable-gpios", 0, desc,
						 GPIOD_IS_OUT | GPIOD_IS_OUT_ACTIVE);
		if (ret)
			dev_dbg(dev, "no enable-gpio for %s (%d)\n", name, ret);
	}

	/* Program default 5.9V. */
	dm_i2c_reg_write(dev, TPS65132_REG_VPOS, 0x13);
	dm_i2c_reg_write(dev, TPS65132_REG_VNEG, 0x13);

	dev_info(dev, "TPS65132 ready (pos gpio=%d neg gpio=%d)\n",
		 dm_gpio_is_valid(&priv->en_pos) ? dm_gpio_get_value(&priv->en_pos) : -1,
		 dm_gpio_is_valid(&priv->en_neg) ? dm_gpio_get_value(&priv->en_neg) : -1);
	return 0;
}

static int tps65132_bind(struct udevice *dev)
{
	ofnode child;
	int ret;

	ofnode_for_each_subnode(child, dev_ofnode(dev)) {
		const char *name = ofnode_get_name(child);
		struct driver *drv = DM_DRIVER_GET(tps65132_reg);
		struct udevice *child_dev;

		if (!name)
			continue;
		ret = device_bind_with_driver_data(dev, drv, name, 0, child,
						   &child_dev);
		if (ret)
			return ret;
	}
	return 0;
}

static const struct udevice_id tps65132_ids[] = {
	{ .compatible = "ti,tps65132" },
	{ }
};

U_BOOT_DRIVER(tps65132) = {
	.name		= "tps65132",
	.id		= UCLASS_I2C_GENERIC,
	.of_match	= tps65132_ids,
	.bind		= tps65132_bind,
	.probe		= tps65132_probe,
	.priv_auto	= sizeof(struct tps65132_priv),
};

U_BOOT_DRIVER(tps65132_reg) = {
	.name	= "tps65132-reg",
	.id	= UCLASS_REGULATOR,
	.ops	= &tps65132_reg_ops,
};
