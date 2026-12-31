/*
 *  Copyright (C) 2004-2009  Anders Gavare.  All rights reserved.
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
 *  ANY EXPRESS OR IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *  PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR
 *  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 *  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 *  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS
 *  OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 *  WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 *  ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 *
 *  Western Digital Paradise WD90C24A PCI VGA + 2D BitBLT graphics controller
 *  for the IBM RS/6000 Model 850 (ThinkPad Power Series 850, PReP).
 *
 *  Ported to C11 from Art Yerkes' BSD-3-Clause WD90C24A implementation in
 *  prozacchiwawa/gxemul-rs6000-860 (itself based on Anders Gavare's dev_vga).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_rs6000_860.h"
#include "device.h"
#include "devices.h"
#include "display.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "vga.h"

#define	WD90C_TICK_SHIFT		18
#define	WD90C_VRAM_SIZE			(1 * 1024 * 1024)
#define	WD90C_BAR0_SIZE			(16 * 1024 * 1024)
#define	WD90C_FB_ADDR			0x1c00000000ULL
#define	WD90C_WIDTH			800
#define	WD90C_HEIGHT			600

#define	WD90C_SEQ_PR58A			0x26

#define	WD90_23CX_SET_INDEX		0
#define	WD90_23CX_SET_VALUE		1
#define	WD90_23CX_SET_BITBLT		2

#define	WD90_23CX_INVALID_INDEX_BLOCK	(1U << 13)
#define	WD90_23CX_NO_AUTOINC		(1U << 12)
#define	WD90_23CX_INDEX_MASK		(15U << 8)

/*  BitBLT register 0 (Control 1):  */
#define	WD90_23CX_BITBLT_EXECUTE	(1U << 11)
#define	WD90_23CX_BITBLT_DIRECTION	(1U << 8)
#define	WD90_23CX_BITBLT_DEST_LINEAR	(1U << 7)
#define	WD90_23CX_BITBLT_SOURCE_LINEAR	(1U << 6)

/*  BitBLT register 1 (Control 2):  */
#define	WD90_23CX_BITBLT_LINE_DRAW	(1U << 11)
#define	WD90_23CX_BITBLT_QUICKSTART	(1U << 7)
#define	WD90_23CX_BITBLT_DEST_UPDATE	(1U << 6)

/*  CRTC CR31..CR3B signature returned when CR29[2:0] == 5:  */
static const uint8_t wd90c_rev[16] = "WD90C24AREV";

struct wd90c00_data {
	struct machine		*machine;
	struct memory		*mem;
	struct vfb_data		*fb;
	uint8_t			*pci_cfg_mem;

	uint64_t		pci_mem_offset;
	uint64_t		bar0_mapped_addr;
	int			bar0_mapped;
	uint32_t		bar0_busaddr;

	uint32_t		fb_size;
	int			max_x;
	int			max_y;

	unsigned char		*gfx_mem;
	uint32_t		gfx_mem_size;

	/*  Standard VGA & WD90C24A registers:  */
	int			attribute_state;
	uint8_t			attribute_reg_select;
	uint8_t			attribute_reg[256];

	uint8_t			misc_output_reg;

	uint8_t			sequencer_reg_select;
	uint8_t			sequencer_reg[256];

	uint8_t			graphcontr_reg_select;
	uint8_t			graphcontr_reg[256];

	uint8_t			crtc_reg_select;
	uint8_t			crtc_reg[256];

	uint8_t			palette_read_index;
	int			palette_read_subindex;
	uint8_t			palette_write_index;
	int			palette_write_subindex;

	int			retrace;
	int			current_retrace_line;

	int			modified;
	int			update_x1;
	int			update_y1;
	int			update_x2;
	int			update_y2;

	/*  WD90C24A 0x23c0..0x23c7 BitBLT engine:  */
	uint8_t			wd23cx_low;
	uint8_t			wd23cx_high;
	int			wd23cx_operation;
	int			wd23cx_bitblt_half;
	uint16_t		wd23cx_index;
	uint16_t		wd23cx_bitblt_regs[16];
	uint32_t		wd23cx_bitblt_data;
	uint32_t		wd23cx_source_addr;
	uint32_t		wd23cx_source_orig;
	uint32_t		wd23cx_target_addr;
	uint32_t		wd23cx_target_orig;
	int			wd23cx_x;
	int			wd23cx_y;
	int			wd23cx_dim_x;
	int			wd23cx_dim_y;
};


