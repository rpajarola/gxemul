/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  COMMENT: BBN Butterfly TC2000 (MC88100 / MC88200 NUMA multiprocessor)
 *
 *  Clean-room emulation derived from BBN nX 4.3BSD+Mach kernel inspection
 *  and public TC2000 architecture documentation:
 *
 *    - NUMA physical address decoding:
 *        [31] bypass, [30:29] bank (8 MB each), [28:23] pnode (0..63),
 *        [22:0] offset within 8 MB bank.
 *      Each bank is mapped at both switch and bypass (bit 31) addresses
 *      pointing to the same host memory buffer.
 *
 *    - MC88200 CMMUs per function card:
 *        0xfff7f000  Code CMMU #1 (cmmu[0])
 *        0xfff7e000  Data CMMU    (cmmu[1])
 *        0xfff7d000  Code CMMU #2 (shadow/absent on single-ICMMU boards)
 *
 *    - Local node hardware registers (0xe0700000..0xe07fffff):
 *        0xe0740000..0xe07800ff  b2vme & node interrupt/control registers
 *        0xe0790000..0xe0790fff  zeroed segment table for Code CMMU SAPR
 *        0xe07e8000..0xe07e80ff  b2vme window/mapping control registers
 *        0xe07ea00c / 0xe07eb000 CMRAM & interleaver address/data registers
 *        0xe07ea000 / 0xe07ea020 interleaver pool RAM write / read triggers
 *        0xe07ea010 / 0xe07ea030 CMRAM write / read triggers
 *
 *    - TCS shared-memory mailbox in Node 0 RAM (0x00001800, VA 0xfe001800):
 *        0x1800      command opcode (guest writes, TCS clears to 0)
 *        0x1802/1803 console TX ring head/tail, 128-byte buffer at 0x1818
 *        0x1805      command completion status (bit 0 = done, bit 1 = err)
 *        0x1806/1807 console RX ring head/tail, 128-byte buffer at 0x1898
 *        0x1810/1814 physical offsets of _tcs_args_to / _tcs_args_from
 *        0x191c+n    per-node ASCII EEPROM board signature ('B'/'C'/'D'/'F')
 *        0x1b2c      boot node's TCS node index (big-endian uint16)
 *
 *    - Boot PROM emulation:
 *        Loads BBN nX ZMAGIC a.out (/vmunix) directly or extracted from a
 *        4.3BSD UFS1 standalone boot image, constructs initial MC88200 page
 *        tables at 0x003e0000, populates bootinfo at 0x0000e000 and TCS
 *        tables at 0x00001800, and enters _start with translation enabled.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_tc2000.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "symbol.h"

#include "thirdparty/m8820x.h"
#include "thirdparty/m8820x_pte.h"


/*  4.3BSD UFS1 constants (big-endian on TC2000):  */
#define	UFS1_SBLOCK_OFFSET	8192U
#define	UFS1_SBLOCK_MIN_SIZE	1536U
#define	UFS1_MAGIC		0x00011954U
#define	UFS1_ROOTINO		2U
#define	UFS1_INODE_SIZE		128U
#define	UFS1_NDADDR		12U

/*  BBN nX ZMAGIC a.out constants:  */
#define	TC2000_ZMAGIC		0x0000010bU
#define	TC2000_AOUT_TEXT_OFF	0x2000U
#define	TC2000_TEXT_VA		0xc0010000U
#define	TC2000_TEXT_PA		0x00010000U
#define	TC2000_DATA_VA		0xc1000000U
#define	TC2000_LOCAL_VA		0xfe000000U
#define	TC2000_PAGE_SIZE	0x2000U		/*  8 KB nX logical page  */
#define	TC2000_HW_PAGE_SIZE	0x1000U		/*  4 KB MC88200 page  */

/*  TCS mailbox opcodes & status:  */
#define	TCS_CMD_COMP_OP		0x11U
#define	TCS_CMD_SHUTDOWN	0x20U
#define	TCS_CMD_SET_VAR		0x24U
#define	TCS_CMD_GET_VAR		0x25U
#define	TCS_CMD_GET_TIME	0x27U
#define	TCS_CMD_SET_TIME	0x28U
#define	TCS_SUBCMD_COMP_STATE	0x05U
#define	TCS_STAT_DONE		0x01U
#define	TCS_STAT_ERROR		0x03U

/*  TCS variable store (small table for _tcs_set_var / _tcs_get_var):  */
#define	TCS_MAX_VARS		32U

/*  Per-bank registration metadata:  */
struct tc2000_bank_view {
	uint8_t		*ptr;
	size_t		size;
};

struct tc2000_data {
	struct machine	*machine;
	struct interrupt cpu_irq;
	int		console_handle;
	int		irq_asserted;
	uint32_t	hi_pending;		/*  Host/Soft IRQ pending (0x20)  */
	uint32_t	clock_irq_en;		/*  0xe07e0000  */

	uint32_t	ncpus;
	size_t		node_ram_bytes;
	uint8_t		node_sig;
	uint8_t		*node_ram[TC2000_MAX_NODES];
	struct tc2000_bank_view bank_views[TC2000_MAX_NODES * 4];
	int		n_bank_views;

	/*  Shadow CMMU #2 register file (0xfff7d000):  */
	uint32_t	cmmu2_reg[256];
	uint32_t	cmmu2_batc[N_M88200_BATC_REGS];

	/*  Local node hardware state (0xe0700000..0xe07fffff):  */
	uint32_t	b2vme_74[16];		/*  0xe0740000..0xe074003f  */
	uint32_t	b2vme_76[16];		/*  0xe0760000..0xe076003f  */
	uint32_t	b2vme_78[16];		/*  0xe0780000..0xe078003f  */
	uint32_t	b2vme_e8[16];		/*  0xe07e8000..0xe07e803f  */
	uint8_t		zero_segtable[4096];	/*  0xe0790000..0xe0790fff  */

	uint32_t	cmram_addr;		/*  0xe07ea00c  */
	uint32_t	cmram_data;		/*  0xe07eb000  */
	uint32_t	cmram[TC2000_CMRAM_ENTRIES];
	uint32_t	interleaver[TC2000_INTERLEAVER_ENTRIES];
	uint32_t	vme_master_map[1024];

	/*  TCS variables:  */
	uint32_t	tcs_vars[TCS_MAX_VARS];
	int		halted;
};


/*****************************************************************************
 *  Big-endian helpers
 */

