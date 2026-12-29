#pragma once

#include <lvgl.h>

class NewsFeedScreen {
public:
    /** @brief 创建今日头条首屏（信息流 + 文章页）。 */
    static lv_obj_t* Create();
};
