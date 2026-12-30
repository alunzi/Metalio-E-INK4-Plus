#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <font_awesome.h>
#include "ui/apps/checklist/checklist_screen.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "business/checklist/checklist_cache.h"
#include "business/checklist/checklist_service.h"
#include "business/checklist/checklist_voice.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/apps/checklist/checklist_screen_priv.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/binding_panel.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/input/vk_page_repeat.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

LV_FONT_DECLARE(font_awesome_30_1);

// 布局按 ui-preview/checklist_redesign_design.html（684×1216）实现：
// 页头（标题 + 多选/刷新文字入口）→ 胶囊分段（待办 N / 已完成 N）→ 提示条 →
// 日期分组卡片列表（圆形勾选圈 + 标题 + 时间）→ 语音面板 → 提示行 → 底部按住说话。
static constexpr lv_coord_t kTPageMargin = 36;
static constexpr lv_coord_t kTHeaderH = 58;
static constexpr lv_coord_t kTSegH = 58;
static constexpr lv_coord_t kTSegRadius = 14;
static constexpr lv_coord_t kTSegInset = 3;
static constexpr lv_coord_t kTBannerH = 76;
static constexpr lv_coord_t kTGroupTitleH = 36;
static constexpr lv_coord_t kTRowH = 100;
static constexpr lv_coord_t kTCardRadius = 18;
static constexpr lv_coord_t kTCheckD = 44;
static constexpr lv_coord_t kTCheckBorder = 2;
static constexpr lv_coord_t kTPttH = 92;
static constexpr lv_coord_t kTPttRadius = 28;
static constexpr lv_coord_t kTVoicePanelH = 104;
static constexpr lv_coord_t kTHintH = 32;
static constexpr lv_coord_t kTActionGap = 18;
static constexpr int kRowsPerPage = 4;
static constexpr intptr_t kSeparatorMarker = -1;
static constexpr int64_t kSyncThrottleUs = 3000000;  // 手动同步最短间隔 3s
static constexpr int kStatusClearMs = 2500;
static constexpr int kBannerUndoKeepMs = 300000;    // 撤销提示保留 5 分钟

using ChecklistScreenItem = ChecklistItem;

enum class VoiceUiState { Idle, Capturing, Recognizing };

struct ChecklistScreenUiState {
    lv_obj_t* screen = nullptr;
    lv_obj_t* seg_btns[2] = {};
    lv_obj_t* seg_lbls[2] = {};
    lv_obj_t* multi_action = nullptr;
    lv_obj_t* multi_lbl = nullptr;
    lv_obj_t* refresh_action = nullptr;
    lv_obj_t* banner = nullptr;
    lv_obj_t* banner_dot_lbl = nullptr;
    lv_obj_t* banner_lbl = nullptr;
    lv_obj_t* banner_undo = nullptr;
    lv_obj_t* list_host = nullptr;
    lv_obj_t* empty_lbl = nullptr;
    lv_obj_t* page_lbl = nullptr;
    lv_obj_t* hint_lbl = nullptr;
    lv_obj_t* ptt_btn = nullptr;
    lv_obj_t* ptt_lbl = nullptr;
    lv_obj_t* voice_panel = nullptr;
    lv_obj_t* voice_title = nullptr;
    lv_obj_t* voice_sub = nullptr;
    lv_obj_t* voice_timer = nullptr;
    lv_obj_t* bottom_bar = nullptr;  // 提示行 + 语音按钮，多选时隐藏
    lv_obj_t* multi_bar = nullptr;
    lv_obj_t* multi_count_lbl = nullptr;
    lv_obj_t* multi_complete_sep = nullptr;
    lv_obj_t* multi_complete_btn = nullptr;
    lv_obj_t* dialog = nullptr;
    lv_obj_t* dialog_msg = nullptr;
    lv_obj_t* dialog_complete_btn = nullptr;
};

static ChecklistScreenUiState s_ui;
static bool s_screen_alive = false;
static std::vector<ChecklistScreenItem> s_items;
static std::vector<int> s_filtered;      // 当前 Tab 的条目下标（按日期分组顺序）
static std::vector<uint8_t> s_selected;  // 多选时与 s_items 等长，非零表示选中
static bool s_multi = false;
static int s_tab = 0;  // 0=待办 1=已完成
static int s_list_page = 0;
static int s_pending_action_idx = -1;
static ChecklistRequest s_request;
static uint32_t s_cache_revision = 0;
static bool s_dialog_open = false;
static UiPageLifecycle s_page;
static uint32_t s_page_generation = 0;
static int64_t s_cache_retry_at = 0;
static int64_t s_last_user_sync_us = 0;

// 提示条（替代原页头状态文字）：成功/错误消息；语音新增成功后带「撤销」
static bool s_banner_visible = false;
static int64_t s_banner_clear_at = 0;
static char s_banner_text[128] = {};
static char s_undo_id[CHECKLIST_CACHE_ID_LEN] = {};
static int64_t s_undo_clear_at = 0;
static char s_new_id[CHECKLIST_CACHE_ID_LEN] = {};  // 语音刚新增的条目标记「新」

// 语音状态
static VoiceUiState s_voice = VoiceUiState::Idle;
static int64_t s_voice_started_us = 0;
static int s_voice_last_sec = -1;
static bool s_refresh_from_voice = false;

static const lv_font_t* ChecklistFont() {
    return UiFont();
}

static UiModal s_window_modal;

static void SetStatusText(const char* text, bool auto_clear = false);
static void ClearBanner();
static void ClearUndo();
static void HideActionDialog();
static void RebuildListPage();
static bool AnyWorkerBusy();
static bool SubmitChecklist(ChecklistOperation operation, std::vector<std::string> ids = {}, bool batch = false);

static void DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

static bool ItemIsDone(const ChecklistScreenItem& item) {
    return std::strcmp(item.status, "done") == 0;
}

static bool ItemInCurrentTab(const ChecklistScreenItem& item) {
    return s_tab == 1 ? ItemIsDone(item) : !ItemIsDone(item);
}

static int CountTab(int tab) {
    int n = 0;
    for (const auto& item : s_items) {
        if ((tab == 1) == ItemIsDone(item)) {
            ++n;
        }
    }
    return n;
}

static void LocalToday(char out[11], time_t* now_out = nullptr) {
    out[0] = '\0';
    const time_t now = time(nullptr);
    if (now_out != nullptr) {
        *now_out = now;
    }
    struct tm tm_now{};
    if (localtime_r(&now, &tm_now) != nullptr && tm_now.tm_year + 1900 >= 2020) {
        strftime(out, 11, "%Y-%m-%d", &tm_now);
    }
}

static const char* ShortDate(const char* date) {
    if (date == nullptr) {
        return "";
    }
    return std::strlen(date) >= 10 ? date + 5 : date;
}

// 分组标题：今天 · MM-DD / 明天 · MM-DD / MM-DD / 已完成
static void FormatGroupTitle(char* out, size_t out_sz, const char* plan_date, bool done) {
    if (out == nullptr || out_sz == 0) {
        return;
    }
    if (plan_date == nullptr || plan_date[0] == '\0') {
        std::snprintf(out, out_sz, "%s", done ? "已完成" : "未安排日期");
        return;
    }
    char today[11];
    time_t now = 0;
    LocalToday(today, &now);
    if (today[0] != '\0' && std::strcmp(plan_date, today) == 0) {
        std::snprintf(out, out_sz, done ? "今天 · %s 已完成" : "今天 · %s", ShortDate(plan_date));
        return;
    }
    if (now > 0) {
        struct tm tmr{};
        const time_t next = now + 86400;
        char tomorrow[11] = {};
        if (localtime_r(&next, &tmr) != nullptr) {
            strftime(tomorrow, sizeof(tomorrow), "%Y-%m-%d", &tmr);
            if (std::strcmp(plan_date, tomorrow) == 0) {
                std::snprintf(out, out_sz, done ? "明天 · %s 已完成" : "明天 · %s", ShortDate(plan_date));
                return;
            }
        }
    }
    std::snprintf(out, out_sz, done ? "%s 已完成" : "%s", ShortDate(plan_date));
}

// 行副标题：仅显示时间（日期已在分组标题）
static void FormatRowMeta(char* out, size_t out_sz, const ChecklistScreenItem& item) {
    if (out == nullptr || out_sz == 0) {
        return;
    }
    out[0] = '\0';
    if (item.plan_time[0] != '\0') {
        std::snprintf(out, out_sz, "%.5s", item.plan_time);
    }
}

