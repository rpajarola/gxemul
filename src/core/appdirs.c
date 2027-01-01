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
 *  GXemul's own state, kept between runs (the list of recently used machine
 *  configurations), and where new machines go by default:
 *
 *	macOS:    ~/Library/Application Support/gxemul/
 *	Windows:  %APPDATA%\gxemul\
 *	others:   $XDG_CONFIG_HOME/gxemul/ (~/.config/gxemul/)
 *
 *  recent.json there is a JSON list of configuration file names, most
 *  recently used first.  settings.json holds the directory last used in a
 *  file chooser ("last_dir"), and the directories searched for ROM images
 *  ("roms_dir", the common one, if not the default, and "rom_dirs", the
 *  others).  New machines are saved in
 *  ~/GXemul by default (Documents\GXemul on Windows), and ROM images go in
 *  its ROMs folder.  ROM images are also looked for in installed and MAME
 *  ROM directories (see appdirs_rom_search_path()), and those taken out of
 *  zip archives are kept in a cache directory (appdirs_cache_dir()).
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include "machine_config.h"
#include "misc.h"
#include "net.h"
#include "thirdparty/cJSON.h"

#define	MAX_RECENT	20

static char *state_dir_cache = NULL;
static char *machines_dir_default = NULL;
static char *roms_dir_default = NULL;
static char *cache_dir_cache = NULL;
static cJSON *settings = NULL;

static cJSON *settings_get(void);
static void settings_write(void);


/*  Creates a directory and its parents (like mkdir -p):  */
static void make_dirs(const char *path)
{
	char *p, *s;

	CHECK_ALLOCATION(s = strdup(path));
	for (p = s + 1; *p; p++)
		if (*p == '/' || *p == '\\') {
			char c = *p;
			*p = '\0';
#ifdef _WIN32
			mkdir(s);
#else
			mkdir(s, 0755);
#endif
			*p = c;
		}
#ifdef _WIN32
	mkdir(s);
#else
	mkdir(s, 0755);
#endif
	free(s);
}


static char *home_dir(void)
{
	const char *h = getenv("HOME");
#ifdef _WIN32
	if (h == NULL)
		h = getenv("USERPROFILE");
#endif
	return h != NULL ? (char *) h : (char *) ".";
}


/*
 *  appdirs_state_dir():
 *
 *  Returns GXemul's state directory (creating it if needed).
 */
const char *appdirs_state_dir(void)
{
	char buf[4096];

	if (state_dir_cache != NULL)
		return state_dir_cache;

#if defined(_WIN32)
	{
		const char *a = getenv("APPDATA");
		snprintf(buf, sizeof(buf), "%s\\gxemul", a ? a : home_dir());
	}
#elif defined(__APPLE__)
	snprintf(buf, sizeof(buf), "%s/Library/Application Support/gxemul",
	    home_dir());
#else
	{
		const char *x = getenv("XDG_CONFIG_HOME");
		if (x != NULL && x[0] == '/')
			snprintf(buf, sizeof(buf), "%s/gxemul", x);
		else
			snprintf(buf, sizeof(buf), "%s/.config/gxemul",
			    home_dir());
	}
#endif

	make_dirs(buf);
	CHECK_ALLOCATION(state_dir_cache = strdup(buf));
	return state_dir_cache;
}


/*
 *  appdirs_machines_dir(), appdirs_set_machines_dir():
 *
 *  Returns the directory where new machines are created by default.
 */
const char *appdirs_machines_dir(void)
{
	cJSON *d = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "machines_dir");
	char buf[4096];

	if (cJSON_IsString(d) && d->valuestring[0])
		return d->valuestring;
	if (machines_dir_default != NULL)
		return machines_dir_default;
#ifdef _WIN32
	snprintf(buf, sizeof(buf), "%s\\Documents\\GXemul", home_dir());
#else
	snprintf(buf, sizeof(buf), "%s/GXemul", home_dir());
#endif
	CHECK_ALLOCATION(machines_dir_default = strdup(buf));
	return machines_dir_default;
}

void appdirs_set_machines_dir(const char *dir)
{
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(),
	    "machines_dir");
	if (dir != NULL && dir[0])
		cJSON_AddStringToObject(settings_get(), "machines_dir", dir);
	/*  Default ROMs dir tracks machines_dir:  */
	free(roms_dir_default);
	roms_dir_default = NULL;
	settings_write();
}


/*
 *  appdirs_media_dir(), appdirs_set_media_dir():
 *
 *  The default directory for installation media (ISOs, tapes), or NULL if
 *  not configured.
 */
const char *appdirs_media_dir(void)
{
	cJSON *d = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "media_dir");
	return (cJSON_IsString(d) && d->valuestring[0]) ?
	    d->valuestring : NULL;
}

void appdirs_set_media_dir(const char *dir)
{
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(), "media_dir");
	if (dir != NULL && dir[0])
		cJSON_AddStringToObject(settings_get(), "media_dir", dir);
	settings_write();
}


static char *recent_file(void)
{
	char *f;
	size_t n = strlen(appdirs_state_dir()) + 20;
	CHECK_ALLOCATION(f = (char *) malloc(n));
	snprintf(f, n, "%s/recent.json", appdirs_state_dir());
	return f;
}


