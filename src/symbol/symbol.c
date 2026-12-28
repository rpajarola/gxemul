/*
 *  Copyright (C) 2003-2009  Anders Gavare.  All rights reserved.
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
 *  Address to symbol translation routines.
 *
 *  This module is (probably) independent from the rest of the emulator.
 *  symbol_init() must be called before any other function in this file is used.
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "symbol.h"


/*  Nr of names returned by get_symbol_name() which are valid at a time:  */
#define	N_SYMBOL_BUFS	8


/*
 *  symbol_nsymbols():
 *
 *  Return n_symbols.
 */
int symbol_nsymbols(struct symbol_context *sc)
{
	return sc->n_symbols;
}


/*
 *  get_symbol_addr():
 *
 *  Find a symbol by name. If addr is non-NULL, *addr is set to the symbol's
 *  address. Return value is 1 if the symbol is found, 0 otherwise.
 *
 *  NOTE:  This is O(n).
 */
int get_symbol_addr(struct symbol_context *sc, const char *symbol, uint64_t *addr)
{
	struct symbol *s;

	if (sc->sorted_array) {
		int i;
		for (i=0; i<sc->n_symbols; i++)
			if (strcmp(symbol, sc->first_symbol[i].name) == 0) {
				if (addr != NULL)
					*addr = sc->first_symbol[i].addr;
				return 1;
			}
	} else {
		s = sc->first_symbol;
		while (s != NULL) {
			if (strcmp(symbol, s->name) == 0) {
				if (addr != NULL)
					*addr = s->addr;
				return 1;
			}
			s = s->next;
		}
	}

	return 0;
}


/*
 *  get_symbol_buf():
 *
 *  Returns a buffer with room for a symbol's name, an offset, and color escape
 *  sequences. Its size is returned in *sizep. The buffers are used in turn, and
 *  grow when necessary, so usually nothing is allocated here.
 */
static char *get_symbol_buf(const struct symbol *s, size_t *sizep)
{
	static struct {
		char	*buf;
		size_t	size;
	} bufs[N_SYMBOL_BUFS];
	static int next = 0;

	int i = next;
	size_t size = strlen(s->name) + 50;

	next = (next + 1) % N_SYMBOL_BUFS;

	if (size > bufs[i].size) {
		size += 100;
		CHECK_ALLOCATION(bufs[i].buf = (char *)
		    realloc(bufs[i].buf, size));
		bufs[i].size = size;
	}

	*sizep = bufs[i].size;
	return bufs[i].buf;
}


/*
 *  get_symbol_name_and_n_args():
 *
 *  Translate an address into a symbol name.  The return value is a pointer
 *  to a static buffer, containing the symbol name, which can have any length.
 *  It is valid until N_SYMBOL_BUFS more names have been returned.  (In other
 *  words, this function is not reentrant. This removes the need for memory
 *  allocation at the caller's side.)
 *
 *  If offset is not a NULL pointer, *offset is set to the offset within
 *  the symbol. For example, if there is a symbol at address 0x1000 with
 *  length 0x100, and a caller wants to know the symbol name of address
 *  0x1008, the symbol's name will be found in the static buffer, and
 *  *offset will be set to 0x8.
 *
 *  If n_argsp is non-NULL, *n_argsp is set to the symbol's n_args value.
 *
 *  If no symbol was found, NULL is returned instead.
 */
