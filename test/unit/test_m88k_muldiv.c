/*
 *  Unit test of the M88K integer multiply and divide instructions and their
 *  exceptions (src/cpus/cpu_m88k_instr.c). mulu.d, muls, and divu.d are MC88110
 *  instructions; the MC88100 executes them as mul and divu. Also ext, and bb1 with
 *  bit 31, on both.
 *
 *  The page and section numbers are those of the MC88110 Second Generation RISC
 *  Microprocessor User's Manual (1991) and, where noted, of the MC88100 RISC
 *  Microprocessor User's Manual (2nd edition, 1990).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000

#define	BR_SELF		0xc0000000
#define	REG(d,s1,func,s2)	((0x3du << 26) | ((uint32_t)(d) << 21) | \
				    ((s1) << 16) | (func) | (s2))
#define	DIVU		0x6800
#define	DIVU_D		0x6900
#define	MUL		0x6c00
#define	MULU_D		0x6d00
#define	MULS		0x6e00
#define	DIV		0x7800
#define	CMP		0x7c00
#define	EXT		0x9000

/*  With b as a 16-bit immediate operand instead of register s2:  */
#define	IMM(op)		((op) << 16)
#define	DIVU_IMM	IMM(0x1a)
#define	MUL_IMM		IMM(0x1b)
#define	DIV_IMM		IMM(0x1e)
#define	BB1		IMM(0x36)
#define	IMMWORD(d,s1,func,imm)	(((uint32_t)(func) << 10) | \
				    ((uint32_t)(d) << 21) | ((s1) << 16) | (imm))

#define	PSR		M88K_PSR_IND
#define	SFD1		M88K_PSR_SFD1

#define	OVERFLOW	M88K_EXCEPTION_INTEGER_OVERFLOW
#define	DIVIDE		M88K_EXCEPTION_ILLEGAL_INTEGER_DIVIDE
#define	UNIMPL		M88K_EXCEPTION_UNIMPLEMENTED_OPCODE
#define	SFU1		M88K_EXCEPTION_SFU1_PRECISE

/*  The initial value of register n, if it isn't an operand:  */
#define	OLD(n)		((n) == 0 ? 0 : 0x01010101 * (uint32_t) (n))

extern struct settings *global_settings;

static struct cpu *cpu;

/*  Rows for both CPUs. ext takes a signed bit field: s2 is (width << 5) + offset.
    (MC88100 manual, 2nd ed., chapter 3.) bb1 tests bit d, and branches to the next
    instruction here.  */
#define	BOTH_CPUS							\
	{ "ext neg.", 6, 2, EXT, 4, { 0x00000f00 }, (4 << 5) + 8, PSR, 0, \
	    1, { -1u } },						\
	{ "ext pos.", 6, 2, EXT, 4, { 0xfffff7ff }, (4 << 5) + 8, PSR, 0, \
	    1, { 7 } },							\
	{ "ext 1 bit", 6, 2, EXT, 4, { 1 }, 1 << 5, PSR, 0,		\
	    1, { -1u } },						\
	{ "ext width 32", 6, 2, EXT, 4, { 0x80000000 }, 4, PSR, 0,	\
	    1, { 0xf8000000 } },					\
	{ "bb1 bit 31", 31, 2, BB1, 0, { 0x80000000 }, 1, PSR, 0,	\
	    0, { 0 } }

struct test {
	const char	*name;
	int		d, s1, func, s2;
	uint32_t	a[2];		/*  s1, or s1:s1+1  */
	uint32_t	b;		/*  s2, or the immediate operand  */
	uint32_t	psr;
	int		vector;		/*  or 0, and then:  */
	int		n_results;	/*  registers written, from rd  */
	uint32_t	result[2];
};

