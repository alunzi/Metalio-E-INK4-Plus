#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#include <string>
#include <vector>
#include <strings.h>
#include <dirent.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>
#include "ui/common/widgets/storage_error_text.h"
#include "ui/common/widgets/fixed_footer.h"
#include "assets/lang_screen.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/apps/book/settings/book_settings_sheet.h"
#include "assets/lang_reader.h"
#include "boards/common/bus/flash_access.h"
#include "business/reader/txt_chapter.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/screen_draw.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_geom.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "ui/apps/book/reader/book_auto_turn.h"
#include "ui/apps/book/reader/book_layout_debounce.h"
#include "ui/apps/book/reader/book_layout_worker.h"
#include "ui/apps/book/reader/book_reader_body.h"
#include "ui/apps/book/reader/book_reader_orient.h"
#include "ui/apps/book/reader/book_reader_overlay.h"
#include "ui/apps/book/reader/book_toc_footer.h"
#include "ui/apps/book/settings/book_bookmark_art.h"
#include "ui/apps/book/settings/book_font_multi.h"
#include "ui/apps/book/settings/book_sheet_icons.h"
#include "ui/apps/book/settings/book_tap_ui.h"
#include "business/reader/book_tap_zones.h"
#include "ui/apps/book/settings/book_audiobook_ctrl.h"
#include "ui/apps/book/settings/book_ttf_actions.h"
#include "ui/apps/book/settings/book_ttf_panel.h"
#include "business/audiobook/audiobook_prefs.h"
#include "business/audiobook/audiobook_voices.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/drawing/ui_theme.h"
#include "assets/lang_config.h"
#include "business/reader/book_reader_prefs.h"
#include "business/reader/book_bookmark_jobs.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_scrollbar.h"

static void OnSheetFooterLayout(lv_event_t* event);
static void ApplyInformationGeometry(const lv_area_t& previous_area);
static void SetLiveSheetButton(lv_obj_t* button, bool active);

static constexpr int kTabAudiobook = 2;
static constexpr int kTabBookmark = 3;
static constexpr int kTabSettings = 4;
static constexpr int kDurationTab = 5;
static constexpr int kNavTabCount = 5;
static constexpr int kReadingCardSideInset = 4;    // 主卡片左右内收的物理像素
static constexpr int kReadingCardBorderWidth = 2;  // 顶部及导航横向分隔线宽度

enum BookSettingsSheetSettingsPage {
    kSettingsHome,
    kSettingsRotation,
    kSettingsFooter,
    kSettingsTapZones,
    kSettingsBackground,
    kSettingsWriting,
    kSettingsAntialias,
    kSettingsSpacing,
    kSettingsUnderline,
    kSettingsTurning,
    kSettingsFooterCustom,
};

// 字体页（留白·静读 v11）几何：680×1212 内容区像素；sheet 局部坐标 = 全局 -(4,360)
static constexpr int kFontSheetTop = 360;     // 浮层固定顶边（上方露出正文预览）
static constexpr int kFontHeaderH = 88;       // 标题行高（360..448）
static constexpr int kFontContentX = 28;      // 内容列左缘（全局 32）
static constexpr int kFontContentW = 616;     // 内容列宽（全局 32..648）
static constexpr int kFontRowH = 54;          // 字体行高
static constexpr int kFontRowPitch = 64;      // 行步进（8 行/页，y0 全局 450）
static constexpr int kFontListY = 2;          // 列表在 body 内 y（全局 450=360+88+2）
static constexpr int kFontListW = 632;        // 列表视口宽（含右侧 16px 页边给页码竖条）
static constexpr int kFontListH = 502;        // 7*64+54
static constexpr int kFontReadoutY = 516;     // 字号读数行在 body 内 y（全局 964）
static constexpr int kFontSliderY = 568;      // 滑杆行在 body 内 y（全局 1016，中心 1046）
static constexpr int kFontSliderX = 112;      // 轨道在 body 内 x（全局 116）
static constexpr int kFontSliderW = 448;      // 轨道宽（全局 116..564）
static constexpr int kFontStepW = 60;         // A− / A+ 热区宽高
static constexpr int kFontStepX = 28;         // A− 热区（全局 32..92）
static constexpr int kFontStepRX = 584;       // A+ 热区（全局 588..648）
static constexpr int kFontSizeMin = 20;
static constexpr int kFontSizeMax = 80;
// 字号草稿只即时刷读数与滑块；预览重排允许慢一拍（松手停顿后再应用）
static constexpr int kFontPreviewDebounceMs = 650;

// 阅读设置首页（v13 单列列表 + 右侧常显滚动条）：与字体页同坐标系（sheet 局部 = 全局 -(4,360)）
static constexpr int kHomeRowX = 52;          // 行左缘（全局 56）
static constexpr int kHomeRowW = 592;         // 行宽（全局 56..648）
static constexpr int kHomeRowH = 66;          // 行高
static constexpr int kHomeRowPitch = 92;      // 行步进
static constexpr int kHomeListY = 16;         // 列表视口在 body 内 y（全局 464 = 360+88+16）
static constexpr int kHomeListH = 612;        // 列表视口高（全局 464..1076）
static constexpr int kHomeValueX = 334;       // 当前值左缘（行内）
static constexpr int kHomeValueW = 232;       // 当前值宽（行内右缘 566）
static constexpr int kHomeChevronX = 576;     // 右向 chevron 左缘（行内 10×20）
static constexpr int kHomeChevronTop = 23;    // chevron 顶缘（(66-20)/2）
static constexpr int kHomeBarW = 4;           // 右侧滚动条宽（全局 x=660..663）
static constexpr int kHomeBarRightInset = 14; // 滚动条相对列表右缘内缩

// 阅读设置 v17（1-bit iOS 分组卡片）几何：680×1212 内容区像素（sheet 局部 = 全局 -(4,sheet_top)）
static constexpr int kV17SheetRadius = 24;   // 浮层顶部圆角
static constexpr int kV17PadX = 22;          // 内容区左右留白（进入 body 内容列后卡片宽 624）
static constexpr int kV17PadY = 24;          // 内容区上下留白
static constexpr int kV17CardR = 18;         // 分组卡片圆角
static constexpr int kV17CardInset = 28;     // 卡片内标签/分隔线左内缩（全局 x=56）
static constexpr int kV17CardRightInset = 24;
static constexpr int kV17RowH = 64;          // 行高
static constexpr int kV17HeadH = 36;         // 小节标题高
static constexpr int kV17HeadGap = 6;        // 小节标题到卡片间距
static constexpr int kV17GroupGap = 32;      // 组间距
static constexpr int kV17CheckSize = 26;     // 行尾勾选标记
static constexpr int kV17ChevronW = 12;      // 行尾 chevron
static constexpr int kV17ChevronH = 22;
static constexpr int kV17SwitchW = 56;       // 开关胶囊 56×34
static constexpr int kV17SwitchH = 34;
static constexpr int kV17StepperW = 116;     // 步进胶囊 116×44
static constexpr int kV17StepperH = 44;
static constexpr int kV17TapGridH = 3 * 176; // 触摸分区网格卡高（3×176）
static constexpr int kV17TapPickH = 10 * 64; // 选择动作卡高（10 行）

// v17 适用范围：全部底部标签页（目录/字体/听书/书签/设置），仅阅读方向页与时长页保持旧布局
static bool SheetUsesV17() {
    const auto& settings = Book_State().settings;
    if (settings.reader_tab == kDurationTab) {
        return false;
    }
    if (settings.reader_tab == kTabSettings) {
        return settings.reader_settings_page != kSettingsRotation;
    }
    return true;
}

struct BookSettingsSheetSheetBinding {
    lv_obj_t* button;
    lv_event_cb_t event;
    int value;
    bool mask;
};

static std::vector<BookSettingsSheetSheetBinding> s_sheet_bindings;
static constexpr int kSheetProgressBase = 10000;  // 进度跳转编码起点，与目录索引区分
static lv_obj_t* s_live_body = nullptr;
static lv_obj_t* s_tab_nav = nullptr;
static lv_obj_t* s_tab_selection = nullptr;
static lv_obj_t *s_bookmark_button = nullptr, *s_bookmark_icon = nullptr, *s_duration_value = nullptr,
                *s_progress_value = nullptr, *s_progress_slider = nullptr, *s_chapter_prev = nullptr,
                *s_chapter_next = nullptr;
static int s_live_tab = -1, s_live_width = 0, s_live_height = 0;
static int s_live_settings_page = -1;
static uint32_t s_live_font_revision = 0; // 现有字体控件对应的目录内容代次
static std::shared_ptr<const AudiobookVoiceCatalog> s_voice_catalog; // 当前列表对应的不可变快照
struct V17PageCtx {
    int* page = nullptr;
    int pages = 1;
    lv_obj_t* card = nullptr;         // 页边竖条的垂直范围
    void (*changed)(int) = nullptr;   // 翻页后、重建前的业务联动
};

static int s_v17_toc_page = -1;
static int s_v17_voice_page = 0;
static int s_v17_bookmark_page = 0;
static lv_obj_t* s_v17_toc_card = nullptr;
static int s_v17_toc_card_w = 0;
static int s_v17_toc_live_count = -1;
static bool s_v17_toc_live_home = false;
static V17PageCtx s_v17_font_ctx, s_v17_toc_ctx, s_v17_voice_ctx, s_v17_book_ctx;
static int s_voice_preview_index = -1;
static int64_t s_voice_preview_until_us = 0;
static lv_timer_t* s_voice_preview_timer = nullptr;

static void RequestAudiobookVoices(bool force = false);
static std::string FormatAudiobookCustomTimerText(int minutes);

static lv_coord_t SheetNavHeight() {
    const int height = LV_HOR_RES > LV_VER_RES
                           ? std::min<int>(UiSy(74), std::max<int>(UiFont(UiFontRole::TitleEmphasis)->line_height,
                                                                   Book_ItemFont()->line_height) +
                                                         54)
                           : UiSy(74);
    const int content_height =
        std::max<int>(UiFont(UiFontRole::TitleEmphasis)->line_height, Book_ItemFont()->line_height) +
        std::max({SheetFontIcon()->header.h, SheetTocIcon()->header.h, SheetAudiobookIcon()->header.h,
                  SheetBookmarkNavIcon()->header.h, SheetSettingsIcon()->header.h}) +
        UiSy(32);
    return std::min<int>(std::max(height, content_height), LV_VER_RES / 6);
}

static int ReadingSheetTabHeaderHeight() {
    const int tab = Book_State().settings.reader_tab;
    if (tab == kDurationTab) {
        return 0;
    }
    // v17 全部标签页统一固定标题栏 88（圆形返回钮 + 居中 30px 粗体标题）
    if (SheetUsesV17()) {
        return kFontHeaderH;
    }
    return ReadingSheetHeaderHeight();
}

static int ReadingSheetBodyPadding() {
    const int tab = Book_State().settings.reader_tab;
    return tab == 0 || (tab == kTabBookmark && LV_HOR_RES > LV_VER_RES) ? 0 : UiSy(4);
}

static int SettingsRowHeight() {
    return std::max<int>(UiSy(60), ScreenTextHeight(Book_ItemFont()) + UiSy(20) + 4);
}

static int SettingsPreviewButtonHeight() {
    return std::max<int>(UiSy(150), ScreenTextHeight(Book_ItemFont(), 4) + UiSy(12) + 4);
}

static int ReadingSummaryHeight() {
    return std::max<int>(UiSy(80), 2 * Book_ItemFont()->line_height + UiSy(22 + 5 + 4));
}

static int ReadingProgressControlsHeight() {
    return std::max<int>(UiSy(44), Book_ItemFont()->line_height + UiSy(16));
}

static lv_obj_t* SheetLabel(lv_obj_t* parent, const char* text, const lv_font_t* font = nullptr) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font ? font : Book_ItemFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static lv_obj_t* SheetBox(lv_obj_t* parent, int w, int h) {
    auto* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, w, h);
    Book_DisableScroll(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    return box;
}

static lv_obj_t* SheetButton(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb, intptr_t value = 0,
                             bool active = false, lv_coord_t radius = LV_RADIUS_CIRCLE, bool align_left = false) {
    auto* btn = SheetBox(parent, w, h);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(btn, active ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    if (cb) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(value));
    } else {
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    }
    auto* label = SheetLabel(btn, text);
    const int inset = align_left ? UiSx(12) : 6;
    ScreenFitLabel(label, std::max<int>(1, w - static_cast<int>(inset) * 2), h - 6,
                   active ? UiFont(UiFontRole::Emphasis) : Book_ItemFont());
    lv_obj_set_style_text_color(label, active ? UiColorBackground() : UiColorForeground(), 0);
    if (align_left) {
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, inset, 0);
    } else {
        lv_obj_center(label);
    }
    return btn;
}

static void SheetTabEvent(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    SelectReadingSheetTab(static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e))));
}

static void SheetClose(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const auto& st = Book_State();
    if (st.ttf.ttf_multi) {
        OnTtfMultiCancel(e);
    } else if (st.settings.font_multi) {
        ExitFontMultiMode(true);
    } else if (st.settings.bookmark_multi) {
        ResetBookmarkSelection();
        RequestSettingsSheetPaint();
    } else {
        BookLvAsync(AsyncHideReadChrome);
    }
}

static void SheetScrollBegin(lv_event_t* e) {
    auto& settings = Book_State().settings;
    if (lv_event_get_target(e) != settings.reader_sheet_scroll) {
        return;
    }
    settings.reader_scroll_last = lv_obj_get_scroll_y(settings.reader_sheet_scroll);
    settings.reader_sheet_scrolling = true;
    EpdSetUiScrolling(true);
}

static void SheetScrollMove(lv_event_t* e) {
    auto& settings = Book_State().settings;
    auto* list = static_cast<lv_obj_t*>(lv_event_get_target(e));
    static bool adjusting = false;
    if (adjusting || !settings.reader_sheet_scrolling || list != settings.reader_sheet_scroll ||
        !TouchUiFingerIsDown()) {
        return;
    }
    // 仅加速当前输入设备实际拖动的列表，恢复位置和按钮翻页不参与加速。
    auto* indev = lv_indev_active();
    if (!indev || lv_indev_get_scroll_obj(indev) != list) {
        return;
    }
    const int current = lv_obj_get_scroll_y(list);
    const int delta = current - settings.reader_scroll_last;
    if (delta) {
        const int maximum = std::max<int>(0, current + lv_obj_get_scroll_bottom(list));
        const int target = std::max<int>(0, std::min<int>(maximum, current + delta * 2));
        adjusting = true;
        lv_obj_scroll_to_y(list, target, LV_ANIM_OFF);
        adjusting = false;
    }
    settings.reader_scroll_last = lv_obj_get_scroll_y(list);
}

static void SheetScrollEnd(lv_event_t* e) {
    auto& settings = Book_State().settings;
    auto* target = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const int tab = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (target == settings.reader_sheet_scroll && tab >= 0 && tab < 5) {
        settings.reader_scroll[tab] = lv_obj_get_scroll_y(target);
    }
    if (target == settings.reader_sheet_scroll && settings.reader_sheet_scrolling) {
        settings.reader_sheet_scrolling = false;
        EpdSetUiScrolling(false);
    }
}

static bool SheetNavigationReady() {
    const auto& st = Book_State();
    if (!st.reader.session || !st.reader.session->IsOpen() || st.reader.prefs_reopen_pending ||
        st.reader.layout_again || st.reader.opening.load()) {
        return false;
    }
    return !st.reader.deferred_cleanup && !st.reader.standby_paused;
}

static void SheetJumpAsync(void* data) {
    if (!SheetNavigationReady()) {
        return;
    }
    const int encoded = static_cast<int>(reinterpret_cast<intptr_t>(data));
    const bool progress = encoded >= kSheetProgressBase;
    const auto kind = progress ? BookSession::NavigationKind::kProgress : BookSession::NavigationKind::kToc;
    const int target = progress ? encoded - kSheetProgressBase : encoded;
    const bool ok = RequestReaderNavigation(kind, target);
    if (ok) {
        HideReadChrome();
        RequestRenderReaderPage();
    }
}

static void SheetTocJump(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookLvAsync(SheetJumpAsync, lv_event_get_user_data(e));
}

static void SheetChapterAsync(void* data) {
    auto& st = Book_State();
    if (!SheetNavigationReady() || st.reader.read_chrome != BookUiState::ReadChrome::kSettings) {
        return;
    }
    const int delta = static_cast<int>(reinterpret_cast<intptr_t>(data));
    const auto kind = st.reader.session->IsPageImagesMode() ? BookSession::NavigationKind::kDelta
                                                            : BookSession::NavigationKind::kChapterDelta;
    if (RequestReaderNavigation(kind, delta)) {
        RequestRenderReaderPage();
        RequestSettingsSheetPaint();
    }
}

static void SheetChapter(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookLvAsync(SheetChapterAsync, lv_event_get_user_data(e));
}

static void SheetSeek(lv_event_t* e) {
    const int value = lv_slider_get_value(static_cast<lv_obj_t*>(lv_event_get_target(e)));
    BookLvAsync(SheetJumpAsync, reinterpret_cast<void*>(static_cast<intptr_t>(kSheetProgressBase + value)));
}

