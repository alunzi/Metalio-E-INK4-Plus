#pragma once

#include <lvgl.h>

/**
 * @brief 绘制统一的封面轮廓，在 470 上只为实际封面启用遮罩。
 * @param has_cover 当前外框中是否显示封面图片
 */
void StyleBookCoverFrame(lv_obj_t* obj, bool has_cover);

/**
 * @brief 四角统一圆角的封面外框（原生 LVGL radius + border + clip_corner，不使用位图遮罩/自绘圆弧）。
 * 用于阅读首页改版；调用方需自行设置 pad_all 控制封面内缩。
 */
void StyleBookCoverRoundedFrame(lv_obj_t* obj, int radius, int border_w);
