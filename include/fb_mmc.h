/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Copyright 2014 Broadcom Corporation.
 */

#ifndef _FB_MMC_H_
#define _FB_MMC_H_

#include <linux/types.h>

struct blk_desc;
struct disk_partition;

/**
 * fastboot_blk_set_dev() - Select the block device used by fastboot
 *
 * @ifname: block interface name, e.g. "mmc", "usb", "nvme"
 * @devnum: device number on that interface
 * Return: 0 on success, -EINVAL on invalid arguments
 */
int fastboot_blk_set_dev(const char *ifname, int devnum);

/**
 * fastboot_blk_get_ifname() - Get the block interface used by fastboot
 *
 * Return: the interface selected with fastboot_blk_set_dev(), or "mmc" if
 * none was selected
 */
const char *fastboot_blk_get_ifname(void);

/**
 * fastboot_blk_get_devnum() - Get the block device number used by fastboot
 *
 * Return: the device number selected with fastboot_blk_set_dev(), or
 * CONFIG_FASTBOOT_FLASH_MMC_DEV if none was selected
 */
int fastboot_blk_get_devnum(void);

/**
 * fastboot_mmc_get_dev() - Get the MMC device number used by fastboot
 *
 * Return: the MMC device number selected with fastboot_mmc_set_dev(), or
 * CONFIG_FASTBOOT_FLASH_MMC_DEV if none was selected; -ENODEV if a
 * non-MMC block device was selected with fastboot_blk_set_dev()
 */
int fastboot_mmc_get_dev(void);

/**
 * fastboot_mmc_set_dev() - Select the MMC device used by fastboot
 *
 * @devnum: MMC device number to use for partition lookups and writes
 * Return: 0
 */
int fastboot_mmc_set_dev(int devnum);

/**
 * fastboot_mmc_get_part_info() - Lookup eMMC partion by name
 *
 * @part_name: Named partition to lookup
 * @dev_desc: Pointer to returned blk_desc pointer
 * @part_info: Pointer to returned struct disk_partition
 * @response: Pointer to fastboot response buffer
 */
int fastboot_mmc_get_part_info(const char *part_name,
			       struct blk_desc **dev_desc,
			       struct disk_partition *part_info,
			       char *response);

/**
 * fastboot_mmc_flash_write() - Write image to eMMC for fastboot
 *
 * @cmd: Named partition to write image to
 * @download_buffer: Pointer to image data
 * @download_bytes: Size of image data
 * @response: Pointer to fastboot response buffer
 */
void fastboot_mmc_flash_write(const char *cmd, void *download_buffer,
			      u32 download_bytes, char *response);
/**
 * fastboot_mmc_flash_erase() - Erase eMMC for fastboot
 *
 * @cmd: Named partition to erase
 * @response: Pointer to fastboot response buffer
 */
void fastboot_mmc_erase(const char *cmd, char *response);
#endif
