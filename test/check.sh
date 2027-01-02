#!/bin/sh
#
#  Fast tests: unit tests, loader smoke tests, tests of the boot test harness,
#  and source lint. No assets are needed. Boot tests are in test/boot.sh.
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

#  Don't let a hung test hang everything, where timeout(1) exists. The slowest
#  one takes 30 s with -fsanitize=address,undefined, and more on a busy computer.
TIMEOUT=
if timeout 5 true 2> /dev/null; then
	TIMEOUT="timeout 180"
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
#  commands name machine files commands expected...
#
#  Loads a file, runs debugger commands, and checks that the output contains
#  all of the expected strings.
#
smoke()
{
	commands "load $(basename $2) ($1)" "$@"
}

commands()
{
	name=$1
	machine=$2
	file=$3
	commands=$4
	shift 4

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

#  wait with a code, in bits which aren't the function:
commands "disassemble wait with a code" testmips test/FileLoader_ELF_MIPS \
    'put w 0xffffffff80010100, 0x42000ae0\nunassemble 0xffffffff80010100 0xffffffff80010104' \
    '42000ae0    wait	0x2b'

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
#  The boot test harness, test/boot.sh:
#
#  Guests which could change the assets, or use the host's network, must be
#  refused before the emulator starts. The assets are small dummy files, and
#  the "emulator" is a script, which notes that it was started.
#
B=$(pwd)/$OUT/boot
mkdir -p $B/assets/d $B/guests $B/tmp
for a in disk.img rom.bin nvram.bin nvram.bin.flash other.bin; do
	echo "asset $a" > $B/assets/d/$a
done
printf ' \n{ "gxemul": 1 }\n' > $B/assets/d/config
cksum $B/assets/d/* > $B/assets.cksum

cat > $B/fake << 'EOF'
#!/bin/sh
[ "$1" = --ctl ] && exit 2
echo "$@" > "$FAKE_OUT.args"
pwd > "$FAKE_OUT.dir"
cat machine.json > "$FAKE_OUT.json" 2> /dev/null
cat nvram/* > "$FAKE_OUT.nvram" 2> /dev/null
for a in nvram/*; do echo changed > "$a"; done
[ -n "$FAKE_SLEEP" ] && exec sleep "$FAKE_SLEEP"
exit 0
EOF
chmod +x $B/fake

#  boot emulator guest: runs a guest file in $B/guests; sets rc
boot()
{
	rm -f $B/fake.*
	GXEMUL=$1 GXEMUL_ASSETS=$B/assets FAKE_OUT=$B/fake TMPDIR=$B/tmp \
	    $TIMEOUT sh test/boot.sh $B/guests/$2 > $OUT/log 2>&1
	rc=$?
	rm -f test/out/$2.log
}

#  check_boot name rc text started: checks the result of boot
check_boot()
{
	started=no
	[ -f $B/fake.args ] && started=yes
	if [ $rc = $2 ] && grep -F -e "$3" $OUT/log > /dev/null &&
	    [ $started = $4 ] && [ -z "$(ls -A $B/tmp)" ] &&
	    cksum $B/assets/d/* | cmp -s - $B/assets.cksum; then
		pass "boot.sh $1"
	else
		echo "(exit code $rc, emulator started: $started;" \
		    "expected $2, $4, and: $3)" >> $OUT/log
		fail "boot.sh $1" $OUT/log
	fi
}

#  refused name text guest-file-line...
refused()
{
	name=$1
	text=$2
	shift 2
	printf '%s\n' "$@" > $B/guests/check-refused
	boot $B/fake check-refused
	grep "^FAIL: check-refused (refused: " $OUT/log > /dev/null ||
	    rc="$rc, not refused"
	check_boot "refuses $name" 1 "$text" no
}

#  refused_json name text json: with this in the machine.json
refused_json()
{
	printf '{ "gxemul": 1, %s }\n' "$3" > $B/guests/check-refused.json
	refused "$1" "$2" MACHINE_JSON=check-refused.json
}

D='"file": "d/disk.img"'
need='needs "overlay": true or "readonly": true'
net='the network must be NAT without forwards, or off'
nv='"boot.nvram" must be the name of the private copy'
rel='file names must be relative to $GXEMUL_ASSETS'

refused_json "a writable disk" "the disk \"d/disk.img\" $need" \
    "\"drives\": [ { $D } ]"
refused_json "a disk with overlay and readonly false" "$need" \
    "\"drives\": [ { $D, \"overlay\": false, \"readonly\": false } ]"
refused_json "a writable tape" "the tape \"d/disk.img\" $need" \
    "\"drives\": [ { $D, \"kind\": \"tape\" } ]"
refused_json "a writable floppy" "the floppy \"d/disk.img\" $need" \
    "\"drives\": [ { $D, \"kind\": \"floppy\" } ]"
refused_json "a writable second disk" "$need" \
    "\"drives\": [ { $D, \"overlay\": true }, { $D } ]"
refused_json "a writable disk without spaces" "$need" \
    "\"drives\":[{\"overlay\":false,$D}]"
refused_json "a writable disk over many lines" "$need" "\"drives\"
	:
	[ {
	\"file\"
	: \"d/disk.img\", \"product\":
	\"overlay\" } ]"
refused_json "overlay in a string" "$need" \
    "\"drives\": [ { $D, \"product\": \"overlay: true\" } ]"
refused_json "overlay twice" '"drives[].overlay" is there twice' \
    "\"drives\": [ { $D, \"overlay\": false, \"overlay\": true } ]"
refused_json "overlay as a string" 'bad value of "drives[].overlay"' \
    "\"drives\": [ { $D, \"overlay\": \"true\" } ]"
refused_json "an alias of readonly" 'unknown key "drives[].read_only"' \
    "\"drives\": [ { $D, \"read_only\": true } ]"
refused_json "an alias of file" 'unknown key "drives[].path"' \
    '"drives": [ { "path": "d/disk.img" } ]'
refused_json "a key in capitals" 'unknown key "Drives"' '"Drives": [ ]'
refused_json "an escaped key" 'a string with a backslash' \
    '"dr\u0069ves": [ ]'
refused_json "drives twice" '"drives" is there twice' \
    '"drives": [ ], "drives": [ ]'
refused_json "an unknown kind of drive" 'unknown drive kind "CDROM"' \
    "\"drives\": [ { $D, \"kind\": \"CDROM\" } ]"
refused_json "text after the JSON" 'JSON syntax error' '"name": "" } {'
refused_json "an absolute name" "$rel" '"boot": { "rom": "/etc/passwd" }'
refused_json "a name with .." "$rel" '"slots": { "0": "d/../../x" }'
refused_json "NVRAM in the assets" "$nv" '"boot": { "nvram": "d/nvram.bin" }'
refused_json "NVRAM with an absolute name" "$nv" \
    '"boot": { "nvram": "/tmp/nvram.bin" }'
refused_json "NVRAM with .." "$nv" '"boot": { "nvram": ".." }'
for a in '"udp": { "local_port": 5000 }' '"l2tpv3": true' '"tap": true' \
    '"type": "l2tpv3"' '"tapdev": "tap0"' '"remotes": [ "host:1701" ]' \
    '"forwards": [ "tcp:127.0.0.1:2323-:23" ]' \
    '"nat": { "forwards": [ "tcp:127.0.0.1:2323-:23" ] }'; do
	refused_json "network $a" "$net" "\"network\": { $a }"
done
refused_json "a display" '"display.enabled" must be false' \
    '"display": { "enabled": true }'
refused_json "telnet ports" '"serial.telnet" must be false' \
    '"serial": { "telnet": true }'
refused_json "a serial terminal window" '"serial.window" must be false' \
    '"serial": { "window": true }'
refused_json "devices" '"devices" must be empty' '"devices": [ "x" ]'

refused_json "an empty date" '"boot.date" is empty' '"boot": { "date": "" }'
refused_json "a date as a number" 'bad value of "boot.date"' \
    '"boot": { "date": 2026 }'

for a in d/disk.img b:d/disk.img t:d/disk.img ct:d/disk.img 0V:d/disk.img \
    'g16;63R:d/disk.img' 'o512R:d/disk.img' RV:d/disk.img; do
	refused "disk $a" "disk \"$a\"" "MACHINE='-E testmips'" "DISKS='$a'"
done
for a in '-d d/disk.img' '-dd/disk.img' '-L tap0' '-x' '-X' '-ix' '-s v:x' \
    '--config x' '-o --config' '--date' '-o --date' '--record x' '--vnc tcp:1' 'x.json'; do
	refused "option $a" "\"" "MACHINE='-E testmips'" "EXTRA_FLAGS='$a'"
done
refused "a machine.json in ARGS" "use MACHINE_JSON" ARGS=d/x.json
refused "a machine.json without .json" "use MACHINE_JSON" ARGS=d/config
refused "a machine.json in the assets" "MACHINE_JSON must be in the same" \
    MACHINE_JSON=../assets/d/config
echo '{ "gxemul": 1, "boot": { "nvram": "nvram.bin" } }' > \
    $B/guests/check-refused.json
refused "NVRAM with another name" "NVRAM: the name of d/other.bin isn't" \
    MACHINE_JSON=check-refused.json NVRAM=d/other.bin
refused "NVRAM without a machine.json" "NVRAM needs a MACHINE_JSON" \
    "MACHINE='-E testmips'" NVRAM=d/nvram.bin

#  A safe guest is started, with the names filled in, and a copy of the NVRAM,
#  which is removed afterwards:
cat > $B/guests/check-safe.json << 'EOF'
{ "gxemul": 1, "machine": { "type": "decstation", "memory_mb": 64 },
  "boot": { "rom": "d/rom.bin", "load": [ "0x1000:d/other.bin" ],
	"nvram": "nvram.bin", "bootarg": null },
  "drives": [ { "file": "d/disk.img", "id": 0, "overlay": true },
	{ "file": "d/disk.img", "kind": "tape", "readonly": true },
	{ "file": "d/disk.img", "kind": "cdrom" },
	{ "file": "", "kind": "tape" } ],
  "slots": { "0": "d/rom.bin" }, "devices": [ ],
  "network": { "mac": "", "nat": { "net": "10.0.0.0/8" } } }
EOF
cat > $B/guests/check-safe << 'EOF'
MACHINE_JSON=check-safe.json
NVRAM="d/nvram.bin d/nvram.bin.flash"
EOF
boot $B/fake check-safe
{ echo asset nvram.bin; echo asset nvram.bin.flash; } > $B/nvram.expected
if ! cmp -s $B/nvram.expected $B/fake.nvram ||
    ! grep -F "\"rom\": \"$B/assets/d/rom.bin\"" $B/fake.json > /dev/null ||
    ! grep -F "\"0x1000:$B/assets/d/other.bin\"" $B/fake.json > /dev/null ||
    ! grep -F "\"nvram\": \"$(cat $B/fake.dir)/nvram/nvram.bin\"" \
    $B/fake.json > /dev/null; then
	rc="$rc, wrong files"
fi
check_boot "runs a safe machine.json" 1 "exited prematurely" yes

cat > $B/guests/check-disks << 'EOF'
MACHINE="-E testmips"
DISKS="R:d/disk.img 1r:d/disk.img bc:d/disk.img 3Rg16;63;:d/disk.img 4tR:"
EOF
boot $B/fake check-disks
grep -F -e "-d 3Rg16;63;:$B/assets/d/disk.img -d 4tR:" $B/fake.args \
    > /dev/null || rc="$rc, wrong arguments"
check_boot "runs with protected disks" 1 "exited prematurely" yes

#  The guest always gets a date: the usual one, or its own.
#
#  has_date name expected-options: checks the result of boot
has_date()
{
	[ "$(grep -o -e '--date [^ ]*' $B/fake.args)" = "$2" ] ||
	    rc="$rc, wrong date"
	check_boot "$1" 1 "exited prematurely" yes
}

echo 'MACHINE="-E testmips"' > $B/guests/check-date
boot $B/fake check-date
has_date "sets the usual date" "--date 2026-12-26T14:00:00"
echo 'EXTRA_FLAGS="-M 64 --date 1995-02-03"' >> $B/guests/check-date
boot $B/fake check-date
has_date "keeps the date in EXTRA_FLAGS" "--date 1995-02-03"
echo 'MACHINE_JSON=check-date.json' > $B/guests/check-date
echo '{ "gxemul": 1, "boot": { "date": "1995-02-03" } }' > \
    $B/guests/check-date.json
boot $B/fake check-date
grep -F '"date": "1995-02-03"' $B/fake.json > /dev/null || rc="$rc, no date"
has_date "keeps the date in a machine.json" ""

echo "ASSETS=d/missing" > $B/guests/check-missing
boot $B/fake check-missing
check_boot "skips a guest without its assets" 77 "missing asset: d/missing" no

#  A run which is killed cleans up:
rm -f $B/fake.*
GXEMUL=$B/fake GXEMUL_ASSETS=$B/assets FAKE_OUT=$B/fake FAKE_SLEEP=30 \
    TMPDIR=$B/tmp sh test/boot.sh $B/guests/check-safe > $OUT/log 2>&1 &
pid=$!
n=0
while [ ! -f $B/fake.nvram ] && [ $n -lt 100 ]; do
	sleep 0.1
	n=$((n + 1))
done
kill $pid
wait $pid
rc=$?
echo "(killed)" >> $OUT/log
check_boot "cleans up when killed" 143 "(killed)" yes

#  --all, in a copy of the directory without guests:
mkdir -p $B/none/guests
cp test/boot.sh $B/none
echo '{ }' > $B/none/guests/x.json
GXEMUL=$B/fake sh $B/none/boot.sh --all > $OUT/log 2>&1
rc=$?
rm -f $B/fake.*
check_boot "--all fails without guests" 1 "no guest files" no

#  An expect passes only if its text was there, also when the emulator ends.
#  This program prints "ready", waits for a key, and halts a little later:
#
#	lui	t0,0xb000		(the console)
#	ori	t1,zero,'r'		(... and the other characters)
#	sb	t1,0(t0)
# 1:	lb	t1,0(t0)
#	beq	t1,zero,1b
#	nop
#	lui	t2,0x200
# 2:	bne	t2,zero,2b
#	addiu	t2,t2,-1
#	sb	zero,16(t0)		(halt)
# 3:	b	3b
#	nop
#
{
	printf '\074\010\260\000'
	for a in r e a d y; do
		printf "\\064\\011\\000$a\\241\\011\\000\\000"
	done
	printf '\201\011\000\000\021\040\377\376\000\000\000\000'
	printf '\074\012\002\000\025\100\377\377\045\112\377\377'
	printf '\241\000\000\020\020\000\377\377\000\000\000\000'
} > $B/assets/d/halt.bin
cksum $B/assets/d/* > $B/assets.cksum

#  halts name rc text steps...
halts()
{
	name=$1
	want_rc=$2
	text=$3
	shift 3
	{
		echo 'MACHINE="-E testmips"'
		echo 'ARGS="0x80010000:0:0x80010000:d/halt.bin"'
		printf '%s\n' "$@"
	} > $B/guests/check-halt
	boot $(pwd)/gxemul check-halt
	check_boot "$name" "$want_rc" "$text" no
}

halts "finds a string" 0 "PASS" 'expect ready 20'
halts "finds a regex" 0 "PASS" 'expect "r(x|e)ad" 20'
halts "string, but the emulator ends" 1 \
    "emulator ended while waiting for string 'login:'" \
    'expect ready 20' 'send x' 'expect "login:" 40'
halts "regex, but the emulator ends" 1 \
    "emulator ended while waiting for regex 'log(in|out):'" \
    'expect ready 20' 'send x' 'expect "log(in|out):" 40'
halts "string, but it times out" 1 "timed out waiting for string 'login:'" \
    'expect "login:" 1'

#  All characters arrive, also many equal ones. This program prints what is
#  typed:
#
#	lui	t0,0xb000		(the console)
# 1:	lb	t1,0(t0)
#	beq	t1,zero,1b
#	nop
#	b	1b
#	sb	t1,0(t0)
#
{
	printf '\074\010\260\000\201\011\000\000\021\040\377\376\000\000\000\000'
	printf '\020\000\377\374\241\011\000\000'
} > $B/assets/d/echo.bin
cksum $B/assets/d/* > $B/assets.cksum

X=xxxxxxxxxxxxxxxx
cat > $B/guests/check-send << EOF
MACHINE="-E testmips"
ARGS="0x80010000:0:0x80010000:d/echo.bin"
send "<$X$X$X$X>"
expect "<$X$X$X$X>" 20
EOF
boot $(pwd)/gxemul check-send
check_boot "sends equal characters" 0 "PASS" no

#  Also more of them than there is room for in the queue, while the machine is
#  paused (after an expect). These are numbers from 10000 on:
cat > $B/guests/check-send << 'EOF'
MACHINE="-E testmips"
ARGS="0x80010000:0:0x80010000:d/echo.bin"
numbers() {
	awk "BEGIN { for (i = $1; i < $2; i++) printf \"%i\", i }"
}
send "<"
expect "<" 20
send "$(numbers 10000 12000)>" 20
n=10000
while [ $n -lt 12000 ]; do
	expect "$(numbers $n $((n + 100)))" 20
	n=$((n + 100))
done
expect ">" 20
EOF
boot $(pwd)/gxemul check-send
check_boot "sends more than the queue has room for" 0 "PASS" no

#  ... but it doesn't wait forever for a guest that doesn't read them. (This
#  one just branches to itself.)
printf '\020\000\377\377\000\000\000\000' > $B/assets/d/spin.bin
cksum $B/assets/d/* > $B/assets.cksum
cat > $B/guests/check-send << EOF
MACHINE="-E testmips"
ARGS="0x80010000:0:0x80010000:d/spin.bin"
send "$(printf %05000d 0)" 1
EOF
boot $(pwd)/gxemul check-send
check_boot "stops sending to a guest that doesn't read" 1 \
    "timed out sending after 1s, with 905 characters left" no

#  The output of the control client is in the log after a failed step:
sh -c "GXEMUL_ASSETS=$B/assets TMPDIR=$B/tmp sh test/boot.sh \
    $B/guests/check-halt" > $OUT/log 2>&1
rc=$?
cat test/out/check-halt.log >> $OUT/log
rm -f test/out/check-halt.log
check_boot "keeps the client's output" 1 "gxemul --ctl: timed out" no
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

run "unknown machine type (-E)" 'emulation "nosuch" is unknown' \
    -q -A -E nosuch -V $ELF
run "unknown machine type and subtype (-E -e)" \
    'emulation "nosuch" (subtype "nosuch2") is unknown' \
    -q -A -E nosuch -e nosuch2 -V $ELF
run "unknown machine type with a known subtype (-E -e)" \
    'emulation "nosuch" (subtype "5000/200") is unknown' \
    -q -A -E nosuch -e 5000/200 -V $ELF
run "machine subtype without a type (-e)" "GXemul> quit" \
    -q -A -e 3max -V $ELF
run "long assignment (-c)" 0xffffffff80011234 \
    $TESTMIPS -c "pc=0x${Z}ffffffff80011234" $ELF
run "long boot file name (pmax -j)" "name is too long" \
    -q -A -E decstation -e 3max -V -o "" -j $(printf %01993d 0) $ELF
run "long socket path (--ctl)" "path is too long" --ctl unix:/$Z status

#  An unknown CPU:
echo quit | $TIMEOUT $GXEMUL -q -A -E testmips -C 24Kc $ELF > $OUT/log 2>&1
rc=$?
if [ $rc = 1 ] &&
    grep -F "unknown cpu type '24Kc'" $OUT/log > /dev/null; then
	pass "unknown CPU (-C)"
else
	echo "(exit code $rc)" >> $OUT/log
	fail "unknown CPU (-C)" $OUT/log
fi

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

#  SIGTERM should end the emulator also at the debugger's prompt, and remove the
#  socket: term_test <title> <ctl command> <args>. The command is answered when
#  the machine runs, or at the prompt.
term_test()
{
	title=$1
	cmd=$2
	shift 2
	$GXEMUL --control unix:$OUT/sock "$@" < /dev/null > $OUT/log 2>&1 &
	pid=$!
	i=0
	while [ ! -S $OUT/sock ] && [ $i -lt 20 ]; do
		sleep 1
		i=$((i + 1))
	done
	ctl $cmd >> $OUT/log
	kill $pid
	i=0
	while kill -0 $pid 2> /dev/null && [ $i -lt 20 ]; do
		sleep 1
		i=$((i + 1))
	done
	if kill -9 $pid 2> /dev/null; then
		echo "(still running after SIGTERM)" >> $OUT/log
	fi
	wait $pid 2> /dev/null
	rc=$?
	if [ $rc = 0 ] && [ ! -S $OUT/sock ]; then
		pass "$title"
	else
		echo "(exit code $rc)" >> $OUT/log
		rm -f $OUT/sock
		fail "$title" $OUT/log
	fi
}

#  (Windows has no SIGTERM.)
case $(uname -s) in
MINGW*|MSYS*|CYGWIN*)
	;;
*)	term_test "SIGTERM at the debugger's prompt" status $TESTMIPS $ELF
	term_test "SIGTERM after a pause" pause -q -A -E testmips \
	    0x80010000:test/FileLoader_NonsenseFile
	;;
esac

echo "ffffffff80012340 10 T short" > $OUT/symbols.txt
echo "ffffffff80012350 10 T s$Z$Z" >> $OUT/symbols.txt
$TIMEOUT $GXEMUL $TESTMIPS --control unix:$OUT/sock $ELF $OUT/symbols.txt \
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
	ctl disasm '{"addr":"0xffffffff80012344","count":1}'
	ctl disasm '{"addr":"0xffffffff80012354","count":1}'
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

#  The offset should be there once, also after a long name:
if grep '"symbol":"short+0x4"' $OUT/log > /dev/null &&
    grep "\"symbol\":\"s$Z$Z+0x4\"" $OUT/log > /dev/null; then
	pass "symbols in disasm"
else
	fail "symbols in disasm" $OUT/log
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

#  The bootinfo of a DECstation should be the same in each run, without anything
#  from the host after the "boot" string (which is followed by the next item):
for a in 1 2; do
	printf 'dump 0x8001fc00 0x8001fc80\nquit\n' |
	    $TIMEOUT $GXEMUL $PMAX $ELF 2>&1 | grep '^0x8001fc' > $OUT/bootinfo$a
done
cat $OUT/bootinfo1 $OUT/bootinfo2 > $OUT/log
if cmp $OUT/bootinfo1 $OUT/bootinfo2 >> $OUT/log 2>&1 &&
    grep '^0x8001fc10  02000000 626f6f74 00000000 00000000 ' $OUT/bootinfo1 \
    > /dev/null &&
    [ $(grep -c '^0x8001fc[2-5]0  00000000 00000000 00000000 00000000 ' \
    $OUT/bootinfo1) = 4 ] &&
    grep '^0x8001fc60  00000000 00000000 03000000 00000000 ' $OUT/bootinfo1 \
    > /dev/null; then
	pass "the same bootinfo in each run (pmax)"
else
	fail "the same bootinfo in each run (pmax)" $OUT/log
fi

#  Long input at the prompt, and a long name of a subsystem:
printf "pc=0x${Z}ffffffff80011234\nverbosity ${Z}x error\nquit\n" |
    $TIMEOUT $GXEMUL $TESTMIPS $ELF > $OUT/log 2>&1
if grep -x '0xffffffff80011234' $OUT/log > /dev/null; then
	pass "long input at the prompt"
else
	fail "long input at the prompt" $OUT/log
fi
run "long subsystem name (verbosity)" "${Z}x   error" \
    $TESTMIPS -c "verbosity ${Z}x error" $ELF

#  A name which is both a register and a symbol:
echo "ffffffff80012340 10 T sp" > $OUT/symbols.txt
commands "both a register and a symbol" testmips "$ELF $OUT/symbols.txt" \
    'print sp\nput w sp, 0\nput w 0xffffffff80011000, sp\nprint @sp\nprint #sp' \
    'Multiple matches. Try prefixing with $, #, or @.' \
    'for the address. Try prefixing with $, #, or @.' \
    'for the data value. Try prefixing with $, #, or @.' \
    '0xffffffff80012340' '0xffffffffa0007f00'

#  Files which can't be loaded: the whole message should be shown. The third one
#  also has the size of a floppy, which is only a warning.
run "file that doesn't exist" "$OUT/nosuch: No such file" $TESTMIPS $OUT/nosuch
#  (Windows can't open a directory at all.)
run "directory as a raw file" ": $OUT: " \
    $TESTMIPS 0x80010000:0:0x80010000:$OUT
dd if=/dev/zero of=$OUT/zeros.bin bs=1024 count=1440 2> /dev/null
run "unknown file format" "This is an unsupported binary format" \
    $TESTMIPS $OUT/zeros.bin
run "ELF file for another processor" "this is a MIPS ELF binary" \
    -q -A -E barem88k -V $ELF

#  Settings which don't have a value:
commands "settings without a value" testmips $ELF \
    'print verbose.x\nprint emul\nprint 0x1230+4' \
    'No match.' '0x1234'

#  Disassembly of branches backwards:
commands "branches backwards (unassemble)" testmips $ELF \
    "put w 0xffffffff80011000, 0x1500fffe
put w 0xffffffff80011004, 0x0500fffe
unassemble 0xffffffff80011000" \
    '1500fffe    bne	zr,t0,0xffffffff80010ffc' \
    '0500fffe    bltz	t0,0xffffffff80011000'

#  Disassembly of coprocessor instructions: moves, branches (also with the
#  address), arithmetic, COP1X, and those of coprocessor 0.
commands "coprocessor instructions (unassemble)" testmips $ELF \
    "put w 0xffffffff80011000, 0x40086000
put w 0xffffffff80011004, 0x40a87000
put w 0xffffffff80011008, 0x40088001
put w 0xffffffff8001100c, 0x44082000
put w 0xffffffff80011010, 0x44c8f800
put w 0xffffffff80011014, 0x4500fffe
put w 0xffffffff80011018, 0x45070002
put w 0xffffffff8001101c, 0x46262080
put w 0xffffffff80011020, 0x46002087
put w 0xffffffff80011024, 0x4620218d
put w 0xffffffff80011028, 0x462021a0
put w 0xffffffff8001102c, 0x4626203c
put w 0xffffffff80011030, 0x42000002
put w 0xffffffff80011034, 0x42000018
put w 0xffffffff80011038, 0x42000020
put w 0xffffffff8001103c, 0x46c62080
put w 0xffffffff80011040, 0x463f20bf
put w 0xffffffff80011044, 0x4c000000
put w 0xffffffff80011048, 0x48000000
put w 0xffffffff8001104c, 0x46802104
unassemble 0xffffffff80011000" \
    '40086000    mfc0	t0,status' \
    '40a87000    dmtc0	t0,epc' \
    '40088001    mfc0	t0,config,1' \
    '44082000    mfc1	t0,r4' \
    '44c8f800    ctc1	t0,r31' \
    '4500fffe    bc1f	0,0xffffffff80011010' \
    '45070002    bc1tl	1,0xffffffff80011024' \
    '46262080    add.d	r2,r4,r6' \
    '46002087    neg.s	r2,r4' \
    '4620218d    trunc.w.d	r6,r4' \
    '462021a0    cvt.s.d	r6,r4' \
    '4626203c    c.lt.d	cc0,r4,r6' \
    '42000002    tlbwi' \
    '42000018    eret' \
    '42000020    wait' \
    '46c62080    add.ps	r2,r4,r6' \
    '463f20bf    c.ngt.d	cc0,r4,r31' \
    '4c000000    cop1x	0x4c000000 (unimplemented)' \
    '48000000    cop2	0x48000000 (coprocessor not available)' \
    '46802104    sqrt.w	r4,r4'

commands "bit field instructions (unassemble)" barearm \
    0x20000:0:0x20000:test/FileLoader_NonsenseFile \
    "put w 0x20000, 0xe7c7321f
put w 0x20004, 0xe7c73216
unassemble 0x20000 0x20008" \
    'e7c7321fbfc	r3,4,4' 'e7c73216bfi	r3,r6,4,4'

#  Disassembly doesn't execute the instruction, or cause an exception:
commands "coprocessor instructions, without an FPU (unassemble)" baremips \
    "-C VR4181 $ELF" \
    "put w 0xffffffff80011000, 0x46262080
unassemble 0xffffffff80011000
print pc" \
    '46262080    add.d	r2,r4,r6' '0xffffffff800100f8'

#  COP3 isn't COP1X on this one:
commands "coprocessor 3 (unassemble)" baremips "-C R4400 $ELF" \
    "put w 0xffffffff80011000, 0x4c000000
unassemble 0xffffffff80011000" \
    '4c000000    cop3	0x4c000000 (coprocessor not available)'

#  The date that the guest's clock starts with. The PlayStation 2's is in RAM, as
#  BCD numbers, and in Japanese time (9 hours later). The minutes and seconds
#  aren't compared here. TZ is the host's time zone.
#
#  date_test name expected args...
date_test()
{
	name=$1
	expected=$2
	shift 2

	printf 'dump 0xa1fff010 0xa1fff020\nquit\n' |
	    TZ=EST5EDT $TIMEOUT $GXEMUL -q -A -V "$@" > $OUT/log 2>&1
	if grep "^0x00000000a1fff010  00....$expected 00000000 " $OUT/log \
	    > /dev/null; then
		pass "$name"
	else
		echo "(expected: $expected)" >> $OUT/log
		fail "$name" $OUT/log
	fi
}

#  (A machine.json is added to the list of recent machines in the home
#  directory, which mustn't be the user's.)
mkdir -p $OUT/home
HOME=$(pwd)/$OUT/home
XDG_CONFIG_HOME=$HOME/.config
APPDATA=$HOME
export HOME XDG_CONFIG_HOME APPDATA

PS2="-E playstation2"
date_test "date (--date)" "05 00040295" $PS2 --date 1995-02-03T20:05:06 $ELF
date_test "date without a time (--date)" "09 00290200" \
    $PS2 --date 2000-02-29 $ELF
cat > $OUT/date.json << EOF
{ "gxemul": 1, "machine": { "type": "playstation2" },
  "boot": { "load": [ "$(pwd)/$ELF" ], "date": "1995-02-03T20:05" } }
EOF
date_test "date in a machine.json" "05 00040295" $OUT/date.json
date_test "--date comes before the one in a machine.json" "09 00290200" \
    --date 2000-02-29 $OUT/date.json
run "invalid date (--date)" '"2026-02-29" isn'"'"'t valid' \
    $TESTMIPS --date 2026-02-29 $ELF
sed 's/1995-02-03T/1995-02-30T/' $OUT/date.json > $OUT/baddate.json
run "invalid date in a machine.json" '"1995-02-30T20:05" isn'"'"'t valid' \
    -q -A -V --control unix:$OUT/sock2 $OUT/baddate.json

#  The MCP client should be told why there is no connection:
echo '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"status"}}' |
    $TIMEOUT $GXEMUL --mcp unix:/$Z 2> /dev/null > $OUT/log
if grep -F 'path is too long' $OUT/log > /dev/null; then
	pass "long socket path (--mcp)"
else
	fail "long socket path (--mcp)" $OUT/log
fi

#  The list of tools, one per line. (It needs no connection.)
echo '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' |
    $TIMEOUT $GXEMUL --mcp unix:$OUT/nosock 2> /dev/null |
    sed 's/{"name":/\
&/g' > $OUT/log
if grep '^{"name":"run_until"' $OUT/log |
    grep -F 'if written in the result is less' > /dev/null; then
	pass "run_until's help says how much was typed (--mcp)"
else
	fail "run_until's help says how much was typed (--mcp)" $OUT/log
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
