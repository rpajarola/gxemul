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
 *  COMMENT: Zilog Z8036 Z-CIO (Counter/Timer and Parallel I/O Unit)
 *
 *  Direct-register Z-Bus variant (48 registers, 0x00..0x2f). Reference:
 *  Zilog Z8036/Z8536 CIO Technical Manual.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_z8036.h"
#include "device.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


/*  Master Interrupt Control Register (MICR):  */
#define	MICR_RESET		0x01
#define	MICR_RJA		0x02
#define	MICR_CT_VIS		0x04
#define	MICR_PB_VIS		0x08
#define	MICR_PA_VIS		0x10
#define	MICR_NV			0x20
#define	MICR_DLC		0x40
#define	MICR_MIE		0x80

/*  Master Configuration Control Register (MCCR):  */
#define	MCCR_LC_MASK		0x03
#define	MCCR_PAE		0x04
#define	MCCR_PLC		0x08
#define	MCCR_PCE_CT3E		0x10
#define	MCCR_CT2E		0x20
#define	MCCR_CT1E		0x40
#define	MCCR_PBE		0x80

/*  Counter/Timer link control (MCCR bits 1..0):  */
#define	LC_INDEPENDENT		0
#define	LC_CT1_GATES_CT2	1
#define	LC_CT1_TRIGGERS_CT2	2
#define	LC_CT1_COUNTS_CT2	3

/*  Port Mode Specification (PMS):  */
#define	PMS_PMS_MASK		0x06
#define	PMS_DISABLE		0
#define	PMS_AND			1
#define	PMS_OR			2
#define	PMS_OR_PEV		3

/*  Port Command and Status (PCS):  */
#define	PCS_IOE			0x01
#define	PCS_PMF			0x02
#define	PCS_IRF			0x04
#define	PCS_ORE			0x08
#define	PCS_ERR			0x10
#define	PCS_IP			0x20
#define	PCS_IE			0x40
#define	PCS_IUS			0x80

/*  Counter/Timer Mode Specification (CTMS):  */
#define	CTMS_REB		0x04
#define	CTMS_EDE		0x08
#define	CTMS_ETE		0x10
#define	CTMS_ECE		0x20
#define	CTMS_EOE		0x40
#define	CTMS_CSC		0x80

/*  Counter/Timer Command and Status (CTCS):  */
#define	CTCS_CIP		0x01
#define	CTCS_TCB		0x02
#define	CTCS_GCB		0x04
#define	CTCS_RCC		0x08
#define	CTCS_ERR		0x10
#define	CTCS_IP			0x20
#define	CTCS_IE			0x40
#define	CTCS_IUS		0x80

/*  Interrupt Control commands (bits 7..5 of PCS/CTCS):  */
#define	IC_NULL			0
#define	IC_CLEAR_IP_IUS		1
#define	IC_SET_IUS		2
#define	IC_CLEAR_IUS		3
#define	IC_SET_IP		4
#define	IC_CLEAR_IP		5
#define	IC_SET_IE		6
#define	IC_CLEAR_IE		7

static const int irq_priority[5] = {
	Z8036_CT3_CSR,
	Z8036_PA_CSR,
	Z8036_CT2_CSR,
	Z8036_PB_CSR,
	Z8036_CT1_CSR
};

struct z8036_data {
	struct machine	*machine;
	char		*name;
	unsigned int	stride;
	uint64_t	instrs_per_tick;
	bool		is_z8536;
	int		z8536_state;	/*  0=RESET, 1=STATE_0, 2=STATE_1  */
	int		z8536_ptr;

	struct z8036_callbacks cb;

	uint8_t		reg[Z8036_NREGS];
	uint8_t		input[3];
	uint8_t		output[3];
	uint8_t		match[3];

	int		irq_asserted;

	uint64_t	last_tick;
	uint16_t	counter[3];
	bool		counter_error[3];
	bool		load_pending[3];
	uint64_t	scheduled_when;
};


static uint64_t current_instrs(const struct z8036_data *d)
{
	struct cpu *cpu;

	if (d->machine == NULL || d->machine->cpus == NULL)
		return 0;
	cpu = d->machine->cpus[d->machine->bootstrap_cpu];
	if (cpu == NULL)
		return 0;
	return (uint64_t) (cpu->ninstrs + cpu->n_translated_instrs);
}

