/*
 *  Copyright (C) 2003-2021  Anders Gavare.  All rights reserved.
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
 *  The menus of a machine's framebuffer windows, and its status line (see
 *  display.h).  The backend draws them; what the items do is here:
 *
 *	Machine:  Save Screenshot, Record Video, Enter Debugger, Send
 *		  Ctrl+Alt+Del (for a keyboard that takes modifiers), Send
 *		  Break (for a serial console that takes one), the board's
 *		  own actions (machine_add_action(), e.g. its ABORT switch),
 *		  Reset, Edit Configuration (for a machine set up from a
 *		  machine.json), Quit
 *	Media:    for each CD-ROM and tape drive, Load... and Eject
 *
 *  Load... opens the desktop's file chooser (display_files.c), and the
 *  machine keeps running while it is open.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "console.h"
#include "debugger.h"
#include "diskimage.h"
#include "emul.h"
#include "machine.h"
#include "machine_config.h"
#include "misc.h"
#include "net.h"
#include "display.h"
#include "term.h"


extern bool single_step;

/*  How long a message stays in the status line:  */
#define	MESSAGE_MS		5000


static struct menu *menu_new(void)
{
	struct menu *menu;

	CHECK_ALLOCATION(menu = (struct menu *) calloc(1, sizeof(*menu)));
	return menu;
}


static void menu_clear(struct menu *menu)
{
	while (menu->items != NULL) {
		struct menu_item *item = menu->items;
		menu->items = item->next;
		if (item->submenu != NULL) {
			menu_clear(item->submenu);
			free(item->submenu);
		}
		free(item->label);
		free(item);
	}
}


/*  Appends an item to a menu.  A submenu item gets an empty submenu.  */
static struct menu_item *menu_append(struct menu *menu,
	enum menu_item_type type, const char *label, menu_func func,
	void *data)
{
	struct menu_item *item, **p;

	CHECK_ALLOCATION(item = (struct menu_item *) calloc(1, sizeof(*item)));
	item->type = type;
	if (label != NULL)
		CHECK_ALLOCATION(item->label = strdup(label));
	item->enabled = type != MENU_ITEM_SEPARATOR;
	item->func = func;
	item->data = data;
	if (type == MENU_ITEM_SUBMENU)
		item->submenu = menu_new();

	for (p = &menu->items; *p != NULL; p = &(*p)->next)
		;
	*p = item;
	return item;
}


static void menus_changed(struct display_menus *menus)
{
	menus->generation ++;
}


static void status_changed(struct display_menus *menus)
{
	menus->status_generation ++;
}


/*
 *  display_message():
 *
 *  Shows a message in the status line of a machine's windows for a while.
 */
