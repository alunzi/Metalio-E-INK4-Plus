"""阅读器底部设置浮层改版候选：留白·静读（字体 + 阅读设置 + 全部二级/子状态页）。

仅静态原型，不改固件。所有文案均取自 main/assets/lang_home.cc 既有键值，
控件几何对应 book_settings_sheet.cc / book_tap_ui.cc / book_font_multi.cc：
- 浮层外壳：宽 672（x=4）、底对齐 y=1212、直角、仅 2px 顶边线、无全屏灰色遮罩。
- 内网格：内容 x=32..648（宽 616），三列 x=32/244/456（与书架/首页同列网格）。
- 字体族只用 25px（Caption / CaptionEmphasis，line_height=30）与
  30px（TitleEmphasis / Emphasis，line_height=36），图标与示意线用 SVG/线条绘制。
- 阅读设置各一级/二级页顶边统一固定在 y=360、标题栏 88（与字体页 v11 一致，进出子页标题不跳动）。
- v12 设置系列：无描边胶囊/空心圆，单选选中=8px 圆点+30px 粗体，步进=手绘 −/+ 60×60 热区。
"""
from html import escape as esc

from ui_kit import Page

G_BOOK = "阅读应用"
SRC = "main/ui/apps/book/settings/book_settings_sheet.cc"

READER = "book_reader.html"
HOME_SET = "book_settings.html"
TOC = "book_toc.html"
FONT = "reader_font.html"
FONT_MULTI = "reader_font_multi.html"
FONT_EF = "reader_font_ef.html"
AUDIO = "book_audiobook.html"
VOICES = "book_audiobook_voices.html"
TIMER = "book_audiobook_timer.html"
BOOKMARKS = "reader_bookmarks.html"
BM_MULTI = "reader_bookmarks_multi.html"

MX, MW = 32, 616
OPT_X, OPT_W = 168, 480
COL_X = [32, 244, 456]


# ---------------------------------------------------------------------------
# 基础 SVG / 复合组件辅助
# ---------------------------------------------------------------------------
def _svg_wrap(x, y, w, h, body, inner=False):
    return (f"<svg width='{w}' height='{h}' viewBox='0 0 {w} {h}' style='display:block;position:absolute;"
            f"left:{x}px;top:{y}px;'>{body}</svg>")


def _chevron_svg(direction="left", w=32, h=32):
    if direction == "down":
        d = "M8 12 L16 21 L24 12"
    else:
        d = "M20 8 L11 16 L20 24"
    return (f"<svg width='{w}' height='{h}' viewBox='0 0 32 32' style='display:block;'>"
            f"<path d='{d}' fill='none' stroke='#000' stroke-width='3.2' stroke-linecap='round' "
            f"stroke-linejoin='round'/></svg>")


def _chevron_small_right():
    return ("<svg width='24' height='32' viewBox='0 0 24 32' style='display:block;'>"
            "<path d='M8 8 L15 16 L8 24' fill='none' stroke='#000' stroke-width='2.5' "
            "stroke-linecap='round' stroke-linejoin='round'/></svg>")


def _check_svg(d, checked):
    mark = ""
    if checked:
        mark = (f"<path d='M {d*0.26:.1f} {d*0.52:.1f} L {d*0.44:.1f} {d*0.70:.1f} "
                f"L {d*0.76:.1f} {d*0.32:.1f}' fill='none' stroke='#fff' stroke-width='3' "
                f"stroke-linecap='round' stroke-linejoin='round'/>")
    fill = "#000" if checked else "#fff"
    return (f"<svg width='{d}' height='{d}' viewBox='0 0 {d} {d}' style='display:block;position:absolute;"
            f"left:0;top:0;'><circle cx='{d/2}' cy='{d/2}' r='{d/2 - 1.5}' fill='{fill}' "
            f"stroke='#000' stroke-width='2.4'/>{mark}</svg>")


def _radio_svg(d, on):
    if on:
        return (f"<svg width='{d}' height='{d}' viewBox='0 0 {d} {d}' style='display:block;position:absolute;"
                f"left:0;top:0;'><circle cx='{d/2}' cy='{d/2}' r='{d/2}' fill='#000'/>"
                f"<circle cx='{d/2}' cy='{d/2}' r='{d*0.22:.1f}' fill='#fff'/></svg>")
    return (f"<svg width='{d}' height='{d}' viewBox='0 0 {d} {d}' style='display:block;position:absolute;"
            f"left:0;top:0;'><circle cx='{d/2}' cy='{d/2}' r='{d/2 - 1.5}' fill='#fff' "
            f"stroke='#000' stroke-width='2.4'/></svg>")


def _tab_icon(idx):
    """底部 5 tab 修正后的 32x32 线性图标：目录=列表，字体=A。"""
    s = "stroke='#000' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'"
    if idx == 0:  # 目录：三横列表（源码误用了 A 位图 kSheetTocPixels）
        dots = "".join(f"<circle cx='5' cy='{y}' r='2' fill='#000'/>" for y in (7, 16, 25))
        lines = "".join(f"<line x1='12' y1='{y}' x2='28' y2='{y}' {s}/>" for y in (7, 16, 25))
        return f"<svg width='32' height='32' viewBox='0 0 32 32'>{dots}{lines}</svg>"
    if idx == 1:  # 字体：字母 A（源码误用了三横线位图 kSheetFontPixels）
        return f"<svg width='32' height='32' viewBox='0 0 32 32'><path d='M7 27 L16 5 L25 27 M10.5 19.5 H21.5' fill='none' {s}/></svg>"
    if idx == 2:  # 听书：耳机
        return (f"<svg width='32' height='32' viewBox='0 0 32 32'>"
                f"<path d='M6 20 V15 A10 10 0 0 1 26 15 V20' fill='none' {s}/>"
                f"<rect x='3.5' y='18' width='5.5' height='9' rx='2' fill='#fff' {s}/>"
                f"<rect x='23' y='18' width='5.5' height='9' rx='2' fill='#fff' {s}/></svg>")
    if idx == 3:  # 书签
        return f"<svg width='32' height='32' viewBox='0 0 32 32'><path d='M9 4 H23 V28 L16 22.5 L9 28 Z' fill='#fff' {s}/></svg>"
    # 设置：三根滑杆
    parts = []
    for y, kx in ((8, 8), (16, 18), (24, 6)):
        parts.append(f"<line x1='4' y1='{y}' x2='28' y2='{y}' {s}/>")
        parts.append(f"<rect x='{kx}' y='{y-4}' width='8' height='8' fill='#fff' {s}/>")
    return f"<svg width='32' height='32' viewBox='0 0 32 32'>{''.join(parts)}</svg>"


def _a_div(x, y, w, h, inner, link=None, extra="", attrs=""):
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    attr_s = (" " + attrs) if attrs else ""
    style = f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;overflow:hidden;{extra}"
    return f"<{tag} class='el' {href}{attr_s}style='{style}'>{inner}</{tag}>"


def _t_div(x, y, w, h, s, size=25, bold=False, align="left", color="#000", attrs=""):
    cls = "center-both" + (" b" if bold else "")
    justify = {"left": "flex-start", "center": "center", "right": "flex-end"}[align]
    attr_s = (" " + attrs) if attrs else ""
    return (f"<div class='{cls}'{attr_s} style='position:absolute;left:{x}px;top:{y}px;width:{w}px;height:{h}px;"
            f"font-size:{size}px;color:{color};justify-content:{justify};text-align:{align};white-space:nowrap;'>{esc(s)}</div>")


# ---------------------------------------------------------------------------
# 浮层骨架：背景正文 + 状态栏 + 白底 sheet + 标题栏 + 底部 tab / 多选动作栏
# ---------------------------------------------------------------------------
BODY_LINES = [
    "人一旦开始计较真正拥有的东西，",
    "就会发现欲望原本比货架上的商品",
    "少得多。她合上抽屉，把去年买的",
    "还没拆封的盒子一件件放回桌面。",
    "灯光照在纸壳的边缘，灰尘缓慢地",
    "落下来。如果一年之内不添一件",
    "新的东西，日子会变成什么样？",
    "她这样想着，在笔记本第一页",
    "窗外的雨没有停的意思，远处",
    "车灯在水汽里散开，像一行行",
    "拉长的句子。笔记本的纸页已",
    "经微微泛黄，墨迹却还很清晰。",
]


def _ios_back_chevron_svg():
    return ("<svg width='14' height='26' viewBox='0 0 14 26' style='display:block;'>"
            "<path d='M9.5 3 L3.5 13 L9.5 23' fill='none' stroke='#000' stroke-width='3' "
            "stroke-linecap='round' stroke-linejoin='round'/></svg>")


def _shell(p, title, sheet_top=360, back_link=READER, down=False, reset=False, active_tab=4, multi=False,
           body_size=40, body_pitch=62, top_rule=False, header_h=88, ios=False, tab_links=None,
           multi_links=None, multi_attrs=None, right_text=None, right_link=None, mark_title=False):
    # 1. 背景阅读正文与状态栏（先画，随后用白底 sheet 盖住下半部分）
    p.statusbar()
    ly = 88
    i = 0
    while ly + body_size + 6 <= sheet_top - 16:
        p.text(32, ly, 616, body_size + 8, BODY_LINES[i % len(BODY_LINES)], size=body_size)
        ly += body_pitch
        i += 1

    # 2. Sheet 外框：x=4 宽 672 底对齐 1212；普通页直角白底，iOS 分组页圆角浅灰底（#F2F2F0）
    if ios:
        p.box(4, sheet_top, 672, 1212 - sheet_top, bg="#FFFFFF", border="#000", bw=2, radius=24)
    else:
        p.box(4, sheet_top, 672, 1212 - sheet_top, bg="#fff")
        if top_rule and sheet_top > 60:
            p.line(4, sheet_top, 672, 2)

    # 3. Header：iOS 分组页 = 白底圆形返回钮 + 居中粗体标题；普通页 = 左侧 chevron + 左对齐标题
    hh = header_h
    chev_top = sheet_top + (hh - 60) // 2
    text_top = sheet_top + (hh - 40) // 2
    if ios:
        cy = sheet_top + (hh - 56) // 2
        p.box(24, cy, 56, 56, bg="#FFFFFF", border="#000", bw=2, radius=28)
        p.items.append(f"<a class='el center-both' href='{back_link}' style='left:24px;top:{cy}px;width:56px;"
                       f"height:56px;'>{_ios_back_chevron_svg()}</a>")
        p.spec.append({"kind": "sheet-back", "x": 24, "y": cy, "w": 56, "h": 56, "link": back_link})
        p.text(84, text_top, 512, 40, title, size=30, bold=True, align="center")
        if mark_title:
            p.items[-1] = p.items[-1].replace("class='el txt", "data-sheet-title class='el txt", 1)
        if reset:
            p.text(464, text_top, 192, 40, "恢复默认", size=25, align="right",
                   link=(p.id + ".html" if reset == "self" else reset))
        elif right_text:
            p.text(464, text_top, 192, 40, right_text, size=25, align="right", link=right_link)
    else:
        p.items.append(f"<a class='el center-both' href='{back_link}' style='left:24px;top:{chev_top}px;width:64px;"
                       f"height:60px;'>{_chevron_svg('down' if down else 'left')}</a>")
        p.spec.append({"kind": "sheet-back", "x": 24, "y": chev_top, "w": 64, "h": 60, "link": back_link})
        p.text(96, text_top, 372, 40, title, size=30, bold=True)
        if reset:
            p.text(476, text_top, 172, 40, "恢复默认", size=25, align="right", link=p.id + ".html" if reset == "self" else reset)

    # 4. 底部导航（y=1092..1212，高 120）：iOS 分组页为白底 tab 栏 + 顶部发丝线
    nav_top = 1092
    if ios:
        p.box(4, nav_top, 672, 1212 - nav_top, bg="#FFFFFF")
        p.box(4, nav_top, 672, 1, bg="#000")
    if multi:
        labels = ["取消", "全选", "删除"]
        mlinks = multi_links or (FONT, FONT_MULTI, FONT_MULTI)
        mattrs = multi_attrs or ("", "", "")
        slot_x = [187, 308, 429]
        for i, txt in enumerate(labels):
            x = slot_x[i]
            p.text(x, nav_top + 38, 64, 44, txt, size=25, align="center", link=mlinks[i])
            if mattrs[i]:
                p.items[-1] = p.items[-1].replace(" style=", f" {mattrs[i]} style=", 1)
            p.box(x, nav_top + 80, 64, 2, bg="#000")
        for dx in (275, 396):
            p.box(dx, nav_top + 56, 9, 9, bg="#000", radius=4)
        return

    names = ["目录", "字体", "听书", "书签", "设置"]
    links = tab_links or [TOC, FONT, AUDIO, BOOKMARKS, HOME_SET]
    for i in range(5):
        cx = 71 + i * 134  # 672/5 列中心（全局 x = 4 + 67 + i*134）
        icon_x = cx - 16
        svg = _tab_icon(i).replace("<svg ", "<svg style='display:block;' ")
        p.items.append(f"<div class='el' style='left:{icon_x}px;top:{nav_top+10}px;width:32px;height:32px;'>{svg}</div>")
        p.text(cx - 66, nav_top + 48, 132, 38, names[i], size=30 if active_tab == i else 25,
               bold=(active_tab == i), align="center", link=links[i])
        if active_tab == i:
            p.box(cx - 24, nav_top + 110, 48, 3, bg="#000")


