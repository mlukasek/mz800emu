#!/usr/bin/env python3
"""E2E test: zápisy Unicardu na SD kartu ukončí osu historie (řez unicard_sd).

Krok zpět zápis na SD kartu (adresář hostitele) nevrátí, proto každý takový
zápis osu historie ukončí (replay.h, replay_hist_note_cut). Upstream to dělá
u souborových operací repozitáře (zápis, MKDIR, UNLINK, RENAME, UTIME,
CHMOD); tady příkazy, které zapisují jinudy:

  MOUNT 10h     jednotka 7 (SASI): zapíše /unicard/sasi.cfg
  SETCONFIG 99h zapíše /unicard/unicard.cfg
  COPY 9Ah      zapíše cíl kopie (kopie na pozadí, program čeká na konec)

Pro každý příkaz: reset v pauze (osa začne důvodem reset), program na Z80
pošle příkaz na porty 50h/51h a počká na stav bez IN_PROGRESS; osa pak
začíná důvodem unicard_sd, soubor na SD je zapsaný a krok zpět se zastaví
na začátku osy (za zápis nevede).

Jen MZ-800 (uc3 v0.37). Binárka v kořeni repa nebo v ``MZ_EMU_DIR``.
Výstup anglicky. Exit code: 0 = PASS, 1 = FAIL, 77 = SKIP (žádná binárka).
"""

import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402 - úklid spuštěných procesů
import test_gdg_cksw as h  # noqa: E402 - _find_exe
import tt_programs  # noqa: E402
from test_cmt_snapshot import PipeEmu, TestFailure, check  # noqa: E402
from test_step_back import step_back  # noqa: E402

CMD, DATA = 0x50, 0x51
ORG = 0x3000


def card_program(cmd, params):
    """Program: příkaz a parametry na porty karty, čekání na stav bez bitu 6, pak JR $."""
    code = bytes([0x3E, cmd, 0xD3, CMD])                    # LD A,cmd / OUT (50h),A
    for b in params:
        code += bytes([0x3E, b, 0xD3, DATA])                # LD A,b / OUT (51h),A
    code += bytes([0x3E, 0x03, 0xD3, CMD,                   # wait: STSR
                   0xDB, CMD,                               #       IN A,(50h): stavový bajt 0
                   0xE6, 0x40,                              #       AND 40h (IN_PROGRESS)
                   0x20, 0xF6,                              #       JR NZ,wait
                   0x18, 0xFE])                             # JR $
    return {"name": "card", "blocks": [(ORG, code.hex())], "pc": ORG}


def hist(emu):
    return emu.call("history_info")["history"]


def scenario(emu, sd):
    emu.call("pause")
    tt_programs.load(emu, tt_programs.LOOP)
    emu.call("run", {"frames": 3}, timeout=60)
    check(hist(emu)["active"], "the history runs")

    cases = [
        ("MOUNT 10h, unit 7", 0x10, bytes([7]) + b"x.img\r", sd / "unicard" / "sasi.cfg"),
        ("SETCONFIG 99h", 0x99, b"MZ800\rTEST\r1\r", sd / "unicard" / "unicard.cfg"),
        ("COPY 9Ah", 0x9A, b"a.txt\rb.txt\r", sd / "b.txt"),
    ]
    for what, cmd, params, path in cases:
        emu.call("reset", {"on_history_change": "truncate"})   # po kroku zpět je stroj v minulosti osy
        emu.call("run", {"frames": 1}, timeout=60)
        emu.call("pause")
        check(hist(emu)["begin_reason"] == "reset", f"{what}: a reset in a pause cuts ({hist(emu)['begin_reason']})")
        tt_programs.load(emu, card_program(cmd, params))
        emu.call("run", {"frames": 3}, timeout=60)
        h_now = hist(emu)
        check(h_now["begin_reason"] == "unicard_sd", f"{what}: the write to the SD card cuts ({h_now['begin_reason']})")
        check(path.is_file(), f"{what}: {path.relative_to(sd).as_posix()} written")
        r = step_back(emu, 3 * 70000)
        check(r.get("stop_reason") == "history_begin",
              f"{what}: step back stops at the cut ({r.get('stop_reason')})")
    data = (sd / "b.txt").read_bytes()
    check(data == (sd / "a.txt").read_bytes(), f"COPY 9Ah: the copy is complete ({len(data)} B)")


def main():
    emu_test_proc.install(deadline_s=180)
    exe = h._find_exe("mz800emu")
    if exe is None:
        print("SKIP: mz800emu binary not found")
        return 77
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
                       f"sd_root = {sd}\nruntime_check_on_connect = 0\n", encoding="utf-8")
        try:
            emu = PipeEmu(exe, cfg, ini)
            try:
                emu.call("set_speed", {"mode": "max"})
                scenario(emu, sd)
            finally:
                emu.close()
        except TestFailure as e:
            print(f"FAIL: {e}")
            return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
