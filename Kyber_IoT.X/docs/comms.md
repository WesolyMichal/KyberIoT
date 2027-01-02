# `my_files/comms.h` & `my_files/comms.c`

This module manages the onboard **ATWINC1500** Wi-Fi module, **DNS hostname lookup**, **non-blocking TCP sockets**, and **buffered stream reception**.

> Read Section 3.2 (Networking Basics) of [DOCUMENTATION.md](../DOCUMENTATION.md) first if TCP, DHCP, DNS, or endianness are new.

---

## How the WINC1500 Works (Mental Model)

Unlike a PC OS with blocking `recv()`, the WINC1500 is an **event-driven co-processor**:

1. You call a function like `m2m_wifi_connect()`, `gethostbyname()`, `connect()`, or `recv()`. It sends a command over SPI and **returns immediately** — the operation hasn't finished yet!
2. Later, when your `while (1)` loop calls `Comms_Poll()` (which calls `m2m_wifi_handle_events(NULL)`), the WINC1500 reports finished events by **calling back** into your registered C function pointers:
   - `wifi_cb` — Wi-Fi association and DHCP IP events.
   - `resolve_cb` — DNS lookup results.
   - `socket_cb` — TCP connect completion and incoming data chunks.
3. **Important:** Those callbacks do *not* run inside hardware interrupts; they run synchronously inside `Comms_Poll()`. That means there are no race conditions between `Comms_Poll()` and your main loop as long as you call `Comms_Poll()` often.

### Why Bypass MCC's `wifi_service.c`?
MCC's generated `wifi_service.c` is hard-wired to connect to Google Cloud IoT Core's MQTT broker and run its own provisioning state machine. Calling the WINC1500 driver directly from `comms.c` keeps our code much smaller, simpler, and completely under our control.

### Why `shared_networking_params` Is Still Here
Even though `comms.c` does not use `shared_networking_params`, MCC's `mcc_generated_files/cloud/wifi_service.c` is still compiled in the MPLAB X project and includes `my_files/comms.h`, expecting the `shared_networking_params_t` type and the global variable `shared_networking_params` to exist at link time. Keeping them avoids `undefined reference to '_shared_networking_params'` linker errors.

---

## State Machine (`Comms_State`)

```text
COMMS_IDLE
    │  Comms_Init(ssid, pass)
    ▼
COMMS_WIFI_CONNECTING
    │  wifi_cb: M2M_WIFI_REQ_DHCP_CONF (IP acquired)
    ▼
COMMS_WIFI_CONNECTED ◄────────── Comms_CloseTcp() ───────────┐
    │                                                        │
    ├── Comms_ConnectTcp(ip, port) ───────────────────┐      │
    │                                                 ▼      │
    └── Comms_ConnectTcpHost(host, port)     COMMS_TCP_CONNECTING
            │                                         │
            ▼                                         │ socket_cb: SOCKET_MSG_CONNECT (err==0)
    COMMS_DNS_RESOLVING                               ▼
            │  resolve_cb: IP != 0           COMMS_TCP_CONNECTED
            └────────────────────────────────────────────────┘
            (any failure / Wi-Fi drop -> COMMS_ERROR)
```

---

## Internal Static State

| Variable | Type / Size | Purpose |
| :--- | :--- | :--- |
| `g_state` | `volatile Comms_State` | Current Wi-Fi / DNS / TCP state. |
| `g_sock` | `SOCKET` (`int8_t`) | WINC1500 socket handle (`-1` when closed). |
| `g_ip_str` | `char[16]` | Board's DHCP IPv4 address formatted as `"x.x.x.x"`. |
| `g_pending_port` | `uint16_t` | Port saved by `Comms_ConnectTcpHost()` until `resolve_cb()` fires. |
| `g_winc_rx_chunk` | `uint8_t[256]` | Temporary buffer WINC1500 copies each incoming TCP segment into. |
| `g_rx_buf` | `uint8_t[1024]` | Linear FIFO byte queue holding unread incoming TCP bytes (`COMMS_RX_BUF_SIZE = 1024`). |
| `g_rx_len` | `volatile uint16_t` | Number of valid unread bytes currently sitting at `g_rx_buf[0 .. g_rx_len-1]`. |
| `g_tcp_closed` | `volatile bool` | Set to `true` when the remote side closes the TCP connection (or on receive error). |

> **Buffer sizing check:** The largest incoming packet in MQTT mode is `MSG_CT` (`768B` + `3B` frame header + `~34B` MQTT header ≈ `805B`), which fits inside `1024B`.

---

## Internal Functions & Callbacks

### `start_tcp_connect_ip` *(static)*
```c
static bool start_tcp_connect_ip(uint32_t ip_nbo, uint16_t port)
```
- Creates a TCP socket with `socket(AF_INET, SOCK_STREAM, 0)` (`AF_INET` = IPv4, `SOCK_STREAM` = TCP).
- Zeroes `struct sockaddr_in addr`, sets `sin_family = AF_INET`, converts `port` to big-endian network byte order via `_htons(port)`, and sets `sin_addr.s_addr = ip_nbo` (already in network byte order).
- Calls `connect()`. On immediate failure closes the socket and sets `COMMS_ERROR`; otherwise sets `COMMS_TCP_CONNECTING` and waits for `SOCKET_MSG_CONNECT`.

### `wifi_cb` *(static)*
- `M2M_WIFI_RESP_CON_STATE_CHANGED`: On `M2M_WIFI_DISCONNECTED`, clears `g_ip_str`, closes `g_sock` if open, and sets `g_state = COMMS_ERROR`.
- `M2M_WIFI_REQ_DHCP_CONF`: Fires once the router assigns an IP address. `msg` points to 4 raw bytes (`ip[0]..ip[3]`). Formats them into `g_ip_str` with `snprintf()` and sets `g_state = COMMS_WIFI_CONNECTED`.