void display_message(struct machine *m, const char *fmt, ...)
{
	struct display_menus *menus = display_menus(m);
	char buf[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	free(menus->message);
	CHECK_ALLOCATION(menus->message = strdup(buf));
	menus->message_expires = display_ticks() + MESSAGE_MS;
	status_changed(menus);
}


/*  Machine menu:  */

static void menu_screenshot(struct machine *m, struct menu_item *item)
{
	display_screenshot(m, NULL);
}


static void menu_record(struct machine *m, struct menu_item *item)
{
	if (display_video_recording())
		display_video_stop();
	else
		display_video_start(m, NULL);
}


static void menu_debugger(struct machine *m, struct menu_item *item)
{
	debugger_activate(0);
}


/*
 *  Edit Configuration: the machine stops, and gxemul starts again with
 *  --edit (see main()).
 */
extern char *progname;

/*
 *  Opens the configuration window for a machine's configuration file, in
 *  another gxemul ("--edit file --no-start"), while the machine keeps
 *  running.  The other gxemul gets no terminal input (it shares this one's
 *  terminal, whose settings it must not touch), and on POSIX hosts, it is
 *  a grandchild, so that it isn't left a zombie when it exits.
 */
static bool spawn_editor(const char *path)
{
#ifdef _WIN32
	const char *args[] = { "--edit", path, "--no-start", NULL };
	return win32_spawn_self(args, true);
#else
	pid_t pid = fork();
	int status;

	if (pid < 0)
		return false;
	if (pid == 0) {
		if (fork() == 0) {
			int fd = open("/dev/null", O_RDONLY);
			if (fd >= 0)
				dup2(fd, 0);
			setsid();
			execlp(progname, progname, "--edit", path,
			    "--no-start", (char *) NULL);
			_exit(1);
		}
		_exit(0);
	}
	waitpid(pid, &status, 0);
	return true;
#endif
}

static void menu_edit_config(struct machine *m, struct menu_item *item)
{
	(void) item;
	if (spawn_editor(m->config_path))
		display_message(m, "Editing the configuration in another "
		    "window; changes take effect when the machine is "
		    "restarted");
	else
		display_message(m, "Could not open the configuration window");
}


extern bool emul_shutdown;
extern bool restart_machine;

/*  View menu:  sizes the machine's windows (zoom in percent, 0 = fit):  */

static const char *zoom_labels[4] = { "Fit the Screen", "Actual Size",
	"Half Size", "Double Size" };
static const int zoom_values[4] = { 0, 100, 50, 200 };

static void menu_zoom(struct machine *m, struct menu_item *item)
{
	int i;

	m->display_md.zoom = (int) (intptr_t) item->data;
	for (i = 0; i < m->display_md.n_fb_windows; i++)
		display_backend_zoom(m->display_md.fb_windows[i]);
	display_menus_update(m);
}


/*  Stops the machine, and starts it again (see restart() in main.c):  */
static void menu_reset(struct machine *m, struct menu_item *item)
{
	(void) item;
	display_message(m, "Resetting...");
	restart_machine = true;
	emul_shutdown = true;
}


/*  Ctrl+Alt+Del, which the host's desktop may keep for itself (the
    Windows NT logon needs it):  */
static void menu_ctrl_alt_del(struct machine *m, struct menu_item *item)
{
	(void) item;
	display_key(m, DISPLAY_KEY_DELETE, DISPLAY_MOD_CTRL | DISPLAY_MOD_ALT);
}


/*  A BREAK on the serial console's line:  */
static void menu_break(struct machine *m, struct menu_item *item)
{
	(void) item;
	console_send_break(m->main_console_handle);
}


/*  One of the board's actions (machine_add_action()):  */
static void menu_action(struct machine *m, struct menu_item *item)
{
	int i = (int) (intptr_t) item->data;

	m->actions.f[i](m, m->actions.extra[i]);
}


static void menu_quit(struct machine *m, struct menu_item *item)
{
	printf("[ Quit was chosen in the menu; shutting down ]\n");
	emul_shutdown = true;
}


/*  Terminal menu (shown when the machine has a built-in terminal window):  */

static struct term_fb *machine_term_fb(struct machine *m)
{
	for (int i = 0; i < m->display_md.n_fb_windows; i++)
		if (m->display_md.fb_windows[i]->term != NULL)
			return m->display_md.fb_windows[i]->term;
	return NULL;
}

static void menu_term_paste(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);
	char *text;

	(void) item;
	if (tf == NULL)
		return;
	text = display_backend_clipboard_get();
	if (text != NULL) {
		term_fb_paste(tf, text);
		free(text);
	}
}

static void menu_term_copy(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);

	(void) item;
	if (tf != NULL)
		term_fb_copy_screen(tf);
}

static void menu_term_clear_sb(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);

	(void) item;
	if (tf != NULL)
		term_fb_clear_scrollback(tf);
}

static void menu_term_reset(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);

	(void) item;
	if (tf != NULL)
		term_fb_reset(tf);
}

static void menu_term_bs_del(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);

	(void) item;
	if (tf != NULL) {
		bool del = !term_fb_get_backspace_del(tf);
		char *err = NULL;
		term_fb_set_backspace_del(tf, del);
		machine_config_persist_serial_terminal(m, NULL, NULL, NULL,
		    del ? 1 : 0, &err);
		free(err);
	}
}

static void menu_term_personality(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);
	const struct term_personality *p =
	    (const struct term_personality *) item->data;

	if (p != NULL) {
		char *err = NULL;
		free(m->serial_terminal);
		CHECK_ALLOCATION(m->serial_terminal = strdup(p->name));
		if (tf != NULL)
			term_fb_set_personality(tf, p);
		machine_config_persist_serial_terminal(m, p->name, NULL, NULL,
		    -1, &err);
		free(err);
		console_tcp_generation ++;
		display_message(m, "Terminal: %s", p->label);
	}
}

static const struct {
	const char	*label;
	int		cols;
	int		rows;
} term_size_presets[4] = {
	{ "80x24",  80,  24 },
	{ "80x25",  80,  25 },
	{ "132x24", 132, 24 },
	{ "132x43", 132, 43 }
};

