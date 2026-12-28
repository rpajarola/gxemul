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
 *  COMMENT: Brooktree BT459, used by TURBOchannel graphics cards
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "devices.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "display.h"

#include "thirdparty/bt459.h"




/*  #define BT459_DEBUG  */
/*  #define WITH_CURSOR_DEBUG  */
#define BT459_TICK_SHIFT	14

/*  Vertical retrace rate of the PMAG-BA (approximately):  */
#define	BT459_BA_RETRACE_HZ	72

/*
 *  Signature analysis: the feedback taps of the 24-bit shift register
 *  (red is bits 0-7, green 8-15, blue 16-23), and for how many frames
 *  after the last access to the test or signature registers the
 *  signature is kept up to date.
 */
#define	BT459_SIG_TAPS		0xd55554
#define	BT459_SIG_FRAMES	16

struct bt459_data {
	uint32_t	bt459_reg[DEV_BT459_NREGS];

	int		subsys;

	unsigned char	cur_addr_hi;
	unsigned char	cur_addr_lo;

	int		planes;
	int		type;

	/*  The vertical retrace interrupt, unless someone else (the
	    PMAGB-BA's SFB ASIC) has it:  */
	int		has_irq;
	struct interrupt irq;
	int		interrupts_enable;
	int		interrupt_time;
	int		interrupt_time_reset_value;

	int		cursor_x_add;
	int		cursor_y_add;

	int		need_to_redraw_whole_screen;

	int		need_to_update_cursor_shape;
	int		cursor_on;
	int		cursor_x;
	int		cursor_y;
	int		cursor_xsize;
	int		cursor_ysize;

	int		palette_sub_offset;	/*  0, 1, or 2  */

	/*
	 *  The overlay and cursor color registers are 24 bits wide, and
	 *  are accessed with three (r,g,b) cycles, like the color map.
	 *  bt459_reg[] holds the red component of the cursor colors.
	 */
	unsigned char	overlay_rgb[16][3];
	unsigned char	cursor_rgb[3][3];

	/*  Analog comparator result (test register bit D3):  */
	int		comparator_result;

	/*  Frames left to run the signature registers for (see above),
	    and whether someone else (the SFB ASIC) says when the vertical
	    retraces are:  */
	int		sig_frames_left;
	int		external_retrace;

	struct vfb_data *vfb_data;

	/*
	 *  There is one pointer to the framebuffer's RGB palette,
	 *  and then a local copy of the palette.  256 * 3 bytes (r,g,b).
	 *  The reason for this is that when we need to blank the screen
	 *  (ie video_on = 0), we can set the framebuffer's palette to all
	 *  zeroes, but keep our own copy intact, to be reused later again
	 *  when the screen is unblanked.
	 */
	int		video_on;
	unsigned char	*rgb_palette;		/*  256 * 3 (r,g,b)  */
	unsigned char	local_rgb_palette[256 * 3];
};


/*
 *  bt459_update_X_cursor():
 *
 *  This routine takes the color values in the cursor RAM area, and put them
 *  in the framebuffer window's cursor_pixels.
 *
 *  d->cursor_xsize and ysize are also updated.
 */
