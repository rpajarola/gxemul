/*
 *  Unit tests for BBN Butterfly TC2000 components (src/devices/dev_tc2000.c):
 *   - NUMA physical address encoding / decoding (bypass, bank, pnode, offset)
 *   - CMRAM and Interleaver RAM address indexing & read/write round-trips
 *   - 4.3BSD big-endian UFS1 standalone file extraction (direct & indirect)
 *   - BBN nX ZMAGIC a.out loader, synthetic MC88200 page tables, bootinfo
 *   - TCS shared-memory mailbox commands and TX console ring draining
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dev_tc2000.h"
#include "guest_time.h"
#include "memory.h"
#include "unit.h"


static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static uint32_t rd32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}


static void test_numa_paddr_encoding(void)
{
	uint32_t pnode = 0, offset = 0;
	int bypass = 0;

	/*  Node 0, bank 0, switch vs bypass:  */
	CHECK_EQ(tc2000_memoffset_to_paddr(0, 0x00010000U, 0), 0x00010000U);
	CHECK_EQ(tc2000_memoffset_to_paddr(0, 0x00010000U, 1), 0x80010000U);

	/*  Node 0, bank 1 (8..16 MB):  */
	CHECK_EQ(tc2000_memoffset_to_paddr(0, 0x00801234U, 0), 0x20001234U);
	CHECK_EQ(tc2000_memoffset_to_paddr(0, 0x00801234U, 1), 0xa0001234U);

	/*  Node 5, bank 2 (16..24 MB), offset 0x01123456:  */
	uint32_t pa = tc2000_memoffset_to_paddr(5, 0x01123456U, 0);
	CHECK_EQ(pa, (2U << 29) | (5U << 23) | 0x00123456U);
	tc2000_paddr_decode(pa, &pnode, &offset, &bypass);
	CHECK_EQ(pnode, 5U);
	CHECK_EQ(offset, 0x01123456U);
	CHECK_EQ(bypass, 0);

	/*  Node 63, bank 3, bypass=1:  */
	pa = tc2000_memoffset_to_paddr(63, 0x01ffffffU, 1);
	CHECK_EQ(pa, 0xffffffffU);
	tc2000_paddr_decode(pa, &pnode, &offset, &bypass);
	CHECK_EQ(pnode, 63U);
	CHECK_EQ(offset, 0x01ffffffU);
	CHECK_EQ(bypass, 1);
}


static void test_cmram_and_interleaver(void)
{
	struct tc2000_data *d = dev_tc2000_create_standalone(16, 1);

	/*  CMRAM intercept source addresses (0x82000001 vs 0x82004001) must
	    map to distinct entries within TC2000_CMRAM_ENTRIES:  */
	uint32_t idx0 = tc2000_cmram_index(0x82000001U);
	uint32_t idx1 = tc2000_cmram_index(0x82004001U);
	CHECK(idx0 < TC2000_CMRAM_ENTRIES);
	CHECK(idx1 < TC2000_CMRAM_ENTRIES);
	CHECK(idx0 != idx1);

	dev_tc2000_cmram_write(d, 0x82000001U, 0x90000000U);
	dev_tc2000_cmram_write(d, 0x82004001U, 0xdf010000U);
	CHECK_EQ(dev_tc2000_cmram_read(d, 0x82000001U), 0x90000000U);
	CHECK_EQ(dev_tc2000_cmram_read(d, 0x82004001U), 0xdf010000U);

	/*  Interleaver index bounds & distinctness:  */
	uint32_t ii0 = tc2000_interleaver_index(0x00000000U);
	uint32_t ii1 = tc2000_interleaver_index(0x10008003U);
	CHECK(ii0 < TC2000_INTERLEAVER_ENTRIES);
	CHECK(ii1 < TC2000_INTERLEAVER_ENTRIES);
	CHECK(ii0 != ii1);

	dev_tc2000_free_standalone(d);
}


