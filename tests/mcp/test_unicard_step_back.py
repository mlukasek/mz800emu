#!/usr/bin/env python3
"""E2E test: krok zpět přes čtení souboru z karty Unicard vrátí i stav karty.

Program na Z80 otevře soubor na SD kartě (OPEN 50h, jen čtení) a čte ho po
bajtu z portu dat 51h do paměti od 4000h, pomalu (asi 100 bajtů za snímek).
Historie má kontrolní bod každý snímek. Po několika snímcích: krok zpět
o pár snímků (zpět za kontrolní bod, který už je po OPEN) a dojetí na
původní čas. Stroj musí být ve stejném stavu jako předtím (otisk stroje,
přečtené bajty = začátek souboru): karta musí po kroku zpět číst soubor od
pozice, kterou měla v tom bodě, ne od té, kam došla.

Kontrolní případ: týž program bez kroku zpět přečte začátek souboru přesně.

Stav 2026-12-01: test PADÁ a proto není v ctest (tests/mcp/CMakeLists.txt).
Snapshot Unicardu (snapshot/handlers/snap_unicard.c) ukládá jen připojení,
verzi firmwaru a pracovní adresář; kontrolní body historie
(snapshot_checkpoint_save) tak nemají otevřený soubor ani pozici v něm.
Po kroku zpět z 510 na 283 přečtených bajtů dá dojetí zpět od bajtu 204
(kontrolní bod) bajty souboru od 510: karta čte dál od pozice, kam došla.
Rozbor a možnosti opravy: UC-UniMgr docs/vyvoj.md, „Krok zpět a stav
Unicardu“. Až stav karty v kontrolním bodu bude, test zařadit do ctest.
Spuštění mimo make: v PATH C:\\msys64\\mingw64\\bin (DLL k exe v kořeni repa).

Jen MZ-800 (uc3). Binárka v kořeni repa nebo v ``MZ_EMU_DIR``.
Výstup anglicky. Exit code: 0 = PASS, 1 = FAIL, 77 = SKIP (žádná binárka).
"""

import base64
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402 - úklid spuštěných procesů
import test_gdg_cksw as h  # noqa: E402 - _find_exe
import tt_programs  # noqa: E402
from test_cmt_snapshot import PipeEmu, TestFailure, check  # noqa: E402
from test_step_back import point, step_back  # noqa: E402

CMD, DATA = 0x50, 0x51
ORG, BUF, COUNT = 0x3000, 0x4000, 768
DATA_FILE = bytes((i * 7 + 3 + (i >> 8)) & 0xFF for i in range(1024))


def reader_program():
    """OPEN data.bin (FA_READ), pak COUNT krát IN A,(51h) do (HL) se zdržením, nakonec JR $."""
    code = bytes([0x3E, 0x50, 0xD3, CMD])                       # LD A,50h / OUT (50h),A: OPEN
    for b in bytes([0x01]) + b"data.bin\r":                      # FA_READ, jméno
        code += bytes([0x3E, b, 0xD3, DATA])
    code += bytes([0x21, BUF & 0xFF, BUF >> 8,                   # LD HL,BUF
                   0x01, COUNT & 0xFF, COUNT >> 8])              # LD BC,COUNT
    loop = len(code)
    code += bytes([0xDB, DATA,                                   # loop: IN A,(51h)
                   0x77,                                         #       LD (HL),A
                   0x23,                                         #       INC HL
                   0x1E, 40,                                     #       LD E,40
                   0x1D,                                         # d:    DEC E
                   0x20, 0xFD,                                   #       JR NZ,d
                   0x0B,                                         #       DEC BC
                   0x78,                                         #       LD A,B
                   0xB1])                                        #       OR C
    code += bytes([0x20, (loop - (len(code) + 2)) & 0xFF])       #       JR NZ,loop
    code += bytes([0x18, 0xFE])                                  # JR $
    return {"name": "reader", "blocks": [(ORG, code.hex())], "pc": ORG}


def mem(emu, addr, n):
    return base64.b64decode(emu.call("mem_read", {"addr": addr, "len": n})["data_b64"])


def read_so_far(emu):
    """Přečtené bajty: od BUF po HL."""
    hl = int(emu.call("get_registers")["HL"])
    return mem(emu, BUF, hl - BUF)


def first_diff(a, b):
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i
    return None if len(a) == len(b) else min(len(a), len(b))


def scenario(emu):
    emu.call("pause")
    tt_programs.load(emu, tt_programs.LOOP)
    emu.call("run", {"frames": 3}, timeout=60)
    check(hist_active(emu), "the history runs")

    tt_programs.load(emu, reader_program())
    emu.call("run", {"frames": 5}, timeout=60)
    got = read_so_far(emu)
    check(100 < len(got) < COUNT, f"the program reads the file over several frames ({len(got)} B in 5 frames)")
    check(got == DATA_FILE[:len(got)], f"without a step back the bytes are the start of the file ({len(got)} B)")

    p_now = point(emu)
    ref = emu.call("machine_hash", {})["parts"]
    t_now = emu.call("history_info")["position"]["t"]
    r = step_back(emu, 20000)                                    # about 2 frames back, after the OPEN
    check(r.get("stop_reason") == "step_back", f"step back 20000 instructions ({r.get('stop_reason')})")
    back = read_so_far(emu)
    check(len(back) < len(got), f"after the step back fewer bytes are read ({len(back)} B)")
    emu.call("run_until_tstate", {"target_ticks": t_now, "timeout_ms": 20000}, timeout=40)
    again = read_so_far(emu)
    d = first_diff(again, DATA_FILE[:len(again)])
    check(d is None, "replayed to the same time the bytes are still the start of the file"
          + ("" if d is None else f" (first difference at byte {d}: {again[d]:02X}h, file {DATA_FILE[d]:02X}h)"))
    p_again = point(emu)
    parts = emu.call("machine_hash", {})["parts"]
    diff_parts = sorted(k for k in set(ref) | set(parts) if ref.get(k) != parts.get(k))
    check(p_again[1] == p_now[1] and p_again[3] == p_now[3],
          f"replayed to the same time the machine is in the same state (differs: {', '.join(diff_parts) or '-'})")


def hist_active(emu):
    return emu.call("history_info")["history"]["active"]


def main():
    emu_test_proc.install(deadline_s=180)
    exe = h._find_exe("mz800emu")
    if exe is None:
        print("SKIP: mz800emu binary not found")
        return 77
    with tempfile.TemporaryDirectory(prefix="unicard_step_back_") as d:
        tmp = Path(d)
        sd = tmp / "sd"
        (sd / "unicard").mkdir(parents=True)
        (sd / "data.bin").write_bytes(DATA_FILE)
        cfg = tmp / "cfg"
        cfg.mkdir()
        ini = cfg / "test.ini"
        ini.write_text("[BREAKPOINTS]\nauto_load = 0\nauto_save = 0\n"
                       "[REPLAY]\nhistory = ALWAYS\nhistory_interval = 1\n"
                       "[UNICARD]\nconnected = 1\nfw_version = 1\n"
                       f"sd_root = {sd}\nruntime_check_on_connect = 0\n", encoding="utf-8")
        try:
            emu = PipeEmu(exe, cfg, ini)
            try:
                emu.call("set_speed", {"mode": "max"})
                scenario(emu)
            finally:
                emu.close()
        except TestFailure as e:
            print(f"FAIL: {e}")
            return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
