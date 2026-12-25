#include <algorithm>
#include <cstdio>
#include <cstring>
#include <lvgl.h>
#include "ui/apps/book/shelf/book_home.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/widgets/screen_common.h"

// 「留白·静读」首页布局常量（对齐 ui-preview/spec/book_home_quiet.json，单位为 680x1212 内容区像素）
namespace {
constexpr lv_coord_t kQuietMx = 32;                 // 页面左右边距，右边界 x=648
constexpr lv_coord_t kQuietContentW = 616;          // 内容宽 680 - 2*32（精确像素，勿用非 constexpr 的 LV_HOR_RES）
constexpr lv_coord_t kQuietCoverRadius = UiSx(10);  // 原型 r=14（UiSx(10) 在 680 宽下即为 14）
constexpr lv_coord_t kQuietCoverBorder = 2;         // 封面细外框 2px
constexpr lv_coord_t kQuietCoverPad = 4;            // 封面图与内框之间的白边
constexpr lv_coord_t kQuietBtnRadius = 10;          // 「继续阅读」按钮圆角 r=10
constexpr lv_coord_t kQuietBarRadius = 6;           // 周柱圆角 r=6
constexpr lv_coord_t kQuietRecentGap = 20;          // 最近阅读列间距
constexpr int kQuietRecentSlots = 3;

struct BookHomeProgressWidgets {
    lv_obj_t* root = nullptr;
    lv_obj_t* label = nullptr;                    // 主进度百分比文字（如 47%）
    lv_obj_t* fill = nullptr;                     // 主进度条内芯
    lv_obj_t* mini_fills[kQuietRecentSlots] = {}; // 最近阅读小进度条内芯
    int bar_width = 0;                            // 主进度条外框宽
    int mini_bar_width = 0;                       // 小进度条外框宽
    int indices[kQuietRecentSlots] = {-1, -1, -1};
};

BookHomeProgressWidgets home_progress;

// 单行点省略文字，在原型的 (x,y,w,h) 盒内垂直居中，与 HTML .txt 的 align-items:center 对齐
lv_obj_t* HomeLabel(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h, const char* text,
                    const lv_font_t* font, lv_text_align_t align, lv_color_t color) {
    auto* lbl = lv_label_create(parent);
    lv_obj_remove_style_all(lbl);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
    lv_obj_set_style_text_align(lbl, align, 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    const lv_coord_t lh = (font != nullptr && font->line_height > 0) ? font->line_height : 30;
    lv_obj_set_size(lbl, w, lh);
    lv_obj_set_pos(lbl, x, y + (h - lh) / 2);
    lv_label_set_text(lbl, text != nullptr ? text : "");
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return lbl;
}

lv_obj_t* HomeBox(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h, lv_color_t bg,
                  lv_coord_t radius) {
    auto* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, h);
    lv_obj_set_style_bg_color(box, bg, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(box);
    return box;
}

// 细胶囊进度条：外框 2px 墨线 + 内缩 1px 居中内芯（子控件坐标相对轨道内容盒，天然避开边框）
lv_obj_t* HomePillBar(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h, int pct,
                      lv_obj_t** fill_out) {
    constexpr lv_coord_t kBw = 2;
    constexpr lv_coord_t kInset = 1;
    auto* track = lv_obj_create(parent);
    lv_obj_remove_style_all(track);
    lv_obj_set_pos(track, x, y);
    lv_obj_set_size(track, w, h);
    lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(track, kBw, 0);
    lv_obj_set_style_border_color(track, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, h / 2, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(track);
    EpdSetContentRole(track, EpdContentRole::UiMonochrome);

    const lv_coord_t avail_h = std::max<lv_coord_t>(1, h - 2 * kBw - 2 * kInset);
    const lv_coord_t avail_w = std::max<lv_coord_t>(1, w - 2 * kBw - 2 * kInset);
    const lv_coord_t fw = avail_w * std::clamp(pct, 0, 100) / 100;
    auto* fill = HomeBox(track, kInset, kInset, std::max<lv_coord_t>(1, fw), avail_h, UiColorForeground(), avail_h / 2);
    if (pct <= 0 || fw <= 0) {
        lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
    }
    if (fill_out != nullptr) {
        *fill_out = fill;
    }
    return track;
}

void AttachOpenBook(lv_obj_t* obj, int book_index) {
    if (book_index < 0) {
        return;
    }
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(obj);
    lv_obj_add_event_cb(obj, OnBookRowClicked, LV_EVENT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(book_index)));
}

}  // namespace

void RenderReadingHome() {
    auto& st = Book_State();
    if (st.shelf.list_body == nullptr) {
        return;
    }
    home_progress = {};

    // 先拆控件再释放封面，避免 lv_image 引用失效
    lv_obj_clean(st.shelf.list_body);
    st.shelf.recent_covers.clear();
    st.shelf.recent_covers.reserve(kQuietRecentSlots + 1);
    Book_DisableScroll(st.shelf.list_body);

    if (st.shelf.list_footer != nullptr) {
        lv_label_set_text(st.shelf.list_footer, "");
        lv_obj_add_flag(st.shelf.list_footer, LV_OBJ_FLAG_HIDDEN);
    }

    const auto week_stats = BookHomeSnapshotLoadWeekStats();
    const HomeStats stats = CollectHomeStats(st.shelf.books);
    const auto& books = st.shelf.books;

    lv_obj_t* list_body = st.shelf.list_body;
    lv_obj_t* body = lv_obj_get_parent(list_body);
    // 不改外层 body 内边距，仅将 list_body 设为绝对布局；原型坐标 -> list_body 局部坐标：
    // list_body 位于 body 内容盒 (0,0)，即屏幕内容区 (kListPad, ScreenStatusBarHeight + kListPad)
    const lv_coord_t ox = kListPad;
    const lv_coord_t oy = ScreenStatusBarHeight() + kListPad;
    const lv_coord_t list_h = LV_VER_RES - oy - (kListPad + kHomeBottomPad);
    lv_obj_set_flex_grow(list_body, 0);
    lv_obj_set_size(list_body, LV_HOR_RES - 2 * kListPad, list_h);
    lv_obj_set_pos(list_body, 0, 0);
    lv_obj_set_style_layout(list_body, LV_LAYOUT_NONE, 0);
    lv_obj_set_style_bg_opa(list_body, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(list_body, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    auto X = [ox](int px) { return px - ox; };
    auto Y = [oy](int py) { return py - oy; };

    home_progress.root = st.shelf.list_scr;

    const lv_font_t* font30 = Book_ListFont();                              // Large 30px
    const lv_font_t* font30_b = UiFont(UiFontRole::LargeEmphasis);          // 30px 粗体
    const lv_font_t* font25 = UiFont(UiFontRole::Caption);                  // 25px
    const lv_color_t fg = UiColorForeground();
    const lv_color_t bg = UiColorBackground();
    const lv_font_t* f30b = font30_b != nullptr ? font30_b : font30;
    const lv_font_t* f25 = font25 != nullptr ? font25 : font30;

    // ---- 顶栏：左标题「阅读」+ 右无边框同步入口 ----
    HomeLabel(list_body, X(kQuietMx), Y(80), 160, 44, LangString_BOOK_HOME_HEAD_TITLE, f30b, LV_TEXT_ALIGN_LEFT, fg);

    auto* sync_box = lv_obj_create(list_body);
    lv_obj_remove_style_all(sync_box);
    lv_obj_set_pos(sync_box, X(kQuietMx + kQuietContentW - 260), Y(80));
    lv_obj_set_size(sync_box, 260, 44);
    lv_obj_set_style_bg_opa(sync_box, LV_OPA_TRANSP, 0);
    Book_DisableScroll(sync_box);
    lv_obj_add_flag(sync_box, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(sync_box);
    lv_obj_add_event_cb(sync_box, OnReadingSyncClicked, LV_EVENT_CLICKED, nullptr);

    // 右侧图标紧贴内容右边界 648（容器内 x=260），文字在图标左侧 8px 右对齐
    auto* sync_icon = lv_image_create(sync_box);
    lv_image_set_src(sync_icon, HomeIconSource("A:ic_app_home_cloud.spng"));
    lv_obj_set_size(sync_icon, UiSx(20), UiSx(20));
    lv_image_set_inner_align(sync_icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_style_image_recolor(sync_icon, fg, 0);
    lv_obj_set_style_image_recolor_opa(sync_icon, LV_OPA_COVER, 0);
    lv_obj_set_pos(sync_icon, 260 - UiSx(20), (44 - UiSx(20)) / 2);
    lv_obj_clear_flag(sync_icon, LV_OBJ_FLAG_CLICKABLE);

    HomeLabel(sync_box, 260 - UiSx(20) - 8 - 140, 0, 140, 44, LangString_BOOK_READING_SYNC, f25, LV_TEXT_ALIGN_RIGHT,
              fg);

    // ---- Hero：在读书封面 + 进度/书名 + 主行动按钮 ----
    constexpr int hx = 32, hy = 156, hw = 208, hh = 292;
    const bool has_cont = stats.continue_index >= 0 && stats.continue_index < static_cast<int>(books.size());
    const BookInfo* cont_book = has_cont ? &books[static_cast<size_t>(stats.continue_index)] : nullptr;

    auto make_cover_host = [&](lv_obj_t* parent, const BookInfo& info, lv_coord_t w, lv_coord_t h) {
        auto* host = lv_obj_create(parent);
        lv_obj_remove_style_all(host);
        lv_obj_set_size(host, w, h);
        lv_obj_set_style_pad_all(host, kQuietCoverPad, 0);
        StyleBookCoverRoundedFrame(host, kQuietCoverRadius, kQuietCoverBorder);
        Book_DisableScroll(host);
        lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);

        // 封面异步加载完成前的占位文字（ApplyListCoverImage 会自动隐藏 label 子节点）
        auto* ph = lv_label_create(host);
        lv_obj_remove_style_all(ph);
        lv_label_set_text(ph, FormatLabel(info.format));
        lv_obj_set_style_text_font(ph, font30, 0);
        lv_obj_set_style_text_color(ph, fg, 0);
        lv_obj_center(ph);
        lv_obj_clear_flag(ph, LV_OBJ_FLAG_CLICKABLE);

        st.shelf.recent_covers.push_back(std::make_unique<RasterImage>());
        const lv_coord_t inner_w = w - 2 * (kQuietCoverBorder + kQuietCoverPad);
        const lv_coord_t inner_h = h - 2 * (kQuietCoverBorder + kQuietCoverPad);
        EnqueueListCoverFill(info, inner_w, inner_h, host, st.shelf.recent_covers.back().get());
        return host;
    };

    if (cont_book != nullptr) {
        auto* hero_cover = make_cover_host(list_body, *cont_book, hw, hh);
        lv_obj_set_pos(hero_cover, X(hx), Y(hy));
        AttachOpenBook(hero_cover, stats.continue_index);
    } else {
        // 无可续读书籍时保留空白圆角封面框，保证版面骨架稳定
        auto* empty = lv_obj_create(list_body);
        lv_obj_remove_style_all(empty);
        lv_obj_set_pos(empty, X(hx), Y(hy));
        lv_obj_set_size(empty, hw, hh);
        StyleBookCoverRoundedFrame(empty, kQuietCoverRadius, kQuietCoverBorder);
        Book_DisableScroll(empty);
        HomeLabel(empty, 16, 0, hw - 32, hh, LangString_BOOK_NO_CONTINUE, f25, LV_TEXT_ALIGN_CENTER, fg);
    }

    const lv_coord_t rx = 268, rw = 380;  // 右栏左缘 268，右缘 268+380=648
    HomeLabel(list_body, X(rx), Y(hy), rw, 32, LangString_BOOK_HOME_NOW_READING, f25, LV_TEXT_ALIGN_LEFT, fg);
    HomeLabel(list_body, X(rx), Y(hy + 36), rw, 42, cont_book != nullptr ? cont_book->title.c_str() : LangString_BOOK_NO_CONTINUE,
              f30b, LV_TEXT_ALIGN_LEFT, fg);

    char sub_text[64] = {};
    if (cont_book != nullptr) {
        if (stats.continue_seconds > 0) {
            char dur[24];
            FormatHomeDurationShort(dur, sizeof(dur), stats.continue_seconds);
            std::snprintf(sub_text, sizeof(sub_text), "%s  ·  %s", FormatLabel(cont_book->format), dur);
        } else {
            std::snprintf(sub_text, sizeof(sub_text), "%s", FormatLabel(cont_book->format));
        }
    }
    HomeLabel(list_body, X(rx), Y(hy + 82), rw, 32, sub_text, f25, LV_TEXT_ALIGN_LEFT, fg);

    HomeLabel(list_body, X(rx), Y(hy + 134), 240, 34, LangString_BOOK_HOME_READ_PROGRESS, f25, LV_TEXT_ALIGN_LEFT, fg);
    char pct_text[16] = "0%";
    const int cont_pct = has_cont && stats.continue_progress_x10 >= 0 ? std::clamp(stats.continue_progress_x10 / 10, 0, 100) : 0;
    std::snprintf(pct_text, sizeof(pct_text), "%d%%", cont_pct);
    home_progress.label =
        HomeLabel(list_body, X(rx + rw - 120), Y(hy + 130), 120, 38, pct_text, f30b, LV_TEXT_ALIGN_RIGHT, fg);

    home_progress.bar_width = rw;
    auto* hero_bar = HomePillBar(list_body, X(rx), Y(hy + 176), rw, 12, cont_pct, &home_progress.fill);
    AttachOpenBook(hero_bar, stats.continue_index);

    // 主按钮：纯黑底 + r=10 小圆角 + 白字，底边与封面底边对齐（y = hy + hh - 76 = 372）
    auto* cont_btn = lv_obj_create(list_body);
    lv_obj_remove_style_all(cont_btn);
    lv_obj_set_pos(cont_btn, X(rx), Y(hy + hh - 76));
    lv_obj_set_size(cont_btn, rw, 76);
    lv_obj_set_style_bg_color(cont_btn, fg, 0);
    lv_obj_set_style_bg_opa(cont_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cont_btn, kQuietBtnRadius, 0);
    EpdSetContentRole(cont_btn, EpdContentRole::UiMonochrome);
    if (has_cont) {
        lv_obj_add_flag(cont_btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(cont_btn);
        lv_obj_add_event_cb(cont_btn, OnContinueReadingClicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(stats.continue_index)));
    }
    auto* btn_lbl = lv_label_create(cont_btn);
    lv_obj_remove_style_all(btn_lbl);
    lv_label_set_text(btn_lbl, LangString_BOOK_CONTINUE);
    lv_obj_set_style_text_font(btn_lbl, font30, 0);
    lv_obj_set_style_text_color(btn_lbl, bg, 0);
    lv_obj_center(btn_lbl);
    lv_obj_clear_flag(btn_lbl, LV_OBJ_FLAG_CLICKABLE);

    // ---- 本周阅读：标题与大数字同行 + 动态量程圆角柱图 + 一行累计文字 ----
    constexpr int wy = 496;
    HomeLabel(list_body, X(kQuietMx), Y(wy), 240, 40, LangString_BOOK_WEEK_READING, f30b, LV_TEXT_ALIGN_LEFT, fg);

    char week_text[48];
    const double week_minutes =
        static_cast<double>(week_stats.valid ? week_stats.total_seconds : week_stats.undated_seconds) / 60.0;
    std::snprintf(week_text, sizeof(week_text), LangString_BOOK_MINUTES_FMT, week_minutes);
    HomeLabel(list_body, X(kQuietMx + kQuietContentW - 260), Y(wy), 260, 40, week_text, f30b, LV_TEXT_ALIGN_RIGHT, fg);

    // 动态量程：本周最长一天铺满 max_bar_h=88px（替代原版固定 24h 量程导致柱子过矮）
    constexpr int kBaseline = 640;
    constexpr int kMaxBarH = 88;
    uint32_t max_sec = 0;
    for (int i = 0; i < 7; ++i) {
        max_sec = std::max<uint32_t>(max_sec, week_stats.seconds[i]);
    }
    const uint32_t scale_sec = max_sec > 0 ? max_sec : 1u;
    const int slot = kQuietContentW / 7;  // 616 / 7 = 88
    const char* days[] = {LangString_BOOK_WEEK_MON, LangString_BOOK_WEEK_TUE, LangString_BOOK_WEEK_WED,
                          LangString_BOOK_WEEK_THU, LangString_BOOK_WEEK_FRI, LangString_BOOK_WEEK_SAT,
                          LangString_BOOK_WEEK_SUN};
    for (int i = 0; i < 7; ++i) {
        constexpr int bw = 40;
        const int bx = kQuietMx + i * slot + (slot - bw) / 2;
        const uint32_t seconds = week_stats.seconds[i];
        if (seconds > 0) {
            const uint32_t scaled = static_cast<uint64_t>(std::min(seconds, scale_sec)) * kMaxBarH / scale_sec;
            const int bar_h = std::max<int>(20, static_cast<int>(scaled));
            auto* bar = HomeBox(list_body, X(bx), Y(kBaseline - bar_h), bw, bar_h, fg, kQuietBarRadius);
            EpdSetContentRole(bar, EpdContentRole::UiMonochrome);
        } else {
            // 零时长不画数字 0，仅留一小段平直基线
            auto* tick = HomeBox(list_body, X(bx + (bw - 20) / 2), Y(kBaseline - 3), 20, 3, fg, 0);
            EpdSetContentRole(tick, EpdContentRole::UiMonochrome);
        }
        HomeLabel(list_body, X(kQuietMx + i * slot), Y(kBaseline + 10), slot, 32, days[i], f25, LV_TEXT_ALIGN_CENTER, fg);
    }

    char total_dur[24];
    FormatHomeDurationShort(total_dur, sizeof(total_dur), stats.total_seconds);
    char total_line[80];
    std::snprintf(total_line, sizeof(total_line), LangString_BOOK_HOME_TOTAL_LINE_FMT, total_dur, stats.finished_count);
    HomeLabel(list_body, X(kQuietMx), Y(694), kQuietContentW, 34, total_line, f25, LV_TEXT_ALIGN_LEFT, fg);

    // ---- 最近阅读：右上文字入口 + 三本等距封面与小进度条 ----
    constexpr int ry = 776;
    HomeLabel(list_body, X(kQuietMx), Y(ry), 240, 44, LangString_BOOK_RECENT, f30b, LV_TEXT_ALIGN_LEFT, fg);

    auto* shelf_link = lv_obj_create(list_body);
    lv_obj_remove_style_all(shelf_link);
    lv_obj_set_pos(shelf_link, X(kQuietMx + kQuietContentW - 200), Y(ry));
    lv_obj_set_size(shelf_link, 200, 44);
    lv_obj_set_style_bg_opa(shelf_link, LV_OPA_TRANSP, 0);
    Book_DisableScroll(shelf_link);
    lv_obj_add_flag(shelf_link, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(shelf_link);
    lv_obj_add_event_cb(shelf_link, OnOpenShelfClicked, LV_EVENT_CLICKED, nullptr);
    char shelf_text[48];
    std::snprintf(shelf_text, sizeof(shelf_text), "%s >", LangString_BOOK_SHELF_TITLE);
    HomeLabel(shelf_link, 0, 0, 200, 44, shelf_text, f25, LV_TEXT_ALIGN_RIGHT, fg);

    constexpr int cw2 = (kQuietContentW - (kQuietRecentSlots - 1) * kQuietRecentGap) / kQuietRecentSlots;  // 192
    constexpr int ch2 = 268;
    constexpr int cy = 836;
    home_progress.mini_bar_width = 120;

    for (int k = 0; k < kQuietRecentSlots; ++k) {
        const int idx = (stats.has_recent && k < static_cast<int>(kBookHomeSnapshotRecentDisplayMax))
                            ? stats.recent_indices[k]
                            : -1;
        const int cx = kQuietMx + k * (cw2 + kQuietRecentGap);
        home_progress.indices[k] = idx;

        if (idx >= 0 && idx < static_cast<int>(books.size())) {
            const auto& info = books[static_cast<size_t>(idx)];
            auto* cell = lv_obj_create(list_body);
            lv_obj_remove_style_all(cell);
            lv_obj_set_pos(cell, X(cx), Y(cy));
            lv_obj_set_size(cell, cw2, ch2 + 14 + 34 + 8 + 10);
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
            Book_DisableScroll(cell);
            AttachOpenBook(cell, idx);

            auto* host = make_cover_host(cell, info, cw2, ch2);
            lv_obj_set_pos(host, 0, 0);

            HomeLabel(cell, 0, ch2 + 14, cw2, 34, info.title.c_str(), f25, LV_TEXT_ALIGN_CENTER, fg);

            int pct = Book_CachedProgressX10OrZero(info.path.c_str()) / 10;
            pct = std::clamp(pct, 0, 100);
            HomePillBar(cell, (cw2 - 120) / 2, ch2 + 56, 120, 10, pct, &home_progress.mini_fills[k]);
        } else {
            auto* host = lv_obj_create(list_body);
            lv_obj_remove_style_all(host);
            lv_obj_set_pos(host, X(cx), Y(cy));
            lv_obj_set_size(host, cw2, ch2);
            lv_obj_set_style_pad_all(host, kQuietCoverPad, 0);
            StyleBookCoverRoundedFrame(host, kQuietCoverRadius, kQuietCoverBorder);
            Book_DisableScroll(host);
            auto* lbl = HomeLabel(host, 12, 0, cw2 - 24, ch2, LangString_BOOK_NO_RECENT, f25, LV_TEXT_ALIGN_CENTER, fg);
            lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        }
    }
}

static bool UpdateContinueProgress(const HomeStats& stats) {
    if (home_progress.label == nullptr || home_progress.fill == nullptr || !lv_obj_is_valid(home_progress.label) ||
        !lv_obj_is_valid(home_progress.fill)) {
        return false;
    }
    const int percent = (stats.continue_index >= 0 && stats.continue_progress_x10 >= 0)
                            ? std::clamp(stats.continue_progress_x10 / 10, 0, 100)
                            : 0;
    char text[24];
    std::snprintf(text, sizeof(text), "%d%%", percent);

    bool changed = false;
    if (std::strcmp(lv_label_get_text(home_progress.label), text) != 0) {
        lv_label_set_text(home_progress.label, text);
        changed = true;
    }
    // 外框 2px + 内距 1px；fill 的 pos 相对轨道内容盒固定 (1,1)
    constexpr int kChrome = 2 * 2 + 2 * 1;
    const int inner_max_w = std::max(0, home_progress.bar_width - kChrome);
    const int fill_w = inner_max_w * percent / 100;
    if (fill_w <= 0) {
        if (!lv_obj_has_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN);
            changed = true;
        }
    } else {
        if (lv_obj_has_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_remove_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN);
            changed = true;
        }
        if (lv_obj_get_width(home_progress.fill) != fill_w) {
            lv_obj_set_width(home_progress.fill, fill_w);
            changed = true;
        }
    }
    return changed;
}

bool RefreshReadingHomeProgress() {
    const auto& shelf = Book_State().shelf;
    if (home_progress.root != lv_screen_active() || home_progress.root != shelf.list_scr ||
        shelf.back_root != BookUiState::NavRoot::kHome) {
        return false;
    }
    bool changed = UpdateContinueProgress(CollectHomeStats(shelf.books));
    constexpr int kChrome = 2 * 2 + 2 * 1;
    const int inner_max_w = std::max(0, home_progress.mini_bar_width - kChrome);
    for (int i = 0; i < kQuietRecentSlots; ++i) {
        lv_obj_t* mf = home_progress.mini_fills[i];
        const int index = home_progress.indices[i];
        if (mf == nullptr || !lv_obj_is_valid(mf) || index < 0 || index >= static_cast<int>(shelf.books.size())) {
            continue;
        }
        const int pct = std::clamp(Book_CachedProgressX10OrZero(shelf.books[static_cast<size_t>(index)].path.c_str()) / 10,
                                   0, 100);
        const int fw = inner_max_w * pct / 100;
        if (fw <= 0) {
            if (!lv_obj_has_flag(mf, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(mf, LV_OBJ_FLAG_HIDDEN);
                changed = true;
            }
        } else {
            if (lv_obj_has_flag(mf, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_remove_flag(mf, LV_OBJ_FLAG_HIDDEN);
                changed = true;
            }
            if (lv_obj_get_width(mf) != fw) {
                lv_obj_set_width(mf, fw);
                changed = true;
            }
        }
    }
    return changed;
}