static void wd90c_mark_dirty(struct wd90c00_data *d,
	int x1, int y1, int x2, int y2)
{
	if (x1 < 0)
		x1 = 0;
	if (y1 < 0)
		y1 = 0;
	if (x2 >= d->max_x)
		x2 = d->max_x - 1;
	if (y2 >= d->max_y)
		y2 = d->max_y - 1;
	if (x1 > x2 || y1 > y2)
		return;
	if (x1 < d->update_x1)
		d->update_x1 = x1;
	if (x2 > d->update_x2)
		d->update_x2 = x2;
	if (y1 < d->update_y1)
		d->update_y1 = y1;
	if (y2 > d->update_y2)
		d->update_y2 = y2;
	d->modified = 1;
}


static int wd90c_logical_width(const struct wd90c00_data *d)
{
	int high = (d->crtc_reg[0x51] >> 4) & 3;
	int w = ((int) d->crtc_reg[0x13] + (high << 8)) * 8;

	return w > 0 ? w : d->max_x;
}


static void wd90c_reset_palette(struct wd90c00_data *d)
{
	int i, r, g, b;

	for (i = 16; i < 256; i++) {
		d->fb->rgb_palette[i * 3 + 0] = (unsigned char) ((i & 15) * 4);
		d->fb->rgb_palette[i * 3 + 1] = (unsigned char) ((i & 15) * 4);
		d->fb->rgb_palette[i * 3 + 2] = (unsigned char) ((i & 15) * 4);
	}
	i = 0;
	for (r = 0; r < 2; r++)
		for (g = 0; g < 2; g++)
			for (b = 0; b < 2; b++) {
				d->fb->rgb_palette[i + 0] = (unsigned char) (r * 0xaa);
				d->fb->rgb_palette[i + 1] = (unsigned char) (g * 0xaa);
				d->fb->rgb_palette[i + 2] = (unsigned char) (b * 0xaa);
				i += 3;
			}
	for (r = 0; r < 2; r++)
		for (g = 0; g < 2; g++)
			for (b = 0; b < 2; b++) {
				d->fb->rgb_palette[i + 0] = (unsigned char) (r * 0xaa + 0x55);
				d->fb->rgb_palette[i + 1] = (unsigned char) (g * 0xaa + 0x55);
				d->fb->rgb_palette[i + 2] = (unsigned char) (b * 0xaa + 0x55);
				i += 3;
			}
}


static void wd90c_register_reset(struct wd90c00_data *d)
{
	d->sequencer_reg[VGA_SEQ_MAP_MASK] = 0x0f;
	d->sequencer_reg[0x61] = 0x63;
	d->sequencer_reg[0x66] = 0;
	d->sequencer_reg[0x69] = 0x57;
	d->sequencer_reg[0x6e] = 0x22;
	d->graphcontr_reg[VGA_GRAPHCONTR_MASK] = 0xff;
	d->misc_output_reg = VGA_MISC_OUTPUT_IOAS;

	d->crtc_reg[0x13] = 0x64;	/*  800 / 8 = 100  */
	d->crtc_reg[0x51] = 0;
	d->crtc_reg[0x30] = 0xe1;
	d->crtc_reg[0x2d] = 0x88;
	d->crtc_reg[0x2e] = 0x12;
	d->crtc_reg[0x2f] = 0x40;
	d->crtc_reg[0x36] = 4 << 5;
}


static void wd90c_update_graphics(struct machine *machine,
	struct wd90c00_data *d, int x1, int y1, int x2, int y2)
{
	int x, y;
	int logical_width = wd90c_logical_width(d);
	uint32_t base_ofs = (((uint32_t) d->crtc_reg[0x51] & 0x0cU) << 16) +
	    (((uint32_t) d->crtc_reg[0x35] & 0x0fU) << 14);
	unsigned char row_rgb[WD90C_WIDTH * 3];

	if (x1 < 0)
		x1 = 0;
	if (y1 < 0)
		y1 = 0;
	if (x2 >= d->max_x)
		x2 = d->max_x - 1;
	if (y2 >= d->max_y)
		y2 = d->max_y - 1;
	if (x1 > x2 || y1 > y2)
		return;

