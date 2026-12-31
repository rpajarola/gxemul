/*
 *  Copyright (C) 2004-2026  Anders Gavare, Art Yerkes, and contributors.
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
 *  COMMENT: S3 Aurora64V+ (86CM65) PCI VGA / 2D accelerator device
 *
 *  Ported to C11 from the BSD-3-Clause dev_86mc65.cc in
 *  prozacchiwawa/gxemul-rs6000-860 (built on Anders Gavare's dev_vga.c).
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_pci.h"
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

extern unsigned char font8x16[];


#define	S3_TICK_SHIFT		16
#define	S3_FB_ADDR		0x1490000000ULL
#define	S3_BAR0_WINDOW		(32U * 1024U * 1024U)
#define	S3_VRAM_SIZE		(2U * 1024U * 1024U)
#define	S3_LEGACY_VGA_OFFSET	0xa0000ULL
#define	S3_LEGACY_VGA_SIZE	0x10000ULL

#define	MODE_CHARCELL		0
#define	MODE_GRAPHICS		1
#define	GRAPHICS_MODE_4BIT	1
#define	GRAPHICS_MODE_8BIT	2

#define	MAX_RETRACE_SCANLINES	1024
#define	N_IS1_READ_THRESHOLD	30


struct s3_aurora_data {
	struct machine		*machine;
	struct memory		*mem;
	unsigned char		*pci_cfg_mem;

	uint64_t		isa_portbase;
	uint64_t		pci_mem_offset;
	uint32_t		bar0;
	uint64_t		mapped_bar0_addr;
	int			bar0_mapped;

	struct vfb_data		*fb;
	uint32_t		fb_size;
	int			fb_max_x;
	int			fb_max_y;
	int			max_x;
	int			max_y;

	int			cur_mode;
	int			pixel_repx, pixel_repy;

	/*  Text mode:  */
	int			font_width;
	int			font_height;
	const unsigned char	*font;
	size_t			charcells_size;
	unsigned char		*charcells;
	unsigned char		*charcells_outputed;
	unsigned char		*charcells_drawn;

	/*  Graphics mode:  */
	int			graphics_mode;
	int			bits_per_pixel;
	unsigned char		*gfx_mem;
	uint32_t		gfx_mem_size;

	/*  VGA registers:  */
	int			attribute_state;
	unsigned char		attribute_reg_select;
	unsigned char		attribute_reg[256];
	unsigned char		misc_output_reg;
	unsigned char		sequencer_reg_select;
	unsigned char		sequencer_reg[256];
	unsigned char		graphcontr_reg_select;
	unsigned char		graphcontr_reg[256];
	unsigned char		crtc_reg_select;
	unsigned char		crtc_reg[256];

	unsigned char		palette_read_index;
	char			palette_read_subindex;
	unsigned char		palette_write_index;
	char			palette_write_subindex;

	int			current_retrace_line;
	unsigned char		*retrace_palette;
	int			use_palette_per_line;
	int64_t			n_is1_reads;

	uint16_t		hend, vend, helast, velast;

	int			console_handle;
	int			cursor_x, cursor_y;

	int			modified;
	int			palette_modified;
	int			update_x1, update_y1;
	int			update_x2, update_y2;

	/*  S3 2D accelerator state:  */
	int			s3_src_x, s3_src_y;
	int			s3_pix_x, s3_pix_y;
	int			s3_fg_color, s3_bg_color;
	int			s3_fg_color_mix, s3_bg_color_mix;
	int			s3_v_dir, s3_h_dir, s3_pixel_bit;
	bool			s3_y_major, s3_last_pof, s3_no_draw;
	bool			s3_bit_order;
	int			s3_rect_width, s3_rect_height;
	int			s3_curr_x, s3_curr_y;
	int			s3_dest_x, s3_dest_y;
	int			s3_current_command;
	uint32_t		s3_pixel_xfer;
	uint32_t		s3_color_compare;
	uint32_t		s3_cursor_address;

	/*  BEE8h multifunction control registers:  */
	uint16_t		bee8_regs[16];

	int			s3_cmd_mx, s3_cmd_bus_size;
	int			s3_cmd_swap, s3_cmd_pxtrans;
	uint8_t			s3_color_stack;
	uint32_t		cursor_palette[4];
	int			cursor_on;
	int			cursor_hot_x, cursor_hot_y;

	bool			window_mapped;
	int			fifo_in_progress;
	bool			odd_fifo;

	uint32_t		plane_read_mask, plane_write_mask;
	uint32_t		adv_fun_4ae8, short_stroke_transfer;
	uint16_t		line_errorterm;
	uint16_t		line_axial_step, line_diagonal_step;

	uint8_t			reg_ff00_data[0x100];
};


static inline int s3_logical_width(const struct s3_aurora_data *d)
{
	int hi = (d->crtc_reg[0x51] >> 4) & 3;
	int w = (d->crtc_reg[0x13] + (hi << 8)) * 8;
	return w > 0 ? w : 1024;
}


static inline uint16_t s3_get_le16(bool already_le, uint64_t idata)
{
	if (already_le)
		return (uint16_t) idata;
	return (uint16_t) (((idata >> 8) & 0xffU) | ((idata << 8) & 0xff00U));
}


static inline uint32_t s3_get_le32(bool already_le, uint64_t idata)
{
	if (already_le)
		return (uint32_t) idata;
	return (uint32_t) s3_get_le16(false, idata >> 16) |
	    ((uint32_t) s3_get_le16(false, idata) << 16);
}


static inline uint32_t s3_get_le_swap(bool already_le, uint64_t idata,
	size_t len)
{
	if (already_le || len == 1)
		return (uint32_t) idata;
	if (len == 2)
		return ((uint32_t) s3_get_le16(false, idata >> 16) << 16) |
		    s3_get_le16(false, idata);
	return (uint32_t) s3_get_le16(false, idata >> 16) |
	    ((uint32_t) s3_get_le16(false, idata) << 16);
}


static void s3_recalc_cursor_position(struct s3_aurora_data *d)
{
	int base = (d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8) +
	    d->crtc_reg[VGA_CRTC_START_ADDR_LOW];
	int ofs = d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_HIGH] * 256 +
	    d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_LOW];
	int max_x = d->max_x > 0 ? d->max_x : 80;

	ofs -= base;
	if (ofs < 0)
		ofs = 0;
	d->cursor_x = ofs % max_x;
	d->cursor_y = ofs / max_x;
}


static void s3_register_reset(struct s3_aurora_data *d)
{
	d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_HIGH] = 0;
	d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_LOW] = 0;
	d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] = 0;
	d->crtc_reg[VGA_CRTC_START_ADDR_LOW] = 0;

	s3_recalc_cursor_position(d);

	d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] =
	    (unsigned char) (d->font_height - 2);
	d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END] =
	    (unsigned char) (d->font_height - 1);

	d->sequencer_reg[VGA_SEQ_MAP_MASK] = 0x0f;
	d->graphcontr_reg[VGA_GRAPHCONTR_MASK] = 0xff;
	d->misc_output_reg = VGA_MISC_OUTPUT_IOAS;
	d->n_is1_reads = 0;

	/*  S3 Aurora64V+ (86CM65) chip identification and 2 MB VRAM size:  */
	d->crtc_reg[0x13] = 0x50;
	d->crtc_reg[0x2d] = 0x88;
	d->crtc_reg[0x2e] = 0x12;
	d->crtc_reg[0x2f] = 0x40;
	d->crtc_reg[0x30] = 0xe1;
	d->crtc_reg[0x36] = 4 << 5;	/*  2 MB  */
	d->crtc_reg[0x51] = 0;
}


static void s3_reset_palette(struct s3_aurora_data *d, int grayscale)
{
	static const unsigned char c[16 * 3] = {
		0x00, 0x00, 0x00,	0x00, 0x00, 0xaa,
		0x00, 0xaa, 0x00,	0x00, 0xaa, 0xaa,
		0xaa, 0x00, 0x00,	0xaa, 0x00, 0xaa,
		0xaa, 0x55, 0x00,	0xaa, 0xaa, 0xaa,
		0x55, 0x55, 0x55,	0x55, 0x55, 0xff,
		0x55, 0xff, 0x55,	0x55, 0xff, 0xff,
		0xff, 0x55, 0x55,	0xff, 0x55, 0xff,
		0xff, 0xff, 0x55,	0xff, 0xff, 0xff
	};
	int i;

	if (grayscale) {
		for (i = 0; i < 16; i++) {
			int g = (c[i * 3 + 0] + c[i * 3 + 1] +
			    c[i * 3 + 2]) / 3;
			d->fb->rgb_palette[i * 3 + 0] = (unsigned char) g;
			d->fb->rgb_palette[i * 3 + 1] = (unsigned char) g;
			d->fb->rgb_palette[i * 3 + 2] = (unsigned char) g;
		}
	} else {
		memcpy(d->fb->rgb_palette, c, sizeof(c));
	}
}


