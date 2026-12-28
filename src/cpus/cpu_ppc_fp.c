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
 *  PowerPC floating-point arithmetic.
 *
 *  This file is included from cpu_ppc.c.
 *
 *  The results, and the FPSCR, are calculated with integers, so neither the
 *  host's rounding mode nor its exception flags are used. The host couldn't tell
 *  everything anyway: a PowerPC has the FR bit, detects underflow before
 *  rounding, and delivers a scaled result if overflow or underflow exceptions
 *  are enabled.
 *
 *  The sources are the PowerPC Programming Environments Manual, 64-bit edition
 *  (IBM, version 3.0, 2005), sections 3.3 and C.4 to C.7. (Table 3-12 in the
 *  32-bit edition has the two columns of FPRF exchanged.)
 *
 *  XXX guess: FPSCR[NI], the non-IEEE mode, is ignored. What it does depends on
 *  the implementation, which is allowed to return the IEEE result.
 */

#define	PFP_SIGN		0x8000000000000000ULL
#define	PFP_INF		0x7ff0000000000000ULL
#define	PFP_QUIET	0x0008000000000000ULL
#define	PFP_FRACTION	0x000fffffffffffffULL
#define	PFP_DEFAULT_NAN	0x7ff8000000000000ULL

/*  Classes in FPSCR[FPRF], for positive results (table 3-10):  */
#define	PFP_FPRF_QNAN		0x11
#define	PFP_FPRF_INF		0x05
#define	PFP_FPRF_NORMAL		0x04
#define	PFP_FPRF_DENORMAL	0x14
#define	PFP_FPRF_ZERO		0x02

enum { PFP_ZERO, PFP_FINITE, PFP_INFINITE, PFP_NAN };

/*
 *  An operand or an exact intermediate result. The value of a finite number is
 *  1.xxx * 2^exp, where 1.xxx is the 128-bit number hi || lo, whose highest bit
 *  is set. If there are more bits, then the lowest bit is set.
 */
struct ppc_fp {
	int		type;
	int		negative;
	int		exp;
	uint64_t	hi;
	uint64_t	lo;
};


static int fp_is_nan(uint64_t x)
{
	return (x & ~PFP_SIGN) > PFP_INF;
}


static int fp_is_snan(uint64_t x)
{
	return fp_is_nan(x) && !(x & PFP_QUIET);
}


/*  Shifts hi || lo to the left, until the highest bit is set.  */
static void fp_normalize(struct ppc_fp *x)
{
	if (x->hi == 0) {
		x->hi = x->lo;
		x->lo = 0;
		x->exp -= 64;
	}
	while (!(x->hi & PFP_SIGN)) {
		x->hi = (x->hi << 1) | (x->lo >> 63);
		x->lo <<= 1;
		x->exp --;
	}
}


/*  Shifts hi || lo to the right. The lowest bit collects all lost bits.  */
static void fp_shift_right(struct ppc_fp *x, int n)
{
	uint64_t lost = 0;

	x->exp += n;
	if (n >= 128) {
		x->lo = (x->hi | x->lo) != 0;
		x->hi = 0;
		return;
	}
	if (n >= 64) {
		lost = x->lo;
		x->lo = x->hi;
		x->hi = 0;
		n -= 64;
	}
	if (n > 0) {
		lost |= x->lo << (64 - n);
		x->lo = (x->lo >> n) | (x->hi << (64 - n));
		x->hi >>= n;
	}
	x->lo |= lost != 0;
}


static struct ppc_fp fp_unpack(uint64_t d)
{
	struct ppc_fp x;
	int exp = (d >> 52) & 0x7ff;

	x.negative = d >> 63;
	x.exp = exp - 1023;
	x.hi = (d & PFP_FRACTION) << 11;
	x.lo = 0;

	if (exp == 0x7ff)
		x.type = x.hi != 0 ? PFP_NAN : PFP_INFINITE;
	else if (exp == 0 && x.hi == 0)
		x.type = PFP_ZERO;
	else {
		x.type = PFP_FINITE;
		if (exp == 0) {
			x.exp = -1022;
			fp_normalize(&x);
		} else
			x.hi |= PFP_SIGN;
	}
	return x;
}


/*
 *  ppc_fpscr_summary():
 *
 *  Set VX and FEX in the FPSCR, which are summaries of the other exception bits,
 *  and of those which are enabled. (2.1.4.)
 */
