# `main.c`

The top-level embedded application running on the `PIC24FJ128GA705`. It ties together Wi-Fi (`comms.c`), MQTT (`mqtt_simple.c`), hardware crypto (`crypto_hw.c`), ML-KEM-512 (`my_files/Kyber/`), the OLED (`sh1106.c`), the MCC timeout driver, and the `SW0` button.

---

## Architecture: Cooperative Superloop + Finite State Machine

Embedded firmware with no operating system cannot call blocking functions like `sleep(5)` or `recv()` without freezing button presses, Wi-Fi events, and keep-alive timers. Instead, `main.c` uses a classic **non-blocking superloop**:

```text
while (1) {
    Comms_Poll();                  // Pump WINC1500 SPI events & callbacks
    timeout_callNextCallback();    // Fire due software timers (MQTT PINGREQ)
    check SW0 button edge;         // Instant reconnect / new handshake
    send PINGREQ if g_ping_due;    // Keep broker from closing idle socket
    switch (app_st) { ... }        // Advance one non-blocking step
}
```

---

## Configuration Macros

| Macro | Default | Purpose |
| :--- | :--- | :--- |
| `WIFI_SSID` / `WIFI_PASS` | `"AndroidAP1890"` / `"uegc4562"` | WPA/WPA2-PSK Wi-Fi credentials. |
| `MQTT_BROKER_HOST` | `"broker.hivemq.com"` | Public MQTT broker hostname resolved via DNS. |
| `MQTT_BROKER_PORT` | `1883u` | Standard unencrypted MQTT TCP port. |
| `MQTT_CLIENT_ID` | `"pic-iot-kyber-7f3a9c"` | Unique ID identifying this board to the broker (two clients using the same ID kick each other off!). |
| `MQTT_TOPIC_TX` | `"kyberiot/mwes-7f3a9c/pic_to_pc"` | Topic the board publishes to (PC subscribes here). |
| `MQTT_TOPIC_RX` | `"kyberiot/mwes-7f3a9c/pc_to_pic"` | Topic the board subscribes to (PC publishes here). |
| `MQTT_KEEPALIVE_SEC` | `60u` | Value advertised in MQTT `CONNECT`. Broker expects traffic/PING within this window. |
| `MQTT_PING_MS` | `25000UL` | Interval (`25 s`) for sending `PINGREQ` — safely under half of `60 s`. |
| `MSG_PK`, `MSG_CT`, `MSG_AES_MSG`, `MSG_IMAGE_PAGE`, `MSG_PK_SIG`, `MSG_CT_SIG` | `0x01`, `0x02`, `0x03`, `0x04`, `0x05`, `0x07` | Wire protocol frame type IDs (see [DOCUMENTATION.md](../DOCUMENTATION.md#4-wire-protocol-specification)). |
| `OLED_PAGE_BYTES` / `OLED_NUM_PAGES` | `128u` / `8u` | SH1106 geometry (`128 × 8 = 1024B`). |

---

## Static RAM Usage & Buffer Reuse

The `PIC24FJ128GA705` has only **16 KB of RAM** total:
- `ml_ctx` (`MLKEM_512_ctx`): ~6.5 KB (holds keypair, `H(ek)`, `rand_z`, `ciphertext`, `ss_key`, and working polynomials).
- `g_rx_buf` in `comms.c`: 1 KB.
- `s_fb` in `sh1106.c`: 1 KB.
- `io_buf[800]`: **One single 800-byte shared scratch buffer** reused across every stage (outgoing `ek`, incoming `ct`, incoming `MSG_CT_SIG`, and incoming `MSG_IMAGE_PAGE`) instead of allocating four separate buffers!

---

## State Machine (`AppState`)

| State | Waiting For | Action on Success | Next State |
| :--- | :--- | :--- | :--- |
| `APP_WAIT_WIFI` | `Comms_GetState() == COMMS_WIFI_CONNECTED` | Calls `Comms_ConnectTcpHost(MQTT_BROKER_HOST, 1883)`. | `APP_WAIT_TCP` |
| `APP_WAIT_TCP` | `Comms_GetState() == COMMS_TCP_CONNECTED` | Calls `Mqtt_SendConnect(MQTT_CLIENT_ID, 60)`. | `APP_WAIT_MQTT_CONNACK` |
| `APP_WAIT_MQTT_CONNACK` | `MQTT_EVT_CONNACK` | Calls `Mqtt_SendSubscribe(1, MQTT_TOPIC_RX)` and starts 25 s `g_ping_timer`. | `APP_WAIT_MQTT_SUBACK` |
| `APP_WAIT_MQTT_SUBACK` | `MQTT_EVT_SUBACK` | Calls `send_signed_ek()` (TRNG + KeyGen + ECDSA sign + publish `MSG_PK` and `MSG_PK_SIG`). | `APP_WAIT_CT` |
| `APP_WAIT_CT` | `MQTT_EVT_FRAME` with `MSG_CT` (`768B`) | Copies `ct` into `ml_ctx` (`SetCipherText`), computes streaming `SHA-256(ek \|\| ct)` into `ct_digest[32]` via `CryptoHW_Sha256Pair()`. | `APP_WAIT_CT_SIG` |
| `APP_WAIT_CT_SIG` | `MQTT_EVT_FRAME` with `MSG_CT_SIG` (`64B`) | Verifies `ct_digest` against `PC_PUBKEY` via `CryptoHW_VerifyDigest()`. Only if valid: calls `MLKEM_Decaps()`, checks `dec_res == 0`, reads `ss[32]`, PKCS#7-pads `"Secret from PIC-IoT!"`, generates random 16B IV, encrypts with `CryptoHW_AesCbcEncrypt()`, publishes `MSG_AES_MSG`. | `APP_WAIT_IMAGE` |
| `APP_WAIT_IMAGE` | `MQTT_EVT_FRAME` with `MSG_IMAGE_PAGE` (`145B`) | Checks `page < 8`. Clears OLED when `page == 0`. Decrypts `io_buf[17..144]` (128B) using IV `io_buf[1..16]` directly into `SH1106_GetBuffer() + page * 128`, then calls `SH1106_UpdateAll()`. **Stays in `APP_WAIT_IMAGE`** so the PC can push new pictures indefinitely. | `APP_WAIT_IMAGE` |
| `APP_ERROR` | `SW0` press | Displays error message until user presses `SW0`. | *(reset by `SW0`)* |

---

## Detailed Function Reference

### `ping_timer_cb` *(static)*
```c
static uint32_t ping_timer_cb(void *payload)
```
- Called by MCC's `timeout_callNextCallback()` every `25 s`.
- Simply sets `g_ping_due = true` (keeps the timer callback tiny and non-blocking) and returns `timeout_mSecToTicks(MQTT_PING_MS)` so MCC automatically reschedules it.
- The actual `Mqtt_SendPing()` runs inside `main()`'s loop.

### `pkcs7_pad` *(static)*
```c
static uint16_t pkcs7_pad(const uint8_t *in, uint16_t in_len, uint8_t *out)
```
- Computes `pad = 16 - (in_len % 16)` (always `1..16`, even when `in_len` is already a multiple of 16, matching standard PKCS#7 so the receiver can unambiguously strip padding).
- Copies `in` into `out` and fills the trailing `pad` bytes with the byte value `pad`.
- Returns `in_len + pad`.

### `oled_status` *(static)*
```c
static void oled_status(const char *line1, const char *line2)
```
- Clears the OLED framebuffer, draws `line1` at `(0, 0)` and optional `line2` (if non-`NULL`) at `(0, 12)` in font scale `1`, and calls `SH1106_Update()`.

### `send_signed_ek` *(static)*
```c
static bool send_signed_ek(void)
```
1. Generates two fresh 32-byte TRNG seeds (`rand_d`, `rand_z`) with `CryptoHW_GetRandom32()`.
2. Runs `MLKEM_KeyGen(&ml_ctx, rand_d, rand_z)`.
3. Extracts the 800-byte encapsulation key `ek` into `io_buf` with `GetEncKey(&ml_ctx, io_buf, 800, 0)`.
4. Publishes `MSG_PK` (`800B`).
5. Reads ATECC608A slot 0's 64-byte P-256 public key into `pk_sig_pkt[0..63]` (`CryptoHW_GetPublicKey`).
6. Computes `SHA-256(ek)` and signs it with slot 0 into `pk_sig_pkt[64..127]` (`CryptoHW_SignMessage`).
7. Publishes `MSG_PK_SIG` (`128B`).
8. Updates OLED to `"Sent signed ek"` / `"Waiting for ct..."` and returns `true`.

### `SW0` Button Edge Detection (inside `main`)
```c
bool sw0_now = (SW0_GetValue() == 0);   // active-low: 0 means pressed
bool sw0_pressed = sw0_now && !sw0_prev;
sw0_prev = sw0_now;
```
- **Why edge-detect?** Holding `SW0` down for 200 ms would otherwise trigger thousands of reconnects. Comparing `sw0_now && !sw0_prev` triggers exactly **once per press**.
- **Smart behavior on press:**
  - Zeroes `ss` with `memset()` to wipe the old session key.
  - If MQTT is already connected and subscribed (`APP_WAIT_CT`, `APP_WAIT_CT_SIG`, or `APP_WAIT_IMAGE`), simply calls `send_signed_ek()` for an instant fresh handshake without re-doing Wi-Fi/DNS/TCP.
  - Otherwise (e.g., from `APP_ERROR` or dropped socket), deletes `g_ping_timer`, closes TCP, re-initializes Wi-Fi if needed, and restarts at `APP_WAIT_WIFI`.
