#!/usr/bin/env python3
"""Unpack a kaiHEN layer dump into a folder NSP Box 4.0 can pack as NUP.

New dumps already use the NSP Box layout, so this script only has to join the
TAR slices back together (a FAT32 SD card cannot hold a whole romfs.tar):

    <app id>[-NNN]/
      manifest.txt
      base/{romfs,exefs}.tar.partNNNNNN
      updates/<version>/{romfs,exefs}.tar.partNNNNNN
      dlc/<dlc id>/<version>/{romfs,exefs}.tar.partNNNNNN
      dlc/<dlc id>/<version>/{romfs,exefs}.tar.partNNNNNN   (an add-on patch,
                                                            flattened at dump time)

Dumps made by older NROs put the base under ``base/<version>/`` and add-on
patches under ``dlc/<id>/updates/<version>/``. NSP Box silently skips both
(its ``discover`` in ``src/nup_tools.py`` only looks for ``exefs``/``romfs``
directly inside a layer folder), so this script flattens them for you.

A layer can also hold several contents. The dumper writes the first one in the
layer root and the rest in numbered sub-directories; if the first content was
skipped, this script picks the numbered sub-directory that actually has slices.

Nothing is decrypted or repacked: the TAR slices are concatenated in order and
extracted, which is the same thing ``cat romfs.tar.part* | tar -xf -`` does.
"""

from __future__ import annotations

import argparse
import io
import os
import re
import shutil
import sys
import tarfile
from pathlib import Path

PART_RE = re.compile(r"^(romfs|exefs)\.tar\.part\d+$")
VERSION_RE = re.compile(r"^\d+$")
HEX16_RE = re.compile(r"^[0-9A-Fa-f]{16}$")

# Characters Windows refuses in a file name. A romfs that uses them cannot be
# extracted to NTFS/exFAT without renaming, and renaming would break the game's
# own paths, so it is reported instead of silently rewritten.
BAD_CHARS = set('<>:"|?*')
RESERVED = {
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
}


class PartsReader(io.RawIOBase):
    """Read a TAR split across ``.partNNNNNN`` slices as one stream."""

    def __init__(self, paths: list[Path], label: str):
        self._paths = paths
        self._label = label
        self._index = 0
        self._handle = None

    def readable(self) -> bool:  # pragma: no cover - io protocol
        return True

    def _open_next(self) -> bool:
        while self._index < len(self._paths):
            path = self._paths[self._index]
            self._index += 1
            try:
                self._handle = open(path, "rb")
            except OSError as exc:
                raise SystemExit(f"{self._label}: cannot open {path.name}: {exc}") from exc
            return True
        return False

    def readinto(self, buffer) -> int:
        if self._handle is None and not self._open_next():
            return 0
        while True:
            count = self._handle.readinto(buffer)
            if count:
                return count
            self._handle.close()
            self._handle = None
            if not self._open_next():
                return 0


def part_files(directory: Path, stem: str) -> list[Path]:
    """Ordered ``.partNNNNNN`` slices for one layer member, if it exists."""
    found = []
    for entry in directory.iterdir():
        match = PART_RE.match(entry.name)
        if match and entry.is_file() and match.group(1) == stem:
            found.append(entry)
    found.sort(key=lambda p: p.name)
    return found


def safe_relative(name: str) -> tuple[str | None, str | None]:
    """Return (relative posix path, problem). ``problem`` is a reason to skip."""
    cleaned = name.replace("\\", "/")
    if cleaned.startswith("/") or re.match(r"^[A-Za-z]:", cleaned):
        return None, f"absolute path {name!r}"
    pieces = [p for p in cleaned.split("/") if p not in ("", ".")]
    if any(p == ".." for p in pieces):
        return None, f"path escapes the archive {name!r}"
    bad = []
    for index, piece in enumerate(pieces):
        if any(ch in BAD_CHARS for ch in piece):
            bad.append(f"invalid character in {name!r}")
            break
        if piece != piece.rstrip(" ."):
            bad.append(f"trailing dot/space in {name!r}")
            break
        stem = piece.split(".")[0].upper()
        if stem in RESERVED and (index < len(pieces) - 1 or "." in piece):
            bad.append(f"reserved name {name!r}")
            break
    if bad:
        return None, bad[0]
    return "/".join(pieces), None


