// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip RK3568/RK3566 HDMI TX
 *
 * The DesignWare HDMI TX with its Synopsys PHY, the generation of the
 * RK3399: the PHY tables in rk_hdmi.c apply unchanged and the dw_hdmi
 * driver configures the PHY for the pixel clock of the timing.  The video
 * port takes its pixel clock from the HDMI PLL (PLL_HPLL of the PMU CRU),
 * which the assigned-clock-parents of the device tree select, and the
 * reference clock of the HDMI TX, its "ref" clock, is the same PLL: the
 * clock driver sets the PLL to the pixel clock, so the reference is
 * switched from the divided to the direct PLL output when the timing is
 * enabled.  Until then the PLL runs at its reset rate and the reference
 * stays divided by two, as the PHY expects it before it is configured.
 *
 * The DDC pads reach the HDMI TX only when the GRF hands them to it: the
 * hdmi_sdain_msk and hdmi_sclin_msk bits of GRF_VO_CON1, which enable the
 * HDMI function of the pads.  Linux writes them in its probe too; without
 * them the I2C master never sees the bus idle and no EDID is read.
 *
 * The first detailed timing of the EDID that fits the frame buffer is
 * taken, usually the native mode of the monitor.  When the monitor cannot
 * be read over DDC or none of its timings fits, it is driven with 1080p60,
 * which every HDMI monitor accepts.
 */

#include <clk.h>
#include <display.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dw_hdmi.h>
#include <edid.h>
#include <asm/io.h>
#include <asm/arch-rockchip/hardware.h>
#include <power/regulator.h>
#include <string.h>
#include <time.h>
#include <linux/delay.h>
#include "rk3568_hdmi.h"
#include "rk_hdmi.h"

/* GRF_VO_CON1: the SDA/SCL pads belong to the DDC of the HDMI TX, not the GPIOs */
#define RK3568_GRF_VO_CON1		0x0364
#define RK3568_HDMI_SDAIN_MSK		BIT(15)
#define RK3568_HDMI_SCLIN_MSK		BIT(14)
#define RK3568_GRF_GPIO4C_IOMUX_H	0x0074
#define RK3568_GRF_GPIO4D_IOMUX_L	0x0078

/* GPIO4 bank: the DDC pads are C7 (SCL) and D0 (SDA) */
#define RK3568_GPIO4_BASE		0xfe770000
#define RK3568_GPIO_EXT_PORT		0x0070

/* PMU_CRU_CLKSEL_CON8: clk_hdmiphy_ref_sel, 1 selects the HDMI PLL divided by two */
#define RK3568_PMU_CRU_BASE		0xfdd00000
#define RK3568_PMU_CRU_CLKSEL_CON8	0x120
#define RK3568_CLK_HDMI_REF_SEL_HPLL_PH0	BIT(7)
#define RK3568_PMU_CRU_HPLL_CON0		0x040
#define RK3568_PMU_CRU_HPLL_CON1		0x044

/* IH_I2CM_STAT0: status of a DDC transaction */
#define RK3568_I2CM_DONE		BIT(1)
#define RK3568_I2CM_ERROR		BIT(0)

/* the SCDC of an HDMI 2.0 sink tells what the sink receives */
#define RK3568_SCDC_ADDR		0x54
#define RK3568_SCDC_SINK_VERSION	0x01
#define RK3568_SCDC_STATUS_FLAGS_0	0x40
#define RK3568_SCDC_ERR_DET_0		0x50

static const char * const rk3568_hdmi_clock_names[] = { "iahb", "isfr", "ref" };

static const char * const rk3568_hdmi_supply_names[] = {
	"avdd-0v9-supply",
	"avdd-1v8-supply"
};

