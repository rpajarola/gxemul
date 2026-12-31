#ifndef	DEV_XD88_H
#define	DEV_XD88_H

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
 *  Tektronix XD88 Compute Engine Module (CEM) & I/O Board (IOB)
 */

#include <stddef.h>
#include <stdint.h>

/*  CE board rear-panel 8-bit DIP switches (0xfff10003):
    bits 3:0  console port & baud (0xb = CE Port 1 @ 9600 baud)
    bit  4    verbose POST & SCSI diagnostics (1 = verbose, 0 = quiet)
    bit  5    auto-boot source (0 = SCSI, 1 = LAN dinex.xd8801)
    bits 7:6  boot mode (0x00 = auto-boot, 0x80 = manual boot> prompt;
              0xdb = interactive POWER_UP MODE SETUP MENU)  */
#define	XD88_DEFAULT_SWITCHES	0x9bU
#define	XD88_SW_VERBOSE		0x10U
#define	XD88_SW_BOOT_LAN	0x20U
#define	XD88_SW_MODE_MASK	0xc0U
#define	XD88_SW_MODE_MANUAL	0x80U
#define	XD88_SW_SETUP_MENU	0xdbU

struct machine;
struct xd88_data;
struct xd88_10_data;

struct xd88_data *dev_xd88_init(struct machine *machine);
void dev_xd88_set_rom(struct xd88_data *d, const unsigned char *image,
	size_t len);
void dev_xd88_set_switches(struct xd88_data *d, uint8_t sw);
uint8_t dev_xd88_get_switches(struct xd88_data *d);
int dev_xd88_console_handle(struct xd88_data *d);

struct xd88_10_data *dev_xd88_10_init(struct machine *machine);
void dev_xd88_10_populate_diags_config(struct xd88_10_data *d);
void dev_xd88_10_set_switches(struct xd88_10_data *d, uint8_t sw);
uint8_t dev_xd88_10_get_switches(struct xd88_10_data *d);
int dev_xd88_10_console_handle(struct xd88_10_data *d);
void dev_xd88_10_kbd_poll(struct xd88_10_data *d, int handle);
int xd88_10_boot_from_disk(struct machine *machine, int disk_id,
	int disk_type, uint64_t *entrypointp);

#endif	/*  DEV_XD88_H  */
