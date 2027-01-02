/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  The window for choosing, creating, and editing machine configurations
 *  (see config_ui.h and machine_config.h).  It has two screens:
 *
 *	the list of machines (recently used configuration files), with
 *	    New, Open, Edit, Duplicate, Export, Forget, and Start;
 *	the editor, with a page for each part of the configuration.
 *
 *  (And the settings, and the export of a machine to a folder of its own,
 *  with its files.)
 *
 *  A new machine starts with the defaults of a model that is known to work
 *  (its preset, see machine_presets.c), and choosing another model gives it
 *  that model's defaults, until it is saved.  Only models with a preset are
 *  offered, unless "Show all machines" is checked.
 *
 *  The widgets are microui's (src/console/microui.c), drawn with SDL and the
 *  same font as the framebuffer windows' menus.  Coordinates are in output
 *  pixels (twice the window's points on a HiDPI screen).
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config_ui.h"
#include "dev_xd88.h"
#include "display.h"
#include "machine.h"
#include "machine_config.h"
#include "misc.h"
#include "net.h"
#include "term.h"


#ifndef	WITH_SDL



bool config_ui_available(void)
{
	return false;
}

struct machine_config *config_ui_run(const char *edit_path, bool running,
	const char *problem)
{
	(void) edit_path;
	(void) running;
	(void) problem;
	return NULL;
}

#else	/*  WITH_SDL  */


#define	SDL_MAIN_HANDLED
#include <SDL.h>

#include "display_font.h"
#include "thirdparty/microui.h"

#ifdef __APPLE__
#include <objc/message.h>
#include <objc/runtime.h>
#endif

/*  display_sdl.c:  */
void display_sdl_app_hints(void);
void display_sdl_set_icon(SDL_Window *window);


extern struct machine_entry *first_machine_entry;

#define	WINDOW_W		940
#define	WINDOW_H		660
#define	EDIT_LEN		1024
#define	MAX_EDITS		400
#define	DEFAULT_DISK_MB		2048

enum screen { SCREEN_LIST, SCREEN_WIZARD, SCREEN_CLONE, SCREEN_EDITOR,
	SCREEN_SETTINGS, SCREEN_EXPORT };
enum page { PAGE_GENERAL, PAGE_FIRMWARE, PAGE_DRIVES, PAGE_DISPLAY,
	PAGE_NETWORK, PAGE_ADVANCED, N_PAGES };
enum settings_tab { SETTINGS_FOLDERS, SETTINGS_NETWORK, SETTINGS_TERMINAL,
	N_SETTINGS_TABS };

static const char *page_names[N_PAGES] = { "General", "Firmware", "Drives",
	"Display", "Network", "Advanced" };
static const char *settings_tab_names[N_SETTINGS_TABS] = { "Folders",
	"Network Profiles", "Terminal" };

static const char *kind_labels[] = { "Disk", "CD-ROM", "Tape", "Floppy" };
static const char *bus_labels[] = { "Default bus", "SCSI", "IDE" };
static const char *order_labels[] = { "Default", "Big-endian",
	"Little-endian" };
static const char *order_values[] = { "", "big", "little" };


/*  The text of an edited text field, for a field of the configuration:  */
struct edit {
	const void	*key;
	char		buf[EDIT_LEN];
};

static struct {
	SDL_Window	*window;
	SDL_Renderer	*renderer;
	SDL_Texture	*font;
	int		scale;
	int		font_w, font_h;
	int		out_w, out_h;
	mu_Context	*ctx;

	enum screen	screen;
	bool		quit;
	struct machine_config *result;
	char		*message;	/*  shown at the bottom  */
	bool		message_error;

	/*  The list of machines:  */
	int		n_recent;
	char		**recent;
	struct machine_config **recent_cfg;	/*  NULL if unreadable  */
	char		**recent_err;
	int		selected;

	/*  The editor:  */
	struct machine_config *cfg;
	bool		is_new;
	bool		fresh;		/*  new, and gets a model's defaults  */
	char		*auto_name;	/*  the name it got from them  */
	bool		show_all;	/*  also models without a preset  */
	bool		start_after_save;	/*  (when saved as)  */
	enum page	page;
	int		disk_mb[64];	/*  for creating missing disk images  */
	bool		custom[64];	/*  editing a drive's INQUIRY strings  */
	bool		custom_tap;	/*  editing tapdev as text  */
	int		n_tap_devs;	/*  -2 = not queried, -1 = no libpcap  */
	char		*tap_checked;	/*  the tapdev net_tap_check()ed,  */
	char		*tap_problem;	/*  and what's wrong with it  */
	char		**tap_names;
	char		**tap_descs;
	struct edit	edits[MAX_EDITS];
	int		n_edits;

	/*  Text typed or pasted, given to microui a little at a time:  */
	char		pending_text[4096];
	size_t		pending_len;

	/*  The open file chooser's target:  */
	char		**pick_field;
	bool		pick_rom;	/*  a ROM image (see picked())  */
	bool		pick_open;

	/*  The open drop-down list, if any:  */
	mu_Container	*open_list;

	/*  The settings: folders, network profiles, terminal defaults:  */
	enum settings_tab settings_tab;
	enum screen	settings_from;
	int		n_rom_dirs;
	char		**rom_dirs;
	int		n_net_profiles;
	struct host_net_profile *net_profiles;
	int		sel_profile;
	struct host_net_profile edit_profile;
	bool		edit_profile_valid;
	bool		edit_profile_is_new;
	bool		edit_profile_custom_tap;
	char		*term_def_size;
	char		*term_def_theme;
	bool		term_def_bs_del;

	/*  Editing the configuration of a running machine (only that):  */
	bool		running;

	/*  Exporting a machine:  */
	struct machine_config *export_cfg;
	int		n_files;
	struct mc_file	*files;
	char		*export_dir;
	struct mc_export *exporting;	/*  while it copies  */
	enum screen	export_from;	/*  the screen to go back to  */

	/*  New Machine Wizard:  */
	struct vm_wizard wiz;
	bool		wiz_active;
	int		wiz_step;	/*  0..3  */
	int		wiz_vendor;	/*  0 = All  */
	char		*wiz_search;

	/*  Clone Machine dialog:  */
	char		*clone_src_json;
	char		*clone_name;
	char		*clone_dir;
	bool		clone_dir_custom;
	bool		clone_overlay;
	bool		clone_copy_nvram;
} ui;


/****************************************************************************/

/*
 *  Messages
 */

static void set_message(bool error, const char *fmt, ...)
{
	char buf[1000];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	free(ui.message);
	CHECK_ALLOCATION(ui.message = strdup(buf));
	ui.message_error = error;
}


/****************************************************************************/

/*
 *  Drawing: microui's commands, with SDL and the menu font.
 */

/*  Returns the next character of UTF-8 text, as Latin-1 (see display_sdl.c).  */
static int text_next(const char **textp, const char *end)
{
	const unsigned char *s = (const unsigned char *) *textp;
	unsigned long c;
	int more, i;

	if (s[0] < 0x80) {
		*textp += 1;
		return s[0];
	}
	if ((s[0] & 0xe0) == 0xc0) {
		c = s[0] & 0x1f;
		more = 1;
	} else if ((s[0] & 0xf0) == 0xe0) {
		c = s[0] & 0x0f;
		more = 2;
	} else if ((s[0] & 0xf8) == 0xf0) {
		c = s[0] & 0x07;
		more = 3;
	} else {
		*textp += 1;
		return s[0];
	}
	for (i = 1; i <= more; i++) {
		if ((const char *) s + i >= end || (s[i] & 0xc0) != 0x80) {
			*textp += 1;
			return s[0];
		}
		c = (c << 6) | (s[i] & 0x3f);
	}
	*textp += 1 + more;
	return c <= 0xff ? (int) c : '?';
}


static int text_width(mu_Font font, const char *str, int len)
{
	const char *end = str + (len < 0 ? (int) strlen(str) : len);
	int n = 0;

	(void) font;
	while (str < end && *str != '\0') {
		text_next(&str, end);
		n ++;
	}
	return n * ui.font_w;
}


static int text_height(mu_Font font)
{
	(void) font;
	return ui.font_h;
}


static void make_font(void)
{
	int window_w, window_h, width, height, zoom, bytes, c, row, col;
	SDL_Surface *surface;

	SDL_GetWindowSize(ui.window, &window_w, &window_h);
	if (SDL_GetRendererOutputSize(ui.renderer, &ui.out_w, &ui.out_h) != 0)
		ui.out_w = window_w, ui.out_h = window_h;
	int scale = window_w > 0 ? (ui.out_w + window_w / 2) / window_w : 1;
	if (scale < 1)
		scale = 1;
	if (ui.font != NULL && scale == ui.scale)
		return;
	ui.scale = scale;

	if (scale >= 2) {
		width = DISPLAY_FONT_16X32_WIDTH;
		height = DISPLAY_FONT_16X32_HEIGHT;
		zoom = scale / 2;
	} else {
		width = DISPLAY_FONT_8X16_WIDTH;
		height = DISPLAY_FONT_8X16_HEIGHT;
		zoom = 1;
	}
	bytes = (width + 7) / 8;

	if (ui.font != NULL)
		SDL_DestroyTexture(ui.font);
	ui.font = NULL;
	surface = SDL_CreateRGBSurfaceWithFormat(0, 16 * width, 14 * height, 32,
	    SDL_PIXELFORMAT_ARGB8888);
	if (surface != NULL) {
		SDL_LockSurface(surface);
		for (c = DISPLAY_FONT_FIRST; c <= DISPLAY_FONT_LAST; c++) {
			int i = c - DISPLAY_FONT_FIRST;
			const unsigned char *glyph = width ==
			    DISPLAY_FONT_16X32_WIDTH ? display_font_16x32[i] :
			    display_font_8x16[i];
			for (row = 0; row < height; row++) {
				Uint32 *pixels = (Uint32 *) ((Uint8 *)
				    surface->pixels + ((i / 16) * height + row)
				    * surface->pitch) + (i % 16) * width;
				for (col = 0; col < width; col++)
					pixels[col] = (glyph[row * bytes + col
					    / 8] & (0x80 >> (col % 8))) ?
					    0xffffffff : 0x00ffffff;
			}
		}
		SDL_UnlockSurface(surface);
		ui.font = SDL_CreateTextureFromSurface(ui.renderer, surface);
		SDL_FreeSurface(surface);
	}
	if (ui.font != NULL)
		SDL_SetTextureBlendMode(ui.font, SDL_BLENDMODE_BLEND);

	ui.font_w = width * zoom;
	ui.font_h = height * zoom;

	/*  Sizes of things, in output pixels:  */
	mu_Style *st = ui.ctx->style;
	st->size = mu_vec2(10 * ui.font_w, ui.font_h + 2 * scale);
	st->padding = 4 * scale;
	st->spacing = 4 * scale;
	st->indent = 2 * ui.font_w;
	st->title_height = ui.font_h + 8 * scale;
	st->scrollbar_size = 12 * scale;
	st->thumb_size = 8 * scale;
}


static void draw_char(int x, int y, int c)
{
	int width = ui.scale >= 2 ? DISPLAY_FONT_16X32_WIDTH :
	    DISPLAY_FONT_8X16_WIDTH;
	int height = ui.scale >= 2 ? DISPLAY_FONT_16X32_HEIGHT :
	    DISPLAY_FONT_8X16_HEIGHT;

	if (c < DISPLAY_FONT_FIRST || c > DISPLAY_FONT_LAST)
		c = '?';
	c -= DISPLAY_FONT_FIRST;

	SDL_Rect src = { (c % 16) * width, (c / 16) * height, width, height };
	SDL_Rect dst = { x, y, ui.font_w, ui.font_h };
	SDL_RenderCopy(ui.renderer, ui.font, &src, &dst);
}


static void draw_text(const char *text, int x, int y, mu_Color color)
{
	const char *end = text + strlen(text);

	if (ui.font == NULL)
		return;
	SDL_SetTextureColorMod(ui.font, color.r, color.g, color.b);
	while (text < end) {
		draw_char(x, y, text_next(&text, end));
		x += ui.font_w;
	}
}


static void draw_rect(mu_Rect r, mu_Color color)
{
	SDL_Rect rect = { r.x, r.y, r.w, r.h };
	SDL_SetRenderDrawColor(ui.renderer, color.r, color.g, color.b, color.a);
	SDL_RenderFillRect(ui.renderer, &rect);
}


static void draw_icon(int id, mu_Rect r, mu_Color color)
{
	const char *c = id == MU_ICON_CLOSE ? "x" : id == MU_ICON_COLLAPSED ?
	    "+" : id == MU_ICON_EXPANDED ? "-" : NULL;

	if (id == MU_ICON_MAX) {
		/*  The arrow of a drop-down list:  */
		int i, w = r.w / 2, x = r.x + (r.w - w) / 2;
		int y = r.y + (r.h - w / 2) / 2;
		for (i = 0; i < w / 2; i++)
			draw_rect(mu_rect(x + i, y + i, w - 2 * i, 1), color);
		return;
	}
	if (id == MU_ICON_CHECK) {
		int m = r.w / 4;
		draw_rect(mu_rect(r.x + m, r.y + m, r.w - 2 * m, r.h - 2 * m),
		    color);
		return;
	}
	if (c != NULL)
		draw_text(c, r.x + (r.w - ui.font_w) / 2,
		    r.y + (r.h - ui.font_h) / 2, color);
}


static void render(void)
{
	mu_Command *cmd = NULL;

	SDL_RenderSetClipRect(ui.renderer, NULL);
	SDL_SetRenderDrawColor(ui.renderer, 0xf0, 0xf0, 0xf0, 255);
	SDL_RenderClear(ui.renderer);

	while (mu_next_command(ui.ctx, &cmd)) {
		switch (cmd->type) {
		case MU_COMMAND_TEXT:
			draw_text(cmd->text.str, cmd->text.pos.x,
			    cmd->text.pos.y, cmd->text.color);
			break;
		case MU_COMMAND_RECT:
			draw_rect(cmd->rect.rect, cmd->rect.color);
			break;
		case MU_COMMAND_ICON:
			draw_icon(cmd->icon.id, cmd->icon.rect,
			    cmd->icon.color);
			break;
		case MU_COMMAND_CLIP: {
			mu_Rect r = cmd->clip.rect;
			SDL_Rect rect = { r.x, r.y, r.w, r.h };
			if (r.w >= 0x1000000)
				SDL_RenderSetClipRect(ui.renderer, NULL);
			else
				SDL_RenderSetClipRect(ui.renderer, &rect);
			break;
		}
		}
	}

	SDL_RenderPresent(ui.renderer);
}


static void set_style(void)
{
	static const struct { int id; unsigned rgb; } colors[] = {
		{ MU_COLOR_TEXT,	0x000000 },
		{ MU_COLOR_BORDER,	0x9a9a9a },
		{ MU_COLOR_WINDOWBG,	0xf0f0f0 },
		{ MU_COLOR_TITLEBG,	0xe0e0e0 },
		{ MU_COLOR_TITLETEXT,	0x000000 },
		{ MU_COLOR_PANELBG,	0xfafafa },
		{ MU_COLOR_BUTTON,	0xe2e2e2 },
		{ MU_COLOR_BUTTONHOVER,	0xd2d2d2 },
		{ MU_COLOR_BUTTONFOCUS,	0xc2c2c2 },
		{ MU_COLOR_BASE,	0xffffff },
		{ MU_COLOR_BASEHOVER,	0xf6f6f6 },
		{ MU_COLOR_BASEFOCUS,	0xfffbe6 },
		{ MU_COLOR_SCROLLBASE,	0xe6e6e6 },
		{ MU_COLOR_SCROLLTHUMB,	0xa8a8a8 },
	};
	size_t i;

	for (i = 0; i < sizeof(colors) / sizeof(colors[0]); i++)
		ui.ctx->style->colors[colors[i].id] = mu_color(
		    colors[i].rgb >> 16, (colors[i].rgb >> 8) & 0xff,
		    colors[i].rgb & 0xff, 255);
}


/****************************************************************************/

/*
 *  Widgets
 */

/*  Width of n characters, in output pixels:  */
#define	CH(n)		((n) * ui.font_w)

/*  The height of a row of widgets, with the space after it:  */
static int row_height(void)
{
	mu_Style *st = ui.ctx->style;
	return st->size.y + 2 * st->padding + st->spacing;
}


static void row(int n, const int *widths)
{
	mu_layout_row(ui.ctx, n, widths, 0);
}


static void edits_clear(void)
{
	ui.n_edits = 0;
}


static struct edit *edit_for(const void *key, const char *value)
{
	int i;

	for (i = 0; i < ui.n_edits; i++)
		if (ui.edits[i].key == key)
			return &ui.edits[i];
	if (ui.n_edits >= MAX_EDITS)
		edits_clear();
	struct edit *e = &ui.edits[ui.n_edits ++];
	e->key = key;
	snprintf(e->buf, sizeof(e->buf), "%s", value != NULL ? value : "");
	return e;
}


static void edit_sync(const void *key, const char *value)
{
	int i;

	for (i = 0; i < ui.n_edits; i++) {
		if (ui.edits[i].key == key) {
			snprintf(ui.edits[i].buf, sizeof(ui.edits[i].buf),
			    "%s", value != NULL ? value : "");
			return;
		}
	}
}


static void format_drive_model_label(const struct mc_drive_model *m,
	char *buf, size_t len)
{
	if (m->sectors > 0) {
		double mb = (double) m->sectors * 512.0 / 1000000.0;
		if (mb >= 1000.0)
			snprintf(buf, len, "%s (%.1f GB)", m->name,
			    mb / 1000.0);
		else
			snprintf(buf, len, "%s (%i MB)", m->name,
			    (int) (mb + 0.5));
	} else {
		snprintf(buf, len, "%s", m->name);
	}
}


/*  A text field for a string of the configuration:  */
static void text_field(char **field)
{
	struct edit *e = edit_for(field, *field);

	if (mu_textbox_ex(ui.ctx, e->buf, sizeof(e->buf), 0) & MU_RES_CHANGE)
		machine_config_set(field, e->buf);
}


/*  A text field for a number:  */
static void int_field(int *field)
{
	char value[40];
	struct edit *e;

	snprintf(value, sizeof(value), "%i", *field);
	e = edit_for(field, value);
	if (mu_textbox_ex(ui.ctx, e->buf, sizeof(e->buf), 0) & MU_RES_CHANGE)
		*field = atoi(e->buf);
}


/*  A text field for SMP host threads ("" = default, "auto", or 1..64):  */
static void threads_field(int *field)
{
	char value[40];
	struct edit *e;

	if (*field < 0)
		snprintf(value, sizeof(value), "auto");
	else if (*field == 0)
		value[0] = '\0';
	else
		snprintf(value, sizeof(value), "%i", *field);
	e = edit_for(field, value);
	if (mu_textbox_ex(ui.ctx, e->buf, sizeof(e->buf), 0) & MU_RES_CHANGE) {
		const char *s = e->buf;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '\0' || strcasecmp(s, "default") == 0) {
			*field = 0;
		} else if (strcasecmp(s, "auto") == 0) {
			*field = -1;
		} else {
			char *end = NULL;
			long n = strtol(s, &end, 10);
			if (end != s &&
			    (*end == '\0' || *end == ' ' || *end == '\t')) {
				if (n <= 0)
					*field = 0;
				else if (n > 64)
					*field = 64;
				else
					*field = (int) n;
			}
		}
	}
}


static void check(const char *label, bool *field)
{
	int v = *field;

	/*  (mu_checkbox() can't tell checkboxes apart by themselves.)  */
	mu_push_id(ui.ctx, &field, sizeof(field));
	if (mu_checkbox(ui.ctx, label, &v))
		*field = v != 0;
	mu_pop_id(ui.ctx);
}


/*
 *  A drop-down list: a button that shows the choice made, and opens the
 *  list of choices under it (scrolling, if there are many).  Returns true if
 *  a choice was made.  If *sel isn't one of them, "Choose..." is shown.
 */
static bool list_item(const void *id_data, int id_len, const char *label,
	bool selected);