/*
 *  appdirs_recent():
 *
 *  Returns the recently used configuration files (most recent first), as
 *  a list which the caller frees (with each string).  Files which no longer
 *  exist are left out.
 */
int appdirs_recent(char ***listp)
{
	char *fname = recent_file(), *text = NULL;
	FILE *f = fopen(fname, "rb");
	cJSON *root, *e;
	int n = 0;
	long len;

	*listp = NULL;
	free(fname);
	if (f == NULL)
		return 0;

	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (len > 0 && len < 1048576) {
		CHECK_ALLOCATION(text = (char *) malloc(len + 1));
		if ((long) fread(text, 1, len, f) == len)
			text[len] = '\0';
		else
			text[0] = '\0';
	}
	fclose(f);
	if (text == NULL)
		return 0;

	root = cJSON_Parse(text);
	free(text);
	if (cJSON_IsArray(root)) {
		cJSON_ArrayForEach(e, root) {
			struct stat st;
			if (cJSON_IsString(e) &&
			    stat(e->valuestring, &st) == 0)
				machine_config_add_string(&n, listp,
				    e->valuestring);
		}
	}
	cJSON_Delete(root);
	return n;
}


static void write_recent(int n, char **list)
{
	char *fname = recent_file(), *text;
	cJSON *a = cJSON_CreateArray();
	FILE *f;
	int i;

	for (i = 0; i < n && i < MAX_RECENT; i++)
		cJSON_AddItemToArray(a, cJSON_CreateString(list[i]));
	text = cJSON_Print(a);
	cJSON_Delete(a);

	f = fopen(fname, "w");
	if (f != NULL) {
		fputs(text, f);
		fputs("\n", f);
		fclose(f);
	}
	free(text);
	free(fname);
}


/*
 *  appdirs_add_recent(), appdirs_remove_recent():
 *
 *  Puts a configuration file first in the list of recent ones, or removes
 *  it from the list.
 */
void appdirs_add_recent(const char *path)
{
	char **list, **newlist = NULL;
	int n = appdirs_recent(&list), nn = 0, i;

	machine_config_add_string(&nn, &newlist, path);
	for (i = 0; i < n; i++) {
		if (strcmp(list[i], path) != 0)
			machine_config_add_string(&nn, &newlist, list[i]);
		free(list[i]);
	}
	free(list);

	write_recent(nn, newlist);
	for (i = 0; i < nn; i++)
		free(newlist[i]);
	free(newlist);
}

void appdirs_remove_recent(const char *path)
{
	char **list, **newlist = NULL;
	int n = appdirs_recent(&list), nn = 0, i;

	for (i = 0; i < n; i++) {
		if (strcmp(list[i], path) != 0)
			machine_config_add_string(&nn, &newlist, list[i]);
		free(list[i]);
	}
	free(list);

	write_recent(nn, newlist);
	for (i = 0; i < nn; i++)
		free(newlist[i]);
	free(newlist);
}


/*
 *  Settings (settings.json):
 */

static char *settings_file(void)
{
	char *f;
	size_t n = strlen(appdirs_state_dir()) + 20;
	CHECK_ALLOCATION(f = (char *) malloc(n));
	snprintf(f, n, "%s/settings.json", appdirs_state_dir());
	return f;
}

static cJSON *settings_get(void)
{
	char *fname, *text = NULL;
	FILE *f;
	long len;

	if (settings != NULL)
		return settings;

	fname = settings_file();
	f = fopen(fname, "rb");
	free(fname);
	if (f != NULL) {
		fseek(f, 0, SEEK_END);
		len = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (len > 0 && len < 1048576) {
			CHECK_ALLOCATION(text = (char *) calloc(1, len + 1));
			if ((long) fread(text, 1, len, f) != len)
				text[0] = '\0';
		}
		fclose(f);
	}
	if (text != NULL)
		settings = cJSON_Parse(text);
	free(text);
	if (!cJSON_IsObject(settings)) {
		cJSON_Delete(settings);
		settings = cJSON_CreateObject();
	}
	return settings;
}

static void settings_write(void)
{
	char *fname = settings_file(), *text = cJSON_Print(settings_get());
	FILE *f = fopen(fname, "w");

	if (f != NULL) {
		fputs(text, f);
		fputs("\n", f);
		fclose(f);
	}
	free(text);
	free(fname);
}


/*
 *  appdirs_last_dir(), appdirs_set_last_dir():
 *
 *  The directory last used in a file chooser (NULL if none yet).
 */
const char *appdirs_last_dir(void)
{
	cJSON *d = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "last_dir");
	return cJSON_IsString(d) ? d->valuestring : NULL;
}

void appdirs_set_last_dir(const char *dir)
{
	const char *old = appdirs_last_dir();

	if (dir == NULL || dir[0] == '\0' ||
	    (old != NULL && strcmp(old, dir) == 0))
		return;
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(), "last_dir");
	cJSON_AddStringToObject(settings_get(), "last_dir", dir);
	settings_write();
}


/*
 *  appdirs_roms_dir(), appdirs_set_roms_dir():
 *
 *  The common directory for ROM images (it may not exist yet): ROMs in the
 *  machines' directory, unless another one is set (NULL for the default).
 */
