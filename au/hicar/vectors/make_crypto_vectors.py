#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Write crypto-cross.txt: reference results from the Python `cryptography` package
(OpenSSL) for the primitives in ../hc_crypto.c, from a fixed pseudo-random seed.
test_crypto.c checks the C code against this file. Regenerate with
    python3 au/hicar/vectors/make_crypto_vectors.py > au/hicar/vectors/crypto-cross.txt
Line formats (hex fields, '-' for empty):
    ed     seed msg pk sig
    x25519 scalar point out          (out '-' when the result is all zero)
    gcm    key nonce aad plain ct||tag
    hkdf   ikm salt info len okm
    hmac   key msg mac
    modp   base exp out
"""
import hashlib, hmac, random
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives import hashes, serialization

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

rng = random.Random(20261128)
def rb(n): return bytes(rng.getrandbits(8) for _ in range(n))
def h(b): return b.hex() if b else "-"
raw = dict(encoding=serialization.Encoding.Raw, format=serialization.PublicFormat.Raw)

for i in range(24):
    seed = rb(32); msg = rb(rng.choice([0, 1, 32, 64, 100, 300]))
    k = Ed25519PrivateKey.from_private_bytes(seed)
    print("ed", h(seed), h(msg), h(k.public_key().public_bytes(**raw)), h(k.sign(msg)))
for i in range(16):
    s = rb(32); p = X25519PrivateKey.from_private_bytes(rb(32)).public_key().public_bytes(**raw)
    if i == 0: p = (9).to_bytes(32, "little")
    out = X25519PrivateKey.from_private_bytes(s).exchange(X25519PublicKey.from_public_bytes(p))
    print("x25519", h(s), h(p), h(out))
for n in (1, 15, 16, 17, 64, 97, 300):
    key = rb(16); nonce = rb(12); aad = rb(rng.choice([0, 16, 24])); pt = rb(n)
    print("gcm", h(key), h(nonce), h(aad), h(pt), h(AESGCM(key).encrypt(nonce, pt, aad or None)))
for ikm, salt, info, n in ((rb(6), rb(16), b"hichain_speke_base_info", 32), (rb(384), rb(16), b"hichain_speke_sessionkey_info", 32),
                           (rb(16), rb(16), b"hichain_return_key", 16), (rb(32), b"", b"x", 42)):
    okm = HKDF(algorithm=hashes.SHA256(), length=n, salt=salt or None, info=info).derive(ikm)
    print("hkdf", h(ikm), h(salt), h(info), n, h(okm))
for kn in (0, 16, 32, 80):
    key = rb(kn); msg = rb(32)
    print("hmac", h(key), h(msg), h(hmac.new(key, msg, hashlib.sha256).digest()))
for i in range(4):
    b = rb(rng.choice([32, 384])); e = rb(32)
    print("modp", h(b), h(e), h(pow(int.from_bytes(b, "big"), int.from_bytes(e, "big"), P3072).to_bytes(384, "big")))
