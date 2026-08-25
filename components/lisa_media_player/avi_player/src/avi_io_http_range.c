/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "avi_io.h"

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_mutex.h>
#include <lisa_semaphore.h>
#include <lisa_thread.h>
#include <lisa_time.h>
#include <lisa_typedef.h>

#include "HTTPCUsr_api.h"

#ifndef LOG_TAG
#define LOG_TAG "avi_http"
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_CACHE_SIZE
#define CONFIG_AVI_PLAYER_HTTP_CACHE_SIZE HTTP_CLIENT_BUFFER_SIZE
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_READ_SIZE
#define CONFIG_AVI_PLAYER_HTTP_READ_SIZE 8192
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_SEEK_REOPEN_THRESHOLD
#define CONFIG_AVI_PLAYER_HTTP_SEEK_REOPEN_THRESHOLD (512 * 1024)
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_START_BUFFER_SIZE
#define CONFIG_AVI_PLAYER_HTTP_START_BUFFER_SIZE 98304
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_STACK_SIZE
#define CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_STACK_SIZE 8192
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_PRIORITY
#define CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_PRIORITY 7
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S
#define CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S 3
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRIES
#define CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRIES 3
#endif

#ifndef CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRY_DELAY_MS
#define CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRY_DELAY_MS 200
#endif

#define HTTP_REFILL_BACKOFF_MAX_MS 5000U
#define HTTP_PREFETCH_WAIT_MS 100U
#define HTTP_PREFETCH_CLOSE_WAIT_MS 12000U
#define HTTP_STARTUP_REWIND_SIZE (64U * 1024U)

typedef enum {
    HTTP_PREFETCH_CLOSE_RUNNING = 0,
    HTTP_PREFETCH_CLOSE_DETACHED,
    HTTP_PREFETCH_CLOSE_EXITED,
} http_prefetch_close_state_t;

typedef struct {
    HTTPParameters params;
    char url[HTTP_CLIENT_MAX_URL_LENGTH];
    char hdr_buf[192];
    int opened;
    int64_t base; /* 请求的 range 起始偏移 */
    int eof;
    int64_t eof_pos;

    /* Producer/consumer ring. HTTPC_read is owned by the prefetch thread. */
    uint8_t *cache;
    uint32_t cache_cap;
    uint32_t cache_len;
    uint32_t cache_read;
    uint32_t cache_write;
    uint8_t *read_buf;
    uint8_t *rewind_cache;
    uint32_t rewind_cap;
    uint32_t rewind_len;
    uint32_t rewind_off;
    bool rewind_active;
    bool rewind_alloc_attempted;
    lisa_mutex_t *cache_lock;
    lisa_semaphore_t *data_sem;
    lisa_semaphore_t *space_sem;
    lisa_thread_t *prefetch_thread;
    volatile bool prefetch_stop;
    volatile http_prefetch_close_state_t prefetch_close_state;
    bool prefetch_started;
    bool prefetch_buffering;
    bool prefetch_rebuffering;
    bool prefetch_eof;
    int prefetch_error;
    int64_t producer_pos;
    bool seek_pending;
    int64_t seek_target;
    uint32_t seek_generation;
    avi_io_identity_t identity;
    avi_io_identity_t expected_identity;
    bool expected_identity_valid;
} avi_http_range_ctx_t;

/* The HTTP client header callback has no user-data argument. Limit this
 * backend to one live context so concurrent Range sessions cannot swap the
 * callback's header buffer. */
static avi_http_range_ctx_t *s_http_owner;

#if defined(CONFIG_AVI_PLAYER_HTTP_PREFETCH)
static void http_prefetch_resources_free(avi_http_range_ctx_t *ctx);
#endif

static void *http_range_get_header(void)
{
    avi_http_range_ctx_t *owner =
        __atomic_load_n(&s_http_owner, __ATOMIC_ACQUIRE);

    if (!owner) {
        return NULL;
    }
    return owner->hdr_buf;
}

