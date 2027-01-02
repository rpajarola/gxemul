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
 *  COMMENT: VGA framebuffer device (charcell and graphics modes)
 *
 *  It should work with 80x25 and 40x25 text modes, and with a few graphics
 *  modes as long as no fancy VGA features are used.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "devices.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "../include/vga.h"

/*  These are generated from binary font files:  */
#include "fonts/font8x8.c"
#include "fonts/font8x10.c"
#include "fonts/font8x16.c"


/*  For videomem -> framebuffer updates:  */
#define	VGA_TICK_SHIFT		18

#define	MAX_RETRACE_SCANLINES	420
#define	N_IS1_READ_THRESHOLD	50

#define	GFX_ADDR_WINDOW		0x18000
#define	GFX_MEM_SIZE		(4 * 65536)	/*  4 planes  */

#define	VGA_FB_ADDR	0x1c00000000ULL

/*  Attribute controller and CRTC registers, besides those in vga.h:  */
#define	VGA_ATTR_MODE		0x10
#define	VGA_ATTR_COLOR_SELECT	0x14
#define	VGA_CRTC_MAX_SCAN_LINE	0x09
#define	VGA_CRTC_OFFSET		0x13

#define	MODE_CHARCELL		1
#define	MODE_GRAPHICS		2

#define	GRAPHICS_MODE_8BIT	1
#define	GRAPHICS_MODE_4BIT	2

struct vga_data {
	int		subsys;
	uint64_t	videomem_base;
	uint64_t	control_base;

	struct vfb_data *fb;
	uint32_t	fb_size;

	int		fb_max_x;		/*  pixels  */
	int		fb_max_y;		/*  pixels  */
	int		max_x;			/*  charcells or pixels  */
	int		max_y;			/*  charcells or pixels  */

	/*  Selects charcell mode or graphics mode:  */
	int		cur_mode;
	bool		mode_from_registers;	/*  see vga_update_mode()  */
	int		text_max_x, text_max_y;	/*  of the last text mode  */
	int		text_repx, text_repy;

	/*  Common for text and graphics modes:  */
	int		pixel_repx, pixel_repy;

	/*  Textmode:  */
	int		font_width;
	int		font_height;
	unsigned char	*font;
	size_t		charcells_size;
	unsigned char	*charcells;		/*  2 bytes per char  */
	unsigned char	*charcells_outputed;	/*  text  */
	unsigned char	*charcells_drawn;	/*  framebuffer  */

	/*  Graphics:  */
	int		graphics_mode;
	int		bits_per_pixel;
	unsigned char	*gfx_mem;
	uint32_t	gfx_mem_size;
	uint32_t	latches;		/*  8 pixels, 4 planes  */
	int		pitch;			/*  pixels from line to line  */

	/*  Registers:  */
	int		attribute_state;	/*  0 or 1  */
	unsigned char	attribute_reg_select;
	unsigned char	attribute_reg[256];

	unsigned char	misc_output_reg;

	unsigned char	sequencer_reg_select;
	unsigned char	sequencer_reg[256];

	unsigned char	graphcontr_reg_select;
	unsigned char	graphcontr_reg[256];

	unsigned char	crtc_reg_select;
	unsigned char	crtc_reg[256];

	unsigned char	palette_read_index;
	char		palette_read_subindex;
	unsigned char	palette_write_index;
	char		palette_write_subindex;

	int		current_retrace_line;
	int		input_status_1;

	/*  Palette per scanline during retrace:  */
	unsigned char	*retrace_palette;
	int		use_palette_per_line;
	int64_t		n_is1_reads;

	/*  Misc.:  */
	int		console_handle;

	int		cursor_x;
	int		cursor_y;

	int		modified;
	int		palette_modified;
	int		update_x1;
	int		update_y1;
	int		update_x2;
	int		update_y2;
};


/*
 *  recalc_cursor_position():
 *
 *  Should be called whenever the cursor location _or_ the display
 *  base has been changed.
 */
static void recalc_cursor_position(struct vga_data *d)
{
	int base = (d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8)
	    + d->crtc_reg[VGA_CRTC_START_ADDR_LOW];
	int ofs = d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_HIGH] * 256 +
	    d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_LOW];
	ofs -= base;
	d->cursor_x = ofs % d->max_x;
	d->cursor_y = ofs / d->max_x;
}


/*
 *  redraw_all():
 *
 *  Makes the next tick draw the whole screen.
 */
static void redraw_all(struct vga_data *d)
{
	d->update_x1 = 0;
	d->update_x2 = d->max_x - 1;
	d->update_y1 = 0;
	d->update_y2 = d->max_y - 1;
	d->modified = 1;
}


/*
 *  register_reset():
 *
 *  Resets many registers to sane values.
 */
static void register_reset(struct vga_data *d)
{
	/*  Home cursor and start at the top:  */
	d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_HIGH] =
	    d->crtc_reg[VGA_CRTC_CURSOR_LOCATION_LOW] = 0;
	d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] =
	    d->crtc_reg[VGA_CRTC_START_ADDR_LOW] = 0;

	recalc_cursor_position(d);

	/*  Reset cursor scanline stuff:  */
	d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] = d->font_height - 2;
	d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END] = d->font_height - 1;

	d->sequencer_reg[VGA_SEQ_MAP_MASK] = 0x0f;
	memset(d->graphcontr_reg, 0, VGA_GRAPHCONTR_MASK);
	d->graphcontr_reg[VGA_GRAPHCONTR_COLORDONTCARE] = 0x0f;
	d->graphcontr_reg[VGA_GRAPHCONTR_MASK] = 0xff;

	d->misc_output_reg = VGA_MISC_OUTPUT_IOAS;
	d->n_is1_reads = 0;
}


static void c_putstr(struct vga_data *d, const char *s)
{
	while (*s)
		console_putchar(d->console_handle, *s++);
}


/*
 *  reset_palette():
 */
static void reset_palette(struct vga_data *d, int grayscale)
{
	int i, r, g, b;

	/*  TODO: default values for entry 16..255?  */
	for (i=16; i<256; i++)
		d->fb->rgb_palette[i*3 + 0] = d->fb->rgb_palette[i*3 + 1] =
		    d->fb->rgb_palette[i*3 + 2] = (i & 15) * 4;
	d->palette_modified = 1;
	i = 0;

	if (grayscale) {
		for (r=0; r<2; r++)
		    for (g=0; g<2; g++)
			for (b=0; b<2; b++) {
				d->fb->rgb_palette[i + 0] =
				    d->fb->rgb_palette[i + 1] =
				    d->fb->rgb_palette[i + 2] =
				    (r+g+b) * 0xaa / 3;
				d->fb->rgb_palette[i + 8*3 + 0] =
				    d->fb->rgb_palette[i + 8*3 + 1] =
				    d->fb->rgb_palette[i + 8*3 + 2] =
				    (r+g+b) * 0xaa / 3 + 0x55;
				i+=3;
			}
		return;
	}

	for (r=0; r<2; r++)
		for (g=0; g<2; g++)
			for (b=0; b<2; b++) {
				d->fb->rgb_palette[i + 0] = r * 0xaa;
				d->fb->rgb_palette[i + 1] = g * 0xaa;
				d->fb->rgb_palette[i + 2] = b * 0xaa;
				i+=3;
			}
	for (r=0; r<2; r++)
		for (g=0; g<2; g++)
			for (b=0; b<2; b++) {
				d->fb->rgb_palette[i + 0] = r * 0xaa + 0x55;
				d->fb->rgb_palette[i + 1] = g * 0xaa + 0x55;
				d->fb->rgb_palette[i + 2] = b * 0xaa + 0x55;
				i+=3;
			}
}


