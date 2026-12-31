/*
 *  Unit test for the IBM RS/6000 Model 860 / 850 (ThinkPad Power Series, PReP)
 *  board chipset (src/devices/dev_rs6000_860.c) and S3 Aurora64V+ graphics
 *  controller (src/devices/dev_s3_aurora.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dev_rs6000_860.h"
#include "test_ppc.h"
#include "vga.h"

#define	ISA_WINDOW	0x80000000ULL
#define	PCI_DIRECT_CFG	0x80800800ULL
#define	PCI_INTACK	0xbffffff0ULL
#define	PCI_MEM_BASE	0xc0000000ULL
#define	ROM_BASE	0xfff00000ULL


static int rw(struct cpu *c, uint64_t addr, void *data, size_t len,
	int writeflag)
{
	return c->memory_rw(c, c->mem, addr, (unsigned char *) data, len,
	    writeflag, CACHE_NONE | PHYSICAL);
}


static uint8_t io_read8(struct cpu *c, uint64_t offset)
{
	uint8_t v = 0;

	CHECK(rw(c, ISA_WINDOW + offset, &v, 1, MEM_READ));
	return v;
}


static void io_write8(struct cpu *c, uint64_t offset, uint8_t v)
{
	CHECK(rw(c, ISA_WINDOW + offset, &v, 1, MEM_WRITE));
}


static void io_write16_le(struct cpu *c, uint64_t offset, uint16_t v)
{
	unsigned char b[2];

	b[0] = (unsigned char) (v & 0xffU);
	b[1] = (unsigned char) ((v >> 8) & 0xffU);
	CHECK(rw(c, ISA_WINDOW + offset, b, 2, MEM_WRITE));
}


static uint32_t io_read32_le(struct cpu *c, uint64_t offset)
{
	unsigned char b[4] = { 0, 0, 0, 0 };

	CHECK(rw(c, ISA_WINDOW + offset, b, 4, MEM_READ));
	return (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
}


static void io_write32_le(struct cpu *c, uint64_t offset, uint32_t v)
{
	unsigned char b[4];

	b[0] = (unsigned char) (v & 0xffU);
	b[1] = (unsigned char) ((v >> 8) & 0xffU);
	b[2] = (unsigned char) ((v >> 16) & 0xffU);
	b[3] = (unsigned char) ((v >> 24) & 0xffU);
	CHECK(rw(c, ISA_WINDOW + offset, b, 4, MEM_WRITE));
}


static uint32_t pci_type1_read32(struct cpu *c, int bus, int dev, int func,
	int reg)
{
	uint32_t addr = 0x80000000U | ((uint32_t) bus << 16) |
	    ((uint32_t) dev << 11) | ((uint32_t) func << 8) |
	    ((uint32_t) reg & 0xfcU);

	io_write32_le(c, 0xcf8, addr);
	return io_read32_le(c, 0xcfc);
}


static void pci_type1_write32(struct cpu *c, int bus, int dev, int func,
	int reg, uint32_t val)
{
	uint32_t addr = 0x80000000U | ((uint32_t) bus << 16) |
	    ((uint32_t) dev << 11) | ((uint32_t) func << 8) |
	    ((uint32_t) reg & 0xfcU);

	io_write32_le(c, 0xcf8, addr);
	io_write32_le(c, 0xcfc, val);
}


/*  Convert an ISA port to its PReP discontiguous window offset.  */
static uint64_t discontig_offset(uint16_t port)
{
	return (((uint64_t) port >> 5) << 12) | ((uint64_t) port & 0x1fU);
}