static void s3_update_gfx_cursor(struct s3_aurora_data *d)
{
	int ox, oy, on;

	if (d->fb == NULL || d->fb->fb_window == NULL)
		return;

	ox = ((d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_X_HIGH] & 15) << 8) |
	    d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_X_LOW];
	oy = ((d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_Y_HIGH] & 15) << 8) |
	    d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_Y_LOW];
	on = d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_MODE] & 1;

	d->cursor_on = on;
	dev_fb_setcursor(d->fb, ox - d->cursor_hot_x, oy - d->cursor_hot_y,
	    on, 64, 64);
}


static void s3_compose_gfx_cursor(struct s3_aurora_data *d)
{
	struct fb_window *win;
	bool x11_mode;
	int y, x;

	if (d->fb == NULL || d->fb->fb_window == NULL)
		return;

	win = d->fb->fb_window;
	x11_mode = (d->crtc_reg[VGA_CRTC_EXTENDED_RAMDAC_CONTROL] & 0x10) != 0;

	for (y = 0; y < 64 && y < CURSOR_MAXY; y++) {
		uint32_t row = d->s3_cursor_address + 16U * (uint32_t) y;
		for (x = 0; x < 64 && x < CURSOR_MAXX; x++) {
			uint32_t word_pair = (uint32_t) (x >> 4);
			uint32_t byte_off = (uint32_t) ((x >> 3) & 1);
			uint32_t idx0 = row + word_pair * 4U + byte_off;
			uint32_t idx1 = idx0 + 2U;
			uint8_t b0 = (idx0 < d->gfx_mem_size) ?
			    d->gfx_mem[idx0] : 0;
			uint8_t b1 = (idx1 < d->gfx_mem_size) ?
			    d->gfx_mem[idx1] : 0;
			uint8_t mask = (uint8_t) (1U << (7 - (x & 7)));
			uint8_t color = (uint8_t) ((((b0 & mask) != 0) << 1) |
			    ((b1 & mask) != 0));
			int px = -1;

			if (x11_mode) {
				if (color == 2)
					px = 0;
				else if (color == 3)
					px = 255;
			} else {
				if (color == 0)
					px = 0;
				else if (color == 1)
					px = 255;
				else if (color == 3)
					px = 128;
			}
			win->cursor_pixels[y][x] = px;
		}
	}

	s3_update_gfx_cursor(d);
}


static void s3_update_graphics(struct machine *machine,
	struct s3_aurora_data *d, int x1, int y1, int x2, int y2)
{
	int x, y, ix, iy, c;
	int rx = d->pixel_repx, ry = d->pixel_repy;
	int logical_width = s3_logical_width(d);
	unsigned char pixel[3];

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
		for (x = x1; x <= x2; x++) {
			uint32_t addr = (uint32_t) (y * logical_width + x) *
			    (uint32_t) d->bits_per_pixel;
			addr += (uint32_t) (d->crtc_reg[0x51] & 0x0c) << 16;
			addr += (uint32_t) (d->crtc_reg[0x35] & 0x0f) << 14;

			pixel[0] = pixel[1] = pixel[2] = 0;
			switch (d->bits_per_pixel) {
			case 8:
				addr >>= 3;
				if (addr >= d->gfx_mem_size)
					break;
				c = d->gfx_mem[addr];
				pixel[0] = d->fb->rgb_palette[c * 3 + 0];
				pixel[1] = d->fb->rgb_palette[c * 3 + 1];
				pixel[2] = d->fb->rgb_palette[c * 3 + 2];
				break;
			case 4:
				addr >>= 2;
				if ((addr >> 1) >= d->gfx_mem_size)
					break;
				if (addr & 1)
					c = d->gfx_mem[addr >> 1] >> 4;
				else
					c = d->gfx_mem[addr >> 1] & 0x0f;
				pixel[0] = d->fb->rgb_palette[c * 3 + 0];
				pixel[1] = d->fb->rgb_palette[c * 3 + 1];
				pixel[2] = d->fb->rgb_palette[c * 3 + 2];
				break;
			}

			for (iy = y * ry; iy < (y + 1) * ry; iy++) {
				for (ix = x * rx; ix < (x + 1) * rx; ix++) {
					uint32_t addr2 = (uint32_t)
					    (d->fb_max_x * iy + ix) * 3U;
					if (addr2 + 3U <= d->fb_size)
						dev_fb_access(machine->cpus[0],
						    machine->memory, addr2,
						    pixel, sizeof(pixel),
						    MEM_WRITE, d->fb);
				}
			}
		}
	}
}


static void s3_update_text(struct machine *machine, struct s3_aurora_data *d,
	int x1, int y1, int x2, int y2)
{
	int fg, bg, x, y, subx, line;
	size_t i, start, end, base;
	int font_size = d->font_height;
	int font_width = d->font_width;
	unsigned char *pal = d->fb->rgb_palette;

	if (d->charcells == NULL || d->charcells_size == 0)
		return;
	if (d->pixel_repx * font_width > 8 * 8)
		return;

	start = (size_t) (d->max_x * y1 + x1) * 2U;
	end = (size_t) (d->max_x * y2 + x2) * 2U;
	start &= ~1U;
	end |= 1U;
	if (end >= d->charcells_size)
		end = d->charcells_size - 1;

	base = ((size_t) (d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8) +
	    (size_t) d->crtc_reg[VGA_CRTC_START_ADDR_LOW]) * 2U;

	for (i = start; i <= end && i + base + 1 < d->charcells_size; i += 2) {
		unsigned char ch = d->charcells[i + base];
		unsigned char attr = d->charcells[i + base + 1];

		if (!d->palette_modified && d->charcells_drawn[i] == ch &&
		    d->charcells_drawn[i + 1] == attr)
			continue;

		d->charcells_drawn[i] = ch;
		d->charcells_drawn[i + 1] = attr;

		fg = attr & 15;
		bg = (attr >> 4) & 7;
		if (attr & 128) {
			int tmp = fg;
			fg = bg;
			bg = tmp;
		}

		x = ((int) (i / 2) % d->max_x) * font_width;
		y = ((int) (i / 2) / d->max_x) * font_size;

		for (line = 0; line < font_size; line++) {
			unsigned char rgb_line[3 * 8 * 8];
			int iy;

			for (subx = 0; subx < font_width; subx++) {
				int ix, color_index;

				if (d->use_palette_per_line) {
					int sline = d->pixel_repy * (line + y);
					if (sline < MAX_RETRACE_SCANLINES)
						pal = d->retrace_palette +
						    sline * 256 * 3;
					else
						pal = d->fb->rgb_palette;
				}

				if (d->font[ch * font_size + line] &
				    (128 >> subx))
					color_index = fg;
				else
					color_index = bg;

				for (ix = 0; ix < d->pixel_repx; ix++)
					memcpy(rgb_line + (subx * d->pixel_repx +
					    ix) * 3, &pal[color_index * 3], 3);
			}

			for (iy = 0; iy < d->pixel_repy; iy++) {
				uint32_t addr = (uint32_t) (d->fb_max_x *
				    (d->pixel_repy * (line + y) + iy) +
				    x * d->pixel_repx) * 3U;
				size_t wlen = (size_t) (3 * d->pixel_repx *
				    font_width);
				if (addr + wlen <= d->fb_size)
					dev_fb_access(machine->cpus[0],
					    machine->memory, addr, rgb_line,
					    wlen, MEM_WRITE, d->fb);
			}
		}
	}
}


