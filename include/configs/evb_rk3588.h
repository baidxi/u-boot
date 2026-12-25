/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Copyright (c) 2023 Rockchip Electronics Co., Ltd.
 */

#ifndef __EVB_RK3588_H
#define __EVB_RK3588_H

/*
 * With CONSOLE_MUX the console setup takes all three variables or none:
 * console_init_r() falls back to the serial console alone as soon as one
 * of them is missing, so stdin has to be named as well.
 */
#ifdef CONFIG_ROCKCHIP_BOOTMENU
/*
 * Keep the normal boot flow as default. Holding the volume-up key during
 * boot runs the boot menu instead (process_button_cmds() runs before the
 * autoboot countdown, so no bootdelay is shown on this path).
 */
#define ROCKCHIP_BOOTMENU_ENV_SETTINGS \
	"button_cmd_0_name=VOLUMEUP\0" \
	"button_cmd_0=rockboot_ui\0"
#else
#define ROCKCHIP_BOOTMENU_ENV_SETTINGS
#endif

#define ROCKCHIP_DEVICE_SETTINGS \
	"stdin=serial,usbkbd,button-kbd\0" \
	"stdout=serial,vidconsole\0" \
	"stderr=serial,vidconsole\0" \
	ROCKCHIP_BOOTMENU_ENV_SETTINGS

#include <configs/rk3588_common.h>

#endif