	for (y = y1; y <= y2; y++) {
		int span = x2 - x1 + 1;
		uint32_t fb_ofs = ((uint32_t) y * (uint32_t) d->max_x +
		    (uint32_t) x1) * 3U;

		for (x = x1; x <= x2; x++) {
			uint32_t addr = base_ofs +
			    (uint32_t) (y * logical_width + x);
			uint8_t c = (addr < d->gfx_mem_size) ?
			    d->gfx_mem[addr] : 0;
			int dst = (x - x1) * 3;

			row_rgb[dst + 0] = d->fb->rgb_palette[c * 3 + 0];
			row_rgb[dst + 1] = d->fb->rgb_palette[c * 3 + 1];
			row_rgb[dst + 2] = d->fb->rgb_palette[c * 3 + 2];
		}

		if (fb_ofs + (uint32_t) span * 3U <= d->fb_size) {
			dev_fb_access(machine->cpus[0], machine->memory,
			    fb_ofs, row_rgb, (size_t) span * 3U,
			    MEM_WRITE, d->fb);
		}
	}
}


DEVICE_TICK(wd90c00)
{
	struct wd90c00_data *d = (struct wd90c00_data *) extra;

	if (d->modified) {
		wd90c_update_graphics(cpu->machine, d,
		    d->update_x1, d->update_y1, d->update_x2, d->update_y2);
		d->modified = 0;
		d->update_x1 = 999999;
		d->update_x2 = -1;
		d->update_y1 = 999999;
		d->update_y2 = -1;
	}
}


/*
 *  WD90C24A BitBLT engine (ISA ports 0x23c0..0x23c7 and PR58A aperture):
 */
static inline uint32_t wd_data_read(struct wd90c00_data *d, uint32_t addr)
{
	uint32_t mask = d->gfx_mem_size - 1U;

	return (uint32_t) d->gfx_mem[addr & mask] |
	    ((uint32_t) d->gfx_mem[(addr + 1U) & mask] << 8) |
	    ((uint32_t) d->gfx_mem[(addr + 2U) & mask] << 16) |
	    ((uint32_t) d->gfx_mem[(addr + 3U) & mask] << 24);
}


static inline void wd_data_write(struct wd90c00_data *d, uint32_t addr,
	uint32_t val)
{
	uint32_t mask = d->gfx_mem_size - 1U;

	d->gfx_mem[addr & mask] = (uint8_t) (val & 0xffU);
	d->gfx_mem[(addr + 1U) & mask] = (uint8_t) ((val >> 8) & 0xffU);
	d->gfx_mem[(addr + 2U) & mask] = (uint8_t) ((val >> 16) & 0xffU);
	d->gfx_mem[(addr + 3U) & mask] = (uint8_t) ((val >> 24) & 0xffU);
}


static void wd_bitblt_write_byte(struct wd90c00_data *d, int rel, uint8_t val)
{
	d->wd23cx_operation = rel / 2;
	if (rel & 1)
		d->wd23cx_high = val;
	else
		d->wd23cx_low = val;
}


static uint8_t wd_bitblt_read_byte(struct wd90c00_data *d, int rel)
{
	int shift = (rel & 1) ? 8 : 0;

	switch (d->wd23cx_operation) {
	case WD90_23CX_SET_INDEX:
		return (uint8_t) (d->wd23cx_index >> shift);

	case WD90_23CX_SET_VALUE:
		if ((d->wd23cx_index & 0xffU) == 1U) {
			uint8_t idx = (uint8_t) ((d->wd23cx_index >> 8) & 15U);
			uint8_t v = (uint8_t) (d->wd23cx_bitblt_regs[idx] >> shift);
			if (shift)
				v = (uint8_t) ((idx << 4) | (v & 15U));
			return v;
		}
		return 0;

	case WD90_23CX_SET_BITBLT:
		return (uint8_t) (d->wd23cx_bitblt_data >> shift);

	default:
		return 0;
	}
}


static void wd_bitblt_read32(struct wd90c00_data *d)
{
	d->wd23cx_bitblt_data = wd_data_read(d, d->wd23cx_source_addr);
	d->wd23cx_source_addr += 4U;
}


