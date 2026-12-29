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

struct NewsUiState {
    lv_obj_t* screen = nullptr;
    lv_obj_t* header = nullptr;
    lv_obj_t* title = nullptr;
    lv_obj_t* right_btn = nullptr;
    lv_obj_t* right_lbl = nullptr;
    lv_obj_t* content = nullptr;
};

static NewsUiState s_ui;
static UiPageLifecycle s_page;
static bool s_alive = false;
static int s_view = 0;  // 0 信息流 1 文章页
static int s_article = -1;
static uint32_t s_rendered_revision = 0;
static NewsRequest s_request;
static bool s_refreshing = false;
static char s_error[80] = {};
static char s_right_text[96] = {};
static uint32_t s_last_manual_refresh = 0;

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

static int EstimateReadMinutes(const NewsItem& item) {
    size_t chars = 16;
    for (const auto& block : item.blocks) {
        for (size_t i = 0; i < block.text.size(); ++i) {
            if ((static_cast<unsigned char>(block.text[i]) & 0xC0) != 0x80) {
                ++chars;
            }
        }
        for (const auto& entry : block.items) {
            for (size_t i = 0; i < entry.size(); ++i) {
                if ((static_cast<unsigned char>(entry[i]) & 0xC0) != 0x80) {
                    ++chars;
                }
            }
        }
    }
    const int minutes = static_cast<int>(chars / 300);
    return minutes < 1 ? 1 : minutes;
}

