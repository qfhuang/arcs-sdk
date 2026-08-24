/*
 * OV2659 camera sensor driver.
 */

#include "systick.h"
#include <stdint.h>
#include <stddef.h>

#define TAG "ov2659: "
#include "sensor.h"
#include "ov2659.h"
#include "ov2659_regs.h"
#include "ov2659_settings.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    uint16_t width;
    uint16_t height;
    framesize_t framesize;
    const uint16_t (*regs)[2];
    size_t regs_size;
} ov2659_resolution_t;

#define OV2659_RESOLUTION(_w, _h, _framesize, _regs) \
    {_w, _h, _framesize, _regs, ARRAY_SIZE(_regs)}

static const ov2659_resolution_t ov2659_resolutions[] = {
    OV2659_RESOLUTION(1600, 1200, FRAMESIZE_UXGA, ov2659_yuv_1600x1200),
    OV2659_RESOLUTION(1366, 768, FRAMESIZE_INVALID, ov2659_yuv_1366x768),
    OV2659_RESOLUTION(1280, 960, FRAMESIZE_INVALID, ov2659_yuv_1280x960),
    OV2659_RESOLUTION(1280, 720, FRAMESIZE_HD, ov2659_yuv_1280x720),
    OV2659_RESOLUTION(800, 600, FRAMESIZE_SVGA, ov2659_yuv_800x600),
    OV2659_RESOLUTION(640, 480, FRAMESIZE_VGA, ov2659_yuv_640x480),
    OV2659_RESOLUTION(320, 240, FRAMESIZE_INVALID, ov2659_yuv_320x240),
    OV2659_RESOLUTION(400, 300, FRAMESIZE_INVALID, ov2659_yuv_400x300),
    OV2659_RESOLUTION(200, 150, FRAMESIZE_INVALID, ov2659_yuv_200x150),
};

static int read_reg(uint8_t slv_addr, const uint16_t reg)
{
    return CAMERA_READ_REG16(slv_addr, reg);
}

static int write_reg(uint8_t slv_addr, const uint16_t reg, uint8_t value)
{
    return CAMERA_WRITE_REG16(slv_addr, reg, value);
}

static int write_regs(uint8_t slv_addr, const uint16_t (*regs)[2], size_t regs_size)
{
    int ret = 0;

    for (size_t i = 0; i < regs_size; i++) {
        if (regs[i][0] == OV2659_REG_DLY) {
            CAMERA_DELAY_MS(regs[i][1]);
            continue;
        }

        ret = write_reg(slv_addr, regs[i][0], regs[i][1] & 0xff);
        if (ret != 0) {
            CAMERA_LOGE(TAG"write reg 0x%04x failed: %d", regs[i][0], ret);
            return ret;
        }
    }

    return ret;
}

static const ov2659_resolution_t *find_resolution(uint16_t width, uint16_t height)
{
    for (size_t i = 0; i < ARRAY_SIZE(ov2659_resolutions); i++) {
        if (ov2659_resolutions[i].width == width && ov2659_resolutions[i].height == height) {
            return &ov2659_resolutions[i];
        }
    }

    return NULL;
}

static int read_reg16_pair(uint8_t slv_addr, uint16_t reg)
{
    int high = read_reg(slv_addr, reg);
    int low = read_reg(slv_addr, reg + 1);

    if (high < 0) {
        return high;
    }
    if (low < 0) {
        return low;
    }

    return ((high & 0xff) << 8) | (low & 0xff);
}

static int write_reg16_pair(uint8_t slv_addr, uint16_t reg, uint16_t value)
{
    int ret = write_reg(slv_addr, reg, (value >> 8) & 0xff);
    if (ret != 0) {
        return ret;
    }

    return write_reg(slv_addr, reg + 1, value & 0xff);
}

static int write_reg_bits(uint8_t slv_addr, uint16_t reg, uint8_t mask, bool enable)
{
    int ret = read_reg(slv_addr, reg);
    if (ret < 0) {
        return ret;
    }

    uint8_t value = ret & 0xff;
    value = enable ? (value | mask) : (value & ~mask);
    return write_reg(slv_addr, reg, value);
}

static int check_reg_mask(uint8_t slv_addr, uint16_t reg, uint8_t mask)
{
    int ret = read_reg(slv_addr, reg);
    if (ret < 0) {
        return 0;
    }

    return (ret & mask) == mask;
}

