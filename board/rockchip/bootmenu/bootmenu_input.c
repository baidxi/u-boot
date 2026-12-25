// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip boot menu input glue
 */

#include <config.h>

#ifdef CONFIG_ROCKCHIP_BOOTMENU_ADC_KEYS
/*
 * SARADC channel 1 is shared with the volume keys: VOLUMEUP sits at about
 * 17mV, inside the 0..30 raw range that the generic Rockchip download-key
 * check treats as "download key pressed".  The boot menu uses the volume
 * keys as navigation keys, so do not reset into the bootrom download mode
 * when one of them happens to be pressed at boot.
 */
int rockchip_dnl_key_pressed(void)
{
	return 0;
}
#endif
