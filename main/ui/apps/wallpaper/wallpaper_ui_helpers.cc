#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <lvgl.h>
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "assets/lang_config.h"
#include "assets/lang_wallpaper.h"
#include "business/reader/reader.h"
#include "business/reader/text_encoding.h"
#include "business/wallpaper/wallpaper_active.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/common/drawing/ui_theme.h"

const lv_font_t* Wallpaper_UiFont() {
    return UiFont();
}

lv_coord_t Wallpaper_ContentWidth() {
    return LV_HOR_RES - kPad * 2;
}

// 按像素尽量排成两行，避免长文件名导致首行留白。
void Wallpaper_DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

void Wallpaper_CloseDialog() {
    auto& state = Wallpaper_State();
    lv_obj_t* mask = state.ui.dialog_mask;
    state.ui.dialog_mask = nullptr;
    if (mask && state.screen_alive) {
        lv_obj_delete(mask);
    }
}

void Wallpaper_FormatDecodeFailure(char* out, size_t capacity, ImageDecodeError error, const StorageError& storage_error) {
    if (storage_error) {
        std::snprintf(out, capacity, "%s", StorageErrorText(storage_error));
        return;
    }
    const auto code = error == ImageDecodeError::kNone ? ImageDecodeError::kFailed : error;
    std::snprintf(out, capacity, LangString_WALLPAPER_DECODE_FAIL_CODE, static_cast<unsigned>(code));
}

