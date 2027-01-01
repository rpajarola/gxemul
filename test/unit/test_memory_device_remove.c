/*
 *  Unit test of memory_device_remove() (src/core/memory.c): it must free the
 *  device's name, since bus bridges remove and register a device each time the
 *  guest changes a base address. A device may remove itself when it is accessed.
 */

#include <string.h>
#include <sys/resource.h>

#include "cpu.h"
#include "memory.h"
#include "misc.h"

#include "unit.h"

#define	ADDR		0x10000ULL
#define	N_TIMES		2000
#define	NAME_LENGTH	100000

/*  gcc and clang tell in different ways that the address sanitizer is used:  */
#ifdef __SANITIZE_ADDRESS__
#define	ADDRESS_SANITIZER
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define	ADDRESS_SANITIZER
#endif
#endif

static struct cpu the_cpu;
static struct memory *the_mem;


DEVICE_ACCESS(plain)
{
	memset(data, 0x12, len);
	return 1;
}

DEVICE_ACCESS(removes_itself)
{
	memory_device_remove(mem, 1);
	memset(data, 0x34, len);
	return 1;
}

static void add(const char *name, uint64_t addr, int (*f)(struct cpu *,
	struct memory *, uint64_t, unsigned char *, size_t, int, void *))
{
	memory_device_register(the_mem, name, addr, 0x1000, f, NULL, DM_DEFAULT,
	    NULL);
}


static void test_names(void)
{
	unsigned char b[1];

	add("first", ADDR, dev_plain_access);
	add("second", ADDR + 0x1000, dev_removes_itself_access);
	add("third", ADDR + 0x2000, dev_plain_access);

	CHECK_EQ(memory_device_dispatch(&the_cpu, the_mem, ADDR + 0x1000, b, 1,
	    MEM_READ), 1);
	CHECK_EQ(b[0], 0x34);
	CHECK_EQ(the_mem->n_mmapped_devices, 2);
	CHECK(strcmp(the_mem->devices[0].name, "first") == 0);
	CHECK(strcmp(the_mem->devices[1].name, "third") == 0);

	/*  The last one, whose entry is unused after it:  */
	memory_device_remove(the_mem, 0);
	memory_device_remove(the_mem, 0);
	add("first", ADDR, dev_plain_access);
	add("last", ADDR + 0x1000, dev_removes_itself_access);
	CHECK_EQ(memory_device_dispatch(&the_cpu, the_mem, ADDR + 0x1000, b, 1,
	    MEM_READ), 1);
	CHECK_EQ(the_mem->n_mmapped_devices, 1);
	CHECK(strlen(the_mem->devices[1].name) > 0);
}


/*  (The address sanitizer keeps freed memory for a while.)  */
static void test_leak(void)
{
#ifndef ADDRESS_SANITIZER
	static char name[NAME_LENGTH + 1];
	struct rusage before, after;
	long grown;
	int i;

	memset(name, 'x', NAME_LENGTH);
	getrusage(RUSAGE_SELF, &before);
	for (i = 0; i < N_TIMES; i++) {
		add(name, ADDR + 0x3000, dev_plain_access);
		memory_device_remove(the_mem, the_mem->n_mmapped_devices - 1);
	}
	getrusage(RUSAGE_SELF, &after);

	/*  In KB, except on macOS:  */
	grown = after.ru_maxrss - before.ru_maxrss;
#ifdef __APPLE__
	grown /= 1024;
#endif
	CHECK(grown < (long) N_TIMES * NAME_LENGTH / 1024 / 4);
#endif
}


int main(void)
{
	the_mem = memory_new(1048576);
	test_names();
	test_leak();
	return unit_result();
}
