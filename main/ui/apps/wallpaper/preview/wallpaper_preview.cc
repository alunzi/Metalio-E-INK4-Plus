#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <new>
#include <string>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/common/widgets/screen_text.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/wallpaper/preview/wallpaper_preview.h"
#include "assets/lang_config.h"
#include "assets/lang_wallpaper.h"
#include "business/reader/reader.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/wallpaper/preview/wallpaper_adjust.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/apps/wallpaper/wallpaper_ops.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/drawing/font/ui_fonts.h"

struct LoadWork : ScreenUiCompletion {
    int index = -1;
    uint32_t epoch = 0;
    uint32_t generation = 0;
    bool ok = false;
    StorageError storage_error; // 文件访问失败的原始原因
    ImageDecodeError error = ImageDecodeError::kFailed;  // 解码或预览准备失败原因
    std::unique_ptr<RasterImage> img;                    // 完成前由工作对象持有解码结果
    std::unique_ptr<RasterImage> base;                   // 调整态基准，后台裁边后复制
    char path[SD_FILE_PATH_CAPACITY] = {};
};

static void ShowPreviewDecodeFailure(ImageDecodeError error, const StorageError& storage_error = {}) {
    auto& st = Wallpaper_State();
    st.preview.decode_error = error == ImageDecodeError::kNone ? ImageDecodeError::kFailed : error;
    char message[80] = {};
    Wallpaper_FormatDecodeFailure(message, sizeof(message), st.preview.decode_error, storage_error);
    if (st.ui.preview_status) {
        lv_obj_add_flag(st.ui.preview_status, LV_OBJ_FLAG_HIDDEN);
    }
    ScreenShowToast(message);
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
}

