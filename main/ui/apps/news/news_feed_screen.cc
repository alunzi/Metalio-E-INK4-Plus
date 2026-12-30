#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <esp_log.h>
#include "news_feed_screen.h"
#include "news_fonts.h"
#include "assets/lang_config.h"
#include "business/news/news_image.h"
#include "business/news/news_prefs.h"
#include "business/news/news_service.h"
#include "ui/application_ui.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"
#include <font_awesome.h>

LV_FONT_DECLARE(font_awesome_30_1);

static constexpr const char* kScreenName = "news";
static constexpr const char* kLogTag = "NewsFeed";
static constexpr uint32_t kManualRefreshSpacingMs = 3000;
static constexpr int kUpdateIntervalMs = 150;

// 虚拟列表参数：行高随字号动态计算（不小于 kRowMinH），滚动窗口内只保留 kRowPool 个行控件（复用）。
static constexpr lv_coord_t kRowMinH = 176;
static constexpr lv_coord_t kThumbW = 180;
static constexpr lv_coord_t kThumbH = 135;
static constexpr int kRowPool = 8;
static constexpr size_t kMaxViewItems = 160;  // 虚拟列表最多展示的条目（服务器默认 120）
static constexpr int kMaxChips = 12;
// 底部阅读进度条：I1 单色渲染下 LV_OPA_20 会被画成纯黑，不能用半透明浅色轨道；
// 改为“黑色描边胶囊 + 内部黑色实心填充”，在 1-bit 与灰度模式下都清晰可辨。
static constexpr lv_coord_t kProgressH = 8;
static constexpr lv_coord_t kProgressBorder = 2;
static constexpr lv_coord_t kProgressInner = kProgressH - 2 * kProgressBorder;
static constexpr lv_coord_t kProgressBottomMargin = 8;

struct RowUi {
    lv_obj_t* row = nullptr;
    lv_obj_t* img = nullptr;
    lv_obj_t* text_col = nullptr;
    lv_obj_t* title = nullptr;
    lv_obj_t* meta = nullptr;
    lv_obj_t* digest = nullptr;
};

struct ChipUi {
    lv_obj_t* box = nullptr;
    lv_obj_t* label = nullptr;
    int category = -1;
};

struct OptionUi {
    lv_obj_t* box = nullptr;
    lv_obj_t* label = nullptr;
    lv_obj_t* pill = nullptr;
};

struct NewsUiState {
    lv_obj_t* screen = nullptr;
    lv_obj_t* header = nullptr;
    lv_obj_t* title = nullptr;
    lv_obj_t* seg = nullptr;          // 页头刷新分段控件外框（更新 | 重新抓取）
    lv_obj_t* right_btn = nullptr;    // 左段：拉取最新索引
    lv_obj_t* right_icon = nullptr;
    lv_obj_t* right_lbl = nullptr;
    lv_obj_t* refetch_btn = nullptr;  // 右段：让 NAS 重新抓取
    lv_obj_t* refetch_lbl = nullptr;
    lv_obj_t* article_meta = nullptr; // 文章页显示来源·分类
    lv_obj_t* cat_bar = nullptr;
    lv_obj_t* scroller = nullptr;
    lv_obj_t* spacer = nullptr;
    RowUi rows[kRowPool];
    lv_obj_t* article = nullptr;
    lv_obj_t* empty = nullptr;
    lv_obj_t* empty_title = nullptr;
    lv_obj_t* empty_sub = nullptr;
    lv_obj_t* settings = nullptr;
    lv_obj_t* preview = nullptr;
    lv_obj_t* progress_track = nullptr;
    lv_obj_t* progress_fill = nullptr;
    OptionUi font_opts[kNewsFontLevelCount];
    OptionUi line_opts[kNewsLineLevelCount];
    ChipUi chips[kMaxChips];
};

static NewsUiState s_ui;
static UiPageLifecycle s_page;
static bool s_alive = false;
static int s_view = 0;          // 0 列表 1 文章
static int s_category = -1;     // -1 全部，否则 categories 下标
static int s_chip_count = 0;
static uint16_t s_view_ids[kNewsMaxIndexItems];
static size_t s_view_count = 0;
static int s_row_base = -2;     // 当前 pool 绑定的起始行；-2 强制重绑
static lv_coord_t s_row_h = kRowMinH;
static lv_coord_t s_article_gap = 14;
static lv_coord_t s_feed_view_h = 0;    // 列表可视区域高度（不含底部进度条）
static lv_coord_t s_article_view_h = 0; // 文章可视区域高度
static lv_coord_t s_list_page_rows = 1; // 列表每页显示条数（整页翻页）
static bool s_settings_open = false;
static uint32_t s_index_rev = 0;
static bool s_index_ready = false;
static lv_coord_t s_content_w = 0;
static lv_coord_t s_feed_scroll_y = 0;
static NewsRequest s_request;
static bool s_refreshing = false;
static NewsRefetchPtr s_refetch_req;
static bool s_refetching = false;
static char s_error[80] = {};
static char s_right_text[96] = {};
static uint32_t s_last_manual_refresh = 0;

static char s_article_id[20] = {};
static NewsArticlePtr s_article_req;
static bool s_article_loading = false;
static bool s_article_ready = false;
static char s_article_error[80] = {};
static NewsItem s_article_item;
static bool s_article_measure_pending = false;  // 首帧渲染后延迟复测一次分页（等 LVGL 完成布局）
static uint32_t s_article_measure_at = 0;
static int s_last_progress_idx = -1;
static int s_last_progress_total = -1;

static bool IsZh() {
    return std::strcmp(LangCode, "zh-CN") == 0;
}

// 页头/弹层等界面外壳使用固定字号；正文与列表内容跟随阅读设置。
static const lv_font_t* TitleFont() {
    return ScreenListTitleFont();
}

static const lv_font_t* ContentTitleFont() {
    const auto& fonts = NewsFontsGet();
    return fonts.title != nullptr ? fonts.title : ScreenListTitleFont();
}

static const lv_font_t* BodyFont() {
    const auto& fonts = NewsFontsGet();
    return fonts.body != nullptr ? fonts.body : UiFont(UiFontRole::Body);
}

static const lv_font_t* EmphasisFont() {
    return UiFont(UiFontRole::CaptionEmphasis);
}

static lv_coord_t LineSpace() {
    return static_cast<lv_coord_t>(NewsFontsGet().line_space);
}

static lv_coord_t SideInset() {
    return ScreenPageInset(UiSx(16));
}

static void DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

static lv_obj_t* CreateColumn(lv_obj_t* parent, lv_coord_t row_gap = 8) {
    lv_obj_t* col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_width(col, lv_pct(100));
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, row_gap, 0);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    DisableScroll(col);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);
    return col;
}

static lv_obj_t* CreateRow(lv_obj_t* parent, lv_coord_t col_gap = 12) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, col_gap, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    DisableScroll(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static lv_obj_t* MakeLabel(lv_obj_t* parent, const char* text, const lv_font_t* font, bool wrap,
                           lv_coord_t line_space = 6) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_set_width(label, lv_pct(100));
    if (wrap) {
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_line_space(label, line_space, 0);
    } else {
        lv_obj_set_height(label, font->line_height + 4);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    }
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static void MakeHairline(lv_obj_t* parent) {
    lv_obj_t* line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_width(line, lv_pct(100));
    lv_obj_set_height(line, 2);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_20, 0);
    DisableScroll(line);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
}

static void FormatStamp(const std::string& iso, char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return;
    }
    if (iso.size() >= 16 && iso[10] == 'T') {
        std::snprintf(out, size, "%.2s-%.2s %.2s:%.2s", iso.c_str() + 5, iso.c_str() + 8, iso.c_str() + 11,
                      iso.c_str() + 14);
        return;
    }
    std::snprintf(out, size, "%s", iso.empty() ? "" : iso.c_str());
}

static void FormatHhmm(const char* iso, char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return;
    }
    out[0] = '\0';
    if (iso != nullptr && std::strlen(iso) >= 16 && iso[10] == 'T') {
        std::snprintf(out, size, "%.2s:%.2s", iso + 11, iso + 14);
    }
}

