/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Rockchip RK3588 Video Output Processor (VOP2) registers.
 *
 * Register offsets and bit fields are the ones used by the Linux driver in
 * drivers/gpu/drm/rockchip/rockchip_drm_vop2.h and rockchip_vop2_reg.c.
 */

#ifndef __RK3588_VOP_H
#define __RK3588_VOP_H

#include <linux/bitops.h>
#include <linux/types.h>

#include <dt-bindings/soc/rockchip,vop2.h>

#define RK3588_VOP_NUM_VPS		4

/* VERSION_INFO: major << 24 | minor << 16 | build */
#define RK3588_VOP_VERSION		0x40176786

/* Highest DCLK rate the VOP can run at */
#define RK3588_VOP_DCLK_MAX		600000000

/* System registers */
#define RK3588_VOP_REG_CFG_DONE		0x000
#define RK3588_VOP_VERSION_INFO		0x004
#define RK3588_VOP_SYS_AUTO_GATING_CTRL	0x008
#define RK3588_VOP_DSP_IF_EN		0x028
#define RK3588_VOP_DSP_IF_CTRL		0x02c
#define RK3588_VOP_DSP_IF_POL		0x030
#define RK3588_VOP_SYS_PD_CTRL		0x034
#define RK3588_VOP_VP_LINE_FLAG(vp)	(0x70 + (vp) * 4)

/* REG_CFG_DONE: config-done strobe for a video port (write mask in [19:16]) */
#define RK3588_VOP_CFG_DONE_EN		BIT(15)
#define RK3588_VOP_CFG_DONE_VP(vp)	(BIT(vp) | (BIT(vp) << 16))

#define RK3588_VOP_AUTO_GATING_EN		BIT(31)

/* SYS_PD_CTRL: set bits power the Cluster/Esmart blocks down */
#define RK3588_VOP_PD_ALL			(GENMASK(3, 0) | BIT(7))

/* DSP_IF_EN */
#define RK3588_VOP_IF_EN_DP0		BIT(0)
#define RK3588_VOP_IF_EN_DP1		BIT(1)
#define RK3588_VOP_IF_EN_EDP0		BIT(2)
#define RK3588_VOP_IF_EN_HDMI0		BIT(3)
#define RK3588_VOP_IF_EN_EDP1		BIT(4)
#define RK3588_VOP_IF_EN_HDMI1		BIT(5)
#define RK3588_VOP_IF_EN_MIPI0		BIT(6)
#define RK3588_VOP_IF_EN_MIPI1		BIT(7)
#define RK3588_VOP_IF_DP0_MUX		GENMASK(13, 12)
#define RK3588_VOP_IF_DP1_MUX		GENMASK(15, 14)
#define RK3588_VOP_IF_EDP_HDMI0_MUX	GENMASK(17, 16)
#define RK3588_VOP_IF_EDP_HDMI1_MUX	GENMASK(19, 18)
#define RK3588_VOP_IF_MIPI0_MUX		BIT(20)
#define RK3588_VOP_IF_MIPI1_MUX		GENMASK(22, 21)

/* DSP_IF_CTRL */
#define RK3588_VOP_IF_EDP_HDMI0_DCLK_DIV	GENMASK(17, 16)
#define RK3588_VOP_IF_EDP_HDMI0_PCLK_DIV	BIT(18)
#define RK3588_VOP_IF_EDP_HDMI1_DCLK_DIV	GENMASK(21, 20)
#define RK3588_VOP_IF_EDP_HDMI1_PCLK_DIV	BIT(22)
#define RK3588_VOP_IF_MIPI0_PCLK_DIV		GENMASK(25, 24)
#define RK3588_VOP_IF_MIPI1_PCLK_DIV		GENMASK(27, 26)

/* DSP_IF_POL */
#define RK3588_VOP_IF_POL_CFG_DONE_IMD		BIT(28)

/*
 * VOP_GRF_VOP_CON2: which transmitter uses the pins of the HDMI TX/eDP
 * combo PHY, the HDMI TX or the eDP TX. The video port enables and routes
 * the shared interface in DSP_IF_EN either way.
 */
#define RK3588_VOP_GRF_CON2			0x008
#define RK3588_VOP_GRF_EDP0_MODE		BIT(0)
#define RK3588_VOP_GRF_HDMI0_MODE		BIT(1)
#define RK3588_VOP_GRF_EDP1_MODE		BIT(3)
#define RK3588_VOP_GRF_HDMI1_MODE		BIT(4)

/* Video port registers, relative to the video port base */
#define RK3588_VP_BASE(vp)		(0x0c00 + (vp) * 0x100)
#define RK3588_VP_SIZE			0x100
#define RK3588_VP_DSP_CTRL		0x00
#define RK3588_VP_MIPI_CTRL		0x04
#define RK3588_VP_CLK_CTRL		0x0c
#define RK3588_VP_DSP_BG			0x2c
#define RK3588_VP_PRE_SCAN_HTIMING		0x30
#define RK3588_VP_POST_DSP_HACT_INFO		0x34
#define RK3588_VP_POST_DSP_VACT_INFO		0x38
#define RK3588_VP_POST_SCL_FACTOR_YRGB		0x3c
#define RK3588_VP_POST_SCL_CTRL		0x40
#define RK3588_VP_DSP_HTOTAL_HS_END		0x48
#define RK3588_VP_DSP_HACT_ST_END		0x4c
#define RK3588_VP_DSP_VTOTAL_VS_END		0x50
#define RK3588_VP_DSP_VACT_ST_END		0x54