static bool http_owner_acquire(avi_http_range_ctx_t *ctx)
{
    avi_http_range_ctx_t *expected = NULL;

    return __atomic_compare_exchange_n(&s_http_owner, &expected, ctx, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void http_owner_release(avi_http_range_ctx_t *ctx)
{
    avi_http_range_ctx_t *expected = ctx;

    (void)__atomic_compare_exchange_n(&s_http_owner, &expected, NULL, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static bool http_identity_equal(const avi_io_identity_t *left,
                                const avi_io_identity_t *right)
{
    if (!left || !right || left->kind == AVI_IO_IDENTITY_NONE ||
        left->kind != right->kind) {
        return false;
    }

    if (left->kind == AVI_IO_IDENTITY_HTTP_ETAG) {
        return strcmp(left->token, right->token) == 0;
    }
    if (left->kind == AVI_IO_IDENTITY_HTTP_LAST_MODIFIED) {
        return strcmp(left->token, right->token) == 0 &&
               (left->size == 0U || right->size == 0U ||
                left->size == right->size);
    }
    return left->fingerprint == right->fingerprint;
}

static bool http_get_response_header(avi_http_range_ctx_t *ctx,
                                     const char *name,
                                     char *value,
                                     size_t value_size)
{
    char line[128];
    UINT32 line_length = sizeof(line);
    if (!ctx || !name || !value || value_size == 0U ||
        HTTPClientFindFirstHeader(ctx->params.pHTTP, (CHAR *)name,
                                  line, &line_length) != HTTP_CLIENT_SUCCESS) {
        return false;
    }

    /* FindFirstHeader only initializes the case-insensitive search. The
     * matching header line is returned by the first GetNextHeader call. */
    bool found = false;
    if (HTTPClientGetNextHeader(ctx->params.pHTTP, line, &line_length) ==
        HTTP_CLIENT_SUCCESS) {
        char *colon = strchr(line, ':');
        if (colon) {
            char *start = colon + 1;
            while (*start == ' ' || *start == '\t') {
                start++;
            }
            char *end = line + strlen(line);
            while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
                end--;
            }
            size_t length = (size_t)(end - start);
            if (length > 0U && length < value_size) {
                memcpy(value, start, length);
                value[length] = '\0';
                found = true;
            }
        }
    }
    (void)HTTPClientFindCloseHeader(ctx->params.pHTTP);
    return found;
}

static bool http_parse_content_range_total(const char *value,
                                           uint64_t *total)
{
    if (!value || !total) {
        return false;
    }

    const char *slash = strrchr(value, '/');
    if (!slash || slash[1] == '\0' || slash[1] == '*') {
        return false;
    }

    uint64_t parsed = 0U;
    for (const char *p = slash + 1; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        uint64_t digit = (uint64_t)(*p - '0');
        if (parsed > (UINT64_MAX - digit) / 10U) {
            return false;
        }
        parsed = parsed * 10U + digit;
    }
    *total = parsed;
    return true;
}

static void http_update_identity(avi_http_range_ctx_t *ctx,
                                 const HTTP_CLIENT *http_client,
                                 int64_t offset)
{
    avi_io_identity_t identity;
    memset(&identity, 0, sizeof(identity));

    uint64_t total_size = 0U;
    if (offset == 0 && http_client->TotalResponseBodyLength > 0U) {
        total_size = http_client->TotalResponseBodyLength;
    }

    char content_range[128];
    if (http_get_response_header(ctx, "content-range", content_range,
                                 sizeof(content_range))) {
        (void)http_parse_content_range_total(content_range, &total_size);
    }

    char token[AVI_IO_IDENTITY_TOKEN_MAX];
    bool has_validator = false;
    if (http_get_response_header(ctx, "etag", token, sizeof(token))) {
        identity.kind = AVI_IO_IDENTITY_HTTP_ETAG;
        identity.size = total_size;
        strncpy(identity.token, token, sizeof(identity.token) - 1U);
        has_validator = true;
    } else if (http_get_response_header(ctx, "last-modified", token,
                                        sizeof(token))) {
        identity.kind = AVI_IO_IDENTITY_HTTP_LAST_MODIFIED;
        identity.size = total_size;
        strncpy(identity.token, token, sizeof(identity.token) - 1U);
        has_validator = true;
    }

    if (ctx->cache_lock) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        if (!has_validator && ctx->identity.kind != AVI_IO_IDENTITY_NONE &&
            (total_size == 0U || ctx->identity.size == 0U ||
             total_size == ctx->identity.size)) {
            /* Some servers emit validators only on the initial response and
             * omit them from later 206 responses. Keep the confirmed
             * identity for those responses; a changed known total size still
             * invalidates it. */
            identity = ctx->identity;
            has_validator = true;
        }
        ctx->identity = identity;
        if (!ctx->expected_identity_valid && has_validator) {
            ctx->expected_identity = identity;
            ctx->expected_identity_valid = true;
        }
        lisa_mutex_unlock(ctx->cache_lock);
    } else {
        if (!has_validator && ctx->identity.kind != AVI_IO_IDENTITY_NONE &&
            (total_size == 0U || ctx->identity.size == 0U ||
             total_size == ctx->identity.size)) {
            identity = ctx->identity;
            has_validator = true;
        }
        ctx->identity = identity;
        if (!ctx->expected_identity_valid && has_validator) {
            ctx->expected_identity = identity;
            ctx->expected_identity_valid = true;
        }
    }
}

static int http_open_at_with_retries(avi_http_range_ctx_t *ctx,
                                     int64_t offset,
                                     int max_attempts,
                                     uint32_t timeout_s)
{
    if (!ctx) {
        return -EINVAL;
    }

    if (ctx->opened) {
        (void)HTTPC_close(&ctx->params);
        ctx->opened = 0;
    }

    if (ctx->eof && offset >= ctx->eof_pos) {
        return 0;
    }
    ctx->eof = 0;

    /* 构造本次请求的自定义 header */
    ctx->hdr_buf[0] = '\0';
    if (offset > 0) {
        /* 禁用 gzip/deflate，确保拿到原始字节流。 */
        (void)snprintf(ctx->hdr_buf,
                       sizeof(ctx->hdr_buf),
                       "Range:bytes=%lld-&Accept-Encoding:identity",
                       (long long)offset);
    } else {
        (void)snprintf(ctx->hdr_buf, sizeof(ctx->hdr_buf),
                       "Accept-Encoding:identity");
    }

    int ret = -EIO;
    const int retries = (max_attempts > 0) ? max_attempts : 1;
    for (int attempt = 1; attempt <= retries; attempt++) {
        bool session_opened = false;
        memset(&ctx->params, 0, sizeof(ctx->params));
        strncpy(ctx->params.Uri, ctx->url, sizeof(ctx->params.Uri) - 1);
        ctx->params.Uri[sizeof(ctx->params.Uri) - 1] = '\0';
        ctx->params.HttpVerb = VerbGet;
        ctx->params.Verbose = 0;
        ctx->params.AuthType = AuthSchemaNone;
        ctx->params.Flags = 0;
        ctx->params.pData = NULL;
        ctx->params.pLength = 0;
        ctx->params.nTimeout = timeout_s > 0U ? timeout_s : 1U;

        ret = HTTPC_open(&ctx->params);
        if (ret == 0) {
            session_opened = true;
            ret = HTTPC_request(&ctx->params, http_range_get_header);
        }
        if (ret == 0) {
            break;
        }

        LISA_LOGW(LOG_TAG,
                  "HTTP request retry: attempt=%d/%d ret=%d pos=%lld",
                  attempt, retries, ret, (long long)offset);
        if (session_opened) {
            (void)HTTPC_close(&ctx->params);
        }
        if (attempt < retries) {
            lisa_thread_mdelay((uint32_t)CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRY_DELAY_MS *
                               (uint32_t)attempt);
        }
    }
    if (ret != 0) {
        LISA_LOGE(LOG_TAG,
                  "HTTPC_request failed ret=%d url_len=%u offset=%lld",
                  ret, (unsigned int)strlen(ctx->url), (long long)offset);
        ctx->opened = 0;
        return -EIO;
    }

    HTTP_CLIENT httpClient;
    memset(&httpClient, 0, sizeof(httpClient));
    (void)HTTPC_get_request_info(&ctx->params, &httpClient);

#if 0
    LISA_LOGI(LOG_TAG,
              "HTTP status=%lu pos=%lld total_len=%lu rx=%lu state=0x%lx url=%s",
              (unsigned long)httpClient.HTTPStatusCode,
              (long long)offset,
              (unsigned long)httpClient.TotalResponseBodyLength,
              (unsigned long)httpClient.ResponseBodyLengthReceived,
              (unsigned long)httpClient.HttpState,
              ctx->params.Uri);
#endif

    /*
     * 最小检查：
     * - offset==0：接受 200 或 206
     * - offset>0：必须是 206；若返回 200 通常表示服务端忽略 Range（则不支持 seek）。
     */
    if (offset == 0) {
        if (httpClient.HTTPStatusCode != HTTP_STATUS_OK && httpClient.HTTPStatusCode != 206) {
            LISA_LOGE(LOG_TAG, "unexpected status=%lu (need 200/206)", (unsigned long)httpClient.HTTPStatusCode);
            (void)HTTPC_close(&ctx->params);
            ctx->opened = 0;
            /* Service/network failures are recoverable. Keep the Range
             * producer alive for 408/425/429 and all 5xx responses; only a
             * real protocol/content mismatch should wake the decoder with a
             * terminal error. */
            if (httpClient.HTTPStatusCode == 408U ||
                httpClient.HTTPStatusCode == 425U ||
                httpClient.HTTPStatusCode == 429U ||
                (httpClient.HTTPStatusCode >= 500U &&
                 httpClient.HTTPStatusCode < 600U)) {
                return -EIO;
            }
            return -ENOTSUP;
        }
    } else {
        if (httpClient.HTTPStatusCode == 416) {
            ctx->eof = 1;
            ctx->eof_pos = offset;
            (void)HTTPC_close(&ctx->params);
            ctx->opened = 0;
            return 0;
        }
        if (httpClient.HTTPStatusCode != 206) {
            LISA_LOGE(LOG_TAG, "HTTP Range not supported? status=%lu", (unsigned long)httpClient.HTTPStatusCode);
            (void)HTTPC_close(&ctx->params);
            ctx->opened = 0;
            if (httpClient.HTTPStatusCode == 408U ||
                httpClient.HTTPStatusCode == 425U ||
                httpClient.HTTPStatusCode == 429U ||
                (httpClient.HTTPStatusCode >= 500U &&
                 httpClient.HTTPStatusCode < 600U)) {
                return -EIO;
            }
            return -ENOTSUP;
        }
    }

    http_update_identity(ctx, &httpClient, offset);
    avi_io_identity_t observed_identity;
    avi_io_identity_t expected_identity;
    bool expected_identity_valid = false;
    if (ctx->cache_lock) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        observed_identity = ctx->identity;
        expected_identity = ctx->expected_identity;
        expected_identity_valid = ctx->expected_identity_valid;
        lisa_mutex_unlock(ctx->cache_lock);
    } else {
        observed_identity = ctx->identity;
        expected_identity = ctx->expected_identity;
        expected_identity_valid = ctx->expected_identity_valid;
    }
    if (expected_identity_valid &&
        !http_identity_equal(&expected_identity, &observed_identity)) {
        (void)HTTPC_close(&ctx->params);
        ctx->opened = 0;
        return -ESTALE;
    }

    ctx->opened = 1;
    ctx->base = offset;
    /* A short retry timeout only bounds the reconnect request.  Normal body
     * reads keep the configured timeout once the Range session is healthy. */
    ctx->params.nTimeout = CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S;
    return 0;
}

static int http_open_at(avi_http_range_ctx_t *ctx, int64_t offset)
{
    return http_open_at_with_retries(ctx, offset,
                                     CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRIES,
                                     CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S);
}

static bool http_io_cancelled(const avi_io_t *io)
{
    return io != NULL && io->cancel_flag != NULL && *io->cancel_flag;
}

static void http_cache_reset_locked(avi_http_range_ctx_t *ctx)
{
    ctx->cache_len = 0U;
    ctx->cache_read = 0U;
    ctx->cache_write = 0U;
}

static uint32_t http_cache_write_locked(avi_http_range_ctx_t *ctx,
                                        const uint8_t *data,
                                        uint32_t len)
{
    uint32_t free_bytes = ctx->cache_cap - ctx->cache_len;
    uint32_t write_len = (len < free_bytes) ? len : free_bytes;
    uint32_t first = write_len;
    uint32_t until_wrap = ctx->cache_cap - ctx->cache_write;
    if (first > until_wrap) {
        first = until_wrap;
    }
    memcpy(&ctx->cache[ctx->cache_write], data, first);
    if (write_len > first) {
        memcpy(ctx->cache, &data[first], write_len - first);
    }
    ctx->cache_write = (ctx->cache_write + write_len) % ctx->cache_cap;
    ctx->cache_len += write_len;
    return write_len;
}

static uint32_t http_cache_read_locked(avi_http_range_ctx_t *ctx,
                                       uint8_t *data,
                                       uint32_t len)
{
    uint32_t read_len = (len < ctx->cache_len) ? len : ctx->cache_len;
    uint32_t first = read_len;
    uint32_t until_wrap = ctx->cache_cap - ctx->cache_read;
    if (first > until_wrap) {
        first = until_wrap;
    }
    if (data) {
        memcpy(data, &ctx->cache[ctx->cache_read], first);
        if (read_len > first) {
            memcpy(&data[first], ctx->cache, read_len - first);
        }
    }
    ctx->cache_read = (ctx->cache_read + read_len) % ctx->cache_cap;
    ctx->cache_len -= read_len;
    return read_len;
}

static void http_rewind_reset(avi_http_range_ctx_t *ctx)
{
    ctx->rewind_len = 0U;
    ctx->rewind_off = 0U;
    ctx->rewind_active = false;
}

static void http_rewind_store(avi_http_range_ctx_t *ctx, int64_t pos,
                              const uint8_t *data, uint32_t len)
{
    if (!ctx->rewind_cache || !data || len == 0U || pos < 0 ||
        (uint64_t)pos != ctx->rewind_len || ctx->rewind_len >= ctx->rewind_cap) {
        return;
    }

    uint32_t available = ctx->rewind_cap - ctx->rewind_len;
    uint32_t copy_len = (len < available) ? len : available;
    memcpy(&ctx->rewind_cache[ctx->rewind_len], data, copy_len);
    ctx->rewind_len += copy_len;
}

static bool http_rewind_seek(avi_http_range_ctx_t *ctx, int64_t current,
                             int64_t target)
{
    if (!ctx->rewind_cache || ctx->rewind_active || target < 0 ||
        current != (int64_t)ctx->rewind_len || target >= current) {
        return false;
    }

    ctx->rewind_off = (uint32_t)target;
    ctx->rewind_active = true;
    return true;
}

static void http_rewind_alloc(avi_http_range_ctx_t *ctx, int64_t pos)
{
    if (!ctx || pos != 0 || ctx->rewind_cache || ctx->rewind_alloc_attempted) {
        return;
    }

    ctx->rewind_alloc_attempted = true;
    ctx->rewind_cache = (uint8_t *)lisa_mem_alloc(HTTP_STARTUP_REWIND_SIZE);
    if (ctx->rewind_cache) {
        ctx->rewind_cap = HTTP_STARTUP_REWIND_SIZE;
        http_rewind_reset(ctx);
    } else {
        LISA_LOGW(LOG_TAG,
                  "HTTP startup rewind cache unavailable; backward seek will reopen Range");
    }
}

static void http_rewind_free(avi_http_range_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }

    if (ctx->rewind_cache) {
        lisa_mem_free(ctx->rewind_cache);
        ctx->rewind_cache = NULL;
    }
    ctx->rewind_cap = 0U;
    ctx->rewind_alloc_attempted = false;
    http_rewind_reset(ctx);
}