# ---------------------------------------------------------------------------
# 通用控件组件
# ---------------------------------------------------------------------------
def _step_glyph_svg(plus):
    """−/+ 手绘符号（11px、2.4px 圆头线），与字体页 A−/A+ 同语言；60×60 热区。"""
    bar = ("<line x1='24.5' y1='30' x2='35.5' y2='30' stroke='#000' stroke-width='2.4' "
           "stroke-linecap='round'/>")
    if plus:
        bar += ("<line x1='30' y1='24.5' x2='30' y2='35.5' stroke='#000' stroke-width='2.4' "
                "stroke-linecap='round'/>")
    return f"<svg width='60' height='60' viewBox='0 0 60 60' style='display:block;'>{bar}</svg>"


def _step_btn(p, x, y, plus, link=None):
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    p.items.append(f"<{tag} class='el' {href}style='left:{x}px;top:{y}px;width:60px;height:60px;'>"
                   f"{_step_glyph_svg(plus)}</{tag}>")
    p.spec.append({"kind": "step-btn", "x": x, "y": y, "w": 60, "h": 60,
                   "text": "+" if plus else "−", "link": link or ""})


def _opt_item(p, x, y, w, label, on=False, multi=False, link=None, row_h=64, gap=18):
    """v12 选项：无空心描边圆。单选选中 = 行首 8px 实心圆 + 30px 粗体；
    未选 = 30px 常规（保留行首缩进，文字纵向对齐）；多选用 28px 勾选圆（与字体多选页一致）。"""
    inner = []
    if multi:
        inner.append(f"<div style='position:absolute;left:0;top:{(row_h - 28) // 2}px;width:28px;height:28px;'>"
                     f"{_check_svg(28, on)}</div>")
        lx = 28 + gap
    else:
        if on:
            inner.append(f"<div style='position:absolute;left:0;top:{(row_h - 8) // 2}px;width:8px;height:8px;"
                         f"border-radius:50%;background:#000;'></div>")
        lx = 20
    inner.append(_t_div(lx, 0, max(1, w - lx), row_h, label, size=30, bold=on, align="left"))
    p.items.append(_a_div(x, y, w, row_h, "".join(inner), link=link))
    p.spec.append({"kind": "option", "x": x, "y": y, "w": w, "h": row_h, "text": label,
                   "selected": on, "multi": multi, "link": link or ""})


def _choice_row(p, y, caption, options, selected, xs=None, multi=False, links=None):
    """左列 25px 行标题 + 右侧 30px 选项（选中粗体+圆点）；坐标与 3 列网格对齐。"""
    k = len(options)
    if xs is None:
        if k == 2:
            xs = [184, 420]
        elif k == 3:
            xs = [184, 336, 488]
        elif k == 4:
            xs = [184, 296, 408, 520]
        else:
            step = 464 // k
            xs = [184 + i * step for i in range(k)]
    if caption:
        p.text(32, y, 140, 64, caption, size=25)
    for i, (ox, label) in enumerate(zip(xs, options)):
        lk = links[i] if links else None
        w = (xs[i + 1] - ox - 4) if i + 1 < len(xs) else (648 - ox)
        on = (i in selected) if isinstance(selected, (list, tuple, set)) else (selected == i)
        _opt_item(p, ox, y, w, label, on=on, multi=multi, link=lk)


def _switch_row(p, y, caption, on, link=None):
    """开关行：右对齐 50×30 胶囊 + 25px 开启/关闭，无外框无底线。"""
    if caption:
        p.text(32, y, 300, 64, caption, size=25)
    p.text(516, y + 17, 68, 30, "开启" if on else "关闭", size=25, align="right", link=link)
    bg = "#000" if on else "#fff"
    kx = 26 if on else 4
    track = (f"<div style='position:absolute;left:0;top:0;width:50px;height:30px;border-radius:15px;"
             f"background:{bg};border:2px solid #000;'>"
             f"<div style='position:absolute;left:{kx}px;top:4px;width:18px;height:18px;border-radius:50%;"
             f"background:{'#fff' if on else '#000'};'></div></div>")
    p.items.append(_a_div(598, y + 17, 50, 30, track, link=link))
    p.spec.append({"kind": "switch", "x": 598, "y": y + 17, "w": 50, "h": 30, "on": on, "link": link or ""})


def _stepper_row(p, y, caption, val, unit="", links=None):
    """v12 数值步进行：左标题 25px；右侧固定列（x=392..648）手绘 − / + 热区 60×60，
    中间 30px 粗体数值 + 25px 单位基线对齐，无描边胶囊。"""
    if caption:
        p.text(32, y, 300, 64, caption, size=25)
    lk = links or [p.id + ".html", p.id + ".html"]
    _step_btn(p, 392, y, False, lk[0])
    _step_btn(p, 588, y, True, lk[1])
    unit_html = f"<span style='font-size:25px;margin-left:5px;'>{esc(unit)}</span>" if unit else ""
    p.items.append(f"<div class='el' style='left:452px;top:{y}px;width:136px;height:64px;display:flex;"
                   f"align-items:center;justify-content:center;'>"
                   f"<span style='display:inline-flex;align-items:baseline;line-height:1;'>"
                   f"<span style='font-size:30px;font-weight:600;'>{esc(val)}</span>{unit_html}</span></div>")
    p.spec.append({"kind": "stepper-value", "x": 452, "y": y, "w": 136, "h": 64, "text": f"{val}{unit}"})


def _page_indicator(p, page=0, count=2):
    """右侧页边竖条页码（替代「01 / 02」数字页码，对应源码 DrawSheetPageIndicator →
    ScreenScrollbarDrawRange：宽 UiSx(5)≈7px、圆头、最小 UiSy(12)≈18px、右缘内缩 UiSx(1)）。
    放在内容列右缘 x=648 之外的页边留白（左侧留白 4..32 与右侧 648..676 同为 28px，竖条居中 x=659），
    不压任何文字。每页一个滑块：2 页 -> 轨道 474px 时各 237px，页 0 在上半、页 1 在下半（位置随翻页滑动）。"""
    inset = 6
    top = FONT_ROW_Y0 + inset
    bottom = FONT_ROW_Y0 + 7 * FONT_ROW_PITCH + FONT_ROW_H - inset
    track = bottom - top
    if count <= 1:
        return
    length = max(18, int(round(track / float(count))))
    y = top + int(round((track - length) * page / float(max(1, count - 1))))
    p.items.append(f"<div class='el' style='left:660px;top:{y}px;width:4px;height:{length}px;"
                   f"border-radius:2px;background:#000;'></div>")
    p.spec.append({"kind": "page-indicator", "x": 660, "y": y, "w": 4, "h": length,
                   "page": page, "count": count, "axis": "vertical"})


def _new(pid, title, entry, note, top=360, back=HOME_SET, down=False, reset=False, tab=4, multi=False, source=None,
         body_size=40, body_pitch=62, top_rule=False, header_h=88, ios=False, tab_links=None,
         multi_links=None, multi_attrs=None, right_text=None, right_link=None, mark_title=False):
    p = Page(pid, title, G_BOOK, entry, source or SRC, "exact", note, status="candidate")
    _shell(p, _TITLE_OF[pid], sheet_top=top, back_link=back, down=down, reset=reset, active_tab=tab, multi=multi,
           body_size=body_size, body_pitch=body_pitch, top_rule=top_rule, header_h=header_h, ios=ios,
           tab_links=tab_links, multi_links=multi_links, multi_attrs=multi_attrs, right_text=right_text,
           right_link=right_link, mark_title=mark_title)
    return p


# ---------------------------------------------------------------------------
# 字体页（一级 / 多选态 / EF 位图字体不可调态）
# ---------------------------------------------------------------------------
FONTS = [
    ("MiSans-SemiBold", "TTF"),              # 0
    ("MiSans-Regular", "TTF"),               # 1
    ("SourceHanSerifSC-Regular", "TTF"),     # 2
    ("LXGWWenKai-Regular", "TTF"),           # 3
    ("NotoSerifCJKsc-Regular", "OTF"),       # 4
    ("SourceHanSansSC-Medium", "OTF"),       # 5
    ("HarmonyOS_Sans_SC_Regular", "TTF"),    # 6
    ("FZShuSong-Z01S", "EF 40px"),           # 7 (.ef 位图字体)
    ("SarasaMonoSC-Regular", "EF 36px"),     # 8 (.ef 位图字体)
]
FONT_ROW_Y0 = 450
FONT_ROW_PITCH = 64
FONT_ROW_H = 54
# 每页 8 行：对应将 book_screen_priv.h kReadFontPageSize 由 9 改为 8（原值 9 服务于 3×3 网格）
SLIDER_X0, SLIDER_X1 = 116, 564  # 滑杆轨道区：左右各留 60px 给 A− / A+
SLIDER_ROW_Y = 1016              # 滑杆热区行顶（高 60，中心 y=1046）
SIZE_MIN, SIZE_MAX = 20, 80


def _font_row_link(idx):
    is_ef = FONTS[idx][1].startswith("EF")
    return FONT_EF if is_ef else FONT


def _font_rows(p, selected_indices, multi=False):
    """v11：去掉所有行间 1px 横线，改用 64px 行距 / 54px 行高与留白建立秩序（无表格感）。
    字体名放大到 30px（选中粗体）；普通/EF 选中 = 行首 8px 实心圆点（y=23，居中）+ 粗体；
    多选 = 28px 勾选圆（y=13，居中）。名字 x=52（多选 x=78），名字区 494/468px 完整显示长名；
    格式 TTF/OTF/EF 40px 仍为右对齐 25px 常规纯文字。"""
    for i, (name, meta) in enumerate(FONTS[:8]):
        y = FONT_ROW_Y0 + i * FONT_ROW_PITCH
        on = i in selected_indices
        inner = []
        if multi:
            inner.append(f"<div style='position:absolute;left:0;top:13px;width:28px;height:28px;'>"
                         f"{_check_svg(28, on)}</div>")
            name_x, name_w = 46, 468  # 绝对 x=78..546
        else:
            if on:
                inner.append("<div style='position:absolute;left:0;top:23px;width:8px;height:8px;"
                             "border-radius:50%;background:#000;'></div>")
            name_x, name_w = 20, 494      # 绝对 x=52..546
        inner.append(_t_div(name_x, 0, name_w, FONT_ROW_H, name, size=30, bold=on, align="left"))
        inner.append(_t_div(516, 0, 100, FONT_ROW_H, meta, size=25, bold=False, align="right"))
        lk = FONT_MULTI if multi else _font_row_link(i)
        p.items.append(_a_div(32, y, MW, FONT_ROW_H, "".join(inner), link=lk))
        p.spec.append({"kind": "font-row", "x": 32, "y": y, "w": MW, "h": FONT_ROW_H, "text": name,
                       "meta": meta, "selected": on, "multi": multi, "link": lk})


def _font_size_value(p, y, val):
    """字号读数：30px 粗体数值 + 25px 单位 px，居中于屏幕中心 x=340（正对下方滑杆中点），
    不再靠右贴着 A+（避免被误读成 A+ 的标签）。"""
    p.items.append(f"<div class='el' style='left:240px;top:{y}px;width:200px;height:40px;display:flex;"
                   f"align-items:center;justify-content:center;'>"
                   f"<span style='display:inline-flex;align-items:baseline;line-height:1;'>"
                   f"<span style='font-size:30px;font-weight:600;'>{esc(val)}</span>"
                   f"<span style='font-size:25px;margin-left:6px;'>px</span></span></div>")
    p.spec.append({"kind": "font-size-value", "x": 240, "y": y, "w": 200, "h": 40, "text": f"{val}px"})


def _a_step_inner(sign, align="left"):
    """A− / A+ 端点：25px 字母 A + 手绘 11px 符号（2.4px 圆头线，与滑杆描边同粗），
    符号不贴字（留 4px），右端整体右缘对齐 x=648。"""
    if sign == "minus":
        sym = ("<span style='display:inline-block;width:11px;height:2.4px;border-radius:1.2px;"
               "background:#000;margin-left:5px;position:relative;top:0;'></span>")
    else:
        sym = ("<span style='position:relative;display:inline-block;width:11px;height:11px;margin-left:5px;top:-1px;'>"
               "<span style='position:absolute;left:0;top:4.3px;width:11px;height:2.4px;border-radius:1.2px;"
               "background:#000;'></span>"
               "<span style='position:absolute;left:4.3px;top:0;width:2.4px;height:11px;border-radius:1.2px;"
               "background:#000;'></span></span>")
    justify = "flex-start" if align == "left" else "flex-end"
    return (f"<div style='position:absolute;left:0;top:-1px;width:60px;height:60px;display:flex;"
            f"align-items:center;justify-content:{justify};'>"
            f"<span style='font-size:25px;line-height:1;'>A</span>{sym}</div>")


