import ftplib
import io
import pathlib
import re
import subprocess
import tempfile
import threading

repo = pathlib.Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory(prefix="ouncecake-ftp-") as directory:
    work = pathlib.Path(directory).resolve()
    root = work / "sd"
    log = root / "switch" / "OunceCake" / "dump.log"
    log.parent.mkdir(parents=True)
    expected = b"COPY ERROR: write output\nerrno=5\nfile_offset=4096\n"
    log.write_bytes(expected)
    payload = bytes(range(256)) * 4097
    (root / "payload.bin").write_bytes(payload)
    (root / "..notes").mkdir()
    outside = work / "outside.txt"
    outside.write_text("outside must remain private")
    (root / "escape").symlink_to(outside)
    executable = work / "ftp-test-server"
    sources = [repo / "ftpd" / name for name in ("main.c", "ftp.c", "sd_fs.c")]
    subprocess.run(["cc", "-std=gnu11", "-O2", "-DLISTEN_PORT=0",
                    f'-DSD_ROOT="{root}"', *map(str, sources), "-o", str(executable)], check=True)
    process = subprocess.Popen([executable], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True)
    ready = threading.Event()
    output = []

    def read_output():
        for line in process.stdout:
            output.append(line)
            if "HOST FTP READY" in line:
                ready.set()

    reader = threading.Thread(target=read_output)
    reader.start()
    try:
        assert ready.wait(10), "".join(output)
        port = int(re.search(r"Port:(\d+)", "".join(output)).group(1))
        ftp = ftplib.FTP()
        ftp.connect("127.0.0.1", port, timeout=5)
        ftp.login()
        assert "/switch" in ftp.nlst()
        recovered = io.BytesIO()
        ftp.retrbinary("RETR /switch/OunceCake/dump.log", recovered.write)
        assert recovered.getvalue() == expected
        recovered = io.BytesIO()
        ftp.retrbinary("RETR /payload.bin", recovered.write, rest=65536)
        assert recovered.getvalue() == payload[65536:]
        ftp.cwd("/..notes")
        ftp.cwd("..")
        ftp.cwd("..")
        assert ftp.pwd() == "/"
        for path in ("../outside.txt", "/../outside.txt", "/escape", "/bis:/file", "/sdmc:/file", "/\\..\\file"):
            try:
                ftp.retrbinary("RETR " + path, lambda data: None)
            except (ftplib.error_perm, ftplib.error_temp) as error:
                assert str(error).startswith(("450", "550", "553")), str(error)
            else:
                raise AssertionError("Read escaped SD root: " + path)
        for command in ("STOR /upload", "APPE /upload", "DELE /payload.bin", "MKD /folder",
                        "RMD /..notes", "RNFR /payload.bin", "RNTO /renamed", "STOU /upload",
                        "XMKD /folder", "XRMD /..notes"):
            try:
                ftp.sendcmd(command)
            except ftplib.error_perm as error:
                assert str(error).startswith("550"), str(error)
            else:
                raise AssertionError("Mutation accepted: " + command)
        try:
            ftp.sendcmd("PORT 127,0,0,2,100,100")
        except ftplib.error_perm as error:
            assert str(error).startswith("501")
        else:
            raise AssertionError("FTP bounce destination accepted")
        ftp.quit()
        assert log.read_bytes() == expected and (root / "payload.bin").read_bytes() == payload
        assert not (root / "upload").exists() and (root / "..notes").is_dir()
        print("ftp_test: passed (listing, download, resume, SD confinement, read-only commands, active-port validation)")
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        reader.join(timeout=5)
        process.stdout.close()