static void bt459_update_X_cursor(struct cpu *cpu, struct bt459_data *d)
{
	int i, x,y, xmax=-1, ymax=-1;
	int bw_only = 1;

	/*  First, let's calculate the size of the cursor:  */
	for (y=0; y<64; y++)
		for (x=0; x<64; x+=4) {
			int reg = BT459_REG_CRAM_BASE + y*16 + x/4;
			unsigned char data = d->bt459_reg[reg];

			if (data && y > ymax)
				ymax = y;

			for (i=0; i<4; i++) {
				int color = (data >> (6-2*i)) & 3;
				if (color != 0 && x + i > xmax)
					xmax = x + i;
				if (color != 0 && color != 3)
					bw_only = 0;
			}
		}

	if (xmax < 0 || ymax < 0) {
		d->cursor_xsize = 0;
		d->cursor_ysize = 0;
	} else {
		d->cursor_xsize = xmax + 1;
		d->cursor_ysize = ymax + 1;
	}

	/*
	 *  The 'bw_only' hack is because it is nicer to have the b/w
	 *  text cursor invert whatever it is standing on, not just overwrite
	 *  it with a big white box.
	 *
	 *  The following seems to work with NetBSD/OpenBSD/Ultrix/Sprite:
	 *	0 = transparent, 1 and 2 = use the color specified by
	 *	BT459_REG_CCOLOR_2, 3 = reverse of color 1/2.
	 */

	if (d->vfb_data->fb_window != NULL && d->cursor_xsize > 0 && d->cursor_ysize > 0) {
		struct fb_window *win = d->vfb_data->fb_window;

		for (y=0; y<CURSOR_MAXY; y++)
			for (x=0; x<CURSOR_MAXX; x++)
				win->cursor_pixels[y][x] =
				    CURSOR_COLOR_TRANSPARENT;

		for (y=0; y<=ymax; y++) {
			for (x=0; x<=xmax; x+=4) {
				int reg = BT459_REG_CRAM_BASE + y*16 + x/4;
				unsigned char data = d->bt459_reg[reg];

				for (i=0; i<4; i++) {
					int color = (data >> (6-2*i)) & 3;
					int pixelvalue;

					if (bw_only) {
						if (color)
							pixelvalue =
							    CURSOR_COLOR_INVERT;
						else
							pixelvalue =
							    CURSOR_COLOR_TRANSPARENT;
					} else {
						pixelvalue =
						    CURSOR_COLOR_TRANSPARENT;
						switch (color) {
						case 1:
						case 2:	pixelvalue = (d->
							    bt459_reg[
							    BT459_REG_CCOLOR_2]
							    >> 4) & 0xf;
							break;
						case 3:	pixelvalue = 15 -
							    ((d->bt459_reg[
							    BT459_REG_CCOLOR_2]
							    >> 4) & 0xf);
							break;
						}
					}

					if (x + i < CURSOR_MAXX)
						win->cursor_pixels[y][x+i] =
						    pixelvalue;
#ifdef WITH_CURSOR_DEBUG
printf("%i", color);
#endif
				}
			}
#ifdef WITH_CURSOR_DEBUG
printf("\n");
#endif
		}
#ifdef WITH_CURSOR_DEBUG
printf("color 1,2,3 = 0x%02x, 0x%02x, 0x%02x\n",
    d->bt459_reg[BT459_REG_CCOLOR_1],
    d->bt459_reg[BT459_REG_CCOLOR_2],
    d->bt459_reg[BT459_REG_CCOLOR_3]);
printf("\n");
#endif
		/*
		 *  Make sure the cursor is redrawn, if it is on:
		 *
		 *  How does this work? Well, 0 is off, and non-zero is on,
		 *  but if the old and new differ, the cursor is redrawn.
		 *  (Hopefully this will "never" overflow.)
		 */
		if (d->cursor_on)
			d->cursor_on ++;
	}
}


/*
 *  bt459_update_cursor_position():
 */
static void bt459_update_cursor_position(struct bt459_data *d,
	int old_cursor_on)
{
	int new_cursor_x = (d->bt459_reg[BT459_REG_CXLO] & 255) +
	    ((d->bt459_reg[BT459_REG_CXHI] & 255) << 8) - d->cursor_x_add;
	int new_cursor_y = (d->bt459_reg[BT459_REG_CYLO] & 255) +
	    ((d->bt459_reg[BT459_REG_CYHI] & 255) << 8) - d->cursor_y_add;

	if (new_cursor_x != d->cursor_x || new_cursor_y != d->cursor_y ||
	    d->cursor_on != old_cursor_on) {
		int on;

		d->cursor_x = new_cursor_x;
		d->cursor_y = new_cursor_y;

		debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
		    "cursor = %03i,%03i\n", d->cursor_x, d->cursor_y);

		on = d->cursor_on;
		if (d->cursor_xsize == 0 || d->cursor_ysize == 0)
			on = 0;

		dev_fb_setcursor(d->vfb_data, d->cursor_x, d->cursor_y,
		    on, d->cursor_xsize, d->cursor_ysize);
	}
}


