"""书架候选：留白·静读系列（封面网格 / 列表模式 / 多选态）。

与首页 book_home_quiet 同一套网格与圆角语言：
- MX=32, MW=616（右边界 x=648），三列列中心与首页「最近阅读」三列完全一致（x=32/244/456）。
- 取消原版仿木立体隔板、点阵底座、封面常驻 28px 多选偏移与 57px 跨边大圆圈。
- 封面统一 r=14 + 2px 细框（172x240，5:7 比例），四角等宽圆角。
- 0 条横向分割线、0 个卡片外框；列表行靠「图标列 / 文字列 / 右侧数值列」三列对齐，去掉 2.4 MB/47.0% 斜杠拼接。
"""
from html import escape as esc

from ui_kit import Page, sx, CW
from page_book_quiet import art_cover, pill_bar

G_BOOK = "阅读应用"

GRID = "bookshelf_quiet.html"
LIST = "bookshelf_quiet_list.html"
SELECT = "bookshelf_quiet_select.html"
HOME_QUIET = "book_home_quiet.html"
READER = "book_reader.html"


def _chevron_left(p, x, y, w=44, h=44, link=None):
    svg = (f"<svg width='{w}' height='{h}' viewBox='0 0 {w} {h}' style='display:block;'>"
           f"<path d='M {x*0 + w*0.60:.1f} {h*0.22:.1f} L {w*0.32:.1f} {h*0.50:.1f} L {w*0.60:.1f} {h*0.78:.1f}' "
           f"fill='none' stroke='#000' stroke-width='3' stroke-linecap='round' stroke-linejoin='round'/></svg>")
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    p.items.append(f"<{tag} class='el' {href}style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'>{svg}</{tag}>"
                   .replace("</{tag}>", f"</{tag}>"))
    p.spec.append({"kind": "back", "x": x, "y": y, "w": w, "h": h, "link": link or ""})


def _search_icon(x, y, s=22):
    return (f"<svg width='{s}' height='{s}' viewBox='0 0 24 24' style='display:block;position:absolute;"
            f"left:{x}px;top:{y}px;'>"
            f"<circle cx='10' cy='10' r='6.5' fill='none' stroke='#000' stroke-width='2.2'/>"
            f"<line x1='15' y1='15' x2='20.5' y2='20.5' stroke='#000' stroke-width='2.5' stroke-linecap='round'/></svg>")


def _row_icon(x, y, kind="book"):
    if kind == "folder":
        inner = ("<path d='M2 6 H11 L14 9 H24 V29 H2 Z' fill='none' stroke='#000' stroke-width='2' stroke-linejoin='round'/>")
    else:
        inner = ("<rect x='3' y='2' width='20' height='30' rx='4' fill='none' stroke='#000' stroke-width='2'/>"
                 "<line x1='8' y1='2' x2='8' y2='32' stroke='#000' stroke-width='2'/>")
    return f"<div class='el' style='left:{x}px;top:{y}px;width:26px;height:34px;'><svg width='26' height='34' viewBox='0 0 26 34'>{inner}</svg></div>"


def _check_circle(p, cx, cy, d, checked):
    fill = "#000" if checked else "#fff"
    mark = ""
    if checked:
        mark = (f"<path d='M {cx + d*0.26:.1f} {cy + d*0.52:.1f} L {cx + d*0.44:.1f} {cy + d*0.70:.1f} "
                f"L {cx + d*0.76:.1f} {cy + d*0.32:.1f}' fill='none' stroke='#fff' stroke-width='3' "
                f"stroke-linecap='round' stroke-linejoin='round'/>")
    svg = (f"<svg width='{d}' height='{d}' viewBox='0 0 {d} {d}' style='display:block;'>"
           f"<circle cx='{d/2}' cy='{d/2}' r='{d/2 - 1.5}' fill='{fill}' stroke='#000' stroke-width='2.5'/>{mark}</svg>")
    p.items.append(f"<div class='el' style='left:{cx}px;top:{cy}px;width:{d}px;height:{d}px;'>{svg}</div>")
    p.spec.append({"kind": "checkbox", "x": cx, "y": cy, "w": d, "h": d, "checked": checked})


