// SPDX-License-Identifier: GPL-2.0+
/*
 * Generic MediaTek MT6765 / MT6762 key input driver for U-Boot.
 *
 * Modelled after the mainline Linux drivers so every board just describes
 * its keys in the device tree:
 *   - drivers/input/keyboard/mt6779-keypad.c  (KPD matrix controller)
 *   - drivers/input/keyboard/mtk-pmic-keys.c  (MT6357 PWRKEY / HOMEKEY)
 *   - gpio-keys                               (keys wired to a GPIO)
 *
 * All sources are polled and merged into one U-Boot keyboard device
 * ("mt6765-keypad").  DT keycodes are standard Linux codes; volume keys and
 * power/home are translated to the UP/DOWN/ENTER codes U-Boot's bootmenu and
 * shell consume.
 */

#include <dm.h>
#include <dm/pinctrl.h>
#include <dm/device.h>
#include <fdtdec.h>
#include <input.h>
#include <keyboard.h>
#include <log.h>
#include <time.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/string.h>
#include <power/mt6357.h>
#include <power/pmic.h>

DECLARE_GLOBAL_DATA_PTR;

/* KPD matrix controller (mainline mt6779-keypad) */
#define KPD_BASE		0x10010000UL
#define KPD_MEM			0x0004
#define KPD_NUM_MEMS		5
#define KPD_DEBOUNCE		0x0018
#define KPD_DEBOUNCE_MASK	GENMASK(13, 0)
#define KPD_DEBOUNCE_MAX_MS	256
#define KPD_SEL			0x0020
#define KPD_SEL_DOUBLE_KP_MODE	BIT(0)
#define KPD_SEL_COL		GENMASK(15, 10)
#define KPD_SEL_ROW		GENMASK(9, 4)
#define KPD_SEL_COLMASK(c)	GENMASK((c) + 9, 10)
#define KPD_SEL_ROWMASK(r)	GENMASK((r) + 3, 4)
#define KPD_MAX_KEYS		128

/* MT6357 PMIC keys (mainline mtk-pmic-keys) */
#define MT6357_TOPSTATUS_HOMEKEY_MASK	0x0008
#define MT6357_TOP_RST_MISC		0x014c	/* mainline mt6357/registers.h */
#define MT6357_RST_LPRST_MASK		GENMASK(13, 12)
#define MT6357_PWRKEY_RST		BIT(9)
#define MT6357_HOMEKEY_RST		BIT(8)
#define MT6357_PMIC_KEY_POWER		0
#define MT6357_PMIC_KEY_HOME		1
#define MT6357_PMIC_KEY_COUNT		2

/* GPIO */
#define PIO_BASE		0x10005000UL
#define PIO_DIR(pin)		(PIO_BASE + 0x000 + 0x10 * ((pin) / 32))
#define PIO_DIN(pin)		(PIO_BASE + 0x200 + 0x10 * ((pin) / 32))
#define PIO_MODE(pin)		(PIO_BASE + 0x300 + 0x10 * ((pin) / 8))

#define MT6765_MAX_GPIO_KEYS	8
#define MT6765_KEY_DEBOUNCE_MS	20

struct mt6765_gpio_key {
	u32 pin;
	u32 keycode;
	u32 debounce_ms;
	bool active_low;
	bool raw;
	bool state;
	unsigned long change_ms;
};

struct mt6765_pmic_key {
	u32 mask;
	u32 keycode;
	u32 debounce_ms;
	bool raw;
	bool state;
	unsigned long change_ms;
};

struct mt6765_keypad_priv {
	struct input_config *input;
	struct udevice *pmic;
	struct mt6765_pmic_key pmic_keys[MT6357_PMIC_KEY_COUNT];
	int pmic_key_count;
	struct mt6765_gpio_key gpio_keys[MT6765_MAX_GPIO_KEYS];
	int gpio_key_count;
	bool kpd_enabled;
	u32 kpd_rows;
	u32 kpd_cols;
	u32 kpd_row_shift;
	u32 kpd_keys_per_group;
	u16 kpd_keymap[KPD_MAX_KEYS];
	u32 kpd_state[KPD_NUM_MEMS];
};

