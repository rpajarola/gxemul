/*
 *  Unit tests for the Zilog Z8036 Z-CIO (src/devices/dev_z8036.c).
 */

#include <string.h>

#include "dev_z8036.h"
#include "unit.h"

struct mock_cio_env {
	int	irq_level;
	int	irq_changes;
	uint8_t	pa_in;
	uint8_t	pb_in;
	uint8_t	pc_in;
	uint8_t	pa_out;
	uint8_t	pb_out;
	uint8_t	pc_out;
};

static void mock_irq_cb(void *extra, int asserted)
{
	struct mock_cio_env *e = (struct mock_cio_env *) extra;
	e->irq_level = asserted;
	e->irq_changes++;
}

static uint8_t mock_port_read(void *extra, int port)
{
	struct mock_cio_env *e = (struct mock_cio_env *) extra;
	switch (port) {
	case Z8036_PORT_A: return e->pa_in;
	case Z8036_PORT_B: return e->pb_in;
	case Z8036_PORT_C: return e->pc_in;
	}
	return 0xff;
}

static void mock_port_write(void *extra, int port, uint8_t val)
{
	struct mock_cio_env *e = (struct mock_cio_env *) extra;
	switch (port) {
	case Z8036_PORT_A: e->pa_out = val; break;
	case Z8036_PORT_B: e->pb_out = val; break;
	case Z8036_PORT_C: e->pc_out = val; break;
	}
}

static void test_reset_and_ports(void)
{
	struct mock_cio_env env;
	struct z8036_callbacks cb;
	struct z8036_data *d;

	memset(&env, 0, sizeof(env));
	env.pa_in = 0xfe;
	env.pb_in = 0xa5;
	env.pc_in = 0x05;

	cb.extra = &env;
	cb.irq_cb = mock_irq_cb;
	cb.port_read = mock_port_read;
	cb.port_write = mock_port_write;

	d = dev_z8036_init(NULL, "test_cio", 0, 4, 4000000, 20000000, &cb);
	CHECK(d != NULL);

	/*  In reset state, MICR bit 0 = 1 and other writes are ignored:  */
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_MICR), 0x01);
	dev_z8036_write_reg(d, Z8036_PA_IVR, 0x40);
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_PA_IVR), 0x00);

	/*  Clear reset:  */
	dev_z8036_write_reg(d, Z8036_MICR, 0x00);
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_MICR), 0x00);

	/*  Default DDR is all inputs -> read returns external pins:  */
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_PA_DATA), 0xfe);
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_PB_DATA), 0xa5);
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_PC_DATA), 0xf5);

	/*  Port C write-protect mask: bits 7..4 mask bits 3..0 (0 = allow).  */
	dev_z8036_write_reg(d, Z8036_PC_DDR, 0x01);	/*  PC0 in, PC1..3 out  */
	dev_z8036_write_reg(d, Z8036_PC_DATA, 0x0e);	/*  all bits writable -> 0x0e  */
	CHECK_EQ(env.pc_out, 0x0e);
	/*  Protect bit 2 (mask bit 6 = 1), clear bit 3 (bit 3=0, bit 7=0):  */
	dev_z8036_write_reg(d, Z8036_PC_DATA, 0x42);
	CHECK_EQ(env.pc_out, 0x06);
}

