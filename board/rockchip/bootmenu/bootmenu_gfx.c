// SPDX-License-Identifier: GPL-2.0+
/*
 * Graphical (expo) front-end for the Rockchip boot menu.
 *
 * The menu is rendered with the expo/scene framework on the video console.
 * Layout is derived from the console geometry (cols/rows and character
 * size) instead of fixed pixel positions, so it also works on rotated
 * displays where the vidconsole maps view coordinates to the framebuffer.
 */

#include <config.h>
#include <dm.h>
#include <expo.h>
#include <serial.h>
#include <stdarg.h>
#include <stdio.h>
#include <video.h>
#include <video_console.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "bootmenu.h"

#define GFX_MAX_ITEMS		16

/*
 * Object, string and scene IDs. Objects, strings and scenes live in
 * separate lists inside an expo, so the ranges are only kept apart from
 * the special EXPOID_* values at the start of the namespace.
 */
enum {
	GFX_SCENE_ID		= 5,
	GFX_OBJ_TITLE		= 6,
	GFX_OBJ_HINT		= 7,
	GFX_OBJ_MENU		= 8,
	GFX_OBJ_POINTER		= 9,
	GFX_ITEM_BASE		= 32,
	GFX_LABEL_BASE		= 64,
	GFX_STR_TITLE		= 5,
	GFX_STR_HINT		= 6,
	GFX_STR_POINTER		= 7,
	GFX_STR_LABEL_BASE	= 128,
};

/*
 * X offset of the selection pointer relative to the menu object. This is
 * hard-coded in scene_menu.c (update_pointers()), which moves the pointer
 * object to menu->obj.bbox.x0 + 200.
 */
#define GFX_POINTER_X		200

struct rockchip_bootmenu_gfx {
	struct expo *exp;
	struct scene *scn;
	int items;
};

static struct rockchip_bootmenu_gfx gfx;
static struct expo *gfx_msg_exp;
static struct expo *gfx_choice_exp;
static struct scene *gfx_choice_scn;
static const char *const *gfx_choice_labels;
static int gfx_choice_count;
static int gfx_choice_sel;
static char gfx_choice_title[32];

/* Print a diagnostic line on the serial console only */
static void gfx_print(const char *fmt, ...)
{
	char buf[160];
	va_list args;
	int len;

	va_start(args, fmt);
	len = vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	if (len < 0)
		return;
	if (len >= (int)sizeof(buf))
		len = sizeof(buf) - 1;
	serial_puts(buf);
	serial_flush();
}

static int gfx_get_dims(struct expo *exp, int *view_wp, int *view_hp,
			int *cwp, int *chp)
{
	struct vidconsole_priv *vc;

	if (!exp->cons)
		return -ENODEV;

	vc = dev_get_uclass_priv(exp->cons);
	if (!vc->x_charsize || !vc->y_charsize || !vc->cols || !vc->rows)
		return -EINVAL;

	*view_wp = vc->cols * vc->x_charsize;
	*view_hp = vc->rows * vc->y_charsize;
	*cwp = vc->x_charsize;
	*chp = vc->y_charsize;

	return 0;
}

static int gfx_text_width(struct expo *exp, const char *str)
{
	struct vidconsole_bbox bbox;
	int ret;

	bbox.x1 = 0;
	ret = vidconsole_measure(exp->cons, NULL, 0, str, -1, &bbox, NULL);
	if (ret)
		return 0;

	return bbox.x1;
}

static void gfx_destroy_message(void)
{
	if (gfx_msg_exp) {
		expo_destroy(gfx_msg_exp);
		gfx_msg_exp = NULL;
	}
}

static int gfx_build_scene(const char *title, const char *const *labels,
			   int count, const char *hint,
			   struct expo **expp, struct scene **scnp)
{
	struct udevice *dev;
	struct expo *exp;
	struct scene *scn;
	const char *step = "start";
	int cw, ch, view_w, view_h;
	int max_w, inset, menu_x0;
	int title_y, items_y, hint_y;
	int i, ret;

	if (!labels || count <= 0 || count > GFX_MAX_ITEMS)
		return -EINVAL;

	ret = uclass_first_device_err(UCLASS_VIDEO, &dev);
	if (ret) {
		gfx_print("bootmenu gfx: no video device: %d\n", ret);
		return ret;
	}

	step = "expo_new";
	ret = expo_new("rockchip-bootmenu", NULL, &exp);
	if (ret)
		goto err;

	step = "scene_new";
	ret = scene_new(exp, "main", GFX_SCENE_ID, &scn);
	if (ret < 0)
		goto err;

	step = "scene_txt_str(title)";
	ret = scene_txt_str(scn, "title", GFX_OBJ_TITLE, GFX_STR_TITLE,
			    title && title[0] ? title : "Boot Menu", NULL);
	if (ret < 0)
		goto err;

	step = "scene_txt_str(hint)";
	ret = scene_txt_str(scn, "hint", GFX_OBJ_HINT, GFX_STR_HINT,
			    hint ? hint : "", NULL);
	if (ret < 0)
		goto err;

