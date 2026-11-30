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

A layer can also hold several contents. The dumper writes content 0 in the layer
root and the rest in sub-directories numbered from 1, so there is never a ``0/``
directory to look for. This script keeps the root whenever it holds slices, and
only moves a numbered sibling up when the layer root was skipped entirely — or
when the base says that sibling is the one belonging to the title.

The last step compares the NPDM program id of every update with the base, the
way NSP Box does before it merges them: the low 13 bits are masked off, so a
base ``0100F2C0115B6000`` accepts an update ``0100F2C0115B6800`` but not the
separate patch program a Switch 2 Edition update carries (``0400F2C0115B6001``).
That same comparison decides which content of a multi-content layer is extracted
into the layer root, so a dump whose root content is the patch program still
produces a bundle NSP Box accepts.

NSP Box can only pack one program per layer, so the contents that lose that
comparison used to be dropped: a Switch 2 Edition update kept its Switch 1
program and lost the patch program the console actually executes. They are now
extracted alongside, under ``<layer>/extra/content-<n>/`` — a name NSP Box's
``discover`` does not look into, so the bundle still packs as before, and the
other program survives the conversion. ``--prefer-patch-program`` puts it in the
layer root instead, for a port that must run what the console runs (such a
bundle is then *not* one NSP Box will merge, which ``check_ids`` reports).

Nothing is decrypted or repacked: the TAR slices are concatenated in order and
extracted, which is the same thing ``cat romfs.tar.part* | tar -xf -`` does.
"""

from __future__ import annotations

import argparse
import io
import os
import re
import shutil
import struct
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


FAMILY_MASK = ~0x1FFF


def exefs_npdm(layer: Path) -> bytes | None:
    """``main.npdm`` read straight out of a layer's ExeFS slices.

    The layer has not been extracted yet when the content is chosen, so the
    NPDM is streamed out of the first slices; an ExeFS is small enough that this
    never has to touch more than the first part file in practice.
    """
    parts = part_files(layer, "exefs")
    if not parts:
        return None
    reader = io.BufferedReader(PartsReader(parts, "exefs"), buffer_size=1 << 20)
    try:
        with tarfile.open(fileobj=reader, mode="r|") as archive:
            for member in archive:
                if member.isfile() and Path(member.name).name == "main.npdm":
                    handle = archive.extractfile(member)
                    return handle.read() if handle is not None else None
    except (tarfile.TarError, OSError):
        return None
    return None


def npdm_id(data: bytes | None) -> int | None:
    """ACI0 program id from NPDM bytes, or None.

    That is the field NSP Box reads (``npdm_id`` in its ``nup_tools.py``); the
    META header at the start carries a different value and is ignored.
    """
    if not data or len(data) < 0x74 or data[:4] != b"META":
        return None
    offset, size = struct.unpack_from("<II", data, 0x70)
    if size < 0x18 or offset + 0x18 > len(data) or data[offset:offset + 4] != b"ACI0":
        return None
    return struct.unpack_from("<Q", data, offset + 0x10)[0]


def npdm_program_id(layer: Path) -> int | None:
    """Program id of an already extracted layer (``<layer>/exefs/main.npdm``)."""
    npdm = layer / "exefs" / "main.npdm"
    if not npdm.is_file():
        return None
    try:
        return npdm_id(npdm.read_bytes())
    except OSError:
        return None


def show_id(value: int | None) -> str:
    return "-" if value is None else f"{value:016X}"


def has_both(directory: Path) -> bool:
    return (directory / "exefs").is_dir() and (directory / "romfs").is_dir()


def has_exefs(directory: Path) -> bool:
    return (directory / "exefs" / "main").is_file() and (
        directory / "exefs" / "main.npdm"
    ).is_file()


def completeness(layer: Path) -> tuple[bool, bool]:
    has_exefs = bool(part_files(layer, "exefs"))
    has_romfs = bool(part_files(layer, "romfs"))
    return (has_exefs and has_romfs, has_exefs)


def content_name(layer: Path, path: Path) -> str:
    """The name a content is known by: "0" for the layer root, else its folder's."""
    return "0" if path == layer else path.name


def contents_of(layer: Path) -> list[Path]:
    """Every content of a layer that holds slices, the root first."""
    candidates = [layer] + [path for _, path in numeric_dirs(layer)]
    return [c for c in candidates if part_files(c, "romfs") or part_files(c, "exefs")]