static struct machine *setup_machine(const char *subtype)
{
	static char program[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	char *files[1] = { program };
	char type_buf[16];
	char sub_buf[32];
	struct machine *m = emul_add_machine(emul, NULL);

	snprintf(type_buf, sizeof(type_buf), "prep");
	snprintf(sub_buf, sizeof(sub_buf), "%s", subtype);
	CHECK(machine_name_to_type(type_buf, sub_buf,
	    &m->machine_type, &m->machine_subtype));
	m->prom_emulation = 0;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


static void test_rom_mirroring(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	unsigned char *rom;
	unsigned char buf[4];
	unsigned char wdata[4] = { 0x11, 0x22, 0x33, 0x44 };

	rom = (unsigned char *) malloc(512 * 1024);
	CHECK(rom != NULL);
	if (rom == NULL)
		return;
	memset(rom, 0xa5, 512 * 1024);
	rom[0x100] = 0x48;
	rom[0x101] = 0x00;
	rom[0x102] = 0x00;
	rom[0x103] = 0x04;
	rom[0x7fffc] = 0xde;
	rom[0x7fffd] = 0xad;
	rom[0x7fffe] = 0xbe;
	rom[0x7ffff] = 0xef;

	dev_rs6000_860_set_rom(m->md.rs6000_860, rom, 512 * 1024);
	free(rom);

	/*  First 512 KB copy at 0xfff00000:  */
	CHECK(rw(c, ROM_BASE + 0x100, buf, 4, MEM_READ));
	CHECK_EQ(buf[0], 0x48);
	CHECK_EQ(buf[3], 0x04);

	/*  Second 512 KB mirror at 0xfff80000:  */
	CHECK(rw(c, ROM_BASE + 0x80100, buf, 4, MEM_READ));
	CHECK_EQ(buf[0], 0x48);
	CHECK_EQ(buf[3], 0x04);

	CHECK(rw(c, ROM_BASE + 0xffffc, buf, 4, MEM_READ));
	CHECK_EQ(buf[0], 0xde);
	CHECK_EQ(buf[1], 0xad);
	CHECK_EQ(buf[2], 0xbe);
	CHECK_EQ(buf[3], 0xef);

	/*  ROM is read-only:  */
	CHECK(rw(c, ROM_BASE + 0x100, wdata, 4, MEM_WRITE));
	CHECK(rw(c, ROM_BASE + 0x100, buf, 4, MEM_READ));
	CHECK_EQ(buf[0], 0x48);
}


static void test_isa_and_board_regs(struct machine *m, int is_860)
{
	struct cpu *c = m->cpus[0];
	int i;

	/*  Start in contiguous I/O mode (port 0x850 bit 0 == 1):  */
	CHECK_EQ(io_read8(c, 0x850), 1);
	CHECK_EQ(io_read8(c, 0x852), 0xda);
	CHECK_EQ(io_read8(c, 0x800), 6);
	CHECK_EQ(io_read8(c, 0x80c), 0x7f);
	CHECK_EQ(io_read8(c, 0x880), 0xc2);
	CHECK_EQ(io_read8(c, 0x884), 0xc2);
	CHECK_EQ(io_read8(c, 0x888), 0xff);
	CHECK_EQ(io_read8(c, 0x88c), 0xff);
	CHECK_EQ(io_read8(c, 0x8a0), 0xff);
	CHECK_EQ(io_read8(c, 0xd01), is_860 ? 1 : 0);

	/*  IBM Carrera handshake (ports 0x4100/0x4101):  */
	CHECK_EQ(io_read8(c, 0x4101), 2);
	for (i = 0; i <= 20; i++)
		io_write8(c, 0x4100, 0);
	CHECK_EQ(io_read8(c, 0x4101), 0);

	/*  Switch to discontiguous PReP ISA I/O mode (0x850 bit 0 == 0):  */
	io_write8(c, 0x850, 0);
	CHECK_EQ(io_read8(c, discontig_offset(0x850)), 0);
	CHECK_EQ(io_read8(c, discontig_offset(0x852)), 0xda);
	CHECK_EQ(io_read8(c, discontig_offset(0x80c)), 0x7f);
	CHECK_EQ(io_read8(c, discontig_offset(0x880)), 0xc2);
	CHECK_EQ(io_read8(c, discontig_offset(0xd01)), is_860 ? 1 : 0);

	/*  Switch back to contiguous I/O mode:  */
	io_write8(c, discontig_offset(0x850), 1);
	CHECK_EQ(io_read8(c, 0x850), 1);
}


static void test_nvram(struct machine *m)
{
	struct cpu *c = m->cpus[0];

	/*  Byte-wise address selection (0x74 low, 0x75 high) & data (0x76):  */
	io_write8(c, 0x74, 0x34);
	io_write8(c, 0x75, 0x12);
	CHECK_EQ(io_read8(c, 0x74), 0x34);
	CHECK_EQ(io_read8(c, 0x75), 0x12);
	io_write8(c, 0x76, 0x5a);
	CHECK_EQ(io_read8(c, 0x76), 0x5a);

	/*  Wrap-around modulo 8 KB (0x3234 % 0x2000 == 0x1234):  */
	io_write8(c, 0x74, 0x34);
	io_write8(c, 0x75, 0x32);
	CHECK_EQ(io_read8(c, 0x76), 0x5a);

	/*  16-bit write at 0x74 (big-endian guest write swapped to LE):  */
	{
		unsigned char be16[2] = { 0x12, 0x34 };
		CHECK(rw(c, ISA_WINDOW + 0x74, be16, 2, MEM_WRITE));
		CHECK_EQ(io_read8(c, 0x74), 0x12);
		CHECK_EQ(io_read8(c, 0x75), 0x34);
	}
}


static void test_pci_and_intack(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	unsigned char b[4];
	uint32_t id;

	/*  Type 1 PCI config reads (0xcf8/0xcfc):  */
	CHECK_EQ(pci_type1_read32(c, 0, 0, 0, 0), 0x00011057U);	/*  MPC105  */
	CHECK_EQ(pci_type1_read32(c, 0, 11, 0, 0), 0x000a1014U); /* IBM ISA */
	CHECK_EQ(pci_type1_read32(c, 0, 12, 0, 0), 0x00011000U); /* 53c810  */
	CHECK_EQ(pci_type1_read32(c, 0, 13, 0, 0), 0x04848086U); /* 82378ZB */
	CHECK_EQ(pci_type1_read32(c, 0, 14, 0, 0), 0x88125333U); /* S3 86CM65 */

	/*  Direct PReP PCI Type 0 config reads:  */
	/*  0x80800800 -> dev 11 (IBM ISA)  */
	CHECK(rw(c, PCI_DIRECT_CFG + 0x0000, b, 4, MEM_READ));
	id = (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
	CHECK_EQ(id, 0x000a1014U);

	/*  0x80801000 -> IDSEL bit 12 -> dev 12 (Symbios 53c810 SCSI)  */
	CHECK(rw(c, 0x80801000ULL, b, 4, MEM_READ));
	id = (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
	CHECK_EQ(id, 0x00011000U);

	/*  0x80802000 -> IDSEL bit 13 -> dev 13 (Intel 82378ZB SIO)  */
	CHECK(rw(c, 0x80802000ULL, b, 4, MEM_READ));
	id = (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
	CHECK_EQ(id, 0x04848086U);

	/*  0x80804000 -> IDSEL bit 14 -> dev 14 (S3 Aurora64V+)  */
	CHECK(rw(c, 0x80804000ULL, b, 4, MEM_READ));
	id = (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
	CHECK_EQ(id, 0x88125333U);

	/*  PCI INTA read at 0xbffffff0 with no pending IRQ returns spurious 7 */
	CHECK(rw(c, PCI_INTACK, b, 1, MEM_READ));
	CHECK_EQ(b[0], 7);
}


static void test_s3_aurora(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	unsigned char px[4];
	uint32_t bar0;

	/*  CRTC chip ID registers (S3 Aurora64V+ 86CM65):  */
	io_write8(c, 0x3d4, 0x2d);
	CHECK_EQ(io_read8(c, 0x3d5), 0x88);
	io_write8(c, 0x3d4, 0x2e);
	CHECK_EQ(io_read8(c, 0x3d5), 0x12);
	io_write8(c, 0x3d4, 0x30);
	CHECK_EQ(io_read8(c, 0x3d5), 0xe1);

	/*  Relocate BAR0 to 0x10000000 via PCI config write and verify:  */
	pci_type1_write32(c, 0, 14, 0, 0x10, 0x10000000U);
	bar0 = pci_type1_read32(c, 0, 14, 0, 0x10);
	CHECK_EQ(bar0, 0x10000000U);

	/*  Direct VRAM write & readback at PCI_MEM_BASE + 0x10000000:  */
	px[0] = 0x42; px[1] = 0x99; px[2] = 0x00; px[3] = 0x00;
	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 16, px, 2, MEM_WRITE));
	px[0] = px[1] = 0;
	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 16, px, 2, MEM_READ));
	CHECK_EQ(px[0], 0x42);
	CHECK_EQ(px[1], 0x99);

	/*  2D FillRect via S3 enhanced ISA I/O ports (CR58 = 0, LE I/O):  */
	/*  Set stride to 1024 (CR13 = 0x80):  */
	io_write8(c, 0x3d4, 0x13);
	io_write8(c, 0x3d5, 0x80);
	io_write8(c, 0x3d4, 0x58);
	io_write8(c, 0x3d5, 0x00);

	/*  Fill 4x2 rectangle at (10, 5) with FG color 0x37:  */
	io_write16_le(c, 0x86e8, 10);		/*  CUR_X = 10  */
	io_write16_le(c, 0x82e8, 5);		/*  CUR_Y = 5   */
	io_write16_le(c, 0x96e8, 3);		/*  width - 1 = 3  */
	io_write16_le(c, 0xbee8, 0x0001);	/*  height - 1 = 1  */
	io_write16_le(c, 0xbee8, 0xa000);	/*  pixel ctrl: FG mix  */
	io_write16_le(c, 0xa6e8, 0x0037);	/*  FG color = 0x37  */
	io_write16_le(c, 0xbae8, 0x0027);	/*  FG mix: src=FG, ROP=SRC  */
	/*  CMD: FillRect (2<<13) | INC_Y(0x80) | INC_X(0x20) | DRAW(0x10)  */
	io_write16_le(c, 0x9ae8, 0x40b0);

	/*  Verify pixels at (10..13, 5..6) in VRAM (stride 1024):  */
	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 5 * 1024 + 10,
	    px, 4, MEM_READ));
	CHECK_EQ(px[0], 0x37);
	CHECK_EQ(px[1], 0x37);
	CHECK_EQ(px[2], 0x37);
	CHECK_EQ(px[3], 0x37);
	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 6 * 1024 + 10,
	    px, 4, MEM_READ));
	CHECK_EQ(px[0], 0x37);
	CHECK_EQ(px[3], 0x37);

	/*  BitBLT the 4x2 block from (10, 5) to (20, 8):  */
	io_write16_le(c, 0x86e8, 10);		/*  CUR_X = 10  */
	io_write16_le(c, 0x82e8, 5);		/*  CUR_Y = 5   */
	io_write16_le(c, 0x8ee8, 20);		/*  DEST_X = 20  */
	io_write16_le(c, 0x8ae8, 8);		/*  DEST_Y = 8   */
	io_write16_le(c, 0x96e8, 3);		/*  width - 1 = 3  */
	io_write16_le(c, 0xbee8, 0x0001);	/*  height - 1 = 1  */
	io_write16_le(c, 0xbae8, 0x0067);	/*  FG mix: src=VRAM, ROP=SRC */
	/*  CMD: BitBLT (6<<13) | INC_Y(0x80) | INC_X(0x20) | DRAW(0x10)  */
	io_write16_le(c, 0x9ae8, 0xc0b0);

	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 8 * 1024 + 20,
	    px, 4, MEM_READ));
	CHECK_EQ(px[0], 0x37);
	CHECK_EQ(px[3], 0x37);
	CHECK(rw(c, PCI_MEM_BASE + 0x10000000ULL + 9 * 1024 + 20,
	    px, 4, MEM_READ));
	CHECK_EQ(px[0], 0x37);
	CHECK_EQ(px[3], 0x37);

	/*  AIX X11 polls VRETRACE via 16-bit BE read at 0x3da, checking bit 3
	    in the low byte (0x3db). Verify 0x3db mirrors 0x3da's VRETRACE.  */
	{
		unsigned char st[2] = { 0, 0 };
		int saw_vret = 0, i;

		for (i = 0; i < 4; i++) {
			CHECK(rw(c, ISA_WINDOW + 0x3da, st, 2, MEM_READ));
			if (st[1] & 0x08)
				saw_vret = 1;
		}
		CHECK(saw_vret);
	}
}