	step = "scene_txt_str(pointer)";
	ret = scene_txt_str(scn, "pointer", GFX_OBJ_POINTER, GFX_STR_POINTER,
			    ">", NULL);
	if (ret < 0)
		goto err;

	step = "scene_menu";
	ret = scene_menu(scn, "menu", GFX_OBJ_MENU, NULL);
	if (ret < 0)
		goto err;

	for (i = 0; i < count; i++) {
		step = "scene_txt_str(label)";
		ret = scene_txt_str(scn, "label", GFX_LABEL_BASE + i,
				    GFX_STR_LABEL_BASE + i, labels[i], NULL);
		if (ret < 0)
			goto err;
		step = "scene_menuitem";
		ret = scene_menuitem(scn, GFX_OBJ_MENU, "item",
				     GFX_ITEM_BASE + i, 0, GFX_LABEL_BASE + i,
				     0, 0, 0, NULL);
		if (ret < 0)
			goto err;
	}

	step = "expo_set_display";
	ret = expo_set_display(exp, dev);
	if (ret)
		goto err;

	step = "gfx_get_dims";
	ret = gfx_get_dims(exp, &view_w, &view_h, &cw, &ch);
	if (ret)
		goto err;

	max_w = 0;
	for (i = 0; i < count; i++) {
		int w = gfx_text_width(exp, labels[i]);

		if (w > max_w)
			max_w = w;
	}

	inset = GFX_POINTER_X + cw * 2;
	exp->theme.font_size = 0;
	exp->theme.menu_inset = inset;
	exp->theme.menuitem_gap_y = ch / 2;
	exp->theme.menu_title_margin_x = 0;
	exp->show_highlight = false;
	exp->popup = false;

	/* Vertically position the title, menu block and hint */
	title_y = (view_h / 8 / ch) * ch;
	items_y = title_y + ch * 3;
	hint_y = view_h - ch * 2;

	step = "scene_obj_set_bbox";
	ret = scene_obj_set_bbox(scn, GFX_OBJ_TITLE, 0, title_y, view_w,
				 title_y + ch * 2);
	ret |= scene_obj_set_halign(scn, GFX_OBJ_TITLE, SCENEOA_CENTRE);
	ret |= scene_obj_set_bbox(scn, GFX_OBJ_HINT, 0, hint_y, view_w,
				  hint_y + ch);
	ret |= scene_obj_set_halign(scn, GFX_OBJ_HINT, SCENEOA_CENTRE);
	if (ret < 0)
		goto err;

	menu_x0 = view_w / 2 - (GFX_POINTER_X + inset + max_w) / 2;
	if (menu_x0 < 0)
		menu_x0 = 0;

	step = "scene_obj_set_pos(menu)";
	ret = scene_obj_set_pos(scn, GFX_OBJ_MENU, menu_x0, items_y);
	if (ret < 0)
		goto err;

	step = "scene_menu_set_pointer";
	ret = scene_menu_set_pointer(scn, GFX_OBJ_MENU, GFX_OBJ_POINTER);
	if (ret < 0)
		goto err;

	/* the pointer is drawn on top of the labels */
	scene_set_highlight_id(scn, GFX_OBJ_POINTER);

	step = "expo_calc_dims";
	ret = expo_calc_dims(exp);
	if (ret)
		goto err;

	step = "expo_set_scene_id";
	ret = expo_set_scene_id(exp, GFX_SCENE_ID);
	if (ret)
		goto err;

	*expp = exp;
	*scnp = scn;

	return 0;

err:
	gfx_print("bootmenu gfx: %s failed: %d\n", step, ret);
	expo_destroy(exp);
	return ret < 0 ? ret : -EINVAL;
}

static int gfx_build(struct rockchip_bootmenu *menu)
{
	const char *labels[GFX_MAX_ITEMS];
	struct rockchip_bootmenu_item *item;
	int count = 0;
	int ret;

	for (item = menu->item; item; item = item->next) {
		if (count >= GFX_MAX_ITEMS)
			return -EINVAL;
		labels[count++] = item->title;
	}

	ret = gfx_build_scene(menu->name[0] ? menu->name : "Boot Menu",
			      labels, count,
			      "Vol +/-: move  Power: select  ESC: quit",
			      &gfx.exp, &gfx.scn);
	if (!ret)
		gfx.items = count;

	return ret;
}

void rockchip_bootmenu_gfx_show(struct rockchip_bootmenu *menu)
{
	int sel;
	int ret;

	if (!menu)
		return;

	if (!gfx.exp) {
		ret = gfx_build(menu);
		if (ret) {
			gfx_print("bootmenu gfx: build failed: %d\n", ret);
			return;
		}
	}

	sel = menu->selected;
	if (sel < 0 || sel >= gfx.items)
		sel = 0;

	/* keep the expo menu selection in sync with the shared state */
	ret = scene_menu_select_item(gfx.scn, GFX_OBJ_MENU,
				     GFX_ITEM_BASE + sel);
	if (ret) {
		gfx_print("bootmenu gfx: select %d failed: %d\n",
			  sel, ret);
		return;
	}

	ret = expo_render(gfx.exp);
	if (ret && ret != -ECHILD)
		gfx_print("bootmenu gfx: render failed: %d\n", ret);
}

