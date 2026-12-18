// SPDX-License-Identifier: GPL-2.0+
/*
 * Minimal TI BQ25890 charger / OTG boost control (I2C 0x6a).
 */
#include <command.h>
#include <dm.h>
#include <i2c.h>
#include <linux/bitops.h>
#include <linux/string.h>

#define BQ25890_I2C_BUS		CONFIG_BQ25890_I2C_BUS
#define BQ25890_I2C_ADDR	CONFIG_BQ25890_I2C_ADDR
#define BQ25890_REG_CHG_CFG	0x03
#define BQ25890_REG_CFG07	0x07
#define BQ25890_WD_MASK		0x30
#define BQ25890_REG_STATUS	0x0b
#define BQ25890_REG_FAULT	0x0c
#define BQ25890_REG_BOOST	0x0a
#define BQ25890_REG_ID		0x14
#define BQ25890_OTG_CFG		BIT(5)
#define BQ25890_BOOSTV_SHIFT	4
#define BQ25890_BOOSTV_MASK	0xf0
#define BQ25890_BOOSTI_MASK	0x07

static const char * const bq_vbus_names[] = {
	"none", "SDP", "CDP", "DCP", "HVDCP", "unknown", "non-std", "OTG",
};
static const char * const bq_chg_names[] = {
	"not-charging", "precharge", "fast-charge", "done",
};

static int bq25890_open(struct udevice **devp)
{
	struct udevice *dev;
	int ret;

	ret = i2c_get_chip_for_busnum(BQ25890_I2C_BUS, BQ25890_I2C_ADDR, 1,
				      &dev);
	if (ret) {
		printf("bq25890: probe failed at 0x%02x on i2c bus %d (%d)\n",
		       BQ25890_I2C_ADDR, BQ25890_I2C_BUS, ret);
		return ret;
	}
	*devp = dev;
	return 0;
}

static int bq25890_status(struct udevice *dev)
{
	int id = dm_i2c_reg_read(dev, BQ25890_REG_ID);
	int st = dm_i2c_reg_read(dev, BQ25890_REG_STATUS);
	int cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	int flt = dm_i2c_reg_read(dev, BQ25890_REG_FAULT);
	int boost = dm_i2c_reg_read(dev, BQ25890_REG_BOOST);

	if (id < 0 || st < 0 || cfg < 0)
		return CMD_RET_FAILURE;

	printf("bq25890: id=0x%02x pn=%d rev=%d\n", id, (id >> 3) & 0x7,
	       id & 0x3);
	printf("  REG0B=0x%02x vbus=%s(%d) chrg=%s(%d) pg=%d\n", st,
	       bq_vbus_names[(st >> 5) & 0x7], (st >> 5) & 0x7,
	       bq_chg_names[(st >> 3) & 0x3], (st >> 3) & 0x3,
	       (st >> 2) & 0x1);
	printf("  REG03=0x%02x OTG_CFG=%d CHG_CFG=%d\n", cfg,
	       !!(cfg & BQ25890_OTG_CFG), !!(cfg & BIT(4)));
	if (boost >= 0)
		printf("  REG0A=0x%02x BOOSTV=%dmV BOOSTI=%d\n", boost,
		       3900 + ((boost >> BQ25890_BOOSTV_SHIFT) & 0xf) * 64,
		       (boost & BQ25890_BOOSTI_MASK) ? 500 :
		       (boost & BQ25890_BOOSTI_MASK) * 250);
	if (flt > 0)
		printf("  REG0C=0x%02x FAULT\n", flt);
	return CMD_RET_SUCCESS;
}

static int bq25890_set_otg(struct udevice *dev, bool on)
{
	int cfg, ret, rb;

	cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	if (cfg < 0)
		return CMD_RET_FAILURE;
	if (on) {
		int r7 = dm_i2c_reg_read(dev, BQ25890_REG_CFG07);

		/* Disable the I2C watchdog, otherwise OTG is cleared on expiry */
		if (r7 >= 0)
			dm_i2c_reg_write(dev, BQ25890_REG_CFG07,
					 r7 & ~BQ25890_WD_MASK);
	}
	cfg = on ? (cfg | BQ25890_OTG_CFG) : (cfg & ~BQ25890_OTG_CFG);
	ret = dm_i2c_reg_write(dev, BQ25890_REG_CHG_CFG, cfg);
	if (ret) {
		printf("bq25890: write REG03 failed (%d)\n", ret);
		return CMD_RET_FAILURE;
	}
	rb = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	printf("bq25890: OTG %s (REG03 0x%02x -> 0x%02x, readback 0x%02x)\n",
	       on ? "on" : "off", cfg ^ (on ? BQ25890_OTG_CFG : 0), cfg, rb);
	return (rb >= 0 && !!(rb & BQ25890_OTG_CFG) == on) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int do_bq25890(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	struct udevice *dev;
	int ret;

	if (argc >= 2 && !strcmp(argv[1], "otg")) {
		if (argc < 3)
			return CMD_RET_USAGE;
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		if (!strcmp(argv[2], "on") || !strcmp(argv[2], "1"))
			return bq25890_set_otg(dev, true);
		if (!strcmp(argv[2], "off") || !strcmp(argv[2], "0"))
			return bq25890_set_otg(dev, false);
		return CMD_RET_USAGE;
	}
	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "status"))) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_status(dev);
	}
	ret = CMD_RET_USAGE;
	return ret;
}

U_BOOT_CMD(
	bq25890, 3, 0, do_bq25890,
	"TI BQ25890 charger status / OTG 5V boost control",
	"status\n"
	"bq25890 otg on|off\n"
	"    - show VBUS/charge status, or toggle OTG_CFG (REG0x03 bit5)"
);
