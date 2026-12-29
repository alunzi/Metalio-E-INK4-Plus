#pragma once

#include <lvgl.h>

/** @brief 为 lv_image 控件异步加载 HTTPS JPEG（L8 解码），完成后由 NewsImagePoll 挂接。 */
void NewsImageLoadAsync(lv_obj_t* image, const char* url, int max_w, int max_h);

/** @brief 在 UI 线程轮询已完成的图片并挂到控件；页面 update 周期调用。 */
void NewsImagePoll();

/** @brief 释放指定控件占用的图片槽位与像素缓冲（滚动复用前解除旧图）；不改变控件内容。 */
void NewsImageRelease(lv_obj_t* image);

/** @brief 取消全部在途请求并释放显示缓冲；页面卸载/重建前调用。 */
void NewsImageCancelAll();
