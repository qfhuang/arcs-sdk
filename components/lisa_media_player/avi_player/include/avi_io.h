/*
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct avi_io avi_io_t;

#define AVI_IO_IDENTITY_TOKEN_MAX 64U

typedef enum {
    AVI_IO_IDENTITY_NONE = 0,
    AVI_IO_IDENTITY_LOCAL_FINGERPRINT,
    AVI_IO_IDENTITY_HTTP_ETAG,
    AVI_IO_IDENTITY_HTTP_LAST_MODIFIED,
} avi_io_identity_kind_t;

typedef struct {
    avi_io_identity_kind_t kind;
    uint64_t size;
    uint64_t fingerprint;
    char token[AVI_IO_IDENTITY_TOKEN_MAX];
} avi_io_identity_t;

typedef enum {
    AVI_IO_SEEK_SET = 0,
    AVI_IO_SEEK_CUR = 1,
} avi_io_seek_whence_t;

typedef struct {
    int (*read)(avi_io_t *io, void *buf, size_t size, size_t *out_read);
    int (*seek)(avi_io_t *io, int64_t offset, avi_io_seek_whence_t whence);
    int (*close)(avi_io_t *io);
    int (*get_identity)(avi_io_t *io, avi_io_identity_t *identity);
    int (*set_expected_identity)(avi_io_t *io,
                                 const avi_io_identity_t *identity);
} avi_io_ops_t;

struct avi_io {
    const avi_io_ops_t *ops;
    void *ctx;
    int64_t pos;
    /* Optional cooperative cancellation flag owned by the player controller. */
    volatile bool *cancel_flag;
};

static inline int avi_io_read(avi_io_t *io, void *buf, size_t size, size_t *out_read)
{
    if (!io || !io->ops || !io->ops->read) {
        return -22; /* -EINVAL */
    }
    return io->ops->read(io, buf, size, out_read);
}

static inline int avi_io_seek(avi_io_t *io, int64_t offset, avi_io_seek_whence_t whence)
{
    if (!io || !io->ops || !io->ops->seek) {
        return -22; /* -EINVAL */
    }
    return io->ops->seek(io, offset, whence);
}

static inline int avi_io_close(avi_io_t *io)
{
    if (!io || !io->ops || !io->ops->close) {
        return 0;
    }
    return io->ops->close(io);
}

static inline int avi_io_get_identity(avi_io_t *io,
                                       avi_io_identity_t *identity)
{
    if (!io || !io->ops || !io->ops->get_identity) {
        return -ENOTSUP;
    }
    return io->ops->get_identity(io, identity);
}

static inline int avi_io_set_expected_identity(
    avi_io_t *io, const avi_io_identity_t *identity)
{
    if (!io || !io->ops || !io->ops->set_expected_identity) {
        return -ENOTSUP;
    }
    return io->ops->set_expected_identity(io, identity);
}

/* Convenience openers used by the sample. */
int avi_io_open_lsfs(avi_io_t *io, const char *path);

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
int avi_io_open_http_range(avi_io_t *io, const char *url);
#endif

#ifdef __cplusplus
}
#endif
