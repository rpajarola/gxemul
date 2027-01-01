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
 *  Curated workstation templates (machine_templates()) and legacy per-model
 *  presets (machine_presets()).  Each template describes a concrete, ready-to-
 *  use machine configuration with sensible defaults for memory, firmware ROMs,
 *  primary disk size/model, installation media slot, display/terminal, and
 *  portable host network profile.
 */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "machine_config.h"


#define	N_ITEMS(a)	((int) (sizeof(a) / sizeof((a)[0])))


/*  ROM / option ROM / seed NVRAM descriptors per template:  */

static const struct mc_template_rom roms_dec_3max[] = {
	{ "KN02 System ROM", "", MC_ROM_SLOT_SYSTEM, false },
	{ "PMAZ-AA SCSI Option ROM (slot 5)", "", 5, false },
	{ "PMAD-AA Ethernet Option ROM (slot 6)", "", 6, false },
};

static const struct mc_template_rom roms_dec_3maxplus[] = {
	{ "KN03-AA System ROM", "", MC_ROM_SLOT_SYSTEM, false },
	{ "PMAG-BA Graphics Option ROM (slot 0)", "", 0, false },
};

static const struct mc_template_rom roms_dec_3min[] = {
	{ "KN02-BA System ROM", "", MC_ROM_SLOT_SYSTEM, false },
	{ "PMAG-BA Graphics Option ROM (slot 0)", "", 0, false },
};

static const struct mc_template_rom roms_dec_pmax[] = {
	{ "KN01 System ROM", "", MC_ROM_SLOT_SYSTEM, false },
};

