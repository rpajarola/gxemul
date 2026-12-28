/*
 *  Unit test of data in transfers of the 53C94 SCSI controller
 *  (src/devices/dev_asc.c) where the target sends less than the transfer count:
 *  the counter holds the rest, and there is no Terminal Count. A target without
 *  any data goes to the status phase after the command.
 *
 *  The target is a tape (in SIMH format), which tells how long a record is.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "diskimage.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/ncr53c9xreg.h"

#include "unit.h"

#define	ASC		0x20000000ULL
#define	ASC_LIVE	0x21000000ULL	/*  one with live_phase  */
#define	DMA_ADDR	0x40000
#define	DMA_MEM		0x80000
#define	DMA_SIZE	0x20000

#define	TAPE_ID		4
#define	RECORD		100		/*  bytes in the first record  */
#define	RECORD2		50

#define	PHASE_DATA_IN	1
#define	PHASE_STATUS	3
#define	PHASE_MASK	7

#define	GOOD		0x00
#define	CHECK_CONDITION	0x02

extern struct settings *global_settings;

static struct cpu *cpu;
static uint64_t asc;


static void irq_nop(struct interrupt *interrupt)
{
}


static void put(int reg, uint8_t b)
{
	memory_device_dispatch(cpu, cpu->mem, asc + reg * 4, &b, 1, MEM_WRITE);
}

static uint8_t get(int reg)
{
	uint8_t b = 0;

	memory_device_dispatch(cpu, cpu->mem, asc + reg * 4, &b, 1, MEM_READ);
	return b;
}

static void put_mem(uint64_t addr, uint8_t b)
{
	memory_device_dispatch(cpu, cpu->mem, asc + addr, &b, 1, MEM_WRITE);
}

static uint8_t get_mem(uint64_t addr)
{
	uint8_t b = 0;

	memory_device_dispatch(cpu, cpu->mem, asc + addr, &b, 1, MEM_READ);
	return b;
}


/*  Selects the tape and sends it a command. Returns the phase after it.  */
static int command(const uint8_t *cdb)
{
	int i, phase;

	put(NCR_CMD, NCRCMD_FLUSH);
	put(NCR_SELID, TAPE_ID);
	put(NCR_FIFO, 0x80);		/*  identify  */
	for (i = 0; i < 6; i++)
		put(NCR_FIFO, cdb[i]);
	put(NCR_CMD, NCRCMD_SELATN);
	phase = get(NCR_STAT) & PHASE_MASK;
	CHECK_EQ(get(NCR_INTR), NCRINTR_FC | NCRINTR_BS);
	return phase;
}

/*  Reads the status and message, and returns the status.  */
static int finish(void)
{
	int status;

	put(NCR_CMD, NCRCMD_FLUSH);
	put(NCR_CMD, NCRCMD_ICCS);
	get(NCR_INTR);
	status = get(NCR_FIFO);
	CHECK_EQ(get(NCR_FIFO), 0);	/*  command complete  */
	put(NCR_CMD, NCRCMD_MSGOK);
	get(NCR_INTR);
	return status;
}

static int read_tape(int len)
{
	uint8_t cdb[6] = { 0x08, 0, len >> 16, len >> 8, len, 0 };

	return command(cdb);
}

static void rewind_tape(void)
{
	static const uint8_t cdb[6] = { 0x01, 0, 0, 0, 0, 0 };

	CHECK_EQ(command(cdb), PHASE_STATUS);
	CHECK_EQ(finish(), GOOD);
}


/*
 *  A DMA transfer in the data in phase to ofs in the buffer, where the target
 *  has n bytes, starting with the byte first.
 */
static void transfer(int ofs, int count, int n, int first, int phase_after)
{
	int i, wrong = 0, left = count - n, failed = unit_n_failed;
	int stat;

	for (i = 0; i < 4; i++)
		put_mem(DMA_ADDR + i, ofs >> (8 * i));
	for (i = 0; i < n + 1 && ofs + i < DMA_SIZE; i++)
		put_mem(DMA_MEM + ofs + i, 0xee);
	if (ofs > 0)
		put_mem(DMA_MEM + ofs - 1, 0xee);

	put(NCR_TCL, count);
	put(NCR_TCM, count >> 8);
	put(NCR_CMD, NCRCMD_TRANS | NCRCMD_DMA);

	CHECK_EQ(get(NCR_TCL) | get(NCR_TCM) << 8, left & 0xffff);
	stat = get(NCR_STAT);
	CHECK_EQ(stat & NCRSTAT_TC, left == 0 ? NCRSTAT_TC : 0);
	CHECK_EQ(stat & NCRSTAT_INT, NCRSTAT_INT);
	CHECK_EQ(stat & PHASE_MASK, phase_after);
	CHECK_EQ(get(NCR_INTR), NCRINTR_BS);

	for (i = 0; i < n; i++)
		if (get_mem(DMA_MEM + ofs + i) != ((first + i) & 0xff))
			wrong ++;
	CHECK_EQ(wrong, 0);
	if (ofs > 0)
		CHECK_EQ(get_mem(DMA_MEM + ofs - 1), 0xee);

	if (unit_n_failed != failed)
		printf("    ^ %i of %i bytes at 0x%x%s\n", n, count, ofs,
		    asc == ASC_LIVE ? ", live_phase" : "");
}


