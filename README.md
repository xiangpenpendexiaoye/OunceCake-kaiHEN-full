# OunceCake

**English** | [简体中文](README.zh-CN.md)

(`ozdumptool` if you're ***lame*** and ***boring***) 

Tool to dump unencrypted romFS and exeFS for Switch 2 games, updates and DLC.

Supports digital games, game cards, Switch 2 Editions, etc.
(For NSO titles, make sure the title has been opened recently before you attempt to mount it, otherwise the mount will fail.)

> [!WARNING]
> **This fork adds an experimental kaiHEN NRO (`kaihen/`). Use it cautiously and
> at your own risk.** It depends on kaiHEN, a homebrew enabler that its own authors
> describe as a work in progress with full system access that can brick a console.
> Read the [legal disclaimer](#legal-disclaimer) before using it.
>
> The cartridge base path is the one that was tested on hardware (one Switch 2,
> one game card). Updates, DLC and installed/digital titles are new in this fork:
> the discovery, mounting and licensing steps follow the parent tool, but they
> have not been verified on a console yet. Treat a first run as an experiment and
> read `dump.log` afterwards.

Download `ouncecake-card.nro` from this fork's
[releases](../../releases), or build it as described below.

## Legal disclaimer

This is not legal advice.

- This project is for **research, interoperability and personal archival of game
  cards you own**. Do not use it with games you do not own.
- **Never share, upload or sell dumps.** Dumped game files are copyrighted.
  Issues and requests involving pirated content will be closed.
- Making a backup, or using the homebrew environment it requires, may be illegal
  where you live even if you own the game, for example where the law prohibits
  circumventing technical protection measures (such as 17 U.S.C. § 1201 in the
  United States or national implementations of EU Directive 2001/29/EC). You alone
  are responsible for checking and following the law that applies to you.
- Modifying your console may void its warranty, break its terms of use, get it
  banned from online services, corrupt data or brick it. Back up your SD card.
- This repository and its releases contain no Nintendo code, keys, firmware or
  game data. The tool provides no keys and no decryption method; it reads what
  the console's own filesystem services return for the inserted card.
- Not affiliated with or endorsed by Nintendo. Nintendo Switch is a trademark of
  Nintendo.
- The software is provided **without any warranty**, as stated in the GPLv2
  (`LICENSE`, sections 11 and 12).

## Resources and credits

- This fork: **yetoo** (香喷喷的小野野, Gitee `yetoo123`): on-console layer
  dumping, the Chinese UI and the documentation.
- [OunceCake](https://github.com/misshexa66/OunceCake) by misshexa66: the original
  dumper, its game-card mount layout, and the FTP/RPC tool documented below.
- [OunceCake-kaiHEN](https://github.com/P529/OunceCake-kaiHEN) by P529: the kaiHEN
  version this fork is based on; `engine/` and the cartridge layout come from here.
- [kaiHEN](https://github.com/ouncebrew/kaihen) and its `libkaihen` protocol:
  the homebrew environment and loader-root handoff used for ExeFS.
- [ounce-devkit](https://github.com/ouncebrew/ounce-devkit),
  [libounce](https://github.com/ouncebrew/libounce) and
  [libnx](https://github.com/switchbrew/libnx): the Switch 2 toolchain and library.
- [devkitPro](https://devkitpro.org): devkitA64, newlib and the Switch portlibs.
- [libarchive](https://github.com/libarchive/libarchive): TAR writer.
- [ftpd](https://github.com/mtheall/ftpd), as ported in
  [OunceShell](https://github.com/kurumuz/ounceshell): the optional SD FTP recovery NRO.
- [CivSwitchFS-kaiHEN](https://github.com/s8n/CivSwitchFS-kaiHEN): the kaiHEN
  entry point used for testing (kaiHEN 20261117.1).
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere): code the original
  OunceCake borrows, hence the GPLv2.

License texts for everything linked into the NRO are listed in
[`kaihen/THIRD_PARTY_NOTICES.md`](kaihen/THIRD_PARTY_NOTICES.md).

## kaiHEN dumper (base, updates, DLC)

The separate `kaihen/` target is an on-demand Switch 2 NRO, not a resident plugin.
It reads **any installed application** — game card, internal memory or SD card —
and packs every content layer of that title into its own TAR set:

- **base**: the newest installed base version.
- **updates**: every installed update version.
- **DLC**: the newest version of each add-on title that belongs to the game.
- **DLC updates**: the newest patch of each add-on title.

Layers are never composed. The parent tool mounts an update on top of a base, and
a DLC patch on top of its DLC, by patching FS state (`engine/program.cjs`,
`engine/fs-context.cjs`, `engine/dlc.cjs`), so an FTP client sees one merged tree.
A dump wants the layers apart, and composing them needs a live process to patch,
so every `romfs.tar` / `exefs.tar` here is the raw partition of a single content.

**Observed limitation: the base can only be dumped from a non-self application,
and updates can only be dumped from the self application.** The two therefore
require two separate runs in different application contexts. To get a complete
set that packs into a nup, merge the `base/` and `updates/` from both runs into
one dump directory before running the converter. The base line in
`manifest.txt` must be `ok` and the base needs `exefs/main.npdm`, or NSP Box
cannot read the title ID.

```
sdmc:/switch/OunceCake/dumps/<application-id>[-NNN]/
  manifest.txt
  base/{romfs,exefs}.tar.partNNNNNN
  updates/<version>/{romfs,exefs}.tar.partNNNNNN
  dlc/<add-on-id>/<version>/{romfs,exefs}.tar.partNNNNNN
  dlc/<add-on-id>/<version>/{romfs,exefs}.tar.partNNNNNN  <- add-on patch, flattened here
```

The base has no version directory and add-on patches sit next to their add-on:
that is the `base/updates/dlc` convention of [NSP Box 4.0](https://github.com/smarkyie/NSP-Box),
whose `discover()` only sees layers with `exefs/` or `romfs/` **directly** inside
them. Add-ons and their patches use independent version counters, so a colliding
patch version is bumped by one in the directory name; the real version is kept
in `manifest.txt`.

A record that holds more than one Program or Data content — multi-program titles,
or a DLC that ships several data archives — can only put one of them at the layer
root, because NSP Box reads `exefs/` and `romfs/` there and nowhere else. Content
0 goes to the root and the rest to a numbered subdirectory such as
`base/1/romfs.tar.part000000`. `manifest.txt` records `ok`, `part` or `skip`,
the content version, and the NPDM id for program contents, e.g.
`ok   base v0 npdm 0100F2C0115B6000`.

Which content belongs at the root is settled on the PC side. The dumper cannot
ask for every content's program id before dumping, because opening all of them
before mounting any leaves the filesystem service holding a code mount, and the
first RomFS mount after that never returns. `tools/dump_to_nspbox.py` reads the
NPDM ids back out of the dumped ExeFS and promotes the content that matches the
title, so a layer whose root happens to be the separate patch program a Switch 2
Edition update carries (`0400...`) still comes out right.

### Packing a nup (NSP Box 4.0)

`romfs.tar.part*` is **not** a nup: a nup is a compressed archive from NSP Box /
[a55uka-nup](https://github.com/a55uka/nup), while these slices only exist to
get past FAT32's 4 GiB file and directory-entry limits. Join and extract them on
a PC first (the same as `cat romfs.tar.part* | tar -xf -`):

```sh
python3 tools/dump_to_nspbox.py "C:/Users/HIGHLEAVES/Desktop/temp/.../dumps/<application-id>"
```

The result goes to `<dump directory>-nspbox/`; pick it in NSP Box under
**NUP Tools → Folder → NUP**. The script also flattens dumps from older NROs
that used `base/<version>/` and `dlc/<id>/updates/<version>/`. Every version is
kept by default; pass `--latest-only` to keep only the newest one.

- The dump keeps every content of a record, so the script first picks the one
  whose NPDM program id belongs to the base's family and extracts it into the
  layer root. It then prints the base id and every update id — masked like NSP
  Box — and reports a layer it cannot pair.
- Content 0 always sits at the layer root and the rest are numbered from 1, so
  there is no `0/` directory. When the dump has no base (a base can only come
  from another application), the script cannot check the ids and trusts that
  layout instead of ranking contents by completeness; an update whose RomFS is
  missing is reported as ExeFS-only, which NSP Box accepts.
- NSP Box reads the title ID from `exefs/main.npdm`, so the base ExeFS must be
  complete. Failed layers are recorded as `skip` in `dump.log` and `manifest.txt`.
- Add-on base and patch versions both enter the nup as separate packages;
  `NUP → NSP` exports one DLC NSP per version, so install the one you need.
- `.nup` is experimental, and whether it mounts depends on the emulator. NSP Box
  recommends 12 GiB of emulator memory.

Building needs [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) 20261117
and devkitPro's `switch-libarchive` and `switch-zlib` packages (the latter
inflates the compressed name table on 21.0.0+). On-screen text is written as
`t("English", "中文")`. The NRO has no font engine, so Chinese lives in a 16x16
bitmap table that `tools/make_cjk_font.py` renders from Noto Sans CJK SC: by
default every GB2312 character plus the full kana blocks, which is 7461 glyphs
and about 250 KiB of the binary. That covers every Chinese string the UI can
grow into and most Japanese title names, at the cost of roughly 32 bytes per
glyph. Passing `--charset ui` builds the old minimal table instead (only the
characters the literals use, ~6 KiB); `--check` reports a stale table.
Build with `DEVKITPRO=/path/to/devkitpro make -C kaihen`, then copy
`kaihen/ouncecake-card.nro` to `sdmc:/switch/ouncecake-card.nro`.

### Screens and controls

The UI follows the console's system language: Simplified or Traditional Chinese
shows Chinese, everything else English. The English screens below
(click any image for the full-size version):

**1. Pick a title**

[![Title selection screen](docs/screenshots/en-1-title.png)](docs/screenshots/en-1-title.png)

The first screen lists every installed application: its name, the hex title id,
the version and the storage it lives on (internal memory, SD card or game card).
The name comes from the console's control data (NACP) in the system language;
when that name contains glyphs the built-in bitmap font cannot draw (traditional
characters or Japanese-only ideographs such as 伝, which fall outside GB2312),
the tool falls back to the English name, so a Chinese console will occasionally
show an English title. Kana and GB2312 hanzi are both covered. A title with no
control data simply leaves the name row empty. Tap `< Prev` / `Next >`, or use
the D-pad and A. The `About` button at the bottom right (or the Minus button)
opens the about screen.

**2. Pick what to dump**

[![Scope selection screen](docs/screenshots/en-2-scope.png)](docs/screenshots/en-2-scope.png)

Four toggleable rows: BASE, UPDATES, DLC and DLC UPDATES. The first three start
enabled and DLC updates start off, since most people want the base and its
updates first. A toggles the highlighted row, Plus begins, B goes back.

**3. While it runs**

[![Progress screen](docs/screenshots/en-3-copying.png)](docs/screenshots/en-3-copying.png)

The top strip names the current stage (which content, which layer, which
directory). The four cards show files packed, MiB packed, current and average
throughput, and elapsed time; below them are the current file and the files
packed recently. The bar indicates activity, not percentage: working out a total
would need an extra scan, which the tool does not do.

**4. Done**

[![Result screen](docs/screenshots/en-4-done.png)](docs/screenshots/en-4-done.png)

A green banner reading "All packed!" means success. The pink "Copy stopped" means
the run failed or B was pressed; whatever was already written stays. The output
directory is shown at the bottom, and B returns to hbmenu.

**5. About**

[![About screen](docs/screenshots/en-5-about.png)](docs/screenshots/en-5-about.png)

Reach it from the title screen with the `About` button or the Minus button. It
names the author, the original app, this fork, the runtime and the licence, and
credits the authors of OunceCake (misshexa66), OunceCake-kaiHEN (P529) and
kaiHEN (ouncebrew). B goes back.

**6. Guide**

Reach it from the title screen with the `Guide [Y]` button or the Y button. It
explains the step people miss: a dump is split TAR parts, not a NUP, and NSP Box
4.0 cannot read it as-is. Run `tools/dump_to_nspbox.py` on a PC first, then hand
the resulting `<dump>-nspbox` folder to NSP Box's "NUP tool > Folder > NUP". It
opens with the observed limitation — the base dumps only from a non-self
application and updates only from the self application, so dump them in two runs
and merge — then reminds you that the base needs `exefs/main.npdm` and that the
base line in `manifest.txt` must read `ok`, not `skip`. B goes back.

#### Buttons

| Input | Action |
|---|---|
| D-pad | Move between titles or toggle rows |
| A | Confirm a title, toggle a row |
| Plus | Start the dump |
| Minus | Open "About" on the title screen |
| Y | Open "Guide" on the title screen |
| B | Go back one screen, stop a dump |
| Touch | Every button and every row is tappable |

A layer that cannot be read is logged and skipped while the rest of the dump
continues, so one broken update never costs you the whole run.

### Title keys

Nothing is decrypted by this tool. The console still has to hand out the title
key for a content, exactly as when it launches a game, so the NRO asks ES to
prepare it (`source/oz_es.c`, the same request the parent tool sends from
`engine/program.cjs`) and retries the mount when FS reports
`NcaExternalKeyNotFound` (`0x7d802`) or `PermissionDenied` (`0x320002`).

Cartridge base content needs no ticket and always worked. Installed content
depends on ES accepting the request from homebrew: if it refuses, that layer is
logged as skipped and the rest of the dump continues. The parent tool's
"export rights context" workaround is deliberately not ported — it needs an
application identity plus account enumeration, which a homebrew process does not
have. If your digital copy will not mount, run the game once, then retry; if it
still fails, use the RPC tool for that title.

`ExeFS` needs kaiHEN 20261117b or newer (HEN protocol 7) because it uses the
loader-root handoff rather than an `fsp-ldr` service override. Older builds stop
before creating a dump.

The loader-root handoff is intermittent on some consoles: the same layer can be
rejected once and succeed on the next run. ExeFS mounts are therefore retried
up to 5 times, each time asking kaiHEN for a fresh root instead of reusing the
rejected session (and preparing the title key through ES again when needed).
`dump.log` records every `ExeFS attempt n/5`; a layer is only marked `skip`
after all five fail. If a layer keeps failing, check the kaiHEN version and
try the dump again.

RomFS mounts get the same treatment: up to 5 attempts, 200 ms apart, with the
filesystem storage handle closed before each retry, because a leaked handle is
what makes the next attempt of the same content fail in the first place. The
ExeFS is dumped **before** the RomFS: it is the half that identifies a layer, and
a patch program can be code-only, in which case `romfsMountFromStorage` can only
answer `IoError` (`0x1559`). Such an update is written as `part` — ExeFS only —
which NSP Box accepts, because packing an NSP merges the base RomFS into the
update. The base itself still needs a RomFS; without one that layer is `skip`.
`dump.log` records every `RomFS attempt n/5` and whether the storage or the
RomFS header was the step that failed, so a mount that never returns is visible
as a final attempt line with no result after it.

### Screen and log

The graphical touchscreen UI draws pastel panels, a cake illustration (also the
launcher icon in `kaihen/icon.jpg`), large touch buttons, total files, MiB
packed, recent and average throughput, elapsed time, and recent filenames. Buttons activate on release; dragging off cancels a tap,
and a held touch cannot carry an action across screens. Controller input remains
available. Each layer is one stage ("03/12 dlc/... romfs"), and the counters
accumulate over the whole run. Error notes stay on the result screen, with full
details in the SD log. The animated bar indicates activity, not percentage: no
extra scan is performed to calculate a total. Packing uses a page-aligned 1 MiB
read buffer and libarchive's fixed 1 MiB output buffer, so memory does not grow
with the dump.

After confirming a plan, run diagnostics are appended to
`sdmc:/switch/OunceCake/dump.log`. Each entry is flushed and synced; failures
include the operation, source being processed, actual output part, errno, source
offset, and archive-stream offset, plus the result name for FS/NCM/ES rejections
(`source/oz_error.c`). Buffered output errors may concern earlier data in the
same archive block, not exactly the current source offset. Only stage changes,
layer results and errors are logged, not every file. If the SD is full or
unwritable, logging may also fail; the error remains on screen.

If a layer fails or the dump is cancelled, its **partial output remains**; a
retry uses a fresh numbered directory and requires enough free space for another
whole dump. TAR avoids FAT32's per-directory entry limit as well as its 4 GiB
file limit. Every part is a consecutive slice of one archive, not independently
extractable. After copying all parts of one layer to a PC, run this inside that
layer's directory:

```sh
mkdir -p romfs exefs
cat romfs.tar.part* | tar -xf - -C romfs
cat exefs.tar.part* | tar -xf - -C exefs
```

Extract onto the PC's filesystem, **not back onto the FAT32 SD card**: the
original dense directories may not fit there. No extra joined archive is needed.
Empty directories, long paths, UTF-8 names, and files over 8 GiB use PAX TAR.
The mounted interface still limits full source paths to 0x301 bytes and names
to 255 bytes; unrepresentable paths stop that layer rather than being skipped.
Keep the dumped, unencrypted game files private.

`kaihen/tests/syntax.sh` type-checks these sources on a PC against the small
stand-ins in `kaihen/tests/mock` (libarchive is covered by
`kaihen/tests/archive_test.py`), which catches typos without a console.

## Standalone SD FTP recovery

Build the SDL-free, read-only FTP NRO with:

```sh
DEVKITPRO=/path/to/devkitpro make -C kaihen TARGET=ouncecake-ftpd BUILD=build-ftpd SOURCES=../ftpd APP_TITLE="OunceCake SD FTP"
```

Netload `kaihen/ouncecake-ftpd.nro`; the FTP server starts immediately on port
1337. Connect anonymously on your trusted LAN. `/` is the SD root, so the dump log
is `/switch/OunceCake/dump.log`. Uploads, deletion, rename, and directory mutation
are disabled. No internal filesystems are exposed. B stops FTP and returns to
hbmenu; running it does not require rebooting kaiHEN.

## Original OunceCake disclaimer

For the love of God, do NOT share any files you rip using this tool. It is to be used with ONLY your own games on your OWN system. This tool doesn't provide system keys or any method to decrypt files. The files are loaded normally by the system, then pulled over FTP.

## Usage (original RPC/FTP tool)

0. Take note of your Switch 2's local IP address. It can be found in the network settings.

1. Clone the repo: 
``` 
git clone https://github.com/misshexa66/OunceCake.git
```

2. Use kurumuz's fork of the [ns2jb exploit](https://gitlab.com/kurumuz/ns2jb) to get an RPC connection with the system. Use `node run.cjs --rpc`.

3. Run `node ouncecake.cjs <path-to-ns2jb-run>`. The output from ns2jb will tell you where this path is. (`Run folder: /home/hexa/projects/ns2jb2/runs/switch2-Icu7Jd`)

4. OunceCake will prompt you to pick a game. Pick one, then wait.

5. When OunceCake says `FTP up! ftp://<switch 2 ip>:2121`, use an FTP client to connect to your Switch 2's local IP address with port 2121. A username and password is not required. (Make sure your FTP client has its transfer mode set to Binary/Image/TYPE I.)

## Tar Mode

OunceCake now has support for showing game data as .tar files instead of raw folders, allowing for faster downloading. Add `--tar` to the launch args.

## Licensing

OunceCake is licensed under the terms of the GPLv2 (because it borrows a tiny bit of code from [Atmosphere](https://github.com/Atmosphere-NX/Atmosphere))

You can find a copy of the license in the LICENSE file.
