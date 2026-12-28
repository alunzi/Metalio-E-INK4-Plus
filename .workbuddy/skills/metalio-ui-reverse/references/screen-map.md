# 界面源码入口索引

## 通用基础设施

| 关注点 | 文件 | 说明 |
|---|---|---|
| 屏幕尺寸与内缩 | `main/boards/metalio-e-ink4-plus/config.h` | `DISPLAY_WIDTH=684`、`DISPLAY_HEIGHT=1216`、四边 inset 2 |
| 缩放公式 | `main/ui/common/drawing/ui_scale.h` | `UiSx(n)` 按宽、`UiSy(n)` 按高，基准 480×800 |
| 主题配色 | `main/ui/common/drawing/ui_theme.h` | `UiColorForeground()` 正文/边框，`UiColorBackground()` 背景 |
| 状态栏 | `main/ui/common/widgets/screen_common.cc` | `ScreenCreateStatusBar()`、`ScreenStatusBarHeight()` |
| 页头与列表边距 | `main/ui/common/widgets/screen_layout.h` | `kScreenListHeaderH`、`kScreenListContentTop`、`kScreenListFooterH` |
| 阅读主题分页栏 | `main/ui/home/reading/reading_nav.h/.cc` | `ReadingSetupPager()`、`ReadingUpdatePager()`、`kReadingPagerHeight` |
| 字体角色 | `main/ui/common/drawing/font/ui_fonts.h/.cc` | `UiFont(UiFontRole)`，字号由 `GetUiResourceProfile()` 决定 |

## 界面索引

| 界面 | 入口文件与函数 | 关键子文件 |
|---|---|---|
| 桌面首页 | `main/ui/home/home_screen.cc` `HomeScreen::Create()` (796) | 应用网格、快捷卡片 |
| 阅读应用首页（主页点「阅读」进入） | `main/ui/apps/book/book_screen.cc` `BookScreen::Create()` (77) → `main/ui/apps/book/shelf/book_home.cc` `RenderReadingHome()` (59) | 继续阅读黑卡 + 本周柱状图 + 最近阅读双封面 + 我的书架按钮；封面圆角 `cover/book_cover_style.cc` |
| 阅读主题系统首页 | `main/ui/home/reading/home_reading.cc` `HomeReadingBuild()` (597) / `PollBooks()` | 当前书大卡 + 书架缩略 + 底部四图标导航 `reading_nav.cc` |
| 书架 | `main/ui/apps/book/shelf/book_bookshelf.cc` (278) | 网格/列表双布局，阅读主题切换 `reading_layout` |
| 阅读正文 | `main/ui/apps/book/reader/book_reader_body.cc`、`main/ui/apps/book/book_screen.cc` | 排版与翻页缓冲 |
| 壁纸列表 / 预览 | `main/ui/apps/wallpaper/wallpaper_screen.cc` `Create()` (250) / `CreateForReading()` (339) | `wallpaper_list.cc` `BuildListBody()`、`wallpaper_preview.cc` |
| 文件管理 | `main/ui/apps/files/files_screen.cc` `Create()` (1358) | 目录页、多选栏 |
| 设置 | `main/ui/apps/settings/settings_screen.cc` `BuildTab()` (243) | `settings_keys.cc`、子页面目录 |
| 待机画面 | `main/ui/apps/standby/standby_screen.cc` `Create()` (130) | 全屏壁纸 + 时钟 |
| 应用商店 | `main/ui/apps/app_store/app_store_screen.cc` | 分类与列表 |
| AI 助手 | `main/ui/apps/assistant/assistant_screen.cc` | 对话与输入 |
| 百问 / 清单 | `main/ui/apps/workbuddy/workbuddy_screen.cc`、`checklist/checklist_screen.cc` | 卡片与分页 |
| 云端 / 电话 | `main/ui/apps/cloud/cloud_screen.cc`、`telephony/phone_screen.cc` | 状态与操作页 |

## 未收录界面定位

```bash
grep -rln "ScreenCreateStatusBar\|lv_obj_create(nullptr)" main/ui/
grep -n "lv_obj_set_size\|lv_obj_align\|lv_obj_set_style_pad\|constexpr lv_coord_t" <目标文件>
```

优先读取 `Create()` / `Build...Body()` 中的 `lv_obj_set_size`、`lv_obj_align`、`lv_obj_set_flex_flow`、`lv_obj_set_style_pad_*`、`lv_obj_set_style_radius`、`lv_obj_set_style_border_width`，再回溯到常量定义处。