def _size_slider(p, y, val, enabled=True):
    """v6 字号细线滑杆（细节打磨）：左右端点 A− / A+（60×60 热区，x=32..92 / 588..648）；
    中间轨道 x=116..564（宽 448）：未调段 1.6px 细线、已调段 2.4px 加粗；滑块为 8×26 白底 2px 描边竖胶囊（r=4），
    压在轨道上形成留白断口（对照产品既有 ScreenStyleProgressSlider 的「白芯 2px 描边」滑块语言，但改竖胶囊不画圆）。
    禁用态（.ef 位图字体）：轨道 1.6px 虚线（4 6）、滑块同为 8×26 白底但 1.8px 虚线描边（3 2），去掉已调加粗段。"""
    w = SLIDER_X1 - SLIDER_X0
    v = int(val)
    t = max(0.0, min(1.0, (v - SIZE_MIN) / float(SIZE_MAX - SIZE_MIN)))
    tx = round(w * t, 1)
    if enabled:
        parts = (f"<line x1='0' y1='30' x2='{w}' y2='30' stroke='#000' stroke-width='1.6' stroke-linecap='round'/>"
                 f"<line x1='0' y1='30' x2='{tx}' y2='30' stroke='#000' stroke-width='2.4' stroke-linecap='round'/>"
                 f"<rect x='{tx - 4}' y='17' width='8' height='26' rx='4' fill='#fff' stroke='#000' stroke-width='2'/>")
    else:
        parts = (f"<line x1='0' y1='30' x2='{w}' y2='30' stroke='#000' stroke-width='1.6' stroke-linecap='round' "
                 f"stroke-dasharray='4 6'/>"
                 f"<rect x='{tx - 4}' y='17' width='8' height='26' rx='4' fill='#fff' stroke='#000' "
                 f"stroke-width='1.8' stroke-dasharray='3 2'/>")
    svg = f"<svg width='{w}' height='60' viewBox='0 0 {w} 60' style='display:block;'>{parts}</svg>"
    p.items.append(_a_div(32, y, 60, 60, _a_step_inner("minus", "left"), link=p.id + ".html"))
    p.items.append(f"<div class='el' style='left:{SLIDER_X0}px;top:{y}px;width:{w}px;height:60px;'>{svg}</div>")
    p.items.append(_a_div(588, y, 60, 60, _a_step_inner("plus", "right"), link=p.id + ".html"))
    p.spec.append({"kind": "font-size-slider", "x": 32, "y": y, "w": 616, "h": 60, "text": f"{v}px",
                   "value": v, "min": SIZE_MIN, "max": SIZE_MAX, "enabled": enabled,
                   "knob_x": round(SLIDER_X0 + tx, 1),
                   "controls": [{"x": 32, "y": y, "w": 60, "h": 60, "text": "A−"},
                                {"x": 588, "y": y, "w": 60, "h": 60, "text": "A+"}]})


def _preview_divider(p, y=372):
    """预览正文与选择字体区之间的 1px 细分隔线：只占内容列宽（x=32..648，616px），
    两侧各留 28px 边距，不通栏；与浮层白底顶边同高，作为区域起点。"""
    p.line(32, y, 616, 1)
    p.spec.append({"kind": "divider", "x": 32, "y": y, "w": 616, "h": 1})


_TITLE_OF = {
    "reader_font": "选择字体",
    "reader_font_multi": "已选 2",
    "reader_font_ef": "选择字体",
    "reader_font_empty": "选择字体",
    "book_toc": "目录",
    "book_toc_empty": "目录",
    "book_audiobook": "听书",
    "book_audiobook_voices": "选择音色",
    "book_audiobook_voices_empty": "选择音色",
    "book_audiobook_timer": "自定义",
    "reader_bookmarks": "书签",
    "reader_bookmarks_multi": "已选 2 项",
    "reader_bookmarks_empty": "书签",
    "book_settings": "阅读设置",
    "reader_set_rotation": "阅读方向",
    "reader_set_footer": "底栏信息",
    "reader_set_footer_custom": "自定义布局",
    "reader_set_tap_zones": "触摸分区",
    "reader_set_tap_pick": "选择动作",
    "reader_set_background": "阅读背景",
    "reader_set_writing": "文字排版",
    "reader_set_writing_vertical": "文字排版",
    "reader_set_antialias": "抗锯齿",
    "reader_set_spacing": "行距设置",
    "reader_set_underline": "下划线",
    "reader_set_turning": "翻页设置",
}


def _build_font_pages_v11():
    """v11 旧版字体页：保留作对照，不再进入原型站点。"""
    pages = []
    READOUT_Y = 964
    common = ("v11 在 v10 基础上按反馈微调：①浮层顶边由 y=372 上收到 y=360（标题栏仍 88），"
              "预览 40px/62（普通/多选 4 行，末行底 322）与 32px/50（EF 5 行，末行底 328）不变，"
              "分隔线上方留白由 50/44px 收到 38px（普通/多选）/ 32px（EF）；"
              "②字体选择区放大：字体名 25px → 30px（选中粗体），格式列仍 25px 右对齐；"
              "行高 52→54、行距 62→64（y0=450，末行底 952）；"
              "③分隔线仍只占内容列 x=32..648（616px，两侧留 28px）与浮层顶边同高 y=360；"
              "④右侧页边竖条页码 x=660 宽 4px，轨道 y=456..946（490px，2 页各 245px，页 0 上半）；"
              "该竖条只是页位指示、不可拖，翻页沿用上下滑一次 ±1 页；"
              "⑤读数行 y=964、滑杆行 y=1016（中心 1046），底部 tab 仍 y=1092..1212；"
              "⑥行首 8px 圆点或 28px 勾选圆、滑杆 A−/A+ 60×60 热区 + 自绘符号、白底圆角竖胶囊滑块。")

    p = _new("reader_font", "选择字体（无横线 + 细线滑杆 + 页边竖条 v11 候选）",
             "reader_tab = 1，非 font_multi（点底部「字体」进入）",
             common + " 普通页：52px（20–80 范围，滑块位于 53.3% 处）。点 .ef 行切到 40px 虚线禁用页，点 TTF/OTF 行回本页。",
             top=360, back=READER, down=True, reset=FONT, tab=1, header_h=88,
             body_size=40, body_pitch=62, top_rule=False)
    _preview_divider(p, 360)
    _font_rows(p, {0}, multi=False)
    _font_size_value(p, READOUT_Y, "52")
    _size_slider(p, SLIDER_ROW_Y, "52", enabled=True)
    _page_indicator(p, page=0, count=2)
    pages.append(p)

    p = _new("reader_font_multi", "字体（多选管理 · 无横线 + 页边竖条 v11 候选）",
             "reader_tab = 1 且 settings.font_multi（长按 OnSheetFontLongPressed）",
             "与选择字体普通页共用同一浮层顶边 y=360、Preview 40px/62、行坐标（y0=450，pitch=64，行高 54）、"
             "右侧页边竖条页码（x=660，轨道 456..946，页 0 上半）；上方正文预览始终可见，列表无分隔线。"
             "多选态隐去字号读数与滑杆（源码隐藏 AddNumericRow），行首为 28px 勾选圆（选中黑底白勾），"
             "名字 x=78 30px 粗体，右侧格式 25px 常规。底部仍为三条下划线 取消 · 全选 · 删除。",
             top=360, back=READER, down=True, reset=False, tab=1, multi=True, header_h=88,
             body_size=40, body_pitch=62, top_rule=False)
    _preview_divider(p, 360)
    _font_rows(p, {0, 3}, multi=True)
    _page_indicator(p, page=0, count=2)
    pages.append(p)

    p = _new("reader_font_ef", "选择字体（EF 位图字体 · 虚线禁用 v11 候选）",
             "reader_tab = 1 且选中 .ef 字体（BookReaderPrefsFontSize() == 0 → vector=false）",
             common + " EF 位图页：上方正文展示 32px/50 行距（5 行，更紧凑）；底部读数 40 px；"
             "滑杆轨道改虚线（4 6）、不加粗已调段，滑块为白底 1.8px 虚线圆角框"
             "（对应源码禁用态 ScreenDrawDisabledBorder，1-bit 比灰显更清晰）。列表第 8 行 FZShuSong-Z01S 选中（30px 粗体 + 圆点）。"
             "点任一 TTF/OTF 行回 52px 可调页。",
             top=360, back=READER, down=True, reset=FONT, tab=1, header_h=88,
             body_size=32, body_pitch=50, top_rule=False)
    _preview_divider(p, 360)
    _font_rows(p, {7}, multi=False)
    _font_size_value(p, READOUT_Y, "40")
    _size_slider(p, SLIDER_ROW_Y, "40", enabled=False)
    _page_indicator(p, page=0, count=2)
    pages.append(p)
    return pages


# ---------------------------------------------------------------------------
# 阅读设置一级 + 二级页
# ---------------------------------------------------------------------------
def _build_home():
    p = _new("book_settings", "阅读设置（iOS 分组卡片 + 滚动 · v17 1-bit 适配）",
             "reader_tab = kTabSettings 且 reader_settings_page = kSettingsHome",
             "v17：1-bit 适配的 iOS 分组卡片首页——白底 2px 黑描边圆角卡（r=18）+ 30px 粗体小节标题；"
             "9 条设置分 3 组（阅读版式 4 / 显示效果 2 / 界面与交互 3），行高 64，行尾 25px 当前值 + 黑色 chevron；"
             "视口内滚动（内容 766 > 视口 620），右侧 4px 圆头滚动条（thumb 502）；保留「恢复默认」。",
             back=READER, down=True, reset="self", ios=True)
    blocks = [
        ("sec", "阅读版式"),
        ("card", [
            _nav("阅读方向", "reader_set_rotation.html", value="竖屏"),
            _nav("文字排版", "reader_set_writing.html", value="横排"),
            _nav("行距设置", "reader_set_spacing.html", value="自定义"),
            _nav("下划线", "reader_set_underline.html", value="虚线"),
        ]),
        ("sec", "显示效果"),
        ("card", [
            _nav("抗锯齿", "reader_set_antialias.html", value="强"),
            _nav("阅读背景", "reader_set_background.html", value="关闭"),
        ]),
        ("sec", "界面与交互"),
        ("card", [
            _nav("底栏信息", "reader_set_footer.html", value="全部底部"),
            _nav("触摸分区", "reader_set_tap_zones.html", value="默认"),
            _nav("翻页设置", "reader_set_turning.html", value="直接刷新"),
        ]),
    ]
    content_h = _ios_blocks_h(blocks)
    list_y, list_h = 448, 620
    start = len(p.items)
    _ios_render(p, 0, blocks)
    inner = "".join(p.items[start:])
    del p.items[start:]
    for e in p.spec:
        if isinstance(e, dict) and e.get("kind") in ("ios-row", "ios-stepper"):
            e["y"] = e.get("y", 0) + list_y
    p.items.append(f"<div class='el scroll-list' style='left:0;top:{list_y}px;width:680px;height:{list_h}px;'>"
                   f"{inner}</div>")
    thumb_h = round(list_h * list_h / content_h)
    p.items.append(f"<div class='el' style='left:660px;top:{list_y}px;width:4px;height:{thumb_h}px;"
                   f"border-radius:2px;background:#000;'></div>")
    p.spec.append({"kind": "scrollbar", "x": 660, "y": list_y, "w": 4, "h": thumb_h, "track_h": list_h,
                   "content_h": content_h, "axis": "vertical"})
    return p


def _preview_card(p, x, y, w, h, label, on, art_svg, link=None):
    inner = (f"<div style='position:absolute;left:0;top:0;width:{w}px;height:{h}px;background:#fff;"
             f"border:{3 if on else 2}px solid #000;border-radius:14px;'></div>"
             + art_svg
             + _t_div(8, h - 96, w - 16, 44, label, size=30, bold=on, align="center"))
    if on:
        inner += f"<div style='position:absolute;left:{w//2-24}px;top:{h-34}px;width:48px;height:3px;background:#000;'></div>"
    p.items.append(_a_div(x, y, w, h, inner, link=link))