def extra_sources(layer: Path, chosen: Path) -> list[tuple[str, Path]]:
    """The contents ``chosen`` left out, which NSP Box has no room for."""
    return [(content_name(layer, path), path) for path in contents_of(layer) if path != chosen]


def choose_source(
    layer: Path,
    family: int | None,
    label: str,
    prefer_patch: bool = False,
) -> Path | None:
    """The content directory of a layer to extract.

    A record with several Program/Data contents writes one of them to the layer
    root and the rest to numbered sub-directories. The console always puts
    content 0 at the root, so the root wins whenever it holds slices at all —
    there is no ``0/`` directory to look for.

    When the base program id is known, prefer the content that belongs to the
    same family instead: a Switch 2 Edition update also carries a separate patch
    program (``0400...``) that NSP Box rejects, and that one ships a tiny
    placeholder RomFS, so "the most complete content" would pick the wrong one.
    ``prefer_patch`` inverts that choice for a port that has to run the program
    the console runs.
    """
    usable = contents_of(layer)
    if not usable:
        return None

    if family is not None:
        matching = []
        patch = []
        for candidate in usable:
            pid = npdm_id(exefs_npdm(candidate))
            if pid is None:
                continue
            if (pid & FAMILY_MASK) == family:
                matching.append(candidate)
            else:
                patch.append(candidate)
        wanted = patch if prefer_patch else matching
        if wanted:
            chosen = max(wanted, key=lambda c: (completeness(c), c == layer))
            if prefer_patch:
                print(f"  {label}: --prefer-patch-program: using content {content_name(layer, chosen)}, "
                      f"program {show_id(npdm_id(exefs_npdm(chosen)))}, which NSP Box will not merge")
            elif chosen != layer:
                print(f"  {label}: content {content_name(layer, chosen)} carries this title's program id, using it")
            return chosen
        if prefer_patch:
            print(f"  {label}: no content carries a program outside this title's family, nothing to prefer")
        else:
            print(f"  {label}: no content carries this title's program id")

    # Without a base to compare against, the console layout is the only guide:
    # content 0 sits at the layer root and the others are numbered from 1.
    # Ranking by completeness here would swap the real update for the patch
    # program in 1/ just because that one brought a placeholder RomFS along.
    if layer in usable:
        return layer

    chosen = max(usable, key=completeness)
    print(f"  {label}: layer root has no slices, using content {chosen.name}")
    return chosen


def extract_layer(extractor: Extractor, source: Path, target: Path, label: str) -> None:
    for stem, sub in (("romfs", "romfs"), ("exefs", "exefs")):
        parts = part_files(source, stem)
        if not parts:
            continue
        extractor.extract(parts, target / sub, f"{label}/{stem}")


def extra_plan(
    layer: Path,
    chosen: Path,
    target: Path,
    label: str,
    keep: bool,
) -> list[tuple[str, Path, Path]]:
    """Keep the contents NSP Box cannot pack instead of dropping them.

    One program per layer is all a bundle holds, and the console's Switch 2
    Edition patch program is never the one chosen, so it used to be lost in the
    conversion. It goes to ``<layer>/extra/content-<n>/``, a folder NSP Box's
    ``discover`` does not look into: the bundle still packs unchanged.
    """
    if not keep:
        return []
    extra = extra_sources(layer, chosen)
    plan = []
    for name, path in extra:
        where = target / "extra" / f"content-{name}"
        print(f"  {label}: content {name} (program {show_id(npdm_id(exefs_npdm(path)))}) "
              f"does not go in the bundle, kept at {where.as_posix()}")
        plan.append((f"{label} content {name}", path, where))
    return plan


