// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (C) 2017 Eddie Cai <eddie.cai.linux@gmail.com>
 */

#include <bcb.h>
#include <blk.h>
#include <command.h>
#include <console.h>
#include <g_dnl.h>
#include <part.h>
#include <usb.h>
#include <linux/string.h>
#include <asm/arch-rockchip/f_rockusb.h>

/*
 * `reboot bootloader` sets both the boot mode register (handled by
 * setup_boot_mode()) and the one-shot BCB command "bootonce-bootloader".
 * Once we enter rockusb from either path, consume that BCB command so the
 * next normal boot does not re-enter loader mode.
 */
static void rockusb_consume_bootonce_bcb(const char *devtype, int devnum)
{
	struct blk_desc *desc;
	struct disk_partition part;
	char command[32];

	if (!IS_ENABLED(CONFIG_CMD_BCB))
		return;

	desc = blk_get_dev(devtype, devnum);
	if (!desc)
		return;

	if (desc->part_type == PART_TYPE_UNKNOWN)
		part_init(desc);

	if (part_get_info_by_name(desc, "misc", &part) < 0)
		return;

	if (bcb_load(desc, &part))
		return;

	if (bcb_get(BCB_FIELD_COMMAND, command, sizeof(command)))
		goto out;

	if (strcmp(command, "bootonce-bootloader"))
		goto out;

	memset(command, 0, sizeof(command));
	if (!bcb_set(BCB_FIELD_COMMAND, command))
		bcb_store();

out:
	bcb_reset();
}

static int do_rockusb(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	int controller_index, dev_index;
	char *usb_controller;
	struct udevice *udc;
	char *devtype;
	char *devnum;
	int ret;

	if (argc < 2)
		return CMD_RET_USAGE;

	usb_controller = argv[1];
	controller_index = simple_strtoul(usb_controller, NULL, 0);

	if (argc >= 4) {
		devtype = argv[2];
		devnum  = argv[3];
	} else {
		return CMD_RET_USAGE;
	}
	dev_index = simple_strtoul(devnum, NULL, 0);
	rockusb_dev_init(devtype, dev_index);
	rockusb_consume_bootonce_bcb(devtype, dev_index);

	ret = udc_device_get_by_index(controller_index, &udc);
	if (ret) {
		printf("USB init failed: %d\n", ret);
		return CMD_RET_FAILURE;
	}

	g_dnl_clear_detach();
	ret = g_dnl_register("usb_dnl_rockusb");
	if (ret)
		return CMD_RET_FAILURE;

	if (!g_dnl_board_usb_cable_connected()) {
		puts("\rUSB cable not detected, Command exit.\n");
		ret = CMD_RET_FAILURE;
		goto exit;
	}

	while (1) {
		if (g_dnl_detach())
			break;
		if (ctrlc())
			break;
		dm_usb_gadget_handle_interrupts(udc);
		rockusb_poll();
	}
	ret = CMD_RET_SUCCESS;

exit:
	g_dnl_unregister();
	g_dnl_clear_detach();
	udc_device_put(udc);

	return ret;
}

U_BOOT_CMD(rockusb, 4, 1, do_rockusb,
	   "use the rockusb protocol",
	   "<USB_controller> <devtype> <dev[:part]>  e.g. rockusb 0 mmc 0\n"
);
