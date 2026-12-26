#!/bin/sh
#
#  Fast tests: unit tests, loader smoke tests, and source lint. No assets are
#  needed. Boot tests are in test/boot.sh.
#
#  Run this with "make check", which builds gxemul first, and passes the
#  compiler and its flags in CC, CHECK_CFLAGS, and CHECK_LIBS.
#
#  Everything built here goes into test/out/unit/, which "make clean" removes.
#

cd "$(dirname "$0")/.." || exit 1

if [ -z "$CC" ]; then
	echo "$0: run this with \"make check\"" >&2
	exit 1
fi

OUT=test/out/unit
GXEMUL=./gxemul
N_PASS=0
N_FAIL=0

rm -rf $OUT
mkdir -p $OUT || exit 1

#  Don't let a hung test hang everything, where timeout(1) exists:
TIMEOUT=
if timeout 5 true 2> /dev/null; then
	TIMEOUT="timeout 60"
fi

pass()
{
	echo "PASS: $1"
	N_PASS=$((N_PASS + 1))
}

#  fail name logfile
fail()
{
	echo "FAIL: $1"
	sed 's/^/    /' "$2"
	N_FAIL=$((N_FAIL + 1))
}


#
#  Unit tests:
#
#  Each test/unit/test_*.c is a program, linked with all of gxemul's object
#  files, except that main() in src/core/main.c is renamed.
#
OBJS=
for a in src/*/*.o; do
	if [ $a != src/core/main.o ]; then
		OBJS="$OBJS $a"
	fi
done

if $CC $CHECK_CFLAGS -Dmain=gxemul_main -c src/core/main.c \
    -o $OUT/gxemul_main.o > $OUT/log 2>&1; then
	for a in test/unit/test_*.c; do
		name=$(basename $a .c)
		if $CC $CHECK_CFLAGS -Itest/unit $a $OUT/gxemul_main.o $OBJS \
		    $CHECK_LIBS -o $OUT/$name > $OUT/log 2>&1 &&
		    $TIMEOUT $OUT/$name > $OUT/log 2>&1; then
			pass "unit $name"
		else
			fail "unit $name" $OUT/log
		fi
	done
else
	fail "unit tests (compiling src/core/main.c)" $OUT/log
fi


#
#  Loader smoke tests:
#
#  smoke machine file commands expected...
#
#  Loads a file, runs debugger commands, and checks that the output contains
#  all of the expected strings.
#
smoke()
{
	name="load $(basename $2) ($1)"
	machine=$1
	file=$2
	commands=$3
	shift 3

	printf "$commands\nquit\n" |
	    $TIMEOUT $GXEMUL -q -A -E $machine -V $file > $OUT/log 2>&1
	rc=$?
	if [ $rc != 0 ]; then
		echo "(exit code $rc)" >> $OUT/log
		fail "$name" $OUT/log
		return
	fi

	for a in "$@"; do
		if ! grep -F -e "$a" $OUT/log > /dev/null; then
			echo "(expected: $a)" >> $OUT/log
			fail "$name" $OUT/log
			return
		fi
	done
	pass "$name"
}

#  The MIPS and M88K programs can be executed. For the others, the emulator
#  doesn't implement the first instructions, so only check the entry point, its
#  symbol (if any), and the memory contents there.
#
#  FileLoader_NonsenseFile isn't here, because it isn't an executable: gxemul
#  accepts any text file as a list of symbols.

smoke testmips test/FileLoader_ELF_MIPS 'step 2' \
    '<f>' 'ffffffff800100fc: 3c03cccc'

gzip -c test/FileLoader_ELF_MIPS > $OUT/elf_mips.gz
smoke testmips $OUT/elf_mips.gz 'step 2' \
    '<f>' 'ffffffff800100fc: 3c03cccc'

smoke testm88k test/FileLoader_A.OUT_M88K 'step 2' \
    '<_f>' '000012bc: 27df0010'

smoke testmips test/FileLoader_ELF_MIPS16 'reg\ndump 0x80010000 0x80010010' \
    'pc = 0xffffffff8001011d    <f+0x1>' '56016108 6bffebac 6a004a01 eacac460'

smoke testriscv test/FileLoader_ELF_RISCV64 'reg\ndump 0x100f0 0x10100' \
    'pc  = 0x00000000000100e8' 'c1671385 8710eff0 bffbeff0 fff90100'

smoke testsh test/FileLoader_ELF_SH5 'reg\ndump 0x1180 0x1190' \
    'pc  = 0x00001180  <_f>' '4475fc00 4465fc10 4455fd10 e8006e70'

smoke barei960 test/FileLoader_B.OUT_i960 'reg\ndump 0 0x10' \
    'ip  = 0x00000000' '0030f08c 20000000 1e16805c 001ef05c'

#  An instruction with a second word, disassembled when single-stepping, when
#  stopping at an unimplemented instruction, and at a breakpoint:
for a in 'step 1' 'continue' 'breakpoint add 0\ncontinue'; do
	smoke barei960 test/FileLoader_B.OUT_i960 "$a" \
	    '00000000: 8cf03000 00000020lda	0x20,g14'
done

#  Likewise, for a 32-bit instruction on a CPU with 16-bit alignment:
smoke testriscv test/FileLoader_ELF_RISCV64 'pc=0x100f2\nstep 1' \
    '00000000000100f2: 10878513'


#
#  Source lint:
#
if sh test/check_delete_calls.sh > $OUT/log 2>&1; then
	pass "check_delete_calls.sh"
else
	fail "check_delete_calls.sh" $OUT/log
fi


echo "$N_PASS passed, $N_FAIL failed"
[ $N_FAIL = 0 ]
