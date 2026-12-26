/*
 *  Unit test of debugger_parse_name() (src/debugger/debugger_expr.c), through
 *  debugger_parse_expression(): the prefixes "$" (number), "#" (setting), and
 *  "@" (symbol), and names of any length.
 */

#include <stdio.h>
#include <string.h>

#include "cpu.h"
#include "debugger.h"
#include "machine.h"
#include "settings.h"
#include "symbol.h"
#include "unit.h"


#define	LONG_LEN	1000

extern struct settings *global_settings;

static struct machine machine;


/*  Returns the value of expr, or 0xdead if it doesn't have any:  */
static uint64_t value(const char *expr)
{
	char buf[LONG_LEN + 100];
	uint64_t v = 0;
	int res;

	snprintf(buf, sizeof(buf), "%s", expr);
	res = debugger_parse_expression(&machine, buf, 0, &v);
	return res == PARSE_NOMATCH || res == PARSE_MULTIPLE ? 0xdead : v;
}


static int assign(const char *name, uint64_t v)
{
	char buf[LONG_LEN + 100];

	snprintf(buf, sizeof(buf), "%s", name);
	return debugger_parse_expression(&machine, buf, 1, &v);
}


int main(void)
{
	static struct cpu cpu;
	static struct cpu_family family;
	struct cpu *cpus[1] = { &cpu };
	struct settings *emul, *mach, *cpu_settings;
	uint64_t both = 0x11, only_setting = 0x22, long_setting = 0x33;
	uint64_t cut_setting = 0x44, number = 0x55;
	char long_name[LONG_LEN + 1], buf[LONG_LEN + 100];

	cpu.cpu_family = &family;
	cpu.is_32bit = 1;
	machine.cpus = cpus;
	machine.ncpus = 1;
	symbol_init(&machine.symbol_context);
	add_symbol_name(&machine.symbol_context, 0x1000, 4, "both", 0, 0);
	add_symbol_name(&machine.symbol_context, 0x2000, 4, "sym", 0, 0);
	add_symbol_name(&machine.symbol_context, 0x3000, 4, "12", 0, 0);

	global_settings = settings_new();
	emul = settings_new();
	mach = settings_new();
	cpu_settings = settings_new();
	settings_add(global_settings, "emul", 1, SETTINGS_TYPE_SUBSETTINGS,
	    0, emul);
	settings_add(emul, "machine[0]", 1, SETTINGS_TYPE_SUBSETTINGS, 0, mach);
	settings_add(mach, "cpu[0]", 1, SETTINGS_TYPE_SUBSETTINGS, 0,
	    cpu_settings);

	settings_add(cpu_settings, "both", 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &both);
	settings_add(mach, "setting", 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &only_setting);
	settings_add(emul, "12", 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &number);

	/*  Without a prefix:  */
	CHECK_EQ(value("both"), 0xdead);
	CHECK_EQ(value("sym"), 0x2000);
	CHECK_EQ(value("setting"), 0x22);
	CHECK_EQ(value("12"), 0xdead);
	CHECK_EQ(value("0x12"), 0x12);
	CHECK_EQ(value("nonexistent"), 0xdead);

	/*  Each prefix selects one type:  */
	CHECK_EQ(value("@both"), 0x1000);
	CHECK_EQ(value("@sym"), 0x2000);
	CHECK_EQ(value("@12"), 0x3000);
	CHECK_EQ(value("@setting"), 0xdead);
	CHECK_EQ(value("#both"), 0x11);
	CHECK_EQ(value("#setting"), 0x22);
	CHECK_EQ(value("#12"), 0x55);
	CHECK_EQ(value("#emul.machine[0].cpu[0].both"), 0x11);
	CHECK_EQ(value("#sym"), 0xdead);
	CHECK_EQ(value("$12"), 12);
	CHECK_EQ(value("$0x12"), 0x12);
	CHECK_EQ(value("$both"), 0xdead);

	/*  In expressions, and with nothing after them:  */
	CHECK_EQ(value(" @both + #both*$0x10"), 0x1110);
	CHECK_EQ(value("(@both)"), 0x1000);
	CHECK_EQ(value("@"), 0xdead);
	CHECK_EQ(value("#"), 0xdead);
	CHECK_EQ(value("$"), 0xdead);
	CHECK_EQ(value("@@both"), 0xdead);

	/*  Assignments:  */
	CHECK_EQ(assign("#both", 0x77), PARSE_SETTINGS);
	CHECK_EQ(both, 0x77);
	CHECK_EQ(assign("@setting", 0x77), PARSE_NOMATCH);
	CHECK_EQ(only_setting, 0x22);

	/*
	 *  A long setting name, and one that a longer name would become if it
	 *  were cut to 399 characters (including "settings.emul.machine[0].").
	 */
	memset(long_name, 'x', LONG_LEN);
	long_name[LONG_LEN] = '\0';
	settings_add(cpu_settings, long_name, 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &long_setting);
	CHECK_EQ(value(long_name), 0x33);
	CHECK_EQ(assign(long_name, 0x66), PARSE_SETTINGS);
	CHECK_EQ(long_setting, 0x66);
	snprintf(buf, sizeof(buf), "#%s", long_name);
	CHECK_EQ(value(buf), 0x66);

	memset(long_name, 'y', LONG_LEN);
	long_name[399 - strlen("settings.emul.machine[0].")] = '\0';
	settings_add(mach, long_name, 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &cut_setting);
	CHECK_EQ(value(long_name), 0x44);
	strcat(long_name, "y");
	CHECK_EQ(value(long_name), 0xdead);
	CHECK_EQ(assign(long_name, 0x66), PARSE_NOMATCH);
	CHECK_EQ(cut_setting, 0x44);

	return unit_result();
}
