/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * Rockchip RK3588/RK3568 eDP TX controller registers.
 *
 * Register offsets and bit fields follow chapter 23 "EDP TX Controller" of
 * the RK3588 TRM and chapter 31 of the RK3568 TRM: both SoCs carry the same
 * Analogix eDP core that the Linux driver drivers/gpu/drm/bridge/analogix/
 * drives; the registers of its analog block, which the TRMs do not list, are
 * taken from that driver.
 */

#ifndef __RK3588_EDP_H
#define __RK3588_EDP_H

#include <linux/bitops.h>
#include <linux/types.h>

#define RK3588_EDP_TX_SW_RESET		0x014
#define RK3588_EDP_RESET_DP_TX		BIT(0)

#define RK3588_EDP_FUNC_EN_1		0x018
#define RK3588_EDP_FUNC_EN_2		0x01c
#define RK3588_EDP_VIDEO_CTL_1		0x020
#define RK3588_EDP_VIDEO_CTL_2		0x024
#define RK3588_EDP_VIDEO_CTL_8		0x03c
#define RK3588_EDP_VIDEO_CTL_10		0x044

/* Video timing of the main stream attributes; the low register of a pair holds bits 7:0 */
#define RK3588_EDP_TOTAL_LINE_CFG_L	0x048
#define RK3588_EDP_TOTAL_LINE_CFG_H	0x04c
#define RK3588_EDP_ACTIVE_LINE_CFG_L	0x050
#define RK3588_EDP_ACTIVE_LINE_CFG_H	0x054
#define RK3588_EDP_V_F_PORCH_CFG	0x058
#define RK3588_EDP_V_SYNC_WIDTH_CFG	0x05c
#define RK3588_EDP_V_B_PORCH_CFG	0x060
#define RK3588_EDP_TOTAL_PIXEL_CFG_L	0x064
#define RK3588_EDP_TOTAL_PIXEL_CFG_H	0x068
#define RK3588_EDP_ACTIVE_PIXEL_CFG_L	0x06c
#define RK3588_EDP_ACTIVE_PIXEL_CFG_H	0x070
#define RK3588_EDP_H_F_PORCH_CFG_L	0x074
#define RK3588_EDP_H_F_PORCH_CFG_H	0x078
#define RK3588_EDP_H_SYNC_CFG_L	0x07c
#define RK3588_EDP_H_SYNC_CFG_H	0x080
#define RK3588_EDP_H_B_PORCH_CFG_L	0x084
#define RK3588_EDP_H_B_PORCH_CFG_H	0x088

/* Analog block */
#define RK3588_EDP_PLL_REG_1		0x0fc
#define RK3588_EDP_BIAS		0x124
#define RK3588_EDP_PD		0x12c
#define RK3588_EDP_ANALOG_CTL_1		0x370
#define RK3588_EDP_ANALOG_CTL_2		0x374
#define RK3588_EDP_ANALOG_CTL_3		0x378
#define RK3588_EDP_PLL_FILTER_CTL_1	0x37c
#define RK3588_EDP_TX_AMP_TUNING_CTL	0x380
#define RK3588_EDP_AUX_HW_RETRY_CTL	0x390
#define RK3588_EDP_PLL_REG_2		0x9e4
#define RK3588_EDP_PLL_REG_3		0x9e8
#define RK3588_EDP_PLL_REG_4		0x9ec
#define RK3588_EDP_PLL_REG_5		0xa00

#define RK3588_EDP_LANE_MAP		0x35c

#define RK3588_EDP_COMMON_INT_STA_1	0x3c4
#define RK3588_EDP_COMMON_INT_STA_2	0x3c8
#define RK3588_EDP_COMMON_INT_STA_3	0x3cc
#define RK3588_EDP_COMMON_INT_STA_4	0x3d0
#define RK3588_EDP_DP_INT_STA		0x3dc
#define RK3588_EDP_COMMON_INT_MASK_1	0x3e0
#define RK3588_EDP_COMMON_INT_MASK_2	0x3e4
#define RK3588_EDP_COMMON_INT_MASK_3	0x3e8
#define RK3588_EDP_COMMON_INT_MASK_4	0x3ec
#define RK3588_EDP_DP_INT_STA_MASK	0x3f8
#define RK3588_EDP_INT_CTL		0x3fc

