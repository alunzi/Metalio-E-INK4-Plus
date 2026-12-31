#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>
#include <font_awesome.h>

#include "recorder_screen.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "business/recorder/recorder_playback.h"
#include "business/recorder/recorder_service.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_options.h"

LV_FONT_DECLARE(font_awesome_30_1);
LV_FONT_DECLARE(font_misans_regular_160_2);

static constexpr const char* kLogTag = "RecorderScreen";
static constexpr lv_coord_t kMargin = 36;
static constexpr lv_coord_t kHeaderH = 58;
static constexpr lv_coord_t kRowH = 116;
static constexpr lv_coord_t kListTop = 436;
static constexpr int kListRows = 4;
static constexpr int kMeterBars = 16;
static constexpr lv_coord_t kSheetW = 672;

struct RecorderUiState {
    lv_obj_t* screen = nullptr;
    lv_obj_t* content = nullptr;
    lv_coord_t content_h = 0;

    // home
    lv_obj_t* home = nullptr;
    lv_obj_t* free_lbl = nullptr;
    lv_obj_t* count_lbl = nullptr;
    lv_obj_t* list_card = nullptr;
    lv_obj_t* page_lbl = nullptr;

    // recording
    lv_obj_t* rec_view = nullptr;
    lv_obj_t* rec_title = nullptr;
    lv_obj_t* rec_timer = nullptr;
    lv_obj_t* rec_sub = nullptr;
    lv_obj_t* rec_meter[kMeterBars] = {};
    lv_obj_t* rec_pause_lbl = nullptr;
    lv_obj_t* rec_live_status = nullptr;
    lv_obj_t* rec_live_body = nullptr;

    // detail sheet
    lv_obj_t* detail = nullptr;
    lv_obj_t* sheet = nullptr;
    lv_obj_t* play_btn = nullptr;
    lv_obj_t* play_lbl = nullptr;

    // document viewer
    lv_obj_t* doc_view = nullptr;
    lv_obj_t* doc_title = nullptr;
    lv_obj_t* doc_body = nullptr;
    lv_obj_t* doc_page = nullptr;
    lv_obj_t* doc_prev = nullptr;
    lv_obj_t* doc_next = nullptr;
};

static RecorderUiState s_ui;
static bool s_alive = false;
static UiPageLifecycle s_page;
static uint32_t s_page_gen = 0;

static std::vector<RecordingItem> s_items;
static int s_page_index = 0;
static int s_view = 0;  // 0 = 首页列表, 1 = 录音中
static bool s_detail_open = false;
static bool s_doc_open = false;
static std::string s_detail_name;
static uint32_t s_detail_rev = 0;
static int64_t s_detail_rebuild_us = 0;
static bool s_stop_tapped = false;
static int s_last_second = -1;
static int s_last_meter_pattern = -1;
static std::string s_live_status_text;
static std::string s_live_body_text;
static uint32_t s_last_rev = 0xFFFFFFFFu;
static int64_t s_last_home_rebuild_us = 0;
static int64_t s_last_poll_us = 0;

static std::vector<std::string> s_doc_lines;
static int s_doc_page_index = 0;
static int s_doc_page_count = 1;
static char s_play_text[64] = {};

static void RebuildHome();
static void UpdateFreeLabel();
static void OpenDetail(const std::string& name);
static void CloseDetail();
static void BuildDetail();
static void OpenDocument(const std::string& title, const std::string& text);
static void CloseDocument();
static void RenderDocumentPage();
static void EnterRecordingView();
static void SwitchToHome();
static void UpdateRecordingUi(RecorderPhase phase);
static void UpdateLiveUi(bool force = false);

static void DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

static std::string FormatDuration(uint32_t ms) {
    const unsigned total = static_cast<unsigned>(ms / 1000);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u", total / 3600u, (total % 3600u) / 60u, total % 60u);
    return buf;
}

