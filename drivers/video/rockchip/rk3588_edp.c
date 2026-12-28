// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip eDP TX controller of the RK3588 and the RK3568
 *
 * The controller is the Analogix eDP core; the PHY behind it carries the
 * main link lanes and the AUX channel: the Samsung HDMI TX/eDP combo PHY on
 * the RK3588, the NanoEng eDP TX PHY on the RK3568. As a video bridge it
 * reads the EDID of the panel over the AUX channel and hands the timing of
 * the panel to the video controller, then trains the link and sends the
 * video stream of the video port out. What differs between the SoCs is in
 * the device data of each compatible.
 *
 * Register sequences follow chapter 23 "EDP TX Controller" of the RK3588 TRM,
 * chapter 31 of the RK3568 TRM, and the Linux driver in
 * drivers/gpu/drm/bridge/analogix/.
 */

#define LOG_CATEGORY UCLASS_VIDEO_BRIDGE

#include <clk.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/device-internal.h>
#include <dm/lists.h>
#include <dm/ofnode_graph.h>
#include <dm/uclass-internal.h>
#include <display.h>
#include <display_options.h>
#include <edid.h>
#include <generic-phy.h>
#include <log.h>
#include <panel.h>
#include <phy-dp.h>
#include <power/regulator.h>
#include <regmap.h>
#include <reset.h>
#include <syscon.h>
#include <video_bridge.h>
#include <asm/io.h>
#include <backlight.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/drm_dp_helper.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>

#include "rk3588_edp.h"

/* I2C device address of the EDID */
#define EDID_I2C_ADDR			0x50

/* Longest wait for the sink to answer one AUX transaction */
#define AUX_TIMEOUT_US			20000
/*
 * Attempts to read the receiver capabilities of the panel, and the time
 * between them.
 */
#define DPCD_READ_TRIES			10
#define DPCD_READ_DELAY_MS		50
/*
 * Attempts to read the EDID of the panel, and the time between them: the
 * panel does not have it ready right after its power up.
 */
#define EDID_READ_TRIES			5
#define EDID_READ_DELAY_MS		50
/* Attempts of an AUX transaction while the sink defers */
#define AUX_DEFER_TRIES			5

/* Receiver capability block of the sink and its link status, in bytes */
#define DPCD_CAP_SIZE			16
#define LINK_STATUS_SIZE		6

/* DPCD 0x003: the sink tolerates a 0.5 % down-spread link clock */
#define DP_MAX_DOWNSPREAD_0_5		BIT(0)

/* Passes of the clock recovery and of the channel equalisation */
#define MAX_CR_LOOP			5
#define MAX_EQ_LOOP			5
/* Attempts of the link training, the later ones at a lower link rate */
#define MAX_TRAINING_TRIES		5

/*
 * Longest wait for the video stream of the video port, and the number of
 * consecutive checks it has to be valid for.
 */
#define VIDEO_TIMEOUT_MS		100
#define VIDEO_STABLE_CHECKS		10

/* Longest wait for the HPD status of the controller */
#define HPD_TIMEOUT_US			100000
/* Longest time from the panel power up until it answers on the AUX channel */
#define PANEL_POWER_DELAY_MS		200

/**
 * struct rk3588_edp_link_rate - a link rate of the main link
 * @code: value written to DPCD_LINK_BW_SET and to EDPTX_LINK_BW_SET
 * @rate: link rate in units of 100 kHz
 */
struct rk3588_edp_link_rate {
	u8 code;
	u32 rate;
};

/* The link rates of the controllers; the PHY decides how far they go, see max_link_rate */
static const struct rk3588_edp_link_rate edp_link_rates[] = {
	{ DP_LINK_BW_1_62, 1620 },
	{ DP_LINK_BW_2_7, 2700 },
	{ DP_LINK_BW_5_4, 5400 },
};

/**
 * struct rk3588_edp_data - what differs between the SoCs around the core
 * @max_link_rate: highest link rate code the PHY behind the core carries
 * @force_low_active_syncs: the video port has no polarity control for its
 *	eDP pins, so both syncs are taken as low active whatever the timing
 *	says (RK3588); otherwise they follow the timing (RK3568)
 * @vo1_grf: the eDP interface is enabled through a VO1 GRF register, named
 * by a "rockchip,grf" phandle (RK3588)
 * @phy_status: offset of the status register of the PHY in its GRF
 * @dump_phy: show the registers of the PHY, for the vop command
 */
struct rk3588_edp_data {
	u8 max_link_rate;
	bool force_low_active_syncs;
	bool vo1_grf;
	u32 phy_status;
#if IS_ENABLED(CONFIG_CMD_VOP)
	void (*dump_phy)(struct udevice *phy);
#endif
};

/**
 * struct rk3588_edp_priv - private data of the eDP controller
 * @dev: the eDP controller
 * @data: the SoC the controller is part of
 * @regs: controller registers
 * @grf: VO1 GRF with the eDP interface enable, NULL where there is none
 * @grf_offset: GRF register holding the eDP interface enable
 * @phy: PHY with the main link lanes and the AUX channel
 * @panel: panel behind the controller, NULL if there is none
 * @enable_delay_ms: time the panel needs between the video and its backlight
 * @force_hpd: the HPD line of the panel is not wired to the SoC, take it as plugged
 * @timing: display timing of the panel, sent in the main stream attributes
 * @dpcd: receiver capabilities of the sink
 * @lane_count: number of lanes of the main link
 * @link_rate: link rate of the main link, an index into edp_link_rates
 * @enhanced: enhanced framing is used on the link
 * @ssc: the link clock is spread
 * @train_set: voltage swing and pre-emphasis of each lane
 * @edid: EDID of the sink, read over the AUX channel
 */
struct rk3588_edp_priv {
	struct udevice *dev;
	const struct rk3588_edp_data *data;
	void __iomem *regs;
	struct regmap *grf;
	u32 grf_offset;
	struct phy phy;
	struct udevice *panel;
	struct udevice *panel_power;
	uint prepare_delay_ms;
	uint enable_delay_ms;
	ulong powered_on;
	bool force_hpd;
	bool aux_error;
	u8 aux_status;
	u8 aux_reply;
	struct display_timing timing;
	u8 dpcd[DPCD_CAP_SIZE];
	u8 lane_count;
	unsigned int link_rate;
	bool enhanced;
	bool ssc;
	u8 train_set[4];
	u8 edid[EDID_EXT_SIZE];
};

static u32 edp_read(struct rk3588_edp_priv *edp, u32 offset)
{
	return readl(edp->regs + offset);
}

static void edp_write(struct rk3588_edp_priv *edp, u32 offset, u32 value)
{
	writel(value, edp->regs + offset);
}

static void edp_update(struct rk3588_edp_priv *edp, u32 offset, u32 mask, u32 value)
{
	clrsetbits_le32(edp->regs + offset, mask, value);
}

static void edp_aux_init(struct rk3588_edp_priv *edp);

/**
 * edp_aux_transaction() - run one AUX transaction with the sink
 * @edp: the eDP controller
 * @request: DP_AUX_NATIVE_* or DP_AUX_I2C_*, with DP_AUX_I2C_MOT for an I2C
 *	transfer that is continued by the next one
 * @address: DPCD address for native transactions, I2C address for I2C ones
 * @buf: data written to or read from the sink, at most 16 bytes
 * @size: number of bytes in @buf
 *
 * The outcome of the transaction is kept in edp->aux_error (the AUX_ERR
 * interrupt flag), edp->aux_status (AUX_STATUS of the channel) and
 * edp->aux_reply (the reply code of the sink) for the caller to report.
 *
 * Return: 0 if the sink acknowledged, -EAGAIN if it deferred, -ETIMEDOUT if
 * it does not answer, -EIO on any other error
 */
static int edp_aux_transaction(struct rk3588_edp_priv *edp, u8 request,
			       u32 address, u8 *buf, unsigned int size)
{
	unsigned int i;
	u32 value;
	u8 status;
	int ret;

	edp->aux_error = false;
	edp->aux_status = 0;
	edp->aux_reply = 0;

	edp_write(edp, RK3588_EDP_BUFFER_DATA_CTL, RK3588_EDP_BUF_CLR);

	/* the request code has the layout of the command field: native, MOT, read */
	value = FIELD_PREP(RK3588_EDP_AUX_TX_COMM, request & 0xf) |
		RK3588_EDP_AUX_LENGTH(size);
	edp_write(edp, RK3588_EDP_AUX_CH_CTL_1, value);

	edp_write(edp, RK3588_EDP_AUX_ADDR_7_0, address);
	edp_write(edp, RK3588_EDP_AUX_ADDR_15_8, address >> 8);
	edp_write(edp, RK3588_EDP_AUX_ADDR_19_16, address >> 16);

	if (!(request & DP_AUX_I2C_READ)) {
		/* native and I2C reads share the read bit */
		for (i = 0; i < size; i++)
			edp_write(edp, RK3588_EDP_BUF_DATA(i), buf[i]);
	}

	edp_write(edp, RK3588_EDP_AUX_CH_CTL_2, RK3588_EDP_AUX_EN);

	ret = readl_poll_timeout(edp->regs + RK3588_EDP_AUX_CH_CTL_2, value,
				 !(value & RK3588_EDP_AUX_EN), AUX_TIMEOUT_US);
	if (ret)
		goto error;

	ret = readl_poll_timeout(edp->regs + RK3588_EDP_DP_INT_STA, value,
				 value & RK3588_EDP_RPLY_RECEIV, AUX_TIMEOUT_US);
	if (ret)
		goto error;

	edp_write(edp, RK3588_EDP_DP_INT_STA,
		  RK3588_EDP_RPLY_RECEIV | RK3588_EDP_AUX_ERR);

	status = edp_read(edp, RK3588_EDP_AUX_CH_STA) & RK3588_EDP_AUX_STATUS;
	edp->aux_error = !!(value & RK3588_EDP_AUX_ERR);
	edp->aux_status = status;

	/*
	 * The status of the channel is the verdict: a timeout means nobody
	 * is listening, every other code but OK is a failed transaction.
	 */
	ret = -EIO;
	if (status == RK3588_EDP_AUX_STATUS_TIMEOUT) {
		ret = -ETIMEDOUT;
		goto error;
	}
	if (status != RK3588_EDP_AUX_STATUS_OK)
		goto error;

	/* the status says the whole request arrived */
	if (request & DP_AUX_I2C_READ)
		for (i = 0; i < size; i++)
			buf[i] = edp_read(edp, RK3588_EDP_BUF_DATA(i));

	/* the reply code of the sink: 0 ACK, 1 NACK, 2 DEFER, 3 unknown */
	value = edp_read(edp, RK3588_EDP_AUX_RX_COMM);
	edp->aux_reply = value & 0xf;
	if (request & RK3588_EDP_AUX_TX_COMM_DP_TRANSACTION)
		status = FIELD_GET(GENMASK(1, 0), value);
	else
		status = FIELD_GET(GENMASK(3, 2), value);
	if (status == RK3588_EDP_AUX_REPLY_DEFER)
		return -EAGAIN;
	if (status) {
		/* NACK and unknown replies arrive with a status of OK */
		edp->aux_status = RK3588_EDP_AUX_STATUS_NACK;
		goto error;
	}

	return 0;

error:
	/* the AUX channel is brought up again, it does not recover by itself */
	edp_aux_init(edp);

	return ret;
}

