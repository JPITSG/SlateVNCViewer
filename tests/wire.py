"""Plays the server for the test probe, one connection per check.

It covers what is hard to find in a server package: old protocol versions, logins for a
Mac and UltraVNC, and each extension by itself. Usage: wire.py PROBE [NAME ...]
"""
import base64
import functools
import hashlib
import os
import random
import re
import socket
import ssl
import struct
import subprocess as sp
import sys
import tempfile
import threading
import time
import zlib
from concurrent.futures import ThreadPoolExecutor

from Crypto.Cipher import AES, DES, PKCS1_v1_5
from Crypto.Hash import SHA256
from Crypto.PublicKey import ECC, RSA
from Crypto.Signature import DSS

PROBE = sys.argv[1]
W, H = 96, 64
FENCE, CU, SIZE, EXTENDED_SIZE = -312, -313, -223, -308
CLIP = struct.unpack(">i", bytes.fromhex("c0a1e5ce"))[0]
NATIVE = struct.pack(">BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)


class Wire:
    """The bytes as they travel. It keeps them, so a check can look for something readable."""

    def __init__(self, connection):
        self.socket, self.traffic = connection, bytearray()

    def send(self, data):
        self.traffic += data
        self.socket.sendall(data)

    def receive(self):
        try:
            data = self.socket.recv(65536)
        except ConnectionResetError:  # It hung up with something of ours left to read.
            data = b""
        self.traffic += data
        return data


class Tls:
    """TLS on top of that, as Python and OpenSSL speak it."""

    def __init__(self, wire, context, early=b""):
        self.wire, self.incoming, self.outgoing = wire, ssl.MemoryBIO(), ssl.MemoryBIO()
        self.incoming.write(early)
        self.tls = context.wrap_bio(self.incoming, self.outgoing, server_side=True)
        self.run(self.tls.do_handshake)

    def run(self, step, *values):
        while True:
            try:
                return step(*values)
            except ssl.SSLWantReadError:
                self.flush()
                data = self.wire.receive()
                if not data:
                    return b""
                self.incoming.write(data)
            except ssl.SSLZeroReturnError:
                return b""
            finally:
                self.flush()

    def flush(self):
        if self.outgoing.pending:
            self.wire.send(self.outgoing.read())

    def send(self, data):
        while data:
            data = data[self.run(self.tls.write, data):]

    def receive(self):
        return self.run(self.tls.read, 65536)


class Sealed:
    """RSA-AES: a length, the encrypted message and its tag, over and over."""

    def __init__(self, wire, read_key, write_key):
        self.wire, self.read_key, self.write_key = wire, read_key, write_key
        self.reads = self.writes = 0
        self.data = b""

    def seal(self, data):
        head = struct.pack(">H", len(data))
        box = AES.new(self.write_key, AES.MODE_EAX, nonce=self.writes.to_bytes(16, "little"))
        self.writes += 1
        box.update(head)
        return head + b"".join(box.encrypt_and_digest(data))

    def send(self, data):
        self.wire.send(b"".join(self.seal(data[i:i + 8192]) for i in range(0, len(data), 8192)))

    def receive(self):
        while len(self.data) < 2 or len(self.data) < 18 + int.from_bytes(self.data[:2], "big"):
            part = self.wire.receive()
            if not part:
                return part
            self.data += part
        size = int.from_bytes(self.data[:2], "big")
        box = AES.new(self.read_key, AES.MODE_EAX, nonce=self.reads.to_bytes(16, "little"))
        self.reads += 1
        box.update(self.data[:2])
        plain = box.decrypt_and_verify(self.data[2:2 + size], self.data[2 + size:18 + size])
        self.data = self.data[18 + size:]
        return plain


class Peer:
    """The server's end of one connection, and the probe's output."""

    def __init__(self, *options):
        with socket.create_server(("127.0.0.1", 0)) as listener:
            listener.settimeout(10)
            port = listener.getsockname()[1]
            self.probe = sp.Popen([PROBE, f"127.0.0.1::{port}", *options], stdin=sp.PIPE, stdout=sp.PIPE, text=True)
            self.socket = listener.accept()[0]
        self.socket.settimeout(10)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.wire = self.raw = Wire(self.socket)
        self.pending = b""
        self.lines, self.condition, self.cursor = [], threading.Condition(), 0
        threading.Thread(target=self.follow, daemon=True).start()

    def follow(self):
        for line in self.probe.stdout:
            with self.condition:
                self.lines.append(line.rstrip("\n"))
                self.condition.notify_all()

    def expect(self, pattern):
        """Waits for a line after the last one that was expected."""
        with self.condition:
            deadline = time.time() + 8
            while True:
                for i in range(self.cursor, len(self.lines)):
                    if re.search(pattern, self.lines[i]):
                        self.cursor = i + 1
                        return self.lines[i]
                assert time.time() < deadline, f"no {pattern!r} in {self.lines[-6:]}"
                self.condition.wait(0.2)

    def say(self, text):
        self.probe.stdin.write(text + "\n")
        self.probe.stdin.flush()

    def send(self, form, *values):
        self.wire.send(form if isinstance(form, bytes) else struct.pack(">" + form, *values))

    def read(self, count):
        while len(self.pending) < count:
            part = self.wire.receive()
            assert part, f"the probe hung up: {self.lines[-4:]}"
            self.pending += part
        data, self.pending = self.pending[:count], self.pending[count:]
        return data

    def get(self, form):
        values = struct.unpack(">" + form, self.read(struct.calcsize(">" + form)))
        return values[0] if len(values) == 1 else values

    def message(self):
        """Reads one message from the viewer."""
        kind = self.get("B")
        if kind == 0:
            return kind, self.read(19)[3:]
        if kind == 2:
            count = self.get("xH")
            return kind, list(struct.unpack(f">{count}i", self.read(4 * count)))
        if kind == 3:
            return kind, self.get("BHHHH")
        if kind == 4:
            return kind, self.get("BxxI")
        if kind == 5:
            mask, x, y = self.get("BHH")
            return kind, (mask, x, y, self.get("B") if mask & 128 else 0)
        if kind == 6:
            size = self.get("xxxi")
            return kind, (size, self.read(abs(size)))
        if kind == 150:
            return kind, self.get("BHHHH")
        if kind == 248:
            flags, size = self.get("xxxIB")
            return kind, (flags, self.read(size))
        if kind == 250:
            return kind, self.get("xBB")
        if kind == 251:
            w, h, count = self.get("xHHBx")
            return kind, (w, h, [self.get("IHHHHI") for _ in range(count)])
        if kind == 255:
            return kind, self.get("BHII")
        raise AssertionError(f"unknown message {kind}")

    def until(self, wanted, test=lambda value: True):
        while True:
            kind, value = self.message()
            if kind == wanted and test(value):
                return value

    def key(self):
        """The next key, by its name or with a scan code."""
        while True:
            kind, value = self.message()
            if kind in (4, 255):
                return value

    def version(self, text="RFB 003.008\n"):
        self.send(text.encode())
        return self.read(12)

    def open(self, encodings=(), shared=1, pixel_format=NATIVE):
        """Signs the probe in without a password and finishes the setup."""
        assert self.version() == b"RFB 003.008\n"
        self.send("BB", 1, 1)
        assert self.get("B") == 1
        self.send("I", 0)
        return self.start(pixel_format)

    def start(self, pixel_format=NATIVE):
        assert self.get("B") == 1
        self.send(struct.pack(">HH", W, H) + pixel_format + struct.pack(">I", 4) + b"test")
        self.offered = self.until(2)
        self.expect("^connected")
        return self.until(3)

    def update(self, *rectangles, count=None):
        self.send(struct.pack(">BxH", 0, len(rectangles) if count is None else count) + b"".join(rectangles))

    def encrypt(self, context):
        self.wire, self.pending = Tls(self.wire, context, self.pending), b""

    def picture(self):
        name = tempfile.mktemp(prefix="slate-wire-")
        self.say("save " + name)
        self.expect("^saved")
        with open(name, "rb") as file:
            header = file.readline().split()
            data = file.read()
        os.remove(name)
        return int(header[1]), int(header[2]), data

    def close(self):
        self.socket.close()
        try:
            self.probe.stdin.close()
            self.probe.wait(5)
        except Exception:
            self.probe.kill()


def rectangle(x, y, w, h, encoding, data=b""):
    return struct.pack(">HHHHi", x, y, w, h, encoding) + data


def flood(p, data):
    """Sends more than the viewer takes before it hangs up."""
    try:
        p.socket.sendall(data)
    except OSError:
        pass


def solid(color, w=W, h=H, x=0, y=0):
    return rectangle(x, y, w, h, 0, struct.pack("<I", color) * (w * h))


def rgb(color, count=W * H):
    return struct.pack(">I", color)[1:] * count


def vnc_key(data):
    return bytes(int(f"{b:08b}"[::-1], 2) for b in data)


def vnc_answer(challenge, password):
    return DES.new(vnc_key(password.ljust(8, b"\0")[:8]), DES.MODE_ECB).encrypt(challenge)


def der(tag, *parts):
    body = b"".join(parts)
    size = len(body).to_bytes(2, "big").lstrip(b"\0")
    return bytes([tag]) + (size if len(body) < 128 else bytes([128 + len(size)]) + size) + body


def once(function):
    """Keeps the result. The checks run side by side and have to agree on it."""
    guard, cached = threading.Lock(), functools.lru_cache(None)(function)

    def call():
        with guard:
            return cached()
    return call


@once
def certificate():
    """A new key with a certificate that it signed itself, and the pin that the viewer should show."""
    key = ECC.generate(curve="P-256")
    public = key.public_key().export_key(format="DER")
    method = der(0x30, bytes.fromhex("06082a8648ce3d040302"))
    who = der(0x30, der(0x31, der(0x30, bytes.fromhex("0603550403"), der(0x0C, b"wire.test"))))
    valid = der(0x30, der(0x17, b"200101000000Z"), der(0x17, b"400101000000Z"))
    facts = der(0x30, der(2, b"\1"), method, who, valid, who, public)
    signature = DSS.new(key, "fips-186-3", "der").sign(SHA256.new(facts))
    whole = der(0x30, facts, method, der(3, b"\0", signature))
    pem = key.export_key(format="PEM") + "\n" + ssl.DER_cert_to_PEM_cert(whole)
    return pem, base64.b64encode(hashlib.sha256(public).digest()).decode()


def tls(version=ssl.TLSVersion.TLSv1_3):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    with tempfile.NamedTemporaryFile("w", suffix=".pem") as file:
        file.write(certificate()[0])
        file.flush()
        context.load_cert_chain(file.name)
    context.minimum_version = context.maximum_version = version
    return context


def anonymous_tls():
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.set_ciphers("AECDH-AES256-SHA:@SECLEVEL=0")
    return context


checks = {}


def check(options=()):
    def add(function):
        checks[function.__name__] = (function, options)
        return function
    return add


# Versions and logins

@check(["password=secret12"])
def version_3_3(p):
    assert p.version("RFB 003.003\n") == b"RFB 003.003\n"
    challenge = os.urandom(16)
    p.send(struct.pack(">I", 2) + challenge)
    assert p.read(16) == vnc_answer(challenge, b"secret12")
    p.send("I", 0)
    p.start()


@check()
def version_3_3_open(p):
    p.version("RFB 003.003\n")
    p.send("I", 1)  # The setup follows without a result.
    p.start()


@check()
def version_3_7_open(p):
    assert p.version("RFB 003.007\n") == b"RFB 003.007\n"
    p.send("BB", 1, 1)
    assert p.get("B") == 1
    p.start()


@check(["user=ann", "password=apple pie with cream"])
def mac(p):
    assert p.version("RFB 003.889\n") == b"RFB 003.008\n"
    p.send("5B", 4, 30, 33, 36, 35)
    assert p.get("B") == 30
    prime = int("FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DDEF9519B3"
                "CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7EDEE386BFB5A89"
                "9FA5AE9F24117C4B1FE649286651ECE65381FFFFFFFFFFFFFFFF", 16)
    secret = int.from_bytes(os.urandom(120), "big")
    p.send(struct.pack(">HH", 2, 128) + prime.to_bytes(128, "big") + pow(2, secret, prime).to_bytes(128, "big"))
    sealed, theirs = p.read(128), int.from_bytes(p.read(128), "big")
    key = hashlib.md5(pow(theirs, secret, prime).to_bytes(128, "big")).digest()
    plain = AES.new(key, AES.MODE_ECB).decrypt(sealed)
    assert plain[:4] == b"ann\0" and plain[64:85] == b"apple pie with cream\0"
    p.send("I", 0)
    p.start()


@check(["user=DOMAIN\\ann", "password=a longer password"])
def ultravnc_windows_login(p):
    p.version()
    p.send("BB", 1, 113)
    assert p.get("B") == 113
    prime, secret = 0x7FFFFFFFFFFFFFE7, 0x123456789ABCDEF
    p.send("QQQ", 5, prime, pow(5, secret, prime))
    theirs = p.get("Q")
    key = pow(theirs, secret, prime).to_bytes(8, "big")
    user, password = p.read(256), p.read(64)
    assert DES.new(vnc_key(key), DES.MODE_CBC, key).decrypt(user)[:11] == b"DOMAIN\\ann\0"
    assert DES.new(vnc_key(key), DES.MODE_CBC, key).decrypt(password)[:18] == b"a longer password\0"
    p.send("I", 0)
    p.start()


@check(["password=secret12"])
def tight_login(p):
    p.version()
    p.send("BB", 1, 16)
    assert p.get("B") == 16
    p.send(struct.pack(">I", 1) + struct.pack(">I4s8s", 0, b"TGHT", b"NOTUNNEL"))
    assert p.get("I") == 0
    p.send(struct.pack(">II4s8s", 1, 2, b"STDV", b"VNCAUTH_"))
    assert p.get("I") == 2
    challenge = os.urandom(16)
    p.send(challenge)
    assert p.read(16) == vnc_answer(challenge, b"secret12")
    p.send("I", 0)
    assert p.get("B") == 1
    capability = struct.pack(">I4s8s", 1, b"TGHT", b"SOMETHIN")
    p.send(struct.pack(">HH", W, H) + NATIVE + struct.pack(">I", 4) + b"test" + struct.pack(">HHHH", 1, 0, 2, 0) + capability * 3)
    p.until(3)
    p.update(solid(0x123456))
    p.expect("^update")


@check(["user=ann", "password=plain text"])
def plain_login_without_encryption(p):
    p.version()
    p.send("BB", 1, 19)
    assert p.get("B") == 19
    p.send("BB", 0, 2)
    assert p.get("BB") == (0, 2)
    p.send("BBI", 0, 1, 256)
    assert p.get("I") == 256
    assert p.get("II") == (3, 10) and p.read(13) == b"annplain text"
    p.send("I", 0)
    p.start()


@once
def server_key():
    return RSA.generate(1024)


def rsa_aes(p, kind, user, together=False, honest=True):
    """Agrees on keys and returns the name and password that the viewer sends."""
    large = kind in (129, 130)
    hashed, size = (hashlib.sha256, 32) if large else (hashlib.sha1, 16)
    p.version()
    p.send("BB", 1, kind)
    assert p.get("B") == kind
    key = server_key()
    mine = struct.pack(">I", 1024) + key.n.to_bytes(128, "big") + key.e.to_bytes(128, "big")
    p.send(mine)
    theirs = p.read(4 + 256 + 256)
    assert theirs[:4] == struct.pack(">I", 2048)
    modulus, exponent = int.from_bytes(theirs[4:260], "big"), int.from_bytes(theirs[260:], "big")
    client_random = PKCS1_v1_5.new(key).decrypt(p.read(p.get("H")), None)
    server_random = os.urandom(size)
    secret = PKCS1_v1_5.new(RSA.construct((modulus, exponent))).encrypt(server_random)
    secret = struct.pack(">H", len(secret)) + secret
    if not together:
        p.send(secret)
    p.wire = Sealed(p.wire, hashed(server_random + client_random).digest()[:size],
                    hashed(client_random + server_random).digest()[:size])
    proof, question = hashed(mine + theirs).digest(), bytes([1 if user else 2])
    if not honest:
        # Someone on the way showed the viewer another key than the one the server has.
        proof = hashed(theirs + mine).digest()
    if together:
        # The first encrypted messages arrive with the last plain one.
        p.socket.sendall(secret + p.wire.seal(proof) + p.wire.seal(question))
    assert p.read(hashed().digest_size) == hashed(theirs + mine).digest()
    if not together:
        p.send(proof)
        p.send(question)
    if not honest:
        return None
    login = p.read(p.get("B")), p.read(p.get("B"))
    pin = p.expect("^proof ").split()[1]
    assert pin == base64.b64encode(hashlib.sha256(mine).digest()).decode()
    return login


@check(["user=ann", "password=apple pie with cream"])
def rsa_aes_with_name(p):
    assert rsa_aes(p, 129, True) == (b"ann", b"apple pie with cream")
    p.send("I", 0)
    p.start()
    assert "RSA-AES 256" in p.lines[p.cursor - 1]
    p.update(rectangle(0, 0, 512, 256, SIZE))
    p.expect("^size")
    # Messages of any length, in pieces that end anywhere.
    dice = random.Random(5)
    picture = dice.randbytes(512 * 256 * 4) if hasattr(dice, "randbytes") else os.urandom(512 * 256 * 4)
    data = struct.pack(">BxH", 0, 1) + rectangle(0, 0, 512, 256, 0, picture)
    parts, at = [], 0
    for size in [1, 1, 0, 2, 65535, 0, 0, 40000, 17, 65535, 65535] + [9999] * 99:
        parts.append(p.wire.seal(data[at:at + size]))
        at += size
        if at >= len(data):
            break
    data = b"".join(parts)
    while data:
        size = dice.choice([1, 17, 3000, 70000])
        p.socket.sendall(data[:size])
        data = data[size:]
        time.sleep(0.001)
    p.expect("^update")
    assert p.picture()[2] == b"".join(picture[i:i + 3][::-1] for i in range(0, len(picture), 4))
    p.say("key 97")
    assert p.until(4) == (1, 97)


@check(["password=apple pie with cream"])
def rsa_aes_message_with_more_than_one_rectangle(p):
    rsa_aes(p, 5, False)
    p.send("I", 0)
    p.start()
    p.update(rectangle(0, 0, 256, 256, SIZE))
    p.expect("^size")
    noise = os.urandom(100 * 256 * 4)
    packed = zlib.compressobj(0)
    packed = packed.compress(noise) + packed.flush(zlib.Z_SYNC_FLUSH)
    rows = b"".join(struct.pack("<I", y * 499) * 256 for y in range(156))
    # The viewer reads the first rectangle straight to its place, and this message goes beyond it.
    p.send(struct.pack(">BxH", 0, 2) + rectangle(0, 0, 256, 100, 6, struct.pack(">I", len(packed))))
    time.sleep(0.05)
    data = packed + rectangle(0, 100, 256, 156, 0, rows)
    p.socket.sendall(b"".join(p.wire.seal(data[i:i + 60000]) for i in range(0, len(data), 60000)))
    p.expect("^update")
    shown = b"".join(noise[i:i + 3][::-1] for i in range(0, len(noise), 4))
    assert p.picture()[2] == shown + b"".join(rgb(y * 499, 256) for y in range(156))


@check(["password=apple pie with cream"])
def rsa_aes_in_one_piece(p):
    assert rsa_aes(p, 5, False, True) == (b"", b"apple pie with cream")
    p.send("I", 0)
    p.start()
    p.update(solid(0x654321))
    p.expect("^update")
    assert p.picture()[2] == rgb(0x654321)


@check(["user=ann", "password=apple pie with cream"])
def replaced_rsa_keys_get_no_password(p):
    rsa_aes(p, 129, True, honest=False)
    assert p.wire.receive() == b""
    p.expect("^ended Someone is interfering with this connection$")


@check(["user=ann", "password=apple pie with cream"])
def changed_rsa_aes_traffic_ends_the_session(p):
    rsa_aes(p, 5, True)
    p.send("I", 0)
    p.start()
    data = bytearray(p.wire.seal(struct.pack(">BxH", 0, 1) + solid(0x123456)))
    data[100] ^= 1
    p.socket.sendall(data)
    p.expect("^ended The encrypted connection was tampered with$")


# Encryption

def vencrypt(p, kind, context=None):
    """Agrees on one of VeNCrypt's types and starts TLS if it has any."""
    p.version()
    p.send("BB", 1, 19)
    assert p.get("B") == 19
    p.send("BB", 0, 2)
    assert p.get("BB") == (0, 2)
    p.send("BBI", 0, 1, kind)
    assert p.get("I") == kind
    if context:
        p.send("B", 1)
        p.encrypt(context)


@check(["user=ann", "password=apple pie with cream"])
def vencrypt_inside_itself_ends_the_session(p):
    p.version()
    p.send("BB", 1, 19)
    # The only kind is VeNCrypt again. Following that would never end.
    p.send(struct.pack(">BBBBI", 0, 2, 0, 1, 19) * 9)
    p.expect("^ended The server offers no usable encryption$")
    assert p.read(3) == bytes([19, 0, 2]) and p.wire.receive() == b""


def plain_login(p):
    assert p.get("II") == (3, 20) and p.read(23) == b"annapple pie with cream"


def readable(p):
    """Uses the session in both directions and returns what of that someone on the way can read."""
    p.send("I", 0)
    p.start()
    p.update(solid(0x123456))
    p.expect("^update")
    assert p.picture()[2] == rgb(0x123456)
    p.say("key 115")
    p.until(4)
    p.say("copy from the viewer")
    assert p.until(6)[1] == b"from the viewer"
    p.send(struct.pack(">B3xI", 3, 15) + b"from the server")
    p.expect("^clipboard from the server$")
    secrets = {"password": b"apple pie with cream", "picture": struct.pack("<I", 0x123456) * 8,
               "key": struct.pack(">BBxxI", 4, 1, 115), "text": b"from the viewer", "other text": b"from the server"}
    return [name for name, secret in secrets.items() if secret in p.raw.traffic]


@check(["user=ann", "password=apple pie with cream"])
def nothing_is_hidden_without_encryption(p):
    vencrypt(p, 256)
    p.expect("^way open$")
    plain_login(p)
    assert readable(p) == ["password", "picture", "key", "text", "other text"]


def tls_with_certificate(p, version, name):
    vencrypt(p, 262, tls(version))
    # The viewer shows the key before it sends anything else.
    assert p.expect("^proof ") == f"proof {certificate()[1]} 1 wire.test"
    p.expect("^way encrypted proven$")
    plain_login(p)
    assert readable(p) == []
    assert f" | {name} · " in next(line for line in p.lines if line.startswith("connected"))


@check(["user=ann", "password=apple pie with cream"])
def tls_1_3_hides_everything(p):
    tls_with_certificate(p, ssl.TLSVersion.TLSv1_3, "TLSv1.3")


@check(["user=ann", "password=apple pie with cream"])
def tls_1_2_hides_everything(p):
    tls_with_certificate(p, ssl.TLSVersion.TLSv1_2, "TLSv1.2")


@check(["user=ann", "password=apple pie with cream"])
def anonymous_tls_hides_everything(p):
    vencrypt(p, 259, anonymous_tls())
    p.expect("^way encrypted$")
    plain_login(p)
    assert readable(p) == []
    assert not [line for line in p.lines if line.startswith("proof")]  # There is no key to check.


@check(["user=ann", "password=apple pie with cream"])
def broken_tls_gets_no_password(p):
    vencrypt(p, 262)
    p.send("B", 1)
    assert p.read(3)[:2] == b"\x16\x03"  # The viewer starts the handshake.
    p.send(b"This is not TLS")
    p.expect(r"^ended The server and this viewer could not agree on encryption \(.+\)$")
    while p.wire.receive():
        pass
    assert b"apple" not in p.raw.traffic


@check(["user=ann", "password=apple pie with cream", "protection=2"])
def encryption_off_yields_to_a_server_that_insists(p):
    tls_with_certificate(p, ssl.TLSVersion.TLSv1_3, "TLSv1.3")


@check(["password=secret12", "protection=2"])
def encryption_off_prefers_an_open_connection(p):
    p.version()
    p.send("BBBB", 3, 19, 18, 2)
    assert p.get("B") == 2


@check(["password=apple pie with cream"])
def older_anonymous_tls_hides_everything(p):
    p.version()
    p.send("BB", 1, 18)
    assert p.get("B") == 18
    p.encrypt(anonymous_tls())
    p.send("BBBB", 3, 130, 6, 2)  # RSA-AES does not work inside TLS.
    assert p.get("B") == 2
    challenge = os.urandom(16)
    p.send(challenge)
    answer = p.read(16)
    assert answer == vnc_answer(challenge, b"apple pie with cream")
    assert readable(p) == [] and challenge not in p.raw.traffic and answer not in p.raw.traffic


@check(["user=ann", "password=apple pie with cream"])
def rsa_aes_hides_everything(p):
    assert rsa_aes(p, 129, True) == (b"ann", b"apple pie with cream")
    p.expect("^way encrypted proven$")
    assert readable(p) == []


@check(["password=apple pie with cream"])
def rsa_aes_can_hide_the_login_alone(p):
    plain = p.wire
    rsa_aes(p, 130, False)
    p.expect("^way open proven$")
    p.pending, p.wire = p.wire.data, plain
    assert readable(p) == ["picture", "key", "text", "other text"]
    assert " | RSA-AES |  | " in next(line for line in p.lines if line.startswith("connected"))


@check(["user=ann", "password=apple pie with cream", "distrust"])
def refused_key_gets_no_password(p):
    vencrypt(p, 262, tls())
    p.expect("^proof ")
    assert p.wire.receive() == b""
    p.expect("^ended Cancelled$")


@check(["user=ann", "password=apple pie with cream", "distrust"])
def refused_rsa_key_gets_no_password(p):
    p.version()
    p.send("BB", 1, 129)
    assert p.get("B") == 129
    key = server_key()
    p.send(struct.pack(">I", 1024) + key.n.to_bytes(128, "big") + key.e.to_bytes(128, "big"))
    p.expect("^proof ")
    assert p.wire.receive() == b""
    p.expect("^ended Cancelled$")


@check(["password=apple pie with cream", "distrust"])
def refused_open_connection_gets_no_password(p):
    p.version()
    p.send(struct.pack("BBB", 2, 2, 16) + bytes(16))
    assert p.get("B") == 2
    p.expect("^way open$")
    assert p.wire.receive() == b""
    p.expect("^ended Cancelled$")


@check(["user=ann", "password=apple pie with cream", "distrust"])
def refused_anonymous_tls_gets_no_password(p):
    vencrypt(p, 259, anonymous_tls())
    p.expect("^way encrypted$")
    assert p.wire.receive() == b""
    p.expect("^ended Cancelled$")


@check()
def nothing_slips_in_before_encryption(p):
    p.version()
    p.send("BBBB", 1, 19, 0, 2)
    assert p.read(3) == bytes([19, 0, 2])
    p.send("BBI", 0, 1, 260)
    assert p.get("I") == 260
    # Someone on the way adds a login result and a server name to the go-ahead.
    p.send(struct.pack(">BI", 1, 0) + struct.pack(">HH", W, H) + NATIVE + struct.pack(">I", 4) + b"fake")
    try:
        p.encrypt(tls())
    except OSError:
        pass
    assert "before the encryption started" in p.expect("^ended|^connected")


@check(["user=ann", "password=apple pie with cream"])
def changed_traffic_ends_the_session(p):
    vencrypt(p, 262, tls())
    plain_login(p)
    p.send("I", 0)
    p.start()
    p.wire.tls.write(struct.pack(">BxH", 0, 1) + solid(0x123456))
    data = bytearray(p.wire.outgoing.read())
    data[len(data) // 2] ^= 1
    p.socket.sendall(data)
    p.expect("^ended The encrypted connection failed$")


@check(["password=secret12", "protection=1"])
def encryption_required(p):
    p.version()
    p.send("BBB", 2, 2, 1)
    assert "does not offer encryption" in p.expect("^ended")


@check(["password=wrong"])
def wrong_password(p):
    p.version()
    p.send("BB", 1, 2)
    assert p.get("B") == 2
    p.send(bytes(16))
    p.read(16)
    p.send(struct.pack(">II", 1, 7) + b"Not you")
    p.expect("^denied Not you$")


@check()
def refused(p):
    p.version()
    p.send(struct.pack(">BI", 0, 9) + b"Too early")
    p.expect("^denied Too early$")


@check(["ask=typed in"])
def asks_for_password(p):
    p.version()
    p.send("BB", 1, 2)
    p.get("B")
    challenge = os.urandom(16)
    p.send(challenge)
    p.expect("^ask password$")
    assert p.read(16) == vnc_answer(challenge, b"typed in")


@check()
def too_old(p):
    p.send(b"RFB 003.002\n")
    p.expect("^ended This server's protocol version is too old$")


@check()
def unknown_logins(p):
    p.version()
    p.send("BBB", 2, 99, 100)
    p.expect(r"^ended This server only offers logins that are not supported \(types 99, 100\)$")


@check()
def tight_without_login(p):
    p.version()
    p.send("BB", 1, 16)
    assert p.get("B") == 16
    p.send("II", 0, 0)
    p.send("I", 0)
    assert p.get("B") == 1
    p.send(struct.pack(">HH", W, H) + NATIVE + struct.pack(">I", 4) + b"test" + bytes(8))
    p.expect("^connected 3.8 | No password | ")


@check()
def not_a_vnc_server(p):
    p.send(b"HTTP/1.1 400 Bad Request\r\n")
    p.expect("^ended This is not a VNC server")


# Setup and updates

@check()
def setup_in_one_write(p):
    # The usual format needs no message, and the first request asks for everything.
    assert p.open() == (0, 0, 0, W, H)
    assert p.offered[0] == 1 and p.offered[1] == 7 and 0 in p.offered
    assert not [e for e in p.offered if e in (-260, 50)]  # Nothing it could not decode.


@check()
def asks_before_decoding(p):
    p.open()
    # The next request leaves as soon as an update starts, not when it ends.
    p.send(struct.pack(">BxH", 0, 1) + rectangle(0, 0, W, H, 0))
    assert p.until(3) == (1, 0, 0, W, H)
    p.send(rgb(0) * 0 + struct.pack("<I", 0x0A0B0C) * (W * H))
    p.expect("^update")
    assert p.picture() == (W, H, rgb(0x0A0B0C))


@check()
def asks_ahead_far_away(p):
    p.open()
    for i in range(4):
        time.sleep(0.1)  # As if the way to the server and back took that long.
        p.update(solid(i, 8, 8))
        assert p.until(3) == (1, 0, 0, W, H)
    for _ in range(3):  # More requests leave although no update came.
        assert p.until(3) == (1, 0, 0, W, H)
    p.socket.settimeout(0.5)
    seen = 0
    try:
        while p.until(3):
            seen += 1
    except socket.timeout:
        assert seen < 20, seen  # But not without end.


@check()
def asks_once_nearby(p):
    p.open()
    for i in range(50):
        p.update(solid(i, 8, 8))
        assert p.until(3) == (1, 0, 0, W, H)
    p.socket.settimeout(0.3)
    try:
        raise AssertionError(f"another message: {p.message()}")
    except socket.timeout:
        pass


@check(["colors=1"])
def sets_pixel_format(p):
    assert p.version() == b"RFB 003.008\n"
    p.send("BB", 1, 1)
    p.get("B")
    p.send("I", 0)
    p.get("B")
    p.send(struct.pack(">HH", W, H) + NATIVE + struct.pack(">I", 0))
    assert p.until(0)[:4] == bytes([16, 16, 0, 1])
    p.until(3)
    p.update(rectangle(0, 0, W, H, 0, struct.pack("<H", 0xF800) * (W * H)))
    p.expect("^update")
    assert p.picture()[2] == rgb(0xFF0000)


@check()
def big_endian_server(p):
    big = struct.pack(">BBBBHHHBBB3x", 32, 24, 1, 1, 255, 255, 255, 16, 8, 0)
    p.version()
    p.send("BB", 1, 1)
    p.get("B")
    p.send("I", 0)
    p.get("B")
    p.send(struct.pack(">HH", W, H) + big + struct.pack(">I", 0))
    assert p.until(0) == NATIVE


@check()
def last_rectangle_marker(p):
    p.open()
    p.update(solid(0x111111), rectangle(0, 0, 0, 0, -224), count=0xFFFF)
    p.expect("^update")
    assert p.picture()[2] == rgb(0x111111)


@check()
def trle(p):
    p.open()
    # Solid, a palette, the same palette again, plain runs, and indexed runs with the last palette.
    a, b = b"\x01\x02\x03", b"\x04\x05\x06"
    tiles = [b"\x01" + a, b"\x02" + a + b + b"\x55\x55" * 16, b"\x7f" + b"\xff\xff" * 16,
             b"\x80" + a + b"\xfe" + b + b"\x00", b"\x81" + b"\x81\xfe" + b"\x00", b"\x01" + b]
    p.update(rectangle(0, 0, 96, 16, 15, b"".join(tiles)))
    p.expect("^update")
    row = p.picture()[2][:96 * 3]
    one, two = a[::-1], b[::-1]
    assert row[:48] == one * 16 and row[48:96] == (one + two) * 8 and row[96:144] == two * 16
    assert row[144:192] == one * 16 and row[192:240] == two * 16 and row[240:288] == two * 16


@check()
def outside_the_screen(p):
    p.open()
    p.update(rectangle(W - 1, 0, 2, 1, 0, bytes(8)))
    p.expect("^ended The server sent a rectangle outside")


@check()
def empty_rectangles(p):
    """They draw nothing, but their data still belongs to the compression streams."""
    p.open()
    pack = {stream: zlib.compressobj() for stream in ("zlib", "zrle", "tight")}

    def packed(stream, data):
        return pack[stream].compress(data) + pack[stream].flush(zlib.Z_SYNC_FLUSH)

    def long(stream, data):
        data = packed(stream, data)
        return struct.pack(">I", len(data)) + data

    def tight(control, data):
        data = packed("tight", data)
        return control + bytes([len(data) & 127 | 128, len(data) >> 7]) + data

    def empty():
        nothing = struct.pack(">I", 0)
        return [(0, b""), (1, bytes(4)), (2, bytes(8)), (4, bytes(8)), (5, b""), (6, nothing), (6, long("zlib", b"")),
                (7, b"\0"), (7, b"\x80red"), (7, b"\x40\1\1redred"), (7, b"\x40\1\2redredred"), (7, b"\x40\2"),
                (15, b""), (16, nothing), (16, long("zrle", b""))]

    blue = struct.pack("<I", 0x0000FF)
    full = {6: lambda: long("zlib", blue * (W * H)), 7: lambda: tight(b"\0", b"\0\0\xff" * (W * H)),
            16: lambda: long("zrle", (b"\1" + blue[:3]) * 2)}
    for w, h in ((0, 0), (5, 0), (0, 5)):
        for encoding, data in full.items():
            p.update(*(rectangle(1, 1, w, h, *one) for one in empty()), rectangle(0, 0, W, H, encoding, data()))
            p.expect("^update")
            assert p.picture()[2] == rgb(0x0000FF)
            p.update(solid(0))
            p.expect("^update")


@check(["protection=1", "stay"])
def refused_connection_ends(p):
    p.version()
    p.send("BB", 1, 2)  # Only a password, and nothing that encrypts.
    p.expect("^ended .*does not offer encryption")
    assert p.wire.receive() == b"", "the server still waits"


@check()
def unknown_encoding_ends_the_session(p):
    p.open()
    p.update(rectangle(0, 0, 8, 8, 1234))
    p.expect("^ended The server used an encoding that was not offered$")


@check(["quiet"])
def disconnects_in_the_middle_of_hard_work(p):
    p.open()
    w, h = 3840, 2160
    p.update(rectangle(0, 0, w, h, SIZE))
    p.expect("^size")
    # Moves the whole screen by one line for each 16 bytes.
    copies = struct.pack(">BxH", 0, 60000) + rectangle(0, 0, w, h - 1, 1, struct.pack(">HH", 0, 1)) * 60000
    threading.Thread(target=flood, args=(p, copies), daemon=True).start()
    time.sleep(0.2)
    p.say("quit")
    p.probe.wait(5)


@check(["quiet"])
def disconnects_in_the_middle_of_one_rectangle(p):
    p.open()
    w, h = 3840, 2160
    p.update(rectangle(0, 0, w, h, SIZE))
    p.expect("^size")
    # Fills the whole screen for each 12 bytes.
    fills = rectangle(0, 0, w, h, 2, struct.pack(">II", 60000, 0)) + struct.pack(">IHHHH", 1, 0, 0, w, h) * 60000
    threading.Thread(target=flood, args=(p, struct.pack(">BxH", 0, 1) + fills), daemon=True).start()
    time.sleep(0.2)
    p.say("quit")
    p.probe.wait(5)


@check(["stay"])
def broken_connection_ends(p):
    p.open()
    p.send("B", 99)
    p.expect("^ended ")
    p.say("move 1 2 3")  # The window may still send something at that moment.
    p.say("wait 20")
    p.expect("^waited")
    p.socket.settimeout(2)
    while p.wire.receive():
        pass


@check()
def slow_update_appears_early(p):
    p.open()
    p.send(struct.pack(">BxH", 0, 2) + solid(0x222222, W, 32))
    p.expect("^update")  # While the second half is still on its way.
    p.send(solid(0x333333, W, 32, 0, 32))
    p.expect("^update")


@check()
def slow_rectangle_appears_early(p):
    p.open()
    p.update(rectangle(0, 0, W, 256, SIZE))
    p.expect("^size")
    # Four bands of 64 rows that arrive in small pieces without a longer pause.
    colors = [0x102030, 0x405060, 0x708090, 0xA0B0C0]
    raw = [struct.pack("<I", c) * (W * 64) for c in colors]
    tight = [c.to_bytes(3, "big") * (W * 64) for c in colors]
    tiles = [(b"\x00" + c.to_bytes(3, "little") * 4096 + b"\x00" + c.to_bytes(3, "little") * 2048) for c in colors]
    for encoding, bands in ((0, raw), (6, raw), (16, tiles), (7, tight)):
        p.update(solid(0, W, 256))
        p.expect("^update")
        if encoding:
            pack = zlib.compressobj(0)  # Stored, so that every row takes its time.
            bands = [pack.compress(band) + pack.flush(zlib.Z_SYNC_FLUSH) for band in bands]
        size = sum(map(len, bands))
        head = b"" if not encoding else struct.pack(">I", size)
        if encoding == 7:
            head = b"\x01" + bytes([size & 127 | 128, size >> 7 & 127 | 128, size >> 14])
        p.send(struct.pack(">BxH", 0, 1) + rectangle(0, 0, W, 256, encoding, head))
        first = b"".join(bands[:3])
        for i in range(0, len(first), 4096):
            p.send(first[i:i + 4096])
            time.sleep(0.01)
        p.expect("^update")
        width, height, picture = p.picture()
        assert (width, height) == (W, 256)
        assert picture[:3 * W * 64] == rgb(colors[0], W * 64), encoding
        assert picture[-3 * W * 64:] == rgb(0, W * 64), encoding
        p.send(bands[3])
        while p.picture()[2] != b"".join(rgb(c, W * 64) for c in colors):
            p.expect("^update")


@check()
def large_update_gets_prepared(p):
    p.open()
    p.update(rectangle(0, 0, 1024, 512, SIZE))
    p.expect("^size")
    rows = [struct.pack("<I", y * 257) * 1024 for y in range(512)]
    p.send(struct.pack(">BxH", 0, 2) + rectangle(0, 0, 1024, 300, 0) + b"".join(rows[:300]))
    p.expect("^prepared")  # It does not wait for the rest.
    p.send(rectangle(0, 300, 1024, 212, 0) + b"".join(rows[300:]))
    p.expect("^update")
    width, height, picture = p.picture()
    assert (width, height) == (1024, 512)
    assert picture == b"".join((y * 257).to_bytes(3, "big") * 1024 for y in range(512))


@check()
def streaming(p):
    p.open()
    assert {FENCE, CU} <= set(p.offered)
    p.send("B", 150)
    assert p.until(150) == (1, 0, 0, W, H)
    p.update(solid(1))
    p.update(solid(2))
    p.expect("^update")
    p.expect("^update")
    p.say("hide")
    assert p.until(150)[0] == 0
    p.send("B", 150)
    p.say("show")
    assert p.until(150)[0] == 1
    p.update(rectangle(0, 0, 50, 40, SIZE))
    assert p.until(150) == (1, 0, 0, 50, 40)
    p.say("stats")
    assert "pushed=1" in p.expect("^stats")


@check()
def streaming_that_the_server_ends(p):
    p.open()
    p.send("B", 150)
    assert p.until(150)[0] == 1
    p.update(solid(1))
    p.expect("^update")
    p.send("B", 150)
    assert p.until(3) == (1, 0, 0, W, H)  # Back to asking for each update.
    p.update(solid(2))
    assert p.until(3) == (1, 0, 0, W, H)
    p.say("stats")
    p.expect("^stats.* pushed=0 ")


@check()
def fences(p):
    p.open()
    p.send(struct.pack(">B3xIB", 248, 0x80000003, 5) + b"hello")
    assert p.until(248) == (3, b"hello")
    flags, payload = p.until(248)  # The viewer measures the delay the same way.
    assert flags == 0x80000000
    p.send(struct.pack(">B3xIB", 248, 0, len(payload)) + payload)
    # Answers to pings that the viewer never sent, from before time began and from the future.
    for made_up in (bytes(7) + b"\x80", bytes(8), b"\xff" * 8, b"\xff" * 7 + b"\x7f"):
        p.send(struct.pack(">B3xIB", 248, 0, 8) + made_up)
        time.sleep(0.03)
        p.say("stats")
        latency = float(re.search(r"latency=([\d.e+-]+)", p.expect("^stats"))[1])
        assert 0 < latency < 200, latency


@check()
def hidden_viewer_stops_asking(p):
    p.open()
    p.say("hide")
    p.say("wait 50")
    p.expect("^waited")
    p.update(solid(5))
    p.expect("^update")
    p.say("show")
    assert p.until(3) == (1, 0, 0, W, H)


@check()
def repaints_without_the_server(p):
    p.open()
    p.update(solid(0x123456))
    p.expect("^update 1$")
    p.until(3)
    p.say("repaint")
    p.expect("^update 1$")
    p.say("key 115")
    assert p.message() == (4, (1, 115))  # Nothing else went to the server.


@check()
def resizing(p):
    p.open()
    p.update(rectangle(0, 0, 40, 30, SIZE))
    p.expect("^size 40 30$")
    assert p.until(3, lambda r: r[3:] == (40, 30))[0] == 0
    layout = struct.pack(">B3xIHHHHI", 1, 77, 0, 0, 60, 50, 9)
    p.update(rectangle(0, 0, 60, 50, EXTENDED_SIZE, layout))
    p.expect("^abilities")
    p.expect("^size 60 50$")
    p.say("resize 200 100")
    assert p.until(251) == (200, 100, [(77, 0, 0, 200, 100, 9)])
    p.update(rectangle(1, 1, 60, 50, EXTENDED_SIZE, layout))  # The server says no.
    p.expect("^log The server does not let")


# Pointer and keyboard

@check()
def pointer_shapes(p):
    p.open()
    p.update(rectangle(1, 2, 9, 3, -239, bytes(9 * 3 * 4) + b"\xff\x80" * 3))
    p.expect("^cursor 9 3 1 2 ")
    p.update(rectangle(3, 4, 10, 2, -240, bytes(6) + bytes(8)))
    p.expect("^cursor 10 2 3 4 ")
    p.update(rectangle(0, 0, 2, 2, -314, struct.pack(">i", 0) + bytes(16)))
    p.expect("^cursor 2 2 0 0 ")
    p.update(rectangle(5, 6, 4, 4, 0x574D5664, b"\0\0" + bytes(128)))
    p.expect("^cursor 4 4 5 6 ")
    for w, h in ((0, 0), (0, 5), (5, 0)):  # Without a shape there is no pointer.
        for encoding, data in ((-239, b""), (-240, b""), (-314, struct.pack(">i", 0)), (0x574D5664, b"\0\0"),
                               (0x574D5664, b"\1\0")):
            p.update(rectangle(0, 0, w, h, encoding, data))
            p.expect(f"^cursor {w} {h} 0 0$")
    p.update(rectangle(11, 12, 0, 0, -232))
    p.expect("^pointer 11 12$")


@check()
def pointer_colors(p):
    p.open()
    # Every kind of pointer, with a transparent pixel in the middle.
    p.update(rectangle(0, 0, 3, 1, -239, struct.pack("<3I", 0x112233, 0x445566, 0x778899) + b"\xa0"))
    p.expect("^cursor 3 1 0 0 ff112233 00000000 ff778899$")
    p.update(rectangle(0, 0, 3, 1, -240, bytes.fromhex("aabbcc102030") + b"\x80" + b"\xa0"))
    p.expect("^cursor 3 1 0 0 ffaabbcc 00000000 ff102030$")
    # These colors come multiplied by their opacity.
    p.update(rectangle(0, 0, 3, 1, -314, struct.pack(">i", 0) + bytes.fromhex("102030ff" "00000000" "20408080")))
    p.expect("^cursor 3 1 0 0 ff102030 00000000 804080ff$")
    p.update(rectangle(0, 0, 3, 1, 0x574D5664, b"\1\0" + bytes.fromhex("102030ff" "00000000" "20408080")))
    p.expect("^cursor 3 1 0 0 ff102030 00000000 80204080$")
    # A color, the screen below, and the screen below inverted, for which black has to do.
    white = 0xFFFFFF
    p.update(rectangle(0, 0, 3, 1, 0x574D5664, b"\0\0" + struct.pack("<6I", 0, white, white, 0x102030, 0, white)))
    p.expect("^cursor 3 1 0 0 ff102030 00000000 ff000000$")


@check(["colors=1"])
def pointer_with_few_colors(p):
    p.open()
    p.update(rectangle(0, 0, 3, 1, -239, struct.pack("<3H", 0xF800, 0x07E0, 0x001F) + b"\xe0"))
    p.expect("^cursor 3 1 0 0 ffff0000 ff00ff00 ff0000ff$")


@check()
def buttons(p):
    p.open()
    p.say("move 7 8 129")  # Left and Back, which needs the longer message.
    assert p.until(5) == (1, 7, 8, 0)
    p.update(rectangle(0, 0, 0, 0, -316))
    p.say("wait 50")
    p.expect("^waited")
    p.say("move 9 8 385")
    assert p.until(5) == (0x81, 9, 8, 3)


@check()
def pointer_behind_a_busy_line(p):
    p.open()
    for _ in range(8):  # More than the buffers of both sides hold.
        p.say("copy " + "x" * 1000000)
    for i in range(1, 30):
        p.say(f"move {i} {2 * i} 0")
    p.say("wait 50")
    p.expect("^waited")
    # Only the last position leaves, as soon as there is room.
    assert p.until(5) == (0, 29, 58, 0)


@check()
def keys(p):
    p.open()
    p.say("key 97")
    assert p.until(4) == (1, 97) and p.until(4) == (0, 97)


@check()
def scan_codes_and_locks(p):
    p.open()
    p.say("press 97 30")
    assert p.key() == (1, 97)
    p.update(rectangle(0, 0, 0, 0, -258), rectangle(0, 0, 0, 0, -261, b"\5"), solid(1))
    p.expect("^update")
    p.say("stats")
    p.expect("locks=5")
    p.say("press 97 30")  # A key that is down stays with its name until it is up.
    assert p.key() == (1, 97)
    p.say("release 97 30")
    assert p.key() == (0, 97)
    p.say("key 97 30")
    assert p.key() == (0, 1, 97, 30)
    assert p.key() == (0, 0, 97, 30)
    p.say("key 65507 157")
    assert p.key() == (0, 1, 65507, 157)
    assert p.key() == (0, 0, 65507, 157)
    p.say("key 8364")  # A character without a key of its own still goes by its name.
    assert p.key() == (1, 8364)
    p.update(rectangle(0, 0, 0, 0, 0x574D5668, struct.pack(">I", 2)), solid(2))
    p.expect("^update")
    p.say("stats")
    p.expect("locks=2")


@check()
def power(p):
    p.open()
    p.say("power 3")  # Nobody said yet that this works.
    p.say("wait 1")
    p.expect("^waited$")
    p.send("BBBB", 250, 0, 1, 1)
    p.expect("^abilities$")
    p.send("BBBB", 250, 0, 1, 0)  # Nobody asked for anything.
    p.send("B", 2)
    p.expect("^bell$")
    assert not any(line.startswith("log ") for line in p.lines)
    p.say("power 4")
    assert p.until(250) == (1, 4)
    p.send("BBBB", 250, 0, 1, 0)
    p.expect("^log The server refused to restart or shut down$")


@check(["quality=1"])
def quality(p):
    p.open()
    tight, zrle, jpeg = 7, 16, range(-32, -22)
    assert p.offered[:2] == [1, tight] and not set(p.offered) & set(jpeg)
    p.say(f"quality 4 {zrle}")
    offered = p.until(2)
    assert offered[:3] == [1, zrle, tight] and set(offered) & set(jpeg) == {-30}
    assert p.until(3) == (0, 0, 0, W, H)
    p.say("quality 1 0")  # Raw stands alone.
    offered = p.until(2)
    assert [e for e in offered if 0 <= e < 256] == [1, 0]


@check(["viewonly"])
def view_only(p):
    p.open()
    p.say("key 97")
    p.say("move 1 1 1")
    p.say("copy secret")
    p.say("refresh")
    kind, value = p.message()
    while kind == 3 and value[0]:
        kind, value = p.message()
    assert kind == 3 and value[0] == 0


# Clipboard, bell and the rest

@check()
def plain_clipboard(p):
    p.open()
    p.send(struct.pack(">B3xI", 3, 7) + b"caf\xe9\r\nx")
    p.expect("^clipboard café$")
    p.say("copy naïve €")
    assert p.until(6) == (7, "naïve ?".encode("latin-1"))


@check()
def long_clipboard(p):
    p.open()
    p.say("copy " + "x" * (1 << 20))
    assert p.until(6)[0] == 1 << 20
    # Servers hang up if the message is any longer.
    p.say("copy " + "x" * ((1 << 20) + 1))
    p.expect("^too long$")
    p.say("copy short")
    assert p.until(6) == (5, b"short")


@check()
def long_unicode_clipboard(p):
    p.open()
    p.send(struct.pack(">B3xiII", 3, -8, 0x1F000001, 0))
    p.until(6)
    ask = struct.pack(">B3xiI", 3, -4, 1 << 25 | 1)
    p.say("copy " + "long text " * 200000)
    assert p.until(6) == (-4, struct.pack(">I", 1 << 27 | 1))
    p.send(ask)
    size, data = p.until(6)
    assert zlib.decompress(data[4:])[4:] == b"long text " * 200000 + b"\0"
    # The same length, but it does not become smaller.
    p.say("copy " + os.urandom(1000000).hex())
    assert p.until(6) == (-4, struct.pack(">I", 1 << 27 | 1))
    p.send(ask)
    p.expect("^log The text on the clipboard is too long")
    p.say("copy short")
    assert p.until(6) == (-4, struct.pack(">I", 1 << 27 | 1))


@check()
def long_clipboard_waits_for_the_question(p):
    p.open()
    p.send(struct.pack(">B3xiII", 3, -8, 0x1F000001, 20 << 20))
    p.until(6)
    p.say("copy short")
    size, data = p.until(6)
    assert data[:4] == struct.pack(">I", 1 << 28 | 1) and zlib.decompress(data[4:])[4:] == b"short\0"
    # The server would take this without asking, but packing it takes a while.
    p.say("copy " + "long text " * 10000)
    assert p.until(6) == (-4, struct.pack(">I", 1 << 27 | 1))
    p.send(struct.pack(">B3xiI", 3, -4, 1 << 25 | 1))
    size, data = p.until(6)
    assert zlib.decompress(data[4:])[4:] == b"long text " * 10000 + b"\0"


@check()
def unicode_clipboard(p):
    p.open()
    assert CLIP in p.offered
    capabilities = struct.pack(">II", 0x1F000001, 0)
    p.send(struct.pack(">B3xi", 3, -len(capabilities)) + capabilities)
    size, data = p.until(6)
    assert size == -8 and struct.unpack(">I", data[:4])[0] & 0x1F000001 == 0x1F000001
    p.say("copy grün 漢字")
    assert p.until(6) == (-4, struct.pack(">I", 1 << 27 | 1))
    p.send(struct.pack(">B3xiI", 3, -4, 1 << 25 | 1))
    size, data = p.until(6)
    plain = zlib.decompress(data[4:])
    assert data[:4] == struct.pack(">I", 1 << 28 | 1)
    assert plain[4:] == "grün 漢字\0".encode() and struct.unpack(">I", plain[:4])[0] == len(plain) - 4
    p.send(struct.pack(">B3xiI", 3, -4, 1 << 27 | 1))
    assert p.until(6) == (-4, struct.pack(">I", 1 << 25 | 1))
    text = "Ελλάδα\0".encode()
    body = struct.pack(">I", 1 << 28 | 1) + zlib.compress(struct.pack(">I", len(text)) + text)
    p.send(struct.pack(">B3xi", 3, -len(body)) + body)
    p.expect("^clipboard Ελλάδα$")


@check()
def texts_that_are_too_long(p):
    p.open()
    p.send(struct.pack(">B3xiII", 3, -8, 0x1F000001, 0))
    p.until(6)

    def provide(text):  # Repetitive text arrives a thousand times smaller.
        body = struct.pack(">I", 1 << 28 | 1) + zlib.compress(struct.pack(">I", len(text)) + text, 9)
        p.send(struct.pack(">B3xi", 3, -len(body)) + body)

    most = 16 << 20
    for size in (3 << 20, most):
        provide((b"0123456789abcdef" * (size // 16 + 1))[:size] + b"\0")
        assert len(p.expect("^clipboard 0123456789abcdef")) == size + len("clipboard ")
    # The session goes on without the ones that are longer.
    provide(b"x" * (most + 1) + b"\0")
    p.expect("^log The text on the server's clipboard is too long$")
    p.send(struct.pack(">B3xi", 3, most + 1) + b"x" * (most + 1))
    p.expect("^log The text on the server's clipboard is too long$")
    p.send(struct.pack(">B3xi", 3, 5) + b"short")
    p.expect("^clipboard short$")


@check()
def other_messages(p):
    p.open()
    p.send(struct.pack(">BxHH", 1, 0, 2) + bytes(12))  # A palette nobody asked for.
    p.send("B", 2)
    p.expect("^bell$")
    p.update(rectangle(0, 0, 0, 0, -307, struct.pack(">I", 3) + b"new"))
    p.expect("^name new$")
    p.send("BBBB", 250, 0, 1, 1)
    p.expect("^abilities$")
    p.send("B", 99)
    p.expect("^ended The server sent an unknown message")


def run(name):
    function, options = checks[name]
    started, peer = time.time(), None
    try:
        peer = Peer(*options)
        function(peer)
        assert "leftover password" not in peer.lines, "the password stayed in memory"
        return f"ok   {name} ({time.time() - started:.2f} s)", True
    except Exception as error:
        return f"FAIL {name}: {type(error).__name__} {error} {peer.lines[-3:] if peer else ''}", False
    finally:
        if peer:
            peer.close()


names = sys.argv[2:] or list(checks)
with ThreadPoolExecutor(8) as pool:
    results = list(pool.map(run, names))
for line, _ in results:
    print(line)
sys.exit(not all(good for _, good in results))