static void menu_term_size(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);
	int idx = (int) (intptr_t) item->data;

	if (tf != NULL && idx >= 0 && idx < 4) {
		char *err = NULL;
		term_fb_set_size(tf, term_size_presets[idx].cols,
		    term_size_presets[idx].rows);
		machine_config_persist_serial_terminal(m, NULL,
		    term_size_presets[idx].label, NULL, -1, &err);
		free(err);
		display_message(m, "Terminal size: %s",
		    term_size_presets[idx].label);
	}
}

static void menu_term_theme(struct machine *m, struct menu_item *item)
{
	struct term_fb *tf = machine_term_fb(m);
	enum term_theme theme = (enum term_theme) (intptr_t) item->data;

	if (tf != NULL) {
		char *err = NULL;
		term_fb_set_theme(tf, theme);
		machine_config_persist_serial_terminal(m, NULL, NULL,
		    term_theme_name(theme), -1, &err);
		free(err);
	}
}


/*  Media menu:  */

static const char *basename_of(const char *path)
{
	const char *p = strrchr(path, '/');
#ifdef _WIN32
	const char *q = strrchr(path, '\\');
	if (q != NULL && (p == NULL || q > p))
		p = q;
#endif
	return p == NULL ? path : p + 1;
}


static void media_loaded(struct machine *m, const char *path, void *data)
{
	struct diskimage *d = (struct diskimage *) data;
	char name[40], err[200];

	if (path == NULL)
		return;

	diskimage_device_name(d, name, sizeof(name));
	if (diskimage_load_medium(d, path, err, sizeof(err))) {
		printf("[ %s: loaded %s ]\n", name, path);
		display_message(m, "%s: loaded %s", name, basename_of(path));
	} else {
		printf("[ %s: could not load %s: %s ]\n", name, path, err);
		display_message(m, "Could not load %s: %s", basename_of(path),
		    err);
	}
}


static void menu_media_load(struct machine *m, struct menu_item *item)
{
	struct diskimage *d = (struct diskimage *) item->data;
	char name[40], title[80];

	diskimage_device_name(d, name, sizeof(name));
	snprintf(title, sizeof(title), "Load %s", name);

	/*  Start in the folder last chosen from, or else in that of the last
	    medium (relative names are in the current directory):  */
	char *start;
	const char *base = basename_of(d->fname);
	if (appdirs_last_dir() != NULL) {
		CHECK_ALLOCATION(start = strdup(appdirs_last_dir()));
	} else if (base != d->fname) {
		CHECK_ALLOCATION(start = strdup(d->fname));
		start[base - d->fname - (base - d->fname > 1)] = '\0';
	} else
		CHECK_ALLOCATION(start = strdup("."));

	display_choose_file(m, title, start, media_loaded, d);
	free(start);
}


static void menu_media_eject(struct machine *m, struct menu_item *item)
{
	struct diskimage *d = (struct diskimage *) item->data;
	char name[40];

	diskimage_device_name(d, name, sizeof(name));
	printf("[ %s: ejected %s ]\n", name, d->fname);
	diskimage_eject_medium(d);
}


/*  Rebuilds the Media menu and the media status, if the media changed.  */
static void media_update(struct machine *m, struct display_menus *menus)
{
	struct menu_item *item;
	size_t status_len = 1;
	char *status;

	if (menus->media_generation == diskimage_media_generation &&
	    menus->media_status != NULL)
		return;
	menus->media_generation = diskimage_media_generation;

	menu_clear(menus->media);
	CHECK_ALLOCATION(status = (char *) calloc(1, status_len));

	for (struct diskimage *d = m->first_diskimage; d != NULL; d = d->next) {
		char name[40], label[300];

		if (!diskimage_is_removable(d))
			continue;

		diskimage_device_name(d, name, sizeof(name));
		snprintf(label, sizeof(label), "%s: %s", name,
		    d->no_medium ? "empty" : basename_of(d->fname));

		item = menu_append(menus->media, MENU_ITEM_SUBMENU, label,
		    NULL, NULL);
		struct menu *submenu = item->submenu;
		item = menu_append(submenu, MENU_ITEM_ACTION, "Load...",
		    menu_media_load, d);
		item->enabled = display_can_choose_files();
		item = menu_append(submenu, MENU_ITEM_ACTION, "Eject",
		    menu_media_eject, d);
		item->enabled = !d->no_medium;

		status_len += strlen(label) + 4;
		CHECK_ALLOCATION(status = (char *) realloc(status, status_len));
		if (status[0] != '\0')
			strcat(status, "    ");
		strcat(status, label);
	}

	if (menus->media->items == NULL) {
		item = menu_append(menus->media, MENU_ITEM_ACTION,
		    "No removable drives", NULL, NULL);
		item->enabled = false;
	}

	free(menus->media_status);
	menus->media_status = status;
	menus_changed(menus);
	status_changed(menus);
}