const char *appdirs_roms_dir(void)
{
	cJSON *d = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "roms_dir");

	if (cJSON_IsString(d) && d->valuestring[0])
		return d->valuestring;
	if (roms_dir_default == NULL) {
		size_t n = strlen(appdirs_machines_dir()) + 10;
		CHECK_ALLOCATION(roms_dir_default = (char *) malloc(n));
#ifdef _WIN32
		snprintf(roms_dir_default, n, "%s\\ROMs",
		    appdirs_machines_dir());
#else
		snprintf(roms_dir_default, n, "%s/ROMs",
		    appdirs_machines_dir());
#endif
	}
	return roms_dir_default;
}


void appdirs_set_roms_dir(const char *dir)
{
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(), "roms_dir");
	if (dir != NULL && dir[0])
		cJSON_AddStringToObject(settings_get(), "roms_dir", dir);
	settings_write();
}


/*
 *  appdirs_rom_dirs(), appdirs_set_rom_dirs():
 *
 *  The directories searched for ROM images: the common one first, then the
 *  others given (which appdirs_set_rom_dirs() sets; the list returned
 *  includes the common one, and is freed by the caller, with its strings).
 */
int appdirs_rom_dirs(char ***listp)
{
	cJSON *a = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "rom_dirs"), *e;
	int n = 0;

	*listp = NULL;
	machine_config_add_string(&n, listp, appdirs_roms_dir());
	if (cJSON_IsArray(a))
		cJSON_ArrayForEach(e, a)
			if (cJSON_IsString(e) && e->valuestring[0])
				machine_config_add_string(&n, listp,
				    e->valuestring);
	return n;
}

void appdirs_set_rom_dirs(int n, char **list)
{
	cJSON *a = cJSON_CreateArray();
	int i;

	for (i = 0; i < n; i++)
		if (list[i] != NULL && list[i][0])
			cJSON_AddItemToArray(a, cJSON_CreateString(list[i]));
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(), "rom_dirs");
	cJSON_AddItemToObject(settings_get(), "rom_dirs", a);
	settings_write();
}


/*
 *  appdirs_cache_dir():
 *
 *  Returns GXemul's cache directory (creating it if needed), e.g. for ROM
 *  images taken out of zip archives.
 */
const char *appdirs_cache_dir(void)
{
	char buf[4096];

	if (cache_dir_cache != NULL)
		return cache_dir_cache;

#if defined(_WIN32)
	{
		const char *a = getenv("LOCALAPPDATA");
		if (a == NULL)
			a = getenv("APPDATA");
		snprintf(buf, sizeof(buf), "%s\\gxemul\\cache",
		    a ? a : home_dir());
	}
#elif defined(__APPLE__)
	snprintf(buf, sizeof(buf), "%s/Library/Caches/gxemul", home_dir());
#else
	{
		const char *x = getenv("XDG_CACHE_HOME");
		if (x != NULL && x[0] == '/')
			snprintf(buf, sizeof(buf), "%s/gxemul", x);
		else
			snprintf(buf, sizeof(buf), "%s/.cache/gxemul",
			    home_dir());
	}
#endif

	make_dirs(buf);
	CHECK_ALLOCATION(cache_dir_cache = strdup(buf));
	return cache_dir_cache;
}


static bool dir_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}


/*  Adds a directory to a list, unless it is in it already:  */
static void add_dir(int *np, char ***listp, const char *dir, bool must_exist)
{
	char *clean;
	int i;

	if (dir == NULL || dir[0] == '\0' || (must_exist && !dir_exists(dir)))
		return;
	clean = machine_config_clean_path(dir);
	for (i = 0; i < *np; i++)
		if (strcmp((*listp)[i], clean) == 0)
			break;
	if (i == *np)
		machine_config_add_string(np, listp, clean);
	free(clean);
}


/*
 *  Expands environment variables ($NAME, ${NAME}, or $(NAME)) and a ~ at
 *  the start, as MAME does in its paths.  The caller frees the result.
 */
static char *expand_path(const char *s)
{
	char out[4096], name[256];
	size_t n = 0;

	if (s[0] == '~' && (s[1] == '/' || s[1] == '\0')) {
		n = snprintf(out, sizeof(out), "%s", home_dir());
		s++;
	}
	while (*s && n < sizeof(out) - 1) {
		if (*s == '$') {
			const char *start = s + 1, *v;
			char close = *start == '{' ? '}' : *start == '(' ?
			    ')' : '\0';
			size_t l = 0;

			if (close)
				start++;
			while ((isalnum((unsigned char) start[l]) ||
			    start[l] == '_') && l < sizeof(name) - 1)
				l++;
			if (l > 0 && (!close || start[l] == close)) {
				memcpy(name, start, l);
				name[l] = '\0';
				v = getenv(name);
				if (v != NULL)
					n += snprintf(out + n, sizeof(out) - n,
					    "%s", v);
				s = start + l + (close ? 1 : 0);
				if (n >= sizeof(out))
					n = sizeof(out) - 1;
				continue;
			}
		}
		out[n++] = *s++;
	}
	out[n] = '\0';
	return strdup(out);
}


/*
 *  Adds the directories of a list separated by sep (e.g. MAME's rompath,
 *  or $GXEMUL_ROM_PATH) that exist; relative ones are relative to base,
 *  if it isn't NULL.
 */