static inline uint16_t rd_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t rd_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
}

static inline void wr_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static inline void wr_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}


/*****************************************************************************
 *  NUMA physical address encoding / decoding & CMRAM/Interleaver indexing
 */

uint32_t tc2000_memoffset_to_paddr(uint32_t pnode, uint32_t offset, int bypass)
{
	uint32_t bank = (offset >> 23) & TC2000_BANK_MASK;
	uint32_t boff = offset & TC2000_OFFSET_MASK;
	uint32_t pa = (bank << TC2000_BANK_SHIFT) |
	    ((pnode & TC2000_PNODE_MASK) << TC2000_PNODE_SHIFT) | boff;

	if (bypass)
		pa |= TC2000_BYPASS_BIT;
	return pa;
}

void tc2000_paddr_decode(uint32_t paddr, uint32_t *pnode, uint32_t *offset,
	int *bypass)
{
	uint32_t bank = (paddr >> TC2000_BANK_SHIFT) & TC2000_BANK_MASK;

	if (bypass != NULL)
		*bypass = (paddr & TC2000_BYPASS_BIT) ? 1 : 0;
	if (pnode != NULL)
		*pnode = (paddr >> TC2000_PNODE_SHIFT) & TC2000_PNODE_MASK;
	if (offset != NULL)
		*offset = (bank << 23) | (paddr & TC2000_OFFSET_MASK);
}

/*
 *  _CMRAM_SRC produces bits [31:25] (7 bits), bit [14] (1 bit), bits [1:0]
 *  (2 bits) -> 10 bits = 1024 unique entries.
 */
uint32_t tc2000_cmram_index(uint32_t addr)
{
	return ((addr >> 25) & 0x7fU) | ((addr & 0x3U) << 7) |
	    (((addr >> 14) & 0x1U) << 9);
}

/*
 *  _interleaver_pool_write/_read produces bits [31:28] (4 bits), bits [22:15]
 *  (8 bits), bits [1:0] (2 bits) -> 14 bits = 16384 unique entries.
 */
uint32_t tc2000_interleaver_index(uint32_t addr)
{
	return ((addr >> 28) & 0xfU) | (((addr >> 15) & 0xffU) << 4) |
	    ((addr & 0x3U) << 12);
}


/*****************************************************************************
 *  4.3BSD UFS1 (big-endian) standalone filesystem reader
 */

int tc2000_is_ufs1_image(const uint8_t *buf, size_t len)
{
	if (buf == NULL || len < UFS1_SBLOCK_OFFSET + UFS1_SBLOCK_MIN_SIZE)
		return 0;
	/*  fs_magic sits at byte offset 1372 within struct fs:  */
	return rd_be32(buf + UFS1_SBLOCK_OFFSET + 1372U) == UFS1_MAGIC;
}

static int ufs1_inode_offset(const uint8_t *sb, uint32_t ino, size_t img_len,
	size_t *out_off)
{
	uint32_t iblkno = rd_be32(sb + 16U);
	uint32_t bsize = rd_be32(sb + 48U);
	uint32_t fsize = rd_be32(sb + 52U);
	uint32_t frag = rd_be32(sb + 56U);
	uint32_t ipg = rd_be32(sb + 184U);
	uint32_t fpg = rd_be32(sb + 188U);
	uint32_t cg, cgoff, ino_in_cg;
	uint64_t frag_addr, byte_off;

	if (fsize == 0 || bsize == 0 || frag == 0 || ipg == 0 || fpg == 0)
		return 0;
	if ((bsize % fsize) != 0 || bsize > 65536U || fsize < 512U)
		return 0;

	cg = ino / ipg;
	ino_in_cg = ino % ipg;
	cgoff = cg * fpg;
	frag_addr = (uint64_t)cgoff + (uint64_t)iblkno;
	byte_off = frag_addr * (uint64_t)fsize +
	    (uint64_t)ino_in_cg * UFS1_INODE_SIZE;

	if (byte_off + UFS1_INODE_SIZE > img_len)
		return 0;
	*out_off = (size_t)byte_off;
	return 1;
}

static int ufs1_read_inode_data(const uint8_t *img, size_t img_len,
	const uint8_t *sb, const uint8_t *inode, uint8_t **out_buf,
	size_t *out_len)
{
	uint32_t bsize = rd_be32(sb + 48U);
	uint32_t fsize = rd_be32(sb + 52U);
	uint32_t size = rd_be32(inode + 12U);	/*  4.3BSD di_size (low 32)  */
	uint32_t nindir;
	uint8_t *buf;
	size_t copied = 0;
	uint32_t lbn = 0;

	if (bsize == 0 || fsize == 0 || size == 0 || size > img_len)
		return 0;
	nindir = bsize / 4U;

	CHECK_ALLOCATION(buf = (uint8_t *)malloc(size));
	while (copied < size) {
		uint32_t fragno = 0;
		size_t chunk = size - copied;
		uint64_t boff;

		if (chunk > bsize)
			chunk = bsize;

		if (lbn < UFS1_NDADDR) {
			fragno = rd_be32(inode + 40U + lbn * 4U);
		} else if (lbn - UFS1_NDADDR < nindir) {
			uint32_t ind_frag = rd_be32(inode + 40U +
			    UFS1_NDADDR * 4U);
			uint64_t ind_off = (uint64_t)ind_frag * fsize +
			    (uint64_t)(lbn - UFS1_NDADDR) * 4U;
			if (ind_frag == 0 || ind_off + 4U > img_len) {
				free(buf);
				return 0;
			}
			fragno = rd_be32(img + ind_off);
		} else {
			/*  Double indirect block:  */
			uint32_t rel = lbn - UFS1_NDADDR - nindir;
			uint32_t i1 = rel / nindir;
			uint32_t i2 = rel % nindir;
			uint32_t dind_frag = rd_be32(inode + 40U +
			    (UFS1_NDADDR + 1U) * 4U);
			uint64_t d1_off, d2_off;
			uint32_t ind_frag;

			if (i1 >= nindir || dind_frag == 0) {
				free(buf);
				return 0;
			}
			d1_off = (uint64_t)dind_frag * fsize +
			    (uint64_t)i1 * 4U;
			if (d1_off + 4U > img_len) {
				free(buf);
				return 0;
			}
			ind_frag = rd_be32(img + d1_off);
			d2_off = (uint64_t)ind_frag * fsize +
			    (uint64_t)i2 * 4U;
			if (ind_frag == 0 || d2_off + 4U > img_len) {
				free(buf);
				return 0;
			}
			fragno = rd_be32(img + d2_off);
		}

		if (fragno == 0) {
			memset(buf + copied, 0, chunk);
		} else {
			boff = (uint64_t)fragno * fsize;
			if (boff + chunk > img_len) {
				free(buf);
				return 0;
			}
			memcpy(buf + copied, img + boff, chunk);
		}
		copied += chunk;
		lbn++;
	}

	*out_buf = buf;
	*out_len = size;
	return 1;
}

