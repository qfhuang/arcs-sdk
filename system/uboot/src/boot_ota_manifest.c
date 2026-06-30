#include "boot_ota_manifest.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "boot_ota_target.h"
#include "cJSON.h"
#include "syslog.h"

#define OTA_COPY_TO_NOR   "nor"
#define OTA_COPY_TO_SDRAW "sdraw"
#define OTA_MD5_DIGEST_LEN 16
#define OTA_MD5_HEX_LEN 32
#define OTA_SHA256_DIGEST_LEN 32
#define OTA_SHA256_HEX_LEN 64

static int boot_ota_manifest_hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }

    return -1;
}

static int boot_ota_manifest_parse_u32(const cJSON *item, uint32_t *value)
{
    const char *text;
    unsigned long parsed;
    char *end = NULL;

    if (item == NULL || value == NULL) {
        return -1;
    }

    if (cJSON_IsString(item) && item->valuestring != NULL) {
        text = item->valuestring;
        if (text[0] == '\0' || text[0] == '-') {
            return -1;
        }

        parsed = strtoul(text, &end, 0);
        if (end == NULL || *end != '\0' || parsed > UINT32_MAX) {
            return -1;
        }

        *value = (uint32_t)parsed;
        return 0;
    }

    if (!cJSON_IsNumber(item) || item->valuedouble < 0.0 ||
        item->valuedouble > (double)UINT32_MAX) {
        return -1;
    }

    parsed = (unsigned long)item->valuedouble;
    if ((double)parsed != item->valuedouble) {
        return -1;
    }

    *value = (uint32_t)parsed;
    return 0;
}

/*
 * 解析一个十六进制字符串字段为 digest_len 字节的二进制摘要。
 * MD5 用 digest_len=16 (32 hex)；SHA-256 用 digest_len=32 (64 hex)。
 */
static int boot_ota_manifest_parse_hex_digest(const cJSON *item, uint8_t *digest, size_t digest_len)
{
    const char *text;
    size_t i;

    if (!cJSON_IsString(item) || item->valuestring == NULL || digest == NULL) {
        return -1;
    }

    text = item->valuestring;
    if (strlen(text) != digest_len * 2U) {
        return -1;
    }

    for (i = 0; i < digest_len; ++i) {
        int high = boot_ota_manifest_hex_nibble(text[i * 2U]);
        int low = boot_ota_manifest_hex_nibble(text[i * 2U + 1U]);

        if (high < 0 || low < 0) {
            return -1;
        }

        digest[i] = (uint8_t)((high << 4) | low);
    }

    return 0;
}

static int boot_ota_manifest_parse_target_kind(const char *type_str, ota_target_kind_t *out)
{
    if (type_str == NULL || out == NULL) {
        return -1;
    }
    if (strcmp(type_str, OTA_COPY_TO_NOR) == 0) {
        *out = OTA_TARGET_NOR;
        return 0;
    }
    if (strcmp(type_str, OTA_COPY_TO_SDRAW) == 0) {
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
        *out = OTA_TARGET_SDRAW;
        return 0;
#else
        printk("ota: copy_to.type=sdraw not enabled (CONFIG_BOOT_OTA_TARGET_SDRAW)\n");
        return -1;
#endif
    }
    printk("ota: unsupported copy_to.type=%s\n", type_str);
    return -1;
}

