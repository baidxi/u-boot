// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip NanoEng eDP TX PHY of the RK3568
 *
 * The PHY behind the Analogix eDP TX controller carries the four main link
 * lanes and the AUX channel. It has no register block of its own: it is set
 * up through the EDP PHY GRF (TRM part 1, chapter 3.11), a syscon the PHY
 * node sits in. The GRF registers are written with the Rockchip write mask in
 * the upper half. The PLL of the PHY generates the link clock from the 24 MHz
 * oscillator and hands it to the controller, whose PLL lock status follows
 * it.
 *
 * Register sequences follow the Linux driver of the same name in
 * drivers/phy/rockchip/ of the Rockchip SDK.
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
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>

#define EDP_PHY_GRF_CON0		0x0000
#define EDP_PHY_TX_IDLE			GENMASK(11, 8)
#define EDP_PHY_TX_PD			GENMASK(7, 4)
#define EDP_PHY_PD_PLL			BIT(0)

#define EDP_PHY_GRF_CON1		0x0004
#define EDP_PHY_PLL_DIV			GENMASK(14, 0)

#define EDP_PHY_GRF_CON2		0x0008
#define EDP_PHY_TX_RTERM		GENMASK(10, 8)
#define EDP_PHY_RATE			GENMASK(5, 4)
#define EDP_PHY_REF_DIV			GENMASK(3, 0)

/* CON3: the emphasis of lane n, four bits each, lane 0 in the low bits */
#define EDP_PHY_GRF_CON3		0x000c
#define EDP_PHY_TX_EMP(lane)		(GENMASK(3, 0) << (4 * (lane)))

/* CON4: the amplitude of lane n, three bits each, lane 0 in the low bits */
#define EDP_PHY_GRF_CON4		0x0010
#define EDP_PHY_TX_AMP(lane)		(GENMASK(2, 0) << (4 * (lane)))

/* CON5: the driver mode, and the amplitude scale of lane n, two bits each */
#define EDP_PHY_GRF_CON5		0x0014
#define EDP_PHY_TX_MODE			GENMASK(9, 8)
#define EDP_PHY_TX_AMP_SCALE(lane)	(GENMASK(1, 0) << (2 * (lane)))

#define EDP_PHY_GRF_CON6		0x0018
#define EDP_PHY_SSC_DEPTH		GENMASK(15, 12)
#define EDP_PHY_SSC_EN			BIT(11)
#define EDP_PHY_SSC_CNT			GENMASK(9, 0)

#define EDP_PHY_GRF_CON8		0x0020
#define EDP_PHY_PLL_CTL_H		GENMASK(15, 0)

#define EDP_PHY_GRF_CON9		0x0024
#define EDP_PHY_TX_CTL			GENMASK(15, 0)

/* CON10: the AUX driver and receiver, bit 5 and 4 select their power down */
#define EDP_PHY_GRF_CON10		0x0028
#define EDP_PHY_AUX_RCV_PD		BIT(1)
#define EDP_PHY_AUX_DRV_PD		BIT(0)
#define EDP_PHY_AUX_IDLE		BIT(2)

#define EDP_PHY_GRF_CON11		0x002c
#define EDP_PHY_AUX_RCV_VCM		GENMASK(14, 12)
#define EDP_PHY_AUX_MODE		GENMASK(11, 10)
#define EDP_PHY_AUX_AMP_SCALE		GENMASK(9, 8)
#define EDP_PHY_AUX_AMP			GENMASK(6, 4)
#define EDP_PHY_AUX_RTERM		GENMASK(2, 0)

#define EDP_PHY_GRF_STATUS0		0x0030
#define EDP_PHY_PLL_RDY			BIT(0)

/* Link rate of the PHY, in units of 100 kHz */
#define EDP_PHY_LINK_RATE_RBR		1620
#define EDP_PHY_LINK_RATE_HBR		2700

/*
 * Drive settings for a voltage swing and pre-emphasis level: the amplitude,
 * its scale and the emphasis written to the PHY. A level pair whose sum
 * exceeds 3 does not exist and is rejected before the lookup.
 */
struct rockchip_naneng_edp_drive {
	u8 amp;
	u8 amp_scale;
	u8 emp;
};

static const struct rockchip_naneng_edp_drive
rockchip_naneng_edp_drive[4][4] = {
	/* voltage swing 0 */
	{ { 0x1, 0x1, 0x0 }, { 0x2, 0x1, 0x4 }, { 0x3, 0x1, 0x8 }, { 0x4, 0x1, 0xd } },
	/* voltage swing 1 */
	{ { 0x3, 0x1, 0x0 }, { 0x5, 0x1, 0x7 }, { 0x6, 0x1, 0x6 } },
	/* voltage swing 2 */
	{ { 0x5, 0x1, 0x0 }, { 0x7, 0x1, 0x4 } },
	/* voltage swing 3 */
	{ { 0x7, 0x1, 0x0 } },
};