static void write_le32_ram(struct cpu *c, uint64_t paddr, uint32_t val)
{
	unsigned char b[4];

	b[0] = (unsigned char) (val & 0xffU);
	b[1] = (unsigned char) ((val >> 8) & 0xffU);
	b[2] = (unsigned char) ((val >> 16) & 0xffU);
	b[3] = (unsigned char) ((val >> 24) & 0xffU);
	CHECK(rw(c, paddr, b, 4, MEM_WRITE));
}


static uint32_t read_le32_ram(struct cpu *c, uint64_t paddr)
{
	unsigned char b[4] = { 0, 0, 0, 0 };

	CHECK(rw(c, paddr, b, 4, MEM_READ));
	return (uint32_t) b[0] | ((uint32_t) b[1] << 8) |
	    ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24);
}


static void test_sym53c810_scripts(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	uint32_t io_bar = 0x00001000U;
	uint32_t script_pa = 0x00030000U;
	uint32_t sub_pa = 0x00030100U;
	uint32_t dst_pa = 0x00030200U;
	uint32_t pci_dma = 0x80000000U;

	/*  Configure sym53c810 (dev 12) I/O BAR0 at 0x1000 and enable I/O+BM:  */
	pci_type1_write32(c, 0, 12, 0, 0x10, io_bar);
	pci_type1_write32(c, 0, 12, 0, 0x04, 0x00000005U);

	/*  Write sentinel to SCRATCHB (reg 0x5c) and set DMODE_SIOM (0x20):  */
	io_write32_le(c, io_bar + 0x5c, 0x12345678U);
	io_write8(c, io_bar + 0x38, 0x20);		/*  DMODE = SIOM  */

	/*  Main script at script_pa:
	      CALL sub_pa        (saves return address in TEMP)
	      INT 0x00000042     (only reached if TEMP survived MOVE MEMORY!)  */
	write_le32_ram(c, script_pa + 0, 0x88080000U);	/*  CALL TRUE  */
	write_le32_ram(c, script_pa + 4, pci_dma + sub_pa);
	write_le32_ram(c, script_pa + 8, 0x98080000U);	/*  INT TRUE  */
	write_le32_ram(c, script_pa + 12, 0x00000042U);

	/*  Subroutine at sub_pa:
	      MOVE MEMORY 4, (io_bar + 0x5c), dst_pa   (uses DMODE_SIOM!)
	      RETURN TRUE                               (jumps to TEMP)  */
	write_le32_ram(c, sub_pa + 0, 0xc0000004U);	/*  MOVE MEMORY 4  */
	write_le32_ram(c, sub_pa + 4, io_bar + 0x5c);	/*  src = SCRATCHB  */
	write_le32_ram(c, sub_pa + 8, pci_dma + dst_pa);/*  dst = RAM  */
	write_le32_ram(c, sub_pa + 12, 0x90080000U);	/*  RETURN TRUE  */
	write_le32_ram(c, sub_pa + 16, 0x00000000U);

	write_le32_ram(c, dst_pa, 0x00000000U);

	/*  Start SCRIPTS by writing DSP (reg 0x2c):  */
	io_write32_le(c, io_bar + 0x2c, pci_dma + script_pa);

	/*  Verify DMODE_SIOM copied SCRATCHB -> dst_pa and RETURN used
	    uncorrupted TEMP to reach INT 0x42:  */
	CHECK_EQ(read_le32_ram(c, dst_pa), 0x12345678U);
	CHECK_EQ(io_read32_le(c, io_bar + 0x30), 0x00000042U);	/*  DSPS  */
	CHECK_EQ(io_read32_le(c, io_bar + 0x1c), pci_dma + script_pa + 8);
}


