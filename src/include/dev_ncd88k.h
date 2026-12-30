#ifndef	DEV_NCD88K_H
#define	DEV_NCD88K_H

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
 *  Network Computing Devices NCD 19c / MCX (MC88100 X Terminal) board logic.
 *  Hardware reference: Boot Monitor V2.7.3 EPROM and MAME's BSD-3-Clause
 *  src/mame/ncd/{ncd88k.cpp,ncd88k_ram.cpp} (AJR, Patrick Mackinlay).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct machine;
struct ncd88k_data;

#define	NCD88K_BANK0_SIZE	0x00040000U	/*  256 KB Boot Monitor (0x00000000)  */
#define	NCD88K_BANK1_BASE	0x00400000U
#define	NCD88K_BANK1_SIZE	0x00100000U	/*  1 MB Server PROM Bank 1  */
#define	NCD88K_BANK2_BASE	0x00800000U
#define	NCD88K_BANK2_SIZE	0x00100000U	/*  1 MB Server PROM Bank 2  */
#define	NCD88K_PROM_SIZE	(NCD88K_BANK0_SIZE + NCD88K_BANK1_SIZE + NCD88K_BANK2_SIZE)
#define	NCD88K_CODE_BASE	0x04000000U
#define	NCD88K_CODE_SIZE	0x04000000U	/*  64 MB window  */
#define	NCD88K_DATA_BASE	0x08000000U
#define	NCD88K_DATA_SIZE	0x06000000U	/*  96 MB window  */
#define	NCD88K_VRAM_BASE	0x0e000000U

#define	NCD88K_RAM_SLOTS	5
#define	NCD88K_RAM_BANKS	10
#define	NCD88K_RAM_REGS		8

#define	EEPROM93C66_WORDS	256		/*  256 x 16-bit = 512 bytes  */
#define	NCD88K_KBD_QSIZE	256
#define	NCD88K_KBD_MAX_HELD	8

/*  Standalone 93C66 16-bit Microwire serial EEPROM (CAT35C104P):  */
struct eeprom93c66 {
	uint16_t	data[EEPROM93C66_WORDS];
	int		cs;
	int		clk;
	int		di;
	int		do_bit;
	int		ewen;
	int		write_pending;
	int		busy;
	int		state;
	uint32_t	shift;
	int		bits;
	int		addr;
};

/*  Standalone NCD88K 5-slot / 10-bank dynamic RAM mapper:  */
struct ncd88k_ram_bank {
	uint8_t		*ptr;
	uint32_t	size;
	uint32_t	mapped_base;
	uint32_t	mapped_win;
	bool		is_code;
};

struct ncd88k_ram {
	uint32_t		slot_size[NCD88K_RAM_SLOTS];
	uint32_t		ctrl[NCD88K_RAM_REGS];
	struct ncd88k_ram_bank	bank[NCD88K_RAM_BANKS];
};

struct ncd88k_key_code {
	uint8_t		set2;
	bool		set2_e0;
	uint8_t		set3;
};

/*  Standalone PS/2 AT keyboard byte-level state machine (Set 2 & Set 3):  */
struct ncd88k_kbd {
	uint8_t			rx_q[NCD88K_KBD_QSIZE];
	int			rx_head;
	int			rx_count;
	uint8_t			rx_latch;
	bool			rx_ready;
	bool			tx_done;
	uint8_t			pending_cmd;
	uint8_t			scancode_set;
	bool			scanning;

	/*  Escape-sequence & hold/release state for SDL2/VNC input:  */
	unsigned char		esc[24];
	int			esc_len;	/*  -1 after lone ESC  */
	uint64_t		esc_deadline;
	bool			hold_next;
	struct ncd88k_key_code	held[NCD88K_KBD_MAX_HELD];
	int			n_held;
};

/*  Unit-testable component helpers:  */
void ncd88k_eeprom93c66_init(struct eeprom93c66 *e);
void ncd88k_eeprom93c66_write_pins(struct eeprom93c66 *e, int cs, int clk,
	int di);
void ncd88k_eeprom93c66_finish_write(struct eeprom93c66 *e);
int ncd88k_eeprom93c66_do(const struct eeprom93c66 *e);

void ncd88k_ram_init(struct ncd88k_ram *r, const uint32_t slot_sizes[5]);
void ncd88k_ram_destroy(struct ncd88k_ram *r);
void ncd88k_ram_reset(struct ncd88k_ram *r);
bool ncd88k_ram_ctrl_w(struct ncd88k_ram *r, uint32_t offset);
bool ncd88k_ram_rw(struct ncd88k_ram *r, uint32_t paddr, uint8_t *buf,
	size_t len, int writeflag);

void ncd88k_kbd_init(struct ncd88k_kbd *k);
void ncd88k_kbd_host_write(struct ncd88k_kbd *k, uint8_t byte);
uint8_t ncd88k_kbd_read_data(struct ncd88k_kbd *k);
void ncd88k_kbd_ack_rx(struct ncd88k_kbd *k);
void ncd88k_kbd_ack_tx(struct ncd88k_kbd *k);
void ncd88k_kbd_push_rx(struct ncd88k_kbd *k, uint8_t byte);
void ncd88k_kbd_feed_key(struct ncd88k_kbd *k, int key, uint64_t now,
	uint64_t esc_timeout);
void ncd88k_kbd_flush_esc(struct ncd88k_kbd *k);

void ncd88k_mouse_encode_msc(uint8_t out[5], int dx, int dy, int buttons);

/*  Board entry points:  */
struct ncd88k_data *dev_ncd88k_init(struct machine *machine);
void dev_ncd88k_set_rom(struct ncd88k_data *d, const unsigned char *image,
	size_t len);

#endif	/*  DEV_NCD88K_H  */
