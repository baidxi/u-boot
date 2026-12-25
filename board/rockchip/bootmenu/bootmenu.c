// SPDX-License-Identifier: GPL-2.0+
/*
 * Rockchip boot menu framework
 */

#include <cli.h>
#include <command.h>
#include <env.h>
#include <stdio.h>
#include <u-boot/schedule.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "bootmenu.h"

#define ROCKCHIP_BOOTMENU_DEFAULT_NAME	"Rockchip Boot Menu"
#define ROCKCHIP_BOOTMENU_POLL_MS	10

struct rockchip_bootmenu_priv {
	struct rockchip_bootmenu bootmenu;
};

static struct rockchip_bootmenu_priv bootmenu_priv;

enum rockchip_bootmenu_key {
	ROCKCHIP_BKEY_NONE = 0,
	ROCKCHIP_BKEY_UP,
	ROCKCHIP_BKEY_DOWN,
	ROCKCHIP_BKEY_SELECT,
	ROCKCHIP_BKEY_QUIT,
};

static int rockchip_bootmenu_loader_mode(int argc, char *const argv[])
{
#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
	rockchip_bootmenu_tui_message("Loader mode",
				      "Resetting to loader mode...");
#endif
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_message("Loader mode",
				      "Resetting to loader mode...");
#endif
#if !defined(CONFIG_ROCKCHIP_BOOTMENU_TUI) && \
	!defined(CONFIG_ROCKCHIP_BOOTMENU_GFX)
	printf("Resetting to loader mode...\n");
#endif

	return run_command("reset loader", 0);
}

static int rockchip_bootmenu_enter_console(int argc, char *const argv[])
{
	return ROCKCHIP_BOOTMENU_RET_EXIT;
}

static int rockchip_bootmenu_normal_boot(int argc, char *const argv[])
{
	const char *cmd = env_get("bootmenu_bootcmd");
	int ret;

	(void)argc;
	(void)argv;

	if (!cmd || !*cmd)
		cmd = CONFIG_ROCKCHIP_BOOTMENU_BOOTCMD;

	ret = run_command_list(cmd, -1, 0);
	if (ret)
		printf("Normal boot: '%s' failed (%d)\n", cmd, ret);

	/* keep the boot menu running if the boot flow did not start an OS */
	return 0;
}

/* Fallback menu used when no board-specific menu has been registered */
static struct rockchip_bootmenu_item bootmenu_default_items[] = {
	{ .title = "Normal boot", .callback = rockchip_bootmenu_normal_boot },
	{ .title = "Loader mode", .callback = rockchip_bootmenu_loader_mode },
#ifdef CONFIG_ROCKCHIP_BOOTMENU_USB_SERIAL
	{ .title = "USB serial", .callback = rockchip_bootmenu_usb_serial },
#endif
	{ .title = "Fastboot mode",
#ifdef CONFIG_ROCKCHIP_BOOTMENU_FASTBOOT
	  .callback = rockchip_bootmenu_fastboot,
#endif
	},
	{ .title = "Setup" },
	{ .title = "Enter console",
	  .callback = rockchip_bootmenu_enter_console },
};

int rockchip_bootmenu_init(struct rockchip_bootmenu **menu, const char *name,
			   int len)
{
	if (!menu || !name || len <= 0 || len > ROCKCHIP_BOOTMENU_NAME_LEN ||
	    strlen(name) >= len)
		return -EINVAL;

	memset(&bootmenu_priv.bootmenu, 0, sizeof(bootmenu_priv.bootmenu));
	strlcpy(bootmenu_priv.bootmenu.name, name, len);

	*menu = &bootmenu_priv.bootmenu;

	return 0;
}

int rockchip_bootmenu_add_top_item(struct rockchip_bootmenu *menu,
				   struct rockchip_bootmenu_item *item)
{
	struct rockchip_bootmenu_item *tail;

	if (!menu || !item)
		return -EINVAL;

	item->next = NULL;
	item->pre = NULL;

	if (!menu->item) {
		menu->item = item;
		item->index = 0;
		return 0;
	}

	tail = menu->item;
	while (tail->next)
		tail = tail->next;

	tail->next = item;
	item->pre = tail;
	item->index = tail->index + 1;

	return 0;
}

void rockchip_bootmenu_show(void)
{
	if (!bootmenu_priv.bootmenu.name[0])
		return;

#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
	rockchip_bootmenu_tui_show(&bootmenu_priv.bootmenu);
#endif
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_show(&bootmenu_priv.bootmenu);
#endif
}

static int rockchip_bootmenu_ensure_default(void)
{
	struct rockchip_bootmenu *menu;
	unsigned int i;
	int ret;

	if (bootmenu_priv.bootmenu.name[0])
		return 0;

	ret = rockchip_bootmenu_init(&menu, ROCKCHIP_BOOTMENU_DEFAULT_NAME,
				     sizeof(ROCKCHIP_BOOTMENU_DEFAULT_NAME));
	if (ret)
		return ret;

	for (i = 0; i < sizeof(bootmenu_default_items) /
				sizeof(bootmenu_default_items[0]); i++)
		rockchip_bootmenu_add_top_item(menu, &bootmenu_default_items[i]);

	return 0;
}