static void ppc_fpscr_summary(struct cpu *cpu)
{
	uint32_t f = cpu->cd.ppc.fpscr & ~(PPC_FPSCR_VX | PPC_FPSCR_FEX);

	if (f & PPC_FPSCR_VXALL)
		f |= PPC_FPSCR_VX;
	if ((f & PPC_FPSCR_VX && f & PPC_FPSCR_VE) ||
	    (f & PPC_FPSCR_OX && f & PPC_FPSCR_OE) ||
	    (f & PPC_FPSCR_UX && f & PPC_FPSCR_UE) ||
	    (f & PPC_FPSCR_ZX && f & PPC_FPSCR_ZE) ||
	    (f & PPC_FPSCR_XX && f & PPC_FPSCR_XE))
		f |= PPC_FPSCR_FEX;

	cpu->cd.ppc.fpscr = f;
}


/*
 *  Set exception bits in the FPSCR, which are sticky. FX is set only when one of
 *  them goes from 0 to 1.
 */
static void fp_set_exceptions(struct cpu *cpu, uint32_t bits)
{
	if (bits & ~cpu->cd.ppc.fpscr)
		bits |= PPC_FPSCR_FX;
	cpu->cd.ppc.fpscr |= bits;
	ppc_fpscr_summary(cpu);
}


/*
 *  Finishes an instruction: sets the exceptions, and FR and FI, which aren't
 *  sticky. An enabled invalid operation or division by zero leaves the target
 *  register and FPRF alone. (Tables 3-12 and 3-13.)
 */
static void fp_finish(struct cpu *cpu, uint64_t *frt, uint64_t result,
	uint32_t fprf, uint32_t bits)
{
	uint32_t f = cpu->cd.ppc.fpscr;
	int suppressed = (bits & PPC_FPSCR_VXALL && f & PPC_FPSCR_VE) ||
	    (bits & PPC_FPSCR_ZX && f & PPC_FPSCR_ZE);

	f &= ~(PPC_FPSCR_FR | PPC_FPSCR_FI);
	f |= bits & (PPC_FPSCR_FR | PPC_FPSCR_FI);
	if (!suppressed) {
		f &= ~PPC_FPSCR_FPRF;
		f |= fprf << PPC_FPSCR_FPCC_SHIFT;
		*frt = result;
	}
	cpu->cd.ppc.fpscr = f;
	fp_set_exceptions(cpu, bits & ~(PPC_FPSCR_FR | PPC_FPSCR_FI));
}


/*
 *  Finishes an instruction whose result is a NaN: the first operand which is one
 *  (in the order frA, frB, frC), or else the default NaN. (3.3.1.7.)
 */
static void fp_finish_nan(struct cpu *cpu, uint64_t *frt, uint64_t a,
	uint64_t b, uint64_t c, uint32_t bits)
{
	uint64_t result = fp_is_nan(a) ? a : fp_is_nan(b) ? b :
	    fp_is_nan(c) ? c : PFP_DEFAULT_NAN;

	if (fp_is_snan(a) || fp_is_snan(b) || fp_is_snan(c))
		bits |= PPC_FPSCR_VXNAN;
	fp_finish(cpu, frt, result | PFP_QUIET, PFP_FPRF_QNAN, bits);
}


/*  Finishes an instruction whose result is zero or infinity:  */
static void fp_finish_special(struct cpu *cpu, uint64_t *frt, int type,
	int negative, uint32_t bits)
{
	uint32_t fprf = type == PFP_ZERO ? PFP_FPRF_ZERO : PFP_FPRF_INF;

	/*  The bits for < and >, or C for zero:  */
	if (negative)
		fprf ^= type == PFP_ZERO ? 0x10 : 0x0c;
	fp_finish(cpu, frt, (type == PFP_ZERO ? 0 : PFP_INF) |
	    (negative ? PFP_SIGN : 0), fprf, bits);
}


/*
 *  Rounding a magnitude to an integer: returns 1 if it should be incremented, and
 *  0 if the rest should be dropped. The highest bit of rest is one half. odd is
 *  the lowest bit of the integer. (3.3.5.)
 */
static int fp_round_up(int rn, int negative, int odd, uint64_t rest)
{
	const uint64_t half = 1ULL << 63;

	switch (rn) {
	case 0:	/*  nearest, or to the even one  */
		return rest > half || (rest == half && odd);
	case 1:	/*  toward zero  */
		return 0;
	case 2:	/*  toward +infinity  */
		return rest != 0 && !negative;
	default:/*  toward -infinity  */
		return rest != 0 && negative;
	}
}


