// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip RK3588 and RK3568 Video Output Processor (VOP2)
 *
 * Shows a single, unscaled 32bpp window (Cluster0) on the black background
 * of one video port. The device a video port feeds (MIPI DSI, ...) is found
 * through the device tree OF graph and is driven by a video bridge or a
 * display driver.
 *
 * Register sequences follow the Linux driver in
 * drivers/gpu/drm/rockchip/rockchip_drm_vop2.c and rockchip_vop2_reg.c.
 * Both SoCs share the register layout of rk3588_vop.h; what differs is
 * held in the device data of each compatible, see rk3568_vop.h.
 */

#define LOG_CATEGORY UCLASS_VIDEO

#include <clk.h>
#include <display.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/device-internal.h>
#include <dm/ofnode_graph.h>
#include <dm/uclass-internal.h>
#include <event.h>
#include <fdtdec.h>
#include <log.h>
#include <video.h>
#include <video_bridge.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <backlight.h>
#include <lmb.h>
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/log2.h>
#include <regmap.h>
#include <syscon.h>

#if IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_RK3588_EDP) || \
	IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_RK3568_EDP)
#include "rk3588_edp.h"
#endif
#include "rk3588_vop.h"
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3568)
#include "rk3568_vop.h"
#if IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_HDMI) && IS_ENABLED(CONFIG_CMD_VOP)
#include "rk3568_hdmi.h"
#endif
#endif

DECLARE_GLOBAL_DATA_PTR;

/* Id of the Cluster0 window in the overlay layer selection */
#define RK3588_VOP_CLUSTER0_LAYER_SEL_ID	0

/*
 * Read ids of the Cluster0 window on the AXI bus: every window on a bus
 * must use a unique pair.
 */
#define RK3588_VOP_CLUSTER0_AXI_BUS_ID		0
#define RK3588_VOP_CLUSTER0_AXI_YRGB_R_ID	2
#define RK3588_VOP_CLUSTER0_AXI_UV_R_ID		3

/* Layer 0 delay of the Cluster0 window on video port 0, in pixel clocks */
#define RK3588_VOP_CLUSTER0_DLY			4

/*
 * Values of the Cluster mixer control registers. The colour mode bit of
 * the colour control registers is left at 0 (straight colour): set to 1 it
 * pre-multiplies a colour with its pixel alpha.
 */
#define RK3588_VOP_MIX_BLEND_PER_PIX		1
#define RK3588_VOP_MIX_ALPHA_NO_SATURATION	BIT(4)
#define RK3588_VOP_MIX_FACTOR_ONE		1
#define RK3588_VOP_MIX_FACTOR_SRC_INVERSE	3
#define RK3588_VOP_MIX_FACTOR_SRC_GLOBAL	5

struct rk3588_vop_priv;
struct rk3588_vop_mode;

/**
 * struct rk3588_vop_output - a VOP2 output interface
 * @ep_id: endpoint id (ROCKCHIP_VOP2_EP_*) used in the VOP2 "ports" node
 * @name: name of the interface
 * @out_mode: format of the pixels the interface takes, RK3588_VP_OUT_MODE_*
 * @setup: route video port @vp to the interface for @timing and return the
 *	   DCLK rate to set, 0 if the video port cannot drive the interface
 */
struct rk3588_vop_output {
	u32 ep_id;
	const char *name;
	unsigned int out_mode;
	unsigned long (*setup)(struct rk3588_vop_priv *vop, unsigned int vp,
			       const struct display_timing *timing);
};

/**
 * struct rockchip_vop_data - what differs between the VOP2 of the SoCs
 * @version: value of the version register
 * @version_mask: bits of the version register that have to match
 * @num_vps: number of video ports
 * @bg_dly: background mixer delay of each video port, in pixel clocks
 * @layer_sel_id: id of the primary window in the overlay layer selection
 * @win_base: register base of the primary window
 * @win_vp_shift: bit position of the video port field of the primary window
 *		  in OVL_PORT_SEL
 * @layer_sel_width: bits of a layer field in the overlay layer selection
 * @num_layers: layers of the overlay layer selection
 * @setup_window: show the framebuffer on the primary window
 * @setup_mix: control registers of the primary window's mixer and its layer
 *	       delay, optional
 * @outputs: the output interfaces the SoC has and the driver drives
 * @has_pd_ctrl: the SYS_PD_CTRL register exists and is cleared at enable
 * @port_sel_fixed: fixed value of the OVL_PORT_SEL last-layer fields of the
 *		    video ports beyond @port_sel_vps (RK3588: video port 3)
 * @port_sel_vps: number of video ports whose last layer OVL_PORT_SEL selects
 * @power_up: brings the video output domain up before the registers are used
 */
struct rockchip_vop_data {
	u32 version;
	u32 version_mask;
	unsigned int num_vps;
	const u8 *bg_dly;
	u32 layer_sel_id;
	u32 win_base;
	unsigned int win_vp_shift;
	unsigned int layer_sel_width;
	unsigned int num_layers;
	void (*setup_window)(struct rk3588_vop_priv *vop, ulong fb,
			     const struct rk3588_vop_mode *mode);
	void (*setup_mix)(struct rk3588_vop_priv *vop);
	const struct rk3588_vop_output *outputs;
	bool has_pd_ctrl;
	u32 port_sel_fixed;
	unsigned int port_sel_vps;
	void (*power_up)(struct rk3588_vop_priv *vop);
};

/**
 * struct rk3588_vop_priv - private data of the VOP2
 * @regs: VOP2 register base
 * @vop_grf: VOP GRF, selects the transmitter of the HDMI/eDP interface
 * @aclk: AXI interface clock
 * @hclk: register interface clock
 * @pclk: APB clock, optional
 * @dclk: pixel clock of the video port in use
 * @vp: video port in use
 * @data: the SoC the VOP2 belongs to
 * @output: the VOP2 output wired to the video port
 * @dclk_div: DCLK cycles per quarter pixel clock
 */
struct rk3588_vop_priv {
	void __iomem *regs;
	struct regmap *vop_grf;
	struct clk aclk;
	struct clk hclk;
	struct clk pclk;
	struct clk dclk;
	unsigned int vp;
	const struct rockchip_vop_data *data;
	const struct rk3588_vop_output *output;
	unsigned int dclk_div;
};

/* Background mixer delay of each video port, in pixel clocks */
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
static const u8 rk3588_vop_bg_dly[RK3588_VOP_NUM_VPS] = { 54, 54, 52, 52 };
#endif
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3568)
static const u8 rk3568_vop_bg_dly[RK3568_VOP_NUM_VPS] = { 42, 40, 40 };
#endif

/**
 * struct rk3588_vop_mode - display timing as used by the VOP2 registers
 * @hdisplay: horizontal active pixels
 * @hsync_start: pixels from the start of the line to the sync pulse
 * @hsync_len: horizontal sync pulse width
 * @htotal: total pixels per line
 * @vdisplay: vertical active lines
 * @vsync_start: lines from the start of the frame to the sync pulse
 * @vsync_len: vertical sync pulse width
 * @vtotal: total lines per frame
 */
struct rk3588_vop_mode {
	u16 hdisplay;
	u16 hsync_start;
	u16 hsync_len;
	u16 htotal;
	u16 vdisplay;
	u16 vsync_start;
	u16 vsync_len;
	u16 vtotal;
};

static inline u32 vop_read(struct rk3588_vop_priv *vop, u32 offset)
{
	return readl(vop->regs + offset);
}

static inline void vop_write(struct rk3588_vop_priv *vop, u32 offset, u32 val)
{
	writel(val, vop->regs + offset);
}

static void vop_cfg_done(struct rk3588_vop_priv *vop)
{
	vop_write(vop, RK3588_VOP_REG_CFG_DONE,
		  RK3588_VOP_CFG_DONE_EN | RK3588_VOP_CFG_DONE_VP(vop->vp));
}

#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
/**
 * rk3588_vop_setup_mipi() - route a video port to a MIPI DSI interface
 *
 * A MIPI DSI interface takes one pixel per four DCLK cycles:
 *
 *   dclk = n * dclk_core,  dclk_core = if_pixclk = dclk_out = pixclk / 4
 *
 * with n the largest of 4, 2, 1 that keeps dclk within the DCLK limit.
 * The divider registers hold log2 of the ratio to dclk.
 *
 * MIPI DSI0 can be driven by video port 2 and 3, MIPI DSI1 by video port
 * 1, 2 and 3.
 */