#define	DROPDOWN_ROWS	14
static bool dropdown(const char *name, const char **labels, int n, int *sel)
{
	mu_Context *ctx = ui.ctx;
	mu_Container *cnt;
	mu_Rect r, tr;
	mu_Id id;
	bool changed = false;
	int i, step = row_height();

	mu_push_id(ctx, name, (int) strlen(name));
	id = mu_get_id(ctx, "!button", 7);
	r = mu_layout_next(ctx);
	mu_update_control(ctx, id, r, 0);
	cnt = mu_get_container(ctx, "!list");

	/*  (A container is created open; only the list opened here is.)  */
	if (cnt != ui.open_list)
		cnt->open = 0;

	if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) {
		if (cnt->open && ui.open_list == cnt)
			cnt->open = 0;
		else if (n > 0) {
			int h = (n < DROPDOWN_ROWS ? n : DROPDOWN_ROWS) * step +
			    ctx->style->padding * 2 - ctx->style->spacing;
			mu_open_popup(ctx, "!list");
			cnt->rect = mu_rect(r.x, r.y + r.h, r.w, h);
			if (cnt->rect.y + h > ui.out_h && r.y - h >= 0)
				cnt->rect.y = r.y - h;
			cnt->scroll = mu_vec2(0, *sel > 2 && *sel < n ?
			    (*sel - 2) * step : 0);
			ui.open_list = cnt;
		}
	}

	mu_draw_control_frame(ctx, id, r, MU_COLOR_BUTTON, 0);
	tr = r;
	tr.w -= r.h;
	mu_push_clip_rect(ctx, tr);
	mu_draw_control_text(ctx, *sel >= 0 && *sel < n ? labels[*sel] :
	    "Choose...", tr, MU_COLOR_TEXT, 0);
	mu_pop_clip_rect(ctx);
	mu_draw_icon(ctx, MU_ICON_MAX, mu_rect(r.x + r.w - r.h, r.y, r.h, r.h),
	    ctx->style->colors[MU_COLOR_TEXT]);

	if (mu_begin_window_ex(ctx, "!list", mu_rect(0, 0, 0, 0),
	    MU_OPT_POPUP | MU_OPT_NORESIZE | MU_OPT_NOTITLE | MU_OPT_CLOSED)) {
		int full[1] = { -1 };
		row(1, full);
		for (i = 0; i < n; i++)
			if (list_item(&labels[i], sizeof(labels[i]), labels[i],
			    i == *sel)) {
				*sel = i;
				changed = true;
				cnt->open = 0;
			}
		mu_end_window(ctx);
	}
	mu_pop_id(ctx);
	return changed;
}


/*  An item in a list, highlighted if selected.  Returns true if clicked.  */
static bool list_item(const void *id_data, int id_len, const char *label,
	bool selected)
{
	mu_Context *ctx = ui.ctx;
	mu_Id id = mu_get_id(ctx, id_data, id_len);
	mu_Rect r = mu_layout_next(ctx);
	bool clicked;

	mu_update_control(ctx, id, r, 0);
	clicked = ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id;
	if (selected) {
		mu_Vec2 pos;
		mu_draw_rect(ctx, r, mu_color(0x2f, 0x5f, 0xb3, 255));
		pos.x = r.x + ctx->style->padding;
		pos.y = r.y + (r.h - ui.font_h) / 2;
		mu_push_clip_rect(ctx, r);
		mu_draw_text(ctx, NULL, label, -1, pos,
		    mu_color(255, 255, 255, 255));
		mu_pop_clip_rect(ctx);
	} else {
		if (ctx->hover == id)
			mu_draw_rect(ctx, r, mu_color(0xe4, 0xec, 0xf8, 255));
		mu_draw_control_text(ctx, label, r, MU_COLOR_TEXT, 0);
	}
	return clicked;
}


/****************************************************************************/

/*
 *  File choosers
 */

static void picked(struct machine *m, const char *path, void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path != NULL && ui.pick_field != NULL) {
		/*  (Relative to the machine's folder, or for a ROM image, to
		    a ROM folder, if it is in one.)  */
		char *p = machine_config_normalize(ui.cfg, path, ui.pick_rom);
		machine_config_set(ui.pick_field, p);
		free(p);
		edits_clear();
	}
	ui.pick_field = NULL;
}


/*  Where a file chooser starts: where the last one was used.  */
static const char *start_dir(void)
{
	if (appdirs_last_dir() != NULL)
		return appdirs_last_dir();
	if (ui.cfg != NULL && ui.cfg->dir != NULL)
		return ui.cfg->dir;
	return appdirs_machines_dir();
}


/*  Lets the user choose a file for a field of the configuration:  */
static void pick_file(char **field, const char *title, bool rom)
{
	ui.pick_field = field;
	ui.pick_rom = rom;
	ui.pick_open = true;
	display_choose_file(NULL, title, start_dir(), picked, NULL);
	if (!display_chooser_open())
		ui.pick_open = false;
}


/*  A file name field, with a Browse button:  */
/*  Says where a ROM image given by name was found, or that it wasn't:  */
static void rom_found(const char *name)
{
	struct stat st;
	char *f, *zip, buf[1200];

	if (name == NULL || name[0] == '\0')
		return;
	f = machine_config_find_rom(ui.cfg, name, &zip);
	if (zip != NULL)
		snprintf(buf, sizeof(buf), "(in %s)", zip);
	else if (stat(f, &st) == 0)
		snprintf(buf, sizeof(buf), "(%s)", f);
	else
		snprintf(buf, sizeof(buf), "(not found in the machine's folder, "
		    "or in the ROM folders under Settings)");
	free(f);
	free(zip);
	int full[1] = { -1 };
	row(1, full);
	mu_label(ui.ctx, buf);
}


static void file_field(char **field, const char *title, bool clear_button,
	bool rom)
{
	int widths[3] = { -CH(clear_button ? 20 : 10), CH(9), CH(8) };

	mu_push_id(ui.ctx, &field, sizeof(field));
	row(clear_button ? 3 : 2, widths);
	text_field(field);
	if (mu_button(ui.ctx, "Browse..."))
		pick_file(field, title, rom);
	if (clear_button && mu_button(ui.ctx, "Clear")) {
		machine_config_set(field, "");
		edits_clear();
	}
	mu_pop_id(ui.ctx);
}


/****************************************************************************/

/*
 *  The list of machines
 */

static void list_free(void)
{
	int i;

	for (i = 0; i < ui.n_recent; i++) {
		free(ui.recent[i]);
		machine_config_free(ui.recent_cfg[i]);
		free(ui.recent_err[i]);
	}
	free(ui.recent);
	free(ui.recent_cfg);
	free(ui.recent_err);
	ui.recent = NULL;
	ui.recent_cfg = NULL;
	ui.recent_err = NULL;
	ui.n_recent = 0;
}


static void list_load(const char *select_path)
{
	int i;

	list_free();
	ui.n_recent = vm_bundle_discover(NULL, &ui.recent);
	CHECK_ALLOCATION(ui.recent_cfg = (struct machine_config **) calloc(
	    ui.n_recent + 1, sizeof(struct machine_config *)));
	CHECK_ALLOCATION(ui.recent_err = (char **) calloc(ui.n_recent + 1,
	    sizeof(char *)));
	for (i = 0; i < ui.n_recent; i++)
		ui.recent_cfg[i] = machine_config_load(ui.recent[i],
		    &ui.recent_err[i]);

	if (ui.selected >= ui.n_recent)
		ui.selected = ui.n_recent - 1;
	if (ui.selected < 0)
		ui.selected = 0;
	for (i = 0; select_path != NULL && i < ui.n_recent; i++)
		if (strcmp(ui.recent[i], select_path) == 0)
			ui.selected = i;
}


static void open_editor(struct machine_config *c, bool is_new)
{
	int i;

	machine_config_free(ui.cfg);
	ui.cfg = c;
	ui.is_new = is_new;
	ui.fresh = false;
	ui.open_list = NULL;

	ui.page = PAGE_GENERAL;
	ui.start_after_save = false;
	ui.custom_tap = false;
	for (i = 0; i < 64; i++) {
		ui.disk_mb[i] = DEFAULT_DISK_MB;
		ui.custom[i] = false;
	}
	edits_clear();
	ui.screen = SCREEN_EDITOR;
	free(ui.message);
	ui.message = NULL;
}


static void opened(struct machine *m, const char *path, void *data)
{
	char *err;
	struct machine_config *c;

	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	c = machine_config_load(path, &err);
	if (c == NULL) {
		set_message(true, "%s", err);
		free(err);
		return;
	}
	appdirs_add_recent(c->path);
	list_load(c->path);
	machine_config_free(c);
	set_message(false, "Added %s", path);
}


/*  Starts a machine: checks it, and returns it from config_ui_run():  */
static void start(struct machine_config *c)
{
	char *err = machine_config_check(c);

	if (err != NULL) {
		set_message(true, "Can't start: %s", err);
		free(err);
		return;
	}
	if (c->path != NULL)
		appdirs_add_recent(c->path);
	ui.result = machine_config_copy(c);
}


static void new_machine(const char *path);
static void open_wizard(void);
static void open_clone(const struct machine_config *c);
static void open_settings(enum settings_tab tab, enum screen return_to);
static void open_export(const struct machine_config *c);

static void screen_list(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *sel = ui.selected < ui.n_recent ?
	    ui.recent_cfg[ui.selected] : NULL;
	int i;

	int cols[2] = { CH(40), -1 };
	mu_layout_row(ctx, 2, cols, -row_height() * 2 - ctx->style->padding);

	/*  The machines:  */
	mu_begin_panel(ctx, "machines");
	int full[1] = { -1 };
	row(1, full);
	if (ui.n_recent == 0) {
		mu_label(ctx, "No machines yet.");
		mu_text(ctx, "Create one with New Machine..., or add an "
		    "existing machine.json with Open....");
	}
	for (i = 0; i < ui.n_recent; i++) {
		const char *name = ui.recent_cfg[i] != NULL &&
		    ui.recent_cfg[i]->name[0] ? ui.recent_cfg[i]->name :
		    ui.recent[i];
		if (list_item(&ui.recent[i], sizeof(ui.recent[i]), name,
		    i == ui.selected))
			ui.selected = i;
	}
	mu_end_panel(ctx);

	/*  Details of the selected one:  */
	mu_begin_panel(ctx, "details");
	row(1, full);
	if (ui.selected < ui.n_recent) {
		if (sel != NULL) {
			char *summary = machine_config_summary(sel);
			mu_label(ctx, sel->name[0] ? sel->name : "(no name)");
			mu_text(ctx, summary);
			free(summary);
		} else {
			mu_label(ctx, "Can't read this configuration:");
			mu_text(ctx, ui.recent_err[ui.selected]);
		}
		mu_label(ctx, "");
		mu_text(ctx, ui.recent[ui.selected]);
	}
	mu_end_panel(ctx);

	/*  The buttons:  */
	int bw[9] = { CH(16), CH(10), CH(8), CH(10), CH(11), CH(9), CH(13),
	    -CH(12), -1 };
	row(9, bw);
	if (mu_button(ctx, "New Machine..."))
		open_wizard();
	if (mu_button(ctx, "Open...")) {
		ui.pick_open = true;
		display_choose_file(NULL, "Open a machine configuration "
		    "(machine.json)", appdirs_last_dir() != NULL ?
		    appdirs_last_dir() : appdirs_machines_dir(), opened, NULL);
		if (!display_chooser_open())
			ui.pick_open = false;
	}
	if (mu_button(ctx, "Edit") && sel != NULL)
		open_editor(machine_config_copy(sel), false);
	if (mu_button(ctx, "Clone...") && sel != NULL && sel->path != NULL)
		open_clone(sel);
	if (mu_button(ctx, "Export...") && sel != NULL)
		open_export(sel);
	if (mu_button(ctx, "Forget") && ui.selected < ui.n_recent) {
		appdirs_remove_recent(ui.recent[ui.selected]);
		list_load(NULL);
		set_message(false, "Removed from recent list (bundles in "
		    "Machines folder stay listed)");
	}
	if (mu_button(ctx, "Settings..."))
		open_settings(SETTINGS_FOLDERS, SCREEN_LIST);
	mu_label(ctx, "");
	if (mu_button(ctx, "Start") && sel != NULL)
		start(sel);
}


/****************************************************************************/

/*
 *  The settings: folders, per-host network profiles, and terminal defaults
 */

static void bridge_field_for(char **tapdev, bool *custom_tap);

static void rom_dirs_free(void)
{
	int i;

	for (i = 0; i < ui.n_rom_dirs; i++)
		free(ui.rom_dirs[i]);
	free(ui.rom_dirs);
	ui.rom_dirs = NULL;
	ui.n_rom_dirs = 0;
}

static void settings_profiles_free(void)
{
	appdirs_free_net_profiles(ui.n_net_profiles, ui.net_profiles);
	ui.net_profiles = NULL;
	ui.n_net_profiles = 0;
	if (ui.edit_profile_valid) {
		host_net_profile_free(&ui.edit_profile);
		ui.edit_profile_valid = false;
	}
}

static void settings_state_free(void)
{
	rom_dirs_free();
	settings_profiles_free();
	free(ui.term_def_size);
	ui.term_def_size = NULL;
	free(ui.term_def_theme);
	ui.term_def_theme = NULL;
}

static void settings_load_edit_profile(int idx)
{
	if (ui.edit_profile_valid) {
		host_net_profile_free(&ui.edit_profile);
		ui.edit_profile_valid = false;
	}
	if (idx >= 0 && idx < ui.n_net_profiles) {
		host_net_profile_copy(&ui.edit_profile, &ui.net_profiles[idx]);
		ui.edit_profile_valid = true;
		ui.edit_profile_is_new = false;
		ui.edit_profile_custom_tap = false;
		ui.sel_profile = idx;
	}
	edits_clear();
}

static void settings_reload_profiles(const char *select_id)
{
	int i, sel = 0;

	settings_profiles_free();
	ui.n_net_profiles = appdirs_net_profiles(&ui.net_profiles);
	if (select_id != NULL) {
		for (i = 0; i < ui.n_net_profiles; i++) {
			if (strcmp(ui.net_profiles[i].id, select_id) == 0) {
				sel = i;
				break;
			}
		}
	}
	settings_load_edit_profile(sel);
}

static void rom_dirs_save(void)
{
	appdirs_set_rom_dirs(ui.n_rom_dirs, ui.rom_dirs);
}

static void open_settings(enum settings_tab tab, enum screen return_to)
{
	char **dirs;
	int n = appdirs_rom_dirs(&dirs), i;

	/*  (The first is the common folder, which isn't edited here.)  */
	rom_dirs_free();
	for (i = 0; i < n; i++) {
		if (i > 0)
			machine_config_add_string(&ui.n_rom_dirs,
			    &ui.rom_dirs, dirs[i]);
		free(dirs[i]);
	}
	free(dirs);

	settings_reload_profiles(appdirs_default_net_profile());

	free(ui.term_def_size);
	free(ui.term_def_theme);
	ui.term_def_size = NULL;
	ui.term_def_theme = NULL;
	appdirs_get_terminal_defaults(&ui.term_def_size, &ui.term_def_theme,
	    &ui.term_def_bs_del);

	edits_clear();
	free(ui.message);
	ui.message = NULL;
	ui.settings_tab = tab;
	ui.settings_from = return_to;
	ui.screen = SCREEN_SETTINGS;
}

/*  A folder was chosen in Settings:
 *    -4: machines_dir, -3: media_dir, -2: roms_dir, -1: new rom_dir, >=0: rom_dirs[i]
 */
static void rom_dir_picked(struct machine *m, const char *path, void *data)
{
	int i = (int) (intptr_t) data - 1;

	(void) m;
	ui.pick_open = false;
	if (path == NULL)
		return;
	if (i == -4) {
		appdirs_set_machines_dir(path);
		return;
	}
	if (i == -3) {
		appdirs_set_media_dir(path);
		return;
	}
	if (i == -2) {
		appdirs_set_roms_dir(path);
		return;
	}
	if (i >= 0 && i < ui.n_rom_dirs)
		machine_config_set(&ui.rom_dirs[i], path);
	else
		machine_config_add_string(&ui.n_rom_dirs, &ui.rom_dirs, path);
	edits_clear();
	rom_dirs_save();
}

static void pick_settings_dir(int i, const char *title)
{
	ui.pick_open = true;
	display_choose_folder(NULL, title, NULL, rom_dir_picked,
	    (void *) (intptr_t) (i + 1));
	if (!display_chooser_open())
		ui.pick_open = false;
}

static void pick_rom_dir(int i)
{
	pick_settings_dir(i, "Choose a folder with ROM images");
}

static void profile_summary_text(const struct host_net_profile *p,
	char *buf, size_t len)
{
	if (p->disconnected || (!p->net_nat && !p->net_tap &&
	    !p->net_udp.enabled && !p->net_l2tp.enabled)) {
		snprintf(buf, len, "Isolated (disconnected)");
		return;
	}
	if (p->net_tap) {
		snprintf(buf, len, "Tap: %s",
		    p->net_tapdev[0] ? p->net_tapdev : "(unset)");
		return;
	}
	buf[0] = '\0';
	if (p->net_nat)
		snprintf(buf, len, "NAT %s", p->net_nat_net);
	if (p->net_udp.enabled)
		snprintf(buf + strlen(buf), len - strlen(buf), "%sUDP :%i",
		    buf[0] ? " + " : "", p->net_udp.local_port);
	if (p->net_l2tp.enabled)
		snprintf(buf + strlen(buf), len - strlen(buf), "%sL2TPv3 :%i",
		    buf[0] ? " + " : "", p->net_l2tp.local_port);
}

static int profile_mode_index(const struct host_net_profile *p)
{
	if (p->disconnected || (!p->net_nat && !p->net_tap &&
	    !p->net_udp.enabled && !p->net_l2tp.enabled))
		return 6;
	if (p->net_tap)
		return 1;
	if (p->net_nat && p->net_udp.enabled)
		return 4;
	if (p->net_nat && p->net_l2tp.enabled)
		return 5;
	if (p->net_udp.enabled)
		return 2;
	if (p->net_l2tp.enabled)
		return 3;
	return 0;
}

static void profile_set_mode(struct host_net_profile *p, int mode)
{
	p->disconnected = (mode == 6);
	p->net_nat = (mode == 0 || mode == 4 || mode == 5);
	p->net_tap = (mode == 1);
	p->net_udp.enabled = (mode == 2 || mode == 4);
	p->net_l2tp.enabled = (mode == 3 || mode == 5);
	if (p->net_udp.enabled && p->net_udp.local_port == 0 &&
	    p->net_udp.n_remotes == 0)
		machine_config_add_string(&p->net_udp.n_remotes,
		    &p->net_udp.remotes, "localhost:15001");
	if (p->net_l2tp.enabled && p->net_l2tp.local_port == 0 &&
	    p->net_l2tp.n_remotes == 0)
		machine_config_add_string(&p->net_l2tp.n_remotes,
		    &p->net_l2tp.remotes, "localhost:1701");
}

