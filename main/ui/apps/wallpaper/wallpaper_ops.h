#pragma once

#include <lvgl.h>

/** @brief 勾选/取消关机壁纸 */
void OnWallpaperShutdownToggled(lv_event_t* e);

/** @brief 勾选/取消待机壁纸 */
void OnWallpaperStandbyToggled(lv_event_t* e);

/** @brief 勾选/取消阅读背景 */
void OnWallpaperReadingToggled(lv_event_t* e);

/** @brief 切换关机壁纸显示方式 */
void OnWallpaperShutdownModeClicked(lv_event_t* e);

/** @brief 切换待机壁纸显示方式 */
void OnWallpaperStandbyModeClicked(lv_event_t* e);

/** @brief 调度删除壁纸 */
void ScheduleDelete(int index);

/** @brief 删除按钮点击 */
void Wallpaper_OnDeleteClicked(lv_event_t* e);