static char *net_menu_strdup(struct display_menus *menus, const char *s)
{
	char *copy;

	CHECK_ALLOCATION(copy = strdup(s));
	CHECK_ALLOCATION(menus->net_item_strs = (char **) realloc(
	    menus->net_item_strs,
	    (size_t) (menus->n_net_item_strs + 1) * sizeof(char *)));
	menus->net_item_strs[menus->n_net_item_strs++] = copy;
	return copy;
}


static void net_menu_free_strs(struct display_menus *menus)
{
	int i;

	for (i = 0; i < menus->n_net_item_strs; i++)
		free(menus->net_item_strs[i]);
	free(menus->net_item_strs);
	menus->net_item_strs = NULL;
	menus->n_net_item_strs = 0;
}


static void menu_net_select_profile(struct machine *m, struct menu_item *item)
{
	const char *id = (const char *) item->data;
	struct host_net_profile prof;
	char *err = NULL;

	if (m->emul == NULL || m->emul->net == NULL || id == NULL)
		return;

	appdirs_resolve_net_profile(id, &prof);
	if (net_switch_backend(m->emul->net, &prof, &err)) {
		display_message(m, "Network: %s",
		    prof.label[0] ? prof.label : prof.id);
		/*  Persist per-host override when VM uses a portable profile:  */
		if (m->config_path != NULL) {
			char *cerr = NULL;
			struct machine_config *c =
			    machine_config_load(m->config_path, &cerr);
			free(cerr);
			if (c != NULL) {
				if (c->net_profile[0] != '\0')
					appdirs_vm_override_set(m->config_path,
					    "network_profile", prof.id);
				machine_config_free(c);
			}
		}
	} else {
		display_message(m, "Network error: %s",
		    err != NULL ? err : "failed");
		free(err);
	}
	host_net_profile_free(&prof);
}


static void menu_net_select_tap(struct machine *m, struct menu_item *item)
{
	const char *dev = (const char *) item->data;
	struct host_net_profile prof;
	char *err = NULL;

	if (m->emul == NULL || m->emul->net == NULL || dev == NULL)
		return;

	host_net_profile_init(&prof);
	prof.net_tap = true;
	machine_config_set(&prof.net_tapdev, dev);
	if (net_switch_backend(m->emul->net, &prof, &err)) {
		display_message(m, "Network: Tap (%s)", dev);
	} else {
		display_message(m, "Tap error: %s",
		    err != NULL ? err : "failed");
		free(err);
	}
	host_net_profile_free(&prof);
}


static void network_update(struct machine *m, struct display_menus *menus)
{
	struct net *net;
	struct menu_item *item;
	struct host_net_profile *profs = NULL;
	char status[160], line[200];
	int n_profs, i;

	if (menus->network == NULL || m->emul == NULL || m->emul->net == NULL)
		return;
	if (menus->net_initialized &&
	    menus->net_generation == net_config_generation)
		return;

	menus->net_initialized = true;
	menus->net_generation = net_config_generation;
	net = m->emul->net;

	menu_clear(menus->network);
	net_menu_free_strs(menus);

	if (net->n_nics > 0 && net->nic_data[0] != NULL) {
		const uint8_t *mac = net->nic_data[0]->mac_address;
		snprintf(line, sizeof(line),
		    "NIC: %02x:%02x:%02x:%02x:%02x:%02x",
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		item = menu_append(menus->network, MENU_ITEM_ACTION, line,
		    NULL, NULL);
		item->enabled = false;
	}

	net_status_string(net, status, sizeof(status));
	snprintf(line, sizeof(line), "Link: %s", status);
	item = menu_append(menus->network, MENU_ITEM_ACTION, line, NULL, NULL);
	item->enabled = false;
	menu_append(menus->network, MENU_ITEM_SEPARATOR, NULL, NULL, NULL);

	n_profs = appdirs_net_profiles(&profs);
	for (i = 0; i < n_profs; i++) {
		char *id_copy = net_menu_strdup(menus, profs[i].id);
		const char *lbl = profs[i].label[0] ? profs[i].label :
		    profs[i].id;
		item = menu_append(menus->network, MENU_ITEM_CHECK, lbl,
		    menu_net_select_profile, id_copy);
		if (net->active_profile_id != NULL &&
		    net->active_profile_id[0] != '\0')
			item->checked =
			    strcmp(net->active_profile_id, profs[i].id) == 0;
		else if (strcmp(profs[i].id, "isolated") == 0)
			item->checked = (!net->gateway && net->tapdev == NULL &&
			    net->local_port_socket < 0 &&
			    net->remote_nets == NULL);
		else if (strcmp(profs[i].id, "nat") == 0)
			item->checked = (net->gateway && net->tapdev == NULL &&
			    net->local_port_socket < 0 &&
			    net->remote_nets == NULL);
	}
	appdirs_free_net_profiles(n_profs, profs);

	/*  Direct host interface / Tap submenu:  */
	{
		char **names = NULL, **descs = NULL;
		int n_devs = net_tap_list(&names, &descs);
		if (n_devs > 0) {
			menu_append(menus->network, MENU_ITEM_SEPARATOR, NULL,
			    NULL, NULL);
			item = menu_append(menus->network, MENU_ITEM_SUBMENU,
			    "Host Interface / Tap", NULL, NULL);
			for (i = 0; i < n_devs; i++) {
				char *dev_copy = net_menu_strdup(menus,
				    names[i]);
				struct menu_item *ti = menu_append(
				    item->submenu, MENU_ITEM_CHECK, descs[i],
				    menu_net_select_tap, dev_copy);
				ti->checked = (net->tapdev != NULL &&
				    (strcasecmp(net->tapdev, names[i]) == 0 ||
				    strcasecmp(net->tapdev, descs[i]) == 0));
				free(names[i]);
				free(descs[i]);
			}
		}
		free(names);
		free(descs);
	}

	menus_changed(menus);
}


#define	SERIAL_ACTION_UNBIND		0xffff
#define	SERIAL_ACTION_DISCONNECT	0xfffe
#define	SERIAL_MENU_PACK(h, p)		((void *) (uintptr_t) \
	((((uintptr_t) (h)) << 16) | ((uintptr_t) (p) & 0xffff)))

