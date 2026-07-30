#ifndef LISA_WEBSOCKET_HEARTBEAT_H
#define LISA_WEBSOCKET_HEARTBEAT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LISA_WEBSOCKET_HEARTBEAT_NONE = 0,
    LISA_WEBSOCKET_HEARTBEAT_SEND_PING = 1U << 0,
    LISA_WEBSOCKET_HEARTBEAT_PING_SEND_FAILED = 1U << 1,
    LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT = 1U << 2,
    LISA_WEBSOCKET_HEARTBEAT_DISCONNECT = 1U << 3,
} lisa_websocket_heartbeat_event_t;

typedef struct {
    uint32_t next_ping_at_ms;
    uint32_t ping_sent_at_ms;
    uint32_t timeout_ms;
    uint32_t ping_interval_ms;
    uint32_t retry_limit;
    uint32_t lost_count;
    uint32_t ping_sequence;
    bool ping_outstanding;
} lisa_websocket_heartbeat_t;

void lisa_websocket_heartbeat_init(lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms, uint32_t timeout_ms,
                                   uint32_t retry_limit);

lisa_websocket_heartbeat_event_t lisa_websocket_heartbeat_poll(lisa_websocket_heartbeat_t *heartbeat,
                                                               uint32_t now_ms);

lisa_websocket_heartbeat_event_t lisa_websocket_heartbeat_on_ping_result(
    lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms, bool sent);

bool lisa_websocket_heartbeat_on_pong(lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms,
                                      lisa_websocket_heartbeat_event_t *pending_event, uint32_t *rtt_ms);

#ifdef __cplusplus
}
#endif

#endif /* LISA_WEBSOCKET_HEARTBEAT_H */
