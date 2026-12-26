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
#include "mcc_generated_files/drivers/timeout.h"
#include "my_files/sh1106.h"
#include "my_files/comms.h"
#include "my_files/mqtt_simple.h"
#include "my_files/crypto_hw.h"
#include "my_files/pc_pubkey.h"
#include "my_files/Kyber/ml_kem.h"

#define WIFI_SSID           "AndroidAP1890"
#define WIFI_PASS           "uegc4562"

/* Public MQTT broker relay — works across different Wi-Fi networks! */
#define MQTT_BROKER_HOST    "broker.hivemq.com"
#define MQTT_BROKER_PORT    1883u
#define MQTT_CLIENT_ID      "pic-iot-kyber-7f3a9c"
#define MQTT_TOPIC_TX       "kyberiot/mwes-7f3a9c/pic_to_pc"
#define MQTT_TOPIC_RX       "kyberiot/mwes-7f3a9c/pc_to_pic"
#define MQTT_KEEPALIVE_SEC  60u
#define MQTT_PING_MS        25000UL

#define MSG_PK              0x01
#define MSG_CT              0x02
#define MSG_AES_MSG         0x03
#define MSG_IMAGE_PAGE      0x04
#define MSG_PK_SIG          0x05
#define MSG_CT_SIG          0x07

#define OLED_PAGE_BYTES     128u
#define OLED_NUM_PAGES      8u

typedef enum {
    APP_WAIT_WIFI = 0,
    APP_WAIT_TCP,
    APP_WAIT_MQTT_CONNACK,
    APP_WAIT_MQTT_SUBACK,
    APP_WAIT_CT,
    APP_WAIT_CT_SIG,
    APP_WAIT_IMAGE,
    APP_ERROR
} AppState;

static MLKEM_512_ctx ml_ctx;
static uint8_t io_buf[800]; /* Reused for ek (800B) and rx frames (up to 768B) */

static volatile bool g_ping_due = false;
static uint32_t ping_timer_cb(void *payload) {
    (void)payload;
    g_ping_due = true;
    return timeout_mSecToTicks(MQTT_PING_MS);
}
static timerStruct_t g_ping_timer = { ping_timer_cb };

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

static bool send_signed_ek(void) {
    uint8_t rand_d[32], rand_z[32];
    uint8_t pk_sig_pkt[64 + 64]; /* 64B pubkey + 64B raw r||s sig */

    oled_status("ML-KEM KeyGen...", NULL);
    if (CryptoHW_GetRandom32(rand_d) != ATCA_SUCCESS ||
        CryptoHW_GetRandom32(rand_z) != ATCA_SUCCESS) {
        oled_status("TRNG Error", "Press SW0 to retry");
        return false;
    }

    if (!MLKEM_KeyGen(&ml_ctx, rand_d, rand_z)) {
        oled_status("KeyGen Error", "Press SW0 to retry");
        return false;
    }

    GetEncKey(&ml_ctx, io_buf, 800, 0);
    if (!Mqtt_PublishFrame(MQTT_TOPIC_TX, MSG_PK, io_buf, 800)) {
        oled_status("MQTT Pub PK Err", "Press SW0 to retry");
        return false;
    }

    /* Sign ML-KEM public key with ATECC608A slot 0 (ECDSA P-256) */
    if (CryptoHW_GetPublicKey(pk_sig_pkt) != ATCA_SUCCESS ||
        CryptoHW_SignMessage(io_buf, 800, pk_sig_pkt + 64) != ATCA_SUCCESS) {
        oled_status("ECDSA Sign Error", "Press SW0 to retry");
        return false;
    }

    if (!Mqtt_PublishFrame(MQTT_TOPIC_TX, MSG_PK_SIG, pk_sig_pkt, sizeof(pk_sig_pkt))) {
        oled_status("MQTT Pub Sig Err", "Press SW0 to retry");
        return false;
    }

    oled_status("Sent signed ek", "Waiting for ct...");
    return true;
}