/*
 *  get_charcell():
 *
 *  Returns a byte of text mode memory, for drawing. ofs is relative to the start
 *  of the memory, and includes the display start address, with which the screen
 *  can reach past the end of the memory.
 *
 *  XXX guess: what is shown there is blank. The start address of a real VGA
 *  covers more memory than the 32 KB window for text.
 */
static unsigned char get_charcell(struct vga_data *d, size_t ofs)
{
	return ofs < d->charcells_size ? d->charcells[ofs] : 0;
}


/*
 *  vga_update_textmode():
 *
 *  Called from vga_update() when x11 in_use is false. This causes modified
 *  character cells to be "simulated" by outputing ANSI escape sequences
 *  that draw the characters in a terminal window instead.
 */
static void vga_update_textmode(struct machine *machine,
	struct vga_data *d, int base, int start, int end)
{
	char s[50];
	int i, oldcolor = -1, printed_last = 0;

	for (i=start; i<=end; i+=2) {
		unsigned char ch = get_charcell(d, base+i);
		unsigned char attr = get_charcell(d, base+i+1);
		int fg = attr & 15;
		int bg = (attr >> 4) & 15;
			/*  top bit of bg = blink  */
		int x = (i/2) % d->max_x;
		int y = (i/2) / d->max_x;

		if (ch == d->charcells_outputed[i] &&
		    attr == d->charcells_outputed[i+1]) {
			printed_last = 0;
			continue;
		}

		d->charcells_outputed[i] = ch;
		d->charcells_outputed[i+1] = attr;

		if (!printed_last || x == 0) {
			snprintf(s, sizeof(s), "\033[%i;%iH", y + 1, x + 1);
			c_putstr(d, s);
		}
		if (oldcolor < 0 || (bg<<4)+fg != oldcolor || !printed_last) {
			snprintf(s, sizeof(s), "\033[0;"); c_putstr(d, s);

			switch (fg & 7) {
			case 0:	c_putstr(d, "30"); break;
			case 1:	c_putstr(d, "34"); break;
			case 2:	c_putstr(d, "32"); break;
			case 3:	c_putstr(d, "36"); break;
			case 4:	c_putstr(d, "31"); break;
			case 5:	c_putstr(d, "35"); break;
			case 6:	c_putstr(d, "33"); break;
			case 7:	c_putstr(d, "37"); break;
			}
			if (fg & 8)
				c_putstr(d, ";1");
			c_putstr(d, ";");
			switch (bg & 7) {
			case 0:	c_putstr(d, "40"); break;
			case 1:	c_putstr(d, "44"); break;
			case 2:	c_putstr(d, "42"); break;
			case 3:	c_putstr(d, "46"); break;
			case 4:	c_putstr(d, "41"); break;
			case 5:	c_putstr(d, "45"); break;
			case 6:	c_putstr(d, "43"); break;
			case 7:	c_putstr(d, "47"); break;
			}
			/*  TODO: blink  */
			c_putstr(d, "m");
		}

		if (ch >= 0x20 && ch != 127)
			console_putchar(d->console_handle, ch);

		oldcolor = (bg << 4) + fg;
		printed_last = 1;
	}

	/*  Restore the terminal's cursor position. (Some guests hide the cursor
	    by moving it off the screen.)  */
	if (d->cursor_x >= 0 && d->cursor_y >= 0 && d->cursor_y < d->max_y) {
		snprintf(s, sizeof(s), "\033[%i;%iH", d->cursor_y + 1,
		    d->cursor_x + 1);
		c_putstr(d, s);
	}
}


/*
 *  graphics_start():
 *
 *  Returns the number of the pixel in the memory which is shown first. Each
 *  address which the display counts has 4 bytes, one in each plane.
 */
static uint32_t graphics_start(struct vga_data *d)
{
	return ((d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8) +
	    d->crtc_reg[VGA_CRTC_START_ADDR_LOW]) * 32 / d->bits_per_pixel;
}


/*
 *  palette_index():
 *
 *  A 4-bit pixel selects one of 16 registers of the attribute controller, whose
 *  value is the index into the palette (chapter 8 of Cirrus Logic's manual, see
 *  below). The modes which weren't set through the registers don't have values
 *  for these.
 */
static int palette_index(struct vga_data *d, int c)
{
	int color_select = d->attribute_reg[VGA_ATTR_COLOR_SELECT];

	if (!d->mode_from_registers)
		return c;
	c = d->attribute_reg[c] & 0x3f;
	if (d->attribute_reg[VGA_ATTR_MODE] & 0x80)
		c = (c & 0x0f) | (color_select & 3) << 4;
	return c | (color_select & 0x0c) << 4;
}


/*
 *  vga_update_graphics():
 *
 *  This function should be called whenever any part of d->gfx_mem[] has
 *  been written to. It will redraw all pixels within the range x1,y1
 *  .. x2,y2 using the right palette.
 */
static void vga_update_graphics(struct machine *machine, struct vga_data *d,
	int x1, int y1, int x2, int y2)
{
	int x, y, ix, iy, c, rx = d->pixel_repx, ry = d->pixel_repy;
	uint32_t start = graphics_start(d);
	unsigned char pixel[3];

	/*  Some of the memory isn't shown:  */
	if (y2 >= d->max_y)
		y2 = d->max_y - 1;

	for (y=y1; y<=y2; y++)
		for (x=x1; x<=x2; x++) {
			/*  addr is where to read from VGA memory, addr2 is
			    where to write on the 24-bit framebuffer device  */
			uint32_t addr = (start + y * d->pitch + x) *
			    d->bits_per_pixel % (d->gfx_mem_size * 8);
			switch (d->bits_per_pixel) {
			case 8:	addr >>= 3;
				c = d->gfx_mem[addr];
				pixel[0] = d->fb->rgb_palette[c*3+0];
				pixel[1] = d->fb->rgb_palette[c*3+1];
				pixel[2] = d->fb->rgb_palette[c*3+2];
				break;
			case 4:	addr >>= 2;
				if (addr & 1)
					c = d->gfx_mem[addr >> 1] >> 4;
				else
					c = d->gfx_mem[addr >> 1] & 0xf;
				c = palette_index(d, c);
				pixel[0] = d->fb->rgb_palette[c*3+0];
				pixel[1] = d->fb->rgb_palette[c*3+1];
				pixel[2] = d->fb->rgb_palette[c*3+2];
				break;
			}
			for (iy=y*ry; iy<(y+1)*ry; iy++)
				for (ix=x*rx; ix<(x+1)*rx; ix++) {
					uint32_t addr2 = (d->fb_max_x * iy
					    + ix) * 3;
					if (addr2 < d->fb_size)
						dev_fb_access(machine->cpus[0],
						    machine->memory, addr2,
						    pixel, sizeof(pixel),
						    MEM_WRITE, d->fb);
				}
		}
}