static void test_ufs1_extract(void)
{
	/*  Build a minimal 256 KB 4.3BSD UFS1 big-endian filesystem image
	    with bsize=8192, fsize=1024, frag=8, iblkno=32, ipg=256, fpg=256.
	    Root inode 2 has a directory pointing to inode 3 ("vmunix", 14
	    blocks = 112 KB so both direct and single-indirect blocks are
	    exercised!).  */
	const size_t img_len = 256U * 1024U;
	const uint32_t fsize = 1024U;
	const uint32_t bsize = 8192U;
	const uint32_t iblkno = 32U;
	uint8_t *img = (uint8_t *)calloc(1, img_len);
	CHECK(img != NULL);

	/*  Reject non-UFS1 buffer before superblock is written:  */
	CHECK_EQ(tc2000_is_ufs1_image(img, img_len), 0);
	CHECK_EQ(tc2000_is_ufs1_image(img, 1024), 0);

	/*  Superblock at byte offset 8192:  */
	uint8_t *sb = img + 8192U;
	wr32(sb + 16U, iblkno);
	wr32(sb + 48U, bsize);
	wr32(sb + 52U, fsize);
	wr32(sb + 56U, 8U);
	wr32(sb + 184U, 256U);
	wr32(sb + 188U, 256U);
	wr32(sb + 1372U, 0x00011954U);
	CHECK_EQ(tc2000_is_ufs1_image(img, img_len), 1);

	/*  Root inode (ino 2) at iblkno*fsize + 2*128:  */
	uint8_t *root_ino = img + iblkno * fsize + 2U * 128U;
	const uint32_t dir_frag = 64U;
	wr32(root_ino + 12U, 512U);		/*  di_size  */
	wr32(root_ino + 40U, dir_frag);		/*  di_db[0]  */

	/*  Directory block at dir_frag * fsize: ".", "vmunix" (ino 3):  */
	uint8_t *dir = img + dir_frag * fsize;
	wr32(dir + 0U, 2U);
	wr16(dir + 4U, 12U);
	wr16(dir + 6U, 1U);
	dir[8] = '.';

	wr32(dir + 12U, 3U);
	wr16(dir + 16U, 500U);
	wr16(dir + 18U, 6U);
	memcpy(dir + 20U, "vmunix", 6);

	/*  Inode 3 ("vmunix"): 14 * 8192 = 114688 bytes (12 direct + 2
	    single-indirect blocks):  */
	uint8_t *file_ino = img + iblkno * fsize + 3U * 128U;
	const size_t file_size = 14U * bsize;
	wr32(file_ino + 12U, (uint32_t)file_size);

	uint32_t next_frag = 72U;
	for (uint32_t blk = 0; blk < 12U; blk++) {
		wr32(file_ino + 40U + blk * 4U, next_frag);
		memset(img + next_frag * fsize, (int)(0x30U + blk), bsize);
		next_frag += 8U;
	}
	/*  Single-indirect block at next_frag:  */
	uint32_t ind_frag = next_frag;
	wr32(file_ino + 40U + 12U * 4U, ind_frag);
	next_frag += 8U;
	for (uint32_t j = 0; j < 2U; j++) {
		wr32(img + ind_frag * fsize + j * 4U, next_frag);
		memset(img + next_frag * fsize, (int)(0x50U + j), bsize);
		next_frag += 8U;
	}

	uint8_t *out = NULL;
	size_t out_len = 0;
	CHECK_EQ(tc2000_ufs1_extract_file(img, img_len, "/vmunix",
	    &out, &out_len), 1);
	CHECK_EQ(out_len, file_size);
	CHECK_EQ(out[0], 0x30U);
	CHECK_EQ(out[11U * bsize], 0x3bU);
	CHECK_EQ(out[12U * bsize], 0x50U);
	CHECK_EQ(out[13U * bsize + bsize - 1U], 0x51U);
	free(out);

	/*  Missing file returns 0 cleanly:  */
	out = NULL;
	out_len = 0;
	CHECK_EQ(tc2000_ufs1_extract_file(img, img_len, "nonexistent",
	    &out, &out_len), 0);
	CHECK(out == NULL);

	free(img);
}