static uint64_t current_tick(const struct z8036_data *d)
{
	return current_instrs(d) / d->instrs_per_tick;
}

static uint8_t read_port_input(const struct z8036_data *d, int port)
{
	if (d->cb.port_read != NULL)
		return d->cb.port_read(d->cb.extra, port);
	return d->input[port];
}

static void write_port_output(const struct z8036_data *d, int port, uint8_t val)
{
	if (d->cb.port_write != NULL)
		d->cb.port_write(d->cb.extra, port, val);
}

static bool counter_enabled(const struct z8036_data *d, int id)
{
	switch (id) {
	case 0: return (d->reg[Z8036_MCCR] & MCCR_CT1E) != 0;
	case 1: return (d->reg[Z8036_MCCR] & MCCR_CT2E) != 0;
	case 2: return (d->reg[Z8036_MCCR] & MCCR_PCE_CT3E) != 0;
	}
	return false;
}

static bool counter_external_count(const struct z8036_data *d, int id)
{
	return (d->reg[Z8036_CT1_MODE + id] & CTMS_ECE) != 0;
}

static bool counter_gated(const struct z8036_data *d, int id)
{
	return (d->reg[Z8036_CT1_CSR + id] & CTCS_GCB) != 0;
}

static bool counter_running(const struct z8036_data *d, int id)
{
	if (!counter_enabled(d, id) || counter_external_count(d, id) ||
	    !counter_gated(d, id))
		return false;
	if (id == 1 && (d->reg[Z8036_MCCR] & MCCR_LC_MASK) == LC_CT1_COUNTS_CT2)
		return false;
	return d->load_pending[id] ||
	    (d->reg[Z8036_CT1_CSR + id] & CTCS_CIP) != 0;
}

static uint32_t counter_ticks_to_event(const struct z8036_data *d, int id)
{
	if (d->load_pending[id])
		return 1;
	return d->counter[id] != 0 ? (uint32_t) d->counter[id] : 0x10000U;
}

static uint8_t get_port_vector(const struct z8036_data *d, int port, bool status)
{
	uint8_t vec = d->reg[Z8036_PA_IVR + port];

	if (!status)
		return vec;

	vec &= 0xf1;
	if (((d->reg[Z8036_PA_MODE + port * 8] & PMS_PMS_MASK) >> 1) == PMS_OR_PEV) {
		int bit;
		for (bit = 7; bit >= 0; bit--) {
			if (d->match[port] & (1U << bit)) {
				vec |= (uint8_t) (bit << 1);
				break;
			}
		}
	} else {
		vec |= d->reg[Z8036_PA_CSR + port] & 0x0e;
	}
	return vec;
}

static uint8_t get_timer_vector(const struct z8036_data *d, bool status)
{
	uint8_t vec = d->reg[Z8036_CT_IVR];

	if (!status)
		return vec;

	vec &= 0xf9;
	if ((d->reg[Z8036_CT3_CSR] & (CTCS_IP | CTCS_IE)) == (CTCS_IP | CTCS_IE))
		vec |= 0;
	else if ((d->reg[Z8036_CT2_CSR] & (CTCS_IP | CTCS_IE)) == (CTCS_IP | CTCS_IE))
		vec |= 2;
	else if ((d->reg[Z8036_CT1_CSR] & (CTCS_IP | CTCS_IE)) == (CTCS_IP | CTCS_IE))
		vec |= 4;
	return vec;
}

