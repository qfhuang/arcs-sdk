#if (ONLY_OFFLINE == 0)
#include "http_retry.h"
#include "lisa_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "player_log.h"

#define TAG "http_retry"

extern const URLProtocol ff_http_protocol;

static int http_read_retry(URLContext *h, unsigned char *buf, int size)
{
	HttpContext *c = h->priv_data;
	if (!c) return -1;
	URLContext url_context;
	url_context.priv_data = c->context;
	long current_pos = ff_http_protocol.url_get_file_pos(&url_context);
	int result = ff_http_protocol.url_read(&url_context, buf, size);
	if (c->end_retry) return result;
	int seekable = ff_http_protocol.url_seekable(&url_context);
	long file_size = ff_http_protocol.url_get_file_size(&url_context);
	if (result < 0) {
		if (seekable && file_size > 0) {
			LISA_PLY_LOGW(TAG, "read_failed and retry");
			goto READ_RETRY;
		}
	} else if (result != size) {
		long pos = ff_http_protocol.url_get_file_pos(&url_context);
		if (seekable && file_size > 0 && pos != file_size) {
			LISA_PLY_LOGW(TAG, "read eof but not end");
			goto READ_RETRY;
		}
	}
	return result;

READ_RETRY:
	result = ff_http_protocol.url_open_retry(&url_context, current_pos);
	if (0 == result) {
		return ff_http_protocol.url_read(&url_context, buf, size);
	} else {
		return -1;
	}
	return result;
}

static int http_retry_open(URLContext *h, const char *url, int flags)
{
	HttpContext *c = h->priv_data;
	c->context = buildNetContext();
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
	c->end_retry = 1;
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
