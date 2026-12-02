#!/usr/bin/env python3
"""E2E test: svazek cloud: Unicardu uc3 v0.37 přes skutečnou síť (HTTP, MCP pipe).

Bez složky cloudu (MZ800EMU_UNICARD_CLOUD, [UNICARD] cloud_dir) bere emulátor
cloud: ze serveru jako karta: CLOUDHOST v /unicard/network.cfg (tady HTTP
server tohoto testu na 127.0.0.1), jinak api.mzpico.com. Server napodobí
api.mzpico.com: /list?path= vrací JSON (složky, soubory s velikostí), soubor
z /download?path= posílá chunked a přitom s Content-Length (délka celého
chunked těla), jiný soubor obyčejně s Content-Length.

Porty se řídí přes MCP io_write/io_read jako program na MZ:
  - GETCONFIG STATUS: CLOUD=WAIT, po požadavku OK;
  - FILELIST cloud:/ a cloud:/games: text FILELIST (složky s '/', velikosti,
    jméno s diakritikou v UTF-8 jako na kartě), cesta v URL procentově;
  - COPY cloud:/games/demo.mzf -> demo.mzf (chunked s Content-Length) a
    cloud:/readme.txt -> readme.txt: soubor na SD kartě shodný se serverem;
  - chybějící soubor: chyba 7 (cloud), kód 3 (FAILED), cíl na SD není;
  - MZF kratší než jeho hlavička: chyba 7, kód 7 (INVALID), cíl smazaný;
  - server nedostupný (zavřený port): chyba 7, kód 3 (FAILED).

Jen MZ-800 (uc3 v0.37). Binárka v kořeni repa nebo v ``MZ_EMU_DIR``.
Výstup anglicky. Exit code: 0 = PASS, 1 = FAIL, 77 = SKIP (žádná binárka).
"""

import http.server
import json
import os
import socket
import sys
import shutil
import tempfile
import threading
import urllib.parse
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import emu_test_proc  # noqa: E402 - úklid spuštěných procesů
import test_gdg_cksw as h  # noqa: E402 - _find_exe, TestFailure, check
from test_unicard_net import CMD, DATA, Machine  # noqa: E402

DEMO = bytes([0x01]) + b"DEMO\r" + bytes(12) + (100).to_bytes(2, "little") + bytes(108) + bytes(range(100))
SHORT = DEMO[:128 + 40]                     # hlavička slibuje 100 B těla, přijde 40
README = "Hello from the cloud\r\n".encode() * 50    # ne šestnáctková číslice napřed: karta takové tělo bere jako chunked
FILES = {"/games/demo.mzf": DEMO, "/readme.txt": README, "/games/short.mzf": SHORT}
LISTS = {
    "/": {"path": "/", "folders": ["games", "Česká"], "files": [{"name": "readme.txt", "size": len(README)}]},
    "/games": {"path": "/games", "folders": [], "files": [{"name": "demo.mzf", "size": len(DEMO)},
                                                           {"name": "short.mzf", "size": len(DEMO)}]},
}


class CloudHandler(http.server.BaseHTTPRequestHandler):
    """api.mzpico.com: /list a /download, Connection: close."""

    protocol_version = "HTTP/1.1"
    paths = []

    def log_message(self, *args):
        pass

    def _send(self, code, body, chunked_with_length=False):
        self.send_response(code)
        if chunked_with_length:             # jako api.mzpico.com: chunked tělo, Content-Length jeho celé délky
            raw = b""
            for i in range(0, len(body), 64):
                part = body[i:i + 64]
                raw += b"%x\r\n" % len(part) + part + b"\r\n"
            raw += b"0\r\n\r\n"
            body = raw
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        q = urllib.parse.parse_qs(u.query)
        path = q.get("path", [""])[0]
        CloudHandler.paths.append(self.path)
        if u.path == "/list" and path in LISTS:
            self._send(200, json.dumps(LISTS[path], ensure_ascii=True).encode())
        elif u.path == "/download" and path in FILES:
            self._send(200, FILES[path], chunked_with_length=path.endswith(".mzf"))
        else:
            self._send(404, b"not found")


def status4(m):
    """Stavové bajty 0-3 (bajt 2 chyba, bajt 3 CLOUD_ERR_*)."""
    m.out(CMD, 0x03)
    return [m.inp(CMD) for _ in range(4)]


def stream(m):
    """Výstup příkazu, dokud stav ukazuje proud (bit 2)."""
    out = bytearray()
    while m.status() & 0x04 and len(out) < 65536:
        out.append(m.inp(DATA))
    return bytes(out)


