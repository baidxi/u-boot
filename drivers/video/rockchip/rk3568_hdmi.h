/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Rockchip RK3568/RK3566 HDMI TX
 */

#ifndef __RK3568_HDMI_H
#define __RK3568_HDMI_H

#include <linux/types.h>

struct udevice;

/**
 * rk3568_hdmi_dump() - print the state of the HDMI TX and probe its DDC
 */
void rk3568_hdmi_dump(struct udevice *dev);

#endif /* __RK3568_HDMI_H */
