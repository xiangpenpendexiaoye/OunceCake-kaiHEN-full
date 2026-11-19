# Third-party notices for `ouncecake-card.nro`

The NRO is built from this repository (GPL-2.0, see `../LICENSE`) and statically
links the libraries below. Their license texts are in `licenses/`.

| Component | Version | License | Source |
|---|---|---|---|
| libounce (libnx-compatible Switch 2 library) | ounce-devkit 20261117 | ISC (`licenses/libounce-ISC.txt`) | https://github.com/ouncebrew/libounce |
| libnx (base of libounce) | via libounce | ISC (`licenses/libnx-ISC.txt`) | https://github.com/switchbrew/libnx |
| mimalloc (libounce's allocator) | via libounce | MIT (`licenses/mimalloc-MIT.txt`) | https://github.com/microsoft/mimalloc |
| libarchive (TAR writer only) | 3.7.2 | BSD-2-Clause (`licenses/libarchive-BSD.txt`) | https://github.com/libarchive/libarchive |
| libkaihen protocol headers | 20261117.1 | ISC (SPDX header in `kaihen.h`) | https://github.com/ouncebrew/kaihen/tree/main/libkaihen |
| newlib C library | devkitA64 r30 | BSD-style; see `COPYING.NEWLIB` | https://sourceware.org/newlib/ |
| libgcc | GCC 16.1 | GPL-3.0 with GCC Runtime Library Exception | https://gcc.gnu.org/onlinedocs/libstdc++/manual/license.html |

The optional `ouncecake-ftpd.nro` recovery target (not part of the release) also
contains ftpd v2.3.1 (public domain/Unlicense, `../ftpd/LICENSE`) as modified by
[OunceShell](https://github.com/kurumuz/ounceshell).

The NRO has no icon or RomFS and contains no Nintendo code, keys, firmware or
game data.
