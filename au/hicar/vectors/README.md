# Test vectors

- `wire-vectors.txt`: copied unchanged from
  [huducat586/hicar-android-receiver](https://github.com/huducat586/hicar-android-receiver)
  `native-auth/wire-vectors.txt` (MIT, Copyright (c) 2026 huducat586 and contributors).
  Each line has the outer type, the payload in hex (missing when it is empty) and the expected
  plaintext frame. All values are synthetic.
- The carInfo, deviceId and handshake constants in `../test_nearby.c` come from
  [GGBondLab/OpenHC](https://github.com/GGBondLab/OpenHC)
  `core/nearby/src/test/.../TestSupport.kt` (GPL-3.0). They are synthetic values made up for
  those tests: no real device addresses, serial numbers or captures. So is the socket-accept
  payload (`NearbySessionTest`, port 40001).
- `accessory-vectors.json`: copied unchanged from GGBondLab/OpenHC (GPL-3.0, commit
  `5acc74f776ae577ac8b395c74a9bcb78cc89f11e`)
  `core/auth/src/test/resources/io/github/gcbond/openhc/core/auth/accessory-vectors.json`.
  Produced by the car role of OpenHarmony deviceauth_lite (v4.0-Release) with an injected
  random sequence (SHA-256(seed || BE32(i)) concatenated); ids, PIN and service identity are
  synthetic. `../test_hichain.c` replays it: first pairing, reconnect, wrong PIN, 38 edge cases
  and the auth envelope must come out byte for byte the same.
- The DMSDP vectors in `../test_dmsdp.c` are copied from GGBondLab/OpenHC (GPL-3.0)
  `core/dmsdp/src/test/.../CrossVectors.kt`: made by an independent implementation from synthetic
  values (session key 00..0f, IV bytes (i × 37 + 11) mod 256, device id "0123456789ABCDEF" × 4,
  model ABCDEF01, addresses in 192.0.2.0/24). The whole TCP keep-alive session must match.
- `hisight-vectors.json`: copied unchanged from GGBondLab/OpenHC (GPL-3.0, commit
  `5acc74f776ae577ac8b395c74a9bcb78cc89f11e`) `core/hisight/src/test/resources/hisight-vectors.json`:
  reference outputs for synthetic inputs (session key 00..0f, a fixed IV sequence, constructed
  H.264 bytes, reserved domain names). `make_hisight_vectors.py` turns it into
  `hisight-vectors.txt`, which `../test_hisight.c` replays: capability answers and selections,
  Transport, Date, request lines, the parser corpus, 21 control conversations byte for byte and
  the video cases (the four sequence-gap cases are skipped there, as in OpenHC's own test).
- `crypto-cross.txt`: ours, written by `make_crypto_vectors.py` with the Python `cryptography`
  package (OpenSSL) from a fixed seed: Ed25519, X25519, AES-GCM, HKDF, HMAC and 3072-bit MODP
  results that `../test_crypto.c` checks the C primitives against.
