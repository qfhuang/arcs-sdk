#include "acmf_test_support.h"

#include <sched.h>
#include <time.h>

extern void fake_runtime_reset(void);
extern void fake_runtime_assert_clean(void);

static bool monotonic_now(struct timespec *now)
{
    return clock_gettime(CLOCK_MONOTONIC, now) == 0;
}

static void add_milliseconds(struct timespec *deadline, uint32_t timeout_ms)
{
    deadline->tv_sec += (time_t)(timeout_ms / 1000U);
    deadline->tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;

    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
}

static bool timespec_at_or_after(const struct timespec *now,
                                 const struct timespec *deadline)
{
    return now->tv_sec > deadline->tv_sec ||
           (now->tv_sec == deadline->tv_sec &&
            now->tv_nsec >= deadline->tv_nsec);
}

bool acmf_test_wait_until(acmf_test_predicate_t predicate, void *ctx,
                          uint32_t timeout_ms)
{
    struct timespec deadline;
    struct timespec now;

    if (predicate == NULL) {
        return false;
    }

    if (!monotonic_now(&deadline)) {
        return false;
    }
    if (predicate(ctx)) {
        return true;
    }

    add_milliseconds(&deadline, timeout_ms);
    if (timeout_ms == 0) {
        return false;
    }

    for (;;) {
        sched_yield();
        if (!monotonic_now(&now) || timespec_at_or_after(&now, &deadline)) {
            return false;
        }
        if (predicate(ctx)) {
            return true;
        }
    }
}

void acmf_test_reset(void)
{
    fake_runtime_reset();
}

void acmf_test_assert_clean(void)
{
    fake_runtime_assert_clean();
}