static const struct test tests_88110[] = {
	BOTH_CPUS,

	/*  The high word is in the first register (2.3.2, 10-59):  */
	{ "mulu.d", 6, 2, MULU_D, 4, { 0x10000001 }, 0x10, PSR, 0,
	    2, { 1, 0x10 } },
	{ "mulu.d max", 6, 2, MULU_D, 4, { 0xffffffff }, 0xffffffff, PSR, 0,
	    2, { 0xfffffffe, 1 } },
	{ "mulu.d unsigned", 6, 2, MULU_D, 4, { 0x80000000 }, 2, PSR, 0,
	    2, { 1, 0 } },
	{ "mulu.d by r0", 6, 2, MULU_D, 0, { 0xffffffff }, 0, PSR, 0,
	    2, { 0, 0 } },
	{ "mulu.d d=s1", 2, 2, MULU_D, 4, { 0x12345678 }, 0x9abcdef0, PSR, 0,
	    2, { 0x0b00ea4e, 0x242d2080 } },
	{ "mulu.d d=s2", 4, 2, MULU_D, 4, { 0x12345678 }, 0x9abcdef0, PSR, 0,
	    2, { 0x0b00ea4e, 0x242d2080 } },
	{ "mulu.d d+1=s2", 4, 2, MULU_D, 5, { 0x12345678 }, 0x9abcdef0, PSR, 0,
	    2, { 0x0b00ea4e, 0x242d2080 } },
	{ "mulu.d r30", 30, 2, MULU_D, 4, { 0x10000001 }, 0x10, PSR, 0,
	    2, { 1, 0x10 } },

	/*  r0 isn't modified (2.2.2), but r1 is an ordinary register:  */
	{ "mulu.d r0", 0, 2, MULU_D, 4, { 0x10000001 }, 0x10, PSR, 0,
	    2, { 0, 0x10 } },

	/*  Pairs must be even-numbered (2.3.2):  */
	{ "mulu.d odd", 7, 2, MULU_D, 4, { 3 }, 4, PSR, UNIMPL, 0, { 0 } },
	{ "mulu.d r31", 31, 2, MULU_D, 4, { 3 }, 4, PSR, UNIMPL, 0, { 0 } },

	/*  No exception when SFU1 is disabled (10-59):  */
	{ "mulu.d SFD1", 6, 2, MULU_D, 4, { 0x10000001 }, 0x10, PSR | SFD1, 0,
	    2, { 1, 0x10 } },

	/*  Overflow if the product isn't a signed 32-bit number; the
	    destination is unchanged then (7.5.2.5, 10-58):  */
	{ "muls", 6, 2, MULS, 4, { -7u }, 6, PSR, 0, 1, { -42u } },
	{ "muls odd", 7, 2, MULS, 4, { -7u }, -6u, PSR, 0, 1, { 42 } },
	{ "muls max", 6, 2, MULS, 4, { 0x7fffffff }, 1, PSR, 0,
	    1, { 0x7fffffff } },
	{ "muls min", 6, 2, MULS, 4, { 0x40000000 }, -2u, PSR, 0,
	    1, { 0x80000000 } },
	{ "muls 2^31", 6, 2, MULS, 4, { 0x40000000 }, 2, PSR, OVERFLOW,
	    0, { 0 } },
	{ "muls -min", 6, 2, MULS, 4, { 0x80000000 }, -1u, PSR, OVERFLOW,
	    0, { 0 } },
	{ "muls min-1", 6, 2, MULS, 4, { 0x2aaaaaab }, -3u, PSR, OVERFLOW,
	    0, { 0 } },
	{ "muls 2^32", 6, 2, MULS, 4, { 0x10000 }, 0x10000, PSR, OVERFLOW,
	    0, { 0 } },
	{ "muls min^2", 6, 2, MULS, 4, { 0x80000000 }, 0x80000000, PSR,
	    OVERFLOW, 0, { 0 } },
	{ "muls r0", 0, 2, MULS, 4, { 3 }, 4, PSR, 0, 0, { 0 } },
	{ "muls r0 overflow", 0, 2, MULS, 4, { 0x10000 }, 0x10000, PSR,
	    OVERFLOW, 0, { 0 } },
	{ "muls SFD1", 6, 2, MULS, 4, { -7u }, 6, PSR | SFD1, 0,
	    1, { -42u } },

	/*  Both the dividend and the quotient are pairs (10-16):  */
	{ "divu.d", 6, 2, DIVU_D, 4, { 0xfffffffe, 1 }, 0xffffffff, PSR, 0,
	    2, { 0, 0xffffffff } },
	{ "divu.d 64-bit", 6, 2, DIVU_D, 4, { 0xffffffff, 0xffffffff }, 2, PSR,
	    0, 2, { 0x7fffffff, 0xffffffff } },
	{ "divu.d d=s1", 2, 2, DIVU_D, 4, { 7, 0 }, 0x10, PSR, 0,
	    2, { 0, 0x70000000 } },
	{ "divu.d d=s2", 4, 2, DIVU_D, 4, { 7, 0 }, 2, PSR, 0,
	    2, { 3, 0x80000000 } },
	{ "divu.d r0", 0, 2, DIVU_D, 4, { 7, 0 }, 2, PSR, 0,
	    2, { 0, 0x80000000 } },
	{ "divu.d by 0", 6, 2, DIVU_D, 4, { 7, 0 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "divu.d odd d", 7, 2, DIVU_D, 4, { 7, 0 }, 2, PSR, UNIMPL, 0, { 0 } },
	{ "divu.d odd s1", 6, 3, DIVU_D, 8, { 7, 0 }, 2, PSR, UNIMPL,
	    0, { 0 } },
	{ "divu.d SFD1", 6, 2, DIVU_D, 4, { 7, 0 }, 2, PSR | SFD1, 0,
	    2, { 3, 0x80000000 } },

	/*  Signed; called divs in the manual (10-15). The only overflow is the
	    lowest number divided by -1:  */
	{ "div", 6, 2, DIV, 4, { -43u }, 6, PSR, 0, 1, { -7u } },
	{ "div by neg.", 6, 2, DIV, 4, { 43 }, -6u, PSR, 0, 1, { -7u } },
	{ "div neg. by neg.", 6, 2, DIV, 4, { -43u }, -6u, PSR, 0, 1, { 7 } },
	{ "div min by 1", 6, 2, DIV, 4, { 0x80000000 }, 1, PSR, 0,
	    1, { 0x80000000 } },
	{ "div -max by -1", 6, 2, DIV, 4, { 0x80000001 }, -1u, PSR, 0,
	    1, { 0x7fffffff } },
	{ "div min by -1", 6, 2, DIV, 4, { 0x80000000 }, -1u, PSR, OVERFLOW,
	    0, { 0 } },
	{ "div r0 min by -1", 0, 2, DIV, 4, { 0x80000000 }, -1u, PSR, OVERFLOW,
	    0, { 0 } },
	{ "div by 0", 6, 2, DIV, 4, { 0x80000000 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "div imm", 6, 2, DIV_IMM, 0, { -43u }, 6, PSR, 0, 1, { -7u } },
	{ "div imm min", 6, 2, DIV_IMM, 0, { 0x80000000 }, 0xffff, PSR, 0,
	    1, { -32768u } },
	{ "div imm by 0", 6, 2, DIV_IMM, 0, { 7 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "div imm r0", 0, 2, DIV_IMM, 0, { -43u }, 6, PSR, 0, 0, { 0 } },
	{ "div imm r0 by 0", 0, 2, DIV_IMM, 0, { 7 }, 0, PSR, DIVIDE,
	    0, { 0 } },
	{ "divu imm r0 by 0", 0, 2, DIVU_IMM, 0, { 7 }, 0, PSR, DIVIDE,
	    0, { 0 } },
	{ "divu imm r0 SFD1", 0, 2, DIVU_IMM, 0, { 7 }, 2, PSR | SFD1, 0,
	    0, { 0 } },

	/*  Unlike on the MC88100, SFU1 isn't needed (10-15, 10-16, 10-59):  */
	{ "mul SFD1", 6, 2, MUL, 4, { 3 }, 4, PSR | SFD1, 0, 1, { 12 } },
	{ "mul imm SFD1", 6, 2, MUL_IMM, 0, { 3 }, 4, PSR | SFD1, 0,
	    1, { 12 } },
	{ "mul imm r0 SFD1", 0, 2, MUL_IMM, 0, { 3 }, 4, PSR | SFD1, 0,
	    0, { 0 } },
	{ "divu SFD1", 6, 2, DIVU, 4, { -1u }, 2, PSR | SFD1, 0,
	    1, { 0x7fffffff } },
	{ "divu by 0 SFD1", 6, 2, DIVU, 4, { 7 }, 0, PSR | SFD1, DIVIDE,
	    0, { 0 } },
	{ "divu imm SFD1", 6, 2, DIVU_IMM, 0, { -1u }, 2, PSR | SFD1, 0,
	    1, { 0x7fffffff } },
	{ "div SFD1", 6, 2, DIV, 4, { -7u }, 2, PSR | SFD1, 0, 1, { -3u } },
	{ "div imm SFD1", 6, 2, DIV_IMM, 0, { -7u }, 2, PSR | SFD1, 0,
	    1, { -3u } },

	/*  Unlike on the MC88100, these bits are decoded (10-14 to 10-16,
	    10-58, 10-59):  */
	{ "divu 0x6a", 6, 2, 0x6a00, 4, { 7 }, 2, PSR, UNIMPL, 0, { 0 } },
	{ "mul 0x6f", 6, 2, 0x6f00, 4, { 7 }, 2, PSR, UNIMPL, 0, { 0 } },
	{ "div 0x79", 6, 2, 0x7900, 4, { 7 }, 2, PSR, UNIMPL, 0, { 0 } },
	{ "cmp 0x7d", 6, 2, 0x7d00, 4, { 7 }, 2, PSR, UNIMPL, 0, { 0 } },
};

static const struct test tests_88100[] = {
	BOTH_CPUS,

	{ "mul", 6, 2, MUL, 4, { 0x10000001 }, 0x11, PSR, 0,
	    1, { 0x10000011 } },
	{ "divu", 6, 2, DIVU, 4, { 7, 0 }, 2, PSR, 0, 1, { 3 } },

	/*  Bits 9 and 8 of mul and divu aren't decoded (MC88100 manual, table
	    3-9), so these are mul and divu, with a single register as the
	    destination, which may be odd, and no overflow exception:  */
	{ "mulu.d", 6, 2, MULU_D, 4, { 0x10000001 }, 0x11, PSR, 0,
	    1, { 0x10000011 } },
	{ "mulu.d odd", 7, 2, MULU_D, 4, { 3 }, 4, PSR, 0, 1, { 12 } },
	{ "mulu.d r0", 0, 2, MULU_D, 4, { 3 }, 4, PSR, 0, 0, { 0 } },
	{ "mulu.d SFD1", 6, 2, MULU_D, 4, { 3 }, 4, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "muls", 6, 2, MULS, 4, { -7u }, 6, PSR, 0, 1, { -42u } },
	{ "muls 2^32", 6, 2, MULS, 4, { 0x10000 }, 0x10000, PSR, 0,
	    1, { 0 } },
	{ "muls SFD1", 6, 2, MULS, 4, { 3 }, 4, PSR | SFD1, SFU1, 0, { 0 } },
	{ "divu.d", 6, 2, DIVU_D, 4, { 7, 1 }, 2, PSR, 0, 1, { 3 } },
	{ "divu.d by 0", 6, 2, DIVU_D, 4, { 7, 1 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "divu.d SFD1", 6, 2, DIVU_D, 4, { 7, 1 }, 2, PSR | SFD1, SFU1,
	    0, { 0 } },

	/*  The same for the others:  */
	{ "divu 0x6a", 6, 2, 0x6a00, 4, { -1u }, 2, PSR, 0,
	    1, { 0x7fffffff } },
	{ "divu 0x6b", 7, 2, 0x6b00, 4, { -1u }, 2, PSR, 0,
	    1, { 0x7fffffff } },
	{ "divu 0x6b by 0", 6, 2, 0x6b00, 4, { 7 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "mul 0x6f", 6, 2, 0x6f00, 4, { 3 }, 4, PSR, 0, 1, { 12 } },
	{ "div 0x79", 6, 2, 0x7900, 4, { 7 }, 2, PSR, 0, 1, { 3 } },
	{ "div 0x7a", 6, 2, 0x7a00, 4, { 7 }, 2, PSR, 0, 1, { 3 } },
	{ "div 0x7b", 6, 2, 0x7b00, 4, { 7 }, 2, PSR, 0, 1, { 3 } },
	{ "div 0x7b r0 by 0", 0, 2, 0x7b00, 4, { 7 }, 0, PSR, DIVIDE,
	    0, { 0 } },
	{ "cmp", 6, 2, CMP, 4, { 7 }, 2, PSR, 0, 1, { 0x998 } },
	{ "cmp 0x7d", 6, 2, 0x7d00, 4, { 7 }, 2, PSR, 0, 1, { 0x998 } },
	{ "cmp 0x7e", 6, 2, 0x7e00, 4, { 7 }, 2, PSR, 0, 1, { 0x998 } },
	{ "cmp 0x7f", 6, 2, 0x7f00, 4, { 7 }, 2, PSR, 0, 1, { 0x998 } },
	{ "cmp 0x7f r0", 0, 2, 0x7f00, 4, { 7 }, 2, PSR, 0, 0, { 0 } },

	/*  A negative operand of div causes an integer divide exception, so
	    there is no overflow (MC88100 manual, 6.8.3 and page 3-42). The
	    immediate operand is never negative.  */
	{ "div", 6, 2, DIV, 4, { 0x7fffffff }, 2, PSR, 0, 1, { 0x3fffffff } },
	{ "div max", 6, 2, DIV, 4, { 7 }, 0x7fffffff, PSR, 0, 1, { 0 } },
	{ "div min by -1", 6, 2, DIV, 4, { 0x80000000 }, -1u, PSR, DIVIDE,
	    0, { 0 } },
	{ "div neg.", 6, 2, DIV, 4, { -42u }, 6, PSR, DIVIDE, 0, { 0 } },
	{ "div by neg.", 6, 2, DIV, 4, { 42 }, -6u, PSR, DIVIDE, 0, { 0 } },
	{ "div neg. by neg.", 6, 2, DIV, 4, { -42u }, -6u, PSR, DIVIDE,
	    0, { 0 } },
	{ "div 0 by neg.", 6, 2, DIV, 4, { 0 }, -6u, PSR, DIVIDE, 0, { 0 } },
	{ "div r0 neg.", 0, 2, DIV, 4, { -42u }, 6, PSR, DIVIDE, 0, { 0 } },
	{ "div by 0", 31, 2, DIV, 4, { 42 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "div imm", 6, 2, DIV_IMM, 0, { 0x7fffffff }, 0xffff, PSR, 0,
	    1, { 0x8000 } },
	{ "div imm neg.", 6, 2, DIV_IMM, 0, { -42u }, 6, PSR, DIVIDE,
	    0, { 0 } },
	{ "div imm by 0", 6, 2, DIV_IMM, 0, { 42 }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "divu neg.", 6, 2, DIVU, 4, { -1u }, -1u, PSR, 0, 1, { 1 } },
	{ "divu by 0", 6, 2, DIVU, 4, { -1u }, 0, PSR, DIVIDE, 0, { 0 } },
	{ "divu imm by 0", 6, 2, DIVU_IMM, 0, { 42 }, 0, PSR, DIVIDE,
	    0, { 0 } },

	/*  These exceptions don't depend on the destination:  */
	{ "mul imm r0", 0, 2, MUL_IMM, 0, { 42 }, 6, PSR, 0, 0, { 0 } },
	{ "div imm r0", 0, 2, DIV_IMM, 0, { 42 }, 6, PSR, 0, 0, { 0 } },
	{ "div imm r0 neg.", 0, 2, DIV_IMM, 0, { -42u }, 6, PSR, DIVIDE,
	    0, { 0 } },
	{ "div imm r0 by 0", 0, 2, DIV_IMM, 0, { 42 }, 0, PSR, DIVIDE,
	    0, { 0 } },
	{ "divu imm r0", 0, 2, DIVU_IMM, 0, { -1u }, 6, PSR, 0, 0, { 0 } },
	{ "divu imm r0 by 0", 0, 2, DIVU_IMM, 0, { 42 }, 0, PSR, DIVIDE,
	    0, { 0 } },

	/*  If SFU1 is disabled, that exception comes first (6.8.4.1):  */
	{ "mul SFD1", 6, 2, MUL, 4, { 3 }, 4, PSR | SFD1, SFU1, 0, { 0 } },
	{ "mul imm SFD1", 6, 2, MUL_IMM, 0, { 3 }, 4, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "mul r0 SFD1", 0, 2, MUL, 4, { 3 }, 4, PSR | SFD1, SFU1, 0, { 0 } },
	{ "mul imm r0 SFD1", 0, 2, MUL_IMM, 0, { 3 }, 4, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "divu SFD1", 6, 2, DIVU, 4, { 7 }, 2, PSR | SFD1, SFU1, 0, { 0 } },
	{ "divu imm SFD1", 6, 2, DIVU_IMM, 0, { 7 }, 2, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "div SFD1", 6, 2, DIV, 4, { -7u }, 0, PSR | SFD1, SFU1, 0, { 0 } },
	{ "div imm SFD1", 6, 2, DIV_IMM, 0, { -7u }, 0, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "divu imm r0 SFD1", 0, 2, DIVU_IMM, 0, { 7 }, 2, PSR | SFD1, SFU1,
	    0, { 0 } },
	{ "div imm r0 SFD1", 0, 2, DIV_IMM, 0, { 7 }, 2, PSR | SFD1, SFU1,
	    0, { 0 } },
};

#define	N(tests)	(sizeof(tests) / sizeof(tests[0]))


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void run_test(const struct test *t)
{
	uint32_t *r = cpu->cd.m88k.r, *cr = cpu->cd.m88k.cr;
	uint32_t *fcr = cpu->cd.m88k.fcr;
	uint32_t expected[N_M88K_REGS];
	int i, failed = unit_n_failed;

	for (i = 0; i < N_M88K_REGS; i++)
		r[i] = OLD(i);
	r[t->s1] = t->a[0];
	if (t->func == DIVU_D)
		r[t->s1 + 1] = t->a[1];
	if (t->s2 != 0)
		r[t->s2] = t->b;

	memcpy(expected, r, sizeof(expected));
	for (i = 0; i < t->n_results; i++)
		expected[t->d + i] = t->result[i];

	cr[M88K_CR_PSR] = t->psr;
	cr[M88K_CR_VBR] = VBR;
	cr[M88K_CR_SXIP] = cr[M88K_CR_SNIP] = cr[M88K_CR_SFIP] = 0;
	memset(fcr, 0, 9 * sizeof(fcr[0]));
	put(CODE, t->func > 0xffff ? IMMWORD(t->d, t->s1, t->func, t->b) :
	    REG(t->d, t->s1, t->func, t->s2));
	put(CODE + 4, BR_SELF);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = CODE;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);

	if (t->vector != 0) {
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * t->vector);
		CHECK_EQ(cr[M88K_CR_EPSR], t->psr);
		CHECK_EQ(cr[M88K_CR_SXIP] & ~3, CODE);
		if (cpu->cd.m88k.cpu_type.type == 88100) {
			CHECK_EQ(cr[M88K_CR_SNIP] & ~3, CODE + 4);
			CHECK_EQ(cr[M88K_CR_SFIP] & ~3, CODE + 8);
		}

		/*  FPLS1, FPLS2, and FPPT have the operands and the number of
		    the destination register (MC88100 manual, 6.8.3):  */
		if (t->vector == DIVIDE && cpu->cd.m88k.cpu_type.type == 88100) {
			CHECK_EQ(fcr[2], t->a[0]);
			CHECK_EQ(fcr[4], t->b);
			CHECK_EQ(fcr[5] & 31, t->d);
		}
	} else {
		CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
		CHECK_EQ(cr[M88K_CR_PSR], t->psr);
	}

	/*  Also those which should be unchanged, and the zero register after
	    r31 (see cpu_m88k.h):  */
	for (i = 0; i < N_M88K_REGS; i++)
		CHECK_EQ(r[i], expected[i]);
	CHECK_EQ(r[N_M88K_REGS], 0);

	if (unit_n_failed != failed)
		printf("    ^ %s on the %s\n", t->name, cpu->name);
}


static void test_cpu(const char *cpu_name, const struct test *tests, size_t n)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	size_t i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return;
	}
	m->cpu_name = strdup(cpu_name);

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return;
	}
	cpu = m->cpus[0];

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);

	for (i = 0; i < n; i++)
		run_test(&tests[i]);
}


/*
 *  Only one machine can be set up in a process (without a configuration file).
 *  The emulator may also crash, so each CPU is tested in a process of its own.
 */
static void test_cpu_in_child(const char *cpu_name, const struct test *tests,
	size_t n)
{
	pid_t pid;
	int status = 0;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		test_cpu(cpu_name, tests, n);
		exit(unit_result());
	}

	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK_EQ(WIFSIGNALED(status) ? WTERMSIG(status) : 0, 0);
	CHECK_EQ(WIFEXITED(status) ? WEXITSTATUS(status) : 0, 0);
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

	test_cpu_in_child("88110", tests_88110, N(tests_88110));
	test_cpu_in_child("88100", tests_88100, N(tests_88100));

	return unit_result();
}