static int set_stream(sensor_t *sensor, bool enable)
{
    int ret = write_reg(sensor->slv_addr, OV2659_REG_STREAMING, enable ? 0x01 : 0x00);
    if (ret == 0) {
        CAMERA_LOGD(TAG"Set stream to: %d", enable);
    }
    return ret;
}

static int start(sensor_t *sensor)
{
    return set_stream(sensor, true);
}

static int stop(sensor_t *sensor)
{
    return set_stream(sensor, false);
}

static int reset(sensor_t *sensor)
{
    int ret = write_reg(sensor->slv_addr, OV2659_REG_SOFTWARE_RESET, 0x01);
    if (ret != 0) {
        CAMERA_LOGE(TAG"Software Reset FAILED!");
        return ret;
    }
    CAMERA_DELAY_MS(5);

    ret = write_regs(sensor->slv_addr, ov2659_yuv_common, ARRAY_SIZE(ov2659_yuv_common));
    if (ret != 0) {
        return ret;
    }

    ret = write_regs(sensor->slv_addr, ov2659_yuv_640x480, ARRAY_SIZE(ov2659_yuv_640x480));
    if (ret != 0) {
        return ret;
    }

    ret = stop(sensor);
    if (ret == 0) {
        sensor->pixformat = PIXFORMAT_YUV422;
        CAMERA_LOGD(TAG"Camera defaults loaded");
    }

    return ret;
}

static int set_pixformat(sensor_t *sensor, pixformat_t pixformat)
{
    int value = read_reg(sensor->slv_addr, OV2659_REG_FORMAT_CTRL00);
    if (value < 0) {
        return value;
    }

    int isp_ctrl = read_reg(sensor->slv_addr, OV2659_REG_ISP_CTRL01);
    if (isp_ctrl < 0) {
        return isp_ctrl;
    }

    value &= ~(OV2659_FORMAT_MASK | OV2659_FORMAT_ORDER_MASK);

    switch (pixformat) {
    case PIXFORMAT_RGB565:
        value |= OV2659_FORMAT_RGB565;
        /* RGB565 must bypass RGB-to-YUV ISP stages. */
        isp_ctrl &= ~(OV2659_ISP_CTRL01_UV_AVG_ENABLE | OV2659_ISP_CTRL01_CMX_ENABLE);
        break;
    case PIXFORMAT_YUV422:
        value |= OV2659_FORMAT_YUV422 | OV2659_FORMAT_YUYV;
        isp_ctrl |= (OV2659_ISP_CTRL01_UV_AVG_ENABLE | OV2659_ISP_CTRL01_CMX_ENABLE);
        break;
    default:
        CAMERA_LOGW(TAG"Unsupported pixformat: %u", pixformat);
        return -1;
    }

    int ret = write_reg(sensor->slv_addr, OV2659_REG_ISP_CTRL01, isp_ctrl & 0xff);
    if (ret != 0) {
        return ret;
    }

    ret = write_reg(sensor->slv_addr, OV2659_REG_FORMAT_CTRL00, value & 0xff);
    if (ret == 0) {
        sensor->pixformat = pixformat;
        CAMERA_LOGD(TAG"Set pixformat to: %u", pixformat);
    }

    return ret;
}

static pixformat_t get_pixformat(sensor_t *sensor)
{
    int value = read_reg(sensor->slv_addr, OV2659_REG_FORMAT_CTRL00);
    if (value < 0) {
        return PIXFORMAT_INVALID;
    }

    switch (value & OV2659_FORMAT_MASK) {
    case OV2659_FORMAT_RGB565:
        return PIXFORMAT_RGB565;
    case OV2659_FORMAT_YUV422:
        return PIXFORMAT_YUV422;
    default:
        return PIXFORMAT_INVALID;
    }
}

static int set_window(sensor_t *sensor, int16_t x, int16_t y, uint16_t w, uint16_t h)
{
    if (x != 0 || y != 0) {
        CAMERA_LOGW(TAG"Only centered preset windows are supported");
        return -1;
    }

    const ov2659_resolution_t *resolution = find_resolution(w, h);
    if (!resolution) {
        CAMERA_LOGW(TAG"Unsupported window: %ux%u", w, h);
        return -1;
    }

    int ret = write_regs(sensor->slv_addr, resolution->regs, resolution->regs_size);
    if (ret == 0) {
        sensor->status.framesize = resolution->framesize;
        CAMERA_LOGD(TAG"Set window to: (%d,%d) %ux%u", x, y, w, h);
    }

    return ret;
}