static void test_aout_loader_and_tcs(void)
{
	struct tc2000_data *d = dev_tc2000_create_standalone(16, 1);
	uint8_t *ram = dev_tc2000_node_ram(d, 0);
	CHECK(ram != NULL);
	CHECK_EQ(dev_tc2000_node_ram_size(d), 16U * 1024U * 1024U);

	/*  Build a synthetic TC2000 ZMAGIC a.out (text=0x4000, data=0x2000,
	    bss=0x1000, entry=0xc0016c08):  */
	const size_t a_text = 0x4000U;
	const size_t a_data = 0x2000U;
	const size_t a_bss = 0x1000U;
	const size_t total = 0x2000U + a_text + a_data;
	uint8_t *aout = (uint8_t *)calloc(1, total);
	CHECK(aout != NULL);

	wr32(aout + 0U, 0x0000010bU);
	wr32(aout + 4U, (uint32_t)a_text);
	wr32(aout + 8U, (uint32_t)a_data);
	wr32(aout + 12U, (uint32_t)a_bss);
	wr32(aout + 16U, 0U);
	wr32(aout + 20U, 0xc0016c08U);
	aout[0x2000U] = 0xde;
	aout[0x2000U + a_text] = 0xad;

	/*  Pre-dirty BSS region to verify loader clears it:  */
	memset(ram + 0x00014000U + a_data, 0x55, a_bss);

	uint64_t entry = 0;
	CHECK_EQ(dev_tc2000_load_aout(d, aout, total, &entry), 1);
	CHECK_EQ(entry, 0xc0016c08ULL);

	/*  Verify text @ 0x10000, data @ 0x14000, zeroed BSS @ 0x16000:  */
	CHECK_EQ(ram[0x00010000U], 0xde);
	CHECK_EQ(ram[0x00014000U], 0xad);
	CHECK_EQ(ram[0x00016000U], 0x00);
	CHECK_EQ(ram[0x00016fffU], 0x00);

	/*  Verify bootinfo block & TCS node table (1-based pnode = 1):  */
	CHECK_EQ(ram[TC2000_BOOTINFO_OFFSET + 4U], 7U);
	CHECK_EQ(rd16(ram + TC2000_TCS_MY_NODE), 1U);
	CHECK_EQ(ram[TC2000_TCS_NODE_TABLE + 0U], 0xffU);
	CHECK_EQ(ram[TC2000_TCS_NODE_TABLE + 1U], 'C');
	CHECK_EQ(ram[TC2000_TCS_NODE_TABLE + 2U], 0xffU);
	CHECK_EQ(ram[TC2000_TCS_NODE_TABLE + 511U], 0xffU);

	/*  Verify synthetic segment table entries at 0x003e0000 (on pnode 1):  */
	CHECK_EQ(rd32(ram + TC2000_INIT_PT_PHYS + (0xc0000000U >> 22) * 4U),
	    tc2000_memoffset_to_paddr(1U, TC2000_INIT_PT_PHYS + 0x1000U, 0) | 1U);
	CHECK_EQ(rd32(ram + TC2000_INIT_PT_PHYS + (0xc1000000U >> 22) * 4U),
	    tc2000_memoffset_to_paddr(1U, TC2000_INIT_PT_PHYS + 0x2000U, 0) | 1U);
	CHECK_EQ(rd32(ram + TC2000_INIT_PT_PHYS + (0xfe000000U >> 22) * 4U),
	    tc2000_memoffset_to_paddr(1U, TC2000_INIT_PT_PHYS + 0x3000U, 0) | 1U);

	/*  Verify bad magic is rejected:  */
	wr32(aout + 0U, 0xdeadbeefU);
	CHECK_EQ(dev_tc2000_load_aout(d, aout, total, &entry), 0);
	free(aout);

	/*  Test TCS console TX ring draining:  */
	ram[TC2000_TCS_TX_HEAD] = 0;
	ram[TC2000_TCS_TX_BUF + 0] = 'O';
	ram[TC2000_TCS_TX_BUF + 1] = 'K';
	ram[TC2000_TCS_TX_TAIL] = 2;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[TC2000_TCS_TX_HEAD], 2);

	/*  Test TCS SET_VAR / GET_VAR mailbox round-trip:  */
	const uint32_t to_off = 0x00030000U;
	const uint32_t from_off = 0x00030100U;
	wr32(ram + TC2000_TCS_ARGS_TO, to_off);
	wr32(ram + TC2000_TCS_ARGS_FROM, from_off);
	ram[to_off] = 3;
	wr32(ram + to_off + 4U, 0x12345678U);
	ram[TC2000_TCS_STATUS] = 0;
	ram[TC2000_TCS_OFFSET] = 0x24U;		/*  SET_VAR  */
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[TC2000_TCS_OFFSET], 0);
	CHECK_EQ(ram[TC2000_TCS_STATUS], 1);

	ram[to_off] = 3;
	wr32(ram + from_off, 0);
	ram[TC2000_TCS_STATUS] = 0;
	ram[TC2000_TCS_OFFSET] = 0x25U;		/*  GET_VAR  */
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[TC2000_TCS_OFFSET], 0);
	CHECK_EQ(ram[TC2000_TCS_STATUS], 1);
	CHECK_EQ(rd32(ram + from_off), 0x12345678U);

	/*  Test TCS COMP_STATE (subcmd 0x05) for online node 1 vs absent 5:  */
	ram[to_off] = 0x05U;
	wr16(ram + to_off + 2U, 1);
	ram[TC2000_TCS_STATUS] = 0;
	ram[TC2000_TCS_OFFSET] = 0x11U;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[from_off + 4U], 1U);
	CHECK_EQ(ram[from_off + 5U], 1U);

	wr16(ram + to_off + 2U, 5);
	ram[TC2000_TCS_STATUS] = 0;
	ram[TC2000_TCS_OFFSET] = 0x11U;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[from_off + 4U], 0U);
	CHECK_EQ(ram[from_off + 5U], 0U);

	/*  Test TCS GET_TIME uses deterministic virtual guest_time():  */
	guest_time_start_at(628281182);		/*  1989-11-28  */
	ram[TC2000_TCS_STATUS] = 0;
	ram[TC2000_TCS_OFFSET] = 0x27U;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram[TC2000_TCS_STATUS], 1U);
	CHECK_EQ(rd32(ram + from_off), 628281182U);

	dev_tc2000_free_standalone(d);
}


