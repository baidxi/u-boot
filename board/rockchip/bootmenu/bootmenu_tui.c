// SPDX-License-Identifier: GPL-2.0+
/*
 * Serial text (box-drawing) front-end for the Rockchip boot menu.
 *
 * The text menu is written directly to the serial console so it never
 * clashes with the graphical expo menu drawing on vidconsole.
 */

#include <config.h>
#include <serial.h>

#include "bootmenu.h"
#include "bootmenu_tui.h"

#define TUI_WIDTH_MIN	16

#ifndef CONFIG_ROCKCHIP_BOOTMENU_TUI_ASCII
/* UTF-8 box-drawing characters, used when the ASCII fallback is disabled */
const struct rockchip_bootmenu_tui_chars *rockchip_bootmenu_tui_get_chars(void)
{
	static const struct rockchip_bootmenu_tui_chars chars = {
		.top_left	= "┌",
		.top_right	= "┐",
		.bottom_left	= "└",
		.bottom_right	= "┘",
		.horizontal	= "─",
		.vertical	= "│",
		.middle_left	= "├",
		.middle_right	= "┤",
		.selected	= "▸",
	};

	return &chars;
}
#endif

static int tui_width(void)
{
	int width = CONFIG_ROCKCHIP_BOOTMENU_TUI_WIDTH;

	if (width < TUI_WIDTH_MIN)
		width = TUI_WIDTH_MIN;

	return width;
}

/* Number of terminal columns used by a UTF-8 string (1 per codepoint) */
static int tui_str_width(const char *str)
{
	const unsigned char *p = (const unsigned char *)str;
	int width = 0;

	while (*p) {
		if ((*p & 0xc0) != 0x80)
			width++;
		p++;
	}

	return width;
}

/*
 * Print @str clipped to at most @max columns and return the number of
 * columns printed. Wide (CJK) glyphs are not handled here.
 */
static int tui_puts_clip(const char *str, int max)
{
	const unsigned char *p = (const unsigned char *)str;
	int columns = 0;

	while (*p && columns < max) {
		unsigned char ch = *p;
		int len;

		if (ch < 0x80)
			len = 1;
		else if ((ch & 0xe0) == 0xc0)
			len = 2;
		else if ((ch & 0xf0) == 0xe0)
			len = 3;
		else if ((ch & 0xf8) == 0xf0)
			len = 4;
		else
			len = 1;

		if (columns + 1 > max)
			break;

		while (len-- > 0 && *p)
			serial_putc(*p++);
		columns++;
	}

	return columns;
}

static void tui_spaces(int count)
{
	while (count-- > 0)
		serial_putc(' ');
}

static void tui_puts_center(const char *str, int width)
{
	int len = tui_str_width(str);
	int left = 0;
	int printed;

	if (len < width)
		left = (width - len) / 2;

	tui_spaces(left);
	printed = tui_puts_clip(str, width - left);
	tui_spaces(width - left - printed);
}

static void tui_hline(const struct rockchip_bootmenu_tui_chars *ch,
		      const char *left, const char *right, int width)
{
	int i;

	serial_puts(left);
	for (i = 0; i < width - 2; i++)
		serial_puts(ch->horizontal);
	serial_puts(right);
	serial_putc('\n');
}

static void tui_title_row(const struct rockchip_bootmenu_tui_chars *ch,
			  const char *title, int width)
{
	serial_puts(ch->vertical);
	rockchip_bootmenu_tui_color_title();
	tui_puts_center(title, width - 2);
	rockchip_bootmenu_tui_color_reset();
	serial_puts(ch->vertical);
	serial_putc('\n');
}

static void tui_item_row(const struct rockchip_bootmenu_tui_chars *ch,
			 const char *title, int width, int selected)
{
	int content = width - 2;
	int printed;

	serial_puts(ch->vertical);
	if (selected)
		rockchip_bootmenu_tui_color_reverse();

	if (selected) {
		serial_putc(' ');
		serial_puts(ch->selected);
		serial_putc(' ');
	} else {
		tui_spaces(3);
	}

	printed = tui_puts_clip(title, content - 3);
	tui_spaces(content - 3 - printed);

	if (selected)
		rockchip_bootmenu_tui_color_reset();
	serial_puts(ch->vertical);
	serial_putc('\n');
}

