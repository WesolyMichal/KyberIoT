# `my_files/mqtt_simple.h` & `my_files/mqtt_simple.c`

A minimal, zero-heap **MQTT 3.1.1** client written in pure C directly on top of `comms.h`.

> Read Section 3.3 (MQTT Basics) of [DOCUMENTATION.md](../DOCUMENTATION.md) first if publish/subscribe or brokers are new.

---

## Why Write a Tiny Custom MQTT Client?

MCC already generates files under `mcc_generated_files/mqtt/`, but they are tightly coupled to Microchip's legacy Google Cloud IoT Core example and scheduler. For our relay, we only need **four outgoing packets** and **four incoming packet types** at QoS 0 (`retain = 0`), which takes ~250 lines of straightforward C with zero hidden dynamic memory allocation and zero large extra buffers.

---

## MQTT 3.1.1 Packet Format Primer

Every MQTT packet has three parts:

```text
[ Fixed Header (2..5B) ][ Variable Header (depends on type) ][ Payload (optional) ]
```

1. **Byte 0:** Upper 4 bits = packet type, lower 4 bits = flags:
   - `0x10` = `CONNECT` (client → broker)
   - `0x20` = `CONNACK` (broker → client)
   - `0x30` = `PUBLISH` (bidirectional, QoS 0, retain 0)
   - `0x82` = `SUBSCRIBE` (client → broker; MQTT spec requires lower nibble `0010`)
   - `0x90` = `SUBACK` (broker → client)
   - `0xC0` = `PINGREQ` (client → broker)
   - `0xD0` = `PINGRESP` (broker → client)
2. **Remaining Length (1..4 bytes):** Variable-length base-128 integer encoding the total byte count *after* the fixed header.
   - Each byte carries 7 data bits (`value % 128`).
   - Bit `7` (`0x80`) is `1` if another length byte follows, `0` on the last byte.
   - Example: `830` bytes = `0x3E | 0x80` (`0xBE`), followed by `0x06` (`62 + 6 × 128 = 830`).
3. **Strings in MQTT:** Always prefixed by a **2-byte big-endian length**, with **no** NUL terminator (`'\0'`).

---

## Return Events (`Mqtt_Event`)

| Value | Meaning |
| :--- | :--- |
| `MQTT_EVT_NONE` | Either not enough bytes have arrived yet, or an irrelevant packet was skipped. Keep polling. |
| `MQTT_EVT_CONNACK` | Broker accepted our `CONNECT` (`return code == 0`). Safe to `SUBSCRIBE`. |
| `MQTT_EVT_SUBACK` | Broker confirmed our `SUBSCRIBE`. Safe to start publishing/receiving. |
| `MQTT_EVT_PINGRESP` | Broker answered our keep-alive `PINGREQ`. |
| `MQTT_EVT_FRAME` | An incoming `PUBLISH` contained a complete inner binary frame; `out_msg_type`, `out_payload`, and `out_len` are now filled in. |
| `MQTT_EVT_ERROR` | TCP closed, broker rejected `CONNECT`, malformed Remaining Length, or inner frame exceeded `max_len`. |

---

## Detailed Function Reference

### `encode_rem_len` *(static)*
```c
static uint8_t encode_rem_len(uint32_t rem_len, uint8_t out[4])
```
- Converts `rem_len` into MQTT's 1–4 byte base-128 encoding inside `out`.
- Returns how many bytes (`1..4`) were written.

### `send_u16_be` *(static)*
```c
static bool send_u16_be(uint16_t v)
```
- Splits a 16-bit integer into big-endian `{ MSB, LSB }` and calls `Comms_Send(b, 2)`.

---

### `Mqtt_SendConnect`
```c
bool Mqtt_SendConnect(const char *client_id, uint16_t keepalive_sec)
```
Sends the MQTT `CONNECT` packet:
```text
0x10                         (CONNECT)
<rem_len>                    (10 + 2 + strlen(client_id))
0x00 0x04 'M' 'Q' 'T' 'T'    (Protocol Name)
0x04                         (Protocol Level 4 = MQTT 3.1.1)
0x02                         (Connect Flags: bit 1 = Clean Session)
<keepalive MSB> <keepalive LSB>
<id_len MSB> <id_len LSB>
<client_id bytes...>
```
- **Clean Session (`0x02`):** Tells the broker to discard any old queued state when we reconnect — prevents stale messages from prior runs.