/*
 *  bt459_comparator():
 *
 *  The test register's analog comparator compares the DAC outputs to each
 *  other, or to a 150 mV reference: its noninverting input is the red (D7)
 *  or green (D6) output, and its inverting input the blue output (D5) or
 *  the reference (D4). An input with nothing selected is at 0 V. The
 *  result is latched at the left edge of the 64x64 cursor, on each of its
 *  scan lines; this uses the last one. Returns 1 if the result (bit D3) is
 *  set, 0 if not. If the cursor is not on the screen, the previous result
 *  is kept.
 */
static int bt459_comparator(struct bt459_data *d)
{
	struct vfb_data *fb = d->vfb_data;
	int x = d->cursor_x, y = d->cursor_y + 63;
	int sel = (d->bt459_reg[BT459_REG_TEST] >> 4) & 0xf;
	int pedestal = d->bt459_reg[BT459_REG_CMD2] & 0x40;
	int c, ccr = d->bt459_reg[BT459_REG_CCR];
	unsigned char *rgb;
	int level[3], plus, minus, i;

	/*
	 *  On the PMAGB-BA, the result is that of a pixel to the left of the
	 *  cursor, as if through a pipeline delay of four load cycles. (The
	 *  option ROM's patt test needs one at least 9 pixels to the left.)
	 */
	if (d->type == BT459_BBA)
		x -= 16;

	if (d->planes != 8 || x < 0 || y < 0 || x >= fb->visible_xsize ||
	    y >= fb->visible_ysize)
		return d->comparator_result;

	/*  Cursor pixel (plane 1 = odd bits), or the pixel below it:  */
	c = (d->bt459_reg[BT459_REG_CRAM_BASE + 63 * 16] >> 6) & 3;
	if (!(ccr & 0x80))
		c &= 1;
	if (!(ccr & 0x40))
		c &= 2;

	if (c != 0)
		rgb = d->cursor_rgb[c - 1];
	else
		rgb = d->local_rgb_palette + 3 * (fb->framebuffer[
		    y * fb->bytes_per_line + x] &
		    d->bt459_reg[BT459_REG_PRM]);

	/*
	 *  DAC output levels in mV, with or without the 7.5 IRE pedestal.
	 *  With sync enabled, the green output also carries the 40 IRE sync
	 *  level. (The PMAG-BA ROM's diagnostics depend on that.)
	 */
	for (i=0; i<3; i++)
		level[i] = pedestal? 54 + rgb[i] * 660 / 255 :
		    rgb[i] * 714 / 255;
	if (d->bt459_reg[BT459_REG_CMD2] & 0x80)
		level[1] += 286;

	plus = sel & 8? level[0] : sel & 4? level[1] : 0;
	minus = sel & 2? level[2] : sel & 1? 150 : 0;
	d->comparator_result = plus > minus;

	return d->comparator_result;
}


/*
 *  bt459_cursor_pixel():
 *
 *  Returns the cursor color (1-3) that the 64x64 cursor and the cross hair
 *  cursor give the pixel at x,y on the screen, or 0 if neither covers it.
 *  The cursor (x,y) registers say where the 64x64 cursor's pixel (31,31)
 *  is, which is also where the cross hair lines cross. The cross hair is
 *  1, 3, 5 or 7 pixels thick, and only within its window, which is 8
 *  pixels (with 4:1 multiplexing; 2 with 1:1, 10 with 5:1) wider and 2
 *  lines higher than the width and height registers say. The window (x,y)
 *  registers count from 32 pixels further to the left and 32 lines
 *  further up than the cursor (x,y) registers. In the 64x64 cursor's
 *  area, the two are ORed or XORed (cursor command register bit D3).
 */