static void test_vme_slave_dma_and_sha(void)
{
	struct tc2000_data *d = dev_tc2000_create_standalone(16, 1);
	uint8_t *ram = dev_tc2000_node_ram(d, 0);
	uint8_t buf[16], rbuf[16];
	uint8_t w2[2], w4[4];
	int i;

	/*  Map VME slave slots 0 and 1 (0x00400000..0x00403fff) to Node 0
	    offsets 0x00100000 and 0x00104000 (non-contiguous 8 KB pages):  */
	dev_tc2000_smram_write(d, 512U + 0U, 0x00100000U | 0x10cU);
	dev_tc2000_smram_write(d, 512U + 1U, 0x00104000U | 0x10cU);

	/*  Write 16 bytes straddling the 8 KB page boundary (0x00401ff8):  */
	for (i = 0; i < 16; i++)
		buf[i] = (uint8_t)(0xa0 + i);
	CHECK_EQ(dev_tc2000_vme_dma_rw(d, 0x00401ff8U, buf, 16, MEM_WRITE), 1);

	/*  Verify first 8 bytes landed at 0x00101ff8 and next 8 at 0x00104000: */
	for (i = 0; i < 8; i++)
		CHECK_EQ(ram[0x00101ff8U + (uint32_t)i], (uint8_t)(0xa0 + i));
	for (i = 0; i < 8; i++)
		CHECK_EQ(ram[0x00104000U + (uint32_t)i], (uint8_t)(0xa8 + i));

	/*  Read back across the same boundary:  */
	memset(rbuf, 0, sizeof(rbuf));
	CHECK_EQ(dev_tc2000_vme_dma_rw(d, 0x00401ff8U, rbuf, 16, MEM_READ), 1);
	CHECK_EQ(memcmp(buf, rbuf, 16), 0);

	/*  Out-of-range VME address must fail cleanly:  */
	CHECK_EQ(dev_tc2000_vme_dma_rw(d, 0x00001000U, rbuf, 4, MEM_READ), 0);

	/*  Interphase V/SCSI 4210 (SHA) reset & CSB check:  */
	wr16(w2, 0x1000U);		/*  BD_RESET  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0002U, w2, 2, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0000U, w2, 2, MEM_READ), 1);
	CHECK_EQ(rd16(w2), 0x0002U);	/*  MSR_BOK  */

	/*  Submit INITIALIZE_CONTROLLER (0x0041) via MCE (+0x010):  */
	wr16(w2, 0x0041U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x00U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0001U);		/*  IE=1  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x02U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0006U);		/*  IRQ level 6  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x0aU, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0xfefeU);		/*  NVEC=0xfe, EVEC=0xfe  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x08U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x00d4U);		/*  CIB offset  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x12U, w2, 2, MEM_WRITE), 1);
	/*  CIB: NVEC=0x06fe, CRBO=0x073c:  */
	wr16(w2, 0x06feU);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x00d4U + 0x04U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x073cU);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x00d4U + 0x0cU, w2, 2, MEM_WRITE), 1);
	/*  MCE: IOPB_OFF=0x0094, TAG=0x11223344, GO=1:  */
	wr16(w2, 0x0094U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0010U + 0x02U, w2, 2, MEM_WRITE), 1);
	wr32(w4, 0x11223344U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0010U + 0x04U, w4, 4, MEM_WRITE), 1);
	wr16(w2, 0x0001U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0010U + 0x00U, w2, 2, MEM_WRITE), 1);

	/*  Verify CRB completion (CRSW=0x0003, TAG=0x11223344) & VME IRQ:  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU, w2, 2, MEM_READ), 1);
	CHECK_EQ(rd16(w2), 0x0003U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU + 4U, w4, 4, MEM_READ), 1);
	CHECK_EQ(rd32(w4), 0x11223344U);
	CHECK_EQ(dev_tc2000_vme_irq_pending(d), (1U << 6));
	CHECK_EQ(dev_tc2000_vme_iack(d, 6), 0xfeU);
	CHECK_EQ(dev_tc2000_vme_irq_pending(d), 0U);

	/*  Acknowledge CRB, start queue mode (SQM -> CRSW_QMS=0x0020):  */
	wr16(w2, 0x0000U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0001U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0002U, w2, 2, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU, w2, 2, MEM_READ), 1);
	CHECK_EQ(rd16(w2), 0x0020U);

	/*  Verify THAW (+0x008) auto-clears bit 0:  */
	wr16(w2, 0x0201U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0008U, w2, 2, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0008U, w2, 2, MEM_READ), 1);
	CHECK_EQ(rd16(w2) & 1U, 0U);

	/*  Submit SCSI pass-through to absent target -> selection timeout 0x30: */
	wr16(w2, 0x0000U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0020U);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x0094U + 0x00U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0094U);		/*  CQE[0] IOPB_OFF = 0x0094  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x001cU + 0x02U, w2, 2, MEM_WRITE), 1);
	wr16(w2, 0x0001U);		/*  CQE[0] GO = 1  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x001cU + 0x00U, w2, 2, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU + 0x00U, w2, 2, MEM_READ), 1);
	CHECK_EQ(rd16(w2), 0x0007U);	/*  CRBV | CCRC | ER  */
	CHECK_EQ(dev_tc2000_sha_access(d, NULL, 0x073cU + 12U + 4U, w2, 2, MEM_READ), 1);
	CHECK_EQ(w2[1], 0x30U);		/*  SHA_ERR_SEL_TIMEOUT  */

	dev_tc2000_free_standalone(d);
}