/*
 *  Finishes an instruction whose exact result is x: rounds it to double or
 *  single precision, according to FPSCR[RN]. (3.3.5, 3.3.6.2, and C.4.1.)
 */
static void fp_finish_round(struct cpu *cpu, uint64_t *frt, struct ppc_fp x,
	int single)
{
	const uint32_t fpscr = cpu->cd.ppc.fpscr;
	const int precision = single ? 24 : 53;
	const int min_exp = single ? -126 : -1022, max_exp = single ? 127 : 1023;
	const int adjust = single ? 192 : 1536;
	const int rn = fpscr & PPC_FPSCR_RN;
	uint32_t bits = 0, fprf = PFP_FPRF_NORMAL;
	uint64_t frac, rest;
	int tiny, up;

	if (x.type != PFP_FINITE) {
		fp_finish_special(cpu, frt, x.type, x.negative, 0);
		return;
	}

	/*  Underflow is detected before rounding:  */
	tiny = x.exp < min_exp;
	if (tiny && fpscr & PPC_FPSCR_UE) {
		bits |= PPC_FPSCR_UX;
		x.exp += adjust;
		tiny = 0;
	} else if (tiny)
		fp_shift_right(&x, min_exp - x.exp);

	/*  Split the number into the fraction, and the rest:  */
	frac = x.hi >> (64 - precision);
	rest = (x.hi << precision) | (x.lo != 0);

	up = fp_round_up(rn, x.negative, frac & 1, rest);
	if (rest != 0)
		bits |= PPC_FPSCR_XX | PPC_FPSCR_FI;
	if (tiny && rest != 0)
		bits |= PPC_FPSCR_UX;
	if (up) {
		bits |= PPC_FPSCR_FR;
		frac ++;
		if (frac >> precision) {
			frac >>= 1;
			x.exp ++;
		}
	}

	if (x.exp > max_exp) {
		bits |= PPC_FPSCR_OX;
		if (fpscr & PPC_FPSCR_OE)
			x.exp -= adjust;
		else {
			/*  Table 3-15. FR is undefined; it is cleared here.  */
			bits &= ~PPC_FPSCR_FR;
			bits |= PPC_FPSCR_XX | PPC_FPSCR_FI;
			if (rn == 0 || rn == (x.negative ? 3 : 2)) {
				fp_finish_special(cpu, frt, PFP_INFINITE,
				    x.negative, bits);
				return;
			}
			frac = (1ULL << precision) - 1;
			x.exp = max_exp;
		}
	}

	if (frac == 0) {
		fp_finish_special(cpu, frt, PFP_ZERO, x.negative, bits);
		return;
	}
	if (!(frac >> (precision - 1)))
		fprf = PFP_FPRF_DENORMAL;
	if (x.negative)
		fprf ^= 0x0c;

	/*
	 *  A register always has the double precision format. A denormalized
	 *  single precision number is a normalized number there.
	 *
	 *  The exponent can only be too large or small for it if the operands of
	 *  a single precision instruction weren't in single precision, and the
	 *  overflow or underflow exception is enabled. The result is undefined
	 *  then.
	 */
	frac <<= 53 - precision;
	while (single && !(frac >> 52)) {
		frac <<= 1;
		x.exp --;
	}
	if (frac >> 52)
		frac += (uint64_t)((x.exp + 1022) & 0x7ff) << 52;
	fp_finish(cpu, frt, frac | (x.negative ? PFP_SIGN : 0), fprf, bits);
}


/*  The 128-bit product of two unsigned numbers:  */
static void fp_multiply_64(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
	uint64_t ah = a >> 32, al = (uint32_t)a;
	uint64_t bh = b >> 32, bl = (uint32_t)b;
	uint64_t mid = ah * bl + ((al * bl) >> 32);
	uint64_t mid2 = al * bh + (uint32_t)mid;

	*hi = ah * bh + (mid >> 32) + (mid2 >> 32);
	*lo = (mid2 << 32) | (uint32_t)(al * bl);
}


static struct ppc_fp fp_multiply(struct ppc_fp a, struct ppc_fp b)
{
	struct ppc_fp x;

