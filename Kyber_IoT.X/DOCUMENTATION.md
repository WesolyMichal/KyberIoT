# KyberIoT — Complete Technical Documentation

Welcome! This documentation explains every file, protocol, hardware concept, and function created or modified in this project.

It is written under a single assumption: **you know the C programming language inside and out, and nothing else** — so concepts like Wi-Fi, TCP/IP, DNS, I²C, MQTT, cryptography, OLED framebuffers, and Python are all explained clearly from first principles using C analogies where helpful.

---

## Documentation Index

Each created or modified source/header file has its own dedicated deep-dive document inside `docs/`:

| File Documented | Documentation File | Summary |
| :--- | :--- | :--- |
| **Big picture & concepts** | *(this file)* | Hardware overview, networking, I²C, MQTT, cryptography, wire protocol, setup & run guide. |
| `my_files/crypto_hw.h`, `my_files/crypto_hw.c` | [docs/crypto_hw.md](docs/crypto_hw.md) | ATECC608A hardware crypto wrapper: TRNG, AES-128 ECB/CBC via `TempKey`, SHA-256 (single & streaming), ECDSA P-256 sign/verify, self-test. |
| `my_files/comms.h`, `my_files/comms.c` | [docs/comms.md](docs/comms.md) | WINC1500 Wi-Fi driver wrapper, DNS lookup, non-blocking TCP sockets, buffered RX stream, binary framing. |
| `my_files/mqtt_simple.h`, `my_files/mqtt_simple.c` | [docs/mqtt_simple.md](docs/mqtt_simple.md) | Minimal MQTT 3.1.1 client built directly on top of `comms.c` (byte-by-byte packet breakdown). |
| `my_files/pc_pubkey.h` | [docs/pc_pubkey.md](docs/pc_pubkey.md) | Auto-generated C header holding the PC's trusted ECDSA P-256 public key. |
| `main.c` | [docs/main.md](docs/main.md) | Top-level superloop, state machine, RAM-reuse strategy, keep-alive timer, `SW0` button, OLED status UI. |
| `my_files/sh1106.h` + `my_files/Kyber/` notes | [docs/sh1106_notes.md](docs/sh1106_notes.md) | The `SH1106_COLUMN_OFFSET` fix (`2` → `0`) and the two ML-KEM-512 fixes identified during integration. |
| `pc_server.py` | [docs/pc_server.md](docs/pc_server.md) | Direct-TCP LAN server & shared library of crypto, framing, image-conversion, key-management, and console helpers. |
| `pc_mqtt.py` | [docs/pc_mqtt.md](docs/pc_mqtt.md) | Cross-network MQTT relay client/server reusing helpers from `pc_server.py`. |

---

## 1. What This Project Does (Big Picture)

Your **PIC-IoT WG** development board (`AC164164`) talks securely over the internet to a **PC** — even when they are on **completely different Wi-Fi networks**:

1. Both devices connect outbound over Wi-Fi/TCP to a public **MQTT broker** (`broker.hivemq.com:1883`), which acts as a dumb message post office (relay).
2. They run a **mutually authenticated, post-quantum key exchange**:
   - The board generates a fresh **ML-KEM-512** keypair using a **hardware True Random Number Generator (TRNG)**.
   - The board proves its identity by signing its ML-KEM public key with its **hardware-locked ECDSA P-256 private key**.
   - The PC verifies the board's identity, runs ML-KEM-512 encapsulation to create a shared secret and ciphertext, and signs both together with the PC's own **ECDSA P-256 private key**.
   - The board verifies the PC's signature in hardware before deriving the shared secret.
3. Both devices take the first 16 bytes of the 32-byte ML-KEM shared secret as an **AES-128** symmetric encryption key.
4. The board sends an encrypted greeting (`"Secret from PIC-IoT!"`).
5. The PC converts any image into a **128×64 monochrome bitmap**, encrypts it page by page with AES-128-CBC (using a fresh random IV per page), and sends it over MQTT to the board.
6. The board decrypts each page using the **ATECC608A** hardware AES engine and displays it live on the **128×64 OLED screen**.
7. Pressing **`SW0`** on the board starts a fresh handshake (or reconnects if the network dropped). Typing an image path on the PC sends a new encrypted image anytime.

