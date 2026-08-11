#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lisa_mem.h"
#include "lisa_mutex.h"
#include "lisa_time.h"
#include "lisa_timer.h"
#include "pa_manager.h"
#include "unity.h"

static struct {
    uint64_t now_ms;
    lisa_timer_t *timer;
    bool timer_stop_fail;
    bool timer_change_fail;
    bool timer_start_fail;
    int timer_stop_calls;
    int timer_change_calls;
    int timer_start_calls;
    int pa_on_calls;
    int pa_off_calls;
    int pa_state;
    bool pa_on_fail;
    bool pa_off_fail;
} s_fake;

#define CHECK(condition) TEST_ASSERT_TRUE(condition)

void fake_lisa_log(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

void *lisa_mem_alloc(uint32_t size)
{
    return malloc(size);
}

void lisa_mem_free(void *ptr)
{
    free(ptr);
}

lisa_mutex_t *lisa_mutex_create(void)
{
    lisa_mutex_t *mutex = malloc(sizeof(*mutex));

    if (mutex != NULL && pthread_mutex_init(&mutex->native, NULL) != 0) {
        free(mutex);
        return NULL;
    }
    return mutex;
}

lisa_err_t lisa_mutex_lock(lisa_mutex_t *mutex, int32_t block_time)
{
    (void)block_time;
    return mutex != NULL && pthread_mutex_lock(&mutex->native) == 0 ? LISA_OK : LISA_FAIL;
}

lisa_err_t lisa_mutex_unlock(lisa_mutex_t *mutex)
{
    return mutex != NULL && pthread_mutex_unlock(&mutex->native) == 0 ? LISA_OK : LISA_FAIL;
}

lisa_err_t lisa_mutex_delete(lisa_mutex_t *mutex)
{
    if (mutex == NULL) {
        return LISA_FAIL;
    }
    (void)pthread_mutex_destroy(&mutex->native);
    free(mutex);
    return LISA_OK;
}

uint64_t lisa_os_get_tick_ms(void)
{
    return s_fake.now_ms;
}

lisa_timer_t *lisa_timer_create(uint32_t period_ms, lisa_timercb_t cb, void *arg)
{
    lisa_timer_t *timer = calloc(1, sizeof(*timer));

    if (timer != NULL) {
        timer->period_ms = period_ms;
        timer->cb = cb;
        timer->arg = arg;
        s_fake.timer = timer;
    }
    return timer;
}

lisa_err_t lisa_timer_delete(lisa_timer_t *timer)
{
    if (timer == NULL) {
        return LISA_FAIL;
    }
    if (s_fake.timer == timer) {
        s_fake.timer = NULL;
    }
    free(timer);
    return LISA_OK;
}

lisa_err_t lisa_timer_start(lisa_timer_t *timer)
{
    s_fake.timer_start_calls++;
    if (timer == NULL || s_fake.timer_start_fail) {
        return LISA_FAIL;
    }
    timer->active = true;
    return LISA_OK;
}

lisa_err_t lisa_timer_stop(lisa_timer_t *timer)
{
    s_fake.timer_stop_calls++;
    if (timer == NULL || s_fake.timer_stop_fail) {
        return LISA_FAIL;
    }
    timer->active = false;
    return LISA_OK;
}

lisa_err_t lisa_timer_change_period(lisa_timer_t *timer, uint32_t period_ms)
{
    s_fake.timer_change_calls++;
    if (timer == NULL || s_fake.timer_change_fail) {
        return LISA_FAIL;
    }
    timer->period_ms = period_ms;
    return LISA_OK;
}

bool lisa_timer_isactive(lisa_timer_t *timer)
{
    return timer != NULL && timer->active;
}

static int fake_pa_control(int onoff)
{
    if (onoff) {
        s_fake.pa_on_calls++;
        if (s_fake.pa_on_fail) {
            return -1;
        }
    } else {
        s_fake.pa_off_calls++;
        if (s_fake.pa_off_fail) {
            return -1;
        }
    }
    s_fake.pa_state = onoff;
    return 0;
}

static int test_begin(void)
{
    pa_manager_config_t config = {.ctrl_callback = fake_pa_control};

    pa_manager_deinit();
    memset(&s_fake, 0, sizeof(s_fake));
    s_fake.now_ms = 1000U;
    return pa_manager_init(&config);
}

static void test_end(void)
{
    pa_manager_deinit();
}

/* 手动投递一个已经在途的回调；即便 fake timer 已被 stop，也允许它到达。 */
static void fire_timer_at(uint64_t now_ms)
{
    lisa_timer_t *timer = s_fake.timer;

    s_fake.now_ms = now_ms;
    if (timer != NULL && timer->cb != NULL) {
        timer->cb(timer);
    }
}

static void test_first_on_and_last_delayed_off(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_on_calls == 1);

    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_off_calls == 0);
    fire_timer_at(2000U);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_multiple_references_keep_pa_on(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(s_fake.pa_on_calls == 1);
    CHECK(pa_manager_get_ref_count() == 2);

    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    fire_timer_at(5000U);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_off_calls == 0);
    test_end();
}