/*
 *  vga_update_text():
 *
 *  This function should be called whenever any part of d->charcells[] has
 *  been written to. It will redraw all characters within the range x1,y1
 *  .. x2,y2 using the right palette.
 */
static void vga_update_text(struct machine *machine, struct vga_data *d,
	int x1, int y1, int x2, int y2)
{
	int fg, bg, x,y, subx, line, first, last;
	size_t i, start, end, base, visible;
	int font_size = d->font_height;
	int font_width = d->font_width;
	unsigned char *pal = d->fb->rgb_palette;

	if (d->pixel_repx * font_width > 8*8) {
		debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "[ too large font ]\n");
		return;
	}

	/*  Hm... I'm still using the old start..end code:  */
	first = (d->max_x * y1 + x1) * 2;
	last  = (d->max_x * y2 + x2) * 2;

	/*  Memory before the start of the display isn't shown:  */
	if (last < 0)
		return;
	start = first < 0 ? 0 : first;
	end = last;

	start &= ~1;
	end |= 1;

	/*  Neither is what follows the last row:  */
	visible = (size_t) d->max_x * d->max_y * 2;
	if (visible > d->charcells_size)
		visible = d->charcells_size;
	if (end >= visible)
		end = visible - 1;

	base = ((d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8)
	    + d->crtc_reg[VGA_CRTC_START_ADDR_LOW]) * 2;

	if (!machine->display_md.in_use)
		vga_update_textmode(machine, d, base, start, end);

	for (i=start; i<=end; i+=2) {
		unsigned char ch = get_charcell(d, i + base);
		unsigned char attr = get_charcell(d, i + base + 1);

		if (!d->palette_modified && d->charcells_drawn[i] == ch &&
		    d->charcells_drawn[i+1] == attr)
			continue;

		d->charcells_drawn[i] = ch;
		d->charcells_drawn[i+1] = attr;

		fg = attr & 15;
		bg = (attr >> 4) & 7;

		/*  Blink is hard to do :-), but inversion might be ok too:  */
		if (attr & 128) {
			int tmp = fg; fg = bg; bg = tmp;
		}

		x = (i/2) % d->max_x; x *= font_width;
		y = (i/2) / d->max_x; y *= font_size;

		/*  Draw the character:  */
		for (line = 0; line < font_size; line++) {
			/*  hardcoded for max 8 scaleup... :-)  */
			unsigned char rgb_line[3 * 8 * 8];
			int iy;

			for (subx = 0; subx < font_width; subx++) {
				int ix, color_index;

				if (d->use_palette_per_line) {
					int sline = d->pixel_repy * (line+y);
					if (sline < MAX_RETRACE_SCANLINES)
						pal = d->retrace_palette
						    + sline * 256*3;
					else
						pal = d->fb->rgb_palette;
				}

				if (d->font[ch * font_size + line] &
				    (128 >> subx))
					color_index = fg;
				else
					color_index = bg;

				for (ix=0; ix<d->pixel_repx; ix++)
					memcpy(rgb_line + (subx*d->pixel_repx +
					    ix) * 3, &pal[color_index * 3], 3);
			}

			for (iy=0; iy<d->pixel_repy; iy++) {
				uint32_t addr = (d->fb_max_x * (d->pixel_repy *
				    (line+y) + iy) + x * d->pixel_repx) * 3;
				if (addr >= d->fb_size)
					continue;
				dev_fb_access(machine->cpus[0],
				    machine->memory, addr, rgb_line,
				    3 * machine->display_md.scaleup * font_width,
				    MEM_WRITE, d->fb);
			}
		}
	}
}


/*
 *  vga_update_cursor():
 */
static void vga_update_cursor(struct machine *machine, struct vga_data *d)
{
	int onoff = 1, height = d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END]
	    - d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] + 1;

	if (d->cur_mode != MODE_CHARCELL)
		onoff = 0;

	if (d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] >
	    d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_END]) {
		onoff = 0;
		height = 1;
	}

	if (d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START] >= d->font_height)
		onoff = 0;

	dev_fb_setcursor(d->fb,
	    d->cursor_x * d->font_width * d->pixel_repx, (d->cursor_y *
	    d->font_height + d->crtc_reg[VGA_CRTC_CURSOR_SCANLINE_START]) *
	    d->pixel_repy, onoff, d->font_width * d->pixel_repx, height *
	    d->pixel_repy);
}


DEVICE_TICK(vga)
{
	struct vga_data *d = (struct vga_data *) extra;
	int64_t low = -1, high;

	vga_update_cursor(cpu->machine, d);

	/*  TODO: text vs graphics tick?  */
	memory_device_dyntrans_access(cpu, cpu->mem, extra,
	    (uint64_t *) &low, (uint64_t *) &high);

	if (low != -1) {
		int base = ((d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8)
		    + d->crtc_reg[VGA_CRTC_START_ADDR_LOW]) * 2;
		int new_u_y1, new_u_y2;
		debugmsg(d->subsys, "vga", VERBOSITY_DEBUG,
		    "dev_vga_tick: dyntrans access, %" PRIx64" .. %"
		    PRIx64"\n", (uint64_t) low, (uint64_t) high);
		low -= base;
		high -= base;
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		new_u_y1 = (low/2) / d->max_x;
		new_u_y2 = ((high/2) / d->max_x) + 1;
		if (new_u_y1 < d->update_y1)
			d->update_y1 = new_u_y1;
		if (new_u_y2 > d->update_y2)
			d->update_y2 = new_u_y2;
		if (d->update_y1 < 0)
			d->update_y1 = 0;
		if (d->update_y2 >= d->max_y)
			d->update_y2 = d->max_y - 1;
		d->modified = 1;
	}

	if (d->n_is1_reads > N_IS1_READ_THRESHOLD &&
	    d->retrace_palette != NULL) {
		d->use_palette_per_line = 1;
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		d->update_y1 = 0;
		d->update_y2 = d->max_y - 1;
		d->modified = 1;
	} else {
		if (d->use_palette_per_line) {
			d->use_palette_per_line = 0;
			d->update_x1 = 0;
			d->update_x2 = d->max_x - 1;
			d->update_y1 = 0;
			d->update_y2 = d->max_y - 1;
			d->modified = 1;
		}
	}

	if (!cpu->machine->display_md.in_use) {
		/*  NOTE: 2 > 0, so this only updates the cursor, no
		    character cells.  */
		vga_update_textmode(cpu->machine, d, 0, 2, 0);
	}

	if (d->modified) {
		if (d->cur_mode == MODE_CHARCELL)
			vga_update_text(cpu->machine, d, d->update_x1,
			    d->update_y1, d->update_x2, d->update_y2);
		else
			vga_update_graphics(cpu->machine, d, d->update_x1,
			    d->update_y1, d->update_x2, d->update_y2);

		d->palette_modified = 0;
		d->modified = 0;
		d->update_x1 = 999999;
		d->update_x2 = -1;
		d->update_y1 = 999999;
		d->update_y2 = -1;
	}

	if (d->n_is1_reads > N_IS1_READ_THRESHOLD)
		d->n_is1_reads = 0;
}


