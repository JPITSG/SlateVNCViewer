"""Connects the test probe to other people's VNC servers and compares every pixel.

Usage: interop.py PROBE SERVERS [NAME ...]
SERVERS is a folder with unpacked server packages, one folder each: tiger, tight, real4, x11vnc.
It needs Xvfb, xterm and ImageMagick. A server that is missing is skipped.
"""
import atexit
import ctypes
import os
import re
import shutil
import subprocess as sp
import sys
import tempfile
import threading
import time
from pathlib import Path

PROBE, ROOT = sys.argv[1], Path(sys.argv[2])
WANTED = sys.argv[3:]
WORK = Path(tempfile.mkdtemp(prefix="slate-interop-"))
SIZE = "1024x768"
failures = []


class Probe:
    def __init__(self, port, *options):
        self.lines, self.condition = [], threading.Condition()
        self.process = sp.Popen([PROBE, f"127.0.0.1::{port}", *options], stdin=sp.PIPE, stdout=sp.PIPE, text=True)
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.process.stdout:
            with self.condition:
                self.lines.append(line.rstrip("\n"))
                self.condition.notify_all()

    def wait(self, pattern, seconds=8):
        deadline = time.time() + seconds
        with self.condition:
            while True:
                for line in self.lines:
                    if re.search(pattern, line):
                        return line
                if self.process.poll() is not None and not self.condition.wait(0.2):
                    raise RuntimeError(f"probe ended while waiting for {pattern}: {self.lines[-3:]}")
                left = deadline - time.time()
                if left <= 0:
                    raise RuntimeError(f"no {pattern}: {self.lines[-3:]}")
                self.condition.wait(min(left, 0.2))

    def say(self, text):
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def settle(self, quiet=0.4, limit=6):
        """Waits until no more updates arrive."""
        end, count = time.time() + limit, -1
        while time.time() < end:
            now = len(self.lines)
            if now == count:
                return
            count = now
            time.sleep(quiet)

    def close(self):
        try:
            self.say("quit")
            self.process.wait(3)
        except Exception:
            self.process.kill()


def x(display, *command, **more):
    return sp.run(command, env={**os.environ, "DISPLAY": f":{display}"}, timeout=20, check=True,
                  stdout=sp.DEVNULL, stderr=sp.DEVNULL, **more)


def paint(display, picture):
    """Makes a picture the background of the X server's root window."""
    lib = ctypes.CDLL("libX11.so.6")
    for name in ("XOpenDisplay", "XDefaultRootWindow", "XDefaultVisual", "XCreatePixmap", "XCreateImage", "XCreateGC"):
        getattr(lib, name).restype = ctypes.c_void_p
    p, n, i, u = ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_uint
    d = p(lib.XOpenDisplay(f":{display}".encode()))
    if not d.value:
        raise RuntimeError(f"cannot open display :{display}")
    root, (w, h) = n(lib.XDefaultRootWindow(d)), picture.size
    data = ctypes.create_string_buffer(picture.convert("RGB").tobytes("raw", "BGRX"))
    image = p(lib.XCreateImage(d, p(lib.XDefaultVisual(d, 0)), u(24), i(2), i(0), data, u(w), u(h), i(32), i(0)))
    pixmap = n(lib.XCreatePixmap(d, root, u(w), u(h), u(24)))
    gc = p(lib.XCreateGC(d, pixmap, n(0), None))
    lib.XPutImage(d, pixmap, gc, image, i(0), i(0), i(0), i(0), u(w), u(h))
    lib.XSetWindowBackgroundPixmap(d, root, pixmap)
    lib.XClearWindow(d, root)
    lib.XSync(d, i(0))
    lib.XCloseDisplay(d)


running = []


def stop_all():
    for child in running:
        if child.poll() is None:
            child.kill()


atexit.register(stop_all)


class Server:
    """An X server with a picture and a terminal on it."""

    def __init__(self, display, command, port, env=None, vnc=None):
        self.display, self.port, self.children = display, port, []
        log = open(WORK / f"{display}.log", "w")
        environment = {**os.environ, "HOME": str(WORK), **(env or {})}
        self.children.append(sp.Popen([*command, "-ac"], stdout=log, stderr=log, env=environment))
        running.extend(self.children)
        for _ in range(60):
            if Path(f"/tmp/.X11-unix/X{display}").exists():
                break
            time.sleep(0.1)
        time.sleep(0.3)
        paint(display, picture)
        self.children.append(sp.Popen(
            ["xterm", "-geometry", "80x20+500+60", "-cr", "white", "-bg", "#102030", "-fg", "#d0e0f0", "-e",
             "ls --color=always -la /usr/bin | head -60; read x"],
            env={**environment, "DISPLAY": f":{display}"}, stdout=log, stderr=log))
        if vnc:
            self.children.append(sp.Popen(vnc, stdout=log, stderr=log, env=environment))
        running.extend(self.children)
        time.sleep(1.2)

    def close(self):
        for child in reversed(self.children):
            child.terminate()
        for child in self.children:
            try:
                child.wait(3)
            except sp.TimeoutExpired:
                child.kill()