static void test_new_on_cancels_old_callback(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_control(1, 0) == 0);

    fire_timer_at(3000U);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_off_calls == 0);
    test_end();
}

static void test_stop_failure_cannot_turn_off_active_pa(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);

    s_fake.timer_stop_fail = true;
    CHECK(pa_manager_control(1, 0) == 0);
    fire_timer_at(3000U);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_state == 1);
    CHECK(s_fake.pa_off_calls == 0);
    test_end();
}

static void test_callback_then_on_ends_on(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    fire_timer_at(2000U);
    CHECK(s_fake.pa_state == 0);

    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_state == 1);
    CHECK(s_fake.pa_on_calls == 2);
    test_end();
}

static void test_old_callback_cannot_consume_new_deadline(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0); /* deadline 2000 */
    CHECK(pa_manager_control(1, 0) == 0);

    s_fake.now_ms = 1500U;
    CHECK(pa_manager_control(0, 1000) == 0); /* 新 deadline 2500 */
    fire_timer_at(2000U);                    /* 模拟旧 callback */
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_off_calls == 0);
    fire_timer_at(2500U);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_schedule_stop_failure_falls_back_to_immediate_off(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.timer_stop_fail = true;
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    fire_timer_at(5000U);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_timer_change_failure_falls_back_to_immediate_off(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.timer_change_fail = true;
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    fire_timer_at(5000U);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_timer_start_failure_falls_back_to_immediate_off(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.timer_start_fail = true;
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_gpio_failures_do_not_publish_false_state(void)
{
    CHECK(test_begin() == 0);
    /* ON 失败：引用没有被消费，状态也不能谎报为已开。 */
    s_fake.pa_on_fail = true;
    CHECK(pa_manager_control(1, 0) != 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 0);

    /* OFF 失败：引用照常归还，但状态必须如实反映 PA 仍开着。 */
    s_fake.pa_on_fail = false;
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.pa_off_fail = true;
    CHECK(pa_manager_control(0, 0) != 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_state == 1);
    test_end();
}

/* release 语义：OFF 一定归还引用。若失败时把引用退回去，那些所有权标记随调用返回即
 * 消失的调用方（video port / shell）就再也无法归还，PA 将永久关不掉。 */
static void test_off_failure_still_releases_reference(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.pa_off_fail = true;
    CHECK(pa_manager_control(0, 0) != 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 1);

    /* PA 实际仍开着：下一轮 ON 不该重复操作硬件，OFF 应重试并真正关掉。 */
    s_fake.pa_off_fail = false;
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(s_fake.pa_on_calls == 1);
    CHECK(pa_manager_control(0, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_state == 0);
    test_end();
}

/* timer 命令排不进队列时会退化为立即关闭，此时硬件再失败也必须归还引用。 */
static void test_delayed_off_failure_still_releases_reference(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    s_fake.timer_stop_fail = true;
    s_fake.pa_off_fail = true;
    CHECK(pa_manager_control(0, 1000) != 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_state == 1);
    test_end();
}

static void test_delayed_gpio_failure_keeps_state_on(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    s_fake.pa_off_fail = true;
    fire_timer_at(2000U);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_state == 1);

    s_fake.pa_off_fail = false;
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    fire_timer_at(3000U);
    CHECK(pa_manager_get_state() == 0);
    test_end();
}

static void test_deadline_is_safe_across_32_bit_tick_wrap(void)
{
    CHECK(test_begin() == 0);
    s_fake.now_ms = UINT32_MAX - 499U;
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);

    fire_timer_at((uint64_t)UINT32_MAX + 501U);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_duplicate_off_and_stale_callbacks_are_idempotent(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_control(0, 1000) == 0);
    CHECK(pa_manager_get_ref_count() == 0);

    fire_timer_at(2000U);
    fire_timer_at(3000U);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);
    test_end();
}

static void test_seek_gate_preserves_reference_and_is_idempotent(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);

    CHECK(pa_manager_seek_gate_begin() == 0);
    CHECK(pa_manager_seek_gate_begin() == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_off_calls == 1);

    CHECK(pa_manager_seek_gate_resume() == 0);
    CHECK(pa_manager_seek_gate_resume() == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_on_calls == 2);
    test_end();
}

