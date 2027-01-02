// SPDX-License-Identifier: GPL-2.0+
/*
 * usbnet - switch the USB device port between the usbacm console and
 * the USB Ethernet gadget (CDC ECM / RNDIS), and report its state.
 */

#include <command.h>
#include <dm.h>
#include <dm/device.h>
#include <dm/device-internal.h>
#include <dm/uclass.h>
#include <env.h>
#include <g_dnl.h>
#include <net.h>
#include <stdio_dev.h>
#include <linux/string.h>

#define USB_ETHER_NAME	"usb_ether"

static struct udevice *usbnet_find_dev(void)
{
	struct uclass *uc;
	struct udevice *dev;

	if (uclass_get(UCLASS_ETH, &uc))
		return NULL;

	uclass_foreach_dev(dev, uc) {
		if (!strcmp(dev->name, USB_ETHER_NAME))
			return dev;
	}

	return NULL;
}

static void usbnet_stop_console(void)
{
	struct stdio_dev *s = stdio_get_by_name("usbacm");

	/* acm_stdio_stop() unregisters g_dnl and clears dev->priv */
	if (s && s->priv && s->stop)
		s->stop(s);
	else
		g_dnl_unregister();
	g_dnl_clear_detach();
}

static int usbnet_start(void)
{
	struct udevice *dev;
	struct eth_pdata *pdata;
	int ret;

	usbnet_stop_console();

	dev = usbnet_find_dev();
	if (!dev) {
		ret = usb_ether_init();
		if (ret) {
			printf("usbnet: usb_ether_init failed: %d\n", ret);
			return CMD_RET_FAILURE;
		}
		dev = usbnet_find_dev();
	}

	if (!dev) {
		printf("usbnet: usb_ether device not found\n");
		return CMD_RET_FAILURE;
	}

	if (!device_active(dev)) {
		ret = device_probe(dev);
		if (ret) {
			printf("usbnet: probe failed: %d\n", ret);
			return CMD_RET_FAILURE;
		}
	}

	eth_set_dev(dev);
	env_set("ethact", USB_ETHER_NAME);

	if (!env_get("ipaddr"))
		env_set("ipaddr", "192.168.7.2");
	if (!env_get("netmask"))
		env_set("netmask", "255.255.255.0");
	if (!env_get("serverip"))
		env_set("serverip", "192.168.7.1");

	pdata = dev_get_plat(dev);
	printf("usbnet: %s up, mac %pM, ip %s, host %s\n",
	       dev->name, pdata->enetaddr,
	       env_get("ipaddr"), env_get("serverip"));

	ret = eth_init();
	if (ret) {
		printf("usbnet: host not ready yet (%d); plug/bring up PC interface,\n"
		       "        then retry ping/tftp (or set cdc_connect_timeout=10)\n",
		       ret);
		return CMD_RET_FAILURE;
	}

	return CMD_RET_SUCCESS;
}

static int usbnet_stop(void)
{
	struct udevice *dev = usbnet_find_dev();
	struct stdio_dev *s;

	if (dev && device_active(dev)) {
		if (eth_get_dev() == dev)
			eth_halt();
		device_remove(dev, DM_REMOVE_NORMAL);
	}

	if (env_get("ethact") && !strcmp(env_get("ethact"), USB_ETHER_NAME))
		env_set("ethact", "");

	s = stdio_get_by_name("usbacm");
	if (s && !s->priv && s->start) {
		if (s->start(s))
			printf("usbnet: failed to restart usbacm\n");
	}

	printf("usbnet: stopped\n");
	return CMD_RET_SUCCESS;
}

static int usbnet_status(void)
{
	struct udevice *dev = usbnet_find_dev();
	struct eth_pdata *pdata;
	struct stdio_dev *s = stdio_get_by_name("usbacm");

	if (!s)
		printf("usbacm: not registered\n");
	else
		printf("usbacm: %s\n", s->priv ? "active" : "inactive");

	if (!dev) {
		printf("usbnet: not bound\n");
		return CMD_RET_SUCCESS;
	}

	pdata = dev_get_plat(dev);
	printf("usbnet: %s %s, mac %pM\n",
	       dev->name, device_active(dev) ? "active" : "inactive",
	       pdata->enetaddr);
	printf("usbnet: ip %s netmask %s serverip %s ethact %s\n",
	       env_get("ipaddr") ?: "-", env_get("netmask") ?: "-",
	       env_get("serverip") ?: "-", env_get("ethact") ?: "-");

	return CMD_RET_SUCCESS;
}

static int do_usbnet(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	if (argc != 2)
		return CMD_RET_USAGE;

	if (!strcmp(argv[1], "start"))
		return usbnet_start();
	if (!strcmp(argv[1], "stop"))
		return usbnet_stop();
	if (!strcmp(argv[1], "status"))
		return usbnet_status();

	return CMD_RET_USAGE;
}

U_BOOT_CMD(usbnet, 2, 0, do_usbnet,
	   "USB Ethernet gadget control (CDC ECM / RNDIS)",
	   "start  - stop usbacm console and start USB Ethernet gadget\n"
	   "usbnet stop   - stop USB Ethernet gadget and restore usbacm\n"
	   "usbnet status - show USB Ethernet and usbacm state");