// 预解码完成后直接进入详情页：一次切页即完整画面，不出现空页或低清中间帧。
static void EnterPreviewWithImage(int index, std::unique_ptr<RasterImage> img, std::unique_ptr<RasterImage> base) {
    auto& state = Wallpaper_State();
    CancelWallpaperDirectory();
    CancelThumbFill();
    Wallpaper_CloseDialog();
    state.preview.adjust_open = false;
    ResetOrientState();
    state.preview.idx = index;
    ClearPreviewImage();
    state.preview.raster = img.release();
    state.preview.base = base.release();
    ShowMode(UiMode::kPreview);
    BindPreviewRasterToImg();
    if (state.ui.preview_status != nullptr) {
        lv_obj_add_flag(state.ui.preview_status, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
    Wallpaper_RequestPageRefresh();
}

static void ApplyPreviewResult(ScreenUiCompletion* completion) {
    std::unique_ptr<LoadWork> work(static_cast<LoadWork*>(completion));
    auto* msg = work.get();
    auto& state = Wallpaper_State();
    state.workers.load_busy.store(false);
    if (!state.screen_alive || state.decode_paused) {
        return;
    }
    const bool in_preview = state.mode == UiMode::kPreview;
    const bool in_pending = state.mode == UiMode::kList && state.preview.pending_idx >= 0;
    if (!in_preview && !in_pending) {
        return;
    }
    const int waiting = in_preview ? state.preview.idx : state.preview.pending_idx;
    if (msg->epoch != state.epoch || msg->generation != state.decode_generation || msg->index != waiting) {
        if (state.preview.retry_load) {
            if (in_preview) {
                ScheduleLoadPreview(state.preview.idx);
            } else if (in_pending) {
                ScheduleLoadPreview(state.preview.pending_idx);
            }
        }
        return;
    }

    const bool ok = msg->ok && msg->img != nullptr && !msg->img->empty() && msg->base != nullptr;
    if (!ok) {
        const auto error = msg->error == ImageDecodeError::kNone ? ImageDecodeError::kFailed : msg->error;
        if (in_pending) {
            // 预解码失败留在列表页，只提示错误
            state.preview.pending_idx = -1;
            char message[80] = {};
            Wallpaper_FormatDecodeFailure(message, sizeof(message), error, msg->storage_error);
            ScreenShowToast(message);
            return;
        }
        ShowPreviewDecodeFailure(error, msg->storage_error);
        return;
    }
    if (in_pending) {
        state.preview.pending_idx = -1;
        EnterPreviewWithImage(msg->index, std::move(msg->img), std::move(msg->base));
        return;
    }

    ClearPreviewImage();
    state.preview.raster = msg->img.release();
    state.preview.base = msg->base.release();
    BindPreviewRasterToImg();
    if (state.ui.preview_status != nullptr) {
        lv_obj_add_flag(state.ui.preview_status, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
}

static void LoadPreviewTask(void* arg) {
    auto* work = static_cast<LoadWork*>(arg);
    auto* msg = work;
    try {
        WallpaperDecodeToken token{msg->epoch, msg->generation};
        msg->img.reset(new (std::nothrow) RasterImage());
        if (msg->img == nullptr) {
            msg->error = ImageDecodeError::kNoMemory;
        } else if (!DecodeImageFileToL8(work->path, FrameInner(kPreviewMaxW, kBorderW),
                                        FrameInner(kPreviewMaxH, kBorderW), *msg->img, Wallpaper_DecodeCancelled,
                                        &token, &msg->error, &msg->storage_error)) {
            msg->img.reset();
        } else {
            // 裁白边与调整基准复制在后台完成，界面线程只负责绑定
            TrimRasterLetterbox(*msg->img);
            msg->base.reset(new RasterImage(*msg->img));
            msg->ok = !msg->base->empty();
            if (!msg->ok) {
                msg->error = ImageDecodeError::kNoMemory;
            }
        }
    } catch (const std::bad_alloc&) {
        msg->ok = false;
        msg->img.reset();
        msg->base.reset();
        msg->error = ImageDecodeError::kNoMemory;
    }
    if (msg->storage_error) {
        LogStorageError(TAG, msg->storage_error);
    } else if (!msg->ok && msg->error != ImageDecodeError::kCancelled) {
        ESP_LOGE(TAG, "preview decode failed: reason=%u", static_cast<unsigned>(msg->error));
    }
    ScreenCompleteWork(work);
}

void ClearPreviewImage() {
    Wallpaper_State().preview.decode_error = ImageDecodeError::kNone;
    Wallpaper_State().preview.retry_load = false;
    if (Wallpaper_State().ui.preview_img != nullptr) {
        lv_image_set_src(Wallpaper_State().ui.preview_img, nullptr);
        lv_obj_add_flag(Wallpaper_State().ui.preview_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (Wallpaper_State().preview.raster != nullptr) {
        delete Wallpaper_State().preview.raster;
        Wallpaper_State().preview.raster = nullptr;
    }
    if (Wallpaper_State().preview.base != nullptr) {
        delete Wallpaper_State().preview.base;
        Wallpaper_State().preview.base = nullptr;
    }
    Wallpaper_State().preview.pending_idx = -1;
    Wallpaper_State().preview.meta_index = -1;
    Wallpaper_State().preview.meta_hint = 0;
    Wallpaper_State().preview.rot_cw = 0;
    Wallpaper_State().preview.mirror_h = false;
}

static void FailPreviewRequest(ImageDecodeError error, const StorageError& storage_error = {}) {
    auto& state = Wallpaper_State();
    const auto code = error == ImageDecodeError::kNone ? ImageDecodeError::kFailed : error;
    if (state.mode == UiMode::kList) {
        state.preview.pending_idx = -1;
        char message[80] = {};
        Wallpaper_FormatDecodeFailure(message, sizeof(message), code, storage_error);
        ScreenShowToast(message);
        return;
    }
    ShowPreviewDecodeFailure(code, storage_error);
}

void ScheduleLoadPreview(int index) {
    auto& state = Wallpaper_State();
    const bool pending = state.mode == UiMode::kList && state.preview.pending_idx == index;
    if (state.decode_paused || !state.screen_alive || (state.mode != UiMode::kPreview && !pending)) {
        return;
    }
    if (index < 0 || index >= static_cast<int>(Wallpaper_State().list.files.size())) {
        ESP_LOGW(TAG, "preview skip: bad index=%d files=%u", index,
                 static_cast<unsigned>(Wallpaper_State().list.files.size()));
        return;
    }
    if (state.workers.load_busy.exchange(true)) {
        state.preview.retry_load = true;
        return;
    }
    state.preview.retry_load = false;
    auto* work = new (std::nothrow) LoadWork{};
    if (work == nullptr) {
        Wallpaper_State().workers.load_busy.store(false);
        ESP_LOGE(TAG, "preview request allocation failed");
        FailPreviewRequest(ImageDecodeError::kNoMemory);
        return;
    }
    work->apply = ApplyPreviewResult;
    Wallpaper_State().preview.decode_error = ImageDecodeError::kNone;
    work->index = index;
    work->epoch = Wallpaper_State().epoch;
    work->generation = Wallpaper_State().decode_generation.load();
    std::snprintf(work->path, sizeof(work->path), "%s", Wallpaper_State().list.files[static_cast<size_t>(index)].path);
    if (!TaskExecutor::Schedule([work] { LoadPreviewTask(work); }, TaskDomain::Image)) {
        delete work;
        state.workers.load_busy.store(false);
        ESP_LOGW(TAG, "operation=preview stage=submit result=rejected");
        FailPreviewRequest(ImageDecodeError::kFailed, {StorageErrorCode::Rejected, StorageStage::Submit});
    }
}

void RequestPreviewLoadAfterFrame() {
    auto& state = Wallpaper_State();
    if (state.ui.preview_status) {
        lv_label_set_text(state.ui.preview_status, LangString_WALLPAPER_LOADING);
        lv_obj_clear_flag(state.ui.preview_status, LV_OBJ_FLAG_HIDDEN);
    }
    state.lifecycle.DeferDetails([] { ScheduleLoadPreview(Wallpaper_State().preview.idx); });
}

void RequestOpenPreview(int index) {
    auto& state = Wallpaper_State();
    if (index < 0 || index >= static_cast<int>(state.list.files.size()) || state.mode != UiMode::kList ||
        !state.screen_alive.load() || state.decode_paused.load() || state.list.loading ||
        Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return;
    }
    if (state.preview.pending_idx == index && state.workers.load_busy.load()) {
        return;
    }
    // 换目标或重试都作废旧结果；解码在列表页后台完成后再切详情
    state.decode_generation.fetch_add(1);
    CancelThumbFill();
    state.preview.pending_idx = index;
    ScheduleLoadPreview(index);
}

void CancelPreviewOpen() {
    auto& state = Wallpaper_State();
    if (state.preview.pending_idx < 0) {
        return;
    }
    state.preview.pending_idx = -1;
    state.decode_generation.fetch_add(1);
}

void OpenPreview(int index) {
    if (index < 0 || index >= static_cast<int>(Wallpaper_State().list.files.size())) {
        return;
    }
    CancelWallpaperDirectory();
    CancelThumbFill();
    Wallpaper_State().decode_generation.fetch_add(1);
    Wallpaper_CloseDialog();
    Wallpaper_State().preview.adjust_open = false;
    ResetOrientState();
    Wallpaper_State().preview.idx = index;
    ClearPreviewImage();
    ShowMode(UiMode::kPreview);
    UpdateEnableButtonUi();
    UpdateDeleteButtonUi();
    UpdateAdjustUi();
    RequestPreviewLoadAfterFrame();
    Wallpaper_RequestPageRefresh();
}

void ClosePreview() {
    Wallpaper_State().decode_generation.fetch_add(1);
    Wallpaper_CloseDialog();
    if (Wallpaper_OperationPending(WallpaperOperation::Save)) {
        Wallpaper_CancelRequest();
    }
    Wallpaper_State().preview.adjust_open = false;
    ResetOrientState();
    Wallpaper_State().preview.idx = -1;
    ClearPreviewImage();
    ShowMode(UiMode::kList);
    CollectWallpapers();
    RebuildListPage();
    Wallpaper_RequestPageRefresh();
}

static lv_obj_t* WpBox(lv_obj_t* parent, lv_coord_t w, lv_coord_t h) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, w, h);
    Wallpaper_DisableScroll(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    return box;
}

static lv_obj_t* WpLabel(lv_obj_t* parent, const char* text, const lv_font_t* font) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(lbl, text);
    return lbl;
}

static void DrawWpCard(lv_event_t* event) {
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
    draw.radius = kWpCardR;
    lv_draw_rect(lv_event_get_layer(event), &draw, &area);
}

static lv_obj_t* WpCard(lv_obj_t* parent, lv_coord_t w, lv_coord_t h) {
    lv_obj_t* card = WpBox(parent, w, h);
    lv_obj_add_event_cb(card, DrawWpCard, LV_EVENT_DRAW_MAIN, nullptr);
    return card;
}

static void WpAddSeparator(lv_obj_t* card, lv_coord_t card_w, int index) {
    lv_obj_t* line = WpBox(card, card_w - kWpCardInset - kWpCardRightInset, 1);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_pos(line, kWpCardInset, (index + 1) * kWpRowH - 1);
}

static void DrawWpChevron(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UiColorForeground();
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    line.p1.x = a.x1 + 4;
    line.p1.y = a.y1 + 2;
    line.p2.x = a.x1 + 11;
    line.p2.y = a.y1 + 14;
    lv_draw_line(lv_event_get_layer(event), &line);
    line.p1 = line.p2;
    line.p2.x = a.x1 + 4;
    line.p2.y = a.y1 + 26;
    lv_draw_line(lv_event_get_layer(event), &line);
}

static lv_obj_t* WpAddSection(lv_obj_t* parent, lv_coord_t width, const char* title, const char* hint) {
    lv_obj_t* head = WpBox(parent, width, kWpHeadH);
    const lv_font_t* title_font = UiFont(UiFontRole::CaptionEmphasis);
    if (title_font == nullptr) {
        title_font = Wallpaper_UiFont();
    }
    lv_obj_t* lbl = WpLabel(head, title, title_font);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 2, 0);
    if (hint != nullptr && hint[0] != '\0') {
        const lv_font_t* hint_font = UiFont(UiFontRole::Caption);
        if (hint_font == nullptr) {
            hint_font = Wallpaper_UiFont();
        }
        lv_obj_t* hint_lbl = WpLabel(head, hint, hint_font);
        lv_obj_align(hint_lbl, LV_ALIGN_RIGHT_MID, -kWpCardRightInset, 0);
    }
    return head;
}

static lv_obj_t* WpAddRow(lv_obj_t* card, lv_coord_t card_w, int index) {
    lv_obj_t* row = WpBox(card, card_w, kWpRowH);
    lv_obj_set_pos(row, 0, index * kWpRowH);
    return row;
}

static lv_obj_t* WpCreateCheck(lv_obj_t* row, lv_coord_t row_w, lv_event_cb_t cb) {
    lv_obj_t* box = lv_obj_create(row);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, kWpDetailCheck, kWpDetailCheck);
    lv_obj_set_pos(box, row_w - kWpCardRightInset - kWpDetailCheck, (kWpRowH - kWpDetailCheck) / 2);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(box, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    Wallpaper_DisableScroll(box);
    HapticAttachClick(box);
    if (cb != nullptr) {
        lv_obj_add_event_cb(box, cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_t* check = lv_line_create(box);
    static const lv_point_precise_t kCheckPts[] = {{0, 8}, {6, 14}, {18, 0}};
    lv_line_set_points(check, kCheckPts, 3);
    lv_obj_set_style_line_width(check, 4, 0);
    lv_obj_set_style_line_color(check, UiColorBackground(), 0);
    lv_obj_center(check);
    lv_obj_clear_flag(check, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
    return box;
}

static lv_obj_t* WpCreateModeTag(lv_obj_t* row, lv_coord_t row_w, lv_event_cb_t cb, lv_obj_t** out_lbl) {
    lv_obj_t* tag = lv_obj_create(row);
    lv_obj_remove_style_all(tag);
    lv_obj_set_height(tag, kWpTagH);
    lv_obj_set_width(tag, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(tag, 14, 0);
    lv_obj_set_style_pad_ver(tag, 0, 0);
    lv_obj_set_style_border_width(tag, 2, 0);
    lv_obj_set_style_border_color(tag, UiColorForeground(), 0);
    lv_obj_set_style_radius(tag, kWpTagR, 0);
    lv_obj_set_style_bg_color(tag, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(tag, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tag, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    Wallpaper_DisableScroll(tag);
    HapticAttachClick(tag);
    if (cb != nullptr) {
        lv_obj_add_event_cb(tag, cb, LV_EVENT_CLICKED, nullptr);
    }
    const lv_font_t* font = UiFont(UiFontRole::Caption);
    if (font == nullptr) {
        font = Wallpaper_UiFont();
    }
    lv_obj_t* lbl = lv_label_create(tag);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(lbl, LangString_WALLPAPER_MODE_FULL_SHORT);
    lv_obj_align(tag, LV_ALIGN_RIGHT_MID, -(kWpCardRightInset + kWpDetailCheck + 14), 0);
    lv_obj_add_flag(tag, LV_OBJ_FLAG_HIDDEN);
    if (out_lbl != nullptr) {
        *out_lbl = lbl;
    }
    return tag;
}

static void WpMakeBtn(lv_obj_t* parent, lv_coord_t w, const char* text, lv_event_cb_t cb, bool filled,
                      lv_obj_t** out_btn, lv_obj_t** out_lbl) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, w, kWpBtnH);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    Wallpaper_DisableScroll(btn);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, Wallpaper_UiFont(), 0);
    lv_label_set_text(lbl, text);
    StyleActionBtn(btn, lbl, filled, true);
    if (out_btn != nullptr) {
        *out_btn = btn;
    }
    if (out_lbl != nullptr) {
        *out_lbl = lbl;
    }
}

void BuildPreviewBody(lv_obj_t* scr, lv_coord_t status_h) {
    auto& state = Wallpaper_State();
    auto& ui = state.ui;
    const lv_coord_t content_w = Wallpaper_ContentWidth();
    const lv_font_t* row_font = UiFont(UiFontRole::Body);
    if (row_font == nullptr) {
        row_font = Wallpaper_UiFont();
    }

    lv_obj_t* preview_body = lv_obj_create(scr);
    lv_obj_remove_style_all(preview_body);
    lv_obj_set_size(preview_body, LV_HOR_RES, LV_VER_RES - status_h);
    lv_obj_align(preview_body, LV_ALIGN_TOP_MID, 0, status_h);
    lv_obj_set_style_bg_opa(preview_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(preview_body, kPad, 0);
    lv_obj_set_style_pad_top(preview_body, 6, 0);
    lv_obj_set_style_pad_bottom(preview_body, 16, 0);
    lv_obj_set_flex_flow(preview_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(preview_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(preview_body, 12, 0);
    Wallpaper_DisableScroll(preview_body);
    lv_obj_add_flag(preview_body, LV_OBJ_FLAG_HIDDEN);
    ui.preview_body = preview_body;

    lv_obj_t* header = ScreenCreatePageHeader(preview_body, 0);
    auto* back = ScreenCreateBackButton(header, [](lv_event_t*) { ClosePreview(); });
    lv_obj_align(back, LV_ALIGN_LEFT_MID, kScreenListSideInset - kPad, 0);
    ScreenCreatePageTitle(header, LangString_WALLPAPER_DETAIL_TITLE, kScreenBackButtonWidth);

    lv_obj_t* img_host = lv_obj_create(preview_body);
    lv_obj_remove_style_all(img_host);
    lv_obj_set_style_bg_opa(img_host, LV_OPA_TRANSP, 0);
    lv_obj_set_width(img_host, content_w);
    lv_obj_set_flex_grow(img_host, 1);
    lv_obj_clear_flag(img_host, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(img_host);

    lv_obj_t* img = lv_image_create(img_host);
    lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    ui.preview_img = img;

    lv_obj_t* preview_status = lv_label_create(img_host);
    lv_obj_set_style_text_font(preview_status, Wallpaper_UiFont(), 0);
    lv_obj_set_style_text_color(preview_status, UiColorForeground(), 0);
    lv_obj_set_style_text_align(preview_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(preview_status, "");
    lv_obj_center(preview_status);
    ui.preview_status = preview_status;

    lv_obj_t* preview_meta = lv_obj_create(preview_body);
    lv_obj_remove_style_all(preview_meta);
    lv_obj_set_width(preview_meta, content_w);
    lv_obj_set_height(preview_meta, kWpMetaH);
    lv_obj_set_flex_flow(preview_meta, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(preview_meta, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(preview_meta, 12, 0);
    lv_obj_clear_flag(preview_meta, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(preview_meta);
    ui.preview_meta = preview_meta;

    ui.set_head = WpAddSection(preview_body, content_w, LangString_WALLPAPER_GROUP_SET, nullptr);
    lv_obj_t* wall_card = WpCard(preview_body, content_w, 3 * kWpRowH);
    ui.wall_card = wall_card;

    auto make_set_row = [&](int index, const char* label, lv_event_cb_t toggle_cb, lv_event_cb_t mode_cb,
                            lv_obj_t** out_row, lv_obj_t** out_check, lv_obj_t** out_tag,
                            lv_obj_t** out_tag_lbl) {
        lv_obj_t* row = WpAddRow(wall_card, content_w, index);
        // 整行可点，扩大勾选热区；右侧小标签与勾选框各自消费点击
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(row);
        lv_obj_add_event_cb(row, toggle_cb, LV_EVENT_CLICKED, nullptr);
        *out_row = row;
        lv_obj_t* lbl = WpLabel(row, label, row_font);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, kWpCardInset, 0);
        if (out_tag != nullptr) {
            *out_tag = WpCreateModeTag(row, content_w, mode_cb, out_tag_lbl);
        }
        *out_check = WpCreateCheck(row, content_w, toggle_cb);
    };
    make_set_row(0, LangString_WALLPAPER_SET_SHUTDOWN, OnWallpaperShutdownToggled, OnWallpaperShutdownModeClicked,
                 &ui.shutdown_row, &ui.shutdown_check, &ui.shutdown_tag, &ui.shutdown_tag_lbl);
    make_set_row(1, LangString_WALLPAPER_SET_STANDBY, OnWallpaperStandbyToggled, OnWallpaperStandbyModeClicked,
                 &ui.standby_row, &ui.standby_check, &ui.standby_tag, &ui.standby_tag_lbl);
    make_set_row(2, LangString_WALLPAPER_SET_READING, OnWallpaperReadingToggled, nullptr, &ui.reading_row,
                 &ui.reading_check, nullptr, nullptr);
    WpAddSeparator(wall_card, content_w, 0);
    WpAddSeparator(wall_card, content_w, 1);

    ui.actions_head = WpAddSection(preview_body, content_w, LangString_WALLPAPER_GROUP_ACTIONS, nullptr);
    lv_obj_t* actions_section = WpBox(preview_body, content_w, 2 * kWpRowH);
    ui.actions_section = actions_section;
    lv_obj_t* ops_card = WpCard(actions_section, content_w, 2 * kWpRowH);
    lv_obj_set_pos(ops_card, 0, 0);
    ui.ops_card = ops_card;
    lv_obj_t* ops_normal = WpBox(ops_card, content_w, 2 * kWpRowH);
    lv_obj_set_pos(ops_normal, 0, 0);
    ui.ops_normal = ops_normal;

    lv_obj_t* adjust_row = WpBox(ops_normal, content_w, kWpRowH);
    lv_obj_set_pos(adjust_row, 0, 0);
    lv_obj_add_flag(adjust_row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(adjust_row);
    lv_obj_add_event_cb(adjust_row, OnAdjustClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* adjust_lbl = WpLabel(adjust_row, LangString_WALLPAPER_ADJUST, row_font);
    lv_obj_align(adjust_lbl, LV_ALIGN_LEFT_MID, kWpCardInset, 0);
    lv_obj_t* chevron = WpBox(adjust_row, 16, 28);
    lv_obj_set_pos(chevron, content_w - kWpCardRightInset - 16, (kWpRowH - 28) / 2);
    lv_obj_add_event_cb(chevron, DrawWpChevron, LV_EVENT_DRAW_MAIN, nullptr);
    ui.adjust_btn = adjust_row;

    lv_obj_t* del_row = WpBox(ops_normal, content_w, kWpRowH);
    lv_obj_set_pos(del_row, 0, kWpRowH);
    lv_obj_add_flag(del_row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(del_row);
    lv_obj_add_event_cb(del_row, Wallpaper_OnDeleteClicked, LV_EVENT_CLICKED, nullptr);
    ui.delete_btn = del_row;
    ui.delete_lbl = WpLabel(del_row, LangString_WALLPAPER_DELETE_BTN, row_font);
    lv_obj_align(ui.delete_lbl, LV_ALIGN_LEFT_MID, kWpCardInset, 0);
    WpAddSeparator(ops_normal, content_w, 0);

    lv_obj_t* ops_adjust = WpBox(ops_card, content_w, kWpRowH);
    lv_obj_set_pos(ops_adjust, 0, 0);
    lv_obj_add_flag(ops_adjust, LV_OBJ_FLAG_HIDDEN);
    ui.ops_adjust = ops_adjust;

    const char* seg_texts[3] = {LangString_WALLPAPER_ROTATE_LEFT, LangString_WALLPAPER_ROTATE_RIGHT,
                                LangString_WALLPAPER_MIRROR_H};
    lv_event_cb_t seg_cbs[3] = {OnRotateLeftClicked, OnRotateRightClicked, OnMirrorHClicked};
    lv_obj_t** seg_btns[3] = {&ui.rotate_left_btn, &ui.rotate_right_btn, &ui.mirror_btn};
    const lv_coord_t cell_w = content_w / 3;
    const lv_coord_t cell_inner_w = cell_w - 14;
    const lv_coord_t cell_inner_h = 56;
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* cell = WpBox(ops_adjust, cell_w, kWpRowH);
        lv_obj_set_pos(cell, i * cell_w, 0);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(cell);
        lv_obj_add_event_cb(cell, seg_cbs[i], LV_EVENT_CLICKED, nullptr);
        lv_obj_t* inner = WpBox(cell, cell_inner_w, cell_inner_h);
        lv_obj_center(inner);
        lv_obj_set_style_radius(inner, 10, 0);
        lv_obj_set_style_bg_color(inner, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(inner, LV_OPA_COVER, 0);
        lv_obj_t* text = WpLabel(inner, seg_texts[i], Wallpaper_UiFont());
        lv_obj_center(text);
        *seg_btns[i] = cell;
        if (i < 2) {
            lv_obj_t* sep = WpBox(cell, 2, kWpRowH - 32);
            lv_obj_set_pos(sep, cell_w - 2, 16);
            lv_obj_set_style_bg_color(sep, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
        }
    }

    lv_obj_t* adjust_info = lv_label_create(actions_section);
    lv_obj_set_style_text_font(adjust_info, UiFont(UiFontRole::Caption) != nullptr ? UiFont(UiFontRole::Caption)
                                                                                    : Wallpaper_UiFont(),
                               0);
    lv_obj_set_style_text_color(adjust_info, UiColorForeground(), 0);
    lv_obj_set_style_text_align(adjust_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(adjust_info, 0, kWpAdjustInfoY);
    lv_obj_set_size(adjust_info, content_w, 30);
    lv_label_set_text(adjust_info, "");
    lv_obj_clear_flag(adjust_info, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(adjust_info, LV_OBJ_FLAG_HIDDEN);
    ui.adjust_info = adjust_info;

    lv_obj_t* save_row = WpBox(actions_section, content_w, kWpBtnH);
    lv_obj_set_pos(save_row, 0, kWpSaveRowY);
    lv_obj_add_flag(save_row, LV_OBJ_FLAG_HIDDEN);
    ui.save_row = save_row;
    const lv_coord_t half_w = (content_w - 16) / 2;
    WpMakeBtn(save_row, half_w, LangString_COMMON_CANCEL, OnAdjustCancelClicked, false, &ui.cancel_btn, nullptr);
    lv_obj_set_pos(ui.cancel_btn, 0, 0);
    WpMakeBtn(save_row, half_w, LangString_WALLPAPER_SAVE, OnSaveClicked, true, &ui.save_btn, &ui.save_lbl);
    lv_obj_set_pos(ui.save_btn, content_w - half_w, 0);
}