static void test_reads(void)
{
	/*  The whole record:  */
	rewind_tape();
	CHECK_EQ(read_tape(RECORD), PHASE_DATA_IN);
	transfer(0, RECORD, RECORD, 1, PHASE_STATUS);
	CHECK_EQ(finish(), GOOD);

	/*  A record that is shorter than the READ:  */
	CHECK_EQ(read_tape(10240), PHASE_DATA_IN);
	transfer(0x1000, 10240, RECORD2, 101, PHASE_STATUS);
	CHECK_EQ(finish(), CHECK_CONDITION);	/*  incorrect length  */

	/*  A count of 0 is 65536:  */
	rewind_tape();
	CHECK_EQ(read_tape(65536), PHASE_DATA_IN);
	transfer(0, 65536, RECORD, 1, PHASE_STATUS);
	CHECK_EQ(finish(), CHECK_CONDITION);

	/*  In several transfers, where only the last one is short:  */
	rewind_tape();
	CHECK_EQ(read_tape(300), PHASE_DATA_IN);
	transfer(0, 64, 64, 1, PHASE_DATA_IN);
	transfer(64, 64, RECORD - 64, 65, PHASE_STATUS);
	CHECK_EQ(finish(), CHECK_CONDITION);

	/*  At the end of the buffer, which isn't as large as the count (the
	    bytes after the record are cleared there):  */
	rewind_tape();
	CHECK_EQ(read_tape(4096), PHASE_DATA_IN);
	transfer(DMA_SIZE - 256, 4096, RECORD, 1, PHASE_STATUS);
	CHECK_EQ(get_mem(DMA_MEM + DMA_SIZE - 256 + RECORD), 0);
	CHECK_EQ(get_mem(DMA_MEM + DMA_SIZE - 1), 0);
	CHECK_EQ(finish(), CHECK_CONDITION);
}


/*
 *  At a filemark, there is no data. With live_phase, the data in phase comes
 *  first nevertheless; its transfer ends at once.
 */
static void test_filemark(void)
{
	rewind_tape();
	CHECK_EQ(read_tape(RECORD), PHASE_DATA_IN);
	transfer(0, RECORD, RECORD, 1, PHASE_STATUS);
	CHECK_EQ(finish(), GOOD);
	CHECK_EQ(read_tape(RECORD2), PHASE_DATA_IN);
	transfer(0, RECORD2, RECORD2, 101, PHASE_STATUS);
	CHECK_EQ(finish(), GOOD);

	if (asc == ASC_LIVE) {
		CHECK_EQ(read_tape(10240), PHASE_DATA_IN);
		transfer(0, 10240, 0, 0, PHASE_STATUS);
	} else
		CHECK_EQ(read_tape(10240), PHASE_STATUS);
	CHECK_EQ(finish(), CHECK_CONDITION);
}


/*  Two records and a filemark:  */
static int make_tape(const char *name)
{
	static const int lengths[] = { RECORD, RECORD2, 0 };
	FILE *f = fopen(name, "wb");
	int i, j, k, value = 1;

	if (f == NULL)
		return 0;
	for (i = 0; i < 3; i++) {
		for (k = 0; k < (lengths[i] == 0 ? 1 : 2); k++) {
			fputc(lengths[i], f);
			fputc(0, f);
			fputc(0, f);
			fputc(0, f);
			if (k == 0)
				for (j = 0; j < lengths[i]; j++)
					fputc(value++, f);
		}
	}
	return fclose(f) == 0;
}


int main(void)
{
	static char program[] = "0x80010000:0:0x80010000:test/FileLoader_NonsenseFile";
	static char type[] = "testmips";
	static char irq_name[] = "test.asc";
	char tape[] = "test/out/unit/test_asc.tap";
	char disk_arg[100];
	char *files[1] = { program };
	struct interrupt templ;
	struct machine *m;
	struct emul *emul;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	m = emul_add_machine(emul, NULL);

	if (!make_tape(tape)) {
		CHECK(!"can't write the tape");
		return unit_result();
	}

	/*  Any machine will do. The loaded program isn't used.  */
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) ||
	    !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	snprintf(disk_arg, sizeof(disk_arg), "st%i:%s", TAPE_ID, tape);
	diskimage_add(m, disk_arg);

	memset(&templ, 0, sizeof(templ));
	templ.name = irq_name;
	templ.interrupt_assert = irq_nop;
	templ.interrupt_deassert = irq_nop;
	interrupt_handler_register(&templ);
	dev_asc_init(m, m->memory, ASC, irq_name, NULL, DEV_ASC_DEC, NULL,
	    NULL);
	dev_asc_set_live_phase(dev_asc_init(m, m->memory, ASC_LIVE, irq_name,
	    NULL, DEV_ASC_DEC, NULL, NULL));

	for (asc = ASC; asc <= ASC_LIVE; asc += ASC_LIVE - ASC) {
		test_reads();
		test_filemark();
	}

	unlink(tape);
	return unit_result();
}