	x.negative = a.negative ^ b.negative;
	if (a.type != PFP_FINITE || b.type != PFP_FINITE) {
		x.type = a.type == PFP_INFINITE || b.type == PFP_INFINITE ?
		    PFP_INFINITE : PFP_ZERO;
		x.exp = 0;
		x.hi = x.lo = 0;
		return x;
	}

	/*  The operands are 1.xxx, so the product is xx.xxx:  */
	x.type = PFP_FINITE;
	x.exp = a.exp + b.exp + 1;
	fp_multiply_64(a.hi, b.hi, &x.hi, &x.lo);
	fp_normalize(&x);
	return x;
}


/*  Divides two finite numbers.  */
static struct ppc_fp fp_divide(struct ppc_fp a, struct ppc_fp b)
{
	/*  Only the highest 53 bits of the operands are used, so rem, which is
	    less than 2 * div, doesn't overflow:  */
	uint64_t rem = a.hi >> 11, div = b.hi >> 11;
	int i;

	for (i = 0, a.hi = 0; i < 64; i++) {
		a.hi <<= 1;
		if (rem >= div) {
			rem -= div;
			a.hi |= 1;
		}
		rem <<= 1;
	}
	a.lo = rem != 0;
	a.exp -= b.exp;
	a.negative ^= b.negative;
	fp_normalize(&a);
	return a;
}


/*  Adds two numbers, at least one of which isn't infinite.  */
static struct ppc_fp fp_add(struct cpu *cpu, struct ppc_fp a, struct ppc_fp b)
{
	struct ppc_fp x;

	/*  Let a be the one with the larger magnitude:  */
	if (b.type > a.type || (a.type == PFP_FINITE && b.type == PFP_FINITE &&
	    (b.exp > a.exp || (b.exp == a.exp && (b.hi > a.hi ||
	    (b.hi == a.hi && b.lo > a.lo)))))) {
		x = a;
		a = b;
		b = x;
	}

	if (b.type == PFP_ZERO) {
		/*  The sum of zeroes is only negative if both are, or when
		    rounding toward -infinity (3.3.2):  */
		if (a.type == PFP_ZERO && a.negative != b.negative)
			a.negative = (cpu->cd.ppc.fpscr & PPC_FPSCR_RN) == 3;
		return a;
	}
	if (a.type == PFP_INFINITE)
		return a;

	/*  Make room for a carry. No bits are lost: the numbers have at most
	    106 bits. The bits which are lost when adjusting b can't matter,
	    since the difference is close to a then.  */
	fp_shift_right(&b, a.exp - b.exp + 1);
	fp_shift_right(&a, 1);
	x = a;
	if (a.negative == b.negative) {
		x.lo = a.lo + b.lo;
		x.hi = a.hi + b.hi + (x.lo < a.lo);
	} else {
		x.lo = a.lo - b.lo;
		x.hi = a.hi - b.hi - (a.lo < b.lo);
		if (x.hi == 0 && x.lo == 0) {
			x.type = PFP_ZERO;
			x.negative = (cpu->cd.ppc.fpscr & PPC_FPSCR_RN) == 3;
			return x;
		}
	}
	fp_normalize(&x);
	return x;
}


/*
 *  Returns 1 if the instruction which has just been executed should cause a
 *  Program exception. All modes other than "ignore exceptions" are treated as
 *  the precise mode, as on the 750 and the 601. (Table 3-11; MPC750 manual,
 *  table 4-5; PowerPC 601 manual, 5.4.7.)
 */
static int ppc_fp_exception_enabled(struct cpu *cpu)
{
	return cpu->cd.ppc.fpscr & PPC_FPSCR_FEX &&
	    cpu->cd.ppc.msr & (PPC_MSR_FE0 | PPC_MSR_FE1);
}


/*
 *  ppc_fp_msr_changed():
 *
 *  To be called after MSR[FE0] or MSR[FE1] may have been set, with the PC at the
 *  next instruction. If FPSCR[FEX] was set while exceptions were ignored, then
 *  this causes the Program exception now, and returns 1. (Table 6-16.)
 */
static int ppc_fp_msr_changed(struct cpu *cpu, uint64_t old_msr)
{
	if (old_msr & (PPC_MSR_FE0 | PPC_MSR_FE1) ||
	    !ppc_fp_exception_enabled(cpu))
		return 0;

	ppc_exception(cpu, PPC_EXCEPTION_PRG);
	cpu->cd.ppc.spr[SPR_SRR1] |= PPC_SRR1_PRG_FP | PPC_SRR1_PRG_NEXT;
	return 1;
}