#if defined(CONFIG_AVI_PLAYER_HTTP_PREFETCH)

static uint32_t http_start_buffer_size(const avi_http_range_ctx_t *ctx)
{
    uint32_t size = CONFIG_AVI_PLAYER_HTTP_START_BUFFER_SIZE;
    if (size > ctx->cache_cap) {
        size = ctx->cache_cap;
    }
    if (size < CONFIG_AVI_PLAYER_HTTP_READ_SIZE) {
        size = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
    }
    return size;
}

static uint32_t http_buffer_target_size(const avi_http_range_ctx_t *ctx)
{
    if (ctx->prefetch_rebuffering) {
        uint32_t size = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
        return size < ctx->cache_cap ? size : ctx->cache_cap;
    }

    return http_start_buffer_size(ctx);
}

static void http_prefetch_signal(lisa_semaphore_t *sem)
{
    if (sem) {
        (void)lisa_semaphore_give(sem);
    }
}

static void http_prefetch_set_error(avi_http_range_ctx_t *ctx,
                                    uint32_t generation,
                                    int error)
{
    lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
    if (generation == ctx->seek_generation && !ctx->seek_pending) {
        ctx->prefetch_error = error;
    }
    lisa_mutex_unlock(ctx->cache_lock);
    http_prefetch_signal(ctx->data_sem);
}