static const struct mc_template_rom roms_sgi_ip6[] = {
	{ "Personal IRIS 4D/20 PROM (4D1-3.1)", "ip6prom.bin",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_dec3000_400[] = {
	{ "DEC 3000/400 SRM Firmware", "dec3000_srm.bin",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_jensen[] = {
	{ "DECpc AXP 150 Firmware v1.3", "jensen_v1_3.rom",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_avanti[] = {
	{ "AlphaStation DROM + SRM V7.0 Flash", "avanti.rom",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_mvme181[] = {
	{ "181Bug EPROM (512 KB)", "181bug.bin", MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_mvme187[] = {
	{ "187Bug Firmware v2.2", "187bug2.2.bin", MC_ROM_SLOT_SYSTEM, false },
};

static const struct mc_template_rom roms_mvme188[] = {
	{ "188Bug Firmware v5.2", "188bug5.2.bin", MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_tp881v[] = {
	{ "TPROM V5.04 EPROM", "tp881v_5.04.bin", MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_luna88k[] = {
	{ "OMRON LUNA-88K Monitor EPROM", "luna88k_1.22.bin",
	  MC_ROM_SLOT_SYSTEM, false },
};

static const struct mc_template_rom roms_luna88k2[] = {
	{ "OMRON LUNA-88K2 Monitor EPROM", "luna88k2_1.37.bin",
	  MC_ROM_SLOT_SYSTEM, false },
};

static const struct mc_template_rom roms_ncd88k[] = {
	{ "NCD Boot Monitor V2.7.3 EPROM", "ncd88k_2.7.3.bin",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_aviion[] = {
	{ "AViiON 4600 SCM EPROM (512 KB)", "av4600_scm.bin",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_xd88_01[] = {
	{ "Tektronix XD88 Boot EPROM v1.4", "xd88_v1.4.bin",
	  MC_ROM_SLOT_SYSTEM, true },
};

static const struct mc_template_rom roms_ibm860[] = {
	{ "Personal Power System Firmware", "P91G1671.IMG",
	  MC_ROM_SLOT_SYSTEM, true },
	{ "Seed NVRAM (optional)", "860.nvram", MC_ROM_SLOT_NVRAM, false },
};

static const struct mc_template_rom roms_ibm850[] = {
	{ "Personal Power System Firmware", "P91G1671.IMG",
	  MC_ROM_SLOT_SYSTEM, true },
	{ "Seed NVRAM (OS/2, optional)", "850.nvram.os2",
	  MC_ROM_SLOT_NVRAM, false },
};


static const struct machine_template templates[] = {
	{
		"decstation_3max",
		"DECstation 5000/200 (3MAX)",
		"DEC", "MIPS",
		"decstation", "3max",
		"Runs the real KN02 system ROM (with SCSI slot 5 and Ethernet "
		"slot 6 option ROMs), or leave the system ROM empty to boot "
		"NetBSD, OpenBSD, Ultrix, or Sprite with built-in PROM "
		"emulation.",
		"Ultrix 4.5 / NetBSD / OpenBSD / Sprite",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "OS installation CD-ROM (.iso)",
		N_ITEMS(roms_dec_3max), roms_dec_3max,
		"{ \"gxemul\": 1, \"name\": \"DECstation 5000/200\","
		"  \"machine\": { \"type\": \"decstation\", \"model\": \"3max\","
		"                 \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"bootarg\": \"-a\","
		"             \"nvram\": \"nvram.bin\", \"skip_failing_tests\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"decstation_3maxplus",
		"DECstation 5000/240 (3MAXPLUS)",
		"DEC", "MIPS",
		"decstation", "3maxplus",
		"Runs the real KN03-AA system ROM: choose its image under "
		"Firmware, and for a graphics console, the PMAG-BA option ROM "
		"image for slot 0 there too. The SCSI controller and Ethernet "
		"interface are built in, so they need no option ROM images. "
		"With PROM emulation instead (a checkbox under Firmware), no "
		"ROM image is needed.",
		"Ultrix / NetBSD / OpenBSD",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "OS installation CD-ROM (.iso)",
		N_ITEMS(roms_dec_3maxplus), roms_dec_3maxplus,
		"{ \"gxemul\": 1, \"name\": \"DECstation 5000/240\","
		"  \"machine\": { \"type\": \"decstation\", \"model\": \"3maxplus\","
		"                 \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"bootarg\": \"-a\","
		"             \"nvram\": \"nvram.bin\", \"skip_failing_tests\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"decstation_3min",
		"DECstation 5000/1xx (3MIN)",
		"DEC", "MIPS",
		"decstation", "3min",
		"Runs the real KN02-BA system ROM: choose its image under "
		"Firmware, and for a graphics console, the PMAG-BA option ROM "
		"image for slot 0 there too. With PROM emulation "
		"instead (a checkbox under Firmware), no ROM image is needed.",
		"Ultrix / NetBSD / OpenBSD",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "OS installation CD-ROM (.iso)",
		N_ITEMS(roms_dec_3min), roms_dec_3min,
		"{ \"gxemul\": 1, \"name\": \"DECstation 5000/1xx\","
		"  \"machine\": { \"type\": \"decstation\", \"model\": \"3min\","
		"                 \"memory_mb\": 32 },"
		"  \"boot\": { \"prom_emulation\": false, \"bootarg\": \"-a\","
		"             \"nvram\": \"nvram.bin\", \"skip_failing_tests\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"decstation_pmax",
		"DECstation 3100 (PMAX)",
		"DEC", "MIPS",
		"decstation", "pmax",
		"The first MIPS DECstation, with a serial console, and a disk "
		"and CD-ROM. Runs the real KN01 system ROM (choose its image "
		"under Firmware), or PROM emulation (a checkbox there).",
		"Ultrix 3.1d / 4.5 / NetBSD / Sprite",
		true, 1024, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "OS installation CD-ROM (.iso)",
		N_ITEMS(roms_dec_pmax), roms_dec_pmax,
		"{ \"gxemul\": 1, \"name\": \"DECstation 3100\","
		"  \"machine\": { \"type\": \"decstation\", \"model\": \"pmax\","
		"                 \"memory_mb\": 24 },"
		"  \"boot\": { \"prom_emulation\": false, \"bootarg\": \"-a\","
		"             \"nvram\": \"nvram.bin\", \"skip_failing_tests\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" } }"
	},
	{
		"sgi_ip6",
		"SGI Personal IRIS 4D/20 (IP6)",
		"SGI", "MIPS",
		"sgi", "ip6",
		"SGI Personal IRIS 4D/20 (IP6), an R2000A with 16 MB. Runs "
		"the real PROM (4D1-3.1; choose its image under Firmware, "
		"there is no PROM emulation), and installs and runs IRIX "
		"4.0.5. This PROM boots from disks only: to install, add the "
		"IRIX CD-ROM image as a read-only disk with ID 6. With the "
		"display, it has GR1 graphics, keyboard and mouse, and the "
		"serial ports are on telnet; see doc/machine_sgi_ip6.html.",
		"IRIX 4.0.5",
		true, 1024, 1, NULL,
		MC_DRIVE_DISK, 6, true,
		"IRIX 4.0.5 CD-ROM image (attached as read-only SCSI disk ID 6)",
		N_ITEMS(roms_sgi_ip6), roms_sgi_ip6,
		"{ \"gxemul\": 1, \"name\": \"Personal IRIS 4D/20\","
		"  \"machine\": { \"type\": \"sgi\", \"model\": \"ip6\","
		"                 \"memory_mb\": 16 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"ip6prom.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 1 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"sgi_o2",
		"SGI O2 (IP32)",
		"SGI", "MIPS",
		"sgi", "o2",
		"An SGI O2, for NetBSD/sgimips or OpenBSD/sgi.",
		"NetBSD/sgimips / OpenBSD/sgi",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 6, true, "Installation CD-ROM (.iso)",
		0, NULL,
		"{ \"gxemul\": 1, \"name\": \"SGI O2\","
		"  \"machine\": { \"type\": \"sgi\", \"model\": \"o2\","
		"                 \"memory_mb\": 128 },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 6 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"dec3000_400",
		"DEC 3000 Model 400 (Sandpiper)",
		"DEC", "Alpha",
		"dec3000", "400",
		"DEC 3000 Model 400 (Sandpiper), Digital's 133 MHz "
		"Alpha AXP workstation with TURBOchannel bus, NCR 53C94 SCSI, "
		"and PMAGB-BA (SFB) 2D graphics at 1280x1024. Runs genuine SRM "
		"firmware version 3.3 (choose under Firmware). Installs and runs "
		"DEC OSF/1 AXP (V2.0B, V3.0), Digital UNIX (V3.2C, V4.0D) with "
		"DECwindows/CDE, and OpenVMS AXP.",
		"DEC OSF/1 / Digital UNIX / OpenVMS AXP",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "OSF/1, Digital UNIX, or OpenVMS CD-ROM (.iso)",
		N_ITEMS(roms_dec3000_400), roms_dec3000_400,
		"{ \"gxemul\": 1, \"name\": \"DEC 3000/400\","
		"  \"machine\": { \"type\": \"dec3000\", \"model\": \"400\","
		"                 \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"dec3000_srm.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"jensen_300",
		"DECpc AXP 150 (Jensen)",
		"DEC", "Alpha",
		"jensen", "300",
		"DECpc AXP 150 / DEC 2000 Model 300 (Jensen), Digital's first "
		"PC-class 150 MHz Alpha system with EISA bus and Adaptec AHA-1742A "
		"SCSI. Runs genuine ROM firmware v1.3. Boots Windows NT 3.1 "
		"Alpha via ARC Multiboot (default) or OpenVMS AXP via SRM console "
		"(bootarg: \"-o vms\").",
		"Windows NT 3.1 Alpha / OpenVMS AXP",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "Windows NT 3.1 Alpha or OpenVMS CD-ROM (.iso)",
		N_ITEMS(roms_jensen), roms_jensen,
		"{ \"gxemul\": 1, \"name\": \"DECpc AXP 150\","
		"  \"machine\": { \"type\": \"jensen\", \"model\": \"300\","
		"                 \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"jensen_v1_3.rom\","
		"             \"nvram\": \"nvram.bin\", \"populate_ecu\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"serial\": { \"telnet\": true, \"vt100\": true,"
		"                \"terminal\": \"vt220-arc\" } }"
	},
	{
		"avanti_200",
		"AlphaStation 200 4/166 (Avanti)",
		"DEC", "Alpha",
		"avanti", "200",
		"AlphaStation 200 4/166 (Avanti), Digital's first PCI Alpha "
		"workstation: a 166 MHz 21064 on the APECS chipset, with a "
		"53C810 SCSI controller and ISA. Runs the genuine DROM and SRM "
		"V7.0 console (the flash and the DROM given as one file, see "
		"doc/machine_avanti.html), on the serial console, with a "
		"ZLXp-E1 (TGA) for X and CDE, and its on-board 21040 Ethernet. "
		"Installs and runs Tru64 UNIX V5.1A and V5.1B with CDE, and, "
		"under the ARC console, Windows NT 4.0 with Service Pack 6a.",
		"Tru64 UNIX 5.1A/B / Windows NT 4.0 Alpha",
		true, 4096, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "Tru64 UNIX or Windows NT 4.0 CD-ROM (.iso)",
		N_ITEMS(roms_avanti), roms_avanti,
		"{ \"gxemul\": 1, \"name\": \"AlphaStation 200\","
		"  \"machine\": { \"type\": \"avanti\", \"model\": \"200\","
		"                 \"memory_mb\": 256 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"avanti.rom\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true },"
		"  \"serial\": { \"telnet\": true, \"vt100\": true,"
		"                \"terminal\": \"vt220-arc\" } }"
	},
	{
		"avanti_400",
		"AlphaStation 400 4/233 (Avanti)",
		"DEC", "Alpha",
		"avanti", "400",
		"AlphaStation 400 4/233 (Avanti): the deskside model, a 233 MHz "
		"21064A (EV45) on the APECS chipset, with three PCI slots and "
		"no on-board Ethernet (a DE500-BA in the first slot, with a "
		"network). The same DROM and SRM V7.0 console as the "
		"AlphaStation 200, a ZLXp-E1 (TGA) for X and CDE. Runs Tru64 "
		"UNIX V5.1A.",
		"Tru64 UNIX 5.1A",
		true, 4096, 0, NULL,
		MC_DRIVE_CDROM, 4, true, "Tru64 UNIX CD-ROM (.iso)",
		N_ITEMS(roms_avanti), roms_avanti,
		"{ \"gxemul\": 1, \"name\": \"AlphaStation 400\","
		"  \"machine\": { \"type\": \"avanti\", \"model\": \"400\","
		"                 \"memory_mb\": 256 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"avanti.rom\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"display\": { \"enabled\": true },"
		"  \"serial\": { \"telnet\": true, \"vt100\": true,"
		"                \"terminal\": \"vt220-arc\" } }"
	},
	{
		"mvme181",
		"Motorola MVME181 (AngelFire-2)",
		"Motorola", "Motorola 88K",
		"mvme88k", "mvme181",
		"Motorola MVME181 (\"AngelFire-2\"), an MC88100 VMEbus "
		"single-board computer with Code and Data MC88200 CMMUs, "
		"MC68681 DUART serial console, and VMEbus MVME327A SCSI and "
		"MVME376 Ethernet controllers. Runs the real 512 KB 181Bug "
		"EPROM (choose its image under Firmware); see "
		"doc/machine_mvme181.html.",
		"181Bug / standalone",
		true, 512, 0, NULL,
		-1, 0, false, NULL,
		N_ITEMS(roms_mvme181), roms_mvme181,
		"{ \"gxemul\": 1, \"name\": \"Motorola MVME181\","
		"  \"machine\": { \"type\": \"mvme88k\", \"model\": \"mvme181\","
		"                 \"memory_mb\": 8 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"181bug.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"mvme187",
		"Motorola MVME187",
		"Motorola", "Motorola 88K",
		"mvme88k", "mvme187",
		"Motorola MVME187, an 88100 single-board computer, on its "
		"serial console. Runs the real 187Bug firmware (choose its "
		"image under Firmware), and from it UNIX SYSTEM V/88 Release 4 "
		"or OpenBSD/mvme88k. The disk is a Seagate ST31200N, one of "
		"the drives the SYSTEM V/88 installer knows; with its "
		"installation tape in the tape drive, boot it with bo 0 50.",
		"UNIX SYSTEM V/88 R4 / OpenBSD/mvme88k",
		true, 1006, 0, "Seagate ST31200N",
		MC_DRIVE_TAPE, 5, true,
		"SYSTEM V/88 installation tape (.tap, SCSI ID 5)",
		N_ITEMS(roms_mvme187), roms_mvme187,
		"{ \"gxemul\": 1, \"name\": \"Motorola MVME187\","
		"  \"machine\": { \"type\": \"mvme88k\", \"model\": \"mvme187\","
		"                 \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"187bug2.2.bin\","
		"             \"nvram\": \"nvram.bin\", \"skip_failing_tests\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0, \"vendor\": \"SEAGATE\","
		"                  \"product\": \"ST31200N\" },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 },"
		"                { \"file\": \"\", \"kind\": \"tape\", \"id\": 5 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" } }"
	},
	{
		"mvme188",
		"Motorola MVME188 (Quad HYPERmodule)",
		"Motorola", "Motorola 88K",
		"mvme88k", "mvme188",
		"Motorola MVME188, a quad-CPU HYPERmodule VMEbus board "
		"(1, 2, or 4 MC88100 CPUs with 2 MC88200 CMMUs each, SYSCON, "
		"MC68681 DUART, Z8536 CIO, MK48T02 RTC/NVRAM) with VMEbus "
		"MVME327A SCSI and MVME376/MVME374 Ethernet controllers. "
		"Runs the real 188Bug 5.2 firmware (choose its image under "
		"Firmware) and OpenBSD/mvme88k; see doc/machine_mvme188.html.",
		"OpenBSD/mvme88k",
		true, 2048, 0, NULL,
		MC_DRIVE_TAPE, 4, true,
		"OpenBSD/mvme88k install tape (.tap, SCSI ID 4)",
		N_ITEMS(roms_mvme188), roms_mvme188,
		"{ \"gxemul\": 1, \"name\": \"Motorola MVME188\","
		"  \"machine\": { \"type\": \"mvme88k\", \"model\": \"mvme188\","
		"                 \"cpus\": 4, \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"188bug5.2.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 2 },"
		"                { \"file\": \"\", \"kind\": \"tape\", \"id\": 4 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"tp881v",
		"Tadpole TP881V",
		"Other", "Motorola 88K",
		"tp881v", "tp881v",
		"Tadpole Technology TP881V, a VMEbus single-board computer "
		"(1, 2, or 4 MC88100 CPUs on a Motorola HyperMODULE with 2 "
		"MC88200 CMMUs each, dual NCR 53C90A SCSI controllers, Intel "
		"82596 Ethernet, and Z8030 serial console). Runs the real "
		"TPROM V5.04 EPROM (choose its image under Firmware; there is "
		"no PROM emulation) and TP-IX/88K Release 1.07 Beta 2; see "
		"doc/machine_tp881v.html.",
		"TP-IX/88K 1.07 Beta 2",
		true, 512, 0, NULL,
		MC_DRIVE_TAPE, 2, true, "TP-IX/88K tape image (.tap, SCSI ID 2)",
		N_ITEMS(roms_tp881v), roms_tp881v,
		"{ \"gxemul\": 1, \"name\": \"Tadpole TP881V\","
		"  \"machine\": { \"type\": \"tp881v\", \"model\": \"tp881v\","
		"                 \"memory_mb\": 32 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"tp881v_5.04.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"tape\", \"id\": 2 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" } }"
	},
	{
		"luna88k",
		"OMRON LUNA-88K",
		"Other", "Motorola 88K",
		"luna88k", "luna-88k",
		"OMRON LUNA-88K workstation (1 to 4 MC88100 CPUs with 2 "
		"MC88200 CMMUs each, MK48T02 RTC/NVRAM, NEC uPD7201A SIO, "
		"Am7990 LANCE Ethernet, Fujitsu MB89352 SCSI, monochrome "
		"framebuffer). Runs the real OMRON ROM Monitor EPROM "
		"(v1.03/v1.10/v1.22; choose under Firmware) or built-in PROM "
		"emulation, and OpenBSD/luna88k (single- and multi-processor); "
		"see doc/machine_luna88k.html.",
		"OpenBSD/luna88k",
		true, 1024, 6, NULL,
		-1, 0, false, NULL,
		N_ITEMS(roms_luna88k), roms_luna88k,
		"{ \"gxemul\": 1, \"name\": \"OMRON LUNA-88K\","
		"  \"machine\": { \"type\": \"luna88k\", \"model\": \"luna-88k\","
		"                 \"cpus\": 1, \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"luna88k_1.22.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 6 } ],"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"luna88k2",
		"OMRON LUNA-88K2",
		"Other", "Motorola 88K",
		"luna88k", "luna-88k2",
		"OMRON LUNA-88K2 workstation (1 to 4 MC88100 CPUs with 2 "
		"MC88200 CMMUs each, DS1397 RTC, 2 KB banked NVRAM, dual "
		"Fujitsu MB89352 SCSI controllers, NEC uPD7201A SIO, Am7990 "
		"LANCE Ethernet, PC-9801 C-bus). Runs the real OMRON ROM "
		"Monitor EPROM (v1.37; choose under Firmware) or built-in PROM "
		"emulation, and OpenBSD/luna88k; see doc/machine_luna88k.html.",
		"OpenBSD/luna88k",
		true, 1024, 6, NULL,
		-1, 0, false, NULL,
		N_ITEMS(roms_luna88k2), roms_luna88k2,
		"{ \"gxemul\": 1, \"name\": \"OMRON LUNA-88K2\","
		"  \"machine\": { \"type\": \"luna88k\", \"model\": \"luna-88k2\","
		"                 \"cpus\": 1, \"memory_mb\": 64 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"luna88k2_1.37.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 6 } ],"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"ncd19c",
		"NCD 19c X Terminal",
		"Other", "Motorola 88K",
		"ncd88k", "ncd19c",
		"Network Computing Devices NCD 19c, a 15 MHz MC88100 color X "
		"terminal (1280x1024x8, Bt458 RAMDAC, PixBlt 2D accelerator, "
		"Am7990 LANCE Ethernet, PS/2 AT keyboard, and serial Mouse "
		"Systems mouse on DUART A). Runs the real Boot Monitor V2.7.3 "
		"EPROM (choose under Firmware) and boots NCDware V3.2.1 from "
		"Server PROMs ('bp') or NCDware V3.5 (Xncd19c) over BOOTP/TFTP "
		"('bt'); see doc/machine_ncd88k.html.",
		"NCDware 3.2.1 / 3.5 (BOOTP/TFTP)",
		false, 0, 0, NULL,
		-1, 0, false, NULL,
		N_ITEMS(roms_ncd88k), roms_ncd88k,
		"{ \"gxemul\": 1, \"name\": \"NCD 19c X Terminal\","
		"  \"machine\": { \"type\": \"ncd88k\", \"model\": \"ncd19c\" },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"ncd88k_2.7.3.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"display\": { \"enabled\": true },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"ncdmcx",
		"NCD MCX X Terminal",
		"Other", "Motorola 88K",
		"ncd88k", "ncdmcx",
		"Network Computing Devices NCD MCX, a 20 MHz MC88100 color X "
		"terminal (1024x768x8, Bt477 RAMDAC, PixBlt and 16-pixel VRAM "
		"block-write acceleration, Am7990 LANCE Ethernet, PS/2 AT "
		"keyboard, and serial Mouse Systems mouse on DUART A). Runs "
		"the real Boot Monitor V2.7.3 EPROM and boots NCDware V3.5 "
		"(Xncd19c) over BOOTP/TFTP ('bt'); see doc/machine_ncd88k.html.",
		"NCDware 3.5 (BOOTP/TFTP)",
		false, 0, 0, NULL,
		-1, 0, false, NULL,
		N_ITEMS(roms_ncd88k), roms_ncd88k,
		"{ \"gxemul\": 1, \"name\": \"NCD MCX X Terminal\","
		"  \"machine\": { \"type\": \"ncd88k\", \"model\": \"ncdmcx\" },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"ncd88k_2.7.3.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"display\": { \"enabled\": true },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"aviion_av4600",
		"Data General AViiON 4600",
		"Other", "Motorola 88K",
		"aviion", "av4600",
		"Data General AViiON 4600 (1 or 2 MC88100 CPUs with 2 "
		"MC88200 CMMUs each, SYSCON and extended interrupt "
		"controllers, dual MC68681/SCC2692 DUARTs, MK48T02 RTC/NVRAM, "
		"integrated little-endian NCR 53C710 SCSI, and integrated "
		"Am79C900 ILACC Ethernet). Runs the genuine 512 KB SCM EPROM "
		"(choose under Firmware; there is no PROM emulation) and "
		"boots DG/UX 5.4R3.00 from SCSI CD-ROM or disk; see "
		"doc/machine_aviion.html.",
		"DG/UX 5.4R3.00",
		true, 2048, 0, NULL,
		MC_DRIVE_CDROM, 4, true,
		"DG/UX 5.4R3.00 installation CD-ROM (.iso, SCSI ID 4)",
		N_ITEMS(roms_aviion), roms_aviion,
		"{ \"gxemul\": 1, \"name\": \"Data General AViiON 4600\","
		"  \"machine\": { \"type\": \"aviion\", \"model\": \"av4600\","
		"                 \"cpus\": 2, \"memory_mb\": 32 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"av4600_scm.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"cdrom\", \"id\": 4 } ],"
		"  \"serial\": { \"terminal\": \"dasher\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"xd88_01",
		"Tektronix XD88/01 (Blackbird)",
		"Tektronix", "Motorola 88K",
		"xd88", "xd88_01",
		"Tektronix XD88/01 workstation (MC88100 CPU with Code & Data "
		"MC88200 CMMUs, Futurebus CE and IOB boards, dual Z85C30 SCCs, "
		"X2444 serial NOVRAM, Am7990 LANCE Ethernet with 256 KB LAN "
		"RAM, NCR 53C90/ESP SCSI with dual 4-channel DMACs, and "
		"FTV VMEbus bridge). Runs the genuine 256 KB v1.4 Boot EPROM "
		"(choose under Firmware; there is no PROM emulation); see "
		"doc/machine_xd88.html.",
		"UTekV 3.2d",
		true, 300, 0, NULL,
		MC_DRIVE_TAPE, 2, true,
		"UTekV 3.2d miniroot or distribution tape (.tap, SCSI ID 2)",
		N_ITEMS(roms_xd88_01), roms_xd88_01,
		"{ \"gxemul\": 1, \"name\": \"Tektronix XD88/01\","
		"  \"machine\": { \"type\": \"xd88\", \"model\": \"xd88_01\","
		"                 \"memory_mb\": 16 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"xd88_v1.4.bin\","
		"             \"nvram\": \"nvram.bin\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 },"
		"                { \"file\": \"\", \"kind\": \"tape\", \"id\": 2 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"xd88_10",
		"Tektronix XD88/10 (Redwing)",
		"Tektronix", "Motorola 88K",
		"xd88", "xd88_10",
		"Tektronix XD88/10 (Redwing) graphics workstation (MC88100 CPU "
		"with Code & Data MC88200 CMMUs, Intel 82C59A PIC, Z85C30 SCC, "
		"DP8571A RTC/Timer, X2444 serial NOVRAM, Am7990 LANCE Ethernet, "
		"WE32104 DMAC + NCR 53C90/ESP SCSI, and integrated 1280x1024 "
		"8-bit framebuffer with Color Display Processor, Bt458 RAMDAC, "
		"dual Bt431 hardware cursors, and SCN2681 Tektronix TNT "
		"keyboard/mouse DUART). Uses built-in PROM emulation to load "
		"/unix directly from a UTekV 3.2d FFS disk image; see "
		"doc/machine_xd88.html.",
		"UTekV 3.2d",
		true, 300, 0, NULL,
		MC_DRIVE_TAPE, 2, true,
		"UTekV 3.2d distribution tape (.tap, SCSI ID 2)",
		0, NULL,
		"{ \"gxemul\": 1, \"name\": \"Tektronix XD88/10\","
		"  \"machine\": { \"type\": \"xd88\", \"model\": \"xd88_10\","
		"                 \"memory_mb\": 16 },"
		"  \"boot\": { \"prom_emulation\": true,"
		"             \"nvram\": \"nvram.bin\" },"
		"  \"display\": { \"enabled\": true },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"id\": 0 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"tc2000",
		"BBN Butterfly TC2000",
		"Other", "Motorola 88K",
		"tc2000", "tc2000",
		"BBN Butterfly TC2000 NUMA multiprocessor supercomputer (1 to "
		"63 MC88100 processor nodes with split I/D MC88200 CMMUs, "
		"per-node banked NUMA RAM, Butterfly switch address routing, "
		"TCS shared-memory console and mailbox, b2vme VMEbus master/"
		"slave mappers, Interphase V/SCSI 4210 host adapter, and "
		"Excelan EXOS/302 VMEbus Ethernet controller). "
		"Uses built-in PROM emulation to load /vmunix directly from "
		"the 1989 BBN nX standalone UFS1 disk image and boot a "
		"multi-node nX cluster; see doc/machine_tc2000.html.",
		"BBN nX standalone",
		true, 256, 0, NULL,
		-1, 0, false, NULL,
		0, NULL,
		"{ \"gxemul\": 1, \"name\": \"BBN Butterfly TC2000\","
		"  \"machine\": { \"type\": \"tc2000\", \"model\": \"tc2000\","
		"                 \"cpus\": 4, \"memory_mb\": 16 },"
		"  \"boot\": { \"prom_emulation\": true,"
		"             \"load\": [ \"nx_standalone.img\" ] },"
		"  \"drives\": [ { \"file\": \"nx_standalone.img\", \"kind\": \"disk\","
		"                  \"bus\": \"scsi\", \"id\": 0 } ],"
		"  \"serial\": { \"terminal\": \"vt220\" },"
		"  \"network\": { \"nat\": true } }"
	},
	{
		"ibm860",
		"IBM RS/6000 Model 860",
		"IBM", "PowerPC",
		"prep", "ibm860",
		"IBM RS/6000 Model 860 / ThinkPad Power Series 860 (PowerPC 604, "
		"MPC105 Eagle PCI/ISA bridge, 8 KB battery-backed PReP NVRAM, "
		"Symbios 53c810 SCSI, Intel 82077AA floppy, dual Intel 82365SL "
		"PCMCIA with IBM Credit Card Adapter for Ethernet II, and S3 "
		"Aurora64V+ 1024x768 2D-accelerated graphics). Runs the genuine "
		"512 KB Personal Power System Firmware (P91G1671.IMG; choose "
		"under Firmware) and boots Personal Power DOS, AIX 4.1.5 "
		"(128 MB RAM, SCSI ID 3), and Windows NT 4.0 Workstation PPC "
		"(32 MB RAM, SCSI ID 6); see doc/machine_rs6000_860.html.",
		"AIX 4.1.5 / Windows NT 4.0 PPC / Personal Power DOS",
		true, 2048, 6, NULL,
		MC_DRIVE_CDROM, 4, true,
		"AIX 4.1.5 or Windows NT 4.0 PPC CD-ROM (.iso, SCSI ID 4)",
		N_ITEMS(roms_ibm860), roms_ibm860,
		"{ \"gxemul\": 1, \"name\": \"IBM RS/6000 Model 860\","
		"  \"machine\": { \"type\": \"prep\", \"model\": \"ibm860\","
		"                 \"memory_mb\": 32 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"P91G1671.IMG\","
		"             \"nvram\": \"860.nvram\" },"
		"  \"drives\": [ { \"file\": \"disk.img\", \"kind\": \"disk\","
		"                  \"bus\": \"scsi\", \"id\": 6 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
	{
		"ibm850",
		"IBM RS/6000 Model 850 (OS/2 Warp)",
		"IBM", "PowerPC",
		"prep", "ibm850",
		"IBM RS/6000 Model 850 / ThinkPad Power Series 850 (PowerPC 604, "
		"MPC105 Eagle PCI/ISA bridge, 8 KB battery-backed PReP NVRAM, "
		"Symbios 53c810 SCSI, Intel 82077AA floppy, dual Intel 82365SL "
		"PCMCIA with IBM Credit Card Adapter for Ethernet II, and "
		"Western Digital Paradise WD90C24A 800x600 2D-accelerated "
		"graphics). Runs the genuine 512 KB Personal Power System "
		"Firmware (P91G1671.IMG) and boots OS/2 Warp PowerPC Edition "
		"(128 MB RAM, SCSI ID 6); see doc/machine_rs6000_860.html.",
		"OS/2 Warp PowerPC Edition",
		true, 2048, 6, NULL,
		MC_DRIVE_CDROM, 4, true,
		"OS/2 Warp PowerPC CD-ROM (.iso, SCSI ID 4)",
		N_ITEMS(roms_ibm850), roms_ibm850,
		"{ \"gxemul\": 1, \"name\": \"IBM RS/6000 Model 850\","
		"  \"machine\": { \"type\": \"prep\", \"model\": \"ibm850\","
		"                 \"memory_mb\": 128 },"
		"  \"boot\": { \"prom_emulation\": false, \"rom\": \"P91G1671.IMG\","
		"             \"nvram\": \"850.nvram.os2\" },"
		"  \"drives\": [ { \"file\": \"os2.img\", \"kind\": \"disk\","
		"                  \"bus\": \"scsi\", \"id\": 6 } ],"
		"  \"display\": { \"enabled\": true } }"
	},
};


/*
 *  machine_templates():
 *
 *  Returns the structured list of workstation templates, and how many
 *  there are.
 */
int machine_templates(const struct machine_template **listp)
{
	*listp = templates;
	return N_ITEMS(templates);
}


/*
 *  machine_template_by_id():
 *
 *  Looks up a template by its stable ID, or NULL if not found.
 */
const struct machine_template *machine_template_by_id(const char *id)
{
	int i;

	if (id == NULL || id[0] == '\0')
		return NULL;
	for (i = 0; i < N_ITEMS(templates); i++)
		if (strcmp(templates[i].id, id) == 0)
			return &templates[i];
	return NULL;
}


/*
 *  machine_template_instantiate():
 *
 *  Creates a fresh machine_config from a template, applying per-host
 *  defaults (portable "default" network profile when networking is enabled,
 *  and host terminal_defaults when the template doesn't override them).
 */
struct machine_config *machine_template_instantiate(
	const struct machine_template *t, char **errp)
{
	struct machine_config *c;
	char *def_size = NULL, *def_theme = NULL;
	bool def_bs = false;

	if (errp != NULL)
		*errp = NULL;
	if (t == NULL)
		return NULL;

	c = machine_config_parse(t->json, NULL, errp);
	if (c == NULL)
		return NULL;

	/*  Use the portable host default network profile for new VMs:  */
	if (c->net && c->net_profile[0] == '\0') {
		machine_config_set(&c->net_profile, "default");
		c->net_nat = false;
		c->net_tap = false;
		c->net_udp.enabled = false;
		c->net_l2tp.enabled = false;
	}

	/*  Apply per-host terminal defaults when not pinned by template:  */
	appdirs_get_terminal_defaults(&def_size, &def_theme, &def_bs);
	if (c->serial_size[0] == '\0' && def_size != NULL && def_size[0])
		machine_config_set(&c->serial_size, def_size);
	if (def_theme != NULL && def_theme[0] &&
	    strcmp(c->serial_theme, "ansi") == 0)
		machine_config_set(&c->serial_theme, def_theme);
	if (!c->serial_backspace_del)
		c->serial_backspace_del = def_bs;
	free(def_size);
	free(def_theme);

	return c;
}


/*
 *  machine_presets():
 *
 *  Legacy view: returns one preset per distinct (type, model), backed by
 *  the first matching entry in templates[].
 */
int machine_presets(const struct machine_preset **listp)
{
	static struct machine_preset legacy[N_ITEMS(templates)];
	static int n_legacy = -1;

	if (n_legacy < 0) {
		int i, j;
		n_legacy = 0;
		for (i = 0; i < N_ITEMS(templates); i++) {
			bool dup = false;
			for (j = 0; j < n_legacy; j++) {
				if (strcmp(legacy[j].type,
				    templates[i].type) == 0 &&
				    strcmp(legacy[j].model,
				    templates[i].model) == 0) {
					dup = true;
					break;
				}
			}
			if (dup)
				continue;
			legacy[n_legacy].type = templates[i].type;
			legacy[n_legacy].model = templates[i].model;
			legacy[n_legacy].description = templates[i].description;
			legacy[n_legacy].json = templates[i].json;
			n_legacy++;
		}
	}
	*listp = legacy;
	return n_legacy;
}


/*
 *  DEC's SCSI drives, as DECstations know them.  The capacities are from
 *  DEC's rz(4) (Ultrix 4.4) and rz(7) (Tru64 4.0F) manual pages; Ultrix
 *  has a partition table for each of these disks.  (gxemul's DECstation
 *  disks are RZ58s, rev 2000, of any size, unless given.)
 */
static const struct mc_drive_model dec_drives[] = {
	{ MC_DRIVE_DISK, "RZ22",  "DEC", "RZ22     (C) DEC", "", 102431 },
	{ MC_DRIVE_DISK, "RZ23",  "DEC", "RZ23     (C) DEC", "", 204864 },
	{ MC_DRIVE_DISK, "RZ23L", "DEC", "RZ23L    (C) DEC", "", 237588 },
	{ MC_DRIVE_DISK, "RZ24",  "DEC", "RZ24     (C) DEC", "", 409792 },
	{ MC_DRIVE_DISK, "RZ24L", "DEC", "RZ24L    (C) DEC", "", 479350 },
	{ MC_DRIVE_DISK, "RZ25",  "DEC", "RZ25     (C) DEC", "0900", 832527 },
	{ MC_DRIVE_DISK, "RZ25L", "DEC", "RZ25L    (C) DEC", "", 1046206 },
	{ MC_DRIVE_DISK, "RZ26",  "DEC", "RZ26     (C) DEC", "", 2050860 },
	{ MC_DRIVE_DISK, "RZ26L", "DEC", "RZ26L    (C) DEC", "", 2050860 },
	{ MC_DRIVE_DISK, "RZ28",  "DEC", "RZ28     (C) DEC", "", 4110480 },
	{ MC_DRIVE_DISK, "RZ29B", "DEC", "RZ29B    (C) DEC", "", 8380080 },
	{ MC_DRIVE_DISK, "RZ55",  "DEC", "RZ55     (C) DEC", "", 649040 },
	{ MC_DRIVE_DISK, "RZ56",  "DEC", "RZ56     (C) DEC", "", 1299174 },
	{ MC_DRIVE_DISK, "RZ57",  "DEC", "RZ57     (C) DEC", "", 1954050 },
	{ MC_DRIVE_DISK, "RZ58",  "DEC", "RZ58     (C) DEC", "2000", 2698061 },
	{ MC_DRIVE_DISK, "RZ73",  "DEC", "RZ73     (C) DEC", "", 3907911 },
	{ MC_DRIVE_DISK, "RZ74",  "DEC", "RZ74     (C) DEC", "", 6976375 },
	{ MC_DRIVE_CDROM, "RRD40", "DEC", "RRD40   (C) DEC ", "", 0 },
	{ MC_DRIVE_CDROM, "RRD42", "DEC", "RRD42   (C) DEC ", "4.5d", 0 },
	{ MC_DRIVE_CDROM, "RRD45", "DEC", "RRD45   (C) DEC ", "0436", 0 },
};


/*
 *  Drives that SYSTEM V/88's installer knows (its /etc/scsifmt.info, which
 *  gives each SCSI vendor and product a disk definition); it doesn't use
 *  other disks.  The sizes are those of its descriptions of them ("1.0GB
 *  SCSI (SEAGATE)"), except the ST31200N's and ST11200N's, which are the
 *  ST31200N's real one.  R40V4.1 knows only the ST11200N, ST12400N and
 *  M2624F of these; later releases know them all.
 */
static const struct mc_drive_model motorola_drives[] = {
	{ MC_DRIVE_DISK, "Seagate ST5660N",  "SEAGATE", "ST5660N",  "", 1064453 },
	{ MC_DRIVE_DISK, "Seagate ST11200N", "SEAGATE", "ST11200N", "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST31200N", "SEAGATE", "ST31200N", "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST12400N", "SEAGATE", "ST12400N", "", 3906250 },
	{ MC_DRIVE_DISK, "Seagate ST32430N", "SEAGATE", "ST32430N", "", 3906250 },
	{ MC_DRIVE_DISK, "Seagate ST15230N", "SEAGATE", "ST15230N", "", 7812500 },
	{ MC_DRIVE_DISK, "Fujitsu M2624F",   "FUJITSU", "M2624F-512", "", 1025390 },
};


/*
 *  SGI SCSI drives (IRIX fx / Personal IRIS / O2):
 */
static const struct mc_drive_model sgi_drives[] = {
	{ MC_DRIVE_DISK, "CDC Wren IV 94171",  "CDC",     "94171-9",   "", 649040 },
	{ MC_DRIVE_DISK, "CDC Wren V 94181",   "CDC",     "94181-15",  "", 1179648 },
	{ MC_DRIVE_DISK, "Seagate ST11200N",   "SEAGATE", "ST11200N",  "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST32430N",   "SEAGATE", "ST32430N",  "", 4194304 },
	{ MC_DRIVE_DISK, "IBM DORS-32160",     "IBM",     "DORS-32160","", 4226725 },
	{ MC_DRIVE_CDROM, "Toshiba XM-3301TA", "TOSHIBA", "CD-ROM XM-3301TA", "", 0 },
};

/*
 *  Tektronix XD88 SCSI drives (UTekV 3.2d):
 */
static const struct mc_drive_model xd88_drives[] = {
	{ MC_DRIVE_DISK, "Maxtor XT-4380S",    "MAXTOR",   "XT-4380S", "", 629145 },
	{ MC_DRIVE_DISK, "Micropolis 1558",    "MICROP",   "1558-15",  "", 660000 },
	{ MC_DRIVE_DISK, "Fujitsu M2624F",     "FUJITSU",  "M2624F-512", "", 1025390 },
	{ MC_DRIVE_DISK, "Seagate ST31200N",   "SEAGATE",  "ST31200N", "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST32430N",   "SEAGATE",  "ST32430N", "", 4194304 },
};

/*
 *  IBM RS/6000 / PReP SCSI drives (AIX / OS/2 / NT PPC):
 */
static const struct mc_drive_model ibm_drives[] = {
	{ MC_DRIVE_DISK, "IBM DPES-31080",     "IBM",     "DPES-31080", "", 2118144 },
	{ MC_DRIVE_DISK, "IBM DORS-32160",     "IBM",     "DORS-32160", "", 4226725 },
	{ MC_DRIVE_DISK, "IBM DCAS-34330",     "IBM",     "DCAS-34330", "", 8467200 },
	{ MC_DRIVE_DISK, "Seagate ST31200N",   "SEAGATE", "ST31200N",   "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST32430N",   "SEAGATE", "ST32430N",   "", 4194304 },
	{ MC_DRIVE_CDROM, "IBM CD-ROM",        "IBM",     "CDRM00203",  "", 0 },
};

/*
 *  Curated workstation SCSI drives for all other machines (AViiON, LUNA-88K,
 *  TP881V, TC2000, etc.):
 */
static const struct mc_drive_model generic_scsi_drives[] = {
	{ MC_DRIVE_DISK, "Maxtor XT-4380S",      "MAXTOR",  "XT-4380S",    "", 629145 },
	{ MC_DRIVE_DISK, "Fujitsu M2624F",       "FUJITSU", "M2624F-512",  "", 1025390 },
	{ MC_DRIVE_DISK, "Quantum Fireball 1080","QUANTUM", "FIREBALL1080S","", 2134305 },
	{ MC_DRIVE_DISK, "Seagate ST31200N",     "SEAGATE", "ST31200N",    "", 2061108 },
	{ MC_DRIVE_DISK, "Seagate ST32430N",     "SEAGATE", "ST32430N",    "", 4194304 },
	{ MC_DRIVE_DISK, "IBM DCAS-34330",       "IBM",     "DCAS-34330",  "", 8467200 },
};


/*
 *  machine_drive_models():
 *
 *  Returns curated real SCSI drive models appropriate for a machine type.
 */
int machine_drive_models(const char *type,
	const struct mc_drive_model **listp)
{
	int t = machine_config_machine_type(type);

	if (t == MACHINE_PMAX || t == MACHINE_DEC3000 || t == MACHINE_JENSEN ||
	    t == MACHINE_AVANTI) {
		*listp = dec_drives;
		return N_ITEMS(dec_drives);
	}
	if (t == MACHINE_MVME88K) {
		*listp = motorola_drives;
		return N_ITEMS(motorola_drives);
	}
	if (t == MACHINE_SGI) {
		*listp = sgi_drives;
		return N_ITEMS(sgi_drives);
	}
	if (t == MACHINE_XD88) {
		*listp = xd88_drives;
		return N_ITEMS(xd88_drives);
	}
	if (t == MACHINE_PREP) {
		*listp = ibm_drives;
		return N_ITEMS(ibm_drives);
	}
	*listp = generic_scsi_drives;
	return N_ITEMS(generic_scsi_drives);
}
