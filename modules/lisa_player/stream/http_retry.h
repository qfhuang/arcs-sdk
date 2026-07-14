#if (ONLY_OFFLINE == 0)
#ifndef _AUDIO_PLAYER_HTTP_RETRY_H_
#define _AUDIO_PLAYER_HTTP_RETRY_H_

#include "url.h"
#include "http.h"

typedef struct HttpContext {
	NetContext *context;
	char *url;
	int end_retry;
} HttpContext;

HttpContext *buildHttpContext();

#endif
#endif
