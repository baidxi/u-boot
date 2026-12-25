/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __ROCKCHIP_BOOTMENU_H__
#define __ROCKCHIP_BOOTMENU_H__

#include <config.h>

#include "bootmenu_bdev.h"

#define ROCKCHIP_BOOTMENU_NAME_LEN	32

/*
 * Return this from a menu item callback to leave the boot menu normally and
 * return to the U-Boot console.
 */
#define ROCKCHIP_BOOTMENU_RET_EXIT	0x100

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI_WIDTH
#define ROCKCHIP_BOOTMENU_TITLE_LEN	CONFIG_ROCKCHIP_BOOTMENU_TUI_WIDTH
#else
#define ROCKCHIP_BOOTMENU_TITLE_LEN	32
#endif

struct rockchip_bootmenu_item {
	char title[ROCKCHIP_BOOTMENU_TITLE_LEN];
	int index;
	struct rockchip_bootmenu_item *next;
	struct rockchip_bootmenu_item *pre;
	int (*callback)(int argc, char *const argv[]);
};

struct rockchip_bootmenu {
	char name[ROCKCHIP_BOOTMENU_NAME_LEN];
	struct rockchip_bootmenu_item *item;
	int selected;
};

int rockchip_bootmenu_init(struct rockchip_bootmenu **menu, const char *name,
			   int len);
int rockchip_bootmenu_add_top_item(struct rockchip_bootmenu *menu,
				   struct rockchip_bootmenu_item *item);
void rockchip_bootmenu_show(void);

/*
 * Show a list of choices on the serial and/or graphical front-ends and wait
 * for the user to select one.
 *
 * @title: Title shown above the choices
 * @labels: Array of @count choice strings
 * @count: Number of choices
 * @selected: Initially selected choice (0-based)
 * Return: selected index, or -ECANCELED if the user quit
 */
int rockchip_bootmenu_choose(const char *title, const char *const *labels,
			     int count, int selected);

#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
void rockchip_bootmenu_gfx_show(struct rockchip_bootmenu *menu);
void rockchip_bootmenu_gfx_message(const char *title, const char *message);
void rockchip_bootmenu_gfx_choose(const char *title, const char *const *labels,
				  int count, int selected);
void rockchip_bootmenu_gfx_choose_exit(void);
void rockchip_bootmenu_gfx_exit(void);
#endif

#ifdef CONFIG_ROCKCHIP_BOOTMENU_USB_SERIAL
int rockchip_bootmenu_usb_serial(int argc, char *const argv[]);
#endif

#ifdef CONFIG_ROCKCHIP_BOOTMENU_FASTBOOT
int rockchip_bootmenu_fastboot(int argc, char *const argv[]);
#endif

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
void rockchip_bootmenu_tui_show(struct rockchip_bootmenu *menu);
void rockchip_bootmenu_tui_message(const char *title, const char *message);
void rockchip_bootmenu_tui_choose(const char *title,
				  const char *const *labels, int count,
				  int selected);
#endif

#endif /* __ROCKCHIP_BOOTMENU_H__ */