static void test_port_a_or_pev_interrupt(void)
{
	struct mock_cio_env env;
	struct z8036_callbacks cb;
	struct z8036_data *d;

	memset(&env, 0, sizeof(env));
	env.pa_in = 0xfe;	/*  bit 0 low, bits 1..7 high (inactive)  */
	env.pb_in = 0xff;
	env.pc_in = 0x0f;

	cb.extra = &env;
	cb.irq_cb = mock_irq_cb;
	cb.port_read = mock_port_read;
	cb.port_write = mock_port_write;

	d = dev_z8036_init(NULL, "test_cio_irq", 0, 4, 4000000, 20000000, &cb);
	dev_z8036_write_reg(d, Z8036_MICR, 0x00);

	/*  Configure Port A in OR-PEV bit mode, active-low on bit 5 (SCC):  */
	dev_z8036_write_reg(d, Z8036_PA_IVR, 0x20);
	dev_z8036_write_reg(d, Z8036_PA_DDR, 0xff);
	dev_z8036_write_reg(d, Z8036_PA_MODE, 0x06);	/*  PMS = OR-PEV  */
	dev_z8036_write_reg(d, Z8036_PA_PP, 0x00);	/*  match 0 (active low)  */
	dev_z8036_write_reg(d, Z8036_PA_PT, 0x00);
	dev_z8036_write_reg(d, Z8036_PA_PM, 0x20);	/*  bit 5 enabled  */
	dev_z8036_write_reg(d, Z8036_PA_CSR, 0xc0);	/*  SET IE  */
	dev_z8036_write_reg(d, Z8036_MICR, 0x90);	/*  MIE | PA_VIS  */

	CHECK_EQ(env.irq_level, 0);
	CHECK_EQ(dev_z8036_irq_asserted(d), 0);

	/*  Assert active-low bit 5:  */
	env.pa_in = 0xde;
	dev_z8036_set_port_bit(d, Z8036_PORT_A, 5, 0);
	CHECK_EQ(env.irq_level, 1);
	CHECK_EQ(dev_z8036_irq_asserted(d), 1);
	/*  OR-PEV vector: base 0x20 | (5 << 1) = 0x2a:  */
	CHECK_EQ(dev_z8036_read_reg(d, Z8036_CVR), 0x2a);

	/*  Deassert bit 5 and clear IP:  */
	env.pa_in = 0xfe;
	dev_z8036_set_port_bit(d, Z8036_PORT_A, 5, 1);
	dev_z8036_write_reg(d, Z8036_PA_CSR, 0xa0);	/*  CLEAR IP  */
	CHECK_EQ(env.irq_level, 0);
	CHECK_EQ(dev_z8036_irq_asserted(d), 0);
}

static void test_z8536_multiplexed_mode(void)
{
	struct mock_cio_env env;
	struct z8036_callbacks cb;
	struct z8036_data *d;

	memset(&env, 0, sizeof(env));
	env.pa_in = 0x5a;
	env.pb_in = 0xc3;
	env.pc_in = 0x09;

	cb.extra = &env;
	cb.irq_cb = mock_irq_cb;
	cb.port_read = mock_port_read;
	cb.port_write = mock_port_write;

	d = dev_z8536_init(NULL, "test_z8536", 0, 4, 4000000, 10000000, &cb);
	CHECK(d != NULL);

	/*  In RESET state, Control read returns MICR_RESET (0x01):  */
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x01);
	/*  Writing MICR_RESET keeps RESET state:  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x01);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x01);

	/*  Clear RESET -> enters STATE_0; MICR reads back with RJA (0x02):  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x00);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_MICR);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x02);

	/*  Write PA_IVR via STATE_0 (pointer) -> STATE_1 (data):  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_PA_IVR);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x42);

	/*  Reading Control in STATE_0 returns reg[last_ptr] without moving to
	    STATE_1, matching 188Bug's Z8536/REG test:  */
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x42);

	/*  Pointer write to CT_IVR -> read/write cycle:  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT_IVR);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x00);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT_IVR);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x70);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT_IVR);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x70);

	/*  Direct data port access:  */
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_A), 0x5a);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_B), 0xc3);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_C), 0xf9);

	/*  Triggering CT1 with GCB | TCB immediately sets CIP (bit 0) so
	    software polling CIP right after trigger doesn't exit early:  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_MCCR);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x40);	/*  CT1E  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT1_TC_MSB);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x00);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT1_TC_LSB);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x10);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT1_CSR);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x06);	/*  GCB | TCB  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_CT1_CSR);
	CHECK((dev_z8536_read_port(d, Z8536_PORT_CTRL) & 0x01) != 0);

	/*  OpenBSD-style resync from arbitrary STATE_1 (pointer written,
	    value not yet read/written): read Control -> write 0 -> read ->
	    write MICR=RESET -> write 0 to clear RESET:  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_PA_IVR);
	(void) dev_z8536_read_port(d, Z8536_PORT_CTRL);	/*  now STATE_0  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_MICR);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x01);	/*  back to RESET  */
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x01);
	dev_z8536_write_port(d, Z8536_PORT_CTRL, 0x00);	/*  release RESET  */
	dev_z8536_write_port(d, Z8536_PORT_CTRL, Z8036_PA_IVR);
	CHECK_EQ(dev_z8536_read_port(d, Z8536_PORT_CTRL), 0x00);
}

int main(void)
{
	test_reset_and_ports();
	test_port_a_or_pev_interrupt();
	test_z8536_multiplexed_mode();
	return unit_result();
}
