/*
 *  Unit tests for the Motorola MVME376 VMEbus Ethernet Controller
 *  (src/devices/dev_mvme376.c).
 */

#include <string.h>

#include "dev_mvme376.h"
#include "memory.h"
#include "unit.h"

struct mock_mvme376_env {
	int		irq_asserted[8];
	int		irq_events;
	uint16_t	lance_rap;
	uint16_t	lance_csr[4];
	int		lance_resets;
};

static void mock_vme_irq(void *extra, int level, int asserted)
{
	struct mock_mvme376_env *e = (struct mock_mvme376_env *) extra;
	if (level >= 1 && level <= 7)
		e->irq_asserted[level] = asserted;
	e->irq_events++;
}

static uint16_t mock_lance_reg(void *extra, int rap, int writeflag,
	uint16_t val)
{
	struct mock_mvme376_env *e = (struct mock_mvme376_env *) extra;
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
	struct mock_mvme376_env *e = (struct mock_mvme376_env *) extra;
	e->lance_resets++;
	e->lance_rap = 0;
	memset(e->lance_csr, 0, sizeof(e->lance_csr));
	e->lance_csr[0] = 0x0004;
}

static uint16_t reg_r16(struct mvme376_data *d, uint32_t off)
{
	uint8_t b[2] = { 0, 0 };
	CHECK_EQ(dev_mvme376_csr_access(NULL, NULL, off, b, 2, MEM_READ, d), 1);
	return (uint16_t) (((uint16_t) b[0] << 8) | b[1]);
}

static void reg_w16(struct mvme376_data *d, uint32_t off, uint16_t v)
{
	uint8_t b[2] = { (uint8_t) (v >> 8), (uint8_t) v };
	CHECK_EQ(dev_mvme376_csr_access(NULL, NULL, off, b, 2, MEM_WRITE, d),
	    1);
}

/*  Replicate OpenBSD if_le.c / 188Bug _v376edgea X2444 NOVRAM read sequence:  */
static uint16_t read_novram_word(struct mvme376_data *d, uint8_t addr)
{
	int i;
	uint16_t val = 0, mask = 0x4000;

	/*  RCL (0x40):  */
	reg_w16(d, MVME376_REG_CSR, 0x4f & ~MVME376_CSR_NVRAM_EN);
	for (i = 0; i < 8; i++)
		reg_w16(d, MVME376_REG_EAR, (0x40 >> i) & 1);
	reg_w16(d, MVME376_REG_CSR, 0x4f);

	/*  READ(addr):  */
	reg_w16(d, MVME376_REG_CSR, 0x4f & ~MVME376_CSR_NVRAM_EN);
	for (i = 0; i < 8; i++)
		reg_w16(d, MVME376_REG_EAR, (((uint16_t) addr << 1) >> i) & 1);
	for (i = 0; i < 15; i++) {
		if (reg_r16(d, MVME376_REG_EAR) & 1)
			val |= mask;
		mask >>= 1;
	}
	if (reg_r16(d, MVME376_REG_EAR) & 1)
		val |= 0x8000;
	reg_w16(d, MVME376_REG_CSR, 0x4f);
	return val;
}

static void test_novram_mac_read(void)
{
	static const uint8_t mac[6] = { 0x08, 0x00, 0x3e, 0xab, 0xcd, 0xef };
	struct mock_mvme376_env env;
	struct mvme376_callbacks cb;
	struct mvme376_data *d;

	memset(&env, 0, sizeof(env));
	memset(&cb, 0, sizeof(cb));
	cb.extra = &env;
	cb.vme_irq_cb = mock_vme_irq;
	cb.mac = mac;
	cb.lance_reg_cb = mock_lance_reg;
	cb.lance_reset_cb = mock_lance_reset;

	d = dev_mvme376_create(NULL, &cb);
	CHECK(d != NULL);

	CHECK_EQ(read_novram_word(d, 0), 0x0800U);
	CHECK_EQ(read_novram_word(d, 1), 0x3eabU);
	CHECK_EQ(read_novram_word(d, 2), 0xcdefU);
	CHECK_EQ(read_novram_word(d, 3), 0x0000U);

	dev_mvme376_destroy(d);
}