static int mt6765_key_to_input(u32 keycode)
{
	switch (keycode) {
	case KEY_VOLUMEUP:
		return KEY_UP;
	case KEY_VOLUMEDOWN:
		return KEY_DOWN;
	case KEY_POWER:
		return KEY_ENTER;
	default:
		return keycode;
	}
}

static int mt6765_report_key(struct input_config *input, u32 keycode,
			     bool pressed)
{
	if (!input || !keycode)
		return 0;
	mt6765_key_to_input(keycode);
	return input_add_keycode(input, mt6765_key_to_input(keycode), !pressed);
}

/* Linux get_count_order(): number of bits needed to index n columns. */
static u32 mt6765_count_order(u32 n)
{
	u32 order = 0;

	if (n > 1)
		n--;
	while (n) {
		order++;
		n >>= 1;
	}
	return order;
}

static int mt6765_find_compat_rec(const void *blob, int node,
				  const char *compat)
{
	int sub;

	if (node && !fdt_node_check_compatible(blob, node, compat) &&
	    fdtdec_get_is_enabled(blob, node))
		return node;
	fdt_for_each_subnode(sub, blob, node) {
		int ret = mt6765_find_compat_rec(blob, sub, compat);

		if (ret >= 0)
			return ret;
	}
	return -1;
}

static int mt6765_find_compat(const void *blob, const char *compat)
{
	int root;

	if (!blob)
		return -1;
	root = fdt_path_offset(blob, "/");
	if (root < 0)
		return -1;
	return mt6765_find_compat_rec(blob, root, compat);
}

static int mt6765_find_subnode(const void *blob, int parent, const char *name)
{
	int sub;

	fdt_for_each_subnode(sub, blob, parent) {
		const char *n = fdt_get_name(blob, sub, NULL);

		if (n && !strcmp(n, name))
			return sub;
	}
	return -1;
}

/* ---- PMIC keys (MT6357 PWRKEY / HOMEKEY) ---- */

static void mt6357_long_press_setup(struct udevice *pmic, int keys_off,
				    const void *blob)
{
	u32 mode, sec;
	u32 mask, val;
	int reg;

	if (!pmic || keys_off < 0)
		return;
	mode = fdtdec_get_int(blob, keys_off, "mediatek,long-press-mode", 0);
	sec = fdtdec_get_int(blob, keys_off, "power-off-time-sec", 0);
	reg = pmic_reg_read(pmic, MT6357_TOP_RST_MISC);
	if (reg < 0)
		return;
	mask = MT6357_RST_LPRST_MASK | MT6357_PWRKEY_RST | MT6357_HOMEKEY_RST;
	val = (sec << 12) & MT6357_RST_LPRST_MASK;
	if (mode >= 2)
		val |= MT6357_HOMEKEY_RST;
	if (mode >= 1)
		val |= MT6357_PWRKEY_RST;
	pmic_reg_write(pmic, MT6357_TOP_RST_MISC, (reg & ~mask) | (val & mask));
}