static int get_window(sensor_t *sensor, uint16_t *w, uint16_t *h)
{
    if (!w || !h) {
        return -1;
    }

    int width = read_reg16_pair(sensor->slv_addr, OV2659_REG_X_OUTPUT_SIZE_H);
    int height = read_reg16_pair(sensor->slv_addr, OV2659_REG_Y_OUTPUT_SIZE_H);

    if (width < 0) {
        return width;
    }
    if (height < 0) {
        return height;
    }

    *w = width & 0x07ff;
    *h = height & 0x07ff;
    return 0;
}

static int set_hmirror(sensor_t *sensor, int enable)
{
    int value = read_reg(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_H);
    if (value < 0) {
        return value;
    }

    value &= ~OV2659_TIMING_HMIRROR_BITS;
    if (enable) {
        value |= OV2659_TIMING_HMIRROR_BITS;
    }

    int ret = write_reg(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_H, value & 0xff);
    if (ret == 0) {
        sensor->status.hmirror = enable != 0;
        CAMERA_LOGD(TAG"Set h-mirror to: %d", enable);
    }

    return ret;
}

static int set_vflip(sensor_t *sensor, int enable)
{
    int value = read_reg(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_V);
    if (value < 0) {
        return value;
    }

    value &= ~OV2659_TIMING_VFLIP_BITS;
    if (enable) {
        value |= OV2659_TIMING_VFLIP_BITS;
    }

    int ret = write_reg(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_V, value & 0xff);
    if (ret == 0) {
        sensor->status.vflip = enable != 0;
        CAMERA_LOGD(TAG"Set v-flip to: %d", enable);
    }

    return ret;
}

static int set_colorbar(sensor_t *sensor, int enable)
{
    int ret = write_reg_bits(sensor->slv_addr, OV2659_REG_PRE_ISP_CTRL00,
                             OV2659_COLOR_BAR_ENABLE, enable != 0);
    if (ret == 0) {
        sensor->status.colorbar = enable != 0;
        CAMERA_LOGD(TAG"Set colorbar to: %d", enable);
    }
    return ret;
}

static int get_reg(sensor_t *sensor, int reg, int mask)
{
    int ret;

    if (mask > 0xffff) {
        int high = read_reg16_pair(sensor->slv_addr, reg);
        int low = read_reg(sensor->slv_addr, reg + 2);
        if (high < 0) {
            return high;
        }
        if (low < 0) {
            return low;
        }
        ret = (high << 8) | (low & 0xff);
    } else if (mask > 0xff) {
        ret = read_reg16_pair(sensor->slv_addr, reg);
    } else {
        ret = read_reg(sensor->slv_addr, reg);
    }

    if (ret < 0) {
        return ret;
    }

    return ret & mask;
}

static int set_reg(sensor_t *sensor, int reg, int mask, int value)
{
    int ret;

    if (mask > 0xffff) {
        int high = read_reg16_pair(sensor->slv_addr, reg);
        int low = read_reg(sensor->slv_addr, reg + 2);
        if (high < 0) {
            return high;
        }
        if (low < 0) {
            return low;
        }
        ret = (high << 8) | (low & 0xff);
    } else if (mask > 0xff) {
        ret = read_reg16_pair(sensor->slv_addr, reg);
    } else {
        ret = read_reg(sensor->slv_addr, reg);
    }

    if (ret < 0) {
        return ret;
    }

    value = (ret & ~mask) | (value & mask);

    if (mask > 0xffff) {
        ret = write_reg16_pair(sensor->slv_addr, reg, (value >> 8) & 0xffff);
        if (ret == 0) {
            ret = write_reg(sensor->slv_addr, reg + 2, value & 0xff);
        }
    } else if (mask > 0xff) {
        ret = write_reg16_pair(sensor->slv_addr, reg, value & 0xffff);
    } else {
        ret = write_reg(sensor->slv_addr, reg, value & 0xff);
    }

    return ret;
}

