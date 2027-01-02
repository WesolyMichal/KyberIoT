# `my_files/crypto_hw.h` & `my_files/crypto_hw.c`

This module wraps Microchip's **CryptoAuthLib** (`mcc_generated_files/cryptoauthlib/`) to drive the onboard **ATECC608A** hardware security co-processor on the PIC-IoT WG.

> Read Section 3.1 (I²C) and Section 3.4 (Cryptography Basics) of [DOCUMENTATION.md](../DOCUMENTATION.md) first if those concepts are new.

---

## Why Use an External Crypto Chip?

A 16-bit PIC24 microcontroller *can* run AES or SHA-256 in software, but the **ATECC608A** gives us four major advantages:

1. **True Hardware Randomness (TRNG):** Real physical entropy instead of a predictable C `rand()` sequence. Crucial for ML-KEM key generation and AES IVs.
2. **Hardware Key Protection:** Private ECDSA keys live inside tamper-resistant EEPROM (slot `0`). Software can ask the chip *"sign this hash with slot 0"*, and the chip returns the signature — the private key bytes can never be read out.
3. **Offloaded Math:** AES-128, SHA-256, and elliptic-curve P-256 operations happen in silicon inside the chip.
4. **Low RAM Footprint:** Streaming SHA-256 computes hashes over large inputs (like `1568` bytes of `ek || ct`) using only a 64-byte buffer on the PIC24.

---

## Important ATECC608A Architecture Concepts

- **Factory-locked EEPROM slots:** PIC-IoT WG boards ship with the ATECC608A already provisioned and locked for cloud TLS. Slot `0` holds an ECDSA P-256 private key, and most other slots cannot be freely overwritten.
- **`TempKey` (`ATCA_TEMPKEY_KEYID = 0xFFFF`):** A **32-byte volatile RAM register inside the ATECC608A**. Because it is volatile, we can freely load our ephemeral ML-KEM-derived AES-128 session key into `TempKey` without touching locked EEPROM.
  - Because `TempKey` is cleared if the chip enters sleep mode, this module reloads the key into `TempKey` right before every AES operation.
- **Key Block (`0` vs `1`):** `TempKey` is 32 bytes long, while AES-128 keys are 16 bytes long. Passing `key_block = 0` tells the chip to use bytes `0..15` of `TempKey`.
- **Return Type (`ATCA_STATUS`):** Every CryptoAuthLib call returns an enum/integer status where `ATCA_SUCCESS` (`0x00`) means everything succeeded and any other value indicates an I²C error, bad parameter, or rejected command.
- **Interrupt Requirement:** CryptoAuthLib talks to the ATECC608A over **I²C2** using MCC's interrupt-driven driver. `SYSTEM_Initialize()` *must* have run before `CryptoHW_Init()`.

---

## Macros & Constants

| Name | Value | Meaning |
| :--- | :---: | :--- |
| `CRYPTO_HW_SIGN_SLOT` | `0` | Hardware key slot holding the board's factory-provisioned ECDSA P-256 private key. |
| `ATCA_TEMPKEY_KEYID` *(from CryptoAuthLib)* | `0xFFFF` | Special `key_id` meaning *"use the volatile `TempKey` register instead of an EEPROM slot."* |
| `NONCE_MODE_TARGET_TEMPKEY` *(from CryptoAuthLib)* | `0x00` | Tells `atcab_nonce_load()` to write the 32 bytes into `TempKey`. |

---

## Detailed Function Reference

### `load_aes_key_to_tempkey` *(private `static` helper)*
```c
static ATCA_STATUS load_aes_key_to_tempkey(const uint8_t key16[16])
```
- **Purpose:** Loads a 16-byte AES-128 key into the ATECC608A's volatile `TempKey` register.
- **How it works:**
  1. Rejects `NULL` with `ATCA_BAD_PARAM`.
  2. Zero-initializes a 32-byte local buffer `key32` and copies `key16` into bytes `0..15`. (`atcab_nonce_load()` only accepts 32-byte or 64-byte inputs.)
  3. Calls `atcab_nonce_load(NONCE_MODE_TARGET_TEMPKEY, key32, 32)` (pass-through Nonce command — writes bytes verbatim without mixing in randomness).
- **Trade-off:** Adds <1 ms of I²C overhead per AES call, but guarantees `TempKey` is never stale/cleared after sleep or other commands.

---

