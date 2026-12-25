/*
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include "mcc_generated_files/system.h"
#include "mcc_generated_files/pin_manager.h"
#include "my_files/sh1106.h"
#include "my_files/comms.h"
#include "my_files/crypto_hw.h"
#include "my_files/Kyber/ml_kem.h"

#define WIFI_SSID       "AndroidAP1890"
#define WIFI_PASS       "uegc4562"
#define PC_IP           "10.240.57.1"
#define PC_PORT         5000

#define MSG_PK          0x01
#define MSG_CT          0x02
#define MSG_AES_MSG     0x03
#define MSG_IMAGE_PAGE  0x04
#define MSG_PK_SIG      0x05

#define OLED_PAGE_BYTES 128u
#define OLED_NUM_PAGES  8u

typedef enum {
    APP_WAIT_WIFI = 0,
    APP_WAIT_TCP,
    APP_WAIT_CT,
    APP_WAIT_IMAGE,
    APP_DONE,
    APP_ERROR
} AppState;

static MLKEM_512_ctx ml_ctx;
static uint8_t io_buf[800]; /* Reused for ek (800B) and rx frames (up to 768B) */

static uint16_t pkcs7_pad(const uint8_t *in, uint16_t in_len, uint8_t *out) {
    uint8_t pad = (uint8_t)(16u - (in_len % 16u));
    memcpy(out, in, in_len);
    memset(out + in_len, pad, pad);
    return (uint16_t)(in_len + pad);
}

static void oled_status(const char *line1, const char *line2) {
    SH1106_Clear();
    SH1106_DrawString(0, 0, line1, SH1106_WHITE, 1);
    if (line2 != NULL) {
        SH1106_DrawString(0, 12, line2, SH1106_WHITE, 1);
    }
    SH1106_Update();
}

