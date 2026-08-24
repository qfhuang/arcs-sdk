#include "acmf_test_support.h"
#include "acmf.h"
#include "fake_tunner_api.h"
#include "tunner_audio_play.h"
#include "unity.h"

#include <errno.h>
#include <string.h>

acmf_card_t *acmf_card_dac_init(void);
acmf_card_t *acmf_dac_tuner_track_card(acmf_card_t *card);
acmf_handle_t *acmf_dac_tuner_track_handle(acmf_handle_t *handle);
int acmf_dac_tuner_close_handle(acmf_handle_t *handle);
int acmf_dac_tuner_unregister_card(acmf_card_t *card);

static const acmf_config_t s_dac_format = {16000, 1, 16};

static acmf_card_t *register_dac(void)
{
    acmf_card_t *card = acmf_dac_tuner_track_card(acmf_card_dac_init());

    TEST_ASSERT_NOT_NULL(card);
    return card;
}

static acmf_handle_t *open_registered_dac(const char *name)
{
    return acmf_dac_tuner_track_handle(acmf_handle_open(
        name, ACMF_CAP_OUTPUT, &s_dac_format));
}

static acmf_handle_t *open_dac(const char *name)
{
    (void)register_dac();
    return open_registered_dac(name);
}

static fake_tunner_snapshot_t tuner_snapshot(void)
{
    fake_tunner_snapshot_t snapshot;

    memset(&snapshot, 0, sizeof(snapshot));
    fake_tunner_get_snapshot(&snapshot);
    TEST_ASSERT_FALSE_MESSAGE(snapshot.history_overflow,
                              "fake tuner call history overflow");
    return snapshot;
}

static void assert_call(const fake_tunner_snapshot_t *snapshot, size_t index,
                        fake_tunner_op_t op, uint32_t arg0, uint32_t arg1)
{
    TEST_ASSERT_LESS_THAN(snapshot->history_count, index);
    TEST_ASSERT_EQUAL_INT(op, snapshot->history[index].op);
    TEST_ASSERT_EQUAL_UINT32(arg0, snapshot->history[index].arg0);
    TEST_ASSERT_EQUAL_UINT32(arg1, snapshot->history[index].arg1);
}

void test_card_dac_tuner_init_failure_stops_before_prepare(void)
{
    fake_tunner_snapshot_t snapshot;

    fake_tunner_set_init_result(-EIO);
    TEST_ASSERT_NULL(open_dac("dac"));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.init_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_FALSE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.history_count);
    assert_call(&snapshot, 0, FAKE_TUNNER_OP_INIT, 0, 0);
}

void test_card_dac_tuner_first_write_prepare_failure_keeps_closeable_handle(void)
{
    const int16_t data[] = {1, 2};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    fake_tunner_set_prepare_result(-ENOMEM);
    TEST_ASSERT_EQUAL_INT(-ENOMEM, acmf_handle_write(handle, data, 2));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.init_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.history_count);
    assert_call(&snapshot, 0, FAKE_TUNNER_OP_INIT, 0, 0);
    assert_call(&snapshot, 1, FAKE_TUNNER_OP_PREPARE, 16000, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(0, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.history_count);
}

void test_card_dac_tuner_success_open_defers_prepare_until_first_write(void)
{
    fake_tunner_snapshot_t snapshot;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, config.channels);
    TEST_ASSERT_EQUAL_UINT8(16, config.bits_per_sample);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.init_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.prepare_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.history_count);
}