static uint8_t get_current_vector(const struct z8036_data *d)
{
	uint8_t micr = d->reg[Z8036_MICR];

	if (!(micr & MICR_MIE))
		return 0xff;
	if ((d->reg[Z8036_CT3_CSR] & (CTCS_IP | CTCS_IE | CTCS_IUS)) == (CTCS_IP | CTCS_IE))
		return get_timer_vector(d, (micr & MICR_CT_VIS) != 0);
	if ((d->reg[Z8036_PA_CSR] & (PCS_IP | PCS_IE | PCS_IUS)) == (PCS_IP | PCS_IE))
		return get_port_vector(d, Z8036_PORT_A, (micr & MICR_PA_VIS) != 0);
	if ((d->reg[Z8036_CT2_CSR] & (CTCS_IP | CTCS_IE | CTCS_IUS)) == (CTCS_IP | CTCS_IE))
		return get_timer_vector(d, (micr & MICR_CT_VIS) != 0);
	if ((d->reg[Z8036_PB_CSR] & (PCS_IP | PCS_IE | PCS_IUS)) == (PCS_IP | PCS_IE))
		return get_port_vector(d, Z8036_PORT_B, (micr & MICR_PB_VIS) != 0);
	if ((d->reg[Z8036_CT1_CSR] & (CTCS_IP | CTCS_IE | CTCS_IUS)) == (CTCS_IP | CTCS_IE))
		return get_timer_vector(d, (micr & MICR_CT_VIS) != 0);
	return 0xff;
}

static void check_interrupt(struct z8036_data *d)
{
	int state = 0;
	int ius_level = -1;
	int ip_level = -1;
	int i;

	if (d->reg[Z8036_MICR] & MICR_MIE) {
		for (i = 0; i < 5; i++) {
			int level = 5 - i;
			uint8_t r = d->reg[irq_priority[i]];

			if (r & PCS_IUS)
				ius_level = level;
			else if ((r & PCS_IE) && (r & PCS_IP))
				if (ip_level < 0)
					ip_level = level;
		}
	}

	if (ip_level > ius_level)
		state = 1;

	if (state != d->irq_asserted) {
		d->irq_asserted = state;
		if (d->cb.irq_cb != NULL)
			d->cb.irq_cb(d->cb.extra, state);
	}
}

static void match_pattern(struct z8036_data *d, int port)
{
	int base = Z8036_PA_MODE + port * 8;
	uint8_t pms = d->reg[base + 0];
	uint8_t dpp = d->reg[base + 2];
	uint8_t ddr = d->reg[base + 3];
	uint8_t pp  = d->reg[base + 5];
	uint8_t pt  = d->reg[base + 6];
	uint8_t pm  = d->reg[base + 7];
	uint8_t data, match = 0;
	int pmode = (pms & PMS_PMS_MASK) >> 1;
	int bit;

	if (pmode == PMS_DISABLE) {
		d->match[port] = 0;
		d->reg[Z8036_PA_CSR + port] &= ~PCS_PMF;
		return;
	}

	data = (uint8_t) (((d->input[port] & ddr) | (d->output[port] & ~ddr)) ^ dpp);

	for (bit = 0; bit < 8; bit++) {
		uint8_t m = (uint8_t) (1U << bit);
		if (!(pm & m))
			continue;
		if (pt & m)
			continue;	/*  transition matching handled on edge  */
		if ((pp & m) == (data & m))
			match |= m;
	}

	switch (pmode) {
	case PMS_AND:
		if ((pm & ~pt) != 0 && match == (pm & ~pt)) {
			d->match[port] = match;
			d->reg[Z8036_PA_CSR + port] |= PCS_PMF | PCS_IP;
			check_interrupt(d);
		} else {
			d->match[port] = 0;
			d->reg[Z8036_PA_CSR + port] &= ~PCS_PMF;
		}
		break;

	case PMS_OR:
	case PMS_OR_PEV:
		d->match[port] = match;
		if (match != 0) {
			d->reg[Z8036_PA_CSR + port] |= PCS_PMF | PCS_IP;
			check_interrupt(d);
		} else {
			d->reg[Z8036_PA_CSR + port] &= ~PCS_PMF;
		}
		break;
	}
}

static void trigger_counter(struct z8036_data *d, int id)
{
	if (!counter_enabled(d, id))
		return;
	if (!(d->reg[Z8036_CT1_MODE + id] & CTMS_REB) &&
	    (d->reg[Z8036_CT1_CSR + id] & CTCS_CIP))
		return;
	d->load_pending[id] = true;
	if (counter_gated(d, id))
		d->reg[Z8036_CT1_CSR + id] |= CTCS_CIP;
}

