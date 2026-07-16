#ifndef FAKE_LISA_LOG_H
#define FAKE_LISA_LOG_H

#include <assert.h>

static inline void fake_lisa_log_sink(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

#define LOGE(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LOGW(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LOGI(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LOGD(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LOGV(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LOGH(...) ((void)0)

#define LISA_LOGE(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOGW(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOGI(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOGD(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOGV(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOGT(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOG(...) fake_lisa_log_sink(__VA_ARGS__)
#define LISA_LOG_RAW(...) fake_lisa_log_sink(NULL, __VA_ARGS__)
#define LISA_LOGH(...) ((void)0)

#define LISA_ASSERT(expression, ...) assert(expression)

#define LISA_NLOGD LOGD
#define LISA_NLOGI LOGI
#define LISA_NLOGW LOGW
#define LISA_NLOGE LOGE
#define LISA_NLOGV LOGV

#endif