static uint32_t http_prefetch_backoff_ms(uint32_t failure_count)
{
    uint32_t base = (uint32_t)CONFIG_AVI_PLAYER_HTTP_CONNECT_RETRY_DELAY_MS;
    if (base == 0U) {
        base = 1U;
    }

    uint64_t delay = (uint64_t)base * (failure_count == 0U ? 1U : failure_count);
    if (delay > HTTP_REFILL_BACKOFF_MAX_MS) {
        delay = HTTP_REFILL_BACKOFF_MAX_MS;
    }
    return (uint32_t)delay;
}

static void http_prefetch_record_failure(uint32_t *failure_count,
                                         int64_t pos,
                                         const char *stage)
{
    if (*failure_count < UINT32_MAX) {
        (*failure_count)++;
    }
    uint32_t delay_ms = http_prefetch_backoff_ms(*failure_count);
    LISA_LOGW(LOG_TAG,
              "HTTP prefetch retrying: stage=%s attempt=%u delay=%ums pos=%lld",
              stage,
              (unsigned)*failure_count,
              (unsigned)delay_ms,
              (long long)pos);
    lisa_thread_mdelay(delay_ms);
}

static void http_prefetch_thread_entry(void *arg)
{
    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)arg;
    uint32_t failure_count = 0U;

    while (1) {
        bool stop = false;
        bool do_seek = false;
        int64_t pos = 0;
        uint32_t generation = 0U;
        uint32_t free_bytes = 0U;

        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        stop = ctx->prefetch_stop;
        if (!stop && ctx->seek_pending) {
            do_seek = true;
            pos = ctx->seek_target;
            generation = ctx->seek_generation;
            ctx->seek_pending = false;
            ctx->producer_pos = pos;
            ctx->prefetch_eof = false;
            ctx->prefetch_error = 0;
        } else if (!stop) {
            pos = ctx->producer_pos;
            generation = ctx->seek_generation;
            free_bytes = ctx->cache_cap - ctx->cache_len;
        }
        lisa_mutex_unlock(ctx->cache_lock);

        if (stop) {
            break;
        }

        if (do_seek) {
            if (ctx->opened) {
                (void)HTTPC_close(&ctx->params);
                ctx->opened = 0;
            }
            ctx->eof = 0;
            /* Opening is handled by the recovery path below. This
             * keeps startup and Range seeks on the same producer position while
             * transient TLS/request errors recover. */
            failure_count = 0U;
            http_prefetch_signal(ctx->data_sem);
            continue;
        }

        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        bool paused = ctx->prefetch_eof || ctx->prefetch_error != 0;
        lisa_mutex_unlock(ctx->cache_lock);
        if (paused) {
            (void)lisa_semaphore_take(ctx->space_sem, HTTP_PREFETCH_WAIT_MS);
            continue;
        }

        if (free_bytes < CONFIG_AVI_PLAYER_HTTP_READ_SIZE) {
            (void)lisa_semaphore_take(ctx->space_sem, HTTP_PREFETCH_WAIT_MS);
            continue;
        }

        if (!ctx->opened) {
            uint64_t range_open_start_ms = lisa_os_get_tick_ms();
            int ret = http_open_at_with_retries(
                ctx, pos, 1, CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            LISA_LOGI(LOG_TAG,
                      "AVI_SEEK_PROFILE stage=http_range_open pos=%lld ret=%d elapsed=%llums generation=%u",
                      (long long)pos, ret,
                      (unsigned long long)(lisa_os_get_tick_ms() - range_open_start_ms),
                      (unsigned)generation);
#endif
            if (ret != 0) {
                if (ret == -ESTALE || ret == -ENOTSUP) {
                    http_prefetch_set_error(ctx, generation, ret);
                    continue;
                }
                http_prefetch_record_failure(&failure_count, pos, "open");
                continue;
            }
            if (ctx->eof) {
                lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
                if (generation == ctx->seek_generation && !ctx->seek_pending) {
                    ctx->prefetch_eof = true;
                }
                lisa_mutex_unlock(ctx->cache_lock);
                http_prefetch_signal(ctx->data_sem);
                continue;
            }
        }

        UINT32 req = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
        if (req > free_bytes) {
            req = free_bytes;
        }

        UINT32 recvd = 0U;
        int ret = HTTPC_read(&ctx->params, ctx->read_buf, req, &recvd);
        bool read_eof = ret == HTTP_CLIENT_EOS;

        /* HTTPClientReadData leaves nBytesReceived at the requested size when
         * the TLS/socket receive fails.  Only SUCCESS and EOS carry a valid
         * byte count; accepting the stale value corrupts the AVI byte stream. */
        if (ret != HTTP_CLIENT_SUCCESS && !read_eof) {
            recvd = 0U;
        }

        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        bool stale = ctx->prefetch_stop ||
                     generation != ctx->seek_generation || ctx->seek_pending;
        uint32_t stored = 0U;
        if (!stale && recvd > 0U) {
            stored = http_cache_write_locked(ctx, ctx->read_buf, recvd);
            ctx->producer_pos += (int64_t)stored;
        }
        if (!stale && (read_eof ||
                       (ret == HTTP_CLIENT_SUCCESS && recvd == 0U))) {
            ctx->prefetch_eof = true;
            ctx->eof = 1;
            ctx->eof_pos = ctx->producer_pos;
        }
        lisa_mutex_unlock(ctx->cache_lock);

        if (stored > 0U) {
            http_prefetch_signal(ctx->data_sem);
        }

        if (stale || ret != HTTP_CLIENT_SUCCESS ||
            (ret == HTTP_CLIENT_SUCCESS && recvd == 0U)) {
            if (ctx->opened) {
                (void)HTTPC_close(&ctx->params);
                ctx->opened = 0;
            }
        }

        if (stale) {
            failure_count = 0U;
            continue;
        }
        if (read_eof) {
            if (failure_count > 0U) {
                LISA_LOGI(LOG_TAG,
                          "HTTP prefetch recovered: attempts=%u pos=%lld",
                          (unsigned)failure_count,
                          (long long)pos);
            }
            failure_count = 0U;
            continue;
        }
        if (ret == HTTP_CLIENT_SUCCESS && recvd > 0U) {
            if (failure_count > 0U) {
                LISA_LOGI(LOG_TAG,
                          "HTTP prefetch recovered: attempts=%u pos=%lld",
                          (unsigned)failure_count,
                          (long long)pos);
            }
            failure_count = 0U;
            continue;
        }
        if (ret != HTTP_CLIENT_SUCCESS) {
            LISA_LOGW(LOG_TAG,
                      "HTTPC_read retry: attempt=%u ret=%d recvd=%lu req=%lu pos=%lld",
                      (unsigned)(failure_count < UINT32_MAX
                                     ? failure_count + 1U
                                     : UINT32_MAX),
                      ret,
                      (unsigned long)recvd,
                      (unsigned long)req,
                      (long long)pos);
            http_prefetch_record_failure(&failure_count, pos, "read");
        }
    }

    if (ctx->opened) {
        (void)HTTPC_close(&ctx->params);
        ctx->opened = 0;
    }
    http_prefetch_signal(ctx->data_sem);
    http_prefetch_signal(ctx->space_sem);
    /* This exchange is the final shared-context access on the normal exit
     * path. A timed-out close transfers cleanup ownership to this worker. */
    http_prefetch_close_state_t close_state = __atomic_exchange_n(
        &ctx->prefetch_close_state, HTTP_PREFETCH_CLOSE_EXITED,
        __ATOMIC_ACQ_REL);
    if (close_state == HTTP_PREFETCH_CLOSE_DETACHED) {
        http_owner_release(ctx);
        http_prefetch_resources_free(ctx);
        lisa_mem_free(ctx);
    }
}