static void count_step(struct z8036_data *d, int id)
{
	uint16_t tc;

	if (!counter_gated(d, id))
		return;

	if (d->load_pending[id]) {
		tc = (uint16_t) (((uint16_t) d->reg[Z8036_CT1_TC_MSB + id * 2] << 8) |
		    d->reg[Z8036_CT1_TC_LSB + id * 2]);
		d->counter[id] = tc;
		d->load_pending[id] = false;
		d->reg[Z8036_CT1_CSR + id] |= CTCS_CIP;
		return;
	}

	if (!(d->reg[Z8036_CT1_CSR + id] & CTCS_CIP))
		return;

	d->counter[id]--;

	if (d->counter[id] == 0) {
		if (d->reg[Z8036_CT1_CSR + id] & CTCS_IP)
			d->counter_error[id] = true;
		else
			d->reg[Z8036_CT1_CSR + id] |= CTCS_IP;

		if (d->reg[Z8036_CT1_MODE + id] & CTMS_CSC) {
			tc = (uint16_t) (((uint16_t) d->reg[Z8036_CT1_TC_MSB + id * 2] << 8) |
			    d->reg[Z8036_CT1_TC_LSB + id * 2]);
			d->counter[id] = tc;
		} else {
			d->reg[Z8036_CT1_CSR + id] &= ~CTCS_CIP;
		}

		check_interrupt(d);

		if (id == 0) {
			switch (d->reg[Z8036_MCCR] & MCCR_LC_MASK) {
			case LC_CT1_TRIGGERS_CT2:
				trigger_counter(d, 1);
				break;
			case LC_CT1_COUNTS_CT2:
				count_step(d, 1);
				break;
			}
		}
	}
}

static void advance_counters(struct z8036_data *d)
{
	bool ct2_load_before = d->load_pending[1];
	bool ct2_triggered;

	if (counter_enabled(d, 0) && !counter_external_count(d, 0))
		count_step(d, 0);

	ct2_triggered = !ct2_load_before && d->load_pending[1];

	if (counter_enabled(d, 1) && !counter_external_count(d, 1) &&
	    (d->reg[Z8036_MCCR] & MCCR_LC_MASK) != LC_CT1_COUNTS_CT2 &&
	    !ct2_triggered)
		count_step(d, 1);

	if (counter_enabled(d, 2) && !counter_external_count(d, 2))
		count_step(d, 2);
}

static void sync_counters(struct z8036_data *d)
{
	uint64_t now = current_tick(d);
	int id;

	if (now <= d->last_tick)
		return;

	if (!counter_running(d, 0) && !counter_running(d, 1) &&
	    !counter_running(d, 2)) {
		d->last_tick = now;
		return;
	}

	while (d->last_tick < now) {
		uint64_t step = now - d->last_tick;

		for (id = 0; id < 3; id++) {
			if (counter_running(d, id)) {
				uint64_t t = counter_ticks_to_event(d, id);
				if (t < step)
					step = t;
			}
		}

		if (step > 1) {
			for (id = 0; id < 3; id++) {
				if (counter_running(d, id))
					d->counter[id] = (uint16_t) (d->counter[id] - (step - 1));
			}
		}

		d->last_tick += step;
		advance_counters(d);

		if (!counter_running(d, 0) && !counter_running(d, 1) &&
		    !counter_running(d, 2)) {
			d->last_tick = now;
			break;
		}
	}
}

static void z8036_event_cb(struct cpu *cpu, void *extra);

static void schedule_next_event(struct z8036_data *d)
{
	uint64_t next = 0;
	uint64_t when;
	int id;

	if (d->machine == NULL)
		return;

	for (id = 0; id < 3; id++) {
		if (counter_running(d, id)) {
			uint64_t t = counter_ticks_to_event(d, id);
			if (next == 0 || t < next)
				next = t;
		}
	}

	if (next == 0)
		return;

	when = (d->last_tick + next) * d->instrs_per_tick;
	if (when <= current_instrs(d))
		when = current_instrs(d) + d->instrs_per_tick;

	if (d->scheduled_when == 0 || when < d->scheduled_when) {
		d->scheduled_when = when;
		machine_add_event(d->machine, when, z8036_event_cb, d);
	}
}