def cloud_state(m):
    r = m.cmd(0x92, b"STATUS\r")
    h.check(not isinstance(r, int), f"GETCONFIG STATUS ({r})")
    data = stream(m)
    for i in range(0, len(data) - 79, 80):
        if data[i:i + 16].rstrip(b"\0") == b"CLOUD":
            return data[i + 16:i + 80].rstrip(b"\0").decode()
    return None


def scenario(exe, tmp, port):
    m = Machine(exe, tmp, "cloud", network_cfg=f"CLOUDHOST = 127.0.0.1:{port}\r\n")
    try:
        sd = tmp / "sd_cloud"
        info = m.cmd(0x95, n_out=16)
        h.check(info[3] & 0x01 == 0x01, "INFO: the cloud available (over the network)")
        h.check(cloud_state(m) == "WAIT", "STATUS CLOUD=WAIT before any answer")

        r = m.cmd(0x42, b"cloud:/\r")
        h.check(not isinstance(r, int), f"FILELIST cloud:/ ({r})")
        text = stream(m)
        want = ("games/\r0\r" + "Česká/\r0\r" + f"readme.txt\r{len(README)}\r").encode("utf-8")
        h.check(text == want, f"FILELIST cloud:/ as the card ({text!r})")
        h.check(any(p.startswith("/list?path=/") for p in CloudHandler.paths), "the request /list?path=/")
        h.check(cloud_state(m) == "OK", "STATUS CLOUD=OK after an answer")

        r = m.cmd(0x42, b"cloud:/games\r")
        h.check(not isinstance(r, int), f"FILELIST cloud:/games ({r})")
        text = stream(m)
        h.check(text == f"demo.mzf\r{len(DEMO)}\rshort.mzf\r{len(DEMO)}\r".encode(), f"FILELIST cloud:/games ({text!r})")

        r = m.cmd(0x9A, b"cloud:/games/demo.mzf\rdemo.mzf\r")
        h.check(not isinstance(r, int), f"COPY cloud:/games/demo.mzf ({r})")
        got = (sd / "demo.mzf").read_bytes() if (sd / "demo.mzf").is_file() else None
        h.check(got == DEMO, f"COPY: demo.mzf (chunked with Content-Length) as on the server ({len(got or b'')} B)")

        r = m.cmd(0x9A, b"cloud:/readme.txt\rreadme.txt\r")
        h.check(not isinstance(r, int), f"COPY cloud:/readme.txt ({r})")
        got = (sd / "readme.txt").read_bytes() if (sd / "readme.txt").is_file() else None
        h.check(got == README, f"COPY: readme.txt (Content-Length) as on the server ({len(got or b'')} B)")

        r = m.cmd(0x9A, b"cloud:/none.mzf\rnone.mzf\r")
        s = status4(m)
        h.check(r == 7 and s[3] == 3 and not (sd / "none.mzf").exists(),
                f"COPY of a missing file: error 7, FAILED, no target ({r}, {s})")

        r = m.cmd(0x9A, b"cloud:/games/short.mzf\rshort.mzf\r")
        s = status4(m)
        h.check(r == 7 and s[3] == 7 and not (sd / "short.mzf").exists(),
                f"COPY of an incomplete MZF: error 7, INVALID, the target deleted ({r}, {s})")
    finally:
        m.close()

    dead = socket.socket()
    dead.bind(("127.0.0.1", 0))
    dead_port = dead.getsockname()[1]
    dead.close()                            # nic tam neposlouchá
    m = Machine(exe, tmp, "cloud_dead", network_cfg=f"CLOUDHOST = 127.0.0.1:{dead_port}\r\n")
    try:
        r = m.cmd(0x42, b"cloud:/\r", wait=20.0)
        s = status4(m)
        h.check(r == 7 and s[3] == 3, f"FILELIST with the server down: error 7, FAILED ({r}, {s})")
    finally:
        m.close()


def main():
    emu_test_proc.install(deadline_s=180)
    exe = h._find_exe("mz800emu")
    if exe is None:
        print("SKIP: mz800emu binary not found")
        return 77
    for k in ("MZ800EMU_UNICARD_CLOUD", "MZ800EMU_UNICARD_CLOUD_NET", "MZ800EMU_UNICARD_CLOUD_STATE"):
        os.environ.pop(k, None)             # bez složky cloudu: síť
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), CloudHandler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    tmp = Path(tempfile.mkdtemp(prefix="unicard_cloud_"))
    try:
        scenario(exe, tmp, srv.server_address[1])
    except h.TestFailure as e:
        print(f"FAIL: {e}")
        return 1
    finally:
        srv.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