def compare(display, probe, exact=True):
    probe.say(f"save {WORK / f'{display}.ppm'}")
    probe.wait("^saved")
    x(display, "import", "-window", "root", str(WORK / f"{display}-want.ppm"))
    result = sp.run(["compare", "-metric", "AE" if exact else "PSNR", WORK / f"{display}-want.ppm",
                     WORK / f"{display}.ppm", "null:"], stderr=sp.PIPE, text=True)
    return result.stderr.strip()


def check(name, server, options, expect="", exact=True, least=30.0, uses=""):
    started = time.time()
    probe = Probe(server.port, "quiet", *options)
    try:
        connected = probe.wait("^connected")
        if expect not in connected:
            raise RuntimeError(f"expected {expect} in {connected}")
        # Some servers draw the pointer into the picture until this viewer moves it.
        probe.say("move 9 9 0")
        probe.settle()
        probe.say("move 3 3 0")
        probe.settle()
        time.sleep(0.8)
        difference = compare(server.display, probe, exact)
        good = difference.split(" ")[0] == "0" if exact else difference == "inf" or float(difference) > least
        probe.say("stats")
        stats = probe.wait("^stats")
        encoding = re.search(r"encoding=(\w+)", stats)[1]
        good = good and uses in ("", encoding)
        detail = f"{'difference' if exact else 'PSNR'} {difference}, {encoding}, {connected[10:]}"
    except Exception as error:
        good, detail = False, str(error)
    probe.close()
    print(f"{'ok  ' if good else 'FAIL'} {name:<34} {detail}  ({time.time() - started:.1f} s)", flush=True)
    if not good:
        failures.append(name)


def available(name, file):
    path = ROOT / name / file
    if WANTED and name not in WANTED:
        return None
    if not path.exists():
        print(f"skip {name}: no {path.name}")
        return None
    return str(path)


def encodings(label, server, options, names):
    codes = {"Raw": 0, "Tight": 7, "ZRLE": 16, "Zlib": 6, "Hextile": 5, "CoRRE": 4, "RRE": 2}
    for name in names:
        # Old servers send a part as Raw if RRE would make it larger.
        check(f"{label} {name}", server, [*options, "quality=1", f"encoding={codes[name]}"],
              uses="" if name == "RRE" else name)


def tiger():
    server = available("tiger", "usr/bin/Xvnc")
    if not server:
        return
    folder = Path(server).parent
    secret = WORK / "tiger.pass"
    secret.write_bytes(sp.run([str(folder / "vncpasswd"), "-f"], input=b"secret12\n", stdout=sp.PIPE).stdout)
    sp.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=tiger.test",
            "-keyout", WORK / "x.key", "-out", WORK / "x.crt"], check=True, stderr=sp.DEVNULL)
    sp.run(["openssl", "genrsa", "-out", WORK / "rsa.key", "2048"], check=True, stderr=sp.DEVNULL)

    def start(display, types):
        return Server(display, [server, f":{display}", "-geometry", SIZE, "-depth", "24", "-rfbport", str(5900 + display),
                                "-SecurityTypes", types, "-PasswordFile", str(secret), "-X509Key", str(WORK / "x.key"),
                                "-X509Cert", str(WORK / "x.crt"), "-RSAKey", str(WORK / "rsa.key"),
                                "-localhost"], 5900 + display)
    password = ["password=secret12"]
    s = start(81, "VncAuth,None")
    encodings("TigerVNC", s, password, ["Tight", "ZRLE", "Hextile", "RRE", "Raw"])
    check("TigerVNC JPEG", s, password, exact=False)
    check("TigerVNC 16-bit color", s, [*password, "quality=1", "colors=1"], exact=False, least=25)
    check("TigerVNC 8-bit color", s, [*password, "quality=1", "colors=2"], exact=False, least=12)
    s.close()
    for types, expect in [("TLSVnc", "TLSv1.2"), ("X509Vnc", "TLSv1"), ("TLSNone", "TLSv1.2"), ("X509None", "TLSv1"),
                          ("RA2", "RSA-AES 128"), ("RA2_256", "RSA-AES 256"), ("RA2ne", "RSA-AES"),
                          ("RA2ne_256", "RSA-AES")]:
        s = start(82, types)
        check(f"TigerVNC {types}", s, [*password, "user=root", "quality=1"], expect)
        s.close()


