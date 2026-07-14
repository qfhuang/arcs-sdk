#include "ring_buffer.h"
#include <lisa_mem.h>
#include <player_log.h>

#define TAG "ring_buffer"

//初始化缓冲区
struct ring_buffer* ring_buffer_init(uint8_t *buffer, unsigned int size)
{
	struct ring_buffer *ring_buf = NULL;
	if (!buffer)
		return NULL;
	if (!ring_is_power_of_2(size)) {
		LISA_PLY_LOGE(TAG, "size must be power of 2.");
		return NULL;
	}
	ring_buf = (struct ring_buffer *)lisa_mem_alloc(sizeof(struct ring_buffer));
    if (!ring_buf) {
		LISA_PLY_LOGE(TAG, "Failed to psram_malloc memory");
		return NULL;
	}
	ring_buf->buffer = buffer;
	ring_buf->size = size;
	ring_buf->in = 0;
	ring_buf->out = 0;
	return ring_buf;
}

//释放缓冲区
void ring_buffer_free(struct ring_buffer *ring_buf)
{
    if (ring_buf) {
	    lisa_mem_free(ring_buf);
	}
}

//缓冲区的长度
unsigned int __ring_buffer_len(const struct ring_buffer *ring_buf)
{
    return (ring_buf->in - ring_buf->out);
}

//从缓冲区中取数据
static unsigned int __ring_buffer_get(struct ring_buffer *ring_buf, unsigned char * buffer, unsigned int size)
{
	if (!ring_buf || !buffer)
		return 0;
    unsigned int len = 0;
    size  = ring_min(size, ring_buf->in - ring_buf->out);
    /* first get the data from fifo->out until the end of the buffer */
    len = ring_min(size, ring_buf->size - (ring_buf->out & (ring_buf->size - 1)));
    memcpy(buffer, ring_buf->buffer + (ring_buf->out & (ring_buf->size - 1)), len);
    /* then get the rest (if any) from the beginning of the buffer */
    memcpy(buffer + len, ring_buf->buffer, size - len);
    ring_buf->out += size;
    return size;
}

//向缓冲区中存放数据
unsigned int ring_buffer_put(struct ring_buffer *ring_buf, uint8_t *buffer, unsigned int size)
{
	if (!ring_buf || !buffer)
		return 0;
    unsigned int len = 0;
	// 计算已使用空间: used_space = in - out
	// 计算可用空间: avail_space = size - used_space
	// 避免in > size时出现无符号下溢
	unsigned int used_space = ring_buf->in - ring_buf->out;
	unsigned int avail_space = ring_buf->size - used_space;
	size = ring_min(size, avail_space);
    /* first put the data starting from fifo->in to buffer end */
    len = ring_min(size, ring_buf->size - (ring_buf->in & (ring_buf->size - 1)));

    memcpy(ring_buf->buffer + (ring_buf->in & (ring_buf->size - 1)), buffer, len);
    /* then put the rest (if any) at the beginning of the buffer */
    memcpy(ring_buf->buffer, buffer + len, size - len);
    ring_buf->in += size;
    return size;
}

unsigned int ring_buffer_len(const struct ring_buffer *ring_buf)
{
    unsigned int len = __ring_buffer_len(ring_buf);
    return len;
}

unsigned int ring_buffer_get(struct ring_buffer *ring_buf, unsigned char *buffer, unsigned int size)
{
    unsigned int ret = __ring_buffer_get(ring_buf, buffer, size);
    //buffer中没有数据
    if (ring_buf->in == ring_buf->out)
      ring_buf->in = ring_buf->out = 0;
    return ret;
}

void ring_buffer_clear(struct ring_buffer *ring_buf)
{
    if (!ring_buf) return;

    ring_buf->in = 0;
    ring_buf->out = 0;
}