/* CEA 861 1920x1080p60 (VIC 16) */
static const struct display_timing rk3568_hdmi_fallback_timing = {
	.pixelclock = { 148500000, 148500000, 148500000 },
	.hactive = { 1920, 1920, 1920 },
	.hfront_porch = { 88, 88, 88 },
	.hback_porch = { 148, 148, 148 },
	.hsync_len = { 44, 44, 44 },
	.vactive = { 1080, 1080, 1080 },
	.vfront_porch = { 4, 4, 4 },
	.vback_porch = { 36, 36, 36 },
	.vsync_len = { 5, 5, 5 },
	.flags = DISPLAY_FLAGS_HSYNC_HIGH | DISPLAY_FLAGS_VSYNC_HIGH |
		 DISPLAY_FLAGS_DE_HIGH,
	.hdmi_monitor = true,
};

/*
 * The registers are 32 bit slots (reg-io-width = 4) and are accessed the way
 * dw_hdmi.c does: a byte write raises a bus abort.  The read_reg/write_reg
 * hooks of struct dw_hdmi are not used by the Rockchip driver, they are NULL.
 */
static inline void __iomem *rk3568_hdmi_reg(struct dw_hdmi *hdmi, uint reg)
{
	return (void __iomem *)(hdmi->ioaddr + (reg << 2));
}

static inline u8 rk3568_hdmi_peek(struct dw_hdmi *hdmi, uint reg)
{
	return readl(rk3568_hdmi_reg(hdmi, reg));
}

static inline void rk3568_hdmi_poke(struct dw_hdmi *hdmi, uint reg, u8 val)
{
	writel(val, rk3568_hdmi_reg(hdmi, reg));
}

static bool rk3568_hdmi_timing_fits(const struct display_timing *timing)
{
	if (timing->flags & (DISPLAY_FLAGS_INTERLACED | DISPLAY_FLAGS_DOUBLECLK))
		return false;

	return timing->hactive.typ <= CONFIG_VIDEO_ROCKCHIP_MAX_XRES &&
	       timing->vactive.typ <= CONFIG_VIDEO_ROCKCHIP_MAX_YRES;
}

static bool rk3568_hdmi_mode_valid(struct udevice *dev,
				   const struct display_timing *timing)
{
	return rk3568_hdmi_timing_fits(timing);
}

/* callbacks of the EDID decoder */
static bool rk3568_hdmi_edid_mode_fits(void *priv,
				       const struct display_timing *timing)
{
	return rk3568_hdmi_timing_fits(timing);
}

static bool rk3568_hdmi_edid_mode_any(void *priv,
				      const struct display_timing *timing)
{
	return true;
}

static int rk3568_hdmi_read_timing(struct udevice *dev,
				   struct display_timing *timing)
{
	u8 buf[EDID_EXT_SIZE];
	struct display_timing preferred;
	int bits_per_colour;
	int size, ret;

	size = display_read_edid(dev, buf, sizeof(buf));
	if (size < 0) {
		dev_err(dev, "cannot read the EDID of the monitor, using 1920x1080@60Hz\n");
	} else {
		ret = edid_get_timing_validate(buf, size, timing, &bits_per_colour,
					       rk3568_hdmi_edid_mode_fits, dev);
		if (!ret)
			return 0;
		dev_err(dev, "no detailed timing of the monitor fits the frame buffer, using 1920x1080@60Hz\n");
	}

	/*
	 * Keep the HDMI or DVI kind of the monitor, which says whether it
	 * takes the infoframes and the audio samples.
	 */
	*timing = rk3568_hdmi_fallback_timing;
	if (size >= 0 &&
	    !edid_get_timing_validate(buf, size, &preferred, &bits_per_colour,
				       rk3568_hdmi_edid_mode_any, dev))
		timing->hdmi_monitor = preferred.hdmi_monitor;

	return 0;
}

