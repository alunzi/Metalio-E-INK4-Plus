#include "assets/lang_reader.h"


#include <algorithm>
#include <cstdint>
#include <lvgl.h>
#include "ui/apps/book/settings/book_tap_ui.h"
#include "assets/lang_config.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/settings/book_settings_sheet.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

const char* TapZoneActionLabel(BookTapZoneAction action) {
    switch (action) {
        case BookTapZoneAction::kPrev:
            return LangString_BOOK_TAP_ZONE_PREV;
        case BookTapZoneAction::kMenu:
            return LangString_BOOK_TAP_ZONE_MENU;
        case BookTapZoneAction::kNext:
            return LangString_BOOK_TAP_ZONE_NEXT;
        case BookTapZoneAction::kBack:
            return LangString_BOOK_TAP_ZONE_BACK;
        case BookTapZoneAction::kToc:
            return LangString_BOOK_TOC;
        case BookTapZoneAction::kBookmarks:
            return LangString_BOOK_BOOKMARKS;
        case BookTapZoneAction::kFontSettings:
            return LangString_BOOK_FONT_TITLE;
        case BookTapZoneAction::kSettings:
            return LangString_HOME_APP_SETTINGS;
        case BookTapZoneAction::kFullRefresh:
            return LangString_BOOK_TAP_ZONE_FULL_REFRESH;
        case BookTapZoneAction::kNone:
        default:
            return LangString_BOOK_TAP_ZONE_NONE;
    }
}

bool TapZonePickOpen() {
    const int cell = Book_State().tap.tap_zone_pick_cell;
    return cell >= 0 && cell < kBookTapZoneCellCount;
}

static void OnTapZoneCellClicked(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int cell = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (cell < 0 || cell >= kBookTapZoneCellCount) {
        return;
    }
    Book_State().tap.tap_zone_pick_cell = cell;
    RebuildSettingsSheet();
}

static void OnTapZoneActionPicked(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    auto& st = Book_State();
    const int cell = st.tap.tap_zone_pick_cell;
    if (cell < 0 || cell >= kBookTapZoneCellCount) {
        st.tap.tap_zone_pick_cell = -1;
        RebuildSettingsSheet();
        return;
    }
    const auto action =
        static_cast<BookTapZoneAction>(static_cast<uint8_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e))));
    if (static_cast<uint8_t>(action) >= static_cast<uint8_t>(BookTapZoneAction::kCount)) {
        return;
    }
    if (!BookTapZonesSetAction(cell, action)) {
        ScreenShowToast(LangString_BOOK_TAP_MENU_REQUIRED);
        return;
    }
    st.tap.tap_zone_pick_cell = -1;
    RebuildSettingsSheet();
}

void OnTapZoneReset(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookTapZonesResetDefaults();
    Book_State().tap.tap_zone_pick_cell = -1;
    RebuildSettingsSheet();
}

static lv_obj_t* TapBox(lv_obj_t* parent, int w, int h) {
    auto* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, w, h);
    Book_DisableScroll(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    return box;
}

static void TapDrawCard(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    lv_draw_rect_dsc_t draw;
    lv_draw_rect_dsc_init(&draw);
    draw.bg_color = UiColorBackground();
    draw.bg_opa = LV_OPA_COVER;
    draw.border_color = UiColorForeground();
    draw.border_width = 2;
    draw.border_opa = LV_OPA_COVER;
    draw.radius = 18;
    lv_draw_rect(lv_event_get_layer(event), &draw, &area);
}

static void TapDrawCheck(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UiColorForeground();
    line.width = 3;
    line.round_start = 1;
    line.round_end = 1;
    line.p1.x = a.x1 + 4;
    line.p1.y = a.y1 + 13;
    line.p2.x = a.x1 + 10;
    line.p2.y = a.y1 + 19;
    lv_draw_line(lv_event_get_layer(event), &line);
    line.p1 = line.p2;
    line.p2.x = a.x1 + 21;
    line.p2.y = a.y1 + 6;
    lv_draw_line(lv_event_get_layer(event), &line);
}