### `CryptoHW_Init`
```c
bool CryptoHW_Init(void)
```
- **Purpose:** Initializes CryptoAuthLib and wakes/probes the ATECC608A over I²C2.
- **How it works:** Calls MCC's generated `cryptoauthlib_init()` (in `mcc_generated_files/cloud/crypto_client/cryptoauthlib_main.c`), which binds the device structure `_gMyDevice` to `cfg_ateccx08a_i2c_custom` (I²C2, address `0xB0`, 100 kHz).
- **Returns:** `true` if `cryptoDeviceInitialized == true`, otherwise `false`.

---

### `CryptoHW_GetRandom32`
```c
ATCA_STATUS CryptoHW_GetRandom32(uint8_t out32[32])
```
- **Purpose:** Generates exactly **32 bytes** of true random data — the exact seed size required by `MLKEM_KeyGen()` for `rand_d` and `rand_z`.
- **How it works:** Validates `out32 != NULL`, then calls `atcab_random(out32)`, which executes the ATECC608A `Random` command (always returns 32 bytes from the internal TRNG with seed update).
- **Returns:** `ATCA_SUCCESS` or a CryptoAuthLib error code.

---

### `CryptoHW_GetRandom`
```c
ATCA_STATUS CryptoHW_GetRandom(uint8_t *buf, uint16_t len)
```
- **Purpose:** Fills a buffer of **any length** with hardware TRNG bytes (used for 16-byte AES-CBC IVs).
- **How it works:** Loops with `offset` from `0` to `len`. Each iteration generates a 32-byte `chunk` via `atcab_random()`, copies `min(len - offset, 32)` bytes into `buf + offset`, and stops on the first error.
- **Edge case:** Allows `len == 0` (returns `ATCA_SUCCESS` immediately).

---

### `CryptoHW_AesEcbEncrypt` / `CryptoHW_AesEcbDecrypt`
```c
ATCA_STATUS CryptoHW_AesEcbEncrypt(const uint8_t key16[16], const uint8_t in16[16], uint8_t out16[16])
ATCA_STATUS CryptoHW_AesEcbDecrypt(const uint8_t key16[16], const uint8_t in16[16], uint8_t out16[16])
```
- **Purpose:** Encrypts or decrypts a **single 16-byte block** using raw AES-128 ECB mode.
- **How it works:**
  1. Checks `in16` and `out16` for `NULL`.
  2. Calls `load_aes_key_to_tempkey(key16)`.
  3. Calls `atcab_aes_encrypt(ATCA_TEMPKEY_KEYID, 0, in16, out16)` (or `atcab_aes_decrypt`).
- **Note:** ECB should **not** be used directly for multi-block data like images (identical blocks encrypt identically, revealing shapes). Use the CBC functions below instead.

---

