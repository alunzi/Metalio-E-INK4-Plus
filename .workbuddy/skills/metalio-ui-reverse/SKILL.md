---
name: metalio-ui-reverse
description: 根据 Metalio E-Ink4-Plus 固件仓库内的 LVGL/C++ 源码反向还原界面预览（1:1 布局参数），用于评估现有界面、对比改版方案、定位布局参数来源。当用户要求「按源码画出/还原某个界面」「看看某界面长什么样」「这个界面太丑，先预览再改」「把几个界面都画出来对比」或询问某界面尺寸/间距/配色来源时触发。仅产出预览与参数说明，不修改固件源码，除非用户另行确认。
agent_created: true
---

# Metalio 固件界面反向还原

## 概述

从本仓库的 LVGL 布局源码提取真实坐标、尺寸、间距、圆角、边框与文案，生成可内联展示的参数化 SVG/HTML 预览。目标是「源码即依据」：每个可见元素都能追溯到 `file:line`，不凭空臆造界面，也不把示例填充误称为真实资源。

## 工作流

1. **定位界面入口**：在 `references/screen-map.md` 中查找目标界面，读取对应 `Create()` 与 `Build...Body()` 函数；未收录的界面按 `grep -rln "ScreenCreateStatusBar" main/ui/` 定位后补充索引。
2. **换算布局常量**：运行 `python3 scripts/ui_metrics.py` 取得 `UiSx/UiSy` 换算结果与屏幕固定尺寸；对照源码中的 `constexpr lv_coord_t` 与 `lv_obj_set_size/align/pad_*` 逐项计算实际像素。
3. **分辨主题分支**：检查 `UiThemeIsReading()` 与 `UiThemeIsDark()`。阅读主题与普通主题的页头、底栏、内容宽度差异显著，必须明确当前预览对应哪一支；必要时同时画两支对比。
4. **建立元素映射**：按 `references/reverse-rules.md` 将 LVGL 属性映射为 SVG/HTML；以 `assets/screen-template.svg` 为骨架，仅替换内容区与控件。
5. **展示与标注**：优先用 `show_widget` 内联展示 SVG；在回复中附上「参数来源表」（`file:line` → 实际数值）和「还原假设」（示例缩略图、示例文案、示例电量/时间等），明确区分真实布局与示意内容。
6. **给出改版入口**：如用户觉得界面需要调整，列出最小改动的参数位置（常量名 + 文件 + 影响面，如缩略图解码尺寸、分页数量、缓存容量），等确认后再改固件。

## 硬性约束

- 屏幕逻辑尺寸 `684×1216`，内容区 `680×1212`（四周 inset 2）；参考设计基准为 `480×800`，`UiSx/UiSy` 按宽/高比例换算。
- 预览配色只使用 `var(--foreground)`（墨水）与 `var(--background)`（纸面）及 `var(--border)`，不硬编码十六进制或命名颜色；这与单色墨水屏的明暗反色一致，也兼容预览宿主的主题切换。
- 缩略图、图标、图片内容若源码无法直接提供，用几何图形 + `fill-opacity` 示意并标注「示意」，不得声称为真实壁纸/封面。
- 源码中的 `lv_obj_set_*` 多处依赖运行时测量（字体行高、文本宽度、屏幕方向、NVS 状态），无法静态确定时取默认值并标注假设。
- 本技能只做还原与对比；不主动修改 `main/` 下任何文件，不主动烧录或提交。

## 资源

- `scripts/ui_metrics.py`：按 `UiSx/UiSy` 换算 397 源值到 470 实际像素，并列出屏幕基础常量。
- `references/screen-map.md`：主要界面的源码入口与关键布局文件索引。
- `references/reverse-rules.md`：LVGL 到 SVG/HTML 的映射规则、主题分支、常见陷阱。
- `assets/screen-template.svg`：684×1216 竖屏骨架模板（状态栏、底栏分隔线、主题变量）。