static int bt459_cursor_pixel(struct bt459_data *d, int x, int y)
{
	int ccr = d->bt459_reg[BT459_REG_CCR];
	int c = 0, hair, dx = x - d->cursor_x, dy = y - d->cursor_y;

	if (ccr & 0xc0 && dx >= 0 && dx < 64 && dy >= 0 && dy < 64) {
		c = (d->bt459_reg[BT459_REG_CRAM_BASE + dy * 16 + dx / 4]
		    >> (6 - 2 * (dx & 3))) & 3;
		if (!(ccr & 0x80))
			c &= 1;
		if (!(ccr & 0x40))
			c &= 2;
	}

	hair = (ccr >> 4) & 3;
	if (hair) {
		int mux = (d->bt459_reg[BT459_REG_CMD0] >> 6) & 3;
		int r = (ccr >> 1) & 3;
		int wx = (d->bt459_reg[BT459_REG_WXLO] & 0xff) +
		    ((d->bt459_reg[BT459_REG_WXHI] & 0xf) << 8) -
		    d->cursor_x_add - 1;
		int wy = (d->bt459_reg[BT459_REG_WYLO] & 0xff) +
		    ((d->bt459_reg[BT459_REG_WYHI] & 0xf) << 8) -
		    d->cursor_y_add - 1;
		int ww = (d->bt459_reg[BT459_REG_WWLO] & 0xff) +
		    ((d->bt459_reg[BT459_REG_WWHI] & 0xf) << 8) +
		    (mux == 2? 2 : (mux == 3? 10 : 8));
		int wh = (d->bt459_reg[BT459_REG_WHLO] & 0xff) +
		    ((d->bt459_reg[BT459_REG_WHHI] & 0xf) << 8) + 2;

		if (x < wx || x >= wx + ww || y < wy || y >= wy + wh ||
		    ((dx < 31 - r || dx > 31 + r) &&
		    (dy < 31 - r || dy > 31 + r)))
			hair = 0;
	}

	return ccr & 0x08? c | hair : c ^ hair;
}


/*
 *  bt459_signature():
 *
 *  Runs the signature registers over the frame that was just displayed.
 *  Called at each vertical retrace, while someone uses them.
 *
 *  While the video is not blanked, the red, green and blue signature
 *  registers (0x20c-0x20e) are one 24-bit linear feedback shift register,
 *  red being bits 0-7, green 8-15, and blue 16-23. On each pixel it
 *  samples, bit n gets the XNOR of bit n-1 and bit n of the color that
 *  goes to the DACs (the 24 bits from the color palette, or a cursor or
 *  overlay color), and bit 0 gets the XNOR of color bit 0 and the XOR of
 *  bits 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22 and 23 ("Figure 16" of the
 *  Bt459 data sheet; that the inputs are complemented is not in the data
 *  sheet, but it gives the signatures the DEC 3000 console's HX tests
 *  expect). With 4:1 or 5:1 multiplexing, only one pixel of each load
 *  group is sampled: pixel A, B, C, D or E, as in test register bits
 *  D2-D0. The guest writes a seed into the registers during a blanking
 *  interval and reads the signature in a later one.
 *
 *  Overlays other than overlay color 0, blinking and panning are not
 *  done. In data strobe mode (command register 2 bit D0), the registers
 *  are left alone.
 */
