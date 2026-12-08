#!/usr/bin/env python3
"""Unicard uc3-0.38: the volume ftp: (the FTP client of fw 0.38, unicard-mk3b martin_038 emu_FTPC.c).

The card (firmware uc3-0.38) is driven through its ports against a small FTP server on 127.0.0.1
(unicard_ftp_server.py, a process of its own); /unicard/ftp.cfg on the SD card has the servers [pc] and [bad]
(a wrong password). The emulator is offline with the loopback allowed and no rate limit.

  1  INFO flag 0200h (ftp:), LISTVOL "sd:" "cloud:" "ftp:" (the network up, ftp.cfg with a server);
  2  FILELIST ftp:/ = the servers from ftp.cfg; FILELIST ftp:/pc in the background (bit 6): a directory and files;
  3  OPEN ftp:/pc/readme.txt for reading: downloaded into /unicard/cloud.tmp, read through the data port;
  4  COPY ftp:/pc/games/game.mzf to the SD; COPY from the SD to ftp:/pc/up.txt (the upload);
  5  STAT ftp:/pc/up.txt (its size from a fresh listing), STAT of a missing name = FatFs 4;
  6  MKDIR, RENAME and UNLINK on the server (a directory by RMD);
  7  ftp:/bad: the login refused = error 7, code 8.

Output in English. Exit code: 0 = PASS, 1 = FAIL.
"""

import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402,F401 - cleans up the started processes
from test_cmt_snapshot import PipeEmu, TestFailure, _find_exe, check  # noqa: E402

P_CMD, P_DATA = 0x50, 0x51
STSR, MKDIR, UNLINK, RENAME, FILELIST, STAT, OPEN, CLOSE = 0x03, 0x40, 0x31, 0x34, 0x42, 0x30, 0x50, 0x54
LISTVOL, INFO, COPY = 0x90, 0x95, 0x9A
S_DIR, S_READ, S_WAIT, S_ERR = 0x04, 0x08, 0x40, 0x80

