#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "avformat/avformat.h"
#include "lisa_demux.h"
#include "lisa_player.h"

flow_ret demux_proc_data(void *h);

#define CHECK(condition)                                                        \
	do {                                                                      \
		if (!(condition)) {                                                \
			fprintf(stderr, "%s:%d: check failed: %s\n",               \
					__FILE__, __LINE__, #condition);                \
			return 1;                                                     \
		}                                                                 \
	} while (0)

static int s_error_markers;
static int s_error_callbacks;
static int s_last_error;

uint8_t lisa_player_log_get_level(void)
{
	return 0U;
}

static int32_t fail_demux_data(URLContext *const h, data_callback cb, void *arg)
{
	(void)h;
	(void)cb;
	(void)arg;
	return PLAYER_DEMUX_ERR_READ;
}

static int record_input(void *base, const uint8_t *data, int len)
{
	(void)base;
	(void)data;
	if (len == FLOW_DEMUX_ERROR_DATA_LEN) {
		s_error_markers++;
	}
	return 0;
}

static int record_event(flow_type type, flow_evt evt, int arg1, void *arg)
{
	(void)arg;
	if (type == FLOW_DEMUX && evt == FLOW_EVT_AUDIO_ERR) {
		s_error_callbacks++;
		s_last_error = arg1;
	}
	return 0;
}

static void init_handle(lisa_demux_t *handle, const DemuxContext *context,
		bool drop_data)
{
	memset(handle, 0, sizeof(*handle));
	handle->m_demux_ctx = context;
	handle->m_drop_data = drop_data;
	handle->m_cb = record_event;
	handle->base.vt.data_func.input_data = record_input;
	s_error_markers = 0;
	s_error_callbacks = 0;
	s_last_error = 0;
}

static int test_seek_stale_read_error_is_ignored(void)
{
	const DemuxContext context = {
		.name = "test",
		.demux_data = fail_demux_data,
	};
	lisa_demux_t handle;

	init_handle(&handle, &context, true);

	CHECK(demux_proc_data(&handle) == FLOW_RET_OK);
	CHECK(s_error_markers == 0);
	CHECK(s_error_callbacks == 0);
	return 0;
}

static int test_normal_read_error_remains_fatal(void)
{
	const DemuxContext context = {
		.name = "test",
		.demux_data = fail_demux_data,
	};
	lisa_demux_t handle;

	init_handle(&handle, &context, false);

	CHECK(demux_proc_data(&handle) == FLOW_RET_ERR);
	CHECK(s_error_markers == 1);
	CHECK(s_error_callbacks == 1);
	CHECK(s_last_error == PLAYER_DEMUX_ERR_READ);
	return 0;
}

int main(void)
{
	if (test_seek_stale_read_error_is_ignored() != 0 ||
		test_normal_read_error_remains_fatal() != 0) {
		return 1;
	}
	puts("lisa_demux Seek error host tests passed");
	return 0;
}
