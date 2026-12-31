# Assets (`$GXEMUL_ASSETS`)

ROMs, install media and disk images are **never committed**. Most are
copyrighted (DEC, Microsoft, Sega and Motorola firmware, OpenVMS, Ultrix,
OSF/1) or simply too large. They live in a directory outside the repo, named
by `$GXEMUL_ASSETS`. Tests refer to them by paths relative to it.

```sh
export GXEMUL_ASSETS=$HOME/src/gxemulng/assets
cd "$GXEMUL_ASSETS" && sha256sum -c --quiet SHA256SUMS     # verify (see below)
```

## What goes in, what doesn't

In: everything a test or a person **reads** to boot a guest. That means firmware,
install media, kernels loaded from outside the guest, ready-installed disks,
seed NVRAM, and datasheet PDFs.

Out: anything a run **writes**, such as installer target disks (`nbsd_pmax.img`
and the like), overlays, `nvram.bin` after a run, and console logs. Those go in
a scratch directory (`test/boot.sh` uses copy-on-write overlays, and a temp dir
with a copy of the NVRAM). Nothing under `$GXEMUL_ASSETS` is ever modified by a test.

## Layout

```
$GXEMUL_ASSETS/
  SHA256SUMS                        all files below, paths relative to here
  roms/<arch>_<machine>/            system and option ROMs, one dir per machine
  media/<family>/<family>_<os>-<ver>/   one guest OS release: media + README.gxemul + SHA256SUMS
  media/<os>-<arch>/                older flat dirs: one OS, several releases (e.g. media/netbsd-pmax/)
  disks/<family>_<os>-<ver>/        ready-installed boot disks, with the config that boots them
  mame/roms/, mame/cfg/, mame/nvram/  MAME ROM sets and settings, for trace diffing against MAME
  other/                            other emulators' setups (TME, MAME tests, HP, Sun); not used by gxemul
  nvram/<arch>_<machine>/           seed NVRAM images                    (to add)
  ref/                              datasheet / manual PDFs, see docs/ref/README.md (to add)
```

Rules:

- **Machine dirs** use `<arch>_<machine>`, e.g. `roms/decstation_5000_200`,
  `roms/axp_dec3000_400`. A ROM used by two machines is stored in each
  (e.g. `pmag_ba_5.3a.bin` and `qvision.rom`). Duplicates are cheap and keep
  each dir self-contained.
- **Guest dirs** use `<family>_<os>-<version>`, e.g.
  `media/decstation/decstation_netbsd-10.1`. Each holds:
  - the files themselves, under their original names where possible;
  - `README.gxemul`: what each file is, where it came from (URL and download
    date) and how to install or boot it in gxemul;
  - `SHA256SUMS`: checksums of the files in that dir.

  The `media/decstation/decstation_*` dirs already follow this. Use them as
  the template.