static void bt459_signature(struct bt459_data *d)
{
	struct vfb_data *fb = d->vfb_data;
	uint32_t color[256], ccolor[4], sig, fbits;
	int i, x, y, stride, phase, prm, cy1, cy2, hair, r;
	int mux = (d->bt459_reg[BT459_REG_CMD0] >> 6) & 3;
	int ccr = d->bt459_reg[BT459_REG_CCR];

	if (d->planes != 8 || fb->framebuffer == NULL ||
	    d->bt459_reg[BT459_REG_CMD2] & 1)
		return;

	stride = mux == 2? 1 : (mux == 3? 5 : 4);
	phase = stride == 1? 0 : d->bt459_reg[BT459_REG_TEST] & 7;
	if (phase >= stride)
		return;

	/*  The color for each pixel value and cursor color, complemented:  */
	prm = d->bt459_reg[BT459_REG_PRM] & 0xff;
	for (i=0; i<256; i++) {
		unsigned char *rgb = d->local_rgb_palette + 3 * (i & prm);
		if (d->bt459_reg[BT459_REG_CMD0] & 0x20)
			rgb = d->overlay_rgb[0];
		color[i] = ~(rgb[0] | (rgb[1] << 8) | (rgb[2] << 16));
	}
	for (i=1; i<4; i++)
		ccolor[i] = ~(d->cursor_rgb[i-1][0] |
		    (d->cursor_rgb[i-1][1] << 8) |
		    (d->cursor_rgb[i-1][2] << 16));

	/*  The lines where the 64x64 cursor may be, and the cross hair's
	    lines and columns (the window clips them further):  */
	cy1 = d->cursor_y;  cy2 = d->cursor_y + 63;
	if (!(ccr & 0xc0))
		cy2 = -1;
	hair = ccr & 0x30;
	r = (ccr >> 1) & 3;

	sig = (d->bt459_reg[BT459_REG_RSIG] & 0xff) |
	    ((d->bt459_reg[BT459_REG_GSIG] & 0xff) << 8) |
	    ((d->bt459_reg[BT459_REG_BSIG] & 0xff) << 16);

	for (y=0; y<fb->visible_ysize; y++) {
		unsigned char *p = fb->framebuffer + y * fb->bytes_per_line;
		int dy = y - d->cursor_y - 31;
		int whole_line = (y >= cy1 && y <= cy2) ||
		    (hair && dy >= -r && dy <= r);

		for (x=phase; x<fb->visible_xsize; x+=stride) {
			uint32_t c = color[p[x]];
			int dx = x - d->cursor_x - 31;

			if (whole_line || (hair && dx >= -r && dx <= r)) {
				int ci = bt459_cursor_pixel(d, x, y);
				if (ci != 0)
					c = ccolor[ci];
			}

			fbits = sig & BT459_SIG_TAPS;
			fbits ^= fbits >> 16;
			fbits ^= fbits >> 8;
			fbits ^= fbits >> 4;
			fbits ^= fbits >> 2;
			fbits ^= fbits >> 1;
			sig = (((sig << 1) | (fbits & 1)) ^ c) & 0xffffff;
		}
	}

	d->bt459_reg[BT459_REG_RSIG] = sig & 0xff;
	d->bt459_reg[BT459_REG_GSIG] = (sig >> 8) & 0xff;
	d->bt459_reg[BT459_REG_BSIG] = sig >> 16;
}


/*
 *  bt459_vretrace():
 *
 *  A vertical retrace.
 */
static void bt459_vretrace(struct bt459_data *d)
{
	if (d->sig_frames_left > 0) {
		d->sig_frames_left --;
		bt459_signature(d);
	}
}


/*
 *  dev_bt459_vretrace():
 *
 *  A vertical retrace, as the framebuffer's video timing says. Once this
 *  is called, the Bt459's own tick no longer makes vertical retraces.
 */
void dev_bt459_vretrace(struct bt459_data *d)
{
	d->external_retrace = 1;
	bt459_vretrace(d);
}


DEVICE_TICK(bt459)
{
	struct bt459_data *d = (struct bt459_data *) extra;
	int old_cursor_on = d->cursor_on;

	if (d->need_to_update_cursor_shape) {
		d->need_to_update_cursor_shape = 0;
		bt459_update_X_cursor(cpu, d);
		bt459_update_cursor_position(d, old_cursor_on);
	}

	if (d->need_to_redraw_whole_screen) {
		d->vfb_data->update_x1 = 0;
		d->vfb_data->update_x2 = d->vfb_data->xsize - 1;
		d->vfb_data->update_y1 = 0;
		d->vfb_data->update_y2 = d->vfb_data->ysize - 1;
		d->need_to_redraw_whole_screen = 0;
	}

	/*
	 *  Vertical retrace interrupts. (This hack is kind of ugly.)
	 *  Once every 'interrupt_time_reset_value', the interrupt is
	 *  asserted. It is acked either manually (by someone reading
	 *  a normal BT459 register or the Interrupt ack register),
	 *  or after another tick has passed.  (This is to prevent
	 *  lockups from unhandled interrupts.)
	 */
	if (d->has_irq && d->type != BT459_PX && d->interrupts_enable) {
		d->interrupt_time --;
		if (d->interrupt_time < 0) {
			d->interrupt_time = d->interrupt_time_reset_value;
			bt459_vretrace(d);
			INTERRUPT_ASSERT(d->irq);
		} else
			INTERRUPT_DEASSERT(d->irq);
	} else if (!d->external_retrace && d->sig_frames_left > 0) {
		/*  Retraces without interrupts, at the same rate:  */
		d->interrupt_time --;
		if (d->interrupt_time < 0) {
			d->interrupt_time = d->interrupt_time_reset_value;
			bt459_vretrace(d);
		}
	}
}


