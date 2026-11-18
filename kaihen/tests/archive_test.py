import ctypes
import io
import os
import pathlib
import subprocess
import sys
import tarfile
import tempfile

repo = pathlib.Path(__file__).resolve().parents[2]
sdk = pathlib.Path(os.environ.get("DEVKITPRO", pathlib.Path.home() / "Switch2Port/.switch2-sdk/opt/devkitpro"))
part_bytes = 1024 * 1024
with tempfile.TemporaryDirectory(prefix="ouncecake-tar-") as directory:
    work = pathlib.Path(directory)
    library = work / "archive-test.dylib"
    subprocess.run(["cc", "-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-dynamiclib" if sys.platform == "darwin" else "-shared", "-fPIC",
                    "-I" + str(sdk / "portlibs/switch/include"),
                    "-DARCHIVE_PART_BYTES=" + str(part_bytes),
                    str(repo / "kaihen/source/copy.c"), str(repo / "kaihen/source/log.c"),
                    "-larchive", "-o", str(library)], check=True)
    code = ctypes.CDLL(str(library), use_errno=True)
    code.archive_tree.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p]
    code.archive_tree.restype = ctypes.c_int

    def pack(source, prefix, callback=None):
        return code.archive_tree(os.fsencode(source), os.fsencode(prefix), callback)

    def parts(prefix):
        result = sorted(prefix.parent.glob(prefix.name + ".part*"))
        assert result
        for index, path in enumerate(result):
            assert path.name == prefix.name + f".part{index:06d}"
            size = path.stat().st_size
            assert 0 < size <= part_bytes
            if index < len(result) - 1:
                assert size == part_bytes
        return result

    source = work / "source"
    source.mkdir()
    runtime = source / "PreComputedCulling" / "RuntimeId"
    runtime.mkdir(parents=True)
    expected = {}
    # One more than the actual FAT32 failure, with the same 24-character names.
    for index in range(21845):
        path = runtime / f"{index:016x}.bcul.zs"
        path.touch()
        expected[path.relative_to(source).as_posix()] = b""
    (source / "empty").mkdir()
    long_directory = source
    for _ in range(4):
        long_directory /= "deep-" + "a" * 80
    long_directory.mkdir(parents=True)
    data_files = {
        source / "payload.bin": bytes(range(256)) * 8193,
        source / "zero.bin": b"",
        long_directory / "snow-\u96ea.bin": b"long path and unicode stay intact\x00\xff",
    }
    for path, data in data_files.items():
        path.write_bytes(data)
        expected[path.relative_to(source).as_posix()] = data
    prefix = work / "romfs.tar"
    assert pack(source, prefix) == 0
    output_parts = parts(prefix)
    joined = b"".join(path.read_bytes() for path in output_parts)
    with tarfile.open(fileobj=io.BytesIO(joined), mode="r:") as archive:
        found = {}
        directories = set()
        for member in archive:
            name = pathlib.PurePosixPath(member.name)
            assert not name.is_absolute() and ".." not in name.parts
            if member.isdir():
                directories.add(member.name.rstrip("/"))
            else:
                assert member.isfile()
                found[member.name] = archive.extractfile(member).read()
        assert found == expected
        assert "empty" in directories
    # Also verify the exact cat-parts | tar extraction workflow with the OS tar.
    small_source = work / "small"
    small_source.mkdir()
    (small_source / "game.bin").write_bytes(b"game\x00data")
    small_prefix = work / "exefs.tar"
    assert pack(small_source, small_prefix) == 0
    recovered = work / "recovered"
    recovered.mkdir()
    subprocess.run(["tar", "-xf", "-", "-C", str(recovered)],
                   input=b"".join(path.read_bytes() for path in parts(small_prefix)), check=True)
    assert (recovered / "game.bin").read_bytes() == b"game\x00data"
    original = output_parts[0].read_bytes()
    assert pack(source, prefix) != 0
    assert output_parts[0].read_bytes() == original
    assert parts(prefix) == output_parts

    # Exact archive/part alignment must not create an empty trailing part.
    boundary = work / "boundary"
    boundary.mkdir()
    (boundary / "file.bin").write_bytes(b"b" * (part_bytes - 2048))
    boundary_prefix = work / "boundary.tar"
    assert pack(boundary, boundary_prefix) == 0
    boundary_parts = parts(boundary_prefix)
    assert len(boundary_parts) == 1 and boundary_parts[0].stat().st_size == part_bytes
    empty = work / "empty-source"
    empty.mkdir()
    empty_prefix = work / "empty.tar"
    assert pack(empty, empty_prefix) == 0
    with tarfile.open(fileobj=io.BytesIO(parts(empty_prefix)[0].read_bytes()), mode="r:") as archive:
        assert archive.next().isdir() and archive.next() is None

    # PAX must retain sizes above the classic TAR octal limit without reading 9 GiB.
    large = work / "large"
    large.mkdir()
    with (large / "large.bin").open("wb") as file:
        file.truncate(9 * 1024**3)
    callback_type = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_uint64, ctypes.c_uint, ctypes.c_char_p)
    cancel = callback_type(lambda byte_count, file_count, name: False)
    large_prefix = work / "large.tar"
    assert pack(large, large_prefix, cancel) != 0
    partial = b"".join(path.read_bytes() for path in parts(large_prefix))
    with tarfile.open(fileobj=io.BytesIO(partial), mode="r:") as archive:
        assert archive.next().isdir()
        member = archive.next()
        assert member.name == "large.bin" and member.size == 9 * 1024**3

    unsafe = work / "unsafe"
    unsafe.mkdir()
    (unsafe / "link").symlink_to(source / "payload.bin")
    assert pack(unsafe, work / "unsafe.tar") != 0
    print("archive_test: passed (21,845 dense filenames, byte-exact extraction, PAX paths/sizes, split boundaries, empty archives, no overwrite)")
