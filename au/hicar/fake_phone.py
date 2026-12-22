# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fake HiCar phone for the hicar-probe end-to-end test (au/hicar/test_probe.sh).

    python3 fake_phone.py <port> <scenario> [phone state file] [DMSDP mode]

Scenarios after the car's connectId and the phone's first packet (which asks
for encryption, value 2, like the synthetic OpenHC vector):
  plain      send a plaintext hicarAuth socket request, expect the reject (pair=0)
  encrypt    send an encrypted frame
  close      close the connection
  silent     send nothing more and wait for the car to hang up
  pair       hicarAuth request, expect the accept, connect to the named port and pair
             with the PIN the car hands over (SPEKE + key exchange, the phone's half
             written here from the protocol, independent of the car's C code); then
             ask for business 20 and expect the reject. Saves the phone's identity and
             the car's key to the state file.
  reconnect  the same, but has_pin=false and STS with the saved identity
  wrongpin   pair with a different PIN: the car must answer error 17
  untrusted  has_pin=false although the car does not know the phone: no answer
  noauth     the accept comes, but the phone never connects to the auth port
After pair / reconnect the phone asks for business 20 (DMSDP); the mode says what it expects:
  display    (default) accepted: session negotiation, control connection, OPTIONS, encryption,
             time sync, device info 101 both ways, service request -> display 102, keep-alive
             both ways, then the phone names its HiSight port (module 5)
  nodisplay  the same, but the car declares no display: no 102, no HiSight port
  noconnect  accepted, but the phone never connects
  reject     the car refuses business 20 (dmsdp=0)
  late       like hisight, but the phone waits 2 s after authentication before asking
             (the veth test replaces the car's address in that gap, as the unit's udhcpc does)
  hisight    like display, but the phone really serves HiSight on the port it names: plaintext
             ANNOUNCE, then AES-CTR control (OPTIONS, capability query and selection, SETUP
             trigger), SETUP answered with a video port, PLAY, then 12 synthetic encrypted H.264
             frames (RTP/PES) on the video connection; ends when the car sends TEARDOWN. Writes the
             access units it sent to <state file>.h264 (the car must record the same bytes)
  second     like display, but after authentication the phone opens a second control
             connection (connectId, handshake) and asks for business 20 there; the first
             one stays open and quiet (probe 9.1)
Exit status 0 when the car's frames were as expected.
FAKE_PHONE_HOST (default 127.0.0.1) is the car's address, FAKE_PHONE_IP the phone's own.
"""
import hashlib
import hmac
import json
import os
import socket
import struct
import sys
import threading
import time

PHONE_FIRST = bytes.fromhex(
    "7f8080801b81818105838d3031323334353637383941420085810290db30313233343536373839414243444546303132"
    "333435363738394142434445463031323334353637383941424344454630313233343536373839414243444546262630"
    "26263026264645444342413938373635343332313026263192a7303132333435363738393a3b3c3d3e3f404142434445"
    "464748494a4b4c4d4e4f50515253545556343b")
ENCRYPTED = bytes.fromhex("7f80818a8188a1a2a3a4a5a6a7a89382d20f1f19e2360d99f9b1b4194f14b8522fd49368")
AUTH_REQ_PAYLOAD = bytes.fromhex("838d86938968696361724175746881")   # channel 6, business 19, "hicarAuth", TCP
DMSDP_REQ_PAYLOAD = bytes.fromhex("8389869485") + b"DMSDP" + bytes.fromhex("81")
PHONE_ID = "FFEEDDCCBBAA99887766554433221100FFEEDDCCBBAA99887766554433221100"   # synthetic (OpenHC vectors)

P3072 = int(
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
    "020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
    "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
    "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB"
    "9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"
    "3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33"
    "A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864"
    "D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"
    "08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF", 16)
VERSION = {"currentVersion": "1.0.0", "minVersion": "1.0.0"}


CAR_HOST = os.environ.get("FAKE_PHONE_HOST", "127.0.0.1")
HISIGHT_EXPECTED = os.environ.get("FAKE_PHONE_H264")   # where the hisight mode writes the frames it sent
STREAM_SECONDS = float(os.environ.get("FAKE_PHONE_STREAM_SECONDS", "0"))   # 10.1: keep sending video this long
AUDIO_EXPECTED = os.environ.get("FAKE_PHONE_AAC")     # 10.1: hisight mode also plays audio; payloads written here
PHONE_VERSION = os.environ.get("FAKE_PHONE_VERSION", "P_1")   # "14.x": the car asks for UDP audio
PHONE_IP = os.environ.get("FAKE_PHONE_IP", "127.0.0.1")
AUDIO_PORT = int(os.environ.get("FAKE_PHONE_AUDIO_PORT", "32404"))
KEYS_OUT = os.environ.get("FAKE_PHONE_KEYS_OUT")   # 11: expect keys declared, give an input port, log keys here
AUDIO_LATE = float(os.environ.get("FAKE_PHONE_AUDIO_LATE", "0"))   # 12: more music this long after the first audio
AUDIO_LATE_EXPECTED = os.environ.get("FAKE_PHONE_AUDIO_LATE_OUT")   # 12: the player's expected input
AUDIO_CODEC = os.environ.get("FAKE_PHONE_AUDIO_CODEC", "1")   # 12.1: the Codec the car's audio SETUP must ask for
# 12.2: the first data session brings nothing and is torn down after a second; the car must then ask
# for the next codec (FAKE_PHONE_AUDIO_CODEC) in a second session (DataSessionID 8), which brings
# only the late packets
AUDIO_EMPTY_FIRST = os.environ.get("FAKE_PHONE_AUDIO_EMPTY_FIRST", "")
CAR_MODEL = os.environ.get("FAKE_PHONE_CAR_MODEL", "00048000")   # 13.2: the stick's hicar.conf says 0004CC06
# 14.5: a phone call over HiCar: ask the virtual modem (module 1 type 523); the music / microphone flows
# below then run as the call's modemSpeaker (ServiceType 10) / modemMic (9) instead of speaker1 / mic1
CALL = os.environ.get("FAKE_PHONE_CALL")
CALL_SWAP = [(b"ServiceID: speaker1\r\nServiceType: 3\r\n", b"ServiceID: modemSpeaker\r\nServiceType: 10\r\n"),
             (b"ServiceID: mic1\r\nServiceType: 2\r\n", b"ServiceID: modemMic\r\nServiceType: 9\r\n")]
NAV = os.environ.get("FAKE_PHONE_NAV")                  # 13.2: answer the car's RequestAAData and send navigation records
NAV_RECORDS = [
    {"type": "update", "cardLayout": 1, "navData": {"mPkgName": "com.huawei.maps.app", "mRoadName": "Pacific Hwy",
                                                    "mDistance": "300 m", "mNaviTurnMode": "2", "mCurrentRoadName": "George St"}},
    {"type": "update", "cardLayout": 1, "navData": {"mPkgName": "com.huawei.maps.app", "mRoadName": "太平洋公路",
                                                    "mDistance": "120 m", "mNaviTurnMode": "2", "mCurrentRoadName": "George St"}},
    {"type": "remove", "navData": {"mPkgName": "com.huawei.maps.app"}},
]
MIC = float(os.environ.get("FAKE_PHONE_MIC", "0"))     # 13: seconds into the projection, the phone asks for the car's microphone
MIC_OUT = os.environ.get("FAKE_PHONE_MIC_OUT")
MIC_WINDOWS = int(os.environ.get("FAKE_PHONE_MIC_WINDOWS", "1"))   # 13.2.1: listening windows one after the other, as the real phone does          # 13: the ADTS frames the car sent, written here
RING = float(os.environ.get("FAKE_PHONE_RING", "0"))   # 12.6: seconds into the projection, the phone reports an incoming call (504)
RETURN_CAR = float(os.environ.get("FAKE_PHONE_RETURN_CAR", "0"))   # 14.2: seconds into the projection, the car icon is tapped (103 action 202)

def crc16_arc(data):
    c = 0
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0xA001 if c & 1 else 0)
    return c


def ea(v):
    out = bytearray()
    while v >= 128:
        out.append(v & 127)
        v >>= 7
    out.append(v | 128)
    return bytes(out)


def ea_read(b, p):
    v, shift = 0, 0
    while True:
        x = b[p]
        p += 1
        v |= (x & 127) << shift
        if x & 128:
            return v, p
        shift += 7


def frame(kind, payload):
    body = b"\x7f" + ea(kind) + b"\x80\x80" + ea(len(payload)) + payload
    c = crc16_arc(body)
    return body + bytes([c & 255, c >> 8])


def read_frame(s, timeout=5.0):
    """One plaintext frame from the car: (type, payload)."""
    s.settimeout(timeout)
    buf = b""
    while True:
        chunk = s.recv(4096)
        if not chunk:
            raise EOFError("car closed")
        buf += chunk
        if len(buf) < 5:
            continue
        kind = buf[1] & 127
        n, p = ea_read(buf, 4)
        if len(buf) >= p + n + 2:
            assert buf[2:4] == b"\x80\x80", "car frame not plaintext"
            assert crc16_arc(buf[:p + n]) == buf[p + n] | buf[p + n + 1] << 8, "bad crc from car"
            return kind, buf[p:p + n]


def sock_answer(payload):
    """TLV4 socket answer: (status, port, channel, business, tag, protocol)."""
    assert payload[0] == 0x84, payload.hex()
    n, p = ea_read(payload, 1)
    v = payload[p:p + n]
    st, q = ea_read(v, 0)
    port, q = ea_read(v, q)
    ch, q = ea_read(v, q)
    bus, q = ea_read(v, q)
    tl, q = ea_read(v, q)
    tag = v[q:q + tl]
    proto, q = ea_read(v, q + tl)
    return st, port, ch, bus, tag, proto


# ---- the phone's half of HiChain ---------------------------------------------------------
def hkdf(ikm, salt, info, n):
    prk = hmac.new(salt or bytes(32), ikm, hashlib.sha256).digest()
    out, t, i = b"", b"", 1
    while len(out) < n:
        t = hmac.new(prk, t + info + bytes([i]), hashlib.sha256).digest()
        out += t
        i += 1
    return out[:n]


def seal(key, plain, aad):
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    nonce = os.urandom(12)
    return nonce + AESGCM(key).encrypt(nonce, plain, aad or None)


def unseal(key, blob, aad):
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    return AESGCM(key).decrypt(blob[:12], blob[12:], aad or None)


def pad16(b):
    return (b + bytes(16))[:16]


class Auth:
    """The auth TCP: JSON objects back to back."""

    def __init__(self, port):
        self.s = socket.create_connection((CAR_HOST, port), timeout=10)
        self.buf = b""

    def send(self, op, data):
        msg = json.dumps({"version": PHONE_VERSION, "discover_type": 1, "oper_type": op, "data": data}, separators=(",", ":"))
        self.s.sendall(msg.encode())

    def recv(self):
        depth, q, esc = 0, False, False
        while True:
            for i, c in enumerate(self.buf):
                ch = chr(c)
                if q:
                    if esc: esc = False
                    elif ch == "\\": esc = True
                    elif ch == '"': q = False
                elif ch == '"': q = True
                elif ch in "{[": depth += 1
                elif ch in "}]":
                    depth -= 1
                    if depth == 0:
                        msg, self.buf = self.buf[:i + 1], self.buf[i + 1:]
                        return json.loads(msg)
            depth, q, esc = 0, False, False
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError("car closed the auth connection")
            self.buf += chunk

    def hichain(self, msg):
        self.send(3, json.dumps(msg, separators=(",", ":")))
        r = self.recv()
        assert r["oper_type"] == 3 and r["discover_type"] == 1 and r["version"] == "A_0", r
        return json.loads(r["data"])


def handshake(a, has_pin):
    a.send(1, json.dumps({"deviceId": PHONE_ID, "has_pin": has_pin, "usb_connection": True,
                          "devicename": "FakePhone", "CONNECT_ABILITY_KEY": "2"}))
    r = a.recv()
    assert r["oper_type"] == 1 and r["usb_connection"] is True, r
    info = json.loads(r["data"])
    assert info["CONNECT_ABILITY_KEY"] == "2" and info["CAR_MODE_ID"] == CAR_MODEL and info["CAR_BRAND"] == "Mazda", info
    assert ("pin_code" in r) == has_pin, r
    return r.get("pin_code")


def pair(a, pin, state_file, expect_ok=True):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
    from cryptography.hazmat.primitives import serialization
    raw = dict(encoding=serialization.Encoding.Raw, format=serialization.PublicFormat.Raw)
    r = a.hichain({"message": 1, "payload": {"version": VERSION, "support256mod": True, "operationCode": 1}})
    assert r["message"] == 0x8001, r
    p = r["payload"]
    cc, salt, ce = bytes.fromhex(p["challenge"]), bytes.fromhex(p["salt"]), int(p["epk"], 16)
    base = int.from_bytes(hkdf(pin.encode(), salt, b"hichain_speke_base_info", 32), "big")
    g = pow(base, 2, P3072)
    esk = int.from_bytes(os.urandom(32), "big")
    epk = pow(g, esk, P3072).to_bytes(384, "big")
    shared = pow(ce, esk, P3072).to_bytes(384, "big")
    okm = hkdf(shared, salt, b"hichain_speke_sessionkey_info", 32)
    key, mk = okm[:16], okm[16:] + bytes(16)
    pc = os.urandom(16)
    kcf = hmac.new(mk, pad16(pc) + pad16(cc), hashlib.sha256).digest()
    r = a.hichain({"message": 2, "payload": {"kcfData": kcf.hex().upper(), "challenge": pc.hex().upper(), "epk": epk.hex().upper()}})
    if not expect_ok:
        assert r == {"message": 0x8080, "payload": {"errorCode": 17}}, r
        return
    assert r["message"] == 0x8002, r
    assert bytes.fromhex(r["payload"]["kcfData"]) == hmac.new(mk, pad16(cc) + pad16(pc), hashlib.sha256).digest(), "car proof"
    me = Ed25519PrivateKey.generate()
    info = json.dumps({"authId": PHONE_ID.encode().hex().upper(), "authPk": me.public_key().public_bytes(**raw).hex().upper()}).encode()
    sig = me.sign(hashlib.sha256(pad16(pc) + pad16(cc) + info).digest())
    blob = seal(key, info + sig, b"hichain_exchange_request")
    r = a.hichain({"message": 3, "payload": {"exAuthInfo": blob.hex().upper()}})
    assert r["message"] == 0x8003, r
    plain = unseal(key, bytes.fromhex(r["payload"]["exAuthInfo"]), b"hichain_exchange_response")
    cinfo, csig = plain[:-64], plain[-64:]
    car = json.loads(cinfo)
    car_pk = bytes.fromhex(car["authPk"])
    Ed25519PublicKey.from_public_bytes(car_pk).verify(csig, hashlib.sha256(pad16(cc) + pad16(pc) + cinfo).digest())
    seed = me.private_bytes(encoding=serialization.Encoding.Raw, format=serialization.PrivateFormat.Raw,
                            encryption_algorithm=serialization.NoEncryption())
    with open(state_file, "w") as f:
        json.dump({"seed": seed.hex(), "car_id": bytes.fromhex(car["authId"]).decode(), "car_pk": car_pk.hex()}, f)
    return hkdf(key, salt, b"hichain_return_key", 16)


def sts(a, state_file):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
    from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
    from cryptography.hazmat.primitives import serialization
    raw = dict(encoding=serialization.Encoding.Raw, format=serialization.PublicFormat.Raw)
    st = json.load(open(state_file))
    me = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(st["seed"]))
    car_id, car_pk = st["car_id"].encode(), bytes.fromhex(st["car_pk"])
    x = X25519PrivateKey.generate()
    xpub = x.public_key().public_bytes(**raw)
    pc = os.urandom(16)
    r = a.hichain({"authForm": 0, "message": 17, "payload": {
        "challenge": pc.hex().upper(), "epk": xpub.hex().upper(), "operationCode": 2, "version": VERSION,
        "pkgName": "com.huawei.hicar", "serviceType": b"CarDevice".hex().upper(),
        "peerAuthId": PHONE_ID.encode().hex().upper(), "peerUserType": "1", "keyLength": "16"}})
    assert r["message"] == 0x8011 and r["authForm"] == 0, r
    p = r["payload"]
    assert bytes.fromhex(p["peerAuthId"]) == car_id and p["peerUserType"] == "0", p
    ce, cc, salt = bytes.fromhex(p["epk"]), bytes.fromhex(p["challenge"]), bytes.fromhex(p["salt"])
    k = hkdf(x.exchange(X25519PublicKey.from_public_bytes(ce)), salt, b"hichain_auth_info", 16)
    csig = unseal(k, bytes.fromhex(p["authData"]), pc)
    Ed25519PublicKey.from_public_bytes(car_pk).verify(csig, hashlib.sha256(ce + car_id + xpub + PHONE_ID.encode()).digest())
    sig = me.sign(hashlib.sha256(xpub + PHONE_ID.encode() + ce + car_id).digest())
    r = a.hichain({"authForm": 0, "message": 18, "payload": {"authData": seal(k, sig, cc).hex().upper()}})
    assert r["message"] == 0x8012, r
    assert unseal(k, bytes.fromhex(r["payload"]["authReturn"]), pc) == b"\x00", "auth return"
    return hkdf(k, salt, b"hichain_return_key", 16)


# ---- the phone's half of DMSDP -------------------------------------------------------------
def ctr(key, iv, data):
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    e = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor()
    return e.update(data) + e.finalize()


class Control:
    """DMSDP control connection: flag(1) BE16(len) payload; AB = IV || AES-128-CTR."""

    def __init__(self, port, key):
        self.s = socket.create_connection((CAR_HOST, port), timeout=10)
        self.key, self.buf = key, b""
        self.nav_requests = []   # 13.2: the car's module 1 type 514 records (RequestAAData), taken out of the stream
        self.nav_commands = []
        self.voice_cmds = []     # 14.2: the car's module 1 type 2 records (voice commands), taken out of the stream
        self.hot_keys = []       # 14.8: the car's module 1 type 509 records (HotKeyManager: {"KEYCODE":...})
        self.modem_answers, self.modem_services = [], set()   # 14.5

    def send(self, payload, encrypted=True):
        if CALL and payload[:1] != b"$":
            for a, b in CALL_SWAP: payload = payload.replace(a, b)
        if encrypted:
            iv = os.urandom(16)
            payload = iv + ctr(self.key, iv, payload)
        self.s.sendall(bytes([0xAB if encrypted else 0, len(payload) >> 8, len(payload) & 255]) + payload)

    def record(self, module, typ, data):
        self.send(b"$" + module.to_bytes(4, "big") + (typ & 0xFFFFFFFF).to_bytes(4, "big") + len(data).to_bytes(2, "big") + data)

    def recv(self, timeout=10):
        """(encrypted, plaintext) of the next frame."""
        self.s.settimeout(timeout)
        while True:
            if len(self.buf) >= 3:
                n = self.buf[1] << 8 | self.buf[2]
                if len(self.buf) >= 3 + n:
                    flag, body, self.buf = self.buf[0], self.buf[3:3 + n], self.buf[3 + n:]
                    assert flag in (0, 0xAB), flag
                    plain = ctr(self.key, body[:16], body[16:]) if flag == 0xAB else body
                    if plain[:9] == b"$" + (1).to_bytes(4, "big") + (523).to_bytes(4, "big"):   # 14.5: the virtual modem answer
                        self.modem_answers.append(json.loads(plain[11:11 + int.from_bytes(plain[9:11], "big")]))
                        continue
                    for name in (b"modemMic", b"modemSpeaker"):   # 14.5: the car's call services (102)
                        if b'"serviceId":"' + name + b'"' in plain: self.modem_services.add(name.decode())
                    if CALL and plain[:1] != b"$":
                        for a, b in CALL_SWAP:
                            assert a not in plain, "call: the car answered as %r" % a
                            plain = plain.replace(b, a)
                    if plain[:9] == b"$" + (1).to_bytes(4, "big") + (2).to_bytes(4, "big"):   # 14.2: a voice command
                        self.voice_cmds.append(json.loads(plain[11:11 + int.from_bytes(plain[9:11], "big")]))
                        continue
                    if plain[:9] == b"$" + (1).to_bytes(4, "big") + (509).to_bytes(4, "big"):   # 14.8: a car key
                        self.hot_keys.append(json.loads(plain[11:11 + int.from_bytes(plain[9:11], "big")]))
                        continue
                    if plain[:9] == b"$" + (1).to_bytes(4, "big") + (514).to_bytes(4, "big"):   # 13.2, may come at any time
                        self.nav_requests.append(json.loads(plain[11:11 + int.from_bytes(plain[9:11], "big")]))
                        continue
                    if NAV == "socket" and plain[:9] == struct.pack(">cII", b"$", 1, 17):
                        self.nav_commands.append(json.loads(plain[11:]))
                        continue
                    return flag == 0xAB, plain
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError("car closed the DMSDP control connection")
            self.buf += chunk

    def recv_skip_keepalive(self, timeout=10):
        while True:
            enc, m = self.recv(timeout)
            if not m.startswith(b"GET_PARAMETER * DMSDP/1.0\r\n"):
                return enc, m


def device(cmd, body):
    return ea(cmd) + body


# ---- the phone's half of HiSight (screen projection) -------------------------------------
class HsControl:
    """HiSight control connection: BE32 length || payload; after the encryption choice every
    payload is IV16 || AES-128-CTR with the session key."""

    def __init__(self, conn, key):
        self.s, self.key, self.buf, self.crypto = conn, key, b"", False

    def send(self, text):
        p = text.encode("ascii")
        if self.crypto:
            iv = os.urandom(16)
            p = iv + ctr(self.key, iv, p)
        self.s.sendall(struct.pack(">I", len(p)) + p)

    def recv(self, timeout=10):
        self.s.settimeout(timeout)
        while True:
            if len(self.buf) >= 4:
                n = struct.unpack(">I", self.buf[:4])[0]
                if len(self.buf) >= 4 + n:
                    p, self.buf = self.buf[4:4 + n], self.buf[4 + n:]
                    return ctr(self.key, p[:16], p[16:]).decode("ascii") if self.crypto else p.decode("ascii")
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError("car closed the HiSight control connection")
            self.buf += chunk


def cseq(m):
    for line in m.split("\r\n"):
        if line.lower().startswith("cseq:"):
            return int(line.split(":", 1)[1])
    raise AssertionError("no CSeq in " + m)


def h264_frames(n, first=0):
    """Synthetic access units: SPS + PPS + IDR every 30 frames, P slices between (Annex-B, sizes vary)."""
    out = []
    for i in range(first, first + n):
        body = bytes((i * 7 + k) & 255 for k in range(300 + 211 * (i % 40)))
        if i % 30 == 0:
            out.append(b"\x00\x00\x00\x01\x67\x42\x00\x1e\x95\xa8\x32\x0f" + b"\x00\x00\x00\x01\x68\xce\x3c\x80" +
                       b"\x00\x00\x00\x01\x65" + body)
        else:
            out.append(b"\x00\x00\x00\x01\x41" + body)
    return out


def video_records(key, frames, first=0, seq=100):
    """BE32 length || RTP (version 2, PT 96, marker on a frame's last packet); the RTP payloads of a
    frame make one PES: 00 00 01 E0, BE16 0, 0x84, 0x80 (PTS), 5, PTS, then IV16 || AES-CTR(ES)."""
    out = b""
    for i, es in enumerate(frames, first):
        ts = 3000 * i
        pts = 90000 + ts
        ptsb = bytes([0x21 | ((pts >> 29) & 0x0E), (pts >> 22) & 255, ((pts >> 14) & 0xFE) | 1, (pts >> 7) & 255, ((pts << 1) & 0xFE) | 1])
        iv = os.urandom(16)
        pes = b"\x00\x00\x01\xe0\x00\x00\x84\x80\x05" + ptsb + iv + ctr(key, iv, es)
        for off in range(0, len(pes), 1000):
            part = pes[off:off + 1000]
            last = off + 1000 >= len(pes)
            rtp = bytes([0x80, (0x80 if last else 0) | 96]) + struct.pack(">HII", seq % 65000, ts, 0x12345678) + part
            out += struct.pack(">I", len(rtp)) + rtp
            seq += 1
    return out


def audio_packets(key):
    """AB BE16(len) IV16 AES-CTR(RTP): 40 AAC (ADTS) packets of the music bus (SSRC usage 1,
    bus 8) and one navigation prompt on bus 0 (usage 12) in between. Returns (packets, music payloads)."""
    packets, payloads = [], []
    for i in range(40):
        adts = bytes([0xFF, 0xF1, 0x50, 0x80, 0x0D, 0x7F, 0xFC]) + bytes((i * 13 + k) & 255 for k in range(100))
        rtp = bytes([0x80, 0x80 | 96]) + struct.pack(">HII", 500 + i, 1024 * i, (1 << 16) | 1008) + adts
        iv = os.urandom(16)
        packets.append(b"\xab" + struct.pack(">H", 16 + len(rtp)) + iv + ctr(key, iv, rtp))
        payloads.append(adts)
        if i == 5:
            nav = bytes([0x80, 0x80 | 96]) + struct.pack(">HII", 9, 0, (12 << 16) | 1000) + bytes([0xFF, 0xF1, 0x50, 0x80, 0x0D, 0x7F, 0xFC]) + bytes(50)
            iv = os.urandom(16)
            packets.append(b"\xab" + struct.pack(">H", 16 + len(nav)) + iv + ctr(key, iv, nav))
    return packets, payloads


def late_audio_packets(key):
    """12: 30 music packets the way run 023 had most of them: SSRC 0x000203e9, a 12-byte header
    (00 03 01 01 00 00 00 00 00 04 BE16 frame length) before each ADTS frame. Returns (packets, frames)."""
    packets, frames = [], []
    for i in range(30):
        adts = bytes([0xFF, 0xF1, 0x50, 0x80, 0x0B, 0x7F, 0xFC]) + bytes((i * 7 + k + 1) & 255 for k in range(84))
        if AUDIO_CODEC == "0":                      # 12.1: PCM asked for: raw samples after the same header
            adts = bytes((i * 5 + k + 1) & 255 for k in range(960))
        head = bytes([0, 3, 1, 1, 0, 0, 0, 0, 0, 4]) + struct.pack(">H", len(adts))
        tail = bytes([8, 0, 0, 0]) if AUDIO_CODEC != "0" else b""   # 12.3: car run 025: a 4-byte tail after the frame
        rtp = bytes([0x80, 96]) + struct.pack(">HII", 1000 + i, 1024 * i, 0x000203E9) + head + adts + tail
        iv = os.urandom(16)
        packets.append(b"\xab" + struct.pack(">H", 16 + len(rtp)) + iv + ctr(key, iv, rtp))
        frames.append(adts)
        if os.environ.get("FAKE_PHONE_SPLIT_AUDIO") and i in (4, 5):
            # Real 024 layouts, interleaved with music. Put the expected ADTS frame in its own file.
            ssrc, suffix = (0x45E8, "voice") if i == 4 else (0x103E8, "nav")
            rtp = bytes([0x80, 96]) + struct.pack(">HII", 10 + i, 0, ssrc) + adts
            iv = os.urandom(16)
            packets.append(b"\xab" + struct.pack(">H", 16 + len(rtp)) + iv + ctr(key, iv, rtp))
            with open(f"{AUDIO_LATE_EXPECTED}.{suffix}", "wb") as f:
                f.write(struct.pack(">I", len(adts)) + adts)
    return packets, frames


def send_audio(key, port, tcp, result, only_late=False):
    try:
        packets, payloads = audio_packets(key)
        if only_late:
            packets = []
        late, late_frames = late_audio_packets(key) if AUDIO_LATE else ([], [])
        if tcp:
            a = socket.create_connection((CAR_HOST, port), timeout=10)
            send = a.sendall
        else:
            a = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            send = lambda pk: a.sendto(pk, (CAR_HOST, port))   # noqa: E731
        for pk in packets:
            send(pk)
            time.sleep(0.005)
        if AUDIO_LATE:                              # 12: while the car shows the projection (and plays)
            time.sleep(AUDIO_LATE)
            for pk in late:
                send(pk)
                time.sleep(0.02)
        if tcp:
            time.sleep(0.3)
        a.close()
        if AUDIO_EXPECTED and not only_late:
            with open(AUDIO_EXPECTED, "wb") as f:
                f.write(b"".join(payloads))
        if AUDIO_LATE_EXPECTED:                     # what the car's player should get: BE32 length || frame
            with open(AUDIO_LATE_EXPECTED, "wb") as f:
                f.write(b"".join(struct.pack(">I", len(x)) + x for x in late_frames))
        result["ok"] = True
    except Exception as e:  # noqa: BLE001
        result["error"] = repr(e)


def video_records_count(key, frames):
    """RTP packets video_records() makes for these frames (one per 1000 PES bytes)."""
    return sum((9 + 5 + 16 + len(es) + 999) // 1000 for es in frames)


def key_reader(listener, key, out):
    """11: the phone's input port. Each packet: 00 | 00 | BE16 38 | IV16 || AES-CTR(FF x6 || body);
    the body is action (3 down / 4 up) | BE16 9 | 0 | BE16 keycode | 00 00 | BE32 meta.
    Writes "down 23" lines to out; anything else is written as "BAD ..." (the test fails on it)."""
    with open(out, "w") as f:
        try:
            listener.settimeout(20)
            conn, _ = listener.accept()
            conn.settimeout(30)
            buf = b""
            while True:
                d = conn.recv(4096)
                if not d:
                    break
                buf += d
                while len(buf) >= 4:
                    n = struct.unpack(">H", buf[2:4])[0]
                    if len(buf) < n:
                        break
                    p, buf = buf[:n], buf[n:]
                    if p[:2] != b"\x00\x00" or n != 38:
                        f.write("BAD header %s\n" % p.hex()); f.flush(); continue
                    plain = ctr(key, p[4:20], p[20:])
                    act, blen, zero, code, z2, meta = struct.unpack(">BHBHHI", plain[6:])
                    if plain[:6] != b"\xff" * 6 or act not in (3, 4) or blen != 9 or zero or z2 or meta:
                        f.write("BAD body %s\n" % plain.hex())
                    else:
                        f.write("%s %d\n" % ("down" if act == 3 else "up", code))
                    f.flush()
        except OSError as e:
            f.write("CLOSED %r\n" % e)


def hisight_phone(listener, key, result, expected_file):
    """Serve one HiSight session on listener; result["ok"] / result["error"]."""
    try:
        listener.settimeout(10)
        conn, _ = listener.accept()
        c = HsControl(conn, key)
        m = c.recv()
        assert m.startswith("ANNOUNCE * RTSP/1.0\r\nCSeq: 1\r\n") and m.endswith(
            "\r\n\r\nencrypt_description: encrypt_list=aes128ctr;version=1\r\n"), m
        c.send("RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n")
        c.send("ANNOUNCE * RTSP/1.0\r\nCSeq: 8\r\nContent-Type: text/parameters\r\nContent-Length: 55\r\n\r\n"
               "encrypt_description: encrypt_list=aes128ctr;version=1\r\n")
        m = c.recv()
        assert m.startswith("RTSP/1.0 200 OK\r\nDate: ") and "\r\nCseq: 8\r\n" in m, m
        c.crypto = True
        c.send("OPTIONS * RTSP/1.0\r\nCSeq: 9\r\nRequire: hisight1.1\r\n\r\n")
        m = c.recv()
        assert m.startswith("RTSP/1.0 200 OK\r\n") and "Public: hisight1.1, GET_PARAMETER, SET_PARAMETER\r\n" in m, m
        m = c.recv()
        assert m.startswith("OPTIONS * RTSP/1.0\r\n") and "Require: hisight1.1" in m, m
        c.send("RTSP/1.0 200 OK\r\nCSeq: %d\r\nPublic: hisight1.1\r\n\r\n" % cseq(m))
        q = "his_version\r\nhis_video_formats\r\nhis_audio_codecs\r\nhis_uibc_capability\r\nhis_device_type\r\n"
        c.send("GET_PARAMETER rtsp://192.0.2.1/hisight RTSP/1.0\r\nCSeq: 10\r\nContent-Type: text/parameters\r\n"
               "Content-Length: %d\r\n\r\n%s" % (len(q), q))
        m = c.recv()
        assert m.startswith("RTSP/1.0 200 OK\r\nCseq: 10\r\n"), m
        assert "his_video_formats: codecs 1;fps 30;gop 30;bitrate 2000000;dpi 160;scr-w 800;scr-h 480;width 800;height 480\r\n" in m, m
        keys_cap = "his_uibc_capability: input_category_list=GENERIC;generic_cap_list=left_key_down, left_key_up;\r\n"
        if KEYS_OUT:                                # 11: the car declares keys (the knob) when it shows the projection
            assert keys_cap in m, m
        else:
            assert "his_uibc_capability" not in m, m
        assert "his_device_type: device_type 4;subtype 0;\r\n" in m, m
        sel = "his_video_formats: codecs 1;width 800;height 480;fps 30\r\nhis_audio_codecs: none\r\n"
        if KEYS_OUT:
            sel += keys_cap
        c.send("SET_PARAMETER rtsp://192.0.2.1/hisight RTSP/1.0\r\nCSeq: 11\r\nContent-Type: text/parameters\r\n"
               "Content-Length: %d\r\n\r\n%s" % (len(sel), sel))
        m = c.recv()
        assert m.startswith("RTSP/1.0 200 OK\r\n") and "Cseq: 11\r\n" in m, m
        t = "his_trigger_method: SETUP\r\n"
        c.send("SET_PARAMETER rtsp://192.0.2.1/hisight RTSP/1.0\r\nCSeq: 12\r\nContent-Type: text/parameters\r\n"
               "Content-Length: %d\r\n\r\n%s" % (len(t), t))
        m = c.recv()
        assert m.startswith("RTSP/1.0 200 OK\r\n") and "Cseq: 12\r\n" in m, m
        m = c.recv()
        assert m.startswith("SETUP * RTSP/1.0\r\n") and "Transport: RTP/AVP/UDP;unicast;client_port=0\r\n" in m, m
        vl = socket.socket()
        vl.bind((PHONE_IP if PHONE_IP != "127.0.0.1" else "127.0.0.1", 0))
        vl.listen(1)
        vport = vl.getsockname()[1]
        rport, kth = -1, None
        if KEYS_OUT:                                # 11: the input connection; every key event logged to KEYS_OUT
            rl = socket.socket()
            rl.bind(("127.0.0.1" if PHONE_IP == "127.0.0.1" else PHONE_IP, 0))
            rl.listen(1)
            rport = rl.getsockname()[1]
            kth = threading.Thread(target=key_reader, args=(rl, key, KEYS_OUT), daemon=True)
            kth.start()
        c.send("RTSP/1.0 200 OK\r\nCSeq: %d\r\nTransport: RTP/AVP/TCP;unicast;server_port=%d;remotectl_port=%d\r\n\r\n"
               % (cseq(m), vport, rport))
        vl.settimeout(10)
        v, _ = vl.accept()
        m = c.recv()
        assert m.startswith("PLAY * RTSP/1.0\r\n") and "client_port=-1" in m, m
        c.send("RTSP/1.0 200 OK\r\nCSeq: %d\r\n\r\n" % cseq(m))
        frames = h264_frames(12)
        data = video_records(key, frames)
        for k in range(0, len(data), 700):         # uneven chunks: the car must reassemble
            v.sendall(data[k:k + 700])
            time.sleep(0.005)
        sent = list(frames)
        if STREAM_SECONDS:                          # 10.1: on at 30 fps (the car ends it with TEARDOWN)
            i, t_end = 12, time.time() + STREAM_SECONDS
            seq = 100 + video_records_count(key, frames)
            try:
                while time.time() < t_end:
                    f30 = h264_frames(1, i)
                    v.sendall(video_records(key, f30, i, seq))
                    seq += video_records_count(key, f30)
                    sent += f30
                    i += 1
                    time.sleep(1 / 30)
            except OSError:
                pass
        if expected_file:
            with open(expected_file, "wb") as f:
                f.write(b"".join(sent))
        if not STREAM_SECONDS:
            c.send("GET_PARAMETER rtsp://192.0.2.1/hisight RTSP/1.0\r\nCSeq: 13\r\n\r\n")     # keep-alive
            m = c.recv()
            assert m == "RTSP/1.0 200 OK\r\nCseq: 13\r\n\r\n", m
        if os.environ.get("FAKE_PHONE_LEAVES"):     # 14.1: resident (no time limit): the car shows it until
            result["ok"] = True                     # the phone goes, so the phone ends it (unplugged)
            v.close()
            conn.close()
            return
        m = c.recv(timeout=15)
        assert m.startswith("TEARDOWN  RTSP/1.0\r\nCSeq: "), m
        result["ok"] = True
        v.close()
        conn.close()
    except Exception as e:  # noqa: BLE001 (reported by the main thread)
        result["error"] = repr(e)


def mic_receiver(sock, key, st, stop):
    """13: the car's microphone packets: AB BE16 IV16 AES-CTR(RTP 80 60 seq ts SSRC 1100 | one ADTS
    frame, AAC-LC 48 kHz stereo); sequence +1 and time stamp +1920 (1024 samples at 90 kHz) each."""
    sock.settimeout(0.2)
    out = open(MIC_OUT, "wb") if MIC_OUT else None
    last = None
    while not stop.is_set():
        try:
            p, src = sock.recvfrom(4096)
        except socket.timeout:
            continue
        try:
            assert p[0] == 0xAB and int.from_bytes(p[1:3], "big") == len(p) - 3, p[:8].hex()
            r = ctr(key, p[3:19], p[19:])
            assert r[0] == 0x80 and r[1] == 96 and int.from_bytes(r[8:12], "big") == 1100, r[:12].hex()
            seq, ts = int.from_bytes(r[2:4], "big"), int.from_bytes(r[4:8], "big")
            a = r[12:]
            assert a[0] == 0xFF and a[1] & 0xF6 == 0xF0 and a[2] >> 6 == 1 and (a[2] >> 2) & 15 == 3, a[:7].hex()
            assert ((a[2] & 1) << 2 | a[3] >> 6) == 2 and ((a[3] & 3) << 11 | a[4] << 3 | a[5] >> 5) == len(a), a[:7].hex()
            if st.get("new_window") and last is not None:   # 13.2.1: a new window: the sequence goes on, the clock starts again
                st["new_window"] = False
                assert seq == (last[0] + 1) & 0xFFFF, (last, seq)
                st.setdefault("window_ts", []).append((ts - last[1]) & 0xFFFFFFFF)
            elif last is not None:
                assert seq == (last[0] + 1) & 0xFFFF and ts == (last[1] + 1920) & 0xFFFFFFFF, (last, seq, ts)
            else:
                st["first_ts"] = ts
            last = (seq, ts)
            st["src_port"] = src[1]
            st["packets"] = st.get("packets", 0) + 1
            if out:
                out.write(a)
        except AssertionError as e:
            st["error"] = "mic packet: %s" % e
    if out:
        out.close()


def dmsdp(s, key, mode):
    s.sendall(frame(4, DMSDP_REQ_PAYLOAD))
    kind, payload = read_frame(s)
    st, sport, ch, bus, tag, proto = sock_answer(payload)
    if mode == "reject":
        assert kind == 4 and st == 1 and bus == 20 and tag == b"DMSDP", payload.hex()
        return
    assert kind == 4 and st == 0 and bus == 20 and tag == b"DMSDP" and proto == 1, payload.hex()
    if mode == "noconnect":
        s.settimeout(30)
        try:
            while s.recv(4096):
                pass
        except OSError:
            pass
        return
    # business-20: 7F EA(module 1) EA(16) 16 bytes CRC
    sess = socket.create_connection((CAR_HOST, sport), timeout=10)
    body = b"\x7f\x81\x90" + bytes(16)
    c = crc16_arc(body)
    sess.sendall(body + bytes([c & 255, c >> 8]))
    r = b""
    while len(r) < 21:
        r += sess.recv(64)
    assert r[:4] == b"\x7f\x81\x90\x00" and crc16_arc(r[:19]) == r[19] | r[20] << 8, r.hex()
    cport = r[4] << 8 | r[5]
    ctl = Control(cport, key)
    enc, m = ctl.recv()
    assert not enc and m.startswith(b"OPTIONS * DMSDP/1.0\r\n") and b"CryptoAbility: 222\r\n" in m and b"UdpKA: 0\r\n" in m, m
    ctl.send(b"SET_PARAMETER * DMSDP/1.0\r\nCSeq: 1\r\nCryptoVer: 1\r\nCryptoSwitch: 222\r\nCryptoAlg: aes128-ctr\r\nUdpKA: 0\r\n\r\n",
             encrypted=False)
    enc, m = ctl.recv()
    assert not enc and m.startswith(b"DMSDP/1.0 200 OK\r\nCSeq: 1\r\nCryptoVer: 1\r\nCryptoSwitch: 222\r\n"), m
    ctl.send(b"SET_PARAMETER * DMSDP/1.0\r\nCSeq: 2\r\nTimeServerPort: 40002\r\nTimeUsHigh: 0\r\nTimeUsLow: 123456\r\n\r\n")
    enc, m = ctl.recv()
    assert enc and m == b"DMSDP/1.0 200 OK\r\nCSeq: 2\r\n\r\n", m
    ctl.send(b"GET_PARAMETER * DMSDP/1.0\r\nCSeq: 3\r\n\r\n")
    info = {"deviceId": PHONE_ID, "deviceType": 1, "deviceName": "FakePhone", "localIp": PHONE_IP, "properties": {}}
    ctl.record(3, -1, device(101, json.dumps(info).encode()))
    enc, m = ctl.recv_skip_keepalive()
    assert enc and m[:1] == b"$" and m[1:5] == bytes([0, 0, 0, 3]) and m[11] == 0xE5, m[:16].hex()
    car = json.loads(m[12:])
    assert car["deviceType"] == 4 and car["properties"]["2003"] == CAR_MODEL and car["deviceName"] == "Mazda", car
    assert car["remoteIp"] == PHONE_IP and car["port"] == -1, car
    if mode in ("display", "hisight"):
        assert car["properties"]["1012"] == 800 and car["properties"]["1013"] == 480, car
    else:
        assert [k for k in car["properties"] if k != "5002"] == ["2003"], car
    assert car["properties"].get("5002", True) is True, car   # 13: with the microphone declared
    ctl.record(3, -1, device(104, (0x0027FFFF).to_bytes(4, "big")))
    if CALL:   # 14.5: as HiCar's BluetoothCallImpl right after the session comes up
        ctl.record(1, 523, b'{"service":"virtualModem","subService":"capability","command":0}')
    if mode == "display":
        enc, m = ctl.recv_skip_keepalive()
        assert enc and m[11] == 0xE6, m[:16].hex()
        svc = json.loads(m[12:])
        assert svc["serviceType"] == 8 and svc["serviceId"] == "display1" and svc["properties"]["1009"] == 800, svc
        ctl.record(5, -1, ea(101) + ea(50123))
    if mode == "hisight":
        enc, m = ctl.recv_skip_keepalive()
        assert enc and m[11] == 0xE6, m[:16].hex()
        hl = socket.socket()
        hl.bind((PHONE_IP, 0))
        hl.listen(1)
        result = {}
        th = threading.Thread(target=hisight_phone, args=(hl, key, result, HISIGHT_EXPECTED))
        th.start()
        ctl.record(5, -1, ea(101) + ea(hl.getsockname()[1]))
        n, aud, ath = 5, {}, None
        empty_until = None                            # 12.2: the empty first session's end
        ring_at = time.time() + RING if RING else None   # 12.6
        rtc_at = time.time() + RETURN_CAR if RETURN_CAR else None   # 14.2
        mic, mic_at, mic_sock, mic_th, mic_stop = {"sid": 9, "window": 1}, (time.time() + MIC if MIC else None), None, None, threading.Event()   # 13
        nav_sent = False   # 13.2
        nav_listener = nav_client = None

        def mic_send(cs, extra=b"", body=b"", start=b"SET_PARAMETER * DMSDP/1.0"):
            ctl.send(start + b"\r\nServiceID: mic1\r\nServiceType: 2\r\nDataSessionID: %d\r\nCSeq: %d\r\n" % (mic["sid"], cs) + extra +
                     (b"Content-Length: %d\r\n\r\n" % len(body) + body if body else b"\r\n"))
        if AUDIO_EXPECTED:                            # 10.1: focus, then the speaker data session
            ctl.record(4, 1, b"1")
            body = b"msdp_trigger_method: OPTIONS\r\n"
            ctl.send(b"SET_PARAMETER * DMSDP/1.0\r\nServiceID: speaker1\r\nServiceType: 3\r\nDataSessionID: 7\r\nSimple: 1\r\n"
                     b"ParaAudio: SampleRate=48000;ChannelNum=2;Format=16;Codec=0\r\nCSeq: 30\r\nContent-Type: text/parameters\r\n"
                     b"Content-Length: %d\r\n\r\n" % len(body) + body)
        mic_busy = lambda: MIC and not mic.get("done") and not mic.get("error") and time.time() < mic.get("deadline", time.time() + 1)
        while th.is_alive() or (ath is not None and ath.is_alive()) or empty_until is not None or mic_busy():   # DMSDP keep-alive while projecting
            try:
                enc, m = ctl.recv(timeout=1)
            except socket.timeout:
                m = b""
            while ctl.voice_cmds:   # 14.2: as HiCar's VoiceHotwordManager: 小艺 on / off, its state back (505)
                vc = ctl.voice_cmds.pop(0).get("frontEndInfo")   # 14.7: sb/a.d reads only this object
                if not isinstance(vc, dict):
                    continue   # the APK drops it without a word
                if os.environ.get("FAKE_PHONE_VOICE_OUT"):
                    with open(os.environ["FAKE_PHONE_VOICE_OUT"], "a") as f:
                        f.write("%s %s\n" % (vc.get("intent"), vc.get("wakeType")))
                ctl.record(1, 505, b"{\"voiceState\":%d}" % (1 if vc.get("intent") == "startVoiceRecognize" else 0))
            while ctl.hot_keys:   # 14.8: as HiCar's HotKeyManager (fb/b.c): the KEYCODE string only
                hk = ctl.hot_keys.pop(0)
                if os.environ.get("FAKE_PHONE_HOTKEY_OUT"):
                    with open(os.environ["FAKE_PHONE_HOTKEY_OUT"], "a") as f:
                        f.write("%s\n" % hk.get("KEYCODE"))
            if NAV and ctl.nav_requests and not nav_sent:   # 13.2: grant navigation, then two updates and a remove
                nav_sent = True
                assert ctl.nav_requests[0] == {"RequestAAData": 4}, ctl.nav_requests
                ctl.record(1, 514, json.dumps({"ResponseAAData": 4, "MEDIA": False, "CALL": False, "NAVIGATION": True}).encode())
                if NAV != "socket":
                    for rec in NAV_RECORDS:
                        ctl.record(1, 527, json.dumps(rec, ensure_ascii=False).encode())
            if NAV == "socket" and len(ctl.nav_requests) >= 2 and nav_listener is None:
                assert [c["cmdId"] for c in ctl.nav_commands] == ["2","6"], ctl.nav_commands
                assert ctl.nav_commands[0]["info"]["phoneIp"] == PHONE_IP
                nav_listener = socket.socket()
                nav_listener.bind((PHONE_IP,0))
                nav_listener.listen(1)
                nav_listener.settimeout(3)
                ctl.record(1,514,b'{"ResponseAAData":{"NAVIGATION":true}}')
                ctl.record(1,503,b'{"navFocus":"HICAR"}')
                ctl.record(1,17,json.dumps(dict(port=nav_listener.getsockname()[1],cmdId="5")).encode())
            if NAV == "socket" and len(ctl.nav_commands) == 3 and nav_client is None:
                from test_nav_bus import samples
                nav_client, addr = nav_listener.accept()
                assert addr == (ctl.nav_commands[0]["info"]["carIp"],ctl.nav_commands[2]["port"])
                assert ctl.nav_commands[2]["cmdId"] == "5"
                for line in samples().splitlines():
                    data = seal(key,line.encode(),None)
                    nav_client.sendall(struct.pack("<II",517,len(data))+data)
            if mic_at is not None and time.time() >= mic_at:   # 13: the phone wants the car's microphone
                mic_at = None
                mic["deadline"] = time.time() + 15
                mic_send(40, b"Simple: 1\r\nContent-Type: text/parameters\r\n", b"msdp_trigger_method: OPTIONS\r\n")
            if b"ServiceID: mic1\r\n" in m:
                hdr = dict(line.split(": ", 1) for line in m.decode().split("\r\n")[1:] if ": " in line)
                try:
                    assert hdr["ServiceType"] == "2" and hdr["DataSessionID"] == str(mic["sid"]), hdr
                    if m.startswith(b"OPTIONS * DMSDP/1.0\r\n"):    # the car's crypto offer, after its 200
                        assert mic.get("answered"), "OPTIONS before the 200"
                        assert hdr["Simple"] == "0" and hdr["CryptoVer"] == "1" and hdr["CryptoAbility"] == "222", hdr
                        assert hdr["CryptoAlg"] == "aes128-ctr" and hdr["Fillp"] == "0" and hdr["TCP"] == "0" and hdr["Codec"] == "0", hdr
                        ctl.send(b"DMSDP/1.0 200 OK\r\nServiceID: mic1\r\nServiceType: 2\r\nDataSessionID: %d\r\nCSeq: %s\r\n\r\n" % (mic["sid"], hdr["CSeq"].encode()))
                        mic_send(41, b"CryptoVer: 1\r\nCryptoSwitch: 222\r\nCryptoAlg: aes128-ctr\r\nFillp: 0\r\nTCP: 0\r\n")
                    elif m.startswith(b"DMSDP/1.0 200 OK\r\n"):
                        c = hdr["CSeq"]
                        if c == "40":
                            mic["answered"] = True
                        elif c == "41":
                            assert hdr.get("CryptoVer") == "1", hdr
                            mic_send(42, b"AudioParameter: SampleRate=48000;Format=16;ChannelNum=2;Codec=0\r\n")
                        elif c == "42":
                            if mic_sock is None:
                                mic_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                                mic_sock.bind((PHONE_IP, 0))
                                mic["port"] = mic_sock.getsockname()[1]
                                mic_th = threading.Thread(target=mic_receiver, args=(mic_sock, key, mic, mic_stop))
                                mic_th.start()
                            mic_send(43, b"Transport: RTP/AVP/UDP;unicast;client_port=%d--1\r\n" % mic["port"], start=b"SETUP * DMSDP/1.0")
                        elif c == "43":
                            assert hdr["Transport"] == "RTP/AVP/UDP;unicast;client_port=%d--1;server_port=%d--1" % (mic["port"], AUDIO_PORT), hdr
                            mic_send(44, start=b"PLAY * DMSDP/1.0")
                        elif c == "44":
                            mic["playing"] = time.time()
                        elif c == "45":
                            mic["torn"] = time.time()
                except (AssertionError, KeyError) as e:
                    mic["error"] = "mic control: %r in %r" % (e, m[:200])
            if mic.get("playing") and not mic.get("teardown_sent") and (mic.get("packets", 0) - (mic.get("window_starts") or [0])[-1] >= 60 or time.time() > mic["playing"] + 6):
                mic["teardown_sent"] = True
                mic_send(45, start=b"TEARDOWN * DMSDP/1.0")
            if mic.get("torn") and not mic.get("done") and time.time() > mic["torn"] + 0.8:
                mic["after_teardown"] = mic.get("packets", 0)    # what arrived up to 0.8 s after the TEARDOWN's 200
                time.sleep(0.8)
                if mic["packets"] != mic["after_teardown"]:
                    mic["error"] = "mic: packets after the TEARDOWN of window %d" % mic["window"]
                if mic["window"] < MIC_WINDOWS:   # 13.2.1: the next window at once, a new data session
                    for k in ("answered", "playing", "teardown_sent", "torn"):
                        if k in mic:
                            del mic[k]
                    mic["window"] += 1
                    mic["sid"] += 1
                    mic["new_window"] = True
                    mic.setdefault("window_starts", []).append(mic["packets"])
                    mic_send(40, b"Simple: 1\r\nContent-Type: text/parameters\r\n", b"msdp_trigger_method: OPTIONS\r\n")
                else:
                    mic["done"] = True
            if rtc_at is not None and time.time() >= rtc_at:   # 14.2: the car icon in HiCar
                rtc_at = None
                ctl.record(3, -1, device(103, (202).to_bytes(4, "big") + b"{\"serviceType\":8,\"serviceId\":\"display1\",\"deviceId\":\"F\",\"deviceName\":null,\"properties\":{\"1009\":800,\"1010\":480},\"status\":{}}"))
            if RING and ring_at is not None and time.time() >= ring_at:   # 12.6: an incoming call
                ring_at = None
                ctl.record(1, 504, b"{\"callState\":1}")
            if empty_until is not None and time.time() >= empty_until:   # 12.2: end it, open the second one
                empty_until = None
                for sid, cs, trig in ((b"7", b"32", b"TEARDOWN"), (b"8", b"31", b"OPTIONS")):
                    body = b"msdp_trigger_method: %s\r\n" % trig
                    ctl.send(b"SET_PARAMETER * DMSDP/1.0\r\nServiceID: speaker1\r\nServiceType: 3\r\nDataSessionID: %s\r\nSimple: 1\r\n"
                             b"ParaAudio: SampleRate=48000;ChannelNum=2;Format=16;Codec=0\r\nCSeq: %s\r\nContent-Type: text/parameters\r\n"
                             b"Content-Length: %d\r\n\r\n" % (sid, cs, len(body)) + body)
            if m.startswith(b"DMSDP/1.0 200 OK\r\n") and b"ServiceID: speaker1\r\n" in m:
                if b"CSeq: 30\r\n" in m:
                    assert b"ServiceType: 3\r\nDataSessionID: 7\r\nCSeq: 30\r\n" in m, m
                    aud["answered"] = True
                elif b"CSeq: 31\r\n" in m:
                    assert b"ServiceType: 3\r\nDataSessionID: 8\r\nCSeq: 31\r\n" in m, m
                    aud["answered2"] = True
            elif m.startswith(b"SETUP * DMSDP/1.0\r\n"):
                hdr = dict(line.split(": ", 1) for line in m.decode().split("\r\n")[1:] if ": " in line)
                second = hdr.get("DataSessionID") == "8"
                want = "1" if AUDIO_EMPTY_FIRST and not second else AUDIO_CODEC
                assert hdr["ServiceID"] == "speaker1" and hdr["ServiceType"] == "3" and hdr["DataSessionID"] == ("8" if second else "7"), hdr
                assert hdr["Simple"] == "1" and hdr["CryptoAlg"] == "aes128-ctr" and hdr["Fillp"] == "0" and hdr["Codec"] == want, hdr
                aud.setdefault("codecs", []).append(hdr["Codec"])
                port = int(hdr["Transport"].split("client_port=")[1].split("--")[0])
                assert hdr["Transport"] == "RTP/AVP/UDP;unicast;client_port=%d--1" % port, hdr
                tcp = hdr.get("TCP") == "1"
                assert tcp == (PHONE_VERSION[:2].isdigit() and int(PHONE_VERSION.split(".")[0]) >= 15 or not PHONE_VERSION[:1].isdigit()), hdr
                ctl.send(b"DMSDP/1.0 200 OK\r\nServiceID: speaker1\r\nServiceType: 3\r\nDataSessionID: %s\r\nCSeq: %s\r\n\r\n"
                         % (hdr["DataSessionID"].encode(), hdr["CSeq"].encode()))
                if AUDIO_EMPTY_FIRST and not second:
                    empty_until = time.time() + 1.0
                else:
                    ath = threading.Thread(target=send_audio, args=(key, port, tcp, aud, bool(AUDIO_EMPTY_FIRST)))
                    ath.start()
            ctl.send(b"GET_PARAMETER * DMSDP/1.0\r\nCSeq: %d\r\n\r\n" % n)
            n += 1
        th.join()
        if mic_th is not None:
            mic_stop.set()
            mic_th.join()
        if NAV:
            assert nav_sent, "nav: the car never sent RequestAAData"
        if NAV == "socket":
            assert nav_client is not None, (ctl.nav_requests, ctl.nav_commands)
            nav_client.close()
            nav_listener.close()
        if CALL:   # 14.5
            assert ctl.modem_answers and ctl.modem_answers[0].get("errorCode") == 100000 and ctl.modem_answers[0].get("service") == "virtualModem", "call: %r" % ctl.modem_answers
            assert ctl.modem_services == {"modemMic", "modemSpeaker"}, "call: services %r" % ctl.modem_services
        if MIC:
            assert not mic.get("error"), mic["error"]
            assert mic.get("done") and mic.get("packets", 0) >= 30, "mic: %r" % {k: v for k, v in mic.items() if k != "port"}
            assert mic["packets"] == mic["after_teardown"], "mic: packets after the TEARDOWN: %r" % mic
            assert mic.get("src_port") == AUDIO_PORT, "mic: sent from port %r, not the audio port" % mic.get("src_port")
            assert 0 < mic["first_ts"] < 90000 * 60, "mic: first time stamp %r not on the phone's clock" % mic["first_ts"]
            print("mic: %d packet(s), first ts %d" % (mic["packets"], mic["first_ts"]))
        assert result.get("ok"), "HiSight: " + result.get("error", "?")
        if AUDIO_EXPECTED:
            assert aud.get("answered") and aud.get("ok"), "audio: %r" % aud
            assert not AUDIO_EMPTY_FIRST or (aud.get("answered2") and aud.get("codecs") == ["1", AUDIO_CODEC]), "audio: %r" % aud
        ctl.s.close()
        sess.close()
        return
    # the car's own keep-alive comes once a second after ours
    t0 = time.time()
    while True:
        enc, m = ctl.recv(timeout=4)
        if m.startswith(b"GET_PARAMETER * DMSDP/1.0\r\nCSeq: "):
            break
        assert time.time() - t0 < 4, "no keep-alive from the car"
    ctl.send(b"GET_PARAMETER * DMSDP/1.0\r\nCSeq: 4\r\n\r\n")
    time.sleep(0.5)
    ctl.s.close()
    sess.close()


def main():
    port, scenario = int(sys.argv[1]), sys.argv[2]
    state_file = sys.argv[3] if len(sys.argv) > 3 else None
    for attempt in range(240):         # the car may still be starting up (start.sh: diagnostics first)
        try:
            s = socket.create_connection((CAR_HOST, port), timeout=5)
            break
        except ConnectionRefusedError:
            if attempt == 239:
                raise
            time.sleep(0.25)
    kind, payload = read_frame(s)
    assert kind == 0 and payload[:2] == b"\x8f\x86" and payload[2:].isdigit(), "connectId expected"
    s.sendall(PHONE_FIRST)
    kind, payload = read_frame(s)
    assert kind == 0 and payload[:3] == b"\x82\x81\x02", "version answer expected"
    assert payload[3:5] == b"\x84\xc0" and payload[-3:] == b"\x86\x81\x00", "deviceId + TLV6{00} expected"
    if scenario == "plain":
        s.sendall(frame(4, AUTH_REQ_PAYLOAD))
        kind, payload = read_frame(s)
        assert kind == 4 and payload == bytes.fromhex("848f818086938968696361724175746880"), payload.hex()
    elif scenario == "encrypt":
        s.sendall(ENCRYPTED)
        time.sleep(1)
    elif scenario == "close":
        pass
    elif scenario == "silent":
        s.settimeout(30)
        try:
            while s.recv(4096):
                pass
        except OSError:
            pass
    elif scenario in ("pair", "reconnect", "wrongpin", "untrusted", "noauth"):
        mode = sys.argv[4] if len(sys.argv) > 4 else "display"
        s.sendall(frame(4, AUTH_REQ_PAYLOAD))
        kind, payload = read_frame(s)
        st, aport, ch, bus, tag, proto = sock_answer(payload)
        assert kind == 4 and st == 0 and ch == 6 and bus == 19 and tag == b"hicarAuth" and proto == 1, payload.hex()
        if scenario == "noauth":
            s.settimeout(30)
            try:
                while s.recv(4096):
                    pass
            except OSError:
                pass
        else:
            a = Auth(aport)
            key = None
            if scenario == "pair":
                key = pair(a, handshake(a, True), state_file)
            elif scenario == "wrongpin":
                pin = handshake(a, True)
                pair(a, "000000" if pin != "000000" else "111111", state_file, expect_ok=False)
            elif scenario == "reconnect":
                assert handshake(a, False) is None
                key = sts(a, state_file)
            elif scenario == "untrusted":
                a.send(1, json.dumps({"deviceId": PHONE_ID, "has_pin": False, "usb_connection": True}))
                a.s.settimeout(5)
                assert a.s.recv(4096) == b"", "the car must hang up without an answer"
            if scenario in ("pair", "reconnect") and mode == "second":
                s2 = socket.create_connection((CAR_HOST, port), timeout=5)
                kind, payload = read_frame(s2)
                assert kind == 0 and payload[:2] == b"\x8f\x86" and payload[2:].isdigit(), "connectId expected (2nd)"
                s2.sendall(PHONE_FIRST)
                kind, payload = read_frame(s2)
                assert kind == 0 and payload[:3] == b"\x82\x81\x02", "version answer expected (2nd)"
                dmsdp(s2, key, "display")
                s2.close()
            elif scenario in ("pair", "reconnect") and mode == "late":
                time.sleep(2)
                dmsdp(s, key, "hisight")
            elif scenario in ("pair", "reconnect"):
                dmsdp(s, key, mode)     # what a phone does next: the device session (business 20)
            a.s.close()
    s.close()
    print("fake phone %s: ok" % scenario)


if __name__ == "__main__":
    main()