// 语音新增提示里的时间：明天 09:00 / 09:00 / 2026-12-31
static void FormatAddedMeta(char* out, size_t out_sz, const char* plan_date, const char* plan_time) {
    if (out == nullptr || out_sz == 0) {
        return;
    }
    out[0] = '\0';
    if ((plan_date == nullptr || plan_date[0] == '\0') && (plan_time == nullptr || plan_time[0] == '\0')) {
        return;
    }
    char date_buf[24] = {};
    if (plan_date != nullptr && plan_date[0] != '\0') {
        char today[11];
        time_t now = 0;
        LocalToday(today, &now);
        bool labeled = false;
        if (today[0] != '\0' && std::strcmp(plan_date, today) == 0) {
            std::snprintf(date_buf, sizeof(date_buf), "今天");
            labeled = true;
        } else if (now > 0) {
            struct tm tmr{};
            const time_t next = now + 86400;
            char tomorrow[11] = {};
            if (localtime_r(&next, &tmr) != nullptr) {
                strftime(tomorrow, sizeof(tomorrow), "%Y-%m-%d", &tmr);
                if (std::strcmp(plan_date, tomorrow) == 0) {
                    std::snprintf(date_buf, sizeof(date_buf), "明天");
                    labeled = true;
                }
            }
        }
        if (!labeled) {
            std::snprintf(date_buf, sizeof(date_buf), "%s", ShortDate(plan_date));
        }
    }
    const bool has_time = plan_time != nullptr && plan_time[0] != '\0';
    if (date_buf[0] != '\0' && has_time) {
        std::snprintf(out, out_sz, "%s %.5s", date_buf, plan_time);
    } else if (date_buf[0] != '\0') {
        std::snprintf(out, out_sz, "%s", date_buf);
    } else {
        std::snprintf(out, out_sz, "%.5s", plan_time);
    }
}

static void ResetMultiSelection() {
    s_multi = false;
    s_selected.clear();
}

static void RefreshFooterMode();  // 前置

static bool LoadChecklistItems(bool reset_view) {
    if (esp_timer_get_time() < s_cache_retry_at) {
        return false;
    }
    if (!ChecklistCopyItems(s_items, s_cache_revision)) {
        s_cache_retry_at = esp_timer_get_time() + 5000000;
        SetStatusText(LangString_COMMON_MEMORY_RETRY, true);
        return false;
    }
    if (reset_view) {
        HideActionDialog();
        s_list_page = 0;
        ResetMultiSelection();
    }
    return true;
}

static void ApplyFromCache() {
    if (LoadChecklistItems(true)) {
        ClearBanner();
        RebuildListPage();
    }
}

static int ListPageCount() {
    if (s_filtered.empty()) {
        return 1;
    }
    return (static_cast<int>(s_filtered.size()) + kRowsPerPage - 1) / kRowsPerPage;
}

static void RefreshPageLbl() {
    if (s_ui.page_lbl == nullptr) {
        return;
    }
    const int pages = ListPageCount();
    if (pages <= 1) {
        lv_label_set_text(s_ui.page_lbl, "");
        return;
    }
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d / %d", s_list_page + 1, pages);
    lv_label_set_text(s_ui.page_lbl, buf);
}

static void EnsureActionDialog();
static void ScheduleUpdate(int idx, ChecklistOperation action);
static void ScheduleBatch(ChecklistOperation operation);
static void RefreshTabUi();
static void RebuildListPage();
static void UpdateVoiceUi();
static void UpdateMultiActionLabel();

static void SyncSelectedSize() {
    if (s_selected.size() != s_items.size()) {
        s_selected.assign(s_items.size(), 0);
    }
}

static int SelectedCount() {
    SyncSelectedSize();
    int n = 0;
    for (uint8_t v : s_selected) {
        if (v != 0) {
            ++n;
        }
    }
    return n;
}

static bool ItemSelected(int idx) {
    SyncSelectedSize();
    return idx >= 0 && idx < static_cast<int>(s_selected.size()) && s_selected[static_cast<size_t>(idx)] != 0;
}

static void ToggleItemSelected(int idx) {
    SyncSelectedSize();
    if (idx < 0 || idx >= static_cast<int>(s_selected.size())) {
        return;
    }
    s_selected[static_cast<size_t>(idx)] = s_selected[static_cast<size_t>(idx)] ? 0 : 1;
}

// 多选时补丁式更新勾选框，避免整页重绘
static void PatchVisibleRowCheckMarks() {
    if (!s_screen_alive || s_ui.list_host == nullptr) {
        return;
    }
    // 每个卡片内行带右端多选框；遍历卡片/行更新
    const uint32_t cards = lv_obj_get_child_count(s_ui.list_host);
    for (uint32_t c = 0; c < cards; ++c) {
        lv_obj_t* card = lv_obj_get_child(s_ui.list_host, c);
        if (card == nullptr) {
            continue;
        }
        const uint32_t rows = lv_obj_get_child_count(card);
        for (uint32_t i = 0; i < rows; ++i) {
            lv_obj_t* row = lv_obj_get_child(card, i);
            const void* row_ud = row != nullptr ? lv_obj_get_user_data(row) : nullptr;
            if (row == nullptr || reinterpret_cast<intptr_t>(row_ud) == kSeparatorMarker) {
                continue;
            }
            const int index = static_cast<int>(reinterpret_cast<intptr_t>(row_ud));
            const uint32_t n = lv_obj_get_child_count(row);
            if (n == 0) {
                continue;
            }
            lv_obj_t* check = lv_obj_get_child(row, n - 1);
            lv_obj_set_flag(check, LV_OBJ_FLAG_HIDDEN, !s_multi);
            ScreenSetSelectionCheckMark(check, UiFont(UiFontRole::CaptionEmphasis), s_multi && ItemSelected(index));
        }
    }
    RefreshFooterMode();
}

static void EnterMultiModeSelect(int idx) {
    HideActionDialog();
    try {
        s_selected.assign(s_items.size(), 0);
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "operation=enter_selection stage=allocate result=no_memory items=%zu", s_items.size());
        SetStatusText(LangString_COMMON_MEMORY_RETRY, true);
        return;
    }
    if (idx >= 0 && idx < static_cast<int>(s_selected.size())) {
        s_selected[static_cast<size_t>(idx)] = 1;
    }
    s_multi = true;
    UpdateMultiActionLabel();
    RefreshFooterMode();
    PatchVisibleRowCheckMarks();
}

static void OnUndoClicked(lv_event_t* e);

// 创建一个可点的文字（页头与多选栏操作）
static lv_obj_t* MakePlainTextButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, const lv_font_t* font) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font != nullptr ? font : UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_add_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(lbl, 14);
    HapticAttachClick(lbl);
    if (cb != nullptr) {
        lv_obj_add_event_cb(lbl, cb, LV_EVENT_CLICKED, nullptr);
    }
    return lbl;
}

static void OnRowClicked(lv_event_t* e);
static void OnRowLongPressed(lv_event_t* e);
static void OnCheckClicked(lv_event_t* e);
static void OnDialogBackdropClicked(lv_event_t* e);
static void OnDialogDelete(lv_event_t* e);
static void OnDialogComplete(lv_event_t* e);
static void OnTabClicked(lv_event_t* e);
static void OnMultiCancel(lv_event_t* e);
static void OnMultiSelectAll(lv_event_t* e);
static void OnMultiDelete(lv_event_t* e);
static void OnMultiComplete(lv_event_t* e);
static void OnSyncClicked(lv_event_t* e);
static void OnMultiToggle(lv_event_t* e);
static void OnPttPressed(lv_event_t* e);
static void OnPttReleased(lv_event_t* e);

