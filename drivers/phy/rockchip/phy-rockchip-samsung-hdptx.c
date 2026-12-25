// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip HDMI/eDP Combo PHY with Samsung IP block, DisplayPort mode
 *
 * Copyright (c) 2021-2022 Rockchip Electronics Co., Ltd.
 * Copyright (c) 2024 Collabora Ltd.
 *
 * Ported from the Linux driver of the same name, DisplayPort mode only:
 * it is what the eDP TX of the RK3588 uses, the HDMI mode belongs to the
 * DW HDMI QP transmitter.
 */

#define LOG_CATEGORY UCLASS_PHY

#include <clk.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <generic-phy.h>
#include <log.h>
#include <phy-dp.h>
#include <regmap.h>
#include <reset.h>
#include <syscon.h>
#include <asm/io.h>
#include <linux/bitfield.h>
#include <linux/delay.h>

/* HDPTXPHY_GRF_CON0 */
#define HDPTX_GRF_CON0			0x0000
#define PLL_EN				BIT(7)
#define BIAS_EN				BIT(6)
#define BGR_EN				BIT(5)
#define HDPTX_MODE_SEL			BIT(0)

/* HDPTXPHY_GRF_STATUS0 */
#define HDPTX_GRF_STATUS0		0x0080
#define PLL_LOCK_DONE			BIT(3)
#define PHY_RDY				BIT(1)
#define SB_RDY				BIT(0)

/*
 * The PHY registers are 32 bit words selected by an index. The four lanes
 * share one register layout at 0x400 steps; LANE_REG(0, n) gives the offset
 * of a lane register relative to the start of its lane.
 */
#define HDPTX_REG(n)			((n) * 4)
#define CMN_REG(n)			HDPTX_REG(0x000 + (n))
#define SB_REG(n)			HDPTX_REG(0x100 + (n))
#define LNTOP_REG(n)			HDPTX_REG(0x200 + (n))
#define LANE_REG(lane, n)		HDPTX_REG(0x300 + (lane) * 0x100 + (n))

/* CMN_REG(0x08) */
#define OVRD_LCPLL_EN			BIT(7)
#define LCPLL_EN			BIT(6)

/* CMN_REG(0x3c) */
#define ANA_LCPLL_RESERVED7		BIT(7)

/* CMN_REG(0x3d) */
#define OVRD_ROPLL_EN			BIT(7)
#define ROPLL_EN			BIT(6)

/* CMN_REG(0x46) */
#define ROPLL_ANA_CPP_CTRL_COARSE	GENMASK(7, 4)
#define ROPLL_ANA_CPP_CTRL_FINE		GENMASK(3, 0)

/* CMN_REG(0x47) */
#define ROPLL_ANA_LPF_C_SEL_COARSE	GENMASK(5, 3)
#define ROPLL_ANA_LPF_C_SEL_FINE	GENMASK(2, 0)

/* CMN_REG(0x4e) */
#define ANA_ROPLL_PI_EN			BIT(5)

/* CMN_REG(0x51), CMN_REG(0x52), CMN_REG(0x53) */
#define ROPLL_PMS_MDIV			GENMASK(7, 0)

/* CMN_REG(0x55), CMN_REG(0x56), CMN_REG(0x57) */
#define ROPLL_PMS_MDIV_AFC		GENMASK(7, 0)

/* CMN_REG(0x59) */
#define ANA_ROPLL_PMS_PDIV		GENMASK(7, 4)
#define ANA_ROPLL_PMS_REFDIV		GENMASK(3, 0)

/* CMN_REG(0x5a) */
#define ROPLL_PMS_SDIV_RBR		GENMASK(7, 4)
#define ROPLL_PMS_SDIV_HBR		GENMASK(3, 0)

/* CMN_REG(0x5b) */
#define ROPLL_PMS_SDIV_HBR2		GENMASK(7, 4)

/* CMN_REG(0x5e) */
#define ANA_ROPLL_SDM_EN		BIT(6)
#define OVRD_ROPLL_SDM_RSTN		BIT(5)
#define ROPLL_SDM_RSTN			BIT(4)
#define ROPLL_SDC_FRAC_EN_RBR		BIT(3)
#define ROPLL_SDC_FRAC_EN_HBR		BIT(2)
#define ROPLL_SDC_FRAC_EN_HBR2		BIT(1)

/* CMN_REG(0x5f) */
#define OVRD_ROPLL_SDC_RSTN		BIT(5)
#define ROPLL_SDC_RSTN			BIT(4)

/* CMN_REG(0x60), CMN_REG(0x61), CMN_REG(0x62) */
#define ROPLL_SDM_DENOMINATOR		GENMASK(7, 0)

/* CMN_REG(0x64) */
#define ROPLL_SDM_NUM_SIGN_RBR		BIT(3)
#define ROPLL_SDM_NUM_SIGN_HBR		BIT(2)
#define ROPLL_SDM_NUM_SIGN_HBR2		BIT(1)

/* CMN_REG(0x65), CMN_REG(0x66), CMN_REG(0x67) */
#define ROPLL_SDM_NUMERATOR		GENMASK(7, 0)

/* CMN_REG(0x69) */
#define ROPLL_SDC_N_RBR			GENMASK(2, 0)

/* CMN_REG(0x6a) */
#define ROPLL_SDC_N_HBR			GENMASK(5, 3)
#define ROPLL_SDC_N_HBR2			GENMASK(2, 0)

/* CMN_REG(0x6c), CMN_REG(0x6d), CMN_REG(0x6e) */
#define ROPLL_SDC_NUMERATOR		GENMASK(5, 0)

/* CMN_REG(0x70), CMN_REG(0x71), CMN_REG(0x72) */
#define ROPLL_SDC_DENOMINATOR		GENMASK(5, 0)

/* CMN_REG(0x74) */
#define OVRD_ROPLL_SDC_NDIV_RSTN	BIT(3)
#define ROPLL_SDC_NDIV_RSTN		BIT(2)
#define OVRD_ROPLL_SSC_EN		BIT(1)
#define ROPLL_SSC_EN			BIT(0)

/* CMN_REG(0x75) */
#define ANA_ROPLL_SSC_FM_DEVIATION	GENMASK(5, 0)

/* CMN_REG(0x76) */
#define ANA_ROPLL_SSC_FM_FREQ		GENMASK(6, 2)

/* CMN_REG(0x77) */
#define ANA_ROPLL_SSC_CLK_DIV_SEL	GENMASK(6, 3)