static int rockchip_bootmenu_read_key(struct cli_ch_state *cch)
{
	int c, errchar = 0;

	c = cli_ch_process(cch, 0);
	if (!c) {
		while (!c && !tstc()) {
			schedule();
			mdelay(ROCKCHIP_BOOTMENU_POLL_MS);
			c = cli_ch_process(cch, errchar);
			errchar = -ETIMEDOUT;
		}
		if (!c) {
			c = getchar();
			c = cli_ch_process(cch, c);
		}
	}

	switch (c) {
	case CTL_CH('p'):	/* up arrow */
	case 'w':
	case 'k':
		return ROCKCHIP_BKEY_UP;
	case CTL_CH('n'):	/* down arrow */
	case 's':
	case 'j':
		return ROCKCHIP_BKEY_DOWN;
	case '\n':
	case '\r':
	case ' ':
		return ROCKCHIP_BKEY_SELECT;
	case CTL_CH('c'):
	case '\e':
		return ROCKCHIP_BKEY_QUIT;
	default:
		return ROCKCHIP_BKEY_NONE;
	}
}

int rockchip_bootmenu_choose(const char *title, const char *const *labels,
			     int count, int selected)
{
	struct cli_ch_state cch;
	int key;
	int ret;

	if (!labels || count <= 0)
		return -EINVAL;
	if (selected < 0 || selected >= count)
		selected = 0;

	cli_ch_init(&cch);

	for (;;) {
#ifdef CONFIG_ROCKCHIP_BOOTMENU_TUI
		rockchip_bootmenu_tui_choose(title, labels, count, selected);
#endif
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
		rockchip_bootmenu_gfx_choose(title, labels, count, selected);
#else
#if !defined(CONFIG_ROCKCHIP_BOOTMENU_TUI)
		{
			int i;

			printf("%s\n", title ? title : "Select");
			for (i = 0; i < count; i++)
				printf(" %c %s\n", i == selected ? '>' : ' ',
				       labels[i]);
		}
#endif
#endif

		key = rockchip_bootmenu_read_key(&cch);
		switch (key) {
		case ROCKCHIP_BKEY_UP:
			if (selected > 0)
				selected--;
			else
				selected = count - 1;
			break;
		case ROCKCHIP_BKEY_DOWN:
			if (selected + 1 < count)
				selected++;
			else
				selected = 0;
			break;
		case ROCKCHIP_BKEY_SELECT:
			ret = selected;
			goto out;
		case ROCKCHIP_BKEY_QUIT:
			ret = -ECANCELED;
			goto out;
		default:
			break;
		}
	}

out:
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_choose_exit();
#endif
	return ret;
}

static int rockchip_bootmenu_item_count(const struct rockchip_bootmenu *menu)
{
	const struct rockchip_bootmenu_item *item;
	int count = 0;

	for (item = menu->item; item; item = item->next)
		count++;

	return count;
}

static struct rockchip_bootmenu_item *
rockchip_bootmenu_selected(struct rockchip_bootmenu *menu)
{
	struct rockchip_bootmenu_item *item;

	for (item = menu->item; item; item = item->next)
		if (item->index == menu->selected)
			return item;

	return NULL;
}

static void rockchip_bootmenu_cleanup(void)
{
#ifdef CONFIG_ROCKCHIP_BOOTMENU_GFX
	rockchip_bootmenu_gfx_exit();
#endif
}

static int rockchip_bootmenu_run(void)
{
	struct rockchip_bootmenu *menu = &bootmenu_priv.bootmenu;
	struct rockchip_bootmenu_item *item;
	struct cli_ch_state cch;
	int count;
	int ret;
	int key;

	count = rockchip_bootmenu_item_count(menu);
	if (!count)
		return -ENOENT;

	if (menu->selected < 0 || menu->selected >= count)
		menu->selected = 0;

	cli_ch_init(&cch);

	for (;;) {
		rockchip_bootmenu_show();

		key = rockchip_bootmenu_read_key(&cch);
		switch (key) {
		case ROCKCHIP_BKEY_UP:
			if (menu->selected > 0)
				menu->selected--;
			else
				menu->selected = count - 1;
			break;
		case ROCKCHIP_BKEY_DOWN:
			if (menu->selected + 1 < count)
				menu->selected++;
			else
				menu->selected = 0;
			break;
		case ROCKCHIP_BKEY_SELECT:
			item = rockchip_bootmenu_selected(menu);
			if (!item || !item->callback)
				break;
			ret = item->callback(0, NULL);
			if (ret == ROCKCHIP_BOOTMENU_RET_EXIT) {
				rockchip_bootmenu_cleanup();
				return 0;
			}
			if (ret) {
				rockchip_bootmenu_cleanup();
				return ret;
			}
			break;
		case ROCKCHIP_BKEY_QUIT:
			rockchip_bootmenu_cleanup();
			return 0;
		default:
			break;
		}
	}
}

static int do_rockchip_bootmenu_show(struct cmd_tbl *cmdtp, int flag,
				     int argc, char *const argv[])
{
	int ret;

	ret = rockchip_bootmenu_ensure_default();
	if (ret)
		return CMD_RET_FAILURE;

	ret = rockchip_bootmenu_run();

	/*
	 * After leaving the menu (e.g. "Enter console") do not let the normal
	 * autoboot countdown start: the user asked for the console.
	 */
	env_set("bootdelay", "-1");

	if (ret)
		return CMD_RET_FAILURE;

	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(rockboot_ui, 1, 1, do_rockchip_bootmenu_show,
	   "show rockchip bootmenu ui",
	   "     - show bootmenu\n");
