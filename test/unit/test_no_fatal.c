/*
 *  Unit test of harmless events in devices and in the PROM emulation, which only
 *  cause a message. They must not stop the guest, as fatal_error() does.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arcbios.h"
#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	TRACED		0x18000000ULL
#define	MIRROR		0x18010000ULL
#define	PCKBC		0x18020000ULL
#define	OHCI		0x18030000ULL
#define	GIF		0x18040000ULL
#define	VRAM		0x18050000ULL
#define	CTRLREGS	0x18060000ULL
#define	TEXT		0xffffffffa0200000ULL

extern struct settings *global_settings;
extern bool emul_executing;

static struct emul *emul;
static struct cpu *cpu;


static bool new_machine(const char *type_name, const char *subtype_name)
{
	char type[20], subtype[20];
	char *files[1] = { strdup(
	    "0x80200000:0:0x80200000:test/FileLoader_NonsenseFile") };
	struct machine *m = emul_add_machine(emul, NULL);

	strlcpy(type, type_name, sizeof(type));
	strlcpy(subtype, subtype_name, sizeof(subtype));
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	m->prom_emulation = 1;
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	return true;
}

/*  Each access must work, and not stop the guest:  */
static uint32_t rw(uint64_t addr, uint32_t value, size_t len, int writeflag)
{
	uint8_t b[32] = { 0 };

	fatal_error_dropped = false;
	memory_writemax64(cpu, b, 4, value);
	CHECK(cpu->memory_rw(cpu, cpu->mem, addr, b, len, writeflag,
	    PHYSICAL) == MEMORY_ACCESS_OK);
	CHECK(!fatal_error_dropped);
	return memory_readmax64(cpu, b, len < 4? 1 : 4);
}


static void test_devices(void)
{
	char irq[50], s[100];

	if (!new_machine("baremips", ""))
		return;
	cpu->running = true;
	snprintf(irq, sizeof(irq), "%s.2", cpu->path);

	/*  Traced RAM:  */
	dev_ram_init(cpu->machine, TRACED, 0x1000, DEV_RAM_RAM |
	    DEV_RAM_TRACE_ALL_ACCESSES, 0, "traced");
	dev_ram_init(cpu->machine, MIRROR, 0x1000, DEV_RAM_MIRROR |
	    DEV_RAM_TRACE_ALL_ACCESSES, TRACED, "mirror");
	rw(TRACED, 0x12345678, 4, MEM_WRITE);
	CHECK_EQ(rw(TRACED, 0, 4, MEM_READ), 0x12345678);
	CHECK_EQ(rw(MIRROR, 0, 32, MEM_READ), 0x12345678);

	/*  The mouse port of an 8242 (as on the SGI Indy and O2):  */
	dev_pckbc_init(cpu->machine, cpu->mem, PCKBC, PCKBC_8242, irq, irq,
	    0, 0);
	rw(PCKBC + 0x20, 0xff, 4, MEM_WRITE);

	/*  OHCI_COMMAND_STATUS, OHCI_CLF:  */
	snprintf(s, sizeof(s), "ohci addr=0x%llx irq=%s", (long long) OHCI,
	    irq);
	device_add(cpu->machine, s);
	rw(OHCI + 8, 2, 4, MEM_WRITE);

	/*  An unknown command of the Playstation 2's GIF:  */
	snprintf(s, sizeof(s), "ps2_gif addr=0x%llx", (long long) GIF);
	device_add(cpu->machine, s);
	rw(GIF, 0x12345678, 32, MEM_WRITE);
}


static void arcbios_call(int vector, int64_t a0, int64_t a1, int64_t a2)
{
	fatal_error_dropped = false;
	cpu->pc = vector;
	cpu->cd.mips.gpr[MIPS_GPR_A0] = a0;
	cpu->cd.mips.gpr[MIPS_GPR_A1] = a1;
	cpu->cd.mips.gpr[MIPS_GPR_A2] = a2;
	cpu->cd.mips.gpr[MIPS_GPR_A3] = TEXT + 0x100;
	arcbios_emul(cpu);
	CHECK(!fatal_error_dropped);
}

static void test_arcbios(void)
{
	const char *text = "\033[1;1H\033[12zA";

	if (!new_machine("arc", "pica"))
		return;

	/*  Close() of handles which aren't open, or don't exist:  */
	arcbios_call(0x60, 9, 0, 0);
	CHECK_EQ(cpu->cd.mips.gpr[MIPS_GPR_V0], 4);	/*  EBADF  */
	arcbios_call(0x60, 0x7fffffff, 0, 0);
	CHECK_EQ(cpu->cd.mips.gpr[MIPS_GPR_V0], 4);

	/*  An unknown escape sequence on the VGA console isn't shown:  */
	dev_ram_init(cpu->machine, VRAM, 0x8000, DEV_RAM_RAM, 0, "vram");
	dev_ram_init(cpu->machine, CTRLREGS, 0x1000, DEV_RAM_RAM, 0, "ctrl");
	arcbios_console_init(cpu->machine, VRAM, CTRLREGS);
	store_string(cpu, TEXT, text);
	arcbios_call(0x6c, 1, (int64_t) TEXT, strlen(text));
	CHECK_EQ(rw(VRAM, 0, 1, MEM_READ), 'A');
}


/*  The Playstation 2's BIOS calls which NetBSD and Linux use:  */
static void test_ps2_bios(void)
{
	const uint64_t arg = 0xffffffff80300000ULL;
	const uint32_t user = 0x10000;

	if (!new_machine("playstation2", ""))
		return;

	/*  The pointers are to a page which is also at the address user:  */
	mips_coproc_tlb_set_entry(cpu, 0, 4096, user, 0x300000, 0x301000,
	    1, 1, 1, 1, 1, 0, 2, 2);

	for (int nr = 64; nr <= 65; nr++) {
		store_32bit_word(cpu, arg + 4, user + 0x40);
		store_32bit_word(cpu, arg + 12, user + 0x20);
		store_32bit_word(cpu, arg + 0x20, 0);
		store_32bit_word(cpu, arg + 0x40, 0x100);
		cpu->cd.mips.gpr[MIPS_GPR_A0] = nr;
		cpu->cd.mips.gpr[MIPS_GPR_A1] = arg;
		cpu->cd.mips.gpr[MIPS_GPR_V0] = 1;
		cpu->running = true;
		fatal_error_dropped = false;
		playstation2_sifbios_emul(cpu);
		CHECK(!fatal_error_dropped);
		CHECK(cpu->running);
		CHECK_EQ(cpu->cd.mips.gpr[MIPS_GPR_V0], 0);
		CHECK_EQ(load_32bit_word(cpu, arg + 0x20), 1);
	}
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	/*  A fatal error is then a stop, instead of an exit:  */
	emul_executing = true;

	test_devices();
	test_arcbios();
	test_ps2_bios();

	return unit_result();
}
