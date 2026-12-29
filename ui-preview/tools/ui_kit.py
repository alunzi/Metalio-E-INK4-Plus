"""LVGL 界面 -> 静态 HTML 组件映射（坐标为 680x1212 内容区像素，左上角原点）。"""
import html
import json

CW, CH = 680, 1212  # DISPLAY_CONTENT_W / H


def sx(n):
    return (n * CW + 240) // 480


def sy(n):
    return (n * CH + 400) // 800


def esc(s):
    return html.escape(str(s), quote=True)


class Page:
    def __init__(self, pid, title, group, entry="", source="", level="approx", note="", status="current"):
        self.id = pid
        self.title = title
        self.group = group
        self.entry = entry
        self.source = source
        self.level = level
        self.note = note
        self.status = status
        self.items = []
        self.spec = []

    def _push(self, tag_html, spec):
        self.items.append(tag_html)
        self.spec.append(spec)

    def box(self, x, y, w, h, bg=None, border=None, bw=2, radius=0, opacity=1.0, extra="", label=None):
        style = f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;border-radius:{radius}px;"
        if bg:
            style += f"background:{bg};"
        if border:
            style += f"border:{bw}px solid {border};"
        if opacity != 1.0:
            style += f"opacity:{opacity};"
        content = ""
        if label:
            content = f"<div style='width:100%;height:100%;display:flex;align-items:center;justify-content:center;color:{label.get('color','#000')};font-size:{label.get('size',25)}px'>{esc(label['text'])}</div>"
        tag = f"<div class='el' style='{style}{extra}'>{content}</div>"
        self._push(tag, {"kind": "box", "x": x, "y": y, "w": w, "h": h, "radius": radius, "bw": bw if border else 0,
                         "bg": bg or "", "border": border or ""})
        return self

    def text(self, x, y, w, h, s, size=25, bold=False, align="left", color="#000", valign="middle", wrap=False, link=None):
        cls = "el txt"
        if align in ("center", "right"):
            cls += " " + align
        if valign == "top":
            cls += " top"
        if wrap:
            cls += " wrap"
        if bold:
            cls += " b"
        style = f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;font-size:{size}px;color:{color};"
        if link:
            tag = f"<a class='{cls}' href='{link}' style='{style}'>{esc(s)}</a>"
        else:
            tag = f"<div class='{cls}' style='{style}'>{esc(s)}</div>"
        self._push(tag, {"kind": "text", "x": x, "y": y, "w": w, "h": h, "text": s, "size": size,
                         "bold": bold, "align": align, "link": link or ""})
        return self

    def button(self, x, y, w, h, label, link=None, size=25, filled=False, radius=6, bw=2, align="center", icon=""):
        bg = "#000" if filled else "#fff"
        fg = "#fff" if filled else "#000"
        style = (f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;border-radius:{radius}px;"
                 f"background:{bg};color:{fg};border:{bw}px solid #000;font-size:{size}px;")
        cls = "el center-both" + (" b" if filled else "")
        txt = (esc(icon) + " " if icon else "") + esc(label)
        if align == "left":
            style += "justify-content:flex-start;padding-left:18px;"
        if link:
            tag = f"<a class='{cls}' href='{link}' style='{style}'>{txt}</a>"
        else:
            tag = f"<div class='{cls}' style='{style}'>{txt}</div>"
        self._push(tag, {"kind": "button", "x": x, "y": y, "w": w, "h": h, "text": label, "size": size,
                         "filled": filled, "radius": radius, "link": link or ""})
        return self

    def line(self, x, y, w, h=2, color="#000"):
        self.box(x, y, w, h, bg=color)

    def switch(self, x, y, on=False, link=None):
        # settings_common.cc:461  UiSx(49) x UiSy(27) = 69 x 41
        w, h = sx(49), sy(27)
        bg = "#000" if on else "#fff"
        tag = f"<{'a' if link else 'div'} class='el' " + (f"href='{link}' " if link else "") + \
            f"style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;border-radius:{h//2}px;background:{bg};border:3px solid #000;'>"
        k = h - 12
        kx = (w - k - 8) if on else 6
        kbg = "#fff" if on else "#000"
        tag += f"<div style='position:absolute;left:{kx}px;top:4px;width:{k}px;height:{k}px;border-radius:50%;background:{kbg};'></div>"
        tag += f"</{'a' if link else 'div'}>"
        self._push(tag, {"kind": "switch", "x": x, "y": y, "w": w, "h": h, "on": on, "link": link or ""})
        return self

    def progress(self, x, y, w, h, pct, fill="#000", track="#fff", bw=0, radius=None, link=None):
        r = h // 2 if radius is None else radius
        style = (f"left:{x}px;top:{y}px;width:{w}px;height:{h}px;border-radius:{r}px;background:{track};"
                 f"border:{bw}px solid #000;")
        inner_w = int(max(0, min(100, pct)) * w / 100)
        inner = f"<div style='position:absolute;left:0;top:0;width:{inner_w}px;height:{h}px;background:{fill};border-radius:{r}px;'></div>"
        if link:
            tag = f"<a class='el' href='{link}' style='{style}'>{inner}</a>"
        else:
            tag = f"<div class='el' style='{style}'>{inner}</div>"
        self._push(tag, {"kind": "progress", "x": x, "y": y, "w": w, "h": h, "pct": pct, "link": link or ""})
        return self

    def cover(self, x, y, w, h, title="书名", mode="right", link=None, bw=4, sub=""):
        """mode: right=原版左直角右圆角 / square=全直角 / rounded=四角统一圆角（局部 viewBox）"""
        r = max(10, min(w // 6, min(w, h) // 2 - 2))
        rr = min(16, w // 12)
        W, H = w, h
        if mode == "square":
            clip_d = f"M0 0 H{W} V{H} H0 Z"
            stroke = f"<rect x='{bw/2}' y='{bw/2}' width='{W-bw}' height='{H-bw}' fill='none' stroke='#000' stroke-width='{bw}'/>"
        elif mode == "right":
            clip_d = f"M0 0 H{W-r} A{r} {r} 0 0 1 {W} {r} V{H-r} A{r} {r} 0 0 1 {W-r} {H} H0 Z"
            stroke = f"<path d='M{bw/2} {bw/2} H{W-r} A{r-bw/2} {r-bw/2} 0 0 1 {W-bw/2} {r} V{H-r} A{r-bw/2} {r-bw/2} 0 0 1 {W-r} {H-bw/2} H{bw/2} Z' fill='none' stroke='#000' stroke-width='{bw}'/>"
        else:
            clip_d = f"M{rr} 0 H{W-rr} A{rr} {rr} 0 0 1 {W} {rr} V{H-rr} A{rr} {rr} 0 0 1 {W-rr} {H} H{rr} A{rr} {rr} 0 0 1 0 {H-rr} V{rr} A{rr} {rr} 0 0 1 {rr} 0 Z"
            stroke = f"<rect x='{bw/2}' y='{bw/2}' width='{W-bw}' height='{H-bw}' rx='{rr}' fill='none' stroke='#000' stroke-width='{bw}'/>"
        cid = f"c_{self.id}_{x}_{y}"
        svg = (f"<svg width='{w}' height='{h}' viewBox='0 0 {W} {H}' style='display:block;'>"
               f"<defs><clipPath id='{cid}'><path d='{clip_d}'/></clipPath></defs>"
               f"<g clip-path='url(#{cid})'>"
               f"<rect x='0' y='0' width='{W}' height='{H}' fill='#e9e9e6'/>"
               f"<rect x='{int(w*0.08)}' y='{int(h*0.08)}' width='{int(w*0.84)}' height='{int(h*0.84)}' fill='#dcdcd8'/>"
               f"<circle cx='{w/2}' cy='{int(h*0.46)}' r='{int(w*0.32)}' fill='#f6f6f4'/>")
        ts = min(30, max(14, int(w * 0.15)))
        short = title[:6]
        per = max(1, min(4, int(w * 0.72 / ts)))
        lines = [short[i:i+per] for i in range(0, len(short), per)][:3]
        ty = int(h * 0.38)
        for ln in lines:
            svg += f"<text x='{w/2}' y='{ty}' text-anchor='middle' font-size='{ts}' font-weight='600' fill='#111'>{esc(ln)}</text>"
            ty += int(ts * 1.18)
        if sub:
            svg += f"<text x='{w/2}' y='{int(h*0.88)}' text-anchor='middle' font-size='14' fill='#333'>{esc(sub)}</text>"
        svg += f"</g>{stroke}</svg>"
        tag_name = "a" if link else "div"
        href = f"href='{link}' " if link else ""
        self.items.append(f"<{tag_name} class='el' {href}style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'>{svg}</{tag_name}>")
        self.spec.append({"kind": "cover", "x": x, "y": y, "w": w, "h": h, "mode": mode, "text": title, "link": link or ""})
        return self

    def statusbar(self, clock=True):
        # ScreenStatusBarHeight = line_height(36) + 2*kStatusPadV(12) = 60
        self.line(0, 59, CW, 2)
        self.text(16, 8, 40, 44, "◒", size=24)
        self.text(250, 8, 180, 44, "16:48", size=30, align="center")
        self.text(510, 8, 84, 44, "92%", size=25, align="right")
        self.box(604, 20, 56, 28, border="#000", bw=3, radius=3)
        self.box(608, 24, 44, 20, bg="#000")
        self.box(660, 28, 5, 12, bg="#000")
        return self

    def page_header(self, title, back=None, right=None, right_link=None, title_side=100):
        self.statusbar()
        hh = sy(38)  # kScreenListHeaderH = 58
        top = 60
        if back:
            self.text(28, top, 68, hh, "‹", size=36, bold=True, align="center", link=back)
        self.text(title_side, top, CW - 2 * title_side, hh, title, size=30, bold=True, align="center")
        if right:
            self.button(CW - 28 - 112, top + 8, 112, hh - 16, right, link=right_link, size=25, radius=6, bw=2)
        return top + hh  # 118

    def save(self, out_dir, spec_dir):
        import os
        os.makedirs(out_dir, exist_ok=True)
        os.makedirs(spec_dir, exist_ok=True)
        doc = (f"<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
               f"<title>{esc(self.title)}</title><link rel='stylesheet' href='../assets/ui.css'></head>"
               f"<body><div class='viewport'><div class='screen' id='screen'>" + "\n".join(self.items) + "</div></div></body></html>")
        with open(os.path.join(out_dir, f"{self.id}.html"), "w", encoding="utf-8") as f:
            f.write(doc)
        links = sorted({e["link"].split("/")[-1].replace(".html", "") for e in self.spec if e.get("link")})
        meta = {"id": self.id, "title": self.title, "group": self.group, "entry": self.entry,
                "source": self.source, "level": self.level, "note": self.note, "status": self.status,
                "elements": len(self.spec), "links": links}
        with open(os.path.join(spec_dir, f"{self.id}.json"), "w", encoding="utf-8") as f:
            json.dump({"meta": meta, "elements": self.spec}, f, ensure_ascii=False, indent=2)
        return meta