static void z8036_event_cb(struct cpu *cpu, void *extra)
{
	struct z8036_data *d = (struct z8036_data *) extra;

	(void) cpu;
	d->scheduled_when = 0;
	sync_counters(d);
	schedule_next_event(d);
}

void dev_z8036_reset(struct z8036_data *d)
{
	int i;

	sync_counters(d);

	memset(d->reg, 0, sizeof(d->reg));
	for (i = 0; i < 3; i++) {
		d->input[i] = read_port_input(d, i);
		d->output[i] = 0;
		d->match[i] = 0;
		d->counter[i] = 0;
		d->counter_error[i] = false;
		d->load_pending[i] = false;
	}

	d->reg[Z8036_MICR] = MICR_RESET;
	d->z8536_state = 0;
	d->z8536_ptr = 0;
	d->scheduled_when = 0;
	d->reg[Z8036_PA_CSR] = PCS_ORE;
	d->reg[Z8036_PB_CSR] = PCS_ORE;
	d->reg[Z8036_CVR] = 0xff;
	d->reg[Z8036_PA_DDR] = 0xff;
	d->reg[Z8036_PB_DDR] = 0xff;
	d->reg[Z8036_PC_DDR] = 0x0f;

	check_interrupt(d);
}

uint8_t dev_z8036_read_reg(struct z8036_data *d, int reg)
{
	uint8_t val;
	bool mie;

	if (reg < 0 || reg >= Z8036_NREGS)
		return 0;

	sync_counters(d);
	mie = (d->reg[Z8036_MICR] & MICR_MIE) != 0;

	switch (reg) {
	case Z8036_MICR:
		val = d->reg[Z8036_MICR];
		if (d->is_z8536 && !(val & MICR_RESET))
			val |= MICR_RJA;
		break;
	case Z8036_PA_IVR:
		val = get_port_vector(d, Z8036_PORT_A, mie);
		break;
	case Z8036_PB_IVR:
		val = get_port_vector(d, Z8036_PORT_B, mie);
		break;
	case Z8036_CT_IVR:
		val = get_timer_vector(d, mie);
		break;
	case Z8036_PC_DPP:
	case Z8036_PC_DDR:
	case Z8036_PC_SIOC:
		val = (uint8_t) (0xf0 | (d->reg[reg] & 0x0f));
		break;
	case Z8036_PA_DATA:
		d->input[Z8036_PORT_A] = read_port_input(d, Z8036_PORT_A);
		val = (uint8_t) ((d->output[Z8036_PORT_A] & ~d->reg[Z8036_PA_DDR]) |
		    (d->input[Z8036_PORT_A] & d->reg[Z8036_PA_DDR]));
		val ^= d->reg[Z8036_PA_DPP];
		break;
	case Z8036_PB_DATA:
		d->input[Z8036_PORT_B] = read_port_input(d, Z8036_PORT_B);
		val = (uint8_t) ((d->output[Z8036_PORT_B] & ~d->reg[Z8036_PB_DDR]) |
		    (d->input[Z8036_PORT_B] & d->reg[Z8036_PB_DDR]));
		val ^= d->reg[Z8036_PB_DPP];
		break;
	case Z8036_PC_DATA:
		d->input[Z8036_PORT_C] = read_port_input(d, Z8036_PORT_C);
		val = (uint8_t) ((d->output[Z8036_PORT_C] & ~d->reg[Z8036_PC_DDR]) |
		    (d->input[Z8036_PORT_C] & d->reg[Z8036_PC_DDR]));
		val = (uint8_t) (0xf0 | ((val ^ d->reg[Z8036_PC_DPP]) & 0x0f));
		break;
	case Z8036_CT1_CUR_MSB:
	case Z8036_CT2_CUR_MSB:
	case Z8036_CT3_CUR_MSB: {
		int id = (reg - Z8036_CT1_CUR_MSB) >> 1;
		if (d->reg[Z8036_CT1_CSR + id] & CTCS_RCC)
			val = d->reg[reg];
		else
			val = (uint8_t) (d->counter[id] >> 8);
		break;
	}
	case Z8036_CT1_CUR_LSB:
	case Z8036_CT2_CUR_LSB:
	case Z8036_CT3_CUR_LSB: {
		int id = (reg - Z8036_CT1_CUR_MSB) >> 1;
		if (d->reg[Z8036_CT1_CSR + id] & CTCS_RCC)
			val = d->reg[reg];
		else
			val = (uint8_t) (d->counter[id] & 0xff);
		d->reg[Z8036_CT1_CSR + id] &= ~CTCS_RCC;
		break;
	}
	case Z8036_CVR:
		val = get_current_vector(d);
		break;
	default:
		val = d->reg[reg];
		break;
	}

	return val;
}