static unsigned long rk3588_vop_setup_mipi(struct rk3588_vop_priv *vop,
					   unsigned int vp,
					   const struct display_timing *timing)
{
	bool mipi1 = vop->output->ep_id == ROCKCHIP_VOP2_EP_MIPI1;
	unsigned long pixclk = timing->pixelclock.typ;
	unsigned long core = pixclk / 4;
	unsigned int n;
	int mux;
	u32 die, dip, div;

	if (mipi1)
		mux = vp == 1 ? 3 : vp == 3 ? 1 : vp == 2 ? 0 : -1;
	else
		mux = vp == 3 ? 1 : vp == 2 ? 0 : -1;
	if (mux < 0)
		return 0;

	if (core * 4 <= RK3588_VOP_DCLK_MAX)
		n = 4;
	else if (core * 2 <= RK3588_VOP_DCLK_MAX)
		n = 2;
	else if (core <= RK3588_VOP_DCLK_MAX)
		n = 1;
	else
		return 0;
	vop->dclk_div = n;

	die = vop_read(vop, RK3588_VOP_DSP_IF_EN);
	dip = vop_read(vop, RK3588_VOP_DSP_IF_POL);
	div = vop_read(vop, RK3588_VOP_DSP_IF_CTRL);

	if (mipi1) {
		div &= ~RK3588_VOP_IF_MIPI1_PCLK_DIV;
		die &= ~RK3588_VOP_IF_MIPI1_MUX;
		die |= RK3588_VOP_IF_EN_MIPI1 |
		       FIELD_PREP(RK3588_VOP_IF_MIPI1_MUX, mux);
	} else {
		div &= ~RK3588_VOP_IF_MIPI0_PCLK_DIV;
		die &= ~RK3588_VOP_IF_MIPI0_MUX;
		die |= RK3588_VOP_IF_EN_MIPI0 |
		       FIELD_PREP(RK3588_VOP_IF_MIPI0_MUX, mux);
	}
	dip |= RK3588_VOP_IF_POL_CFG_DONE_IMD;

	vop_write(vop, RK3588_VP_BASE(vp) + RK3588_VP_CLK_CTRL,
		  FIELD_PREP(RK3588_VP_CLK_CTRL_DCLK_CORE_DIV, ilog2(n)) |
		  FIELD_PREP(RK3588_VP_CLK_CTRL_DCLK_OUT_DIV, ilog2(n)));
	vop_write(vop, RK3588_VOP_DSP_IF_EN, die);
	vop_write(vop, RK3588_VOP_DSP_IF_CTRL, div);
	vop_write(vop, RK3588_VOP_DSP_IF_POL, dip);

	return core * n;
}

/**
 * rk3588_vop_setup_edp() - route a video port to an eDP interface
 *
 * An eDP interface takes one pixel per DCLK cycle:
 *
 *   dclk = if_pixclk = if_dclk = pixclk,  dclk_core = pixclk / 4
 *
 * eDP0 and eDP1 can be driven by video ports 0 to 2. The interface shares
 * its pins with the HDMI TX of the same number: the VOP GRF selects the
 * eDP TX as the transmitter.
 */
static unsigned long rk3588_vop_setup_edp(struct rk3588_vop_priv *vop,
					  unsigned int vp,
					  const struct display_timing *timing)
{
	bool edp1 = vop->output->ep_id == ROCKCHIP_VOP2_EP_EDP1;
	unsigned long pixclk = timing->pixelclock.typ;
	u32 die, div, dip, mode;

	if (vp > 2 || !vop->vop_grf)
		return 0;
	vop->dclk_div = 4;

	die = vop_read(vop, RK3588_VOP_DSP_IF_EN);
	div = vop_read(vop, RK3588_VOP_DSP_IF_CTRL);
	dip = vop_read(vop, RK3588_VOP_DSP_IF_POL);

	/* no division: the interface pixel clock is the DCLK */
	if (edp1) {
		div &= ~(RK3588_VOP_IF_EDP_HDMI1_DCLK_DIV |
			 RK3588_VOP_IF_EDP_HDMI1_PCLK_DIV);
		die &= ~RK3588_VOP_IF_EDP_HDMI1_MUX;
		die |= RK3588_VOP_IF_EN_EDP1 |
		       FIELD_PREP(RK3588_VOP_IF_EDP_HDMI1_MUX, vp);
		mode = RK3588_VOP_GRF_EDP1_MODE;
	} else {
		div &= ~(RK3588_VOP_IF_EDP_HDMI0_DCLK_DIV |
			 RK3588_VOP_IF_EDP_HDMI0_PCLK_DIV);
		die &= ~RK3588_VOP_IF_EDP_HDMI0_MUX;
		die |= RK3588_VOP_IF_EN_EDP0 |
		       FIELD_PREP(RK3588_VOP_IF_EDP_HDMI0_MUX, vp);
		mode = RK3588_VOP_GRF_EDP0_MODE;
	}
	dip |= RK3588_VOP_IF_POL_CFG_DONE_IMD;

	vop_write(vop, RK3588_VP_BASE(vp) + RK3588_VP_CLK_CTRL,
		  FIELD_PREP(RK3588_VP_CLK_CTRL_DCLK_CORE_DIV, ilog2(4)) |
		  FIELD_PREP(RK3588_VP_CLK_CTRL_DCLK_OUT_DIV, 0));
	vop_write(vop, RK3588_VOP_DSP_IF_EN, die);
	vop_write(vop, RK3588_VOP_DSP_IF_CTRL, div);
	vop_write(vop, RK3588_VOP_DSP_IF_POL, dip);

	/* the eDP TX is the transmitter of the shared pins */
	regmap_write(vop->vop_grf, RK3588_VOP_GRF_CON2,
		     (mode << 16) | mode);

	return pixclk;
}

static const struct rk3588_vop_output rk3588_vop_outputs[] = {
	{ ROCKCHIP_VOP2_EP_MIPI0, "MIPI DSI0", RK3588_VP_OUT_MODE_P888,
	  rk3588_vop_setup_mipi },
	{ ROCKCHIP_VOP2_EP_MIPI1, "MIPI DSI1", RK3588_VP_OUT_MODE_P888,
	  rk3588_vop_setup_mipi },
	{ ROCKCHIP_VOP2_EP_EDP0, "eDP0", RK3588_VP_OUT_MODE_AAAA,
	  rk3588_vop_setup_edp },
	{ ROCKCHIP_VOP2_EP_EDP1, "eDP1", RK3588_VP_OUT_MODE_AAAA,
	  rk3588_vop_setup_edp },
	{ }
};

static void rk3588_vop_setup_cluster(struct rk3588_vop_priv *vop, ulong fb,
				     const struct rk3588_vop_mode *mode);
static void rk3588_vop_setup_cluster_mix(struct rk3588_vop_priv *vop);

static const struct rockchip_vop_data rk3588_vop_data = {
	.version = RK3588_VOP_VERSION,
	.version_mask = GENMASK(31, 0),
	.num_vps = RK3588_VOP_NUM_VPS,
	.bg_dly = rk3588_vop_bg_dly,
	.layer_sel_id = RK3588_VOP_CLUSTER0_LAYER_SEL_ID,
	.win_base = RK3588_VOP_WIN_CLUSTER0_BASE,
	/* the video port of Cluster0 in OVL_PORT_SEL */
	.win_vp_shift = 16,
	.layer_sel_width = RK3588_VOP_LAYER_SEL_WIDTH,
	.num_layers = RK3588_VOP_NUM_LAYERS,
	.setup_window = rk3588_vop_setup_cluster,
	.setup_mix = rk3588_vop_setup_cluster_mix,
	.outputs = rk3588_vop_outputs,
	.has_pd_ctrl = true,
	/* the last layer field of video port 3 is fixed */
	.port_sel_fixed = (RK3588_VOP_PORT_NO_LAYERS - 1) << (4 * 3),
	.port_sel_vps = RK3588_VOP_NUM_VPS - 1,
};
#endif

#if IS_ENABLED(CONFIG_ROCKCHIP_RK3568)
/**
 * rk3568_vop_setup_hdmi() - route a video port to the HDMI TX
 *
 * The HDMI TX takes one pixel per DCLK cycle:
 *
 *   dclk = if_pixclk = if_dclk = pixclk,  dclk_core = pixclk / 4
 *
 * as 10 bit components, which only video port 0 can output, and the syncs
 * with the polarity of the timing.  Out of reset the interface drives them
 * negative, which a monitor with positive syncs does not decode.
 */