DEVICE_ACCESS(bt459_irq)
{
	struct bt459_data *d = (struct bt459_data *) extra;
	// uint64_t idata = 0;
	uint64_t odata = 0;

//	if (writeflag == MEM_WRITE)
//		idata = memory_readmax64(cpu, data, len);

	debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG, "IRQ ack\n");

	d->interrupts_enable = 1;

	if (d->has_irq)
		INTERRUPT_DEASSERT(d->irq);

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


DEVICE_ACCESS(bt459)
{
	struct bt459_data *d = (struct bt459_data *) extra;
	uint64_t idata = 0, odata = 0;
	int btaddr, old_cursor_on = d->cursor_on, modified;

	idata = memory_readmax64(cpu, data, len);

	/*  The PMAG-BA and PMAGB-BA do not decode the higher address bits:  */
	if (d->type == BT459_BA || d->type == BT459_BBA)
		relative_addr &= 0xc;

	if (writeflag == MEM_WRITE)
		debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
		    "write to addr 0x%02x: 0x%08x\n",
		    (int)relative_addr, (int)idata);

	/*
	 *  Vertical retrace interrupts are acked either by
	 *  accessing a normal BT459 register, or the irq register,
	 *  or by simply "missing" it.
	 */
	if (d->has_irq)
		INTERRUPT_DEASSERT(d->irq);

	/*  ID register is read-only, should always be 0x4a or 0x4a4a4a:  */
	if (d->planes == 24)
		d->bt459_reg[BT459_REG_ID] = 0x4a4a4a;
	else if (d->type == BT459_BBA) {
		/*  The PMAGB-BA option ROM reads it from the low byte:  */
		d->bt459_reg[BT459_REG_ID] = 0x4a;
	} else {
		/*
		 *  TODO:  Is it really 0x4a, or 0x4a0000?
		 *  Ultrix panics with a "bad VDAC ID" message if 0x4a
		 *  is returned.
		 */
		d->bt459_reg[BT459_REG_ID] = 0x4a0000;
	}

	btaddr = ((d->cur_addr_hi << 8) + d->cur_addr_lo) % DEV_BT459_NREGS;

	/*  The signature registers are used (see bt459_signature()):  */
	if (relative_addr == 0x08 && btaddr >= BT459_REG_TEST &&
	    btaddr <= BT459_REG_BSIG)
		d->sig_frames_left = BT459_SIG_FRAMES;

	/*  Read from/write to the bt459:  */
	switch (relative_addr) {
	case 0x00:		/*  Low byte of address:  */
		if (writeflag == MEM_WRITE) {
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "write to Low Address Byte, 0x%02x\n", (int)idata);
			d->cur_addr_lo = idata;
			d->palette_sub_offset = 0;
		} else {
			odata = d->cur_addr_lo;
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "read from Low Address Byte: 0x%02x\n", (int)odata);
		}
		break;
	case 0x04:		/*  High byte of address:  */
		if (writeflag == MEM_WRITE) {
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "write to High Address Byte, 0x%02x\n", (int)idata);
			d->cur_addr_hi = idata;
			d->palette_sub_offset = 0;
		} else {
			odata = d->cur_addr_hi;
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "read from High Address Byte: 0x%02x\n", (int)odata);
		}
		break;
	case 0x08:		/*  Register access:  */
		if (writeflag == MEM_WRITE) {
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "write to BT459 register 0x%04x, value 0x%02x\n",
			    btaddr, (int)idata);
			if ((btaddr >= BT459_REG_CCOLOR_1 &&
			    btaddr <= BT459_REG_CCOLOR_3) ||
			    (btaddr >= 0x100 && btaddr <= 0x10f)) {
				/*  Overlay or cursor color, (r,g,b):  */
				unsigned char *rgb = btaddr < 0x110?
				    d->overlay_rgb[btaddr - 0x100] :
				    d->cursor_rgb[btaddr - BT459_REG_CCOLOR_1];
				rgb[d->palette_sub_offset] = idata;
				if (btaddr >= BT459_REG_CCOLOR_1 &&
				    d->palette_sub_offset == 0 &&
				    d->bt459_reg[btaddr] != (idata & 0xff)) {
					d->bt459_reg[btaddr] = idata & 0xff;
					d->need_to_update_cursor_shape = 1;
				}
				goto next_color_component;
			}

			modified = (d->bt459_reg[btaddr] != idata);
			d->bt459_reg[btaddr] = idata;

			switch (btaddr) {
			case BT459_REG_PRM:
				/*
				 *  NetBSD writes 0x00 to this register to
				 *  blank the screen (video off), and 0xff
				 *  to turn the screen on.
				 */
				switch (idata & 0xff) {
				case 0:	d->video_on = 0;
					memset(d->rgb_palette, 0, 256*3);
					d->need_to_redraw_whole_screen = 1;
					debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG, "video OFF\n");
					break;
				default:d->video_on = 1;
					memcpy(d->rgb_palette,
					    d->local_rgb_palette, 256*3);
					d->need_to_redraw_whole_screen = 1;
					debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG, "video ON\n");
				}
				break;
			case BT459_REG_CCR:
				/*  Cursor control register:  */
				switch (idata & 0xff) {
				case 0x00:	d->cursor_on = 0; break;
				case 0xc0:
				case 0xc1:	d->cursor_on = 1; break;
				default:
					debugmsg(d->subsys, "bt459", VERBOSITY_WARNING,
					    "unimplemented CCR value 0x%08x\n", (int)idata);
				}
				if (modified)
					d->need_to_update_cursor_shape = 1;
				break;
			default:
				if (btaddr < 0x100)
					debugmsg(d->subsys, "bt459", VERBOSITY_WARNING,
					    "write to BT459 register 0x%04x, value 0x%02x\n",
					    btaddr, (int)idata);
			}

			/*  Write to cursor bitmap:  */
			if (btaddr >= BT459_REG_CRAM_BASE && modified)
				d->need_to_update_cursor_shape = 1;
		} else {
			if ((btaddr >= BT459_REG_CCOLOR_1 &&
			    btaddr <= BT459_REG_CCOLOR_3) ||
			    (btaddr >= 0x100 && btaddr <= 0x10f)) {
				odata = btaddr < 0x110?
				    d->overlay_rgb[btaddr - 0x100]
				    [d->palette_sub_offset] :
				    d->cursor_rgb[btaddr - BT459_REG_CCOLOR_1]
				    [d->palette_sub_offset];
				goto next_color_component;
			}

			odata = d->bt459_reg[btaddr];

			if (btaddr == BT459_REG_TEST) {
				odata &= ~0x08;
				if ((odata & 0xf0) && bt459_comparator(d))
					odata |= 0x08;
			}

			/*  Perhaps this hack is not necessary:  */
			if (btaddr == BT459_REG_ID && len==1 &&
			    d->type != BT459_BBA)
				odata = (odata >> 16) & 255;

			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "read from BT459 register 0x%04x, value 0x%02x\n",
			    btaddr, (int)odata);
		}

		/*  Go to next register:  */
		d->cur_addr_lo ++;
		if (d->cur_addr_lo == 0)
			d->cur_addr_hi ++;
		break;
	case 0xc:		/*  Color map:  */
		if (writeflag == MEM_WRITE) {
			idata &= 255;
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "write to BT459 colormap 0x%04x subaddr %i, value 0x%02x\n",
			    btaddr, d->palette_sub_offset, (int)idata);

			if (btaddr < 0x100) {
				if (d->video_on &&
				    d->local_rgb_palette[(btaddr & 0xff) * 3
				    + d->palette_sub_offset] != idata)
					d->need_to_redraw_whole_screen = 1;

				/*
				 *  Actually, the palette should only be
				 *  updated after the third write,
				 *  but this should probably work fine too:
				 */
				d->local_rgb_palette[(btaddr & 0xff) * 3
				    + d->palette_sub_offset] = idata;

				if (d->video_on)
					d->rgb_palette[(btaddr & 0xff) * 3
					    + d->palette_sub_offset] = idata;
			}
		} else {
			if (btaddr < 0x100)
				odata = d->local_rgb_palette[(btaddr & 0xff)
				    * 3 + d->palette_sub_offset];
			debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
			    "read from BT459 colormap 0x%04x subaddr %i, value 0x%02x\n",
			    btaddr, d->palette_sub_offset, (int)odata);
		}