static lv_obj_t* CreateImagePlaceholder(lv_obj_t* parent, const NewsImage& image, lv_coord_t width,
                                        lv_coord_t height) {
    lv_obj_t* img = lv_image_create(parent);
    lv_obj_set_size(img, width, height);
    lv_obj_set_style_radius(img, 12, 0);
    lv_obj_set_style_clip_corner(img, true, 0);
    lv_obj_set_style_bg_color(img, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(img, LV_OPA_10, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    EpdSetContentRole(img, EpdContentRole::Photo);
    NewsImageLoadAsync(img, image.url.c_str(), width, height);
    return img;
}

static lv_coord_t ScaledImageHeight(const NewsImage& image, lv_coord_t width) {
    if (image.w > 0 && image.h > 0) {
        const int height = static_cast<int>(static_cast<int64_t>(width) * image.h / image.w);
        return static_cast<lv_coord_t>(std::clamp(height, 120, static_cast<int>(width)));
    }
    return static_cast<lv_coord_t>(width * 9 / 16);
}

static lv_obj_t* MakePillButton(lv_obj_t* parent, const char* text, lv_event_cb_t callback) {
    lv_obj_t* button = lv_obj_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, 220, 64);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    DisableScroll(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* label = lv_label_create(button);
    lv_obj_set_style_text_font(label, BodyFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return button;
}

static const NewsIndexItem* FindIndexItem(const char* id) {
    if (id == nullptr || id[0] == '\0') {
        return nullptr;
    }
    auto index = NewsIndexSnapshot();
    if (index == nullptr) {
        return nullptr;
    }
    for (uint16_t i = 0; i < index->count; ++i) {
        if (std::strcmp(index->items[i].id, id) == 0) {
            return &index->items[i];
        }
    }
    return nullptr;
}

static void StartRefresh(bool manual);
static void ShowFeedView();
static void ShowArticleView();
static void OpenArticle(int view_pos);
static void UpdateRowWindow(bool force);
static void UpdateEmptyState();
static void RenderArticle();
static void UpdateHeader();
static void UpdateRowStyles();
static void ComputeRowHeight();
static void ApplyDisplayPrefs();
static void RefreshSettingsStyles();
static void CloseSettings();

// ------------------------------ paging helpers ------------------------------

static void JumpToY(lv_obj_t* obj, lv_coord_t y) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_scroll_to_y(obj, y, LV_ANIM_OFF);
}

// 列表按整页翻动：内容总高 = (页数-1) × 页步长 + 一屏高度，
// 保证每一页（含最后一页）都能严格滚到页首对齐，底部不足一屏的部分自然留白，不会被最大滚动距离钳回页面底部。
static lv_coord_t FeedSpacerHeight() {
    if (s_view_count == 0) {
        return 1;
    }
    const int rows = std::max<int>(1, s_list_page_rows);
    const int pages = (static_cast<int>(s_view_count) + rows - 1) / rows;
    const int stride = rows * static_cast<int>(s_row_h);
    const int view_h = std::max(stride, static_cast<int>(s_feed_view_h));
    return static_cast<lv_coord_t>(static_cast<int64_t>(pages - 1) * stride + view_h);
}

// ------------------------------ article pages / progress ------------------------------
// 阅读页按内容行分页：每页从整行/整块边界开始，一屏放不下的第一行/块归入下一页，
// 页与页首尾相接、不重叠、不截断文字，每页都从顶部整行开始阅读。

struct ArticleRow {
    lv_coord_t top = 0;
    lv_coord_t bottom = 0;
};

static void CollectArticleRows(lv_obj_t* obj, const lv_area_t& view_area, int scroll, std::vector<ArticleRow>& rows) {
    const uint32_t count = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < count; ++i) {
        lv_obj_t* child = lv_obj_get_child(obj, i);
        if (child == nullptr || lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        if (lv_obj_get_child_count(child) > 0) {
            CollectArticleRows(child, view_area, scroll, rows);
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(child, &a);
        const int top = a.y1 - view_area.y1 + scroll;
        const int bottom = a.y2 - view_area.y1 + scroll + 1;
        if (lv_obj_check_type(child, &lv_label_class)) {
            const lv_font_t* font = lv_obj_get_style_text_font(child, LV_PART_MAIN);
            const int lh = font != nullptr ? std::max<int>(1, font->line_height)
                                           : std::max<int>(1, BodyFont()->line_height);
            int ls = static_cast<int>(lv_obj_get_style_text_line_space(child, LV_PART_MAIN));
            if (ls < 0) {
                ls = 0;
            }
            const int pitch = std::max<int>(1, lh + ls);
            for (int line_top = top; line_top + lh <= bottom; line_top += pitch) {
                rows.push_back({static_cast<lv_coord_t>(line_top),
                                static_cast<lv_coord_t>(std::min(line_top + lh, bottom))});
            }
        } else if (lv_obj_get_width(child) * 2 >= s_content_w) {
            // 图片、分割线等整宽块整体参与分页；标题竖条等窄装饰不参与。
            rows.push_back({static_cast<lv_coord_t>(top), static_cast<lv_coord_t>(bottom)});
        }
    }
}

// LVGL 的换行标签创建后要等布局完成回调（LV_EVENT_UPDATE_LAYOUT_COMPLETED）重算文本尺寸，
// 并再次标脏父布局；只调用一两次 update_layout 在部分场景下（尤其是纯文字长文）仍可能读到
// 按单行算的旧高度，导致整篇被误判成 1 页、进度条直接 100%。
// 这里反复标脏列容器并比较高度，直到高度稳定（通常多跑一两轮即可）。
static void EnsureArticleLayout(lv_obj_t* view) {
    lv_obj_t* col = lv_obj_get_child(view, 0);
    lv_obj_update_layout(view);
    if (col == nullptr) {
        return;
    }
    lv_coord_t prev = lv_obj_get_height(col);
    for (int i = 0; i < 4; ++i) {
        lv_obj_mark_layout_as_dirty(col);
        lv_obj_update_layout(view);
        const lv_coord_t now = lv_obj_get_height(col);
        if (now == prev && now > 0) {
            break;
        }
        prev = now;
    }
}

// 按直接子项实测高度累加列内容高度（含内边距与行距），不依赖列容器自身可能滞后的缓存高度。
static int ColumnStackHeight(lv_obj_t* col) {
    int total = static_cast<int>(lv_obj_get_style_pad_top(col, LV_PART_MAIN));
    const int row_gap = static_cast<int>(lv_obj_get_style_pad_row(col, LV_PART_MAIN));
    const uint32_t count = lv_obj_get_child_count(col);
    int visible = 0;
    for (uint32_t i = 0; i < count; ++i) {
        lv_obj_t* child = lv_obj_get_child(col, i);
        if (child == nullptr || lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        total += static_cast<int>(lv_obj_get_height(child));
        ++visible;
    }
    if (visible > 1) {
        total += (visible - 1) * row_gap;
    }
    total += static_cast<int>(lv_obj_get_style_pad_bottom(col, LV_PART_MAIN));
    return total;
}

static void BuildArticlePages(lv_obj_t* view, std::vector<lv_coord_t>& starts) {
    starts.clear();
    starts.push_back(0);
    if (view == nullptr) {
        return;
    }
    EnsureArticleLayout(view);
    const int view_h = static_cast<int>(lv_obj_get_height(view));
    lv_obj_t* col = lv_obj_get_child(view, 0);
    if (view_h <= 0 || col == nullptr) {
        return;
    }
    const int cur = static_cast<int>(lv_obj_get_scroll_y(view));
    const int pad_bottom = std::max<int>(0, lv_obj_get_style_pad_bottom(col, LV_PART_MAIN));
    const int col_content = std::max<int>(0, static_cast<int>(lv_obj_get_height(col)) - pad_bottom);
    const int stacked = std::max<int>(0, ColumnStackHeight(col) - pad_bottom);
    const int content_h = std::max(col_content, stacked);
    const int max_scroll = std::max(0, content_h - view_h);
    if (max_scroll <= 0) {
        ESP_LOGD(kLogTag, "article pages single view_h=%d col=%d stacked=%d pad=%d",
                 view_h, static_cast<int>(lv_obj_get_height(col)), stacked, pad_bottom);
        if (pad_bottom != 0) {
            lv_obj_set_style_pad_bottom(col, 0, 0);
        }
        return;
    }
    lv_area_t view_area;
    lv_obj_get_coords(view, &view_area);
    std::vector<ArticleRow> rows;
    rows.reserve(256);
    CollectArticleRows(col, view_area, cur, rows);
    std::stable_sort(rows.begin(), rows.end(), [](const ArticleRow& a, const ArticleRow& b) { return a.top < b.top; });

    int page_start = 0;
    while (page_start < max_scroll) {
        const int limit = page_start + view_h;
        int next = -1;
        for (const auto& row : rows) {
            if (row.top < page_start || row.bottom <= limit) {
                continue;
            }
            next = row.top;
            break;
        }
        if (next <= page_start) {
            next = page_start + view_h;
        }
        if (next >= content_h) {
            break;
        }
        starts.push_back(static_cast<lv_coord_t>(next));
        page_start = next;
    }

    // 尾部补白：把内容高度补到“最后一页页首 + 一屏”，最后一页不足一屏时顶部对齐、底部留白，
    // 翻页（JumpToY）不再被最大滚动距离钳回底部，页数/进度索引也保持稳定。
    const int last_start = static_cast<int>(starts.back());
    const int desired_max_scroll = std::max(max_scroll, last_start);
    const lv_coord_t extra = static_cast<lv_coord_t>(desired_max_scroll - max_scroll);
    if (static_cast<lv_coord_t>(pad_bottom) != extra) {
        lv_obj_set_style_pad_bottom(col, extra, 0);
    }
    ESP_LOGD(kLogTag, "article pages view_h=%d col=%d stacked=%d content=%d rows=%u pages=%u extra=%d",
             view_h, static_cast<int>(lv_obj_get_height(col)), stacked, content_h,
             static_cast<unsigned>(rows.size()), static_cast<unsigned>(starts.size()), static_cast<int>(extra));
}

static int FindPageIndex(const std::vector<lv_coord_t>& starts, int cur) {
    int best = 0;
    int best_diff = 1 << 30;
    for (size_t i = 0; i < starts.size(); ++i) {
        const int diff = std::abs(static_cast<int>(starts[i]) - cur);
        if (diff < best_diff) {
            best = static_cast<int>(i);
            best_diff = diff;
        }
    }
    return best;
}

// 底部进度条：按“当前页 / 总页数”填充；列表在空态时隐藏，文章在未就绪时隐藏。
static void UpdateProgress() {
    if (s_ui.progress_track == nullptr || s_ui.progress_fill == nullptr) {
        return;
    }
    int permille = 0;
    bool visible = true;
    if (s_view == 1) {
        if (!s_article_ready || s_ui.article == nullptr || lv_obj_has_flag(s_ui.article, LV_OBJ_FLAG_HIDDEN)) {
            visible = false;
        } else {
            std::vector<lv_coord_t> starts;
            BuildArticlePages(s_ui.article, starts);
            const int cur = static_cast<int>(lv_obj_get_scroll_y(s_ui.article));
            const int idx = FindPageIndex(starts, cur);
            const int total = std::max<int>(1, static_cast<int>(starts.size()));
            permille = (idx + 1) * 1000 / total;
            if (idx != s_last_progress_idx || total != s_last_progress_total) {
                s_last_progress_idx = idx;
                s_last_progress_total = total;
                ESP_LOGI(kLogTag, "article progress %d/%d", idx + 1, total);
            }
        }
    } else {
        const int rows = std::max<int>(1, s_list_page_rows);
        const int pages = s_view_count > 0 ? (static_cast<int>(s_view_count) + rows - 1) / rows : 0;
        if (pages <= 0 || s_ui.scroller == nullptr || lv_obj_has_flag(s_ui.scroller, LV_OBJ_FLAG_HIDDEN)) {
            visible = false;
        } else {
            const int cur = static_cast<int>(lv_obj_get_scroll_y(s_ui.scroller));
            const int stride = std::max<int>(1, rows * static_cast<int>(s_row_h));
            const int page = std::clamp((cur + stride / 2) / stride, 0, pages - 1);
            permille = (page + 1) * 1000 / pages;
        }
    }
    if (!visible) {
        lv_obj_add_flag(s_ui.progress_track, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_clear_flag(s_ui.progress_track, LV_OBJ_FLAG_HIDDEN);
    permille = std::clamp(permille, 0, 1000);
    const lv_coord_t inner_w = std::max<lv_coord_t>(1, s_content_w - 2 * kProgressBorder);
    lv_coord_t w = static_cast<lv_coord_t>(static_cast<int64_t>(inner_w) * permille / 1000);
    if (permille > 0) {
        w = std::max<lv_coord_t>(w, kProgressInner);
    }
    lv_obj_set_width(s_ui.progress_fill, w);
}

// ------------------------------ category bar ------------------------------

static void RefreshChipStyles() {
    for (int i = 0; i < s_chip_count; ++i) {
        ChipUi& chip = s_ui.chips[i];
        if (chip.box == nullptr) {
            continue;
        }
        const bool selected = chip.category == s_category;
        lv_obj_set_style_bg_opa(chip.box, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(chip.label, selected ? UiColorBackground() : UiColorForeground(), 0);
    }
}

static void SelectCategory(int category);

static void OnChipClicked(lv_event_t* e) {
    if (s_view != 0) {
        return;
    }
    const int category = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    SelectCategory(category);
}

static void AddChip(int category, const char* text) {
    if (s_chip_count >= kMaxChips || s_ui.cat_bar == nullptr) {
        return;
    }
    lv_obj_t* box = lv_obj_create(s_ui.cat_bar);
    lv_obj_remove_style_all(box);
    lv_obj_set_height(box, UiSy(36));
    lv_obj_set_width(box, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(box, 12, 0);
    lv_obj_set_style_bg_color(box, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    DisableScroll(box);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(box);
    lv_obj_add_event_cb(box, OnChipClicked, LV_EVENT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(category)));
    lv_obj_t* label = lv_label_create(box);
    lv_obj_set_style_text_font(label, BodyFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    s_ui.chips[s_chip_count].box = box;
    s_ui.chips[s_chip_count].label = label;
    s_ui.chips[s_chip_count].category = category;
    ++s_chip_count;
}

static void BuildCategoryBar() {
    if (s_ui.cat_bar == nullptr) {
        return;
    }
    lv_obj_clean(s_ui.cat_bar);
    s_chip_count = 0;
    auto index = NewsIndexSnapshot();
    if (index == nullptr || s_category >= static_cast<int>(index->category_count)) {
        s_category = -1;
    }
    AddChip(-1, IsZh() ? "全部" : "All");
    if (index != nullptr) {
        for (uint8_t i = 0; i < index->category_count && s_chip_count < kMaxChips; ++i) {
            AddChip(static_cast<int>(i), index->categories[i].name);
        }
    }
    RefreshChipStyles();
}

static void ScrollChipIntoView() {
    for (int i = 0; i < s_chip_count; ++i) {
        if (s_ui.chips[i].category == s_category && s_ui.chips[i].box != nullptr) {
            lv_obj_scroll_to_view(s_ui.chips[i].box, LV_ANIM_OFF);
            break;
        }
    }
}

static void BuildView() {
    auto index = NewsIndexSnapshot();
    s_view_count = 0;
    if (index != nullptr) {
        const int limit = static_cast<int>(index->category_count);
        if (s_category >= limit) {
            s_category = -1;
        }
        s_view_count = NewsBuildView(*index, s_category, s_view_ids, kMaxViewItems);
    } else {
        s_category = -1;
    }
    if (s_ui.spacer != nullptr) {
        lv_obj_set_height(s_ui.spacer, FeedSpacerHeight());
    }
    s_row_base = -2;
    UpdateProgress();
}

static void ComputeRowHeight() {
    const auto* tf = ContentTitleFont();
    const auto* bf = BodyFont();
    const int title_h = static_cast<int>(tf->line_height) * 2 + static_cast<int>(LineSpace()) + 2;
    const int line_h = static_cast<int>(bf->line_height) + 2;
    const int computed = 8 + title_h + 3 + line_h + 3 + line_h + 8;
    int row_h = std::max<int>(kRowMinH, computed);
    int rows = 1;
    if (s_feed_view_h > 0) {
        // 整页翻动：每页按整条显示，行高轻微拉伸到刚好铺满一页，避免页底留下半条空行。
        rows = std::max<int>(1, static_cast<int>(s_feed_view_h) / row_h);
        const int stretched = static_cast<int>(s_feed_view_h) / rows;
        if (stretched > row_h) {
            row_h = stretched;
        }
    }
    s_row_h = static_cast<lv_coord_t>(row_h);
    s_list_page_rows = static_cast<lv_coord_t>(rows);
    s_article_gap = static_cast<lv_coord_t>(14 + NewsFontsGet().line_space);
}

static void UpdateRowStyles() {
    const auto* tf = ContentTitleFont();
    const auto* bf = BodyFont();
    const lv_coord_t line_space = LineSpace();
    const lv_coord_t title_h = static_cast<lv_coord_t>(tf->line_height * 2 + line_space + 2);
    const lv_coord_t line_h = static_cast<lv_coord_t>(bf->line_height + 2);
    for (int slot = 0; slot < kRowPool; ++slot) {
        RowUi& r = s_ui.rows[slot];
        if (r.row == nullptr) {
            continue;
        }
        lv_obj_set_size(r.row, s_content_w, s_row_h);
        lv_obj_set_pos(r.img, 0, (s_row_h - kThumbH) / 2);
        lv_obj_set_size(r.text_col, s_content_w, s_row_h - 16);
        lv_obj_set_style_text_font(r.title, tf, 0);
        lv_obj_set_height(r.title, title_h);
        lv_obj_set_style_text_line_space(r.title, line_space, 0);
        lv_obj_set_style_text_font(r.meta, bf, 0);
        lv_obj_set_height(r.meta, line_h);
        lv_obj_set_style_text_line_space(r.meta, line_space, 0);
        lv_obj_set_style_text_font(r.digest, bf, 0);
        lv_obj_set_height(r.digest, line_h);
        lv_obj_set_style_text_line_space(r.digest, line_space, 0);
    }
}

static void SelectCategory(int category) {
    if (s_ui.scroller == nullptr) {
        return;
    }
    s_category = category;
    auto index = NewsIndexSnapshot();
    if (index != nullptr && s_category >= static_cast<int>(index->category_count)) {
        s_category = -1;
    }
    RefreshChipStyles();
    ScrollChipIntoView();
    BuildView();
    UpdateEmptyState();
    if (s_ui.scroller != nullptr) {
        JumpToY(s_ui.scroller, 0);
    }
    s_feed_scroll_y = 0;
    UpdateRowWindow(true);
    UpdateProgress();
}

// ------------------------------ virtual list rows ------------------------------

static void UpdateEmptyState() {
    if (s_ui.empty == nullptr || s_ui.scroller == nullptr || s_view != 0) {
        return;
    }
    auto index = NewsIndexSnapshot();
    if (index != nullptr && s_view_count > 0) {
        if (s_ui.cat_bar != nullptr) {
            lv_obj_clear_flag(s_ui.cat_bar, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(s_ui.empty, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_ui.scroller, LV_OBJ_FLAG_HIDDEN);
        UpdateProgress();
        return;
    }
    if (s_ui.cat_bar != nullptr) {
        lv_obj_clear_flag(s_ui.cat_bar, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_flag(s_ui.scroller, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_ui.empty, LV_OBJ_FLAG_HIDDEN);
    char title[64] = {};
    char sub[160] = {};
    if (index == nullptr) {
        std::snprintf(title, sizeof(title), "%s", IsZh() ? "今日头条还没更新" : "No headlines yet");
        if (s_error[0] != '\0') {
            std::snprintf(sub, sizeof(sub), "%s", s_error);
        } else if (s_refreshing) {
            std::snprintf(sub, sizeof(sub), "%s", IsZh() ? "正在获取今日头条…" : "Loading headlines…");
        } else {
            std::snprintf(sub, sizeof(sub), "%s",
                          IsZh() ? "连接网络后点右上角刷新" : "Connect to network and tap Refresh");
        }
    } else {
        std::snprintf(title, sizeof(title), "%s", IsZh() ? "这个分类今天没有内容" : "Nothing in this category");
        std::snprintf(sub, sizeof(sub), "%s", IsZh() ? "换个分类或稍后刷新" : "Try another category or refresh later");
    }
    if (s_ui.empty_title != nullptr) {
        lv_label_set_text(s_ui.empty_title, title);
    }
    if (s_ui.empty_sub != nullptr) {
        lv_label_set_text(s_ui.empty_sub, sub);
    }
    UpdateProgress();
}

static void BindRow(int slot, int view_pos) {
    RowUi& r = s_ui.rows[slot];
    if (r.row == nullptr) {
        return;
    }
    auto index = NewsIndexSnapshot();
    if (index == nullptr || view_pos < 0 || static_cast<size_t>(view_pos) >= s_view_count) {
        lv_obj_set_pos(r.row, 0, 0);
        lv_obj_add_flag(r.row, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const uint16_t item_index = s_view_ids[view_pos];
    if (item_index >= index->count) {
        lv_obj_set_pos(r.row, 0, 0);
        lv_obj_add_flag(r.row, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const NewsIndexItem& item = index->items[item_index];
    lv_obj_clear_flag(r.row, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(r.row, 0, static_cast<lv_coord_t>(view_pos * s_row_h));

    lv_label_set_text(r.title, item.title);
    char meta[96] = {};
    char hhmm[8] = {};
    FormatHhmm(item.published_at, hhmm, sizeof(hhmm));
    if (hhmm[0] != '\0') {
        std::snprintf(meta, sizeof(meta), "%s · %s", item.source, hhmm);
    } else {
        std::snprintf(meta, sizeof(meta), "%s", item.source);
    }
    lv_label_set_text(r.meta, meta);
    lv_label_set_text(r.digest, item.digest);

    lv_coord_t text_x = 0;
    lv_coord_t text_w = s_content_w;
    if (item.thumb.Valid()) {
        lv_obj_clear_flag(r.img, LV_OBJ_FLAG_HIDDEN);
        text_x = kThumbW + 12;
        text_w = s_content_w - text_x;
        // 滚动中保留缩略图（同图已有槽位/在途请求会直接复用），避免松手后重新补图造成二次变化。
        NewsImageLoadAsync(r.img, item.thumb.url, kThumbW, kThumbH);
    } else {
        lv_obj_add_flag(r.img, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_pos(r.text_col, text_x, 8);
    lv_obj_set_width(r.text_col, text_w);
}

static void UpdateRowWindow(bool force) {
    if (s_ui.scroller == nullptr) {
        return;
    }
    int base = static_cast<int>(lv_obj_get_scroll_y(s_ui.scroller)) / static_cast<int>(s_row_h);
    if (base > 0) {
        --base;  // 向上预加载一行
    }
    if (s_view_count == 0) {
        base = 0;
    } else if (static_cast<size_t>(base) >= s_view_count) {
        base = static_cast<int>(s_view_count) - 1;
    }
    if (!force && base == s_row_base) {
        return;
    }
    s_row_base = base;
    for (int slot = 0; slot < kRowPool; ++slot) {
        BindRow(slot, base + slot);
    }
}

static void OnRowClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_SHORT_CLICKED) {
        return;
    }
    const int slot = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (s_row_base < 0) {
        return;
    }
    OpenArticle(s_row_base + slot);
}

// ------------------------------ article view ------------------------------

static void OnArticleRetryClicked(lv_event_t* e) {
    (void)e;
    if (s_article_id[0] == '\0' || s_article_loading) {
        return;
    }
    s_article_loading = true;
    s_article_error[0] = '\0';
    s_article_req = NewsArticleRequest(s_article_id);
    if (s_article_req == nullptr) {
        s_article_loading = false;
        std::snprintf(s_article_error, sizeof(s_article_error), "%s",
                      IsZh() ? "网络繁忙，稍后再试" : "Busy, try later");
    }
    RenderArticle();
}

static void RenderArticle() {
    if (s_ui.article == nullptr) {
        return;
    }
    NewsImageCancelAll();
    lv_obj_clean(s_ui.article);
    s_article_measure_pending = false;
    s_last_progress_idx = -1;
    s_last_progress_total = -1;
    const lv_coord_t content_w = s_content_w;

    if (s_article_ready) {
        const NewsItem& item = s_article_item;
        lv_obj_t* col = CreateColumn(s_ui.article, s_article_gap);
        lv_obj_set_width(col, content_w);
        MakeLabel(col, item.title.c_str(), ContentTitleFont(), true, LineSpace() + 2);

        char meta[128] = {};
        char stamp[24] = {};
        FormatStamp(item.published_at, stamp, sizeof(stamp));
        const int minutes = item.read_min > 0 ? item.read_min : 1;
        if (stamp[0] != '\0') {
            std::snprintf(meta, sizeof(meta), IsZh() ? "%s · 约 %d 分钟" : "%s · %d min read", stamp, minutes);
        } else {
            std::snprintf(meta, sizeof(meta), IsZh() ? "约 %d 分钟" : "%d min read", minutes);
        }
        MakeLabel(col, meta, BodyFont(), false);

        if (item.cover.Valid()) {
            const lv_coord_t h = ScaledImageHeight(item.cover, content_w);
            CreateImagePlaceholder(col, item.cover, content_w, h);
        }

        for (const auto& block : item.blocks) {
            switch (block.type) {
                case NewsBlockType::Paragraph: {
                    MakeLabel(col, block.text.c_str(), BodyFont(), true, LineSpace() + 2);
                    break;
                }
                case NewsBlockType::Heading: {
                    const auto* hf = ContentTitleFont();
                    lv_obj_t* row = CreateRow(col, 12);
                    lv_obj_t* bar = lv_obj_create(row);
                    lv_obj_remove_style_all(bar);
                    lv_obj_set_size(bar, 6, std::max<int>(24, hf->line_height - 10));
                    lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
                    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
                    lv_obj_set_style_radius(bar, 3, 0);
                    DisableScroll(bar);
                    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_t* label = lv_label_create(row);
                    lv_obj_set_style_text_font(label, hf, 0);
                    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
                    lv_obj_set_style_text_line_space(label, LineSpace(), 0);
                    lv_label_set_text(label, block.text.c_str());
                    lv_obj_set_flex_grow(label, 1);
                    lv_obj_set_height(label, LV_SIZE_CONTENT);
                    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
                    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
                    break;
                }
                case NewsBlockType::List: {
                    lv_obj_t* box = lv_obj_create(col);
                    lv_obj_remove_style_all(box);
                    lv_obj_set_width(box, lv_pct(100));
                    lv_obj_set_height(box, LV_SIZE_CONTENT);
                    lv_obj_set_style_border_width(box, 2, 0);
                    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
                    lv_obj_set_style_radius(box, 12, 0);
                    lv_obj_set_style_pad_all(box, 16, 0);
                    lv_obj_set_style_pad_row(box, 8 + LineSpace() / 2, 0);
                    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
                    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
                    DisableScroll(box);
                    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
                    MakeLabel(box, IsZh() ? "AI 划重点" : "Key points", EmphasisFont(), false);
                    for (const auto& entry : block.items) {
                        std::string line = std::string("· ") + entry;
                        MakeLabel(box, line.c_str(), BodyFont(), true, LineSpace());
                    }
                    break;
                }
                case NewsBlockType::Image: {
                    // 服务端把正文首图同时作为封面（cover）返回，这里跳过与封面同一 URL 的图块，避免同图出现两次。
                    if (item.cover.Valid() && block.image.url == item.cover.url) {
                        break;
                    }
                    const lv_coord_t h = ScaledImageHeight(block.image, content_w);
                    CreateImagePlaceholder(col, block.image, content_w, h);
                    if (!block.caption.empty()) {
                        lv_obj_t* cap = MakeLabel(col, block.caption.c_str(), BodyFont(), true, LineSpace());
                        lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_CENTER, 0);
                    }
                    break;
                }
                case NewsBlockType::Quote: {
                    lv_obj_t* box = lv_obj_create(col);
                    lv_obj_remove_style_all(box);
                    lv_obj_set_width(box, lv_pct(100));
                    lv_obj_set_height(box, LV_SIZE_CONTENT);
                    lv_obj_set_style_border_side(box, LV_BORDER_SIDE_LEFT, 0);
                    lv_obj_set_style_border_width(box, 4, 0);
                    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
                    lv_obj_set_style_pad_left(box, 14, 0);
                    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
                    DisableScroll(box);
                    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
                    MakeLabel(box, block.text.c_str(), BodyFont(), true, LineSpace() + 2);
                    break;
                }
            }
        }

        MakeHairline(col);
        char source[640] = {};
        if (!item.url.empty()) {
            std::snprintf(source, sizeof(source), IsZh() ? "来源：%s · 原文：%s" : "Source: %s · %s",
                          item.source.c_str(), item.url.c_str());
        } else {
            std::snprintf(source, sizeof(source), IsZh() ? "来源：%s" : "Source: %s", item.source.c_str());
        }
        MakeLabel(col, source, BodyFont(), false);
        UpdateProgress();
        // 首帧渲染时换行标签可能还在单行高度；等 LVGL 完成一次完整刷新/布局后再复测一次，
        // 避免纯文字长文被误判成 1 页（进度条 100%）。
        s_article_measure_pending = true;
        s_article_measure_at = lv_tick_get() + 200;
        return;
    }

    // 未就绪：先用索引项显示标题 + 状态
    const NewsIndexItem* entry = FindIndexItem(s_article_id);
    lv_obj_t* col = CreateColumn(s_ui.article, s_article_gap);
    lv_obj_set_width(col, content_w);
    if (entry != nullptr) {
        MakeLabel(col, entry->title, ContentTitleFont(), true, LineSpace() + 2);
        char meta[128] = {};
        char stamp[24] = {};
        FormatStamp(entry->published_at, stamp, sizeof(stamp));
        if (stamp[0] != '\0') {
            std::snprintf(meta, sizeof(meta), "%s · %s", entry->source, stamp);
        } else {
            std::snprintf(meta, sizeof(meta), "%s", entry->source);
        }
        MakeLabel(col, meta, BodyFont(), false);
    }
    const char* status =
        s_article_error[0] != '\0'
            ? s_article_error
            : (s_article_loading ? (IsZh() ? "正在加载正文…" : "Loading…")
                                 : (IsZh() ? "正文暂不可用" : "Article unavailable"));
    lv_obj_t* note = MakeLabel(col, status, BodyFont(), true, LineSpace() + 2);
    lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(note, 40, 0);
    if (s_article_error[0] != '\0') {
        MakePillButton(col, IsZh() ? "重试" : "Retry", OnArticleRetryClicked);
    }
    UpdateProgress();
}

static void ShowArticleView() {
    s_view = 1;
    if (s_ui.cat_bar != nullptr) {
        lv_obj_add_flag(s_ui.cat_bar, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.scroller != nullptr) {
        lv_obj_add_flag(s_ui.scroller, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.empty != nullptr) {
        lv_obj_add_flag(s_ui.empty, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.article != nullptr) {
        lv_obj_clear_flag(s_ui.article, LV_OBJ_FLAG_HIDDEN);
        JumpToY(s_ui.article, 0);
    }
    RenderArticle();
    UpdateHeader();
}

static void ShowFeedView() {
    s_view = 0;
    s_article_id[0] = '\0';
    s_article_req.reset();
    s_article_loading = false;
    s_article_ready = false;
    s_article_error[0] = '\0';
    s_article_item = NewsItem{};
    s_article_measure_pending = false;
    s_last_progress_idx = -1;
    s_last_progress_total = -1;
    NewsImageCancelAll();
    if (s_ui.article != nullptr) {
        lv_obj_add_flag(s_ui.article, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ui.cat_bar != nullptr) {
        lv_obj_clear_flag(s_ui.cat_bar, LV_OBJ_FLAG_HIDDEN);
    }
    s_row_base = -2;
    if (s_ui.scroller != nullptr) {
        lv_obj_clear_flag(s_ui.scroller, LV_OBJ_FLAG_HIDDEN);
        lv_obj_update_layout(s_ui.scroller);
        JumpToY(s_ui.scroller, s_feed_scroll_y);
    }
    UpdateRowWindow(true);
    UpdateEmptyState();
    UpdateHeader();
}

static void OpenArticle(int view_pos) {
    auto index = NewsIndexSnapshot();
    if (s_ui.scroller == nullptr || index == nullptr || view_pos < 0 ||
        static_cast<size_t>(view_pos) >= s_view_count) {
        return;
    }
    const uint16_t item_index = s_view_ids[view_pos];
    if (item_index >= index->count) {
        return;
    }
    const NewsIndexItem& entry = index->items[item_index];
    s_feed_scroll_y = static_cast<lv_coord_t>(lv_obj_get_scroll_y(s_ui.scroller));
    std::strncpy(s_article_id, entry.id, sizeof(s_article_id) - 1);
    s_article_id[sizeof(s_article_id) - 1] = '\0';
    s_article_loading = true;
    s_article_ready = false;
    s_article_error[0] = '\0';
    s_article_item = NewsItem{};
    s_article_req.reset();
    NewsImageCancelAll();
    s_article_req = NewsArticleRequest(s_article_id);
    if (s_article_req == nullptr) {
        s_article_loading = false;
        std::snprintf(s_article_error, sizeof(s_article_error), "%s",
                      IsZh() ? "网络繁忙，稍后再试" : "Busy, try later");
    }
    ShowArticleView();
}

// ------------------------------ reading settings ------------------------------
// iOS 分组卡片语言（对齐 ui-preview/pages/reader_set_spacing.html v16/v17）：
// 白底圆角 Sheet（r=24、2px 描边）+ 56px 圆形返回钮 + 居中 30px 粗体标题；
// 30px 小节标题 + 白底圆角卡片（r=18、行高 64、发丝线）+ 胶囊分段控件（选中黑底白字）。

static constexpr lv_coord_t kSettingsSheetH = 650;
static constexpr lv_coord_t kSettingsCardX = 24;
static constexpr lv_coord_t kSettingsCardW = 624;
static constexpr lv_coord_t kSettingsRowH = 64;
static constexpr lv_coord_t kSegOptionW = 78;
static constexpr lv_coord_t kSegOptionH = 30;

static lv_obj_t* MakeIosCard(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    DisableScroll(card);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
    return card;
}

static lv_obj_t* MakeSettingsRow(lv_obj_t* card, lv_coord_t y) {
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_size(row, kSettingsCardW, kSettingsRowH);
    lv_obj_set_style_pad_left(row, 28, 0);
    lv_obj_set_style_pad_right(row, 24, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    DisableScroll(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static lv_obj_t* MakeSegControl(lv_obj_t* parent, int count) {
    lv_obj_t* outer = lv_obj_create(parent);
    lv_obj_remove_style_all(outer);
    lv_obj_set_size(outer, static_cast<lv_coord_t>(count * kSegOptionW + 4), 40);
    lv_obj_set_style_border_width(outer, 2, 0);
    lv_obj_set_style_border_color(outer, UiColorForeground(), 0);
    lv_obj_set_style_radius(outer, 10, 0);
    lv_obj_set_style_bg_opa(outer, LV_OPA_TRANSP, 0);
    DisableScroll(outer);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_CLICKABLE);
    return outer;
}

static OptionUi MakeSegOption(lv_obj_t* parent, lv_coord_t x, const char* text, lv_event_cb_t cb, intptr_t data) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, 0);
    lv_obj_set_size(box, kSegOptionW, 36);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(box);
    lv_obj_add_event_cb(box, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(data));

    lv_obj_t* pill = lv_obj_create(box);
    lv_obj_remove_style_all(pill);
    lv_obj_set_pos(pill, 0, (36 - kSegOptionH) / 2);
    lv_obj_set_size(pill, kSegOptionW, kSegOptionH);
    lv_obj_set_style_radius(pill, 7, 0);
    lv_obj_set_style_bg_color(pill, UiColorForeground(), 0);
    DisableScroll(pill);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* label = lv_label_create(pill);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);

    OptionUi option;
    option.box = box;
    option.label = label;
    option.pill = pill;
    return option;
}

static void StyleSegOption(OptionUi& opt, bool selected) {
    if (opt.box == nullptr || opt.pill == nullptr || opt.label == nullptr) {
        return;
    }
    lv_obj_set_style_bg_opa(opt.pill, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(opt.label, selected ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_set_style_text_font(opt.label, UiFont(selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
}

static void RefreshSettingsStyles() {
    const auto& prefs = NewsPrefsGet();
    for (int i = 0; i < kNewsFontLevelCount; ++i) {
        StyleSegOption(s_ui.font_opts[i], i == prefs.font_level);
    }
    for (int i = 0; i < kNewsLineLevelCount; ++i) {
        StyleSegOption(s_ui.line_opts[i], i == prefs.line_level);
    }
}

static void ApplyDisplayPrefs() {
    NewsFontsApply(NewsPrefsFontPx(), NewsPrefsLineSpace());
    ComputeRowHeight();
    UpdateRowStyles();
    if (s_ui.spacer != nullptr) {
        lv_obj_set_height(s_ui.spacer, FeedSpacerHeight());
    }
    if (s_ui.preview != nullptr) {
        lv_obj_set_style_text_font(s_ui.preview, BodyFont(), 0);
        lv_obj_set_style_text_line_space(s_ui.preview, LineSpace(), 0);
    }
    if (s_view == 1) {
        RenderArticle();
        // 字号/行距变化后内容已重建：回到第一页顶部，避免沿用旧滚动位置落在半页/半行处。
        JumpToY(s_ui.article, 0);
    } else {
        // 隐藏的文章页仍引用旧字体，替换字号时一并清理，避免旧 TTF 释放后悬空引用。
        if (s_ui.article != nullptr) {
            lv_obj_clean(s_ui.article);
        }
        s_row_base = -2;
        UpdateRowWindow(true);
    }
    NewsFontsCommit();
    RefreshSettingsStyles();
    UpdateProgress();
    if (s_ui.settings != nullptr) {
        lv_obj_invalidate(s_ui.settings);
    }
}

static void OpenSettings() {
    if (s_ui.settings == nullptr || s_settings_open) {
        return;
    }
    s_settings_open = true;
    RefreshSettingsStyles();
    lv_obj_clear_flag(s_ui.settings, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.settings);
    lv_obj_invalidate(s_ui.settings);
}

static void CloseSettings() {
    if (s_ui.settings == nullptr || !s_settings_open) {
        return;
    }
    s_settings_open = false;
    lv_obj_add_flag(s_ui.settings, LV_OBJ_FLAG_HIDDEN);
    if (s_view == 0) {
        s_row_base = -2;
        UpdateRowWindow(true);
    } else if (s_ui.article != nullptr) {
        lv_obj_invalidate(s_ui.article);
    }
    lv_obj_invalidate(s_ui.screen);
}

// 侧边 AI 键短按（默认绑定 ReaderSettings）：新闻页打开 / 关闭阅读设置。
static bool OnBootClick() {
    if (!s_alive) {
        return false;
    }
    if (s_settings_open) {
        CloseSettings();
    } else {
        OpenSettings();
    }
    return true;
}

static void OnSettingsDoneClicked(lv_event_t* e) {
    (void)e;
    CloseSettings();
}

static void OnFontOptionClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    const int level = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (level == NewsPrefsGet().font_level) {
        return;
    }
    NewsPrefsSetFontLevel(level);
    ApplyDisplayPrefs();
}

static void OnLineOptionClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    const int level = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (level == NewsPrefsGet().line_level) {
        return;
    }
    NewsPrefsSetLineLevel(level);
    ApplyDisplayPrefs();
}

static void CreateSettingsPanel(lv_obj_t* scr) {
    const lv_coord_t panel_w = 672;
    const lv_coord_t panel_x = (LV_HOR_RES - panel_w) / 2;
    const lv_coord_t panel_y = LV_VER_RES - kSettingsSheetH;

    lv_obj_t* panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel, panel_x, panel_y);
    lv_obj_set_size(panel, panel_w, kSettingsSheetH);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_radius(panel, 24, 0);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    // 面板内起点不参与全局横滑导航：避免按面板按钮时被识别成横滑而提前松手/派发 vk_prev。
    lv_obj_add_flag(panel, kTouchUiOwnsHorizontalDrag);
    DisableScroll(panel);
    s_ui.settings = panel;

    // Header：圆形返回钮 + 居中 30px 粗体标题
    lv_obj_t* back = lv_obj_create(panel);
    lv_obj_remove_style_all(back);
    lv_obj_set_pos(back, 20, 16);
    lv_obj_set_size(back, 56, 56);
    lv_obj_set_style_bg_color(back, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(back, 2, 0);
    lv_obj_set_style_border_color(back, UiColorForeground(), 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    DisableScroll(back);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(back);
    lv_obj_add_event_cb(back, OnSettingsDoneClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* arrow = lv_label_create(back);
    lv_label_set_text(arrow, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(arrow, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(arrow, UiColorForeground(), 0);
    lv_obj_center(arrow);
    lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = lv_label_create(panel);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_label_set_text(title, IsZh() ? "阅读设置" : "Reading settings");
    lv_obj_set_width(title, 512);
    lv_obj_set_pos(title, (panel_w - 512) / 2, 24);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    auto add_section = [panel](lv_coord_t y, const char* text) {
        lv_obj_t* sec = lv_label_create(panel);
        lv_obj_set_style_text_font(sec, UiFont(UiFontRole::TitleEmphasis), 0);
        lv_obj_set_style_text_color(sec, UiColorForeground(), 0);
        lv_label_set_text(sec, text);
        lv_obj_set_pos(sec, 44, y);
        lv_obj_clear_flag(sec, LV_OBJ_FLAG_CLICKABLE);
    };

    // 预览
    add_section(108, IsZh() ? "预览" : "Preview");
    lv_obj_t* preview_card = MakeIosCard(panel, kSettingsCardX, 150, kSettingsCardW, 224);
    lv_obj_set_style_pad_all(preview_card, 26, 0);
    lv_obj_set_style_pad_row(preview_card, 8, 0);
    lv_obj_set_flex_flow(preview_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(preview_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t* pv_title = lv_label_create(preview_card);
    lv_obj_set_style_text_font(pv_title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(pv_title, UiColorForeground(), 0);
    lv_obj_set_width(pv_title, lv_pct(100));
    lv_label_set_long_mode(pv_title, LV_LABEL_LONG_DOT);
    lv_label_set_text(pv_title, IsZh() ? "国常会部署明年经济工作" : "Preview headline text");
    lv_obj_clear_flag(pv_title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* preview = lv_label_create(preview_card);
    lv_obj_set_style_text_font(preview, BodyFont(), 0);
    lv_obj_set_style_text_color(preview, UiColorForeground(), 0);
    lv_obj_set_width(preview, lv_pct(100));
    lv_obj_set_height(preview, LV_SIZE_CONTENT);
    lv_label_set_long_mode(preview, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(preview, LineSpace(), 0);
    lv_label_set_text(preview, IsZh() ? "会议提出，要把恢复和扩大消费摆在优先位置，稳定就业预期。"
                                      : "Preview: restore consumption and expand domestic demand.");
    lv_obj_clear_flag(preview, LV_OBJ_FLAG_CLICKABLE);
    s_ui.preview = preview;

    // 文字
    add_section(406, IsZh() ? "文字" : "Text");
    lv_obj_t* text_card = MakeIosCard(panel, kSettingsCardX, 448, kSettingsCardW, 128);

    static const char* const kFontNamesZh[kNewsFontLevelCount] = {"小", "标准", "大", "特大"};
    static const char* const kFontNamesEn[kNewsFontLevelCount] = {"Small", "Std", "Large", "XL"};
    lv_obj_t* font_row = MakeSettingsRow(text_card, 0);
    lv_obj_t* font_lbl = lv_label_create(font_row);
    lv_obj_set_style_text_font(font_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(font_lbl, UiColorForeground(), 0);
    lv_label_set_text(font_lbl, IsZh() ? "字号" : "Text size");
    lv_obj_clear_flag(font_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* font_seg = MakeSegControl(font_row, kNewsFontLevelCount);
    for (int i = 0; i < kNewsFontLevelCount; ++i) {
        s_ui.font_opts[i] = MakeSegOption(font_seg, static_cast<lv_coord_t>(i * kSegOptionW),
                                          IsZh() ? kFontNamesZh[i] : kFontNamesEn[i], OnFontOptionClicked, i);
    }

    static const char* const kLineNamesZh[kNewsLineLevelCount] = {"紧凑", "标准", "宽松"};
    static const char* const kLineNamesEn[kNewsLineLevelCount] = {"Tight", "Std", "Relaxed"};
    lv_obj_t* line_row = MakeSettingsRow(text_card, kSettingsRowH);
    lv_obj_t* line_lbl = lv_label_create(line_row);
    lv_obj_set_style_text_font(line_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(line_lbl, UiColorForeground(), 0);
    lv_label_set_text(line_lbl, IsZh() ? "行距" : "Line spacing");
    lv_obj_clear_flag(line_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* line_seg = MakeSegControl(line_row, kNewsLineLevelCount);
    for (int i = 0; i < kNewsLineLevelCount; ++i) {
        s_ui.line_opts[i] = MakeSegOption(line_seg, static_cast<lv_coord_t>(i * kSegOptionW),
                                          IsZh() ? kLineNamesZh[i] : kLineNamesEn[i], OnLineOptionClicked, i);
    }

    // 行间发丝线（左起 28，右侧 24 余量）
    lv_obj_t* divider = lv_obj_create(text_card);
    lv_obj_remove_style_all(divider);
    lv_obj_set_pos(divider, 28, kSettingsRowH - 1);
    lv_obj_set_size(divider, kSettingsCardW - 28 - 24, 1);
    lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    DisableScroll(divider);
    lv_obj_clear_flag(divider, LV_OBJ_FLAG_CLICKABLE);

    // 底部提示
    lv_obj_t* hint = lv_label_create(panel);
    lv_obj_set_style_text_font(hint, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
    lv_obj_set_width(hint, 624);
    lv_obj_set_pos(hint, 24, 592);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(hint, IsZh() ? "按侧边 AI 键随时打开或关闭" : "Press the side AI key to open or close");
    lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);

    RefreshSettingsStyles();
}

// ------------------------------ header / handlers ------------------------------

static void OnEmptyRefreshClicked(lv_event_t* e) {
    (void)e;
    StartRefresh(true);
    UpdateEmptyState();
}

// 真正让 NAS 重新抓取源站：POST /api/news/refresh，随后后台轮询新索引。
static void StartRefetch() {
    if (s_refetching || NewsRefetchBusy()) {
        return;
    }
    auto request = NewsRefetchAsync();
    if (!request) {
        ScreenShowToast(IsZh() ? "无法开始重新抓取" : "Unable to start refetch");
        return;
    }
    s_refetch_req = std::move(request);
    s_refetching = true;
    s_error[0] = '\0';
    UpdateHeader();
    ScreenShowToast(IsZh() ? "已通知 NAS 重新抓取，约需 1~2 分钟" : "NAS refetch started (1-2 min)");
}

static void OnRefetchClicked(lv_event_t* e) {
    (void)e;
    if (s_view != 0) {
        return;
    }
    if (s_refetching || NewsRefetchBusy()) {
        ScreenShowToast(IsZh() ? "正在重新抓取，请稍候" : "Refetch in progress");
        return;
    }
    ScreenDialogAction actions[] = {
        {IsZh() ? "开始重新抓取" : "Start refetch", [] { StartRefetch(); }},
        {LangString_COMMON_CANCEL, {}},
    };
    ScreenShowChoiceDialog(s_ui.screen,
                           IsZh() ? "让 NAS 重新抓取新闻？\n会重新抓取源站并由 AI 重排，约需 1～2 分钟"
                                  : "Refetch news on NAS?\nRe-crawls sources and re-ranks with AI (1-2 min)",
                           actions, 2);
}

static void OnRefreshClicked(lv_event_t* e) {
    (void)e;
    if (s_view != 0) {
        return;
    }
    StartRefresh(true);
}

static void OnBackClicked(lv_event_t* e) {
    (void)e;
    if (s_settings_open) {
        CloseSettings();
        return;
    }
    if (s_view == 1) {
        ShowFeedView();
        return;
    }
    ScreenNavigateBack();
}

static void StartRefresh(bool manual) {
    if (s_refreshing) {
        return;
    }
    if (manual) {
        const uint32_t now = lv_tick_get();
        if (s_last_manual_refresh != 0 && now - s_last_manual_refresh < kManualRefreshSpacingMs) {
            return;
        }
        s_last_manual_refresh = now;
    }
    auto request = NewsRefreshAsync();
    if (request) {
        s_request = std::move(request);
        s_refreshing = true;
        s_error[0] = '\0';
        UpdateHeader();
    } else if (NewsIsBusy()) {
        s_refreshing = true;
        UpdateHeader();
    }
}

// 统一分段按钮的状态样式：进行中的一段整段反白，另一段保持白底描边。
static void StyleSegment(lv_obj_t* box, lv_obj_t* label, lv_obj_t* icon, bool inverted, bool clickable) {
    if (box == nullptr || label == nullptr) {
        return;
    }
    if (inverted) {
        lv_obj_set_style_bg_color(box, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(label, UiColorBackground(), 0);
        if (icon != nullptr) {
            lv_obj_set_style_text_color(icon, UiColorBackground(), 0);
        }
    } else {
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        if (icon != nullptr) {
            lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
        }
    }
    if (clickable) {
        lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void UpdateHeader() {
    if (!s_alive || s_ui.seg == nullptr || s_ui.right_lbl == nullptr) {
        return;
    }
    if (s_view == 1) {
        // 文章页：隐藏刷新区，右侧显示来源 · 分类
        char meta[96] = {};
        if (s_article_ready) {
            std::snprintf(meta, sizeof(meta), "%s · %s", s_article_item.source.c_str(),
                          s_article_item.category.c_str());
        } else {
            const NewsIndexItem* entry = FindIndexItem(s_article_id);
            if (entry != nullptr) {
                std::snprintf(meta, sizeof(meta), "%s · %s", entry->source, entry->category);
            }
        }
        if (s_ui.article_meta != nullptr) {
            lv_label_set_text(s_ui.article_meta, meta);
            lv_obj_clear_flag(s_ui.article_meta, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(s_ui.seg, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (s_ui.article_meta != nullptr) {
        lv_obj_add_flag(s_ui.article_meta, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_clear_flag(s_ui.seg, LV_OBJ_FLAG_HIDDEN);

    const bool refetch_busy = s_refetching || NewsRefetchBusy();
    const bool list_busy = s_refreshing;
    auto index = NewsIndexSnapshot();

    // 左段：06:30 更新（拉取最新索引）
    char left_text[64] = {};
    bool left_inv = false;
    if (list_busy) {
        std::snprintf(left_text, sizeof(left_text), "%s", IsZh() ? "正在更新…" : "Updating…");
        left_inv = true;
    } else if (s_error[0] != '\0' && index != nullptr) {
        std::snprintf(left_text, sizeof(left_text), "%s", IsZh() ? "更新失败" : "Retry");
        left_inv = true;
    } else if (index != nullptr) {
        char stamp[24] = {};
        FormatStamp(index->updated_at, stamp, sizeof(stamp));
        const char* hhmm = std::strlen(stamp) >= 5 ? stamp + std::strlen(stamp) - 5 : stamp;
        if (IsZh()) {
            std::snprintf(left_text, sizeof(left_text), "%s 更新", hhmm);
        } else {
            std::snprintf(left_text, sizeof(left_text), "Updated %s", hhmm);
        }
    } else {
        std::snprintf(left_text, sizeof(left_text), "%s", IsZh() ? "刷新" : "Refresh");
    }
    if (std::strcmp(left_text, s_right_text) != 0) {
        std::strncpy(s_right_text, left_text, sizeof(s_right_text) - 1);
        s_right_text[sizeof(s_right_text) - 1] = '\0';
        lv_label_set_text(s_ui.right_lbl, s_right_text);
    }
    // 右段在抓取中时，左段暂时置为不可点；列表更新中时右段不可点
    StyleSegment(s_ui.right_btn, s_ui.right_lbl, s_ui.right_icon, left_inv, !refetch_busy);

    // 右段：重新抓取（让 NAS 重抓源站并 AI 重排）
    lv_label_set_text(s_ui.refetch_lbl,
                      refetch_busy ? (IsZh() ? "抓取中…" : "Refetching…")
                                   : (IsZh() ? "重新抓取" : "Refetch"));
    StyleSegment(s_ui.refetch_btn, s_ui.refetch_lbl, nullptr, refetch_busy, !list_busy);
}

static void RefreshFromIndex() {
    s_index_rev = NewsIndexRevision();
    s_index_ready = true;
    BuildCategoryBar();
    BuildView();
    if (s_view == 0) {
        UpdateEmptyState();
        UpdateRowWindow(true);
    }
}

static void Update() {
    if (!s_alive) {
        return;
    }
    NewsImagePoll();
    if (s_article_measure_pending && static_cast<int32_t>(lv_tick_get() - s_article_measure_at) >= 0) {
        s_article_measure_pending = false;
        if (s_view == 1 && s_article_ready) {
            UpdateProgress();
        }
    }
    if (s_request != nullptr && s_request->completed.load(std::memory_order_acquire)) {
        s_refreshing = false;
        if (!s_request->ok) {
            std::strncpy(s_error, s_request->error[0] != '\0' ? s_request->error : "更新失败", sizeof(s_error) - 1);
            s_error[sizeof(s_error) - 1] = '\0';
        } else {
            s_error[0] = '\0';
        }
        s_request.reset();
        if (s_view == 0) {
            UpdateEmptyState();
        }
    } else if (s_request == nullptr && s_refreshing && !NewsIsBusy()) {
        // 进入页面时上一次刷新仍在途、未拿到句柄：在途请求结束后恢复状态
        s_refreshing = false;
        if (s_view == 0) {
            UpdateEmptyState();
        }
    }
    if (s_refetch_req != nullptr && s_refetch_req->completed.load(std::memory_order_acquire)) {
        const bool ok = s_refetch_req->ok;
        char err[80] = {};
        std::strncpy(err, s_refetch_req->error, sizeof(err) - 1);
        s_refetch_req.reset();
        s_refetching = false;
        if (ok) {
            s_error[0] = '\0';
            ScreenShowToast(IsZh() ? "今日头条已更新" : "Headlines updated");
        } else {
            std::strncpy(s_error, err[0] != '\0' ? err : (IsZh() ? "重新抓取失败" : "Refetch failed"),
                         sizeof(s_error) - 1);
            s_error[sizeof(s_error) - 1] = '\0';
            ScreenShowToast(s_error);
        }
        UpdateHeader();
    } else if (s_refetch_req == nullptr && s_refetching && !NewsRefetchBusy()) {
        // 离开再进入页面时丢失句柄，任务结束后恢复按钮状态
        s_refetching = false;
        UpdateHeader();
    }
    if (!s_index_ready || NewsIndexRevision() != s_index_rev) {
        RefreshFromIndex();
    }
    if (s_article_req != nullptr && s_article_req->completed.load(std::memory_order_acquire)) {
        const bool ok = s_article_req->ok;
        s_article_loading = false;
        if (ok) {
            s_article_item = s_article_req->item;
            s_article_ready = true;
            s_article_error[0] = '\0';
        } else {
            s_article_ready = false;
            std::strncpy(s_article_error, s_article_req->error[0] != '\0' ? s_article_req->error : "加载失败",
                         sizeof(s_article_error) - 1);
            s_article_error[sizeof(s_article_error) - 1] = '\0';
        }
        s_article_req.reset();
        if (s_view == 1) {
            RenderArticle();
        }
    }
    UpdateHeader();
}

static void OnPower(UiPagePowerEvent event) {
    if (!s_alive) {
        return;
    }
    if (event == UiPagePowerEvent::PauseViews) {
        if (s_ui.scroller != nullptr) {
            EpdSetContentRole(s_ui.scroller, EpdContentRole::Monochrome);
        }
        if (s_ui.article != nullptr) {
            EpdSetContentRole(s_ui.article, EpdContentRole::Monochrome);
        }
        EpdSetUiScrolling(false);
        NewsImageCancelAll();
    } else if (event == UiPagePowerEvent::ResumeViews) {
        if (s_view == 1) {
            RenderArticle();
        } else {
            UpdateEmptyState();
            s_row_base = -2;
            UpdateRowWindow(true);
        }
    }
}

static void OnLeave() {
    s_settings_open = false;
    s_row_h = kRowMinH;
    s_article_gap = 14;
    s_feed_view_h = 0;
    s_article_view_h = 0;
    s_list_page_rows = 1;
    NewsImageCancelAll();
    EpdSetUiScrolling(false);
    s_ui = NewsUiState{};
    s_alive = false;
    s_request.reset();
    s_refreshing = false;
    s_refetch_req.reset();
    s_refetching = false;
    s_view = 0;
    s_category = -1;
    s_chip_count = 0;
    s_view_count = 0;
    s_row_base = -2;
    s_index_rev = 0;
    s_index_ready = false;
    s_feed_scroll_y = 0;
    s_error[0] = '\0';
    s_right_text[0] = '\0';
    s_article_id[0] = '\0';
    s_article_req.reset();
    s_article_loading = false;
    s_article_ready = false;
    s_article_error[0] = '\0';
    s_article_item = NewsItem{};
    s_article_measure_pending = false;
    s_last_progress_idx = -1;
    s_last_progress_total = -1;
    NewsFontsRelease();
}

// 列表整页翻动：每页恰好是一屏整条新闻（rows_per_page 条），页首对齐、无重叠、不截断。
static bool FeedPage(int direction) {
    lv_obj_t* sc = s_ui.scroller;
    if (sc == nullptr) {
        return false;
    }
    lv_obj_update_layout(sc);
    const int row_h = std::max<int>(1, s_row_h);
    const int rows = std::max<int>(1, s_list_page_rows);
    const int pages = s_view_count > 0 ? (static_cast<int>(s_view_count) + rows - 1) / rows : 0;
    if (pages <= 0) {
        return direction < 0 ? false : true;
    }
    const int cur = static_cast<int>(lv_obj_get_scroll_y(sc));
    const int stride = rows * row_h;
    const int page = std::clamp((cur + stride / 2) / stride, 0, pages - 1);
    const int next = page + direction;
    ESP_LOGD(kLogTag, "feed page dir=%d page=%d/%d rows=%d cur=%d next=%d", direction, page + 1, pages, rows, cur, next);
    if (next < 0) {
        return false;
    }
    if (next >= pages) {
        return true;  // 已是最后一页：向下继续翻保持吞键
    }
    JumpToY(sc, static_cast<lv_coord_t>(next * stride));
    UpdateRowWindow(false);
    UpdateProgress();
    return true;
}

// 阅读页滚到当前文章末尾后继续下翻：在当前视图列表里找到本篇的下一篇并打开（回到顶部）。
static bool OpenNextArticle() {
    if (!s_article_ready || s_article_id[0] == '\0') {
        ESP_LOGD(kLogTag, "next article skipped: article not ready");
        return true;  // 加载中/失败页不跳篇，保持吞键
    }
    auto index = NewsIndexSnapshot();
    if (index == nullptr) {
        return true;
    }
    for (size_t i = 0; i + 1 < s_view_count; ++i) {
        const uint16_t item_index = s_view_ids[i];
        if (item_index < index->count && std::strcmp(index->items[item_index].id, s_article_id) == 0) {
            ESP_LOGI(kLogTag, "open next article: pos %u -> %u (count=%u)", static_cast<unsigned>(i),
                     static_cast<unsigned>(i + 1), static_cast<unsigned>(s_view_count));
            OpenArticle(static_cast<int>(i + 1));
            return true;
        }
    }
    ESP_LOGD(kLogTag, "next article ignored: last article or not in view (article=%s count=%u)", s_article_id,
             static_cast<unsigned>(s_view_count));
    return true;  // 已是最后一篇（或已不在当前视图）：保持当前页
}

// 文章整页翻动：按内容行分页，每页从整行顶部开始；已是最后一页再向下翻自动打开下一篇。
static bool ArticlePage(int direction) {
    lv_obj_t* view = s_ui.article;
    if (view == nullptr) {
        return false;
    }
    if (!s_article_ready) {
        // 加载中/失败页只有一屏：向下翻吞掉，向上翻由调用方回列表。
        return direction > 0;
    }
    std::vector<lv_coord_t> starts;
    BuildArticlePages(view, starts);
    const int cur = static_cast<int>(lv_obj_get_scroll_y(view));
    const int page = FindPageIndex(starts, cur);
    const int pages = static_cast<int>(starts.size());
    const int next = page + direction;
    ESP_LOGD(kLogTag, "article page dir=%d page=%d/%d cur=%d next=%d", direction, page + 1, pages, cur, next);
    if (next < 0) {
        return false;
    }
    if (next >= pages) {
        return OpenNextArticle();
    }
    const lv_coord_t target = starts[static_cast<size_t>(next)];
    if (target == static_cast<lv_coord_t>(cur)) {
        return true;
    }
    JumpToY(view, target);
    UpdateProgress();
    return true;
}

// 手指纵向滑动固定整页翻动：每次翻到完整下一屏（列表一屏条数 / 文章一屏行数）。
static bool FeedGestureTurn(void* context, int direction) {
    (void)context;
    if (s_settings_open || !s_alive || s_view != 0) {
        return false;
    }
    return FeedPage(direction);
}

static void OnFeedGesture(lv_event_t* e) {
    ScreenHandlePagedGesture(e, FeedGestureTurn, nullptr);
}

static bool ArticleGestureTurn(void* context, int direction) {
    (void)context;
    if (s_settings_open || !s_alive || s_view != 1) {
        return false;
    }
    return ArticlePage(direction);
}

static void OnArticleGesture(lv_event_t* e) {
    ScreenHandlePagedGesture(e, ArticleGestureTurn, nullptr);
}

static bool OnVkKey(const char* key) {
    if (key == nullptr || !s_alive) {
        return false;
    }
    if (s_settings_open) {
        if (std::strcmp(key, "vk_prev") == 0 || std::strcmp(key, "vk_home") == 0) {
            CloseSettings();
        }
        return true;
    }
    int direction = 0;
    if (std::strcmp(key, "vk_next") == 0) {
        direction = 1;
    } else if (std::strcmp(key, "vk_prev") == 0) {
        direction = -1;
    } else {
        return false;
    }
    if (s_view == 1) {
        if (s_ui.article == nullptr) {
            return true;
        }
        if (direction < 0) {
            // 文章页回退一律由页面消费：横滑返回、或已在第一页（含重排版后滚动残留）都回列表页。
            // 不能把 vk_prev 漏给 DispatchDefault，否则会直接退出新闻回到系统主页。
            if (VkKey_DispatchIsSwipe() || lv_obj_get_scroll_y(s_ui.article) <= 0 || !ArticlePage(-1)) {
                ShowFeedView();
            }
            return true;
        }
        ArticlePage(1);
        return true;
    }
    if (s_ui.scroller == nullptr) {
        return false;
    }
    return FeedPage(direction);
}

// 盖板/按键翻页（Next 动作）经 VkKey_DispatchPage 优先派发到页面；未注册时 vk_next 会被直接丢弃，
// 页面收不到任何下一次翻页。注册后 NEXT/PREV 的翻页动作与横滑派发走同一 OnVkKey 逻辑。
static bool OnPageKey(const char* key, bool long_press) {
    (void)long_press;
    if (key == nullptr || !s_alive) {
        return false;
    }
    ESP_LOGD(kLogTag, "page key %s", key);
    return OnVkKey(key);
}

static void OnScreenLoaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen || !s_alive) {
        return;
    }
    NewsLoadCache();
    RefreshFromIndex();
    StartRefresh(false);
}

static void OnScreenUnloaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen) {
        return;
    }
    OnLeave();
}

// ------------------------------ construction ------------------------------

static void CreateRowUi(int slot) {
    RowUi& r = s_ui.rows[slot];
    lv_obj_t* row = lv_obj_create(s_ui.scroller);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, s_content_w, s_row_h);
    lv_obj_set_pos(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(row, LV_OPA_20, 0);
    lv_obj_set_style_border_width(row, 2, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    DisableScroll(row);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, OnRowClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(slot)));
    r.row = row;

    lv_obj_t* img = lv_image_create(row);
    lv_obj_set_size(img, kThumbW, kThumbH);
    lv_obj_set_pos(img, 0, (s_row_h - kThumbH) / 2);
    lv_obj_set_style_radius(img, 10, 0);
    lv_obj_set_style_clip_corner(img, true, 0);
    lv_obj_set_style_bg_color(img, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(img, LV_OPA_10, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    EpdSetContentRole(img, EpdContentRole::Photo);
    r.img = img;

    lv_obj_t* col = lv_obj_create(row);
    lv_obj_remove_style_all(col);
    lv_obj_set_pos(col, 0, 8);
    lv_obj_set_size(col, s_content_w, s_row_h - 16);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    DisableScroll(col);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);
    r.text_col = col;

    const auto* tf = ContentTitleFont();
    lv_obj_t* title = lv_label_create(col);
    lv_obj_set_style_text_font(title, tf, 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(title, LineSpace(), 0);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_height(title, static_cast<lv_coord_t>(tf->line_height * 2 + LineSpace() + 2));
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, "");
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    r.title = title;

    const auto* bf = BodyFont();
    auto add_line = [col, bf]() -> lv_obj_t* {
        lv_obj_t* label = lv_label_create(col);
        lv_obj_set_style_text_font(label, bf, 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        lv_obj_set_style_text_line_space(label, LineSpace(), 0);
        lv_obj_set_width(label, lv_pct(100));
        lv_obj_set_height(label, static_cast<lv_coord_t>(bf->line_height + 2));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_label_set_text(label, "");
        lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
        return label;
    };
    r.meta = add_line();
    r.digest = add_line();
    lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t* NewsFeedScreen::Create() {
    OnLeave();
    s_alive = true;
    s_view = 0;
    s_category = -1;
    s_row_base = -2;
    s_last_manual_refresh = 0;
    s_refetch_req.reset();
    s_refetching = NewsRefetchBusy();
    s_content_w = LV_HOR_RES - 2 * SideInset();
    NewsFontsApply(NewsPrefsFontPx(), NewsPrefsLineSpace());

    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_ui.screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, BodyFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    const lv_coord_t side = SideInset();

    // 页头：返回 + 标题 + 右侧更新/刷新热区
    lv_obj_t* header = lv_obj_create(scr);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, LV_HOR_RES, kScreenListHeaderH);
    lv_obj_set_pos(header, 0, status.height + 4);
    lv_obj_set_style_pad_left(header, side - 12 > 0 ? side - 12 : 0, 0);
    lv_obj_set_style_pad_right(header, side, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(header);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_CLICKABLE);
    s_ui.header = header;

    lv_obj_t* back = ScreenCreateBackButton(header, OnBackClicked);
    (void)back;

    lv_obj_t* title = lv_label_create(header);
    lv_obj_set_style_text_font(title, TitleFont(), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_label_set_text(title, IsZh() ? "今日头条" : "Headlines");
    lv_obj_set_style_pad_left(title, 8, 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    s_ui.title = title;

    lv_obj_t* spacer = lv_obj_create(header);
    lv_obj_remove_style_all(spacer);
    lv_obj_set_height(spacer, 1);
    lv_obj_set_flex_grow(spacer, 1);
    DisableScroll(spacer);
    lv_obj_clear_flag(spacer, LV_OBJ_FLAG_CLICKABLE);

    // 文章页来源·分类（仅文章页显示，替代刷新区）
    lv_obj_t* article_meta = lv_label_create(header);
    lv_obj_set_style_text_font(article_meta, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(article_meta, UiColorForeground(), 0);
    lv_label_set_text(article_meta, "");
    lv_obj_clear_flag(article_meta, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(article_meta, LV_OBJ_FLAG_HIDDEN);
    s_ui.article_meta = article_meta;

    // 刷新区：紧凑分段控件（高 44 / 圆角 12 / 2px 描边），左段拉索引，右段 NAS 重抓。
    lv_obj_t* seg = lv_obj_create(header);
    lv_obj_remove_style_all(seg);
    lv_obj_set_size(seg, LV_SIZE_CONTENT, UiSy(29));  // 约 44px@4-Plus
    lv_obj_set_style_bg_color(seg, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(seg, UiColorForeground(), 0);
    lv_obj_set_style_border_width(seg, 2, 0);
    lv_obj_set_style_radius(seg, UiSx(8), 0);         // 约 12px@4-Plus
    lv_obj_set_style_clip_corner(seg, true, 0);
    lv_obj_set_flex_flow(seg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(seg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(seg, 0, 0);
    lv_obj_set_style_pad_column(seg, 0, 0);
    DisableScroll(seg);
    lv_obj_clear_flag(seg, LV_OBJ_FLAG_CLICKABLE);
    s_ui.seg = seg;

    lv_obj_t* right = lv_obj_create(seg);
    lv_obj_remove_style_all(right);
    lv_obj_set_size(right, LV_SIZE_CONTENT, lv_pct(100));
    lv_obj_set_style_bg_opa(right, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(right, UiSx(9), 0);
    lv_obj_set_style_pad_column(right, UiSx(4), 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(right, LV_OBJ_FLAG_CLICKABLE);
    DisableScroll(right);
    HapticAttachClick(right);
    lv_obj_add_event_cb(right, OnRefreshClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.right_btn = right;

    lv_obj_t* right_icon = lv_label_create(right);
    lv_obj_set_style_text_font(right_icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(right_icon, UiColorForeground(), 0);
    lv_label_set_text(right_icon, FONT_AWESOME_ARROWS_ROTATE);
    lv_obj_clear_flag(right_icon, LV_OBJ_FLAG_CLICKABLE);
    s_ui.right_icon = right_icon;

    lv_obj_t* right_lbl = lv_label_create(right);
    lv_obj_set_style_text_font(right_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(right_lbl, UiColorForeground(), 0);
    lv_label_set_text(right_lbl, "");
    lv_obj_clear_flag(right_lbl, LV_OBJ_FLAG_CLICKABLE);
    s_ui.right_lbl = right_lbl;

    lv_obj_t* seg_divider = lv_obj_create(seg);
    lv_obj_remove_style_all(seg_divider);
    lv_obj_set_size(seg_divider, 2, lv_pct(100));
    lv_obj_set_style_bg_color(seg_divider, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(seg_divider, LV_OPA_COVER, 0);
    lv_obj_clear_flag(seg_divider, LV_OBJ_FLAG_CLICKABLE);
    DisableScroll(seg_divider);

    lv_obj_t* refetch = lv_obj_create(seg);
    lv_obj_remove_style_all(refetch);
    lv_obj_set_size(refetch, LV_SIZE_CONTENT, lv_pct(100));
    lv_obj_set_style_bg_opa(refetch, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(refetch, UiSx(9), 0);
    lv_obj_set_flex_flow(refetch, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(refetch, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(refetch, LV_OBJ_FLAG_CLICKABLE);
    DisableScroll(refetch);
    HapticAttachClick(refetch);
    lv_obj_add_event_cb(refetch, OnRefetchClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.refetch_btn = refetch;

    lv_obj_t* refetch_lbl = lv_label_create(refetch);
    lv_obj_set_style_text_font(refetch_lbl, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(refetch_lbl, UiColorForeground(), 0);
    lv_label_set_text(refetch_lbl, IsZh() ? "重新抓取" : "Refetch");
    lv_obj_clear_flag(refetch_lbl, LV_OBJ_FLAG_CLICKABLE);
    s_ui.refetch_lbl = refetch_lbl;

    // 分类条：横向可滑
    const lv_coord_t cat_y = status.height + 4 + kScreenListHeaderH + 2;
    const lv_coord_t cat_h = UiSy(48);
    lv_obj_t* cat_bar = lv_obj_create(scr);
    lv_obj_remove_style_all(cat_bar);
    lv_obj_set_size(cat_bar, LV_HOR_RES, cat_h);
    lv_obj_set_pos(cat_bar, 0, cat_y);
    lv_obj_set_style_pad_left(cat_bar, side, 0);
    lv_obj_set_style_pad_right(cat_bar, side, 0);
    lv_obj_set_style_pad_top(cat_bar, 5, 0);
    lv_obj_set_style_pad_bottom(cat_bar, 5, 0);
    lv_obj_set_style_pad_column(cat_bar, 6, 0);
    lv_obj_set_style_bg_opa(cat_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(cat_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cat_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(cat_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(cat_bar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(cat_bar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(cat_bar, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(cat_bar, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    s_ui.cat_bar = cat_bar;

    // 底部预留进度条区域：内容区下沿在进度条上方，避免正文与进度条重叠。
    const lv_coord_t progress_y = LV_VER_RES - kProgressBottomMargin - kProgressH;
    const lv_coord_t content_bottom = progress_y - kProgressBottomMargin;
    const lv_coord_t content_y = cat_y + cat_h + 4;
    const lv_coord_t article_top = cat_y + 4;
    s_feed_view_h = std::max<lv_coord_t>(0, content_bottom - content_y);
    s_article_view_h = std::max<lv_coord_t>(0, content_bottom - article_top);
    ComputeRowHeight();
    const lv_coord_t content_h = s_feed_view_h;

    // 列表滚动容器：spacer 撑总高度 + 固定 8 行 pool（虚拟列表）。
    // 关闭 LVGL 自由拖动，改由 LV_EVENT_GESTURE 整页翻动（每页一屏完整条目）。
    lv_obj_t* scroller = lv_obj_create(scr);
    lv_obj_remove_style_all(scroller);
    lv_obj_set_size(scroller, s_content_w, content_h);
    lv_obj_set_pos(scroller, side, content_y);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(scroller, 0, 0);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(scroller, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(scroller, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_flag(scroller, kTouchUiPagedVerticalDrag, true);
    lv_obj_set_scroll_dir(scroller, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroller, LV_SCROLLBAR_MODE_OFF);
    s_ui.scroller = scroller;

    lv_obj_t* list_spacer = lv_obj_create(scroller);
    lv_obj_remove_style_all(list_spacer);
    lv_obj_set_pos(list_spacer, 0, 0);
    lv_obj_set_size(list_spacer, s_content_w, 1);
    lv_obj_set_style_bg_opa(list_spacer, LV_OPA_TRANSP, 0);
    DisableScroll(list_spacer);
    lv_obj_clear_flag(list_spacer, LV_OBJ_FLAG_CLICKABLE);
    s_ui.spacer = list_spacer;

    for (int i = 0; i < kRowPool; ++i) {
        CreateRowUi(i);
    }

    // 文章页容器（默认隐藏；占满分类条所在区域，页面进入后隐藏分类条）
    lv_obj_t* article = lv_obj_create(scr);
    lv_obj_remove_style_all(article);
    lv_obj_set_size(article, s_content_w, s_article_view_h);
    lv_obj_set_pos(article, side, article_top);
    lv_obj_set_style_bg_opa(article, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(article, 0, 0);
    lv_obj_set_style_pad_row(article, 16, 0);
    lv_obj_set_flex_flow(article, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(article, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(article, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(article, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(article, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_flag(article, kTouchUiPagedVerticalDrag, true);
    lv_obj_set_scroll_dir(article, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(article, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(article, LV_OBJ_FLAG_HIDDEN);
    s_ui.article = article;

    // 空态容器
    lv_obj_t* empty = CreateColumn(scr, 16);
    lv_obj_set_size(empty, s_content_w, content_h);
    lv_obj_set_pos(empty, side, content_y);
    lv_obj_set_style_pad_top(empty, 150, 0);
    lv_obj_set_flex_align(empty, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* empty_title = MakeLabel(empty, "", TitleFont(), false);
    lv_obj_set_style_text_align(empty_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t* empty_sub = MakeLabel(empty, "", BodyFont(), true);
    lv_obj_set_style_text_align(empty_sub, LV_TEXT_ALIGN_CENTER, 0);
    MakePillButton(empty, IsZh() ? "立即刷新" : "Refresh now", OnEmptyRefreshClicked);
    lv_obj_add_flag(empty, LV_OBJ_FLAG_HIDDEN);
    s_ui.empty = empty;
    s_ui.empty_title = empty_title;
    s_ui.empty_sub = empty_sub;

    // 底部阅读进度条：整条为浅色轨道，左侧实心部分表示当前页进度（放在设置面板下层，面板展开时被覆盖）。
    lv_obj_t* progress_track = lv_obj_create(scr);
    lv_obj_remove_style_all(progress_track);
    lv_obj_set_pos(progress_track, side, progress_y);
    lv_obj_set_size(progress_track, s_content_w, kProgressH);
    lv_obj_set_style_bg_opa(progress_track, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(progress_track, kProgressBorder, 0);
    lv_obj_set_style_border_color(progress_track, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(progress_track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(progress_track, kProgressH / 2, 0);
    DisableScroll(progress_track);
    lv_obj_clear_flag(progress_track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(progress_track, LV_OBJ_FLAG_HIDDEN);
    s_ui.progress_track = progress_track;

    lv_obj_t* progress_fill = lv_obj_create(progress_track);
    lv_obj_remove_style_all(progress_fill);
    lv_obj_set_pos(progress_fill, kProgressBorder, kProgressBorder);
    lv_obj_set_size(progress_fill, 0, kProgressInner);
    lv_obj_set_style_bg_color(progress_fill, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(progress_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(progress_fill, kProgressInner / 2, 0);
    DisableScroll(progress_fill);
    lv_obj_clear_flag(progress_fill, LV_OBJ_FLAG_CLICKABLE);
    s_ui.progress_fill = progress_fill;

    // 阅读设置面板：覆盖内容区，最后创建保证位于最上层
    CreateSettingsPanel(scr);

    lv_obj_add_event_cb(scroller, OnFeedGesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(article, OnArticleGesture, LV_EVENT_GESTURE, nullptr);

    VkKeyScreenDesc key_desc{NewsFeedScreen::Create, OnVkKey};
    key_desc.on_boot_click = OnBootClick;
    key_desc.on_page_key = OnPageKey;
    VkKey_AttachScreen(scr, kScreenName, key_desc);
    s_page.Bind(scr, {Update, OnPower, OnLeave, kUpdateIntervalMs});
    lv_obj_add_event_cb(scr, OnScreenLoaded, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);
    return scr;
}