static void wd_bitblt_write32(struct wd90c00_data *d)
{
	uint32_t mask = (d->wd23cx_x > 0 && d->wd23cx_x < 4) ?
	    ((1U << (8 * d->wd23cx_x)) - 1U) : ~0U;
	uint32_t target_mask = ~mask;
	int finished = 0;

	d->wd23cx_bitblt_data = (d->wd23cx_bitblt_data & mask) |
	    (wd_data_read(d, d->wd23cx_target_addr) & target_mask);

	if (((d->wd23cx_bitblt_regs[0] >> 4) & 3U) != 2U)
		wd_data_write(d, d->wd23cx_target_addr, d->wd23cx_bitblt_data);

	d->wd23cx_target_addr += 4U;
	d->wd23cx_x -= 4;

	if (d->wd23cx_x <= 0) {
		int dest_linear =
		    (d->wd23cx_bitblt_regs[0] & WD90_23CX_BITBLT_DEST_LINEAR) != 0;
		int source_linear =
		    (d->wd23cx_bitblt_regs[0] & WD90_23CX_BITBLT_SOURCE_LINEAR) != 0;
		uint32_t row_pitch = d->wd23cx_bitblt_regs[8] & 0xfffU;

		if (!dest_linear) {
			d->wd23cx_target_orig += row_pitch;
			d->wd23cx_target_addr = d->wd23cx_target_orig;
		}
		if (!source_linear) {
			d->wd23cx_source_orig += row_pitch;
			d->wd23cx_source_addr = d->wd23cx_source_orig;
		}
		d->wd23cx_x = d->wd23cx_dim_x;
		d->wd23cx_y -= 1;
		if (d->wd23cx_y <= 0)
			finished = 1;
	}

	if (finished) {
		d->wd23cx_bitblt_regs[0] &= (uint16_t) ~WD90_23CX_BITBLT_EXECUTE;
		if (d->wd23cx_bitblt_regs[1] & WD90_23CX_BITBLT_DEST_UPDATE) {
			d->wd23cx_bitblt_regs[4] =
			    (uint16_t) (d->wd23cx_target_addr & 0xfffU);
			d->wd23cx_bitblt_regs[5] =
			    (uint16_t) ((d->wd23cx_target_addr >> 12) & 0xffU);
		}
		wd90c_mark_dirty(d, 0, 0, d->max_x - 1, d->max_y - 1);
	}
}


static void wd_bitblt_step(struct wd90c00_data *d)
{
	int source_io;
	uint8_t mask;

	if (!(d->wd23cx_bitblt_regs[0] & WD90_23CX_BITBLT_EXECUTE))
		return;

	source_io = (d->wd23cx_bitblt_regs[0] & 3U) != 0;
	mask = (uint8_t) (d->wd23cx_bitblt_regs[14] & 0xffU);

	if (!source_io) {
		if (d->wd23cx_bitblt_regs[1] & WD90_23CX_BITBLT_LINE_DRAW) {
			d->wd23cx_bitblt_regs[0] &=
			    (uint16_t) ~WD90_23CX_BITBLT_EXECUTE;
			return;
		}
		switch ((d->wd23cx_bitblt_regs[0] >> 2) & 3U) {
		case 2: {
			uint8_t fg = (uint8_t) (d->wd23cx_bitblt_regs[10] & 0xffU);
			uint8_t v = fg & mask;
			d->wd23cx_bitblt_data = ((uint32_t) v << 24) |
			    ((uint32_t) v << 16) | ((uint32_t) v << 8) | v;
			break;
		}
		default:
			wd_bitblt_read32(d);
			break;
		}
	}
}


static void wd_bitblt_start(struct wd90c00_data *d)
{
	int source_io, dest_io;
	int guard = 0;

	d->wd23cx_bitblt_regs[0] |= WD90_23CX_BITBLT_EXECUTE;
	d->wd23cx_source_orig = (uint32_t) (d->wd23cx_bitblt_regs[2] & 0xfffU) |
	    (((uint32_t) d->wd23cx_bitblt_regs[3] & 0xffU) << 12);
	d->wd23cx_source_addr = d->wd23cx_source_orig;
	d->wd23cx_target_orig = (uint32_t) (d->wd23cx_bitblt_regs[4] & 0xfffU) |
	    (((uint32_t) d->wd23cx_bitblt_regs[5] & 0xffU) << 12);
	d->wd23cx_target_addr = d->wd23cx_target_orig;
	d->wd23cx_dim_x = (int) (d->wd23cx_bitblt_regs[6] & 0xfffU);
	d->wd23cx_dim_y = (int) (d->wd23cx_bitblt_regs[7] & 0xfffU);
	d->wd23cx_x = d->wd23cx_dim_x;
	d->wd23cx_y = d->wd23cx_dim_y;

	if (d->wd23cx_dim_x <= 0 || d->wd23cx_dim_y <= 0) {
		d->wd23cx_bitblt_regs[0] &= (uint16_t) ~WD90_23CX_BITBLT_EXECUTE;
		return;
	}

	source_io = (d->wd23cx_bitblt_regs[0] & 3U) != 0;
	dest_io = ((d->wd23cx_bitblt_regs[0] >> 4) & 3U) != 0;
	if (!source_io)
		wd_bitblt_step(d);

	while (!source_io && !dest_io &&
	    (d->wd23cx_bitblt_regs[0] & WD90_23CX_BITBLT_EXECUTE) &&
	    guard++ < (WD90C_VRAM_SIZE / 4)) {
		wd_bitblt_step(d);
		wd_bitblt_write32(d);
	}
}