static void add_dir_list(int *np, char ***listp, const char *s, char sep,
	const char *base)
{
	char *copy = strdup(s), *p, *next;

	for (p = copy; p != NULL; p = next) {
		char *dir;

		if ((next = strchr(p, sep)) != NULL)
			*next++ = '\0';
		while (isspace((unsigned char) *p))
			p++;
		if (*p == '\0')
			continue;
		dir = expand_path(p);
		if (base != NULL && dir[0] != '/'
#ifdef _WIN32
		    && dir[0] != '\\' && !(isalpha((unsigned char) dir[0]) &&
		    dir[1] == ':')
#endif
		    ) {
			size_t l = strlen(base) + strlen(dir) + 2;
			char *full = (char *) malloc(l);
			CHECK_ALLOCATION(full);
			snprintf(full, l, "%s/%s", base, dir);
			free(dir);
			dir = full;
		}
		add_dir(np, listp, dir, true);
		free(dir);
	}
	free(copy);
}


/*
 *  Adds MAME's ROM directories: the rompath in a mame.ini (one of those
 *  MAME itself reads, or e.g. Debian's in /etc/mame), and the usual
 *  places, if they exist.
 */
static void add_mame_dirs(int *np, char ***listp)
{
	static const char *inis[] = {
		"~/.mame/mame.ini",
#ifdef __APPLE__
		"~/Library/Application Support/mame/mame.ini",
#endif
		"$XDG_CONFIG_HOME/mame/mame.ini",
		"~/.config/mame/mame.ini",
		"/etc/mame/mame.ini",
		"/usr/local/etc/mame/mame.ini",
#ifdef __APPLE__
		"/opt/homebrew/etc/mame/mame.ini",
#endif
		NULL };
	static const char *dirs[] = {
		"~/mame/roms",
		"~/.mame/roms",
#ifdef __APPLE__
		"~/Library/Application Support/mame/roms",
		"~/Documents/mame/roms",
#endif
		"/usr/local/share/games/mame/roms",
		"/usr/share/games/mame/roms",
		NULL };
	int i;

	for (i = 0; inis[i] != NULL; i++) {
		char *ini = expand_path(inis[i]), line[4096], *slash;
		FILE *f = fopen(ini, "r");

		if (f == NULL) {
			free(ini);
			continue;
		}
		if ((slash = strrchr(ini, '/')) != NULL)
			*slash = '\0';
		while (fgets(line, sizeof(line), f) != NULL) {
			char *p = line, *e;
			while (isspace((unsigned char) *p))
				p++;
			if (strncmp(p, "rompath", 7) != 0 ||
			    !isspace((unsigned char) p[7]))
				continue;
			p += 7;
			while (isspace((unsigned char) *p))
				p++;
			e = p + strlen(p);
			while (e > p && isspace((unsigned char) e[-1]))
				*--e = '\0';
			if (*p == '"' && e > p + 1 && e[-1] == '"') {
				e[-1] = '\0';
				p++;
			}
			add_dir_list(np, listp, p, ';', ini);
		}
		fclose(f);
		free(ini);
	}

	for (i = 0; dirs[i] != NULL; i++) {
		char *d = expand_path(dirs[i]);
		add_dir(np, listp, d, true);
		free(d);
	}
}


/*
 *  appdirs_rom_search_path():
 *
 *  All the directories searched for ROM images, in this order: those of
 *  appdirs_rom_dirs(), those in $GXEMUL_ROM_PATH (separated by colons, or
 *  semicolons on Windows), the installed ones (share/gxemul/roms, e.g. from
 *  the gxemul-rp-roms package, or roms next to gxemul.exe on Windows), and
 *  MAME's (see add_mame_dirs()).  Except for the first ones, only those
 *  that exist are in the list, which the caller frees, with its strings.
 *  (Those after the first ones are looked for again every few seconds,
 *  not every time.)
 */
int appdirs_rom_search_path(char ***listp)
{
	static char **more = NULL;
	static int n_more = 0;
	static time_t more_time = 0;
	char **dirs, *e;
	int n = 0, m, i;

	if (more == NULL || time(NULL) - more_time > 5) {
		for (i = 0; i < n_more; i++)
			free(more[i]);
		free(more);
		more = NULL;
		n_more = 0;
		more_time = time(NULL);

		if ((e = getenv("GXEMUL_ROM_PATH")) != NULL)
#ifdef _WIN32
			add_dir_list(&n_more, &more, e, ';', NULL);
#else
			add_dir_list(&n_more, &more, e, ':', NULL);
#endif

#ifdef _WIN32
		if ((e = win32_exe_dir()) != NULL) {
			size_t l = strlen(e) + 6;
			char *d = (char *) malloc(l);
			CHECK_ALLOCATION(d);
			snprintf(d, l, "%s\\roms", e);
			add_dir(&n_more, &more, d, true);
			free(d);
			free(e);
		}
#else
		add_dir(&n_more, &more, GXEMUL_DATADIR "/roms", true);
		add_dir(&n_more, &more, "/usr/local/share/gxemul/roms", true);
		add_dir(&n_more, &more, "/usr/share/gxemul/roms", true);
#ifdef __APPLE__
		add_dir(&n_more, &more, "/opt/homebrew/share/gxemul/roms",
		    true);
#endif
#endif

		add_mame_dirs(&n_more, &more);
	}

	*listp = NULL;
	m = appdirs_rom_dirs(&dirs);
	for (i = 0; i < m; i++) {
		add_dir(&n, listp, dirs[i], false);
		free(dirs[i]);
	}
	free(dirs);
	for (i = 0; i < n_more; i++)
		add_dir(&n, listp, more[i], false);
	return n;
}