def check_ids(out: Path) -> list[str]:
    """Verify the extracted bundle the way NSP Box pairs a base with an update."""
    problems: list[str] = []
    base = out / "base"
    base_id = npdm_program_id(base) if base.is_dir() else None
    updates_root = out / "updates"
    updates = numeric_dirs(updates_root) if updates_root.is_dir() else []

    print("\nprogram ids (NSP Box ignores the low 13 bits when it pairs them):")
    print(f"  {'base':<17} {show_id(base_id)}")
    if base_id is None:
        # Still list what the updates carry: the id is the one thing this dump
        # can prove, and it shows whether the right content was picked.
        for version, layer in updates:
            print(f"  {'updates/' + str(version):<17} {show_id(npdm_program_id(layer))}")
        problems.append(
            "base is missing, so nothing can be packed or checked: NSP Box reads the "
            "title id from base/exefs/main.npdm and merges every update into it. A base "
            "can only be dumped from a different application than this one — open "
            "OunceCake under another title, dump base there, copy that base/ folder into "
            "this dump directory and run this script again."
        )
        return problems
    if not has_exefs(base):
        problems.append("base ExeFS is incomplete (needs both main and main.npdm)")
    elif not has_both(base):
        problems.append("base has no exefs+romfs pair; NSP Box needs one complete snapshot")

    family = base_id & FAMILY_MASK
    for version, layer in updates:
        label = f"updates/{version}"
        update_id = npdm_program_id(layer)
        print(f"  {label:<17} {show_id(update_id)}")
        if update_id is None:
            problems.append(f"{label}: no exefs/main.npdm, NSP Box cannot identify this update")
        elif (update_id & FAMILY_MASK) != family:
            problems.append(
                f"{label}: program id {show_id(update_id)} is outside the base's family "
                f"({show_id(family)}). It is a different program, such as the patch program "
                "of a Switch 2 Edition update, and NSP Box will refuse to merge it."
            )
        elif not has_exefs(layer):
            problems.append(
                f"{label}: ExeFS is incomplete (needs both main and main.npdm); "
                "NSP Box cannot use this update"
            )
        elif not has_both(layer):
            print(f"  {label:<17} ExeFS-only update; packing an NSP merges the base RomFS")
    return problems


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
    parser.add_argument(
        "--no-keep-extra",
        action="store_true",
        help="drop the contents of a layer NSP Box has no room for (default: keep them under <layer>/extra/)",
    )
    parser.add_argument(
        "--prefer-patch-program",
        action="store_true",
        help="put the program outside the base's family (a Switch 2 Edition patch program) in the layer root",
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

    # The base fixes the program-id family every update is checked against, so
    # its source directory has to be known before the updates are planned.
    base_label = "base"
    base_source = None
    if base_dir.is_dir():
        if part_files(base_dir, "romfs") or part_files(base_dir, "exefs"):
            base_source = base_dir
        else:
            bases = numeric_dirs(base_dir)
            if bases:
                version, path = bases[-1]
                if len(bases) > 1:
                    print(f"base: old layout has {len(bases)} version folders, flattening to v{version}")
                base_label = f"base (v{version})"
                base_source = path
    if base_source is not None:
        plan.append((base_label, base_source, Path("base")))
    base_id = npdm_id(exefs_npdm(base_source)) if base_source else None
    family = base_id & FAMILY_MASK if base_id is not None else None

    updates = numeric_dirs(updates_dir) if updates_dir.is_dir() else []
    if latest and len(updates) > 1:
        dropped = [v for v, _ in updates[:-1]]
        print(f"updates: keeping only v{updates[-1][0]}, dropping {dropped}")
        updates = updates[-1:]
    for version, path in updates:
        label = f"updates/{version}"
        source = choose_source(path, family, label, args.prefer_patch_program)
        if source is None:
            print(f"  ! {label}: no romfs/exefs slices, skipped")
            continue
        where = Path("updates") / str(version)
        plan.append((label, source, where))
        plan += extra_plan(path, source, where, label, not args.no_keep_extra)

    if dlc_dir.is_dir():
        for dlc in sorted(dlc_dir.iterdir()):
            if not dlc.is_dir():
                continue
            if not HEX16_RE.match(dlc.name):
                print(f"dlc: {dlc.name} is not a 16 digit title id, skipped")
                continue
            layers: list[tuple[int, Path, str]] = []
            direct = dlc if (part_files(dlc, "romfs") or part_files(dlc, "exefs")) else None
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
                label = f"dlc/{dlc.name}/{version} ({kind})"
                source = choose_source(path, None, label, args.prefer_patch_program)
                if source is None:
                    print(f"  ! {label}: no romfs/exefs slices, skipped")
                    continue
                where = Path("dlc") / dlc.name / str(version)
                plan.append((label, source, where))
                plan += extra_plan(path, source, where, label, not args.no_keep_extra)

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

    problems = check_ids(out)
    if problems:
        print("\n! this bundle will not pack the way NSP Box expects:")
        for line in problems:
            print(f"  - {line}")

    print("\nnext: NSP Box 4.0 -> NUP Tools -> Folder -> NUP, choose this folder.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