/* CMN_REG(0x81) */
#define ANA_PLL_CD_TX_SER_RATE_SEL	BIT(3)
#define ANA_PLL_CD_HSCLK_WEST_EN	BIT(1)
#define ANA_PLL_CD_HSCLK_EAST_EN	BIT(0)

/* CMN_REG(0x82) */
#define ANA_PLL_CD_VREG_GAIN_CTRL	GENMASK(3, 0)

/* CMN_REG(0x83) */
#define ANA_PLL_CD_VREG_ICTRL		GENMASK(6, 5)

/* CMN_REG(0x84) */
#define PLL_LCRO_CLK_SEL		BIT(5)

/* CMN_REG(0x85) */
#define ANA_PLL_SYNC_LOSS_DET_MODE	GENMASK(1, 0)

/* CMN_REG(0x87) */
#define ANA_PLL_TX_HS_CLK_EN		BIT(2)

/* CMN_REG(0x95) */
#define DP_TX_LINK_BW			GENMASK(1, 0)

/* CMN_REG(0x97) */
#define DIG_CLK_SEL			BIT(1)

/* CMN_REG(0x99) */
#define SSC_EN				GENMASK(7, 6)
#define CMN_ROPLL_ALONE_MODE		BIT(2)

/* CMN_REG(0x9a) */
#define HS_SPEED_SEL			BIT(0)

/* CMN_REG(0x9b) */
#define LS_SPEED_SEL			BIT(4)

/* SB_REG(0x02) */
#define OVRD_SB_RXTERM_EN		BIT(5)
#define SB_RXTERM_EN			BIT(4)
#define ANA_SB_RXTERM_OFFSP		GENMASK(3, 0)

/* SB_REG(0x03) */
#define ANA_SB_RXTERM_OFFSN		GENMASK(6, 3)
#define OVRD_SB_RX_RESCAL_DONE		BIT(1)
#define SB_RX_RESCAL_DONE		BIT(0)

/* SB_REG(0x04) */
#define OVRD_SB_EN			BIT(5)
#define SB_EN				BIT(4)
#define OVRD_SB_AUX_EN			BIT(1)
#define SB_AUX_EN			BIT(0)

/* SB_REG(0x05) */
#define ANA_SB_TX_HLVL_PROG		GENMASK(2, 0)

/* SB_REG(0x06) */
#define ANA_SB_TX_LLVL_PROG		GENMASK(6, 4)

/* SB_REG(0x0d) */
#define ANA_SB_DMRX_LPBK_DATA		BIT(4)

/* SB_REG(0x0f) */
#define OVRD_SB_VREG_EN			BIT(7)
#define SB_VREG_EN			BIT(6)
#define ANA_SB_VREG_GAIN_CTRL		GENMASK(3, 0)

/* SB_REG(0x10) */
#define ANA_SB_VREG_OUT_SEL		BIT(1)
#define ANA_SB_VREG_REF_SEL		BIT(0)

/* SB_REG(0x13) */
#define SB_RX_RCAL_OPT_CODE		GENMASK(5, 4)
#define SB_RX_RTERM_CTRL		GENMASK(3, 0)

/* SB_REG(0x14) */
#define SB_TG_SB_EN_DELAY_TIME		GENMASK(5, 3)
#define SB_TG_RXTERM_EN_DELAY_TIME	GENMASK(2, 0)

/* SB_REG(0x15) */
#define SB_READY_DELAY_TIME		GENMASK(5, 3)
#define SB_TG_OSC_EN_DELAY_TIME		GENMASK(2, 0)

/* SB_REG(0x16) */
#define SB_TG_OSC_EN_TO_AFC_RSTN_DELAY_TIME	GENMASK(6, 4)

/* SB_REG(0x17) */
#define SB_TG_PLL_CD_VREG_FAST_PULSE_TIME	GENMASK(3, 0)

/* SB_REG(0x18) */
#define SB_TG_EARC_DMRX_RECVRD_CLK_CNT	GENMASK(7, 0)

/* SB_REG(0x1a) */
#define SB_TG_CNT_RUN_NO_7_0		GENMASK(7, 0)

/* SB_REG(0x1b) */
#define SB_EARC_SIG_DET_BYPASS		BIT(4)
#define SB_AFC_TOL			GENMASK(3, 0)

/* SB_REG(0x1c) */
#define SB_AFC_STB_NUM			GENMASK(3, 0)

/* SB_REG(0x1d) */
#define SB_TG_OSC_CNT_MIN		GENMASK(7, 0)

/* SB_REG(0x1e) */
#define SB_TG_OSC_CNT_MAX		GENMASK(7, 0)

/* SB_REG(0x1f) */
#define SB_PWM_AFC_CTRL			GENMASK(7, 2)
#define SB_RCAL_RSTN			BIT(1)

/* SB_REG(0x20) */
#define SB_AUX_EN_IN			BIT(7)

/* LNTOP_REG(0x00) */
#define PROTOCOL_SEL			BIT(2)

/* LNTOP_REG(0x06) */
#define DATA_BUS_WIDTH			GENMASK(2, 1)
#define BUS_WIDTH_SEL			BIT(0)

/* LNTOP_REG(0x07) */
#define LANE_EN				GENMASK(3, 0)

/* LANE_REG(lane, 0x01) */
#define OVRD_LN_TX_DRV_EI_EN		BIT(7)
#define LN_TX_DRV_EI_EN			BIT(6)

/* LANE_REG(lane, 0x03) */
#define OVRD_LN_TX_DRV_LVL_CTRL		BIT(5)
#define LN_TX_DRV_LVL_CTRL		GENMASK(4, 0)

/* LANE_REG(lane, 0x04) */
#define OVRD_LN_TX_DRV_POST_LVL_CTRL	BIT(4)
#define LN_TX_DRV_POST_LVL_CTRL		GENMASK(3, 0)

/* LANE_REG(lane, 0x06) */
#define LN_ANA_TX_DRV_IDRV_IDN_CTRL	GENMASK(7, 5)
#define LN_ANA_TX_DRV_IDRV_IUP_CTRL	GENMASK(4, 2)
#define LN_ANA_TX_DRV_ACCDRV_EN		BIT(0)

/* LANE_REG(lane, 0x07) */
#define LN_ANA_TX_DRV_ACCDRV_POL_SEL	BIT(6)
#define LN_ANA_TX_DRV_ACCDRV_CTRL	GENMASK(5, 3)

/* LANE_REG(lane, 0x10) */
#define LN_ANA_TX_SYNC_LOSS_DET_MODE	GENMASK(1, 0)