static void mt6765_parse_pmic_keys(struct mt6765_keypad_priv *priv)
{
	const void *blob = gd->fdt_blob;
	int pmic_node, keys_off, child;

	if (!blob || !priv->pmic)
		return;

	/* Defaults matching the mainline binding and U-Boot's old driver. */
	priv->pmic_keys[MT6357_PMIC_KEY_POWER].mask = MT6357_TOPSTATUS_PWRKEY_MASK;
	priv->pmic_keys[MT6357_PMIC_KEY_POWER].keycode = KEY_POWER;
	priv->pmic_keys[MT6357_PMIC_KEY_HOME].mask = MT6357_TOPSTATUS_HOMEKEY_MASK;
	priv->pmic_keys[MT6357_PMIC_KEY_HOME].keycode = KEY_VOLUMEUP;
	priv->pmic_keys[MT6357_PMIC_KEY_POWER].debounce_ms = MT6765_KEY_DEBOUNCE_MS;
	priv->pmic_keys[MT6357_PMIC_KEY_HOME].debounce_ms = MT6765_KEY_DEBOUNCE_MS;
	priv->pmic_key_count = MT6357_PMIC_KEY_COUNT;

	pmic_node = mt6765_find_compat(blob, "mediatek,mt6357");
	if (pmic_node < 0)
		return;
	keys_off = mt6765_find_subnode(blob, pmic_node, "keys");
	if (keys_off < 0)
		return;

	fdt_for_each_subnode(child, blob, keys_off) {
		const char *name = fdt_get_name(blob, child, NULL);
		const fdt32_t *kc;
		int len, idx;

		if (!name)
			continue;
		if (strstr(name, "power"))
			idx = MT6357_PMIC_KEY_POWER;
		else if (strstr(name, "home"))
			idx = MT6357_PMIC_KEY_HOME;
		else
			continue;
		kc = fdt_getprop(blob, child, "linux,keycodes", &len);
		if (kc && len >= sizeof(fdt32_t))
			priv->pmic_keys[idx].keycode = fdt32_to_cpu(kc[0]);
	}
	mt6357_long_press_setup(priv->pmic, keys_off, blob);
}

/* ---- gpio-keys ---- */

static void mt6765_gpio_setup(u32 pin)
{
	u32 mode_mask = 0xf << ((pin % 8) * 4);
	u32 bit = BIT(pin % 32);

	clrbits_le32((void *)PIO_MODE(pin), mode_mask);
	clrbits_le32((void *)PIO_DIR(pin), bit);
}

static bool mt6765_gpio_pressed(const struct mt6765_gpio_key *gk)
{
	bool level = !!(readl((void *)PIO_DIN(gk->pin)) & BIT(gk->pin % 32));

	return gk->active_low ? !level : level;
}

static void mt6765_parse_gpio_keys(struct mt6765_keypad_priv *priv)
{
	const void *blob = gd->fdt_blob;
	int node, child;

	if (!blob)
		return;
	node = fdt_path_offset(blob, "/gpio-keys");
	if (node < 0 || !fdtdec_get_is_enabled(blob, node))
		node = mt6765_find_compat(blob, "gpio-keys");
	if (node < 0)
		return;

	fdt_for_each_subnode(child, blob, node) {
		const fdt32_t *gpios, *kc;
		struct mt6765_gpio_key *gk;
		int len;

		if (priv->gpio_key_count >= MT6765_MAX_GPIO_KEYS)
			break;
		kc = fdt_getprop(blob, child, "linux,code", &len);
		if (!kc || len < sizeof(fdt32_t))
			continue;
		gpios = fdt_getprop(blob, child, "gpios", &len);
		if (!gpios || len < 3 * sizeof(fdt32_t))
			continue;

		gk = &priv->gpio_keys[priv->gpio_key_count];
		gk->pin = fdt32_to_cpu(gpios[1]);
		gk->active_low = !!(fdt32_to_cpu(gpios[2]) & 1);
		gk->keycode = fdt32_to_cpu(kc[0]);
		gk->debounce_ms = fdtdec_get_int(blob, child,
						 "debounce-interval",
						 MT6765_KEY_DEBOUNCE_MS);
		mt6765_gpio_setup(gk->pin);
		priv->gpio_key_count++;
	}
}

/* ---- KPD matrix controller (mt6779-keypad) ---- */