static void wd_bitblt_next(struct wd90c00_data *d)
{
	uint16_t value = (uint16_t) d->wd23cx_low |
	    ((uint16_t) d->wd23cx_high << 8);

	switch (d->wd23cx_operation) {
	case WD90_23CX_SET_INDEX:
		d->wd23cx_index = value & (uint16_t) ~WD90_23CX_INVALID_INDEX_BLOCK;
		if ((d->wd23cx_index & 0xffU) > 2U)
			d->wd23cx_index |= WD90_23CX_INVALID_INDEX_BLOCK;
		break;

	case WD90_23CX_SET_VALUE:
		if (!(d->wd23cx_index & WD90_23CX_NO_AUTOINC)) {
			d->wd23cx_index = (uint16_t) (
			    (d->wd23cx_index & ~WD90_23CX_INDEX_MASK) |
			    ((d->wd23cx_index + 0x100U) & WD90_23CX_INDEX_MASK));
		}
		break;

	case WD90_23CX_SET_BITBLT:
		if ((d->wd23cx_bitblt_regs[0] & 3U) == 2U) {
			int half = d->wd23cx_bitblt_half;
			d->wd23cx_bitblt_half = !half;
			if (!half)
				wd_bitblt_step(d);
		}
		break;
	}
}


static void wd_bitblt_commit(struct wd90c00_data *d)
{
	uint16_t value = (uint16_t) d->wd23cx_low |
	    ((uint16_t) d->wd23cx_high << 8);

	switch (d->wd23cx_operation) {
	case WD90_23CX_SET_INDEX:
		d->wd23cx_index = value;
		if ((d->wd23cx_index & 0xffU) > 2U)
			d->wd23cx_index |= WD90_23CX_INVALID_INDEX_BLOCK;
		else
			d->wd23cx_index &= (uint16_t) ~WD90_23CX_INVALID_INDEX_BLOCK;
		break;

	case WD90_23CX_SET_VALUE:
		if ((d->wd23cx_index & 0xffU) == 1U) {
			int idx = (value >> 12) & 15;
			d->wd23cx_bitblt_regs[idx] = value;
			if (idx == 0 && (value & WD90_23CX_BITBLT_EXECUTE))
				wd_bitblt_start(d);
			else if (idx == 2 &&
			    (d->wd23cx_bitblt_regs[1] &
			    (WD90_23CX_BITBLT_QUICKSTART |
			    WD90_23CX_BITBLT_DEST_UPDATE)) ==
			    (WD90_23CX_BITBLT_QUICKSTART |
			    WD90_23CX_BITBLT_DEST_UPDATE))
				wd_bitblt_start(d);
			else if (idx == 4 &&
			    (d->wd23cx_bitblt_regs[1] &
			    WD90_23CX_BITBLT_QUICKSTART))
				wd_bitblt_start(d);
		}
		break;

	case WD90_23CX_SET_BITBLT:
		if ((d->wd23cx_bitblt_regs[0] & 3U) == 2U) {
			d->wd23cx_bitblt_half = !d->wd23cx_bitblt_half;
			d->wd23cx_bitblt_data =
			    (d->wd23cx_bitblt_data << 16) | value;
			if (!d->wd23cx_bitblt_half)
				wd_bitblt_write32(d);
		}
		break;
	}
}


/*
 *  Linear framebuffer / PR58A BitBLT aperture access (16 MB BAR0):
 */
