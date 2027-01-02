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
#include "diskimage.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "mt.h"
#include "net.h"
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
#define	TCS_CMD_SET_COMP_OP	0x10U
#define	TCS_CMD_COMP_OP		0x11U
#define	TCS_CMD_SHUTDOWN	0x20U
#define	TCS_CMD_SET_VAR		0x24U
#define	TCS_CMD_GET_VAR		0x25U
#define	TCS_CMD_GET_TIME	0x27U
#define	TCS_CMD_SET_TIME	0x28U
#define	TCS_CMD_WARM_BOOT	0x2aU
#define	TCS_CMD_COLD_BOOT	0x2bU
#define	TCS_SUBCMD_COMP_STATE	0x05U
#define	TCS_STAT_DONE		0x01U
#define	TCS_STAT_ERROR		0x03U

/*  TCS variable store (small table for _tcs_set_var / _tcs_get_var):  */
#define	TCS_MAX_VARS		32U

/*  Interphase V/SCSI 4210 (Jaguar / SHA) constants:  */
#define	SHA_MSR_CNA		0x0001U
#define	SHA_MSR_BOK		0x0002U
#define	SHA_MCR_SQM		0x0001U
#define	SHA_MCR_BD_RESET	0x1000U
#define	SHA_MCE_OFF		0x0010U
#define	SHA_CQE_BASE		0x001cU
#define	SHA_CQE_COUNT		10U
#define	SHA_CQE_SIZE		12U
#define	SHA_DEFAULT_CRB		0x073cU
#define	SHA_CRSW_CRBV		0x0001U
#define	SHA_CRSW_CCRC		0x0002U
#define	SHA_CRSW_ER		0x0004U
#define	SHA_CRSW_QMS		0x0020U
#define	SHA_CMD_SCSI		0x0020U
#define	SHA_CMD_INIT_CTRL	0x0041U
#define	SHA_CMD_INIT_WQ		0x0042U
#define	SHA_ERR_SEL_TIMEOUT	0x30U
#define	SHA_ERR_SHORT_XFER	0x34U
#define	SHA_RESP_Q_SIZE		16U

/*  Excelan EXOS/302 VMEbus Ethernet controller constants:  */
#define	EXOS_CMD_NET_MODE	0x08U
#define	EXOS_CMD_NET_ADDRS	0x09U
#define	EXOS_CMD_NET_RECV	0x0aU
#define	EXOS_CMD_NET_STSTCS	0x0bU
#define	EXOS_CMD_TRANSMIT	0x0cU
#define	EXOS_CMD_RECEIVE	0x0dU
#define	EXOS_CMD_TRANSMIT_SELF	0x0eU
#define	EXOS_RX_Q_SIZE		16U

struct tc2000_exos_rxbuf {
	uint16_t	mb_id;
	uint16_t	hdr_len;
	uint32_t	hdr_vme;
	uint16_t	data_len;
	uint32_t	data_vme;
};

struct tc2000_exos {
	struct nic_data	nic;
	int		enabled;
	int		in_reset;
	int		configured;
	uint8_t		cfg_bytes[8];
	uint32_t	cfg_idx;
	uint8_t		am_reg;
	uint32_t	h2x_seg_vme;
	uint32_t	h2x_head_vme;
	uint32_t	x2h_seg_vme;
	uint32_t	x2h_head_vme;
	uint8_t		x2h_itype;
	uint8_t		x2h_ivec;
	int		rx_enabled;
	struct tc2000_exos_rxbuf rx_q[EXOS_RX_Q_SIZE];
	uint32_t	rx_head;
	uint32_t	rx_tail;
	uint8_t		last_tx[1600];
	size_t		last_tx_len;
};

struct tc2000_sha_resp {
	uint16_t	crsw;
	uint32_t	tag;
	uint8_t		iopb[64];
	uint8_t		irq_level;
	uint8_t		irq_vec;
	int		ie;
};

struct tc2000_sha {
	uint8_t		sram[TC2000_SHA_SRAM_SIZE];
	uint16_t	crb_off;
	uint8_t		irq_level;
	uint8_t		irq_vec;
	int		queue_mode;
	struct tc2000_sha_resp resp_q[SHA_RESP_Q_SIZE];
	uint32_t	resp_head;
	uint32_t	resp_tail;
};

/*  Per-bank registration metadata:  */
struct tc2000_bank_view {
	struct tc2000_data *d;
	uint32_t	node_idx;
	size_t		base_off;
	uint8_t		*ptr;
	size_t		size;
};

struct tc2000_self_bank_view {
	struct tc2000_data *d;
	uint32_t	bank;
	size_t		size;
};

struct tc2000_node_view {
	struct tc2000_data *d;
	uint32_t	node_idx;
	uint32_t	bank;
	size_t		size;
};

struct tc2000_node {
	uint32_t	idx;			/*  0-based CPU index  */
	uint32_t	pnode;			/*  1-based physical node (1..63)  */
	uint8_t		*ram;
	size_t		ram_bytes;
	uint8_t		sig;

	/*  Per-node MC88200 CMMU device state:  */
	struct m8820x_data *icmmu;
	struct m8820x_data *dcmmu;
	uint32_t	cmmu2_reg[256];
	uint32_t	cmmu2_batc[N_M88200_BATC_REGS];

	/*  Per-node CPU interrupt & DUART/RTC clock state:  */
	struct interrupt cpu_irq;
	int		irq_asserted;
	uint32_t	hi_pending;		/*  Host/Soft IRQ pending (0x20)  */
	uint32_t	clock_irq_en;		/*  0xe07e0000  */
	uint32_t	clock_cmp;		/*  0xe07e0004  */
	int		clock_armed;
	int		clock_pending;		/*  Hardclock IRQ pending (0x40)  */
	uint32_t	rtc_hi_bias;		/*  Writable upper 16 bits of 0xe07e8018  */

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
	uint32_t	vme_slave_map[TC2000_SMRAM_ENTRIES];

	uint8_t		tcs_comp_state;
	int		slave_started;
	int		atomic_bus_locked;
};

struct tc2000_data {
	struct machine	*machine;
	int		console_handle;
	int		atomic_bus_lock;	/*  0xe0780004 bit 0x400 lock  */
	uint32_t	vme_irq_mask;		/*  Pending VME IRQ levels (1..7)  */
	uint8_t		vme_irq_vec[8];		/*  Pending VME vector per level  */

	uint32_t	ncpus;
	size_t		node_ram_bytes;
	uint8_t		node_sig;
	struct tc2000_node *nodes;

	struct tc2000_bank_view bank_views[TC2000_MAX_NODES * 4];
	int		n_bank_views;
	struct tc2000_self_bank_view self_views[4];
	struct tc2000_node_view node_views[TC2000_MAX_NODES * 4];
	int		n_node_views;

	/*  Interphase V/SCSI 4210 (Jaguar / SHA) host adapter (on Node 0):  */
	struct tc2000_sha sha;

	/*  Excelan EXOS/302 VMEbus Ethernet controller (on Node 0):  */
	struct tc2000_exos ex;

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
 *  Per-node lookup, interrupts, slave bootstrap, and virtual clock helpers
 */

static struct tc2000_node *tc2000_calling_node(struct tc2000_data *d,
	struct cpu *cpu)
{
	uint32_t idx = 0;

	if (cpu != NULL && cpu->cpu_id >= 0 && (uint32_t)cpu->cpu_id < d->ncpus)
		idx = (uint32_t)cpu->cpu_id;
	return &d->nodes[idx];
}

static uint32_t tc2000_shared_us(const struct tc2000_data *d,
	const struct cpu *cpu)
{
	if (d->machine != NULL && d->machine->ncpus > 0 &&
	    d->machine->cpus[0] != NULL)
		return (uint32_t)((uint64_t)__atomic_load_n(
		    &d->machine->cpus[0]->ninstrs, __ATOMIC_RELAXED) / 20ULL);
	if (cpu != NULL)
		return (uint32_t)((uint64_t)__atomic_load_n(
		    &cpu->ninstrs, __ATOMIC_RELAXED) / 20ULL);
	return 0;
}

static uint32_t tc2000_node_clock_us(const struct tc2000_data *d,
	const struct tc2000_node *node, const struct cpu *cpu)
{
	return tc2000_shared_us(d, cpu) + node->rtc_hi_bias;
}

static uint32_t tc2000_highest_vme_irq(const struct tc2000_data *d)
{
	uint32_t enabled = d->vme_irq_mask & (d->nodes[0].b2vme_78[5] & 0xfeU);
	uint32_t lvl;

	for (lvl = 7U; lvl >= 1U; lvl--) {
		if ((enabled & (1U << lvl)) != 0)
			return lvl;
	}
	return 0;
}

static void tc2000_update_irq(struct tc2000_data *d, struct tc2000_node *node)
{
	int want;

	if (d->machine == NULL || node == NULL)
		return;
	want = (node->hi_pending != 0 && (node->b2vme_78[5] & 0x01U) != 0) ||
	    (node->clock_pending != 0 && (node->clock_irq_en & 0x01U) != 0) ||
	    (node->idx == 0 && tc2000_highest_vme_irq(d) != 0);
	if (want && !node->irq_asserted) {
		node->irq_asserted = 1;
		INTERRUPT_ASSERT(node->cpu_irq);
	} else if (!want && node->irq_asserted) {
		node->irq_asserted = 0;
		INTERRUPT_DEASSERT(node->cpu_irq);
	}
}

void dev_tc2000_raise_hi(struct tc2000_data *d, uint32_t node_idx)
{
	if (d == NULL || d->nodes == NULL || node_idx >= d->ncpus)
		return;
	d->nodes[node_idx].hi_pending = 1;
	tc2000_update_irq(d, &d->nodes[node_idx]);
}

int dev_tc2000_hi_pending(const struct tc2000_data *d, uint32_t node_idx)
{
	if (d == NULL || d->nodes == NULL || node_idx >= d->ncpus)
		return 0;
	return d->nodes[node_idx].hi_pending ? 1 : 0;
}

uint32_t dev_tc2000_node_pnode(const struct tc2000_data *d, uint32_t node_idx)
{
	if (d == NULL || d->nodes == NULL || node_idx >= d->ncpus)
		return 0;
	return d->nodes[node_idx].pnode;
}

static void tc2000_start_slave(struct tc2000_data *d, struct tc2000_node *node,
	uint32_t entry_pa)
{
	struct cpu *scpu;
	struct m8820x_cmmu *icmmu, *dcmmu;

	if (d->machine == NULL || node->idx == 0 ||
	    (int)node->idx >= d->machine->ncpus)
		return;

	scpu = d->machine->cpus[node->idx];
	if (scpu == NULL)
		return;

	/*  Reset slave CMMUs with translation disabled (MMU off) while
	    preserving hardware IDRs and hardwired BATC8/BATC9:  */
	icmmu = scpu->cd.m88k.cmmu[0];
	dcmmu = scpu->cd.m88k.cmmu[1];
	if (icmmu != NULL) {
		uint32_t idr = icmmu->reg[CMMU_IDR];
		memset(icmmu, 0, sizeof(*icmmu));
		icmmu->reg[CMMU_IDR] = idr;
		icmmu->batc[8] = BATC8;
		icmmu->batc[9] = BATC9;
	}
	if (dcmmu != NULL) {
		uint32_t idr = dcmmu->reg[CMMU_IDR];
		memset(dcmmu, 0, sizeof(*dcmmu));
		dcmmu->reg[CMMU_IDR] = idr;
		dcmmu->batc[8] = BATC8;
		dcmmu->batc[9] = BATC9;
	}

	scpu->byte_order = EMUL_BIG_ENDIAN;
	scpu->pc = entry_pa;
	scpu->cd.m88k.cr[M88K_CR_SSBR] = 0;
	scpu->cd.m88k.cr[M88K_CR_PSR] = M88K_PSR_MODE | M88K_PSR_IND |
	    M88K_PSR_SER | M88K_PSR_SFD | M88K_PSR_SFD2;
	if (scpu->invalidate_translation_caches != NULL)
		scpu->invalidate_translation_caches(scpu, 0, INVALIDATE_ALL);
	__atomic_store_n(&scpu->running, true, __ATOMIC_RELEASE);
	node->slave_started = 1;

	debugmsg(SUBSYS_MACHINE, "tc2000", VERBOSITY_INFO,
	    "started slave CPU %u (pnode %u) at PA 0x%08x",
	    node->idx, node->pnode, entry_pa);
}

static void tc2000_node_doorbell_check(struct tc2000_data *d,
	struct tc2000_node *node, uint64_t off, size_t len)
{
	/*  Host / Inter-Processor Interrupt doorbell (offset 0x2000):  */
	if (off < TC2000_HI_DOORBELL_OFFSET + 4U &&
	    off + len > TC2000_HI_DOORBELL_OFFSET) {
		machine_io_lock(d->machine);
		if (rd_be32(node->ram + TC2000_HI_DOORBELL_OFFSET) != 0) {
			wr_be32(node->ram + TC2000_HI_DOORBELL_OFFSET, 0);
			node->hi_pending = 1;
			tc2000_update_irq(d, node);
		}
		machine_io_unlock(d->machine);
	}