void test_card_dac_tuner_write_converts_samples_to_exact_bytes(void)
{
    const int16_t data[] = {1, -2, 0x1234};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");
    int write_result;

    TEST_ASSERT_NOT_NULL(handle);
    write_result = acmf_handle_write(handle, data, 3);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT32(sizeof(data), snapshot.last_write_bytes);
    TEST_ASSERT_EQUAL_UINT32(16000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_UINT(sizeof(data), snapshot.write_data_size);
    TEST_ASSERT_EQUAL_MEMORY(data, snapshot.write_data, sizeof(data));
    TEST_ASSERT_FALSE(snapshot.write_overflow);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_TRUE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_auto_recovery_calls);
    assert_call(&snapshot, 2, FAKE_TUNNER_OP_WRITE, sizeof(data), 16000);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
    snapshot = tuner_snapshot();
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT32(sizeof(data), snapshot.last_write_bytes);
    TEST_ASSERT_EQUAL_UINT32(16000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_UINT(sizeof(data), snapshot.write_data_size);
    TEST_ASSERT_EQUAL_MEMORY(data, snapshot.write_data, sizeof(data));
    TEST_ASSERT_FALSE(snapshot.write_overflow);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_EQUAL_UINT(5, snapshot.history_count);
    assert_call(&snapshot, 3, FAKE_TUNNER_OP_DRAIN, 1000, 0);
    assert_call(&snapshot, 4, FAKE_TUNNER_OP_STOP, 0, 0);

    TEST_ASSERT_EQUAL_INT(3, write_result);
}

void test_card_dac_tuner_write_error_and_bounded_capture(void)
{
    int16_t data[FAKE_TUNNER_WRITE_DATA_MAX / sizeof(int16_t) + 1U];
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    for (size_t i = 0; i < sizeof(data) / sizeof(data[0]); ++i) {
        data[i] = (int16_t)i;
    }
    TEST_ASSERT_GREATER_THAN(0, acmf_handle_write(
                                    handle, data,
                                    (int)(sizeof(data) / sizeof(data[0]))));
    snapshot = tuner_snapshot();
    TEST_ASSERT_TRUE(snapshot.write_overflow);
    TEST_ASSERT_EQUAL_UINT(FAKE_TUNNER_WRITE_DATA_MAX,
                           snapshot.write_data_size);
    TEST_ASSERT_EQUAL_MEMORY(data, snapshot.write_data,
                             FAKE_TUNNER_WRITE_DATA_MAX);

    fake_tunner_set_write_result(4);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, data, 3));

    fake_tunner_set_write_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, data, 1));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(3, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT32(sizeof(int16_t), snapshot.last_write_bytes);
}

void test_card_dac_tuner_close_is_ordered_and_failure_safe(void)
{
    const int16_t data[] = {1};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_GREATER_THAN(0, acmf_handle_write(handle, data, 1));
    fake_tunner_set_drain_result(-EIO);
    fake_tunner_set_stop_result(-EBUSY);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_TRUE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT32(1000, snapshot.last_drain_timeout_ms);
    TEST_ASSERT_EQUAL_UINT(5, snapshot.history_count);
    assert_call(&snapshot, 3, FAKE_TUNNER_OP_DRAIN, 1000, 0);
    assert_call(&snapshot, 4, FAKE_TUNNER_OP_STOP, 0, 0);
}

void test_card_dac_tuner_hw_config_rejects_invalid_and_ignores_noops(void)
{
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(
                                       handle, &(acmf_hw_config_t){16000, 2, 16}));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(
                                       handle, &(acmf_hw_config_t){16000, 1, 24}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){0, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){16000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(handle, NULL));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.history_count);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.stop_calls);
}

void test_card_dac_tuner_unsupported_rate_keeps_active_session(void)
{
    const int16_t data[] = {3, -4};
    fake_tunner_snapshot_t before;
    fake_tunner_snapshot_t after;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, data, 2));
    before = tuner_snapshot();

    TEST_ASSERT_EQUAL_INT(-ENOTSUP, acmf_handle_set_hw_config(
                                         handle,
                                         &(acmf_hw_config_t){44100, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    after = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(before.prepare_calls, after.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(before.drain_calls, after.drain_calls);
    TEST_ASSERT_EQUAL_UINT(before.stop_calls, after.stop_calls);
    TEST_ASSERT_EQUAL_UINT(before.history_count, after.history_count);

    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, data, 2));
    after = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(before.prepare_calls, after.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(before.write_calls + 1U, after.write_calls);
    TEST_ASSERT_EQUAL_UINT32(16000, after.last_write_rate);
}

void test_card_dac_tuner_rate_change_before_first_write_prepares_new_rate(void)
{
    static const int16_t data[] = {7, -7};
    static const int16_t expected[] = {7, 7, 7, -7, -7, -7};
    fake_tunner_snapshot_t snapshot;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_dac(ACMF_DEFAULT);
    int write_result;

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(48000, config.sample_rate);
    write_result = acmf_handle_write(handle, data, 2);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.last_prepare_rate);
    TEST_ASSERT_EQUAL_UINT32(sizeof(expected), snapshot.last_write_bytes);
    TEST_ASSERT_EQUAL_UINT32(6, snapshot.last_write_bytes / sizeof(int16_t));
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_UINT(sizeof(expected), snapshot.write_data_size);
    TEST_ASSERT_EQUAL_MEMORY(expected, snapshot.write_data, sizeof(expected));
    TEST_ASSERT_FALSE(snapshot.write_overflow);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_TRUE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.prepared_rate);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_auto_recovery_calls);
    TEST_ASSERT_EQUAL_UINT(3, snapshot.history_count);
    assert_call(&snapshot, 1, FAKE_TUNNER_OP_PREPARE, 48000, 0);
    assert_call(&snapshot, 2, FAKE_TUNNER_OP_WRITE, sizeof(expected), 48000);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
    snapshot = tuner_snapshot();
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT32(sizeof(expected), snapshot.last_write_bytes);
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_UINT(sizeof(expected), snapshot.write_data_size);
    TEST_ASSERT_EQUAL_MEMORY(expected, snapshot.write_data, sizeof(expected));
    TEST_ASSERT_FALSE(snapshot.write_overflow);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_EQUAL_UINT(5, snapshot.history_count);
    assert_call(&snapshot, 3, FAKE_TUNNER_OP_DRAIN, 1000, 0);
    assert_call(&snapshot, 4, FAKE_TUNNER_OP_STOP, 0, 0);

    TEST_ASSERT_EQUAL_INT(6, write_result);
}