/*****************************************************************************
 *
 *  Per-host network profiles, terminal defaults, and per-VM overrides
 */

static char *xdup(const char *s)
{
	char *r;
	CHECK_ALLOCATION(r = strdup(s != NULL ? s : ""));
	return r;
}


static void free_net_link(struct mc_net_link *l)
{
	int i;

	for (i = 0; i < l->n_remotes; i++)
		free(l->remotes[i]);
	free(l->remotes);
	l->remotes = NULL;
	l->n_remotes = 0;
	l->enabled = false;
	l->local_port = 0;
}


static void copy_net_link(struct mc_net_link *dst,
	const struct mc_net_link *src)
{
	int i;

	dst->enabled = src->enabled;
	dst->local_port = src->local_port;
	dst->n_remotes = 0;
	dst->remotes = NULL;
	for (i = 0; i < src->n_remotes; i++)
		machine_config_add_string(&dst->n_remotes, &dst->remotes,
		    src->remotes[i]);
}


void host_net_profile_init(struct host_net_profile *p)
{
	memset(p, 0, sizeof(*p));
	p->id = xdup("");
	p->label = xdup("");
	p->net_nat_net = xdup(NET_DEFAULT_IPV4_MASK "/8");
	p->net_nat_gateway = xdup("10.0.0.254");
	p->net_nat_tftp = xdup("");
	p->net_nat_bootfile = xdup("");
	p->net_tapdev = xdup("");
	p->net_l2tp_session = 1;
	p->net_l2tp_cookie = xdup("");
	p->net_l2tp_counter = true;
}


void host_net_profile_free(struct host_net_profile *p)
{
	if (p == NULL)
		return;
	free(p->id);
	free(p->label);
	free(p->net_nat_net);
	free(p->net_nat_gateway);
	free(p->net_nat_tftp);
	free(p->net_nat_bootfile);
	free(p->net_tapdev);
	free_net_link(&p->net_udp);
	free_net_link(&p->net_l2tp);
	free(p->net_l2tp_cookie);
	memset(p, 0, sizeof(*p));
}


void host_net_profile_copy(struct host_net_profile *dst,
	const struct host_net_profile *src)
{
	memset(dst, 0, sizeof(*dst));
	dst->id = xdup(src->id);
	dst->label = xdup(src->label);
	dst->builtin = src->builtin;
	dst->disconnected = src->disconnected;
	dst->net_nat = src->net_nat;
	dst->net_nat_net = xdup(src->net_nat_net);
	dst->net_nat_gateway = xdup(src->net_nat_gateway);
	dst->net_nat_tftp = xdup(src->net_nat_tftp);
	dst->net_nat_bootfile = xdup(src->net_nat_bootfile);
	dst->net_tap = src->net_tap;
	dst->net_tapdev = xdup(src->net_tapdev);
	copy_net_link(&dst->net_udp, &src->net_udp);
	copy_net_link(&dst->net_l2tp, &src->net_l2tp);
	dst->net_l2tp_session = src->net_l2tp_session;
	dst->net_l2tp_cookie = xdup(src->net_l2tp_cookie);
	dst->net_l2tp_counter = src->net_l2tp_counter;
}


static void fill_builtin_nat(struct host_net_profile *p)
{
	host_net_profile_init(p);
	machine_config_set(&p->id, "nat");
	machine_config_set(&p->label, "NAT (Simulated Gateway)");
	p->builtin = true;
	p->net_nat = true;
}


static void fill_builtin_isolated(struct host_net_profile *p)
{
	host_net_profile_init(p);
	machine_config_set(&p->id, "isolated");
	machine_config_set(&p->label, "Isolated (No External Network)");
	p->builtin = true;
	p->disconnected = true;
}


static void json_str(cJSON *o, const char *key, char **field)
{
	cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
	if (cJSON_IsString(v))
		machine_config_set(field, v->valuestring);
}


static void json_remotes(cJSON *o, struct mc_net_link *l)
{
	cJSON *a = cJSON_GetObjectItemCaseSensitive(o, "remotes"), *e;

	if (!cJSON_IsArray(a))
		return;
	cJSON_ArrayForEach(e, a) {
		if (cJSON_IsString(e) && e->valuestring[0])
			machine_config_add_string(&l->n_remotes, &l->remotes,
			    e->valuestring);
	}
}


static void parse_profile_json(const char *id, cJSON *o, bool builtin,
	struct host_net_profile *p)
{
	cJSON *v;

	host_net_profile_init(p);
	machine_config_set(&p->id, id);
	machine_config_set(&p->label, id);
	p->builtin = builtin;

	json_str(o, "label", &p->label);

	v = cJSON_GetObjectItemCaseSensitive(o, "disconnected");
	if (cJSON_IsBool(v))
		p->disconnected = cJSON_IsTrue(v);

