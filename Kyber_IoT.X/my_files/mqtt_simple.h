#ifndef MQTT_SIMPLE_H
#define MQTT_SIMPLE_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MQTT_EVT_NONE = 0,
    MQTT_EVT_CONNACK,
    MQTT_EVT_SUBACK,
    MQTT_EVT_PINGRESP,
    MQTT_EVT_FRAME,     /* Unwrapped [1B type][2B LE len][payload] from PUBLISH */
    MQTT_EVT_ERROR
} Mqtt_Event;

/**
 * @brief Send MQTT 3.1.1 CONNECT packet (Clean Session, no auth).
 */
bool Mqtt_SendConnect(const char *client_id, uint16_t keepalive_sec);

/**
 * @brief Send MQTT 3.1.1 SUBSCRIBE packet (QoS 0).
 */
bool Mqtt_SendSubscribe(uint16_t packet_id, const char *topic);

/**
 * @brief Publish a raw framed payload [1B msg_type][2B LE len][payload] (QoS 0, retain=0).
 */
bool Mqtt_PublishFrame(const char *topic,
                       uint8_t msg_type,
                       const uint8_t *payload,
                       uint16_t len);

/**
 * @brief Send MQTT 3.1.1 PINGREQ keep-alive packet.
 */
bool Mqtt_SendPing(void);

/**
 * @brief Non-blocking poll for the next complete MQTT packet in the Comms RX buffer.
 *        When MQTT_EVT_FRAME is returned, out_msg_type, out_payload, and out_len are populated.
 */
Mqtt_Event Mqtt_Poll(uint8_t *out_msg_type,
                     uint8_t *out_payload,
                     uint16_t max_len,
                     uint16_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* MQTT_SIMPLE_H */
