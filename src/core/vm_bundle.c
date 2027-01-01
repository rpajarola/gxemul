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
 *  Self-contained VM directory bundles: creation, cloning, and discovery.
 *
 *  A VM bundle is a directory containing machine.json, copied small assets
 *  (system ROMs, option ROMs, seed NVRAM, mutable floppies), and newly created
 *  or copied disk images.  Large read-only install media (CD-ROM ISOs, tapes,
 *  read-only install disks) stay referenced by path by default unless
 *  explicitly requested to be copied.
 */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#include "machine_config.h"
#include "misc.h"


#define	COPY_CHUNK	(1024 * 1024)


static char *vxprintf(const char *fmt, ...)
{
	va_list ap, ap2;
	char *s;
	int n;

	va_start(ap, fmt);
	va_copy(ap2, ap);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	CHECK_ALLOCATION(s = (char *) malloc(n + 1));
	vsnprintf(s, n + 1, fmt, ap2);
	va_end(ap2);
	return s;
}


static bool path_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}


static bool path_is_dir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}


static bool path_is_file(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}


static int64_t path_size(const char *path)
{
	FILE *f = fopen(path, "rb");
	int64_t sz = -1;

	if (f == NULL)
		return -1;
#ifdef _WIN32
	if (_fseeki64(f, 0, SEEK_END) == 0)
		sz = _ftelli64(f);
#else
	if (fseeko(f, 0, SEEK_END) == 0)
		sz = ftello(f);
#endif
	fclose(f);
	return sz;
}


static const char *path_basename(const char *path)
{
	const char *s = path, *p;

	for (p = path; *p != '\0'; p++)
		if (*p == '/' || *p == '\\')
			s = p + 1;
	return s;
}


static bool same_path(const char *a, const char *b)
{
#ifdef _WIN32
	return strcasecmp(a, b) == 0;
#else
	return strcmp(a, b) == 0;
#endif
}


static size_t load_prefix_len(const char *spec)
{
	const char *p = spec;
	size_t len = 0;

	while (isdigit((unsigned char) p[0])) {
		const char *colon = strchr(p, ':');
		const char *q;
		if (colon == NULL)
			break;
		for (q = p; q < colon; q++)
			if (!isxdigit((unsigned char) *q) && *q != 'x' &&
			    *q != 'X')
				return len;
		len += (colon - p) + 1;
		p = colon + 1;
	}
	return len;
}


static bool all_zero(const unsigned char *buf, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (buf[i] != 0)
			return false;
	return true;
}


static bool seek_forward(FILE *f, int64_t n)
{
#ifdef _WIN32
	return _fseeki64(f, n, SEEK_CUR) == 0;
#else
	return fseeko(f, (off_t) n, SEEK_CUR) == 0;
#endif
}


/*
 *  Copies a file preserving runs of zero bytes as sparse holes.
 */
static bool copy_file_sparse(const char *from, const char *to, char **errp)
{
	FILE *in = NULL, *out = NULL;
	unsigned char *buf = NULL;
	bool hole = false;
	size_t nr;

	in = fopen(from, "rb");
	if (in == NULL) {
		*errp = vxprintf("%s: %s", from, strerror(errno));
		goto fail;
	}
	out = fopen(to, "wb");
	if (out == NULL) {
		*errp = vxprintf("%s: %s", to, strerror(errno));
		goto fail;
	}
	CHECK_ALLOCATION(buf = (unsigned char *) malloc(COPY_CHUNK));

	while ((nr = fread(buf, 1, COPY_CHUNK, in)) > 0) {
		if (all_zero(buf, nr)) {
			if (!seek_forward(out, (int64_t) nr)) {
				*errp = vxprintf("%s: %s", to, strerror(errno));
				goto fail;
			}
			hole = true;
		} else {
			if (fwrite(buf, 1, nr, out) != nr) {
				*errp = vxprintf("%s: %s", to, strerror(errno));
				goto fail;
			}
			hole = false;
		}
	}
	if (ferror(in)) {
		*errp = vxprintf("%s: read error", from);
		goto fail;
	}
	if (hole) {
		/*  Materialize the final byte so the file size matches:  */
		unsigned char z = 0;
		if (!seek_forward(out, -1) || fwrite(&z, 1, 1, out) != 1) {
			*errp = vxprintf("%s: %s", to, strerror(errno));
			goto fail;
		}
	}
	free(buf);
	fclose(in);
	if (fclose(out) != 0) {
		*errp = vxprintf("%s: %s", to, strerror(errno));
		remove(to);
		return false;
	}
	return true;

fail:
	free(buf);
	if (in != NULL)
		fclose(in);
	if (out != NULL) {
		fclose(out);
		remove(to);
	}
	return false;
}


/*  Tracks files created during vm_bundle_create() for rollback and dedup:  */
struct bundle_tx {
	char	*dst_dir;
	bool	created_dir;
	int	n_created;
	char	**created;
	int	n_copied;
	char	**copy_src;
	char	**copy_dst;
};