---

## 2. Hardware Overview

Think of the PIC-IoT WG board as a small main CPU surrounded by four peripheral chips connected over serial buses:

| Component | What it is | How the CPU talks to it |
| :--- | :--- | :--- |
| **`PIC24FJ128GA705`** | The main 16-bit microcontroller running your C code. Has **128 KB Flash** (code) and **16 KB RAM** (variables/stack). Note that `int` is **16 bits** on Microchip's XC16 compiler (unlike 32 bits on a PC). | It *is* the CPU. |
| **`ATWINC1500`** | A dedicated Wi-Fi + TCP/IP network chip. It handles Wi-Fi radio, WPA2 security, DHCP, DNS, and TCP sockets internally so the PIC24 doesn't have to implement a full TCP/IP stack in software. | **SPI** bus + interrupt pin (wrapped by MCC drivers in `mcc_generated_files/winc/`). |
| **`ATECC608A`** | A dedicated **hardware security chip** ("crypto co-processor"). Provides hardware TRNG, AES-128, SHA-256, and tamper-resistant ECDSA P-256 key storage (private keys stored inside cannot be read out by software). | **I²C2** bus, 7-bit address (8-bit shifted address `0xB0` in CryptoAuthLib). |
| **OLED Display (`SH1106` / `SSD1306`)** | A 128×64 monochrome pixel display (1 bit per pixel = 1024 bytes total). | **I²C1** bus, 7-bit address `0x3C`. |
| **`SW0` / `SW1`** | On-board push buttons wired to pins `RA7` and `RA10`. They are **active-low**: reading `0` means pressed, `1` means released (an internal/external pull-up resistor holds the pin at `1` when unpressed). | Direct GPIO register bits `_RA7` / `_RA10`. |

---

## 3. Core Concepts Explained (For C Programmers)

### 3.1 I²C (Inter-Integrated Circuit)
- A simple **2-wire** serial bus (`SDA` = data, `SCL` = clock) shared by multiple chips.
- One chip is the **master** (the PIC24); others are **slaves** (the ATECC608A on I²C2, the OLED on I²C1).
- Every slave has a unique numeric **address** (e.g., `0x3C` for the OLED).
- The master starts a transfer, sends the slave address, sends/receives bytes, and finishes with a `STOP` condition.
- If a slave acknowledges a byte, it pulls `SDA` low (**ACK**); otherwise it's **NACK** (chip missing, busy, or wrong address).
- In this project, MCC's generated I²C drivers are **interrupt-driven**: starting a transfer returns immediately while hardware interrupts move each byte in the background. That is why **global interrupts must be enabled** (by calling `SYSTEM_Initialize()`) before talking to the OLED or ATECC608A.

### 3.2 Networking: IP, Ports, TCP, DHCP, DNS, NAT, Endianness
- **IPv4 address:** A 32-bit number uniquely identifying a device on a network, written as four decimal bytes like `10.145.218.1` ("dotted-quad" notation).
- **DHCP:** Automatic address assignment. When the board joins a Wi-Fi network, the router hands it a temporary IPv4 address (e.g., `10.145.218.150`).
- **Port:** A 16-bit number (`0..65535`) identifying *which program* on a device a connection is for. For example, MQTT uses port `1883`, and our direct-TCP server uses port `5000`.
- **TCP (Transmission Control Protocol):** Provides a reliable, ordered **byte stream** between two endpoints (a *client* that dials out and a *server* that listens).
  - **Crucial fact for C programmers:** TCP is a **stream**, *not* a message protocol. If the sender calls `send(800 bytes)`, the receiver might get `256`, then `256`, then `288` bytes — or two messages glued together in one `recv()`. That is why every receiver in this project buffers bytes and parses a **length prefix** before processing a message.
- **Byte order (Endianness):** Multi-byte integers in standard internet protocols (TCP ports, IPv4, MQTT lengths) are **big-endian** (most significant byte first, called *network byte order*). The PIC24 CPU is **little-endian** (least significant byte first). Helper macros like `_htons()` ("host to network short") swap bytes when needed. In our own custom 3-byte frame header, `length` is explicitly **little-endian** on both sides.
- **DNS (Domain Name System):** The phonebook of the internet. It translates a human-readable hostname like `"broker.hivemq.com"` into its 32-bit IPv4 address.
- **NAT & Firewalls:** Home routers and phone hotspots give devices *private* IP addresses (like `192.168.x.x` or `10.x.x.x`) that are unreachable from outside the network. Two devices on different networks cannot dial each other directly — which is why both dial *outbound* to a public MQTT broker.

