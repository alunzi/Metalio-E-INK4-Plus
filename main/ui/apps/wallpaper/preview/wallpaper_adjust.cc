#include <cstdint>
#include <cstdio>
#include <lvgl.h>
#include "ui/apps/wallpaper/preview/wallpaper_adjust.h"
#include "assets/lang_config.h"
#include "assets/lang_wallpaper.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/common/widgets/screen_common.h"

void ResetOrientState() {
    Wallpaper_State().preview.rot_cw = 0;
    Wallpaper_State().preview.mirror_h = false;
}

bool AdjustDirty() {
    return Wallpaper_State().preview.rot_cw != 0 || Wallpaper_State().preview.mirror_h;
}

void BindPreviewRasterToImg() {
    if (Wallpaper_State().preview.raster == nullptr || Wallpaper_State().ui.preview_img == nullptr) {
        return;
    }
    Wallpaper_State().preview.raster->BindDsc();
    lv_image_set_scale(Wallpaper_State().ui.preview_img, LV_SCALE_NONE);
    lv_image_set_src(Wallpaper_State().ui.preview_img, &Wallpaper_State().preview.raster->dsc);
    EpdSetContentRole(Wallpaper_State().ui.preview_img, EpdContentRole::WallpaperPreview);
    lv_obj_set_size(Wallpaper_State().ui.preview_img, Wallpaper_State().preview.raster->width,
                    Wallpaper_State().preview.raster->height);
    lv_obj_clear_flag(Wallpaper_State().ui.preview_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(Wallpaper_State().ui.preview_img);
    lv_obj_invalidate(Wallpaper_State().ui.preview_img);
    UiPageLifecycle::MarkDetails(Wallpaper_State().ui.preview_img);
}

void RefreshPreviewFromBase() {
    if (Wallpaper_State().preview.base == nullptr || Wallpaper_State().preview.base->empty()) {
        return;
    }
    if (Wallpaper_State().preview.raster == nullptr) {
        Wallpaper_State().preview.raster = new RasterImage();
    }
    OrientRasterImage(*Wallpaper_State().preview.base, Wallpaper_State().preview.rot_cw,
                         Wallpaper_State().preview.mirror_h, *Wallpaper_State().preview.raster);
    if (ScaleRasterToFit(*Wallpaper_State().preview.raster, FrameInner(kPreviewMaxW, kBorderW),
                         FrameInner(kPreviewMaxH, kBorderW), *Wallpaper_State().preview.raster)) {
        BindPreviewRasterToImg();
    }
}

void UpdateAdjustUi() {
    auto& state = Wallpaper_State();
    if (!state.screen_alive) {
        return;
    }
    const bool adjust_open = state.preview.adjust_open;
    auto set_hidden = [](lv_obj_t* obj, bool hidden) {
        if (obj == nullptr) {
            return;
        }
        if (hidden) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
        }
    };
    auto set_clickable = [](lv_obj_t* obj, bool clickable) {
        if (obj == nullptr) {
            return;
        }
        if (clickable) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
        } else {
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
        }
    };
    // 调整态只保留预览、元信息和调整操作：隐藏设为壁纸区，底部展开分段操作与取消/保存
    set_hidden(state.ui.set_head, adjust_open);
    set_hidden(state.ui.wall_card, adjust_open);
    set_hidden(state.ui.actions_head, adjust_open);
    if (state.ui.ops_card != nullptr) {
        lv_obj_set_height(state.ui.ops_card, adjust_open ? kWpRowH : 2 * kWpRowH);
    }
    if (state.ui.actions_section != nullptr) {
        lv_obj_set_height(state.ui.actions_section, adjust_open ? kWpActionsAdjustH : 2 * kWpRowH);
    }
    set_hidden(state.ui.ops_normal, adjust_open);
    set_hidden(state.ui.ops_adjust, !adjust_open);
    set_hidden(state.ui.adjust_info, !adjust_open);
    set_hidden(state.ui.save_row, !adjust_open);
    if (state.ui.adjust_info != nullptr) {
        char rotated[40] = {};
        char text[96] = {};
        std::snprintf(rotated, sizeof(rotated), LangString_WALLPAPER_ROTATED_FMT,
                      static_cast<int>(state.preview.rot_cw) * 90);
        std::snprintf(text, sizeof(text), "%s · %s", rotated,
                      state.preview.mirror_h ? LangString_WALLPAPER_MIRRORED_ON : LangString_WALLPAPER_MIRRORED_OFF);
        lv_label_set_text(state.ui.adjust_info, text);
    }
    auto style_cell = [](lv_obj_t* cell, bool active) {
        if (cell == nullptr) {
            return;
        }
        lv_obj_t* inner = lv_obj_get_child(cell, 0);
        if (inner == nullptr) {
            return;
        }
        lv_obj_set_style_bg_color(inner, active ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_t* label = lv_obj_get_child(inner, 0);
        if (label != nullptr) {
            lv_obj_set_style_text_color(label, active ? UiColorBackground() : UiColorForeground(), 0);
        }
    };
    style_cell(state.ui.mirror_btn, state.preview.mirror_h);

    const bool busy = state.workers.load_busy.load() || Wallpaper_OperationPending(WallpaperOperation::Save) ||
                      Wallpaper_OperationPending(WallpaperOperation::Delete) ||
                      Wallpaper_OperationPending(WallpaperOperation::Select);
    const bool can_enter =
        !adjust_open && state.preview.base != nullptr && !state.preview.base->empty() && !busy;
    set_clickable(state.ui.adjust_btn, can_enter);

    const bool xform_ok = adjust_open && !Wallpaper_OperationPending(WallpaperOperation::Save);
    set_clickable(state.ui.rotate_left_btn, xform_ok);
    set_clickable(state.ui.rotate_right_btn, xform_ok);
    set_clickable(state.ui.mirror_btn, xform_ok);
    StyleActionBtn(state.ui.cancel_btn, nullptr, false, xform_ok);
    if (state.ui.save_btn != nullptr && state.ui.save_lbl != nullptr) {
        StyleActionBtn(state.ui.save_btn, state.ui.save_lbl, true, xform_ok && AdjustDirty());
    }
}