static void s3_update_text_cursor(struct s3_aurora_data *d)
{
	int onoff = 1;
	int height;

	if (d->fb == NULL || d->fb->fb_window == NULL)
		return;
	if (d->cur_mode != MODE_CHARCELL)
		return;

	height = d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END] -
	    d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] + 1;
	if (d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] >
	    d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END]) {
		onoff = 0;
		height = 1;
	}
	if (d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] >= d->font_height)
		onoff = 0;

	dev_fb_setcursor(d->fb,
	    d->cursor_x * d->font_width * d->pixel_repx,
	    (d->cursor_y * d->font_height +
	    d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START]) * d->pixel_repy,
	    onoff, d->font_width * d->pixel_repx, height * d->pixel_repy);
}


DEVICE_TICK(s3_aurora)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (d->hend != d->helast || d->vend != d->velast) {
		if (d->hend >= 320 && d->hend <= 1600 &&
		    d->vend >= 200 && d->vend <= 1200) {
			d->helast = d->hend;
			d->velast = d->vend;
			d->max_x = d->helast;
			d->max_y = d->velast;
			d->fb_max_x = d->helast;
			d->fb_max_y = d->velast;
			dev_fb_resize(d->fb, d->helast, d->velast);
			d->fb_size = (uint32_t) (d->fb_max_x *
			    d->fb_max_y * 3);
			s3_update_graphics(cpu->machine, d, 0, 0,
			    d->helast - 1, d->velast - 1);
		}
	}

	s3_update_text_cursor(d);

	if (d->n_is1_reads > N_IS1_READ_THRESHOLD &&
	    d->retrace_palette != NULL) {
		d->use_palette_per_line = 1;
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		d->update_y1 = 0;
		d->update_y2 = d->max_y - 1;
		d->modified = 1;
	} else if (d->use_palette_per_line) {
		d->use_palette_per_line = 0;
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		d->update_y1 = 0;
		d->update_y2 = d->max_y - 1;
		d->modified = 1;
	}

	if (d->modified) {
		if (d->cur_mode == MODE_CHARCELL)
			s3_update_text(cpu->machine, d, d->update_x1,
			    d->update_y1, d->update_x2, d->update_y2);
		else
			s3_update_graphics(cpu->machine, d, d->update_x1,
			    d->update_y1, d->update_x2, d->update_y2);

		d->palette_modified = 0;
		d->modified = 0;
		d->update_x1 = 0;
		d->update_y1 = 0;
		d->update_x2 = d->fb_max_x - 1;
		d->update_y2 = d->fb_max_y - 1;
	}

	if (d->n_is1_reads > N_IS1_READ_THRESHOLD)
		d->n_is1_reads = 0;
}


/*
 *  S3 2D accelerator core (BitBLT, PatBLT, FillRect, LineDraw, PixTrans).
 */

static inline uint32_t pixtrans_lane_u32(uint32_t pixel_xfer,
	uint8_t bus_size, uint32_t lane)
{
	int bs = (bus_size >= 2) ? 2 : bus_size;
	uint32_t lanes = 1U << bs;
	lane &= (lanes - 1U);
	return (pixel_xfer >> (lane * 8U)) & 0xffU;
}


static inline uint32_t s3_color_mix(uint8_t mix_mode, uint32_t src,
	uint32_t dst)
{
	switch (mix_mode) {
	case 0x00: return ~dst;
	case 0x01: return 0;
	case 0x02: return ~0U;
	case 0x03: return dst;
	case 0x04: return ~src;
	case 0x05: return src ^ dst;
	case 0x06: return ~(src ^ dst);
	case 0x07: return src;
	case 0x08: return ~(src & dst);
	case 0x09: return (~src) | dst;
	case 0x0a: return src | (~dst);
	case 0x0b: return src | dst;
	case 0x0c: return src & dst;
	case 0x0d: return src & (~dst);
	case 0x0e: return (~src) & dst;
	case 0x0f: return ~(src | dst);
	default:   return src;
	}
}


static void s3_do_pixel(struct s3_aurora_data *d, bool use_fgmix)
{
	int logical_width = s3_logical_width(d);
	uint64_t source, target;
	int nowrite;
	uint16_t mix_reg;
	uint8_t sel, mix_mode;
	uint32_t src_dat = 0, dst_dat, pixel, wrt_mask;

	if (d->s3_pix_y < 0 || d->s3_pix_x < 0 ||
	    d->s3_src_y < 0 || d->s3_src_x < 0)
		return;

	source = ((uint64_t) d->s3_src_y * (uint64_t) logical_width +
	    (uint64_t) d->s3_src_x) % d->gfx_mem_size;
	target = ((uint64_t) d->s3_pix_y * (uint64_t) logical_width +
	    (uint64_t) d->s3_pix_x) % d->gfx_mem_size;

	nowrite = (d->s3_pix_y < (int) d->bee8_regs[1] ||
	    d->s3_pix_y > (int) d->bee8_regs[3] ||
	    d->s3_pix_x < (int) d->bee8_regs[2] ||
	    d->s3_pix_x > (int) d->bee8_regs[4]);

	mix_reg = (uint16_t) (use_fgmix ? d->s3_fg_color_mix :
	    d->s3_bg_color_mix);
	sel = (uint8_t) ((mix_reg >> 5) & 3);
	mix_mode = (uint8_t) (mix_reg & 0x0f);

	switch (sel) {
	case 0:
		src_dat = (uint32_t) d->s3_bg_color;
		break;
	case 1:
		src_dat = (uint32_t) d->s3_fg_color;
		break;
	case 2: {
		uint32_t lane = (uint32_t) ((d->s3_pix_x >= d->s3_curr_x) ?
		    (d->s3_pix_x - d->s3_curr_x) :
		    (d->s3_curr_x - d->s3_pix_x));
		src_dat = pixtrans_lane_u32(d->s3_pixel_xfer,
		    (uint8_t) d->s3_cmd_bus_size, lane);
		break;
	}
	case 3:
		src_dat = d->gfx_mem[source];
		break;
	}

	dst_dat = d->gfx_mem[target];

	if (d->bee8_regs[0xe] & 0x100) {
		int src_ne = d->bee8_regs[0xe] & 0x80;
		bool match = (src_dat == d->s3_color_compare);
		if (src_ne ? !match : match)
			nowrite = 1;
	}

	pixel = s3_color_mix(mix_mode, src_dat, dst_dat);
	wrt_mask = d->plane_write_mask;
	pixel = (pixel & wrt_mask) | (dst_dat & ~wrt_mask);

	if (!nowrite)
		d->gfx_mem[target] = (uint8_t) pixel;
}


static void s3_pixel_write(struct s3_aurora_data *d)
{
	int data_size = 8;
	uint32_t xfer;
	int logical_width = s3_logical_width(d);
	uint64_t source = 0;

	if (d->s3_src_y >= 0 && d->s3_src_x >= 0)
		source = ((uint64_t) d->s3_src_y * (uint64_t) logical_width +
		    (uint64_t) d->s3_src_x) % d->gfx_mem_size;

	switch (d->bee8_regs[0xa] & 0x00c0) {
	case 0x0000:
		s3_do_pixel(d, true);
		break;
	case 0x0040:
		break;
	case 0x0080:
		if (d->s3_cmd_bus_size == 0)
			data_size = 8;
		else if (d->s3_cmd_bus_size == 1)
			data_size = 16;
		else
			data_size = 32;

		xfer = d->s3_pixel_xfer;
		if (d->s3_cmd_swap && data_size != 8) {
			if (data_size == 16) {
				xfer = ((xfer & 0x00ffU) << 8) |
				    ((xfer & 0xff00U) >> 8);
			} else if (data_size == 32) {
				xfer = ((xfer & 0x000000ffU) << 24) |
				    ((xfer & 0x0000ff00U) << 8) |
				    ((xfer & 0x00ff0000U) >> 8) |
				    ((xfer & 0xff000000U) >> 24);
			}
		}

		if (d->s3_cmd_mx) {
			uint32_t bitpos = d->s3_bit_order ?
			    (uint32_t) d->s3_pixel_bit :
			    ((uint32_t) data_size - 1U) -
			    (uint32_t) d->s3_pixel_bit;
			uint32_t mask = 1U << (bitpos & 31U);
			s3_do_pixel(d, (xfer & mask) != 0);
		} else {
			s3_do_pixel(d, true);
		}

		d->s3_pixel_bit++;
		if (d->s3_pixel_bit >= data_size)
			d->s3_pixel_bit = 0;
		break;
	case 0x00c0: {
		uint32_t srcpix = d->gfx_mem[source];
		uint32_t readmask = d->plane_read_mask;
		s3_do_pixel(d, (srcpix & readmask) == readmask);
		break;
	}
	}
}