void test_card_dac_tuner_active_rate_change_defers_reprepare_and_can_retry(void)
{
    const int16_t data[] = {3, 4};
    const int16_t expected_48k[] = {3, 3, 3, 4, 4, 4};
    fake_tunner_snapshot_t snapshot;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_GREATER_THAN(0, acmf_handle_write(handle, data, 2));
    fake_tunner_set_prepare_result(-EIO);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(48000, config.sample_rate);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, data, 2));
    fake_tunner_set_prepare_result(0);
    TEST_ASSERT_GREATER_THAN(0, acmf_handle_write(handle, data, 2));
    snapshot = tuner_snapshot();
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_TRUE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_auto_recovery_calls);
    TEST_ASSERT_EQUAL_UINT(3, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));

    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT32(48000, snapshot.last_write_rate);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_auto_recovery_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_UINT(10, snapshot.history_count);
    assert_call(&snapshot, 1, FAKE_TUNNER_OP_PREPARE, 16000, 0);
    assert_call(&snapshot, 2, FAKE_TUNNER_OP_WRITE, sizeof(data), 16000);
    assert_call(&snapshot, 3, FAKE_TUNNER_OP_DRAIN, 200, 0);
    assert_call(&snapshot, 4, FAKE_TUNNER_OP_STOP, 0, 0);
    assert_call(&snapshot, 5, FAKE_TUNNER_OP_PREPARE, 48000, 0);
    assert_call(&snapshot, 6, FAKE_TUNNER_OP_PREPARE, 48000, 0);
    assert_call(&snapshot, 7, FAKE_TUNNER_OP_WRITE, sizeof(expected_48k), 48000);
    assert_call(&snapshot, 8, FAKE_TUNNER_OP_DRAIN, 1000, 0);
    assert_call(&snapshot, 9, FAKE_TUNNER_OP_STOP, 0, 0);
}

void test_card_dac_tuner_rate_change_stop_failure_preserves_config(void)
{
    const int16_t data[] = {5, -5};
    acmf_hw_config_t config = {0};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_GREATER_THAN(0, acmf_handle_write(handle, data, 2));

    fake_tunner_set_stop_result(-EBUSY);
    TEST_ASSERT_EQUAL_INT(-EBUSY, acmf_handle_set_hw_config(
                                     handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.stop_calls);
    TEST_ASSERT_TRUE(snapshot.prepared);

    fake_tunner_set_stop_result(0);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(48000, config.sample_rate);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(2, snapshot.stop_calls);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
}

void test_card_dac_tuner_closed_and_failed_open_handles_reject_operations(void)
{
    const int16_t data[] = {1};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle;

    fake_tunner_set_init_result(-EIO);
    TEST_ASSERT_NULL(open_dac("dac"));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(NULL, data, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(
                                       NULL, &(acmf_hw_config_t){16000, 1, 16}));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.history_count);

    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_unregister_card(
                                  acmf_card_find("dac")));
    fake_tunner_set_init_result(0);
    handle = open_dac("dac");
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_write(handle, data, 1));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_get_hw_config(
                                       handle, &(acmf_hw_config_t){0}));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_set_hw_config(
                                       handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_UINT(snapshot.history_count,
                           tuner_snapshot().history_count);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
}