void dev_z8036_write_reg(struct z8036_data *d, int reg, uint8_t data)
{
	if (reg < 0 || reg >= Z8036_NREGS)
		return;

	sync_counters(d);

	/*  While RESET is asserted in MICR, only MICR writes take effect:  */
	if ((d->reg[Z8036_MICR] & MICR_RESET) && reg != Z8036_MICR)
		return;

	switch (reg) {
	case Z8036_MICR:
		if (data & MICR_RESET) {
			dev_z8036_reset(d);
		} else {
			d->reg[reg] = data;
			check_interrupt(d);
		}
		break;

	case Z8036_MCCR: {
		int id;
		d->reg[reg] = data;
		for (id = 0; id < 3; id++) {
			if (!counter_enabled(d, id)) {
				d->reg[Z8036_CT1_CSR + id] &= ~(CTCS_RCC | CTCS_CIP);
				d->load_pending[id] = false;
			}
		}
		schedule_next_event(d);
		break;
	}

	case Z8036_PC_DPP:
	case Z8036_PC_DDR:
	case Z8036_PC_SIOC:
		d->reg[reg] = data & 0x0f;
		break;

	case Z8036_PA_CSR:
	case Z8036_PB_CSR: {
		int port = reg - Z8036_PA_CSR;
		switch (data >> 5) {
		case IC_CLEAR_IP_IUS: d->reg[reg] &= ~(PCS_IP | PCS_IUS); break;
		case IC_SET_IUS:      d->reg[reg] |= PCS_IUS; break;
		case IC_CLEAR_IUS:    d->reg[reg] &= ~PCS_IUS; break;
		case IC_SET_IP:       d->reg[reg] |= PCS_IP; break;
		case IC_CLEAR_IP:     d->reg[reg] &= ~PCS_IP; break;
		case IC_SET_IE:       d->reg[reg] |= PCS_IE; break;
		case IC_CLEAR_IE:     d->reg[reg] &= ~PCS_IE; break;
		}
		d->reg[reg] = (uint8_t) ((d->reg[reg] & ~PCS_IOE) | (data & PCS_IOE));
		match_pattern(d, port);
		check_interrupt(d);
		break;
	}

	case Z8036_CT1_CSR:
	case Z8036_CT2_CSR:
	case Z8036_CT3_CSR: {
		int id = reg - Z8036_CT1_CSR;
		int cmd = data >> 5;
		switch (cmd) {
		case IC_CLEAR_IP_IUS: d->reg[reg] &= ~(CTCS_IP | CTCS_ERR | CTCS_IUS); break;
		case IC_SET_IUS:      d->reg[reg] |= CTCS_IUS; break;
		case IC_CLEAR_IUS:    d->reg[reg] &= ~CTCS_IUS; break;
		case IC_SET_IP:       d->reg[reg] |= CTCS_IP; break;
		case IC_CLEAR_IP:     d->reg[reg] &= ~(CTCS_IP | CTCS_ERR); break;
		case IC_SET_IE:       d->reg[reg] |= CTCS_IE; break;
		case IC_CLEAR_IE:     d->reg[reg] &= ~CTCS_IE; break;
		}
		if (d->counter_error[id] &&
		    (cmd == IC_CLEAR_IP_IUS || cmd == IC_CLEAR_IP)) {
			d->reg[reg] |= CTCS_IP | CTCS_ERR;
			d->counter_error[id] = false;
		}
		d->reg[reg] = (uint8_t) ((d->reg[reg] & ~CTCS_GCB) | (data & CTCS_GCB));
		if (data & CTCS_TCB)
			trigger_counter(d, id);
		if (d->load_pending[id] && counter_gated(d, id))
			d->reg[reg] |= CTCS_CIP;
		if (counter_enabled(d, id) && (data & CTCS_RCC)) {
			d->reg[reg] |= CTCS_RCC;
			d->reg[Z8036_CT1_CUR_MSB + id * 2] = (uint8_t) (d->counter[id] >> 8);
			d->reg[Z8036_CT1_CUR_LSB + id * 2] = (uint8_t) (d->counter[id] & 0xff);
		}
		check_interrupt(d);
		schedule_next_event(d);
		break;
	}

	case Z8036_PA_DATA:
		d->output[Z8036_PORT_A] = data;
		write_port_output(d, Z8036_PORT_A,
		    (uint8_t) (data ^ d->reg[Z8036_PA_DPP]));
		match_pattern(d, Z8036_PORT_A);
		check_interrupt(d);
		break;

	case Z8036_PB_DATA:
		d->output[Z8036_PORT_B] = data;
		write_port_output(d, Z8036_PORT_B,
		    (uint8_t) (data ^ d->reg[Z8036_PB_DPP]));
		match_pattern(d, Z8036_PORT_B);
		check_interrupt(d);
		break;

	case Z8036_PC_DATA: {
		/*  Bits 7..4 are write-protect masks for bits 3..0 (0 = allow write).  */
		uint8_t mask = (uint8_t) ((data & 0xf0) | (data >> 4));
		d->output[Z8036_PORT_C] = (uint8_t) ((d->output[Z8036_PORT_C] & mask) |
		    ((data & 0x0f) & (uint8_t) (~mask)));
		write_port_output(d, Z8036_PORT_C,
		    (uint8_t) ((d->output[Z8036_PORT_C] ^ d->reg[Z8036_PC_DPP]) & 0x0f));
		break;
	}

	case Z8036_CT1_MODE:
	case Z8036_CT2_MODE:
	case Z8036_CT3_MODE:
		d->reg[reg] = data;
		schedule_next_event(d);
		break;

	case Z8036_PA_PM:
	case Z8036_PB_PM:
		d->reg[reg] = data;
		match_pattern(d, (reg == Z8036_PB_PM) ? Z8036_PORT_B : Z8036_PORT_A);
		check_interrupt(d);
		break;

	default:
		d->reg[reg] = data;
		break;
	}
}