static int rk3568_hdmi_enable(struct udevice *dev, int panel_bpp,
			      const struct display_timing *edid)
{
	struct rk_hdmi_priv *priv = dev_get_priv(dev);

	/*
	 * The video port has set the HDMI PLL to the pixel clock: the
	 * reference clock of the HDMI TX is the PLL itself from now on.
	 */
	rk_clrreg((void __iomem *)RK3568_PMU_CRU_BASE + RK3568_PMU_CRU_CLKSEL_CON8,
		  RK3568_CLK_HDMI_REF_SEL_HPLL_PH0);

	return dw_hdmi_enable(&priv->hdmi, edid);
}

static int rk3568_hdmi_of_to_plat(struct udevice *dev)
{
	struct rk_hdmi_priv *priv = dev_get_priv(dev);

	/* SCL timing of the PHY I2C master for the 24 MHz reference clock */
	priv->hdmi.i2c_clk_high = 0x7a;
	priv->hdmi.i2c_clk_low = 0x8d;

	return rk_hdmi_of_to_plat(dev);
}

static void rk3568_hdmi_enable_clocks(struct udevice *dev)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(rk3568_hdmi_clock_names); i++) {
		struct clk clk;

		ret = clk_get_by_name(dev, rk3568_hdmi_clock_names[i], &clk);
		if (ret) {
			dev_err(dev, "no %s clock (err=%d)\n",
				rk3568_hdmi_clock_names[i], ret);
			continue;
		}
		/* the gates are open out of reset where the clock driver knows none */
		ret = clk_enable(&clk);
		if (ret && ret != -ENOSYS)
			dev_err(dev, "cannot enable the %s clock (err=%d)\n",
				rk3568_hdmi_clock_names[i], ret);
	}
}

static int rk3568_hdmi_probe(struct udevice *dev)
{
	struct rk_hdmi_priv *priv = dev_get_priv(dev);
	void __iomem *grf = priv->grf;
	unsigned int i;
	u32 mask;
	int ret;

	/* rk_hdmi_of_to_plat() took the GRF base address for the DDC pads */
	if (IS_ERR(grf))
		return PTR_ERR(grf);

	rk3568_hdmi_enable_clocks(dev);

	for (i = 0; i < ARRAY_SIZE(rk3568_hdmi_supply_names); i++) {
		struct udevice *supply;

		ret = device_get_supply_regulator(dev, rk3568_hdmi_supply_names[i],
						  &supply);
		if (!ret)
			regulator_set_enable_if_allowed(supply, true);
	}

	mask = RK3568_HDMI_SDAIN_MSK | RK3568_HDMI_SCLIN_MSK;
	writel((mask << 16) | mask, grf + RK3568_GRF_VO_CON1);

	ret = rk_hdmi_probe(dev);
	if (ret)
		dev_err(dev, "the HDMI TX does not come up, is a monitor connected? (err=%d)\n",
			ret);

	return ret;
}

/* Read one byte over the DDC the way dw_hdmi.c does: 0, -ETIMEDOUT or -EIO */
static int rk3568_hdmi_ddc_read(struct dw_hdmi *hdmi, u8 slave, u8 addr, u8 *val)
{
	ulong start;
	u32 stat;

	rk3568_hdmi_poke(hdmi, HDMI_I2CM_SLAVE, slave);
	rk3568_hdmi_poke(hdmi, HDMI_I2CM_ADDRESS, addr);
	rk3568_hdmi_poke(hdmi, HDMI_IH_I2CM_STAT0, RK3568_I2CM_ERROR | RK3568_I2CM_DONE);
	rk3568_hdmi_poke(hdmi, HDMI_I2CM_OPERATION, HDMI_I2CM_OP_RD8);

	start = get_timer(0);
	for (;;) {
		stat = rk3568_hdmi_peek(hdmi, HDMI_IH_I2CM_STAT0);
		if (stat & (RK3568_I2CM_ERROR | RK3568_I2CM_DONE))
			break;
		if (get_timer(start) >= 50)
			return -ETIMEDOUT;
		udelay(100);
	}
	rk3568_hdmi_poke(hdmi, HDMI_IH_I2CM_STAT0, stat);
	if (stat & RK3568_I2CM_ERROR)
		return -EIO;

	*val = rk3568_hdmi_peek(hdmi, HDMI_I2CM_DATAI);
	return 0;
}

