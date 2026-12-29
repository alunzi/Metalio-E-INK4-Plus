"""阅读首页候选：留白·静读（book_home_quiet）。

设计原则：
- 0 条分割线、0 个卡片外框，区块之间只靠留白（44~48px）分隔。
- 四角统一圆角（封面 r=14，按钮胶囊 r=h/2），取消原版 bitmap mask 与左右不一致的圆弧。
- 细描边胶囊进度条（12px 高，1px 墨线轨道 + 实心黑内芯），取代 24px 粗轨 + 43px 大圆钮。
- 周柱状图按本周最高一天动态归一化（不再用 24h 量程导致柱子只有 4px），零时长不画数字 0。
- 封面占位改为黑白编辑装帧（深/浅对比），更贴近真书封面上屏后的观感。
"""
from html import escape as esc

from ui_kit import Page, sx, sy, CW

G_BOOK = "阅读应用"


def art_cover(p, x, y, w, h, title, style="editorial", link=None, r=14, sub=""):
    """绘制带统一圆角的黑白书封占位（局部 viewBox，spec 记录 radius/bw 供量化）。"""
    W, H = w, h
    clip_id = f"aq_{p.id}_{x}_{y}"
    pad = 2
    inner_w, inner_h = W - 2 * pad, H - 2 * pad
    body = []
    if style == "editorial":
        # 浅色纸感封面：上方留白、中部墨圆、底部黑带反白字
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{inner_h}' fill='#f4f1ea'/>")
        body.append(f"<circle cx='{W/2}' cy='{H*0.40:.0f}' r='{W*0.27:.0f}' fill='#111'/>")
        band_h = int(H * 0.25)
        body.append(f"<rect x='{pad}' y='{H-pad-band_h}' width='{inner_w}' height='{band_h}' fill='#111'/>")
        ts = 25
        body.append(f"<text x='{W/2}' y='{H - band_h*0.42:.0f}' text-anchor='middle' font-size='{ts}' font-weight='600' fill='#fff'>{esc(title[:6])}</text>")
        body.append(f"<text x='{pad+18}' y='{pad+32}' font-size='14' fill='#333'>MINIMAL</text>")
    elif style == "noir":
        # 深色悬疑封面：全黑底 + 细白内框 + 竖排感大字
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{inner_h}' fill='#111'/>")
        body.append(f"<rect x='{pad+12}' y='{pad+12}' width='{inner_w-24}' height='{inner_h-24}' fill='none' stroke='#fff' stroke-width='1.5'/>")
        ts = 28
        y0 = int(H * 0.26)
        for i, ch in enumerate(title[:4]):
            body.append(f"<text x='{W/2}' y='{y0 + i*36}' text-anchor='middle' font-size='{ts}' font-weight='700' fill='#fff'>{esc(ch)}</text>")
    elif style == "geo":
        # 几何块面封面：大色块切分 + 干净竖向留白
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{inner_h}' fill='#f2f0ec'/>")
        body.append(f"<rect x='{pad}' y='{pad}' width='{int(inner_w*0.46)}' height='{int(inner_h*0.58)}' fill='#111'/>")
        body.append(f"<rect x='{int(W*0.56)}' y='{int(H*0.14)}' width='{int(W*0.32)}' height='{int(W*0.32)}' fill='none' stroke='#111' stroke-width='5'/>")
        ts = 24
        chars = title[:3]
        for i, ch in enumerate(chars):
            body.append(f"<text x='{int(W*0.72)}' y='{int(H*0.63) + i*32}' text-anchor='middle' font-size='{ts}' font-weight='600' fill='#111'>{esc(ch)}</text>")
    elif style == "bands":
        # 编辑横带封面：白底细横带书名 + 底部粗墨带
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{inner_h}' fill='#fff'/>")
        for k in range(3):
            by = int(H * (0.16 + k * 0.09))
            bw_band = inner_w - 32 - k * 14
            body.append(f"<rect x='{pad+16}' y='{by}' width='{bw_band}' height='{6 if k != 1 else 12}' fill='#111'/>")
        ts = 24
        for i, ch in enumerate(title[:5]):
            body.append(f"<text x='{W/2}' y='{int(H*0.52) + i*30}' text-anchor='middle' font-size='{ts}' font-weight='600' fill='#111'>{esc(ch)}</text>")
        body.append(f"<rect x='{pad}' y='{H-pad-int(H*0.08)}' width='{inner_w}' height='{int(H*0.08)}' fill='#111'/>")
    else:
        # 条纹构成封面：上半细线带 + 下方大字书名
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{inner_h}' fill='#fff'/>")
        band_h = int(H * 0.36)
        body.append(f"<rect x='{pad}' y='{pad}' width='{inner_w}' height='{band_h}' fill='#dedbd4'/>")
        for k in range(5):
            ly = pad + 20 + k * max(8, (band_h - 28) // 5)
            body.append(f"<line x1='{pad+18}' y1='{ly}' x2='{W-pad-18}' y2='{ly}' stroke='#111' stroke-width='4'/>")
        ts = 24
        short = title[:3]
        for i, ch in enumerate(short):
            body.append(f"<text x='{W/2}' y='{int(H*0.58) + i*32}' text-anchor='middle' font-size='{ts}' font-weight='600' fill='#111'>{esc(ch)}</text>")

    svg = (f"<svg width='{w}' height='{h}' viewBox='0 0 {W} {H}' style='display:block;'>"
           f"<defs><clipPath id='{clip_id}'><rect x='0' y='0' width='{W}' height='{H}' rx='{r}' ry='{r}'/></clipPath></defs>"
           f"<g clip-path='url(#{clip_id})'>" + "".join(body) +
           f"</g><rect x='1' y='1' width='{W-2}' height='{H-2}' rx='{r-1}' ry='{r-1}' fill='none' stroke='#000' stroke-width='2'/></svg>")
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    p.items.append(f"<{tag} class='el' {href}style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'>{svg}</{tag}>")
    p.spec.append({"kind": "cover", "x": x, "y": y, "w": w, "h": h, "radius": r, "bw": 2,
                   "mode": "rounded", "text": title, "link": link or ""})


def pill_bar(p, x, y, w, h, pct, link=None, bw=2, inset=1):
    """细胶囊进度条：白底墨线外框 + 居中黑色实心内芯（坐标相对外框左上角）。"""
    pct = max(0, min(100, pct))
    avail_w = w - 2 * bw - 2 * inset
    avail_h = h - 2 * bw - 2 * inset
    inner_w = max(0, int(avail_w * pct / 100))
    inner = ""
    if inner_w > 0:
        inner = (f"<div style='position:absolute;left:{inset}px;top:{inset}px;"
                 f"width:{inner_w}px;height:{avail_h}px;background:#000;border-radius:{avail_h//2}px;'></div>")
    style = (f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;border-radius:{h//2}px;"
             f"background:#fff;border:{bw}px solid #000;")
    tag = "a" if link else "div"
    href = f"href='{link}' " if link else ""
    p.items.append(f"<{tag} class='el' {href}style='{style}'>{inner}</{tag}>")
    p.spec.append({"kind": "progress", "x": x, "y": y, "w": w, "h": h, "pct": pct,
                   "radius": h // 2, "bw": bw, "inset": inset, "link": link or ""})


def build_quiet_page():
    p = Page(
        "book_home_quiet",
        "阅读首页（留白·静读 候选）",
        G_BOOK,
        "RenderReadingHome()（改版提案 v2）",
        "候选设计：零分割线/零卡框 + 统一圆角 + 动态量程周柱图",
        "exact",
        "全部元素只用黑白与现有 25/30px 字体；坐标可直接映射 LVGL（spec JSON）",
        status="candidate",
    )
    p.statusbar()

    MX = 32
    MW = CW - 2 * MX  # 616，右边界 x = 648

    # ---- 顶栏：仅文字，不用方框按钮 ----
    p.text(MX, 80, 160, 44, "阅读", size=30, bold=True)
    p.text(MX + MW - 220, 80, 220, 44, "⇅  同步进度", size=25, align="right", link="cloud.html")

    # ---- Hero：封面 + 在读书信息 + 主行动（组合成同一视觉块） ----
    hx, hy = MX, 156
    cw, ch = 208, 292
    art_cover(p, hx, hy, cw, ch, "不消费的一年", style="editorial", link="book_reader.html", r=14)

    rx = hx + cw + 28  # 268
    rw = CW - MX - rx  # 380，与进度条/按钮右边界 648 对齐
    p.text(rx, hy, rw, 32, "正在阅读", size=25)
    p.text(rx, hy + 36, rw, 42, "不消费的一年", size=30, bold=True)
    p.text(rx, hy + 82, rw, 32, "第三章 · 衣物与衣橱", size=25)

    p.text(rx, hy + 134, 240, 34, "阅读进度", size=25)
    p.text(rx + rw - 120, hy + 130, 120, 38, "47%", size=30, bold=True, align="right")
    pill_bar(p, rx, hy + 176, rw, 12, 47, link="book_reader.html")

    p.button(rx, hy + ch - 76, rw, 76, "继续阅读", link="book_reader.html",
             filled=True, radius=10, size=30, bw=0)

    # ---- 本周阅读：标题与大数字同一行，下面圆润柱图，不画数字 0 ----
    wy = 496
    p.text(MX, wy, 240, 40, "本周阅读", size=30, bold=True)
    p.text(MX + MW - 260, wy, 260, 40, "83.3 分钟", size=30, bold=True, align="right")

    # 动态量程：本周最高一天 = 88px（替代原版固定 24h 量程）
    baseline = 640
    max_bar_h = 88
    mins = [83, 32, 0, 45, 12, 0, 25]  # 示例：多日分布展示动态量程效果
    m_max = max(mins) or 1
    slot = MW // 7  # 88
    days = ["一", "二", "三", "四", "五", "六", "日"]
    for i, m in enumerate(mins):
        bw = 40
        bx = MX + i * slot + (slot - bw) // 2
        if m > 0:
            bh = max(20, m * max_bar_h // m_max)
            p.box(bx, baseline - bh, bw, bh, bg="#000", radius=6)
            p.spec[-1]["text"] = f"{m}min"
        else:
            # 零时长：不画 0 数字，只在基线处留一小段直基线作位置锚点
            p.box(bx + (bw - 20) // 2, baseline - 3, 20, 3, bg="#000", radius=0)
        p.text(MX + i * slot, baseline + 10, slot, 32, days[i], size=25, align="center")

    # 累计数据合并成一行纯文字，去掉三列格子和竖线
    p.text(MX, 694, MW, 34, "累计阅读 1.4 小时   ·   读完 0 本", size=25)

    # ---- 最近阅读：右置纯文字入口，下方三封面等距铺满内容宽 ----
    ry = 776
    p.text(MX, ry, 240, 44, "最近阅读", size=30, bold=True)
    p.text(MX + MW - 200, ry + 2, 200, 40, "我的书架 ›", size=25, align="right", link="bookshelf_quiet.html")

    gap = 20
    cw2 = (MW - 2 * gap) // 3  # 192
    covers = [
        ("不消费的一年", "editorial", 47),
        ("无人生还", "noir", 12),
        ("悉达多", "stripe", 68),
    ]
    for i, (t, st, pct) in enumerate(covers):
        cx = MX + i * (cw2 + gap)  # 32, 244, 456；末列右边界 648 与外网格对齐
        cy = 836
        ch2 = 268
        art_cover(p, cx, cy, cw2, ch2, t, style=st, link="book_reader.html", r=14)
        p.text(cx, cy + ch2 + 14, cw2, 34, t, size=25, align="center", link="book_reader.html")
        # 每本书下方一条极细进度尺，替代角标方框
        pill_bar(p, cx + (cw2 - 120) // 2, cy + ch2 + 56, 120, 10, pct, link="book_reader.html")

    return p