static void test_seek_gate_resume_does_not_reopen_after_final_release(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_seek_gate_begin() == 0);

    CHECK(pa_manager_control(0, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 0);
    CHECK(pa_manager_seek_gate_resume() == 0);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_on_calls == 1);
    test_end();
}

static void test_final_release_clears_seek_gate_for_next_playback(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_seek_gate_begin() == 0);
    CHECK(pa_manager_control(0, 0) == 0);

    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_on_calls == 2);
    test_end();
}

static void test_seek_gate_defers_new_reference_until_resume(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_seek_gate_begin() == 0);

    CHECK(pa_manager_control(1, 0) == 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 0);
    CHECK(s_fake.pa_on_calls == 0);

    CHECK(pa_manager_seek_gate_resume() == 0);
    CHECK(pa_manager_get_state() == 1);
    CHECK(s_fake.pa_on_calls == 1);
    test_end();
}

static void test_seek_gate_hardware_failures_remain_retryable(void)
{
    CHECK(test_begin() == 0);
    CHECK(pa_manager_control(1, 0) == 0);

    s_fake.pa_off_fail = true;
    CHECK(pa_manager_seek_gate_begin() != 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 1);

    s_fake.pa_off_fail = false;
    CHECK(pa_manager_seek_gate_begin() == 0);
    s_fake.pa_on_fail = true;
    CHECK(pa_manager_seek_gate_resume() != 0);
    CHECK(pa_manager_get_ref_count() == 1);
    CHECK(pa_manager_get_state() == 0);

    s_fake.pa_on_fail = false;
    CHECK(pa_manager_seek_gate_resume() == 0);
    CHECK(pa_manager_get_state() == 1);
    test_end();
}

void setUp(void)
{
    pa_manager_deinit();
}

void tearDown(void)
{
    pa_manager_deinit();
}

int main(void)
{
    UnityBegin("test/host/pa_manager/test_pa_manager.c");
    RUN_TEST(test_first_on_and_last_delayed_off, __LINE__);
    RUN_TEST(test_multiple_references_keep_pa_on, __LINE__);
    RUN_TEST(test_new_on_cancels_old_callback, __LINE__);
    RUN_TEST(test_stop_failure_cannot_turn_off_active_pa, __LINE__);
    RUN_TEST(test_callback_then_on_ends_on, __LINE__);
    RUN_TEST(test_old_callback_cannot_consume_new_deadline, __LINE__);
    RUN_TEST(test_schedule_stop_failure_falls_back_to_immediate_off, __LINE__);
    RUN_TEST(test_timer_change_failure_falls_back_to_immediate_off, __LINE__);
    RUN_TEST(test_timer_start_failure_falls_back_to_immediate_off, __LINE__);
    RUN_TEST(test_gpio_failures_do_not_publish_false_state, __LINE__);
    RUN_TEST(test_off_failure_still_releases_reference, __LINE__);
    RUN_TEST(test_delayed_off_failure_still_releases_reference, __LINE__);
    RUN_TEST(test_delayed_gpio_failure_keeps_state_on, __LINE__);
    RUN_TEST(test_deadline_is_safe_across_32_bit_tick_wrap, __LINE__);
    RUN_TEST(test_duplicate_off_and_stale_callbacks_are_idempotent, __LINE__);
    RUN_TEST(test_seek_gate_preserves_reference_and_is_idempotent, __LINE__);
    RUN_TEST(test_seek_gate_resume_does_not_reopen_after_final_release, __LINE__);
    RUN_TEST(test_final_release_clears_seek_gate_for_next_playback, __LINE__);
    RUN_TEST(test_seek_gate_defers_new_reference_until_resume, __LINE__);
    RUN_TEST(test_seek_gate_hardware_failures_remain_retryable, __LINE__);
    return UnityEnd();
}
