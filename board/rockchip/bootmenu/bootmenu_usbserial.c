// SPDX-License-Identifier: GPL-2.0+
/*
 * "USB serial" boot menu item: expose the U-Boot console on a USB CDC ACM
 * serial port using the usbacm stdio device.
 */

#include <config.h>
#include <console.h>
#include <env.h>
#include <iomux.h>
#include <stdio.h>
#include <stdio_dev.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "bootmenu.h"

#define USBACM_DEV_NAME		"usbacm"
#define USBACM_ENV_LEN		128

/*
 * Add usbacm to one console file (stdin/stdout/stderr).  The usbacm stdio
 * device is registered by the CDC ACM gadget support; starting it registers
 * the usb_serial_acm gadget and waits for the USB host to enumerate it.
 */
static int usb_serial_add_console(int file, const char *env_name)
{
	const char *cur = env_get(env_name);
	char buf[USBACM_ENV_LEN];
	int ret;

	if (cur && strstr(cur, USBACM_DEV_NAME))
		return 0;

	if (cur && *cur)
		snprintf(buf, sizeof(buf), "%s,%s", USBACM_DEV_NAME, cur);
	else
		snprintf(buf, sizeof(buf), "%s", USBACM_DEV_NAME);

#ifdef CONFIG_CONSOLE_MUX
	ret = iomux_doenv(file, buf);
	if (ret)
		return -ENODEV;

	/*
	 * The start of usbacm can be cancelled with Ctrl+C while it waits
	 * for the host; only attach the environment after it really started.
	 */
	if (file == stdin) {
		struct stdio_dev *sdev = stdio_get_by_name(USBACM_DEV_NAME);

		if (!sdev || !sdev->priv)
			return -ECANCELED;
	}
#else
	ret = console_assign(file, USBACM_DEV_NAME);
	if (ret)
		return ret;
#endif

	return env_set(env_name, buf);
}

int rockchip_bootmenu_usb_serial(int argc, char *const argv[])
{
	int ret;

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
	rockchip_bootmenu_tui_message("USB serial",
				      "Connect USB to the host, open the port for the U-Boot console...");
#endif
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_message("USB serial",
				      "Connect USB to the host for the U-Boot console");
#endif

	ret = usb_serial_add_console(stdin, "stdin");
	if (ret)
		goto err;
	ret = usb_serial_add_console(stdout, "stdout");
	if (ret)
		goto err;
	ret = usb_serial_add_console(stderr, "stderr");
	if (ret)
		goto err;

	printf("USB serial: console attached to the USB CDC ACM port\n");

	return ROCKCHIP_BOOTMENU_RET_EXIT;

err:
	printf("USB serial: failed to start usbacm (%d)\n", ret);
	return ret;
}