static void tx_free(struct bundle_tx *tx, bool rollback)
{
	int i;

	if (rollback) {
		for (i = tx->n_created - 1; i >= 0; i--)
			remove(tx->created[i]);
		if (tx->created_dir && tx->dst_dir != NULL) {
#ifdef _WIN32
			_rmdir(tx->dst_dir);
#else
			rmdir(tx->dst_dir);
#endif
		}
	}
	for (i = 0; i < tx->n_created; i++)
		free(tx->created[i]);
	free(tx->created);
	for (i = 0; i < tx->n_copied; i++) {
		free(tx->copy_src[i]);
		free(tx->copy_dst[i]);
	}
	free(tx->copy_src);
	free(tx->copy_dst);
	free(tx->dst_dir);
	memset(tx, 0, sizeof(*tx));
}


static void tx_note_file(struct bundle_tx *tx, const char *path)
{
	machine_config_add_string(&tx->n_created, &tx->created, path);
}


static char *unique_file_in_dir(const char *dir, const char *base)
{
	const char *dot = strrchr(base, '.');
	char *clean_base, *full;
	int k;

	if (base[0] == '\0')
		base = "file.bin";
	if (dot == NULL || dot == base)
		dot = base + strlen(base);

	for (k = 1; ; k++) {
		clean_base = k == 1 ? vxprintf("%s", base) :
		    vxprintf("%.*s-%i%s", (int) (dot - base), base, k, dot);
		full = vxprintf("%s/%s", dir, clean_base);
		if (strcasecmp(clean_base, "machine.json") != 0 &&
		    !path_exists(full)) {
			free(clean_base);
			return full;
		}
		free(clean_base);
		free(full);
	}
}


/*
 *  Copies src_abs into tx->dst_dir (deduplicating if the exact same source
 *  was already copied during this bundle transaction).  Returns newly
 *  allocated destination path, or NULL on error.
 */
static char *tx_copy_asset(struct bundle_tx *tx, const char *src_abs,
	const char *preferred_name, char **errp)
{
	char *clean_src = machine_config_clean_path(src_abs);
	char *dst;
	int i;

	for (i = 0; i < tx->n_copied; i++) {
		if (same_path(tx->copy_src[i], clean_src)) {
			free(clean_src);
			return vxprintf("%s", tx->copy_dst[i]);
		}
	}

	dst = unique_file_in_dir(tx->dst_dir,
	    (preferred_name != NULL && preferred_name[0]) ?
	    preferred_name : path_basename(clean_src));
	if (!copy_file_sparse(clean_src, dst, errp)) {
		free(clean_src);
		free(dst);
		return NULL;
	}
	tx_note_file(tx, dst);
	machine_config_add_string(&tx->n_copied, &tx->copy_src, clean_src);
	/*  Keep copy_dst in sync with copy_src:  */
	CHECK_ALLOCATION(tx->copy_dst = (char **) realloc(tx->copy_dst,
	    tx->n_copied * sizeof(char *)));
	tx->copy_dst[tx->n_copied - 1] = vxprintf("%s", dst);

	free(clean_src);
	return dst;
}


void vm_bundle_spec_init(struct vm_bundle_spec *spec,
	const struct machine_config *cfg, const char *dir)
{
	memset(spec, 0, sizeof(*spec));
	spec->cfg = cfg;
	spec->dir = dir;
	spec->copy_roms = true;
	spec->copy_nvram = true;
	spec->copy_existing_disks = true;
	spec->copy_install_media = false;
	spec->register_recent = true;
}


/*
 *  vm_bundle_unique_dir():
 *
 *  Returns an unused directory path under base_dir (or appdirs_machines_dir()
 *  if base_dir is NULL/empty) derived from name (e.g. "<base>/Tektronix XD88-10",
 *  "<base>/Tektronix XD88-10 2", ...).  The caller frees the result.
 */
char *vm_bundle_unique_dir(const char *base_dir, const char *name)
{
	const char *base = (base_dir != NULL && base_dir[0] != '\0') ?
	    base_dir : appdirs_machines_dir();
	char slug[256];
	size_t i, j = 0;
	int k;

	if (name != NULL) {
		for (i = 0; name[i] != '\0' && j < sizeof(slug) - 1; i++) {
			unsigned char ch = (unsigned char) name[i];
			if (ch == '/' || ch == '\\' || ch == ':' ||
			    ch == '*' || ch == '?' || ch == '"' ||
			    ch == '<' || ch == '>' || ch == '|')
				slug[j++] = '-';
			else if (ch >= 0x20)
				slug[j++] = (char) ch;
		}
	}
	slug[j] = '\0';
	/*  Trim leading/trailing spaces and dots:  */
	while (j > 0 && (slug[j - 1] == ' ' || slug[j - 1] == '.'))
		slug[--j] = '\0';
	{
		size_t lead = 0;
		while (slug[lead] == ' ' || slug[lead] == '.')
			lead++;
		if (lead > 0)
			memmove(slug, slug + lead, strlen(slug + lead) + 1);
	}
	if (slug[0] == '\0')
		snprintf(slug, sizeof(slug), "machine");

	for (k = 1; ; k++) {
		char *cand = k == 1 ? vxprintf("%s/%s", base, slug) :
		    vxprintf("%s/%s %i", base, slug, k);
		char *clean = machine_config_clean_path(cand);
		free(cand);
		if (!path_exists(clean))
			return clean;
		free(clean);
	}
}