/* VP_CLK_CTRL: log2 of the ratio to the video port core clock */
#define RK3588_VP_CLK_CTRL_DCLK_CORE_DIV	GENMASK(1, 0)
#define RK3588_VP_CLK_CTRL_DCLK_OUT_DIV		GENMASK(3, 2)

/* VP_DSP_CTRL */
#define RK3588_VP_DSP_CTRL_STANDBY			BIT(31)
#define RK3588_VP_DSP_CTRL_DSP_LUT_EN			BIT(28)
#define RK3588_VP_DSP_CTRL_DITHER_DOWN_SEL		GENMASK(19, 18)
#define RK3588_VP_DSP_CTRL_DITHER_DOWN_EN		BIT(17)
#define RK3588_VP_DSP_CTRL_PRE_DITHER_DOWN_EN		BIT(16)
#define RK3588_VP_DSP_CTRL_CORE_DCLK_DIV		BIT(4)
#define RK3588_VP_DSP_CTRL_OUT_MODE			GENMASK(3, 0)
/*
 * The MIPI DSI controllers and the RK3568 eDP TX take P888 (24 bit
 * components), the RK3588 eDP TX and the RK3568 HDMI TX take AAAA (10 bit).
 */
#define RK3588_VP_OUT_MODE_P888				0
#define RK3588_VP_OUT_MODE_AAAA				15

#define RK3588_VP_POST_SCL_CTRL_VSCALEDOWN		BIT(1)
#define RK3588_VP_POST_SCL_CTRL_HSCALEDOWN		BIT(0)

/* Overlay registers */
#define RK3588_VOP_OVL_CTRL			0x600
#define RK3588_VOP_OVL_LAYER_SEL		0x604
#define RK3588_VOP_OVL_PORT_SEL		0x608
#define RK3588_VOP_CLUSTER0_MIX_SRC_COLOR_CTRL	0x610
#define RK3588_VOP_CLUSTER0_MIX_DST_COLOR_CTRL	0x614
#define RK3588_VOP_CLUSTER0_MIX_SRC_ALPHA_CTRL	0x618
#define RK3588_VOP_CLUSTER0_MIX_DST_ALPHA_CTRL	0x61c
#define RK3588_VOP_VP_BG_MIX_CTRL(vp)		(0x6e0 + (vp) * 4)
#define RK3588_VOP_CLUSTER_DLY_NUM		0x6f0

#define RK3588_VOP_OVL_CTRL_LAYSEL_REGDONE_SEL	GENMASK(31, 30)
#define RK3588_VOP_OVL_CTRL_LAYSEL_REGDONE_IMD	BIT(28)
#define RK3588_VOP_OVL_CTRL_YUV_MODE(vp)	BIT(vp)

#define RK3588_VOP_VP_BG_MIX_CTRL_BG_DLY	GENMASK(31, 24)

/*
 * OVL_LAYER_SEL: per layer a four bit stride holding the id of the window
 * shown in a field of RK3588_VOP_LAYER_SEL_WIDTH (RK3588) or three bits
 * (RK3568).
 */
#define RK3588_VOP_NUM_LAYERS		8
#define RK3588_VOP_LAYER_SEL_SHIFT(layer)	((layer) * 4)
#define RK3588_VOP_LAYER_SEL(layer, win)	((win) << ((layer) * 4))
#define RK3588_VOP_LAYER_SEL_WIDTH		4

/*
 * OVL_PORT_SEL: bits 16..31 hold the video port each window is attached to,
 * two bits each: the Cluster windows from bit 16 (RK3588 four, RK3568 two),
 * the Esmart and Smart windows from bit 24. Bits 0..15 hold the last layer
 * owned by video port 0..3 (four bits each). The last layer field of a
 * video port without layers is fixed to 8.
 */
#define RK3588_VOP_PORT_NO_LAYERS	8

/* Fields shared by the Cluster mixer colour and alpha control registers */
#define RK3588_VOP_MIX_COLOR_MODE		BIT(0)		/* 1: pre-multiplied with the pixel alpha */
#define RK3588_VOP_MIX_ALPHA_MODE		BIT(1)		/* 1: inverted alpha */
#define RK3588_VOP_MIX_BLEND_MODE		GENMASK(3, 2)
#define RK3588_VOP_MIX_ALPHA_CAL_MODE		BIT(4)
#define RK3588_VOP_MIX_FACTOR_MODE		GENMASK(7, 5)
#define RK3588_VOP_MIX_ALPHA_EN			BIT(8)
#define RK3588_VOP_MIX_SRC_DST_SWAP		BIT(9)
#define RK3588_VOP_MIX_GLB_ALPHA		GENMASK(23, 16)

