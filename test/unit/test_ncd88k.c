/*
 *  Unit tests for NCD 19c / MCX board components (src/devices/dev_ncd88k.c):
 *   - 93C66 16-bit Microwire serial EEPROM (including write-busy/ready cycle)
 *   - NCD88K 5-slot / 10-bank dynamic RAM controller (single/double-sided
 *     SIMMs, window sizing, mirroring, open-bus gaps, reset)
 *   - PS/2 AT keyboard byte-level state machine
 */

#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "dev_ncd88k.h"
#include "machine_config.h"
#include "memory.h"
#include "unit.h"


/*****************************************************************************
 *  93C66 Microwire bit-banging helpers
 */

static void ee_clock_bit(struct eeprom93c66 *e, int bit)
{
	ncd88k_eeprom93c66_write_pins(e, 1, 0, bit);
	ncd88k_eeprom93c66_write_pins(e, 1, 1, bit);
	ncd88k_eeprom93c66_write_pins(e, 1, 0, bit);
}

static void ee_send_cmd(struct eeprom93c66 *e, int op2, int addr8)
{
	int i;

	/*  CS low -> high, then start bit (1), 2-bit opcode, 8-bit address:  */
	ncd88k_eeprom93c66_write_pins(e, 0, 0, 0);
	ncd88k_eeprom93c66_write_pins(e, 1, 0, 0);
	ee_clock_bit(e, 1);
	ee_clock_bit(e, (op2 >> 1) & 1);
	ee_clock_bit(e, op2 & 1);
	for (i = 7; i >= 0; i--)
		ee_clock_bit(e, (addr8 >> i) & 1);
}

static void ee_send_u16(struct eeprom93c66 *e, uint16_t val)
{
	int i;

	for (i = 15; i >= 0; i--)
		ee_clock_bit(e, (val >> i) & 1);
}

static uint16_t ee_read_u16_cont(struct eeprom93c66 *e)
{
	uint16_t val = 0;
	int i;

	for (i = 0; i < 16; i++) {
		ee_clock_bit(e, 0);
		val = (uint16_t) ((val << 1) |
		    (uint16_t) ncd88k_eeprom93c66_do(e));
	}
	return val;
}

static uint16_t ee_read_word(struct eeprom93c66 *e, int addr)
{
	uint16_t v;

	ee_send_cmd(e, 2, addr);
	CHECK_EQ(ncd88k_eeprom93c66_do(e), 0);	/*  dummy 0 bit after addr  */
	v = ee_read_u16_cont(e);
	ncd88k_eeprom93c66_write_pins(e, 0, 0, 0);
	return v;
}

static void ee_ewen(struct eeprom93c66 *e)
{
	ee_send_cmd(e, 0, 0xc0);
	ncd88k_eeprom93c66_write_pins(e, 0, 0, 0);
}

static void ee_ewds(struct eeprom93c66 *e)
{
	ee_send_cmd(e, 0, 0x00);
	ncd88k_eeprom93c66_write_pins(e, 0, 0, 0);
}