/* Names of the AUX_STATUS codes of the channel */
static const char *const edp_aux_status_names[] = {
	[RK3588_EDP_AUX_STATUS_OK] = "OK",
	[RK3588_EDP_AUX_STATUS_NACK] = "NACK",
	[RK3588_EDP_AUX_STATUS_TIMEOUT] = "no reply",
	[3] = "unknown error",
	[4] = "too many defers",
	[5] = "TX short",
	[6] = "RX short",
	[7] = "NACK without M",
	[8] = "I2C NACK",
};

/**
 * edp_aux_report() - report the outcome of the last AUX transaction
 * @edp: the eDP controller
 * @request: request code of the transaction
 * @address: address of the transaction
 */
static void edp_aux_report(const struct rk3588_edp_priv *edp, u8 request, u32 address)
{
	const char *status = "code ";

	if (edp->aux_status >= ARRAY_SIZE(edp_aux_status_names) ||
	    !edp_aux_status_names[edp->aux_status])
		status = "reserved code ";
	else
		status = edp_aux_status_names[edp->aux_status];

	dev_err(edp->dev,
		"AUX %#x request at %#06x failed: %s (status %u, reply %u, error flag %u)\n",
		request, address, status, edp->aux_status, edp->aux_reply,
		edp->aux_error);
}

/**
 * edp_aux_transfer() - transfer data to or from the sink in chunks of 16 bytes
 * @edp: the eDP controller
 * @request: request code, see edp_aux_transaction()
 * @address: address of the transfer
 * @buf: data written to or read from the sink
 * @size: number of bytes to transfer
 * Return: 0 if OK, -ve on error
 */
static int edp_aux_transfer(struct rk3588_edp_priv *edp, u8 request, u32 address,
			    u8 *buf, unsigned int size)
{
	unsigned int len, tries;
	int ret;

	for (; size; size -= len) {
		len = min_t(unsigned int, size, 16);

		for (tries = 0; tries < AUX_DEFER_TRIES; tries++) {
			ret = edp_aux_transaction(edp, request, address, buf, len);
			if (ret != -EAGAIN)
				break;

			/* a busy sink asks to come back later */
			udelay(400);
		}
		if (ret) {
			edp_aux_report(edp, request, address);
			return ret;
		}

		address += len;
		buf += len;
	}

	return 0;
}

static int edp_dpcd_read(struct rk3588_edp_priv *edp, u32 address, u8 *values,
			 unsigned int size)
{
	return edp_aux_transfer(edp, DP_AUX_NATIVE_READ, address, values, size);
}

static int edp_dpcd_write(struct rk3588_edp_priv *edp, u32 address,
			  const u8 *values, unsigned int size)
{
	return edp_aux_transfer(edp, DP_AUX_NATIVE_WRITE, address, (u8 *)values, size);
}

static int edp_dpcd_writeb(struct rk3588_edp_priv *edp, u32 address, u8 value)
{
	return edp_dpcd_write(edp, address, &value, 1);
}

/**
 * edp_read_edid() - read the EDID of the sink from its I2C device 0x50
 * @edp: the eDP controller
 * @buf: buffer for the EDID, at least EDID_SIZE bytes
 * @buf_size: size of the buffer; an EDID_EXT_SIZE byte buffer also receives
 *	the first extension block
 *
 * Every block of 16 bytes is its own I2C transaction: the write of the word
 * offset opens it with MOT, the read closes it, as the vendor drivers do.
 * A sink that keeps no I2C transaction open reads right that way too.
 *
 * The base block carries the preferred timing. The first extension block only
 * counts when its checksum is good, the base block alone is enough then.
 *
 * Return: number of bytes read, -EBADMSG if the checksum of the base block is
 * wrong (its bytes are printed then), -ve on any other error
 */
static int edp_read_edid(struct rk3588_edp_priv *edp, u8 *buf, int buf_size)
{
	unsigned int offset, size;
	u8 reg;
	int ret;

	size = EDID_SIZE;
	for (offset = 0; offset < size; offset += 16) {
		/* set the word offset, the read continues the transaction */
		reg = offset;
		ret = edp_aux_transfer(edp, DP_AUX_I2C_WRITE | DP_AUX_I2C_MOT,
				       EDID_I2C_ADDR, &reg, 1);
		if (ret)
			return log_ret(ret);

		/* the read ends the transaction */
		ret = edp_aux_transfer(edp, DP_AUX_I2C_READ, EDID_I2C_ADDR,
				       buf + offset, 16);
		if (ret)
			return log_ret(ret);

		/* byte 0x7e of the base block counts the extension blocks */
		if (!offset && buf_size >= EDID_EXT_SIZE)
			size = EDID_SIZE * (1 + min_t(u8, buf[0x7e], 1));
	}

	ret = size;
	if (edid_check_checksum(buf)) {
		dev_err(edp->dev,
			"the EDID of the panel has a wrong checksum, its base block:\n");
		print_buffer(0, buf, 1, EDID_SIZE, 16);
		ret = -EBADMSG;
	} else if (size > EDID_SIZE && edid_check_checksum(buf + EDID_SIZE)) {
		/* the base block alone is enough */
		ret = EDID_SIZE;
	}

	return ret;
}

static void edp_aux_init(struct rk3588_edp_priv *edp)
{
	/* clear the interrupts of the AUX channel and power cycle its block */
	edp_write(edp, RK3588_EDP_DP_INT_STA,
		  RK3588_EDP_RPLY_RECEIV | RK3588_EDP_AUX_ERR);
	edp_update(edp, RK3588_EDP_PD,
		   RK3588_EDP_AUX_PD | RK3588_EDP_PD_BANDGAP | RK3588_EDP_PD_BANDGAP_EXT,
		   RK3588_EDP_AUX_PD);
	udelay(10);
	edp_update(edp, RK3588_EDP_PD, RK3588_EDP_AUX_PD, 0);

	/* the AUX module is configured while it is disabled */
	edp_update(edp, RK3588_EDP_FUNC_EN_2, RK3588_EDP_AUX_FUNC_EN_N,
		   RK3588_EDP_AUX_FUNC_EN_N);

	/*
	 * No hardware retry and no bit period delay: the software retries
	 * when the sink defers, and the AUX_ERR flag is taken as it is.
	 */
	edp_write(edp, RK3588_EDP_AUX_HW_RETRY_CTL, 0);
	/* receive DEFER replies of the sink up to 64 times in hardware */
	edp_write(edp, RK3588_EDP_AUX_CH_DEFER_CTL,
		  RK3588_EDP_DEFER_CTRL_EN | RK3588_EDP_DEFER_COUNT(1));

	edp_update(edp, RK3588_EDP_FUNC_EN_2, RK3588_EDP_AUX_FUNC_EN_N, 0);
}

/* Bring the controller into its reset state: video stopped, blocks disabled */
static void edp_core_reset(struct rk3588_edp_priv *edp)
{
	edp_update(edp, RK3588_EDP_VIDEO_CTL_1, RK3588_EDP_VIDEO_EN |
		   RK3588_EDP_VIDEO_MUTE, 0);
	/*
	 * Only the video blocks and the software functions are ever enabled
	 * again: the audio and the HDCP blocks stay off, as under the stock
	 * kernel.
	 */
	edp_write(edp, RK3588_EDP_FUNC_EN_1,
		  RK3588_EDP_VID_CAP_FUNC_EN_N | RK3588_EDP_VID_FIFO_FUNC_EN_N |
		  RK3588_EDP_AUD_FIFO_FUNC_EN_N | RK3588_EDP_AUD_FUNC_EN_N |
		  RK3588_EDP_HDCP_FUNC_EN_N | RK3588_EDP_SW_FUNC_EN_N);
	edp_write(edp, RK3588_EDP_FUNC_EN_2,
		  RK3588_EDP_SSC_FUNC_EN_N | RK3588_EDP_AUX_FUNC_EN_N |
		  RK3588_EDP_SERDES_FIFO_FUNC_EN_N |
		  RK3588_EDP_LS_CLK_DOMAIN_FUNC_EN_N);
	udelay(30);

	/* logical lane n is sent on physical lane n */
	edp_write(edp, RK3588_EDP_LANE_MAP, RK3588_EDP_LANE_MAP_IDENTITY);

	edp_write(edp, RK3588_EDP_SYS_CTL_1, 0);
	edp_write(edp, RK3588_EDP_SYS_CTL_2, RK3588_EDP_CHA_CRI(4) | RK3588_EDP_CHA_CTRL);
	edp_write(edp, RK3588_EDP_SYS_CTL_3, 0);
	edp_write(edp, RK3588_EDP_SYS_CTL_4, 0);
	edp_write(edp, RK3588_EDP_PKT_SEND_CTL, 0);
	edp_write(edp, RK3588_EDP_DP_HDCP_CTL, 0);

	edp_write(edp, RK3588_EDP_HPD_DEGLITCH_L, 0x80);
	edp_write(edp, RK3588_EDP_HPD_DEGLITCH_H, 0xbb);
	edp_write(edp, RK3588_EDP_DP_LINK_DEBUG_CTL, 0x10);
	edp_write(edp, RK3588_EDP_PHY_TEST, 0);
	edp_write(edp, RK3588_EDP_DP_VIDEO_FIFO_THRD, 0);
	edp_write(edp, RK3588_EDP_DP_AUDIO_MARGIN, 0x20);
	edp_write(edp, RK3588_EDP_M_VID_GEN_FILTER_TH, 4);
	edp_write(edp, RK3588_EDP_M_AUD_GEN_FILTER_TH, 2);
	edp_write(edp, RK3588_EDP_SOC_GENERAL_CTL,
		  RK3588_EDP_AUDIO_MODE_SPDIF_MODE | RK3588_EDP_VIDEO_MODE_SLAVE_MODE);
}