#define RK3588_VOP_CLUSTER_DLY_NUM_CLUSTER0_0	GENMASK(7, 0)
#define RK3588_VOP_CLUSTER_DLY_NUM_CLUSTER0_1	GENMASK(15, 8)

/*
 * Cluster0 window, the single primary window of the RK3588. The other
 * windows start at 0x200 steps (Cluster1 0x1200, Cluster2 0x1400, ...).
 */
#define RK3588_VOP_WIN_CLUSTER0_BASE		0x1000
#define RK3588_VOP_WIN_SIZE			0x200
#define RK3588_VOP_WIN_CTRL0			0x00
#define RK3588_VOP_WIN_CTRL1			0x04
#define RK3588_VOP_WIN_CTRL2			0x08
#define RK3588_VOP_WIN_YRGB_MST			0x10
#define RK3588_VOP_WIN_CBR_MST			0x14
#define RK3588_VOP_WIN_VIR			0x18
#define RK3588_VOP_WIN_ACT_INFO			0x20
#define RK3588_VOP_WIN_DSP_INFO			0x24
#define RK3588_VOP_WIN_DSP_ST			0x28
#define RK3588_VOP_WIN_SCL_FACTOR_YRGB		0x30
#define RK3588_VOP_WIN_TRANSFORM_OFFSET		0x3c
#define RK3588_VOP_WIN_AFBCD_ROTATE_MODE	0x54
#define RK3588_VOP_WIN_AFBCD_CTRL		0x6c
#define RK3588_VOP_CLUSTER_CTRL			0x100

/* WIN_CTRL0 */
#define RK3588_VOP_WIN_CTRL0_EN			BIT(0)
#define RK3588_VOP_WIN_CTRL0_FORMAT		GENMASK(5, 1)
#define RK3588_VOP_WIN_FORMAT_ARGB8888		0
#define RK3588_VOP_WIN_CTRL0_Y2R_EN		BIT(8)
#define RK3588_VOP_WIN_CTRL0_R2Y_EN		BIT(9)
#define RK3588_VOP_WIN_CTRL0_CSC_MODE		GENMASK(11, 10)
#define RK3588_VOP_WIN_CTRL0_RB_SWAP		BIT(14)
#define RK3588_VOP_WIN_CTRL0_DITHER_UP		BIT(18)
#define RK3588_VOP_WIN_CTRL0_YUV_CLIP		BIT(19)

/* WIN_CTRL1: scaling, all zero for a 1:1 window */
#define RK3588_VOP_WIN_CTRL1_BIC_COE_SEL		GENMASK(3, 2)
#define RK3588_VOP_WIN_CTRL1_YRGB_HOR_SCL_MODE	GENMASK(13, 12)
#define RK3588_VOP_WIN_CTRL1_YRGB_VER_SCL_MODE	GENMASK(15, 14)
#define RK3588_VOP_WIN_CTRL1_VSD_YRGB_GT2		BIT(28)
#define RK3588_VOP_WIN_CTRL1_VSD_YRGB_GT4		BIT(29)

/* WIN_CTRL2: AXI read ids */
#define RK3588_VOP_WIN_CTRL2_AXI_YRGB_R_ID	GENMASK(3, 0)
#define RK3588_VOP_WIN_CTRL2_AXI_UV_R_ID	GENMASK(8, 5)

/* WIN_VIR: virtual width (stride) in 32 bit words */
#define RK3588_VOP_WIN_VIR_YRGB		GENMASK(15, 0)

/* WIN_AFBCD_ROTATE_MODE */
#define RK3588_VOP_WIN_AFBCD_ROTATE_90		BIT(0)
#define RK3588_VOP_WIN_AFBCD_ROTATE_270		BIT(1)
#define RK3588_VOP_WIN_AFBCD_XMIRROR		BIT(2)
#define RK3588_VOP_WIN_AFBCD_YMIRROR		BIT(3)

/* WIN_AFBCD_CTRL */
#define RK3588_VOP_WIN_AFBCD_FORMAT		GENMASK(6, 2)
#define RK3588_VOP_WIN_AFBCD_HALF_BLOCK_EN	BIT(7)
#define RK3588_VOP_WIN_AFBCD_BLOCK_SPLIT_EN	BIT(8)
#define RK3588_VOP_WIN_AFBCD_RB_SWAP		BIT(9)
#define RK3588_VOP_WIN_AFBCD_UV_SWAP		BIT(10)

/* CLUSTER_CTRL */
#define RK3588_VOP_CLUSTER_CTRL_ENABLE		BIT(0)
#define RK3588_VOP_CLUSTER_CTRL_AFBC_ENABLE	BIT(1)
#define RK3588_VOP_CLUSTER_CTRL_LB_MODE	GENMASK(7, 4)
#define RK3588_VOP_CLUSTER_CTRL_AXI_BUS_ID	BIT(13)

#endif /* __RK3588_VOP_H */
