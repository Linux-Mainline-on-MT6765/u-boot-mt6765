// SPDX-License-Identifier: GPL-2.0+
/*
 * TI BQ25890 charger control and battery status.
 */
#include <command.h>
#include <dm.h>
#include <dm/ofnode.h>
#include <i2c.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <power/bq25890.h>
#include <vsprintf.h>
#if CONFIG_IS_ENABLED(DM_PMIC)
#include <power/pmic.h>
#endif

#define BQ25890_I2C_BUS		CONFIG_BQ25890_I2C_BUS
#define BQ25890_I2C_ADDR	CONFIG_BQ25890_I2C_ADDR
#define BQ25890_REG_INLIM	0x00
#define BQ25890_REG_ADC_CFG	0x02
#define BQ25890_REG_CHG_CFG	0x03
#define BQ25890_REG_ICHG	0x04
#define BQ25890_REG_PRECHG	0x05
#define BQ25890_REG_VREG	0x06
#define BQ25890_REG_CFG07	0x07
#define BQ25890_REG_BOOST	0x0a
#define BQ25890_REG_STATUS	0x0b
#define BQ25890_REG_FAULT	0x0c
#define BQ25890_REG_THERM	0x0e
#define BQ25890_REG_SYSV	0x0f
#define BQ25890_REG_VBUS	0x11
#define BQ25890_REG_ICHGR	0x12
#define BQ25890_REG_LIMSTAT	0x13
#define BQ25890_REG_ID		0x14
#define BQ25890_WD_MASK		0x30
#define BQ25890_OTG_CFG		BIT(5)
#define BQ25890_CHG_CFG		BIT(4)

/* Safe charging limits, overridable from the charger's DT node. */
static int bq25890_dt_get(const char *prop, int def)
{
	ofnode node = ofnode_by_compatible(ofnode_null(), "ti,bq25890");

	return ofnode_valid(node) ? ofnode_read_u32_default(node, prop, def) :
				    def;
}

static int bq25890_safe_iinlim(void)
{
	return bq25890_dt_get("ti,input-current-limit-ma", 2000);
}

static int bq25890_safe_ichg(void)
{
	return bq25890_dt_get("ti,charge-current-ma", 2048);
}

static int bq25890_safe_vreg(void)
{
	return bq25890_dt_get("ti,charge-voltage-mv", 4208);
}

static const char * const bq_vbus_names[] = {
	"none", "SDP", "CDP", "DCP", "HVDCP", "unknown", "non-std", "OTG",
};
static const char * const bq_chg_names[] = {
	"not-charging", "precharge", "fast-charge", "done",
};
static const u16 bq_boosti_ma[] = {
	500, 700, 1100, 1300, 1600, 1800, 2100, 2400,
};

/*
 * Board hook converting battery voltage to state of charge.  The default
 * weak implementation reports "not available" (-1).
 */
__weak int board_battery_soc(int mv)
{
	return -1;
}

static int bq_ocv_to_soc(int mv)
{
	return board_battery_soc(mv);
}

static void bq25890_wd_disable(struct udevice *dev)
{
	int r7 = dm_i2c_reg_read(dev, BQ25890_REG_CFG07);

	/* Keep the I2C watchdog off, otherwise OTG/charging state is cleared */
	if (r7 >= 0 && (r7 & BQ25890_WD_MASK))
		dm_i2c_reg_write(dev, BQ25890_REG_CFG07,
				 r7 & ~BQ25890_WD_MASK);
}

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
	bq25890_wd_disable(dev);
	*devp = dev;
	return 0;
}

static void bq25890_show_fault(int flt)
{
	if (flt < 0)
		return;
	printf("  REG0C=0x%02x fault:", flt);
	if (!flt) {
		printf(" none\n");
		return;
	}
	if (flt & BIT(7))
		printf(" watchdog");
	if (flt & BIT(6))
		printf(" boost");
	if ((flt >> 4) & 0x3)
		printf(" chg=%d", (flt >> 4) & 0x3);
	if (flt & BIT(3))
		printf(" bat");
	if (flt & 0x7)
		printf(" ntc=%d", flt & 0x7);
	printf("\n");
}

