/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * DisplayPort PHY configuration, like struct phy_configure_opts_dp of the
 * Linux PHY framework (include/linux/phy.h).
 */

#ifndef __PHY_DP_H_
#define __PHY_DP_H_

/**
 * struct phy_configure_opts_dp - DisplayPort PHY configuration set
 *
 * This structure is used to represent the configuration state of a
 * DisplayPort PHY. It is passed to generic_phy_configure().
 */
struct phy_configure_opts_dp {
	/**
	 * @lanes:
	 *
	 * Number of lanes in use, 1, 2 or 4.
	 */
	unsigned int lanes;

	/**
	 * @link_rate:
	 *
	 * Link rate of the main link lanes in units of 100 kHz, e.g. 1620
	 * (RBR), 2700 (HBR) or 5400 (HBR2).
	 */
	unsigned int link_rate;

	/**
	 * @ssc:
	 *
	 * Enable spread-spectrum clocking on the main link.
	 */
	bool ssc;

	/**
	 * @set_lanes:
	 *
	 * Configure the number of lanes.
	 */
	bool set_lanes;

	/**
	 * @set_rate:
	 *
	 * Configure the link rate.
	 */
	bool set_rate;

	/**
	 * @set_voltages:
	 *
	 * Configure the voltage swing and pre-emphasis.
	 */
	bool set_voltages;

	/**
	 * @voltage:
	 *
	 * Voltage swing levels (0..3) of the lanes.
	 */
	unsigned int voltage[4];

	/**
	 * @pre:
	 *
	 * Pre-emphasis levels (0..3) of the lanes.
	 */
	unsigned int pre[4];
};

#endif /* __PHY_DP_H_ */
