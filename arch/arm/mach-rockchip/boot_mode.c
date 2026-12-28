// SPDX-License-Identifier: GPL-2.0+
/*
 * (C) Copyright 2016 Rockchip Electronics Co., Ltd
 */

#include <adc.h>
#include <command.h>
#include <dm/ofnode.h>
#include <env.h>
#include <log.h>
#include <mmc.h>
#include <vsprintf.h>
#include <asm/io.h>
#include <asm/arch-rockchip/boot_mode.h>
#include <dm/device.h>
#include <dm/uclass.h>
#include <linux/printk.h>

#if (CONFIG_ROCKCHIP_BOOT_MODE_REG == 0)

int setup_boot_mode(void)
{
	return 0;
}

#else

void set_back_to_bootrom_dnl_flag(void)
{
	writel(BOOT_BROM_DOWNLOAD, CONFIG_ROCKCHIP_BOOT_MODE_REG);
}

/*
 * detect download key status by adc, most rockchip
 * based boards use adc sample the download key status,
 * but there are also some use gpio. So it's better to
 * make this a weak function that can be override by
 * some special boards.
 */
#define KEY_DOWN_MIN_VAL	0
#define KEY_DOWN_MAX_VAL	30

__weak int rockchip_dnl_key_pressed(void)
{
#if CONFIG_IS_ENABLED(ADC)
	ofnode node;
	u32 chns[2];
	unsigned int val;
	struct udevice *dev;
	struct uclass *uc;
	int ret, channel = 1;

	/*
	 * The board device tree names the SARADC channel of its adc-keys in
	 * the io-channels property of the adc-keys node (<&saradc channel>).
	 * Boards differ in which channel carries the download/recovery key:
	 * channel 1 is the usual Rockchip download key, but on some boards
	 * (e.g. the LCKFB Taishan Pi RK3566, whose recovery/loader key is
	 * channel 0) channel 1 is the hardware ID or a volume key.  Sample
	 * the channel the adc-keys node names, channel 1 when there is none.
	 */
	node = ofnode_by_compatible(ofnode_null(), "adc-keys");
	if (ofnode_valid(node) &&
	    !ofnode_read_u32_array(node, "io-channels", chns, 2))
		channel = chns[1];

	ret = uclass_get(UCLASS_ADC, &uc);
	if (ret)
		return false;

	ret = -ENODEV;
	uclass_foreach_dev(dev, uc) {
		if (!strncmp(dev->name, "saradc", 6)) {
			ret = adc_channel_single_shot(dev->name, channel,
						      &val);
			break;
		}
	}

	if (ret == -ENODEV) {
		pr_warn("%s: no saradc device found\n", __func__);
		return false;
	} else if (ret) {
		pr_err("%s: adc_channel_single_shot fail!\n", __func__);
		return false;
	}

	if (val < KEY_DOWN_MIN_VAL || val > KEY_DOWN_MAX_VAL)
		return false;

	/*
	 * The key is held at power-up: enter the loader mode, rockusb run
	 * from preboot by setup_boot_mode(), like the BOOT_LOADER boot mode
	 * that `reboot bootloader` writes into the boot mode register.  The
	 * key is still held on the next reset, so resetting into the bootrom
	 * download mode would loop (or a key released in between would end in
	 * maskrom rather than the loader).  setup_boot_mode() re-reads the
	 * register after this check and takes its BOOT_LOADER path for the
	 * value written here.  Without rockusb there is no loader mode, so
	 * keep returning true: the caller sets the bootrom download flag and
	 * resets.
	 */
	if (IS_ENABLED(CONFIG_CMD_ROCKUSB)) {
		printf("download key pressed, entering loader mode...\n");
		writel(BOOT_LOADER, CONFIG_ROCKCHIP_BOOT_MODE_REG);
		return false;
	}

	return true;
#else
	return false;
#endif
}

void rockchip_dnl_mode_check(void)
{
	if (rockchip_dnl_key_pressed()) {
		printf("download key pressed, entering download mode...");
		set_back_to_bootrom_dnl_flag();
		do_reset(NULL, 0, 0, NULL);
	}
}

int setup_boot_mode(void)
{
	void *reg = (void *)CONFIG_ROCKCHIP_BOOT_MODE_REG;
	int boot_mode = readl(reg);

	rockchip_dnl_mode_check();

	boot_mode = readl(reg);
	debug("%s: boot mode 0x%08x\n", __func__, boot_mode);

	/* Clear boot mode */
	writel(BOOT_NORMAL, reg);

	switch (boot_mode) {
	case BOOT_FASTBOOT:
		debug("%s: enter fastboot!\n", __func__);
		env_set("preboot", "setenv preboot; fastboot usb 0");
		break;
	case BOOT_LOADER: {
		char preboot[64];

		printf("Mode:  Loader\n");
		if (IS_ENABLED(CONFIG_MMC)) {
			/*
			 * Flash the device we booted from, not a fixed mmc0:
			 * the boot ROM may have loaded us from SD or eMMC.
			 */
			snprintf(preboot, sizeof(preboot),
				 "setenv preboot; rockusb 0 mmc %d",
				 mmc_get_env_dev());
			env_set("preboot", preboot);
		} else {
#ifdef CONFIG_ANDROID_BOOTLOADER_CMD
			env_set("preboot", "setenv preboot; " CONFIG_ANDROID_BOOTLOADER_CMD);
#else
			env_set("preboot", "setenv preboot; rockusb 0 mmc 0");
#endif
		}
		break;
	}
	case BOOT_UMS:
		debug("%s: enter UMS!\n", __func__);
		env_set("preboot", "setenv preboot; ums mmc 0");
		break;
	}

	return 0;
}

#endif