static int bq25890_adc_ready(struct udevice *dev)
{
	int reg2 = dm_i2c_reg_read(dev, BQ25890_REG_ADC_CFG);

	/* Enable continuous conversions and kick a one-shot conversion so
	 * the ADC result registers are fresh in both online and idle states.
	 */
	if (reg2 >= 0) {
		if (!(reg2 & BIT(6)))
			reg2 = dm_i2c_reg_write(dev, BQ25890_REG_ADC_CFG,
						reg2 | BIT(6)) ? reg2 : (reg2 | BIT(6));
		dm_i2c_reg_write(dev, BQ25890_REG_ADC_CFG,
				 reg2 | BIT(6) | BIT(7));
		mdelay(15);
	}
	return reg2;
}

static int bq25890_status(struct udevice *dev)
{
	int id = dm_i2c_reg_read(dev, BQ25890_REG_ID);
	int st = dm_i2c_reg_read(dev, BQ25890_REG_STATUS);
	int cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	int flt = dm_i2c_reg_read(dev, BQ25890_REG_FAULT);
	int boost = dm_i2c_reg_read(dev, BQ25890_REG_BOOST);
	int reg00 = dm_i2c_reg_read(dev, BQ25890_REG_INLIM);
	int reg04 = dm_i2c_reg_read(dev, BQ25890_REG_ICHG);
	int reg05 = dm_i2c_reg_read(dev, BQ25890_REG_PRECHG);
	int reg06 = dm_i2c_reg_read(dev, BQ25890_REG_VREG);
	int reg07 = dm_i2c_reg_read(dev, BQ25890_REG_CFG07);
	int reg13 = dm_i2c_reg_read(dev, BQ25890_REG_LIMSTAT);
	int reg0e, reg0f, reg11, reg12, reg2;

	if (id < 0 || st < 0 || cfg < 0)
		return CMD_RET_FAILURE;

	reg2 = bq25890_adc_ready(dev);
	reg0e = dm_i2c_reg_read(dev, BQ25890_REG_THERM);
	reg0f = dm_i2c_reg_read(dev, BQ25890_REG_SYSV);
	reg11 = dm_i2c_reg_read(dev, BQ25890_REG_VBUS);
	reg12 = dm_i2c_reg_read(dev, BQ25890_REG_ICHGR);

	printf("bq25890: id=0x%02x pn=%d rev=%d\n", id, (id >> 3) & 0x7,
	       id & 0x3);
	if (reg0e >= 0 && reg0f >= 0 && reg11 >= 0 && reg12 >= 0)
		printf("  VBAT=%dmV VSYS=%dmV VBUS=%dmV(VBUS_GD=%d) ICHG=%dmA\n",
		       2304 + (reg0e & 0x7f) * 20,
		       2304 + (reg0f & 0x7f) * 20,
		       2600 + (reg11 & 0x7f) * 100, !!(reg11 & BIT(7)),
		       (reg12 & 0x7f) * 50);
	printf("  REG0B=0x%02x vbus=%s(%d) chrg=%s(%d) pg=%d vsys_stat=%d\n",
	       st, bq_vbus_names[(st >> 5) & 0x7], (st >> 5) & 0x7,
	       bq_chg_names[(st >> 3) & 0x3], (st >> 3) & 0x3,
	       (st >> 2) & 0x1, st & 0x1);
	printf("  REG03=0x%02x CHG_EN=%d OTG_CFG=%d SYSVMIN=%dmV\n", cfg,
	       !!(cfg & BQ25890_CHG_CFG), !!(cfg & BQ25890_OTG_CFG),
	       3000 + ((cfg >> 1) & 0x7) * 100);
	if (reg00 >= 0 && reg04 >= 0 && reg05 >= 0 && reg06 >= 0)
		printf("  limits: IINLIM=%dmA ICHG=%dmA VREG=%dmV IPRECHG=%dmA ITERM=%dmA\n",
		       100 + (reg00 & 0x3f) * 50, (reg04 & 0x7f) * 64,
		       3840 + ((reg06 >> 2) & 0x3f) * 16,
		       64 + ((reg05 >> 4) & 0xf) * 64,
		       64 + (reg05 & 0xf) * 64);
	if (reg2 >= 0)
		printf("  REG02=0x%02x ADC_CONT=%d AUTO_DPDM=%d ICO_EN=%d\n",
		       reg2, !!(reg2 & BIT(6)), !!(reg2 & BIT(0)),
		       !!(reg2 & BIT(4)));
	if (reg07 >= 0)
		printf("  REG07=0x%02x WD=%d (0=off)\n", reg07,
		       (reg07 >> 4) & 0x3);
	if (reg13 >= 0)
		printf("  REG13=0x%02x IDPM_LIM=%dmA VDPM=%d IDPM=%d\n", reg13,
		       100 + (reg13 & 0x3f) * 50, !!(reg13 & BIT(7)),
		       !!(reg13 & BIT(6)));
	if (boost >= 0)
		printf("  REG0A=0x%02x BOOSTV=%dmV BOOSTI=%dmA\n", boost,
		       4550 + ((boost >> 4) & 0xf) * 64,
		       bq_boosti_ma[boost & 0x7]);
	bq25890_show_fault(flt);
	return CMD_RET_SUCCESS;
}