static bool bundle_rom_field(struct bundle_tx *tx,
	const struct machine_config *src_cfg, char **field, bool copy_roms,
	char **errp)
{
	char *resolved, *dst;

	if (*field == NULL || (*field)[0] == '\0')
		return true;

	resolved = machine_config_resolve_rom(src_cfg, *field);
	if (path_is_file(resolved)) {
		if (copy_roms) {
			dst = tx_copy_asset(tx, resolved, NULL, errp);
			free(resolved);
			if (dst == NULL)
				return false;
			free(*field);
			*field = dst;
			return true;
		}
		/*  Keep external reference (machine_config_save() shortens
		    ROM search path matches back to bare names):  */
		free(*field);
		*field = resolved;
		return true;
	}
	free(resolved);
	return true;
}


/*
 *  vm_bundle_create():
 *
 *  Creates a self-contained VM directory bundle according to *spec:
 *    - Creates spec->dir (must not already contain a machine.json).
 *    - Copies ROMs, option ROMs, seed NVRAM, mutable floppies, and selected
 *      disk/media images into spec->dir.
 *    - Creates sparse disk images for any drive with new_disk_bytes[i] > 0
 *      whose source file does not yet exist.
 *    - Generates a vendor MAC address if networking is enabled and MAC empty.
 *    - Saves machine.json with relative paths for bundled files.
 *    - Optionally registers the new machine.json in appdirs_recent().
 */
