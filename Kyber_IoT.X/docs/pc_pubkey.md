# `my_files/pc_pubkey.h`

A small auto-generated C header compiled into the PIC-IoT WG firmware so the board knows **which exact PC** is authorized to complete the ML-KEM handshake and send encrypted images.

> Read Section 3.4 (ECDSA P-256 & Key Pinning) of [DOCUMENTATION.md](../DOCUMENTATION.md) first if asymmetric keys are new.

---

## Contents

| Symbol | Type | Meaning |
| :--- | :--- | :--- |
| `PC_PUBKEY_CONFIGURED` | `#define` (`0` or `1`) | Set to `0` in the initial blank template (causes `main.c` to halt with `"No PC PubKey!"` on the OLED so you can't accidentally flash an unconfigured build). Set to `1` once generated. |
| `PC_PUBKEY[64]` | `static const uint8_t[64]` | Stored in **Flash** (`const`), not RAM. Holds the PC's raw uncompressed **NIST P-256** public key: `X` coordinate (bytes `0..31`, big-endian) immediately followed by `Y` coordinate (bytes `32..63`, big-endian). |

## How It Is Created

You do **not** edit this file by hand. Running:
```powershell
python pc_mqtt.py --gen-pc-key
```
(or `python pc_server.py --gen-pc-key`) generates a fresh P-256 keypair:
1. Saves the secret **private key** to `pc_key.pem` (stays on your PC — never leaves it!).
2. Exports the matching **public key** into `my_files/pc_pubkey.h`.

After regenerating the key, you must **rebuild and reflash** the PIC-IoT WG so the board trusts the new PC public key.

## Why It's Safe to Commit (Unlike `pc_key.pem`)
`PC_PUBKEY` is a **public** key: knowing it lets someone *verify* signatures from your PC, not *create* them. Only `pc_key.pem` must be kept secret.