static void edp_init_analog_param(struct rk3588_edp_priv *edp)
{
	edp_write(edp, RK3588_EDP_ANALOG_CTL_1, RK3588_EDP_TX_TERMINAL_CTRL_50_OHM);
	edp_write(edp, RK3588_EDP_ANALOG_CTL_2, RK3588_EDP_SEL_24M |
		  RK3588_EDP_TX_DVDD_BIT_1_0625V);
	edp_write(edp, RK3588_EDP_PLL_REG_1, RK3588_EDP_REF_CLK_24M);
	edp_write(edp, RK3588_EDP_PLL_REG_2, 0x99);
	edp_write(edp, RK3588_EDP_PLL_REG_3, 0x40);
	edp_write(edp, RK3588_EDP_PLL_REG_4, 0x58);
	edp_write(edp, RK3588_EDP_PLL_REG_5, 0x22);
	edp_write(edp, RK3588_EDP_BIAS, 0x44);
	edp_write(edp, RK3588_EDP_ANALOG_CTL_3, RK3588_EDP_DRIVE_DVDD_BIT_1_0625V |
		  RK3588_EDP_VCO_BIT_600_MICRO);
	edp_write(edp, RK3588_EDP_PLL_FILTER_CTL_1, RK3588_EDP_PD_RING_OSC |
		  RK3588_EDP_AUX_TERMINAL_CTRL_50_OHM | RK3588_EDP_TX_CUR1_2X |
		  RK3588_EDP_TX_CUR_16_MA);
	edp_write(edp, RK3588_EDP_TX_AMP_TUNING_CTL, 0);
}

static void edp_init_interrupt(struct rk3588_edp_priv *edp)
{
	/* the interrupt pin is active high */
	edp_write(edp, RK3588_EDP_INT_CTL, RK3588_EDP_INT_POL1 | RK3588_EDP_INT_POL0);

	/* clear the pending interrupts */
	edp_write(edp, RK3588_EDP_COMMON_INT_STA_1, 0xff);
	edp_write(edp, RK3588_EDP_COMMON_INT_STA_2, 0x4f);
	edp_write(edp, RK3588_EDP_COMMON_INT_STA_3, 0xe0);
	edp_write(edp, RK3588_EDP_COMMON_INT_STA_4, 0xe7);
	edp_write(edp, RK3588_EDP_DP_INT_STA, 0x63);

	/* U-Boot polls, only the hot plug interrupts stay enabled */
	edp_write(edp, RK3588_EDP_COMMON_INT_MASK_1, 0);
	edp_write(edp, RK3588_EDP_COMMON_INT_MASK_2, 0);
	edp_write(edp, RK3588_EDP_COMMON_INT_MASK_3, 0);
	edp_write(edp, RK3588_EDP_COMMON_INT_MASK_4,
		  RK3588_EDP_HOTPLUG_CHG | RK3588_EDP_HPD_LOST | RK3588_EDP_PLUG);
	edp_write(edp, RK3588_EDP_DP_INT_STA_MASK, RK3588_EDP_INT_HPD);
}

/*
 * Power up the analog blocks of the core and enable the link clock domain.
 * The blocks come up in the order of the vendor Linux driver: everything
 * off, the bandgap on, then the rest.
 */
static void edp_init_analog_func(struct rk3588_edp_priv *edp)
{
	edp_write(edp, RK3588_EDP_PD, RK3588_EDP_PD_ALL);
	udelay(10);
	edp_update(edp, RK3588_EDP_PD, RK3588_EDP_PD_BANDGAP, 0);
	udelay(10);
	edp_write(edp, RK3588_EDP_PD, 0);

	edp_write(edp, RK3588_EDP_COMMON_INT_STA_1, RK3588_EDP_PLL_LOCK_CHG);
	edp_update(edp, RK3588_EDP_DP_DEBUG_CTL,
		   RK3588_EDP_F_PLL_LOCK | RK3588_EDP_PLL_LOCK_CTRL, 0);
	edp_update(edp, RK3588_EDP_FUNC_EN_2,
		   RK3588_EDP_SERDES_FIFO_FUNC_EN_N |
		   RK3588_EDP_LS_CLK_DOMAIN_FUNC_EN_N | RK3588_EDP_AUX_FUNC_EN_N,
		   0);
}

static void edp_core_init(struct rk3588_edp_priv *edp)
{
	edp_core_reset(edp);

	/* soft reset of the transmitter */
	edp_write(edp, RK3588_EDP_TX_SW_RESET, RK3588_EDP_RESET_DP_TX);
	udelay(10);
	edp_write(edp, RK3588_EDP_TX_SW_RESET, 0);

	edp_init_analog_param(edp);
	edp_init_interrupt(edp);

	/* normal operation of the software defined functions */
	edp_update(edp, RK3588_EDP_FUNC_EN_1, RK3588_EDP_SW_FUNC_EN_N, 0);

	edp_init_analog_func(edp);
	edp_aux_init(edp);
}

/**
 * edp_detect_hpd() - check whether the panel is connected
 * @edp: the eDP controller
 *
 * The AUX channel does not work while HPD is low. A panel without HPD line is
 * taken as connected: HPD is forced high, as the vendor "force-hpd" property
 * asks for.
 *
 * Return: 0 if the panel is connected, -ENOTCONN otherwise
 */
static int edp_detect_hpd(struct rk3588_edp_priv *edp)
{
	u32 value;

	if (edp->force_hpd) {
		edp_write(edp, RK3588_EDP_COMMON_INT_STA_4,
			  RK3588_EDP_HOTPLUG_CHG | RK3588_EDP_HPD_LOST | RK3588_EDP_PLUG);
		edp_write(edp, RK3588_EDP_DP_INT_STA, RK3588_EDP_INT_HPD);
		edp_update(edp, RK3588_EDP_SYS_CTL_3, RK3588_EDP_F_HPD | RK3588_EDP_HPD_CTRL,
			   RK3588_EDP_F_HPD | RK3588_EDP_HPD_CTRL);
	}

	/* the HPD status is deglitched, it follows the input with a delay */
	return readl_poll_timeout(edp->regs + RK3588_EDP_SYS_CTL_3, value,
				  value & RK3588_EDP_HPD_STATUS,
				  HPD_TIMEOUT_US);
}

/**
 * edp_read_link_caps() - read what the panel supports on its link
 * @edp: the eDP controller
 *
 * As many lanes as the panel provides and the highest link rate the panel
 * and the controller share are taken; the link training falls back to lower
 * rates if the link does not come up.
 *
 * Return: 0 if OK, -ve on error
 */
/*
 * Show what the AUX channel sees after it failed: the panel power, how
 * long ago it was turned on, and the registers of the controller that take
 * part in an AUX transaction.
 */
static void edp_dump_aux(struct rk3588_edp_priv *edp)
{
	struct regmap *grf;
	uint vo1 = 0, con0 = 0, status = 0;
	int on;

	on = edp->panel_power ? regulator_get_enable(edp->panel_power) : -1;
	dev_err(edp->dev, "panel power %s, %lu ms after power on, HPD status %u\n",
		on < 0 ? "unknown" : on ? "on" : "OFF", get_timer(edp->powered_on),
		!!(edp_read(edp, RK3588_EDP_SYS_CTL_3) & RK3588_EDP_HPD_STATUS));

	if (edp->grf)
		regmap_read(edp->grf, edp->grf_offset, &vo1);
	/* the GRF of the PHY: the one its node names, or the syscon it sits in */
	grf = syscon_regmap_lookup_by_phandle(edp->phy.dev, "rockchip,grf");
	if (IS_ERR(grf))
		grf = syscon_get_regmap(dev_get_parent(edp->phy.dev));
	if (!IS_ERR_OR_NULL(grf)) {
		regmap_read(grf, 0x00, &con0);
		regmap_read(grf, edp->data->phy_status, &status);
	}
	if (edp->grf)
		dev_err(edp->dev, "VO1 GRF %#x = %#x, PHY GRF CON0 = %#x, STATUS0 = %#x\n",
			edp->grf_offset, vo1, con0, status);
	else
		dev_err(edp->dev, "PHY GRF CON0 = %#x, STATUS0 = %#x\n", con0, status);

	dev_err(edp->dev, "FUNC_EN_2 %#x SYS_CTL_3 %#x PD %#x BIAS %#x DEBUG_CTL %#x\n",
		edp_read(edp, RK3588_EDP_FUNC_EN_2), edp_read(edp, RK3588_EDP_SYS_CTL_3),
		edp_read(edp, RK3588_EDP_PD), edp_read(edp, RK3588_EDP_BIAS),
		edp_read(edp, RK3588_EDP_DP_DEBUG_CTL));
	dev_err(edp->dev, "INT_STA %#x AUX_CH_STA %#x AUX_RX_COMM %#x BUFFER_DATA_CTL %#x\n",
		edp_read(edp, RK3588_EDP_DP_INT_STA), edp_read(edp, RK3588_EDP_AUX_CH_STA),
		edp_read(edp, RK3588_EDP_AUX_RX_COMM), edp_read(edp, RK3588_EDP_BUFFER_DATA_CTL));
	dev_err(edp->dev, "AUX_CH_CTL_1 %#x AUX_CH_CTL_2 %#x AUX_HW_RETRY_CTL %#x AUX_CH_DEFER_CTL %#x\n",
		edp_read(edp, RK3588_EDP_AUX_CH_CTL_1),
		edp_read(edp, RK3588_EDP_AUX_CH_CTL_2),
		edp_read(edp, RK3588_EDP_AUX_HW_RETRY_CTL),
		edp_read(edp, RK3588_EDP_AUX_CH_DEFER_CTL));
}

/**
 * edp_read_link_caps() - read what the panel supports on its link
 * @edp: the eDP controller
 *
 * As many lanes as the panel provides and the highest link rate the panel
 * and the controller share are taken; the link training falls back to lower
 * rates if the link does not come up.
 *
 * Return: 0 if OK, -ve on error
 */