def tight():
    server = available("tight", "usr/bin/Xtightvnc")
    if not server:
        return
    secret = WORK / "tight.pass"
    sp.run([str(Path(server).with_name("tightvncpasswd")), "-f"], input=b"secret12\n", stdout=open(secret, "wb"))
    s = Server(83, [server, ":83", "-geometry", SIZE, "-depth", "24", "-rfbport", "5983", "-rfbauth", str(secret)], 5983)
    encodings("TightVNC", s, ["password=secret12"], ["Tight", "Zlib", "Hextile", "CoRRE", "RRE", "Raw"])
    check("TightVNC JPEG", s, ["password=secret12"], exact=False)
    s.close()


def real4():
    server = available("real4", "usr/bin/Xvnc4")
    if not server:
        return
    secret = WORK / "real.pass"
    sp.run([str(Path(server).with_name("vnc4passwd")), str(secret)], input=b"secret12\nsecret12\n",
           stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    if not secret.exists():
        shutil.copy(WORK / "tiger.pass", secret)
    s = Server(84, [server, ":84", "-geometry", SIZE, "-depth", "24", "-rfbport", "5984", "-PasswordFile", str(secret)],
               5984)
    encodings("RealVNC 4", s, ["password=secret12"], ["ZRLE", "Hextile", "RRE", "Raw"])
    s.close()


def x11vnc():
    server = available("x11vnc", "usr/bin/x11vnc")
    if not server:
        return
    libraries = {"LD_LIBRARY_PATH": str(ROOT / "x11vnc/usr/lib/x86_64-linux-gnu")}
    s = Server(85, ["Xvfb", ":85", "-screen", "0", SIZE + "x24"], 5985, libraries,
               [server, "-display", ":85", "-rfbport", "5985", "-passwd", "secret12", "-forever", "-shared",
                "-nocursor", "-noxdamage"])
    encodings("x11vnc", s, ["password=secret12"], ["Tight", "ZRLE", "Zlib", "Hextile", "Raw"])
    s.close()
    # Without this, the server's own library refuses encryption without a certificate.
    settings = WORK / "openssl.cnf"
    settings.write_text("openssl_conf = a\n[a]\nssl_conf = b\n[b]\nsystem_default = c\n[c]\n"
                        "CipherString = DEFAULT@SECLEVEL=0\n")
    libraries["OPENSSL_CONF"] = str(settings)
    for label, expect, options in [("X509Vnc", "TLSv1", ["-vencrypt", "force", "-anontls", "never"]),
                                   ("TLSVnc", "ADH", ["-vencrypt", "nox509:force", "-anontls", "never"]),
                                   ("older TLS", "ADH", ["-vencrypt", "never", "-anontls", "force"])]:
        s = Server(86, ["Xvfb", ":86", "-screen", "0", SIZE + "x24"], 5986, libraries,
                   [server, "-display", ":86", "-rfbport", "5986", "-passwd", "secret12", "-forever", "-shared",
                    "-nocursor", "-noxdamage", "-ssl", "TMP", *options])
        check(f"x11vnc {label}", s, ["password=secret12", "quality=1"], expect)
        s.close()


from PIL import Image  # noqa: E402

picture = Image.new("RGB", (1024, 768))
picture.putdata([((x * y >> 6) & 255, (x ^ y) & 255, (x + 2 * y) >> 3 & 255) if y < 400 else
                 ((x // 32 * 40) & 255, y // 24 * 11 & 255, 90) for y in range(768) for x in range(1024)])


def guarded(test):
    try:
        test()
    except Exception as error:
        print(f"FAIL {test.__name__}: {error}", flush=True)
        failures.append(test.__name__)


threads = [threading.Thread(target=guarded, args=(test,)) for test in (tiger, tight, real4, x11vnc)]
for t in threads:
    t.start()
for t in threads:
    t.join()
if failures:
    print("Failed:", ", ".join(failures), "\nLogs in", WORK)
    sys.exit(1)
shutil.rmtree(WORK)
