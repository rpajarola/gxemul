#ifndef	DEV_RS6000_860_H
#define	DEV_RS6000_860_H

/*
 *  Copyright (C) 2005-2026  Anders Gavare, Art Yerkes, and contributors.
 *  All rights reserved.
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
 *  IBM RS/6000 Model 860 / 850 (ThinkPad Power Series, PReP) chipset and
 *  S3 Aurora64V+ (86CM65) graphics interfaces.
 */

#include <stddef.h>
#include <stdint.h>

struct machine;
struct memory;
struct pci_data;
struct pci_device;
struct rs6000_860_data;
struct s3_aurora_data;

/*
 *  Private internal base address for ISA ports on RS/6000 Model 860/850,
 *  so the 8 MB PReP ISA window at 0x80000000..0x807fffff can translate both
 *  contiguous and discontiguous I/O cycles via memory_device_dispatch().
 */
#define	RS6000_860_ISA_PORTBASE		0x808680000000ULL
#define	RS6000_860_ROM_BASE		0xfff00000ULL
#define	RS6000_860_ROM_SIZE		0x00100000U	/*  1 MB window  */
#define	RS6000_860_NVRAM_SIZE		8192U		/*  8 KB NVRAM   */

struct rs6000_860_data *dev_rs6000_860_init(struct machine *machine,
	const char *irq_path);
void dev_rs6000_860_set_rom(struct rs6000_860_data *d,
	const unsigned char *buf, size_t len);
struct pci_data *dev_rs6000_860_pci_data(struct rs6000_860_data *d);

struct s3_aurora_data *dev_s3_aurora_init(struct machine *machine,
	struct memory *mem, uint64_t isa_portbase, uint64_t pci_mem_offset,
	uint32_t bar0_initial, unsigned char *pci_cfg_mem, const char *name);
void dev_s3_aurora_set_bar0(struct s3_aurora_data *d, uint32_t bar0);

#endif	/*  DEV_RS6000_860_H  */