README = b"Hello from the FTP server\r\nsecond line\r\n"
GAME = bytes(128) + bytes((i * 7) & 0xFF for i in range(20000))
UP = b"uploaded by the MZ-800\r\n" * 300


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

    def wait(self, what, limit_s=30):
        """Frames by 5 until bit 6 (a request in the background) goes out; a real time limit (the server is a
        process of its own)."""
        t0 = time.time()
        while time.time() - t0 < limit_s:
            st = self.status()
            if not st[0] & S_WAIT:
                return st
            self.frames(5)
        check(False, f"{what}: the request did not finish")
        return None

    def records(self):
        out = []
        while True:
            st = self.status()
            if not st[0] & S_DIR:
                return out
            out.append(self.read(st[2]))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def run(exe, tmp):
    srv_dir = tmp / "srv"
    (srv_dir / "games").mkdir(parents=True)
    (srv_dir / "readme.txt").write_bytes(README)
    (srv_dir / "games" / "game.mzf").write_bytes(GAME)
    port = free_port()
    log = tmp / "ftp.log"
    srv = subprocess.Popen([sys.executable, "-u", str(Path(__file__).resolve().parent / "unicard_ftp_server.py"),
                            "--port", str(port), "--dir", str(srv_dir)], stdout=open(log, "w"), stderr=subprocess.STDOUT)
    try:
        t0 = time.time()
        while time.time() - t0 < 10:
            try:
                socket.create_connection(("127.0.0.1", port), timeout=1).close()
                break
            except OSError:
                time.sleep(0.1)
        sd = tmp / "sd"
        (sd / "unicard").mkdir(parents=True)
        (sd / "UP.TXT").write_bytes(UP)
        (sd / "unicard" / "ftp.cfg").write_bytes(
            ("[pc]\r\nHOST=127.0.0.1\r\nPORT=%d\r\nUSER=test\r\nPASS=test\r\n"
             "[bad]\r\nHOST=127.0.0.1\r\nPORT=%d\r\nUSER=test\r\nPASS=wrong\r\n" % (port, port)).encode())
        cfg = tmp / "cfg"
        cfg.mkdir()
        ini = cfg / "test.ini"
        ini.write_text("[BREAKPOINTS]\nauto_load = 0\nauto_save = 0\n"
                       "[UNICARD]\nconnected = 1\nfirmware = uc3-0.38\n"
                       f"sd_root = {sd.as_posix()}\nruntime_check_on_connect = 0\n"
                       "net_cable = 1\nnet_allow_loopback = 1\n", encoding="utf-8")
        saved = {k: os.environ.get(k) for k in ("MZ800EMU_UNICARD_NET", "MZ800EMU_UNICARD_NET_RATE")}
        os.environ["MZ800EMU_UNICARD_NET"] = "offline"
        os.environ["MZ800EMU_UNICARD_NET_RATE"] = "off"
        try:
            emu = PipeEmu(exe, cfg, ini)
        finally:
            for k, v in saved.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v
        try:
            emu.call("pause")
            emu.call("set_speed", {"mode": "max"})
            card = Card(emu)
            card.frames(100)                    # the link and DHCP

            card.cmd(INFO)
            card.status()
            info = card.read(16)
            check(info[9] & 0x02, f"1 INFO flag 0200h ({info.hex()})")
            card.cmd(LISTVOL)
            st = card.status()
            vols = card.read(st[2])
            check(vols == b"sd:\rcloud:\rftp:\r", f"1 LISTVOL: cloud: (the network is up) and ftp: ({vols})")

            card.cmd(FILELIST, b"ftp:/\r")
            card.wait("2 FILELIST ftp:/")
            recs = card.records()
            check(recs == [b"pc/\r0\r", b"bad/\r0\r"], f"2 the servers from ftp.cfg ({recs})")
            card.cmd(FILELIST, b"ftp:/pc\r")
            st = card.status()
            check(st[0] & S_WAIT and not st[0] & S_ERR, f"2 FILELIST ftp:/pc waits in the background ({st})")
            st = card.wait("2 FILELIST ftp:/pc")
            recs = card.records()
            check(sorted(recs) == [b"games/\r0\r", b"readme.txt\r%d\r" % len(README)], f"2 FILELIST ftp:/pc ({recs})")

            card.cmd(OPEN, b"\x01ftp:/pc/readme.txt\r")
            st = card.wait("3 OPEN")
            check(st[0] & S_READ and not st[0] & S_ERR, f"3 OPEN done, a file open for reading ({st})")
            check(card.read(len(README)) == README, "3 readme.txt read through the data port")
            check((sd / "unicard" / "cloud.tmp").read_bytes() == README, "3 /unicard/cloud.tmp holds it")
            card.cmd(CLOSE)
            card.status()

            card.cmd(COPY, b"ftp:/pc/games/game.mzf\r/GAME.MZF\r")
            st = card.wait("4 COPY from ftp:")
            check(not st[0] & S_ERR and (sd / "GAME.MZF").read_bytes() == GAME, f"4 COPY from ftp: to the SD ({st})")
            card.cmd(COPY, b"/UP.TXT\rftp:/pc/up.txt\r")
            st = card.wait("4 COPY to ftp:")
            up = srv_dir / "up.txt"
            check(not st[0] & S_ERR and up.exists() and up.read_bytes() == UP, f"4 COPY from the SD to ftp: ({st})")

            card.cmd(STAT, b"ftp:/pc/up.txt\r")
            st = card.wait("5 STAT")
            fi = card.read(55)
            check(not st[0] & S_ERR and int.from_bytes(fi[0:4], "little") == len(UP) and fi[8] == 0x20,
                  f"5 STAT ftp:/pc/up.txt: its size ({st}, {fi[:12].hex()})")
            card.cmd(STAT, b"ftp:/pc/none.txt\r")
            st = card.wait("5 STAT missing")
            check(st[0] & S_ERR and st[2] == 6 and st[3] == 4, f"5 STAT of a missing name: FatFs 4 ({st})")

            card.cmd(MKDIR, b"ftp:/pc/newdir\r")
            st = card.wait("6 MKDIR")
            check(not st[0] & S_ERR and (srv_dir / "newdir").is_dir(), f"6 MKDIR on the server ({st})")
            card.cmd(RENAME, b"ftp:/pc/up.txt\rftp:/pc/up2.txt\r")
            st = card.wait("6 RENAME")
            check(not st[0] & S_ERR and (srv_dir / "up2.txt").exists() and not up.exists(), f"6 RENAME ({st})")
            card.cmd(UNLINK, b"ftp:/pc/up2.txt\r")
            st = card.wait("6 UNLINK")
            check(not st[0] & S_ERR and not (srv_dir / "up2.txt").exists(), f"6 UNLINK a file ({st})")
            card.cmd(UNLINK, b"ftp:/pc/newdir\r")
            st = card.wait("6 UNLINK a directory")
            check(not st[0] & S_ERR and not (srv_dir / "newdir").exists(), f"6 UNLINK a directory (RMD) ({st})")

            card.cmd(FILELIST, b"ftp:/bad\r")
            st = card.wait("7 FILELIST ftp:/bad")
            check(st[0] & S_ERR and st[2] == 7 and st[3] == 8, f"7 the login refused: error 7, code 8 ({st})")
        finally:
            emu.close()
    finally:
        srv.terminate()
        srv.wait()


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    exe = _find_exe()
    try:
        with tempfile.TemporaryDirectory(prefix="mz-uc-038-ftp-") as td:
            run(exe, Path(td))
    except TestFailure as e:
        print(f"FAIL: {e}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