bool vm_bundle_create(const struct vm_bundle_spec *spec,
	char **out_json_path, char **errp)
{
	struct bundle_tx tx;
	struct machine_config *c = NULL;
	char *json_path = NULL;
	char *local_err = NULL;
	char **ep = errp != NULL ? errp : &local_err;
	int i;

	*ep = NULL;
	if (out_json_path != NULL)
		*out_json_path = NULL;
	memset(&tx, 0, sizeof(tx));

	if (spec == NULL || spec->cfg == NULL || spec->dir == NULL ||
	    spec->dir[0] == '\0') {
		*ep = vxprintf("missing VM configuration or target directory");
		goto fail;
	}

	tx.dst_dir = machine_config_clean_path(spec->dir);
	if (path_is_file(tx.dst_dir)) {
		*ep = vxprintf("%s is a file, not a directory", tx.dst_dir);
		goto fail;
	}

	json_path = vxprintf("%s/machine.json", tx.dst_dir);
	if (path_exists(json_path)) {
		*ep = vxprintf("%s already contains a machine.json",
		    tx.dst_dir);
		goto fail;
	}

	if (!path_is_dir(tx.dst_dir)) {
		if (!machine_config_make_dir(tx.dst_dir)) {
			*ep = vxprintf("%s: could not create directory (%s)",
			    tx.dst_dir, strerror(errno));
			goto fail;
		}
		tx.created_dir = true;
	}

	c = machine_config_copy(spec->cfg);
	if (c->net && c->net_mac[0] == '\0')
		machine_config_generate_mac(c);

	/*  1. System ROM & option ROMs:  */
	if (!bundle_rom_field(&tx, spec->cfg, &c->rom, spec->copy_roms, ep))
		goto fail;
	for (i = 0; i < MC_MAX_SLOTS; i++) {
		if (!bundle_rom_field(&tx, spec->cfg, &c->slot_rom[i],
		    spec->copy_roms, ep))
			goto fail;
	}

	/*  2. Seed NVRAM:  */
	if (c->nvram[0] != '\0') {
		char *resolved = machine_config_resolve(spec->cfg, c->nvram);
		if (path_is_file(resolved)) {
			if (spec->copy_nvram) {
				char *dst = tx_copy_asset(&tx, resolved, NULL,
				    ep);
				free(resolved);
				if (dst == NULL)
					goto fail;
				free(c->nvram);
				c->nvram = dst;
			} else {
				free(c->nvram);
				c->nvram = resolved;
			}
		} else {
			/*  Not created yet: place inside the new VM folder:  */
			char *dst = unique_file_in_dir(tx.dst_dir,
			    path_basename(c->nvram));
			free(resolved);
			free(c->nvram);
			c->nvram = dst;
		}
	}

	/*  3. Drives (new sparse disks, copied disks/floppies, or references):  */
	for (i = 0; i < c->n_drives; i++) {
		struct mc_drive *d = &c->drives[i];
		char *resolved;

		if (d->file[0] == '\0')
			continue;

		resolved = machine_config_resolve(spec->cfg, d->file);
		if (!path_is_file(resolved)) {
			/*  Create sparse blank disk if requested:  */
			if (d->kind == MC_DRIVE_DISK &&
			    i < VM_BUNDLE_MAX_DRIVES &&
			    spec->new_disk_bytes[i] > 0) {
				char *dst = unique_file_in_dir(tx.dst_dir,
				    path_basename(d->file));
				free(resolved);
				if (!machine_config_create_disk(dst,
				    spec->new_disk_bytes[i], ep)) {
					free(dst);
					goto fail;
				}
				tx_note_file(&tx, dst);
				free(d->file);
				d->file = dst;
			} else {
				free(resolved);
			}
			continue;
		}

		/*  Existing drive image — apply asset placement policy:  */
		{
			int64_t sz = path_size(resolved);
			bool is_install_media = (d->kind == MC_DRIVE_CDROM ||
			    d->kind == MC_DRIVE_TAPE ||
			    (d->kind == MC_DRIVE_DISK && d->readonly));
			bool should_copy = false;

			if (is_install_media) {
				should_copy = spec->copy_install_media;
			} else if (d->kind == MC_DRIVE_FLOPPY) {
				if (d->readonly)
					should_copy = spec->copy_install_media;
				else
					should_copy = (sz >= 0 &&
					    sz <= VM_BUNDLE_SMALL_BYTES) ?
					    (spec->copy_nvram ||
					    spec->copy_existing_disks) :
					    spec->copy_existing_disks;
			} else if (d->overlay) {
				/*  Linked overlay references backing image:  */
				should_copy = false;
			} else {
				should_copy = spec->copy_existing_disks;
			}

			if (should_copy) {
				char *dst = tx_copy_asset(&tx, resolved, NULL,
				    ep);
				free(resolved);
				if (dst == NULL)
					goto fail;
				free(d->file);
				d->file = dst;
			} else {
				free(d->file);
				d->file = resolved;
			}
		}
	}

	/*  4. Files to load (deduplicates if already copied as a drive):  */
	for (i = 0; i < c->n_load; i++) {
		size_t plen = load_prefix_len(c->load[i]);
		const char *fname = c->load[i] + plen;
		char *resolved;

		if (fname[0] == '\0')
			continue;
		resolved = machine_config_resolve(spec->cfg, fname);
		if (path_is_file(resolved)) {
			int64_t sz = path_size(resolved);
			bool already = false;
			int k;
			char *clean = machine_config_clean_path(resolved);
			for (k = 0; k < tx.n_copied; k++)
				if (same_path(tx.copy_src[k], clean))
					already = true;
			free(clean);

			if (already || (spec->copy_roms && sz >= 0 &&
			    sz <= VM_BUNDLE_SMALL_BYTES)) {
				char *dst = tx_copy_asset(&tx, resolved, NULL,
				    ep);
				free(resolved);
				if (dst == NULL)
					goto fail;
				{
					char *v = vxprintf("%.*s%s",
					    (int) plen, c->load[i], dst);
					free(dst);
					free(c->load[i]);
					c->load[i] = v;
				}
			} else {
				char *v = vxprintf("%.*s%s", (int) plen,
				    c->load[i], resolved);
				free(resolved);
				free(c->load[i]);
				c->load[i] = v;
			}
		} else {
			free(resolved);
		}
	}

	/*  Clear c->dir so machine_config_save() rebases absolute paths into
	    tx.dst_dir cleanly (relative for bundled files, absolute outside):  */
	machine_config_set(&c->path, NULL);
	if (!machine_config_save(c, json_path, ep))
		goto fail;
	tx_note_file(&tx, json_path);

	if (spec->register_recent)
		appdirs_add_recent(json_path);

	if (out_json_path != NULL)
		*out_json_path = json_path;
	else
		free(json_path);

	machine_config_free(c);
	tx_free(&tx, false);
	free(local_err);
	return true;

fail:
	machine_config_free(c);
	free(json_path);
	tx_free(&tx, true);
	if (errp == NULL)
		free(local_err);
	return false;
}


/*
 *  vm_bundle_clone():
 *
 *  Clones an existing VM (from src_json) into dst_dir with a fresh MAC
 *  address and serial number.  With opts->linked_overlay, existing writable
 *  hard disks are referenced with overlay=true instead of being copied.
 */