DEVICE_ACCESS(wd90c00_vram)
{
	struct wd90c00_data *d = (struct wd90c00_data *) extra;
	uint8_t pr58a = d->sequencer_reg[WD90C_SEQ_PR58A];
	int logical_width;
	size_t i;

	if (pr58a & 1U) {
		if (pr58a & 2U) {
			if (writeflag == MEM_WRITE) {
				for (i = 0; i < len; i++) {
					wd_bitblt_write_byte(d,
					    4 + (int) (i & 1U), data[i]);
					if (i != 0 && !(i & 1U))
						wd_bitblt_commit(d);
				}
				wd_bitblt_commit(d);
			} else {
				for (i = 0; i < len; i++) {
					data[i] = wd_bitblt_read_byte(d,
					    4 + (int) (i & 1U));
					if (i != 0 && !(i & 1U))
						wd_bitblt_next(d);
				}
				wd_bitblt_next(d);
			}
		} else {
			if (writeflag == MEM_WRITE) {
				for (i = 0; i < len; i++) {
					wd_bitblt_write_byte(d,
					    (int) ((relative_addr + i) & 7U),
					    data[i]);
					if (i != 0 && !(i & 1U))
						wd_bitblt_commit(d);
				}
				wd_bitblt_commit(d);
			} else {
				for (i = 0; i < len; i++) {
					data[i] = wd_bitblt_read_byte(d,
					    (int) ((relative_addr + i) & 7U));
					if (i != 0 && !(i & 1U))
						wd_bitblt_next(d);
				}
				wd_bitblt_next(d);
			}
		}
		return 1;
	}

	relative_addr &= (uint64_t) (d->gfx_mem_size - 1U);
	if (relative_addr + len > d->gfx_mem_size)
		return 1;

	if (writeflag == MEM_WRITE) {
		int x1, y1, x2, y2;

		memcpy(d->gfx_mem + relative_addr, data, len);
		logical_width = wd90c_logical_width(d);
		y1 = (int) (relative_addr / (uint64_t) logical_width);
		x1 = (int) (relative_addr % (uint64_t) logical_width);
		y2 = (int) ((relative_addr + len - 1U) /
		    (uint64_t) logical_width);
		x2 = (int) ((relative_addr + len - 1U) %
		    (uint64_t) logical_width);
		if (y1 != y2) {
			x1 = 0;
			x2 = d->max_x - 1;
		}
		wd90c_mark_dirty(d, x1, y1, x2, y2);
	} else {
		memcpy(data, d->gfx_mem + relative_addr, len);
	}
	return 1;
}


/*
 *  WD90C24A BitBLT ISA I/O ports (0x23c0..0x23c7):
 */
DEVICE_ACCESS(wd90c00_bitblt)
{
	struct wd90c00_data *d = (struct wd90c00_data *) extra;
	size_t i;

	for (i = 0; i < len; i++) {
		int target = (int) ((relative_addr + i) & 7U);
		if (writeflag == MEM_WRITE)
			wd_bitblt_write_byte(d, target, data[i]);
		else
			data[i] = wd_bitblt_read_byte(d, target);
	}
	if (writeflag == MEM_WRITE)
		wd_bitblt_commit(d);
	else
		wd_bitblt_next(d);
	return 1;
}


/*
 *  Standard VGA + WD90C24A control ports (0x3c0..0x3df):
 */