static std::string FormatSize(uint64_t bytes) {
    char buf[32];
    if (bytes < 1024ull * 1024ull) {
        std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return buf;
}

static std::string FormatFree(uint64_t bytes) {
    if (bytes == 0) {
        return "SD 不可用";
    }
    char buf[32];
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buf, sizeof(buf), "可用 %.1f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "可用 %.0f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return buf;
}

static void SetLabel(lv_obj_t* label, const char* text) {
    if (label != nullptr) {
        lv_label_set_text(label, text != nullptr ? text : "");
    }
}

static void StyleChipLabel(lv_obj_t* chip, bool filled) {
    lv_obj_set_style_bg_color(chip, filled ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
    lv_obj_set_style_text_color(chip, filled ? UiColorBackground() : UiColorForeground(), 0);
}

static const char* ChipText(const RecordingItem& item, char* buf, size_t sz) {
    switch (item.cloud) {
        case RecordingCloud::Local:
            return "待上传";
        case RecordingCloud::Uploading:
            std::snprintf(buf, sz, "上传中 %d%%", item.progress);
            return buf;
        case RecordingCloud::Transcribing:
            return "转写中";
        case RecordingCloud::Done:
            return "已转写";
        case RecordingCloud::Failed:
            return "失败";
    }
    return "";
}

static lv_obj_t* MakeChipLabel(lv_obj_t* parent, const char* text, bool filled) {
    lv_obj_t* chip = lv_label_create(parent);
    lv_label_set_text(chip, text);
    lv_obj_set_style_text_font(chip, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_border_width(chip, 2, 0);
    lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(chip, 14, 0);
    lv_obj_set_style_pad_ver(chip, 6, 0);
    lv_obj_set_style_bg_color(chip, filled ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
    lv_obj_set_style_text_color(chip, filled ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    return chip;
}

static lv_obj_t* MakeCard(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h, lv_coord_t radius) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, radius, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    DisableScroll(card);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
    return card;
}

static lv_obj_t* MakeCircleBack(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t size, lv_event_cb_t cb) {
    lv_obj_t* back = lv_obj_create(parent);
    lv_obj_remove_style_all(back);
    lv_obj_set_pos(back, x, y);
    lv_obj_set_size(back, size, size);
    lv_obj_set_style_bg_color(back, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(back, UiColorForeground(), 0);
    lv_obj_set_style_border_width(back, 2, 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    DisableScroll(back);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 8);
    HapticAttachClick(back);
    if (cb != nullptr) {
        lv_obj_add_event_cb(back, cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_t* arrow = lv_label_create(back);
    lv_label_set_text(arrow, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(arrow, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(arrow, UiColorForeground(), 0);
    lv_obj_center(arrow);
    lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
    return back;
}

static lv_obj_t* MakeSolidButton(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                                 lv_coord_t radius, const char* text, bool solid, lv_event_cb_t cb) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_bg_color(btn, solid ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    DisableScroll(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    if (cb != nullptr) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_set_style_text_color(lbl, solid ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

// ------------------------------------------------------------------ 主页

static bool IsGenericMinutesTitle(const std::string& text) {
    return text.empty() || text == "会议纪要" || text == "录音转写" || text == "转写结果" || text == "未命名纪要";
}

static std::string SummarizeTitleText(const std::string& text, size_t max_bytes) {
    // 折叠换行/连续空白为单空格，避免标题里出现控制字符；按 UTF-8 字符边界截断。
    std::string out;
    out.reserve(std::min(text.size(), max_bytes + 8));
    bool last_space = true;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (!last_space && out.size() < max_bytes) {
                out.push_back(' ');
                last_space = true;
            }
            ++i;
            continue;
        }
        size_t seq = 1;
        if ((c & 0xE0) == 0xC0) {
            seq = 2;
        } else if ((c & 0xF0) == 0xE0) {
            seq = 3;
        } else if ((c & 0xF8) == 0xF0) {
            seq = 4;
        }
        if (i + seq > text.size()) {
            break;
        }
        if (out.size() + seq > max_bytes) {
            break;
        }
        out.append(text, i, seq);
        last_space = false;
        i += seq;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

static std::string RowTitle(const RecordingItem& item) {
    // 已转写的录音优先用 AI 生成纪要标题；标题缺失或只是占位词时，用摘要首段粗略代表内容。
    if (!IsGenericMinutesTitle(item.minutes_title)) {
        return SummarizeTitleText(item.minutes_title, 72);
    }
    if (!IsGenericMinutesTitle(item.summary)) {
        const std::string excerpt = SummarizeTitleText(item.summary, 72);
        if (!excerpt.empty()) {
            return excerpt;
        }
    }
    if (item.created.size() >= 16) {
        return "录音 " + item.created.substr(11, 5);
    }
    return "录音";
}

static std::string RowSub(const RecordingItem& item) {
    char buf[96];
    const std::string date = item.created.size() >= 16 ? item.created.substr(5, 11) : "--";
    std::snprintf(buf, sizeof(buf), "%s · %s · %s", date.c_str(), FormatDuration(item.duration_ms).c_str(),
                  FormatSize(item.size).c_str());
    return buf;
}

static void OnRowClicked(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= static_cast<int>(s_items.size())) {
        return;
    }
    OpenDetail(s_items[static_cast<size_t>(idx)].name);
}

static void OnRecordClicked(lv_event_t*) {
    if (!s_alive) {
        return;
    }
    if (RecorderRecordingBusy()) {
        EnterRecordingView();
        return;
    }
    // 录音与播放共用音频硬件，开始录音前先停止本地回放。
    RecorderPlaybackStopAndWait(500);
    if (!RecorderStart()) {
        const std::string err = RecorderGetError();
        ScreenShowToast(err.empty() ? "无法开始录音" : err.c_str());
        return;
    }
    EnterRecordingView();
}

static void OnHomeBackClicked(lv_event_t*) {
    ScreenGoHome();
}

static void BuildRow(lv_obj_t* card, const RecordingItem& item, int idx, bool first) {
    if (!first) {
        lv_obj_t* line = lv_obj_create(card);
        lv_obj_remove_style_all(line);
        lv_obj_set_width(line, lv_pct(100));
        lv_obj_set_height(line, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        DisableScroll(line);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, kRowH);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_left(row, 24, 0);
    lv_obj_set_style_pad_right(row, 24, 0);
    lv_obj_set_style_pad_column(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(row);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, OnRowClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(idx)));

    lv_obj_t* col = lv_obj_create(row);
    lv_obj_remove_style_all(col);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 4, 0);
    DisableScroll(col);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = lv_label_create(col);
    const std::string title_text = RowTitle(item);
    lv_label_set_text(title, title_text.c_str());
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* sub = lv_label_create(col);
    const std::string sub_text = RowSub(item);
    lv_label_set_text(sub, sub_text.c_str());
    lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
    lv_obj_set_width(sub, lv_pct(100));
    lv_obj_set_style_text_font(sub, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(sub, UiColorForeground(), 0);
    lv_obj_clear_flag(sub, LV_OBJ_FLAG_CLICKABLE);

    char chip_buf[32];
    lv_obj_t* chip = MakeChipLabel(row, ChipText(item, chip_buf, sizeof(chip_buf)),
                                   item.cloud == RecordingCloud::Done);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_CLICKABLE);
}

static void UpdateFreeLabel() {
    if (!s_alive || s_ui.free_lbl == nullptr) {
        return;
    }
    const std::string text = FormatFree(RecorderFreeBytes());
    lv_label_set_text(s_ui.free_lbl, text.c_str());
}

static void RebuildHome() {
    if (!s_alive || s_ui.list_card == nullptr) {
        return;
    }
    RecorderGetItems(s_items);
    lv_obj_clean(s_ui.list_card);
    s_ui.list_card = nullptr;  // 卡片随内容重建

    // 重建列表卡片（固定位置）
    lv_obj_t* card = lv_obj_create(s_ui.home);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, 0, kListTop);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    DisableScroll(card);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
    s_ui.list_card = card;

    const int total = static_cast<int>(s_items.size());
    char count_buf[32];
    std::snprintf(count_buf, sizeof(count_buf), "%d 条", total);
    SetLabel(s_ui.count_lbl, count_buf);

    if (total == 0) {
        // 空态：上下留足内边距，标题 + 提示两行居中，不与卡片描边相贴
        lv_obj_set_style_pad_hor(card, 24, 0);
        lv_obj_set_style_pad_top(card, 46, 0);
        lv_obj_set_style_pad_bottom(card, 46, 0);
        lv_obj_set_style_pad_row(card, 14, 0);

        lv_obj_t* empty_title = lv_label_create(card);
        lv_label_set_text(empty_title, "还没有录音");
        lv_obj_set_style_text_font(empty_title, UiFont(UiFontRole::TitleEmphasis), 0);
        lv_obj_set_style_text_color(empty_title, UiColorForeground(), 0);
        lv_obj_clear_flag(empty_title, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* empty = lv_label_create(card);
        lv_label_set_text(empty, "点击上方麦克风开始录音");
        lv_obj_set_width(empty, lv_pct(100));
        lv_obj_set_height(empty, LV_SIZE_CONTENT);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(empty, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(empty, UiColorForeground(), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_clear_flag(empty, LV_OBJ_FLAG_CLICKABLE);
        SetLabel(s_ui.page_lbl, "");
    } else {
        const int pages = (total + kListRows - 1) / kListRows;
        if (s_page_index >= pages) {
            s_page_index = pages - 1;
        }
        if (s_page_index < 0) {
            s_page_index = 0;
        }
        const int start = s_page_index * kListRows;
        const int end = std::min(total, start + kListRows);
        for (int i = start; i < end; ++i) {
            BuildRow(card, s_items[static_cast<size_t>(i)], i, i == start);
        }
        if (pages > 1) {
            char pb[24];
            std::snprintf(pb, sizeof(pb), "%d / %d", s_page_index + 1, pages);
            SetLabel(s_ui.page_lbl, pb);
        } else {
            SetLabel(s_ui.page_lbl, "");
        }
    }
    UpdateFreeLabel();
}

// ------------------------------------------------------------------ 录音中页面

static const lv_coord_t kMeterPatterns[3][kMeterBars] = {
    {12, 22, 36, 54, 70, 44, 26, 58, 82, 48, 30, 64, 40, 74, 52, 24},
    {22, 36, 54, 70, 44, 26, 58, 82, 48, 30, 64, 40, 74, 52, 24, 16},
    {36, 54, 70, 44, 26, 58, 82, 48, 30, 64, 40, 74, 52, 24, 16, 44},
};

static void UpdateRecordingUi(RecorderPhase phase) {
    if (!s_alive || s_ui.rec_view == nullptr) {
        return;
    }
    const char* title = "正在录音";
    const char* sub = "录音中 · 16 kHz 单声道 · 已写入 SD 卡";
    if (phase == RecorderPhase::Paused) {
        title = "已暂停";
        sub = "已暂停录音 · 点击「继续」恢复";
    } else if (phase == RecorderPhase::Saving) {
        title = "正在保存…";
        sub = "保存到 SD 卡，请稍候";
    } else if (phase == RecorderPhase::Idle) {
        title = "正在保存…";
        sub = "保存到 SD 卡，请稍候";
    }
    SetLabel(s_ui.rec_title, title);
    SetLabel(s_ui.rec_sub, sub);
    if (s_ui.rec_pause_lbl != nullptr) {
        SetLabel(s_ui.rec_pause_lbl, phase == RecorderPhase::Paused ? "继续" : "暂停");
    }

    const uint32_t duration_ms = RecorderGetDurationMs();
    const int second = static_cast<int>(duration_ms / 1000);
    if (second != s_last_second) {
        s_last_second = second;
        char buf[24];
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", second / 3600, (second % 3600) / 60, second % 60);
        SetLabel(s_ui.rec_timer, buf);
        const int pattern = phase == RecorderPhase::Paused ? s_last_meter_pattern : (second % 3);
        if (pattern >= 0 && pattern != s_last_meter_pattern) {
            s_last_meter_pattern = pattern;
            for (int i = 0; i < kMeterBars; ++i) {
                if (s_ui.rec_meter[i] != nullptr) {
                    const lv_coord_t h = phase == RecorderPhase::Paused ? 10 : kMeterPatterns[pattern][i];
                    lv_obj_set_height(s_ui.rec_meter[i], h);
                }
            }
        }
    }
    UpdateLiveUi();
}

static void UpdateLiveUi(bool force) {
    if (!s_alive || s_ui.rec_live_body == nullptr || s_ui.rec_live_status == nullptr) {
        return;
    }
    RecorderLiveInfo info;
    RecorderGetLiveInfo(info);
    const RecorderPhase phase = RecorderGetPhase();
    std::string status;
    std::string body;
    if (info.active) {
        if (info.transcript_chars > 0) {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "已转写 %u 字", static_cast<unsigned>(info.transcript_chars));
            status = buf;
            body = info.tail.empty() ? "正在转写下一段…" : info.tail;
        } else {
            status = "实时转写中…";
            const unsigned seconds = static_cast<unsigned>(info.uploaded_bytes / 32000u);
            if (seconds > 0) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "已同步 %u 秒录音，首段文字稍后出现", seconds);
                body = buf;
            } else {
                body = "正在上传录音，首段文字稍后出现";
            }
        }
    } else if (info.failed) {
        status = "离线录音";
        body = "当前未连接云端，录音已保存在本地，停止后自动上传并转写";
    } else if (phase == RecorderPhase::Recording || phase == RecorderPhase::Paused) {
        status = "连接中…";
        body = "正在建立实时转写连接，联网后会自动同步";
    } else {
        status = "";
        body = "";
    }
    if (!force && status == s_live_status_text && body == s_live_body_text) {
        return;
    }
    s_live_status_text = status;
    s_live_body_text = body;
    SetLabel(s_ui.rec_live_status, status.c_str());
    SetLabel(s_ui.rec_live_body, body.c_str());
}

static void EnterRecordingView() {
    if (!s_alive) {
        return;
    }
    s_view = 1;
    s_stop_tapped = false;
    s_last_second = -1;
    s_last_meter_pattern = -1;
    s_live_status_text.clear();
    s_live_body_text.clear();
    lv_obj_add_flag(s_ui.home, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_ui.rec_view, LV_OBJ_FLAG_HIDDEN);
    UpdateRecordingUi(RecorderGetPhase());
    UpdateLiveUi(true);
}

static void SwitchToHome() {
    if (!s_alive) {
        return;
    }
    s_view = 0;
    s_stop_tapped = false;
    lv_obj_add_flag(s_ui.rec_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_ui.home, LV_OBJ_FLAG_HIDDEN);
    RebuildHome();
}

static void OnPauseClicked(lv_event_t*) {
    if (!s_alive || s_stop_tapped) {
        return;
    }
    const RecorderPhase phase = RecorderGetPhase();
    if (phase == RecorderPhase::Recording) {
        RecorderPause(true);
        UpdateRecordingUi(RecorderPhase::Paused);
    } else if (phase == RecorderPhase::Paused) {
        RecorderPause(false);
        UpdateRecordingUi(RecorderPhase::Recording);
    }
}

static void OnStopClicked(lv_event_t*) {
    if (!s_alive || s_stop_tapped) {
        return;
    }
    s_stop_tapped = true;
    RecorderStop(false);
    UpdateRecordingUi(RecorderPhase::Saving);
}

static void OnRecBackClicked(lv_event_t*) {
    if (!s_alive) {
        return;
    }
    static ScreenDialogAction actions[3];
    actions[0] = {"继续录音", nullptr};
    actions[1] = {"停止并保存", [] {
                      if (RecorderGetPhase() == RecorderPhase::Recording ||
                          RecorderGetPhase() == RecorderPhase::Paused) {
                          s_stop_tapped = true;
                          RecorderStop(false);
                      }
                      ScreenGoHome();
                  }};
    actions[2] = {"放弃本次录音", [] {
                      if (RecorderGetPhase() == RecorderPhase::Recording ||
                          RecorderGetPhase() == RecorderPhase::Paused) {
                          RecorderStop(true);
                      }
                      ScreenGoHome();
                  }};
    ScreenShowChoiceDialog(s_ui.screen, "正在录音", actions, 3, nullptr, true);
}

// ------------------------------------------------------------------ 详情 Sheet

static void FormatClock(uint32_t ms, char* buf, size_t sz) {
    const unsigned total = ms / 1000u;
    std::snprintf(buf, sz, "%02u:%02u", total / 60u, total % 60u);
}

static void RefreshPlayButton(bool force) {
    if (!s_alive || s_ui.play_btn == nullptr || s_ui.play_lbl == nullptr || s_detail_name.empty()) {
        return;
    }
    RecorderPlaybackInfo info;
    RecorderPlaybackGetInfo(info);
    char text[64];
    if (info.active && info.name == s_detail_name) {
        char pos[16];
        char dur[16];
        FormatClock(info.position_ms, pos, sizeof(pos));
        FormatClock(info.duration_ms, dur, sizeof(dur));
        std::snprintf(text, sizeof(text), "停止播放  %s / %s", pos, dur);
    } else {
        std::snprintf(text, sizeof(text), "播放录音");
    }
    if (!force && std::strcmp(text, s_play_text) == 0) {
        return;
    }
    std::strncpy(s_play_text, text, sizeof(s_play_text) - 1);
    s_play_text[sizeof(s_play_text) - 1] = '\0';
    lv_label_set_text(s_ui.play_lbl, s_play_text);
    lv_obj_center(s_ui.play_lbl);
}

static void OnDetailPlayClicked(lv_event_t*) {
    if (!s_alive || s_detail_name.empty()) {
        return;
    }
    RecorderPlaybackInfo info;
    RecorderPlaybackGetInfo(info);
    if (info.active && info.name == s_detail_name) {
        RecorderPlaybackStop();
    } else {
        std::string error;
        if (!RecorderPlaybackStart(s_detail_name, &error)) {
            ScreenShowToast(error.empty() ? "无法播放录音" : error.c_str());
        }
    }
    RefreshPlayButton(true);
}

static void AddPlayButton(lv_obj_t* sheet, lv_coord_t y) {
    lv_obj_t* btn = MakeSolidButton(sheet, 24, y, kSheetW - 48, 76, 22, "播放录音", false, OnDetailPlayClicked);
    s_ui.play_btn = btn;
    s_ui.play_lbl = lv_obj_get_child(btn, 0);
    s_play_text[0] = '\0';
    RefreshPlayButton(true);
}

static void OnDetailBackClicked(lv_event_t*) {
    CloseDetail();
}

static void OnDetailUploadClicked(lv_event_t*) {
    if (!s_alive || s_detail_name.empty()) {
        return;
    }
    if (s_detail_name.empty()) {
        return;
    }
    if (RecorderUploadBusy()) {
        ScreenShowToast("已有录音正在上传，请稍候");
        return;
    }
    if (!Board::GetInstance().IsNetworkReady()) {
        ScreenShowToast(LangString_TASK_NET_NOT_READY);
        return;
    }
    if (!RecorderStartUpload(s_detail_name)) {
        ScreenShowToast("无法开始上传");
    }
}

static void OnDetailDeleteClicked(lv_event_t*) {
    if (!s_alive || s_detail_name.empty()) {
        return;
    }
    const std::string name = s_detail_name;
    ScreenConfirmDelete(s_ui.screen, [name] {
        if (!s_alive) {
            return;
        }
        // 正在播放该录音时先停止并等文件句柄关闭，再删除。
        RecorderPlaybackInfo info;
        RecorderPlaybackGetInfo(info);
        if (info.active && info.name == name) {
            RecorderPlaybackStopAndWait(800);
        }
        if (!RecorderDelete(name)) {
            ScreenShowToast("删除失败（可能正在上传）");
            return;
        }
        CloseDetail();
        RebuildHome();
    });
}

static void OnDetailOpenDocClicked(lv_event_t*) {
    if (!s_alive || s_detail_name.empty()) {
        return;
    }
    RecordingItem item;
    if (!RecorderFindItem(s_detail_name, item)) {
        return;
    }
    OpenDocument(item.minutes_title.empty() ? "会议纪要" : item.minutes_title,
                 item.minutes_text.empty() ? item.summary : item.minutes_text);
}

static lv_obj_t* MakeInfoRow(lv_obj_t* card, lv_coord_t y, lv_coord_t h, const char* left, const std::string& right,
                             bool hairline) {
    if (hairline) {
        lv_obj_t* line = lv_obj_create(card);
        lv_obj_remove_style_all(line);
        lv_obj_set_pos(line, 0, y - 1);
        lv_obj_set_size(line, lv_pct(100), 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        DisableScroll(line);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_size(row, lv_pct(100), h);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(row, 24, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* l = lv_label_create(row);
    lv_label_set_text(l, left);
    lv_obj_set_style_text_font(l, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(l, UiColorForeground(), 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* r = lv_label_create(row);
    lv_label_set_text(r, right.c_str());
    lv_obj_set_style_text_font(r, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(r, UiColorForeground(), 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static lv_obj_t* MakeSheetActionRow(lv_obj_t* card, lv_coord_t y, lv_coord_t h, const char* text, bool bold,
                                    lv_event_cb_t cb, bool hairline) {
    if (hairline) {
        lv_obj_t* line = lv_obj_create(card);
        lv_obj_remove_style_all(line);
        lv_obj_set_pos(line, 0, y);
        lv_obj_set_size(line, lv_pct(100), 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        DisableScroll(line);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_pos(row, 0, y + (hairline ? 1 : 0));
    lv_obj_set_size(row, lv_pct(100), h);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(row, 24, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(row);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    if (cb != nullptr) {
        lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_t* l = lv_label_create(row);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UiFont(bold ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(l, UiColorForeground(), 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* chev = lv_label_create(row);
    lv_label_set_text(chev, FONT_AWESOME_ANGLE_RIGHT);
    lv_obj_set_style_text_font(chev, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(chev, UiColorForeground(), 0);
    lv_obj_clear_flag(chev, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static void AddCenteredHint(lv_obj_t* parent, lv_coord_t y, const char* text) {
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_pos(l, 24, y);
    lv_obj_set_width(l, kSheetW - 48);
    lv_obj_set_height(l, LV_SIZE_CONTENT);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(l, UiColorForeground(), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
}

static void CloseDetail() {
    RecorderPlaybackStop();
    s_detail_open = false;
    s_detail_name.clear();
    s_ui.play_btn = nullptr;
    s_ui.play_lbl = nullptr;
    s_play_text[0] = '\0';
    if (s_ui.detail != nullptr) {
        lv_obj_add_flag(s_ui.detail, LV_OBJ_FLAG_HIDDEN);
    }
}

static void OpenDetail(const std::string& name) {
    if (!s_alive) {
        return;
    }
    s_detail_name = name;
    s_detail_open = true;
    lv_obj_clear_flag(s_ui.detail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.detail);
    s_detail_rev = RecorderListRevision();
    s_detail_rebuild_us = esp_timer_get_time();
    BuildDetail();
}

static void BuildDetail() {
    if (!s_alive || s_ui.sheet == nullptr || s_detail_name.empty()) {
        return;
    }
    RecordingItem item;
    if (!RecorderFindItem(s_detail_name, item)) {
        CloseDetail();
        return;
    }
    lv_obj_clean(s_ui.sheet);
    s_ui.play_btn = nullptr;
    s_ui.play_lbl = nullptr;
    const bool done = item.cloud == RecordingCloud::Done;
    const lv_coord_t sheet_h = done ? 880 : 760;
    lv_obj_set_size(s_ui.sheet, kSheetW, sheet_h);
    lv_obj_align(s_ui.sheet, LV_ALIGN_BOTTOM_MID, 0, 0);

    MakeCircleBack(s_ui.sheet, 24, 24, 56, OnDetailBackClicked);

    lv_obj_t* title = lv_label_create(s_ui.sheet);
    const std::string title_text = RowTitle(item);
    lv_label_set_text(title, title_text.c_str());
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(title, 96, 24);
    lv_obj_set_size(title, 420, 56);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    if (done) {
        char chip_buf[32];
        lv_obj_t* chip = MakeChipLabel(s_ui.sheet, ChipText(item, chip_buf, sizeof(chip_buf)), true);
        lv_obj_align(chip, LV_ALIGN_TOP_RIGHT, -24, 28);
    }

    lv_obj_t* info = MakeCard(s_ui.sheet, 24, 104, 624, 150, 18);
    MakeInfoRow(info, 0, 73, "录制时间", item.created.empty() ? "--" : item.created, false);
    MakeInfoRow(info, 73, 73, "时长 / 大小",
                FormatDuration(item.duration_ms) + " · " + FormatSize(item.size), true);

    // 固件端回放本地 WAV：所有状态都可播放（未上传/上传中/转写中/已转写/失败）。
    AddPlayButton(s_ui.sheet, 278);

    if (done) {
        lv_obj_t* sec = lv_label_create(s_ui.sheet);
        lv_label_set_text(sec, "会议纪要");
        lv_obj_set_pos(sec, 28, 376);
        lv_obj_set_height(sec, 44);
        lv_obj_set_style_text_font(sec, UiFont(UiFontRole::TitleEmphasis), 0);
        lv_obj_set_style_text_color(sec, UiColorForeground(), 0);
        lv_obj_clear_flag(sec, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* ai = lv_label_create(s_ui.sheet);
        lv_label_set_text(ai, "AI 整理");
        lv_obj_align(ai, LV_ALIGN_TOP_RIGHT, -28, 380);
        lv_obj_set_style_text_font(ai, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(ai, UiColorForeground(), 0);
        lv_obj_clear_flag(ai, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* mcard = MakeCard(s_ui.sheet, 24, 432, 624, 198, 18);
        lv_obj_t* mtitle = lv_label_create(mcard);
        const std::string m_title = item.minutes_title.empty() ? "会议纪要" : item.minutes_title;
        lv_label_set_text(mtitle, m_title.c_str());
        lv_label_set_long_mode(mtitle, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(mtitle, 24, 18);
        lv_obj_set_size(mtitle, 576, 36);
        lv_obj_set_style_text_font(mtitle, UiFont(UiFontRole::CaptionEmphasis), 0);
        lv_obj_set_style_text_color(mtitle, UiColorForeground(), 0);
        lv_obj_clear_flag(mtitle, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* msum = lv_label_create(mcard);
        lv_label_set_text(msum, item.summary.c_str());
        lv_obj_set_pos(msum, 24, 58);
        lv_obj_set_size(msum, 576, 74);
        lv_label_set_long_mode(msum, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(msum, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(msum, UiColorForeground(), 0);
        lv_obj_clear_flag(msum, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* mline = lv_obj_create(mcard);
        lv_obj_remove_style_all(mline);
        lv_obj_set_pos(mline, 24, 138);
        lv_obj_set_size(mline, 576, 1);
        lv_obj_set_style_bg_color(mline, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(mline, LV_OPA_COVER, 0);
        DisableScroll(mline);
        lv_obj_clear_flag(mline, LV_OBJ_FLAG_CLICKABLE);

        char counts[64];
        std::snprintf(counts, sizeof(counts), "待办 %d 项    决议 %d 条", item.todos, item.decisions);
        lv_obj_t* mcount = lv_label_create(mcard);
        lv_label_set_text(mcount, counts);
        lv_obj_set_pos(mcount, 24, 152);
        lv_obj_set_style_text_font(mcount, UiFont(UiFontRole::CaptionEmphasis), 0);
        lv_obj_set_style_text_color(mcount, UiColorForeground(), 0);
        lv_obj_clear_flag(mcount, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* actions = MakeCard(s_ui.sheet, 24, 656, 624, 162, 18);
        MakeSheetActionRow(actions, 0, 78, "打开完整纪要", true, OnDetailOpenDocClicked, false);
        MakeSheetActionRow(actions, 78, 78, "删除录音", false, OnDetailDeleteClicked, true);
        AddCenteredHint(s_ui.sheet, 840, "纪要已保存在 NAS，可在手机或电脑查看并导出 docx");
    } else if (item.cloud == RecordingCloud::Uploading) {
        lv_obj_t* pct = lv_label_create(s_ui.sheet);
        const std::string pct_text = "正在上传 " + std::to_string(item.progress) + "%";
        lv_label_set_text(pct, pct_text.c_str());
        lv_obj_set_pos(pct, 24, 382);
        lv_obj_set_width(pct, 624);
        lv_obj_set_height(pct, 44);
        lv_obj_set_style_text_align(pct, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(pct, UiFont(UiFontRole::CaptionEmphasis), 0);
        lv_obj_set_style_text_color(pct, UiColorForeground(), 0);
        lv_obj_clear_flag(pct, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* bar = MakeCard(s_ui.sheet, 24, 436, 624, 16, LV_RADIUS_CIRCLE);
        lv_obj_t* fill = lv_obj_create(bar);
        lv_obj_remove_style_all(fill);
        lv_obj_set_pos(fill, 2, 2);
        const lv_coord_t inner_w = 620 - 4;
        lv_coord_t fill_w = static_cast<lv_coord_t>(inner_w * item.progress / 100);
        fill_w = std::max<lv_coord_t>(fill_w > 0 ? fill_w : 0, 0);
        if (item.progress > 0 && fill_w < 8) {
            fill_w = 8;
        }
        lv_obj_set_size(fill, fill_w, 12);
        lv_obj_set_style_radius(fill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        DisableScroll(fill);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);

        AddCenteredHint(s_ui.sheet, 484, "请保持联网；也可离开本页，稍后回来查看进度");
        lv_obj_t* actions = MakeCard(s_ui.sheet, 24, 572, 624, 84, 18);
        MakeSheetActionRow(actions, 0, 78, "删除录音", false, OnDetailDeleteClicked, false);
        AddCenteredHint(s_ui.sheet, 670, "上传过程中删除将被拒绝，请等待上传结束");
        lv_obj_t* path = lv_label_create(s_ui.sheet);
        const std::string p = "本地文件：recordings/" + item.name;
        lv_label_set_text(path, p.c_str());
        lv_obj_set_pos(path, 24, 704);
        lv_obj_set_width(path, 624);
        lv_obj_set_height(path, LV_SIZE_CONTENT);
        lv_label_set_long_mode(path, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(path, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(path, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(path, UiColorForeground(), 0);
        lv_obj_clear_flag(path, LV_OBJ_FLAG_CLICKABLE);
    } else if (item.cloud == RecordingCloud::Transcribing) {
        lv_obj_t* state = lv_label_create(s_ui.sheet);
        lv_label_set_text(state, "正在转写并生成纪要…");
        lv_obj_set_pos(state, 24, 382);
        lv_obj_set_width(state, 624);
        lv_obj_set_height(state, 44);
        lv_obj_set_style_text_align(state, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(state, UiFont(UiFontRole::CaptionEmphasis), 0);
        lv_obj_set_style_text_color(state, UiColorForeground(), 0);
        lv_obj_clear_flag(state, LV_OBJ_FLAG_CLICKABLE);

        AddCenteredHint(s_ui.sheet, 440, "NAS 正在识别语音并整理会议纪要，通常需要 1～2 分钟。\n可关闭本页稍后回来查看。");
        lv_obj_t* actions = MakeCard(s_ui.sheet, 24, 572, 624, 84, 18);
        MakeSheetActionRow(actions, 0, 78, "删除录音", false, OnDetailDeleteClicked, false);
        lv_obj_t* path = lv_label_create(s_ui.sheet);
        const std::string p = "本地文件：recordings/" + item.name;
        lv_label_set_text(path, p.c_str());
        lv_obj_set_pos(path, 24, 676);
        lv_obj_set_width(path, 624);
        lv_obj_set_height(path, LV_SIZE_CONTENT);
        lv_label_set_long_mode(path, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(path, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(path, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(path, UiColorForeground(), 0);
        lv_obj_clear_flag(path, LV_OBJ_FLAG_CLICKABLE);
    } else {
        // 本地待上传 / 失败
        const bool failed = item.cloud == RecordingCloud::Failed;
        MakeSolidButton(s_ui.sheet, 24, 382, 624, 88, 22, failed ? "重试上传" : "上传并转写", true,
                        OnDetailUploadClicked);
        AddCenteredHint(s_ui.sheet, 482, failed ? (item.error.empty() ? "上次上传失败，请重试" : item.error.c_str())
                                                : "上传后在 NAS 转写为文字并生成会议纪要");
        lv_obj_t* actions = MakeCard(s_ui.sheet, 24, 572, 624, 84, 18);
        MakeSheetActionRow(actions, 0, 78, "删除录音", false, OnDetailDeleteClicked, false);

        lv_obj_t* path = lv_label_create(s_ui.sheet);
        const std::string p = "本地文件：recordings/" + item.name;
        lv_label_set_text(path, p.c_str());
        lv_obj_set_pos(path, 24, 668);
        lv_obj_set_width(path, 624);
        lv_obj_set_height(path, LV_SIZE_CONTENT);
        lv_label_set_long_mode(path, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(path, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(path, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(path, UiColorForeground(), 0);
        lv_obj_clear_flag(path, LV_OBJ_FLAG_CLICKABLE);

        AddCenteredHint(s_ui.sheet, 706, "删除后不可恢复，已生成的纪要不受影响");
    }
    lv_obj_invalidate(s_ui.sheet);
}

// ------------------------------------------------------------------ 文档阅读（纪要全文，本地分页）

static void WrapText(const std::string& text, std::vector<std::string>& out) {
    constexpr float kMaxUnits = 21.0f;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string para = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (para.empty()) {
            out.emplace_back("");
        } else {
            std::string line;
            float units = 0.0f;
            size_t i = 0;
            while (i < para.size()) {
                unsigned char c = static_cast<unsigned char>(para[i]);
                size_t len = 1;
                if ((c & 0x80) != 0) {
                    if ((c & 0xE0) == 0xC0) {
                        len = 2;
                    } else if ((c & 0xF0) == 0xE0) {
                        len = 3;
                    } else if ((c & 0xF8) == 0xF0) {
                        len = 4;
                    }
                }
                const float w = len == 1 ? 0.55f : 1.0f;
                if (units + w > kMaxUnits && !line.empty()) {
                    out.push_back(line);
                    line.clear();
                    units = 0.0f;
                }
                line.append(para, i, len);
                units += w;
                i += len;
            }
            if (!line.empty()) {
                out.push_back(line);
            }
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
}

static int DocLinesPerPage() {
    if (s_ui.doc_body == nullptr) {
        return 20;
    }
    lv_obj_update_layout(s_ui.doc_body);
    const lv_font_t* font = UiFont(UiFontRole::Caption);
    const int line_h = (font != nullptr ? font->line_height : 30) + 8;
    const int h = lv_obj_get_content_height(s_ui.doc_body);
    return std::max(6, h / line_h);
}

static void RenderDocumentPage() {
    if (!s_alive || s_ui.doc_body == nullptr) {
        return;
    }
    const int per_page = DocLinesPerPage();
    s_doc_page_count = std::max(1, (static_cast<int>(s_doc_lines.size()) + per_page - 1) / per_page);
    s_doc_page_index = std::clamp(s_doc_page_index, 0, s_doc_page_count - 1);
    const int start = s_doc_page_index * per_page;
    const int end = std::min<int>(start + per_page, static_cast<int>(s_doc_lines.size()));
    std::string page_text;
    for (int i = start; i < end; ++i) {
        page_text += s_doc_lines[static_cast<size_t>(i)];
        page_text += "\n";
    }
    lv_label_set_text(s_ui.doc_body, page_text.c_str());
    char pb[24];
    std::snprintf(pb, sizeof(pb), "%d / %d", s_doc_page_index + 1, s_doc_page_count);
    SetLabel(s_ui.doc_page, pb);
}

static void OnDocPrev(lv_event_t*) {
    if (s_doc_page_index > 0) {
        --s_doc_page_index;
        RenderDocumentPage();
    }
}

static void OnDocNext(lv_event_t*) {
    if (s_doc_page_index + 1 < s_doc_page_count) {
        ++s_doc_page_index;
        RenderDocumentPage();
    }
}

static void OnDocBackClicked(lv_event_t*) {
    CloseDocument();
}

static void CloseDocument() {
    s_doc_open = false;
    if (s_ui.doc_view != nullptr) {
        lv_obj_add_flag(s_ui.doc_view, LV_OBJ_FLAG_HIDDEN);
    }
}

static void OpenDocument(const std::string& title, const std::string& text) {
    if (!s_alive || s_ui.doc_view == nullptr) {
        return;
    }
    s_doc_open = true;
    s_doc_lines.clear();
    WrapText(text, s_doc_lines);
    s_doc_page_index = 0;
    SetLabel(s_ui.doc_title, title.empty() ? "会议纪要" : title.c_str());
    lv_obj_clear_flag(s_ui.doc_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.doc_view);
    lv_obj_update_layout(s_ui.doc_view);
    RenderDocumentPage();
}

// ------------------------------------------------------------------ 定时刷新

static bool HasTranscribing() {
    for (const auto& item : s_items) {
        if (item.cloud == RecordingCloud::Transcribing) {
            return true;
        }
    }
    return false;
}

static void Tick() {
    if (!s_alive || !s_page.IsCurrent(s_page_gen)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    std::string finished;
    if (s_view == 1) {
        const RecorderPhase phase = RecorderGetPhase();
        if (phase == RecorderPhase::Idle) {
            s_stop_tapped = false;
            RecorderRefreshList();
            SwitchToHome();
            if (RecorderTakeFinishedName(finished)) {
                if (Board::GetInstance().IsNetworkReady() && !RecorderUploadBusy()) {
                    RecorderStartUpload(finished);
                }
                ScreenShowToast("录音已保存");
            } else {
                const std::string err = RecorderGetError();
                if (!err.empty()) {
                    ScreenShowToast(err.c_str());
                }
            }
        } else {
            UpdateRecordingUi(phase);
        }
    } else {
        if (RecorderGetPhase() == RecorderPhase::Idle && RecorderTakeFinishedName(finished)) {
            RecorderRefreshList();
            if (Board::GetInstance().IsNetworkReady() && !RecorderUploadBusy()) {
                RecorderStartUpload(finished);
            }
        }
        const uint32_t rev = RecorderListRevision();
        if (rev != s_last_rev && (now - s_last_home_rebuild_us) > 350000) {
            s_last_rev = rev;
            s_last_home_rebuild_us = now;
            RebuildHome();
        }
        if (Board::GetInstance().IsNetworkReady() && !RecorderUploadBusy() &&
            (now - s_last_poll_us) > 4000000 && HasTranscribing()) {
            s_last_poll_us = now;
            RecorderPollCloud();
        }
    }

    if (s_detail_open) {
        RefreshPlayButton(false);
        std::string play_error;
        if (RecorderPlaybackTakeError(play_error)) {
            ScreenShowToast(play_error.c_str());
        }
        const uint32_t rev = RecorderListRevision();
        if (rev != s_detail_rev && (now - s_detail_rebuild_us) > 500000) {
            s_detail_rev = rev;
            s_detail_rebuild_us = now;
            BuildDetail();
        }
    }
    if (s_detail_open && Board::GetInstance().IsNetworkReady() && !RecorderUploadBusy() &&
        (now - s_last_poll_us) > 4000000 && HasTranscribing()) {
        s_last_poll_us = now;
        RecorderPollCloud();
    }
}

static bool OnVkKey(const char* key) {
    if (key == nullptr) {
        return false;
    }
    if (s_doc_open) {
        if (std::strcmp(key, "vk_prev") == 0) {
            OnDocPrev(nullptr);
            return true;
        }
        if (std::strcmp(key, "vk_next") == 0) {
            OnDocNext(nullptr);
            return true;
        }
        return false;
    }
    if (s_view == 1) {
        return false;
    }
    if (s_detail_open) {
        return false;
    }
    if (std::strcmp(key, "vk_prev") == 0 || std::strcmp(key, "vk_next") == 0) {
        const int pages = (static_cast<int>(s_items.size()) + kListRows - 1) / kListRows;
        if (pages <= 1) {
            return false;
        }
        int next = s_page_index + (std::strcmp(key, "vk_next") == 0 ? 1 : -1);
        next = std::clamp(next, 0, pages - 1);
        if (next != s_page_index) {
            s_page_index = next;
            RebuildHome();
            return true;
        }
    }
    return false;
}

static void OnScreenLoaded(lv_event_t* e) {
    if (static_cast<lv_obj_t*>(lv_event_get_target(e)) != s_ui.screen || !s_alive) {
        return;
    }
    RecorderRefreshList();
    s_last_rev = RecorderListRevision();
    s_last_home_rebuild_us = esp_timer_get_time();
    s_last_poll_us = 0;
    if (RecorderGetPhase() != RecorderPhase::Idle) {
        EnterRecordingView();
    } else {
        SwitchToHome();
    }
    if (Board::GetInstance().IsNetworkReady()) {
        RecorderPollCloud();
    }
}

static void OnScreenUnloaded(lv_event_t* e) {
    if (static_cast<lv_obj_t*>(lv_event_get_target(e)) != s_ui.screen) {
        return;
    }
    RecorderPlaybackStopAndWait(300);
    s_page.Unbind();
    s_alive = false;
    s_detail_open = false;
    s_doc_open = false;
    s_view = 0;
    s_detail_name.clear();
    s_items.clear();
    s_doc_lines.clear();
    s_ui = {};
}

// ------------------------------------------------------------------ 页面构建

lv_obj_t* RecorderScreen::Create() {
    s_alive = true;
    s_ui = {};
    s_items.clear();
    s_page_index = 0;
    s_view = 0;
    s_detail_open = false;
    s_doc_open = false;
    s_detail_name.clear();
    s_stop_tapped = false;
    s_last_second = -1;
    s_last_meter_pattern = -1;
    s_last_rev = 0xFFFFFFFFu;
    s_last_poll_us = 0;
    s_play_text[0] = '\0';

    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_ui.screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_add_event_cb(scr, OnScreenLoaded, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    s_ui.content_h = LV_VER_RES - status.height;
    lv_obj_t* content = lv_obj_create(scr);
    s_ui.content = content;
    lv_obj_remove_style_all(content);
    lv_obj_set_pos(content, 0, status.height);
    lv_obj_set_size(content, LV_HOR_RES, s_ui.content_h);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    DisableScroll(content);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE);

    // ---- 首页 ----
    lv_obj_t* home = lv_obj_create(content);
    s_ui.home = home;
    lv_obj_remove_style_all(home);
    lv_obj_set_pos(home, 0, 0);
    lv_obj_set_size(home, LV_HOR_RES, s_ui.content_h);
    lv_obj_set_style_bg_opa(home, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(home, kMargin, 0);
    lv_obj_set_style_pad_top(home, 6, 0);
    DisableScroll(home);
    lv_obj_clear_flag(home, LV_OBJ_FLAG_CLICKABLE);

    // 页头
    lv_obj_t* header = lv_obj_create(home);
    lv_obj_remove_style_all(header);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_width(header, lv_pct(100));
    lv_obj_set_height(header, kHeaderH);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(header);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* back = lv_obj_create(header);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, 56, kHeaderH);
    lv_obj_set_style_bg_opa(back, LV_OPA_TRANSP, 0);
    DisableScroll(back);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    HapticAttachClick(back);
    lv_obj_add_event_cb(back, OnHomeBackClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* back_icon = lv_label_create(back);
    lv_label_set_text(back_icon, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(back_icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(back_icon, UiColorForeground(), 0);
    lv_obj_center(back_icon);
    lv_obj_clear_flag(back_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = lv_label_create(header);
    lv_label_set_text(title, "录音");
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_pad_left(title, 12, 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_grow(title, 1);

    s_ui.free_lbl = lv_label_create(header);
    lv_label_set_text(s_ui.free_lbl, "");
    lv_obj_set_style_text_font(s_ui.free_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.free_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.free_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 大录音按钮（外圈 156 + 内圈 124 实心 + 麦克风图标）
    lv_obj_t* ring = lv_obj_create(home);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 156, 156);
    lv_obj_align(ring, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(ring, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
    DisableScroll(ring);
    lv_obj_add_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(ring);
    lv_obj_add_event_cb(ring, OnRecordClicked, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* inner = lv_obj_create(ring);
    lv_obj_remove_style_all(inner);
    lv_obj_set_size(inner, 124, 124);
    lv_obj_center(inner);
    lv_obj_set_style_radius(inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(inner, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(inner, LV_OPA_COVER, 0);
    DisableScroll(inner);
    lv_obj_clear_flag(inner, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* mic = lv_label_create(inner);
    lv_label_set_text(mic, FONT_AWESOME_MICROPHONE);
    lv_obj_set_style_text_font(mic, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(mic, UiColorBackground(), 0);
    lv_obj_set_style_transform_scale(mic, 384, 0);
    // LVGL 变换默认以对象左上角为轴心，绕左上角放大 1.5 倍会使图标整体偏右下；改为绕对象中心缩放。
    lv_obj_set_style_transform_pivot_x(mic, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(mic, lv_pct(50), 0);
    lv_obj_center(mic);
    lv_obj_clear_flag(mic, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* start_lbl = lv_label_create(home);
    lv_label_set_text(start_lbl, "点击开始录音");
    lv_obj_align(start_lbl, LV_ALIGN_TOP_MID, 0, 268);
    lv_obj_set_style_text_font(start_lbl, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(start_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(start_lbl, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* sub_lbl = lv_label_create(home);
    lv_label_set_text(sub_lbl, "最长 4 小时 · 16 kHz 单声道 WAV");
    lv_obj_align(sub_lbl, LV_ALIGN_TOP_MID, 0, 314);
    lv_obj_set_style_text_font(sub_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(sub_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(sub_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 本地录音标题行
    lv_obj_t* list_head = lv_obj_create(home);
    lv_obj_remove_style_all(list_head);
    lv_obj_set_pos(list_head, 0, kListTop - 54);
    lv_obj_set_width(list_head, lv_pct(100));
    lv_obj_set_height(list_head, 40);
    lv_obj_set_style_bg_opa(list_head, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(list_head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(list_head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(list_head);
    lv_obj_clear_flag(list_head, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* list_title = lv_label_create(list_head);
    lv_label_set_text(list_title, "本地录音");
    lv_obj_set_style_text_font(list_title, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(list_title, UiColorForeground(), 0);
    lv_obj_clear_flag(list_title, LV_OBJ_FLAG_CLICKABLE);

    s_ui.count_lbl = lv_label_create(list_head);
    lv_label_set_text(s_ui.count_lbl, "0 条");
    lv_obj_set_style_text_font(s_ui.count_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.count_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.count_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 列表卡片占位（内容在 RebuildHome 里重建）
    s_ui.list_card = lv_obj_create(home);
    lv_obj_remove_style_all(s_ui.list_card);
    lv_obj_set_pos(s_ui.list_card, 0, kListTop);
    lv_obj_set_size(s_ui.list_card, 10, 10);
    s_ui.page_lbl = lv_label_create(home);
    lv_label_set_text(s_ui.page_lbl, "");
    lv_obj_align(s_ui.page_lbl, LV_ALIGN_TOP_MID, 0, kListTop + 4 * kRowH + 30);
    lv_obj_set_style_text_font(s_ui.page_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.page_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.page_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 底部说明
    lv_obj_t* hint1 = lv_label_create(home);
    lv_label_set_text(hint1, "录音保存在 SD 卡 recordings/ 目录");
    lv_obj_align(hint1, LV_ALIGN_BOTTOM_MID, 0, -118);
    lv_obj_set_style_text_font(hint1, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint1, UiColorForeground(), 0);
    lv_obj_clear_flag(hint1, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hint2 = lv_label_create(home);
    lv_label_set_text(hint2, "录音时同步上传并实时转写，停止后自动生成会议纪要");
    lv_obj_align(hint2, LV_ALIGN_BOTTOM_MID, 0, -84);
    lv_obj_set_style_text_font(hint2, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint2, UiColorForeground(), 0);
    lv_obj_clear_flag(hint2, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hint_line = lv_obj_create(home);
    lv_obj_remove_style_all(hint_line);
    lv_obj_set_size(hint_line, LV_HOR_RES - 2 * kMargin - 8, 1);
    lv_obj_align(hint_line, LV_ALIGN_BOTTOM_MID, 0, -52);
    lv_obj_set_style_bg_color(hint_line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(hint_line, LV_OPA_COVER, 0);
    DisableScroll(hint_line);
    lv_obj_clear_flag(hint_line, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hint3 = lv_label_create(home);
    lv_label_set_text(hint3, "录音文件默认保留在本地，删除前不会自动清理");
    lv_obj_align(hint3, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_text_font(hint3, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint3, UiColorForeground(), 0);
    lv_obj_clear_flag(hint3, LV_OBJ_FLAG_CLICKABLE);

    // ---- 录音中页面 ----
    lv_obj_t* rec = lv_obj_create(content);
    s_ui.rec_view = rec;
    lv_obj_remove_style_all(rec);
    lv_obj_set_pos(rec, 0, 0);
    lv_obj_set_size(rec, LV_HOR_RES, s_ui.content_h);
    lv_obj_set_style_bg_opa(rec, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(rec, kMargin, 0);
    lv_obj_set_style_pad_top(rec, 6, 0);
    DisableScroll(rec);
    lv_obj_clear_flag(rec, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(rec, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* rec_header = lv_obj_create(rec);
    lv_obj_remove_style_all(rec_header);
    lv_obj_set_pos(rec_header, 0, 0);
    lv_obj_set_width(rec_header, lv_pct(100));
    lv_obj_set_height(rec_header, kHeaderH);
    lv_obj_set_style_bg_opa(rec_header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(rec_header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rec_header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(rec_header);
    lv_obj_clear_flag(rec_header, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* rec_back = lv_obj_create(rec_header);
    lv_obj_remove_style_all(rec_back);
    lv_obj_set_size(rec_back, 56, kHeaderH);
    lv_obj_set_style_bg_opa(rec_back, LV_OPA_TRANSP, 0);
    DisableScroll(rec_back);
    lv_obj_add_flag(rec_back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(rec_back, 10);
    HapticAttachClick(rec_back);
    lv_obj_add_event_cb(rec_back, OnRecBackClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* rec_back_icon = lv_label_create(rec_back);
    lv_label_set_text(rec_back_icon, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(rec_back_icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(rec_back_icon, UiColorForeground(), 0);
    lv_obj_center(rec_back_icon);
    lv_obj_clear_flag(rec_back_icon, LV_OBJ_FLAG_CLICKABLE);

    s_ui.rec_title = lv_label_create(rec_header);
    lv_label_set_text(s_ui.rec_title, "正在录音");
    lv_obj_set_style_text_font(s_ui.rec_title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.rec_title, UiColorForeground(), 0);
    lv_obj_set_style_pad_left(s_ui.rec_title, 12, 0);
    lv_obj_clear_flag(s_ui.rec_title, LV_OBJ_FLAG_CLICKABLE);

    s_ui.rec_timer = lv_label_create(rec);
    lv_label_set_text(s_ui.rec_timer, "00:00:00");
    // 160px 字体行高为 214px；label 必须至少和行高一样高，再以中心为轴心缩放到 154/256
    // （约 0.60 倍、视觉高约 129px），否则数字顶部/底部会被 label 自身裁掉。
    // 宽度取整屏（在 rec 内容区向左偏移 kMargin 抵消内边距），避免 8 位时长的左右边被裁。
    lv_obj_set_pos(s_ui.rec_timer, -kMargin, 32);
    lv_obj_set_width(s_ui.rec_timer, LV_HOR_RES);
    lv_obj_set_height(s_ui.rec_timer, 214);
    lv_label_set_long_mode(s_ui.rec_timer, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_ui.rec_timer, &font_misans_regular_160_2, 0);
    lv_obj_set_style_text_color(s_ui.rec_timer, UiColorForeground(), 0);
    lv_obj_set_style_text_align(s_ui.rec_timer, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_transform_scale(s_ui.rec_timer, 154, 0);
    lv_obj_set_style_transform_pivot_x(s_ui.rec_timer, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(s_ui.rec_timer, lv_pct(50), 0);
    lv_obj_clear_flag(s_ui.rec_timer, LV_OBJ_FLAG_CLICKABLE);

    s_ui.rec_sub = lv_label_create(rec);
    lv_label_set_text(s_ui.rec_sub, "录音中 · 16 kHz 单声道 · 已写入 SD 卡");
    lv_obj_set_pos(s_ui.rec_sub, 0, 226);
    lv_obj_set_width(s_ui.rec_sub, LV_HOR_RES - 2 * kMargin);
    lv_obj_set_height(s_ui.rec_sub, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(s_ui.rec_sub, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.rec_sub, UiColorForeground(), 0);
    lv_obj_set_style_text_align(s_ui.rec_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(s_ui.rec_sub, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* meter = lv_obj_create(rec);
    lv_obj_remove_style_all(meter);
    lv_obj_set_size(meter, 16 * 7 + 15 * 6, 90);
    lv_obj_align(meter, LV_ALIGN_TOP_MID, 0, 286);
    lv_obj_set_style_bg_opa(meter, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meter, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meter, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meter, 6, 0);
    DisableScroll(meter);
    lv_obj_clear_flag(meter, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < kMeterBars; ++i) {
        lv_obj_t* bar = lv_obj_create(meter);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 7, kMeterPatterns[0][i]);
        lv_obj_set_style_radius(bar, 4, 0);
        lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        DisableScroll(bar);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        s_ui.rec_meter[i] = bar;
    }

    lv_obj_t* meter_lbl = lv_label_create(rec);
    lv_label_set_text(meter_lbl, "麦克风电平");
    lv_obj_align(meter_lbl, LV_ALIGN_TOP_MID, 0, 384);
    lv_obj_set_style_text_font(meter_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(meter_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(meter_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 操作按钮：暂停（白底） + 停止并保存（黑底）
    lv_obj_t* pause_btn = MakeSolidButton(rec, 0, 0, 220, 92, 26, "暂停", false, OnPauseClicked);
    lv_obj_align(pause_btn, LV_ALIGN_TOP_LEFT, 0, 452);
    s_ui.rec_pause_lbl = lv_obj_get_child(pause_btn, 0);

    lv_obj_t* stop_btn = MakeSolidButton(rec, 0, 0, 260, 92, 26, "停止并保存", true, OnStopClicked);
    lv_obj_align(stop_btn, LV_ALIGN_TOP_RIGHT, 0, 452);

    // 提示卡
    lv_obj_t* note = MakeCard(rec, 0, 0, LV_HOR_RES - 2 * kMargin, 156, 18);
    lv_obj_align(note, LV_ALIGN_TOP_MID, 0, 596);
    lv_obj_set_style_pad_hor(note, 26, 0);
    lv_obj_set_style_pad_ver(note, 20, 0);
    lv_obj_set_flex_flow(note, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(note, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(note, 10, 0);
    lv_obj_t* note_title = lv_label_create(note);
    lv_label_set_text(note_title, "录音期间不会自动待机或关机");
    lv_obj_set_width(note_title, lv_pct(100));
    lv_obj_set_style_text_font(note_title, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(note_title, UiColorForeground(), 0);
    lv_obj_clear_flag(note_title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* note_body = lv_label_create(note);
    lv_label_set_text(note_body, "停止后立即保存到本地；如果已联网，会自动上传并转写。\n按返回键会先确认，不会直接丢弃当前录音。");
    lv_obj_set_width(note_body, lv_pct(100));
    lv_obj_set_height(note_body, LV_SIZE_CONTENT);
    lv_label_set_long_mode(note_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(note_body, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(note_body, UiColorForeground(), 0);
    lv_obj_clear_flag(note_body, LV_OBJ_FLAG_CLICKABLE);

    // 实时转写卡片：录音时同步上传，显示云端增量转写的最新片段
    lv_obj_t* live_card = MakeCard(rec, 0, 0, LV_HOR_RES - 2 * kMargin, 292, 18);
    lv_obj_align(live_card, LV_ALIGN_TOP_MID, 0, 776);
    lv_obj_set_style_pad_hor(live_card, 26, 0);
    lv_obj_set_style_pad_ver(live_card, 20, 0);
    lv_obj_set_flex_flow(live_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(live_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(live_card, 12, 0);

    lv_obj_t* live_header = lv_obj_create(live_card);
    lv_obj_remove_style_all(live_header);
    lv_obj_set_width(live_header, lv_pct(100));
    lv_obj_set_height(live_header, 32);
    lv_obj_set_style_bg_opa(live_header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(live_header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(live_header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(live_header);
    lv_obj_clear_flag(live_header, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* live_title = lv_label_create(live_header);
    lv_label_set_text(live_title, "实时转写");
    lv_obj_set_style_text_font(live_title, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(live_title, UiColorForeground(), 0);
    lv_obj_clear_flag(live_title, LV_OBJ_FLAG_CLICKABLE);

    s_ui.rec_live_status = lv_label_create(live_header);
    lv_label_set_text(s_ui.rec_live_status, "");
    lv_obj_set_style_text_font(s_ui.rec_live_status, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.rec_live_status, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.rec_live_status, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* live_line = lv_obj_create(live_card);
    lv_obj_remove_style_all(live_line);
    lv_obj_set_width(live_line, lv_pct(100));
    lv_obj_set_height(live_line, 1);
    lv_obj_set_style_bg_color(live_line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(live_line, LV_OPA_COVER, 0);
    DisableScroll(live_line);
    lv_obj_clear_flag(live_line, LV_OBJ_FLAG_CLICKABLE);

    s_ui.rec_live_body = lv_label_create(live_card);
    lv_label_set_text(s_ui.rec_live_body, "");
    lv_obj_set_width(s_ui.rec_live_body, lv_pct(100));
    lv_obj_set_height(s_ui.rec_live_body, 128);
    lv_label_set_long_mode(s_ui.rec_live_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ui.rec_live_body, UiFont(UiFontRole::Body), 0);
    lv_obj_set_style_text_color(s_ui.rec_live_body, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(s_ui.rec_live_body, 6, 0);
    lv_obj_clear_flag(s_ui.rec_live_body, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* live_hint = lv_label_create(live_card);
    lv_label_set_text(live_hint, "录音时同步上传并转写，停止后自动生成会议纪要");
    lv_obj_set_style_text_font(live_hint, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(live_hint, UiColorForeground(), 0);
    lv_obj_clear_flag(live_hint, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* rec_hint = lv_label_create(rec);
    lv_label_set_text(rec_hint, "最长 4 小时，到达后自动停止并保存");
    lv_obj_align(rec_hint, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_style_text_font(rec_hint, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(rec_hint, UiColorForeground(), 0);
    lv_obj_clear_flag(rec_hint, LV_OBJ_FLAG_CLICKABLE);

    // ---- 详情 Sheet 容器（覆盖 content 区域） ----
    lv_obj_t* detail = lv_obj_create(content);
    s_ui.detail = detail;
    lv_obj_remove_style_all(detail);
    lv_obj_set_pos(detail, 0, 0);
    lv_obj_set_size(detail, LV_HOR_RES, s_ui.content_h);
    lv_obj_set_style_bg_opa(detail, LV_OPA_TRANSP, 0);
    DisableScroll(detail);
    lv_obj_add_flag(detail, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(detail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(detail, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
            CloseDetail();
        }
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* sheet = lv_obj_create(detail);
    s_ui.sheet = sheet;
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, kSheetW, 712);
    lv_obj_align(sheet, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(sheet, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sheet, UiColorForeground(), 0);
    lv_obj_set_style_border_width(sheet, 2, 0);
    lv_obj_set_style_radius(sheet, 24, 0);
    lv_obj_set_style_clip_corner(sheet, true, 0);
    DisableScroll(sheet);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(sheet, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
            lv_event_stop_bubbling(e);
        }
    }, LV_EVENT_CLICKED, nullptr);

    // ---- 文档阅读视图 ----
    lv_obj_t* doc = lv_obj_create(content);
    s_ui.doc_view = doc;
    lv_obj_remove_style_all(doc);
    lv_obj_set_pos(doc, 0, 0);
    lv_obj_set_size(doc, LV_HOR_RES, s_ui.content_h);
    lv_obj_set_style_bg_color(doc, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(doc, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(doc, kMargin, 0);
    lv_obj_set_style_pad_top(doc, 6, 0);
    lv_obj_set_style_pad_bottom(doc, 12, 0);
    DisableScroll(doc);
    lv_obj_add_flag(doc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(doc, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
            lv_event_stop_bubbling(e);
        }
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(doc, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* doc_header = lv_obj_create(doc);
    lv_obj_remove_style_all(doc_header);
    lv_obj_set_pos(doc_header, 0, 0);
    lv_obj_set_width(doc_header, lv_pct(100));
    lv_obj_set_height(doc_header, kHeaderH);
    lv_obj_set_style_bg_opa(doc_header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(doc_header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(doc_header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(doc_header);
    lv_obj_clear_flag(doc_header, LV_OBJ_FLAG_CLICKABLE);

    MakeCircleBack(doc_header, 0, 0, 56, OnDocBackClicked);

    s_ui.doc_title = lv_label_create(doc_header);
    lv_label_set_text(s_ui.doc_title, "会议纪要");
    lv_label_set_long_mode(s_ui.doc_title, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(s_ui.doc_title, 1);
    lv_obj_set_style_text_font(s_ui.doc_title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.doc_title, UiColorForeground(), 0);
    lv_obj_set_style_pad_left(s_ui.doc_title, 12, 0);
    lv_obj_clear_flag(s_ui.doc_title, LV_OBJ_FLAG_CLICKABLE);

    s_ui.doc_body = lv_label_create(doc);
    lv_label_set_text(s_ui.doc_body, "");
    lv_obj_set_pos(s_ui.doc_body, 0, kHeaderH + 10);
    lv_obj_set_width(s_ui.doc_body, lv_pct(100));
    lv_obj_set_height(s_ui.doc_body, s_ui.content_h - kHeaderH - 90);
    lv_label_set_long_mode(s_ui.doc_body, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_ui.doc_body, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.doc_body, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(s_ui.doc_body, 8, 0);
    lv_obj_clear_flag(s_ui.doc_body, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* doc_footer = lv_obj_create(doc);
    lv_obj_remove_style_all(doc_footer);
    lv_obj_set_width(doc_footer, lv_pct(100));
    lv_obj_set_height(doc_footer, 44);
    lv_obj_align(doc_footer, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_pad_hor(doc_footer, 0, 0);
    lv_obj_set_style_pad_bottom(doc_footer, 12, 0);
    lv_obj_set_style_bg_opa(doc_footer, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(doc_footer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(doc_footer, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(doc_footer);
    lv_obj_clear_flag(doc_footer, LV_OBJ_FLAG_CLICKABLE);

    auto make_page_btn = [&](const char* text, lv_event_cb_t cb) {
        lv_obj_t* btn = lv_label_create(doc_footer);
        lv_label_set_text(btn, text);
        lv_obj_set_style_text_font(btn, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_pad_all(btn, 10, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(btn, 10);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
        return btn;
    };
    s_ui.doc_prev = make_page_btn("上一页", OnDocPrev);
    s_ui.doc_next = make_page_btn("下一页", OnDocNext);

    s_ui.doc_page = lv_label_create(doc_footer);
    lv_label_set_text(s_ui.doc_page, "1 / 1");
    lv_obj_set_style_text_font(s_ui.doc_page, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.doc_page, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.doc_page, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_update_layout(scr);
    VkKey_AttachScreen(scr, "recorder", VkKeyScreenDesc{RecorderScreen::Create, OnVkKey, nullptr, nullptr, nullptr,
                                                         nullptr, nullptr, nullptr, nullptr});
    s_page.Bind(scr, {Tick, [](UiPagePowerEvent) {}, nullptr, 200});
    s_page_gen = s_page.Generation();
    return scr;
}
