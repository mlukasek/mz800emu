#!/usr/bin/env python3
# Copyright (C) 2026 Martin Lukasek. GPL-3.0-or-later.
# From the Unicard Manager 3.0 (github.com/mlukasek/UC-UniMgr, tools/ftpsrv.py), for test_unicard_038_ftp.py.
"""A small FTP server for trying the volume ftp: of the card (the FTP client of the mk3b firmware 0.38,
docs/api.md 4.10) against this PC. Only the Python standard library; one folder, passive mode only.

    python tools/ftpsrv.py [--port 2121] [--user test] [--password test] [--dir work/ftp-hw] [--short NAME]

--short NAME: a STOR of a file of this name keeps a byte less (a broken upload for the manager's size check,
tests/emu/run_ftp.py).

The card then needs /unicard/ftp.cfg with a section, e.g.
    [pc]
    HOST=<the IP of this PC>
    PORT=2121
    USER=test
    PASS=test
Commands: USER, PASS, SYST, FEAT, TYPE, MODE, STRU, PWD, CWD, CDUP, EPSV, PASV, LIST, NLST, RETR, STOR, APPE, SIZE,
MKD, RMD, DELE, RNFR, RNTO, NOOP, QUIT. LIST in the Unix form. Every command is printed (the password as ***).
Windows may ask once to let Python accept connections (the private network).
"""
import argparse
import os
import socket
import socketserver
import threading
import time

ARGS = None


