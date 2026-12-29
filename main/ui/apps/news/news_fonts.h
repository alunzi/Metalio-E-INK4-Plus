#pragma once

#include <lvgl.h>

// 今日头条阅读字体：25/30 使用内置 fontpack；更大字号使用 SD 卡 TTF（优先跟随系统字体选择），
// 无可用 TTF 时回退内置 30 号。标题字号 = 正文字号 + 4，均跟随当前档位。
struct NewsFontSet {
    const lv_font_t* title = nullptr;  // 文章/列表标题
    const lv_font_t* body = nullptr;   // 正文、摘要、元信息
    int body_px = 30;
    int line_space = 8;
    bool vector = false;  // 当前大字号是否成功使用 TTF
};

/** @brief 按正文字号与额外行距解析字体；旧字体保留到 NewsFontsCommit 关闭。 */
void NewsFontsApply(int body_px, int line_space);

/** @brief 取得当前字体集合（始终非空）。 */
const NewsFontSet& NewsFontsGet();

/** @brief 控件已切换到新字体后，关闭上一批被替换的 TTF 运行时。 */
void NewsFontsCommit();

/** @brief 离开页面时关闭当前及被替换的 TTF 运行时。 */
void NewsFontsRelease();
