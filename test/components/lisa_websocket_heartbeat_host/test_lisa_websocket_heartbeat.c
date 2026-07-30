#include "lisa_websocket_heartbeat.h"
#include "unity.h"

#include <stdint.h>

static lisa_websocket_heartbeat_t heartbeat;

void setUp(void)
{
    lisa_websocket_heartbeat_init(&heartbeat, 1000U, 2000U, 3U);
}

void tearDown(void)
{
}

static void send_ping_successfully(uint32_t now_ms)
{
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, lisa_websocket_heartbeat_poll(&heartbeat, now_ms));
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE,
                          lisa_websocket_heartbeat_on_ping_result(&heartbeat, now_ms, true));
}

void test_first_ping_is_due_at_half_timeout(void)
{
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE, lisa_websocket_heartbeat_poll(&heartbeat, 1999U));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, lisa_websocket_heartbeat_poll(&heartbeat, 2000U));
}

void test_successful_ping_starts_deadline_and_is_not_repeated(void)
{
    send_ping_successfully(2000U);

    TEST_ASSERT_TRUE(heartbeat.ping_outstanding);
    TEST_ASSERT_EQUAL_UINT32(2000U, heartbeat.ping_sent_at_ms);
    TEST_ASSERT_EQUAL_UINT32(1U, heartbeat.ping_sequence);
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE, lisa_websocket_heartbeat_poll(&heartbeat, 2001U));
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE, lisa_websocket_heartbeat_poll(&heartbeat, 3999U));
}

void test_pong_timeout_requests_immediate_next_ping(void)
{
    lisa_websocket_heartbeat_event_t event;

    send_ping_successfully(2000U);
    event = lisa_websocket_heartbeat_poll(&heartbeat, 4000U);

    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT, event);
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, event);
    TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_FALSE(heartbeat.ping_outstanding);
    TEST_ASSERT_EQUAL_UINT32(1U, heartbeat.lost_count);
    TEST_ASSERT_EQUAL_UINT32(4000U, heartbeat.next_ping_at_ms);
}

void test_failed_ping_is_throttled_without_counting_connection_loss(void)
{
    lisa_websocket_heartbeat_event_t event;

    heartbeat.lost_count = 2U;
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, lisa_websocket_heartbeat_poll(&heartbeat, 2000U));
    event = lisa_websocket_heartbeat_on_ping_result(&heartbeat, 2000U, false);

    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PING_SEND_FAILED, event);
    TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_FALSE(heartbeat.ping_outstanding);
    TEST_ASSERT_EQUAL_UINT32(2U, heartbeat.lost_count);
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE, lisa_websocket_heartbeat_poll(&heartbeat, 2999U));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, lisa_websocket_heartbeat_poll(&heartbeat, 3000U));
}

void test_repeated_ping_send_failures_never_reach_disconnect_limit(void)
{
    lisa_websocket_heartbeat_event_t event;
    uint32_t now_ms = 2000U;
    uint32_t retry;

    for (retry = 0U; retry < 10U; ++retry) {
        TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING,
                              lisa_websocket_heartbeat_poll(&heartbeat, now_ms));
        event = lisa_websocket_heartbeat_on_ping_result(&heartbeat, now_ms, false);
        TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PING_SEND_FAILED, event);
        TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
        now_ms += 1000U;
    }

    TEST_ASSERT_EQUAL_UINT32(0U, heartbeat.lost_count);
}

void test_pong_resets_outstanding_and_lost_count(void)
{
    uint32_t rtt_ms = 0U;

    heartbeat.lost_count = 2U;
    send_ping_successfully(2000U);

    TEST_ASSERT_TRUE(lisa_websocket_heartbeat_on_pong(&heartbeat, 2250U, NULL, &rtt_ms));
    TEST_ASSERT_EQUAL_UINT32(250U, rtt_ms);
    TEST_ASSERT_FALSE(heartbeat.ping_outstanding);
    TEST_ASSERT_EQUAL_UINT32(0U, heartbeat.lost_count);
    TEST_ASSERT_EQUAL_UINT32(3250U, heartbeat.next_ping_at_ms);
}

void test_late_pong_restores_connection_without_reporting_rtt(void)
{
    uint32_t rtt_ms = 1234U;

    send_ping_successfully(2000U);
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT,
                          lisa_websocket_heartbeat_poll(&heartbeat, 4000U));

    TEST_ASSERT_FALSE(lisa_websocket_heartbeat_on_pong(&heartbeat, 4100U, NULL, &rtt_ms));
    TEST_ASSERT_EQUAL_UINT32(1234U, rtt_ms);
    TEST_ASSERT_EQUAL_UINT32(0U, heartbeat.lost_count);
    TEST_ASSERT_EQUAL_UINT32(5100U, heartbeat.next_ping_at_ms);
}

void test_late_pong_after_poll_keeps_timeout_but_cancels_disconnect_and_ping(void)
{
    lisa_websocket_heartbeat_event_t event;
    uint32_t rtt_ms = 1234U;

    lisa_websocket_heartbeat_init(&heartbeat, 1000U, 2000U, 1U);
    send_ping_successfully(2000U);

    event = lisa_websocket_heartbeat_poll(&heartbeat, 4100U);
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT, event);
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, event);

    TEST_ASSERT_FALSE(lisa_websocket_heartbeat_on_pong(&heartbeat, 4100U, &event, &rtt_ms));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT, event);
    TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, event);
    TEST_ASSERT_EQUAL_UINT32(1234U, rtt_ms);
    TEST_ASSERT_EQUAL_UINT32(0U, heartbeat.lost_count);
    TEST_ASSERT_EQUAL_UINT32(5100U, heartbeat.next_ping_at_ms);
}