static lv_obj_t* CreateCircleCheck(lv_obj_t* row, bool done) {
    lv_obj_t* check = lv_obj_create(row);
    lv_obj_remove_style_all(check);
    lv_obj_set_size(check, kTCheckD, kTCheckD);
    lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(check, kTCheckBorder, 0);
    lv_obj_set_style_border_color(check, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(check, done ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(check, LV_OPA_COVER, 0);
    DisableScroll(check);
    lv_obj_add_flag(check, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(check, 8);
    HapticAttachClick(check);
    lv_obj_add_event_cb(check, OnCheckClicked, LV_EVENT_CLICKED, lv_obj_get_user_data(row));
    if (done) {
        lv_obj_t* mark = lv_label_create(check);
        lv_label_set_text(mark, "√");
        lv_obj_set_style_text_font(mark, UiFont(UiFontRole::CaptionEmphasis), 0);
        lv_obj_set_style_text_color(mark, UiColorBackground(), 0);
        lv_obj_center(mark);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);
    }
    return check;
}

static lv_obj_t* CreateRow(lv_obj_t* card, int idx) {
    const ChecklistScreenItem& item = s_items[static_cast<size_t>(idx)];
    const bool done = ItemIsDone(item);
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, kTRowH);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(row, 20, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 18, 0);
    DisableScroll(row);
    void* idx_ud = reinterpret_cast<void*>(static_cast<intptr_t>(idx));
    lv_obj_set_user_data(row, idx_ud);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, OnRowClicked, LV_EVENT_SHORT_CLICKED, idx_ud);
    lv_obj_add_event_cb(row, OnRowLongPressed, LV_EVENT_LONG_PRESSED, idx_ud);

    CreateCircleCheck(row, done);

    lv_obj_t* text_col = lv_obj_create(row);
    lv_obj_remove_style_all(text_col);
    lv_obj_set_flex_grow(text_col, 1);
    lv_obj_set_height(text_col, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(text_col, 2, 0);
    DisableScroll(text_col);
    lv_obj_clear_flag(text_col, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* name = lv_label_create(text_col);
    lv_label_set_text(name, item.title);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_width(name, lv_pct(100));
    lv_obj_set_style_text_font(name, done ? UiFont(UiFontRole::Caption) : UiFont(UiFontRole::Body), 0);
    lv_obj_set_style_text_color(name, UiColorForeground(), 0);
    lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);

    char meta[24];
    FormatRowMeta(meta, sizeof(meta), item);
    if (meta[0] != '\0') {
        lv_obj_t* hint = lv_label_create(text_col);
        lv_label_set_text(hint, meta);
        lv_obj_set_style_text_font(hint, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    }

    if (s_new_id[0] != '\0' && std::strcmp(item.id, s_new_id) == 0) {
        lv_obj_t* chip = lv_obj_create(row);
        lv_obj_remove_style_all(chip);
        lv_obj_set_size(chip, 52, 36);
        lv_obj_set_style_bg_color(chip, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(chip, 0, 0);
        DisableScroll(chip);
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* cl = lv_label_create(chip);
        lv_label_set_text(cl, "新");
        lv_obj_set_style_text_font(cl, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(cl, UiColorBackground(), 0);
        lv_obj_center(cl);
        lv_obj_clear_flag(cl, LV_OBJ_FLAG_CLICKABLE);
    }

    // 多选勾选框（行末最后一项，PatchVisibleRowCheckMarks 按最后子项查找）
    const bool selected = s_multi && ItemSelected(idx);
    auto* sel = ScreenCreateSelectionCheckbox(row, 28, UiFont(UiFontRole::CaptionEmphasis), selected);
    lv_obj_set_style_radius(sel, 4, 0);
    lv_obj_set_flag(sel, LV_OBJ_FLAG_HIDDEN, !s_multi);
    return row;
}

static lv_obj_t* CreateGroupCard(lv_obj_t* parent) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, kTCardRadius, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    DisableScroll(card);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
    return card;
}

static void AddSeparator(lv_obj_t* card) {
    lv_obj_t* line = lv_obj_create(card);
    lv_obj_remove_style_all(line);
    lv_obj_set_user_data(line, reinterpret_cast<void*>(kSeparatorMarker));
    lv_obj_set_width(line, lv_pct(100));
    lv_obj_set_height(line, 1);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    DisableScroll(line);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
}

static bool CompareDisplayOrder(const ChecklistScreenItem& a, const ChecklistScreenItem& b, bool done_tab) {
    const bool ea = a.plan_date[0] == '\0';
    const bool eb = b.plan_date[0] == '\0';
    if (ea != eb) {
        return !ea;  // 无日期永远在最后
    }
    const int dcmp = std::strcmp(a.plan_date, b.plan_date);
    if (dcmp != 0) {
        return done_tab ? dcmp > 0 : dcmp < 0;
    }
    const bool ta = a.plan_time[0] == '\0';
    const bool tb = b.plan_time[0] == '\0';
    if (ta != tb) {
        return !ta;
    }
    const int tcmp = std::strcmp(a.plan_time, b.plan_time);
    return done_tab ? tcmp > 0 : tcmp < 0;
}

static void BuildFilteredList() {
    s_filtered.clear();
    for (int i = 0; i < static_cast<int>(s_items.size()); ++i) {
        if (ItemInCurrentTab(s_items[static_cast<size_t>(i)])) {
            s_filtered.push_back(i);
        }
    }
    const bool done_tab = s_tab == 1;
    std::stable_sort(s_filtered.begin(), s_filtered.end(), [done_tab](int ia, int ib) {
        return CompareDisplayOrder(s_items[static_cast<size_t>(ia)], s_items[static_cast<size_t>(ib)], done_tab);
    });
}

static void RebuildListPage() {
    if (!s_screen_alive || s_ui.list_host == nullptr) {
        return;
    }
    lv_obj_clean(s_ui.list_host);
    s_ui.empty_lbl = nullptr;
    BuildFilteredList();
    RefreshTabUi();

    if (s_filtered.empty()) {
        lv_obj_set_style_layout(s_ui.list_host, LV_LAYOUT_NONE, 0);
        s_ui.empty_lbl = lv_label_create(s_ui.list_host);
        lv_label_set_text(s_ui.empty_lbl, s_tab == 1 ? LangString_TASK_EMPTY_DONE : LangString_TASK_EMPTY_TODO);
        lv_obj_set_style_text_font(s_ui.empty_lbl, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(s_ui.empty_lbl, UiColorForeground(), 0);
        lv_obj_center(s_ui.empty_lbl);
        lv_obj_clear_flag(s_ui.empty_lbl, LV_OBJ_FLAG_CLICKABLE);
        RefreshPageLbl();
        RefreshFooterMode();
        return;
    }

    lv_obj_set_style_layout(s_ui.list_host, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(s_ui.list_host, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ui.list_host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_ui.list_host, 10, 0);

    const int pages = ListPageCount();
    if (s_list_page < 0) {
        s_list_page = 0;
    }
    if (s_list_page >= pages) {
        s_list_page = pages - 1;
    }
    const int start = s_list_page * kRowsPerPage;
    const int end = std::min<int>(start + kRowsPerPage, static_cast<int>(s_filtered.size()));

    lv_obj_t* card = nullptr;
    const ChecklistScreenItem* prev = nullptr;
    for (int k = start; k < end; ++k) {
        const int idx = s_filtered[static_cast<size_t>(k)];
        const ChecklistScreenItem& item = s_items[static_cast<size_t>(idx)];
        const bool new_group = prev == nullptr || std::strcmp(prev->plan_date, item.plan_date) != 0;
        if (new_group) {
            char title[40];
            FormatGroupTitle(title, sizeof(title), item.plan_date, s_tab == 1);
            lv_obj_t* glabel = lv_label_create(s_ui.list_host);
            lv_label_set_text(glabel, title);
            lv_obj_set_height(glabel, kTGroupTitleH);
            lv_obj_set_style_pad_left(glabel, 12, 0);
            lv_obj_set_style_text_font(glabel, UiFont(UiFontRole::CaptionEmphasis), 0);
            lv_obj_set_style_text_color(glabel, UiColorForeground(), 0);
            lv_obj_clear_flag(glabel, LV_OBJ_FLAG_CLICKABLE);

            card = CreateGroupCard(s_ui.list_host);
            prev = &item;
            CreateRow(card, idx);
        } else {
            AddSeparator(card);
            CreateRow(card, idx);
        }
    }
    RefreshPageLbl();
    RefreshFooterMode();
}

static void ShowBanner(const char* text, const char* action, bool dot_ok, int keep_ms) {
    if (!s_screen_alive || s_ui.banner == nullptr) {
        return;
    }
    const char* t = text != nullptr ? text : "";
    strlcpy(s_banner_text, t, sizeof(s_banner_text));
    s_banner_visible = s_banner_text[0] != '\0';
    if (!s_banner_visible) {
        lv_obj_add_flag(s_ui.banner, LV_OBJ_FLAG_HIDDEN);
        s_banner_clear_at = 0;
        return;
    }
    lv_label_set_text(s_ui.banner_lbl, s_banner_text);
    lv_label_set_text(s_ui.banner_dot_lbl, dot_ok ? "√" : "!");
    lv_obj_clear_flag(s_ui.banner, LV_OBJ_FLAG_HIDDEN);
    if (action != nullptr && action[0] != '\0') {
        lv_label_set_text(s_ui.banner_undo, action);
        lv_obj_clear_flag(s_ui.banner_undo, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.banner_undo, LV_OBJ_FLAG_HIDDEN);
    }
    s_banner_clear_at = keep_ms > 0 ? esp_timer_get_time() + static_cast<int64_t>(keep_ms) * 1000 : 0;
}

static void ClearBanner() {
    if (s_ui.banner == nullptr) {
        s_banner_visible = false;
        return;
    }
    ShowBanner("", nullptr, true, 0);
}

// 兼容原有调用点：成功/错误提示统一走提示条，自动收起
static void SetStatusText(const char* text, bool auto_clear) {
    if (!s_screen_alive) {
        return;
    }
    if (text == nullptr || text[0] == '\0') {
        if (!(s_undo_id[0] != '\0' && s_undo_clear_at != 0 && esp_timer_get_time() < s_undo_clear_at)) {
            ClearBanner();
        }
        return;
    }
    // 普通提示取代正在等待的撤销条
    if (s_undo_id[0] != '\0') {
        ClearUndo();
    }
    ShowBanner(text, nullptr, false, auto_clear ? kStatusClearMs : 0);
}

static void ClearUndo() {
    s_undo_id[0] = '\0';
    s_undo_clear_at = 0;
}

static void ShowUndoBanner(const char* text) {
    ShowBanner(text, "撤销", true, 0);
    s_undo_clear_at = esp_timer_get_time() + static_cast<int64_t>(kBannerUndoKeepMs) * 1000;
}

static void OnUndoClicked(lv_event_t*) {
    if (AnyWorkerBusy() || s_undo_id[0] == '\0') {
        return;
    }
    const std::string id = s_undo_id;
    if (SubmitChecklist(ChecklistOperation::Delete, {id})) {
        ClearUndo();
        s_new_id[0] = '\0';
        ShowBanner("已撤销", nullptr, true, 2000);
    } else {
        ShowBanner(LangString_TASK_PLEASE_WAIT, nullptr, false, 2000);
    }
}

// ------------------------------------------------------------------ 语音交互

static void UpdateVoiceUi() {
    if (!s_screen_alive || s_ui.voice_panel == nullptr) {
        return;
    }
    const bool capturing = s_voice == VoiceUiState::Capturing;
    const bool recognizing = s_voice == VoiceUiState::Recognizing;
    if (s_voice == VoiceUiState::Idle) {
        lv_obj_add_flag(s_ui.voice_panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(s_ui.voice_panel, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_ui.voice_title, capturing ? "正在聆听…" : "正在识别…");
        lv_label_set_text(s_ui.voice_sub, capturing ? "松手结束并识别" : "请稍候，马上添加");
        if (s_ui.voice_timer != nullptr) {
            if (capturing) {
                lv_obj_clear_flag(s_ui.voice_timer, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_ui.voice_timer, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    if (s_ui.ptt_lbl != nullptr) {
        const char* ptt_text = capturing ? "松手结束" : (recognizing ? "正在识别…" : "按住说话，添加待办");
        lv_label_set_text(s_ui.ptt_lbl, ptt_text);
    }
}

static void ResetVoiceUi() {
    s_voice = VoiceUiState::Idle;
    s_voice_last_sec = -1;
    if (s_ui.banner != nullptr) {
        UpdateVoiceUi();
    }
}

static void HandleVoiceOutcome(const checklist_voice_outcome_t& out) {
    ResetVoiceUi();
    if (!out.ok) {
        const char* msg = out.error[0] != '\0' ? out.error : "没听清，请再说一次";
        ClearUndo();
        ShowBanner(msg, nullptr, false, 3000);
        RebuildListPage();
        return;
    }
    strlcpy(s_new_id, out.item_id, sizeof(s_new_id));
    strlcpy(s_undo_id, out.item_id, sizeof(s_undo_id));
    char meta[40];
    FormatAddedMeta(meta, sizeof(meta), out.plan_date, out.plan_time);
    char text[128];
    if (meta[0] != '\0') {
        std::snprintf(text, sizeof(text), "已添加：%s · %s", out.title, meta);
    } else {
        std::snprintf(text, sizeof(text), "已添加：%s", out.title);
    }
    ShowUndoBanner(text);
    if (s_tab != 0) {
        s_tab = 0;
        s_list_page = 0;
        RefreshTabUi();
    }
    s_refresh_from_voice = true;
    if (!AnyWorkerBusy()) {
        if (!SubmitChecklist(ChecklistOperation::Refresh)) {
            s_refresh_from_voice = false;
        }
    }
    RebuildListPage();
}

static void TickVoice() {
    if (s_voice != VoiceUiState::Idle) {
        const checklist_voice_state_t module_state = ChecklistVoiceGetState();
        if (s_voice == VoiceUiState::Capturing && module_state == CHECKLIST_VOICE_RECOGNIZING) {
            s_voice = VoiceUiState::Recognizing;
            UpdateVoiceUi();
        }
        if (s_voice == VoiceUiState::Capturing) {
            const int sec = static_cast<int>((esp_timer_get_time() - s_voice_started_us) / 1000000);
            if (sec != s_voice_last_sec && s_ui.voice_timer != nullptr) {
                s_voice_last_sec = sec;
                char buf[12];
                std::snprintf(buf, sizeof(buf), "%02d:%02d", sec / 60, sec % 60);
                lv_label_set_text(s_ui.voice_timer, buf);
            }
        }
        if (module_state == CHECKLIST_VOICE_IDLE) {
            checklist_voice_outcome_t out{};
            if (ChecklistVoicePoll(&out)) {
                HandleVoiceOutcome(out);
            } else {
                // 工作线程被取消或未产出结果：回到空闲
                ResetVoiceUi();
                RebuildListPage();
            }
        }
    }
    if (s_undo_clear_at != 0 && esp_timer_get_time() >= s_undo_clear_at) {
        ClearUndo();
        s_new_id[0] = '\0';
        ClearBanner();
    }
}

static void OnPttPressed(lv_event_t*) {
    if (AnyWorkerBusy() || s_dialog_open || s_multi || s_voice != VoiceUiState::Idle) {
        return;
    }
    if (!ChecklistVoiceStart()) {
        ShowBanner("语音忙，请稍后再试", nullptr, false, 2000);
        return;
    }
    s_voice = VoiceUiState::Capturing;
    s_voice_started_us = esp_timer_get_time();
    s_voice_last_sec = -1;
    ClearUndo();
    s_new_id[0] = '\0';
    if (s_ui.voice_timer != nullptr) {
        lv_label_set_text(s_ui.voice_timer, "00:00");
    }
    UpdateVoiceUi();
}

static void OnPttReleased(lv_event_t*) {
    if (s_voice == VoiceUiState::Capturing) {
        ChecklistVoiceStop();
        // 立即显示识别中，避免松手到下一 Tick 之间的空档
        s_voice = VoiceUiState::Recognizing;
        UpdateVoiceUi();
    }
}

static void RefreshFooterMode() {
    if (s_ui.bottom_bar == nullptr) {
        return;
    }
    if (s_multi) {
        lv_obj_add_flag(s_ui.bottom_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_ui.multi_bar, LV_OBJ_FLAG_HIDDEN);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "已选 %d", SelectedCount());
        lv_label_set_text(s_ui.multi_count_lbl, buf);
        if (s_ui.multi_complete_btn != nullptr) {
            const bool hide_complete = s_tab == 1;
            lv_obj_set_flag(s_ui.multi_complete_btn, LV_OBJ_FLAG_HIDDEN, hide_complete);
            if (s_ui.multi_complete_sep != nullptr) {
                lv_obj_set_flag(s_ui.multi_complete_sep, LV_OBJ_FLAG_HIDDEN, hide_complete);
            }
        }
    } else {
        lv_obj_clear_flag(s_ui.bottom_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_ui.multi_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void UpdateMultiActionLabel() {
    if (s_ui.multi_lbl != nullptr) {
        lv_label_set_text(s_ui.multi_lbl, s_multi ? "取消" : "多选");
    }
}

static void OnMultiToggle(lv_event_t*) {
    if (AnyWorkerBusy() || s_dialog_open) {
        return;
    }
    if (s_multi) {
        ResetMultiSelection();
        SetStatusText("", true);
    } else {
        EnterMultiModeSelect(-1);
    }
    UpdateMultiActionLabel();
    RefreshFooterMode();
    PatchVisibleRowCheckMarks();
}

// --------------------------------------------------------------- 列表与弹框

static void ShowActionDialog(int idx) {
    if (idx < 0 || idx >= static_cast<int>(s_items.size())) {
        return;
    }
    EnsureActionDialog();
    if (s_ui.dialog == nullptr) {
        return;
    }
    s_pending_action_idx = idx;
    const ChecklistScreenItem& item = s_items[static_cast<size_t>(idx)];
    if (s_ui.dialog_msg != nullptr) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "「%s」", item.title);
        lv_label_set_text(s_ui.dialog_msg, buf);
    }
    // 已完成任务不再显示「完成待办」
    if (s_ui.dialog_complete_btn != nullptr) {
        if (ItemIsDone(item)) {
            lv_obj_add_flag(s_ui.dialog_complete_btn, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_ui.dialog_complete_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_clear_flag(s_ui.dialog, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.dialog);
    s_dialog_open = true;
}

static void HideActionDialog() {
    s_pending_action_idx = -1;
    s_dialog_open = false;
    if (s_ui.dialog != nullptr) {
        lv_obj_add_flag(s_ui.dialog, LV_OBJ_FLAG_HIDDEN);
    }
}

static void OnCheckClicked(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= static_cast<int>(s_items.size()) || AnyWorkerBusy()) {
        return;
    }
    if (s_multi) {
        ToggleItemSelected(idx);
        PatchVisibleRowCheckMarks();
        return;
    }
    if (BindingPromptIfNeeded()) {
        return;
    }
    ScheduleUpdate(idx, ItemIsDone(s_items[static_cast<size_t>(idx)]) ? ChecklistOperation::Reopen
                                                                      : ChecklistOperation::Complete);
}

static void OnRowLongPressed(lv_event_t* e) {
    if (AnyWorkerBusy() || s_dialog_open) {
        return;
    }
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= static_cast<int>(s_items.size())) {
        return;
    }
    if (!s_multi) {
        EnterMultiModeSelect(idx);
    } else {
        ToggleItemSelected(idx);
        PatchVisibleRowCheckMarks();
    }
}

static void OnRowClicked(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (AnyWorkerBusy()) {
        return;
    }
    if (s_multi) {
        ToggleItemSelected(idx);
        PatchVisibleRowCheckMarks();
        return;
    }
    ShowActionDialog(idx);
}

static void OnDialogDelete(lv_event_t*) {
    const int idx = s_pending_action_idx;
    HideActionDialog();
    if (idx < 0 || idx >= static_cast<int>(s_items.size()) || BindingPromptIfNeeded()) {
        return;
    }
    const std::string id = s_items[static_cast<size_t>(idx)].id;
    ScreenConfirmDelete(s_ui.screen, [id] {
        const auto found = std::find_if(s_items.begin(), s_items.end(),
                                        [&](const auto& item) { return item.id == id; });
        if (found != s_items.end()) {
            ScheduleUpdate(static_cast<int>(found - s_items.begin()), ChecklistOperation::Delete);
        }
    });
}

static void OnDialogComplete(lv_event_t*) {
    const int idx = s_pending_action_idx;
    HideActionDialog();
    if (idx < 0 || idx >= static_cast<int>(s_items.size()) || BindingPromptIfNeeded()) {
        return;
    }
    if (ItemIsDone(s_items[static_cast<size_t>(idx)])) {
        SetStatusText(LangString_TASK_DONE_OK, true);
        return;
    }
    ScheduleUpdate(idx, ChecklistOperation::Complete);
}

static bool AnyWorkerBusy() {
    return s_request != nullptr || ChecklistIsBusy();
}

static bool SubmitChecklist(ChecklistOperation operation, std::vector<std::string> ids, bool batch) {
    if (!s_page.IsCurrent(s_page_generation)) {
        ESP_LOGE(TAG, "operation=submit stage=page_lifecycle result=unavailable");
        return false;
    }
    s_request = ChecklistSubmit(operation, std::move(ids), batch);
    return s_request != nullptr;
}

static void ScheduleUpdate(int idx, ChecklistOperation operation) {
    if (!s_screen_alive || idx < 0 || idx >= static_cast<int>(s_items.size())) {
        return;
    }
    if (AnyWorkerBusy()) {
        SetStatusText(LangString_TASK_PLEASE_WAIT, true);
        return;
    }
    bool accepted = false;
    try {
        accepted = SubmitChecklist(operation, {s_items[static_cast<size_t>(idx)].id});
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=submit stage=allocate result=no_memory");
    }
    const bool reopen = operation == ChecklistOperation::Reopen;
    const bool remove = operation == ChecklistOperation::Delete;
    const char* busy = reopen ? "正在取消完成…" : (remove ? LangString_TASK_DELETING : LangString_TASK_COMPLETING);
    const char* fail = reopen ? "操作失败" : (remove ? LangString_TASK_DELETE_START_FAIL : LangString_TASK_COMPLETE_START_FAIL);
    SetStatusText(accepted ? busy : fail, !accepted);
}

static void ScheduleBatch(ChecklistOperation operation) {
    if (!s_screen_alive || !s_multi) {
        return;
    }
    if (AnyWorkerBusy()) {
        SetStatusText(LangString_TASK_PLEASE_WAIT, true);
        return;
    }
    const bool complete = operation == ChecklistOperation::Complete;
    bool accepted = false;
    try {
        std::vector<std::string> ids;
        SyncSelectedSize();
        for (size_t i = 0; i < s_items.size() && i < s_selected.size(); ++i) {
            if (s_selected[i] == 0 || (complete && ItemIsDone(s_items[i]))) {
                continue;
            }
            ids.emplace_back(s_items[i].id);
        }
        if (ids.empty()) {
            SetStatusText(complete ? LangString_TASK_NO_COMPLETABLE : LangString_TASK_SELECT_FIRST, true);
            return;
        }
        accepted = SubmitChecklist(operation, std::move(ids), true);
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=submit_batch stage=allocate result=no_memory");
    }
    SetStatusText(accepted ? (complete ? LangString_TASK_BATCH_COMPLETING : LangString_TASK_BATCH_REMOVING) :
                            LangString_TASK_BATCH_START_FAIL, !accepted);
}

static void OnMultiCancel(lv_event_t*) {
    if (!s_multi || AnyWorkerBusy()) {
        return;
    }
    ResetMultiSelection();
    UpdateMultiActionLabel();
    SetStatusText("", true);
    RefreshFooterMode();
    PatchVisibleRowCheckMarks();
}

static void OnMultiSelectAll(lv_event_t*) {
    if (AnyWorkerBusy() || !s_multi) {
        return;
    }
    SyncSelectedSize();
    const int filtered = static_cast<int>(s_filtered.size());
    if (filtered <= 0) {
        return;
    }
    int selected_in_tab = 0;
    for (int idx : s_filtered) {
        if (idx < static_cast<int>(s_selected.size()) && s_selected[static_cast<size_t>(idx)] != 0) {
            ++selected_in_tab;
        }
    }
    const bool clear = selected_in_tab >= filtered;
    for (int idx : s_filtered) {
        if (idx < static_cast<int>(s_selected.size())) {
            s_selected[static_cast<size_t>(idx)] = clear ? 0 : 1;
        }
    }
    PatchVisibleRowCheckMarks();
}

static void OnMultiDelete(lv_event_t*) {
    if (AnyWorkerBusy() || !s_multi || BindingPromptIfNeeded()) {
        return;
    }
    std::vector<std::string> ids;
    SyncSelectedSize();
    for (size_t i = 0; i < s_items.size() && i < s_selected.size(); ++i) {
        if (s_selected[i] != 0) {
            ids.push_back(s_items[i].id);
        }
    }
    if (ids.empty()) {
        SetStatusText(LangString_TASK_SELECT_FIRST, true);
        return;
    }
    ScreenConfirmDelete(s_ui.screen, [ids = std::move(ids)]() mutable {
        if (!s_screen_alive || AnyWorkerBusy()) {
            return;
        }
        const bool accepted = SubmitChecklist(ChecklistOperation::Delete, std::move(ids), true);
        SetStatusText(accepted ? LangString_TASK_BATCH_REMOVING : LangString_TASK_BATCH_START_FAIL, !accepted);
    });
}

static void OnMultiComplete(lv_event_t*) {
    if (s_tab == 1 || BindingPromptIfNeeded()) {
        return;
    }
    ScheduleBatch(ChecklistOperation::Complete);
}

static void OnSyncClicked(lv_event_t*) {
    if (s_dialog_open || BindingPromptIfNeeded()) {
        return;
    }
    if (AnyWorkerBusy()) {
        SetStatusText(LangString_TASK_PLEASE_WAIT, true);
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_last_user_sync_us != 0 && (now - s_last_user_sync_us) < kSyncThrottleUs) {
        SetStatusText(LangString_TASK_PLEASE_WAIT, true);
        return;
    }
    if (Board::GetInstance().IsWifiConfigMode()) {
        SetStatusText(LangString_TASK_NEED_WIFI_CFG, true);
        return;
    }
    s_last_user_sync_us = now;
    SetStatusText(Board::GetInstance().IsNetworkReady() ? LangString_TASK_REFRESHING : LangString_TASK_CONNECTING_NET);
    if (!SubmitChecklist(ChecklistOperation::Refresh)) {
        SetStatusText(LangString_TASK_REFRESH_START_FAIL, true);
    }
}

static void RefreshChecklistUi() {
    if (!s_page.IsCurrent(s_page_generation)) {
        return;
    }
    if (s_request != nullptr && s_request->completed.load(std::memory_order_acquire)) {
        const auto result = std::move(s_request);
        const bool refresh = result->operation == ChecklistOperation::Refresh;
        const bool remove = result->operation == ChecklistOperation::Delete;
        const bool reopen = result->operation == ChecklistOperation::Reopen;
        bool displayed = true;
        if (result->succeeded > 0) {
            displayed = LoadChecklistItems(refresh);
        }
        if (displayed) {
            if (refresh) {
                if (s_refresh_from_voice) {
                    s_refresh_from_voice = false;
                    // 定位到语音新增条目所在页
                    for (int k = 0; k < static_cast<int>(s_filtered.size()); ++k) {
                        if (s_new_id[0] != '\0' &&
                            std::strcmp(s_items[static_cast<size_t>(s_filtered[static_cast<size_t>(k)])].id, s_new_id) == 0) {
                            s_list_page = k / kRowsPerPage;
                            break;
                        }
                    }
                } else if (result->failed == 0) {
                    SetStatusText(LangString_TASK_REFRESHED, true);
                } else if (s_items.empty()) {
                    SetStatusText(result->error[0] ? result->error : LangString_TASK_LOAD_FAIL, true);
                } else {
                    SetStatusText(result->error[0] ? result->error : LangString_TASK_LOAD_FAIL, true);
                }
            } else if (result->batch) {
                char text[64];
                if (result->succeeded > 0 && result->failed == 0) {
                    std::snprintf(text, sizeof(text), remove ? LangString_TASK_REMOVED_N_FMT :
                                                              LangString_TASK_COMPLETED_N_FMT, result->succeeded);
                    SetStatusText(text, true);
                } else if (result->succeeded > 0) {
                    std::snprintf(text, sizeof(text), LangString_TASK_BATCH_RESULT_FMT,
                                  result->succeeded, result->failed);
                    SetStatusText(text, true);
                } else {
                    SetStatusText(result->error[0] ? result->error : LangString_TASK_BATCH_FAIL, true);
                }
            } else if (result->failed != 0) {
                const char* fallback = reopen ? "操作失败" : (remove ? LangString_TASK_DELETE_FAIL : LangString_TASK_COMPLETE_FAIL);
                SetStatusText(result->error[0] ? result->error : fallback, true);
            } else {
                SetStatusText(reopen ? "已恢复到待办" : (remove ? LangString_TASK_DELETED : LangString_COMMON_COMPLETED), true);
            }
        }
        if (result->batch) {
            ResetMultiSelection();
            UpdateMultiActionLabel();
        }
        RebuildListPage();
    } else if (!ChecklistIsBusy() && s_request == nullptr &&
               s_cache_revision != checklist_cache_revision()) {
        ApplyFromCache();
    }
    TickVoice();
    if (s_banner_visible && s_banner_clear_at != 0 && esp_timer_get_time() >= s_banner_clear_at) {
        s_banner_clear_at = 0;
        if (!(s_undo_id[0] != '\0' && s_undo_clear_at != 0 && esp_timer_get_time() < s_undo_clear_at)) {
            ClearBanner();
        }
    }
}

static lv_obj_t* MakeDialogBtn(lv_obj_t* parent, const char* text, bool filled, lv_event_cb_t cb) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_width(btn, lv_pct(100));
    lv_obj_set_height(btn, kActionH);
    lv_obj_set_style_radius(btn, kRowRadius, 0);
    lv_obj_set_style_border_width(btn, kBorderW, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    if (filled) {
        lv_obj_set_style_bg_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_color(btn, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    }
    DisableScroll(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, ChecklistFont(), 0);
    lv_obj_set_style_text_color(lbl, filled ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_set_style_pad_ver(btn, UiSy(6), 0);
    ScreenLayoutTextButton(btn, lbl, kActionH);
    return btn;
}

static void OnDialogBackdropClicked(lv_event_t* e) {
    if (lv_event_get_target(e) != lv_event_get_current_target(e)) {
        return;
    }
    HideActionDialog();
}

static void EnsureActionDialog() {
    if (s_ui.dialog != nullptr || s_ui.screen == nullptr) {
        return;
    }
    s_ui.dialog = lv_obj_create(s_ui.screen);
    s_window_modal.Bind(s_ui.dialog, [](void*) { HideActionDialog(); });
    lv_obj_remove_style_all(s_ui.dialog);
    lv_obj_set_size(s_ui.dialog, LV_HOR_RES, LV_VER_RES);
    ScreenApplyDotBackdrop(s_ui.dialog);
    lv_obj_set_style_layout(s_ui.dialog, LV_LAYOUT_NONE, 0);
    DisableScroll(s_ui.dialog);
    lv_obj_add_flag(s_ui.dialog, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.dialog, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_ui.dialog, OnDialogBackdropClicked, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* card = lv_obj_create(s_ui.dialog);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, LV_HOR_RES - kPad * 2);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, kDialogRowGap, 0);
    ScreenStyleDialogCard(card, kDialogPad);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, [](lv_event_t* e) { lv_event_stop_bubbling(e); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_center(card);

    s_ui.dialog_msg = lv_label_create(card);
    lv_label_set_text(s_ui.dialog_msg, LangString_TASK_CHOOSE_ACTION);
    lv_obj_set_width(s_ui.dialog_msg, LV_HOR_RES - kPad * 2 - kDialogMsgInset);
    lv_obj_set_height(s_ui.dialog_msg, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_ui.dialog_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_ui.dialog_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_ui.dialog_msg, ChecklistFont(), 0);
    lv_obj_set_style_text_color(s_ui.dialog_msg, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.dialog_msg, LV_OBJ_FLAG_CLICKABLE);

    s_ui.dialog_complete_btn = MakeDialogBtn(card, LangString_TASK_COMPLETE_TODO, true, OnDialogComplete);
    MakeDialogBtn(card, LangString_TASK_DELETE_TODO, false, OnDialogDelete);
}

// ------------------------------------------------------------------ 分段控件

static void StyleSegBtn(lv_obj_t* btn, lv_obj_t* lbl, bool selected) {
    lv_obj_set_style_bg_color(btn, selected ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_radius(btn, kTSegRadius - kTSegInset, 0);
    if (lbl != nullptr) {
        lv_obj_set_style_text_color(lbl, selected ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_set_style_text_font(lbl, UiFont(selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
    }
}

static void RefreshTabUi() {
    for (int i = 0; i < 2; ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%s %d", i == 0 ? LangString_TASK_TAB_TODO : LangString_TASK_TAB_DONE,
                      CountTab(i));
        if (s_ui.seg_lbls[i] != nullptr) {
            lv_label_set_text(s_ui.seg_lbls[i], buf);
        }
        StyleSegBtn(s_ui.seg_btns[i], s_ui.seg_lbls[i], s_tab == i);
    }
}

static void OnTabClicked(lv_event_t* e) {
    const int tab = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (tab < 0 || tab >= 2 || tab == s_tab) {
        return;
    }
    HideActionDialog();
    if (s_multi) {
        ResetMultiSelection();
        UpdateMultiActionLabel();
    }
    s_tab = tab;
    s_list_page = 0;
    s_new_id[0] = '\0';
    RefreshTabUi();
    RefreshFooterMode();
    RebuildListPage();
}

static lv_obj_t* MakeTabBtn(lv_obj_t* parent, int tab) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_height(btn, lv_pct(100));
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    DisableScroll(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, OnTabClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(tab)));

    lv_obj_t* lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    s_ui.seg_btns[tab] = btn;
    s_ui.seg_lbls[tab] = lbl;
    return btn;
}

// ------------------------------------------------------------------ 键盘翻页

static bool TaskPageRepeatStep(int page_delta) {
    if (page_delta == 0 || s_dialog_open) {
        return false;
    }
    const int last = std::max(0, ListPageCount() - 1);
    int next = s_list_page + page_delta;
    if (next < 0) {
        next = 0;
    } else if (next > last) {
        next = last;
    }
    if (next == s_list_page) {
        return false;
    }
    s_list_page = next;
    RebuildListPage();
    return page_delta < 0 ? s_list_page > 0 : s_list_page < last;
}

static bool OnPageKey(const char* key, bool long_press) {
    if (long_press) {
        VkPageRepeatTryStart(key, TaskPageRepeatStep);
    } else {
        TaskPageRepeatStep(std::strcmp(key, "vk_prev") == 0 ? -1 : 1);
    }
    return true;
}

static bool OnVkKeyLongPress(const char* key) {
    return VkPageRepeatTryStart(key, TaskPageRepeatStep);
}

static bool OnVkKey(const char* key) {
    if (key == nullptr) {
        return false;
    }
    if (std::strcmp(key, "vk_prev") == 0) {
        if (s_list_page > 0) {
            --s_list_page;
            RebuildListPage();
            return true;
        }
        if (s_multi) {
            if (AnyWorkerBusy()) {
                return true;
            }
            ScreenLvAsync([](void*) {
                if (s_screen_alive) {
                    OnMultiCancel(nullptr);
                }
            });
            return true;
        }
        return false;
    }
    if (std::strcmp(key, "vk_next") == 0) {
        if (s_list_page + 1 < ListPageCount()) {
            ++s_list_page;
            RebuildListPage();
        }
        return true;
    }
    return false;
}

static void StopChecklistUi() {
    s_page.Unbind();
    s_request.reset();
    ChecklistVoiceCancel();
    s_voice = VoiceUiState::Idle;
    s_banner_clear_at = 0;
    ClearUndo();
}

static void OnScreenUnloaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen) {
        return;
    }
    StopChecklistUi();
    s_screen_alive = false;
    ResetMultiSelection();
    s_ui = {};
    s_items.clear();
    s_filtered.clear();
    s_tab = 0;
    s_list_page = 0;
    s_pending_action_idx = -1;
    s_banner_text[0] = '\0';
    s_banner_visible = false;
    s_new_id[0] = '\0';
    s_refresh_from_voice = false;
    s_dialog_open = false;
}

static void OnScreenLoaded(lv_event_t* e) {
    lv_obj_t* scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (scr != s_ui.screen || !s_screen_alive) {
        return;
    }
    // 先立即显示缓存；随后自动刷新一次，让 AI 语音新增/完成的待办进入页面
    ApplyFromCache();
    if (Board::GetInstance().IsNetworkReady() && !ChecklistIsBusy() && !AnyWorkerBusy()) {
        if (SubmitChecklist(ChecklistOperation::Refresh)) {
            SetStatusText(LangString_TASK_REFRESHING);
        }
    }
}

// 创建一个固定高度的文字操作项（页头/横幅/底部栏）
static lv_obj_t* CreateHintLabel(lv_obj_t* parent, const char* text, lv_coord_t height) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_height(lbl, height);
    lv_obj_set_style_text_font(lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return lbl;
}

lv_obj_t* ChecklistScreen::Create() {
    StopChecklistUi();
    s_ui = {};
    s_screen_alive = true;
    s_items.clear();
    s_filtered.clear();
    ResetMultiSelection();
    s_tab = 0;
    s_list_page = 0;
    s_pending_action_idx = -1;
    s_dialog_open = false;
    s_banner_text[0] = '\0';
    s_banner_visible = false;
    s_new_id[0] = '\0';
    s_last_user_sync_us = 0;
    s_cache_retry_at = 0;
    s_voice = VoiceUiState::Idle;
    s_refresh_from_voice = false;

    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_ui.screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, ChecklistFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_add_event_cb(scr, OnScreenLoaded, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    const lv_coord_t body_h = LV_VER_RES - status.height;

    lv_obj_t* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, body_h);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(body, kTPageMargin, 0);
    lv_obj_set_style_pad_top(body, 4, 0);
    lv_obj_set_style_pad_bottom(body, 12, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, 8, 0);
    DisableScroll(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE);

    // 页头：标题 + 多选 / 刷新
    lv_obj_t* header = lv_obj_create(body);
    lv_obj_remove_style_all(header);
    lv_obj_set_width(header, lv_pct(100));
    lv_obj_set_height(header, kTHeaderH);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, 0, 0);
    DisableScroll(header);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = lv_label_create(header);
    lv_label_set_text(title, "待办");
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_grow(title, 1);

    s_ui.multi_action = MakePlainTextButton(header, "多选", OnMultiToggle, UiFont(UiFontRole::Caption));
    s_ui.multi_lbl = s_ui.multi_action;
    lv_obj_set_style_pad_left(s_ui.multi_action, 8, 0);
    lv_obj_set_style_pad_right(s_ui.multi_action, 8, 0);
    lv_obj_update_layout(header);
    lv_obj_set_style_pad_column(header, kTActionGap - 16, 0);

    s_ui.refresh_action = MakePlainTextButton(header, LangString_TASK_REFRESH, OnSyncClicked, UiFont(UiFontRole::Caption));
    lv_obj_set_style_pad_left(s_ui.refresh_action, 8, 0);
    lv_obj_set_style_pad_right(s_ui.refresh_action, 8, 0);

    // 胶囊分段
    lv_obj_t* seg = lv_obj_create(body);
    lv_obj_remove_style_all(seg);
    lv_obj_set_width(seg, lv_pct(100));
    lv_obj_set_height(seg, kTSegH);
    lv_obj_set_style_bg_color(seg, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(seg, UiColorForeground(), 0);
    lv_obj_set_style_border_width(seg, 2, 0);
    lv_obj_set_style_radius(seg, kTSegRadius, 0);
    lv_obj_set_style_clip_corner(seg, true, 0);
    lv_obj_set_flex_flow(seg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(seg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(seg, kTSegInset, 0);
    lv_obj_set_style_pad_column(seg, 3, 0);
    DisableScroll(seg);
    lv_obj_clear_flag(seg, LV_OBJ_FLAG_CLICKABLE);
    MakeTabBtn(seg, 0);
    MakeTabBtn(seg, 1);
    RefreshTabUi();

    // 结果/系统提示条（语音新增成功时带「撤销」）
    s_ui.banner = lv_obj_create(body);
    lv_obj_remove_style_all(s_ui.banner);
    lv_obj_set_width(s_ui.banner, lv_pct(100));
    lv_obj_set_height(s_ui.banner, kTBannerH);
    lv_obj_set_style_bg_color(s_ui.banner, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_ui.banner, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ui.banner, UiColorForeground(), 0);
    lv_obj_set_style_border_width(s_ui.banner, 2, 0);
    lv_obj_set_style_radius(s_ui.banner, kTCardRadius, 0);
    lv_obj_set_style_pad_hor(s_ui.banner, 22, 0);
    lv_obj_set_style_pad_column(s_ui.banner, 14, 0);
    lv_obj_set_flex_flow(s_ui.banner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.banner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(s_ui.banner);
    lv_obj_clear_flag(s_ui.banner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.banner, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* dot = lv_obj_create(s_ui.banner);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 34, 34);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    DisableScroll(dot);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    s_ui.banner_dot_lbl = lv_label_create(dot);
    lv_obj_set_style_text_font(s_ui.banner_dot_lbl, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.banner_dot_lbl, UiColorBackground(), 0);
    lv_obj_center(s_ui.banner_dot_lbl);
    lv_obj_clear_flag(s_ui.banner_dot_lbl, LV_OBJ_FLAG_CLICKABLE);

    s_ui.banner_lbl = lv_label_create(s_ui.banner);
    lv_obj_set_flex_grow(s_ui.banner_lbl, 1);
    lv_obj_set_height(s_ui.banner_lbl, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_ui.banner_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_ui.banner_lbl, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.banner_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.banner_lbl, LV_OBJ_FLAG_CLICKABLE);

    s_ui.banner_undo = lv_label_create(s_ui.banner);
    lv_label_set_text(s_ui.banner_undo, "撤销");
    lv_obj_set_style_text_font(s_ui.banner_undo, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.banner_undo, UiColorForeground(), 0);
    lv_obj_set_style_border_side(s_ui.banner_undo, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(s_ui.banner_undo, 1, 0);
    lv_obj_set_style_border_color(s_ui.banner_undo, UiColorForeground(), 0);
    lv_obj_add_flag(s_ui.banner_undo, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_ui.banner_undo, 12);
    HapticAttachClick(s_ui.banner_undo);
    lv_obj_add_event_cb(s_ui.banner_undo, OnUndoClicked, LV_EVENT_CLICKED, nullptr);

    // 列表（按页重建；flex_grow 占满中间区域）
    s_ui.list_host = lv_obj_create(body);
    lv_obj_remove_style_all(s_ui.list_host);
    lv_obj_set_width(s_ui.list_host, lv_pct(100));
    lv_obj_set_height(s_ui.list_host, 0);
    lv_obj_set_flex_grow(s_ui.list_host, 1);
    lv_obj_set_style_bg_opa(s_ui.list_host, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(s_ui.list_host, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ui.list_host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_ui.list_host, 10, 0);
    DisableScroll(s_ui.list_host);
    lv_obj_clear_flag(s_ui.list_host, LV_OBJ_FLAG_CLICKABLE);

    // 语音聆听/识别面板（收起时隐藏）
    s_ui.voice_panel = lv_obj_create(body);
    lv_obj_remove_style_all(s_ui.voice_panel);
    lv_obj_set_width(s_ui.voice_panel, lv_pct(100));
    lv_obj_set_height(s_ui.voice_panel, kTVoicePanelH);
    lv_obj_set_style_bg_color(s_ui.voice_panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_ui.voice_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ui.voice_panel, UiColorForeground(), 0);
    lv_obj_set_style_border_width(s_ui.voice_panel, 2, 0);
    lv_obj_set_style_radius(s_ui.voice_panel, 20, 0);
    lv_obj_set_style_pad_hor(s_ui.voice_panel, 22, 0);
    lv_obj_set_style_pad_column(s_ui.voice_panel, 18, 0);
    lv_obj_set_flex_flow(s_ui.voice_panel, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.voice_panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(s_ui.voice_panel);
    lv_obj_clear_flag(s_ui.voice_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.voice_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* meter = lv_obj_create(s_ui.voice_panel);
    lv_obj_remove_style_all(meter);
    lv_obj_set_size(meter, 96, 56);
    lv_obj_set_style_bg_opa(meter, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meter, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meter, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meter, 6, 0);
    DisableScroll(meter);
    lv_obj_clear_flag(meter, LV_OBJ_FLAG_CLICKABLE);
    static const lv_coord_t kBars[9] = {10, 20, 34, 48, 30, 52, 38, 22, 12};
    for (int i = 0; i < 9; ++i) {
        lv_obj_t* bar = lv_obj_create(meter);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 5, kBars[i]);
        lv_obj_set_style_radius(bar, 3, 0);
        lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        DisableScroll(bar);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t* vcol = lv_obj_create(s_ui.voice_panel);
    lv_obj_remove_style_all(vcol);
    lv_obj_set_flex_grow(vcol, 1);
    lv_obj_set_height(vcol, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(vcol, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(vcol, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(vcol, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(vcol, 4, 0);
    DisableScroll(vcol);
    lv_obj_clear_flag(vcol, LV_OBJ_FLAG_CLICKABLE);

    s_ui.voice_title = lv_label_create(vcol);
    lv_label_set_text(s_ui.voice_title, "正在聆听…");
    lv_obj_set_style_text_font(s_ui.voice_title, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.voice_title, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.voice_title, LV_OBJ_FLAG_CLICKABLE);

    s_ui.voice_sub = lv_label_create(vcol);
    lv_label_set_text(s_ui.voice_sub, "松手结束并识别");
    lv_obj_set_style_text_font(s_ui.voice_sub, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_ui.voice_sub, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.voice_sub, LV_OBJ_FLAG_CLICKABLE);

    s_ui.voice_timer = lv_label_create(s_ui.voice_panel);
    lv_label_set_text(s_ui.voice_timer, "00:00");
    lv_obj_set_style_text_font(s_ui.voice_timer, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.voice_timer, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.voice_timer, LV_OBJ_FLAG_CLICKABLE);

    // 底部区域：提示行 + 按住说话按钮（多选时替换为批量操作栏）
    s_ui.bottom_bar = lv_obj_create(body);
    lv_obj_remove_style_all(s_ui.bottom_bar);
    lv_obj_set_width(s_ui.bottom_bar, lv_pct(100));
    lv_obj_set_height(s_ui.bottom_bar, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_ui.bottom_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(s_ui.bottom_bar, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ui.bottom_bar, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_ui.bottom_bar, 6, 0);
    DisableScroll(s_ui.bottom_bar);
    lv_obj_clear_flag(s_ui.bottom_bar, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hint_row = lv_obj_create(s_ui.bottom_bar);
    lv_obj_remove_style_all(hint_row);
    lv_obj_set_width(hint_row, lv_pct(100));
    lv_obj_set_height(hint_row, kTHintH);
    lv_obj_set_style_bg_opa(hint_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(hint_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hint_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(hint_row);
    lv_obj_clear_flag(hint_row, LV_OBJ_FLAG_CLICKABLE);

    s_ui.hint_lbl = CreateHintLabel(hint_row, "按住下方按钮说话，例如「明天九点提醒我交电费」", kTHintH);
    lv_obj_set_flex_grow(s_ui.hint_lbl, 1);
    lv_obj_set_width(s_ui.hint_lbl, 0);
    lv_label_set_long_mode(s_ui.hint_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_ui.hint_lbl, LV_TEXT_ALIGN_CENTER, 0);

    s_ui.page_lbl = CreateHintLabel(hint_row, "", kTHintH);
    lv_obj_set_width(s_ui.page_lbl, 70);
    lv_obj_set_style_text_align(s_ui.page_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    s_ui.ptt_btn = lv_obj_create(s_ui.bottom_bar);
    lv_obj_remove_style_all(s_ui.ptt_btn);
    lv_obj_set_width(s_ui.ptt_btn, lv_pct(100));
    lv_obj_set_height(s_ui.ptt_btn, kTPttH);
    lv_obj_set_style_bg_color(s_ui.ptt_btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(s_ui.ptt_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_ui.ptt_btn, kTPttRadius, 0);
    lv_obj_set_style_border_width(s_ui.ptt_btn, 0, 0);
    lv_obj_set_style_pad_column(s_ui.ptt_btn, 14, 0);
    lv_obj_set_flex_flow(s_ui.ptt_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.ptt_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(s_ui.ptt_btn);
    lv_obj_add_flag(s_ui.ptt_btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(s_ui.ptt_btn);
    lv_obj_add_event_cb(s_ui.ptt_btn, OnPttPressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_ui.ptt_btn, OnPttReleased, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(s_ui.ptt_btn, OnPttReleased, LV_EVENT_PRESS_LOST, nullptr);

    lv_obj_t* mic = lv_label_create(s_ui.ptt_btn);
    lv_label_set_text(mic, FONT_AWESOME_MICROPHONE);
    lv_obj_set_style_text_font(mic, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(mic, UiColorBackground(), 0);
    lv_obj_clear_flag(mic, LV_OBJ_FLAG_CLICKABLE);

    s_ui.ptt_lbl = lv_label_create(s_ui.ptt_btn);
    lv_label_set_text(s_ui.ptt_lbl, "按住说话，添加待办");
    lv_obj_set_style_text_font(s_ui.ptt_lbl, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.ptt_lbl, UiColorBackground(), 0);
    lv_obj_clear_flag(s_ui.ptt_lbl, LV_OBJ_FLAG_CLICKABLE);

    // 多选底栏
    s_ui.multi_bar = lv_obj_create(body);
    lv_obj_remove_style_all(s_ui.multi_bar);
    lv_obj_set_width(s_ui.multi_bar, lv_pct(100));
    lv_obj_set_height(s_ui.multi_bar, kTBannerH);
    lv_obj_set_style_bg_color(s_ui.multi_bar, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_ui.multi_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ui.multi_bar, UiColorForeground(), 0);
    lv_obj_set_style_border_width(s_ui.multi_bar, 2, 0);
    lv_obj_set_style_radius(s_ui.multi_bar, kTCardRadius, 0);
    lv_obj_set_style_pad_hor(s_ui.multi_bar, 22, 0);
    lv_obj_set_style_pad_column(s_ui.multi_bar, 22, 0);
    lv_obj_set_flex_flow(s_ui.multi_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.multi_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableScroll(s_ui.multi_bar);
    lv_obj_clear_flag(s_ui.multi_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.multi_bar, LV_OBJ_FLAG_HIDDEN);

    s_ui.multi_count_lbl = lv_label_create(s_ui.multi_bar);
    lv_label_set_text(s_ui.multi_count_lbl, "已选 0");
    lv_obj_set_flex_grow(s_ui.multi_count_lbl, 1);
    lv_obj_set_style_text_font(s_ui.multi_count_lbl, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(s_ui.multi_count_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_ui.multi_count_lbl, LV_OBJ_FLAG_CLICKABLE);

    MakePlainTextButton(s_ui.multi_bar, LangString_COMMON_SELECT_ALL, OnMultiSelectAll, UiFont(UiFontRole::Caption));
    s_ui.multi_complete_sep = MakePlainTextButton(s_ui.multi_bar, LangString_TASK_COMPLETE, OnMultiComplete,
                                                  UiFont(UiFontRole::Caption));
    s_ui.multi_complete_btn = s_ui.multi_complete_sep;
    MakePlainTextButton(s_ui.multi_bar, LangString_COMMON_REMOVE, OnMultiDelete, UiFont(UiFontRole::Caption));

    lv_obj_update_layout(scr);
    VkKey_AttachScreen(scr, kScreenId,
                       VkKeyScreenDesc{ChecklistScreen::Create, OnVkKey, nullptr, nullptr, nullptr, nullptr,
                                       OnVkKeyLongPress, nullptr, OnPageKey});
    s_page.Bind(scr, {RefreshChecklistUi, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseViews || event == UiPagePowerEvent::ResumeViews) {
            ChecklistScreen::SetStandby(event == UiPagePowerEvent::PauseViews);
        }
    }, StopChecklistUi, 100});
    s_page_generation = s_page.Generation();
    lv_obj_add_event_cb(scr, [](lv_event_t*) { BindingPromptIfNeeded(); }, LV_EVENT_SCREEN_LOADED, nullptr);
    return scr;
}

void ChecklistScreen::SetStandby(bool standby) {
    if (!s_screen_alive || s_ui.screen == nullptr) {
        return;
    }
    if (standby) {
        s_request.reset();
        ChecklistVoiceCancel();
        s_voice = VoiceUiState::Idle;
    } else {
        UpdateVoiceUi();
        ApplyFromCache();
    }
}
