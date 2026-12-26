#include "mqtt_simple.h"
#include "comms.h"
#include <string.h>

static uint8_t encode_rem_len(uint32_t rem_len, uint8_t out[4])
{
    uint8_t i = 0;
    do {
        uint8_t b = (uint8_t)(rem_len % 128u);
        rem_len /= 128u;
        if (rem_len > 0u) {
            b |= 0x80u;
        }
        out[i++] = b;
    } while (rem_len > 0u && i < 4u);
    return i;
}

static bool send_u16_be(uint16_t v)
{
    uint8_t b[2];
    b[0] = (uint8_t)((v >> 8) & 0xFFu);
    b[1] = (uint8_t)(v & 0xFFu);
    return Comms_Send(b, 2);
}

bool Mqtt_SendConnect(const char *client_id, uint16_t keepalive_sec)
{
    static const uint8_t proto[10] = {
        0x00, 0x04, 'M', 'Q', 'T', 'T', /* Protocol Name: MQTT */
        0x04,                           /* Protocol Level: 4 (3.1.1) */
        0x02,                           /* Connect Flags: Clean Session */
        0x00, 0x00                      /* Keep Alive (overwritten below) */
    };
    uint8_t var_hdr[10];
    uint8_t rl[4];
    uint16_t id_len;
    uint32_t rem_len;
    uint8_t rl_len;
    uint8_t pkt_type = 0x10; /* CONNECT */

    if (client_id == NULL) {
        return false;
    }

    id_len = (uint16_t)strlen(client_id);
    memcpy(var_hdr, proto, sizeof(var_hdr));
    var_hdr[8] = (uint8_t)((keepalive_sec >> 8) & 0xFFu);
    var_hdr[9] = (uint8_t)(keepalive_sec & 0xFFu);

    rem_len = (uint32_t)sizeof(var_hdr) + 2u + id_len;
    rl_len = encode_rem_len(rem_len, rl);

    return Comms_Send(&pkt_type, 1) &&
           Comms_Send(rl, rl_len) &&
           Comms_Send(var_hdr, sizeof(var_hdr)) &&
           send_u16_be(id_len) &&
           Comms_Send((const uint8_t *)client_id, id_len);
}

bool Mqtt_SendSubscribe(uint16_t packet_id, const char *topic)
{
    uint8_t rl[4];
    uint16_t topic_len;
    uint32_t rem_len;
    uint8_t rl_len;
    uint8_t pkt_type = 0x82; /* SUBSCRIBE (reserved bits = 0010) */
    uint8_t qos = 0x00;

    if (topic == NULL) {
        return false;
    }

    topic_len = (uint16_t)strlen(topic);
    rem_len = 2u + 2u + topic_len + 1u;
    rl_len = encode_rem_len(rem_len, rl);

    return Comms_Send(&pkt_type, 1) &&
           Comms_Send(rl, rl_len) &&
           send_u16_be(packet_id) &&
           send_u16_be(topic_len) &&
           Comms_Send((const uint8_t *)topic, topic_len) &&
           Comms_Send(&qos, 1);
}

bool Mqtt_PublishFrame(const char *topic,
                       uint8_t msg_type,
                       const uint8_t *payload,
                       uint16_t len)
{
    uint8_t rl[4];
    uint8_t frame_hdr[3];
    uint16_t topic_len;
    uint32_t rem_len;
    uint8_t rl_len;
    uint8_t pkt_type = 0x30; /* PUBLISH, QoS 0, retain=0 */

    if (topic == NULL) {
        return false;
    }

    topic_len = (uint16_t)strlen(topic);
    rem_len = 2u + topic_len + 3u + len;
    rl_len = encode_rem_len(rem_len, rl);

    frame_hdr[0] = msg_type;
    frame_hdr[1] = (uint8_t)(len & 0xFFu);
    frame_hdr[2] = (uint8_t)((len >> 8) & 0xFFu);

    if (!Comms_Send(&pkt_type, 1) ||
        !Comms_Send(rl, rl_len) ||
        !send_u16_be(topic_len) ||
        !Comms_Send((const uint8_t *)topic, topic_len) ||
        !Comms_Send(frame_hdr, sizeof(frame_hdr))) {
        return false;
    }

    if (len > 0u && payload != NULL) {
        return Comms_Send(payload, len);
    }
    return true;
}

bool Mqtt_SendPing(void)
{
    static const uint8_t ping[2] = { 0xC0, 0x00 }; /* PINGREQ */
    return Comms_Send(ping, sizeof(ping));
}