static unsigned long rk3568_vop_setup_hdmi(struct rk3588_vop_priv *vop,
					   unsigned int vp,
					   const struct display_timing *timing)
{
	unsigned long pixclk = timing->pixelclock.typ;
	u32 die, dip, pol = 0;

	if (vp != 0 || pixclk > RK3588_VOP_DCLK_MAX)
		return 0;
	vop->dclk_div = 4;

	die = vop_read(vop, RK3588_VOP_DSP_IF_EN);
	dip = vop_read(vop, RK3588_VOP_DSP_IF_POL);

	die &= ~RK3568_VOP_IF_HDMI_MUX;
	die |= RK3568_VOP_IF_EN_HDMI |
	       FIELD_PREP(RK3568_VOP_IF_HDMI_MUX, vp);

	if (timing->flags & DISPLAY_FLAGS_HSYNC_HIGH)
		pol |= RK3568_VOP_IF_POL_HSYNC_POSITIVE;
	if (timing->flags & DISPLAY_FLAGS_VSYNC_HIGH)
		pol |= RK3568_VOP_IF_POL_VSYNC_POSITIVE;
	dip &= ~RK3568_VOP_IF_POL_HDMI_PIN;
	dip |= pol | RK3588_VOP_IF_POL_CFG_DONE_IMD;

	vop_write(vop, RK3588_VOP_DSP_IF_EN, die);
	vop_write(vop, RK3588_VOP_DSP_IF_POL, dip);

	return pixclk;
}

/**
 * rk3568_vop_setup_edp() - route a video port to the eDP TX controller
 *
 * The eDP TX takes one pixel per DCLK cycle:
 *
 *   dclk = if_pixclk = if_dclk = pixclk
 *
 * from any of the three video ports, and the syncs with the polarity of the
 * timing. The controller is told the same polarity for its stream
 * attributes; it sends no video while the two differ.
 */
static unsigned long rk3568_vop_setup_edp(struct rk3588_vop_priv *vop,
					  unsigned int vp,
					  const struct display_timing *timing)
{
	unsigned long pixclk = timing->pixelclock.typ;
	u32 die, dip, pol = 0;

	if (vp >= RK3568_VOP_NUM_VPS || pixclk > RK3588_VOP_DCLK_MAX)
		return 0;
	vop->dclk_div = 4;

	die = vop_read(vop, RK3588_VOP_DSP_IF_EN);
	dip = vop_read(vop, RK3588_VOP_DSP_IF_POL);

	die &= ~RK3568_VOP_IF_EDP_MUX;
	die |= RK3568_VOP_IF_EN_EDP |
	       FIELD_PREP(RK3568_VOP_IF_EDP_MUX, vp);

	if (timing->flags & DISPLAY_FLAGS_HSYNC_HIGH)
		pol |= RK3568_VOP_IF_POL_EDP_HSYNC_POSITIVE;
	if (timing->flags & DISPLAY_FLAGS_VSYNC_HIGH)
		pol |= RK3568_VOP_IF_POL_EDP_VSYNC_POSITIVE;
	dip &= ~RK3568_VOP_IF_POL_EDP_PIN;
	dip |= pol | RK3588_VOP_IF_POL_CFG_DONE_IMD;

	vop_write(vop, RK3588_VOP_DSP_IF_EN, die);
	vop_write(vop, RK3588_VOP_DSP_IF_POL, dip);

	return pixclk;
}

/**
 * rk3568_vop_setup_esmart() - show a linear ARGB8888 framebuffer unscaled
 * on the Esmart0 window
 *
 * The Linux driver and the vendor U-Boot take a Smart or Esmart window as
 * the primary plane of the RK3568, the Cluster windows are overlays there.
 * The Cluster0 window, the primary plane of the RK3588, brought up no
 * pixels on this SoC although its registers, the layer routing and the DMA
 * path looked right; the Esmart0 window did on the first try.
 *
 * @vop: the VOP2
 * @fb: physical address of the framebuffer, hdisplay pixels per line
 * @mode: display timing
 */
static void rk3568_vop_setup_esmart(struct rk3588_vop_priv *vop, ulong fb,
				    const struct rk3588_vop_mode *mode)
{
	void __iomem *win = vop->regs + RK3568_VOP_ESMART0_BASE;
	u32 size = (mode->vdisplay - 1) << 16 | (mode->hdisplay - 1);

	/* no scaling: the scale factors keep their reset value */
	writel(0, win + RK3568_VOP_ESMART_REGION0_SCL_CTRL);

	writel(mode->hdisplay, win + RK3568_VOP_ESMART_REGION0_VIR);
	writel(fb, win + RK3568_VOP_ESMART_REGION0_MST_YRGB);
	writel(size, win + RK3568_VOP_ESMART_REGION0_ACT_INFO);
	writel(size, win + RK3568_VOP_ESMART_REGION0_DSP_INFO);
	writel(0, win + RK3568_VOP_ESMART_REGION0_DSP_OFFSET);

	writel(RK3568_VOP_ESMART_REGION0_EN |
	       FIELD_PREP(RK3568_VOP_ESMART_REGION0_FMT, RK3568_VOP_ESMART_FMT_ARGB8888),
	       win + RK3568_VOP_ESMART_REGION0_MST_CTL);

	/* the line delay of the Esmart0 window on video port 0 */
	clrsetbits_le32(vop->regs + RK3568_VOP_SMART_DLY_NUM,
			RK3568_VOP_SMART_DLY_ESMART0,
			FIELD_PREP(RK3568_VOP_SMART_DLY_ESMART0, RK3568_VOP_ESMART0_DLY));
}

static void rk3568_vop_power_up(struct rk3588_vop_priv *vop)
{
	void __iomem *pmu = (void __iomem *)RK3568_PMU_BASE;

	/* the domain may be down after the loader or a warm boot */
	writel(RK3568_PMU_PD_VO_DWN_ENA << 16, pmu + RK3568_PMU_PWR_GATE_SFTCON);
	mdelay(1);
}

static const struct rk3588_vop_output rk3568_vop_outputs[] = {
	{ ROCKCHIP_VOP2_EP_HDMI0, "HDMI", RK3588_VP_OUT_MODE_AAAA,
	  rk3568_vop_setup_hdmi },
	/*
	 * The eDP TX of the RK3568 takes its pixels in the 24 bit mapping
	 * (P888, {R[7:0], 2'b0} per component): with the 30 bit one (AAAA)
	 * its output stays black while the stream looks valid. The RK3588
	 * eDP TX takes AAAA.
	 */
	{ ROCKCHIP_VOP2_EP_EDP0, "eDP", RK3588_VP_OUT_MODE_P888,
	  rk3568_vop_setup_edp },
	{ }
};

static const struct rockchip_vop_data rk3568_vop_data = {
	.version = RK3568_VOP_VERSION,
	/* the svn build of the RTL differs between revisions of the SoC */
	.version_mask = GENMASK(31, 16),
	.num_vps = RK3568_VOP_NUM_VPS,
	.bg_dly = rk3568_vop_bg_dly,
	/* the Esmart0 window on layer 0, the primary plane of the Linux driver */
	.layer_sel_id = RK3568_VOP_ESMART0_LAYER_SEL_ID,
	.win_base = RK3568_VOP_ESMART0_BASE,
	/* the video port of Esmart0 in OVL_PORT_SEL */
	.win_vp_shift = 24,
	.layer_sel_width = 3,
	.num_layers = RK3588_VOP_NUM_LAYERS,
	.setup_window = rk3568_vop_setup_esmart,
	.outputs = rk3568_vop_outputs,
	.port_sel_vps = RK3568_VOP_NUM_VPS,
	.power_up = rk3568_vop_power_up,
};
#endif

static const struct rk3588_vop_output *vop_find_output(const struct rockchip_vop_data *data,
						       u32 ep_id)
{
	const struct rk3588_vop_output *output;

	for (output = data->outputs; output->name; output++)
		if (output->ep_id == ep_id)
			return output;

	return NULL;
}

static int rk3588_vop_mode_from_timing(const struct display_timing *timing,
				       struct rk3588_vop_mode *mode)
{
	if (timing->flags & (DISPLAY_FLAGS_INTERLACED | DISPLAY_FLAGS_DOUBLECLK))
		return -EINVAL;

