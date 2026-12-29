/*
 *  Unit tests for the Motorola MVME374 VMEbus Ethernet IPC Controller
 *  (src/devices/dev_mvme374.c).
 */

#include <string.h>

#include "dev_mvme374.h"
#include "memory.h"
#include "unit.h"

struct mock_mvme374_env {
	uint16_t	lance_rap;
	uint16_t	lance_csr[4];
	int		lance_resets;
};

static uint16_t mock_lance_reg(void *extra, int rap, int writeflag,
	uint16_t val)
{
	struct mock_mvme374_env *e = (struct mock_mvme374_env *) extra;
	if (rap) {
		if (writeflag == MEM_WRITE)
			e->lance_rap = val & 3;
		return e->lance_rap;
	}
	if (writeflag == MEM_WRITE)
		e->lance_csr[e->lance_rap] = val;
	return e->lance_csr[e->lance_rap];
}

static void mock_lance_reset(void *extra)
{
	struct mock_mvme374_env *e = (struct mock_mvme374_env *) extra;
	e->lance_resets++;
	e->lance_rap = 0;
	memset(e->lance_csr, 0, sizeof(e->lance_csr));
	e->lance_csr[0] = 0x0004;
}

static uint8_t mem_r8(struct mvme374_data *d, uint32_t off)
{
	uint8_t v = 0;
	CHECK_EQ(dev_mvme374_access(NULL, NULL, off, &v, 1, MEM_READ, d), 1);
	return v;
}

static uint16_t mem_r16(struct mvme374_data *d, uint32_t off)
{
	uint8_t b[2] = { 0, 0 };
	CHECK_EQ(dev_mvme374_access(NULL, NULL, off, b, 2, MEM_READ, d), 1);
	return (uint16_t) (((uint16_t) b[0] << 8) | b[1]);
}

static void mem_w8(struct mvme374_data *d, uint32_t off, uint8_t v)
{
	CHECK_EQ(dev_mvme374_access(NULL, NULL, off, &v, 1, MEM_WRITE, d), 1);
}

static void mem_w16(struct mvme374_data *d, uint32_t off, uint16_t v)
{
	uint8_t b[2] = { (uint8_t) (v >> 8), (uint8_t) v };
	CHECK_EQ(dev_mvme374_access(NULL, NULL, off, b, 2, MEM_WRITE, d), 1);
}

static void run_mbox(struct mvme374_data *d, uint16_t cmd, uint16_t arg)
{
	CHECK(mem_r16(d, MVME374_OFF_MBOX_READY) != 0);
	if (cmd == MVME374_MBOX_WRITE_RAP || cmd == MVME374_MBOX_WRITE_RDP)
		mem_w16(d, MVME374_OFF_MBOX_DATA, arg);
	mem_w16(d, MVME374_OFF_MBOX_CMD, cmd);
	mem_w16(d, MVME374_OFF_MBOX_READY, 0);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_READY), 1);
}

static void test_reset_arm_and_mailbox(void)
{
	static const uint8_t mac[6] = { 0x08, 0x00, 0x3e, 0x37, 0x40, 0x01 };
	struct mock_mvme374_env env;
	struct mvme374_callbacks cb;
	struct mvme374_data *d;
	uint8_t got_mac[6];
	int resets_before;

	memset(&env, 0, sizeof(env));
	memset(&cb, 0, sizeof(cb));
	cb.extra = &env;
	cb.mac = mac;
	cb.lance_reg_cb = mock_lance_reg;
	cb.lance_reset_cb = mock_lance_reset;

	d = dev_mvme374_create(NULL, &cb);
	CHECK(d != NULL);

	/*  Board control/status byte reports READY after reset:  */
	resets_before = env.lance_resets;
	mem_w8(d, MVME374_OFF_CTRL_STATUS, MVME374_CTRL_RESET);
	CHECK_EQ(env.lance_resets, resets_before + 1);
	CHECK_EQ(mem_r8(d, MVME374_OFF_CTRL_STATUS), MVME374_STATUS_READY);

	/*  Zeroing +0x5000 BEFORE LM_SIG must NOT execute mailbox (matches _v374edbz):  */
	mem_w16(d, MVME374_OFF_MBOX_CMD, MVME374_MBOX_GET_MAC);
	mem_w16(d, MVME374_OFF_MBOX_READY, 0);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_READY), 0);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_COUNT), 0);

	/*  Trigger LM_SIG (+0xfff80) to arm the mailbox and reset LANCE:  */
	resets_before = env.lance_resets;
	mem_w8(d, MVME374_OFF_LM_SIG, 0);
	CHECK_EQ(env.lance_resets, resets_before + 1);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_READY), 1);

	/*  CMD 1: GET_MAC  */
	run_mbox(d, MVME374_MBOX_GET_MAC, 0);
	CHECK_EQ(dev_mvme374_access(NULL, NULL, MVME374_OFF_MBOX_DATA,
	    got_mac, 6, MEM_READ, d), 1);
	CHECK(memcmp(got_mac, mac, 6) == 0);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_COUNT), 1);

	/*  CMD 2/3/4: WRITE_RAP, WRITE_RDP, READ_RDP  */
	run_mbox(d, MVME374_MBOX_WRITE_RAP, 2);
	run_mbox(d, MVME374_MBOX_WRITE_RDP, 0x00f0);
	run_mbox(d, MVME374_MBOX_READ_RDP, 0);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_DATA), 0x00f0U);
	CHECK_EQ(env.lance_rap, 2);
	CHECK_EQ(env.lance_csr[2], 0x00f0U);
	CHECK_EQ(mem_r16(d, MVME374_OFF_MBOX_COUNT), 4);

	/*  Out-of-range access returns 0:  */
	CHECK_EQ(dev_mvme374_access(NULL, NULL, MVME374_RAM_SIZE,
	    got_mac, 1, MEM_READ, d), 0);

	dev_mvme374_destroy(d);
}

int main(void)
{
	test_reset_arm_and_mailbox();
	return unit_result();
}