static void menu_serial_action(struct machine *m, struct menu_item *item)
{
	uintptr_t v = (uintptr_t) item->data;
	int handle = (int) (v >> 16);
	int port = (int) (v & 0xffff);
	char err[200];

	if (port == SERIAL_ACTION_UNBIND) {
		console_tcp_unbind(handle);
		display_message(m, "Serial handle %i: TCP listener stopped",
		    handle);
	} else if (port == SERIAL_ACTION_DISCONNECT) {
		console_tcp_disconnect_client(handle);
		display_message(m, "Serial handle %i: TCP client disconnected",
		    handle);
	} else {
		int bound = console_tcp_bind(handle, port, err, sizeof(err));
		if (bound > 0)
			display_message(m,
			    "Serial handle %i listening on localhost:%i",
			    handle, bound);
		else
			display_message(m, "Serial TCP error: %s", err);
	}
}


static void menu_serial_vt100(struct machine *m, struct menu_item *item)
{
	int cur = console_get_vt100(m->main_console_handle);
	int next = !cur;

	(void) item;
	console_set_vt100(m->main_console_handle, next);
	m->vt100_7bit = next != 0;
	console_tcp_generation ++;
	display_message(m, "7-bit VT100 translation: %s",
	    next ? "on" : "off");
}


static void menu_serial_open_window(struct machine *m, struct menu_item *item)
{
	const char *ptype = m->serial_terminal;
	const char *theme = m->serial_theme;

	(void) item;
	if (machine_term_fb(m) != NULL)
		return;
	if (ptype == NULL || ptype[0] == '\0')
		ptype = "vt220";
	if (term_fb_create(m, m->main_console_handle, ptype, theme,
	    m->serial_cols, m->serial_rows, m->serial_backspace_del,
	    true) != NULL) {
		console_tcp_generation ++;
		display_message(m, "Opened serial terminal window (%s)", ptype);
	} else {
		display_message(m, "Could not open serial terminal window");
	}
}