	v = cJSON_GetObjectItemCaseSensitive(o, "nat");
	if (cJSON_IsBool(v)) {
		p->net_nat = cJSON_IsTrue(v);
	} else if (cJSON_IsObject(v)) {
		cJSON *en = cJSON_GetObjectItemCaseSensitive(v, "enabled");
		p->net_nat = (en == NULL || cJSON_IsTrue(en));
		if (cJSON_GetObjectItemCaseSensitive(v, "net") != NULL)
			machine_config_set(&p->net_nat_gateway, "");
		json_str(v, "net", &p->net_nat_net);
		json_str(v, "gateway", &p->net_nat_gateway);
		json_str(v, "tftp", &p->net_nat_tftp);
		json_str(v, "bootfile", &p->net_nat_bootfile);
	}

	v = cJSON_GetObjectItemCaseSensitive(o, "tap");
	if (cJSON_IsObject(v)) {
		cJSON *en = cJSON_GetObjectItemCaseSensitive(v, "enabled");
		p->net_tap = (en == NULL || cJSON_IsTrue(en));
		json_str(v, "tapdev", &p->net_tapdev);
	}

	v = cJSON_GetObjectItemCaseSensitive(o, "udp");
	if (cJSON_IsObject(v)) {
		cJSON *en = cJSON_GetObjectItemCaseSensitive(v, "enabled");
		cJSON *lp = cJSON_GetObjectItemCaseSensitive(v, "local_port");
		p->net_udp.enabled = (en == NULL || cJSON_IsTrue(en));
		if (cJSON_IsNumber(lp))
			p->net_udp.local_port = lp->valueint;
		json_remotes(v, &p->net_udp);
	}

	v = cJSON_GetObjectItemCaseSensitive(o, "l2tpv3");
	if (cJSON_IsObject(v)) {
		cJSON *en = cJSON_GetObjectItemCaseSensitive(v, "enabled");
		cJSON *lp = cJSON_GetObjectItemCaseSensitive(v, "local_port");
		cJSON *se = cJSON_GetObjectItemCaseSensitive(v, "session");
		cJSON *co = cJSON_GetObjectItemCaseSensitive(v, "counter");
		p->net_l2tp.enabled = (en == NULL || cJSON_IsTrue(en));
		if (cJSON_IsNumber(lp))
			p->net_l2tp.local_port = lp->valueint;
		if (cJSON_IsNumber(se))
			p->net_l2tp_session = (uint32_t) se->valueint;
		json_str(v, "cookie", &p->net_l2tp_cookie);
		if (cJSON_IsBool(co))
			p->net_l2tp_counter = cJSON_IsTrue(co);
		json_remotes(v, &p->net_l2tp);
	}

	if (!p->net_nat && !p->net_tap && !p->net_udp.enabled &&
	    !p->net_l2tp.enabled)
		p->disconnected = true;
}


static cJSON *serialize_profile_json(const struct host_net_profile *p)
{
	cJSON *o = cJSON_CreateObject(), *n, *a;
	int i;

	cJSON_AddStringToObject(o, "label",
	    (p->label != NULL && p->label[0]) ? p->label : p->id);

	if (p->disconnected || (!p->net_nat && !p->net_tap &&
	    !p->net_udp.enabled && !p->net_l2tp.enabled)) {
		cJSON_AddBoolToObject(o, "disconnected", true);
		return o;
	}

	if (p->net_nat) {
		n = cJSON_AddObjectToObject(o, "nat");
		cJSON_AddBoolToObject(n, "enabled", true);
		cJSON_AddStringToObject(n, "net",
		    p->net_nat_net != NULL ? p->net_nat_net : "");
		cJSON_AddStringToObject(n, "gateway",
		    p->net_nat_gateway != NULL ? p->net_nat_gateway : "");
		if (p->net_nat_tftp != NULL && p->net_nat_tftp[0])
			cJSON_AddStringToObject(n, "tftp", p->net_nat_tftp);
		if (p->net_nat_bootfile != NULL && p->net_nat_bootfile[0])
			cJSON_AddStringToObject(n, "bootfile",
			    p->net_nat_bootfile);
	}

	if (p->net_tap) {
		n = cJSON_AddObjectToObject(o, "tap");
		cJSON_AddBoolToObject(n, "enabled", true);
		cJSON_AddStringToObject(n, "tapdev",
		    p->net_tapdev != NULL ? p->net_tapdev : "");
	}

	if (p->net_udp.enabled) {
		n = cJSON_AddObjectToObject(o, "udp");
		cJSON_AddBoolToObject(n, "enabled", true);
		cJSON_AddNumberToObject(n, "local_port", p->net_udp.local_port);
		a = cJSON_AddArrayToObject(n, "remotes");
		for (i = 0; i < p->net_udp.n_remotes; i++)
			cJSON_AddItemToArray(a,
			    cJSON_CreateString(p->net_udp.remotes[i]));
	}

	if (p->net_l2tp.enabled) {
		n = cJSON_AddObjectToObject(o, "l2tpv3");
		cJSON_AddBoolToObject(n, "enabled", true);
		cJSON_AddNumberToObject(n, "session", p->net_l2tp_session);
		cJSON_AddStringToObject(n, "cookie",
		    p->net_l2tp_cookie != NULL ? p->net_l2tp_cookie : "");
		cJSON_AddBoolToObject(n, "counter", p->net_l2tp_counter);
		cJSON_AddNumberToObject(n, "local_port",
		    p->net_l2tp.local_port);
		a = cJSON_AddArrayToObject(n, "remotes");
		for (i = 0; i < p->net_l2tp.n_remotes; i++)
			cJSON_AddItemToArray(a,
			    cJSON_CreateString(p->net_l2tp.remotes[i]));
	}

	return o;
}


