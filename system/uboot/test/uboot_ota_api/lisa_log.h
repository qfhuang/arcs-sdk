/* Host-side stub for lisa_log.h — the real header lives in the parent repo
 * (system/log/lisa_log.h) which isn't on this unit test's include path. The
 * tested sources only use LOG-level macros, so a no-op stub is enough. */
#pragma once

#define LOGE(...) ((void)0)
#define LOGW(...) ((void)0)
#define LOGI(...) ((void)0)
#define LOGD(...) ((void)0)
#define LOGV(...) ((void)0)
#define LOGH(name, data, len) ((void)0)