static lv_obj_t* CreateImagePlaceholder(lv_obj_t* parent, const NewsImage& image, lv_coord_t width, lv_coord_t height) {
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

static void ShowFeedView();
static void ShowArticleView(int index);
static void Rebuild();
static void UpdateHeader();
static void StartRefresh(bool manual);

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

static void OnCardClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_SHORT_CLICKED) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    ShowArticleView(index);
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
        auto feed = NewsSnapshot();
        if (feed != nullptr && s_article >= 0 && static_cast<size_t>(s_article) < feed->items.size()) {
            const auto& item = feed->items[static_cast<size_t>(s_article)];
            std::snprintf(text, sizeof(text), "%s · %s", item.source.c_str(), item.category.c_str());
        }
        lv_obj_clear_flag(s_ui.right_btn, LV_OBJ_FLAG_CLICKABLE);
    } else {
        clickable = true;
        auto feed = NewsSnapshot();
        if (s_refreshing) {
            std::snprintf(text, sizeof(text), "%s", IsZh() ? "正在更新…" : "Updating…");
        } else if (s_error[0] != '\0' && feed != nullptr) {
            std::snprintf(text, sizeof(text), "%s", IsZh() ? "更新失败，重试" : "Retry");
        } else if (feed != nullptr) {
            char stamp[24] = {};
            FormatStamp(feed->updated_at, stamp, sizeof(stamp));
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

static void RenderFeed()
{
    auto feed = NewsSnapshot();
    const lv_coord_t content_w = LV_HOR_RES - 2 * SideInset();
    if (feed == nullptr || feed->items.empty()) {
        lv_obj_t* box = CreateColumn(s_ui.content, 16);
        lv_obj_set_style_pad_top(box, 150, 0);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* title = MakeLabel(box, IsZh() ? "今日头条还没更新" : "No headlines yet", TitleFont(), false);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(title, lv_pct(100));
        const char* sub_text = s_error[0] != '\0'
                                   ? s_error
                                   : (s_refreshing ? (IsZh() ? "正在获取今日头条…" : "Loading headlines…")
                                                   : (IsZh() ? "连接网络后点右上角刷新" : "Connect to network and tap Refresh"));
        lv_obj_t* sub = MakeLabel(box, sub_text, BodyFont(), true);
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(sub, lv_pct(100));
        lv_obj_t* button = lv_obj_create(box);
        lv_obj_remove_style_all(button);
        lv_obj_set_size(button, 220, 64);
        lv_obj_set_style_border_width(button, 2, 0);
        lv_obj_set_style_border_color(button, UiColorForeground(), 0);
        lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
        DisableScroll(button);
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(button);
        lv_obj_add_event_cb(button, OnRefreshClicked, LV_EVENT_CLICKED, nullptr);
        lv_obj_t* btn_label = lv_label_create(button);
        lv_obj_set_style_text_font(btn_label, BodyFont(), 0);
        lv_obj_set_style_text_color(btn_label, UiColorForeground(), 0);
        lv_label_set_text(btn_label, IsZh() ? "立即刷新" : "Refresh now");
        lv_obj_center(btn_label);
        return;
    }

    for (size_t i = 0; i < feed->items.size(); ++i) {
        const auto& item = feed->items[i];
        lv_obj_t* card = CreateColumn(s_ui.content, 10);
        lv_obj_set_width(card, content_w);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, OnCardClicked, LV_EVENT_SHORT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        if (i == 0 && item.cover.Valid()) {
            const lv_coord_t h = ScaledImageHeight(item.cover, content_w);
            CreateImagePlaceholder(card, item.cover, content_w, h);
        }

        char meta[160] = {};
        char stamp[24] = {};
        FormatStamp(item.published_at, stamp, sizeof(stamp));
        if (stamp[0] != '\0') {
            std::snprintf(meta, sizeof(meta), "%s · %s · %s", item.source.c_str(), item.category.c_str(), stamp);
        } else {
            std::snprintf(meta, sizeof(meta), "%s · %s", item.source.c_str(), item.category.c_str());
        }
        MakeLabel(card, meta, BodyFont(), false);
        MakeLabel(card, item.title.c_str(), TitleFont(), true, 8);
        if (!item.digest.empty()) {
            MakeLabel(card, item.digest.c_str(), BodyFont(), true, 6);
        }
        if (i + 1 < feed->items.size()) {
            MakeHairline(s_ui.content);
        }
    }

    lv_obj_t* footer = MakeLabel(s_ui.content, "", BodyFont(), false);
    char footer_text[96] = {};
    char stamp[24] = {};
    FormatStamp(feed->updated_at, stamp, sizeof(stamp));
    const char* hhmm = std::strlen(stamp) >= 5 ? stamp + std::strlen(stamp) - 5 : stamp;
    std::snprintf(footer_text, sizeof(footer_text), IsZh() ? "共 %u 条 · 更新于 %s" : "%u items · updated %s",
                  static_cast<unsigned>(feed->items.size()), hhmm);
    lv_label_set_text(footer, footer_text);
    lv_obj_set_style_text_align(footer, LV_TEXT_ALIGN_CENTER, 0);
}

static void RenderArticle()
{
    auto feed = NewsSnapshot();
    if (feed == nullptr || s_article < 0 || static_cast<size_t>(s_article) >= feed->items.size()) {
        return;
    }
    const auto& item = feed->items[static_cast<size_t>(s_article)];
    const lv_coord_t content_w = LV_HOR_RES - 2 * SideInset();

    lv_obj_t* col = CreateColumn(s_ui.content, 14);
    lv_obj_set_width(col, content_w);
    MakeLabel(col, item.title.c_str(), TitleFont(), true, 8);

    char meta[128] = {};
    char stamp[24] = {};
    FormatStamp(item.published_at, stamp, sizeof(stamp));
    const int minutes = EstimateReadMinutes(item);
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
}

static void Rebuild() {
    if (!s_alive || s_ui.content == nullptr) {
        return;
    }
    NewsImageCancelAll();
    lv_obj_clean(s_ui.content);
    s_right_text[0] = '\0';
    if (s_view == 1) {
        RenderArticle();
    } else {
        RenderFeed();
    }
    s_rendered_revision = NewsSnapshotRevision();
    lv_obj_update_layout(s_ui.screen);
    UpdateHeader();
}

static void ShowFeedView() {
    s_view = 0;
    s_article = -1;
    Rebuild();
    lv_obj_scroll_to_y(s_ui.content, 0, LV_ANIM_OFF);
}

static void ShowArticleView(int index) {
    auto feed = NewsSnapshot();
    if (feed == nullptr || index < 0 || static_cast<size_t>(index) >= feed->items.size()) {
        return;
    }
    s_view = 1;
    s_article = index;
    Rebuild();
    lv_obj_scroll_to_y(s_ui.content, 0, LV_ANIM_OFF);
}

static void Update() {
    if (!s_alive) {
        return;
    }
    NewsImagePoll();
    bool rebuild = false;
    if (s_request != nullptr && s_request->completed.load(std::memory_order_acquire)) {
        s_refreshing = false;
        if (!s_request->ok) {
            std::strncpy(s_error, s_request->error[0] != '\0' ? s_request->error : "更新失败", sizeof(s_error) - 1);
            s_error[sizeof(s_error) - 1] = '\0';
        } else {
            s_error[0] = '\0';
        }
        s_request.reset();
        rebuild = true;
    }
    if (NewsSnapshotRevision() != s_rendered_revision) {
        rebuild = true;
    }
    if (rebuild) {
        Rebuild();
    } else {
        UpdateHeader();
    }
}

static void OnPower(UiPagePowerEvent event) {
    if (!s_alive) {
        return;
    }
    if (event == UiPagePowerEvent::PauseViews) {
        EpdSetUiScrolling(false);
        NewsImageCancelAll();
    } else if (event == UiPagePowerEvent::ResumeViews) {
        Rebuild();
    }
}

static void OnLeave() {
    NewsImageCancelAll();
    EpdSetUiScrolling(false);
    s_ui = {};
    s_alive = false;
    s_request.reset();
    s_refreshing = false;
    s_view = 0;
    s_article = -1;
    s_error[0] = '\0';
    s_right_text[0] = '\0';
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
    if (key == nullptr || s_ui.content == nullptr) {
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
    const lv_coord_t before = lv_obj_get_scroll_y(s_ui.content);
    if (direction < 0 && before <= 0) {
        if (s_view == 1) {
            ShowFeedView();
            return true;
        }
        return false;
    }
    ScreenScrollViewportPage(s_ui.content, direction);
    if (direction > 0) {
        return true;
    }
    return lv_obj_get_scroll_y(s_ui.content) < before;
}

static void OnScreenLoaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen || !s_alive) {
        return;
    }
    NewsLoadCache();
    Rebuild();
    StartRefresh(false);
}

static void OnScreenUnloaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen) {
        return;
    }
    OnLeave();
}