static void mt6765_kpd_init(struct mt6765_keypad_priv *priv)
{
	const void *blob = gd->fdt_blob;
	const fdt32_t *keymap;
	int node, len, i, count;
	u32 rows, cols, debounce, kpg, sel, max_keys;

	if (!blob)
		return;
	node = mt6765_find_compat(blob, "mediatek,mt6779-keypad");
	if (node < 0)
		node = mt6765_find_compat(blob, "mediatek,mt6765-keypad");
	if (node < 0)
		return;

	rows = fdtdec_get_int(blob, node, "keypad,num-rows", 0);
	cols = fdtdec_get_int(blob, node, "keypad,num-columns", 0);
	if (!rows || !cols) {
		log_warning("mt6765-keypad: keypad rows/cols missing in DT\n");
		return;
	}
	debounce = fdtdec_get_int(blob, node, "debounce-delay-ms", 16);
	if (debounce > KPD_DEBOUNCE_MAX_MS)
		debounce = KPD_DEBOUNCE_MAX_MS;
	kpg = fdtdec_get_int(blob, node, "mediatek,keys-per-group", 1);
	if (kpg != 1 && kpg != 2) {
		log_warning("mt6765-keypad: invalid keys-per-group %u\n", kpg);
		return;
	}
	priv->kpd_row_shift = mt6765_count_order(cols);
	max_keys = rows << priv->kpd_row_shift;
	if (max_keys > KPD_MAX_KEYS) {
		log_warning("mt6765-keypad: keymap too large (%u)\n", max_keys);
		return;
	}

	keymap = fdt_getprop(blob, node, "linux,keymap", &len);
	if (keymap && len > 0) {
		count = len / sizeof(fdt32_t);
		for (i = 0; i < count; i++) {
			u32 cell = fdt32_to_cpu(keymap[i]);
			u32 r = (cell >> 24) & 0xff;
			u32 c = (cell >> 16) & 0xff;
			u32 code = cell & 0xffff;
			u32 sc = (r << priv->kpd_row_shift) | c;

			if (r < rows && c < cols && sc < KPD_MAX_KEYS)
				priv->kpd_keymap[sc] = code;
		}
	}

	writel((debounce * 32) & KPD_DEBOUNCE_MASK,
	       (void *)(KPD_BASE + KPD_DEBOUNCE));
	sel = readl((void *)(KPD_BASE + KPD_SEL));
	if (kpg == 2)
		sel |= KPD_SEL_DOUBLE_KP_MODE;
	else
		sel &= ~KPD_SEL_DOUBLE_KP_MODE;
	sel = (sel & ~KPD_SEL_ROW) | (KPD_SEL_ROWMASK(rows) & KPD_SEL_ROW);
	sel = (sel & ~KPD_SEL_COL) | (KPD_SEL_COLMASK(cols) & KPD_SEL_COL);
	writel(sel, (void *)(KPD_BASE + KPD_SEL));

	for (i = 0; i < KPD_NUM_MEMS; i++)
		priv->kpd_state[i] = 0xffff;
	priv->kpd_rows = rows;
	priv->kpd_cols = cols;
	priv->kpd_keys_per_group = kpg;
	priv->kpd_enabled = true;
}

static int mt6765_poll_kpd(struct mt6765_keypad_priv *priv)
{
	u32 new_state[KPD_NUM_MEMS];
	int i, bit, events = 0;

	for (i = 0; i < KPD_NUM_MEMS; i++)
		new_state[i] = readl((void *)(KPD_BASE + KPD_MEM + 4 * i));

	for (i = 0; i < KPD_NUM_MEMS; i++) {
		u32 diff = (new_state[i] ^ priv->kpd_state[i]) & 0xffff;

		for (bit = 0; bit < 16 && diff; bit++) {
			u32 key, row, col, sc, code;
			bool pressed;

			if (!(diff & BIT(bit)))
				continue;
			diff &= ~BIT(bit);
			key = i * 16 + bit;
			if (priv->kpd_keys_per_group == 2) {
				row = key / 13;
				col = (key % 13) / 2;
			} else {
				row = key / 9;
				col = key % 9;
			}
			if (row >= priv->kpd_rows || col >= priv->kpd_cols)
				continue;
			sc = (row << priv->kpd_row_shift) | col;
			if (sc >= KPD_MAX_KEYS || !priv->kpd_keymap[sc])
				continue;
			code = priv->kpd_keymap[sc];
			pressed = !(new_state[i] & BIT(bit));
			mt6765_report_key(priv->input, code, pressed);
			events++;
		}
		priv->kpd_state[i] = new_state[i];
	}
	return events;
}