static void settings_folders(void)
{
	mu_Context *ctx = ui.ctx;
	int full[1] = { -1 };
	int cw[4] = { CH(18), -CH(22), CH(11), CH(9) };
	int i;

	row(1, full);
	mu_label(ctx, "Machine & media folders");
	row(4, cw);
	mu_label(ctx, "Machines folder:");
	mu_label(ctx, appdirs_machines_dir());
	if (mu_button(ctx, "Browse..."))
		pick_settings_dir(-4, "Choose default folder for new machines");
	if (mu_button(ctx, "Default"))
		appdirs_set_machines_dir(NULL);

	mu_push_id(ctx, "media_dir", 9);
	row(4, cw);
	mu_label(ctx, "Install media:");
	mu_label(ctx, appdirs_media_dir() != NULL ? appdirs_media_dir() :
	    "(not set)");
	if (mu_button(ctx, "Browse..."))
		pick_settings_dir(-3, "Choose default folder for install media");
	if (mu_button(ctx, "Clear"))
		appdirs_set_media_dir(NULL);
	mu_pop_id(ctx);

	row(1, full);
	mu_label(ctx, "");
	mu_label(ctx, "ROM images");
	mu_text(ctx, "A ROM image given by name (e.g. a system ROM, or an "
	    "option ROM) is looked for in the machine's folder, then in the "
	    "common ROM folder, the other folders listed here, and the "
	    "installed and MAME ROM folders.  \"set/file\" is also found in "
	    "set.zip, as in MAME's ROM sets.");
	mu_label(ctx, "");

	mu_push_id(ctx, "roms_dir", 8);
	row(4, cw);
	mu_label(ctx, "Common folder:");
	mu_label(ctx, appdirs_roms_dir());
	if (mu_button(ctx, "Browse..."))
		pick_rom_dir(-2);
	if (mu_button(ctx, "Default"))
		appdirs_set_roms_dir(NULL);
	mu_pop_id(ctx);

	for (i = 0; i < ui.n_rom_dirs; i++) {
		int w[4] = { CH(18), -CH(22), CH(11), CH(9) };
		mu_push_id(ctx, &i, sizeof(i));
		row(4, w);
		mu_label(ctx, i == 0 ? "Other folders:" : "");
		{
			struct edit *e = edit_for(&ui.rom_dirs[i],
			    ui.rom_dirs[i]);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE) {
				machine_config_set(&ui.rom_dirs[i], e->buf);
				rom_dirs_save();
			}
		}
		if (mu_button(ctx, "Browse..."))
			pick_rom_dir(i);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_string(&ui.n_rom_dirs,
			    &ui.rom_dirs, i);
			edits_clear();
			rom_dirs_save();
			mu_pop_id(ctx);
			break;
		}
		mu_pop_id(ctx);
	}
	int aw[2] = { CH(18), CH(14) };
	row(2, aw);
	mu_label(ctx, "");
	if (mu_button(ctx, "Add folder..."))
		pick_rom_dir(-1);

	/*  The others searched ($GXEMUL_ROM_PATH, installed, and MAME's):  */
	{
		char **dirs;
		int n = appdirs_rom_search_path(&dirs), j, shown = 0;
		int ow[2] = { CH(18), -1 };

		row(2, ow);
		for (i = 0; i < n; i++) {
			char *mine = NULL;
			bool listed = false;
			for (j = -1; j < ui.n_rom_dirs && !listed; j++) {
				free(mine);
				mine = machine_config_clean_path(j < 0 ?
				    appdirs_roms_dir() : ui.rom_dirs[j]);
				listed = strcmp(mine, dirs[i]) == 0;
			}
			free(mine);
			if (!listed) {
				mu_label(ctx, shown++ == 0 ? "Also searched:" :
				    "");
				mu_label(ctx, dirs[i]);
			}
			free(dirs[i]);
		}
		free(dirs);
	}
}

static void settings_network(void)
{
	mu_Context *ctx = ui.ctx;
	static const char *mode_labels[] = {
		"NAT (Simulated Gateway)",
		"Tap / Host Interface",
		"UDP (Raw Ethernet)",
		"L2TPv3 over UDP",
		"NAT + UDP",
		"NAT + L2TPv3",
		"Isolated (Disconnected)"
	};
	const char *def_id = appdirs_default_net_profile();
	int full[1] = { -1 };
	int lw[2] = { CH(20), -1 };
	int i;

	row(1, full);
	mu_text(ctx, "Named host network profiles let virtual machines stay "
	    "portable across hosts.  A machine using \"default\" picks the "
	    "host default profile below.");

	/*  Profile list:  */
	mu_layout_row(ctx, 1, full, row_height() * 5);
	mu_begin_panel(ctx, "net_profile_list");
	for (i = 0; i < ui.n_net_profiles; i++) {
		char line[300], sum[120];
		bool is_def = strcmp(ui.net_profiles[i].id, def_id) == 0;

		profile_summary_text(&ui.net_profiles[i], sum, sizeof(sum));
		snprintf(line, sizeof(line), "%s%s [%s]  --  %s",
		    is_def ? "* " : "  ",
		    ui.net_profiles[i].label[0] ? ui.net_profiles[i].label :
		    ui.net_profiles[i].id,
		    ui.net_profiles[i].id, sum);
		row(1, full);
		if (list_item(&ui.net_profiles[i], sizeof(ui.net_profiles[i]),
		    line, !ui.edit_profile_is_new && ui.sel_profile == i))
			settings_load_edit_profile(i);
	}
	mu_end_panel(ctx);

	{
		int bw[4] = { CH(15), CH(17), CH(14), -1 };
		row(4, bw);
		if (mu_button(ctx, "New Profile")) {
			if (ui.edit_profile_valid)
				host_net_profile_free(&ui.edit_profile);
			host_net_profile_init(&ui.edit_profile);
			machine_config_set(&ui.edit_profile.id, "custom");
			machine_config_set(&ui.edit_profile.label,
			    "Custom Network");
			ui.edit_profile.net_nat = true;
			ui.edit_profile_valid = true;
			ui.edit_profile_is_new = true;
			ui.edit_profile_custom_tap = false;
			edits_clear();
		}
		if (mu_button(ctx, "Set as Default") &&
		    !ui.edit_profile_is_new &&
		    ui.sel_profile >= 0 &&
		    ui.sel_profile < ui.n_net_profiles) {
			appdirs_set_default_net_profile(
			    ui.net_profiles[ui.sel_profile].id);
			set_message(false, "Default network profile set to "
			    "\"%s\"", ui.net_profiles[ui.sel_profile].id);
		}
		if (mu_button(ctx, "Delete") && !ui.edit_profile_is_new &&
		    ui.sel_profile >= 0 &&
		    ui.sel_profile < ui.n_net_profiles) {
			const char *id = ui.net_profiles[ui.sel_profile].id;
			bool was_builtin =
			    ui.net_profiles[ui.sel_profile].builtin;
			if (appdirs_delete_net_profile(id)) {
				set_message(false, was_builtin ?
				    "Reset \"%s\" to built-in default" :
				    "Deleted profile \"%s\"", id);
				settings_reload_profiles(NULL);
			} else if (was_builtin) {
				set_message(false,
				    "Built-in profile \"%s\" cannot be deleted",
				    id);
			}
		}
		mu_label(ctx, "");
	}

	if (!ui.edit_profile_valid)
		return;

	row(1, full);
	mu_label(ctx, "");

	{
		struct host_net_profile *p = &ui.edit_profile;
		int mode = profile_mode_index(p);

		row(2, lw);
		mu_label(ctx, "Profile ID");
		if (ui.edit_profile_is_new)
			text_field(&p->id);
		else
			mu_label(ctx, p->id);

		mu_label(ctx, "Label");
		text_field(&p->label);

		mu_label(ctx, "Mode");
		if (dropdown("prof_mode", mode_labels, 7, &mode)) {
			profile_set_mode(p, mode);
			ui.edit_profile_custom_tap = false;
			edits_clear();
		}

		if (p->net_nat && !p->disconnected) {
			row(2, lw);
			mu_label(ctx, "NAT network");
			text_field(&p->net_nat_net);
			mu_label(ctx, "NAT gateway");
			text_field(&p->net_nat_gateway);
			mu_label(ctx, "TFTP root/file");
			text_field(&p->net_nat_tftp);
			mu_label(ctx, "BOOTP bootfile");
			text_field(&p->net_nat_bootfile);
		}

		if (p->net_tap && !p->disconnected) {
			row(2, lw);
			bridge_field_for(&p->net_tapdev,
			    &ui.edit_profile_custom_tap);
		}

		if ((p->net_udp.enabled || p->net_l2tp.enabled) &&
		    !p->disconnected) {
			bool is_l2tp = p->net_l2tp.enabled;
			struct mc_net_link *l = is_l2tp ? &p->net_l2tp :
			    &p->net_udp;
			int aw[1] = { CH(14) };

			row(2, lw);
			mu_label(ctx, "Local UDP port");
			int_field(&l->local_port);

			row(1, full);
			mu_label(ctx, "Remote hosts (host:port):");
			mu_push_id(ctx, "prof_rem", 8);
			for (i = 0; i < l->n_remotes; i++) {
				int w[2] = { -CH(10), -1 };
				mu_push_id(ctx, &i, sizeof(i));
				row(2, w);
				text_field(&l->remotes[i]);
				if (mu_button(ctx, "Remove")) {
					machine_config_remove_string(
					    &l->n_remotes, &l->remotes, i);
					edits_clear();
					mu_pop_id(ctx);
					break;
				}
				mu_pop_id(ctx);
			}
			mu_pop_id(ctx);
			row(1, aw);
			if (mu_button(ctx, "Add remote")) {
				machine_config_add_string(&l->n_remotes,
				    &l->remotes,
				    is_l2tp ? "localhost:1701" :
				    "localhost:15001");
				edits_clear();
			}

			if (is_l2tp) {
				int session = (int) p->net_l2tp_session;
				row(2, lw);
				mu_label(ctx, "Session ID");
				int_field(&session);
				p->net_l2tp_session = (uint32_t) session;
				mu_label(ctx, "Cookie");
				text_field(&p->net_l2tp_cookie);
				row(1, full);
				check("L2-specific sublayer (sequence numbers)",
				    &p->net_l2tp_counter);
			}
		}

		{
			int sw[2] = { CH(15), -1 };
			row(2, sw);
			if (mu_button(ctx, "Save Profile")) {
				char *err = host_net_profile_check(p);
				if (err != NULL) {
					set_message(true, "%s", err);
					free(err);
				} else if (!appdirs_save_net_profile(p)) {
					set_message(true, "Invalid profile ID "
					    "\"%s\" (use letters, digits, - _ . "
					    "and not \"default\")", p->id);
				} else {
					char *saved_id = strdup(p->id);
					CHECK_ALLOCATION(saved_id);
					set_message(false, "Saved profile "
					    "\"%s\"", saved_id);
					settings_reload_profiles(saved_id);
					free(saved_id);
				}
			}
			mu_label(ctx, "");
		}
	}
}

static void settings_terminal(void)
{
	mu_Context *ctx = ui.ctx;
	static const char *size_labels[] = {
		"80x24", "80x25", "132x24", "132x43"
	};
	const char *tlabels[TERM_THEME_COUNT];
	int full[1] = { -1 };
	int lw[2] = { CH(22), CH(26) };
	int ssel = 1, tsel, i;
	bool changed = false;

	row(1, full);
	mu_text(ctx, "Default appearance used when creating new machines with "
	    "a built-in serial terminal window.");
	mu_label(ctx, "");

	for (i = 0; i < 4; i++)
		if (ui.term_def_size != NULL &&
		    strcasecmp(ui.term_def_size, size_labels[i]) == 0)
			ssel = i;
	tsel = (int) term_theme_from_name(ui.term_def_theme);
	for (i = 0; i < TERM_THEME_COUNT; i++)
		tlabels[i] = term_theme_label((enum term_theme) i);

	row(2, lw);
	mu_label(ctx, "Default size");
	if (dropdown("def_term_size", size_labels, 4, &ssel)) {
		machine_config_set(&ui.term_def_size, size_labels[ssel]);
		changed = true;
	}

	mu_label(ctx, "Default theme");
	if (dropdown("def_term_theme", tlabels, TERM_THEME_COUNT, &tsel)) {
		machine_config_set(&ui.term_def_theme,
		    term_theme_name((enum term_theme) tsel));
		changed = true;
	}

	row(1, full);
	{
		bool was = ui.term_def_bs_del;
		check("Backspace sends DEL (0x7f) by default",
		    &ui.term_def_bs_del);
		if (ui.term_def_bs_del != was)
			changed = true;
	}

	if (changed) {
		appdirs_set_terminal_defaults(ui.term_def_size,
		    ui.term_def_theme, ui.term_def_bs_del);
		set_message(false, "Saved terminal defaults");
	}
}

static void screen_settings(void)
{
	mu_Context *ctx = ui.ctx;
	int full[1] = { -1 };
	int tw[N_SETTINGS_TABS];
	int i;

	for (i = 0; i < N_SETTINGS_TABS; i++)
		tw[i] = CH((int) strlen(settings_tab_names[i]) + 4);
	row(N_SETTINGS_TABS, tw);
	for (i = 0; i < N_SETTINGS_TABS; i++) {
		mu_push_id(ctx, &i, sizeof(i));
		if (list_item(settings_tab_names[i],
		    (int) strlen(settings_tab_names[i]),
		    settings_tab_names[i], (int) ui.settings_tab == i)) {
			ui.settings_tab = (enum settings_tab) i;
			edits_clear();
		}
		mu_pop_id(ctx);
	}

	mu_layout_row(ctx, 1, full, -row_height() * 2 - ctx->style->padding);
	mu_begin_panel(ctx, settings_tab_names[ui.settings_tab]);
	switch (ui.settings_tab) {
	case SETTINGS_FOLDERS:	settings_folders(); break;
	case SETTINGS_NETWORK:	settings_network(); break;
	case SETTINGS_TERMINAL:	settings_terminal(); break;
	default:		break;
	}
	mu_end_panel(ctx);

	int bw[1] = { CH(10) };
	row(1, bw);
	if (mu_button(ctx, "Back")) {
		rom_dirs_save();
		free(ui.message);
		ui.message = NULL;
		if (ui.settings_from == SCREEN_WIZARD && ui.wiz_active)
			vm_wizard_rescan_roms(&ui.wiz);
		ui.screen = ui.settings_from;
	}
}


/****************************************************************************/

/*
 *  New Machine Wizard (4 steps: Template -> Firmware -> Storage -> Summary)
 *  and Clone Virtual Machine dialog
 */

static void wizard_state_free(void)
{
	if (ui.wiz_active) {
		vm_wizard_free(&ui.wiz);
		ui.wiz_active = false;
	}
	free(ui.wiz_search);
	ui.wiz_search = NULL;
}

static void clone_state_free(void)
{
	free(ui.clone_src_json);
	ui.clone_src_json = NULL;
	free(ui.clone_name);
	ui.clone_name = NULL;
	free(ui.clone_dir);
	ui.clone_dir = NULL;
}

static void open_wizard(void)
{
	const struct machine_template *list = NULL;
	int n = machine_templates(&list);

	wizard_state_free();
	vm_wizard_init(&ui.wiz);
	ui.wiz_active = true;
	ui.wiz_step = 0;
	ui.wiz_vendor = 0;
	machine_config_set(&ui.wiz_search, "");
	if (n > 0)
		vm_wizard_select_template(&ui.wiz, &list[0]);

	edits_clear();
	free(ui.message);
	ui.message = NULL;
	ui.screen = SCREEN_WIZARD;
}

static void open_clone(const struct machine_config *c)
{
	char nm[300];
	char *dir;

	clone_state_free();
	machine_config_set(&ui.clone_src_json, c->path);
	snprintf(nm, sizeof(nm), "%s (copy)", c->name[0] ? c->name : "Machine");
	machine_config_set(&ui.clone_name, nm);
	dir = vm_bundle_unique_dir(NULL, nm);
	ui.clone_dir = dir;
	ui.clone_dir_custom = false;
	ui.clone_overlay = false;
	ui.clone_copy_nvram = true;

	edits_clear();
	free(ui.message);
	ui.message = NULL;
	ui.screen = SCREEN_CLONE;
}

static void wiz_dir_picked(struct machine *m, const char *path, void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	vm_wizard_set_dir(&ui.wiz, path);
	edits_clear();
}

static void wiz_rom_picked(struct machine *m, const char *path, void *data)
{
	int idx = (int) (intptr_t) data;

	(void) m;
	ui.pick_open = false;
	if (path == NULL)
		return;
	vm_wizard_set_rom(&ui.wiz, idx, path);
	{
		char *d = strdup(path), *sl;
		if (d != NULL) {
			if ((sl = strrchr(d, '/')) != NULL) {
				*sl = '\0';
				appdirs_set_last_dir(d);
			}
			free(d);
		}
	}
	edits_clear();
}

static void wiz_disk_picked(struct machine *m, const char *path, void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	machine_config_set(&ui.wiz.existing_disk, path);
	{
		char *d = strdup(path), *sl;
		if (d != NULL) {
			if ((sl = strrchr(d, '/')) != NULL) {
				*sl = '\0';
				appdirs_set_last_dir(d);
			}
			free(d);
		}
	}
	edits_clear();
}

static void wiz_media_picked(struct machine *m, const char *path, void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	machine_config_set(&ui.wiz.install_media, path);
	{
		char *d = strdup(path), *sl;
		if (d != NULL) {
			if ((sl = strrchr(d, '/')) != NULL) {
				*sl = '\0';
				appdirs_set_last_dir(d);
			}
			free(d);
		}
	}
	edits_clear();
}

static void clone_dir_picked(struct machine *m, const char *path, void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	machine_config_set(&ui.clone_dir, path);
	ui.clone_dir_custom = true;
	edits_clear();
}

static bool contains_ci(const char *hay, const char *needle)
{
	size_t nlen;

	if (needle == NULL || needle[0] == '\0')
		return true;
	if (hay == NULL || hay[0] == '\0')
		return false;
	nlen = strlen(needle);
	for (; *hay != '\0'; hay++)
		if (strncasecmp(hay, needle, nlen) == 0)
			return true;
	return false;
}

static bool template_matches_filter(const struct machine_template *t,
	int vendor_idx, const char *query)
{
	static const char *const vendors[] = {
		NULL, "DEC", "SGI", "Tektronix", "Motorola", "IBM", "Other"
	};

	if (vendor_idx > 0 && vendor_idx < 7) {
		if (strcasecmp(t->vendor, vendors[vendor_idx]) != 0)
			return false;
	}
	if (query != NULL && query[0] != '\0') {
		return contains_ci(t->name, query) ||
		    contains_ci(t->vendor, query) ||
		    contains_ci(t->arch, query) ||
		    contains_ci(t->default_os_hint, query) ||
		    contains_ci(t->type, query) ||
		    contains_ci(t->model, query) ||
		    contains_ci(t->description, query);
	}
	return true;
}

static void wizard_step_template(void)
{
	static const char *const vendor_labels[] = {
		"All", "DEC", "SGI", "Tektronix", "Motorola", "IBM", "Other"
	};
	mu_Context *ctx = ui.ctx;
	const struct machine_template *list = NULL;
	int n = machine_templates(&list);
	int full[1] = { -1 };
	int vw[7];
	int i;

	for (i = 0; i < 7; i++)
		vw[i] = CH((int) strlen(vendor_labels[i]) + 4);
	row(7, vw);
	for (i = 0; i < 7; i++) {
		mu_push_id(ctx, &i, sizeof(i));
		if (list_item(vendor_labels[i], (int) strlen(vendor_labels[i]),
		    vendor_labels[i], ui.wiz_vendor == i))
			ui.wiz_vendor = i;
		mu_pop_id(ctx);
	}

	{
		int sw[2] = { CH(10), -1 };
		row(2, sw);
		mu_label(ctx, "Search:");
		text_field(&ui.wiz_search);
	}

	{
		int cols[2] = { CH(42), -1 };
		mu_layout_row(ctx, 2, cols, -row_height() * 4 -
		    ctx->style->padding * 2);

		mu_begin_panel(ctx, "wiz_tmpl_list");
		row(1, full);
		for (i = 0; i < n; i++) {
			if (!template_matches_filter(&list[i], ui.wiz_vendor,
			    ui.wiz_search))
				continue;
			if (list_item(&list[i], sizeof(list[i]), list[i].name,
			    ui.wiz.tmpl == &list[i])) {
				vm_wizard_select_template(&ui.wiz, &list[i]);
				edits_clear();
			}
		}
		mu_end_panel(ctx);

		mu_begin_panel(ctx, "wiz_tmpl_info");
		row(1, full);
		if (ui.wiz.tmpl != NULL) {
			const struct machine_template *t = ui.wiz.tmpl;
			char meta[256], hw[256];
			mu_label(ctx, t->name);
			snprintf(meta, sizeof(meta), "%s  |  %s  |  OS: %s",
			    t->vendor, t->arch,
			    t->default_os_hint ? t->default_os_hint : "-");
			mu_label(ctx, meta);
			mu_label(ctx, "");
			mu_text(ctx, t->description);
			mu_label(ctx, "");
			snprintf(hw, sizeof(hw),
			    "Defaults: %i MB RAM, %i CPU%s%s%s",
			    ui.wiz.memory_mb > 0 ? ui.wiz.memory_mb : 0,
			    ui.wiz.ncpus, ui.wiz.ncpus == 1 ? "" : "s",
			    t->has_primary_disk ? ", SCSI/IDE disk" : "",
			    t->n_roms > 0 ? ", real ROM" : ", PROM emulation");
			mu_text(ctx, hw);
		}
		mu_end_panel(ctx);
	}

	{
		int nw[2] = { CH(16), -1 };
		mu_push_id(ctx, "wiz_name", 8);
		row(2, nw);
		mu_label(ctx, "Machine name:");
		{
			struct edit *e = edit_for(&ui.wiz.name, ui.wiz.name);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE) {
				vm_wizard_set_name(&ui.wiz, e->buf);
				if (!ui.wiz.dir_custom)
					edit_sync(&ui.wiz.dir, ui.wiz.dir);
			}
		}
		mu_pop_id(ctx);
	}

	{
		int dw[4] = { CH(16), -CH(22), CH(11), CH(9) };
		mu_push_id(ctx, "wiz_dir", 7);
		row(4, dw);
		mu_label(ctx, "VM folder:");
		{
			struct edit *e = edit_for(&ui.wiz.dir, ui.wiz.dir);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE) {
				vm_wizard_set_dir(&ui.wiz, e->buf);
			}
		}
		if (mu_button(ctx, "Browse...")) {
			ui.pick_open = true;
			display_choose_folder(NULL,
			    "Choose folder for the new virtual machine",
			    appdirs_machines_dir(), wiz_dir_picked, NULL);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
		if (mu_button(ctx, "Default")) {
			vm_wizard_set_dir(&ui.wiz, NULL);
			edit_sync(&ui.wiz.dir, ui.wiz.dir);
		}
		mu_pop_id(ctx);
	}

	{
		int ew[2] = { CH(36), -1 };
		row(2, ew);
		if (mu_button(ctx, "Expert Mode (all machines)..."))
			new_machine(NULL);
		mu_label(ctx, "");
	}
}