static void write_be32_ram(struct cpu *c, uint64_t paddr, uint32_t val)
{
	unsigned char b[4];

	b[0] = (unsigned char) ((val >> 24) & 0xffU);
	b[1] = (unsigned char) ((val >> 16) & 0xffU);
	b[2] = (unsigned char) ((val >> 8) & 0xffU);
	b[3] = (unsigned char) (val & 0xffU);
	CHECK(rw(c, paddr, b, 4, MEM_WRITE));
}


/*
 *  Verify PReP PowerPC Little-Endian transition (port 0x92 bit 1 + MSR[ILE|LE]
 *  + 0x38010138 palindrome sled), 32-bit SPRG2 writes, and LE hardware
 *  page-table walks (PTEH at pte+4, PTEL at pte+0 in true-LE RAM).
 */
static void test_ppc_prep_le(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	uint32_t be_code = 0x00020000U;
	uint32_t le_code = 0x00021000U;
	uint32_t data_pa = 0x00022000U;
	uint32_t sdr1_pa = 0x00040000U;
	/*  Virtual 0x10022000 -> segment 1 (VSID 1), page 0x0022, hash1 = 0x23. */
	uint32_t pteg_pa = sdr1_pa + (0x23U << 6);
	uint32_t pteh = 0x80000080U;	/*  V=1, VSID=1 (<<7), H=0, API=0  */
	uint32_t ptel = data_pa | 0x192U; /*  R=1, C=1, M=1, PP=2 (RW)  */
	uint64_t paddr = 0;
	int i;

	/*  Set up BE transition code at be_code:
	      lis r3, 0x8000; ori r3, r3, 0x0092   ; port 0x92
	      li  r4, 2
	      stb r4, 0(r3)                        ; latch bytelane_swap = 1
	      lis r5, 0x0002; ori r5, r5, 0x1000   ; SRR0 = le_code
	      mtspr srr0, r5
	      lis r5, 0x0001; ori r5, r5, 0x1001   ; SRR1 = ILE | ME | LE
	      mtspr srr1, r5
	      rfi                                  ; jump to le_code in LE  */
	write_be32_ram(c, be_code + 0x00, 0x3c608000U);
	write_be32_ram(c, be_code + 0x04, 0x60630092U);
	write_be32_ram(c, be_code + 0x08, 0x38800002U);
	write_be32_ram(c, be_code + 0x0c, 0x98830000U);
	write_be32_ram(c, be_code + 0x10, 0x3ca00002U);
	write_be32_ram(c, be_code + 0x14, 0x60a51000U);
	write_be32_ram(c, be_code + 0x18, 0x7cba03a6U);	/*  mtspr srr0, r5  */
	write_be32_ram(c, be_code + 0x1c, 0x3ca00001U);
	write_be32_ram(c, be_code + 0x20, 0x60a51001U);
	write_be32_ram(c, be_code + 0x24, 0x7cbb03a6U);	/*  mtspr srr1, r5  */
	write_be32_ram(c, be_code + 0x28, 0x4c000064U);	/*  rfi  */

	/*  Prepare le_code in BE pre-swapped doubleword format (matching NT
	    4.0's BE boot stub before the 0x38010138 palindrome flips RAM to
	    true little-endian). Each pair (w0, w1) of LE instructions becomes
	    (bswap(w1), bswap(w0)) before the 64-bit doubleword reversal, which
	    is simply writing w1 as LE at +0 and w0 as LE at +4... wait:
	    let's write the true-LE bytes in reverse per 8-byte doubleword:
	      dw[0]: instr0 = 0x38010138 (palindrome), instr1 = 0x3ca0cafe (lis r5,0xcafe)
	      dw[1]: instr2 = 0x60a5babe (ori r5,r5,0xbabe), instr3 = 0x7cb243a6 (mtspr sprg2,r5)
	      dw[2]: instr4 = 0x7cc242a6 (mfspr r6,sprg2),   instr5 = 0x90c70000 (stw r6,0(r7))
	      dw[3]: instr6 = 0x81070000 (lwz r8,0(r7)),     instr7 = 0x48000000 (b .)  */
	{
		static const uint32_t le_insns[8] = {
			0x38010138U,	/*  addi r0, r1, 0x0138 (palindrome) */
			0x3ca0cafeU,	/*  lis r5, 0xcafe  */
			0x60a5babeU,	/*  ori r5, r5, 0xbabe  */
			0x7cb243a6U,	/*  mtspr sprg2, r5  */
			0x7cd242a6U,	/*  mfspr r6, sprg2  */
			0x90c70000U,	/*  stw r6, 0(r7)  */
			0x81070000U,	/*  lwz r8, 0(r7)  */
			0x48000000U	/*  b .  */
		};
		for (i = 0; i < 8; i += 2) {
			/*  Before the 8-byte doubleword swap:
			    w_even (LE at +0..3) sits reversed at +7..4 (= BE at +4),
			    w_odd  (LE at +4..7) sits reversed at +3..0 (= BE at +0).  */
			write_be32_ram(c, le_code + (uint32_t) i * 4,
			    le_insns[i + 1]);
			write_be32_ram(c, le_code + (uint32_t) i * 4 + 4,
			    le_insns[i]);
		}
	}

	c->pc = be_code;
	c->cd.ppc.msr = PPC_MSR_ME;
	c->cd.ppc.spr[SPR_DEC] = 0x7fffffff;
	c->cd.ppc.gpr[1] = 0x1000;
	c->cd.ppc.gpr[7] = data_pa;
	c->cd.ppc.gpr[6] = 0;
	c->cd.ppc.gpr[8] = 0;
	c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
	c->invalidate_code_translation(c, 0, INVALIDATE_ALL);
	c->running = 1;
	c->run_instr(c);

	CHECK_EQ(c->pc, le_code + 28);
	CHECK_EQ(c->cd.ppc.bytelane_swap, 1);
	CHECK((c->cd.ppc.msr & PPC_MSR_LE) != 0);
	CHECK_EQ((uint32_t) c->cd.ppc.gpr[0], 0x1138U);
	CHECK_EQ((uint32_t) c->cd.ppc.gpr[6], 0xcafebabeU);
	CHECK_EQ((uint32_t) c->cd.ppc.gpr[8], 0xcafebabeU);
	CHECK_EQ(read_le32_ram(c, data_pa), 0xcafebabeU);

	/*  Verify LE hardware page-table walk (PTEH at +4, PTEL at +0 in LE): */
	write_le32_ram(c, pteg_pa + 0, ptel);
	write_le32_ram(c, pteg_pa + 4, pteh);
	c->cd.ppc.spr[SPR_SDR1] = sdr1_pa;
	c->cd.ppc.sr[1] = 1;
	c->cd.ppc.msr |= PPC_MSR_DR;
	CHECK_EQ(c->translate_v2p(c, 0x10022123ULL, &paddr, FLAG_NOEXCEPTIONS), 2);
	CHECK_EQ(paddr, (uint64_t) data_pa + 0x123ULL);
}