/*
 * Read the base block of the EDID byte by byte: the status of every
 * transaction tells a stuck bus (-ETIMEDOUT) from a sink that does not
 * acknowledge (-EIO) apart, and the block shows what the monitor is.
 */
static void rk3568_hdmi_dump_edid(struct dw_hdmi *hdmi)
{
	const u8 header[] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
	void __iomem *gpio4 = (void __iomem *)RK3568_GPIO4_BASE;
	u8 buf[EDID_SIZE];
	u8 sum = 0;
	u32 val;
	int n, ret;

	rk3568_hdmi_poke(hdmi, HDMI_I2CM_SEGADDR, HDMI_I2CM_SEGADDR_DDC);
	rk3568_hdmi_poke(hdmi, HDMI_I2CM_SEGPTR, 0);

	for (n = 0; n < sizeof(buf); n++) {
		ret = rk3568_hdmi_ddc_read(hdmi, HDMI_I2CM_SLAVE_DDC_ADDR, n, &buf[n]);
		if (ret) {
			val = readl(gpio4 + RK3568_GPIO_EXT_PORT);
			printf("    DDC: %s at EDID byte %d, pads SCL %u SDA %u\n",
			       ret == -ETIMEDOUT ?
			       "the I2C master does not complete" : "not acknowledged",
			       n, (val >> 23) & 1, (val >> 24) & 1);
			return;
		}
		sum += buf[n];
	}

	printf("    DDC: EDID %02x %02x %02x %02x %02x %02x %02x %02x, ",
	       buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);
	if (memcmp(buf, header, sizeof(header)))
		printf("not an EDID");
	else
		printf("%s", sum ? "bad checksum" : "checksum ok");
	printf(", %u extension%s\n", buf[126], buf[126] == 1 ? "" : "s");
}

/* An HDMI 2.0 sink reports over its SCDC whether it receives the TMDS signal */
static void rk3568_hdmi_dump_scdc(struct dw_hdmi *hdmi)
{
	u8 version, flags, errors;
	int ret;

	ret = rk3568_hdmi_ddc_read(hdmi, RK3568_SCDC_ADDR, RK3568_SCDC_SINK_VERSION,
				   &version);
	if (ret) {
		printf("    SCDC: %s\n", ret == -ETIMEDOUT ? "no completion" :
		       "none, not an HDMI 2.0 sink");
		return;
	}
	if (rk3568_hdmi_ddc_read(hdmi, RK3568_SCDC_ADDR, RK3568_SCDC_STATUS_FLAGS_0,
				 &flags))
		flags = 0;
	if (rk3568_hdmi_ddc_read(hdmi, RK3568_SCDC_ADDR, RK3568_SCDC_ERR_DET_0,
				 &errors))
		errors = 0;

	printf("    SCDC: sink %u, TMDS clock %s, lanes locked 0x%x, ",
	       version, flags & BIT(0) ? "detected" : "not detected",
	       (flags >> 1) & 0x7);
	printf("flags 0x%02x, character errors 0x%02x\n", flags, errors);
}