static void test_multinode_tcs_and_dma(void)
{
	struct tc2000_data *d = dev_tc2000_create_standalone(16, 4);
	uint8_t *ram0 = dev_tc2000_node_ram(d, 0);
	uint8_t *ram2 = dev_tc2000_node_ram(d, 2);
	uint8_t *ram3 = dev_tc2000_node_ram(d, 3);
	const uint32_t to_off = 0x00030000U;
	const uint32_t from_off = 0x00030100U;
	uint8_t wbuf[16], rbuf[16];
	uint32_t i;

	CHECK(ram0 != NULL && ram2 != NULL && ram3 != NULL);
	CHECK(dev_tc2000_node_ram(d, 4) == NULL);

	/*  Verify 1-based physical node IDs (1..4) and 512-byte TCS table:  */
	CHECK_EQ(rd16(ram0 + TC2000_TCS_MY_NODE), 1U);
	CHECK_EQ(ram0[TC2000_TCS_NODE_TABLE + 0U], 0xffU);
	for (i = 0; i < 4; i++) {
		CHECK_EQ(dev_tc2000_node_pnode(d, i), i + 1U);
		CHECK_EQ(ram0[TC2000_TCS_NODE_TABLE + i + 1U], 'C');
	}
	CHECK_EQ(ram0[TC2000_TCS_NODE_TABLE + 5U], 0xffU);

	/*  Test TCS SET_COMP_STATE (0x10) and GET_COMP_STATE (0x11) on pnode 3: */
	wr32(ram0 + TC2000_TCS_ARGS_TO, to_off);
	wr32(ram0 + TC2000_TCS_ARGS_FROM, from_off);
	ram0[to_off] = 0x05U;
	wr16(ram0 + to_off + 2U, 3U);
	ram0[to_off + 4U] = 2U;
	ram0[TC2000_TCS_STATUS] = 0;
	ram0[TC2000_TCS_OFFSET] = 0x10U;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram0[TC2000_TCS_STATUS], 1U);

	ram0[to_off] = 0x05U;
	wr16(ram0 + to_off + 2U, 3U);
	ram0[TC2000_TCS_STATUS] = 0;
	ram0[TC2000_TCS_OFFSET] = 0x11U;
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(ram0[from_off + 4U], 2U);
	CHECK_EQ(ram0[from_off + 5U], 1U);

	/*  Verify inter-node Host IRQ doorbell on slave node 2 (pnode 3):  */
	CHECK_EQ(dev_tc2000_hi_pending(d, 2), 0);
	wr32(ram2 + TC2000_HI_DOORBELL_OFFSET, 1U);
	dev_tc2000_tcs_poll(d);
	CHECK_EQ(dev_tc2000_hi_pending(d, 2), 1);
	CHECK_EQ(rd32(ram2 + TC2000_HI_DOORBELL_OFFSET), 0U);

	/*  Verify slave nodes have their own local TCS node table & my_node:  */
	CHECK_EQ(ram2[TC2000_TCS_NODE_TABLE + 1U], 'C');
	CHECK_EQ(ram2[TC2000_TCS_NODE_TABLE + 3U], 'C');
	CHECK_EQ(ram2[TC2000_TCS_NODE_TABLE + 5U], 0xffU);
	CHECK_EQ(((uint16_t)ram2[TC2000_TCS_MY_NODE] << 8) |
	    ram2[TC2000_TCS_MY_NODE + 1U], 3U);

	/*  Verify VME Slave DMA straddling 8 KB page from pnode 3 to pnode 4: */
	dev_tc2000_smram_write(d, 512U + 0U, (3U << 25) | 0x00100000U | 0x10cU);
	dev_tc2000_smram_write(d, 512U + 1U, (4U << 25) | 0x00200000U | 0x10cU);
	for (i = 0; i < 16; i++)
		wbuf[i] = (uint8_t)(0x40U + i);
	CHECK_EQ(dev_tc2000_vme_dma_rw(d, 0x00401ff8U, wbuf, 16, MEM_WRITE), 1);
	for (i = 0; i < 8; i++)
		CHECK_EQ(ram2[0x00101ff8U + i], (uint8_t)(0x40U + i));
	for (i = 0; i < 8; i++)
		CHECK_EQ(ram3[0x00200000U + i], (uint8_t)(0x48U + i));
	memset(rbuf, 0, sizeof(rbuf));
	CHECK_EQ(dev_tc2000_vme_dma_rw(d, 0x00401ff8U, rbuf, 16, MEM_READ), 1);
	CHECK_EQ(memcmp(wbuf, rbuf, 16), 0);

	dev_tc2000_free_standalone(d);

	/*  Verify 4 MB ('B') and 8 MB -> 16 MB ('C', VMEbus-capable) normalization:  */
	d = dev_tc2000_create_standalone(4, 1);
	CHECK_EQ(dev_tc2000_node_ram_size(d), 4U * 1024U * 1024U);
	CHECK_EQ(dev_tc2000_node_ram(d, 0)[TC2000_TCS_NODE_TABLE + 1U], 'B');
	dev_tc2000_free_standalone(d);

	d = dev_tc2000_create_standalone(8, 1);
	CHECK_EQ(dev_tc2000_node_ram_size(d), 16U * 1024U * 1024U);
	CHECK_EQ(dev_tc2000_node_ram(d, 0)[TC2000_TCS_NODE_TABLE + 1U], 'C');
	dev_tc2000_free_standalone(d);
}