bool vm_bundle_clone(const char *src_json, const char *dst_dir,
	const struct vm_clone_opts *opts, char **out_json_path, char **errp)
{
	struct machine_config *src;
	struct vm_bundle_spec spec;
	struct vm_clone_opts def;
	char *local_err = NULL;
	char **ep = errp != NULL ? errp : &local_err;
	char *auto_dir = NULL;
	bool ok;
	int i;

	*ep = NULL;
	if (out_json_path != NULL)
		*out_json_path = NULL;

	if (opts == NULL) {
		memset(&def, 0, sizeof(def));
		def.copy_nvram = true;
		def.register_recent = true;
		opts = &def;
	}

	src = machine_config_load(src_json, ep);
	if (src == NULL) {
		if (errp == NULL)
			free(local_err);
		return false;
	}

	if (opts->new_name != NULL && opts->new_name[0] != '\0') {
		machine_config_set(&src->name, opts->new_name);
	} else {
		char *nm = vxprintf("%s (copy)",
		    src->name[0] ? src->name : "Machine");
		machine_config_set(&src->name, nm);
		free(nm);
	}

	/*  Fresh identity for the clone:  */
	machine_config_set(&src->net_mac, "");
	src->serial_nr = 0;

	if (opts->linked_overlay) {
		for (i = 0; i < src->n_drives; i++) {
			struct mc_drive *d = &src->drives[i];
			if (d->kind == MC_DRIVE_DISK && !d->readonly &&
			    d->file[0] != '\0')
				d->overlay = true;
		}
	}

	if (dst_dir == NULL || dst_dir[0] == '\0') {
		auto_dir = vm_bundle_unique_dir(NULL, src->name);
		dst_dir = auto_dir;
	}

	vm_bundle_spec_init(&spec, src, dst_dir);
	spec.copy_roms = true;
	spec.copy_nvram = opts->copy_nvram;
	spec.copy_existing_disks = !opts->linked_overlay;
	spec.copy_install_media = false;
	spec.register_recent = opts->register_recent;

	ok = vm_bundle_create(&spec, out_json_path, ep);
	free(auto_dir);
	machine_config_free(src);
	if (errp == NULL)
		free(local_err);
	return ok;
}


static int cmp_str_ptr(const void *a, const void *b)
{
	const char *sa = *(const char *const *) a;
	const char *sb = *(const char *const *) b;
	return strcmp(sa, sb);
}


static void add_unique_path(int *np, char ***listp, const char *path)
{
	char *clean = machine_config_clean_path(path);
	int i;

	for (i = 0; i < *np; i++) {
		if (same_path((*listp)[i], clean)) {
			free(clean);
			return;
		}
	}
	machine_config_add_string(np, listp, clean);
	free(clean);
}


/*
 *  vm_bundle_discover():
 *
 *  Returns all known VM config paths: recent VMs first (from appdirs_recent()),
 *  followed by any <base_dir>/<subdir>/machine.json bundles not already in the
 *  list (sorted alphabetically).  If base_dir is NULL, uses
 *  appdirs_machines_dir().
 */
