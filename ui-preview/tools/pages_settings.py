"""设置首页 / 19 个 Tab / 设置二级页 / 测试子页。"""
from ui_kit import Page, sx, sy, CW

G_SET = "设置"
G_TEST = "设置与测试"

ROW_H = sy(51)          # 77
SIDE_X = 28             # kScreenListSideInset
SIDE_W = CW - 2 * SIDE_X  # 624


def _row(p, x, y, w, title, kind="nav", value="", link=None, h=ROW_H):
    p.text(x + 16, y, w - 220 if kind != "switch_on" and kind != "switch_off" else w - 120, h, title, size=28)
    if kind in ("switch_on", "switch_off"):
        p.switch(x + w - sx(49) - 16, y + (h - sy(27)) // 2, on=(kind == "switch_on"), link=link)
    elif value:
        p.text(x + w // 2, y, w // 2 - 44, h, value, size=25, align="right")
    if kind == "nav":
        p.text(x + w - 34, y, 30, h, "›", size=28, align="right")
    if link:
        p.items.append(f"<a class='el' href='{link}' style='left:{x}px;top:{y}px;width:{w}px;height:{h}px;'></a>")
    p.spec.append({"kind": "row", "x": x, "y": y, "w": w, "h": h, "text": title, "link": link or ""})


def group(p, x, y, w, rows, last_border=True):
    h = ROW_H * len(rows)
    p.box(x, y, w, h, bg="#fff", border="#000", bw=sx(2), radius=sx(14))
    for i, r in enumerate(rows):
        if len(r) == 3:
            title, kind, value = r
            link = None
        else:
            title, kind, value, link = r
        ry = y + i * ROW_H
        _row(p, x, ry, w, title, kind, value, link)
        if i < len(rows) - 1:
            p.line(x + 16, ry + ROW_H - 1, w - 32, 1)
    # group 末行 1px 线覆盖修正：group 自带 3px 外框
    return y + h


def sec(p, y, title):
    p.text(SIDE_X + sx(8), y, 560, 42, title, size=30, bold=True)
    return y + 42 + sy(8)


def settings_shell(pid, title, back="settings.html"):
    p = Page(pid, title, G_SET, "SettingsScreen", "main/ui/apps/settings/settings_screen.cc", "approx",
             "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意")
    top = p.page_header(title, back=back)
    p.note_y = top + sy(8) + sy(8)  # 130
    return p


def build_settings_pages():
    pages = []

    # ---- 设置首页（ShowHome 分组，用 offset 模拟滚动） ----
    def settings_home(pid, title, offset=0):
        p = settings_shell(pid, title, back=None)
        y = 118 + sy(8) - offset
        # 设备卡
        dev = group(p, SIDE_X, y, SIDE_W, [("Metalio E-Ink4 Plus", "nav", "查看设备信息", "set_about.html")])
        y = dev + sy(8)
        y = sec(p, y, "连接")
        y = group(p, SIDE_X, y, SIDE_W, [
            ("Wi-Fi", "nav", "已连接", "set_wifi.html"),
            ("蓝牙", "nav", "已关闭", "set_bluetooth.html"),
            ("蜂窝网络", "nav", "4G 在线", "set_cellular.html"),
            ("翻页器", "nav", "", "set_pager.html"),
        ]) + sy(8)
        y = sec(p, y, "显示")
        y = group(p, SIDE_X, y, SIDE_W, [
            ("主题", "nav", "经典卡片", "set_theme.html"),
            ("字体", "nav", "默认字体", "set_font.html"),
            ("前光", "nav", "关闭", "set_frontlight.html"),
            ("屏幕", "nav", "均衡刷新", "set_screen.html"),
        ]) + sy(8)
        y = sec(p, y, "偏好")
        y = group(p, SIDE_X, y, SIDE_W, [
            ("震动反馈", "switch_on", "", None),
            ("来电设置", "nav", "", "set_incoming.html"),
            ("按键与手势", "nav", "", "set_keys.html"),
            ("百问", "nav", "", "set_conversation.html"),
            ("电源", "nav", "", "set_power.html"),
            ("语言", "nav", "简体中文", "set_language.html"),
        ]) + sy(8)
        y = sec(p, y, "系统")
        y = group(p, SIDE_X, y, SIDE_W, [
            ("日期与时间", "nav", "", "set_datetime.html"),
            ("新手引导", "nav", "已完成", "onboarding.html"),
            ("测试", "nav", "", "set_test.html"),
            ("日志", "nav", "", "set_log.html"),
        ])
        p.note = f"设置首页整组按真实分组绘制（offset={offset} 模拟 lv_obj_scroll_to_y）"
        if offset == 0:
            p.text(0, 1152, CW, 40, "向下翻页查看更多（点击右侧翻页链接）", size=22, align="center")
            p.button(CW - 28 - 140, 1148, 140, 48, "下一屏 ›", link="settings_2.html", size=22, bw=2, radius=8)
        else:
            p.button(28, 1148, 150, 48, "‹ 上一屏", link="settings.html", size=22, bw=2, radius=8)
        return p

    pages.append(settings_home("settings", "设置（首页上半）", 0))
    pages.append(settings_home("settings_2", "设置（首页下半）", 560))

    # ---- 19 个 Tab ----
    def tab(pid, title, rows_builder, back="settings.html"):
        p = settings_shell(pid, title, back=back)
        rows_builder(p, p.note_y)
        return p

    def wifi_b(p, y):
        p.text(40, y, 300, 40, "无线网络", size=25, bold=True)
        y = group(p, SIDE_X, y + 46, SIDE_W, [
            ("Wi-Fi 开关", "switch_on", "", None),
            ("连接方式", "nav", "自动连接", "set_wifi.html"),
        ]) + 26
        p.text(40, y, 400, 40, "可用网络", size=25)
        y = group(p, SIDE_X, y + 44, SIDE_W, [
            ("Home_5G", "nav", "已连接", "network_standalone.html"),
            ("Office-Guest", "nav", "信号强", "network_standalone.html"),
            ("CoffeeWiFi", "nav", "信号中", "network_standalone.html"),
            ("Metalio-AP", "nav", "开放网络", "network_standalone.html"),
        ])
    pages.append(tab("set_wifi", "Wi-Fi", wifi_b))

    def font_b(p, y):
        y = group(p, SIDE_X, y, SIDE_W, [
            ("系统字体", "nav", "默认", "set_font.html"),
            ("字体大小", "nav", "标准", "set_font.html"),
            ("粗体增强", "switch_off", "", None),
        ]) + 30
        p.box(SIDE_X, y, SIDE_W, 260, bg="#fff", border="#000", bw=2, radius=sx(14))
        p.text(SIDE_X + 24, y + 20, SIDE_W - 48, 220, "示例：人间有味是清欢\nThe quick brown fox 0123", size=28, wrap=True, valign="top")
    pages.append(tab("set_font", "字体", font_b))

    def screen_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("刷新档位", "nav", "均衡", "set_screen.html"),
            ("周期全刷间隔", "nav", "15 次局刷", "set_screen.html"),
            ("深色模式", "switch_off", "", None),
            ("方向旋转", "nav", "竖屏", "set_screen.html"),
            ("局部刷新残影", "nav", "自动清理", "set_screen.html"),
        ])
    pages.append(tab("set_screen", "屏幕", screen_b))

    def cellular_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("移动数据", "switch_on", "", None),
            ("网络模式", "nav", "自动 4G", "set_cellular.html"),
            ("SIM 卡状态", "text", "已识别（内置）"),
            ("运营商", "text", "中国移动"),
            ("APN 设置", "nav", "默认", "set_cellular.html"),
            ("漫游", "switch_off", "", None),
        ])
    pages.append(tab("set_cellular", "蜂窝网络", cellular_b))

    def theme_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("首页卡片样式", "nav", "经典卡片", "home.html"),
            ("斜切三行首页", "nav", "应用", "home_slash.html"),
            ("点阵灰卡首页", "nav", "应用", "home_gray.html"),
            ("阅读主题", "switch_off", "", None),
            ("深色模式", "switch_off", "", None),
        ])
        p.note = "首页卡片样式行可直接点击预览对应的桌面布局页"
    pages.append(tab("set_theme", "主题", theme_b))

    def language_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("简体中文", "text", "● 当前"),
            ("English", "text", ""),
            ("繁體中文", "text", ""),
        ])
    pages.append(tab("set_language", "语言", language_b))

    def haptic_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("触摸震动反馈", "switch_on", "", None),
            ("震动强度", "nav", "中", "set_haptic.html"),
            ("按键震动", "switch_on", "", None),
        ])
    pages.append(tab("set_haptic", "震动反馈", haptic_b))

    def incoming_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("来电铃声", "switch_on", "", None),
            ("来电振动", "switch_on", "", None),
            ("铃声选择", "nav", "经典铃声", "set_incoming.html"),
            ("自动接听", "switch_off", "", None),
        ])
    pages.append(tab("set_incoming", "来电设置", incoming_b))

    def power_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("自动待机", "nav", "5 分钟", "set_power.html"),
            ("待机自动关机", "nav", "30 分钟", "set_power.html"),
            ("CPU 性能模式", "nav", "正常", "set_power.html"),
            ("空闲保网", "nav", "30 秒", "set_power.html"),
            ("充电电流", "nav", "1000 mA", "set_power.html"),
        ])
    pages.append(tab("set_power", "电源", power_b))

    def fl_b(p, y):
        p.text(40, y, 400, 50, "亮度", size=28, bold=True)
        p.progress(40, y + 66, SIDE_W - 24, 18, 0)
        y = group(p, SIDE_X, y + 120, SIDE_W, [
            ("前光开关", "switch_off", "", None),
            ("色温", "nav", "冷光优先", "set_frontlight.html"),
            ("随环境光自动调节", "switch_off", "", None),
        ])
    pages.append(tab("set_frontlight", "前光", fl_b))

    def conv_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("语音服务商", "nav", "百问", "set_conversation.html"),
            ("唤醒词", "nav", "你好小智", "set_conversation.html"),
            ("播放音色", "nav", "清甜女声", "set_conversation.html"),
            ("回复打断", "switch_on", "", None),
        ])
    pages.append(tab("set_conversation", "百问", conv_b))

    def bt_b(p, y):
        y = group(p, SIDE_X, y, SIDE_W, [
            ("蓝牙", "switch_off", "", None),
            ("可被发现", "switch_off", "", None),
        ]) + 26
        p.text(40, y, 400, 40, "已配对设备", size=25)
        y = group(p, SIDE_X, y + 44, SIDE_W, [
            ("蓝牙耳机", "nav", "未连接", "bluetooth_hid_test.html"),
            ("蓝牙翻页器", "nav", "HID 测试 ›", "bluetooth_hid_test.html"),
        ])
    pages.append(tab("set_bluetooth", "蓝牙", bt_b))

    def pager_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("翻页器开关", "switch_on", "", None),
            ("上页键映射", "nav", "音量减", "set_pager.html"),
            ("下页键映射", "nav", "音量加", "set_pager.html"),
            ("自定义翻页区域", "nav", "九宫格", "pager_settings.html"),
        ])
    pages.append(tab("set_pager", "翻页器", pager_b))

    def keys_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("上滑手势", "nav", "调整亮度", "settings_keys_editor.html"),
            ("下滑手势", "nav", "返回", "settings_keys_editor.html"),
            ("左滑手势", "nav", "上一页", "settings_keys_editor.html"),
            ("右滑手势", "nav", "下一页", "settings_keys_editor.html"),
            ("长按 Home 键", "nav", "回到桌面", "settings_keys_editor.html"),
        ])
    pages.append(tab("set_keys", "按键与手势", keys_b))

    def dt_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("自动同步时间", "switch_on", "", None),
            ("时区", "nav", "UTC+8 北京", "set_datetime.html"),
            ("时间格式", "nav", "24 小时制", "set_datetime.html"),
            ("日期格式", "nav", "YYYY-MM-DD", "set_datetime.html"),
        ])
    pages.append(tab("set_datetime", "日期与时间", dt_b))

    def test_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("自动测试", "nav", "", "test_auto.html"),
            ("触摸测试", "nav", "", "test_touch.html"),
            ("电池测试", "nav", "", "test_battery.html"),
            ("老化测试", "nav", "", "test_aging.html"),
            ("显示测试", "nav", "", "test_display.html"),
            ("边距测试", "nav", "", "test_margin.html"),
        ])
    pages.append(tab("set_test", "测试", test_b))

    def log_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("导出系统日志", "nav", "到 SD 卡", "set_log.html"),
            ("日志级别", "nav", "Info", "set_log.html"),
            ("清空历史日志", "nav", "", "set_log.html"),
        ])
    pages.append(tab("set_log", "日志", log_b))

    def about_b(p, y):
        y = group(p, SIDE_X, y, SIDE_W, [
            ("设备型号", "text", "E-Ink4 Plus"),
            ("固件版本", "text", "v470-opt"),
            ("SD 卡容量", "text", "已用 3.2 / 31.4 GB"),
        ]) + 26
        group(p, SIDE_X, y, SIDE_W, [
            ("设备绑定", "nav", "", "set_binding.html"),
            ("存储与文件", "nav", "", "files.html"),
        ])
    pages.append(tab("set_about", "设备信息", about_b, back="settings.html"))

    def bind_b(p, y):
        group(p, SIDE_X, y, SIDE_W, [
            ("绑定状态", "text", "已绑定"),
            ("设备名称", "text", "Metalio"),
            ("重新配网", "nav", "Wi-Fi 设置", "set_wifi.html"),
            ("解除绑定", "nav", "", "set_binding.html"),
        ])
    pages.append(tab("set_binding", "设备绑定", bind_b, back="set_about.html"))

    # ---- 独立二级页 ----
    p = settings_shell("network_standalone", "网络设置", back="home.html")
    p.entry = "NetworkScreen::Create()"
    p.source = "main/ui/apps/settings/network/network_screen.cc:277"
    y = group(p, SIDE_X, p.note_y, SIDE_W, [
        ("Wi-Fi", "switch_on", "", None),
        ("当前网络", "text", "Home_5G"),
        ("IP 地址", "text", "192.168.1.102"),
    ]) + 26
    group(p, SIDE_X, y, SIDE_W, [
        ("手动添加网络", "nav", "", "network_standalone.html"),
        ("忘记当前网络", "nav", "", "network_standalone.html"),
        ("网络测速", "nav", "", "network_standalone.html"),
    ])
    pages.append(p)

    p = Page("pager_settings", "翻页器自定义（PagerScreen）", G_SET, "PagerScreen::Create()",
             "main/ui/apps/settings/pager/pager_screen.cc:771", "approx", "九宫格点击分区或按键映射")
    p.page_header("翻页器设置", back="set_pager.html")
    p.text(28, 136, 624, 40, "点按下方区域选择动作：", size=25)
    for r in range(3):
        for c in range(3):
            x, y = 60 + c * 190, 200 + r * 170
            p.box(x, y, 170, 150, bg="#fff", border="#000", bw=2, radius=10)
            p.text(x, y + 20, 170, 60, f"区域 {r*3+c+1}", size=22, align="center")
            p.text(x, y + 76, 170, 50, "上一页" if c == 0 else "下一页", size=22, align="center")
    pages.append(p)

    p = Page("settings_keys_editor", "手势动作编辑", G_SET, "SettingsKeysCreate()",
             "main/ui/apps/settings/settings_keys.cc:463", "approx", "为选中手势选择触发的动作")
    p.page_header("选择动作", back="set_keys.html")
    for i, a in enumerate(["无操作", "返回上一页", "回到桌面", "上一页", "下一页", "调节前光亮度", "打开百问", "切换主题"]):
        ry = 138 + i * 118
        p.box(SIDE_X, ry, SIDE_W, 108, bg="#fff", border="#000", bw=2, radius=sx(14))
        p.text(SIDE_X + 24, ry, SIDE_W - 48, 108, a, size=27, link="set_keys.html")
    pages.append(p)

    p = Page("bluetooth_hid_test", "蓝牙 HID 测试", G_TEST, "CreateHidTestScreen()",
             "main/ui/apps/settings/bluetooth/bluetooth_screen.cc:645", "approx", "验证蓝牙翻页器按键映射")
    p.page_header("HID 测试", back="set_bluetooth.html")
    p.box(28, 150, 624, 240, bg="#fff", border="#000", bw=3, radius=16)
    p.text(48, 160, 580, 220, "最近按键：KEY_PAGE_DOWN\n映射动作：下一页", size=28, wrap=True)
    p.button(28, 430, 300, 90, "模拟上一页", link="bluetooth_hid_test.html", size=26)
    p.button(352, 430, 300, 90, "模拟下一页", link="bluetooth_hid_test.html", size=26)
    pages.append(p)

    # ---- 6 个测试子页 ----
    def test_page(pid, title, body_fn):
        p = Page(pid, title, G_TEST, title, "main/ui/apps/settings/settings_test/", "approx",
                 "测试页按源码测试类型绘制典型控件，详细文案为示意")
        p.page_header(title, back="set_test.html")
        body_fn(p)
        pages.append(p)

    test_page("test_auto", "自动测试", lambda p: (
        group(p, SIDE_X, 140, SIDE_W, [
            ("SD 卡读写", "text", "通过"), ("Wi-Fi 扫描", "text", "通过"), ("蓝牙扫描", "text", "运行中"),
            ("前光 PWM", "text", "待测"), ("蜂窝信号", "text", "待测")]),
        p.text(0, 760, CW, 50, "总进度 2 / 5", size=25, align="center"),
        p.button(60, 840, 560, 80, "开始自动测试", link="test_auto.html", filled=True, size=26)
    ))

    def touch_b(p):
        for r in range(8):
            p.line(28, 140 + r * 125, 624, 2)
        for c in range(6):
            p.line(28 + c * 125, 140, 2, 1000)
        p.box(270, 600, 140, 140, bg="#000", border="#000")
        p.text(0, 1150, CW, 44, "滑动触摸以涂黑方格（点击返回测试菜单）", size=22, align="center", link="set_test.html")
    test_page("test_touch", "触摸测试", touch_b)

    test_page("test_battery", "电池测试", lambda p: (
        p.text(0, 170, CW, 100, "92%", size=64, align="center"),
        p.progress(60, 300, 560, 40, 92, bw=3, radius=20),
        group(p, 40, 390, 600, [
            ("当前电压", "text", "4.21 V"), ("放电曲线", "text", "校准完成"), ("充电电流", "text", "0 mA"),
        ]),
        p.button(60, 800, 560, 80, "开始放电测试", link="test_battery.html", size=26)
    ))

    test_page("test_aging", "老化测试", lambda p: (
        group(p, SIDE_X, 160, SIDE_W, [
            ("运行状态", "text", "运行中"), ("已运行时长", "text", "02h 14m"), ("重启周期", "text", "300 秒"),
        ]),
        p.button(60, 820, 560, 80, "停止老化测试", link="set_test.html", filled=True, size=26)
    ))

    def disp_b(p):
        for i in range(16):
            shade = int(255 * i / 15)
            # 灰阶色条仅用于显示测试，源码显示测试本来就是测灰阶
            p.box(40 + (i % 8) * 75, 170 + (i // 8) * 110, 70, 100, bg=f"#{shade:02x}{shade:02x}{shade:02x}", border="#000", bw=1)
        p.text(40, 410, 600, 40, "16 级灰阶测试（本页故意使用灰阶色块）", size=22)
        p.button(40, 470, 290, 80, "全黑画面", link="test_display.html", size=25)
        p.button(350, 470, 290, 80, "全白画面", link="test_display.html", size=25)
        p.button(40, 570, 600, 80, "触发全屏刷新", link="test_display.html", filled=True, size=25)
    test_page("test_display", "显示测试", disp_b)

    def margin_b(p):
        p.box(40, 150, 600, 860, border="#000", bw=4)
        p.box(80, 190, 520, 780, border="#000", bw=2)
        p.text(90, 200, 500, 760, "边距参考框\n\n外边距 40px\n内边距 80px\n\n（本页点击返回测试菜单）", size=26, wrap=True, valign="top", link="set_test.html")
    test_page("test_margin", "边距测试", margin_b)

    return pages
