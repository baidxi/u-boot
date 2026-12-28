/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Rockchip RK3568/RK3566 Video Output Processor (VOP2) registers.
 *
 * The RK3568 VOP2 has the register layout of the RK3588 one in
 * rk3588_vop.h for everything the driver programs: the system, video
 * port, overlay and Cluster window registers with their bit fields.
 * The registers that differ are listed here; the offsets and fields are
 * the ones used by the Linux driver in
 * drivers/gpu/drm/rockchip/rockchip_drm_vop2.h.
 */

#ifndef __RK3568_VOP_H
#define __RK3568_VOP_H

#include "rk3588_vop.h"

#define RK3568_VOP_NUM_VPS		3

/* VERSION_INFO: major << 24 | minor << 16 | svnbuild */
#define RK3568_VOP_VERSION		0x40158023

/*
 * VOP2_SYS_DSP_INFACE_EN: the interfaces the driver drives, with the mux that
 * selects their video port.
 */
#define RK3568_VOP_IF_EN_HDMI		BIT(1)
#define RK3568_VOP_IF_HDMI_MUX		GENMASK(11, 10)
#define RK3568_VOP_IF_EN_EDP		BIT(3)
#define RK3568_VOP_IF_EDP_MUX		GENMASK(15, 14)

/*
 * VOP2_SYS_DSP_INFACE_POL, HDMI and eDP pins: out of reset the interfaces
 * drive the syncs negative, the bits select positive ones.  DE keeps its
 * reset setting.
 */
#define RK3568_VOP_IF_POL_HDMI_PIN		GENMASK(6, 4)
#define RK3568_VOP_IF_POL_HSYNC_POSITIVE	BIT(4)
#define RK3568_VOP_IF_POL_VSYNC_POSITIVE	BIT(5)
#define RK3568_VOP_IF_POL_EDP_PIN		GENMASK(13, 12)
#define RK3568_VOP_IF_POL_EDP_HSYNC_POSITIVE	BIT(12)
#define RK3568_VOP_IF_POL_EDP_VSYNC_POSITIVE	BIT(13)

/*
 * Esmart0 window, the primary plane of the Linux driver and the vendor
 * U-Boot: its id in the 3 bit fields of VOP2_OVL_LAYER_SEL and its registers.
 */
#define RK3568_VOP_ESMART0_LAYER_SEL_ID		2
#define RK3568_VOP_ESMART0_BASE			0x1800
#define RK3568_VOP_ESMART_REGION0_MST_CTL	0x10
#define RK3568_VOP_ESMART_REGION0_FMT		GENMASK(5, 1)
#define RK3568_VOP_ESMART_FMT_ARGB8888		0
#define RK3568_VOP_ESMART_REGION0_EN		BIT(0)
#define RK3568_VOP_ESMART_REGION0_MST_YRGB	0x14
#define RK3568_VOP_ESMART_REGION0_VIR		0x1c
#define RK3568_VOP_ESMART_REGION0_ACT_INFO	0x20
#define RK3568_VOP_ESMART_REGION0_DSP_INFO	0x24
#define RK3568_VOP_ESMART_REGION0_DSP_OFFSET	0x28
#define RK3568_VOP_ESMART_REGION0_SCL_CTRL	0x30

/* VOP2_SMART_DLY_NUM: layer delay of the Esmart0 window on video port 0 */
#define RK3568_VOP_SMART_DLY_NUM		0x6f8
#define RK3568_VOP_SMART_DLY_ESMART0		GENMASK(7, 0)
#define RK3568_VOP_ESMART0_DLY			20

/*
 * PMU power gate control: bit 7 powers the video output domain down
 * while it is set.  The registers use the hiword write mask.
 */
#define RK3568_PMU_BASE			0xfdd90000
#define RK3568_PMU_PWR_GATE_SFTCON	0xa0
#define RK3568_PMU_PD_VO_DWN_ENA	BIT(7)

#endif /* __RK3568_VOP_H */
