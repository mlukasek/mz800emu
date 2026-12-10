#!/usr/bin/env python3
"""Unicard uc3-0.38: the SD card with the PC of MZ-UniPi for tests of clients (MZ800EMU_UNICARD_SD_PC).

With the environment variable MZ800EMU_UNICARD_SD_PC=file INFO reports the UC flag 1000h (byte 9 bit 4) and byte 12
bit 0 = 1 while the file exists. Meanwhile the commands that use the SD card end at once with error 6 and FRESULT 3
(FR_NOT_READY), any read and write of file or directory data too; an open file and directory are closed (a dirty
cache page written first). Without the file everything works again. An empty variable changes nothing.

Two processes over the MCP pipe (an INI of their own, a temporary SD root), the card driven through its ports:

  1  the variable set, no file: INFO [9] bit 4, [12] 0; OPEN, READDIR work;
  2  a file open for reading, a file open for writing and a directory open, then the flag file: after some frames
     (no command) a data read or write is 6/3 and the status shows no file or directory; the written bytes are on
     the SD card;
  3  with the file: INFO [12] 1; OPEN, READDIR, FILELIST, STAT, MKDIR, MOUNT with a path, GETCONFIG NETWORK,
     SETCONFIG, COPY, GETFREE, GETCWD, TELL: 6/3; REVD, RTCGETD, MOUNTS, GETCONFIG STATUS, CLOSE, MOUNT with an
     empty path work; nothing changed on the SD card;
  4  the file gone: INFO [12] 0, OPEN reads the file, READDIR lists;
  5  the variable empty: INFO [9] bit 4 clear, [12] 0 even with the file there; OPEN works.

Output in English. Exit code: 0 = PASS, 1 = FAIL.
"""

import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402,F401 - cleans up the started processes
from test_cmt_snapshot import PipeEmu, TestFailure, _find_exe, check  # noqa: E402

ENV = "MZ800EMU_UNICARD_SD_PC"
P_CMD, P_DATA = 0x50, 0x51
STSR, STORNO, REVD, MOUNT = 0x03, 0x04, 0x06, 0x10
GETFREE, CHDIR, GETCWD, STAT, MKDIR = 0x20, 0x21, 0x22, 0x30, 0x40
READDIR, FILELIST, OPEN, CLOSE, TELL, RTCGETD = 0x41, 0x42, 0x50, 0x54, 0x55, 0x62
GETCONFIG, INFO, MOUNTS, SETCONFIG, COPY = 0x92, 0x95, 0x98, 0x99, 0x9A
S_ERR, S_DIR, S_READ, S_WRITE = 0x80, 0x04, 0x08, 0x10
FR_NOT_READY = 3
FA_READ, FA_WRITE, FA_CREATE_ALWAYS = 0x01, 0x02, 0x08
TEXT = b"hello, sd card"


class Card:
    """The card through its ports."""

    def __init__(self, emu):
        self.emu = emu

    def out(self, port, v):
        self.emu.call("io_write", {"port": port, "value": v})

    def inp(self, port):
        return self.emu.call("io_read", {"port": port})["value"]

    def cmd(self, c, params=b""):
        self.out(P_CMD, c)
        for b in params:
            self.out(P_DATA, b)

    def status(self):
        self.out(P_CMD, STSR)
        return [self.inp(P_CMD) for _ in range(4)]

    def read(self, n):
        return bytes(self.inp(P_DATA) for _ in range(n))

    def frames(self, n):
        self.emu.call("run", {"frames": n}, timeout=120)

    def path_cmd(self, c, *paths, prefix=b""):
        self.cmd(c, prefix + b"".join(p.encode() + b"\r" for p in paths))
        return self.status()

    def info(self):
        self.cmd(INFO)
        st = self.status()
        check(not st[0] & S_ERR and st[2] == 16, f"INFO answers ({st})")
        return self.read(16)


def not_ready(st):
    return bool(st[0] & S_ERR) and st[2] == 6 and st[3] == FR_NOT_READY


