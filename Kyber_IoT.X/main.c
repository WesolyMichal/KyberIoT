/* 
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include <string.h>
#include <stdio.h>
#include "mcc_generated_files/system.h"
#include "my_files/sh1106.h"
#include "my_files/comms.h"
#include "my_files/crypto_hw.h"
#include "my_files/Kyber/ml_kem.h"
#include "my_files/Kyber/tests.h"

#define BOARD_IP "10.145.218.150"

#define WIFI_SSID   "AndroidAP1890"
#define WIFI_PASS   "uegc4562"
#define PC_IP       "10.145.218.1"
#define PC_PORT     5000

#define MSG_PK      0x01
#define MSG_CT      0x02
#define MSG_AES_MSG 0x03

#define MSG_IMAGE_PAGE 0x04

typedef enum {
    APP_WAIT_WIFI = 0,
    APP_WAIT_TCP,
    APP_WAIT_CT,
    APP_WAIT_AES_REPLY,
    APP_DONE
} AppState;

static MLKEM_512_ctx ml_ctx;
static uint8_t io_buf[800]; /* Reused for ek (800B) and rx frames (up to 768B) */

static uint16_t pkcs7_pad(const uint8_t *in, uint16_t in_len, uint8_t *out) {
    uint8_t pad = (uint8_t)(16 - (in_len % 16));
    memcpy(out, in, in_len);
    memset(out + in_len, pad, pad);
    return (uint16_t)(in_len + pad);
}

int main(void) {
    SYSTEM_Initialize();
    SH1106_Init();
    CryptoHW_Init();

    SH1106_Clear();
    SH1106_DrawString(0, 0, "WiFi connecting...", SH1106_WHITE, 1);
    SH1106_Update();

    Comms_Init(WIFI_SSID, WIFI_PASS);

    AppState app_st = APP_WAIT_WIFI;
    uint8_t ss[32];
    uint8_t msg_type = 0;
    uint16_t rx_len = 0;

    while (1) {
        Comms_Poll();
        Comms_State net = Comms_GetState();

        switch (app_st) {
            case APP_WAIT_WIFI:
                if (net == COMMS_WIFI_CONNECTED) {
                    SH1106_Clear();
                    SH1106_DrawString(0, 0, "TCP connecting...", SH1106_WHITE, 1);
                    SH1106_Update();
                    Comms_ConnectTcp(PC_IP, PC_PORT);
                    app_st = APP_WAIT_TCP;
                }
                break;

            case APP_WAIT_TCP:
                if (net == COMMS_TCP_CONNECTED) {
                    uint8_t rand_d[32], rand_z[32];
                    SH1106_DrawString(0, 8, "ML-KEM KeyGen...", SH1106_WHITE, 1);
                    SH1106_Update();

                    CryptoHW_GetRandom32(rand_d);
                    CryptoHW_GetRandom32(rand_z);
                    MLKEM_KeyGen(&ml_ctx, rand_d, rand_z);

                    Comms_SendFrame(MSG_PK, io_buf, 800);
                    app_st = APP_WAIT_CT;
                }
                break;

            case APP_WAIT_CT:
                if (Comms_RecvFrame(&msg_type, io_buf, sizeof(io_buf), &rx_len) == 1 &&
                    msg_type == MSG_CT && rx_len == 768) {
                    uint8_t pt_padded[32];
                    uint8_t aes_pkt[16 + 32]; /* 16B IV + up to 32B ciphertext */
                    const char *hello = "Secret from PIC-IoT!";
                    uint16_t pt_len = pkcs7_pad((const uint8_t *)hello,
                                                (uint16_t)strlen(hello), pt_padded);

                    char ct_dbg[32];
                    snprintf(ct_dbg, sizeof(ct_dbg), "ct %02x%02x%02x%02x..%02x%02x%02x%02x",
                             io_buf[0], io_buf[1], io_buf[2], io_buf[3],
                             io_buf[764], io_buf[765], io_buf[766], io_buf[767]);
                    SH1106_DrawString(0, 24, ct_dbg, SH1106_WHITE, 1);
                    
                    uint32_t ct_sum = 0;
                    for (uint16_t i = 0; i < 768; i++) ct_sum += io_buf[i];
                    char sum_dbg[24];
                    snprintf(sum_dbg, sizeof(sum_dbg), "ct sum=%lu", (unsigned long)ct_sum);
                    SH1106_DrawString(0, 32, sum_dbg, SH1106_WHITE, 1);
                    SetCipherText(&ml_ctx, io_buf, 768, 0);
                    uint8_t dec_res = MLKEM_Decaps(&ml_ctx);
                    GetSharedKey(&ml_ctx, ss, 32, 0);

                    char dbg[32];
                    snprintf(dbg, sizeof(dbg), "d=%u %02x%02x%02x%02x%02x%02x%02x%02x",
                             dec_res, ss[0], ss[1], ss[2], ss[3], ss[4], ss[5], ss[6], ss[7]);
                    SH1106_DrawString(0, 40, dbg, SH1106_WHITE, 1);

                    CryptoHW_GetRandom(aes_pkt, 16); /* Hardware TRNG IV */
                    CryptoHW_AesCbcEncrypt(ss, aes_pkt, pt_padded, aes_pkt + 16, pt_len);
                    Comms_SendFrame(MSG_AES_MSG, aes_pkt, (uint16_t)(16 + pt_len));

                    SH1106_DrawString(0, 16, "KEM OK! Sent AES", SH1106_WHITE, 1);
                    SH1106_Update();
                    app_st = APP_WAIT_AES_REPLY;
                }
                break;

             case APP_WAIT_AES_REPLY: /* now receives encrypted OLED pages 0..7 */
                if (Comms_RecvFrame(&msg_type, io_buf, sizeof(io_buf), &rx_len) == 1 &&
                    msg_type == MSG_IMAGE_PAGE && rx_len == (1 + 16 + 128)) {
                    uint8_t page = io_buf[0];
                    if (page < 8) {
                        uint8_t *fb = SH1106_GetBuffer();
                        if (page == 0) {
                            SH1106_Clear(); /* clear status text once image starts */
                        }
                        CryptoHW_AesCbcDecrypt(ss,
                                               io_buf + 1,          /* 16B IV */
                                               io_buf + 17,         /* 128B ciphertext */
                                               fb + (uint16_t)page * 128u,
                                               128);
                        SH1106_UpdateAll();
                        if (page == 7) {
                            app_st = APP_DONE;
                        }
                    }
                }
                break;

            case APP_DONE:
                break;
        }
    }
}