DEVICE_ACCESS(wd90c00_ctrl)
{
	struct wd90c00_data *d = (struct wd90c00_data *) extra;
	size_t i;

	for (i = 0; i < len; i++) {
		uint8_t idata = data[i];
		uint8_t odata = 0;

		switch (relative_addr) {
		case VGA_ATTRIBUTE_ADDR:		/*  0x3c0  */
			if (d->attribute_state == 0) {
				if (writeflag == MEM_READ)
					odata = d->attribute_reg_select;
				else {
					d->attribute_reg_select = idata & 0x1fU;
					d->attribute_state = 1;
				}
			} else {
				d->attribute_state = 0;
				d->attribute_reg[d->attribute_reg_select] =
				    idata;
			}
			break;

		case VGA_ATTRIBUTE_DATA_READ:		/*  0x3c1  */
			if (writeflag == MEM_READ)
				odata = d->attribute_reg[d->attribute_reg_select];
			break;

		case VGA_MISC_OUTPUT_W:			/*  0x3c2  */
			if (writeflag == MEM_WRITE)
				d->misc_output_reg = idata;
			else
				odata = 0x00;
			break;

		case VGA_SEQUENCER_ADDR:		/*  0x3c4  */
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg_select;
			else
				d->sequencer_reg_select = idata;
			break;

		case VGA_SEQUENCER_DATA:		/*  0x3c5  */
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg[d->sequencer_reg_select];
			else
				d->sequencer_reg[d->sequencer_reg_select] =
				    idata;
			break;

		case VGA_DAC_ADDR_READ:			/*  0x3c7  */
			if (writeflag == MEM_WRITE) {
				d->palette_read_index = idata;
				d->palette_read_subindex = 0;
			}
			break;

		case VGA_DAC_ADDR_WRITE:		/*  0x3c8  */
			if (writeflag == MEM_WRITE) {
				d->palette_write_index = idata;
				d->palette_write_subindex = 0;
				d->palette_read_index = idata;
				d->palette_read_subindex = 0;
			} else {
				odata = d->palette_write_index;
			}
			break;

		case VGA_DAC_DATA:			/*  0x3c9  */
			if (writeflag == MEM_WRITE) {
				unsigned char newv =
				    (unsigned char) ((idata & 63U) << 2);
				int idx = (int) d->palette_write_index * 3 +
				    d->palette_write_subindex;
				if (d->fb->rgb_palette[idx] != newv) {
					d->fb->rgb_palette[idx] = newv;
					wd90c_mark_dirty(d, 0, 0,
					    d->max_x - 1, d->max_y - 1);
				}
				d->palette_write_subindex++;
				if (d->palette_write_subindex == 3) {
					d->palette_write_index++;
					d->palette_write_subindex = 0;
				}
			} else {
				int idx = (int) d->palette_read_index * 3 +
				    d->palette_read_subindex;
				odata = (uint8_t) ((d->fb->rgb_palette[idx] >> 2)
				    & 63U);
				d->palette_read_subindex++;
				if (d->palette_read_subindex == 3) {
					d->palette_read_index++;
					d->palette_read_subindex = 0;
				}
			}
			break;

		case VGA_MISC_OUTPUT_R:			/*  0x3cc  */
			odata = d->misc_output_reg;
			break;

		case VGA_GRAPHCONTR_ADDR:		/*  0x3ce  */
			if (writeflag == MEM_READ)
				odata = d->graphcontr_reg_select;
			else
				d->graphcontr_reg_select = idata;
			break;

		case VGA_GRAPHCONTR_DATA:		/*  0x3cf  */
			if (writeflag == MEM_READ)
				odata = d->graphcontr_reg[d->graphcontr_reg_select];
			else
				d->graphcontr_reg[d->graphcontr_reg_select] =
				    idata;
			break;

		case VGA_CRTC_ADDR:			/*  0x3d4  */
			if (writeflag == MEM_READ)
				odata = d->crtc_reg_select;
			else
				d->crtc_reg_select = idata;
			break;

		case VGA_CRTC_DATA:			/*  0x3d5  */
			if (writeflag == MEM_READ) {
				if ((d->crtc_reg[0x29] & 7U) == 5U) {
					odata = wd90c_rev[
					    (d->crtc_reg_select + 15U) & 15U];
				} else {
					odata = d->crtc_reg[d->crtc_reg_select];
				}
			} else {
				d->crtc_reg[d->crtc_reg_select] = idata;
				if (d->crtc_reg_select ==
				    VGA_CRTC_START_ADDR_HIGH ||
				    d->crtc_reg_select ==
				    VGA_CRTC_START_ADDR_LOW ||
				    d->crtc_reg_select == 0x13 ||
				    d->crtc_reg_select == 0x35 ||
				    d->crtc_reg_select == 0x51) {
					wd90c_mark_dirty(d, 0, 0,
					    d->max_x - 1, d->max_y - 1);
				} else if (d->crtc_reg_select == 0x59) {
					uint32_t bar = (d->bar0_busaddr &
					    0x00ffffffU) |
					    ((uint32_t) idata << 24);
					dev_wd90c00_set_bar0(d, bar);
				} else if (d->crtc_reg_select == 0x5a) {
					uint32_t bar = (d->bar0_busaddr &
					    0xff00ffffU) |
					    ((uint32_t) idata << 16);
					dev_wd90c00_set_bar0(d, bar);
				}
			}
			break;

		case VGA_INPUT_STATUS_1:		/*  0x3da  */
		case VGA_INPUT_STATUS_1 + 1:		/*  0x3db  */
			d->attribute_state = 0;
			d->retrace = !d->retrace;
			d->current_retrace_line =
			    (d->current_retrace_line + 1) & 7;
			if (d->retrace)
				odata = VGA_IS1_DISPLAY_VRETRACE;
			else if (d->current_retrace_line == 0)
				odata = VGA_IS1_DISPLAY_VRETRACE |
				    VGA_IS1_DISPLAY_DISPLAY_DISABLE;
			break;
		}

		if (writeflag == MEM_READ)
			data[i] = odata;
		relative_addr++;
	}

	return 1;
}