lv_obj_t* NewsFeedScreen::Create() {
    OnLeave();
    s_alive = true;
    s_view = 0;
    s_article = -1;
    s_rendered_revision = 0xFFFFFFFFu;
    s_last_manual_refresh = 0;

    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_ui.screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, BodyFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);

    EpdStatusBar status = ScreenCreateStatusBar(scr);

    const lv_coord_t side = SideInset();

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

    const lv_coord_t content_y = status.height + 4 + kScreenListHeaderH + 8;
    lv_obj_t* content = lv_obj_create(scr);
    lv_obj_remove_style_all(content);
    lv_obj_set_size(content, LV_HOR_RES - 2 * side, LV_VER_RES - content_y - 8);
    lv_obj_set_pos(content, side, content_y);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(content, 16, 0);
    lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_style_width(content, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(content, UiColorForeground(), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(content, LV_OPA_50, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(content, 2, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(content, OnScroll, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_add_event_cb(content, OnScroll, LV_EVENT_SCROLL_END, nullptr);
    s_ui.content = content;

    VkKey_AttachScreen(scr, kScreenName, VkKeyScreenDesc{NewsFeedScreen::Create, OnVkKey});
    s_page.Bind(scr, {Update, OnPower, OnLeave, kUpdateIntervalMs});
    lv_obj_add_event_cb(scr, OnScreenLoaded, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);
    return scr;
}