int tc2000_ufs1_extract_file(const uint8_t *img, size_t img_len,
	const char *name, uint8_t **out_buf, size_t *out_len)
{
	const uint8_t *sb;
	size_t root_off, dir_len, pos = 0, target_len;
	uint8_t *dir_buf = NULL;
	uint32_t target_ino = 0;
	size_t target_off;

	if (!tc2000_is_ufs1_image(img, img_len) || name == NULL)
		return 0;
	while (*name == '/')
		name++;
	target_len = strlen(name);
	if (target_len == 0 || target_len > 255U)
		return 0;

	sb = img + UFS1_SBLOCK_OFFSET;
	if (!ufs1_inode_offset(sb, UFS1_ROOTINO, img_len, &root_off))
		return 0;
	if (!ufs1_read_inode_data(img, img_len, sb, img + root_off,
	    &dir_buf, &dir_len))
		return 0;

	/*  Scan 4.3BSD directory entries: d_ino(4), d_reclen(2), d_namlen(2)  */
	while (pos + 8U <= dir_len) {
		uint32_t d_ino = rd_be32(dir_buf + pos);
		uint16_t d_reclen = rd_be16(dir_buf + pos + 4U);
		uint16_t d_namlen = rd_be16(dir_buf + pos + 6U);

		if (d_reclen < 8U || pos + d_reclen > dir_len)
			break;
		if (d_ino != 0 && d_namlen == target_len &&
		    pos + 8U + d_namlen <= dir_len &&
		    memcmp(dir_buf + pos + 8U, name, target_len) == 0) {
			target_ino = d_ino;
			break;
		}
		pos += d_reclen;
	}
	free(dir_buf);

	if (target_ino == 0)
		return 0;
	if (!ufs1_inode_offset(sb, target_ino, img_len, &target_off))
		return 0;
	return ufs1_read_inode_data(img, img_len, sb, img + target_off,
	    out_buf, out_len);
}


/*****************************************************************************
 *  NUMA RAM bank access (fast dyntrans + fallback)
 */

DEVICE_ACCESS(tc2000_ram)
{
	struct tc2000_bank_view *v = (struct tc2000_bank_view *)extra;
	(void)cpu;
	(void)mem;

	if (relative_addr + len > v->size)
		return 0;
	if (writeflag == MEM_WRITE)
		memcpy(v->ptr + relative_addr, data, len);
	else
		memcpy(data, v->ptr + relative_addr, len);
	return 1;
}


/*****************************************************************************
 *  Shadow Code CMMU #2 (0xfff7d000)
 *
 *  On single-ICMMU boards (such as type 'C'), nX still writes SAPR/UAPR and
 *  commands to 0xfff7d000 during _mmu_setup_for_mach and _load_area_pointers.
 */

