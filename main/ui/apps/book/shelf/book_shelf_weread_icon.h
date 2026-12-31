#pragma once

// 微信读书书架状态图标：A1 透明蒙版，由设计稿 SVG 离线栅格化生成。
// 每个状态由「白色轮廓层 + 黑色图形层」两张蒙版叠加，兼容深浅封面。
// 大号 34x29 用于网格 / 列表；小号 30x25 用于详情 Sheet 状态行。
#include <lvgl.h>

static const uint8_t kWereadCloudHaloLargePixels[] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,254,0,0,0,7,255,128,
    0,0,15,255,192,0,0,31,255,224,0,0,63,255,240,0,0,127,255,248,0,1,255,255,
    248,0,7,255,255,252,0,15,255,255,254,0,31,255,255,255,0,63,255,255,255,192,63,255,
    255,255,192,127,255,255,255,192,127,255,255,255,192,127,255,255,255,192,127,255,255,255,192,127,
    255,255,255,192,127,255,255,255,192,127,255,255,255,192,63,255,255,255,192,63,255,255,255,192,
    31,255,255,255,192,15,255,255,255,128,3,255,255,255,0,0,127,255,240,0,0,0,0,0,
    0,
};

static const lv_image_dsc_t* WereadIconCloudHaloLarge() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 34;
        d.header.h = 29;
        d.header.stride = 5;
        d.data_size = sizeof(kWereadCloudHaloLargePixels);
        d.data = kWereadCloudHaloLargePixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kWereadCloudDownLargePixels[] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,254,0,0,0,7,255,128,
    0,0,15,255,192,0,0,31,3,224,0,0,60,0,240,0,0,120,0,120,0,1,240,0,
    56,0,7,224,48,28,0,15,224,56,30,0,30,0,56,31,0,60,0,56,15,192,56,1,
    50,3,192,112,3,255,1,192,112,1,255,0,192,112,1,254,0,64,112,0,252,0,64,112,
    0,120,0,64,112,0,0,0,64,120,0,0,0,192,56,0,0,0,192,60,0,0,1,192,
    31,128,0,15,192,15,255,255,255,128,3,255,255,255,0,0,127,255,240,0,0,0,0,0,
    0,
};

static const lv_image_dsc_t* WereadIconCloudDownLarge() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 34;
        d.header.h = 29;
        d.header.stride = 5;
        d.data_size = sizeof(kWereadCloudDownLargePixels);
        d.data = kWereadCloudDownLargePixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kWereadCloudCheckLargePixels[] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,120,0,
    0,0,3,255,0,0,0,7,255,128,0,0,15,255,192,0,0,31,255,224,0,0,63,255,
    240,0,0,127,255,240,0,3,255,254,56,0,7,255,252,56,0,15,255,248,126,0,31,252,
    240,255,128,31,248,97,255,128,63,252,3,255,192,63,254,7,255,192,63,255,15,255,192,63,
    255,159,255,192,63,255,255,255,192,31,255,255,255,192,31,255,255,255,192,15,255,255,255,128,
    7,255,255,255,0,1,255,255,254,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,
};

static const lv_image_dsc_t* WereadIconCloudCheckLarge() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 34;
        d.header.h = 29;
        d.header.stride = 5;
        d.data_size = sizeof(kWereadCloudCheckLargePixels);
        d.data = kWereadCloudCheckLargePixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kWereadCloudHaloSmallPixels[] = {
    0,0,0,0,0,0,0,0,0,1,224,0,0,15,252,0,0,31,254,0,0,127,255,0,
    0,127,255,128,0,255,255,192,7,255,255,192,15,255,255,224,31,255,255,240,63,255,255,248,
    127,255,255,252,127,255,255,252,127,255,255,252,127,255,255,252,127,255,255,252,127,255,255,252,
    127,255,255,252,63,255,255,252,63,255,255,252,31,255,255,252,15,255,255,248,3,255,255,224,
    0,0,0,0,
};

static const lv_image_dsc_t* WereadIconCloudHaloSmall() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 30;
        d.header.h = 25;
        d.header.stride = 4;
        d.data_size = sizeof(kWereadCloudHaloSmallPixels);
        d.data = kWereadCloudHaloSmallPixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kWereadCloudDownSmallPixels[] = {
    0,0,0,0,0,0,0,0,0,1,224,0,0,15,252,0,0,31,254,0,0,124,15,0,
    0,112,7,128,0,224,3,192,7,192,1,192,15,192,192,224,31,1,192,240,56,1,192,248,
    112,6,208,60,112,7,248,12,96,7,248,12,96,3,240,4,96,1,224,4,112,0,128,4,
    112,0,0,4,56,0,0,12,60,0,0,28,31,255,255,252,15,255,255,248,3,255,255,224,
    0,0,0,0,
};

static const lv_image_dsc_t* WereadIconCloudDownSmall() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 30;
        d.header.h = 25;
        d.header.stride = 4;
        d.data_size = sizeof(kWereadCloudDownSmallPixels);
        d.data = kWereadCloudDownSmallPixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kWereadCloudCheckSmallPixels[] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,7,248,0,0,31,252,0,
    0,63,254,0,0,127,255,0,0,127,255,128,3,255,251,128,15,255,241,192,31,255,227,224,
    31,243,199,248,63,241,143,248,63,248,31,252,63,252,63,252,63,254,127,252,63,255,255,252,
    63,255,255,252,31,255,255,252,15,255,255,248,7,255,255,240,1,255,255,192,0,0,0,0,
    0,0,0,0,
};

static const lv_image_dsc_t* WereadIconCloudCheckSmall() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 30;
        d.header.h = 25;
        d.header.stride = 4;
        d.data_size = sizeof(kWereadCloudCheckSmallPixels);
        d.data = kWereadCloudCheckSmallPixels;
        return d;
    }();
    return &icon;
}
