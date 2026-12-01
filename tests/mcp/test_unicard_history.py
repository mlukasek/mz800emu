#!/usr/bin/env python3
"""E2E test: zápisy Unicardu na SD kartu a jeho síť ukončí osu historie.

Krok zpět zápis na SD kartu (adresář hostitele) nevrátí a síť nezopakuje
(odeslaná data vzít zpět nejde, přijatá by při novém průchodu programem
vyšla jinak). Proto takové místo osu historie ukončí (replay.h,
replay_hist_note_cut). Upstream to dělá u souborových operací repozitáře
(zápis, MKDIR, UNLINK, RENAME, UTIME, CHMOD); tady ostatní:

  MOUNT 10h      jednotka 7 (SASI): zapíše /unicard/sasi.cfg   -> unicard_sd
  SETCONFIG 99h  zapíše /unicard/unicard.cfg                    -> unicard_sd
  COPY 9Ah       zapíše cíl kopie (program čeká na konec)        -> unicard_sd
  TCPSTATUS 80h, NETSTATUS A0h bez spojení: stav se nemění      -> bez řezu
  DNSREQ 88h     jméno (localhost), ne číselná adresa           -> unicard_net
  TCPOPEN 83h    spojení na soket testu (127.0.0.1)             -> unicard_net
  NETCREATE A1h  relay JSON řádky přes TCP na soket testu       -> unicard_net

Pro každý případ: reset v pauze (osa začne důvodem reset), program na Z80
pošle příkazy na porty 50h/51h (a počká na stav bez IN_PROGRESS); osa pak
začíná daným důvodem a krok zpět se zastaví na jejím začátku, nebo (bez
řezu) zůstane osa z resetu.

Jen MZ-800 (uc3 v0.37). Binárka v kořeni repa nebo v ``MZ_EMU_DIR``.
Výstup anglicky. Exit code: 0 = PASS, 1 = FAIL, 77 = SKIP (žádná binárka).
"""

import socket
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402 - úklid spuštěných procesů
import test_gdg_cksw as h  # noqa: E402 - _find_exe
import tt_programs  # noqa: E402
from test_cmt_snapshot import PipeEmu, TestFailure, check  # noqa: E402
from test_step_back import step_back  # noqa: E402

CMD, DATA = 0x50, 0x51
ORG = 0x3000


class Listener:
    """Soket na 127.0.0.1, který jen přijímá spojení (TCPOPEN i relay NET)."""

    def __init__(self):
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.port = self.sock.getsockname()[1]
        self.conns = []
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return
            self.conns.append(c)

    def wait_conns(self, n, wait=5.0):
        deadline = time.time() + wait
        while len(self.conns) < n and time.time() < deadline:
            time.sleep(0.02)
        return len(self.conns)


def card_program(cmds, wait=True):
    """Program: příkazy [(cmd, parametry)] na porty karty, případně čekání na stav bez bitu 6, pak JR $."""
    code = b""
    for cmd, params in cmds:
        code += bytes([0x3E, cmd, 0xD3, CMD])               # LD A,cmd / OUT (50h),A
        for b in params:
            code += bytes([0x3E, b, 0xD3, DATA])            # LD A,b / OUT (51h),A
    if wait:
        code += bytes([0x3E, 0x03, 0xD3, CMD,               # wait: STSR
                       0xDB, CMD,                           #       IN A,(50h): stavový bajt 0
                       0xE6, 0x40,                          #       AND 40h (IN_PROGRESS)
                       0x20, 0xF6])                         #       JR NZ,wait
    code += bytes([0x18, 0xFE])                             # JR $
    return {"name": "card", "blocks": [(ORG, code.hex())], "pc": ORG}


def hist(emu):
    return emu.call("history_info")["history"]


