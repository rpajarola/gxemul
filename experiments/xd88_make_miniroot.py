#!/usr/bin/env python3
"""
Synthesize a bootable Tektronix XD88/01 UTekV 3.2d miniroot SIMH .tap image
directly from the UTekV 3.2d distribution tape (utekv-3.2d.tap).

Boot EPROM v1.4's `t` (tc_boot) reads:
  - File 0: 512-byte Tape VTOC (struct bdi_vtoc, VT_SANE=0x600ddeee,
            VT_VERTAP=0xa0000001) locating VT_MINIROOT (0x2000) and
            VT_LOADER (0x1000).
  - File 1: S51K (Fs2b, 1024-byte block, FsMAGIC=0xfd187e21) RAM-disk
            miniroot filesystem loaded into DRAM by the EPROM.
  - File 2: Stock XD88/01 /unix COFF kernel from utekv-3.2d.tap file 6.

When booted from tape, /unix's _teksetup() sees miniroot_size != 0 in
diags_config, sets rootdev to the RAM-disk (major 5, minor 0), mounts the
miniroot read-write, and drops into a single-user installation shell (with
no /etc/getty, so Tektronix's INSTALL script automatically defaults
ROOTDIR=/mnt/./).

Usage:
  xd88_make_miniroot.py utekv-3.2d.tap xd88s01_miniroot.tap [--size-mb 4]
"""

import argparse
import os
import stat
import struct
import sys
import time

BSIZE = 1024
INOPB = 16
NICFREE = 50
NICINOD = 100

FS_MAGIC = 0xFD187E21
FS_2B = 2
FS_OKAY = 0x7C269D38

VT_SANE = 0x600DDEEE
VT_VERTAP = 0xA0000001
VT_LOADER = 0x1000
VT_MINIROOT = 0x2000

# Essential files extracted from utekv-3.2d.tap (file 7 = XD88.core,
# file 6 = XD8801.core.uniq). Intentionally omits /etc/getty so Tektronix's
# INSTALL script detects miniroot mode and defaults ROOTDIR=/mnt/./.
MINIROOT_FILES_F7 = [
    "etc/init",
    "etc/scsifmt",
    "etc/fmthard",
    "etc/prtvtoc",
    "etc/newfs",
    "etc/mount",
    "etc/umount",
    "etc/fsck",
    "etc/fsstat",
    "etc/mknod",
    "etc/prtconf",
    "etc/shutdown",
    "etc/uadmin",
    "etc/vtoc.156",
    "etc/vtoc.300",
    "etc/vtoc.600",
    "etc/passwd",
    "etc/group",
    "etc/TIMEZONE",
    "bin/sh",
    "bin/mt",
    "bin/cpio",
    "bin/dd",
    "bin/ls",
    "bin/cat",
    "bin/mkdir",
    "bin/rm",
    "bin/mv",
    "bin/cp",
    "bin/ln",
    "bin/chmod",
    "bin/chown",
    "bin/chgrp",
    "bin/sed",
    "bin/expr",
    "bin/grep",
    "bin/sort",
    "bin/sync",
    "bin/uname",
    "bin/stty",
    "bin/true",
    "bin/false",
    "bin/df",
    "bin/ps",
    "bin/pwd",
    "bin/echo",
    "bin/basename",
    "bin/dirname",
    "bin/touch",
    "bin/find",
    "bin/cmp",
    "bin/sleep",
    "bin/ed",
    "bin/kill",
    "bin/date",
    "bin/wc",
    "bin/tail",
    "usr/bin/awk",
    "usr/bin/id",
    "usr/bin/tr",
    "usr/bin/cut",
    "usr/bin/uniq",
    "usr/lib/bom/comply",
]

MINIROOT_FILES_F6 = [
    "etc/mkboot",
    "etc/mkdev",
]

MINIROOT_INITTAB = (
    "is:2:initdefault:\n"
    "sh:2:respawn:/etc/miniroot.sh </dev/console >/dev/console 2>&1\n"
)