static void wizard_step_firmware(void)
{
	mu_Context *ctx = ui.ctx;
	struct vm_wizard *w = &ui.wiz;
	int full[1] = { -1 };
	int i;

	row(1, full);
	mu_label(ctx, "Firmware & ROM images");
	mu_text(ctx, "GXemul searches your ROM folders automatically.  "
	    "By default, ROMs and seed NVRAM are copied into the VM folder "
	    "so the virtual machine stays self-contained.");
	mu_label(ctx, "");

	for (i = 0; i < w->n_roms; i++) {
		struct vm_wizard_rom *r = &w->roms[i];
		char status[512];
		int rw[3] = { -CH(22), CH(11), CH(9) };

		mu_push_id(ctx, &i, sizeof(i));
		row(1, full);
		mu_label(ctx, r->desc->label);
		row(3, rw);
		if (r->found) {
			snprintf(status, sizeof(status), "Found: %s%s",
			    r->path, r->zip_source ? " (in zip)" : "");
		} else if (r->desc->required) {
			snprintf(status, sizeof(status),
			    "Missing (required)%s%s",
			    r->desc->filename[0] ? " — expected " : "",
			    r->desc->filename);
		} else if (r->desc->slot == MC_ROM_SLOT_SYSTEM &&
		    w->supports_prom_emulation) {
			snprintf(status, sizeof(status),
			    "Optional (leave empty for built-in PROM "
			    "emulation)");
		} else {
			snprintf(status, sizeof(status), "Optional (not set)");
		}
		mu_label(ctx, status);
		if (mu_button(ctx, "Browse...")) {
			ui.pick_open = true;
			display_choose_file(NULL, r->desc->label,
			    appdirs_roms_dir(), wiz_rom_picked,
			    (void *) (intptr_t) i);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
		if (mu_button(ctx, "Clear")) {
			vm_wizard_set_rom(w, i, "");
			edits_clear();
		}
		mu_pop_id(ctx);
	}

	row(1, full);
	mu_label(ctx, "");
	check("Copy ROMs and seed NVRAM into VM folder", &w->copy_roms);

	{
		int bw[3] = { CH(24), CH(16), -1 };
		row(3, bw);
		if (mu_button(ctx, "ROM Folder Settings..."))
			open_settings(SETTINGS_FOLDERS, SCREEN_WIZARD);
		if (mu_button(ctx, "Rescan ROMs"))
			vm_wizard_rescan_roms(w);
		mu_label(ctx, "");
	}
}

static void wizard_step_storage(void)
{
	static const char *disk_mode_labels[] = {
		"Create a new blank disk image inside VM folder",
		"Copy an existing disk image into VM folder",
		"Use an existing disk image via temporary overlay",
		"Use an existing disk image in place"
	};
	mu_Context *ctx = ui.ctx;
	struct vm_wizard *w = &ui.wiz;
	const struct machine_template *t = w->tmpl;
	int full[1] = { -1 };
	int lw[2] = { CH(22), -1 };

	if (t->has_primary_disk) {
		int dm = (int) w->disk_mode;
		row(1, full);
		mu_label(ctx, "Primary hard disk");
		row(2, lw);
		mu_label(ctx, "Disk setup");
		if (dropdown("wiz_disk_mode", disk_mode_labels, 4, &dm)) {
			w->disk_mode = (enum vm_wizard_disk_mode) dm;
			edits_clear();
		}

		if (w->disk_mode == VM_DISK_CREATE) {
			const struct mc_drive_model *models = NULL;
			int nm = machine_drive_models(t->type, &models);
			const char *mlabs[32];
			static char mtext[32][64];
			int mi[32], nml = 0, msel = 0, i;

			mlabs[nml] = "Generic SCSI/IDE disk (custom size)";
			mi[nml++] = -1;
			for (i = 0; i < nm && nml < 32; i++) {
				if (models[i].kind != MC_DRIVE_DISK)
					continue;
				format_drive_model_label(&models[i],
				    mtext[nml], sizeof(mtext[nml]));
				mlabs[nml] = mtext[nml];
				mi[nml] = i;
				if (w->disk_model[0] &&
				    strcmp(w->disk_model, models[i].name) == 0)
					msel = nml;
				nml++;
			}

			row(2, lw);
			mu_label(ctx, "Disk size (MB)");
			int_field(&w->disk_mb);
			if (nml > 1) {
				mu_label(ctx, "Drive model");
				if (dropdown("wiz_disk_model", mlabs, nml,
				    &msel)) {
					if (mi[msel] < 0) {
						machine_config_set(
						    &w->disk_model, "");
					} else {
						const struct mc_drive_model *m =
						    &models[mi[msel]];
						machine_config_set(
						    &w->disk_model, m->name);
						if (m->sectors > 0)
							w->disk_mb = (int) (
							    (m->sectors * 512 +
							    524288) / 1048576);
					}
					edits_clear();
				}
			}
		} else {
			int fw[3] = { CH(22), -CH(12), -1 };
			row(3, fw);
			mu_label(ctx, "Existing disk image");
			text_field(&w->existing_disk);
			if (mu_button(ctx, "Browse...")) {
				const char *sd = appdirs_last_dir() ?
				    appdirs_last_dir() : appdirs_machines_dir();
				ui.pick_open = true;
				display_choose_file(NULL,
				    "Choose an existing disk image", sd,
				    wiz_disk_picked, NULL);
				if (!display_chooser_open())
					ui.pick_open = false;
			}
		}
		row(1, full);
		mu_label(ctx, "");
	} else {
		row(1, full);
		mu_text(ctx, "This template does not use a primary hard disk.");
		mu_label(ctx, "");
	}

	if (t->install_media_kind >= 0) {
		int fw[4] = { CH(22), -CH(22), CH(11), CH(9) };
		row(1, full);
		mu_label(ctx, "Installation media (optional)");
		if (t->install_media_hint != NULL)
			mu_text(ctx, t->install_media_hint);
		mu_push_id(ctx, "wiz_media", 9);
		row(4, fw);
		mu_label(ctx, "Media image");
		text_field(&w->install_media);
		if (mu_button(ctx, "Browse...")) {
			const char *sd = appdirs_media_dir() ?
			    appdirs_media_dir() :
			    (appdirs_last_dir() ? appdirs_last_dir() :
			    appdirs_machines_dir());
			ui.pick_open = true;
			display_choose_file(NULL,
			    "Choose installation media image", sd,
			    wiz_media_picked, NULL);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
		if (mu_button(ctx, "Clear")) {
			machine_config_set(&w->install_media, "");
			edits_clear();
		}
		mu_pop_id(ctx);
		row(1, full);
		mu_label(ctx, "(leave empty to insert later from the Media "
		    "menu)");
		if (w->install_media[0] != '\0')
			check("Copy installation media into VM folder",
			    &w->copy_install_media);
	}
}

static void wizard_step_summary(void)
{
	mu_Context *ctx = ui.ctx;
	struct vm_wizard *w = &ui.wiz;
	const struct machine_template *t = w->tmpl;
	int full[1] = { -1 };
	int lw[2] = { CH(22), -1 };
	char line[512];

	row(1, full);
	mu_label(ctx, "Review & Create");
	mu_label(ctx, "");

	row(2, lw);
	mu_label(ctx, "Template");
	mu_label(ctx, t->name);

	mu_push_id(ctx, "sum_name", 8);
	row(2, lw);
	mu_label(ctx, "Machine name");
	{
		struct edit *e = edit_for(&w->name, w->name);
		if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
		    MU_RES_CHANGE) {
			vm_wizard_set_name(w, e->buf);
			if (!w->dir_custom)
				edit_sync(&w->dir, w->dir);
		}
	}
	mu_pop_id(ctx);

	{
		int dw[4] = { CH(22), -CH(22), CH(11), CH(9) };
		mu_push_id(ctx, "sum_dir", 7);
		row(4, dw);
		mu_label(ctx, "VM folder");
		{
			struct edit *e = edit_for(&w->dir, w->dir);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE) {
				vm_wizard_set_dir(w, e->buf);
			}
		}
		if (mu_button(ctx, "Browse...")) {
			ui.pick_open = true;
			display_choose_folder(NULL,
			    "Choose folder for the new virtual machine",
			    appdirs_machines_dir(), wiz_dir_picked, NULL);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
		if (mu_button(ctx, "Default")) {
			vm_wizard_set_dir(w, NULL);
			edit_sync(&w->dir, w->dir);
		}
		mu_pop_id(ctx);
	}

	row(2, lw);
	mu_label(ctx, "Memory (MB)");
	int_field(&w->memory_mb);
	mu_label(ctx, "CPUs");
	int_field(&w->ncpus);

	/*  Display & serial console options:  */
	row(1, full);
	check("Graphics framebuffer window (display, keyboard and mouse)",
	    &w->display_enabled);
	if (w->display_enabled && w->max_gfx_cards > 1) {
		static const char *card_labels[] = { "1", "2", "3" };
		int csel = (w->gfx_cards < 1 ? 1 : w->gfx_cards) - 1;
		row(2, lw);
		mu_label(ctx, "Graphics cards");
		if (dropdown("wiz_gfx_cards", card_labels, w->max_gfx_cards,
		    &csel))
			w->gfx_cards = csel + 1;
	}
	row(1, full);
	check("Built-in serial terminal window", &w->serial_window);
	{
		int np = 0, psel = 0, i;
		const struct term_personality *const *plist =
		    term_personalities(&np);
		const struct term_personality *cur_p =
		    term_find_personality(w->serial_terminal);
		const char *plabels[16];

		if (np > 16)
			np = 16;
		for (i = 0; i < np; i++) {
			plabels[i] = plist[i]->label;
			if (plist[i] == cur_p)
				psel = i;
		}
		row(2, lw);
		mu_label(ctx, "Serial terminal");
		if (dropdown("wiz_term_pers", plabels, np, &psel))
			machine_config_set(&w->serial_terminal,
			    plist[psel]->name);
	}

	/*  Network profile dropdown:  */
	{
		struct host_net_profile *profs = NULL, eff;
		int n_profs = appdirs_net_profiles(&profs);
		const char *plabels[68];
		char *powned[68];
		const char *pids[68];
		char def_label[160];
		int np = 0, psel = 0, i;

		memset(powned, 0, sizeof(powned));
		appdirs_resolve_net_profile("default", &eff);
		snprintf(def_label, sizeof(def_label), "Host Default (%s)",
		    eff.label[0] ? eff.label : eff.id);
		host_net_profile_free(&eff);

		plabels[np] = def_label;
		pids[np++] = "default";
		for (i = 0; i < n_profs && np < 65; i++) {
			char buf[200];
			snprintf(buf, sizeof(buf), "%s [%s]",
			    profs[i].label[0] ? profs[i].label : profs[i].id,
			    profs[i].id);
			CHECK_ALLOCATION(powned[np] = strdup(buf));
			plabels[np] = powned[np];
			pids[np] = profs[i].id;
			if (w->net_enabled &&
			    strcmp(w->net_profile, profs[i].id) == 0)
				psel = np;
			np++;
		}
		plabels[np] = "No network adapter";
		pids[np] = "";
		if (!w->net_enabled)
			psel = np;
		np++;

		mu_label(ctx, "Network");
		if (dropdown("wiz_net_prof", plabels, np, &psel)) {
			if (pids[psel][0] == '\0') {
				w->net_enabled = false;
				machine_config_set(&w->net_profile, "");
			} else {
				w->net_enabled = true;
				machine_config_set(&w->net_profile, pids[psel]);
			}
		}

		for (i = 0; i < np; i++)
			free(powned[i]);
		appdirs_free_net_profiles(n_profs, profs);
	}

	/*  Firmware & storage summary:  */
	row(2, lw);
	mu_label(ctx, "Firmware");
	if (vm_wizard_uses_prom_emulation(w) || w->n_roms == 0)
		mu_label(ctx, "Built-in PROM emulation");
	else {
		snprintf(line, sizeof(line), "%s (%s)",
		    w->roms[0].found ? w->roms[0].path : "Missing ROM",
		    w->copy_roms ? "copied into VM folder" : "referenced");
		mu_label(ctx, line);
	}

	if (t->has_primary_disk) {
		mu_label(ctx, "Primary disk");
		if (w->disk_mode == VM_DISK_CREATE)
			snprintf(line, sizeof(line),
			    "New %i MB sparse disk%s%s",
			    w->disk_mb,
			    w->disk_model[0] ? " (" : "",
			    w->disk_model[0] ? w->disk_model : "");
		else
			snprintf(line, sizeof(line), "%s (%s)",
			    w->existing_disk[0] ? w->existing_disk : "(unset)",
			    w->disk_mode == VM_DISK_COPY ? "copy" :
			    w->disk_mode == VM_DISK_OVERLAY ? "overlay" :
			    "in place");
		if (w->disk_mode == VM_DISK_CREATE && w->disk_model[0])
			strlcat(line, ")", sizeof(line));
		mu_label(ctx, line);
	}

	if (t->install_media_kind >= 0) {
		mu_label(ctx, "Install media");
		mu_label(ctx, w->install_media[0] ? w->install_media :
		    "(none — insert later from Media menu)");
	}
}

static void wizard_finish(bool then_start)
{
	char *json_path = NULL, *err = NULL;

	if (!vm_wizard_create(&ui.wiz, &json_path, &err)) {
		set_message(true, "%s", err ? err : "Could not create VM");
		free(err);
		return;
	}
	list_load(json_path);
	if (then_start) {
		struct machine_config *c = machine_config_load(json_path, &err);
		free(json_path);
		if (c == NULL) {
			set_message(true, "%s", err ? err : "Could not load VM");
			free(err);
			ui.screen = SCREEN_LIST;
			return;
		}
		start(c);
		machine_config_free(c);
		if (ui.result == NULL)
			ui.screen = SCREEN_LIST;
		return;
	}
	set_message(false, "Created %s", json_path);
	free(json_path);
	ui.screen = SCREEN_LIST;
}

static void screen_wizard(void)
{
	static const char *const step_names[4] = {
		"1. Template", "2. Firmware", "3. Storage & Media", "4. Summary"
	};
	mu_Context *ctx = ui.ctx;
	struct vm_wizard *w = &ui.wiz;
	int full[1] = { -1 };
	int sw[4] = { CH(15), CH(15), CH(22), CH(14) };
	int i;

	/*  Step indicator bar:  */
	row(4, sw);
	for (i = 0; i < 4; i++) {
		char lbl[40];
		bool skipped = (i == 1 && !vm_wizard_needs_firmware_step(w));
		snprintf(lbl, sizeof(lbl), "%s%s", step_names[i],
		    skipped ? " (-)" : "");
		mu_push_id(ctx, &i, sizeof(i));
		if (list_item(step_names[i], (int) strlen(step_names[i]), lbl,
		    ui.wiz_step == i) && !skipped) {
			ui.wiz_step = i;
			edits_clear();
		}
		mu_pop_id(ctx);
	}

	mu_layout_row(ctx, 1, full, -row_height() * 2 - ctx->style->padding);
	mu_begin_panel(ctx, "wizard_body");
	switch (ui.wiz_step) {
	case 0:	wizard_step_template(); break;
	case 1:	wizard_step_firmware(); break;
	case 2:	wizard_step_storage(); break;
	default: wizard_step_summary(); break;
	}
	mu_end_panel(ctx);

	if (ui.wiz_step < 3) {
		int bw[4] = { CH(10), CH(10), -CH(12), -1 };
		row(4, bw);
		if (mu_button(ctx, "Cancel")) {
			ui.screen = SCREEN_LIST;
			free(ui.message);
			ui.message = NULL;
		}
		if (ui.wiz_step > 0 && mu_button(ctx, "Back")) {
			ui.wiz_step--;
			if (ui.wiz_step == 1 &&
			    !vm_wizard_needs_firmware_step(w))
				ui.wiz_step = 0;
			edits_clear();
		} else if (ui.wiz_step == 0) {
			mu_label(ctx, "");
		}
		mu_label(ctx, "");
		if (mu_button(ctx, "Next >")) {
			if (ui.wiz_step == 0 && w->tmpl == NULL) {
				set_message(true, "Select a template first");
			} else if (ui.wiz_step == 1 &&
			    !vm_wizard_firmware_ready(w)) {
				set_message(true,
				    "Choose the required firmware ROM image(s) "
				    "first");
			} else {
				free(ui.message);
				ui.message = NULL;
				ui.wiz_step++;
				if (ui.wiz_step == 1 &&
				    !vm_wizard_needs_firmware_step(w))
					ui.wiz_step = 2;
				edits_clear();
			}
		}
	} else {
		int bw[6] = { CH(10), CH(10), CH(26), -CH(30), CH(12), -1 };
		row(6, bw);
		if (mu_button(ctx, "Cancel")) {
			ui.screen = SCREEN_LIST;
			free(ui.message);
			ui.message = NULL;
		}
		if (mu_button(ctx, "Back")) {
			ui.wiz_step = 2;
			edits_clear();
		}
		if (mu_button(ctx, "Customize (Expert Mode)...")) {
			int64_t new_disk_bytes[VM_BUNDLE_MAX_DRIVES];
			char *err = NULL;
			struct machine_config *c = vm_wizard_build_config(w,
			    new_disk_bytes, &err);
			if (c == NULL) {
				set_message(true, "%s", err ? err : "Error");
				free(err);
			} else {
				open_editor(c, true);
				for (i = 0; i < 64 &&
				    i < VM_BUNDLE_MAX_DRIVES; i++) {
					if (new_disk_bytes[i] > 0)
						ui.disk_mb[i] = (int) (
						    (new_disk_bytes[i] +
						    524288) / 1048576);
				}
			}
		}
		mu_label(ctx, "");
		if (mu_button(ctx, "Create"))
			wizard_finish(false);
		if (mu_button(ctx, "Create & Start"))
			wizard_finish(true);
	}
}

static void clone_do(bool then_start)
{
	struct vm_clone_opts opts;
	char *json_path = NULL, *err = NULL;

	memset(&opts, 0, sizeof(opts));
	opts.new_name = ui.clone_name;
	opts.linked_overlay = ui.clone_overlay;
	opts.copy_nvram = ui.clone_copy_nvram;
	opts.register_recent = true;

	if (!vm_bundle_clone(ui.clone_src_json, ui.clone_dir, &opts,
	    &json_path, &err)) {
		set_message(true, "%s", err ? err : "Clone failed");
		free(err);
		return;
	}
	list_load(json_path);
	if (then_start) {
		struct machine_config *c = machine_config_load(json_path, &err);
		free(json_path);
		if (c == NULL) {
			set_message(true, "%s", err ? err : "Could not load VM");
			free(err);
			ui.screen = SCREEN_LIST;
			return;
		}
		start(c);
		machine_config_free(c);
		if (ui.result == NULL)
			ui.screen = SCREEN_LIST;
		return;
	}
	set_message(false, "Cloned to %s", json_path);
	free(json_path);
	ui.screen = SCREEN_LIST;
}

static void screen_clone(void)
{
	mu_Context *ctx = ui.ctx;
	int full[1] = { -1 };
	int lw[2] = { CH(18), -1 };

	mu_layout_row(ctx, 1, full, -row_height() * 2 - ctx->style->padding);
	mu_begin_panel(ctx, "clone_panel");
	row(1, full);
	mu_text(ctx, "Creates a new virtual machine folder with a fresh "
	    "Ethernet MAC address and serial number.");
	mu_label(ctx, "");

	row(2, lw);
	mu_label(ctx, "Source VM:");
	mu_label(ctx, ui.clone_src_json ? ui.clone_src_json : "");

	mu_label(ctx, "New name:");
	{
		struct edit *e = edit_for(&ui.clone_name, ui.clone_name);
		if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
		    MU_RES_CHANGE) {
			machine_config_set(&ui.clone_name, e->buf);
			if (!ui.clone_dir_custom) {
				free(ui.clone_dir);
				ui.clone_dir = vm_bundle_unique_dir(NULL,
				    ui.clone_name);
				edit_sync(&ui.clone_dir, ui.clone_dir);
			}
		}
	}

	{
		int dw[3] = { CH(18), -CH(12), -1 };
		row(3, dw);
		mu_label(ctx, "Target folder:");
		{
			struct edit *e = edit_for(&ui.clone_dir, ui.clone_dir);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE) {
				machine_config_set(&ui.clone_dir, e->buf);
				ui.clone_dir_custom = true;
			}
		}
		if (mu_button(ctx, "Browse...")) {
			ui.pick_open = true;
			display_choose_folder(NULL,
			    "Choose folder for cloned virtual machine",
			    appdirs_machines_dir(), clone_dir_picked, NULL);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
	}

	row(1, full);
	mu_label(ctx, "");
	check("Linked overlay (share source disks via temporary overlay "
	    "instead of copying)", &ui.clone_overlay);
	check("Copy NVRAM file into cloned VM folder", &ui.clone_copy_nvram);
	mu_end_panel(ctx);

	{
		int bw[4] = { CH(10), -CH(28), CH(12), -1 };
		row(4, bw);
		if (mu_button(ctx, "Cancel")) {
			ui.screen = SCREEN_LIST;
			free(ui.message);
			ui.message = NULL;
		}
		mu_label(ctx, "");
		if (mu_button(ctx, "Clone"))
			clone_do(false);
		if (mu_button(ctx, "Clone & Start"))
			clone_do(true);
	}
}