static int boot_ota_manifest_add_file(ota_param_t *param, const cJSON *image_item)
{
    const cJSON *addr_item;
    const cJSON *copy_to_item;
    const cJSON *file_item;
    const cJSON *md5_item;
    const cJSON *sha256_item;
    const cJSON *size_item;
    const cJSON *type_item;
    ota_file_t *file;
    ota_target_kind_t target_kind;
    uint32_t addr;
    uint32_t size;
    uint32_t i;

    if (param == NULL || image_item == NULL) {
        return -1;
    }

    if (param->file_count >= MAX_OTA_FILES) {
        printk("ota: too many manifest images\n");
        return -1;
    }

    file_item = cJSON_GetObjectItemCaseSensitive(image_item, "file");
    md5_item = cJSON_GetObjectItemCaseSensitive(image_item, "md5");
    sha256_item = cJSON_GetObjectItemCaseSensitive(image_item, "sha256");
    copy_to_item = cJSON_GetObjectItemCaseSensitive(image_item, "copy_to");
    if (!cJSON_IsString(file_item) || file_item->valuestring == NULL || copy_to_item == NULL) {
        return -1;
    }

    type_item = cJSON_GetObjectItemCaseSensitive(copy_to_item, "type");
    addr_item = cJSON_GetObjectItemCaseSensitive(copy_to_item, "addr");
    size_item = cJSON_GetObjectItemCaseSensitive(copy_to_item, "size");
    if (!cJSON_IsString(type_item) || type_item->valuestring == NULL) {
        printk("ota: copy_to.type missing\n");
        return -1;
    }
    if (boot_ota_manifest_parse_target_kind(type_item->valuestring, &target_kind) != 0) {
        return -1;
    }
    if (boot_ota_manifest_parse_u32(addr_item, &addr) != 0 ||
        boot_ota_manifest_parse_u32(size_item, &size) != 0) {
        return -1;
    }
    /* 由 backend 完成对 addr/size 的目标特定校验 (NOR: flash base 范围；
     * SDRAW: sector 对齐) — manifest 解析层只负责字段提取与公共范围检查 */
    if (boot_ota_target_validate(target_kind, addr, size) != 0) {
        return -1;
    }

    for (i = 0; i < param->file_count; i++) {
        if (strcmp(file_item->valuestring, param->files[i].path_match) == 0) {
            printk("ota: duplicate manifest image %s\n", file_item->valuestring);
            return -1;
        }
    }

    file = &param->files[param->file_count];
    memset(file, 0, sizeof(*file));
    strncpy(file->path_match, file_item->valuestring, sizeof(file->path_match) - 1U);
    file->path_match[sizeof(file->path_match) - 1U] = '\0';

    /* "md5" 和 "sha256" 现在均为可选字段，但**至少一个必须存在**。同时给的话
     * verify 阶段优先走 SHA-256（HSU 硬件加速），MD5 字段被忽略——这是 C 路线
     * 双轨并行的核心：老 manifest（仅 md5）继续用软件 MD5；新 manifest（同时
     * 带 md5/sha256 或仅 sha256）走 HSU。 */
    if (md5_item != NULL) {
        if (boot_ota_manifest_parse_hex_digest(md5_item, file->expected_md5,
                                               OTA_MD5_DIGEST_LEN) != 0) {
            printk("ota: invalid md5 for %s\n", file_item->valuestring);
            return -1;
        }
        file->has_md5 = true;
    }
#ifdef CONFIG_BOOT_SHA256
    if (sha256_item != NULL) {
        if (boot_ota_manifest_parse_hex_digest(sha256_item, file->expected_sha256,
                                               OTA_SHA256_DIGEST_LEN) != 0) {
            printk("ota: invalid sha256 for %s\n", file_item->valuestring);
            return -1;
        }
        file->has_sha256 = true;
    }
#else
    if (sha256_item != NULL && md5_item == NULL) {
        printk("ota: sha256 unsupported for %s\n", file_item->valuestring);
        return -1;
    }
#endif
    if (!file->has_md5 && !file->has_sha256) {
        printk("ota: missing both md5 and sha256 for %s\n", file_item->valuestring);
        return -1;
    }

    file->target_kind = target_kind;
    file->part_base = addr;
    file->part_size = size;
    param->file_count++;
    return 0;
}

int boot_ota_manifest_parse_json(const char *json_text, ota_param_t *param)
{
    cJSON *root;
    const cJSON *image_item;
    const cJSON *images;

    if (json_text == NULL || param == NULL) {
        return -1;
    }

    root = cJSON_Parse(json_text);
    if (root == NULL) {
        return -1;
    }

    param->file_count = 0;
    memset(param->files, 0, sizeof(param->files));

    images = cJSON_GetObjectItemCaseSensitive(root, "image");
    if (!cJSON_IsArray(images)) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON_ArrayForEach(image_item, images) {
        if (boot_ota_manifest_add_file(param, image_item) != 0) {
            cJSON_Delete(root);
            return -1;
        }
    }

    cJSON_Delete(root);
    return param->file_count > 0U ? 0 : -1;
}
