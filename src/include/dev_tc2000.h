#ifndef	DEV_TC2000_H
#define	DEV_TC2000_H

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
 *  BBN Butterfly TC2000 (MC88100 / MC88200 NUMA multiprocessor)
 */

#include <stddef.h>
#include <stdint.h>

struct cpu;
struct machine;
struct tc2000_data;

/*  NUMA physical address layout:
 *	bit  31    : local RAM bypass (1 = bypass switch, 0 = switch path)
 *	bits 30:29 : bank (0..3, 8 MB per bank -> up to 32 MB per node)
 *	bits 28:23 : physical node number (0..63)
 *	bits 22:0  : offset within 8 MB bank
 */
#define	TC2000_BYPASS_BIT		0x80000000U
#define	TC2000_BANK_SHIFT		29
#define	TC2000_BANK_MASK		0x3U
#define	TC2000_BANK_SIZE		0x00800000U	/*  8 MB per bank  */
#define	TC2000_PNODE_SHIFT		23
#define	TC2000_PNODE_MASK		0x3fU
#define	TC2000_OFFSET_MASK		0x007fffffU
#define	TC2000_MAX_NODES		64

/*  MC88200 CMMU physical addresses on a TC2000 function card:  */
#define	TC2000_CMMU_CODE2_ADDR		0xfff7d000U
#define	TC2000_CMMU_DATA_ADDR		0xfff7e000U
#define	TC2000_CMMU_CODE1_ADDR		0xfff7f000U

/*  Local node hardware register window:  */
#define	TC2000_NODE_IO_BASE		0xe0700000U
#define	TC2000_NODE_IO_SIZE		0x00100000U
#define	TC2000_SMRAM_OFFSET		0x00020000U	/*  0xe0720000 (8 KB)  */
#define	TC2000_SEGTAB_OFFSET		0x00090000U	/*  0xe0790000 (4 KB)  */

/*  VMEbus master & slave mapper constants:  */
#define	TC2000_VME_MASTER_BASE		0x40000000U
#define	TC2000_VME_MASTER_SIZE		0x00400000U	/*  512 x 8 KB slots  */
#define	TC2000_VME_SLAVE_DMA_BASE	0x00400000U
#define	TC2000_VME_SLAVE_DMA_SIZE	0x00400000U	/*  512 x 8 KB slots  */
#define	TC2000_SMRAM_ENTRIES		2048U

/*  Interphase V/SCSI 4210 (Jaguar / SHA) Short I/O window (VME A16):  */
#define	TC2000_SHA_VME_BASE		0x0800U
#define	TC2000_SHA_SRAM_SIZE		0x0800U		/*  2 KB SRAM  */

/*  Excelan EXOS/302 VMEbus Ethernet controller (VME A24):  */
#define	TC2000_EXOS_VME_BASE		0x00010000U
#define	TC2000_EXOS_VME_SIZE		0x00000010U
#define	TC2000_EXOS_IRQ_LEVEL		5U
#define	TC2000_EXOS_DEFAULT_VEC		0x45U

/*  Node 0 local RAM reserved structures (virtual 0xfe000000 + offset):  */
#define	TC2000_TCS_OFFSET		0x00001800U
#define	TC2000_TCS_TX_HEAD		0x00001802U
#define	TC2000_TCS_TX_TAIL		0x00001803U
#define	TC2000_TCS_STATUS		0x00001805U
#define	TC2000_TCS_RX_HEAD		0x00001806U
#define	TC2000_TCS_RX_TAIL		0x00001807U
#define	TC2000_TCS_ARGS_TO		0x00001810U
#define	TC2000_TCS_ARGS_FROM		0x00001814U
#define	TC2000_TCS_TX_BUF		0x00001818U
#define	TC2000_TCS_RX_BUF		0x00001898U
#define	TC2000_TCS_RING_SIZE		128U
#define	TC2000_TCS_NODE_TABLE		0x0000191cU
#define	TC2000_TCS_MY_NODE		0x00001b2cU
#define	TC2000_UBOOT_CMD_OFFSET		0x00001704U
#define	TC2000_UBOOT_ENTRY_OFFSET	0x00001708U
#define	TC2000_HI_DOORBELL_OFFSET	0x00002000U
#define	TC2000_BOOT_STACK_OFFSET	0x0000d000U
#define	TC2000_BOOTINFO_OFFSET		0x0000e000U
#define	TC2000_INIT_PT_PHYS		0x003e0000U

/*  CMRAM & Interleaver pool sizing:  */
#define	TC2000_CMRAM_ENTRIES		1024U
#define	TC2000_INTERLEAVER_ENTRIES	16384U

/*  Pure NUMA address & filesystem helpers (unit-tested):  */
uint32_t tc2000_memoffset_to_paddr(uint32_t pnode, uint32_t offset, int bypass);
void tc2000_paddr_decode(uint32_t paddr, uint32_t *pnode, uint32_t *offset,
	int *bypass);
uint32_t tc2000_cmram_index(uint32_t addr);
uint32_t tc2000_interleaver_index(uint32_t addr);
int tc2000_is_ufs1_image(const uint8_t *buf, size_t len);
int tc2000_ufs1_extract_file(const uint8_t *img, size_t img_len,
	const char *name, uint8_t **out_buf, size_t *out_len);

/*  Device init & kernel loader:  */
struct tc2000_data *dev_tc2000_init(struct machine *machine);
int dev_tc2000_load_aout(struct tc2000_data *d, const uint8_t *buf, size_t len,
	uint64_t *entrypointp);
int dev_tc2000_load_file(struct machine *machine, const char *filename,
	uint64_t *entrypointp);

/*  Direct state helpers for unit tests:  */
struct tc2000_data *dev_tc2000_create_standalone(uint32_t ram_mb,
	uint32_t ncpus);
void dev_tc2000_free_standalone(struct tc2000_data *d);
uint8_t *dev_tc2000_node_ram(struct tc2000_data *d, uint32_t pnode);
size_t dev_tc2000_node_ram_size(const struct tc2000_data *d);
void dev_tc2000_cmram_write(struct tc2000_data *d, uint32_t addr, uint32_t val);
uint32_t dev_tc2000_cmram_read(struct tc2000_data *d, uint32_t addr);
void dev_tc2000_tcs_poll(struct tc2000_data *d);
int dev_tc2000_vme_dma_rw(struct tc2000_data *d, uint32_t vme_addr,
	uint8_t *buf, size_t len, int writeflag);
void dev_tc2000_smram_write(struct tc2000_data *d, uint32_t idx, uint32_t val);
int dev_tc2000_sha_access(struct tc2000_data *d, struct cpu *cpu,
	uint32_t off, uint8_t *data, size_t len, int writeflag);
int dev_tc2000_exos_access(struct tc2000_data *d, struct cpu *cpu,
	uint32_t off, uint8_t *data, size_t len, int writeflag);
int dev_tc2000_exos_deliver_rx(struct tc2000_data *d, const uint8_t *pkt,
	size_t pkt_len);
size_t dev_tc2000_exos_last_tx(const struct tc2000_data *d, uint8_t *buf,
	size_t buf_len);
uint32_t dev_tc2000_vme_irq_pending(const struct tc2000_data *d);
uint8_t dev_tc2000_vme_iack(struct tc2000_data *d, uint32_t level);
void dev_tc2000_raise_hi(struct tc2000_data *d, uint32_t node_idx);
int dev_tc2000_hi_pending(const struct tc2000_data *d, uint32_t node_idx);
uint32_t dev_tc2000_node_pnode(const struct tc2000_data *d, uint32_t node_idx);

#endif	/*  DEV_TC2000_H  */