/*
 *  Verify PowerPC icbi invalidates cached dyntrans translations when code in
 *  RAM is overwritten in-place (required by OS/2 Warp PPC bootloaders).
 */
static void test_ppc_icbi(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	uint32_t code_pa = 0x00028000U;
	uint32_t target_pa = 0x00029000U;

	/*  Start in big-endian real mode (no bytelane swap):  */
	c->cd.ppc.bytelane_swap = 0;
	c->cd.ppc.bytelane_swap_latch = 0;
	c->cd.ppc.msr = PPC_MSR_ME;
	c->cd.ppc.spr[SPR_DEC] = 0x7fffffff;
	c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
	c->invalidate_code_translation(c, 0, INVALIDATE_ALL);

	/*  First execute target_pa with "li r3, 0x11; b .":  */
	write_be32_ram(c, target_pa + 0, 0x38600011U);
	write_be32_ram(c, target_pa + 4, 0x48000000U);
	c->pc = target_pa;
	c->cd.ppc.gpr[3] = 0;
	c->running = 1;
	c->run_instr(c);
	CHECK_EQ((uint32_t) c->cd.ppc.gpr[3], 0x11U);

	/*  Overwrite target_pa directly (simulating DMA) with "li r3, 0x77; b .",
	    then run a small stub that executes icbi on target_pa and branches
	    to target_pa:  */
	write_be32_ram(c, target_pa + 0, 0x38600077U);
	write_be32_ram(c, code_pa + 0x00, 0x3c800002U);	/*  lis r4, 0x0002  */
	write_be32_ram(c, code_pa + 0x04, 0x60849000U);	/*  ori r4, r4, 0x9000 */
	write_be32_ram(c, code_pa + 0x08, 0x7c0027acU);	/*  icbi 0, r4  */
	write_be32_ram(c, code_pa + 0x0c, 0x4c00012cU);	/*  isync  */
	write_be32_ram(c, code_pa + 0x10, 0x7c8903a6U);	/*  mtctr r4  */
	write_be32_ram(c, code_pa + 0x14, 0x4e800420U);	/*  bctr  */

	c->pc = code_pa;
	c->cd.ppc.gpr[3] = 0;
	c->running = 1;
	c->run_instr(c);
	CHECK_EQ((uint32_t) c->cd.ppc.gpr[3], 0x77U);
}


