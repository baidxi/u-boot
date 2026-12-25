// SPDX-License-Identifier: GPL-2.0+
/*
 * Block device helpers for the Rockchip boot menu.
 *
 * Scans block devices in boot_targets order, reads their partition tables,
 * and implements the skip / forced-device / selection logic shared by board
 * specific menu items such as fastboot.
 */

#include <config.h>
#include <blk.h>
#include <env.h>
#include <malloc.h>
#include <part.h>
#include <stdio.h>
#include <vsprintf.h>
#include <linux/ctype.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>

#include "bootmenu.h"
#include "bootmenu_bdev.h"

#define BDEV_SCAN_MAX_DEVNUM	16

static bool bdev_all_digits(const char *str)
{
	if (!str || !*str)
		return false;

	for (; *str; str++)
		if (!isdigit(*str))
			return false;

	return true;
}

/*
 * Split a boot_targets entry into a block interface name.
 * Return: device number (>= 0), -1 when the entry has no trailing number, or
 * a negative error code for entries that are not block devices.
 */
static int bdev_target_to_ifname(const char *target, char *ifname,
				 size_t ifname_size)
{
	const char *end;
	long seq;
	int len;

	seq = trailing_strtoln_end(target, NULL, &end);
	len = end - target;
	if (len <= 0 || len >= (int)ifname_size)
		return -EINVAL;

	memcpy(ifname, target, len);
	ifname[len] = '\0';

	if (!strcmp(ifname, "ahci")) {
		strlcpy(ifname, "sata", ifname_size);
	} else if (!strcmp(ifname, "pxe") || !strcmp(ifname, "dhcp") ||
		   !strcmp(ifname, "net") || !strcmp(ifname, "ethernet") ||
		   !strcmp(ifname, "spi") || !strcmp(ifname, "spi_flash")) {
		/* Not a block device */
		return -EOPNOTSUPP;
	}

	return seq;
}

static int bdev_scan_part_table(struct blk_desc *desc, int *partsp)
{
	struct disk_partition info;
	int p, count = 0;

	part_init(desc);

	for (p = 1; p <= MAX_SEARCH_PARTITIONS; p++) {
		if (part_get_info(desc, p, &info))
			continue;
		count++;
	}

	*partsp = count;

	return count ? 0 : -ENOENT;
}

static int bdev_add(struct rockchip_bootmenu_bdev *devs, int max, int *countp,
		    const char *label, const char *ifname, int devnum)
{
	struct blk_desc *desc;
	int i, parts = 0;
	int ret;

	if (!label || !label[0])
		return -EINVAL;

	for (i = 0; i < *countp; i++) {
		if (!strcmp(devs[i].label, label))
			return 0;
	}

	if (*countp >= max)
		return -ENOSPC;

	desc = blk_get_dev(ifname, devnum);
	if (!desc || desc->hwpart)
		return -ENODEV;

	ret = bdev_scan_part_table(desc, &parts);
	if (ret) {
		printf("bootmenu: skipping %s (no partition table)\n", label);
		return ret;
	}

	memset(&devs[*countp], 0, sizeof(devs[0]));
	strlcpy(devs[*countp].label, label, sizeof(devs[*countp].label));
	strlcpy(devs[*countp].ifname, ifname, sizeof(devs[*countp].ifname));
	devs[*countp].devnum = devnum;
	devs[*countp].parts = parts;
	(*countp)++;

	return 0;
}

int rockchip_bootmenu_bdev_scan(struct rockchip_bootmenu_bdev *devs, int max)
{
	const char *targets;
	char *list, *p, *tok;
	int count = 0;

	if (!devs || max <= 0)
		return -EINVAL;
	if (max > ROCKCHIP_BOOTMENU_BDEV_MAX)
		max = ROCKCHIP_BOOTMENU_BDEV_MAX;

	targets = env_get("boot_targets");
	if (!targets || !*targets) {
		printf("bootmenu: boot_targets not set, scanning mmc\n");
		targets = "mmc";
	}

	list = strdup(targets);
	if (!list)
		return -ENOMEM;

	p = list;
	while ((tok = strsep(&p, " \t\r\n")) != NULL) {
		char ifname[ROCKCHIP_BOOTMENU_BDEV_IFNAME_LEN];
		char label[ROCKCHIP_BOOTMENU_BDEV_LABEL_LEN + 8];
		int devnum, n;

		if (!*tok)
			continue;

		devnum = bdev_target_to_ifname(tok, ifname, sizeof(ifname));
		if (devnum == -EINVAL || devnum == -EOPNOTSUPP)
			continue;

		if (devnum >= 0) {
			bdev_add(devs, max, &count, tok, ifname, devnum);
			continue;
		}

		for (n = 0; n < BDEV_SCAN_MAX_DEVNUM; n++) {
			snprintf(label, sizeof(label), "%s%d", ifname, n);
			if (bdev_add(devs, max, &count, label, ifname,
				     n) == -ENOSPC)
				break;
		}
	}

	free(list);

	return count;
}

