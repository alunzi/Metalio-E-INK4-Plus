#include <algorithm>
#include <cstdint>
#include <new>
#include <string>
#include <utility>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_screen.h"
#include "assets/lang_config.h"
#include "business/reader/reader.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/reader/book_open_worker.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/drawing/font/ui_fonts.h"

int ShelfSelectedCount() {
    return static_cast<int>(Book_State().shelf.shelf_selected.size());
}

bool ShelfItemSelected(int idx) {
    const auto& shelf = Book_State().shelf;
    if (idx < 0 || idx >= static_cast<int>(shelf.books.size())) {
        return false;
    }
    const auto& path = shelf.books[idx].path;
    return std::any_of(shelf.shelf_selected.begin(), shelf.shelf_selected.end(),
                       [&](const BookDirEntry& entry) { return entry.path == path; });
}

void ToggleShelfItemSelected(int idx) try {
    auto& shelf = Book_State().shelf;
    if (ShelfDeleteBusy() || shelf.directory_loading || idx < 0 || idx >= static_cast<int>(shelf.books.size())) {
        return;
    }
    const auto& book = shelf.books[idx];
    const auto found = std::find_if(shelf.shelf_selected.begin(), shelf.shelf_selected.end(),
                                    [&](const BookDirEntry& entry) { return entry.path == book.path; });
    if (found != shelf.shelf_selected.end()) {
        shelf.shelf_selected.erase(found);
    } else if (idx < static_cast<int>(shelf.shelf_entries.size())) {
        shelf.shelf_selected.push_back(shelf.shelf_entries[idx]);
    } else {
        BookDirEntry entry;
        entry.path = book.path;
        entry.book = book;
        shelf.shelf_selected.push_back(std::move(entry));
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "book selection allocation failed; selection unchanged");
}

static void UpdateShelfSelectionTitle() {
    const auto& st = Book_State();
    if (st.shelf.reading_layout) {
        UpdateShelfTitleLabel();
    } else {
        if (st.reader.status_label && lv_obj_is_valid(st.reader.status_label)) {
            lv_label_set_text(st.reader.status_label, "");
        }
        UpdateShelfQuietMeta();
    }
}