static int edp_read_link_caps(struct rk3588_edp_priv *edp)
{
	unsigned int rate, tries;
	u8 lanes;
	int ret;

	/* the panel may still be waking up, so it gets a while to answer */
	for (tries = 0; tries < DPCD_READ_TRIES; tries++) {
		ret = edp_dpcd_read(edp, DP_DPCD_REV, edp->dpcd, sizeof(edp->dpcd));
		if (!ret)
			break;

		mdelay(DPCD_READ_DELAY_MS);
	}
	if (ret) {
		dev_err(edp->dev, "the panel does not answer on the AUX channel\n");
		edp_dump_aux(edp);
		return ret;
	}

	if (!edp->dpcd[DP_DPCD_REV]) {
		dev_err(edp->dev, "the panel reports all zero link capabilities\n");
		edp_dump_aux(edp);
		return -ENODEV;
	}

	lanes = edp->dpcd[DP_MAX_LANE_COUNT] & DP_MAX_LANE_COUNT_MASK;
	if (lanes != 1 && lanes != 2 && lanes != 4) {
		dev_err(edp->dev, "the panel reports %u lanes\n", lanes);
		return -EINVAL;
	}
	edp->lane_count = lanes;
	edp->enhanced = edp->dpcd[DP_MAX_LANE_COUNT] & DP_ENHANCED_FRAME_CAP;
	/*
	 * Spread the link clock by 0.5 % when the panel takes it, as the stock
	 * firmware does: its driver runs the eDP link of the RK3588 with the
	 * spread spectrum on.
	 */
	edp->ssc = edp->dpcd[DP_MAX_DOWNSPREAD] & DP_MAX_DOWNSPREAD_0_5;

	if (edp->dpcd[DP_MAX_LINK_RATE] < DP_LINK_BW_1_62) {
		dev_err(edp->dev, "the panel reports link rate code %#x\n",
			edp->dpcd[DP_MAX_LINK_RATE]);
		return -EINVAL;
	}

	for (rate = 0; rate < ARRAY_SIZE(edp_link_rates); rate++) {
		if (edp_link_rates[rate].code > edp->dpcd[DP_MAX_LINK_RATE] ||
		    edp_link_rates[rate].code > edp->data->max_link_rate)
			break;
		edp->link_rate = rate;
	}

	printf("Display: eDP panel: DPCD %x.%x, %u lanes, link rate code %#x, %senhanced framing, %sTPS3, AUX read interval %#x\n",
	       edp->dpcd[DP_DPCD_REV] >> 4, edp->dpcd[DP_DPCD_REV] & 0xf,
	       edp->lane_count, edp->dpcd[DP_MAX_LINK_RATE],
	       edp->enhanced ? "" : "no ",
	       edp->dpcd[DP_MAX_LANE_COUNT] & DP_TPS3_SUPPORTED ? "" : "no ",
	       edp->dpcd[DP_TRAINING_AUX_RD_INTERVAL]);

	return 0;
}

static int edp_link_power_up(struct rk3588_edp_priv *edp)
{
	u8 value;
	int ret;

	/* DP_SET_POWER is only there from DPCD 1.1 on */
	if (edp->dpcd[DP_DPCD_REV] < 0x11)
		return 0;

	ret = edp_dpcd_read(edp, DP_SET_POWER, &value, 1);
	if (ret)
		return ret;

	value &= ~DP_SET_POWER_MASK;
	value |= DP_SET_POWER_D0;

	ret = edp_dpcd_writeb(edp, DP_SET_POWER, value);
	if (ret)
		return ret;

	/* the sink has 1 ms to leave the power saving state */
	mdelay(1);

	return 0;
}

static int edp_phy_configure(struct rk3588_edp_priv *edp, bool set_rate,
			     bool set_lanes, bool set_voltages)
{
	struct phy_configure_opts_dp opts = { 0 };
	unsigned int lane;

	opts.lanes = edp->lane_count;
	opts.link_rate = edp_link_rates[edp->link_rate].rate;
	opts.ssc = edp->ssc;
	opts.set_rate = set_rate;
	opts.set_lanes = set_lanes;
	opts.set_voltages = set_voltages;

	for (lane = 0; lane < edp->lane_count; lane++) {
		opts.voltage[lane] = edp->train_set[lane] & DP_TRAIN_VOLTAGE_SWING_MASK;
		opts.pre[lane] = (edp->train_set[lane] & DP_TRAIN_PRE_EMPHASIS_MASK) >>
				 DP_TRAIN_PRE_EMPHASIS_SHIFT;
	}

	return generic_phy_configure(&edp->phy, &opts);
}

/**
 * edp_link_configure() - set lanes, link rate and framing at both ends
 * @edp: the eDP controller
 * Return: 0 if OK, -ve on error
 */
static int edp_link_configure(struct rk3588_edp_priv *edp)
{
	u8 values[2];
	u32 value;
	int ret;

	/*
	 * A macro reset aligns the lanes; it lasts at least 10 us.  It comes
	 * before the link rate is set, as in the vendor driver.  The link clock
	 * of the core is the PLL of the PHY, which is still off at this point:
	 * the lock status below only tells something once the rate is set.
	 */
	edp_update(edp, RK3588_EDP_PHY_TEST, RK3588_EDP_MACRO_RST,
		   RK3588_EDP_MACRO_RST);
	udelay(20);
	edp_update(edp, RK3588_EDP_PHY_TEST, RK3588_EDP_MACRO_RST, 0);

	/* the link rate goes to the core and to the PLL of the PHY */
	edp_write(edp, RK3588_EDP_LINK_BW_SET, edp_link_rates[edp->link_rate].code);
	ret = edp_phy_configure(edp, true, false, false);
	if (ret)
		return ret;

	ret = readl_poll_timeout(edp->regs + RK3588_EDP_DP_DEBUG_CTL, value,
				 value & RK3588_EDP_PLL_LOCK, 20000);
	if (ret) {
		dev_err(edp->dev, "the link clock does not lock\n");
		return ret;
	}

	edp_write(edp, RK3588_EDP_LANE_COUNT_SET, edp->lane_count);
	ret = edp_phy_configure(edp, false, true, false);
	if (ret)
		return ret;

	values[0] = edp_link_rates[edp->link_rate].code;
	values[1] = edp->lane_count;
	if (edp->enhanced)
		values[1] |= DP_LANE_COUNT_ENHANCED_FRAME_EN;
	ret = edp_dpcd_write(edp, DP_LINK_BW_SET, values, sizeof(values));
	if (ret)
		return ret;

	/* spread the link clock if both sides can, 8b/10b coding */
	values[0] = edp->ssc ? DP_SPREAD_AMP_0_5 : 0;
	values[1] = DP_SET_ANSI_8B10B;
	ret = edp_dpcd_write(edp, DP_DOWNSPREAD_CTRL, values, sizeof(values));
	if (ret)
		return ret;

	edp_update(edp, RK3588_EDP_SYS_CTL_4, RK3588_EDP_ENHANCED,
		   edp->enhanced ? RK3588_EDP_ENHANCED : 0);

	return 0;
}

static u8 edp_get_lane_status(const u8 *link_status, unsigned int lane)
{
	return (link_status[lane >> 1] >> ((lane & 1) * 4)) & 0xf;
}

static bool edp_clock_recovery_ok(const u8 *link_status, unsigned int lanes)
{
	unsigned int lane;

	for (lane = 0; lane < lanes; lane++)
		if (!(edp_get_lane_status(link_status, lane) & DP_LANE_CR_DONE))
			return false;

	return true;
}

static bool edp_channel_eq_ok(const u8 *link_status, unsigned int lanes)
{
	unsigned int lane;

	if (!(link_status[DP_LANE_ALIGN_STATUS_UPDATED - DP_LANE0_1_STATUS] &
	      DP_INTERLANE_ALIGN_DONE))
		return false;

	for (lane = 0; lane < lanes; lane++)
		if ((edp_get_lane_status(link_status, lane) & DP_CHANNEL_EQ_BITS) !=
		    DP_CHANNEL_EQ_BITS)
			return false;

	return true;
}

/* Take the drive settings the sink asks for in its link status */
static void edp_get_adjust_train(const u8 *link_status, u8 *train_set,
				 unsigned int lanes)
{
	unsigned int lane, index, shift;
	u8 voltage, pre;

	for (lane = 0; lane < lanes; lane++) {
		index = DP_ADJUST_REQUEST_LANE0_1 - DP_LANE0_1_STATUS + (lane >> 1);
		shift = (lane & 1) * 4;
		voltage = (link_status[index] >> shift) & 0x3;
		pre = (link_status[index] >> (shift + DP_TRAIN_PRE_EMPHASIS_SHIFT)) & 0x3;

		train_set[lane] = voltage | (pre << DP_TRAIN_PRE_EMPHASIS_SHIFT);
		if (voltage == DP_TRAIN_VOLTAGE_SWING_LEVEL_3)
			train_set[lane] |= DP_TRAIN_MAX_SWING_REACHED;
		if (pre == DP_TRAIN_PRE_EMPH_LEVEL_3 >> DP_TRAIN_PRE_EMPHASIS_SHIFT)
			train_set[lane] |= DP_TRAIN_MAX_PRE_EMPHASIS_REACHED;
	}
}

/*
 * Wait until the sink has applied the last training write and reports a
 * valid link status.  TRAINING_AUX_RD_INTERVAL gives the time it needs in
 * units of 4 ms on an 8b/10b link (400 us before revision 1.2); a sink
 * without an interval takes 100 us after the clock recovery step and 400 us
 * after an equalisation step.
 */
static void edp_lt_wait(const struct rk3588_edp_priv *edp, bool equalisation)
{
	unsigned int delay_us;
	u8 interval = min_t(u8, edp->dpcd[DP_TRAINING_AUX_RD_INTERVAL], 4);
	u8 rev = edp->dpcd[DP_DPCD_REV];

	if (equalisation)
		delay_us = interval ? interval * 4000 : 400;
	else if (rev >= 0x14 || !interval)
		delay_us = 100;
	else
		delay_us = interval * (rev >= 0x12 ? 4000 : 400);

	if (delay_us >= 1000)
		mdelay(DIV_ROUND_UP(delay_us, 1000));
	else
		udelay(delay_us);
}

/*
 * Take the drive settings the sink asks for, and refuse a combination no
 * transmitter drives: a panel that sees no signal at all asks for the
 * highest voltage swing together with pre-emphasis. The PHY would reject it
 * without a word about the lanes.
 */
static int edp_get_adjust_train_checked(struct rk3588_edp_priv *edp,
					const u8 *link_status)
{
	unsigned int lane;

	edp_get_adjust_train(link_status, edp->train_set, edp->lane_count);

	for (lane = 0; lane < edp->lane_count; lane++) {
		u8 voltage = edp->train_set[lane] & DP_TRAIN_VOLTAGE_SWING_MASK;
		u8 pre = (edp->train_set[lane] & DP_TRAIN_PRE_EMPHASIS_MASK) >>
			 DP_TRAIN_PRE_EMPHASIS_SHIFT;

		if (voltage + pre > 3) {
			dev_err(edp->dev,
				"the panel asks for voltage swing %u with pre-emphasis %u on lane %u, which no transmitter drives; link status %02x %02x %02x %02x %02x %02x\n",
				voltage, pre, lane, link_status[0], link_status[1],
				link_status[2], link_status[3], link_status[4],
				link_status[5]);
			return -EIO;
		}
	}

	return 0;
}