int main(void) {
    SYSTEM_Initialize();
    SH1106_Init();

    if (!CryptoHW_Init()) {
        oled_status("ATECC608A Error", "Check I2C2");
        while (1) {
        }
    }

#if !PC_PUBKEY_CONFIGURED
    oled_status("No PC PubKey!", "Run --gen-pc-key");
    while (1) {
    }
#endif

    oled_status("WiFi connecting...", WIFI_SSID);
    if (!Comms_Init(WIFI_SSID, WIFI_PASS)) {
        oled_status("WiFi Init Error", NULL);
        while (1) {
        }
    }

    AppState app_st = APP_WAIT_WIFI;
    uint8_t ss[32];
    uint8_t ct_digest[32];
    uint8_t msg_type = 0;
    uint16_t rx_len = 0;
    bool sw0_prev = false; /* SW0: active-low reinitialize handshake/connection */

    while (1) {
        Comms_Poll();
        timeout_callNextCallback();
        Comms_State net = Comms_GetState();

        /* Edge-detect SW0 (active-low: 0 = pressed) */
        bool sw0_now = (SW0_GetValue() == 0);
        bool sw0_pressed = sw0_now && !sw0_prev;
        sw0_prev = sw0_now;

        if (sw0_pressed) {
            memset(ss, 0, sizeof(ss));
            if (net == COMMS_TCP_CONNECTED &&
                (app_st == APP_WAIT_CT || app_st == APP_WAIT_CT_SIG || app_st == APP_WAIT_IMAGE)) {
                /* Already connected to MQTT broker: just start a fresh ML-KEM handshake */
                app_st = send_signed_ek() ? APP_WAIT_CT : APP_ERROR;
            } else {
                timeout_delete(&g_ping_timer);
                g_ping_due = false;
                Comms_CloseTcp();
                if (Comms_GetState() == COMMS_WIFI_CONNECTED) {
                    oled_status("Reconnecting...", MQTT_BROKER_HOST);
                } else {
                    oled_status("Reinit WiFi...", WIFI_SSID);
                    Comms_Init(WIFI_SSID, WIFI_PASS);
                }
                app_st = APP_WAIT_WIFI;
            }
            continue;
        }

        /* Send MQTT keep-alive PINGREQ every 25s while connected */
        if (g_ping_due && net == COMMS_TCP_CONNECTED &&
            app_st >= APP_WAIT_MQTT_SUBACK && app_st != APP_ERROR) {
            g_ping_due = false;
            Mqtt_SendPing();
        }

        switch (app_st) {
            case APP_WAIT_WIFI:
                if (net == COMMS_WIFI_CONNECTED) {
                    oled_status("DNS + TCP...", MQTT_BROKER_HOST);
                    if (!Comms_ConnectTcpHost(MQTT_BROKER_HOST, MQTT_BROKER_PORT)) {
                        oled_status("Broker Err", "Press SW0 to retry");
                        app_st = APP_ERROR;
                    } else {
                        app_st = APP_WAIT_TCP;
                    }
                } else if (net == COMMS_ERROR) {
                    oled_status("WiFi Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;

            case APP_WAIT_TCP:
                if (net == COMMS_TCP_CONNECTED) {
                    oled_status("MQTT CONNECT...", NULL);
                    if (!Mqtt_SendConnect(MQTT_CLIENT_ID, MQTT_KEEPALIVE_SEC)) {
                        oled_status("MQTT TX Error", "Press SW0 to retry");
                        app_st = APP_ERROR;
                    } else {
                        app_st = APP_WAIT_MQTT_CONNACK;
                    }
                } else if (net == COMMS_ERROR) {
                    oled_status("TCP/DNS Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;

            case APP_WAIT_MQTT_CONNACK: {
                Mqtt_Event evt = Mqtt_Poll(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (evt == MQTT_EVT_CONNACK) {
                    oled_status("MQTT SUB...", NULL);
                    if (!Mqtt_SendSubscribe(1, MQTT_TOPIC_RX)) {
                        oled_status("SUB TX Error", "Press SW0 to retry");
                        app_st = APP_ERROR;
                    } else {
                        g_ping_due = false;
                        timeout_create(&g_ping_timer, timeout_mSecToTicks(MQTT_PING_MS));
                        app_st = APP_WAIT_MQTT_SUBACK;
                    }
                } else if (evt == MQTT_EVT_ERROR) {
                    oled_status("CONNACK Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_WAIT_MQTT_SUBACK: {
                Mqtt_Event evt = Mqtt_Poll(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (evt == MQTT_EVT_SUBACK) {
                    app_st = send_signed_ek() ? APP_WAIT_CT : APP_ERROR;
                } else if (evt == MQTT_EVT_ERROR) {
                    oled_status("SUBACK Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_WAIT_CT: {
                Mqtt_Event evt = Mqtt_Poll(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (evt == MQTT_EVT_FRAME && msg_type == MSG_CT && rx_len == 768) {
                    SetCipherText(&ml_ctx, io_buf, 768, 0);
                    if (CryptoHW_Sha256Pair(ml_ctx.dec_key.pola.encrypt.bajty, 800,
                                            ml_ctx.ciphertext, 768,
                                            ct_digest) != ATCA_SUCCESS) {
                        oled_status("SHA256 Error", "Press SW0 to retry");
                        app_st = APP_ERROR;
                        break;
                    }
                    app_st = APP_WAIT_CT_SIG;
                } else if (evt == MQTT_EVT_ERROR) {
                    oled_status("RX CT Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_WAIT_CT_SIG: {
                Mqtt_Event evt = Mqtt_Poll(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (evt == MQTT_EVT_FRAME && msg_type == MSG_CT_SIG && rx_len == 64) {
                    bool pc_verified = false;
                    if (CryptoHW_VerifyDigest(ct_digest, io_buf, PC_PUBKEY, &pc_verified) != ATCA_SUCCESS ||
                        !pc_verified) {
                        oled_status("PC Auth FAILED!", "Press SW0 to retry");
                        app_st = APP_ERROR;
                        break;
                    }

                    uint8_t pt_padded[32];
                    uint8_t aes_pkt[16 + 32];
                    const char *hello = "Secret from PIC-IoT!";
                    uint16_t pt_len = pkcs7_pad((const uint8_t *)hello,
                                                (uint16_t)strlen(hello),
                                                pt_padded);

                    uint8_t dec_res = MLKEM_Decaps(&ml_ctx);
                    GetSharedKey(&ml_ctx, ss, 32, 0);

                    if (dec_res != 0) {
                        oled_status("KEM Verify FAIL", "Press SW0 to retry");
                        app_st = APP_ERROR;
                        break;
                    }

                    if (CryptoHW_GetRandom(aes_pkt, 16) != ATCA_SUCCESS ||
                        CryptoHW_AesCbcEncrypt(ss, aes_pkt, pt_padded, aes_pkt + 16, pt_len) != ATCA_SUCCESS) {
                        oled_status("AES Encrypt Error", "Press SW0 to retry");
                        app_st = APP_ERROR;
                        break;
                    }

                    if (!Mqtt_PublishFrame(MQTT_TOPIC_TX, MSG_AES_MSG, aes_pkt, (uint16_t)(16 + pt_len))) {
                        oled_status("MQTT Pub AES Err", "Press SW0 to retry");
                        app_st = APP_ERROR;
                        break;
                    }

                    oled_status("Mutual Auth OK!", "Waiting image...");
                    app_st = APP_WAIT_IMAGE;
                } else if (evt == MQTT_EVT_ERROR) {
                    oled_status("RX PC Sig Error", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_WAIT_IMAGE: {
                Mqtt_Event evt = Mqtt_Poll(&msg_type, io_buf, sizeof(io_buf), &rx_len);
                if (evt == MQTT_EVT_FRAME && msg_type == MSG_IMAGE_PAGE &&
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
                            oled_status("AES Decrypt Error", "Press SW0 to retry");
                            app_st = APP_ERROR;
                            break;
                        }
                        SH1106_UpdateAll();
                    }
                } else if (evt == MQTT_EVT_ERROR) {
                    oled_status("MQTT Closed", "Press SW0 to retry");
                    app_st = APP_ERROR;
                }
                break;
            }

            case APP_ERROR:
                break;
        }
    }
}