static void PatchShelfCellSelection(lv_obj_t* cell, bool list) {
    // 封面格和列表行都将浮动勾选框放在最后，跳过空状态提示。
    if (!lv_obj_has_flag(cell, LV_OBJ_FLAG_CLICKABLE) || !lv_obj_get_child_count(cell)) {
        return;
    }
    auto* check = lv_obj_get_child(cell, -1);
    if (!lv_obj_has_flag(check, LV_OBJ_FLAG_FLOATING)) {
        return;
    }
    const auto& shelf = Book_State().shelf;
    const bool multi = shelf.shelf_multi;
    const bool quiet = !shelf.reading_layout;
    const bool visible = !lv_obj_has_flag(check, LV_OBJ_FLAG_HIDDEN);
    if (visible != multi) {
        lv_obj_set_flag(check, LV_OBJ_FLAG_HIDDEN, !multi);
        if (list) {
            // 保留图标的布局宽度，勾选时不挪动名称与副行。
            lv_obj_set_style_opa(lv_obj_get_child(cell, 0), multi ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
        } else if (quiet && lv_obj_get_child_count(cell) >= 2) {
            // 封面网格多选态隐去下方书名行，封面坐标保持不变
            auto* title = lv_obj_get_child(cell, 1);
            if (lv_obj_check_type(title, &lv_label_class)) {
                lv_obj_set_flag(title, LV_OBJ_FLAG_HIDDEN, multi);
            }
        }
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(cell)));
    const bool selected = multi && ShelfItemSelected(index);
    if (!quiet) {
        const bool was_selected = lv_obj_get_child_count(check) != 0;
        if (list && was_selected != selected) {
            lv_obj_set_style_bg_opa(cell, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        ScreenSetSelectionCheckMark(check, Book_ItemFont(), selected);
        return;
    }
    if (list) {
        lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
    }
    // 普通主题勾选圆：未选白底 2px 细框，选中黑底白 √，位置固定在封面内右上角/行左槽
    ScreenSetSelectionCheckMark(check, UiFont(UiFontRole::Caption), selected);
    lv_obj_set_style_bg_color(check, selected ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(check, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(check, UiColorForeground(), 0);
    if (auto* mark = lv_obj_get_child_by_type(check, 0, &lv_label_class)) {
        lv_obj_set_style_text_color(mark, selected ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_center(mark);
    }
}

static void PatchShelfVisibleCheckMarks() {
    const auto& shelf = Book_State().shelf;
    if (!shelf.list_body || !lv_obj_is_valid(shelf.list_body)) {
        return;
    }
    UpdateShelfSelectionTitle();
    if (shelf.shelf_multi && (shelf.directory_loading || shelf.loaded_page != shelf.list_page)) {
        return;
    }
    const bool list = shelf.shelf_view == kBookReaderShelfViewList;
    lv_obj_t* host = shelf.list_body;
    // 滚动模式：list_body 下只有一层固定高度的内容容器，实际行在它里面。
    if (lv_obj_get_child_count(host) == 1) {
        lv_obj_t* only = lv_obj_get_child(host, 0);
        if (only != nullptr && !lv_obj_has_flag(only, LV_OBJ_FLAG_CLICKABLE) && lv_obj_get_child_count(only) > 0) {
            host = only;
        }
    }
    const uint32_t rows = lv_obj_get_child_count(host);
    for (uint32_t i = 0; i < rows; ++i) {
        auto* row = lv_obj_get_child(host, i);
        if (list) {
            PatchShelfCellSelection(row, true);
            continue;
        }
        if (lv_obj_has_flag(row, LV_OBJ_FLAG_CLICKABLE)) {
            PatchShelfCellSelection(row, false);
            continue;
        }
        const uint32_t count = lv_obj_get_child_count(row);
        for (uint32_t j = 0; j < count; ++j) {
            PatchShelfCellSelection(lv_obj_get_child(row, j), false);
        }
    }
}

void RequestShelfCheckMarksPaint() {
    if (s_shelf_check_paint.paint == nullptr) {
        s_shelf_check_paint.paint = PatchShelfVisibleCheckMarks;
    }
    ScreenPaintCoalesceRequestDebounced(&s_shelf_check_paint, kShelfCheckPaintDebounceUs);
}

void RefreshShelfFooterMode() {
    auto& st = Book_State();
    const bool multi = st.shelf.shelf_multi;
    if (st.shelf.multi_bar) {
        lv_obj_set_flag(st.shelf.multi_bar, LV_OBJ_FLAG_HIDDEN, !multi);
    }
    if (st.shelf.reading_layout) {
        RefreshShelfViewToggleUi();
    } else {
        // 普通主题：页码已由底部滚动进度条替代；多选时隐藏进度条，只留居中的「取消 · 全选 · 删除」动作栏
        if (st.shelf.list_footer && lv_obj_is_valid(st.shelf.list_footer)) {
            lv_obj_set_flag(st.shelf.list_footer, LV_OBJ_FLAG_HIDDEN, true);
        }
        if (st.shelf.shelf_progress_track && lv_obj_is_valid(st.shelf.shelf_progress_track)) {
            lv_obj_set_flag(st.shelf.shelf_progress_track, LV_OBJ_FLAG_HIDDEN, multi);
        }
        if (multi && st.shelf.multi_bar && lv_obj_is_valid(st.shelf.multi_bar)) {
            lv_obj_set_size(st.shelf.multi_bar, kQuietShelfW, 64);
            lv_obj_align(st.shelf.multi_bar, LV_ALIGN_TOP_LEFT, kQuietShelfMx, 0);
            lv_obj_move_foreground(st.shelf.multi_bar);
        }
        UpdateShelfQuietMeta();
    }
    PatchShelfVisibleCheckMarks();
}

void ExitShelfMultiMode() {
    CancelShelfDelete();
    ScreenPaintCoalesceReset(&s_shelf_check_paint);
    auto& st = Book_State();
    st.shelf.shelf_multi = false;
    st.shelf.shelf_selected.clear();
    RefreshShelfFooterMode();
}

void EnterShelfMultiModeSelect(int idx) {
    auto& st = Book_State();
    st.shelf.shelf_multi = true;
    st.shelf.shelf_selected.clear();
    if (idx >= 0) {
        ToggleShelfItemSelected(idx);
    }
    RefreshShelfFooterMode();
}

void OnShelfMultiCancel(lv_event_t* /*e*/) {
    if (ShelfDeleteBusy()) {
        CancelShelfDelete();
        Book_State().shelf.delete_stopping = true;
        RefreshShelfFooterMode();
        return;
    }
    ExitShelfMultiMode();
}

void OnShelfMultiSelectAll(lv_event_t* /*e*/) {
    auto& st = Book_State();
    if (!st.shelf.shelf_multi || ShelfDeleteBusy()) {
        return;
    }

    if (st.shelf.directory_loading) {
        return;
    }
    const int n = static_cast<int>(st.shelf.books.size());
    const bool clear = n > 0 && std::all_of(st.shelf.books.begin(), st.shelf.books.end(), [&](const BookInfo& book) {
                           return ShelfItemSelected(static_cast<int>(&book - st.shelf.books.data()));
                       });
    for (int i = 0; i < n; ++i) {
        if (ShelfItemSelected(i) == clear) {
            ToggleShelfItemSelected(i);
        }
    }
    RequestShelfCheckMarksPaint();
}

void OnShelfMultiRemove(lv_event_t* /*e*/) {
    auto& st = Book_State();
    if (!st.shelf.shelf_multi || st.reader.opening.load()) {
        return;
    }

    if (!st.shelf.shelf_selected.empty()) {
        ScreenConfirmDelete(st.shelf.list_scr, [] { StartShelfDelete(); });
    }
}

void OnBookRowLongPressed(lv_event_t* e) {
    if (ShelfDeleteBusy() || Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    if (st.reader.opening.load()) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index < 0 || index >= static_cast<int>(st.shelf.books.size())) {
        return;
    }
    if (!st.shelf.shelf_multi) {
        EnterShelfMultiModeSelect(index);
        return;
    }
    ToggleShelfItemSelected(index);
    RequestShelfCheckMarksPaint();
}

void OnBookRowClicked(lv_event_t* e) {
    if (Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (st.shelf.shelf_multi) {
        ToggleShelfItemSelected(index);
        RequestShelfCheckMarksPaint();
        return;
    }
    if (lv_async_call(OpenShelfBookAsync, reinterpret_cast<void*>(static_cast<intptr_t>(index))) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "operation=navigate stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}