/* LANE_REG(lane, 0x11) */
#define LN_TX_SER_40BIT_EN_RBR		BIT(3)
#define LN_TX_SER_40BIT_EN_HBR		BIT(2)
#define LN_TX_SER_40BIT_EN_HBR2		BIT(1)

/* LANE_REG(lane, 0x16) */
#define LN_ANA_TX_SER_VREG_GAIN_CTRL	GENMASK(3, 0)

/* LANE_REG(lane, 0x1b) */
#define LN_ANA_TX_RESERVED		GENMASK(7, 0)

/* LANE_REG(lane, 0x1e) */
#define LN_POLARITY_INV			BIT(2)

struct tx_drv_ctrl {
	u8 tx_drv_lvl_ctrl;
	u8 tx_drv_post_lvl_ctrl;
	u8 ana_tx_drv_idrv_idn_ctrl;
	u8 ana_tx_drv_idrv_iup_ctrl;
	u8 ana_tx_drv_accdrv_en;
	u8 ana_tx_drv_accdrv_ctrl;
};

/*
 * Transmitter settings of a lane, indexed by voltage swing level and
 * pre-emphasis level. Combinations that the PHY does not support are
 * left out, so the sum of both levels must not exceed 3.  The registers
 * for pre-emphasis level and equalisation keep their reset value.
 */