class Extractor:
    """Extract TAR slices into a target tree, counting what it wrote."""

    def __init__(self, allow_rename: bool):
        self.allow_rename = allow_rename
        self.files = 0
        self.directories = 0
        self.bytes = 0
        self.skipped: list[str] = []
        self.renamed: list[str] = []

    def extract(self, parts: list[Path], destination: Path, label: str) -> None:
        reader = io.BufferedReader(PartsReader(parts, label), buffer_size=1 << 20)
        destination.mkdir(parents=True, exist_ok=True)
        try:
            archive = tarfile.open(fileobj=reader, mode="r|")
        except tarfile.TarError as exc:
            raise SystemExit(f"{label}: cannot read the TAR slices: {exc}") from exc
        with archive:
            for member in archive:
                if member.isdir():
                    relative, problem = safe_relative(member.name)
                    if problem:
                        self.skipped.append(f"{label}: {problem}")
                        continue
                    if relative:
                        (destination / relative).mkdir(parents=True, exist_ok=True)
                        self.directories += 1
                    continue
                if not member.isfile():
                    self.skipped.append(f"{label}: not a regular file {member.name!r}")
                    continue
                relative, problem = safe_relative(member.name)
                if problem:
                    if not self.allow_rename:
                        raise SystemExit(
                            f"{label}: cannot extract {problem} on Windows.\n"
                            "  Re-run with --rename-unsafe to substitute '_' (the game may "
                            "then fail to find the file), or extract on Linux instead."
                        )
                    relative = re.sub(r'[<>:"|?*]', "_", member.name.replace("\\", "/")).lstrip("/")
                    self.renamed.append(f"{label}: {member.name!r} -> {relative!r}")
                target = destination / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                source = archive.extractfile(member)
                if source is None:
                    self.skipped.append(f"{label}: unreadable member {member.name!r}")
                    continue
                with source, open(target, "wb") as sink:
                    copied = shutil.copyfileobj(source, sink, length=1 << 20)
                    self.bytes += target.stat().st_size
                    self.files += 1


def numeric_dirs(directory: Path) -> list[tuple[int, Path]]:
    found = []
    for entry in directory.iterdir():
        if entry.is_dir() and VERSION_RE.match(entry.name) and len(entry.name) <= 10:
            found.append((int(entry.name), entry))
    found.sort(key=lambda pair: pair[0])
    return found


def content_dir(directory: Path) -> Path | None:
    """The directory that actually holds slices for one layer.

    A record with several Program/Data contents puts the first one in the layer
    root and the rest in numbered sub-directories. The first content can fail
    to dump (an unreadable RomFS is common on updates) while a later one
    succeeds, leaving the root empty. Pick the sub-directory that has slices,
    preferring one with both exefs and romfs, instead of assuming index 0.
    """
    if part_files(directory, "romfs") or part_files(directory, "exefs"):
        return directory
    children = numeric_dirs(directory)
    if not children:
        return None
    usable = [
        (version, path)
        for version, path in children
        if part_files(path, "romfs") or part_files(path, "exefs")
    ]
    if not usable:
        return None

    def rank(item: tuple[int, Path]) -> tuple[bool, bool, int]:
        version, path = item
        has_exefs = bool(part_files(path, "exefs"))
        has_romfs = bool(part_files(path, "romfs"))
        return (has_exefs and has_romfs, has_exefs, version)

    return max(usable, key=rank)[1]


