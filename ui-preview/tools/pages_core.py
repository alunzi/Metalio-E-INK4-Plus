"""核心应用界面定义（阅读/主页/壁纸/文件/传输/助手/待办/商店/电话）。"""
from ui_kit import Page, sx, sy, CW

G_HOME = "首页与系统"
G_BOOK = "阅读应用"
G_WALL = "壁纸"
G_FILES = "文件与传输"
G_MISC = "百问 / 待办 / 商店"

B = "book_home.html"


def _nav_reading(p, active=0):
    # reading_nav.cc:60 ReadingCreateNavigation
    bar_w, bar_h = 624, 79
    x0, y0 = 28, 1107
    p.box(x0, y0, bar_w, bar_h, bg="#fff", radius=40)
    slot = bar_w // 4
    icons = ["⌂", "▤", "⊞", "⚙"]
    targets = ["sys_reading_home.html", "bookshelf_reading.html", "reading_apps.html", "settings.html"]
    for i in range(4):
        bx = x0 + i * slot + 6
        if i == active:
            p.box(bx, y0 + 7, slot - 12, 66, bg="#000", radius=33)
            p.text(bx, y0 + 7, slot - 12, 66, icons[i], size=28, align="center", color="#fff")
        else:
            p.text(bx, y0 + 7, slot - 12, 66, icons[i], size=28, align="center", link=targets[i])