/****************************************************************************/

/*
 *  Exporting a machine to a folder of its own, with its files (each one
 *  copied, referred to where it is, or left out)
 */

static const char *action_labels[] = { "Copy", "Leave in place", "Omit" };


/*  A machine's name as a file name:  */
static void file_name_for(const char *name, char *buf, size_t len)
{
	size_t i;

	snprintf(buf, len, "%s", name[0] ? name : "machine");
	for (i = 0; buf[i] != '\0'; i++)
		if (buf[i] == '/' || buf[i] == '\\' || buf[i] == ':')
			buf[i] = '-';
}


static void size_text(int64_t bytes, char *buf, size_t len)
{
	if (bytes >= (int64_t) 1 << 30)
		snprintf(buf, len, "%.1f GB", bytes / 1073741824.0);
	else if (bytes >= 1 << 20)
		snprintf(buf, len, "%.1f MB", bytes / 1048576.0);
	else
		snprintf(buf, len, "%i KB", (int) ((bytes + 1023) / 1024));
}


/*  A label that, if it is too long, shows the end of the text:  */
static void label_end(const char *text)
{
	mu_Context *ctx = ui.ctx;
	mu_Rect r = mu_layout_next(ctx);
	int room = r.w - 2 * ctx->style->padding;
	const char *p = text;
	char buf[1200];

	snprintf(buf, sizeof(buf), "%s", text);
	while (*p != '\0' && text_width(NULL, buf, -1) > room) {
		p ++;
		while ((*p & 0xc0) == 0x80)
			p ++;
		snprintf(buf, sizeof(buf), "...%s", p);
	}
	mu_draw_control_text(ctx, buf, r, MU_COLOR_TEXT, 0);
}


static void export_close(void)
{
	machine_config_export_free(ui.exporting);
	ui.exporting = NULL;
	machine_config_free_files(ui.n_files, ui.files);
	ui.files = NULL;
	ui.n_files = 0;
	machine_config_free(ui.export_cfg);
	ui.export_cfg = NULL;
	free(ui.export_dir);
	ui.export_dir = NULL;
	if (ui.screen == SCREEN_EXPORT)
		ui.screen = ui.export_from;
}


static void open_export(const struct machine_config *c)
{
	char name[200], *dir, *p;
	int k;

	export_close();
	ui.export_from = ui.screen;
	ui.export_cfg = machine_config_copy(c);
	ui.n_files = machine_config_files(c, &ui.files);

	/*  Next to the machine's own folder, at first:  */
	file_name_for(c->name, name, sizeof(name));
	dir = c->dir != NULL ? machine_config_clean_path(c->dir) : NULL;
	p = dir != NULL ? strrchr(dir, '/') : NULL;
	if (p != NULL && p > dir)
		*p = '\0';
	for (k = 1; ; k++) {
		char *json;
		struct stat st;
		CHECK_ALLOCATION(ui.export_dir = (char *) malloc(strlen(dir !=
		    NULL ? dir : appdirs_machines_dir()) + strlen(name) + 40));
		sprintf(ui.export_dir, k == 1 ? "%s/%s (export)" :
		    "%s/%s (export %i)", dir != NULL ? dir :
		    appdirs_machines_dir(), name, k);
		CHECK_ALLOCATION(json = (char *) malloc(strlen(ui.export_dir) +
		    20));
		sprintf(json, "%s/machine.json", ui.export_dir);
		if (k >= 100 || stat(json, &st) != 0) {
			free(json);
			break;
		}
		free(json);
		free(ui.export_dir);
	}
	free(dir);

	edits_clear();
	ui.open_list = NULL;
	free(ui.message);
	ui.message = NULL;
	ui.screen = SCREEN_EXPORT;
}


static void export_dir_picked(struct machine *m, const char *path,
	void *data)
{
	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;
	machine_config_set(&ui.export_dir, path);
	edits_clear();
}


static void export_go(void)
{
	char *err;

	ui.exporting = machine_config_export_start(ui.export_cfg,
	    ui.export_dir, ui.n_files, ui.files, &err);
	if (ui.exporting == NULL) {
		set_message(true, "%s", err);
		free(err);
		return;
	}
	free(ui.message);
	ui.message = NULL;
}


/*  Copies some more, while exporting (once a frame):  */
static void export_step(void)
{
	char *err, *path;
	int r = machine_config_export_step(ui.exporting, &err);

	if (r == 0)
		return;
	if (r < 0) {
		/*  (What was copied is removed again.)  */
		machine_config_export_free(ui.exporting);
		ui.exporting = NULL;
		set_message(true, "Export failed: %s", err);
		free(err);
		return;
	}

	CHECK_ALLOCATION(path = strdup(machine_config_export_path(
	    ui.exporting)));
	export_close();
	appdirs_add_recent(path);
	list_load(path);
	set_message(false, "Exported to %s", path);
	free(path);
}


static void screen_export(void)
{
	mu_Context *ctx = ui.ctx;
	int full[1] = { -1 };
	int64_t copy_total = 0;
	char buf[1200], size[40];
	bool any_keep = false;
	int i;

	if (ui.exporting != NULL)
		export_step();
	if (ui.screen != SCREEN_EXPORT)
		return;

	mu_layout_row(ctx, 1, full, -row_height() * 3 - ctx->style->padding);
	mu_begin_panel(ctx, "export");
	row(1, full);
	mu_text(ctx, "A copy of the machine, in a folder of its own.  Its "
	    "files are copied into the folder (keeping disk images sparse), "
	    "left where they are (by their name, for a ROM image in a ROM "
	    "folder, or else by their full name), or left out.");
	if (ui.running)
		mu_text(ctx, "The machine is running, so its disk images and "
		    "NVRAM may change while they are copied.  For a "
		    "consistent copy, shut the guest down first (or at least "
		    "sync its disks).");
	mu_label(ctx, "");
	if (ui.n_files == 0)
		mu_label(ctx, "(The machine has no files.)");

	for (i = 0; i < ui.n_files; i++) {
		struct mc_file *f = &ui.files[i];
		int w[3] = { CH(22), -CH(20), -1 };

		mu_push_id(ctx, &f, sizeof(f));
		row(3, w);
		mu_label(ctx, f->label);
		if (f->exists)
			size_text(f->size, size, sizeof(size));
		snprintf(buf, sizeof(buf), "%s  (%s)", f->path, f->exists ?
		    size : "doesn't exist yet");
		label_end(buf);
		if (ui.exporting == NULL)
			dropdown("action", action_labels, 3, &f->action);
		else
			mu_label(ctx, action_labels[f->action]);
		mu_pop_id(ctx);

		if (f->action == MC_EXPORT_COPY)
			copy_total += f->size;
		if (f->action == MC_EXPORT_KEEP)
			any_keep = true;
	}

	if (ui.exporting == NULL && ui.n_files > 1) {
		int aw[3] = { CH(22), CH(12), CH(19) };
		row(3, aw);
		mu_label(ctx, "");
		if (mu_button(ctx, "Copy all"))
			for (i = 0; i < ui.n_files; i++)
				ui.files[i].action = MC_EXPORT_COPY;
		if (mu_button(ctx, "Leave all in place"))
			for (i = 0; i < ui.n_files; i++)
				ui.files[i].action = MC_EXPORT_KEEP;
	}
	mu_end_panel(ctx);

	/*  Where to:  */
	int fw[3] = { CH(10), -CH(10), -1 };
	row(3, fw);
	mu_label(ctx, "Folder:");
	if (ui.exporting == NULL) {
		text_field(&ui.export_dir);
		if (mu_button(ctx, "Browse...")) {
			char name[200];
			file_name_for(ui.export_cfg->name, name, sizeof(name));
			ui.pick_open = true;
			display_choose_new_file(NULL, "Export the machine to "
			    "(a new folder)", start_dir(), name,
			    export_dir_picked, NULL);
			if (!display_chooser_open())
				ui.pick_open = false;
		}
	} else {
		label_end(ui.export_dir);
		mu_label(ctx, "");
	}

	/*  How it goes:  */
	row(1, full);
	if (ui.exporting != NULL) {
		int64_t done, total;
		const char *cur;
		char d[40], t[40];
		machine_config_export_progress(ui.exporting, &done, &total,
		    &cur);
		size_text(done, d, sizeof(d));
		size_text(total, t, sizeof(t));
		snprintf(buf, sizeof(buf), "Copying %s (%s of %s)...",
		    cur != NULL ? cur : "", d, t);
		mu_label(ctx, buf);
	} else if (ui.pick_open)
		mu_label(ctx, "Waiting for the file chooser...");
	else if (ui.message != NULL)
		mu_label(ctx, ui.message);
	else {
		size_text(copy_total, size, sizeof(size));
		snprintf(buf, sizeof(buf), "%s to copy%s", size, any_keep ?
		    "; the files left in place are referred to by their "
		    "full name, unless they are in a ROM folder" : "");
		mu_label(ctx, buf);
	}

	int bw[3] = { CH(10), -CH(12), -1 };
	row(3, bw);
	if (mu_button(ctx, "Cancel")) {
		export_close();
		if (ui.screen == SCREEN_LIST) {
			free(ui.message);
			ui.message = NULL;
		}
		return;
	}
	mu_label(ctx, "");
	if (ui.exporting == NULL && mu_button(ctx, "Export"))
		export_go();
}


/****************************************************************************/

/*
 *  The editor
 */

/*  The real drive that a drive says it is, if any:  */
static const struct mc_drive_model *drive_model(const struct mc_drive *d)
{
	const struct mc_drive_model *models;
	int n = machine_drive_models(ui.cfg->type, &models), i;

	for (i = 0; i < n; i++)
		if (models[i].kind == d->kind &&
		    strcmp(models[i].vendor, d->vendor) == 0 &&
		    strcmp(models[i].product, d->product) == 0 &&
		    strcmp(models[i].revision, d->revision) == 0)
			return &models[i];
	return NULL;
}

/*  The size of a new disk image: the real drive's, or the one given:  */
static int64_t disk_size(int i)
{
	const struct mc_drive_model *model = drive_model(&ui.cfg->drives[i]);

	if (model != NULL && model->sectors > 0)
		return model->sectors * 512;
	return (int64_t) ui.disk_mb[i < 64 ? i : 63] * 1048576;
}


/*  Creates the disk images that don't exist yet; returns false on error:  */
static bool create_missing_disks(void)
{
	struct machine_config *c = ui.cfg;
	struct stat st;
	char *err, *f;
	int i;

	for (i = 0; i < c->n_drives; i++) {
		if (c->drives[i].kind != MC_DRIVE_DISK ||
		    c->drives[i].file[0] == '\0')
			continue;
		f = machine_config_resolve(c, c->drives[i].file);
		if (stat(f, &st) != 0 && !machine_config_create_disk(f,
		    disk_size(i), &err)) {
			set_message(true, "%s", err);
			free(err);
			free(f);
			return false;
		}
		free(f);
	}
	return true;
}


/*  Saves the configuration in a file, and creates its missing disks:  */
static bool save_to(const char *path)
{
	struct machine_config *c = ui.cfg;
	char *err;

	if (c->net && c->net_mac[0] == '\0')
		machine_config_generate_mac(c);
	if (!machine_config_save(c, path, &err)) {
		set_message(true, "%s", err);
		free(err);
		return false;
	}

	edits_clear();
	if (!create_missing_disks())
		return false;
	appdirs_add_recent(c->path);
	list_load(c->path);
	ui.is_new = false;
	ui.fresh = false;
	set_message(false, "Saved %s", c->path);
	return true;
}


/*
 *  A new machine's disk images are created where it is saved: if one with
 *  the same name is there already (another machine's), the new one gets
 *  another name (e.g. disk-2.img), instead of using it.
 */
static void new_disk_names(const char *file)
{
	struct machine_config *c = ui.cfg;
	struct stat st;
	char *dir, *slash;
	int i, k;

	if (c->dir != NULL)
		return;
	CHECK_ALLOCATION(dir = strdup(file));
	slash = strrchr(dir, '/');
	if (slash == NULL) {
		free(dir);
		return;
	}
	*slash = '\0';

	for (i = 0; i < c->n_drives; i++) {
		struct mc_drive *d = &c->drives[i];
		char path[2000], name[1000];
		const char *dot;

		if (d->kind != MC_DRIVE_DISK || d->file[0] == '\0' ||
		    d->file[0] == '/' || strchr(d->file, ':') != NULL)
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, d->file);
		if (stat(path, &st) != 0)
			continue;
		dot = strrchr(d->file, '.');
		if (dot == NULL || strchr(dot, '/') != NULL)
			dot = d->file + strlen(d->file);
		for (k = 2; k < 1000; k++) {
			snprintf(name, sizeof(name), "%.*s-%i%s",
			    (int) (dot - d->file), d->file, k, dot);
			snprintf(path, sizeof(path), "%s/%s", dir, name);
			if (stat(path, &st) != 0)
				break;
		}
		machine_config_set(&d->file, name);
	}
	free(dir);
}


/*
 *  Where a new machine was chosen to be saved: a folder for it (with its
 *  machine.json, and the disk images created for it), or a .json file.
 */
static void saved_as(struct machine *m, const char *path, void *data)
{
	struct stat st;
	char *file;
	size_t n;

	(void) m; (void) data;
	ui.pick_open = false;
	if (path == NULL)
		return;

	n = strlen(path);
	if (n > 5 && strcasecmp(path + n - 5, ".json") == 0) {
		CHECK_ALLOCATION(file = strdup(path));
	} else {
		if (stat(path, &st) == 0 && !S_ISDIR(st.st_mode)) {
			set_message(true, "%s is a file; choose a name for a "
			    "folder for the machine, or a .json file", path);
			return;
		}
		machine_config_make_dir(path);
		CHECK_ALLOCATION(file = (char *) malloc(n + 20));
		sprintf(file, "%s/machine.json", path);
		if (stat(file, &st) == 0) {
			set_message(true, "%s already has a machine.json; "
			    "choose another name", path);
			free(file);
			return;
		}
	}

	new_disk_names(file);
	if (save_to(file) && ui.start_after_save)
		start(ui.cfg);
	free(file);
}


/*
 *  Saves the configuration.  A new one is saved where the user chooses
 *  (later, so this returns false); then, with then_start, it is started.
 */
static bool save(bool then_start)
{
	struct machine_config *c = ui.cfg;
	char name[200];
	const char *dir = appdirs_last_dir();

	if (c->path != NULL)
		return save_to(c->path);

	file_name_for(c->name, name, sizeof(name));

	if (dir == NULL) {
		machine_config_make_dir(appdirs_machines_dir());
		dir = appdirs_machines_dir();
	}
	ui.start_after_save = then_start;
	ui.pick_open = true;
	display_choose_new_file(NULL, "Save the machine as (a folder for it, "
	    "or a .json file)", dir, name, saved_as, NULL);
	if (!display_chooser_open())
		ui.pick_open = false;
	return false;
}


/*
 *  The machine types, by architecture, and their presets:
 */

#define	N_ARCHS		10
static const char *arch_names[N_ARCHS] = { "Other", "MIPS", "PowerPC", NULL,
	"Alpha", "ARM", "SuperH", "Motorola 88K", "i960", "RISC-V" };

static int entry_arch(const struct machine_entry *me)
{
	int a = me->machine_type / 1000;
	return a > 0 && a < N_ARCHS && arch_names[a] != NULL ? a : 0;
}

static bool has_alias(char **aliases, int n, const char *name)
{
	int i;
	for (i = 0; i < n; i++)
		if (strcasecmp(aliases[i], name) == 0)
			return true;
	return false;
}

/*  The preset of a machine type and model (sub is NULL if it has none):  */
static const struct machine_preset *preset_for(const struct machine_entry *me,
	const struct machine_entry_subtype *sub)
{
	const struct machine_preset *presets;
	int n = machine_presets(&presets), i;

	for (i = 0; i < n; i++)
		if (has_alias(me->aliases, me->n_aliases, presets[i].type) &&
		    (sub == NULL ? presets[i].model[0] == '\0' :
		    has_alias(sub->aliases, sub->n_aliases, presets[i].model)))
			return &presets[i];
	return NULL;
}

static bool sub_shown(const struct machine_entry *me,
	const struct machine_entry_subtype *sub,
	const struct machine_entry_subtype *cur_sub)
{
	return ui.show_all || sub == cur_sub || preset_for(me, sub) != NULL;
}

static bool entry_shown(const struct machine_entry *me,
	const struct machine_entry *cur)
{
	int i;

	if (ui.show_all || me == cur || preset_for(me, NULL) != NULL)
		return true;
	for (i = 0; i < me->n_subtypes; i++)
		if (preset_for(me, me->subtype[i]) != NULL)
			return true;
	return false;
}

/*  The model chosen with a machine type: the first one with a preset:  */
static struct machine_entry_subtype *default_sub(struct machine_entry *me)
{
	int i;