static bool valid_profile_id(const char *id)
{
	const char *s;

	if (id == NULL || id[0] == '\0')
		return false;
	if (strcasecmp(id, "default") == 0)
		return false;
	for (s = id; *s != '\0'; s++) {
		unsigned char c = (unsigned char) *s;
		if (!isalnum(c) && c != '-' && c != '_' && c != '.')
			return false;
	}
	return true;
}


const char *appdirs_default_net_profile(void)
{
	cJSON *d = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "default_network_profile");

	if (cJSON_IsString(d) && d->valuestring[0])
		return d->valuestring;
	return "nat";
}


void appdirs_set_default_net_profile(const char *id)
{
	cJSON_DeleteItemFromObjectCaseSensitive(settings_get(),
	    "default_network_profile");
	if (id != NULL && id[0] && strcasecmp(id, "default") != 0)
		cJSON_AddStringToObject(settings_get(),
		    "default_network_profile", id);
	settings_write();
}


static bool lookup_profile_exact(const char *id, struct host_net_profile *out)
{
	cJSON *profs = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "network_profiles");
	cJSON *entry = cJSON_IsObject(profs) ?
	    cJSON_GetObjectItemCaseSensitive(profs, id) : NULL;
	bool is_builtin = (strcmp(id, "nat") == 0 ||
	    strcmp(id, "isolated") == 0);

	if (cJSON_IsObject(entry)) {
		parse_profile_json(id, entry, is_builtin, out);
		return true;
	}
	if (strcmp(id, "nat") == 0) {
		fill_builtin_nat(out);
		return true;
	}
	if (strcmp(id, "isolated") == 0) {
		fill_builtin_isolated(out);
		return true;
	}
	return false;
}


int appdirs_net_profiles(struct host_net_profile **listp)
{
	cJSON *profs = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "network_profiles");
	cJSON *child;
	struct host_net_profile *list = NULL;
	int n = 0;

	/*  Built-in "nat" first:  */
	CHECK_ALLOCATION(list = (struct host_net_profile *) realloc(list,
	    (n + 1) * sizeof(*list)));
	lookup_profile_exact("nat", &list[n++]);

	/*  User-defined custom profiles (excluding nat/isolated):  */
	if (cJSON_IsObject(profs)) {
		cJSON_ArrayForEach(child, profs) {
			if (child->string == NULL || !cJSON_IsObject(child))
				continue;
			if (strcmp(child->string, "nat") == 0 ||
			    strcmp(child->string, "isolated") == 0)
				continue;
			CHECK_ALLOCATION(list = (struct host_net_profile *)
			    realloc(list, (n + 1) * sizeof(*list)));
			parse_profile_json(child->string, child, false,
			    &list[n++]);
		}
	}

	/*  Built-in "isolated" last:  */
	CHECK_ALLOCATION(list = (struct host_net_profile *) realloc(list,
	    (n + 1) * sizeof(*list)));
	lookup_profile_exact("isolated", &list[n++]);

	*listp = list;
	return n;
}


void appdirs_free_net_profiles(int n, struct host_net_profile *list)
{
	int i;

	for (i = 0; i < n; i++)
		host_net_profile_free(&list[i]);
	free(list);
}


bool appdirs_save_net_profile(const struct host_net_profile *p)
{
	cJSON *s, *profs;

	if (p == NULL || !valid_profile_id(p->id))
		return false;

	s = settings_get();
	profs = cJSON_GetObjectItemCaseSensitive(s, "network_profiles");
	if (!cJSON_IsObject(profs)) {
		cJSON_DeleteItemFromObjectCaseSensitive(s, "network_profiles");
		profs = cJSON_AddObjectToObject(s, "network_profiles");
	}
	cJSON_DeleteItemFromObjectCaseSensitive(profs, p->id);
	cJSON_AddItemToObject(profs, p->id, serialize_profile_json(p));
	settings_write();
	return true;
}


bool appdirs_delete_net_profile(const char *id)
{
	cJSON *s, *profs;
	const char *def;

	if (id == NULL || id[0] == '\0')
		return false;

	s = settings_get();
	profs = cJSON_GetObjectItemCaseSensitive(s, "network_profiles");
	if (!cJSON_IsObject(profs) ||
	    cJSON_GetObjectItemCaseSensitive(profs, id) == NULL)
		return false;

	cJSON_DeleteItemFromObjectCaseSensitive(profs, id);
	def = appdirs_default_net_profile();
	if (strcmp(def, id) == 0 && strcmp(id, "nat") != 0 &&
	    strcmp(id, "isolated") != 0)
		cJSON_DeleteItemFromObjectCaseSensitive(s,
		    "default_network_profile");
	settings_write();
	return true;
}