def _build_rotation():
    p = _new("reader_set_rotation", "阅读设置 · 阅读方向（二级 · v12c 极简线条列表）",
             "kSettingsRotation（首页点击「阅读方向」进入）",
             "v12c：放弃卡片（竖卡过长、2×2 卡内空洞），改为与首页同语言的 4 行极简线条列表："
             "行宽 616（x=32..648）、行高 112、步进 128，整体垂直居中于内容区（y0=522，末行底 1018，上下留白 74）；"
             "每行左侧 140×92 纯线条方向示意图（竖屏/左横/右横/自动），标签 30px（选中粗体，行右缘 8px 实心圆点），"
             "未选常规无框无圆；整行可点。无恢复默认按钮。",
             back=HOME_SET, reset=False)
    _preview_divider(p, 360)

    def orient_icon(kind):
        if kind == 0:  # 竖屏：竖版小页
            x0, y0, rw, rh = 44, 6, 52, 80
            lines = "".join(
                f"<line x1='{x0+12}' y1='{y0+16+k*16}' x2='{x0+rw-12}' y2='{y0+16+k*16}' stroke='#000' stroke-width='2'/>"
                for k in range(4))
            s = f"<rect x='{x0}' y='{y0}' width='{rw}' height='{rh}' fill='#fff' stroke='#000' stroke-width='2.5'/>{lines}"
        elif kind in (1, 2):  # 左横 / 右横：横屏框 + 侧边方向圆点
            x0, y0, rw, rh = 22, 18, 92, 64
            lines = "".join(
                f"<line x1='{x0+14}' y1='{y0+14+k*16}' x2='{x0+rw-14}' y2='{y0+14+k*16}' stroke='#000' stroke-width='2'/>"
                for k in range(3))
            dot_x = x0 - 12 if kind == 1 else x0 + rw + 12
            s = (f"<rect x='{x0}' y='{y0}' width='{rw}' height='{rh}' fill='#fff' stroke='#000' stroke-width='2.5'/>"
                 f"{lines}<circle cx='{dot_x}' cy='{y0+rh//2}' r='5' fill='#000'/>")
        else:  # 自动：小竖屏 + 旋转弧线箭头
            x0, y0 = 40, 16
            s = (f"<rect x='{x0}' y='{y0}' width='38' height='64' fill='#fff' stroke='#000' stroke-width='2.5'/>"
                 f"<path d='M 96 {y0} A 30 30 0 0 1 120 {y0+52}' fill='none' stroke='#000' stroke-width='2.5' "
                 f"stroke-linecap='round'/>"
                 f"<path d='M 113 {y0+48} L 121 {y0+54} L 127 {y0+45}' fill='none' stroke='#000' "
                 f"stroke-width='2.5' stroke-linecap='round' stroke-linejoin='round'/>")
        return (f"<div style='position:absolute;left:0;top:10px;width:140px;height:92px;'>"
                f"<svg width='140' height='92' viewBox='0 0 140 92'>{s}</svg></div>")

    labels = ["竖屏", "左横", "右横", "自动"]
    links = ["reader_set_rotation.html", "reader_set_rotation.html",
             "reader_set_rotation.html", "reader_set_rotation.html"]
    row_h, pitch, y0 = 112, 128, 522
    for i, label in enumerate(labels):
        y = y0 + i * pitch
        inner = orient_icon(i)
        inner += _t_div(156, 0, 380, row_h, label, size=30, bold=(i == 0), align="left")
        if i == 0:
            inner += f"<div style='position:absolute;left:600px;top:{(row_h - 8) // 2}px;width:8px;height:8px;border-radius:50%;background:#000;'></div>"
        p.items.append(_a_div(32, y, 616, row_h, inner, link=links[i]))
        p.spec.append({"kind": "rotation-row", "x": 32, "y": y, "w": 616, "h": row_h,
                       "text": label, "selected": i == 0, "link": links[i]})
    return p


def _build_background():
    p = _new("reader_set_background", "阅读设置 · 阅读背景（二级 · v12 候选）",
             "kSettingsBackground（首页点击「阅读背景」进入）",
             "v12：统一外壳。4 选项一排（142×340 预览卡，x=32 步进 158）：关闭/方格/点阵/自定义，"
             "纹理与自定义示意用黑白 SVG 绘制；点「自定义」(mode=3) 源码 OpenReadingWallpaper() 跳转阅读壁纸屏，"
             "原型链接到 wallpaper_reading.html。无恢复默认按钮。",
             back=HOME_SET, reset=False)
    _preview_divider(p, 360)

    def bg_art(kind, w=142):
        rw, rh, x0, y0 = 76, 100, 33, 40
        s = f"<rect x='{x0}' y='{y0}' width='{rw}' height='{rh}' fill='#fff' stroke='#000' stroke-width='2'/>"
        if kind == 1:
            for gx in (19, 38, 57):
                s += f"<line x1='{x0+gx}' y1='{y0}' x2='{x0+gx}' y2='{y0+rh}' stroke='#000' stroke-width='1.2'/>"
            for gy in (20, 40, 60, 80):
                s += f"<line x1='{x0}' y1='{y0+gy}' x2='{x0+rw}' y2='{y0+gy}' stroke='#000' stroke-width='1.2'/>"
        elif kind == 2:
            for r in range(5):
                for c in range(4):
                    s += f"<circle cx='{x0+13+c*17}' cy='{y0+14+r*18}' r='1.8' fill='#000'/>"
        elif kind == 3:
            s += (f"<circle cx='{x0+54}' cy='{y0+28}' r='10' fill='none' stroke='#000' stroke-width='2'/>"
                  f"<path d='M {x0+4} {y0+88} L {x0+28} {y0+52} L {x0+46} {y0+74} L {x0+60} {y0+58} L {x0+72} {y0+88}' fill='none' stroke='#000' stroke-width='2'/>")
        return f"<div style='position:absolute;left:0;top:52px;width:{w}px;height:160px;'><svg width='{w}' height='160' viewBox='0 0 {w} 160'>{s}</svg></div>"

    labels = ["关闭", "方格", "点阵", "自定义"]
    for i in range(4):
        lk = "wallpaper_reading.html" if i == 3 else p.id + ".html"
        _preview_card(p, 32 + i * 158, 512, 142, 340, labels[i], i == 0, bg_art(i), link=lk)
    return p


def _table_row(p, y, h, label, *, selected=False, kind="check", link=None, chevron=False, value=None):
    """二级设置统一「表格行」原子：标签左起 x=56（30px，选中粗体），右侧控件贴右缘 x=642。
    kind: check=28px 勾选圆；radio=选中 8px 实心点；none=纯文本行。"""
    inner = []
    text = _t_div(24, 0, 420, h, label, size=30, bold=selected, align="left")
    inner.append(text)
    if kind == "check":
        on = selected
        inner.append(f"<div style='position:absolute;left:582px;top:{(h - 28) // 2}px;width:28px;height:28px;'>"
                     f"{_check_svg(28, on)}</div>")
    elif kind == "radio":
        if selected:
            inner.append(f"<div style='position:absolute;left:602px;top:{(h - 8) // 2}px;width:8px;height:8px;"
                         f"border-radius:50%;background:#000;'></div>")
    if chevron:
        chev = ("<svg width='10' height='20' viewBox='0 0 10 20' style='display:block;'>"
                "<path d='M2 2 L8 10 L2 18' fill='none' stroke='#000' stroke-width='2' "
                "stroke-linecap='round' stroke-linejoin='round'/></svg>")
        inner.append(f"<div style='position:absolute;left:600px;top:{(h - 20) // 2}px;width:10px;height:20px;'>{chev}</div>")
    p.items.append(_a_div(32, y, 616, h, "".join(inner), link=link))
    p.spec.append({"kind": "table-row", "x": 32, "y": y, "w": 616, "h": h, "text": label,
                   "selected": selected, "control": kind, "chevron": chevron, "link": link or ""})


def _table_rule(p, y):
    p.box(32, y, 616, 1, bg="#000")


# ---------------------------------------------------------------------------
# 二级设置统一语言（v16）：iOS 分组卡片（受 iOS「设置」App 启发的单色墨水屏改编）
#   - 整页浅灰底（#F2F2F0）圆角 sheet；内容 = 灰色小节标题 + 白底圆角分组卡片（r=18）
#   - 卡片内行高 64，行间 1px 发丝线（左起 x=56，右侧通到卡片边）
#   - 行标签 25px 左起 x=56；选中 = 行尾黑色勾选（加粗标签）；导航行尾灰色 chevron
#   - 开关 = 56×34 胶囊（开：黑底白钮；关：浅灰底白钮）；步进 = 灰数值 + 分段圆角 −/+ 胶囊
#   - 行内单选 = 灰底胶囊分段控件（选中段白底浮起）
#   - 顶栏：白底圆形返回钮 + 居中 30px 粗体标题；底部 tab 栏白底 + 顶部发丝线
#   - 二级页按内容底对齐自适应高度（sheet_top = 1212 − (88+20+内容+20+120)）
# ---------------------------------------------------------------------------
IOS_BG = "#FFFFFF"
IOS_CARD = "#FFFFFF"
IOS_SEP = "#000000"
IOS_MUTED = "#000000"
IOS_CHEV = "#000000"
IOS_HEAD = "#000000"
CARD_X = 28
CARD_W = 624
CARD_R = 18
CARD_INSET = 28
ROW_H = 64
HEAD_H = 36
HEAD_GAP = 6
GROUP_GAP = 32
PAD = 24
HEADER_H = 88
NAV_TOP = 1092
SHEET_BOTTOM = 1212


def _sheet_top(block_h):
    """底对齐自适应 sheet 顶边：1212 − (88 header + 20 + 内容 + 20 + 120 tab 栏)。"""
    return SHEET_BOTTOM - (HEADER_H + PAD + block_h + PAD + (SHEET_BOTTOM - NAV_TOP))


def _rows_h(rows):
    return sum(r.get("h", ROW_H) for r in rows)


def _ios_gap_before(blocks, i):
    """组间距只出现在「小节标题之前」与「卡片紧跟卡片」时；标题与其卡片之间不空行。"""
    if i == 0:
        return False
    if blocks[i][0] == "sec":
        return True
    return blocks[i - 1][0] == "card"


def _ios_blocks_h(blocks):
    h = 0
    for i, (kind, payload) in enumerate(blocks):
        if _ios_gap_before(blocks, i):
            h += GROUP_GAP
        h += (HEAD_H + HEAD_GAP) if kind == "sec" else _rows_h(payload)
    return h


# 行描述构造器 -------------------------------------------------------------
def _chk(label, on=False, link=None, rh=None):
    r = {"kind": "check", "label": label, "on": on, "link": link}
    if rh:
        r["h"] = rh
    return r


def _nav(label, link=None, value=None):
    return {"kind": "nav", "label": label, "link": link, "value": value}


def _sw(label, on=False, link=None, act=None):
    r = {"kind": "switch", "label": label, "on": on, "link": link}
    if act:
        r["act"] = act
        r["link"] = link or "#"
    return r


def _stp(label, val, unit="", links=None, act=None, key=None, min_v=None, max_v=None, preview=None):
    r = {"kind": "stepper", "label": label, "val": val, "unit": unit, "links": links,
         "act": act, "key": key, "min_v": min_v, "max_v": max_v, "preview": preview}
    return r


def _seg(label, options, sel, links=None, act=None):
    r = {"kind": "seg", "label": label, "options": options, "sel": sel, "links": links}
    if act:
        r["act"] = act
    return r


def _ios_check_svg():
    return ("<svg width='26' height='26' viewBox='0 0 26 26' style='display:block;'>"
            "<path d='M4.5 13.5 L10.5 19.5 L21.5 6.5' fill='none' stroke='#000' stroke-width='3' "
            "stroke-linecap='round' stroke-linejoin='round'/></svg>")


def _ios_chevron_svg():
    return ("<svg width='12' height='22' viewBox='0 0 12 22' style='display:block;'>"
            f"<path d='M2.5 2.5 L9.5 11 L2.5 19.5' fill='none' stroke='{IOS_CHEV}' stroke-width='2.6' "
            "stroke-linecap='round' stroke-linejoin='round'/></svg>")


def _rel(x, y, w, h, inner, extra="", attrs=""):
    attr_s = (" " + attrs) if attrs else ""
    return f"<div{attr_s} style='position:absolute;left:{x}px;top:{y}px;width:{w}px;height:{h}px;{extra}'>{inner}</div>"


def _iso_sym_svg(plus):
    bar = "<line x1='7' y1='12' x2='21' y2='12' stroke='#000' stroke-width='2.6' stroke-linecap='round'/>"
    if plus:
        bar += "<line x1='14' y1='5' x2='14' y2='19' stroke='#000' stroke-width='2.6' stroke-linecap='round'/>"
    return f"<svg width='28' height='24' viewBox='0 0 28 24' style='display:block;'>{bar}</svg>"


def _seg_text_w(text, size=25):
    """估算分段文字宽：CJK 全宽、ASCII 约 0.58、空格约 0.3，避免按字数等宽导致数字段过空。"""
    w = 0.0
    for ch in text:
        if ch == " ":
            w += size * 0.30
        elif ord(ch) < 128:
            w += size * 0.58
        else:
            w += size
    return int(round(w))


