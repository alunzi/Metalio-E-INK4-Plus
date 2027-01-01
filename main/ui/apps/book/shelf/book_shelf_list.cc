#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "ui/common/widgets/screen_text.h"
#include "assets/lang_screen.h"
#include "assets/lang_reading.h"
#include "ui/common/drawing/ui_theme.h"
#include "assets/lang_config.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/font/fontpack_lvgl.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/shelf/book_shelf_mp.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/reader/book_open_worker.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/apps/book/shelf/book_shelf_weread.h"
#include "ui/apps/book/book_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "infra/storage/file_size.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"

bool ShelfDirIsRoot() {
    auto& st = Book_State();
    if (st.shelf.shelf_dir.empty()) {
        return true;
    }
    return st.shelf.shelf_dir == kDefaultBooksDir;
}

std::string ShelfParentDir(const std::string& dir) {
    if (dir.empty() || dir == kDefaultBooksDir) {
        return kDefaultBooksDir;
    }
    std::string p = dir;
    while (!p.empty() && p.back() == '/') {
        p.pop_back();
    }
    const size_t slash = p.find_last_of('/');
    if (slash == std::string::npos) {
        return kDefaultBooksDir;
    }
    std::string parent = p.substr(0, slash);
    if (parent.empty() || parent.size() < std::strlen(kDefaultBooksDir)) {
        return kDefaultBooksDir;
    }
    // 不允许越出书库根
    if (parent.rfind(kDefaultBooksDir, 0) != 0) {
        return kDefaultBooksDir;
    }
    return parent;
}

