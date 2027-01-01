#include "ui/apps/book/shelf/book_shelf_mp.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <vector>

#include <lvgl.h>
#include <esp_log.h>

#include "business/mp/mp_service.h"
#include "business/news/news_image.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/shelf/book_shelf_weread.h"
#include "ui/common/drawing/font/ttf_runtime.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"
#include <font_awesome.h>

LV_FONT_DECLARE(font_awesome_30_1);

static constexpr const char* kMpTag = "MpUi";

// 版式常量（屏幕坐标；overlay 以状态栏底边为原点，统一经 Y() 换算）
static constexpr lv_coord_t kMx = 32;
static constexpr lv_coord_t kContentW = 616;
static constexpr lv_coord_t kHeadTop = 70;  // 与书架页头一致：返回 24,70 44×44，标题中心线 y=92
static constexpr lv_coord_t kHeadH = 44;
static constexpr lv_coord_t kRowsBottom = 1146;  // 列表滚动区下沿（进度条 1172 之上）
static constexpr lv_coord_t kProgressTop = 1172;
static constexpr lv_coord_t kAccountRowH = 140;
static constexpr lv_coord_t kArticleRowH = 176;
static constexpr lv_coord_t kBannerH = 100;
static constexpr lv_coord_t kAccViewTop = 236;  // 公众号 Tab 列表区起点（设计稿 01）
static constexpr lv_coord_t kAccViewH = 896;    // 236..1132，下方留给脚注与进度条
static constexpr lv_coord_t kBodyLineSpace = 12;

// ------------------------------ 小工具 ------------------------------

static lv_coord_t StatusH() {
    const lv_coord_t h = Book_State().shelf.quiet_status_h;
    return h > 0 ? h : 60;
}

static const lv_font_t* FBody() {
    return UiFont(UiFontRole::Body);
}
static const lv_font_t* FEmph() {
    return UiFont(UiFontRole::Emphasis);
}
static const lv_font_t* FLargeEmph() {
    return UiFont(UiFontRole::LargeEmphasis);
}
static const lv_font_t* FCaption() {
    return UiFont(UiFontRole::Caption);
}
static const lv_font_t* FCaptionEmph() {
    return UiFont(UiFontRole::CaptionEmphasis);
}

// 标题/小标题字号（设计稿 38 / 32）：系统内置只有 25/30，优先用 SD 上的系统 TTF 按需渲染；
// 没有可用 TTF 时回退内置 30 号强调字。字体打开后常驻，避免每次重建弹层反复加载。
static TtfRuntime* s_ttf_title = nullptr;
static TtfRuntime* s_ttf_head = nullptr;
static bool s_ttf_tried = false;

static bool FileExistsOnSd(const char* path) {
    SdAccessTransaction access;
    if (!access) {
        return false;
    }
    struct stat st = {};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool FindVectorFont(char* out, size_t size) {
    const char* system = UiFontFile();
    if (system != nullptr && system[0] != '\0') {
        std::snprintf(out, size, "%s/%s", SD_PATH_FONT_SRC, system);
        if (FileExistsOnSd(out)) {
            return true;
        }
    }
    static const char* const kCandidates[] = {"MiSans-Normal.ttf", "MiSans-Regular.ttf", "MiSans-Medium.ttf",
                                              "MiSans-Semibold.ttf"};
    for (const char* name : kCandidates) {
        std::snprintf(out, size, "%s/%s", SD_PATH_FONT_SRC, name);
        if (FileExistsOnSd(out)) {
            return true;
        }
    }
    return false;
}

static void EnsureArticleFonts() {
    if (s_ttf_tried) {
        return;
    }
    s_ttf_tried = true;
    char path[SD_FILE_PATH_CAPACITY] = {};
    if (!FindVectorFont(path, sizeof(path))) {
        ESP_LOGI(kMpTag, "article ttf not found, fallback builtin");
        return;
    }
    s_ttf_title = TtfRuntimeOpen(path, 38, TtfRuntimeUse::Reader);
    if (s_ttf_title != nullptr) {
        s_ttf_head = TtfRuntimeOpen(path, 32, TtfRuntimeUse::Reader);
    }
    ESP_LOGI(kMpTag, "article ttf title=%d head=%d", s_ttf_title != nullptr, s_ttf_head != nullptr);
}

static const lv_font_t* FArticleTitle() {
    return s_ttf_title != nullptr ? TtfRuntimeFont(s_ttf_title) : FLargeEmph();
}

static const lv_font_t* FHeading() {
    return s_ttf_head != nullptr ? TtfRuntimeFont(s_ttf_head) : FLargeEmph();
}

static void DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

static uint32_t NowUnix() {
    return static_cast<uint32_t>(time(nullptr));
}

static void FormatDateTime(uint32_t ts, char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return;
    }
    out[0] = '\0';
    if (ts == 0) {
        return;
    }
    const time_t t = static_cast<time_t>(ts);
    struct tm tmv {};
    localtime_r(&t, &tmv);
    std::snprintf(out, size, "%02d-%02d %02d:%02d", tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
}

static void FormatHm(uint32_t ts, char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return;
    }
    out[0] = '\0';
    if (ts == 0) {
        return;
    }
    const time_t t = static_cast<time_t>(ts);
    struct tm tmv {};
    localtime_r(&t, &tmv);
    std::snprintf(out, size, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
}

static void FirstUtf8Char(const char* text, char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return;
    }
    out[0] = '\0';
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    const unsigned char c = static_cast<unsigned char>(text[0]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) {
        len = 2;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4;
    }
    if (len >= size) {
        len = size - 1;
    }
    std::memcpy(out, text, len);
    out[len] = '\0';
}

// ------------------------------ 状态 ------------------------------

struct MpImageSlot {
    lv_obj_t* img = nullptr;
    std::string url;
    int w = 0;
    int h = 0;
    bool active = false;
};

struct MpUiState {
    int view = 0;  // 0=账号列表(书架 Tab) 1=往期文章列表 2=正文
    bool entered = false;

    // overlay 外壳
    lv_obj_t* overlay = nullptr;
    lv_obj_t* header_back = nullptr;
    lv_obj_t* header_title = nullptr;
    lv_obj_t* header_right = nullptr;
    lv_obj_t* refresh_btn = nullptr;
    lv_obj_t* refresh_lbl = nullptr;

    // 文章列表
    lv_obj_t* list_scroller = nullptr;
    lv_obj_t* list_rows = nullptr;
    lv_obj_t* list_progress_track = nullptr;
    lv_obj_t* list_progress_fill = nullptr;
    lv_obj_t* foot_note = nullptr;  // 账号列表脚注（书架 foot 内）
    std::string mp_id;
    std::string mp_name;
    bool filter_unread = false;
    int list_scroll_y = 0;

    // 正文
    lv_obj_t* article_scroller = nullptr;
    std::string article_id;
    std::string article_title_hint;
    std::string article_mp_name;
    uint32_t article_time_hint = 0;
    int article_scroll_y = 0;

    // 数据
    MpAccountsPtr accounts_shown;
    MpArticleListPtr list;
    MpContentPtr content;

    std::string accounts_error;
    std::string list_error;
    std::string content_error;

    MpAccountsRequest accounts_req;
    MpArticleListRequest articles_req;
    MpContentRequest content_req;

    std::vector<MpImageSlot> img_slots;
};

static MpUiState s_ui;

// ------------------------------ 图片懒加载窗口 ------------------------------
// NewsImage 全局只有 8 个槽位：只给视口内的图占槽，滚出视口即释放（像素落 SD 缓存，回来秒出）。
static void RegisterImgSlot(lv_obj_t* img, const char* url, int w, int h) {
    if (img == nullptr || url == nullptr || url[0] == '\0' || w <= 0 || h <= 0) {
        return;
    }
    MpImageSlot slot;
    slot.img = img;
    slot.url = url;
    slot.w = w;
    slot.h = h;
    s_ui.img_slots.push_back(std::move(slot));
}