char *get_symbol_name_and_n_args(struct symbol_context *sc, uint64_t addr,
	uint64_t *offset, int *n_argsp)
{
	struct symbol *s;
	char *symbol_buf;
	size_t size;

	if (sc->n_symbols == 0)
		return NULL;

	if ((addr >> 32) == 0 && (addr & 0x80000000ULL))
		addr |= 0xffffffff00000000ULL;

	if (offset != NULL)
		*offset = 0;

	if (!sc->sorted_array) {
		/*  Slow, linear O(n) search:  */
		s = sc->first_symbol;
		while (s != NULL) {
			/*  Found a match?  */
			if (addr >= s->addr && addr < s->addr + s->len) {
				symbol_buf = get_symbol_buf(s, &size);
				if (addr == s->addr)
					snprintf(symbol_buf, size,
					    "%s", s->name);
				else
					snprintf(symbol_buf, size,
					    "%s+0x%" PRIx64, s->name, (uint64_t)
					    (addr - s->addr));
				if (offset != NULL)
					*offset = addr - s->addr;
				if (n_argsp != NULL)
					*n_argsp = s->n_args;
				return symbol_buf;
			}
			s = s->next;
		}
	} else {
		/*  Faster, O(log n) search:  */
		int lowest = 0, highest = sc->n_symbols - 1;
		while (lowest <= highest) {
			int ofs = (lowest + highest) / 2;
			s = sc->first_symbol + ofs;

			/*  Found a match?  */
			if (addr >= s->addr && addr <= s->addr + (s->len - 1)) {
				symbol_buf = get_symbol_buf(s, &size);
				if (addr == s->addr)
					snprintf(symbol_buf, size,
					    "%s%s%s",
					    color_symbol_ptr(),
					    s->name,
					    color_normal_ptr());
				else
					snprintf(symbol_buf, size,
					    "%s%s%s+0x%" PRIx64,
					    color_symbol_ptr(),
					    s->name,
					    color_normal_ptr(),
					    (uint64_t) (addr - s->addr));

				if (offset != NULL)
					*offset = addr - s->addr;
				if (n_argsp != NULL)
					*n_argsp = s->n_args;

				return symbol_buf;
			}

			if (addr < s->addr)
				highest = ofs - 1;
			else
				lowest = ofs + 1;
		}
	}

	/*  Not found? Then return NULL.  */
	return NULL;
}


/*
 *  get_symbol_name():
 *
 *  See get_symbol_name_and_n_args().
 */
char *get_symbol_name(struct symbol_context *sc, uint64_t addr, uint64_t *offs)
{
	return get_symbol_name_and_n_args(sc, addr, offs, NULL);
}


/*
 *  add_symbol_name():
 *
 *  Add a symbol to the symbol list.
 */
void add_symbol_name(struct symbol_context *sc,
	uint64_t addr, uint64_t len, const char *name, int type, int n_args)
{
	struct symbol *s;

	if (sc->sorted_array) {
		fatal_error(SUBSYS_EMUL, "symbol", "add_symbol_name(): Internal error: the "
		    "symbol array is already sorted");
	}

	if (name == NULL) {
		fatal_error(SUBSYS_EMUL, "symbol", "add_symbol_name(): name = NULL");
	}

	if (addr == 0 && strcmp(name, "_DYNAMIC_LINK") == 0)
		return;

	if (name[0] == '\0')
		return;

	/*  TODO: Maybe this should be optional?  */
	if (name[0] == '.' || name[0] == '$')
		return;

	/*  Quick test-hack:  */
	if (n_args < 0) {
		if (strcmp(name, "strlen") == 0)
			n_args = 1;
		if (strcmp(name, "strcmp") == 0)
			n_args = 2;
		if (strcmp(name, "strcpy") == 0)
			n_args = 2;
		if (strcmp(name, "strncpy") == 0)
			n_args = 3;
		if (strcmp(name, "strlcpy") == 0)
			n_args = 3;
		if (strcmp(name, "strlcat") == 0)
			n_args = 3;
		if (strcmp(name, "strncmp") == 0)
			n_args = 3;
		if (strcmp(name, "memset") == 0)
			n_args = 3;
		if (strcmp(name, "memcpy") == 0)
			n_args = 3;
		if (strcmp(name, "bzero") == 0)
			n_args = 2;
		if (strcmp(name, "bcopy") == 0)
			n_args = 3;
	}

	if ((addr >> 32) == 0 && (addr & 0x80000000ULL))
		addr |= 0xffffffff00000000ULL;

	CHECK_ALLOCATION(s = (struct symbol *) malloc(sizeof(struct symbol)));
	memset(s, 0, sizeof(struct symbol));

	s->name = symbol_demangle_cplusplus(name);

	if (s->name == NULL)
		CHECK_ALLOCATION(s->name = strdup(name));

	s->addr   = addr;
	s->len    = len;
	s->type   = type;
	s->n_args = n_args;

	sc->n_symbols ++;

	/*  Add first in list:  */
	s->next = sc->first_symbol;
	sc->first_symbol = s;
}


/*
 *  read_word():
 *
 *  Reads a whitespace-separated word of any length from a file. Returns a
 *  malloced string, or NULL if there are no more words.
 */
static char *read_word(FILE *f)
{
	char *word;
	size_t len = 0, size = 80;
	int ch;

	do {
		ch = fgetc(f);
	} while (ch != EOF && isspace(ch));

	if (ch == EOF)
		return NULL;

	CHECK_ALLOCATION(word = (char *) malloc(size));

	while (ch != EOF && !isspace(ch)) {
		if (len + 1 >= size) {
			size *= 2;
			CHECK_ALLOCATION(word = (char *) realloc(word, size));
		}
		word[len ++] = ch;
		ch = fgetc(f);
	}

	word[len] = '\0';
	return word;
}


