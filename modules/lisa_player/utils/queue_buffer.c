#include <stdio.h>
#include <player_log.h>
#include <lisa_mem.h>
#include <lisa_typedef.h>
#include "queue_buffer.h"
#include "utils/ring_buffer.h"

#define TAG "que-buf"

#define QUEUE_ITEM_SIZE (1 << 9)
// Queue Buffer容量步增大小
#define QUEUE_BUF_CAPACITY_UP_STEP (5)

queue_buffer_t *queue_buf_create(
		char *name, uint8_t *buf_addr, uint32_t buf_size, uint32_t base_capacity, que_buf_func func)
{
	LISA_PLY_LOGD(TAG, "create queue buffer, addr %p, buf size %d, base count %d", buf_addr, buf_size,
			base_capacity);
	queue_buffer_t *handle;
	char que_name[32] = {0};

	if (!buf_addr) return NULL;

	// 校验大小
	if (buf_size % QUEUE_ITEM_SIZE != 0) {
		LISA_PLY_LOGE(TAG, "buf_addr size must be %d multiples.", QUEUE_ITEM_SIZE);
		return NULL;
	}
	if (!ring_is_power_of_2(buf_size)) {
		LISA_PLY_LOGE(TAG, "buffer size must be power of 2.");
		return NULL;
	}

	// 创建Handle
	handle = (queue_buffer_t *)lisa_mem_calloc(1, sizeof(queue_buffer_t));
	if (!handle) {
		LISA_PLY_LOGE(TAG, "malloc que buf fail");
		return NULL;
	}
	LISA_PLY_LOGD(TAG, "handle %p", handle);

	const int name_len = strlen(name);
	handle->name = (char *)lisa_mem_alloc(sizeof(char) * (name_len + 1));
	if (!(handle->name)) {
		LISA_PLY_LOGE(TAG, "malloc name fail");
		goto QUE_CREATE_ERR_NAME;
	}
	memcpy(handle->name, name, name_len);
	handle->name[name_len] = '\0';

	handle->m_mem_func = func;

	// 创建数据Buffer
	handle->m_buf = ring_buffer_init(buf_addr, buf_size);
	if (!(handle->m_buf)) {
		LISA_PLY_LOGE(TAG, "init ring buf fail");
		goto QUE_CREATE_ERR_RING_BUF;
	}

	handle->m_buf_size = buf_size;
	handle->m_max_capacity = buf_size / QUEUE_ITEM_SIZE;

	handle->m_capacity = base_capacity;
	if (handle->m_capacity > handle->m_max_capacity) {
		LISA_PLY_LOGW(TAG, "max capacity %d < usr define capacity %d", handle->m_max_capacity,
				handle->m_capacity);
		handle->m_capacity = handle->m_max_capacity;
	}

	// 构建初始数据数组
	sprintf(que_name, "%s_que_buf", name);
	handle->m_len_que = lisa_queue_create(handle->m_capacity, (uint8_t *)que_name, sizeof(int16_t));
	if (!(handle->m_len_que)) {
		LISA_PLY_LOGE(TAG, "create len queue fail");
		goto QUE_CREATE_ERR_QUE;
	}

	// 创建锁
	handle->m_lock = lisa_mutex_create();
	if (!(handle->m_lock)) {
		LISA_PLY_LOGE(TAG, "create mutex fail");
		goto QUE_CREATE_ERR_LOCK;
	}

	handle->m_put_lock = lisa_mutex_create();
	if (!(handle->m_put_lock)) {
		LISA_PLY_LOGE(TAG, "create put mutex fail");
		goto QUE_CREATE_ERR_PUT_LOCK;
	}

	handle->m_put_sem = lisa_semaphore_create(1);
	if (!(handle->m_put_sem)) {
		LISA_PLY_LOGE(TAG, "create put semaphore fail");
		goto QUE_CREATE_ERR_PUT_SEM;
	}

	handle->m_put_buf_sem = lisa_semaphore_create(1);
	if (!(handle->m_put_buf_sem)) {
		LISA_PLY_LOGE(TAG, "create put buf semaphore fail");
		goto QUE_CREATE_ERR_PUT_BUF_SEM;
	}

	handle->m_get_sem = lisa_semaphore_create(1);
	if (!(handle->m_get_sem)) {
		LISA_PLY_LOGE(TAG, "create get semaphore fail");
		goto QUE_CREATE_ERR_GET_SEM;
	}
	handle->m_put_sem_wait = 0;
	handle->m_put_buf_sem_wait = 0;
	handle->m_get_sem_wait = false;

	LISA_PLY_LOGD(TAG, "create queue buffer, max queue count %d", handle->m_max_capacity);
	return handle;
QUE_CREATE_ERR_GET_SEM:
	lisa_semaphore_delete(handle->m_put_buf_sem);
QUE_CREATE_ERR_PUT_BUF_SEM:
	lisa_semaphore_delete(handle->m_put_sem);
QUE_CREATE_ERR_PUT_SEM:
	lisa_mutex_delete(handle->m_put_lock);
QUE_CREATE_ERR_PUT_LOCK:
	lisa_mutex_delete(handle->m_lock);
QUE_CREATE_ERR_LOCK:
	lisa_queue_delete(handle->m_len_que);
QUE_CREATE_ERR_QUE:
	ring_buffer_free(handle->m_buf);
QUE_CREATE_ERR_RING_BUF:
	lisa_mem_free(handle->name);
QUE_CREATE_ERR_NAME:
	lisa_mem_free(handle);
	LISA_PLY_LOGE(TAG, "create queue buffer fail");
	return NULL;
}