def _ios_row(p, r, y, h, card_x, w):
    kind = r["kind"]
    link = r.get("link")
    label = r.get("label", "")
    right = w - 24
    lx, lw = 28, w - 28 - 64

    if kind == "stepper":
        if label:
            p.items.append(_t_div(card_x + lx, y, lw, h, label, size=25))
        sw, sh = 116, 44
        sx = card_x + right - sw
        sy = y + (h - sh) // 2
        p.box(sx, sy, sw, sh, bg="#FFFFFF", border="#000", bw=2, radius=10)
        p.box(sx + sw // 2 - 1, sy + 2, 2, sh - 4, bg="#000")
        act_step = r.get("act") == "step"
        key = r.get("key") or f"st{card_x}_{y}"
        if act_step:
            lk = ["#", "#"]
            ma = f"data-act='step' data-step-key='{key}' data-delta='-1'"
            pa = f"data-act='step' data-step-key='{key}' data-delta='1'"
        else:
            lk = r.get("links") or [p.id + ".html", p.id + ".html"]
            ma = pa = ""
        p.items.append(_a_div(sx + 4, sy, sw // 2 - 6, sh,
                              f"<div class='center-both' style='width:100%;height:100%'>{_iso_sym_svg(False)}</div>",
                              link=lk[0], attrs=ma))
        p.items.append(_a_div(sx + sw // 2 + 2, sy, sw // 2 - 6, sh,
                              f"<div class='center-both' style='width:100%;height:100%'>{_iso_sym_svg(True)}</div>",
                              link=lk[1], attrs=pa))
        vw = 150
        unit = (f"<span style='font-size:25px;color:{IOS_MUTED};margin-left:2px;'>{esc(r.get('unit', ''))}</span>"
                if r.get("unit") else "")
        val_attrs = ""
        if act_step:
            val_attrs = (f" data-step-for='{key}' data-step-val='{esc(r.get('val', ''))}'"
                         f" data-min='{r.get('min_v', 0)}' data-max='{r.get('max_v', 100)}'")
            if r.get("preview"):
                val_attrs += f" data-preview='{esc(r['preview'])}'"
        p.items.append(
            f"<div class='el'{val_attrs} style='left:{sx - 12 - vw}px;top:{y}px;width:{vw}px;height:{h}px;display:flex;"
            f"align-items:center;justify-content:flex-end;'>"
            f"<span data-step-num style='font-size:25px;color:{IOS_MUTED};line-height:1;'>{esc(r.get('val', ''))}</span>{unit}</div>")
        p.spec.append({"kind": "ios-stepper", "x": card_x, "y": y, "w": w, "h": h,
                       "text": f"{r.get('val', '')}{r.get('unit', '')}",
                       "label": label, "interactive": act_step, "min": r.get("min_v"), "max": r.get("max_v")})
        return

    inner = ""
    spec = {"kind": "ios-row", "type": kind, "x": card_x, "y": y, "w": w, "h": h,
            "text": label, "link": link or ""}

    if kind == "check":
        on = r.get("on", False)
        inner += _t_div(lx, 0, lw, h, label, size=25, bold=on)
        if on:
            inner += _rel(right - 26, (h - 26) // 2, 26, 26, _ios_check_svg())
        spec["selected"] = on
    elif kind == "nav":
        inner += _t_div(lx, 0, lw, h, label, size=25)
        val = r.get("value")
        if val:
            inner += _t_div(right - 34 - 160, 0, 160, h, val, size=25, align="right", color=IOS_MUTED)
        inner += _rel(right - 12, (h - 22) // 2, 12, 22, _ios_chevron_svg())
        spec["chevron"] = True
    elif kind == "switch":
        on = r.get("on", False)
        inner += _t_div(lx, 0, lw, h, label, size=25)
        tw, th = 56, 34
        kx = 26 if on else 4
        track = (f"<div data-track style='position:absolute;left:0;top:0;width:{tw}px;height:{th}px;border-radius:17px;"
                 f"background:{'#000' if on else '#fff'};border:2px solid #000;box-sizing:border-box;'>"
                 f"<div data-knob style='position:absolute;left:{kx - 2}px;top:2px;width:26px;height:26px;border-radius:50%;"
                 f"background:{'#fff' if on else '#000'};'></div></div>")
        inner += _rel(right - tw, (h - th) // 2, tw, th, track)
        spec["on"] = on
        spec["interactive"] = r.get("act") == "switch"
        if r.get("act") == "switch":
            attrs = f"data-act='switch' data-on='{1 if on else 0}'"
            p.items.append(_a_div(card_x, y, w, h, inner, link=link or "#", attrs=attrs))
            p.spec.append(spec)
            return
    elif kind == "seg":
        inner += _t_div(lx, 0, lw, h, label, size=25)
        opts, sel = r["options"], r.get("sel", 0)
        lks = r.get("links") or []
        act_seg = r.get("act") == "seg"
        widths = [max(52, _seg_text_w(o, 25) + 28) for o in opts]
        inset = 5
        total = sum(widths) + inset * 2
        sx = right - total
        seg_attr = " data-seg" if act_seg else ""
        seg = (f"<div style='position:absolute;left:0;top:0;width:{total}px;height:40px;border-radius:10px;"
               f"background:#fff;border:2px solid #000;box-sizing:border-box;'></div>")
        cx = inset
        for i, (o, ww) in enumerate(zip(opts, widths)):
            on = i == sel
            pill_style = ("background:#000;border-radius:7px;" if on
                          else "background:transparent;border-radius:7px;")
            lbl = _t_div(0, 0, ww, 30, o, size=25, bold=on, align="center",
                         color=("#fff" if on else "#000"))
            if act_seg:
                lk = "#"
                opt_attr = f" data-seg-opt data-on='{1 if on else 0}'"
            else:
                lk = lks[i] if i < len(lks) else None
                opt_attr = ""
            tag = "a" if lk else "div"
            href = f"href='{lk}' " if lk else ""
            seg += (f"<{tag} class='el' {href}{opt_attr} style='position:absolute;left:{cx}px;top:5px;width:{ww}px;"
                    f"height:30px;{pill_style}'>{lbl}</{tag}>")
            cx += ww
        inner += _rel(sx, (h - 40) // 2, total, 40, seg, attrs=seg_attr)
        spec["selected"] = sel
        spec["interactive"] = act_seg
        p.items.append(f"<div class='el' style='left:{card_x}px;top:{y}px;width:{w}px;height:{h}px;'>{inner}</div>")
        p.spec.append(spec)
        return

    p.items.append(_a_div(card_x, y, w, h, inner, link=link))
    p.spec.append(spec)


def _ios_card(p, y, rows, x=CARD_X, w=CARD_W):
    h = _rows_h(rows)
    p.box(x, y, w, h, bg=IOS_CARD, border="#000", bw=2, radius=CARD_R)
    cy = y
    for i, r in enumerate(rows):
        rh = r.get("h", ROW_H)
        _ios_row(p, r, cy, rh, x, w)
        if i < len(rows) - 1:
            p.box(x + CARD_INSET, cy + rh - 1, w - CARD_INSET - 24, 1, bg=IOS_SEP)
        cy += rh
    return h


def _ios_render(p, y, blocks):
    for i, (kind, payload) in enumerate(blocks):
        if _ios_gap_before(blocks, i):
            y += GROUP_GAP
        if kind == "sec":
            p.text(CARD_X + 20, y, 500, HEAD_H, payload, size=30, bold=True, color=IOS_HEAD)
            y += HEAD_H + HEAD_GAP
        else:
            y += _ios_card(p, y, payload)
    return y


def _ios_page(pid, title, entry, note, blocks, back=HOME_SET, reset=False):
    top = _sheet_top(_ios_blocks_h(blocks))
    p = _new(pid, title, entry, note, top=top, back=back, reset=reset, ios=True)
    _ios_render(p, top + HEADER_H + PAD, blocks)
    return p


def _build_footer():
    blocks = [
        ("sec", "底栏信息"),
        ("card", [
            _sw("章节名", True, "reader_set_footer.html"),
            _sw("百分比进度", True, "reader_set_footer.html"),
            _sw("页码", False, "reader_set_footer.html"),
            _sw("时间", False, "reader_set_footer.html"),
            _sw("电量", False, "reader_set_footer.html"),
        ]),
        ("sec", "信息布局"),
        ("card", [
            _chk("全部底部", True, "reader_set_footer.html"),
            _chk("上下分栏", False, "reader_set_footer.html"),
            _nav("自定义布局", "reader_set_footer_custom.html"),
        ]),
    ]
    return _ios_page(
        "reader_set_footer", "阅读设置 · 底栏信息（二级 · v16 iOS 分组卡片）",
        "kSettingsFooter（首页点击「底栏信息」进入）",
        "v16：参考 iOS 设置分组卡片——浅灰页面 + 白色圆角卡片（r=18）+ 灰色小节标题 + 发丝分隔线；"
        "开关行 56×34 胶囊；单选行尾黑勾加粗；导航行尾灰 chevron；sheet 按内容底对齐自适应高度。",
        blocks)


def _build_footer_custom():
    preview_h = 132
    row_h = 56
    block = preview_h + 24 + 42 + 6 * row_h + 28 + 60
    top = _sheet_top(block)
    p = _new("reader_set_footer_custom", "阅读设置 · 自定义布局（底栏信息下级 · v16 iOS 分组卡片）",
             "kSettingsFooterCustom（底栏信息里选「自定义布局」进入）",
             "v16：iOS 分组卡片语言——白底圆角预览卡 + 左「选择信息」/右「选择位置」两张窄卡（行尾黑勾），"
             "底部全宽黑底圆角「应用设置」主按钮；返回键回「底栏信息」。",
             top=top, back="reader_set_footer.html", reset=False, ios=True)
    y = top + HEADER_H + PAD
    p.box(CARD_X, y, CARD_W, preview_h, bg=IOS_CARD, border="#000", bw=2, radius=CARD_R)
    p.text(CARD_X + 24, y + 10, 320, 34, "百分比进度", size=25, color=IOS_MUTED)
    p.text(CARD_X + 24, y + 48, CARD_W - 48, 36, "　　渭北春天树，江东日暮云。", size=25)
    p.text(CARD_X + 24, y + 88, 320, 34, "章节名", size=25, color=IOS_MUTED)
    y += preview_h + 24

    p.text(CARD_X + 20, y, 280, 36, "选择信息", size=30, bold=True, color=IOS_HEAD)
    p.text(352 + 20, y, 280, 36, "选择位置", size=30, bold=True, color=IOS_HEAD)
    y += 42

    items = ["章节名", "百分比进度", "页码", "时间", "电量"]
    positions = ["顶部左", "顶部中", "顶部右", "底部左", "底部中", "底部右"]
    rows_l = [_chk(n, n == "章节名", "reader_set_footer_custom.html", rh=row_h) for n in items]
    rows_r = [_chk(n, n == "顶部左", "reader_set_footer_custom.html", rh=row_h) for n in positions]
    _ios_card(p, y, rows_l, x=CARD_X, w=300)
    _ios_card(p, y, rows_r, x=352, w=300)

    y += 6 * row_h + 28
    p.button(CARD_X, y, CARD_W, 60, "应用设置", link="reader_set_footer.html", size=30,
             filled=True, radius=16, bw=0)
    return p


def _build_tap_zones():
    grid_h = 3 * 176
    top = _sheet_top(grid_h)
    p1 = _new("reader_set_tap_zones", "阅读设置 · 触摸分区（二级 3×3 · v16 iOS 分组卡片）",
              "kSettingsTapZones 主态（首页点击「触摸分区」进入）",
              "v16：iOS 分组卡片语言——一张白色圆角卡片内 3×3 网格（行高 176，列宽 208），发丝线分格，动作名 25px 居中；"
              "源码默认 kDefaultCells 按列循环：左列全「上一页」、中列全「菜单」、右列全「下一页」。保留「恢复默认」。",
              top=top, back=HOME_SET, reset="self", ios=True)
    y = top + HEADER_H + PAD
    p1.box(CARD_X, y, CARD_W, grid_h, bg=IOS_CARD, border="#000", bw=2, radius=CARD_R)
    cells = ["上一页", "菜单", "下一页"] * 3
    for i, txt in enumerate(cells):
        r, c = divmod(i, 3)
        x = CARD_X + c * 208
        cy = y + r * 176
        inner = _t_div(0, 0, 208, 176, txt, size=25, align="center")
        p1.items.append(_a_div(x, cy, 208, 176, inner, link="reader_set_tap_pick.html"))
        p1.spec.append({"kind": "tap-zone-cell", "x": x, "y": cy, "w": 208, "h": 176, "text": txt,
                        "link": "reader_set_tap_pick.html"})
    for r in (1, 2):
        p1.box(CARD_X, y + r * 176, CARD_W, 1, bg=IOS_SEP)
    for c in (1, 2):
        p1.box(CARD_X + c * 208, y, 1, grid_h, bg=IOS_SEP)

    actions = ["上一页", "菜单", "下一页", "返回", "目录", "书签", "字体", "设置", "全刷一次", "无"]
    rows = [_chk(a, a == "菜单", "reader_set_tap_zones.html") for a in actions]
    p2 = _ios_page(
        "reader_set_tap_pick", "阅读设置 · 触摸分区 · 选择动作（子页 · v16 iOS 分组卡片）",
        "kSettingsTapZones 且 TapZonePickOpen()（点击某一分区格后）",
        "v16：单张白色圆角卡片内 10 个动作（行高 64，发丝线分隔），选中行尾黑勾 + 粗体；点击任一动作返回分区主态。",
        [("card", rows)], back="reader_set_tap_zones.html", reset=False)
    return p1, p2


def _build_simple_rows():
    pages = []

    # 文字排版（横排）
    p = _ios_page(
        "reader_set_writing", "阅读设置 · 文字排版（横排 · v16 iOS 分组卡片）",
        "kSettingsWriting 且 BookReaderPrefsWritingMode() == 0",
        "v16：iOS 分组卡片——「对齐方式」「文字排版」各一张双行单选卡（行尾黑勾 + 粗体），"
        "页内插图开关独立成组（单行卡片）。",
        [
            ("sec", "对齐方式"),
            ("card", [_chk("左对齐", False, "reader_set_writing.html"),
                      _chk("两端对齐", True, "reader_set_writing.html")]),
            ("sec", "文字排版"),
            ("card", [_chk("横排", True, "reader_set_writing.html"),
                      _chk("竖排", False, "reader_set_writing_vertical.html")]),
            ("card", [_sw("页内插图", True, "reader_set_writing.html")]),
        ])
    pages.append(p)

    # 文字排版（竖排多行）
    p = _ios_page(
        "reader_set_writing_vertical", "阅读设置 · 文字排版（竖排多行 · v16 iOS 分组卡片）",
        "kSettingsWriting 且 BookReaderPrefsWritingMode() == 1",
        "v16：iOS 分组卡片——竖排时多一组「文字方向」，共 3 张单选卡 + 页内插图开关卡；点「横排」回横排变体页。",
        [
            ("sec", "对齐方式"),
            ("card", [_chk("左对齐", False, "reader_set_writing_vertical.html"),
                      _chk("两端对齐", True, "reader_set_writing_vertical.html")]),
            ("sec", "文字排版"),
            ("card", [_chk("横排", False, "reader_set_writing.html"),
                      _chk("竖排", True, "reader_set_writing_vertical.html")]),
            ("sec", "文字方向"),
            ("card", [_chk("从左往右", True, "reader_set_writing_vertical.html"),
                      _chk("从右往左", False, "reader_set_writing_vertical.html")]),
            ("card", [_sw("页内插图", True, "reader_set_writing_vertical.html")]),
        ])
    pages.append(p)

    # 抗锯齿
    p = _ios_page(
        "reader_set_antialias", "阅读设置 · 抗锯齿（二级 · v16 iOS 分组卡片）",
        "kSettingsAntialias（首页点击「抗锯齿」进入）",
        "v16：iOS 分组卡片——抗锯齿开关单行卡 + 「强度」三行单选卡（弱/中/强，行尾黑勾）。",
        [
            ("card", [_sw("抗锯齿", True, "reader_set_antialias.html")]),
            ("sec", "强度"),
            ("card", [_chk("弱", False, "reader_set_antialias.html"),
                      _chk("中", False, "reader_set_antialias.html"),
                      _chk("强", True, "reader_set_antialias.html")]),
        ])
    pages.append(p)

    # 行距设置
    p = _ios_page(
        "reader_set_spacing", "阅读设置 · 行距设置（二级 · v16 iOS 分组卡片）",
        "kSettingsSpacing（首页点击「行距设置」进入）",
        "v16：iOS 分组卡片——「间距」卡 3 行步进（灰数值 + 分段 −/+ 胶囊）；「边距与缩进」卡：边距分段控件"
        "（上/下/左/右）+ 数值步进 + 首行缩进分段控件（无/1字/2字/3字）。",
        [
            ("sec", "间距"),
            ("card", [_stp("段距设置", "56", "px"),
                      _stp("字间距", "0", "px"),
                      _stp("行距", "16", "px")]),
            ("sec", "边距与缩进"),
            ("card", [_seg("边距", ["上", "下", "左", "右"], 0),
                      _stp("", "24", "px"),
                      _seg("首行缩进", ["无", "1字", "2字", "3字"], 2)]),
        ])
    pages.append(p)

    # 下划线
    p = _ios_page(
        "reader_set_underline", "阅读设置 · 下划线（二级 · v16 iOS 分组卡片）",
        "kSettingsUnderline（首页点击「下划线」进入）",
        "v16：iOS 分组卡片——「下划线」三行单选卡（无/实线/虚线，行尾黑勾）+ 上下位置步进单行卡。",
        [
            ("sec", "下划线"),
            ("card", [_chk("无", False, "reader_set_underline.html"),
                      _chk("实线", False, "reader_set_underline.html"),
                      _chk("虚线", True, "reader_set_underline.html")]),
            ("card", [_stp("上下位置", "4", "px")]),
        ])
    pages.append(p)

    # 翻页设置
    p = _ios_page(
        "reader_set_turning", "阅读设置 · 翻页设置（二级 · v16 iOS 分组卡片）",
        "kSettingsTurning（首页点击「翻页设置」进入）",
        "v16：iOS 分组卡片——「翻页设置」单选卡（直接刷新/推白翻页）+ 晃动翻页开关 + 灵敏度步进 + "
        "定时翻页开关 + 间隔步进（s）。",
        [
            ("sec", "翻页设置"),
            ("card", [_chk("直接刷新", True, "reader_set_turning.html"),
                      _chk("推白翻页", False, "reader_set_turning.html")]),
            ("card", [_sw("晃动翻页", False, "reader_set_turning.html"),
                      _stp("灵敏度", "3", "")]),
            ("card", [_sw("定时翻页", False, "reader_set_turning.html"),
                      _stp("间隔", "30", "s")]),
        ])
    pages.append(p)
    return pages


def _build_background():
    p = _ios_page(
        "reader_set_background", "阅读设置 · 阅读背景（二级 · v16 iOS 分组卡片）",
        "kSettingsBackground（首页点击「阅读背景」进入）",
        "v16：iOS 分组卡片——「阅读背景」四行卡：关闭（黑勾）/方格/点阵 + 「自定义」导航行（灰 chevron → 阅读壁纸屏）。",
        [
            ("sec", "阅读背景"),
            ("card", [_chk("关闭", True, "reader_set_background.html"),
                      _chk("方格", False, "reader_set_background.html"),
                      _chk("点阵", False, "reader_set_background.html"),
                      _nav("自定义", "wallpaper_reading.html")]),
        ])
    return p


# ---------------------------------------------------------------------------
# v17 标签页统一语言（字体 / 听书 / 音色 / 自定义定时 / 书签 / 目录）
#   - 与阅读设置同一套 iOS 分组卡片：圆角 24 浮层 + 圆角 18 卡片 + 1px 发丝线
#   - 控件按下即时切换控件态；正文预览/重排延迟刷新（原型内联脚本演示延迟）
# ---------------------------------------------------------------------------
TOC_CHAPTERS = [
    ("第一章", "不消费的开始"),
    ("第二章", "清点你的物品"),
    ("第三章", "衣物与衣橱"),
    ("第四章", "厨房与饮食"),
    ("第五章", "数字与生活"),
    ("第六章", "工作与金钱"),
    ("第七章", "一年之后"),
]
VOICE_NAMES = ["晓辰", "云希", "晓晓", "云扬", "晓伊", "云夏"]
BOOKMARK_ROWS = [
    ("人一旦开始计较真正拥有的东西，就会发现欲望原本比货架上的商品少得多。", "第 12 页"),
    ("她合上抽屉，把去年买的还没拆封的盒子一件件放回桌面。", "第 38 页"),
    ("如果一年之内不添一件新的东西，日子会变成什么样？", "第 76 页"),
    ("窗外的雨没有停的意思，远处车灯在水汽里散开，像一行行拉长的句子。", "第 128 页"),
]

V17_STYLE = ("<style>"
             "[data-font-row],[data-voice-row],[data-bm-row],[data-act],[data-seg-opt]{cursor:pointer;}"
             "</style>")

V17_SCRIPT = """<script data-sheet-top="__SHEET_TOP__">
(function(){
  var root = document.getElementById('screen');
  if (!root) return;
  var scriptEl = document.currentScript;
  var sheetTop = 360;
  if (scriptEl) sheetTop = parseInt(scriptEl.getAttribute('data-sheet-top'), 10) || 360;
  var sizeTimer = null, familyTimer = null;
  function previewLines(){
    var out = [];
    var kids = root.children;
    for (var i = 0; i < kids.length; i++){
      var el = kids[i];
      if (el.classList && el.classList.contains('txt')){
        var lt = parseInt(el.style.left, 10);
        var tp = parseInt(el.style.top, 10);
        if (lt === 32 && tp <= sheetTop - 16) out.push(el);
      }
    }
    return out;
  }
  function applyPreviewSize(){
    var holder = root.querySelector('[data-step-for="fontsize"]');
    if (!holder) return;
    var v = parseInt(holder.getAttribute('data-step-val'), 10) || 40;
    var lines = previewLines();
    var size = Math.max(16, Math.round(v * 40 / 52));
    var pitch = Math.round(size * 1.55);
    for (var i = 0; i < lines.length; i++){
      var y = 88 + i * pitch;
      var show = (y + size <= sheetTop - 12);
      lines[i].style.display = show ? 'flex' : 'none';
      lines[i].style.top = y + 'px';
      lines[i].style.fontSize = size + 'px';
      lines[i].style.height = (size + 8) + 'px';
    }
  }
  function schedulePreview(){
    clearTimeout(sizeTimer);
    sizeTimer = setTimeout(applyPreviewSize, 280);
  }
  function scheduleFamily(family){
    clearTimeout(familyTimer);
    familyTimer = setTimeout(function(){
      var lines = previewLines();
      for (var i = 0; i < lines.length; i++) lines[i].style.fontFamily = family;
    }, 300);
  }
  function setFontRow(row, on){
    row.setAttribute('data-selected', on ? '1' : '0');
    var nm = row.querySelector('[data-name]');
    if (nm) nm.classList.toggle('b', on);
    var chk = row.querySelector('[data-check]');
    if (chk) chk.style.display = on ? 'block' : 'none';
    var off = row.querySelector('[data-chk="off"]');
    var onc = row.querySelector('[data-chk="on"]');
    if (off) off.style.display = on ? 'none' : 'block';
    if (onc) onc.style.display = on ? 'block' : 'none';
  }
  function setVoiceRow(row, on){
    row.setAttribute('data-selected', on ? '1' : '0');
    var nm = row.querySelector('[data-voice-name]');
    if (nm) nm.classList.toggle('b', on);
    var chk = row.querySelector('[data-voice-check]');
    if (chk) chk.style.display = on ? 'block' : 'none';
  }
  function setBmRow(row, on){
    row.setAttribute('data-selected', on ? '1' : '0');
    var off = row.querySelector('[data-chk="off"]');
    var onc = row.querySelector('[data-chk="on"]');
    if (off) off.style.display = on ? 'none' : 'block';
    if (onc) onc.style.display = on ? 'block' : 'none';
  }
  function updateMultiTitle(){
    var t = root.querySelector('[data-sheet-title]');
    if (!t) return;
    var sel = root.querySelectorAll('[data-font-row][data-selected="1"]');
    t.textContent = '已选 ' + sel.length;
  }
  function updateBmTitle(){
    var t = root.querySelector('[data-sheet-title]');
    if (!t) return;
    var sel = root.querySelectorAll('[data-bm-row][data-selected="1"]');
    t.textContent = '已选 ' + sel.length + ' 项';
  }
  root.addEventListener('click', function(e){
    var t = e.target;
    if (!t || !t.closest) return;
    var sw = t.closest('[data-act="switch"]');
    if (sw){
      e.preventDefault();
      var on = sw.getAttribute('data-on') !== '1';
      sw.setAttribute('data-on', on ? '1' : '0');
      var track = sw.querySelector('[data-track]');
      var knob = sw.querySelector('[data-knob]');
      if (track) track.style.background = on ? '#000' : '#fff';
      if (knob){
        knob.style.left = on ? '24px' : '2px';
        knob.style.background = on ? '#fff' : '#000';
      }
      return;
    }
    var sa = t.closest('[data-act="select-all"]');
    if (sa){
      e.preventDefault();
      var frows = root.querySelectorAll('[data-font-row]');
      for (var i = 0; i < frows.length; i++) setFontRow(frows[i], true);
      if (frows.length) updateMultiTitle();
      var brows = root.querySelectorAll('[data-bm-row]');
      for (var j = 0; j < brows.length; j++) setBmRow(brows[j], true);
      if (brows.length) updateBmTitle();
      return;
    }
    var opt = t.closest('[data-seg-opt]');
    if (opt){
      e.preventDefault();
      var seg = opt.closest('[data-seg]');
      if (!seg) return;
      var opts = seg.querySelectorAll('[data-seg-opt]');
      for (var k = 0; k < opts.length; k++){
        var o = opts[k];
        var isOn = (o === opt);
        o.setAttribute('data-on', isOn ? '1' : '0');
        o.style.background = isOn ? '#000' : 'transparent';
        var lbl = o.firstElementChild;
        if (lbl){
          lbl.classList.toggle('b', isOn);
          lbl.style.color = isOn ? '#fff' : '#000';
        }
      }
      return;
    }
    var step = t.closest('[data-act="step"]');
    if (step){
      e.preventDefault();
      var key = step.getAttribute('data-step-key');
      var holder = root.querySelector('[data-step-for="' + key + '"]');
      if (!holder) return;
      var val = parseInt(holder.getAttribute('data-step-val'), 10) || 0;
      var min = parseInt(holder.getAttribute('data-min'), 10);
      var max = parseInt(holder.getAttribute('data-max'), 10);
      var delta = parseInt(step.getAttribute('data-delta'), 10) || 0;
      var next = Math.max(min, Math.min(max, val + delta));
      if (next === val) return;
      holder.setAttribute('data-step-val', String(next));
      var num = holder.querySelector('[data-step-num]');
      if (num) num.textContent = String(next);
      if (holder.getAttribute('data-preview') === 'font') schedulePreview();
      return;
    }
    var fr = t.closest('[data-font-row]');
    if (fr){
      e.preventDefault();
      var multi = fr.getAttribute('data-multi') === '1';
      var rows = root.querySelectorAll('[data-font-row]');
      if (multi){
        setFontRow(fr, fr.getAttribute('data-selected') !== '1');
        updateMultiTitle();
      } else {
        for (var m = 0; m < rows.length; m++) setFontRow(rows[m], rows[m] === fr);
        scheduleFamily(fr.getAttribute('data-family') || 'sans-serif');
      }
      return;
    }
    var pv = t.closest('[data-preview-voice]');
    if (pv){
      e.preventDefault();
      if (pv.getAttribute('data-busy') === '1') return;
      pv.setAttribute('data-busy', '1');
      var old = pv.textContent;
      pv.textContent = '试听中';
      setTimeout(function(){ pv.textContent = old; pv.removeAttribute('data-busy'); }, 1000);
      return;
    }
    var vr = t.closest('[data-voice-row]');
    if (vr){
      var vrows = root.querySelectorAll('[data-voice-row]');
      for (var n = 0; n < vrows.length; n++) setVoiceRow(vrows[n], vrows[n] === vr);
      return;
    }
    var br = t.closest('[data-bm-row]');
    if (br){
      setBmRow(br, br.getAttribute('data-selected') !== '1');
      updateBmTitle();
      return;
    }
  });
})();
</script>"""


def _v17_interact(p, top):
    p.items.append(V17_STYLE)
    p.items.append(V17_SCRIPT.replace("__SHEET_TOP__", str(int(top))))


def _v17_message_page(pid, title, entry, note, message, tab, back, card_h, reset=False):
    """空/加载/失败占位：与卡片同尺寸的白色圆角卡片内居中 25px 提示。"""
    top = _sheet_top(card_h)
    p = _new(pid, title, entry, note, top=top, back=back, reset=reset, tab=tab, ios=True)
    y = top + HEADER_H + PAD
    p.box(CARD_X, y, CARD_W, card_h, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    p.items.append(f"<div class='el center-both' style='left:{CARD_X}px;top:{y}px;width:{CARD_W}px;"
                   f"height:{card_h}px;font-size:25px;'>{esc(message)}</div>")
    p.spec.append({"kind": "v17-empty", "x": CARD_X, "y": y, "w": CARD_W, "h": card_h, "text": message})
    return p


def _v17_side_indicator(p, y0, y1, page=0, count=2, inset=6):
    """右侧页边 4px 圆头竖条页码：每页一段、当前位置随翻页滑动（与首页滚动条同语言）。"""
    if count <= 1:
        return
    top = y0 + inset
    bottom = y1 - inset
    track = bottom - top
    length = max(18, int(round(track / float(count))))
    y = top + int(round((track - length) * page / float(max(1, count - 1))))
    p.items.append(f"<div class='el' style='left:660px;top:{y}px;width:4px;height:{length}px;"
                   f"border-radius:2px;background:#000;'></div>")
    p.spec.append({"kind": "page-indicator", "x": 660, "y": y, "w": 4, "h": length,
                   "page": page, "count": count, "axis": "vertical"})


def _font_family(name, meta):
    if "EF" in meta:
        return "serif"
    n = name.lower()
    if "mono" in n:
        return "monospace"
    if "serif" in n or "song" in n or "wenkai" in n:
        return "serif"
    return "sans-serif"


def _v17_font_card(p, y, entries, selected, multi=False, mode="single", box_h=None):
    rows_h = len(entries) * ROW_H
    total = box_h if box_h is not None else (rows_h if multi else rows_h + ROW_H)
    p.box(CARD_X, y, CARD_W, total, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    for i, (name, meta) in enumerate(entries):
        ry = y + i * ROW_H
        on = i in selected
        ef = meta.startswith("EF")
        fam = _font_family(name, meta)
        if multi:
            link = "#"
            attrs = (f"data-font-row data-multi='1' data-selected='{1 if on else 0}' data-ef='{1 if ef else 0}' "
                     f"data-name='{esc(name)}' data-family='{esc(fam)}'")
        elif mode == "single":
            if ef:
                link = FONT_EF
                attrs = f"data-ef='1'"
            else:
                link = "#"
                attrs = (f"data-font-row data-multi='0' data-selected='{1 if on else 0}' data-ef='0' "
                         f"data-name='{esc(name)}' data-family='{esc(fam)}'")
        elif mode == "ef":
            link = None if ef else FONT
            attrs = ""
        else:
            link = None
            attrs = ""
        inner = []
        if multi:
            inner.append(_rel(28, 18, 28, 28,
                              f"<div data-chk='off' style='display:{'none' if on else 'block'};width:28px;height:28px;'>"
                              f"{_check_svg(28, False)}</div>"
                              f"<div data-chk='on' style='display:{'block' if on else 'none'};width:28px;height:28px;'>"
                              f"{_check_svg(28, True)}</div>"))
            name_x, name_w = 72, 378
        else:
            inner.append(_rel(574, 19, 26, 26,
                              f"<div data-check style='display:{'block' if on else 'none'};width:26px;height:26px;'>"
                              f"{_ios_check_svg()}</div>"))
            name_x, name_w = 28, 422
        inner.append(_t_div(name_x, 0, name_w, ROW_H, name, size=25, bold=on, attrs="data-name"))
        inner.append(_t_div(462, 0, 100, ROW_H, meta, size=25, align="right", color=IOS_MUTED))
        p.items.append(_a_div(CARD_X, ry, CARD_W, ROW_H, "".join(inner), link=link, attrs=attrs))
        p.spec.append({"kind": "v17-font-row", "x": CARD_X, "y": ry, "w": CARD_W, "h": ROW_H,
                       "text": name, "meta": meta, "selected": on, "multi": multi, "link": link or ""})
        if (not multi) or i < len(entries) - 1:
            p.box(CARD_X + CARD_INSET, ry + ROW_H - 1, CARD_W - CARD_INSET - 24, 1, bg=IOS_SEP)
    return total


def _v17_disabled_stepper(p, y, label, val, unit="px"):
    lx, lw = 28, CARD_W - 28 - 64
    p.items.append(_t_div(CARD_X + lx, y, lw, ROW_H, label, size=25))
    sw, sh = 116, 44
    sx = CARD_X + (CARD_W - 24) - sw
    sy = y + (ROW_H - sh) // 2
    p.items.append(f"<div class='el' style='left:{sx}px;top:{sy}px;width:{sw}px;height:{sh}px;"
                   f"border:2px dashed #000;border-radius:10px;box-sizing:border-box;background:#fff;'></div>")
    p.items.append(f"<div class='el center-both' style='left:{sx + 4}px;top:{sy}px;width:52px;height:{sh}px;'>"
                   f"{_iso_sym_svg(False)}</div>")
    p.items.append(f"<div class='el center-both' style='left:{sx + 60}px;top:{sy}px;width:52px;height:{sh}px;'>"
                   f"{_iso_sym_svg(True)}</div>")
    vw = 150
    p.items.append(f"<div class='el' style='left:{sx - 12 - vw}px;top:{y}px;width:{vw}px;height:{ROW_H}px;"
                   f"display:flex;align-items:center;justify-content:flex-end;'>"
                   f"<span style='font-size:25px;color:{IOS_MUTED};line-height:1;'>{esc(val)}</span>"
                   f"<span style='font-size:25px;color:{IOS_MUTED};margin-left:2px;'>{esc(unit)}</span></div>")
    p.spec.append({"kind": "ios-stepper", "x": CARD_X, "y": y, "w": CARD_W, "h": ROW_H,
                   "text": f"{val}{unit}", "label": label, "disabled": True})


def _build_font_pages():
    pages = []
    entries = FONTS[:8]
    common = ("v17 统一语言：白底 2px 黑框圆角浮层（r=24）+ 白底 2px 黑框圆角卡片（r=18）；"
              "顶栏圆形返回钮 + 居中 30px 粗体标题 + 右侧纯文字「恢复默认」；行高 64、行间 1px 发丝线"
              "（左缩进 28、右缩进 24）；字体名 25px（选中粗体），右侧 25px 格式 TTF/OTF/EF，行尾 26px 黑勾；"
              "字号步进为卡内最后一行（116×44 描边胶囊 −/+）；右侧 4px 圆头竖条页码。"
              "按下字体行/步进即时切换控件态，预览字体族与字号延迟 280–300ms 刷新（原型内联脚本演示）。")
    total_h = len(entries) * ROW_H + ROW_H
    top = _sheet_top(total_h)

    p = _new("reader_font", "选择字体（v17 分组卡片 · 即时控件态 + 延迟预览）",
             "reader_tab = 1，非 font_multi（点底部「字体」进入）",
             common + " 普通页：8 行字体 + 字号行同卡（52px）；点普通字体行立刻移动黑勾/加粗，"
             "点 EF 行进入 40px 虚线禁用态页。",
             top=top, back=READER, reset="self", tab=1, ios=True, mark_title=True)
    y = top + HEADER_H + PAD
    _v17_font_card(p, y, entries, {0}, multi=False, mode="single", box_h=total_h)
    _ios_row(p, _stp("字号", "52", "px", act="step", key="fontsize", min_v=20, max_v=80, preview="font"),
             y + len(entries) * ROW_H, ROW_H, CARD_X, CARD_W)
    _v17_side_indicator(p, y, y + len(entries) * ROW_H, page=0, count=2)
    _v17_interact(p, top)
    pages.append(p)

    multi_top = _sheet_top(len(entries) * ROW_H)
    p = _new("reader_font_multi", "字体多选（v17 分组卡片 · 已选 2）",
             "reader_tab = 1 且 settings.font_multi（长按进入多选）",
             common + " 多选态：行首 28px 勾选圆（选中黑底白勾），名称 25px 粗体；"
             "底部替换为 取消 / 全选 / 删除 动作栏（全选即时勾选并更新标题计数）。",
             top=multi_top, back=READER, multi=True, tab=1, ios=True, mark_title=True,
             multi_links=(FONT, FONT_MULTI, FONT_MULTI),
             multi_attrs=("", "data-act='select-all'", ""))
    y = multi_top + HEADER_H + PAD
    _v17_font_card(p, y, entries, {0, 3}, multi=True, mode="multi")
    _v17_side_indicator(p, y, y + len(entries) * ROW_H, page=0, count=2)
    _v17_interact(p, multi_top)
    pages.append(p)

    p = _new("reader_font_ef", "选择字体（EF 位图字体 · 虚线禁用态）",
             "reader_tab = 1 且选中 .ef 字体（BookReaderPrefsFontSize() == 0）",
             common + " EF 位图页：字号步进改为 2px 虚线描边胶囊（不画实心中缝），仍显示 40 px；"
             "FZShuSong-Z01S 行选中；点任一 TTF/OTF 行返回可调字号页。",
             top=top, back=READER, reset=FONT, tab=1, ios=True)
    y = top + HEADER_H + PAD
    _v17_font_card(p, y, entries, {7}, multi=False, mode="ef", box_h=total_h)
    _v17_disabled_stepper(p, y + len(entries) * ROW_H, "字号", "40", "px")
    _v17_side_indicator(p, y, y + len(entries) * ROW_H, page=0, count=2)
    pages.append(p)

    pages.append(_v17_message_page(
        "reader_font_empty", "选择字体（加载中 / 无可用字体占位）",
        "reader_tab = 1 且 font_scan_loading / font_scan_failed / 列表为空",
        "占位态沿用 v17 卡片骨架：与 8 行字体区同高（512）的白色圆角卡片内居中 25px 提示；"
        "加载中显示「字体加载中…」，失败显示存储错误文案，空列表显示「无可用字体」。",
        "字体加载中…", 1, READER, len(entries) * ROW_H, reset="self"))
    return pages


def _build_audiobook_pages():
    pages = []
    blocks = [
        ("sec", "听书"),
        ("card", [
            _sw("听书开关", True, act="switch"),
            _stp("语速调节", "5", "", act="step", key="speed", min_v=0, max_v=15),
        ]),
        ("sec", "音色"),
        ("card", [
            _nav("音色切换", VOICES, value="晓辰"),
        ]),
        ("sec", "定时"),
        ("card", [
            _seg("定时", ["关", "30 分钟", "1 小时", "自定义"], 0, act="seg"),
            _nav("自定义时长", TIMER, value="1 小时 30 分钟"),
        ]),
    ]
    top = _sheet_top(_ios_blocks_h(blocks))
    p = _new("book_audiobook", "听书（v17 分组卡片 · 开关即时反馈）",
             "reader_tab = kTabAudiobook，非音色/非自定义定时子页",
             "v17：与阅读设置同一套 iOS 分组卡片——「听书」卡（开关 56×34 + 语速步进 0–15）、"
             "「音色」卡（导航行，值=当前音色）、「定时」卡（四段分段胶囊 关/30 分钟/1 小时/自定义 + 自定义时长导航行）。"
             "开关/分段/步进按下即切换控件态并即时重绘（原型可点按体验）；播报与正文预览按需延迟。",
             top=top, back=READER, reset="self", tab=2, ios=True, mark_title=True)
    _ios_render(p, top + HEADER_H + PAD, blocks)
    _v17_interact(p, top)
    pages.append(p)

    # 选择音色
    rows_n = len(VOICE_NAMES)
    h = HEAD_H + HEAD_GAP + rows_n * ROW_H
    top = _sheet_top(h)
    p = _new("book_audiobook_voices", "选择音色（v17 分组卡片 · 6 行/页）",
             "kTabAudiobook 且 audiobook_voice_picker（听书页点「音色切换」进入）",
             "v17：小节标题「共 18 种」替代旧版标题旁小字（1-bit 更清晰）；单张卡片 6 行/页，"
             "行高 64、发丝线分隔；行内左侧 25px 音色名、右侧 88×40 描边「试听」胶囊，选中行加粗 + 行尾黑勾；"
             "整页手势翻页，右侧 4px 竖条页码（共 3 页）；点行即时切换选中，试听按钮即时进入「试听中」再恢复。",
             top=top, back=AUDIO, tab=2, ios=True, mark_title=True)
    y = top + HEADER_H + PAD
    p.text(CARD_X + 20, y, 500, HEAD_H, "共 18 种", size=30, bold=True, color=IOS_HEAD)
    y += HEAD_H + HEAD_GAP
    p.box(CARD_X, y, CARD_W, rows_n * ROW_H, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    for i, name in enumerate(VOICE_NAMES):
        ry = y + i * ROW_H
        on = i == 0
        inner = []
        inner.append(_t_div(28, 0, 420, ROW_H, name, size=25, bold=on, attrs="data-voice-name"))
        inner.append(_rel(574, 19, 26, 26,
                          f"<div data-voice-check style='display:{'block' if on else 'none'};width:26px;height:26px;'>"
                          f"{_ios_check_svg()}</div>"))
        inner.append(f"<a class='el center-both' href='#' data-preview-voice style='left:472px;top:12px;width:88px;"
                     f"height:40px;border:2px solid #000;border-radius:10px;box-sizing:border-box;"
                     f"font-size:25px;'>试听</a>")
        p.items.append(_a_div(CARD_X, ry, CARD_W, ROW_H, "".join(inner), link=None,
                              extra="cursor:pointer;",
                              attrs=f"data-voice-row data-selected='{1 if on else 0}'"))
        p.spec.append({"kind": "v17-voice-row", "x": CARD_X, "y": ry, "w": CARD_W, "h": ROW_H,
                       "text": name, "selected": on})
        if i < rows_n - 1:
            p.box(CARD_X + CARD_INSET, ry + ROW_H - 1, CARD_W - CARD_INSET - 24, 1, bg=IOS_SEP)
    _v17_side_indicator(p, y, y + rows_n * ROW_H, page=0, count=3)
    _v17_interact(p, top)
    pages.append(p)

    pages.append(_v17_message_page(
        "book_audiobook_voices_empty", "选择音色（加载中 / 失败占位）",
        "kTabAudiobook 且 audiobook_voice_picker，音色目录为空",
        "占位态：与 6 行音色卡同高（384）的白色圆角卡片内居中 25px 提示「加载中...」；失败时文案沿用现有 OTA 检测失败提示并配合 toast。",
        "加载中...", 2, AUDIO, rows_n * ROW_H))

    # 自定义定时
    blocks = [
        ("sec", "定时时长"),
        ("card", [
            _stp("小时", "1", "", act="step", key="timer-h", min_v=0, max_v=23),
            _stp("分钟", "30", "", act="step", key="timer-m", min_v=0, max_v=59),
        ]),
    ]
    top = _sheet_top(_ios_blocks_h(blocks))
    p = _new("book_audiobook_timer", "听书自定义定时（v17 分组卡片）",
             "kTabAudiobook 且 audiobook_custom_timer_picker（听书页点「自定义时长」进入）",
             "v17：小节标题「定时时长」+ 单卡两行（小时/分钟）步进；−/+ 按下即时更新数值并写回配置，"
             "关闭子页后听书页定时分段选中「自定义」并同步显示时长。",
             top=top, back=AUDIO, tab=2, ios=True)
    _ios_render(p, top + HEADER_H + PAD, blocks)
    _v17_interact(p, top)
    pages.append(p)
    return pages


def _bookmark_row_inner(text, page_label, multi=False, selected=False):
    inner = []
    if multi:
        inner.append(_rel(28, 46, 28, 28,
                          f"<div data-chk='off' style='display:{'none' if selected else 'block'};width:28px;height:28px;'>"
                          f"{_check_svg(28, False)}</div>"
                          f"<div data-chk='on' style='display:{'block' if selected else 'none'};width:28px;height:28px;'>"
                          f"{_check_svg(28, True)}</div>"))
        tx, tw = 72, 528
    else:
        tx, tw = 28, 548
    inner.append(f"<div style='position:absolute;left:{tx}px;top:16px;width:{tw}px;height:68px;font-size:25px;"
                 f"line-height:34px;overflow:hidden;display:-webkit-box;-webkit-line-clamp:2;"
                 f"-webkit-box-orient:vertical;color:#000;'>{esc(text)}</div>")
    inner.append(_t_div(tx, 88, tw, 28, page_label, size=25, color=IOS_MUTED))
    return "".join(inner)


def _build_bookmark_pages():
    pages = []
    rows_n = len(BOOKMARK_ROWS)
    row_h = 120
    h = rows_n * row_h
    top = _sheet_top(h)
    p = _new("reader_bookmarks", "书签（v17 分组卡片 · 摘录两行 + 页码）",
             "reader_tab = kTabBookmark，非 bookmark_multi",
             "v17：单张卡片 4 行/页，行高 120：摘录 25px/34px 两行截断 + 底部 25px 页码；"
             "点行跳转正文；顶栏右侧纯文字「多选」进入多选（固件长按同样进入）；"
             "整页手势翻页，右侧 4px 竖条页码。",
             top=top, back=READER, tab=3, ios=True, right_text="多选", right_link=BM_MULTI)
    y = top + HEADER_H + PAD
    p.box(CARD_X, y, CARD_W, h, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    for i, (text, page_label) in enumerate(BOOKMARK_ROWS):
        ry = y + i * row_h
        inner = _bookmark_row_inner(text, page_label)
        p.items.append(_a_div(CARD_X, ry, CARD_W, row_h, inner, link=READER))
        p.spec.append({"kind": "v17-bookmark-row", "x": CARD_X, "y": ry, "w": CARD_W, "h": row_h,
                       "text": text, "meta": page_label, "link": READER})
        if i < rows_n - 1:
            p.box(CARD_X + CARD_INSET, ry + row_h - 1, CARD_W - CARD_INSET - 24, 1, bg=IOS_SEP)
    _v17_side_indicator(p, y, y + h, page=0, count=3)
    pages.append(p)

    mtop = _sheet_top(h)
    p = _new("reader_bookmarks_multi", "书签多选（v17 分组卡片 · 已选 2 项）",
             "kTabBookmark 且 bookmark_multi（长按书签或顶栏「多选」进入）",
             "v17 多选态：行首 28px 勾选圆替代旧版黑点，摘录右移；标题居中显示「已选 N 项」并随勾选即时更新；"
             "底部动作栏 取消 / 全选 / 删除（全选即时勾选全部并更新计数）。",
             top=mtop, back=READER, multi=True, tab=3, ios=True, mark_title=True,
             multi_links=(BOOKMARKS, "#", BOOKMARKS),
             multi_attrs=("", "data-act='select-all'", ""))
    y = mtop + HEADER_H + PAD
    p.box(CARD_X, y, CARD_W, h, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    sel = {0, 2}
    for i, (text, page_label) in enumerate(BOOKMARK_ROWS):
        ry = y + i * row_h
        on = i in sel
        inner = _bookmark_row_inner(text, page_label, multi=True, selected=on)
        p.items.append(_a_div(CARD_X, ry, CARD_W, row_h, inner, link=None, extra="cursor:pointer;",
                              attrs=f"data-bm-row data-selected='{1 if on else 0}'"))
        p.spec.append({"kind": "v17-bookmark-row", "x": CARD_X, "y": ry, "w": CARD_W, "h": row_h,
                       "text": text, "meta": page_label, "multi": True, "selected": on})
        if i < rows_n - 1:
            p.box(CARD_X + CARD_INSET, ry + row_h - 1, CARD_W - CARD_INSET - 24, 1, bg=IOS_SEP)
    _v17_side_indicator(p, y, y + h, page=0, count=3)
    _v17_interact(p, mtop)
    pages.append(p)

    pages.append(_v17_message_page(
        "reader_bookmarks_empty", "书签（暂无书签占位）",
        "kTabBookmark 且 BookmarkStore().Entries() 为空",
        "占位态：高 192 的白色圆角卡片内居中 25px 提示「暂无书签」；读取错误时替换为错误文案（同位置）。",
        "暂无书签", 3, READER, 192))
    return pages


def _mini_cover_svg(w=64, h=88):
    return (f"<svg width='{w}' height='{h}' viewBox='0 0 {w} {h}' style='display:block;'>"
            f"<rect x='1.5' y='1.5' width='{w-3}' height='{h-3}' rx='7' fill='#fff' stroke='#000' stroke-width='2'/>"
            f"<line x1='17' y1='4' x2='17' y2='{h-4}' stroke='#000' stroke-width='2'/>"
            f"<rect x='25' y='24' width='26' height='4' fill='#000'/>"
            f"<rect x='25' y='34' width='18' height='4' fill='#000'/>"
            f"<rect x='25' y='44' width='24' height='4' fill='#000'/>"
            f"<line x1='25' y1='64' x2='51' y2='64' stroke='#000' stroke-width='2'/>"
            f"</svg>")


def _build_toc_pages():
    pages = []
    info_h = 120
    rows_n = len(TOC_CHAPTERS)
    block_h = info_h + GROUP_GAP + rows_n * ROW_H
    top = _sheet_top(block_h)
    p = _new("book_toc", "目录（v17 分组卡片 · 图书信息 + 章节卡）",
             "reader_tab = 0（点底部「目录」进入）",
             "v17：图书信息卡（64×88 极简封面 + 书名 30px 粗体 + 作者 25px，高 120）+ 章节卡（行高 64、发丝线分隔）；"
             "章节行左 84px 章序号列 + 章节名 25px，当前章加粗 + 行尾黑勾；整页手势翻页，右侧 4px 竖条页码；"
             "列表为空/识别中时在同位置卡片居中显示「暂无目录」/「目录识别中…」。",
             top=top, back=READER, tab=0, ios=True)
    y = top + HEADER_H + PAD
    p.box(CARD_X, y, CARD_W, info_h, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    p.items.append(f"<div class='el' style='left:{CARD_X + 24}px;top:{y + 16}px;width:64px;height:88px;'>"
                   f"{_mini_cover_svg()}</div>")
    p.spec.append({"kind": "v17-book-cover", "x": CARD_X + 24, "y": y + 16, "w": 64, "h": 88})
    p.text(CARD_X + 112, y + 20, CARD_W - 112 - 24, 40, "不消费的一年", size=30, bold=True)
    p.text(CARD_X + 112, y + 68, CARD_W - 112 - 24, 34, "李梦 著", size=25)
    cy = y + info_h + GROUP_GAP
    p.box(CARD_X, cy, CARD_W, rows_n * ROW_H, bg="#FFFFFF", border="#000", bw=2, radius=CARD_R)
    for i, (ordinal, name) in enumerate(TOC_CHAPTERS):
        ry = cy + i * ROW_H
        cur = i == 0
        inner = []
        inner.append(_t_div(28, 0, 84, ROW_H, ordinal, size=25, bold=cur))
        inner.append(_t_div(120, 0, 442, ROW_H, name, size=25, bold=cur))
        if cur:
            inner.append(_rel(574, 19, 26, 26,
                              f"<div style='width:26px;height:26px;'>{_ios_check_svg()}</div>"))
        p.items.append(_a_div(CARD_X, ry, CARD_W, ROW_H, "".join(inner), link=READER))
        p.spec.append({"kind": "v17-toc-row", "x": CARD_X, "y": ry, "w": CARD_W, "h": ROW_H,
                       "ordinal": ordinal, "text": name, "selected": cur, "link": READER})
        if i < rows_n - 1:
            p.box(CARD_X + CARD_INSET, ry + ROW_H - 1, CARD_W - CARD_INSET - 24, 1, bg=IOS_SEP)
    _v17_side_indicator(p, cy, cy + rows_n * ROW_H, page=0, count=4)
    pages.append(p)

    pages.append(_v17_message_page(
        "book_toc_empty", "目录（识别中 / 暂无目录占位）",
        "reader_tab = 0 且 TocCount() == 0",
        "占位态：与章节卡同高（448）的白色圆角卡片内居中 25px 提示；识别中显示「目录识别中…」，无目录显示「暂无目录」。",
        "目录识别中…", 0, READER, rows_n * ROW_H))
    return pages


def build_reader_settings_quiet_pages():
    pages = []
    pages.extend(_build_toc_pages())
    pages.extend(_build_font_pages())
    pages.extend(_build_audiobook_pages())
    pages.extend(_build_bookmark_pages())
    pages.append(_build_home())
    pages.append(_build_rotation())
    pages.append(_build_footer())
    pages.append(_build_footer_custom())
    p_tz, p_tp = _build_tap_zones()
    pages.extend([p_tz, p_tp])
    pages.append(_build_background())
    pages.extend(_build_simple_rows())
    # 五个标签页 → 设置首页 → 二级设置页
    order = [
        "book_toc", "book_toc_empty", "reader_font", "reader_font_multi", "reader_font_ef",
        "reader_font_empty", "book_audiobook", "book_audiobook_voices",
        "book_audiobook_voices_empty", "book_audiobook_timer",
        "reader_bookmarks", "reader_bookmarks_multi", "reader_bookmarks_empty",
        "book_settings", "reader_set_rotation", "reader_set_footer", "reader_set_footer_custom",
        "reader_set_tap_zones", "reader_set_tap_pick", "reader_set_background",
        "reader_set_writing", "reader_set_writing_vertical", "reader_set_antialias",
        "reader_set_spacing", "reader_set_underline", "reader_set_turning",
    ]
    by_id = {p.id: p for p in pages}
    return [by_id[i] for i in order]
