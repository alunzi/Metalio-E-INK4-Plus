#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <esp_timer.h>
#include <lvgl.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_reading.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_geom.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/book_vk.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "ui/apps/book/reader/book_layout_debounce.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/reader/book_toc_footer.h"
#include "ui/apps/book/settings/book_font_multi.h"
#include "ui/apps/book/settings/book_settings_sheet.h"
#include "ui/apps/book/settings/book_ttf_panel.h"
#include "ui/apps/book/shelf/book_home.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_breadcrumb.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_search_field.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static ScreenSearchField s_search;
static ScreenBreadcrumb s_breadcrumb;

static void NavigateShelfPath(const std::string& path) {
    auto& st = Book_State();
    if (st.reader.opening.load() || st.shelf.directory_loading || st.shelf.shelf_multi ||
        !st.shelf.shelf_query.empty() || st.shelf.shelf_dir == path) {
        return;
    }
    st.shelf.shelf_dir = path;
    st.shelf.list_page = 0;
    BookLvAsync(ShelfReloadAndRenderAsync);
}

void UpdateShelfTitleLabel() {
    const auto& shelf = Book_State().shelf;
    const bool show_path = !ShelfDirIsRoot() && shelf.shelf_query.empty();
    if (shelf.shelf_back_btn) {
        lv_obj_set_flag(shelf.shelf_back_btn, LV_OBJ_FLAG_HIDDEN, !show_path || shelf.shelf_multi);
    }
    if (shelf.reading_layout && shelf.shelf_multi) {
        char selected[32];
        std::snprintf(selected, sizeof(selected), LangString_BOOK_SELECTED_FMT, ShelfSelectedCount());
        s_breadcrumb.Update(kDefaultBooksDir, selected, kDefaultBooksDir);
    } else if (!show_path) {
        const char* title = shelf.reading_layout ? LangString_READING_SHELF : LangString_BOOK_SHELF_TITLE;
        s_breadcrumb.Update(kDefaultBooksDir, title, kDefaultBooksDir);
    } else {
        s_breadcrumb.Update(kDefaultBooksDir, shelf.reading_layout ? "~" : LangString_BOOK_SHELF_TITLE, shelf.shelf_dir);
    }
}