void queue_buf_destory(queue_buffer_t *handle)
{
	if (handle) {
		if (handle->m_put_sem) {
			while(handle->m_put_sem_wait) {
				handle->m_put_sem_wait--;
				lisa_semaphore_give(handle->m_put_sem);
			}
			lisa_semaphore_delete(handle->m_put_sem);
		}
		if (handle->m_put_buf_sem) {
			while(handle->m_put_buf_sem_wait) {
				handle->m_put_buf_sem_wait--;
				lisa_semaphore_give(handle->m_put_buf_sem);
			}
			lisa_semaphore_delete(handle->m_put_buf_sem);
		}
		if (handle->m_get_sem) {
			if(handle->m_get_sem_wait) lisa_semaphore_give(handle->m_get_sem);
			lisa_semaphore_delete(handle->m_get_sem);
		}

		if (handle->m_lock) lisa_mutex_delete(handle->m_lock);
		if (handle->m_put_lock) lisa_mutex_delete(handle->m_put_lock);
		if (handle->m_len_que) {
			lisa_queue_clear(handle->m_len_que);
			lisa_queue_delete(handle->m_len_que);
		}
		if (handle->m_buf) ring_buffer_free(handle->m_buf);
		if (handle->name) lisa_mem_free(handle->name);

		lisa_mem_free(handle);
	}
}