/*
 *  16-color modes:
 *
 *  Each address has 8 pixels, with one bit of each in every one of the 4 planes.
 *  Here, they are in the 4 bytes of gfx_mem at 4 times the address, or the 8
 *  nibbles of a 32-bit word (the first pixel in the lowest one), where bit n of a
 *  nibble belongs to plane n. So all planes are read or written at once.
 *
 *  A read loads the latches from all planes, and a write combines them with the
 *  CPU's data. See chapter 7 (GR0 to GR8) of Cirrus Logic's CL-GD542X Technical
 *  Reference Manual (September 1997), especially pp. 7-10 and 7-11.
 *
 *  The debugger reads through this, too, and so changes the latches.
 */
#define	ALL_PIXELS	0x11111111U

/*  Each bit of a byte, in all planes of its pixel:  */
static uint32_t bits_to_pixels(int byte)
{
	uint32_t x = byte & 255;

	/*  Bit 7 is the first pixel. Move bit n to bit 28 - 4 * n:  */
	x = (x & 0x0f) << 16 | x >> 4;
	x = (x & 0x00030003) << 8 | (x >> 2 & 0x00030003);
	x = (x & 0x01010101) << 4 | (x >> 1 & 0x01010101);
	return x * 15;
}

static uint32_t load_pixels(struct vga_data *d, uint32_t addr)
{
	unsigned char *p = d->gfx_mem + addr * 4;

	if (addr * 4 + 3 >= d->gfx_mem_size)
		return 0;
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}


/*
 *  read_planes():
 *
 *  Returns the byte which the CPU reads. In read mode 0, it is that of one plane,
 *  which the Read Map Select register selects. In read mode 1, each bit is set if
 *  the color of the pixel is that in the Color Compare register, in those planes
 *  whose bits are set in Color Don't Care.
 */
static unsigned char read_planes(struct vga_data *d, uint32_t addr)
{
	unsigned char *reg = d->graphcontr_reg, result = 0;
	uint32_t pixels;
	int j;

	d->latches = pixels = load_pixels(d, addr);

	if (reg[VGA_GRAPHCONTR_GRAPHICSMODE] & 0x08) {
		pixels ^= (reg[VGA_GRAPHCONTR_COLORCMP] & 15) * ALL_PIXELS;
		pixels &= (reg[VGA_GRAPHCONTR_COLORDONTCARE] & 15) * ALL_PIXELS;
		for (j=0; j<8; j++)
			if (((pixels >> (j * 4)) & 15) == 0)
				result |= 0x80 >> j;
	} else {
		pixels >>= reg[VGA_GRAPHCONTR_READMAPSELECT] & 3;
		for (j=0; j<8; j++)
			if ((pixels >> (j * 4)) & 1)
				result |= 0x80 >> j;
	}

	return result;
}


/*
 *  write_planes():
 *
 *  Writes a byte from the CPU, in one of the 4 write modes.
 */
static void write_planes(struct vga_data *d, uint32_t addr, int byte)
{
	unsigned char *reg = d->graphcontr_reg, *p = d->gfx_mem + addr * 4;
	int mode = reg[VGA_GRAPHCONTR_GRAPHICSMODE] & 3;
	int rotate = reg[VGA_GRAPHCONTR_DATAROTATE] & 7;
	int bit_mask = reg[VGA_GRAPHCONTR_MASK];
	uint32_t set_reset = (reg[VGA_GRAPHCONTR_SETRESET] & 15) * ALL_PIXELS;
	uint32_t enable = (reg[VGA_GRAPHCONTR_ENABLE] & 15) * ALL_PIXELS;
	uint32_t planes = (d->sequencer_reg[VGA_SEQ_MAP_MASK] & 15) *
	    ALL_PIXELS;
	uint32_t pixels, mask;

	if (addr * 4 + 3 >= d->gfx_mem_size)
		return;

	if (mode == 0 || mode == 3)
		byte = (byte >> rotate | byte << (8 - rotate)) & 255;

	switch (mode) {
	case 0:	pixels = (bits_to_pixels(byte) & ~enable) |
		    (set_reset & enable);
		break;
	case 1:	pixels = d->latches;
		bit_mask = 0xff;
		break;
	case 2:	pixels = (byte & 15) * ALL_PIXELS;
		break;
	default:pixels = set_reset;
		bit_mask &= byte;
	}

	/*  XXX guess: the function is also for write mode 2, as in
	    dev_qvision.c. Cirrus Logic's manual says that it isn't.  */
	if (mode == 0 || mode == 2)
		switch ((reg[VGA_GRAPHCONTR_DATAROTATE] >> 3) & 3) {
		case 1:	pixels &= d->latches; break;
		case 2:	pixels |= d->latches; break;
		case 3:	pixels ^= d->latches; break;
		}

	mask = bits_to_pixels(bit_mask);
	pixels = (pixels & mask) | (d->latches & ~mask);
	pixels = (pixels & planes) | (load_pixels(d, addr) & ~planes);

	p[0] = pixels;
	p[1] = pixels >> 8;
	p[2] = pixels >> 16;
	p[3] = pixels >> 24;
}


/*
 *  Reads and writes to the VGA video memory (pixels).
 */
DEVICE_ACCESS(vga_graphics)
{
	struct vga_data *d = (struct vga_data *) extra;
	int x=0, y=0, x2=0, y2=0, modified = 0;
	bool whole_screen = d->pitch != d->max_x ||
	    graphics_start(d) != 0;
	size_t i;

	if (relative_addr + len > GFX_ADDR_WINDOW)
		return 0;

	if (d->cur_mode != MODE_GRAPHICS) {
		/*  XXX guess: only the window for text responds in text mode,
		    so nothing drives the bus.  */
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		return 1;
	}

	switch (d->graphics_mode) {
	case GRAPHICS_MODE_8BIT:
		y = relative_addr / d->max_x;
		x = relative_addr % d->max_x;
		y2 = (relative_addr+len-1) / d->max_x;
		x2 = (relative_addr+len-1) % d->max_x;

		if (writeflag == MEM_WRITE) {
			memcpy(d->gfx_mem + relative_addr, data, len);
			modified = 1;
		} else
			memcpy(data, d->gfx_mem + relative_addr, len);
		break;
	case GRAPHICS_MODE_4BIT:
		y = relative_addr * 8 / d->max_x;
		x = relative_addr * 8 % d->max_x;
		y2 = ((relative_addr+len)*8-1) / d->max_x;
		x2 = ((relative_addr+len)*8-1) % d->max_x;

		if (writeflag == MEM_WRITE) {
			for (i=0; i<len; i++)
				write_planes(d, relative_addr + i, data[i]);
			modified = 1;
		} else {
			for (i=0; i<len; i++)
				data[i] = read_planes(d, relative_addr + i);
		}
		break;
	default:fatal_error_cpu(cpu, SUBSYS_DEVICE, "vga", "dev_vga: Unimplemented graphics mode %i",
		    d->graphics_mode);
	}

	if (modified && whole_screen)
		redraw_all(d);
	else if (modified) {
		d->modified = 1;
		if (x < d->update_x1)  d->update_x1 = x;
		if (x > d->update_x2)  d->update_x2 = x;
		if (y < d->update_y1)  d->update_y1 = y;
		if (y > d->update_y2)  d->update_y2 = y;
		if (x2 < d->update_x1)  d->update_x1 = x2;
		if (x2 > d->update_x2)  d->update_x2 = x2;
		if (y2 < d->update_y1)  d->update_y1 = y2;
		if (y2 > d->update_y2)  d->update_y2 = y2;
		if (y != y2) {
			d->update_x1 = 0;
			d->update_x2 = d->max_x - 1;
		}
	}
	return 1;
}