void dev_z8036_set_port_bit(struct z8036_data *d, int port, int bit, int state)
{
	uint8_t mask;
	uint8_t old_in, new_in;

	if (port < 0 || port > 2 || bit < 0 || bit > 7)
		return;

	mask = (uint8_t) (1U << bit);
	old_in = d->input[port];
	if (state)
		new_in = (uint8_t) (old_in | mask);
	else
		new_in = (uint8_t) (old_in & ~mask);
	d->input[port] = new_in;

	if (port == Z8036_PORT_A || port == Z8036_PORT_B) {
		int base = Z8036_PA_MODE + port * 8;
		uint8_t ddr = d->reg[base + 3];
		if (!(ddr & mask))
			return;

		/*  Handle transition-triggered bits if configured:  */
		if ((d->reg[base + 7] & mask) && (d->reg[base + 6] & mask) &&
		    ((old_in ^ new_in) & mask)) {
			uint8_t dpp = d->reg[base + 2];
			uint8_t pp = d->reg[base + 5];
			int cur = ((new_in ^ dpp) & mask) != 0;
			int want = (pp & mask) != 0;
			if (cur == want) {
				d->match[port] |= mask;
				d->reg[Z8036_PA_CSR + port] |= PCS_PMF | PCS_IP;
				check_interrupt(d);
			}
		}

		match_pattern(d, port);
	}
}

int dev_z8036_irq_asserted(const struct z8036_data *d)
{
	return d->irq_asserted;
}

static int dev_z8036_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct z8036_data *d = (struct z8036_data *) extra;
	int reg = (int) (relative_addr / d->stride);

	(void) mem;

	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		dev_z8036_write_reg(d, reg, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = dev_z8036_read_reg(d, reg);
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}