static void ApplyShelfSearch(const char* query) {
    auto& st = Book_State();
    if (st.shelf.shelf_query == query) {
        return;
    }
    if (st.shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    st.shelf.shelf_selected.clear();
    if (st.shelf.reading_layout && st.shelf.shelf_query.empty()) {
        st.shelf.page_before_search = st.shelf.list_page;
    }
    st.shelf.shelf_query = query;
    st.shelf.list_page = st.shelf.reading_layout && st.shelf.shelf_query.empty() ? st.shelf.page_before_search : 0;
    CancelShelfDirectory();
    ReloadShelfDirListing();
    RequestRenderBookLibrary();
}

static bool CanEditShelfSearch(bool opening) {
    if (ShelfDeleteBusy()) {
        return false;
    }
    if (opening && Book_State().shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    return true;
}

void NavigateBackFromShelf() {
    auto& shelf = Book_State().shelf;
    if (shelf.reading_layout && !shelf.shelf_query.empty()) {
        s_search.SetQuery("");
        ApplyShelfSearch("");
    } else if (!ShelfDirIsRoot()) {
        shelf.shelf_dir = ShelfParentDir(shelf.shelf_dir);
        shelf.list_page = 0;
        BookLvAsync(ShelfReloadAndRenderAsync);
    } else {
        BookLvAsync(BackToReadingHomeAsync);
    }
}

static lv_coord_t ShelfRowGap() {
    return ReadingY(42);
}

static lv_coord_t ShelfBookWidth() {
    return (ShelfContentWidth() - ReadingX(54) * (kShelfCols - 1)) / kShelfCols;
}

static void OnShelfPage(lv_event_t* event) {
    const auto& shelf = Book_State().shelf;
    if (!shelf.directory_loading && !shelf.directory_failed) {
        BookPageRepeatStep(ReadingPageDelta(event, shelf.list_page, ShelfDirectoryPages()));
    }
}

static void OnManageShelf(lv_event_t*) {
    const auto& shelf = Book_State().shelf;
    if (shelf.shelf_multi) {
        OnShelfMultiCancel(nullptr);
    } else if (!shelf.directory_loading && !shelf.directory_failed && !shelf.shelf_entries.empty()) {
        EnterShelfMultiModeSelect(-1);
    }
}

static void CreateShelfSyncButton(lv_obj_t* parent) {
    auto* button = lv_obj_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, kScreenListHeaderH, kScreenListHeaderH);
    Book_DisableScroll(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, OnReadingSyncClicked, LV_EVENT_CLICKED, nullptr);
    auto* icon = lv_image_create(button);
    lv_image_set_src(icon, HomeIconSource("A:ic_app_home_cloud.spng"));
    lv_obj_set_size(icon, ReadingX(39), ReadingX(39));
    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(icon, LV_ALIGN_RIGHT_MID, 0, 0);
}

lv_obj_t* CreateBookshelfScreen() {
    auto& st = Book_State();
    PrepareBookEntry(BookUiState::NavRoot::kShelf);

    lv_obj_t* scr = lv_obj_create(nullptr);
    Book_DisableScroll(scr);
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, Book_ListFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    st.shelf.list_scr = scr;
    lv_obj_add_event_cb(
        scr,
        [](lv_event_t* e) {
            auto& s = Book_State();
            const auto* tgt = static_cast<lv_obj_t*>(lv_event_get_target(e));
            if (s.shelf.list_scr == tgt) {
                CancelShelfDirectory();
                CancelListCoverFill();
                s.shelf.list_scr = nullptr;
                s.shelf.list_body = nullptr;
                s.shelf.list_footer = nullptr;
                s.shelf.multi_bar = nullptr;
                s.shelf.shelf_view_cover_btn = nullptr;
                s.shelf.shelf_view_list_btn = nullptr;
                s.shelf.shelf_back_btn = nullptr;
                s.shelf.shelf_manage_btn = nullptr;
                s.shelf.shelf_meta_label = nullptr;
                s.shelf.shelf_cover_ul = nullptr;
                s.shelf.shelf_list_ul = nullptr;
                s.shelf.reading_layout = false;
                s.shelf.shelf_multi = false;
                s.shelf.shelf_selected.clear();
                ScreenPaintCoalesceReset(&s_shelf_check_paint);
                s.shelf.recent_covers.clear();
                s.shelf.shelf_covers.clear();
                s.shelf.shelf_entries.clear();
            }
        },
        LV_EVENT_DELETE, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    st.reader.status_label = status.status_label;
    if (!st.shelf.reading_layout && status.status_label) {
        lv_label_set_text(status.status_label, "");
    }

    BookReaderPrefsEnsureLoaded();
    st.shelf.shelf_view = BookReaderPrefsShelfView();
    if (st.shelf.shelf_dir.empty() || st.shelf.shelf_dir.rfind(kDefaultBooksDir, 0) != 0) {
        st.shelf.shelf_dir = kDefaultBooksDir;
    }
    st.shelf.shelf_entries.clear();
    st.shelf.shelf_view_cover_btn = nullptr;
    st.shelf.shelf_view_list_btn = nullptr;

    const bool reading = st.shelf.reading_layout;
    const lv_coord_t content_width = ShelfContentWidth();
    const lv_coord_t navigation_h = reading ? kReadingNavigationHeight : 0;
    // 普通主题底栏固定为 y=1128..1212 的纯页码/多选动作槽，正文 body 底边正好接在 1128
    const lv_coord_t footer_h = reading ? kReadingListFooterHeight : (LV_VER_RES - kQuietShelfFooterTop);
    const lv_coord_t body_h = LV_VER_RES - status.height - footer_h - navigation_h;
    if (st.shelf.list_page < 0) {
        st.shelf.list_page = 0;
    }

    lv_obj_t* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, body_h);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    Book_DisableScroll(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* list_body = nullptr;
    lv_obj_t* foot = lv_obj_create(scr);
    lv_obj_remove_style_all(foot);
    lv_obj_set_style_bg_opa(foot, LV_OPA_TRANSP, 0);
    Book_DisableScroll(foot);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_CLICKABLE);

    if (reading) {
        lv_obj_set_style_pad_hor(body, (LV_HOR_RES - content_width) / 2, 0);
        lv_obj_set_style_pad_bottom(body, ReadingY(10), 0);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(body, kScreenListGap, 0);

        auto* header = ScreenCreateListHeader(body, content_width, LV_FLEX_ALIGN_SPACE_BETWEEN);
        st.shelf.shelf_back_btn = ScreenCreateBackButton(header, [](lv_event_t*) {
            NavigateShelfPath(ShelfParentDir(Book_State().shelf.shelf_dir));
        });
        s_breadcrumb.Create(header, NavigateShelfPath);

        lv_obj_t* toggle = lv_obj_create(header);
        lv_obj_remove_style_all(toggle);
        lv_obj_set_height(toggle, kShelfViewToggleH);
        lv_obj_set_width(toggle, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_column(toggle, ReadingX(12), 0);
        lv_obj_set_flex_flow(toggle, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(toggle, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        Book_DisableScroll(toggle);
        lv_obj_clear_flag(toggle, LV_OBJ_FLAG_CLICKABLE);

        auto make_view_btn = [&](const char* text, lv_event_cb_t cb) {
            lv_obj_t* btn = lv_obj_create(toggle);
            lv_obj_remove_style_all(btn);
            const lv_coord_t width = ReadingX(102);
            lv_obj_set_size(btn, width, kShelfViewBtnH);
            lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
            EpdSetContentRole(btn, EpdContentRole::UiAntialias);
            ReadingLine(btn, text, UiFontRole::Caption, 0, 0, width, kShelfViewBtnH, LV_TEXT_ALIGN_CENTER);
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
            Book_DisableScroll(btn);
            HapticAttachClick(btn);
            lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
            return btn;
        };
        st.shelf.shelf_view_cover_btn = make_view_btn(LangString_BOOK_VIEW_COVER, OnShelfViewCoverClicked);
        st.shelf.shelf_view_list_btn = make_view_btn(LangString_BOOK_VIEW_LIST, OnShelfViewListClicked);
        st.shelf.shelf_manage_btn = make_view_btn(LangString_READING_MANAGE, OnManageShelf);
        CreateShelfSyncButton(header);

        auto* search = s_search.Create(body, content_width, UiFont(UiFontRole::Caption),
                                       LangString_BOOK_SEARCH_HINT, st.shelf.shelf_query.c_str(), ApplyShelfSearch,
                                       CanEditShelfSearch, 80, &kReadingSearch);
        lv_obj_set_height(search, ScreenSearchField::kHeight - UiSy(8));
        const int title_inset = std::max<int>(0, (kScreenListHeaderH - ScreenTextHeight(ScreenListTitleFont()) + 1) / 2);
        lv_obj_set_style_margin_bottom(search, title_inset, 0);
        ReadingSetSurface(search);
        lv_obj_set_style_border_width(search, 0, 0);
        lv_obj_set_style_radius(search, LV_RADIUS_CIRCLE, 0);
        EpdSetContentRole(search, EpdContentRole::UiAntialias);

        list_body = lv_obj_create(body);
        lv_obj_remove_style_all(list_body);
        lv_obj_set_width(list_body, content_width);
        lv_obj_set_flex_grow(list_body, 1);
        lv_obj_set_flex_flow(list_body, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(list_body, ShelfRowGap(), 0);
        lv_obj_set_style_pad_column(list_body, kShelfColGap, 0);
        Book_DisableScroll(list_body);
        st.shelf.list_body = list_body;

        lv_obj_set_size(foot, content_width, footer_h);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -navigation_h);

        auto* page_lbl = lv_label_create(foot);
        lv_obj_set_width(page_lbl, LV_SIZE_CONTENT);
        lv_obj_set_style_text_align(page_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(page_lbl, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(page_lbl, UiColorForeground(), 0);
        lv_label_set_text(page_lbl, "1/1");
        lv_obj_align(page_lbl, LV_ALIGN_CENTER, 0, 0);
        Book_DisableScroll(page_lbl);
        st.shelf.list_footer = page_lbl;

        st.shelf.multi_bar = ScreenCreateMultiSelectBar(foot, UiFont(UiFontRole::Caption), OnShelfMultiCancel,
                                                       OnShelfMultiSelectAll, OnShelfMultiRemove);
        ReadingSetupPager(page_lbl, st.shelf.multi_bar, OnShelfPage);
        ReadingCreateNavigation(scr, ReadingTab::Shelf);
        st.shelf.shelf_content_h = std::max<lv_coord_t>(72, ScreenContentSize(list_body).height);

        const lv_coord_t cell_w = ShelfBookWidth();
        const lv_coord_t cell_budget = (st.shelf.shelf_content_h - ShelfRowGap() * (kShelfRows - 1)) / kShelfRows;
        lv_coord_t cover_h = cell_budget - ReadingCoverCaptionHeight();
        const lv_coord_t cover_max = cell_w * 7 / 5;
        if (cover_h > cover_max) {
            cover_h = cover_max;
        }
        if (cover_h < 72) {
            cover_h = 72;
        }
        st.shelf.shelf_cover_h = cover_h;
    } else {
        // 「留白·静读」普通书架：所有控件按屏幕绝对坐标固定在 body 内，切换封面/列表/多选均不跳动
        lv_obj_set_style_layout(body, LV_LAYOUT_NONE, 0);
        lv_obj_set_style_pad_all(body, 0, 0);

        auto* back = ScreenCreateBackButton(body, [](lv_event_t*) {
            if (Book_State().shelf.shelf_multi) {
                ExitShelfMultiMode();
            } else {
                BookScreen::OnVkKey("vk_home");
            }
        });
        lv_obj_set_size(back, 44, 44);
        lv_obj_set_pos(back, 24, 70 - status.height);

        // 面包屑标题容器：中心对齐屏幕 y=92（对应原型「我的书架」盒 72..112 中心 92）
        auto* header = lv_obj_create(body);
        lv_obj_remove_style_all(header);
        lv_obj_set_size(header, 396, 44);
        lv_obj_set_pos(header, 76, 70 - status.height);
        lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(header, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
        s_breadcrumb.Create(header, NavigateShelfPath);
        lv_obj_update_layout(header);

        // 右上「封面 / 列表」纯文字切换 + 50×3 激活下划线，无外框无分隔竖线
        auto* toggle = lv_obj_create(body);
        lv_obj_remove_style_all(toggle);
        lv_obj_set_size(toggle, 160, 48);
        lv_obj_set_pos(toggle, 488, 72 - status.height);
        lv_obj_set_style_layout(toggle, LV_LAYOUT_NONE, 0);
        Book_DisableScroll(toggle);
        lv_obj_clear_flag(toggle, LV_OBJ_FLAG_CLICKABLE);

        const lv_font_t* f25 = UiFont(UiFontRole::Caption);
        auto make_quiet_view_btn = [&](const char* text, lv_coord_t x, lv_event_cb_t cb) {
            auto* btn = lv_obj_create(toggle);
            lv_obj_remove_style_all(btn);
            lv_obj_set_size(btn, 76, 40);
            lv_obj_set_pos(btn, x, 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
            Book_DisableScroll(btn);
            HapticAttachClick(btn);
            lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
            auto* label = lv_label_create(btn);
            lv_obj_remove_style_all(label);
            lv_obj_set_size(label, 76, f25->line_height);
            lv_obj_set_pos(label, 0, (40 - f25->line_height) / 2);
            lv_label_set_text(label, text);
            lv_obj_set_style_text_font(label, f25, 0);
            lv_obj_set_style_text_color(label, UiColorForeground(), 0);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
            return btn;
        };
        st.shelf.shelf_view_cover_btn = make_quiet_view_btn(LangString_BOOK_VIEW_COVER, 0, OnShelfViewCoverClicked);
        st.shelf.shelf_view_list_btn = make_quiet_view_btn(LangString_BOOK_VIEW_LIST, 84, OnShelfViewListClicked);

        auto make_ul = [&](lv_coord_t x) {
            auto* bar = lv_obj_create(toggle);
            lv_obj_remove_style_all(bar);
            lv_obj_set_size(bar, 50, 3);
            lv_obj_set_pos(bar, x, 43); // 屏幕 y = 72 + 43 = 115
            lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(bar, 1, 0);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
            Book_DisableScroll(bar);
            return bar;
        };
        st.shelf.shelf_cover_ul = make_ul(13);   // 屏幕 x = 488 + 13 = 501
        st.shelf.shelf_list_ul = make_ul(97);    // 屏幕 x = 488 + 97 = 585

        auto* search = s_search.Create(body, kQuietShelfW, f25, LangString_BOOK_SEARCH_HINT,
                                       st.shelf.shelf_query.c_str(), ApplyShelfSearch, CanEditShelfSearch, 80, nullptr);
        lv_obj_set_pos(search, kQuietShelfMx, 128 - status.height);
        lv_obj_set_size(search, kQuietShelfW, 48);
        lv_obj_set_style_radius(search, 12, 0);
        lv_obj_set_style_border_width(search, 2, 0);
        lv_obj_set_style_pad_hor(search, 12, 0);
        lv_obj_set_style_pad_ver(search, 0, 0);
        lv_obj_set_style_pad_column(search, 12, 0);
        if (auto* input = lv_obj_get_child_by_type(search, 0, &lv_textarea_class)) {
            lv_obj_set_height(input, f25->line_height);
        }

        // 元信息行：左侧「共 N 项 / 已选 N 项」，右侧「管理」（多选时为选择提示）
        st.shelf.shelf_meta_label = lv_label_create(body);
        lv_obj_remove_style_all(st.shelf.shelf_meta_label);
        lv_obj_set_size(st.shelf.shelf_meta_label, 340, f25->line_height);
        lv_obj_set_pos(st.shelf.shelf_meta_label, 32, 190 - status.height);
        lv_obj_set_style_text_font(st.shelf.shelf_meta_label, f25, 0);
        lv_obj_set_style_text_color(st.shelf.shelf_meta_label, UiColorForeground(), 0);
        lv_obj_set_style_text_align(st.shelf.shelf_meta_label, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(st.shelf.shelf_meta_label, LV_LABEL_LONG_DOT);
        lv_obj_clear_flag(st.shelf.shelf_meta_label, LV_OBJ_FLAG_CLICKABLE);

        st.shelf.shelf_manage_btn = lv_obj_create(body);
        lv_obj_remove_style_all(st.shelf.shelf_manage_btn);
        lv_obj_set_size(st.shelf.shelf_manage_btn, 220, 44);
        lv_obj_set_pos(st.shelf.shelf_manage_btn, 428, 183 - status.height); // 右缘 648；内部 label y=7 → 屏幕 190
        lv_obj_set_style_bg_opa(st.shelf.shelf_manage_btn, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(st.shelf.shelf_manage_btn, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(st.shelf.shelf_manage_btn);
        HapticAttachClick(st.shelf.shelf_manage_btn);
        lv_obj_add_event_cb(st.shelf.shelf_manage_btn, OnManageShelf, LV_EVENT_CLICKED, nullptr);
        auto* manage_lbl = lv_label_create(st.shelf.shelf_manage_btn);
        lv_obj_remove_style_all(manage_lbl);
        lv_obj_set_size(manage_lbl, 220, f25->line_height);
        lv_obj_set_pos(manage_lbl, 0, 7);
        lv_obj_set_style_text_font(manage_lbl, f25, 0);
        lv_obj_set_style_text_color(manage_lbl, UiColorForeground(), 0);
        lv_obj_set_style_text_align(manage_lbl, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_text(manage_lbl, LangString_READING_MANAGE);
        lv_obj_clear_flag(manage_lbl, LV_OBJ_FLAG_CLICKABLE);

        list_body = lv_obj_create(body);
        lv_obj_remove_style_all(list_body);
        lv_obj_set_size(list_body, kQuietShelfW, kQuietShelfContentH);
        lv_obj_set_pos(list_body, kQuietShelfMx, kQuietShelfGridTop - status.height);
        lv_obj_set_style_layout(list_body, LV_LAYOUT_NONE, 0);
        Book_DisableScroll(list_body);
        st.shelf.list_body = list_body;
        st.shelf.shelf_content_h = kQuietShelfContentH;
        st.shelf.shelf_cover_h = kQuietShelfCoverH;

        lv_obj_set_size(foot, LV_HOR_RES, footer_h);
        lv_obj_align(foot, LV_ALIGN_TOP_MID, 0, kQuietShelfFooterTop);

        auto* page_lbl = lv_label_create(foot);
        lv_obj_remove_style_all(page_lbl);
        lv_obj_set_size(page_lbl, 200, f25->line_height);
        lv_obj_set_pos(page_lbl, (LV_HOR_RES - 200) / 2, (64 - f25->line_height) / 2);
        lv_obj_set_style_text_font(page_lbl, f25, 0);
        lv_obj_set_style_text_letter_space(page_lbl, 1, 0);
        lv_obj_set_style_text_align(page_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(page_lbl, UiColorForeground(), 0);
        lv_label_set_text(page_lbl, "01 / 01");
        Book_DisableScroll(page_lbl);
        lv_obj_clear_flag(page_lbl, LV_OBJ_FLAG_CLICKABLE);
        st.shelf.list_footer = page_lbl;

        st.shelf.multi_bar = ScreenCreateMultiSelectBar(foot, f25, OnShelfMultiCancel,
                                                       OnShelfMultiSelectAll, OnShelfMultiRemove);
        lv_obj_set_size(st.shelf.multi_bar, kQuietShelfW, 64);
        lv_obj_align(st.shelf.multi_bar, LV_ALIGN_TOP_LEFT, kQuietShelfMx, 0);
    }

    if (st.shelf.shelf_view == kBookReaderShelfViewList) {
        ApplyShelfListPageSize();
    } else {
        st.shelf.list_page_size = kShelfCols * kShelfRows;
    }
    RefreshShelfViewToggleUi();
    UpdateShelfTitleLabel();
    UpdateShelfQuietMeta();

    if (!SdCardManager::GetInstance().IsMounted()) {
        Book_ShowMessage(list_body, LangString_BOOK_NO_SD, Book_ListFont());
        BookBindPageLifecycle(scr);
        VkKey_AttachScreen(scr, kScreenBookshelf, BookAiLongPressDesc(CreateBookshelfScreen));
        return scr;
    }

    // 当前目录按页加载，不依赖递归书库快照。
    ReloadShelfDirListing();
    BookBindPageLifecycle(scr);
    RebuildBookLibrary();
    VkKey_AttachScreen(scr, kScreenBookshelf, BookAiLongPressDesc(CreateBookshelfScreen));
    return scr;
}

bool RenderBookshelfPage() {
    auto& st = Book_State();
    if (!st.shelf.list_body) {
        return false;
    }
    if (!EnsureShelfDirectoryPage() && st.shelf.directory_loading && !st.shelf.shelf_entries.empty() &&
        esp_timer_get_time() - st.shelf.directory_requested_us < 180000) {
        return false;
    }
    if (st.shelf.directory_loading || st.shelf.directory_failed || st.shelf.loaded_page != st.shelf.list_page) {
        lv_obj_clean(st.shelf.list_body);
        st.shelf.shelf_covers.clear();
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.directory_failed ? StorageErrorText(st.shelf.directory_error) : LangString_BOOK_LOADING,
                         Book_ListFont());
        return true;
    }
    if (st.shelf.shelf_view == kBookReaderShelfViewList) {
        RenderBookshelfListPage();
        return true;
    }

    const bool reading = st.shelf.reading_layout;
    Book_ClampListPage();
    lv_obj_clean(st.shelf.list_body);
    st.shelf.shelf_covers.clear();
    Book_DisableScroll(st.shelf.list_body);

    if (st.shelf.books.empty()) {
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.shelf_query.empty() ? LangString_BOOK_FOLDER_EMPTY : LangString_BOOK_SEARCH_EMPTY,
                         Book_ListFont());
        RefreshShelfFooterMode();
        UpdateShelfQuietMeta();
        return true;
    }

    if (!reading) {
        // 「留白·静读」3×3 固定网格：行 y = 0/292/584（屏幕 228/520/812），列 x = 0/212/424（屏幕格左缘 32/244/456）
        lv_obj_set_style_layout(st.shelf.list_body, LV_LAYOUT_NONE, 0);
        lv_obj_set_style_pad_all(st.shelf.list_body, 0, 0);
        const int end = std::min(st.shelf.list_page_size, static_cast<int>(st.shelf.books.size()));
        for (int row_start = 0; row_start < end; row_start += kShelfCols) {
            const lv_coord_t row_y = (row_start / kShelfCols) * kQuietShelfPitchY;
            auto* row = lv_obj_create(st.shelf.list_body);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, kQuietShelfW, kQuietShelfCellH);
            lv_obj_set_pos(row, 0, row_y);
            lv_obj_set_style_layout(row, LV_LAYOUT_NONE, 0);
            Book_DisableScroll(row);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
            for (int col = 0; col < kShelfCols && row_start + col < end; ++col) {
                const int i = row_start + col;
                const bool is_dir = i < static_cast<int>(st.shelf.shelf_entries.size()) &&
                                    st.shelf.shelf_entries[static_cast<size_t>(i)].kind == BookDirEntry::Kind::kFolder;
                auto* cell = CreateBookCoverCell(row, st.shelf.books[static_cast<size_t>(i)], i, kQuietShelfCellW,
                                                 kQuietShelfCoverH, st.shelf.shelf_covers, true, 0, true, is_dir);
                lv_obj_set_pos(cell, col * kQuietShelfPitchX, 0);
            }
        }
        RefreshShelfFooterMode();
        return true;
    }

    lv_obj_set_style_layout(st.shelf.list_body, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(st.shelf.list_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st.shelf.list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(st.shelf.list_body, ShelfRowGap(), 0);
    lv_obj_set_style_pad_column(st.shelf.list_body, kShelfColGap, 0);

    const lv_coord_t content_w = ShelfContentWidth();
    const lv_coord_t cell_w = ShelfBookWidth();
    const lv_coord_t cover_h = st.shelf.shelf_cover_h > 0 ? st.shelf.shelf_cover_h : (cell_w * 4 / 3);
    const int start = 0;
    const int end = std::min(start + st.shelf.list_page_size, static_cast<int>(st.shelf.books.size()));
    const lv_coord_t row_h = cover_h + ReadingCoverCaptionHeight();
    for (int row_start = start; row_start < end; row_start += kShelfCols) {
        auto* row = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, content_w, row_h);
        Book_DisableScroll(row);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        for (int col = 0; col < kShelfCols && row_start + col < end; ++col) {
            const int i = row_start + col;
            auto* cell = CreateBookCoverCell(row, st.shelf.books[static_cast<size_t>(i)], i, cell_w, cover_h,
                                             st.shelf.shelf_covers, true, 0, true,
                                             st.shelf.shelf_entries[i].kind == BookDirEntry::Kind::kFolder);
            // 阅读主题的列宽取整后，余量分配到列间，首末列贴齐内容区两侧。
            const lv_coord_t x = col * (content_w - cell_w) / (kShelfCols - 1);
            lv_obj_set_pos(cell, x, 0);
        }
    }

    RefreshShelfFooterMode();
    return true;
}

lv_coord_t ShelfContentWidth() {
    return Book_State().shelf.reading_layout ? kScreenListContentWidth : kQuietShelfW;
}