next_color_component:
		d->palette_sub_offset ++;
		if (d->palette_sub_offset >= 3) {
			d->palette_sub_offset = 0;

			d->cur_addr_lo ++;
			if (d->cur_addr_lo == 0)
				d->cur_addr_hi ++;
		}

		break;
	default:
		if (writeflag == MEM_WRITE) {
			debugmsg(d->subsys, "bt459", VERBOSITY_WARNING,
			    "unimplemented write to address 0x%x, data=0x%02x\n",
			    (int)relative_addr, (int)idata);
		} else {
			debugmsg(d->subsys, "bt459", VERBOSITY_WARNING,
			    "unimplemented read from address 0x%x\n",
			    (int)relative_addr);
		}
	}


	bt459_update_cursor_position(d, old_cursor_on);

	if (writeflag == MEM_READ) {
		memory_writemax64(cpu, data, len, odata);
		debugmsg(d->subsys, "bt459", VERBOSITY_DEBUG,
		    "read from addr 0x%02x: 0x%08x\n",
		    (int)relative_addr, (int)odata);
	}

	return 1;
}


/*
 *  dev_bt459_init():
 */
struct bt459_data *dev_bt459_init(struct machine *machine,
	struct memory *mem, uint64_t baseaddr, uint64_t baseaddr_irq,
	struct vfb_data *vfb_data, int planes, const char *irq_path, int type)
{
	struct bt459_data *d;