static void s3_bitblt(struct s3_aurora_data *d)
{
	int width = d->s3_rect_width;
	int rows = d->s3_rect_height;
	int y, x;

	d->s3_src_y = d->s3_curr_y;
	d->s3_pix_y = d->s3_dest_y;

	for (y = 0; y <= rows; y++) {
		d->s3_src_x = d->s3_curr_x;
		d->s3_pix_x = d->s3_dest_x;
		for (x = 0; x <= width; x++) {
			s3_pixel_write(d);
			d->s3_src_x += d->s3_h_dir;
			d->s3_pix_x += d->s3_h_dir;
		}
		d->s3_pixel_bit = 0;
		d->s3_src_y += d->s3_v_dir;
		d->s3_pix_y += d->s3_v_dir;
	}
}


static void s3_patblt(struct s3_aurora_data *d)
{
	int height = d->s3_rect_height;
	int width = d->s3_rect_width;
	int start_x = d->s3_curr_x;
	int start_y = d->s3_curr_y;
	int pattern_x = d->s3_dest_x & 7;
	int pattern_y = d->s3_dest_y & 7;
	int y, x;

	d->s3_pix_x = d->s3_dest_x;
	d->s3_pix_y = d->s3_dest_y;

	for (y = 0; y <= height; y++) {
		for (x = 0; x <= width; x++) {
			d->s3_src_x = start_x + pattern_x;
			d->s3_src_y = start_y + pattern_y;
			s3_pixel_write(d);
			d->s3_pix_x += d->s3_h_dir;
			pattern_x = (pattern_x + d->s3_h_dir) & 7;
		}
		d->s3_pixel_bit = 0;
		d->s3_pix_x = d->s3_dest_x;
		d->s3_pix_y += d->s3_v_dir;
		pattern_x = d->s3_dest_x & 7;
		pattern_y = (pattern_y + d->s3_v_dir) & 7;
	}

	d->s3_curr_x = start_x;
	d->s3_curr_y = start_y;
}


static void s3_fillrect(struct s3_aurora_data *d, uint16_t command)
{
	int height = d->s3_rect_height;
	int width = d->s3_rect_width;
	int y, x;

	if (!(command & 0x10))
		return;

	d->s3_src_x = d->s3_curr_x;
	d->s3_pix_x = d->s3_curr_x;
	d->s3_src_y = d->s3_curr_y;
	d->s3_pix_y = d->s3_curr_y;

	for (y = 0; y <= height; y++) {
		for (x = 0; x <= width; x++) {
			s3_pixel_write(d);
			d->s3_src_x += d->s3_h_dir;
			d->s3_pix_x += d->s3_h_dir;
		}
		d->s3_pixel_bit = 0;
		d->s3_src_y += d->s3_v_dir;
		d->s3_pix_y += d->s3_v_dir;
		d->s3_src_x = d->s3_curr_x;
		d->s3_pix_x = d->s3_curr_x;
	}

	d->s3_curr_x = d->s3_src_x;
	d->s3_curr_y = d->s3_src_y;
}


static void s3_linedraw(struct s3_aurora_data *d, uint16_t command)
{
	bool last_pxof = (command & 0x04) != 0;

	d->s3_src_x = d->s3_curr_x;
	d->s3_pix_x = d->s3_curr_x;
	d->s3_src_y = d->s3_curr_y;
	d->s3_pix_y = d->s3_curr_y;

	if (command & 0x0008) {
		int x;
		for (x = 0; x <= d->s3_rect_width; x++) {
			if (!(last_pxof && x == d->s3_rect_width))
				s3_pixel_write(d);
			switch ((command & 0x00e0) >> 5) {
			case 0: d->s3_src_x++; d->s3_pix_x++; break;
			case 1: d->s3_src_x++; d->s3_pix_x++;
				d->s3_src_y--; d->s3_pix_y--; break;
			case 2: d->s3_src_y--; d->s3_pix_y--; break;
			case 3: d->s3_src_y--; d->s3_pix_y--;
				d->s3_src_x--; d->s3_pix_x--; break;
			case 4: d->s3_src_x--; d->s3_pix_x--; break;
			case 5: d->s3_src_x--; d->s3_pix_x--;
				d->s3_src_y++; d->s3_pix_y++; break;
			case 6: d->s3_src_y++; d->s3_pix_y++; break;
			case 7: d->s3_src_y++; d->s3_pix_y++;
				d->s3_src_x++; d->s3_pix_x++; break;
			}
		}
	} else if (command & 0x0800) {
		int32_t x0 = (int16_t) d->s3_curr_x;
		int32_t y0 = (int16_t) d->s3_curr_y;
		int32_t x1 = (int16_t) d->s3_dest_x;
		int32_t y1 = (int16_t) d->s3_dest_y;
		int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
		int32_t dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
		int sx = (x1 >= x0) ? 1 : -1;
		int sy = (y1 >= y0) ? 1 : -1;
		bool steep = (dy > dx);
		int count = steep ? dy : dx;
		int err = steep ? (2 * dx - dy) : (2 * dy - dx);
		int i;

		for (i = 0; i <= count; i++) {
			d->s3_src_x = d->s3_pix_x = x0 & 0xfff;
			d->s3_src_y = d->s3_pix_y = y0 & 0xfff;
			if (!(last_pxof && i == count))
				s3_pixel_write(d);
			if (steep) {
				if (err >= 0) {
					x0 += sx;
					err -= 2 * dy;
				}
				err += 2 * dx;
				y0 += sy;
			} else {
				if (err >= 0) {
					y0 += sy;
					err -= 2 * dx;
				}
				err += 2 * dy;
				x0 += sx;
			}
		}
		d->s3_curr_x = x0 & 0xfff;
		d->s3_curr_y = y0 & 0xfff;
	} else {
		int16_t err = (int16_t) d->line_errorterm;
		int16_t axial_step = (int16_t) d->line_axial_step;
		int16_t diag_step = (int16_t) d->line_diagonal_step;
		int count = d->s3_rect_width;
		int sx = (command & 0x0020) ? 1 : -1;
		int sy = (command & 0x0080) ? 1 : -1;
		bool y_major = (command & 0x0040) != 0;
		int32_t cx = d->s3_curr_x;
		int32_t cy = d->s3_curr_y;
		int i;

		if (err & 0x2000)
			err = (int16_t) (err | (int16_t) 0xc000U);
		if (axial_step & 0x2000)
			axial_step = (int16_t) (axial_step | (int16_t) 0xc000U);
		if (diag_step & 0x2000)
			diag_step = (int16_t) (diag_step | (int16_t) 0xc000U);

		if (cx >= 0x800)
			cx = (int32_t) ((uint32_t) cx | ~0x7ffU);
		if (cy >= 0x800)
			cy = (int32_t) ((uint32_t) cy | ~0x7ffU);

		for (i = 0; i <= count; i++) {
			d->s3_src_x = d->s3_pix_x = cx & 0xfff;
			d->s3_src_y = d->s3_pix_y = cy & 0xfff;
			if (!(last_pxof && i == count))
				s3_pixel_write(d);
			if (err >= 0) {
				err = (int16_t) (err + diag_step);
				if (y_major)
					cx += sx;
				else
					cy += sy;
			} else {
				err = (int16_t) (err + axial_step);
			}
			if (y_major)
				cy += sy;
			else
				cx += sx;
		}
		d->s3_curr_x = cx & 0xfff;
		d->s3_curr_y = cy & 0xfff;
	}
}


static void s3_pixel_wait_draw(struct s3_aurora_data *d, bool across_plane,
	size_t len)
{
	int height = (d->s3_pix_y > d->s3_curr_y) ?
	    (d->s3_pix_y - d->s3_curr_y) : (d->s3_curr_y - d->s3_pix_y);
	int step = across_plane ? 1 : 8;
	int x, limit = (int) (len * 8U);

	if (height > d->s3_rect_height)
		return;

	for (x = 0; x < limit; x += step) {
		int width;
		s3_pixel_write(d);
		d->s3_src_x += d->s3_h_dir;
		d->s3_pix_x += d->s3_h_dir;

		width = (d->s3_pix_x > d->s3_curr_x) ?
		    (d->s3_pix_x - d->s3_curr_x) :
		    (d->s3_curr_x - d->s3_pix_x);
		if (width > d->s3_rect_width) {
			d->s3_src_x = d->s3_curr_x;
			d->s3_pix_x = d->s3_curr_x;
			d->s3_src_y += d->s3_v_dir;
			d->s3_pix_y += d->s3_v_dir;
			d->s3_pixel_bit = 0;
			return;
		}
	}
}