static void test_eeprom93c66_rw_and_busy(void)
{
	struct eeprom93c66 e;

	ncd88k_eeprom93c66_init(&e);
	CHECK_EQ(ncd88k_eeprom93c66_do(&e), 1);
	CHECK_EQ(ee_read_word(&e, 0x00), 0xffff);
	CHECK_EQ(ee_read_word(&e, 0xff), 0xffff);

	/*  Write while EWDS (write-protected) must be ignored & not busy:  */
	ee_send_cmd(&e, 1, 0x05);
	ee_send_u16(&e, 0x1234);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(e.busy, 0);
	CHECK_EQ(ee_read_word(&e, 0x05), 0xffff);

	/*  EWEN, then WRITE word 0x05 = 0xabcd:  */
	ee_ewen(&e);
	ee_send_cmd(&e, 1, 0x05);
	ee_send_u16(&e, 0xabcd);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(e.busy, 1);

	/*  Raise CS while busy -> DO must drive 0 (BUSY):  */
	ncd88k_eeprom93c66_write_pins(&e, 1, 0, 0);
	CHECK_EQ(ncd88k_eeprom93c66_do(&e), 0);

	/*  Complete self-timed write cycle -> DO rises to 1 (READY):  */
	ncd88k_eeprom93c66_finish_write(&e);
	CHECK_EQ(e.busy, 0);
	CHECK_EQ(ncd88k_eeprom93c66_do(&e), 1);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);

	CHECK_EQ(ee_read_word(&e, 0x05), 0xabcd);
	CHECK_EQ(ee_read_word(&e, 0x04), 0xffff);

	/*  ERASE word 0x05 -> back to 0xffff with busy cycle:  */
	ee_send_cmd(&e, 3, 0x05);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(e.busy, 1);
	ncd88k_eeprom93c66_finish_write(&e);
	CHECK_EQ(ee_read_word(&e, 0x05), 0xffff);

	/*  WRAL writes all 256 words, ERAL erases all 256 words:  */
	ee_send_cmd(&e, 0, 0x40);
	ee_send_u16(&e, 0x5aa5);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(e.busy, 1);
	ncd88k_eeprom93c66_finish_write(&e);
	CHECK_EQ(ee_read_word(&e, 0x00), 0x5aa5);
	CHECK_EQ(ee_read_word(&e, 0x7f), 0x5aa5);
	CHECK_EQ(ee_read_word(&e, 0xff), 0x5aa5);

	ee_send_cmd(&e, 0, 0x80);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(e.busy, 1);
	ncd88k_eeprom93c66_finish_write(&e);
	CHECK_EQ(ee_read_word(&e, 0x00), 0xffff);
	CHECK_EQ(ee_read_word(&e, 0xff), 0xffff);

	/*  EWDS re-protects:  */
	ee_ewds(&e);
	ee_send_cmd(&e, 1, 0x00);
	ee_send_u16(&e, 0x0001);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);
	CHECK_EQ(ee_read_word(&e, 0x00), 0xffff);
}

static void test_eeprom93c66_sequential_wrap(void)
{
	struct eeprom93c66 e;
	uint16_t w0, w1;

	ncd88k_eeprom93c66_init(&e);
	e.data[0xff] = 0x1357;
	e.data[0x00] = 0x2468;

	ee_send_cmd(&e, 2, 0xff);
	w0 = ee_read_u16_cont(&e);
	w1 = ee_read_u16_cont(&e);
	ncd88k_eeprom93c66_write_pins(&e, 0, 0, 0);

	CHECK_EQ(w0, 0x1357);
	CHECK_EQ(w1, 0x2468);
}


/*****************************************************************************
 *  NCD88K Dynamic RAM Controller tests
 */