int FindBookIndexByPath(const std::string& path) {
    auto& st = Book_State();
    for (size_t i = 0; i < st.shelf.books.size(); ++i) {
        if (st.shelf.books[i].path == path) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void RefreshShelfViewToggleUi() {
    const auto& shelf = Book_State().shelf;
    const bool cover = shelf.shelf_view != kBookReaderShelfViewList;
    if (!shelf.reading_layout) {
        auto paint_quiet = [](lv_obj_t* btn, bool on) {
            if (btn == nullptr || !lv_obj_is_valid(btn)) {
                return;
            }
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
            if (auto* lbl = lv_obj_get_child_by_type(btn, 0, &lv_label_class)) {
                lv_obj_set_style_text_font(lbl, on ? UiFont(UiFontRole::CaptionEmphasis) : UiFont(UiFontRole::Caption), 0);
                lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
            }
        };
        paint_quiet(shelf.shelf_view_cover_btn, cover);
        paint_quiet(shelf.shelf_view_list_btn, !cover);
        if (shelf.shelf_cover_ul && lv_obj_is_valid(shelf.shelf_cover_ul)) {
            lv_obj_set_flag(shelf.shelf_cover_ul, LV_OBJ_FLAG_HIDDEN, !cover);
        }
        if (shelf.shelf_list_ul && lv_obj_is_valid(shelf.shelf_list_ul)) {
            lv_obj_set_flag(shelf.shelf_list_ul, LV_OBJ_FLAG_HIDDEN, cover);
        }
        if (shelf.shelf_manage_btn && lv_obj_is_valid(shelf.shelf_manage_btn)) {
            lv_obj_set_style_bg_opa(shelf.shelf_manage_btn, LV_OPA_TRANSP, 0);
            if (auto* ml = lv_obj_get_child_by_type(shelf.shelf_manage_btn, 0, &lv_label_class)) {
                lv_obj_set_style_text_font(ml, UiFont(UiFontRole::Caption), 0);
                lv_obj_set_style_text_color(ml, UiColorForeground(), 0);
            }
        }
        UpdateShelfQuietMeta();
        return;
    }
    const bool managing = shelf.reading_layout && shelf.shelf_multi;
    auto paint = [&shelf](lv_obj_t* btn, bool on) {
        if (btn == nullptr || !lv_obj_is_valid(btn)) {
            return;
        }
        if (shelf.reading_layout && !on) {
            ReadingSetSurface(btn);
        } else {
            if (shelf.reading_layout) {
                lv_obj_set_style_bg_image_src(btn, nullptr, 0);
            }
            lv_obj_set_style_bg_color(btn, on ? UiColorForeground() : UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(btn, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (auto* lbl = lv_obj_get_child(btn, 0)) {
            lv_obj_set_style_text_color(lbl, on ? UiColorBackground() : UiColorForeground(), 0);
        }
    };
    paint(shelf.shelf_view_cover_btn, !managing && cover);
    paint(shelf.shelf_view_list_btn, !managing && !cover);
    paint(shelf.shelf_manage_btn, managing);
}

static SdDirectoryPage s_shelf_directory;
static lv_timer_t* s_shelf_directory_timer = nullptr;
static std::string s_requested_dir;
static int s_requested_page = -1;
static int s_requested_size = 0;
static uint32_t s_directory_revision = 0;

static bool ShelfDirectoryFilter(const char* name, bool directory) {
    return directory || DetectFormatByPath(name) != BookFormat::kUnknown;
}

void CancelShelfDirectory() {
    CancelShelfDelete();
    Book_State().shelf.directory_loading = false;
    Book_State().shelf.screen_change_pending.store(false);
    s_shelf_directory.Cancel();
    if (s_shelf_directory_timer) {
        lv_timer_del(s_shelf_directory_timer);
    }
    s_shelf_directory_timer = nullptr;
    s_requested_page = -1;
}

int ShelfDirectoryPages() {
    return s_shelf_directory.Pages();
}

void UpdateShelfQuietMeta() {
    const auto& shelf = Book_State().shelf;
    if (shelf.reading_layout || !shelf.list_scr) {
        return;
    }
    // 公众号 Tab 的 meta 行整体上移到 Tab 下（搜索栏/排序图标已隐藏）
    if (shelf.shelf_meta_label && lv_obj_is_valid(shelf.shelf_meta_label)) {
        const lv_coord_t meta_y =
            (shelf.source_tab == 2 ? 188 : kQuietShelfMetaTop) - shelf.quiet_status_h;
        lv_obj_set_pos(shelf.shelf_meta_label, kQuietShelfMx, meta_y);
    }
    if (shelf.shelf_sync_btn && lv_obj_is_valid(shelf.shelf_sync_btn)) {
        const lv_coord_t sync_y = (shelf.source_tab == 2 ? 181 : (kQuietShelfMetaTop - 4)) - shelf.quiet_status_h;
        lv_obj_set_y(shelf.shelf_sync_btn, sync_y);
    }
    if (shelf.source_tab == 2) {
        if (shelf.shelf_meta_label && lv_obj_is_valid(shelf.shelf_meta_label)) {
            const int count = MpUiAccountCount();
            if (count > 0) {
                lv_label_set_text_fmt(shelf.shelf_meta_label, "已关注 %d 个公众号", count);
            } else {
                lv_label_set_text(shelf.shelf_meta_label, "公众号");
            }
        }
        if (shelf.shelf_manage_btn && lv_obj_is_valid(shelf.shelf_manage_btn)) {
            lv_obj_set_flag(shelf.shelf_manage_btn, LV_OBJ_FLAG_HIDDEN, true);
        }
        return;
    }
    if (shelf.source_tab == 1) {
        if (shelf.shelf_meta_label && lv_obj_is_valid(shelf.shelf_meta_label)) {
            if (shelf.shelf_multi) {
                lv_label_set_text_fmt(shelf.shelf_meta_label, LangString_BOOK_SHELF_SELECTED_ITEMS_FMT,
                                      ShelfSelectedCount());
            } else {
                int local = 0;
                for (const auto& book : shelf.weread_books) {
                    local += book.local ? 1 : 0;
                }
                const int total = static_cast<int>(shelf.weread_books.size());
                if (total == 0) {
                    lv_label_set_text(shelf.shelf_meta_label, "微信读书书架");
                } else {
                    lv_label_set_text_fmt(shelf.shelf_meta_label, "已缓存 %d / 共 %d 本", local, total);
                }
            }
        }
        if (shelf.shelf_manage_btn && lv_obj_is_valid(shelf.shelf_manage_btn)) {
            lv_obj_set_flag(shelf.shelf_manage_btn, LV_OBJ_FLAG_HIDDEN, true);
        }
        return;
    }
    if (shelf.shelf_meta_label && lv_obj_is_valid(shelf.shelf_meta_label)) {
        if (shelf.shelf_multi) {
            lv_label_set_text_fmt(shelf.shelf_meta_label, LangString_BOOK_SHELF_SELECTED_ITEMS_FMT,
                                  ShelfSelectedCount());
        } else {
            const int total = s_shelf_directory.Total();
            if (total >= 0) {
                lv_label_set_text_fmt(shelf.shelf_meta_label, LangString_BOOK_SHELF_TOTAL_FMT, total);
            } else {
                lv_label_set_text(shelf.shelf_meta_label, "");
            }
        }
    }
    if (shelf.shelf_manage_btn && lv_obj_is_valid(shelf.shelf_manage_btn)) {
        if (auto* lbl = lv_obj_get_child_by_type(shelf.shelf_manage_btn, 0, &lv_label_class)) {
            lv_label_set_text(lbl, shelf.shelf_multi ? LangString_BOOK_SHELF_TAP_HINT : LangString_READING_MANAGE);
        }
        // 多选时右侧仅作提示文案，退出多选统一走底部「取消」
        lv_obj_set_flag(shelf.shelf_manage_btn, LV_OBJ_FLAG_CLICKABLE, !shelf.shelf_multi);
    }
}


static void ShelfDirectoryTick(lv_timer_t*) {
    auto& st = Book_State();
    if (!st.shelf.list_scr || !st.shelf.list_body || st.shelf.back_root != BookUiState::NavRoot::kShelf ||
        SdAccessIsQuiescing()) {
        CancelShelfDirectory();
        return;
    }
    if (!EpdTryBeginUiRender()) {
        return;
    }
    struct RenderGuard {
        ~RenderGuard() { EpdEndUiRender(); }
    } guard;
    SdDirectoryPage::Result result;
    const bool received = s_shelf_directory.Poll(result);
    if (!received && st.shelf.directory_loading && !st.shelf.directory_loading_shown &&
        esp_timer_get_time() - st.shelf.directory_requested_us >= 180000) {
        st.shelf.directory_loading_shown = true;
        RebuildBookLibrary();
    }
    if (received) {
        if (result.page != st.shelf.list_page) {
            return;
        }
        if (result.ok && result.entries.empty() && result.page > 0) {
            --st.shelf.list_page;
            RebuildBookLibrary();
            return;
        }
        st.shelf.books.clear();
        st.shelf.shelf_entries.clear();
        for (auto& item : result.entries) {
            BookDirEntry entry;
            entry.path = item.path;
            entry.name = item.path.substr(item.path.find_last_of('/') + 1);
            entry.kind = item.directory ? BookDirEntry::Kind::kFolder : BookDirEntry::Kind::kBook;
            entry.book.path = entry.path;
            entry.book.title = item.directory ? entry.name : TitleFromPath(entry.name.c_str());
            entry.book.format = DetectFormatByPath(entry.name.c_str());
            entry.book.file_size = item.bytes;
            entry.book.mtime = item.mtime;
            st.shelf.books.push_back(entry.book);
            st.shelf.shelf_entries.push_back(std::move(entry));
        }
        st.shelf.directory_loading = false;
        st.shelf.directory_failed = !result.ok;
        st.shelf.directory_error = result.error;
        st.shelf.loaded_page = result.page;
        WereadUiApplySortToLocal();
        RebuildBookLibrary();
        if (!result.ok) {
            if (st.shelf.reading_layout && st.shelf.list_footer) {
                ReadingUpdatePager(st.shelf.list_footer, 0, 1, true);
            }
            CancelShelfDirectory();
            return;
        }
    }
    if (!st.shelf.directory_loading && st.shelf.list_footer) {
        const bool counted = s_shelf_directory.Counted();
        if (st.shelf.reading_layout) {
            ReadingUpdatePager(st.shelf.list_footer, st.shelf.list_page, ShelfDirectoryPages(), counted);
        } else if (counted) {
            lv_label_set_text_fmt(st.shelf.list_footer, "%02d / %02d", st.shelf.list_page + 1, ShelfDirectoryPages());
        } else {
            char text[32];
            std::snprintf(text, sizeof(text), "%02d / …", st.shelf.list_page + 1);
            if (std::strcmp(lv_label_get_text(st.shelf.list_footer), text)) {
                lv_label_set_text(st.shelf.list_footer, text);
            }
        }
        if (!st.shelf.reading_layout) {
            UpdateShelfQuietMeta();
        }
        if (counted) {
            lv_timer_del(s_shelf_directory_timer);
            s_shelf_directory_timer = nullptr;
        }
    }
}

bool EnsureShelfDirectoryPage() {
    auto& st = Book_State();
    if (st.shelf.shelf_dir.empty()) {
        st.shelf.shelf_dir = kDefaultBooksDir;
    }
    if (s_directory_revision != BookLibraryRevision()) {
        s_directory_revision = BookLibraryRevision();
        s_shelf_directory.Cancel();
        s_requested_page = -1;
        st.shelf.list_page = 0;
        st.shelf.page_before_search = 0;
    }
    if (s_requested_dir != st.shelf.shelf_dir || s_requested_page != st.shelf.list_page ||
        s_requested_size != st.shelf.list_page_size) {
        if (s_requested_dir != st.shelf.shelf_dir) {
            if (!s_requested_dir.empty()) {
                st.shelf.screen_change_pending.store(true);
            }
            st.shelf.shelf_selected.clear();
            st.shelf.shelf_multi = false;
        }
        s_requested_dir = st.shelf.shelf_dir;
        s_requested_page = st.shelf.list_page;
        s_requested_size = st.shelf.list_page_size;
        st.shelf.directory_loading_shown = false;
        st.shelf.directory_requested_us = esp_timer_get_time();
        st.shelf.directory_loading = true;
        st.shelf.directory_failed = false;
        st.shelf.loaded_page = -1;
        CancelListCoverFill();
        const bool searching = !st.shelf.shelf_query.empty();
        s_shelf_directory.Request({searching ? kDefaultBooksDir : s_requested_dir}, ShelfDirectoryFilter,
                                  s_requested_page, s_requested_size, false, nullptr, true,
                                  st.shelf.shelf_query, searching);
        if (!s_shelf_directory_timer) {
            s_shelf_directory_timer = lv_timer_create(ShelfDirectoryTick, 100, nullptr);
        }
        if (!s_shelf_directory_timer) {
            st.shelf.directory_loading = false;
            st.shelf.directory_failed = true;
            if (st.shelf.reading_layout && st.shelf.list_footer) {
                ReadingUpdatePager(st.shelf.list_footer, 0, 1, true);
            }
            ESP_LOGE(TAG, "directory page timer creation failed");
        }
    }
    const bool ready = !st.shelf.directory_loading && st.shelf.loaded_page == st.shelf.list_page;
    // 等待目录时仍保留旧控件，只有目标页就绪后才能消费翻页重刷请求。
    if (ready && !st.shelf.directory_failed && st.shelf.list_scr == lv_screen_active() &&
        st.shelf.screen_change_pending.exchange(false)) {
        EpdCancelPageTurn();
        EpdRequestScreenChange();
        lv_obj_invalidate(st.shelf.list_scr);
    }
    return ready;
}

void ReloadShelfDirListing() {
    s_requested_page = -1;
    s_shelf_directory.Cancel();
    EnsureShelfDirectoryPage();
    UpdateShelfTitleLabel();
}

// 扫盘 + 刷列表：须在 LVGL/异步任务跑，禁止 touch_feed 同步调用。
void ShelfReloadAndRenderAsync(void* /*user_data*/) {
    ESP_LOGD(TAG, "shelf directory page refresh");
    ReloadShelfDirListing();
    RequestRenderBookLibrary();
}

void ApplyShelfListPageSize() {
    auto& st = Book_State();
    if (!st.shelf.reading_layout) {
        st.shelf.list_page_size = 120;
        return;
    }
    int rows = 1;
    const lv_coord_t pitch = st.shelf.reading_layout ? kShelfListRowH : kQuietShelfListPitch;
    if (st.shelf.shelf_content_h > 0 && pitch > 0) {
        rows = static_cast<int>(st.shelf.shelf_content_h / pitch);
    }
    if (rows < 1) {
        rows = 1;
    }
    st.shelf.list_page_size = rows;
}

void OnShelfFolderClicked(lv_event_t* e) {
    if (Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= static_cast<int>(st.shelf.shelf_entries.size())) {
        return;
    }
    if (st.shelf.shelf_multi) {
        ToggleShelfItemSelected(idx);
        RequestShelfCheckMarksPaint();
        return;
    }
    const auto& ent = st.shelf.shelf_entries[static_cast<size_t>(idx)];
    if (ent.kind != BookDirEntry::Kind::kFolder) {
        return;
    }
    st.shelf.shelf_dir = ent.path;
    st.shelf.list_page = 0;
    BookLvAsync(ShelfReloadAndRenderAsync);
}

void OnShelfListBookClicked(lv_event_t* e) {
    if (Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= static_cast<int>(st.shelf.shelf_entries.size())) {
        return;
    }
    if (st.shelf.shelf_multi) {
        ToggleShelfItemSelected(idx);
        RequestShelfCheckMarksPaint();
        return;
    }
    const auto& ent = st.shelf.shelf_entries[static_cast<size_t>(idx)];
    if (ent.kind != BookDirEntry::Kind::kBook) {
        return;
    }
    int book_index = FindBookIndexByPath(ent.path);
    if (book_index < 0) {
        st.shelf.books.push_back(ent.book);
        book_index = static_cast<int>(st.shelf.books.size()) - 1;
    }
    if (lv_async_call(OpenShelfBookAsync, reinterpret_cast<void*>(static_cast<intptr_t>(book_index))) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "operation=navigate stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}

void SetShelfViewMode(int view) {
    auto& st = Book_State();
    if (ShelfDeleteBusy()) {
        return;
    }
    const int next = (view == kBookReaderShelfViewList) ? kBookReaderShelfViewList : kBookReaderShelfViewCover;
    if (st.shelf.shelf_view == next) {
        if (st.shelf.reading_layout && st.shelf.shelf_multi) {
            ExitShelfMultiMode();
        }
        return;
    }
    if (st.shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    st.shelf.shelf_view = next;
    BookReaderPrefsSetShelfView(next);
    st.shelf.list_page = 0;
    st.shelf.page_before_search = 0;
    CancelShelfDirectory();
    if (next == kBookReaderShelfViewList) {
        if (st.shelf.shelf_dir.empty()) {
            st.shelf.shelf_dir = kDefaultBooksDir;
        }
        ApplyShelfListPageSize();
        ReloadShelfDirListing();
    } else {
        st.shelf.list_page_size = kShelfCols * kShelfRows;
        UpdateShelfTitleLabel();
    }
    RefreshShelfViewToggleUi();
    RequestRenderBookLibrary(true);
}

void OnShelfViewCoverClicked(lv_event_t* /*e*/) {
    SetShelfViewMode(kBookReaderShelfViewCover);
}

void OnShelfViewListClicked(lv_event_t* /*e*/) {
    SetShelfViewMode(kBookReaderShelfViewList);
}

// 普通主题列表行小图标：文件夹折角轮廓 / 书脊矩形线条，尺寸 26×34
static lv_obj_t* CreateQuietListIcon(lv_obj_t* row, bool is_folder) {
    auto* icon = lv_obj_create(row);
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, 26, 34);
    lv_obj_set_pos(icon, 2, 20); // 图标中心 (15, 37) 与双行文字块中心 y=37 对齐
    Book_DisableScroll(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    if (is_folder) {
        static const lv_point_precise_t fpts[] = {{2, 29}, {2, 6}, {11, 6}, {14, 9}, {24, 9}, {24, 29}, {2, 29}};
        auto* line = lv_line_create(icon);
        lv_line_set_points(line, fpts, 7);
        lv_obj_set_style_line_width(line, 2, 0);
        lv_obj_set_style_line_color(line, UiColorForeground(), 0);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    } else {
        auto* cover = lv_obj_create(icon);
        lv_obj_remove_style_all(cover);
        lv_obj_set_size(cover, 20, 30);
        lv_obj_set_pos(cover, 3, 2);
        lv_obj_set_style_radius(cover, 4, 0);
        lv_obj_set_style_border_width(cover, 2, 0);
        lv_obj_set_style_border_color(cover, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(cover, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(cover, LV_OBJ_FLAG_CLICKABLE);
        static const lv_point_precise_t spine[] = {{8, 2}, {8, 32}};
        auto* line = lv_line_create(icon);
        lv_line_set_points(line, spine, 2);
        lv_obj_set_style_line_width(line, 2, 0);
        lv_obj_set_style_line_color(line, UiColorForeground(), 0);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    }
    return icon;
}

static void RenderQuietShelfListRows() {
    auto& st = Book_State();
    Book_ClampListPage();
    lv_obj_clean(st.shelf.list_body);
    st.shelf.shelf_covers.clear();

    if (st.shelf.shelf_entries.empty()) {
        Book_DisableScroll(st.shelf.list_body);
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.shelf_query.empty() ? LangString_BOOK_FOLDER_EMPTY : LangString_BOOK_SEARCH_EMPTY,
                         Book_ListFont());
        RefreshShelfFooterMode();
        WereadUiResetScrollPages();
        return;
    }

    const lv_font_t* f30 = UiFont(UiFontRole::Body);
    const lv_font_t* f25 = UiFont(UiFontRole::Caption);
    const int end = std::min(st.shelf.list_page_size, static_cast<int>(st.shelf.shelf_entries.size()));
    const int page_rows = std::max(1, static_cast<int>(kQuietShelfPageH / kQuietShelfListPitch));
    const int pages = std::max(1, (end + page_rows - 1) / page_rows);
    lv_obj_t* content = WereadUiPrepareScrollContent(pages);
    for (int i = 0; i < end; ++i) {
        const auto& ent = st.shelf.shelf_entries[static_cast<size_t>(i)];
        const bool is_folder = ent.kind == BookDirEntry::Kind::kFolder;

        auto* row = lv_obj_create(content != nullptr ? content : st.shelf.list_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, kQuietShelfW, kQuietShelfListPitch);
        lv_obj_set_pos(row, 0, i * kQuietShelfListPitch);
        lv_obj_set_style_layout(row, LV_LAYOUT_NONE, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(row);
        HapticAttachClick(row);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        // 子控件索引固定：0=图标, 1=名称, 2=副行(格式/大小 或 文件夹), 3=右侧进度/> , 4=勾选圆
        CreateQuietListIcon(row, is_folder);

        auto* name = lv_label_create(row);
        lv_obj_remove_style_all(name);
        lv_obj_set_size(name, 430, f30->line_height);
        lv_obj_set_pos(name, 46, 0);
        lv_obj_set_style_text_font(name, f30, 0);
        lv_obj_set_style_text_color(name, UiColorForeground(), 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_label_set_text(name, TruncateFilenameKeepExt(ent.name, f30, 430).c_str());
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);

        auto* sub = lv_label_create(row);
        lv_obj_remove_style_all(sub);
        lv_obj_set_size(sub, 430, f25->line_height);
        lv_obj_set_pos(sub, 46, 44);
        lv_obj_set_style_text_font(sub, f25, 0);
        lv_obj_set_style_text_color(sub, UiColorForeground(), 0);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
        if (is_folder) {
            lv_label_set_text(sub, LangString_BOOK_FOLDER);
        } else {
            char size_text[32], text[64];
            FormatFileSize(size_text, sizeof(size_text), ent.book.file_size);
            std::snprintf(text, sizeof(text), "%s · %s", FormatLabel(ent.book.format), size_text);
            lv_label_set_text(sub, text);
        }
        lv_obj_clear_flag(sub, LV_OBJ_FLAG_CLICKABLE);

        auto* tail = lv_label_create(row);
        lv_obj_remove_style_all(tail);
        lv_obj_set_size(tail, 140, f25->line_height);
        lv_obj_set_pos(tail, 476, 22); // 中心 y=37，右缘 476+140=616（屏幕 x=648）
        lv_obj_set_style_text_font(tail, f25, 0);
        lv_obj_set_style_text_color(tail, UiColorForeground(), 0);
        lv_obj_set_style_text_align(tail, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(tail, LV_LABEL_LONG_CLIP);
        if (is_folder) {
            lv_label_set_text(tail, ">");
        } else {
            const int pct_x10 = Book_CachedProgressX10OrZero(ent.path.c_str());
            if (pct_x10 > 0) {
                lv_label_set_text_fmt(tail, "%d%%", pct_x10 / 10);
            } else {
                lv_label_set_text(tail, "");
            }
            EnqueueListCoverFill(ent.book, 0, 0, row, nullptr);
        }
        lv_obj_clear_flag(tail, LV_OBJ_FLAG_CLICKABLE);

        auto* check = ScreenCreateSelectionCheckbox(row, kQuietShelfCheckSize, f25, false);
        lv_obj_set_style_border_width(check, 2, 0);
        lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(check, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(check, LV_OPA_COVER, 0);
        lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(check, 0, 22); // 圆心 (15, 37) 与图标中心重合

        lv_obj_add_event_cb(row, OnBookRowLongPressed, LV_EVENT_LONG_PRESSED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(row, is_folder ? OnShelfFolderClicked : OnShelfListBookClicked, LV_EVENT_SHORT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
    }
    RefreshShelfFooterMode();
    WereadUiUpdateProgress();
}

void RenderBookshelfListPage() {
    auto& st = Book_State();
    if (!st.shelf.reading_layout) {
        RenderQuietShelfListRows();
        return;
    }
    lv_obj_set_flex_flow(st.shelf.list_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st.shelf.list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(st.shelf.list_body, 0, 0);
    lv_obj_set_style_pad_column(st.shelf.list_body, 0, 0);

    Book_ClampListPage();
    lv_obj_clean(st.shelf.list_body);
    st.shelf.shelf_covers.clear();
    Book_DisableScroll(st.shelf.list_body);

    if (st.shelf.shelf_entries.empty()) {
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.shelf_query.empty() ? LangString_BOOK_FOLDER_EMPTY : LangString_BOOK_SEARCH_EMPTY,
                         Book_ListFont());
        RefreshShelfFooterMode();
        return;
    }

    const lv_coord_t row_w = ShelfContentWidth();
    const lv_font_t* item_font = Book_ItemFont();
    const int start = 0;
    const int end = std::min(start + st.shelf.list_page_size, static_cast<int>(st.shelf.shelf_entries.size()));
    const auto icon_size = ScreenFileIconSize(ScreenTextHeight(item_font), kShelfListRowH - 2);

    for (int i = start; i < end; ++i) {
        const auto& ent = st.shelf.shelf_entries[static_cast<size_t>(i)];
        const bool is_folder = (ent.kind == BookDirEntry::Kind::kFolder);

        lv_obj_t* row = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, row_w, kShelfListRowH);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(row, UiColorSurface(0xE8E8E8), 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(row, 2, 0);
        lv_obj_set_style_border_color(row, UiColorForeground(), 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, kShelfListColGap, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(row);
        HapticAttachClick(row);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        ScreenAddFileIcon(row, is_folder, icon_size);

        lv_obj_t* tail = lv_label_create(row);
        lv_obj_set_style_text_font(tail, item_font, 0);
        lv_obj_set_style_text_color(tail, UiColorForeground(), 0);
        if (st.shelf.reading_layout) {
            lv_obj_set_style_margin_left(tail, kShelfListTailGap, 0);
        }
        lv_obj_clear_flag(tail, LV_OBJ_FLAG_CLICKABLE);

        std::string name_src;
        const char* tail_txt = ">";
        if (is_folder) {
            name_src = ent.name;
            name_src.push_back('/');
            lv_label_set_text(tail, ">");
        } else {
            name_src = ent.name;
            tail_txt = "";
            lv_label_set_text(tail, tail_txt);
            EnqueueListCoverFill(ent.book, 0, 0, row, nullptr);
            // I1 阈值=16：0x444444 会变白；397 阈值=127 时灰色仍可见
            lv_obj_set_style_text_color(tail, UiColorForeground(), 0);
        }
        const lv_coord_t tail_w = ScreenMeasureTextWidth(item_font, tail_txt);
        const lv_coord_t name_w = row_w - icon_size.width - kShelfListColGap * 2 - tail_w - kShelfListTailGap;
        const lv_coord_t name_budget = name_w > 24 ? name_w : 24;

        lv_obj_t* name = lv_label_create(row);
        lv_obj_set_width(name, name_budget);
        lv_obj_set_style_text_font(name, item_font, 0);
        lv_obj_set_style_text_color(name, UiColorForeground(), 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_CLIP);
        lv_label_set_text(name, TruncateFilenameKeepExt(name_src, item_font, name_budget).c_str());
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_to_index(name, 1);

        // 勾选框浮在图标槽上，异步更新文件信息时仍沿用相同的文字宽度。
        auto* check = ScreenCreateSelectionCheckbox(row, kShelfCheckSize, item_font, false);
        lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(check, LV_ALIGN_LEFT_MID, (icon_size.width - kShelfCheckSize) / 2, 0);

        lv_obj_add_event_cb(row, OnBookRowLongPressed, LV_EVENT_LONG_PRESSED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        if (is_folder) {
            lv_obj_add_event_cb(row, OnShelfFolderClicked, LV_EVENT_SHORT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        } else {
            lv_obj_add_event_cb(row, OnShelfListBookClicked, LV_EVENT_SHORT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        }
    }

    RefreshShelfFooterMode();
}

void ApplyShelfEntryMetadata(const BookInfo& info, lv_obj_t* host, bool progress_ready) {
    auto& st = Book_State();
    if (st.shelf.back_root != BookUiState::NavRoot::kShelf || st.shelf.directory_loading || !st.shelf.list_scr ||
        lv_obj_get_screen(host) != st.shelf.list_scr) {
        return;
    }
    const int index = FindBookIndexByPath(info.path);
    if (index < 0) {
        return;
    }
    const auto entry = std::find_if(
        st.shelf.shelf_entries.begin(), st.shelf.shelf_entries.end(),
        [&](const BookDirEntry& item) { return item.kind == BookDirEntry::Kind::kBook && item.path == info.path; });
    if (entry == st.shelf.shelf_entries.end()) {
        return;
    }
    st.shelf.books[index].file_size = info.file_size;
    st.shelf.books[index].mtime = info.mtime;
    entry->book.file_size = info.file_size;
    entry->book.mtime = info.mtime;
    if (st.shelf.shelf_view == kBookReaderShelfViewCover) {
        if (progress_ready && st.shelf.reading_layout) {
            auto* caption = lv_obj_get_sibling(host, 1);
            if (caption) {
                UpdateReadingCoverProgress(caption, Book_CachedProgressX10OrZero(info.path.c_str()));
            }
        }
        return;
    }
    if (!st.shelf.reading_layout) {
        // 普通主题安静列表：child 2 为副行大小/格式，child 3 为右侧百分比；宽度固定无需重算书名截断
        auto* sub = lv_obj_get_child(host, 2);
        auto* tail = lv_obj_get_child(host, 3);
        if (!sub || !tail) {
            return;
        }
        char size_text[32], sub_text[64];
        FormatFileSize(size_text, sizeof(size_text), info.file_size);
        std::snprintf(sub_text, sizeof(sub_text), "%s · %s", FormatLabel(info.format), size_text);
        lv_label_set_text(sub, sub_text);
        if (progress_ready) {
            const int pct = Book_CachedProgressX10OrZero(info.path.c_str());
            if (pct > 0) {
                lv_label_set_text_fmt(tail, "%d%%", pct / 10);
            } else {
                lv_label_set_text(tail, "");
            }
        }
        return;
    }
    auto* name = lv_obj_get_child(host, 1);
    auto* tail = lv_obj_get_child(host, 2);
    if (!name || !tail) {
        return;
    }
    char size_text[32], text[64];
    FormatFileSize(size_text, sizeof(size_text), info.file_size);
    if (progress_ready && (st.shelf.reading_layout || BookReaderPrefsShowShelfProgress() != 0)) {
        const int pct = Book_CachedProgressX10OrZero(info.path.c_str());
        if (pct >= 1000) {
            std::snprintf(text, sizeof(text), "%s/100%%", size_text);
        } else {
            std::snprintf(text, sizeof(text), "%s/%d.%d%%", size_text, pct / 10, pct % 10);
        }
    } else {
        std::snprintf(text, sizeof(text), "%s", size_text);
    }
    lv_label_set_text(tail, text);
    const lv_coord_t lead = ScreenFileIconSize(ScreenTextHeight(Book_ItemFont()), kShelfListRowH - 2).width;
    const lv_coord_t width = std::max<int>(24, ShelfContentWidth() - lead - kShelfListColGap * 2 -
                                                   ScreenMeasureTextWidth(Book_ItemFont(), text) - kShelfListTailGap);
    lv_obj_set_width(name, width);
    lv_label_set_text(name, TruncateFilenameKeepExt(entry->name, Book_ItemFont(), width).c_str());
}
