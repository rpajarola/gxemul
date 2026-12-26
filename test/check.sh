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
#  Long names and arguments, which must work, or give a clear error:
#
#  run name expected args...
#
#  Runs gxemul with "quit" as its input, and checks that the output contains
#  the expected string.
#
run()
{
	name=$1
	expected=$2
	shift 2

	echo quit | $TIMEOUT $GXEMUL "$@" > $OUT/log 2>&1
	if grep -F -e "$expected" $OUT/log > /dev/null; then
		pass "$name"
	else
		echo "(expected: $expected)" >> $OUT/log
		fail "$name" $OUT/log
	fi
}

ELF=test/FileLoader_ELF_MIPS
TESTMIPS="-q -A -E testmips -V"
Z=$(printf %0200d 0)

run "long assignment (-c)" 0xffffffff80011234 \
    $TESTMIPS -c "pc=0x${Z}ffffffff80011234" $ELF
run "long boot file name (pmax -j)" "name is too long" \
    -q -A -E decstation -e 3max -V -o "" -j $(printf %01993d 0) $ELF
run "long socket path (--ctl)" "path is too long" --ctl unix:/$Z status

#  Statistics with many fields:
V=0xffffffff800100f8
printf 'step 1\nquit\n' | $TIMEOUT $GXEMUL $TESTMIPS \
    -s ovvvvvv:$OUT/stats $ELF > $OUT/log 2>&1
if grep -x "$V $V $V $V $V $V" $OUT/stats >> $OUT/log 2>&1; then
	pass "many statistics fields (-s)"
else
	fail "many statistics fields (-s)" $OUT/log
fi

#  A watch on a device with a long name. The first instruction is replaced by
#  a load from that device ("ether [mac address, control]").
ctl()
{
	$TIMEOUT $GXEMUL --ctl unix:$OUT/sock --timeout 20 "$@" 2>&1
}

$TIMEOUT $GXEMUL $TESTMIPS --control unix:$OUT/sock $ELF \
    < /dev/null > $OUT/watch.log 2>&1 &
i=0
while [ ! -S $OUT/sock ] && [ $i -lt 20 ]; do
	sleep 1
	i=$((i + 1))
done
{
	DEV=$(ctl devices | grep -o 'ether [^"]*, control]')
	ctl watch_add "{\"kind\":\"device\",\"device\":\"$DEV\"}"
	ctl raw 'v1=0xffffffffb4004000'
	ctl raw "put w $V, 0x8c620000"
	ctl --wait step
	ctl trace_read
	ctl raw "pc=$V"
	ctl --wait continue
	ctl raw "put w 0x${Z}ffffffff80010200, 0x${Z}12345678"
	ctl quit
} > $OUT/log
wait
if grep -F '"seq":0' $OUT/log > /dev/null; then
	pass "watch on a device with a long name"
else
	cat $OUT/watch.log >> $OUT/log
	fail "watch on a device with a long name" $OUT/log
fi

#  The whole name should be both in the trace, and in the stopped event when
#  the watch stops the machine:
if [ $(grep -o -F "\"device\":\"$DEV\"" $OUT/log | wc -l) = 2 ]; then
	pass "long device name in stopped event and trace"
else
	echo "(expected twice: $DEV)" >> $OUT/log
	fail "long device name in stopped event and trace" $OUT/log
fi

#  The put command, with a long address and a long value:
if grep -F '0xffffffff80010200: 12345678' $OUT/log > /dev/null; then
	pass "long arguments (put)"
else
	fail "long arguments (put)" $OUT/log
fi

#  The longest boot path that fits before the arguments in the DECstation's
#  argv, and one more character. ("6/tftp/" comes before the name.)
PMAX="-q -A -E decstation -e 3max -V"
NAME=$(printf %0104d 0)
printf 'dump 0x80007ff0 0x80008070\nquit\n' |
    $TIMEOUT $GXEMUL $PMAX -o -ARGS -j $NAME $ELF > $OUT/log 2>&1
if grep '^0x80007ff0 .* 6/tftp/000000000$' $OUT/log > /dev/null &&
    grep '^0x80008050 .* 000000000000000\.$' $OUT/log > /dev/null &&
    grep '^0x80008060 .* -ARGS\.' $OUT/log > /dev/null; then
	pass "longest boot file name (pmax -j)"
else
	fail "longest boot file name (pmax -j)" $OUT/log
fi
run "too long boot file name (pmax -j)" "name is too long (max 104 " \
    $PMAX -o -ARGS -j 0$NAME $ELF
run "too long boot arguments (pmax -o)" "arguments are too long (max 1990 " \
    $PMAX -j k -o $(printf %01991d 0) $ELF

#  The MCP client should be told why there is no connection:
echo '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"status"}}' |
    $TIMEOUT $GXEMUL --mcp unix:/$Z 2> /dev/null > $OUT/log
if grep -F 'path is too long' $OUT/log > /dev/null; then
	pass "long socket path (--mcp)"
else
	fail "long socket path (--mcp)" $OUT/log
fi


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
