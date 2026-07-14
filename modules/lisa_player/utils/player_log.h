#ifndef __LISA_PLAYER_LOG_H__
#define __LISA_PLAYER_LOG_H__

#include <stdio.h>
#include <stdint.h>

#ifdef VENUSA_PLATFORM
extern char *lisa_thread_cur_thread_name(void);
#endif

#define LISA_PLY_LOG_LEVEL_NONE (0)
#define LISA_PLY_LOG_LEVEL_ERROR (1)
#define LISA_PLY_LOG_LEVEL_WARN (2)
#define LISA_PLY_LOG_LEVEL_INFO (3)
#define LISA_PLY_LOG_LEVEL_DEBUG (4)
#define LISA_PLY_LOG_LEVEL_VERBOSE (5)

#if defined(CSK6_PLATFORM) || defined(ARCS_PLATFORM) || defined(VENUSA_PLATFORM)
extern int printk(const char *__restrict fmt, ...);
#define PLY_PRINT(fmt, ...) printk(fmt, ##__VA_ARGS__)
#elif defined(R528_PLATFORM) || defined(T113_HARMONY_PLATFORM)
#include <syslog.h>
#define PLY_PRINT(fmt, ...) syslog(7, fmt, ##__VA_ARGS__)
#else
#define PLY_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#endif

/**
 * @brief 设置 Player LOG 等级
 * @param level log等级 (LISA_PLY_LOG_LEVEL_NONE ~ LISA_PLY_LOG_LEVEL_VERBOSE)
 * @return 0 设置成功
 * @return -1 设置失败
 */
int lisa_player_log_set_level(int level);

/**
 * @brief 获取 Player LOG 等级
 * @return log level
 */
uint8_t lisa_player_log_get_level();

#ifdef VENUSA_PLATFORM
	#define LISA_PLY_LOG_PRINT(level, tag, format, ...)     \
		char *_thread_name = lisa_thread_cur_thread_name(); \
		PLY_PRINT("[%s][%-12s # " tag "] " format "\n", level, _thread_name, ##__VA_ARGS__)
#else
	#define LISA_PLY_LOG_PRINT(level, tag, format, ...)     \
		PLY_PRINT("[%s][" tag "] " format "\n", level, ##__VA_ARGS__)
#endif

#define LISA_PLY_LOGV(tag, format, ...)                                  \
	do {                                                                 \
		if (lisa_player_log_get_level() >= LISA_PLY_LOG_LEVEL_VERBOSE) { \
			LISA_PLY_LOG_PRINT("V", tag, format, ##__VA_ARGS__);         \
		}                                                                \
	} while (0)

#define LISA_PLY_LOGD(tag, format, ...)                                \
	do {                                                               \
		if (lisa_player_log_get_level() >= LISA_PLY_LOG_LEVEL_DEBUG) { \
			LISA_PLY_LOG_PRINT("D", tag, format, ##__VA_ARGS__);       \
		}                                                              \
	} while (0)

#define LISA_PLY_LOGI(tag, format, ...)                               \
	do {                                                              \
		if (lisa_player_log_get_level() >= LISA_PLY_LOG_LEVEL_INFO) { \
			LISA_PLY_LOG_PRINT("I", tag, format, ##__VA_ARGS__);      \
		}                                                             \
	} while (0)

#define LISA_PLY_LOGW(tag, format, ...)                               \
	do {                                                              \
		if (lisa_player_log_get_level() >= LISA_PLY_LOG_LEVEL_WARN) { \
			LISA_PLY_LOG_PRINT("W", tag, format, ##__VA_ARGS__);      \
		}                                                             \
	} while (0)

#define LISA_PLY_LOGE(tag, format, ...)                                \
	do {                                                               \
		if (lisa_player_log_get_level() >= LISA_PLY_LOG_LEVEL_ERROR) { \
			LISA_PLY_LOG_PRINT("E", tag, format, ##__VA_ARGS__);       \
		}                                                              \
	} while (0)

#define LISA_PLY_LOG(tag, format, ...)                       \
	do {                                                     \
		LISA_PLY_LOG_PRINT("A", tag, format, ##__VA_ARGS__); \
	} while (0)

#endif