static void test_vme_irq_and_iack_autodisable(void)
{
	struct mock_mvme376_env env;
	struct mvme376_callbacks cb;
	struct mvme376_data *d;

	memset(&env, 0, sizeof(env));
	memset(&cb, 0, sizeof(cb));
	cb.extra = &env;
	cb.vme_irq_cb = mock_vme_irq;
	cb.lance_reg_cb = mock_lance_reg;
	cb.lance_reset_cb = mock_lance_reset;

	d = dev_mvme376_create(NULL, &cb);

	/*  Like OpenBSD vleinit(): sc_csr = 0x4f & ~ipl (ipl=3 -> 0x4c), vec=0x74:  */
	reg_w16(d, MVME376_REG_CSR, 0x4f & ~3U);
	reg_w16(d, MVME376_REG_VEC, 0x74);
	CHECK_EQ(env.irq_asserted[3], 0);
	CHECK_EQ(dev_mvme376_vme_iack(d, 3), -1);

	/*  LANCE asserts IRQ -> MVME376 asserts VME IPL 3:  */
	dev_mvme376_set_lance_irq(d, 1);
	CHECK_EQ(env.irq_asserted[3], 1);
	CHECK_EQ(dev_mvme376_vme_iack(d, 2), -1);

	/*  VME IACK at IPL 3 returns vector 0x74 and auto-masks INTR_EN:  */
	CHECK_EQ(dev_mvme376_vme_iack(d, 3), 0x74);
	CHECK_EQ(env.irq_asserted[3], 0);
	CHECK((reg_r16(d, MVME376_REG_CSR) & MVME376_CSR_INTR_EN) != 0);

	/*  Re-enabling INTR_EN (like OpenBSD ENABLE_INTR) while LANCE IRQ still
	    active immediately re-asserts VME IPL 3:  */
	reg_w16(d, MVME376_REG_CSR, 0x4f & ~3U);
	CHECK_EQ(env.irq_asserted[3], 1);

	/*  Hardware reset (HW_RS = 0) resets LANCE and clears VME IRQ:  */
	{
		int before = env.lance_resets;
		reg_w16(d, MVME376_REG_CSR, 0x0c);
		CHECK_EQ(env.lance_resets, before + 1);
		CHECK_EQ(env.irq_asserted[3], 0);
	}

	dev_mvme376_destroy(d);
}

static void test_lance_regs_and_sram(void)
{
	struct mock_mvme376_env env;
	struct mvme376_callbacks cb;
	struct mvme376_data *d;
	uint8_t buf[4] = { 0xde, 0xad, 0xbe, 0xef };
	uint8_t out[4] = { 0, 0, 0, 0 };

	memset(&env, 0, sizeof(env));
	memset(&cb, 0, sizeof(cb));
	cb.extra = &env;
	cb.vme_irq_cb = mock_vme_irq;
	cb.lance_reg_cb = mock_lance_reg;
	cb.lance_reset_cb = mock_lance_reset;

	d = dev_mvme376_create(NULL, &cb);

	reg_w16(d, MVME376_REG_RAP, 1);
	reg_w16(d, MVME376_REG_RDP, 0x1234);
	CHECK_EQ(reg_r16(d, MVME376_REG_RAP), 1);
	CHECK_EQ(reg_r16(d, MVME376_REG_RDP), 0x1234);

	/*  Out-of-range CSR access returns 0:  */
	CHECK_EQ(dev_mvme376_csr_access(NULL, NULL, MVME376_CSR_SIZE,
	    out, 2, MEM_READ, d), 0);

	/*  256 KB SRAM read/write and bounds check:  */
	CHECK_EQ(dev_mvme376_sram_access(NULL, NULL, MVME376_SRAM_SIZE - 4,
	    buf, 4, MEM_WRITE, d), 1);
	CHECK_EQ(dev_mvme376_sram_access(NULL, NULL, MVME376_SRAM_SIZE - 4,
	    out, 4, MEM_READ, d), 1);
	CHECK(memcmp(buf, out, 4) == 0);
	CHECK_EQ(dev_mvme376_sram_access(NULL, NULL, MVME376_SRAM_SIZE - 2,
	    out, 4, MEM_READ, d), 0);

	dev_mvme376_destroy(d);
}

int main(void)
{
	test_novram_mac_read();
	test_vme_irq_and_iack_autodisable();
	test_lance_regs_and_sram();
	return unit_result();
}