/*
 *  The instructions. Each of them returns 1 if it should cause a Program
 *  exception.
 */


/*
 *  frt = a * c + b, or a * c - b, with only one rounding
 *
 *  If negate is set, then the result is negated after it has been rounded, but a
 *  NaN isn't. FPRF is that of the final result. (Chapter 8, fnmadd.)
 */
static int ppc_fp_multiply_add(struct cpu *cpu, uint64_t *frt, uint64_t a,
	uint64_t c, uint64_t b, int subtract, int negate, int single)
{
	struct ppc_fp x = fp_unpack(a), y = fp_unpack(c), z = fp_unpack(b);
	uint32_t bits = 0;

	z.negative ^= subtract;

	if ((x.type == PFP_INFINITE && y.type == PFP_ZERO) ||
	    (x.type == PFP_ZERO && y.type == PFP_INFINITE))
		bits = PPC_FPSCR_VXIMZ;
	else if (x.type != PFP_NAN && y.type != PFP_NAN && z.type != PFP_NAN) {
		x = fp_multiply(x, y);
		if (x.type == PFP_INFINITE && z.type == PFP_INFINITE &&
		    x.negative != z.negative)
			bits = PPC_FPSCR_VXISI;
		else {
			fp_finish_round(cpu, frt, fp_add(cpu, x, z), single);
			if (negate) {
				/*  The bits for < and >, or C for zero:  */
				cpu->cd.ppc.fpscr ^= (cpu->cd.ppc.fpscr &
				    PPC_FPSCR_FE ? 0x10 : 0x0c) <<
				    PPC_FPSCR_FPCC_SHIFT;
				*frt ^= PFP_SIGN;
			}
			return ppc_fp_exception_enabled(cpu);
		}
	}

	fp_finish_nan(cpu, frt, a, b, c, bits);
	return ppc_fp_exception_enabled(cpu);
}


/*  frt = a + b, or a - b  */
static int ppc_fp_add(struct cpu *cpu, uint64_t *frt, uint64_t a, uint64_t b,
	int subtract, int single)
{
	struct ppc_fp x = fp_unpack(a), y = fp_unpack(b);

	y.negative ^= subtract;

	if (x.type == PFP_NAN || y.type == PFP_NAN)
		fp_finish_nan(cpu, frt, a, b, 0, 0);
	else if (x.type == PFP_INFINITE && y.type == PFP_INFINITE &&
	    x.negative != y.negative)
		fp_finish_nan(cpu, frt, a, b, 0, PPC_FPSCR_VXISI);
	else
		fp_finish_round(cpu, frt, fp_add(cpu, x, y), single);
	return ppc_fp_exception_enabled(cpu);
}


/*  frt = a * c  */
static int ppc_fp_multiply(struct cpu *cpu, uint64_t *frt, uint64_t a,
	uint64_t c, int single)
{
	struct ppc_fp x = fp_unpack(a), y = fp_unpack(c);

	if (x.type == PFP_NAN || y.type == PFP_NAN)
		fp_finish_nan(cpu, frt, a, 0, c, 0);
	else if ((x.type == PFP_INFINITE && y.type == PFP_ZERO) ||
	    (x.type == PFP_ZERO && y.type == PFP_INFINITE))
		fp_finish_nan(cpu, frt, a, 0, c, PPC_FPSCR_VXIMZ);
	else
		fp_finish_round(cpu, frt, fp_multiply(x, y), single);
	return ppc_fp_exception_enabled(cpu);
}