static void test_ram_slots_and_mapping(void)
{
	/*  Slot 0: 8M double-sided (2x4M), Slot 3: 4M single-sided, Slot 4: 2M
	    double-sided (2x1M).  */
	const uint32_t slots[5] = {
		0x00800000U, 0, 0, 0x00400000U, 0x00200000U
	};
	struct ncd88k_ram r;
	uint8_t wr[4] = { 0xde, 0xad, 0xbe, 0xef };
	uint8_t wr2[4] = { 0xca, 0xfe, 0xba, 0xbe };
	uint8_t rd[4];

	ncd88k_ram_init(&r, slots);

	/*  Verify single-sided vs double-sided bank allocation:  */
	CHECK_EQ(r.bank[0].size, 0x00400000U);
	CHECK_EQ(r.bank[1].size, 0x00400000U);
	CHECK_EQ(r.bank[2].size, 0U);
	CHECK_EQ(r.bank[6].size, 0x00400000U);
	CHECK_EQ(r.bank[7].size, 0U);
	CHECK_EQ(r.bank[8].size, 0x00100000U);
	CHECK_EQ(r.bank[9].size, 0x00100000U);

	/*  Before mapping, reads are open-bus (0xff, returns false):  */
	memset(rd, 0, sizeof(rd));
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE, rd, 4, MEM_READ), false);
	CHECK_EQ(rd[0], 0xff);
	CHECK_EQ(rd[3], 0xff);

	/*  Map Data bank 0 at +0 (ws0=2 -> 4M) and bank 1 at +4M (ws1=2 -> 4M):
	    reg 0: offset = (4M >> 10) = 0x1000, ws0=2 (<<18), ws1=2 (<<20).  */
	CHECK_EQ(ncd88k_ram_ctrl_w(&r,
	    (0U << 22) | (2U << 20) | (2U << 18) | 0x1000U), true);
	/*  Duplicate write returns false (no remap needed):  */
	CHECK_EQ(ncd88k_ram_ctrl_w(&r,
	    (0U << 22) | (2U << 20) | (2U << 18) | 0x1000U), false);

	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE + 0x100, wr, 4, MEM_WRITE),
	    true);
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE + 0x00400100U, wr2, 4,
	    MEM_WRITE), true);

	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE + 0x100, rd, 4, MEM_READ),
	    true);
	CHECK_EQ(memcmp(rd, wr, 4), 0);
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE + 0x00400100U, rd, 4,
	    MEM_READ), true);
	CHECK_EQ(memcmp(rd, wr2, 4), 0);

	/*  Map Code bank 8 (1 MB) in a 4 MB window at +4M (reg 6, ws1=2,
	    offset=0x1000) and verify mirroring across 1 MB boundaries:  */
	CHECK_EQ(ncd88k_ram_ctrl_w(&r,
	    (6U << 22) | (2U << 20) | 0x1000U), true);
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_CODE_BASE + 0x00400040U, wr, 4,
	    MEM_WRITE), true);
	memset(rd, 0, sizeof(rd));
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_CODE_BASE + 0x00500040U, rd, 4,
	    MEM_READ), true);
	CHECK_EQ(memcmp(rd, wr, 4), 0);

	/*  Reset unmaps all banks back to open bus:  */
	ncd88k_ram_reset(&r);
	CHECK_EQ(ncd88k_ram_rw(&r, NCD88K_DATA_BASE + 0x100, rd, 4, MEM_READ),
	    false);
	CHECK_EQ(rd[0], 0xff);

	ncd88k_ram_destroy(&r);
}


/*****************************************************************************
 *  PS/2 AT Keyboard state machine tests
 */

static uint8_t kbd_pop(struct ncd88k_kbd *k)
{
	uint8_t b;

	CHECK_EQ(k->rx_ready, true);
	b = ncd88k_kbd_read_data(k);
	ncd88k_kbd_ack_rx(k);
	return b;
}

static void test_kbd_protocol(void)
{
	struct ncd88k_kbd k;

	ncd88k_kbd_init(&k);
	CHECK_EQ(k.rx_ready, false);
	CHECK_EQ(k.tx_done, false);
	CHECK_EQ(k.scancode_set, 2);

	/*  Reset (0xff) -> ACK (0xfa), BAT OK (0xaa):  */
	ncd88k_kbd_host_write(&k, 0xff);
	CHECK_EQ(k.tx_done, true);
	ncd88k_kbd_ack_tx(&k);
	CHECK_EQ(k.tx_done, false);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(kbd_pop(&k), 0xaa);
	CHECK_EQ(k.rx_ready, false);

	/*  Identify (0xf2) -> ACK, 0xab, 0x83:  */
	ncd88k_kbd_host_write(&k, 0xf2);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(kbd_pop(&k), 0xab);
	CHECK_EQ(kbd_pop(&k), 0x83);
	CHECK_EQ(k.rx_ready, false);

	/*  Echo (0xee) -> 0xee:  */
	ncd88k_kbd_host_write(&k, 0xee);
	CHECK_EQ(kbd_pop(&k), 0xee);

	/*  Set scancode set 3 (0xf0 0x03) and query it (0xf0 0x00):  */
	ncd88k_kbd_host_write(&k, 0xf0);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	ncd88k_kbd_host_write(&k, 0x03);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(k.scancode_set, 3);

	ncd88k_kbd_host_write(&k, 0xf0);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	ncd88k_kbd_host_write(&k, 0x00);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(kbd_pop(&k), 0x03);

	/*  Disable/enable scanning & set defaults:  */
	ncd88k_kbd_host_write(&k, 0xf5);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(k.scanning, false);

	ncd88k_kbd_host_write(&k, 0xf4);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(k.scanning, true);

	ncd88k_kbd_host_write(&k, 0xf6);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(k.scancode_set, 2);
}