#if CONFIG_IS_ENABLED(DM_PMIC)
/* MT6357 AUXADC BATADC (channel 0): RQST0 0x110e bit0, ADC0 0x1088. */
static int mt6357_bat_mv(int *mv, int *raw_out)
{
	struct udevice *pmic;
	int val = 0, ret, i;

	ret = uclass_get_device(UCLASS_PMIC, 0, &pmic);
	if (ret)
		return ret;
	ret = pmic_reg_write(pmic, 0x110e, BIT(0));
	if (ret)
		return ret;
	mdelay(2); /* 128 samples * 10 us */
	ret = -ETIMEDOUT;
	for (i = 0; i < 50; i++) {
		val = pmic_reg_read(pmic, 0x1088);
		if (val < 0) {
			ret = val;
			break;
		}
		if (val & BIT(15)) {
			ret = 0;
			break;
		}
		mdelay(1);
	}
	pmic_reg_write(pmic, 0x110e, 0);
	if (ret)
		return ret;
	/* MT6357: r_ratio 3/1, vref 1800 mV, 15-bit ADC (same as kernel) */
	*mv = ((val & 0x7fff) * 5400) / 32768;
	if (raw_out)
		*raw_out = val & 0x7fff;
	return 0;
}

/*
 * MT6357 FGADC: current registers CUR_CON0 0x0d8a / CUR_CON3 0x0d90
 * signed 16-bit, 314.331 uA/LSB (10 mOhm shunt), positive = charging
 * (same as kernel mt6357-battery.c).  Coulomb counter: CAR_CON0 0x0d12
 * / CAR_CON1 0x0d14, 20-bit signed + sign bit, 11.176 uAh/LSB.
 */
struct mt6357_fg_info {
	int cur0_raw;
	int cur3_raw;
	int ma0;
	int ma3;
	int car0;
	int car1;
	int car_mah;
};

static int mt6357_fg_read(struct mt6357_fg_info *fg)
{
	struct udevice *pmic;
	int con0, con1, v0, v3, c0, c1, ret;
	s64 raw20, car_raw;

	ret = uclass_get_device(UCLASS_PMIC, 0, &pmic);
	if (ret)
		return ret;
	pmic_reg_write(pmic, 0x0c1e, BIT(0) | BIT(4));
	pmic_reg_write(pmic, 0x0c10, BIT(2) | BIT(3) | BIT(4));
	con0 = pmic_reg_read(pmic, 0x0d08);
	if (con0 < 0)
		return con0;
	if (!(con0 & BIT(0))) {
		pmic_reg_write(pmic, 0x0d08, con0 | BIT(0));
		con1 = pmic_reg_read(pmic, 0x0d0a);
		if (con1 >= 0) {
			pmic_reg_write(pmic, 0x0d0a, con1 | BIT(9) | BIT(10));
			mdelay(1);
			pmic_reg_write(pmic, 0x0d0a, con1 & ~(BIT(9) | BIT(10)));
		}
		mdelay(50);
	}
	v0 = pmic_reg_read(pmic, 0x0d8a);
	v3 = pmic_reg_read(pmic, 0x0d90);
	c0 = pmic_reg_read(pmic, 0x0d12);
	c1 = pmic_reg_read(pmic, 0x0d14);
	if (v0 < 0 || v3 < 0 || c0 < 0 || c1 < 0)
		return -EIO;

	fg->cur0_raw = v0 & 0xffff;
	fg->cur3_raw = v3 & 0xffff;
	fg->ma0 = (int)(((s64)(s16)fg->cur0_raw * 314331) / 1000000);
	fg->ma3 = (int)(((s64)(s16)fg->cur3_raw * 314331) / 1000000);
	fg->car0 = c0 & 0xffff;
	fg->car1 = c1 & 0xffff;
	raw20 = ((fg->car0 >> 11) & 0x1f) | ((s64)(fg->car1 & 0x7fff) << 5);
	if (fg->car1 & BIT(15))
		car_raw = -(0x100000 - raw20);
	else
		car_raw = raw20;
	/* 11.176 uAh/LSB -> mAh */
	fg->car_mah = (int)((car_raw * 11176) / 1000000);
	return 0;
}
#endif