void test_retry_limit_disconnects_after_consecutive_pong_timeouts(void)
{
    lisa_websocket_heartbeat_event_t event;
    uint32_t ping_at = 2000U;
    uint32_t retry;

    send_ping_successfully(ping_at);
    for (retry = 1U; retry <= 3U; ++retry) {
        event = lisa_websocket_heartbeat_poll(&heartbeat, ping_at + 2000U);
        TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT, event);
        if (retry < 3U) {
            TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, event);
            TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
            ping_at += 2000U;
            TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE,
                                  lisa_websocket_heartbeat_on_ping_result(&heartbeat, ping_at, true));
        }
    }

    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_EQUAL_UINT32(3U, heartbeat.lost_count);
}

void test_default_retry_limit_disconnects_ten_seconds_after_first_ping(void)
{
    lisa_websocket_heartbeat_event_t event = LISA_WEBSOCKET_HEARTBEAT_NONE;
    uint32_t ping_at = 1000U;
    uint32_t retry;

    lisa_websocket_heartbeat_init(&heartbeat, 0U, 2000U, 5U);
    send_ping_successfully(ping_at);

    for (retry = 1U; retry <= 5U; ++retry) {
        event = lisa_websocket_heartbeat_poll(&heartbeat, ping_at + 2000U);
        if (retry < 5U) {
            TEST_ASSERT_BITS_LOW(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
            ping_at += 2000U;
            TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE,
                                  lisa_websocket_heartbeat_on_ping_result(&heartbeat, ping_at, true));
        }
    }

    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_DISCONNECT, event);
    TEST_ASSERT_EQUAL_UINT32(11000U, ping_at + 2000U);
}

void test_initial_ping_deadline_is_wrap_safe(void)
{
    const uint32_t start_ms = UINT32_MAX - 500U;

    lisa_websocket_heartbeat_init(&heartbeat, start_ms, 2000U, 3U);

    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE,
                          lisa_websocket_heartbeat_poll(&heartbeat, start_ms + 999U));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING,
                          lisa_websocket_heartbeat_poll(&heartbeat, start_ms + 1000U));
}

void test_outstanding_ping_timeout_is_wrap_safe(void)
{
    const uint32_t ping_at = UINT32_MAX - 500U;

    lisa_websocket_heartbeat_init(&heartbeat, ping_at - 1000U, 2000U, 3U);
    send_ping_successfully(ping_at);

    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE,
                          lisa_websocket_heartbeat_poll(&heartbeat, ping_at + 1999U));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_PONG_TIMEOUT,
                          lisa_websocket_heartbeat_poll(&heartbeat, ping_at + 2000U));
}

void test_pong_rtt_is_wrap_safe(void)
{
    const uint32_t ping_at = UINT32_MAX - 100U;
    uint32_t rtt_ms = 0U;

    lisa_websocket_heartbeat_init(&heartbeat, ping_at - 1000U, 2000U, 3U);
    send_ping_successfully(ping_at);

    TEST_ASSERT_TRUE(lisa_websocket_heartbeat_on_pong(&heartbeat, ping_at + 250U, NULL, &rtt_ms));
    TEST_ASSERT_EQUAL_UINT32(250U, rtt_ms);
}

void test_zero_configuration_is_safely_clamped(void)
{
    lisa_websocket_heartbeat_init(&heartbeat, 10U, 0U, 0U);

    TEST_ASSERT_EQUAL_UINT32(1U, heartbeat.timeout_ms);
    TEST_ASSERT_EQUAL_UINT32(1U, heartbeat.ping_interval_ms);
    TEST_ASSERT_EQUAL_UINT32(1U, heartbeat.retry_limit);
    TEST_ASSERT_EQUAL_INT(LISA_WEBSOCKET_HEARTBEAT_NONE, lisa_websocket_heartbeat_poll(&heartbeat, 10U));
    TEST_ASSERT_BITS_HIGH(LISA_WEBSOCKET_HEARTBEAT_SEND_PING, lisa_websocket_heartbeat_poll(&heartbeat, 11U));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_first_ping_is_due_at_half_timeout);
    RUN_TEST(test_successful_ping_starts_deadline_and_is_not_repeated);
    RUN_TEST(test_pong_timeout_requests_immediate_next_ping);
    RUN_TEST(test_failed_ping_is_throttled_without_counting_connection_loss);
    RUN_TEST(test_repeated_ping_send_failures_never_reach_disconnect_limit);
    RUN_TEST(test_pong_resets_outstanding_and_lost_count);
    RUN_TEST(test_late_pong_restores_connection_without_reporting_rtt);
    RUN_TEST(test_late_pong_after_poll_keeps_timeout_but_cancels_disconnect_and_ping);
    RUN_TEST(test_retry_limit_disconnects_after_consecutive_pong_timeouts);
    RUN_TEST(test_default_retry_limit_disconnects_ten_seconds_after_first_ping);
    RUN_TEST(test_initial_ping_deadline_is_wrap_safe);
    RUN_TEST(test_outstanding_ping_timeout_is_wrap_safe);
    RUN_TEST(test_pong_rtt_is_wrap_safe);
    RUN_TEST(test_zero_configuration_is_safely_clamped);

    return UNITY_END();
}