static void http_prefetch_resources_free(avi_http_range_ctx_t *ctx)
{
    if (ctx->data_sem) {
        lisa_semaphore_delete(ctx->data_sem);
        ctx->data_sem = NULL;
    }
    if (ctx->space_sem) {
        lisa_semaphore_delete(ctx->space_sem);
        ctx->space_sem = NULL;
    }
    if (ctx->cache_lock) {
        lisa_mutex_delete(ctx->cache_lock);
        ctx->cache_lock = NULL;
    }
    if (ctx->read_buf) {
        lisa_mem_free(ctx->read_buf);
        ctx->read_buf = NULL;
    }
    http_rewind_free(ctx);
    if (ctx->cache) {
        lisa_mem_free(ctx->cache);
        ctx->cache = NULL;
    }
}

static int http_prefetch_start(avi_http_range_ctx_t *ctx, int64_t pos)
{
    if (ctx->prefetch_started) {
        return 0;
    }

    ctx->cache_cap = CONFIG_AVI_PLAYER_HTTP_CACHE_SIZE;
    if (ctx->cache_cap < CONFIG_AVI_PLAYER_HTTP_READ_SIZE) {
        ctx->cache_cap = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
    }
    ctx->cache = (uint8_t *)lisa_mem_alloc(ctx->cache_cap);
    ctx->read_buf = (uint8_t *)lisa_mem_alloc(CONFIG_AVI_PLAYER_HTTP_READ_SIZE);
    http_rewind_alloc(ctx, pos);
    ctx->cache_lock = lisa_mutex_create();
    ctx->data_sem = lisa_semaphore_create(1U);
    ctx->space_sem = lisa_semaphore_create(1U);

    if (!ctx->cache || !ctx->read_buf || !ctx->cache_lock ||
        !ctx->data_sem || !ctx->space_sem) {
        http_prefetch_resources_free(ctx);
        return -ENOMEM;
    }

    http_cache_reset_locked(ctx);
    ctx->producer_pos = pos;
    ctx->seek_target = pos;
    ctx->seek_generation = 1U;
    ctx->seek_pending = true;
    ctx->prefetch_buffering = true;
    ctx->prefetch_rebuffering = false;
    ctx->prefetch_stop = false;
    ctx->prefetch_close_state = HTTP_PREFETCH_CLOSE_RUNNING;

    lisa_thread_attr_t attr = {
        .name = (uint8_t *)"http_prefetch",
        .stack_size = CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_STACK_SIZE,
        .priority = CONFIG_AVI_PLAYER_HTTP_PREFETCH_THREAD_PRIORITY,
    };
    ctx->prefetch_thread = lisa_thread_create(&attr, http_prefetch_thread_entry, ctx);
    if (!ctx->prefetch_thread) {
        http_prefetch_resources_free(ctx);
        return -ENOMEM;
    }
    ctx->prefetch_started = true;
    return 0;
}