	/*  Slave uboot start mailbox (0x1704 = cmd 1, 0x1708 = entry PA):  */
	if (node->idx > 0 && off < TC2000_UBOOT_CMD_OFFSET + 4U &&
	    off + len > TC2000_UBOOT_CMD_OFFSET) {
		machine_io_lock(d->machine);
		if (rd_be32(node->ram + TC2000_UBOOT_CMD_OFFSET) == 1U) {
			uint32_t entry_pa = rd_be32(
			    node->ram + TC2000_UBOOT_ENTRY_OFFSET);
			wr_be32(node->ram + TC2000_UBOOT_CMD_OFFSET, 0);
			tc2000_start_slave(d, node, entry_pa);
		}
		machine_io_unlock(d->machine);
	}
}


/*****************************************************************************
 *  NUMA RAM bank access (fast dyntrans, local-self pnode=0, and doorbells)
 */

static void tc2000_invalidate_ram_code_cpu(struct cpu *src, struct cpu *c,
	uint32_t pnode, uint32_t target_idx, size_t off, size_t len)
{
	size_t page_start, page_end, cur;

	if (c == NULL || c->invalidate_code_translation == NULL || len == 0)
		return;

	page_start = off & ~(size_t)0xfffU;
	page_end = (off + len - 1U) & ~(size_t)0xfffU;

	for (cur = page_start; ; cur += 0x1000U) {
		uint32_t sw_pa = tc2000_memoffset_to_paddr(pnode,
		    (uint32_t)cur, 0);
		uint32_t bp_pa = tc2000_memoffset_to_paddr(pnode,
		    (uint32_t)cur, 1);
		if (machine_paddr_has_code(c->machine, sw_pa))
			cpu_queue_remote_invalidation(src, c, sw_pa, 0);
		if (machine_paddr_has_code(c->machine, bp_pa))
			cpu_queue_remote_invalidation(src, c, bp_pa, 0);
		if ((uint32_t)c->cpu_id == target_idx) {
			uint32_t self_sw_pa = tc2000_memoffset_to_paddr(0,
			    (uint32_t)cur, 0);
			uint32_t self_bp_pa = tc2000_memoffset_to_paddr(0,
			    (uint32_t)cur, 1);
			if (machine_paddr_has_code(c->machine, self_sw_pa))
				cpu_queue_remote_invalidation(src, c,
				    self_sw_pa, 0);
			if (machine_paddr_has_code(c->machine, self_bp_pa))
				cpu_queue_remote_invalidation(src, c,
				    self_bp_pa, 0);
		}
		if (cur >= page_end)
			break;
	}
}

static void tc2000_invalidate_ram_code_all(struct tc2000_data *d,
	uint32_t target_idx, size_t off, size_t len)
{
	uint32_t pnode, i;

	if (d == NULL || d->machine == NULL || d->machine->cpus == NULL ||
	    target_idx >= d->ncpus || len == 0)
		return;

	pnode = d->nodes[target_idx].pnode;
	for (i = 0; i < d->ncpus; i++) {
		if (i > 0 && !d->nodes[i].slave_started)
			continue;
		tc2000_invalidate_ram_code_cpu(NULL, d->machine->cpus[i],
		    pnode, target_idx, off, len);
	}
}

static unsigned char *tc2000_self_ram_ptr(struct cpu *cpu,
	uint64_t relative_addr, void *extra)
{
	struct tc2000_self_bank_view *v = (struct tc2000_self_bank_view *)extra;
	struct tc2000_node *node = tc2000_calling_node(v->d, cpu);
	size_t off = ((size_t)v->bank << 23) + (size_t)relative_addr;

	if (relative_addr >= v->size || off >= node->ram_bytes)
		return NULL;
	if (v->bank == 0 && (
	    (relative_addr >= TC2000_HI_DOORBELL_OFFSET &&
	     relative_addr < TC2000_HI_DOORBELL_OFFSET + 4U) ||
	    (node->idx > 0 && relative_addr >= TC2000_UBOOT_CMD_OFFSET &&
	     relative_addr < TC2000_UBOOT_CMD_OFFSET + 4U)))
		return NULL;
	return node->ram + off;
}

static unsigned char *tc2000_node_ram_db_ptr(struct cpu *cpu,
	uint64_t relative_addr, void *extra)
{
	struct tc2000_node_view *v = (struct tc2000_node_view *)extra;
	struct tc2000_node *node = &v->d->nodes[v->node_idx];
	size_t off = ((size_t)v->bank << 23) + (size_t)relative_addr;
	(void)cpu;

	if (relative_addr >= v->size || off >= node->ram_bytes)
		return NULL;
	if (v->bank == 0 && (
	    (relative_addr >= TC2000_HI_DOORBELL_OFFSET &&
	     relative_addr < TC2000_HI_DOORBELL_OFFSET + 4U) ||
	    (node->idx > 0 && relative_addr >= TC2000_UBOOT_CMD_OFFSET &&
	     relative_addr < TC2000_UBOOT_CMD_OFFSET + 4U)))
		return NULL;
	return node->ram + off;
}

static unsigned char *tc2000_bank_ram_ptr(struct cpu *cpu,
	uint64_t relative_addr, void *extra)
{
	struct tc2000_bank_view *v = (struct tc2000_bank_view *)extra;
	(void)cpu;

	if (relative_addr >= v->size)
		return NULL;
	return v->ptr + relative_addr;
}

DEVICE_ACCESS(tc2000_ram)
{
	struct tc2000_bank_view *v = (struct tc2000_bank_view *)extra;
	(void)mem;

	if (relative_addr + len > v->size)
		return 0;
	if (writeflag == MEM_WRITE) {
		memcpy(v->ptr + relative_addr, data, len);
		if (cpu != NULL && v->d != NULL &&
		    v->node_idx < v->d->ncpus) {
			tc2000_invalidate_ram_code_cpu(cpu, cpu,
			    v->d->nodes[v->node_idx].pnode, v->node_idx,
			    v->base_off + (size_t)relative_addr, len);
		}
	} else {
		memcpy(data, v->ptr + relative_addr, len);
	}
	return 1;
}

/*
 *  Local-self RAM window (pnode == 0, both switch and bypass):
 *  Always routes to the calling CPU's own node RAM.
 */
DEVICE_ACCESS(tc2000_self_ram)
{
	struct tc2000_self_bank_view *v = (struct tc2000_self_bank_view *)extra;
	struct tc2000_node *node = tc2000_calling_node(v->d, cpu);
	size_t off = ((size_t)v->bank << 23) + (size_t)relative_addr;
	(void)mem;

	if (relative_addr + len > v->size || off + len > node->ram_bytes)
		return 0;
	if (writeflag == MEM_WRITE) {
		memcpy(node->ram + off, data, len);
		tc2000_invalidate_ram_code_cpu(cpu, cpu, node->pnode,
		    node->idx, off, len);
		if (v->bank == 0)
			tc2000_node_doorbell_check(v->d, node,
			    relative_addr, len);
	} else {
		memcpy(data, node->ram + off, len);
	}
	return 1;
}

/*
 *  Per-node Bank 0 low RAM (0x0000..0x3fff) & bypass window:
 *  Accesses a specific target node's RAM and intercepts uboot & HI doorbells.
 */
DEVICE_ACCESS(tc2000_node_ram_db)
{
	struct tc2000_node_view *v = (struct tc2000_node_view *)extra;
	struct tc2000_node *node = &v->d->nodes[v->node_idx];
	size_t off = ((size_t)v->bank << 23) + (size_t)relative_addr;
	(void)mem;

	if (relative_addr + len > v->size || off + len > node->ram_bytes)
		return 0;
	if (writeflag == MEM_WRITE) {
		memcpy(node->ram + off, data, len);
		tc2000_invalidate_ram_code_cpu(cpu, cpu, node->pnode,
		    v->node_idx, off, len);
		if (v->bank == 0)
			tc2000_node_doorbell_check(v->d, node,
			    relative_addr, len);
	} else {
		memcpy(data, node->ram + off, len);
	}
	return 1;
}


/*****************************************************************************
 *  Per-node MC88200 CMMU dispatch (0xfff7f000 Code #1, 0xfff7e000 Data,
 *  0xfff7d000 Shadow Code #2)
 */

DEVICE_ACCESS(tc2000_icmmu)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	struct tc2000_node *node = tc2000_calling_node(d, cpu);

	return dev_m8820x_access_reg(cpu, mem, relative_addr, data, len,
	    writeflag, node->icmmu);
}

DEVICE_ACCESS(tc2000_dcmmu)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	struct tc2000_node *node = tc2000_calling_node(d, cpu);

	return dev_m8820x_access_reg(cpu, mem, relative_addr, data, len,
	    writeflag, node->dcmmu);
}

