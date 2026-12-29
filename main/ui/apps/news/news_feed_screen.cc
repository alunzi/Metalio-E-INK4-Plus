#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include "news_feed_screen.h"
#include "assets/lang_config.h"
#include "business/news/news_image.h"
#include "business/news/news_service.h"
#include "ui/application_ui.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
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

static constexpr const char* kScreenName = "news";
static constexpr uint32_t kManualRefreshSpacingMs = 3000;
static constexpr int kUpdateIntervalMs = 150;

// 虚拟列表参数：行高固定，滚动窗口内只保留 kRowPool 个行控件（复用）。
static constexpr lv_coord_t kRowH = 176;
static constexpr lv_coord_t kThumbW = 180;
static constexpr lv_coord_t kThumbH = 135;
static constexpr int kRowPool = 8;
static constexpr size_t kMaxViewItems = 160;  // 虚拟列表最多展示的条目（服务器默认 120）
static constexpr int kMaxChips = 12;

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

struct NewsUiState {
    lv_obj_t* screen = nullptr;
    lv_obj_t* header = nullptr;
    lv_obj_t* title = nullptr;
    lv_obj_t* right_btn = nullptr;
    lv_obj_t* right_lbl = nullptr;
    lv_obj_t* cat_bar = nullptr;
    lv_obj_t* scroller = nullptr;
    lv_obj_t* spacer = nullptr;
    RowUi rows[kRowPool];
    lv_obj_t* article = nullptr;
    lv_obj_t* empty = nullptr;
    lv_obj_t* empty_title = nullptr;
    lv_obj_t* empty_sub = nullptr;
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
static uint32_t s_index_rev = 0;
static bool s_index_ready = false;
static lv_coord_t s_content_w = 0;
static lv_coord_t s_feed_scroll_y = 0;
static NewsRequest s_request;
static bool s_refreshing = false;
static char s_error[80] = {};
static char s_right_text[96] = {};
static uint32_t s_last_manual_refresh = 0;

static char s_article_id[20] = {};
static NewsArticlePtr s_article_req;
static bool s_article_loading = false;
static bool s_article_ready = false;
static char s_article_error[80] = {};
static NewsItem s_article_item;

static bool IsZh() {
    return std::strcmp(LangCode, "zh-CN") == 0;
}

static const lv_font_t* TitleFont() {
    return ScreenListTitleFont();
}

static const lv_font_t* BodyFont() {
    return UiFont(UiFontRole::Caption);
}

static const lv_font_t* EmphasisFont() {
    return UiFont(UiFontRole::CaptionEmphasis);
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
    lv_obj_set_style_pad_hor(box, 18, 0);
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
        lv_obj_set_height(s_ui.spacer,
                          s_view_count > 0 ? static_cast<lv_coord_t>(s_view_count * kRowH) : 1);
    }
    s_row_base = -2;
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
        lv_obj_scroll_to_y(s_ui.scroller, 0, LV_ANIM_OFF);
    }
    s_feed_scroll_y = 0;
    UpdateRowWindow(true);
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
    lv_obj_set_pos(r.row, 0, static_cast<lv_coord_t>(view_pos * kRowH));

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
    int base = static_cast<int>(lv_obj_get_scroll_y(s_ui.scroller)) / static_cast<int>(kRowH);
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