void rockchip_bootmenu_gfx_message(const char *title, const char *message)
{
	struct udevice *dev;
	struct expo *exp;
	struct scene *scn;
	int cw, ch, view_w, view_h;
	int title_y, msg_y;
	int ret;

	gfx_destroy_message();

	ret = uclass_first_device_err(UCLASS_VIDEO, &dev);
	if (ret)
		return;

	ret = expo_new("rockchip-bootmenu-msg", NULL, &exp);
	if (ret)
		return;

	ret = scene_new(exp, "main", GFX_SCENE_ID, &scn);
	if (ret < 0)
		goto err;

	ret = scene_txt_str(scn, "title", GFX_OBJ_TITLE, GFX_STR_TITLE,
			    title ? title : "Boot Menu", NULL);
	if (ret < 0)
		goto err;

	ret = scene_txt_str(scn, "msg", GFX_OBJ_HINT, GFX_STR_HINT,
			    message ? message : "", NULL);
	if (ret < 0)
		goto err;

	ret = expo_set_display(exp, dev);
	if (ret)
		goto err;

	ret = gfx_get_dims(exp, &view_w, &view_h, &cw, &ch);
	if (ret)
		goto err;

	exp->theme.font_size = 0;
	exp->show_highlight = false;
	exp->popup = false;

	title_y = (view_h / 2 - ch * 3) / ch * ch;
	msg_y = (view_h / 2) / ch * ch;

	ret = scene_obj_set_bbox(scn, GFX_OBJ_TITLE, 0, title_y, view_w,
				 title_y + ch * 2);
	ret |= scene_obj_set_halign(scn, GFX_OBJ_TITLE, SCENEOA_CENTRE);
	ret |= scene_obj_set_bbox(scn, GFX_OBJ_HINT, 0, msg_y, view_w,
				  msg_y + ch);
	ret |= scene_obj_set_halign(scn, GFX_OBJ_HINT, SCENEOA_CENTRE);
	if (ret < 0)
		goto err;

	ret = expo_calc_dims(exp);
	if (ret)
		goto err;

	ret = expo_set_scene_id(exp, GFX_SCENE_ID);
	if (ret)
		goto err;

	ret = expo_render(exp);
	if (ret && ret != -ECHILD)
		gfx_print("bootmenu gfx: message render failed: %d\n", ret);

	gfx_msg_exp = exp;

	return;

err:
	expo_destroy(exp);
}

static void gfx_destroy_main(void)
{
	if (gfx.exp) {
		expo_destroy(gfx.exp);
		memset(&gfx, 0, sizeof(gfx));
	}
}

void rockchip_bootmenu_gfx_choose(const char *title, const char *const *labels,
				  int count, int selected)
{
	int ret;

	if (!labels || count <= 0 || count > GFX_MAX_ITEMS)
		return;
	if (!title)
		title = "Select";

	if (!gfx_choice_exp || gfx_choice_labels != labels ||
	    gfx_choice_count != count ||
	    strncmp(gfx_choice_title, title, sizeof(gfx_choice_title))) {
		rockchip_bootmenu_gfx_choose_exit();
		gfx_destroy_main();
		ret = gfx_build_scene(title, labels, count,
				      "Vol +/-: move  Power: select  ESC: cancel",
				      &gfx_choice_exp, &gfx_choice_scn);
		if (ret)
			return;
		gfx_choice_labels = labels;
		gfx_choice_count = count;
		strlcpy(gfx_choice_title, title, sizeof(gfx_choice_title));
		gfx_choice_sel = -1;
	}

	if (selected < 0 || selected >= count)
		selected = 0;
	if (selected == gfx_choice_sel)
		return;

	ret = scene_menu_select_item(gfx_choice_scn, GFX_OBJ_MENU,
				     GFX_ITEM_BASE + selected);
	if (ret) {
		gfx_print("bootmenu gfx: choose select failed: %d\n", ret);
		return;
	}
	gfx_choice_sel = selected;

	ret = expo_render(gfx_choice_exp);
	if (ret && ret != -ECHILD)
		gfx_print("bootmenu gfx: choose render failed: %d\n", ret);
}

void rockchip_bootmenu_gfx_choose_exit(void)
{
	if (gfx_choice_exp) {
		expo_destroy(gfx_choice_exp);
		gfx_choice_exp = NULL;
	}
	gfx_choice_scn = NULL;
	gfx_choice_labels = NULL;
	gfx_choice_count = 0;
	gfx_choice_sel = -1;
	gfx_choice_title[0] = '\0';
}

void rockchip_bootmenu_gfx_exit(void)
{
	gfx_destroy_main();
	gfx_destroy_message();
	rockchip_bootmenu_gfx_choose_exit();
}