void ExitAdjustMode(bool restore_preview) {
    Wallpaper_CloseDialog();
    if (!Wallpaper_State().preview.adjust_open) {
        UpdateAdjustUi();
        return;
    }
    Wallpaper_State().preview.adjust_open = false;
    ResetOrientState();
    if (restore_preview) {
        RefreshPreviewFromBase();
    }
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
}

void EnterAdjustMode() {
    if (Wallpaper_State().mode != UiMode::kPreview || Wallpaper_State().preview.adjust_open ||
        Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    if (Wallpaper_State().preview.base == nullptr || Wallpaper_State().preview.base->empty() ||
        Wallpaper_State().workers.load_busy.load() || Wallpaper_OperationPending(WallpaperOperation::Delete) ||
        Wallpaper_OperationPending(WallpaperOperation::Select)) {
        return;
    }
    ResetOrientState();
    Wallpaper_State().preview.adjust_open = true;
    RefreshPreviewFromBase();
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
}

void OnAdjustClicked(lv_event_t* /*e*/) {
    EnterAdjustMode();
}

void OnAdjustCancelClicked(lv_event_t* /*e*/) {
    if (Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    ExitAdjustMode(true);
}

void OnRotateLeftClicked(lv_event_t* /*e*/) {
    if (!Wallpaper_State().preview.adjust_open || Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    Wallpaper_State().preview.rot_cw = static_cast<uint8_t>((Wallpaper_State().preview.rot_cw + 3) & 3);
    RefreshPreviewFromBase();
    UpdateAdjustUi();
}

void OnRotateRightClicked(lv_event_t* /*e*/) {
    if (!Wallpaper_State().preview.adjust_open || Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    Wallpaper_State().preview.rot_cw = static_cast<uint8_t>((Wallpaper_State().preview.rot_cw + 1) & 3);
    RefreshPreviewFromBase();
    UpdateAdjustUi();
}

void OnMirrorHClicked(lv_event_t* /*e*/) {
    if (!Wallpaper_State().preview.adjust_open || Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    // 对当前画面水平镜像：H∘R^r∘H^m = R^{-r}∘H^{m+1}
    Wallpaper_State().preview.rot_cw = static_cast<uint8_t>((4 - Wallpaper_State().preview.rot_cw) & 3);
    Wallpaper_State().preview.mirror_h = !Wallpaper_State().preview.mirror_h;
    RefreshPreviewFromBase();
    UpdateAdjustUi();
}

void ShowOverwriteDialog() {
    if (!Wallpaper_State().screen_alive || Wallpaper_State().ui.dialog_mask != nullptr ||
        Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    ScreenDialogAction actions[] = {
        {LangString_WALLPAPER_SAVE_AS, +[] { ScheduleSaveTransform(true); }},
        {LangString_WALLPAPER_OVERWRITE, +[] { ScheduleSaveTransform(false); }},
        {LangString_COMMON_CANCEL, {}}
    };
    auto* mask = ScreenShowChoiceDialog(Wallpaper_State().ui.screen, LangString_WALLPAPER_SAVE, actions, 3);
    Wallpaper_State().ui.dialog_mask = mask;
    if (mask) {
        lv_obj_add_event_cb(mask, [](lv_event_t*) { Wallpaper_State().ui.dialog_mask = nullptr; },
                            LV_EVENT_DELETE, nullptr);
    }
}

void OnSaveClicked(lv_event_t* /*e*/) {
    if (!Wallpaper_State().preview.adjust_open || Wallpaper_OperationPending(WallpaperOperation::Save)) {
        return;
    }
    if (!AdjustDirty()) {
        return;
    }
    ShowOverwriteDialog();
}