struct rockchip_naneng_edp_phy {
	struct udevice *dev;
	struct regmap *grf;
};

static void edp_phy_write(struct rockchip_naneng_edp_phy *phy, uint offset,
			  uint mask, uint value)
{
	regmap_write(phy->grf, offset, (mask << 16) | (value & mask));
}

/*
 * The lanes the link does not use, as a bit per lane: a set bit powers a lane
 * down, or forces its outputs to common mode. The lanes in use are cleared.
 */
static uint edp_phy_lanes_off(unsigned int lanes)
{
	return GENMASK(3, 0) & ~GENMASK(lanes - 1, 0);
}

static void edp_phy_enable_lanes(struct rockchip_naneng_edp_phy *phy,
				 unsigned int lanes)
{
	uint off = edp_phy_lanes_off(lanes);

	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_TX_PD,
		      FIELD_PREP(EDP_PHY_TX_PD, off));
	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_TX_IDLE,
		      FIELD_PREP(EDP_PHY_TX_IDLE, off));
}

static int rockchip_naneng_edp_phy_set_rate(struct rockchip_naneng_edp_phy *phy,
					    const struct phy_configure_opts_dp *dp)
{
	uint value;
	int ret;

	/* the transmitter goes to common mode and off while the PLL is set */
	edp_phy_write(phy, EDP_PHY_GRF_CON0,
		      EDP_PHY_TX_IDLE | EDP_PHY_TX_PD,
		      EDP_PHY_TX_IDLE | EDP_PHY_TX_PD);
	udelay(100);
	edp_phy_write(phy, EDP_PHY_GRF_CON5, EDP_PHY_TX_MODE, 0x3 << 8);
	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_PD_PLL, EDP_PHY_PD_PLL);

	switch (dp->link_rate) {
	case EDP_PHY_LINK_RATE_RBR:
		edp_phy_write(phy, EDP_PHY_GRF_CON1, EDP_PHY_PLL_DIV, 0x4380);
		edp_phy_write(phy, EDP_PHY_GRF_CON2,
			      EDP_PHY_TX_RTERM | EDP_PHY_RATE | EDP_PHY_REF_DIV,
			      FIELD_PREP(EDP_PHY_TX_RTERM, 0x1) |
			      FIELD_PREP(EDP_PHY_RATE, 0x1) |
			      FIELD_PREP(EDP_PHY_REF_DIV, 0x0));
		break;
	case EDP_PHY_LINK_RATE_HBR:
		edp_phy_write(phy, EDP_PHY_GRF_CON1, EDP_PHY_PLL_DIV, 0x3840);
		edp_phy_write(phy, EDP_PHY_GRF_CON2,
			      EDP_PHY_TX_RTERM | EDP_PHY_RATE | EDP_PHY_REF_DIV,
			      FIELD_PREP(EDP_PHY_TX_RTERM, 0x1) |
			      FIELD_PREP(EDP_PHY_RATE, 0x0) |
			      FIELD_PREP(EDP_PHY_REF_DIV, 0x0));
		break;
	}

	edp_phy_write(phy, EDP_PHY_GRF_CON8, EDP_PHY_PLL_CTL_H, 0x0800);
	edp_phy_write(phy, EDP_PHY_GRF_CON9, EDP_PHY_TX_CTL, 0x0000);

	if (dp->ssc)
		edp_phy_write(phy, EDP_PHY_GRF_CON6,
			      EDP_PHY_SSC_DEPTH | EDP_PHY_SSC_EN | EDP_PHY_SSC_CNT,
			      FIELD_PREP(EDP_PHY_SSC_DEPTH, 0x9) |
			      FIELD_PREP(EDP_PHY_SSC_EN, 0x1) |
			      FIELD_PREP(EDP_PHY_SSC_CNT, 0x17d));
	else
		edp_phy_write(phy, EDP_PHY_GRF_CON6, EDP_PHY_SSC_EN, 0);

	/* the PLL comes up first, the lanes wait for it: powered, then released */
	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_PD_PLL, 0);
	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_TX_PD,
		      FIELD_PREP(EDP_PHY_TX_PD, edp_phy_lanes_off(dp->lanes)));
	ret = regmap_read_poll_timeout(phy->grf, EDP_PHY_GRF_STATUS0, value,
				       value & EDP_PHY_PLL_RDY, 100, 1000);
	if (ret) {
		dev_err(phy->dev, "the PLL of the PHY is not ready (status %#x)\n",
			value);
		return ret;
	}

	edp_phy_write(phy, EDP_PHY_GRF_CON5, EDP_PHY_TX_MODE, 0x0);
	edp_phy_write(phy, EDP_PHY_GRF_CON0, EDP_PHY_TX_IDLE,
		      FIELD_PREP(EDP_PHY_TX_IDLE, edp_phy_lanes_off(dp->lanes)));

	return 0;
}

