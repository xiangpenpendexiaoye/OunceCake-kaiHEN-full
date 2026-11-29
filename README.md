# OunceCake

**中文说明（本 fork 新增）**

上游 OunceCake 是一套 **PC 端工具**：在电脑上跑 Node 脚本，通过 FTP/RPC 连接主机，把游戏内容挂载后合成一棵目录树再导出。本 fork 在它的基础上新增了一个 **在主机上直接运行的 NRO**（`kaihen/`），不依赖电脑，能读取**任意已安装应用**——卡带、机身内存、SD 卡上的数字版——并把该标题的每一层内容分别打包。

一句话区别：上游**合成**（把更新叠在本体上给你看一棵树），本 fork **分层**（本体、更新、DLC、DLC 补丁各自独立成套）。

### 与上游的能力对照

| 能力 | 上游 OunceCake（PC + FTP/RPC） | 本 fork 的 kaiHEN NRO |
|---|---|---|
| 运行位置 | PC 端 Node 进程，需连主机 | 主机内 NRO，全程离线 |
| 卡带本体 | 支持 | 支持（**唯一在真机验证过的路径**） |
| 更新（Update） | 与本体合成后导出 | 每个已安装版本各自一套 |
| DLC | 与本体合成后导出 | 每个追加标题各自一套 |
| DLC 补丁 | 合成 | 作为 `dlc/<id>/updates/` 独立导出 |
| 数字版 / 机身内存 | 支持 | 实验性，依赖 ES 放行标题密钥 |
| 输出形态 | 一棵合成树 | 分层 TAR，附 `manifest.txt` 记录每层 ok/skip |

为什么不做合成：把 update 叠到 base 上、把 DLC 补丁叠到 DLC 上，靠的是活进程里改 FS 内存状态（上游 `engine/program.cjs`、`engine/fs-context.cjs`、`engine/dlc.cjs`）。NRO 里没有那个被 attach 的游戏进程可打补丁，而导出工具本身也只需要每层的原始分区。所以这里每层单独挂载、单独打包，互不覆盖。

### 产物目录结构

```
sdmc:/switch/OunceCake/dumps/0100000000010000/   ← 应用 title id（重试自动加 -001）
├── manifest.txt                        每层 ok / skip 的结果，PC 端脚本可直接读
├── base/
│   └── 65536/                          ← 版本号（十进制）
│       ├── romfs.tar.part000000
│       └── exefs.tar.part000000
├── updates/
│   ├── 65536/
│   │   └── {romfs,exefs}.tar.partNNNNNN
│   └── 131072/                         ← 装了几个版本就有几个目录
└── dlc/
    └── 0100000000010001/               ← DLC 自己的 title id（本体 id + 序号）
        ├── 65536/
        │   └── {romfs,exefs}.tar.partNNNNNN
        └── updates/
            └── 65536/                  ← DLC 的补丁，和 DLC 本体分开
                └── {romfs,exefs}.tar.partNNNNNN
```

一个内容记录里若有多个 Program 或 Data 内容（多程序标题、带多份数据档案的 DLC），会自动加一层编号子目录，例如 `base/65536/0/romfs.tar.part000000`。

### 源码模块与上游的对应关系

| 本 fork 文件 | 职责 | 上游对应 |
|---|---|---|
| `kaihen/source/oz_ncm.c` | 跨 NAND / SD / 卡带枚举 base、update、DLC、DLC 补丁的记录与内容 | `engine/content.cjs` 的 `discover*` / `resolveContent` |
| `kaihen/source/oz_mount.c` | 挂 RomFS（fs type 1=Program、6=Data）与 ExeFS（经 kaiHEN loader root，任意 storage） | `engine/program.cjs`、原 `card.c`/`romfs.c`/`exefs.c` |
| `kaihen/source/oz_es.c` | 挂载失败时向 ES 申请标题密钥（content storage cmd 20 → ES cmd 503） | `engine/program.cjs` 的 `prepareInstalledLicense` |
| `kaihen/source/main.c` | 规划分层、逐层挂载打包、失败软跳过、写 manifest | `engine/dlc.cjs` + `fs-context.cjs` 的编排逻辑 |
| `kaihen/source/ui.c` | 标题屏（含来源 storage）、范围勾选屏、进度屏 | — |

### 使用

1. 把 `ouncecake-card.nro` 放到 `sdmc:/switch/`，从 kaiHEN 的 hbmenu 启动（**需 kaiHEN 20261117b 或更新**，ExeFS 依赖 HEN protocol 7 的 loader-root 交接）。
2. 第一屏选标题，会标注它来自卡带 / NAND / SD；第二屏勾选要导出的层（`BASE`、`UPDATES`、`DLC` 默认开，`DLC UPDATES` 默认关）。A 切换勾选，Plus 开始，B 返回。
3. 某一层读不出来只会记 `skip` 并继续，不会让整次导出白跑。结束后到 PC 上拼接分卷：`cat romfs.tar.part* | tar -xf - -C romfs`。

构建：`DEVKITPRO=/path/to/devkitpro make -C kaihen`（需 [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) 20261117 与 devkitPro 的 `switch-libarchive`）。

### 已知限制

- **只有卡带本体在真机跑通过。** 更新、DLC、数字版三条路径按上游逻辑移植，尚未在主机上验证，首次使用请当作实验并回看 `dump.log`。
- 数字版能否挂载取决于 ES 是否接受来自 homebrew 的密钥请求。若被拒（`0x1491` / `0x691` 一类），该层记 `skip`，其余层继续；上游那套「导出 rights context」的办法需要应用身份与账号枚举，homebrew 拿不到，故未移植。
- 分卷是同一个归档的连续切片，必须全部拷回 PC 后按顺序 `cat`，不能单独解压。

---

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

- [OunceCake](https://github.com/misshexa66/OunceCake) by misshexa66: the original
  dumper, its game-card mount layout, and the FTP/RPC tool documented below.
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

```
sdmc:/switch/OunceCake/dumps/<application-id>[-NNN]/
  manifest.txt
  base/<version>/{romfs,exefs}.tar.partNNNNNN
  updates/<version>/{romfs,exefs}.tar.partNNNNNN
  dlc/<add-on-id>/<version>/{romfs,exefs}.tar.partNNNNNN
  dlc/<add-on-id>/updates/<version>/{romfs,exefs}.tar.partNNNNNN
```

A record that holds more than one Program or Data content — multi-program titles,
or a DLC that ships several data archives — gets one numbered subdirectory per
content, for example `base/65536/0/romfs.tar.part000000`. `manifest.txt` records
`ok` or `skip` for every planned layer, so a PC-side script can tell what is
complete without unpacking anything.

Building needs [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) 20261117
and devkitPro's `switch-libarchive` package.
Build with `DEVKITPRO=/path/to/devkitpro make -C kaihen`, then copy
`kaihen/ouncecake-card.nro` to `sdmc:/switch/ouncecake-card.nro`.

Launch it through kaiHEN's hbmenu. The first screen lists every installed
application with the storage it lives on; tap Prev/Next, or use Up/Down and A.
The second screen picks what to dump: BASE, UPDATES, DLC and DLC UPDATES start
enabled except DLC updates. A toggles the highlighted row, Plus (or the Start
button) begins, B goes back. A layer that cannot be read is logged and skipped,
and the remaining layers still run, so one broken update never costs you the
whole dump.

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

### Screen and log

The graphical touchscreen UI draws pastel panels, a cake illustration, large
touch buttons, total files, MiB packed, recent and average throughput, elapsed time,
and recent filenames. Buttons activate on release; dragging off cancels a tap,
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