def case(emu, what, cmds, reason, wait=True):
    """Reset v pauze, program s příkazy; osa pak začíná ``reason`` (None = žádný řez)."""
    emu.call("reset", {"on_history_change": "truncate"})   # po kroku zpět je stroj v minulosti osy
    emu.call("run", {"frames": 1}, timeout=60)
    emu.call("pause")
    h0 = hist(emu)
    check(h0["begin_reason"] == "reset", f"{what}: a reset in a pause cuts ({h0['begin_reason']})")
    tt_programs.load(emu, card_program(cmds, wait))
    emu.call("run", {"frames": 3}, timeout=60)
    h1 = hist(emu)
    if reason is None:
        check(h1["begin_reason"] == "reset" and h1["cuts"] == h0["cuts"],
              f"{what}: no cut ({h1['begin_reason']}, {h1['cuts'] - h0['cuts']} new cuts)")
        return
    check(h1["begin_reason"] == reason, f"{what}: cuts with {reason} ({h1['begin_reason']})")
    r = step_back(emu, 3 * 70000)
    check(r.get("stop_reason") == "history_begin", f"{what}: step back stops at the cut ({r.get('stop_reason')})")


def scenario(emu, sd, lst):
    emu.call("pause")
    tt_programs.load(emu, tt_programs.LOOP)
    emu.call("run", {"frames": 3}, timeout=60)
    check(hist(emu)["active"], "the history runs")

    case(emu, "MOUNT 10h, unit 7", [(0x10, bytes([7]) + b"x.img\r")], "unicard_sd")
    check((sd / "unicard" / "sasi.cfg").is_file(), "MOUNT 10h: unicard/sasi.cfg written")
    case(emu, "SETCONFIG 99h", [(0x99, b"MZ800\rTEST\r1\r")], "unicard_sd")
    check((sd / "unicard" / "unicard.cfg").is_file(), "SETCONFIG 99h: unicard/unicard.cfg written")
    case(emu, "COPY 9Ah", [(0x9A, b"a.txt\rb.txt\r")], "unicard_sd")
    data = (sd / "b.txt").read_bytes()
    check(data == (sd / "a.txt").read_bytes(), f"COPY 9Ah: the copy is complete ({len(data)} B)")

    case(emu, "TCPSTATUS 80h and NETSTATUS A0h without a connection", [(0x80, b""), (0xA0, b"")], None)
    case(emu, "DNSREQ 88h of a name", [(0x88, b"localhost\r")], "unicard_net")
    port = bytes([lst.port & 0xFF, lst.port >> 8])
    case(emu, "TCPOPEN 83h", [(0x81, bytes([127, 0, 0, 1])), (0x82, port), (0x83, b"")], "unicard_net")
    check(lst.wait_conns(1) >= 1, "TCPOPEN 83h: the test's socket got the connection")
    create = bytes([0x34, 0x12, 0x02, 0x01, 2, 1, 0]) + bytes(16)    # game, build, slots, bytes, len, settings
    case(emu, "NETCREATE A1h", [(0xA1, create)], "unicard_net", wait=False)   # waits for the relay's answer
    check(lst.wait_conns(2) >= 2, "NETCREATE A1h: the relay link came to the test's socket")


def main():
    emu_test_proc.install(deadline_s=180)
    exe = h._find_exe("mz800emu")
    if exe is None:
        print("SKIP: mz800emu binary not found")
        return 77
    lst = Listener()
    with tempfile.TemporaryDirectory(prefix="unicard_history_") as d:
        tmp = Path(d)
        sd = tmp / "sd"
        (sd / "unicard").mkdir(parents=True)
        (sd / "a.txt").write_bytes(bytes(range(256)) * 4)
        cfg = tmp / "cfg"
        cfg.mkdir()
        ini = cfg / "test.ini"
        ini.write_text("[BREAKPOINTS]\nauto_load = 0\nauto_save = 0\n[REPLAY]\nhistory = ALWAYS\n"
                       "[UNICARD]\nconnected = 1\nfw_version = 1\nuc3_version = v0.37\n"
                       f"sd_root = {sd}\nruntime_check_on_connect = 0\nnet_relay = 127.0.0.1:{lst.port}\n",
                       encoding="utf-8")
        try:
            emu = PipeEmu(exe, cfg, ini)
            try:
                emu.call("set_speed", {"mode": "max"})
                scenario(emu, sd, lst)
            finally:
                emu.close()
        except TestFailure as e:
            print(f"FAIL: {e}")
            return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