	mode->hdisplay = timing->hactive.typ;
	mode->hsync_len = timing->hsync_len.typ;
	mode->hsync_start = mode->hdisplay + timing->hfront_porch.typ;
	mode->htotal = mode->hsync_start + mode->hsync_len +
		       timing->hback_porch.typ;

	mode->vdisplay = timing->vactive.typ;
	mode->vsync_len = timing->vsync_len.typ;
	mode->vsync_start = mode->vdisplay + timing->vfront_porch.typ;
	mode->vtotal = mode->vsync_start + mode->vsync_len +
		       timing->vback_porch.typ;

	return 0;
}

/* Scale factor of the post scaler for a 12.0 fixed point ratio of 1.0 */
static u16 rk3588_vop_scale2(u16 src, u16 dst)
{
	return ((src - 1) << 12) / (dst - 1);
}

/**
 * rk3588_vop_post_config() - configure the post scaler of the video port
 *
 * The active area covers the whole display, so the post scaler is left
 * idle and the background is black.
 */
static void rk3588_vop_post_config(struct rk3588_vop_priv *vop,
				   const struct rk3588_vop_mode *mode)
{
	unsigned int vp = vop->vp;
	u32 base = RK3588_VP_BASE(vp);
	u16 hact_st = mode->htotal - mode->hsync_start;
	u16 vact_st = mode->vtotal - mode->vsync_start;
	u16 hsize = rounddown(mode->hdisplay, 2);
	u16 vsize = rounddown(mode->vdisplay, 2);
	u32 bg_dly = vop->data->bg_dly[vp];

	vop_write(vop, RK3588_VOP_VP_BG_MIX_CTRL(vp),
		  FIELD_PREP(RK3588_VOP_VP_BG_MIX_CTRL_BG_DLY, bg_dly));
	vop_write(vop, base + RK3588_VP_PRE_SCAN_HTIMING,
		  (bg_dly + (mode->hdisplay >> 1) - 1) << 16 | mode->hsync_len);

	vop_write(vop, base + RK3588_VP_POST_DSP_HACT_INFO,
		  hact_st << 16 | (hact_st + hsize));
	vop_write(vop, base + RK3588_VP_POST_DSP_VACT_INFO,
		  vact_st << 16 | (vact_st + vsize));
	vop_write(vop, base + RK3588_VP_POST_SCL_FACTOR_YRGB,
		  rk3588_vop_scale2(mode->vdisplay, vsize) << 16 |
		  rk3588_vop_scale2(mode->hdisplay, hsize));
	vop_write(vop, base + RK3588_VP_POST_SCL_CTRL,
		  (mode->hdisplay != hsize ? RK3588_VP_POST_SCL_CTRL_HSCALEDOWN : 0) |
		  (mode->vdisplay != vsize ? RK3588_VP_POST_SCL_CTRL_VSCALEDOWN : 0));
	vop_write(vop, base + RK3588_VP_DSP_BG, 0);
}

static void rk3588_vop_mode_set(struct rk3588_vop_priv *vop,
				const struct rk3588_vop_mode *mode)
{
	unsigned int vp = vop->vp;
	u32 base = RK3588_VP_BASE(vp);
	u16 hact_st = mode->htotal - mode->hsync_start;
	u16 vact_st = mode->vtotal - mode->vsync_start;

	vop_write(vop, base + RK3588_VP_DSP_HTOTAL_HS_END,
		  mode->htotal << 16 | mode->hsync_len);
	vop_write(vop, base + RK3588_VP_DSP_HACT_ST_END,
		  hact_st << 16 | (hact_st + mode->hdisplay));
	vop_write(vop, base + RK3588_VP_DSP_VACT_ST_END,
		  vact_st << 16 | (vact_st + mode->vdisplay));
	vop_write(vop, RK3588_VOP_VP_LINE_FLAG(vp),
		  (vact_st + mode->vdisplay) << 16 | (vact_st + mode->vdisplay));
	vop_write(vop, base + RK3588_VP_DSP_VTOTAL_VS_END,
		  mode->vtotal << 16 | mode->vsync_len);
	vop_write(vop, base + RK3588_VP_MIPI_CTRL, 0);

	rk3588_vop_post_config(vop, mode);
	vop_cfg_done(vop);

	/*
	 * The eDP TX takes its pixels as 10 bit components; the MIPI DSI
	 * controllers take 8 bit, dithered down from the 10 bit internal path.
	 */
	vop_write(vop, base + RK3588_VP_DSP_CTRL,
		  FIELD_PREP(RK3588_VP_DSP_CTRL_OUT_MODE, vop->output->out_mode) |
		  (vop->output->out_mode == RK3588_VP_OUT_MODE_P888 ?
		   RK3588_VP_DSP_CTRL_PRE_DITHER_DOWN_EN : 0));
}

/**
 * rk3588_vop_setup_overlay() - show the primary window on layer 0
 *
 * The overlay registers are shared by all video ports. Only the video port
 * in use owns layers, the others are set to own none.
 */
static void rk3588_vop_setup_overlay(struct rk3588_vop_priv *vop)
{
	const struct rockchip_vop_data *data = vop->data;
	unsigned int vp = vop->vp;
	u32 win = data->layer_sel_id;
	u32 win_mask = (1u << data->layer_sel_width) - 1;
	u32 port_sel, layer_sel, old_port_sel, old_layer_sel;
	u32 displaced, ovl_ctrl, val, mask;
	unsigned int layer, shift;
	int ret;

	/*
	 * The windows keep the video port they are attached to, except the
	 * primary window: it goes to the video port in use. Its field sits at
	 * a different place on each SoC (Cluster0 on the RK3588, Esmart0 on
	 * the RK3568); left at its reset value of video port 0, a window on
	 * video port 1 shows nothing.
	 */
	old_port_sel = vop_read(vop, RK3588_VOP_OVL_PORT_SEL);
	port_sel = old_port_sel & GENMASK(31, 16);
	port_sel &= ~(0x3 << data->win_vp_shift);
	port_sel |= (vp & 0x3) << data->win_vp_shift;
	for (layer = 0; layer < data->port_sel_vps; layer++)
		port_sel |= (layer == vp ? 0 : RK3588_VOP_PORT_NO_LAYERS) << (4 * layer);
	port_sel |= data->port_sel_fixed;

	/*
	 * The window takes layer 0. Swap it with the window shown on
	 * layer 0 so that no window is selected by two layers.
	 */
	old_layer_sel = vop_read(vop, RK3588_VOP_OVL_LAYER_SEL);
	layer_sel = old_layer_sel;
	for (layer = 0; layer < data->num_layers; layer++)
		if (((layer_sel >> RK3588_VOP_LAYER_SEL_SHIFT(layer)) & win_mask) == win)
			break;
	if (layer == data->num_layers)
		layer = 0;

	shift = RK3588_VOP_LAYER_SEL_SHIFT(layer);
	mask = win_mask << shift;
	displaced = (layer_sel & mask) >> shift;
	layer_sel = (layer_sel & ~win_mask) | RK3588_VOP_LAYER_SEL(0, win);
	layer_sel = (layer_sel & ~mask) | (displaced << shift);

	ovl_ctrl = vop_read(vop, RK3588_VOP_OVL_CTRL) &
		   ~(RK3588_VOP_OVL_CTRL_LAYSEL_REGDONE_SEL |
		     RK3588_VOP_OVL_CTRL_LAYSEL_REGDONE_IMD |
		     RK3588_VOP_OVL_CTRL_YUV_MODE(vp));
	if (layer_sel != old_layer_sel || port_sel != old_port_sel)
		ovl_ctrl |= FIELD_PREP(RK3588_VOP_OVL_CTRL_LAYSEL_REGDONE_SEL, vp);
	vop_write(vop, RK3588_VOP_OVL_CTRL, ovl_ctrl);

	if (port_sel != old_port_sel) {
		vop_write(vop, RK3588_VOP_OVL_PORT_SEL, port_sel);
		vop_cfg_done(vop);
		/* the new port routing takes effect at the next frame */
		ret = readl_poll_timeout(vop->regs + RK3588_VOP_OVL_PORT_SEL,
					 val, val == port_sel, 50000);
		if (ret)
			log_debug("overlay port routing not taken yet\n");
	}
	vop_write(vop, RK3588_VOP_OVL_LAYER_SEL, layer_sel);

	if (data->setup_mix)
		data->setup_mix(vop);
}