static void UpdateImageWindow(lv_obj_t* viewport) {
    if (viewport == nullptr || !lv_obj_is_valid(viewport) || s_ui.img_slots.empty()) {
        return;
    }
    lv_obj_update_layout(viewport);
    lv_area_t va;
    lv_obj_get_coords(viewport, &va);
    for (auto& slot : s_ui.img_slots) {
        if (slot.img == nullptr || !lv_obj_is_valid(slot.img)) {
            continue;
        }
        lv_area_t ia;
        lv_obj_get_coords(slot.img, &ia);
        const bool visible = ia.y2 >= va.y1 && ia.y1 <= va.y2;
        if (visible) {
            if (!slot.active) {
                NewsImageLoadAsync(slot.img, slot.url.c_str(), slot.w, slot.h);
                slot.active = true;
            }
        } else if (slot.active) {
            NewsImageRelease(slot.img);
            lv_image_set_src(slot.img, nullptr);
            slot.active = false;
        }
    }
}

// ------------------------------ 基础控件 ------------------------------

static lv_obj_t* CreateLabel(lv_obj_t* parent, const char* text, const lv_font_t* font, lv_coord_t x, lv_coord_t y,
                             lv_coord_t w, lv_coord_t h, lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_remove_style_all(label);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_size(label, w, h);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

// 页头文字按字体行高在 44px 页头槽内垂直居中（与书架面包屑同一水平线）
static void CenterHeaderLabel(lv_obj_t* label, const lv_font_t* font, lv_coord_t x, lv_coord_t w,
                              lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    if (label == nullptr || !lv_obj_is_valid(label)) {
        return;
    }
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_size(label, w, font->line_height);
    lv_obj_set_pos(label, x, kHeadTop - StatusH() + (kHeadH - font->line_height) / 2);
}

// 自动换行标签（宽度撑满父容器，高度随内容）
static lv_obj_t* CreateWrapLabel(lv_obj_t* parent, const char* text, const lv_font_t* font, lv_coord_t line_space,
                                 lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_remove_style_all(label);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_height(label, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_line_space(label, line_space, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(label, text != nullptr ? text : "");
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static lv_obj_t* CreateHairline(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t w) {
    lv_obj_t* line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_pos(line, x, y);
    lv_obj_set_size(line, w, 1);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_20, 0);
    DisableScroll(line);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    return line;
}

static lv_obj_t* CreateAvatar(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t size, lv_coord_t radius,
                              const char* name, const char* url) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, size, size);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_clip_corner(box, true, 0);
    lv_obj_set_style_bg_color(box, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    DisableScroll(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);

    char initial[8] = {};
    FirstUtf8Char(name, initial, sizeof(initial));
    lv_obj_t* lbl = lv_label_create(box);
    lv_obj_remove_style_all(lbl);
    lv_obj_set_style_text_font(lbl, FEmph(), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_label_set_text(lbl, initial);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

    if (url != nullptr && url[0] != '\0') {
        // 外框 2px 描边，图片按内容区（size-4）铺满，避免越界裁剪
        const lv_coord_t inner = size - 4;
        lv_obj_t* img = lv_image_create(box);
        lv_obj_set_size(img, inner, inner);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
        EpdSetContentRole(img, EpdContentRole::Photo);
        RegisterImgSlot(img, url, inner, inner);
    }
    return box;
}

static lv_obj_t* MakePillButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, bool primary = false) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 300, 72);
    lv_obj_set_style_radius(btn, primary ? 22 : LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(btn, primary ? 0 : 2, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(btn, primary ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, primary ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    DisableScroll(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* label = lv_label_create(btn);
    lv_obj_remove_style_all(label);
    lv_obj_set_style_text_font(label, FEmph(), 0);
    lv_obj_set_style_text_color(label, primary ? UiColorBackground() : UiColorForeground(), 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

// 提示横幅（风控冷却 / 同步失败）：宽 616，可点击重试；wrap_sub 为 true 时副文案两行铺开
static lv_obj_t* MakeBanner(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t height, const char* title,
                            const char* sub, lv_event_cb_t cb, bool wrap_sub = false) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, kContentW, height);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_radius(box, 14, 0);
    lv_obj_set_style_bg_color(box, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    DisableScroll(box);
    if (cb != nullptr) {
        lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(box);
        lv_obj_add_event_cb(box, cb, LV_EVENT_CLICKED, nullptr);
    } else {
        lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* ic = lv_obj_create(box);
    lv_obj_remove_style_all(ic);
    lv_obj_set_pos(ic, 16, 14);
    lv_obj_set_size(ic, 34, 34);
    lv_obj_set_style_border_width(ic, 2, 0);
    lv_obj_set_style_border_color(ic, UiColorForeground(), 0);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    DisableScroll(ic);
    lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* icl = lv_label_create(ic);
    lv_obj_remove_style_all(icl);
    lv_obj_set_style_text_font(icl, FCaptionEmph(), 0);
    lv_obj_set_style_text_color(icl, UiColorForeground(), 0);
    lv_label_set_text(icl, "!");
    lv_obj_center(icl);
    lv_obj_clear_flag(icl, LV_OBJ_FLAG_CLICKABLE);

    const lv_coord_t cap_h = FCaption()->line_height;
    CreateLabel(box, title, FCaptionEmph(), 62, 12, kContentW - 62 - 18, cap_h);
    if (wrap_sub) {
        lv_obj_t* sl = CreateWrapLabel(box, sub, FCaption(), 4);
        lv_obj_set_pos(sl, 62, 12 + cap_h + 6);
        lv_obj_set_width(sl, kContentW - 62 - 18);
    } else {
        CreateLabel(box, sub, FCaption(), 62, 12 + cap_h + 6, kContentW - 62 - 18, cap_h);
    }
    return box;
}

// ------------------------------ 账号列表（书架 Tab） ------------------------------

static void OnAccountRowClicked(lv_event_t* e);
static void OnEmptySyncClicked(lv_event_t* e);

static const MpAccount* FindAccount(const char* mp_id) {
    if (mp_id == nullptr || s_ui.accounts_shown == nullptr) {
        return nullptr;
    }
    for (uint16_t i = 0; i < s_ui.accounts_shown->count; ++i) {
        if (std::strcmp(s_ui.accounts_shown->items[i].mp_id, mp_id) == 0) {
            return &s_ui.accounts_shown->items[i];
        }
    }
    return nullptr;
}

static void UpdateAccountsFootNote(int count, bool visible) {
    auto& shelf = Book_State().shelf;
    lv_obj_t* foot = shelf.list_footer != nullptr && lv_obj_is_valid(shelf.list_footer)
                         ? lv_obj_get_parent(shelf.list_footer)
                         : nullptr;
    if (s_ui.foot_note != nullptr && !lv_obj_is_valid(s_ui.foot_note)) {
        s_ui.foot_note = nullptr;
    }
    if (s_ui.foot_note == nullptr) {
        if (foot == nullptr) {
            return;
        }
        s_ui.foot_note = lv_label_create(foot);
        lv_obj_remove_style_all(s_ui.foot_note);
        lv_obj_set_pos(s_ui.foot_note, kMx, 2);
        lv_obj_set_size(s_ui.foot_note, kContentW, FCaption()->line_height);
        lv_obj_set_style_text_font(s_ui.foot_note, FCaption(), 0);
        lv_obj_set_style_text_color(s_ui.foot_note, UiColorForeground(), 0);
        lv_obj_set_style_text_align(s_ui.foot_note, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_clear_flag(s_ui.foot_note, LV_OBJ_FLAG_CLICKABLE);
    }
    if (!visible) {
        lv_obj_add_flag(s_ui.foot_note, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "共 %d 个公众号 · 列表来自微读书架", count);
    lv_label_set_text(s_ui.foot_note, text);
    lv_obj_clear_flag(s_ui.foot_note, LV_OBJ_FLAG_HIDDEN);
}

static void BuildAccountsEmptyOrError(lv_obj_t* body, const MpAccountsPtr& snap, bool busy) {
    const lv_coord_t body_w = kContentW;
    const lv_coord_t body_h = kAccViewH;
    UpdateAccountsFootNote(0, false);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_layout(body, LV_LAYOUT_NONE, 0);
    lv_obj_set_style_pad_all(body, 0, 0);

    if (snap == nullptr) {
        if (busy || s_ui.accounts_error.empty()) {
            CreateLabel(body, "正在同步公众号…", FCaption(), 0, body_h / 2 - 16, body_w, FCaption()->line_height,
                        LV_TEXT_ALIGN_CENTER);
            return;
        }
        // 从未拿到过账号且刷新失败
        CreateLabel(body, "无法获取公众号列表", FLargeEmph(), 0, 250, body_w, FLargeEmph()->line_height,
                    LV_TEXT_ALIGN_CENTER);
        CreateLabel(body, s_ui.accounts_error.c_str(), FCaption(), 40, 322, body_w - 80, 90, LV_TEXT_ALIGN_CENTER);
        lv_obj_t* btn = MakePillButton(body, "重试", OnEmptySyncClicked, false);
        lv_obj_set_size(btn, 220, 64);
        lv_obj_set_pos(btn, (body_w - 220) / 2, 452);
        return;
    }

    // 空态：还没有关注的公众号
    lv_obj_t* circle = lv_obj_create(body);
    lv_obj_remove_style_all(circle);
    lv_obj_set_size(circle, 132, 132);
    lv_obj_set_pos(circle, (body_w - 132) / 2, 178);
    lv_obj_set_style_border_width(circle, 2, 0);
    lv_obj_set_style_border_color(circle, UiColorForeground(), 0);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    DisableScroll(circle);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* glyph = lv_obj_create(circle);
    lv_obj_remove_style_all(glyph);
    lv_obj_set_size(glyph, 58, 42);
    lv_obj_set_pos(glyph, 37, 42);
    lv_obj_set_style_border_width(glyph, 3, 0);
    lv_obj_set_style_border_color(glyph, UiColorForeground(), 0);
    lv_obj_set_style_radius(glyph, 9, 0);
    DisableScroll(glyph);
    lv_obj_clear_flag(glyph, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 2; ++i) {
        lv_obj_t* line = lv_obj_create(glyph);
        lv_obj_remove_style_all(line);
        lv_obj_set_pos(line, 12, 14 + i * 12);
        lv_obj_set_size(line, i == 0 ? 32 : 22, 3);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
        DisableScroll(line);
    }

    const lv_font_t* tf_l = UiFont(UiFontRole::TitleEmphasis);
    CreateLabel(body, "还没有关注的公众号", tf_l ? tf_l : FLargeEmph(), 0, 336, body_w, 44, LV_TEXT_ALIGN_CENTER);
    lv_obj_t* sub = CreateWrapLabel(body, "在微信读书 App 里搜索公众号并「加入书架」\n回来后点「同步」，这里就会出现它的往期文章",
                                    FCaption(), 8, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_pos(sub, 60, 394);
    lv_obj_set_width(sub, body_w - 120);
    lv_obj_t* btn = MakePillButton(body, "立即同步", OnEmptySyncClicked, true);
    lv_obj_set_pos(btn, (body_w - 300) / 2, 516);
}

static void RenderAccountsView() {
    auto& shelf = Book_State().shelf;
    lv_obj_t* body = shelf.list_body;
    if (body == nullptr || !lv_obj_is_valid(body)) {
        return;
    }
    NewsImageCancelAll();
    s_ui.img_slots.clear();

    s_ui.accounts_shown = MpAccountsSnapshot();
    const MpAccountsPtr snap = s_ui.accounts_shown;
    const bool busy = s_ui.accounts_req != nullptr;

    // 公众号 Tab：列表区上移到 meta 行下方（设计稿 01：账号行起点 y=236）
    const lv_coord_t sh = StatusH();
    lv_obj_set_pos(body, kQuietShelfMx, kAccViewTop - sh);
    lv_obj_set_size(body, kQuietShelfW, kAccViewH);

    lv_obj_clean(body);
    WereadUiResetScrollPages();
    WereadUiHideProgress();

    if (snap == nullptr || snap->count == 0) {
        BuildAccountsEmptyOrError(body, snap, busy);
        return;
    }

    const uint32_t now = NowUnix();
    const bool cooldown = snap->cooldown_until > now;
    const bool has_error = !s_ui.accounts_error.empty();
    const bool banner = cooldown || has_error;
    const lv_coord_t top_h = banner ? (kBannerH + 12) : 0;
    const int total_h = static_cast<int>(top_h) + static_cast<int>(snap->count) * kAccountRowH;
    const lv_coord_t page_h = kAccViewH;
    const int pages = std::max<int>(1, static_cast<int>((total_h + static_cast<int>(page_h) - 1) / static_cast<int>(page_h)));
    lv_obj_t* content = WereadUiPrepareScrollContent(pages, page_h, page_h);
    if (content == nullptr) {
        return;
    }

    if (banner) {
        char sub[160];
        if (has_error) {
            std::snprintf(sub, sizeof(sub), "同步失败：%s，点此重试", s_ui.accounts_error.c_str());
            MakeBanner(content, 0, 0, kBannerH, "公众号同步失败", sub, OnEmptySyncClicked);
        } else {
            char hm[16];
            FormatHm(snap->cooldown_until, hm, sizeof(hm));
            std::snprintf(sub, sizeof(sub), "预计 %s 自动恢复，已缓存内容仍可查看", hm);
            MakeBanner(content, 0, 0, kBannerH, "微信读书风控冷却中", sub, OnEmptySyncClicked);
        }
    }

    for (uint16_t i = 0; i < snap->count; ++i) {
        const MpAccount& acc = snap->items[i];
        lv_obj_t* row = lv_obj_create(content);
        lv_obj_remove_style_all(row);
        lv_obj_set_pos(row, 0, top_h + static_cast<lv_coord_t>(i) * kAccountRowH);
        lv_obj_set_size(row, kContentW, kAccountRowH);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        DisableScroll(row);
        HapticAttachClick(row);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(row, OnAccountRowClicked, LV_EVENT_CLICKED, nullptr);

        CreateAvatar(row, 0, 22, 84, 20, acc.name, acc.cover_url);

        const lv_coord_t text_x = 108;
        const lv_coord_t text_w = kContentW - text_x - 40;
        const lv_coord_t name_h = FEmph()->line_height;
        const lv_coord_t cap_h = FCaption()->line_height;
        CreateLabel(row, acc.name, FEmph(), text_x, 16, text_w, name_h);

        char when[24] = {};
        char sub[128] = {};
        if (acc.article_count > 0) {
            FormatDateTime(acc.last_article_at, when, sizeof(when));
            if (when[0] != '\0') {
                std::snprintf(sub, sizeof(sub), "%u 篇 · 最近更新 %s", static_cast<unsigned>(acc.article_count), when);
            } else {
                std::snprintf(sub, sizeof(sub), "%u 篇 · 尚未同步", static_cast<unsigned>(acc.article_count));
            }
        } else {
            std::snprintf(sub, sizeof(sub), "往期文章待同步");
        }
        CreateLabel(row, sub, FCaption(), text_x, 62, text_w, cap_h);

        if (acc.last_title[0] != '\0') {
            char last[200];
            std::snprintf(last, sizeof(last), "最近：%s", acc.last_title);
            CreateLabel(row, last, FCaption(), text_x, 98, text_w, cap_h);
        }
        CreateLabel(row, "›", UiFont(UiFontRole::Large), kContentW - 34, 44, 34, 42, LV_TEXT_ALIGN_RIGHT);
        CreateHairline(row, text_x, kAccountRowH - 1, kContentW - text_x);
    }
    UpdateAccountsFootNote(static_cast<int>(snap->count), true);
    WereadUiUpdateProgress();
}

// ------------------------------ 弹层：文章列表 / 正文 ------------------------------

static void OnOverlayBackClicked(lv_event_t*);
static void OnRefreshListClicked(lv_event_t*);
static void OnChipAllClicked(lv_event_t*);
static void OnChipUnreadClicked(lv_event_t*);
static void OnArticleRowClicked(lv_event_t*);
static void OnContentRetryClicked(lv_event_t*);
static void OnListScrolled(lv_event_t*);
static void OnListGesture(lv_event_t*);
static void OnArticleGesture(lv_event_t*);

static void ForgetOverlayWidgets() {
    s_ui.overlay = nullptr;
    s_ui.header_back = nullptr;
    s_ui.header_title = nullptr;
    s_ui.header_right = nullptr;
    s_ui.refresh_btn = nullptr;
    s_ui.refresh_lbl = nullptr;
    s_ui.list_scroller = nullptr;
    s_ui.list_rows = nullptr;
    s_ui.list_progress_track = nullptr;
    s_ui.list_progress_fill = nullptr;
    s_ui.article_scroller = nullptr;
    s_ui.img_slots.clear();
}

static void DeleteOverlayWidgets() {
    if (s_ui.overlay != nullptr && lv_obj_is_valid(s_ui.overlay)) {
        lv_obj_delete(s_ui.overlay);
    }
    ForgetOverlayWidgets();
}

static void DestroyOverlay() {
    DeleteOverlayWidgets();
    NewsImageCancelAll();
    s_ui.view = 0;
}

static void CloseOverlayToAccounts() {
    DestroyOverlay();
    if (Book_State().shelf.source_tab == 2) {
        RenderAccountsView();
        UpdateShelfQuietMeta();
    }
}

static lv_obj_t* CreateOverlayShell() {
    const lv_coord_t sh = StatusH();
    lv_obj_t* scr = Book_State().shelf.list_scr;
    lv_obj_t* overlay = lv_obj_create(scr);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_pos(overlay, 0, sh);
    lv_obj_set_size(overlay, LV_HOR_RES, LV_VER_RES - sh);
    lv_obj_set_style_bg_color(overlay, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(overlay, 0, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    s_ui.overlay = overlay;

    s_ui.header_back = ScreenCreateBackButton(overlay, OnOverlayBackClicked);
    lv_obj_set_size(s_ui.header_back, kHeadH, kHeadH);
    lv_obj_set_pos(s_ui.header_back, 24, kHeadTop - sh);

    s_ui.header_title = CreateLabel(overlay, "", FLargeEmph(), 76, kHeadTop - sh, 420, kHeadH);
    CenterHeaderLabel(s_ui.header_title, FLargeEmph(), 76, 420);
    s_ui.header_right = CreateLabel(overlay, "", FCaption(), 380, kHeadTop - sh, 276, kHeadH, LV_TEXT_ALIGN_RIGHT);
    CenterHeaderLabel(s_ui.header_right, FCaption(), 380, 276, LV_TEXT_ALIGN_RIGHT);

    // 右上「刷新」（仅文章列表页）：FontAwesome 图标 + 文案，右缘对齐内容右边 656
    lv_obj_t* rbtn = lv_obj_create(overlay);
    lv_obj_remove_style_all(rbtn);
    lv_obj_set_pos(rbtn, kMx + kContentW - 150, kHeadTop - sh - 4);
    lv_obj_set_size(rbtn, 150, kHeadH + 8);  // 66..118，中心 y=92 与返回键/标题同一水平线
    lv_obj_set_style_bg_opa(rbtn, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(rbtn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rbtn, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(rbtn, 8, 0);
    lv_obj_add_flag(rbtn, LV_OBJ_FLAG_CLICKABLE);
    DisableScroll(rbtn);
    HapticAttachClick(rbtn);
    lv_obj_add_event_cb(rbtn, OnRefreshListClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.refresh_btn = rbtn;
    lv_obj_t* icon = lv_label_create(rbtn);
    lv_obj_remove_style_all(icon);
    lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
    lv_label_set_text(icon, FONT_AWESOME_ARROWS_ROTATE);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    s_ui.refresh_lbl = lv_label_create(rbtn);
    lv_obj_remove_style_all(s_ui.refresh_lbl);
    lv_obj_set_style_text_font(s_ui.refresh_lbl, FCaption(), 0);
    lv_obj_set_style_text_color(s_ui.refresh_lbl, UiColorForeground(), 0);
    lv_label_set_text(s_ui.refresh_lbl, "刷新");
    lv_obj_clear_flag(s_ui.refresh_lbl, LV_OBJ_FLAG_CLICKABLE);
    return overlay;
}

static void UpdateOverlayHeader() {
    if (s_ui.overlay == nullptr) {
        return;
    }
    if (s_ui.view == 1) {
        const char* name = s_ui.list && s_ui.list->name[0] != '\0' ? s_ui.list->name : s_ui.mp_name.c_str();
        CenterHeaderLabel(s_ui.header_title, FLargeEmph(), 76, 420);
        lv_label_set_text(s_ui.header_title, name);
        lv_label_set_text(s_ui.header_right, "");
        if (s_ui.refresh_btn != nullptr) {
            lv_obj_clear_flag(s_ui.refresh_btn, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_ui.refresh_lbl != nullptr) {
            lv_label_set_text(s_ui.refresh_lbl, s_ui.articles_req != nullptr ? "刷新中…" : "刷新");
        }
    } else {
        CenterHeaderLabel(s_ui.header_title, FCaption(), 76, 420);
        lv_label_set_text(s_ui.header_title, "返回");
        const char* name = s_ui.content && !s_ui.content->mp_name.empty()
                               ? s_ui.content->mp_name.c_str()
                               : s_ui.article_mp_name.c_str();
        CenterHeaderLabel(s_ui.header_right, FCaption(), 380, 276, LV_TEXT_ALIGN_RIGHT);
        lv_label_set_text(s_ui.header_right, name);
        if (s_ui.refresh_btn != nullptr) {
            lv_obj_add_flag(s_ui.refresh_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void UpdateListProgress() {
    if (s_ui.list_progress_fill == nullptr || !lv_obj_is_valid(s_ui.list_progress_fill) || s_ui.list_scroller == nullptr ||
        !lv_obj_is_valid(s_ui.list_scroller)) {
        return;
    }
    lv_obj_update_layout(s_ui.list_scroller);
    const int view = lv_obj_get_height(s_ui.list_scroller);
    const int total = lv_obj_get_scroll_top(s_ui.list_scroller) + view + lv_obj_get_scroll_bottom(s_ui.list_scroller);
    const int y = lv_obj_get_scroll_y(s_ui.list_scroller);
    int pct = 100;
    if (total > view && total > 0) {
        pct = std::clamp((y + view) * 100 / total, 1, 100);
    }
    lv_obj_set_width(s_ui.list_progress_fill, std::max<lv_coord_t>(1, static_cast<lv_coord_t>((kContentW - 4) * pct / 100)));
}

static void OnListScrolled(lv_event_t* e) {
    (void)e;
    UpdateListProgress();
}

static void BuildOverlayArticleList() {
    const lv_coord_t sh = StatusH();
    lv_obj_t* overlay = s_ui.overlay;
    const MpArticleListPtr list = s_ui.list;
    const uint32_t now = NowUnix();
    const bool cooldown =
        s_ui.accounts_shown != nullptr && s_ui.accounts_shown->cooldown_until > now && s_ui.accounts_shown->cooldown_until > 0;

    // 公众号信息行：头像 + 名称 + 篇数/同步时间（设计稿 02：y 126 起）
    const MpAccount* acc = FindAccount(s_ui.mp_id.c_str());
    const char* name = list && list->name[0] != '\0' ? list->name : s_ui.mp_name.c_str();
    const char* avatar = acc != nullptr ? acc->cover_url : "";
    const lv_coord_t cap_h = FCaption()->line_height;
    const lv_coord_t name_h = FEmph()->line_height;
    lv_coord_t rows_top = 0;

    if (cooldown) {
        // 设计稿 06：风控冷却时用横幅替代信息行与筛选条，已缓存文章照常可翻
        char hm[16];
        FormatHm(s_ui.accounts_shown->cooldown_until, hm, sizeof(hm));
        char bsub[160];
        std::snprintf(bsub, sizeof(bsub),
                      "列表暂时拉不到新文章，预计 %s 自动恢复；下面显示的是已缓存的往期。", hm);
        MakeBanner(overlay, kMx, 130 - sh, 140, "微信读书风控冷却中", bsub, OnRefreshListClicked, true);
        rows_top = 130 + 140 + 24;
    } else {
        CreateAvatar(overlay, kMx, 126 - sh, 56, 14, name, avatar);
        CreateLabel(overlay, name, FEmph(), kMx + 56 + 16, 126 - sh, kContentW - 72, name_h);

        char sub[128] = {};
        if (list != nullptr) {
            char synced[24] = {};
            FormatDateTime(list->synced_at, synced, sizeof(synced));
            if (synced[0] != '\0') {
                std::snprintf(sub, sizeof(sub), "共 %u 篇 · 同步于 %s", static_cast<unsigned>(list->total), synced);
            } else {
                std::snprintf(sub, sizeof(sub), "共 %u 篇 · 尚未同步", static_cast<unsigned>(list->total));
            }
        } else if (!s_ui.list_error.empty()) {
            std::snprintf(sub, sizeof(sub), "读取失败");
        } else {
            std::snprintf(sub, sizeof(sub), "正在读取往期文章…");
        }
        CreateLabel(overlay, sub, FCaption(), kMx + 56 + 16, 126 + name_h + 2 - sh, kContentW - 72, cap_h);

        // 筛选 chips：全部 / 未读 N（设计稿 02：y 204，高 46）
        int unread = 0;
        if (list != nullptr) {
            for (uint16_t i = 0; i < list->count; ++i) {
                if (!MpIsRead(list->items[i].id)) {
                    ++unread;
                }
            }
        }
        const lv_coord_t chip_h = 46;
        const lv_coord_t chip_y = 212;
        auto make_chip = [&](const char* text, lv_coord_t x, bool selected, lv_event_cb_t cb) -> lv_coord_t {
            const lv_font_t* f = selected ? FCaptionEmph() : FCaption();
            const lv_coord_t w = ScreenMeasureTextWidth(f, text) + 36;
            lv_obj_t* chip = lv_obj_create(overlay);
            lv_obj_remove_style_all(chip);
            lv_obj_set_pos(chip, x, chip_y - sh);
            lv_obj_set_size(chip, w, chip_h);
            lv_obj_set_style_radius(chip, chip_h / 2, 0);
            lv_obj_set_style_border_width(chip, 2, 0);
            lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
            lv_obj_set_style_bg_color(chip, selected ? UiColorForeground() : UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
            lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
            DisableScroll(chip);
            HapticAttachClick(chip);
            lv_obj_add_event_cb(chip, cb, LV_EVENT_CLICKED, nullptr);
            lv_obj_t* lbl = CreateLabel(chip, text, f, 0, (chip_h - f->line_height) / 2, w, f->line_height,
                                        LV_TEXT_ALIGN_CENTER);
            lv_obj_set_style_text_color(lbl, selected ? UiColorBackground() : UiColorForeground(), 0);
            return w;
        };
        lv_coord_t chip_x = kMx;
        char unread_text[32];
        std::snprintf(unread_text, sizeof(unread_text), "未读 %d", unread);
        chip_x += make_chip("全部", chip_x, !s_ui.filter_unread, OnChipAllClicked) + 12;
        make_chip(unread_text, chip_x, s_ui.filter_unread, OnChipUnreadClicked);
        rows_top = chip_y + chip_h + 16;
    }

    // 文章列表滚动区
    const MpArticleListPtr cur_list = list;
    const lv_coord_t rows_h = kRowsBottom - rows_top;
    lv_obj_t* scroller = lv_obj_create(overlay);
    lv_obj_remove_style_all(scroller);
    lv_obj_set_pos(scroller, kMx, rows_top - sh);
    lv_obj_set_size(scroller, kContentW, rows_h);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(scroller, 0, 0);
    ScreenConfigurePagedViewport(scroller, true, OnListGesture, nullptr, nullptr);
    lv_obj_add_event_cb(scroller, OnListScrolled, LV_EVENT_SCROLL, nullptr);
    s_ui.list_scroller = scroller;

    const lv_coord_t rows_content_h = std::max<lv_coord_t>(rows_h, (cur_list ? cur_list->count : 0) * kArticleRowH);
    lv_obj_t* rows = lv_obj_create(scroller);
    lv_obj_remove_style_all(rows);
    lv_obj_set_pos(rows, 0, 0);
    lv_obj_set_size(rows, kContentW, rows_content_h);
    lv_obj_set_style_bg_opa(rows, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(rows, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(rows, LV_OBJ_FLAG_CLICKABLE);
    s_ui.list_rows = rows;

    // 列表状态：加载中 / 失败 / 空
    const bool loading = s_ui.articles_req != nullptr;
    if (cur_list == nullptr) {
        if (loading) {
            CreateLabel(scroller, "正在加载往期文章…", FCaption(), 0, 120, kContentW, 40, LV_TEXT_ALIGN_CENTER);
        } else {
            CreateLabel(scroller, s_ui.list_error.empty() ? "暂无文章" : s_ui.list_error.c_str(), FCaption(), 20, 120,
                        kContentW - 40, 80, LV_TEXT_ALIGN_CENTER);
            lv_obj_t* retry = MakePillButton(scroller, "重试", OnRefreshListClicked, false);
            lv_obj_set_size(retry, 220, 64);
            lv_obj_set_pos(retry, (kContentW - 220) / 2, 220);
        }
        UpdateOverlayHeader();
        return;
    }

    int shown = 0;
    for (uint16_t i = 0; i < cur_list->count; ++i) {
        const MpArticle& art = cur_list->items[i];
        const bool read = MpIsRead(art.id);
        if (s_ui.filter_unread && read) {
            continue;
        }
        const lv_coord_t row_y = static_cast<lv_coord_t>(shown) * kArticleRowH;
        lv_obj_t* row = lv_obj_create(rows);
        lv_obj_remove_style_all(row);
        lv_obj_set_pos(row, 0, row_y);
        lv_obj_set_size(row, kContentW, kArticleRowH);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        DisableScroll(row);
        HapticAttachClick(row);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(row, OnArticleRowClicked, LV_EVENT_CLICKED, nullptr);

        const bool has_cover = art.cover_url[0] != '\0';
        const lv_coord_t title_w = has_cover ? 428 : kContentW;
        const lv_font_t* tf = read ? FBody() : FEmph();
        lv_obj_t* title = lv_label_create(row);
        lv_obj_remove_style_all(title);
        lv_obj_set_pos(title, 0, 16);
        lv_obj_set_size(title, title_w, tf->line_height * 2 + 4);
        lv_obj_set_style_text_font(title, tf, 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
        lv_obj_set_style_text_line_space(title, 4, 0);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_label_set_text(title, art.title);
        lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

        char when[24] = {};
        FormatDateTime(art.published_at, when, sizeof(when));
        char meta[64] = {};
        if (when[0] != '\0') {
            std::snprintf(meta, sizeof(meta), "%s · %s", when, read ? "已读" : "未读");
        } else {
            std::snprintf(meta, sizeof(meta), "%s", read ? "已读" : "未读");
        }
        const lv_coord_t meta_y = 124;
        lv_coord_t meta_x = 0;
        if (!read) {
            lv_obj_t* dot = lv_obj_create(row);
            lv_obj_remove_style_all(dot);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_set_pos(dot, 0, meta_y + (FCaption()->line_height - 10) / 2);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            DisableScroll(dot);
            lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            meta_x = 18;
        }
        CreateLabel(row, meta, FCaption(), meta_x, meta_y, title_w - meta_x, FCaption()->line_height);

        if (has_cover) {
            lv_obj_t* img = lv_image_create(row);
            lv_obj_set_pos(img, 456, 12);
            lv_obj_set_size(img, 160, 120);
            lv_obj_set_style_radius(img, 10, 0);
            lv_obj_set_style_clip_corner(img, true, 0);
            lv_obj_set_style_bg_color(img, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(img, LV_OPA_10, 0);
            lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
            EpdSetContentRole(img, EpdContentRole::Photo);
            RegisterImgSlot(img, art.cover_url, 160, 120);
        }
        CreateHairline(row, 0, kArticleRowH - 1, kContentW);
        ++shown;
    }

    if (shown == 0) {
        CreateLabel(rows, s_ui.filter_unread ? "没有未读文章" : "暂无文章", FCaption(), 0, 120, kContentW, 40,
                    LV_TEXT_ALIGN_CENTER);
    }
    lv_obj_set_height(rows, std::max<lv_coord_t>(rows_h, shown * kArticleRowH));

    // 底部进度条（与书架同款）
    lv_obj_t* track = lv_obj_create(overlay);
    lv_obj_remove_style_all(track);
    lv_obj_set_pos(track, kMx, kProgressTop - sh);
    lv_obj_set_size(track, kContentW, 12);
    lv_obj_set_style_border_width(track, 2, 0);
    lv_obj_set_style_border_color(track, UiColorForeground(), 0);
    lv_obj_set_style_radius(track, 6, 0);
    lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    DisableScroll(track);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* fill = lv_obj_create(track);
    lv_obj_remove_style_all(fill);
    lv_obj_set_pos(fill, 0, 0);
    lv_obj_set_size(fill, 1, 8);
    lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(fill, 4, 0);
    DisableScroll(fill);
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    s_ui.list_progress_track = track;
    s_ui.list_progress_fill = fill;

    UpdateOverlayHeader();
    lv_obj_update_layout(scroller);
    if (s_ui.list_scroll_y > 0) {
        lv_obj_scroll_to_y(scroller, s_ui.list_scroll_y, LV_ANIM_OFF);
    }
    UpdateListProgress();
}

// ------------------------------ 正文 ------------------------------

static lv_coord_t ScaledImageHeight(const NewsImage& image, lv_coord_t width) {
    if (image.w > 0 && image.h > 0) {
        const int height = static_cast<int>(static_cast<int64_t>(width) * image.h / image.w);
        return static_cast<lv_coord_t>(std::clamp(height, 120, static_cast<int>(width) * 5 / 3));
    }
    return static_cast<lv_coord_t>(width * 9 / 16);
}

static lv_obj_t* CreateImagePlaceholder(lv_obj_t* parent, const NewsImage& image, lv_coord_t width, lv_coord_t height) {
    lv_obj_t* img = lv_image_create(parent);
    lv_obj_set_size(img, width, height);
    lv_obj_set_style_radius(img, 14, 0);
    lv_obj_set_style_clip_corner(img, true, 0);
    lv_obj_set_style_bg_color(img, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(img, LV_OPA_10, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    EpdSetContentRole(img, EpdContentRole::Photo);
    RegisterImgSlot(img, image.url.c_str(), width, height);
    return img;
}

static void BuildOverlayArticleContent() {
    EnsureArticleFonts();
    const lv_coord_t sh = StatusH();
    const lv_coord_t top = 124;
    const lv_coord_t pad_left = 28;
    const lv_coord_t pad_right = 32;
    const lv_coord_t col_w = LV_HOR_RES - pad_left - pad_right;  // 624（设计稿 03）

    lv_obj_t* scroller = lv_obj_create(s_ui.overlay);
    lv_obj_remove_style_all(scroller);
    lv_obj_set_pos(scroller, 0, top - sh);
    lv_obj_set_size(scroller, LV_HOR_RES, LV_VER_RES - top);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_left(scroller, pad_left, 0);
    lv_obj_set_style_pad_right(scroller, pad_right, 0);
    lv_obj_set_style_pad_top(scroller, 18, 0);
    lv_obj_set_style_pad_bottom(scroller, 40, 0);
    ScreenConfigurePagedViewport(scroller, true, OnArticleGesture, nullptr, nullptr);
    s_ui.article_scroller = scroller;

    lv_obj_t* col = lv_obj_create(scroller);
    lv_obj_remove_style_all(col);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_set_width(col, col_w);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 18, 0);
    DisableScroll(col);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);

    const MpContentPtr content = s_ui.content;
    const std::string title = content != nullptr && !content->title.empty() ? content->title : s_ui.article_title_hint;
    const std::string mp_name =
        content != nullptr && !content->mp_name.empty() ? content->mp_name : s_ui.article_mp_name;
    const uint32_t published = content != nullptr && content->published_at != 0 ? content->published_at
                                                                               : s_ui.article_time_hint;

    // 标题：设计稿 38px 粗体，最多 3 行；固定至少 2 行，让元信息落在 y≈246
    const lv_font_t* title_font = FArticleTitle();
    lv_obj_t* title_lbl = CreateWrapLabel(col, title.c_str(), title_font, 6);
    lv_obj_set_style_min_height(title_lbl, static_cast<lv_coord_t>(title_font->line_height * 2 + 6), 0);
    char when[24] = {};
    FormatDateTime(published, when, sizeof(when));
    char meta[160] = {};
    if (when[0] != '\0') {
        std::snprintf(meta, sizeof(meta), "%s · %s", mp_name.c_str(), when);
    } else {
        std::snprintf(meta, sizeof(meta), "%s", mp_name.c_str());
    }
    CreateLabel(col, meta, FCaption(), 0, 0, col_w, FCaption()->line_height);

    if (content != nullptr) {
        if (!content->cover_url.empty()) {
            NewsImage cover;
            cover.url = content->cover_url;
            cover.w = 16;
            cover.h = 9;
            CreateImagePlaceholder(col, cover, col_w, col_w * 9 / 16);
        }
        for (const auto& block : content->blocks) {
            switch (block.type) {
                case NewsBlockType::Paragraph: {
                    CreateWrapLabel(col, block.text.c_str(), FBody(), kBodyLineSpace);
                    break;
                }
                case NewsBlockType::Heading: {
                    const lv_font_t* hf = FHeading();
                    lv_obj_t* row = lv_obj_create(col);
                    lv_obj_remove_style_all(row);
                    lv_obj_set_width(row, lv_pct(100));
                    lv_obj_set_height(row, LV_SIZE_CONTENT);
                    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
                    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                    lv_obj_set_style_pad_column(row, 14, 0);
                    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
                    DisableScroll(row);
                    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_t* bar = lv_obj_create(row);
                    lv_obj_remove_style_all(bar);
                    lv_obj_set_size(bar, 8, 34);
                    lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
                    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
                    lv_obj_set_style_radius(bar, 2, 0);
                    DisableScroll(bar);
                    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_t* label = lv_label_create(row);
                    lv_obj_remove_style_all(label);
                    lv_obj_set_style_text_font(label, hf, 0);
                    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
                    lv_obj_set_style_text_line_space(label, 4, 0);
                    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
                    lv_obj_set_height(label, LV_SIZE_CONTENT);
                    lv_obj_set_flex_grow(label, 1);
                    lv_label_set_text(label, block.text.c_str());
                    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
                    break;
                }
                case NewsBlockType::List: {
                    lv_obj_t* box = lv_obj_create(col);
                    lv_obj_remove_style_all(box);
                    lv_obj_set_width(box, lv_pct(100));
                    lv_obj_set_height(box, LV_SIZE_CONTENT);
                    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
                    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
                    lv_obj_set_style_pad_row(box, 12, 0);
                    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
                    DisableScroll(box);
                    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
                    for (const auto& entry : block.items) {
                        lv_obj_t* row = lv_obj_create(box);
                        lv_obj_remove_style_all(row);
                        lv_obj_set_width(row, lv_pct(100));
                        lv_obj_set_height(row, LV_SIZE_CONTENT);
                        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
                        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
                        lv_obj_set_style_pad_column(row, 12, 0);
                        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
                        DisableScroll(row);
                        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
                        lv_obj_t* dot = lv_obj_create(row);
                        lv_obj_remove_style_all(dot);
                        lv_obj_set_size(dot, 10, 10);
                        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
                        lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
                        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
                        lv_obj_set_style_margin_top(dot, std::max<int>(0, (FBody()->line_height - 10) / 2), 0);
                        DisableScroll(dot);
                        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
                        lv_obj_t* label = lv_label_create(row);
                        lv_obj_remove_style_all(label);
                        lv_obj_set_style_text_font(label, FBody(), 0);
                        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
                        lv_obj_set_style_text_line_space(label, 10, 0);
                        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
                        lv_obj_set_height(label, LV_SIZE_CONTENT);
                        lv_obj_set_flex_grow(label, 1);
                        lv_label_set_text(label, entry.c_str());
                        lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
                    }
                    break;
                }
                case NewsBlockType::Quote: {
                    lv_obj_t* box = lv_obj_create(col);
                    lv_obj_remove_style_all(box);
                    lv_obj_set_width(box, lv_pct(100));
                    lv_obj_set_height(box, LV_SIZE_CONTENT);
                    lv_obj_set_style_border_side(box, LV_BORDER_SIDE_LEFT, 0);
                    lv_obj_set_style_border_width(box, 6, 0);
                    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
                    lv_obj_set_style_pad_left(box, 24, 0);
                    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
                    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
                    DisableScroll(box);
                    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
                    CreateWrapLabel(box, block.text.c_str(), FBody(), 10);
                    break;
                }
                case NewsBlockType::Image: {
                    const lv_coord_t h = ScaledImageHeight(block.image, col_w);
                    CreateImagePlaceholder(col, block.image, col_w, h);
                    if (!block.caption.empty()) {
                        CreateWrapLabel(col, block.caption.c_str(), FCaption(), 4, LV_TEXT_ALIGN_CENTER);
                    }
                    break;
                }
            }
        }
        // 文末来源
        CreateHairline(col, 0, 0, col_w);
        if (!content->source_url.empty()) {
            char source[440];
            std::snprintf(source, sizeof(source), "原文：%s", content->source_url.c_str());
            CreateLabel(col, source, FCaption(), 0, 0, col_w, FCaption()->line_height);
        } else {
            CreateLabel(col, mp_name.c_str(), FCaption(), 0, 0, col_w, FCaption()->line_height);
        }
    } else if (!s_ui.content_error.empty()) {
        lv_obj_t* note = CreateWrapLabel(col, s_ui.content_error.c_str(), FBody(), kBodyLineSpace, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_style_pad_top(note, 48, 0);
        lv_obj_t* retry = MakePillButton(col, "重试", OnContentRetryClicked, false);
        lv_obj_set_size(retry, 220, 64);
        lv_obj_set_style_margin_left(retry, (col_w - 220) / 2, 0);
        lv_obj_set_style_margin_top(retry, 12, 0);
    } else {
        lv_obj_t* note = CreateWrapLabel(col, "正在加载正文…", FBody(), kBodyLineSpace, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_style_pad_top(note, 48, 0);
    }

    UpdateOverlayHeader();
    lv_obj_update_layout(scroller);
    if (s_ui.article_scroll_y > 0) {
        lv_obj_scroll_to_y(scroller, s_ui.article_scroll_y, LV_ANIM_OFF);
    }
}

static void RenderOverlay() {
    if (s_ui.view == 0) {
        DestroyOverlay();
        return;
    }
    DeleteOverlayWidgets();
    NewsImageCancelAll();
    CreateOverlayShell();
    if (s_ui.view == 1) {
        BuildOverlayArticleList();
    } else {
        BuildOverlayArticleContent();
    }
    lv_obj_update_layout(s_ui.overlay);
    if (s_ui.view == 1) {
        UpdateImageWindow(s_ui.list_scroller);
    } else {
        UpdateImageWindow(s_ui.article_scroller);
    }
}

// ------------------------------ 事件回调 ------------------------------

static void OnOverlayBackClicked(lv_event_t*) {
    MpUiPrevPage();
}

static void OnEmptySyncClicked(lv_event_t*) {
    MpUiSyncClicked();
}

static void StartListRefresh() {
    if (s_ui.mp_id.empty()) {
        return;
    }
    if (s_ui.articles_req != nullptr) {
        return;
    }
    if (s_ui.list_scroller != nullptr && lv_obj_is_valid(s_ui.list_scroller)) {
        s_ui.list_scroll_y = lv_obj_get_scroll_y(s_ui.list_scroller);
    }
    s_ui.list_error.clear();
    s_ui.articles_req = MpArticlesLoad(s_ui.mp_id.c_str(), true);
    if (s_ui.articles_req == nullptr) {
        s_ui.list_error = "请求排队失败，请稍后重试";
    }
    RenderOverlay();
}

static void OnRefreshListClicked(lv_event_t*) {
    StartListRefresh();
}

static void OnAccountRowClicked(lv_event_t* e) {
    lv_obj_t* row = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(row)));
    if (s_ui.accounts_shown == nullptr || idx < 0 || idx >= s_ui.accounts_shown->count) {
        return;
    }
    const MpAccount& acc = s_ui.accounts_shown->items[idx];
    s_ui.mp_id = acc.mp_id;
    s_ui.mp_name = acc.name;
    s_ui.filter_unread = false;
    s_ui.list_scroll_y = 0;
    s_ui.list.reset();
    s_ui.list_error.clear();
    s_ui.view = 1;
    s_ui.articles_req = MpArticlesLoad(s_ui.mp_id.c_str(), false);
    if (s_ui.articles_req == nullptr) {
        s_ui.list_error = "请求排队失败，请稍后重试";
    }
    RenderOverlay();
}

static void OnChipAllClicked(lv_event_t*) {
    if (!s_ui.filter_unread) {
        return;
    }
    s_ui.filter_unread = false;
    s_ui.list_scroll_y = 0;
    RenderOverlay();
}

static void OnChipUnreadClicked(lv_event_t*) {
    if (s_ui.filter_unread) {
        return;
    }
    s_ui.filter_unread = true;
    s_ui.list_scroll_y = 0;
    RenderOverlay();
}

static void OnArticleRowClicked(lv_event_t* e) {
    lv_obj_t* row = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(row)));
    if (s_ui.list == nullptr || idx < 0 || idx >= s_ui.list->count) {
        return;
    }
    if (s_ui.list_scroller != nullptr && lv_obj_is_valid(s_ui.list_scroller)) {
        s_ui.list_scroll_y = lv_obj_get_scroll_y(s_ui.list_scroller);
    }
    const MpArticle art = s_ui.list->items[idx];
    MpMarkRead(art.id);
    s_ui.article_id = art.id;
    s_ui.article_title_hint = art.title;
    s_ui.article_mp_name = s_ui.list->name[0] != '\0' ? s_ui.list->name : s_ui.mp_name;
    s_ui.article_time_hint = art.published_at;
    s_ui.article_scroll_y = 0;
    s_ui.content.reset();
    s_ui.content_error.clear();
    s_ui.view = 2;
    s_ui.content_req = MpContentLoad(s_ui.article_id.c_str());
    if (s_ui.content_req == nullptr) {
        s_ui.content_error = "请求排队失败，请稍后重试";
    }
    RenderOverlay();
}

static void OnContentRetryClicked(lv_event_t*) {
    if (s_ui.article_id.empty() || s_ui.content_req != nullptr) {
        return;
    }
    s_ui.content_error.clear();
    s_ui.content_req = MpContentLoad(s_ui.article_id.c_str());
    if (s_ui.content_req == nullptr) {
        s_ui.content_error = "请求排队失败，请稍后重试";
    }
    RenderOverlay();
}

static bool ListGestureTurn(void*, int direction) {
    if (s_ui.view != 1 || s_ui.list_scroller == nullptr || !lv_obj_is_valid(s_ui.list_scroller)) {
        return false;
    }
    if (!ScreenScrollViewportPage(s_ui.list_scroller, direction, s_ui.list_rows)) {
        return false;
    }
    UpdateListProgress();
    UpdateImageWindow(s_ui.list_scroller);
    return true;
}

static void OnListGesture(lv_event_t* e) {
    ScreenHandlePagedGesture(e, ListGestureTurn, nullptr);
}

static bool ArticleGestureTurn(void*, int direction) {
    if (s_ui.view != 2 || s_ui.article_scroller == nullptr || !lv_obj_is_valid(s_ui.article_scroller)) {
        return false;
    }
    if (!ScreenScrollViewportPage(s_ui.article_scroller, direction, nullptr)) {
        return false;
    }
    UpdateImageWindow(s_ui.article_scroller);
    return true;
}

static void OnArticleGesture(lv_event_t* e) {
    ScreenHandlePagedGesture(e, ArticleGestureTurn, nullptr);
}

// ------------------------------ 定时驱动 ------------------------------

static void MaybeStartAccountsRefresh() {
    if (s_ui.accounts_req != nullptr || MpAccountsBusy()) {
        return;
    }
    s_ui.accounts_error.clear();
    s_ui.accounts_req = MpAccountsRefresh();
    if (s_ui.accounts_req == nullptr) {
        s_ui.accounts_error.clear();
    }
}

void MpUiTick() {
    NewsImagePoll();

    // 账号刷新完成
    if (s_ui.accounts_req != nullptr && s_ui.accounts_req->completed.load(std::memory_order_acquire)) {
        MpAccountsRequest req = s_ui.accounts_req;
        s_ui.accounts_req.reset();
        if (!req->ok) {
            s_ui.accounts_error = req->error;
            ESP_LOGW(kMpTag, "accounts refresh failed: %s", req->error);
        } else {
            s_ui.accounts_error.clear();
        }
        if (Book_State().shelf.source_tab == 2 && s_ui.view == 0) {
            RenderAccountsView();
            UpdateShelfQuietMeta();
        }
    }

    // 同步按钮文案
    {
        auto& shelf = Book_State().shelf;
        if (shelf.source_tab == 2 && shelf.shelf_sync_label != nullptr && lv_obj_is_valid(shelf.shelf_sync_label)) {
            lv_label_set_text(shelf.shelf_sync_label, s_ui.accounts_req != nullptr ? "同步中" : "同步");
        }
    }

    // 文章列表请求完成
    if (s_ui.articles_req != nullptr && s_ui.articles_req->completed.load(std::memory_order_acquire)) {
        MpArticleListRequest req = s_ui.articles_req;
        s_ui.articles_req.reset();
        if (req->ok && req->list != nullptr) {
            s_ui.list = req->list;
            s_ui.list_error.clear();
            if (s_ui.list_scroll_y == 0 && s_ui.view == 1) {
                s_ui.list_scroll_y = 0;
            }
        } else {
            if (!req->ok) {
                s_ui.list_error = req->error;
            }
            ESP_LOGW(kMpTag, "articles load failed: %s", req->error);
        }
        if (s_ui.view == 1) {
            RenderOverlay();
        }
    }

    // 正文请求完成
    if (s_ui.content_req != nullptr && s_ui.content_req->completed.load(std::memory_order_acquire)) {
        MpContentRequest req = s_ui.content_req;
        s_ui.content_req.reset();
        if (req->ok && req->content != nullptr) {
            s_ui.content = req->content;
            s_ui.content_error.clear();
        } else {
            s_ui.content.reset();
            s_ui.content_error = req->error;
            ESP_LOGW(kMpTag, "content load failed: %s", req->error);
        }
        if (s_ui.view == 2) {
            RenderOverlay();
        }
    }

    if (s_ui.view == 0 && Book_State().shelf.source_tab == 2) {
        UpdateImageWindow(Book_State().shelf.list_body);
    } else if (s_ui.view == 1) {
        UpdateImageWindow(s_ui.list_scroller);
    } else if (s_ui.view == 2) {
        UpdateImageWindow(s_ui.article_scroller);
    }
}

// ------------------------------ 对外接口 ------------------------------

void MpUiRenderAccounts() {
    if (!s_ui.entered) {
        s_ui.entered = true;
        MpReadEnsureLoaded();
        MpAccountsLoadCache();
        MaybeStartAccountsRefresh();
    }
    if (s_ui.view != 0) {
        return;
    }
    RenderAccountsView();
}

void MpUiLeaveTab() {
    s_ui.entered = false;
    DestroyOverlay();
    auto& shelf = Book_State().shelf;
    if (shelf.list_body != nullptr && lv_obj_is_valid(shelf.list_body) && shelf.list_scr != nullptr &&
        lv_obj_is_valid(shelf.list_scr)) {
        const lv_coord_t sh = shelf.quiet_status_h > 0 ? shelf.quiet_status_h : 60;
        lv_obj_set_pos(shelf.list_body, kQuietShelfMx, kQuietShelfGridTop - sh);
        lv_obj_set_size(shelf.list_body, kQuietShelfW, kQuietShelfContentH);
    }
    if (s_ui.foot_note != nullptr && lv_obj_is_valid(s_ui.foot_note)) {
        lv_obj_add_flag(s_ui.foot_note, LV_OBJ_FLAG_HIDDEN);
    }
    s_ui.accounts_error.clear();
    s_ui.list.reset();
    s_ui.content.reset();
    s_ui.accounts_req.reset();
    s_ui.articles_req.reset();
    s_ui.content_req.reset();
    s_ui.list_error.clear();
    s_ui.content_error.clear();
    s_ui.mp_id.clear();
    s_ui.mp_name.clear();
    s_ui.article_id.clear();
    s_ui.article_title_hint.clear();
    s_ui.article_mp_name.clear();
}

void MpUiOnScreenDeleted() {
    // screen 正在销毁：弹层是 screen 子控件，由 LVGL 统一释放，这里只清指针与数据，不能再 delete。
    ForgetOverlayWidgets();
    s_ui.foot_note = nullptr;
    NewsImageCancelAll();
    s_ui.entered = false;
    s_ui.view = 0;
    s_ui.list.reset();
    s_ui.content.reset();
    s_ui.accounts_shown.reset();
    s_ui.accounts_req.reset();
    s_ui.articles_req.reset();
    s_ui.content_req.reset();
    s_ui.accounts_error.clear();
    s_ui.list_error.clear();
    s_ui.content_error.clear();
    s_ui.mp_id.clear();
    s_ui.mp_name.clear();
    s_ui.article_id.clear();
    s_ui.article_title_hint.clear();
    s_ui.article_mp_name.clear();
    s_ui.list_scroll_y = 0;
    s_ui.article_scroll_y = 0;
}

bool MpUiOverlayActive() {
    return s_ui.view != 0 && s_ui.overlay != nullptr && lv_obj_is_valid(s_ui.overlay);
}

bool MpUiPrevPage() {
    if (s_ui.view == 2) {
        lv_obj_t* sc = s_ui.article_scroller;
        if (sc != nullptr && lv_obj_is_valid(sc) && lv_obj_get_scroll_y(sc) > 0) {
            ScreenScrollViewportPage(sc, -1, nullptr);
            UpdateImageWindow(sc);
            return true;
        }
        s_ui.article_scroll_y = 0;
        s_ui.content.reset();
        s_ui.content_error.clear();
        s_ui.content_req.reset();
        s_ui.view = 1;
        s_ui.list_scroll_y = 0;
        RenderOverlay();
        return true;
    }
    if (s_ui.view == 1) {
        lv_obj_t* sc = s_ui.list_scroller;
        if (sc != nullptr && lv_obj_is_valid(sc) && lv_obj_get_scroll_y(sc) > 0) {
            ScreenScrollViewportPage(sc, -1, s_ui.list_rows);
            UpdateListProgress();
            UpdateImageWindow(sc);
            return true;
        }
        CloseOverlayToAccounts();
        return true;
    }
    return false;
}

void MpUiNextPage() {
    if (s_ui.view == 2) {
        lv_obj_t* sc = s_ui.article_scroller;
        if (sc != nullptr && lv_obj_is_valid(sc)) {
            ScreenScrollViewportPage(sc, 1, nullptr);
            UpdateImageWindow(sc);
        }
        return;
    }
    if (s_ui.view == 1) {
        lv_obj_t* sc = s_ui.list_scroller;
        if (sc != nullptr && lv_obj_is_valid(sc)) {
            ScreenScrollViewportPage(sc, 1, s_ui.list_rows);
            UpdateListProgress();
            UpdateImageWindow(sc);
        }
    }
}

bool MpUiCloseOverlay() {
    if (s_ui.view == 0) {
        return false;
    }
    CloseOverlayToAccounts();
    return true;
}

void MpUiSyncClicked() {
    if (Book_State().shelf.source_tab != 2) {
        return;
    }
    if (s_ui.accounts_req != nullptr) {
        ScreenShowToast("正在同步公众号");
        return;
    }
    s_ui.accounts_error.clear();
    s_ui.accounts_req = MpAccountsRefresh();
    if (s_ui.accounts_req == nullptr && !MpAccountsBusy()) {
        ScreenShowToast("同步失败，请稍后重试");
        return;
    }
    if (s_ui.view == 0) {
        RenderAccountsView();
    }
}

int MpUiAccountCount() {
    const MpAccountsPtr snap = MpAccountsSnapshot();
    return snap != nullptr ? static_cast<int>(snap->count) : 0;
}

bool MpUiSyncing() {
    return s_ui.accounts_req != nullptr;
}