static void serial_update(struct machine *m, struct display_menus *menus)
{
	static const int quick_ports[] = { 2000, 2001, 4000, 4001 };
	struct console_port_info ports[16];
	int n, i, k;

	if (menus->serial == NULL)
		return;
	if (menus->serial_initialized &&
	    menus->serial_generation == console_tcp_generation)
		return;

	menus->serial_initialized = true;
	menus->serial_generation = console_tcp_generation;
	menu_clear(menus->serial);

	n = console_list_ports(m, ports, 16);
	if (n == 0) {
		struct menu_item *it = menu_append(menus->serial,
		    MENU_ITEM_ACTION, "No serial ports", NULL, NULL);
		it->enabled = false;
		menus_changed(menus);
		return;
	}

	for (i = 0; i < n; i++) {
		char label[200], plbl[80];
		struct menu_item *pitem, *it;
		struct menu *sub;

		if (ports[i].tcp_listening) {
			snprintf(label, sizeof(label),
			    "Port %i (%s): TCP :%i%s",
			    ports[i].handle, ports[i].name, ports[i].tcp_port,
			    ports[i].tcp_connected ? " (connected)" :
			    " (listening)");
		} else {
			snprintf(label, sizeof(label), "Port %i (%s): %s",
			    ports[i].handle, ports[i].name,
			    ports[i].has_window ? "Built-in Window" : "Local");
		}

		pitem = menu_append(menus->serial, MENU_ITEM_SUBMENU, label,
		    NULL, NULL);
		sub = pitem->submenu;

		it = menu_append(sub, MENU_ITEM_CHECK,
		    ports[i].has_window ? "Built-in Window only (no TCP)" :
		    "Local only (no TCP)",
		    menu_serial_action,
		    SERIAL_MENU_PACK(ports[i].handle, SERIAL_ACTION_UNBIND));
		it->checked = !ports[i].tcp_listening;

		it = menu_append(sub, MENU_ITEM_CHECK,
		    "Listen on TCP (auto port 4000+)",
		    menu_serial_action,
		    SERIAL_MENU_PACK(ports[i].handle, 0));
		it->checked = ports[i].tcp_listening;

		for (k = 0; k < 4; k++) {
			snprintf(plbl, sizeof(plbl), "Listen on TCP :%i",
			    quick_ports[k]);
			it = menu_append(sub, MENU_ITEM_CHECK, plbl,
			    menu_serial_action,
			    SERIAL_MENU_PACK(ports[i].handle, quick_ports[k]));
			it->checked = ports[i].tcp_listening &&
			    ports[i].tcp_port == quick_ports[k];
		}

		menu_append(sub, MENU_ITEM_SEPARATOR, NULL, NULL, NULL);
		it = menu_append(sub, MENU_ITEM_ACTION,
		    "Disconnect TCP Client", menu_serial_action,
		    SERIAL_MENU_PACK(ports[i].handle,
		    SERIAL_ACTION_DISCONNECT));
		it->enabled = ports[i].tcp_connected;
	}

	/*  Runtime serial terminal personality & 7-bit VT100 translation:  */
	{
		int np = 0;
		const struct term_personality *const *plist =
		    term_personalities(&np);
		struct term_fb *tf = machine_term_fb(m);
		const struct term_personality *cur_p = tf != NULL ?
		    term_fb_get_personality(tf) :
		    term_find_personality(m->serial_terminal);
		struct menu_item *pitem, *it;

		menu_append(menus->serial, MENU_ITEM_SEPARATOR, NULL, NULL,
		    NULL);
		pitem = menu_append(menus->serial, MENU_ITEM_SUBMENU,
		    "Terminal Personality", NULL, NULL);
		for (i = 0; i < np; i++) {
			it = menu_append(pitem->submenu, MENU_ITEM_CHECK,
			    plist[i]->label, menu_term_personality,
			    (void *) plist[i]);
			it->checked = (plist[i] == cur_p);
		}
		it = menu_append(menus->serial, MENU_ITEM_CHECK,
		    "7-bit VT100 translation", menu_serial_vt100, NULL);
		it->checked = console_get_vt100(m->main_console_handle) != 0;

		if (tf == NULL && m->main_console_handle > MAIN_CONSOLE) {
			menu_append(menus->serial, MENU_ITEM_ACTION,
			    "Open Serial Terminal Window",
			    menu_serial_open_window, NULL);
		}
	}

	menus_changed(menus);
}


/*
 *  display_menus():
 *
 *  Returns a machine's menus, making them the first time.
 */
struct display_menus *display_menus(struct machine *m)
{
	struct display_menus *menus = m->display_md.menus;
	struct menu_item *item;

	if (menus != NULL)
		return menus;

	CHECK_ALLOCATION(menus = (struct display_menus *)
	    calloc(1, sizeof(*menus)));
	m->display_md.menus = menus;
	menus->bar = menu_new();

