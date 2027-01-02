# `pc_server.py`

This file serves two purposes:
1. **Standalone direct-TCP server** for same-LAN testing/backup (`HOST = "0.0.0.0"`, `PORT = 5000`).
2. **Shared helper library** imported by `pc_mqtt.py` so crypto, framing, image conversion, and key management are written only once.

---

## Python Concepts Translated to C

If you only know C, here is a quick cheat sheet for the Python features used in `pc_server.py`:

| Python Construct | C Equivalent / Meaning |
| :--- | :--- |
| `bytes` | Immutable `const uint8_t[]` with a built-in length (`len(b)`). |
| `bytearray` | Mutable dynamic `uint8_t` buffer (`buf.extend(...)` appends bytes). |
| `struct.pack("<BH", t, n)` | Packs `uint8_t t` + `uint16_t n` in little-endian (`<`), unsigned byte (`B`), unsigned short (`H`). `struct.unpack` does the reverse. |
| `with socket.socket(...) as srv:` | Automatic resource cleanup — guarantees `close(srv)` runs even if an exception occurs (like RAII / `goto cleanup`). |
| `try: ... except ValueError as exc:` | Structured error handling instead of returning `-1` error codes. |
| `threading.Thread(..., daemon=True)` | Spawns a background thread (`pthread`). `daemon=True` means the OS automatically kills it when `main()` exits. |
| `queue.Queue` | Thread-safe FIFO queue (mutex-protected ring buffer). |
| `select.select([conn], [], [], 0.1)` | Exact wrapper around POSIX `select()` — waits up to `0.1 s` to see if `conn` is readable without blocking forever. |
| `argparse` | Standard library command-line parser (replaces manual `argc`/`argv`/`getopt`). |
| `str \| None` | Type hint meaning *"either a string or `NULL`."* Ignored at runtime. |

### Third-Party Libraries Used
- **`kyber-py` (`ML_KEM_512`)**: Pure-Python FIPS-203 ML-KEM-512 implementation matching `my_files/Kyber/`.
- **`cryptography`**: Industry-standard OpenSSL wrapper providing AES-128-CBC, PKCS#7 padding, SHA-256, ECDSA P-256, and PEM key serialization.
- **`Pillow` (`PIL`, optional)**: Image decoding/resizing/dithering library (only imported inside `load_image_to_sh1106()` so the built-in padlock demo works even without Pillow installed).

---

## Constants

| Name | Value | Meaning |
| :--- | :---: | :--- |
| `HOST` / `PORT` | `"0.0.0.0"` / `5000` | Listen on all local network interfaces, TCP port `5000`. |
| `MSG_PK`, `MSG_CT`, `MSG_AES_MSG`, `MSG_IMAGE_PAGE`, `MSG_PK_SIG`, `MSG_CT_SIG` | `0x01`, `0x02`, `0x03`, `0x04`, `0x05`, `0x07` | Wire protocol frame IDs. |
| `OLED_W`, `OLED_H`, `OLED_PAGES` | `128`, `64`, `8` | OLED dimensions (`1024` bytes total). |
| `DEFAULT_PC_KEY_FILE` | `"pc_key.pem"` | PC's private ECDSA P-256 key (PEM format). |
| `DEFAULT_PC_PUBKEY_HEADER` | `"my_files/pc_pubkey.h"` | Auto-generated C header exported for the PIC-IoT WG. |

---

## Detailed Function Reference

### TCP Framing Helpers

#### `recv_exact(conn, n) -> bytes`
- TCP `recv(k)` may return *fewer* than `k` bytes at a time. Loops appending chunks to a `bytearray` until `len(buf) == n`.
- If `conn.recv()` returns empty `b""`, the peer closed the connection → raises `ConnectionError`.

#### `recv_frame(conn) -> tuple[int, bytes]`
- Reads the 3-byte frame header (`recv_exact(conn, 3)`), unpacks `(msg_type, length)` as little-endian `<BH`, and reads `length` bytes of payload.

#### `send_frame(conn, msg_type, payload)`
- Packs `[msg_type][length_lo][length_hi]` + `payload` and sends all bytes reliably via `conn.sendall()`.

---

### AES-128-CBC Helpers

#### `aes128_cbc_encrypt_raw(key16, plaintext_16n) -> bytes`
- Validates `len(plaintext_16n) % 16 == 0`.
- Generates a fresh 16-byte cryptographic random IV via `os.urandom(16)` (OS CSPRNG).
- Encrypts using `cryptography` AES-128-CBC and returns `iv + ciphertext`.

#### `aes128_cbc_encrypt(key16, plaintext) -> bytes`
- Applies **PKCS#7 padding** (128-bit / 16-byte block size) and passes the result to `aes128_cbc_encrypt_raw()`.

#### `aes128_cbc_decrypt(key16, payload) -> bytes`
- Validates `len(payload) >= 32` (at least 16B IV + 16B block) and `(len(payload) - 16) % 16 == 0`.
- Splits `iv = payload[:16]`, `ct = payload[16:]`, decrypts AES-128-CBC, and strips/validates PKCS#7 padding (raises `ValueError` on wrong key or corrupted data).

---

### Image Conversion & Sending

#### `make_demo_framebuffer() -> bytes`
- Pure-Python generator producing a 1024-byte SH1106 page-major padlock bitmap (double border, centered padlock with shackle arc, and two corner diamonds).
- `set_px(x, y)` sets bit `(y % 8)` of byte `(y // 8) * 128 + x` — exact match to `SH1106_GetBuffer()`.