static void test_exos302_ethernet(void)
{
	struct tc2000_data *d = dev_tc2000_create_standalone(16, 1);
	uint8_t *ram = dev_tc2000_node_ram(d, 0);
	const uint32_t sc_ram = 0x00100000U;
	const uint32_t buf_ram = 0x00102000U;
	const uint32_t sc_vme = 0x00400000U;
	const uint32_t buf_vme = 0x00402000U;
	uint32_t x2h_off = 0x200U, h2x_off = 0x4dcU;
	uint8_t b, pkt_tx[60], pkt_rx[42], tx_got[64];
	int i;

	/*  Map two 8 KB VME slave pages: page 0 = softc/rings, page 1 = DMA  */
	dev_tc2000_smram_write(d, 512U + 0U, sc_ram | 0x10cU);
	dev_tc2000_smram_write(d, 512U + 1U, buf_ram | 0x10cU);

	/*  Build 10-entry x2h (mb_status=1) and h2x (mb_status=0) rings:  */
	for (i = 0; i < 10; i++) {
		uint32_t m_x2h = x2h_off + 4U + (uint32_t)i * 72U;
		uint32_t nxt_x2h = x2h_off + 4U + (uint32_t)((i + 1) % 10) * 72U;
		uint32_t m_h2x = h2x_off + 4U + (uint32_t)i * 72U;
		uint32_t nxt_h2x = h2x_off + 4U + (uint32_t)((i + 1) % 10) * 72U;

		wr16(ram + sc_ram + m_x2h + 2U, (uint16_t)(nxt_x2h + 2U));
		ram[sc_ram + m_x2h + 5U] = 1U;
		wr16(ram + sc_ram + m_x2h + 6U, 0x3aU);

		wr16(ram + sc_ram + m_h2x + 2U, (uint16_t)(nxt_h2x + 2U));
		ram[sc_ram + m_h2x + 5U] = 0U;
		wr16(ram + sc_ram + m_h2x + 6U, 0x3aU);
	}
	wr16(ram + sc_ram + x2h_off + 0x2d4U, (uint16_t)(x2h_off + 6U));
	wr16(ram + sc_ram + h2x_off + 0x2d4U, (uint16_t)(h2x_off + 6U));

	/*  Build 80-byte EXOS/302 config message at sc+0x138 (polled first): */
	uint8_t *cm = ram + sc_ram + 0x138U;
	wr16(cm + 0x00U, 1U);
	cm[0x06U] = 0xffU;
	wr16(cm + 0x38U, (uint16_t)(sc_vme >> 16));
	wr16(cm + 0x3aU, (uint16_t)(sc_vme & 0xffffU));
	wr16(cm + 0x3cU, (uint16_t)(h2x_off + 0x2d4U));
	wr16(cm + 0x44U, (uint16_t)(sc_vme >> 16));
	wr16(cm + 0x46U, (uint16_t)(sc_vme & 0xffffU));
	wr16(cm + 0x48U, (uint16_t)(x2h_off + 0x2d4U));
	cm[0x4aU] = 0x00U;	/*  polled mode  */
	wr16(cm + 0x4cU, TC2000_EXOS_DEFAULT_VEC);

	/*  Probe Port A (+1), reset, check Port B (+3) ready, send 8 bytes:  */
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 1U, &b, 1, MEM_READ), 1);
	b = 1U;
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 1U, &b, 1, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &b, 1, MEM_READ), 1);
	CHECK_EQ(b, 0x01U);

	uint32_t cm_vme = sc_vme + 0x138U;
	uint8_t hs[8] = {
		0xff, 0xff, 0x00, 0x00,
		(uint8_t)(cm_vme & 0xffU), (uint8_t)((cm_vme >> 8) & 0xffU),
		(uint8_t)((cm_vme >> 16) & 0xffU),
		(uint8_t)((cm_vme >> 24) & 0xffU)
	};
	for (i = 0; i < 8; i++)
		CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &hs[i], 1,
		    MEM_WRITE), 1);
	CHECK_EQ(cm[0x06U], 0x00U);
	CHECK_EQ(cm[0x02U], '3');
	CHECK_EQ(cm[0x05U], '2');

	/*  Send LL_NET_ADDRS (0x09, sub=2 read MAC) in h2x[0]:  */
	uint8_t *hm0 = ram + sc_ram + h2x_off + 4U;
	wr16(hm0 + 0x0aU, 0U);
	hm0[0x0eU] = 0x09U;
	hm0[0x10U] = 0x02U;
	hm0[0x11U] = 0xfdU;
	hm0[0x05U] = 1U;
	b = 1U;
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &b, 1, MEM_WRITE), 1);
	CHECK_EQ(hm0[0x05U], 0U);
	uint8_t *xm0 = ram + sc_ram + x2h_off + 4U;
	CHECK_EQ(xm0[0x05U], 0U);
	CHECK_EQ(rd16(xm0 + 0x0aU), 0U);
	CHECK_EQ(xm0[0x0eU], 0x09U);
	CHECK_EQ(xm0[0x0fU], 0x00U);
	CHECK_EQ(xm0[0x12U], 0x08U);
	CHECK_EQ(xm0[0x17U], 0x01U);
	/*  Persistent head pointers advanced to slot 1:  */
	CHECK_EQ(rd16(ram + sc_ram + h2x_off + 0x2d4U),
	    (uint16_t)(h2x_off + 4U + 72U + 2U));
	CHECK_EQ(rd16(ram + sc_ram + x2h_off + 0x2d4U),
	    (uint16_t)(x2h_off + 4U + 72U + 2U));
	CHECK_EQ(dev_tc2000_vme_irq_pending(d), 0U);

	/*  Re-config with itype=4 (VME IRQ 5 vec 0x45) preserving slot 1:  */
	cm[0x06U] = 0xffU;
	cm[0x4aU] = 0x04U;
	b = 1U;
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 1U, &b, 1, MEM_WRITE), 1);
	for (i = 0; i < 8; i++)
		CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &hs[i], 1,
		    MEM_WRITE), 1);
	CHECK_EQ(cm[0x06U], 0x00U);

	/*  Transmit a 60-byte frame in h2x[1]:  */
	for (i = 0; i < 60; i++)
		pkt_tx[i] = (uint8_t)(0x20 + i);
	memcpy(ram + buf_ram, pkt_tx, 60);
	uint8_t *hm1 = ram + sc_ram + h2x_off + 4U + 72U;
	wr16(hm1 + 0x0aU, 3U);
	hm1[0x0eU] = 0x0cU;
	hm1[0x11U] = 1U;
	wr16(hm1 + 0x12U, 60U);
	wr16(hm1 + 0x14U, (uint16_t)(buf_vme >> 16));
	wr16(hm1 + 0x16U, (uint16_t)(buf_vme & 0xffffU));
	hm1[0x05U] = 1U;
	b = 1U;
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &b, 1, MEM_WRITE), 1);
	CHECK_EQ(dev_tc2000_exos_last_tx(d, tx_got, sizeof(tx_got)), 60U);
	CHECK_EQ(memcmp(tx_got, pkt_tx, 60), 0);
	CHECK_EQ(dev_tc2000_vme_irq_pending(d), (1U << TC2000_EXOS_IRQ_LEVEL));
	CHECK_EQ(dev_tc2000_vme_iack(d, TC2000_EXOS_IRQ_LEVEL),
	    TC2000_EXOS_DEFAULT_VEC);

	/*  Post an RX buffer in h2x[2] and deliver a 42-byte ARP frame:  */
	uint8_t *hm2 = ram + sc_ram + h2x_off + 4U + 144U;
	wr16(hm2 + 0x0aU, 5U);
	hm2[0x0eU] = 0x0dU;
	hm2[0x11U] = 2U;
	wr16(hm2 + 0x12U, 14U);
	wr16(hm2 + 0x14U, (uint16_t)((buf_vme + 0x800U) >> 16));
	wr16(hm2 + 0x16U, (uint16_t)((buf_vme + 0x800U) & 0xffffU));
	wr16(hm2 + 0x18U, 1506U);
	wr16(hm2 + 0x1aU, (uint16_t)((buf_vme + 0x80eU) >> 16));
	wr16(hm2 + 0x1cU, (uint16_t)((buf_vme + 0x80eU) & 0xffffU));
	hm2[0x05U] = 1U;
	b = 1U;
	CHECK_EQ(dev_tc2000_exos_access(d, NULL, 3U, &b, 1, MEM_WRITE), 1);

	for (i = 0; i < 42; i++)
		pkt_rx[i] = (uint8_t)(0x80 + i);
	CHECK_EQ(dev_tc2000_exos_deliver_rx(d, pkt_rx, 42), 1);
	uint8_t *xm2 = ram + sc_ram + x2h_off + 4U + 144U;
	CHECK_EQ(xm2[0x05U], 0U);
	CHECK_EQ(rd16(xm2 + 0x0aU), 5U);
	CHECK_EQ(xm2[0x0eU], 0x0dU);
	CHECK_EQ(xm2[0x0fU], 0x00U);
	CHECK_EQ(xm2[0x11U], 2U);
	CHECK_EQ(rd16(xm2 + 0x12U), 14U);
	CHECK_EQ(rd16(xm2 + 0x18U), 46U);	/*  padded to 60-14=46  */
	CHECK_EQ(memcmp(ram + buf_ram + 0x800U, pkt_rx, 42), 0);
	CHECK_EQ(ram[buf_ram + 0x800U + 59U], 0x00U);
	CHECK_EQ(dev_tc2000_vme_irq_pending(d), (1U << TC2000_EXOS_IRQ_LEVEL));
	CHECK_EQ(dev_tc2000_vme_iack(d, TC2000_EXOS_IRQ_LEVEL),
	    TC2000_EXOS_DEFAULT_VEC);

	dev_tc2000_free_standalone(d);
}


int main(void)
{
	test_numa_paddr_encoding();
	test_cmram_and_interleaver();
	test_ufs1_extract();
	test_aout_loader_and_tcs();
	test_vme_slave_dma_and_sha();
	test_multinode_tcs_and_dma();
	test_exos302_ethernet();
	return unit_result();
}
