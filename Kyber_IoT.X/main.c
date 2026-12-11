/* 
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include <string.h>
#include "mcc_generated_files/system.h"
#include "my_files/sh1106.h"
#include "my_files/comms.h"

#define BOARD_IP "10.145.218.150"

#define WIFI_SSID   "AndroidAP1890"
#define WIFI_PASS   "uegc4562"
#define PC_IP       "10.0.2.15"
#define PC_PORT     5000

int main(void) {
    SYSTEM_Initialize();
    SH1106_Init();

    SH1106_Clear();
    SH1106_DrawString(0, 0, "WiFi connecting...", SH1106_WHITE, 1);
    SH1106_Update();

    Comms_Init(WIFI_SSID, WIFI_PASS);

    bool tcp_started = false;
    bool msg_sent = false;
    uint8_t rx[64];

    while (1) {
        Comms_Poll();
        Comms_State st = Comms_GetState();

        if (st == COMMS_WIFI_CONNECTED && !tcp_started) {
            SH1106_Clear();
            SH1106_DrawString(0, 0, "IP:", SH1106_WHITE, 1);
            SH1106_DrawString(20, 0, Comms_GetIpStr(), SH1106_WHITE, 1);
            SH1106_DrawString(0, 12, "TCP connecting...", SH1106_WHITE, 1);
            SH1106_Update();

            Comms_ConnectTcp(PC_IP, PC_PORT);
            tcp_started = true;
        } else if (st == COMMS_TCP_CONNECTED && !msg_sent) {
            const char *hello = "Hello from PIC-IoT!";
            Comms_Send((const uint8_t *)hello, (uint16_t)strlen(hello));
            msg_sent = true;
        } else if (st == COMMS_TCP_CONNECTED && msg_sent) {
            int16_t n = Comms_Recv(rx, sizeof(rx) - 1);
            if (n > 0) {
                rx[n] = '\0';
                SH1106_DrawString(0, 24, "RX:", SH1106_WHITE, 1);
                SH1106_DrawString(20, 24, (char *)rx, SH1106_WHITE, 1);
                SH1106_Update();
            }
        }
    }
}