/*
 *  S3 Linear Framebuffer + MMIO Window (32 MB BAR0 and 64 KB legacy 0xa0000).
 */
DEVICE_ACCESS(s3_aurora_graphics)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;
	int x = 0, y = 0, x2 = 0, y2 = 0, modified = 0;
	int logical_width;
	size_t i;

	if (relative_addr >= 0x10a0000ULL)
		return 0;

	/*  MMIO enhanced registers at BAR0 + 0x1008000..0x100ffff:  */
	if (relative_addr >= 0x1008000ULL) {
		unsigned char data_copy[8];
		int res;

		if (len > sizeof(data_copy))
			return 0;

		if (d->window_mapped) {
			for (i = 0; i < len; i++)
				data_copy[len - i - 1] = data[i];
		} else {
			memcpy(data_copy, data, len);
		}

		res = memory_device_dispatch(cpu, mem,
		    d->isa_portbase + (relative_addr - 0x1000000ULL),
		    data_copy, len, writeflag);

		if (writeflag == MEM_READ) {
			if (d->window_mapped && relative_addr != 0x1009ae8ULL) {
				for (i = 0; i < len; i++)
					data[len - i - 1] = data_copy[i];
			} else {
				memcpy(data, data_copy, len);
			}
		}
		return res;
	}

	/*  MMIO Pixel Transfer window at BAR0 + 0x1000000..0x1007fff:  */
	if (relative_addr >= 0x1000000ULL) {
		size_t remain = len;
		unsigned char *p = data;
		while (remain > 0) {
			size_t chunk = remain < 2 ? remain : 2;
			if (!memory_device_dispatch(cpu, mem,
			    d->isa_portbase + 0xe2e8ULL, p, chunk, writeflag))
				return 0;
			p += chunk;
			remain -= chunk;
		}
		return 1;
	}

	logical_width = s3_logical_width(d);
	if (relative_addr + len > d->gfx_mem_size)
		return 1;

	if (d->cur_mode != MODE_GRAPHICS)
		return 1;

	switch (d->graphics_mode) {
	case GRAPHICS_MODE_8BIT:
		y = (int) (relative_addr / (uint64_t) logical_width);
		x = (int) (relative_addr % (uint64_t) logical_width);
		y2 = (int) ((relative_addr + len - 1) /
		    (uint64_t) logical_width);
		x2 = (int) ((relative_addr + len - 1) %
		    (uint64_t) logical_width);

		if (writeflag == MEM_WRITE) {
			memcpy(d->gfx_mem + relative_addr, data, len);
			if (d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_MODE] &&
			    ((relative_addr >> 10) ==
			    (d->s3_cursor_address >> 10)))
				s3_compose_gfx_cursor(d);
			modified = 1;
		} else {
			memcpy(data, d->gfx_mem + relative_addr, len);
		}
		break;

	case GRAPHICS_MODE_4BIT: {
		int j;
		y = (int) (relative_addr * 8 / (uint64_t) d->max_x);
		x = (int) (relative_addr * 8 % (uint64_t) d->max_x);
		y2 = (int) (((relative_addr + len) * 8 - 1) /
		    (uint64_t) d->max_x);
		x2 = (int) (((relative_addr + len) * 8 - 1) %
		    (uint64_t) d->max_x);

		if (writeflag == MEM_WRITE) {
			for (i = 0; i < len; i++) {
				for (j = 0; j < 8; j++) {
					int pixelmask = 1 << (7 - j);
					int b = data[i] & pixelmask;
					int m = d->sequencer_reg[
					    VGA_SEQ_MAP_MASK] & 0x0f;
					uint32_t addr = (uint32_t)
					    ((y * d->max_x + x +
					    (int) i * 8 + j) *
					    d->bits_per_pixel / 8);
					unsigned char byte;

					if (!(d->graphcontr_reg[
					    VGA_GRAPHCONTR_MASK] & pixelmask))
						continue;
					if (addr >= d->gfx_mem_size)
						continue;
					byte = d->gfx_mem[addr];
					if (b && (j & 1))
						byte = (unsigned char)
						    (byte | (m << 4));
					if (b && !(j & 1))
						byte = (unsigned char)
						    (byte | m);
					if (!b && (j & 1))
						byte = (unsigned char)
						    (byte & ~(m << 4));
					if (!b && !(j & 1))
						byte = (unsigned char)
						    (byte & ~m);
					d->gfx_mem[addr] = byte;
				}
			}
			modified = 1;
		} else {
			memset(data, 0, len);
		}
		break;
	}
	}

	if (modified) {
		d->modified = 1;
		if (x < d->update_x1)  d->update_x1 = x;
		if (x > d->update_x2)  d->update_x2 = x;
		if (y < d->update_y1)  d->update_y1 = y;
		if (y > d->update_y2)  d->update_y2 = y;
		if (x2 < d->update_x1) d->update_x1 = x2;
		if (x2 > d->update_x2) d->update_x2 = x2;
		if (y2 < d->update_y1) d->update_y1 = y2;
		if (y2 > d->update_y2) d->update_y2 = y2;
		if (y != y2) {
			d->update_x1 = 0;
			d->update_x2 = d->max_x - 1;
		}
	}

	return 1;
}


/*
 *  S3 2D enhanced register I/O handlers (42e8..e2e8, 8100..81ff, ff00..ff7f).
 */

DEVICE_ACCESS(s3_control)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag != MEM_WRITE) {
		uint16_t outval;
		d->odd_fifo = !d->odd_fifo;
		outval = d->odd_fifo ? 0 : (d->fifo_in_progress ? 0x08 : 0x04);
		d->fifo_in_progress = 0;
		if (len == 1)
			outval = (uint16_t) (outval >> (relative_addr * 8));
		memory_writemax64(cpu, data, len, outval);
	} else {
		uint16_t written = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
		d->s3_cmd_mx = (written & 2) != 0;
		d->s3_cmd_pxtrans = (written & 0x100) != 0;
		d->s3_pix_x = d->s3_curr_x;
		d->s3_pix_y = d->s3_curr_y;
		d->s3_v_dir = (written & (1 << 7)) ? 1 : -1;
		d->s3_h_dir = (written & (1 << 5)) ? 1 : -1;
		d->s3_y_major = (written & (1 << 6)) != 0;
		d->s3_last_pof = (written & (1 << 2)) != 0;
		d->s3_bit_order = (written & (1 << 3)) != 0;
		d->s3_cmd_swap = (written >> 12) & 1;
		d->s3_no_draw = (written & (1 << 4)) == 0;
		d->s3_current_command = written >> 13;

		d->fifo_in_progress = 1;
		d->s3_pixel_bit = 0;
		if (d->s3_no_draw) {
			d->s3_curr_x = d->s3_dest_x;
			d->s3_curr_y = d->s3_dest_y;
		} else {
			switch (d->s3_current_command) {
			case 0:
				break;
			case 1:
				if (!(written & 0x100))
					s3_linedraw(d, written & 0x1fff);
				break;
			case 2:
				if (!(written & 0x100))
					s3_fillrect(d, written & 0x1fff);
				break;
			case 6:
				s3_bitblt(d);
				break;
			case 7:
				s3_patblt(d);
				break;
			default:
				break;
			}
		}
	}

	d->modified = 1;
	return 1;
}


DEVICE_ACCESS(s3_curx)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_curr_x = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len)) & 0x7ff;
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_curr_x);
	return 1;
}


DEVICE_ACCESS(s3_cury)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_curr_y = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len)) & 0x7ff;
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_curr_y);
	return 1;
}


DEVICE_ACCESS(s3_bg_color)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_bg_color = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_bg_color);
	return 1;
}


DEVICE_ACCESS(s3_fg_color)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_fg_color = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_fg_color);
	return 1;
}


