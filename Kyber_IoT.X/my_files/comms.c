#include "comms.h"
#include <stdio.h>
#include <string.h>
#include "../mcc_generated_files/winc/bsp/include/nm_bsp.h"
#include "../mcc_generated_files/winc/driver/include/m2m_wifi.h"
#include "../mcc_generated_files/winc/socket/include/socket.h"

#define COMMS_RX_BUF_SIZE 1024

shared_networking_params_t shared_networking_params;

static volatile Comms_State g_state = COMMS_IDLE;
static SOCKET g_sock = -1;
static char g_ip_str[16] = "";

static uint8_t g_winc_rx_chunk[256];
static uint8_t g_rx_buf[COMMS_RX_BUF_SIZE];
static volatile uint16_t g_rx_len = 0;
static volatile bool g_tcp_closed = false;

static void wifi_cb(uint8_t msg_type, void *msg)
{
    switch (msg_type)
    {
        case M2M_WIFI_RESP_CON_STATE_CHANGED:
        {
            tstrM2mWifiStateChanged *st = (tstrM2mWifiStateChanged *)msg;
            if (st->u8CurrState == M2M_WIFI_DISCONNECTED)
            {
                g_ip_str[0] = '\0';
                if (g_sock >= 0)
                {
                    close(g_sock);
                    g_sock = -1;
                }
                g_state = COMMS_ERROR;
            }
            break;
        }

        case M2M_WIFI_REQ_DHCP_CONF:
        {
            uint8_t *ip = (uint8_t *)msg;
            snprintf(g_ip_str, sizeof(g_ip_str), "%u.%u.%u.%u",
                     ip[0], ip[1], ip[2], ip[3]);
            g_state = COMMS_WIFI_CONNECTED;
            break;
        }

        default:
            break;
    }
}

static void socket_cb(SOCKET sock, uint8_t msg_type, void *msg)
{
    if (sock != g_sock)
    {
        return;
    }

    switch (msg_type)
    {
        case SOCKET_MSG_CONNECT:
        {
            tstrSocketConnectMsg *conn = (tstrSocketConnectMsg *)msg;
            if (conn != NULL && conn->s8Error == 0)
            {
                g_state = COMMS_TCP_CONNECTED;
                g_tcp_closed = false;
                g_rx_len = 0;
                recv(g_sock, g_winc_rx_chunk, sizeof(g_winc_rx_chunk), 0);
            }
            else
            {
                close(g_sock);
                g_sock = -1;
                g_state = COMMS_ERROR;
            }
            break;
        }

        case SOCKET_MSG_RECV:
        {
            tstrSocketRecvMsg *rx = (tstrSocketRecvMsg *)msg;
            if (rx != NULL && rx->s16BufferSize > 0)
            {
                uint16_t avail = (uint16_t)(COMMS_RX_BUF_SIZE - g_rx_len);
                uint16_t copy_len = (uint16_t)rx->s16BufferSize;
                if (copy_len > avail)
                {
                    copy_len = avail;
                }
                if (copy_len > 0)
                {
                    memcpy(&g_rx_buf[g_rx_len], rx->pu8Buffer, copy_len);
                    g_rx_len += copy_len;
                }
                /* Re-arm receive for next TCP segment */
                recv(g_sock, g_winc_rx_chunk, sizeof(g_winc_rx_chunk), 0);
            }
            else
            {
                g_tcp_closed = true;
            }
            break;
        }

        default:
            break;
    }
}

bool Comms_Init(const char *ssid, const char *password)
{
    tstrWifiInitParam param;
    int8_t ret;

    if (ssid == NULL || password == NULL)
    {
        return false;
    }

    g_state = COMMS_IDLE;
    g_sock = -1;
    g_ip_str[0] = '\0';
    g_rx_len = 0;
    g_tcp_closed = false;

    nm_bsp_init();
    memset(&param, 0, sizeof(param));
    param.pfAppWifiCb = wifi_cb;

    ret = m2m_wifi_init(&param);
    if (ret != M2M_SUCCESS)
    {
        g_state = COMMS_ERROR;
        return false;
    }

    socketInit();
    registerSocketCallback(socket_cb, NULL);

    ret = m2m_wifi_connect((char *)ssid,
                           (uint8_t)strlen(ssid),
                           M2M_WIFI_SEC_WPA_PSK,
                           (void *)password,
                           M2M_WIFI_CH_ALL);
    if (ret != M2M_SUCCESS)
    {
        g_state = COMMS_ERROR;
        return false;
    }

    g_state = COMMS_WIFI_CONNECTING;
    return true;
}

