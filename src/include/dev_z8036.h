#ifndef DEV_Z8036_H
#define DEV_Z8036_H

/*
 *  Zilog Z8036 Z-CIO (Counter/Timer and Parallel I/O Unit)
 */

#include <stdbool.h>
#include <stdint.h>

struct machine;
struct z8036_data;

/*  Register indices (0x00..0x2f):  */
#define	Z8036_MICR		0x00	/*  Master Interrupt Control  */
#define	Z8036_MCCR		0x01	/*  Master Configuration Control  */
#define	Z8036_PA_IVR		0x02	/*  Port A Interrupt Vector  */
#define	Z8036_PB_IVR		0x03	/*  Port B Interrupt Vector  */
#define	Z8036_CT_IVR		0x04	/*  Counter/Timer Interrupt Vector  */
#define	Z8036_PC_DPP		0x05	/*  Port C Data Path Polarity  */
#define	Z8036_PC_DDR		0x06	/*  Port C Data Direction  */
#define	Z8036_PC_SIOC		0x07	/*  Port C Special I/O Control  */
#define	Z8036_PA_CSR		0x08	/*  Port A Command and Status  */
#define	Z8036_PB_CSR		0x09	/*  Port B Command and Status  */
#define	Z8036_CT1_CSR		0x0a	/*  Counter/Timer 1 Command and Status  */
#define	Z8036_CT2_CSR		0x0b	/*  Counter/Timer 2 Command and Status  */
#define	Z8036_CT3_CSR		0x0c	/*  Counter/Timer 3 Command and Status  */
#define	Z8036_PA_DATA		0x0d	/*  Port A Data  */
#define	Z8036_PB_DATA		0x0e	/*  Port B Data  */
#define	Z8036_PC_DATA		0x0f	/*  Port C Data  */
#define	Z8036_CT1_CUR_MSB	0x10
#define	Z8036_CT1_CUR_LSB	0x11
#define	Z8036_CT2_CUR_MSB	0x12
#define	Z8036_CT2_CUR_LSB	0x13
#define	Z8036_CT3_CUR_MSB	0x14
#define	Z8036_CT3_CUR_LSB	0x15
#define	Z8036_CT1_TC_MSB	0x16
#define	Z8036_CT1_TC_LSB	0x17
#define	Z8036_CT2_TC_MSB	0x18
#define	Z8036_CT2_TC_LSB	0x19
#define	Z8036_CT3_TC_MSB	0x1a
#define	Z8036_CT3_TC_LSB	0x1b
#define	Z8036_CT1_MODE		0x1c
#define	Z8036_CT2_MODE		0x1d
#define	Z8036_CT3_MODE		0x1e
#define	Z8036_CVR		0x1f	/*  Current Vector  */
#define	Z8036_PA_MODE		0x20
#define	Z8036_PA_HS		0x21
#define	Z8036_PA_DPP		0x22
#define	Z8036_PA_DDR		0x23
#define	Z8036_PA_SIOC		0x24
#define	Z8036_PA_PP		0x25
#define	Z8036_PA_PT		0x26
#define	Z8036_PA_PM		0x27
#define	Z8036_PB_MODE		0x28
#define	Z8036_PB_HS		0x29
#define	Z8036_PB_DPP		0x2a
#define	Z8036_PB_DDR		0x2b
#define	Z8036_PB_SIOC		0x2c
#define	Z8036_PB_PP		0x2d
#define	Z8036_PB_PT		0x2e
#define	Z8036_PB_PM		0x2f

#define	Z8036_NREGS		0x30

#define	Z8036_PORT_A		0
#define	Z8036_PORT_B		1
#define	Z8036_PORT_C		2

/*  Z8536 4-port address indices (A1:A0):  */
#define	Z8536_PORT_C		0
#define	Z8536_PORT_B		1
#define	Z8536_PORT_A		2
#define	Z8536_PORT_CTRL		3

struct z8036_callbacks {
	void		*extra;
	void		(*irq_cb)(void *extra, int asserted);
	uint8_t		(*port_read)(void *extra, int port);
	void		(*port_write)(void *extra, int port, uint8_t value);
};

struct z8036_data *dev_z8036_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, uint32_t pclk_hz,
	uint32_t cpu_hz, const struct z8036_callbacks *cb);
struct z8036_data *dev_z8536_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, uint32_t pclk_hz,
	uint32_t cpu_hz, const struct z8036_callbacks *cb);

void dev_z8036_reset(struct z8036_data *d);
void dev_z8036_set_port_bit(struct z8036_data *d, int port, int bit, int state);
uint8_t dev_z8036_read_reg(struct z8036_data *d, int reg);
void dev_z8036_write_reg(struct z8036_data *d, int reg, uint8_t data);
uint8_t dev_z8536_read_port(struct z8036_data *d, int port_idx);
void dev_z8536_write_port(struct z8036_data *d, int port_idx, uint8_t data);
int dev_z8036_irq_asserted(const struct z8036_data *d);

#endif	/*  DEV_Z8036_H  */