int queue_buf_put(queue_buffer_t *handle, uint8_t *data, int16_t len)
{
	if (!handle) return -1;

	// 获取Put操作锁, 防止Put操作多线程调用
	lisa_mutex_lock(handle->m_put_lock, LISA_OS_WAIT_FOREVER);

	lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);
	bool is_full = (handle->m_count == handle->m_capacity);
	// 长度数组满了
	if (is_full) {
		uint32_t diff = handle->m_max_capacity - handle->m_capacity;
		if (diff == 0) {
			// 队列满了, 无法扩展
			handle->m_put_sem_wait++; // 等待
			lisa_mutex_unlock(handle->m_lock);

			LISA_PLY_LOGV(TAG, "%s:%p:%d wait que sem s", handle->name, handle, handle->m_put_sem_wait);
			lisa_semaphore_take(handle->m_put_sem, LISA_OS_WAIT_FOREVER);
			LISA_PLY_LOGV(TAG, "%s:%p:%d wait que sem e", handle->name, handle, handle->m_put_sem_wait);

			// 重新获取锁
			lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);
			// handle->m_put_sem_wait--;
		} else if (diff < QUEUE_BUF_CAPACITY_UP_STEP) {
			LISA_PLY_LOGD(TAG, "%s que buf: try up queue count %d -> %d", handle->name,
					handle->m_capacity, handle->m_max_capacity);
			lisa_queue_expand(handle->m_len_que, diff, sizeof(int16_t));
			handle->m_capacity = handle->m_max_capacity;
		} else {
			LISA_PLY_LOGD(TAG, "%s que buf: try up queue count %d -> %d", handle->name,
					handle->m_capacity, handle->m_capacity + QUEUE_BUF_CAPACITY_UP_STEP);
			lisa_queue_expand(handle->m_len_que, QUEUE_BUF_CAPACITY_UP_STEP, sizeof(int16_t));
			handle->m_capacity += QUEUE_BUF_CAPACITY_UP_STEP;
		}
	}

	if (len > 0) {
		// 检查Buffer是否满了
		unsigned int cur_buf_len = ring_buffer_len(handle->m_buf);
		uint32_t nex_size = cur_buf_len + len;
		while (nex_size > handle->m_buf_size) {
			handle->m_put_buf_sem_wait++; // 等待
			// Buffer满了, 无法扩展
			lisa_mutex_unlock(handle->m_lock);
			// 等待
			LISA_PLY_LOGV(TAG, "%s:%p wait buf sem s, remain: %d, len: %d, buf: %d",
								handle->name, handle, cur_buf_len, len, handle->m_buf_size);
			lisa_semaphore_take(handle->m_put_buf_sem, LISA_OS_WAIT_FOREVER);
			LISA_PLY_LOGV(TAG, "%s:%p wait buf sem e", handle->name, handle);

			// 重新获取锁
			lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);

			cur_buf_len = ring_buffer_len(handle->m_buf);
			nex_size = cur_buf_len + len;
		}
	}

	int16_t put_len = len;
	if (len > 0) {
		put_len = ring_buffer_put(handle->m_buf, data, len);
		if (put_len != len) {
			LISA_PLY_LOGE(TAG, "%s que buf: put buffer fail, put: %d, need: %d", handle->name, put_len,
					len);
		}
	}

	int ret = lisa_queue_push(handle->m_len_que, &put_len, sizeof(int16_t), 0);
	if (ret == LISA_OK) {
		handle->m_count++;

		// 唤醒等待数据的消费者(与 queue_buf_get 持锁置位的 m_get_sem_wait 串行, 不丢唤醒)
		if (handle->m_get_sem_wait) {
			handle->m_get_sem_wait = false;
			lisa_semaphore_give(handle->m_get_sem);
		}
	} else {
		LISA_PLY_LOGE(TAG, "%s que buf: put len %d fail", handle->name, put_len);
	}
	lisa_mutex_unlock(handle->m_lock);

	// 释放Put操作锁
	lisa_mutex_unlock(handle->m_put_lock);
	return 0;
}

