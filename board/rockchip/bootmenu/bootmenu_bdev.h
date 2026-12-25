/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __ROCKCHIP_BOOTMENU_BDEV_H__
#define __ROCKCHIP_BOOTMENU_BDEV_H__

#include <linux/types.h>

#define ROCKCHIP_BOOTMENU_BDEV_MAX		16
#define ROCKCHIP_BOOTMENU_BDEV_LABEL_LEN	16
#define ROCKCHIP_BOOTMENU_BDEV_IFNAME_LEN	16

/**
 * struct rockchip_bootmenu_bdev - A block device found while scanning
 *
 * @label: device label as derived from boot_targets, e.g. "mmc1"
 * @ifname: block interface name, e.g. "mmc", "usb", "nvme"
 * @devnum: device number on @ifname
 * @parts: number of partitions found in the partition table
 */
struct rockchip_bootmenu_bdev {
	char label[ROCKCHIP_BOOTMENU_BDEV_LABEL_LEN];
	char ifname[ROCKCHIP_BOOTMENU_BDEV_IFNAME_LEN];
	int devnum;
	int parts;
};

/**
 * rockchip_bootmenu_bdev_scan() - Scan block devices from boot_targets
 *
 * The "boot_targets" environment variable is parsed in order. Entries with a
 * device number (e.g. "mmc0", "usb1") only check that device; entries without
 * a number (e.g. "mmc", "nvme", "usb") enumerate all block devices of that
 * interface. Only devices with a readable partition table (at least one
 * partition) are returned, so menu items always get a device whose partition
 * list can be resolved dynamically.
 *
 * @devs: array filled with the devices found, in boot_targets order
 * @max: number of entries in @devs
 * Return: number of devices found (>= 0), or -errno on error
 */
int rockchip_bootmenu_bdev_scan(struct rockchip_bootmenu_bdev *devs, int max);

/**
 * rockchip_bootmenu_bdev_skip_parse() - Parse a skip specification
 *
 * The specification is a space and/or comma separated list. Each entry is:
 *  - a 0-based index into the scanned device list,
 *  - a device label such as "mmc0", or
 *  - an interface name such as "usb" to skip all devices of that interface.
 *
 * @spec: skip specification string (may be NULL or empty)
 * @devs: scanned device list
 * @count: number of entries in @devs
 * @skip: array of @count booleans; matching entries are set to true
 */
void rockchip_bootmenu_bdev_skip_parse(const char *spec,
				       const struct rockchip_bootmenu_bdev *devs,
				       int count, bool *skip);

/**
 * rockchip_bootmenu_bdev_find() - Find a device by index, label or interface
 *
 * @spec: 0-based index, device label (e.g. "mmc0"), or interface name
 *        (e.g. "usb") matching the first non-skipped device
 * @devs: scanned device list
 * @skip: optional skip mask used for interface name lookups (may be NULL)
 * @count: number of entries in @devs
 * Return: index into @devs on success, -ENOENT if not found
 */
int rockchip_bootmenu_bdev_find(const char *spec,
				const struct rockchip_bootmenu_bdev *devs,
				const bool *skip, int count);

/**
 * rockchip_bootmenu_bdev_select() - Pick a device from a scanned list
 *
 * Devices flagged in @skip are ignored. If only one device remains it is
 * returned immediately; if several remain the user is asked to choose one
 * with the boot menu selection UI (serial and/or graphical front-end).
 *
 * @devs: scanned device list
 * @count: number of entries in @devs
 * @skip: optional skip mask (may be NULL for none)
 * @title: title shown in the selection menu
 * @selected: returns the selected device
 * Return: 0 on success, -ECANCELED if the user cancelled the menu, -ENODEV
 * if no usable device remains, other -errno on error
 */
int rockchip_bootmenu_bdev_select(const struct rockchip_bootmenu_bdev *devs,
				  int count, const bool *skip,
				  const char *title,
				  const struct rockchip_bootmenu_bdev **selected);

/**
 * rockchip_bootmenu_bdev_pick() - Scan, filter and select a block device
 *
 * Convenience helper for board menu items. It scans boot_targets, applies the
 * skip specification from @skip_env, honours a forced device from @dev_env,
 * and otherwise calls rockchip_bootmenu_bdev_select().
 *
 * @devs: array used for scanning
 * @max: number of entries in @devs (at most ROCKCHIP_BOOTMENU_BDEV_MAX)
 * @title: title shown in the selection menu when several devices remain
 * @skip_env: environment variable holding the skip specification, e.g.
 *            "fastboot_skip"; NULL to disable skipping
 * @dev_env: environment variable forcing a device by index, label or
 *           interface, e.g. "fastboot_dev"; NULL to disable forcing
 * @selected: returns the selected device
 * Return: 0 on success, -ECANCELED if the user cancelled the menu, -ENODEV
 * if no usable device remains, -ENOENT if a forced device was not found,
 * other -errno on error
 */
int rockchip_bootmenu_bdev_pick(struct rockchip_bootmenu_bdev *devs, int max,
				const char *title, const char *skip_env,
				const char *dev_env,
				const struct rockchip_bootmenu_bdev **selected);

#endif /* __ROCKCHIP_BOOTMENU_BDEV_H__ */