static void rockchip_naneng_edp_phy_set_voltage(struct rockchip_naneng_edp_phy *phy,
						unsigned int lane,
						const struct phy_configure_opts_dp *dp)
{
	const struct rockchip_naneng_edp_drive *drive =
		&rockchip_naneng_edp_drive[dp->voltage[lane]][dp->pre[lane]];

	edp_phy_write(phy, EDP_PHY_GRF_CON3, EDP_PHY_TX_EMP(lane),
		      drive->emp << (4 * lane));
	edp_phy_write(phy, EDP_PHY_GRF_CON4, EDP_PHY_TX_AMP(lane),
		      drive->amp << (4 * lane));
	edp_phy_write(phy, EDP_PHY_GRF_CON5, EDP_PHY_TX_AMP_SCALE(lane),
		      drive->amp_scale << (2 * lane));
}

static int rockchip_naneng_edp_phy_verify_config(const struct phy_configure_opts_dp *dp)
{
	unsigned int lane;

	if (dp->set_rate) {
		switch (dp->link_rate) {
		case EDP_PHY_LINK_RATE_RBR:
		case EDP_PHY_LINK_RATE_HBR:
			break;
		default:
			return -EINVAL;
		}
	}

	switch (dp->lanes) {
	case 1:
	case 2:
	case 4:
		break;
	default:
		return -EINVAL;
	}

	if (dp->set_voltages) {
		for (lane = 0; lane < dp->lanes; lane++) {
			if (dp->voltage[lane] > 3 || dp->pre[lane] > 3)
				return -EINVAL;
			/* the sum of both levels cannot exceed 3 */
			if (dp->voltage[lane] + dp->pre[lane] > 3)
				return -EINVAL;
		}
	}

	return 0;
}

static int rockchip_naneng_edp_phy_set_mode(struct phy *phy, enum phy_mode mode,
					    int submode)
{
	/* the PHY has no other mode than DisplayPort */
	return mode == PHY_MODE_DP ? 0 : -EINVAL;
}

static int rockchip_naneng_edp_phy_power_on(struct phy *phy)
{
	struct rockchip_naneng_edp_phy *priv = dev_get_priv(phy->dev);

	/* everything off: the lanes, their PLL, and the AUX driver and receiver */
	edp_phy_write(priv, EDP_PHY_GRF_CON10,
		      EDP_PHY_AUX_RCV_PD | EDP_PHY_AUX_DRV_PD | EDP_PHY_AUX_IDLE,
		      EDP_PHY_AUX_RCV_PD | EDP_PHY_AUX_DRV_PD | EDP_PHY_AUX_IDLE);
	edp_phy_write(priv, EDP_PHY_GRF_CON0,
		      EDP_PHY_TX_IDLE | EDP_PHY_TX_PD | EDP_PHY_PD_PLL,
		      EDP_PHY_TX_IDLE | EDP_PHY_TX_PD | EDP_PHY_PD_PLL);
	udelay(100);

	/* the AUX channel: single ended, common mode voltage, amplitude, 50 ohm */
	edp_phy_write(priv, EDP_PHY_GRF_CON11,
		      EDP_PHY_AUX_RCV_VCM | EDP_PHY_AUX_MODE |
		      EDP_PHY_AUX_AMP_SCALE | EDP_PHY_AUX_AMP | EDP_PHY_AUX_RTERM,
		      FIELD_PREP(EDP_PHY_AUX_RCV_VCM, 0x4) |
		      FIELD_PREP(EDP_PHY_AUX_MODE, 0x1) |
		      FIELD_PREP(EDP_PHY_AUX_AMP_SCALE, 0x1) |
		      FIELD_PREP(EDP_PHY_AUX_AMP, 0x3) |
		      FIELD_PREP(EDP_PHY_AUX_RTERM, 0x1));

	edp_phy_write(priv, EDP_PHY_GRF_CON10,
		      EDP_PHY_AUX_RCV_PD | EDP_PHY_AUX_DRV_PD, 0);
	udelay(100);

	edp_phy_write(priv, EDP_PHY_GRF_CON10, EDP_PHY_AUX_IDLE, 0);
	mdelay(20);

	return 0;
}