int queue_buf_get(queue_buffer_t *handle, int16_t *len, que_buf_get_param_t *param)
{
	if (!handle) return -1;
	lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);
	bool is_empty = (handle->m_count == 0);
	// 现在数据队列是空的
	if (is_empty) {
		// 必须在持锁时置位 m_get_sem_wait, 再释放锁, 否则丢唤醒导致消费者死锁:
		//   消费者释放锁后、置位前, 生产者抢先 put 完最后一块数据并检查
		//   m_get_sem_wait(仍为false)不 give, 消费者随后 take 永久阻塞.
		//   现象: demux complete 后无 decode complete, 流水线卡死刷 underrun.
		//   连续短提示音频繁重建队列, 高发.
		handle->m_get_sem_wait = true;
		lisa_mutex_unlock(handle->m_lock);
		// 一直等待, 直到生产者投入数据后 give 唤醒
		lisa_semaphore_take(handle->m_get_sem, LISA_OS_WAIT_FOREVER);
		handle->m_get_sem_wait = false;
		// 重新获取锁
		lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);
	}

	// 当重新拿到锁后可能队列再次为空
	is_empty = (handle->m_count == 0);
	if (is_empty) {
		lisa_mutex_unlock(handle->m_lock);
		return -2;
	}

	int ret = 0;
	lisa_err_t pop_ret = lisa_queue_pop(handle->m_len_que, len, sizeof(int16_t), 0);
	if (pop_ret == LISA_FAIL) {
		LISA_PLY_LOGE(TAG, "%s que buf: pop len fail", handle->name);
		ret = -1;
	} else {
		handle->m_count--;
		int16_t get_len = *len;
		if (get_len > 0) {
			if (param && param->user_buf_size < get_len)
			{
				param->user_buf = param->user_realloc(param->user_buf, get_len);
				param->user_buf_size = get_len;
			}
			get_len = ring_buffer_get(handle->m_buf, param->user_buf, get_len);
		}
		if (get_len != (*len)) {
			LISA_PLY_LOGW(TAG, "%s que buf: get buffer fail, read: %d, need: %d", handle->name, get_len,
					(*len));
		}
		if (handle->m_put_sem_wait) {
			LISA_PLY_LOGV(TAG, "%s:%p:%d get op, give put sem", handle->name, handle, handle->m_put_sem_wait);
			handle->m_put_sem_wait--;
			lisa_semaphore_give(handle->m_put_sem);
		}
		// 实际取出了数据
		if (get_len > 0) {
			if (handle->m_put_buf_sem_wait) {
				LISA_PLY_LOGV(TAG, "%s:%p:%d get op, give put buf sem", handle->name, handle, handle->m_put_buf_sem_wait);
				handle->m_put_buf_sem_wait--;
				lisa_semaphore_give(handle->m_put_buf_sem);
			}
		}
	}
	lisa_mutex_unlock(handle->m_lock);
	return ret;
}

int queue_buf_size(queue_buffer_t *handle)
{
	if (!handle) return 0;
	if (!handle->m_len_que) return 0;
	return handle->m_count;
}

int queue_buf_clear(queue_buffer_t *handle)
{
	if (!handle) return -1;
	if (!handle->m_len_que) return -1;

	lisa_mutex_lock(handle->m_lock, LISA_OS_WAIT_FOREVER);

	handle->m_count = 0;
	ring_buffer_clear(handle->m_buf);
	lisa_queue_clear(handle->m_len_que);
	while (handle->m_put_sem_wait) {
		handle->m_put_sem_wait--;
		LISA_PLY_LOGV(TAG, "%s:%p:%d give que sem", handle->name, handle, handle->m_put_sem_wait);
		lisa_semaphore_give(handle->m_put_sem);
	}
	while (handle->m_put_buf_sem_wait) {
		handle->m_put_buf_sem_wait--;
		LISA_PLY_LOGV(TAG, "%s:%p:%d give buf sem", handle->name, handle, handle->m_put_buf_sem_wait);
		lisa_semaphore_give(handle->m_put_buf_sem);
	}
	if (handle->m_get_sem_wait) {
		handle->m_get_sem_wait = false;
		lisa_semaphore_give(handle->m_get_sem);
	}

	lisa_mutex_unlock(handle->m_lock);
	return 0;
}

int queue_buf_is_full(queue_buffer_t *handle)
{
	bool is_que_full = (handle->m_count == handle->m_capacity);
	unsigned int cur_buf_len = ring_buffer_len(handle->m_buf);

	if (is_que_full || cur_buf_len == handle->m_buf_size) {
		return 1;
	}

	return 0;
}

int queue_buf_remain_buffer_size(queue_buffer_t *handle)
{
	if (!handle) return 0;
	return handle->m_buf_size - ring_buffer_len(handle->m_buf);
}