DEVICE_ACCESS(tc2000_cmmu2)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	struct tc2000_node *node = tc2000_calling_node(d, cpu);
	uint64_t idata = 0, odata = 0;
	size_t r = (size_t)(relative_addr / 4U);
	(void)mem;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (r >= 0x100 && r < 0x100 + N_M88200_BATC_REGS) {
		size_t bi = r - 0x100;
		if (writeflag == MEM_WRITE)
			node->cmmu2_batc[bi] = (uint32_t)idata;
		else
			odata = node->cmmu2_batc[bi];
	} else if (r < 256) {
		if (writeflag == MEM_WRITE) {
			if (r != CMMU_IDR)
				node->cmmu2_reg[r] = (uint32_t)idata;
		} else {
			odata = node->cmmu2_reg[r];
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
	struct tc2000_node *caller = tc2000_calling_node(d, cpu);
	uint32_t entry = caller->cmram[tc2000_cmram_index(
	    TC2000_CMRAM_INTERCEPT_SRC)];
	uint32_t bank = (entry >> 16) & TC2000_BANK_MASK;
	uint32_t pnode = (entry >> 18) & TC2000_PNODE_MASK;
	uint32_t target_idx = (pnode == 0) ? caller->idx : (pnode - 1U);
	size_t off = ((size_t)bank << 23) + (size_t)relative_addr;
	(void)mem;

	if (target_idx >= d->ncpus || d->nodes[target_idx].ram == NULL ||
	    off + len > d->nodes[target_idx].ram_bytes)
		return 0;

	if (writeflag == MEM_WRITE) {
		memcpy(d->nodes[target_idx].ram + off, data, len);
		tc2000_invalidate_ram_code_cpu(cpu, cpu,
		    d->nodes[target_idx].pnode, target_idx, off, len);
	} else {
		memcpy(data, d->nodes[target_idx].ram + off, len);
	}
	return 1;
}


/*****************************************************************************
 *  Local node hardware registers (0xe0700000..0xe07fffff)
 */

void dev_tc2000_cmram_write(struct tc2000_data *d, uint32_t addr, uint32_t val)
{
	d->nodes[0].cmram[tc2000_cmram_index(addr)] = val;
}

uint32_t dev_tc2000_cmram_read(struct tc2000_data *d, uint32_t addr)
{
	return d->nodes[0].cmram[tc2000_cmram_index(addr)];
}

uint32_t dev_tc2000_vme_irq_pending(const struct tc2000_data *d)
{
	return d != NULL ? d->vme_irq_mask : 0;
}

static void tc2000_vme_raise_irq(struct tc2000_data *d, uint8_t level,
	uint8_t vec)
{
	if (level < 1U || level > 7U)
		return;
	d->vme_irq_mask |= (1U << level);
	d->vme_irq_vec[level] = vec;
	tc2000_update_irq(d, &d->nodes[0]);
}

uint8_t dev_tc2000_vme_iack(struct tc2000_data *d, uint32_t level)
{
	uint8_t vec = 0xffU;

	if (d == NULL || level < 1U || level > 7U)
		return vec;
	if ((d->vme_irq_mask & (1U << level)) != 0) {
		vec = d->vme_irq_vec[level];
		d->vme_irq_mask &= ~(1U << level);
		tc2000_update_irq(d, &d->nodes[0]);
	}
	return vec;
}


/*****************************************************************************
 *  b2vme VMEbus Slave DMA translator (SMRAM at 0xe0720000..0xe0721fff)
 */

void dev_tc2000_smram_write(struct tc2000_data *d, uint32_t idx, uint32_t val)
{
	if (d != NULL && d->nodes != NULL && idx < TC2000_SMRAM_ENTRIES)
		d->nodes[0].vme_slave_map[idx] = val;
}

DEVICE_ACCESS(tc2000_remote_smram)
{
	struct tc2000_node_view *v = (struct tc2000_node_view *)extra;
	struct tc2000_node *node = &v->d->nodes[v->node_idx];
	uint32_t idx = (uint32_t)(relative_addr >> 2);
	(void)mem;

	if (idx >= TC2000_SMRAM_ENTRIES)
		return 0;
	if (writeflag == MEM_WRITE) {
		node->vme_slave_map[idx] =
		    (uint32_t)memory_readmax64(cpu, data, len);
	} else {
		memory_writemax64(cpu, data, len, node->vme_slave_map[idx]);
	}
	return 1;
}

int dev_tc2000_vme_dma_rw(struct tc2000_data *d, uint32_t vme_addr,
	uint8_t *buf, size_t len, int writeflag)
{
	size_t done = 0;

	if (d == NULL || d->nodes == NULL || buf == NULL)
		return 0;

	while (done < len) {
		uint32_t cur = vme_addr + (uint32_t)done;
		uint32_t pg_off = cur & 0x1fffU;
		size_t chunk = TC2000_PAGE_SIZE - pg_off;
		uint32_t sm_idx, entry, pnode, target_idx;
		size_t mem_off;

		if (chunk > len - done)
			chunk = len - done;

		if (cur < TC2000_VME_SLAVE_DMA_BASE ||
		    cur >= TC2000_VME_SLAVE_DMA_BASE +
		    TC2000_VME_SLAVE_DMA_SIZE)
			return 0;

		sm_idx = 512U + ((cur - TC2000_VME_SLAVE_DMA_BASE) >> 13);
		entry = d->nodes[0].vme_slave_map[sm_idx];
		pnode = (entry >> 25) & TC2000_PNODE_MASK;
		target_idx = (pnode == 0) ? 0U : (pnode - 1U);
		mem_off = (size_t)(entry & 0x01ffe000U) | pg_off;

		if (target_idx >= d->ncpus ||
		    d->nodes[target_idx].ram == NULL ||
		    mem_off + chunk > d->nodes[target_idx].ram_bytes)
			return 0;

		if (writeflag == MEM_WRITE) {
			memcpy(d->nodes[target_idx].ram + mem_off,
			    buf + done, chunk);
			tc2000_invalidate_ram_code_all(d, target_idx, mem_off,
			    chunk);
		} else {
			memcpy(buf + done,
			    d->nodes[target_idx].ram + mem_off, chunk);
		}

		done += chunk;
	}
	return 1;
}


/*****************************************************************************
 *  Interphase V/SCSI 4210 (Jaguar / SHA) VMEbus SCSI Host Adapter
 */

static void tc2000_sha_reset(struct tc2000_data *d)
{
	struct tc2000_sha *sha = &d->sha;

	memset(sha->sram, 0, sizeof(sha->sram));
	sha->crb_off = SHA_DEFAULT_CRB;
	sha->irq_level = 6U;
	sha->irq_vec = 0xfeU;
	sha->queue_mode = 0;
	sha->resp_head = 0;
	sha->resp_tail = 0;
	wr_be16(sha->sram + 0x000U, SHA_MSR_BOK);

	/*  Configuration Status Block (CSB at +0x788): V/SCSI 4210 rev >= 'I'
	    so nX prints a clean banner and enables scatter/gather DMA.  */
	sha->sram[0x788U + 0x03U] = '4';
	sha->sram[0x788U + 0x04U] = '2';
	sha->sram[0x788U + 0x05U] = '1';
	sha->sram[0x788U + 0x09U] = '0';
	sha->sram[0x788U + 0x0dU] = '1';
	sha->sram[0x788U + 0x0eU] = '0';
	sha->sram[0x788U + 0x0fU] = 'I';

	d->vme_irq_mask &= ~(1U << 6);
	if (d->nodes != NULL)
		tc2000_update_irq(d, &d->nodes[0]);
}

static void tc2000_sha_post_next(struct tc2000_data *d)
{
	struct tc2000_sha *sha = &d->sha;
	uint16_t crb = sha->crb_off;
	struct tc2000_sha_resp *r;

	if (sha->resp_head == sha->resp_tail)
		return;
	if ((size_t)crb + 0x4cU > TC2000_SHA_SRAM_SIZE)
		return;
	if ((rd_be16(sha->sram + crb) & SHA_CRSW_CRBV) != 0)
		return;

	r = &sha->resp_q[sha->resp_head];
	sha->resp_head = (sha->resp_head + 1U) % SHA_RESP_Q_SIZE;

	wr_be32(sha->sram + crb + 4U, r->tag);
	memcpy(sha->sram + crb + 12U, r->iopb, 64U);
	wr_be16(sha->sram + crb + 0U, r->crsw);

	if (r->ie)
		tc2000_vme_raise_irq(d, r->irq_level, r->irq_vec);
}

static void tc2000_sha_enqueue_resp(struct tc2000_data *d, uint16_t crsw,
	uint32_t tag, const uint8_t iopb[64], uint8_t irq_level,
	uint8_t irq_vec, int ie)
{
	struct tc2000_sha *sha = &d->sha;
	uint32_t next = (sha->resp_tail + 1U) % SHA_RESP_Q_SIZE;
	struct tc2000_sha_resp *r;

	if (next == sha->resp_head) {
		debugmsg(SUBSYS_DEVICE, "tc2000_sha", VERBOSITY_WARNING,
		    "completion queue full, dropping tag=0x%08x", tag);
		return;
	}
	r = &sha->resp_q[sha->resp_tail];
	r->crsw = crsw;
	r->tag = tag;
	memcpy(r->iopb, iopb, 64U);
	r->irq_level = irq_level;
	r->irq_vec = irq_vec;
	r->ie = ie;
	sha->resp_tail = next;

	tc2000_sha_post_next(d);
}

static size_t tc2000_scsi_cdb_len(uint8_t opcode)
{
	switch (opcode >> 5) {
	case 0: return 6U;
	case 1:
	case 2: return 10U;
	case 5: return 12U;
	default: return 6U;
	}
}

static int tc2000_sha_sg_transfer(struct tc2000_data *d, uint32_t sg_vme_addr,
	uint16_t n_sg, uint8_t *buf, size_t total_len, int writeflag)
{
	size_t off = 0;
	uint16_t i;

	for (i = 0; i < n_sg && off < total_len; i++) {
		uint8_t ent[8];
		uint16_t seg_len;
		uint32_t seg_addr;
		size_t chunk;

		if (!dev_tc2000_vme_dma_rw(d, sg_vme_addr + (uint32_t)i * 8U,
		    ent, sizeof(ent), MEM_READ))
			return 0;

		seg_len = rd_be16(ent + 0U);
		seg_addr = rd_be32(ent + 2U);
		chunk = seg_len;
		if (chunk > total_len - off)
			chunk = total_len - off;
		if (chunk == 0)
			continue;
		if (!dev_tc2000_vme_dma_rw(d, seg_addr, buf + off, chunk,
		    writeflag))
			return 0;
		off += chunk;
	}
	return 1;
}

static void tc2000_sha_exec_scsi(struct tc2000_data *d, struct cpu *cpu,
	uint8_t iopb[64], uint32_t tag, uint8_t irq_level, uint8_t irq_vec,
	int ie)
{
	uint16_t opt = rd_be16(iopb + 2U);
	uint16_t unit = rd_be16(iopb + 0x1eU);
	uint32_t target = unit & 7U;
	uint32_t bus = (unit >> 6) & 1U;
	int is_sg = (opt & 0x0002U) != 0;
	int is_write = (opt & 0x0100U) != 0;
	uint32_t buf_addr = rd_be32(iopb + 0x10U);
	uint32_t req_len = is_sg ? rd_be32(iopb + 0x18U) : rd_be32(iopb + 0x14U);
	uint16_t n_sg = is_sg ? rd_be16(iopb + 0x16U) : 0U;
	uint16_t crsw = SHA_CRSW_CRBV | SHA_CRSW_CCRC;
	struct scsi_transfer *st;
	size_t cdb_len;
	uint8_t scsi_status = 0;

	if (d->machine == NULL || bus != 0 ||
	    !diskimage_exist(d->machine, (int)target, DISKIMAGE_SCSI)) {
		iopb[4] = 0;
		iopb[5] = SHA_ERR_SEL_TIMEOUT;
		crsw |= SHA_CRSW_ER;
		tc2000_sha_enqueue_resp(d, crsw, tag, iopb, irq_level,
		    irq_vec, ie);
		return;
	}

	cdb_len = tc2000_scsi_cdb_len(iopb[0x20U]);
	st = scsi_transfer_alloc();
	scsi_transfer_allocbuf(&st->cmd_len, &st->cmd, cdb_len, 0);
	memcpy(st->cmd, iopb + 0x20U, cdb_len);

	if (is_write && req_len > 0) {
		scsi_transfer_allocbuf(&st->data_out_len, &st->data_out,
		    req_len, 1);
		if (is_sg)
			tc2000_sha_sg_transfer(d, buf_addr, n_sg,
			    st->data_out, req_len, MEM_READ);
		else
			dev_tc2000_vme_dma_rw(d, buf_addr, st->data_out,
			    req_len, MEM_READ);
		st->data_out_offset = req_len;
	}

	diskimage_scsicommand(cpu, (int)target, DISKIMAGE_SCSI, st);

	if (st->status != NULL && st->status_len > 0)
		scsi_status = st->status[0];

	iopb[4] = scsi_status;
	iopb[5] = 0;

	if (!is_write && req_len > 0) {
		size_t actual = (st->data_in != NULL) ? st->data_in_len : 0;
		if (actual > req_len)
			actual = req_len;
		if (actual > 0) {
			if (is_sg)
				tc2000_sha_sg_transfer(d, buf_addr, n_sg,
				    st->data_in, actual, MEM_WRITE);
			else
				dev_tc2000_vme_dma_rw(d, buf_addr, st->data_in,
				    actual, MEM_WRITE);
		}
		if (scsi_status == 0 && actual < req_len) {
			iopb[5] = SHA_ERR_SHORT_XFER;
			wr_be32(iopb + 0x14U, (uint32_t)actual);
			crsw |= SHA_CRSW_ER;
		}
	}

	if (scsi_status != 0)
		crsw |= SHA_CRSW_ER;

	scsi_transfer_free(st);
	tc2000_sha_enqueue_resp(d, crsw, tag, iopb, irq_level, irq_vec, ie);
}

static void tc2000_sha_exec_qe(struct tc2000_data *d, struct cpu *cpu,
	uint32_t qe_off)
{
	struct tc2000_sha *sha = &d->sha;
	uint16_t iopb_off = rd_be16(sha->sram + qe_off + 2U);
	uint32_t tag = rd_be32(sha->sram + qe_off + 4U);
	uint8_t iopb[64];
	uint16_t cmd, opt, ilevel;
	uint8_t nvec, irq_level;
	int ie;

	/*  Clear QECR GO bit immediately (accepted by controller):  */
	wr_be16(sha->sram + qe_off, rd_be16(sha->sram + qe_off) & ~1U);

	if ((size_t)iopb_off + sizeof(iopb) > TC2000_SHA_SRAM_SIZE)
		return;
	memcpy(iopb, sha->sram + iopb_off, sizeof(iopb));

	cmd = rd_be16(iopb + 0U);
	opt = rd_be16(iopb + 2U);
	nvec = iopb[8];
	ilevel = rd_be16(iopb + 10U);
	ie = (opt & 0x0001U) != 0;
	irq_level = (ilevel >= 1U && ilevel <= 7U)
	    ? (uint8_t)ilevel : sha->irq_level;
	if (nvec == 0)
		nvec = sha->irq_vec;

	switch (cmd) {
	case SHA_CMD_INIT_CTRL: {
		uint16_t cib_off = rd_be16(iopb + 0x12U);
		if ((size_t)cib_off + 0x10U <= TC2000_SHA_SRAM_SIZE) {
			uint16_t nvec_w = rd_be16(sha->sram + cib_off + 4U);
			uint16_t crbo = rd_be16(sha->sram + cib_off + 0x0cU);
			if (((nvec_w >> 8) & 7U) != 0)
				sha->irq_level = (uint8_t)((nvec_w >> 8) & 7U);
			if ((nvec_w & 0xffU) != 0)
				sha->irq_vec = (uint8_t)(nvec_w & 0xffU);
			if (crbo != 0 &&
			    (size_t)crbo + 0x4cU <= TC2000_SHA_SRAM_SIZE)
				sha->crb_off = crbo;
		}
		iopb[4] = 0;
		iopb[5] = 0;
		tc2000_sha_enqueue_resp(d, SHA_CRSW_CRBV | SHA_CRSW_CCRC,
		    tag, iopb, irq_level, nvec, ie);
		break;
	}

	case SHA_CMD_INIT_WQ:
		iopb[4] = 0;
		iopb[5] = 0;
		tc2000_sha_enqueue_resp(d, SHA_CRSW_CRBV | SHA_CRSW_CCRC,
		    tag, iopb, irq_level, nvec, ie);
		break;

	case SHA_CMD_SCSI:
		tc2000_sha_exec_scsi(d, cpu, iopb, tag, irq_level, nvec, ie);
		break;

	default:
		debugmsg(SUBSYS_DEVICE, "tc2000_sha", VERBOSITY_DEBUG,
		    "unhandled SHA IOPB cmd=0x%04x tag=0x%08x", cmd, tag);
		iopb[4] = 0;
		iopb[5] = 0;
		tc2000_sha_enqueue_resp(d, SHA_CRSW_CRBV | SHA_CRSW_CCRC,
		    tag, iopb, irq_level, nvec, ie);
		break;
	}
}

int dev_tc2000_sha_access(struct tc2000_data *d, struct cpu *cpu,
	uint32_t off, uint8_t *data, size_t len, int writeflag)
{
	struct tc2000_sha *sha = &d->sha;

	if (off + len > TC2000_SHA_SRAM_SIZE)
		return 0;

	if (writeflag == MEM_READ) {
		memcpy(data, sha->sram + off, len);
		return 1;
	}

	memcpy(sha->sram + off, data, len);

	/*  MCR (+0x002) control writes:  */
	if (off <= 0x002U && off + len >= 0x004U) {
		uint16_t mcr = rd_be16(sha->sram + 0x002U);
		if ((mcr & SHA_MCR_BD_RESET) != 0) {
			tc2000_sha_reset(d);
		} else if ((mcr & SHA_MCR_SQM) != 0) {
			sha->queue_mode = 1;
			if ((size_t)sha->crb_off + 2U <= TC2000_SHA_SRAM_SIZE)
				wr_be16(sha->sram + sha->crb_off,
				    SHA_CRSW_QMS);
		}
	}

	/*  THAW (+0x008): clear bit 0 immediately to acknowledge workq thaw  */
	if (off <= 0x008U && off + len >= 0x00aU) {
		wr_be16(sha->sram + 0x008U,
		    rd_be16(sha->sram + 0x008U) & ~1U);
	}

	/*  MCE (+0x010) QECR write with GO bit set:  */
	if (off == SHA_MCE_OFF && (rd_be16(sha->sram + SHA_MCE_OFF) & 1U)) {
		tc2000_sha_exec_qe(d, cpu, SHA_MCE_OFF);
	}

	/*  CQE[0..9] (+0x01c + i*12) QECR write with GO bit set:  */
	if (off >= SHA_CQE_BASE &&
	    off < SHA_CQE_BASE + SHA_CQE_COUNT * SHA_CQE_SIZE) {
		uint32_t rel = off - SHA_CQE_BASE;
		if ((rel % SHA_CQE_SIZE) == 0 &&
		    (rd_be16(sha->sram + off) & 1U) != 0) {
			tc2000_sha_exec_qe(d, cpu, off);
		}
	}

	/*  CRB.CRSW cleared by host interrupt handler: post next queued resp  */
	if (off == sha->crb_off &&
	    (rd_be16(sha->sram + sha->crb_off) & SHA_CRSW_CRBV) == 0) {
		tc2000_sha_post_next(d);
	}

	return 1;
}


/*****************************************************************************
 *  Excelan EXOS/302 VMEbus Ethernet Controller (VME A24 0x00010000)
 */

static void tc2000_exos_reset(struct tc2000_data *d)
{
	struct tc2000_exos *ex = &d->ex;

	ex->in_reset = 1;
	ex->configured = 0;
	ex->cfg_idx = 0;
	ex->rx_enabled = 0;
	ex->rx_head = 0;
	ex->rx_tail = 0;
	d->vme_irq_mask &= ~(1U << TC2000_EXOS_IRQ_LEVEL);
	if (d->nodes != NULL)
		tc2000_update_irq(d, &d->nodes[0]);
}

static void tc2000_exos_init(struct tc2000_data *d, int standalone)
{
	struct tc2000_exos *ex = &d->ex;

	memset(ex, 0, sizeof(*ex));
	if (!standalone && d->machine != NULL) {
		net_generate_unique_mac(d->machine, ex->nic.mac_address);
		if (d->machine->emul != NULL &&
		    d->machine->emul->net != NULL) {
			net_add_nic(d->machine->emul->net, &ex->nic);
			ex->enabled = 1;
		}
	} else if (standalone) {
		static const uint8_t default_mac[6] = {
			0x08, 0x00, 0x1e, 0x00, 0x00, 0x01
		};
		memcpy(ex->nic.mac_address, default_mac, 6);
		ex->enabled = 1;
	}
	ex->x2h_ivec = TC2000_EXOS_DEFAULT_VEC;
}

static int tc2000_exos_x2h_ready(struct tc2000_data *d)
{
	struct tc2000_exos *ex = &d->ex;
	uint8_t hbuf[2], st;
	uint16_t link_off;
	uint32_t msg_vme;

	if (!ex->configured)
		return 0;
	if (!dev_tc2000_vme_dma_rw(d, ex->x2h_head_vme, hbuf, 2, MEM_READ))
		return 0;
	link_off = rd_be16(hbuf) & 0x1fffU;
	if (link_off < 2U)
		return 0;
	msg_vme = (ex->x2h_seg_vme & ~0x1fffU) | ((link_off - 2U) & 0x1fffU);
	if (!dev_tc2000_vme_dma_rw(d, msg_vme + 0x05U, &st, 1, MEM_READ))
		return 0;
	return (st & 1U) != 0;
}

static int tc2000_exos_post_reply(struct tc2000_data *d, uint16_t mb_id,
	uint8_t rqst, uint8_t rply, const uint8_t *body, size_t body_len)
{
	struct tc2000_exos *ex = &d->ex;
	uint8_t hbuf[2], msg[0x44];
	uint16_t link_off, next_link;
	uint32_t msg_vme;

	if (!ex->configured)
		return 0;
	if (!dev_tc2000_vme_dma_rw(d, ex->x2h_head_vme, hbuf, 2, MEM_READ))
		return 0;
	link_off = rd_be16(hbuf) & 0x1fffU;
	if (link_off < 2U)
		return 0;
	msg_vme = (ex->x2h_seg_vme & ~0x1fffU) | ((link_off - 2U) & 0x1fffU);
	if (!dev_tc2000_vme_dma_rw(d, msg_vme, msg, sizeof(msg), MEM_READ))
		return 0;
	if ((msg[0x05U] & 1U) == 0)
		return 0;

	next_link = rd_be16(msg + 0x02U) & 0x1fffU;
	wr_be16(msg + 0x0aU, mb_id);
	msg[0x0eU] = rqst;
	msg[0x0fU] = rply;
	if (body != NULL && body_len > 0) {
		if (body_len > sizeof(msg) - 0x10U)
			body_len = sizeof(msg) - 0x10U;
		memcpy(msg + 0x10U, body, body_len);
	}
	msg[0x05U] &= (uint8_t)~0x05U;	/*  clear owned-by-EXOS & error bits  */

	/*  Write back offsets 0x04..0x43 (preserving mb_link & host next):  */
	if (!dev_tc2000_vme_dma_rw(d, msg_vme + 0x04U, msg + 0x04U,
	    sizeof(msg) - 0x04U, MEM_WRITE))
		return 0;

	wr_be16(hbuf, next_link);
	dev_tc2000_vme_dma_rw(d, ex->x2h_head_vme, hbuf, 2, MEM_WRITE);

	if (ex->x2h_itype != 0)
		tc2000_vme_raise_irq(d, TC2000_EXOS_IRQ_LEVEL, ex->x2h_ivec);
	return 1;
}

static void tc2000_exos_config(struct tc2000_data *d)
{
	struct tc2000_exos *ex = &d->ex;
	uint32_t cfg_vme;
	uint8_t cm[0x50];

	cfg_vme = (uint32_t)ex->cfg_bytes[4] |
	    ((uint32_t)ex->cfg_bytes[5] << 8) |
	    ((uint32_t)ex->cfg_bytes[6] << 16) |
	    ((uint32_t)ex->cfg_bytes[7] << 24);
	if (!dev_tc2000_vme_dma_rw(d, cfg_vme, cm, sizeof(cm), MEM_READ)) {
		debugmsg(SUBSYS_DEVICE, "tc2000_exos", VERBOSITY_WARNING,
		    "config DMA read failed at VME 0x%08x", cfg_vme);
		return;
	}

	ex->h2x_seg_vme = ((uint32_t)rd_be16(cm + 0x38U) << 16) |
	    rd_be16(cm + 0x3aU);
	ex->h2x_head_vme = (ex->h2x_seg_vme & ~0x1fffU) |
	    (rd_be16(cm + 0x3cU) & 0x1fffU);
	ex->x2h_seg_vme = ((uint32_t)rd_be16(cm + 0x44U) << 16) |
	    rd_be16(cm + 0x46U);
	ex->x2h_head_vme = (ex->x2h_seg_vme & ~0x1fffU) |
	    (rd_be16(cm + 0x48U) & 0x1fffU);
	ex->x2h_itype = cm[0x4aU];
	ex->x2h_ivec = (uint8_t)(rd_be16(cm + 0x4cU) & 0xffU);
	if (ex->x2h_ivec == 0)
		ex->x2h_ivec = TC2000_EXOS_DEFAULT_VEC;

	/*  Report NX/300 3.0 / EXOS/302 3.2 firmware & completion code 0:  */
	cm[0x02U] = '3';
	cm[0x03U] = '0';
	cm[0x04U] = '3';
	cm[0x05U] = '2';
	cm[0x06U] = 0x00U;
	dev_tc2000_vme_dma_rw(d, cfg_vme + 0x02U, cm + 0x02U, 5, MEM_WRITE);

	ex->in_reset = 0;
	ex->configured = 1;
	ex->rx_head = 0;
	ex->rx_tail = 0;
}

static void tc2000_exos_process_h2x(struct tc2000_data *d)
{
	struct tc2000_exos *ex = &d->ex;
	int iter;

	for (iter = 0; iter < 16 && ex->configured; iter++) {
		uint8_t hbuf[2], msg[0x44], st;
		uint16_t link_off, next_link, mb_id;
		uint32_t msg_vme;
		uint8_t rqst;

		if (!dev_tc2000_vme_dma_rw(d, ex->h2x_head_vme, hbuf, 2,
		    MEM_READ))
			break;
		link_off = rd_be16(hbuf) & 0x1fffU;
		if (link_off < 2U)
			break;
		msg_vme = (ex->h2x_seg_vme & ~0x1fffU) |
		    ((link_off - 2U) & 0x1fffU);
		if (!dev_tc2000_vme_dma_rw(d, msg_vme, msg, sizeof(msg),
		    MEM_READ))
			break;
		if ((msg[0x05U] & 1U) == 0)
			break;

		next_link = rd_be16(msg + 0x02U) & 0x1fffU;
		mb_id = rd_be16(msg + 0x0aU);
		rqst = msg[0x0eU];

		/*  Return h2x slot to host & advance persistent head ptr:  */
		st = (uint8_t)(msg[0x05U] & ~1U);
		dev_tc2000_vme_dma_rw(d, msg_vme + 0x05U, &st, 1, MEM_WRITE);
		wr_be16(hbuf, next_link);
		dev_tc2000_vme_dma_rw(d, ex->h2x_head_vme, hbuf, 2, MEM_WRITE);

		switch (rqst) {
		case EXOS_CMD_NET_MODE:
			tc2000_exos_post_reply(d, mb_id, rqst, 0, NULL, 0);
			break;

		case EXOS_CMD_NET_ADDRS: {
			uint8_t body[8];
			uint8_t sub = msg[0x10U];
			uint8_t slot = msg[0x11U];
			memset(body, 0, sizeof(body));
			body[0] = sub;
			body[1] = slot;
			if (sub == 1U)
				memcpy(ex->nic.mac_address, msg + 0x12U, 6);
			memcpy(body + 2, ex->nic.mac_address, 6);
			tc2000_exos_post_reply(d, mb_id, rqst, 0, body,
			    sizeof(body));
			break;
		}

		case EXOS_CMD_NET_RECV:
			ex->rx_enabled = 1;
			tc2000_exos_post_reply(d, mb_id, rqst, 0, NULL, 0);
			break;

		case EXOS_CMD_NET_STSTCS: {
			uint16_t nwords = rd_be16(msg + 0x12U);
			uint32_t saddr = ((uint32_t)rd_be16(msg + 0x16U) << 16)
			    | rd_be16(msg + 0x18U);
			if (nwords > 0 && nwords <= 32U) {
				uint8_t zeros[128];
				memset(zeros, 0, (size_t)nwords * 4U);
				dev_tc2000_vme_dma_rw(d, saddr, zeros,
				    (size_t)nwords * 4U, MEM_WRITE);
			}
			tc2000_exos_post_reply(d, mb_id, rqst, 0, NULL, 0);
			break;
		}

		case EXOS_CMD_TRANSMIT:
		case EXOS_CMD_TRANSMIT_SELF: {
			uint8_t nblks = msg[0x11U];
			uint8_t pkt[1600];
			size_t pkt_len = 0;
			uint8_t bi;

			if (nblks > 4U)
				nblks = 4U;
			for (bi = 0; bi < nblks; bi++) {
				size_t boff = 0x12U + (size_t)bi * 6U;
				uint16_t blen;
				uint32_t baddr;
				if (boff + 6U > sizeof(msg))
					break;
				blen = rd_be16(msg + boff);
				baddr = ((uint32_t)rd_be16(msg + boff + 2U)
				    << 16) | rd_be16(msg + boff + 4U);
				if (blen == 0 || pkt_len + blen > sizeof(pkt))
					break;
				if (!dev_tc2000_vme_dma_rw(d, baddr,
				    pkt + pkt_len, blen, MEM_READ))
					break;
				pkt_len += blen;
			}
			if (pkt_len > 0) {
				memcpy(ex->last_tx, pkt, pkt_len);
				ex->last_tx_len = pkt_len;
				if (ex->nic.net != NULL)
					net_ethernet_tx(ex->nic.net, &ex->nic,
					    pkt, (int)pkt_len);
			}
			tc2000_exos_post_reply(d, mb_id, rqst, 0, NULL, 0);
			break;
		}

		case EXOS_CMD_RECEIVE: {
			uint32_t next = (ex->rx_tail + 1U) % EXOS_RX_Q_SIZE;
			if (next != ex->rx_head) {
				struct tc2000_exos_rxbuf *rb =
				    &ex->rx_q[ex->rx_tail];
				rb->mb_id = mb_id;
				rb->hdr_len = rd_be16(msg + 0x12U);
				rb->hdr_vme =
				    ((uint32_t)rd_be16(msg + 0x14U) << 16) |
				    rd_be16(msg + 0x16U);
				rb->data_len = rd_be16(msg + 0x18U);
				rb->data_vme =
				    ((uint32_t)rd_be16(msg + 0x1aU) << 16) |
				    rd_be16(msg + 0x1cU);
				ex->rx_tail = next;
			}
			break;
		}

		default:
			debugmsg(SUBSYS_DEVICE, "tc2000_exos", VERBOSITY_DEBUG,
			    "unhandled EXOS rqst 0x%02x (mb_id=%u)",
			    rqst, mb_id);
			tc2000_exos_post_reply(d, mb_id, rqst, 0, NULL, 0);
			break;
		}
	}
}

int dev_tc2000_exos_deliver_rx(struct tc2000_data *d, const uint8_t *pkt,
	size_t pkt_len)
{
	struct tc2000_exos *ex;
	struct tc2000_exos_rxbuf rb;
	uint8_t frame[1520];
	uint8_t body[14];
	size_t payload_len;

	if (d == NULL || pkt == NULL || pkt_len < 14U)
		return 0;
	ex = &d->ex;
	if (!ex->configured || ex->rx_head == ex->rx_tail)
		return 0;
	if (!tc2000_exos_x2h_ready(d))
		return 0;

	if (pkt_len > sizeof(frame))
		pkt_len = sizeof(frame);
	memcpy(frame, pkt, pkt_len);
	/*  _ex_rint requires payload_len >= 46 (60-byte min Ethernet frame): */
	if (pkt_len < 60U) {
		memset(frame + pkt_len, 0, 60U - pkt_len);
		pkt_len = 60U;
	}

	rb = ex->rx_q[ex->rx_head];
	payload_len = pkt_len - 14U;
	if (payload_len > rb.data_len)
		payload_len = rb.data_len;
	if (payload_len > 1506U)
		payload_len = 1506U;

	if (!dev_tc2000_vme_dma_rw(d, rb.hdr_vme, frame, 14U, MEM_WRITE))
		return 0;
	if (!dev_tc2000_vme_dma_rw(d, rb.data_vme, frame + 14U, payload_len,
	    MEM_WRITE))
		return 0;

	ex->rx_head = (ex->rx_head + 1U) % EXOS_RX_Q_SIZE;

	memset(body, 0, sizeof(body));
	body[1] = 2U;
	wr_be16(body + 2U, 14U);
	wr_be16(body + 4U, (uint16_t)(rb.hdr_vme >> 16));
	wr_be16(body + 6U, (uint16_t)(rb.hdr_vme & 0xffffU));
	wr_be16(body + 8U, (uint16_t)payload_len);
	wr_be16(body + 10U, (uint16_t)(rb.data_vme >> 16));
	wr_be16(body + 12U, (uint16_t)(rb.data_vme & 0xffffU));

	return tc2000_exos_post_reply(d, rb.mb_id, EXOS_CMD_RECEIVE, 0,
	    body, sizeof(body));
}

size_t dev_tc2000_exos_last_tx(const struct tc2000_data *d, uint8_t *buf,
	size_t buf_len)
{
	if (d == NULL || d->ex.last_tx_len == 0)
		return 0;
	if (buf != NULL && buf_len > 0) {
		size_t n = d->ex.last_tx_len < buf_len
		    ? d->ex.last_tx_len : buf_len;
		memcpy(buf, d->ex.last_tx, n);
	}
	return d->ex.last_tx_len;
}

static void tc2000_exos_poll(struct tc2000_data *d)
{
	struct tc2000_exos *ex = &d->ex;
	int count = 0;

	if (!ex->enabled || !ex->configured || ex->nic.net == NULL)
		return;

	net_ethernet_rx_avail(ex->nic.net, &ex->nic);
	while (count < 8 && ex->rx_head != ex->rx_tail &&
	    tc2000_exos_x2h_ready(d)) {
		unsigned char *pkt = NULL;
		int pkt_len = 0;

		if (!net_ethernet_rx(ex->nic.net, &ex->nic, &pkt, &pkt_len))
			break;
		if (pkt != NULL) {
			if (pkt_len >= 14)
				dev_tc2000_exos_deliver_rx(d, pkt,
				    (size_t)pkt_len);
			free(pkt);
		}
		count++;
	}
}

int dev_tc2000_exos_access(struct tc2000_data *d, struct cpu *cpu,
	uint32_t off, uint8_t *data, size_t len, int writeflag)
{
	struct tc2000_exos *ex;
	uint8_t val = 0;
	(void)cpu;

	if (d == NULL || off + len > TC2000_EXOS_VME_SIZE || len == 0)
		return 0;
	ex = &d->ex;

	if (writeflag == MEM_READ) {
		memset(data, 0, len);
		if (off == 3U)
			data[0] = 0x01U;	/*  self-test OK, not busy  */
		else if (off == 5U)
			data[0] = ex->am_reg;
		return 1;
	}

	val = data[0];
	if (off == 1U) {
		tc2000_exos_reset(d);
	} else if (off == 3U) {
		if (ex->in_reset) {
			if (ex->cfg_idx < 8U)
				ex->cfg_bytes[ex->cfg_idx++] = val;
			if (ex->cfg_idx == 8U)
				tc2000_exos_config(d);
		} else if (ex->configured) {
			tc2000_exos_process_h2x(d);
		}
	} else if (off == 5U) {
		ex->am_reg = val;
	}
	return 1;
}


/*****************************************************************************
 *  b2vme VMEbus Master Mapper window (0x40000000..0x403fffff)
 */

DEVICE_ACCESS(tc2000_vme_master)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	uint32_t slot = (uint32_t)(relative_addr >> 13);
	uint32_t pg_off = (uint32_t)(relative_addr & 0x1fffU);
	uint32_t entry, am, vme_addr;
	(void)mem;

	if (slot >= 512U)
		return 0;

	entry = d->nodes[0].vme_master_map[slot];
	am = (entry >> 19) & 0x3fU;

	/*  Slot 0 with AM=0 is the VMEbus IACK cycle window (mapped at VA
	    0xfcf80000 by BATC 5): read of (level * 2) returns 8-bit vector.  */
	if (slot == 0 && am == 0) {
		if (writeflag == MEM_READ) {
			uint32_t lvl = (pg_off >> 1) & 7U;
			uint8_t vec = dev_tc2000_vme_iack(d, lvl);
			memory_writemax64(cpu, data, len, vec);
		}
		return 1;
	}

	vme_addr = ((entry & 0x7ffffU) << 13) | pg_off;

	/*  VME A16 (Short I/O, AM 0x2d supervisor / 0x29 non-privileged):  */
	if (am == 0x2dU || am == 0x29U) {
		uint32_t a16 = vme_addr & 0xffffU;
		if (a16 >= TC2000_SHA_VME_BASE &&
		    a16 + len <= TC2000_SHA_VME_BASE + TC2000_SHA_SRAM_SIZE) {
			return dev_tc2000_sha_access(d, cpu,
			    a16 - TC2000_SHA_VME_BASE, data, len, writeflag);
		}
	}

	/*  VME A24 (Standard I/O, AM 0x3d supervisor / 0x39 non-privileged):  */
	if ((am == 0x3dU || am == 0x39U) && d->ex.enabled) {
		uint32_t a24 = vme_addr & 0xffffffU;
		if (a24 >= TC2000_EXOS_VME_BASE &&
		    a24 + len <= TC2000_EXOS_VME_BASE + TC2000_EXOS_VME_SIZE) {
			return dev_tc2000_exos_access(d, cpu,
			    a24 - TC2000_EXOS_VME_BASE, data, len, writeflag);
		}
	}

	/*  No VME device at this address -> bus error for _peek() probes:  */
	return 0;
}


