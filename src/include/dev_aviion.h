#ifndef	DEV_AVIION_H
#define	DEV_AVIION_H

/*
 *  Data General AViiON 4600 (MC88100 / MC88200) board logic.
 */

#include <stddef.h>

struct aviion_data;
struct machine;

struct aviion_data *dev_aviion_init(struct machine *machine);
void dev_aviion_set_rom(struct aviion_data *d, const unsigned char *image,
	size_t len);
int dev_aviion_console_handle(struct aviion_data *d);

#endif	/*  DEV_AVIION_H  */