static void tui_hint_row(const struct rockchip_bootmenu_tui_chars *ch,
			 const char *hint, int width)
{
	int content = width - 2;
	int printed;

	serial_puts(ch->vertical);
	serial_putc(' ');
	printed = tui_puts_clip(hint, content - 1);
	tui_spaces(content - 1 - printed);
	serial_puts(ch->vertical);
	serial_putc('\n');
}

void rockchip_bootmenu_tui_message(const char *title, const char *message)
{
	const struct rockchip_bootmenu_tui_chars *ch;
	int width;

	ch = rockchip_bootmenu_tui_get_chars();
	width = tui_width();
	if (width < 20)
		return;

#ifndef CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI
	serial_putc('\n');
#endif

	rockchip_bootmenu_tui_clear_screen();
	rockchip_bootmenu_tui_cursor_home();
	rockchip_bootmenu_tui_cursor_hide();

	tui_hline(ch, ch->top_left, ch->top_right, width);
	tui_title_row(ch, title ? title : "Boot Menu", width);
	tui_hline(ch, ch->middle_left, ch->middle_right, width);
	tui_hint_row(ch, message ? message : "", width);
	tui_hline(ch, ch->bottom_left, ch->bottom_right, width);

	rockchip_bootmenu_tui_color_reset();
	rockchip_bootmenu_tui_cursor_show();
	serial_flush();
}

void rockchip_bootmenu_tui_choose(const char *title,
				  const char *const *labels, int count,
				  int selected)
{
	const struct rockchip_bootmenu_tui_chars *ch;
	int width;
	int i;

	if (!labels || count <= 0)
		return;

	ch = rockchip_bootmenu_tui_get_chars();
	width = tui_width();
	if (width < 20)
		return;

#ifndef CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI
	serial_putc('\n');
#endif

	rockchip_bootmenu_tui_clear_screen();
	rockchip_bootmenu_tui_cursor_home();
	rockchip_bootmenu_tui_cursor_hide();

	tui_hline(ch, ch->top_left, ch->top_right, width);
	tui_title_row(ch, title ? title : "Select", width);
	tui_hline(ch, ch->middle_left, ch->middle_right, width);

	for (i = 0; i < count; i++)
		tui_item_row(ch, labels[i], width, i == selected);

	tui_hline(ch, ch->middle_left, ch->middle_right, width);
	tui_hint_row(ch, "Vol +/-: move  Power: select  ESC: cancel", width);
	tui_hline(ch, ch->bottom_left, ch->bottom_right, width);

	rockchip_bootmenu_tui_color_reset();
	rockchip_bootmenu_tui_cursor_show();
	serial_flush();
}

void rockchip_bootmenu_tui_show(struct rockchip_bootmenu *menu)
{
	const struct rockchip_bootmenu_tui_chars *ch;
	struct rockchip_bootmenu_item *item;
	const char *title;
	int width;
	int selected;

	if (!menu)
		return;

	ch = rockchip_bootmenu_tui_get_chars();
	width = tui_width();
	if (width < 20)
		return;

	title = menu->name[0] ? menu->name : "Boot Menu";
	selected = menu->selected;

#ifndef CONFIG_ROCKCHIP_BOOTMENU_TUI_ANSI
	serial_putc('\n');
#endif

	rockchip_bootmenu_tui_clear_screen();
	rockchip_bootmenu_tui_cursor_home();
	rockchip_bootmenu_tui_cursor_hide();

	tui_hline(ch, ch->top_left, ch->top_right, width);
	tui_title_row(ch, title, width);
	tui_hline(ch, ch->middle_left, ch->middle_right, width);

	if (!menu->item) {
		tui_item_row(ch, "(no menu items)", width, 0);
	} else {
		for (item = menu->item; item; item = item->next)
			tui_item_row(ch, item->title, width,
				     item->index == selected);
	}

	tui_hline(ch, ch->middle_left, ch->middle_right, width);
	tui_hint_row(ch, "Vol +/-: move  Power: select  ESC: quit", width);
	tui_hline(ch, ch->bottom_left, ch->bottom_right, width);

	rockchip_bootmenu_tui_color_reset();
	rockchip_bootmenu_tui_cursor_show();
	serial_flush();
}