/* ---- polling entry points ---- */

static int mt6765_poll_pmic(struct mt6765_keypad_priv *priv, unsigned long now)
{
	int i, events = 0;

	if (!priv->pmic)
		return 0;
	for (i = 0; i < priv->pmic_key_count; i++) {
		struct mt6765_pmic_key *k = &priv->pmic_keys[i];
		int val = pmic_reg_read(priv->pmic, MT6357_TOPSTATUS);
		bool raw = val >= 0 && !(val & k->mask);

		if (raw != k->raw) {
			k->raw = raw;
			k->change_ms = now;
		} else if (k->raw != k->state &&
			   now - k->change_ms >= k->debounce_ms) {
			k->state = k->raw;
			mt6765_report_key(priv->input, k->keycode, k->state);
			events++;
		}
	}
	return events;
}

static int mt6765_poll_gpio(struct mt6765_keypad_priv *priv, unsigned long now)
{
	int i, events = 0;

	for (i = 0; i < priv->gpio_key_count; i++) {
		struct mt6765_gpio_key *k = &priv->gpio_keys[i];
		bool raw = mt6765_gpio_pressed(k);

		if (raw != k->raw) {
			k->raw = raw;
			k->change_ms = now;
		} else if (k->raw != k->state &&
			   now - k->change_ms >= k->debounce_ms) {
			k->state = k->raw;
			mt6765_report_key(priv->input, k->keycode, k->state);
			events++;
		}
	}
	return events;
}

static int mt6765_keypad_read_keys(struct input_config *input)
{
	struct mt6765_keypad_priv *priv = dev_get_priv(input->dev);
	unsigned long now = get_timer(0);
	int events = 0;

	priv->input = input;
	events += mt6765_poll_pmic(priv, now);
	events += mt6765_poll_gpio(priv, now);
	if (priv->kpd_enabled)
		events += mt6765_poll_kpd(priv);
	return events;
}

static const struct keyboard_ops mt6765_keypad_ops = {
};

static int mt6765_keypad_probe(struct udevice *dev)
{
	struct keyboard_priv *uc_priv = dev_get_uclass_priv(dev);
	struct mt6765_keypad_priv *priv = dev_get_priv(dev);
	struct stdio_dev *sdev = &uc_priv->sdev;
	struct input_config *input = &uc_priv->input;
	int ret;

	/* Board pin mux / bias (e.g. GPIO keys) comes from the DT pinctrl */
	if (CONFIG_IS_ENABLED(PINCTRL))
		pinctrl_select_state(dev, "default");

	ret = uclass_get_device(UCLASS_PMIC, 0, &priv->pmic);
	if (ret) {
		log_warning("%s: PMIC not found, power/home keys disabled\n",
			    __func__);
		priv->pmic = NULL;
	}

	mt6765_parse_pmic_keys(priv);
	mt6765_parse_gpio_keys(priv);
	mt6765_kpd_init(priv);

	input_init(input, false);
	input_add_tables(input, false);
	input->dev = dev;
	input->read_keys = mt6765_keypad_read_keys;

	strcpy(sdev->name, "mt6765-keypad");
	ret = input_stdio_register(sdev);
	if (ret) {
		debug("%s: input_stdio_register() failed\n", __func__);
		return ret;
	}

	return 0;
}

static const struct udevice_id mt6765_keypad_ids[] = {
	{ .compatible = "mediatek,mt6765-keypad" },
	{ .compatible = "mediatek,mt6779-keypad" },
	{ }
};

U_BOOT_DRIVER(mt6765_keypad) = {
	.name		= "mt6765_keypad",
	.id		= UCLASS_KEYBOARD,
	.of_match	= mt6765_keypad_ids,
	.ops		= &mt6765_keypad_ops,
	.priv_auto	= sizeof(struct mt6765_keypad_priv),
	.probe		= mt6765_keypad_probe,
};
