#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <lvgl.h>
#include "ui/common/widgets/screen_text.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "assets/lang_config.h"
#include "business/reader/reader.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/common/drawing/font/ui_fonts.h"

namespace {

constexpr lv_coord_t kQuietFrameInset = kQuietShelfCoverBorder + kQuietShelfCoverPad; // 6px：外框 + 内白边

// 普通主题书架文件夹占位：r=14 圆角细框内画线条文件夹折角轮廓（lv_line 封闭折线，无位图遮罩）
void AddQuietFolderIcon(lv_obj_t* host, lv_coord_t w, lv_coord_t h) {
    constexpr lv_coord_t fw = 78, fh = 58;
    const lv_coord_t cx = w / 2, cy = static_cast<lv_coord_t>(h * 0.42);
    const lv_coord_t fx = cx - fw / 2 - kQuietFrameInset; // 相对 host 内容盒坐标
    const lv_coord_t fy = cy - fh / 2 - kQuietFrameInset;
    static const lv_point_precise_t pts[] = {
        {2, fh + 2}, {2, 2}, {26, 2}, {36, 12}, {fw + 2, 12}, {fw + 2, fh + 2}, {2, fh + 2},
    };
    auto* line = lv_line_create(host);
    lv_line_set_points(line, pts, 7);
    lv_obj_set_pos(line, fx - 2, fy - 2);
    lv_obj_set_style_line_width(line, 3, 0);
    lv_obj_set_style_line_color(line, UiColorForeground(), 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(line);
}

}  // namespace

lv_coord_t ReadingCoverCaptionHeight() {
    return std::max<lv_coord_t>(ReadingY(62), ScreenTextHeight(UiFont(UiFontRole::Caption)) + ReadingY(24));
}

lv_obj_t* CreateReadingCoverCaption(lv_obj_t* parent, const std::string& title, lv_coord_t width, int pct_x10,
                                     bool directory) {
    const int inset = ReadingX(4);
    const int inner = width - 2 * inset;
    auto* caption = lv_obj_create(parent);
    lv_obj_remove_style_all(caption);
    const int height = ReadingCoverCaptionHeight();
    lv_obj_set_size(caption, width, height);
    lv_obj_align(caption, LV_ALIGN_BOTTOM_MID, 0, 0);
    ReadingSetSurface(caption, directory ? ReadingSurface::FolderTitle : ReadingSurface::Standard);
    Book_DisableScroll(caption);
    lv_obj_clear_flag(caption, LV_OBJ_FLAG_CLICKABLE);
    EpdSetContentRole(caption, EpdContentRole::UiAntialias);

    if (pct_x10 < 0) {
        ReadingLine(caption, title.c_str(), UiFontRole::Caption, inset, 0, inner, height, LV_TEXT_ALIGN_CENTER);
        return caption;
    }
    // 固定预留完整百分比宽度，异步更新进度时书名保持原位。
    const int percent_w = ScreenMeasureTextWidth(UiFont(UiFontRole::Caption), "100%");
    const int title_w = inner - percent_w - ReadingX(4);
    const int line_h = height - ReadingY(22);
    ReadingLine(caption, title.c_str(), UiFontRole::Caption, inset, 0, title_w, line_h);
    ReadingLine(caption, "", UiFontRole::Caption, width - inset - percent_w, 0, percent_w, line_h,
                LV_TEXT_ALIGN_RIGHT);
    auto* progress = lv_bar_create(caption);
    lv_obj_remove_style_all(progress);
    lv_obj_set_size(progress, width - 2 * ReadingX(10), ReadingY(9));
    lv_obj_align(progress, LV_ALIGN_BOTTOM_MID, 0, -ReadingY(9));
    lv_bar_set_range(progress, 0, 1000);
    lv_obj_set_style_radius(progress, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(progress, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(progress, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(progress, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_clear_flag(progress, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(progress);
    UpdateReadingCoverProgress(caption, pct_x10);
    return caption;
}

void UpdateReadingCoverProgress(lv_obj_t* caption, int pct_x10) {
    const int progress = std::clamp(pct_x10, 0, 1000);
    if (auto* bar = lv_obj_get_child_by_type(caption, 0, &lv_bar_class)) {
        lv_bar_set_value(bar, progress, LV_ANIM_OFF);
    }
    if (auto* value = lv_obj_get_child_by_type(caption, 1, &lv_label_class)) {
        lv_label_set_text_fmt(value, "%d%%", progress / 10);
    }
}

lv_obj_t* CreateCoverSlot(lv_obj_t* parent, const BookInfo& info, lv_coord_t w, lv_coord_t h, bool directory) {
    lv_obj_t* host = lv_obj_create(parent);
    lv_obj_remove_style_all(host);
    lv_obj_set_size(host, w, h);
    const auto& shelf = Book_State().shelf;
    const bool quiet_shelf = !shelf.reading_layout && shelf.back_root == BookUiState::NavRoot::kShelf;
    if (quiet_shelf) {
        lv_obj_set_style_pad_all(host, kQuietShelfCoverPad, 0);
        StyleBookCoverRoundedFrame(host, UiSx(10), kQuietShelfCoverBorder);
    } else if (shelf.reading_layout && lv_obj_get_screen(parent) == shelf.list_scr) {
        ReadingSetSurface(host, directory ? ReadingSurface::FolderPreview : ReadingSurface::Standard);
        EpdSetContentRole(host, EpdContentRole::UiAntialias);
    } else {
        lv_obj_set_style_pad_all(host, kCoverFrameBorder, 0);
        lv_obj_set_style_bg_color(host, UiColorSurface(0xF0F0F0), 0);
        StyleBookCoverFrame(host, false);
    }
    lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(host);

    lv_obj_t* ph_lbl = lv_label_create(host);
    lv_obj_remove_style_all(ph_lbl);
    lv_label_set_text(ph_lbl, directory ? LangString_BOOK_FOLDER : FormatLabel(info.format));
    lv_obj_set_style_text_font(ph_lbl, quiet_shelf ? UiFont(UiFontRole::Caption) : Book_ListFont(), 0);
    lv_obj_set_style_text_color(ph_lbl, UiColorForeground(), 0);
    if (quiet_shelf && directory) {
        AddQuietFolderIcon(host, w, h);
        const lv_coord_t lw = w - 2 * kQuietFrameInset;
        const lv_coord_t lh = UiFont(UiFontRole::Caption)->line_height;
        lv_obj_set_size(ph_lbl, lw, lh);
        lv_label_set_long_mode(ph_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ph_lbl, LV_TEXT_ALIGN_CENTER, 0);
        // 外框内 y=150 处起画文字，对应原型 SVG「文件夹」基线 177
        lv_obj_set_pos(ph_lbl, 0, 150 - kQuietFrameInset);
    } else if (directory) {
        lv_obj_set_width(ph_lbl, std::max<int>(1, w - 2 * (kCoverSpineInset + kCoverFrameBorder + 8)));
        lv_label_set_long_mode(ph_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ph_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(ph_lbl);
    } else {
        lv_obj_center(ph_lbl);
    }
    lv_obj_clear_flag(ph_lbl, LV_OBJ_FLAG_CLICKABLE);
    return host;
}

// 书架 / 最近阅读：封面 + 可选书名
lv_obj_t* CreateBookCoverCell(lv_obj_t* parent, const BookInfo& info, int index, lv_coord_t cell_w, lv_coord_t cover_h,
                              std::vector<std::unique_ptr<RasterImage>>& cover_store, bool long_press_delete,
                              lv_coord_t title_gap, bool show_title, bool directory) {
    auto& st = Book_State();
    lv_obj_t* cell = lv_obj_create(parent);
    lv_obj_remove_style_all(cell);
    lv_obj_set_width(cell, cell_w);
    lv_obj_set_height(cell, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(cell, show_title ? title_gap : 0, 0);
    lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(cell);
    lv_obj_set_user_data(cell, reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    HapticAttachClick(cell);
    lv_obj_add_event_cb(cell, directory ? OnShelfFolderClicked : OnBookRowClicked,
                        long_press_delete ? LV_EVENT_SHORT_CLICKED : LV_EVENT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    if (long_press_delete) {
        lv_obj_add_event_cb(cell, OnBookRowLongPressed, LV_EVENT_LONG_PRESSED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    }

    const bool reading = st.shelf.reading_layout;
    if (!reading && st.shelf.back_root == BookUiState::NavRoot::kShelf) {
        // 普通主题「留白·静读」网格：cell_w=192 内封面 172×240 居中（x=10），书名 25px 居中，勾选圈 30×30 内嵌
        lv_obj_set_style_layout(cell, LV_LAYOUT_NONE, 0);
        lv_obj_set_size(cell, cell_w, kQuietShelfCellH);
        auto* host = CreateCoverSlot(cell, info, kQuietShelfCoverW, kQuietShelfCoverH, directory);
        lv_obj_set_pos(host, (cell_w - kQuietShelfCoverW) / 2, 0);
        if (!directory) {
            cover_store.push_back(std::make_unique<RasterImage>());
            const lv_coord_t iw = kQuietShelfCoverW - 2 * kQuietFrameInset;
            const lv_coord_t ih = kQuietShelfCoverH - 2 * kQuietFrameInset;
            EnqueueListCoverFill(info, iw, ih, host, cover_store.back().get());
        }
        if (show_title) {
            const lv_font_t* f25 = UiFont(UiFontRole::Caption);
            auto* title = lv_label_create(cell);
            lv_obj_remove_style_all(title);
            lv_obj_set_size(title, cell_w, f25->line_height);
            lv_obj_set_pos(title, 0, kQuietShelfCoverH + 10); // 盒中心 y=265，与原型 248+(34/2) 对齐
            lv_obj_set_style_text_font(title, f25, 0);
            lv_obj_set_style_text_color(title, UiColorForeground(), 0);
            lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
            lv_label_set_text(title, info.title.c_str());
            lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
        }
        if (long_press_delete) {
            const lv_font_t* f25 = UiFont(UiFontRole::Caption);
            auto* check = ScreenCreateSelectionCheckbox(cell, kQuietShelfCheckSize, f25, false);
            lv_obj_set_style_border_width(check, 2, 0);
            lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(check, UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(check, LV_OPA_COVER, 0);
            lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
            lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
            // 封面右缘局部 x=182，内缩 8px 后圆右缘为 174 → 圆左缘 144
            lv_obj_set_pos(check, kQuietShelfCoverW + (cell_w - kQuietShelfCoverW) / 2 - 8 - kQuietShelfCheckSize, 8);
        }
        return cell;
    }
    auto* host = CreateCoverSlot(cell, info, cell_w, cover_h, directory);
    if (reading && directory) {
        EnqueueListCoverFill(info, cell_w, cover_h, host, nullptr);
    } else if (!directory) {
        cover_store.push_back(std::make_unique<RasterImage>());
        EnqueueListCoverFill(info, reading ? cell_w : CoverFrameInner(cell_w), reading ? cover_h : CoverFrameInner(cover_h),
                             host, cover_store.back().get());
    }

    const int pct_x10 =
        !directory && st.shelf.back_root != BookUiState::NavRoot::kShelf && BookReaderPrefsShowShelfProgress() != 0
            ? Book_CachedProgressX10OrZero(info.path.c_str())
            : -1;
    if (pct_x10 >= 0) {
        lv_obj_t* badge = Book_CreateProgressPctBadge(host, pct_x10);
        if (badge != nullptr) {
            // 相对书脊第二条竖线内侧再留空（外框 + 书脊 inset + 线宽 + 间隙）
            const lv_coord_t left = kCoverSpineInset + kCoverFrameBorder + 4;
            lv_obj_align(badge, LV_ALIGN_TOP_LEFT, left, 8);
        }
    }

    if (reading) {
        lv_obj_set_style_layout(cell, LV_LAYOUT_NONE, 0);
        lv_obj_set_height(cell, cover_h + ReadingCoverCaptionHeight());
        lv_obj_set_style_radius(cell, ReadingX(9), 0);
        lv_obj_set_style_clip_corner(cell, true, 0);
        CreateReadingCoverCaption(cell, info.title, cell_w,
                                  directory ? -1 : Book_CachedProgressX10OrZero(info.path.c_str()), directory);
    } else if (show_title) {
        const lv_font_t* item_font = Book_ItemFont();
        lv_obj_t* title = lv_label_create(cell);
        lv_obj_set_width(title, cell_w);
        lv_obj_set_style_text_font(title, item_font, 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        const std::string clipped = ScreenEllipsizeText(info.title, item_font, cell_w);
        lv_label_set_text(title, clipped.c_str());
        lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    }
    if (long_press_delete) {
        const auto size = reading ? kShelfCheckSize : kShelfCoverCheckSize;
        auto* check = ScreenCreateSelectionCheckbox(cell, size, Book_ItemFont(), false);
        lv_obj_set_style_border_width(check, 2, 0);
        lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
        lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        if (reading) {
            lv_obj_align(check, LV_ALIGN_TOP_RIGHT, -ReadingX(7), ReadingY(7));
        } else {
            lv_obj_set_pos(check, cell_w - kShelfCoverCheckSize / 2, 0);
        }
    }

    return cell;
}