MINIROOT_SH = """#!/bin/sh
PATH=/bin:/etc:/usr/bin:/usr/lib/bom
HOME=/
TERM=vt100
export PATH HOME TERM
stty echo icrnl onlcr erase '^H' kill '^U' intr '^C' 2>/dev/null
echo ""
echo "Tektronix XD88/01 UTekV 3.2d Miniroot"
echo "-------------------------------------"
echo "To install UTekV 3.2d onto SCSI disk ID 0:"
echo "  1. /etc/scsifmt /dev/rdsk/c-0d00sf        (choose 2, y, 1, y)"
echo "  2. /etc/fmthard -s /etc/vtoc.156 /dev/rdsk/c-0d00sf"
echo "  3. /etc/newfs /dev/rdsk/c-0d00s0 && /etc/newfs /dev/rdsk/c-0d00s2"
echo "  4. mount -f FFS /dev/dsk/c-0d00s0 /mnt"
echo "  5. Load utekv-3.2d.tap in SCSI tape 2 (Media -> Load... or 'media load 2 ...')"
echo "  6. cd /mnt && mt -f /dev/rmt/ctapen rewind && cpio -idumvB -I /dev/rmt/ctapen"
echo "  7. ./INSTALL   (or MACH_TYPE=XD88/10 ./INSTALL for an XD88/10 disk)"
echo ""
exec /bin/sh
"""


def read_tap_files(path, wanted):
    """Read selected 0-indexed tape files from a SIMH .tap image."""
    wanted_set = set(wanted)
    out = {}
    with open(path, "rb") as f:
        fileno = 0
        chunks = []
        while True:
            hdr = f.read(4)
            if len(hdr) < 4:
                break
            n = struct.unpack("<I", hdr)[0]
            if n == 0:
                if fileno in wanted_set:
                    out[fileno] = b"".join(chunks)
                    chunks = []
                    if len(out) == len(wanted_set):
                        break
                fileno += 1
                continue
            if n == 0xFFFFFFFF:
                break
            length = n & 0x7FFFFFFF
            padded = (length + 1) & ~1
            if fileno in wanted_set:
                chunks.append(f.read(padded)[:length])
            else:
                f.seek(padded, 1)
            f.seek(4, 1)
    return out


def parse_cpio_bin(data):
    """Parse big-endian SVR3 binary cpio (magic 070707) into a dict."""
    pos = 0
    files = {}
    while pos + 26 <= len(data):
        (
            magic, _dev, _ino, mode, uid, gid, _nlink, rdev,
            _mt_h, _mt_l, namesize, sz_h, sz_l,
        ) = struct.unpack(">HHHHHHHHHHHHH", data[pos:pos + 26])
        if magic != 0o070707:
            break
        pos += 26
        name = data[pos:pos + namesize].rstrip(b"\x00").decode("latin1")
        pos += namesize + (namesize & 1)
        fsize = (sz_h << 16) | sz_l
        content = data[pos:pos + fsize]
        pos += fsize + (fsize & 1)
        if name == "TRAILER!!!":
            break
        files[name] = (mode, uid, gid, rdev, content)
    return files