DEVICE_ACCESS(tc2000_node_io)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	struct tc2000_node *node = tc2000_calling_node(d, cpu);
	uint32_t off = (uint32_t)relative_addr;
	uint64_t idata = 0, odata = 0;
	(void)mem;

	/*  0xe0720000..0xe0721fff: VME Slave Mapper RAM (2048 x 32-bit BE)  */
	if (off >= TC2000_SMRAM_OFFSET &&
	    off + len <= TC2000_SMRAM_OFFSET + TC2000_SMRAM_ENTRIES * 4U) {
		uint32_t idx = (off - TC2000_SMRAM_OFFSET) >> 2;
		if (writeflag == MEM_WRITE) {
			node->vme_slave_map[idx] =
			    (uint32_t)memory_readmax64(cpu, data, len);
		} else {
			memory_writemax64(cpu, data, len,
			    node->vme_slave_map[idx]);
		}
		return 1;
	}

	/*  0xe0790000..0xe0790fff: zeroed segment table for Code CMMU SAPR  */
	if (off >= TC2000_SEGTAB_OFFSET &&
	    off + len <= TC2000_SEGTAB_OFFSET + sizeof(node->zero_segtable)) {
		uint32_t soff = off - TC2000_SEGTAB_OFFSET;
		if (writeflag == MEM_WRITE)
			memcpy(node->zero_segtable + soff, data, len);
		else
			memcpy(data, node->zero_segtable + soff, len);
		return 1;
	}

	/*  0xe07e8018..0xe07e801b: 32-bit 1 MHz hardware microsecond counter
	    with writable upper 16 bits (used by _initrtclock / _synchrtclock):  */
	if (off >= 0xe8018U && off + len <= 0xe801cU) {
		uint32_t shared_us = tc2000_shared_us(d, cpu);
		if (writeflag == MEM_READ) {
			uint8_t tmp[4];
			wr_be32(tmp, shared_us + node->rtc_hi_bias);
			memcpy(data, tmp + (off - 0xe8018U), len);
		} else if (off == 0xe8018U && len == 2U) {
			uint32_t hi = (uint32_t)rd_be16(data) << 16;
			node->rtc_hi_bias = hi - (shared_us & 0xffff0000U);
		} else if (off == 0xe8018U && len == 4U) {
			uint32_t val = rd_be32(data);
			node->rtc_hi_bias = (val & 0xffff0000U) -
			    (shared_us & 0xffff0000U);
		}
		return 1;
	}

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (off >= 0x40000U && off < 0x40040U) {
		size_t idx = (off - 0x40000U) >> 2;
		if (writeflag == MEM_WRITE)
			node->b2vme_74[idx] = (uint32_t)idata;
		else
			odata = node->b2vme_74[idx];
	} else if (off >= 0x60000U && off < 0x60040U) {
		size_t idx = (off - 0x60000U) >> 2;
		if (writeflag == MEM_WRITE)
			node->b2vme_76[idx] = (uint32_t)idata;
		else
			odata = node->b2vme_76[idx];
	} else if (off >= 0x80000U && off < 0x80040U) {
		size_t idx = (off - 0x80000U) >> 2;
		if (off == 0x80018U && writeflag == MEM_READ) {
			/*  Interrupt status register:
			 *    bit 0 + bits 3:1 : highest enabled VME IRQ level
			 *    bit 5 (0x20)     : Host/Soft Interrupt (HI)
			 *    bit 6 (0x40)     : 100 Hz DUART/RTC hardclock  */
			uint32_t vme_lvl;
			machine_io_lock(d->machine);
			vme_lvl = (node->idx == 0)
			    ? tc2000_highest_vme_irq(d) : 0U;
			odata = node->b2vme_78[idx];
			if (vme_lvl != 0)
				odata |= 0x01U | (vme_lvl << 1);
			if (node->hi_pending &&
			    (node->b2vme_78[5] & 0x01U) != 0) {
				odata |= 0x20U;
				node->hi_pending = 0;
			}
			if (node->clock_pending &&
			    (node->clock_irq_en & 0x01U) != 0) {
				odata |= 0x40U;
				node->clock_pending = 0;
			}
			tc2000_update_irq(d, node);
			machine_io_unlock(d->machine);
		} else if (writeflag == MEM_WRITE) {
			if (off == 0x80004U) {
				/*  TC2000 hardware atomic switch-lock bit
				    (0xe0780004 bit 10 = 0x400), used by BBN nX
				    _virt_Atomic_* when _node_use_augmentations
				    is set to bracket atomic RMW sequences.  */
				int want_lock = (idata & 0x400U) != 0;
				if (want_lock && !node->atomic_bus_locked) {
					if (d->machine != NULL &&
					    __atomic_load_n(
					    &d->machine->mt_active,
					    __ATOMIC_RELAXED)) {
						while (__atomic_test_and_set(
						    &d->atomic_bus_lock,
						    __ATOMIC_ACQUIRE)) {
							while (__atomic_load_n(
							    &d->atomic_bus_lock,
							    __ATOMIC_RELAXED))
								;
						}
						/*  Ensure this CPU completes
						    the ~6-instr RMW and unlocks
						    before the round barrier: */
						if (cpu != NULL &&
						    cpu->dyntrans_chunk <
						    cpu->n_translated_instrs +
						    256)
							cpu->dyntrans_chunk =
							    cpu->n_translated_instrs +
							    256;
						node->atomic_bus_locked = 2;
					} else {
						node->atomic_bus_locked = 1;
					}
				} else if (!want_lock &&
				    node->atomic_bus_locked) {
					int was = node->atomic_bus_locked;
					node->atomic_bus_locked = 0;
					if (was == 2)
						__atomic_clear(
						    &d->atomic_bus_lock,
						    __ATOMIC_RELEASE);
				}
				node->b2vme_78[idx] = (uint32_t)idata;
			} else if (off == 0x80014U) {
				machine_io_lock(d->machine);
				node->b2vme_78[idx] = (uint32_t)idata;
				tc2000_update_irq(d, node);
				machine_io_unlock(d->machine);
			} else {
				node->b2vme_78[idx] = (uint32_t)idata;
			}
		} else {
			odata = node->b2vme_78[idx];
		}
	} else if (off == 0xe0000U) {
		if (writeflag == MEM_WRITE) {
			machine_io_lock(d->machine);
			node->clock_irq_en = (uint32_t)idata;
			tc2000_update_irq(d, node);
			machine_io_unlock(d->machine);
		} else {
			odata = node->clock_irq_en;
		}
	} else if (off == 0xe0004U) {
		if (writeflag == MEM_WRITE) {
			machine_io_lock(d->machine);
			node->clock_cmp = (uint32_t)idata;
			node->clock_armed = 1;
			node->clock_pending = 0;
			tc2000_update_irq(d, node);
			machine_io_unlock(d->machine);
		} else {
			odata = node->clock_cmp;
		}
	} else if (off >= 0xe8000U && off < 0xe8040U) {
		size_t idx = (off - 0xe8000U) >> 2;
		if (writeflag == MEM_WRITE)
			node->b2vme_e8[idx] = (uint32_t)idata;
		else
			odata = node->b2vme_e8[idx];
	} else if (off == 0xea00cU) {
		/*  CMRAM / Interleaver address register:  */
		if (writeflag == MEM_WRITE)
			node->cmram_addr = (uint32_t)idata;
		else
			odata = node->cmram_addr;
	} else if (off == 0xeb000U) {
		/*  CMRAM / Interleaver data register:  */
		if (writeflag == MEM_WRITE)
			node->cmram_data = (uint32_t)idata;
		else
			odata = node->cmram_data;
	} else if (off == 0xea010U) {
		/*  Read triggers CMRAM write:  */
		if (writeflag == MEM_READ) {
			node->cmram[tc2000_cmram_index(node->cmram_addr)] =
			    node->cmram_data;
			odata = 0;
		}
	} else if (off == 0xea030U) {
		/*  Read triggers CMRAM read into data register:  */
		if (writeflag == MEM_READ) {
			node->cmram_data = node->cmram[
			    tc2000_cmram_index(node->cmram_addr)];
			odata = node->cmram_data;
		}
	} else if (off == 0xea008U) {
		/*  Read triggers VME master mapper RAM write:  */
		if (writeflag == MEM_READ) {
			machine_io_lock(d->machine);
			node->vme_master_map[(node->cmram_addr >> 13) & 0x3ffU]
			    = node->cmram_data;
			machine_io_unlock(d->machine);
			odata = 0;
		}
	} else if (off == 0xea028U) {
		/*  Read triggers VME master mapper RAM read:  */
		if (writeflag == MEM_READ) {
			machine_io_lock(d->machine);
			node->cmram_data = node->vme_master_map[
			    (node->cmram_addr >> 13) & 0x3ffU];
			machine_io_unlock(d->machine);
			odata = node->cmram_data;
		}
	} else if (off == 0xea000U) {
		/*  Read triggers Interleaver pool RAM write:  */
		if (writeflag == MEM_READ) {
			node->interleaver[
			    tc2000_interleaver_index(node->cmram_addr)] =
			    node->cmram_data;
			odata = 0;
		}
	} else if (off == 0xea020U) {
		/*  Read triggers Interleaver pool RAM read:  */
		if (writeflag == MEM_READ) {
			node->cmram_data = node->interleaver[
			    tc2000_interleaver_index(node->cmram_addr)];
			odata = node->cmram_data;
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

static void tc2000_tcs_handle_cmd(struct tc2000_data *d,
	struct tc2000_node *node)
{
	uint8_t *ram = node->ram;
	uint8_t cmd = ram[TC2000_TCS_OFFSET];
	uint32_t to_off = rd_be32(ram + TC2000_TCS_ARGS_TO) &
	    TC2000_OFFSET_MASK;
	uint32_t from_off = rd_be32(ram + TC2000_TCS_ARGS_FROM) &
	    TC2000_OFFSET_MASK;
	uint8_t status = TCS_STAT_DONE;

	if (to_off + 64U > node->ram_bytes ||
	    from_off + 64U > node->ram_bytes) {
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

	case TCS_CMD_SET_COMP_OP: {
		uint8_t subcmd = ram[to_off];
		if (subcmd == TCS_SUBCMD_COMP_STATE) {
			uint16_t tcs_node = rd_be16(ram + to_off + 2U);
			uint32_t pnode = tcs_node & TC2000_PNODE_MASK;
			if (pnode >= 1U && pnode <= d->ncpus)
				d->nodes[pnode - 1U].tcs_comp_state =
				    ram[to_off + 4U];
		}
		break;
	}

	case TCS_CMD_COMP_OP: {
		uint8_t subcmd = ram[to_off];
		if (subcmd == TCS_SUBCMD_COMP_STATE) {
			uint16_t tcs_node = rd_be16(ram + to_off + 2U);
			uint32_t pnode = tcs_node & TC2000_PNODE_MASK;
			if (pnode >= 1U && pnode <= d->ncpus) {
				ram[from_off + 4U] =
				    d->nodes[pnode - 1U].tcs_comp_state;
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

	case TCS_CMD_WARM_BOOT:
	case TCS_CMD_COLD_BOOT:
		break;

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
	/*  Wake interrupt-driven TCS callers (_tcs_int_wait / _tcs_intr):  */
	node->hi_pending = 1;
	tc2000_update_irq(d, node);
}

void dev_tc2000_tcs_poll(struct tc2000_data *d)
{
	uint8_t *ram;
	uint8_t head, tail;

	if (d == NULL || d->nodes == NULL || d->nodes[0].ram == NULL)
		return;
	ram = d->nodes[0].ram;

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
		int rx_added = 0;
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
			rx_added = 1;
		}
		ram[TC2000_TCS_RX_TAIL] = tail;
		if (rx_added) {
			d->nodes[0].hi_pending = 1;
			tc2000_update_irq(d, &d->nodes[0]);
		}
	}

	/*  Process pending TCS mailbox commands and HI doorbells on all nodes:  */
	for (uint32_t n = 0; n < d->ncpus; n++) {
		uint8_t *nram = d->nodes[n].ram;
		if (nram == NULL)
			continue;
		if (nram[TC2000_TCS_OFFSET] != 0)
			tc2000_tcs_handle_cmd(d, &d->nodes[n]);
		if (rd_be32(nram + TC2000_HI_DOORBELL_OFFSET) != 0) {
			wr_be32(nram + TC2000_HI_DOORBELL_OFFSET, 0);
			d->nodes[n].hi_pending = 1;
			tc2000_update_irq(d, &d->nodes[n]);
		}
	}
}

DEVICE_TICK(tc2000)
{
	struct tc2000_data *d = (struct tc2000_data *)extra;
	uint32_t n;

	dev_tc2000_tcs_poll(d);
	tc2000_exos_poll(d);

	/*  Check 100 Hz virtual-time hardware clock comparator on every node:  */
	for (n = 0; n < d->ncpus; n++) {
		struct tc2000_node *node = &d->nodes[n];
		if (node->clock_armed) {
			uint32_t now = tc2000_node_clock_us(d, node, cpu);
			if ((int32_t)(now - node->clock_cmp) >= 0) {
				node->clock_armed = 0;
				node->clock_pending = 1;
				tc2000_update_irq(d, node);
			}
		}
	}
}


/*****************************************************************************
 *  Initial MC88200 page tables, TCS node table, bootinfo, and a.out loader
 */

static void tc2000_write_pt_range(uint8_t *ram, uint32_t segtab_off,
	uint32_t pt_off, uint32_t pt_pa, uint32_t va_base, uint32_t pa_base,
	uint32_t n_pages, uint32_t pte_flags)
{
	uint32_t seg_idx = va_base >> 22;
	uint32_t pg_idx = (va_base >> 12) & 0x3ffU;
	uint32_t i;

	wr_be32(ram + segtab_off + seg_idx * 4U,
	    (pt_pa & 0xfffff000U) | SG_V);
	for (i = 0; i < n_pages && pg_idx + i < 1024U; i++) {
		uint32_t pa = (pa_base + i * TC2000_HW_PAGE_SIZE) &
		    0xfffff000U;
		wr_be32(ram + pt_off + (pg_idx + i) * 4U,
		    pa | PG_V | PG_U | PG_M | pte_flags);
	}
}

static void tc2000_init_tcs_table(struct tc2000_data *d)
{
	uint32_t n, i;

	/*  Empty slots in the 512-byte node table at 0x191c..0x1b1b MUST be
	 *  0xff (signed < 0 = absent); active nodes are 1-based (pnode = 1..N)
	 *  because pnode 0 is reserved by hardware for "local / self node".
	 *  Populate every node's local TCS area so slave nodes see a valid
	 *  node table and their own pnode ID (e.g. when running totalview).  */
	for (n = 0; n < d->ncpus; n++) {
		uint8_t *ram = d->nodes[n].ram;
		if (ram == NULL)
			continue;
		memset(ram + TC2000_TCS_OFFSET, 0, 0x800U);
		memset(ram + TC2000_TCS_NODE_TABLE, 0xff, 512U);
		wr_be16(ram + TC2000_TCS_MY_NODE, (uint16_t)d->nodes[n].pnode);
		for (i = 0; i < d->ncpus; i++)
			ram[TC2000_TCS_NODE_TABLE + d->nodes[i].pnode] =
			    d->nodes[i].sig;
	}
}

static void tc2000_setup_boot_env(struct tc2000_data *d, uint32_t data_pa,
	uint32_t entry_va)
{
	uint8_t *ram = d->nodes[0].ram;
	struct machine *m = d->machine;
	uint32_t master_pnode = d->nodes[0].pnode;
	uint32_t segtab_off = TC2000_INIT_PT_PHYS;
	uint32_t pt_text_off = segtab_off + 0x1000U;
	uint32_t pt_data_off = segtab_off + 0x2000U;
	uint32_t pt_local_off = segtab_off + 0x3000U;
	uint32_t pt_io_off = segtab_off + 0x4000U;
	uint32_t segtab_pa = tc2000_memoffset_to_paddr(master_pnode,
	    segtab_off, 0);
	uint32_t boothowto = 0;

	/*  Clear synthetic page tables (20 KB at 0x003e0000 in Master RAM):  */
	memset(ram + segtab_off, 0, 0x5000U);

	/*  0xc0000000..0xc03fffff -> 0x00000000..0x003fffff (local-self text): */
	tc2000_write_pt_range(ram, segtab_off, pt_text_off,
	    tc2000_memoffset_to_paddr(master_pnode, pt_text_off, 0),
	    0xc0000000U, 0x00000000U, 1024U, 0);

	/*  0xc1000000..0xc13fffff -> Master pnode shared kernel data+BSS:  */
	tc2000_write_pt_range(ram, segtab_off, pt_data_off,
	    tc2000_memoffset_to_paddr(master_pnode, pt_data_off, 0),
	    0xc1000000U, tc2000_memoffset_to_paddr(master_pnode, data_pa, 0),
	    1024U, 0);

	/*  0xfe000000..0xfe3fffff -> Master pnode local RAM (TCS/bootinfo):  */
	tc2000_write_pt_range(ram, segtab_off, pt_local_off,
	    tc2000_memoffset_to_paddr(master_pnode, pt_local_off, 0),
	    TC2000_LOCAL_VA, tc2000_memoffset_to_paddr(master_pnode, 0, 0),
	    1024U, CACHE_INH);

	/*  0xe0700000..0xe07fffff -> identity-mapped local hardware I/O:  */
	tc2000_write_pt_range(ram, segtab_off, pt_io_off,
	    tc2000_memoffset_to_paddr(master_pnode, pt_io_off, 0),
	    TC2000_NODE_IO_BASE, TC2000_NODE_IO_BASE, 256U, CACHE_INH);

	tc2000_init_tcs_table(d);

	/*  Populate bootinfo block (0x0000e000, VA 0xfe00e000):  */
	memset(ram + TC2000_BOOTINFO_OFFSET, 0, 0x100U);
	ram[TC2000_BOOTINFO_OFFSET + 4U] = 7;	/*  major 7 = sd SCSI disk  */
	ram[TC2000_BOOTINFO_OFFSET + 5U] = 0;	/*  controller 0  */
	ram[TC2000_BOOTINFO_OFFSET + 6U] = 0;	/*  unit 0  */
	ram[TC2000_BOOTINFO_OFFSET + 7U] = 0;	/*  partition a  */
	if (m != NULL && m->bootarg != NULL && strstr(m->bootarg, "-s") != NULL)
		boothowto |= 0x02U;		/*  RB_SINGLE  */
	wr_be32(ram + TC2000_BOOTINFO_OFFSET + 8U, boothowto);

	/*  Configure Master CPU (CPU 0) for virtual entry; keep slaves halted
	    until the master starts them via _uboot_request (0x1704):  */
	if (m != NULL && m->ncpus > 0) {
		struct cpu *cpu = m->cpus[0];
		struct m8820x_cmmu *icmmu = cpu->cd.m88k.cmmu[0];
		struct m8820x_cmmu *dcmmu = cpu->cd.m88k.cmmu[1];
		uint32_t apr = (segtab_pa & 0xfffff000U) | APR_V;
		int ci;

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
		cpu->running = true;
		if (cpu->invalidate_translation_caches != NULL)
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);

		for (ci = 1; ci < m->ncpus; ci++)
			m->cpus[ci]->running = false;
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

	if (d == NULL || d->nodes == NULL || d->nodes[0].ram == NULL ||
	    buf == NULL || len < 32U)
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

	ram = d->nodes[0].ram;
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
	if (fseek(f, 0, SEEK_SET) != 0 || fsize < 32) {
		fclose(f);
		return 0;
	}

	/*  On multi-partition disk images (>64 MB), /vmunix lives in root
	    partition 'a' at the start of the image; read at most 64 MB.  */
	size_t read_len = (size_t)fsize;
	if (read_len > 64U * 1024U * 1024U)
		read_len = 64U * 1024U * 1024U;

	CHECK_ALLOCATION(buf = (uint8_t *)malloc(read_len));
	if (fread(buf, 1, read_len, f) != read_len) {
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);

	if (tc2000_is_ufs1_image(buf, read_len)) {
		const char *kname = "vmunix";
		if (machine->boot_kernel_filename != NULL &&
		    machine->boot_kernel_filename[0] != '\0' &&
		    tc2000_ufs1_extract_file(buf, read_len,
		    machine->boot_kernel_filename, &kernel_buf, &kernel_len)) {
			kname = machine->boot_kernel_filename;
		} else if (!tc2000_ufs1_extract_file(buf, read_len,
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
	} else if ((size_t)fsize == read_len) {
		ok = dev_tc2000_load_aout(d, buf, read_len, entrypointp);
	}

	free(buf);
	return ok;
}


/*****************************************************************************
 *  Node RAM sizing & CMMU initialization
 */

uint8_t *dev_tc2000_node_ram(struct tc2000_data *d, uint32_t node_idx)
{
	if (d == NULL || d->nodes == NULL || node_idx >= d->ncpus)
		return NULL;
	return d->nodes[node_idx].ram;
}

size_t dev_tc2000_node_ram_size(const struct tc2000_data *d)
{
	return d != NULL ? d->node_ram_bytes : 0;
}

static uint32_t tc2000_normalize_ram_mb(uint32_t ram_mb)
{
	/*
	 *  BBN nX #191 _tcs_parse_node only has working VMEbus-capable board
	 *  signatures for 4 MB ('B') and 16 MB ('C'). Signature 'D' (intended
	 *  for 8 MB) omits a break in _tcs_parse_node (falling through to
	 *  16 MB) and reports no VMEbus ("panic: configure: master has no
	 *  vmebus"), so requests > 4 MB (including -M 8) round up to 16 MB.
	 */
	if (ram_mb <= 4U)
		return 4U;
	return 16U;
}

static uint8_t tc2000_ram_mb_to_sig(uint32_t ram_mb)
{
	/*
	 *  TCS EEPROM board signature bytes parsed by nX _tcs_parse_node:
	 *    'B' =  4 MB (VME 0x40000000, 16 MHz, 1 Code CMMU, CMRAM)
	 *    'C' = 16 MB (VME 0x40000000, 16 MHz, 1 Code CMMU, CMRAM)
	 */
	if (ram_mb <= 4U)
		return 'B';
	return 'C';
}

struct tc2000_data *dev_tc2000_create_standalone(uint32_t ram_mb,
	uint32_t ncpus)
{
	struct tc2000_data *d;
	uint32_t norm_mb, n;

	CHECK_ALLOCATION(d = (struct tc2000_data *)calloc(1, sizeof(*d)));
	d->console_handle = -1;
	d->ncpus = (ncpus > 0 && ncpus < TC2000_MAX_NODES) ? ncpus : 1U;
	norm_mb = tc2000_normalize_ram_mb(ram_mb);
	d->node_ram_bytes = (size_t)norm_mb * 1024U * 1024U;
	d->node_sig = tc2000_ram_mb_to_sig(norm_mb);

	CHECK_ALLOCATION(d->nodes = (struct tc2000_node *)
	    calloc(d->ncpus, sizeof(struct tc2000_node)));
	for (n = 0; n < d->ncpus; n++) {
		d->nodes[n].idx = n;
		d->nodes[n].pnode = n + 1U;
		d->nodes[n].tcs_comp_state = 1U;
		d->nodes[n].ram_bytes = d->node_ram_bytes;
		d->nodes[n].sig = d->node_sig;
		CHECK_ALLOCATION(d->nodes[n].ram =
		    (uint8_t *)calloc(1, d->nodes[n].ram_bytes));
	}

	tc2000_init_tcs_table(d);
	tc2000_sha_reset(d);
	tc2000_exos_init(d, 1);
	return d;
}

void dev_tc2000_free_standalone(struct tc2000_data *d)
{
	uint32_t n;

	if (d == NULL)
		return;
	if (d->nodes != NULL) {
		for (n = 0; n < d->ncpus; n++) {
			free(d->nodes[n].ram);
			free(d->nodes[n].icmmu);
			free(d->nodes[n].dcmmu);
		}
		free(d->nodes);
	}
	free(d);
}

struct tc2000_data *dev_tc2000_init(struct machine *machine)
{
	struct tc2000_data *d;
	uint32_t ram_mb, n, b, nbanks;
	char tmpstr[128];

	CHECK_ALLOCATION(d = (struct tc2000_data *)calloc(1, sizeof(*d)));
	d->machine = machine;
	d->console_handle = console_start_slave(machine, "tc2000_tcs", 1);
	machine->main_console_handle = (size_t)d->console_handle;
	d->ncpus = (machine->ncpus > 0 &&
	    (uint32_t)machine->ncpus < TC2000_MAX_NODES)
	    ? (uint32_t)machine->ncpus : 1U;

	ram_mb = tc2000_normalize_ram_mb(machine->physical_ram_in_mb);
	d->node_ram_bytes = (size_t)ram_mb * 1024U * 1024U;
	d->node_sig = tc2000_ram_mb_to_sig(ram_mb);
	nbanks = (uint32_t)((d->node_ram_bytes + TC2000_BANK_SIZE - 1U) /
	    TC2000_BANK_SIZE);
	CHECK_ALLOCATION(d->nodes = (struct tc2000_node *)
	    calloc(d->ncpus, sizeof(struct tc2000_node)));

	/*  Local-self RAM window (pnode == 0, switch and bypass):
	    always routes to the calling CPU's own node RAM.  */
	for (b = 0; b < nbanks && b < 2U; b++) {
		size_t off = (size_t)b * TC2000_BANK_SIZE;
		size_t bsz = d->node_ram_bytes - off;
		uint32_t switch_pa = tc2000_memoffset_to_paddr(
		    0, (uint32_t)off, 0);
		uint32_t bypass_pa = tc2000_memoffset_to_paddr(
		    0, (uint32_t)off, 1);

		if (bsz > TC2000_BANK_SIZE)
			bsz = TC2000_BANK_SIZE;

		d->self_views[b].d = d;
		d->self_views[b].bank = b;
		d->self_views[b].size = bsz;

		snprintf(tmpstr, sizeof(tmpstr), "tc2000_self_b%u", b);
		memory_device_register(machine->memory, tmpstr,
		    switch_pa, bsz, dev_tc2000_self_ram_access,
		    &d->self_views[b],
		    DM_READS_HAVE_NO_SIDE_EFFECTS | DM_THREAD_SAFE, NULL);

		snprintf(tmpstr, sizeof(tmpstr), "tc2000_self_b%u_bypass", b);
		memory_device_register(machine->memory, tmpstr,
		    bypass_pa, bsz, dev_tc2000_self_ram_access,
		    &d->self_views[b],
		    DM_READS_HAVE_NO_SIDE_EFFECTS | DM_THREAD_SAFE, NULL);
		memory_device_set_ram_ptr(machine->memory, &d->self_views[b],
		    tc2000_self_ram_ptr);
	}

	/*  Allocate & register per-node NUMA RAM, CMMUs, IRQs & remote SMRAM: */
	for (n = 0; n < d->ncpus; n++) {
		struct tc2000_node *node = &d->nodes[n];
		struct m8820x_cmmu *icmmu, *dcmmu;
		size_t rem;
		size_t off = 0;
		uint32_t smram_pa;

		node->idx = n;
		node->pnode = n + 1U;
		node->tcs_comp_state = 1U;
		node->ram_bytes = d->node_ram_bytes;
		node->sig = d->node_sig;
		rem = node->ram_bytes;
		CHECK_ALLOCATION(node->ram =
		    (uint8_t *)calloc(1, node->ram_bytes));

		if ((int)n < machine->ncpus && machine->cpus[n] != NULL) {
			snprintf(tmpstr, sizeof(tmpstr), "%s",
			    machine->cpus[n]->path);
			INTERRUPT_CONNECT(tmpstr, node->cpu_irq);
			machine->cpus[n]->cd.m88k.immediate_irq = true;
		}

		for (b = 0; rem > 0 && b < 2U; b++) {
			size_t bsz = rem > TC2000_BANK_SIZE
			    ? TC2000_BANK_SIZE : rem;
			uint32_t switch_pa = tc2000_memoffset_to_paddr(
			    node->pnode, (uint32_t)off, 0);
			uint32_t bypass_pa = tc2000_memoffset_to_paddr(
			    node->pnode, (uint32_t)off, 1);

			if (b == 0) {
				/*  Low 16 KB (0x0000..0x3fff): intercepts
				    uboot (0x1704) & Host IRQ (0x2000):  */
				struct tc2000_node_view *nv =
				    &d->node_views[d->n_node_views++];
				struct tc2000_bank_view *v =
				    &d->bank_views[d->n_bank_views++];

				nv->d = d;
				nv->node_idx = n;
				nv->bank = 0;
				nv->size = 0x4000U;
				snprintf(tmpstr, sizeof(tmpstr),
				    "tc2000_ram_p%u_b0_lo", node->pnode);
				memory_device_register(machine->memory, tmpstr,
				    switch_pa, 0x4000U,
				    dev_tc2000_node_ram_db_access, nv,
				    DM_READS_HAVE_NO_SIDE_EFFECTS |
				    DM_THREAD_SAFE, NULL);
				memory_device_set_ram_ptr(machine->memory, nv,
				    tc2000_node_ram_db_ptr);

				v->d = d;
				v->node_idx = n;
				v->base_off = 0x4000U;
				v->ptr = node->ram + 0x4000U;
				v->size = bsz - 0x4000U;
				snprintf(tmpstr, sizeof(tmpstr),
				    "tc2000_ram_p%u_b0_hi", node->pnode);
				memory_device_register(machine->memory, tmpstr,
				    switch_pa + 0x4000U, bsz - 0x4000U,
				    dev_tc2000_ram_access, v,
				    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
				    DM_READS_HAVE_NO_SIDE_EFFECTS |
				    DM_THREAD_SAFE, v->ptr);

				/*  Bypass alias of Bank 0:  */
				nv = &d->node_views[d->n_node_views++];
				nv->d = d;
				nv->node_idx = n;
				nv->bank = 0;
				nv->size = bsz;
				snprintf(tmpstr, sizeof(tmpstr),
				    "tc2000_ram_p%u_b0_bypass", node->pnode);
				memory_device_register(machine->memory, tmpstr,
				    bypass_pa, bsz,
				    dev_tc2000_node_ram_db_access, nv,
				    DM_READS_HAVE_NO_SIDE_EFFECTS |
				    DM_THREAD_SAFE, NULL);
				memory_device_set_ram_ptr(machine->memory, nv,
				    tc2000_node_ram_db_ptr);
			} else {
				struct tc2000_bank_view *v =
				    &d->bank_views[d->n_bank_views++];
				v->d = d;
				v->node_idx = n;
				v->base_off = off;
				v->ptr = node->ram + off;
				v->size = bsz;

				snprintf(tmpstr, sizeof(tmpstr),
				    "tc2000_ram_p%u_b%u", node->pnode, b);
				memory_device_register(machine->memory, tmpstr,
				    switch_pa, bsz, dev_tc2000_ram_access, v,
				    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
				    DM_READS_HAVE_NO_SIDE_EFFECTS |
				    DM_THREAD_SAFE, v->ptr);

				snprintf(tmpstr, sizeof(tmpstr),
				    "tc2000_ram_p%u_b%u_bypass",
				    node->pnode, b);
				memory_device_register(machine->memory, tmpstr,
				    bypass_pa, bsz, dev_tc2000_ram_access, v,
				    DM_READS_HAVE_NO_SIDE_EFFECTS |
				    DM_THREAD_SAFE, NULL);
				memory_device_set_ram_ptr(machine->memory, v,
				    tc2000_bank_ram_ptr);
			}

			off += bsz;
			rem -= bsz;
		}

		/*  Per-node MC88200 Code CMMU #1 & Data CMMU:  */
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

		node->icmmu = dev_m8820x_create((int)n, 0);
		node->dcmmu = dev_m8820x_create((int)n, 1);
		node->cmmu2_reg[CMMU_IDR] = 0;
		node->cmmu2_batc[8] = BATC8;
		node->cmmu2_batc[9] = BATC9;

		/*  Per-node remote SMRAM window ((pnode << 23) | 0xe0720000): */
		smram_pa = (node->pnode << TC2000_PNODE_SHIFT) |
		    (TC2000_NODE_IO_BASE + TC2000_SMRAM_OFFSET);
		if ((smram_pa & 0xfff00000U) == 0xfff00000U)
			smram_pa &= ~TC2000_BYPASS_BIT;
		{
			struct tc2000_node_view *nv =
			    &d->node_views[d->n_node_views++];
			nv->d = d;
			nv->node_idx = n;
			nv->bank = 0;
			nv->size = TC2000_SMRAM_ENTRIES * 4U;
			snprintf(tmpstr, sizeof(tmpstr),
			    "tc2000_smram_p%u", node->pnode);
			memory_device_register(machine->memory, tmpstr,
			    smram_pa, TC2000_SMRAM_ENTRIES * 4U,
			    dev_tc2000_remote_smram_access, nv,
			    DM_DEFAULT, NULL);
		}
	}

	/*  Per-CPU CMMU windows at local board physical addresses:  */
	memory_device_register(machine->memory, "tc2000_icmmu",
	    TC2000_CMMU_CODE1_ADDR, M8820X_LENGTH,
	    dev_tc2000_icmmu_access, d, DM_THREAD_SAFE, NULL);
	memory_device_register(machine->memory, "tc2000_dcmmu",
	    TC2000_CMMU_DATA_ADDR, M8820X_LENGTH,
	    dev_tc2000_dcmmu_access, d, DM_THREAD_SAFE, NULL);
	memory_device_register(machine->memory, "tc2000_cmmu2",
	    TC2000_CMMU_CODE2_ADDR, M8820X_LENGTH,
	    dev_tc2000_cmmu2_access, d, DM_THREAD_SAFE, NULL);

	/*  Empty CMMU slots in 0xfff00000..0xffffffff return 0 (no bus error):  */
	memory_device_register(machine->memory, "tc2000_cmmu_bus_lo",
	    0xfff00000ULL, TC2000_CMMU_CODE2_ADDR - 0xfff00000U,
	    dev_tc2000_empty_cmmu_access, d, DM_THREAD_SAFE, NULL);
	memory_device_register(machine->memory, "tc2000_cmmu_bus_hi",
	    TC2000_CMMU_CODE1_ADDR + M8820X_LENGTH,
	    0x100000U - (TC2000_CMMU_CODE1_ADDR + M8820X_LENGTH - 0xfff00000U),
	    dev_tc2000_empty_cmmu_access, d, DM_THREAD_SAFE, NULL);

	/*  CMRAM intercept window at 0x60800000 (8 MB):  */
	memory_device_register(machine->memory, "tc2000_cmram_intercept",
	    TC2000_CMRAM_INTERCEPT_PA, TC2000_BANK_SIZE,
	    dev_tc2000_cmram_intercept_access, d, DM_DEFAULT, NULL);

	/*  b2vme VMEbus Master Mapper windows (local pnode=0 and master
	    pnode=1, both switch and local-bypass bit 31):  */
	memory_device_register(machine->memory, "tc2000_vme_master",
	    TC2000_VME_MASTER_BASE, TC2000_VME_MASTER_SIZE,
	    dev_tc2000_vme_master_access, d, DM_DEFAULT, NULL);
	memory_device_register(machine->memory, "tc2000_vme_master_bypass",
	    TC2000_VME_MASTER_BASE | TC2000_BYPASS_BIT, TC2000_VME_MASTER_SIZE,
	    dev_tc2000_vme_master_access, d, DM_DEFAULT, NULL);
	memory_device_register(machine->memory, "tc2000_vme_master_p1",
	    TC2000_VME_MASTER_BASE | (1U << TC2000_PNODE_SHIFT),
	    TC2000_VME_MASTER_SIZE,
	    dev_tc2000_vme_master_access, d, DM_DEFAULT, NULL);
	memory_device_register(machine->memory, "tc2000_vme_master_p1_bypass",
	    TC2000_VME_MASTER_BASE | (1U << TC2000_PNODE_SHIFT) |
	    TC2000_BYPASS_BIT, TC2000_VME_MASTER_SIZE,
	    dev_tc2000_vme_master_access, d, DM_DEFAULT, NULL);

	/*  Local node hardware registers (0xe0700000..0xe07fffff):  */
	memory_device_register(machine->memory, "tc2000_node_io",
	    TC2000_NODE_IO_BASE, TC2000_NODE_IO_SIZE,
	    dev_tc2000_node_io_access, d, DM_THREAD_SAFE, NULL);

	/*  Initialize Interphase V/SCSI 4210 host adapter, EXOS/302 NIC &
	    TCS node table:  */
	tc2000_sha_reset(d);
	tc2000_exos_init(d, 0);
	tc2000_init_tcs_table(d);

	/*  Poll TCS mailbox, console rings & node timers every 16384 instrs:  */
	machine_add_tickfunction(machine, dev_tc2000_tick, d, 14);

	return d;
}
