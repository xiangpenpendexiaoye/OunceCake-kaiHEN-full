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
Insert your game card and launch it through kaiHEN's hbmenu. Use Up/Down to
select a game, A to confirm, B to cancel. The files go to
`sdmc:/switch/OunceCake/dumps/<application-id>/{romfs,exefs}/`.
The ExeFS mount uses kaiHEN's loader-root handoff rather than requiring an
`fsp-ldr` service override.
This requires kaiHEN 20261117b or newer (HEN protocol 7); older builds
cannot open cartridge ExeFS and stop before creating a dump.

The pastel console dashboard shows total files, MiB copied, average throughput,
elapsed time, the last seen filename, and the four most recently completed files.
Its animated bar indicates activity, not percentage: no extra cartridge scan is
performed to calculate a total. Copying, output paths, and cancellation are unchanged.
Long filenames are shortened only on screen to fit the 80-column console.

Existing title directories are never overwritten. If a copy fails or is
cancelled, its **partial output remains**; move or remove it before trying
again. Files over FAT32's 4 GiB limit are split into numbered 2 GiB
`filename.part000000`, `filename.part000001`, ... files. After copying all
parts to a PC, join them in order with `cat filename.part* > filename`.
This version stops on paths the Switch SD filesystem cannot represent or on
RomFS entry names longer than libounce's 255-byte directory enumeration limit;
it leaves partial output instead of silently skipping files.
Keep the dumped, unencrypted game files private.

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