def _chrome(p, active="cover", multi=False):
    """顶栏 + 搜索 + 元信息行：三种状态完全同一坐标，切换不跳动。"""
    p.statusbar()
    _chevron_left(p, 24, 70, 44, 44, link=GRID if multi else HOME_QUIET)
    p.text(76, 72, 220, 40, "我的书架", size=30, bold=True)

    # 视图切换：纯文字 + 激活下划线（无外框）
    p.text(488, 72, 76, 40, "封面", size=25, bold=(active == "cover"), align="center",
           link=None if active == "cover" else GRID)
    p.text(572, 72, 76, 40, "列表", size=25, bold=(active == "list"), align="center",
           link=None if active == "list" else LIST)
    if active == "cover":
        p.box(501, 115, 50, 3, bg="#000", radius=1)
    else:
        p.box(585, 115, 50, 3, bg="#000", radius=1)

    # 搜索框：r=12 细边框，放大镜 + 提示词，整框可点
    p.box(32, 128, 616, 48, bg="#fff", border="#000", bw=2, radius=12)
    p.items.append(_search_icon(52, 141, 22))
    p.text(88, 128, 440, 48, "搜索全部书籍", size=25, link="book_search.html")
    p.items.append(f"<a class='el' href='book_search.html' style='left:32px;top:128px;width:616px;height:48px;'></a>")
    p.spec.append({"kind": "search", "x": 32, "y": 128, "w": 616, "h": 48, "radius": 12, "bw": 2,
                   "text": "搜索全部书籍", "link": "book_search.html"})

    # 元信息行：数量在左，管理/全选在右
    if multi:
        p.text(32, 190, 320, 30, "已选 2 项", size=25)
        p.text(368, 190, 280, 30, "点按封面选择", size=25, align="right")
    else:
        p.text(32, 190, 320, 30, "共 24 本", size=25)
        p.text(568, 190, 80, 30, "管理", size=25, align="right", link=SELECT)


def _chevron_right(x, y, w=36, h=40, link=None):
    # 与左上角返回箭头同笔触（2.5px），居中于触控框内
    svg = (f"<svg width='{w}' height='{h}' viewBox='0 0 {w} {h}' style='display:block;'>"
           f"<path d='M {w*0.38:.1f} {h*0.24:.1f} L {w*0.66:.1f} {h*0.50:.1f} L {w*0.38:.1f} {h*0.76:.1f}' "
           f"fill='none' stroke='#000' stroke-width='2.5' stroke-linecap='round' stroke-linejoin='round'/></svg>")
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    p.items.append(f"<{tag} class='el' {href}style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'>{svg}</{tag}>"
                   .replace("</{tag}>", f"</{tag}>"))


def folder_tile(p, x, y, w, h, name, link=GRID):
    """网格内文件夹占位：与封面同尺寸 r=14 细框，白底 + 线条文件夹图标 + 「文件夹」字样（贴合源码占位文案）。"""
    cx, cy = w // 2, int(h * 0.42)
    fw, fh = 78, 58
    fx, fy = cx - fw // 2, cy - fh // 2
    icon = (f"<path d='M {fx} {fy} H {fx+24} L {fx+34} {fy+10} H {fx+fw} V {fy+fh} H {fx} Z' "
            f"fill='#fff' stroke='#000' stroke-width='4' stroke-linejoin='round'/>")
    svg = (f"<svg width='{w}' height='{h}' viewBox='0 0 {w} {h}' style='display:block;'>"
           f"<rect x='1' y='1' width='{w-2}' height='{h-2}' rx='13' fill='#fff' stroke='#000' stroke-width='2'/>"
           f"{icon}"
           f"<text x='{cx}' y='{int(h*0.74)}' text-anchor='middle' font-size='22' fill='#000'>文件夹</text></svg>")
    p.items.append(f"<a class='el' href='{link}' style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'>{svg}</a>")
    p.spec.append({"kind": "folder-tile", "x": x, "y": y, "w": w, "h": h, "radius": 14, "bw": 2,
                   "text": name, "link": link})


def _page_num_flex(x, y, w, h, justify="center"):
    # 单一 25px 字体（对应固件 Caption，line_height=30），补零格式 01 / 02，字距 1px，便于量化到单个 lv_label
    return (f"<div class='el txt' style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;"
            f"display:flex;align-items:center;justify-content:{justify};'>"
            f"<span style='font-size:25px;letter-spacing:1px;'>01 / 02</span></div>")


def _pager(p):
    # 纯页码页脚：无屏幕翻页按钮（屏幕左右滑动 / 盖板键直接翻页），仅居中显示当前页 / 总页数
    # 对齐屏幕内容中心 x=340，y=1128 h=64，与第 3 排书名底边(1094)之间留出 34px 净空白
    p.items.append(_page_num_flex(240, 1128, 200, 64, "center"))
    p.spec.append({"kind": "pager", "x": 240, "y": 1128, "w": 200, "h": 64, "text": "01 / 02"})


def _multi_action_bar(p):
    # 沿用固件原生 ScreenCreateMultiSelectBar 样式：下划线纯文字 + 圆点分隔，无外框无黑块
    # 文字框宽 64（25px 两字 + 两侧各 7px 下划线内边距），圆点 9px（UiSx(6)），间隙 24px，整组宽 306 居中
    labels = [("取消", GRID), ("全选", SELECT), ("删除", SELECT)]
    slot_x = [187, 308, 429]  # 中心分别为 219 / 340 / 461，中间动作恰好落在屏幕中心 340
    for i, (txt, lk) in enumerate(labels):
        x = slot_x[i]
        p.text(x, 1130, 64, 44, txt, size=25, align="center", link=lk)
        p.box(x, 1172, 64, 2, bg="#000")  # 原生 underline 2px 下划线（贴合文字基线下方）
    for dx in (275, 396):  # 圆点位置与左右标签等距（flex pad_column=24）
        p.box(dx, 1148, 9, 9, bg="#000", radius=4)