	for (i = 0; i < me->n_subtypes; i++)
		if (preset_for(me, me->subtype[i]) != NULL)
			return me->subtype[i];
	return me->n_subtypes > 0 ? me->subtype[0] : NULL;
}

/*  The first machine type of an architecture, preferably with a preset:  */
static struct machine_entry *default_entry(int arch)
{
	struct machine_entry *me, *any = NULL;

	for (me = first_machine_entry; me != NULL; me = me->next) {
		if (entry_arch(me) != arch || !entry_shown(me, NULL))
			continue;
		if (preset_for(me, default_sub(me)) != NULL)
			return me;
		if (any == NULL)
			any = me;
	}
	return any;
}

/*
 *  Chooses a machine type and model.  A new machine also gets its defaults
 *  (from the preset, or none), keeping a name that the user typed.
 */
static void select_machine(struct machine_entry *me,
	struct machine_entry_subtype *sub)
{
	struct machine_config *c = ui.cfg;

	if (ui.fresh) {
		const struct machine_preset *p = preset_for(me, sub);
		struct machine_config *n;
		char *err = NULL;

		n = machine_config_parse(p != NULL ? p->json :
		    "{ \"gxemul\": 1 }", NULL, &err);
		free(err);
		if (n != NULL) {
			if (ui.auto_name != NULL &&
			    strcmp(c->name, ui.auto_name) != 0)
				machine_config_set(&n->name, c->name);
			else if (p == NULL)
				machine_config_set(&n->name, sub != NULL ?
				    sub->name : me->name);
			machine_config_set(&ui.auto_name, n->name);
			machine_config_set(&n->path, c->path);
			machine_config_set(&n->dir, c->dir);
			if (n->net && n->net_mac[0] == '\0')
				machine_config_generate_mac(n);
			machine_config_free(c);
			ui.cfg = c = n;
		}
	}
	machine_config_set(&c->type, me->aliases[0]);
	machine_config_set(&c->model, sub != NULL ? sub->aliases[0] : "");
	if (!machine_config_has_prom_emulation(c))
		c->prom_emulation = false;
	edits_clear();
}

/*  Starts a new machine (to be saved at path, or in a directory of its
    own if path is NULL), with the defaults of the first preset:  */
static void new_machine(const char *path)
{
	const struct machine_preset *presets;
	struct machine_config *c;
	char *err = NULL, *abs;

	/*  (With an absolute path, file names are relative to its
	    directory.)  */
	machine_presets(&presets);
	abs = path != NULL ? machine_config_clean_path(path) : NULL;
	c = machine_config_parse(presets[0].json, abs, &err);
	free(abs);
	if (c == NULL) {
		set_message(true, "%s", err);
		free(err);
		return;
	}
	if (c->net && c->net_mac[0] == '\0')
		machine_config_generate_mac(c);
	open_editor(c, path == NULL);
	ui.fresh = true;
	machine_config_set(&ui.auto_name, c->name);
}


static void page_general(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	struct machine_entry *me, *cur = NULL;
	struct machine_entry_subtype *cur_sub = NULL;
	const struct machine_preset *preset = NULL;
	const char *labels[200];
	void *items[200];
	int i, n, sel;

	/*  The machine type and model chosen:  */
	for (me = first_machine_entry; me != NULL; me = me->next)
		if (has_alias(me->aliases, me->n_aliases, c->type))
			cur = me;
	for (i = 0; cur != NULL && i < cur->n_subtypes; i++)
		if (has_alias(cur->subtype[i]->aliases,
		    cur->subtype[i]->n_aliases, c->model))
			cur_sub = cur->subtype[i];
	if (cur != NULL)
		preset = preset_for(cur, cur_sub);

	int lw[2] = { CH(16), CH(48) };
	row(2, lw);
	mu_label(ctx, "Name");
	text_field(&c->name);

	/*  Architecture:  */
	mu_label(ctx, "Architecture");
	n = 0;
	sel = -1;
	for (i = 1; i <= N_ARCHS; i++) {
		int a = i % N_ARCHS;	/*  "Other" last  */
		bool any = false;
		if (arch_names[a] == NULL)
			continue;
		for (me = first_machine_entry; me != NULL; me = me->next)
			if (entry_arch(me) == a && entry_shown(me, cur))
				any = true;
		if (!any)
			continue;
		if (cur != NULL && entry_arch(cur) == a)
			sel = n;
		items[n] = (void *) (size_t) a;
		labels[n++] = arch_names[a];
	}
	if (dropdown("arch", labels, n, &sel)) {
		me = default_entry((int) (size_t) items[sel]);
		if (me != NULL && me != cur) {
			select_machine(me, default_sub(me));
			return;
		}
	}

	/*  Machine type, of that architecture:  */
	mu_label(ctx, "Machine");
	n = 0;
	sel = -1;
	for (me = first_machine_entry; me != NULL && n < 200; me = me->next) {
		if (cur == NULL || entry_arch(me) != entry_arch(cur) ||
		    !entry_shown(me, cur))
			continue;
		if (me == cur)
			sel = n;
		items[n] = me;
		labels[n++] = me->name;
	}
	if (dropdown("type", labels, n, &sel) && items[sel] != cur) {
		me = (struct machine_entry *) items[sel];
		select_machine(me, default_sub(me));
		return;
	}

	/*  Model, if the machine type has models:  */
	mu_label(ctx, "Model");
	n = 0;
	sel = -1;
	for (i = 0; cur != NULL && i < cur->n_subtypes && n < 200; i++) {
		if (!sub_shown(cur, cur->subtype[i], cur_sub))
			continue;
		if (cur->subtype[i] == cur_sub)
			sel = n;
		items[n] = cur->subtype[i];
		labels[n++] = cur->subtype[i]->name;
	}
	if (n == 0)
		mu_label(ctx, cur == NULL ? "" : "(this machine has no models)");
	else if (dropdown("model", labels, n, &sel) && items[sel] != cur_sub) {
		select_machine(cur, (struct machine_entry_subtype *)
		    items[sel]);
		return;
	}

	mu_label(ctx, "");
	check("Show all machines, also untested ones", &ui.show_all);

	int lw2[2] = { CH(16), -1 };
	row(2, lw2);
	mu_label(ctx, "Memory (MB)");
	int_field(&c->memory_mb);
	mu_label(ctx, "");
	mu_label(ctx, "0 = the machine's default");
	mu_label(ctx, "CPU");
	text_field(&c->cpu);
	mu_label(ctx, "");
	mu_label(ctx, "empty = the machine's default (see gxemul -H)");
	mu_label(ctx, "CPUs");
	int_field(&c->ncpus);
	mu_label(ctx, "Host threads");
	threads_field(&c->n_threads);
	mu_label(ctx, "");
	mu_label(ctx, "empty = default (auto on TC2000), auto, or 1..64");

	int full[1] = { -1 };
	row(1, full);
	mu_label(ctx, "");
	if (preset != NULL)
		mu_text(ctx, preset->description);
	else if (cur != NULL)
		mu_text(ctx, "This machine has no preset: it is untested here, "
		    "and may not work.");
	if (ui.fresh)
		mu_text(ctx, "Choosing another machine or model gives this "
		    "configuration its defaults (until it is saved).");
}


/*
 *  Option ROM images for the TURBOchannel cards, which a real system ROM
 *  needs to use them; also those that have no card (any more), to clear.
 */
static void option_roms(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	struct mc_slot slots[MC_MAX_SLOTS];
	int n = machine_config_slots(c, slots), i, k;
	int full[1] = { -1 };

	row(1, full);
	mu_label(ctx, "");
	if (n == 0)
		mu_label(ctx, "No option cards need ROM images "
		    "(a framebuffer needs the display on).");
	else if (n > 0)
		mu_label(ctx, "Option ROM images of the cards "
		    "(empty = built-in, or none):");

	for (i = 0; i < MC_MAX_SLOTS; i++) {
		const char *device = NULL;
		char label[100];

		for (k = 0; k < n; k++)
			if (slots[k].slot == i)
				device = slots[k].device;
		if (device == NULL && (c->slot_rom[i] == NULL ||
		    c->slot_rom[i][0] == '\0'))
			continue;

		row(1, full);
		snprintf(label, sizeof(label), "Slot %i: %s", i, device != NULL ?
		    device : "no card (clear this)");
		mu_label(ctx, label);
		if (c->slot_rom[i] == NULL)
			machine_config_set(&c->slot_rom[i], "");
		file_field(&c->slot_rom[i], "Choose an option ROM image",
		    true, true);
		rom_found(c->slot_rom[i]);
	}
}


/*
 *  The file that keeps the RTC's NVRAM (the firmware's settings), and a
 *  way to reset it: without the file, the machine starts with gxemul's
 *  defaults, and the file is made when the firmware changes them.
 */
static void nvram_field(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	struct stat st;
	char *f;
	int full[1] = { -1 };
	int w[4] = { CH(16), -CH(28), CH(10), CH(17) };

	row(1, full);
	mu_label(ctx, "");
	row(4, w);
	mu_label(ctx, "NVRAM file");
	text_field(&c->nvram);
	if (mu_button(ctx, "Browse..."))
		pick_file(&c->nvram, "Choose an NVRAM image", false);
	f = c->nvram[0] ? machine_config_resolve(c, c->nvram) : NULL;
	if (f != NULL && c->dir != NULL && stat(f, &st) == 0) {
		if (mu_button(ctx, "Reset NVRAM")) {
			if (remove(f) == 0)
				set_message(false, "The NVRAM is reset: the "
				    "machine starts with the defaults%s",
				    ui.running ? " when it is restarted" : "");
			else
				set_message(true, "Could not remove %s", f);
		}
	} else
		mu_label(ctx, c->nvram[0] ? "(not made yet)" : "(not kept)");
	free(f);
	row(1, full);
	mu_label(ctx, "The firmware's settings (e.g. the PROM's boot and "
	    "console variables) are kept in this file; empty = not kept.");
}


/*
 *  Tektronix XD88/01 rear-panel 8-bit DIP switches (0xfff10003).
 */
static void xd88_dip_switches_fields(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	uint8_t sw = (c->dip_switches >= 0 && c->dip_switches <= 0xff) ?
	    (uint8_t) c->dip_switches : (uint8_t) XD88_DEFAULT_SWITCHES;
	bool verbose = (sw & XD88_SW_VERBOSE) != 0;
	bool autoboot = (sw & XD88_SW_MODE_MASK) == 0;
	bool boot_lan = (sw & XD88_SW_MODE_MASK) != XD88_SW_MODE_MASK &&
	    (sw & XD88_SW_BOOT_LAN) != 0;
	bool setup_menu = (sw == XD88_SW_SETUP_MENU);
	bool orig_verbose = verbose, orig_autoboot = autoboot;
	bool orig_boot_lan = boot_lan, orig_setup_menu = setup_menu;
	int full[1] = { -1 };
	int hdr[2] = { -CH(18), CH(17) };
	char title[64];

	row(1, full);
	mu_label(ctx, "");
	row(2, hdr);
	snprintf(title, sizeof(title),
	    "Rear-panel DIP switches (0x%02x%s):", sw,
	    c->dip_switches < 0 ? ", default" : "");
	mu_label(ctx, title);
	if (c->dip_switches >= 0 && mu_button(ctx, "Default (0x9b)")) {
		c->dip_switches = -1;
		return;
	}

	row(1, full);
	check("Verbose POST & SCSI diagnostics (shows scsi_try- messages)",
	    &verbose);
	check("Auto-boot on power-up (unchecked stops at boot> prompt)",
	    &autoboot);
	check("Auto-boot from LAN (dinex.xd8801) instead of SCSI",
	    &boot_lan);
	check("Power-up Mode Setup Menu (0xdb)", &setup_menu);

	if (setup_menu != orig_setup_menu) {
		sw = setup_menu ? (uint8_t) XD88_SW_SETUP_MENU :
		    (uint8_t) XD88_DEFAULT_SWITCHES;
		c->dip_switches = (int) sw;
	} else if (verbose != orig_verbose) {
		if ((sw & XD88_SW_MODE_MASK) == XD88_SW_MODE_MASK)
			sw = (uint8_t) ((sw & 0x3fU) | XD88_SW_MODE_MANUAL);
		sw ^= XD88_SW_VERBOSE;
		c->dip_switches = (int) sw;
	} else if (autoboot != orig_autoboot) {
		if (autoboot)
			sw = (uint8_t) (sw & 0x3fU);
		else
			sw = (uint8_t) ((sw & 0x3fU) | XD88_SW_MODE_MANUAL);
		c->dip_switches = (int) sw;
	} else if (boot_lan != orig_boot_lan) {
		if ((sw & XD88_SW_MODE_MASK) == XD88_SW_MODE_MASK)
			sw = (uint8_t) ((sw & 0x1fU) | XD88_SW_BOOT_LAN);
		else
			sw ^= XD88_SW_BOOT_LAN;
		c->dip_switches = (int) sw;
	}
}


static void page_firmware(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int i;
	int full[1] = { -1 };
	int lw[2] = { CH(16), -1 };

	/*  A machine with a known system ROM runs either that, or PROM
	    emulation (and then boots a kernel itself); the AlphaStation
	    200/400 and the Personal IRIS have no PROM emulation:  */
	if (machine_config_rom_address(c->type) != 0 &&
	    machine_config_has_prom_emulation(c)) {
		row(1, full);
		check("PROM emulation (gxemul provides the firmware, and boots "
		    "a kernel itself)", &c->prom_emulation);
		mu_label(ctx, "");
	}
	if (machine_config_uses_rom(c)) {
		row(1, full);
		mu_label(ctx, "System ROM image:");
		file_field(&c->rom, "Choose the system ROM image", true, true);
		rom_found(c->rom);
		if (machine_config_has_failing_tests(c)) {
			row(1, full);
			check(machine_config_machine_type(c->type) ==
			    MACHINE_MVME88K ?
			    "Skip the self-tests that fail only in gxemul "
			    "(187Bug 2.2: CMMU cache tests)" :
			    "Skip the self-tests that fail only in gxemul "
			    "(KN02-BA V5.7j: cache, rtc/time; PMAG-BA V5.3a: "
			    "curs, ptrn)",
			    &c->skip_failing_tests);
		}
		if (machine_config_machine_type(c->type) == MACHINE_JENSEN) {
			row(1, full);
			check("Pre-populate ECU and NVRAM configuration",
			    &c->populate_ecu);
		}
		if (machine_config_machine_type(c->type) == MACHINE_XD88)
			xd88_dip_switches_fields();
		option_roms();
		if (machine_config_has_nvram(c))
			nvram_field();
		row(1, full);
		mu_label(ctx, "");
		check("Start paused, in the debugger", &c->start_paused);
		return;
	}

	row(1, full);
	mu_label(ctx, "Files to load (a kernel or program; prefix "
	    "\"address:\" for raw images):");
	for (i = 0; i < c->n_load; i++) {
		int w[3] = { -CH(20), CH(9), CH(8) };
		mu_push_id(ctx, &i, sizeof(i));
		row(3, w);
		text_field(&c->load[i]);
		if (mu_button(ctx, "Browse..."))
			pick_file(&c->load[i], "Choose a file to load", false);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_string(&c->n_load, &c->load, i);
			edits_clear();
			mu_pop_id(ctx);
			break;
		}
		mu_pop_id(ctx);
	}
	int aw[1] = { CH(14) };
	row(1, aw);
	if (mu_button(ctx, "Add file")) {
		machine_config_add_string(&c->n_load, &c->load, "");
		edits_clear();
	}

	row(2, lw);
	mu_label(ctx, "");
	mu_label(ctx, "");
	mu_label(ctx, "Boot file name");
	text_field(&c->bootname);
	mu_label(ctx, "");
	mu_label(ctx, "the name the kernel is told it booted from (it isn't "
	    "loaded: add the file above); empty = default");

	bool has_arg = c->bootarg != NULL;
	row(1, full);
	check("Boot argument:", &has_arg);
	if (has_arg && c->bootarg == NULL)
		machine_config_set(&c->bootarg, "");
	if (!has_arg && c->bootarg != NULL) {
		machine_config_set(&c->bootarg, NULL);
		edits_clear();
	}
	if (has_arg) {
		row(2, lw);
		mu_label(ctx, "");
		text_field(&c->bootarg);
	}

	row(1, full);
	check("Boot from the network (DECstation, SGI, ARC)",
	    &c->force_netboot);
	if (machine_config_has_nvram(c))
		nvram_field();
	row(1, full);
	mu_label(ctx, "");
	check("Start paused, in the debugger", &c->start_paused);
}


/*
 *  What a drive says it is: gxemul's default, a real one (which
 *  also gives a new disk image its size), or strings given.
 */
static void drive_identity(int i)
{
	struct machine_config *c = ui.cfg;
	struct mc_drive *d = &c->drives[i];
	const struct mc_drive_model *models, *model = drive_model(d);
	int n = machine_drive_models(c->type, &models), k, nl = 0, sel;
	const char *labels[64];
	const struct mc_drive_model *items[64];
	static char names[64][40];
	char name[40];

	labels[nl] = "Default";
	items[nl++] = NULL;
	for (k = 0; k < n && nl < 62; k++) {
		if (models[k].kind != d->kind)
			continue;
		format_drive_model_label(&models[k], names[nl],
		    sizeof(names[nl]));
		labels[nl] = names[nl];
		items[nl++] = &models[k];
	}
	labels[nl++] = "Other...";

	bool custom = i < 64 && ui.custom[i];
	sel = 0;
	if (custom || (model == NULL && (d->vendor[0] || d->product[0] ||
	    d->revision[0])))
		sel = nl - 1;
	else
		for (k = 1; k < nl - 1; k++)
			if (items[k] == model)
				sel = k;

	snprintf(name, sizeof(name), "model%i", i);
	if (dropdown(name, labels, nl, &sel)) {
		if (sel == nl - 1) {
			if (i < 64)
				ui.custom[i] = true;
		} else {
			const struct mc_drive_model *m = items[sel];
			machine_config_set(&d->vendor, m ? m->vendor : "");
			machine_config_set(&d->product, m ? m->product : "");
			machine_config_set(&d->revision, m ? m->revision : "");
			if (i < 64)
				ui.custom[i] = false;
			edits_clear();
		}
	}
}


