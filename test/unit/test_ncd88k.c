/*
 *  Unit tests for NCD 19c / MCX board components (src/devices/dev_ncd88k.c):
 *   - 93C66 16-bit Microwire serial EEPROM (including write-busy/ready cycle)
 *   - NCD88K 5-slot / 10-bank dynamic RAM controller (single/double-sided
 *     SIMMs, window sizing, mirroring, open-bus gaps, reset)
 *   - PS/2 AT keyboard byte-level state machine
 */

#include <string.h>

#include "dev_ncd88k.h"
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


int main(void)
{
	test_eeprom93c66_rw_and_busy();
	test_eeprom93c66_sequential_wrap();
	test_ram_slots_and_mapping();
	test_kbd_protocol();
	return unit_result();
}