/*
 *  Reads and writes the VGA video memory (charcells).
 */
DEVICE_ACCESS(vga)
{
	struct vga_data *d = (struct vga_data *) extra;
	uint64_t idata = 0, odata = 0;
	int x, y, x2, y2, r, last, base;
	size_t i;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	base = ((d->crtc_reg[VGA_CRTC_START_ADDR_HIGH] << 8)
	    + d->crtc_reg[VGA_CRTC_START_ADDR_LOW]) * 2;
	r = relative_addr - base;
	y = r / (d->max_x * 2);
	x = (r/2) % d->max_x;
	/*  (Before the start of the display, r and last are negative.)  */
	last = r + (int)len - 1;
	y2 = last / (d->max_x * 2);
	x2 = (last/2) % d->max_x;

	if (relative_addr + len - 1 < d->charcells_size) {
		if (writeflag == MEM_WRITE) {
			for (i=0; i<len; i++) {
				int old = d->charcells[relative_addr + i];
				if (old != data[i]) {
					d->charcells[relative_addr + i] =
					    data[i];
					d->modified = 1;
				}
			}

			if (d->modified) {
				if (x < d->update_x1)  d->update_x1 = x;
				if (x > d->update_x2)  d->update_x2 = x;
				if (y < d->update_y1)  d->update_y1 = y;
				if (y > d->update_y2)  d->update_y2 = y;
				if (x2 < d->update_x1)  d->update_x1 = x2;
				if (x2 > d->update_x2)  d->update_x2 = x2;
				if (y2 < d->update_y1)  d->update_y1 = y2;
				if (y2 > d->update_y2)  d->update_y2 = y2;

				if (y != y2) {
					d->update_x1 = 0;
					d->update_x2 = d->max_x - 1;
				}
			}
		} else
			memcpy(data, d->charcells + relative_addr, len);
		return 1;
	}

	switch (relative_addr) {
	default:
		if (writeflag==MEM_READ) {
			debugmsg(d->subsys, "vga", VERBOSITY_WARNING,
			    "read from 0x%08lx\n", (long)relative_addr);
		} else {
			debugmsg(d->subsys, "vga", VERBOSITY_WARNING,
			    "write to  0x%08lx: 0x%08" PRIx64 "\n",
			    (long)relative_addr, idata);
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


/*
 *  vga_resize():
 *
 *  Must be called after the mode has changed.
 */
static void vga_resize(struct machine *machine, struct vga_data *d)
{
	int i, xsize = d->max_x * d->pixel_repx;
	int ysize = d->max_y * d->pixel_repy;

	if (d->cur_mode == MODE_CHARCELL) {
		xsize *= d->font_width;
		ysize *= d->font_height;
	}

	dev_fb_resize(d->fb, xsize, ysize);
	d->fb_size = xsize * ysize * 3;

	for (i=0; i<machine->ncpus; i++)
		machine->cpus[i]->invalidate_translation_caches(
		    machine->cpus[i], 0, INVALIDATE_ALL);

	/*  Draw everything:  */
	memset(d->charcells_outputed, 0, d->charcells_size);
	memset(d->charcells_drawn, 0, d->charcells_size);
	d->palette_modified = 1;
	redraw_all(d);
}


/*
 *  vga_update_mode():
 *
 *  Must be called when a register has changed which has to do with the video
 *  mode.
 *
 *  Both the graphics controller and the attribute controller have a bit which
 *  selects graphics. (Guests set only the first one to load a font, for
 *  example.) The size comes from the CRTC. This is for the modes with 16 colors
 *  in 4 planes, and those with 256 colors and chained planes, 320 or 640 pixels
 *  wide: 0Dh, 0Eh, 10h, 12h, and 13h, and others like them. Pages are those of
 *  Cirrus Logic's manual, see below.
 *
 *  The registers are changed one after the other, so anything else may be a mode
 *  which isn't complete yet. Then the last mode stays.
 */
static void vga_update_mode(struct machine *machine, struct vga_data *d)
{
	unsigned char *crtc = d->crtc_reg, *gr = d->graphcontr_reg;
	bool graphics = gr[VGA_GRAPHCONTR_MISC] & 1 &&
	    d->attribute_reg[VGA_ATTR_MODE] & 1;
	bool color256 = gr[VGA_GRAPHCONTR_GRAPHICSMODE] & 0x40;
	bool chain4 = d->sequencer_reg[VGA_SEQ_SEQUENCER_MEMORY_MODE] & 8;
	int width, height, lines, repx = 1, repy, pitch;

	if (!graphics) {
		if (d->mode_from_registers) {
			d->mode_from_registers = false;
			d->cur_mode = MODE_CHARCELL;
			d->max_x = d->text_max_x;
			d->max_y = d->text_max_y;
			d->pixel_repx = d->text_repx;
			d->pixel_repy = d->text_repy;
			vga_resize(machine, d);
			recalc_cursor_position(d);
		}
		return;
	}

	/*  The size (pp. 5-5, 6-7, 6-15, 6-17, and 6-26): characters of 8
	    pixels, and scan lines. 256 colors take two clocks per pixel (p.
	    8-5).  */
	width = (crtc[VGA_CRTC_HORIZONTAL_DISPLAY_END] + 1) * 8;
	lines = (crtc[VGA_CRTC_VERTICAL_DISPLAY_END] |
	    (crtc[VGA_CRTC_OVERFLOW_REGISTER] & 0x02) << 7 |
	    (crtc[VGA_CRTC_OVERFLOW_REGISTER] & 0x40) << 3) + 1;
	repy = (crtc[VGA_CRTC_MAX_SCAN_LINE] & 31) + 1;
	if (crtc[VGA_CRTC_MAX_SCAN_LINE] & 0x80)
		repy *= 2;
	height = lines / repy;
	if (d->sequencer_reg[VGA_SEQ_CLOCKING_MODE] & 8)
		repx *= 2;
	if (color256) {
		width /= 2;
		repx *= 2;
	}

	/*  The pitch (p. 6-27), in units of 2 addresses of 4 bytes. (CRTC
	    registers 14h and 17h select that those of the 256-color modes are
	    larger.)  XXX guess: 0 is the width.  */
	pitch = crtc[VGA_CRTC_OFFSET] * (color256? 8 : 16);
	if (pitch == 0)
		pitch = width;

	/*  The framebuffer is always 640 pixels wide.  */
	if (width * repx != 640 || height < 100 || lines > 480 ||
	    color256 != chain4 ||
	    gr[VGA_GRAPHCONTR_GRAPHICSMODE] & 0x20) {
		debugmsg(d->subsys, "vga", VERBOSITY_DEBUG,
		    "no mode (yet): %i x %i, %i scan lines, 256 colors: %i, "
		    "chain 4: %i", width, height, lines, color256, chain4);
		return;
	}

	repx *= machine->display_md.scaleup;
	repy *= machine->display_md.scaleup;

	if (d->mode_from_registers && d->max_x == width &&
	    d->max_y == height && d->pixel_repx == repx &&
	    d->pixel_repy == repy && d->pitch == pitch &&
	    (d->bits_per_pixel == 8) == color256)
		return;

	d->mode_from_registers = true;
	d->cur_mode = MODE_GRAPHICS;
	d->graphics_mode = color256? GRAPHICS_MODE_8BIT : GRAPHICS_MODE_4BIT;
	d->bits_per_pixel = color256? 8 : 4;
	d->max_x = width;
	d->max_y = height;
	d->pixel_repx = repx;
	d->pixel_repy = repy;
	d->pitch = pitch;
	vga_resize(machine, d);
}


/*
 *  vga_crtc_reg_write():
 *
 *  Writes to VGA CRTC registers.
 */
static void vga_crtc_reg_write(struct machine *machine, struct vga_data *d,
	int regnr, int idata)
{
	int grayscale;

	switch (regnr) {
	case VGA_CRTC_HORIZONTAL_DISPLAY_END:		/*  0x01  */
	case VGA_CRTC_OVERFLOW_REGISTER:		/*  0x07  */
	case VGA_CRTC_MAX_SCAN_LINE:			/*  0x09  */
	case VGA_CRTC_VERTICAL_DISPLAY_END:		/*  0x12  */
	case VGA_CRTC_OFFSET:				/*  0x13  */
		vga_update_mode(machine, d);
		break;
	case VGA_CRTC_CURSOR_SCANLINE_START:		/*  0x0a  */
	case VGA_CRTC_CURSOR_SCANLINE_END:		/*  0x0b  */
		break;
	case VGA_CRTC_START_ADDR_HIGH:			/*  0x0c  */
	case VGA_CRTC_START_ADDR_LOW:			/*  0x0d  */
		d->update_x1 = 0;
		d->update_x2 = d->max_x - 1;
		d->update_y1 = 0;
		d->update_y2 = d->max_y - 1;
		d->modified = 1;
		recalc_cursor_position(d);
		break;
	case VGA_CRTC_CURSOR_LOCATION_HIGH:		/*  0x0e  */
	case VGA_CRTC_CURSOR_LOCATION_LOW:		/*  0x0f  */
		recalc_cursor_position(d);
		break;
	case 0xff:
		grayscale = 0;
		d->mode_from_registers = false;
		switch (d->crtc_reg[0xff]) {
		case 0x00:
			grayscale = 1;
			// fall through
		case 0x01:
			d->cur_mode = MODE_CHARCELL;
			d->max_x = 40; d->max_y = 25;
			d->pixel_repx = machine->display_md.scaleup * 2;
			d->pixel_repy = machine->display_md.scaleup;
			d->font_width = 8;
			d->font_height = 16;
			d->font = font8x16;
			break;
		case 0x02:
			grayscale = 1;
			// fall through
		case 0x03:
			d->cur_mode = MODE_CHARCELL;
			d->max_x = 80; d->max_y = 25;
			d->pixel_repx = d->pixel_repy = machine->display_md.scaleup;
			d->font_width = 8;
			d->font_height = 16;
			d->font = font8x16;
			break;
		case 0x08:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 160;	d->max_y = 200;
			d->graphics_mode = GRAPHICS_MODE_4BIT;
			d->bits_per_pixel = 4;
			d->pixel_repx = 4 * machine->display_md.scaleup;
			d->pixel_repy = 2 * machine->display_md.scaleup;
			break;
		case 0x09:
		case 0x0d:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 320;	d->max_y = 200;
			d->graphics_mode = GRAPHICS_MODE_4BIT;
			d->bits_per_pixel = 4;
			d->pixel_repx = d->pixel_repy =
			    2 * machine->display_md.scaleup;
			break;
		case 0x0e:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 640;	d->max_y = 200;
			d->graphics_mode = GRAPHICS_MODE_4BIT;
			d->bits_per_pixel = 4;
			d->pixel_repx = machine->display_md.scaleup;
			d->pixel_repy = machine->display_md.scaleup * 2;
			break;
		case 0x10:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 640; d->max_y = 350;
			d->graphics_mode = GRAPHICS_MODE_4BIT;
			d->bits_per_pixel = 4;
			d->pixel_repx = d->pixel_repy = machine->display_md.scaleup;
			break;
		case 0x12:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 640; d->max_y = 480;
			d->graphics_mode = GRAPHICS_MODE_4BIT;
			d->bits_per_pixel = 4;
			d->pixel_repx = d->pixel_repy = machine->display_md.scaleup;
			break;
		case 0x13:
			d->cur_mode = MODE_GRAPHICS;
			d->max_x = 320;	d->max_y = 200;
			d->graphics_mode = GRAPHICS_MODE_8BIT;
			d->bits_per_pixel = 8;
			d->pixel_repx = d->pixel_repy =
			    2 * machine->display_md.scaleup;
			break;
		default:
			debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "TODO! video mode change hack (mode 0x%02x)",
			    d->crtc_reg[0xff]);
		}

		if (d->cur_mode == MODE_CHARCELL) {
			d->text_max_x = d->max_x;
			d->text_max_y = d->max_y;
			d->text_repx = d->pixel_repx;
			d->text_repy = d->pixel_repy;
		}
		d->pitch = d->max_x;
		vga_resize(machine, d);

		/*  Clear screen and reset the palette:  */
		memset(d->gfx_mem, 0, GFX_MEM_SIZE);
		reset_palette(d, grayscale);
		register_reset(d);
		break;
	default:debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "[ vga_crtc_reg_write: regnr=0x%02x idata=0x%02x ]",
		    regnr, idata);
	}
}


/*
 *  vga_sequencer_reg_write():
 *
 *  Writes to VGA Sequencer registers.
 */
static void vga_sequencer_reg_write(struct machine *machine, struct vga_data *d,
	int regnr, int idata)
{
	switch (regnr) {
	case VGA_SEQ_CLOCKING_MODE:
	case VGA_SEQ_SEQUENCER_MEMORY_MODE:
		vga_update_mode(machine, d);
		break;
	case VGA_SEQ_RESET:
	case VGA_SEQ_MAP_MASK:
		debugmsg(d->subsys, "vga", VERBOSITY_DEBUG,
		    "vga_sequencer_reg_write: select %i: TODO\n", regnr);
		break;
	default:debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "[ vga_sequencer_reg_write: select %i ]", regnr);
		/*  cpu->running = 0;  */
	}
}