static int init_status(sensor_t *sensor)
{
    sensor->status.framesize = FRAMESIZE_VGA;
    sensor->status.brightness = 0;
    sensor->status.contrast = 0;
    sensor->status.saturation = 0;
    sensor->status.sharpness = 0;
    sensor->status.denoise = 0;
    sensor->status.ae_level = 0;
    sensor->status.gainceiling = 0;
    sensor->status.awb = 1;
    sensor->status.dcw = 0;
    sensor->status.agc = 1;
    sensor->status.aec = 1;
    sensor->status.hmirror = check_reg_mask(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_H,
                                            OV2659_TIMING_HMIRROR_BITS);
    sensor->status.vflip = check_reg_mask(sensor->slv_addr, OV2659_REG_TIMING_FORMAT_V,
                                          OV2659_TIMING_VFLIP_BITS);
    sensor->status.colorbar = check_reg_mask(sensor->slv_addr, OV2659_REG_PRE_ISP_CTRL00,
                                             OV2659_COLOR_BAR_ENABLE);
    sensor->status.bpc = 0;
    sensor->status.wpc = 0;
    sensor->status.raw_gma = 0;
    sensor->status.lenc = 0;
    sensor->status.quality = 0;
    sensor->status.special_effect = 0;
    sensor->status.wb_mode = 0;
    sensor->status.awb_gain = 0;
    sensor->status.agc_gain = 0;
    sensor->status.aec_value = 0;
    sensor->status.aec2 = 0;
    sensor->pixformat = get_pixformat(sensor);

    return 0;
}

static int set_dummy(sensor_t *sensor, int value)
{
    (void)sensor;
    (void)value;
    CAMERA_LOGW(TAG"Unsupported");
    return -1;
}

static int set_gainceiling_dummy(sensor_t *sensor, gainceiling_t value)
{
    (void)sensor;
    (void)value;
    CAMERA_LOGW(TAG"Unsupported");
    return -1;
}

int ov2659_detect(int slv_addr, sensor_id_t *id)
{
    if (!id) {
        return 0;
    }

    if (OV2659_SCCB_ADDR == slv_addr) {
        int ret = write_reg(slv_addr, OV2659_REG_SOFTWARE_RESET, 0x01);
        if (ret != 0) {
            return 0;
        }
        CAMERA_DELAY_MS(2);

        int high = read_reg(slv_addr, OV2659_REG_CHIP_ID_HIGH);
        int low = read_reg(slv_addr, OV2659_REG_CHIP_ID_LOW);
        uint16_t pid = ((uint16_t)(high & 0xff) << 8) | (low & 0xff);

        if (OV2659_PID == pid) {
            id->PID = pid;
            id->VER = low & 0xff;
            return pid;
        }
        CAMERA_LOGI(TAG"Mismatch PID=0x%x", pid);
    }

    return 0;
}

int ov2659_init(sensor_t *sensor)
{
    sensor->init_status = init_status;
    sensor->reset = reset;
    sensor->start = start;
    sensor->stop = stop;
    sensor->set_pixformat = set_pixformat;
    sensor->get_pixformat = get_pixformat;
    sensor->set_contrast = set_dummy;
    sensor->set_brightness = set_dummy;
    sensor->set_saturation = set_dummy;
    sensor->set_sharpness = set_dummy;
    sensor->set_denoise = set_dummy;
    sensor->set_gainceiling = set_gainceiling_dummy;
    sensor->set_quality = set_dummy;
    sensor->set_colorbar = set_colorbar;
    sensor->set_whitebal = set_dummy;
    sensor->set_gain_ctrl = set_dummy;
    sensor->set_exposure_ctrl = set_dummy;
    sensor->set_hmirror = set_hmirror;
    sensor->set_vflip = set_vflip;
    sensor->set_window = set_window;
    sensor->get_window = get_window;

    sensor->set_aec2 = set_dummy;
    sensor->set_awb_gain = set_dummy;
    sensor->set_agc_gain = set_dummy;
    sensor->set_aec_value = set_dummy;
    sensor->set_special_effect = set_dummy;
    sensor->set_wb_mode = set_dummy;
    sensor->set_ae_level = set_dummy;
    sensor->set_dcw = set_dummy;
    sensor->set_bpc = set_dummy;
    sensor->set_wpc = set_dummy;
    sensor->set_raw_gma = set_dummy;
    sensor->set_lenc = set_dummy;

    sensor->get_reg = get_reg;
    sensor->set_reg = set_reg;
    sensor->set_res_raw = NULL;
    sensor->set_pll = NULL;
    sensor->set_xclk = NULL;

    CAMERA_LOGD(TAG"OV2659 Attached");
    return 0;
}