class S51KBuilder:
    """Build a big-endian M88K SVR3 S51K (Fs2b, 1 KB block) filesystem image."""

    def __init__(self, total_blocks=4096, inode_blocks=32, timestamp=None):
        self.total_blocks = total_blocks
        self.inode_blocks = inode_blocks
        self.isize = 2 + inode_blocks  # first data block number
        self.max_inodes = inode_blocks * INOPB
        self.ts = int(timestamp if timestamp is not None else time.time())

        self.buf = bytearray(total_blocks * BSIZE)
        self.next_block = self.isize
        self.next_ino = 2  # inode 1 is reserved (bad blocks); inode 2 is /

        # inodes[ino] = dict(mode, nlink, uid, gid, size, addrs, rdev, entries)
        self.inodes = {}
        self.dirs = {}  # path -> ino

        # Create root directory (inode 2)
        self._alloc_dir("/", parent_ino=2, mode=0o040755)

    def _alloc_block(self):
        if self.next_block >= self.total_blocks:
            raise RuntimeError("S51K image out of space; increase --size-mb")
        b = self.next_block
        self.next_block += 1
        return b

    def _alloc_ino(self):
        if self.next_ino > self.max_inodes:
            raise RuntimeError("S51K image out of inodes")
        ino = self.next_ino
        self.next_ino += 1
        return ino

    def _alloc_dir(self, path, parent_ino, mode=0o040755):
        ino = self._alloc_ino()
        self.inodes[ino] = {
            "mode": mode,
            "nlink": 2,
            "uid": 0,
            "gid": 0,
            "size": 0,
            "data": None,
            "rdev": 0,
            "entries": [(".", ino), ("..", parent_ino)],
        }
        self.dirs[path] = ino
        return ino

    def ensure_dir(self, path, mode=0o040755):
        path = "/" + path.strip("/")
        if path in self.dirs:
            return self.dirs[path]
        parent_path = os.path.dirname(path)
        parent_ino = self.ensure_dir(parent_path)
        name = os.path.basename(path)
        if len(name) > 14:
            raise ValueError(f"S51K directory name too long (>14): {name}")
        ino = self._alloc_dir(path, parent_ino, mode=mode)
        self.inodes[parent_ino]["entries"].append((name, ino))
        self.inodes[parent_ino]["nlink"] += 1
        return ino

    def add_file(self, path, content, mode=0o100644, uid=0, gid=0):
        path = "/" + path.strip("/")
        parent_ino = self.ensure_dir(os.path.dirname(path))
        name = os.path.basename(path)
        if len(name) > 14:
            raise ValueError(f"S51K filename too long (>14): {name}")
        ino = self._alloc_ino()
        self.inodes[ino] = {
            "mode": (mode & 0o7777) | stat.S_IFREG,
            "nlink": 1,
            "uid": uid,
            "gid": gid,
            "size": len(content),
            "data": content,
            "rdev": 0,
            "entries": None,
        }
        self.inodes[parent_ino]["entries"].append((name, ino))
        return ino

    def add_dev(self, path, dev_type, major, minor, mode=0o600):
        path = "/" + path.strip("/")
        parent_ino = self.ensure_dir(os.path.dirname(path))
        name = os.path.basename(path)
        if len(name) > 14:
            raise ValueError(f"S51K dev name too long (>14): {name}")
        ino = self._alloc_ino()
        ifmt = stat.S_IFBLK if dev_type == "b" else stat.S_IFCHR
        self.inodes[ino] = {
            "mode": (mode & 0o7777) | ifmt,
            "nlink": 1,
            "uid": 0,
            "gid": 0,
            "size": 0,
            "data": b"",
            "rdev": ((major & 0xFF) << 8) | (minor & 0xFF),
            "entries": None,
        }
        self.inodes[parent_ino]["entries"].append((name, ino))
        return ino

    def add_hardlink(self, target_ino, link_path):
        link_path = "/" + link_path.strip("/")
        parent_ino = self.ensure_dir(os.path.dirname(link_path))
        name = os.path.basename(link_path)
        if len(name) > 14:
            raise ValueError(f"S51K link name too long (>14): {name}")
        self.inodes[parent_ino]["entries"].append((name, target_ino))
        self.inodes[target_ino]["nlink"] += 1

    def _write_data_blocks(self, data):
        """Write file/directory data and return 13 block addresses (di_addr)."""
        addrs = [0] * 13
        if not data:
            return addrs
        nblks = (len(data) + BSIZE - 1) // BSIZE
        blks = []
        for i in range(nblks):
            b = self._alloc_block()
            chunk = data[i * BSIZE:(i + 1) * BSIZE]
            self.buf[b * BSIZE:b * BSIZE + len(chunk)] = chunk
            blks.append(b)

        # Direct blocks 0..9
        for i in range(min(10, nblks)):
            addrs[i] = blks[i]
        if nblks <= 10:
            return addrs

        # Single indirect block (slot 10): 256 x 4-byte BE block numbers
        rem = blks[10:]
        nindir = BSIZE // 4  # 256
        ind1 = self._alloc_block()
        addrs[10] = ind1
        first_chunk = rem[:nindir]
        for idx, b in enumerate(first_chunk):
            struct.pack_into(">I", self.buf, ind1 * BSIZE + idx * 4, b)
        rem = rem[nindir:]
        if not rem:
            return addrs

        # Double indirect block (slot 11)
        ind2 = self._alloc_block()
        addrs[11] = ind2
        p_idx = 0
        while rem:
            sub = self._alloc_block()
            struct.pack_into(">I", self.buf, ind2 * BSIZE + p_idx * 4, sub)
            p_idx += 1
            for idx, b in enumerate(rem[:nindir]):
                struct.pack_into(">I", self.buf, sub * BSIZE + idx * 4, b)
            rem = rem[nindir:]
        return addrs

    def _encode_di_addr(self, addrs):
        out = bytearray(39)
        for i, v in enumerate(addrs):
            out[i * 3] = (v >> 16) & 0xFF
            out[i * 3 + 1] = (v >> 8) & 0xFF
            out[i * 3 + 2] = v & 0xFF
        return bytes(out)

    def build(self):
        # 1. Materialize directories and regular files into blocks & write inodes
        for ino, info in sorted(self.inodes.items()):
            if info["entries"] is not None:
                dir_bytes = bytearray()
                for ename, eino in info["entries"]:
                    eb = ename.encode("latin1")[:14].ljust(14, b"\x00")
                    dir_bytes += struct.pack(">H", eino) + eb
                info["size"] = len(dir_bytes)
                addrs = self._write_data_blocks(bytes(dir_bytes))
            elif stat.S_ISCHR(info["mode"]) or stat.S_ISBLK(info["mode"]):
                addrs = [0] * 13
                addrs[0] = info["rdev"]
            else:
                addrs = self._write_data_blocks(info["data"])

            di_addr = self._encode_di_addr(addrs)
            dinode = struct.pack(
                ">HhHHI39sBIII",
                info["mode"],
                info["nlink"],
                info["uid"],
                info["gid"],
                info["size"],
                di_addr,
                0,
                self.ts,
                self.ts,
                self.ts,
            )
            blk = (ino + 2 * INOPB - 1) >> 4
            slot = (ino + 2 * INOPB - 1) & 15
            off = blk * BSIZE + slot * 64
            self.buf[off:off + 64] = dinode

        # 2. Build S51K free-block list (standard SVR3 free-list chain)
        free_blocks = list(range(self.next_block, self.total_blocks))
        tfree = len(free_blocks)
        s_free = [0] * NICFREE
        s_nfree = 1  # s_free[0] = 0 is the end-of-list sentinel

        # Push free blocks in reverse order so lower blocks are allocated first
        for b in reversed(free_blocks):
            if s_nfree == NICFREE:
                # Spill current list into block b (struct fblk)
                struct.pack_into(">I", self.buf, b * BSIZE, s_nfree)
                for idx in range(NICFREE):
                    struct.pack_into(
                        ">I", self.buf, b * BSIZE + 4 + idx * 4, s_free[idx]
                    )
                s_free = [0] * NICFREE
                s_free[0] = b
                s_nfree = 1
            else:
                s_free[s_nfree] = b
                s_nfree += 1

        # 3. Populate free-inode cache in superblock
        free_inodes = list(range(self.next_ino, self.max_inodes + 1))
        tinode = len(free_inodes)
        cached_inodes = free_inodes[:NICINOD]
        s_ninode = len(cached_inodes)
        s_inode = cached_inodes + [0] * (NICINOD - s_ninode)

        # 4. Pack 512-byte superblock at byte offset 512 (SUPERB = 1)
        sb = bytearray(512)
        struct.pack_into(">HHIhH", sb, 0, self.isize, 0, self.total_blocks, s_nfree, 0)
        for i in range(NICFREE):
            struct.pack_into(">I", sb, 12 + i * 4, s_free[i])
        struct.pack_into(">h", sb, 212, s_ninode)
        for i in range(NICINOD):
            struct.pack_into(">H", sb, 214 + i * 2, s_inode[i])
        # s_flock, s_ilock, s_fmod, s_ronly, s_pad3 (offsets 414..419) = 0
        struct.pack_into(">I", sb, 420, self.ts)
        # s_dinfo[4] (offsets 424..431) = 0
        struct.pack_into(
            ">IH6s6sH",
            sb,
            432,
            tfree,
            tinode,
            b"mini\x00\x00",
            b"xd88\x00\x00",
            0,
        )
        # s_fill[12] (offsets 452..499) = 0
        s_state = (FS_OKAY - self.ts) & 0xFFFFFFFF
        struct.pack_into(">III", sb, 500, s_state, FS_MAGIC, FS_2B)
        self.buf[512:1024] = sb
        return bytes(self.buf), tfree, tinode