def build_core_pages():
    pages = []

    # ---------- 主页经典（kHomeStyleBorder = 2，默认 BOARD_HOME_STYLE_DEFAULT=2） ----------
    def home_page(pid, title, page_no=0, style=2):
        p = Page(pid, title, G_HOME, "HomeScreen::Create()", "main/ui/home/home_screen.cc:680", "approx",
                 "应用图标以几何占位，格子尺寸/边框/圆角/间距按 home_screen_priv.h 换算")
        p.statusbar()
        # 上半 hero：时分 + 日期天气（HomeHero_Mount）
        p.text(54, 92, 572, 90, "16:48", size=68, align="center")
        p.text(54, 186, 572, 40, "12月25日 星期五  ·  晴 12℃", size=25, align="center")
        apps_top = 528
        p.box(0, apps_top, CW, 522)
        card_w, card_h = 164, sy(136)
        gap_c, gap_r = sx(28), sy(41)
        icons_p1 = [("待办", "☑", "checklist.html"), ("百问", "✦", "assistant.html"), ("阅读", "▤", B),
                    ("壁纸", "❖", "wallpaper.html"), ("传输", "⇅", "cloud.html"), ("设置", "⚙", "settings.html")]
        icons_p2 = [("应用商店", "▣", "store.html"), ("文件管理", "▰", "files.html"), ("WorkBuddy", "W", "workbuddy.html")]
        items = icons_p1 if page_no == 0 else icons_p2
        for i, (name, ic, link) in enumerate(items):
            r, c = divmod(i, 3)
            x = sx(38) + c * (card_w + gap_c)
            y = apps_top + sy(16) + r * (card_h + gap_r)
            bg = None if style == 1 else "#fff"
            p.box(x, y, card_w, card_h, bg=bg, border="#000" if style == 2 else None, bw=sx(4), radius=sx(20), extra=f"cursor:pointer;" if False else "")
            # 用整卡链接覆盖：加透明 a
            p.items.append(f"<a class='el' href='{link}' style='left:{x}px;top:{y}px;width:{card_w}px;height:{card_h}px;'></a>")
            p.spec[-1]["link"] = link
            p.text(x, y + sy(10) + 12, card_w, 70, ic, size=44, align="center", link=link)
            p.text(x, y + card_h - sy(10) - 36, card_w, 34, name, size=30, align="center", link=link)
        # 页码指示
        for d in range(2):
            sz = sx(11) if d == page_no else sx(6)
            p.box(CW // 2 - 20 + d * 26 - sz // 2, 1120, sz, sz, bg="#000", radius=sz // 2)
        if page_no == 1:
            p.text(0, 1105, CW, 40, "1 / 2", size=14, align="center")
        else:
            p.text(0, 1105, CW, 40, "1 / 2（点右下指示点翻页）", size=12, align="center")
        # 加翻页跳转按钮（不可见于源码，但原型导航需要） -> 直接加透明链接在右侧指示点
        if page_no == 0:
            p.items.append("<a class='el' href='home_p2.html' style='left:340px;top:1110px;width:60px;height:44px;'></a>")
            p.spec.append({"kind": "pager", "x": 340, "y": 1110, "w": 60, "h": 44, "link": "home_p2.html"})
        else:
            p.items.append("<a class='el' href='home.html' style='left:280px;top:1110px;width:60px;height:44px;'></a>")
            p.spec.append({"kind": "pager", "x": 280, "y": 1110, "w": 60, "h": 44, "link": "home.html"})
        return p

    pages.append(home_page("home", "桌面首页（默认卡片）", 0))
    pages.append(home_page("home_p2", "桌面首页（第 2 页）", 1))

    p = home_page("home_gray", "桌面首页（点阵灰卡）", 0, style=1)
    p.group = G_HOME
    p.entry = "HomeScreen::Create(card_style=1)"
    pages.append(p)

    # Slash 三行斜切
    p = Page("home_slash", "桌面首页（斜切三行）", G_HOME, "HomeScreen::Create(card_style=kHomeStyleSlash)",
             "main/ui/home/home_apps_slash.cc", "approx", "斜切外形按平行四边形近似")
    p.statusbar()
    p.text(40, 86, 600, 80, "16:48", size=64)
    p.text(40, 170, 600, 34, "12月25日 星期五", size=25)
    y = 300
    rows = [[("阅读", B), ("壁纸", "wallpaper.html"), ("百问", "assistant.html")],
            [("待办", "checklist.html"), ("传输", "cloud.html"), ("设置", "settings.html")],
            [("商店", "store.html"), ("文件", "files.html"), ("助手", "assistant.html")]]
    for r, row in enumerate(rows):
        for c, (nm, lk) in enumerate(row):
            x = 30 + c * 212 + r * 14
            p.items.append(f"<a class='el' href='{lk}' style='left:{x}px;top:{y}px;width:196px;height:150px;background:#fff;border:5px solid #000;transform:skewX(-8deg);'></a>")
            p.text(x, y + 44, 196, 60, nm, size=28, align="center")
        y += 170
    pages.append(p)

    # 阅读主题系统首页 HomeReadingBuild
    p = Page("sys_reading_home", "阅读主题系统首页", G_HOME, "HomeScreen::Create() → HomeReadingBuild()",
             "main/ui/home/reading/home_reading.cc:597", "approx",
             "按 reading 布局常量绘制；山水/竹叶插画为几何示意", status="current")
    p.statusbar()
    p.box(28, 237, 624, 311, bg="#fff", border="#000", bw=2, radius=20)
    p.text(60, 260, 420, 40, "继续阅读", size=25)
    p.text(60, 308, 420, 42, "不消费的一年", size=30, bold=True)
    p.cover(516, 258, 104, 148, "不消费的一年", mode="right", bw=3, link=B)
    p.progress(60, 392, 300, 16, 47, link=B)
    p.button(60, 434, 300, 74, "继续阅读", link="book_reader.html", filled=True, radius=10, size=28)
    p.text(60, 518, 220, 120, "本周阅读\n83.3 分钟", size=25, link="book_home.html")
    p.box(28, 577, 298, 132, bg="#fff", border="#000", bw=2, radius=20)
    p.text(28, 588, 298, 110, "83.3 分钟", size=30, align="center")
    p.box(354, 577, 298, 132, bg="#fff", border="#000", bw=2, radius=20)
    p.text(354, 588, 298, 110, "累计 1.4h", size=30, align="center")
    p.text(28, 728, 440, 75, "我的书架", size=30, bold=True, link="bookshelf_reading.html")
    p.text(500, 728, 140, 75, "更多 ›", size=25, align="right", link="bookshelf_reading.html")
    p.cover(28, 822, 180, 256, "不消费的一年", mode="rounded", bw=2, link="book_reader.html")
    p.cover(240, 822, 180, 256, "无人生还", mode="rounded", bw=2, link="book_reader.html")
    _nav_reading(p, active=0)
    pages.append(p)

    # 阅读主题「我的应用」
    p = Page("reading_apps", "阅读主题应用页", G_HOME, "HomeScreen::CreateApps() → HomeReadingBuildApps()",
             "main/ui/home/reading/reading_apps.cc", "approx", "3×2 网格 + 底部四图标导航")
    p.statusbar()
    p.text(28, 70, 624, 50, "我的应用", size=30, bold=True)
    apps = [("壁纸", "wallpaper_reading.html"), ("百问", "assistant.html"), ("传输", "cloud.html"),
            ("待办", "checklist.html"), ("文件", "files.html"), ("商店", "store.html")]
    for i, (nm, lk) in enumerate(apps):
        r, c = divmod(i, 3)
        x, y = 40 + c * 208, 160 + r * 330
        p.box(x, y, 180, 270, bg="#fff", border="#000", bw=2, radius=20)
        p.text(x, y + 40, 180, 100, "▦", size=48, align="center")
        p.text(x, y + 160, 180, 60, nm, size=28, align="center", link=lk)
        p.items.append(f"<a class='el' href='{lk}' style='left:{x}px;top:{y}px;width:180px;height:270px;'></a>")
        p.spec.append({"kind": "cell", "x": x, "y": y, "w": 180, "h": 270, "link": lk})
    _nav_reading(p, active=2)
    pages.append(p)

    # 待机
    p = Page("standby", "待机 / 屏保画面", G_HOME, "StandbyScreen / StandbyPresentation",
             "main/ui/apps/standby/standby_screen.cc:130", "approx", "全屏壁纸 + 时钟（不含普通 UI 内缩）", )
    p.box(0, 0, CW, 1212, bg="#efefec")
    p.box(0, 0, 680, 1212, border="#000", bw=2)
    p.text(0, 320, CW, 130, "16:48", size=96, align="center")
    p.text(0, 460, CW, 44, "12月25日  星期五", size=30, align="center")
    p.button(24, 1140, 120, 56, "返回", link="home.html", size=25)
    pages.append(p)

    # 开机引导
    p = Page("onboarding", "首次开机引导", G_HOME, "OnboardingScreen::Create()",
             "main/ui/apps/settings/settings_onboarding.cc:367", "approx")
    p.page_header("欢迎使用", back=None)
    p.text(40, 200, 600, 60, "欢迎使用 Metalio E-Ink4 Plus", size=30, bold=True)
    p.text(40, 280, 600, 120, "1. 连接 Wi-Fi 以同步时间与书籍\n2. 选择偏好的阅读主题与字号\n3. 按 Home 键随时回到桌面", size=25, wrap=True, valign="top")
    p.button(40, 900, 600, 80, "连接 Wi-Fi", link="network_standalone.html", filled=True, radius=10)
    p.button(40, 1000, 600, 80, "跳过，进入桌面", link="home.html", radius=10)
    pages.append(p)

    # ---------- 阅读首页（源码原版 1:1 几何） ----------
    def book_home_original():
        p = Page("book_home", "阅读应用首页（当前原版）", G_BOOK, "BookScreen::Create() → RenderReadingHome()",
                 "main/ui/apps/book/shelf/book_home.cc:59", "exact",
                 "严格按 book_home.cc 常量与 flex 尺寸计算（line_height=36）；封面含原版左直角右圆角遮罩", status="current")
        p.statusbar()
        content_w = 634
        x0 = 23                       # kListPad = UiSx(16)
        cont_w = content_w * 49 // 100  # 310（C++ 整除）
        gap = sx(16)                  # kHomeGap = 23
        stats_w = content_w - gap - cont_w  # 301
        dash_h = sy(164)              # 249
        y0 = 83                       # 状态栏 60 + body pad_top 23

        # --- 左：继续阅读黑卡 ---
        cont_pad = sx(20)             # kContPad = 28
        p.box(x0, y0, cont_w, dash_h, bg="#000", radius=sx(14))
        bar_w = cont_w - cont_pad * 2  # 254
        # top_block: label(36) + row_gap(12) + bar_wrap(43) = 91；SPACE_BETWEEN 间距 23；按钮高 79
        p.text(x0 + cont_pad, y0 + cont_pad, bar_w, 36, "已阅读 47%", size=30, color="#fff")
        wrap_y = y0 + cont_pad + 36 + sy(8)  # 159
        bar_y = wrap_y + (43 - sy(16)) // 2  # 168
        inner_w = bar_w - 4  # kHomeBarInset=2
        fill_w = min(inner_w, max(20, inner_w * 47 // 100))
        p.box(x0 + cont_pad, bar_y, bar_w, sy(16), bg="#fff", radius=sy(16) // 2)
        p.box(x0 + cont_pad + 2, bar_y + 2, fill_w, sy(16) - 4, bg="#000", radius=(sy(16) - 4) // 2)
        thumb_w = sx(30)  # 43
        tx = x0 + cont_pad + (bar_w - thumb_w) * 47 // 100
        p.box(tx, wrap_y, thumb_w, thumb_w, bg="#fff", border="#000", bw=2, radius=thumb_w // 2)
        btn_y = wrap_y + 43 + 23  # 225
        p.button(x0 + cont_pad, btn_y, bar_w, sy(52), "继续阅读", link="book_reader.html",
                 filled=False, radius=8, size=30, bw=0)

        # --- 右：本周阅读卡（wx = 357, w = 301） ---
        wx = x0 + cont_w + gap  # 357
        week_title_y = sy(10)  # 15
        week_value_y = max(sy(46), week_title_y + 36 + sy(6))  # 70
        p.text(wx + sx(12), y0 + week_title_y, stats_w - sx(12), 36, "本周阅读", size=30)
        p.text(wx + sx(12), y0 + week_value_y, stats_w - sx(12), 36, "83.3 分钟", size=30)
        chart_top_rel = week_value_y + 36 + sy(8)  # 118
        day_y_rel = dash_h - 36  # 213
        chart_bottom_rel = day_y_rel - sy(6)  # 204
        chart_h = min(sy(66), chart_bottom_rel - chart_top_rel)  # 86
        day_w = stats_w // 7  # 43
        days = ["一", "二", "三", "四", "五", "六", "日"]
        for i in range(7):
            bw = sx(16)  # 23
            bx = wx + i * day_w + (day_w - bw) // 2
            if i == 0:
                bar_h = max(1, (5000 * chart_h) // 86400)  # 4
                p.box(bx, y0 + chart_bottom_rel - bar_h, bw, bar_h, bg="#000")
            else:
                bar_h = min(sy(16), chart_h)  # 24
                p.box(bx, y0 + chart_bottom_rel - bar_h, bw, bar_h,
                      extra="background-image:radial-gradient(#000 1px,transparent 1px);background-size:4px 4px;")
            p.text(wx + i * day_w, y0 + day_y_rel, day_w, 36, days[i], size=30, align="center")

        # --- 三列统计 ---
        y = y0 + dash_h + sy(34)  # 83 + 249 + 52 = 384
        stats_h = 36 + sy(8) + 36  # 84
        col_w = content_w // 3  # 211
        vals = [("1.4h", "本周阅读时长"), ("1.4h", "总阅读时长"), ("0本", "已看完")]
        for i, (v, l) in enumerate(vals):
            p.text(x0 + i * col_w, y, col_w, 36, v, size=30, bold=True, align="center")
            p.text(x0 + i * col_w, y + 36 + sy(8), col_w, 36, l, size=30, align="center")
            if i > 0:
                p.line(x0 + i * col_w - 1, y, 2, stats_h)
        y += stats_h + sy(24)  # 468 + 36 = 504

        # --- 最近阅读标题栏 ---
        recent_hdr_h = sy(34)  # 52
        recent_cell_w = (content_w - gap) // 2  # 305
        hdr_mid = lambda hh: y + (recent_hdr_h - hh) // 2
        p.text(x0, hdr_mid(36), 124, 36, "最近阅读", size=30)
        p.button(x0 + 124 + 8, hdr_mid(sy(32)), 98, sy(32), "进度", link=B, size=25, radius=sx(4), bw=2)
        p.button(x0 + recent_cell_w + gap, hdr_mid(sy(32)), 196, sy(32), "上传进度", link="cloud.html",
                 size=25, radius=sx(4), bw=2, icon="⇅")
        y += recent_hdr_h + 8  # 564

        cover_h = 405  # min(305*7/5=427, available_h(1094) - reserved_h(689) = 405)
        x2 = x0 + recent_cell_w + gap  # 351
        p.cover(x0, y, recent_cell_w, cover_h, "不消费的一年", mode="right", bw=4, link="book_reader.html")
        p.cover(x2, y, recent_cell_w, cover_h, "无人生还", mode="right", bw=4, link="book_reader.html")
        title_y = y + cover_h + sy(8)  # 564 + 405 + 12 = 981
        p.text(x0, title_y, recent_cell_w, 36, "不消费的一年", size=30, align="center")
        p.text(x2, title_y, recent_cell_w, 36, "无人生还", size=30, align="center")
        by_btn = title_y + 36 + sy(28)  # 981 + 36 + 42 = 1059
        p.button(x0, by_btn, content_w, sy(78), "我的书架", link="bookshelf.html", filled=True, radius=sx(8), size=30)
        return p

    pages.append(book_home_original())

    # Folio 候选方案
    p = Page("book_home_folio", "阅读首页（Folio 装帧候选）", G_BOOK, "RenderReadingHome()（改版提案）",
             "候选设计：Folio 纸上装帧 1:1 规格", "exact",
             "直角 2px 框、刻度尺进度、七天分钟账本；未写入固件", status="candidate")
    p.statusbar()
    p.text(23, 74, 200, 48, "阅读", size=30, bold=True)
    p.button(461, 74, 196, 48, "⇅ 上传进度", link="cloud.html", size=25, radius=0, bw=2)
    p.line(23, 134, 634, 2)
    p.cover(23, 148, 230, 328, "不消费的一年", mode="square", bw=2, link="book_reader.html")
    p.box(277, 156, 12, 12, bg="#000")
    p.text(299, 146, 180, 30, "继续阅读", size=25)
    p.text(557, 144, 100, 34, "47%", size=30, bold=True, align="right")
    p.text(277, 188, 380, 72, "不消费的一年", size=30, bold=True, valign="top")
    p.text(277, 264, 380, 30, "EPUB", size=25)
    p.line(277, 324, 380, 2)
    for k in range(4):
        p.line(277 + 380 * k // 4, 302, 2, 22)
    p.box(277, 310, 178, 14, bg="#000")
    p.button(277, 388, 380, 88, "继续阅读  >", link="book_reader.html", filled=True, radius=0, size=30)
    p.box(283, 394, 368, 76, border="#fff", bw=2)
    p.line(23, 498, 634, 2)
    p.text(23, 512, 120, 30, "本周阅读", size=25)
    p.text(147, 510, 200, 34, "83.3 分钟", size=30, bold=True)
    p.text(397, 512, 260, 30, "近七天（分钟）", size=25, align="right")
    for i, (d, m) in enumerate(zip(["一", "二", "三", "四", "五", "六", "日"], [83, 0, 0, 0, 0, 0, 0])):
        x, w = (23 + 90 * i, 90) if i < 6 else (563, 94)
        p.text(x, 556, w, 30, d, size=25, align="center")
        p.text(x, 590, w, 30, str(m), size=30, bold=True, align="center")
    p.line(23, 634, 634, 2)
    for i, (v, l) in enumerate([("1.4h", "本周阅读时长"), ("1.4h", "总阅读时长"), ("0本", "已看完")]):
        cx = 23 + i * 211
        p.text(cx, 646, 211, 30, v, size=30, bold=True, align="center")
        p.text(cx, 680, 211, 30, l, size=25, align="center")
    p.line(233, 648, 2, 60)
    p.line(444, 648, 2, 60)
    p.line(23, 726, 634, 2)
    p.text(23, 742, 200, 40, "最近阅读", size=30, bold=True)
    p.button(561, 740, 96, 48, "进度", link="book_home_folio.html", size=25, radius=0)
    p.cover(94, 800, 158, 224, "不消费的一年", mode="square", bw=2, link="book_reader.html")
    p.cover(423, 800, 158, 224, "无人生还", mode="square", bw=2, link="book_reader.html")
    p.text(23, 1034, 305, 30, "不消费的一年", size=25, align="center")
    p.text(352, 1034, 305, 30, "无人生还", size=25, align="center")
    p.button(23, 1088, 634, 88, "我的书架  >", link="bookshelf.html", filled=True, radius=0, size=30)
    p.box(29, 1094, 622, 76, border="#fff", bw=2)
    pages.append(p)

    # ---------- 书架 3 种形态 ----------
    def bookshelf(pid, title, view="grid", reading=False, search=False):
        p = Page(pid, title, G_BOOK,
                 "CreateBookshelfScreen()" + ("（阅读主题）" if reading else ""),
                 "main/ui/apps/book/shelf/book_bookshelf.cc:245", "approx" if view == "list" else "exact",
                 "封面比例按 7:5 适配格子；书名为示意")
        content_w = 624 if reading else 634
        x0 = 28 if reading else 23
        footer_h = 118 if reading else sy(36)
        if reading:
            p.page_header("我的书架", back="home.html")
            p.button(CW - 28 - 120, 68, 112, 42, "管理", size=25, radius=21)
            sy_search = 136
            p.box(x0, sy_search, content_w, 48, border="#000", bw=2, radius=24, extra="background-image:radial-gradient(#888 1px,transparent 1px);background-size:5px 5px;")
            p.text(x0 + 24, sy_search, 300, 48, "搜索书名…" if not search else "不消费", size=25)
            grid_top = sy_search + 48 + 24
        else:
            p.statusbar()
            hh = sy(38)
            p.text(x0, 60, 68, hh, "‹", size=34, align="center", link=B)
            p.text(x0 + 72, 60, 180, hh, "Books", size=30, bold=True)
            tg_w = 2 * sx(80) + 4
            tx = x0 + content_w - tg_w
            p.box(tx, 63, tg_w, sy(34), border="#000", bw=2, radius=4)
            p.text(tx, 63, sx(80), sy(34), "封面", size=25, align="center", link="bookshelf.html")
            p.line(tx + sx(80), 76, 1, 20)
            p.text(tx + sx(80) + 2, 63, sx(80), sy(34), "列表", size=25, align="center",
                   link="bookshelf_list.html")
            sy_search = 60 + hh + sy(8)
            p.box(x0, sy_search, content_w, 56, border="#000", bw=2, radius=8)
            p.text(x0 + 18, sy_search, 500, 56, "搜索书籍文件名…" if not search else "不消费的一年",
                   size=25, link="book_search.html")
            grid_top = sy_search + 56 + sy(8)

        footer_top = 1212 - footer_h
        list_h = footer_top - grid_top - (sy(10) if reading else 23)
        if view == "grid":
            col_gap, row_gap = sx(12), sy(16)
            cw = (content_w - 2 * col_gap) // 3
            ch = (list_h - 2 * row_gap) // 3
            cv_h = ch - 46
            cv_w = min(cw, cv_h * 5 // 7)
            titles = ["不消费的一年", "无人生还", "悉达多", "百年孤独", "活着", "人类简史", "三体", "原则", "穷查理宝典"]
            for i in range(9):
                r, c = divmod(i, 3)
                gx = x0 + c * (cw + col_gap)
                gy = grid_top + r * (ch + row_gap)
                cx = gx + (cw - cv_w) // 2
                p.cover(cx, gy, cv_w, cv_h, titles[i], mode="right" if not reading else "rounded",
                        bw=4 if not reading else 2, link="book_reader.html")
                p.text(gx, gy + cv_h + 6, cw, 40, titles[i], size=25 if reading else 28, align="center", link="book_reader.html")
        else:
            row_h = sy(52)
            names = ["不消费的一年.epub", "无人生还.epub", "悉达多.epub", "百年孤独.epub", "活着.txt", "人类简史.epub",
                     "三体全集.epub", "原则.pdf", "穷查理宝典.epub", "思考，快与慢.epub", "瓦尔登湖.epub"]
            for i, nm in enumerate(names):
                ry = grid_top + i * row_h
                if ry + row_h > footer_top:
                    break
                p.text(x0 + 8, ry, 420, row_h, nm, size=26, link="book_reader.html")
                p.text(x0 + 430, ry, 170, row_h, f"{i+1}.2 MB ›", size=22, align="right")
                p.line(x0, ry + row_h - 2, content_w, 2)
        p.text(x0, footer_top, content_w, footer_h, "01/02" if reading else "1/2", size=25, align="center")
        if reading:
            _nav_reading(p, active=1)
        return p

    pages.append(bookshelf("bookshelf", "书架（封面网格）", "grid", False))
    pages.append(bookshelf("bookshelf_list", "书架（列表模式）", "list", False))
    pages.append(bookshelf("bookshelf_reading", "书架（阅读主题）", "grid", True))
    pages.append(bookshelf("book_search", "书架搜索态", "grid", False, True))

    # ---------- 阅读正文与浮层 ----------
    p = Page("book_reader", "阅读正文（沉浸）", G_BOOK, "BookScreen 正文屏 kScreenRead",
             "main/ui/apps/book/reader/book_reader_body.cc:302", "approx",
             "正文字号取 BOARD_READER_FONT_SIZE=40 的近似显示，边距 24/24/24/16")
    p.statusbar(clock=False)
    body = ("    人一旦开始计较真正拥有的东西，就会发现欲望原本比货架上的商品少得多。\n"
            "    她合上抽屉，把去年买的还没拆封的盒子一件件重新放到桌面上。灯光照在纸壳的边缘，灰尘缓慢地落下来。\n"
            "    「如果一年之内不添一件新的东西，日子会变成什么样？」她这样想着，在笔记本的第一页写下日期。\n"
            "    窗外的雨没有停的意思，远处的车灯在水汽里散开，像一行行被拉长的句子。")
    p.text(24, 120, CW - 48, 980, body, size=32, wrap=True, valign="top")
    p.text(24, 1120, 440, 60, "第一章  不消费的开始", size=25)
    p.text(460, 1120, 196, 60, "47%  ·  92%", size=25, align="right")
    p.line(24, 1190, CW - 48, 2)
    # 点击正文区域打开浮层（插在文字后）
    p.items.append("<a class='el' href='book_reader_chrome.html' style='left:0;top:60px;width:680px;height:1050px;'></a>")
    p.spec.append({"kind": "tap-zone", "x": 0, "y": 60, "w": 680, "h": 1050, "link": "book_reader_chrome.html"})
    pages.append(p)

    p = Page("book_reader_chrome", "阅读正文 + 工具浮层", G_BOOK, "read_chrome != kReading",
             "main/ui/apps/book/reader/book_reader_overlay.h", "approx", "顶部/底部阅读 chrome 示意")
    p.statusbar()
    p.box(0, 60, CW, 120, bg="#fff", border="#000", bw=2)
    p.text(24, 60, 60, 120, "‹", size=36, link=B)
    p.text(92, 60, 380, 120, "不消费的一年", size=30, bold=True)
    p.text(520, 60, 136, 120, "书签  ·  搜索", size=25, align="right")
    p.text(24, 200, CW - 48, 700, body, size=32, wrap=True, valign="top")
    p.box(0, 960, CW, 252, bg="#fff", border="#000", bw=2)
    p.text(24, 972, 200, 44, "47%", size=25)
    p.text(460, 972, 196, 44, "第 128 / 271 页", size=25, align="right")
    p.progress(24, 1028, CW - 48, 10, 47)
    p.button(24, 1064, 140, 96, "目录", link="book_toc.html", size=25, bw=0)
    p.button(178, 1064, 140, 96, "字体", link="reader_font.html", size=25, bw=0)
    p.button(332, 1064, 140, 96, "阅读设置", link="book_settings.html", size=25, bw=0)
    p.button(486, 1064, 170, 96, "Aa 设置", link="book_settings.html", size=25, bw=0, filled=True)
    pages.append(p)

    # 阅读设置一级页面（book_settings）由 page_reader_settings_quiet 统一生成，替换早期失真示意卡。

    # 目录浮层（book_toc）由 page_reader_settings_quiet 按 v17 分组卡片语言统一生成，替换早期旧示意页。

    # 字体导入
    p = Page("book_font_import", "字体导入列表（TTF）", G_BOOK, "ttf_mode = kList (TtfPanel)",
             "main/ui/apps/book/settings/book_ttf_panel.cc", "approx",
             "旧示意页保留：TTF 转换真实入口在文件管理器 .ttf（不在阅读字体 tab 内），本页未纳入本轮阅读浮层改版")
    p.page_header("导入字体", back="reader_font.html")
    fonts = ["misans_regular.ttf", "misans_bold.ttf", "NotoSerifSC-Regular.otf", "NotoSansSC-Regular.otf",
             "LXGWWenKai-Regular.ttf", "SourceHanSerifSC.otf"]
    for i, f in enumerate(fonts):
        ry = 150 + i * 110
        p.box(28, ry, 52, 52, border="#000", bw=3, radius=8, bg="#000" if i == 2 else "#fff")
        p.text(100, ry, 480, 52, f, size=26)
        p.text(100, ry + 52, 480, 36, f"{12+i} MB", size=22)
    p.button(28, 1060, 624, 84, "导入所选（1）", link="book_settings.html", filled=True, radius=10)
    pages.append(p)

    # ---------- 壁纸 ----------
    def wall_list(pid, title, reading=False):
        p = Page(pid, title, G_WALL, "WallpaperScreen::Create()" + ("ForReading()" if reading else ""),
                 "main/ui/apps/wallpaper/wallpaper_screen_priv.h", "exact" if not reading else "approx",
                 "3×3 九宫格；页码显示独立计数状态（已修复的省略号逻辑）")
        if reading:
            p.page_header("壁纸", back="home.html", right="管理")
            x0, y0 = 28, 150
            cw, ch, gx, gy = 194, 310, 21, 30
        else:
            p.statusbar()
            x0 = sx(16)
            y0 = sx(16) + 8
            cw, ch, gx, gy = 196, 335, sx(16), sy(20)
        kpad = sx(16)
        names = ["山水墨韵", "极简几何", "远山淡影", "书法留白", "雪景松林", "青石纹理", "墨迹抽象", "竹林风声", "云海日出"]
        for i in range(9):
            r, c = divmod(i, 3)
            x = x0 + c * (cw + gx)
            y = y0 + r * (ch + gy)
            p.items.append(f"<a class='el' href='wallpaper_preview.html' style='left:{x}px;top:{y}px;width:{cw}px;height:{ch}px;border-radius:17px;background:#f2f2f0;border:2px solid #000;display:flex;align-items:center;justify-content:center;font-size:25px;color:#000;text-decoration:none;'>{names[i]}</a>")
            p.spec.append({"kind": "wallpaper-cell", "x": x, "y": y, "w": cw, "h": ch, "text": names[i], "link": "wallpaper_preview.html"})
        if reading:
            p.text(x0, 1100, 624, 60, "01/05", size=25, align="center")
            for k, txt in enumerate(["⏮", "◀", "▶", "⏭"]):
                p.text(28 + [0, 48, 520, 568][k], 1100, 45, 60, txt, size=24, align="center")
            _nav_reading(p, active=0)
        else:
            p.text(0, 1212 - sy(36) - 4, CW, sy(36), "1/…（独立计数统计中）", size=25, align="center")
        return p

    pages.append(wall_list("wallpaper", "壁纸列表（普通主题 3×3）", False))
    pages.append(wall_list("wallpaper_reading", "壁纸列表（阅读主题）", True))

    p = Page("wallpaper_preview", "壁纸预览 / 详情", G_WALL, "wallpaper_preview.cc",
             "main/ui/apps/wallpaper/wallpaper_preview.cc", "approx", "全屏预览当前壁纸 + 底部操作栏")
    p.statusbar()
    p.box(28, 80, 624, 920, bg="#ececea", border="#000", bw=2)
    p.text(0, 480, CW, 100, "山 水 墨 韵", size=52, align="center")
    p.button(28, 1030, 300, 84, "设为壁纸", link="wallpaper.html", filled=True, radius=10)
    p.button(352, 1030, 300, 84, "删除", link="wallpaper.html", radius=10)
    p.button(28, 1126, 624, 64, "返回壁纸列表", link="wallpaper.html", size=25, bw=0)
    pages.append(p)

    # ---------- 文件管理 ----------
    def files_page(pid, title, mode="browse"):
        p = Page(pid, title, G_FILES, "FilesScreen::Create()",
                 "main/ui/apps/files/files_screen.cc:1358", "approx",
                 "多选态底部操作栏为示意文案，行高与头部分布参考源码")
        p.statusbar()
        hh = sy(38)
        p.text(24, 60, 60, hh, "‹", size=34, align="center", link="home.html")
        p.text(88, 60, 420, hh, "SD 卡 / books", size=30, bold=True)
        p.button(CW - 24 - 64, 60, 64, hh, "⋮", link="files_menu.html" if mode == "browse" else "files.html", size=28, bw=0)
        y = 60 + hh + sy(8)
        p.box(24, y, CW - 48, 52, border="#000", bw=2, radius=8)
        p.text(40, y, 500, 52, "搜索当前目录…", size=25)
        y += 52 + sy(8)
        files = [("📁", "书籍", "12 项"), ("📁", "字体", "8 项"), ("📁", "壁纸", "36 项"), ("📄", "不消费的一年.epub", "2.4 MB"),
                 ("📄", "无人生还.epub", "1.8 MB"), ("📄", "悉达多.epub", "980 KB"), ("📄", "百年孤独.epub", "3.1 MB"),
                 ("📄", "阅读笔记.md", "14 KB"), ("📄", "书签导出.txt", "6 KB")]
        for i, (ic, nm, meta) in enumerate(files):
            ry = y + i * 86
            if ry + 86 > 1212 - 110:
                break
            if mode == "select":
                p.box(30, ry + 20, 36, 36, border="#000", bw=3, radius=18, bg="#000" if i in (3, 4) else "#fff")
            p.text(82, ry, 420, 86, nm, size=26)
            p.text(480, ry, 172, 86, meta, size=22, align="right")
            p.line(24, ry + 84, CW - 48, 1)
        if mode == "browse":
            p.text(0, 1150, CW, 52, "1/3   （长按进入多选）", size=25, align="center")
            p.items.append("<a class='el' href='files_select.html' style='left:0;top:450px;width:680px;height:120px;'></a>")
            p.spec.append({"kind": "hint-zone", "x": 0, "y": 450, "w": 680, "h": 120, "link": "files_select.html"})
        else:
            p.box(0, 1100, CW, 112, bg="#fff", border="#000", bw=2)
            p.button(20, 1118, 196, 76, "取消", link="files.html", size=26)
            p.button(238, 1118, 196, 76, "移动 (2)", link="files.html", size=26)
            p.button(456, 1118, 204, 76, "删除 (2)", link="files.html", size=26, filled=True)
        return p

    pages.append(files_page("files", "文件管理（目录浏览）", "browse"))
    pages.append(files_page("files_select", "文件管理（多选模式）", "select"))

    p = files_page("files_menu", "文件管理（目录菜单）", "browse")
    p.box(200, 110, 452, 380, bg="#fff", border="#000", bw=3, radius=16)
    for i, m in enumerate(["新建文件夹", "按名称排序", "按时间排序", "批量管理", "粘贴到此目录"]):
        p.text(224, 124 + i * 72, 400, 64, m, size=26, link="files_select.html" if m == "批量管理" else "files.html")
    pages.append(p)

    # ---------- 传输 Cloud ----------
    p = Page("cloud", "传输（文件同步主页）", G_FILES, "CloudScreen::Create()",
             "main/ui/apps/cloud/cloud_screen.cc", "approx", "热点上传主页：热点开关 + 地址/二维码 + 进度同步")
    p.page_header("传输", back="home.html")
    p.text(32, 150, 400, 50, "Wi-Fi 热点传书", size=30, bold=True)
    p.switch(564, 154, True)
    p.box(40, 230, 600, 120, bg="#f6f6f4", border="#000", bw=2, radius=12)
    p.text(60, 240, 560, 50, "浏览器打开地址", size=25)
    p.text(60, 290, 560, 48, "http://192.168.4.1", size=30, bold=True)
    p.box(190, 380, 300, 300, bg="#fff", border="#000", bw=3)
    for r in range(12):
        for c in range(12):
            if (r * 7 + c * 3 + r * c) % 3 == 0:
                p.box(202 + c * 23, 392 + r * 23, 18, 18, bg="#000")
    p.text(0, 690, CW, 40, "扫码或输入地址上传书籍 / 壁纸", size=25, align="center")
    p.button(40, 760, 600, 80, "正在传输 3 个文件 ›", link="cloud_upload.html", size=26)
    p.text(40, 880, 600, 50, "阅读进度同步", size=30, bold=True)
    p.button(40, 946, 600, 80, "上传进度到云端", link="book_home.html", size=26)
    pages.append(p)

    p = Page("cloud_upload", "传输（文件传输队列）", G_FILES, "CloudScreen 传输中",
             "main/ui/apps/cloud/cloud_screen.cc", "approx")
    p.page_header("正在传输", back="cloud.html")
    items = [("不消费的一年.epub", 100), ("人类简史.epub", 64), ("山间来信.epub", 21)]
    for i, (nm, pct) in enumerate(items):
        ry = 180 + i * 170
        p.text(40, ry, 600, 44, nm, size=26)
        p.progress(40, ry + 56, 540, 16, pct, bw=2, radius=8)
        p.text(590, ry + 40, 60, 44, f"{pct}%", size=22, align="right")
    p.button(40, 940, 600, 80, "完成，返回传输页", link="cloud.html", size=26, filled=True)
    pages.append(p)

    # ---------- 百问 / 待办 / WorkBuddy / 商店 / 电话短信 ----------
    p = Page("assistant", "百问（对话首页）", G_MISC, "AssistantScreen::Create()",
             "main/ui/apps/assistant/assistant_screen.cc:521", "approx")
    p.page_header("百问", back="home.html")
    p.box(28, 150, 500, 130, bg="#fff", border="#000", bw=2, radius=20)
    p.text(48, 160, 460, 110, "帮我推荐三本关于极简生活的书，不要太长。", size=26, wrap=True)
    p.box(96, 304, 556, 230, bg="#000", radius=20)
    p.text(116, 316, 516, 206, "推荐：《不消费的一年》《瓦尔登湖》《简单生活之本质》。第一本实践性最强，适合入门。", size=25, wrap=True, color="#fff")
    p.button(200, 960, 280, 120, "按住说话", link="assistant_listening.html", filled=True, radius=60, size=28)
    pages.append(p)

    p = Page("assistant_listening", "百问（聆听中）", G_MISC, "Assistant 聆听态",
             "main/ui/apps/assistant/assistant_screen.cc", "approx")
    p.page_header("正在聆听…", back="assistant.html")
    p.text(0, 380, CW, 80, "松手结束，长按可打断", size=26, align="center")
    for i in range(24):
        hh = [40, 90, 150, 220, 180, 110][i % 6]
        p.box(80 + i * 22, 540 - hh // 2, 12, hh, bg="#000", radius=6)
    p.button(220, 920, 240, 100, "取消", link="assistant.html", size=28, radius=50)
    pages.append(p)

    p = Page("checklist", "待办清单", G_MISC, "ChecklistScreen::Create()",
             "main/ui/apps/checklist/checklist_screen.cc:1239", "approx")
    p.page_header("待办", back="home.html", right="+ 新建")
    todos = [("给 Kindle 下载新书", True), ("回复产品群反馈", True), ("整理 SD 卡壁纸目录", False), ("测试墨水屏局刷", False), ("缴纳话费", False)]
    for i, (t, done) in enumerate(todos):
        ry = 150 + i * 110
        p.box(32, ry + 18, 40, 40, border="#000", bw=3, radius=8, bg="#000" if done else "#fff")
        p.text(92, ry, 460, 76, t + ("（已完成）" if done else ""), size=27)
        p.line(32, ry + 98, CW - 64, 2)
    p.button(32, 990, CW - 64, 80, "今日完成 2 / 5 · 查看全部", link="checklist.html", size=26)
    pages.append(p)

    p = Page("workbuddy", "WorkBuddy 应用", G_MISC, "WorkBuddyScreen",
             "main/ui/apps/workbuddy/workbuddy_screen.cc:1383", "approx")
    p.page_header("WorkBuddy", back="home.html")
    for i, (t, s) in enumerate([("今日日程", "3 项待跟进任务"), ("代码评审", "2 个 PR 待处理"), ("知识库", "最近同步 10 分钟前")]):
        ry = 160 + i * 180
        p.box(28, ry, 624, 150, bg="#fff", border="#000", bw=2, radius=16)
        p.text(52, ry + 20, 560, 44, t, size=28, bold=True)
        p.text(52, ry + 76, 560, 44, s, size=25)
    pages.append(p)

    p = Page("store", "应用商店", G_MISC, "AppStoreScreen::Create()",
             "main/ui/apps/app_store/app_store_screen.cc", "approx")
    p.page_header("应用商店", back="home.html", right="已安装")
    tabs = ["推荐", "效率", "工具", "游戏"]
    for i, t in enumerate(tabs):
        p.button(28 + i * 158, 138, 148, 52, t, link="store.html", size=25, filled=(i == 0), radius=26)
    apps = [("番茄钟", "专注计时小工具"), ("古诗词", "每日一首诗词卡片"), ("天气日历", "桌面天气与黄历"), ("数独", "经典数字谜题")]
    for i, (nm, ds) in enumerate(apps):
        ry = 216 + i * 176
        p.box(28, ry, 624, 156, bg="#fff", border="#000", bw=2, radius=16)
        p.box(48, ry + 26, 100, 100, border="#000", bw=3, radius=20, label={"text": nm[0], "size": 36})
        p.text(168, ry + 20, 280, 50, nm, size=28, bold=True)
        p.text(168, ry + 80, 280, 44, ds, size=22)
        p.button(472, ry + 48, 156, 62, "安装" if i != 0 else "打开", link="app_runtime.html", size=24, filled=(i == 0), radius=31)
    pages.append(p)

    p = Page("app_runtime", "第三方应用运行页", G_MISC, "AppRuntime（AppStoreRuntime）",
             "main/ui/apps/app_store/app_store_runtime.cc:486", "approx")
    p.page_header("番茄钟", back="store.html")
    p.text(0, 360, CW, 140, "25:00", size=96, align="center")
    p.button(140, 560, 180, 90, "开始", link="app_runtime.html", size=30, filled=True, radius=45)
    p.button(360, 560, 180, 90, "重置", link="app_runtime.html", size=30, radius=45)
    pages.append(p)

    p = Page("phone", "电话", G_MISC, "PhoneScreen::Create()",
             "main/ui/apps/telephony/phone_screen.cc:1036", "approx")
    p.page_header("电话", back="home.html")
    for i, t in enumerate(["138 0000 1234  14:20", "10086  昨天", "张工  周二"]):
        ry = 150 + i * 96
        p.text(32, ry, 480, 80, t, size=26)
        p.line(32, ry + 90, CW - 64, 2)
    p.box(40, 470, 600, 500, border="#000", bw=2, radius=20)
    for r in range(4):
        for c in range(3):
            k = r * 3 + c + 1
            lbl = str(k) if k <= 9 else ["", "0", "#"][c]
            if r == 3 and c == 0:
                lbl = "*"
            p.text(40 + c * 200, 486 + r * 120, 200, 100, lbl, size=40, align="center")
    p.button(160, 1000, 360, 96, "拨打", link="phone.html", filled=True, radius=48, size=30)
    pages.append(p)

    p = Page("sms", "短信", G_MISC, "PhoneScreen::CreateSms()",
             "main/ui/apps/telephony/phone_screen.cc", "approx")
    p.page_header("短信", back="home.html")
    for i, (s, msg) in enumerate([("10086", "您本月套餐剩余流量 12GB…"), ("银行", "尾号 8888 账户支出 45.00 元…"), ("快递", "您的包裹已到达驿站…")]):
        ry = 150 + i * 150
        p.text(32, ry, 120, 120, s, size=28, bold=True)
        p.text(160, ry, 480, 120, msg, size=25, wrap=True)
        p.line(32, ry + 136, CW - 64, 2)
    pages.append(p)

    return pages
