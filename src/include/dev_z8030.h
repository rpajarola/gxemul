#ifndef DEV_Z8030_H
#define DEV_Z8030_H

/*
 *  Zilog Z8030 Z-SCC (Z-Bus direct-register Serial Communications Controller)
 */

#include <stdint.h>

struct machine;
struct z8030_data;

struct z8030_data *dev_z8030_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, int console_ch_a,
	void (*irq_cb)(void *extra, int asserted), void *irq_extra,
	int *console_handle_out);

#endif	/*  DEV_Z8030_H  */