void rockchip_bootmenu_bdev_skip_parse(const char *spec,
				       const struct rockchip_bootmenu_bdev *devs,
				       int count, bool *skip)
{
	char *list, *p, *tok;
	int i;

	if (!spec || !*spec || !devs || !skip || count <= 0)
		return;

	list = strdup(spec);
	if (!list)
		return;

	p = list;
	while ((tok = strsep(&p, " ,\t\r\n")) != NULL) {
		if (!*tok)
			continue;

		if (bdev_all_digits(tok)) {
			int idx = simple_strtoul(tok, NULL, 10);

			if (idx >= 0 && idx < count)
				skip[idx] = true;
			continue;
		}

		for (i = 0; i < count; i++) {
			if (!strcmp(tok, devs[i].label) ||
			    !strcmp(tok, devs[i].ifname))
				skip[i] = true;
		}
	}

	free(list);
}

int rockchip_bootmenu_bdev_find(const char *spec,
				const struct rockchip_bootmenu_bdev *devs,
				const bool *skip, int count)
{
	int i;

	if (!spec || !*spec || !devs || count <= 0)
		return -ENOENT;

	if (bdev_all_digits(spec)) {
		int idx = simple_strtoul(spec, NULL, 10);

		if (idx >= 0 && idx < count)
			return idx;
		return -ENOENT;
	}

	for (i = 0; i < count; i++) {
		if (!strcmp(spec, devs[i].label))
			return i;
	}

	for (i = 0; i < count; i++) {
		if ((!skip || !skip[i]) && !strcmp(spec, devs[i].ifname))
			return i;
	}

	return -ENOENT;
}

int rockchip_bootmenu_bdev_select(const struct rockchip_bootmenu_bdev *devs,
				  int count, const bool *skip,
				  const char *title,
				  const struct rockchip_bootmenu_bdev **selected)
{
	const char *labels[ROCKCHIP_BOOTMENU_BDEV_MAX];
	char labelbuf[ROCKCHIP_BOOTMENU_BDEV_MAX][48];
	int order[ROCKCHIP_BOOTMENU_BDEV_MAX];
	int i, n = 0, ret;

	if (!devs || count <= 0 || count > ROCKCHIP_BOOTMENU_BDEV_MAX ||
	    !selected)
		return -EINVAL;

	*selected = NULL;

	for (i = 0; i < count; i++) {
		if (skip && skip[i])
			continue;
		order[n++] = i;
	}

	if (!n)
		return -ENODEV;

	if (n == 1) {
		*selected = &devs[order[0]];
		return 0;
	}

	for (i = 0; i < n; i++) {
		const struct rockchip_bootmenu_bdev *dev = &devs[order[i]];

		snprintf(labelbuf[i], sizeof(labelbuf[i]),
			 "[%d] %s (%d partitions)", order[i], dev->label,
			 dev->parts);
		labels[i] = labelbuf[i];
	}

	ret = rockchip_bootmenu_choose(title ? title : "Select device",
				       labels, n, 0);
	if (ret == -ECANCELED)
		return -ECANCELED;
	if (ret < 0)
		return ret;

	*selected = &devs[order[ret]];

	return 0;
}

int rockchip_bootmenu_bdev_pick(struct rockchip_bootmenu_bdev *devs, int max,
				const char *title, const char *skip_env,
				const char *dev_env,
				const struct rockchip_bootmenu_bdev **selected)
{
	bool skip[ROCKCHIP_BOOTMENU_BDEV_MAX];
	const char *spec;
	int count, sel;

	if (!devs || max <= 0 || !selected)
		return -EINVAL;
	if (max > ROCKCHIP_BOOTMENU_BDEV_MAX)
		max = ROCKCHIP_BOOTMENU_BDEV_MAX;

	memset(skip, 0, sizeof(skip));

	count = rockchip_bootmenu_bdev_scan(devs, max);
	if (count <= 0)
		return count ? count : -ENODEV;

	if (skip_env) {
		spec = env_get(skip_env);
		if (spec && *spec)
			rockchip_bootmenu_bdev_skip_parse(spec, devs, count,
							  skip);
	}

	if (dev_env) {
		spec = env_get(dev_env);
		if (spec && *spec) {
			sel = rockchip_bootmenu_bdev_find(spec, devs, skip,
							  count);
			if (sel < 0)
				return sel;
			*selected = &devs[sel];
			return 0;
		}
	}

	return rockchip_bootmenu_bdev_select(devs, count, skip, title,
					     selected);
}