bool appdirs_resolve_net_profile(const char *id, struct host_net_profile *out)
{
	if (id == NULL || id[0] == '\0' || strcmp(id, "default") == 0) {
		const char *def = appdirs_default_net_profile();
		if (lookup_profile_exact(def, out))
			return true;
		fill_builtin_nat(out);
		return true;
	}

	if (lookup_profile_exact(id, out))
		return true;

	/*  Not found on this host: fall back to host default (or NAT).  */
	appdirs_resolve_net_profile("default", out);
	return false;
}


/*
 *  appdirs_get_terminal_defaults(), appdirs_set_terminal_defaults():
 *
 *  Per-host defaults for built-in serial terminal windows.
 */
void appdirs_get_terminal_defaults(char **size, char **theme, bool *bs_del)
{
	cJSON *td = cJSON_GetObjectItemCaseSensitive(settings_get(),
	    "terminal_defaults");
	const char *s_val = "80x25";
	const char *t_val = "ansi";
	bool b_val = false;

	if (cJSON_IsObject(td)) {
		cJSON *v;
		v = cJSON_GetObjectItemCaseSensitive(td, "size");
		if (cJSON_IsString(v) && v->valuestring[0])
			s_val = v->valuestring;
		v = cJSON_GetObjectItemCaseSensitive(td, "theme");
		if (cJSON_IsString(v) && v->valuestring[0])
			t_val = v->valuestring;
		v = cJSON_GetObjectItemCaseSensitive(td, "backspace_del");
		if (cJSON_IsBool(v))
			b_val = cJSON_IsTrue(v);
	}
	if (size != NULL)
		*size = xdup(s_val);
	if (theme != NULL)
		*theme = xdup(t_val);
	if (bs_del != NULL)
		*bs_del = b_val;
}


void appdirs_set_terminal_defaults(const char *size, const char *theme,
	bool bs_del)
{
	cJSON *s = settings_get(), *td;

	cJSON_DeleteItemFromObjectCaseSensitive(s, "terminal_defaults");
	td = cJSON_AddObjectToObject(s, "terminal_defaults");
	cJSON_AddStringToObject(td, "size",
	    (size != NULL && size[0]) ? size : "80x25");
	cJSON_AddStringToObject(td, "theme",
	    (theme != NULL && theme[0]) ? theme : "ansi");
	cJSON_AddBoolToObject(td, "backspace_del", bs_del);
	settings_write();
}


/*
 *  appdirs_vm_override_get(), appdirs_vm_override_set():
 *
 *  Per-host runtime overrides keyed by clean VM config path.
 */
char *appdirs_vm_override_get(const char *vm_path, const char *key)
{
	cJSON *ov, *vm, *v;
	char *clean;
	char *res = NULL;

	if (vm_path == NULL || vm_path[0] == '\0' || key == NULL)
		return NULL;
	ov = cJSON_GetObjectItemCaseSensitive(settings_get(), "vm_overrides");
	if (!cJSON_IsObject(ov))
		return NULL;

	clean = machine_config_clean_path(vm_path);
	vm = cJSON_GetObjectItemCaseSensitive(ov, clean);
	free(clean);
	if (!cJSON_IsObject(vm))
		return NULL;

	v = cJSON_GetObjectItemCaseSensitive(vm, key);
	if (cJSON_IsString(v) && v->valuestring[0])
		res = xdup(v->valuestring);
	return res;
}


void appdirs_vm_override_set(const char *vm_path, const char *key,
	const char *value)
{
	cJSON *s, *ov, *vm;
	char *clean;

	if (vm_path == NULL || vm_path[0] == '\0' || key == NULL)
		return;

	s = settings_get();
	clean = machine_config_clean_path(vm_path);
	ov = cJSON_GetObjectItemCaseSensitive(s, "vm_overrides");

	if (value == NULL || value[0] == '\0') {
		if (cJSON_IsObject(ov)) {
			vm = cJSON_GetObjectItemCaseSensitive(ov, clean);
			if (cJSON_IsObject(vm)) {
				cJSON_DeleteItemFromObjectCaseSensitive(vm,
				    key);
				if (vm->child == NULL)
					cJSON_DeleteItemFromObjectCaseSensitive(
					    ov, clean);
				settings_write();
			}
		}
		free(clean);
		return;
	}

	if (!cJSON_IsObject(ov)) {
		cJSON_DeleteItemFromObjectCaseSensitive(s, "vm_overrides");
		ov = cJSON_AddObjectToObject(s, "vm_overrides");
	}
	vm = cJSON_GetObjectItemCaseSensitive(ov, clean);
	if (!cJSON_IsObject(vm)) {
		cJSON_DeleteItemFromObjectCaseSensitive(ov, clean);
		vm = cJSON_AddObjectToObject(ov, clean);
	}
	cJSON_DeleteItemFromObjectCaseSensitive(vm, key);
	cJSON_AddStringToObject(vm, key, value);
	free(clean);
	settings_write();
}


void appdirs_reset(void)
{
	free(state_dir_cache);
	state_dir_cache = NULL;
	free(machines_dir_default);
	machines_dir_default = NULL;
	free(roms_dir_default);
	roms_dir_default = NULL;
	free(cache_dir_cache);
	cache_dir_cache = NULL;
	cJSON_Delete(settings);
	settings = NULL;
}