DEVICE_ACCESS(s3_fg_color_mix)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_fg_color_mix = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_fg_color_mix);
	return 1;
}


DEVICE_ACCESS(s3_bg_color_mix)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_bg_color_mix = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	else
		memory_writemax64(cpu, data, len, (uint64_t) d->s3_bg_color_mix);
	return 1;
}


DEVICE_ACCESS(s3_destx)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE) {
		uint16_t v = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
		d->line_diagonal_step = v & 0x3fff;
		d->s3_dest_x = v & 0x0fff;
	}
	return 1;
}


DEVICE_ACCESS(s3_desty)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE) {
		uint16_t v = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
		d->line_axial_step = v & 0x3fff;
		d->s3_dest_y = v & 0x0fff;
	}
	return 1;
}


DEVICE_ACCESS(s3_major_axis_len)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_rect_width = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	return 1;
}


DEVICE_ACCESS(s3_color_compare)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->s3_color_compare = s3_get_le32(d->window_mapped,
		    memory_readmax64(cpu, data, len));
	return 1;
}


DEVICE_ACCESS(s3_pio_cmd)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE) {
		uint16_t written = s3_get_le16(d->window_mapped,
		    memory_readmax64(cpu, data, len));
		int write_index = written >> 12;
		d->bee8_regs[write_index] = written & 0x0fff;
		if (write_index == 0)
			d->s3_rect_height = d->bee8_regs[0] & 0x0fff;
	}
	return 1;
}


DEVICE_ACCESS(s3_pix_transfer)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		d->s3_pixel_xfer = s3_get_le_swap(!d->s3_cmd_swap, idata, len);
		d->s3_cmd_bus_size = (len > 0) ? (int) (len - 1) : 0;
		s3_pixel_wait_draw(d, d->s3_cmd_mx != 0, len);
	}

	d->modified = 1;
	return 1;
}


DEVICE_ACCESS(s3_42e8)
{
	(void) extra;
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


DEVICE_ACCESS(s3_4ae8)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->adv_fun_4ae8 = (uint32_t) memory_readmax64(cpu, data, len);
	else
		memory_writemax64(cpu, data, len, d->adv_fun_4ae8);
	return 1;
}


DEVICE_ACCESS(s3_92e8)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->line_errorterm = (uint16_t) memory_readmax64(cpu, data, len);
	else
		memory_writemax64(cpu, data, len, d->line_errorterm);
	return 1;
}


DEVICE_ACCESS(s3_9ee8)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->short_stroke_transfer =
		    (uint32_t) memory_readmax64(cpu, data, len);
	else
		memory_writemax64(cpu, data, len, d->short_stroke_transfer);
	return 1;
}


DEVICE_ACCESS(s3_aae8)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->plane_write_mask =
		    (uint32_t) memory_readmax64(cpu, data, len);
	else
		memory_writemax64(cpu, data, len, d->plane_write_mask);
	return 1;
}


DEVICE_ACCESS(s3_aee8)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;

	if (writeflag == MEM_WRITE)
		d->plane_read_mask =
		    (uint32_t) memory_readmax64(cpu, data, len);
	else
		memory_writemax64(cpu, data, len, d->plane_read_mask);
	return 1;
}


DEVICE_ACCESS(s3_8100_range)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;
	static const int register_map[][3] = {
		{ 0x00, 0x82e8, -1 }, { 0x02, 0x86e8, -1 },
		{ 0x08, 0x8ae8, -1 }, { 0x0a, 0x8ee8, -1 },
		{ 0x10, 0x92e8, -1 }, { 0x18, 0x9ae8, -1 },
		{ 0x1c, 0x9ee8, -1 }, { 0x20, 0xa2e8, -1 },
		{ 0x24, 0xa6e8, -1 }, { 0x28, 0xaae8, -1 },
		{ 0x2c, 0xaee8, -1 }, { 0x30, 0xb2e8, -1 },
		{ 0x34, 0xb6e8, -1 }, { 0x36, 0xbae8, -1 },
		{ 0x38, 0xbee8,  1 }, { 0x3a, 0xbee8,  2 },
		{ 0x3c, 0xbee8,  3 }, { 0x3e, 0xbee8,  4 },
		{ 0x40, 0xbee8, 0xa }, { 0x42, 0xbee8, 0xd },
		{ 0x44, 0xbee8, 0xe }, { 0x46, 0xbee8, 0xf },
		{ 0x48, 0xbee8,  0 }, { 0x4a, 0x96e8, -1 },
		{ 0, 0, 0 }
	};
	int i;

	if (writeflag == MEM_WRITE) {
		size_t remain = len;
		unsigned char *dselect = (len >= 2) ? (data + len - 2) : data;
		bool found = false;

		while (remain > 0) {
			size_t amount = remain < 2 ? remain : 2;
			for (i = 0; register_map[i][1] != 0; i++) {
				if (relative_addr != (uint64_t) register_map[i][0])
					continue;
				found = true;
				if (register_map[i][2] != -1) {
					d->bee8_regs[0xf] =
					    (uint16_t) register_map[i][2];
					d->bee8_regs[0x1] = 0;
					d->bee8_regs[0x2] = 0;
					d->bee8_regs[0x3] = 0xfff;
					d->bee8_regs[0x4] = 0xfff;
				}
				memory_device_dispatch(cpu, mem,
				    d->isa_portbase +
				    (uint64_t) register_map[i][1],
				    dselect, amount, MEM_WRITE);
				break;
			}
			relative_addr += 2;
			if (dselect >= data + 2)
				dselect -= 2;
			remain -= amount;
		}
		if (!found) {
			memory_device_dispatch(cpu, mem,
			    d->isa_portbase + 0xe2e8ULL, data, len, MEM_WRITE);
		}
	} else {
		memset(data, 0, len);
		for (i = 0; register_map[i][1] != 0; i++) {
			if ((relative_addr ^ 2ULL) ==
			    (uint64_t) register_map[i][0]) {
				if (register_map[i][2] != -1)
					d->bee8_regs[0xf] =
					    (uint16_t) register_map[i][2];
				memory_device_dispatch(cpu, mem,
				    d->isa_portbase +
				    (uint64_t) register_map[i][1],
				    data, len < 2 ? len : 2, MEM_READ);
				break;
			}
		}
	}

	return 1;
}


DEVICE_ACCESS(s3_ff00_range)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;
	uint64_t off = relative_addr & 0xffULL;

	if (off + len > sizeof(d->reg_ff00_data))
		return 1;

	if (writeflag == MEM_WRITE)
		memcpy(&d->reg_ff00_data[off], data, len);
	else
		memcpy(data, &d->reg_ff00_data[off], len);
	return 1;
}


/*
 *  VGA CRTC / Sequencer / Attribute / DAC control registers (0x3c0..0x3df).
 */
