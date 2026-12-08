#!/usr/bin/env python3
"""Unicard uc3-0.38: the version (REVD, INFO bytes 10-11) and the guard of mounted disk images.

Firmware 0.38 (unicard-mk3b martin_038, vfs.c fs_in_use()) refuses UNLINK, RENAME, OPEN for writing, COPY over it
and a download from cloud: into a file the card holds as a disk image (the RAM disk, the floppies 0-3, QD): error 6
with FRESULT 16 (FR_LOCKED). Reading it works. The file is found by its identity (any spelling, an 8.3 alias too);
an empty or a missing file is not in use.

One process over the MCP pipe (an INI of its own, a temporary SD root), the card driven through its ports:

  1  REVD 0.38, INFO bytes 10-11 'b' 2 (0.38b2);
  2  the RAM disk image /RD.MZR (ramdisc.cfg) and the floppy /A.DSK (fd0.cfg): UNLINK, the same name in other
     letters, RENAME, OPEN for writing, COPY over it: FR_LOCKED, the files unchanged; OPEN for reading works;
  3  a file that is no image: UNLINK works; an empty file named like nothing mounted: UNLINK works;
  4  MOUNT 4 of another image: /RD.MZR is free again (UNLINK works).

Output in English. Exit code: 0 = PASS, 1 = FAIL.
"""

import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402,F401 - cleans up the started processes
from test_cmt_snapshot import PipeEmu, TestFailure, _find_exe, check  # noqa: E402
from test_replay_media import make_dsk  # noqa: E402

P_CMD, P_DATA = 0x50, 0x51
STSR, REVD, OPEN, CLOSE, RENAME, UNLINK, MOUNT, INFO, COPY = 0x03, 0x06, 0x50, 0x54, 0x34, 0x31, 0x10, 0x95, 0x9A
S_ERR = 0x80
FR_LOCKED = 16
FA_READ, FA_WRITE, FA_CREATE_ALWAYS = 0x01, 0x02, 0x08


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
        self.frames(2)
        return self.status()


def locked(st):
    return bool(st[0] & S_ERR) and st[2] == 6 and st[3] == FR_LOCKED


def run(exe, tmp):
    sd = tmp / "sd"
    (sd / "unicard").mkdir(parents=True)
    make_dsk(sd / "A.DSK")
    rd = bytes((i * 5 + 3) & 0xFF for i in range(64 * 1024))
    (sd / "RD.MZR").write_bytes(rd)
    (sd / "RD2.MZR").write_bytes(bytes(64 * 1024))
    (sd / "SRC.TXT").write_bytes(b"source")
    (sd / "FREE.TXT").write_bytes(b"free")
    (sd / "EMPTY.TXT").write_bytes(b"")
    (sd / "unicard" / "fd0.cfg").write_bytes(b"/A.DSK")
    (sd / "unicard" / "ramdisc.cfg").write_bytes(b"/RD.MZR")
    (sd / "unicard" / "mzfloader.cfg").write_bytes(b"/unicard/x.mzf\r")
    dsk = (sd / "A.DSK").read_bytes()
    cfg = tmp / "cfg"
    cfg.mkdir()
    ini = cfg / "test.ini"
    ini.write_text("[BREAKPOINTS]\nauto_load = 0\nauto_save = 0\n"
                   "[RAMDISK]\nmr1r18_pluged = 1\nmr1r18_type = SRAM\nmr1r18_size = 1M\n"
                   "[UNICARD]\nconnected = 1\nfirmware = uc3-0.38\n"
                   f"sd_root = {sd.as_posix()}\nruntime_check_on_connect = 0\nnet_cable = 0\n", encoding="utf-8")
    emu = PipeEmu(exe, cfg, ini)
    try:
        emu.call("pause")
        card = Card(emu)
        card.frames(10)

        card.cmd(REVD)
        card.status()
        v = card.read(4)
        check(v[0] == 0 and v[1] == 38, f"1 REVD 0.38 ({v.hex()})")
        card.cmd(INFO)
        card.status()
        info = card.read(16)
        check(info[10] == ord("b") and info[11] == 2, f"1 INFO bytes 10-11 'b' 2 ({info.hex()})")

        for path, what in (("/RD.MZR", "RAM disk"), ("/A.DSK", "floppy 0")):
            st = card.path_cmd(UNLINK, path)
            check(locked(st), f"2 {what}: UNLINK {path} FR_LOCKED ({st})")
            st = card.path_cmd(UNLINK, path.lower())
            check(locked(st), f"2 {what}: UNLINK {path.lower()} FR_LOCKED ({st})")
            st = card.path_cmd(RENAME, path, "/X.BIN")
            check(locked(st), f"2 {what}: RENAME FR_LOCKED ({st})")
            st = card.path_cmd(OPEN, path, prefix=bytes([FA_WRITE]))
            check(locked(st), f"2 {what}: OPEN for writing FR_LOCKED ({st})")
            st = card.path_cmd(COPY, "/SRC.TXT", path)
            check(locked(st), f"2 {what}: COPY over it FR_LOCKED ({st})")
            st = card.path_cmd(OPEN, path, prefix=bytes([FA_READ]))
            check(not st[0] & S_ERR and st[0] & 0x08, f"2 {what}: OPEN for reading works ({st})")
            card.cmd(CLOSE)
            card.status()
        check((sd / "RD.MZR").read_bytes() == rd and (sd / "A.DSK").read_bytes() == dsk and not (sd / "X.BIN").exists(),
              "2 the images unchanged, nothing renamed")

        st = card.path_cmd(UNLINK, "/FREE.TXT")
        check(not st[0] & S_ERR and not (sd / "FREE.TXT").exists(), f"3 UNLINK of a file that is no image ({st})")
        st = card.path_cmd(UNLINK, "/EMPTY.TXT")
        check(not st[0] & S_ERR and not (sd / "EMPTY.TXT").exists(), f"3 UNLINK of an empty file ({st})")

        st = card.path_cmd(MOUNT, "/RD2.MZR", prefix=bytes([4]))
        check(not st[0] & S_ERR, f"4 MOUNT 4 /RD2.MZR ({st})")
        card.frames(5)
        st = card.path_cmd(UNLINK, "/RD.MZR")
        check(not st[0] & S_ERR and not (sd / "RD.MZR").exists(), f"4 /RD.MZR free after the MOUNT ({st})")
        st = card.path_cmd(UNLINK, "/RD2.MZR")
        check(locked(st), f"4 /RD2.MZR is the RAM disk now ({st})")
    finally:
        emu.close()


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    exe = _find_exe()
    try:
        with tempfile.TemporaryDirectory(prefix="mz-uc-038-guard-") as td:
            run(exe, Path(td))
    except TestFailure as e:
        print(f"FAIL: {e}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