/*
 *  vga_graphcontr_reg_write():
 *
 *  Writes to VGA Graphics Controller registers.
 */
static void vga_graphcontr_reg_write(struct machine *machine,
	struct vga_data *d, int regnr, int idata)
{
	switch (regnr) {
	case VGA_GRAPHCONTR_GRAPHICSMODE:
	case VGA_GRAPHCONTR_MISC:
		vga_update_mode(machine, d);
		break;
	case VGA_GRAPHCONTR_READMAPSELECT:
	case VGA_GRAPHCONTR_MASK:
		debugmsg(d->subsys, "vga", VERBOSITY_DEBUG,
		    "vga_graphcontr_reg_write: select %i: TODO\n", regnr);
		break;
	default:debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "[ vga_graphcontr_reg_write: select %i ]", regnr);
		/*  cpu->running = 0;  */
	}
}


/*
 *  vga_attribute_reg_write():
 *
 *  Writes to VGA Attribute registers.
 */
static void vga_attribute_reg_write(struct machine *machine, struct vga_data *d,
	int regnr, int idata)
{
	/*  0-15 are palette registers. (TODO: also in text mode.)  */
	if (regnr <= 0xf || regnr == VGA_ATTR_COLOR_SELECT) {
		if (d->mode_from_registers)
			redraw_all(d);
		return;
	}

	switch (regnr) {
	case VGA_ATTR_MODE:
		vga_update_mode(machine, d);
		if (d->mode_from_registers)
			redraw_all(d);
		break;
	default:debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_DEBUG, "[ vga_attribute_reg_write: select %i ]", regnr);
		/*  cpu->running = 0;  */
	}
}