int main(void) {
    SYSTEM_Initialize();
    SH1106_Init();

    if (!CryptoHW_Init()) {
        oled_status("ATECC608A Error", "Check I2C2");
        while (1) {
        }
    }

    oled_status("WiFi connecting...", WIFI_SSID);
    if (!Comms_Init(WIFI_SSID, WIFI_PASS)) {
        oled_status("WiFi Init Error", NULL);
        while (1) {
        }
    }

    AppState app_st = APP_WAIT_WIFI;
    uint8_t ss[32];
    uint8_t msg_type = 0;
    uint16_t rx_len = 0;
    bool sw0_prev = false; /* SW0: active-low reinitialize connection */

    while (1) {
        Comms_Poll();
        Comms_State net = Comms_GetState();

        /* Edge-detect SW0 (active-low: 0 = pressed) */
        bool sw0_now = (SW0_GetValue() == 0);
        bool sw0_pressed = sw0_now && !sw0_prev;
        sw0_prev = sw0_now;

        if (sw0_pressed) {
            Comms_CloseTcp();
            memset(ss, 0, sizeof(ss));
            if (Comms_GetState() == COMMS_WIFI_CONNECTED) {
                oled_status("Reconnecting TCP...", Comms_GetIpStr());
            } else {
                oled_status("Reinit WiFi...", WIFI_SSID);
                Comms_Init(WIFI_SSID, WIFI_PASS);
            }
            app_st = APP_WAIT_WIFI;
            continue;
        }

        switch (app_st) {
            case APP_WAIT_WIFI:
                if (net == COMMS_WIFI_CONNECTED) {
                    oled_status("TCP connecting...", Comms_GetIpStr());
                    if (!Comms_ConnectTcp(PC_IP, PC_PORT)) {
                        oled_status("TCP Connect Error", PC_IP);
                        app_st = APP_ERROR;
                    } else {
                        app_st = APP_WAIT_TCP;
                    }
                } else if (net == COMMS_ERROR) {
                    oled_status("WiFi Error", NULL);
                    app_st = APP_ERROR;
                }
                break;

            case APP_WAIT_TCP:
                if (net == COMMS_TCP_CONNECTED) {
                    uint8_t rand_d[32], rand_z[32];

                    oled_status("ML-KEM KeyGen...", NULL);
                    if (CryptoHW_GetRandom32(rand_d) != ATCA_SUCCESS ||
                        CryptoHW_GetRandom32(rand_z) != ATCA_SUCCESS) {
                        oled_status("TRNG Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    if (!MLKEM_KeyGen(&ml_ctx, rand_d, rand_z)) {
                        oled_status("KeyGen Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    GetEncKey(&ml_ctx, io_buf, 800, 0);
                    if (!Comms_SendFrame(MSG_PK, io_buf, 800)) {
                        oled_status("Send PK Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    /* Sign ML-KEM public key with ATECC608A slot 0 (ECDSA P-256) */
                    uint8_t pk_sig_pkt[64 + 64]; /* 64B pubkey + 64B raw r||s sig */
                    if (CryptoHW_GetPublicKey(pk_sig_pkt) != ATCA_SUCCESS ||
                        CryptoHW_SignMessage(io_buf, 800, pk_sig_pkt + 64) != ATCA_SUCCESS) {
                        oled_status("ECDSA Sign Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    if (!Comms_SendFrame(MSG_PK_SIG, pk_sig_pkt, sizeof(pk_sig_pkt))) {
                        oled_status("Send Sig Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    oled_status("Sent signed ek", "Waiting for ct...");
                    app_st = APP_WAIT_CT;
                } else if (net == COMMS_ERROR) {
                    oled_status("TCP Error", PC_IP);
                    app_st = APP_ERROR;
                }
                break;

            case APP_WAIT_CT: {
                int8_t rc = Comms_RecvFrame(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (rc == 1 && msg_type == MSG_CT && rx_len == 768) {
                    uint8_t pt_padded[32];
                    uint8_t aes_pkt[16 + 32]; /* 16B IV + 32B ciphertext */
                    const char *hello = "Secret from PIC-IoT!";
                    uint16_t pt_len = pkcs7_pad((const uint8_t *)hello,
                                                (uint16_t)strlen(hello),
                                                pt_padded);

                    SetCipherText(&ml_ctx, io_buf, 768, 0);
                    uint8_t dec_res = MLKEM_Decaps(&ml_ctx);
                    GetSharedKey(&ml_ctx, ss, 32, 0);

                    if (dec_res != 0) {
                        oled_status("KEM Verify FAIL", "Implicit reject");
                        app_st = APP_ERROR;
                        break;
                    }

                    if (CryptoHW_GetRandom(aes_pkt, 16) != ATCA_SUCCESS ||
                        CryptoHW_AesCbcEncrypt(ss, aes_pkt, pt_padded, aes_pkt + 16, pt_len) != ATCA_SUCCESS) {
                        oled_status("AES Encrypt Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    if (!Comms_SendFrame(MSG_AES_MSG, aes_pkt, (uint16_t)(16 + pt_len))) {
                        oled_status("Send AES Error", NULL);
                        app_st = APP_ERROR;
                        break;
                    }

                    oled_status("Channel Secured!", "Waiting image...");
                    app_st = APP_WAIT_IMAGE;
                } else if (rc < 0) {
                    oled_status("RX CT Error", NULL);
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_WAIT_IMAGE: {
                int8_t rc = Comms_RecvFrame(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (rc == 1 && msg_type == MSG_IMAGE_PAGE &&
                    rx_len == (1u + 16u + OLED_PAGE_BYTES)) {
                    uint8_t page = io_buf[0];
                    if (page < OLED_NUM_PAGES) {
                        uint8_t *fb = SH1106_GetBuffer();
                        if (page == 0) {
                            SH1106_Clear();
                        }
                        if (CryptoHW_AesCbcDecrypt(ss,
                                                   io_buf + 1,
                                                   io_buf + 17,
                                                   fb + (uint16_t)page * OLED_PAGE_BYTES,
                                                   OLED_PAGE_BYTES) != ATCA_SUCCESS) {
                            oled_status("AES Decrypt Error", NULL);
                            app_st = APP_ERROR;
                            break;
                        }
                        SH1106_UpdateAll();
                    }
                } else if (rc < 0) {
                    oled_status("RX Image Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_DONE:
            case APP_ERROR:
                break;
        }
    }
}
