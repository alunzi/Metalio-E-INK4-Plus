#include "ui/apps/book/shelf/book_shelf_weread.h"
#include "ui/apps/book/shelf/book_shelf_weread_icon.h"
#include "ui/apps/book/shelf/book_shelf_mp.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include <esp_log.h>
#include <lvgl.h>

#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/reader/book_library.h"
#include "business/reader/book_reader_prefs.h"
#include "business/weread/weread_service.h"
#include "business/weread/weread_voice_search.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/reader/book_open_worker.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/ui_qrcode.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_search_field.h"
#include "infra/storage/settings.h"

namespace {

constexpr const char* TAG = "WereadShelf";

// 登录遮罩静态引用（同一时间只允许一个登录遮罩）
lv_obj_t* s_login_overlay = nullptr;
lv_obj_t* s_login_qr = nullptr;
lv_obj_t* s_login_status = nullptr;
lv_obj_t* s_login_count = nullptr;
lv_obj_t* s_login_painted_qr = nullptr;
std::string s_login_painted_url;

// 状态机变化检测
bool s_prev_syncing = false;
bool s_prev_synced = false;
bool s_prev_logged_in = false;
int s_prev_shelf_count = 0;
WereadTransferState s_prev_transfer_state = WereadTransferState::kIdle;
std::string s_prev_transfer_book;
bool s_timer_tick_guard = false;
uint32_t s_prev_cover_revision = 0;
int s_scroll_pages = 0;
int s_scroll_stride = kQuietShelfPageH;

// ---------------------------------------------------------------- 小工具

void StyleTransparent(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
}

lv_obj_t* MakeLabel(lv_obj_t* parent, const char* text, UiFontRole role, lv_color_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_remove_style_all(label);
    lv_obj_set_style_text_font(label, UiFont(role), 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

lv_obj_t* MakeButton(lv_obj_t* parent, const char* text, bool primary, lv_coord_t x, lv_coord_t y, lv_coord_t w,
                     lv_coord_t h, lv_event_cb_t cb, void* user_data = nullptr) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_radius(btn, 18, 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(btn, primary ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    if (cb != nullptr) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    lv_obj_t* label = MakeLabel(btn, text, UiFontRole::CaptionEmphasis, primary ? UiColorBackground() : UiColorForeground());
    lv_obj_set_size(label, w - 16, UiFont(UiFontRole::Caption)->line_height);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);
    return btn;
}

std::string LowerAscii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return value;
}

bool MatchesQuery(const WereadBook& book, const std::string& query) {
    if (query.empty()) {
        return true;
    }
    const std::string needle = LowerAscii(query);
    if (LowerAscii(book.title).find(needle) != std::string::npos) {
        return true;
    }
    return LowerAscii(book.author).find(needle) != std::string::npos;
}

// --------------------------------------------------------------- 提示/弹层

void CloseOverlays() {
    auto& shelf = Book_State().shelf;
    if (shelf.weread_sheet != nullptr && lv_obj_is_valid(shelf.weread_sheet)) {
        lv_obj_delete(shelf.weread_sheet);
    }
    shelf.weread_sheet = nullptr;
    if (s_login_overlay != nullptr && lv_obj_is_valid(s_login_overlay)) {
        lv_obj_delete(s_login_overlay);
    }
    s_login_overlay = nullptr;
    s_login_qr = nullptr;
    s_login_status = nullptr;
    s_login_count = nullptr;
    s_login_painted_qr = nullptr;
    s_login_painted_url.clear();
    if (shelf.weread_overlay != nullptr && lv_obj_is_valid(shelf.weread_overlay)) {
        lv_obj_delete(shelf.weread_overlay);
    }
    shelf.weread_overlay = nullptr;
    shelf.weread_sheet_cover.Reset();
    shelf.weread_sheet_progress_track = nullptr;
    shelf.weread_sheet_progress_fill = nullptr;
    shelf.weread_sheet_state_label = nullptr;
    shelf.weread_sheet_book_id.clear();
    WereadLoginCancel();
}

// 通过 index 取当前展示列表里的书（用于回调，避免裸指针失效）
bool GetBookByIndex(int index, WereadBook* out) {
    const auto& books = Book_State().shelf.weread_books;
    if (index < 0 || index >= static_cast<int>(books.size())) {
        return false;
    }
    if (out != nullptr) {
        *out = books[static_cast<size_t>(index)];
    }
    return true;
}

// ----------------------------------------------------------- 底部操作 Sheet

lv_obj_t* CreateCoverFrame(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                           const char* placeholder, lv_coord_t radius, lv_coord_t pad);
lv_obj_t* CreateStoreCoverFrame(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                                const std::string& title, lv_coord_t radius, lv_coord_t pad);

void OnSheetScrimClicked(lv_event_t* e) {
    auto* overlay = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    auto& shelf = Book_State().shelf;
    if (overlay != nullptr && overlay == shelf.weread_sheet) {
        CloseOverlays();
    }
}

void OnSheetPrimaryClicked(lv_event_t* e);
void OnSheetSecondaryClicked(lv_event_t* e);
void OnSheetContinueClicked(lv_event_t*);
void OnSheetPauseClicked(lv_event_t* e);
void OnSheetResumeClicked(lv_event_t* e);

void AddSheetCover(lv_obj_t* panel, const WereadBook& book, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h) {
    auto& shelf = Book_State().shelf;
    lv_obj_t* cover_host = CreateStoreCoverFrame(panel, x, y, w, h, book.title, 12, 4);
    shelf.weread_sheet_cover = RasterImage();
    const std::string cached_cover = WereadCoverPath(book.book_id);
    if (!cached_cover.empty() && access(cached_cover.c_str(), R_OK) == 0) {
        BookInfo cover_info;
        cover_info.path = cached_cover;
        EnqueueListCoverFill(cover_info, w - 12, h - 12, cover_host, &shelf.weread_sheet_cover);
        DeferBookDetails(ScheduleListCoverFill, CancelListCoverFill);
    }
}

// ------------------------------------------------------ 微信读书状态图标

lv_obj_t* CreateCloudArt(lv_obj_t* parent, bool small, bool cached, lv_obj_t** halo_out, lv_obj_t** ink_out) {
    const lv_coord_t w = small ? 30 : 34;
    const lv_coord_t h = small ? 25 : 29;
    lv_obj_t* cloud = lv_obj_create(parent);
    lv_obj_remove_style_all(cloud);
    lv_obj_set_size(cloud, w, h);
    lv_obj_set_style_bg_opa(cloud, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(cloud, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(cloud, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* halo = lv_image_create(cloud);
    lv_image_set_src(halo, small ? WereadIconCloudHaloSmall() : WereadIconCloudHaloLarge());
    lv_obj_set_style_image_recolor(halo, UiColorBackground(), 0);
    lv_obj_set_style_image_recolor_opa(halo, LV_OPA_COVER, 0);
    lv_obj_set_pos(halo, 0, 0);
    lv_obj_clear_flag(halo, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* ink = lv_image_create(cloud);
    const lv_image_dsc_t* ink_src = small ? (cached ? WereadIconCloudCheckSmall() : WereadIconCloudDownSmall())
                                         : (cached ? WereadIconCloudCheckLarge() : WereadIconCloudDownLarge());
    lv_image_set_src(ink, ink_src);
    lv_obj_set_style_image_recolor(ink, UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(ink, LV_OPA_COVER, 0);
    lv_obj_set_pos(ink, 0, 0);
    lv_obj_clear_flag(ink, LV_OBJ_FLAG_CLICKABLE);
    if (halo_out != nullptr) {
        *halo_out = halo;
    }
    if (ink_out != nullptr) {
        *ink_out = ink;
    }
    return cloud;
}

void SetCloudArt(lv_obj_t* halo, lv_obj_t* ink, bool small, bool cached) {
    if (halo == nullptr || !lv_obj_is_valid(halo) || ink == nullptr || !lv_obj_is_valid(ink)) {
        return;
    }
    const lv_image_dsc_t* halo_src = small ? WereadIconCloudHaloSmall() : WereadIconCloudHaloLarge();
    if (lv_image_get_src(halo) != halo_src) {
        lv_image_set_src(halo, halo_src);
    }
    const lv_image_dsc_t* ink_src = small ? (cached ? WereadIconCloudCheckSmall() : WereadIconCloudDownSmall())
                                          : (cached ? WereadIconCloudCheckLarge() : WereadIconCloudDownLarge());
    if (lv_image_get_src(ink) != ink_src) {
        lv_image_set_src(ink, ink_src);
    }
}

void DrawWereadRing(lv_event_t* e) {
    lv_obj_t* obj = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (lv_event_get_code(e) != LV_EVENT_DRAW_MAIN) {
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    const lv_coord_t w = lv_area_get_width(&area);
    const lv_coord_t h = lv_area_get_height(&area);
    const lv_coord_t size = std::min(w, h);
    const lv_coord_t thickness = 3;
    int pct = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(obj)));
    pct = std::clamp(pct, 0, 100);
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = area.x1 + w / 2;
    d.center.y = area.y1 + h / 2;
    d.radius = static_cast<uint16_t>(std::max<lv_coord_t>(thickness, size / 2 - thickness / 2 - 1));
    d.width = thickness;
    d.color = UiColorForeground();
    d.opa = LV_OPA_20;
    d.start_angle = 0;
    d.end_angle = 360;
    lv_draw_arc(layer, &d);
    if (pct > 0) {
        d.opa = LV_OPA_COVER;
        d.rounded = 1;
        d.start_angle = 270;
        d.end_angle = 270 + pct * 360 / 100;
        lv_draw_arc(layer, &d);
    }
}

lv_obj_t* CreateRing(lv_obj_t* parent, lv_coord_t size = 30) {
    lv_obj_t* ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, size, size);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(ring, reinterpret_cast<void*>(static_cast<intptr_t>(0)));
    lv_obj_add_event_cb(ring, DrawWereadRing, LV_EVENT_DRAW_MAIN, nullptr);
    return ring;
}

void SetRingProgress(lv_obj_t* ring, int pct) {
    if (ring == nullptr || !lv_obj_is_valid(ring)) {
        return;
    }
    const int value = std::clamp(pct, 0, 100);
    if (static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(ring))) == value) {
        return;
    }
    lv_obj_set_user_data(ring, reinterpret_cast<void*>(static_cast<intptr_t>(value)));
    lv_obj_invalidate(ring);
}

void SetObjHidden(lv_obj_t* obj, bool hidden);

lv_obj_t* MakeDot(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t size) {
    lv_obj_t* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, size, size);
    lv_obj_set_pos(dot, x, y);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    return dot;
}

void StyleStatusCircle(lv_obj_t* circle, lv_coord_t size) {
    lv_obj_remove_style_all(circle);
    lv_obj_set_size(circle, size, size);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(circle, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(circle, 2, 0);
    lv_obj_set_style_border_color(circle, UiColorForeground(), 0);
    lv_obj_set_style_pad_all(circle, 0, 0);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_CLICKABLE);
}

// 圆形状态图标内部：三点（准备中）/ 双竖线（已暂停），与圆内进度环互斥显示
void BuildCircleContents(BookUiState::Shelf::WereadStatusIcon& icon, lv_coord_t size) {
    const lv_coord_t dot = 4;
    const lv_coord_t gap = size >= 34 ? 3 : 2;
    const lv_coord_t total = dot * 3 + gap * 2;
    const lv_coord_t x0 = (size - total) / 2;
    icon.dots = lv_obj_create(icon.circle);
    lv_obj_remove_style_all(icon.dots);
    lv_obj_set_size(icon.dots, size, size);
    lv_obj_set_pos(icon.dots, 0, 0);
    lv_obj_set_style_bg_opa(icon.dots, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(icon.dots, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(icon.dots, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 3; ++i) {
        MakeDot(icon.dots, x0 + i * (dot + gap), (size - dot) / 2, dot);
    }

    icon.bars = lv_obj_create(icon.circle);
    lv_obj_remove_style_all(icon.bars);
    lv_obj_set_size(icon.bars, size, size);
    lv_obj_set_pos(icon.bars, 0, 0);
    lv_obj_set_style_bg_opa(icon.bars, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(icon.bars, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(icon.bars, LV_OBJ_FLAG_CLICKABLE);
    const lv_coord_t bar_w = 4;
    const lv_coord_t bar_h = size >= 34 ? 12 : 11;
    const lv_coord_t bar_gap = size >= 34 ? 3 : 2;
    const lv_coord_t bx = (size - (bar_w * 2 + bar_gap)) / 2;
    const lv_coord_t by = (size - bar_h) / 2;
    for (int i = 0; i < 2; ++i) {
        lv_obj_t* bar = lv_obj_create(icon.bars);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, bar_w, bar_h);
        lv_obj_set_pos(bar, bx + i * (bar_w + bar_gap), by);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    }

    icon.ring = CreateRing(icon.circle, size >= 34 ? 26 : 22);
    lv_obj_center(icon.ring);
    SetObjHidden(icon.ring, true);
    SetObjHidden(icon.dots, true);
    SetObjHidden(icon.bars, true);
}

// ------------------------------------------------------------- 书城（UI）
extern lv_obj_t* s_store_entry_btn;
extern lv_obj_t* s_store_entry_line;
extern std::string s_store_tabs_key;
void OpenStorePage();
void RenderStoreList();
void RenderStoreChrome();
void ShowStoreDetail(int index);
void CloseStoreDetail();
void ApplyStoreCovers();
lv_obj_t* CreateStorePageBase(lv_obj_t* parent);
void UpdateStoreScrollProgress();
void CloseStoreVoiceOverlay();
void CloseStoreSearchPage();
void CloseStorePhoneSheet();
void CloseStoreMoreSheet();
void OpenStoreMoreSheet();
void OpenStorePhoneSheet();
void RenderStoreHot();
void UpdateStorePhoneQr();
void UpdateStoreVoiceOverlay();

// ------------------------------------------------------ 详情 Sheet 排版

lv_obj_t* MakeSheetInfo(lv_obj_t* panel) {
    lv_obj_t* info = lv_obj_create(panel);
    lv_obj_remove_style_all(info);
    lv_obj_set_size(info, 432, LV_SIZE_CONTENT);
    lv_obj_set_pos(info, 208, 48);
    lv_obj_set_style_bg_opa(info, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(info, 0, 0);
    lv_obj_set_style_pad_row(info, 0, 0);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(info, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(info, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(info, LV_OBJ_FLAG_CLICKABLE);
    return info;
}

lv_obj_t* MakeSheetTitle(lv_obj_t* info, const char* text) {
    lv_obj_t* title = MakeLabel(info, text, UiFontRole::Body, UiColorForeground());
    lv_obj_set_size(title, 432, LV_SIZE_CONTENT);
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(title, 4, 0);
    return title;
}

lv_obj_t* MakeSheetAuthor(lv_obj_t* info, const char* text) {
    lv_obj_t* author = MakeLabel(info, text, UiFontRole::Caption, UiColorForeground());
    lv_obj_set_size(author, 432, UiFont(UiFontRole::Caption)->line_height);
    lv_obj_set_style_margin_top(author, 8, 0);
    lv_label_set_long_mode(author, LV_LABEL_LONG_DOT);
    return author;
}

lv_obj_t* MakeSheetStatusRow(lv_obj_t* info) {
    lv_obj_t* row = lv_obj_create(info);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 432, 30);
    lv_obj_set_style_margin_top(row, 10, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    CreateCloudArt(row, true, false, nullptr, nullptr);
    MakeLabel(row, "尚未缓存", UiFontRole::Caption, UiColorForeground());
    return row;
}

void ShowBookSheet(int index, bool confirm_delete) {
    auto& shelf = Book_State().shelf;
    lv_obj_t* screen = shelf.list_scr != nullptr ? shelf.list_scr : lv_screen_active();
    if (screen == nullptr) {
        return;
    }
    WereadBook book;
    if (!GetBookByIndex(index, &book)) {
        return;
    }
    const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
    const bool paused = ts.book_id == book.book_id && ts.state == WereadTransferState::kPaused;
    const bool active_transfer = ts.book_id == book.book_id &&
                                 (ts.state == WereadTransferState::kPreparing ||
                                  ts.state == WereadTransferState::kDownloading);
    const bool transferring = !confirm_delete && (active_transfer || paused);
    CloseOverlays();
    lv_obj_t* overlay = lv_obj_create(screen);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_style_bg_color(overlay, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(overlay, OnSheetScrimClicked, LV_EVENT_CLICKED, overlay);
    shelf.weread_sheet = overlay;

    lv_obj_t* panel = lv_obj_create(screen);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, LV_HOR_RES, confirm_delete ? 430 : (transferring ? 496 : 470));
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(panel, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_radius(panel, 28, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    // 用同一个 overlay 记录，关闭时一起删除
    lv_obj_add_event_cb(
        overlay,
        [](lv_event_t* ev) {
            auto* child = static_cast<lv_obj_t*>(lv_event_get_user_data(ev));
            if (child != nullptr && lv_obj_is_valid(child)) {
                lv_obj_delete(child);
            }
        },
        LV_EVENT_DELETE, panel);

    // 拖拽条
    lv_obj_t* handle = lv_obj_create(panel);
    lv_obj_remove_style_all(handle);
    lv_obj_set_size(handle, 52, 6);
    lv_obj_align(handle, LV_ALIGN_TOP_MID, 0, 16);
    lv_obj_set_style_radius(handle, 3, 0);
    lv_obj_set_style_bg_color(handle, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(handle, LV_OPA_40, 0);
    lv_obj_clear_flag(handle, LV_OBJ_FLAG_CLICKABLE);

    if (confirm_delete) {
        lv_obj_t* title = MakeLabel(panel, "删除本地缓存？", UiFontRole::Body, UiColorForeground());
        lv_obj_set_size(title, 600, 38);
        lv_obj_set_pos(title, 40, 56);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        char line[256];
        std::snprintf(line, sizeof(line), "《%s》\n仅删除 SD 卡副本；微信读书书架、NAS 缓存与阅读进度保留",
                      book.title.empty() ? "未知书名" : book.title.c_str());
        lv_obj_t* sub = MakeLabel(panel, line, UiFontRole::Caption, UiColorForeground());
        lv_obj_set_size(sub, 560, 90);
        lv_obj_set_pos(sub, 60, 114);
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
        MakeButton(panel, "删除本地缓存", true, 40, 236, 600, 78, OnSheetSecondaryClicked,
                   reinterpret_cast<void*>(static_cast<intptr_t>(index)));
        MakeButton(panel, "取消", false, 40, 330, 600, 70, OnSheetSecondaryClicked,
                   reinterpret_cast<void*>(static_cast<intptr_t>(-1)));
        return;
    }

    AddSheetCover(panel, book, 40, 46, 144, 200);

    if (transferring) {
        lv_obj_t* info = MakeSheetInfo(panel);
        MakeSheetTitle(info, book.title.c_str());
        MakeSheetAuthor(info, book.author.empty() ? "微信读书" : book.author.c_str());
        lv_obj_t* state = MakeLabel(info, "", UiFontRole::CaptionEmphasis, UiColorForeground());
        lv_obj_set_size(state, 432, LV_SIZE_CONTENT);
        lv_obj_set_style_margin_top(state, 14, 0);
        lv_obj_set_style_text_line_space(state, 2, 0);
        lv_label_set_long_mode(state, LV_LABEL_LONG_WRAP);
        char text[128];
        if (paused) {
            std::snprintf(text, sizeof(text), "已暂停 %d%%", std::clamp(ts.progress, 0, 100));
        } else if (ts.state == WereadTransferState::kDownloading) {
            std::snprintf(text, sizeof(text), "下载到本机 %d%%", ts.progress);
        } else if (ts.progress > 0) {
            std::snprintf(text, sizeof(text), "NAS 正在准备 %d%%", ts.progress);
        } else {
            std::snprintf(text, sizeof(text), "NAS 正在准备电子书…");
        }
        lv_label_set_text(state, text);
        lv_obj_t* hint = MakeLabel(info, paused ? "进度已保存，可随时继续" : "可随时暂停，进度会保留",
                                   UiFontRole::Caption, UiColorForeground());
        lv_obj_set_size(hint, 432, UiFont(UiFontRole::Caption)->line_height);
        lv_obj_set_style_margin_top(hint, 8, 0);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);

        constexpr lv_coord_t kTrackW = 600;
        constexpr lv_coord_t kTrackH = 16;
        lv_obj_t* track = lv_obj_create(panel);
        lv_obj_remove_style_all(track);
        lv_obj_set_size(track, kTrackW, kTrackH);
        lv_obj_set_pos(track, 40, 270);
        lv_obj_set_style_border_width(track, 2, 0);
        lv_obj_set_style_border_color(track, UiColorForeground(), 0);
        lv_obj_set_style_radius(track, 8, 0);
        lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_all(track, 0, 0);
        lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* fill = lv_obj_create(track);
        lv_obj_remove_style_all(fill);
        const int inner_w = kTrackW - 4;
        const int fill_w = std::clamp(inner_w * std::clamp(ts.progress, 0, 100) / 100, 0, inner_w);
        lv_obj_set_size(fill, fill_w, 12);
        lv_obj_set_pos(fill, 2, 2);
        lv_obj_set_style_radius(fill, 6, 0);
        lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
        shelf.weread_sheet_progress_track = track;
        shelf.weread_sheet_progress_fill = fill;
        shelf.weread_sheet_state_label = state;
        shelf.weread_sheet_book_id = book.book_id;

        if (paused) {
            MakeButton(panel, "继续下载", true, 40, 312, 600, 72, OnSheetResumeClicked,
                       reinterpret_cast<void*>(static_cast<intptr_t>(index)));
            MakeButton(panel, "关闭", false, 40, 396, 600, 64, OnSheetSecondaryClicked,
                       reinterpret_cast<void*>(static_cast<intptr_t>(-1)));
        } else {
            MakeButton(panel, "暂停下载", true, 40, 312, 600, 72, OnSheetPauseClicked, nullptr);
            MakeButton(panel, "后台继续", false, 40, 396, 600, 64, OnSheetContinueClicked, nullptr);
        }
        return;
    }

    shelf.weread_sheet_book_id = book.book_id;
    lv_obj_t* info = MakeSheetInfo(panel);
    MakeSheetTitle(info, book.title.c_str());
    MakeSheetAuthor(info, book.author.empty() ? "微信读书" : book.author.c_str());
    MakeSheetStatusRow(info);
    lv_obj_t* hint = MakeLabel(info, "通过 NAS 获取 EPUB", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_size(hint, 432, UiFont(UiFontRole::Caption)->line_height);
    lv_obj_set_style_margin_top(hint, 14, 0);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
    MakeButton(panel, "下载到本机", true, 40, 288, 600, 76, OnSheetPrimaryClicked,
               reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    MakeButton(panel, "取消", false, 40, 380, 600, 64, OnSheetSecondaryClicked,
               reinterpret_cast<void*>(static_cast<intptr_t>(-1)));
}

void OnSheetPrimaryClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    WereadBook book;
    if (!GetBookByIndex(index, &book)) {
        return;
    }
    const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
    if (ts.state == WereadTransferState::kPreparing || ts.state == WereadTransferState::kDownloading) {
        ScreenShowToast("已有下载任务进行中，请稍候");
        return;
    }
    if (book.local) {
        return;
    }
    if (!WereadStartDownloadAsync(book.book_id)) {
        ScreenShowToast("无法开始下载，请稍后重试");
        return;
    }
    ShowBookSheet(index, false);  // 切到进度面板
}

void OnSheetContinueClicked(lv_event_t*) {
    CloseOverlays();
}

void OnSheetPauseClicked(lv_event_t*) {
    if (!WereadPauseDownload()) {
        ScreenShowToast("当前没有进行中的下载");
        return;
    }
    ScreenShowToast("正在暂停…");
}

void OnSheetResumeClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    WereadBook book;
    if (!GetBookByIndex(index, &book)) {
        return;
    }
    if (!WereadStartDownloadAsync(book.book_id)) {
        ScreenShowToast("无法继续下载，请稍后重试");
        return;
    }
    ShowBookSheet(index, false);
}

void OnSheetSecondaryClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    WereadBook book;
    if (index >= 0 && GetBookByIndex(index, &book)) {
        CloseOverlays();
        if (book.local && WereadDeleteLocal(book.book_id)) {
            ScreenShowToast("已删除本地缓存");
            RebuildBookLibrary();
        } else {
            ScreenShowToast("删除失败");
        }
        return;
    }
    CloseOverlays();
}

// -------------------------------------------------------------- 扫码登录页

void OnLoginBackClicked(lv_event_t*) {
    CloseOverlays();
}

void OnLoginRefreshClicked(lv_event_t*) {
    s_login_painted_url.clear();
    if (s_login_painted_qr != nullptr && lv_obj_is_valid(s_login_painted_qr)) {
        lv_qrcode_update(s_login_painted_qr, " ", 1);
    }
    WereadLoginStartAsync();
}

void UpdateLoginOverlay() {
    if (s_login_overlay == nullptr || !lv_obj_is_valid(s_login_overlay)) {
        return;
    }
    const WereadLoginSnapshot ls = WereadLoginSnapshotGet();
    if (!ls.qr_url.empty() && ls.qr_url != s_login_painted_url && s_login_qr != nullptr && lv_obj_is_valid(s_login_qr)) {
        if (UiPaintQrCode(s_login_qr, ls.qr_url.c_str())) {
            s_login_painted_url = ls.qr_url;
        }
    }
    if (s_login_status != nullptr && lv_obj_is_valid(s_login_status)) {
        const char* text = ls.message.c_str();
        if (ls.state == WereadLoginState::kWaiting) {
            text = "等待扫码…";
        } else if (ls.state == WereadLoginState::kStarting) {
            text = "正在获取二维码…";
        } else if (ls.state == WereadLoginState::kIdle) {
            text = "正在取消…";
        }
        lv_label_set_text(s_login_status, text[0] != '\0' ? text : "正在登录…");
    }
    if (s_login_count != nullptr && lv_obj_is_valid(s_login_count)) {
        if (ls.remaining_s > 0) {
            char text[64];
            std::snprintf(text, sizeof(text), "二维码 %02d:%02d 后失效", ls.remaining_s / 60, ls.remaining_s % 60);
            lv_label_set_text(s_login_count, text);
        } else {
            lv_label_set_text(s_login_count, "");
        }
    }
    if (ls.state == WereadLoginState::kConfirmed) {
        CloseOverlays();
        ScreenShowToast("登录成功");
        WereadRefreshShelfAsync(true);
        RebuildBookLibrary();
    }
}

void OnLoginOverlayDeleted(lv_event_t* e) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (obj == s_login_overlay) {
        WereadLoginCancel();
        s_login_overlay = nullptr;
        s_login_qr = nullptr;
        s_login_status = nullptr;
        s_login_count = nullptr;
        s_login_painted_qr = nullptr;
        s_login_painted_url.clear();
    }
}

void ShowLoginOverlay() {
    auto& shelf = Book_State().shelf;
    if (shelf.list_scr == nullptr || !lv_obj_is_valid(shelf.list_scr)) {
        return;
    }
    CloseOverlays();
    lv_obj_t* overlay = CreateStorePageBase(shelf.list_scr);
    lv_obj_add_event_cb(overlay, OnLoginOverlayDeleted, LV_EVENT_DELETE, nullptr);
    shelf.weread_overlay = overlay;
    s_login_overlay = overlay;

    lv_obj_t* back = ScreenCreateBackButton(overlay, OnLoginBackClicked);
    lv_obj_set_pos(back, 24, 70);
    lv_obj_set_size(back, 44, 44);
    lv_obj_t* title = MakeLabel(overlay, "微信读书登录", UiFontRole::Body, UiColorForeground());
    lv_obj_set_pos(title, 76, 74);

    lv_obj_t* card = lv_obj_create(overlay);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 420, 470);
    lv_obj_set_pos(card, 130, 150);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* qr = UiCreateQrCode(card, 280);
    s_login_qr = qr;
    s_login_painted_qr = qr;
    lv_obj_t* qr_frame = lv_obj_get_parent(qr);
    lv_obj_align(qr_frame, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_t* cap = MakeLabel(card, "打开微信「扫一扫」", UiFontRole::CaptionEmphasis, UiColorForeground());
    lv_obj_set_width(cap, 380);
    lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 372);
    lv_obj_t* cap2 = MakeLabel(card, "扫描后请在手机上确认登录", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_width(cap2, 380);
    lv_obj_set_style_text_align(cap2, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(cap2, LV_ALIGN_TOP_MID, 0, 408);

    s_login_status = MakeLabel(overlay, "正在获取二维码…", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_width(s_login_status, 620);
    lv_obj_set_style_text_align(s_login_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_login_status, 30, 662);

    s_login_count = MakeLabel(overlay, "", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_width(s_login_count, 620);
    lv_obj_set_style_text_align(s_login_count, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_login_count, 30, 706);

    lv_obj_t* refresh = MakeButton(overlay, "刷新二维码", false, 220, 764, 240, 64, OnLoginRefreshClicked);
    (void)refresh;

    lv_obj_t* foot = MakeLabel(overlay, "登录状态由 NAS 保持\n设备不保存 Cookie 与账号信息", UiFontRole::Caption,
                               UiColorForeground());
    lv_obj_set_width(foot, 620);
    lv_obj_set_style_text_align(foot, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(foot, 30, 1030);

    WereadLoginStartAsync();
}

// ------------------------------------------------------ 空态/错误/加载视图

void OnRetrySyncClicked(lv_event_t*) {
    WereadRefreshShelfAsync(true);
    RebuildBookLibrary();
}

void OnSyncFromEmptyClicked(lv_event_t*) {
    WereadRefreshShelfAsync(true);
    RebuildBookLibrary();
}

void ShowEmptyState(lv_obj_t* body, const char* title, const char* subtitle, const char* button_text,
                    lv_event_cb_t cb) {
    lv_obj_clean(body);
    Book_DisableScroll(body);
    lv_obj_t* wrap = lv_obj_create(body);
    lv_obj_remove_style_all(wrap);
    lv_obj_set_size(wrap, kQuietShelfW, kQuietShelfContentH);
    lv_obj_set_pos(wrap, 0, 0);
    lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(wrap, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(wrap, 18, 0);
    lv_obj_clear_flag(wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(wrap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* title_lbl = MakeLabel(wrap, title, UiFontRole::Emphasis, UiColorForeground());
    lv_obj_set_style_text_align(title_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(title_lbl, 560);
    lv_obj_t* sub = MakeLabel(wrap, subtitle, UiFontRole::Caption, UiColorForeground());
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(sub, 560);
    if (button_text != nullptr && cb != nullptr) {
        lv_obj_t* btn_holder = lv_obj_create(wrap);
        lv_obj_remove_style_all(btn_holder);
        lv_obj_set_size(btn_holder, 320, 80);
        lv_obj_clear_flag(btn_holder, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(btn_holder, LV_OBJ_FLAG_CLICKABLE);
        MakeButton(btn_holder, button_text, true, 30, 4, 260, 72, cb);
    }
    WereadUiResetScrollPages();
}

void OnLoginButtonClicked(lv_event_t*) {
    ShowLoginOverlay();
}

// ------------------------------------------------------------ 状态图标与卡片

std::string TransferText(const WereadTransferSnapshot& ts) {
    char buf[32];
    if (ts.state == WereadTransferState::kPreparing) {
        if (ts.progress > 0) {
            std::snprintf(buf, sizeof(buf), "准备 %d%%", ts.progress);
            return buf;
        }
        return "准备中";
    }
    if (ts.state == WereadTransferState::kDownloading) {
        std::snprintf(buf, sizeof(buf), "下载 %d%%", ts.progress);
        return buf;
    }
    return {};
}

bool IsTransferActive(const std::string& book_id, const WereadTransferSnapshot& ts) {
    return ts.book_id == book_id &&
           (ts.state == WereadTransferState::kPreparing || ts.state == WereadTransferState::kDownloading);
}

void SetObjHidden(lv_obj_t* obj, bool hidden) {
    if (obj == nullptr || !lv_obj_is_valid(obj)) {
        return;
    }
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
        lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, hidden);
    }
}

void SetLabelTextIfChanged(lv_obj_t* label, const char* text) {
    if (label == nullptr || !lv_obj_is_valid(label) || text == nullptr) {
        return;
    }
    const char* old = lv_label_get_text(label);
    if (old == nullptr || std::strcmp(old, text) != 0) {
        lv_label_set_text(label, text);
    }
}

bool IsTransferPaused(const std::string& book_id, const WereadTransferSnapshot& ts) {
    return ts.book_id == book_id && ts.state == WereadTransferState::kPaused;
}

void UpdateStatusIcon(BookUiState::Shelf::WereadStatusIcon& icon, const WereadTransferSnapshot& ts) {
    if (icon.cloud == nullptr || !lv_obj_is_valid(icon.cloud)) {
        return;
    }
    const bool active = !icon.local && IsTransferActive(icon.book_id, ts);
    const bool paused = !icon.local && IsTransferPaused(icon.book_id, ts);
    const bool busy = active || paused;
    const bool preparing = active && ts.state == WereadTransferState::kPreparing;
    const bool downloading = active && ts.state == WereadTransferState::kDownloading;

    if (icon.grid) {
        SetObjHidden(icon.cloud, busy);
        SetObjHidden(icon.circle, !busy);
        SetObjHidden(icon.track, !busy);
        if (!busy) {
            return;
        }
        SetObjHidden(icon.dots, !preparing);
        SetObjHidden(icon.bars, !paused);
        SetObjHidden(icon.ring, !downloading);
        if (downloading) {
            SetRingProgress(icon.ring, ts.progress);
        }
        if (icon.track_fill != nullptr && lv_obj_is_valid(icon.track_fill)) {
            constexpr int kInner = 156;
            int fill_w = kInner * std::clamp(ts.progress, 0, 100) / 100;
            lv_opa_t opa = LV_OPA_COVER;
            if (preparing) {
                fill_w = kInner * 34 / 100;
                opa = LV_OPA_50;
            }
            if (lv_obj_get_style_width(icon.track_fill, LV_PART_MAIN) != fill_w) {
                lv_obj_set_width(icon.track_fill, fill_w);
            }
            if (lv_obj_get_style_bg_opa(icon.track_fill, LV_PART_MAIN) != opa) {
                lv_obj_set_style_bg_opa(icon.track_fill, opa, 0);
            }
        }
        return;
    }

    SetObjHidden(icon.cloud, busy);
    SetObjHidden(icon.circle, !busy);
    SetObjHidden(icon.pct, !busy);
    if (!busy) {
        SetCloudArt(icon.halo, icon.ink, false, icon.local);
        return;
    }
    if (paused) {
        SetObjHidden(icon.dots, true);
        SetObjHidden(icon.bars, false);
        SetObjHidden(icon.ring, true);
        SetLabelTextIfChanged(icon.pct, "已暂停");
        return;
    }
    if (preparing) {
        SetObjHidden(icon.dots, false);
        SetObjHidden(icon.bars, true);
        SetObjHidden(icon.ring, true);
        SetLabelTextIfChanged(icon.pct, "准备中");
        return;
    }
    SetObjHidden(icon.dots, true);
    SetObjHidden(icon.bars, true);
    SetObjHidden(icon.ring, false);
    SetRingProgress(icon.ring, ts.progress);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d%%", std::clamp(ts.progress, 0, 100));
    SetLabelTextIfChanged(icon.pct, buf);
}

void UpdateWereadStatusIcons(const WereadTransferSnapshot& ts) {
    auto& shelf = Book_State().shelf;
    for (auto& icon : shelf.weread_status_icons) {
        UpdateStatusIcon(icon, ts);
    }
}

void CreateGridStatusIcon(lv_obj_t* cell, const WereadBook& book, const WereadTransferSnapshot& ts) {
    auto& shelf = Book_State().shelf;
    BookUiState::Shelf::WereadStatusIcon icon;
    icon.book_id = book.book_id;
    icon.local = book.local;
    icon.grid = true;
    icon.cloud = CreateCloudArt(cell, false, book.local, &icon.halo, &icon.ink);
    lv_obj_set_pos(icon.cloud, 144, 4);
    icon.wrap = icon.cloud;

    // 圆形状态图标（准备中三点 / 下载中进度环 / 已暂停双竖线）
    icon.circle = lv_obj_create(cell);
    StyleStatusCircle(icon.circle, 34);
    lv_obj_set_pos(icon.circle, 144, 4);
    BuildCircleContents(icon, 34);

    // 封面底边细进度线：白底 + 顶部 2px 黑线 + 6px 黑色填充
    lv_obj_t* track = lv_obj_create(cell);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, 164, 12);
    lv_obj_set_pos(track, 14, 226);
    lv_obj_set_style_radius(track, 6, 0);
    lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(track, true, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* line = lv_obj_create(track);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, 164, 2);
    lv_obj_set_pos(line, 0, 0);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* fill = lv_obj_create(track);
    lv_obj_remove_style_all(fill);
    lv_obj_set_size(fill, 0, 6);
    lv_obj_set_pos(fill, 4, 4);
    lv_obj_set_style_radius(fill, 3, 0);
    lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    icon.track = track;
    icon.track_fill = fill;
    lv_obj_add_flag(track, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(icon.circle, LV_OBJ_FLAG_HIDDEN);

    shelf.weread_status_icons.push_back(icon);
    UpdateStatusIcon(shelf.weread_status_icons.back(), ts);
}

void CreateListStatusIcon(lv_obj_t* row, const WereadBook& book, const WereadTransferSnapshot& ts) {
    auto& shelf = Book_State().shelf;
    BookUiState::Shelf::WereadStatusIcon icon;
    icon.book_id = book.book_id;
    icon.local = book.local;
    icon.grid = false;

    lv_obj_t* wrap = lv_obj_create(row);
    lv_obj_remove_style_all(wrap);
    lv_obj_set_size(wrap, 116, kQuietShelfListPitch);
    lv_obj_set_pos(wrap, 500, 0);
    lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(wrap, 0, 0);
    lv_obj_set_style_pad_column(wrap, 6, 0);
    lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wrap, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(wrap, LV_OBJ_FLAG_CLICKABLE);
    icon.wrap = wrap;

    icon.circle = lv_obj_create(wrap);
    StyleStatusCircle(icon.circle, 30);
    BuildCircleContents(icon, 30);
    lv_obj_add_flag(icon.circle, LV_OBJ_FLAG_HIDDEN);

    icon.pct = MakeLabel(wrap, "", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_size(icon.pct, LV_SIZE_CONTENT, UiFont(UiFontRole::Caption)->line_height);
    lv_obj_clear_flag(icon.pct, LV_OBJ_FLAG_CLICKABLE);

    icon.cloud = CreateCloudArt(wrap, false, book.local, &icon.halo, &icon.ink);

    shelf.weread_status_icons.push_back(icon);
    UpdateStatusIcon(shelf.weread_status_icons.back(), ts);
}

void OnWereadCellClicked(lv_event_t* e) {
    auto& shelf = Book_State().shelf;
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    WereadBook book;
    if (!GetBookByIndex(index, &book)) {
        return;
    }
    if (!book.local) {
        const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
        if (ts.book_id == book.book_id &&
            (ts.state == WereadTransferState::kPreparing || ts.state == WereadTransferState::kDownloading)) {
            char text[64];
            std::snprintf(text, sizeof(text), "正在下载：%s", TransferText(ts).c_str());
            ScreenShowToast(text);
            return;
        }
        ShowBookSheet(index, false);
        return;
    }
    if (shelf.directory_loading || index < 0 || index >= static_cast<int>(shelf.books.size())) {
        return;
    }
    shelf.back_root = BookUiState::NavRoot::kShelf;
    if (lv_async_call(OpenShelfBookAsync, reinterpret_cast<void*>(static_cast<intptr_t>(index))) != LV_RESULT_OK) {
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}

void OnWereadCellLongPressed(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    WereadBook book;
    if (!GetBookByIndex(index, &book)) {
        return;
    }
    if (book.local) {
        ShowBookSheet(index, true);
    } else {
        ShowBookSheet(index, false);
    }
}

void EnqueueCoverForCell(const BookInfo& info, lv_obj_t* host, lv_coord_t content_w, lv_coord_t content_h) {
    auto& shelf = Book_State().shelf;
    shelf.shelf_covers.push_back(std::make_unique<RasterImage>());
    EnqueueListCoverFill(info, content_w, content_h, host, shelf.shelf_covers.back().get());
}

lv_obj_t* CreateCoverFrame(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                           const char* placeholder, lv_coord_t radius, lv_coord_t pad) {
    lv_obj_t* host = lv_obj_create(parent);
    lv_obj_remove_style_all(host);
    lv_obj_set_size(host, w, h);
    lv_obj_set_pos(host, x, y);
    lv_obj_set_style_pad_all(host, pad, 0);
    lv_obj_set_style_radius(host, radius, 0);
    lv_obj_set_style_border_width(host, 2, 0);
    lv_obj_set_style_border_color(host, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(host, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(host, LV_OPA_COVER, 0);
    lv_obj_clear_flag(host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* ph = MakeLabel(host, placeholder, UiFontRole::Caption, UiColorForeground());
    lv_obj_set_width(ph, w - pad * 2 - 4);
    lv_obj_set_style_text_align(ph, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ph, LV_LABEL_LONG_DOT);
    lv_obj_center(ph);
    return host;
}

// 书名排版式占位封面：取书名主干最多 4 字、两字一行（如「消失\n父亲」），封面加载后由图片替换
std::string CoverPlaceholderText(const std::string& title) {
    static const char* kStops[] = {"（", "(", "【", "[", "：", ":", "·"};
    size_t cut = title.size();
    for (const char* stop : kStops) {
        const size_t pos = title.find(stop);
        if (pos != std::string::npos && pos < cut) {
            cut = pos;
        }
    }
    std::string head = title.substr(0, cut);
    while (!head.empty() && (head.front() == ' ' || head.front() == '\t')) {
        head.erase(head.begin());
    }
    while (!head.empty() && (head.back() == ' ' || head.back() == '\t')) {
        head.pop_back();
    }
    std::vector<std::string> chars;
    for (size_t i = 0; i < head.size() && chars.size() < 4;) {
        const unsigned char lead = static_cast<unsigned char>(head[i]);
        size_t len = 1;
        if ((lead & 0xE0) == 0xC0) {
            len = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            len = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            len = 4;
        }
        if (i + len > head.size()) {
            break;
        }
        chars.push_back(head.substr(i, len));
        i += len;
    }
    if (chars.empty()) {
        return "微信读书";
    }
    std::string out;
    for (size_t i = 0; i < chars.size(); ++i) {
        if (i == 2) {
            out.push_back('\n');
        }
        out += chars[i];
    }
    return out;
}

lv_obj_t* CreateStoreCoverFrame(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                                const std::string& title, lv_coord_t radius, lv_coord_t pad) {
    const std::string text = CoverPlaceholderText(title);
    lv_obj_t* host = CreateCoverFrame(parent, x, y, w, h, text.c_str(), radius, pad);
    lv_obj_t* label = lv_obj_get_child_by_type(host, 0, &lv_label_class);
    if (label != nullptr) {
        const UiFontRole role = w >= 140 ? UiFontRole::LargeEmphasis
                                         : (w >= 72 ? UiFontRole::Emphasis : UiFontRole::CaptionEmphasis);
        lv_obj_set_style_text_font(label, UiFont(role), 0);
        lv_obj_set_style_text_line_space(label, 2, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, w - pad * 2 - 4);
        lv_obj_center(label);
    }
    return host;
}

void CreateWereadGridCell(lv_obj_t* content, const WereadBook& book, const BookInfo& info, int index, int row, int col,
                          const WereadTransferSnapshot& ts) {
    lv_obj_t* cell = lv_obj_create(content);
    lv_obj_remove_style_all(cell);
    // 用行距作单元格高度（292），避免 Caption 行高被 282 裁掉下半截
    lv_obj_set_size(cell, kQuietShelfCellW, kQuietShelfPitchY);
    lv_obj_set_pos(cell, col * kQuietShelfPitchX, row * kQuietShelfPitchY);
    lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(cell);
    lv_obj_add_event_cb(cell, OnWereadCellClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_add_event_cb(cell, OnWereadCellLongPressed, LV_EVENT_LONG_PRESSED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));

    lv_obj_t* host = book.local
                         ? CreateCoverFrame(cell, (kQuietShelfCellW - kQuietShelfCoverW) / 2, 0, kQuietShelfCoverW,
                                            kQuietShelfCoverH, "EPUB", 14, 4)
                         : CreateStoreCoverFrame(cell, (kQuietShelfCellW - kQuietShelfCoverW) / 2, 0,
                                                 kQuietShelfCoverW, kQuietShelfCoverH, book.title, 14, 4);
    BookInfo cover_info = info;
    if (!book.local) {
        const std::string cached = WereadCoverPath(book.book_id);
        if (!cached.empty() && access(cached.c_str(), R_OK) == 0) {
            cover_info.path = cached;
        }
    }
    if (!cover_info.path.empty()) {
        EnqueueCoverForCell(cover_info, host, kQuietShelfCoverW - 12, kQuietShelfCoverH - 12);
    }
    CreateGridStatusIcon(cell, book, ts);

    lv_obj_t* title = MakeLabel(cell, book.title.c_str(), UiFontRole::Caption, UiColorForeground());
    lv_obj_set_size(title, kQuietShelfCellW, UiFont(UiFontRole::Caption)->line_height);
    lv_obj_set_pos(title, 0, kQuietShelfCoverH + 6);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
}

void CreateWereadListRow(lv_obj_t* content, const WereadBook& book, const BookInfo& info, int index,
                         const WereadTransferSnapshot& ts) {
    lv_obj_t* row = lv_obj_create(content);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, kQuietShelfW, kQuietShelfListPitch);
    lv_obj_set_pos(row, 0, index * kQuietShelfListPitch);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, OnWereadCellClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_add_event_cb(row, OnWereadCellLongPressed, LV_EVENT_LONG_PRESSED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));

    lv_obj_t* host = book.local
                         ? CreateCoverFrame(row, 2, 14, 58, 80, "EPUB", 8, 2)
                         : CreateStoreCoverFrame(row, 2, 14, 58, 80, book.title, 8, 2);
    BookInfo cover_info = info;
    if (!book.local) {
        const std::string cached = WereadCoverPath(book.book_id);
        if (!cached.empty() && access(cached.c_str(), R_OK) == 0) {
            cover_info.path = cached;
        }
    }
    if (!cover_info.path.empty()) {
        EnqueueCoverForCell(cover_info, host, 58 - 8, 80 - 8);
    }
    lv_obj_t* title = MakeLabel(row, book.title.c_str(), UiFontRole::Body, UiColorForeground());
    lv_obj_set_pos(title, 76, 16);
    lv_obj_set_size(title, 370, UiFont(UiFontRole::Body)->line_height);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_t* sub = MakeLabel(row, book.author.empty() ? "微信读书" : book.author.c_str(), UiFontRole::Caption,
                              UiColorForeground());
    lv_obj_set_pos(sub, 76, 60);
    lv_obj_set_size(sub, 370, UiFont(UiFontRole::Caption)->line_height);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);

    CreateListStatusIcon(row, book, ts);
}

// ------------------------------------------------------------------ 排序/菜单

void OnSortMenuView(lv_event_t* e) {
    const int view = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    CloseOverlays();
    auto& shelf = Book_State().shelf;
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
    }
    SetShelfViewMode(view == 0 ? kBookReaderShelfViewCover : kBookReaderShelfViewList);
    RebuildBookLibrary();
}

void OnSortMenuSort(lv_event_t* e) {
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    auto& shelf = Book_State().shelf;
    shelf.shelf_sort = std::clamp(mode, 0, 3);
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
    }
    if (shelf.source_tab == 1) {
        RebuildBookLibrary();
    } else {
        ReloadShelfDirListing();
        RebuildBookLibrary();
    }
}

lv_obj_t* AddMenuRow(lv_obj_t* parent, const char* text, bool selected, lv_event_cb_t cb, intptr_t user_value,
                     lv_coord_t height) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), height);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_set_style_bg_color(row, selected ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(row, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_style_pad_ver(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(user_value));
    const lv_color_t fg = selected ? UiColorBackground() : UiColorForeground();
    MakeLabel(row, text, selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption, fg);
    if (selected) {
        MakeLabel(row, "✓", UiFontRole::CaptionEmphasis, fg);
    }
    return row;
}

lv_obj_t* MakeMenuSection(lv_obj_t* parent, const char* text) {
    lv_obj_t* section = lv_obj_create(parent);
    lv_obj_remove_style_all(section);
    lv_obj_set_size(section, lv_pct(100), 34);
    lv_obj_set_style_pad_left(section, 12, 0);
    lv_obj_set_flex_flow(section, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(section, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(section, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(section, LV_OBJ_FLAG_CLICKABLE);
    MakeLabel(section, text, UiFontRole::Caption, UiColorForeground());
    return section;
}

void BuildSortMenu() {
    auto& shelf = Book_State().shelf;
    if (shelf.sort_btn == nullptr || !lv_obj_is_valid(shelf.sort_btn)) {
        return;
    }
    lv_obj_t* parent = lv_obj_get_parent(shelf.sort_btn);
    if (parent == nullptr) {
        return;
    }
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
    }
    constexpr lv_coord_t kMenuW = 264;
    constexpr lv_coord_t kRowH = 54;
    lv_obj_t* popup = lv_obj_create(parent);
    lv_obj_remove_style_all(popup);
    lv_obj_set_width(popup, kMenuW);
    lv_obj_set_height(popup, LV_SIZE_CONTENT);
    lv_obj_set_pos(popup, 680 - 32 - kMenuW, kQuietShelfTabsTop + 56 - static_cast<lv_coord_t>(ScreenStatusBarHeight()));
    lv_obj_set_style_bg_color(popup, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(popup, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(popup, 2, 0);
    lv_obj_set_style_border_color(popup, UiColorForeground(), 0);
    lv_obj_set_style_radius(popup, 18, 0);
    lv_obj_set_style_pad_all(popup, 8, 0);
    lv_obj_set_style_pad_row(popup, 2, 0);
    lv_obj_set_flex_flow(popup, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(popup, LV_OBJ_FLAG_CLICKABLE);

    MakeMenuSection(popup, "视图");
    const bool cover = shelf.shelf_view != kBookReaderShelfViewList;
    AddMenuRow(popup, "封面", cover, OnSortMenuView, 0, kRowH);
    AddMenuRow(popup, "列表", !cover, OnSortMenuView, 1, kRowH);

    lv_obj_t* divider = lv_obj_create(popup);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, lv_pct(100), 1);
    lv_obj_set_style_margin_top(divider, 4, 0);
    lv_obj_set_style_margin_bottom(divider, 4, 0);
    lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_30, 0);
    lv_obj_clear_flag(divider, LV_OBJ_FLAG_CLICKABLE);

    MakeMenuSection(popup, "排序方式");
    const char* options[] = {"最近阅读", "最近加入", "书名", "作者"};
    for (int i = 0; i < 4; ++i) {
        AddMenuRow(popup, options[i], shelf.shelf_sort == i, OnSortMenuSort, i, kRowH);
    }
    shelf.sort_popup = popup;
}

void OnSortIconClicked(lv_event_t*) {
    auto& shelf = Book_State().shelf;
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
        return;
    }
    BuildSortMenu();
}

void OnWereadSyncClicked(lv_event_t*) {
    if (Book_State().shelf.source_tab == 2) {
        MpUiSyncClicked();
        return;
    }
    WereadRefreshShelfAsync(true);
    ScreenShowToast("正在同步微信读书书架");
}

void OnTabLocalClicked(lv_event_t*) {
    WereadUiSwitchTab(0);
}

void OnTabWereadClicked(lv_event_t*) {
    WereadUiSwitchTab(1);
}

void OnTabMpClicked(lv_event_t*) {
    WereadUiSwitchTab(2);
}

void OnProgressScrolled(lv_event_t*) {
    WereadUiUpdateProgress();
}

bool ShelfGestureTurn(void*, int direction) {
    return WereadShelfTurnPage(direction);
}

void OnShelfGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, ShelfGestureTurn, nullptr);
}

lv_obj_t* MakeTextTab(lv_obj_t* body, const char* text, lv_coord_t x, lv_coord_t width, lv_coord_t status_height,
                      lv_event_cb_t cb, lv_obj_t** btn_out, lv_obj_t** ul_out) {
    lv_obj_t* btn = lv_obj_create(body);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, width, 52);
    lv_obj_set_pos(btn, x, kQuietShelfTabsTop - status_height);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* label = MakeLabel(btn, text, UiFontRole::Caption, UiColorForeground());
    const lv_coord_t text_h =
        std::max(UiFont(UiFontRole::Caption)->line_height, UiFont(UiFontRole::CaptionEmphasis)->line_height);
    constexpr lv_coord_t kTextTop = 8;
    lv_obj_set_size(label, width, text_h);
    lv_obj_set_pos(label, 0, kTextTop);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_t* ul = lv_obj_create(btn);
    lv_obj_remove_style_all(ul);
    lv_obj_set_size(ul, width, 3);
    lv_obj_set_pos(ul, 0, kTextTop + text_h + 4);
    lv_obj_set_style_radius(ul, 2, 0);
    lv_obj_set_style_bg_color(ul, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(ul, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ul, LV_OBJ_FLAG_CLICKABLE);
    *btn_out = btn;
    *ul_out = ul;
    return btn;
}

void UpdateTabButton(lv_obj_t* btn, lv_obj_t* ul, bool active) {
    if (btn != nullptr && lv_obj_is_valid(btn)) {
        if (auto* label = lv_obj_get_child_by_type(btn, 0, &lv_label_class)) {
            lv_obj_set_style_text_font(label, UiFont(active ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
        }
    }
    if (ul != nullptr && lv_obj_is_valid(ul)) {
        lv_obj_set_flag(ul, LV_OBJ_FLAG_HIDDEN, !active);
    }
}

void UpdateWereadSheetProgress(const WereadTransferSnapshot& ts) {
    auto& shelf = Book_State().shelf;
    if (shelf.weread_sheet_state_label == nullptr || !lv_obj_is_valid(shelf.weread_sheet_state_label) ||
        shelf.weread_sheet_book_id != ts.book_id) {
        return;
    }
    if (ts.state != WereadTransferState::kPreparing && ts.state != WereadTransferState::kDownloading &&
        ts.state != WereadTransferState::kFailed && ts.state != WereadTransferState::kPaused) {
        return;
    }
    char text[192];
    const int pct = std::clamp(ts.progress, 0, 100);
    if (ts.state == WereadTransferState::kPaused) {
        std::snprintf(text, sizeof(text), "已暂停 %d%%", pct);
    } else if (ts.state == WereadTransferState::kFailed) {
        std::snprintf(text, sizeof(text), "下载失败：%s", ts.message.empty() ? "请稍后重试" : ts.message.c_str());
    } else if (ts.state == WereadTransferState::kDownloading) {
        std::snprintf(text, sizeof(text), "下载到本机 %d%%", pct);
    } else if (pct > 0) {
        std::snprintf(text, sizeof(text), "NAS 正在准备 %d%%", pct);
    } else {
        std::snprintf(text, sizeof(text), "NAS 正在准备电子书…");
    }
    lv_label_set_text(shelf.weread_sheet_state_label, text);
    if (shelf.weread_sheet_progress_fill != nullptr && lv_obj_is_valid(shelf.weread_sheet_progress_fill)) {
        lv_obj_set_width(shelf.weread_sheet_progress_fill, 596 * pct / 100);
    }
}

// ------------------------------------------------------------------- 定时器

void OnWereadTimer(lv_timer_t*) {
    auto& shelf = Book_State().shelf;
    if (shelf.list_scr == nullptr || !lv_obj_is_valid(shelf.list_scr)) {
        return;
    }
    if (s_timer_tick_guard) {
        return;
    }
    s_timer_tick_guard = true;
    struct Guard {
        ~Guard() { s_timer_tick_guard = false; }
    } guard;

    if (s_login_overlay != nullptr && lv_obj_is_valid(s_login_overlay)) {
        UpdateLoginOverlay();
        return;
    }
    if (shelf.store_open) {
        const uint32_t ch_rev = WereadStoreChannelsRevision();
        if (ch_rev != shelf.store_channels_rev_seen) {
            shelf.store_channels_rev_seen = ch_rev;
            std::vector<WereadStoreChannel> chs = WereadStoreChannelsSnapshot();
            if (!chs.empty()) {
                shelf.store_channels = std::move(chs);
                shelf.store_rankings = WereadStoreRankingsSnapshot();
                shelf.store_categories = WereadStoreCategoriesSnapshot();
                s_store_tabs_key.clear();
                RenderStoreChrome();
                if (shelf.store_more_sheet != nullptr && lv_obj_is_valid(shelf.store_more_sheet)) {
                    CloseStoreMoreSheet();
                    OpenStoreMoreSheet();
                }
            }
        }
        const uint32_t hot_rev = WereadStoreHotRevision();
        if (hot_rev != shelf.store_hot_rev_seen) {
            shelf.store_hot_rev_seen = hot_rev;
            std::vector<std::string> words = WereadStoreHotWordsSnapshot();
            if (!words.empty()) {
                shelf.store_hot_words = std::move(words);
                if (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) {
                    RenderStoreHot();
                }
            }
        }
        UpdateStorePhoneQr();
        UpdateStoreVoiceOverlay();
        const uint32_t add_rev = WereadShelfAddRevision();
        if (add_rev != shelf.store_shelf_add_rev_seen) {
            shelf.store_shelf_add_rev_seen = add_rev;
            const WereadShelfAddSnapshot add = WereadShelfAddSnapshotGet();
            if (!add.book_id.empty() && !add.busy) {
                const int idx = shelf.store_detail_index;
                if (idx >= 0 && idx < static_cast<int>(shelf.store_books.size()) &&
                    shelf.store_books[static_cast<size_t>(idx)].book_id == add.book_id) {
                    if (add.ok) {
                        shelf.store_books[static_cast<size_t>(idx)].in_shelf = true;
                        RenderStoreList();
                        ScreenShowToast("已加入书架");
                        ShowStoreDetail(idx);
                    } else {
                        ShowStoreDetail(idx);
                        ScreenShowToast(add.error.empty() ? "加入书架失败" : add.error.c_str());
                    }
                }
            }
        }
        const uint32_t rev = WereadStoreRevision();
        const uint32_t cover_rev = WereadCoverRevision();
        const uint32_t cover_done = WereadCoverDoneRevision();
        if (rev != shelf.store_rev_seen) {
            shelf.store_rev_seen = rev;
            shelf.store_cover_rev_seen = cover_rev;
            shelf.store_cover_done_seen = cover_done;
            RenderStoreList();
        } else if (cover_done != shelf.store_cover_done_seen || cover_rev != shelf.store_cover_rev_seen) {
            shelf.store_cover_done_seen = cover_done;
            shelf.store_cover_rev_seen = cover_rev;
            // 封面逐张落盘后只就地填图，不重建列表（避免整页重绘闪烁）
            ApplyStoreCovers();
        }
        return;
    }

    const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
    const bool active = ts.state == WereadTransferState::kPreparing || ts.state == WereadTransferState::kDownloading;
    if (active) {
        UpdateWereadStatusIcons(ts);
        if (shelf.shelf_meta_label != nullptr && lv_obj_is_valid(shelf.shelf_meta_label)) {
            char text[128];
            std::snprintf(text, sizeof(text), "正在处理：%s", TransferText(ts).c_str());
            lv_label_set_text(shelf.shelf_meta_label, text);
        }
    } else {
        UpdateWereadStatusIcons(ts);
    }
    UpdateWereadSheetProgress(ts);

    if (shelf.source_tab == 2) {
        MpUiTick();
        return;
    }
    if (shelf.source_tab != 1) {
        return;
    }
    const WereadStatusSnapshot status = WereadStatusSnapshotGet();
    bool need_rebuild = false;
    const uint32_t cover_rev = WereadCoverRevision();
    if (cover_rev != s_prev_cover_revision) {
        need_rebuild = true;
    }
    if (status.syncing != s_prev_syncing || status.synced != s_prev_synced ||
        status.logged_in != s_prev_logged_in || status.shelf_count != s_prev_shelf_count) {
        s_prev_syncing = status.syncing;
        s_prev_synced = status.synced;
        s_prev_logged_in = status.logged_in;
        s_prev_shelf_count = status.shelf_count;
        need_rebuild = true;
    }
    const bool transfer_changed = ts.state != s_prev_transfer_state || ts.book_id != s_prev_transfer_book;
    if (transfer_changed) {
        s_prev_transfer_state = ts.state;
        s_prev_transfer_book = ts.book_id;
        if (ts.state == WereadTransferState::kDone || ts.state == WereadTransferState::kFailed) {
            const bool sheet_open = shelf.weread_sheet != nullptr && lv_obj_is_valid(shelf.weread_sheet) &&
                                    shelf.weread_sheet_state_label != nullptr &&
                                    lv_obj_is_valid(shelf.weread_sheet_state_label) &&
                                    shelf.weread_sheet_book_id == ts.book_id;
            if (ts.state == WereadTransferState::kDone) {
                ScreenShowToast("已缓存到本机");
            } else {
                ScreenShowToast(ts.message.empty() ? "下载失败" : ts.message.c_str());
            }
            if (sheet_open) {
                CloseOverlays();
            }
            need_rebuild = true;
        } else if (ts.state == WereadTransferState::kPaused) {
            const bool sheet_open = shelf.weread_sheet != nullptr && lv_obj_is_valid(shelf.weread_sheet) &&
                                    shelf.weread_sheet_state_label != nullptr &&
                                    lv_obj_is_valid(shelf.weread_sheet_state_label) &&
                                    shelf.weread_sheet_book_id == ts.book_id;
            if (sheet_open) {
                const auto& books = shelf.weread_books;
                for (size_t i = 0; i < books.size(); ++i) {
                    if (books[i].book_id == ts.book_id) {
                        CloseOverlays();
                        ShowBookSheet(static_cast<int>(i), false);
                        break;
                    }
                }
            }
        }
    }
    if (shelf.shelf_sync_label != nullptr && lv_obj_is_valid(shelf.shelf_sync_label)) {
        lv_label_set_text(shelf.shelf_sync_label, status.syncing ? "同步中" : "同步");
    }
    if (need_rebuild && !shelf.shelf_multi && shelf.weread_sheet == nullptr) {
        RebuildBookLibrary();
        if (ts.state == WereadTransferState::kDone || ts.state == WereadTransferState::kFailed) {
            WereadClearTransfer();
        }
    }
}

// --------------------------------------------------------------------- 渲染

void ResetPrevTracking(const WereadStatusSnapshot& status, const WereadTransferSnapshot& ts, size_t shelf_size) {
    s_prev_syncing = status.syncing;
    s_prev_synced = status.synced;
    s_prev_logged_in = status.logged_in;
    s_prev_shelf_count = static_cast<int>(shelf_size);
    s_prev_transfer_state = ts.state;
    s_prev_transfer_book = ts.book_id;
    s_prev_cover_revision = WereadCoverRevision();
}

void RenderWereadContent() {
    auto& shelf = Book_State().shelf;
    lv_obj_t* body = shelf.list_body;
    if (body == nullptr || !lv_obj_is_valid(body)) {
        return;
    }
    if (shelf.source_tab == 2) {
        MpUiRenderAccounts();
        return;
    }
    CancelListCoverFill();
    WereadEnsureLoaded();
    const WereadStatusSnapshot status = WereadStatusSnapshotGet();
    const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
    std::vector<WereadBook> all_books = WereadBooksSnapshot();
    ResetPrevTracking(status, ts, all_books.size());

    if (!status.logged_in) {
        shelf.weread_books.clear();
        shelf.weread_status_icons.clear();
        shelf.books.clear();
        if (status.syncing && !status.synced) {
            ShowEmptyState(body, "正在同步书架…", "从 NAS 获取微信读书书架与登录状态", nullptr, nullptr);
        } else if (!status.error.empty() && !status.synced) {
            const std::string sub = status.error + "\n请确认 NAS 网关与网络可用";
            ShowEmptyState(body, "无法获取微信读书书架", sub.c_str(), "重试", OnRetrySyncClicked);
        } else if (!status.error.empty() && status.synced && all_books.empty()) {
            const std::string sub = status.error + "\n请确认 NAS 网关与网络可用";
            ShowEmptyState(body, "无法连接 NAS", sub.c_str(), "重试", OnRetrySyncClicked);
        } else {
            WereadUiUpdateProgress();
            ShowEmptyState(body, "登录微信读书", "同步你的微信读书书架\n书籍可下载到本机离线阅读", "扫码登录",
                           OnLoginButtonClicked);
        }
        UpdateShelfQuietMeta();
        return;
    }

    std::vector<WereadBook> books;
    books.reserve(all_books.size());
    for (const auto& book : all_books) {
        if (MatchesQuery(book, shelf.shelf_query)) {
            books.push_back(book);
        }
    }
    const int sort_mode = shelf.shelf_sort;
    std::stable_sort(books.begin(), books.end(), [sort_mode](const WereadBook& a, const WereadBook& b) {
        if (sort_mode == 2) {
            return a.title < b.title;
        }
        if (sort_mode == 3) {
            const std::string& aa = a.author.empty() ? a.title : a.author;
            const std::string& ba = b.author.empty() ? b.title : b.author;
            return aa < ba;
        }
        return a.read_update_time > b.read_update_time;
    });
    shelf.weread_books = books;
    shelf.weread_status_icons.clear();
    shelf.books.clear();
    shelf.shelf_covers.clear();
    for (const auto& book : books) {
        BookInfo info;
        info.title = book.title;
        info.author = book.author;
        info.format = BookFormat::kEpub;
        info.path = book.local ? WereadLocalPath(book.book_id) : std::string();
        info.file_size = static_cast<size_t>(book.file_size);
        shelf.books.push_back(std::move(info));
    }
    lv_obj_clean(body);

    if (all_books.empty()) {
        WereadUiUpdateProgress();
        ShowEmptyState(body, "书架为空", "先在微信读书 App 加入书架\n再点右上角同步", "同步", OnSyncFromEmptyClicked);
        UpdateShelfQuietMeta();
        return;
    }
    if (books.empty()) {
        WereadUiUpdateProgress();
        ShowEmptyState(body, "没有匹配的书", "换个关键词搜索微信读书书架", nullptr, nullptr);
        UpdateShelfQuietMeta();
        return;
    }

    const bool list_mode = shelf.shelf_view == kBookReaderShelfViewList;
    if (list_mode) {
        const int rows = static_cast<int>(books.size());
        const int page_rows = std::max(1, static_cast<int>(kQuietShelfPageH / kQuietShelfListPitch));
        const int pages = std::max(1, (rows + page_rows - 1) / page_rows);
        lv_obj_t* content = WereadUiPrepareScrollContent(pages);
        for (size_t i = 0; i < books.size(); ++i) {
            CreateWereadListRow(content, books[i], shelf.books[i], static_cast<int>(i), ts);
        }
    } else {
        const int rows = (static_cast<int>(books.size()) + kShelfCols - 1) / kShelfCols;
        const int pages = std::max(1, (rows + kShelfRows - 1) / kShelfRows);
        lv_obj_t* content = WereadUiPrepareScrollContent(pages);
        for (size_t i = 0; i < books.size(); ++i) {
            CreateWereadGridCell(content, books[i], shelf.books[i], static_cast<int>(i),
                                 static_cast<int>(i) / kShelfCols, static_cast<int>(i) % kShelfCols, ts);
        }
    }
    UpdateShelfQuietMeta();
    WereadUiUpdateProgress();
}

// ================================================================ 书城页面

constexpr int kStoreRowH = 176;
constexpr int kStorePageH = 880;  // 5 行一页
constexpr int kStoreCoverW = 88;
constexpr int kStoreCoverH = 124;

std::vector<WereadStoreChannel> FallbackTopChannels() {
    return {
        {"all", "推荐", "推荐"},
        {"100000", "精品小说", "小说"},
        {"200000", "历史", "历史"},
        {"300000", "文学", "文学"},
        {"800000", "心理", "心理"},
    };
}
std::vector<WereadStoreChannel> FallbackRankings() {
    return {
        {"all", "总榜", "推荐"},
        {"rising", "飙升榜", "飙升"},
        {"newbook", "新书榜", "新书"},
        {"newrating_publish", "神作榜", "神作"},
        {"newrating_potential_publish", "潜力榜", "潜力"},
        {"general_novel_rising", "小说飙升", "小说飙升"},
    };
}
std::vector<WereadStoreChannel> FallbackCategories() {
    return {
        {"100000", "精品小说", "小说"},
        {"200000", "历史", "历史"},
        {"300000", "文学", "文学"},
        {"400000", "艺术", "艺术"},
        {"500000", "人物传记", "传记"},
        {"600000", "哲学宗教", "哲学"},
        {"700000", "计算机", "计算机"},
        {"800000", "心理", "心理"},
        {"900000", "社会文化", "社科"},
        {"1000000", "个人成长", "成长"},
        {"1100000", "经济理财", "经济"},
    };
}
std::vector<std::string> FallbackHotWords() {
    return {"三体", "活着", "百年孤独", "人类简史", "被讨厌的勇气", "置身事内", "认知觉醒", "明朝那些事儿", "白夜行", "平凡的世界"};
}

ScreenSearchField s_store_search_page;
lv_obj_t* s_store_entry_btn = nullptr;
lv_obj_t* s_store_entry_line = nullptr;
lv_obj_t* s_store_retry_btn = nullptr;
std::string s_store_tabs_key;
std::vector<std::string> s_recent_searches;
bool s_recent_loaded = false;
std::vector<std::string> s_hot_words_shown;
bool StoreTurnPage(int direction);
void OnStoreGesture(lv_event_t* event);
uint32_t s_store_hot_rev_seen = 0;
uint32_t s_store_add_rev_seen = 0;
uint32_t s_store_phone_rev_seen = 0;
std::string s_store_phone_painted_url;
std::string s_store_render_key;
std::vector<std::string> s_store_top_chip_ids;

void OpenStorePage();
void OpenStoreSearchPage();
void OpenStoreVoiceSearch();
void OpenStorePhoneSheet();
void OpenStoreMoreSheet();
void CloseStoreSearchPage();
void CloseStoreVoiceOverlay();
void CloseStorePhoneSheet();
void CloseStoreMoreSheet();
void RenderStoreList();
void RenderStoreChrome();
void RenderStoreHot();
void RenderStoreRecent();
void ShowStoreDetail(int index);
void CloseStoreDetail();
void UpdateStoreScrollProgress();
void UpdateStorePhoneQr();
void UpdateStoreVoiceOverlay();
int StoreCurrentPage();
int StoreTotalPages();
void StoreScrollToPage(int page);
void ApplyStoreCovers();
void OnStoreBackClicked(lv_event_t*);
void OnStoreDetailBackClicked(lv_event_t*);
void OnStoreRetryClicked(lv_event_t*);
void OnStoreOverlayDeleted(lv_event_t*);

// ---------------------------------------------------------------- 最近搜索

void LoadRecentSearches() {
    if (s_recent_loaded) {
        return;
    }
    s_recent_loaded = true;
    s_recent_searches.clear();
    Settings settings("weread_ui", false);
    const std::string raw = settings.GetString("recent_searches", "");
    size_t start = 0;
    while (start < raw.size() && s_recent_searches.size() < 8) {
        size_t end = raw.find('\n', start);
        if (end == std::string::npos) {
            end = raw.size();
        }
        std::string item = raw.substr(start, end - start);
        if (!item.empty() && std::find(s_recent_searches.begin(), s_recent_searches.end(), item) == s_recent_searches.end()) {
            s_recent_searches.push_back(item);
        }
        start = end + 1;
    }
}

void SaveRecentSearches() {
    std::string joined;
    for (size_t i = 0; i < s_recent_searches.size(); ++i) {
        if (i) {
            joined.push_back('\n');
        }
        joined += s_recent_searches[i];
    }
    Settings settings("weread_ui", true);
    settings.SetString("recent_searches", joined);
    settings.Commit();
}

void AddRecentSearch(const std::string& keyword) {
    LoadRecentSearches();
    std::string kw = keyword;
    while (!kw.empty() && (kw.front() == ' ' || kw.front() == '\t')) {
        kw.erase(kw.begin());
    }
    while (!kw.empty() && (kw.back() == ' ' || kw.back() == '\t')) {
        kw.pop_back();
    }
    if (kw.empty() || kw.find('\n') != std::string::npos) {
        return;
    }
    s_recent_searches.erase(std::remove(s_recent_searches.begin(), s_recent_searches.end(), kw), s_recent_searches.end());
    s_recent_searches.insert(s_recent_searches.begin(), kw);
    if (s_recent_searches.size() > 8) {
        s_recent_searches.resize(8);
    }
    SaveRecentSearches();
    RenderStoreRecent();
}

void RemoveRecentSearch(const std::string& keyword) {
    LoadRecentSearches();
    s_recent_searches.erase(std::remove(s_recent_searches.begin(), s_recent_searches.end(), keyword), s_recent_searches.end());
    SaveRecentSearches();
    RenderStoreRecent();
}

void ClearRecentSearches() {
    LoadRecentSearches();
    s_recent_searches.clear();
    SaveRecentSearches();
    RenderStoreRecent();
}

// ---------------------------------------------------------------- 图形小件

void CreateSearchGlyph(lv_obj_t* parent, lv_coord_t x, lv_coord_t y) {
    lv_obj_t* ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 16, 16);
    lv_obj_set_pos(ring, x, y);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    static const lv_point_precise_t kHandle[] = {{0, 0}, {6, 6}};
    lv_obj_t* line = lv_line_create(parent);
    lv_obj_set_style_line_width(line, 2, 0);
    lv_obj_set_style_line_color(line, UiColorForeground(), 0);
    lv_line_set_points(line, kHandle, 2);
    lv_obj_set_pos(line, x + 13, y + 13);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
}

void CreateMicGlyph(lv_obj_t* parent, lv_coord_t box, lv_coord_t x, lv_coord_t y, lv_color_t color) {
    lv_obj_t* cap = lv_obj_create(parent);
    lv_obj_remove_style_all(cap);
    const lv_coord_t cw = std::max<lv_coord_t>(6, box * 32 / 100);
    const lv_coord_t ch = std::max<lv_coord_t>(10, box * 54 / 100);
    lv_obj_set_size(cap, cw, ch);
    lv_obj_set_pos(cap, x + (box - cw) / 2, y + box * 9 / 100);
    lv_obj_set_style_radius(cap, cw / 2, 0);
    lv_obj_set_style_bg_color(cap, color, 0);
    lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    lv_obj_clear_flag(cap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(cap, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* stem = lv_obj_create(parent);
    lv_obj_remove_style_all(stem);
    const lv_coord_t sw = std::max<lv_coord_t>(2, box * 9 / 100);
    const lv_coord_t sh = std::max<lv_coord_t>(3, box * 18 / 100);
    lv_obj_set_size(stem, sw, sh);
    lv_obj_set_pos(stem, x + (box - sw) / 2, y + box * 66 / 100);
    lv_obj_set_style_bg_color(stem, color, 0);
    lv_obj_set_style_bg_opa(stem, LV_OPA_COVER, 0);
    lv_obj_clear_flag(stem, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(stem, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* base = lv_obj_create(parent);
    lv_obj_remove_style_all(base);
    const lv_coord_t bw = std::max<lv_coord_t>(8, box * 50 / 100);
    const lv_coord_t bh = std::max<lv_coord_t>(2, box * 9 / 100);
    lv_obj_set_size(base, bw, bh);
    lv_obj_set_pos(base, x + (box - bw) / 2, y + box * 84 / 100);
    lv_obj_set_style_radius(base, bh / 2, 0);
    lv_obj_set_style_bg_color(base, color, 0);
    lv_obj_set_style_bg_opa(base, LV_OPA_COVER, 0);
    lv_obj_clear_flag(base, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(base, LV_OBJ_FLAG_CLICKABLE);
}

void CreateChevronGlyph(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_color_t color) {
    static const lv_point_precise_t kChevron[] = {{0, 0}, {6, 7}, {0, 14}};
    lv_obj_t* line = lv_line_create(parent);
    lv_obj_set_style_line_width(line, 2, 0);
    lv_obj_set_style_line_color(line, color, 0);
    lv_line_set_points(line, kChevron, 3);
    lv_obj_set_pos(line, x, y);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
}

void CreateClockGlyph(lv_obj_t* parent, lv_coord_t x, lv_coord_t y) {
    lv_obj_t* ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 18, 18);
    lv_obj_set_pos(ring, x, y);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hand_v = lv_obj_create(ring);
    lv_obj_remove_style_all(hand_v);
    lv_obj_set_size(hand_v, 2, 5);
    lv_obj_set_pos(hand_v, 8, 3);
    lv_obj_set_style_bg_color(hand_v, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(hand_v, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hand_v, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(hand_v, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hand_h = lv_obj_create(ring);
    lv_obj_remove_style_all(hand_h);
    lv_obj_set_size(hand_h, 5, 2);
    lv_obj_set_pos(hand_h, 8, 7);
    lv_obj_set_style_bg_color(hand_h, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(hand_h, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hand_h, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(hand_h, LV_OBJ_FLAG_CLICKABLE);
}

void CreateQrGlyph(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t size) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, size, size);
    lv_obj_set_pos(box, x, y);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    const lv_coord_t cell = size / 9;
    auto add_cell = [&](int cx, int cy, bool stroke) {
        lv_obj_t* c = lv_obj_create(box);
        lv_obj_remove_style_all(c);
        lv_obj_set_pos(c, cx * cell, cy * cell);
        lv_obj_set_size(c, cell, cell);
        if (stroke) {
            lv_obj_set_style_border_width(c, 2, 0);
            lv_obj_set_style_border_color(c, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
        } else {
            lv_obj_set_style_bg_color(c, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        }
        lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
    };
    add_cell(0, 0, true);
    add_cell(6, 0, true);
    add_cell(0, 6, true);
    add_cell(3, 3, false);
    add_cell(4, 4, false);
    add_cell(6, 4, false);
    add_cell(8, 6, false);
    add_cell(4, 8, false);
    add_cell(6, 8, false);
}

// ---------------------------------------------------------------- 书城列表

void UpdateStoreSearchBarText() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_search_label == nullptr || !lv_obj_is_valid(shelf.store_search_label)) {
        return;
    }
    if (!shelf.store_keyword.empty()) {
        lv_label_set_text(shelf.store_search_label, shelf.store_keyword.c_str());
    } else {
        lv_label_set_text(shelf.store_search_label, "搜索书名、作者或说书名");
    }
}

lv_coord_t StoreChipWidth(const char* text, bool emphasized) {
    const lv_font_t* font = UiFont(emphasized ? UiFontRole::CaptionEmphasis : UiFontRole::Caption);
    return ScreenMeasureTextWidth(font, text) + 32;
}

lv_obj_t* MakeStoreChip(lv_obj_t* parent, const char* text, bool selected, lv_event_cb_t cb, void* user_data) {
    const lv_coord_t width = StoreChipWidth(text, selected);
    lv_obj_t* chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, width, 36);
    lv_obj_set_style_radius(chip, 18, 0);
    lv_obj_set_style_border_width(chip, 2, 0);
    lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(chip, selected ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(chip);
    if (cb != nullptr) {
        lv_obj_add_event_cb(chip, cb, LV_EVENT_CLICKED, user_data);
    }
    lv_obj_t* label = MakeLabel(chip, text, selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption,
                                selected ? UiColorBackground() : UiColorForeground());
    lv_obj_center(label);
    return chip;
}

void SelectStoreChannel(const std::string& id);

void OnStoreTopChipClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index < 0 || index >= static_cast<int>(s_store_top_chip_ids.size())) {
        return;
    }
    SelectStoreChannel(s_store_top_chip_ids[static_cast<size_t>(index)]);
}

void SelectStoreChannel(const std::string& id) {
    auto& shelf = Book_State().shelf;
    shelf.store_channel = id;
    shelf.store_keyword.clear();
    CloseStoreMoreSheet();
    WereadStoreLoadAsync(id, false);
    RenderStoreChrome();
    RenderStoreList();
}

void RenderStoreChrome() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_tabs_row == nullptr || !lv_obj_is_valid(shelf.store_tabs_row)) {
        return;
    }
    if (shelf.store_channels.empty()) {
        shelf.store_channels = FallbackTopChannels();
    }
    const bool searching = !shelf.store_keyword.empty();
    // 顶部胶囊动态排布：固定频道 + 按剩余宽度补充分类 + 尾部「更多 ›」
    struct TopChip {
        std::string id;
        std::string text;
        bool selected = false;
    };
    const lv_font_t* measure_font = UiFont(UiFontRole::CaptionEmphasis);
    const lv_coord_t more_w = ScreenMeasureTextWidth(measure_font, "更多 ›") + 26;
    constexpr lv_coord_t kGap = 8;
    lv_coord_t used = more_w;
    std::vector<TopChip> chips;
    auto try_add = [&](const WereadStoreChannel& ch) {
        if (ch.id.empty()) {
            return;
        }
        for (const auto& entry : chips) {
            if (entry.id == ch.id) {
                return;
            }
        }
        const std::string text = ch.short_title.empty() ? ch.title : ch.short_title;
        const lv_coord_t w = ScreenMeasureTextWidth(measure_font, text.c_str()) + 32;
        if (used + kGap + w > kQuietShelfW) {
            return;
        }
        used += kGap + w;
        chips.push_back({ch.id, text, !searching && shelf.store_channel == ch.id});
    };
    for (const auto& ch : shelf.store_channels) {
        try_add(ch);
    }
    for (const auto& ch : shelf.store_categories) {
        try_add(ch);
    }
    if (chips.empty()) {
        try_add(shelf.store_channels.empty() ? FallbackTopChannels().front() : shelf.store_channels.front());
    }
    std::string key = shelf.store_channel + (searching ? "|s|" : "|l|");
    for (const auto& ch : chips) {
        key += ch.id + ":";
        key += ch.text;
        key += ch.selected ? ":1," : ":0,";
    }
    if (key == s_store_tabs_key) {
        return;
    }
    s_store_tabs_key = key;
    lv_obj_clean(shelf.store_tabs_row);
    s_store_top_chip_ids.clear();
    for (size_t i = 0; i < chips.size(); ++i) {
        s_store_top_chip_ids.push_back(chips[i].id);
        MakeStoreChip(shelf.store_tabs_row, chips[i].text.c_str(), chips[i].selected, OnStoreTopChipClicked,
                      reinterpret_cast<void*>(static_cast<intptr_t>(i)));
    }
    lv_obj_t* more = lv_obj_create(shelf.store_tabs_row);
    lv_obj_remove_style_all(more);
    lv_obj_set_size(more, more_w, 36);
    lv_obj_clear_flag(more, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(more, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(more);
    lv_obj_add_event_cb(more, [](lv_event_t*) { OpenStoreMoreSheet(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* ml = MakeLabel(more, "更多 ›", UiFontRole::Caption, UiColorForeground());
    lv_obj_center(ml);
}

void StoreListPageCounts(int* total_pages, int* max_scroll) {
    const auto& shelf = Book_State().shelf;
    const int rows = static_cast<int>(shelf.store_books.size());
    const int total_h = rows * kStoreRowH;
    const int pages = std::max(1, (total_h + kStorePageH - 1) / kStorePageH);
    if (total_pages != nullptr) {
        *total_pages = pages;
    }
    if (max_scroll != nullptr) {
        *max_scroll = std::max(0, pages * kStorePageH - kStorePageH);
    }
}

int StoreTotalPages() {
    int pages = 1;
    StoreListPageCounts(&pages, nullptr);
    return pages;
}

int StoreCurrentPage() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body)) {
        return 0;
    }
    const int pages = StoreTotalPages();
    const int y = lv_obj_get_scroll_y(shelf.store_body);
    return std::clamp((y + kStorePageH / 2) / kStorePageH, 0, pages - 1);
}

void UpdateStoreScrollProgress() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body) || shelf.store_progress_track == nullptr ||
        !lv_obj_is_valid(shelf.store_progress_track)) {
        return;
    }
    const int pages = StoreTotalPages();
    const bool scrollable = pages > 1 && !shelf.store_books.empty();
    lv_obj_set_flag(shelf.store_progress_track, LV_OBJ_FLAG_HIDDEN, !scrollable);
    if (!scrollable || shelf.store_progress_fill == nullptr || !lv_obj_is_valid(shelf.store_progress_fill)) {
        return;
    }
    const int page = StoreCurrentPage();
    constexpr int kInner = 612;
    lv_obj_set_width(shelf.store_progress_fill, std::max(1, kInner * (page + 1) / pages));
}

void TryStoreAutoLoadMore() {
    auto& shelf = Book_State().shelf;
    const WereadStoreSnapshot snap = WereadStoreSnapshotGet();
    if (snap.mode != "list" || !snap.has_more || snap.loading) {
        return;
    }
    if (!shelf.store_keyword.empty()) {
        return;
    }
    const int pages = StoreTotalPages();
    if (StoreCurrentPage() + 1 >= pages) {
        WereadStoreLoadAsync(shelf.store_channel, true);
    }
}

void StoreScrollToPage(int page) {
    auto& shelf = Book_State().shelf;
    if (shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body)) {
        return;
    }
    const int pages = StoreTotalPages();
    const int target = std::clamp(page, 0, pages - 1) * kStorePageH;
    lv_obj_scroll_to_y(shelf.store_body, target, LV_ANIM_OFF);
    UpdateStoreScrollProgress();
    if (page + 1 >= pages) {
        TryStoreAutoLoadMore();
    }
}

bool StoreTurnPage(int direction) {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body)) {
        return false;
    }
    if ((shelf.store_detail != nullptr && lv_obj_is_valid(shelf.store_detail)) ||
        (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) ||
        (shelf.store_voice_overlay != nullptr && lv_obj_is_valid(shelf.store_voice_overlay)) ||
        (shelf.store_phone_sheet != nullptr && lv_obj_is_valid(shelf.store_phone_sheet)) ||
        (shelf.store_more_sheet != nullptr && lv_obj_is_valid(shelf.store_more_sheet))) {
        return false;
    }
    const int pages = StoreTotalPages();
    const int next = StoreCurrentPage() + direction;
    if (next < 0) {
        return false;
    }
    if (next >= pages) {
        TryStoreAutoLoadMore();
        return true;  // 已是最后一页：吞掉手势
    }
    StoreScrollToPage(next);
    return true;
}

void OnStoreGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, [](void*, int direction) { return StoreTurnPage(direction); }, nullptr);
}

// 封面逐张落盘后就地填图：只更新对应行的封面宿主，不重建列表
void ApplyStoreCovers() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body)) {
        return;
    }
    bool queued = false;
    const size_t rows = std::min(shelf.store_books.size(), shelf.store_cover_hosts.size());
    for (size_t i = 0; i < rows; ++i) {
        if (i < shelf.store_cover_pending.size() && shelf.store_cover_pending[i] != 0) {
            continue;
        }
        lv_obj_t* host = shelf.store_cover_hosts[i];
        if (host == nullptr || !lv_obj_is_valid(host)) {
            if (i < shelf.store_cover_pending.size()) {
                shelf.store_cover_pending[i] = 1;
            }
            continue;
        }
        const std::string cached = WereadCoverPath(shelf.store_books[i].book_id);
        if (cached.empty() || access(cached.c_str(), R_OK) != 0) {
            continue;
        }
        BookInfo cover_info;
        cover_info.path = cached;
        shelf.store_covers.push_back(std::make_unique<RasterImage>());
        EnqueueListCoverFill(cover_info, kStoreCoverW - 12, kStoreCoverH - 12, host, shelf.store_covers.back().get());
        shelf.store_cover_pending[i] = 1;
        queued = true;
    }
    if (shelf.store_detail != nullptr && lv_obj_is_valid(shelf.store_detail) &&
        shelf.store_detail_cover != nullptr && lv_obj_is_valid(shelf.store_detail_cover) &&
        !shelf.store_detail_cover_id.empty() && !shelf.store_detail_cover_filled &&
        lv_obj_get_child_by_type(shelf.store_detail_cover, 0, &lv_image_class) == nullptr) {
        const std::string cached = WereadCoverPath(shelf.store_detail_cover_id);
        if (!cached.empty() && access(cached.c_str(), R_OK) == 0) {
            BookInfo cover_info;
            cover_info.path = cached;
            shelf.store_covers.push_back(std::make_unique<RasterImage>());
            EnqueueListCoverFill(cover_info, 164 - 12, 228 - 12, shelf.store_detail_cover,
                                 shelf.store_covers.back().get());
            shelf.store_detail_cover_filled = true;
            queued = true;
        }
    }
    if (queued) {
        DeferBookDetails(ScheduleListCoverFill, CancelListCoverFill);
    }
}

void OnStoreMoreClicked(lv_event_t*) {
    OpenStoreMoreSheet();
}

void ShowStoreEmpty(const std::string& message, bool retry) {
    auto& shelf = Book_State().shelf;
    if (shelf.store_status == nullptr || !lv_obj_is_valid(shelf.store_status)) {
        return;
    }
    lv_obj_clear_flag(shelf.store_status, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(shelf.store_status, message.c_str());
    if (shelf.store_progress_track != nullptr && lv_obj_is_valid(shelf.store_progress_track)) {
        lv_obj_add_flag(shelf.store_progress_track, LV_OBJ_FLAG_HIDDEN);
    }
    if (retry && shelf.store_overlay != nullptr && lv_obj_is_valid(shelf.store_overlay)) {
        if (s_store_retry_btn != nullptr && lv_obj_is_valid(s_store_retry_btn)) {
            lv_obj_delete(s_store_retry_btn);
        }
        s_store_retry_btn = MakeButton(shelf.store_overlay, "重试", false, 250, 624, 180, 60, OnStoreRetryClicked);
    }
}

void HideStoreRetry() {
    if (s_store_retry_btn != nullptr && lv_obj_is_valid(s_store_retry_btn)) {
        lv_obj_delete(s_store_retry_btn);
    }
    s_store_retry_btn = nullptr;
}

void OnStoreRetryClicked(lv_event_t*) {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_keyword.empty()) {
        WereadStoreSearchAsync(shelf.store_keyword);
    } else {
        WereadStoreLoadAsync(shelf.store_channel, false);
    }
    RenderStoreList();
}

void OnStoreRowClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    ShowStoreDetail(index);
}

void RenderStoreMetaLine(lv_obj_t* row, const WereadStoreBook& book, lv_coord_t y) {
    const lv_font_t* font = UiFont(UiFontRole::Caption);
    lv_obj_t* line = lv_obj_create(row);
    lv_obj_remove_style_all(line);
    lv_obj_set_pos(line, 106, y);
    lv_obj_set_size(line, 510, font->line_height);
    lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(line, 8, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);

    bool first = true;
    auto add_dot = [&]() {
        if (!first) {
            lv_obj_t* dot = lv_obj_create(line);
            lv_obj_remove_style_all(dot);
            lv_obj_set_size(dot, 3, 3);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        }
        first = false;
    };
    if (book.in_shelf) {
        add_dot();
        lv_obj_t* strong = MakeLabel(line, "已加入书架", UiFontRole::CaptionEmphasis, UiColorForeground());
        (void)strong;
    }
    if (book.rating > 0) {
        add_dot();
        char text[32];
        std::snprintf(text, sizeof(text), "推荐值 %d%%", std::clamp(book.rating / 10, 0, 100));
        MakeLabel(line, text, UiFontRole::Caption, UiColorForeground());
    } else if (!book.free && book.price > 0) {
        add_dot();
        char text[32];
        std::snprintf(text, sizeof(text), "¥%.2f", book.price);
        MakeLabel(line, text, UiFontRole::Caption, UiColorForeground());
    }
    if (book.free) {
        add_dot();
        lv_obj_t* tag = lv_obj_create(line);
        lv_obj_remove_style_all(tag);
        lv_obj_set_size(tag, 56, 26);
        lv_obj_set_style_radius(tag, 7, 0);
        lv_obj_set_style_border_width(tag, 2, 0);
        lv_obj_set_style_border_color(tag, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(tag, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(tag, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(tag, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* tl = MakeLabel(tag, "免费", UiFontRole::Caption, UiColorForeground());
        lv_obj_center(tl);
    }
}

void RenderStoreList() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_body == nullptr || !lv_obj_is_valid(shelf.store_body)) {
        return;
    }
    const WereadStoreSnapshot snap = WereadStoreSnapshotGet();
    shelf.store_books = snap.books;
    RenderStoreChrome();
    UpdateStoreSearchBarText();

    const std::string render_key = snap.mode + "|" + snap.channel + "|" + snap.keyword;
    const bool same_list = render_key == s_store_render_key;
    const lv_coord_t keep_scroll = same_list ? lv_obj_get_scroll_y(shelf.store_body) : 0;
    s_store_render_key = render_key;

    lv_obj_clean(shelf.store_body);
    CancelListCoverFill();
    shelf.store_covers.clear();
    HideStoreRetry();
    const bool searching = !snap.keyword.empty() || !shelf.store_keyword.empty();
    if (snap.books.empty()) {
        if (snap.loading) {
            ShowStoreEmpty(searching ? "正在搜索…" : "正在加载书城…", false);
        } else if (!snap.error.empty()) {
            ShowStoreEmpty(snap.error, true);
        } else if (searching) {
            ShowStoreEmpty("没有找到相关书籍", false);
        } else {
            ShowStoreEmpty("书城暂无内容", true);
        }
        UpdateStoreScrollProgress();
        return;
    }
    if (shelf.store_status != nullptr && lv_obj_is_valid(shelf.store_status)) {
        lv_obj_add_flag(shelf.store_status, LV_OBJ_FLAG_HIDDEN);
    }

    const int rows = static_cast<int>(snap.books.size());
    const int pages = std::max(1, (rows * kStoreRowH + kStorePageH - 1) / kStorePageH);
    const lv_font_t* title_font = UiFont(UiFontRole::Body);
    const lv_font_t* sub_font = UiFont(UiFontRole::Caption);
    const lv_coord_t title_font_lh = title_font->line_height;
    const lv_coord_t sub_font_lh = sub_font->line_height;
    const lv_coord_t y_author = 2 + title_font_lh;
    const lv_coord_t y_desc = y_author + sub_font_lh;
    const lv_coord_t desc_h = sub_font_lh * 2;
    const lv_coord_t y_meta = kStoreRowH - 16 - sub_font_lh;
    shelf.store_cover_hosts.clear();
    shelf.store_cover_pending.clear();
    shelf.store_cover_hosts.reserve(snap.books.size());
    shelf.store_cover_pending.assign(snap.books.size(), 0);

    bool cover_queued = false;
    for (size_t i = 0; i < snap.books.size(); ++i) {
        const auto& book = snap.books[i];
        lv_obj_t* row = lv_obj_create(shelf.store_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, kQuietShelfW, kStoreRowH);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_EVENT_BUBBLE);
        HapticAttachClick(row);
        lv_obj_add_event_cb(row, OnStoreRowClicked, LV_EVENT_SHORT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        lv_obj_t* host = CreateStoreCoverFrame(row, 0, 14, kStoreCoverW, kStoreCoverH, book.title, 9, 4);
        shelf.store_cover_hosts.push_back(host);
        const std::string cached = WereadCoverPath(book.book_id);
        if (!cached.empty() && access(cached.c_str(), R_OK) == 0) {
            BookInfo cover_info;
            cover_info.path = cached;
            shelf.store_covers.push_back(std::make_unique<RasterImage>());
            EnqueueListCoverFill(cover_info, kStoreCoverW - 12, kStoreCoverH - 12, host, shelf.store_covers.back().get());
            shelf.store_cover_pending[i] = 1;
            cover_queued = true;
        }

        lv_obj_t* title = MakeLabel(row, book.title.c_str(), UiFontRole::Body, UiColorForeground());
        lv_obj_set_pos(title, 106, 2);
        lv_obj_set_size(title, 510, title_font_lh);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);

        std::string sub = book.author.empty() ? "微信读书" : book.author;
        if (!book.category.empty()) {
            sub += " · " + book.category;
        }
        lv_obj_t* author = MakeLabel(row, sub.c_str(), UiFontRole::Caption, UiColorForeground());
        lv_obj_set_pos(author, 106, y_author);
        lv_obj_set_size(author, 510, sub_font_lh);
        lv_label_set_long_mode(author, LV_LABEL_LONG_DOT);

        if (!book.intro.empty()) {
            lv_obj_t* intro = MakeLabel(row, book.intro.c_str(), UiFontRole::Caption, UiColorForeground());
            lv_obj_set_pos(intro, 106, y_desc);
            lv_obj_set_size(intro, 510, desc_h);
            lv_label_set_long_mode(intro, LV_LABEL_LONG_DOT);
        }
        RenderStoreMetaLine(row, book, y_meta);

        if (i + 1 < snap.books.size()) {
            lv_obj_t* line = lv_obj_create(row);
            lv_obj_remove_style_all(line);
            lv_obj_set_size(line, 510, 1);
            lv_obj_set_pos(line, 106, kStoreRowH - 1);
            lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
            lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
        }
    }
    const int content_h = pages * kStorePageH;
    const int spacer_h = content_h - rows * kStoreRowH;
    if (spacer_h > 0) {
        lv_obj_t* spacer = lv_obj_create(shelf.store_body);
        lv_obj_remove_style_all(spacer);
        lv_obj_set_size(spacer, kQuietShelfW, spacer_h);
        lv_obj_clear_flag(spacer, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(spacer, LV_OBJ_FLAG_SCROLLABLE);
    }
    if (cover_queued) {
        DeferBookDetails(ScheduleListCoverFill, CancelListCoverFill);
    }
    lv_obj_update_layout(shelf.store_body);
    const int max_page = std::max(0, pages - 1);
    const int target_page = std::clamp(static_cast<int>((keep_scroll + kStorePageH / 2) / kStorePageH), 0, max_page);
    lv_obj_scroll_to_y(shelf.store_body, target_page * kStorePageH, LV_ANIM_OFF);
    UpdateStoreScrollProgress();
}

// 书城全屏页容器：顶部状态栏区域透明（保留状态栏），内容区自状态栏下方铺底色
lv_obj_t* CreateStorePageBase(lv_obj_t* parent) {
    const lv_coord_t status_h = ScreenStatusBarHeight();
    lv_obj_t* page = lv_obj_create(parent);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* bg = lv_obj_create(page);
    lv_obj_remove_style_all(bg);
    lv_obj_set_pos(bg, 0, status_h);
    lv_obj_set_size(bg, LV_HOR_RES, LV_VER_RES - status_h);
    lv_obj_set_style_bg_color(bg, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bg, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    return page;
}

// 书城子页统一顶栏：返回键 + 标题（字重/字号与书架面包屑一致，44px 行内垂直居中）
lv_obj_t* CreateStoreTopBar(lv_obj_t* parent, const char* text, lv_event_cb_t back_cb) {
    lv_obj_t* back = ScreenCreateBackButton(parent, back_cb);
    lv_obj_set_pos(back, 22, 68);
    lv_obj_set_size(back, 44, 44);
    const lv_font_t* font = UiFont(UiFontRole::TitleEmphasis);
    lv_obj_t* title = MakeLabel(parent, text, UiFontRole::TitleEmphasis, UiColorForeground());
    lv_obj_set_size(title, 520, font->line_height);
    lv_obj_set_pos(title, 74, 68 + (44 - font->line_height) / 2);
    return title;
}

void OpenStorePage() {
    auto& shelf = Book_State().shelf;
    if (shelf.list_scr == nullptr || !lv_obj_is_valid(shelf.list_scr) || shelf.store_open) {
        return;
    }
    CloseOverlays();
    shelf.store_open = true;
    shelf.store_channel = "all";
    shelf.store_keyword.clear();
    shelf.store_books.clear();
    shelf.store_channels.clear();
    shelf.store_rankings.clear();
    shelf.store_categories.clear();
    shelf.store_hot_words.clear();
    shelf.store_detail = nullptr;
    shelf.store_detail_cover = nullptr;
    shelf.store_detail_cover_id.clear();
    shelf.store_detail_cover_filled = false;
    shelf.store_cover_hosts.clear();
    shelf.store_cover_pending.clear();
    shelf.store_detail_index = -1;
    shelf.store_search_overlay = nullptr;
    shelf.store_voice_overlay = nullptr;
    shelf.store_phone_sheet = nullptr;
    shelf.store_more_sheet = nullptr;
    shelf.store_cover_rev_seen = WereadCoverRevision();
    shelf.store_cover_done_seen = WereadCoverDoneRevision();
    shelf.store_channels_rev_seen = 0;
    shelf.store_hot_rev_seen = 0;
    shelf.store_shelf_add_rev_seen = 0;
    s_store_tabs_key.clear();
    s_store_render_key.clear();
    s_store_hot_rev_seen = 0;
    s_store_add_rev_seen = 0;
    s_store_phone_rev_seen = 0;
    s_store_phone_painted_url.clear();

    lv_obj_t* overlay = CreateStorePageBase(shelf.list_scr);
    lv_obj_add_event_cb(overlay, OnStoreOverlayDeleted, LV_EVENT_DELETE, nullptr);
    shelf.weread_overlay = overlay;
    shelf.store_overlay = overlay;

    CreateStoreTopBar(overlay, "书城", OnStoreBackClicked);

    // 搜索条（点击进入搜索页；麦克风直达语音搜索）
    lv_obj_t* search_btn = lv_obj_create(overlay);
    lv_obj_remove_style_all(search_btn);
    lv_obj_set_pos(search_btn, kQuietShelfMx, 128);
    lv_obj_set_size(search_btn, kQuietShelfW, 48);
    lv_obj_set_style_radius(search_btn, 14, 0);
    lv_obj_set_style_border_width(search_btn, 2, 0);
    lv_obj_set_style_border_color(search_btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(search_btn, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(search_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(search_btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(search_btn);
    lv_obj_add_event_cb(search_btn, [](lv_event_t*) { OpenStoreSearchPage(); }, LV_EVENT_CLICKED, nullptr);
    shelf.store_search_btn = search_btn;
    CreateSearchGlyph(search_btn, 16, 14);
    shelf.store_search_label = MakeLabel(search_btn, "搜索书名、作者或说书名", UiFontRole::Caption, UiColorForeground());
    const lv_coord_t hint_lh = UiFont(UiFontRole::Caption)->line_height;
    lv_obj_set_pos(shelf.store_search_label, 48, (48 - hint_lh) / 2);
    lv_obj_set_size(shelf.store_search_label, 480, hint_lh);
    lv_label_set_long_mode(shelf.store_search_label, LV_LABEL_LONG_DOT);
    lv_obj_t* mic = lv_obj_create(overlay);
    lv_obj_remove_style_all(mic);
    lv_obj_set_pos(mic, kQuietShelfMx + kQuietShelfW - 50, 130);
    lv_obj_set_size(mic, 44, 44);
    lv_obj_clear_flag(mic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mic, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(mic);
    lv_obj_add_event_cb(mic, [](lv_event_t*) { OpenStoreVoiceSearch(); }, LV_EVENT_CLICKED, nullptr);
    CreateMicGlyph(mic, 22, 11, 11, UiColorForeground());
    shelf.store_mic_btn = mic;

    lv_obj_t* tabs = lv_obj_create(overlay);
    lv_obj_remove_style_all(tabs);
    lv_obj_set_size(tabs, kQuietShelfW, 40);
    lv_obj_set_pos(tabs, kQuietShelfMx, 190);
    lv_obj_set_style_bg_opa(tabs, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(tabs, 0, 0);
    lv_obj_set_style_pad_column(tabs, 8, 0);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tabs, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(tabs, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(tabs, LV_OBJ_FLAG_CLICKABLE);
    shelf.store_tabs_row = tabs;

    lv_obj_t* body = lv_obj_create(overlay);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, kQuietShelfW, kStorePageH);
    lv_obj_set_pos(body, kQuietShelfMx, 244);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_style_pad_row(body, 0, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    // 关闭 LVGL 自由拖动，改由手势整页翻动（与书架/今日头条一致：单帧跳转，墨水屏不闪）
    lv_obj_clear_flag(body, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC |
                                                      LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_GESTURE_BUBBLE));
    lv_obj_add_flag(body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flag(body, kTouchUiPagedVerticalDrag, true);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(body, OnStoreGesture, LV_EVENT_GESTURE, nullptr);
    shelf.store_body = body;

    shelf.store_status = MakeLabel(overlay, "正在加载书城…", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(shelf.store_status, 40, 560);
    lv_obj_set_size(shelf.store_status, 600, 44);
    lv_obj_set_style_text_align(shelf.store_status, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* track = lv_obj_create(overlay);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, kQuietShelfW, 12);
    lv_obj_set_pos(track, kQuietShelfMx, 1184);
    lv_obj_set_style_border_width(track, 2, 0);
    lv_obj_set_style_border_color(track, UiColorForeground(), 0);
    lv_obj_set_style_radius(track, 6, 0);
    lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* fill = lv_obj_create(track);
    lv_obj_remove_style_all(fill);
    lv_obj_set_size(fill, 0, 8);
    lv_obj_set_pos(fill, 0, 0);
    lv_obj_set_style_radius(fill, 4, 0);
    lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(track, LV_OBJ_FLAG_HIDDEN);
    shelf.store_progress_track = track;
    shelf.store_progress_fill = fill;

    RenderStoreChrome();
    WereadStoreLoadChannelsAsync();
    WereadStoreLoadHotAsync();
    WereadStoreLoadAsync("all", false);
    RenderStoreList();
}

// ---------------------------------------------------------------- 更多频道

void OnStoreMoreChipClicked(lv_event_t* e) {
    const intptr_t code = reinterpret_cast<intptr_t>(lv_event_get_user_data(e));
    auto& shelf = Book_State().shelf;
    std::string id;
    if (code >= 1000) {
        const size_t idx = static_cast<size_t>(code - 1000);
        if (idx < shelf.store_categories.size()) {
            id = shelf.store_categories[idx].id;
        }
    } else {
        const size_t idx = static_cast<size_t>(code);
        if (idx < shelf.store_rankings.size()) {
            id = shelf.store_rankings[idx].id;
        }
    }
    if (!id.empty()) {
        SelectStoreChannel(id);
    }
}

void OnStoreMoreBackdropClicked(lv_event_t* e) {
    auto& shelf = Book_State().shelf;
    if (lv_event_get_target(e) == shelf.store_more_sheet) {
        CloseStoreMoreSheet();
    }
}

void CloseStoreMoreSheet() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_more_sheet != nullptr && lv_obj_is_valid(shelf.store_more_sheet)) {
        lv_obj_delete(shelf.store_more_sheet);
    }
    shelf.store_more_sheet = nullptr;
}

void OpenStoreMoreSheet() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_overlay == nullptr || !lv_obj_is_valid(shelf.store_overlay)) {
        return;
    }
    CloseStoreMoreSheet();
    if (shelf.store_rankings.empty()) {
        shelf.store_rankings = FallbackRankings();
    }
    if (shelf.store_categories.empty()) {
        shelf.store_categories = FallbackCategories();
    }
    lv_obj_t* stage = lv_obj_create(shelf.store_overlay);
    lv_obj_remove_style_all(stage);
    lv_obj_set_size(stage, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(stage, 0, 0);
    lv_obj_set_style_bg_opa(stage, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(stage, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(stage, OnStoreMoreBackdropClicked, LV_EVENT_CLICKED, nullptr);
    shelf.store_more_sheet = stage;

    lv_obj_t* sheet = lv_obj_create(stage);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_pos(sheet, 0, 392);
    lv_obj_set_size(sheet, 680, 860);
    lv_obj_set_style_bg_color(sheet, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(sheet, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(sheet, 2, 0);
    lv_obj_set_style_border_color(sheet, UiColorForeground(), 0);
    lv_obj_set_style_radius(sheet, 28, 0);
    lv_obj_clear_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* grab = lv_obj_create(sheet);
    lv_obj_remove_style_all(grab);
    lv_obj_set_pos(grab, 314, 16);
    lv_obj_set_size(grab, 52, 6);
    lv_obj_set_style_radius(grab, 3, 0);
    lv_obj_set_style_bg_color(grab, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(grab, LV_OPA_COVER, 0);
    lv_obj_clear_flag(grab, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = MakeLabel(sheet, "更多频道", UiFontRole::TitleEmphasis, UiColorForeground());
    lv_obj_set_pos(title, 40, 42);

    lv_obj_t* rank_label = MakeLabel(sheet, "榜单", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(rank_label, 40, 106);
    lv_obj_t* rank_wrap = lv_obj_create(sheet);
    lv_obj_remove_style_all(rank_wrap);
    lv_obj_set_pos(rank_wrap, 40, 138);
    lv_obj_set_size(rank_wrap, 600, 100);
    lv_obj_set_flex_flow(rank_wrap, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(rank_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(rank_wrap, 10, 0);
    lv_obj_set_style_pad_column(rank_wrap, 9, 0);
    lv_obj_clear_flag(rank_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(rank_wrap, LV_OBJ_FLAG_CLICKABLE);
    for (size_t i = 0; i < shelf.store_rankings.size(); ++i) {
        const auto& ch = shelf.store_rankings[i];
        const bool selected = shelf.store_keyword.empty() && shelf.store_channel == ch.id;
        MakeStoreChip(rank_wrap, ch.title.c_str(), selected, OnStoreMoreChipClicked,
                      reinterpret_cast<void*>(static_cast<intptr_t>(i)));
    }

    lv_obj_t* div = lv_obj_create(sheet);
    lv_obj_remove_style_all(div);
    lv_obj_set_pos(div, 40, 250);
    lv_obj_set_size(div, 600, 1);
    lv_obj_set_style_bg_color(div, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
    lv_obj_clear_flag(div, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* cat_label = MakeLabel(sheet, "分类", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(cat_label, 40, 274);
    lv_obj_t* cat_wrap = lv_obj_create(sheet);
    lv_obj_remove_style_all(cat_wrap);
    lv_obj_set_pos(cat_wrap, 40, 306);
    lv_obj_set_size(cat_wrap, 600, 280);
    lv_obj_set_flex_flow(cat_wrap, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(cat_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(cat_wrap, 10, 0);
    lv_obj_set_style_pad_column(cat_wrap, 9, 0);
    lv_obj_clear_flag(cat_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(cat_wrap, LV_OBJ_FLAG_CLICKABLE);
    for (size_t i = 0; i < shelf.store_categories.size(); ++i) {
        const auto& ch = shelf.store_categories[i];
        const bool selected = shelf.store_keyword.empty() && shelf.store_channel == ch.id;
        MakeStoreChip(cat_wrap, ch.title.c_str(), selected, OnStoreMoreChipClicked,
                      reinterpret_cast<void*>(static_cast<intptr_t>(1000 + i)));
    }

    lv_obj_t* note = MakeLabel(sheet,
                               "榜单来自微信读书官方排行榜；分类来自官方分类目录。\n列表由 NAS 按需代理拉取并缓存 5 分钟。",
                               UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(note, 40, 640);
    lv_obj_set_size(note, 600, 80);
    lv_obj_set_style_text_line_space(note, 4, 0);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
}

// ---------------------------------------------------------------- 书城详情

void OnStoreDetailAddClicked(lv_event_t*) {
    auto& shelf = Book_State().shelf;
    const int index = shelf.store_detail_index;
    if (index < 0 || index >= static_cast<int>(shelf.store_books.size())) {
        return;
    }
    const WereadStoreBook book = shelf.store_books[static_cast<size_t>(index)];
    WereadStoreAddToShelfAsync(book.book_id);
    ShowStoreDetail(index);
}

void OnStoreDetailDownloadClicked(lv_event_t*) {
    auto& shelf = Book_State().shelf;
    const int index = shelf.store_detail_index;
    if (index < 0 || index >= static_cast<int>(shelf.store_books.size())) {
        return;
    }
    const WereadStoreBook book = shelf.store_books[static_cast<size_t>(index)];
    if (WereadIsLocal(book.book_id)) {
        ScreenShowToast("已缓存到本机");
        return;
    }
    if (WereadStartDownloadAsync(book.book_id)) {
        ScreenShowToast("开始下载，返回书架查看进度");
        CloseOverlays();
    } else {
        ScreenShowToast("已有下载任务进行中，请稍候");
    }
}

void ShowStoreDetail(int index) {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_overlay == nullptr || !lv_obj_is_valid(shelf.store_overlay) || index < 0 ||
        index >= static_cast<int>(shelf.store_books.size())) {
        return;
    }
    CloseStoreDetail();
    const WereadStoreBook book = shelf.store_books[static_cast<size_t>(index)];
    lv_obj_t* panel = CreateStorePageBase(shelf.store_overlay);
    shelf.store_detail = panel;
    shelf.store_detail_index = index;

    CreateStoreTopBar(panel, "书籍详情", OnStoreDetailBackClicked);

    shelf.store_detail_cover = CreateStoreCoverFrame(panel, 32, 128, 164, 228, book.title, 14, 4);
    shelf.store_detail_cover_id = book.book_id;
    shelf.store_detail_cover_filled = false;
    lv_obj_t* host = shelf.store_detail_cover;
    const std::string cached = WereadCoverPath(book.book_id);
    if (!cached.empty() && access(cached.c_str(), R_OK) == 0) {
        BookInfo cover_info;
        cover_info.path = cached;
        shelf.store_covers.push_back(std::make_unique<RasterImage>());
        EnqueueListCoverFill(cover_info, 164 - 12, 228 - 12, host, shelf.store_covers.back().get());
        shelf.store_detail_cover_filled = true;
        DeferBookDetails(ScheduleListCoverFill, CancelListCoverFill);
    }

    const lv_font_t* title_font = UiFont(UiFontRole::Body);
    const lv_font_t* sub_font = UiFont(UiFontRole::Caption);
    lv_obj_t* title = MakeLabel(panel, book.title.c_str(), UiFontRole::Body, UiColorForeground());
    lv_obj_set_pos(title, 224, 132);
    lv_obj_set_size(title, 424, title_font->line_height * 2 + 6);
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(title, 4, 0);

    lv_obj_t* author = MakeLabel(panel, book.author.empty() ? "微信读书" : book.author.c_str(), UiFontRole::Caption,
                                 UiColorForeground());
    lv_obj_set_pos(author, 224, 132 + title_font->line_height * 2 + 14);
    lv_obj_set_size(author, 424, sub_font->line_height);
    lv_label_set_long_mode(author, LV_LABEL_LONG_DOT);

    char meta[160] = {0};
    int meta_len = 0;
    if (!book.category.empty()) {
        meta_len += std::snprintf(meta + meta_len, sizeof(meta) - meta_len, "%s", book.category.c_str());
    }
    if (book.rating > 0) {
        std::snprintf(meta + meta_len, sizeof(meta) - meta_len, "%s推荐值 %d%%", meta_len > 0 ? " · " : "",
                      std::clamp(book.rating / 10, 0, 100));
    }
    if (meta[0] != '\0') {
        lv_obj_t* metal = MakeLabel(panel, meta, UiFontRole::Caption, UiColorForeground());
        lv_obj_set_pos(metal, 224, 132 + title_font->line_height * 2 + 14 + sub_font->line_height + 6);
        lv_obj_set_size(metal, 424, sub_font->line_height);
        lv_label_set_long_mode(metal, LV_LABEL_LONG_DOT);
    }

    const lv_coord_t tags_y = 132 + title_font->line_height * 2 + 14 + sub_font->line_height * 2 + 18;
    lv_coord_t tag_x = 224;
    auto add_tag = [&](const char* text, bool invert) {
        const lv_coord_t w = ScreenMeasureTextWidth(sub_font, text) + 22;
        lv_obj_t* tag = lv_obj_create(panel);
        lv_obj_remove_style_all(tag);
        lv_obj_set_pos(tag, tag_x, tags_y);
        lv_obj_set_size(tag, w, 30);
        lv_obj_set_style_radius(tag, 8, 0);
        lv_obj_set_style_border_width(tag, 2, 0);
        lv_obj_set_style_border_color(tag, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(tag, invert ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
        lv_obj_clear_flag(tag, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(tag, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* tl = MakeLabel(tag, text, invert ? UiFontRole::CaptionEmphasis : UiFontRole::Caption,
                                 invert ? UiColorBackground() : UiColorForeground());
        lv_obj_center(tl);
        tag_x += w + 8;
    };
    const auto add = WereadShelfAddSnapshotGet();
    const bool busy = add.busy && add.book_id == book.book_id;
    const bool failed = add.failed && add.book_id == book.book_id;
    if (book.in_shelf) {
        add_tag("已加入书架", true);
    }
    if (book.free) {
        add_tag("免费", false);
    }
    if (!book.free && book.price > 0) {
        char price[32];
        std::snprintf(price, sizeof(price), "¥%.2f", book.price);
        add_tag(price, false);
    }

    lv_obj_t* rule = lv_obj_create(panel);
    lv_obj_remove_style_all(rule);
    lv_obj_set_pos(rule, 32, 388);
    lv_obj_set_size(rule, 616, 1);
    lv_obj_set_style_bg_color(rule, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    lv_obj_clear_flag(rule, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* intro_head = MakeLabel(panel, "简介", UiFontRole::CaptionEmphasis, UiColorForeground());
    lv_obj_set_pos(intro_head, 32, 408);
    lv_obj_t* intro = lv_label_create(panel);
    lv_obj_remove_style_all(intro);
    lv_obj_set_style_text_font(intro, sub_font, 0);
    lv_obj_set_style_text_color(intro, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(intro, 6, 0);
    lv_obj_set_pos(intro, 32, 446);
    lv_obj_set_size(intro, 616, 500);
    lv_label_set_long_mode(intro, LV_LABEL_LONG_DOT);
    lv_label_set_text(intro, book.intro.empty() ? "暂无简介" : book.intro.c_str());
    lv_obj_clear_flag(intro, LV_OBJ_FLAG_CLICKABLE);

    std::string hint;
    if (busy) {
        hint = "正在同步到微信读书书架…";
    } else if (failed) {
        hint = add.error.empty() ? "加入书架失败，请重试" : add.error;
    } else if (book.in_shelf) {
        hint = "已同步到微信读书书架，下载后可在本机离线阅读";
    } else {
        hint = "加入后同步到你的微信读书书架";
    }
    lv_obj_t* hint_label = MakeLabel(panel, hint.c_str(), UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(hint_label, 32, 956);
    lv_obj_set_size(hint_label, 616, sub_font->line_height);
    lv_obj_set_style_text_align(hint_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(hint_label, LV_LABEL_LONG_DOT);

    const WereadTransferSnapshot ts = WereadTransferSnapshotGet();
    const bool transferring = ts.book_id == book.book_id &&
                              (ts.state == WereadTransferState::kPreparing || ts.state == WereadTransferState::kDownloading ||
                               ts.state == WereadTransferState::kPaused);
    const bool local = WereadIsLocal(book.book_id);
    if (!book.in_shelf) {
        if (busy) {
            MakeButton(panel, "正在加入…", true, 32, 1020, 616, 72, nullptr);
        } else {
            MakeButton(panel, "加入书架", true, 32, 1020, 616, 72, OnStoreDetailAddClicked);
        }
    } else if (local) {
        MakeButton(panel, "已缓存到本机", false, 32, 1020, 616, 72, nullptr);
    } else if (transferring) {
        MakeButton(panel, ts.state == WereadTransferState::kPaused ? "已暂停，返回书架继续" : "正在下载…", false, 32, 1020,
                   616, 72, nullptr);
    } else {
        MakeButton(panel, "下载到本机", true, 32, 1020, 616, 72, OnStoreDetailDownloadClicked);
    }
    MakeButton(panel, "返回", false, 32, 1106, 616, 56, OnStoreDetailBackClicked);
}

void CloseStoreDetail() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_detail != nullptr && lv_obj_is_valid(shelf.store_detail)) {
        lv_obj_delete(shelf.store_detail);
    }
    shelf.store_detail = nullptr;
    shelf.store_detail_cover = nullptr;
    shelf.store_detail_cover_id.clear();
    shelf.store_detail_cover_filled = false;
    shelf.store_detail_index = -1;
}

// ---------------------------------------------------------------- 搜索页

const std::vector<std::string>& HotWordsForDisplay() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_hot_words.empty()) {
        return shelf.store_hot_words;
    }
    static const std::vector<std::string> kFallback = FallbackHotWords();
    return kFallback;
}

void OnHotWordClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    const auto& words = HotWordsForDisplay();
    if (index < 0 || index >= static_cast<int>(words.size())) {
        return;
    }
    const std::string kw = words[static_cast<size_t>(index)];
    auto& shelf = Book_State().shelf;
    CloseStoreSearchPage();
    shelf.store_keyword = kw;
    AddRecentSearch(kw);
    WereadStoreSearchAsync(kw);
    RenderStoreChrome();
    RenderStoreList();
}

void OnRecentRowClicked(lv_event_t* e) {
    auto& shelf = Book_State().shelf;
    if (lv_event_get_target(e) != static_cast<lv_obj_t*>(lv_event_get_current_target(e))) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index < 0 || index >= static_cast<int>(s_recent_searches.size())) {
        return;
    }
    const std::string kw = s_recent_searches[static_cast<size_t>(index)];
    CloseStoreSearchPage();
    shelf.store_keyword = kw;
    AddRecentSearch(kw);
    WereadStoreSearchAsync(kw);
    RenderStoreChrome();
    RenderStoreList();
}

void OnRecentRemoveClicked(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index >= 0 && index < static_cast<int>(s_recent_searches.size())) {
        RemoveRecentSearch(s_recent_searches[static_cast<size_t>(index)]);
    }
}

void RenderStoreHot() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_hot_wrap == nullptr || !lv_obj_is_valid(shelf.store_hot_wrap)) {
        return;
    }
    s_hot_words_shown = HotWordsForDisplay();
    lv_obj_clean(shelf.store_hot_wrap);
    for (size_t i = 0; i < s_hot_words_shown.size(); ++i) {
        const std::string& word = s_hot_words_shown[i];
        const lv_font_t* font = UiFont(UiFontRole::Caption);
        const lv_coord_t w = ScreenMeasureTextWidth(font, word.c_str()) + 30;
        lv_obj_t* chip = lv_obj_create(shelf.store_hot_wrap);
        lv_obj_remove_style_all(chip);
        lv_obj_set_size(chip, w, 36);
        lv_obj_set_style_radius(chip, 18, 0);
        lv_obj_set_style_border_width(chip, 2, 0);
        lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(chip);
        lv_obj_add_event_cb(chip, OnHotWordClicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_t* label = MakeLabel(chip, word.c_str(), UiFontRole::Caption, UiColorForeground());
        lv_obj_center(label);
    }
}

void RenderStoreRecent() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_recent_wrap == nullptr || !lv_obj_is_valid(shelf.store_recent_wrap)) {
        return;
    }
    LoadRecentSearches();
    lv_obj_clean(shelf.store_recent_wrap);
    const lv_font_t* font = UiFont(UiFontRole::Caption);
    const int show = std::min<int>(4, static_cast<int>(s_recent_searches.size()));
    for (int i = 0; i < show; ++i) {
        const std::string& kw = s_recent_searches[static_cast<size_t>(i)];
        lv_obj_t* row = lv_obj_create(shelf.store_recent_wrap);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, kQuietShelfW, 56);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, OnRecentRowClicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        CreateClockGlyph(row, 8, 18);
        lv_obj_t* label = MakeLabel(row, kw.c_str(), UiFontRole::Caption, UiColorForeground());
        lv_obj_set_pos(label, 41, 0);
        lv_obj_set_height(label, 56);
        lv_obj_set_width(label, 500);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_t* remove = lv_obj_create(row);
        lv_obj_remove_style_all(remove);
        lv_obj_set_pos(remove, 566, 0);
        lv_obj_set_size(remove, 42, 56);
        lv_obj_clear_flag(remove, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(remove, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(remove);
        lv_obj_add_event_cb(remove, OnRecentRemoveClicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_t* x = MakeLabel(remove, "×", UiFontRole::Caption, UiColorForeground());
        lv_obj_center(x);
        if (i + 1 < show) {
            lv_obj_t* line = lv_obj_create(row);
            lv_obj_remove_style_all(line);
            lv_obj_set_pos(line, 41, 55);
            lv_obj_set_size(line, kQuietShelfW - 49, 1);
            lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
            lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
        }
    }
}

void CloseStoreSearchPage() {
    auto& shelf = Book_State().shelf;
    s_store_search_page.Cancel();
    if (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) {
        lv_obj_delete(shelf.store_search_overlay);
    }
    shelf.store_search_overlay = nullptr;
    shelf.store_hot_wrap = nullptr;
    shelf.store_recent_wrap = nullptr;
}

bool CanEditStoreSearch(bool) {
    return true;
}

void OnStoreSearchPageApply(const char* query) {
    auto& shelf = Book_State().shelf;
    const std::string kw = query != nullptr ? query : "";
    if (kw.empty()) {
        CloseStoreSearchPage();
        shelf.store_keyword.clear();
        WereadStoreLoadAsync(shelf.store_channel, false);
        RenderStoreChrome();
        RenderStoreList();
        return;
    }
    CloseStoreSearchPage();
    shelf.store_keyword = kw;
    AddRecentSearch(kw);
    WereadStoreSearchAsync(kw);
    RenderStoreChrome();
    RenderStoreList();
}

void OnStoreSearchBackClicked(lv_event_t*) {
    if (s_store_search_page.IsEditing()) {
        s_store_search_page.Cancel();
        return;
    }
    CloseStoreSearchPage();
}

void OnStoreRecentClearClicked(lv_event_t*) {
    ClearRecentSearches();
}

void OpenStoreSearchPage() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_overlay == nullptr || !lv_obj_is_valid(shelf.store_overlay) ||
        (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay))) {
        return;
    }
    CloseStoreVoiceOverlay();
    LoadRecentSearches();

    lv_obj_t* overlay = CreateStorePageBase(shelf.store_overlay);
    lv_obj_add_event_cb(overlay, [](lv_event_t* event) {
        auto& s = Book_State().shelf;
        if (lv_event_get_target(event) == s.store_search_overlay) {
            s.store_search_overlay = nullptr;
            s.store_hot_wrap = nullptr;
            s.store_recent_wrap = nullptr;
            s_store_search_page.Detach();
        }
    }, LV_EVENT_DELETE, nullptr);
    shelf.store_search_overlay = overlay;

    lv_obj_t* back = ScreenCreateBackButton(overlay, OnStoreSearchBackClicked);
    lv_obj_set_pos(back, 22, 68);
    lv_obj_set_size(back, 44, 44);

    lv_obj_t* field = s_store_search_page.Create(overlay, 510, UiFont(UiFontRole::Caption),
                                                 "搜索书名、作者或说书名", shelf.store_keyword.c_str(),
                                                 OnStoreSearchPageApply, CanEditStoreSearch, 60, nullptr);
    lv_obj_set_pos(field, 78, 70);
    lv_obj_set_size(field, 510, 46);
    lv_obj_set_style_radius(field, 14, 0);
    lv_obj_set_style_border_width(field, 2, 0);
    lv_obj_set_style_pad_hor(field, 12, 0);
    lv_obj_set_style_pad_ver(field, 0, 0);
    lv_obj_set_style_pad_column(field, 10, 0);
    if (auto* input = lv_obj_get_child_by_type(field, 0, &lv_textarea_class)) {
        lv_obj_set_height(input, UiFont(UiFontRole::Caption)->line_height);
    }

    lv_obj_t* mic = lv_obj_create(overlay);
    lv_obj_remove_style_all(mic);
    lv_obj_set_pos(mic, 596, 70);
    lv_obj_set_size(mic, 48, 46);
    lv_obj_set_style_radius(mic, 14, 0);
    lv_obj_set_style_border_width(mic, 2, 0);
    lv_obj_set_style_border_color(mic, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(mic, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(mic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mic, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(mic);
    lv_obj_add_event_cb(mic, [](lv_event_t*) { OpenStoreVoiceSearch(); }, LV_EVENT_CLICKED, nullptr);
    CreateMicGlyph(mic, 22, 13, 12, UiColorForeground());

    lv_obj_t* tip = MakeLabel(overlay, "点右侧麦克风直接说出书名，不用打字", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(tip, 40, 128);

    lv_obj_t* hot_label = MakeLabel(overlay, "热门搜索", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(hot_label, 40, 186);
    lv_obj_t* hot_wrap = lv_obj_create(overlay);
    lv_obj_remove_style_all(hot_wrap);
    lv_obj_set_pos(hot_wrap, 40, 220);
    lv_obj_set_size(hot_wrap, 600, 190);
    lv_obj_set_flex_flow(hot_wrap, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(hot_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(hot_wrap, 10, 0);
    lv_obj_set_style_pad_column(hot_wrap, 9, 0);
    lv_obj_clear_flag(hot_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(hot_wrap, LV_OBJ_FLAG_CLICKABLE);
    shelf.store_hot_wrap = hot_wrap;

    lv_obj_t* recent_label = MakeLabel(overlay, "最近搜索", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(recent_label, 40, 430);
    lv_obj_t* clear_btn = lv_obj_create(overlay);
    lv_obj_remove_style_all(clear_btn);
    lv_obj_set_pos(clear_btn, 548, 420);
    lv_obj_set_size(clear_btn, 92, 40);
    lv_obj_clear_flag(clear_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(clear_btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(clear_btn);
    lv_obj_add_event_cb(clear_btn, OnStoreRecentClearClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* cl = MakeLabel(clear_btn, "清空", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_style_text_align(cl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_size(cl, 92, 40);
    lv_obj_set_pos(cl, 0, 0);

    lv_obj_t* recent_wrap = lv_obj_create(overlay);
    lv_obj_remove_style_all(recent_wrap);
    lv_obj_set_pos(recent_wrap, 32, 462);
    lv_obj_set_size(recent_wrap, kQuietShelfW, 224);
    lv_obj_set_flex_flow(recent_wrap, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(recent_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(recent_wrap, 0, 0);
    lv_obj_set_style_pad_row(recent_wrap, 0, 0);
    lv_obj_clear_flag(recent_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(recent_wrap, LV_OBJ_FLAG_CLICKABLE);
    shelf.store_recent_wrap = recent_wrap;

    lv_obj_t* card = lv_obj_create(overlay);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, 32, 1016);
    lv_obj_set_size(card, kQuietShelfW, 104);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(card);
    lv_obj_add_event_cb(card, [](lv_event_t*) { OpenStorePhoneSheet(); }, LV_EVENT_CLICKED, nullptr);
    CreateQrGlyph(card, 22, 24, 56);
    lv_obj_t* pt = MakeLabel(card, "用手机搜索并加入书架", UiFontRole::CaptionEmphasis, UiColorForeground());
    lv_obj_set_pos(pt, 96, 26);
    lv_obj_t* ps = MakeLabel(card, "扫码在手机上输入，加入后本机同步", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(ps, 96, 56);
    CreateChevronGlyph(card, 584, 45, UiColorForeground());

    RenderStoreHot();
    RenderStoreRecent();
    WereadStoreLoadHotAsync();
}

// ---------------------------------------------------------------- 手机扫码

void OnStorePhoneCloseClicked(lv_event_t*) {
    CloseStorePhoneSheet();
}

void CloseStorePhoneSheet() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_phone_sheet != nullptr && lv_obj_is_valid(shelf.store_phone_sheet)) {
        lv_obj_delete(shelf.store_phone_sheet);
    }
    shelf.store_phone_sheet = nullptr;
    shelf.store_phone_qr = nullptr;
    shelf.store_phone_hint = nullptr;
    shelf.store_phone_url = nullptr;
    s_store_phone_painted_url.clear();
}

void OnStorePhoneBackdropClicked(lv_event_t* e) {
    auto& shelf = Book_State().shelf;
    if (lv_event_get_target(e) == shelf.store_phone_sheet) {
        CloseStorePhoneSheet();
    }
}

void OpenStorePhoneSheet() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_overlay == nullptr || !lv_obj_is_valid(shelf.store_overlay) ||
        (shelf.store_phone_sheet != nullptr && lv_obj_is_valid(shelf.store_phone_sheet))) {
        return;
    }
    s_store_phone_painted_url.clear();
    lv_obj_t* stage = lv_obj_create(shelf.store_overlay);
    lv_obj_remove_style_all(stage);
    lv_obj_set_size(stage, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(stage, 0, 0);
    lv_obj_set_style_bg_opa(stage, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(stage, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(stage, OnStorePhoneBackdropClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(stage, [](lv_event_t* event) {
        auto& s = Book_State().shelf;
        if (lv_event_get_target(event) == s.store_phone_sheet) {
            s.store_phone_sheet = nullptr;
            s.store_phone_qr = nullptr;
            s.store_phone_hint = nullptr;
            s.store_phone_url = nullptr;
            s_store_phone_painted_url.clear();
        }
    }, LV_EVENT_DELETE, nullptr);
    shelf.store_phone_sheet = stage;

    lv_obj_t* sheet = lv_obj_create(stage);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_pos(sheet, 0, 384);
    lv_obj_set_size(sheet, 680, 860);
    lv_obj_set_style_bg_color(sheet, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(sheet, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(sheet, 2, 0);
    lv_obj_set_style_border_color(sheet, UiColorForeground(), 0);
    lv_obj_set_style_radius(sheet, 28, 0);
    lv_obj_clear_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* grab = lv_obj_create(sheet);
    lv_obj_remove_style_all(grab);
    lv_obj_set_pos(grab, 314, 16);
    lv_obj_set_size(grab, 52, 6);
    lv_obj_set_style_radius(grab, 3, 0);
    lv_obj_set_style_bg_color(grab, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(grab, LV_OPA_COVER, 0);
    lv_obj_clear_flag(grab, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = MakeLabel(sheet, "用手机搜索", UiFontRole::TitleEmphasis, UiColorForeground());
    lv_obj_set_pos(title, 40, 42);
    lv_obj_t* sub = MakeLabel(sheet, "手机扫码打开 NAS 书城网页，用手机输入法搜中文，加入书架后本机同步。",
                              UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(sub, 40, 86);
    lv_obj_set_size(sub, 600, 64);
    lv_obj_set_style_text_line_space(sub, 4, 0);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_WRAP);

    shelf.store_phone_hint = MakeLabel(sheet, "正在生成二维码…", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(shelf.store_phone_hint, 40, 300);
    lv_obj_set_size(shelf.store_phone_hint, 600, 44);
    lv_obj_set_style_text_align(shelf.store_phone_hint, LV_TEXT_ALIGN_CENTER, 0);

    shelf.store_phone_url = MakeLabel(sheet, "", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(shelf.store_phone_url, 40, 508);
    lv_obj_set_size(shelf.store_phone_url, 600, 64);
    lv_obj_set_style_text_align(shelf.store_phone_url, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(shelf.store_phone_url, 2, 0);
    lv_label_set_long_mode(shelf.store_phone_url, LV_LABEL_LONG_WRAP);

    lv_obj_t* steps = lv_obj_create(sheet);
    lv_obj_remove_style_all(steps);
    lv_obj_set_pos(steps, 80, 586);
    lv_obj_set_size(steps, 520, 140);
    lv_obj_set_flex_flow(steps, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(steps, 10, 0);
    lv_obj_clear_flag(steps, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(steps, LV_OBJ_FLAG_CLICKABLE);
    const char* step_texts[3] = {"手机扫码或浏览器打开上面的地址", "搜索书名、作者，点「加入书架」",
                                 "回到本机微信读书 Tab，点「同步」"};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* row = lv_obj_create(steps);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 520, 32);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* num = lv_obj_create(row);
        lv_obj_remove_style_all(num);
        lv_obj_set_pos(num, 0, 2);
        lv_obj_set_size(num, 26, 26);
        lv_obj_set_style_radius(num, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(num, 2, 0);
        lv_obj_set_style_border_color(num, UiColorForeground(), 0);
        lv_obj_clear_flag(num, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(num, LV_OBJ_FLAG_CLICKABLE);
        char nbuf[4];
        std::snprintf(nbuf, sizeof(nbuf), "%d", i + 1);
        lv_obj_t* nl = MakeLabel(num, nbuf, UiFontRole::Caption, UiColorForeground());
        lv_obj_center(nl);
        lv_obj_t* sl = MakeLabel(row, step_texts[i], UiFontRole::Caption, UiColorForeground());
        lv_obj_set_pos(sl, 38, 0);
        lv_obj_set_height(sl, 32);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        lv_obj_set_size(sl, 482, 32);
    }

    MakeButton(sheet, "关闭", false, 40, 728, 600, 58, OnStorePhoneCloseClicked);

    s_store_phone_rev_seen = WereadStorePhoneQrRevision();
    WereadStoreRequestPhoneQrAsync();
    UpdateStorePhoneQr();
}

void UpdateStorePhoneQr() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_phone_sheet == nullptr || !lv_obj_is_valid(shelf.store_phone_sheet)) {
        return;
    }
    const uint32_t rev = WereadStorePhoneQrRevision();
    const WereadPhoneQrSnapshot snap = WereadStorePhoneQrSnapshotGet();
    if (rev == s_store_phone_rev_seen && snap.url.empty() && snap.error.empty()) {
        return;
    }
    s_store_phone_rev_seen = rev;
    if (!snap.error.empty() && snap.url.empty()) {
        if (shelf.store_phone_hint != nullptr && lv_obj_is_valid(shelf.store_phone_hint)) {
            lv_label_set_text(shelf.store_phone_hint, snap.error.c_str());
            lv_obj_clear_flag(shelf.store_phone_hint, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (snap.url.empty()) {
        return;
    }
    if (shelf.store_phone_url != nullptr && lv_obj_is_valid(shelf.store_phone_url)) {
        lv_label_set_text(shelf.store_phone_url, snap.url.c_str());
    }
    if (s_store_phone_painted_url == snap.url) {
        return;
    }
    s_store_phone_painted_url = snap.url;
    if (shelf.store_phone_hint != nullptr && lv_obj_is_valid(shelf.store_phone_hint)) {
        lv_obj_add_flag(shelf.store_phone_hint, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_t* sheet = lv_obj_get_parent(shelf.store_phone_url != nullptr && lv_obj_is_valid(shelf.store_phone_url)
                                            ? shelf.store_phone_url
                                            : shelf.store_phone_sheet);
    if (sheet == nullptr) {
        return;
    }
    if (shelf.store_phone_qr == nullptr || !lv_obj_is_valid(shelf.store_phone_qr)) {
        shelf.store_phone_qr = UiCreateQrCode(sheet, 238);
        lv_obj_t* frame = lv_obj_get_parent(shelf.store_phone_qr);
        lv_obj_set_pos(frame, 216, 222);
    }
    UiPaintQrCode(shelf.store_phone_qr, snap.url.c_str());
}

// ---------------------------------------------------------------- 语音搜索

void OnVoiceCancelClicked(lv_event_t*) {
    CloseStoreVoiceOverlay();
}

void CloseStoreVoiceOverlay() {
    auto& shelf = Book_State().shelf;
    WereadVoiceCancel();
    if (shelf.store_voice_overlay != nullptr && lv_obj_is_valid(shelf.store_voice_overlay)) {
        lv_obj_delete(shelf.store_voice_overlay);
    }
    shelf.store_voice_overlay = nullptr;
    shelf.store_voice_title = nullptr;
    shelf.store_voice_done_btn = nullptr;
}

void OnVoiceDoneClicked(lv_event_t*) {
    WereadVoiceStop();
    auto& shelf = Book_State().shelf;
    if (shelf.store_voice_done_btn != nullptr && lv_obj_is_valid(shelf.store_voice_done_btn)) {
        lv_obj_clear_flag(shelf.store_voice_done_btn, LV_OBJ_FLAG_CLICKABLE);
        if (auto* lbl = lv_obj_get_child_by_type(shelf.store_voice_done_btn, 0, &lv_label_class)) {
            lv_label_set_text(lbl, "正在识别…");
        }
    }
    if (shelf.store_voice_title != nullptr && lv_obj_is_valid(shelf.store_voice_title)) {
        lv_label_set_text(shelf.store_voice_title, "正在识别…");
    }
}

void OpenStoreVoiceSearch() {
    auto& shelf = Book_State().shelf;
    if (!shelf.store_open || shelf.store_overlay == nullptr || !lv_obj_is_valid(shelf.store_overlay) ||
        (shelf.store_voice_overlay != nullptr && lv_obj_is_valid(shelf.store_voice_overlay))) {
        return;
    }
    if (s_store_search_page.IsEditing()) {
        s_store_search_page.Cancel();
    }
    if (!WereadVoiceStart()) {
        ScreenShowToast("无法开始录音，请稍后再试");
        return;
    }
    lv_obj_t* overlay = CreateStorePageBase(shelf.store_overlay);
    lv_obj_add_event_cb(overlay, [](lv_event_t* event) {
        auto& s = Book_State().shelf;
        if (lv_event_get_target(event) == s.store_voice_overlay) {
            WereadVoiceCancel();
            s.store_voice_overlay = nullptr;
            s.store_voice_title = nullptr;
            s.store_voice_done_btn = nullptr;
        }
    }, LV_EVENT_DELETE, nullptr);
    shelf.store_voice_overlay = overlay;

    CreateStoreTopBar(overlay, "语音搜索", OnVoiceCancelClicked);

    lv_obj_t* outer = lv_obj_create(overlay);
    lv_obj_remove_style_all(outer);
    lv_obj_set_pos(outer, 252, 356);
    lv_obj_set_size(outer, 176, 176);
    lv_obj_set_style_radius(outer, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(outer, 2, 0);
    lv_obj_set_style_border_color(outer, UiColorForeground(), 0);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(outer, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* core = lv_obj_create(overlay);
    lv_obj_remove_style_all(core);
    lv_obj_set_pos(core, 292, 396);
    lv_obj_set_size(core, 96, 96);
    lv_obj_set_style_radius(core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(core, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(core, LV_OPA_COVER, 0);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_CLICKABLE);
    CreateMicGlyph(core, 42, 27, 24, UiColorBackground());

    shelf.store_voice_title = MakeLabel(overlay, "正在聆听…", UiFontRole::Body, UiColorForeground());
    lv_obj_set_pos(shelf.store_voice_title, 0, 610);
    lv_obj_set_size(shelf.store_voice_title, 680, 40);
    lv_obj_set_style_text_align(shelf.store_voice_title, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* sub = MakeLabel(overlay, "请说出书名或作者，例如「三体 刘慈欣」", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(sub, 0, 664);
    lv_obj_set_size(sub, 680, 32);
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);

    static const lv_coord_t kBars[] = {14, 22, 34, 46, 30, 52, 38, 26, 16};
    lv_obj_t* wave = lv_obj_create(overlay);
    lv_obj_remove_style_all(wave);
    lv_obj_set_pos(wave, 0, 736);
    lv_obj_set_size(wave, 680, 56);
    lv_obj_set_flex_flow(wave, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wave, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(wave, 8, 0);
    lv_obj_clear_flag(wave, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(wave, LV_OBJ_FLAG_CLICKABLE);
    for (lv_coord_t h : kBars) {
        lv_obj_t* bar = lv_obj_create(wave);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 4, h);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t* foot = MakeLabel(overlay, "语音经 NAS 识别为中文后自动填入搜索框", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_pos(foot, 40, 1008);
    lv_obj_set_size(foot, 600, 32);
    lv_obj_set_style_text_align(foot, LV_TEXT_ALIGN_CENTER, 0);

    shelf.store_voice_done_btn = MakeButton(overlay, "说完了", true, 32, 1056, 616, 64, OnVoiceDoneClicked);
    MakeButton(overlay, "取消", false, 32, 1132, 616, 50, OnVoiceCancelClicked);
}

void UpdateStoreVoiceOverlay() {
    auto& shelf = Book_State().shelf;
    if (shelf.store_voice_overlay == nullptr || !lv_obj_is_valid(shelf.store_voice_overlay)) {
        return;
    }
    const WereadVoiceState state = WereadVoiceGetState();
    if (state == WereadVoiceState::kRecognizing && shelf.store_voice_title != nullptr &&
        lv_obj_is_valid(shelf.store_voice_title)) {
        lv_label_set_text(shelf.store_voice_title, "正在识别…");
        if (shelf.store_voice_done_btn != nullptr && lv_obj_is_valid(shelf.store_voice_done_btn)) {
            lv_obj_clear_flag(shelf.store_voice_done_btn, LV_OBJ_FLAG_CLICKABLE);
            if (auto* lbl = lv_obj_get_child_by_type(shelf.store_voice_done_btn, 0, &lv_label_class)) {
                lv_label_set_text(lbl, "正在识别…");
            }
        }
    }
    WereadVoiceOutcome outcome;
    if (!WereadVoicePoll(&outcome)) {
        return;
    }
    const bool ok = outcome.ok;
    const std::string keyword = outcome.keyword;
    const std::string error = outcome.error;
    CloseStoreVoiceOverlay();
    if (!ok) {
        ScreenShowToast(error.empty() ? "没听清，请再说一次" : error.c_str());
        return;
    }
    if (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) {
        CloseStoreSearchPage();
    }
    shelf.store_keyword = keyword;
    AddRecentSearch(keyword);
    WereadStoreSearchAsync(keyword);
    RenderStoreChrome();
    RenderStoreList();
}

// ---------------------------------------------------------------- 书城清理

void OnStoreOverlayDeleted(lv_event_t*) {
    auto& shelf = Book_State().shelf;
    WereadVoiceCancel();
    s_store_search_page.Cancel();
    s_store_search_page.Detach();
    CancelListCoverFill();
    shelf.store_covers.clear();
    shelf.store_books.clear();
    shelf.store_channels.clear();
    shelf.store_rankings.clear();
    shelf.store_categories.clear();
    shelf.store_hot_words.clear();
    shelf.store_overlay = nullptr;
    shelf.store_body = nullptr;
    shelf.store_status = nullptr;
    shelf.store_tabs_row = nullptr;
    shelf.store_progress_track = nullptr;
    shelf.store_progress_fill = nullptr;
    shelf.store_detail = nullptr;
    shelf.store_detail_cover = nullptr;
    shelf.store_detail_cover_id.clear();
    shelf.store_detail_cover_filled = false;
    shelf.store_detail_index = -1;
    shelf.store_cover_hosts.clear();
    shelf.store_cover_pending.clear();
    shelf.store_search_btn = nullptr;
    shelf.store_search_label = nullptr;
    shelf.store_mic_btn = nullptr;
    shelf.store_search_overlay = nullptr;
    shelf.store_hot_wrap = nullptr;
    shelf.store_recent_wrap = nullptr;
    shelf.store_voice_overlay = nullptr;
    shelf.store_voice_title = nullptr;
    shelf.store_voice_done_btn = nullptr;
    shelf.store_phone_sheet = nullptr;
    shelf.store_phone_qr = nullptr;
    shelf.store_phone_hint = nullptr;
    shelf.store_phone_url = nullptr;
    shelf.store_more_sheet = nullptr;
    shelf.store_open = false;
    shelf.store_keyword.clear();
    s_store_tabs_key.clear();
    s_store_render_key.clear();
    s_store_phone_painted_url.clear();
}

void OnStoreBackClicked(lv_event_t*) {
    CloseOverlays();
}

void OnStoreDetailBackClicked(lv_event_t*) {
    CloseStoreDetail();
}

bool StorePrevPage() {
    return StoreTurnPage(-1);
}

void StoreNextPage() {
    StoreTurnPage(1);
}

}  // namespace

// ================================================================ 对外接口

bool WereadUiOverlayActive() {
    auto& shelf = Book_State().shelf;
    return MpUiOverlayActive() ||
           (shelf.store_phone_sheet != nullptr && lv_obj_is_valid(shelf.store_phone_sheet)) ||
           (shelf.store_voice_overlay != nullptr && lv_obj_is_valid(shelf.store_voice_overlay)) ||
           (shelf.store_more_sheet != nullptr && lv_obj_is_valid(shelf.store_more_sheet)) ||
           (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) ||
           (shelf.store_detail != nullptr && lv_obj_is_valid(shelf.store_detail)) ||
           (shelf.weread_sheet != nullptr && lv_obj_is_valid(shelf.weread_sheet)) ||
           (shelf.weread_overlay != nullptr && lv_obj_is_valid(shelf.weread_overlay)) ||
           (s_login_overlay != nullptr && lv_obj_is_valid(s_login_overlay)) ||
           (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup));
}

bool WereadUiCloseOverlay() {
    auto& shelf = Book_State().shelf;
    if (MpUiOverlayActive()) {
        return MpUiCloseOverlay();
    }
    if (shelf.store_phone_sheet != nullptr && lv_obj_is_valid(shelf.store_phone_sheet)) {
        CloseStorePhoneSheet();
        return true;
    }
    if (shelf.store_voice_overlay != nullptr && lv_obj_is_valid(shelf.store_voice_overlay)) {
        CloseStoreVoiceOverlay();
        return true;
    }
    if (shelf.store_more_sheet != nullptr && lv_obj_is_valid(shelf.store_more_sheet)) {
        CloseStoreMoreSheet();
        return true;
    }
    if (shelf.store_detail != nullptr && lv_obj_is_valid(shelf.store_detail)) {
        CloseStoreDetail();
        return true;
    }
    if (shelf.store_search_overlay != nullptr && lv_obj_is_valid(shelf.store_search_overlay)) {
        if (s_store_search_page.IsEditing()) {
            s_store_search_page.Cancel();
            return true;
        }
        CloseStoreSearchPage();
        return true;
    }
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
        return true;
    }
    if ((shelf.weread_sheet != nullptr && lv_obj_is_valid(shelf.weread_sheet)) ||
        (shelf.weread_overlay != nullptr && lv_obj_is_valid(shelf.weread_overlay)) ||
        (s_login_overlay != nullptr && lv_obj_is_valid(s_login_overlay))) {
        CloseOverlays();
        return true;
    }
    return false;
}

bool WereadUiStorePrevPage() {
    if (MpUiOverlayActive()) {
        return MpUiPrevPage();
    }
    return StorePrevPage();
}

void WereadUiStoreNextPage() {
    if (MpUiOverlayActive()) {
        MpUiNextPage();
        return;
    }
    StoreNextPage();
}

lv_obj_t* WereadUiPrepareScrollContent(int pages, lv_coord_t stride_override, lv_coord_t page_h) {
    auto& shelf = Book_State().shelf;
    lv_obj_t* body = shelf.list_body;
    if (body == nullptr || !lv_obj_is_valid(body)) {
        return nullptr;
    }
    const bool list_mode = shelf.shelf_view == kBookReaderShelfViewList;
    const int page_rows = list_mode ? std::max(1, static_cast<int>(kQuietShelfPageH / kQuietShelfListPitch)) : kShelfRows;
    if (stride_override > 0) {
        s_scroll_stride = static_cast<int>(stride_override);
    } else {
        s_scroll_stride = list_mode ? page_rows * kQuietShelfListPitch : kShelfRows * kQuietShelfPitchY;
    }
    s_scroll_pages = std::max(1, pages);
    const lv_coord_t visible_h = page_h > 0 ? page_h : kQuietShelfPageH;
    const lv_coord_t content_height =
        static_cast<lv_coord_t>((s_scroll_pages - 1) * s_scroll_stride + visible_h);
    lv_obj_set_style_layout(body, LV_LAYOUT_NONE, 0);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flag(body, kTouchUiPagedVerticalDrag, true);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clean(body);
    lv_obj_t* content = lv_obj_create(body);
    lv_obj_remove_style_all(content);
    lv_obj_set_size(content, kQuietShelfW, std::max<lv_coord_t>(content_height, 1));
    lv_obj_set_pos(content, 0, 0);
    lv_obj_set_style_layout(content, LV_LAYOUT_NONE, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
    return content;
}

int WereadShelfPageCount() {
    return s_scroll_pages;
}

int WereadShelfPageIndex() {
    auto& shelf = Book_State().shelf;
    lv_obj_t* body = shelf.list_body;
    if (s_scroll_pages <= 0 || body == nullptr || !lv_obj_is_valid(body)) {
        return 0;
    }
    const int y = lv_obj_get_scroll_y(body);
    const int stride = std::max(1, s_scroll_stride);
    return std::clamp((y + stride / 2) / stride, 0, s_scroll_pages - 1);
}

bool WereadShelfTurnPage(int direction) {
    auto& shelf = Book_State().shelf;
    lv_obj_t* body = shelf.list_body;
    if (body == nullptr || !lv_obj_is_valid(body) || s_scroll_pages <= 0) {
        return false;
    }
    const int page = WereadShelfPageIndex();
    const int next = page + direction;
    if (next < 0) {
        return false;
    }
    if (next >= s_scroll_pages) {
        return true;  // 已到最后一页：向下继续翻保持吞键
    }
    lv_obj_scroll_to_y(body, static_cast<lv_coord_t>(next * s_scroll_stride), LV_ANIM_OFF);
    WereadUiUpdateProgress();
    return true;
}

void WereadUiHideProgress() {
    auto& shelf = Book_State().shelf;
    if (shelf.shelf_progress_track != nullptr && lv_obj_is_valid(shelf.shelf_progress_track)) {
        lv_obj_add_flag(shelf.shelf_progress_track, LV_OBJ_FLAG_HIDDEN);
    }
    if (shelf.shelf_progress_fill != nullptr && lv_obj_is_valid(shelf.shelf_progress_fill)) {
        lv_obj_set_width(shelf.shelf_progress_fill, 0);
    }
}

void WereadUiUpdateProgress() {
    auto& shelf = Book_State().shelf;
    if (shelf.shelf_progress_fill == nullptr || !lv_obj_is_valid(shelf.shelf_progress_fill) ||
        shelf.shelf_progress_track == nullptr || !lv_obj_is_valid(shelf.shelf_progress_track) ||
        shelf.list_body == nullptr || !lv_obj_is_valid(shelf.list_body)) {
        return;
    }
    if (shelf.shelf_multi || s_scroll_pages <= 0) {
        WereadUiHideProgress();
        return;
    }
    lv_obj_clear_flag(shelf.shelf_progress_track, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* body = shelf.list_body;
    const int cur = lv_obj_get_scroll_y(body);
    const int stride = std::max(1, s_scroll_stride);
    const int page = std::clamp((cur + stride / 2) / stride, 0, s_scroll_pages - 1);
    const int inner_w = kQuietShelfW - 4;  // 轨道 2px 边框
    const int width = std::max(1, inner_w * (page + 1) / s_scroll_pages);
    lv_obj_set_width(shelf.shelf_progress_fill, width);
}

void WereadUiResetScrollPages() {
    s_scroll_pages = 0;
    WereadUiHideProgress();
}

void WereadUiSetupQuietChrome(lv_obj_t* body, lv_obj_t* foot, lv_coord_t status_height) {
    auto& shelf = Book_State().shelf;
    if (body == nullptr || foot == nullptr) {
        return;
    }
    const lv_font_t* tab_font = UiFont(UiFontRole::CaptionEmphasis);
    const lv_coord_t local_w = ScreenMeasureTextWidth(tab_font, "本机") + 2;
    const lv_coord_t weread_w = ScreenMeasureTextWidth(tab_font, "微信读书") + 2;
    const lv_coord_t mp_w = ScreenMeasureTextWidth(tab_font, "公众号") + 2;
    shelf.quiet_status_h = status_height;
    MakeTextTab(body, "本机", kQuietShelfMx, local_w, status_height, OnTabLocalClicked, &shelf.tab_local_btn,
                &shelf.tab_local_ul);
    const lv_coord_t weread_x = kQuietShelfMx + local_w + 42;
    MakeTextTab(body, "微信读书", weread_x, weread_w, status_height, OnTabWereadClicked, &shelf.tab_weread_btn,
                &shelf.tab_weread_ul);
    MakeTextTab(body, "公众号", weread_x + weread_w + 42, mp_w, status_height, OnTabMpClicked, &shelf.tab_mp_btn,
                &shelf.tab_mp_ul);

    if (shelf.list_body != nullptr && lv_obj_is_valid(shelf.list_body)) {
        lv_obj_clear_flag(shelf.list_body, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC |
                                                                     LV_OBJ_FLAG_SCROLL_MOMENTUM |
                                                                     LV_OBJ_FLAG_GESTURE_BUBBLE));
        lv_obj_add_flag(shelf.list_body, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flag(shelf.list_body, kTouchUiPagedVerticalDrag, true);
        lv_obj_set_scroll_dir(shelf.list_body, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(shelf.list_body, LV_SCROLLBAR_MODE_OFF);
        lv_obj_add_event_cb(shelf.list_body, OnShelfGesture, LV_EVENT_GESTURE, nullptr);
    }

    // 右上视图/排序图标：三条横线 + 圆点
    lv_obj_t* sort_btn = lv_obj_create(body);
    lv_obj_remove_style_all(sort_btn);
    lv_obj_set_size(sort_btn, 44, 44);
    lv_obj_set_pos(sort_btn, 604, kQuietShelfTabsTop + 2 - status_height);
    lv_obj_set_style_radius(sort_btn, 12, 0);
    lv_obj_set_style_border_width(sort_btn, 2, 0);
    lv_obj_set_style_border_color(sort_btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(sort_btn, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(sort_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sort_btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(sort_btn);
    lv_obj_add_event_cb(sort_btn, OnSortIconClicked, LV_EVENT_CLICKED, nullptr);
    shelf.sort_btn = sort_btn;
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* bar = lv_obj_create(sort_btn);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 22, 2);
        lv_obj_set_pos(bar, 9, 13 + i * 8);
        lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* dot = lv_obj_create(sort_btn);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_set_pos(dot, (i == 0 ? 10 : i == 1 ? 24 : 16), 11 + i * 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    }

    // 元信息行右侧：「书城 › ｜ 同步」（iOS 纯文字动作组，仅微信读书 Tab 显示）
    const lv_font_t* meta_cap = UiFont(UiFontRole::Caption);
    const lv_font_t* meta_cap_b = UiFont(UiFontRole::CaptionEmphasis);
    const lv_coord_t meta_center_y = kQuietShelfMetaTop - status_height - 4;  // 屏幕 y=240，高 44
    const lv_coord_t meta_right = kQuietShelfMx + kQuietShelfW;
    const lv_coord_t sync_text_w = std::max(ScreenMeasureTextWidth(meta_cap, "同步"),
                                           ScreenMeasureTextWidth(meta_cap, "同步中")) + 2;
    const lv_coord_t sync_box_w = sync_text_w + 8;
    const lv_coord_t sync_x = meta_right - sync_box_w;
    const lv_coord_t line_x = sync_x - 11;
    const lv_coord_t store_text_w = ScreenMeasureTextWidth(meta_cap_b, "书城") + 2;
    const lv_coord_t store_box_w = store_text_w + 2 + 8 + 14;
    const lv_coord_t store_x = line_x - 10 - store_box_w;

    lv_obj_t* sync_btn = lv_obj_create(body);
    lv_obj_remove_style_all(sync_btn);
    lv_obj_set_size(sync_btn, sync_box_w, 44);
    lv_obj_set_pos(sync_btn, sync_x, meta_center_y);
    lv_obj_clear_flag(sync_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sync_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(sync_btn, LV_OBJ_FLAG_HIDDEN);
    HapticAttachClick(sync_btn);
    lv_obj_add_event_cb(sync_btn, OnWereadSyncClicked, LV_EVENT_CLICKED, nullptr);
    shelf.shelf_sync_btn = sync_btn;
    shelf.shelf_sync_label = MakeLabel(sync_btn, "同步", UiFontRole::Caption, UiColorForeground());
    lv_obj_set_size(shelf.shelf_sync_label, sync_text_w, meta_cap->line_height);
    lv_obj_set_style_text_align(shelf.shelf_sync_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(shelf.shelf_sync_label, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t* store_btn = lv_obj_create(body);
    lv_obj_remove_style_all(store_btn);
    lv_obj_set_size(store_btn, store_box_w, 44);
    lv_obj_set_pos(store_btn, store_x, meta_center_y);
    lv_obj_clear_flag(store_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(store_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(store_btn, LV_OBJ_FLAG_HIDDEN);
    HapticAttachClick(store_btn);
    lv_obj_add_event_cb(store_btn, [](lv_event_t*) { OpenStorePage(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* store_label = MakeLabel(store_btn, "书城", UiFontRole::CaptionEmphasis, UiColorForeground());
    lv_obj_align(store_label, LV_ALIGN_LEFT_MID, 6, 0);
    CreateChevronGlyph(store_btn, 6 + store_text_w + 3, 15, UiColorForeground());
    s_store_entry_btn = store_btn;

    lv_obj_t* entry_line = lv_obj_create(body);
    lv_obj_remove_style_all(entry_line);
    lv_obj_set_size(entry_line, 1, 16);
    lv_obj_set_pos(entry_line, line_x, meta_center_y + 14);
    lv_obj_set_style_bg_color(entry_line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(entry_line, LV_OPA_COVER, 0);
    lv_obj_clear_flag(entry_line, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(entry_line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(entry_line, LV_OBJ_FLAG_HIDDEN);
    s_store_entry_line = entry_line;
    (void)meta_cap_b;

    // 底部滚动进度条（与今日头条同款：616×12、2px 描边、圆角、填充）
    lv_obj_t* track = lv_obj_create(foot);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, kQuietShelfW, 12);
    lv_obj_set_pos(track, kQuietShelfMx, kQuietShelfProgressTop - kQuietShelfFooterTop);
    lv_obj_set_style_border_width(track, 2, 0);
    lv_obj_set_style_border_color(track, UiColorForeground(), 0);
    lv_obj_set_style_radius(track, 6, 0);
    lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* fill = lv_obj_create(track);
    lv_obj_remove_style_all(fill);
    lv_obj_set_size(fill, 0, 8);
    lv_obj_set_pos(fill, 0, 0);
    lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(fill, 4, 0);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    shelf.shelf_progress_track = track;
    shelf.shelf_progress_fill = fill;

    WereadUiHideProgress();
    if (shelf.list_body != nullptr && lv_obj_is_valid(shelf.list_body)) {
        lv_obj_add_event_cb(shelf.list_body, OnProgressScrolled, LV_EVENT_SCROLL, nullptr);
    }
    shelf.weread_timer = lv_timer_create(OnWereadTimer, 400, nullptr);
    WereadUiRefreshChrome();
}

void WereadUiRefreshChrome() {
    auto& shelf = Book_State().shelf;
    const bool wr = shelf.source_tab == 1;
    const bool mp = shelf.source_tab == 2;
    UpdateTabButton(shelf.tab_local_btn, shelf.tab_local_ul, !wr && !mp);
    UpdateTabButton(shelf.tab_weread_btn, shelf.tab_weread_ul, wr);
    UpdateTabButton(shelf.tab_mp_btn, shelf.tab_mp_ul, mp);
    if (shelf.shelf_sync_btn != nullptr && lv_obj_is_valid(shelf.shelf_sync_btn)) {
        lv_obj_set_flag(shelf.shelf_sync_btn, LV_OBJ_FLAG_HIDDEN, !wr && !mp);
    }
    if (s_store_entry_btn != nullptr && lv_obj_is_valid(s_store_entry_btn)) {
        lv_obj_set_flag(s_store_entry_btn, LV_OBJ_FLAG_HIDDEN, !wr);
    }
    if (s_store_entry_line != nullptr && lv_obj_is_valid(s_store_entry_line)) {
        lv_obj_set_flag(s_store_entry_line, LV_OBJ_FLAG_HIDDEN, !wr);
    }
    // 公众号 Tab：没有搜索栏、视图/排序图标与管理入口
    if (shelf.shelf_search != nullptr && lv_obj_is_valid(shelf.shelf_search)) {
        lv_obj_set_flag(shelf.shelf_search, LV_OBJ_FLAG_HIDDEN, mp);
    }
    if (shelf.sort_btn != nullptr && lv_obj_is_valid(shelf.sort_btn)) {
        lv_obj_set_flag(shelf.sort_btn, LV_OBJ_FLAG_HIDDEN, mp);
    }
    if (shelf.shelf_manage_btn != nullptr && lv_obj_is_valid(shelf.shelf_manage_btn)) {
        lv_obj_set_flag(shelf.shelf_manage_btn, LV_OBJ_FLAG_HIDDEN, wr || mp);
    }
    if (shelf.shelf_progress_track != nullptr && lv_obj_is_valid(shelf.shelf_progress_track)) {
        lv_obj_set_flag(shelf.shelf_progress_track, LV_OBJ_FLAG_HIDDEN, shelf.shelf_multi || s_scroll_pages <= 0);
    }
    UpdateShelfQuietMeta();
}

void WereadUiSwitchTab(int tab) {
    auto& shelf = Book_State().shelf;
    if (shelf.reading_layout || shelf.list_body == nullptr) {
        return;
    }
    const int next = tab == 2 ? 2 : (tab == 1 ? 1 : 0);
    if (next == shelf.source_tab) {
        return;
    }
    if (shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    if (shelf.source_tab == 2) {
        MpUiLeaveTab();
    }
    shelf.source_tab = next;
    shelf.list_page = 0;
    if (shelf.sort_popup != nullptr && lv_obj_is_valid(shelf.sort_popup)) {
        lv_obj_delete(shelf.sort_popup);
        shelf.sort_popup = nullptr;
    }
    CloseOverlays();
    CancelListCoverFill();
    if (next == 1) {
        CancelShelfDirectory();
        shelf.directory_loading = false;
        shelf.directory_failed = false;
        WereadEnsureLoaded();
        WereadAutoSyncIfStale();
    } else if (next == 2) {
        CancelShelfDirectory();
        shelf.directory_loading = false;
        shelf.directory_failed = false;
    } else {
        ReloadShelfDirListing();
    }
    WereadUiRefreshChrome();
    RebuildBookLibrary();
}

void WereadUiAutoSync() {
    WereadEnsureLoaded();
    if (Book_State().shelf.source_tab == 1) {
        WereadAutoSyncIfStale();
    }
}

void WereadRenderShelfPage() {
    RenderWereadContent();
}

int WereadUiSortMode() {
    return Book_State().shelf.shelf_sort;
}

void WereadUiOnScreenDeleted() {
    auto& shelf = Book_State().shelf;
    MpUiOnScreenDeleted();
    if (shelf.weread_timer != nullptr) {
        lv_timer_delete(shelf.weread_timer);
        shelf.weread_timer = nullptr;
    }
    if (s_login_overlay != nullptr) {
        WereadLoginCancel();
    }
    s_scroll_pages = 0;
    s_prev_cover_revision = WereadCoverRevision();
    s_login_overlay = nullptr;
    s_login_qr = nullptr;
    s_login_status = nullptr;
    s_login_count = nullptr;
    s_login_painted_qr = nullptr;
    s_login_painted_url.clear();
    shelf.weread_overlay = nullptr;
    shelf.weread_sheet = nullptr;
    WereadVoiceCancel();
    shelf.store_overlay = nullptr;
    shelf.store_body = nullptr;
    shelf.store_status = nullptr;
    shelf.store_tabs_row = nullptr;
    shelf.store_progress_track = nullptr;
    shelf.store_progress_fill = nullptr;
    shelf.store_detail = nullptr;
    shelf.store_detail_cover = nullptr;
    shelf.store_detail_cover_id.clear();
    shelf.store_detail_cover_filled = false;
    shelf.store_detail_index = -1;
    shelf.store_cover_hosts.clear();
    shelf.store_cover_pending.clear();
    shelf.store_search_btn = nullptr;
    shelf.store_search_label = nullptr;
    shelf.store_mic_btn = nullptr;
    shelf.store_search_overlay = nullptr;
    shelf.store_hot_wrap = nullptr;
    shelf.store_recent_wrap = nullptr;
    shelf.store_voice_overlay = nullptr;
    shelf.store_voice_title = nullptr;
    shelf.store_voice_done_btn = nullptr;
    shelf.store_phone_sheet = nullptr;
    shelf.store_phone_qr = nullptr;
    shelf.store_phone_hint = nullptr;
    shelf.store_phone_url = nullptr;
    shelf.store_more_sheet = nullptr;
    shelf.store_open = false;
    shelf.store_books.clear();
    shelf.store_channels.clear();
    shelf.store_rankings.clear();
    shelf.store_categories.clear();
    shelf.store_hot_words.clear();
    shelf.store_covers.clear();
    s_store_entry_btn = nullptr;
    s_store_entry_line = nullptr;
    s_store_retry_btn = nullptr;
    s_store_tabs_key.clear();
    s_store_render_key.clear();
    shelf.tab_local_btn = nullptr;
    shelf.tab_weread_btn = nullptr;
    shelf.tab_mp_btn = nullptr;
    shelf.tab_local_ul = nullptr;
    shelf.tab_weread_ul = nullptr;
    shelf.tab_mp_ul = nullptr;
    shelf.shelf_search = nullptr;
    shelf.quiet_status_h = 0;
    shelf.sort_btn = nullptr;
    shelf.sort_popup = nullptr;
    shelf.shelf_sync_btn = nullptr;
    shelf.shelf_sync_label = nullptr;
    shelf.shelf_progress_track = nullptr;
    shelf.shelf_progress_fill = nullptr;
    shelf.weread_sheet_cover.Reset();
    shelf.weread_sheet_progress_track = nullptr;
    shelf.weread_sheet_progress_fill = nullptr;
    shelf.weread_sheet_state_label = nullptr;
    shelf.weread_sheet_book_id.clear();
    shelf.weread_books.clear();
    shelf.weread_status_icons.clear();
    shelf.source_tab = 0;
}

void WereadUiApplySortToLocal() {
    auto& shelf = Book_State().shelf;
    if (shelf.shelf_entries.size() <= 1 || shelf.shelf_entries.size() != shelf.books.size()) {
        return;
    }
    const int mode = shelf.shelf_sort;
    std::vector<size_t> order(shelf.shelf_entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (mode == 2 || mode == 3) {
            return shelf.shelf_entries[a].name < shelf.shelf_entries[b].name;
        }
        const auto& ea = shelf.shelf_entries[a].book;
        const auto& eb = shelf.shelf_entries[b].book;
        return ea.mtime > eb.mtime;
    });
    std::vector<BookDirEntry> entries;
    std::vector<BookInfo> books;
    entries.reserve(order.size());
    books.reserve(order.size());
    for (const size_t idx : order) {
        entries.push_back(shelf.shelf_entries[idx]);
        books.push_back(shelf.books[idx]);
    }
    shelf.shelf_entries = std::move(entries);
    shelf.books = std::move(books);
}