#define RK3588_EDP_SYS_CTL_1		0x600
#define RK3588_EDP_SYS_CTL_2		0x604
#define RK3588_EDP_SYS_CTL_3		0x608
#define RK3588_EDP_SYS_CTL_4		0x60c
#define RK3588_EDP_PKT_SEND_CTL		0x640
#define RK3588_EDP_DP_HDCP_CTL		0x648

#define RK3588_EDP_LINK_BW_SET		0x680
#define RK3588_EDP_LANE_COUNT_SET	0x684
#define RK3588_EDP_DP_TRAINING_PTN_SET	0x688
#define RK3588_EDP_DP_LN_LINK_TRAINING_CTL(n)	(0x68c + (n) * 4)

#define RK3588_EDP_DP_DEBUG_CTL		0x6c0
#define RK3588_EDP_HPD_DEGLITCH_L	0x6c4
#define RK3588_EDP_HPD_DEGLITCH_H	0x6c8
#define RK3588_EDP_DP_LINK_DEBUG_CTL	0x6e0

#define RK3588_EDP_N_VID_0		0x70c
#define RK3588_EDP_N_VID_1		0x710
#define RK3588_EDP_N_VID_2		0x714
#define RK3588_EDP_PHY_TEST		0x724
#define RK3588_EDP_DP_VIDEO_FIFO_THRD	0x730
#define RK3588_EDP_DP_AUDIO_MARGIN	0x73c
#define RK3588_EDP_M_VID_GEN_FILTER_TH	0x764
#define RK3588_EDP_M_AUD_GEN_FILTER_TH	0x778

#define RK3588_EDP_AUX_CH_STA		0x780
#define RK3588_EDP_AUX_CH_DEFER_CTL	0x788
#define RK3588_EDP_AUX_RX_COMM		0x78c
#define RK3588_EDP_BUFFER_DATA_CTL	0x790
#define RK3588_EDP_AUX_CH_CTL_1		0x794
#define RK3588_EDP_AUX_ADDR_7_0		0x798
#define RK3588_EDP_AUX_ADDR_15_8	0x79c
#define RK3588_EDP_AUX_ADDR_19_16	0x7a0
#define RK3588_EDP_AUX_CH_CTL_2		0x7a4
#define RK3588_EDP_BUF_DATA(n)		(0x7c0 + (n) * 4)

#define RK3588_EDP_SOC_GENERAL_CTL	0x800

/* FUNC_EN_1: a set bit disables the function block */
#define RK3588_EDP_VID_CAP_FUNC_EN_N	BIT(6)
#define RK3588_EDP_VID_FIFO_FUNC_EN_N	BIT(5)
#define RK3588_EDP_AUD_FIFO_FUNC_EN_N	BIT(4)
#define RK3588_EDP_AUD_FUNC_EN_N	BIT(3)
#define RK3588_EDP_HDCP_FUNC_EN_N	BIT(2)
#define RK3588_EDP_SW_FUNC_EN_N		BIT(0)

/* FUNC_EN_2: a set bit disables the function block */
#define RK3588_EDP_SSC_FUNC_EN_N		BIT(7)
#define RK3588_EDP_AUX_FUNC_EN_N		BIT(2)
#define RK3588_EDP_SERDES_FIFO_FUNC_EN_N	BIT(1)
#define RK3588_EDP_LS_CLK_DOMAIN_FUNC_EN_N	BIT(0)

/* VIDEO_CTL_1 */
#define RK3588_EDP_VIDEO_EN		BIT(7)
#define RK3588_EDP_VIDEO_MUTE		BIT(6)

/* VIDEO_CTL_2 */
#define RK3588_EDP_IN_BPC		GENMASK(6, 4)
#define RK3588_EDP_IN_BPC_8		(0x1 << 4)
#define RK3588_EDP_IN_COLOR_F		GENMASK(1, 0)
#define RK3588_EDP_IN_COLOR_F_RGB	(0x0 << 0)