void rk3568_hdmi_dump(struct udevice *dev)
{
	struct rk_hdmi_priv *priv = dev_get_priv(dev);
	struct dw_hdmi *hdmi = &priv->hdmi;
	void __iomem *pmucru = (void __iomem *)RK3568_PMU_CRU_BASE;
	void __iomem *gpio4 = (void __iomem *)RK3568_GPIO4_BASE;
	u32 val;

	val = rk3568_hdmi_peek(hdmi, HDMI_DESIGN_ID) << 8 |
	      rk3568_hdmi_peek(hdmi, HDMI_REVISION_ID);
	printf("    HDMI TX: version 0x%04x", val);
	val = rk3568_hdmi_peek(hdmi, HDMI_PHY_STAT0);
	printf(", hpd %u, pll lock %u, rx sense 0x%x\n",
	       !!(val & HDMI_PHY_HPD), !!(val & HDMI_PHY_TX_PHY_LOCK),
	       (val >> 4) & 0xf);
	val = rk3568_hdmi_peek(hdmi, HDMI_PHY_CONF0);
	printf("    PHY_CONF0 0x%02x (pdz %u, entmds %u, pddq %u, txpwron %u)",
	       val, !!(val & HDMI_PHY_CONF0_PDZ_MASK),
	       !!(val & HDMI_PHY_CONF0_ENTMDS_MASK),
	       !!(val & HDMI_PHY_CONF0_GEN2_PDDQ_MASK),
	       !!(val & HDMI_PHY_CONF0_GEN2_TXPWRON_MASK));
	printf(", MC_PHYRSTZ 0x%02x, I2CM_DIV 0x%02x, STAT0 0x%02x\n",
	       rk3568_hdmi_peek(hdmi, HDMI_MC_PHYRSTZ),
	       rk3568_hdmi_peek(hdmi, HDMI_I2CM_DIV),
	       rk3568_hdmi_peek(hdmi, HDMI_IH_I2CM_STAT0));
	val = readl(gpio4 + RK3568_GPIO_EXT_PORT);
	printf("    I2CM SCL high %u low %u, pads SCL %u SDA %u\n",
	       rk3568_hdmi_peek(hdmi, HDMI_I2CM_SS_SCL_HCNT_0_ADDR),
	       rk3568_hdmi_peek(hdmi, HDMI_I2CM_SS_SCL_LCNT_0_ADDR),
	       (val >> 23) & 1, (val >> 24) & 1);
	val = readl(priv->grf + RK3568_GRF_GPIO4C_IOMUX_H);
	printf("    GPIO4_C7 iomux %u (1 = HDMITX_SCL)",
	       (val >> 12) & 7);
	val = readl(priv->grf + RK3568_GRF_GPIO4D_IOMUX_L);
	printf(", GPIO4_D0 iomux %u (1 = HDMITX_SDA)\n", val & 7);
	val = readl(priv->grf + RK3568_GRF_VO_CON1);
	printf("    GRF_VO_CON1 0x%04x (sdain/sclin 0xc000), ref clock mux %s",
	       val & 0xffff,
	       readl(pmucru + RK3568_PMU_CRU_CLKSEL_CON8) &
	       RK3568_CLK_HDMI_REF_SEL_HPLL_PH0 ? "hpll/2" : "hpll");
	val = readl(pmucru + RK3568_PMU_CRU_HPLL_CON0);
	printf(", HPLL 0x%08x 0x%08x\n", val,
	       readl(pmucru + RK3568_PMU_CRU_HPLL_CON1));

	rk3568_hdmi_dump_edid(hdmi);
	rk3568_hdmi_dump_scdc(hdmi);
}

static const struct dm_display_ops rk3568_hdmi_ops = {
	.read_timing = rk3568_hdmi_read_timing,
	.read_edid = rk_hdmi_read_edid,
	.mode_valid = rk3568_hdmi_mode_valid,
	.enable = rk3568_hdmi_enable,
};

static const struct udevice_id rk3568_hdmi_ids[] = {
	{ .compatible = "rockchip,rk3568-dw-hdmi" },
	{ }
};

U_BOOT_DRIVER(rk3568_hdmi_rockchip) = {
	.name = "rk3568_hdmi_rockchip",
	.id = UCLASS_DISPLAY,
	.of_match = rk3568_hdmi_ids,
	.ops = &rk3568_hdmi_ops,
	.of_to_plat = rk3568_hdmi_of_to_plat,
	.probe = rk3568_hdmi_probe,
	.priv_auto = sizeof(struct rk_hdmi_priv),
};