static void page_drives(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	bool has_ide = machine_config_has_ide(c->type);
	struct stat st;
	int i;
	int full[1] = { -1 };

	for (i = 0; i < c->n_drives; i++) {
		struct mc_drive *d = &c->drives[i];
		const struct mc_drive_model *model;
		char name[40], *f;
		bool missing, scsi;

		mu_push_id(ctx, &i, sizeof(i));
		int w1[6] = { CH(10), CH(3), CH(5), -CH(22), CH(11), CH(9) };
		row(6, w1);
		snprintf(name, sizeof(name), "kind%i", i);
		dropdown(name, kind_labels, 4, &d->kind);
		mu_label(ctx, "ID");
		{
			char idtext[12];
			struct edit *e;
			snprintf(idtext, sizeof(idtext), "%i", d->id);
			e = edit_for(&d->id, d->id < 0 ? "" : idtext);
			if (mu_textbox_ex(ctx, e->buf, sizeof(e->buf), 0) &
			    MU_RES_CHANGE)
				d->id = e->buf[0] ? atoi(e->buf) : -1;
		}
		text_field(&d->file);
		if (mu_button(ctx, "Browse..."))
			pick_file(&d->file, "Choose a drive image", false);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_drive(c, i);
			memmove(&ui.custom[i < 63 ? i : 63],
			    &ui.custom[i < 63 ? i + 1 : 63],
			    sizeof(bool) * (i < 63 ? 63 - i : 0));
			edits_clear();
			mu_pop_id(ctx);
			break;
		}

		f = machine_config_resolve(c, d->file);
		missing = d->kind == MC_DRIVE_DISK && d->file[0] != '\0' &&
		    stat(f, &st) != 0;
		free(f);

		/*  The bus (only where there is a choice), what the drive
		    says it is (on SCSI), and its flags:  */
		scsi = d->kind != MC_DRIVE_FLOPPY && (d->bus == MC_BUS_SCSI ||
		    (d->bus == MC_BUS_DEFAULT && !has_ide));
		int w2[6] = { CH(10), has_ide || d->bus == MC_BUS_IDE ?
		    CH(14) : CH(6), CH(24), CH(13), CH(11), CH(8) };
		row(6, w2);
		mu_label(ctx, "");
		snprintf(name, sizeof(name), "bus%i", i);
		if (has_ide || d->bus == MC_BUS_IDE)
			dropdown(name, bus_labels, 3, &d->bus);
		else
			mu_label(ctx, d->kind == MC_DRIVE_FLOPPY ? "" : "SCSI");
		if (scsi)
			drive_identity(i);
		else
			mu_label(ctx, "");
		check("Read-only", &d->readonly);
		check("Overlay", &d->overlay);
		check("Boot", &d->boot);

		/*  The strings, if not those of the usual or a real drive:  */
		model = drive_model(d);
		if (scsi && ((i < 64 && ui.custom[i]) || (model == NULL &&
		    (d->vendor[0] || d->product[0] || d->revision[0])))) {
			int w3[7] = { CH(10), CH(7), CH(10), CH(8), CH(18),
			    CH(9), CH(6) };
			row(7, w3);
			mu_label(ctx, "");
			mu_label(ctx, "Vendor");
			text_field(&d->vendor);
			mu_label(ctx, "Product");
			text_field(&d->product);
			mu_label(ctx, "Revision");
			text_field(&d->revision);
		}

		/*  A disk image to create:  */
		if (missing && i < 64) {
			int w4[4] = { CH(10), CH(30), CH(10), CH(14) };
			row(4, w4);
			mu_label(ctx, "");
			if (model != NULL && model->sectors > 0) {
				char size[60];
				snprintf(size, sizeof(size), "New image: %lli "
				    "sectors", (long long) model->sectors);
				mu_label(ctx, size);
				mu_label(ctx, "");
			} else {
				mu_label(ctx, "New image, size (MB):");
				int_field(&ui.disk_mb[i]);
			}
			if (c->dir == NULL)
				mu_label(ctx, "(created when saved)");
			else if (mu_button(ctx, "Create now")) {
				char *err;
				machine_config_make_dir(c->dir);
				f = machine_config_resolve(c, d->file);
				if (machine_config_create_disk(f,
				    disk_size(i), &err))
					set_message(false, "Created %s", f);
				else {
					set_message(true, "%s", err);
					free(err);
				}
				free(f);
			}
		}
		row(1, full);
		mu_label(ctx, "");
		mu_pop_id(ctx);
	}

	int bw[4] = { CH(12), CH(14), CH(12), CH(14) };
	int def_bus = machine_config_default_bus(c);
	row(4, bw);
	if (mu_button(ctx, "Add disk")) {
		machine_config_add_drive(c, "", MC_DRIVE_DISK, -1);
		c->drives[c->n_drives - 1].bus = def_bus;
		edits_clear();
	}
	if (mu_button(ctx, "Add CD-ROM")) {
		machine_config_add_drive(c, "", MC_DRIVE_CDROM, -1);
		c->drives[c->n_drives - 1].bus = def_bus;
		edits_clear();
	}
	if (mu_button(ctx, "Add tape")) {
		machine_config_add_drive(c, "", MC_DRIVE_TAPE, -1);
		c->drives[c->n_drives - 1].bus = def_bus;
		edits_clear();
	}
	if (mu_button(ctx, "Add floppy")) {
		machine_config_add_drive(c, "", MC_DRIVE_FLOPPY, -1);
		edits_clear();
	}

	row(1, full);
	mu_label(ctx, "");
	mu_text(ctx, "An empty ID is the next free one.  A CD-ROM or tape drive "
	    "may start empty, and media can be changed in the running "
	    "machine's Media menu.  Overlay keeps the image unchanged: writes "
	    "go to a temporary file.  A drive can say it is a real one (the "
	    "SCSI INQUIRY vendor, product, and revision), which for a disk "
	    "also gives a new image that drive's size.  A disk image that "
	    "doesn't exist yet is created when the machine is saved.");
}


static void page_display(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	int lw[2] = { CH(22), CH(34) };
	static const char *scale_labels[] = { "Fit the screen",
	    "Actual size (100%)", "Half size (50%)", "Double size (200%)" };
	static const int scale_values[] = { 0, 100, 50, 200 };
	static const char *card_labels[] = { "1", "2", "3" };
	int i, sel, max_cards = machine_config_max_gfx_cards(c);

	row(1, full);
	check("Framebuffer window (graphics, keyboard and mouse)", &c->display);
	if (c->display || c->serial_window) {
		row(2, lw);
		mu_label(ctx, "Window size");
		sel = -1;
		for (i = 0; i < 4; i++)
			if (c->scale == scale_values[i])
				sel = i;
		if (dropdown("scale", scale_labels, 4, &sel))
			c->scale = scale_values[sel];

		if (c->display && max_cards > 1) {
			mu_label(ctx, "Graphics cards");
			sel = (c->gfx_cards < 1 ? 1 : c->gfx_cards) - 1;
			if (dropdown("cards", card_labels, max_cards, &sel))
				c->gfx_cards = sel + 1;
			mu_label(ctx, "");
			mu_label(ctx, "(each with a window of its own)");
		}
		row(1, full);
		mu_label(ctx, "");
		mu_text(ctx, "Fit the screen: the largest of double, actual, "
		    "half, and quarter size that fits the screen.");
	}
	row(1, full);
	mu_label(ctx, "");
	check("Serial console in a window (built-in terminal emulator)",
	    &c->serial_window);
	{
		static const char *size_labels[] = {
			"Default (80x24 / 80x25)", "80x24", "80x25",
			"132x24", "132x43"
		};
		static const char *size_values[] = {
			"", "80x24", "80x25", "132x24", "132x43"
		};
		int np = 0;
		const struct term_personality *const *plist =
		    term_personalities(&np);
		const char *plabels[16];
		const char *tlabels[TERM_THEME_COUNT];
		int psel = 0, ssel = 0;
		int tsel = (int) term_theme_from_name(c->serial_theme);
		const struct term_personality *cur_p =
		    term_find_personality(c->serial_terminal);

		if (np > 16)
			np = 16;
		for (i = 0; i < np; i++) {
			plabels[i] = plist[i]->label;
			if (plist[i] == cur_p)
				psel = i;
		}
		for (i = 0; i < 5; i++)
			if (c->serial_size != NULL &&
			    strcasecmp(c->serial_size, size_values[i]) == 0)
				ssel = i;
		for (i = 0; i < TERM_THEME_COUNT; i++)
			tlabels[i] = term_theme_label((enum term_theme) i);

		row(2, lw);
		mu_label(ctx, "Terminal type");
		if (dropdown("term_type", plabels, np, &psel))
			machine_config_set(&c->serial_terminal,
			    plist[psel]->name);

		mu_label(ctx, "Terminal size");
		if (dropdown("term_size", size_labels, 5, &ssel))
			machine_config_set(&c->serial_size, size_values[ssel]);

		mu_label(ctx, "Terminal theme");
		if (dropdown("term_theme", tlabels, TERM_THEME_COUNT, &tsel))
			machine_config_set(&c->serial_theme,
			    term_theme_name((enum term_theme) tsel));
	}
	row(1, full);
	check("Backspace sends DEL (0x7f) on serial terminal",
	    &c->serial_backspace_del);
	check("Serial ports on telnet ports (localhost, 4000 and up)",
	    &c->serial_telnet);
	check("Translate 8-bit controls to 7-bit VT100 on serial console",
	    &c->serial_vt100);
}


static void tap_devs_free(void)
{
	int i;

	for (i = 0; i < ui.n_tap_devs; i++) {
		free(ui.tap_names[i]);
		free(ui.tap_descs[i]);
	}
	free(ui.tap_names);
	free(ui.tap_descs);
	ui.tap_names = NULL;
	ui.tap_descs = NULL;
	ui.n_tap_devs = -2;
}


/*
 *  The host interface (bridged with libpcap, or Npcap on Windows) or tap
 *  device of a bridged network.  Whether it can be used is checked when it
 *  is chosen, e.g. for permission to capture.
 */
static void bridge_field_for(char **tapdev, bool *custom_tap)
{
	mu_Context *ctx = ui.ctx;
	const char *labels[66];
	int i, nl = 0, sel = -1;

	if (ui.n_tap_devs == -2)
		ui.n_tap_devs = net_tap_list(&ui.tap_names, &ui.tap_descs);

	for (i = 0; i < ui.n_tap_devs && nl < 64; i++)
		labels[nl++] = ui.tap_descs[i];
	labels[nl++] = "Other...";

	if (*custom_tap)
		sel = nl - 1;
	else if ((*tapdev)[0] != '\0') {
		sel = nl - 1;
		for (i = 0; i < nl - 1; i++)
			if (strcasecmp(*tapdev, ui.tap_names[i]) == 0 ||
			    strcasecmp(*tapdev, ui.tap_descs[i]) == 0) {
				sel = i;
				break;
			}
	}

	mu_label(ctx, "Host interface");
	if (dropdown("tapdev", labels, nl, &sel)) {
		if (sel == nl - 1)
			*custom_tap = true;
		else {
			machine_config_set(tapdev, ui.tap_descs[sel]);
			*custom_tap = false;
		}
		edits_clear();
	}
	if (sel == nl - 1) {
		mu_label(ctx, "");
		text_field(tapdev);
		mu_label(ctx, "");
#ifdef _WIN32
		mu_label(ctx, "(an interface's name or number)");
#elif defined(__linux__)
		mu_label(ctx, "(an interface's name, e.g. eth0 or tap0)");
#else
		mu_label(ctx, "(an interface's name, e.g. eth0, or a tap device, "
		    "e.g. /dev/tap0)");
#endif
	}

	/*  Whether it can be used:  */
	if ((*tapdev)[0] != '\0' && (ui.tap_checked == NULL ||
	    strcmp(ui.tap_checked, *tapdev) != 0)) {
		free(ui.tap_problem);
		ui.tap_problem = net_tap_check(*tapdev);
		machine_config_set(&ui.tap_checked, *tapdev);
	}
	mu_label(ctx, "");
	if ((*tapdev)[0] == '\0') {
		if (ui.n_tap_devs < 0)
#ifdef _WIN32
			mu_label(ctx, "(Npcap is not installed, so only a tap "
			    "device can be used)");
#else
			mu_label(ctx, "(libpcap is not installed, so only a tap "
			    "device can be used)");
#endif
		else
			mu_label(ctx, "(the machine is on that network, without "
			    "the simulated gateway)");
	} else if (ui.tap_problem != NULL) {
		char buf[700];
		snprintf(buf, sizeof(buf), "Can't be used: %s", ui.tap_problem);
		mu_text(ctx, buf);
	} else
		mu_label(ctx, "(the machine is on that network, without the "
		    "simulated gateway)");
}

static void bridge_field(void)
{
	bridge_field_for(&ui.cfg->net_tapdev, &ui.custom_tap);
}


/*  The simulated gateway's network:  */
static void gateway_fields(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	int aw[1] = { CH(14) };
	int i;

	mu_label(ctx, "Network");
	text_field(&c->net_nat_net);
	mu_label(ctx, "Gateway");
	text_field(&c->net_nat_gateway);
	mu_label(ctx, "");
	mu_label(ctx, "(e.g. 10.0.0.0/8 and 10.0.0.254; an empty gateway is "
	    "the last address)");

	row(1, full);
	mu_label(ctx, "TFTP boot file or directory (read-only server on port 69):");
	file_field(&c->net_nat_tftp, "Choose a TFTP boot file", true, false);
	{
		int lw[2] = { CH(24), -1 };
		row(2, lw);
		mu_label(ctx, "BOOTP bootfile");
		text_field(&c->net_nat_bootfile);
		mu_label(ctx, "");
		mu_label(ctx, "(e.g. Xncd19c; defaults to the file's name)");
	}

	row(1, full);
	mu_label(ctx, "Port forwards to the guest "
	    "([tcp:][hostaddr]:hostport-[guestaddr]:guestport):");
	mu_push_id(ctx, "forwards", 8);
	for (i = 0; i < c->n_net_forwards; i++) {
		int w[2] = { -CH(10), -1 };
		mu_push_id(ctx, &i, sizeof(i));
		row(2, w);
		text_field(&c->net_forwards[i]);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_string(&c->n_net_forwards,
			    &c->net_forwards, i);
			edits_clear();
			mu_pop_id(ctx);
			break;
		}
		mu_pop_id(ctx);
	}
	mu_pop_id(ctx);
	row(1, aw);
	if (mu_button(ctx, "Add forward")) {
		machine_config_add_string(&c->n_net_forwards,
		    &c->net_forwards, "tcp:127.0.0.1:2323-:23");
		edits_clear();
	}
	row(1, full);
	mu_label(ctx, "(e.g. tcp:127.0.0.1:2323-:23: telnet to port 2323 "
	    "on this computer reaches the guest's port 23)");
}


/*  A UDP or L2TPv3 link to other emulators, or e.g. a bridge:  */
static void link_fields(struct mc_net_link *l, bool l2tp)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	int lw[2] = { CH(24), -1 };
	int aw[1] = { CH(14) };
	int i;

	row(1, full);
	if (l2tp)
		mu_text(ctx, "Frames in static L2TPv3 over UDP (RFC 3931, "
		    "without the control connection), as for Linux's ip l2tp, "
		    "QEMU (-netdev l2tpv3), or bootbridge -l2tp.");
	else
		mu_text(ctx, "Each UDP datagram carries one Ethernet frame, as "
		    "for other gxemuls, simh, QEMU (-netdev dgram), or the "
		    "HECnet bridge.  There is no security checking of any "
		    "kind; use L2TPv3 with a cookie on untrusted networks.");

	row(2, lw);
	mu_label(ctx, "Local UDP port");
	int_field(&l->local_port);
	mu_label(ctx, "");
	mu_label(ctx, l2tp ? "(0 = any; usually 1701)" : "(0 = any)");

	row(1, full);
	mu_label(ctx, "Remote hosts (host:port):");
	for (i = 0; i < l->n_remotes; i++) {
		int w[2] = { -CH(10), -1 };
		mu_push_id(ctx, &i, sizeof(i));
		row(2, w);
		text_field(&l->remotes[i]);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_string(&l->n_remotes,
			    &l->remotes, i);
			edits_clear();
			mu_pop_id(ctx);
			break;
		}
		mu_pop_id(ctx);
	}
	row(1, aw);
	if (mu_button(ctx, "Add remote")) {
		machine_config_add_string(&l->n_remotes, &l->remotes,
		    l2tp ? "localhost:1701" : "localhost:15001");
		edits_clear();
	}

	if (l2tp) {
		int session = (int) c->net_l2tp_session;
		row(2, lw);
		mu_label(ctx, "Session ID");
		int_field(&session);
		c->net_l2tp_session = (uint32_t) session;
		mu_label(ctx, "Cookie");
		text_field(&c->net_l2tp_cookie);
		mu_label(ctx, "");
		mu_label(ctx, "(8 or 16 hex digits, or empty; both ends must "
		    "agree on all of these)");
		row(1, full);
		check("L2-specific sublayer (sequence numbers)",
		    &c->net_l2tp_counter);
	}
}


/*
 *  One part of the network, which is used if it is checked.  Returns true
 *  if it was just turned on (and then turns off what can't be used with
 *  it).
 */
static bool net_part(const char *label, bool *field)
{
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	bool was = *field;

	row(1, full);
	mu_label(ui.ctx, "");
	row(1, full);
	check(label, field);
	if (*field == was)
		return false;
	edits_clear();
	if (!*field)
		return false;

	/*  A tap is the only one; UDP and L2TPv3 share a port:  */
	if (field == &c->net_tap)
		c->net_nat = c->net_udp.enabled = c->net_l2tp.enabled = false;
	else
		c->net_tap = false;
	if (field == &c->net_udp.enabled)
		c->net_l2tp.enabled = false;
	if (field == &c->net_l2tp.enabled)
		c->net_udp.enabled = false;
	return true;
}


static void page_network(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	int lw[2] = { CH(24), -1 };
	int bw[1] = { CH(16) };

	if (!c->net) {
		row(1, full);
		mu_label(ctx, "The machine has no network.");
		row(1, bw);
		if (mu_button(ctx, "Add network")) {
			c->net = true;
			if (c->net_mac[0] == '\0')
				machine_config_generate_mac(c);
			edits_clear();
		}
		return;
	}

	int mw[3] = { CH(24), -CH(12), -1 };
	row(3, mw);
	mu_label(ctx, "Ethernet address");
	text_field(&c->net_mac);
	if (mu_button(ctx, "Generate")) {
		machine_config_generate_mac(c);
		edits_clear();
	}
	row(2, lw);
	mu_label(ctx, "");
	mu_label(ctx, "(empty = a random one from the machine's maker, "
	    "when saved)");

	/*  Connection mode: Host Profile (portable) vs Custom (inline):  */
	{
		static const char *conn_labels[] = {
			"Host Profile (portable)",
			"Custom (inline in machine.json)"
		};
		int conn_sel = (c->net_profile[0] != '\0') ? 0 : 1;

		row(1, full);
		mu_label(ctx, "");
		row(2, lw);
		mu_label(ctx, "Connection");
		if (dropdown("net_conn_mode", conn_labels, 2, &conn_sel)) {
			if (conn_sel == 0) {
				machine_config_set(&c->net_profile, "default");
			} else {
				/*  Seed inline fields from effective profile:  */
				struct host_net_profile eff;
				int i;
				machine_config_effective_network(c, &eff,
				    NULL, NULL);
				machine_config_set(&c->net_profile, "");
				c->net_nat = !eff.disconnected && eff.net_nat;
				machine_config_set(&c->net_nat_net,
				    eff.net_nat_net);
				machine_config_set(&c->net_nat_gateway,
				    eff.net_nat_gateway);
				machine_config_set(&c->net_nat_tftp,
				    eff.net_nat_tftp);
				machine_config_set(&c->net_nat_bootfile,
				    eff.net_nat_bootfile);
				c->net_tap = !eff.disconnected && eff.net_tap;
				machine_config_set(&c->net_tapdev,
				    eff.net_tapdev);
				while (c->net_udp.n_remotes > 0)
					machine_config_remove_string(
					    &c->net_udp.n_remotes,
					    &c->net_udp.remotes, 0);
				c->net_udp.enabled = !eff.disconnected &&
				    eff.net_udp.enabled;
				c->net_udp.local_port = eff.net_udp.local_port;
				for (i = 0; i < eff.net_udp.n_remotes; i++)
					machine_config_add_string(
					    &c->net_udp.n_remotes,
					    &c->net_udp.remotes,
					    eff.net_udp.remotes[i]);
				while (c->net_l2tp.n_remotes > 0)
					machine_config_remove_string(
					    &c->net_l2tp.n_remotes,
					    &c->net_l2tp.remotes, 0);
				c->net_l2tp.enabled = !eff.disconnected &&
				    eff.net_l2tp.enabled;
				c->net_l2tp.local_port = eff.net_l2tp.local_port;
				for (i = 0; i < eff.net_l2tp.n_remotes; i++)
					machine_config_add_string(
					    &c->net_l2tp.n_remotes,
					    &c->net_l2tp.remotes,
					    eff.net_l2tp.remotes[i]);
				c->net_l2tp_session = eff.net_l2tp_session;
				machine_config_set(&c->net_l2tp_cookie,
				    eff.net_l2tp_cookie);
				c->net_l2tp_counter = eff.net_l2tp_counter;
				host_net_profile_free(&eff);
			}
			edits_clear();
		}
	}

	if (c->net_profile[0] != '\0') {
		struct host_net_profile *profs = NULL, eff;
		int n_profs = appdirs_net_profiles(&profs);
		const char *plabels[66];
		char *powned[66];
		const char *pids[66];
		char def_label[160], missing_label[160], sum[160], info[260];
		bool fallback = false;
		int np = 0, psel = 0, i;

		memset(powned, 0, sizeof(powned));
		appdirs_resolve_net_profile("default", &eff);
		snprintf(def_label, sizeof(def_label), "Host Default (%s)",
		    eff.label[0] ? eff.label : eff.id);
		host_net_profile_free(&eff);

		plabels[np] = def_label;
		pids[np++] = "default";
		for (i = 0; i < n_profs && np < 64; i++) {
			char buf[200];
			snprintf(buf, sizeof(buf), "%s [%s]",
			    profs[i].label[0] ? profs[i].label : profs[i].id,
			    profs[i].id);
			CHECK_ALLOCATION(powned[np] = strdup(buf));
			plabels[np] = powned[np];
			pids[np] = profs[i].id;
			if (strcmp(c->net_profile, profs[i].id) == 0)
				psel = np;
			np++;
		}
		if (strcmp(c->net_profile, "default") != 0 && psel == 0) {
			snprintf(missing_label, sizeof(missing_label),
			    "%s (missing on this host -> default)",
			    c->net_profile);
			plabels[np] = missing_label;
			pids[np] = c->net_profile;
			psel = np++;
		}

		row(2, lw);
		mu_label(ctx, "Host profile");
		if (dropdown("net_profile_sel", plabels, np, &psel)) {
			machine_config_set(&c->net_profile, pids[psel]);
			edits_clear();
		}

		machine_config_effective_network(c, &eff, &fallback, NULL);
		profile_summary_text(&eff, sum, sizeof(sum));
		snprintf(info, sizeof(info), "Resolves on this host to: %s%s",
		    sum, fallback ? " (fallback)" : "");
		row(2, lw);
		mu_label(ctx, "");
		mu_label(ctx, info);
		host_net_profile_free(&eff);

		row(2, lw);
		mu_label(ctx, "");
		if (mu_button(ctx, "Manage Host Profiles...")) {
			for (i = 0; i < np; i++)
				free(powned[i]);
			appdirs_free_net_profiles(n_profs, profs);
			open_settings(SETTINGS_NETWORK, SCREEN_EDITOR);
			return;
		}

		for (i = 0; i < np; i++)
			free(powned[i]);
		appdirs_free_net_profiles(n_profs, profs);

		row(1, full);
		mu_label(ctx, "");
		row(1, bw);
		if (mu_button(ctx, "Remove network")) {
			c->net = false;
			edits_clear();
		}
		return;
	}

	net_part("NAT: the simulated gateway (DHCP, DNS, and NAT to the "
	    "host's network)", &c->net_nat);
	if (c->net_nat) {
		row(2, lw);
		gateway_fields();
	}

	if (net_part("UDP: raw Ethernet frames to other emulators",
	    &c->net_udp.enabled) && c->net_udp.local_port == 0 &&
	    c->net_udp.n_remotes == 0)
		machine_config_add_string(&c->net_udp.n_remotes,
		    &c->net_udp.remotes, "localhost:15001");
	if (c->net_udp.enabled)
		link_fields(&c->net_udp, false);

	if (net_part("L2TPv3: static, over UDP", &c->net_l2tp.enabled) &&
	    c->net_l2tp.local_port == 0 && c->net_l2tp.n_remotes == 0)
		machine_config_add_string(&c->net_l2tp.n_remotes,
		    &c->net_l2tp.remotes, "localhost:1701");
	if (c->net_l2tp.enabled)
		link_fields(&c->net_l2tp, true);

	if (net_part("Tap: bridged to a host interface (BPF) or tap device, "
	    "alone", &c->net_tap))
		ui.custom_tap = false;
	if (c->net_tap) {
		row(2, lw);
		bridge_field();
	}

	if (!c->net_nat && !c->net_udp.enabled && !c->net_l2tp.enabled &&
	    !c->net_tap) {
		row(1, full);
		mu_label(ctx, "");
		mu_label(ctx, "(With none of these, the machine's network "
		    "cards only reach each other.)");
	}

	row(1, full);
	mu_label(ctx, "");
	row(1, bw);
	if (mu_button(ctx, "Remove network")) {
		c->net = false;
		edits_clear();
	}
}