/*
 *  Verify Western Digital Paradise WD90C24A PCI VGA + 2D BitBLT on Model 850.
 */
static void test_wd90c24a(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	static const char expected_rev[] = "WD90C24AREV";
	unsigned char px[8];
	uint32_t id, bar0;
	int i;

	/*  PCI dev 14 on ibm850 is WD90C24A (vendor 0x101c, device 0xc24a):  */
	id = pci_type1_read32(c, 0, 14, 0, 0);
	CHECK_EQ(id, 0xc24a101cU);

	/*  CR29[2:0] == 5 unlocks "WD90C24AREV" signature at CR31..CR3B:  */
	io_write8(c, 0x3d4, 0x29);
	io_write8(c, 0x3d5, 0x05);
	for (i = 0; i < 11; i++) {
		io_write8(c, 0x3d4, (uint8_t) (0x31 + i));
		CHECK_EQ(io_read8(c, 0x3d5), (uint8_t) expected_rev[i]);
	}
	io_write8(c, 0x3d4, 0x29);
	io_write8(c, 0x3d5, 0x00);

	/*  Relocate BAR0 to 0x12000000 via PCI config write and verify VRAM:  */
	pci_type1_write32(c, 0, 14, 0, 0x10, 0x12000000U);
	bar0 = pci_type1_read32(c, 0, 14, 0, 0x10);
	CHECK_EQ(bar0, 0x12000000U);

	px[0] = 0x55; px[1] = 0xaa;
	CHECK(rw(c, PCI_MEM_BASE + 0x12000000ULL + 32, px, 2, MEM_WRITE));
	px[0] = px[1] = 0;
	CHECK(rw(c, PCI_MEM_BASE + 0x12000000ULL + 32, px, 2, MEM_READ));
	CHECK_EQ(px[0], 0x55);
	CHECK_EQ(px[1], 0xaa);

	/*  WD90C24A BitBLT solid color fill via ISA ports 0x23c0..0x23c7:  */
	io_write16_le(c, 0x23c0, 0x0001);	/*  select BitBLT block 1  */
	io_write16_le(c, 0x23c2, 0x1000);	/*  reg 1: control 2 = 0  */
	io_write16_le(c, 0x23c2, 0x4100);	/*  reg 4: dst low = 0x100  */
	io_write16_le(c, 0x23c2, 0x5000);	/*  reg 5: dst high = 0  */
	io_write16_le(c, 0x23c2, 0x6008);	/*  reg 6: width = 8  */
	io_write16_le(c, 0x23c2, 0x7002);	/*  reg 7: height = 2  */
	io_write16_le(c, 0x23c2, 0x8020);	/*  reg 8: pitch = 32  */
	io_write16_le(c, 0x23c2, 0xa03c);	/*  reg 10: fg = 0x3c  */
	io_write16_le(c, 0x23c2, 0xe0ff);	/*  reg 14: mask = 0xff  */
	/*  reg 0: execute (1<<11) | fixed-color source (2<<2) = 0x0808  */
	io_write16_le(c, 0x23c2, 0x0808);

	CHECK(rw(c, PCI_MEM_BASE + 0x12000000ULL + 0x100, px, 8, MEM_READ));
	CHECK_EQ(px[0], 0x3c);
	CHECK_EQ(px[7], 0x3c);
	CHECK(rw(c, PCI_MEM_BASE + 0x12000000ULL + 0x120, px, 8, MEM_READ));
	CHECK_EQ(px[0], 0x3c);
	CHECK_EQ(px[7], 0x3c);
}