#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
/**
 * rk3588_vop_setup_cluster_mix() - control registers of the Cluster0 mixer
 *
 * A Cluster blends a top sub-window over its bottom one. With a single
 * window the top one is all zero, so the bottom window is the output: its
 * colour goes straight through, pre-multiplied it would be scaled with the
 * pixel alpha, which is 0 in a U-Boot framebuffer. Its pixel alpha is passed
 * on to the next mixer, as the Linux driver does.
 */
static void rk3588_vop_setup_cluster_mix(struct rk3588_vop_priv *vop)
{
	vop_write(vop, RK3588_VOP_CLUSTER0_MIX_SRC_COLOR_CTRL,
		  FIELD_PREP(RK3588_VOP_MIX_FACTOR_MODE, RK3588_VOP_MIX_FACTOR_SRC_GLOBAL) |
		  RK3588_VOP_MIX_ALPHA_EN);
	vop_write(vop, RK3588_VOP_CLUSTER0_MIX_DST_COLOR_CTRL,
		  FIELD_PREP(RK3588_VOP_MIX_FACTOR_MODE, RK3588_VOP_MIX_FACTOR_SRC_INVERSE) |
		  FIELD_PREP(RK3588_VOP_MIX_GLB_ALPHA, 0xff));
	vop_write(vop, RK3588_VOP_CLUSTER0_MIX_SRC_ALPHA_CTRL,
		  FIELD_PREP(RK3588_VOP_MIX_FACTOR_MODE, RK3588_VOP_MIX_FACTOR_ONE));
	vop_write(vop, RK3588_VOP_CLUSTER0_MIX_DST_ALPHA_CTRL,
		  RK3588_VOP_MIX_ALPHA_NO_SATURATION |
		  FIELD_PREP(RK3588_VOP_MIX_BLEND_MODE, RK3588_VOP_MIX_BLEND_PER_PIX) |
		  FIELD_PREP(RK3588_VOP_MIX_FACTOR_MODE, RK3588_VOP_MIX_FACTOR_SRC_INVERSE));

	vop_write(vop, RK3588_VOP_CLUSTER_DLY_NUM,
		  FIELD_PREP(RK3588_VOP_CLUSTER_DLY_NUM_CLUSTER0_0, RK3588_VOP_CLUSTER0_DLY) |
		  FIELD_PREP(RK3588_VOP_CLUSTER_DLY_NUM_CLUSTER0_1, RK3588_VOP_CLUSTER0_DLY));
}

/**
 * rk3588_vop_setup_cluster() - show a linear ARGB8888 framebuffer unscaled
 * on the Cluster0 window
 *
 * @vop: the VOP2
 * @fb: physical address of the framebuffer, hdisplay pixels per line
 * @mode: display timing
 */
static void rk3588_vop_setup_cluster(struct rk3588_vop_priv *vop, ulong fb,
				     const struct rk3588_vop_mode *mode)
{
	void __iomem *win = vop->regs + RK3588_VOP_WIN_CLUSTER0_BASE;
	u32 size = (mode->vdisplay - 1) << 16 | (mode->hdisplay - 1);

	writel(FIELD_PREP(RK3588_VOP_WIN_CTRL2_AXI_YRGB_R_ID,
			  RK3588_VOP_CLUSTER0_AXI_YRGB_R_ID) |
	       FIELD_PREP(RK3588_VOP_WIN_CTRL2_AXI_UV_R_ID,
			  RK3588_VOP_CLUSTER0_AXI_UV_R_ID),
	       win + RK3588_VOP_WIN_CTRL2);

	/* no scaling, no up/downsampling */
	writel(0, win + RK3588_VOP_WIN_CTRL1);
	writel(0, win + RK3588_VOP_WIN_SCL_FACTOR_YRGB);

	/* no AFBC */
	writel(0, win + RK3588_VOP_WIN_TRANSFORM_OFFSET);
	writel(RK3588_VOP_WIN_AFBCD_HALF_BLOCK_EN, win + RK3588_VOP_WIN_AFBCD_CTRL);
	writel(0, win + RK3588_VOP_WIN_AFBCD_ROTATE_MODE);

	writel(FIELD_PREP(RK3588_VOP_WIN_VIR_YRGB, mode->hdisplay),
	       win + RK3588_VOP_WIN_VIR);
	writel(fb, win + RK3588_VOP_WIN_YRGB_MST);
	writel(size, win + RK3588_VOP_WIN_ACT_INFO);
	writel(size, win + RK3588_VOP_WIN_DSP_INFO);
	writel(0, win + RK3588_VOP_WIN_DSP_ST);

	writel(RK3588_VOP_WIN_CTRL0_EN |
	       FIELD_PREP(RK3588_VOP_WIN_CTRL0_FORMAT, RK3588_VOP_WIN_FORMAT_ARGB8888),
	       win + RK3588_VOP_WIN_CTRL0);
	writel(RK3588_VOP_CLUSTER_CTRL_ENABLE |
	       FIELD_PREP(RK3588_VOP_CLUSTER_CTRL_AXI_BUS_ID,
			  RK3588_VOP_CLUSTER0_AXI_BUS_ID),
	       win + RK3588_VOP_CLUSTER_CTRL);
}
#endif

/*
 * Put a video port into standby.  The ports in no use are held there, also
 * when a warm boot left them scanning out, and the port whose display did not
 * come up is switched off again.
 */
static void rk3588_vop_port_off(struct rk3588_vop_priv *vop, unsigned int vp)
{
	vop_write(vop, RK3588_VP_BASE(vp) + RK3588_VP_DSP_CTRL,
		  RK3588_VP_DSP_CTRL_STANDBY);
	vop_write(vop, RK3588_VOP_REG_CFG_DONE,
		  RK3588_VOP_CFG_DONE_EN | RK3588_VOP_CFG_DONE_VP(vp));
}

static int rk3588_vop_enable(struct rk3588_vop_priv *vop)
{
	u32 version;

	version = vop_read(vop, RK3588_VOP_VERSION_INFO);
	if ((version ^ vop->data->version) & vop->data->version_mask) {
		log_err("VOP2 version 0x%08x, expected 0x%08x\n",
			version, vop->data->version);
		return -ENXIO;
	}

	/* power up all Cluster and Esmart blocks */
	if (vop->data->has_pd_ctrl)
		clrsetbits_le32(vop->regs + RK3588_VOP_SYS_PD_CTRL,
				RK3588_VOP_PD_ALL, 0);
	vop_write(vop, RK3588_VOP_REG_CFG_DONE, RK3588_VOP_CFG_DONE_EN);
	/* without this the image shifts when a window is enabled */
	clrbits_le32(vop->regs + RK3588_VOP_SYS_AUTO_GATING_CTRL,
		     RK3588_VOP_AUTO_GATING_EN);

	return 0;
}

/**
 * rk3588_vop_find_sink() - find the bridge or display device at a node
 * @node: device tree node of the device
 * Return: the device, NULL if no driver is bound to the node
 */
static struct udevice *rk3588_vop_find_sink(ofnode node)
{
	struct udevice *sink;
	int ret;

	ret = uclass_find_device_by_ofnode(UCLASS_VIDEO_BRIDGE, node, &sink);
	if (ret)
		ret = uclass_find_device_by_ofnode(UCLASS_DISPLAY, node, &sink);

	return ret ? NULL : sink;
}

/**
 * rk3588_vop_endpoint_enabled() - tell whether a video port endpoint is in use
 * @endpoint: endpoint node of a video port
 * @remotep: returns the device node the endpoint leads to
 *
 * The device tree switches the endpoints it does not route and the devices
 * that are not populated off by their status.  A video port without an
 * enabled endpoint is left alone: nothing behind it is probed, it stays off
 * and the vop command does not list it.
 *
 * Return: true if the endpoint and the device behind it are enabled
 */
static bool rk3588_vop_endpoint_enabled(ofnode endpoint, ofnode *remotep)
{
	ofnode remote;

	if (!ofnode_is_enabled(endpoint))
		return false;

	remote = ofnode_graph_get_remote_port_parent(endpoint);
	if (!ofnode_valid(remote) || !ofnode_is_enabled(remote))
		return false;

	*remotep = remote;
	return true;
}