static lv_obj_t* SheetSlider(lv_obj_t* parent, int value, int max, int w) {
    auto* slider = lv_slider_create(parent);
    lv_obj_set_width(slider, w);
    ScreenStyleProgressSlider(slider);
    lv_slider_set_range(slider, 0, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    return slider;
}

static void ConfigureSheetScroll(lv_obj_t* list) {
    auto& settings = Book_State().settings;
    settings.reader_sheet_scroll = list;
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_clear_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_clear_flag(list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(list, UiColorForeground(), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list, UiSx(5), LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(list, SheetScrollMove, LV_EVENT_SCROLL, nullptr);
    lv_obj_add_event_cb(list, SheetScrollBegin, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_add_event_cb(list, SheetScrollEnd, LV_EVENT_SCROLL_END,
                        reinterpret_cast<void*>(static_cast<intptr_t>(settings.reader_tab)));
}

static int SettingsColumn(lv_obj_t* parent, std::initializer_list<const char*> captions) {
    const auto* font = Book_ItemFont();
    int text = static_cast<int>(UiSx(72));
    if (font) {
        for (const char* caption : captions) {
            if (caption && *caption) {
                text = std::max<int>(
                    text, static_cast<int>(ScreenMeasureTextWidth(font, caption)) + static_cast<int>(UiSx(8)));
            }
        }
    }
    lv_obj_update_layout(parent);
    const int row = std::max<int>(1, static_cast<int>(lv_obj_get_content_width(parent)));
    const int cap = std::max<int>(static_cast<int>(UiSx(88)), row - static_cast<int>(UiSx(180)));
    return std::min<int>(text, cap);
}

static void PlaceSettingsCaption(lv_obj_t* label, int column) {
    lv_obj_set_style_text_font(label, Book_ItemFont(), 0);
    lv_obj_set_width(label, std::max<int>(1, column - static_cast<int>(UiSx(8))));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
}

static constexpr int kAdjustFont = 100;
static constexpr int kAdjustAutoTurn = 101;
static constexpr int kAdjustShake = 102;
static constexpr int kAdjustAudiobookSpeed = 103;
static constexpr int kAdjustAudiobookTimerHours = 104;
static constexpr int kAdjustAudiobookTimerMinutes = 105;
static BookTextOption s_margin_option = BookTextOption::MarginTop;  // 当前选中的阅读边距

static uint32_t s_custom_footer_draft = 0; // 仅应用后提交阅读偏好
static int s_custom_footer_selected = -1; // 当前正在编辑的信息，-1 为未选中

struct BookSettingsFooterWidgets {
    lv_obj_t* owner = nullptr; // 所属面板，删除时清空控件引用
    lv_obj_t* items[kBookInformationCount] = {};
    lv_obj_t* positions[6] = {};
    lv_obj_t* board = nullptr; // 在主绘制阶段绘制连接，避免浅灰线在单色屏消失
    BookInformationView preview;
};

static BookSettingsFooterWidgets s_custom_footer_widgets;

struct BookSettingsSheetNumericRow {
    int option = 0, value = 0, original = 0, minimum = 0, maximum = 0, step = 1;  // 手势内的参数快照
    lv_obj_t* label = nullptr;                                                    // 数值显示，重建前清理
    bool active = false;                                                          // 按住期间不重建控件
    lv_obj_t *unit = nullptr, *decrease = nullptr, *increase = nullptr;           // 数值单位和调节按钮
    bool adjustable = true;                                                       // EF 字体不允许改变字号
    bool compact = false;                                                         // v17 分组卡片行：25px 数值右对齐
};

static std::vector<BookSettingsSheetNumericRow> s_numeric_rows;
static bool s_numeric_refresh_pending = false; // 数值调节结束后补做同页后台刷新

static bool NumericAdjustmentActive() {
    return std::any_of(s_numeric_rows.begin(), s_numeric_rows.end(), [](const auto& row) { return row.active; });
}

static void UpdateNumericValue(BookSettingsSheetNumericRow& row) {
    char text[24];
    std::snprintf(text, sizeof(text), "%d", row.value);
    const char* previous = row.label ? lv_label_get_text(row.label) : nullptr;
    const bool changed = !previous || std::strcmp(previous, text) != 0;
    if (!changed) {
        return;
    }
    lv_label_set_text(row.label, text);
    EpdRequestBlackEqualization();
    if (!row.unit) {
        return;
    }
    auto* box = lv_obj_get_parent(row.label);
    if (row.compact) {
        const auto* compact_font = UiFont(UiFontRole::Caption);
        lv_obj_set_style_text_font(row.label, compact_font, 0);
        lv_obj_set_style_text_font(row.unit, compact_font, 0);
        lv_obj_set_size(row.label, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_size(row.unit, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_update_layout(box);
        const char* unit_text = lv_label_get_text(row.unit);
        const int unit_w = (unit_text && unit_text[0]) ? lv_obj_get_width(row.unit) : 0;
        lv_obj_align(row.label, LV_ALIGN_RIGHT_MID, unit_w > 0 ? -(unit_w + 2) : 0, 0);
        lv_obj_align(row.unit, LV_ALIGN_RIGHT_MID, 0, 0);
        return;
    }
    const auto* number_font = Book_ItemFont();
    const auto* unit_font = Book_ItemFont();
    lv_obj_set_style_text_font(row.label, number_font, 0);
    lv_obj_set_style_text_font(row.unit, unit_font, 0);
    lv_obj_set_size(row.label, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_size(row.unit, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_update_layout(box);
    const int gap = UiSx(2), number_width = lv_obj_get_width(row.label);
    const int left = (lv_obj_get_content_width(box) - number_width - lv_obj_get_width(row.unit) - gap) / 2;
    lv_obj_align(row.label, LV_ALIGN_LEFT_MID, left, 0);
    const int baseline =
        (number_font->line_height - unit_font->line_height) / 2 - number_font->base_line + unit_font->base_line;
    lv_obj_align(row.unit, LV_ALIGN_LEFT_MID, left + number_width + gap, baseline);
}

static void UpdateNumericBounds(BookSettingsSheetNumericRow& row) {
    if (!row.decrease || !row.increase) {
        return;
    }
    for (auto* button : {row.decrease, row.increase}) {
        const bool enabled =
            row.adjustable && (button == row.decrease ? row.value > row.minimum : row.value < row.maximum);
        SetSheetBtnEnabled(button, enabled);
        if (enabled) {
            lv_obj_remove_state(button, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(button, LV_STATE_DISABLED);
        }
    }
}

static const char* SettingsPageTitle(int page) {
    switch (page) {
        case kSettingsRotation:
            return LangString_BOOK_ORIENT_TITLE;
        case kSettingsFooter:
            return LangString_BOOK_CHAPTER_PROGRESS;
        case kSettingsFooterCustom:
            return LangString_BOOK_CUSTOM_LAYOUT;
        case kSettingsTapZones:
            return LangString_BOOK_TAP_ZONES_TITLE;
        case kSettingsBackground:
            return LangString_BOOK_BACKGROUND_TITLE;
        case kSettingsWriting:
            return LangString_BOOK_WRITING_TITLE;
        case kSettingsAntialias:
            return LangString_BOOK_ANTIALIAS;
        case kSettingsSpacing:
            return LangString_BOOK_SPACING_TITLE;
        case kSettingsUnderline:
            return LangString_BOOK_UNDERLINE;
        case kSettingsTurning:
            return LangString_BOOK_TURN_TITLE;
        default:
            return LangString_BOOK_READING_SETTINGS;
    }
}

static int TextValue(BookTextOption option) {
    const int value = BookReaderPrefsTextValue(option);
    if (value >= 0) {
        return value;
    }
    switch (option) {
        case BookTextOption::ParaGap:
            return BookReaderPrefsParaGap();
        case BookTextOption::LineGap:
            return (BookFont()->line_height * BookReaderPrefsLineSpacingPercent() + 50) / 100;
        case BookTextOption::Margin:
            return BookReaderPrefsMarginLeft();
        case BookTextOption::MarginTop:
            return BookReaderPrefsMarginTop();
        case BookTextOption::MarginBottom:
            return BookReaderPrefsMarginBottom();
        case BookTextOption::MarginLeft:
            return BookReaderPrefsMarginLeft();
        case BookTextOption::MarginRight:
            return BookReaderPrefsMarginRight();
        default:
            return value;
    }
}

static void RedrawReadingText() {
    if (DeferComicTextSetting()) {
        return;
    }
    CancelReaderPageWork();
    RequestRenderReaderPage();
}

static void CommitNumeric(BookSettingsSheetNumericRow& row) {
    if (!row.active) {
        return;
    }
    row.active = false;
    if (row.value == row.original) {
        return;
    }
    if (row.option == kAdjustFont) {
        if (BookReaderPrefsFontSize() > 0 && PrepareBookFont(BookReaderPrefsFontFile(), row.value)) {
            ScheduleLayoutApply(true);
        }
    } else if (row.option == kAdjustShake) {
        BookReaderPrefsSetShakeLevel(row.value);
    } else if (row.option == kAdjustAutoTurn) {
        BookReaderPrefsSetAutoTurnSeconds(row.value);
        ResetReaderAutoTurnDeadline();
    } else if (row.option == kAdjustAudiobookSpeed) {
        // 合并连续设置变更，取消旧音频后从当前句重合成。
        if (AudiobookPrefsSetSpeed(row.value)) {
            BookAudiobookOnSettingsChanged();
        } else {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
            RequestSettingsSheetPaint();
        }
    } else if (row.option == kAdjustAudiobookTimerHours || row.option == kAdjustAudiobookTimerMinutes) {
        int hours = 0;
        int minutes = 0;
        for (const auto& item : s_numeric_rows) {
            if (item.option == kAdjustAudiobookTimerHours) {
                hours = item.value;
            } else if (item.option == kAdjustAudiobookTimerMinutes) {
                minutes = item.value;
            }
        }
        const int total = std::clamp(hours * 60 + minutes, 1, kAudiobookTimerMaxMinutes);
        if (!AudiobookPrefsSetCustomTimerMinutes(total)) {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
            RequestSettingsSheetPaint();
            return;
        }
        BookAudiobookOnTimerChanged();
        const int synced_h = total / 60;
        const int synced_m = total % 60;
        for (auto& item : s_numeric_rows) {
            if (item.option == kAdjustAudiobookTimerHours && item.value != synced_h) {
                item.value = synced_h;
                UpdateNumericValue(item);
                UpdateNumericBounds(item);
            } else if (item.option == kAdjustAudiobookTimerMinutes && item.value != synced_m) {
                item.value = synced_m;
                UpdateNumericValue(item);
                UpdateNumericBounds(item);
            }
        }
    } else {
        BookReaderPrefsSetTextValue(static_cast<BookTextOption>(row.option), row.value);
        if (row.option == static_cast<int>(BookTextOption::UnderlineOffset)) {
            RedrawReadingText();
        } else {
            ScheduleLayoutApply(false);
        }
    }
}

static void NumericEvent(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const int encoded = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const size_t index = static_cast<size_t>(std::abs(encoded) - 1);
    if (index >= s_numeric_rows.size()) {
        return;
    }
    auto& row = s_numeric_rows[index];
    const auto code = lv_event_get_code(event);
    auto* button = static_cast<lv_obj_t*>(lv_event_get_target(event));
    if (code == LV_EVENT_PRESSED) {
        row.original = row.value;
        row.active = true;
        lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(button, 0), UiColorBackground(), 0);
        EpdRequestBlackEqualization();
    }
    if (row.active && (code == LV_EVENT_PRESSED || code == LV_EVENT_LONG_PRESSED_REPEAT)) {
        row.value = std::clamp(row.value + (encoded > 0 ? row.step : -row.step), row.minimum, row.maximum);
        UpdateNumericValue(row);
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(button, 0), UiColorForeground(), 0);
        CommitNumeric(row);
        UpdateNumericBounds(row);
        EpdRequestBlackEqualization();
        if (s_numeric_refresh_pending && !NumericAdjustmentActive()) {
            s_numeric_refresh_pending = false;
            RequestSettingsSheetPaint();
        }
    }
}

static void OnMarginSide(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const auto option = static_cast<BookTextOption>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (option == s_margin_option) {
        return;
    }
    s_margin_option = option;
    RequestSettingsSheetPaint();
}

static void SettingsNavigate(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    auto& st = Book_State();
    st.settings.reader_settings_page = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    st.tap.tap_zone_pick_cell = -1;
    st.settings.reader_scroll[kTabSettings] = 0;
    RebuildSettingsSheet();
}

static void SettingsBack(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    auto& st = Book_State();
    if (st.settings.reader_tab == kTabAudiobook && st.settings.audiobook_voice_picker) {
        BookAudiobookCloseVoicePicker();
        return;
    }
    if (st.settings.reader_tab == kTabAudiobook && st.settings.audiobook_custom_timer_picker) {
        BookAudiobookCloseCustomTimerPicker();
        return;
    }
    if (st.settings.reader_tab == kTabSettings && st.settings.reader_settings_page != kSettingsHome) {
        if (st.settings.reader_settings_page == kSettingsTapZones && TapZonePickOpen()) {
            st.tap.tap_zone_pick_cell = -1;
        } else if (st.settings.reader_settings_page == kSettingsFooterCustom) {
            st.settings.reader_settings_page = kSettingsFooter;
        } else {
            st.settings.reader_settings_page = kSettingsHome;
            st.tap.tap_zone_pick_cell = -1;
        }
        st.settings.reader_scroll[kTabSettings] = 0;
        RebuildSettingsSheet();
    } else {
        SheetClose(event);
    }
}

static void SettingsReset(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    if (Book_State().settings.reader_tab == 1) {
        if (PrepareBookFont(kBookReaderDefaultFontFile, 0)) {
            ScheduleLayoutApply(true);
        }
    } else if (Book_State().settings.reader_tab == kTabAudiobook) {
        if (!AudiobookPrefsRestoreDefaults()) {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
            return;
        }
        BookAudiobookApplyEnabled(false);
        Book_State().settings.audiobook_voice_picker = false;
        Book_State().settings.audiobook_custom_timer_picker = false;
        s_v17_voice_page = -1;
        BookAudiobookOnVoicePickerClosed();
        RebuildSettingsSheet();
    } else {
        BookTapZonesResetDefaults();
        BookReaderPrefsResetReading();
        SyncReaderAutoTurnFromPrefs();
        EpdSetReaderEffect(EpdEffect::None);
        SyncReaderAutoOrient();
        if (DisplayUiGetOrient() != kBookReaderOrientPortrait) {
            ApplyReaderOrient(kBookReaderOrientPortrait);
        } else {
            ScheduleLayoutApply(false);
        }
        SyncFooterClockTimer();
    }
    RequestSettingsSheetPaint();
}

static void TextChoice(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const int encoded = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    BookReaderPrefsSetTextValue(encoded >= 10 ? BookTextOption::AaStrength : BookTextOption::Indent, encoded % 10);
    RequestSettingsSheetPaint();
    if (encoded >= 10) {
        RedrawReadingText();
    } else {
        ScheduleLayoutApply(false);
    }
}

static void SheetShakeTurnToggle(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookReaderPrefsSetShakeTurn(!BookReaderPrefsShakeTurn());
    SyncReaderAutoOrient();
    RequestSettingsSheetPaint();
}

static void SheetAudiobookToggle(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookAudiobookApplyEnabled(!AudiobookPrefsEnabled());
    RequestSettingsSheetPaint();
}

static void SheetAudiobookOpenCustomTimer(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    auto& st = Book_State();
    st.settings.audiobook_voice_picker = false;
    s_v17_voice_page = -1;
    if (!AudiobookPrefsTimerCustom()) {
        if (!AudiobookPrefsSetCustomTimerMinutes(AudiobookPrefsCustomTimerMinutes())) {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
            return;
        }
        BookAudiobookOnTimerChanged();
    }
    st.settings.audiobook_custom_timer_picker = true;
    RebuildSettingsSheet();
}

static void SheetAudiobookTimer(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int minutes = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (minutes == -1) {
        SheetAudiobookOpenCustomTimer(e);
        return;
    }
    if (minutes == AudiobookPrefsTimerMinutes() && !AudiobookPrefsTimerCustom()) return;
    if (!AudiobookPrefsSetTimerMinutes(minutes)) {
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
        return;
    }
    BookAudiobookOnTimerChanged();
    RequestSettingsSheetPaint();
}

static void OnAudiobookVoicesLoaded(void*) {
    auto& st = Book_State();
    if (!st.settings.audiobook_voice_picker || st.settings.reader_tab != kTabAudiobook) {
        return;
    }
    // 拉取失败（含保留旧表的情况）用居中 toast，文案复用「请检查网络」类已有串。
    if (!AudiobookVoiceLastError().empty()) {
        ScreenShowToast(LangString_OTA_CHECK_FAILED);
    }
    RebuildSettingsSheet();
}

static void SheetAudiobookOpenVoices(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    auto& st = Book_State();
    st.settings.audiobook_custom_timer_picker = false;
    st.settings.audiobook_voice_picker = true;
    // 进入列表后定位到已保存音色所在页，不强制回顶。
    s_v17_voice_page = -1;
    BookAudiobookOnVoicePickerOpened();
    // 每次点进音色页强制拉一次；先发起再重建，空表时直接显示加载中。
    RequestAudiobookVoices(true);
    RebuildSettingsSheet();
}

static void SheetAutoTurnToggle(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookReaderPrefsSetAutoTurn(!BookReaderPrefsAutoTurn());
    SyncReaderAutoTurnFromPrefs();
    RequestSettingsSheetPaint();
}

static void SheetTextAlign(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int align = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (align == BookReaderPrefsTextAlign()) {
        return;
    }
    BookReaderPrefsSetTextAlign(align);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    ScheduleLayoutApply(false);
}

static void SheetWritingMode(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (mode == BookReaderPrefsWritingMode()) {
        return;
    }
    BookReaderPrefsSetWritingMode(mode);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    ScheduleLayoutApply(false);
}

static void SheetPageTurn(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (mode == BookReaderPrefsPageTurn()) {
        return;
    }
    BookReaderPrefsSetPageTurn(mode);
    EpdSetReaderEffect(mode == kBookReaderPageTurnWipe     ? EpdEffect::Wipe
                       : mode == kBookReaderPageTurnRipple ? EpdEffect::Ripple
                                                           : EpdEffect::None);
    RequestSettingsSheetPaint();
}

static void SheetTextDirection(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int direction = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (direction == BookReaderPrefsTextDirection()) {
        return;
    }
    BookReaderPrefsSetTextDirection(direction);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    RequestRenderReaderPage();
}

static void SheetBackground(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (mode == 3) {
        OpenReadingWallpaper();
        return;
    }
    BookReaderPrefsSetBackground(BookReaderPrefsBackground() == mode ? 0 : mode);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    CancelReaderPageWork();
    RequestRenderReaderPage();
}

static void SheetInlineImagesToggle(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    BookReaderPrefsSetInlineImages(!BookReaderPrefsInlineImages());
    RequestSettingsSheetPaint();
    const auto& session = Book_State().reader.session;
    if (session && session->Info().format == BookFormat::kTxt) {
        return;
    }
    ScheduleLayoutApply(false);
}

static void SheetAntialias(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int enabled = !BookReaderPrefsAntialias();
    BookReaderPrefsSetAntialias(enabled);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    CancelReaderPageWork();
    RequestRenderReaderPage();
}

struct BookSettingsSheetSwitchRow {
    lv_obj_t* button = nullptr;
    lv_obj_t* knob = nullptr;
    lv_event_cb_t event = nullptr;
    int button_w = 0;
    int displayed = -1;
};

static std::vector<BookSettingsSheetSwitchRow> s_switch_rows;

static void PlaceSwitchCaption(lv_obj_t* caption, int button_w) {
    const int toggle_space = static_cast<int>(UiSx(8)) + static_cast<int>(UiSx(34)) + static_cast<int>(UiSx(8));
    const int text_w = std::max<int>(1, button_w - toggle_space);
    lv_label_set_long_mode(caption, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(caption, text_w);
    lv_obj_set_height(caption, LV_SIZE_CONTENT);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(caption, LV_ALIGN_LEFT_MID, 0, 0);
}

static bool SettingsSwitchOn(lv_event_cb_t event) {
    if (event == SheetInlineImagesToggle) {
        return BookReaderPrefsInlineImages() != 0;
    }
    if (event == SheetAntialias) {
        return BookReaderPrefsAntialias() != 0;
    }
    if (event == SheetShakeTurnToggle) {
        return BookReaderPrefsShakeTurn() != 0;
    }
    if (event == SheetAudiobookToggle) {
        return AudiobookPrefsEnabled();
    }
    return BookReaderPrefsAutoTurn() != 0;
}

static void RefreshSwitchRows() {
    for (auto& row : s_switch_rows) {
        const bool on = SettingsSwitchOn(row.event);
        auto* caption = lv_obj_get_child(row.button, 0);
        const char* text = on ? LangString_COMMON_ON : LangString_COMMON_OFF;
        if (row.displayed == static_cast<int>(on)) {
            continue;
        }
        row.displayed = on;
        lv_label_set_text(caption, text);
        PlaceSwitchCaption(caption, row.button_w);
        lv_obj_set_style_bg_color(row.button, UiColorBackground(), 0);
        lv_obj_set_style_text_color(caption, UiColorForeground(), 0);
        auto* track = lv_obj_get_parent(row.knob);
        lv_obj_set_style_bg_color(track, on ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_color(row.knob, on ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_set_style_border_color(track, UiColorForeground(), 0);
        lv_obj_align(row.knob, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -2 : 2, 0);
        lv_obj_move_foreground(track);
        if (on) {
            EpdRequestBlackEqualization();
        }
    }
}

static const char* SheetTurnSummary() {
    if (BookReaderPrefsAutoTurn()) {
        return LangString_BOOK_AUTO_TURN;
    }
    if (BookReaderPrefsShakeTurn()) {
        return LangString_BOOK_SHAKE_TURN;
    }
    if (BookReaderPrefsPageTurn() == kBookReaderPageTurnWipe) {
        return LangString_BOOK_TURN_PUSH;
    }
    return LangString_SETTINGS_SCREEN_PAGE_DIRECT;
}

static void V17DrawCard(lv_event_t* event);
static void V17DrawCheck(lv_event_t* event);
static void V17Spacer(lv_obj_t* parent, int width, int height);

static void RefreshFooterCustom() {
    auto& widgets = s_custom_footer_widgets;
    if (!widgets.owner) {
        return;
    }
    const char* sample[] = {LangString_BOOK_FOOTER_TITLE, "36.5%", "128 / 350", "12:30", "82%"};
    const auto* font = UiFont(UiFontRole::Caption);
    UpdateBookInformationView(widgets.preview, s_custom_footer_draft, sample, font, 0, UiSx(8));
}

static void FooterCustomSelect(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const int item = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    s_custom_footer_selected = s_custom_footer_selected == item ? -1 : item;
    EpdRequestBlackEqualization();
    RebuildSettingsSheet();
}

static void FooterCustomPlace(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    if (s_custom_footer_selected < 0) {
        return;
    }
    const int position = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const int next = BookInformationPosition(s_custom_footer_draft, s_custom_footer_selected) == position ? 0 : position;
    s_custom_footer_draft = BookInformationPlace(s_custom_footer_draft, s_custom_footer_selected, next);
    EpdRequestBlackEqualization();
    RebuildSettingsSheet();
}

static void FooterCustomApply(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const auto area = ReadContentArea();
    const bool applied = BookReaderPrefsSetFooterPositions(s_custom_footer_draft);
    if (applied) {
        ApplyInformationGeometry(area);
    }
    ScreenShowToast(applied ? LangString_BOOK_APPLY_SUCCEEDED : LangString_BOOK_APPLY_FAILED);
}

static void BuildFooterCustom(lv_obj_t* body, int width) {
    s_custom_footer_widgets = {};
    auto& widgets = s_custom_footer_widgets;
    widgets.owner = body;
    lv_obj_add_event_cb(body, [](lv_event_t* event) {
        if (s_custom_footer_widgets.owner == lv_event_get_target_obj(event)) {
            s_custom_footer_widgets = {};
        }
    }, LV_EVENT_DELETE, nullptr);
    const auto* preview_font = UiFont(UiFontRole::Caption);
    const int line_h = preview_font->line_height;
    const int preview_h = std::max<int>(132, line_h * 3 + 30);
    const int inset = 24;
    auto* preview = SheetBox(body, width, preview_h);
    lv_obj_add_event_cb(preview, V17DrawCard, LV_EVENT_DRAW_MAIN, nullptr);
    for (int row = 0; row < 2; ++row) {
        widgets.preview.rows[row] = SheetBox(preview, width - 2 * inset, line_h);
        lv_obj_set_pos(widgets.preview.rows[row], inset, row == 0 ? 10 : preview_h - line_h - 10);
    }
    CreateBookInformationLabels(widgets.preview);
    for (int i = 0; i < kBookInformationCount; ++i) {
        auto* label = widgets.preview.labels[i];
        lv_obj_add_flag(label, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(label);
        lv_obj_add_event_cb(label, FooterCustomSelect, LV_EVENT_CLICKED, reinterpret_cast<void*>(i));
    }
    auto* sample_body = SheetLabel(preview, LangString_BOOK_PREVIEW_BODY, preview_font);
    lv_obj_set_size(sample_body, width - 2 * inset, line_h);
    lv_label_set_long_mode(sample_body, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(sample_body, inset, 10 + line_h + 4);

    V17Spacer(body, width, 24);
    const int left_w = (width - 24) / 2;
    const int right_x = left_w + 24;
    const int right_w = width - right_x;
    auto* heads = SheetBox(body, width, kV17HeadH + kV17HeadGap);
    auto* info_title = SheetLabel(heads, LangString_BOOK_INFO_SELECT, UiFont(UiFontRole::TitleEmphasis));
    auto* pos_title = SheetLabel(heads, LangString_BOOK_POSITION_SELECT, UiFont(UiFontRole::TitleEmphasis));
    lv_obj_align(info_title, LV_ALIGN_LEFT_MID, 20, 0);
    lv_obj_align(pos_title, LV_ALIGN_LEFT_MID, right_x + 20, 0);

    const int item_row_h = 56;
    auto* lists = SheetBox(body, width, 6 * item_row_h);
    auto* left_card = SheetBox(lists, left_w, kBookInformationCount * item_row_h);
    lv_obj_add_event_cb(left_card, V17DrawCard, LV_EVENT_DRAW_MAIN, nullptr);
    auto* right_card = SheetBox(lists, right_w, 6 * item_row_h);
    lv_obj_set_pos(right_card, right_x, 0);
    lv_obj_add_event_cb(right_card, V17DrawCard, LV_EVENT_DRAW_MAIN, nullptr);
    const char* items[] = {LangString_BOOK_FOOTER_TITLE, LangString_BOOK_INFO_PERCENT, LangString_BOOK_INFO_PAGES,
                           LangString_COMMON_TIME, LangString_BOOK_FOOTER_BATTERY};
    const char* positions[] = {LangString_BOOK_POSITION_TOP_LEFT, LangString_BOOK_POSITION_TOP_CENTER,
                               LangString_BOOK_POSITION_TOP_RIGHT, LangString_BOOK_POSITION_BOTTOM_LEFT,
                               LangString_BOOK_POSITION_BOTTOM_CENTER, LangString_BOOK_POSITION_BOTTOM_RIGHT};
    auto add_row = [&](lv_obj_t* card, int card_w, int index, int count, const char* text, bool selected,
                       lv_event_cb_t cb, int value) {
        auto* r = SheetBox(card, card_w, item_row_h);
        lv_obj_set_pos(r, 0, index * item_row_h);
        auto* lab = SheetLabel(r, text, selected ? UiFont(UiFontRole::CaptionEmphasis) : UiFont(UiFontRole::Caption));
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, kV17CardInset, 0);
        if (selected) {
            auto* ck = SheetBox(r, kV17CheckSize, kV17CheckSize);
            lv_obj_set_pos(ck, card_w - kV17CardRightInset - kV17CheckSize, (item_row_h - kV17CheckSize) / 2);
            lv_obj_add_event_cb(ck, V17DrawCheck, LV_EVENT_DRAW_MAIN, nullptr);
        }
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(r);
        lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(value)));
        if (index + 1 < count) {
            auto* line = SheetBox(card, card_w - kV17CardInset - kV17CardRightInset, 1);
            lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
            lv_obj_set_pos(line, kV17CardInset, (index + 1) * item_row_h - 1);
        }
    };
    for (int i = 0; i < kBookInformationCount; ++i) {
        add_row(left_card, left_w, i, kBookInformationCount, items[i], s_custom_footer_selected == i, FooterCustomSelect, i);
    }
    for (int i = 0; i < 6; ++i) {
        const bool selected = s_custom_footer_selected >= 0 &&
                              BookInformationPosition(s_custom_footer_draft, s_custom_footer_selected) == i + 1;
        add_row(right_card, right_w, i, 6, positions[i], selected, FooterCustomPlace, i + 1);
    }
    V17Spacer(body, width, 28);
    auto* apply = SheetButton(body, LangString_BOOK_APPLY_SETTINGS, width, 60, FooterCustomApply, 0, true, 16);
    lv_obj_set_style_text_font(lv_obj_get_child(apply, 0), UiFont(UiFontRole::Emphasis), 0);
    RefreshFooterCustom();
}

// 首页右侧常显滚动条：4px 圆头 thumb，长度与位置随滚动进度（不随 3s 自动隐藏）
static void DrawSettingsHomeScrollbar(lv_event_t* event) {
    auto* list = static_cast<lv_obj_t*>(lv_event_get_target(event));
    if (!list) {
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(list, &area);
    const int track = lv_area_get_height(&area);
    if (track <= 0) {
        return;
    }
    const int max_scroll = lv_obj_get_scroll_y(list) + lv_obj_get_scroll_bottom(list);
    if (max_scroll <= 0) {
        return;
    }
    const int content_h = track + max_scroll;
    const int length = std::min<int>(track, std::max<int>(UiSy(12), (track * track) / content_h));
    const int scroll = std::clamp<int>(lv_obj_get_scroll_y(list), 0, max_scroll);
    const int top = area.y1 + ((track - length) * scroll + max_scroll / 2) / max_scroll;
    lv_area_t bar;
    bar.x1 = area.x1 + lv_area_get_width(&area) - kHomeBarRightInset;
    bar.x2 = bar.x1 + kHomeBarW - 1;
    bar.y1 = top;
    bar.y2 = top + length - 1;
    lv_draw_rect_dsc_t draw;
    lv_draw_rect_dsc_init(&draw);
    draw.bg_color = UiColorForeground();
    draw.bg_opa = LV_OPA_COVER;
    draw.radius = kHomeBarW / 2;
    lv_draw_rect(lv_event_get_layer(event), &draw, &bar);
}

// ---------------------------------------------------------------------------
// v17 分组卡片通用绘制与行控件（1-bit：白底 + 2px 黑框圆角卡）
// ---------------------------------------------------------------------------
static void V17DrawCard(lv_event_t* event) {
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
    draw.radius = kV17CardR;
    lv_draw_rect(lv_event_get_layer(event), &draw, &area);
}

static void V17DrawCheck(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UiColorForeground();
    line.width = 3;
    line.round_start = 1;
    line.round_end = 1;
    line.p1.x = a.x1 + 4;
    line.p1.y = a.y1 + 13;
    line.p2.x = a.x1 + 10;
    line.p2.y = a.y1 + 19;
    lv_draw_line(lv_event_get_layer(event), &line);
    line.p1 = line.p2;
    line.p2.x = a.x1 + 21;
    line.p2.y = a.y1 + 6;
    lv_draw_line(lv_event_get_layer(event), &line);
}

static void V17DrawChevron(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UiColorForeground();
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    line.p1.x = a.x1 + 2;
    line.p1.y = a.y1 + 2;
    line.p2.x = a.x1 + 9;
    line.p2.y = a.y1 + 11;
    lv_draw_line(lv_event_get_layer(event), &line);
    line.p1 = line.p2;
    line.p2.x = a.x1 + 2;
    line.p2.y = a.y1 + 20;
    lv_draw_line(lv_event_get_layer(event), &line);
}

static void V17NumericEvent(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const int encoded = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const size_t index = static_cast<size_t>(std::abs(encoded) - 1);
    if (index >= s_numeric_rows.size()) {
        return;
    }
    auto& row = s_numeric_rows[index];
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        row.original = row.value;
        row.active = true;
        EpdRequestBlackEqualization();
    }
    if (row.active && (code == LV_EVENT_PRESSED || code == LV_EVENT_LONG_PRESSED_REPEAT)) {
        row.value = std::clamp(row.value + (encoded > 0 ? row.step : -row.step), row.minimum, row.maximum);
        UpdateNumericValue(row);
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        CommitNumeric(row);
        UpdateNumericBounds(row);
        EpdRequestBlackEqualization();
        if (s_numeric_refresh_pending && !NumericAdjustmentActive()) {
            s_numeric_refresh_pending = false;
            RequestSettingsSheetPaint();
        }
    }
}

static lv_obj_t* V17Card(lv_obj_t* parent, int width, int height) {
    auto* card = SheetBox(parent, width, height);
    lv_obj_add_event_cb(card, V17DrawCard, LV_EVENT_DRAW_MAIN, nullptr);
    return card;
}

static void V17Spacer(lv_obj_t* parent, int width, int height) {
    SheetBox(parent, width, height);
}

static void V17Section(lv_obj_t* parent, int width, const char* text) {
    auto* heading = SheetBox(parent, width, kV17HeadH + kV17HeadGap);
    auto* label = SheetLabel(heading, text, UiFont(UiFontRole::TitleEmphasis));
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 20, 0);
}

static lv_obj_t* V17AddRow(lv_obj_t* card, int width, int index) {
    auto* row = SheetBox(card, width, kV17RowH);
    lv_obj_set_pos(row, 0, index * kV17RowH);
    return row;
}

static void V17BindRow(lv_obj_t* row, lv_event_cb_t cb, int value) {
    if (!cb) {
        return;
    }
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(value)));
}

static void V17RowLabel(lv_obj_t* row, const char* text, bool bold) {
    auto* label = SheetLabel(row, text, bold ? UiFont(UiFontRole::CaptionEmphasis) : UiFont(UiFontRole::Caption));
    lv_obj_align(label, LV_ALIGN_LEFT_MID, kV17CardInset, 0);
}

static lv_obj_t* V17CheckMark(lv_obj_t* row, int width, int row_h) {
    auto* box = SheetBox(row, kV17CheckSize, kV17CheckSize);
    lv_obj_set_pos(box, width - kV17CardRightInset - kV17CheckSize, (row_h - kV17CheckSize) / 2);
    lv_obj_add_event_cb(box, V17DrawCheck, LV_EVENT_DRAW_MAIN, nullptr);
    return box;
}

static lv_obj_t* V17Chevron(lv_obj_t* row, int width) {
    auto* box = SheetBox(row, kV17ChevronW, kV17ChevronH);
    lv_obj_set_pos(box, width - kV17CardRightInset - kV17ChevronW, (kV17RowH - kV17ChevronH) / 2);
    lv_obj_add_event_cb(box, V17DrawChevron, LV_EVENT_DRAW_MAIN, nullptr);
    return box;
}

static void V17AddSeparators(lv_obj_t* card, int width, int rows) {
    for (int i = 0; i + 1 < rows; ++i) {
        auto* line = SheetBox(card, width - kV17CardInset - kV17CardRightInset, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_pos(line, kV17CardInset, (i + 1) * kV17RowH - 1);
    }
}

static void V17CheckRow(lv_obj_t* card, int width, int index, const char* label, bool selected, lv_event_cb_t cb,
                        int value) {
    auto* row = V17AddRow(card, width, index);
    V17RowLabel(row, label, selected);
    if (selected) {
        V17CheckMark(row, width, kV17RowH);
    }
    V17BindRow(row, cb, value);
}

static void V17NavRow(lv_obj_t* card, int width, int index, const char* label, const char* value, lv_event_cb_t cb,
                      int cb_value) {
    auto* row = V17AddRow(card, width, index);
    V17RowLabel(row, label, false);
    if (value && *value) {
        const auto* val_font = UiFont(UiFontRole::Caption);
        auto* val = SheetLabel(row, value, val_font);
        lv_obj_set_size(val, 228, val_font->line_height);
        lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(val, LV_ALIGN_RIGHT_MID, -(kV17CardRightInset + 34), 0);
    }
    V17Chevron(row, width);
    V17BindRow(row, cb, cb_value);
}

static void V17SwitchRow(lv_obj_t* card, int width, int index, const char* label, bool on, lv_event_cb_t cb,
                         int cb_value) {
    auto* row = V17AddRow(card, width, index);
    V17RowLabel(row, label, false);
    auto* track = SheetBox(row, kV17SwitchW, kV17SwitchH);
    lv_obj_set_pos(track, width - kV17CardRightInset - kV17SwitchW, (kV17RowH - kV17SwitchH) / 2);
    lv_obj_set_style_radius(track, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(track, 2, 0);
    lv_obj_set_style_border_color(track, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(track, on ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    auto* knob = SheetBox(track, 26, 26);
    lv_obj_set_style_radius(knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(knob, on ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, 0);
    lv_obj_set_pos(knob, on ? 24 : 2, 2);
    V17BindRow(row, cb, cb_value);
}

static void V17StepperRow(lv_obj_t* card, int width, int index, const char* label, int option, int value, int minimum,
                          int maximum, int step, const char* unit_text) {
    auto* row = V17AddRow(card, width, index);
    if (label && *label) {
        V17RowLabel(row, label, false);
    }
    const int capsule_x = width - kV17CardRightInset - kV17StepperW;
    const int capsule_y = (kV17RowH - kV17StepperH) / 2;
    const int value_w = 150;
    auto* value_box = SheetBox(row, value_w, kV17RowH);
    lv_obj_set_pos(value_box, capsule_x - 12 - value_w, 0);
    const char* unit = unit_text ? unit_text : "";
    auto* num = SheetLabel(value_box, "", UiFont(UiFontRole::Caption));
    auto* unit_label = SheetLabel(value_box, unit, UiFont(UiFontRole::Caption));
    const int row_index = static_cast<int>(s_numeric_rows.size());
    s_numeric_rows.push_back({option, value, value, minimum, maximum, step, num, false, unit_label, nullptr, nullptr, true,
                              true});

    auto* capsule = SheetBox(row, kV17StepperW, kV17StepperH);
    lv_obj_set_pos(capsule, capsule_x, capsule_y);
    lv_obj_set_style_radius(capsule, 10, 0);
    lv_obj_set_style_border_width(capsule, 2, 0);
    lv_obj_set_style_border_color(capsule, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(capsule, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(capsule, LV_OPA_COVER, 0);
    auto* mid = SheetBox(capsule, 2, kV17StepperH - 4);
    lv_obj_set_style_bg_color(mid, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(mid, LV_OPA_COVER, 0);
    lv_obj_set_pos(mid, 55, 0);
    static const lv_point_precise_t kMinusPoints[] = {{20, 20}, {34, 20}};
    static const lv_point_precise_t kPlusHPoints[] = {{78, 20}, {92, 20}};
    static const lv_point_precise_t kPlusVPoints[] = {{85, 13}, {85, 27}};
    auto add_symbol = [&](const lv_point_precise_t* pts, uint32_t count) {
        auto* l = lv_line_create(capsule);
        lv_line_set_points(l, pts, count);
        lv_obj_set_style_line_width(l, 3, 0);
        lv_obj_set_style_line_color(l, UiColorForeground(), 0);
        lv_obj_set_style_line_rounded(l, true, 0);
        lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    };
    add_symbol(kMinusPoints, 2);
    add_symbol(kPlusHPoints, 2);
    add_symbol(kPlusVPoints, 2);

    const int hit_w = kV17StepperW / 2;
    lv_obj_t* hits[2] = {SheetBox(row, hit_w, kV17StepperH), SheetBox(row, hit_w, kV17StepperH)};
    const int bindings[2] = {-row_index - 1, row_index + 1};
    for (int i = 0; i < 2; ++i) {
        auto* btn = hits[i];
        lv_obj_set_pos(btn, capsule_x + i * hit_w, capsule_y);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, V17NumericEvent, LV_EVENT_ALL,
                            reinterpret_cast<void*>(static_cast<intptr_t>(bindings[i])));
    }
    s_numeric_rows[row_index].decrease = hits[0];
    s_numeric_rows[row_index].increase = hits[1];
    UpdateNumericValue(s_numeric_rows[row_index]);
    UpdateNumericBounds(s_numeric_rows[row_index]);
}

static void V17SegRow(lv_obj_t* card, int width, int index, const char* label, const char* const* options,
                      const int* values, int count, int selected, lv_event_cb_t cb) {
    auto* row = V17AddRow(card, width, index);
    if (label && *label) {
        V17RowLabel(row, label, false);
    }
    const auto* font = UiFont(UiFontRole::Caption);
    int widths[6] = {};
    int sum = 0;
    for (int i = 0; i < count; ++i) {
        widths[i] = std::max<int>(52, static_cast<int>(ScreenMeasureTextWidth(font, options[i])) + 28);
        sum += widths[i];
    }
    const int inset = 5;
    const int total = sum + 2 * inset;
    const int x = width - kV17CardRightInset - total;
    const int y = (kV17RowH - 40) / 2;
    auto* seg = SheetBox(row, total, 40);
    lv_obj_set_pos(seg, x, y);
    lv_obj_set_style_radius(seg, 10, 0);
    lv_obj_set_style_border_width(seg, 2, 0);
    lv_obj_set_style_border_color(seg, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(seg, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
    // 子对象坐标相对父内容区（已扣 2px 边框），外缘留白 5px 对应局部 3px
    const int inner_inset = inset - 2;
    const int inner_y = 3;
    int cx = inner_inset;
    for (int i = 0; i < count; ++i) {
        const bool on = i == selected;
        auto* item = SheetBox(seg, widths[i], 30);
        lv_obj_set_pos(item, cx, inner_y);
        if (on) {
            lv_obj_set_style_radius(item, 7, 0);
            lv_obj_set_style_bg_color(item, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
        }
        auto* text = SheetLabel(item, options[i], on ? UiFont(UiFontRole::CaptionEmphasis) : font);
        lv_obj_set_style_text_color(text, on ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_center(text);
        if (cb) {
            lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
            HapticAttachClick(item);
            lv_obj_add_event_cb(item, cb, LV_EVENT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(values[i])));
        }
        cx += widths[i];
    }
}

// ---------------------------------------------------------------------------
// v17 标签页通用控件：勾选圆、整页手势/页边竖条、空态卡、多选动作栏
// ---------------------------------------------------------------------------
static lv_obj_t* V17CheckCircle(lv_obj_t* parent, int x, int y, bool on) {
    auto* box = SheetBox(parent, 28, 28);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(box, on ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_border_width(box, on ? 0 : 2, 0);
    auto* check = lv_line_create(box);
    static const lv_point_precise_t kPoints[] = {{0, 5}, {4, 9}, {11, 0}};
    lv_line_set_points(check, kPoints, 3);
    lv_obj_set_style_line_width(check, 2, 0);
    lv_obj_set_style_line_color(check, UiColorBackground(), 0);
    lv_obj_center(check);
    lv_obj_clear_flag(check, LV_OBJ_FLAG_CLICKABLE);
    if (!on) {
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
    }
    return box;
}

static bool V17PageTurn(void* context, int direction) {
    auto* ctx = static_cast<V17PageCtx*>(context);
    if (!ctx || !ctx->page || ctx->pages <= 1) {
        return false;
    }
    const int next = std::clamp(*ctx->page + direction, 0, ctx->pages - 1);
    if (next == *ctx->page) {
        return false;
    }
    *ctx->page = next;
    if (ctx->changed) {
        ctx->changed(next);
    }
    RequestSettingsSheetPaint();
    return true;
}

static void V17PageGestureEvent(lv_event_t* event) {
    ScreenHandlePagedGesture(event, V17PageTurn, lv_event_get_user_data(event));
}

// 右侧页边 4px 圆头竖条页码（整页切换，不随 3s 滚动条隐藏）
static void DrawV17PageBar(lv_event_t* event) {
    auto* ctx = static_cast<V17PageCtx*>(lv_event_get_user_data(event));
    if (!ctx || ctx->pages <= 1 || !ctx->card || !lv_obj_is_valid(ctx->card)) {
        return;
    }
    lv_area_t card_area, area;
    lv_obj_get_coords(ctx->card, &card_area);
    lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(event)), &area);
    const int inset = 6;
    const int track = lv_area_get_height(&card_area) - 2 * inset;
    if (track <= 0) {
        return;
    }
    const int page = std::clamp(*ctx->page, 0, ctx->pages - 1);
    const int length = std::min<int>(track, std::max<int>(18, track / ctx->pages));
    lv_area_t bar;
    bar.y1 = card_area.y1 + inset + (track - length) * page / (ctx->pages - 1);
    bar.y2 = bar.y1 + length - 1;
    bar.x2 = area.x2 - 10;
    bar.x1 = bar.x2 - 3;
    lv_draw_rect_dsc_t draw;
    lv_draw_rect_dsc_init(&draw);
    draw.bg_color = UiColorForeground();
    draw.bg_opa = LV_OPA_COVER;
    draw.radius = 2;
    lv_draw_rect(lv_event_get_layer(event), &draw, &bar);
}

static void V17AttachPages(lv_obj_t* body, lv_obj_t* card, V17PageCtx& ctx, int* page, int pages,
                           void (*changed)(int) = nullptr) {
    ctx = {page, std::max(1, pages), card, changed};
    if (ctx.pages > 1) {
        ScreenConfigurePagedViewport(card, true);
        lv_obj_add_event_cb(card, V17PageGestureEvent, LV_EVENT_GESTURE, &ctx);
    }
    lv_obj_add_event_cb(body, DrawV17PageBar, LV_EVENT_DRAW_POST_END, &ctx);
}

static void V17MessageCard(lv_obj_t* body, int x, int y, int w, const char* message, int h) {
    auto* card = V17Card(body, w, h);
    lv_obj_set_pos(card, x, y);
    auto* label = SheetLabel(card, message && *message ? message : "", UiFont(UiFontRole::Caption));
    lv_obj_set_width(label, std::max<int>(1, w - 48));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);
}

static lv_obj_t* V17HeaderTextButton(lv_obj_t* header, const char* text, lv_event_cb_t cb, intptr_t value,
                                     int right_inset = 18) {
    const auto* font = UiFont(UiFontRole::Caption);
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    auto* btn = SheetBox(header, std::max<int>(40, static_cast<int>(size.x) + 8), 48);
    lv_obj_set_ext_click_area(btn, 10);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -right_inset, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(value));
    auto* label = SheetLabel(btn, text, font);
    lv_obj_center(label);
    return btn;
}

// v17 多选动作栏：纯文字 取消 · 全选 · 删除（64×2 下划线 + 9px 分隔圆点）
static void BuildV17MultiBar(lv_obj_t* nav, int nav_h, const lv_event_cb_t cbs[3], const intptr_t values[3],
                             bool remove_enabled) {
    const char* actions[] = {LangString_COMMON_CANCEL, LangString_COMMON_SELECT_ALL, LangString_COMMON_REMOVE};
    const int slot_step = 121;
    for (int i = 0; i < 3; ++i) {
        auto* slot = SheetBox(nav, 104, nav_h);
        lv_obj_align(slot, LV_ALIGN_TOP_MID, (i - 1) * slot_step, 0);
        lv_obj_add_flag(slot, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(slot);
        lv_obj_add_event_cb(slot, cbs[i], LV_EVENT_CLICKED, reinterpret_cast<void*>(values[i]));
        auto* label = SheetLabel(slot, actions[i], UiFont(UiFontRole::Caption));
        lv_obj_center(label);
        auto* rule = SheetBox(slot, 64, 2);
        lv_obj_set_style_bg_color(rule, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
        lv_obj_align(rule, LV_ALIGN_BOTTOM_MID, 0, -std::max<int>(6, nav_h * 37 / 116));
        if (i == 2) {
            SetSheetBtnEnabled(slot, remove_enabled);
        }
    }
    for (int i = 1; i < 3; ++i) {
        auto* dot = SheetBox(nav, 9, 9);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_CENTER, (i == 1 ? -60 : 60), 0);
    }
}

static bool HomeScrollPage(void* context, int direction) {
    return ScreenScrollViewportPage(static_cast<lv_obj_t*>(context), direction);
}

static void HomeScrollGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, HomeScrollPage, lv_event_get_current_target_obj(event));
}

// 阅读设置首页 v17：3 组分组卡片 + 分页视口 + 右侧自绘滚动条
static void BuildV17Home(lv_obj_t* body) {
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_update_layout(body);
    const int body_w = lv_obj_get_width(body);
    const int sheet_h = LV_VER_RES - kFontSheetTop;
    const int body_h = sheet_h - 4 - kFontHeaderH - ReadingSheetNavReserve();
    const int list_h = std::max<int>(1, body_h - kV17PadY);
    auto* list = SheetBox(body, body_w, list_h);
    lv_obj_set_pos(list, 0, 0);
    // 与系统设置/字体/目录一致：上下滑动整页切换，不做像素级拖动（电子纸拖动不流畅）
    ScreenConfigurePagedViewport(list, true);
    lv_obj_add_event_cb(list, HomeScrollGesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(list, DrawSettingsHomeScrollbar, LV_EVENT_DRAW_POST_END, nullptr);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(list, kV17PadX, 0);
    lv_obj_set_style_pad_right(list, kV17PadX, 0);
    lv_obj_set_style_pad_top(list, 0, 0);
    lv_obj_set_style_pad_bottom(list, kV17PadY, 0);
    lv_obj_set_style_pad_row(list, 0, 0);
    const int w = body_w - 2 * kV17PadX;

    const char* orientation =
        BookReaderPrefsOrient() == kBookReaderOrientAuto        ? LangString_BOOK_ORIENT_AUTO
        : BookReaderPrefsOrient() == kBookReaderOrientLandLeft  ? LangString_BOOK_ORIENT_LAND_LEFT
        : BookReaderPrefsOrient() == kBookReaderOrientLandRight ? LangString_BOOK_ORIENT_LAND_RIGHT
                                                                : LangString_BOOK_ORIENT_PORTRAIT;
    const int bg = BookReaderPrefsBackground();
    const char* bg_text = bg == 0   ? LangString_COMMON_OFF
                          : bg == 1 ? LangString_BOOK_BACKGROUND_GRID
                          : bg == 2 ? LangString_BOOK_BACKGROUND_DOTS
                                    : LangString_BOOK_CUSTOM;
    const char* aa_text =
        BookReaderPrefsAntialias()
            ? (TextValue(BookTextOption::AaStrength) == 0   ? LangString_BOOK_AA_LOW
               : TextValue(BookTextOption::AaStrength) == 1 ? LangString_BOOK_AA_MEDIUM
                                                            : LangString_BOOK_AA_HIGH)
            : LangString_COMMON_OFF;
    const char* underline_text = BookReaderPrefsUnderlineMode() == 0   ? LangString_BOOK_TAP_ZONE_NONE
                                 : BookReaderPrefsUnderlineMode() == 1 ? LangString_BOOK_UNDERLINE_SOLID
                                                                       : LangString_BOOK_UNDERLINE_DASHED;

    V17Section(list, w, LangString_BOOK_GROUP_LAYOUT);
    auto* c1 = V17Card(list, w, 4 * kV17RowH);
    V17NavRow(c1, w, 0, LangString_BOOK_ORIENT_TITLE, orientation, SettingsNavigate, kSettingsRotation);
    V17NavRow(c1, w, 1, LangString_BOOK_WRITING_TITLE,
              BookReaderPrefsWritingMode() ? LangString_BOOK_WRITING_VERTICAL : LangString_BOOK_WRITING_HORIZONTAL,
              SettingsNavigate, kSettingsWriting);
    V17NavRow(c1, w, 2, LangString_BOOK_SPACING_TITLE, LangString_BOOK_CUSTOM, SettingsNavigate, kSettingsSpacing);
    V17NavRow(c1, w, 3, LangString_BOOK_UNDERLINE, underline_text, SettingsNavigate, kSettingsUnderline);
    V17AddSeparators(c1, w, 4);
    V17Spacer(list, w, kV17GroupGap);

    V17Section(list, w, LangString_BOOK_GROUP_DISPLAY);
    auto* c2 = V17Card(list, w, 2 * kV17RowH);
    V17NavRow(c2, w, 0, LangString_BOOK_ANTIALIAS, aa_text, SettingsNavigate, kSettingsAntialias);
    V17NavRow(c2, w, 1, LangString_BOOK_BACKGROUND_TITLE, bg_text, SettingsNavigate, kSettingsBackground);
    V17AddSeparators(c2, w, 2);
    V17Spacer(list, w, kV17GroupGap);

    V17Section(list, w, LangString_BOOK_GROUP_INTERACTION);
    auto* c3 = V17Card(list, w, 3 * kV17RowH);
    V17NavRow(c3, w, 0, LangString_BOOK_CHAPTER_PROGRESS,
              BookReaderPrefsFooterLayout() == kBookReaderFooterCustom ? LangString_BOOK_CUSTOM_LAYOUT
              : BookReaderPrefsFooterLayout() == kBookReaderFooterSplit ? LangString_BOOK_FOOTER_SPLIT
                                                                        : LangString_BOOK_FOOTER_BOTTOM,
              SettingsNavigate, kSettingsFooter);
    V17NavRow(c3, w, 1, LangString_BOOK_TAP_ZONES_TITLE,
              BookTapZonesIsDefault() ? LangString_BOOK_DEFAULT : LangString_BOOK_CUSTOM, SettingsNavigate,
              kSettingsTapZones);
    V17NavRow(c3, w, 2, LangString_BOOK_TURN_TITLE, SheetTurnSummary(), SettingsNavigate, kSettingsTurning);
    V17AddSeparators(c3, w, 3);
}

static void BuildSheetSettings(lv_obj_t* body) {
    auto& settings = Book_State().settings;
    const int page = settings.reader_settings_page;
    lv_obj_update_layout(body);
    const int width = lv_obj_get_content_width(body);
    if (page == kSettingsFooterCustom) {
        ConfigureSheetScroll(body);
        BuildFooterCustom(body, width);
        return;
    }
    if (page == kSettingsTapZones) {
        BuildTapZoneSettings(body, TapZonePickOpen() ? kV17TapPickH : kV17TapGridH);
        return;
    }
    if (page == kSettingsRotation) {
        // 阅读方向保持旧版 4 卡片预览页（v12c 原型未量化）
        lv_obj_set_style_pad_row(body, UiSy(8), 0);
        ConfigureSheetScroll(body);
        const char* orientation_labels[] = {LangString_BOOK_ORIENT_PORTRAIT, LangString_BOOK_ORIENT_LAND_LEFT,
                                            LangString_BOOK_ORIENT_LAND_RIGHT, LangString_BOOK_ORIENT_AUTO};
        const int orientation_values[] = {kBookReaderOrientPortrait, kBookReaderOrientLandLeft,
                                          kBookReaderOrientLandRight, kBookReaderOrientAuto};
        const int selected = BookReaderPrefsOrient();
        const int gap = UiSx(8), w = (width - 3 * gap) / 4;
        auto* row = SheetBox(body, width, SettingsPreviewButtonHeight() + UiSy(20));
        for (int i = 0; i < 4; ++i) {
            auto* button = SheetButton(row, orientation_labels[i], w, SettingsPreviewButtonHeight(), OnSheetOrientMode,
                                       orientation_values[i], selected == orientation_values[i], UiSx(7));
            lv_obj_set_pos(button, i * (w + gap), UiSy(10));
            s_sheet_bindings.push_back({button, OnSheetOrientMode, orientation_values[i], false});
        }
        return;
    }
    ConfigureSheetScroll(body);
    if (page == kSettingsHome) {
        BuildV17Home(body);
        return;
    }
    if (page == kSettingsFooter) {
        const char* fields[] = {LangString_BOOK_FOOTER_TITLE, LangString_BOOK_INFO_PERCENT, LangString_BOOK_INFO_PAGES,
                                LangString_COMMON_TIME, LangString_BOOK_FOOTER_BATTERY};
        const int bits[] = {kBookReaderFooterTitle, kBookReaderFooterPercent, kBookReaderFooterPages,
                            kBookReaderFooterTime, kBookReaderFooterBattery};
        const uint32_t mask = BookReaderPrefsFooterMask();
        V17Section(body, width, LangString_BOOK_CHAPTER_PROGRESS);
        auto* card = V17Card(body, width, 5 * kV17RowH);
        for (int i = 0; i < 5; ++i) {
            V17SwitchRow(card, width, i, fields[i], (mask & bits[i]) != 0, OnSheetFooterBitToggle, bits[i]);
        }
        V17AddSeparators(card, width, 5);
        V17Spacer(body, width, kV17GroupGap);
        V17Section(body, width, LangString_BOOK_FOOTER_LAYOUT);
        auto* layouts = V17Card(body, width, 3 * kV17RowH);
        const int layout = BookReaderPrefsFooterLayout();
        V17CheckRow(layouts, width, 0, LangString_BOOK_FOOTER_BOTTOM, layout == kBookReaderFooterBottom,
                    OnSheetFooterLayout, kBookReaderFooterBottom);
        V17CheckRow(layouts, width, 1, LangString_BOOK_FOOTER_SPLIT, layout == kBookReaderFooterSplit,
                    OnSheetFooterLayout, kBookReaderFooterSplit);
        V17NavRow(layouts, width, 2, LangString_BOOK_CUSTOM_LAYOUT, nullptr, OnSheetFooterLayout,
                  kBookReaderFooterCustom);
        V17AddSeparators(layouts, width, 3);
    } else if (page == kSettingsWriting) {
        const char* align_labels[] = {LangString_BOOK_TEXT_ALIGN_LEFT, LangString_BOOK_TEXT_ALIGN_JUSTIFY};
        const int align_values[] = {kBookReaderTextAlignLeft, kBookReaderTextAlignJustify};
        V17Section(body, width, LangString_BOOK_TEXT_ALIGN);
        auto* align_card = V17Card(body, width, 2 * kV17RowH);
        V17CheckRow(align_card, width, 0, align_labels[0], BookReaderPrefsTextAlign() == align_values[0], SheetTextAlign,
                    align_values[0]);
        V17CheckRow(align_card, width, 1, align_labels[1], BookReaderPrefsTextAlign() == align_values[1], SheetTextAlign,
                    align_values[1]);
        V17AddSeparators(align_card, width, 2);

        V17Spacer(body, width, kV17GroupGap);
        V17Section(body, width, LangString_BOOK_WRITING_TITLE);
        auto* mode_card = V17Card(body, width, 2 * kV17RowH);
        V17CheckRow(mode_card, width, 0, LangString_BOOK_WRITING_HORIZONTAL, BookReaderPrefsWritingMode() == 0,
                    SheetWritingMode, 0);
        V17CheckRow(mode_card, width, 1, LangString_BOOK_WRITING_VERTICAL, BookReaderPrefsWritingMode() != 0,
                    SheetWritingMode, 1);
        V17AddSeparators(mode_card, width, 2);

        if (BookReaderPrefsWritingMode()) {
            V17Spacer(body, width, kV17GroupGap);
            V17Section(body, width, LangString_BOOK_TEXT_DIRECTION);
            auto* dir_card = V17Card(body, width, 2 * kV17RowH);
            V17CheckRow(dir_card, width, 0, LangString_BOOK_TEXT_LEFT_TO_RIGHT,
                        BookReaderPrefsTextDirection() == 0, SheetTextDirection, 0);
            V17CheckRow(dir_card, width, 1, LangString_BOOK_TEXT_RIGHT_TO_LEFT,
                        BookReaderPrefsTextDirection() != 0, SheetTextDirection, 1);
            V17AddSeparators(dir_card, width, 2);
        }

        V17Spacer(body, width, kV17GroupGap);
        auto* inline_card = V17Card(body, width, kV17RowH);
        V17SwitchRow(inline_card, width, 0, LangString_BOOK_INLINE_IMAGES,
                     SettingsSwitchOn(SheetInlineImagesToggle), SheetInlineImagesToggle, 0);
    } else if (page == kSettingsAntialias) {
        auto* aa_card = V17Card(body, width, kV17RowH);
        V17SwitchRow(aa_card, width, 0, LangString_BOOK_ANTIALIAS, SettingsSwitchOn(SheetAntialias), SheetAntialias, 0);
        V17Spacer(body, width, kV17GroupGap);
        V17Section(body, width, LangString_BOOK_AA_STRENGTH);
        const char* strengths[] = {LangString_BOOK_AA_LOW, LangString_BOOK_AA_MEDIUM, LangString_BOOK_AA_HIGH};
        const int levels[] = {10, 11, 12};
        const int selected = 10 + TextValue(BookTextOption::AaStrength);
        auto* strength_card = V17Card(body, width, 3 * kV17RowH);
        for (int i = 0; i < 3; ++i) {
            V17CheckRow(strength_card, width, i, strengths[i], selected == levels[i], TextChoice, levels[i]);
        }
        V17AddSeparators(strength_card, width, 3);
    } else if (page == kSettingsSpacing) {
        auto* gap_card = V17Card(body, width, 3 * kV17RowH);
        V17StepperRow(gap_card, width, 0, LangString_BOOK_PARA_GAP_TITLE, static_cast<int>(BookTextOption::ParaGap),
                      TextValue(BookTextOption::ParaGap), BOARD_READER_PARA_GAP_MIN, BOARD_READER_PARA_GAP_MAX, 2, "px");
        V17StepperRow(gap_card, width, 1, LangString_BOOK_LETTER_GAP, static_cast<int>(BookTextOption::LetterGap),
                      TextValue(BookTextOption::LetterGap), -2, 12, 1, "px");
        V17StepperRow(gap_card, width, 2, LangString_BOOK_LINE_GAP, static_cast<int>(BookTextOption::LineGap),
                      TextValue(BookTextOption::LineGap), BOARD_READER_LINE_GAP_MIN, BOARD_READER_LINE_GAP_MAX, 1, "px");
        V17AddSeparators(gap_card, width, 3);

        V17Spacer(body, width, kV17GroupGap);
        const char* sides[] = {LangString_BOOK_MARGIN_TOP, LangString_BOOK_MARGIN_BOTTOM, LangString_BOOK_MARGIN_LEFT,
                               LangString_BOOK_MARGIN_RIGHT};
        const int margin_options[] = {
            static_cast<int>(BookTextOption::MarginTop), static_cast<int>(BookTextOption::MarginBottom),
            static_cast<int>(BookTextOption::MarginLeft), static_cast<int>(BookTextOption::MarginRight)};
        int margin_selected = 0;
        for (int i = 0; i < 4; ++i) {
            if (margin_options[i] == static_cast<int>(s_margin_option)) {
                margin_selected = i;
            }
        }
        const char* indent_labels[] = {LangString_BOOK_TAP_ZONE_NONE, LangString_BOOK_INDENT_ONE,
                                       LangString_BOOK_INDENT_TWO, LangString_BOOK_INDENT_THREE};
        const int indent_values[] = {0, 1, 2, 3};
        auto* margin_card = V17Card(body, width, 3 * kV17RowH);
        V17SegRow(margin_card, width, 0, LangString_BOOK_MARGIN, sides, margin_options, 4, margin_selected,
                  OnMarginSide);
        V17StepperRow(margin_card, width, 1, "", static_cast<int>(s_margin_option), TextValue(s_margin_option),
                      BOARD_READER_MARGIN_MIN, BOARD_READER_MARGIN_MAX, 2, "px");
        V17SegRow(margin_card, width, 2, LangString_BOOK_INDENT, indent_labels, indent_values, 4,
                  TextValue(BookTextOption::Indent), TextChoice);
        V17AddSeparators(margin_card, width, 3);
    } else if (page == kSettingsUnderline) {
        V17Section(body, width, LangString_BOOK_UNDERLINE);
        const char* labels[] = {LangString_BOOK_TAP_ZONE_NONE, LangString_BOOK_UNDERLINE_SOLID,
                                LangString_BOOK_UNDERLINE_DASHED};
        const int values[] = {0, 1, 2};
        auto* mode_card = V17Card(body, width, 3 * kV17RowH);
        for (int i = 0; i < 3; ++i) {
            V17CheckRow(mode_card, width, i, labels[i], BookReaderPrefsUnderlineMode() == values[i],
                        OnSheetUnderlineMode, values[i]);
        }
        V17AddSeparators(mode_card, width, 3);
        V17Spacer(body, width, kV17GroupGap);
        auto* pos_card = V17Card(body, width, kV17RowH);
        V17StepperRow(pos_card, width, 0, LangString_BOOK_UNDERLINE_POSITION,
                      static_cast<int>(BookTextOption::UnderlineOffset), TextValue(BookTextOption::UnderlineOffset), -12,
                      12, 2, "px");
    } else if (page == kSettingsTurning) {
        V17Section(body, width, LangString_BOOK_TURN_TITLE);
        const char* labels[] = {LangString_SETTINGS_SCREEN_PAGE_DIRECT, LangString_BOOK_TURN_PUSH};
        const int values[] = {kBookReaderPageTurnSlide, kBookReaderPageTurnWipe};
        const int turn_count = BOARD_SUPPORTS_PAGE_WIPE ? 2 : 1;
        auto* turn_card = V17Card(body, width, turn_count * kV17RowH);
        for (int i = 0; i < turn_count; ++i) {
            V17CheckRow(turn_card, width, i, labels[i], BookReaderPrefsPageTurn() == values[i], SheetPageTurn,
                        values[i]);
        }
        V17AddSeparators(turn_card, width, turn_count);

        V17Spacer(body, width, kV17GroupGap);
        auto* shake_card = V17Card(body, width, 2 * kV17RowH);
        V17SwitchRow(shake_card, width, 0, LangString_BOOK_SHAKE_TURN, SettingsSwitchOn(SheetShakeTurnToggle),
                     SheetShakeTurnToggle, 0);
        V17StepperRow(shake_card, width, 1, LangString_BOOK_SHAKE_LEVEL, kAdjustShake, BookReaderPrefsShakeLevel(), 1, 5,
                      1, "");
        V17AddSeparators(shake_card, width, 2);

        V17Spacer(body, width, kV17GroupGap);
        auto* auto_card = V17Card(body, width, 2 * kV17RowH);
        V17SwitchRow(auto_card, width, 0, LangString_BOOK_AUTO_TURN, SettingsSwitchOn(SheetAutoTurnToggle),
                     SheetAutoTurnToggle, 0);
        V17StepperRow(auto_card, width, 1, LangString_BOOK_TURN_INTERVAL, kAdjustAutoTurn,
                      BookReaderPrefsAutoTurnSeconds(), BOARD_READER_AUTO_TURN_MIN_SECONDS,
                      BOARD_READER_AUTO_TURN_MAX_SECONDS, 1, "s");
        V17AddSeparators(auto_card, width, 2);
    } else if (page == kSettingsBackground) {
        V17Section(body, width, LangString_BOOK_BACKGROUND_TITLE);
        const char* labels[] = {LangString_COMMON_OFF, LangString_BOOK_BACKGROUND_GRID, LangString_BOOK_BACKGROUND_DOTS};
        const int values[] = {0, 1, 2};
        const int bg = BookReaderPrefsBackground();
        auto* card = V17Card(body, width, 4 * kV17RowH);
        for (int i = 0; i < 3; ++i) {
            V17CheckRow(card, width, i, labels[i], bg == values[i], SheetBackground, values[i]);
        }
        V17NavRow(card, width, 3, LangString_BOOK_CUSTOM, nullptr, SheetBackground, 3);
        V17AddSeparators(card, width, 4);
    }
}

static int s_settings_body_height = 0;  // 当前设置页完成换行后的实际高度

// ---------------------------------------------------------------------------
// v17 标签页几何：sheet 高度随内容自适应（与原型 _sheet_top 同一语义，导航栏更矮）
// ---------------------------------------------------------------------------
static constexpr int kV17HeadBlock = kV17HeadH + kV17HeadGap;  // 小节标题 + 间距 = 42
static constexpr int kV17FontPageRows = 8;
static constexpr int kV17TocPageRows = 7;
static constexpr int kV17VoicePageRows = 6;
static constexpr int kV17BookmarkPageRows = 4;
static constexpr int kV17BookmarkRowH = 120;
static constexpr int kV17TocInfoH = 120;
static constexpr int kV17AudiobookContentH =
    3 * kV17HeadBlock + 2 * kV17GroupGap + (2 + 1 + 2) * kV17RowH;  // 510

static bool V17FontPlaceholder() {
    const auto& s = Book_State().settings;
    if (s.font_entries.empty() || s.font_scan_failed) {
        return true;
    }
    return s.font_scan_loading && esp_timer_get_time() - s.font_requested_us >= 180000;
}

static int V17FontEntryCount() {
    return static_cast<int>(Book_State().settings.font_entries.size());
}

static int s_font_stable_pages = 1;  // 最近一次扫描完成后的字体页数，避免翻页请求期间页数瞬间回落

// 字体页行槽位：多页时固定按满页 8 行占位，末页条目少也不会让卡片/sheet 高度塌缩（否则翻不回上一页）
static int V17FontRowSlots() {
    const auto& s = Book_State().settings;
    if (!s.font_scan_loading) {
        s_font_stable_pages = FontListPageCount();
    }
    if (s_font_stable_pages > 1) {
        return kV17FontPageRows;
    }
    return std::min(V17FontEntryCount(), kV17FontPageRows);
}

static int V17FontContentHeight() {
    const auto& s = Book_State().settings;
    if (V17FontPlaceholder()) {
        return kV17FontPageRows * kV17RowH;
    }
    return (std::max(1, V17FontRowSlots()) + (s.font_multi ? 0 : 1)) * kV17RowH;
}

static int V17TocCount() {
    auto& st = Book_State();
    return st.reader.session ? st.reader.session->TocCount() : 0;
}

static int V17TocContentHeight() {
    const int count = V17TocCount();
    if (count <= 0) {
        return kV17TocPageRows * kV17RowH;
    }
    return kV17TocInfoH + kV17GroupGap + std::min(count, kV17TocPageRows) * kV17RowH;
}

static int V17VoiceCount() {
    auto catalog = AudiobookVoiceGetCatalog();
    return catalog ? static_cast<int>(catalog->voices.size()) : 0;
}

static int V17VoiceContentHeight() {
    const int count = V17VoiceCount();
    if (count <= 0) {
        return kV17VoicePageRows * kV17RowH;
    }
    return kV17HeadBlock + std::min(count, kV17VoicePageRows) * kV17RowH;
}

static int V17BookmarkCount() {
    auto& st = Book_State();
    if (!st.reader.session) {
        return 0;
    }
    return static_cast<int>(st.reader.session->BookmarkStore().Entries().size());
}

static int V17BookmarkContentHeight() {
    const int count = V17BookmarkCount();
    if (count <= 0) {
        return 192;
    }
    return std::min(count, kV17BookmarkPageRows) * kV17BookmarkRowH;
}

static int V17SheetContentHeight() {
    auto& st = Book_State();
    const int tab = st.settings.reader_tab;
    if (tab == 1) {
        return V17FontContentHeight();
    }
    if (tab == 0) {
        return V17TocContentHeight();
    }
    if (tab == kTabAudiobook) {
        if (st.settings.audiobook_voice_picker) {
            return V17VoiceContentHeight();
        }
        if (st.settings.audiobook_custom_timer_picker) {
            return kV17HeadBlock + 2 * kV17RowH;
        }
        return kV17AudiobookContentH;
    }
    if (tab == kTabBookmark) {
        return V17BookmarkContentHeight();
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 字体页：v17 卡片（8 行字体 + 字号步进行）；控件态即时切换，预览重排延迟
// ---------------------------------------------------------------------------
struct BookSettingsSheetFontSize {
    lv_obj_t* value_box = nullptr;
    lv_obj_t* label = nullptr;
    lv_obj_t* unit = nullptr;
    lv_obj_t* dec = nullptr;
    lv_obj_t* inc = nullptr;
    lv_obj_t* capsule = nullptr;
    int value = 40;
    int original = 40;
    bool adjustable = true;
    bool active = false;
};
static BookSettingsSheetFontSize s_font_size;
static bool s_font_list_multi = false;
static lv_obj_t* s_font_header_title = nullptr;
static lv_obj_t* s_font_card = nullptr;
static int s_font_built_page = -1;
static int s_font_built_rows = 0;
static int s_font_built_slots = 0;
static std::string s_font_pending_file;  // 字体行即时选中文件（实际字体由防抖延迟重载）

void SheetPreviewFontSelection(const char* file) {
    s_font_pending_file = file ? file : "";
}

static const char* FontDisplayFile() {
    return s_font_pending_file.empty() ? BookReaderPrefsFontFile() : s_font_pending_file.c_str();
}

static bool FontIsVectorFile(const char* file) {
    return file && IsTtfFileName(file);
}

static int FontEntrySize(const char* file) {
    if (!file) {
        return 40;
    }
    for (const auto& entry : Book_State().settings.font_entries) {
        if (entry.file == file) {
            return entry.size_px > 0 ? entry.size_px : 40;
        }
    }
    return 40;
}

static int FontDisplaySize(bool vector) {
    if (!vector) {
        return FontEntrySize(FontDisplayFile());
    }
    return BookReaderPrefsFontSize() > 0 ? BookReaderPrefsFontSize() : 40;
}

static void LayoutFontSizeValue() {
    if (!s_font_size.value_box || !lv_obj_is_valid(s_font_size.value_box) || !s_font_size.label ||
        !lv_obj_is_valid(s_font_size.label) || !s_font_size.unit || !lv_obj_is_valid(s_font_size.unit)) {
        return;
    }
    const auto* font = UiFont(UiFontRole::Caption);
    lv_obj_set_style_text_font(s_font_size.label, font, 0);
    lv_obj_set_style_text_font(s_font_size.unit, font, 0);
    lv_obj_set_size(s_font_size.label, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_size(s_font_size.unit, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_update_layout(s_font_size.value_box);
    const int unit_w = lv_obj_get_width(s_font_size.unit);
    lv_obj_align(s_font_size.label, LV_ALIGN_RIGHT_MID, -(unit_w + 2), 0);
    lv_obj_align(s_font_size.unit, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void ApplyFontSizeDraft(int value) {
    const int next = std::clamp(value, kFontSizeMin, kFontSizeMax);
    if (next == s_font_size.value) {
        return;
    }
    s_font_size.value = next;
    if (s_font_size.label && lv_obj_is_valid(s_font_size.label)) {
        char text[16];
        std::snprintf(text, sizeof(text), "%d", next);
        lv_label_set_text(s_font_size.label, text);
        LayoutFontSizeValue();
    }
    // 按住/拖动中的读数立即入队反馈，不等抬手兜底窗
    RequestSettingsSheetPaintImmediate();
}

static void CommitFontSize() {
    if (!s_font_size.adjustable || s_font_size.value == s_font_size.original) {
        return;
    }
    const char* file = FontDisplayFile();
    if (FontIsVectorFile(file) && PrepareBookFont(file, s_font_size.value)) {
        // 预览重排慢一拍：松手停顿后再重载字体/重排，避免抢走调整时的局刷通道
        ScheduleLayoutApply(true, kFontPreviewDebounceMs);
    }
}

static void SyncFontSizeWidgets(int value, bool adjustable) {
    s_font_size.adjustable = adjustable;
    s_font_size.value = std::clamp(value, kFontSizeMin, kFontSizeMax);
    if (s_font_size.label && lv_obj_is_valid(s_font_size.label)) {
        char text[16];
        std::snprintf(text, sizeof(text), "%d", s_font_size.value);
        if (std::strcmp(lv_label_get_text(s_font_size.label), text) != 0) {
            lv_label_set_text(s_font_size.label, text);
        }
        LayoutFontSizeValue();
    }
    for (auto* button : {s_font_size.dec, s_font_size.inc}) {
        if (button && lv_obj_is_valid(button)) {
            SetSheetBtnEnabled(button, adjustable);
        }
    }
    if (s_font_size.capsule && lv_obj_is_valid(s_font_size.capsule)) {
        if (adjustable) {
            lv_obj_remove_state(s_font_size.capsule, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_font_size.capsule, LV_STATE_DISABLED);
        }
        lv_obj_invalidate(s_font_size.capsule);
    }
}

static void FontStepEvent(lv_event_t* event) {
    const auto code = lv_event_get_code(event);
    if (!s_font_size.adjustable) {
        return;
    }
    const int delta = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (code == LV_EVENT_PRESSED) {
        lv_event_stop_bubbling(event);
        s_font_size.original = s_font_size.value;
        s_font_size.active = true;
        ApplyFontSizeDraft(s_font_size.value + delta);
    } else if (code == LV_EVENT_LONG_PRESSED_REPEAT && s_font_size.active) {
        ApplyFontSizeDraft(s_font_size.value + delta);
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && s_font_size.active) {
        s_font_size.active = false;
        CommitFontSize();
        EpdRequestBlackEqualization();
    }
}

// 行点击先记下即时选中目标（控件态先切换；实际字体由 OnSheetFontSelect 准备并防抖应用）
static void V17FontRowPress(lv_event_t* event) {
    auto& st = Book_State();
    auto& settings = st.settings;
    if (settings.font_multi || settings.font_scan_loading || st.reader.opening.load()) {
        return;
    }
    if (settings.font_suppress_next_click) {
        return;
    }
    auto* row = static_cast<lv_obj_t*>(lv_event_get_target(event));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(row)));
    if (idx == settings.font_suppress_click_idx && esp_timer_get_time() < settings.font_suppress_click_until_us) {
        return;
    }
    if (idx >= 0 && idx < static_cast<int>(settings.font_entries.size())) {
        s_font_pending_file = settings.font_entries[static_cast<size_t>(idx)].file;
    }
}

static void BuildSheetFonts(lv_obj_t* body) {
    auto& st = Book_State();
    auto& settings = st.settings;
    s_live_font_revision = settings.font_list_revision;
    s_font_size = {};
    s_font_card = nullptr;
    s_font_built_page = -1;
    s_font_built_rows = 0;
    s_font_built_slots = 0;
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_update_layout(body);
    const int body_w = lv_obj_get_content_width(body);
    const bool multi = settings.font_multi;
    s_font_list_multi = multi;
    const int card_w = body_w - 2 * kV17PadX;

    if (V17FontPlaceholder()) {
        const char* msg = settings.font_scan_loading
                              ? LangString_BOOK_FONT_LOADING
                              : settings.font_scan_failed ? StorageErrorText(settings.font_scan_error)
                                                          : LangString_BOOK_FONT_EMPTY;
        V17MessageCard(body, kV17PadX, kV17PadY, card_w, msg, kV17FontPageRows * kV17RowH);
        return;
    }

    const int entries = V17FontEntryCount();
    const int slots = V17FontRowSlots();
    const int card_h = (std::max(1, slots) + (multi ? 0 : 1)) * kV17RowH;
    auto* card = V17Card(body, card_w, card_h);
    lv_obj_set_pos(card, kV17PadX, kV17PadY);
    s_font_card = card;
    s_font_built_page = settings.font_list_page;
    s_font_built_rows = entries;
    s_font_built_slots = slots;
    const char* active_file = FontDisplayFile();
    for (int i = 0; i < entries; ++i) {
        const auto& entry = settings.font_entries[static_cast<size_t>(i)];
        const bool selected = entry.file == active_file;
        auto* row = V17AddRow(card, card_w, i);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(row);
        if (!multi) {
            lv_obj_add_event_cb(row, V17FontRowPress, LV_EVENT_CLICKED, nullptr);
        }
        lv_obj_add_event_cb(row, OnSheetFontSelect, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(row, OnSheetFontLongPressed, LV_EVENT_LONG_PRESSED, nullptr);

        int name_x = 28;
        int name_w = 422;
        if (multi) {
            V17CheckCircle(row, 28, 18, selected);
            name_x = 72;
            name_w = 378;
        } else {
            auto* indicator = SheetBox(row, kV17CheckSize, kV17CheckSize);
            lv_obj_set_pos(indicator, card_w - kV17CardRightInset - kV17CheckSize, (kV17RowH - kV17CheckSize) / 2);
            lv_obj_add_event_cb(indicator, V17DrawCheck, LV_EVENT_DRAW_MAIN, nullptr);
            if (!selected) {
                lv_obj_add_flag(indicator, LV_OBJ_FLAG_HIDDEN);
            }
        }
        char name[SD_FILE_NAME_CAPACITY];
        const std::string basename = entry.file.substr(entry.file.find_last_of('/') + 1);
        FormatFontListName(basename, name, sizeof(name));
        auto* label = SheetLabel(row, name, UiFont(selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption));
        lv_obj_set_width(label, name_w);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, name_x, 0);

        char meta[32];
        if (IsTtfFileName(entry.file.c_str())) {
            std::snprintf(meta, sizeof(meta), "%s",
                          strcasecmp(entry.file.c_str() + entry.file.size() - 4, ".otf") == 0 ? "OTF" : "TTF");
        } else {
            std::snprintf(meta, sizeof(meta), "EF %dpx", entry.size_px);
        }
        auto* info = SheetLabel(row, meta, UiFont(UiFontRole::Caption));
        lv_obj_set_width(info, 100);
        lv_label_set_long_mode(info, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(info, LV_ALIGN_LEFT_MID, 462, 0);
    }
    V17AddSeparators(card, card_w, entries);

    if (!multi) {
        // 字号步进行固定在末行槽位：多页末页字体不足 8 行时也保持与满页一致的高度与位置
        auto* line = SheetBox(card, card_w - kV17CardInset - kV17CardRightInset, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_pos(line, kV17CardInset, slots * kV17RowH - 1);
        auto* sr = V17AddRow(card, card_w, slots);
        V17RowLabel(sr, LangString_BOOK_FONT_SIZE_LABEL, false);
        const int capsule_x = card_w - kV17CardRightInset - kV17StepperW;
        auto* value_box = SheetBox(sr, 150, kV17RowH);
        lv_obj_set_pos(value_box, capsule_x - 12 - 150, 0);
        auto* number = SheetLabel(value_box, "", UiFont(UiFontRole::Caption));
        auto* unit = SheetLabel(value_box, "px", UiFont(UiFontRole::Caption));
        s_font_size.value_box = value_box;
        s_font_size.label = number;
        s_font_size.unit = unit;

        auto* capsule = SheetBox(sr, kV17StepperW, kV17StepperH);
        lv_obj_set_pos(capsule, capsule_x, (kV17RowH - kV17StepperH) / 2);
        lv_obj_set_style_radius(capsule, 10, 0);
        lv_obj_set_style_border_width(capsule, 2, 0);
        lv_obj_set_style_border_color(capsule, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(capsule, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(capsule, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(capsule, 0, LV_STATE_DISABLED);
        lv_obj_add_event_cb(capsule, ScreenDrawDisabledBorder, LV_EVENT_DRAW_MAIN_END, nullptr);
        s_font_size.capsule = capsule;
        auto* mid = SheetBox(capsule, 2, kV17StepperH - 4);
        lv_obj_set_style_bg_color(mid, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(mid, LV_OPA_COVER, 0);
        lv_obj_set_pos(mid, 55, 0);
        static const lv_point_precise_t kMinusPoints[] = {{20, 20}, {34, 20}};
        static const lv_point_precise_t kPlusHPoints[] = {{78, 20}, {92, 20}};
        static const lv_point_precise_t kPlusVPoints[] = {{85, 13}, {85, 27}};
        auto add_symbol = [&](const lv_point_precise_t* pts) {
            auto* l = lv_line_create(capsule);
            lv_line_set_points(l, pts, 2);
            lv_obj_set_style_line_width(l, 3, 0);
            lv_obj_set_style_line_color(l, UiColorForeground(), 0);
            lv_obj_set_style_line_rounded(l, true, 0);
            lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
        };
        add_symbol(kMinusPoints);
        add_symbol(kPlusHPoints);
        add_symbol(kPlusVPoints);
        const int hit_w = kV17StepperW / 2;
        auto* dec = SheetBox(capsule, hit_w, kV17StepperH);
        auto* inc = SheetBox(capsule, hit_w, kV17StepperH);
        lv_obj_set_pos(dec, 0, 0);
        lv_obj_set_pos(inc, hit_w, 0);
        lv_obj_add_flag(dec, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(inc, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(dec);
        HapticAttachClick(inc);
        lv_obj_add_event_cb(dec, FontStepEvent, LV_EVENT_ALL, reinterpret_cast<void*>(-1));
        lv_obj_add_event_cb(inc, FontStepEvent, LV_EVENT_ALL, reinterpret_cast<void*>(1));
        s_font_size.dec = dec;
        s_font_size.inc = inc;
        const bool vector = FontIsVectorFile(active_file);
        const int size = FontDisplaySize(vector);
        s_font_size.original = size;
        SyncFontSizeWidgets(size, vector);
    }
    V17AttachPages(body, card, s_v17_font_ctx, &settings.font_list_page, FontListPageCount(), [](int) {
        StartReadFontScan();
    });
}

static bool RefreshSheetFontControls() {
    auto& st = Book_State();
    auto& settings = st.settings;
    if (st.ttf.ttf_mode != BookUiState::TtfMode::kNone) {
        return false;
    }
    if (settings.font_multi || s_font_list_multi) {
        return false;  // 多选态整页重建（标题计数与底栏使能随之更新）
    }
    if (V17FontPlaceholder()) {
        return false;
    }
    if (s_live_font_revision != settings.font_list_revision || s_font_built_page != settings.font_list_page ||
        !s_font_card || !lv_obj_is_valid(s_font_card) || s_font_built_rows != V17FontEntryCount() ||
        s_font_built_slots != V17FontRowSlots() ||
        lv_obj_get_child_count(s_font_card) < static_cast<uint32_t>(s_font_built_rows)) {
        return false;
    }
    // 字体加载失败/已完成但偏好未变：回落到实际字体，避免勾选停在旧预览
    const bool pending_work = BookFontReloadBusy() || st.reader.layout_debounce_reload_font ||
                              st.reader.layout_reload_font || st.reader.layout_debounce_timer != nullptr;
    if (!s_font_pending_file.empty() && s_font_pending_file != BookReaderPrefsFontFile() && !pending_work) {
        s_font_pending_file = BookReaderPrefsFontFile();
    }
    const char* active_file = FontDisplayFile();
    for (int i = 0; i < s_font_built_rows; ++i) {
        auto* row = lv_obj_get_child(s_font_card, static_cast<uint32_t>(i));
        auto* indicator = lv_obj_get_child(row, 0);
        auto* name = lv_obj_get_child(row, 1);
        if (!indicator || !name) {
            continue;
        }
        const bool selected = settings.font_entries[static_cast<size_t>(i)].file == active_file;
        if (selected) {
            lv_obj_clear_flag(indicator, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(indicator, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_text_font(name, UiFont(selected ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
    }
    if (!s_font_size.active) {
        const bool vector = FontIsVectorFile(active_file);
        const int size = FontDisplaySize(vector);
        if (s_font_size.adjustable != vector || s_font_size.value != size) {
            s_font_size.original = size;
            SyncFontSizeWidgets(size, vector);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 目录页：v17 图书信息卡 + 章节卡（7 行/页，当前章粗体 + 行尾黑勾）
// ---------------------------------------------------------------------------
static std::string V17TocAuthor(const std::string& raw) {
    const auto first = raw.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return LangString_COMMON_UNKNOWN;
    }
    std::string name = raw.substr(first, raw.find_last_not_of(" \t\r\n") - first + 1);
    if (name == "未知" || name == "未命名" || name == "unknown" || name == "Unknown" || name == "null" ||
        name == "　") {
        name = LangString_COMMON_UNKNOWN;
    }
    return name;
}

static void V17FillTocCard(lv_obj_t* card, int width, int page) {
    auto& session = *Book_State().reader.session;
    const int count = session.TocCount();
    const int current_chapter = session.CurrentTocIndex();
    const bool at_home =
        session.TocStartsAfterFirstPage() && session.ChapterIndex() == 0 && session.CurrentPage() == 0;
    const int first = page * kV17TocPageRows;
    const int last = std::min(count, first + kV17TocPageRows);
    int slot = 0;
    for (int i = first; i < last; ++i) {
        const auto* entry = session.TocAt(i);
        if (!entry) {
            continue;
        }
        std::string ordinal, name;
        const bool split = SplitChapterHeading(entry->title, ordinal, name);
        const bool current = !at_home && i == current_chapter;
        const auto* font = UiFont(current ? UiFontRole::CaptionEmphasis : UiFontRole::Caption);
        auto* row = V17AddRow(card, width, slot);
        if (split) {
            auto* ord = SheetLabel(row, ordinal.c_str(), font);
            lv_obj_set_size(ord, 84, font->line_height);
            lv_label_set_long_mode(ord, LV_LABEL_LONG_DOT);
            lv_obj_align(ord, LV_ALIGN_LEFT_MID, 28, 0);
        }
        auto* name_label = SheetLabel(row, split ? name.c_str() : entry->title.c_str(), font);
        lv_obj_set_size(name_label, 442, font->line_height);
        lv_label_set_long_mode(name_label, LV_LABEL_LONG_DOT);
        lv_obj_align(name_label, LV_ALIGN_LEFT_MID, 120, 0);
        if (current) {
            V17CheckMark(row, width, kV17RowH);
        }
        V17BindRow(row, SheetTocJump, i);
        ++slot;
    }
    for (int i = 0; i + 1 < slot; ++i) {
        auto* line = SheetBox(card, width - kV17CardInset - kV17CardRightInset, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_pos(line, kV17CardInset, (i + 1) * kV17RowH - 1);
    }
}

static void V17TocPageChanged(int page) {
    if (!s_v17_toc_card || !lv_obj_is_valid(s_v17_toc_card) || s_v17_toc_card_w <= 0) {
        return;
    }
    // 仅就地重建章节行，图书信息卡与封面保持不动（避免翻页时封面重新加载）
    lv_obj_clean(s_v17_toc_card);
    V17FillTocCard(s_v17_toc_card, s_v17_toc_card_w, page);
    lv_obj_invalidate(s_v17_toc_card);
    auto* body = Book_State().settings.reader_sheet_body;
    if (body && lv_obj_is_valid(body)) {
        lv_obj_invalidate(body);
    }
}

static lv_obj_t* V17TocCover(lv_obj_t* parent, const BookInfo& info, int w, int h) {
    // 与书架封面一致：四角统一圆角描边框（无书脊异形圆角）
    auto* host = SheetBox(parent, w, h);
    lv_obj_set_style_pad_all(host, 4, 0);
    StyleBookCoverRoundedFrame(host, 10, 2);
    auto* ph = SheetLabel(host, FormatLabel(info.format), UiFont(UiFontRole::Caption));
    lv_obj_center(ph);
    return host;
}

static void BuildSheetToc(lv_obj_t* body) {
    auto& st = Book_State();
    auto& session = *st.reader.session;
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_update_layout(body);
    const int body_w = lv_obj_get_content_width(body);
    const int width = body_w - 2 * kV17PadX;
    const int count = session.TocCount();
    s_v17_toc_card = nullptr;
    s_v17_toc_card_w = 0;
    s_v17_toc_live_count = count;
    s_v17_toc_live_home = session.TocStartsAfterFirstPage();
    if (count <= 0) {
        const char* msg = session.LiveRelayoutPending() ? LangString_BOOK_TOC_BUILDING : LangString_BOOK_TOC_EMPTY;
        V17MessageCard(body, kV17PadX, kV17PadY, width, msg, kV17TocPageRows * kV17RowH);
        return;
    }
    const int pages = (count + kV17TocPageRows - 1) / kV17TocPageRows;
    if (s_v17_toc_page < 0) {
        s_v17_toc_page = std::max(0, session.CurrentTocIndex()) / kV17TocPageRows;
    }
    s_v17_toc_page = std::clamp(s_v17_toc_page, 0, pages - 1);
    const int rows_per_page = std::min(count, kV17TocPageRows);

    const auto& info = session.Info();
    auto* info_card = V17Card(body, width, kV17TocInfoH);
    lv_obj_set_pos(info_card, kV17PadX, kV17PadY);
    auto* cover = V17TocCover(info_card, info, 64, 88);
    lv_obj_set_pos(cover, 24, 16);
    if (!info.path.empty()) {
        EnqueueListCoverFill(info, 64 - 12, 88 - 12, cover, &st.settings.reader_sheet_cover);
        DeferBookDetails(ScheduleListCoverFill, CancelListCoverFill);
    }
    const auto* title_font = UiFont(UiFontRole::TitleEmphasis);
    auto* title = SheetLabel(info_card, session.Title().c_str(), title_font);
    lv_obj_set_size(title, width - 112 - 24, title_font->line_height);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(title, 112, 20);
    const auto* author_font = UiFont(UiFontRole::Caption);
    const std::string author = V17TocAuthor(session.Author());
    auto* author_label = SheetLabel(info_card, author.c_str(), author_font);
    lv_obj_set_size(author_label, width - 112 - 24, author_font->line_height);
    lv_label_set_long_mode(author_label, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(author_label, 112, 68);

    const int card_y = kV17PadY + kV17TocInfoH + kV17GroupGap;
    auto* card = V17Card(body, width, rows_per_page * kV17RowH);
    lv_obj_set_pos(card, kV17PadX, card_y);
    s_v17_toc_card = card;
    s_v17_toc_card_w = width;
    V17FillTocCard(card, width, s_v17_toc_page);
    V17AttachPages(body, card, s_v17_toc_ctx, &s_v17_toc_page, pages, V17TocPageChanged);
}

enum BookSettingsSheetBookmarkAction {
    kBookmarkAdd,
    kBookmarkNext,
    kBookmarkCancel,
    kBookmarkAll,
    kBookmarkRemove,
    kBookmarkClick,
    kBookmarkLong,
    kBookmarkPrevious
};

struct BookSettingsSheetBookmarkRequest {
    BookSettingsSheetBookmarkAction action;
    uint32_t id;
    std::string path;
};

static lv_obj_t* s_bookmark_message = nullptr;

static void BookmarkMessage(const std::string& text) {
    if (StandbyPresentation::IsActive()) {
        return;
    }
    CloseBookmarkMessage();
    auto* box = lv_msgbox_create(nullptr);
    s_bookmark_message = box;
    lv_obj_add_event_cb(
        box,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_bookmark_message) {
                s_bookmark_message = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
    auto* title = lv_msgbox_add_title(box, LangString_BOOK_BOOKMARKS);
    auto* label = lv_msgbox_add_text(box, text.c_str());
    lv_obj_set_style_text_font(title, Book_ListFont(), 0);
    lv_obj_set_style_text_font(label, Book_ItemFont(), 0);
    lv_msgbox_add_close_button(box);
}

struct BookBookmarkUiResult : ScreenUiCompletion {
    BookInfo info;
    BookBookmarkRequest request;
};
static BookBookmarkUiResult* s_bookmark_write = nullptr; // 完成交付前不接纳第二次修改

static void ApplyBookmarkSave(ScreenUiCompletion* completion) {
    auto* result = static_cast<BookBookmarkUiResult*>(completion);
    auto& state = Book_State();
    auto* session = state.reader.session.get();
    if (state.reader.opening.load()) {
        ScreenCompleteWork(result, true);
        return;
    }
    std::unique_ptr<BookBookmarkUiResult> owner(result);
    s_bookmark_write = nullptr;
    if (!session || !session->IsOpen() || session->Info().path != result->info.path ||
        session->Info().file_size != result->info.file_size || session->Info().mtime != result->info.mtime) {
        return;
    }
    if (result->request->ok) {
        session->AdoptBookmarks(std::move(result->request->store));
        if (state.reader.content && !state.reader.standby_paused) {
            ResetBookmarkSelection();
            RequestSettingsSheetPaint();
        }
    } else if (state.reader.content && !state.reader.standby_paused) {
        BookmarkMessage(result->request->error.empty() ? LangString_COMMON_MEMORY_RETRY
                                                       : result->request->error.c_str());
    }
}

static bool SaveBookmarkChange(BookSession& session, std::vector<uint32_t> remove) {
    if (s_bookmark_write) {
        BookmarkMessage(LangString_BOOK_LAYOUT_WAIT);
        return false;
    }
    BookBookmark entry;
    std::string error;
    if (remove.empty() && !session.CaptureCurrentPageBookmark(entry, error)) {
        BookmarkMessage(error);
        return false;
    }
    auto result = std::make_unique<BookBookmarkUiResult>();
    result->info = session.Info();
    result->apply = ApplyBookmarkSave;
    auto* context = result.get();
    result->request = BookBookmarkSubmit(session.BookmarkStore(), std::move(entry), std::move(remove),
                                         [context]() { ScreenCompleteWork(context, true); });
    if (!result->request) {
        BookmarkMessage(LangString_COMMON_MEMORY_RETRY);
        return false;
    }
    s_bookmark_write = result.release();
    return true;
}

static void BookmarkRequestAsync(void* data) {
    std::unique_ptr<BookSettingsSheetBookmarkRequest> request(static_cast<BookSettingsSheetBookmarkRequest*>(data));
    auto& st = Book_State();
    auto* session = st.reader.session.get();
    if (StandbyPresentation::IsActive() || !session || !session->IsOpen() || session->Info().path != request->path ||
        st.reader.read_chrome != BookUiState::ReadChrome::kSettings) {
        return;
    }
    try {
        auto& selected = st.settings.bookmark_selected;
        if (request->action == kBookmarkCancel) {
            ResetBookmarkSelection();
        } else if (request->action == kBookmarkNext || request->action == kBookmarkPrevious) {
            const int groups = std::max<int>(1, (session->BookmarkStore().Entries().size() + 5) / 6);
            const int delta = request->action == kBookmarkNext ? 1 : -1;
            st.settings.bookmark_group = std::max(0, std::min(groups - 1, st.settings.bookmark_group + delta));
            st.settings.reader_scroll[kTabBookmark] = 0;
        } else if (request->action == kBookmarkAll) {
            selected.clear();
            for (const auto& entry : session->BookmarkStore().Entries()) {
                selected.push_back(entry.id);
            }
        } else if (request->action == kBookmarkLong ||
                   (request->action == kBookmarkClick && st.settings.bookmark_multi)) {
            const auto& entries = session->BookmarkStore().Entries();
            if (std::none_of(entries.begin(), entries.end(),
                             [&](const BookBookmark& entry) { return entry.id == request->id; })) {
                return;
            }
            const auto found = std::find(selected.begin(), selected.end(), request->id);
            if (request->action == kBookmarkLong) {
                st.settings.bookmark_multi = true;
                if (found == selected.end()) {
                    selected.push_back(request->id);
                }
            } else if (found == selected.end()) {
                selected.push_back(request->id);
            } else {
                selected.erase(found);
            }
        } else {
            if (!SheetNavigationReady()) {
                BookmarkMessage(LangString_BOOK_LAYOUT_WAIT);
                return;
            }
            if (request->action == kBookmarkAdd) {
                const uint32_t current = session->CurrentPageBookmarkId();
                if (current) {
                    const std::string path = session->Info().path;
                    ScreenConfirmDelete(lv_screen_active(), [path, current] {
                        auto* active = Book_State().reader.session.get();
                        if (active && active->Info().path == path) {
                            SaveBookmarkChange(*active, {current});
                        }
                    });
                } else {
                    SaveBookmarkChange(*session, {});
                }
                return;
            } else if (request->action == kBookmarkRemove) {
                if (selected.empty()) {
                    return;
                }
                SaveBookmarkChange(*session, selected);
                return;
            } else if (request->action == kBookmarkClick) {
                if (!RequestReaderNavigation(BookSession::NavigationKind::kBookmark, request->id)) {
                    BookmarkMessage(LangString_BOOK_BOOKMARK_LOCATE_FAILED);
                    return;
                }
                HideReadChrome();
                RequestRenderReaderPage();
                return;
            }
        }
        RequestSettingsSheetPaint();
    } catch (const std::bad_alloc&) {
        BookmarkMessage(LangString_COMMON_MEMORY_RETRY);
    }
}

static void QueueBookmarkAction(BookSettingsSheetBookmarkAction action, uint32_t id = 0) {
    auto& st = Book_State();
    if (!st.reader.session) {
        return;
    }
    try {
        auto* request = new (std::nothrow) BookSettingsSheetBookmarkRequest{action, id, st.reader.session->Info().path};
        if (request && !BookLvAsync(BookmarkRequestAsync, request)) {
            delete request;
        }
    } catch (const std::bad_alloc&) {
        BookmarkMessage(LangString_COMMON_MEMORY_RETRY);
    }
}

static void BookmarkActionEvent(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const auto action =
        static_cast<BookSettingsSheetBookmarkAction>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (action == kBookmarkRemove) {
        if (!Book_State().settings.bookmark_selected.empty()) {
            ScreenConfirmDelete(lv_screen_active(), [] { QueueBookmarkAction(kBookmarkRemove); });
        }
    } else {
        QueueBookmarkAction(action);
    }
}

static void BookmarkContentEvent(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    QueueBookmarkAction(lv_event_get_code(event) == LV_EVENT_LONG_PRESSED ? kBookmarkLong : kBookmarkClick,
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event))));
}

static void BindBookmarkContent(lv_obj_t* object, uint32_t id) {
    lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(object);
    // SHORT_CLICKED never follows LONG_PRESSED, so release cannot undo selection.
    lv_obj_add_event_cb(object, BookmarkContentEvent, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<uintptr_t>(id)));
    lv_obj_add_event_cb(object, BookmarkContentEvent, LV_EVENT_LONG_PRESSED,
                        reinterpret_cast<void*>(static_cast<uintptr_t>(id)));
}

static void BuildSheetBookmarks(lv_obj_t* body) {
    auto& st = Book_State();
    auto& session = *st.reader.session;
    const auto& entries = session.BookmarkStore().Entries();
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_update_layout(body);
    const int body_w = lv_obj_get_content_width(body);
    const int width = body_w - 2 * kV17PadX;
    const int count = static_cast<int>(entries.size());
    if (count <= 0) {
        const char* msg = session.BookmarkStore().Error().empty() ? LangString_BOOK_BOOKMARKS_EMPTY
                                                                  : session.BookmarkStore().Error().c_str();
        V17MessageCard(body, kV17PadX, kV17PadY, width, msg, 192);
        return;
    }
    const int pages = (count + kV17BookmarkPageRows - 1) / kV17BookmarkPageRows;
    s_v17_bookmark_page = std::clamp(s_v17_bookmark_page, 0, pages - 1);
    const int first = s_v17_bookmark_page * kV17BookmarkPageRows;
    const int rows = std::min(count - first, kV17BookmarkPageRows);
    auto* card = V17Card(body, width, rows * kV17BookmarkRowH);
    lv_obj_set_pos(card, kV17PadX, kV17PadY);
    const auto* excerpt_font = UiFont(UiFontRole::Caption);
    const int line_space = std::max(0, 34 - static_cast<int>(excerpt_font->line_height));
    const int meta_y = 84;
    for (int slot = 0; slot < rows; ++slot) {
        const auto& entry = entries[static_cast<size_t>(first + slot)];
        auto* row = SheetBox(card, width, kV17BookmarkRowH);
        lv_obj_set_pos(row, 0, slot * kV17BookmarkRowH);
        BindBookmarkContent(row, entry.id);
        const bool multi = st.settings.bookmark_multi;
        const bool selected =
            multi && std::find(st.settings.bookmark_selected.begin(), st.settings.bookmark_selected.end(), entry.id) !=
                         st.settings.bookmark_selected.end();
        int text_x = kV17CardInset;
        int text_w = width - kV17CardInset - kV17CardRightInset;
        if (multi) {
            V17CheckCircle(row, kV17CardInset, 46, selected);
            text_x = 72;
            text_w = width - 72 - kV17CardRightInset;
        }
        auto* excerpt = SheetLabel(row, entry.excerpt.c_str(), excerpt_font);
        lv_obj_set_pos(excerpt, text_x, 12);
        lv_obj_set_size(excerpt, text_w, 68);
        lv_label_set_long_mode(excerpt, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_line_space(excerpt, line_space, 0);
        std::string chapter = session.ChapterTitleForPosition(entry.start);
        if (chapter.empty()) {
            char fallback[32];
            std::snprintf(fallback, sizeof(fallback), LangString_BOOK_CHAPTER_FMT,
                          static_cast<int>(entry.start.chapter) + 1);
            chapter = fallback;
        }
        char page_text[32];
        std::snprintf(page_text, sizeof(page_text), LangString_BOOK_PAGE_FMT, entry.page + 1);
        const int page_w = static_cast<int>(ScreenMeasureTextWidth(excerpt_font, page_text));
        auto* page_label = SheetLabel(row, page_text, excerpt_font);
        lv_obj_set_size(page_label, page_w, excerpt_font->line_height);
        lv_obj_set_style_text_align(page_label, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(page_label, width - kV17CardRightInset - page_w, meta_y);
        auto* chapter_label = SheetLabel(row, chapter.c_str(), excerpt_font);
        const int chapter_w = std::max<int>(1, width - text_x - kV17CardRightInset - page_w - 12);
        lv_obj_set_size(chapter_label, chapter_w, excerpt_font->line_height);
        lv_label_set_long_mode(chapter_label, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(chapter_label, text_x, meta_y);
    }
    for (int i = 0; i + 1 < rows; ++i) {
        auto* line = SheetBox(card, width - kV17CardInset - kV17CardRightInset, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_pos(line, kV17CardInset, (i + 1) * kV17BookmarkRowH - 1);
    }
    V17AttachPages(body, card, s_v17_book_ctx, &s_v17_bookmark_page, pages);
}

static void BuildSheetDuration(lv_obj_t* body) {
    auto& session = *Book_State().reader.session;
    lv_obj_update_layout(body);
    const int width = lv_obj_get_content_width(body);
    auto* bookmark = SheetButton(body, "", UiSx(34), UiSy(34), BookmarkActionEvent, kBookmarkAdd,
                                 session.CurrentPageBookmarkId() != 0);
    lv_obj_add_flag(bookmark, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(bookmark, LV_ALIGN_TOP_RIGHT, -UiSx(4), 6);
    lv_obj_set_style_radius(bookmark, LV_RADIUS_CIRCLE, 0);
    s_bookmark_button = bookmark;
    s_bookmark_icon = lv_image_create(bookmark);
    lv_image_set_src(s_bookmark_icon, SheetBookmarkIcon());
    lv_obj_set_style_image_recolor_opa(s_bookmark_icon, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(s_bookmark_icon,
                                   session.CurrentPageBookmarkId() ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_center(s_bookmark_icon);
    lv_obj_clear_flag(s_bookmark_icon, LV_OBJ_FLAG_CLICKABLE);
    const int summary_h = ReadingSummaryHeight();
    auto* row = SheetBox(body, width, summary_h);
    const uint32_t seconds = session.ReadingSeconds();
    char duration[64];
    std::snprintf(duration, sizeof(duration), LangString_BOOK_DURATION_HM_FMT, seconds / 3600, seconds % 3600 / 60);
    char progress[64];
    const int pct = session.ReadingProgressX10();
    std::snprintf(progress, sizeof(progress), "%.2f%%", session.ReadingProgressX10() / 10.0);
    const char* titles[] = {LangString_BOOK_READ_DURATION, LangString_BOOK_READING_PROGRESS};
    const char* values[] = {duration, progress};
    for (int i = 0; i < 2; ++i) {
        auto* column = SheetBox(row, width / 2, summary_h);
        lv_obj_set_pos(column, i * width / 2, 0);
        auto* title = SheetLabel(column, titles[i]);
        lv_obj_align(title, LV_ALIGN_TOP_MID, 0, UiSy(22));
        auto* value = SheetLabel(column, values[i], Book_ItemFont());
        if (i == 0) {
            s_duration_value = value;
        } else {
            s_progress_value = value;
        }
        lv_obj_align(value, LV_ALIGN_BOTTOM_MID, 0, -UiSy(5));
    }
    auto* line = SheetBox(row, 1, UiSy(44));
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_center(line);
    const int controls_h = ReadingProgressControlsHeight();
    auto* controls = SheetBox(body, width, controls_h);
    const bool comic = session.IsPageImagesMode();
    const char* previous_title = comic ? LangString_BOOK_PAGE_PREV : LangString_BOOK_CHAPTER_PREV;
    const char* next_title = comic ? LangString_BOOK_PAGE_NEXT : LangString_BOOK_CHAPTER_NEXT;
    lv_point_t previous_size, next_size;
    lv_text_get_size(&previous_size, previous_title, Book_ItemFont(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_text_get_size(&next_size, next_title, Book_ItemFont(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int chapter_w = std::min<int>(width / 3, std::max(previous_size.x, next_size.x) + 16);
    auto* prev = SheetButton(controls, previous_title, chapter_w, controls_h - UiSy(8), SheetChapter, -1);
    lv_obj_align(prev, LV_ALIGN_LEFT_MID, 0, 0);
    auto* next = SheetButton(controls, next_title, chapter_w, controls_h - UiSy(8), SheetChapter, 1);
    s_chapter_prev = prev;
    s_chapter_next = next;
    lv_obj_align(next, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_border_width(prev, 0, 0);
    lv_obj_set_style_border_width(next, 0, 0);
    auto* slider = SheetSlider(controls, pct, 1000, width - 2 * chapter_w - UiSx(24));
    lv_obj_center(slider);
    s_progress_slider = slider;
    lv_obj_add_event_cb(slider, SheetSeek, LV_EVENT_RELEASED, nullptr);
    const bool ready = SheetNavigationReady();
    SetSheetBtnEnabled(prev, ready && (comic ? session.HasPrevPage() : session.CurrentTocIndex() > 0));
    SetSheetBtnEnabled(next,
                       ready && (comic ? session.HasNextPage() : session.CurrentTocIndex() + 1 < session.TocCount()));
    if (!ready) {
        lv_obj_add_state(slider, LV_STATE_DISABLED);
    }
}

static void SetLiveSheetButton(lv_obj_t* button, bool active) {
    const bool was_active = lv_color_eq(lv_obj_get_style_bg_color(button, LV_PART_MAIN), UiColorForeground());
    if (was_active == active) {
        return;
    }
    lv_obj_set_style_bg_color(button, active ? UiColorForeground() : UiColorBackground(), 0);
    auto* label = lv_obj_get_child(button, 0);
    if (label) {
        ScreenFitLabel(label, std::max<int>(1, lv_obj_get_width(button) - 12), lv_obj_get_height(button) - 6,
                       active ? UiFont(UiFontRole::Emphasis) : Book_ItemFont());
        lv_obj_center(label);
        lv_obj_set_style_text_color(label, active ? UiColorBackground() : UiColorForeground(), 0);
    }
    if (active) {
        EpdRequestBlackEqualization();
    }
}

static const AudiobookVoice* AudiobookVoiceAt(size_t index) {
    if (!s_voice_catalog || index >= s_voice_catalog->voices.size()) {
        return nullptr;
    }
    return &s_voice_catalog->voices[index];
}

static void OnAudiobookVoiceSelect(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const size_t index = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const auto* voice = AudiobookVoiceAt(index);
    if (!voice || voice->per.empty() || voice->per == AudiobookPrefsVoiceSnapshot()) {
        return;
    }
    if (!AudiobookPrefsSetPer(voice->per.c_str(), voice->name.c_str())) {
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
        return;
    }
    // 点行即时切换选中态：保留当前页重建，退出后用新音色续播
    s_voice_preview_index = -1;
    RebuildSettingsSheet();
}

static void VoicePreviewTimerCb(lv_timer_t* timer) {
    if (s_voice_preview_index >= 0 && esp_timer_get_time() < s_voice_preview_until_us) {
        return;
    }
    s_voice_preview_index = -1;
    lv_timer_pause(timer);
    if (Book_State().reader.read_chrome == BookUiState::ReadChrome::kSettings) {
        RequestSettingsSheetPaint();
    }
}

static void OnAudiobookVoicePreview(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const size_t index = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const auto* voice = AudiobookVoiceAt(index);
    if (!voice || voice->per.empty()) {
        return;
    }
    // 试听不改变选中态；按钮即时进入「试听中」，到时自动恢复
    BookAudiobookPreviewVoice(voice->per.c_str());
    s_voice_preview_index = static_cast<int>(index);
    s_voice_preview_until_us = esp_timer_get_time() + 1200000;
    if (!s_voice_preview_timer) {
        s_voice_preview_timer = lv_timer_create(VoicePreviewTimerCb, 200, nullptr);
    } else {
        lv_timer_reset(s_voice_preview_timer);
        lv_timer_resume(s_voice_preview_timer);
    }
    RequestSettingsSheetPaint();
}

static std::string FormatAudiobookCustomTimerText(int minutes) {
    minutes = std::max(1, minutes);
    const unsigned hours = static_cast<unsigned>(minutes / 60);
    const unsigned mins = static_cast<unsigned>(minutes % 60);
    char body[48];
    if (hours > 0 && mins > 0) {
        std::snprintf(body, sizeof(body), "%u %s %u %s", hours, LangString_DURATION_PICKER_HOURS, mins,
                      LangString_DURATION_PICKER_MINUTES);
    } else if (hours > 0) {
        std::snprintf(body, sizeof(body), "%u %s", hours, LangString_DURATION_PICKER_HOURS);
    } else {
        std::snprintf(body, sizeof(body), "%u %s", mins, LangString_DURATION_PICKER_MINUTES);
    }
    return std::string(body);
}

static void BuildSheetAudiobookCustomTimer(lv_obj_t* body) {
    AudiobookPrefsEnsureLoaded();
    const int width = lv_obj_get_content_width(body);
    const int minutes = std::clamp(AudiobookPrefsCustomTimerMinutes(), 1, kAudiobookTimerMaxMinutes);
    V17Section(body, width, LangString_BOOK_AUDIOBOOK_TIMER_SECTION);
    auto* card = V17Card(body, width, 2 * kV17RowH);
    V17StepperRow(card, width, 0, LangString_DURATION_PICKER_HOURS, kAdjustAudiobookTimerHours, minutes / 60, 0, 23, 1,
                  "");
    V17StepperRow(card, width, 1, LangString_DURATION_PICKER_MINUTES, kAdjustAudiobookTimerMinutes, minutes % 60, 0,
                  59, 1, "");
    V17AddSeparators(card, width, 2);
}

static void BuildSheetAudiobook(lv_obj_t* body) {
    AudiobookPrefsEnsureLoaded();
    const int width = lv_obj_get_content_width(body);

    V17Section(body, width, LangString_BOOK_AUDIOBOOK);
    auto* main_card = V17Card(body, width, 2 * kV17RowH);
    V17SwitchRow(main_card, width, 0, LangString_BOOK_AUDIOBOOK_TOGGLE, AudiobookPrefsEnabled(), SheetAudiobookToggle,
                 0);
    V17StepperRow(main_card, width, 1, LangString_BOOK_AUDIOBOOK_SPEED, kAdjustAudiobookSpeed, AudiobookPrefsSpeed(),
                  kAudiobookSpeedMin, kAudiobookSpeedMax, 1, "");
    V17AddSeparators(main_card, width, 2);

    V17Spacer(body, width, kV17GroupGap);
    V17Section(body, width, LangString_BOOK_AUDIOBOOK_VOICE_SECTION);
    auto* voice_card = V17Card(body, width, kV17RowH);
    const std::string name = AudiobookPrefsVoiceName();
    V17NavRow(voice_card, width, 0, LangString_BOOK_AUDIOBOOK_VOICE, name.c_str(), SheetAudiobookOpenVoices, 0);

    V17Spacer(body, width, kV17GroupGap);
    V17Section(body, width, LangString_BOOK_AUDIOBOOK_TIMER);
    auto* timer_card = V17Card(body, width, 2 * kV17RowH);
    const bool custom_on = AudiobookPrefsTimerCustom();
    const int timer_minutes = AudiobookPrefsTimerMinutes();
    const char* timer_labels[] = {LangString_COMMON_OFF, LangString_SETTINGS_POWER_30_MIN,
                                  LangString_SETTINGS_POWER_1_HOUR, LangString_BOOK_CUSTOM};
    const int timer_values[] = {0, 30, 60, -1};
    const int selected = custom_on                      ? 3
                         : timer_minutes == 0           ? 0
                         : timer_minutes == 30          ? 1
                         : timer_minutes == 60          ? 2
                                                        : -1;
    V17SegRow(timer_card, width, 0, LangString_BOOK_AUDIOBOOK_TIMER, timer_labels, timer_values, 4, selected,
              SheetAudiobookTimer);
    const std::string custom_text = FormatAudiobookCustomTimerText(AudiobookPrefsCustomTimerMinutes());
    V17NavRow(timer_card, width, 1, LangString_BOOK_CUSTOM, custom_text.c_str(), SheetAudiobookOpenCustomTimer, 0);
    V17AddSeparators(timer_card, width, 2);
}

static void RequestAudiobookVoices(bool force) {
    AudiobookVoiceEnsureLoaded([] { BookLvAsync(OnAudiobookVoicesLoaded); }, force);
}

static void BuildSheetAudiobookVoices(lv_obj_t* body) {
    AudiobookPrefsEnsureLoaded();
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_update_layout(body);
    const int body_w = lv_obj_get_content_width(body);
    const int width = body_w - 2 * kV17PadX;
    const auto load_state = AudiobookVoiceGetLoadState();
    auto catalog = AudiobookVoiceGetCatalog();
    s_voice_catalog = catalog;
    const int count = catalog ? static_cast<int>(catalog->voices.size()) : 0;
    if (count <= 0) {
        const char* msg = load_state == AudiobookVoiceLoadState::Failed ? LangString_OTA_CHECK_FAILED
                                                                        : LangString_BOOK_LOADING;
        V17MessageCard(body, kV17PadX, kV17PadY, width, msg, kV17VoicePageRows * kV17RowH);
        return;
    }
    const int rows_per_page = std::min(count, kV17VoicePageRows);
    const int pages = (count + kV17VoicePageRows - 1) / kV17VoicePageRows;
    const std::string selected = AudiobookPrefsVoiceSnapshot();
    int selected_row = -1;
    for (int i = 0; i < count; ++i) {
        if (!selected.empty() && catalog->voices[static_cast<size_t>(i)].per == selected) {
            selected_row = i;
            break;
        }
    }
    if (s_v17_voice_page < 0) {
        s_v17_voice_page = selected_row >= 0 ? selected_row / kV17VoicePageRows : 0;
    }
    s_v17_voice_page = std::clamp(s_v17_voice_page, 0, pages - 1);

    auto* heading = SheetBox(body, width, kV17HeadBlock);
    lv_obj_set_pos(heading, kV17PadX, kV17PadY);
    char count_text[32];
    std::snprintf(count_text, sizeof(count_text), LangString_BOOK_AUDIOBOOK_VOICE_COUNT_FMT,
                  static_cast<unsigned>(count));
    auto* count_label = SheetLabel(heading, count_text, UiFont(UiFontRole::TitleEmphasis));
    lv_obj_align(count_label, LV_ALIGN_LEFT_MID, 20, 0);

    auto* card = V17Card(body, width, rows_per_page * kV17RowH);
    lv_obj_set_pos(card, kV17PadX, kV17PadY + kV17HeadBlock);
    const int first = s_v17_voice_page * kV17VoicePageRows;
    const int last = std::min(count, first + kV17VoicePageRows);
    int slot = 0;
    for (int i = first; i < last; ++i, ++slot) {
        const auto& voice = catalog->voices[static_cast<size_t>(i)];
        const bool on = voice.per == selected;
        auto* row = V17AddRow(card, width, slot);
        V17BindRow(row, OnAudiobookVoiceSelect, i);
        const auto* name_font = UiFont(on ? UiFontRole::CaptionEmphasis : UiFontRole::Caption);
        auto* name = SheetLabel(row, voice.name.c_str(), name_font);
        lv_obj_set_size(name, 420, name_font->line_height);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 28, 0);
        const bool previewing = s_voice_preview_index == i;
        auto* preview = SheetBox(row, 88, 40);
        lv_obj_set_pos(preview, 472, 12);
        lv_obj_set_style_radius(preview, 10, 0);
        lv_obj_set_style_border_width(preview, 2, 0);
        lv_obj_set_style_border_color(preview, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(preview, previewing ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(preview, LV_OPA_COVER, 0);
        auto* ptext = SheetLabel(preview,
                                 previewing ? LangString_BOOK_AUDIOBOOK_PREVIEWING : LangString_BOOK_AUDIOBOOK_PREVIEW,
                                 UiFont(UiFontRole::Caption));
        lv_obj_set_style_text_color(ptext, previewing ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_center(ptext);
        V17BindRow(preview, OnAudiobookVoicePreview, i);
        if (on) {
            V17CheckMark(row, width, kV17RowH);
        }
    }
    for (int i = 0; i + 1 < slot; ++i) {
        auto* line = SheetBox(card, width - kV17CardInset - kV17CardRightInset, 1);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_pos(line, kV17CardInset, (i + 1) * kV17RowH - 1);
    }
    V17AttachPages(body, card, s_v17_voice_ctx, &s_v17_voice_page, pages);
}
static void UpdateReadingSheetTabSelection(int previous, int selected, int label_width, int label_height) {
    if (previous == selected) {
        return;
    }
    for (const int index : {previous, selected}) {
        if (index < 0 || index >= kNavTabCount) {
            continue;
        }
        auto* button = lv_obj_get_child(s_tab_nav, index);
        auto* label = lv_obj_get_child(button, 1);
        ScreenFitLabel(label, label_width, label_height,
                       UiFont(index == selected ? UiFontRole::TitleEmphasis : UiFontRole::Body));
    }
    if (selected == kDurationTab) {
        lv_obj_add_flag(s_tab_selection, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_set_parent(s_tab_selection, lv_obj_get_child(s_tab_nav, selected));
    lv_obj_align(s_tab_selection, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_clear_flag(s_tab_selection, LV_OBJ_FLAG_HIDDEN);
}

static void SheetBookmarkAddCurrent(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    QueueBookmarkAction(kBookmarkAdd);
}

static void SheetBookmarkMultiEnter(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    auto& settings = Book_State().settings;
    if (settings.bookmark_multi) {
        return;
    }
    settings.bookmark_multi = true;
    settings.bookmark_selected.clear();
    RequestSettingsSheetPaint();
}

static void BuildReadingBottomSheet() {
    auto& st = Book_State();
    auto* sheet = st.settings.settings_sheet;
    if (!sheet || !lv_obj_is_valid(sheet) || !st.reader.session) {
        return;
    }
    FlashCacheGuard display_guard;
    if (st.settings.bookmark_ui_path != st.reader.session->Info().path) {
        ResetBookmarkSelection();
        st.settings.bookmark_group = 0;
        st.settings.reader_scroll[kTabBookmark] = 0;
        st.settings.bookmark_ui_path = st.reader.session->Info().path;
    }
    CancelBookDetails();
    const int previous_tab = s_live_tab;
    if (previous_tab != st.settings.reader_tab) {
        if (st.settings.reader_tab == 0) {
            s_v17_toc_page = -1;
        } else if (st.settings.reader_tab == kTabBookmark) {
            s_v17_bookmark_page = 0;
        } else if (st.settings.reader_tab == kTabAudiobook) {
            s_v17_voice_page = -1;
        }
    }
    const bool v17_style = SheetUsesV17();
    const bool bookmark_multi = st.settings.reader_tab == kTabBookmark && st.settings.bookmark_multi;
    const bool font_multi = st.settings.reader_tab == 1 && (st.settings.font_multi || st.ttf.ttf_multi);
    const int nav_h = ReadingSheetNavReserve();
    const bool reuse_tabs = !bookmark_multi && !font_multi && s_tab_nav && lv_obj_get_parent(s_tab_nav) == sheet &&
                            s_live_width == LV_HOR_RES && s_live_height == LV_VER_RES &&
                            lv_obj_get_style_height(s_tab_nav, LV_PART_MAIN) == nav_h;
    if (!reuse_tabs || previous_tab != st.settings.reader_tab ||
        s_live_settings_page != st.settings.reader_settings_page) {
        s_settings_body_height = 0;
    }
    ClearSettingsSheetWidgetRefs();
    if (reuse_tabs) {
        for (int i = static_cast<int>(lv_obj_get_child_count(sheet)) - 1; i >= 0; --i) {
            auto* child = lv_obj_get_child(sheet, i);
            if (child != s_tab_nav) {
                lv_obj_delete(child);
            }
        }
    } else {
        lv_obj_clean(sheet);
        lv_obj_remove_style_all(sheet);
        lv_obj_set_style_bg_color(sheet, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(sheet, 0, 0);
        lv_obj_set_style_border_width(sheet, kReadingCardBorderWidth, 0);
        lv_obj_set_style_border_color(sheet, UiColorForeground(), 0);
        lv_obj_set_style_border_post(sheet, true, 0);
        Book_DisableScroll(sheet);
        lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    }
    if (v17_style) {
        lv_obj_set_style_radius(sheet, kV17SheetRadius, 0);
        lv_obj_set_style_clip_corner(sheet, true, 0);
        lv_obj_set_style_border_width(sheet, 2, 0);
        lv_obj_set_style_border_side(sheet, LV_BORDER_SIDE_FULL, 0);
    } else {
        lv_obj_set_style_radius(sheet, 0, 0);
        lv_obj_set_style_clip_corner(sheet, false, 0);
        lv_obj_set_style_border_width(sheet, kReadingCardBorderWidth, 0);
    }
    s_sheet_bindings.reserve(40);
    st.settings.reader_sheet_cover.Reset();
    ResizeReadingBottomSheet();
    lv_obj_update_layout(sheet);
    const int sheet_width = lv_obj_get_content_width(sheet);
    const bool duration = st.settings.reader_tab == kDurationTab;
    const int header_h = ReadingSheetTabHeaderHeight();
    if (!duration) {
        auto* header = SheetBox(sheet, sheet_width, header_h);
        const char* titles[] = {LangString_BOOK_TOC, LangString_BOOK_FONT_SELECT, LangString_BOOK_AUDIOBOOK,
                                LangString_BOOK_BOOKMARKS, LangString_BOOK_READING_SETTINGS};
        char font_selection[32];
        const bool tap_pick = st.settings.reader_tab == kTabSettings &&
                              st.settings.reader_settings_page == kSettingsTapZones && TapZonePickOpen();
        const bool voice_picker = st.settings.reader_tab == kTabAudiobook && st.settings.audiobook_voice_picker;
        const bool custom_timer_picker =
            st.settings.reader_tab == kTabAudiobook && st.settings.audiobook_custom_timer_picker;
        const char* header_title = tap_pick ? LangString_BOOK_TAP_ZONES_PICK
                                   : voice_picker         ? LangString_BOOK_AUDIOBOOK_SELECT_VOICE
                                   : custom_timer_picker  ? LangString_BOOK_CUSTOM
                                   : st.settings.reader_tab == kTabSettings
                                       ? SettingsPageTitle(st.settings.reader_settings_page)
                                       : titles[st.settings.reader_tab];
        if (st.settings.reader_tab == 1 && st.settings.font_multi) {
            std::snprintf(font_selection, sizeof(font_selection), LangString_BOOK_SELECTED_FMT, FontSelectedCount());
            header_title = font_selection;
        }
        if (v17_style && st.settings.reader_tab == kTabBookmark && st.settings.bookmark_multi) {
            std::snprintf(font_selection, sizeof(font_selection), LangString_BOOK_SELECTED_ITEMS_FMT,
                          static_cast<unsigned>(st.settings.bookmark_selected.size()));
            header_title = font_selection;
        }
        lv_event_cb_t reset = nullptr;
        if ((st.settings.reader_tab == 1 && !st.settings.font_multi) ||
            (st.settings.reader_tab == kTabAudiobook && !voice_picker && !custom_timer_picker) ||
            (st.settings.reader_tab == kTabSettings && st.settings.reader_settings_page == kSettingsHome)) {
            reset = SettingsReset;
        } else if (st.settings.reader_tab == kTabSettings && st.settings.reader_settings_page == kSettingsTapZones &&
                   !tap_pick) {
            reset = OnTapZoneReset;
        }
        BuildReadingSheetHeader(header, header_title, SettingsBack,
                                (st.settings.reader_tab == kTabSettings &&
                                 st.settings.reader_settings_page != kSettingsHome) ||
                                    voice_picker || custom_timer_picker,
                                reset);
        if (v17_style && st.settings.reader_tab == kTabBookmark && !st.settings.bookmark_multi) {
            V17HeaderTextButton(header, LangString_COMMON_MULTI_SELECT, SheetBookmarkMultiEnter, 0);
            const bool has_current = st.reader.session && st.reader.session->CurrentPageBookmarkId() != 0;
            const char* add_text = has_current ? LangString_BOOK_BOOKMARK_REMOVE : LangString_BOOK_BOOKMARK_ADD;
            const int multi_w = std::max<int>(
                40, static_cast<int>(ScreenMeasureTextWidth(UiFont(UiFontRole::Caption), LangString_COMMON_MULTI_SELECT)) + 8);
            V17HeaderTextButton(header, add_text, SheetBookmarkAddCurrent, 0, 18 + multi_w + 10);
        }
    }
    lv_obj_update_layout(sheet);
    auto* body = SheetBox(sheet, sheet_width, std::max<int>(1, lv_obj_get_content_height(sheet) - header_h - nav_h));
    st.settings.reader_sheet_body = body;
    lv_obj_set_pos(body, 0, header_h);
    lv_obj_set_style_pad_hor(body, UiSx(16), 0);
    if (v17_style) {
        lv_obj_set_style_pad_all(body, 0, 0);
        const bool settings_tab = st.settings.reader_tab == kTabSettings;
        const bool audiobook_flex =
            st.settings.reader_tab == kTabAudiobook && !st.settings.audiobook_voice_picker;
        if (settings_tab || audiobook_flex) {
            const bool home = settings_tab && st.settings.reader_settings_page == kSettingsHome;
            lv_obj_set_style_pad_top(body, home ? 0 : kV17PadY, 0);
            lv_obj_set_style_pad_bottom(body, kV17PadY, 0);
            lv_obj_set_style_pad_left(body, kV17PadX, 0);
            lv_obj_set_style_pad_right(body, kV17PadX, 0);
        }
    } else {
        lv_obj_set_style_pad_ver(body, ReadingSheetBodyPadding(), 0);
    }
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 0, 0);
    if (st.settings.reader_tab == kDurationTab) {
        ConfigureSheetScroll(body);
    }
    if (duration) {
        lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
    }
    lv_obj_update_layout(body);
    if (st.settings.reader_tab == 0) {
        BuildSheetToc(body);
    } else if (st.settings.reader_tab == 1) {
        BuildSheetFonts(body);
    } else if (st.settings.reader_tab == kDurationTab) {
        BuildSheetDuration(body);
    } else if (st.settings.reader_tab == kTabAudiobook) {
        const int available = std::max<int>(1, lv_obj_get_content_height(sheet) - header_h - nav_h);
        lv_obj_set_height(body, available);
        if (st.settings.audiobook_voice_picker) {
            BuildSheetAudiobookVoices(body);
        } else if (st.settings.audiobook_custom_timer_picker) {
            BuildSheetAudiobookCustomTimer(body);
        } else {
            BuildSheetAudiobook(body);
        }
    } else if (st.settings.reader_tab == kTabBookmark) {
        BuildSheetBookmarks(body);
    } else {
        BuildSheetSettings(body);
        lv_obj_set_height(body, LV_SIZE_CONTENT);
        lv_obj_update_layout(body);
        s_settings_body_height = lv_obj_get_height(body);
        ResizeReadingBottomSheet();
        lv_obj_update_layout(sheet);
        const int available = std::max<int>(1, lv_obj_get_content_height(sheet) - header_h - nav_h);
        lv_obj_set_height(body, available);
        if (s_settings_body_height <= available) {
            Book_DisableScroll(body);
            lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
        }
    }
    auto* nav = s_tab_nav;
    if (!reuse_tabs) {
        nav = SheetBox(sheet, sheet_width, nav_h);
        lv_obj_align(nav, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_border_side(nav, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(nav, kReadingCardBorderWidth, 0);
        lv_obj_set_style_border_color(nav, UiColorForeground(), 0);
    }
    const int bottom_gap = LV_HOR_RES > LV_VER_RES ? 8 : UiSy(10); // 导航控件与内容区底边的间距
    const int label_height =
        std::max<int>(Book_ItemFont()->line_height, UiFont(UiFontRole::TitleEmphasis)->line_height);
    if (reuse_tabs) {
        UpdateReadingSheetTabSelection(previous_tab, st.settings.reader_tab, sheet_width / kNavTabCount - UiSx(8),
                                       label_height);
    } else if (bookmark_multi) {
        const lv_event_cb_t callbacks[3] = {BookmarkActionEvent, BookmarkActionEvent, BookmarkActionEvent};
        const intptr_t values[3] = {kBookmarkCancel, kBookmarkAll, kBookmarkRemove};
        BuildV17MultiBar(nav, nav_h, callbacks, values, !st.settings.bookmark_selected.empty());
    } else if (font_multi) {
        const bool ttf_multi = st.ttf.ttf_multi;
        const lv_event_cb_t callbacks[3] = {ttf_multi ? OnTtfMultiCancel : OnFontMultiCancel,
                                           ttf_multi ? OnTtfMultiSelectAll : OnFontMultiSelectAll,
                                           ttf_multi ? OnTtfMultiRemove : OnFontMultiRemove};
        const intptr_t values[3] = {0, 0, 0};
        BuildV17MultiBar(nav, nav_h, callbacks, values,
                         (ttf_multi ? TtfSelectedCount() : FontSelectedCount()) > 0 && (ttf_multi || !ReaderWorkersBusy()));
    } else {
        s_tab_nav = nav;
        lv_obj_add_event_cb(
            nav,
            [](lv_event_t* event) {
                if (lv_event_get_target(event) == s_tab_nav) {
                    s_tab_nav = s_tab_selection = nullptr;
                }
            },
            LV_EVENT_DELETE, nullptr);
        const char* tabs[] = {LangString_BOOK_TOC, LangString_BOOK_FONT_TITLE, LangString_BOOK_AUDIOBOOK,
                              LangString_BOOK_BOOKMARKS, LangString_HOME_APP_SETTINGS};
        const lv_image_dsc_t* icons[] = {SheetTocIcon(), SheetFontIcon(), SheetAudiobookIcon(), SheetBookmarkNavIcon(),
                                         SheetSettingsIcon()};
        const int padding = LV_HOR_RES > LV_VER_RES ? 4 : UiSy(8);
        const int icon_edge =
            std::max(1, std::min<int>({32, sheet_width / kNavTabCount - 2 * padding,
                                      nav_h - bottom_gap - 2 - label_height - UiSy(4) - 2 * padding}));
        for (int i = 0; i < kNavTabCount; ++i) {
            auto* btn = SheetBox(nav, sheet_width / kNavTabCount, nav_h - bottom_gap - 2);
            lv_obj_set_pos(btn, i * sheet_width / kNavTabCount, 1);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
            HapticAttachClick(btn);
            lv_obj_add_event_cb(btn, SheetTabEvent, LV_EVENT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(i)));
            auto* icon = lv_image_create(btn);
            lv_image_set_src(icon, icons[i]);
            lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
            lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
            const int scale = std::min(256, icon_edge * 256 / 32);
            lv_image_set_scale(icon, std::max(1, scale));
            lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, padding);
            auto* label = SheetLabel(
                btn, tabs[i], UiFont(st.settings.reader_tab == i ? UiFontRole::TitleEmphasis : UiFontRole::Body));
            ScreenFitLabel(label, sheet_width / kNavTabCount - UiSx(8), label_height,
                           lv_obj_get_style_text_font(label, LV_PART_MAIN));
            lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -padding);
        }
        auto* selected = lv_obj_get_child(nav, duration ? 0 : st.settings.reader_tab);
        s_tab_selection = SheetBox(selected, std::min<int>(UiSx(44), sheet_width / kNavTabCount), UiSy(2));
        lv_obj_set_style_bg_color(s_tab_selection, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(s_tab_selection, LV_OPA_COVER, 0);
        lv_obj_align(s_tab_selection, LV_ALIGN_BOTTOM_MID, 0, 0);
        if (duration) {
            lv_obj_add_flag(s_tab_selection, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_update_layout(body);
    if (st.settings.reader_sheet_scroll && !v17_style) {
        const int offset = st.settings.reader_scroll[st.settings.reader_tab];
        lv_obj_scroll_to_y(st.settings.reader_sheet_scroll, offset, LV_ANIM_OFF);
    }
    s_live_body = body;
    s_live_tab = st.settings.reader_tab;
    s_live_width = LV_HOR_RES;
    s_live_height = LV_VER_RES;
    s_live_settings_page = st.settings.reader_settings_page;
    if (st.ttf.ttf_mode != BookUiState::TtfMode::kNone) {
        TtfEnsurePanel();
    }
    if (st.reader.read_chrome == BookUiState::ReadChrome::kSettings) {
        SetReadStatusVisible(true);
    }
}

bool DeferComicTextSetting() {
    if (!ReaderPageImagesHint()) {
        return false;
    }
    ScreenShowToast(LangString_BOOK_COMIC_SETTING_SAVED);
    return true;
}

void RebuildSettingsSheet() {
    if (Book_State().reader.standby_paused) {
        return;
    }
    BuildReadingBottomSheet();
}

void ResizeReadingBottomSheet() {
    auto& st = Book_State();
    auto* sheet = st.settings.settings_sheet;
    if (!sheet || !lv_obj_is_valid(sheet)) {
        return;
    }
    const bool compact = st.settings.reader_tab == kDurationTab;
    const bool full = st.settings.reader_tab == 0 || st.settings.reader_tab == kTabBookmark;
    const bool settings_home = st.settings.reader_tab == kTabSettings && st.settings.reader_settings_page == kSettingsHome;
    const bool v17 = SheetUsesV17();
    const int header_h = ReadingSheetTabHeaderHeight();
    const int nav_h = ReadingSheetNavReserve();
    int desired;
    if (v17 && st.settings.reader_tab != kTabSettings) {
        // v17 五标签页：sheet 顶边随内容自适应（与原型 _sheet_top 同一语义）
        desired = header_h + V17SheetContentHeight() + 2 * kV17PadY + nav_h + 2 * kReadingCardBorderWidth;
    } else {
        desired = compact ? ReadingSummaryHeight() + ReadingProgressControlsHeight() + 2 * ReadingSheetBodyPadding() +
                                    nav_h + 2 * kReadingCardBorderWidth
                  : full  ? LV_VER_RES
                  : st.settings.reader_tab == kTabSettings
                      ? header_h + (s_settings_body_height > 0 ? s_settings_body_height : LV_VER_RES) + nav_h +
                            2 * kReadingCardBorderWidth
                      : UiSy(430);
        // 阅读设置首页固定顶边 360（v13，上方露出正文预览）
        if (settings_home) {
            desired = LV_VER_RES - kFontSheetTop;
        }
    }
    const int limit = v17 ? LV_VER_RES
                      : compact ? LV_VER_RES * 3 / 5
                      : full || st.settings.reader_tab == 1 || st.settings.reader_tab == kTabAudiobook
                          ? LV_VER_RES
                          : LV_VER_RES - (st.reader.status_h > 0 ? st.reader.status_h : 40);
    const int status_h = st.reader.status_h > 0 ? st.reader.status_h : 40;
    const int available = std::max<int>(1, LV_VER_RES - status_h);
    const int height = std::min<int>(desired, std::min(limit, available));
    const int width = std::max<int>(1, LV_HOR_RES - 2 * kReadingCardSideInset);
    if (lv_obj_get_style_width(sheet, LV_PART_MAIN) != width || lv_obj_get_style_height(sheet, LV_PART_MAIN) != height) {
        lv_obj_set_size(sheet, width, height);
    }
    const auto border = v17 ? LV_BORDER_SIDE_FULL
                            : (height == available || st.settings.reader_tab == 1 || settings_home) ? LV_BORDER_SIDE_NONE
                                                                                                   : LV_BORDER_SIDE_TOP;
    if (lv_obj_get_style_border_side(sheet, LV_PART_MAIN) != border) {
        lv_obj_set_style_border_side(sheet, border, 0);
    }
    if (lv_obj_get_style_align(sheet, LV_PART_MAIN) != LV_ALIGN_BOTTOM_MID) {
        lv_obj_align(sheet, LV_ALIGN_BOTTOM_MID, 0, 0);
    }
}

void SelectReadingSheetTab(int tab) {
    if (tab < 0 || tab >= kNavTabCount) {
        return;
    }
    const auto& settings = Book_State().settings;
    if (tab != 1 && !(tab == kTabSettings && settings.reader_settings_page != kSettingsHome) &&
        !(tab == kTabAudiobook && (settings.audiobook_voice_picker || settings.audiobook_custom_timer_picker)) &&
        tab == settings.reader_tab && s_live_tab == tab && s_live_body &&
        s_live_body == settings.reader_sheet_body && lv_obj_is_valid(s_live_body) && s_live_width == LV_HOR_RES &&
        s_live_height == LV_VER_RES) {
        return;
    }
    if (!Book_State().reader.standby_paused && settings.settings_sheet && lv_obj_is_visible(settings.settings_sheet)) {
        EpdRequestContentChange();
    }
    if (tab != kTabBookmark) {
        ResetBookmarkSelection();
    }
    TtfPanelClose();
    Book_State().tap.tap_zone_pick_cell = -1;
    Book_State().settings.reader_tab = tab;
    // 再次点听书/切走其他页签时回到听书首页，与设置子页点当前页签回首页一致。
    const bool close_voice_picker = Book_State().settings.audiobook_voice_picker;
    Book_State().settings.audiobook_voice_picker = false;
    Book_State().settings.audiobook_custom_timer_picker = false;
    s_v17_toc_page = -1;
    s_v17_voice_page = -1;
    s_voice_preview_index = -1;
    if (tab == kTabBookmark) {
        s_v17_bookmark_page = 0;
    }
    if (close_voice_picker) {
        BookAudiobookOnVoicePickerClosed();
    }
    if (tab == kTabSettings) {
        Book_State().settings.reader_settings_page = kSettingsHome;
    }
    if (tab == 1) {
        StartReadFontScan(true);
    } else {
        CancelReadFontScan();
    }
    if (tab == 0 || tab == 1) {
        Book_State().settings.reader_scroll[tab] = -1;
    }
    RebuildSettingsSheet();
}

bool CancelBookmarkMultiSelection() {
    if (!Book_State().settings.bookmark_multi) {
        return false;
    }
    ResetBookmarkSelection();
    RequestSettingsSheetPaint();
    return true;
}

void ResetBookmarkSelection() {
    Book_State().settings.bookmark_multi = false;
    Book_State().settings.bookmark_selected.clear();
}

bool BookmarkMessageVisible() {
    return s_bookmark_message != nullptr;
}

bool CloseBookmarkMessage() {
    if (!s_bookmark_message) {
        return false;
    }
    auto* box = s_bookmark_message;
    s_bookmark_message = nullptr;
    lv_msgbox_close(box);
    return true;
}

lv_obj_t* MakeSheetIconBtn(lv_obj_t* parent, const char* txt, lv_event_cb_t cb, bool enabled) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, kSheetIconBtn, kSheetIconBtn);
    lv_obj_set_style_bg_color(btn, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, kSheetBorderW, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_radius(btn, kSheetIconBtn / 2, 0);
    Book_DisableScroll(btn);
    // 始终挂事件，原地 SetSheetBtnEnabled 切换可点态（勿依赖重建）
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(btn, [](lv_event_t* ev) { lv_event_stop_bubbling(ev); }, LV_EVENT_CLICKED, nullptr);
    SetSheetBtnEnabled(btn, enabled);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, Book_ListFont(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

static void ApplyInformationGeometry(const lv_area_t& previous_area) {
    RequestSettingsSheetPaint();
    SyncFooterClockTimer();
    const auto area = ReadContentArea();
    if (area.y1 != previous_area.y1 || area.y2 != previous_area.y2) {
        if (Book_State().reader.layout_debounce_timer != nullptr) {
            FlushLayoutDebounce();
        } else {
            ApplyReaderLayoutLive(false);
        }
        return;
    }
    ApplyReaderChromeSize();
    UpdateReadFooter();
}

static void OnSheetFooterLayout(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    const int layout = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (layout == kBookReaderFooterCustom) {
        Book_State().settings.reader_settings_page = kSettingsFooterCustom;
        Book_State().settings.reader_scroll[kTabSettings] = 0;
        s_custom_footer_draft = BookReaderPrefsFooterPositions();
        s_custom_footer_selected = -1;
        RebuildSettingsSheet();
        return;
    }
    if (layout == BookReaderPrefsFooterLayout()) {
        return;
    }
    const auto area = ReadContentArea();
    BookReaderPrefsSetFooterLayout(layout);
    ApplyInformationGeometry(area);
}

void OnSheetFooterBitToggle(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int bit = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    const auto area = ReadContentArea();
    BookReaderPrefsToggleFooterBit(bit);
    ApplyInformationGeometry(area);
}

void OnSheetUnderlineMode(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (mode < 0 || mode >= kBookReaderUnderlineModeCount) {
        return;
    }
    const int current = BookReaderPrefsUnderlineMode();
    const int next = mode;
    if (next == current) {
        return;
    }
    BookReaderPrefsSetUnderlineMode(next);
    RequestSettingsSheetPaint();
    if (DeferComicTextSetting()) {
        return;
    }
    CancelReaderPageWork();
    RequestRenderReaderPage();
}

void OnSheetOrientMode(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    if (Book_State().reader.opening.load()) {
        return;
    }
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (mode < kBookReaderOrientAuto || mode >= kBookReaderOrientCount) {
        return;
    }
    if (BookReaderPrefsOrient() == mode) {
        return;
    }
    BookReaderPrefsSetOrient(mode);
    SyncReaderAutoOrient();
    if (mode == kBookReaderOrientAuto || mode == DisplayUiGetOrient()) {
        RequestSettingsSheetPaint();
    } else {
        ApplyReaderOrient(mode);
    }
}

int ReadingSheetNavReserve() {
    return SheetNavHeight() + 4;
}

bool RefreshReadingSheetInPlace() {
    auto& st = Book_State();
    if (!s_live_body || s_live_body != st.settings.reader_sheet_body || !lv_obj_is_valid(s_live_body) ||
        s_live_tab != st.settings.reader_tab || s_live_width != LV_HOR_RES || s_live_height != LV_VER_RES) {
        return false;
    }
    if (s_live_tab == kTabSettings && s_live_settings_page != st.settings.reader_settings_page) {
        return false;
    }
    if (NumericAdjustmentActive()) {
        s_numeric_refresh_pending = true;
        return true;
    }
    if (SheetUsesV17()) {
        if (s_live_tab == 1) {
            return RefreshSheetFontControls();
        }
        if (s_live_tab == 0) {
            auto& session = st.reader.session;
            if (!session || !s_v17_toc_card || !lv_obj_is_valid(s_v17_toc_card) ||
                session->TocCount() != s_v17_toc_live_count ||
                session->TocStartsAfterFirstPage() != s_v17_toc_live_home) {
                return false;
            }
            return true;  // 目录翻页已就地更新章节行，不重建整页（封面保持不动）
        }
        // 其余 v17 标签页统一整页重建（即时反馈由 coalesce 保证）
        return false;
    }
    if (s_live_tab != kDurationTab && s_live_tab != kTabSettings) {
        return false;
    }
    RefreshSwitchRows();
    for (auto& row : s_numeric_rows) {
        if (row.option >= static_cast<int>(BookTextOption::MarginTop) &&
            row.option <= static_cast<int>(BookTextOption::MarginRight)) {
            row.option = static_cast<int>(s_margin_option);
        }
        if (row.option < static_cast<int>(BookTextOption::Count)) {
            row.value = TextValue(static_cast<BookTextOption>(row.option));
        }
        UpdateNumericValue(row);
        UpdateNumericBounds(row);
    }
    for (const auto& binding : s_sheet_bindings) {
        int selected = -1;
        if (binding.event == OnSheetOrientMode) {
            selected = BookReaderPrefsOrient();
        } else if (binding.event == SheetAutoTurnToggle) {
            selected = BookReaderPrefsAutoTurn() ? 1 : 0;
        } else if (binding.event == SheetWritingMode) {
            selected = BookReaderPrefsWritingMode();
        } else if (binding.event == SheetTextDirection) {
            selected = BookReaderPrefsTextDirection();
        } else if (binding.event == SheetPageTurn) {
            selected = BookReaderPrefsPageTurn();
        } else if (binding.event == SheetBackground) {
            selected = BookReaderPrefsBackground();
        } else if (binding.event == SheetAntialias) {
            selected = BookReaderPrefsAntialias();
        } else if (binding.event == OnSheetFooterBitToggle) {
            selected = BookReaderPrefsFooterMask();
        } else if (binding.event == OnSheetFooterLayout) {
            selected = BookReaderPrefsFooterLayout();
        } else if (binding.event == OnSheetUnderlineMode) {
            selected = BookReaderPrefsUnderlineMode();
        } else if (binding.event == OnMarginSide) {
            selected = static_cast<int>(s_margin_option);
        } else if (binding.event == TextChoice) {
            selected =
                binding.value >= 10 ? 10 + TextValue(BookTextOption::AaStrength) : TextValue(BookTextOption::Indent);
        } else {
            continue;
        }
        SetLiveSheetButton(binding.button, binding.mask ? (selected & binding.value) != 0 : selected == binding.value);
    }
    if (st.reader.session && s_bookmark_button) {
        const bool ready = SheetNavigationReady();
        const bool active = ready && st.reader.session->CurrentPageBookmarkId() != 0;
        SetLiveSheetButton(s_bookmark_button, active);
        lv_obj_set_style_image_recolor(s_bookmark_icon, active ? UiColorBackground() : UiColorForeground(), 0);
        SetSheetBtnEnabled(s_bookmark_button, ready && st.reader.session->BookmarkStore().Error().empty());
    }
    if (st.reader.session && s_duration_value) {
        auto& session = *st.reader.session;
        const uint32_t seconds = session.ReadingSeconds();
        char value[64];
        std::snprintf(value, sizeof(value), LangString_BOOK_DURATION_HM_FMT, seconds / 3600, seconds % 3600 / 60);
        lv_label_set_text(s_duration_value, value);
        std::snprintf(value, sizeof(value), "%.2f%%", session.ReadingProgressX10() / 10.0);
        lv_label_set_text(s_progress_value, value);
        if (s_progress_slider) {
            lv_slider_set_value(s_progress_slider, session.ReadingProgressX10(), LV_ANIM_OFF);
            const bool ready = SheetNavigationReady();
            SetSheetBtnEnabled(s_chapter_prev, ready && (session.IsPageImagesMode() ? session.HasPrevPage()
                                                                                    : session.CurrentTocIndex() > 0));
            SetSheetBtnEnabled(s_chapter_next, ready && (session.IsPageImagesMode()
                                                             ? session.HasNextPage()
                                                             : session.CurrentTocIndex() + 1 < session.TocCount()));
            if (ready) {
                lv_obj_remove_state(s_progress_slider, LV_STATE_DISABLED);
            } else {
                lv_obj_add_state(s_progress_slider, LV_STATE_DISABLED);
            }
        }
    }
    return true;
}

void ResetReadingSheetLiveRefs() {
    s_numeric_refresh_pending = false;
    for (auto& row : s_numeric_rows) {
        CommitNumeric(row);
    }
    if (s_font_size.active) {
        s_font_size.active = false;
        CommitFontSize();
    }
    s_font_size = {};
    s_font_list_multi = false;
    s_font_header_title = nullptr;
    s_font_card = nullptr;
    s_font_built_page = -1;
    s_font_built_rows = 0;
    s_font_built_slots = 0;
    s_voice_catalog.reset();
    // 注意：分页页码/预览状态不得在此清空——本函数在每次重建前都会被调用
    s_v17_toc_card = nullptr;
    s_v17_toc_card_w = 0;
    s_v17_toc_live_count = -1;
    s_numeric_rows.clear();
    s_switch_rows.clear();
    s_sheet_bindings.clear();
    s_live_body = nullptr;
    s_live_tab = -1;
    s_live_font_revision = 0;
    s_bookmark_button = s_bookmark_icon = s_duration_value = s_progress_value = s_progress_slider = s_chapter_prev =
        s_chapter_next = nullptr;
}

int ReadingSheetHeaderHeight() {
    return std::min<int>(std::max<int>(UiSy(56), Book_ItemFont()->line_height + UiSy(20)), LV_VER_RES / 8);
}

static lv_obj_t* CreateReadingResetButton(lv_obj_t* header, lv_event_cb_t event) {
    // v17 全部标签页：恢复默认改为纯文字 25px（无描边/底色），右缘对齐内容列
    const bool plain = SheetUsesV17();
    const lv_font_t* font = plain ? UiFont(UiFontRole::Caption) : Book_ItemFont();
    lv_point_t text_size;
    lv_text_get_size(&text_size, LangString_BOOK_TAP_ZONES_RESET, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    // 贴合文字：小圆角 + 紧凑宽高，避免全圆角胶囊两侧虚空显得偏宽。
    const int btn_h = std::max<int>(UiSy(28), static_cast<int>(text_size.y) + UiSy(6));
    const int width = static_cast<int>(text_size.x) + UiSx(8);
    auto* reset = SheetButton(header, LangString_BOOK_TAP_ZONES_RESET, width, btn_h, event);
    lv_obj_set_style_radius(reset, UiSx(6), 0);
    auto* reset_label = lv_obj_get_child(reset, 0);
    lv_obj_set_style_text_font(reset_label, font, 0);
    ScreenFitLabel(reset_label, std::max(1, width - 4), btn_h - 4, font);
    lv_obj_center(reset_label);
    if (plain) {
        lv_obj_set_style_border_width(reset, 0, 0);
        lv_obj_set_style_bg_opa(reset, LV_OPA_TRANSP, 0);
        lv_obj_set_width(reset, width + UiSx(4));
        lv_obj_align(reset, LV_ALIGN_RIGHT_MID, -18, 0);
    } else {
        lv_obj_align(reset, LV_ALIGN_RIGHT_MID, -UiSx(12), 0);
    }
    return reset;
}

bool BookAudiobookVoicePickerOpen() {
    return Book_State().settings.audiobook_voice_picker;
}

void BookAudiobookCloseVoicePicker() {
    auto& st = Book_State();
    if (!st.settings.audiobook_voice_picker) {
        return;
    }
    st.settings.audiobook_voice_picker = false;
    s_v17_voice_page = -1;
    s_voice_preview_index = -1;
    BookAudiobookOnVoicePickerClosed();
    RebuildSettingsSheet();
}

bool BookAudiobookCustomTimerPickerOpen() {
    return Book_State().settings.audiobook_custom_timer_picker;
}

void BookAudiobookCloseCustomTimerPicker() {
    auto& st = Book_State();
    if (!st.settings.audiobook_custom_timer_picker) {
        return;
    }
    st.settings.audiobook_custom_timer_picker = false;
    RebuildSettingsSheet();
}

void BuildReadingSheetHeader(lv_obj_t* header, const char* header_title, lv_event_cb_t back_event, bool back_arrow,
                             lv_event_cb_t reset_event) {
    const int header_h = lv_obj_get_height(header) > 0 ? lv_obj_get_height(header) : ReadingSheetHeaderHeight();
    const int title_x = UiSx(56);
    auto* reset = reset_event ? CreateReadingResetButton(header, reset_event) : nullptr;
    if (SheetUsesV17()) {
        // v17 顶栏：白底 2px 黑框圆形返回钮 + 居中 30px 粗体标题（恢复默认仍为右侧纯文字）
        auto* close = SheetBox(header, 56, 56);
        lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(close, 2, 0);
        lv_obj_set_style_border_color(close, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(close, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(close, LV_OPA_COVER, 0);
        lv_obj_add_flag(close, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(close, 8);
        HapticAttachClick(close);
        if (back_event) {
            lv_obj_add_event_cb(close, back_event, LV_EVENT_CLICKED, nullptr);
        }
        lv_obj_align(close, LV_ALIGN_LEFT_MID, 18, 0);  // sheet 内容原点全局 x=6 → 圆形钮全局 x=24
        static const lv_point_precise_t kBackPoints[] = {{29, 16}, {23, 26}, {29, 36}};
        auto* back = lv_line_create(close);
        lv_line_set_points(back, kBackPoints, 3);
        lv_obj_set_style_line_width(back, 3, 0);
        lv_obj_set_style_line_color(back, UiColorForeground(), 0);
        lv_obj_set_style_line_rounded(back, true, 0);
        lv_obj_clear_flag(back, LV_OBJ_FLAG_CLICKABLE);
        auto* title = SheetLabel(header, header_title, UiFont(UiFontRole::TitleEmphasis));
        lv_obj_set_width(title, lv_obj_get_content_width(header));
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(title, LV_ALIGN_LEFT_MID, 0, 0);
        return;
    }
    lv_obj_update_layout(header);
    const int right_reserve = reset ? lv_obj_get_style_width(reset, LV_PART_MAIN) + UiSx(24) : UiSx(12);
    const int title_width = std::max<int>(1, lv_obj_get_content_width(header) - title_x - right_reserve - 1);
    const auto* title_font = UiFont(UiFontRole::TitleEmphasis);
    auto* title = SheetLabel(header, header_title, title_font);
    ScreenFitLabel(title, title_width, header_h, title_font);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, title_x, 0);
    if (Book_State().settings.reader_tab == 1) {
        s_font_header_title = title;
    }
    auto* close = SheetButton(header, "", UiSx(44), header_h - 8, back_event);
    lv_obj_set_style_border_width(close, 0, 0);
    lv_obj_align(close, LV_ALIGN_LEFT_MID, UiSx(8), 0);
    // Draw a fixed-size chevron: its size does not depend on the default icon font.
    static const lv_point_precise_t down_points[] = {{0, 0}, {12, 10}, {24, 0}};
    auto* down = lv_line_create(close);
    static const lv_point_precise_t back_points[] = {{12, 0}, {0, 10}, {12, 20}};
    lv_line_set_points(down, back_arrow ? back_points : down_points, 3);
    lv_obj_set_style_line_width(down, 4, 0);
    lv_obj_set_style_line_color(down, UiColorForeground(), 0);
    lv_obj_set_style_line_rounded(down, true, 0);
    lv_obj_clear_flag(down, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(down);
}