def write_simh_file(f, data):
    """Write a tape file as 512-byte SIMH records followed by a tape mark."""
    pos = 0
    while pos < len(data):
        blk = data[pos:pos + 512]
        if len(blk) < 512:
            blk = blk + b"\x00" * (512 - len(blk))
        f.write(struct.pack("<I", 512) + blk + struct.pack("<I", 512))
        pos += 512
    f.write(struct.pack("<I", 0))


def make_tape_vtoc(miniroot_blks, unix_blks):
    """Build 512-byte Tektronix Tape VTOC (struct bdi_vtoc)."""
    vtoc = bytearray(512)
    struct.pack_into(
        ">IHHIII8sHBB",
        vtoc,
        0,
        0, 0, 0, 0,
        VT_SANE,
        VT_VERTAP,
        b"XD88S01\x00",
        512,
        2,
        32,
    )
    # Partition 0: VT_MINIROOT at tape file 1
    struct.pack_into(">HHII", vtoc, 128 + 0 * 12, VT_MINIROOT, 0x01, 1, miniroot_blks)
    # Partition 1: VT_LOADER (/unix) at tape file 2
    struct.pack_into(">HHII", vtoc, 128 + 1 * 12, VT_LOADER, 0x01, 2, unix_blks)
    return bytes(vtoc)