### `resolve_cb` *(static)*
- Fires in response to `gethostbyname()`.
- Ignores stray responses if `g_state != COMMS_DNS_RESOLVING`.
- If `u32ServerIP == 0`, DNS lookup failed → `g_state = COMMS_ERROR`.
- Otherwise calls `start_tcp_connect_ip(u32ServerIP, g_pending_port)`.

### `socket_cb` *(static)*
- Ignores events for any socket other than `g_sock`.
- `SOCKET_MSG_CONNECT`: If `conn->s8Error == 0`, sets `COMMS_TCP_CONNECTED`, resets `g_tcp_closed = false` and `g_rx_len = 0`, and arms the **first** asynchronous `recv(g_sock, g_winc_rx_chunk, 256, 0)`. Otherwise closes the socket and sets `COMMS_ERROR`.
- `SOCKET_MSG_RECV`:
  - If `rx->s16BufferSize > 0`: copies up to `COMMS_RX_BUF_SIZE - g_rx_len` bytes onto the end of `g_rx_buf`, increments `g_rx_len`, and **immediately re-arms `recv()`** so the next TCP chunk can arrive.
  - Otherwise (`<= 0`): remote peer closed the connection (or error) → sets `g_tcp_closed = true`.

---

## Public API Reference

| Function | Signature | Behavior |
| :--- | :--- | :--- |
| `Comms_Init` | `bool Comms_Init(const char *ssid, const char *password)` | Resets globals, initializes WINC1500 BSP (`nm_bsp_init`), Wi-Fi driver (`m2m_wifi_init` with `wifi_cb`), socket subsystem (`socketInit`), registers `socket_cb` + `resolve_cb`, and calls `m2m_wifi_connect()` with `M2M_WIFI_SEC_WPA_PSK` across all channels (`M2M_WIFI_CH_ALL`). |
| `Comms_Poll` | `void Comms_Poll(void)` | Calls `m2m_wifi_handle_events(NULL)`. Must be called continuously in `main`'s `while (1)` loop. |
| `Comms_GetState` | `Comms_State Comms_GetState(void)` | Returns current `g_state`. |
| `Comms_GetIpStr` | `const char *Comms_GetIpStr(void)` | Returns the board's DHCP IPv4 string (e.g., `"10.145.218.150"`), or `""` before DHCP completes. |
| `Comms_ConnectTcp` | `bool Comms_ConnectTcp(const char *server_ip, uint16_t port)` | Requires `COMMS_WIFI_CONNECTED`. Parses dotted-quad IPv4 string via `nmi_inet_addr()` and calls `start_tcp_connect_ip()`. Used by direct-TCP mode (`pc_server.py`). |
| `Comms_ConnectTcpHost` | `bool Comms_ConnectTcpHost(const char *hostname, uint16_t port)` | Requires `COMMS_WIFI_CONNECTED`. Saves `g_pending_port`, sets `COMMS_DNS_RESOLVING`, and issues `gethostbyname()`. Used by MQTT mode (`"broker.hivemq.com"`). |
| `Comms_CloseTcp` | `void Comms_CloseTcp(void)` | Closes `g_sock` if open, resets `g_rx_len = 0` and `g_tcp_closed = false` (so old bytes never pollute the next connection), and returns to `COMMS_WIFI_CONNECTED` if it was resolving/connecting/connected. |
| `Comms_Send` | `bool Comms_Send(const uint8_t *data, uint16_t len)` | Requires `COMMS_TCP_CONNECTED`. Sends `data` in chunks ≤ `SOCKET_BUFFER_MAX_LENGTH` (`1400B` WINC1500 limit). Calls `m2m_wifi_handle_events(NULL)` between chunks so WINC's internal TX queue doesn't overflow. |
| `Comms_RxAvailable` | `uint16_t Comms_RxAvailable(void)` | Returns `g_rx_len` (how many unread bytes are buffered). |
| `Comms_Peek` | `uint16_t Comms_Peek(uint8_t *out, uint16_t max_len)` | Copies up to `max_len` bytes from the front of `g_rx_buf` **without removing them**. Lets `mqtt_simple.c` inspect packet headers before committing to read the full packet. |
| `Comms_Consume` | `void Comms_Consume(uint16_t n)` | Removes `n` bytes from the front of `g_rx_buf` and slides remaining bytes forward with `memmove()`. |
| `Comms_IsClosed` | `bool Comms_IsClosed(void)` | Returns `g_tcp_closed`. |
| `Comms_Recv` | `int16_t Comms_Recv(uint8_t *out, uint16_t max_len)` | Convenience read: calls `Comms_Peek()` then `Comms_Consume()`. Returns bytes read (`>0`), `0` if empty and open, or `-1` if empty and closed. |
| `Comms_SendFrame` | `bool Comms_SendFrame(uint8_t msg_type, const uint8_t *payload, uint16_t len)` | Direct-TCP framing helper: sends `[1B msg_type][2B LE len]` followed by `payload`. |
| `Comms_RecvFrame` | `int8_t Comms_RecvFrame(uint8_t *msg_type, uint8_t *payload, uint16_t max_len, uint16_t *out_len)` | Direct-TCP framed receiver: waits until `g_rx_len >= 3 + frame_len`, extracts `msg_type`, `out_len`, and `payload`, then consumes the frame. Returns `1` (frame ready), `0` (waiting), `-1` (closed), or `-2` (incoming frame larger than `max_len`). |