static int bq25890_battery(struct udevice *dev)
{
	int st = dm_i2c_reg_read(dev, BQ25890_REG_STATUS);
	int flt = dm_i2c_reg_read(dev, BQ25890_REG_FAULT);
	int reg0e, reg0f, reg11, reg12, reg13, reg03;
	int bq_vbat, use_mv, soc = -1, soc_comp = -1, pmic_mv = -1;
	int pmic_raw = -1, fg_ok = -1, ocv_mv = 0, drop_mv = 0;
	int bq_ichg_ma;
#if CONFIG_IS_ENABLED(DM_PMIC)
	struct mt6357_fg_info fg = { 0 };
#endif

	bq25890_adc_ready(dev);
	reg03 = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	reg0e = dm_i2c_reg_read(dev, BQ25890_REG_THERM);
	reg0f = dm_i2c_reg_read(dev, BQ25890_REG_SYSV);
	reg11 = dm_i2c_reg_read(dev, BQ25890_REG_VBUS);
	reg12 = dm_i2c_reg_read(dev, BQ25890_REG_ICHGR);
	reg13 = dm_i2c_reg_read(dev, BQ25890_REG_LIMSTAT);
	if (st < 0 || reg0e < 0 || reg0f < 0 || reg11 < 0 || reg12 < 0)
		return CMD_RET_FAILURE;

	bq_vbat = 2304 + (reg0e & 0x7f) * 20;
	bq_ichg_ma = (reg12 & 0x7f) * 50;
#if CONFIG_IS_ENABLED(DM_PMIC)
	{
		int mv, raw = -1, ret = mt6357_bat_mv(&mv, &raw);

		if (!ret) {
			pmic_mv = mv;
			pmic_raw = raw;
		}
	}
	fg_ok = mt6357_fg_read(&fg);
#endif
	if (pmic_mv > 2500) {
		use_mv = pmic_mv;
		soc = bq_ocv_to_soc(use_mv);
	} else if (bq_vbat > 2500) {
		use_mv = bq_vbat;
		soc = bq_ocv_to_soc(use_mv);
	} else {
		use_mv = pmic_mv > 0 ? pmic_mv : bq_vbat;
	}
#if CONFIG_IS_ENABLED(DM_PMIC)
	if (use_mv > 2500 && fg_ok == 0) {
		/*
		 * CUR_CON0 (0x0d8a) is the real current output (same register
		 * as mainline mt6357-fuel-gauge.c); CUR_CON3 (0x0d90) is bogus
		 * on this PMIC (reads +339 mA with no cable attached).
		 * OCV = VBAT - I*R, 135 mOhm kernel fallback.
		 */
		drop_mv = (fg.ma0 * 135) / 1000;
		ocv_mv = use_mv - drop_mv;
		if (ocv_mv >= 2500 && ocv_mv <= 4500)
			soc_comp = bq_ocv_to_soc(ocv_mv);
	}
#endif

	printf("battery: VBAT=%dmV VBUS=%dmV(%s,gd=%d) ICHG=%dmA VSYS=%dmV\n",
	       pmic_mv > 2500 ? pmic_mv : bq_vbat,
	       2600 + (reg11 & 0x7f) * 100,
	       bq_vbus_names[(st >> 5) & 0x7], !!(reg11 & BIT(7)),
	       bq_ichg_ma, 2304 + (reg0f & 0x7f) * 20);
	if (soc >= 0)
		printf("  SOC=%d%% (OCV %d mV, uncompensated)%s\n", soc, use_mv,
		       (st >> 3) & 0x3 ? ", charging" : "");
	if (soc_comp >= 0)
		printf("  SOC_comp=%d%% (OCV %d mV, FG CUR0 I=%dmA, drop=%dmV)\n",
		       soc_comp, ocv_mv, fg.ma0, drop_mv);
#if CONFIG_IS_ENABLED(DM_PMIC)
	if (fg_ok == 0)
		printf("  FG: CUR0=0x%04x(%dmA, used) CUR3=0x%04x(%dmA) CAR0=0x%04x CAR1=0x%04x -> %dmAh\n",
		       fg.cur0_raw, fg.ma0, fg.cur3_raw, fg.ma3,
		       fg.car0, fg.car1, fg.car_mah);
	else
		printf("  FG: unavailable (%d)\n", fg_ok);
#endif
	printf("  auxadc_raw=%d auxadc=%dmV bq_vbat=%dmV\n",
	       pmic_raw, pmic_mv, bq_vbat);
	printf("  charge=%s(%d) pg=%d REG0B=0x%02x CHG_EN=%d\n",
	       bq_chg_names[(st >> 3) & 0x3], (st >> 3) & 0x3,
	       (st >> 2) & 0x1, st,
	       reg03 >= 0 ? !!(reg03 & BQ25890_CHG_CFG) : -1);
	if (reg13 >= 0)
		printf("  REG13=0x%02x IDPM_LIM=%dmA VDPM=%d IDPM=%d\n", reg13,
		       100 + (reg13 & 0x3f) * 50, !!(reg13 & BIT(7)),
		       !!(reg13 & BIT(6)));
	bq25890_show_fault(flt);
	if (pmic_mv > 0)
		printf("  MT6357 PMIC VBAT=%dmV (AUXADC BATADC)\n", pmic_mv);
	else
		printf("  MT6357 PMIC VBAT=unavailable\n");
	(void)bq_vbat;
	return CMD_RET_SUCCESS;
}

