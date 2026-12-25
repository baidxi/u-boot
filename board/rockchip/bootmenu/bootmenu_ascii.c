// SPDX-License-Identifier: GPL-2.0+
/*
 * ASCII frame characters for the Rockchip boot menu serial text UI.
 *
 * This option only selects the frame characters (ASCII fallback instead of
 * UTF-8 box-drawing) and is independent of CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI.
 */

#include <config.h>

#include "bootmenu_tui.h"

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI_ASCII
const struct rockchip_bootmenu_tui_chars *rockchip_bootmenu_tui_get_chars(void)
{
	static const struct rockchip_bootmenu_tui_chars chars = {
		.top_left	= "+",
		.top_right	= "+",
		.bottom_left	= "+",
		.bottom_right	= "+",
		.horizontal	= "-",
		.vertical	= "|",
		.middle_left	= "+",
		.middle_right	= "+",
		.selected	= ">",
	};

	return &chars;
}
#endif /* CONFIG_ROCKCHIP_BOOTMENU_TUI_ASCII */