static void OnScrollerScroll(lv_event_t* e) {
    if (lv_event_get_code(e) == LV_EVENT_SCROLL) {
        UpdateRowWindow(false);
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
    const lv_coord_t content_w = s_content_w;

    if (s_article_ready) {
        const NewsItem& item = s_article_item;
        lv_obj_t* col = CreateColumn(s_ui.article, 14);
        lv_obj_set_width(col, content_w);
        MakeLabel(col, item.title.c_str(), TitleFont(), true, 8);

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
                    MakeLabel(col, block.text.c_str(), BodyFont(), true, 10);
                    break;
                }
                case NewsBlockType::Heading: {
                    lv_obj_t* row = CreateRow(col, 12);
                    lv_obj_t* bar = lv_obj_create(row);
                    lv_obj_remove_style_all(bar);
                    lv_obj_set_size(bar, 6, 28);
                    lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
                    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
                    DisableScroll(bar);
                    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_t* label = lv_label_create(row);
                    lv_obj_set_style_text_font(label, TitleFont(), 0);
                    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
                    lv_label_set_text(label, block.text.c_str());
                    lv_obj_set_flex_grow(label, 1);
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
                    lv_obj_set_style_pad_row(box, 8, 0);
                    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
                    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
                    DisableScroll(box);
                    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
                    MakeLabel(box, IsZh() ? "AI 划重点" : "Key points", EmphasisFont(), false);
                    for (const auto& entry : block.items) {
                        std::string line = std::string("· ") + entry;
                        MakeLabel(box, line.c_str(), BodyFont(), true, 6);
                    }
                    break;
                }
                case NewsBlockType::Image: {
                    const lv_coord_t h = ScaledImageHeight(block.image, content_w);
                    CreateImagePlaceholder(col, block.image, content_w, h);
                    if (!block.caption.empty()) {
                        lv_obj_t* cap = MakeLabel(col, block.caption.c_str(), BodyFont(), true, 4);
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
                    MakeLabel(box, block.text.c_str(), BodyFont(), true, 8);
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
        return;
    }

    // 未就绪：先用索引项显示标题 + 状态
    const NewsIndexItem* entry = FindIndexItem(s_article_id);
    lv_obj_t* col = CreateColumn(s_ui.article, 14);
    lv_obj_set_width(col, content_w);
    if (entry != nullptr) {
        MakeLabel(col, entry->title, TitleFont(), true, 8);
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
    lv_obj_t* note = MakeLabel(col, status, BodyFont(), true, 8);
    lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(note, 40, 0);
    if (s_article_error[0] != '\0') {
        MakePillButton(col, IsZh() ? "重试" : "Retry", OnArticleRetryClicked);
    }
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
        lv_obj_scroll_to_y(s_ui.article, 0, LV_ANIM_OFF);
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
        lv_obj_scroll_to_y(s_ui.scroller, s_feed_scroll_y, LV_ANIM_OFF);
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

// ------------------------------ header / handlers ------------------------------

static void OnEmptyRefreshClicked(lv_event_t* e) {
    (void)e;
    StartRefresh(true);
    UpdateEmptyState();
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

static void UpdateHeader() {
    if (!s_alive || s_ui.right_lbl == nullptr) {
        return;
    }
    char text[96] = {};
    bool clickable = false;
    if (s_view == 1) {
        if (s_article_ready) {
            std::snprintf(text, sizeof(text), "%s · %s", s_article_item.source.c_str(),
                          s_article_item.category.c_str());
        } else {
            const NewsIndexItem* entry = FindIndexItem(s_article_id);
            if (entry != nullptr) {
                std::snprintf(text, sizeof(text), "%s · %s", entry->source, entry->category);
            }
        }
        lv_obj_clear_flag(s_ui.right_btn, LV_OBJ_FLAG_CLICKABLE);
    } else {
        clickable = true;
        auto index = NewsIndexSnapshot();
        if (s_refreshing) {
            std::snprintf(text, sizeof(text), "%s", IsZh() ? "正在更新…" : "Updating…");
        } else if (s_error[0] != '\0' && index != nullptr) {
            std::snprintf(text, sizeof(text), "%s", IsZh() ? "更新失败，重试" : "Retry");
        } else if (index != nullptr) {
            char stamp[24] = {};
            FormatStamp(index->updated_at, stamp, sizeof(stamp));
            const char* hhmm = std::strlen(stamp) >= 5 ? stamp + std::strlen(stamp) - 5 : stamp;
            std::snprintf(text, sizeof(text), "%s %s", IsZh() ? "更新" : "Updated", hhmm);
        } else {
            std::snprintf(text, sizeof(text), "%s", IsZh() ? "刷新" : "Refresh");
        }
        if (clickable) {
            lv_obj_add_flag(s_ui.right_btn, LV_OBJ_FLAG_CLICKABLE);
        }
    }
    if (std::strcmp(text, s_right_text) != 0) {
        std::strncpy(s_right_text, text, sizeof(s_right_text) - 1);
        s_right_text[sizeof(s_right_text) - 1] = '\0';
        lv_label_set_text(s_ui.right_lbl, s_right_text);
    }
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
    NewsImageCancelAll();
    EpdSetUiScrolling(false);
    s_ui = NewsUiState{};
    s_alive = false;
    s_request.reset();
    s_refreshing = false;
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
}

static void OnScroll(lv_event_t* e) {
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_BEGIN) {
        EpdSetUiScrolling(true);
    } else if (code == LV_EVENT_SCROLL_END) {
        EpdSetUiScrolling(false);
        EpdRequestUiScrollSettle();
    }
}

static bool OnVkKey(const char* key) {
    if (key == nullptr || !s_alive) {
        return false;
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
            return false;
        }
        if (direction < 0 && lv_obj_get_scroll_y(s_ui.article) <= 0) {
            ShowFeedView();
            return true;
        }
        return ScreenScrollViewportPage(s_ui.article, direction);
    }
    if (s_ui.scroller == nullptr) {
        return false;
    }
    const lv_coord_t before = lv_obj_get_scroll_y(s_ui.scroller);
    if (direction < 0 && before <= 0) {
        return false;
    }
    const bool moved = ScreenScrollViewportPage(s_ui.scroller, direction);
    if (moved) {
        UpdateRowWindow(false);
    }
    if (direction > 0) {
        return true;
    }
    return lv_obj_get_scroll_y(s_ui.scroller) < before;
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
    lv_obj_set_size(row, s_content_w, kRowH);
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
    lv_obj_set_pos(img, 0, (kRowH - kThumbH) / 2);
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
    lv_obj_set_size(col, s_content_w, kRowH - 16);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    DisableScroll(col);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);
    r.text_col = col;

    const lv_font_t* tf = TitleFont();
    lv_obj_t* title = lv_label_create(col);
    lv_obj_set_style_text_font(title, tf, 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_height(title, static_cast<lv_coord_t>(tf->line_height * 2 + 2));
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, "");
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    r.title = title;

    const lv_font_t* bf = BodyFont();
    auto add_line = [col, bf]() -> lv_obj_t* {
        lv_obj_t* label = lv_label_create(col);
        lv_obj_set_style_text_font(label, bf, 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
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
    s_content_w = LV_HOR_RES - 2 * SideInset();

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

    lv_obj_t* right = lv_obj_create(header);
    lv_obj_remove_style_all(right);
    lv_obj_set_size(right, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(right, 8, 0);
    lv_obj_set_style_pad_hor(right, 4, 0);
    lv_obj_set_style_bg_opa(right, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(right, LV_OBJ_FLAG_CLICKABLE);
    DisableScroll(right);
    HapticAttachClick(right);
    lv_obj_add_event_cb(right, OnRefreshClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.right_btn = right;

    lv_obj_t* right_lbl = lv_label_create(right);
    lv_obj_set_style_text_font(right_lbl, BodyFont(), 0);
    lv_obj_set_style_text_color(right_lbl, UiColorForeground(), 0);
    lv_label_set_text(right_lbl, "");
    lv_obj_clear_flag(right_lbl, LV_OBJ_FLAG_CLICKABLE);
    s_ui.right_lbl = right_lbl;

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
    lv_obj_set_style_pad_column(cat_bar, 10, 0);
    lv_obj_set_style_bg_opa(cat_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(cat_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cat_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(cat_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(cat_bar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(cat_bar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(cat_bar, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(cat_bar, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    s_ui.cat_bar = cat_bar;

    const lv_coord_t content_y = cat_y + cat_h + 4;
    const lv_coord_t content_h = LV_VER_RES - content_y - 8;

    // 列表滚动容器：spacer 撑总高度 + 固定 8 行 pool（虚拟列表）
    lv_obj_t* scroller = lv_obj_create(scr);
    lv_obj_remove_style_all(scroller);
    lv_obj_set_size(scroller, s_content_w, content_h);
    lv_obj_set_pos(scroller, side, content_y);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(scroller, 0, 0);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroller, LV_DIR_VER);
    lv_obj_clear_flag(scroller, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(scroller, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_style_width(scroller, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(scroller, UiColorForeground(), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_50, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(scroller, 2, LV_PART_SCROLLBAR);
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
    lv_obj_set_size(article, s_content_w, LV_VER_RES - (cat_y + 4) - 8);
    lv_obj_set_pos(article, side, cat_y + 4);
    lv_obj_set_style_bg_opa(article, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(article, 0, 0);
    lv_obj_set_style_pad_row(article, 16, 0);
    lv_obj_set_flex_flow(article, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(article, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(article, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(article, LV_DIR_VER);
    lv_obj_clear_flag(article, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(article, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_style_width(article, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(article, UiColorForeground(), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(article, LV_OPA_50, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(article, 2, LV_PART_SCROLLBAR);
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

    lv_obj_add_event_cb(scroller, OnScroll, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_add_event_cb(scroller, OnScroll, LV_EVENT_SCROLL_END, nullptr);
    lv_obj_add_event_cb(scroller, OnScrollerScroll, LV_EVENT_SCROLL, nullptr);
    lv_obj_add_event_cb(article, OnScroll, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_add_event_cb(article, OnScroll, LV_EVENT_SCROLL_END, nullptr);

    VkKey_AttachScreen(scr, kScreenName, VkKeyScreenDesc{NewsFeedScreen::Create, OnVkKey});
    s_page.Bind(scr, {Update, OnPower, OnLeave, kUpdateIntervalMs});
    lv_obj_add_event_cb(scr, OnScreenLoaded, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);
    return scr;
}