/*  frt = a / b  */
static int ppc_fp_divide(struct cpu *cpu, uint64_t *frt, uint64_t a,
	uint64_t b, int single)
{
	struct ppc_fp x = fp_unpack(a), y = fp_unpack(b);
	int negative = x.negative ^ y.negative;

	if (x.type == PFP_NAN || y.type == PFP_NAN)
		fp_finish_nan(cpu, frt, a, b, 0, 0);
	else if (x.type == PFP_INFINITE && y.type == PFP_INFINITE)
		fp_finish_nan(cpu, frt, a, b, 0, PPC_FPSCR_VXIDI);
	else if (x.type == PFP_ZERO && y.type == PFP_ZERO)
		fp_finish_nan(cpu, frt, a, b, 0, PPC_FPSCR_VXZDZ);
	else if (x.type == PFP_INFINITE)
		fp_finish_special(cpu, frt, PFP_INFINITE, negative, 0);
	else if (y.type == PFP_ZERO)
		fp_finish_special(cpu, frt, PFP_INFINITE, negative,
		    PPC_FPSCR_ZX);
	else if (x.type == PFP_ZERO || y.type == PFP_INFINITE)
		fp_finish_special(cpu, frt, PFP_ZERO, negative, 0);
	else
		fp_finish_round(cpu, frt, fp_divide(x, y), single);
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  Finishes fres or frsqrte, whose result is an estimate: it can overflow or
 *  underflow, but XX isn't affected. FR and FI are undefined; they are cleared
 *  here. (Chapter 8, fres and frsqrte.)
 */
static void fp_finish_estimate(struct cpu *cpu, uint64_t *frt, struct ppc_fp x)
{
	uint32_t old = cpu->cd.ppc.fpscr, f;

	fp_finish_round(cpu, frt, x, 1);

	f = cpu->cd.ppc.fpscr & ~(PPC_FPSCR_XX | PPC_FPSCR_FR | PPC_FPSCR_FI);
	f |= old & PPC_FPSCR_XX;
	if (!(old & PPC_FPSCR_FX) && !(f & ~old & PPC_FPSCR_EXCEPTIONS))
		f &= ~PPC_FPSCR_FX;
	cpu->cd.ppc.fpscr = f;
	ppc_fpscr_summary(cpu);
}


/*
 *  fres: An estimate of 1 / b, in single precision.
 *
 *  XXX guess: the real CPUs return less precise values, which differ between
 *  them, and which the manuals don't describe. The error may be up to 1/256;
 *  here, the result is as exact as possible.
 */
static int ppc_fp_reciprocal(struct cpu *cpu, uint64_t *frt, uint64_t b)
{
	struct ppc_fp x = fp_unpack(b), one = fp_unpack(0x3ff0000000000000ULL);

	if (x.type == PFP_NAN)
		fp_finish_nan(cpu, frt, b, 0, 0, 0);
	else if (x.type == PFP_INFINITE)
		fp_finish_special(cpu, frt, PFP_ZERO, x.negative, 0);
	else if (x.type == PFP_ZERO)
		fp_finish_special(cpu, frt, PFP_INFINITE, x.negative,
		    PPC_FPSCR_ZX);
	else
		fp_finish_estimate(cpu, frt, fp_divide(one, x));
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  frsqrte: An estimate of 1 / sqrt(b). The result has the double precision
 *  format, but its value is one in single precision.
 *
 *  XXX guess: as for fres. The error may be up to 1/32; it is less than 1/16384
 *  here.
 */
static int ppc_fp_reciprocal_sqrt(struct cpu *cpu, uint64_t *frt, uint64_t b)
{
	struct ppc_fp x = fp_unpack(b);
	uint64_t m, q = 0;
	int i, odd = x.exp & 1;

	if (x.type == PFP_NAN)
		fp_finish_nan(cpu, frt, b, 0, 0, 0);
	else if (x.type == PFP_ZERO)
		fp_finish_special(cpu, frt, PFP_INFINITE, x.negative,
		    PPC_FPSCR_ZX);
	else if (x.negative)
		fp_finish_nan(cpu, frt, 0, 0, 0, PPC_FPSCR_VXSQRT);
	else if (x.type == PFP_INFINITE)
		fp_finish_special(cpu, frt, PFP_ZERO, 0, 0);
	else {
		/*  b is m / 2^29 * 2^(x.exp - odd), where m / 2^29 is at least 1
		    and less than 4. The highest q for which q / 2^16 isn't more
		    than 1 / sqrt(m / 2^29):  */
		m = x.hi >> (34 - odd);
		for (i = 16; i >= 0; i--)
			if ((q | 1U << i) * (q | 1U << i) * m <= 1ULL << 61)
				q |= 1U << i;

		x.hi = q;
		x.exp = 63 - 16 - (x.exp - odd) / 2;
		fp_normalize(&x);
		fp_finish_estimate(cpu, frt, x);
	}
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  fsqrt, fsqrts: The square root of b. That of -0 is -0. (Chapter 8, tables 8-9
 *  and 8-10.)
 */
static int ppc_fp_sqrt(struct cpu *cpu, uint64_t *frt, uint64_t b, int single)
{
	struct ppc_fp x = fp_unpack(b);
	uint64_t m, rem = 0, root = 0;
	int i, odd = x.exp & 1;

	if (x.type == PFP_NAN)
		fp_finish_nan(cpu, frt, b, 0, 0, 0);
	else if (x.type == PFP_ZERO)
		fp_finish_special(cpu, frt, PFP_ZERO, x.negative, 0);
	else if (x.negative)
		fp_finish_nan(cpu, frt, 0, 0, 0, PPC_FPSCR_VXSQRT);
	else if (x.type == PFP_INFINITE)
		fp_finish_special(cpu, frt, PFP_INFINITE, 0, 0);
	else {
		/*
		 *  b is m / 2^52 * 2^(x.exp - odd), where m has 53 or 54 bits.
		 *  This calculates the root of m * 2^60, one bit at a time, as on
		 *  paper: each step appends the next two bits of m to the
		 *  remainder. The root has 57 bits. That is more than needed, and
		 *  the remainder tells whether it is exact.
		 */
		m = x.hi >> (11 - odd);
		for (i = 0; i < 57; i++) {
			rem = rem << 2 | (m >> 52 & 3);
			m = (m << 2) & ((1ULL << 54) - 1);
			root <<= 1;
			if (rem >= (root << 1 | 1)) {
				rem -= root << 1 | 1;
				root |= 1;
			}
		}

		x.hi = root << 7;
		x.lo = rem != 0;
		x.exp = (x.exp - odd) / 2;
		fp_finish_round(cpu, frt, x, single);
	}
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  frsp: Round to single precision. A NaN loses the bits which single precision
 *  doesn't have.
 */
static int ppc_fp_round_single(struct cpu *cpu, uint64_t *frt, uint64_t b)
{
	if (fp_is_nan(b))
		fp_finish(cpu, frt, (b | PFP_QUIET) & ~0x1fffffffULL,
		    PFP_FPRF_QNAN, fp_is_snan(b) ? PPC_FPSCR_VXNAN : 0);
	else
		fp_finish_round(cpu, frt, fp_unpack(b), 1);
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  fctiw, fctid, fctiwz, fctidz: Convert to an integer with 32 or 64 bits, with
 *  rounding mode rn. (Table 3-12, and C.4.2.)
 *
 *  FPRF is undefined; it isn't changed here. The high half of the register is
 *  undefined too if there are 32 bits; it is cleared.
 */
static int ppc_fp_to_int(struct cpu *cpu, uint64_t *frt, uint64_t b, int rn,
	int nbits)
{
	const uint64_t min = 1ULL << (nbits - 1);	/*  the lowest number  */
	struct ppc_fp x = fp_unpack(b);
	uint32_t bits = 0, fprf = (cpu->cd.ppc.fpscr & PPC_FPSCR_FPRF) >>
	    PPC_FPSCR_FPCC_SHIFT;
	uint64_t result = 0, rest;
	int invalid = x.type == PFP_NAN || x.type == PFP_INFINITE;

	if (x.type == PFP_FINITE && x.exp < nbits) {
		if (x.exp >= 0) {
			result = x.hi >> (63 - x.exp);
			rest = x.hi << 1 << x.exp;
		} else
			/*  1 stands for anything less than one half:  */
			rest = x.exp == -1 ? x.hi : 1;
		if (rest != 0)
			bits = PPC_FPSCR_XX | PPC_FPSCR_FI;
		if (fp_round_up(rn, x.negative, result & 1, rest)) {
			bits |= PPC_FPSCR_FR;
			result ++;
		}
		invalid = result > (x.negative ? min : min - 1);
	} else if (x.type == PFP_FINITE)
		invalid = 1;	/*  too large  */

	if (invalid) {
		bits = PPC_FPSCR_VXCVI;
		if (fp_is_snan(b))
			bits |= PPC_FPSCR_VXNAN;
		result = x.type == PFP_NAN || x.negative ? min : min - 1;
	} else if (x.negative)
		result = nbits == 32 ? (uint32_t)-result : -result;

	fp_finish(cpu, frt, result, fprf, bits);
	return ppc_fp_exception_enabled(cpu);
}


/*  fcfid: Convert a signed 64-bit integer to double precision. (C.4.3.)  */
static int ppc_fp_from_int64(struct cpu *cpu, uint64_t *frt, uint64_t b)
{
	struct ppc_fp x;

	x.type = b == 0 ? PFP_ZERO : PFP_FINITE;
	x.negative = b >> 63;
	x.exp = 63;
	x.hi = x.negative ? -b : b;
	x.lo = 0;
	if (b != 0)
		fp_normalize(&x);
	fp_finish_round(cpu, frt, x, 0);
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  mtfsf, mtfsfi: Copy the bits in mask from value to the FPSCR.
 *
 *  FEX and VX can't be set directly. FX is a normal bit here: setting another
 *  exception bit doesn't set it. (Chapter 8, mtfsfi.)
 */
static int ppc_fpscr_write(struct cpu *cpu, uint32_t value, uint32_t mask)
{
	cpu->cd.ppc.fpscr &= ~mask;
	cpu->cd.ppc.fpscr |= value & mask;
	ppc_fpscr_summary(cpu);
	return ppc_fp_exception_enabled(cpu);
}


/*  mtfsb1: Set one bit. If it is an exception bit, then this may set FX.  */
static int ppc_fpscr_set_bit(struct cpu *cpu, uint32_t bit)
{
	if (bit & PPC_FPSCR_EXCEPTIONS)
		fp_set_exceptions(cpu, bit);
	else {
		cpu->cd.ppc.fpscr |= bit;
		ppc_fpscr_summary(cpu);
	}
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  fcmpu, fcmpo: Compare. *c is set to the new value of the CR field, which is
 *  also in FPSCR[FPCC].
 *
 *  The two differ only in which exception bits a NaN sets. (Chapter 8.)
 */
static int ppc_fp_compare(struct cpu *cpu, uint32_t *c, uint64_t a, uint64_t b,
	int ordered)
{
	uint32_t vx = 0;

	if (fp_is_nan(a) || fp_is_nan(b)) {
		*c = 1;
		if (fp_is_snan(a) || fp_is_snan(b)) {
			vx = PPC_FPSCR_VXNAN;
			if (ordered && !(cpu->cd.ppc.fpscr & PPC_FPSCR_VE))
				vx |= PPC_FPSCR_VXVC;
		} else if (ordered)
			vx = PPC_FPSCR_VXVC;
	} else if (a == b || !((a | b) & ~PFP_SIGN))
		*c = 2;
	else if ((a ^ b) & PFP_SIGN)
		*c = a & PFP_SIGN ? 8 : 4;
	else
		/*  The order is that of integers, reversed if negative:  */
		*c = (a < b) == !(a & PFP_SIGN) ? 8 : 4;

	cpu->cd.ppc.fpscr &= ~PPC_FPSCR_FPCC;
	cpu->cd.ppc.fpscr |= *c << PPC_FPSCR_FPCC_SHIFT;
	fp_set_exceptions(cpu, vx);
	return ppc_fp_exception_enabled(cpu);
}


/*
 *  lfs, stfs: Conversion of a value in memory. This isn't an arithmetic
 *  operation: there are no exceptions, and signaling NaNs aren't changed. (C.6.)
 */
static uint64_t ppc_fp_single_to_double(uint32_t word)
{
	uint64_t sign = (uint64_t)(word >> 31) << 63;
	uint64_t rest = word & 0x7fffffff;
	int exp = 897;

	if (rest == 0)
		return sign;
	if (rest >= 0x7f800000)
		return sign | PFP_INF | (rest << 29);
	if (rest >= 0x00800000)
		return sign | ((rest << 29) + ((uint64_t)896 << 52));

	/*  Denormalized:  */
	while (!(rest & 0x00800000)) {
		rest <<= 1;
		exp --;
	}
	return sign | ((((uint64_t)exp - 1) << 52) + (rest << 29));
}


/*
 *  A value which doesn't fit isn't rounded: "the value to be stored should be in
 *  single-precision format". (C.7. The result for exponents below 874 is
 *  undefined; it is zero here.)
 */
static uint32_t ppc_fp_double_to_single(uint64_t d)
{
	int exp = (d >> 52) & 0x7ff;
	uint32_t sign = (d >> 32) & 0x80000000;

	if (exp > 896 || !(d & ~PFP_SIGN))
		return ((d >> 32) & 0xc0000000) | ((d >> 29) & 0x3fffffff);
	if (exp < 874)
		return sign;
	return sign | (((d & PFP_FRACTION) | (1ULL << 52)) >> (926 - exp));
}