### 3.3 MQTT 3.1.1 (Publish/Subscribe Relay)
MQTT is a very lightweight protocol built on top of TCP, designed for microcontrollers:
- **Broker:** A central server (here `broker.hivemq.com:1883`) that everyone connects to.
- **Topic:** A UTF-8 path string acting like a named mailbox/channel, e.g.:
  - `kyberiot/mwes-7f3a9c/pic_to_pc`
  - `kyberiot/mwes-7f3a9c/pc_to_pic`
- **Subscribe:** A client tells the broker *"send me every message posted to topic X."*
- **Publish:** A client sends `(topic, binary_payload)` to the broker, which forwards it to every client currently subscribed to that topic.
- **QoS 0:** "Fire and forget" — sent once with no MQTT-level acknowledgment (TCP itself still guarantees delivery and order on each leg).
- **Retain = 0:** The broker does not store the message for future subscribers (important so old handshakes are never replayed).
- **Keep-alive & `PINGREQ`:** If a client sends no data for `keepalive` seconds (`60 s` here), the broker assumes it died and closes the TCP connection. Our board sends a tiny 2-byte `PINGREQ` every `25 s` to stay alive.
- **Remaining Length (varint):** Every MQTT packet starts with a 1-byte type/flags header, followed by a 1-to-4-byte base-128 variable-length integer giving the number of bytes remaining in the packet. The MSB (`0x80`) of each byte means "another length byte follows."

### 3.4 Cryptography Primitives Used