static int edp_set_lane_link_training(struct rk3588_edp_priv *edp)
{
	unsigned int lane;
	int ret;

	for (lane = 0; lane < edp->lane_count; lane++)
		edp_write(edp, RK3588_EDP_DP_LN_LINK_TRAINING_CTL(lane),
			  edp->train_set[lane]);

	ret = edp_phy_configure(edp, false, false, true);
	if (ret)
		return ret;

	return edp_dpcd_write(edp, DP_TRAINING_LANE0_SET, edp->train_set,
			     edp->lane_count);
}

/**
 * edp_link_train() - train the link once
 * @edp: the eDP controller
 *
 * Clock recovery runs with training pattern 1, the channel equalisation
 * with pattern 2, or 3 for HBR2. Each pass takes the drive settings the
 * sink asks for.
 *
 * Return: 0 if the link is up, -EIO if the training failed, -ETIMEDOUT if
 * the sink stopped answering
 */
/* Show the link configuration the sink holds, for a failed link training */
static void edp_report_link_config(struct rk3588_edp_priv *edp)
{
	u8 cfg[DP_MAIN_LINK_CHANNEL_CODING_SET - DP_LINK_BW_SET + 1];

	if (edp_dpcd_read(edp, DP_LINK_BW_SET, cfg, sizeof(cfg)))
		return;

	dev_err(edp->dev,
		"the sink holds: rate %#x lanes %#x pattern %#x, drive %#x %#x %#x %#x, down-spread %#x coding %#x\n",
		cfg[0], cfg[1], cfg[DP_TRAINING_PATTERN_SET - DP_LINK_BW_SET],
		cfg[DP_TRAINING_LANE0_SET - DP_LINK_BW_SET],
		cfg[DP_TRAINING_LANE1_SET - DP_LINK_BW_SET],
		cfg[DP_TRAINING_LANE2_SET - DP_LINK_BW_SET],
		cfg[DP_TRAINING_LANE3_SET - DP_LINK_BW_SET],
		cfg[DP_DOWNSPREAD_CTRL - DP_LINK_BW_SET],
		cfg[DP_MAIN_LINK_CHANNEL_CODING_SET - DP_LINK_BW_SET]);
}

static int edp_link_train(struct rk3588_edp_priv *edp)
{
	u8 link_status[LINK_STATUS_SIZE];
	unsigned int tries;
	bool equalized = false;
	u32 pattern;
	u8 request;
	int ret;

	ret = edp_link_configure(edp);
	if (ret)
		return ret;

	/* clock recovery with training pattern 1, from the lowest drive settings */
	memset(edp->train_set, 0, sizeof(edp->train_set));
	edp_write(edp, RK3588_EDP_DP_TRAINING_PTN_SET,
		  RK3588_EDP_SCRAMBLING_DISABLE |
		  RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN1);
	ret = edp_dpcd_writeb(edp, DP_TRAINING_PATTERN_SET,
			      DP_LINK_SCRAMBLING_DISABLE | DP_TRAINING_PATTERN_1);
	if (ret)
		return ret;

	for (tries = 0; tries < MAX_CR_LOOP; tries++) {
		ret = edp_set_lane_link_training(edp);
		if (ret)
			return ret;

		edp_lt_wait(edp, false);

		ret = edp_dpcd_read(edp, DP_LANE0_1_STATUS, link_status,
				    LINK_STATUS_SIZE);
		if (ret)
			return ret;

		if (edp_clock_recovery_ok(link_status, edp->lane_count))
			break;

		ret = edp_get_adjust_train_checked(edp, link_status);
		if (ret)
			return ret;
	}
	if (tries == MAX_CR_LOOP) {
		dev_err(edp->dev, "clock recovery failed, link status %02x %02x\n",
			link_status[0], link_status[1]);
		return -EIO;
	}

	/*
	 * Channel equalisation with training pattern 3 whenever the sink knows
	 * it, whatever the link rate: the vendor driver, the one the stock
	 * firmware of the Fily 12 Pro runs, trains the panel that way.  The
	 * controller supports HBR2 and with it the pattern.
	 */
	pattern = RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN2;
	request = DP_TRAINING_PATTERN_2;
	if (edp->dpcd[DP_MAX_LANE_COUNT] & DP_TPS3_SUPPORTED) {
		pattern = RK3588_EDP_SW_TRAINING_PATTERN_SET_PTN3;
		request = DP_TRAINING_PATTERN_3;
	}
	edp_write(edp, RK3588_EDP_DP_TRAINING_PTN_SET,
		  RK3588_EDP_SCRAMBLING_DISABLE | pattern);
	ret = edp_dpcd_writeb(edp, DP_TRAINING_PATTERN_SET,
			      DP_LINK_SCRAMBLING_DISABLE | request);
	if (ret)
		return ret;

	for (tries = 0; tries < MAX_EQ_LOOP; tries++) {
		ret = edp_set_lane_link_training(edp);
		if (ret)
			return ret;

		edp_lt_wait(edp, true);

		ret = edp_dpcd_read(edp, DP_LANE0_1_STATUS, link_status,
				    LINK_STATUS_SIZE);
		if (ret)
			return ret;

		if (!edp_clock_recovery_ok(link_status, edp->lane_count)) {
			dev_err(edp->dev, "clock recovery lost in the equalisation\n");
			return -EIO;
		}

		if (edp_channel_eq_ok(link_status, edp->lane_count)) {
			equalized = true;
			break;
		}

		ret = edp_get_adjust_train_checked(edp, link_status);
		if (ret)
			return ret;
	}
	if (!equalized) {
		dev_err(edp->dev,
			"channel equalisation failed with pattern %u: lanes %02x %02x, align %02x, sink %02x, drive request %02x %02x\n",
			request, link_status[0], link_status[1], link_status[2],
			link_status[3], link_status[4], link_status[5]);
		edp_report_link_config(edp);
		return -EIO;
	}

	/* back to normal operation with scrambling */
	edp_write(edp, RK3588_EDP_DP_TRAINING_PTN_SET,
		  RK3588_EDP_SW_TRAINING_PATTERN_SET_NORMAL);
	ret = edp_dpcd_writeb(edp, DP_TRAINING_PATTERN_SET,
			      DP_TRAINING_PATTERN_DISABLE);
	if (ret)
		return ret;

	dev_info(edp->dev,
		 "link trained: %u lanes at %u.%02u Gbps%s, drive %02x %02x %02x %02x\n",
		 edp->lane_count, edp_link_rates[edp->link_rate].rate / 1000,
		 edp_link_rates[edp->link_rate].rate / 10 % 100,
		 edp->ssc ? " with SSC" : "",
		 edp->train_set[0], edp->train_set[1],
		 edp->train_set[2], edp->train_set[3]);

	printf("Display: eDP link up, %u lanes at %u.%02u Gbps%s\n",
	       edp->lane_count, edp_link_rates[edp->link_rate].rate / 1000,
		       edp_link_rates[edp->link_rate].rate / 10 % 100,
	       edp->ssc ? " with spread spectrum" : "");

	return 0;
}

/**
 * edp_train_link() - bring the link up, at a lower rate if it does not come up
 * @edp: the eDP controller
 *
 * Return: 0 if the link is up, -ve on error
 */
static int edp_train_link(struct rk3588_edp_priv *edp)
{
	unsigned int tries;
	int ret;

	ret = edp_link_power_up(edp);
	if (ret)
		return ret;

	for (tries = 0; tries < MAX_TRAINING_TRIES; tries++) {
		ret = edp_link_train(edp);
		if (ret != -EIO)
			return ret;

		/* once half of the attempts are spent, give the link more margin */
		if (tries + 1 == MAX_TRAINING_TRIES / 2 && edp->link_rate) {
			edp->link_rate--;
			printf("Display: the eDP link does not train, retrying at %u.%02u Gbps\n",
			       edp_link_rates[edp->link_rate].rate / 1000,
			       edp_link_rates[edp->link_rate].rate / 10 % 100);
		}
	}

	return ret;
}

/**
 * edp_is_video_stream_clock_on() - check that the video port delivers a
 * steady stream clock
 * @edp: the eDP controller
 *
 * The status bits are updated by writing their register back to it.
 *
 * Return: 0 if the stream clock is there and steady, -EIO otherwise
 */
static int edp_is_video_stream_clock_on(struct rk3588_edp_priv *edp)
{
	u32 value;

	value = edp_read(edp, RK3588_EDP_SYS_CTL_1);
	edp_write(edp, RK3588_EDP_SYS_CTL_1, value);
	if (!(edp_read(edp, RK3588_EDP_SYS_CTL_1) & RK3588_EDP_DET_STA))
		return -EIO;

	value = edp_read(edp, RK3588_EDP_SYS_CTL_2);
	edp_write(edp, RK3588_EDP_SYS_CTL_2, value);
	if (edp_read(edp, RK3588_EDP_SYS_CTL_2) & RK3588_EDP_CHA_STA)
		return -EIO;

	return 0;
}

/**
 * edp_is_video_stream_on() - check that the stream of the video port is valid
 * @edp: the eDP controller
 *
 * Return: 0 if the stream is valid, -EIO otherwise
 */
static int edp_is_video_stream_on(struct rk3588_edp_priv *edp)
{
	u32 value;

	value = edp_read(edp, RK3588_EDP_SYS_CTL_3);
	edp_write(edp, RK3588_EDP_SYS_CTL_3, value);
	if (!(edp_read(edp, RK3588_EDP_SYS_CTL_3) & RK3588_EDP_STRM_VALID))
		return -EIO;

	return 0;
}

/**
 * edp_init_video() - prepare the video path of the core for the stream
 * @edp: the eDP controller
 *
 * The timing of the main stream attributes comes from registers, filled from
 * the display timing as the vendor Linux driver of the RK3588 does it. The
 * status of the stream is detected with the thresholds of that driver.
 */
