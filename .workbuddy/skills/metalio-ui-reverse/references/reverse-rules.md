# 源码 → 界面预览映射规则

## 坐标与换算

- 面板逻辑尺寸 `684×1216`，LVGL 内容区 `680×1212`（`DISPLAY_CONTENT_*`，四边 inset 2）。SVG 使用 `viewBox="0 0 684 1216"`，内容区从 `(2, 2)` 起；如用 `680×1212` viewBox 则说明已扣除 inset。
- 所有 `UiSx(n)` / `UiSy(n)` 必须先换算成实际像素：`UiSx(n) = (n * 680 + 240) / 480`（约 1.417n），`UiSy(n) = (n * 1212 + 400) / 800`（约 1.515n）。直接照抄 397 源值会偏小 30%~50%。
- `LV_HOR_RES` = 680、`LV_VER_RES` = 1212；`lv_obj_align(..., LV_ALIGN_TOP_MID, 0, top)` 的 `top` 相对父容器，累加父容器起点（通常 `status.height`）得到屏幕坐标。

## 颜色与字体

| 源码 | 预览 |
|---|---|
| `UiColorForeground()`（正文、边框、选中底色） | `var(--foreground)` |
| `UiColorBackground()`（背景、选中态反色文字） | `var(--background)` |
| `LV_OPA_TRANSP` | 不填充 |
| `UiColorSurface(rgb)` | 按 `lv_color_luminance > 127` 映射到背景或前景 |
| 壁纸 / 封面 / 二维码原图 | 用 `var(--foreground)` + `fill-opacity` 示意，标注「示意」 |
| 分隔线 / 弱边框 | `stroke="var(--foreground)"` + `stroke-opacity="0.35"` |

- 字体角色由 `UiFont(UiFontRole::Body / Caption / TitleEmphasis / ...)` 决定，具体字号来自 SD 字库资源 `GetUiResourceProfile()`；`fontpack_lvgl.cc:286` 中 `line_height = size + size / 5`，故 30px 常规字号 `line_height = 36`。静态不可知时按此近似并在假设中注明。SVG 文本使用 `font-family="var(--font-sans)"`。

## LVGL 控件映射

| LVGL | SVG / HTML |
|---|---|
| `lv_obj_create` + `lv_obj_set_size` + `lv_obj_set_style_radius` | `<rect x y width height rx>` |
| `lv_obj_set_style_border_width/color` | `stroke` 与 `stroke-width` |
| `lv_obj_set_style_pad_all` | 内缩内容区（常用 `clipPath` 裁切） |
| `lv_obj_set_style_bg_image_src` / `lv_image_create` | 几何示意 + `clipPath` |
| `lv_label_create` + `lv_label_set_text` | `<text>`，`text-anchor` 对应 `LV_TEXT_ALIGN_*` |
| `lv_obj_set_flex_flow(LV_FLEX_FLOW_ROW_WRAP)` | 按列数、`pad_column`、`pad_row` 计算网格坐标 |
| `lv_obj_set_style_radius(..., LV_RADIUS_CIRCLE)` | 胶囊/圆形：`rx = height / 2` |
| `lv_obj_align(..., LV_ALIGN_CENTER, dx, dy)` | 父容器中心加偏移 |
| `ReadingSetupPager` 四个箭头 | 四个按钮 + SVG path，位置见 `reading_nav.cc:104-120` |

## 主题分支（还原前必须确认）

- `UiThemeIsReading()` 为真：页头 `ScreenCreatePageHeader` + 返回键 + 标题 + 管理按钮；内容宽 `kScreenListContentWidth`；顶部 `kScreenListContentTop`；底栏 `kReadingListFooterHeight`（`kScreenListFooterH + kScreenListGap + kReadingPagerHeight`），含多选栏与四个翻页箭头。
- 为假（普通壁纸主题）：通常无页头；内容宽 `Wallpaper_ContentWidth() = LV_HOR_RES - 2 * kPad`；顶部 `kPad`；底栏 `kFooterH` 仅居中页码，无箭头。
- `UiThemeIsDark()` 只反转前景/背景，不改变几何布局；预览用语义变量天然兼容两种明暗模式。

## 屏外盖板虚拟键（真机对照常见误判）

- `boards/metalio-e-ink4-plus/config.h:86-90`：`TOUCH_VK_Y 1600`（远大于 `DISPLAY_HEIGHT 1216`），`TOUCH_VK_HOME_X 100`、`TOUCH_VK_PREV_X 200`、`TOUCH_VK_NEXT_X 300`。
- 真机底部橙色圆点 + 两个灰色胶囊属于**屏外盖板丝印/触摸区**，不是 LVGL 控件，源码中无任何绘制调用；`display_setup.cc:44-49` 仅注册触摸命中。预览中若与真机照片对照，可在 1216 以下单独画出并标注「非 LVGL 绘制」，不要误当作页面底栏改版对象。

## 阅读首页特有几何

- 入口分支：`book_screen.cc:80` 判断 `UiThemeIsReading()`；为真进 `CreateBookshelfScreen()`，为假才进 `RenderReadingHome()`（`book_home.cc:59`）。真机照片中「已阅读 47% / 本周阅读 / 我的书架」属于 `RenderReadingHome()`。
- 封面圆角：`book_cover_style.cc:48-75` 的 `GetCoverMask()` 仅裁右上/右下；`DrawBookCoverBorder()`（104-142）绘制左边框整高 + 右侧两条四分之一圆弧，边框 `kCoverFrameBorder = 4`。半径 `BookCoverCornerRadius(w, h) = min(max(10, w/6), min(w,h)/2 - 2)`（`book_cover_geometry.h:6`）；近期阅读 `305×405` 时 `r = 50`。**左侧直角、右侧圆角**，不是普通四角圆角矩形。
- 周柱状图：`book_home.cc:245-276`，绘图高度 `chart_height = min(UiSy(66), chart_bottom - chart_top)`，24 小时填满高度，`seconds > 0` 时 `bar_h = seconds * chart_height / 86400`（至少 1px），`seconds == 0` 时用 `EmptyWeekTexture()` 点阵基线（`min(UiSy(16), chart_height)`）。83.3 分钟仅约 5px 高，不可用示意高柱代替。

## 常见陷阱

1. `kGridFrameBorder = 2` 等边框值是为减轻 DU 残影设定的下限，改版预览时不要默认缩到 1px 而不提示风险。
2. `lv_obj_center` 的缩略图按 `Contain` 适配，可能上下留白；`Fill/Cover` 才裁切填满，需核对 `DecodeImageFileToL8` 的 `ThumbnailFit`。
3. 状态栏高度由运行时字体 `line_height + kStatusPadV * 2` 决定，静态还原取近似值并标注。
4. `lv_obj_set_width(..., LV_PCT(100))`、`LV_SIZE_CONTENT` 依赖文本测量，按文案估算并标注。
5. 图片、文件名、时间、电量、网络状态均属运行时内容，预览中一律标注「示意」，不得当作真实数据。

## 交付格式

展示预览后附两张清单：

- **参数来源表**：`file:line` → 常量/调用 → 实际像素值。
- **假设清单**：示意内容、运行时测量项、所选主题分支。

若用户要求改版，另附「可改参数」：常量名、文件、改后影响面（解码尺寸、分页容量、缓存预算、DU 残影约束）。