---

### `Mqtt_SendSubscribe`
```c
bool Mqtt_SendSubscribe(uint16_t packet_id, const char *topic)
```
Sends the MQTT `SUBSCRIBE` packet:
```text
0x82                         (SUBSCRIBE, required flag bits 0010)
<rem_len>                    (2 + 2 + strlen(topic) + 1)
<packet_id MSB> <LSB>
<topic_len MSB> <LSB>
<topic bytes...>
0x00                         (Requested QoS 0)
```

---

### `Mqtt_PublishFrame`
```c
bool Mqtt_PublishFrame(const char *topic, uint8_t msg_type, const uint8_t *payload, uint16_t len)
```
Publishes our project's exact 3-byte-framed binary message directly as the MQTT payload:
```text
0x30                         (PUBLISH, QoS 0, DUP=0, RETAIN=0)
<rem_len>                    (2 + strlen(topic) + 3 + len)
<topic_len MSB> <LSB>
<topic bytes...>
<msg_type> <len_lo> <len_hi> (our inner little-endian frame header)
<payload bytes...>
```
- **RAM efficiency:** Writes header segments and `payload` sequentially via `Comms_Send()` instead of copying 800+ bytes into a temporary assembly buffer.

---

### `Mqtt_SendPing`
```c
bool Mqtt_SendPing(void)
```
Sends `{ 0xC0, 0x00 }` (`PINGREQ`, Remaining Length = `0`). Must be sent periodically before `keepalive_sec` expires (we send it every `25 s` with a `60 s` keep-alive).

---

### `Mqtt_Poll`
```c
Mqtt_Event Mqtt_Poll(uint8_t *out_msg_type, uint8_t *out_payload, uint16_t max_len, uint16_t *out_len)
```
Non-blocking parser that peeks into `Comms`'s RX buffer without losing bytes if a packet arrives split across multiple TCP segments:

1. **Need header bytes:** If `Comms_RxAvailable() < 2`, return `MQTT_EVT_ERROR` (if closed) or `MQTT_EVT_NONE`.
2. **Decode Remaining Length:** Peeks up to 5 bytes (`hdr[0..4]`) and decodes `hdr[1..]` as base-128 varint. Returns `MQTT_EVT_NONE` if the varint itself is incomplete, or `MQTT_EVT_ERROR` if >4 length bytes or total >65535.
3. **Wait for full packet:** Computes `total_len = hdr_len + rem_len`. If fewer than `total_len` bytes are buffered, returns `MQTT_EVT_NONE` (nothing consumed yet!).
4. **Dispatch on `type = hdr[0] & 0xF0`:**
   - **`0x20` (`CONNACK`):** Peeks the 4-byte packet (`0x20 0x02 <flags> <return_code>`), consumes it, and returns `MQTT_EVT_CONNACK` if `return_code == 0`, else `MQTT_EVT_ERROR`.
   - **`0x90` (`SUBACK`):** Consumes packet and returns `MQTT_EVT_SUBACK`.
   - **`0xD0` (`PINGRESP`):** Consumes packet and returns `MQTT_EVT_PINGRESP`.
   - **`0x30` (`PUBLISH`):**
     1. Consumes fixed header.
     2. Reads 2-byte big-endian `topic_len`.
     3. Checks QoS bits `(hdr[0] >> 1) & 0x03`; if `QoS > 0`, accounts for the extra 2-byte Packet Identifier after the topic.
     4. Consumes topic (+ optional packet ID).
     5. Reads our 3-byte inner frame header (`fhdr[0] = msg_type`, `fhdr[1..2] = frame_len` little-endian) and consumes it.
     6. Validates `frame_len <= remaining_mqtt_payload` and `frame_len <= max_len` (prevents buffer overflow).
     7. Reads `frame_len` bytes straight into `out_payload` via `Comms_Recv()`.
     8. Discards any extra trailing bytes if present, and returns `MQTT_EVT_FRAME`.
   - **Anything else:** Consumes `total_len` bytes and returns `MQTT_EVT_NONE`.