static void edp_init_video(struct rk3588_edp_priv *edp)
{
	const struct display_timing *timing = &edp->timing;
	u16 hsync = timing->hsync_len.typ;
	u16 vsync = timing->vsync_len.typ;
	u16 htotal = timing->hactive.typ + hsync +
		     timing->hfront_porch.typ + timing->hback_porch.typ;
	u16 vtotal = timing->vactive.typ + vsync +
		     timing->vfront_porch.typ + timing->vback_porch.typ;

	edp_write(edp, RK3588_EDP_COMMON_INT_STA_1,
		  RK3588_EDP_VSYNC_DET | RK3588_EDP_VID_FORMAT_CHG |
		  RK3588_EDP_VID_CLK_CHG);
	edp_write(edp, RK3588_EDP_SYS_CTL_1, 0);
	edp_write(edp, RK3588_EDP_SYS_CTL_2,
		  RK3588_EDP_CHA_CRI(4) | RK3588_EDP_CHA_CTRL);
	edp_write(edp, RK3588_EDP_VIDEO_CTL_8,
		  RK3588_EDP_VID_HRES_TH(2) | RK3588_EDP_VID_VRES_TH(0));

	edp_write(edp, RK3588_EDP_TOTAL_LINE_CFG_L, vtotal & 0xff);
	edp_write(edp, RK3588_EDP_TOTAL_LINE_CFG_H, vtotal >> 8);
	edp_write(edp, RK3588_EDP_ACTIVE_LINE_CFG_L, timing->vactive.typ & 0xff);
	edp_write(edp, RK3588_EDP_ACTIVE_LINE_CFG_H, timing->vactive.typ >> 8);
	edp_write(edp, RK3588_EDP_V_F_PORCH_CFG, timing->vfront_porch.typ);
	edp_write(edp, RK3588_EDP_V_SYNC_WIDTH_CFG, vsync);
	edp_write(edp, RK3588_EDP_V_B_PORCH_CFG, timing->vback_porch.typ);
	edp_write(edp, RK3588_EDP_TOTAL_PIXEL_CFG_L, htotal & 0xff);
	edp_write(edp, RK3588_EDP_TOTAL_PIXEL_CFG_H, htotal >> 8);
	edp_write(edp, RK3588_EDP_ACTIVE_PIXEL_CFG_L, timing->hactive.typ & 0xff);
	edp_write(edp, RK3588_EDP_ACTIVE_PIXEL_CFG_H, timing->hactive.typ >> 8);
	edp_write(edp, RK3588_EDP_H_F_PORCH_CFG_L, timing->hfront_porch.typ & 0xff);
	edp_write(edp, RK3588_EDP_H_F_PORCH_CFG_H, timing->hfront_porch.typ >> 8);
	edp_write(edp, RK3588_EDP_H_SYNC_CFG_L, hsync & 0xff);
	edp_write(edp, RK3588_EDP_H_SYNC_CFG_H, hsync >> 8);
	edp_write(edp, RK3588_EDP_H_B_PORCH_CFG_L, timing->hback_porch.typ & 0xff);
	edp_write(edp, RK3588_EDP_H_B_PORCH_CFG_H, timing->hback_porch.typ >> 8);
}

/**
 * edp_video_enable() - send the video of the video port over the link
 * @edp: the eDP controller
 *
 * Return: 0 if the stream is on, -ve on error
 */
static int edp_video_enable(struct rk3588_edp_priv *edp)
{
	unsigned int stable = 0;
	ulong start;
	u32 pol;
	int ret;

	/* the video comes in through the slave (video capture) block */
	edp_update(edp, RK3588_EDP_FUNC_EN_1,
		   RK3588_EDP_VID_CAP_FUNC_EN_N | RK3588_EDP_VID_FIFO_FUNC_EN_N, 0);

	edp_init_video(edp);

	/*
	 * The video port of the RK3588 has no polarity control for its eDP
	 * pins, so both syncs are taken as low active, as the vendor Linux
	 * driver does there. The video port of the RK3568 drives the syncs
	 * with the polarity of the timing, and the stream attributes say the
	 * same: a set bit means a low active sync.
	 */
	pol = 0;
	if (edp->data->force_low_active_syncs) {
		pol |= RK3588_EDP_VSYNC_POLARITY_CFG | RK3588_EDP_HSYNC_POLARITY_CFG;
	} else {
		if (edp->timing.flags & DISPLAY_FLAGS_VSYNC_LOW)
			pol |= RK3588_EDP_VSYNC_POLARITY_CFG;
		if (edp->timing.flags & DISPLAY_FLAGS_HSYNC_LOW)
			pol |= RK3588_EDP_HSYNC_POLARITY_CFG;
	}
	edp_update(edp, RK3588_EDP_VIDEO_CTL_10,
		   RK3588_EDP_INTERACE_SCAN_CFG | RK3588_EDP_VSYNC_POLARITY_CFG |
		   RK3588_EDP_HSYNC_POLARITY_CFG, pol);

	/* RGB with 8 bits per component, full range */
	edp_write(edp, RK3588_EDP_VIDEO_CTL_2,
		  RK3588_EDP_IN_BPC_8 | RK3588_EDP_IN_COLOR_F_RGB);

	edp_write(edp, RK3588_EDP_SOC_GENERAL_CTL,
		  RK3588_EDP_AUDIO_MODE_SPDIF_MODE | RK3588_EDP_VIDEO_MODE_SLAVE_MODE);

	if (!(edp_read(edp, RK3588_EDP_DP_DEBUG_CTL) & RK3588_EDP_PLL_LOCK)) {
		dev_err(edp->dev, "the link clock is not locked\n");
		return -EIO;
	}

	/* the video port has to deliver its stream clock by now */
	start = get_timer(0);
	while ((ret = edp_is_video_stream_clock_on(edp))) {
		if (get_timer(start) >= VIDEO_TIMEOUT_MS) {
			dev_err(edp->dev, "no stable video stream clock from the video port\n");
			return ret;
		}
	}

	/* M_VID is calculated from the stream clock, N_VID is 32768 */
	edp_update(edp, RK3588_EDP_SYS_CTL_4, RK3588_EDP_FIX_M_VID, 0);
	edp_write(edp, RK3588_EDP_N_VID_0, 0);
	edp_write(edp, RK3588_EDP_N_VID_1, 0x80);
	edp_write(edp, RK3588_EDP_N_VID_2, 0);

	/* the main stream attributes carry the timing of the registers */
	edp_update(edp, RK3588_EDP_VIDEO_CTL_10, RK3588_EDP_F_SEL, RK3588_EDP_F_SEL);

	edp_update(edp, RK3588_EDP_VIDEO_CTL_1, RK3588_EDP_VIDEO_MUTE, 0);
	edp_update(edp, RK3588_EDP_VIDEO_CTL_1, RK3588_EDP_VIDEO_EN,
		   RK3588_EDP_VIDEO_EN);

	/* the stream is on when it stays valid for several checks */
	start = get_timer(0);
	while (get_timer(start) < VIDEO_TIMEOUT_MS) {
		if (edp_is_video_stream_on(edp))
			stable = 0;
		else if (++stable >= VIDEO_STABLE_CHECKS)
			return 0;

		mdelay(1);
	}

	dev_err(edp->dev,
		"the video stream does not become valid: SYS_CTL_3 %#x, VIDEO_CTL_10 %#x; the sync polarity of the video port has to be the one the controller is told\n",
		edp_read(edp, RK3588_EDP_SYS_CTL_3), edp_read(edp, RK3588_EDP_VIDEO_CTL_10));

	return -ETIMEDOUT;
}

/*
 * Take the first detailed timing of the base block, the preferred timing of
 * the panel.  The EDID library only accepts it when the flag that marks it
 * as such in EDID 1.4 is set, which not every panel does.
 */
static int edp_edid_preferred_timing(const struct rk3588_edp_priv *edp,
				     struct display_timing *timing)
{
	const struct edid_detailed_timing *t =
		(const struct edid_detailed_timing *)edp->edid + 3;
	unsigned int hblank, vblank, hso, hspw, vso, vspw;

	hblank = EDID_DETAILED_TIMING_HORIZONTAL_BLANKING(*t);
	vblank = EDID_DETAILED_TIMING_VERTICAL_BLANKING(*t);
	hso = EDID_DETAILED_TIMING_HSYNC_OFFSET(*t);
	hspw = EDID_DETAILED_TIMING_HSYNC_PULSE_WIDTH(*t);
	vso = EDID_DETAILED_TIMING_VSYNC_OFFSET(*t);
	vspw = EDID_DETAILED_TIMING_VSYNC_PULSE_WIDTH(*t);

	if (!EDID_DETAILED_TIMING_PIXEL_CLOCK(*t) ||
	    !EDID_DETAILED_TIMING_HORIZONTAL_ACTIVE(*t) ||
	    !EDID_DETAILED_TIMING_VERTICAL_ACTIVE(*t) ||
	    hso + hspw > hblank || vso + vspw > vblank)
		return -ENOENT;

	timing->pixelclock.typ = EDID_DETAILED_TIMING_PIXEL_CLOCK(*t);
	timing->hactive.typ = EDID_DETAILED_TIMING_HORIZONTAL_ACTIVE(*t);
	timing->hfront_porch.typ = hso;
	timing->hsync_len.typ = hspw;
	timing->hback_porch.typ = hblank - hso - hspw;
	timing->vactive.typ = EDID_DETAILED_TIMING_VERTICAL_ACTIVE(*t);
	timing->vfront_porch.typ = vso;
	timing->vsync_len.typ = vspw;
	timing->vback_porch.typ = vblank - vso - vspw;

	timing->flags = EDID_DETAILED_TIMING_FLAG_HSYNC_POLARITY(*t) ?
			DISPLAY_FLAGS_HSYNC_HIGH : DISPLAY_FLAGS_HSYNC_LOW;
	timing->flags |= EDID_DETAILED_TIMING_FLAG_VSYNC_POLARITY(*t) ?
			 DISPLAY_FLAGS_VSYNC_HIGH : DISPLAY_FLAGS_VSYNC_LOW;
	if (EDID_DETAILED_TIMING_FLAG_INTERLACED(*t))
		timing->flags |= DISPLAY_FLAGS_INTERLACED;
	timing->hdmi_monitor = false;

	return 0;
}

/**
 * rk3588_edp_read_edid() - read the EDID of the panel over the AUX channel
 * @dev: the eDP controller
 * @buf: buffer for the EDID, at least EDID_SIZE bytes
 * @buf_size: size of the buffer, see edp_read_edid()
 *
 * Return: number of bytes read, -ENODEV if the controller is not up,
 * -ENOSPC if the buffer is too small, -EBADMSG if the checksum of the EDID
 * is wrong, -ve on any other error
 */