uint8_t dev_z8536_read_port(struct z8036_data *d, int port_idx)
{
	switch (port_idx & 3) {
	case 0:
		return dev_z8036_read_reg(d, Z8036_PC_DATA);
	case 1:
		return dev_z8036_read_reg(d, Z8036_PB_DATA);
	case 2:
		return dev_z8036_read_reg(d, Z8036_PA_DATA);
	default:	/*  Control register (multiplexed)  */
		if (d->z8536_state == 2) {
			uint8_t v = dev_z8036_read_reg(d, d->z8536_ptr);
			d->z8536_state = 1;
			return v;
		}
		if (d->z8536_state == 1)
			return dev_z8036_read_reg(d, d->z8536_ptr);
		/*  In RESET (0): returns MICR, state unchanged.  */
		return dev_z8036_read_reg(d, Z8036_MICR);
	}
}

void dev_z8536_write_port(struct z8036_data *d, int port_idx, uint8_t data)
{
	switch (port_idx & 3) {
	case 0:
		dev_z8036_write_reg(d, Z8036_PC_DATA, data);
		break;
	case 1:
		dev_z8036_write_reg(d, Z8036_PB_DATA, data);
		break;
	case 2:
		dev_z8036_write_reg(d, Z8036_PA_DATA, data);
		break;
	default:	/*  Control register (multiplexed)  */
		if (d->z8536_state == 0) {
			if (!(data & MICR_RESET)) {
				dev_z8036_write_reg(d, Z8036_MICR, data);
				d->z8536_state = 1;
			}
		} else if (d->z8536_state == 1) {
			d->z8536_ptr = data & 0x3f;
			d->z8536_state = 2;
		} else {
			dev_z8036_write_reg(d, d->z8536_ptr, data);
			if (d->z8536_ptr == Z8036_MICR && (data & MICR_RESET))
				d->z8536_state = 0;
			else
				d->z8536_state = 1;
		}
		break;
	}
}

static int dev_z8536_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct z8036_data *d = (struct z8036_data *) extra;
	int port_idx = (int) (relative_addr / d->stride);

	(void) mem;

	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		dev_z8536_write_port(d, port_idx, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = dev_z8536_read_port(d, port_idx);
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}

static struct z8036_data *z8036_alloc(struct machine *machine, const char *name,
	unsigned int stride, uint32_t pclk_hz, uint32_t cpu_hz,
	const struct z8036_callbacks *cb, bool is_z8536)
{
	struct z8036_data *d;
	uint64_t tick_hz;

	CHECK_ALLOCATION(d = (struct z8036_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->name = strdup(name != NULL ? name : (is_z8536 ? "z8536" : "z8036"));
	d->stride = stride > 0 ? stride : 1;
	d->is_z8536 = is_z8536;

	tick_hz = pclk_hz / 2;
	if (tick_hz == 0)
		tick_hz = 1;
	d->instrs_per_tick = cpu_hz / tick_hz;
	if (d->instrs_per_tick == 0)
		d->instrs_per_tick = 1;

	if (cb != NULL)
		d->cb = *cb;

	dev_z8036_reset(d);
	return d;
}

struct z8036_data *dev_z8036_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, uint32_t pclk_hz,
	uint32_t cpu_hz, const struct z8036_callbacks *cb)
{
	struct z8036_data *d = z8036_alloc(machine, name, stride, pclk_hz,
	    cpu_hz, cb, false);

	if (machine != NULL && machine->memory != NULL) {
		memory_device_register(machine->memory, d->name, baseaddr,
		    (uint64_t) Z8036_NREGS * d->stride, dev_z8036_access, d,
		    DM_DEFAULT, NULL);
	}

	return d;
}

struct z8036_data *dev_z8536_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, uint32_t pclk_hz,
	uint32_t cpu_hz, const struct z8036_callbacks *cb)
{
	struct z8036_data *d = z8036_alloc(machine, name, stride, pclk_hz,
	    cpu_hz, cb, true);

	if (machine != NULL && machine->memory != NULL) {
		memory_device_register(machine->memory, d->name, baseaddr,
		    (uint64_t) 4 * d->stride, dev_z8536_access, d,
		    DM_DEFAULT, NULL);
	}

	return d;
}