BOOKS = [
    ("不消费的一年", "editorial"),
    ("无人生还", "noir"),
    ("悉达多", "stripe"),
    ("百年孤独", "geo"),
    ("人类简史", "bands"),
    ("活着", "editorial"),
    ("三体", "noir"),
    ("瓦尔登湖", "geo"),
    ("原则", "stripe"),
]

COL_X = [32, 244, 456]      # 与首页最近阅读三列同列
COVER_DX = 10               # 172 宽封面居中于 192 列内
CW2, CH2 = 172, 240
ROW_Y = [228, 520, 812]     # 行距 pitch = 292：240 封面 + 8 间距 + 34 标题 + 10 行间距，第 3 排标题底 1094


def build_quiet_bookshelf_pages():
    pages = []

    # ---- 1. 封面网格 ----
    p = Page("bookshelf_quiet", "书架（留白·静读 封面网格 候选）", G_BOOK,
             "CreateBookshelfScreen() / RenderBookshelfPage()（改版提案）",
             "候选设计：去立体隔板/去常驻圆圈偏移 + 统一 r=14 封面 + 文字切换", "exact",
             "网格列 x=32/244/456 与新版首页完全一致；点击封面/书名打开正文", status="candidate")
    _chrome(p, active="cover")
    items = [("folder", "科幻小说"), ("folder", "散文随笔")] + [("book", t, st) for t, st in BOOKS[:7]]
    for i, entry in enumerate(items):
        r, c = divmod(i, 3)
        col_x, cy = COL_X[c], ROW_Y[r]
        if entry[0] == "folder":
            folder_tile(p, col_x + COVER_DX, cy, CW2, CH2, entry[1], link=GRID)
            p.text(col_x, cy + CH2 + 8, 192, 34, entry[1], size=25, align="center", link=GRID)
        else:
            _, title, st = entry
            art_cover(p, col_x + COVER_DX, cy, CW2, CH2, title, style=st, link=READER, r=14)
            p.text(col_x, cy + CH2 + 8, 192, 34, title, size=25, align="center", link=READER)
    _pager(p)
    pages.append(p)

    # ---- 2. 多选模式（封面位置不跳动，勾选圈内嵌于封面右上角） ----
    p = Page("bookshelf_quiet_select", "书架（留白·静读 多选态 候选）", G_BOOK,
             "shelf_multi 多选态（改版提案）",
             "候选设计：勾选圈内嵌右上角不挤压封面，底部原生下划线文字动作栏", "exact",
             "封面坐标与普通网格完全一致，进入多选不跳动；点右上管理/全选切换", status="candidate")
    _chrome(p, active="cover", multi=True)
    selected = {0, 4}
    for i, (title, st) in enumerate(BOOKS):
        r, c = divmod(i, 3)
        col_x, cy = COL_X[c], ROW_Y[r]
        art_cover(p, col_x + COVER_DX, cy, CW2, CH2, title, style=st, link=SELECT, r=14)
        # 多选态隐藏书名行（封面坐标与普通网格完全一致），底部留给操作栏充足留白
        _check_circle(p, col_x + COVER_DX + CW2 - 38, cy + 8, 30, i in selected)
    _multi_action_bar(p)
    pages.append(p)

    # ---- 3. 列表模式 ----
    p = Page("bookshelf_quiet_list", "书架（留白·静读 列表模式 候选）", G_BOOK,
             "RenderBookshelfListPage()（改版提案）",
             "候选设计：图标/文字/右侧值三列对齐 + 两行信息去斜杠拼接", "approx",
             "列表首两行演示文件夹（图标+名称+右侧箭头，点击进子目录）；行高量化时按字高核准", status="candidate")
    _chrome(p, active="list")
    rows = [
        ("folder", "科幻小说", "文件夹 · 12 本书", ""),
        ("folder", "散文与随笔", "文件夹 · 8 本书", ""),
        ("book", "不消费的一年.epub", "EPUB · 2.4 MB", "47%"),
        ("book", "无人生还.epub", "EPUB · 1.8 MB", "12%"),
        ("book", "悉达多.epub", "EPUB · 980 KB", "68%"),
        ("book", "百年孤独.epub", "EPUB · 3.1 MB", ""),
        ("book", "活着.txt", "TXT · 412 KB", ""),
        ("book", "人类简史.epub", "EPUB · 6.2 MB", "5%"),
    ]
    for i, (kind, name, sub, pct) in enumerate(rows):
        ry = 228 + i * 110
        lk = GRID if kind == "folder" else READER
        p.items.append(_row_icon(32, ry + 31, kind))
        p.text(78, ry, 410, 38, name, size=30, link=lk)
        p.text(78, ry + 44, 410, 32, sub, size=25, link=lk)
        if pct:
            p.text(528, ry + 18, 120, 32, pct, size=25, align="right", link=lk)
        elif kind == "folder":
            p.text(608, ry + 14, 40, 36, "›", size=28, align="right", link=lk)
    _pager(p)
    pages.append(p)

    return pages