	CHECK_ALLOCATION(d = (struct bt459_data *) malloc(sizeof(struct bt459_data)));
	memset(d, 0, sizeof(struct bt459_data));

	if (irq_path != NULL) {
		INTERRUPT_CONNECT(irq_path, d->irq);
		d->has_irq = 1;
	}

	d->vfb_data     = vfb_data;
	d->subsys       = debugmsg_register_subsystem("bt459");
	d->rgb_palette  = vfb_data->rgb_palette;
	d->planes       = planes;
	d->type		= type;
	d->cursor_x     = -1;
	d->cursor_y     = -1;
	d->cursor_xsize = d->cursor_ysize = 0;	/*  anything  */
	d->video_on     = 1;

	/*
	 *  These offsets are based on those mentioned in NetBSD,
	 *  and then adjusted to look good with both NetBSD and
	 *  Ultrix:
	 */
	switch (d->type) {
	case BT459_PX:
		d->cursor_x_add = 370;
		d->cursor_y_add =  37;
		break;
	case BT459_BA:
		d->cursor_x_add = 220;
		d->cursor_y_add =  35;
		break;
	case BT459_BBA:
		if (vfb_data->xsize == 1280) {
			/*  1280x1024:  */
			d->cursor_x_add = 368;
			d->cursor_y_add =  38;
		} else {
			/*  1024x864:  */
			d->cursor_x_add = 220;
			d->cursor_y_add =  35;
		}
		break;
	}

	d->interrupt_time_reset_value = 500;

	/*
	 *  The PMAG-BA option ROM's diagnostics expect vertical retrace
	 *  interrupts at the real rate. The PMAG-BA also mirrors the four
	 *  BT459 ports throughout the 1 MB at baseaddr, and the PMAGB-BA
	 *  throughout 256 KB.
	 */
	if (d->type == BT459_BA) {
		d->interrupt_time_reset_value = machine->emulated_hz /
		    (BT459_BA_RETRACE_HZ << BT459_TICK_SHIFT);
		if (d->interrupt_time_reset_value < 1)
			d->interrupt_time_reset_value = 1;
	}

	memory_device_register(mem, "bt459", baseaddr, d->type == BT459_BA?
	    0x100000 : d->type == BT459_BBA? 0x40000 : DEV_BT459_LENGTH,
	    dev_bt459_access, (void *)d, DM_DEFAULT, NULL);

	if (baseaddr_irq != 0)
		memory_device_register(mem, "bt459_irq", baseaddr_irq, 0x10000,
		    dev_bt459_irq_access, (void *)d, DM_DEFAULT, NULL);

	machine_add_tickfunction(machine, dev_bt459_tick, d,
	    BT459_TICK_SHIFT);

	return d;
}