#### `load_image_to_sh1106(path, invert=False, dither=True) -> bytes`
1. Opens any image format (PNG/JPG/BMP/etc.) with Pillow and converts to 8-bit grayscale (`"L"`).
2. Resizes to `128 × 64` using high-quality `LANCZOS` resampling.
3. Optionally inverts black/white (`--invert`).
4. Converts to 1-bit monochrome:
   - `dither=True`: **Floyd-Steinberg dithering** (distributes rounding error to neighbor pixels so photos look shaded in black & white).
   - `dither=False` (`--no-dither`): simple cutoff `>= 128` (crisper for logos/text).
5. Packs pixels into the 1024-byte SH1106 page-major layout (`bit 0` = top pixel of each 8-pixel vertical byte).

#### `send_encrypted_image(conn, aes_key, fb)`
- Loops `page = 0..7`, slices each 128-byte page (`fb[page*128 : (page+1)*128]`), encrypts with `aes128_cbc_encrypt_raw()` (fresh random IV per page, no padding needed), prepends the 1-byte `page` index, sends `MSG_IMAGE_PAGE` (`145B` payload), and sleeps **`0.08 s`** (`80 ms`) so the PIC-IoT WG's `1024B` RX buffer never fills up while talking to the ATECC608A and OLED over I²C.

---

### ECDSA P-256 Signature & Key Management Helpers

#### Raw vs. DER Format (Why Conversion Is Needed)
- The **ATECC608A** uses **raw fixed-size** big-endian bytes: `64B` public key (`X[32] || Y[32]`) and `64B` signature (`r[32] || s[32]`).
- OpenSSL / Python `cryptography` expects **ASN.1 DER-encoded** signatures (variable length with tag/length bytes).
- `encode_dss_signature(r, s)` converts raw → DER; `decode_dss_signature(der)` converts DER → raw.

#### `verify_ecdsa_p256(pubkey64, sig64, message)`
- Parses big-endian `x`, `y` from `pubkey64` into a `SECP256R1` (NIST P-256) public key object.
- Parses big-endian `r`, `s` from `sig64` into a DER signature.
- Calls `pub.verify(der_sig, message, ec.ECDSA(hashes.SHA256()))` (hashes `message` internally with SHA-256). Raises `InvalidSignature` if invalid.

#### `sign_ecdsa_p256_raw(priv_key, message) -> bytes`
- Signs `message` using `ECDSA(hashes.SHA256())` with the PC's private key.
- Decodes `(r, s)` from DER and encodes each as 32-byte big-endian, returning `r || s` (`64` bytes).

#### `export_pc_pubkey_header(priv_key, header_path)`
- Extracts `x`, `y` coordinates (64 bytes total) and writes a nicely formatted C header file (`my_files/pc_pubkey.h`) with `#define PC_PUBKEY_CONFIGURED 1` and `static const uint8_t PC_PUBKEY[64] = { ... };`.

#### `load_or_create_pc_key(key_path, header_path, force_gen=False)`
- If `force_gen` is `True` or `key_path` does not exist yet: generates a new P-256 private key, writes it in **PKCS#8 PEM** format (base64 text with `-----BEGIN PRIVATE KEY-----`), and exports `my_files/pc_pubkey.h`.
- Otherwise loads and returns the existing private key from `key_path`.

#### `load_pubkey_from_file(path) -> bytes`
- Reads a pinned 64-byte (128 hex char) board public key from a `.txt` or `.csv` file.
- Strips `#` comments and whitespace, handles `key=hex` and `label,hex` CSV lines, skips non-hex header rows (e.g., `device,pubkey`), and validates the decoded length is exactly `64` bytes.

---

### Interactive Session Functions

#### `console_reader(cmd_queue)`
- Runs forever on a daemon thread calling `input()`. Each line entered by the user is stripped and pushed onto `cmd_queue`.
- **Why a separate thread?** `input()` blocks until Enter is pressed. Running it on a background thread lets the main thread detect `SW0` disconnects immediately.

#### `handle_client(conn, addr, default_image, invert, dither, pinned_pubkey, pc_priv_key, cmd_queue) -> bool`
1. Drains stale commands from `cmd_queue`.
2. Receives `MSG_PK` (`800B` `ek`) and `MSG_PK_SIG` (`128B` `dev_pubkey || dev_sig`).
3. Checks `dev_pubkey == pinned_pubkey` (if loaded) and calls `verify_ecdsa_p256(dev_pubkey, dev_sig, ek)`.
4. Encapsulates with `ss, ct = ML_KEM_512.encaps(ek)` and takes `aes_key = ss[:16]`.
5. Sends `MSG_CT` (`768B`) and `MSG_CT_SIG` (`sign_ecdsa_p256_raw(pc_priv_key, ek + ct)`).
6. Receives and decrypts `MSG_AES_MSG` (confirming mutual auth + identical shared secret).
7. Sends initial encrypted image.
8. Enters interactive loop:
   - Uses `select.select([conn], [], [], 0.1)` + `conn.recv(1, socket.MSG_PEEK)` to detect `SW0` disconnects immediately without consuming real data.
   - Polls `cmd_queue` for `'q'` (returns `False` to exit), `""` (resend current image), `'demo'` (padlock bitmap), or a file path (strips surrounding quotes and sends that image).

#### `main()`
- Parses CLI flags (`image`, `--invert`, `--no-dither`, `--pin-pubkey`, `--pubkey-file`, `--pc-key`, `--pc-header`, `--gen-pc-key`).
- Loads/generates `pc_key.pem`, loads pinned device pubkey (`--pin-pubkey` overrides `--pubkey-file`, default `credentials.txt`), validates optional initial image, launches `console_reader` thread, binds TCP listening socket (`SO_REUSEADDR` allows instant restart without `"address already in use"` errors), and loops calling `handle_client()`.
