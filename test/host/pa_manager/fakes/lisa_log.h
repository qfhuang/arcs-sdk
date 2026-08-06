#ifndef FAKE_LISA_LOG_H
#define FAKE_LISA_LOG_H

void fake_lisa_log(const char *tag, const char *format, ...);

#define LISA_LOGE(...) fake_lisa_log(__VA_ARGS__)
#define LISA_LOGW(...) fake_lisa_log(__VA_ARGS__)
#define LISA_LOGI(...) fake_lisa_log(__VA_ARGS__)
#define LISA_LOGD(...) fake_lisa_log(__VA_ARGS__)

#endif