- **Ready-installed disks** are the boot suite's main input, because
  reinstalling for every run is too slow. Make one once from an install run,
  put it in `disks/` with a `README.gxemul` (install date, gxemul version,
  root password, anything non-default), and boot it via `R:` so it is never
  written. The `disks/` dirs were copied on 2026-12-26 from the working
  folders of earlier runs (see [ready-installed disks](#ready-installed-disks)).
  Until a dir's `README.gxemul` says otherwise, treat its disks as
  "boots, state unknown".
- Copies inside the tree are made with `cp --reflink=always` (the pool has
  block cloning), so a copy costs no space. `rsync` does not clone.
- **Archives** (`.zip`, `.rar`, `.lz`) are fine for storage. Tests use only
  unpacked files.
- **Generated files** (e.g. `avanti.rom`, built from chip dumps) are not
  stored. Their recipe and checksum are in the tables below.
- A guest test lists the assets it needs (`ASSETS=` in `test/guests/*`). If
  `$GXEMUL_ASSETS` is unset or a file is missing, the test **skips** (exit 77)
  rather than fails.
- `media/decstation/packed/` and `push.sh` are a distribution copy (zips of the
  guest dirs). Tests never read them.

## ROMs

Firmware for the machines that run real firmware (`prom_emulation: false`).
All of it is copyrighted vendor code. Obtain it by dumping your own hardware
or extracting it from vendor update kits (sources below), and never commit
it.

| File (under `roms/`) | Size | Used by | Source |
|---|---|---|---|
| `decstation_5000_200/kn02_aa_5.3s.bin` | 256 KB | DECstation 5000/200 system ROM, KN02-AA V5.3s | dump |
| `decstation_5000_200/pmag_ba_5.3a.bin` | 64 KB | PMAG-BA framebuffer option ROM (TC slot 0) | dump |
| `decstation_5000_200/pmaz_aa_5.3d.bin` | 32 KB | PMAZ-AA SCSI option ROM (slot 5) | dump |
| `decstation_5000_200/pmad_aa_5.3a.bin` | 32 KB | PMAD-AA Ethernet option ROM (slot 6) | dump |
| `decstation_5000_200/pmagb-ba.bin` | 128 KB | PMAGB-BA (HX) option ROM. Identical to MAME's `pmagb-ba-rom.img` | dump / MAME `ds5k133` |
| `decstation_5000_133/kn02_ba_5.7j.bin` | 256 KB | DECstation 5000/1xx system ROM, KN02-BA V5.7j | dump |
| `decstation_5000_133/pmag_ba_5.3a.bin` | 64 KB | same as above | dump |
| `decstation_5000_133/ds5k133.zip` → `ds5000-133_005eb.bin`, `pmagb-ba-rom.img` | 256 KB, 128 KB | MAME set. `ds5000-133_005eb.bin` is identical to `kn02_ba_5.7j.bin` | MAME |
| `decstation_5000_133/kn02_ba_5.7j_notests.bin`, `decstation_5000_{133,200}/pmag_ba_5.3a_notests.bin` | 256 KB, 64 KB | the same ROMs with self-tests patched out (faster boot) | `experiments/patch_rom_tests.py` |
| `decstation_5000_240/kn03_aa_5.1b.bin` | 256 KB | DECstation 5000/240 (3max+) system ROM, KN03-AA V5.1b | dump |
| `decstation_3100/kn01_aa_7.0.bin` | 256 KB | DECstation 2100/3100 (pmax) PROM, KN01 V7.0. Docs call it `kn01-aa.v7.01.img` | own dump of the two AM27C1024 chips (`23-054E8-00`, `23-055E8-00`, both kept), interleaved per `README` |
| `m88k_mvme187/187bug2.2.bin` | 1 MB | MVME187 187Bug EPROM | dump |
| `m88k_mvme188/188bug5.2.bin` | 512 KB | MVME188 188Bug 5.2 EPROM (04/23/93) | 4-way byte interleave of `188BUG_5.2_5741B7{5,7,8,6}E.SMJ27C010A` |
| `m88k_ncd88k/ncd88k_2.7.3.bin` | 256 KB | NCD88k / MCX Boot Monitor V2.7.3 EPROM | Even/odd byte interleave of `88KmCX_2.7.3_E.bin` + `88KmCX_2.7.3_O.bin` (both kept) |
| `m88k_ncd88k/ncd88k_3.2.1_proms.bin` | 2.25 MB | NCD88k Boot Monitor V2.6.0 + NCDware 3.2.1 Server PROMs (Banks 0–2) | Even/odd byte interleave of Banks 0, 1, 2 from `NCD88K_V3.2.1.zip` |
| `os/ncdware-3.5/Xncd19c` | 2.4 MB | NCDware V3.5.120 X11 server for NCD 19c / MCX (88K BCS) | Extracted from `NCDWare35.tgz` (`NCDWare3.5/tftpboot/Xncd19c`) |
| `os/tc2000/nx_standalone.img` | 7.2 MB | BBN Butterfly TC2000 nX 4.3BSD standalone boot filesystem (`/vmunix` + `/bin/*`) | `tc2000_nx_install_tape_set_standalone_file000001.bin` from BBN TC2000 1989–1990 tape set |
| `m88k_tp881v/tp881v_5.04.bin` | 256 KB | Tadpole TP881V Multiprocessor Monitor V5.04 EPROM | 16-bit byte-swapped interleave of `881V_5.04H_AM27C1024@DIP40.BIN` + `881V_5.04L_AM27C1024@DIP40.BIN` (both kept) |
| `sgi_ip6/ip6prom.BE.bin` | 512 KB | SGI Personal IRIS 4D/20 (IP6) PROM 4D1-3.1 Rev C (`doc/machine_sgi_ip6.html`) | dump |
| `axp_dec3000_400/m400_v3_3.rom` | 512 KB | DEC 3000/400 SRM V3.3. Docs use `media/rom/m400_v3_3.rom` | `experiments/dec3000_extract_rom.py` from the firmware update kit |
| `axp_dec3000_400/m400_v7_0.rom` | 512 KB | DEC 3000/400 SRM V7.0 (OSF/1, Digital UNIX) | `cat m400_v7_0-0-sand_sys.bin m400_v7_0-1-sand_io.bin` |
| `axp_dec3000_400/m400_v{3_2,3_3,7_0}-{0,1,2}-sand_*.bin` | 256 KB each | parts the `.rom` files are built from | update kits |
| `axp_dec3000_400/pmagb-ba.bin` | 128 KB | PMAGB-BA option ROM (slot 0). Docs use `media/rom/pmagb-ba.bin` | as above |
| `axp_jensen/jensen_v1_3.rom` | 1 MB | DECpc AXP 150 (Jensen) firmware V1.3. Docs use `media/rom/jensen_v1_3.rom` | `JENSFW.BIN` on the DEC OSF/1 2.0B firmware CD V2.8 (`doc/jensen-plan.md`) |
| `axp_jensen/jensen/JENSFW.BIN` | 1 MB + 56 | the updater image `jensen_v1_3.rom` comes from; other files in that dir are the kit | firmware CD |
| `axp_jensen/qvision.rom`, `axp_avanti/qvision.rom` | 64 KB | Compaq QVision EISA video option ROM (slot 2) | `U40.bin` + `U21.bin` interleaved (`doc/machine_jensen.html`) |
| `axp_avanti/avanti/AVANTI_E{13,19,33,46,47}_*.bin` | 4 × 256 KB + 64 KB | AlphaStation 200/400 flash: SRM V7.0-9, ARC 4.58, DROM 1.7 | chip dumps |
| `axp_avanti/as200/DEC_54-23254-03_E*.BIN` | same | an older AlphaStation 200 chip set (each `.txt` is the dump log). E18 has a log but no `.BIN` | chip dumps (TL866II) |
| *(generated)* `avanti.rom` | 1088 KB | `cat E13 E19 E33 E46 E47` from `axp_avanti/avanti/` | (`doc/machine_avanti.html`) |
| `sh_dreamcast/dc_boot.bin` (+ symlink `dc_bios.bin`), `sh_dreamcast/dc_flash.bin` | 2 MB, 128 KB | Dreamcast BIOS and flash. Docs call the BIOS `dc_bios.bin`. `dc_bios.zip` is the archive both came from | dump |
| `ppc_rs6000_860/P91G1671.IMG` | 512 KB | IBM RS/6000 Model 860 / ThinkPad Power Series 850/860 firmware ROM (Dakota BIOS) | `prozacchiwawa/gxemul-rs6000-860-test` (orig. IBM `pccbbs`) |
| `ppc_rs6000_860/860.nvram` | 8 KB | Seed NVRAM image for RS/6000 Model 860 Personal Power Firmware | `prozacchiwawa/gxemul-rs6000-860-test` |
| `ppc_rs6000_860/860.nvram.aix415` | 8 KB | Seed NVRAM image configured to boot AIX 4.1.5 from SCSI ID 3 | `prozacchiwawa/gxemul-rs6000-860-test` |
| `ppc_rs6000_860/860.nvram.windows` | 8 KB | Seed NVRAM image configured to boot Windows NT 4.0 PPC from SCSI ID 6 | `prozacchiwawa/gxemul-rs6000-860-test` |
| `ppc_rs6000_860/850.nvram.os2` | 8 KB | Seed NVRAM image configured to boot OS/2 Warp PPC on Model 850 from SCSI ID 6 | `prozacchiwawa/gxemul-rs6000-860-test` |

```
47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7  roms/decstation_5000_200/kn02_aa_5.3s.bin
e3c0d73e7091b7c12e25e3b6a064b899d6a5ccf2622f54579598442277a79e72  roms/m88k_mvme188/188bug5.2.bin
f67a5411b375accd27e7306115bc55b63e6a8f93827785b691765eed69f34bfc  roms/m88k_ncd88k/ncd88k_2.7.3.bin
aa8ca65b2a5f9bc91d86c3ee2538ef36d42899689ab7cb7905a10a5a07275a40  roms/m88k_ncd88k/ncd88k_3.2.1_proms.bin
b6f63b86e73c8dd30baf77c36e7f401a684627596b9b74375bf795c92e8aabf9  os/ncdware-3.5/Xncd19c
69dfb7b51607d6a163cdaffd88f6ea024996310a336b5473c93e4384c31a93d6  os/tc2000/nx_standalone.img
8c18d05d115cb6f4c2e17e3ebb552a71cb746377c62eb99592e433c24d17ef26  roms/m88k_ncd88k/88KmCX_2.7.3_E.bin
cca14b81b236f5137e2d3d06fc0d916f32051c0aef0d37e9875b82a6dc37a84f  roms/m88k_ncd88k/88KmCX_2.7.3_O.bin
12e0a9f9c15236a10fbaf927516ced75fb558fb34ffef6a1bc698bb73b55d0da  roms/decstation_5000_200/pmag_ba_5.3a.bin
ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1  roms/decstation_5000_200/pmaz_aa_5.3d.bin
ab93e56f3346a44dc6fe84d9aaf4d9ae797e1e353173e2202f5aa277b8c65adb  roms/decstation_5000_200/pmad_aa_5.3a.bin
ee4f445674217aa91fcac7cc06d14932e693908872939d475bfa6531becac7e2  roms/decstation_5000_200/pmagb-ba.bin
68f0fe2d946f93f86701c69630a2d8b6e7e64c39c0b1b83f0dfc1e73e47dd7b7  roms/decstation_5000_200/pmag_ba_5.3a_notests.bin
a18e530ebe26441e08dd139ce239ce3df2b4bb6538a52cd313d3bda9e67c3c01  roms/decstation_5000_133/ds5000-133_005eb.bin
ee4f445674217aa91fcac7cc06d14932e693908872939d475bfa6531becac7e2  roms/decstation_5000_133/pmagb-ba-rom.img
36abc94a077c3890c6e5def4c30b4309d34607ad13d38cdf997da3c22d7d2c53  roms/decstation_5000_133/ds5k133.zip
bb097a1136ec325cda6b704b710e07aa9c0c83c9102e5c85f4d45b412b967400  roms/decstation_5000_133/kn02_ba_5.7j_notests.bin
68f0fe2d946f93f86701c69630a2d8b6e7e64c39c0b1b83f0dfc1e73e47dd7b7  roms/decstation_5000_133/pmag_ba_5.3a_notests.bin
c8365f5bdc65b6858f0aca2c61791db5ad50c6952518c87b4cd1ef2be9a07d49  roms/decstation_5000_240/kn03_aa_5.1b.bin
6c3b845b8bd6bae3d7f283c1b617dd960632eb916d5117a9b1bb0eb49740ea8b  roms/decstation_3100/kn01_aa_7.0.bin
911a7e6b29b910827741da7d6a1270dd0e11e199049171677265036e6a5552db  roms/decstation_3100/23-054E8-00.AM27C1024
862711fac957d633fa21b897babdbdf9a74538f1d7c776aa7992d7cc59914f03  roms/decstation_3100/23-055E8-00.AM27C1024
e73a594f3e8c59465ccee562784d9338909acbce09762a51e0d5039f97d77f10  roms/m88k_mvme187/187bug2.2.bin
ef428e46de77b1541545ce5f6dfcafedceadbb6f77fef6cfa3d50f66d4507b19  roms/m88k_tp881v/tp881v_5.04.bin
f322d2d361ed8b51879cc39c04dd688efe1de0283d383bf690256df5d1e3d257  roms/m88k_tp881v/881V_5.04H_AM27C1024@DIP40.BIN
67e803c95bae73d37fa75ab3dae7e1021326e3d73fba43588ed569d82cf3609c  roms/m88k_tp881v/881V_5.04L_AM27C1024@DIP40.BIN
1074f41692979c3b1ccd26b948ff64033a41eb5125b804af7ac7827c5db58db0  roms/sgi_ip6/ip6prom.BE.bin
a18e530ebe26441e08dd139ce239ce3df2b4bb6538a52cd313d3bda9e67c3c01  roms/decstation_5000_133/kn02_ba_5.7j.bin
12e0a9f9c15236a10fbaf927516ced75fb558fb34ffef6a1bc698bb73b55d0da  roms/decstation_5000_133/pmag_ba_5.3a.bin
0f7abade3a29ef580bb1b71f6532cd4de01d29c5673adc1dbc912c41618cd5cc  roms/axp_dec3000_400/m400_v3_3.rom
0f542208b1e05757c8618c8671f64443ed8ed389df135483dad36deea1995c57  roms/axp_dec3000_400/m400_v7_0.rom
336b388244e41f750cbb2a6d6d7cbcaea8c1190eeb0f1f1495c55d3853eede35  roms/axp_dec3000_400/m400_v3_2-0-sand_sys.bin
8666366085866aa2ca1e01b48189f2f05f1675649d693bfe9acbdd5508f77689  roms/axp_dec3000_400/m400_v3_2-1-sand_io.bin
7b645f6d1d91db349a2d6ae2af1f90758627be6fe1d3dc10e88ff0d338da06ca  roms/axp_dec3000_400/m400_v3_2-2-sand_sys.bin
21048221a49b848e77d82fbaa0d8e833cee79f32c9450acd81c4f2ab02d843ae  roms/axp_dec3000_400/m400_v3_3-0-sand_sys.bin
a06945140873fecbdf82bd83923fc862515ba1dd12368696f23cbb19257c3c2c  roms/axp_dec3000_400/m400_v3_3-1-sand_io.bin
60659e3787a85562baf76da37043f37dc87ef00fa48d1cf07882856264c8695f  roms/axp_dec3000_400/m400_v3_3-2-sand_sys.bin
823e2ed2970638f2811773e9e3fc585968cc88b4fb92d195103688f0c0327d72  roms/axp_dec3000_400/m400_v7_0-0-sand_sys.bin
992e2268f2b4880c76cf631ce5be54a73031f38248e420495db01f0662d0de56  roms/axp_dec3000_400/m400_v7_0-1-sand_io.bin
e2d69bee680921ce84301340c080003b1a794a398404ab566e3fa36f9dd09a8e  roms/axp_dec3000_400/m400_v7_0-2-sand_sys.bin
ee4f445674217aa91fcac7cc06d14932e693908872939d475bfa6531becac7e2  roms/axp_dec3000_400/pmagb-ba.bin
b750008f4331b241fbdd2de482ec6aa7b45eccafb67b85b0694da02916308d12  roms/axp_jensen/jensen_v1_3.rom
ec3d299acb8a472e0df113bc1245727e7efaa74dbe7aa2649362ce08fbd691db  roms/axp_jensen/jensen/JENSFW.BIN
0da74cd654f208d5ce690f6456b6d16cb70f4a427ca5dda84fc7abe67902a860  roms/axp_jensen/qvision.rom
0da74cd654f208d5ce690f6456b6d16cb70f4a427ca5dda84fc7abe67902a860  roms/axp_avanti/qvision.rom
9b4d9d5d2c979f30fc3d44bee3029ce4b848aa7b52093b2701d71420fe635c86  roms/axp_avanti/avanti/AVANTI_E13_SRMV7.0-9.bin
57c0efead07f063fcddcbc57005f3f29e7302f21b397790afdd56b3f923db238  roms/axp_avanti/avanti/AVANTI_E19_SRMV7.0-9.bin
682d577076bb7a69614d3a2b4f97fd374823a9dde3ae0a4e14d0cf243645e7a4  roms/axp_avanti/avanti/AVANTI_E33_ARC4.58.bin
972161c3ec4cfebd97e8f9feb5ec026c97fbf866307d4f8af85998b5adfc2244  roms/axp_avanti/avanti/AVANTI_E46_ARC4.58.bin
c8ae6dbf055484742a95c46bddb0d5e962fcff051fd9b963217ce903b0aa7003  roms/axp_avanti/avanti/AVANTI_E47_DROM1.7.bin
6ac55c347a6bc5019e0a79e167fbc2a87c320aef5f9efb4f85f07ad00395252a  roms/axp_avanti/as200/DEC_54-23254-03_E13.BIN
9eae7a0417d6da7d8c4fa28e892cbc9c88f902b8b10735d80ac9b5eb03dbd561  roms/axp_avanti/as200/DEC_54-23254-03_E19.BIN
887ac1a27b4e998b38adf9c01b682dce6a9a28a2ff389dcbdbfbbd3e35acf01b  roms/axp_avanti/as200/DEC_54-23254-03_E33.BIN
5dfa19fff835e49a705e00fdb3e2703b734ada85e0250f41ea5e34512dacd077  roms/axp_avanti/as200/DEC_54-23254-03_E46.BIN
557453be47aaad0f0097f8959019ab3868d86026519cd4b296998b495922a817  roms/axp_avanti/as200/DEC_54-23254-03_E47.BIN
557453be47aaad0f0097f8959019ab3868d86026519cd4b296998b495922a817  roms/axp_avanti/as200/DiagnosticROM-Dec94-v1.2_AKA-E47.BIN
88d6a666495ad14ab5988d8cb730533cfc94ec2cfd53a7eeda14642ab0d4abf9  roms/sh_dreamcast/dc_boot.bin
dd8b365521a9c08bb4c170da3592212580f7251f35a45d6083774d1c030bc3e3  roms/sh_dreamcast/dc_flash.bin
30f7b8a7e5a0fd03b7e75b0872a9b406c0fd4444aa88640e3679b0e67ae0326d  roms/sh_dreamcast/dc_bios.zip
c53e491215016b9fa5dd529d74f3d4f43d7614bbeea9aa1d53c7240161d8c1f8  roms/ppc_rs6000_860/P91G1671.IMG
2f3e0978699a9b48fdb0be71cce12e02a6c4227cbc273e49718b9fd14c812c1d  roms/ppc_rs6000_860/860.nvram
136b9dca2d15fe6619a36974281d535adf86753d7cc80e2561ac4840922860a9  roms/ppc_rs6000_860/860.nvram.aix415
dcb4463158aa6d95d659c4d152c7fb420cc5dd09ffe078316503163c6fb84eda  roms/ppc_rs6000_860/860.nvram.windows
dcab039e27b7f702bbca4db0db56ca2a9676f8832494c9ea1f592f3f1b3cf12d  roms/ppc_rs6000_860/850.nvram.os2
# generated, not stored:
0a114fa9dbee3e3b95f47c042e141af9a89190b2cfaca3df6ccd68a686c9d27f  avanti.rom  (cat AVANTI_E13 E19 E33 E46 E47)
```

## Media used by `test/*.sh`

These are the old install scripts. Their `.expect` files hard-code
`../../emul/...` paths. P0.3 turns them into `test/guests/` entries that point
here.

| Script | Needs | In the tree as | Status |
|---|---|---|---|
| `test_netbsd8_pmax_install` | `NetBSD-8.0-pmax.iso` | `media/decstation/NetBSD-8.0-pmax.iso` | present |
| `test_netbsd_pmax_install`, `…r4400` | `pmaxcd-5.1.1.iso` | `media/netbsd-pmax/pmaxcd-5.1.iso` | **use 5.1** (5.1.1 isn't available). The guest file for P0.3 points at 5.1 |
| `test_netbsd_arc_install` | `arccd-5.0.iso` | `media/netbsd-arc/arccd-5.0.iso` | present |
| | `netbsd-arc-5.0-RAMDISK.gz` | `media/netbsd-arc/netbsd-arc-5.0-RAMDISK.gz` | present (extracted from the ISO) |
| `test_netbsd8.1_hpcmips_install` | `NetBSD-8.1-hpcmips.iso` | `media/netbsd-hpcmips/NetBSD-8.1-hpcmips.iso` | present |
| | `netbsd.gz` | `media/netbsd-hpcmips/netbsd-8.1-hpcmips.gz` | present (extracted from the ISO) |
| `test_openbsd_landisk_install` | `openbsd_landisk_4.5.iso` | `media/openbsd/openbsd_landisk_4.5.iso` | present (built from `media/openbsd/mirror.math.princeton.edu/pub/OpenBSD/`, see below) |
| `test_openbsd_mvme88k_install` | `openbsd_mvme88k_4.5.iso` | `media/openbsd/openbsd_mvme88k_4.5.iso` | present (built from `…/pub/OpenBSD/4.5/mvme88k/`, which matches OpenBSD's `MD5`) |
| `test_openbsd_luna88k_bootup` | `liveimage-luna88k-raw-20201206.img` | n/a | **unavailable** (that image can no longer be found). Replace it with an OpenBSD/luna88k disk installed from `media/openbsd/…/8.0/luna88k/` |

The two kernels and the landisk ISO were made like this (the ISO's checksum
changes on every rebuild because of timestamps, so check its contents, not
its hash, if you rebuild it):

```sh
xorriso -osirrox on -indev media/netbsd-arc/arccd-5.0.iso \
        -extract /arc/binary/kernel/netbsd-RAMDISK.gz media/netbsd-arc/netbsd-arc-5.0-RAMDISK.gz
xorriso -osirrox on -indev media/netbsd-hpcmips/NetBSD-8.1-hpcmips.iso \
        -extract /hpcmips/installation/netbsd.gz media/netbsd-hpcmips/netbsd-8.1-hpcmips.gz
xorriso -as mkisofs -r -o media/openbsd/openbsd_landisk_4.5.iso -graft-points \
        4.5/landisk=media/openbsd/mirror.math.princeton.edu/pub/OpenBSD/4.5/landisk
xorriso -as mkisofs -r -o media/openbsd/openbsd_mvme88k_4.5.iso -graft-points \
        4.5/mvme88k=media/openbsd/mirror.math.princeton.edu/pub/OpenBSD/4.5/mvme88k
```

```
cdaf631b6e75957401f26aee184e1922f5111c3bee73b179472c1d8bc508e2eb  media/decstation/NetBSD-8.0-pmax.iso
4056e3fd400782c908f30bc036f0154561fd5cb9535e1adb3b66fda9736a034f  media/netbsd-pmax/pmaxcd-5.1.iso
563df08d343a7126dc469119cfa81f0e9ed676242cb72d6694098c1991b34efc  media/netbsd-arc/arccd-5.0.iso
4d060970f29a769a23ae40323b4ef44b19db213e56b45c2f93a0dd2c531f2e91  media/netbsd-hpcmips/NetBSD-8.1-hpcmips.iso
cd9c2e82f18cee4c60e90cd30c0250feff424fceb8b461d9e7e0c1498ae08409  media/netbsd-arc/netbsd-arc-5.0-RAMDISK.gz
7b7e4dc1bb4225c74800d1e5d6bb865fc5eabdfb404ffa7512d05fac85b039c8  media/netbsd-hpcmips/netbsd-8.1-hpcmips.gz
eac77293569c13b132a6a773e606ef4bb3d6f9bf20eb37f2e4208ead2efa9dc2  media/openbsd/openbsd_landisk_4.5.iso  (local build)
d3e7e5b1951131d1a667e55ac6e027938c73d559dcc8f856b3d42da34813c463  media/openbsd/openbsd_mvme88k_4.5.iso  (local build)
```

## Media named in `doc/`

This table lists, per machine page, what `doc/` asks for and where it is.
Checksums for the `media/decstation/decstation_*` dirs are in their own
`SHA256SUMS`. The others are listed here where computed, `TODO` otherwise.

| Doc page | File | In the tree as | SHA-256 |
|---|---|---|---|
| decstation | `NetBSD-10.1-pmax.iso` | `media/decstation/decstation_netbsd-10.1/` | in dir |
| decstation | `NetBSD-11.0-pmax.iso` (does not boot) | `media/decstation/decstation_netbsd-11.0/` | in dir |
| decstation | `ultrix-4.5.iso` | `media/decstation/decstation_ultrix-4.5/mips_ultrix_4.5.iso` | `3931024c…` (in dir) |
| decstation | `openbsd-2.8-pmax.iso` (built from the 2.8 tree) | tree: `media/decstation/decstation_openbsd-2.8/` | in dir |
| decstation | `debian-31r6a-mipsel-netinst.iso` | `media/decstation/decstation_debian-3.1r6a/` | `0433ecb2…` (in dir) |
| decstation | `initrd.gz` | n/a: it is `/boot/initrd.gz` on the installed disk | left out |
| decstation | `mipsel-root-20011216.tgz`, `vmlinux-2.4.31` (Red Hat example) | n/a | missing, low priority |
| decstation | `pmax.tar.Z` (Mach) | `media/decstation/decstation_mach-3.0/pmax.tar.Z` | present |
| decstation | `ds5000-133_005eb.bin`, `ds5k133.zip` (MAME set), `pmagb-ba-rom.img` | `roms/decstation_5000_133/` | present (see ROMs) |
| decstation | `DECstation5000_125_promdump.bin` | n/a | left out: only from a real 5000/125, and none is available. The 5000/1xx is covered by `kn02_ba_5.7j.bin` |
| decstation | `decstation5000_200.bin`, `pmaz-aa.bin`, `pmad-aa.bin` (old names) | `roms/decstation_5000_200/kn02_aa_5.3s.bin` etc. | see ROMs |
| configfiles | `kn01-aa.v7.01.img` (DECstation 3100 ROM) | `roms/decstation_3100/kn01_aa_7.0.bin` | present (own dump, V7.0) |
| configfiles | `osf1_v3.iso` | `media/alpha/osf1_3.x/` (`.rar`) | TODO |
| dec3000 | `openvms_axp_1_0.iso` | `media/alpha/vms-1.5/openvms_axp_1_0.iso` | `8ccc0d1f998fc16db13bc1b417db580d67ef4659fc6cb1b34a503267c0525c95` |
| dec3000 | `VMS_AXP_SPL_AXPBINNOV945.iso` | `media/alpha/vms-1.5/` | `74acefe75ee1f0597eeaa71785ba4e0a1b97152a5a4f8cd34dba2dc85af53f6f` |
| dec3000 | `du40d.iso` (Digital UNIX 4.0D) | probably among `media/alpha/digitalunix_4.x/*.iso.lz` | TODO, identify |
| jensen | `nt31_alpha.iso` | `media/alpha/nt31/nt31_alpha.iso` | `76cc14a861aa3fc5a18ce6cd5867721692bb7e25374797efe045e10130515f36` |
| jensen | `ecu.img` (EISA config floppy) | `media/alpha/nt31/ecu18.img` | `033d050ea198740438ddab2295f0002431c5f33fed95c0e083129c388efd9db9` |
| jensen | `openvms_axp_1.5-1H1_os.iso` | `media/alpha/vms-1.5/` | `b56b6d1699624057ccbd644c7a3f249be0624579fe87188aa0e46fb9998939ef` |
| jensen | `U40.bin`, `U21.bin` (QVision chips) | combined as `qvision.rom` | see ROMs |
| jensen-plan | `dec-osf1-2.0b_firmware-v2.8_cd.iso` | `media/alpha/osf1_2.x/OSF1 AXP 2.0b - Firmware 2.8.rar` | TODO |
| avanti | `AS200_V7_0.EXE`, `AS400_V*.EXE`, `AS255_V8_1.EXE` (firmware updaters) | n/a | missing. Chip dumps are used instead |
| avanti | `cdrom.iso` (whatever OS CD) | n/a | example name |
| dec3000-plan | `OSF1-1.0-src.tar.bz2`, `osf1-src-v2.0.tgz` | n/a | reference only, not a boot asset |
| mvme88k | `187bug2.2.bin` (187Bug EPROM, 1 MB) | `roms/m88k_mvme187/187bug2.2.bin` | present |
| mvme88k | `sysv.img` (SysV/88 disk) | `disks/m88k_mvme187_sysvr3.2/`, `disks/m88k_mvme187_sysvr4/` (incl. `sysvr4_preinstalled.img`) | present |
| tp881v | `tp881v_5.04.bin` (TP881 V5.04 EPROM, 256 KB) | `roms/m88k_tp881v/tp881v_5.04.bin` | present (`ef428e46…`) |
| tp881v | `tpix-1.07b2.tap` (TP-IX/88K 1.07 Beta 2 SysV.3.2 tape) | `media/m88k/m88k_tpix-1.07b2/tpix-1.07b2.tap` | present (`5cc73532…`, plus `ref/TPROM-88K.pdf`) |
| luna88k | OpenBSD 6.8 `bsd`, `bsd.rd`, `boot`, `*68.tgz` | n/a (`media/openbsd/` has 8.0/luna88k) | 6.8 missing. Mirror into `media/openbsd/` |
| luna88k | `luna88k.MK84.tar.Z` (Mach source) | n/a | reference only |
| sgi_o2 | `netbsd-{GENERIC,INSTALL}32_IP3x.gz` (8.0), OpenBSD 6.8 sgi sets, `bsd.IP32` | `media/netbsd-sgimips/NetBSD-{8.2,9.3}-sgimips.iso` hold the NetBSD kernels | NetBSD present (8.2/9.3, not 8.0); OpenBSD missing |
| hpcmips | `netbsd-GENERIC.gz` / `netbsd.gz` | inside `NetBSD-8.1-hpcmips.iso`. Older releases: `hpcmipscd-*.iso` | see above |
| arc | `NetBSD-7.1.2-arc.iso`, `openbsd_arc_2.3.iso` | `media/netbsd-arc/` has 1.6.2, 2.1, 5.0, 8.1, 9.3 | 7.1.2 and OpenBSD missing |
| algor | `algor_files.iso`, `netbsd-P5064.gz`, `netbsd-INSTALL.gz` | n/a | missing |
| cats | `NetBSD-8.1-cats.iso`, `openbsd_cats_4.0.iso`, `netbsd-{GENERIC,INSTALL}.aout.gz`, `debian_cats.img` | n/a | missing |
| cobalt | `NetBSD-7.1.2-cobalt.iso` | n/a | missing |
| evbarm | `evbarmcd.iso`, `netbsd-wd0-IQ80321.gz`, `netbsd.aout-INSTALL.gz` | n/a | missing |
| evbmips | `NetBSD-8.0-evbmips-mipsel.iso`, `netbsd-{MALTA,INSTALL_MALTA}.gz`, `debian_lenny_mipsel_small.qcow.gz` | n/a | missing |
| landisk | `landisk.iso` / `openbsd_landisk.iso`, `netbsd-GENERIC.gz` | `media/openbsd/openbsd_landisk_4.5.iso`; OpenBSD 8.0 tree in `media/openbsd/` | OpenBSD present; NetBSD/landisk missing |
| macppc | `macppccd-4.0.1.iso`, `netbsd-GENERIC.MP.gz`, `HelenOS-0.7.1-ppc32.iso` | n/a | missing |
| netwinder | `netwindercd-3.1.iso` | n/a | missing |
| pmppc | `pmppccd-3.1.iso`, `netbsd-PMPPC.gz` | n/a | missing |
| prep | `prepcd.iso` | n/a | missing |
| ps2 | `netbsd-GENERIC.gz` (playstation2) | n/a | missing |
| rpi | `netbsd-RPI.gz`, `kernel.img`, `bsd-pi-250580M.img.xz`, `HelenOS-0.7.2-arm32-raspberrypi.bin` | n/a | missing |
| vocore | `lede-17.01.4-ramips-rt305x-vocore-16M-initramfs-kernel.bin`, `vocore.dock2.bin` | n/a | missing |
| dreamcast | `dc_bios.bin`, `dc_flash.bin` | `roms/sh_dreamcast/` | see ROMs |
| dreamcast | `netbsd-GENERIC_MD.gz` (8.0), `roto.bin`, `serial_slave.tar.gz`, `gltest.bin`, `lc2000.iso`, `livecd.raw.bz2`, `IP.BIN`, `1ST_READ.BIN` | n/a | missing (demos and test programs) |

The tree also holds media that no doc names yet. These are candidates for
future guests:
- NetBSD 10.1 for alpha, arc and hpcmips; NetBSD/sgimips 8.2 and 9.3
- NetBSD/alpha 1.2 (`media/netbsd-alpha/netbsd-1.2/`) and 1.6.2 to 9.3, NetBSD/pmax
  and NetBSD/hpcmips from 1.6.2 to 9.3
- 4.4BSD-Lite2/pmax self-hosting image `media/decstation/bsd44f-pmax-self-20210613.dkimg.gz`
- Plan 9 editions 1–4 (`media/mips/plan9/`)
- the OSF/1 MIPS tapes (`decstation_osf1-*`), Ultrix 3.1D to 4.4, and Sprite
- the 4.4BSD/pmax image `media/decstation/bsd44-pmax.img`
- `media/netbsd-hpcmips/netbsd-1.5-hpcmips` (NetBSD 1.5 hpcmips install files)
- `media/openbsd/cloudflare.cdn.openbsd.org/pub/OpenBSD/8.0/` (all arches; landisk,
  luna88k, alpha, macppc are gxemul-relevant)
- Digital UNIX 3.2 and 4.x, Tru64 5.x, OSF/1 AXP 1.x to 3.x

## Ready-installed disks

Copied on 2026-12-26 from the working folders of earlier runs (folder in
brackets is the old name). Each has its `machine.json`/`run.sh` and NVRAM. A
stub `README.gxemul` notes the origin. None is yet confirmed clean.

| Dir under `disks/` | Guest | Disks |
|---|---|---|
| `decstation_44bsd` [decmips_44bsd] | 4.4BSD on DECstation (same image as `media/decstation/bsd44-pmax.img`, which P0.2 uses) | `bsd44-pmax.img` |
| `decstation_ultrix-3.1d` [decstation5000_200_ultrix-3.1D] | Ultrix 3.1D, 5000/200 | `rz0.dsk` (+ ConDist `.ufs` media) |
| `decstation_ultrix-4.5` [decmips_ultrix-4.5] | Ultrix 4.5, 5000/200 and 3min | `ultrix-4.5.img`, `ultrix-4.5-3min.img` |
| `decstation_5000_133_ultrix-4.5` [decstation5000_133_ultrix-4.5] | Ultrix 4.5, 5000/133 | `rz0.dsk`, `rz1.dsk` (+ ULTRIX ConDist 1993–95 `.ufs` media) |
| `decstation_5000_240_ultrix-4.5` [decstation5000_240_ultrix-4.5] | Ultrix 4.5, 5000/240 | `ultrix-4.5.img` |
| `decstation_osf1-1.0` [decmips_osf1-1.0] | OSF/1 1.0 MIPS | `rz0.dsk` |
| `decstation_osf1-1.0-silver` [decmips_osf1-1.0_silver] | OSF/1 1.0 silver: tapes only | n/a |
| `decstation_osf1-2.0` [decmips_osf1-2.0] | OSF/1 2.0 MIPS | `rz0.dsk`, `osf1_2.0.dsk` |
| `decstation_5000_133_osf1-1.1` [decstation5000_133_osf1-1.1] | not an OSF/1 install: holds Sun CD images in `x/` | n/a |
| `decstation_sprite` [decstation5000_200_sprite] | Sprite, 5000/200 | `rz0.dsk` (+ backups) |
| `axp_dec3000_vms-1.0` [dec3000_vms_1.0] | OpenVMS AXP 1.0, DEC 3000/400 | `rz26.img` |
| `axp_dec3000_osf1-1.2` [dec3000_osf1_1.0] | DEC OSF/1 AXP 1.2, DEC 3000/400 | `rz26-osf1.2-installed.img`, `rz26.img` |
| `axp_jensen_nt-3.1` [dec2000_nt31] | Windows NT 3.1, Jensen | `nt_disk.img`, `ecu18.img` |
| `m88k_mvme187_openbsd-5.5` [mvme187_openbsd55] | OpenBSD 5.5, MVME187 | `disk0.img` |
| `m88k_mvme187_sysvr3.2` [mvme187_sysvr3.2] | SysV R3.2, MVME187 | `mvme866_{1,2}.dd` |
| `m88k_mvme187_sysvr4` [mvme187_sysvr4] | SysV R4, MVME187 | `disk0.img`, `sysvr4_preinstalled.img`, `mvme866_{1,2}.dd` (+ FH40.4x tapes, 88open CDs) |
| `sgi_ip6_irix-4.0.5` [iris4d20-irix405-gxemul] | IRIX 4.0.5 on IRIS 4D/20 (IP6 support is in the tree since 1.0.36; see its `README.txt`) | `disk/dks0d1.img` |

### `axp_dec3000_vms-1.0`

OpenVMS AXP V1.0 on a DEC 3000/400 (Alpha). Boot suite guest:
`test/guests/dec3000-vms-1.0`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/axp_dec3000_vms-1.0/rz26.img` (DKA0) | 1050040320 | `658b626929de1bb3713f6c1d95f6a7c80fe891b4dfb5ad54f8ccc8b5b3d597bb` |
| `disks/axp_dec3000_vms-1.0/nvram.bin` | 50 | `9d2cdcd694b08610b3467770d49a502646726067eb5d2bfa68438878b4698818` |
| `roms/axp_dec3000_400/m400_v3_3.rom` (the same as the one next to the disk) | 524288 | `0f7abade3a29ef580bb1b71f6532cd4de01d29c5673adc1dbc912c41618cd5cc` |

- **Installed:** the base system (volume label `ALPHAVMS010`), and DECwindows Motif
  1.2 for OpenVMS AXP. The node has no name. Of UCX (TCP/IP) 3.2, only the release
  notes are there.
- **Boot:** `boot dka0`; the firmware (SRM) stops at its prompt (`AUTO_ACTION =
  HALT`), and `BOOTDEF_DEV` isn't set in the NVRAM. Without a framebuffer in slot
  0, the console is the serial line, for VMS too.
- **Date:** the clock always has the year 1970, with the host's month and day. VMS
  asked for the date with the host in February and March, but not in December
  (probably it asks if the clock is behind the last use, in November 1970).
  `boot -fl 0,1 dka0` (sent in two parts) stops at `SYSBOOT>`, where `SET SETTIME 1`
  and `CONTINUE` make it always ask.
- **DECwindows:** at the end of the startup it says that the system parameter
  `NPAGEDYN` (663552) should be at least 670000, and asks if AUTOGEN should change
  that and reboot. With NO, the startup ends without DECwindows. YES isn't tested.
- **Login:** the passwords aren't known. `Username:` comes when return is typed
  after the startup process has logged out.
- **State:** probably not shut down: the volume is still marked as mounted (write
  count 1 in the storage control block). VMS boots without a message about it.
- The other files are media: the V1.0 and V1.5-1H1 CDs, the ECO CDs, and the
  layered products (`VMS_AXP_SPL_*`). The guest doesn't use them.
- Its `machine.json` and `run.sh` write to `rz26.img`.

### `axp_dec3000_osf1-1.2`

DEC OSF/1 AXP V1.2 (it calls itself `DEC OSF/1 T1.2-2 (Rev. 5)`) on a DEC 3000/400
(Alpha). Two disks, each with its own installation. Boot suite guest, with the
first one: `test/guests/dec3000-osf1-1.2`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/axp_dec3000_osf1-1.2/rz26-osf1.2-installed.img` (rz0) | 1050040320 | `c1ff8058a9ece8a97aafe7c8f8ee75246e0e9c53b1f3e06e0a7b313cbec61360` |
| `disks/axp_dec3000_osf1-1.2/rz26.img` (rz0, not used by the guest file) | 1050040320 | `c7dbb9364d9dc9ab8fb1164feb686dba151a680ce19dbb9cee4533df0040328f` |
| `disks/axp_dec3000_osf1-1.2/nvram.bin` | 75 | `0133389dc7817c46160e166ffffdf0b0f3e140d67f25d9e3d2a2146d78d53f9e` |
| `roms/axp_dec3000_400/m400_v3_3.rom` (the same as the one next to the disks) | 524288 | `0f7abade3a29ef580bb1b71f6532cd4de01d29c5673adc1dbc912c41618cd5cc` |

- **`rz26-osf1.2-installed.img`:** as the installation left it, host name `alpha`,
  with a kernel built without the framebuffer. Base system, networking, NFS, the
  compiler back end, and what is needed to build a kernel; no X11 or manual pages.
- **`rz26.img`:** the disk that `machine.json` uses, host name `osf112`, with a
  kernel built for the framebuffer (PMAGB-BA). Nearly everything is installed
  (X11/DECwindows, development tools, manual pages, Emacs), and it was used
  afterwards. It boots to `login:` on the serial console in the same way.
- On both, root is on `rz0a`, swap on `rz0b`, and `/usr` on `rz0g`
  (`/usr/sbin/setld -i` lists the subsets). The network isn't configured.
- **Boot:** the firmware (SRM) stops at its prompt (`AUTO_ACTION = HALT`). `boot`
  or `boot -fl a` boots multi-user from `DKA0` (`BOOTDEF_DEV` and `BOOT_OSFLAGS` in
  the NVRAM), and `boot -fl s` gives a root shell in single-user mode. Without a
  framebuffer in slot 0, the console is the serial line. With an empty NVRAM, the
  firmware first asks for the language.
- **Login:** the root passwords aren't known. The login on the serial console is
  already turned on.
- **State:** both were shut down cleanly; the check at boot repairs nothing.
- Its `machine.json` and `run.sh` write to `rz26.img`, and connect to another
  host.

### `axp_jensen_nt-3.1`

Windows NT 3.1 for Alpha (build 528) on a DECpc AXP 150 (Jensen), computer name
`AXPNT31`, installed with the QVision display card. Boot suite guest:
`test/guests/jensen-nt-3.1`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/axp_jensen_nt-3.1/nt_disk.img` (SCSI ID 0) | 535657472 | `1ad0a89606ae9ac42b7ced61df1836337674d4b7fe2a1b21bb590363ecd05c27` |
| `disks/axp_jensen_nt-3.1/nvram.bin.flash` (not used by the guest file) | 1048576 | `a8d9f71e21d642e909ebe82fd48c58c98b15edbd01450b4a81f944db04a2b09b` |
| `roms/axp_jensen/jensen_v1_3.rom` (the same as the one next to the disk) | 1048576 | `b750008f4331b241fbdd2de482ec6aa7b45eccafb67b85b0694da02916308d12` |
| `roms/axp_jensen/qvision.rom` (the same as the one next to the disk; only with the display) | 65536 | `0da74cd654f208d5ce690f6456b6d16cb70f4a427ca5dda84fc7abe67902a860` |

- **Installed:** a finished installation, with networking (the driver of the DE422
  card, and TCP/IP). The first partition is the FAT system partition (5 MB,
  `\os\nt\osloader.exe`), the second one NTFS, with NT in `\winnt`.
- **Boot with the display** (`qvision.rom` in slot 2, and a copy of
  `nvram.bin.flash`): `Boot Windows NT Version 3.1` in the ARC console's boot menu
  gets to the logon screen (Ctrl+Alt+Del). Keys typed during the power-up tests can
  hang them.
- **Boot on the serial console:** the firmware works on COM1, but NT needs a
  display. It starts, and stops when the Win32 subsystem does (`STOP: c0000143`,
  `KERNEL_VIDEO_DRIVER.SYS is bad or missing`; this is only in memory, not on the
  serial line). So the guest file ends where the firmware starts the loader.
- **Flash:** `nvram.bin.flash` has the boot selection, and an EISA configuration
  with the QVision. Without that card, the firmware says that this configuration
  must be fixed, and doesn't boot NT. The guest file starts without it, and adds the
  boot selection in the ARC console's menus. There is no `nvram.bin`; none is needed.
- **Date:** the ARC console shows the year 20 years too early, and doesn't boot NT
  with the clock in 2012 or before, or in 2060.
- **Login:** the passwords aren't known.
- **State:** the NTFS volume isn't marked as needing a check.
- `ecu18.img` is the EISA configuration floppy, and `ecu18_copy.img` a copy that has
  been written to. `nt31_alpha.iso` is the installation CD. Not used by the guest.
- Its `machine.json` and `run.sh` write to the disk, the floppy and the flash.

### `decstation_sprite`

Sprite (kernel `KS.390 (ds5000) (5 Jan 93 14:59:42)`) on a DECstation 5000/200, host
name `mipssprite.servium`: the demonstration disk of the Sprite CD, set up for a
machine with a framebuffer (PMAG-BA in slot 0). Boot suite guest:
`test/guests/decstation-sprite`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_sprite/rz0.dsk` (rz0) | 83973120 | `98807da74c676c0a684236b9c3cee869835ac168e67e8bd57d662af6c04438e1` |
| `disks/decstation_sprite/ds5000.bt` (not used) | 83973120 | `7d8b9014b4b376330004c3df582ab111696280b9477dc242353754944aab1ef2` |
| `disks/decstation_sprite/nvram.bin` (not used) | 75 | `e9aa2dacde2954a9d3ee4e754ff5665c0a5f4f4f7dcbd1350c85fb602004c82e` |
| `roms/decstation_5000_200/kn02_aa_5.3s.bin` | 262144 | `47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7` |
| `roms/decstation_5000_200/pmaz_aa_5.3d.bin` (SCSI, slot 5) | 32768 | `ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1` |

- **`ds5000.bt`:** the disk image as it is on the CD (the MD5 is the one in
  `doc/machine_decstation.html`). Its first boot asks for the host name and
  addresses (`boot.txt`, also from the CD). `rz0.dsk` is a copy of it on which that
  was done.
- **Backups:** `rz0.dsk.bak` is an earlier copy that was set up with the same host
  name. `rz0.dsk.bak2` is the same, followed by zeros up to 535657472 bytes, and
  `rz0.dsk.bak3` is of that size too, with later changes. Not tried.
- `sprite.tgz` and `sprite.iso` are from the CD. The first has the sources of the
  kernel (`Sprite/src/kernel`) and of the boot program (`Sprite/src/boot/decprom`).
- **Boot:** `boot 5/rz0/vmsprite` at the PROM's prompt. It boots multi-user, from
  its own disk, without a network or a file server. The PROM needs the ROM of the
  SCSI controller to find the disk.
- **Serial console:** Sprite has none on this machine. It prints through the PROM
  when there is no framebuffer, but its serial driver turns off the transmitter
  that the PROM uses, so a normal boot hangs after `SCSI controller "SCSI#0" in
  slot 5`. The guest file changes one byte of the kernel in memory, and then it
  gets to `Login:`. Input is only taken from the keyboard, so one can't log in.
- **Login:** root, without a password, according to `boot.txt`; not tried.
- **Network:** a fixed address, 10.3.0.95, with the gateway 10.3.0.1. It doesn't
  match the emulator's NAT, and is off for the test.
- **State:** Sprite says that the disk is marked as just checked, and skips the
  check. It also says `Attach "/dev/rsd00c" on "/": there was an error`, and goes on.
- Its `machine.json` and `run.sh` are for another computer, write to the disk, and
  connect to another host.

### `decstation_5000_133_ultrix-4.5`

Ultrix 4.5 (Rev. 47) on a DECstation 5000/133, host name `mipsu45`, installed with
a framebuffer (PMAG-BA in slot 0). Boot suite guest:
`test/guests/decstation-5000-133-ultrix-4.5`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_5000_133_ultrix-4.5/rz0.dsk` (rz0) | 4290478080 | `a173ba6d810e628e233322d1c1d4c6b01ab18bc649a661b177f8daaef8f77d1b` |
| `disks/decstation_5000_133_ultrix-4.5/rz1.dsk` (rz1) | 1050255360 | `68d2c08e79b74ea5d1264baddaea85d984be67325332328ec707ae75a162f597` |
| `disks/decstation_5000_133_ultrix-4.5/nvram.bin` (not used) | 50 | `b0fc3141cddcda75556a5a70ffc015712503ed8a9b7c9438d37d743e442321d0` |
| `roms/decstation_5000_133/kn02_ba_5.7j.bin` | 262144 | `a18e530ebe26441e08dd139ce239ce3df2b4bb6538a52cd313d3bda9e67c3c01` |

- **Installed:** base system, networking and NFS, X11/DECwindows and Motif,
  development tools, DEC C and C++, manual pages, and unsupported software (68
  subsets, listed by `/etc/setld -i`), and in `/usr/local` GNU tools, `bash`,
  `gdb` and `ssh`. Both disks are needed: root is on `rz0a`, `/var` (a link to
  `/usr/var`) on `rz0g`, and `/usr` on `rz1h` (the whole disk).
- **Boot:** `boot 3/rz0/vmunix -a` boots multi-user; without `-a`, it gives a root
  shell in single-user mode. The installed kernel works on the serial console too.
  `/genvmunix` is only on `/usr`, where the PROM can't boot it from. But
  `/etc/fstab` has `/var` before `/usr`, so `/var` isn't mounted, and the
  multi-user boot ends in single-user mode, after `standard daemons:`. The guest
  file changes the order, in the overlay; `mount -a` twice in single-user mode,
  and then `exit`, works too.
- `nvram.bin` has `boot=3/rz0/vmunix -a` and `haltaction=b`. The guest file starts
  with an empty NVRAM, so that the PROM always stops at its prompt.
- **Login:** the root password isn't known (it isn't empty). `/etc/ttys` has only
  the login on the framebuffer; the guest file turns the one on the console on,
  in the overlay.
- **State:** shut down cleanly; the check of the file systems at boot finds
  nothing to repair.
- Its `machine.json` and `run.sh` are for another computer, write to the disks, and
  connect to another host.

### `decstation_osf1-1.0`

DEC OSF/1 V1.0 for MIPS on a DECstation 5000/200, host name `osf110s`, installed
with a framebuffer (PMAG-BA in slot 0). Boot suite guest:
`test/guests/decstation-osf1-1.0`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_osf1-1.0/rz0.dsk` (rz0) | 1000473600 | `1b435f957a01bdfc69726d1ef8a71e4bd2eae2b758c76e2c946b4cd7934b2827` |
| `disks/decstation_osf1-1.0/nvram.bin` | 50 | `6737c862c6c7d6611ea83e1f057374d6ead7c54aca9c8ac05403d8710567b600` |
| `roms/decstation_5000_200/kn02_aa_5.3s.bin` | 262144 | `47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7` |
| `roms/decstation_5000_200/pmaz_aa_5.3d.bin` (SCSI, slot 5) | 32768 | `ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1` |

- **Installed:** base system, networking and NFS, X11/DECwindows and Motif,
  development tools, manual pages, and Emacs (`/usr/sbin/setld -i` lists the
  subsets). `/usr/math` has Mathematica files (its CD image is in the same
  directory; not tried). Root is on `rz0a`, swap on `rz0b`, `/usr` on `rz0g`.
- **Boot:** the PROM stops at its prompt (`haltaction=h`, and `boot` isn't set).
  `boot 5/rz0/vmunix -a` boots multi-user, on the serial console too; without
  `-a`, it gives a root shell in single-user mode. Without the ROM of the SCSI
  controller, the PROM finds no disk.
- **Login:** the root password isn't known. `/etc/inittab` has the login on the
  console commented out; the guest file turns it on, in the overlay.
- **State:** not shut down cleanly. The check at boot repairs `/` (summary
  information) and `/usr` (an empty directory, an unreferenced file, and the
  free block counts), without questions. In single-user mode, run
  `/sbin/bcheckrc` before changing anything on the root file system.
- Its `machine.json` and `run.sh` are for another computer, write to the disk, and
  connect to another host.

### `decstation_osf1-2.0`

DEC OSF/1 V2.0 for MIPS on a DECstation 5000/200. The kernel says
`X2.0-8 (Rev. 155)`, the login prompt `Version 2.0`. There are two finished
installations, both used with a framebuffer (PMAG-BA in slot 0); the tapes in the
directory have the same subsets. Boot suite guest:
`test/guests/decstation-osf1-2.0`, with `osf1_2.0.dsk`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_osf1-2.0/osf1_2.0.dsk` (rz0) | 819201024 | `b9916c12b5be7d8bad3c6d8726e12e19c18d6952e9dc038a30ec63382b62c2a1` |
| `disks/decstation_osf1-2.0/rz0.dsk` (not used) | 1050040320 | `cd481bd2544813c3f96deb0d9f3a4f89add0127a591044d9e4de322b1ac0d391` |
| `disks/decstation_osf1-2.0/nvram.bin` | 50 | `cc2786e1f9910a9d811400edcddaf7075195f7a16b216dcbefba3bc7c4f2ae51` |
| `roms/decstation_5000_200/kn02_aa_5.3s.bin` | 262144 | `47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7` |
| `roms/decstation_5000_200/pmaz_aa_5.3d.bin` (SCSI, slot 5) | 32768 | `ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1` |

- **`osf1_2.0.dsk`:** host name `osf1mips`, with all 50 subsets of
  `bl8_1kits.tap` and `bl8_2kits.tap`: base system, networking and NFS,
  X11/DECwindows and Motif, development tools, manual pages, Emacs, and more
  (`/usr/sbin/setld -i` lists them). It has been used, and has a user account.
- **`rz0.dsk`:** host name `mipsosf120`, a "basic" installation of 11 subsets: base
  system, networking, NFS, and X11/DECwindows, without development tools and
  manual pages. It was hardly used after the installation. This is the disk in
  the directory's `machine.json`. It boots to `login:` with the same steps.
- On both, root is on `rz0a`, swap on `rz0b`, `/usr` on `rz0g`. No network
  address is configured. The realtime subsets of `bl8_3_rt.tap` aren't installed.
- **Boot:** the PROM stops at its prompt. `boot 5/rz0/vmunix -a` boots
  multi-user, on the serial console too; without `-a`, it gives a root shell in
  single-user mode. Without the ROM of the SCSI controller, the PROM finds no
  disk.
- **Login:** the root passwords aren't known (they aren't empty). `/etc/inittab`
  has the login on the console commented out; the guest file turns it on, in the
  overlay.
- **State:** both disks were shut down cleanly, and the check at boot has nothing
  to repair. In single-user mode, `/sbin/bcheckrc` mounts the file systems
  writable.
- Its `machine.json` and `run.sh` are for another computer and write to the disk.

### `decstation_ultrix-3.1d`

Ultrix V3.1D (Rev. 54) with Worksystem V2.2 on a DECstation 5000/200, host name
`mipsu31d`, installed with a framebuffer (PMAG-BA in slot 0). Boot suite guest:
`test/guests/decstation-ultrix-3.1d`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_ultrix-3.1d/rz0.dsk` (rz0) | 601374720 | `3a0a28a85929b80ab459262809400a031b610d11e74239679ed472ece8496153` |
| `disks/decstation_ultrix-3.1d/nvram.bin` (not used) | 75 | `028fde98ce42c5f9d7d606804d634eeb26372aeb1db70ee2cc321ded01177fdf` |
| `roms/decstation_5000_200/kn02_aa_5.3s.bin` | 262144 | `47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7` |
| `roms/decstation_5000_200/pmaz_aa_5.3d.bin` (SCSI, slot 5) | 32768 | `ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1` |

- **Installed:** base system, networking and NFS, X11/DECwindows, development
  tools, kernel configuration files, manual pages, document preparation, mail and
  UUCP (`/etc/setld -i` lists the subsets). `/usr/local` has gcc 1.4.2, GNU make,
  tar and gzip, and bash. Root is on `rz0a`, `/usr` on `rz0g`, `/home` on `rz0h`.
  It has been used, and has user accounts.
- **Boot:** `boot 5/rz0/vmunix` at the PROM's prompt gives a root shell in
  single-user mode, on the serial console too; Ctrl-D there (not `exit`) goes on
  to multi-user. `-a` boots multi-user directly. The directory's `nvram.bin`
  makes the PROM do that by itself at power-on; with an empty NVRAM, it stops at
  its prompt. Without the ROM of the SCSI controller, the PROM finds no disk.
- **Network:** a fixed address, 10.3.0.99, with the gateway 10.3.0.1, set in
  `/etc/rc.local`. It doesn't match the emulator's NAT.
- **Login:** the root password isn't known (it isn't empty). `/etc/ttys` has only
  the login on the framebuffer; the guest file turns the one on the console on,
  in the overlay.
- **State:** shut down cleanly. The file system check finds nothing to repair.
- Its `machine.json` and `run.sh` are for another computer, write to the disk, and
  connect to another host.
- The `.ufs` files in the directory are ULTRIX ConDist CDs (Oct 1993), not used by
  the guest.

### `decstation_ultrix-4.5`

Ultrix V4.5 (Rev. 47) on a DECstation 5000/200, host name `mipsu45`, used with a
framebuffer (PMAG-BA in slot 0). Boot suite guest:
`test/guests/decstation-ultrix-4.5`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_ultrix-4.5/ultrix-4.5.img` (rz0) | 4290478080 | `0cc1a0f08e006bc516ba062019a13200cb3a6e80fe09691411e12289d3557b86` |
| `disks/decstation_ultrix-4.5/ultrix-4.5-3min.img` (not used) | 4290478080 | `a48962de52c0fdad9c2b7ecae0e7521bc7b00b607fa1ab8d5e3a5c43339a925b` |
| `disks/decstation_ultrix-4.5/nvram.bin` (not used) | 50 | `e19efcb681a47ea798023591291cc1c26acd3ec32010b1900851c13405f88740` |
| `roms/decstation_5000_200/kn02_aa_5.3s.bin` | 262144 | `47e6bbc3e3096eeb2791abb16d4747d8502d1461a827a322045abc8bdde61ca7` |
| `roms/decstation_5000_200/pmaz_aa_5.3d.bin` (SCSI, slot 5) | 32768 | `ab4f79b207b45796794b918b6ed8cf65c8f930387b00527f86d36cde6d7578d1` |

- **Same files:** the disk and `nvram.bin` are identical to those in
  `decstation_5000_240_ultrix-4.5`. `ultrix-4.5-3min.img` is another state of this
  installation, used with a 5000/1xx (`gxemul-3min.ini`).
- **Installed:** nearly everything: base system, networking and NFS,
  X11/DECwindows and Motif, development tools, manual pages, document preparation,
  and layered products (DEC C, C++, Fortran and Pascal, DECwrite, DECdesign, PHIGS,
  ULTRIX/SQL, SoftPC, …; `/etc/setld -i` lists the subsets). `/usr/local` has GNU
  tools (gcc, gdb, bash, make), Perl 5.004 and geomview. Root is on `rz0a`, `/usr`
  on `rz0g`, `/var` on `rz0f`. It has been used, and has a user account.
- **Boot:** `boot 5/rz0/vmunix` at the PROM's prompt gives a root shell in
  single-user mode; `exit` there goes on to multi-user. `-a` boots multi-user
  directly. With an empty NVRAM, the PROM stops at its prompt. With the directory's
  `nvram.bin`, nothing more came on the serial console after the PROM's first
  self-tests. Without the ROM of the SCSI controller, the PROM finds no disk.
- **Network:** a fixed address, 10.3.0.99, set in `/etc/rc.local`. It doesn't match
  the emulator's NAT. `/etc/fstab` has an NFS file system of the host `macbook`
  (10.0.0.1), meant to be commented out: the boot doesn't mount it, but `mount -a`
  by hand waits for it.
- **Login:** the root password isn't known (it isn't empty). `/etc/ttys` has only
  the login on the framebuffer; the guest file turns the one on the console on,
  in the overlay.
- **State:** shut down cleanly; `fsck -n` finds nothing to repair. But when the
  guest's clock is earlier than the last write to the root file system
  (Jan 1 2000, 02:06 MET), the check at a boot with `-a` "repairs" the root file
  system and reboots. PROM emulation (`-e 3max -j vmunix`) sets the clock from the
  host's, with the year 1999 in December 2026, so it did that then, and the
  emulator ended.
- Its `machine.json` and `run.sh` are for another computer, write to the disk, and
  connect to another host.

### `decstation_5000_240_ultrix-4.5`

Ultrix 4.5 (Rev. 47) on a DECstation 5000/240, host name `mipsu45`, installed with
a framebuffer (PMAGB-BA in slot 0). Boot suite guest:
`test/guests/decstation-5000-240-ultrix-4.5`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/decstation_5000_240_ultrix-4.5/ultrix-4.5.img` (rz0) | 4290478080 | `0cc1a0f08e006bc516ba062019a13200cb3a6e80fe09691411e12289d3557b86` |
| `disks/decstation_5000_240_ultrix-4.5/nvram.bin` | 50 | `e19efcb681a47ea798023591291cc1c26acd3ec32010b1900851c13405f88740` |
| `roms/decstation_5000_240/kn03_aa_5.1b.bin` | 262144 | `c8365f5bdc65b6858f0aca2c61791db5ad50c6952518c87b4cd1ef2be9a07d49` |

- **Boot:** the PROM stops at its prompt (`haltaction=h`, and `boot` isn't set).
  On the serial console, `boot 3/rz0/genvmunix -a` boots multi-user. The
  installed kernel, `/vmunix`, hangs right after `Starting at 0x80030000`
  without the framebuffer.
- **Login:** the root password isn't known. `/etc/ttys` has only the login on the
  framebuffer; the guest file turns the one on the console on, in the overlay.
  `boot 3/rz0/genvmunix` gives a root shell in single-user mode.
- **State:** `/usr` and `/var` were unmounted cleanly, and the check of the root
  file system finds nothing to repair.
- Its `machine.json` and `run.sh` are for another computer, and write to the disk.

### `m88k_mvme187_openbsd-5.5`

OpenBSD/mvme88k 5.5 (GENERIC #14) on a Motorola MVME187, one file system on the
whole disk. The installation is **not complete**: it stopped when the file system
was full. Boot suite guest: `test/guests/mvme187-openbsd-5.5`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/m88k_mvme187_openbsd-5.5/disk0.img` (sd0) | 525385728 | `46ce475c1cfc38bdb95a65b94947eae4fcc4107e2188abf238904c48d8a24b25` |
| `disks/m88k_mvme187_openbsd-5.5/nvram.bin` | 8194 | `62cea8f284c30cd36343f1d50afd7e10037efe164401b495fcb870add3a0d404` |
| `roms/m88k_mvme187/187bug2.2.bin` | 1048576 | `e73a594f3e8c59465ccee562784d9338909acbce09762a51e0d5039f97d77f10` |

The `187bug2.2.bin` next to the disk is the same as the one in `roms/`.

- **Installed:** the sets are unpacked (with `/bsd` and `/bsd.rd`), but there is
  no boot block, no `/boot`, no `/etc/fstab`, and only `MAKEDEV` in `/dev`. The
  host name is still `noname.my.domain`.
- **Boot:** the ROM can't boot the disk (`Illegal IPL Load Address: 00000000`).
  The guest file starts `/usr/mdec/bootsd` with the commands of the ROM, does the
  missing steps from the installer (`/bsd.rd`), and then boots with `BO 0 0`; all
  in the overlay.
- **Login:** `root` has no password (not tried). The guest file turns off the keys
  that `/etc/rc` makes on the first boot, and `sshd`, in the overlay: making them
  takes more than 20 minutes.
- **State:** the file system wasn't unmounted, and has no free space. `fsck` finds
  nothing to repair except the clean flag.
- Its `mvme187.json` and `run.sh` write to the disk, and connect to another host
  (L2TP).

### `m88k_mvme187_sysvr3.2`

Motorola UNIX System V/88 Release 3.2 (R32V3, kernel version 950620) on an MVME187,
host name `sl2klme`. Boot suite guest: `test/guests/mvme187-sysvr3.2`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/m88k_mvme187_sysvr3.2/mvme866_1.dd` (disk 0) | 520095744 | `8bea57eea36ff76137db73ebe25c3fcf41138917074196ee6cc6c94b58cf06d2` |
| `disks/m88k_mvme187_sysvr3.2/mvme866_2.dd` (not used) | 520095744 | `8dac0c8c63a87029693e9a7d38361ab008d69009ec9daaa90fdecc3b957d2949` |
| `disks/m88k_mvme187_sysvr3.2/nvram.bin` | 8194 | `27b9afd7d5b49c5250635c27e71dab76526388666dc9e689b5fd06b003089bd5` |
| `roms/m88k_mvme187/187bug2.2.bin` | 1048576 | `e73a594f3e8c59465ccee562784d9338909acbce09762a51e0d5039f97d77f10` |

- **The two disks:** both have an installed R32V3 with the same host name, and both
  boot to a login prompt. `mvme866_1.dd` has the newer kernel (950620), uses all
  64 MB of memory, and also starts OSI/DP, an OSI network stack. `mvme866_2.dd` has
  kernel version 940208, uses only 32 MB, and has a mistake in `/etc/inittab` that
  makes `uugetty` print errors after the login prompt. The files with the same names
  in `m88k_mvme187_sysvr4` are identical to these; they aren't Release 4.
- **Installed:** the base system, with TCP/IP, NFS, `xdm` and the printer service
  started at boot. Root and `/usr` are separate file systems (type S5). It has been
  used, and has user accounts.
- **Boot:** with the directory's `nvram.bin`, 187Bug runs its self-tests and then
  boots from disk 0 by itself.
- **Login:** the root password isn't known (it isn't empty). The "single user shell"
  that the kernel offers at boot asks for it too.
- **State:** shut down cleanly; the boot finds no file system to check. It was last
  used on 22 June 1995; with a clock earlier than that, the boot stops and asks for
  the date.
- Its `.json` files and `run1.sh`/`run2.sh` are for another computer, write to
  `nvram.bin`, and connect to another host. `mvme187.json` names a disk that isn't
  there. The ROM next to the disks is the same as the one in `roms/`.
- `orig/` has tapes and patches of Release 4 (FH40.4x), not used by the guest.

### `m88k_mvme187_sysvr4`

Motorola UNIX System V/88 Release 4 (R40V4.1; the packages say FH40.41 RM06) on an
MVME187, host name `motor41`. Boot suite guest: `test/guests/mvme187-sysvr4`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/m88k_mvme187_sysvr4/disk0.img` (SCSI ID 0) | 2141755392 | `da0dcfc2d87f32ce9e9d44e3d685282273971f0150402b391759fa6ddebc41e4` |
| `disks/m88k_mvme187_sysvr4/nvram.bin` | 8194 | `656ec9020334627a89b5a85c0fa5fc4cd7d0411e66d85918a96ce3d262a9c146` |
| `roms/m88k_mvme187/187bug2.2.bin` (the same as the one next to the disk) | 1048576 | `e73a594f3e8c59465ccee562784d9338909acbce09762a51e0d5039f97d77f10` |

- **Installed:** according to the package files on the disk, about everything: the
  base system, TCP/IP, NFS, RFS and NIS, X11 and Motif (DeltaWINDOWS), the C
  compiler and development system, manual pages, BSD and XENIX compatibility,
  accounting, and drivers for many VME boards. Root, `/stand`, `/usr`, `/var`,
  `/home` and `/tftpboot` are slices of the disk.
- **Boot:** with this `nvram.bin`, the ROM boots from the disk by itself after its
  self-tests, which take 1 to 3 minutes.
- **Login:** on the console, and on another serial port. The root password isn't
  known (it isn't empty).
- **Network:** a fixed address, 10.3.0.93, on the on-board Ethernet. It doesn't
  match the emulator's NAT.
- **State:** shut down cleanly; the file systems aren't checked at boot.
- **`sysvr4_preinstalled.img`** (545783808 bytes, SHA-256
  `1fc4027ee1c32543e716360afffb2315d06e9a878ede5b999bb933627f7702ed`): the newer
  R40V4.4 (FH40.44), host name `moto`, installed on an MVME197; `orig/`
  has an earlier copy. Not used by the guest file: `/etc/vfstab` names the
  MVME197's disk devices, so `/usr` and `/var` aren't mounted and it ends in
  single-user mode, asking for the root password. It also wasn't shut down
  cleanly. `doc/machine_mvme88k.html` says how to change `/etc/vfstab`.
- **`mvme866_1.dd`, `mvme866_2.dd`:** two disks with Release 3.2, not 4: the same
  files as in `m88k_mvme187_sysvr3.2`.
- **Tapes:** `Motorola_m88k_SYSVR4_FH40.4{1,2,4}.tap` are the installation tapes
  of R40V4.1, 4.2 and 4.4. `sysv_88k_install.tap` and `sysv_88k_backup.tap` are a
  boot tape and a full backup of a system with R40V4.4, both from 2003 (the `.cptp`
  files are the original dumps).
- The `.json` and `run*.sh` files write to the disks and connect to another host.

### `sgi_ip6_irix-4.0.5`

IRIX 4.0.5 on an SGI Personal IRIS 4D/20 (IP6), host name `IRIS`, installed with the
graphics board. Boot suite guest: `test/guests/sgi-ip6-irix-4.0.5`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/sgi_ip6_irix-4.0.5/disk/dks0d1.img` (SCSI ID 1) | 1048707072 | `05f1101136ede92609570f55ca35da051187fc57b87d5274b242b3bc1adcb06a` |
| `disks/sgi_ip6_irix-4.0.5/nvram.bin` | 330 | `a9e71f65b2c8a9c89eee8e2adce2f1b0b539ee9eb02d8585cfc2d988cebf08d5` |
| `roms/sgi_ip6/ip6prom.BE.bin` (the same as the one next to the disk) | 524288 | `1074f41692979c3b1ccd26b948ff64033a41eb5125b804af7ac7827c5db58db0` |

- **Installed:** `eoe1` and `eoe2` with X11, 4Dwm and the GL demos, Motif, Display
  PostScript, ImageVision, IRIS Explorer, Inventor, Showcase, NetLS and NCK, the
  IRIS Development Option 4.1.1 (ANSI C 3.10.1) and IRIS InSight (`versions` lists
  the products). According to `README.txt`, `/usr/local` has GNU tools (gcc 3.0.4
  and 2.8.1, make, bash, perl, …). Root is on partition 0, swap on 1, `/usr` on 6.
- **Boot:** without a display, the machine has no graphics board. The PROM then
  uses serial port 1, although the NVRAM has `console=g`, and stops at its menu:
  `1` boots multi-user. `setenv console d` in the command monitor (`5`) avoids
  error messages about `gfx(0)`. With the display, the PROM boots by itself.
  With an empty NVRAM, there is no Ethernet address, and IRIX got no further than
  `The system is coming up.`
- **Network:** 10.0.0.1, with the gateway 10.0.0.254 (the emulator's NAT).
- **Login:** `root` has no password, and serial port 1 has a login. (`README.txt`
  says that no account has a password, but `sysadm`, `diag` and some system
  accounts are locked.)
- **State:** shut down cleanly on 2026-11-30 (UTC); there is no file system check at
  boot. IRIX's date is one day ahead. With a date before the last write to the
  disk, it takes the time from the file system, with a warning.
- Its `machine.json`, `run.sh` and `run.cmd` write to the disk and the NVRAM, and
  open ports on the host. `bin/` has an older gxemul.

### `ppc_rs6000_860`

AIX 4.1.5, Windows NT 4.0 Workstation (PowerPC, Build 1381), and OS/2 Warp
PowerPC Edition on the IBM RS/6000 Model 860 and Model 850 (ThinkPad Power
Series, PReP). Boot suite guests: `test/guests/rs6000-860-aix415`,
`test/guests/rs6000-860-nt40`, and `test/guests/rs6000-850-os2`.

| File | Size | SHA-256 |
|---|---|---|
| `disks/ppc_rs6000_860/aix415.img` (SCSI ID 3, unpacked from `hd2.img.gz`) | 1073741824 | `8f6906d998ad35d1a5c5b883a7c24c222e709c4d12f764b34ae22294146d66f9` |
| `disks/ppc_rs6000_860/nt40.img` (SCSI ID 6, unpacked from `hd.img.gz`) | 268435456 | `526366f9ac127242f4807f371c813ad4a502423e7be5395e5bf89594052fa733` |
| `disks/ppc_rs6000_860/os2.img` (SCSI ID 6, unpacked from `os2.img.gz`) | 536870912 | `06cfffc3bd6bc853c1b21f9275b8f1a6019d8498e2588b68637407d6a342440e` |
| `roms/ppc_rs6000_860/860.nvram.aix415` | 8192 | `136b9dca2d15fe6619a36974281d535adf86753d7cc80e2561ac4840922860a9` |
| `roms/ppc_rs6000_860/860.nvram.windows` | 8192 | `dcb4463158aa6d95d659c4d152c7fb420cc5dd09ffe078316503163c6fb84eda` |
| `roms/ppc_rs6000_860/850.nvram.os2` | 8192 | `dcab039e27b7f702bbca4db0db56ca2a9676f8832494c9ea1f592f3f1b3cf12d` |

- **Source:** `prozacchiwawa/gxemul-rs6000-860-test` (Art Yerkes).
- **AIX 4.1.5:** Model 860, 128 MB RAM, SCSI ID 3. Boots multi-user into X11
  CDE Installation Assistant on the S3 Aurora64V+ 1024×768 framebuffer.
- **Windows NT 4.0 PPC:** Model 860, 32 MB RAM, SCSI ID 6. Boots in PReP
  Little-Endian mode through PowerPC Portable Boot Loader Ver. 1.51 into
  Windows NT 4.0 Workstation (Build 1381) Begin Logon / Explorer desktop
  (Administrator password `test`).
- **OS/2 Warp PowerPC Edition:** Model 850 (`ibm850`), 128 MB RAM, SCSI ID 6.
  Boots in PReP Little-Endian mode on the Western Digital Paradise WD90C24A
  800×600 framebuffer into the OS/2 Presentation Manager / Workplace Shell
  desktop (`STARTUP.CMD` and "Introducing OS/2").

Still to make: NetBSD 10.1/pmax, OpenVMS 1.5 on the Jensen, OpenBSD/luna88k
(from the 8.0 tree), NetBSD/arc, NetBSD/hpcmips. Each comes from one install
run following the guest's `README.gxemul`.

## Still to procure

**A. Needed by tests that exist today:** nothing. Every asset the tests
need is present, except the luna88k live image, which will be replaced (see above).

**B. Firmware:** nothing.

**C. Media for guests documented in `doc/` (lower priority)**
- NetBSD: `NetBSD-7.1.2-cobalt.iso`, `NetBSD-8.1-cats.iso`
  (+ `netbsd-{GENERIC,INSTALL}.aout.gz`), `NetBSD-8.0-evbmips-mipsel.iso`
  (+ `netbsd-{MALTA,INSTALL_MALTA}.gz`), `evbarmcd.iso` + `netbsd-wd0-IQ80321.gz`,
  `macppccd-4.0.1.iso` + `netbsd-GENERIC.MP.gz`, `netwindercd-3.1.iso`,
  `pmppccd-3.1.iso` + `netbsd-PMPPC.gz`, `prepcd.iso`, algor `netbsd-P5064.gz`
  + `netbsd-INSTALL.gz` + sets, playstation2 `netbsd-GENERIC.gz`, dreamcast 8.0
  `netbsd-GENERIC_MD.gz`, landisk `netbsd-GENERIC.gz`, `netbsd-RPI.gz`.
  (arc: 10.1 is here, so 7.1.2 is not needed.)
- OpenBSD: arc 2.3 (`openbsd_arc_2.3.iso`), cats 4.0 (`openbsd_cats_4.0.iso`),
  sgi 6.8 (`bsd.IP32`, `bsd.rd.IP32`, `*68.tgz`)
- Linux: `debian_lenny_mipsel_small.qcow.gz` (Malta), `debian_cats.img`,
  `vmlinux-2.4.31` + `mipsel-root-20011216.tgz` (DECstation),
  `lede-17.01.4-ramips-rt305x-vocore-16M-initramfs-kernel.bin`,
  `vocore.dock2.bin`
- Others: `HelenOS-0.7.1-ppc32.iso`, `HelenOS-0.7.2-arm32-raspberrypi.bin`,
  Raspberry Pi `kernel.img`, `bsd-pi-250580M.img.xz`, Dreamcast demos
  (`roto.zip`, `serial_slave.tar.gz`, `gltest.bin`, `lc2000.iso`,
  `livecd.raw.bz2`)

**D. Probably already here, to unpack and identify**
- `du40d.iso` (Digital UNIX 4.0D) among `media/alpha/digitalunix_4.x/*.iso.lz`
- `osf1_v3.iso` in `media/alpha/osf1_3.x/OSF1 3.0.rar`
- `dec-osf1-2.0b_firmware-v2.8_cd.iso` in
  `media/alpha/osf1_2.x/OSF1 AXP 2.0b - Firmware 2.8.rar`

## Deliberately left out

Most of the file names in `test/` and `doc/` are not assets:

- **Scratch disks a run creates or writes:** `disk.img`, `disk0.img`,
  `disk-2.img`, `disk{0,1,2}.raw`, `nbsd_*.img`, `nbsd8_pmax.img`,
  `nbsd8.1_hpcmips.img`, `obsd_*.img`, `ultrix.img`, `nt_disk.img`,
  `vms_disk.img`, `rz26.img`, `rz28.img`, `rz29.img`, `redhat_mips.img`,
  `linux.img`, `winnt_test.img`, `tftpboot.img`, `netboot-boot.img`,
  `rootdisk.img`, `overlay.img`, `mytape.img`, `ecu_copy.img`,
  `ecu_nt_copy.img`, `image.img`, `netbsd-pmax.img`.
- **NVRAM that a run writes back:** `nvram.bin`, `nt_nvram.bin`. Seed copies
  can go in `nvram/`, but tests copy them before use.
- **Example names in prose:** `name_of_image.iso`, `xxxxx.iso`, `image.iso`,
  `install-cd.iso`, `cdrom.iso`, `cd1.iso`, `cd2.iso`, `second_cdrom.img`,
  `netbsd.iso`, `netbsd-cd.iso`, `archive.tar[.gz]`, `newarchive.tar`,
  `rom.bin`, `disk.img.gz`.
- **Files inside a guest:** `ntoskrnl.exe`, `lance.sys`, `QV.SYS`,
  `PKJDRIVER.EXE`, `LOGINOUT.EXE`, `SYSLICENSE.EXE`, `SERVER_DDX_GX.EXE`,
  `BASE_IMAGE.EXE`, `update.exe`, and the OpenBSD/NetBSD install sets
  (`base*.tgz`, `comp*.tgz`, `x*.tgz`, …). These are part of their media.
- **gxemul's own build output:** `gxemul.exe`.

## Verifying

`SHA256SUMS` at the top of `$GXEMUL_ASSETS` is the source of truth. The
blocks above are a copy of the part that tests depend on. To regenerate it:

```sh
cd "$GXEMUL_ASSETS"
find roms media disks mame other $(ls -d nvram ref 2>/dev/null) -type f ! -path 'media/decstation/packed/*' \
     ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
```

To check a single guest dir:
`(cd media/decstation/decstation_netbsd-10.1 && sha256sum -c SHA256SUMS)`.
