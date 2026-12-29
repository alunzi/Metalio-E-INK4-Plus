#pragma once

#include <cstdint>

// 今日头条阅读显示偏好：字号档位与行距档位，保存在 NVS "news" 命名空间。
// 字号档位对应像素值见 kNewsFontSizes；>30 档位使用 SD 卡 TTF，缺字体时由字体层回退内置 30 号。
// 翻页固定为整页（每页一屏全新内容），步幅不再由用户设置。
static constexpr int kNewsFontLevelCount = 4;
static constexpr int kNewsLineLevelCount = 3;
extern const int kNewsFontSizes[kNewsFontLevelCount];
extern const int kNewsLineSpaces[kNewsLineLevelCount];

struct NewsDisplayPrefs {
    uint8_t font_level = 1;  // 0 小 25 / 1 标准 30 / 2 大 35 / 3 特大 40
    uint8_t line_level = 1;  // 0 紧凑 / 1 标准 / 2 宽松
};

/** @brief 读取缓存偏好；首次调用从 NVS 加载，非法值钳制到有效档位。 */
const NewsDisplayPrefs& NewsPrefsGet();

/** @brief 设置字号档位并保存（仅实际变化时提交）。 */
void NewsPrefsSetFontLevel(int level);

/** @brief 设置行距档位并保存（仅实际变化时提交）。 */
void NewsPrefsSetLineLevel(int level);

/** @brief 当前字号档位对应的正文像素字号。 */
int NewsPrefsFontPx();

/** @brief 当前行距档位对应的额外行间距（像素）。 */
int NewsPrefsLineSpace();