/*
 *  dev_vga_ctrl_access():
 *
 *  Reads and writes of the VGA control registers.
 */
DEVICE_ACCESS(vga_ctrl)
{
	struct vga_data *d = (struct vga_data *) extra;
	size_t i;
	uint64_t idata = 0, odata = 0;

	for (i=0; i<len; i++) {
		idata = data[i];

		/*  0x3C0 + relative_addr...  */

		switch (relative_addr) {

		case VGA_ATTRIBUTE_ADDR:		/*  0x00  */
			/*  Writes alternate between the index (with the video
			    enable bit, 0x20) and the data. (See ARX in Cirrus
			    Logic's manual, p. 8-3.)  */
			if (writeflag == MEM_READ) {
				odata = d->attribute_reg_select;
				break;
			}
			switch (d->attribute_state) {
			case 0:	d->attribute_reg_select = idata;
				d->attribute_state = 1;
				break;
			case 1:	d->attribute_state = 0;
				d->attribute_reg[d->attribute_reg_select & 31] =
				    idata;
				vga_attribute_reg_write(cpu->machine, d,
				    d->attribute_reg_select & 31, idata);
				break;
			}
			break;
		case VGA_ATTRIBUTE_DATA_READ:		/*  0x01  */
			if (writeflag == MEM_WRITE)
				debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_WARNING, "[ dev_vga: WARNING: Write to "
				    "VGA_ATTRIBUTE_DATA_READ? ]\n");
			else
				odata = d->attribute_reg[
				    d->attribute_reg_select & 31];
			break;

		case VGA_MISC_OUTPUT_W:			/*  0x02  */
			if (writeflag == MEM_WRITE)
				d->misc_output_reg = idata;
			else {
				/*  Reads: Input Status 0  */
				odata = 0x00;
			}
			break;

		case VGA_SEQUENCER_ADDR:		/*  0x04  */
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg_select;
			else
				d->sequencer_reg_select = idata;
			break;
		case VGA_SEQUENCER_DATA:		/*  0x05  */
			if (writeflag == MEM_READ)
				odata = d->sequencer_reg[
				    d->sequencer_reg_select];
			else {
				d->sequencer_reg[d->
				    sequencer_reg_select] = idata;
				vga_sequencer_reg_write(cpu->machine, d,
				    d->sequencer_reg_select, idata);
			}
			break;

		case VGA_DAC_ADDR_READ:			/*  0x07  */
			if (writeflag == MEM_WRITE) {
				d->palette_read_index = idata;
				d->palette_read_subindex = 0;
			} else {
				debugmsg(d->subsys, "vga", VERBOSITY_WARNING,
				    "Read from VGA_DAC_ADDR_READ? TODO\n");
				/*  TODO  */
			}
			break;
		case VGA_DAC_ADDR_WRITE:		/*  0x08  */
			if (writeflag == MEM_WRITE) {
				d->palette_write_index = idata;
				d->palette_write_subindex = 0;

				/*  TODO: Is this correct?  */
				d->palette_read_index = idata;
				d->palette_read_subindex = 0;
			} else {
				debugmsg(SUBSYS_DEVICE, "vga", VERBOSITY_WARNING, "[ dev_vga: WARNING: Read from "
				    "VGA_DAC_ADDR_WRITE? ]\n");
				odata = d->palette_write_index;
			}
			break;
		case VGA_DAC_DATA:			/*  0x09  */
			if (writeflag == MEM_WRITE) {
				int new_ = (idata & 63) << 2;
				int old = d->fb->rgb_palette[d->
				    palette_write_index*3+d->
				    palette_write_subindex];
				d->fb->rgb_palette[d->palette_write_index * 3 +
				    d->palette_write_subindex] = new_;
				/*  Redraw whole screen, if the
				    palette changed:  */
				if (new_ != old) {
					d->modified = 1;
					d->palette_modified = 1;
					d->update_x1 = d->update_y1 = 0;
					d->update_x2 = d->max_x - 1;
					d->update_y2 = d->max_y - 1;
				}
				d->palette_write_subindex ++;
				if (d->palette_write_subindex == 3) {
					d->palette_write_index ++;
					d->palette_write_subindex = 0;
				}
			} else {
				odata = (d->fb->rgb_palette[d->
				    palette_read_index * 3 +
				    d->palette_read_subindex] >> 2) & 63;
				d->palette_read_subindex ++;
				if (d->palette_read_subindex == 3) {
					d->palette_read_index ++;
					d->palette_read_subindex = 0;
				}
			}
			break;

		case VGA_MISC_OUTPUT_R:
			odata = d->misc_output_reg;
			break;

		case VGA_GRAPHCONTR_ADDR:		/*  0x0e  */
			if (writeflag == MEM_READ)
				odata = d->graphcontr_reg_select;
			else
				d->graphcontr_reg_select = idata;
			break;
		case VGA_GRAPHCONTR_DATA:		/*  0x0f  */
			if (writeflag == MEM_READ)
				odata = d->graphcontr_reg[
				    d->graphcontr_reg_select];
			else {
				d->graphcontr_reg[d->
				    graphcontr_reg_select] = idata;
				vga_graphcontr_reg_write(cpu->machine, d,
				    d->graphcontr_reg_select, idata);
			}
			break;

		case VGA_CRTC_ADDR:			/*  0x14  */
			if (writeflag == MEM_READ)
				odata = d->crtc_reg_select;
			else
				d->crtc_reg_select = idata;
			break;
		case VGA_CRTC_DATA:			/*  0x15  */
			if (writeflag == MEM_READ)
				odata = d->crtc_reg[d->crtc_reg_select];
			else {
				d->crtc_reg[d->crtc_reg_select] = idata;
				vga_crtc_reg_write(cpu->machine, d,
				    d->crtc_reg_select, idata);
			}
			break;

		case VGA_INPUT_STATUS_1:	/*  0x1A  */
			odata = 0;
			/*  The next write to the attribute controller is an
			    index again:  */
			d->attribute_state = 0;
			d->n_is1_reads ++;
			d->current_retrace_line ++;
			d->current_retrace_line %= (MAX_RETRACE_SCANLINES * 8);
			/*  Whenever we are "inside" a scan line, copy the
			    current palette into retrace_palette[][]:  */
			if ((d->current_retrace_line & 7) == 7) {
				if (d->retrace_palette == NULL &&
				    d->n_is1_reads > N_IS1_READ_THRESHOLD) {
					CHECK_ALLOCATION(d->retrace_palette =
					    (unsigned char *) malloc(
					    MAX_RETRACE_SCANLINES * 256*3));
				}
				if (d->retrace_palette != NULL)
					memcpy(d->retrace_palette + (d->
					    current_retrace_line >> 3) * 256*3,
					    d->fb->rgb_palette, d->cur_mode ==
					    MODE_CHARCELL? (16*3) : (256*3));
			}
			/*  These need to go on and off, to fake the
			    real vertical and horizontal retrace info.  */
			if (d->current_retrace_line < 20*8)
				odata |= VGA_IS1_DISPLAY_VRETRACE;
			else {
				if ((d->current_retrace_line & 7) == 0)
					odata = VGA_IS1_DISPLAY_DISPLAY_DISABLE;
			}
			break;

		default:
			if (writeflag==MEM_READ) {
				debugmsg(d->subsys, "vga", VERBOSITY_WARNING,
				    "vga_ctrl: read from 0x%08lx\n",
				    (long)relative_addr);
			} else {
				debugmsg(d->subsys, "vga", VERBOSITY_WARNING,
				    "vga_ctrl: write to 0x%08lx: 0x%08x\n",
				    (long)relative_addr, (int)idata);
			}
		}

		if (writeflag == MEM_READ)
			data[i] = odata;

		/*  For multi-byte accesses:  */
		relative_addr ++;
	}

	return 1;
}