/**
 * rk3588_vop_has_output() - tell whether a video port leads to an enabled
 * device
 * @node: device tree node of the controller
 * Return: true if at least one endpoint is in use
 */
static bool rk3588_vop_has_output(ofnode node, const struct rockchip_vop_data *data)
{
	ofnode port, endpoint, remote;
	unsigned int vp;

	for (vp = 0; vp < data->num_vps; vp++) {
		port = ofnode_graph_get_port_by_id(node, vp);
		if (!ofnode_valid(port))
			continue;

		ofnode_for_each_subnode(endpoint, port)
			if (rk3588_vop_endpoint_enabled(endpoint, &remote))
				return true;
	}

	return false;
}

/**
 * rk3588_vop_find_port() - find the first video port with an output
 *
 * Walks the "ports" node of the VOP2 for an endpoint whose remote endpoint
 * belongs to a video bridge or display device with a bound driver.
 *
 * @dev: the VOP2
 * @sinkp: returns the bridge or display device
 * @vpp: returns the video port driving it
 * @outputp: returns the VOP2 output wired to the video port
 * Return: 0 if found, -ENODEV otherwise
 */
static int rk3588_vop_find_port(struct udevice *dev, struct udevice **sinkp,
				unsigned int *vpp,
				const struct rk3588_vop_output **outputp)
{
	ofnode node = dev_ofnode(dev);
	struct rk3588_vop_priv *priv = dev_get_priv(dev);
	struct udevice *sink;
	const struct rk3588_vop_output *output;
	ofnode port, endpoint, remote;
	unsigned int vp;
	u32 ep_id;
	int ret;

	for (vp = 0; vp < priv->data->num_vps; vp++) {
		port = ofnode_graph_get_port_by_id(node, vp);
		if (!ofnode_valid(port))
			continue;

		ofnode_for_each_subnode(endpoint, port) {
			if (!rk3588_vop_endpoint_enabled(endpoint, &remote))
				continue;

			ret = ofnode_read_u32(endpoint, "reg", &ep_id);
			if (ret)
				continue;

			output = vop_find_output(priv->data, ep_id);
			sink = rk3588_vop_find_sink(remote);
			if (output && sink) {
				log_debug("video port %u drives %s (%s)\n",
					  vp, ofnode_get_name(remote), output->name);
				*sinkp = sink;
				*vpp = vp;
				*outputp = output;
				return 0;
			}
			log_debug("video port %u endpoint %u: %s (%s)\n",
				  vp, ep_id, ofnode_get_name(remote),
				  output ? "no driver" : "unsupported output");
		}
	}

	return -ENODEV;
}

static int rk3588_vop_get_clocks(struct udevice *dev, struct rk3588_vop_priv *priv)
{
	char name[16];
	int ret;

	ret = clk_get_by_name(dev, "aclk", &priv->aclk);
	if (ret)
		return log_ret(ret);
	ret = clk_get_by_name(dev, "hclk", &priv->hclk);
	if (ret)
		return log_ret(ret);
	/* the RK3568 has no separate APB clock */
	ret = clk_get_by_name(dev, "pclk_vop", &priv->pclk);
	if (ret && ret != -ENODATA)
		return log_ret(ret);

	snprintf(name, sizeof(name), "dclk_vp%u", priv->vp);

	return log_ret(clk_get_by_name(dev, name, &priv->dclk));
}

/*
 * Open the clock gates of the VOP. The RK3588 clock driver only knows the
 * gates of some clocks; for the others they are left as they are out of
 * reset, which is open.
 */
static int rk3588_vop_enable_clocks(struct rk3588_vop_priv *priv)
{
	struct clk *clks[] = { &priv->aclk, &priv->hclk, &priv->pclk, &priv->dclk };
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(clks); i++) {
		if (!clks[i]->dev)
			continue;
		ret = clk_enable(clks[i]);
		if (ret < 0 && ret != -ENOSYS)
			return log_ret(ret);
	}

	return 0;
}

/* Read the display timing from the bridge or display device */
static int rk3588_vop_read_timing(struct udevice *sink,
				  struct display_timing *timing)
{
	if (device_get_uclass_id(sink) == UCLASS_DISPLAY)
		return display_read_timing(sink, timing);

	return video_bridge_read_timing(sink, timing);
}

/* Start the video stream into the bridge or display device */
static int rk3588_vop_enable_sink(struct udevice *sink,
				  const struct display_timing *timing)
{
	if (device_get_uclass_id(sink) == UCLASS_DISPLAY)
		return display_enable(sink, VNBITS(VIDEO_BPP32), timing);

	return video_bridge_attach(sink);
}

static int rk3588_vop_probe(struct udevice *dev)
{
	struct rk3588_vop_priv *priv = dev_get_priv(dev);
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);
	struct video_priv *uc_priv = dev_get_uclass_priv(dev);
	struct display_timing timing;
	struct rk3588_vop_mode mode;
	struct udevice *sink;
	unsigned long dclk, pixclk, diff;
	unsigned int i;
	int ret;

	/* Framebuffer memory is reserved before relocation, wait for it */
	if (!(gd->flags & GD_FLG_RELOC))
		return 0;

	/*
	 * A frame buffer in reserved memory is unknown to the memory
	 * allocator of U-Boot: keep the kernel, its device tree and the
	 * ramdisk away from the image the panel shows.
	 */
	if (IS_ENABLED(CONFIG_LMB) && plat->base) {
		phys_addr_t base = plat->base;
		int lret = lmb_alloc_mem(LMB_MEM_ALLOC_ADDR, 0, &base, plat->size,
					 LMB_NONE);

		if (lret && lret != -EEXIST)
			dev_warn(dev, "frame buffer at %pa not reserved: %d\n",
				 &base, lret);
	}

	ret = rk3588_vop_find_port(dev, &sink, &priv->vp, &priv->output);
	if (ret) {
		dev_err(dev, "no display with a driver connected\n");
		return ret;
	}

	/*
	 * The sink lives in the video output domain as well (the eDP TX
	 * controller on the RK3568): its registers are not accessible until the
	 * domain is up, so it comes up before the sink probes.
	 */
	if (priv->data->power_up)
		priv->data->power_up(priv);

	ret = device_probe(sink);
	if (ret) {
		dev_err(dev, "%s does not come up (err=%d)\n", sink->name, ret);
		return ret;
	}

	ret = rk3588_vop_read_timing(sink, &timing);
	if (ret) {
		dev_err(dev, "cannot read the display timing of %s (err=%d)\n",
			sink->name, ret);
		return ret;
	}

	ret = rk3588_vop_mode_from_timing(&timing, &mode);
	if (ret) {
		dev_err(dev, "unsupported display timing (err=%d)\n", ret);
		return ret;
	}
	if (mode.hdisplay > CONFIG_VIDEO_ROCKCHIP_MAX_XRES ||
	    mode.vdisplay > CONFIG_VIDEO_ROCKCHIP_MAX_YRES) {
		dev_err(dev, "%ux%u does not fit the framebuffer, raise VIDEO_ROCKCHIP_MAX_XRES/YRES\n",
			mode.hdisplay, mode.vdisplay);
		return -ENOSPC;
	}

	ret = rk3588_vop_get_clocks(dev, priv);
	if (ret) {
		dev_err(dev, "cannot get the clocks (err=%d)\n", ret);
		return ret;
	}

	/*
	 * The device tree may choose the parent of the pixel clock, e.g. V0PLL
	 * for an exact rate.
	 */
	clk_set_defaults(dev, CLK_DEFAULTS_POST);

	ret = rk3588_vop_enable_clocks(priv);
	if (ret)
		return log_ret(ret);

	/* the HDMI/eDP interface needs the VOP GRF for its transmitter select */
	priv->vop_grf = syscon_regmap_lookup_by_phandle(dev, "rockchip,vop-grf");
	if (IS_ERR(priv->vop_grf))
		priv->vop_grf = NULL;

	ret = rk3588_vop_enable(priv);
	if (ret)
		return ret;

	/* only the video port in use runs */
	for (i = 0; i < priv->data->num_vps; i++)
		if (i != priv->vp)
			rk3588_vop_port_off(priv, i);

	dclk = priv->output->setup(priv, priv->vp, &timing);
	if (!dclk) {
		dev_err(dev, "video port %u cannot drive %s\n",
			priv->vp, priv->output->name);
		return -EINVAL;
	}

	ret = clk_set_rate(&priv->dclk, dclk);
	if (ret < 0)
		return log_ret(ret);

	/* clk_set_rate() returns the rate that was set */
	pixclk = (ulong)ret / priv->dclk_div * 4;
	diff = pixclk > timing.pixelclock.typ ? pixclk - timing.pixelclock.typ :
		timing.pixelclock.typ - pixclk;
	if (diff > timing.pixelclock.typ / 100)
		dev_warn(dev, "pixel clock %u Hz requested, %lu Hz achieved\n",
			 timing.pixelclock.typ, pixclk);

	rk3588_vop_mode_set(priv, &mode);

	rk3588_vop_setup_overlay(priv);
	priv->data->setup_window(priv, plat->base, &mode);
	/* make the window configuration take effect */
	rk3588_vop_post_config(priv, &mode);
	vop_cfg_done(priv);

	ret = rk3588_vop_enable_sink(sink, &timing);
	if (ret) {
		dev_err(dev, "cannot start %s (err=%d)\n", sink->name, ret);
		rk3588_vop_port_off(priv, priv->vp);
		return ret;
	}

	/*
	 * A bridge turns on the panel behind it, at the brightness of the
	 * device tree.
	 */
	if (device_get_uclass_id(sink) == UCLASS_VIDEO_BRIDGE) {
		ret = video_bridge_set_backlight(sink, BACKLIGHT_DEFAULT);
		if (ret && ret != -ENOSYS)
			dev_err(dev, "the backlight of %s stays off (err=%d)\n",
				sink->name, ret);
	}

	uc_priv->xsize = mode.hdisplay;
	uc_priv->ysize = mode.vdisplay;
	uc_priv->bpix = VIDEO_BPP32;
	video_set_flush_dcache(dev, 1);

	printf("Display: video port %u drives %s, %ux%u, framebuffer at %lx\n",
	       priv->vp, priv->output->name, mode.hdisplay, mode.vdisplay,
	       plat->base);

	return 0;
}

