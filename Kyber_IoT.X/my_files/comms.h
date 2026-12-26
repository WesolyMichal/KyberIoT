#ifndef COMMS_H
#define COMMS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef union
{
    uint8_t allBits;
    struct
    {
        unsigned amDisconnecting :1;
        unsigned haveAPConnection :1;
        unsigned haveERROR :1;
        unsigned :5;
    };
} shared_networking_params_t;

extern shared_networking_params_t shared_networking_params;

typedef enum {
    COMMS_IDLE = 0,
    COMMS_WIFI_CONNECTING,
    COMMS_WIFI_CONNECTED,   /* Associated + DHCP IP acquired */
    COMMS_DNS_RESOLVING,    /* Resolving hostname via WINC1500 DNS */
    COMMS_TCP_CONNECTING,
    COMMS_TCP_CONNECTED,
    COMMS_ERROR
} Comms_State;

/**
 * @brief Initialize WINC1500 Wi-Fi and start connecting to the given AP (WPA/WPA2-PSK).
 * @note  Call after SYSTEM_Initialize() (interrupts enabled).
 */
bool Comms_Init(const char *ssid, const char *password);

/**
 * @brief Pump WINC1500 Wi-Fi and socket events. Call frequently in main's while(1) loop.
 */
void Comms_Poll(void);

/**
 * @brief Current Wi-Fi / TCP connection state.
 */
Comms_State Comms_GetState(void);

/**
 * @brief Get the board's DHCP IPv4 address as a string (e.g. "192.168.1.42").
 *        Empty string if not yet assigned.
 */
const char *Comms_GetIpStr(void);

/**
 * @brief Start a non-blocking TCP connection to a dotted-quad IPv4 server.
 *        Requires Comms_GetState() == COMMS_WIFI_CONNECTED.
 */
bool Comms_ConnectTcp(const char *server_ip, uint16_t port);

/**
 * @brief Resolve a hostname via DNS (or parse IPv4) and connect over TCP.
 *        Requires Comms_GetState() == COMMS_WIFI_CONNECTED.
 */
bool Comms_ConnectTcpHost(const char *hostname, uint16_t port);

/**
 * @brief Close the active TCP socket (if open) and return to COMMS_WIFI_CONNECTED.
 */
void Comms_CloseTcp(void);

/**
 * @brief Send bytes over the connected TCP socket.
 */
bool Comms_Send(const uint8_t *data, uint16_t len);

/**
 * @brief Non-blocking read of received TCP bytes.
 * @return >0 bytes copied into out, 0 if no data yet, -1 on disconnect/error.
 */
int16_t Comms_Recv(uint8_t *out, uint16_t max_len);

/**
 * @brief Number of unread bytes currently buffered in the RX queue.
 */
uint16_t Comms_RxAvailable(void);

/**
 * @brief Copy up to max_len unread bytes from the RX buffer without removing them.
 */
uint16_t Comms_Peek(uint8_t *out, uint16_t max_len);

/**
 * @brief Discard n bytes from the front of the RX buffer.
 */
void Comms_Consume(uint16_t n);

/**
 * @brief True if the remote peer closed the TCP socket.
 */
bool Comms_IsClosed(void);

/**
 * @brief Send a framed packet: [1B type][2B little-endian len][payload].
 */
bool Comms_SendFrame(uint8_t msg_type, const uint8_t *payload, uint16_t len);

/**
 * @brief Non-blocking framed packet receive (handles TCP fragmentation).
 * @return  1 if a complete frame was read,
 *          0 if still waiting for more bytes,
 *         -1 if TCP closed before a complete frame,
 *         -2 if incoming frame length exceeds max_len.
 */
int8_t Comms_RecvFrame(uint8_t *msg_type,
                       uint8_t *payload,
                       uint16_t max_len,
                       uint16_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* COMMS_H */