	item = menu_append(menus->bar, MENU_ITEM_SUBMENU, "Machine", NULL, NULL);
	struct menu *machine = item->submenu;
	menu_append(machine, MENU_ITEM_ACTION, "Save Screenshot",
	    menu_screenshot, NULL);
	menus->record = menu_append(machine, MENU_ITEM_CHECK, "Record Video",
	    menu_record, NULL);
	menu_append(machine, MENU_ITEM_SEPARATOR, NULL, NULL, NULL);
	menus->debugger = menu_append(machine, MENU_ITEM_ACTION,
	    "Enter Debugger", menu_debugger, NULL);
	menu_append(machine, MENU_ITEM_SEPARATOR, NULL, NULL, NULL);
	if (console_keys_with_modifiers(m->main_console_handle))
		menu_append(machine, MENU_ITEM_ACTION, "Send Ctrl+Alt+Del",
		    menu_ctrl_alt_del, NULL);
	if (console_takes_breaks(m->main_console_handle))
		menu_append(machine, MENU_ITEM_ACTION, "Send Break",
		    menu_break, NULL);
	if (m->actions.n > 0) {
		menus->n_action_items = m->actions.n;
		CHECK_ALLOCATION(menus->action_items = (struct menu_item **)
		    calloc((size_t) m->actions.n,
		    sizeof(*menus->action_items)));
	}
	for (int i = 0; i < m->actions.n; i++) {
		struct menu *parent = machine;
		enum menu_item_type type = m->actions.checked[i] != NULL ?
		    MENU_ITEM_CHECK : MENU_ITEM_ACTION;

		if (m->actions.submenu[i] != NULL) {
			struct menu_item *sub = NULL;
			for (struct menu_item *it = machine->items;
			    it != NULL; it = it->next) {
				if (it->type == MENU_ITEM_SUBMENU &&
				    it->label != NULL &&
				    strcmp(it->label,
				    m->actions.submenu[i]) == 0) {
					sub = it;
					break;
				}
			}
			if (sub == NULL)
				sub = menu_append(machine, MENU_ITEM_SUBMENU,
				    m->actions.submenu[i], NULL, NULL);
			parent = sub->submenu;
		}
		menus->action_items[i] = menu_append(parent, type,
		    m->actions.label[i], menu_action, (void *) (intptr_t) i);
	}
	menu_append(machine, MENU_ITEM_ACTION, "Reset", menu_reset, NULL);
	if (m->config_path != NULL)
		menu_append(machine, MENU_ITEM_ACTION,
		    "Edit Configuration...", menu_edit_config, NULL);
	menu_append(machine, MENU_ITEM_ACTION, "Quit", menu_quit, NULL);

	item = menu_append(menus->bar, MENU_ITEM_SUBMENU, "View", NULL, NULL);
	for (int i = 0; i < 4; i++)
		menus->zoom[i] = menu_append(item->submenu, MENU_ITEM_CHECK,
		    zoom_labels[i], menu_zoom, (void *) (intptr_t)
		    zoom_values[i]);

	if (machine_term_fb(m) != NULL) {
		int np = 0;
		const struct term_personality *const *plist =
		    term_personalities(&np);
		struct menu_item *titem = menu_append(menus->bar,
		    MENU_ITEM_SUBMENU, "Terminal", NULL, NULL);
		struct menu *tm = titem->submenu;

		menu_append(tm, MENU_ITEM_ACTION, "Paste",
		    menu_term_paste, NULL);
		menu_append(tm, MENU_ITEM_ACTION, "Copy Screen",
		    menu_term_copy, NULL);
		menu_append(tm, MENU_ITEM_ACTION, "Clear Scrollback",
		    menu_term_clear_sb, NULL);
		menu_append(tm, MENU_ITEM_ACTION, "Reset Terminal",
		    menu_term_reset, NULL);
		menus->term_bs_del = menu_append(tm, MENU_ITEM_CHECK,
		    "Backspace sends DEL", menu_term_bs_del, NULL);
		menu_append(tm, MENU_ITEM_SEPARATOR, NULL, NULL, NULL);

		struct menu_item *pitem = menu_append(tm, MENU_ITEM_SUBMENU,
		    "Personality", NULL, NULL);
		menus->n_term_personalities = np;
		CHECK_ALLOCATION(menus->term_personalities =
		    (struct menu_item **) calloc((size_t) np,
		    sizeof(*menus->term_personalities)));
		for (int i = 0; i < np; i++)
			menus->term_personalities[i] = menu_append(
			    pitem->submenu, MENU_ITEM_CHECK, plist[i]->label,
			    menu_term_personality, (void *) plist[i]);

		struct menu_item *sitem = menu_append(tm, MENU_ITEM_SUBMENU,
		    "Size", NULL, NULL);
		for (int i = 0; i < 4; i++)
			menus->term_sizes[i] = menu_append(sitem->submenu,
			    MENU_ITEM_CHECK, term_size_presets[i].label,
			    menu_term_size, (void *) (intptr_t) i);

		struct menu_item *thitem = menu_append(tm, MENU_ITEM_SUBMENU,
		    "Theme", NULL, NULL);
		for (int i = 0; i < TERM_THEME_COUNT; i++)
			menus->term_themes[i] = menu_append(thitem->submenu,
			    MENU_ITEM_CHECK,
			    term_theme_label((enum term_theme) i),
			    menu_term_theme, (void *) (intptr_t) i);
	}