int vm_bundle_discover(const char *base_dir, char ***listp)
{
	const char *base = (base_dir != NULL && base_dir[0] != '\0') ?
	    base_dir : appdirs_machines_dir();
	char **recent = NULL, **found = NULL;
	int n_recent, n_found = 0, n = 0, i;

	*listp = NULL;
	n_recent = appdirs_recent(&recent);
	for (i = 0; i < n_recent; i++) {
		add_unique_path(&n, listp, recent[i]);
		free(recent[i]);
	}
	free(recent);

	if (path_is_dir(base)) {
#ifdef _WIN32
		WIN32_FIND_DATAA fd;
		char *pat = vxprintf("%s\\*", base);
		HANDLE h = FindFirstFileA(pat, &fd);
		free(pat);
		if (h != INVALID_HANDLE_VALUE) {
			do {
				if (fd.cFileName[0] == '.')
					continue;
				if (!(fd.dwFileAttributes &
				    FILE_ATTRIBUTE_DIRECTORY))
					continue;
				char *jp = vxprintf("%s/%s/machine.json", base,
				    fd.cFileName);
				if (path_is_file(jp))
					machine_config_add_string(&n_found,
					    &found, jp);
				free(jp);
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
#else
		DIR *d = opendir(base);
		if (d != NULL) {
			struct dirent *ent;
			while ((ent = readdir(d)) != NULL) {
				char *jp;
				if (ent->d_name[0] == '.')
					continue;
				jp = vxprintf("%s/%s/machine.json", base,
				    ent->d_name);
				if (path_is_file(jp))
					machine_config_add_string(&n_found,
					    &found, jp);
				free(jp);
			}
			closedir(d);
		}
#endif
	}

	if (n_found > 1)
		qsort(found, (size_t) n_found, sizeof(char *), cmp_str_ptr);
	for (i = 0; i < n_found; i++) {
		add_unique_path(&n, listp, found[i]);
		free(found[i]);
	}
	free(found);

	return n;
}


/*****************************************************************************
 *
 *  Headless New Machine Wizard state machine
 */

void vm_wizard_init(struct vm_wizard *w)
{
	memset(w, 0, sizeof(*w));
	w->name = vxprintf("");
	w->dir = vxprintf("");
	w->copy_roms = true;
	w->disk_mode = VM_DISK_CREATE;
	w->disk_mb = 2048;
	w->disk_model = vxprintf("");
	w->existing_disk = vxprintf("");
	w->install_media = vxprintf("");
	w->copy_install_media = false;
	w->ncpus = 1;
	w->gfx_cards = -1;
	w->max_gfx_cards = 1;
	w->serial_terminal = vxprintf("vt220");
	w->net_enabled = true;
	w->net_profile = vxprintf("default");
}


static void wizard_clear_roms(struct vm_wizard *w)
{
	int i;

	for (i = 0; i < w->n_roms; i++) {
		free(w->roms[i].path);
		free(w->roms[i].zip_source);
		w->roms[i].path = NULL;
		w->roms[i].zip_source = NULL;
		w->roms[i].desc = NULL;
		w->roms[i].found = false;
	}
	w->n_roms = 0;
}


void vm_wizard_free(struct vm_wizard *w)
{
	if (w == NULL)
		return;
	wizard_clear_roms(w);
	free(w->name);
	free(w->dir);
	free(w->disk_model);
	free(w->existing_disk);
	free(w->install_media);
	free(w->serial_terminal);
	free(w->net_profile);
	memset(w, 0, sizeof(*w));
}


static void wizard_probe_rom(struct machine_config *probe_cfg,
	struct vm_wizard_rom *r)
{
	const char *query = (r->path != NULL && r->path[0] != '\0') ?
	    r->path : (r->desc != NULL ? r->desc->filename : "");
	char *zip = NULL, *found;

	free(r->zip_source);
	r->zip_source = NULL;
	r->found = false;

	if (query == NULL || query[0] == '\0')
		return;

	found = machine_config_find_rom(probe_cfg, query, &zip);
	if (found != NULL && path_is_file(found)) {
		r->found = true;
		r->zip_source = zip;
		/*  Keep the user's or template's query when found via zip,
		    or the concrete path when found as a plain file:  */
		if (zip != NULL) {
			if (r->path == NULL || r->path[0] == '\0')
				machine_config_set(&r->path, query);
		} else {
			machine_config_set(&r->path, found);
		}
		free(found);
		return;
	}
	free(found);
	free(zip);
}


void vm_wizard_rescan_roms(struct vm_wizard *w)
{
	struct machine_config *probe = machine_config_new();
	int i;

	for (i = 0; i < w->n_roms; i++)
		wizard_probe_rom(probe, &w->roms[i]);
	machine_config_free(probe);
}


void vm_wizard_set_rom(struct vm_wizard *w, int idx, const char *path)
{
	struct machine_config *probe;

	if (w == NULL || idx < 0 || idx >= w->n_roms)
		return;
	machine_config_set(&w->roms[idx].path, path != NULL ? path : "");
	probe = machine_config_new();
	wizard_probe_rom(probe, &w->roms[idx]);
	machine_config_free(probe);
}


void vm_wizard_set_name(struct vm_wizard *w, const char *name)
{
	if (w == NULL)
		return;
	machine_config_set(&w->name, name != NULL ? name : "");
	if (!w->dir_custom) {
		char *d = vm_bundle_unique_dir(NULL, w->name);
		free(w->dir);
		w->dir = d;
	}
}


void vm_wizard_set_dir(struct vm_wizard *w, const char *dir)
{
	if (w == NULL)
		return;
	if (dir == NULL) {
		w->dir_custom = false;
		free(w->dir);
		w->dir = vm_bundle_unique_dir(NULL, w->name);
	} else {
		w->dir_custom = true;
		machine_config_set(&w->dir, dir);
	}
}


bool vm_wizard_select_template(struct vm_wizard *w,
	const struct machine_template *t)
{
	struct machine_config *base;
	char *err = NULL;
	int i;

	if (w == NULL || t == NULL)
		return false;

	base = machine_template_instantiate(t, &err);
	free(err);
	if (base == NULL)
		return false;

	w->tmpl = t;
	w->dir_custom = false;
	vm_wizard_set_name(w, base->name[0] ? base->name : t->name);

	w->supports_prom_emulation = machine_config_has_prom_emulation(base);

	wizard_clear_roms(w);
	w->n_roms = t->n_roms < VM_WIZARD_MAX_ROMS ? t->n_roms :
	    VM_WIZARD_MAX_ROMS;
	for (i = 0; i < w->n_roms; i++) {
		w->roms[i].desc = &t->roms[i];
		w->roms[i].path = vxprintf("");
		w->roms[i].found = false;
		w->roms[i].zip_source = NULL;
	}
	vm_wizard_rescan_roms(w);

	w->disk_mode = VM_DISK_CREATE;
	w->disk_mb = t->default_disk_mb > 0 ? t->default_disk_mb : 2048;
	machine_config_set(&w->disk_model,
	    t->default_disk_model != NULL ? t->default_disk_model : "");
	machine_config_set(&w->existing_disk, "");
	machine_config_set(&w->install_media, "");
	w->copy_install_media = false;

	w->memory_mb = base->memory_mb;
	w->ncpus = base->ncpus > 0 ? base->ncpus : 1;
	w->display_enabled = base->display;
	w->gfx_cards = base->gfx_cards;
	w->max_gfx_cards = machine_config_max_gfx_cards(base);
	w->serial_window = base->serial_window;
	machine_config_set(&w->serial_terminal,
	    base->serial_terminal[0] ? base->serial_terminal : "vt220");
	w->net_enabled = base->net;
	machine_config_set(&w->net_profile,
	    base->net ? (base->net_profile[0] ? base->net_profile : "default")
	    : "");

	machine_config_free(base);
	return true;
}


bool vm_wizard_needs_firmware_step(const struct vm_wizard *w)
{
	return w != NULL && w->n_roms > 0;
}


bool vm_wizard_uses_prom_emulation(const struct vm_wizard *w)
{
	int i;

	if (w == NULL)
		return false;
	for (i = 0; i < w->n_roms; i++) {
		if (w->roms[i].desc != NULL &&
		    w->roms[i].desc->slot == MC_ROM_SLOT_SYSTEM) {
			if (w->roms[i].path != NULL &&
			    w->roms[i].path[0] != '\0')
				return false;
			return w->supports_prom_emulation;
		}
	}
	return w->supports_prom_emulation;
}


bool vm_wizard_firmware_ready(const struct vm_wizard *w)
{
	int i;

	if (w == NULL)
		return false;
	for (i = 0; i < w->n_roms; i++) {
		if (w->roms[i].desc != NULL && w->roms[i].desc->required &&
		    !w->roms[i].found)
			return false;
	}
	return true;
}


static const struct mc_drive_model *find_drive_model(const char *type,
	const char *name)
{
	const struct mc_drive_model *models = NULL;
	int n, i;

	if (name == NULL || name[0] == '\0')
		return NULL;
	n = machine_drive_models(type, &models);
	for (i = 0; i < n; i++)
		if (models[i].kind == MC_DRIVE_DISK &&
		    strcmp(models[i].name, name) == 0)
			return &models[i];
	return NULL;
}


struct machine_config *vm_wizard_build_config(const struct vm_wizard *w,
	int64_t new_disk_bytes[VM_BUNDLE_MAX_DRIVES], char **errp)
{
	struct machine_config *c;
	char *local_err = NULL;
	char **ep = errp != NULL ? errp : &local_err;
	int i;

	*ep = NULL;
	if (new_disk_bytes != NULL)
		memset(new_disk_bytes, 0,
		    VM_BUNDLE_MAX_DRIVES * sizeof(new_disk_bytes[0]));
	if (w == NULL || w->tmpl == NULL) {
		*ep = vxprintf("no machine template selected");
		if (errp == NULL)
			free(local_err);
		return NULL;
	}

	c = machine_template_instantiate(w->tmpl, ep);
	if (c == NULL) {
		if (errp == NULL)
			free(local_err);
		return NULL;
	}

	if (w->name[0] != '\0')
		machine_config_set(&c->name, w->name);
	if (w->memory_mb > 0)
		c->memory_mb = w->memory_mb;
	if (w->ncpus > 0)
		c->ncpus = w->ncpus;
	c->display = w->display_enabled;
	c->gfx_cards = w->gfx_cards;
	c->serial_window = w->serial_window;
	if (w->serial_terminal != NULL && w->serial_terminal[0] != '\0')
		machine_config_set(&c->serial_terminal, w->serial_terminal);

	/*  Apply ROM / option ROM / seed NVRAM selections; PROM emulation is
	    enabled automatically whenever an optional system ROM is empty:  */
	{
		bool use_prom = vm_wizard_uses_prom_emulation(w);
		c->prom_emulation = use_prom;
		if (use_prom)
			machine_config_set(&c->rom, "");
		for (i = 0; i < w->n_roms; i++) {
			const struct mc_template_rom *d = w->roms[i].desc;
			const char *p = w->roms[i].path;
			if (d == NULL)
				continue;
			if (d->slot == MC_ROM_SLOT_SYSTEM) {
				if (!use_prom && p != NULL && p[0] != '\0')
					machine_config_set(&c->rom, p);
			} else if (d->slot == MC_ROM_SLOT_NVRAM) {
				if (p != NULL && p[0] != '\0')
					machine_config_set(&c->nvram, p);
			} else if (d->slot >= 0 && d->slot < MC_MAX_SLOTS) {
				if (!use_prom && p != NULL && p[0] != '\0')
					machine_config_set(&c->slot_rom[d->slot],
					    p);
			}
		}
	}

	/*  Primary disk:  */
	if (w->tmpl->has_primary_disk) {
		int disk_idx = -1;
		for (i = 0; i < c->n_drives; i++) {
			if (c->drives[i].kind == MC_DRIVE_DISK &&
			    c->drives[i].id == w->tmpl->default_disk_id) {
				disk_idx = i;
				break;
			}
		}
		if (disk_idx < 0) {
			for (i = 0; i < c->n_drives; i++) {
				if (c->drives[i].kind == MC_DRIVE_DISK) {
					disk_idx = i;
					break;
				}
			}
		}
		if (disk_idx < 0) {
			machine_config_add_drive(c, "disk.img", MC_DRIVE_DISK,
			    w->tmpl->default_disk_id);
			disk_idx = c->n_drives - 1;
		}

		{
			struct mc_drive *d = &c->drives[disk_idx];
			const struct mc_drive_model *dm =
			    find_drive_model(c->type, w->disk_model);

			if (dm != NULL) {
				machine_config_set(&d->vendor, dm->vendor);
				machine_config_set(&d->product, dm->product);
				machine_config_set(&d->revision, dm->revision);
			}

			if (w->disk_mode == VM_DISK_CREATE) {
				if (d->file[0] == '\0')
					machine_config_set(&d->file,
					    "disk.img");
				d->overlay = false;
				if (new_disk_bytes != NULL &&
				    disk_idx < VM_BUNDLE_MAX_DRIVES) {
					int64_t bytes =
					    (int64_t) (w->disk_mb > 0 ?
					    w->disk_mb : 2048) * 1024 * 1024;
					if (dm != NULL && dm->sectors > 0) {
						int dm_mb = (int) ((dm->sectors
						    * 512 + 524288) / 1048576);
						if (w->disk_mb == dm_mb ||
						    w->disk_mb ==
						    w->tmpl->default_disk_mb)
							bytes = dm->sectors *
							    512;
					}
					new_disk_bytes[disk_idx] = bytes;
				}
			} else {
				machine_config_set(&d->file, w->existing_disk);
				d->overlay = (w->disk_mode == VM_DISK_OVERLAY);
			}
		}
	}

	/*  Installation media:  */
	if (w->tmpl->install_media_kind >= 0) {
		int media_idx = -1;
		for (i = 0; i < c->n_drives; i++) {
			if (c->drives[i].kind == w->tmpl->install_media_kind &&
			    c->drives[i].id == w->tmpl->install_media_id) {
				media_idx = i;
				break;
			}
		}
		if (w->install_media[0] != '\0') {
			if (media_idx < 0) {
				machine_config_add_drive(c, w->install_media,
				    w->tmpl->install_media_kind,
				    w->tmpl->install_media_id);
				media_idx = c->n_drives - 1;
			} else {
				machine_config_set(&c->drives[media_idx].file,
				    w->install_media);
			}
			c->drives[media_idx].readonly =
			    w->tmpl->install_media_readonly;
		} else if (media_idx >= 0 &&
		    w->tmpl->install_media_kind != MC_DRIVE_DISK) {
			machine_config_set(&c->drives[media_idx].file, "");
		}
	}

	/*  Network profile:  */
	c->net = w->net_enabled;
	if (w->net_enabled) {
		machine_config_set(&c->net_profile,
		    w->net_profile[0] ? w->net_profile : "default");
		c->net_nat = false;
		c->net_tap = false;
		c->net_udp.enabled = false;
		c->net_l2tp.enabled = false;
	} else {
		machine_config_set(&c->net_profile, "");
		c->net_nat = false;
		c->net_tap = false;
		c->net_udp.enabled = false;
		c->net_l2tp.enabled = false;
	}

	free(local_err);
	return c;
}


bool vm_wizard_create(const struct vm_wizard *w, char **out_json_path,
	char **errp)
{
	struct machine_config *c;
	struct vm_bundle_spec spec;
	int64_t new_disk_bytes[VM_BUNDLE_MAX_DRIVES];
	char *local_err = NULL;
	char **ep = errp != NULL ? errp : &local_err;
	bool ok;

	*ep = NULL;
	if (out_json_path != NULL)
		*out_json_path = NULL;
	if (w == NULL || w->dir == NULL || w->dir[0] == '\0') {
		*ep = vxprintf("choose a folder for the new virtual machine");
		if (errp == NULL)
			free(local_err);
		return false;
	}
	if (w->tmpl != NULL && w->tmpl->has_primary_disk &&
	    w->disk_mode != VM_DISK_CREATE &&
	    (w->existing_disk == NULL || w->existing_disk[0] == '\0')) {
		*ep = vxprintf("choose an existing disk image, or switch to "
		    "creating a new disk");
		if (errp == NULL)
			free(local_err);
		return false;
	}

	c = vm_wizard_build_config(w, new_disk_bytes, ep);
	if (c == NULL) {
		if (errp == NULL)
			free(local_err);
		return false;
	}

	vm_bundle_spec_init(&spec, c, w->dir);
	memcpy(spec.new_disk_bytes, new_disk_bytes, sizeof(new_disk_bytes));
	spec.copy_roms = w->copy_roms;
	spec.copy_nvram = w->copy_roms;
	spec.copy_existing_disks = (w->disk_mode == VM_DISK_COPY);
	spec.copy_install_media = w->copy_install_media;
	spec.register_recent = true;

	ok = vm_bundle_create(&spec, out_json_path, ep);
	machine_config_free(c);
	if (errp == NULL)
		free(local_err);
	return ok;
}