### `CryptoHW_AesCbcEncrypt` / `CryptoHW_AesCbcDecrypt`
```c
ATCA_STATUS CryptoHW_AesCbcEncrypt(const uint8_t key16[16], const uint8_t iv16[16], const uint8_t *in, uint8_t *out, uint16_t len)
ATCA_STATUS CryptoHW_AesCbcDecrypt(const uint8_t key16[16], const uint8_t iv16[16], const uint8_t *in, uint8_t *out, uint16_t len)
```
- **Purpose:** Encrypts or decrypts a multi-block buffer using **AES-128-CBC** (Cipher Block Chaining).
- **Precondition:** `len` must be a **positive multiple of 16** (e.g., `32` for the padded hello message, `128` for one OLED page). The caller is responsible for padding (PKCS#7) if needed.
- **How it works:**
  1. Validates non-NULL pointers and `len > 0 && (len % 16) == 0`.
  2. Calls `load_aes_key_to_tempkey(key16)`.
  3. Calls `atcab_aes_cbc_init(&ctx, ATCA_TEMPKEY_KEYID, 0, iv16)`. `ctx` keeps the previous ciphertext block (initialized to `iv16`) for XOR chaining between blocks.
  4. Loops `offset = 0, 16, 32, ...` calling `atcab_aes_cbc_encrypt_block()` (or `atcab_aes_cbc_decrypt_block()`).
- **How CBC chaining works internally:**
  - **Encrypt:** `C[i] = AES_Enc(P[i] ^ C[i-1])`, with `C[-1] = IV`.
  - **Decrypt:** `P[i] = AES_Dec(C[i]) ^ C[i-1]`, with `C[-1] = IV`.

---

### `CryptoHW_GetPublicKey`
```c
ATCA_STATUS CryptoHW_GetPublicKey(uint8_t pubkey64[64])
```
- **Purpose:** Computes and returns the **64-byte raw uncompressed P-256 public key** (`X[32] || Y[32]`, big-endian) matching the private key stored in slot `0`.
- **How it works:** Calls `atcab_get_pubkey(CRYPTO_HW_SIGN_SLOT, pubkey64)`. This *does not* generate a new key — it derives the public point on the NIST P-256 elliptic curve from the existing locked private key.
- **Note:** Unlike X.509/DER formats, there is no `0x04` prefix byte or ASN.1 header — just raw `X` followed by `Y`.

---

### `CryptoHW_Sha256`
```c
ATCA_STATUS CryptoHW_Sha256(const uint8_t *msg, uint16_t len, uint8_t digest32[32])
```
- **Purpose:** Computes a 32-byte SHA-256 hash of a single contiguous buffer using the ATECC608A hardware SHA engine (`atcab_sha(len, msg, digest32)`).
- **Used for:** Hashing `ek` (800 bytes) before signing it in `CryptoHW_SignMessage()`.

---

### `CryptoHW_Sha256Pair`
```c
ATCA_STATUS CryptoHW_Sha256Pair(const uint8_t *a, uint16_t a_len, const uint8_t *b, uint16_t b_len, uint8_t digest32[32])
```
- **Purpose:** Computes `SHA-256(a || b)` (the hash of `a` immediately followed by `b`) without copying `a` and `b` into one big buffer.
- **Why it exists:** In our mutual handshake, the board must verify `SHA-256(ek || ct)` = `800 + 768 = 1568` bytes. On a PIC24 with only 16 KB RAM total, allocating a separate 1568-byte scratch buffer would be wasteful.
- **How it works:**
  1. `atcab_hw_sha2_256_init(&ctx)` initializes a hardware SHA-256 session and a small 64-byte staging buffer in `ctx`.
  2. `atcab_hw_sha2_256_update(&ctx, a, a_len)` feeds `a` in 64-byte blocks to the chip.
  3. `atcab_hw_sha2_256_update(&ctx, b, b_len)` continues directly from where `a` ended (even if `a_len` isn't a multiple of 64 — `800 % 64 == 32`!).
  4. `atcab_hw_sha2_256_finish(&ctx, digest32)` applies SHA-256 padding and returns the 32-byte digest.

---

### `CryptoHW_SignDigest`
```c
ATCA_STATUS CryptoHW_SignDigest(const uint8_t digest32[32], uint8_t sig64[64])
```
- **Purpose:** Signs a **32-byte SHA-256 digest** using the locked ECDSA P-256 private key in slot `0`.
- **Output format:** Raw 64-byte signature `r[32] || s[32]` in big-endian byte order (Python converts this to DER with `encode_dss_signature()`).

---

### `CryptoHW_SignMessage`
```c
ATCA_STATUS CryptoHW_SignMessage(const uint8_t *msg, uint16_t len, uint8_t sig64[64])
```
- **Purpose:** Convenience wrapper that hashes `msg` with `CryptoHW_Sha256()` and signs the resulting digest with `CryptoHW_SignDigest()`.

---

### `CryptoHW_VerifyDigest`
```c
ATCA_STATUS CryptoHW_VerifyDigest(const uint8_t digest32[32], const uint8_t sig64[64], const uint8_t pubkey64[64], bool *is_verified)
```
- **Purpose:** Verifies a raw 64-byte ECDSA P-256 signature against a 32-byte digest and an external 64-byte public key using the ATECC608A hardware (`atcab_verify_extern()`).
- **Important distinction:** Check *both* conditions!
  - Return value `== ATCA_SUCCESS` means the I²C command completed cleanly.
  - `*is_verified == true` means the signature was actually **mathematically valid**.

---

### `CryptoHW_SelfTest`
```c
bool CryptoHW_SelfTest(void)
```
- **Purpose:** Standalone bring-up test confirming all four ATECC608A capabilities work properly on real hardware:
  1. **TRNG check:** Reads two 32-byte random values (`rand1`, `rand2`) and verifies they are not identical.
  2. **AES-128 ECB Known-Answer Test (KAT):** Encrypts and decrypts the official **NIST FIPS-197 Appendix B** test vector and verifies exact byte-for-byte match (proves interoperability with Python/OpenSSL/standard AES).
  3. **AES-128-CBC round-trip:** Encrypts and decrypts `"KyberIoT AES-CBC test payload!!"` (32 bytes) with random key `rand1` and random 16-byte `iv`.
  4. **SHA-256 + ECDSA P-256 sign/verify:** Reads slot 0's public key, hashes the test buffer, signs the digest with slot 0, and verifies it with `CryptoHW_VerifyDigest()`.
- **Returns:** `true` only if every check passes.
