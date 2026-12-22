# mbedtls subset (hicar-probe)

Mbed TLS **v3.6.2** (tag `v3.6.2`, commit `107ea89daaefb9867ea9121002fbbdf926780e98`, from
<https://github.com/Mbed-TLS/mbedtls>), copied unchanged: `LICENSE`, `include/mbedtls`,
`include/psa`, every header in `library/`, and only the `library/*.c` files the HiChain
pairing code links (`bignum`, `bignum_core`, `constant_time`, `platform_util`, `md`, `sha256`,
`sha512`, `hkdf`, `aes`, `gcm`, `cipher`, `cipher_wrap`, `block_cipher`).

Licence: Apache-2.0 OR GPL-2.0-or-later (see `LICENSE`); used here under Apache-2.0.
`hc_config.h` (ours) selects the modules; nothing else is modified.