static void feed_str(struct ncd88k_kbd *k, const char *s)
{
	while (*s != '\0')
		ncd88k_kbd_feed_key(k, (unsigned char) *s++, 1000, 500);
}

static void test_kbd_set2_and_set3_translation(void)
{
	struct ncd88k_kbd k;

	ncd88k_kbd_init(&k);

	/*  Set 2: 'A' -> LShift make, 'a' make, 'a' break, LShift break:  */
	ncd88k_kbd_feed_key(&k, 'A', 1000, 500);
	CHECK_EQ(kbd_pop(&k), 0x12);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x12);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 2: Left arrow (ESC [ D) -> E0 6B / E0 F0 6B:  */
	feed_str(&k, "\x1b[D");
	CHECK_EQ(kbd_pop(&k), 0xe0);
	CHECK_EQ(kbd_pop(&k), 0x6b);
	CHECK_EQ(kbd_pop(&k), 0xe0);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x6b);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 2: Ctrl+C (0x03) -> LCtrl (0x14) + 'c' (0x21):  */
	ncd88k_kbd_feed_key(&k, 0x03, 1000, 500);
	CHECK_EQ(kbd_pop(&k), 0x14);
	CHECK_EQ(kbd_pop(&k), 0x21);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x21);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x14);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 2: F1 (ESC O P) -> 0x05 / F0 05:  */
	feed_str(&k, "\x1bOP");
	CHECK_EQ(kbd_pop(&k), 0x05);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x05);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 2: lone ESC flushes to 0x76 / F0 76:  */
	ncd88k_kbd_feed_key(&k, 0x1b, 1000, 500);
	CHECK_EQ(k.rx_ready, false);
	ncd88k_kbd_flush_esc(&k);
	CHECK_EQ(kbd_pop(&k), 0x76);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x76);
	CHECK_EQ(k.rx_ready, false);

	/*  Switch to Scancode Set 3 (as NCDware X11 does via 0xf0 0x03):  */
	ncd88k_kbd_host_write(&k, 0xf0);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	ncd88k_kbd_host_write(&k, 0x03);
	CHECK_EQ(kbd_pop(&k), 0xfa);
	CHECK_EQ(k.scancode_set, 3);

	/*  Set 3: Left arrow (ESC [ D) -> single-byte 0x61 / F0 61 (no E0):  */
	feed_str(&k, "\x1b[D");
	CHECK_EQ(kbd_pop(&k), 0x61);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x61);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 3: Up arrow (ESC [ A) -> 0x63 / F0 63:  */
	feed_str(&k, "\x1b[A");
	CHECK_EQ(kbd_pop(&k), 0x63);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x63);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 3: F1 (ESC O P) -> 0x07 / F0 07:  */
	feed_str(&k, "\x1bOP");
	CHECK_EQ(kbd_pop(&k), 0x07);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x07);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 3: Ctrl+C -> LCtrl (0x11) + 'c' (0x21):  */
	ncd88k_kbd_feed_key(&k, 0x03, 1000, 500);
	CHECK_EQ(kbd_pop(&k), 0x11);
	CHECK_EQ(kbd_pop(&k), 0x21);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x21);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x11);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 3: Alt+'a' (ESC [ 27 ; 3 ; 97 ~) -> LAlt (0x19) + 'a' (0x1c):  */
	feed_str(&k, "\x1b[27;3;97~");
	CHECK_EQ(kbd_pop(&k), 0x19);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x19);
	CHECK_EQ(k.rx_ready, false);

	/*  Set 3: lone ESC flushes to 0x08 / F0 08:  */
	ncd88k_kbd_feed_key(&k, 0x1b, 1000, 500);
	ncd88k_kbd_flush_esc(&k);
	CHECK_EQ(kbd_pop(&k), 0x08);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x08);
	CHECK_EQ(k.rx_ready, false);

	/*  CONSOLE_KEY_HOLD holds make until CONSOLE_KEY_UP sends break:  */
	ncd88k_kbd_feed_key(&k, CONSOLE_KEY_HOLD, 1000, 500);
	ncd88k_kbd_feed_key(&k, 'a', 1000, 500);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(k.rx_ready, false);
	ncd88k_kbd_feed_key(&k, CONSOLE_KEY_UP, 1000, 500);
	CHECK_EQ(kbd_pop(&k), 0xf0);
	CHECK_EQ(kbd_pop(&k), 0x1c);
	CHECK_EQ(k.rx_ready, false);
}