static int rk3588_edp_read_edid(struct udevice *dev, u8 *buf, int buf_size)
{
	struct rk3588_edp_priv *priv = dev_get_priv(dev);
	unsigned int tries;
	int ret;

	/* there is no AUX channel before the controller and its PHY are up */
	if (!device_active(dev)) {
		dev_err(dev, "the controller is not up, no AUX channel\n");
		return -ENODEV;
	}
	if (buf_size < EDID_SIZE)
		return -ENOSPC;

	for (tries = 0; tries < EDID_READ_TRIES; tries++) {
		ret = edp_read_edid(priv, buf, buf_size);
		/* an EDID that arrives with a wrong checksum does not get better */
		if (ret >= 0 || ret == -EBADMSG)
			return ret;

		mdelay(EDID_READ_DELAY_MS);
	}

	return ret;
}

/**
 * edp_timing_flags_from_dt() - let the device tree correct the flags of the EDID
 * @edp: the eDP controller
 * @timing: display timing of the panel, from the EDID
 *
 * The parameters the panel node names take precedence over the EDID; the
 * ones that matter in practice are the polarity flags. The EDID of an eDP
 * panel gets the sync polarity wrong now and then, while the device tree of
 * the board carries the one the panel is driven with. The geometry of the
 * timing is left to the EDID, which describes the panel that is fitted.
 */
static void edp_timing_flags_from_dt(struct rk3588_edp_priv *edp,
				     struct display_timing *timing)
{
	static const struct edp_timing_flag {
		const char *name;
		u32 mask;
		u32 high;
		u32 low;
	} flags[] = {
		{ "hsync-active", DISPLAY_FLAGS_HSYNC_LOW | DISPLAY_FLAGS_HSYNC_HIGH,
		  DISPLAY_FLAGS_HSYNC_HIGH, DISPLAY_FLAGS_HSYNC_LOW },
		{ "vsync-active", DISPLAY_FLAGS_VSYNC_LOW | DISPLAY_FLAGS_VSYNC_HIGH,
		  DISPLAY_FLAGS_VSYNC_HIGH, DISPLAY_FLAGS_VSYNC_LOW },
		{ "de-active", DISPLAY_FLAGS_DE_LOW | DISPLAY_FLAGS_DE_HIGH,
		  DISPLAY_FLAGS_DE_HIGH, DISPLAY_FLAGS_DE_LOW },
		{ "pixelclk-active",
		  DISPLAY_FLAGS_PIXDATA_POSEDGE | DISPLAY_FLAGS_PIXDATA_NEGEDGE,
		  DISPLAY_FLAGS_PIXDATA_POSEDGE, DISPLAY_FLAGS_PIXDATA_NEGEDGE },
	};
	char desc[80];
	ofnode timings, node;
	unsigned int i, len = 0;
	int val;

	if (!edp->panel)
		return;
	timings = ofnode_find_subnode(dev_ofnode(edp->panel), "display-timings");
	if (!ofnode_valid(timings))
		return;
	node = ofnode_parse_phandle(timings, "native-mode", 0);
	if (!ofnode_valid(node))
		ofnode_for_each_subnode(node, timings)
			break;
	if (!ofnode_valid(node))
		return;

	desc[0] = '\0';
	for (i = 0; i < ARRAY_SIZE(flags); i++) {
		val = ofnode_read_u32_default(node, flags[i].name, -1);
		if (val < 0)
			continue;

		timing->flags &= ~flags[i].mask;
		timing->flags |= val ? flags[i].high : flags[i].low;
		len += snprintf(desc + len, sizeof(desc) - len, "%s%s %d",
				len ? ", " : "", flags[i].name, val);
	}
	if (ofnode_read_bool(node, "interlaced")) {
		timing->flags |= DISPLAY_FLAGS_INTERLACED;
		len += snprintf(desc + len, sizeof(desc) - len, "%sinterlaced",
				len ? ", " : "");
	}
	if (len)
		printf("Display: eDP panel: %s from the device tree\n", desc);
}

/**
 * rk3588_edp_read_timing() - find the timing of the panel
 * @dev: the eDP controller
 * @timing: display timing of the panel
 *
 * The EDID of the panel describes it best; it is read over the AUX channel,
 * and the flags the panel node names correct it. A panel without a usable
 * EDID takes the timing of its device tree node as it is.
 *
 * Return: 0 if OK, -ve on error
 */
static int rk3588_edp_read_timing(struct udevice *dev, struct display_timing *timing)
{
	struct rk3588_edp_priv *priv = dev_get_priv(dev);
	int bpc;
	int ret;

	ret = rk3588_edp_read_edid(dev, priv->edid, sizeof(priv->edid));
	if (ret >= 0) {
		ret = edid_get_timing(priv->edid, ret, timing, &bpc);
		if (ret)
			ret = edp_edid_preferred_timing(priv, timing);
		if (!ret) {
			edp_timing_flags_from_dt(priv, timing);
			goto found;
		}

		dev_err(dev, "no usable timing in the EDID of the panel (err=%d)\n",
			ret);
	}

	if (priv->panel) {
		ofnode timings = ofnode_find_subnode(dev_ofnode(priv->panel),
						     "display-timings");

		if (ofnode_valid(timings)) {
			ret = panel_get_display_timing(priv->panel, timing);
			if (!ret)
				goto found;

			dev_err(dev, "cannot decode the timing of the panel %s (err=%d)\n",
				priv->panel->name, ret);
		}
	}

	return ret;

found:
	priv->timing = *timing;
	printf("Display: eDP panel %ux%u with a %u kHz pixel clock, hsync %s, vsync %s\n",
	       timing->hactive.typ, timing->vactive.typ,
	       timing->pixelclock.typ / 1000,
	       timing->flags & DISPLAY_FLAGS_HSYNC_HIGH ? "high active" : "low active",
	       timing->flags & DISPLAY_FLAGS_VSYNC_HIGH ? "high active" : "low active");

	return 0;
}

static int rk3588_edp_attach(struct udevice *dev)
{
	struct rk3588_edp_priv *priv = dev_get_priv(dev);
	int ret;

	/*
	 * The main stream attributes carry the timing, also when nobody
	 * asked for it before.
	 */
	if (!priv->timing.hactive.typ) {
		ret = rk3588_edp_read_timing(dev, &priv->timing);
		if (ret)
			return ret;
	}

	ret = edp_train_link(priv);
	if (ret)
		return ret;

	ret = edp_video_enable(priv);
	if (ret)
		return ret;

	/* the panel needs the video for some time before its backlight goes on */
	mdelay(priv->enable_delay_ms);

	return 0;
}

static int rk3588_edp_set_backlight(struct udevice *dev, int percent)
{
	struct rk3588_edp_priv *priv = dev_get_priv(dev);
	int ret;

	if (!priv->panel)
		return -ENOSYS;

	/*
	 * Switching the backlight on also starts its PWM, setting a brightness
	 * alone leaves the PWM off; the brightness of the device tree is used
	 * unless another one is asked for.
	 */
	ret = panel_enable_backlight(priv->panel);
	if (ret)
		return ret;

	if (percent != BACKLIGHT_DEFAULT)
		ret = panel_set_backlight(priv->panel, percent);

	return ret;
}

/**
 * rk3588_edp_bind() - bind the devices on the AUX bus of the controller
 * @dev: the eDP controller
 *
 * The panel hangs below the "aux-bus" node of the controller. That node has
 * no driver, and the driver model only descends through nodes it bound as
 * devices, so it never reaches the panel on its own.  Without the panel
 * nothing powers it up, and it stays silent on the AUX channel.
 *
 * Return: 0 if OK, -ve on error
 */
static int rk3588_edp_bind(struct udevice *dev)
{
	ofnode bus, node;
	int ret;

	bus = dev_read_subnode(dev, "aux-bus");
	if (!ofnode_valid(bus))
		return 0;

	ofnode_for_each_subnode(node, bus) {
		if (!ofnode_is_enabled(node))
			continue;

		ret = lists_bind_fdt(dev, node, NULL, NULL, false);
		if (ret) {
			dev_err(dev, "cannot bind %s on the AUX bus (err=%d)\n",
				ofnode_get_name(node), ret);
			return ret;
		}
	}

	return 0;
}

