#include "lisa_websocket_heartbeat.h"

#include <stddef.h>

static uint32_t heartbeat_interval_ms(uint32_t timeout_ms)
{
    uint32_t interval_ms = timeout_ms / 2U;

    return interval_ms > 0U ? interval_ms : 1U;
}

static bool heartbeat_time_reached(uint32_t now_ms, uint32_t deadline_ms)
{
    return (int32_t)(now_ms - deadline_ms) >= 0;
}

void lisa_websocket_heartbeat_init(lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms, uint32_t timeout_ms,
                                   uint32_t retry_limit)
{
    if (heartbeat == NULL) {
        return;
    }

    heartbeat->timeout_ms = timeout_ms > 0U ? timeout_ms : 1U;
    heartbeat->ping_interval_ms = heartbeat_interval_ms(heartbeat->timeout_ms);
    heartbeat->retry_limit = retry_limit > 0U ? retry_limit : 1U;
    heartbeat->next_ping_at_ms = now_ms + heartbeat->ping_interval_ms;
    heartbeat->ping_sent_at_ms = 0U;
    heartbeat->lost_count = 0U;
    heartbeat->ping_sequence = 0U;
    heartbeat->ping_outstanding = false;
}

lisa_websocket_heartbeat_event_t lisa_websocket_heartbeat_poll(lisa_websocket_heartbeat_t *heartbeat,
                                                               uint32_t now_ms)
{
    lisa_websocket_heartbeat_event_t event = LISA_WEBSOCKET_HEARTBEAT_NONE;

    if (heartbeat == NULL) {
        return event;
    }

    if (heartbeat->ping_outstanding) {
        if ((now_ms - heartbeat->ping_sent_at_ms) < heartbeat->timeout_ms) {
            return event;
        }

        heartbeat->ping_outstanding = false;
        heartbeat->lost_count++;
        heartbeat->next_ping_at_ms = now_ms;
        event = (lisa_websocket_heartbeat_event_t)(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT |
                                                   LISA_WEBSOCKET_HEARTBEAT_SEND_PING);
        if (heartbeat->lost_count >= heartbeat->retry_limit) {
            event = (lisa_websocket_heartbeat_event_t)(event | LISA_WEBSOCKET_HEARTBEAT_DISCONNECT);
            return event;
        }
    }

    if (heartbeat_time_reached(now_ms, heartbeat->next_ping_at_ms)) {
        event = (lisa_websocket_heartbeat_event_t)(event | LISA_WEBSOCKET_HEARTBEAT_SEND_PING);
    }

    return event;
}

lisa_websocket_heartbeat_event_t lisa_websocket_heartbeat_on_ping_result(
    lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms, bool sent)
{
    lisa_websocket_heartbeat_event_t event = LISA_WEBSOCKET_HEARTBEAT_NONE;

    if (heartbeat == NULL) {
        return event;
    }

    heartbeat->next_ping_at_ms = now_ms + heartbeat->ping_interval_ms;
    if (!sent) {
        return LISA_WEBSOCKET_HEARTBEAT_PING_SEND_FAILED;
    }

    heartbeat->ping_outstanding = true;
    heartbeat->ping_sent_at_ms = now_ms;
    heartbeat->ping_sequence++;
    return event;
}

bool lisa_websocket_heartbeat_on_pong(lisa_websocket_heartbeat_t *heartbeat, uint32_t now_ms,
                                      lisa_websocket_heartbeat_event_t *pending_event, uint32_t *rtt_ms)
{
    bool matched;

    if (heartbeat == NULL) {
        return false;
    }

    matched = heartbeat->ping_outstanding;
    if (matched && rtt_ms != NULL) {
        *rtt_ms = now_ms - heartbeat->ping_sent_at_ms;
    }

    /* Any pong proves that the peer is alive, including a pong that arrives
     * just after its request timed out. RTT is valid only for an outstanding
     * ping because control frames carry no correlation identifier here. */
    heartbeat->ping_outstanding = false;
    heartbeat->lost_count = 0U;
    heartbeat->next_ping_at_ms = now_ms + heartbeat->ping_interval_ms;
    if (pending_event != NULL) {
        *pending_event = (lisa_websocket_heartbeat_event_t)(
            *pending_event & ~(LISA_WEBSOCKET_HEARTBEAT_SEND_PING | LISA_WEBSOCKET_HEARTBEAT_DISCONNECT));
    }
    return matched;
}