static void s3_crtc_reg_write(struct s3_aurora_data *d, int regnr, int idata)
{
	switch (regnr) {
	case VGA_CRTC_CURSOR_SCANLINE_START:
	case VGA_CRTC_CURSOR_SCANLINE_END:
		break;

	case VGA_CRTC_START_ADDR_HIGH:
	case VGA_CRTC_START_ADDR_LOW:
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		d->update_y1 = 0;
		d->update_y2 = d->max_y - 1;
		d->modified = 1;
		s3_recalc_cursor_position(d);
		break;

	case VGA_CRTC_CURSOR_LOCATION_HIGH:
	case VGA_CRTC_CURSOR_LOCATION_LOW:
		s3_recalc_cursor_position(d);
		break;

	case VGA_CRTC_VERTICAL_DISPLAY_END:
	case VGA_CRTC_OVERFLOW_REGISTER: {
		uint16_t vh = (uint16_t)
		    (((d->crtc_reg[VGA_CRTC_OVERFLOW_REGISTER] >> 5) & 2) |
		    ((d->crtc_reg[VGA_CRTC_OVERFLOW_REGISTER] >> 1) & 1));
		uint16_t vl = d->crtc_reg[VGA_CRTC_VERTICAL_DISPLAY_END];
		d->vend = (uint16_t) (((vh << 8) | vl) + 1);
		break;
	}

	case VGA_CRTC_HORIZONTAL_DISPLAY_END:
	case VGA_CRTC_EXTENDED_HORIZONTAL_OVERFLOW: {
		uint16_t hh = (uint16_t)
		    ((d->crtc_reg[VGA_CRTC_EXTENDED_HORIZONTAL_OVERFLOW] >> 1) &
		    1);
		uint16_t hl = d->crtc_reg[VGA_CRTC_HORIZONTAL_DISPLAY_END];
		d->hend = (uint16_t) ((((hh << 8) | hl) + 1) * 8);
		break;
	}

	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_FG_COLOR_STACK:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_BG_COLOR_STACK: {
		int fg = !(regnr & 1);
		int shift = 8 * (int) d->s3_color_stack;
		uint32_t mask = 0xffU << shift;
		uint32_t val = d->crtc_reg[regnr];
		if (val == 1)
			val = 0xff;
		d->cursor_palette[fg] = (d->cursor_palette[fg] & ~mask) |
		    (val << shift);
		d->cursor_palette[fg + 2] = d->cursor_palette[fg];
		d->s3_color_stack = (uint8_t) ((d->s3_color_stack + 1) % 3);
		s3_compose_gfx_cursor(d);
		break;
	}

	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_START_ADDRESS_HIGH:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_START_ADDRESS_LOW: {
		uint32_t new_addr = (uint32_t)
		    (((d->crtc_reg[
		    VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_START_ADDRESS_HIGH] & 15)
		    << 8) |
		    d->crtc_reg[
		    VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_START_ADDRESS_LOW]) << 10;
		if (d->s3_cursor_address != new_addr) {
			d->s3_cursor_address = new_addr;
			s3_compose_gfx_cursor(d);
		}
		break;
	}

	case VGA_CRTC_EXTENDED_RAMDAC_CONTROL:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_PATTERN_START_X:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_PATTERN_START_Y:
		d->cursor_hot_x =
		    d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_PATTERN_START_X];
		d->cursor_hot_y =
		    d->crtc_reg[VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_PATTERN_START_Y];
		s3_compose_gfx_cursor(d);
		break;

	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_MODE:
		if ((d->crtc_reg[regnr] & 1) != (d->cursor_on & 1))
			s3_compose_gfx_cursor(d);
		break;

	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_X_LOW:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_X_HIGH:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_Y_LOW:
	case VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_ORIGIN_Y_HIGH:
		s3_update_gfx_cursor(d);
		break;

	case 0x58:
		d->window_mapped = (idata & 1) != 0;
		break;

	case 0x59: {
		uint32_t new_bar0 = (d->bar0 & 0x00ffffffU) |
		    ((uint32_t) (idata & 0xff) << 24);
		dev_s3_aurora_set_bar0(d, new_bar0);
		break;
	}

	case 0x5a: {
		uint32_t new_bar0 = (d->bar0 & 0xff00ffffU) |
		    ((uint32_t) (idata & 0xff) << 16);
		dev_s3_aurora_set_bar0(d, new_bar0);
		break;
	}

	default:
		break;
	}
}


DEVICE_ACCESS(s3_aurora_ctrl)
{
	struct s3_aurora_data *d = (struct s3_aurora_data *) extra;
	size_t i;

	for (i = 0; i < len; i++) {
		uint64_t idata = data[i];
		uint64_t odata = 0;

		switch (relative_addr) {
		case VGA_ATTRIBUTE_ADDR:
			if (d->attribute_state == 0) {
				if (writeflag == MEM_READ)
					odata = d->attribute_reg_select;
				else {
					d->attribute_reg_select =
					    (unsigned char) (idata & 0x1f);
					d->attribute_state = 1;
				}
			} else {
				d->attribute_state = 0;
				d->attribute_reg[d->attribute_reg_select] =
				    (unsigned char) idata;
			}
			break;

		case VGA_ATTRIBUTE_DATA_READ:
			if (writeflag == MEM_READ && d->attribute_state != 0)
				odata =
				    d->attribute_reg[d->attribute_reg_select];
			break;

		case VGA_MISC_OUTPUT_W:
			if (writeflag == MEM_WRITE)
				d->misc_output_reg = (unsigned char) idata;
			else
				odata = 0x00;
			break;

		case VGA_SEQUENCER_ADDR:
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg_select;
			else
				d->sequencer_reg_select = (unsigned char) idata;
			break;

		case VGA_SEQUENCER_DATA:
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg[d->sequencer_reg_select];
			else
				d->sequencer_reg[d->sequencer_reg_select] =
				    (unsigned char) idata;
			break;

		case VGA_DAC_ADDR_READ:
			if (writeflag == MEM_WRITE) {
				d->palette_read_index = (unsigned char) idata;
				d->palette_read_subindex = 0;
			}
			break;

		case VGA_DAC_ADDR_WRITE:
			if (writeflag == MEM_WRITE) {
				d->palette_write_index = (unsigned char) idata;
				d->palette_write_subindex = 0;
				d->palette_read_index = (unsigned char) idata;
				d->palette_read_subindex = 0;
			} else {
				odata = d->palette_write_index;
			}
			break;

		case VGA_DAC_DATA:
			if (writeflag == MEM_WRITE) {
				unsigned char new_c =
				    (unsigned char) ((idata & 63) << 2);
				int idx = d->palette_write_index * 3 +
				    d->palette_write_subindex;
				if (d->fb->rgb_palette[idx] != new_c) {
					d->fb->rgb_palette[idx] = new_c;
					d->modified = 1;
					d->palette_modified = 1;
					d->update_x1 = d->update_y1 = 0;
					d->update_x2 = d->max_x - 1;
					d->update_y2 = d->max_y - 1;
				}
				d->palette_write_subindex++;
				if (d->palette_write_subindex == 3) {
					d->palette_write_index++;
					d->palette_write_subindex = 0;
				}
			} else {
				int idx = d->palette_read_index * 3 +
				    d->palette_read_subindex;
				odata = (d->fb->rgb_palette[idx] >> 2) & 63;
				d->palette_read_subindex++;
				if (d->palette_read_subindex == 3) {
					d->palette_read_index++;
					d->palette_read_subindex = 0;
				}
			}
			break;

		case VGA_MISC_OUTPUT_R:
			odata = d->misc_output_reg;
			break;

		case VGA_GRAPHCONTR_ADDR:
			if (writeflag == MEM_READ)
				odata = d->graphcontr_reg_select;
			else
				d->graphcontr_reg_select =
				    (unsigned char) idata;
			break;

		case VGA_GRAPHCONTR_DATA:
			if (writeflag == MEM_READ)
				odata =
				    d->graphcontr_reg[d->graphcontr_reg_select];
			else
				d->graphcontr_reg[d->graphcontr_reg_select] =
				    (unsigned char) idata;
			break;

		case VGA_CRTC_ADDR:
			if (writeflag == MEM_READ)
				odata = d->crtc_reg_select;
			else
				d->crtc_reg_select = (unsigned char) idata;
			break;

		case VGA_CRTC_DATA:
			if (writeflag == MEM_READ) {
				odata = d->crtc_reg[d->crtc_reg_select];
			} else {
				if (d->crtc_reg_select != 0x30)
					d->crtc_reg[d->crtc_reg_select] =
					    (unsigned char) idata;
				if (d->crtc_reg_select ==
				    VGA_CRTC_HARDWARE_GRAPHICS_CURSOR_MODE)
					d->s3_color_stack = 0;
				s3_crtc_reg_write(d, d->crtc_reg_select,
				    (int) idata);
			}
			break;

		case VGA_INPUT_STATUS_1:
		case VGA_INPUT_STATUS_1 + 1:
			/*
			 *  AIX 4.1.5's X server polls VRETRACE using a 16-bit
			 *  big-endian lhz at 0x3da and tests bit 3 of the low
			 *  byte (0x3db), so mirror 0x3da at 0x3db.
			 */
			d->attribute_state = 0;
			odata = 0;
			d->n_is1_reads++;
			d->current_retrace_line =
			    (d->current_retrace_line + 1) %
			    (MAX_RETRACE_SCANLINES * 8);
			if (d->current_retrace_line < 20 * 8)
				odata |= VGA_IS1_DISPLAY_VRETRACE;
			else if ((d->current_retrace_line & 7) == 0)
				odata = VGA_IS1_DISPLAY_VRETRACE |
				    VGA_IS1_DISPLAY_DISPLAY_DISABLE;
			break;
		}

		if (writeflag == MEM_READ)
			data[i] = (unsigned char) odata;
		relative_addr++;
	}

	return 1;
}


