# `pc_mqtt.py`

Cross-network **MQTT relay** server for talking to the PIC-IoT WG across different Wi-Fi networks, home routers, or phone hotspots. It imports and reuses all crypto, image-conversion, key-management, and console helpers from [pc_server.py](pc_server.md).

---

## Extra Python Concepts (Compared to `pc_server.py`)

| Python Construct | C Equivalent / Meaning |
| :--- | :--- |
| `class KyberMqttRelay:` | Like a C `struct` bundled together with all functions (*methods*) that operate on that struct pointer (`self` ≈ `KyberMqttRelay *this`). |
| `threading.Lock()` / `with self.lock:` | Exact equivalent of a `pthread_mutex_t` lock/unlock pair protecting shared fields accessed by both the MQTT background thread and the main console thread. |
| `self.client.loop_start()` | Spawns a background thread managed by `paho-mqtt` that handles TCP reading/writing, MQTT keep-alive `PINGREQ`s, and calls `on_connect` / `on_message` whenever events arrive. |
| `CallbackAPIVersion.VERSION2` | `paho-mqtt` v2.0 changed callback signatures slightly; checking `hasattr(mqtt, "CallbackAPIVersion")` lets the script work cleanly on both v1.x and v2.x. |

---

## Constants

| Name | Default | Meaning |
| :--- | :--- | :--- |
| `DEFAULT_BROKER` | `"broker.hivemq.com"` | Public MQTT broker hostname (must match `MQTT_BROKER_HOST` in `main.c`). |
| `DEFAULT_PORT` | `1883` | Standard MQTT TCP port. |
| `DEFAULT_TOPIC_PREFIX` | `"kyberiot/mwes-7f3a9c"` | Unique namespace prefix so strangers on the public broker don't collide. Expands to `<prefix>/pic_to_pc` (RX) and `<prefix>/pc_to_pic` (TX). |

---

## Helper Functions

### `pack_frame(msg_type, payload) -> bytes`
- Returns `struct.pack("<BH", msg_type, len(payload)) + payload` — the exact 3-byte little-endian-framed binary packet placed inside each MQTT `PUBLISH`.

### `unpack_frame(data) -> tuple[int, bytes]`
- Validates `len(data) >= 3`, unpacks `(msg_type, length)`, verifies `len(data) >= 3 + length`, and returns `(msg_type, data[3 : 3 + length])`. Raises `ValueError` if truncated.

---

## `KyberMqttRelay` Class Reference

### `__init__(self, broker, port, topic_prefix, pinned_pubkey, pc_priv_key, default_image, invert, dither)`
- Stores broker settings and computes:
  - `self.topic_rx = f"{topic_prefix}/pic_to_pc"`
  - `self.topic_tx = f"{topic_prefix}/pc_to_pic"`
- Initializes session state protected by `self.lock`:
  - `self.ek = None` (latest 800B ML-KEM public key from the board)
  - `self.aes_key = None` (16B session key `ss[:16]`)
  - `self.session_ready = False` (set `True` only after decrypting the board's `MSG_AES_MSG` hello)
- Instantiates `paho.mqtt.client.Client` and registers `self.on_connect` and `self.on_message`.

### `load_fb(self, path) -> bytes`
- Calls `load_image_to_sh1106()` when `path` is given, or `make_demo_framebuffer()` when `path` is `None`.

### `publish_frame(self, msg_type, payload)`
- Calls `self.client.publish(self.topic_tx, pack_frame(msg_type, payload), qos=0, retain=False)`.

### `send_encrypted_image(self, path)`
- Thread-safely snapshots `self.aes_key` and `self.session_ready` under `self.lock`. Aborts with a warning if no secured session is active.
- Loads the 1024-byte framebuffer, splits into 8 × 128-byte pages, encrypts each with a fresh random IV (`aes128_cbc_encrypt_raw()`), publishes `MSG_IMAGE_PAGE` (`[page][IV][CT]`), and waits `80 ms` between pages so the PIC's 1024-byte RX buffer doesn't overflow.

### `on_connect(self, client, userdata, flags, reason_code, properties=None)`
- Called automatically by `paho-mqtt` once MQTT `CONNACK` arrives.
- If `reason_code == 0`, subscribes to `self.topic_rx` at QoS `0` and logs readiness. Otherwise prints the failure code.

### `on_message(self, client, userdata, msg)`
Runs on `paho-mqtt`'s background thread every time a packet arrives on `pic_to_pc`:

1. Unpacks `(msg_type, payload)` with `unpack_frame()`; logs and ignores malformed payloads.
2. **`MSG_PK` (`0x01`, `800B`):** Resets session state (`self.ek = payload`, `self.aes_key = None`, `self.session_ready = False`) under `self.lock`. That means pressing **`SW0`** on the board cleanly starts a brand-new handshake with zero stale state.
3. **`MSG_PK_SIG` (`0x05`, `128B`):**
   - Reads `self.ek`, splits `dev_pubkey = payload[:64]` and `dev_sig = payload[64:]`.
   - Rejects if `pinned_pubkey` is configured and doesn't match `dev_pubkey`.
   - Calls `verify_ecdsa_p256(dev_pubkey, dev_sig, ek)` — rejects on `InvalidSignature`.
   - Runs `ss, ct = ML_KEM_512.encaps(ek)` and stores `self.aes_key = ss[:16]`.
   - Publishes `MSG_CT` (`768B`), waits **`50 ms`** so the PIC processes `ct` cleanly, then signs `ek + ct` with `sign_ecdsa_p256_raw()` and publishes `MSG_CT_SIG` (`64B`).
4. **`MSG_AES_MSG` (`0x03`):**
   - Decrypts payload with `aes128_cbc_decrypt(aes_key, payload)` and prints the board's greeting.
   - Sets `self.session_ready = True`.
   - Spawns a short-lived **daemon thread** to call `self.send_encrypted_image(self.current_path)` — this is critical so the `time.sleep(0.08)` calls inside `send_encrypted_image()` don't stall `paho-mqtt`'s network callback thread!

### `run(self)`
- Starts the `console_reader` daemon thread.
- Connects to `(self.broker, self.port)` with `keepalive=60` and calls `self.client.loop_start()`.
- Main loop polls `cmd_queue.get(timeout=0.2)`:
  - `'q'` → breaks out cleanly.
  - `""` → resends `self.current_path`.
  - `'demo'` → switches to built-in padlock bitmap.
  - Any other text → strips quotes, tests loading the image with `self.load_fb()` before updating `self.current_path`, and sends it over MQTT.
- `finally:` always calls `self.client.loop_stop()` and `self.client.disconnect()` even on `Ctrl+C`.

### `main()`
- Parses CLI arguments (`image`, `--broker`, `--port`, `--topic-prefix`, `--invert`, `--no-dither`, `--pin-pubkey`, `--pubkey-file`, `--pc-key`, `--pc-header`, `--gen-pc-key`).
- Loads/generates PC signing keypair (`pc_key.pem` → `my_files/pc_pubkey.h`).
- Loads pinned board public key (`--pin-pubkey` overrides `credentials.txt`).
- Pre-validates optional initial image path.
- Instantiates `KyberMqttRelay` and calls `relay.run()`.
