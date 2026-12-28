#ifndef DEV_TP881V_H
#define DEV_TP881V_H

/*
 *  Tadpole Technology TP881V board glue (ROM, RAM, CMMUs, CIOs, SCCs,
 *  93C06 serial EEPROM, MK48T02 RTC/NVRAM)
 */

#include <stddef.h>
#include <stdint.h>

struct machine;
struct tp881v_data;

struct tp881v_data *dev_tp881v_init(struct machine *machine);
void dev_tp881v_set_rom(struct tp881v_data *d, const unsigned char *image,
	size_t len);

#endif	/*  DEV_TP881V_H  */