class Session(socketserver.StreamRequestHandler):
    def reply(self, text):
        self.wfile.write((text + '\r\n').encode('latin-1', 'replace'))
        self.wfile.flush()

    def real(self, p):
        """The host path of the FTP path p (relative to cwd), inside the root."""
        p = p.replace('\\', '/')
        full = os.path.normpath(os.path.join(self.cwd, p) if not p.startswith('/') else p).replace('\\', '/')
        if not full.startswith('/'):
            full = '/' + full
        host = os.path.normpath(os.path.join(ARGS.dir, full.lstrip('/')))
        if not os.path.abspath(host).startswith(os.path.abspath(ARGS.dir)):
            return None, None
        return host, full

    def data_conn(self):
        if not self.pasv:
            return None
        self.pasv.settimeout(15)
        try:
            c, _ = self.pasv.accept()
        except OSError:
            c = None
        self.pasv.close()
        self.pasv = None
        return c

    def handle(self):
        self.cwd = '/'
        self.user = None
        self.logged = False
        self.pasv = None
        self.rnfr = None
        self.reply('220 UC-UniMgr test FTP server')
        while True:
            line = self.rfile.readline()
            if not line:
                break
            line = line.decode('latin-1').rstrip('\r\n')
            cmd, _, arg = line.partition(' ')
            cmd = cmd.upper()
            print('%s > %s' % (self.client_address[0], 'PASS ***' if cmd == 'PASS' else line), flush=True)
            try:
                if not self.command(cmd, arg):
                    break
            except OSError as e:
                self.reply('451 %s' % e)

    def command(self, cmd, arg):
        if cmd == 'USER':
            self.user = arg
            self.reply('331 Password required')
        elif cmd == 'PASS':
            self.logged = (self.user == ARGS.user and arg == ARGS.password)
            self.reply('230 Logged in' if self.logged else '530 Login incorrect')
        elif cmd == 'QUIT':
            self.reply('221 Goodbye')
            return False
        elif not self.logged:
            self.reply('530 Not logged in')
        elif cmd in ('SYST',):
            self.reply('215 UNIX Type: L8')
        elif cmd == 'FEAT':
            self.reply('211-Features:\r\n EPSV\r\n PASV\r\n SIZE\r\n211 End')
        elif cmd in ('TYPE', 'MODE', 'STRU', 'NOOP', 'ALLO'):
            self.reply('200 OK')
        elif cmd == 'PWD':
            self.reply('257 "%s" is the current directory' % self.cwd)
        elif cmd in ('CWD', 'CDUP'):
            host, full = self.real('..' if cmd == 'CDUP' else arg)
            if host and os.path.isdir(host):
                self.cwd = full
                self.reply('250 OK')
            else:
                self.reply('550 No such directory')
        elif cmd in ('EPSV', 'PASV'):
            if self.pasv:
                self.pasv.close()
            self.pasv = socket.socket()
            self.pasv.bind((self.connection.getsockname()[0], 0))
            self.pasv.listen(1)
            port = self.pasv.getsockname()[1]
            if cmd == 'EPSV':
                self.reply('229 Entering Extended Passive Mode (|||%d|)' % port)
            else:
                ip = self.connection.getsockname()[0].replace('.', ',')
                self.reply('227 Entering Passive Mode (%s,%d,%d)' % (ip, port >> 8, port & 255))
        elif cmd in ('LIST', 'NLST'):
            host, _ = self.real(arg if arg and not arg.startswith('-') else '.')
            if not host or not os.path.exists(host):
                self.reply('550 No such directory')
                return True
            names = sorted(os.listdir(host)) if os.path.isdir(host) else [os.path.basename(host)]
            base = host if os.path.isdir(host) else os.path.dirname(host)
            out = []
            for n in names:
                st = os.stat(os.path.join(base, n))
                d = os.path.isdir(os.path.join(base, n))
                if cmd == 'NLST':
                    out.append(n)
                else:
                    out.append('%s 1 user group %12d %s %s' % ('drwxr-xr-x' if d else '-rw-r--r--', 0 if d else st.st_size,
                                                             time.strftime('%b %d %H:%M', time.localtime(st.st_mtime)), n))
            self.reply('150 Here comes the listing')
            c = self.data_conn()
            if not c:
                self.reply('425 No data connection')
                return True
            c.sendall(''.join(x + '\r\n' for x in out).encode('latin-1', 'replace'))
            c.close()
            self.reply('226 Directory send OK')
        elif cmd == 'SIZE':
            host, _ = self.real(arg)
            if host and os.path.isfile(host):
                self.reply('213 %d' % os.path.getsize(host))
            else:
                self.reply('550 No such file')
        elif cmd == 'RETR':
            host, _ = self.real(arg)
            if not host or not os.path.isfile(host):
                self.reply('550 No such file')
                return True
            self.reply('150 Opening BINARY mode data connection')
            c = self.data_conn()
            if not c:
                self.reply('425 No data connection')
                return True
            n = 0
            with open(host, 'rb') as f:
                while True:
                    b = f.read(16384)
                    if not b:
                        break
                    c.sendall(b)
                    n += len(b)
            c.close()
            print('   sent %d B' % n, flush=True)     # (the end of a download: the last data in the socket's buffer)
            self.reply('226 Transfer complete')
        elif cmd in ('STOR', 'APPE'):
            host, _ = self.real(arg)
            if not host or not os.path.isdir(os.path.dirname(host)):
                self.reply('553 Could not create file')
                return True
            self.reply('150 Ok to send data')
            c = self.data_conn()
            if not c:
                self.reply('425 No data connection')
                return True
            n = 0
            with open(host, 'ab' if cmd == 'APPE' else 'wb') as f:
                while True:
                    b = c.recv(65536)
                    if not b:
                        break
                    f.write(b)
                    n += len(b)
                if ARGS.short and os.path.basename(host) == ARGS.short and n:
                    f.truncate(f.tell() - 1)
            c.close()
            print('   stored %d B' % n, flush=True)
            self.reply('226 Transfer complete')
        elif cmd == 'MKD':
            host, full = self.real(arg)
            try:
                os.mkdir(host)
                self.reply('257 "%s" created' % full)
            except (OSError, TypeError):
                self.reply('550 Create directory operation failed')
        elif cmd in ('RMD', 'DELE'):
            host, _ = self.real(arg)
            try:
                (os.rmdir if cmd == 'RMD' else os.remove)(host)
                self.reply('250 OK')
            except (OSError, TypeError):
                self.reply('550 Delete operation failed')
        elif cmd == 'RNFR':
            host, _ = self.real(arg)
            if host and os.path.exists(host):
                self.rnfr = host
                self.reply('350 Ready for RNTO')
            else:
                self.reply('550 No such file')
        elif cmd == 'RNTO':
            host, _ = self.real(arg)
            try:
                os.rename(self.rnfr, host)
                self.reply('250 Rename successful')
            except (OSError, TypeError):
                self.reply('550 Rename failed')
            self.rnfr = None
        else:
            self.reply('502 Command not implemented')
        return True


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    global ARGS
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--port', type=int, default=2121)
    ap.add_argument('--user', default='test')
    ap.add_argument('--password', default='test')
    ap.add_argument('--dir', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'work',
                                                  'ftp-hw'))
    ap.add_argument('--short', help='a STOR of a file of this name keeps a byte less (a test)')
    ARGS = ap.parse_args()
    os.makedirs(ARGS.dir, exist_ok=True)
    ips = sorted({a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)})
    print('ftpsrv: %s on port %d (%s), user %s' % (ARGS.dir, ARGS.port, ', '.join(ips), ARGS.user), flush=True)
    with Server(('0.0.0.0', ARGS.port), Session) as s:
        threading.Thread(target=s.serve_forever, daemon=True).start()
        try:
            while True:
                time.sleep(1)
        except KeyboardInterrupt:
            pass


if __name__ == '__main__':
    main()