Mqtt_Event Mqtt_Poll(uint8_t *out_msg_type,
                     uint8_t *out_payload,
                     uint16_t max_len,
                     uint16_t *out_len)
{
    uint8_t hdr[5];
    uint16_t avail = Comms_RxAvailable();
    uint16_t hdr_len = 1u;
    uint32_t rem_len = 0u;
    uint32_t mult = 1u;
    uint8_t i;
    uint8_t type;
    uint16_t total_len;

    if (avail < 2u) {
        return Comms_IsClosed() ? MQTT_EVT_ERROR : MQTT_EVT_NONE;
    }

    Comms_Peek(hdr, (avail < sizeof(hdr)) ? avail : sizeof(hdr));
    type = hdr[0] & 0xF0u;

    /* Decode MQTT Remaining Length (1..4 bytes) */
    for (i = 1u; i < 5u; i++) {
        if (i >= avail) {
            return Comms_IsClosed() ? MQTT_EVT_ERROR : MQTT_EVT_NONE;
        }
        rem_len += (uint32_t)(hdr[i] & 0x7Fu) * mult;
        hdr_len++;
        if ((hdr[i] & 0x80u) == 0u) {
            break;
        }
        mult *= 128u;
        if (i == 4u) {
            return MQTT_EVT_ERROR;
        }
    }

    if ((uint32_t)hdr_len + rem_len > 65535u) {
        return MQTT_EVT_ERROR;
    }
    total_len = (uint16_t)((uint32_t)hdr_len + rem_len);
    if (avail < total_len) {
        return Comms_IsClosed() ? MQTT_EVT_ERROR : MQTT_EVT_NONE;
    }

    if (type == 0x20u) { /* CONNACK */
        uint8_t connack[4];
        Comms_Peek(connack, (total_len < 4u) ? total_len : 4u);
        Comms_Consume(total_len);
        return (rem_len >= 2u && connack[hdr_len + 1u] == 0u)
                   ? MQTT_EVT_CONNACK
                   : MQTT_EVT_ERROR;
    }

    if (type == 0x90u) { /* SUBACK */
        Comms_Consume(total_len);
        return MQTT_EVT_SUBACK;
    }

    if (type == 0xD0u) { /* PINGRESP */
        Comms_Consume(total_len);
        return MQTT_EVT_PINGRESP;
    }

    if (type == 0x30u) { /* PUBLISH */
        uint8_t qos = (hdr[0] >> 1) & 0x03u;
        uint8_t tlen_buf[2];
        uint16_t topic_len;
        uint16_t payload_offset;
        uint16_t mqtt_payload_len;
        uint8_t fhdr[3];
        uint16_t frame_len;

        Comms_Consume(hdr_len);
        if (rem_len < 2u) {
            Comms_Consume((uint16_t)rem_len);
            return MQTT_EVT_NONE;
        }
        Comms_Peek(tlen_buf, 2);
        topic_len = ((uint16_t)tlen_buf[0] << 8) | tlen_buf[1];
        payload_offset = (uint16_t)(2u + topic_len + ((qos > 0u) ? 2u : 0u));
        if (payload_offset > rem_len) {
            Comms_Consume((uint16_t)rem_len);
            return MQTT_EVT_NONE;
        }

        Comms_Consume(payload_offset);
        mqtt_payload_len = (uint16_t)(rem_len - payload_offset);

        if (mqtt_payload_len < 3u) {
            Comms_Consume(mqtt_payload_len);
            return MQTT_EVT_NONE;
        }

        Comms_Peek(fhdr, 3);
        frame_len = (uint16_t)fhdr[1] | ((uint16_t)fhdr[2] << 8);
        Comms_Consume(3);

        if (frame_len > (uint16_t)(mqtt_payload_len - 3u) || frame_len > max_len) {
            Comms_Consume((uint16_t)(mqtt_payload_len - 3u));
            return MQTT_EVT_ERROR;
        }

        if (out_msg_type != NULL) {
            *out_msg_type = fhdr[0];
        }
        if (out_len != NULL) {
            *out_len = frame_len;
        }
        if (frame_len > 0u && out_payload != NULL) {
            Comms_Recv(out_payload, frame_len);
        }
        /* Discard any trailing bytes if mqtt payload exceeded frame_len */
        if (mqtt_payload_len > (uint16_t)(3u + frame_len)) {
            Comms_Consume((uint16_t)(mqtt_payload_len - 3u - frame_len));
        }
        return MQTT_EVT_FRAME;
    }

    /* Ignore any other packet types */
    Comms_Consume(total_len);
    return MQTT_EVT_NONE;
}