static int rk3588_vop_of_to_plat(struct udevice *dev)
{
	struct rk3588_vop_priv *priv = dev_get_priv(dev);

	priv->data = (const struct rockchip_vop_data *)dev_get_driver_data(dev);
	priv->regs = dev_read_addr_ptr(dev);
	if (!priv->regs)
		return -EINVAL;

	return 0;
}

/*
 * Place the frame buffer where the device tree wants it.  With
 * "rockchip,boot-framebuffer" (a reserved memory region, reserved in the
 * device tree of the kernel as well) the frame buffer goes there: the image
 * U-Boot leaves on the panel is then scanned out of that region by the
 * kernel, which keeps it on screen until its first modeset, instead of the
 * kernel allocating over the frame buffer as soon as it has its own memory
 * manager.  Without the property the video uclass reserves the frame buffer
 * from the memory of U-Boot.
 */
static int rk3588_vop_bind(struct udevice *dev)
{
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);
	ofnode fb;
	fdt_size_t size;
	fdt_addr_t addr;

	plat->size = VNBYTES(VIDEO_BPP32) * CONFIG_VIDEO_ROCKCHIP_MAX_XRES *
		     CONFIG_VIDEO_ROCKCHIP_MAX_YRES;

	fb = ofnode_parse_phandle(dev_ofnode(dev), "rockchip,boot-framebuffer", 0);
	if (!ofnode_valid(fb))
		return 0;

	addr = ofnode_get_addr_size_index_notrans(fb, 0, &size);
	if (addr == FDT_ADDR_T_NONE) {
		dev_err(dev, "rockchip,boot-framebuffer has no address\n");
		return -EINVAL;
	}
	if (size < plat->size) {
		dev_err(dev, "rockchip,boot-framebuffer is too small (%llx < %x)\n",
			(unsigned long long)size, plat->size);
		return -EINVAL;
	}

	plat->base = addr;
	plat->size = size;
	return 0;
}

static const struct udevice_id rk3588_vop_ids[] = {
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
	{ .compatible = "rockchip,rk3588-vop", .data = (ulong)&rk3588_vop_data },
#endif
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3568)
	{ .compatible = "rockchip,rk3568-vop", .data = (ulong)&rk3568_vop_data },
	{ .compatible = "rockchip,rk3566-vop", .data = (ulong)&rk3568_vop_data },
#endif
	{ }
};

static const struct video_ops rk3588_vop_ops = {
};

U_BOOT_DRIVER(rk3588_vop) = {
	.name		= "rk3588_vop",
	.id		= UCLASS_VIDEO,
	.of_match	= rk3588_vop_ids,
	.bind		= rk3588_vop_bind,
	.of_to_plat	= rk3588_vop_of_to_plat,
	.probe		= rk3588_vop_probe,
	.ops		= &rk3588_vop_ops,
	.priv_auto	= sizeof(struct rk3588_vop_priv),
};

/*
 * U-Boot probes a video device only when its console is asked for, i.e. when
 * "vidconsole" is in stdout.  The panel behind the VOP2 has to be powered
 * and driven at boot whatever the console is, so the VOP2 is probed once
 * U-Boot itself is up.  The errors of the probe are printed by the probe.
 */
static int rk3588_vop_probe_at_boot(void)
{
	struct udevice *dev;

	for (uclass_find_first_device(UCLASS_VIDEO, &dev);
	     dev;
	     uclass_find_next_device(&dev)) {
		if (dev->driver != DM_DRIVER_GET(rk3588_vop))
			continue;

		/* a controller without a video port in use stays off */
		if (rk3588_vop_has_output(dev_ofnode(dev),
					  (const struct rockchip_vop_data *)dev_get_driver_data(dev)))
			device_probe(dev);
	}

	return 0;
}

EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, rk3588_vop_probe_at_boot);

#if IS_ENABLED(CONFIG_CMD_VOP)
#include <command.h>
#include <display_options.h>
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
#include <asm/arch-rockchip/cru_rk3588.h>

/*
 * PMU repair status register: a set bit means the domain is powered, as the
 * Linux power domain driver reads it
 */
#define RK3588_PMU_PD_REPAIR_STATUS	0x290
#define RK3588_PMU_PD_VOP_ON		BIT(16)
#define RK3588_PMU_PD_VO0_ON		BIT(17)
#define RK3588_PMU_PD_VO1_ON		BIT(18)
#endif

static const char *const rk3588_vop_ep_names[] = {
	[ROCKCHIP_VOP2_EP_RGB0] = "RGB",
	[ROCKCHIP_VOP2_EP_HDMI0] = "HDMI0",
	[ROCKCHIP_VOP2_EP_EDP0] = "eDP0",
	[ROCKCHIP_VOP2_EP_MIPI0] = "MIPI DSI0",
	[ROCKCHIP_VOP2_EP_LVDS0] = "LVDS0",
	[ROCKCHIP_VOP2_EP_MIPI1] = "MIPI DSI1",
	[ROCKCHIP_VOP2_EP_LVDS1] = "LVDS1",
	[ROCKCHIP_VOP2_EP_HDMI1] = "HDMI1",
	[ROCKCHIP_VOP2_EP_EDP1] = "eDP1",
	[ROCKCHIP_VOP2_EP_DP0] = "DP0",
	[ROCKCHIP_VOP2_EP_DP1] = "DP1",
};

static const char *rk3588_vop_ep_name(u32 ep_id)
{
	if (!ep_id || ep_id > ROCKCHIP_VOP2_EP_DP1 ||
	    !rk3588_vop_ep_names[ep_id])
		return "?";

	return rk3588_vop_ep_names[ep_id];
}

static struct udevice *rk3588_vop_get_device(void)
{
	struct udevice *dev;

	for (uclass_find_first_device(UCLASS_VIDEO, &dev);
	     dev;
	     uclass_find_next_device(&dev))
		if (dev->driver == DM_DRIVER_GET(rk3588_vop))
			break;

	return dev;
}

static void rk3588_vop_print_clock(struct udevice *dev, const char *name)
{
	struct clk clk;
	long rate;

	if (clk_get_by_name(dev, name, &clk)) {
		printf("%s: none\n", name);
		return;
	}

	rate = clk_get_rate(&clk);
	if (rate < 0)
		printf("%s: error %ld\n", name, rate);
	else
		printf("%s: %ld Hz\n", name, rate);
}