def extract_layer(extractor: Extractor, layer: Path, target: Path, label: str) -> None:
    source = content_dir(layer)
    if source is None:
        print(f"  ! {label}: no romfs/exefs slices anywhere, skipped")
        return
    if source != layer:
        print(f"  {label}: using content {source.name} (layer root has no slices)")
    for stem, sub in (("romfs", "romfs"), ("exefs", "exefs")):
        parts = part_files(source, stem)
        if not parts:
            continue
        extractor.extract(parts, target / sub, f"{label}/{stem}")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Convert a kaiHEN layer dump into an NSP Box 4.0 folder bundle.",
    )
    parser.add_argument("dump", type=Path, help="dump directory, e.g. sdmc:/switch/OunceCake/dumps/<id>")
    parser.add_argument("-o", "--out", type=Path, help="output directory (default: <dump>/../<id>-nspbox)")
    parser.add_argument(
        "--latest-only",
        action="store_true",
        help="keep only the newest update and DLC version (default: keep every layer)",
    )
    parser.add_argument(
        "--all-versions",
        action="store_true",
        help="deprecated alias: every version is kept by default now",
    )
    parser.add_argument(
        "--rename-unsafe",
        action="store_true",
        help="replace characters Windows rejects with '_' instead of stopping",
    )
    parser.add_argument("--dry-run", action="store_true", help="only report the plan")
    parser.add_argument("--force", action="store_true", help="extract into a non-empty output directory")
    args = parser.parse_args(argv)

    dump = args.dump.resolve()
    if not dump.is_dir():
        raise SystemExit(f"not a directory: {dump}")

    out = (args.out or dump.parent / f"{dump.name}-nspbox").resolve()
    if out == dump or out in dump.parents:
        raise SystemExit(f"refusing to write into {out}: it contains or is the dump")
    if out.exists() and any(out.iterdir()) and not args.force:
        raise SystemExit(f"{out} is not empty; pass --force to merge into it")

    base_dir = dump / "base"
    updates_dir = dump / "updates"
    dlc_dir = dump / "dlc"

    if not base_dir.is_dir() and not updates_dir.is_dir() and not dlc_dir.is_dir():
        raise SystemExit(f"{dump} has no base/, updates/ or dlc/ - is this a dump root?")

    latest = args.latest_only and not args.all_versions
    plan: list[tuple[str, Path, Path]] = []

    if base_dir.is_dir() and (part_files(base_dir, "romfs") or part_files(base_dir, "exefs")):
        plan.append(("base", base_dir, Path("base")))
    else:
        bases = numeric_dirs(base_dir) if base_dir.is_dir() else []
        if bases:
            version, path = bases[-1]
            if len(bases) > 1:
                print(f"base: old layout has {len(bases)} version folders, flattening to v{version}")
            plan.append((f"base (v{version})", path, Path("base")))

    updates = numeric_dirs(updates_dir) if updates_dir.is_dir() else []
    if latest and len(updates) > 1:
        dropped = [v for v, _ in updates[:-1]]
        print(f"updates: keeping only v{updates[-1][0]}, dropping {dropped}")
        updates = updates[-1:]
    for version, path in updates:
        plan.append((f"updates/{version}", path, Path("updates") / str(version)))

    if dlc_dir.is_dir():
        for dlc in sorted(dlc_dir.iterdir()):
            if not dlc.is_dir():
                continue
            if not HEX16_RE.match(dlc.name):
                print(f"dlc: {dlc.name} is not a 16 digit title id, skipped")
                continue
            layers: list[tuple[int, Path, str]] = []
            direct = content_dir(dlc)
            if direct is not None and not numeric_dirs(dlc):
                layers.append((0, direct, "dlc"))
            else:
                for version, path in numeric_dirs(dlc):
                    layers.append((version, path, "dlc"))
                patches = dlc / "updates"
                if patches.is_dir():
                    for version, path in numeric_dirs(patches):
                        layers.append((version, path, "dlc update"))
            if not layers:
                print(f"dlc: {dlc.name} has no slices, skipped")
                continue
            if latest and len(layers) > 1:
                newest = max(layers, key=lambda item: item[0])
                print(f"dlc {dlc.name}: keeping v{newest[0]} ({newest[2]})")
                layers = [newest]
            for version, path, kind in layers:
                plan.append((f"dlc/{dlc.name}/{version} ({kind})", path, Path("dlc") / dlc.name / str(version)))

    if not plan:
        raise SystemExit("nothing to extract")

    print(f"\ndump   : {dump}")
    print(f"output : {out}")
    for label, _, _ in plan:
        print(f"  + {label}")
    if args.dry_run:
        return 0

    extractor = Extractor(allow_rename=args.rename_unsafe)
    out.mkdir(parents=True, exist_ok=True)
    manifest = dump / "manifest.txt"
    if manifest.is_file():
        shutil.copy2(manifest, out / "manifest.txt")

    print()
    for label, source, target in plan:
        print(f"extracting {label}")
        extract_layer(extractor, source, out / target, label)

    print(
        f"\n{extractor.files} files, {extractor.directories} directories, "
        f"{extractor.bytes / (1 << 20):.1f} MiB written"
    )
    if extractor.renamed:
        print(f"renamed {len(extractor.renamed)} unsafe names (paths no longer match the original):")
        for line in extractor.renamed[:20]:
            print("  ", line)
    if extractor.skipped:
        print(f"skipped {len(extractor.skipped)} entries:")
        for line in extractor.skipped[:20]:
            print("  ", line)

    for required in (out / "base" / "exefs" / "main.npdm", out / "base" / "exefs" / "main"):
        if not required.is_file():
            print(f"\n! missing {required.relative_to(out).as_posix()}")
            print("  NSP Box reads the title id from exefs/main.npdm and needs one complete")
            print("  ExeFS+RomFS snapshot as the base. Check dump.log for a skipped base layer.")

    print("\nnext: NSP Box 4.0 -> NUP Tools -> Folder -> NUP, choose this folder.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
