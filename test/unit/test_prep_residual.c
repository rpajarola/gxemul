/*
 *  Unit test of PReP's residual data (src/machines/machine_prep.c), which tells
 *  the operating system what interrupts the PCI devices use, and of the start of
 *  free memory in r4.
 */

#include <stdio.h>
#include <string.h>

#include "test_ppc.h"

/*  Offsets in the residual data (see machine_prep.c):  */
#define	REVISION	0x0005
#define	MODEL		0x0008
#define	TOTAL_MEMORY	0x01f8
#define	NUM_DEVICES	0x0608
#define	DEVICES		0x060c
#define	HEAP		0x2a0c

#define	MEMORY_IN_MB	64

static unsigned char residual[0x6a0c];


static uint32_t be32(const unsigned char *p)
{
	return ((uint32_t) p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}


/*  Follows the boot information from r6 to the residual data, and reads it.  */
static bool read_residual(char *subtype)
{
	static char program[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	static char type[] = "prep";
	char *files[1] = { program };
	unsigned char info[12];
	struct machine *m = emul_add_machine(emul, NULL);
	uint32_t addr, next;

	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	m->prom_emulation = 1;
	m->physical_ram_in_mb = MEMORY_IN_MB;
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];

	/*  The start of free memory, after a kernel of 6.1 MB:  */
	CHECK(cpu->cd.ppc.gpr[4] >= 0x6220d8);

	addr = cpu->cd.ppc.gpr[6];
	do {
		cpu->memory_rw(cpu, cpu->mem, addr, info, sizeof(info),
		    MEM_READ, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
		next = be32(info);
		addr += next;
	} while (next != 0 && be32(info + 4) != 0);
	CHECK_EQ(be32(info + 4), 0);

	addr = be32(info + 8);
	CHECK(addr + sizeof(residual) <= MEMORY_IN_MB * 1048576);
	cpu->memory_rw(cpu, cpu->mem, addr, residual, sizeof(residual),
	    MEM_READ, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return true;
}


/*  The interrupt of a PCI device's pin (0 = A), or -1 if it isn't known:  */
static int pci_irq(int device, int pin)
{
	const unsigned char *p = residual + HEAP + be32(residual + DEVICES +
	    0x18);
	int i, size = p[1] + (p[2] << 8);

	for (i = 3 + 21; i < 3 + size; i += 12)
		if (p[i + 1] == device << 3)
			return p[i + 4 + 2 * pin] + (p[i + 5 + 2 * pin] << 8);
	return -1;
}


static void check_common(void)
{
	const unsigned char *dev = residual + DEVICES, *p = residual + HEAP;

	CHECK_EQ(be32(residual), sizeof(residual));
	CHECK_EQ(residual[REVISION], 1);
	CHECK_EQ(be32(residual + TOTAL_MEMORY), MEMORY_IN_MB * 1048576);

	/*  One device, the PCI host bridge: PNP0A03, a bridge, PCI, indirect;
	    bus 0, device 0:  */
	CHECK_EQ(be32(residual + NUM_DEVICES), 1);
	CHECK_EQ(be32(dev + 0x04), 0x41d00a03);
	CHECK_EQ(be32(dev + 0x10), 0x06040100);
	CHECK_EQ(be32(dev + 0x14), 0);

	/*  Its packet: large, vendor specific, PCI bridge; the configuration
	    registers; and the end tag after it.  */
	CHECK_EQ(p[0], 0x84);
	CHECK_EQ(p[3], 3);
	CHECK_EQ(be32(p + 4), 0xf80c0080);
	CHECK_EQ(be32(p + 12), 0xfc0c0080);
	CHECK_EQ(p[3 + p[1] + (p[2] << 8)], 0x78);
}


int main(void)
{
	static char ibm6050[] = "ibm6050", mvme2400[] = "mvme2400";
	int pin;

	ppc_init();

	if (read_residual(ibm6050)) {
		CHECK(strcmp((char *) residual + MODEL,
		    "IBM PPS Model 6050/6070 (E)") == 0);
		check_common();
		/*  The Ethernet card, and an empty slot:  */
		for (pin = 0; pin < 4; pin++) {
			CHECK_EQ(pci_irq(13, pin), 15);
			CHECK_EQ(pci_irq(16, pin), 15);
		}
		CHECK_EQ(pci_irq(11, 0), -1);
	}

	if (read_residual(mvme2400)) {
		check_common();
		CHECK_EQ(pci_irq(13, 0), -1);
	}

	return unit_result();
}