def ok(st):
    return not st[0] & S_ERR


def start(exe, tmp, sd, name):
    cfg = tmp / name
    cfg.mkdir()
    ini = cfg / "test.ini"
    ini.write_text("[BREAKPOINTS]\nauto_load = 0\nauto_save = 0\n"
                   "[UNICARD]\nconnected = 1\nfirmware = uc3-0.38\n"
                   f"sd_root = {sd.as_posix()}\nruntime_check_on_connect = 0\nnet_cable = 0\n", encoding="utf-8")
    emu = PipeEmu(exe, cfg, ini)
    emu.call("pause")
    card = Card(emu)
    card.frames(10)
    return emu, card


def run(exe, tmp):
    sd = tmp / "sd"
    (sd / "unicard").mkdir(parents=True)
    (sd / "DIR").mkdir()
    (sd / "A.TXT").write_bytes(TEXT)
    (sd / "unicard" / "mzfloader.cfg").write_bytes(b"/unicard/x.mzf\r")
    flag = tmp / "sdpc.flag"

    saved = os.environ.get(ENV)
    os.environ[ENV] = str(flag)
    try:
        emu, card = start(exe, tmp, sd, "cfg1")
    finally:
        if saved is None:
            os.environ.pop(ENV, None)
        else:
            os.environ[ENV] = saved
    try:
        info = card.info()
        check(info[9] & 0x10 and info[12] == 0, f"1 INFO [9] bit 4, [12] 0 ({info.hex()})")
        st = card.path_cmd(OPEN, "/A.TXT", prefix=bytes([FA_READ]))
        check(ok(st) and st[0] & S_READ, f"1 OPEN works ({st})")
        check(card.read(5) == TEXT[:5], "1 the file reads")
        st = card.path_cmd(READDIR, "/")
        check(ok(st) and st[0] & S_DIR, f"1 READDIR works ({st})")

        # 2: streams open when the PC takes the SD card; noticed without a command (a frame)
        st = card.path_cmd(OPEN, "/A.TXT", prefix=bytes([FA_READ]))
        check(ok(st), f"2 OPEN for reading ({st})")
        card.read(3)
        flag.write_bytes(b"")
        card.frames(2)
        card.read(1)
        st = card.status()
        check(not_ready(st) and not st[0] & (S_READ | S_WRITE), f"2 a read of the open file: 6/3, file closed ({st})")
        flag.unlink()

        st = card.path_cmd(OPEN, "/W.TXT", prefix=bytes([FA_WRITE | FA_CREATE_ALWAYS]))
        check(ok(st) and st[0] & S_WRITE, f"2 OPEN for writing ({st})")
        for b in b"abc":
            card.out(P_DATA, b)
        flag.write_bytes(b"")
        card.frames(2)
        card.out(P_DATA, ord("d"))
        st = card.status()
        check(not_ready(st) and not st[0] & S_WRITE, f"2 a write of the open file: 6/3, file closed ({st})")
        check((sd / "W.TXT").read_bytes() == b"abc", f"2 the bytes written before are on the SD card "
                                                     f"({(sd / 'W.TXT').read_bytes()!r})")
        flag.unlink()

        st = card.path_cmd(READDIR, "/")
        check(ok(st) and st[0] & S_DIR, f"2 READDIR ({st})")
        flag.write_bytes(b"")
        card.cmd(STORNO)            # a command that works: it notices, the directory is closed
        st = card.status()
        check(ok(st) and not st[0] & S_DIR, f"2 STORNO works, the directory closed ({st})")
        card.read(1)
        st = card.status()
        check(not_ready(st), f"2 a read of the closed directory: 6/3 ({st})")

        # 3: with the file
        info = card.info()
        check(info[9] & 0x10 and info[12] == 1 and info[13:16] == b"\0\0\0", f"3 INFO [12] 1 ({info.hex()})")
        for name, c, paths, prefix in (
                ("OPEN", OPEN, ("/A.TXT",), bytes([FA_READ])),
                ("OPEN for writing", OPEN, ("/N.TXT",), bytes([FA_WRITE | FA_CREATE_ALWAYS])),
                ("READDIR", READDIR, ("/",), b""),
                ("FILELIST", FILELIST, ("/",), b""),
                ("STAT", STAT, ("/A.TXT",), b""),
                ("CHDIR", CHDIR, ("/DIR",), b""),
                ("MKDIR", MKDIR, ("/NEW",), b""),
                ("MOUNT 0 with a path", MOUNT, ("/A.TXT",), bytes([0])),
                ("GETCONFIG NETWORK", GETCONFIG, ("NETWORK",), b""),
                ("SETCONFIG", SETCONFIG, ("NETWORK", "DHCP", "1"), b""),
                ("COPY", COPY, ("/A.TXT", "/B.TXT"), b"")):
            st = card.path_cmd(c, *paths, prefix=prefix)
            check(not_ready(st) and st[1] == c, f"3 {name}: 6/3 ({st})")
        for name, c in (("GETFREE", GETFREE), ("GETCWD", GETCWD), ("TELL", TELL)):
            card.cmd(c)
            st = card.status()
            check(not_ready(st) and st[1] == c, f"3 {name}: 6/3 ({st})")
        check(not (sd / "N.TXT").exists() and not (sd / "NEW").exists() and not (sd / "B.TXT").exists()
              and not (sd / "unicard" / "network.cfg").exists() and not (sd / "unicard" / "fd0.cfg").exists(),
              "3 nothing changed on the SD card")

        card.cmd(REVD)
        st = card.status()
        check(ok(st) and card.read(4)[:2] == b"\x00\x26", f"3 REVD works ({st})")
        card.cmd(RTCGETD)
        st = card.status()
        check(ok(st) and st[2] == 3, f"3 RTCGETD works ({st})")
        card.read(3)
        card.cmd(MOUNTS)
        st = card.status()
        check(ok(st) and st[0] & 0x02, f"3 MOUNTS works ({st})")
        card.cmd(STORNO)
        st = card.path_cmd(GETCONFIG, "STATUS")
        check(ok(st) and st[0] & S_DIR, f"3 GETCONFIG STATUS works ({st})")
        card.cmd(CLOSE)
        st = card.status()
        check(ok(st), f"3 CLOSE works ({st})")
        st = card.path_cmd(MOUNT, "", prefix=bytes([1]))
        check(ok(st), f"3 MOUNT 1 with an empty path works ({st})")

        # 4: the SD card back
        flag.unlink()
        info = card.info()
        check(info[9] & 0x10 and info[12] == 0, f"4 INFO [12] 0 ({info.hex()})")
        st = card.path_cmd(OPEN, "/A.TXT", prefix=bytes([FA_READ]))
        check(ok(st), f"4 OPEN works ({st})")
        check(card.read(len(TEXT)) == TEXT, "4 the file reads")
        st = card.path_cmd(READDIR, "/")
        check(ok(st) and st[0] & S_DIR, f"4 READDIR works ({st})")
    finally:
        emu.close()

    # 5: the variable empty
    flag.write_bytes(b"")
    os.environ[ENV] = ""
    try:
        emu, card = start(exe, tmp, sd, "cfg2")
    finally:
        if saved is None:
            os.environ.pop(ENV, None)
        else:
            os.environ[ENV] = saved
    try:
        info = card.info()
        check(not info[9] & 0x10 and info[12] == 0, f"5 empty variable: INFO [9] bit 4 clear, [12] 0 ({info.hex()})")
        st = card.path_cmd(OPEN, "/A.TXT", prefix=bytes([FA_READ]))
        check(ok(st), f"5 OPEN works ({st})")
    finally:
        emu.close()


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    exe = _find_exe()
    try:
        with tempfile.TemporaryDirectory(prefix="mz-uc-038-sdpc-") as td:
            run(exe, Path(td))
    except TestFailure as e:
        print(f"FAIL: {e}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