void test_card_dac_tuner_reopen_reuses_card_lifetime_tuner(void)
{
    const int16_t data[] = {1, -1};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *first = open_dac("dac");

    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(first, data, 2));
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(first));

    acmf_handle_t *second = open_registered_dac("dac");
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(second, data, 2));
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(second));

    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.init_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);
    TEST_ASSERT_TRUE(snapshot.initialized);
    TEST_ASSERT_FALSE(snapshot.prepared);
}

void test_card_dac_tuner_refcount_and_force_unregister_cleanup_once(void)
{
    fake_tunner_snapshot_t snapshot;
    fake_tunner_snapshot_t after_stale_close;
    acmf_card_t *card = register_dac();
    acmf_handle_t *first = open_registered_dac("dac");
    acmf_handle_t *second = open_registered_dac(ACMF_DEFAULT);

    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1, snapshot.init_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.prepare_calls);

    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(first));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(0, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.deinit_calls);

    fake_tunner_set_drain_result(-EIO);
    fake_tunner_set_stop_result(-EBUSY);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_unregister_card(card));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(0, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.deinit_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.history_count);
    assert_call(&snapshot, 1, FAKE_TUNNER_OP_DEINIT, 0, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(second));
    after_stale_close = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(snapshot.drain_calls,
                           after_stale_close.drain_calls);
    TEST_ASSERT_EQUAL_UINT(snapshot.stop_calls,
                           after_stale_close.stop_calls);
    TEST_ASSERT_EQUAL_UINT(snapshot.deinit_calls,
                           after_stale_close.deinit_calls);
    TEST_ASSERT_EQUAL_UINT(snapshot.history_count,
                           after_stale_close.history_count);
    TEST_ASSERT_EQUAL_MEMORY(snapshot.history, after_stale_close.history,
                             snapshot.history_count * sizeof(snapshot.history[0]));
    TEST_ASSERT_FALSE(after_stale_close.initialized);
    TEST_ASSERT_FALSE(after_stale_close.prepared);
}

void test_card_dac_tuner_seek_reset_preserves_handle_and_reprepares(void)
{
    const int16_t data[] = {1, -1};
    fake_tunner_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac("dac");

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, data, 2));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_reset_output(handle, 10U));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(1U, snapshot.reset_for_seek_calls);
    TEST_ASSERT_EQUAL_UINT32(10U, snapshot.last_reset_fade_ms);
    TEST_ASSERT_FALSE(snapshot.prepared);
    TEST_ASSERT_TRUE(snapshot.initialized);

    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, data, 2));
    snapshot = tuner_snapshot();
    TEST_ASSERT_EQUAL_UINT(2U, snapshot.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(2U, snapshot.write_calls);
    TEST_ASSERT_TRUE(snapshot.prepared);
    TEST_ASSERT_EQUAL_INT(0, acmf_dac_tuner_close_handle(handle));
}

void run_card_dac_tuner_tests(void)
{
    RUN_TEST(test_card_dac_tuner_init_failure_stops_before_prepare);
    RUN_TEST(test_card_dac_tuner_first_write_prepare_failure_keeps_closeable_handle);
    RUN_TEST(test_card_dac_tuner_success_open_defers_prepare_until_first_write);
    RUN_TEST(test_card_dac_tuner_write_converts_samples_to_exact_bytes);
    RUN_TEST(test_card_dac_tuner_write_error_and_bounded_capture);
    RUN_TEST(test_card_dac_tuner_close_is_ordered_and_failure_safe);
    RUN_TEST(test_card_dac_tuner_hw_config_rejects_invalid_and_ignores_noops);
    RUN_TEST(test_card_dac_tuner_unsupported_rate_keeps_active_session);
    RUN_TEST(test_card_dac_tuner_rate_change_before_first_write_prepares_new_rate);
    RUN_TEST(test_card_dac_tuner_active_rate_change_defers_reprepare_and_can_retry);
    RUN_TEST(test_card_dac_tuner_rate_change_stop_failure_preserves_config);
    RUN_TEST(test_card_dac_tuner_closed_and_failed_open_handles_reject_operations);
    RUN_TEST(test_card_dac_tuner_reopen_reuses_card_lifetime_tuner);
    RUN_TEST(test_card_dac_tuner_refcount_and_force_unregister_cleanup_once);
    RUN_TEST(test_card_dac_tuner_seek_reset_preserves_handle_and_reprepares);
}