/*
 *  symbol_readfile():
 *
 *  Read 'nm -S' style symbols from a file:  address, size (optional), type,
 *  and name.
 *
 *  TODO: This function is an ugly hack, and should be replaced
 *  with something that reads symbols directly from the executable
 *  images.
 */
void symbol_readfile(struct symbol_context *sc, char *fname)
{
	FILE *f;
	char *addr_str;
	int cur_n_symbols = sc->n_symbols;

	f = fopen(fname, "r");
	if (f == NULL) {
		fatal_error(SUBSYS_EMUL, "symbol", "%s: %s", fname, strerror(errno));
	}

	while ((addr_str = read_word(f)) != NULL) {
		char *len_str = NULL, *type_str = read_word(f), *name;
		uint64_t addr, len = 0;
		int type;

		/*  A size, unless it is a single non-digit:  */
		if (type_str != NULL && (strlen(type_str) >= 2 ||
		    (type_str[0] >= '0' && type_str[0] <= '9'))) {
			len_str = type_str;
			type_str = read_word(f);
		}

		name = read_word(f);
		if (name == NULL) {
			debugmsg(SUBSYS_EMUL, "symbol", VERBOSITY_WARNING, "warning: symbol file parse error");
		} else {
			addr = strtoull(addr_str, NULL, 16);
			if (len_str != NULL)
				len = strtoull(len_str, NULL, 16);
			type = type_str[0];

			if (type != 't' && type != 'r' && type != 'g')
				add_symbol_name(sc, addr, len, name, type, -1);
		}

		free(addr_str);
		free(len_str);
		free(type_str);
		free(name);
	}

	fclose(f);

	debugmsg(SUBSYS_EMUL, "symbol", VERBOSITY_DEBUG, "%i symbols\n", sc->n_symbols - cur_n_symbols);
}


/*
 *  sym_addr_compare():
 *
 *  Helper function for sorting symbols according to their address.
 */
int sym_addr_compare(const void *a, const void *b)
{
	struct symbol *p1 = (struct symbol *) a;
	struct symbol *p2 = (struct symbol *) b;

	if (p1->addr < p2->addr)
		return -1;
	if (p1->addr > p2->addr)
		return 1;

	return 0;
}


/*
 *  symbol_recalc_sizes():
 *
 *  Recalculate sizes of symbols that have size = 0, by creating an array
 *  containing all symbols, qsort()-ing that array according to address, and
 *  recalculating the size fields if necessary.
 */
void symbol_recalc_sizes(struct symbol_context *sc)
{
	struct symbol *tmp_array;
	struct symbol *last_ptr;
	struct symbol *tmp_ptr;
	int i;

	CHECK_ALLOCATION(tmp_array = (struct symbol *) malloc(sizeof (struct symbol) *
	    sc->n_symbols));

	/*  Copy first_symbol --> tmp_array, and remove the old
		first_symbol at the same time:  */
	tmp_ptr = sc->first_symbol;
	i = 0;
	while (tmp_ptr != NULL) {
		tmp_array[i] = *tmp_ptr;
		last_ptr = tmp_ptr;
		tmp_ptr = tmp_ptr->next;
		free(last_ptr);
		i++;
	}

	qsort(tmp_array, sc->n_symbols, sizeof(struct symbol),
	    sym_addr_compare);
	sc->sorted_array = 1;

	/*  Recreate the first_symbol chain:  */
	sc->first_symbol = NULL;
	for (i=0; i<sc->n_symbols; i++) {
		/*  Recalculate size, if 0:  */
		if (tmp_array[i].len == 0) {
			uint64_t len;
			if (i != sc->n_symbols-1)
				len = tmp_array[i+1].addr
				    - tmp_array[i].addr;
			else
				len = 1;

			tmp_array[i].len = len;
		}

		tmp_array[i].next = &tmp_array[i+1];
	}

	sc->first_symbol = tmp_array;
}


/*
 *  symbol_init():
 *
 *  Initialize the symbol hashtables.
 */
void symbol_init(struct symbol_context *sc)
{
	sc->first_symbol = NULL;
	sc->sorted_array = 0;
	sc->n_symbols = 0;
}