static void s3_unmap_bar0(struct s3_aurora_data *d)
{
	int i;

	if (!d->bar0_mapped)
		return;

	for (i = 0; i < d->mem->n_mmapped_devices; i++) {
		if (d->mem->devices[i].baseaddr == d->mapped_bar0_addr &&
		    d->mem->devices[i].extra == d &&
		    d->mem->devices[i].f == dev_s3_aurora_graphics_access) {
			memory_device_remove(d->mem, i);
			break;
		}
	}
	d->bar0_mapped = 0;
}


void dev_s3_aurora_set_bar0(struct s3_aurora_data *d, uint32_t bar0)
{
	uint32_t aligned = bar0 & 0xfc000000U;
	uint64_t new_addr = d->pci_mem_offset + aligned;

	if (d == NULL)
		return;

	d->bar0 = aligned;
	if (d->pci_cfg_mem != NULL) {
		d->pci_cfg_mem[0x10] = (uint8_t) (aligned & 0xffU);
		d->pci_cfg_mem[0x11] = (uint8_t) ((aligned >> 8) & 0xffU);
		d->pci_cfg_mem[0x12] = (uint8_t) ((aligned >> 16) & 0xffU);
		d->pci_cfg_mem[0x13] = (uint8_t) ((aligned >> 24) & 0xffU);
	}

	if (d->bar0_mapped && d->mapped_bar0_addr == new_addr)
		return;

	s3_unmap_bar0(d);

	/*  Avoid overlapping the legacy 0xa0000 VGA window if BAR0 == 0:  */
	if (aligned == 0)
		return;

	memory_device_register(d->mem, "s3_aurora_bar0", new_addr,
	    S3_BAR0_WINDOW, dev_s3_aurora_graphics_access, d,
	    DM_DEFAULT | DM_READS_HAVE_NO_SIDE_EFFECTS, NULL);
	d->mapped_bar0_addr = new_addr;
	d->bar0_mapped = 1;
}


struct s3_aurora_data *dev_s3_aurora_init(struct machine *machine,
	struct memory *mem, uint64_t isa_portbase, uint64_t pci_mem_offset,
	uint32_t bar0_initial, unsigned char *pci_cfg_mem, const char *name)
{
	struct s3_aurora_data *d;
	size_t i;

	(void) name;

	CHECK_ALLOCATION(d = (struct s3_aurora_data *) malloc(sizeof(*d)));
	memset(d, 0, sizeof(*d));

	d->machine = machine;
	d->mem = mem;
	d->pci_cfg_mem = pci_cfg_mem;
	d->isa_portbase = isa_portbase;
	d->pci_mem_offset = pci_mem_offset;

	d->console_handle = console_start_slave(machine, "vga",
	    CONSOLE_OUTPUT_ONLY);

	d->cur_mode = MODE_GRAPHICS;
	d->max_x = d->hend = d->helast =
	    (machine->machine_subtype == MACHINE_PREP_IBM860) ? 1024 : 800;
	d->max_y = d->vend = d->velast =
	    (machine->machine_subtype == MACHINE_PREP_IBM860) ? 768 : 600;
	d->graphics_mode = GRAPHICS_MODE_8BIT;
	d->bits_per_pixel = 8;
	d->pixel_repx = d->pixel_repy = 1;
	d->font = font8x16;
	d->font_width = 8;
	d->font_height = 16;

	d->charcells_size = 0x8000;
	CHECK_ALLOCATION(d->charcells =
	    (unsigned char *) malloc(d->charcells_size));
	CHECK_ALLOCATION(d->charcells_outputed =
	    (unsigned char *) calloc(1, d->charcells_size));
	CHECK_ALLOCATION(d->charcells_drawn =
	    (unsigned char *) calloc(1, d->charcells_size));
	for (i = 0; i < d->charcells_size; i += 2) {
		d->charcells[i] = ' ';
		d->charcells[i + 1] = 0x07;
		d->charcells_drawn[i] = ' ';
		d->charcells_drawn[i + 1] = 0x07;
	}

	d->gfx_mem_size = S3_VRAM_SIZE;
	CHECK_ALLOCATION(d->gfx_mem =
	    (unsigned char *) calloc(1, d->gfx_mem_size));

	d->fb_max_x = d->max_x;
	d->fb_max_y = d->max_y;
	d->fb = dev_fb_init(machine, mem, S3_FB_ADDR, VFB_GENERIC,
	    d->fb_max_x, d->fb_max_y, d->fb_max_x, d->fb_max_y, 24,
	    "S3 Aurora64V+");
	d->fb_size = (uint32_t) (d->fb_max_x * d->fb_max_y * 3);

	/*  Legacy VGA 0xa0000 memory window:  */
	memory_device_register(mem, "s3_aurora_vga_mem",
	    pci_mem_offset + S3_LEGACY_VGA_OFFSET, S3_LEGACY_VGA_SIZE,
	    dev_s3_aurora_graphics_access, d,
	    DM_DEFAULT | DM_READS_HAVE_NO_SIDE_EFFECTS, NULL);

	/*  Linear BAR0 framebuffer + MMIO window:  */
	dev_s3_aurora_set_bar0(d, bar0_initial);

	/*  VGA control ports (0x3c0..0x3df) and S3 enhanced 2D ports:  */
	memory_device_register(mem, "s3_aurora_ctrl",
	    isa_portbase + 0x3c0ULL, 32, dev_s3_aurora_ctrl_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_42e8",
	    isa_portbase + 0x42e8ULL, 4, dev_s3_42e8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_4ae8",
	    isa_portbase + 0x4ae8ULL, 4, dev_s3_4ae8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_8100",
	    isa_portbase + 0x8100ULL, 0x100, dev_s3_8100_range_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_cury",
	    isa_portbase + 0x82e8ULL, 4, dev_s3_cury_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_curx",
	    isa_portbase + 0x86e8ULL, 4, dev_s3_curx_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_desty",
	    isa_portbase + 0x8ae8ULL, 4, dev_s3_desty_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_destx",
	    isa_portbase + 0x8ee8ULL, 4, dev_s3_destx_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_92e8",
	    isa_portbase + 0x92e8ULL, 4, dev_s3_92e8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_major_axis_len",
	    isa_portbase + 0x96e8ULL, 4, dev_s3_major_axis_len_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_control",
	    isa_portbase + 0x9ae8ULL, 4, dev_s3_control_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_9ee8",
	    isa_portbase + 0x9ee8ULL, 4, dev_s3_9ee8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_bg_color",
	    isa_portbase + 0xa2e8ULL, 4, dev_s3_bg_color_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_fg_color",
	    isa_portbase + 0xa6e8ULL, 4, dev_s3_fg_color_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_aae8",
	    isa_portbase + 0xaae8ULL, 4, dev_s3_aae8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_aee8",
	    isa_portbase + 0xaee8ULL, 4, dev_s3_aee8_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_color_compare",
	    isa_portbase + 0xb2e8ULL, 4, dev_s3_color_compare_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_bg_color_mix",
	    isa_portbase + 0xb6e8ULL, 4, dev_s3_bg_color_mix_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_fg_color_mix",
	    isa_portbase + 0xbae8ULL, 4, dev_s3_fg_color_mix_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_pio_cmd",
	    isa_portbase + 0xbee8ULL, 4, dev_s3_pio_cmd_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_pix_transfer",
	    isa_portbase + 0xe2e8ULL, 4, dev_s3_pix_transfer_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "s3_ff00",
	    isa_portbase + 0xff00ULL, 0x80, dev_s3_ff00_range_access, d,
	    DM_DEFAULT, NULL);

	d->plane_write_mask = 0xffffffffU;
	d->plane_read_mask = 0xffffffffU;
	d->bee8_regs[1] = 0;
	d->bee8_regs[2] = 0;
	d->bee8_regs[3] = 0xfff;
	d->bee8_regs[4] = 0xfff;

	d->update_x1 = 0;
	d->update_y1 = 0;
	d->update_x2 = d->max_x - 1;
	d->update_y2 = d->max_y - 1;
	d->modified = 1;

	s3_reset_palette(d, 0);
	s3_register_reset(d);

	machine_add_tickfunction(machine, dev_s3_aurora_tick, d, S3_TICK_SHIFT);

	return d;
}