static void wd90c_unmap_bar0(struct wd90c00_data *d)
{
	int i;

	if (!d->bar0_mapped)
		return;

	for (i = 0; i < d->mem->n_mmapped_devices; i++) {
		if (d->mem->devices[i].baseaddr == d->bar0_mapped_addr &&
		    d->mem->devices[i].extra == d &&
		    d->mem->devices[i].f == dev_wd90c00_vram_access) {
			memory_device_remove(d->mem, i);
			break;
		}
	}
	d->bar0_mapped = 0;
}


void dev_wd90c00_set_bar0(struct wd90c00_data *d, uint32_t pci_bar0)
{
	uint32_t aligned = pci_bar0 & 0xff000000U;
	uint64_t new_addr;

	if (d == NULL)
		return;
	if (pci_bar0 == 0xffffffffU)
		return;

	if (d->pci_cfg_mem != NULL) {
		d->pci_cfg_mem[0x10] = (uint8_t) (aligned & 0xffU);
		d->pci_cfg_mem[0x11] = (uint8_t) ((aligned >> 8) & 0xffU);
		d->pci_cfg_mem[0x12] = (uint8_t) ((aligned >> 16) & 0xffU);
		d->pci_cfg_mem[0x13] = (uint8_t) ((aligned >> 24) & 0xffU);
	}

	new_addr = d->pci_mem_offset + (uint64_t) aligned;
	if (d->bar0_mapped && d->bar0_mapped_addr == new_addr)
		return;

	wd90c_unmap_bar0(d);

	d->bar0_busaddr = aligned;
	d->bar0_mapped_addr = new_addr;
	memory_device_register(d->mem, "wd90c00_vram",
	    d->bar0_mapped_addr, WD90C_BAR0_SIZE,
	    dev_wd90c00_vram_access, d, DM_DEFAULT, NULL);
	d->bar0_mapped = 1;
}


struct wd90c00_data *dev_wd90c00_init(struct machine *machine,
	struct memory *mem, uint64_t isa_portbase, uint64_t pci_mem_offset,
	uint32_t initial_bar0, uint8_t *pci_cfg_mem, const char *name)
{
	struct wd90c00_data *d;

	CHECK_ALLOCATION(d = (struct wd90c00_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->mem = mem;
	d->pci_mem_offset = pci_mem_offset;
	d->pci_cfg_mem = pci_cfg_mem;
	d->max_x = WD90C_WIDTH;
	d->max_y = WD90C_HEIGHT;
	d->gfx_mem_size = WD90C_VRAM_SIZE;

	CHECK_ALLOCATION(d->gfx_mem =
	    (unsigned char *) calloc(1, d->gfx_mem_size));

	d->fb_size = (uint32_t) (d->max_x * d->max_y * 3);
	d->fb = dev_fb_init(machine, mem, WD90C_FB_ADDR, VFB_GENERIC,
	    d->max_x, d->max_y, d->max_x, d->max_y, 24,
	    name != NULL ? name : "WD90C24A VGA");

	wd90c_reset_palette(d);
	wd90c_register_reset(d);

	d->update_x1 = 0;
	d->update_y1 = 0;
	d->update_x2 = d->max_x - 1;
	d->update_y2 = d->max_y - 1;
	d->modified = 1;

	/*  VGA control ports 0x3c0..0x3df and BitBLT ports 0x23c0..0x23c7:  */
	memory_device_register(mem, "wd90c00_ctrl",
	    isa_portbase + 0x3c0, 32,
	    dev_wd90c00_ctrl_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "wd90c00_bitblt",
	    isa_portbase + 0x23c0, 8,
	    dev_wd90c00_bitblt_access, d, DM_DEFAULT, NULL);

	/*  Map initial PCI BAR0 linear framebuffer:  */
	d->bar0_busaddr = initial_bar0;
	d->bar0_mapped_addr = pci_mem_offset + (uint64_t) initial_bar0;
	memory_device_register(mem, "wd90c00_vram",
	    d->bar0_mapped_addr, WD90C_BAR0_SIZE,
	    dev_wd90c00_vram_access, d, DM_DEFAULT, NULL);
	d->bar0_mapped = 1;

	machine_add_tickfunction(machine, dev_wd90c00_tick, d,
	    WD90C_TICK_SHIFT);

	return d;
}
