# OunceCake

(`ozdumptool` if you're ***lame*** and ***boring***) 

Tool to dump unencrypted romFS and exeFS for Switch 2 games, updates and DLC.

Supports digital games, game cards, Switch 2 Editions, etc.
(For NSO titles, make sure the title has been opened recently before you attempt to mount it, otherwise the mount will fail.)

## kaiHEN game-card dumper

The separate `kaihen/` target is an on-demand Switch 2 NRO, not a resident plugin.
It reads **only the inserted cartridge's base** decrypted RomFS and ExeFS; unlike
the original RPC tool, it does not extract installed updates, DLC, raw cartridge
images, tickets or keys, and it does not start an FTP server.

Build with `DEVKITPRO=/path/to/devkitpro make -C kaihen`, then copy
`kaihen/ouncecake-card.nro` to `sdmc:/switch/ouncecake-card.nro`.
Insert your game card and launch it through kaiHEN's hbmenu. Tap Prev/Next and
Start Dump on the touchscreen, or use Up/Down and A. Cancel/Back also works with B.
Output is streamed into uncompressed TAR archives under
`sdmc:/switch/OunceCake/dumps/<application-id>/`:
`romfs.tar.part000000`, `romfs.tar.part000001`, ... and
`exefs.tar.part000000`, ... . Each part is at most 2 GiB, even on exFAT.
If that title directory already exists, a new `-001`, `-002`, ... directory is
created instead. Existing files and partial dumps are never modified or resumed.
The ExeFS mount uses kaiHEN's loader-root handoff rather than requiring an
`fsp-ldr` service override.
This requires kaiHEN 20261117b or newer (HEN protocol 7); older builds
cannot open cartridge ExeFS and stop before creating a dump.

The graphical touchscreen UI draws pastel panels, a cake illustration, large
touch buttons, total files, MiB packed, recent and average throughput, elapsed time,
and recent filenames. Buttons activate on release; dragging off cancels a tap,
and a held touch cannot carry an action across screens. Controller input remains
available. Error notes stay on the result screen, with full details in the SD log.
The animated bar indicates activity, not percentage: no extra cartridge scan is
performed to calculate a total. Packing uses a page-aligned 1 MiB read buffer and
libarchive's fixed 1 MiB output buffer to combine small files into sequential SD
writes, without concurrent transfers or compression. Memory does not grow with
the dump. Counters measure file payload accepted by the archive writer; up to
1 MiB may still be buffered until the writer flushes. Long filenames are shortened
only on screen; TAR paths and filenames are preserved.

After confirming a game, run diagnostics are appended to
`sdmc:/switch/OunceCake/dump.log`. Each entry is flushed and synced; failures
include the operation, source being processed, actual output part, errno, source
offset, and archive-stream offset. Buffered output errors may concern earlier
data in the same archive block, not exactly the current source offset.
Only stage changes and errors are logged, not every file. If the SD is full or
unwritable, logging may also fail; the error remains on screen. Initialization
errors before selecting a game are screen-only.

If a copy fails or is cancelled, its **partial output remains**; a retry uses a
fresh numbered directory and requires enough free space for another whole dump.
TAR avoids FAT32's per-directory entry limit as well as its 4 GiB file limit.
Every part is a consecutive slice of one archive, not independently extractable.
After copying **all** parts to a PC, run this inside the dump directory:

```sh
mkdir -p romfs exefs
cat romfs.tar.part* | tar -xf - -C romfs
cat exefs.tar.part* | tar -xf - -C exefs
```

Extract onto the PC's filesystem, **not back onto the FAT32 SD card**: the
original dense directories may not fit there. No extra joined archive is needed.
Empty directories, long paths, UTF-8 names, and files over 8 GiB use PAX TAR.
The cartridge interface still limits full source paths to 0x301 bytes and names
to 255 bytes; unrepresentable paths stop the dump rather than being skipped.
Keep the dumped, unencrypted game files private.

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

## Disclaimer

For the love of God, do NOT share any files you rip using this tool. It is to be used with ONLY your own games on your OWN system. This tool doesn't provide system keys or any method to decrypt files. The files are loaded normally by the system, then pulled over FTP.

## Usage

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
