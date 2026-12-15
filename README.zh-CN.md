# OunceCake

**简体中文** | [English](README.md)

用于导出 Switch 2 游戏（本体、更新、DLC）未加密 romFS 与 exeFS 的工具。

支持数字版、卡带、Switch 2 Edition 等。（NSO 类标题请先用主机运行一次游戏再尝试挂载，否则挂载会失败。）

> **警告：本 fork 新增了一个实验性的 kaiHEN NRO（`kaihen/`），请谨慎使用、风险自负。**
>
> 它依赖 kaiHEN——一个由作者自己描述为「开发中、拥有完整系统权限、可能导致主机变砖」的 homebrew 环境。使用前请先读[法律免责声明](#法律免责声明)。
>
> 已在真机验证过卡带本体、更新、DLC，以及《塞尔达传说 旷野之息》Switch 2 Edition 的完整导出（v0.2.16）。数字版/已安装标题仍取决于 ES 是否放行标题密钥。第一次运行请当作实验，跑完回看 `dump.log`。

`ouncecake-card.nro` 可从本 fork 的 [releases](../../releases) 下载，或按下文自行构建。

## 与上游 OunceCake 的差别

上游是一套 **PC 端工具**：在电脑上跑 Node 脚本，通过 FTP/RPC 连接主机，把游戏内容挂载后合成一棵目录树再导出。本 fork 在它基础上新增了**在主机上直接运行的 NRO**（`kaihen/`），不依赖电脑，能读取**任意已安装应用**——卡带、机身内存、SD 卡上的数字版——并把该标题的每一层内容分别打包。

一句话：上游**合成**（把更新叠在本体上给你看一棵树），本 fork **分层**（本体、更新、DLC、DLC 补丁各自独立成套）。

| 能力 | 上游 OunceCake（PC + FTP/RPC） | 本 fork 的 kaiHEN NRO |
|---|---|---|
| 运行位置 | PC 端 Node 进程，需连主机 | 主机内 NRO，全程离线 |
| 卡带本体 | 支持 | 支持（**唯一在真机验证过的路径**） |
| 更新（Update） | 与本体合成后导出 | 每个已安装版本各自一套 |
| DLC | 与本体合成后导出 | 每个追加标题各自一套 |
| DLC 补丁 | 合成 | 作为 `dlc/<id>/<版本>/` 独立导出 |
| 数字版 / 机身内存 | 支持 | 实验性，依赖 ES 放行标题密钥 |
| 输出形态 | 一棵合成树 | NUP 单文件 / 每层一个 TAR / 解包文件夹，附 `manifest.txt` 记录每层 ok/skip |

为什么不做合成：把 update 叠到 base 上、把 DLC 补丁叠到 DLC 上，靠的是活进程里改 FS 内存状态（上游 `engine/program.cjs`、`engine/fs-context.cjs`、`engine/dlc.cjs`）。NRO 里没有那个被 attach 的游戏进程可打补丁，而导出工具本身也只需要每层的原始分区。所以这里每层单独挂载、单独打包，互不覆盖。

### 源码模块与上游的对应关系

| 本 fork 文件 | 职责 | 上游对应 |
|---|---|---|
| `kaihen/source/oz_ncm.c` | 跨 NAND / SD / 卡带枚举 base、update、DLC、DLC 补丁的记录与内容 | `engine/content.cjs` 的 `discover*` / `resolveContent` |
| `kaihen/source/oz_mount.c` | 挂 RomFS（fs type 1=Program、6=Data）与 ExeFS（经 kaiHEN loader root，任意 storage） | `engine/program.cjs`、原 `card.c`/`romfs.c`/`exefs.c` |
| `kaihen/source/oz_es.c` | 挂载失败时向 ES 申请标题密钥（content storage cmd 20 → ES cmd 503） | `engine/program.cjs` 的 `prepareInstalledLicense` |
| `kaihen/source/oz_nacp.c` | 读 NACP 控制数据取应用名（兼容 21.0.0+ 压缩表），并读 control NCA 里的 `control.nacp` 与全部 `icon_*.dat`，供 NUP meta 与图标预览使用 | 上级工具没有名字，新增 |
| `kaihen/source/oz_nup.c` | 写 NUP v1 容器：TOC、逐文件 SHA-256、每包 meta TLV、uuid | 上级工具没有 NUP 写出，新增 |
| `kaihen/source/oz_text.c` | 读系统语言，决定界面用中文还是英文 | 新增 |
| `kaihen/source/oz_font_cjk.c` | 16×16 中文点阵字库，GB2312 全集 + 完整假名，共 7461 字（`tools/make_cjk_font.py` 生成） | 新增 |
| `kaihen/source/main.c` | 规划分层、逐层挂载打包、失败软跳过、写 manifest | `engine/dlc.cjs` + `fs-context.cjs` 的编排逻辑 |
| `kaihen/source/ui.c` | 标题屏（含来源 storage）、范围勾选屏、进度屏、关于页、使用说明页 | — |
| `kaihen/icon.jpg` | 256×256 应用图标，由 `elf2nro --icon` 嵌入 NRO | 新增 |

## kaiHEN 导出器（本体 / 更新 / DLC）

`kaihen/` 是一个按需启动的 Switch 2 NRO，不是常驻插件。它读取**任意已安装应用**——卡带、机身内存或 SD 卡——并把该标题的每一层内容导出。可选三种格式：

| 格式 | 产物 |
|---|---|
| **NUP**（默认） | 一个 `<游戏名> [<ID>].nup`：game 包（kind 0）+ 每个 DLC 包（kind 2），带完整的 NACP / 图标 / 名字等 meta |
| **TAR** | 每层一个 `<层目录>/romfs.tar`、`exefs.tar`（不分卷） |
| **文件夹** | 每层解包成 `<层目录>/romfs/`、`exefs/` |

分层不变：

- **base**：已安装的最新本体版本。
- **updates**：每一个已安装的更新版本。
- **DLC**：属于该游戏的每个追加标题的最新版本。
- **DLC 更新**：每个追加标题的最新补丁。

各层从不合成。上级工具会把更新挂到本体之上、把 DLC 补丁挂到 DLC 之上（靠 `engine/program.cjs`、`engine/fs-context.cjs`、`engine/dlc.cjs` 改 FS 状态），让 FTP 客户端看到一棵合并树。导出恰恰需要各层分开，而合成需要活进程来打补丁，所以这里的每个 `romfs.tar` / `exefs.tar` 都是单个内容的原始分区。

**实测限制：base 只能由非本应用导出，update 只能由本应用导出。** 两者需要在不同的应用上下文下分两次导出；要得到一套能打成 nup 的完整数据，请把两次导出的 `base/` 与 `updates/` 合并到同一个 dump 目录后再运行转换脚本。`manifest.txt` 里本体那行必须是 `ok`、且本体要有 `exefs/main.npdm`，否则 NSP Box 读不到标题 ID。

```
sdmc:/switch/OunceCake/dumps/<应用 id>[-NNN]/
  manifest.txt
  <游戏名> [<ID>].nup                                 <- NUP 格式
  # 或者 TAR / 文件夹格式：
  base/{romfs,exefs}.tar   (或 base/romfs/、base/exefs/)
  updates/<版本>/{romfs,exefs}.tar
  dlc/<追加内容 id>/<版本>/{romfs,exefs}.tar
  dlc/<追加内容 id>/<版本>/{romfs,exefs}.tar  <- DLC 补丁也平铺在这里
```

本体不写版本目录，DLC 补丁与 DLC 本体同级——这正是 [NSP Box 4.0](https://github.com/smarkyie/NSP-Box) 的 `base/updates/dlc` 约定（它的 `discover()` 只认目录下**直接**含 `exefs/` 或 `romfs/` 的层）。补丁与 DLC 本体的版本号是两套独立计数，撞号时目录版本会顺延一位，真实版本记在 `manifest.txt`。

一个内容记录里若含多个 Program 或 Data 内容——多程序标题，或带多份数据档案的 DLC——只有其中一个能放在层根目录，因为 NSP Box 只读那里的 `exefs/` 与 `romfs/`。content 0 写层根，其余放在编号子目录，例如 `base/1/romfs.tar`。`manifest.txt` 每层记录 `ok`、`part` 或 `skip`、内容版本，程序内容还带 NPDM ID，例如 `ok   base v0 npdm 0100F2C0115B6000`。

到底哪个内容该放根目录，由 PC 端决定：导出时不能先把所有内容的程序 ID 都查一遍——挨个打开它们会给文件系统服务留下一份 code 挂载，随后第一个 RomFS 挂载就再也不返回。`tools/dump_to_nspbox.py` 会从导出的 ExeFS 里重新读出 NPDM ID，把属于本标题的内容提上去；所以即使层根目录恰好是 Switch 2 Edition 附带的独立补丁程序（`0400...`），结果依然正确。

### NUP 格式

选完导出范围后是「导出格式」页，三选一（默认 NUP）：

- **NUP** —— 直接写出 SeedSwap / NSP Box 可读的 NUP v1 容器，不必再过 PC。
  - 文件名 `<游戏名> [<ID>].nup`（`:<>\"/\\|?*` 换成 `_`）。**有 Switch 2 升级包时 ID 用 04 开头的二代包 ID**，例如 `The Legend of Zelda_ Breath of the Wild [04007EF00011E001].nup`。
  - 包列表：一个 game 包（kind 0）＋每个 DLC 一个包（kind 2）。二代游戏的 game 包就是那个 04 程序：ExeFS 用 Switch 2 程序，RomFS 用 Switch 1 的合并树（与任天堂自家二代 nup 相同的「拍平」布局）。
  - 每个 game 包的 meta 写全：`0x0002` NACP（0x4000 全文）、`0x0003` 默认图标、`0x0004` 显示版本、`0x0005` 标题名、`0x0006` 发行商、`0x0007` build id、`0x0008` 来源、`0x0009` 各语言标题、`0x000A` 各语言图标（control NCA 里的全部 `icon_*.dat`）。
  - DLC 包：如果该 add-on 有补丁（DataPatch，id | `0x800`），用它的**合并视图**（fs 202 的 add-on + 补丁），这样补丁里的新文件和 `System/AoCUpgradeVersion.txt` 都在。
- **TAR** —— 每层一个不分卷的 `romfs.tar` / `exefs.tar`。
- **文件夹** —— 每层直接解包成目录。

选完格式后还有一页「导出 ID 清单」，列出这次会用的最终 ID（BASE / DLC + 版本号），A 或 Plus 确认才开始写。

- 导出会保留一个记录里的全部内容，所以脚本先选出 NPDM 程序 ID 属于本体家族的那个，解包到层根目录；随后打印本体与每个 update 的程序 ID（按 NSP Box 的规则掩码），无法配对时明确报告。
- content 0 永远在层根目录，其余从 1 开始编号，所以不会出现 `0/` 目录。若这次 dump 里没有 base（base 只能由非本应用导出），脚本无法比对 ID，此时按这个布局信任层根，而不是挑「看起来更完整」的内容；缺 RomFS 的 update 会提示为 ExeFS-only，NSP Box 可以直接接受。
- NSP Box 从 `exefs/main.npdm` 读标题 ID，本体 ExeFS 必须完整；挂载失败的层会在 `dump.log` 和 `manifest.txt` 里记 `skip`。
- DLC 本体和补丁会以同 ID 的两个版本进入 NUP，`NUP → NSP` 时导出两个 DLC NSP，按版本选装。
- `.nup` 属于实验性格式，能否挂载取决于模拟器；NSP Box 建议模拟器内存设为 12 GiB。

构建需要 [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) 20261117，以及 devkitPro 的 `switch-libarchive`、`switch-zlib`（解开 21.0.0+ 的 NACP 名字表）与 `switch-libjpeg-turbo`（标题屏图标预览）包。用 `DEVKITPRO=/path/to/devkitpro make -C kaihen` 构建，然后把 `kaihen/ouncecake-card.nro` 复制到 `sdmc:/switch/ouncecake-card.nro`。

界面文案写成 `t("English", "中文")`。NRO 里没有字体引擎，中文靠一张 16×16 点阵表，由 `tools/make_cjk_font.py` 用 Noto Sans CJK SC 渲染生成：默认收录 GB2312 全部字符（6763 汉字 + 符号与假名）加上完整的平假名、片假名区，共 7461 字，约占二进制 250 KiB。这样界面以后加多少中文都不缺字，多数日文游戏名也能原样显示；代价是每个字约 32 字节。想回到精简版就传 `--charset ui`（只收界面实际用字，约 6 KiB）。`python3 tools/make_cjk_font.py --check` 可检查已提交的字库是否过期。

### 界面与操作

界面语言跟随主机系统语言：系统是简体或繁体中文就显示中文，其余显示英文。中文界面如下（点击图片可看原图）。

**① 选择标题**

[![选择要导出的标题](docs/screenshots/zh-1-title.png)](docs/screenshots/zh-1-title.png)

第一屏每屏一个应用：左边是应用名、十六进制 title id、版本与所在位置（机身内存 / SD 卡 / 游戏卡），右边是它的**图标预览**（240×240，取自 control NCA 的 `icon_*.dat`）。名字来自主机的控制数据（NACP），优先取系统语言那一份；假名和 GB2312 汉字都能画，只有当名字里出现字库外的字（例如繁体字或「伝」「駅」这类日文独有汉字）时，才会自动改用英文名，所以中文系统上偶尔会看到英文名。名字取不到时会直接读该标题 control NCA 里的 `control.nacp`（主机对卡带标题的 ns 查询会回 0x5010）。点 `< 上一页` / `下一页 >` 翻页，或用方向键加 A 确认。右下角的 `关于` 按钮（或手柄的 Minus 键）打开关于页。

**② 选择导出范围**

[![勾选要导出的层](docs/screenshots/zh-2-scope.png)](docs/screenshots/zh-2-scope.png)

四行可勾选项：本体、更新、DLC、DLC 更新。前三项默认勾选，DLC 更新默认关闭（多数人先把本体和更新导出来）。A 切换勾选，Plus 开始，B 返回。

**③ 选择导出格式**

NUP / TAR / 文件夹 三行，默认 NUP。上/下移动，A 选定，Plus 直接开始，B 返回。

**④ 导出 ID 清单**

写任何文件之前，先把这次会用的最终 ID 列出来（BASE / DLC + 版本号），例如 `BASE  04007ef00011e001   v1114112`、`DLC   01007ef00011f003   v0`。二代游戏这里看到的就是 04 开头的 ID。A / Plus 开始，B 返回。

**⑤ 导出中**

[![导出进度](docs/screenshots/zh-3-copying.png)](docs/screenshots/zh-3-copying.png)

顶部是当前阶段（第几个内容、哪一层、哪个目录），中间四张卡片是已打包文件数、已打包 MiB、实时与平均速度、已用时间，下面依次是当前文件、最近打包的文件列表。进度条只表示"正在工作"，不是百分比——算总量需要额外扫描，工具不做。

**⑥ 完成**

[![导出完成](docs/screenshots/zh-4-done.png)](docs/screenshots/zh-4-done.png)

绿色横幅「全部打包完成！」即成功；粉色「导出已停止」表示中途失败或主动按了 B，已写出的文件会保留。底部显示输出目录，按 B 返回 hbmenu。

**⑦ 关于**

[![关于与致谢](docs/screenshots/zh-5-about.png)](docs/screenshots/zh-5-about.png)

从标题屏点 `关于` 或按 Minus 进入，列出作者、原始应用、本 fork、运行时环境与许可，并致谢上游 `OunceCake`（misshexa66）、`OunceCake-kaiHEN`（P529）和 `kaiHEN`（ouncebrew）的作者。按 B 返回。

**⑧ 使用说明**

从标题屏点 `说明 [Y]` 或按 Y 进入。页面说明三种导出格式（NUP / TAR / 文件夹）、导出前会先列 ID 清单、NUP 的 meta 会写全 NACP 与图标，以及 TAR/文件夹产物可以交给 `tools/dump_to_nspbox.py` 转成 NSP Box 能读的布局。按 B 返回。

#### 按键

| 按键 | 作用 |
|---|---|
| 方向键 | 在标题 / 勾选项之间移动 |
| A | 确认标题、切换勾选 |
| Plus | 开始导出 |
| Minus | 在标题屏打开「关于」 |
| Y | 在标题屏打开「使用说明」 |
| B | 返回上一屏、中止导出 |
| 触摸 | 屏幕上所有按钮和整行勾选项都可直接点 |

某一层读不出来只会记 `skip` 并继续，其余层照常导出，所以一个坏掉的更新不会让你整次白跑。

### 标题密钥

本工具不做任何解密。主机仍需像启动游戏那样交出该内容的标题密钥，因此 NRO 会请 ES 预先准备（`source/oz_es.c`，与上级工具从 `engine/program.cjs` 发出的请求相同），并在 FS 报告 `NcaExternalKeyNotFound`（`0x7d802`）或 `PermissionDenied`（`0x320002`）时重试挂载。

卡带本体内容不需要票据，一直可用。已安装内容取决于 ES 是否接受来自 homebrew 的请求：若被拒绝，该层记为跳过，其余导出继续。上级工具的「导出 rights context」变通办法刻意没有移植——它需要应用身份加账号枚举，homebrew 进程没有这些。数字版挂不上时，先运行一次游戏再重试；仍失败就用 RPC 工具处理该标题。

`ExeFS` 需要 kaiHEN 20261117b 或更新版本（HEN protocol 7），因为它走 loader-root 交接而不是覆盖 `fsp-ldr` 服务。更旧的版本会在创建导出目录前停止。

loader-root 交接在部分主机上是**间歇性**失败的：同一层可能第一次被拒、下一次就成功。因此 ExeFS 挂载失败时会自动重试，最多 5 次，每次都向 kaiHEN 重新申请 loader root（不复用被拒的会话），并按需要再请 ES 准备标题密钥。`dump.log` 会记录每次 `ExeFS attempt n/5` 的结果；只有 5 次全失败才把该层记为 `skip`。若某层持续失败，先确认 kaiHEN 版本，必要时重新导出一次。

RomFS 挂载同样会重试：最多 5 次、间隔 200 ms，每次重试前先关掉 FS storage 句柄——句柄泄漏本身就会让同一内容的下一次尝试继续失败。**ExeFS 先导、RomFS 后导**：ExeFS 才是能标识这一层的那一半，而补丁程序可能只有代码、没有 RomFS，此时 `romfsMountFromStorage` 只能返回 `IoError`（`0x1559`）。这种 update 会记成 `part`（仅 ExeFS），NSP Box 可以接受——打包 NSP 时会把本体的 RomFS 合并进更新。本体仍然必须有 RomFS，缺了就把该层记 `skip`。`dump.log` 会记录每次 `RomFS attempt n/5`，并区分是“打不开 storage”还是“读不到 RomFS 头”；如果某次挂载再也不返回，日志会停在这次尝试那一行。

### 界面与日志

图形化触摸界面上有柔和色块、蛋糕插画、大号触摸按钮、文件总数、已打包 MiB、近期与平均吞吐、已用时间和近期文件名。按钮在抬手时生效；按住并拖出按钮区域会取消这次点击，且按住不放的触摸不会跨屏触发动作。手柄输入同样可用。每一层是一个阶段（如 `03/12 dlc/... romfs`），计数器在整次运行中累计。错误提示留在结果屏上，完整细节写进 SD 卡日志。进度条表示「有活动」而非百分比：不会为了算总量而额外扫描。打包使用页对齐的 1 MiB 读缓冲与 libarchive 固定的 1 MiB 输出缓冲，内存占用不随导出规模增长。

确认计划后，运行诊断会追加到 `sdmc:/switch/OunceCake/dump.log`。每条都 flush 并 sync；失败记录包含操作、正在处理的源、实际输出文件、errno、源偏移与归档流偏移，以及 FS/NCM/ES 拒绝时的结果名（`source/oz_error.c`）。缓冲输出的错误可能对应同一归档块里更早的数据，不一定正好是当前源偏移。只记录阶段变化、层结果和错误，不记录每个文件。若 SD 卡已满或不可写，日志也可能写失败；错误仍会留在屏幕上。

某层失败或导出被取消时，其**部分产物会保留**；重试会使用新的编号目录，并需要足够的剩余空间再放一整份导出。TAR 不再分卷：每层就是一个 `romfs.tar` / `exefs.tar`（SD 卡需为 exFAT）。把某一层的 tar 拷到 PC 后解压：

```sh
mkdir -p romfs exefs
tar -xf romfs.tar -C romfs
tar -xf exefs.tar -C exefs
```

请解压到 PC 的文件系统上，**不要解回 FAT32 的 SD 卡**：原始的密集目录可能放不下。不需要额外合并成一个归档。空目录、长路径、UTF-8 文件名和超过 8 GiB 的文件使用 PAX TAR。挂载接口仍限制完整源路径为 0x301 字节、文件名为 255 字节；无法表示的路径会中止该层而不是跳过。请对导出的未加密游戏文件保密。

`kaihen/tests/syntax.sh` 可在 PC 上用 `kaihen/tests/mock` 里的少量替身对这些源码做类型检查（libarchive 由 `kaihen/tests/archive_test.py` 覆盖），不需要主机就能抓到拼写错误。

## 独立的 SD FTP 恢复 NRO

用下面的命令构建无 SDL、只读的 FTP NRO：

```sh
DEVKITPRO=/path/to/devkitpro make -C kaihen TARGET=ouncecake-ftpd BUILD=build-ftpd SOURCES=../ftpd APP_TITLE="OunceCake SD FTP"
```

用 netload 加载 `kaihen/ouncecake-ftpd.nro`；FTP 服务立刻在 1337 端口启动。在可信局域网内匿名连接。`/` 就是 SD 根目录，因此导出日志是 `/switch/OunceCake/dump.log`。上传、删除、重命名和目录修改均已禁用。不暴露任何内部文件系统。B 停止 FTP 并回到 hbmenu；运行它不需要重启 kaiHEN。

## 上游 OunceCake 的免责声明

请千万不要分享你用这个工具导出的任何文件。它只应用于你自己的主机上属于你自己的游戏。本工具不提供系统密钥或任何解密方法。文件由系统正常加载，然后通过 FTP 取出。

## 用法（上游的 RPC/FTP 工具）

0. 记下 Switch 2 的局域网 IP，可在网络设置里找到。

1. 克隆仓库：

```
git clone https://github.com/misshexa66/OunceCake.git
```

2. 用 kurumuz 的 [ns2jb 漏洞](https://gitlab.com/kurumuz/ns2jb) fork 与系统建立 RPC 连接：`node run.cjs --rpc`。

3. 运行 `node ouncecake.cjs <ns2jb-run 路径>`。ns2jb 的输出会告诉你这个路径在哪（`Run folder: /home/hexa/projects/ns2jb2/runs/switch2-Icu7Jd`）。

4. OunceCake 会提示你选择一个游戏。选好后等待。

5. 当 OunceCake 显示 `FTP up! ftp://<switch 2 ip>:2121` 时，用 FTP 客户端连接 Switch 2 的局域网 IP 的 2121 端口。无需用户名密码。（请把 FTP 客户端的传输模式设为 Binary/Image/TYPE I。）

## Tar 模式

OunceCake 现在支持把游戏数据以 `.tar` 文件而不是原始文件夹的形式展示，下载更快。在启动参数里加 `--tar`。

## 许可

OunceCake 以 GPLv2 条款授权（因为它借用了 [Atmosphere](https://github.com/Atmosphere-NX/Atmosphere) 的一小部分代码）。

许可证副本见 `LICENSE` 文件。

## 法律免责声明

以下不构成法律意见。

- 本项目用于**研究、互操作，以及对自己拥有的卡带做个人备份**。请勿用于你并不拥有的游戏。
- **绝不要分享、上传或出售导出文件。** 导出的游戏文件受版权保护。涉及盗版内容的 issue 与请求会被关闭。
- 即使你拥有该游戏，制作备份或使用它所要求的 homebrew 环境，在你所在地区也可能违法——例如法律禁止规避技术保护措施的地方（如美国 17 U.S.C. § 1201，或欧盟 2001/29/EC 指令的各成员国实施法）。核实并遵守适用于你的法律，责任完全在你。
- 修改主机可能导致保修失效、违反使用条款、被在线服务封禁、数据损坏甚至变砖。请备份 SD 卡。
- 本仓库及其 release 不含任何任天堂代码、密钥、固件或游戏数据。本工具不提供密钥，也不提供解密方法；它读取的是主机自身文件系统服务对插入卡带返回的内容。
- 与任天堂无关联，也未获其认可。Nintendo Switch 是任天堂的商标。
- 本软件**不提供任何担保**，如 GPLv2（`LICENSE` 第 11、12 节）所述。

## 资源与致谢

- 本 fork 的作者：**香喷喷的小野野**（`yetoo` / Gitee `yetoo123`）：在机内分层导出、中文界面与文档。
- [OunceCake](https://github.com/misshexa66/OunceCake)（misshexa66）：原始导出器、它的卡带挂载布局，以及下文记录的 FTP/RPC 工具。
- [OunceCake-kaiHEN](https://github.com/P529/OunceCake-kaiHEN)（P529）：本 fork 直接基于的 kaiHEN 版本，`engine/` 与卡带导出逻辑来自这里。
- [kaiHEN](https://github.com/ouncebrew/kaihen) 及其 `libkaihen` 协议：homebrew 环境，以及 ExeFS 使用的 loader-root 交接。
- [ounce-devkit](https://github.com/ouncebrew/ounce-devkit)、[libounce](https://github.com/ouncebrew/libounce) 与 [libnx](https://github.com/switchbrew/libnx)：Switch 2 工具链与库。
- [devkitPro](https://devkitpro.org)：devkitA64、newlib 与 Switch 的 portlibs。
- [libarchive](https://github.com/libarchive/libarchive)：TAR 写入。
- [ftpd](https://github.com/mtheall/ftpd)，以及 [OunceShell](https://github.com/kurumuz/ounceshell) 中的移植：可选的 SD FTP 恢复 NRO。
- [CivSwitchFS-kaiHEN](https://github.com/s8n/CivSwitchFS-kaiHEN)：测试时使用的 kaiHEN 入口（kaiHEN 20261117.1）。
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)：原始 OunceCake 借用的代码，因此采用 GPLv2。

链接进 NRO 的所有组件的许可证文本见 [`kaihen/THIRD_PARTY_NOTICES.md`](kaihen/THIRD_PARTY_NOTICES.md)。