static uint8_t pcic_read(struct cpu *c, uint16_t base, uint8_t reg)
{
	io_write8(c, base, reg);
	return io_read8(c, base + 1);
}


static void pcic_write(struct cpu *c, uint16_t base, uint8_t reg, uint8_t val)
{
	io_write8(c, base, reg);
	io_write8(c, base + 1, val);
}


/*
 *  Verify dual Intel 82365SL PCIC (ISA 0x3e0..0x3e7) + IBM Credit Card
 *  Adapter for Ethernet II (DP8390D / NE2000): CIS attribute ROM, MAC PROM,
 *  I/O window routing, Remote DMA, internal loopback TX->RX ring buffer, and
 *  ISR/IMR status.
 */
static void test_pcic_and_dp8390(struct machine *m)
{
	struct cpu *c = m->cpus[0];
	uint8_t cis[4], mac[6], frame[64], rx_hdr[4], rx_body[64];
	int i;

	/*  Both 82365SL controllers identify as 0x83 (Mem+IO, Rev 1):  */
	CHECK_EQ(pcic_read(c, 0x3e0, 0x00), 0x83);
	CHECK_EQ(pcic_read(c, 0x3e0, 0x40), 0x83);
	CHECK_EQ(pcic_read(c, 0x3e2, 0x00), 0x83);
	CHECK_EQ(pcic_read(c, 0x3e2, 0x40), 0x83);

	/*  Card present in controller 0 socket 0 (CD1|CD2 = 0x0c), empty in 1: */
	CHECK_EQ(pcic_read(c, 0x3e0, 0x01) & 0x0c, 0x0c);
	CHECK_EQ(pcic_read(c, 0x3e0, 0x41) & 0x0c, 0x00);

	/*  Map PCIC mem window 0 at sys 0x000e0000..0x000e0fff -> card attr 0x0
	    (card_add = 0x3f20000 so (0xe0000 + 0x3f20000) & 0x3ffffff == 0):  */
	pcic_write(c, 0x3e0, 0x10, 0xe0);	/*  start LSB = 0xe0000  */
	pcic_write(c, 0x3e0, 0x11, 0x00);	/*  start MSB = 0  */
	pcic_write(c, 0x3e0, 0x12, 0xe0);	/*  stop LSB = 0xe0fff  */
	pcic_write(c, 0x3e0, 0x13, 0x00);	/*  stop MSB = 0  */
	pcic_write(c, 0x3e0, 0x14, 0x20);	/*  card_add LSB = 0x20000  */
	pcic_write(c, 0x3e0, 0x15, 0x7f);	/*  card_add MSB = 0x3f | regspace */
	pcic_write(c, 0x3e0, 0x06, 0x01);	/*  enable MEM0  */

	/*  Read CISTPL_DEVICE (0x01) and CISTPL_MANFID (0x20: 0x00a4, 0x0002): */
	CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0x00, &cis[0], 1, MEM_READ));
	CHECK_EQ(cis[0], 0x01);
	CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0x20, &cis[0], 1, MEM_READ));
	CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0x24, &cis[1], 1, MEM_READ));
	CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0x26, &cis[2], 1, MEM_READ));
	CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0x28, &cis[3], 1, MEM_READ));
	CHECK_EQ(cis[0], 0x20);
	CHECK_EQ(cis[1], 0xa4);
	CHECK_EQ(cis[2], 0x00);
	CHECK_EQ(cis[3], 0x02);

	/*  Read IBM Ethernet II station MAC at attribute offset 0x0ff0..0x0ffb: */
	for (i = 0; i < 6; i++) {
		CHECK(rw(c, PCI_MEM_BASE + 0xe0000ULL + 0xff0ULL +
		    (uint64_t) (i * 2), &mac[i], 1, MEM_READ));
	}

	/*  Disable MEM0 and enable I/O window 0 at ISA 0x0300..0x031f:  */
	pcic_write(c, 0x3e0, 0x08, 0x00);	/*  IO0 start LSB  */
	pcic_write(c, 0x3e0, 0x09, 0x03);	/*  IO0 start MSB  */
	pcic_write(c, 0x3e0, 0x0a, 0x1f);	/*  IO0 stop LSB   */
	pcic_write(c, 0x3e0, 0x0b, 0x03);	/*  IO0 stop MSB   */
	pcic_write(c, 0x3e0, 0x06, 0x40);	/*  enable IO0 only  */

	/*  Reset DP8390 via NE2000 reset port 0x31f and verify ISR_RST:  */
	(void) io_read8(c, 0x31f);
	CHECK((io_read8(c, 0x307) & 0x80) != 0);

	/*  Read MAC PROM via Remote DMA (RSAR=0x0000, RBCR=12) and match:  */
	io_write8(c, 0x300, 0x21);		/*  CR: Page 0, Abort DMA, STP  */
	io_write8(c, 0x30e, 0x49);		/*  DCR: 16-bit WTS, normal  */
	io_write8(c, 0x30a, 12);		/*  RBCR0 = 12  */
	io_write8(c, 0x30b, 0);			/*  RBCR1 = 0   */
	io_write8(c, 0x308, 0);			/*  RSAR0 = 0   */
	io_write8(c, 0x309, 0);			/*  RSAR1 = 0   */
	io_write8(c, 0x300, 0x0a);		/*  CR: Remote Read + STA  */
	for (i = 0; i < 6; i++) {
		uint8_t b0 = io_read8(c, 0x310);
		uint8_t b1 = io_read8(c, 0x310);
		CHECK_EQ(b0, mac[i]);
		CHECK_EQ(b1, mac[i]);
	}
	CHECK((io_read8(c, 0x307) & 0x40) != 0);	/*  ISR_RDC set  */

	/*  Configure RX ring [0x46..0x80), loopback TX, write 64-byte frame
	    to TX page 0x40 via Remote DMA, transmit, and verify RX ring:  */
	io_write8(c, 0x300, 0x21);		/*  CR: Page 0, STP  */
	io_write8(c, 0x301, 0x46);		/*  PSTART = 0x46  */
	io_write8(c, 0x302, 0x80);		/*  PSTOP  = 0x80  */
	io_write8(c, 0x303, 0x46);		/*  BNRY   = 0x46  */
	io_write8(c, 0x307, 0xff);		/*  clear ISR  */
	io_write8(c, 0x30c, 0x14);		/*  RCR: PRO | AB  */
	io_write8(c, 0x30d, 0x02);		/*  TCR: internal loopback  */
	io_write8(c, 0x300, 0x61);		/*  CR: Page 1, STP  */
	io_write8(c, 0x307, 0x47);		/*  CURR = 0x47  */
	io_write8(c, 0x300, 0x22);		/*  CR: Page 0, STA  */

	memset(frame, 0, sizeof(frame));
	memcpy(frame + 0, mac, 6);		/*  dst = our MAC  */
	memcpy(frame + 6, mac, 6);		/*  src = our MAC  */
	frame[12] = 0x08; frame[13] = 0x00;
	for (i = 14; i < 64; i++)
		frame[i] = (uint8_t) (i ^ 0x5a);

	io_write8(c, 0x30a, 64);		/*  RBCR0 = 64  */
	io_write8(c, 0x30b, 0);
	io_write8(c, 0x308, 0x00);		/*  RSAR = 0x4000  */
	io_write8(c, 0x309, 0x40);
	io_write8(c, 0x300, 0x12);		/*  CR: Remote Write + STA  */
	for (i = 0; i < 64; i++)
		io_write8(c, 0x310, frame[i]);

	io_write8(c, 0x307, 0xff);		/*  clear ISR  */
	io_write8(c, 0x304, 0x40);		/*  TPSR = 0x40  */
	io_write8(c, 0x305, 64);		/*  TBCR0 = 64  */
	io_write8(c, 0x306, 0);			/*  TBCR1 = 0  */
	io_write8(c, 0x300, 0x26);		/*  CR: TXP | STA | Abort  */

	/*  Verify both PTX (0x02) and PRX (0x01) fired and CURR advanced:  */
	CHECK_EQ(io_read8(c, 0x307) & 0x03, 0x03);
	io_write8(c, 0x300, 0x62);		/*  Page 1  */
	CHECK_EQ(io_read8(c, 0x307), 0x48);	/*  CURR == 0x48  */

	/*  Read back 4-byte RX header + 64-byte frame from page 0x47:  */
	io_write8(c, 0x300, 0x22);		/*  Page 0  */
	io_write8(c, 0x30a, 68);
	io_write8(c, 0x30b, 0);
	io_write8(c, 0x308, 0x00);
	io_write8(c, 0x309, 0x47);
	io_write8(c, 0x300, 0x0a);		/*  Remote Read  */
	for (i = 0; i < 4; i++)
		rx_hdr[i] = io_read8(c, 0x310);
	for (i = 0; i < 64; i++)
		rx_body[i] = io_read8(c, 0x310);

	CHECK_EQ(rx_hdr[0], 0x01);		/*  RSR_PRX  */
	CHECK_EQ(rx_hdr[1], 0x48);		/*  next_page == 0x48  */
	CHECK_EQ((uint16_t) rx_hdr[2] | ((uint16_t) rx_hdr[3] << 8), 72);
	CHECK(memcmp(rx_body, frame, 64) == 0);
}


int main(void)
{
	struct machine *m860, *m850;

	ppc_init();

	m860 = setup_machine("ibm860");
	CHECK_EQ(m860->machine_subtype, MACHINE_PREP_IBM860);
	CHECK_EQ(m860->physical_ram_in_mb, 32);
	CHECK(m860->md.rs6000_860 != NULL);
	test_rom_mirroring(m860);
	test_isa_and_board_regs(m860, 1);
	test_nvram(m860);
	test_pci_and_intack(m860);
	test_s3_aurora(m860);
	test_sym53c810_scripts(m860);
	test_ppc_prep_le(m860);
	test_ppc_icbi(m860);
	test_pcic_and_dp8390(m860);

	m850 = setup_machine("ibm850");
	CHECK_EQ(m850->machine_subtype, MACHINE_PREP_IBM850);
	CHECK_EQ(m850->physical_ram_in_mb, 32);
	CHECK(m850->md.rs6000_860 != NULL);
	test_isa_and_board_regs(m850, 0);
	test_wd90c24a(m850);

	return unit_result();
}