static void test_mouse_msc_encoding(void)
{
	uint8_t pkt[5];

	/*  Idle: active-low buttons = 0x87, zero deltas:  */
	ncd88k_mouse_encode_msc(pkt, 0, 0, 0);
	CHECK_EQ(pkt[0], 0x87);
	CHECK_EQ(pkt[1], 0x00);
	CHECK_EQ(pkt[2], 0x00);
	CHECK_EQ(pkt[3], 0x00);
	CHECK_EQ(pkt[4], 0x00);

	/*  Left button (bit 2 = 4), dx=+10, dy=+5 (down -> MSC -5):  */
	ncd88k_mouse_encode_msc(pkt, 10, 5, 4);
	CHECK_EQ(pkt[0], 0x83);
	CHECK_EQ(pkt[1], 10);
	CHECK_EQ((int8_t) pkt[2], -5);
	CHECK_EQ(pkt[3], 0);
	CHECK_EQ(pkt[4], 0);

	/*  Middle+Right (3), large negative deltas clamped to -127/+127:  */
	ncd88k_mouse_encode_msc(pkt, -200, -200, 3);
	CHECK_EQ(pkt[0], 0x84);
	CHECK_EQ((int8_t) pkt[1], -127);
	CHECK_EQ((int8_t) pkt[2], 127);
}

static void test_ncd88k_presets(void)
{
	const struct machine_preset *list = NULL;
	int n = machine_presets(&list);
	int found_19c = 0, found_mcx = 0;
	int i;

	for (i = 0; i < n; i++) {
		if (strcmp(list[i].type, "ncd88k") != 0)
			continue;
		char *err = NULL;
		struct machine_config *c = machine_config_parse(list[i].json,
		    NULL, &err);
		CHECK(c != NULL);
		CHECK(err == NULL);
		if (c != NULL) {
			CHECK_EQ(c->display, true);
			CHECK_EQ(c->net_nat, true);
			CHECK_EQ(c->prom_emulation, false);
			if (strcmp(list[i].model, "ncd19c") == 0)
				found_19c = 1;
			else if (strcmp(list[i].model, "ncdmcx") == 0)
				found_mcx = 1;
			machine_config_free(c);
		}
		free(err);
	}
	CHECK_EQ(found_19c, 1);
	CHECK_EQ(found_mcx, 1);
}


int main(void)
{
	test_eeprom93c66_rw_and_busy();
	test_eeprom93c66_sequential_wrap();
	test_ram_slots_and_mapping();
	test_kbd_protocol();
	test_kbd_set2_and_set3_translation();
	test_mouse_msc_encoding();
	test_ncd88k_presets();
	return unit_result();
}