static lv_obj_t* TapHairline(lv_obj_t* parent, int x, int y, int w, int h) {
    auto* line = TapBox(parent, w, h);
    lv_obj_set_pos(line, x, y);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    return line;
}

// v17：触摸分区 = 单张白色圆角卡（2px 黑框）+ 3×3 网格发丝线 / 选择动作 = 单卡 10 行勾选列表
void BuildTapZoneSettings(lv_obj_t* body, int content_h) {
    lv_obj_update_layout(body);
    const int width = lv_obj_get_content_width(body);
    auto* host = TapBox(body, width, content_h);
    lv_obj_add_event_cb(host, TapDrawCard, LV_EVENT_DRAW_MAIN, nullptr);

    if (TapZonePickOpen()) {
        const int cell = Book_State().tap.tap_zone_pick_cell;
        const BookTapZoneAction cur = BookTapZonesActionAt(cell);
        constexpr BookTapZoneAction kChoices[] = {
            BookTapZoneAction::kPrev,         BookTapZoneAction::kMenu,     BookTapZoneAction::kNext,
            BookTapZoneAction::kBack,         BookTapZoneAction::kToc,      BookTapZoneAction::kBookmarks,
            BookTapZoneAction::kFontSettings, BookTapZoneAction::kSettings, BookTapZoneAction::kFullRefresh,
            BookTapZoneAction::kNone,
        };
        constexpr int kRowH = 64;
        const int choice_n = static_cast<int>(sizeof(kChoices) / sizeof(kChoices[0]));
        for (int i = 0; i < choice_n; ++i) {
            const bool selected = kChoices[i] == cur;
            auto* row = TapBox(host, width, kRowH);
            lv_obj_set_pos(row, 0, i * kRowH);
            auto* name = lv_label_create(row);
            lv_label_set_text(name, TapZoneActionLabel(kChoices[i]));
            lv_obj_set_style_text_font(name, selected ? UiFont(UiFontRole::CaptionEmphasis)
                                                      : UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(name, UiColorForeground(), 0);
            lv_obj_align(name, LV_ALIGN_LEFT_MID, 28, 0);
            lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
            if (selected) {
                auto* check = TapBox(row, 26, 26);
                lv_obj_set_pos(check, width - 24 - 26, (kRowH - 26) / 2);
                lv_obj_add_event_cb(check, TapDrawCheck, LV_EVENT_DRAW_MAIN, nullptr);
            }
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            HapticAttachClick(row);
            lv_obj_add_event_cb(row, OnTapZoneActionPicked, LV_EVENT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(kChoices[i])));
            if (i + 1 < choice_n) {
                TapHairline(host, 28, (i + 1) * kRowH - 1, width - 28 - 24, 1);
            }
        }
        return;
    }

    const int cell_w = width / 3;
    const int cell_h = content_h / 3;
    for (int c = 1; c < 3; ++c) {
        TapHairline(host, c * cell_w, 2, 1, content_h - 4);
    }
    for (int r = 1; r < 3; ++r) {
        TapHairline(host, 2, r * cell_h, width - 4, 1);
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const int zone = r * 3 + c;
            auto* cell_obj = TapBox(host, cell_w, cell_h);
            lv_obj_set_pos(cell_obj, c * cell_w, r * cell_h);
            lv_obj_add_flag(cell_obj, LV_OBJ_FLAG_CLICKABLE);
            HapticAttachClick(cell_obj);
            lv_obj_add_event_cb(cell_obj, OnTapZoneCellClicked, LV_EVENT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(zone)));
            lv_obj_add_event_cb(
                cell_obj, [](lv_event_t* ev) { lv_event_stop_bubbling(ev); }, LV_EVENT_CLICKED, nullptr);
            auto* lab = lv_label_create(cell_obj);
            lv_label_set_text(lab, TapZoneActionLabel(BookTapZonesActionAt(zone)));
            lv_obj_set_style_text_font(lab, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(lab, UiColorForeground(), 0);
            lv_obj_center(lab);
            lv_obj_clear_flag(lab, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}