#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
static void rk3588_vop_print_power_domain(struct udevice *dev)
{
	struct regmap *map;
	uint val;
	int ret;

	map = syscon_regmap_lookup_by_phandle(dev, "rockchip,pmu");
	if (IS_ERR(map)) {
		printf("power domains: unknown\n");
		return;
	}

	/* VOP holds the video ports and the DSI hosts, VO1 the eDP and HDMI ones */
	ret = regmap_read(map, RK3588_PMU_PD_REPAIR_STATUS, &val);
	if (ret) {
		printf("power domains: error %d\n", ret);
		return;
	}

	printf("power domains: VOP %s, VO0 %s, VO1 %s\n",
	       val & RK3588_PMU_PD_VOP_ON ? "on" : "off",
	       val & RK3588_PMU_PD_VO0_ON ? "on" : "off",
	       val & RK3588_PMU_PD_VO1_ON ? "on" : "off");
}
#else
static void rk3588_vop_print_power_domain(struct udevice *dev)
{
}
#endif

static void rk3588_vop_dump_regs(void __iomem *base, u32 offset, u32 size)
{
	for (; size; size -= 16, offset += 16)
		print_buffer(offset, base + offset, sizeof(u32),
			     size < 16 ? size / sizeof(u32) : 4, 4);
}

static int do_vop(struct cmd_tbl *cmdtp, int flag, int argc,
		  char *const argv[])
{
	const struct rk3588_vop_output *output;
	const struct rockchip_vop_data *data;
	struct rk3588_vop_priv *priv;
	struct udevice *dev, *sink;
	void __iomem *regs;
	ofnode port, endpoint, remote;
	const char *group;
	bool listed;
	unsigned int vp, i;
	u32 ep_id, val;

	dev = rk3588_vop_get_device();
	if (!dev) {
		printf("no Rockchip VOP2 device\n");
		return CMD_RET_FAILURE;
	}

	/*
	 * The registers come from the device tree, so they are at hand even
	 * when the VOP2 is not probed.
	 */
	regs = dev_read_addr_ptr(dev);
	priv = device_active(dev) ? dev_get_priv(dev) : NULL;
	data = (const struct rockchip_vop_data *)dev_get_driver_data(dev);

	if (!regs) {
		printf("%s: no registers\n", dev->name);
		return CMD_RET_FAILURE;
	}

	if (argc >= 2 && !strcmp(argv[1], "regs")) {
		group = argc >= 3 ? argv[2] : NULL;
		if (!group || !strcmp(group, "sys")) {
			printf("System registers:\n");
			rk3588_vop_dump_regs(regs, 0x000, 0x100);
		}
		if (!group || !strcmp(group, "ovl")) {
			printf("Overlay registers:\n");
			rk3588_vop_dump_regs(regs, 0x600, 0x100);
		}
		if (!group || !strcmp(group, "vp")) {
			for (i = 0; i < data->num_vps; i++) {
				printf("Video port %u registers:\n", i);
				rk3588_vop_dump_regs(regs, RK3588_VP_BASE(i),
						     RK3588_VP_SIZE);
			}
		}
		if (!group || !strcmp(group, "win")) {
			printf("Primary window registers:\n");
			rk3588_vop_dump_regs(regs, data->win_base, 0x110);
		}
		return CMD_RET_SUCCESS;
	}

	printf("%s: %s\n", dev->name, priv ? "active" : "not probed");

	val = readl(regs + RK3588_VOP_VERSION_INFO);
	printf("version: 0x%08x (%s)\n", val,
	       !((val ^ data->version) & data->version_mask) ? "expected" :
	       "unexpected");

	rk3588_vop_print_clock(dev, "aclk");
	rk3588_vop_print_clock(dev, "hclk");
	rk3588_vop_print_clock(dev, "pclk_vop");
	for (i = 0; i < data->num_vps; i++) {
		char name[16];

		snprintf(name, sizeof(name), "dclk_vp%u", i);
		rk3588_vop_print_clock(dev, name);
	}

#if IS_ENABLED(CONFIG_ROCKCHIP_RK3588)
	/* clock gates are active high, a set bit means the clock is off */
	val = readl((void __iomem *)(CRU_BASE + RK3588_CLKGATE_CON(52)));
		printf("gates: hclk_vop %s, aclk_vop %s, dclk_vop0_src %s, dclk_vop1_src %s, dclk_vop2_src %s, dclk_vop0 %s\n",
		       val & BIT(8) ? "off" : "on", val & BIT(9) ? "off" : "on",
		       val & BIT(10) ? "off" : "on", val & BIT(11) ? "off" : "on",
		       val & BIT(12) ? "off" : "on", val & BIT(13) ? "off" : "on");
		val = readl((void __iomem *)(CRU_BASE + RK3588_CLKGATE_CON(53)));
		printf("       dclk_vop1 %s, dclk_vop2 %s, dclk_vop3 %s\n",
		       val & BIT(0) ? "off" : "on", val & BIT(1) ? "off" : "on",
		       val & BIT(2) ? "off" : "on");
		val = readl((void __iomem *)(CRU_BASE + RK3588_CLKGATE_CON(62)));
		printf("       pclk_edp0 %s, clk_edp0_24m %s",
		       val & BIT(0) ? "off" : "on", val & BIT(1) ? "off" : "on");
	val = readl((void __iomem *)(CRU_BASE + RK3588_CLKGATE_CON(72)));
	printf(", pclk_hdptx0 %s\n", val & BIT(5) ? "off" : "on");
#endif
	rk3588_vop_print_power_domain(dev);

	for (vp = 0; vp < data->num_vps; vp++) {
		port = ofnode_graph_get_port_by_id(dev_ofnode(dev), vp);
		if (!ofnode_valid(port))
			continue;

		listed = false;
		ofnode_for_each_subnode(endpoint, port) {
			if (!rk3588_vop_endpoint_enabled(endpoint, &remote))
				continue;

			if (!listed) {
				printf("video port %u:\n", vp);
				listed = true;
			}

			if (ofnode_read_u32(endpoint, "reg", &ep_id))
				ep_id = 0;

			output = vop_find_output(data, ep_id);
			sink = rk3588_vop_find_sink(remote);
			printf("  endpoint %u (%s) -> %s: %s\n", ep_id,
			       rk3588_vop_ep_name(ep_id),
			       ofnode_get_name(remote),
			       output ? output->name : "unsupported output");
			if (sink)
				printf("    device: %s (%s)\n", sink->name,
				       device_active(sink) ? "probed" : "bound, not probed");
			else
				printf("    device: none, no driver bound\n");

			/* a video port in use stays listed, also when it failed */
			printf("    state: %s\n",
			       !priv ? "the display did not come up, see the errors above" :
			       priv->vp == vp ? "driven by the video port" : "left off");
			if (priv && priv->vp == vp) {
				val = readl(regs + RK3588_VP_BASE(vp) +
					    RK3588_VP_DSP_CTRL);
					printf("    dsp ctrl: 0x%08x (%s)\n", val,
					       (val & RK3588_VP_DSP_CTRL_OUT_MODE) ==
					       RK3588_VP_OUT_MODE_AAAA ?
					       "10 bit components" : "8 bit components");
					printf("    dsp if: en 0x%08x, pol 0x%08x\n",
					       readl(regs + RK3588_VOP_DSP_IF_EN),
					       readl(regs + RK3588_VOP_DSP_IF_POL));
			}

#if IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_RK3588_EDP) || \
	IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_RK3568_EDP)
			if (sink && sink->driver == DM_DRIVER_GET(rk3588_edp))
				rk3588_edp_dump(sink);
#endif
#if IS_ENABLED(CONFIG_ROCKCHIP_RK3568) && IS_ENABLED(CONFIG_DISPLAY_ROCKCHIP_HDMI)
			if (sink && device_active(sink) &&
			    sink->driver == DM_DRIVER_GET(rk3568_hdmi_rockchip))
				rk3568_hdmi_dump(sink);
#endif
		}
	}

	if (priv)
		printf("active: video port %u drives %s\n", priv->vp,
		       priv->output->name);
	else
		printf("not probed: the display was not brought up, see the errors above\n");

	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(vop, 3, 1, do_vop,
	   "Rockchip RK3588/RK3568 VOP2 information",
	   "info\n"
	   "vop regs [sys|ovl|vp|win]\n"
	   "	   show the outputs wired in the device tree, with the registers of\n"
	   "	   the eDP controller behind them, or dump VOP2 registers");
#endif /* CONFIG_CMD_VOP */