bool EndsWithIgnoreCase(const char* name, const char* ext) {
    if (name == nullptr || ext == nullptr) {
        return false;
    }
    const size_t nlen = std::strlen(name);
    const size_t elen = std::strlen(ext);
    if (nlen < elen) {
        return false;
    }
    for (size_t i = 0; i < elen; ++i) {
        char a = name[nlen - elen + i];
        char b = ext[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool IsListableFile(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
        return false;
    }
    if (EndsWithIgnoreCase(name, ".tmp")) {
        return false;
    }
    if (EndsWithIgnoreCase(name, ".meta.json") || EndsWithIgnoreCase(name, ".meta")) {
        return false;
    }
    return true;
}

void StyleActionBtn(lv_obj_t* btn, lv_obj_t* lbl, bool filled, bool enabled) {
    if (btn == nullptr) {
        return;
    }
    lv_obj_set_style_bg_color(btn, filled ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_border_width(btn, kBorderW, 0);
    lv_obj_set_style_radius(btn, kWpBtnR, 0);
    if (enabled) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_state(btn, LV_STATE_DISABLED);
    } else {
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_state(btn, LV_STATE_DISABLED);
    }
    if (lbl != nullptr) {
        lv_obj_set_style_text_color(lbl, filled ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_update_layout(btn);
        ScreenFitLabel(lbl, lv_obj_get_content_width(btn), lv_obj_get_content_height(btn), Wallpaper_UiFont());
    }
}

void WallpaperStyleCheck(lv_obj_t* box, bool on) {
    if (box == nullptr) {
        return;
    }
    // 已为同一状态时不再改样式，避免重复局刷
    if ((lv_obj_get_user_data(box) != nullptr) == on) {
        return;
    }
    lv_obj_set_user_data(box, on ? reinterpret_cast<void*>(1) : nullptr);
    lv_obj_set_style_bg_color(box, on ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_t* check = lv_obj_get_child(box, 0);
    if (check != nullptr) {
        if (on) {
            lv_obj_clear_flag(check, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void UpdatePreviewMeta() {
    auto& state = Wallpaper_State();
    if (!state.screen_alive || state.ui.preview_meta == nullptr) {
        return;
    }
    const int index = state.preview.idx;
    if (index < 0 || index >= static_cast<int>(state.list.files.size())) {
        lv_obj_clean(state.ui.preview_meta);
        state.preview.meta_index = -1;
        state.preview.meta_hint = 0;
        return;
    }
    const uint8_t meta_hint = Wallpaper_OperationPending(WallpaperOperation::Save)  ? 1
                              : Wallpaper_OperationPending(WallpaperOperation::Delete) ? 2
                                                                                       : 0;
    if (index == state.preview.meta_index && meta_hint == state.preview.meta_hint) {
        return;  // 同一张壁纸且提示未变，不重建标签
    }
    state.preview.meta_index = index;
    state.preview.meta_hint = meta_hint;
    lv_obj_clean(state.ui.preview_meta);
    const FileEntry& fe = state.list.files[static_cast<size_t>(index)];
    const lv_font_t* name_font = UiFont(UiFontRole::CaptionEmphasis);
    const lv_font_t* small_font = UiFont(UiFontRole::Caption);
    if (name_font == nullptr) {
        name_font = small_font != nullptr ? small_font : Wallpaper_UiFont();
    }
    if (small_font == nullptr) {
        small_font = Wallpaper_UiFont();
    }
    auto make_label = [&](const char* text, const lv_font_t* font) {
        lv_obj_t* lbl = lv_label_create(state.ui.preview_meta);
        lv_obj_set_style_text_font(lbl, font, 0);
        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        lv_label_set_text(lbl, text);
        return lbl;
    };

    const char* hint = nullptr;
    if (Wallpaper_OperationPending(WallpaperOperation::Save)) {
        hint = LangString_WALLPAPER_SAVING;
    } else if (Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        hint = LangString_WALLPAPER_DELETING;
    }
    char size_buf[24];
    FormatFileSize(size_buf, sizeof(size_buf), fe.size_bytes);

    const lv_coord_t gap = 12;
    const lv_coord_t content_w = Wallpaper_ContentWidth();
    const lv_coord_t size_w = ScreenMeasureTextWidth(small_font, size_buf);
    const lv_coord_t hint_w = hint != nullptr ? ScreenMeasureTextWidth(small_font, hint) : 0;
    const int items = hint != nullptr ? 3 : 2;
    lv_coord_t name_w = content_w - size_w - hint_w - (items - 1) * gap;
    if (name_w < UiSx(80)) {
        name_w = UiSx(80);
    }

    auto* name_lbl = make_label(fe.name, name_font);
    lv_obj_set_width(name_lbl, name_w);
    lv_obj_set_height(name_lbl, name_font->line_height);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_DOT);

    if (hint != nullptr) {
        auto* hint_lbl = make_label(hint, small_font);
        lv_obj_set_width(hint_lbl, hint_w);
        lv_obj_set_height(hint_lbl, small_font->line_height);
    }
    // 大小直接以辅助字号右对齐，不再套描边方框，避免抢文件名
    auto* size_lbl = make_label(size_buf, small_font);
    lv_obj_set_width(size_lbl, size_w);
    lv_obj_set_height(size_lbl, small_font->line_height);
    lv_obj_set_style_text_align(size_lbl, LV_TEXT_ALIGN_RIGHT, 0);
}

static void WpSetFlag(lv_obj_t* obj, lv_obj_flag_t flag, bool on) {
    if (obj == nullptr || lv_obj_has_flag(obj, flag) == on) {
        return;
    }
    if (on) {
        lv_obj_add_flag(obj, flag);
    } else {
        lv_obj_clear_flag(obj, flag);
    }
}

static void WpSetLabelText(lv_obj_t* label, const char* text) {
    if (label == nullptr || text == nullptr) {
        return;
    }
    const char* cur = lv_label_get_text(label);
    if (cur != nullptr && std::strcmp(cur, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

void UpdateEnableButtonUi() {
    auto& state = Wallpaper_State();
    if (!state.screen_alive) {
        return;
    }
    UpdatePreviewMeta();
    const int index = state.preview.idx;
    const bool valid = index >= 0 && index < static_cast<int>(state.list.files.size());
    const char* name = valid ? state.list.files[static_cast<size_t>(index)].name : nullptr;
    const bool busy = Wallpaper_OperationPending(WallpaperOperation::Select) ||
                      Wallpaper_OperationPending(WallpaperOperation::Delete) ||
                      Wallpaper_OperationPending(WallpaperOperation::Save) ||
                      state.workers.load_busy.load() || state.preview.adjust_open;

    auto apply = [&](lv_obj_t* row, lv_obj_t* box, lv_obj_t* tag, lv_obj_t* tag_lbl, bool on, bool for_standby) {
        WpSetFlag(row, LV_OBJ_FLAG_CLICKABLE, valid && !busy);
        WallpaperStyleCheck(box, on);
        WpSetFlag(box, LV_OBJ_FLAG_CLICKABLE, valid && !busy);
        WpSetLabelText(tag_lbl, Wallpaper_IsOverlay(for_standby) ? LangString_WALLPAPER_MODE_OVERLAY_SHORT
                                                                 : LangString_WALLPAPER_MODE_FULL_SHORT);
        WpSetFlag(tag, LV_OBJ_FLAG_HIDDEN, !on);
        WpSetFlag(tag, LV_OBJ_FLAG_CLICKABLE, on && valid && !busy);
    };

    const bool shutdown_on = valid && state.shutdown_name == name;
    const bool standby_on = valid && state.standby_name == name;
    const bool reading_on = valid && state.reading_name == name;
    apply(state.ui.shutdown_row, state.ui.shutdown_check, state.ui.shutdown_tag, state.ui.shutdown_tag_lbl,
          shutdown_on, false);
    apply(state.ui.standby_row, state.ui.standby_check, state.ui.standby_tag, state.ui.standby_tag_lbl, standby_on,
          true);
    apply(state.ui.reading_row, state.ui.reading_check, nullptr, nullptr, reading_on, false);
}

void UpdateDeleteButtonUi() {
    auto& state = Wallpaper_State();
    if (!state.screen_alive || state.ui.delete_btn == nullptr) {
        return;
    }
    const bool ok_idx = state.preview.idx >= 0 &&
                        state.preview.idx < static_cast<int>(state.list.files.size());
    const bool busy = Wallpaper_OperationPending(WallpaperOperation::Delete) ||
                      Wallpaper_OperationPending(WallpaperOperation::Select) ||
                      state.workers.load_busy.load() || Wallpaper_OperationPending(WallpaperOperation::Save) ||
                      state.preview.adjust_open;
    WpSetFlag(state.ui.delete_btn, LV_OBJ_FLAG_CLICKABLE, ok_idx && !busy);
}

// 创建角标底座；外框与内框留白后用于绘制图标。
lv_obj_t* MakeTipBadge(lv_obj_t* parent) {
    lv_obj_t* outer = lv_obj_create(parent);
    lv_obj_remove_style_all(outer);
    lv_obj_set_size(outer, 30, 30);
    lv_obj_set_style_bg_color(outer, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(outer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(outer, 2, 0);
    lv_obj_set_style_border_color(outer, UiColorForeground(), 0);
    lv_obj_set_style_radius(outer, 8, 0);
    lv_obj_set_style_pad_all(outer, 2, 0);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(outer);

    lv_obj_t* inner = lv_obj_create(outer);
    lv_obj_remove_style_all(inner);
    lv_obj_set_size(inner, 22, 22);
    lv_obj_set_style_bg_color(inner, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(inner, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(inner, 2, 0);
    lv_obj_set_style_border_color(inner, UiColorForeground(), 0);
    lv_obj_set_style_radius(inner, 5, 0);
    lv_obj_clear_flag(inner, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(inner);
    return inner;
}

// 关机壁纸的角标：电源键。
void DrawPowerTipIcon(lv_obj_t* parent) {
    lv_obj_t* tip = MakeTipBadge(parent);
    lv_obj_t* ring = lv_obj_create(tip);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 12, 12);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_align(ring, LV_ALIGN_CENTER, 0, 1);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(ring);
    lv_obj_t* stem = lv_obj_create(tip);
    lv_obj_remove_style_all(stem);
    lv_obj_set_size(stem, 2, 6);
    lv_obj_set_style_bg_color(stem, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(stem, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(stem, 1, 0);
    lv_obj_align(stem, LV_ALIGN_TOP_MID, 0, 3);
    lv_obj_clear_flag(stem, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(stem);
}

// 待机壁纸的角标：月牙。
void DrawMoonTipIcon(lv_obj_t* parent) {
    lv_obj_t* tip = MakeTipBadge(parent);
    lv_obj_t* moon = lv_obj_create(tip);
    lv_obj_remove_style_all(moon);
    lv_obj_set_size(moon, 10, 10);
    lv_obj_set_style_radius(moon, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(moon, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(moon, LV_OPA_COVER, 0);
    lv_obj_align(moon, LV_ALIGN_CENTER, -1, 0);
    lv_obj_clear_flag(moon, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(moon);
    // 白圆切出月牙（与角标白底同色）
    lv_obj_t* cut = lv_obj_create(tip);
    lv_obj_remove_style_all(cut);
    lv_obj_set_size(cut, 8, 8);
    lv_obj_set_style_radius(cut, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(cut, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(cut, LV_OPA_COVER, 0);
    lv_obj_align(cut, LV_ALIGN_CENTER, 3, -1);
    lv_obj_clear_flag(cut, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(cut);
}

// 阅读背景的角标：展开的书本，使用与阅读设置图标相同的 A1 透明蒙版。
void DrawBookTipIcon(lv_obj_t* parent) {
    static constexpr uint8_t pixels[] = {
        0x18, 0x18, 0x1e, 0x78, 0xde, 0x7b, 0xde, 0x7b,
        0xde, 0x7b, 0xde, 0x7b, 0xde, 0x7b, 0xde, 0x7b,
        0xde, 0x7b, 0xc6, 0x63, 0xc0, 0x03, 0xf8, 0x1f,
        0x1f, 0xf8, 0x03, 0xc0,
    };
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 16;
        d.header.h = 14;
        d.header.stride = 2;
        d.data_size = sizeof(pixels);
        d.data = pixels;
        return d;
    }();
    lv_obj_t* book = lv_image_create(MakeTipBadge(parent));
    lv_image_set_src(book, &icon);
    lv_obj_set_style_image_recolor(book, UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(book, LV_OPA_COVER, 0);
    lv_obj_center(book);
    Wallpaper_DisableScroll(book);
}

void Wallpaper_ShowMessage(lv_obj_t* host, const char* text) {
    if (host == nullptr) {
        return;
    }
    lv_obj_set_style_layout(host, LV_LAYOUT_NONE, 0);
    lv_obj_t* lbl = lv_label_create(host);
    lv_obj_set_style_text_font(lbl, Wallpaper_UiFont(), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(lbl, text != nullptr ? text : "");
    lv_obj_set_width(lbl, LV_PCT(100));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    Wallpaper_DisableScroll(lbl);
    Wallpaper_State().ui.list_empty = lbl;
}