DEVICE_ACCESS(tc2000_cmmu2)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	uint64_t idata = 0, odata = 0;
	size_t r = (size_t)(relative_addr / 4U);
	(void)mem;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (r >= 0x100 && r < 0x100 + N_M88200_BATC_REGS) {
		size_t bi = r - 0x100;
		if (writeflag == MEM_WRITE)
			d->cmmu2_batc[bi] = (uint32_t)idata;
		else
			odata = d->cmmu2_batc[bi];
	} else if (r < 256) {
		if (writeflag == MEM_WRITE) {
			if (r != CMMU_IDR)
				d->cmmu2_reg[r] = (uint32_t)idata;
		} else {
			odata = d->cmmu2_reg[r];
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


DEVICE_ACCESS(tc2000_empty_cmmu)
{
	(void)cpu;
	(void)mem;
	(void)relative_addr;
	(void)extra;

	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


/*
 *  CMRAM intercept window (0x60800000..0x60ffffff):
 *
 *  _cmram_intercept_setup() programs CMRAM source 0x82004001 (the CMRAM_SRC
 *  encoding of 0x60800000 | 0x4000) with target bank in bits [17:16] and
 *  target pnode in bits [23:18], then accesses 0x60800000 + bank_offset
 *  (e.g. from _phys_zero_mem).
 */
#define	TC2000_CMRAM_INTERCEPT_PA	0x60800000U
#define	TC2000_CMRAM_INTERCEPT_SRC	0x82004001U

DEVICE_ACCESS(tc2000_cmram_intercept)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	uint32_t entry = d->cmram[tc2000_cmram_index(
	    TC2000_CMRAM_INTERCEPT_SRC)];
	uint32_t bank = (entry >> 16) & TC2000_BANK_MASK;
	uint32_t pnode = (entry >> 18) & TC2000_PNODE_MASK;
	size_t off = ((size_t)bank << 23) + (size_t)relative_addr;
	(void)cpu;
	(void)mem;

	if (pnode >= d->ncpus || d->node_ram[pnode] == NULL ||
	    off + len > d->node_ram_bytes)
		return 0;

	if (writeflag == MEM_WRITE)
		memcpy(d->node_ram[pnode] + off, data, len);
	else
		memcpy(data, d->node_ram[pnode] + off, len);
	return 1;
}


/*****************************************************************************
 *  Local node hardware registers (0xe0700000..0xe07fffff)
 */

void dev_tc2000_cmram_write(struct tc2000_data *d, uint32_t addr, uint32_t val)
{
	d->cmram[tc2000_cmram_index(addr)] = val;
}

uint32_t dev_tc2000_cmram_read(struct tc2000_data *d, uint32_t addr)
{
	return d->cmram[tc2000_cmram_index(addr)];
}

static void tc2000_update_irq(struct tc2000_data *d)
{
	int want;

	if (d->machine == NULL)
		return;
	want = (d->hi_pending != 0 && (d->b2vme_78[5] & 0x01U) != 0);
	if (want && !d->irq_asserted) {
		d->irq_asserted = 1;
		INTERRUPT_ASSERT(d->cpu_irq);
	} else if (!want && d->irq_asserted) {
		d->irq_asserted = 0;
		INTERRUPT_DEASSERT(d->cpu_irq);
	}
}

DEVICE_ACCESS(tc2000_node_io)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	uint32_t off = (uint32_t)relative_addr;
	uint64_t idata = 0, odata = 0;
	(void)mem;

	/*  0xe0790000..0xe0790fff: zeroed segment table for Code CMMU SAPR  */
	if (off >= TC2000_SEGTAB_OFFSET &&
	    off + len <= TC2000_SEGTAB_OFFSET + sizeof(d->zero_segtable)) {
		uint32_t soff = off - TC2000_SEGTAB_OFFSET;
		if (writeflag == MEM_WRITE)
			memcpy(d->zero_segtable + soff, data, len);
		else
			memcpy(data, d->zero_segtable + soff, len);
		return 1;
	}

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (off >= 0x40000U && off < 0x40040U) {
		size_t idx = (off - 0x40000U) >> 2;
		if (writeflag == MEM_WRITE)
			d->b2vme_74[idx] = (uint32_t)idata;
		else
			odata = d->b2vme_74[idx];
	} else if (off >= 0x60000U && off < 0x60040U) {
		size_t idx = (off - 0x60000U) >> 2;
		if (writeflag == MEM_WRITE)
			d->b2vme_76[idx] = (uint32_t)idata;
		else
			odata = d->b2vme_76[idx];
	} else if (off >= 0x80000U && off < 0x80040U) {
		size_t idx = (off - 0x80000U) >> 2;
		if (off == 0x80018U && writeflag == MEM_READ) {
			/*  Interrupt status register: return pending bits
			    and clear latched Host/Soft Interrupt (bit 5).  */
			odata = d->b2vme_78[idx] | (d->hi_pending ? 0x20U : 0);
			if (d->hi_pending) {
				d->hi_pending = 0;
				tc2000_update_irq(d);
			}
		} else if (writeflag == MEM_WRITE) {
			d->b2vme_78[idx] = (uint32_t)idata;
			if (off == 0x80014U)
				tc2000_update_irq(d);
		} else {
			odata = d->b2vme_78[idx];
		}
	} else if (off == 0xe0000U) {
		if (writeflag == MEM_WRITE)
			d->clock_irq_en = (uint32_t)idata;
		else
			odata = d->clock_irq_en;
	} else if (off >= 0xe8000U && off < 0xe8040U) {
		size_t idx = (off - 0xe8000U) >> 2;
		if (off == 0xe8018U && writeflag == MEM_READ) {
			/*  Free-running 1 MHz hardware microsecond counter
			    derived deterministically from virtual time:  */
			odata = (uint32_t)(cpu->ninstrs / 20ULL);
		} else if (writeflag == MEM_WRITE) {
			d->b2vme_e8[idx] = (uint32_t)idata;
		} else {
			odata = d->b2vme_e8[idx];
		}
	} else if (off == 0xea00cU) {
		/*  CMRAM / Interleaver address register:  */
		if (writeflag == MEM_WRITE)
			d->cmram_addr = (uint32_t)idata;
		else
			odata = d->cmram_addr;
	} else if (off == 0xeb000U) {
		/*  CMRAM / Interleaver data register:  */
		if (writeflag == MEM_WRITE)
			d->cmram_data = (uint32_t)idata;
		else
			odata = d->cmram_data;
	} else if (off == 0xea010U) {
		/*  Read triggers CMRAM write:  */
		if (writeflag == MEM_READ) {
			dev_tc2000_cmram_write(d, d->cmram_addr,
			    d->cmram_data);
			odata = 0;
		}
	} else if (off == 0xea030U) {
		/*  Read triggers CMRAM read into data register:  */
		if (writeflag == MEM_READ) {
			d->cmram_data = dev_tc2000_cmram_read(d,
			    d->cmram_addr);
			odata = d->cmram_data;
		}
	} else if (off == 0xea008U) {
		/*  Read triggers VME master mapper RAM write:  */
		if (writeflag == MEM_READ) {
			d->vme_master_map[(d->cmram_addr >> 13) & 0x3ffU] =
			    d->cmram_data;
			odata = 0;
		}
	} else if (off == 0xea028U) {
		/*  Read triggers VME master mapper RAM read:  */
		if (writeflag == MEM_READ) {
			d->cmram_data = d->vme_master_map[
			    (d->cmram_addr >> 13) & 0x3ffU];
			odata = d->cmram_data;
		}
	} else if (off == 0xea000U) {
		/*  Read triggers Interleaver pool RAM write:  */
		if (writeflag == MEM_READ) {
			d->interleaver[tc2000_interleaver_index(d->cmram_addr)]
			    = d->cmram_data;
			odata = 0;
		}
	} else if (off == 0xea020U) {
		/*  Read triggers Interleaver pool RAM read:  */
		if (writeflag == MEM_READ) {
			d->cmram_data = d->interleaver[
			    tc2000_interleaver_index(d->cmram_addr)];
			odata = d->cmram_data;
		}
	} else {
		debugmsg(SUBSYS_DEVICE, "tc2000_io", VERBOSITY_DEBUG,
		    "unhandled %s at 0x%08x (len=%zu, val=0x%08x)",
		    writeflag == MEM_WRITE ? "write" : "read",
		    TC2000_NODE_IO_BASE + off, len, (uint32_t)idata);
		odata = 0;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


/*****************************************************************************
 *  TCS shared-memory mailbox & console ring buffers
 */

static void tc2000_tcs_handle_cmd(struct tc2000_data *d, uint8_t *ram)
{
	uint8_t cmd = ram[TC2000_TCS_OFFSET];
	uint32_t to_off = rd_be32(ram + TC2000_TCS_ARGS_TO) &
	    TC2000_OFFSET_MASK;
	uint32_t from_off = rd_be32(ram + TC2000_TCS_ARGS_FROM) &
	    TC2000_OFFSET_MASK;
	uint8_t status = TCS_STAT_DONE;

	if (to_off + 64U > d->node_ram_bytes ||
	    from_off + 64U > d->node_ram_bytes) {
		ram[TC2000_TCS_OFFSET] = 0;
		ram[TC2000_TCS_STATUS] = TCS_STAT_ERROR;
		return;
	}

	switch (cmd) {
	case TCS_CMD_GET_VAR: {
		uint8_t var = ram[to_off];
		uint32_t val = (var < TCS_MAX_VARS) ? d->tcs_vars[var] : 0;
		wr_be32(ram + from_off, val);
		break;
	}

	case TCS_CMD_SET_VAR: {
		uint8_t var = ram[to_off];
		uint32_t val = rd_be32(ram + to_off + 4U);
		if (var < TCS_MAX_VARS)
			d->tcs_vars[var] = val;
		break;
	}

	case TCS_CMD_GET_TIME: {
		uint32_t now = (uint32_t)guest_time();
		wr_be32(ram + from_off, now);
		break;
	}

	case TCS_CMD_SET_TIME:
		break;

	case TCS_CMD_COMP_OP: {
		uint8_t subcmd = ram[to_off];
		if (subcmd == TCS_SUBCMD_COMP_STATE) {
			uint16_t tcs_node = rd_be16(ram + to_off + 2U);
			if (tcs_node < d->ncpus) {
				ram[from_off + 4U] = 1;	/*  running/ready  */
				ram[from_off + 5U] = 1;	/*  valid  */
			} else {
				ram[from_off + 4U] = 0;
				ram[from_off + 5U] = 0;
			}
		} else {
			debugmsg(SUBSYS_DEVICE, "tc2000_tcs", VERBOSITY_DEBUG,
			    "unhandled TCS 0x11 subcmd 0x%02x", subcmd);
		}
		break;
	}

	case TCS_CMD_SHUTDOWN:
		debugmsg(SUBSYS_DEVICE, "tc2000_tcs", VERBOSITY_INFO,
		    "TCS shutdown requested");
		d->halted = 1;
		if (d->machine != NULL) {
			for (int i = 0; i < d->machine->ncpus; i++)
				d->machine->cpus[i]->running = false;
		}
		break;

	default:
		debugmsg(SUBSYS_DEVICE, "tc2000_tcs", VERBOSITY_DEBUG,
		    "unhandled TCS cmd 0x%02x (to=0x%x from=0x%x)",
		    cmd, to_off, from_off);
		break;
	}

	ram[TC2000_TCS_OFFSET] = 0;
	ram[TC2000_TCS_STATUS] = status;
}

void dev_tc2000_tcs_poll(struct tc2000_data *d)
{
	uint8_t *ram = d->node_ram[0];
	uint8_t head, tail;

	if (ram == NULL)
		return;

	/*  Drain console TX ring (head at 0x1802, tail at 0x1803):  */
	head = ram[TC2000_TCS_TX_HEAD] & (TC2000_TCS_RING_SIZE - 1U);
	tail = ram[TC2000_TCS_TX_TAIL] & (TC2000_TCS_RING_SIZE - 1U);
	while (head != tail) {
		uint8_t ch = ram[TC2000_TCS_TX_BUF + head];
		if (d->console_handle >= 0)
			console_putchar(d->console_handle, ch);
		head = (uint8_t)((head + 1U) & (TC2000_TCS_RING_SIZE - 1U));
	}
	ram[TC2000_TCS_TX_HEAD] = head;

	/*  Feed console RX ring (head at 0x1806, tail at 0x1807):  */
	if (d->console_handle >= 0) {
		head = ram[TC2000_TCS_RX_HEAD] & (TC2000_TCS_RING_SIZE - 1U);
		tail = ram[TC2000_TCS_RX_TAIL] & (TC2000_TCS_RING_SIZE - 1U);
		while (console_charavail(d->console_handle)) {
			uint8_t next = (uint8_t)((tail + 1U) &
			    (TC2000_TCS_RING_SIZE - 1U));
			if (next == head)
				break;
			ram[TC2000_TCS_RX_BUF + tail] =
			    (uint8_t)console_readchar(d->console_handle);
			tail = next;
		}
		ram[TC2000_TCS_RX_TAIL] = tail;
	}

	/*  Process pending TCS mailbox command:  */
	if (ram[TC2000_TCS_OFFSET] != 0)
		tc2000_tcs_handle_cmd(d, ram);

	/*  Check Host/Soft Interrupt doorbell at 0x00002000 (VA 0xfe002000):  */
	if (rd_be32(ram + 0x2000U) != 0) {
		wr_be32(ram + 0x2000U, 0);
		d->hi_pending = 1;
		tc2000_update_irq(d);
	}
}

DEVICE_TICK(tc2000)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	(void)cpu;
	dev_tc2000_tcs_poll(d);
}


/*****************************************************************************
 *  Initial MC88200 page tables, TCS node table, bootinfo, and a.out loader
 */

static void tc2000_write_pt_range(uint8_t *ram, uint32_t segtab_pa,
	uint32_t pt_pa, uint32_t va_base, uint32_t pa_base, uint32_t n_pages,
	uint32_t pte_flags)
{
	uint32_t seg_idx = va_base >> 22;
	uint32_t pg_idx = (va_base >> 12) & 0x3ffU;
	uint32_t i;

	wr_be32(ram + segtab_pa + seg_idx * 4U,
	    (pt_pa & 0xfffff000U) | SG_V);
	for (i = 0; i < n_pages && pg_idx + i < 1024U; i++) {
		uint32_t pa = (pa_base + i * TC2000_HW_PAGE_SIZE) &
		    0xfffff000U;
		wr_be32(ram + pt_pa + (pg_idx + i) * 4U,
		    pa | PG_V | PG_U | PG_M | pte_flags);
	}
}

static void tc2000_setup_boot_env(struct tc2000_data *d, uint32_t data_pa,
	uint32_t entry_va)
{
	uint8_t *ram = d->node_ram[0];
	struct machine *m = d->machine;
	uint32_t segtab_pa = TC2000_INIT_PT_PHYS;
	uint32_t pt_text_pa = segtab_pa + 0x1000U;
	uint32_t pt_data_pa = segtab_pa + 0x2000U;
	uint32_t pt_local_pa = segtab_pa + 0x3000U;
	uint32_t pt_io_pa = segtab_pa + 0x4000U;
	uint32_t boothowto = 0;
	uint32_t i;

	/*  Clear synthetic page tables (20 KB at 0x003e0000):  */
	memset(ram + segtab_pa, 0, 0x5000U);

	/*  0xc0000000..0xc03fffff -> 0x00000000..0x003fffff (kernel text):  */
	tc2000_write_pt_range(ram, segtab_pa, pt_text_pa,
	    0xc0000000U, 0x00000000U, 1024U, 0);

	/*  0xc1000000..0xc13fffff -> data_pa..data_pa+0x3fffff (data+BSS):  */
	tc2000_write_pt_range(ram, segtab_pa, pt_data_pa,
	    0xc1000000U, data_pa, 1024U, 0);

	/*  0xfe000000..0xfe3fffff -> 0x00000000..0x003fffff (local RAM):  */
	tc2000_write_pt_range(ram, segtab_pa, pt_local_pa,
	    TC2000_LOCAL_VA, 0x00000000U, 1024U, CACHE_INH);

	/*  0xe0700000..0xe07fffff -> identity-mapped local hardware I/O:  */
	tc2000_write_pt_range(ram, segtab_pa, pt_io_pa,
	    TC2000_NODE_IO_BASE, TC2000_NODE_IO_BASE, 256U, CACHE_INH);

	/*  Populate TCS shared-memory region (0x00001800..0x00001fff):
	 *  Empty slots in the 512-byte node table at 0x191c..0x1b1b MUST be
	 *  0xff (signed < 0 = absent); active nodes hold their board sig.  */
	memset(ram + TC2000_TCS_OFFSET, 0, 0x800U);
	memset(ram + TC2000_TCS_NODE_TABLE, 0xff, 512U);
	wr_be16(ram + TC2000_TCS_MY_NODE, 0);
	for (i = 0; i < d->ncpus; i++)
		ram[TC2000_TCS_NODE_TABLE + i] = d->node_sig;

	/*  Populate bootinfo block (0x0000e000, VA 0xfe00e000):  */
	memset(ram + TC2000_BOOTINFO_OFFSET, 0, 0x100U);
	ram[TC2000_BOOTINFO_OFFSET + 4U] = 7;	/*  major 7 = sd SCSI disk  */
	ram[TC2000_BOOTINFO_OFFSET + 5U] = 0;	/*  controller 0  */
	ram[TC2000_BOOTINFO_OFFSET + 6U] = 0;	/*  unit 0  */
	ram[TC2000_BOOTINFO_OFFSET + 7U] = 0;	/*  partition a  */
	if (m != NULL && m->bootarg != NULL && strstr(m->bootarg, "-s") != NULL)
		boothowto |= 0x02U;		/*  RB_SINGLE  */
	wr_be32(ram + TC2000_BOOTINFO_OFFSET + 8U, boothowto);

	/*  Configure CPU 0 and its Code/Data CMMUs for virtual entry:  */
	if (m != NULL && m->ncpus > 0) {
		struct cpu *cpu = m->cpus[0];
		struct m8820x_cmmu *icmmu = cpu->cd.m88k.cmmu[0];
		struct m8820x_cmmu *dcmmu = cpu->cd.m88k.cmmu[1];
		uint32_t apr = (segtab_pa & 0xfffff000U) | APR_V;

		if (icmmu != NULL) {
			icmmu->reg[CMMU_SAPR] = apr;
			icmmu->reg[CMMU_UAPR] = apr;
		}
		if (dcmmu != NULL) {
			dcmmu->reg[CMMU_SAPR] = apr;
			dcmmu->reg[CMMU_UAPR] = apr;
		}

		cpu->byte_order = EMUL_BIG_ENDIAN;
		cpu->pc = entry_va;
		cpu->cd.m88k.r[31] = TC2000_LOCAL_VA + TC2000_BOOT_STACK_OFFSET;
		cpu->cd.m88k.cr[M88K_CR_VBR] = TC2000_TEXT_VA;
		cpu->cd.m88k.cr[M88K_CR_PSR] = M88K_PSR_MODE | M88K_PSR_IND |
		    M88K_PSR_SFD | M88K_PSR_SFD2;
		if (cpu->invalidate_translation_caches != NULL)
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
	}
}

static void tc2000_load_aout_symbols(struct machine *m, const uint8_t *buf,
	size_t len, size_t sym_off, uint32_t a_syms)
{
	size_t str_off, str_size, off;

	if (m == NULL || a_syms == 0)
		return;
	str_off = sym_off + a_syms;
	if (str_off + 4U > len)
		return;
	str_size = rd_be32(buf + str_off);
	if (str_off + str_size > len)
		return;

	for (off = sym_off; off + 12U <= sym_off + a_syms; off += 12U) {
		uint32_t n_strx = rd_be32(buf + off);
		uint8_t n_type = buf[off + 4U];
		uint32_t n_value = rd_be32(buf + off + 8U);
		const char *name;
		size_t max_nlen, nlen;

		/*  Skip stabs debug records (N_STAB = 0xe0):  */
		if ((n_type & 0xe0U) != 0)
			continue;
		if (n_strx == 0 || n_strx >= str_size)
			continue;

		name = (const char *)(buf + str_off + n_strx);
		max_nlen = str_size - n_strx;
		nlen = strnlen(name, max_nlen);
		if (nlen == 0 || nlen == max_nlen)
			continue;

		add_symbol_name(&m->symbol_context, n_value, 0, name, 0, 0);
	}
}

int dev_tc2000_load_aout(struct tc2000_data *d, const uint8_t *buf, size_t len,
	uint64_t *entrypointp)
{
	uint32_t a_magic, a_text, a_data, a_bss, a_syms, a_entry;
	uint32_t data_pa;
	uint8_t *ram;

	if (d == NULL || d->node_ram[0] == NULL || buf == NULL || len < 32U)
		return 0;

	a_magic = rd_be32(buf + 0U);
	a_text  = rd_be32(buf + 4U);
	a_data  = rd_be32(buf + 8U);
	a_bss   = rd_be32(buf + 12U);
	a_syms  = rd_be32(buf + 16U);
	a_entry = rd_be32(buf + 20U);

	if (a_magic != TC2000_ZMAGIC)
		return 0;
	if ((a_entry & 0xff000000U) != 0xc0000000U)
		return 0;
	if ((uint64_t)TC2000_AOUT_TEXT_OFF + a_text + a_data > len)
		return 0;

	/*  Data starts at the next 8 KB boundary after text:  */
	data_pa = (TC2000_TEXT_PA + a_text + TC2000_PAGE_SIZE - 1U) &
	    ~(TC2000_PAGE_SIZE - 1U);
	if ((uint64_t)data_pa + a_data + a_bss > TC2000_INIT_PT_PHYS)
		return 0;

	ram = d->node_ram[0];
	memcpy(ram + TC2000_TEXT_PA, buf + TC2000_AOUT_TEXT_OFF, a_text);
	memcpy(ram + data_pa, buf + TC2000_AOUT_TEXT_OFF + a_text, a_data);
	memset(ram + data_pa + a_data, 0, a_bss);

	tc2000_load_aout_symbols(d->machine, buf, len,
	    TC2000_AOUT_TEXT_OFF + a_text + a_data, a_syms);

	tc2000_setup_boot_env(d, data_pa, a_entry);

	debugmsg(SUBSYS_MACHINE, "tc2000", VERBOSITY_INFO,
	    "loaded nX ZMAGIC: text=0x%x@0x%x data=0x%x@0x%x bss=0x%x entry=0x%08x",
	    a_text, TC2000_TEXT_PA, a_data, data_pa, a_bss, a_entry);

	if (entrypointp != NULL)
		*entrypointp = a_entry;
	return 1;
}

int dev_tc2000_load_file(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	struct tc2000_data *d;
	FILE *f;
	long fsize;
	uint8_t *buf = NULL;
	uint8_t *kernel_buf = NULL;
	size_t kernel_len = 0;
	int ok = 0;

	if (machine == NULL || machine->md.tc2000 == NULL || filename == NULL)
		return 0;
	d = machine->md.tc2000;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	fsize = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || fsize < 32 ||
	    fsize > 64L * 1024L * 1024L) {
		fclose(f);
		return 0;
	}

	CHECK_ALLOCATION(buf = (uint8_t *)malloc((size_t)fsize));
	if (fread(buf, 1, (size_t)fsize, f) != (size_t)fsize) {
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);

	if (tc2000_is_ufs1_image(buf, (size_t)fsize)) {
		const char *kname = "vmunix";
		if (machine->boot_kernel_filename != NULL &&
		    machine->boot_kernel_filename[0] != '\0' &&
		    tc2000_ufs1_extract_file(buf, (size_t)fsize,
		    machine->boot_kernel_filename, &kernel_buf, &kernel_len)) {
			kname = machine->boot_kernel_filename;
		} else if (!tc2000_ufs1_extract_file(buf, (size_t)fsize,
		    kname, &kernel_buf, &kernel_len)) {
			kernel_buf = NULL;
		}
		if (kernel_buf != NULL) {
			debugmsg(SUBSYS_MACHINE, "tc2000", VERBOSITY_INFO,
			    "extracted /%s (%zu bytes) from UFS1 image",
			    kname, kernel_len);
			ok = dev_tc2000_load_aout(d, kernel_buf, kernel_len,
			    entrypointp);
			free(kernel_buf);
		}
	} else {
		ok = dev_tc2000_load_aout(d, buf, (size_t)fsize, entrypointp);
	}

	free(buf);
	return ok;
}


/*****************************************************************************
 *  Node RAM sizing & CMMU initialization
 */

uint8_t *dev_tc2000_node_ram(struct tc2000_data *d, uint32_t pnode)
{
	if (d == NULL || pnode >= TC2000_MAX_NODES)
		return NULL;
	return d->node_ram[pnode];
}

size_t dev_tc2000_node_ram_size(const struct tc2000_data *d)
{
	return d != NULL ? d->node_ram_bytes : 0;
}

struct tc2000_data *dev_tc2000_create_standalone(uint32_t ram_mb,
	uint32_t ncpus)
{
	struct tc2000_data *d;
	uint32_t norm_mb, n;

	CHECK_ALLOCATION(d = (struct tc2000_data *)calloc(1, sizeof(*d)));
	d->console_handle = -1;
	d->ncpus = (ncpus > 0 && ncpus <= TC2000_MAX_NODES) ? ncpus : 1U;
	norm_mb = (ram_mb <= 4U) ? 4U : (ram_mb <= 8U) ? 8U :
	    (ram_mb <= 16U) ? 16U : 32U;
	d->node_ram_bytes = (size_t)norm_mb * 1024U * 1024U;
	d->node_sig = (norm_mb <= 4U) ? 'B' : (norm_mb <= 8U) ? 'D' :
	    (norm_mb <= 16U) ? 'C' : 'F';

	for (n = 0; n < d->ncpus; n++) {
		CHECK_ALLOCATION(d->node_ram[n] =
		    (uint8_t *)calloc(1, d->node_ram_bytes));
	}

	memset(d->node_ram[0] + TC2000_TCS_NODE_TABLE, 0xff, 512U);
	wr_be16(d->node_ram[0] + TC2000_TCS_MY_NODE, 0);
	for (n = 0; n < d->ncpus; n++)
		d->node_ram[0][TC2000_TCS_NODE_TABLE + n] = d->node_sig;
	return d;
}

void dev_tc2000_free_standalone(struct tc2000_data *d)
{
	uint32_t n;

	if (d == NULL)
		return;
	for (n = 0; n < TC2000_MAX_NODES; n++)
		free(d->node_ram[n]);
	free(d);
}

static uint8_t tc2000_ram_mb_to_sig(uint32_t ram_mb)
{
	/*
	 *  TCS EEPROM board signature bytes parsed by nX _tcs_parse_node:
	 *    'B' =  4 MB (VME 0x40000000, 16 MHz, 1 Code CMMU, CMRAM)
	 *    'D' =  8 MB (20 MHz, 1 Code CMMU, CMRAM)
	 *    'C' = 16 MB (VME 0x40000000, 16 MHz, 1 Code CMMU, CMRAM)
	 *    'F' = 32 MB (20 MHz, 1 Code CMMU, CMRAM)
	 */
	if (ram_mb <= 4U)
		return 'B';
	if (ram_mb <= 8U)
		return 'D';
	if (ram_mb <= 16U)
		return 'C';
	return 'F';
}

static uint32_t tc2000_normalize_ram_mb(uint32_t ram_mb)
{
	if (ram_mb <= 4U)
		return 4U;
	if (ram_mb <= 8U)
		return 8U;
	if (ram_mb <= 16U)
		return 16U;
	return 32U;
}

struct tc2000_data *dev_tc2000_init(struct machine *machine)
{
	struct tc2000_data *d;
	uint32_t ram_mb, n, b;
	char tmpstr[128];

	CHECK_ALLOCATION(d = (struct tc2000_data *)calloc(1, sizeof(*d)));
	d->machine = machine;
	d->console_handle = console_start_slave(machine, "tc2000_tcs", 1);
	machine->main_console_handle = (size_t)d->console_handle;
	if (machine->ncpus > 0 && machine->cpus[0] != NULL) {
		snprintf(tmpstr, sizeof(tmpstr), "%s", machine->cpus[0]->path);
		INTERRUPT_CONNECT(tmpstr, d->cpu_irq);
		machine->cpus[0]->cd.m88k.immediate_irq = true;
	}
	d->ncpus = (machine->ncpus > 0 && machine->ncpus <= TC2000_MAX_NODES)
	    ? (uint32_t)machine->ncpus : 1U;

	ram_mb = tc2000_normalize_ram_mb(machine->physical_ram_in_mb);
	d->node_ram_bytes = (size_t)ram_mb * 1024U * 1024U;
	d->node_sig = tc2000_ram_mb_to_sig(ram_mb);

	/*  Allocate & register NUMA RAM banks for each active node:  */
	for (n = 0; n < d->ncpus; n++) {
		size_t rem = d->node_ram_bytes;
		size_t off = 0;

		CHECK_ALLOCATION(d->node_ram[n] =
		    (uint8_t *)calloc(1, d->node_ram_bytes));

		for (b = 0; rem > 0 && b < 4U; b++) {
			size_t bsz = rem > TC2000_BANK_SIZE
			    ? TC2000_BANK_SIZE : rem;
			uint32_t switch_pa = tc2000_memoffset_to_paddr(
			    n, (uint32_t)off, 0);
			uint32_t bypass_pa = tc2000_memoffset_to_paddr(
			    n, (uint32_t)off, 1);
			struct tc2000_bank_view *v =
			    &d->bank_views[d->n_bank_views++];

			v->ptr = d->node_ram[n] + off;
			v->size = bsz;

			snprintf(tmpstr, sizeof(tmpstr),
			    "tc2000_ram_n%u_b%u", n, b);
			memory_device_register(machine->memory, tmpstr,
			    switch_pa, bsz, dev_tc2000_ram_access, v,
			    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
			    v->ptr);

			snprintf(tmpstr, sizeof(tmpstr),
			    "tc2000_ram_n%u_b%u_bypass", n, b);
			memory_device_register(machine->memory, tmpstr,
			    bypass_pa, bsz, dev_tc2000_ram_access, v,
			    DM_READS_HAVE_NO_SIDE_EFFECTS, NULL);

			off += bsz;
			rem -= bsz;
		}
	}

	/*  Attach MC88200 Code CMMU #1 (0xfff7f000) & Data CMMU (0xfff7e000):  */
	for (n = 0; n < d->ncpus; n++) {
		struct m8820x_cmmu *icmmu, *dcmmu;

		CHECK_ALLOCATION(icmmu = (struct m8820x_cmmu *)
		    calloc(1, sizeof(struct m8820x_cmmu)));
		icmmu->reg[CMMU_IDR] = (0x7fU << 24) | (M88200_ID << 21) |
		    (9U << 16);
		icmmu->batc[8] = BATC8;
		icmmu->batc[9] = BATC9;
		machine->cpus[n]->cd.m88k.cmmu[0] = icmmu;

		CHECK_ALLOCATION(dcmmu = (struct m8820x_cmmu *)
		    calloc(1, sizeof(struct m8820x_cmmu)));
		dcmmu->reg[CMMU_IDR] = (0x7eU << 24) | (M88200_ID << 21) |
		    (9U << 16);
		dcmmu->batc[8] = BATC8;
		dcmmu->batc[9] = BATC9;
		machine->cpus[n]->cd.m88k.cmmu[1] = dcmmu;
	}

	/*  Map CPU 0 CMMUs at local board physical addresses:  */
	snprintf(tmpstr, sizeof(tmpstr), "m8820x addr=0x%x addr2=0",
	    TC2000_CMMU_CODE1_ADDR);
	device_add(machine, tmpstr);

	snprintf(tmpstr, sizeof(tmpstr), "m8820x addr=0x%x addr2=1",
	    TC2000_CMMU_DATA_ADDR);
	device_add(machine, tmpstr);

	/*  Shadow Code CMMU #2 at 0xfff7d000 (absent on single-ICMMU board):  */
	d->cmmu2_reg[CMMU_IDR] = 0;
	d->cmmu2_batc[8] = BATC8;
	d->cmmu2_batc[9] = BATC9;
	memory_device_register(machine->memory, "tc2000_cmmu2",
	    TC2000_CMMU_CODE2_ADDR, M8820X_LENGTH,
	    dev_tc2000_cmmu2_access, d, DM_DEFAULT, NULL);

	/*  Empty CMMU slots in 0xfff00000..0xffffffff return 0 (no bus error):  */
	memory_device_register(machine->memory, "tc2000_cmmu_bus_lo",
	    0xfff00000ULL, TC2000_CMMU_CODE2_ADDR - 0xfff00000U,
	    dev_tc2000_empty_cmmu_access, d, DM_DEFAULT, NULL);
	memory_device_register(machine->memory, "tc2000_cmmu_bus_hi",
	    TC2000_CMMU_CODE1_ADDR + M8820X_LENGTH,
	    0x100000U - (TC2000_CMMU_CODE1_ADDR + M8820X_LENGTH - 0xfff00000U),
	    dev_tc2000_empty_cmmu_access, d, DM_DEFAULT, NULL);

	/*  CMRAM intercept window at 0x60800000 (8 MB):  */
	memory_device_register(machine->memory, "tc2000_cmram_intercept",
	    TC2000_CMRAM_INTERCEPT_PA, TC2000_BANK_SIZE,
	    dev_tc2000_cmram_intercept_access, d, DM_DEFAULT, NULL);

	/*  Local node hardware registers (0xe0700000..0xe07fffff):  */
	memory_device_register(machine->memory, "tc2000_node_io",
	    TC2000_NODE_IO_BASE, TC2000_NODE_IO_SIZE,
	    dev_tc2000_node_io_access, d, DM_DEFAULT, NULL);

	/*  Initialize default TCS node table so even raw/test boots see it:  */
	memset(d->node_ram[0] + TC2000_TCS_NODE_TABLE, 0xff, 512U);
	wr_be16(d->node_ram[0] + TC2000_TCS_MY_NODE, 0);
	for (n = 0; n < d->ncpus; n++)
		d->node_ram[0][TC2000_TCS_NODE_TABLE + n] = d->node_sig;

	/*  Poll TCS mailbox & console rings every 16384 instructions:  */
	machine_add_tickfunction(machine, dev_tc2000_tick, d, 14);

	return d;
}