static struct tx_drv_ctrl tx_drv_ctrl_rbr[4][4] = {
	/* voltage swing 0, pre-emphasis 0->3 */
	{
		{ 0x1, 0x0, 0x4, 0x6, 0x0, 0x4 },
		{ 0x4, 0x3, 0x4, 0x6, 0x0, 0x4 },
		{ 0x7, 0x6, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0xb, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 1, pre-emphasis 0->2 */
	{
		{ 0x4, 0x0, 0x4, 0x6, 0x0, 0x4 },
		{ 0xa, 0x5, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x8, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 2, pre-emphasis 0->1 */
	{
		{ 0x8, 0x0, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x5, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 3, pre-emphasis 0 */
	{
		{ 0xd, 0x0, 0x7, 0x7, 0x1, 0x4 },
	}
};

static struct tx_drv_ctrl tx_drv_ctrl_hbr[4][4] = {
	/* voltage swing 0, pre-emphasis 0->3 */
	{
		{ 0x2, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0x5, 0x4, 0x4, 0x6, 0x0, 0x4 },
		{ 0x9, 0x8, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0xb, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 1, pre-emphasis 0->2 */
	{
		{ 0x6, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0xb, 0x6, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x8, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 2, pre-emphasis 0->1 */
	{
		{ 0x9, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x6, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 3, pre-emphasis 0 */
	{
		{ 0xd, 0x1, 0x7, 0x7, 0x1, 0x4 },
	}
};

static struct tx_drv_ctrl tx_drv_ctrl_hbr2[4][4] = {
	/* voltage swing 0, pre-emphasis 0->3 */
	{
		{ 0x2, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0x5, 0x4, 0x4, 0x6, 0x0, 0x4 },
		{ 0x9, 0x8, 0x4, 0x6, 0x1, 0x4 },
		{ 0xd, 0xb, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 1, pre-emphasis 0->2 */
	{
		{ 0x6, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0xc, 0x7, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x8, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 2, pre-emphasis 0->1 */
	{
		{ 0x9, 0x1, 0x4, 0x6, 0x0, 0x4 },
		{ 0xd, 0x6, 0x7, 0x7, 0x1, 0x7 },
	},
	/* voltage swing 3, pre-emphasis 0 */
	{
		{ 0xd, 0x0, 0x7, 0x7, 0x1, 0x4 },
	}
};

/**
 * rockchip_hdptx_phy_parse_training_table() - take the transmitter settings
 * of the board from the device tree
 * @dev: the PHY
 *
 * The "training-table" property of the PHY node holds one entry of the
 * layout of struct tx_drv_ctrl for each voltage swing and pre-emphasis level
 * the PHY supports: (0,0), (0,1), ... (3,0), ten in all.  It replaces the
 * tables above for every link rate.
 *
 * Return: 0 if OK, -ve on error
 */
static int rockchip_hdptx_phy_parse_training_table(struct udevice *dev)
{
	const u8 *table;
	const struct tx_drv_ctrl *entry;
	unsigned int voltage, pre;
	size_t size = sizeof(struct tx_drv_ctrl) * 10;

	table = dev_read_u8_array_ptr(dev, "training-table", size);
	if (!table)
		return 0;

	entry = (const struct tx_drv_ctrl *)table;
	for (voltage = 0; voltage < 4; voltage++) {
		for (pre = 0; pre < 4; pre++) {
			if (voltage + pre > 3)
				continue;

			tx_drv_ctrl_rbr[voltage][pre] = *entry;
			tx_drv_ctrl_hbr[voltage][pre] = *entry;
			tx_drv_ctrl_hbr2[voltage][pre] = *entry;
			entry++;
		}
	}

	printf("Display: combo PHY takes its transmitter settings from the device tree\n");

	return 0;
}

/* Value of DP_TX_LINK_BW */
enum {
	DP_BW_RBR,
	DP_BW_HBR,
	DP_BW_HBR2,
};

/**
 * struct rockchip_hdptx_phy - private data of the PHY
 * @dev: the PHY device
 * @regs: PHY registers
 * @grf: HDPTXPHY_GRF, holds the mode select, the enables and the status
 * @apb_reset: APB interface reset
 * @init_reset: reset of the SB (sideband) block and the bias
 * @cmn_reset: reset of the common block with the PLL
 * @lane_reset: reset of the transmitter lanes
 * @mode: mode set with generic_phy_set_mode(), only PHY_MODE_DP is supported
 */
struct rockchip_hdptx_phy {
	struct udevice *dev;
	void __iomem *regs;
	struct regmap *grf;
	struct reset_ctl apb_reset;
	struct reset_ctl init_reset;
	struct reset_ctl cmn_reset;
	struct reset_ctl lane_reset;
	enum phy_mode mode;
};

static void hdptx_update_bits(struct rockchip_hdptx_phy *phy, u32 offset,
			      u32 mask, u32 val)
{
	clrsetbits_le32(phy->regs + offset, mask, val & mask);
}

static void hdptx_grf_write(struct rockchip_hdptx_phy *phy, u32 mask, u32 val)
{
	regmap_write(phy->grf, HDPTX_GRF_CON0, (mask << 16) | (val & mask));
}

static int hdptx_grf_poll(struct rockchip_hdptx_phy *phy, u32 mask,
			  uint timeout_us)
{
	uint val;

	/* the caller passes multiples of the poll interval */
	for (; timeout_us; timeout_us -= 10) {
		regmap_read(phy->grf, HDPTX_GRF_STATUS0, &val);
		if ((val & mask) == mask)
			return 0;
		udelay(10);
	}

	dev_err(phy->dev, "timeout waiting for PHY status 0x%x, got 0x%x\n",
		mask, val);
	return -ETIMEDOUT;
}

/*
 * Bring the PHY into a defined state: resets asserted, the PLL, the bias
 * and the band gap off. The APB interface is reset by a pulse so that the
 * registers can be programmed afterwards.
 */
static void rockchip_hdptx_phy_reset(struct rockchip_hdptx_phy *phy)
{
	unsigned int lane;

	reset_assert(&phy->lane_reset);
	reset_assert(&phy->cmn_reset);
	reset_assert(&phy->init_reset);

	reset_assert(&phy->apb_reset);
	udelay(10);
	reset_deassert(&phy->apb_reset);

	for (lane = 0; lane < 4; lane++)
		hdptx_update_bits(phy, LANE_REG(lane, 0x01),
				  OVRD_LN_TX_DRV_EI_EN | LN_TX_DRV_EI_EN,
				  OVRD_LN_TX_DRV_EI_EN);

	hdptx_grf_write(phy, PLL_EN, 0);
	hdptx_grf_write(phy, BIAS_EN, 0);
	hdptx_grf_write(phy, BGR_EN, 0);
}

/* ROPLL parameters for the RBR, HBR and HBR2 link rates */
static void rockchip_hdptx_phy_pll_init(struct rockchip_hdptx_phy *phy)
{
	void __iomem *regs = phy->regs;

	hdptx_update_bits(phy, CMN_REG(0x08), OVRD_LCPLL_EN | LCPLL_EN,
			  OVRD_LCPLL_EN);
	hdptx_update_bits(phy, CMN_REG(0x3c), ANA_LCPLL_RESERVED7,
			  ANA_LCPLL_RESERVED7);
	hdptx_update_bits(phy, CMN_REG(0x3d), OVRD_ROPLL_EN | ROPLL_EN,
			  OVRD_ROPLL_EN | ROPLL_EN);
	hdptx_update_bits(phy, CMN_REG(0x4e), ANA_ROPLL_PI_EN,
			  ANA_ROPLL_PI_EN);

	hdptx_update_bits(phy, CMN_REG(0x46),
			  ROPLL_ANA_CPP_CTRL_COARSE | ROPLL_ANA_CPP_CTRL_FINE,
			  FIELD_PREP(ROPLL_ANA_CPP_CTRL_COARSE, 0xe) |
			  FIELD_PREP(ROPLL_ANA_CPP_CTRL_FINE, 0xe));
	hdptx_update_bits(phy, CMN_REG(0x47),
			  ROPLL_ANA_LPF_C_SEL_COARSE | ROPLL_ANA_LPF_C_SEL_FINE,
			  FIELD_PREP(ROPLL_ANA_LPF_C_SEL_COARSE, 0x4) |
			  FIELD_PREP(ROPLL_ANA_LPF_C_SEL_FINE, 0x4));

	writel(FIELD_PREP(ROPLL_PMS_MDIV, 0x87), regs + CMN_REG(0x51));
	writel(FIELD_PREP(ROPLL_PMS_MDIV, 0x71), regs + CMN_REG(0x52));
	writel(FIELD_PREP(ROPLL_PMS_MDIV, 0x71), regs + CMN_REG(0x53));
	writel(FIELD_PREP(ROPLL_PMS_MDIV_AFC, 0x87), regs + CMN_REG(0x55));
	writel(FIELD_PREP(ROPLL_PMS_MDIV_AFC, 0x71), regs + CMN_REG(0x56));
	writel(FIELD_PREP(ROPLL_PMS_MDIV_AFC, 0x71), regs + CMN_REG(0x57));
	writel(FIELD_PREP(ANA_ROPLL_PMS_PDIV, 0x1) |
	       FIELD_PREP(ANA_ROPLL_PMS_REFDIV, 0x1), regs + CMN_REG(0x59));
	writel(FIELD_PREP(ROPLL_PMS_SDIV_RBR, 0x3) |
	       FIELD_PREP(ROPLL_PMS_SDIV_HBR, 0x1), regs + CMN_REG(0x5a));
	hdptx_update_bits(phy, CMN_REG(0x5b), ROPLL_PMS_SDIV_HBR2, 0);

	hdptx_update_bits(phy, CMN_REG(0x5e), ANA_ROPLL_SDM_EN,
			  ANA_ROPLL_SDM_EN);
	hdptx_update_bits(phy, CMN_REG(0x5e),
			  OVRD_ROPLL_SDM_RSTN | ROPLL_SDM_RSTN,
			  OVRD_ROPLL_SDM_RSTN | ROPLL_SDM_RSTN);
	hdptx_update_bits(phy, CMN_REG(0x5e), ROPLL_SDC_FRAC_EN_RBR,
			  ROPLL_SDC_FRAC_EN_RBR);
	hdptx_update_bits(phy, CMN_REG(0x5e), ROPLL_SDC_FRAC_EN_HBR,
			  ROPLL_SDC_FRAC_EN_HBR);
	hdptx_update_bits(phy, CMN_REG(0x5e), ROPLL_SDC_FRAC_EN_HBR2,
			  ROPLL_SDC_FRAC_EN_HBR2);

	hdptx_update_bits(phy, CMN_REG(0x5f),
			  OVRD_ROPLL_SDC_RSTN | ROPLL_SDC_RSTN,
			  OVRD_ROPLL_SDC_RSTN | ROPLL_SDC_RSTN);
	writel(FIELD_PREP(ROPLL_SDM_DENOMINATOR, 0x21), regs + CMN_REG(0x60));
	writel(FIELD_PREP(ROPLL_SDM_DENOMINATOR, 0x27), regs + CMN_REG(0x61));
	writel(FIELD_PREP(ROPLL_SDM_DENOMINATOR, 0x27), regs + CMN_REG(0x62));
	hdptx_update_bits(phy, CMN_REG(0x64),
			  ROPLL_SDM_NUM_SIGN_RBR | ROPLL_SDM_NUM_SIGN_HBR |
			  ROPLL_SDM_NUM_SIGN_HBR2,
			  FIELD_PREP(ROPLL_SDM_NUM_SIGN_HBR, 0x1) |
			  FIELD_PREP(ROPLL_SDM_NUM_SIGN_HBR2, 0x1));
	writel(FIELD_PREP(ROPLL_SDM_NUMERATOR, 0x0), regs + CMN_REG(0x65));
	writel(FIELD_PREP(ROPLL_SDM_NUMERATOR, 0xd), regs + CMN_REG(0x66));
	writel(FIELD_PREP(ROPLL_SDM_NUMERATOR, 0xd), regs + CMN_REG(0x67));
	hdptx_update_bits(phy, CMN_REG(0x69), ROPLL_SDC_N_RBR,
			  FIELD_PREP(ROPLL_SDC_N_RBR, 0x2));
	hdptx_update_bits(phy, CMN_REG(0x6a), ROPLL_SDC_N_HBR | ROPLL_SDC_N_HBR2,
			  FIELD_PREP(ROPLL_SDC_N_HBR, 0x2) |
			  FIELD_PREP(ROPLL_SDC_N_HBR2, 0x2));
	writel(FIELD_PREP(ROPLL_SDC_NUMERATOR, 0x3), regs + CMN_REG(0x6c));
	writel(FIELD_PREP(ROPLL_SDC_NUMERATOR, 0x7), regs + CMN_REG(0x6d));
	writel(FIELD_PREP(ROPLL_SDC_NUMERATOR, 0x7), regs + CMN_REG(0x6e));
	writel(FIELD_PREP(ROPLL_SDC_DENOMINATOR, 0x8), regs + CMN_REG(0x70));
	writel(FIELD_PREP(ROPLL_SDC_DENOMINATOR, 0x18), regs + CMN_REG(0x71));
	writel(FIELD_PREP(ROPLL_SDC_DENOMINATOR, 0x18), regs + CMN_REG(0x72));
	hdptx_update_bits(phy, CMN_REG(0x74),
			  OVRD_ROPLL_SDC_NDIV_RSTN | ROPLL_SDC_NDIV_RSTN,
			  OVRD_ROPLL_SDC_NDIV_RSTN | ROPLL_SDC_NDIV_RSTN);
	hdptx_update_bits(phy, CMN_REG(0x77), ANA_ROPLL_SSC_CLK_DIV_SEL,
			  FIELD_PREP(ANA_ROPLL_SSC_CLK_DIV_SEL, 0x1));

	hdptx_update_bits(phy, CMN_REG(0x81), ANA_PLL_CD_TX_SER_RATE_SEL, 0);
	hdptx_update_bits(phy, CMN_REG(0x97), DIG_CLK_SEL, DIG_CLK_SEL);
	hdptx_update_bits(phy, CMN_REG(0x87), ANA_PLL_TX_HS_CLK_EN,
			  ANA_PLL_TX_HS_CLK_EN);
	hdptx_update_bits(phy, CMN_REG(0x81),
			  ANA_PLL_CD_HSCLK_EAST_EN | ANA_PLL_CD_HSCLK_WEST_EN,
			  ANA_PLL_CD_HSCLK_EAST_EN);
	hdptx_update_bits(phy, CMN_REG(0x99), CMN_ROPLL_ALONE_MODE,
			  CMN_ROPLL_ALONE_MODE);
	hdptx_update_bits(phy, CMN_REG(0x82), ANA_PLL_CD_VREG_GAIN_CTRL,
			  FIELD_PREP(ANA_PLL_CD_VREG_GAIN_CTRL, 0x4));
	hdptx_update_bits(phy, CMN_REG(0x83), ANA_PLL_CD_VREG_ICTRL,
			  FIELD_PREP(ANA_PLL_CD_VREG_ICTRL, 0x1));
	hdptx_update_bits(phy, CMN_REG(0x84), PLL_LCRO_CLK_SEL,
			  PLL_LCRO_CLK_SEL);
	hdptx_update_bits(phy, CMN_REG(0x85), ANA_PLL_SYNC_LOSS_DET_MODE,
			  FIELD_PREP(ANA_PLL_SYNC_LOSS_DET_MODE, 0x3));
	hdptx_update_bits(phy, CMN_REG(0x9a), HS_SPEED_SEL, HS_SPEED_SEL);
	hdptx_update_bits(phy, CMN_REG(0x9b), LS_SPEED_SEL, LS_SPEED_SEL);
}

/*
 * Bring up the sideband block that carries the AUX channel: bias and band
 * gap on, then release the SB and the common block and wait for the SB
 * calibration.
 */
static int rockchip_hdptx_phy_aux_init(struct rockchip_hdptx_phy *phy)
{
	hdptx_update_bits(phy, SB_REG(0x05), ANA_SB_TX_HLVL_PROG,
			  FIELD_PREP(ANA_SB_TX_HLVL_PROG, 0x7));
	hdptx_update_bits(phy, SB_REG(0x06), ANA_SB_TX_LLVL_PROG,
			  FIELD_PREP(ANA_SB_TX_LLVL_PROG, 0x7));
	hdptx_update_bits(phy, SB_REG(0x13), SB_RX_RCAL_OPT_CODE | SB_RX_RTERM_CTRL,
			  FIELD_PREP(SB_RX_RCAL_OPT_CODE, 0x1) |
			  FIELD_PREP(SB_RX_RTERM_CTRL, 0x3));
	hdptx_update_bits(phy, SB_REG(0x14),
			  SB_TG_SB_EN_DELAY_TIME | SB_TG_RXTERM_EN_DELAY_TIME,
			  FIELD_PREP(SB_TG_SB_EN_DELAY_TIME, 0x2) |
			  FIELD_PREP(SB_TG_RXTERM_EN_DELAY_TIME, 0x2));
	hdptx_update_bits(phy, SB_REG(0x15),
			  SB_READY_DELAY_TIME | SB_TG_OSC_EN_DELAY_TIME,
			  FIELD_PREP(SB_READY_DELAY_TIME, 0x2) |
			  FIELD_PREP(SB_TG_OSC_EN_DELAY_TIME, 0x2));
	hdptx_update_bits(phy, SB_REG(0x16), SB_TG_OSC_EN_TO_AFC_RSTN_DELAY_TIME,
			  FIELD_PREP(SB_TG_OSC_EN_TO_AFC_RSTN_DELAY_TIME, 0x2));
	hdptx_update_bits(phy, SB_REG(0x17), SB_TG_PLL_CD_VREG_FAST_PULSE_TIME,
			  FIELD_PREP(SB_TG_PLL_CD_VREG_FAST_PULSE_TIME, 0x4));
	hdptx_update_bits(phy, SB_REG(0x18), SB_TG_EARC_DMRX_RECVRD_CLK_CNT,
			  FIELD_PREP(SB_TG_EARC_DMRX_RECVRD_CLK_CNT, 0xa));
	hdptx_update_bits(phy, SB_REG(0x1a), SB_TG_CNT_RUN_NO_7_0,
			  FIELD_PREP(SB_TG_CNT_RUN_NO_7_0, 0x3));
	hdptx_update_bits(phy, SB_REG(0x1b), SB_EARC_SIG_DET_BYPASS | SB_AFC_TOL,
			  FIELD_PREP(SB_EARC_SIG_DET_BYPASS, 0x1) |
			  FIELD_PREP(SB_AFC_TOL, 0x3));
	hdptx_update_bits(phy, SB_REG(0x1c), SB_AFC_STB_NUM,
			  FIELD_PREP(SB_AFC_STB_NUM, 0x4));
	hdptx_update_bits(phy, SB_REG(0x1d), SB_TG_OSC_CNT_MIN,
			  FIELD_PREP(SB_TG_OSC_CNT_MIN, 0x67));
	hdptx_update_bits(phy, SB_REG(0x1e), SB_TG_OSC_CNT_MAX,
			  FIELD_PREP(SB_TG_OSC_CNT_MAX, 0x6a));
	hdptx_update_bits(phy, SB_REG(0x1f), SB_PWM_AFC_CTRL,
			  FIELD_PREP(SB_PWM_AFC_CTRL, 0x5));
	hdptx_update_bits(phy, SB_REG(0x0d), ANA_SB_DMRX_LPBK_DATA,
			  ANA_SB_DMRX_LPBK_DATA);
	hdptx_update_bits(phy, SB_REG(0x10), ANA_SB_VREG_OUT_SEL | ANA_SB_VREG_REF_SEL,
			  ANA_SB_VREG_OUT_SEL | ANA_SB_VREG_REF_SEL);
	hdptx_update_bits(phy, SB_REG(0x0f), ANA_SB_VREG_GAIN_CTRL, 0);
	hdptx_update_bits(phy, SB_REG(0x02), ANA_SB_RXTERM_OFFSP,
			  FIELD_PREP(ANA_SB_RXTERM_OFFSP, 0x3));
	hdptx_update_bits(phy, SB_REG(0x03), ANA_SB_RXTERM_OFFSN,
			  FIELD_PREP(ANA_SB_RXTERM_OFFSN, 0x3));
	hdptx_update_bits(phy, SB_REG(0x1f), SB_RCAL_RSTN, SB_RCAL_RSTN);
	hdptx_update_bits(phy, SB_REG(0x04), SB_AUX_EN, SB_AUX_EN);
	hdptx_update_bits(phy, SB_REG(0x20), SB_AUX_EN_IN, SB_AUX_EN_IN);
	hdptx_update_bits(phy, SB_REG(0x03), OVRD_SB_RX_RESCAL_DONE,
			  OVRD_SB_RX_RESCAL_DONE);
	hdptx_update_bits(phy, SB_REG(0x04), OVRD_SB_EN, OVRD_SB_EN);
	hdptx_update_bits(phy, SB_REG(0x02), OVRD_SB_RXTERM_EN, OVRD_SB_RXTERM_EN);
	hdptx_update_bits(phy, SB_REG(0x0f), OVRD_SB_VREG_EN, OVRD_SB_VREG_EN);
	hdptx_update_bits(phy, SB_REG(0x04), OVRD_SB_AUX_EN, OVRD_SB_AUX_EN);

	hdptx_grf_write(phy, BGR_EN, BGR_EN);
	hdptx_grf_write(phy, BIAS_EN, BIAS_EN);
	udelay(10);

	reset_deassert(&phy->init_reset);
	udelay(1000);
	reset_deassert(&phy->cmn_reset);
	udelay(20);

	hdptx_update_bits(phy, SB_REG(0x03), SB_RX_RESCAL_DONE, SB_RX_RESCAL_DONE);
	udelay(100);
	hdptx_update_bits(phy, SB_REG(0x04), SB_EN, SB_EN);
	udelay(100);
	hdptx_update_bits(phy, SB_REG(0x02), SB_RXTERM_EN, SB_RXTERM_EN);
	udelay(10);
	hdptx_update_bits(phy, SB_REG(0x0f), SB_VREG_EN, SB_VREG_EN);
	udelay(10);
	hdptx_update_bits(phy, SB_REG(0x04), SB_AUX_EN, SB_AUX_EN);
	udelay(100);

	return hdptx_grf_poll(phy, SB_RDY, 2000);
}

static int rockchip_hdptx_phy_set_mode(struct phy *phy, enum phy_mode mode,
				       int submode)
{
	struct rockchip_hdptx_phy *priv = dev_get_priv(phy->dev);

	if (mode != PHY_MODE_DP)
		return -EINVAL;

	priv->mode = mode;

	return 0;
}

static int rockchip_hdptx_phy_power_on(struct phy *phy)
{
	struct rockchip_hdptx_phy *priv = dev_get_priv(phy->dev);
	unsigned int lane;

	if (priv->mode != PHY_MODE_DP)
		return -EINVAL;

	rockchip_hdptx_phy_reset(priv);

	/* the combo PHY works as eDP PHY */
	hdptx_grf_write(priv, HDPTX_MODE_SEL, HDPTX_MODE_SEL);

	/* no lane has its polarity inverted; the lane mode keeps its reset value */
	for (lane = 0; lane < 4; lane++)
		hdptx_update_bits(priv, LANE_REG(lane, 0x1e),
				  LN_POLARITY_INV, 0);

	/* DP protocol, 40 bit data bus */
	hdptx_update_bits(priv, LNTOP_REG(0x00), PROTOCOL_SEL, 0);
	hdptx_update_bits(priv, LNTOP_REG(0x06),
			  DATA_BUS_WIDTH | BUS_WIDTH_SEL,
			  FIELD_PREP(DATA_BUS_WIDTH, 0x1));

	rockchip_hdptx_phy_pll_init(priv);

	return rockchip_hdptx_phy_aux_init(priv);
}

static int rockchip_hdptx_phy_power_off(struct phy *phy)
{
	rockchip_hdptx_phy_reset(dev_get_priv(phy->dev));

	return 0;
}

static int rockchip_hdptx_phy_verify_config(const struct phy_configure_opts_dp *dp)
{
	unsigned int lane;

	if (dp->set_rate || dp->set_lanes) {
		switch (dp->lanes) {
		case 1:
		case 2:
		case 4:
			break;
		default:
			return -EINVAL;
		}
	}

	if (dp->set_rate) {
		switch (dp->link_rate) {
		case 1620:
		case 2700:
		case 5400:
			break;
		default:
			return -EINVAL;
		}
	}

	if (dp->set_voltages) {
		for (lane = 0; lane < dp->lanes; lane++) {
			if (dp->voltage[lane] > 3 || dp->pre[lane] > 3)
				return -EINVAL;

			if (dp->voltage[lane] + dp->pre[lane] > 3)
				return -EINVAL;
		}
	}

	return 0;
}

/*
 * Set the link rate. The PLL and the common block are taken down and up
 * again, so this also brings the PHY back after a link training failure.
 */
static int rockchip_hdptx_phy_set_rate(struct rockchip_hdptx_phy *phy,
				       const struct phy_configure_opts_dp *dp)
{
	u32 bw;
	int ret;

	reset_assert(&phy->lane_reset);
	udelay(10);
	reset_assert(&phy->cmn_reset);
	udelay(10);
	hdptx_grf_write(phy, PLL_EN, 0);
	udelay(10);
	hdptx_update_bits(phy, LNTOP_REG(0x07), LANE_EN, 0);

	switch (dp->link_rate) {
	case 1620:
		bw = DP_BW_RBR;
		break;
	case 2700:
		bw = DP_BW_HBR;
		break;
	case 5400:
		bw = DP_BW_HBR2;
		break;
	default:
		return -EINVAL;
	}

	/* the link clock comes from the ROPLL, programmed for all three rates */
	rockchip_hdptx_phy_pll_init(phy);

	if (dp->ssc) {
		hdptx_update_bits(phy, CMN_REG(0x74), OVRD_ROPLL_SSC_EN | ROPLL_SSC_EN,
				  OVRD_ROPLL_SSC_EN | ROPLL_SSC_EN);
		writel(FIELD_PREP(ANA_ROPLL_SSC_FM_DEVIATION, 0xc),
		       phy->regs + CMN_REG(0x75));
		hdptx_update_bits(phy, CMN_REG(0x76), ANA_ROPLL_SSC_FM_FREQ,
				  FIELD_PREP(ANA_ROPLL_SSC_FM_FREQ, 0x1f));
		hdptx_update_bits(phy, CMN_REG(0x99), SSC_EN,
				  FIELD_PREP(SSC_EN, 0x2));
	} else {
		hdptx_update_bits(phy, CMN_REG(0x74), OVRD_ROPLL_SSC_EN | ROPLL_SSC_EN,
				  OVRD_ROPLL_SSC_EN);
		writel(FIELD_PREP(ANA_ROPLL_SSC_FM_DEVIATION, 0x20),
		       phy->regs + CMN_REG(0x75));
		hdptx_update_bits(phy, CMN_REG(0x76), ANA_ROPLL_SSC_FM_FREQ,
				  FIELD_PREP(ANA_ROPLL_SSC_FM_FREQ, 0xc));
		hdptx_update_bits(phy, CMN_REG(0x99), SSC_EN, 0);
	}

	hdptx_update_bits(phy, CMN_REG(0x95), DP_TX_LINK_BW,
			  FIELD_PREP(DP_TX_LINK_BW, bw));

	hdptx_grf_write(phy, PLL_EN, PLL_EN);
	udelay(10);
	reset_deassert(&phy->cmn_reset);
	udelay(10);

	ret = hdptx_grf_poll(phy, PLL_LOCK_DONE, 2000);
	if (ret)
		return ret;

	hdptx_update_bits(phy, LNTOP_REG(0x07), LANE_EN,
			  GENMASK(dp->lanes - 1, 0));

	reset_deassert(&phy->lane_reset);
	udelay(10);
	ret = hdptx_grf_poll(phy, PHY_RDY, 10000);
	if (ret)
		return ret;

	dev_info(phy->dev, "PLL locked, %u lanes at %u.%02u Gbps%s\n",
		 dp->lanes, dp->link_rate / 1000, dp->link_rate / 10 % 100,
		 dp->ssc ? " with SSC" : "");

	return 0;
}

static int rockchip_hdptx_phy_set_lanes(struct rockchip_hdptx_phy *phy,
					const struct phy_configure_opts_dp *dp)
{
	hdptx_update_bits(phy, LNTOP_REG(0x07), LANE_EN,
			  GENMASK(dp->lanes - 1, 0));

	return 0;
}

/*
 * Set the transmitter of a lane for the voltage swing and pre-emphasis level
 * the sink asks for.  The equaliser and the pre-emphasis register keep their
 * reset value: the stock firmware of the Fily 12 Pro trains its panel only
 * with this reduced set of settings.
 */
static void rockchip_hdptx_phy_set_voltage(struct rockchip_hdptx_phy *phy,
					   const struct phy_configure_opts_dp *dp,
					   unsigned int lane)
{
	const struct tx_drv_ctrl *ctrl;
	u32 offset = lane * 0x400;

	switch (dp->link_rate) {
	case 1620:
		ctrl = &tx_drv_ctrl_rbr[dp->voltage[lane]][dp->pre[lane]];
		hdptx_update_bits(phy, offset + LANE_REG(0, 0x11),
				  LN_TX_SER_40BIT_EN_RBR, LN_TX_SER_40BIT_EN_RBR);
		break;
	case 2700:
		ctrl = &tx_drv_ctrl_hbr[dp->voltage[lane]][dp->pre[lane]];
		hdptx_update_bits(phy, offset + LANE_REG(0, 0x11),
				  LN_TX_SER_40BIT_EN_HBR, LN_TX_SER_40BIT_EN_HBR);
		break;
	case 5400:
	default:
		ctrl = &tx_drv_ctrl_hbr2[dp->voltage[lane]][dp->pre[lane]];
		hdptx_update_bits(phy, offset + LANE_REG(0, 0x11),
				  LN_TX_SER_40BIT_EN_HBR2, LN_TX_SER_40BIT_EN_HBR2);
		break;
	}

	hdptx_update_bits(phy, offset + LANE_REG(0, 0x03),
			  OVRD_LN_TX_DRV_LVL_CTRL | LN_TX_DRV_LVL_CTRL,
			  OVRD_LN_TX_DRV_LVL_CTRL |
			  FIELD_PREP(LN_TX_DRV_LVL_CTRL, ctrl->tx_drv_lvl_ctrl));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x04),
			  OVRD_LN_TX_DRV_POST_LVL_CTRL | LN_TX_DRV_POST_LVL_CTRL,
			  OVRD_LN_TX_DRV_POST_LVL_CTRL |
			  FIELD_PREP(LN_TX_DRV_POST_LVL_CTRL,
				     ctrl->tx_drv_post_lvl_ctrl));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x06),
			  LN_ANA_TX_DRV_IDRV_IDN_CTRL |
			  LN_ANA_TX_DRV_IDRV_IUP_CTRL | LN_ANA_TX_DRV_ACCDRV_EN,
			  FIELD_PREP(LN_ANA_TX_DRV_IDRV_IDN_CTRL,
				     ctrl->ana_tx_drv_idrv_idn_ctrl) |
			  FIELD_PREP(LN_ANA_TX_DRV_IDRV_IUP_CTRL,
				     ctrl->ana_tx_drv_idrv_iup_ctrl) |
			  FIELD_PREP(LN_ANA_TX_DRV_ACCDRV_EN,
				     ctrl->ana_tx_drv_accdrv_en));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x07),
			  LN_ANA_TX_DRV_ACCDRV_POL_SEL | LN_ANA_TX_DRV_ACCDRV_CTRL,
			  LN_ANA_TX_DRV_ACCDRV_POL_SEL |
			  FIELD_PREP(LN_ANA_TX_DRV_ACCDRV_CTRL,
				     ctrl->ana_tx_drv_accdrv_ctrl));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x1b), LN_ANA_TX_RESERVED,
			  FIELD_PREP(LN_ANA_TX_RESERVED, 0x1));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x16),
			  LN_ANA_TX_SER_VREG_GAIN_CTRL,
			  FIELD_PREP(LN_ANA_TX_SER_VREG_GAIN_CTRL, 0x2));
	hdptx_update_bits(phy, offset + LANE_REG(0, 0x10),
			  LN_ANA_TX_SYNC_LOSS_DET_MODE,
			  FIELD_PREP(LN_ANA_TX_SYNC_LOSS_DET_MODE, 0x3));
}

static int rockchip_hdptx_phy_set_voltages(struct rockchip_hdptx_phy *phy,
					   const struct phy_configure_opts_dp *dp)
{
	unsigned int lane;

	for (lane = 0; lane < dp->lanes; lane++)
		rockchip_hdptx_phy_set_voltage(phy, dp, lane);

	return 0;
}

static int rockchip_hdptx_phy_configure(struct phy *phy, void *params)
{
	struct rockchip_hdptx_phy *priv = dev_get_priv(phy->dev);
	const struct phy_configure_opts_dp *dp = params;
	int ret;

	if (priv->mode != PHY_MODE_DP)
		return -EINVAL;

	ret = rockchip_hdptx_phy_verify_config(dp);
	if (ret) {
		dev_err(priv->dev, "invalid DisplayPort parameters\n");
		return ret;
	}

	if (dp->set_rate) {
		ret = rockchip_hdptx_phy_set_rate(priv, dp);
		if (ret)
			return log_ret(ret);
	}

	if (dp->set_lanes) {
		ret = rockchip_hdptx_phy_set_lanes(priv, dp);
		if (ret)
			return log_ret(ret);
	}

	if (dp->set_voltages) {
		ret = rockchip_hdptx_phy_set_voltages(priv, dp);
		if (ret)
			return log_ret(ret);
	}

	return 0;
}

static const struct phy_ops rockchip_hdptx_phy_ops = {
	.set_mode	= rockchip_hdptx_phy_set_mode,
	.power_on	= rockchip_hdptx_phy_power_on,
	.power_off	= rockchip_hdptx_phy_power_off,
	.configure	= rockchip_hdptx_phy_configure,
};

static int rockchip_hdptx_phy_probe(struct udevice *dev)
{
	struct rockchip_hdptx_phy *priv = dev_get_priv(dev);
	static const char *const reset_names[] = { "apb", "init", "cmn", "lane" };
	struct reset_ctl *resets[4];
	struct clk clk;
	unsigned int i;
	int ret;

	priv->dev = dev;
	priv->regs = dev_read_addr_ptr(dev);
	if (!priv->regs)
		return -EINVAL;

	priv->grf = syscon_regmap_lookup_by_phandle(dev, "rockchip,grf");
	if (IS_ERR(priv->grf))
		return PTR_ERR(priv->grf);

	/*
	 * 24 MHz reference clock of the PLL and APB clock of the registers.
	 * The reference clock has no gate, so an unsupported clk_enable() is
	 * not an error.
	 */
	ret = clk_get_by_name(dev, "ref", &clk);
	if (!ret)
		ret = clk_enable(&clk);
	if (ret == -ENOSYS)
		ret = 0;
	if (ret) {
		dev_err(dev, "cannot enable the reference clock (err=%d)\n", ret);
		return ret;
	}
	ret = clk_get_by_name(dev, "apb", &clk);
	if (!ret)
		ret = clk_enable(&clk);
	if (ret == -ENOSYS)
		ret = 0;
	if (ret) {
		dev_err(dev, "cannot enable the register clock (err=%d)\n", ret);
		return ret;
	}

	resets[0] = &priv->apb_reset;
	resets[1] = &priv->init_reset;
	resets[2] = &priv->cmn_reset;
	resets[3] = &priv->lane_reset;
	for (i = 0; i < ARRAY_SIZE(resets); i++) {
		ret = reset_get_by_name(dev, reset_names[i], resets[i]);
		if (ret) {
			dev_err(dev, "cannot get the %s reset (err=%d)\n",
				reset_names[i], ret);
			return ret;
		}
	}

	return rockchip_hdptx_phy_parse_training_table(dev);
}

static const struct udevice_id rockchip_hdptx_phy_ids[] = {
	{ .compatible = "rockchip,rk3588-hdptx-phy" },
	{ }
};

U_BOOT_DRIVER(rockchip_hdptx_phy) = {
	.name		= "rockchip_hdptx_phy",
	.id		= UCLASS_PHY,
	.of_match	= rockchip_hdptx_phy_ids,
	.ops		= &rockchip_hdptx_phy_ops,
	.probe		= rockchip_hdptx_phy_probe,
	.priv_auto	= sizeof(struct rockchip_hdptx_phy),
};
