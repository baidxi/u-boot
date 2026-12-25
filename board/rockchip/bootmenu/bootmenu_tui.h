/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __ROCKCHIP_BOOTMENU_TUI_H__
#define __ROCKCHIP_BOOTMENU_TUI_H__

#include <config.h>

/*
 * Box-drawing characters for the serial text menu.
 * Every field is a string that occupies exactly one terminal column.
 */
struct rockchip_bootmenu_tui_chars {
	const char *top_left;
	const char *top_right;
	const char *bottom_left;
	const char *bottom_right;
	const char *horizontal;
	const char *vertical;
	const char *middle_left;
	const char *middle_right;
	const char *selected;
};

const struct rockchip_bootmenu_tui_chars *rockchip_bootmenu_tui_get_chars(void);

/* Terminal control helpers, implemented in bootmenu_ansi.c */
#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI
void rockchip_bootmenu_tui_clear_screen(void);
void rockchip_bootmenu_tui_cursor_home(void);
void rockchip_bootmenu_tui_cursor_hide(void);
void rockchip_bootmenu_tui_cursor_show(void);
void rockchip_bootmenu_tui_color_title(void);
void rockchip_bootmenu_tui_color_reverse(void);
void rockchip_bootmenu_tui_color_reset(void);
#else
static inline void rockchip_bootmenu_tui_clear_screen(void) {}
static inline void rockchip_bootmenu_tui_cursor_home(void) {}
static inline void rockchip_bootmenu_tui_cursor_hide(void) {}
static inline void rockchip_bootmenu_tui_cursor_show(void) {}
static inline void rockchip_bootmenu_tui_color_title(void) {}
static inline void rockchip_bootmenu_tui_color_reverse(void) {}
static inline void rockchip_bootmenu_tui_color_reset(void) {}
#endif

#endif /* __ROCKCHIP_BOOTMENU_TUI_H__ */