void Comms_Poll(void)
{
    m2m_wifi_handle_events(NULL);
}

Comms_State Comms_GetState(void)
{
    return g_state;
}

const char *Comms_GetIpStr(void)
{
    return g_ip_str;
}

bool Comms_ConnectTcp(const char *server_ip, uint16_t port)
{
    struct sockaddr_in addr;

    if (g_state != COMMS_WIFI_CONNECTED || server_ip == NULL)
    {
        return false;
    }

    g_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (g_sock < 0)
    {
        g_state = COMMS_ERROR;
        return false;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = _htons(port);
    addr.sin_addr.s_addr = nmi_inet_addr((char *)server_ip);

    if (connect(g_sock, (struct sockaddr *)&addr, sizeof(addr)) != SOCK_ERR_NO_ERROR)
    {
        close(g_sock);
        g_sock = -1;
        g_state = COMMS_ERROR;
        return false;
    }

    g_state = COMMS_TCP_CONNECTING;
    return true;
}

void Comms_CloseTcp(void)
{
    if (g_sock >= 0)
    {
        close(g_sock);
        g_sock = -1;
    }
    g_rx_len = 0;
    g_tcp_closed = false;
    if (g_state == COMMS_TCP_CONNECTED || g_state == COMMS_TCP_CONNECTING)
    {
        g_state = COMMS_WIFI_CONNECTED;
    }
}

bool Comms_Send(const uint8_t *data, uint16_t len)
{
    uint16_t offset = 0;

    if (g_state != COMMS_TCP_CONNECTED || g_sock < 0 || data == NULL)
    {
        return false;
    }

    while (offset < len)
    {
        uint16_t chunk = len - offset;
        if (chunk > SOCKET_BUFFER_MAX_LENGTH)
        {
            chunk = SOCKET_BUFFER_MAX_LENGTH;
        }
        if (send(g_sock, (void *)(data + offset), chunk, 0) != SOCK_ERR_NO_ERROR)
        {
            return false;
        }
        offset += chunk;
        /* Service WINC HIF so queued TX buffers don't overflow */
        m2m_wifi_handle_events(NULL);
    }

    return true;
}

int16_t Comms_Recv(uint8_t *out, uint16_t max_len)
{
    uint16_t copy_len;

    if (g_rx_len > 0)
    {
        copy_len = (g_rx_len < max_len) ? g_rx_len : max_len;
        memcpy(out, g_rx_buf, copy_len);
        if (copy_len < g_rx_len)
        {
            memmove(g_rx_buf, g_rx_buf + copy_len, g_rx_len - copy_len);
        }
        g_rx_len -= copy_len;
        return (int16_t)copy_len;
    }

    if (g_tcp_closed)
    {
        return -1;
    }

    return 0;
}

bool Comms_SendFrame(uint8_t msg_type, const uint8_t *payload, uint16_t len)
{
    uint8_t hdr[3];

    hdr[0] = msg_type;
    hdr[1] = (uint8_t)(len & 0xFF);
    hdr[2] = (uint8_t)((len >> 8) & 0xFF);

    if (!Comms_Send(hdr, sizeof(hdr)))
    {
        return false;
    }
    if (len > 0 && payload != NULL)
    {
        return Comms_Send(payload, len);
    }
    return true;
}

int8_t Comms_RecvFrame(uint8_t *msg_type,
                       uint8_t *payload,
                       uint16_t max_len,
                       uint16_t *out_len)
{
    uint16_t frame_len;
    uint16_t total_len;

    if (g_rx_len < 3)
    {
        return g_tcp_closed ? -1 : 0;
    }

    frame_len = (uint16_t)g_rx_buf[1] | ((uint16_t)g_rx_buf[2] << 8);
    if (frame_len > max_len)
    {
        return -2;
    }

    total_len = (uint16_t)(3 + frame_len);
    if (g_rx_len < total_len)
    {
        return g_tcp_closed ? -1 : 0;
    }

    *msg_type = g_rx_buf[0];
    *out_len = frame_len;
    if (frame_len > 0 && payload != NULL)
    {
        memcpy(payload, &g_rx_buf[3], frame_len);
    }

    if (total_len < g_rx_len)
    {
        memmove(g_rx_buf, g_rx_buf + total_len, g_rx_len - total_len);
    }
    g_rx_len -= total_len;

    return 1;
}