static void http_prefetch_request_seek(avi_http_range_ctx_t *ctx, int64_t target)
{
    http_rewind_reset(ctx);
    lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
    ctx->seek_generation++;
    ctx->seek_target = target;
    ctx->seek_pending = true;
    ctx->prefetch_buffering = true;
    ctx->prefetch_rebuffering = false;
    ctx->prefetch_eof = false;
    ctx->prefetch_error = 0;
    http_cache_reset_locked(ctx);
    lisa_mutex_unlock(ctx->cache_lock);
    http_prefetch_signal(ctx->space_sem);
    http_prefetch_signal(ctx->data_sem);
}

static int http_read_cb(avi_io_t *io, void *buf, size_t size, size_t *out_read)
{
    if (out_read) {
        *out_read = 0;
    }
    if (!io || !io->ctx || !buf) {
        return -EINVAL;
    }

    if (size == 0) {
        return 0;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (http_io_cancelled(io)) {
        return -ECANCELED;
    }
    int start_ret = http_prefetch_start(ctx, io->pos);
    if (start_ret != 0) {
        return start_ret;
    }

    uint8_t *out = (uint8_t *)buf;
    size_t remain = size;

    while (remain > 0) {
        if (http_io_cancelled(io)) {
            return -ECANCELED;
        }
        if (ctx->rewind_active) {
            uint32_t available = ctx->rewind_len - ctx->rewind_off;
            uint32_t to_copy = (remain < (size_t)available) ?
                               (uint32_t)remain : available;
            memcpy(out, &ctx->rewind_cache[ctx->rewind_off], to_copy);
            ctx->rewind_off += to_copy;
            out += to_copy;
            remain -= to_copy;
            io->pos += (int64_t)to_copy;
            if (ctx->rewind_off == ctx->rewind_len) {
                ctx->rewind_active = false;
            }
            continue;
        }

        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        uint32_t buffer_target = http_buffer_target_size(ctx);
        if (ctx->prefetch_buffering && ctx->cache_len < buffer_target &&
            !ctx->prefetch_eof && ctx->prefetch_error == 0) {
            lisa_mutex_unlock(ctx->cache_lock);
            (void)lisa_semaphore_take(ctx->data_sem, HTTP_PREFETCH_WAIT_MS);
            continue;
        }

        if (ctx->prefetch_buffering) {
            ctx->prefetch_buffering = false;
            ctx->prefetch_rebuffering = false;
        }

        if (ctx->cache_len > 0U) {
            uint32_t to_copy = (remain < (size_t)ctx->cache_len) ?
                               (uint32_t)remain : ctx->cache_len;
            uint32_t copied = http_cache_read_locked(ctx, out, to_copy);
            lisa_mutex_unlock(ctx->cache_lock);
            http_prefetch_signal(ctx->space_sem);
            http_rewind_store(ctx, io->pos, out, copied);
            out += copied;
            remain -= copied;
            io->pos += (int64_t)copied;
            continue;
        }

        bool eof = ctx->prefetch_eof;
        int error = ctx->prefetch_error;
        if (!eof && error == 0) {
            ctx->prefetch_buffering = true;
            ctx->prefetch_rebuffering = true;
        }
        lisa_mutex_unlock(ctx->cache_lock);

        size_t done = size - remain;
        if (done > 0U) {
            if (out_read) {
                *out_read = done;
            }
            return 0;
        }
        if (eof) {
            return 0;
        }
        if (error != 0) {
            return error;
        }
        (void)lisa_semaphore_take(ctx->data_sem, HTTP_PREFETCH_WAIT_MS);
    }

    if (out_read) {
        *out_read = size;
    }
    return 0;
}

static int http_seek_cb(avi_io_t *io, int64_t offset, avi_io_seek_whence_t whence)
{
    if (!io || !io->ctx) {
        return -EINVAL;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;

    int64_t target = 0;
    if (whence == AVI_IO_SEEK_SET) {
        target = offset;
    } else {
        target = io->pos + offset;
    }

    if (target < 0) {
        return -ENOTSUP;
    }

    if (!ctx->prefetch_started) {
        io->pos = target;
        return 0;
    }

    if (whence == AVI_IO_SEEK_SET && http_rewind_seek(ctx, io->pos, target)) {
        io->pos = target;
        return 0;
    }

    /* During startup replay, demux skips chunk payloads with SEEK_CUR. Keep
     * those skips in the retained prefix; consuming the live ring here would
     * leave rewind_off behind io->pos and corrupt the next chunk header. */
    if (ctx->rewind_active && target >= io->pos &&
        ctx->rewind_off == (uint32_t)io->pos) {
        int64_t rewind_end = (int64_t)ctx->rewind_len;
        int64_t rewind_target = (target < rewind_end) ? target : rewind_end;
        ctx->rewind_off = (uint32_t)rewind_target;
        io->pos = rewind_target;
        if (ctx->rewind_off == ctx->rewind_len) {
            ctx->rewind_active = false;
        }
        if (io->pos == target) {
            return 0;
        }
    }

    int64_t forward = target - io->pos;
    if (forward >= 0) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        if ((uint64_t)forward <= ctx->cache_len) {
            uint32_t skip = (uint32_t)forward;
            (void)http_cache_read_locked(ctx, NULL, skip);
            lisa_mutex_unlock(ctx->cache_lock);
            io->pos = target;
            http_prefetch_signal(ctx->space_sem);
            return 0;
        }
        lisa_mutex_unlock(ctx->cache_lock);
    }

    if (whence == AVI_IO_SEEK_CUR && forward >= 0) {
        /*
         * Small gaps are cheaper to stream through. Larger gaps that extend
         * beyond prefetched data are handed to the producer as a Range seek.
         */
        if (forward >= (int64_t)CONFIG_AVI_PLAYER_HTTP_SEEK_REOPEN_THRESHOLD) {
            goto do_reopen_seek;
        }

        uint8_t tmp[1024];
        int64_t left = forward;
        while (left > 0) {
            size_t chunk = (left > (int64_t)sizeof(tmp)) ? sizeof(tmp) : (size_t)left;
            size_t got = 0;
            int r = http_read_cb(io, tmp, chunk, &got);
            if (r != 0) {
                return r;
            }
            if (got == 0) {
                return -EIO;
            }
            left -= (int64_t)got;
        }
        return 0;
    }

do_reopen_seek:
    io->pos = target;
    http_prefetch_request_seek(ctx, target);
    return 0;
}

static int http_close_cb(avi_io_t *io)
{
    if (!io || !io->ctx) {
        return 0;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (ctx->prefetch_started) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        ctx->prefetch_stop = true;
        lisa_mutex_unlock(ctx->cache_lock);
        http_prefetch_signal(ctx->data_sem);
        http_prefetch_signal(ctx->space_sem);

        uint64_t wait_start_ms = lisa_os_get_tick_ms();
        while (__atomic_load_n(&ctx->prefetch_close_state,
                               __ATOMIC_ACQUIRE) !=
                   HTTP_PREFETCH_CLOSE_EXITED &&
               (lisa_os_get_tick_ms() - wait_start_ms) < HTTP_PREFETCH_CLOSE_WAIT_MS) {
            lisa_thread_mdelay(10U);
        }
        if (__atomic_load_n(&ctx->prefetch_close_state,
                            __ATOMIC_ACQUIRE) !=
            HTTP_PREFETCH_CLOSE_EXITED) {
            io->ctx = NULL;
            io->ops = NULL;
            io->pos = 0;

            http_prefetch_close_state_t expected =
                HTTP_PREFETCH_CLOSE_RUNNING;
            if (__atomic_compare_exchange_n(
                    &ctx->prefetch_close_state, &expected,
                    HTTP_PREFETCH_CLOSE_DETACHED, false,
                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                LISA_LOGE(LOG_TAG,
                          "HTTP prefetch close timed out; worker owns deferred cleanup");
                return -ETIMEDOUT;
            }
            /* The worker reached its final access while close was detaching.
             * Cleanup remains with this caller in that race. */
        }
        ctx->prefetch_thread = NULL;
        ctx->prefetch_started = false;
    } else if (ctx->opened) {
        (void)HTTPC_close(&ctx->params);
        ctx->opened = 0;
    }

    http_prefetch_resources_free(ctx);

    http_owner_release(ctx);
    lisa_mem_free(ctx);
    io->ctx = NULL;
    io->ops = NULL;
    io->pos = 0;
    return 0;
}

#else

static int http_read_cb(avi_io_t *io, void *buf, size_t size, size_t *out_read)
{
    if (out_read) {
        *out_read = 0;
    }
    if (!io || !io->ctx || !buf) {
        return -EINVAL;
    }
    if (size == 0U) {
        return 0;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (http_io_cancelled(io)) {
        return -ECANCELED;
    }
    http_rewind_alloc(ctx, io->pos);
    if (ctx->eof && io->pos >= ctx->eof_pos) {
        return 0;
    }

    if (!ctx->cache) {
        ctx->cache_cap = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
        if (ctx->cache_cap < HTTP_CLIENT_BUFFER_SIZE) {
            ctx->cache_cap = HTTP_CLIENT_BUFFER_SIZE;
        }
        ctx->cache = (uint8_t *)lisa_mem_alloc(ctx->cache_cap);
        if (!ctx->cache) {
            return -ENOMEM;
        }
        http_cache_reset_locked(ctx);
    }

    uint8_t *out = (uint8_t *)buf;
    size_t remain = size;

    while (remain > 0U) {
        if (http_io_cancelled(io)) {
            return -ECANCELED;
        }
        if (ctx->rewind_active) {
            uint32_t available = ctx->rewind_len - ctx->rewind_off;
            uint32_t to_copy = (remain < (size_t)available) ?
                               (uint32_t)remain : available;
            memcpy(out, &ctx->rewind_cache[ctx->rewind_off], to_copy);
            ctx->rewind_off += to_copy;
            out += to_copy;
            remain -= to_copy;
            io->pos += (int64_t)to_copy;
            if (ctx->rewind_off == ctx->rewind_len) {
                ctx->rewind_active = false;
            }
            continue;
        }

        if (ctx->cache_len > 0U) {
            uint32_t to_copy = (remain < (size_t)ctx->cache_len) ?
                               (uint32_t)remain : ctx->cache_len;
            uint32_t copied = http_cache_read_locked(ctx, out, to_copy);
            http_rewind_store(ctx, io->pos, out, copied);
            out += copied;
            remain -= copied;
            io->pos += (int64_t)copied;
            continue;
        }

        http_cache_reset_locked(ctx);
        const int max_retry = 3;
        bool got_any = false;

        for (int attempt = 0; attempt < max_retry; attempt++) {
            if (http_io_cancelled(io)) {
                return -ECANCELED;
            }
            if (!ctx->opened) {
                int open_ret = http_open_at_with_retries(ctx, io->pos, 1,
                                                         CONFIG_AVI_PLAYER_HTTP_TIMEOUT_S);
                if (open_ret != 0) {
                    if (open_ret == -ESTALE) {
                        return -ESTALE;
                    }
                    LISA_LOGW(LOG_TAG,
                              "HTTP sync refill connect failed: attempt=%d/%d ret=%d pos=%lld",
                              attempt + 1, max_retry, open_ret, (long long)io->pos);
                    if (attempt < (max_retry - 1)) {
                        lisa_thread_mdelay(20U);
                    }
                    continue;
                }
                if (ctx->eof && io->pos >= ctx->eof_pos) {
                    break;
                }
            }

            UINT32 req = CONFIG_AVI_PLAYER_HTTP_READ_SIZE;
            if (req > ctx->cache_cap) {
                req = ctx->cache_cap;
            }
            UINT32 recvd = 0U;
            int ret = HTTPC_read(&ctx->params, ctx->cache, req, &recvd);
            bool read_eof = ret == HTTP_CLIENT_EOS;

            /* See the prefetch path above: error returns do not carry a
             * trustworthy byte count in this HTTP client implementation. */
            if (ret != HTTP_CLIENT_SUCCESS && !read_eof) {
                recvd = 0U;
            }

            if (recvd > 0U) {
                ctx->cache_read = 0U;
                ctx->cache_write = recvd % ctx->cache_cap;
                ctx->cache_len = recvd;
                got_any = true;
                if (read_eof) {
                    ctx->eof = 1;
                    ctx->eof_pos = io->pos + (int64_t)recvd;
                }
                if (ret != HTTP_CLIENT_SUCCESS) {
                    (void)HTTPC_close(&ctx->params);
                    ctx->opened = 0;
                }
                break;
            }

            if (ret == HTTP_CLIENT_SUCCESS || read_eof) {
                ctx->eof = 1;
                ctx->eof_pos = io->pos;
                (void)HTTPC_close(&ctx->params);
                ctx->opened = 0;
                break;
            }

            LISA_LOGW(LOG_TAG,
                      "HTTPC_read retry: attempt=%d ret=%d recvd=%lu req=%lu pos=%lld",
                      attempt + 1, ret, (unsigned long)recvd,
                      (unsigned long)req, (long long)io->pos);
            (void)HTTPC_close(&ctx->params);
            ctx->opened = 0;
            if (attempt < (max_retry - 1)) {
                lisa_thread_mdelay(20U);
            }
        }

        if (!got_any) {
            size_t done = size - remain;
            if (done > 0U) {
                if (out_read) {
                    *out_read = done;
                }
                return 0;
            }
            return ctx->eof ? 0 : -EIO;
        }
    }

    if (out_read) {
        *out_read = size;
    }
    return 0;
}

static int http_seek_cb(avi_io_t *io, int64_t offset, avi_io_seek_whence_t whence)
{
    if (!io || !io->ctx) {
        return -EINVAL;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    int64_t target = (whence == AVI_IO_SEEK_SET) ? offset : io->pos + offset;
    if (target < 0) {
        return -ENOTSUP;
    }

    if (whence == AVI_IO_SEEK_SET && http_rewind_seek(ctx, io->pos, target)) {
        io->pos = target;
        return 0;
    }

    if (ctx->rewind_active && target >= io->pos &&
        ctx->rewind_off == (uint32_t)io->pos) {
        int64_t rewind_end = (int64_t)ctx->rewind_len;
        int64_t rewind_target = (target < rewind_end) ? target : rewind_end;
        ctx->rewind_off = (uint32_t)rewind_target;
        io->pos = rewind_target;
        if (ctx->rewind_off == ctx->rewind_len) {
            ctx->rewind_active = false;
        }
        if (io->pos == target) {
            return 0;
        }
    }

    if (ctx->eof) {
        if (target >= ctx->eof_pos) {
            io->pos = target;
            return 0;
        }
        ctx->eof = 0;
    }

    int64_t forward = target - io->pos;
    if (forward >= 0 && (uint64_t)forward <= ctx->cache_len) {
        (void)http_cache_read_locked(ctx, NULL, (uint32_t)forward);
        io->pos = target;
        return 0;
    }

    if (!ctx->opened) {
        http_rewind_reset(ctx);
        http_cache_reset_locked(ctx);
        io->pos = target;
        return 0;
    }

    if (whence == AVI_IO_SEEK_CUR && offset >= 0 &&
        offset < (int64_t)CONFIG_AVI_PLAYER_HTTP_SEEK_REOPEN_THRESHOLD) {
        uint8_t discard[1024];
        int64_t left = offset;
        while (left > 0) {
            size_t chunk = (left > (int64_t)sizeof(discard)) ?
                           sizeof(discard) : (size_t)left;
            size_t got = 0U;
            int ret = http_read_cb(io, discard, chunk, &got);
            if (ret != 0) {
                return ret;
            }
            if (got == 0U) {
                return -EIO;
            }
            left -= (int64_t)got;
        }
        return 0;
    }

    io->pos = target;
    http_rewind_reset(ctx);
    http_cache_reset_locked(ctx);
    return http_open_at(ctx, target);
}

static int http_close_cb(avi_io_t *io)
{
    if (!io || !io->ctx) {
        return 0;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (ctx->opened) {
        (void)HTTPC_close(&ctx->params);
        ctx->opened = 0;
    }
    if (ctx->cache) {
        lisa_mem_free(ctx->cache);
        ctx->cache = NULL;
    }
    http_rewind_free(ctx);

    http_owner_release(ctx);
    lisa_mem_free(ctx);
    io->ctx = NULL;
    io->ops = NULL;
    io->pos = 0;
    return 0;
}

#endif /* CONFIG_AVI_PLAYER_HTTP_PREFETCH */

static int http_get_identity_cb(avi_io_t *io, avi_io_identity_t *identity)
{
    if (!io || !io->ctx || !identity) {
        return -EINVAL;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (ctx->cache_lock) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        *identity = ctx->identity;
        lisa_mutex_unlock(ctx->cache_lock);
    } else {
        *identity = ctx->identity;
    }

    return identity->kind == AVI_IO_IDENTITY_NONE ? -EAGAIN : 0;
}

static int http_set_expected_identity_cb(
    avi_io_t *io, const avi_io_identity_t *identity)
{
    if (!io || !io->ctx) {
        return -EINVAL;
    }

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)io->ctx;
    if (ctx->cache_lock) {
        lisa_mutex_lock(ctx->cache_lock, LISA_WAIT_FOREVER);
        if (identity && identity->kind != AVI_IO_IDENTITY_NONE) {
            ctx->expected_identity = *identity;
            ctx->expected_identity_valid = true;
        } else {
            memset(&ctx->expected_identity, 0,
                   sizeof(ctx->expected_identity));
            ctx->expected_identity_valid = false;
        }
        lisa_mutex_unlock(ctx->cache_lock);
    } else {
        if (identity && identity->kind != AVI_IO_IDENTITY_NONE) {
            ctx->expected_identity = *identity;
            ctx->expected_identity_valid = true;
        } else {
            memset(&ctx->expected_identity, 0,
                   sizeof(ctx->expected_identity));
            ctx->expected_identity_valid = false;
        }
    }
    return 0;
}

static const avi_io_ops_t s_http_ops = {
    .read = http_read_cb,
    .seek = http_seek_cb,
    .close = http_close_cb,
    .get_identity = http_get_identity_cb,
    .set_expected_identity = http_set_expected_identity_cb,
};

int avi_io_open_http_range(avi_io_t *io, const char *url)
{
    if (!io || !url || url[0] == '\0') {
        return -EINVAL;
    }

    memset(io, 0, sizeof(*io));

    avi_http_range_ctx_t *ctx = (avi_http_range_ctx_t *)lisa_mem_alloc(sizeof(*ctx));
    if (!ctx) {
        return -ENOMEM;
    }
    memset(ctx, 0, sizeof(*ctx));

    strncpy(ctx->url, url, sizeof(ctx->url) - 1);
    ctx->url[sizeof(ctx->url) - 1] = '\0';

    if (!http_owner_acquire(ctx)) {
        lisa_mem_free(ctx);
        return -EBUSY;
    }

    io->ops = &s_http_ops;
    io->ctx = ctx;
    io->pos = 0;

    /* Do not open immediately; open on first read/seek. */
    return 0;
}

#endif /* CONFIG_AVI_PLAYER_HTTP_RANGE */