static int rockchip_naneng_edp_phy_power_off(struct phy *phy)
{
	struct rockchip_naneng_edp_phy *priv = dev_get_priv(phy->dev);

	edp_phy_write(priv, EDP_PHY_GRF_CON0, EDP_PHY_TX_IDLE | EDP_PHY_TX_PD,
		      EDP_PHY_TX_IDLE | EDP_PHY_TX_PD);
	udelay(100);
	edp_phy_write(priv, EDP_PHY_GRF_CON5, EDP_PHY_TX_MODE, 0x3 << 8);
	edp_phy_write(priv, EDP_PHY_GRF_CON0, EDP_PHY_PD_PLL, EDP_PHY_PD_PLL);
	edp_phy_write(priv, EDP_PHY_GRF_CON10,
		      EDP_PHY_AUX_RCV_PD | EDP_PHY_AUX_DRV_PD | EDP_PHY_AUX_IDLE,
		      EDP_PHY_AUX_RCV_PD | EDP_PHY_AUX_DRV_PD | EDP_PHY_AUX_IDLE);

	return 0;
}

static int rockchip_naneng_edp_phy_configure(struct phy *phy, void *params)
{
	struct rockchip_naneng_edp_phy *priv = dev_get_priv(phy->dev);
	const struct phy_configure_opts_dp *dp = params;
	unsigned int lane;
	int ret;

	ret = rockchip_naneng_edp_phy_verify_config(dp);
	if (ret) {
		dev_err(priv->dev,
			"invalid DisplayPort parameters: %u lanes at %u.%02u Gbps, set rate %u, lanes %u, voltages %u, drive %u/%u %u/%u %u/%u %u/%u\n",
			dp->lanes, dp->link_rate / 1000, dp->link_rate / 10 % 100,
			dp->set_rate, dp->set_lanes, dp->set_voltages,
			dp->voltage[0], dp->pre[0], dp->voltage[1], dp->pre[1],
			dp->voltage[2], dp->pre[2], dp->voltage[3], dp->pre[3]);
		return ret;
	}

	if (dp->set_rate) {
		ret = rockchip_naneng_edp_phy_set_rate(priv, dp);
		if (ret)
			return log_ret(ret);
	}

	if (dp->set_lanes)
		edp_phy_enable_lanes(priv, dp->lanes);

	if (dp->set_voltages)
		for (lane = 0; lane < dp->lanes; lane++)
			rockchip_naneng_edp_phy_set_voltage(priv, lane, dp);

	return 0;
}

static const struct phy_ops rockchip_naneng_edp_phy_ops = {
	.set_mode	= rockchip_naneng_edp_phy_set_mode,
	.power_on	= rockchip_naneng_edp_phy_power_on,
	.power_off	= rockchip_naneng_edp_phy_power_off,
	.configure	= rockchip_naneng_edp_phy_configure,
};

static int rockchip_naneng_edp_phy_probe(struct udevice *dev)
{
	struct rockchip_naneng_edp_phy *priv = dev_get_priv(dev);
	static const char *const clock_names[] = { "refclk", "pclk" };
	struct reset_ctl reset;
	struct clk clk;
	unsigned int i;
	int ret;

	priv->dev = dev;

	/* the registers of the PHY are the EDP PHY GRF its node sits in */
	priv->grf = syscon_get_regmap(dev_get_parent(dev));
	if (IS_ERR_OR_NULL(priv->grf)) {
		dev_err(dev, "the PHY node does not sit in a syscon\n");
		return -ENODEV;
	}

	/*
	 * 24 MHz reference clock of the PLL and the clock of the GRF registers.
	 * The clock drivers open their gates in case the OS that ran before
	 * closed them.
	 */
	for (i = 0; i < ARRAY_SIZE(clock_names); i++) {
		ret = clk_get_by_name(dev, clock_names[i], &clk);
		if (!ret)
			ret = clk_enable(&clk);
		if (ret == -ENOSYS)
			ret = 0;
		if (ret) {
			dev_err(dev, "cannot enable the %s clock (err=%d)\n",
				clock_names[i], ret);
			return ret;
		}
	}

	/* the APB reset of the GRF: released in case the OS that ran before asserted it */
	if (!reset_get_by_name(dev, "apb", &reset))
		reset_deassert(&reset);

	return 0;
}

static const struct udevice_id rockchip_naneng_edp_phy_ids[] = {
	{ .compatible = "rockchip,rk3568-edp-phy" },
	{ }
};

U_BOOT_DRIVER(rockchip_naneng_edp_phy) = {
	.name		= "rockchip_naneng_edp_phy",
	.id		= UCLASS_PHY,
	.of_match	= rockchip_naneng_edp_phy_ids,
	.ops		= &rockchip_naneng_edp_phy_ops,
	.probe		= rockchip_naneng_edp_phy_probe,
	.priv_auto	= sizeof(struct rockchip_naneng_edp_phy),
};
