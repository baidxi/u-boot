// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip RK806 PMIC power key driver for the boot menu
 */

#include <button.h>
#include <dm.h>
#include <dm/ofnode.h>
#include <dm/uclass.h>
#include <time.h>
#include <linux/input.h>
#include <power/pmic.h>

#define RK806_INT_STS0			0x77
#define RK806_INT_MSK0			0x78
#define RK806_INT_STS_PWRON_FALL	BIT(0)
#define RK806_INT_STS_PWRON_RISE	BIT(1)

struct rk806_pwrkey_priv {
	struct udevice *pmic;
	ofnode pmic_node;
	int linux_code;
	int debounce_ms;
	unsigned long last_press_ms;
};

static int rk806_pwrkey_get_pmic(struct rk806_pwrkey_priv *priv)
{
	int ret;

	if (priv->pmic)
		return 0;
	if (!ofnode_valid(priv->pmic_node))
		return -ENODEV;

	ret = uclass_get_device_by_ofnode(UCLASS_PMIC, priv->pmic_node,
					  &priv->pmic);
	if (ret)
		return ret;

	return 0;
}

static enum button_state_t rk806_pwrkey_get_state(struct udevice *dev)
{
	struct rk806_pwrkey_priv *priv = dev_get_priv(dev);
	unsigned long now;
	int status;

	if (rk806_pwrkey_get_pmic(priv))
		return BUTTON_OFF;

	status = pmic_reg_read(priv->pmic, RK806_INT_STS0);
	if (status < 0)
		return BUTTON_OFF;

	if (status & (RK806_INT_STS_PWRON_FALL | RK806_INT_STS_PWRON_RISE))
		pmic_reg_write(priv->pmic, RK806_INT_STS0,
			       status & (RK806_INT_STS_PWRON_FALL |
					 RK806_INT_STS_PWRON_RISE));

	/*
	 * The status bits latch the edges.  Report a press for the poll
	 * which sees the falling edge; the next poll sees no event and
	 * reports release, so button-kbd emits one press/release pair.
	 *
	 * Debounce the contact by ignoring falling edges within the
	 * debounce window of the last reported press.
	 */
	if (status & RK806_INT_STS_PWRON_FALL) {
		now = get_timer(0);
		if (priv->last_press_ms &&
		    now - priv->last_press_ms < priv->debounce_ms)
			return BUTTON_OFF;
		priv->last_press_ms = now;
		return BUTTON_ON;
	}

	return BUTTON_OFF;
}

static int rk806_pwrkey_get_code(struct udevice *dev)
{
	struct rk806_pwrkey_priv *priv = dev_get_priv(dev);

	if (!priv->linux_code)
		return -ENODATA;

	return priv->linux_code;
}

static int rk806_pwrkey_of_to_plat(struct udevice *dev)
{
	struct button_uc_plat *uc_plat = dev_get_uclass_plat(dev);
	struct rk806_pwrkey_priv *priv = dev_get_priv(dev);
	struct ofnode_phandle_args args;
	int ret;

	uc_plat->label = dev_read_string(dev, "label");
	if (!uc_plat->label)
		uc_plat->label = "POWER";

	priv->linux_code = dev_read_u32_default(dev, "linux,code", KEY_POWER);
	priv->debounce_ms = dev_read_u32_default(dev, "debounce-interval", 50);

	ret = dev_read_phandle_with_args(dev, "rockchip,pmic", NULL, 0, 0,
					 &args);
	if (ret)
		return ret;

	priv->pmic_node = args.node;

	return 0;
}

static int rk806_pwrkey_probe(struct udevice *dev)
{
	struct rk806_pwrkey_priv *priv = dev_get_priv(dev);
	int status;

	/* Keep going even if the PMIC cannot be reached yet: get_state retries */
	if (rk806_pwrkey_get_pmic(priv))
		return 0;

	/* Unmask the PWRON edges so the status register latches them */
	pmic_clrsetbits(priv->pmic, RK806_INT_MSK0,
			RK806_INT_STS_PWRON_FALL | RK806_INT_STS_PWRON_RISE, 0);

	/* Drop stale events */
	status = pmic_reg_read(priv->pmic, RK806_INT_STS0);
	if (status > 0)
		pmic_reg_write(priv->pmic, RK806_INT_STS0,
			       status & (RK806_INT_STS_PWRON_FALL |
					 RK806_INT_STS_PWRON_RISE));

	return 0;
}

static const struct button_ops rk806_pwrkey_ops = {
	.get_state	= rk806_pwrkey_get_state,
	.get_code	= rk806_pwrkey_get_code,
};

static const struct udevice_id rk806_pwrkey_ids[] = {
	{ .compatible = "rockchip,rk806-pwrkey" },
	{ }
};

U_BOOT_DRIVER(rk806_pwrkey) = {
	.name		= "rk806_pwrkey",
	.id		= UCLASS_BUTTON,
	.of_match	= rk806_pwrkey_ids,
	.ops		= &rk806_pwrkey_ops,
	.of_to_plat	= rk806_pwrkey_of_to_plat,
	.probe		= rk806_pwrkey_probe,
	.priv_auto	= sizeof(struct rk806_pwrkey_priv),
};