static void page_advanced(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	int full[1] = { -1 };
	int lw[2] = { CH(24), CH(20) };
	int sel = 0, i;

	row(2, lw);
	mu_label(ctx, "Emulated clock (Hz)");
	{
		int hz = (int) c->emulated_hz;
		int_field(&hz);
		c->emulated_hz = hz > 0 ? (uint64_t) hz : 0;
	}
	mu_label(ctx, "Byte order");
	for (i = 0; i < 3; i++)
		if (strcasecmp(c->byte_order, order_values[i]) == 0)
			sel = i;
	if (dropdown("byteorder", order_labels, 3, &sel))
		machine_config_set(&c->byte_order, order_values[sel]);
	mu_label(ctx, "Serial number");
	int_field(&c->serial_nr);

	row(1, full);
	check("Random memory contents at startup", &c->random_memory);
	check("Random bootstrap CPU", &c->random_bootstrap_cpu);

	mu_label(ctx, "");
	mu_label(ctx, "Extra devices (as for the debugger's device add):");
	for (i = 0; i < c->n_devices; i++) {
		int w[2] = { -CH(10), -1 };
		mu_push_id(ctx, &i, sizeof(i));
		row(2, w);
		text_field(&c->devices[i]);
		if (mu_button(ctx, "Remove")) {
			machine_config_remove_string(&c->n_devices,
			    &c->devices, i);
			edits_clear();
			mu_pop_id(ctx);
			break;
		}
		mu_pop_id(ctx);
	}
	int aw[1] = { CH(14) };
	row(1, aw);
	if (mu_button(ctx, "Add device")) {
		machine_config_add_string(&c->n_devices, &c->devices, "");
		edits_clear();
	}
}


static void screen_editor(void)
{
	mu_Context *ctx = ui.ctx;
	struct machine_config *c = ui.cfg;
	char *problem;
	int i;

	/*  The pages:  */
	int tw[N_PAGES];
	for (i = 0; i < N_PAGES; i++)
		tw[i] = CH((int) strlen(page_names[i]) + 4);
	row(N_PAGES, tw);
	for (i = 0; i < N_PAGES; i++) {
		mu_push_id(ctx, &i, sizeof(i));
		if (list_item(page_names[i], (int) strlen(page_names[i]),
		    page_names[i], (int) ui.page == i))
			ui.page = (enum page) i;
		mu_pop_id(ctx);
	}

	int full[1] = { -1 };
	mu_layout_row(ctx, 1, full, -row_height() * 2 - ctx->style->padding);
	mu_begin_panel(ctx, page_names[ui.page]);
	switch (ui.page) {
	case PAGE_GENERAL:	page_general(); break;
	case PAGE_FIRMWARE:		page_firmware(); break;
	case PAGE_DRIVES:	page_drives(); break;
	case PAGE_DISPLAY:	page_display(); break;
	case PAGE_NETWORK:	page_network(); break;
	case PAGE_ADVANCED:	page_advanced(); break;
	default:		break;
	}
	mu_end_panel(ctx);

	/*  (Choosing another model for a new machine replaces it.)  */
	c = ui.cfg;

	/*  What's wrong, if anything:  */
	/*  A message, or what's wrong, if anything:  */
	row(1, full);
	problem = machine_config_check_ex(c, true);
	if (ui.pick_open)
		mu_label(ctx, "Waiting for the file chooser...");
	else if (ui.message != NULL)
		mu_label(ctx, ui.message);
	else if (problem != NULL) {
		char buf[600];
		snprintf(buf, sizeof(buf), "Not ready: %s", problem);
		mu_label(ctx, buf);
	} else {
		char *p2 = machine_config_check(c);
		mu_label(ctx, p2 == NULL ? "Ready" : "Ready (missing disk "
		    "images are created when it is saved)");
		free(p2);
	}
	free(problem);

	int bw[5] = { CH(10), -CH(41), CH(11), CH(10), -1 };
	int rw[4] = { CH(10), -CH(22), CH(11), -1 };
	if (ui.running)
		row(4, rw);
	else
		row(5, bw);
	if (mu_button(ctx, ui.running ? "Close" : "Cancel")) {
		ui.screen = SCREEN_LIST;
		free(ui.message);
		ui.message = NULL;
		if (ui.running)
			ui.quit = true;
	}
	mu_label(ctx, c->path != NULL ? c->path : "(not saved yet)");

	/*  (What is in the editor; relative names need its folder.)  */
	if (c->path == NULL)
		mu_label(ctx, "");
	else if (mu_button(ctx, "Export...")) {
		open_export(c);
		return;
	}

	if (ui.running) {
		/*  (Starting it again would use the same disk images.)  */
		if (mu_button(ctx, "Save") && save(false))
			set_message(false, "Saved; the changes take effect "
			    "when the machine is restarted");
		return;
	}
	if (mu_button(ctx, "Save"))
		save(false);
	if (mu_button(ctx, "Save and Start") && save(true))
		start(c);
}


/****************************************************************************/

/*
 *  The window
 */

static void frame(void)
{
	mu_Context *ctx = ui.ctx;
	const char *title = ui.screen == SCREEN_LIST ? "GXemul: Machines" :
	    ui.screen == SCREEN_WIZARD ? "New Virtual Machine" :
	    ui.screen == SCREEN_CLONE ? "Clone Virtual Machine" :
	    ui.screen == SCREEN_SETTINGS ? "Settings" :
	    ui.screen == SCREEN_EXPORT ? "Export a machine" :
	    "Machine configuration";
	mu_Container *cnt;

	/*  Text typed or pasted, a little at a time:  */
	if (ui.pending_len > 0) {
		char chunk[32];
		size_t n = ui.pending_len < sizeof(chunk) - 1 ?
		    ui.pending_len : sizeof(chunk) - 1;
		memcpy(chunk, ui.pending_text, n);
		chunk[n] = '\0';
		mu_input_text(ctx, chunk);
		memmove(ui.pending_text, ui.pending_text + n,
		    ui.pending_len - n);
		ui.pending_len -= n;
	}

	mu_begin(ctx);
	cnt = mu_get_container(ctx, "main");
	cnt->rect = mu_rect(0, 0, ui.out_w, ui.out_h);
	if (mu_begin_window_ex(ctx, "main", cnt->rect, MU_OPT_NOTITLE |
	    MU_OPT_NORESIZE | MU_OPT_NOCLOSE | MU_OPT_NOFRAME |
	    MU_OPT_NOSCROLL)) {
		int full[1] = { -1 };
		row(1, full);
		if (ui.screen == SCREEN_EXPORT && ui.export_cfg->name[0]) {
			char t[300];
			snprintf(t, sizeof(t), "Export %s", ui.export_cfg->name);
			mu_label(ctx, t);
		} else
			mu_label(ctx, ui.screen == SCREEN_EDITOR && ui.cfg !=
			    NULL && ui.cfg->name[0] ? ui.cfg->name : title);

		switch (ui.screen) {
		case SCREEN_LIST:	screen_list(); break;
		case SCREEN_WIZARD:	screen_wizard(); break;
		case SCREEN_CLONE:	screen_clone(); break;
		case SCREEN_EDITOR:	screen_editor(); break;
		case SCREEN_SETTINGS:	screen_settings(); break;
		case SCREEN_EXPORT:	screen_export(); break;
		}

		/*  (The editor and the export show their own messages.)  */
		if (ui.screen != SCREEN_EDITOR && ui.screen != SCREEN_EXPORT) {
			row(1, full);
			if (ui.pick_open)
				mu_label(ctx, "Waiting for the file chooser...");
			else if (ui.message != NULL)
				mu_label(ctx, ui.message);
			else
				mu_label(ctx, "");
		}

		mu_end_window(ctx);
	}
	mu_end(ctx);
}


static void handle_event(const SDL_Event *ev)
{
	mu_Context *ctx = ui.ctx;
	int s = ui.scale;

	switch (ev->type) {
	case SDL_QUIT:
		ui.quit = true;
		break;
	case SDL_WINDOWEVENT:
		if (ev->window.event == SDL_WINDOWEVENT_CLOSE)
			ui.quit = true;
		if (ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
		    ev->window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)
			make_font();
		break;
	case SDL_MOUSEMOTION:
		mu_input_mousemove(ctx, ev->motion.x * s, ev->motion.y * s);
		break;
	case SDL_MOUSEWHEEL:
		mu_input_scroll(ctx, 0, -ev->wheel.y * ui.font_h * 2);
		break;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP: {
		int b = ev->button.button == SDL_BUTTON_LEFT ? MU_MOUSE_LEFT :
		    ev->button.button == SDL_BUTTON_RIGHT ? MU_MOUSE_RIGHT :
		    MU_MOUSE_MIDDLE;
		if (ev->type == SDL_MOUSEBUTTONDOWN)
			mu_input_mousedown(ctx, ev->button.x * s,
			    ev->button.y * s, b);
		else
			mu_input_mouseup(ctx, ev->button.x * s,
			    ev->button.y * s, b);
		break;
	}
	case SDL_TEXTINPUT: {
		size_t n = strlen(ev->text.text);
		if (ui.pending_len + n < sizeof(ui.pending_text)) {
			memcpy(ui.pending_text + ui.pending_len, ev->text.text,
			    n);
			ui.pending_len += n;
		}
		break;
	}
	case SDL_KEYDOWN:
	case SDL_KEYUP: {
		int key = 0;
		SDL_Keycode k = ev->key.keysym.sym;
		if (k == SDLK_BACKSPACE) key = MU_KEY_BACKSPACE;
		if (k == SDLK_RETURN || k == SDLK_KP_ENTER) key = MU_KEY_RETURN;
		if (k == SDLK_LSHIFT || k == SDLK_RSHIFT) key = MU_KEY_SHIFT;
		if (k == SDLK_LCTRL || k == SDLK_RCTRL) key = MU_KEY_CTRL;
		if (k == SDLK_LALT || k == SDLK_RALT) key = MU_KEY_ALT;
		if (key != 0) {
			if (ev->type == SDL_KEYDOWN)
				mu_input_keydown(ctx, key);
			else
				mu_input_keyup(ctx, key);
		}

		/*  Paste (Ctrl+V, or Command+V on macOS):  */
		if (ev->type == SDL_KEYDOWN && k == SDLK_v &&
		    (ev->key.keysym.mod & (KMOD_CTRL | KMOD_GUI))) {
			char *t = SDL_GetClipboardText();
			if (t != NULL) {
				size_t n = strlen(t);
				if (ui.pending_len + n <
				    sizeof(ui.pending_text)) {
					memcpy(ui.pending_text +
					    ui.pending_len, t, n);
					ui.pending_len += n;
				}
				SDL_free(t);
			}
		}

		/*  Escape closes a drop-down list, or leaves the editor:  */
		if (ev->type == SDL_KEYDOWN && k == SDLK_ESCAPE &&
		    ui.open_list != NULL && ui.open_list->open)
			ui.open_list->open = 0;
		else if (ev->type == SDL_KEYDOWN && k == SDLK_ESCAPE &&
		    ui.screen == SCREEN_EXPORT && !ui.pick_open) {
			if (ui.exporting == NULL)
				export_close();
		} else if (ev->type == SDL_KEYDOWN && k == SDLK_ESCAPE &&
		    ui.screen == SCREEN_SETTINGS && !ui.pick_open) {
			rom_dirs_save();
			free(ui.message);
			ui.message = NULL;
			if (ui.settings_from == SCREEN_WIZARD && ui.wiz_active)
				vm_wizard_rescan_roms(&ui.wiz);
			ui.screen = ui.settings_from;
		} else if (ev->type == SDL_KEYDOWN && k == SDLK_ESCAPE &&
		    ui.screen != SCREEN_LIST && !ui.pick_open) {
			ui.screen = SCREEN_LIST;
			if (ui.running)
				ui.quit = true;
		}
		break;
	}
	}
}


bool config_ui_available(void)
{
	return display_backend_available();
}


struct machine_config *config_ui_run(const char *edit_path, bool running,
	const char *problem)
{
	SDL_Event ev;

	memset(&ui, 0, sizeof(ui));
	ui.n_tap_devs = -2;

	SDL_SetMainReady();
	display_sdl_app_hints();
	SDL_SetHint("SDL_FORCE_RAISEWINDOW", "1");
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
	if (SDL_Init(SDL_INIT_VIDEO) != 0) {
		fprintf(stderr, "Couldn't initialize SDL: %s\n",
		    SDL_GetError());
		return NULL;
	}
	/*  Without a window system (e.g. over ssh), SDL falls back to a
	    driver that draws nowhere; nobody would see the window, so don't
	    wait for it to be closed (unless that driver was asked for):  */
	{
		const char *drv = SDL_GetCurrentVideoDriver();
		if (drv != NULL && getenv("SDL_VIDEODRIVER") == NULL &&
		    (strcmp(drv, "offscreen") == 0 ||
		    strcmp(drv, "dummy") == 0)) {
			fprintf(stderr, "No window system to show the "
			    "configuration window on.\n");
			SDL_Quit();
			return NULL;
		}
	}

	/*  SDL2 inhibits the screensaver by default; don't.  */
	SDL_EnableScreenSaver();

	ui.window = SDL_CreateWindow("GXemul", SDL_WINDOWPOS_CENTERED,
	    SDL_WINDOWPOS_CENTERED, WINDOW_W, WINDOW_H,
	    SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
	if (ui.window != NULL)
		ui.renderer = SDL_CreateRenderer(ui.window, -1,
		    SDL_RENDERER_PRESENTVSYNC);
	if (ui.renderer == NULL) {
		fprintf(stderr, "Couldn't open a window: %s\n",
		    SDL_GetError());
		if (ui.window != NULL)
			SDL_DestroyWindow(ui.window);
		return NULL;
	}
	SDL_SetWindowMinimumSize(ui.window, 640, 420);
	display_sdl_set_icon(ui.window);

	/*  Come to the front:  a window of a new process (e.g. the editor
	    that a running machine's Edit Configuration... starts) would
	    otherwise open behind the active one, at least on macOS:  */
	SDL_RaiseWindow(ui.window);
#ifdef __APPLE__
	{
		/*  [NSApp activateIgnoringOtherApps:YES], as gxemul isn't
		    an .app that macOS would activate when it starts:  */
		id app = ((id (*)(Class, SEL)) objc_msgSend)(
		    objc_getClass("NSApplication"),
		    sel_registerName("sharedApplication"));
		((void (*)(id, SEL, BOOL)) objc_msgSend)(app,
		    sel_registerName("activateIgnoringOtherApps:"), YES);
	}
#endif
	SDL_StartTextInput();

	CHECK_ALLOCATION(ui.ctx = (mu_Context *) malloc(sizeof(mu_Context)));
	mu_init(ui.ctx);
	ui.ctx->text_width = text_width;
	ui.ctx->text_height = text_height;
	set_style();
	make_font();

	list_load(NULL);

	if (edit_path != NULL) {
		char *err;
		struct stat st;
		struct machine_config *c = NULL;

		if (stat(edit_path, &st) == 0) {
			c = machine_config_load(edit_path, &err);
			if (c == NULL) {
				fprintf(stderr, "%s\n", err);
				free(err);
				if (running)
					return NULL;
			} else
				open_editor(c, false);
		} else {
			/*  A new machine, to be saved at edit_path:  */
			new_machine(edit_path);
		}
	}
	if (running && ui.screen == SCREEN_EDITOR) {
		ui.running = true;
		set_message(false, "The machine is running: the changes take "
		    "effect when it is restarted");
	}
	if (problem != NULL)
		set_message(true, "%s", problem);

	while (!ui.quit && ui.result == NULL) {
		if (SDL_WaitEventTimeout(&ev, ui.exporting != NULL ? 1 : 50)) {
			handle_event(&ev);
			while (SDL_PollEvent(&ev))
				handle_event(&ev);
		}
		display_files_poll();
		frame();
		render();
	}

	export_close();
	list_free();
	wizard_state_free();
	clone_state_free();
	settings_state_free();
	tap_devs_free();
	free(ui.tap_checked);
	free(ui.tap_problem);
	machine_config_free(ui.cfg);
	free(ui.message);
	free(ui.ctx);
	if (ui.font != NULL)
		SDL_DestroyTexture(ui.font);
	SDL_DestroyRenderer(ui.renderer);
	SDL_DestroyWindow(ui.window);

	return ui.result;
}

#endif	/*  WITH_SDL  */