/* VIDEO_CTL_8: thresholds of the horizontal and vertical resolution detection */
#define RK3588_EDP_VID_HRES_TH(x)	(((x) & 0xf) << 4)
#define RK3588_EDP_VID_VRES_TH(x)	(((x) & 0xf) << 0)

/* VIDEO_CTL_10 */
#define RK3588_EDP_F_SEL		BIT(4)		/* 1: video format from registers */
#define RK3588_EDP_INTERACE_SCAN_CFG	BIT(2)
#define RK3588_EDP_VSYNC_POLARITY_CFG	BIT(1)		/* 1: low is active */
#define RK3588_EDP_HSYNC_POLARITY_CFG	BIT(0)		/* 1: low is active */

/* ANALOG_CTL_1 */
#define RK3588_EDP_TX_TERMINAL_CTRL_50_OHM	BIT(4)

/* ANALOG_CTL_2 */
#define RK3588_EDP_SEL_24M		BIT(3)
#define RK3588_EDP_TX_DVDD_BIT_1_0625V	(0x4 << 0)

/* ANALOG_CTL_3 */
#define RK3588_EDP_DRIVE_DVDD_BIT_1_0625V	(0x4 << 5)
#define RK3588_EDP_VCO_BIT_600_MICRO		(0x5 << 0)

/* PLL_REG_1 */
#define RK3588_EDP_REF_CLK_24M		BIT(0)

/* PLL_FILTER_CTL_1 */
#define RK3588_EDP_PD_RING_OSC		BIT(6)
#define RK3588_EDP_AUX_TERMINAL_CTRL_50_OHM	(0x2 << 4)
#define RK3588_EDP_TX_CUR1_2X		BIT(2)
#define RK3588_EDP_TX_CUR_16_MA		(0x3 << 0)

/*
 * LANE_MAP: two bits per physical lane with the number of the logical lane it
 * carries.  A logical lane that no physical lane carries is not sent at all:
 * the link trains lane by lane and looks clean, but the sink cannot decode
 * the stream.  Identity is lane3 = 11, lane2 = 10, lane1 = 01, lane0 = 00.
 */
#define RK3588_EDP_LANE_MAP_IDENTITY	0xe4

/* COMMON_INT_STA_1 */
#define RK3588_EDP_VSYNC_DET		BIT(7)
#define RK3588_EDP_PLL_LOCK_CHG		BIT(6)
#define RK3588_EDP_VID_FORMAT_CHG	BIT(3)
#define RK3588_EDP_VID_CLK_CHG		BIT(1)

/* COMMON_INT_STA_4 */
#define RK3588_EDP_HOTPLUG_CHG		BIT(2)
#define RK3588_EDP_HPD_LOST		BIT(1)
#define RK3588_EDP_PLUG			BIT(0)

/* DP_INT_STA */
#define RK3588_EDP_INT_HPD		BIT(6)
#define RK3588_EDP_RPLY_RECEIV		BIT(1)
#define RK3588_EDP_AUX_ERR		BIT(0)

/* INT_CTL: interrupt pin assertion polarity */
#define RK3588_EDP_INT_POL1		BIT(1)
#define RK3588_EDP_INT_POL0		BIT(0)

/* SYS_CTL_1 */
#define RK3588_EDP_DET_STA		BIT(2)		/* stream clock detected */

/* SYS_CTL_2: CHA_CRI is the threshold of the pixel clock change detection */
#define RK3588_EDP_CHA_CRI(x)		(((x) & 0xf) << 4)
#define RK3588_EDP_CHA_STA		BIT(2)		/* clock frequency changed */
#define RK3588_EDP_CHA_CTRL		BIT(0)

/* SYS_CTL_3 */
#define RK3588_EDP_HPD_STATUS		BIT(6)
#define RK3588_EDP_F_HPD		BIT(5)
#define RK3588_EDP_HPD_CTRL		BIT(4)
#define RK3588_EDP_STRM_VALID		BIT(2)

/* SYS_CTL_4 */
#define RK3588_EDP_ENHANCED		BIT(3)
#define RK3588_EDP_FIX_M_VID		BIT(2)

