/*
 *  Unit test of memory_readmax64() and memory_writemax64()
 *  (src/core/memory.c).
 */

#include <string.h>

#include "cpu.h"
#include "memory.h"
#include "misc.h"

#include "unit.h"

/*  Only the byte_order field is used by the tested functions.  */
static struct cpu cpu;

static const int lengths[] = { 1, 2, 4, 8 };


static void test_read(void)
{
	unsigned char buf[8] = { 0x81, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0xf8 };

	cpu.byte_order = EMUL_BIG_ENDIAN;
	CHECK_EQ(memory_readmax64(&cpu, buf, 1), 0x81);
	CHECK_EQ(memory_readmax64(&cpu, buf, 2), 0x8102);
	CHECK_EQ(memory_readmax64(&cpu, buf, 4), 0x81020304);
	CHECK_EQ(memory_readmax64(&cpu, buf, 8), 0x81020304050607f8ULL);

	cpu.byte_order = EMUL_LITTLE_ENDIAN;
	CHECK_EQ(memory_readmax64(&cpu, buf, 1), 0x81);
	CHECK_EQ(memory_readmax64(&cpu, buf, 2), 0x0281);
	CHECK_EQ(memory_readmax64(&cpu, buf, 4), 0x04030281);
	CHECK_EQ(memory_readmax64(&cpu, buf, 8), 0xf807060504030281ULL);

	/*  The PCI flag means little endian, regardless of the CPU:  */
	cpu.byte_order = EMUL_BIG_ENDIAN;
	CHECK_EQ(memory_readmax64(&cpu, buf, 4 | MEM_PCI_LITTLE_ENDIAN),
	    0x04030281);
}


static void test_write(void)
{
	static const unsigned char be[4] = { 0xc5, 0xd6, 0xe7, 0xf8 };
	static const unsigned char le[4] = { 0xf8, 0xe7, 0xd6, 0xc5 };
	uint64_t data = 0x81a2b3c4c5d6e7f8ULL;
	unsigned char buf[8];

	/*  The low bits of the data are written, and nothing after them:  */
	memset(buf, 0xaa, sizeof(buf));
	cpu.byte_order = EMUL_BIG_ENDIAN;
	memory_writemax64(&cpu, buf, 4, data);
	CHECK(memcmp(buf, be, 4) == 0);
	CHECK_EQ(buf[4], 0xaa);

	memset(buf, 0xaa, sizeof(buf));
	cpu.byte_order = EMUL_LITTLE_ENDIAN;
	memory_writemax64(&cpu, buf, 4, data);
	CHECK(memcmp(buf, le, 4) == 0);
	CHECK_EQ(buf[4], 0xaa);

	memset(buf, 0xaa, sizeof(buf));
	cpu.byte_order = EMUL_BIG_ENDIAN;
	memory_writemax64(&cpu, buf, 4 | MEM_PCI_LITTLE_ENDIAN, data);
	CHECK(memcmp(buf, le, 4) == 0);
	CHECK_EQ(buf[4], 0xaa);
}


static void test_roundtrip(int byte_order)
{
	uint64_t data = 0x81a2b3c4c5d6e7f8ULL;
	unsigned char buf[8];
	size_t i;

	cpu.byte_order = byte_order;
	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		int len = lengths[i];
		memory_writemax64(&cpu, buf, len, data);
		CHECK_EQ(memory_readmax64(&cpu, buf, len),
		    data & (~0ULL >> (64 - 8 * len)));
	}
}


int main(void)
{
	test_read();
	test_write();
	test_roundtrip(EMUL_BIG_ENDIAN);
	test_roundtrip(EMUL_LITTLE_ENDIAN);

	return unit_result();
}