/*
 *  dev_vga_init():
 *
 *  Register a VGA text console device. max_x and max_y could be something
 *  like 80 and 25, respectively.
 */
void dev_vga_init(struct machine *machine, struct memory *mem,
	uint64_t videomem_base, uint64_t control_base, const char *name)
{
	struct vga_data *d;
	size_t allocsize, i;

	CHECK_ALLOCATION(d = (struct vga_data *) malloc(sizeof(struct vga_data)));
	memset(d, 0, sizeof(struct vga_data));
	d->subsys = debugmsg_register_subsystem("vga");

	d->console_handle = console_start_slave(machine, "vga",
	    CONSOLE_OUTPUT_ONLY);

	d->videomem_base  = videomem_base;
	d->control_base   = control_base;
	d->max_x          = 80;
	d->max_y          = 25;
	d->cur_mode       = MODE_CHARCELL;
	d->crtc_reg[0xff] = 0x03;
	d->bits_per_pixel = 8;
	d->pitch          = d->max_x;
	d->charcells_size = 0x8000;
	d->gfx_mem_size   = GFX_MEM_SIZE;
	d->pixel_repx = d->pixel_repy = machine->display_md.scaleup;
	d->text_max_x = d->max_x;
	d->text_max_y = d->max_y;
	d->text_repx = d->pixel_repx;
	d->text_repy = d->pixel_repy;

	/*  Allocate in full pages, to make it possible to use dyntrans:  */
	allocsize = ((d->charcells_size-1) | (machine->arch_pagesize-1)) + 1;
	CHECK_ALLOCATION(d->charcells = (unsigned char *) malloc(d->charcells_size));
	CHECK_ALLOCATION(d->charcells_outputed = (unsigned char *) malloc(d->charcells_size));
	CHECK_ALLOCATION(d->charcells_drawn = (unsigned char *) malloc(d->charcells_size));
	CHECK_ALLOCATION(d->gfx_mem = (unsigned char *) malloc(d->gfx_mem_size));

	memset(d->charcells_drawn, 0, d->charcells_size);

	for (i=0; i<d->charcells_size; i+=2) {
		d->charcells[i] = ' ';
		d->charcells[i+1] = 0x07;  /*  Default color  */
		d->charcells_drawn[i] = ' ';
		d->charcells_drawn[i+1] = 0x07;
	}

	memset(d->charcells_outputed, 0, d->charcells_size);
	memset(d->gfx_mem, 0, d->gfx_mem_size);

	d->font = font8x16;
	d->font_width  = 8;
	d->font_height = 16;

	d->fb_max_x = d->pixel_repx * d->max_x;
	d->fb_max_y = d->pixel_repy * d->max_y;
	if (d->cur_mode == MODE_CHARCELL) {
		d->fb_max_x *= d->font_width;
		d->fb_max_y *= d->font_height;
	}

	memory_device_register(mem, "vga_charcells", videomem_base + 0x18000,
	    allocsize, dev_vga_access, d, DM_DYNTRANS_OK |
	    DM_DYNTRANS_WRITE_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
	    d->charcells);
	memory_device_register(mem, "vga_gfx", videomem_base, GFX_ADDR_WINDOW,
	    dev_vga_graphics_access, d, DM_DEFAULT |
	    DM_READS_HAVE_NO_SIDE_EFFECTS, d->gfx_mem);
	memory_device_register(mem, "vga_ctrl", control_base,
	    32, dev_vga_ctrl_access, d, DM_DEFAULT, NULL);

	d->fb = dev_fb_init(machine, mem, VGA_FB_ADDR, VFB_GENERIC,
	    d->fb_max_x, d->fb_max_y, d->fb_max_x, d->fb_max_y, 24, "VGA");
	d->fb_size = d->fb_max_x * d->fb_max_y * 3;

	reset_palette(d, 0);

	/*  This will force an initial redraw/resynch:  */
	d->update_x1 = 0;
	d->update_x2 = d->max_x - 1;
	d->update_y1 = 0;
	d->update_y2 = d->max_y - 1;
	d->modified = 1;

	machine_add_tickfunction(machine, dev_vga_tick, d, VGA_TICK_SHIFT);

	register_reset(d);

	vga_update_cursor(machine, d);
}

