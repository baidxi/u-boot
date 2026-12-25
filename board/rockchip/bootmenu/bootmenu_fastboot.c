// SPDX-License-Identifier: GPL-2.0+
/*
 * "Fastboot mode" boot menu item.
 *
 * The storage device is chosen with the generic boot menu block device API
 * (see bootmenu_bdev.h): devices are scanned in "boot_targets" order, their
 * partition tables are read at runtime, and a selection menu is shown when
 * several devices are usable. The generic "fastboot_skip" / "fastboot_dev"
 * environment variables can skip or force devices.
 *
 * The partition list itself is never hard-coded: fastboot resolves partition
 * names dynamically from the partition table of the selected device.
 */

#include <config.h>
#include <command.h>
#include <fb_mmc.h>
#include <stdio.h>
#include <linux/errno.h>
#include <linux/types.h>

#include "bootmenu.h"
#include "bootmenu_bdev.h"

static void fastboot_show_message(const char *msg)
{
#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
	rockchip_bootmenu_tui_message("Fastboot mode", msg);
#endif
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_message("Fastboot mode", msg);
#endif
}

int rockchip_bootmenu_fastboot(int argc, char *const argv[])
{
	const struct rockchip_bootmenu_bdev *dev;
	struct rockchip_bootmenu_bdev devs[ROCKCHIP_BOOTMENU_BDEV_MAX];
	char msg[96];
	int ret;

	(void)argc;
	(void)argv;

	ret = rockchip_bootmenu_bdev_pick(devs, ARRAY_SIZE(devs),
					  "Select fastboot device",
					  "fastboot_skip", "fastboot_dev",
					  &dev);
	if (ret == -ECANCELED)
		return 0;
	if (ret) {
		switch (ret) {
		case -ENODEV:
			snprintf(msg, sizeof(msg), "No storage device found");
			break;
		case -ENOENT:
			snprintf(msg, sizeof(msg),
				 "Requested storage device not found");
			break;
		default:
			snprintf(msg, sizeof(msg),
				 "Storage device selection failed (%d)", ret);
			break;
		}
		fastboot_show_message(msg);
		printf("Fastboot mode: %s\n", msg);
		return ret;
	}

	snprintf(msg, sizeof(msg), "Using %s (%d partitions)", dev->label,
		 dev->parts);
	fastboot_show_message(msg);
	printf("Fastboot mode: using %s partition table (%d partitions)\n",
	       dev->label, dev->parts);

#if IS_ENABLED(CONFIG_FASTBOOT_FLASH_MMC)
	ret = fastboot_blk_set_dev(dev->ifname, dev->devnum);
	if (ret) {
		printf("Fastboot mode: cannot select %s (%d)\n", dev->label,
		       ret);
		return ret;
	}
#else
	printf("Fastboot mode: fastboot flash backend not enabled\n");
	return -ENODEV;
#endif

	ret = run_command("fastboot usb 0", 0);
	if (ret)
		printf("Fastboot mode: fastboot usb 0 failed (%d)\n", ret);

	/* keep the boot menu running if fastboot exited or failed to start */
	return 0;
}