| Concept | What it is | Where it's used here |
| :--- | :--- | :--- |
| **TRNG** (True Random Number Generator) | Generates unpredictable random bytes from physical hardware noise (not a deterministic formula like C's `rand()`). | ATECC608A generates `rand_d` (32B), `rand_z` (32B) for ML-KEM, and `IV` (16B) for AES. |
| **SHA-256** (Cryptographic Hash) | One-way function that compresses any byte sequence of any length into a unique fixed **32-byte digest**. Changing even 1 input bit completely changes the digest. | Hashes `ek` (800B) and `ek \|\| ct` (1568B) down to 32 bytes before signing/verifying. |
| **AES-128** (Symmetric Cipher) | Encrypts/decrypts **16-byte blocks** using a shared secret **16-byte key**. Fast and hardware-accelerated on the ATECC608A. | Encrypts the greeting message and all 8 OLED image pages. |
| **ECB vs. CBC mode** | **ECB** encrypts each 16-byte block independently (identical plaintext blocks produce identical ciphertext — leaks patterns in images!). **CBC** XORs each plaintext block with the *previous ciphertext block* (and block 0 with a random 16-byte **IV**), hiding all patterns. | We use **AES-128-CBC** with a fresh random IV on every message and every image page. |
| **PKCS#7 Padding** | Since AES works only on multiples of 16 bytes, PKCS#7 appends `P` bytes each equal to `P` (`1..16`). For example, a 20-byte message gets `12` bytes of value `0x0C` appended to reach `32` bytes. | Used on `"Secret from PIC-IoT!"` (20B → 32B). Not needed on 128-byte OLED pages because `128 = 8 × 16`. |
| **ECDSA P-256** (Digital Signature) | Uses a **keypair**: a secret **private key** (signs a 32-byte hash → 64-byte signature `r \|\| s`) and a shareable **public key** (64 bytes `X \|\| Y`, verifies the signature). Proves *who* sent a message and that it wasn't altered. | **Mutual auth:** Board signs `ek` with ATECC608A slot 0; PC signs `ek \|\| ct` with `pc_key.pem`. |
| **Key Pinning** | Each side keeps a pre-shared, trusted copy of the *other* side's public key instead of blindly trusting whatever key arrives over the network. | PC pins board key in `credentials.txt`; board pins PC key in `my_files/pc_pubkey.h`. |
| **ML-KEM-512** (Post-Quantum KEM) | A standardized (FIPS 203) lattice-based **Key Encapsulation Mechanism** believed to resist future quantum computers. Three operations: `KeyGen` → `(ek 800B, dk)`, `Encaps(ek)` → `(ct 768B, ss 32B)`, `Decaps(dk, ct)` → `ss 32B`. | Establishes the 32-byte shared secret `ss`; we use `ss[0..15]` as the AES-128 key. |
| **Implicit Rejection** | If `ct` is tampered with during `MLKEM_Decaps`, ML-KEM silently outputs a deterministic fake secret `J(z \|\| ct)` instead of crashing (side-channel protection). Our `MLKEM_Decaps` also returns non-zero so the board can display `KEM Verify FAIL`. | Inside `my_files/Kyber/ml_kem_internal.c`. |
| **Replay Attack Prevention** | If the PC only signed `ct`, an attacker could record an old `(ct, sig)` and replay it later. By signing `ek \|\| ct` — where `ek` is freshly generated by hardware TRNG every session — old signatures fail verification. | `MSG_CT_SIG` covers `SHA-256(ek \|\| ct)`. |

### 3.5 OLED Framebuffer Layout (`128 × 64`)
A monochrome 128×64 OLED holds `128 × 64 = 8192` pixels = **1024 bytes**. The controller organizes memory into **8 horizontal bands called *pages*** (each 8 pixels tall and 128 columns wide):

- Page `0` = rows `y = 0..7`, Page `1` = rows `y = 8..15`, …, Page `7` = rows `y = 56..63`.
- Byte index in `s_fb[1024]` is `(y / 8) * 128 + x`.
- Inside each byte, **bit `0`** (`0x01`) is the *top* pixel of that 8-pixel column and **bit `7`** (`0x80`) is the *bottom* pixel.
- Because each page is exactly **128 bytes** (`8 × 16`), one page encrypts cleanly into 8 AES-128-CBC blocks with zero padding!

---

## 4. Wire Protocol Specification

Both direct TCP (`pc_server.py`) and MQTT relay (`pc_mqtt.py` / `mqtt_simple.c`) carry the exact same binary frame format:

```text
+---------------+-------------------+----------------------------+
| msg_type (1B) | length (2B, LE)   | payload (length bytes)     |
+---------------+-------------------+----------------------------+
```

| Name | Byte Value | Direction | `length` | Payload Contents |
| :--- | :---: | :---: | :---: | :--- |
| `MSG_PK` | `0x01` | PIC → PC | `800` | ML-KEM-512 encapsulation key `ek`. |
| `MSG_PK_SIG` | `0x05` | PIC → PC | `128` | `dev_pubkey[64]` (`X \|\| Y`) followed by `sig[64]` (`r \|\| s`) over `SHA-256(ek)`. |
| `MSG_CT` | `0x02` | PC → PIC | `768` | ML-KEM-512 ciphertext `ct`. |
| `MSG_CT_SIG` | `0x07` | PC → PIC | `64` | `sig[64]` (`r \|\| s`) over `SHA-256(ek \|\| ct)` signed by `pc_key.pem`. |
| `MSG_AES_MSG` | `0x03` | PIC → PC | `16 + 16N` | `IV[16]` followed by `AES-128-CBC(ss[0..15], PKCS7(plaintext))`. |
| `MSG_IMAGE_PAGE` | `0x04` | PC → PIC | `145` | `page[1]` (`0..7`) + `IV[16]` + `AES-128-CBC(ss[0..15], page_pixels[128])`. |

### Handshake & Image Streaming Flow

```mermaid
sequenceDiagram
    participant PIC as PIC-IoT WG
    participant Broker as MQTT Broker
    participant PC as pc_mqtt.py

    PIC->>Broker: CONNECT + SUBSCRIBE(pc_to_pic)
    PC->>Broker: CONNECT + SUBSCRIBE(pic_to_pc)
    Note over PIC: TRNG -> rand_d, rand_z<br/>MLKEM_KeyGen() -> ek, dk
    PIC->>Broker: PUBLISH MSG_PK (800B ek)
    Broker->>PC: MSG_PK
    Note over PIC: ATECC608A slot 0 signs SHA-256(ek)
    PIC->>Broker: PUBLISH MSG_PK_SIG (dev_pub 64B || sig 64B)
    Broker->>PC: MSG_PK_SIG
    Note over PC: Check dev_pub == credentials.txt<br/>Verify ECDSA-SHA256(ek)
    Note over PC: (ss, ct) = ML_KEM_512.encaps(ek)<br/>Sign SHA-256(ek || ct) with pc_key.pem
    PC->>Broker: PUBLISH MSG_CT (768B ct)
    PC->>Broker: PUBLISH MSG_CT_SIG (64B sig)
    Broker->>PIC: MSG_CT + MSG_CT_SIG
    Note over PIC: ATECC608A SHA-256(ek || ct)<br/>Verify ECDSA against PC_PUBKEY<br/>MLKEM_Decaps() -> ss
    PIC->>Broker: PUBLISH MSG_AES_MSG (IV || Enc("Secret from PIC-IoT!"))
    Broker->>PC: MSG_AES_MSG
    Note over PC: Decrypt hello -> session_ready = True
    loop page = 0..7
        PC->>Broker: PUBLISH MSG_IMAGE_PAGE (page || IV || Enc(128B))
        Broker->>PIC: MSG_IMAGE_PAGE
        Note over PIC: AES-128-CBC decrypt into OLED RAM<br/>and refresh display
    end
```

---

## 5. Setup & Quick Start

### Firmware (MPLAB X)
1. Ensure the project includes:
   - **Sources:** `main.c`, `my_files/comms.c`, `my_files/crypto_hw.c`, `my_files/mqtt_simple.c`, `my_files/sh1106.c`, `my_files/Kyber/*.c`
   - **Headers:** `my_files/comms.h`, `my_files/crypto_hw.h`, `my_files/mqtt_simple.h`, `my_files/pc_pubkey.h`, `my_files/sh1106.h`
2. Set `WIFI_SSID` and `WIFI_PASS` in `main.c` (and optionally change `MQTT_CLIENT_ID` / `MQTT_TOPIC_TX` / `MQTT_TOPIC_RX` to a unique string matching `--topic-prefix`).
3. Generate your PC ECDSA keypair (creates `pc_key.pem` and writes `my_files/pc_pubkey.h`):
   ```powershell
   python pc_mqtt.py --gen-pc-key
   ```
4. Build and flash the PIC-IoT WG in MPLAB X.

### PC Dependencies & Commands
```powershell
pip install kyber-py cryptography paho-mqtt pillow
```
*(Pillow is only required if sending PNG/JPG/BMP images instead of the built-in padlock demo.)*

- **Cross-network MQTT relay:**
  ```powershell
  python pc_mqtt.py
  python pc_mqtt.py path\to\image.png
  python pc_mqtt.py logo.png --no-dither --invert
  ```
- **Same-network direct TCP backup:**
  ```powershell
  python pc_server.py
  ```
- **Pinning the board's public key:** Copy the 128-hex-char string printed in `[SIG] Device pubkey: ...` into `credentials.txt`. Future runs reject any board whose key does not match.
- **Interactive terminal controls:**
  - Type/paste an image path → converts, encrypts with fresh IVs, sends to OLED
  - `Enter` → resends the current image
  - `demo` → sends the built-in padlock bitmap
  - `q` → quits
- **On-board `SW0` button:** Re-runs the ML-KEM-512 + mutual ECDSA handshake (or reconnects Wi-Fi/TCP/MQTT if dropped).

---

## 6. Security Notes & Possible Future Improvements

- **Keep `pc_key.pem` private.** Never commit it to Git or share it.
- **Message integrity:** AES-128-CBC hides data from passive eavesdroppers, but does not by itself include an authentication tag. Adding HMAC-SHA256 per frame using the unused second half of the ML-KEM secret (`ss[16..31]`) would detect bit-flips or injected frames on a public broker.
- **Post-quantum auth:** Key exchange is post-quantum (ML-KEM-512), while identity signatures use classical ECDSA P-256 due to the ATECC608A hardware. A hybrid or post-quantum signature scheme (e.g., ML-DSA) would be required for full end-to-end quantum resistance.