	item = menu_append(menus->bar, MENU_ITEM_SUBMENU, "Media", NULL, NULL);
	menus->media = item->submenu;

	if (m->emul != NULL && m->emul->net != NULL) {
		item = menu_append(menus->bar, MENU_ITEM_SUBMENU, "Network",
		    NULL, NULL);
		menus->network = item->submenu;
	}

	if (console_list_ports(m, NULL, 0) > 0) {
		item = menu_append(menus->bar, MENU_ITEM_SUBMENU, "Serial",
		    NULL, NULL);
		menus->serial = item->submenu;
	}

	display_menus_update(m);
	return menus;
}


/*
 *  display_menus_update():
 *
 *  Brings a machine's menus and status line up to date.  (The media, the
 *  recording and the debugger can also change from debugger commands.)
 */
void display_menus_update(struct machine *m)
{
	struct display_menus *menus = display_menus(m);

	media_update(m, menus);
	network_update(m, menus);
	serial_update(m, menus);

	if (menus->record->checked != display_video_recording()) {
		menus->record->checked = display_video_recording();
		menus_changed(menus);
	}
	for (int i = 0; i < 4; i++)
		if (menus->zoom[i]->checked !=
		    (m->display_md.zoom == zoom_values[i])) {
			menus->zoom[i]->checked = !menus->zoom[i]->checked;
			menus_changed(menus);
		}
	if (menus->debugger->enabled == single_step) {
		menus->debugger->enabled = !single_step;
		menus_changed(menus);
	}
	{
		struct term_fb *tf = machine_term_fb(m);
		if (tf != NULL) {
			if (menus->term_bs_del != NULL &&
			    menus->term_bs_del->checked !=
			    term_fb_get_backspace_del(tf)) {
				menus->term_bs_del->checked =
				    term_fb_get_backspace_del(tf);
				menus_changed(menus);
			}
			const struct term_personality *cur_p =
			    term_fb_get_personality(tf);
			for (int i = 0; i < menus->n_term_personalities; i++) {
				bool ch = menus->term_personalities[i]->data ==
				    cur_p;
				if (menus->term_personalities[i]->checked != ch) {
					menus->term_personalities[i]->checked = ch;
					menus_changed(menus);
				}
			}
			int cur_cols = 0, cur_rows = 0;
			term_fb_get_size(tf, &cur_cols, &cur_rows);
			for (int i = 0; i < 4; i++) {
				bool ch = cur_cols == term_size_presets[i].cols &&
				    cur_rows == term_size_presets[i].rows;
				if (menus->term_sizes[i] != NULL &&
				    menus->term_sizes[i]->checked != ch) {
					menus->term_sizes[i]->checked = ch;
					menus_changed(menus);
				}
			}
			enum term_theme cur_t = term_fb_get_theme(tf);
			for (int i = 0; i < TERM_THEME_COUNT; i++) {
				bool ch = (i == (int) cur_t);
				if (menus->term_themes[i] != NULL &&
				    menus->term_themes[i]->checked != ch) {
					menus->term_themes[i]->checked = ch;
					menus_changed(menus);
				}
			}
		}
	}
	for (int i = 0; i < menus->n_action_items && i < m->actions.n; i++) {
		if (m->actions.checked[i] == NULL ||
		    menus->action_items[i] == NULL)
			continue;
		bool checked = m->actions.checked[i](m, m->actions.extra[i]);
		if (menus->action_items[i]->checked != checked) {
			menus->action_items[i]->checked = checked;
			menus_changed(menus);
		}
	}

	if (menus->message != NULL &&
	    (int32_t) (display_ticks() - menus->message_expires) >= 0) {
		free(menus->message);
		menus->message = NULL;
		status_changed(menus);
	}
}


/*
 *  display_menu_activate():
 *
 *  Does what an item does, when it's chosen.
 */
void display_menu_activate(struct machine *m, struct menu_item *item)
{
	if (!item->enabled || item->func == NULL)
		return;

	item->func(m, item);
	display_menus_update(m);
}