static int bq25890_set_otg(struct udevice *dev, bool on)
{
	int cfg, ret, rb;

	cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	if (cfg < 0)
		return CMD_RET_FAILURE;
	bq25890_wd_disable(dev);
	cfg = on ? (cfg | BQ25890_OTG_CFG) : (cfg & ~BQ25890_OTG_CFG);
	ret = dm_i2c_reg_write(dev, BQ25890_REG_CHG_CFG, cfg);
	if (ret) {
		printf("bq25890: write REG03 failed (%d)\n", ret);
		return CMD_RET_FAILURE;
	}
	rb = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	printf("bq25890: OTG %s (REG03 0x%02x, readback 0x%02x)\n",
	       on ? "on" : "off", cfg, rb);
	return (rb >= 0 && !!(rb & BQ25890_OTG_CFG) == on) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int bq25890_set_charge(struct udevice *dev, bool on)
{
	int cfg, ret, rb;

	cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	if (cfg < 0)
		return CMD_RET_FAILURE;
	bq25890_wd_disable(dev);
	if (on)
		cfg = (cfg | BQ25890_CHG_CFG) & ~BQ25890_OTG_CFG;
	else
		cfg &= ~BQ25890_CHG_CFG;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_CHG_CFG, cfg);
	if (ret) {
		printf("bq25890: write REG03 failed (%d)\n", ret);
		return CMD_RET_FAILURE;
	}
	rb = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	printf("bq25890: charging %s (REG03 0x%02x, readback 0x%02x)\n",
	       on ? "enabled" : "disabled", cfg, rb);
	return (rb >= 0 && !!(rb & BQ25890_CHG_CFG) == on) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int bq25890_set_ichg(struct udevice *dev, int req_ma)
{
	int ma = req_ma, code, before, after, ret, max_ma = bq25890_safe_ichg();

	if (ma < 0)
		ma = 0;
	if (ma > max_ma)
		ma = max_ma;
	code = ma / 64;
	before = dm_i2c_reg_read(dev, BQ25890_REG_ICHG);
	if (before < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_ICHG,
			       (before & ~0x7f) | (code & 0x7f));
	if (ret)
		return CMD_RET_FAILURE;
	after = dm_i2c_reg_read(dev, BQ25890_REG_ICHG);
	printf("bq25890: ICHG=%dmA (requested %dmA%s) REG04 0x%02x -> readback 0x%02x\n",
	       code * 64, req_ma, ma != req_ma ? ", clamped" : "",
	       before, after);
	return (after >= 0 && (after & 0x7f) == code) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int bq25890_set_vreg(struct udevice *dev, int req_mv)
{
	int mv = req_mv, code, before, after, ret, max_mv = bq25890_safe_vreg();

	if (mv < 3840)
		mv = 3840;
	if (mv > max_mv)
		mv = max_mv;
	code = (mv - 3840) / 16;
	before = dm_i2c_reg_read(dev, BQ25890_REG_VREG);
	if (before < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_VREG,
			       (before & 0x03) | (code << 2));
	if (ret)
		return CMD_RET_FAILURE;
	after = dm_i2c_reg_read(dev, BQ25890_REG_VREG);
	printf("bq25890: VREG=%dmV (requested %dmV%s) REG06 0x%02x -> readback 0x%02x\n",
	       3840 + code * 16, req_mv, mv != req_mv ? ", clamped" : "",
	       before, after);
	return (after >= 0 && ((after >> 2) & 0x3f) == code) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int bq25890_set_iinlim(struct udevice *dev, int req_ma)
{
	int ma = req_ma, code, before, after, ret;
	int max_ma = bq25890_safe_iinlim();

	if (ma < 100)
		ma = 100;
	if (ma > max_ma)
		ma = max_ma;
	code = (ma - 100) / 50;
	before = dm_i2c_reg_read(dev, BQ25890_REG_INLIM);
	if (before < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_INLIM,
			       (before & ~0x3f) | (code & 0x3f));
	if (ret)
		return CMD_RET_FAILURE;
	after = dm_i2c_reg_read(dev, BQ25890_REG_INLIM);
	printf("bq25890: IINLIM=%dmA (requested %dmA%s) REG00 0x%02x -> readback 0x%02x\n",
	       100 + code * 50, req_ma, ma != req_ma ? ", clamped" : "",
	       before, after);
	return (after >= 0 && (after & 0x3f) == code) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

static int bq25890_apply_safe(struct udevice *dev)
{
	int iinlim = bq25890_safe_iinlim();
	int ichg = bq25890_safe_ichg();
	int vreg = bq25890_safe_vreg();
	int iin_code = (iinlim - 100) / 50;
	int ichg_code = ichg / 64;
	int vreg_code = (vreg - 3840) / 16;
	int cfg, reg00, reg02, reg04, reg05, reg06, rb00, rb03, rb04, rb06;
	int ret;

	bq25890_wd_disable(dev);

	/* Enable charging, stop OTG, SYSVMIN 3.5 V. */
	cfg = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	if (cfg < 0)
		return CMD_RET_FAILURE;
	cfg = (cfg | BQ25890_CHG_CFG) & ~BQ25890_OTG_CFG;
	cfg = (cfg & ~(0x7 << 1)) | (5 << 1);
	ret = dm_i2c_reg_write(dev, BQ25890_REG_CHG_CFG, cfg);
	if (ret)
		return CMD_RET_FAILURE;

	/* EN_ILIM=1, EN_HIZ=0, IINLIM from DT. */
	reg00 = BIT(6) | (iin_code & 0x3f);
	ret = dm_i2c_reg_write(dev, BQ25890_REG_INLIM, reg00);
	if (ret)
		return CMD_RET_FAILURE;

	/* Continuous ADC, keep BC1.2 auto-DPDM from overwriting IINLIM. */
	reg02 = dm_i2c_reg_read(dev, BQ25890_REG_ADC_CFG);
	if (reg02 < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_ADC_CFG,
			       (reg02 | BIT(6)) & ~BIT(0));
	if (ret)
		return CMD_RET_FAILURE;

	/* ICHG from DT, keep PUMPX_EN. */
	reg04 = dm_i2c_reg_read(dev, BQ25890_REG_ICHG);
	if (reg04 < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_ICHG,
			       (reg04 & 0x80) | (ichg_code & 0x7f));
	if (ret)
		return CMD_RET_FAILURE;

	/* IPRECHG=128 mA, ITERM=256 mA. */
	reg05 = 0x13;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_PRECHG, reg05);
	if (ret)
		return CMD_RET_FAILURE;

	/* VREG from DT, keep BATLOWV/VRECHG. */
	reg06 = dm_i2c_reg_read(dev, BQ25890_REG_VREG);
	if (reg06 < 0)
		return CMD_RET_FAILURE;
	ret = dm_i2c_reg_write(dev, BQ25890_REG_VREG,
			       (reg06 & 0x03) | ((vreg_code & 0x3f) << 2));
	if (ret)
		return CMD_RET_FAILURE;

	rb00 = dm_i2c_reg_read(dev, BQ25890_REG_INLIM);
	rb03 = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	rb04 = dm_i2c_reg_read(dev, BQ25890_REG_ICHG);
	rb06 = dm_i2c_reg_read(dev, BQ25890_REG_VREG);
	printf("bq25890: safe limits applied: IINLIM=%dmA ICHG=%dmA VREG=%dmV IPRECHG=128mA ITERM=256mA\n",
	       iinlim, ichg, vreg);
	printf("  readback REG00=0x%02x REG03=0x%02x REG04=0x%02x REG06=0x%02x\n",
	       rb00, rb03, rb04, rb06);
	return (rb00 >= 0 && (rb00 & 0x3f) == iin_code &&
		rb03 >= 0 && (rb03 & BQ25890_CHG_CFG) &&
		!(rb03 & BQ25890_OTG_CFG) &&
		rb04 >= 0 && (rb04 & 0x7f) == ichg_code &&
		rb06 >= 0 && ((rb06 >> 2) & 0x3f) == vreg_code) ?
	       CMD_RET_SUCCESS : CMD_RET_FAILURE;
}

/* Offline charging helpers (used by the board charging UI). */
int bq25890_offline_start(void)
{
	struct udevice *dev;

	if (bq25890_open(&dev))
		return -1;
	bq25890_apply_safe(dev);
	bq25890_set_charge(dev, true);
	return 0;
}

int bq25890_offline_poll(int *vbat_mv, int *soc, int *power_mw,
			 bool *charging, bool *vbus)
{
	struct udevice *dev;
	int st, reg03, reg0e, reg11, reg12, chg_stat;
	int mv = -1, pct = -1, ma = 0;
#if CONFIG_IS_ENABLED(DM_PMIC)
	struct mt6357_fg_info fg = { 0 };
	int fg_ok = -1;
#endif

	if (bq25890_open(&dev))
		return -1;
	bq25890_adc_ready(dev);
	st = dm_i2c_reg_read(dev, BQ25890_REG_STATUS);
	reg03 = dm_i2c_reg_read(dev, BQ25890_REG_CHG_CFG);
	reg0e = dm_i2c_reg_read(dev, BQ25890_REG_THERM);
	reg11 = dm_i2c_reg_read(dev, BQ25890_REG_VBUS);
	reg12 = dm_i2c_reg_read(dev, BQ25890_REG_ICHGR);
	if (st < 0 || reg11 < 0)
		return -1;

	*vbus = !!(reg11 & BIT(7));
	chg_stat = (st >> 3) & 0x3;
	*charging = (chg_stat == 1 || chg_stat == 2) &&
		    (reg03 >= 0 ? !!(reg03 & BQ25890_CHG_CFG) : true);
#if CONFIG_IS_ENABLED(DM_PMIC)
	{
		int pmv, raw;

		if (!mt6357_bat_mv(&pmv, &raw) && pmv > 2500)
			mv = pmv;
	}
	fg_ok = mt6357_fg_read(&fg);
#endif
	if (mv < 2500 && reg0e >= 0)
		mv = 2304 + (reg0e & 0x7f) * 20;
	if (mv > 2500)
		pct = bq_ocv_to_soc(mv);
	if (reg12 >= 0)
		ma = (reg12 & 0x7f) * 50;
#if CONFIG_IS_ENABLED(DM_PMIC)
	if (!ma && fg_ok == 0 && fg.ma0 > 0)
		ma = fg.ma0;
#endif
	if (!*charging)
		ma = 0;
	*power_mw = (mv > 2500 && ma > 0) ? mv * ma / 1000 : 0;
	*vbat_mv = mv;
	*soc = pct;
	return 0;
}

static int do_bq25890(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	struct udevice *dev;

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
	if (argc >= 2 && !strcmp(argv[1], "charge")) {
		if (argc < 3)
			return CMD_RET_USAGE;
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		if (!strcmp(argv[2], "on") || !strcmp(argv[2], "1"))
			return bq25890_set_charge(dev, true);
		if (!strcmp(argv[2], "off") || !strcmp(argv[2], "0"))
			return bq25890_set_charge(dev, false);
		return CMD_RET_USAGE;
	}
	if (argc == 2 && !strcmp(argv[1], "safe")) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_apply_safe(dev);
	}
	if (argc == 3 && !strcmp(argv[1], "ichg")) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_set_ichg(dev, simple_strtoul(argv[2], NULL, 10));
	}
	if (argc == 3 && !strcmp(argv[1], "vreg")) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_set_vreg(dev, simple_strtoul(argv[2], NULL, 10));
	}
	if (argc == 3 && !strcmp(argv[1], "iinlim")) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_set_iinlim(dev, simple_strtoul(argv[2], NULL, 10));
	}
	if (argc == 2 && !strcmp(argv[1], "battery")) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_battery(dev);
	}
	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "status"))) {
		if (bq25890_open(&dev))
			return CMD_RET_FAILURE;
		return bq25890_status(dev);
	}
	return CMD_RET_USAGE;
}

