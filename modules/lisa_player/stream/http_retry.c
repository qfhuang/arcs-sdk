#if (ONLY_OFFLINE == 0)
#include "http_retry.h"
#include "http_recv_control.h"
#include "lisa_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lisa_thread.h"
#include "player_log.h"

#define TAG "http_retry"

#ifndef HTTP_RETRY_REOPEN_MAX_COUNT
#define HTTP_RETRY_REOPEN_MAX_COUNT 30
#endif

#ifndef HTTP_RETRY_REOPEN_INTERVAL_MS
#define HTTP_RETRY_REOPEN_INTERVAL_MS 500
#endif

extern const URLProtocol ff_http_protocol;

static int http_retry_need_reopen(URLContext *url_context, int result, int size, long file_size)
{
	if (result < 0) {
		return 1;
	}

	if (result != size && file_size > 0) {
		long pos = ff_http_protocol.url_get_file_pos(url_context);
		return pos != file_size;
	}

	return 0;
}

static int http_read_retry(URLContext *h, unsigned char *buf, int size)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	long current_pos = ff_http_protocol.url_get_file_pos(&url_context);
	int result = ff_http_protocol.url_read(&url_context, buf, size);
	if (http_recv_is_cancelled(&c->end_retry)) return result;
	int seekable = ff_http_protocol.url_seekable(&url_context);
	long file_size = ff_http_protocol.url_get_file_size(&url_context);
	if (http_retry_need_reopen(&url_context, result, size, file_size)) {
		if (seekable && file_size > 0) {
			LISA_PLY_LOGW(TAG, "read failed, reopen retry from pos %ld", current_pos);
			goto READ_RETRY;
		}
	}
	return result;

READ_RETRY:
	for (int retry_count = 1; retry_count <= HTTP_RETRY_REOPEN_MAX_COUNT; retry_count++) {
		if (http_recv_is_cancelled(&c->end_retry)) {
			return result;
		}

		result = ff_http_protocol.url_open_retry(&url_context, current_pos);
		if (result == 0) {
			result = ff_http_protocol.url_read(&url_context, buf, size);
			if (!http_retry_need_reopen(&url_context, result, size, file_size)) {
				if (retry_count > 1) {
					LISA_PLY_LOGI(TAG, "reopen retry recovered at %d/%d",
						      retry_count, HTTP_RETRY_REOPEN_MAX_COUNT);
				}
				return result;
			}
		}

		LISA_PLY_LOGW(TAG, "reopen retry failed %d/%d, result=%d, pos=%ld",
			      retry_count, HTTP_RETRY_REOPEN_MAX_COUNT, result, current_pos);

		if (retry_count < HTTP_RETRY_REOPEN_MAX_COUNT &&
			!http_recv_is_cancelled(&c->end_retry)) {
			lisa_thread_mdelay(HTTP_RETRY_REOPEN_INTERVAL_MS);
		}
	}

	LISA_PLY_LOGE(TAG, "reopen retry exceeded %d times, report read error",
		      HTTP_RETRY_REOPEN_MAX_COUNT);
	return -1;
}

static int http_retry_open(URLContext *h, const char *url, int flags)
{
	HttpContext *c = h->priv_data;
	http_recv_clear_cancel(&c->end_retry);
	c->context = buildNetContext();
	if (c->context && h->http_read_retry_count > 0) {
		c->context->read_retry_count = h->http_read_retry_count;
	}
	URLContext url_context;
	url_context.priv_data = c->context;
	url_context.param = h->param;
	url_context.param_len = h->param_len;
	char* url_str = lisa_mem_alloc(strlen(url) + 1);
	strcpy(url_str, url);
	c->url = url_str;
	return ff_http_protocol.url_open(&url_context, c->url, 0);
}

static int http_retry_close(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	ff_http_protocol.url_close(&url_context);
	if (c && c->context) lisa_mem_free(c->context);
	c->context = NULL;
	if (c->url) lisa_mem_free(c->url);
	c->url = NULL;
	return 0;
}

static int64_t http_retry_seek(URLContext *h, int64_t pos, int whence)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	http_recv_clear_cancel(&c->end_retry);
	URLContext url_context;
	url_context.priv_data = c->context;
	return ff_http_protocol.url_seek(&url_context, pos, whence);
}

static int http_retry_pre_close(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	http_recv_request_cancel(&c->end_retry);
	return ff_http_protocol.url_pre_close(&url_context);
}

static int http_retry_get_handle(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	return ff_http_protocol.url_get_file_handle(&url_context);
}

static long http_retry_get_size(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	return ff_http_protocol.url_get_file_size(&url_context);
}

static long http_retry_get_pos(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	return ff_http_protocol.url_get_file_pos(&url_context);
}

static int http_retry_seekable(URLContext *h)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	return ff_http_protocol.url_seekable(&url_context);
}

const URLProtocol ff_http_retry_protocol = {
		.name = "http_retry",
		.url_open = http_retry_open,
		.url_read = http_read_retry,
		.url_seek = http_retry_seek,
		.url_close = http_retry_close,
		.url_pre_close = http_retry_pre_close,
		.url_open_retry = NULL,
		.url_read_pause = NULL,
		.url_get_file_handle = http_retry_get_handle,
		.url_get_file_size = http_retry_get_size,
		.url_get_file_pos = http_retry_get_pos,
		.url_seekable = http_retry_seekable,
		.priv_data_size = sizeof(HttpContext),
		.hook.put = NULL,
		.hook.stop = NULL,
};

HttpContext *buildHttpContext()
{
	HttpContext *net_cxt = (HttpContext *)lisa_mem_calloc(1, sizeof(HttpContext));
	return net_cxt;
}

#endif
