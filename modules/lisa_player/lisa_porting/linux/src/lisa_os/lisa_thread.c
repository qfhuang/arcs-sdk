#include <lisa_mem.h>
#include <lisa_log.h>
#include <lisa_thread.h>
#include <pthread.h>
#include <unistd.h>

#define TAG "lisa_thread"

/**
 * @brief 线程创建
 * 
 * @param attr 
 * @param entry 
 * @param arg 
 * @return lisa_thread_t* 
 */
lisa_thread_t *lisa_thread_create(const lisa_thread_attr_t *attr, void (*entry)(void *), void *arg)
{
	pthread_t *thread = NULL;
	lisa_thread_t *lisa_thread = NULL;
	thread = (pthread_t *)lisa_mem_alloc(sizeof(pthread_t));
	pthread_attr_t thread_attr;
	pthread_attr_init(&thread_attr);
	pthread_attr_setstacksize(&thread_attr, attr->stack_size);
	int status = pthread_create(thread, &thread_attr, (void * (*)(void *))entry, arg);
	if (status == 0) {
		lisa_thread = (lisa_thread_t *)lisa_mem_alloc(sizeof(lisa_thread_t));
		lisa_thread->handle = (lisa_threadhandle_t)thread;
	} else {
		LISA_LOGE(TAG, "lisa_thread_create error!!!");
	}
	return lisa_thread;
}

/**
 * @brief 线程销毁
 * 
 * @param thread 
 * @return lisa_err_t 
 */
lisa_err_t lisa_thread_delete(lisa_thread_t *thread)
{
	lisa_err_t result = LISA_FAIL;
	if (thread != NULL) {
		if (thread->handle != NULL) {
			pthread_t *pthread = (pthread_t*)thread->handle;
			pthread_join(*pthread, NULL);
			lisa_mem_free(thread->handle);
		}
		lisa_mem_free(thread);
	}
	return result;
}
/**
 * @brief 线程休眠 单位：秒
 * 
 * @param seconds 
 * @return lisa_err_t 
 */
lisa_err_t lisa_thread_delay(uint32_t seconds)
{
	sleep(seconds);
	return 0;
}
/**
 * @brief 线程休眠 单位：毫秒
 * 
 * @param ms 
 * @return lisa_err_t 
 */
lisa_err_t lisa_thread_mdelay(uint32_t ms)
{
	usleep(ms * 1000);
	return 0;
}

lisa_err_t lisa_thread_yield(void)
{
	// 休眠1ms
	usleep(1 * 1000);
	return LISA_OK;
}