static int do_battery(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	struct udevice *dev;

	if (bq25890_open(&dev))
		return CMD_RET_FAILURE;
	return bq25890_battery(dev);
}

U_BOOT_CMD(
	bq25890, 3, 0, do_bq25890,
	"TI BQ25890 charger status / limits / OTG control",
	"status\n"
	"bq25890 otg on|off\n"
	"bq25890 charge on|off\n"
	"bq25890 safe\n"
	"bq25890 ichg <mA>    (0..2048)\n"
	"bq25890 vreg <mV>    (3840..4208)\n"
	"bq25890 iinlim <mA>  (100..2000)\n"
	"bq25890 battery\n"
	"    - show charger/battery status or configure safe charging limits"
);

U_BOOT_CMD(
	battery, 1, 0, do_battery,
	"Show battery voltage/percentage/charging status (BQ25890 + MT6357)",
	""
);

static int do_charge(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	struct udevice *dev;
	int ret;

	if (bq25890_open(&dev))
		return CMD_RET_FAILURE;

	if (argc == 1 || !strcmp(argv[1], "status"))
		return bq25890_battery(dev);

	if (!strcmp(argv[1], "on") || !strcmp(argv[1], "auto")) {
		ret = bq25890_apply_safe(dev);
		if (ret)
			return ret;
		ret = bq25890_set_charge(dev, true);
		if (ret)
			return ret;
		printf("charge: enabled (IINLIM %dmA, ICHG %dmA, VREG %dmV)\n",
		       bq25890_safe_iinlim(), bq25890_safe_ichg(),
		       bq25890_safe_vreg());
		return bq25890_battery(dev);
	}
	if (!strcmp(argv[1], "off")) {
		ret = bq25890_set_charge(dev, false);
		if (!ret)
			printf("charge: disabled\n");
		return ret;
	}
	if (!strcmp(argv[1], "safe"))
		return bq25890_apply_safe(dev);
	return CMD_RET_USAGE;
}

U_BOOT_CMD(
	charge, 2, 0, do_charge,
	"Battery charging control (BQ25890)",
	"[on|off|auto|safe|status]\n"
	"    on/auto - apply safe limits (2A/2048mA/4208mV) and enable charging\n"
	"    off     - disable charging\n"
	"    status  - show battery voltage/percentage/charge state"
);