def main():
    ap = argparse.ArgumentParser(
        description="Synthesize a bootable Tektronix XD88/01 UTekV 3.2d miniroot .tap"
    )
    ap.add_argument("dist_tap", help="Path to UTekV 3.2d distribution tape (utekv-3.2d.tap)")
    ap.add_argument("out_tap", help="Output bootable miniroot SIMH .tap path")
    ap.add_argument(
        "--size-mb", type=int, default=4,
        help="Miniroot RAM-disk size in MB (default: 4)"
    )
    args = ap.parse_args()

    print(f"Reading files 6 and 7 from {args.dist_tap}...")
    tap_files = read_tap_files(args.dist_tap, [6, 7])
    if 6 not in tap_files or 7 not in tap_files:
        sys.exit("Error: distribution tape is missing file 6 (XD8801.core.uniq) or file 7 (XD88.core)")

    f6 = parse_cpio_bin(tap_files[6])
    f7 = parse_cpio_bin(tap_files[7])
    if "unix" not in f6:
        sys.exit("Error: file 6 does not contain XD88/01 'unix' kernel")

    unix_kernel = f6["unix"][4]

    fs = S51KBuilder(total_blocks=args.size_mb * 1024, inode_blocks=32)
    for d in ["mnt", "tmp", "dev", "dev/dsk", "dev/rdsk", "dev/rmt", "usr/lib/bom"]:
        fs.ensure_dir(d, mode=0o040777 if d == "tmp" else 0o040755)

    for rel in MINIROOT_FILES_F7:
        if rel not in f7:
            sys.exit(f"Error: {rel} not found in tape file 7")
        mode, uid, gid, _rdev, content = f7[rel]
        fs.add_file(rel, content, mode=mode, uid=uid, gid=gid)

    for rel in MINIROOT_FILES_F6:
        if rel not in f6:
            sys.exit(f"Error: {rel} not found in tape file 6")
        mode, uid, gid, _rdev, content = f6[rel]
        fs.add_file(rel, content, mode=mode, uid=uid, gid=gid)

    fs.add_file("etc/inittab", MINIROOT_INITTAB.encode("ascii"), mode=0o100644)
    fs.add_file("etc/miniroot.sh", MINIROOT_SH.encode("ascii"), mode=0o100755)
    fs.add_file("etc/mnttab", b"", mode=0o100644)

    # Standard console / tty / null devices (from etc/mkdev)
    cons_ino = fs.add_dev("dev/console", "c", 19, 0, mode=0o622)
    fs.add_hardlink(cons_ino, "dev/syscon")
    fs.add_hardlink(cons_ino, "dev/systty")
    fs.add_dev("dev/tty", "c", 2, 0, mode=0o666)
    fs.add_dev("dev/mem", "c", 3, 0, mode=0o640)
    fs.add_dev("dev/kmem", "c", 3, 1, mode=0o640)
    fs.add_dev("dev/null", "c", 3, 2, mode=0o666)

    # SCSI disk devices for IDs 0, 3, 4, 5, 6 (ID 1 = floppy, ID 2 = tape)
    for scsi_id in (0, 3, 4, 5, 6):
        base = scsi_id * 32
        d0 = fs.add_dev(f"dev/dsk/c-0d{scsi_id}0s0", "b", 80, base + 0)
        fs.add_dev(f"dev/dsk/c-0d{scsi_id}0s1", "b", 80, base + 1)
        d2 = fs.add_dev(f"dev/dsk/c-0d{scsi_id}0s2", "b", 80, base + 2)
        r0 = fs.add_dev(f"dev/rdsk/c-0d{scsi_id}0s0", "c", 80, base + 0)
        r2 = fs.add_dev(f"dev/rdsk/c-0d{scsi_id}0s2", "c", 80, base + 2)
        fs.add_dev(f"dev/rdsk/c-0d{scsi_id}0s7", "c", 80, base + 7)
        fs.add_dev(f"dev/rdsk/c-0d{scsi_id}0s8", "c", 80, base + 8)
        fs.add_dev(f"dev/rdsk/c-0d{scsi_id}0sf", "c", 80, base + 15)
        if scsi_id == 0:
            fs.add_hardlink(d0, "dev/dsk/root")
            fs.add_hardlink(d2, "dev/dsk/usr2")
            fs.add_hardlink(r0, "dev/rdsk/root")
            fs.add_hardlink(r2, "dev/rdsk/usr2")

    # SCSI cartridge tape devices at ID 2 (rewinding & non-rewinding)
    t_rew = fs.add_dev("dev/rmt/c-0d20s0", "c", 112, 64, mode=0o666)
    t_nrw = fs.add_dev("dev/rmt/c-0d20s0n", "c", 112, 66, mode=0o666)
    fs.add_hardlink(t_rew, "dev/rmt/ctape")
    fs.add_hardlink(t_nrw, "dev/rmt/ctapen")

    miniroot_img, tfree, tinode = fs.build()
    miniroot_blks = len(miniroot_img) // 512
    unix_blks = (len(unix_kernel) + 511) // 512
    vtoc = make_tape_vtoc(miniroot_blks, unix_blks)

    with open(args.out_tap, "wb") as f:
        write_simh_file(f, vtoc)
        write_simh_file(f, miniroot_img)
        write_simh_file(f, unix_kernel)
        f.write(struct.pack("<II", 0, 0xFFFFFFFF))

    print(
        f"Wrote {args.out_tap}: miniroot={len(miniroot_img)} bytes "
        f"({tfree} KB free, {tinode} free inodes), unix={len(unix_kernel)} bytes"
    )


if __name__ == "__main__":
    main()
