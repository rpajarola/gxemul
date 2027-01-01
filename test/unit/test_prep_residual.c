/*
 *  Unit test of PReP's residual data (src/machines/machine_prep.c), which tells
 *  the operating system what interrupts the PCI devices use, and which ISA
 *  devices there are, and of the start of free memory in r4.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test_ppc.h"

#include "diskimage.h"

/*  Offsets in the residual data (see machine_prep.c):  */
#define	REVISION	0x0005
#define	MODEL		0x0008
#define	TOTAL_MEMORY	0x01f8
#define	NUM_DEVICES	0x0608
#define	DEVICES		0x060c
#define	DEVICE_SIZE	0x24
#define	HEAP		0x2a0c

#define	MEMORY_IN_MB	64

static unsigned char residual[0x6a0c];


static uint32_t be32(const unsigned char *p)
{
	return ((uint32_t) p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}


/*  Follows the boot information from r6 to the residual data, and reads it.  */
static bool read_residual(char *subtype, char *disk)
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
	if (disk != NULL)
		diskimage_add(m, disk);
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


static void check_common(uint32_t n_devices)
{
	const unsigned char *dev = residual + DEVICES, *p = residual + HEAP;

	CHECK_EQ(be32(residual), sizeof(residual));
	CHECK_EQ(residual[REVISION], 1);
	CHECK_EQ(be32(residual + TOTAL_MEMORY), MEMORY_IN_MB * 1048576);

	/*  The first device is the PCI host bridge: PNP0A03, a bridge, PCI,
	    indirect; bus 0, device 0:  */
	CHECK_EQ(be32(residual + NUM_DEVICES), n_devices);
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


/*  An ISA device with these packets, and no possible or compatible ones:  */
static void check_isa_device(int nr, uint32_t devid, uint32_t type,
	const unsigned char *packets, size_t len)
{
	const unsigned char *dev = residual + DEVICES + nr * DEVICE_SIZE;
	const unsigned char *heap = residual + HEAP;

	CHECK_EQ(be32(dev), 1);
	CHECK_EQ(be32(dev + 0x04), devid);
	CHECK_EQ(be32(dev + 0x10), type);
	CHECK(memcmp(heap + be32(dev + 0x18), packets, len) == 0);
	CHECK_EQ(heap[be32(dev + 0x1c)], 0x78);
	CHECK_EQ(heap[be32(dev + 0x20)], 0x78);
}

/*  The chip ID IBM8F00, 2 ports at 0x70, IRQ 8:  */
static void check_clock(int nr)
{
	static const unsigned char packets[] = {
		0x75, 1, 0x24, 0x4d, 0x00, 0x8f,
		0x47, 1, 0x70, 0, 0x70, 0, 1, 2,
		0x22, 0x00, 0x01,
		0x78 };

	check_isa_device(nr, 0x41d00b00, 0x08030100, packets, sizeof(packets));
}

/*  8 ports at 0x170, 2 at 0x376, IRQ 13:  */
static void check_second_ide(int nr)
{
	static const unsigned char packets[] = {
		0x47, 1, 0x70, 1, 0x70, 1, 1, 8,
		0x47, 1, 0x76, 3, 0x76, 3, 1, 2,
		0x22, 0x00, 0x20,
		0x78 };

	check_isa_device(nr, 0x41d00600, 0x01010000, packets, sizeof(packets));
}


int main(void)
{
	static char ibm6050[] = "ibm6050", mvme2400[] = "mvme2400";
	char image[] = "/tmp/test_prep_residual.XXXXXX", disk[50];
	int pin, fd;

	ppc_init();

	if (read_residual(ibm6050, NULL)) {
		CHECK(strcmp((char *) residual + MODEL,
		    "IBM PPS Model 6050/6070 (E)") == 0);
		check_common(2);
		check_clock(1);
		/*  The Ethernet card, and an empty slot:  */
		for (pin = 0; pin < 4; pin++) {
			CHECK_EQ(pci_irq(13, pin), 15);
			CHECK_EQ(pci_irq(16, pin), 15);
		}
		CHECK_EQ(pci_irq(11, 0), -1);
	}

	/*  With a disk, its IDE controller, too:  */
	fd = mkstemp(image);
	CHECK(fd >= 0 && ftruncate(fd, 1048576) == 0);
	snprintf(disk, sizeof(disk), "di2:%s", image);
	if (read_residual(ibm6050, disk)) {
		check_common(3);
		check_clock(1);
		check_second_ide(2);
	}
	close(fd);
	unlink(image);

	if (read_residual(mvme2400, NULL)) {
		check_common(1);
		CHECK_EQ(pci_irq(13, 0), -1);
	}

	return unit_result();
}