static int rk3588_edp_probe(struct udevice *dev)
{
	struct rk3588_edp_priv *priv = dev_get_priv(dev);
	static const char *const clock_names[] = { "dp", "pclk" };
	struct reset_ctl_bulk resets;
	struct clk clk;
	ofnode port, endpoint, remote;
	unsigned int i;
	int ret;

	priv->dev = dev;
	priv->data = (const struct rk3588_edp_data *)dev_get_driver_data(dev);
	priv->regs = dev_read_addr_ptr(dev);
	if (!priv->regs)
		return -EINVAL;

	priv->grf = syscon_regmap_lookup_by_phandle(dev, "rockchip,grf");
	if (priv->data->vo1_grf) {
		if (IS_ERR(priv->grf))
			return PTR_ERR(priv->grf);

		/* the eDP0 interface is enabled in VO1_GRF_VO1_CON0, eDP1 in VO1_GRF_VO1_CON1 */
		priv->grf_offset = dev_read_addr(dev) == 0xfdec0000 ? 0 : 0x4;

		/* the interface of the controller is enabled before the PHY and the core */
		regmap_write(priv->grf, priv->grf_offset,
			     RK3588_VO1_GRF_EDP_MODE_MASK << 16 |
			     RK3588_VO1_GRF_EDP_MODE_MASK);
	} else {
		/* the RK3568 needs no GRF for the interface */
		priv->grf = NULL;
	}

	priv->force_hpd = dev_read_bool(dev, "force-hpd");

	/* the panel hangs on the first endpoint of the output port */
	port = ofnode_graph_get_port_by_id(dev_ofnode(dev), 1);
	if (ofnode_valid(port)) {
		ofnode_for_each_subnode(endpoint, port) {
			remote = ofnode_graph_get_remote_port_parent(endpoint);
			if (ofnode_valid(remote))
				uclass_find_device_by_ofnode(UCLASS_PANEL, remote,
							     &priv->panel);
			break;
		}
	}
	if (!priv->panel && priv->force_hpd) {
		/* only the panel brings a display without hot plug line up */
		dev_err(dev, "no panel on the AUX bus of the controller\n");
		return -ENODEV;
	}
	if (priv->panel) {
		/* probing the panel starts its power up sequence */
		ret = device_probe(priv->panel);
		if (ret) {
			dev_err(dev, "the panel %s does not come up (err=%d)\n",
				priv->panel->name, ret);
			return ret;
		}
		priv->powered_on = get_timer(0);
		priv->prepare_delay_ms = dev_read_u32_default(priv->panel,
							      "prepare-delay-ms",
							      PANEL_POWER_DELAY_MS);
		priv->enable_delay_ms = dev_read_u32_default(priv->panel,
							     "enable-delay-ms", 0);
		uclass_get_device_by_phandle(UCLASS_REGULATOR, priv->panel,
					     "power-supply", &priv->panel_power);
	}

	ret = reset_get_bulk(dev, &resets);
	if (ret) {
		dev_err(dev, "cannot get the resets (err=%d)\n", ret);
		return ret;
	}
	ret = reset_assert_bulk(&resets);
	if (!ret) {
		udelay(20);
		ret = reset_deassert_bulk(&resets);
	}
	if (ret) {
		dev_err(dev, "cannot reset the controller (err=%d)\n", ret);
		return ret;
	}

	/*
	 * 24 MHz reference clock and register clock.  The clock driver opens
	 * their gates in case the OS that ran before closed them.
	 */
	for (i = 0; i < 2; i++) {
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

	/*
	 * The clocks the SoC adds (the 200 MHz clock and the bus clock on the
	 * RK3568) get their gates opened the same way; a clock the clock driver
	 * does not know is left as it is.
	 */
	for (i = 2; !clk_get_by_index(dev, i, &clk); i++)
		clk_enable(&clk);

	ret = generic_phy_get_by_name(dev, "dp", &priv->phy);
	if (ret) {
		dev_err(dev, "cannot get the combo PHY (err=%d)\n", ret);
		return ret;
	}

	ret = generic_phy_set_mode(&priv->phy, PHY_MODE_DP, 0);
	if (ret) {
		dev_err(dev, "the combo PHY refuses the DisplayPort mode (err=%d)\n", ret);
		return ret;
	}
	ret = generic_phy_power_on(&priv->phy);
	if (ret) {
		dev_err(dev, "the combo PHY does not power on (err=%d)\n", ret);
		return ret;
	}

	edp_core_init(priv);

	/* the panel needs time after its power is on before it answers */
	while (get_timer(priv->powered_on) < priv->prepare_delay_ms)
		mdelay(1);

	ret = edp_detect_hpd(priv);
	if (ret) {
		dev_err(dev, "no panel connected\n");
		return ret;
	}

	return edp_read_link_caps(priv);
}

static const struct video_bridge_ops rk3588_edp_ops = {
	.read_timing	= rk3588_edp_read_timing,
	.read_edid	= rk3588_edp_read_edid,
	.attach		= rk3588_edp_attach,
	.set_backlight	= rk3588_edp_set_backlight,
};

#if IS_ENABLED(CONFIG_CMD_VOP)
/* Four registers per line, from first to last offset */
static void rk3588_edp_dump_regs(void __iomem *base, u32 first, u32 last)
{
	uint i = 0;

	for (; first <= last; first += 4, i++) {
		if (i % 4)
			printf(" ");
		else
			printf("   ");
		printf("%#06x: %#010x", first, readl(base + first));
		if (i % 4 == 3)
			printf("\n");
	}
	if (i % 4)
		printf("\n");
}

static void rk3588_edp_dump_grf(struct udevice *dev, const char *name)
{
	struct regmap *map = syscon_regmap_lookup_by_phandle(dev, "rockchip,grf");
	uint con0 = 0, status = 0;

	if (!IS_ERR(map)) {
		regmap_read(map, 0x00, &con0);
		regmap_read(map, 0x80, &status);
	}
	printf("   GRF %s CON0: %#010x  STATUS0: %#010x\n", name, con0, status);
}

/*
 * The combo PHY of the RK3588: the common block with its PLLs, the lane top,
 * lane 0 of the transmitter and the sideband block with the AUX channel.
 *
 * The PHY answers an access to an address between or beyond the register
 * blocks with an abort that resets the board: keep to the registers of the
 * chapter 27 of the TRM.
 */
static void rk3588_edp_dump_hdptx(struct udevice *phydev)
{
	void __iomem *regs = dev_read_addr_ptr(phydev);

	if (!regs)
		return;

	rk3588_edp_dump_grf(phydev, "PHY");
	printf("  PHY common block, lane top:\n");
	rk3588_edp_dump_regs(regs, 0x020, 0x020);
	rk3588_edp_dump_regs(regs, 0x0f0, 0x0f4);
	rk3588_edp_dump_regs(regs, 0x138, 0x138);
	rk3588_edp_dump_regs(regs, 0x144, 0x17c);
	rk3588_edp_dump_regs(regs, 0x1d0, 0x1dc);
	rk3588_edp_dump_regs(regs, 0x204, 0x21c);
	rk3588_edp_dump_regs(regs, 0x254, 0x25c);
	rk3588_edp_dump_regs(regs, 0x264, 0x26c);
	rk3588_edp_dump_regs(regs, 0x800, 0x800);
	rk3588_edp_dump_regs(regs, 0x818, 0x81c);
	/* LANE_REG(0300) to (0320) of lane 0, and the lane mode of lanes 1 to 3 */
	printf("  PHY lane 0, lane mode of lanes 1 to 3:\n");
	rk3588_edp_dump_regs(regs, 0xc00, 0xc80);
	rk3588_edp_dump_regs(regs, 0x1078, 0x1078);
	rk3588_edp_dump_regs(regs, 0x1478, 0x1478);
	rk3588_edp_dump_regs(regs, 0x1878, 0x1878);
	/* SB_REG(0100) to (0120) */
	printf("  PHY sideband block (AUX):\n");
	rk3588_edp_dump_regs(regs, 0x400, 0x480);
}

/*
 * The NanoEng eDP PHY of the RK3568 has no register block of its own: its
 * registers are CON0 to CON11 of the EDP PHY GRF it sits in, followed by
 * STATUS0 and STATUS1.
 */
static void rk3568_edp_dump_naneng(struct udevice *phydev)
{
	void __iomem *regs = dev_read_addr_ptr(dev_get_parent(phydev));

	if (!regs)
		return;

	printf("  PHY (EDP PHY GRF CON0 to CON11, STATUS0 and STATUS1):\n");
	rk3588_edp_dump_regs(regs, 0x000, 0x034);
}

/*
 * The controller with its analog block and its PHY.  A controller that is up
 * also shows the EDID of its panel.
 *
 * The registers come from the device tree and read at any time; the private
 * data only exists while the controller is up, a probe that failed has
 * released it.
 */
void rk3588_edp_dump(struct udevice *dev)
{
	struct rk3588_edp_priv *priv = device_active(dev) ? dev_get_priv(dev) : NULL;
	void __iomem *regs = dev_read_addr_ptr(dev);
	u32 value;
	int size;

	if (!regs)
		return;

	if (priv) {
		printf("eDP %s: panel %s (%s), %s\n", dev->name,
		       priv->panel ? priv->panel->name : "none",
		       priv->panel && device_active(priv->panel) ? "probed" : "not probed",
		       priv->force_hpd ? "HPD forced" : "HPD from the pin");
	} else {
		printf("eDP %s: the controller is not up\n", dev->name);
	}

	value = readl(regs + RK3588_EDP_SYS_CTL_3);
	printf("   HPD status %u, stream valid %u\n", !!(value & RK3588_EDP_HPD_STATUS),
	       !!(value & RK3588_EDP_STRM_VALID));
	if (priv && priv->grf)
		rk3588_edp_dump_grf(dev, "VO1");

	printf("  controller:\n");
	rk3588_edp_dump_regs(regs, 0x014, 0x024);
	rk3588_edp_dump_regs(regs, 0x03c, 0x03c);
	rk3588_edp_dump_regs(regs, 0x044, 0x044);
	rk3588_edp_dump_regs(regs, 0x048, 0x088);
	rk3588_edp_dump_regs(regs, 0x0fc, 0x0fc);
	rk3588_edp_dump_regs(regs, 0x124, 0x12c);
	rk3588_edp_dump_regs(regs, 0x35c, 0x35c);
	rk3588_edp_dump_regs(regs, 0x370, 0x380);
	rk3588_edp_dump_regs(regs, 0x390, 0x390);
	rk3588_edp_dump_regs(regs, 0x3c4, 0x3dc);
	rk3588_edp_dump_regs(regs, 0x600, 0x60c);
	rk3588_edp_dump_regs(regs, 0x680, 0x6a0);
	rk3588_edp_dump_regs(regs, 0x6c0, 0x6c8);
	rk3588_edp_dump_regs(regs, 0x700, 0x724);
	rk3588_edp_dump_regs(regs, 0x780, 0x7a4);
	rk3588_edp_dump_regs(regs, 0x7c0, 0x7c0);
	rk3588_edp_dump_regs(regs, 0x800, 0x800);

	if (!priv || !priv->phy.dev)
		return;

	priv->data->dump_phy(priv->phy.dev);

	/* the EDID of the panel is the proof that the AUX channel carries data */
	size = rk3588_edp_read_edid(dev, priv->edid, sizeof(priv->edid));
	if (size < 0)
		return;

	printf("  EDID of the panel, %d bytes:\n", size);
	print_buffer(0, priv->edid, 1, size, 16);
	edid_print_info((struct edid1_info *)priv->edid);
}
#endif /* CONFIG_CMD_VOP */

static const struct rk3588_edp_data rk3588_edp_data = {
	.max_link_rate = DP_LINK_BW_5_4,
	.force_low_active_syncs = true,
	.vo1_grf = true,
	.phy_status = 0x80,
#if IS_ENABLED(CONFIG_CMD_VOP)
	.dump_phy = rk3588_edp_dump_hdptx,
#endif
};

static const struct rk3588_edp_data rk3568_edp_data = {
	.max_link_rate = DP_LINK_BW_2_7,
	.phy_status = 0x30,
#if IS_ENABLED(CONFIG_CMD_VOP)
	.dump_phy = rk3568_edp_dump_naneng,
#endif
};

static const struct udevice_id rk3588_edp_ids[] = {
	{ .compatible = "rockchip,rk3588-edp", .data = (ulong)&rk3588_edp_data },
	{ .compatible = "rockchip,rk3568-edp", .data = (ulong)&rk3568_edp_data },
	{ }
};

U_BOOT_DRIVER(rk3588_edp) = {
	.name		= "rk3588_edp",
	.id		= UCLASS_VIDEO_BRIDGE,
	.of_match	= rk3588_edp_ids,
	.ops		= &rk3588_edp_ops,
	.bind		= rk3588_edp_bind,
	.probe		= rk3588_edp_probe,
	.priv_auto	= sizeof(struct rk3588_edp_priv),
};
