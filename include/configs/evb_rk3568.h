/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * (C) Copyright 2021 Rockchip Electronics Co., Ltd
 */

#ifndef __EVB_RK3568_H
#define __EVB_RK3568_H

/*
 * stdin has to be named as well when the console is muxed (CONSOLE_MUX
 * with SYS_CONSOLE_IS_IN_ENV): without it the mux falls back to the serial
 * console alone and a video console in stdout stays without text.
 */
#define ROCKCHIP_DEVICE_SETTINGS \
			"stdin=serial,usbkbd\0" \
			"stdout=serial,vidconsole\0" \
			"stderr=serial,vidconsole\0"

#include <configs/rk3568_common.h>

#endif
