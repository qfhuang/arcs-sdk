#ifndef _AUDIO_PLAYER_STREAM_NETWORK_H_
#define _AUDIO_PLAYER_STREAM_NETWORK_H_

#if (ONLY_OFFLINE == 0)
#include "url.h"
#include <stdbool.h>
#include "core_http_client.h"

#define PLAYER_SSL
// 是否支持连接超时设置
#define PLAYER_SUPPORT_SET_CONNECT_TIMEOUT

typedef struct NetContext {
	int socket;
	int blocksize;
	int seekable;
	long filesize;
	long pos;
	int resp_read_len;
	TransportInterface_t *trans_info;
	HTTPResponse_t *response;
	HTTPRequestInfo_t *req_info;
	char* header_buffer;
	uint16_t port;
	bool use_ssl;
	char *headers;
	int header_len;
} NetContext;

NetContext *buildNetContext();
#endif
#endif