/* DP_TRAINING_PTN_SET */
#define RK3588_EDP_SCRAMBLING_DISABLE		BIT(5)
#define RK3588_EDP_SW_TRAINING_PATTERN_SET	GENMASK(1, 0)
#define RK3588_EDP_SW_TRAINING_PATTERN_SET_NORMAL	(0x0 << 0)
#define RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN1	(0x1 << 0)
#define RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN2	(0x2 << 0)
#define RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN3	(0x3 << 0)

/* DP_DEBUG_CTL */
#define RK3588_EDP_PLL_LOCK		BIT(4)
#define RK3588_EDP_F_PLL_LOCK		BIT(3)
#define RK3588_EDP_PLL_LOCK_CTRL		BIT(2)

/* PHY_TEST */
#define RK3588_EDP_MACRO_RST		BIT(5)

/*
 * PD: power down of the analog blocks of the controller, a set bit powers a
 * block down.  The TRM does not describe this register; the bits are the ones
 * of the vendor Linux driver (DP_INC_BG, DP_EXP_BG, RK_AUX_PD, RK_PLL_PD and
 * CH0_PD to CH3_PD).
 */
#define RK3588_EDP_PD_BANDGAP		BIT(7)
#define RK3588_EDP_PD_BANDGAP_EXT	BIT(6)
#define RK3588_EDP_AUX_PD		BIT(5)
#define RK3588_EDP_PLL_PD		BIT(4)
#define RK3588_EDP_PD_LANES		GENMASK(3, 0)
#define RK3588_EDP_PD_ALL		0xff

/*
 * AUX_CH_STA: AUX_STATUS codes. RK3588_EDP_AUX_STATUS_NACK is also set by
 * the driver for a NACK or unknown reply code of the sink.
 */
#define RK3588_EDP_AUX_STATUS		GENMASK(3, 0)
#define RK3588_EDP_AUX_STATUS_OK		0
#define RK3588_EDP_AUX_STATUS_NACK		1
#define RK3588_EDP_AUX_STATUS_TIMEOUT		2

/* AUX_CH_DEFER_CTL: accept DEFER replies for up to count * 64 times */
#define RK3588_EDP_DEFER_CTRL_EN	BIT(7)
#define RK3588_EDP_DEFER_COUNT(x)	(((x) & 0x7f) << 0)

/*
 * AUX_RX_COMM: the reply of the sink, coded in bits 1:0 for AUX native and
 * in bits 3:2 for I2C transactions: 0 ACK, 1 NACK, 2 DEFER
 */
#define RK3588_EDP_AUX_REPLY_DEFER		0x2
#define RK3588_EDP_AUX_I2C_REPLY_DEFER		0x2

/* BUFFER_DATA_CTL: BUF_CLR is set before the data buffer is written or read */
#define RK3588_EDP_BUF_CLR		BIT(7)

/* AUX_CH_CTL_1: AUX_LENGTH holds the byte count minus one */
#define RK3588_EDP_AUX_LENGTH(x)	((((x) - 1) & 0xf) << 4)
#define RK3588_EDP_AUX_TX_COMM		GENMASK(3, 0)
#define RK3588_EDP_AUX_TX_COMM_DP_TRANSACTION	BIT(3)	/* 0: I2C */

/* AUX_CH_CTL_2 */
#define RK3588_EDP_AUX_EN		BIT(0)

/* SOC_GENERAL_CTL */
#define RK3588_EDP_AUDIO_MODE_SPDIF_MODE	BIT(8)
#define RK3588_EDP_VIDEO_MODE_SLAVE_MODE	(0x1 << 0)

/* VO1_GRF_VO1_CON0 bit 0 enables the eDP0 interface, VO1_CON1 bit 0 eDP1 */
#define RK3588_VO1_GRF_EDP_MODE_MASK	BIT(0)

struct udevice;

#if IS_ENABLED(CONFIG_CMD_VOP)
/*
 * Show the state of the controller, its analog block and its combo PHY, and
 * the EDID of the panel when the AUX channel is up
 */
void rk3588_edp_dump(struct udevice *dev);
#endif

#endif /* __RK3588_EDP_H */
