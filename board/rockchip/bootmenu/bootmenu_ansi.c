// SPDX-License-Identifier: GPL-2.0+
/*
 * Terminal control for the Rockchip boot menu serial text UI.
 *
 * All output goes to the serial console. This option only selects the
 * redraw method (ANSI in-place redraw vs. plain scrolling output) and is
 * independent of CONFIG_ROCKCHIP_BOOTMENU_TUI_ASCII.
 */

#include <config.h>
#include <serial.h>

#include "bootmenu_tui.h"

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI

#define ANSI_CLEAR_SCREEN	"\x1b[2J"
#define ANSI_CURSOR_HOME	"\x1b[H"
#define ANSI_CURSOR_HIDE	"\x1b[?25l"
#define ANSI_CURSOR_SHOW	"\x1b[?25h"
#define ANSI_COLOR_TITLE	"\x1b[1;36m"
#define ANSI_COLOR_REVERSE	"\x1b[7m"
#define ANSI_COLOR_RESET	"\x1b[0m"

void rockchip_bootmenu_tui_clear_screen(void)
{
	serial_puts(ANSI_CLEAR_SCREEN);
}

void rockchip_bootmenu_tui_cursor_home(void)
{
	serial_puts(ANSI_CURSOR_HOME);
}

void rockchip_bootmenu_tui_cursor_hide(void)
{
	serial_puts(ANSI_CURSOR_HIDE);
}

void rockchip_bootmenu_tui_cursor_show(void)
{
	serial_puts(ANSI_COLOR_RESET ANSI_CURSOR_SHOW);
}

void rockchip_bootmenu_tui_color_title(void)
{
	serial_puts(ANSI_COLOR_TITLE);
}

void rockchip_bootmenu_tui_color_reverse(void)
{
	serial_puts(ANSI_COLOR_REVERSE);
}

void rockchip_bootmenu_tui_color_reset(void)
{
	serial_puts(ANSI_COLOR_RESET);
}

#endif /* CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI */
