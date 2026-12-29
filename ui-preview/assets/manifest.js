window.PAGE_MANIFEST = [
  {
    "id": "bookshelf_quiet",
    "title": "书架（留白·静读 封面网格 候选）",
    "group": "阅读应用",
    "entry": "CreateBookshelfScreen() / RenderBookshelfPage()（改版提案）",
    "source": "候选设计：去立体隔板/去常驻圆圈偏移 + 统一 r=14 封面 + 文字切换",
    "level": "exact",
    "note": "网格列 x=32/244/456 与新版首页完全一致；点击封面/书名打开正文",
    "status": "candidate",
    "elements": 36,
    "links": [
      "book_home_quiet",
      "book_reader",
      "book_search",
      "bookshelf_quiet",
      "bookshelf_quiet_list",
      "bookshelf_quiet_select"
    ]
  },
  {
    "id": "bookshelf_quiet_select",
    "title": "书架（留白·静读 多选态 候选）",
    "group": "阅读应用",
    "entry": "shelf_multi 多选态（改版提案）",
    "source": "候选设计：勾选圈内嵌右上角不挤压封面，底部原生下划线文字动作栏",
    "level": "exact",
    "note": "封面坐标与普通网格完全一致，进入多选不跳动；点右上管理/全选切换",
    "status": "candidate",
    "elements": 43,
    "links": [
      "book_search",
      "bookshelf_quiet",
      "bookshelf_quiet_list",
      "bookshelf_quiet_select"
    ]
  },
  {
    "id": "bookshelf_quiet_list",
    "title": "书架（留白·静读 列表模式 候选）",
    "group": "阅读应用",
    "entry": "RenderBookshelfListPage()（改版提案）",
    "source": "候选设计：图标/文字/右侧值三列对齐 + 两行信息去斜杠拼接",
    "level": "approx",
    "note": "列表首两行演示文件夹（图标+名称+右侧箭头，点击进子目录）；行高量化时按字高核准",
    "status": "candidate",
    "elements": 40,
    "links": [
      "book_home_quiet",
      "book_reader",
      "book_search",
      "bookshelf_quiet",
      "bookshelf_quiet_select"
    ]
  },
  {
    "id": "book_home_quiet",
    "title": "阅读首页（留白·静读 候选）",
    "group": "阅读应用",
    "entry": "RenderReadingHome()（改版提案 v2）",
    "source": "候选设计：零分割线/零卡框 + 统一圆角 + 动态量程周柱图",
    "level": "exact",
    "note": "全部元素只用黑白与现有 25/30px 字体；坐标可直接映射 LVGL（spec JSON）",
    "status": "candidate",
    "elements": 45,
    "links": [
      "book_reader",
      "bookshelf_quiet",
      "cloud"
    ]
  },
  {
    "id": "book_toc",
    "title": "目录（v17 分组卡片 · 图书信息 + 章节卡）",
    "group": "阅读应用",
    "entry": "reader_tab = 0（点底部「目录」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：图书信息卡（64×88 极简封面 + 书名 30px 粗体 + 作者 25px，高 120）+ 章节卡（行高 64、发丝线分隔）；章节行左 84px 章序号列 + 章节名 25px，当前章加粗 + 行尾黑勾；整页手势翻页，右侧 4px 竖条页码；列表为空/识别中时在同位置卡片居中显示「暂无目录」/「目录识别中…」。",
    "status": "candidate",
    "elements": 42,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "book_toc_empty",
    "title": "目录（识别中 / 暂无目录占位）",
    "group": "阅读应用",
    "entry": "reader_tab = 0 且 TocCount() == 0",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "占位态：与章节卡同高（448）的白色圆角卡片内居中 25px 提示；识别中显示「目录识别中…」，无目录显示「暂无目录」。",
    "status": "candidate",
    "elements": 27,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "reader_font",
    "title": "选择字体（v17 分组卡片 · 即时控件态 + 延迟预览）",
    "group": "阅读应用",
    "entry": "reader_tab = 1，非 font_multi（点底部「字体」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17 统一语言：白底 2px 黑框圆角浮层（r=24）+ 白底 2px 黑框圆角卡片（r=18）；顶栏圆形返回钮 + 居中 30px 粗体标题 + 右侧纯文字「恢复默认」；行高 64、行间 1px 发丝线（左缩进 28、右缩进 24）；字体名 25px（选中粗体），右侧 25px 格式 TTF/OTF/EF，行尾 26px 黑勾；字号步进为卡内最后一行（116×44 描边胶囊 −/+）；右侧 4px 圆头竖条页码。按下字体行/步进即时切换控件态，预览字体族与字号延迟 280–300ms 刷新（原型内联脚本演示）。 普通页：8 行字体 + 字号行同卡（52px）；点普通字体行立刻移动黑勾/加粗，点 EF 行进入 40px 虚线禁用态页。",
    "status": "candidate",
    "elements": 45,
    "links": [
      "#",
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_font_ef"
    ]
  },
  {
    "id": "reader_font_multi",
    "title": "字体多选（v17 分组卡片 · 已选 2）",
    "group": "阅读应用",
    "entry": "reader_tab = 1 且 settings.font_multi（长按进入多选）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17 统一语言：白底 2px 黑框圆角浮层（r=24）+ 白底 2px 黑框圆角卡片（r=18）；顶栏圆形返回钮 + 居中 30px 粗体标题 + 右侧纯文字「恢复默认」；行高 64、行间 1px 发丝线（左缩进 28、右缩进 24）；字体名 25px（选中粗体），右侧 25px 格式 TTF/OTF/EF，行尾 26px 黑勾；字号步进为卡内最后一行（116×44 描边胶囊 −/+）；右侧 4px 圆头竖条页码。按下字体行/步进即时切换控件态，预览字体族与字号延迟 280–300ms 刷新（原型内联脚本演示）。 多选态：行首 28px 勾选圆（选中黑底白勾），名称 25px 粗体；底部替换为 取消 / 全选 / 删除 动作栏（全选即时勾选并更新标题计数）。",
    "status": "candidate",
    "elements": 43,
    "links": [
      "#",
      "book_reader",
      "reader_font",
      "reader_font_multi"
    ]
  },
  {
    "id": "reader_font_ef",
    "title": "选择字体（EF 位图字体 · 虚线禁用态）",
    "group": "阅读应用",
    "entry": "reader_tab = 1 且选中 .ef 字体（BookReaderPrefsFontSize() == 0）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17 统一语言：白底 2px 黑框圆角浮层（r=24）+ 白底 2px 黑框圆角卡片（r=18）；顶栏圆形返回钮 + 居中 30px 粗体标题 + 右侧纯文字「恢复默认」；行高 64、行间 1px 发丝线（左缩进 28、右缩进 24）；字体名 25px（选中粗体），右侧 25px 格式 TTF/OTF/EF，行尾 26px 黑勾；字号步进为卡内最后一行（116×44 描边胶囊 −/+）；右侧 4px 圆头竖条页码。按下字体行/步进即时切换控件态，预览字体族与字号延迟 280–300ms 刷新（原型内联脚本演示）。 EF 位图页：字号步进改为 2px 虚线描边胶囊（不画实心中缝），仍显示 40 px；FZShuSong-Z01S 行选中；点任一 TTF/OTF 行返回可调字号页。",
    "status": "candidate",
    "elements": 43,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "reader_font_empty",
    "title": "选择字体（加载中 / 无可用字体占位）",
    "group": "阅读应用",
    "entry": "reader_tab = 1 且 font_scan_loading / font_scan_failed / 列表为空",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "占位态沿用 v17 卡片骨架：与 8 行字体区同高（512）的白色圆角卡片内居中 25px 提示；加载中显示「字体加载中…」，失败显示存储错误文案，空列表显示「无可用字体」。",
    "status": "candidate",
    "elements": 27,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_font_empty"
    ]
  },
  {
    "id": "book_audiobook",
    "title": "听书（v17 分组卡片 · 开关即时反馈）",
    "group": "阅读应用",
    "entry": "reader_tab = kTabAudiobook，非音色/非自定义定时子页",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：与阅读设置同一套 iOS 分组卡片——「听书」卡（开关 56×34 + 语速步进 0–15）、「音色」卡（导航行，值=当前音色）、「定时」卡（四段分段胶囊 关/30 分钟/1 小时/自定义 + 自定义时长导航行）。开关/分段/步进按下即切换控件态并即时重绘（原型可点按体验）；播报与正文预览按需延迟。",
    "status": "candidate",
    "elements": 40,
    "links": [
      "#",
      "book_audiobook",
      "book_audiobook_timer",
      "book_audiobook_voices",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "book_audiobook_voices",
    "title": "选择音色（v17 分组卡片 · 6 行/页）",
    "group": "阅读应用",
    "entry": "kTabAudiobook 且 audiobook_voice_picker（听书页点「音色切换」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：小节标题「共 18 种」替代旧版标题旁小字（1-bit 更清晰）；单张卡片 6 行/页，行高 64、发丝线分隔；行内左侧 25px 音色名、右侧 88×40 描边「试听」胶囊，选中行加粗 + 行尾黑勾；整页手势翻页，右侧 4px 竖条页码（共 3 页）；点行即时切换选中，试听按钮即时进入「试听中」再恢复。",
    "status": "candidate",
    "elements": 40,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "book_audiobook_voices_empty",
    "title": "选择音色（加载中 / 失败占位）",
    "group": "阅读应用",
    "entry": "kTabAudiobook 且 audiobook_voice_picker，音色目录为空",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "占位态：与 6 行音色卡同高（384）的白色圆角卡片内居中 25px 提示「加载中...」；失败时文案沿用现有 OTA 检测失败提示并配合 toast。",
    "status": "candidate",
    "elements": 28,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "book_audiobook_timer",
    "title": "听书自定义定时（v17 分组卡片）",
    "group": "阅读应用",
    "entry": "kTabAudiobook 且 audiobook_custom_timer_picker（听书页点「自定义时长」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：小节标题「定时时长」+ 单卡两行（小时/分钟）步进；−/+ 按下即时更新数值并写回配置，关闭子页后听书页定时分段选中「自定义」并同步显示时长。",
    "status": "candidate",
    "elements": 39,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "reader_bookmarks",
    "title": "书签（v17 分组卡片 · 摘录两行 + 页码）",
    "group": "阅读应用",
    "entry": "reader_tab = kTabBookmark，非 bookmark_multi",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：单张卡片 4 行/页，行高 120：摘录 25px/34px 两行截断 + 底部 25px 页码；点行跳转正文；顶栏右侧纯文字「多选」进入多选（固件长按同样进入）；整页手势翻页，右侧 4px 竖条页码。",
    "status": "candidate",
    "elements": 35,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_bookmarks_multi",
      "reader_font"
    ]
  },
  {
    "id": "reader_bookmarks_multi",
    "title": "书签多选（v17 分组卡片 · 已选 2 项）",
    "group": "阅读应用",
    "entry": "kTabBookmark 且 bookmark_multi（长按书签或顶栏「多选」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17 多选态：行首 28px 勾选圆替代旧版黑点，摘录右移；标题居中显示「已选 N 项」并随勾选即时更新；底部动作栏 取消 / 全选 / 删除（全选即时勾选全部并更新计数）。",
    "status": "candidate",
    "elements": 36,
    "links": [
      "#",
      "book_reader",
      "reader_bookmarks"
    ]
  },
  {
    "id": "reader_bookmarks_empty",
    "title": "书签（暂无书签占位）",
    "group": "阅读应用",
    "entry": "kTabBookmark 且 BookmarkStore().Entries() 为空",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "占位态：高 192 的白色圆角卡片内居中 25px 提示「暂无书签」；读取错误时替换为错误文案（同位置）。",
    "status": "candidate",
    "elements": 31,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "book_settings",
    "title": "阅读设置（iOS 分组卡片 + 滚动 · v17 1-bit 适配）",
    "group": "阅读应用",
    "entry": "reader_tab = kTabSettings 且 reader_settings_page = kSettingsHome",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v17：1-bit 适配的 iOS 分组卡片首页——白底 2px 黑描边圆角卡（r=18）+ 30px 粗体小节标题；9 条设置分 3 组（阅读版式 4 / 显示效果 2 / 界面与交互 3），行高 64，行尾 25px 当前值 + 黑色 chevron；视口内滚动（内容 766 > 视口 620），右侧 4px 圆头滚动条（thumb 502）；保留「恢复默认」。",
    "status": "candidate",
    "elements": 46,
    "links": [
      "book_audiobook",
      "book_reader",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_antialias",
      "reader_set_background",
      "reader_set_footer",
      "reader_set_rotation",
      "reader_set_spacing",
      "reader_set_tap_zones",
      "reader_set_turning",
      "reader_set_underline",
      "reader_set_writing"
    ]
  },
  {
    "id": "reader_set_rotation",
    "title": "阅读设置 · 阅读方向（二级 · v12c 极简线条列表）",
    "group": "阅读应用",
    "entry": "kSettingsRotation（首页点击「阅读方向」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v12c：放弃卡片（竖卡过长、2×2 卡内空洞），改为与首页同语言的 4 行极简线条列表：行宽 616（x=32..648）、行高 112、步进 128，整体垂直居中于内容区（y0=522，末行底 1018，上下留白 74）；每行左侧 140×92 纯线条方向示意图（竖屏/左横/右横/自动），标签 30px（选中粗体，行右缘 8px 实心圆点），未选常规无框无圆；整行可点。无恢复默认按钮。",
    "status": "candidate",
    "elements": 26,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_rotation"
    ]
  },
  {
    "id": "reader_set_footer",
    "title": "阅读设置 · 底栏信息（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsFooter（首页点击「底栏信息」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：参考 iOS 设置分组卡片——浅灰页面 + 白色圆角卡片（r=18）+ 灰色小节标题 + 发丝分隔线；开关行 56×34 胶囊；单选行尾黑勾加粗；导航行尾灰 chevron；sheet 按内容底对齐自适应高度。",
    "status": "candidate",
    "elements": 40,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_footer",
      "reader_set_footer_custom"
    ]
  },
  {
    "id": "reader_set_footer_custom",
    "title": "阅读设置 · 自定义布局（底栏信息下级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsFooterCustom（底栏信息里选「自定义布局」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片语言——白底圆角预览卡 + 左「选择信息」/右「选择位置」两张窄卡（行尾黑勾），底部全宽黑底圆角「应用设置」主按钮；返回键回「底栏信息」。",
    "status": "candidate",
    "elements": 51,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_footer",
      "reader_set_footer_custom"
    ]
  },
  {
    "id": "reader_set_tap_zones",
    "title": "阅读设置 · 触摸分区（二级 3×3 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsTapZones 主态（首页点击「触摸分区」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片语言——一张白色圆角卡片内 3×3 网格（行高 176，列宽 208），发丝线分格，动作名 25px 居中；源码默认 kDefaultCells 按列循环：左列全「上一页」、中列全「菜单」、右列全「下一页」。保留「恢复默认」。",
    "status": "candidate",
    "elements": 39,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_tap_pick",
      "reader_set_tap_zones"
    ]
  },
  {
    "id": "reader_set_tap_pick",
    "title": "阅读设置 · 触摸分区 · 选择动作（子页 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsTapZones 且 TapZonePickOpen()（点击某一分区格后）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：单张白色圆角卡片内 10 个动作（行高 64，发丝线分隔），选中行尾黑勾 + 粗体；点击任一动作返回分区主态。",
    "status": "candidate",
    "elements": 42,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_tap_zones"
    ]
  },
  {
    "id": "reader_set_background",
    "title": "阅读设置 · 阅读背景（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsBackground（首页点击「阅读背景」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——「阅读背景」四行卡：关闭（黑勾）/方格/点阵 + 「自定义」导航行（灰 chevron → 阅读壁纸屏）。",
    "status": "candidate",
    "elements": 37,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_background",
      "wallpaper_reading"
    ]
  },
  {
    "id": "reader_set_writing",
    "title": "阅读设置 · 文字排版（横排 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsWriting 且 BookReaderPrefsWritingMode() == 0",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——「对齐方式」「文字排版」各一张双行单选卡（行尾黑勾 + 粗体），页内插图开关独立成组（单行卡片）。",
    "status": "candidate",
    "elements": 37,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_writing",
      "reader_set_writing_vertical"
    ]
  },
  {
    "id": "reader_set_writing_vertical",
    "title": "阅读设置 · 文字排版（竖排多行 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsWriting 且 BookReaderPrefsWritingMode() == 1",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——竖排时多一组「文字方向」，共 3 张单选卡 + 页内插图开关卡；点「横排」回横排变体页。",
    "status": "candidate",
    "elements": 39,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_writing",
      "reader_set_writing_vertical"
    ]
  },
  {
    "id": "reader_set_antialias",
    "title": "阅读设置 · 抗锯齿（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsAntialias（首页点击「抗锯齿」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——抗锯齿开关单行卡 + 「强度」三行单选卡（弱/中/强，行尾黑勾）。",
    "status": "candidate",
    "elements": 36,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_antialias"
    ]
  },
  {
    "id": "reader_set_spacing",
    "title": "阅读设置 · 行距设置（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsSpacing（首页点击「行距设置」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——「间距」卡 3 行步进（灰数值 + 分段 −/+ 胶囊）；「边距与缩进」卡：边距分段控件（上/下/左/右）+ 数值步进 + 首行缩进分段控件（无/1字/2字/3字）。",
    "status": "candidate",
    "elements": 46,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font"
    ]
  },
  {
    "id": "reader_set_underline",
    "title": "阅读设置 · 下划线（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsUnderline（首页点击「下划线」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——「下划线」三行单选卡（无/实线/虚线，行尾黑勾）+ 上下位置步进单行卡。",
    "status": "candidate",
    "elements": 38,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_underline"
    ]
  },
  {
    "id": "reader_set_turning",
    "title": "阅读设置 · 翻页设置（二级 · v16 iOS 分组卡片）",
    "group": "阅读应用",
    "entry": "kSettingsTurning（首页点击「翻页设置」进入）",
    "source": "main/ui/apps/book/settings/book_settings_sheet.cc",
    "level": "exact",
    "note": "v16：iOS 分组卡片——「翻页设置」单选卡（直接刷新/推白翻页）+ 晃动翻页开关 + 灵敏度步进 + 定时翻页开关 + 间隔步进（s）。",
    "status": "candidate",
    "elements": 42,
    "links": [
      "book_audiobook",
      "book_settings",
      "book_toc",
      "reader_bookmarks",
      "reader_font",
      "reader_set_turning"
    ]
  },
  {
    "id": "home",
    "title": "桌面首页（默认卡片）",
    "group": "首页与系统",
    "entry": "HomeScreen::Create()",
    "source": "main/ui/home/home_screen.cc:680",
    "level": "approx",
    "note": "应用图标以几何占位，格子尺寸/边框/圆角/间距按 home_screen_priv.h 换算",
    "status": "current",
    "elements": 32,
    "links": [
      "assistant",
      "book_home",
      "checklist",
      "cloud",
      "home_p2",
      "settings",
      "wallpaper"
    ]
  },
  {
    "id": "home_p2",
    "title": "桌面首页（第 2 页）",
    "group": "首页与系统",
    "entry": "HomeScreen::Create()",
    "source": "main/ui/home/home_screen.cc:680",
    "level": "approx",
    "note": "应用图标以几何占位，格子尺寸/边框/圆角/间距按 home_screen_priv.h 换算",
    "status": "current",
    "elements": 23,
    "links": [
      "files",
      "home",
      "store",
      "workbuddy"
    ]
  },
  {
    "id": "home_gray",
    "title": "桌面首页（点阵灰卡）",
    "group": "首页与系统",
    "entry": "HomeScreen::Create(card_style=1)",
    "source": "main/ui/home/home_screen.cc:680",
    "level": "approx",
    "note": "应用图标以几何占位，格子尺寸/边框/圆角/间距按 home_screen_priv.h 换算",
    "status": "current",
    "elements": 32,
    "links": [
      "assistant",
      "book_home",
      "checklist",
      "cloud",
      "home_p2",
      "settings",
      "wallpaper"
    ]
  },
  {
    "id": "home_slash",
    "title": "桌面首页（斜切三行）",
    "group": "首页与系统",
    "entry": "HomeScreen::Create(card_style=kHomeStyleSlash)",
    "source": "main/ui/home/home_apps_slash.cc",
    "level": "approx",
    "note": "斜切外形按平行四边形近似",
    "status": "current",
    "elements": 18,
    "links": []
  },
  {
    "id": "sys_reading_home",
    "title": "阅读主题系统首页",
    "group": "首页与系统",
    "entry": "HomeScreen::Create() → HomeReadingBuild()",
    "source": "main/ui/home/reading/home_reading.cc:597",
    "level": "approx",
    "note": "按 reading 布局常量绘制；山水/竹叶插画为几何示意",
    "status": "current",
    "elements": 28,
    "links": [
      "book_home",
      "book_reader",
      "bookshelf_reading",
      "reading_apps",
      "settings"
    ]
  },
  {
    "id": "reading_apps",
    "title": "阅读主题应用页",
    "group": "首页与系统",
    "entry": "HomeScreen::CreateApps() → HomeReadingBuildApps()",
    "source": "main/ui/home/reading/reading_apps.cc",
    "level": "approx",
    "note": "3×2 网格 + 底部四图标导航",
    "status": "current",
    "elements": 38,
    "links": [
      "assistant",
      "bookshelf_reading",
      "checklist",
      "cloud",
      "files",
      "settings",
      "store",
      "sys_reading_home",
      "wallpaper_reading"
    ]
  },
  {
    "id": "standby",
    "title": "待机 / 屏保画面",
    "group": "首页与系统",
    "entry": "StandbyScreen / StandbyPresentation",
    "source": "main/ui/apps/standby/standby_screen.cc:130",
    "level": "approx",
    "note": "全屏壁纸 + 时钟（不含普通 UI 内缩）",
    "status": "current",
    "elements": 5,
    "links": [
      "home"
    ]
  },
  {
    "id": "onboarding",
    "title": "首次开机引导",
    "group": "首页与系统",
    "entry": "OnboardingScreen::Create()",
    "source": "main/ui/apps/settings/settings_onboarding.cc:367",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 12,
    "links": [
      "home",
      "network_standalone"
    ]
  },
  {
    "id": "book_home",
    "title": "阅读应用首页（当前原版）",
    "group": "阅读应用",
    "entry": "BookScreen::Create() → RenderReadingHome()",
    "source": "main/ui/apps/book/shelf/book_home.cc:59",
    "level": "exact",
    "note": "严格按 book_home.cc 常量与 flex 尺寸计算（line_height=36）；封面含原版左直角右圆角遮罩",
    "status": "current",
    "elements": 45,
    "links": [
      "book_home",
      "book_reader",
      "bookshelf",
      "cloud"
    ]
  },
  {
    "id": "book_home_folio",
    "title": "阅读首页（Folio 装帧候选）",
    "group": "阅读应用",
    "entry": "RenderReadingHome()（改版提案）",
    "source": "候选设计：Folio 纸上装帧 1:1 规格",
    "level": "exact",
    "note": "直角 2px 框、刻度尺进度、七天分钟账本；未写入固件",
    "status": "candidate",
    "elements": 60,
    "links": [
      "book_home_folio",
      "book_reader",
      "bookshelf",
      "cloud"
    ]
  },
  {
    "id": "bookshelf",
    "title": "书架（封面网格）",
    "group": "阅读应用",
    "entry": "CreateBookshelfScreen()",
    "source": "main/ui/apps/book/shelf/book_bookshelf.cc:245",
    "level": "exact",
    "note": "封面比例按 7:5 适配格子；书名为示意",
    "status": "current",
    "elements": 34,
    "links": [
      "book_home",
      "book_reader",
      "book_search",
      "bookshelf",
      "bookshelf_list"
    ]
  },
  {
    "id": "bookshelf_list",
    "title": "书架（列表模式）",
    "group": "阅读应用",
    "entry": "CreateBookshelfScreen()",
    "source": "main/ui/apps/book/shelf/book_bookshelf.cc:245",
    "level": "approx",
    "note": "封面比例按 7:5 适配格子；书名为示意",
    "status": "current",
    "elements": 49,
    "links": [
      "book_home",
      "book_reader",
      "book_search",
      "bookshelf",
      "bookshelf_list"
    ]
  },
  {
    "id": "bookshelf_reading",
    "title": "书架（阅读主题）",
    "group": "阅读应用",
    "entry": "CreateBookshelfScreen()（阅读主题）",
    "source": "main/ui/apps/book/shelf/book_bookshelf.cc:245",
    "level": "exact",
    "note": "封面比例按 7:5 适配格子；书名为示意",
    "status": "current",
    "elements": 37,
    "links": [
      "book_reader",
      "home",
      "reading_apps",
      "settings",
      "sys_reading_home"
    ]
  },
  {
    "id": "book_search",
    "title": "书架搜索态",
    "group": "阅读应用",
    "entry": "CreateBookshelfScreen()",
    "source": "main/ui/apps/book/shelf/book_bookshelf.cc:245",
    "level": "exact",
    "note": "封面比例按 7:5 适配格子；书名为示意",
    "status": "current",
    "elements": 34,
    "links": [
      "book_home",
      "book_reader",
      "book_search",
      "bookshelf",
      "bookshelf_list"
    ]
  },
  {
    "id": "book_reader",
    "title": "阅读正文（沉浸）",
    "group": "阅读应用",
    "entry": "BookScreen 正文屏 kScreenRead",
    "source": "main/ui/apps/book/reader/book_reader_body.cc:302",
    "level": "approx",
    "note": "正文字号取 BOARD_READER_FONT_SIZE=40 的近似显示，边距 24/24/24/16",
    "status": "current",
    "elements": 12,
    "links": [
      "book_reader_chrome"
    ]
  },
  {
    "id": "book_reader_chrome",
    "title": "阅读正文 + 工具浮层",
    "group": "阅读应用",
    "entry": "read_chrome != kReading",
    "source": "main/ui/apps/book/reader/book_reader_overlay.h",
    "level": "approx",
    "note": "顶部/底部阅读 chrome 示意",
    "status": "current",
    "elements": 20,
    "links": [
      "book_home",
      "book_settings",
      "book_toc",
      "reader_font"
    ]
  },
  {
    "id": "book_font_import",
    "title": "字体导入列表（TTF）",
    "group": "阅读应用",
    "entry": "ttf_mode = kList (TtfPanel)",
    "source": "main/ui/apps/book/settings/book_ttf_panel.cc",
    "level": "approx",
    "note": "旧示意页保留：TTF 转换真实入口在文件管理器 .ttf（不在阅读字体 tab 内），本页未纳入本轮阅读浮层改版",
    "status": "current",
    "elements": 28,
    "links": [
      "book_settings",
      "reader_font"
    ]
  },
  {
    "id": "wallpaper",
    "title": "壁纸列表（普通主题 3×3）",
    "group": "壁纸",
    "entry": "WallpaperScreen::Create()",
    "source": "main/ui/apps/wallpaper/wallpaper_screen_priv.h",
    "level": "exact",
    "note": "3×3 九宫格；页码显示独立计数状态（已修复的省略号逻辑）",
    "status": "current",
    "elements": 17,
    "links": [
      "wallpaper_preview"
    ]
  },
  {
    "id": "wallpaper_reading",
    "title": "壁纸列表（阅读主题）",
    "group": "壁纸",
    "entry": "WallpaperScreen::Create()ForReading()",
    "source": "main/ui/apps/wallpaper/wallpaper_screen_priv.h",
    "level": "approx",
    "note": "3×3 九宫格；页码显示独立计数状态（已修复的省略号逻辑）",
    "status": "current",
    "elements": 30,
    "links": [
      "bookshelf_reading",
      "home",
      "reading_apps",
      "settings",
      "wallpaper_preview"
    ]
  },
  {
    "id": "wallpaper_preview",
    "title": "壁纸预览 / 详情",
    "group": "壁纸",
    "entry": "wallpaper_preview.cc",
    "source": "main/ui/apps/wallpaper/wallpaper_preview.cc",
    "level": "approx",
    "note": "全屏预览当前壁纸 + 底部操作栏",
    "status": "current",
    "elements": 12,
    "links": [
      "wallpaper"
    ]
  },
  {
    "id": "files",
    "title": "文件管理（目录浏览）",
    "group": "文件与传输",
    "entry": "FilesScreen::Create()",
    "source": "main/ui/apps/files/files_screen.cc:1358",
    "level": "approx",
    "note": "多选态底部操作栏为示意文案，行高与头部分布参考源码",
    "status": "current",
    "elements": 41,
    "links": [
      "files_menu",
      "files_select",
      "home"
    ]
  },
  {
    "id": "files_select",
    "title": "文件管理（多选模式）",
    "group": "文件与传输",
    "entry": "FilesScreen::Create()",
    "source": "main/ui/apps/files/files_screen.cc:1358",
    "level": "approx",
    "note": "多选态底部操作栏为示意文案，行高与头部分布参考源码",
    "status": "current",
    "elements": 52,
    "links": [
      "files",
      "home"
    ]
  },
  {
    "id": "files_menu",
    "title": "文件管理（目录菜单）",
    "group": "文件与传输",
    "entry": "FilesScreen::Create()",
    "source": "main/ui/apps/files/files_screen.cc:1358",
    "level": "approx",
    "note": "多选态底部操作栏为示意文案，行高与头部分布参考源码",
    "status": "current",
    "elements": 47,
    "links": [
      "files",
      "files_menu",
      "files_select",
      "home"
    ]
  },
  {
    "id": "cloud",
    "title": "传输（文件同步主页）",
    "group": "文件与传输",
    "entry": "CloudScreen::Create()",
    "source": "main/ui/apps/cloud/cloud_screen.cc",
    "level": "approx",
    "note": "热点上传主页：热点开关 + 地址/二维码 + 进度同步",
    "status": "current",
    "elements": 99,
    "links": [
      "book_home",
      "cloud_upload",
      "home"
    ]
  },
  {
    "id": "cloud_upload",
    "title": "传输（文件传输队列）",
    "group": "文件与传输",
    "entry": "CloudScreen 传输中",
    "source": "main/ui/apps/cloud/cloud_screen.cc",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 19,
    "links": [
      "cloud"
    ]
  },
  {
    "id": "assistant",
    "title": "百问（对话首页）",
    "group": "百问 / 待办 / 商店",
    "entry": "AssistantScreen::Create()",
    "source": "main/ui/apps/assistant/assistant_screen.cc:521",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 14,
    "links": [
      "assistant_listening",
      "home"
    ]
  },
  {
    "id": "assistant_listening",
    "title": "百问（聆听中）",
    "group": "百问 / 待办 / 商店",
    "entry": "Assistant 聆听态",
    "source": "main/ui/apps/assistant/assistant_screen.cc",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 35,
    "links": [
      "assistant"
    ]
  },
  {
    "id": "checklist",
    "title": "待办清单",
    "group": "百问 / 待办 / 商店",
    "entry": "ChecklistScreen::Create()",
    "source": "main/ui/apps/checklist/checklist_screen.cc:1239",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 26,
    "links": [
      "checklist",
      "home"
    ]
  },
  {
    "id": "workbuddy",
    "title": "WorkBuddy 应用",
    "group": "百问 / 待办 / 商店",
    "entry": "WorkBuddyScreen",
    "source": "main/ui/apps/workbuddy/workbuddy_screen.cc:1383",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 18,
    "links": [
      "home"
    ]
  },
  {
    "id": "store",
    "title": "应用商店",
    "group": "百问 / 待办 / 商店",
    "entry": "AppStoreScreen::Create()",
    "source": "main/ui/apps/app_store/app_store_screen.cc",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 34,
    "links": [
      "app_runtime",
      "home",
      "store"
    ]
  },
  {
    "id": "app_runtime",
    "title": "第三方应用运行页",
    "group": "百问 / 待办 / 商店",
    "entry": "AppRuntime（AppStoreRuntime）",
    "source": "main/ui/apps/app_store/app_store_runtime.cc:486",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 12,
    "links": [
      "app_runtime",
      "store"
    ]
  },
  {
    "id": "phone",
    "title": "电话",
    "group": "百问 / 待办 / 商店",
    "entry": "PhoneScreen::Create()",
    "source": "main/ui/apps/telephony/phone_screen.cc:1036",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 29,
    "links": [
      "home",
      "phone"
    ]
  },
  {
    "id": "sms",
    "title": "短信",
    "group": "百问 / 待办 / 商店",
    "entry": "PhoneScreen::CreateSms()",
    "source": "main/ui/apps/telephony/phone_screen.cc",
    "level": "approx",
    "note": "",
    "status": "current",
    "elements": 18,
    "links": [
      "home"
    ]
  },
  {
    "id": "settings",
    "title": "设置（首页上半）",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "设置首页整组按真实分组绘制（offset=0 模拟 lv_obj_scroll_to_y）",
    "status": "current",
    "elements": 100,
    "links": [
      "onboarding",
      "set_about",
      "set_bluetooth",
      "set_cellular",
      "set_conversation",
      "set_datetime",
      "set_font",
      "set_frontlight",
      "set_incoming",
      "set_keys",
      "set_language",
      "set_log",
      "set_pager",
      "set_power",
      "set_screen",
      "set_test",
      "set_theme",
      "set_wifi",
      "settings_2"
    ]
  },
  {
    "id": "settings_2",
    "title": "设置（首页下半）",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "设置首页整组按真实分组绘制（offset=560 模拟 lv_obj_scroll_to_y）",
    "status": "current",
    "elements": 99,
    "links": [
      "onboarding",
      "set_about",
      "set_bluetooth",
      "set_cellular",
      "set_conversation",
      "set_datetime",
      "set_font",
      "set_frontlight",
      "set_incoming",
      "set_keys",
      "set_language",
      "set_log",
      "set_pager",
      "set_power",
      "set_screen",
      "set_test",
      "set_theme",
      "set_wifi",
      "settings"
    ]
  },
  {
    "id": "set_wifi",
    "title": "Wi-Fi",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 40,
    "links": [
      "network_standalone",
      "set_wifi",
      "settings"
    ]
  },
  {
    "id": "set_font",
    "title": "字体",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 25,
    "links": [
      "set_font",
      "settings"
    ]
  },
  {
    "id": "set_screen",
    "title": "屏幕",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 33,
    "links": [
      "set_screen",
      "settings"
    ]
  },
  {
    "id": "set_cellular",
    "title": "蜂窝网络",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 35,
    "links": [
      "set_cellular",
      "settings"
    ]
  },
  {
    "id": "set_theme",
    "title": "主题",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "首页卡片样式行可直接点击预览对应的桌面布局页",
    "status": "current",
    "elements": 32,
    "links": [
      "home",
      "home_gray",
      "home_slash",
      "settings"
    ]
  },
  {
    "id": "set_language",
    "title": "语言",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 19,
    "links": [
      "settings"
    ]
  },
  {
    "id": "set_haptic",
    "title": "震动反馈",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 22,
    "links": [
      "set_haptic",
      "settings"
    ]
  },
  {
    "id": "set_incoming",
    "title": "来电设置",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 26,
    "links": [
      "set_incoming",
      "settings"
    ]
  },
  {
    "id": "set_power",
    "title": "电源",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 34,
    "links": [
      "set_power",
      "settings"
    ]
  },
  {
    "id": "set_frontlight",
    "title": "前光",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 24,
    "links": [
      "set_frontlight",
      "settings"
    ]
  },
  {
    "id": "set_conversation",
    "title": "百问",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 28,
    "links": [
      "set_conversation",
      "settings"
    ]
  },
  {
    "id": "set_bluetooth",
    "title": "蓝牙",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 28,
    "links": [
      "bluetooth_hid_test",
      "settings"
    ]
  },
  {
    "id": "set_pager",
    "title": "翻页器",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 28,
    "links": [
      "pager_settings",
      "set_pager",
      "settings"
    ]
  },
  {
    "id": "set_keys",
    "title": "按键与手势",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 34,
    "links": [
      "settings",
      "settings_keys_editor"
    ]
  },
  {
    "id": "set_datetime",
    "title": "日期与时间",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 28,
    "links": [
      "set_datetime",
      "settings"
    ]
  },
  {
    "id": "set_test",
    "title": "测试",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 33,
    "links": [
      "settings",
      "test_aging",
      "test_auto",
      "test_battery",
      "test_display",
      "test_margin",
      "test_touch"
    ]
  },
  {
    "id": "set_log",
    "title": "日志",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 23,
    "links": [
      "set_log",
      "settings"
    ]
  },
  {
    "id": "set_about",
    "title": "设备信息",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 29,
    "links": [
      "files",
      "set_binding",
      "settings"
    ]
  },
  {
    "id": "set_binding",
    "title": "设备绑定",
    "group": "设置",
    "entry": "SettingsScreen",
    "source": "main/ui/apps/settings/settings_screen.cc",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 26,
    "links": [
      "set_about",
      "set_binding",
      "set_wifi"
    ]
  },
  {
    "id": "network_standalone",
    "title": "网络设置",
    "group": "设置",
    "entry": "NetworkScreen::Create()",
    "source": "main/ui/apps/settings/network/network_screen.cc:277",
    "level": "approx",
    "note": "行高/边距/组圆角按 settings_common.cc 换算；行项文案与值按常见状态示意",
    "status": "current",
    "elements": 33,
    "links": [
      "home",
      "network_standalone"
    ]
  },
  {
    "id": "pager_settings",
    "title": "翻页器自定义（PagerScreen）",
    "group": "设置",
    "entry": "PagerScreen::Create()",
    "source": "main/ui/apps/settings/pager/pager_screen.cc:771",
    "level": "approx",
    "note": "九宫格点击分区或按键映射",
    "status": "current",
    "elements": 37,
    "links": [
      "set_pager"
    ]
  },
  {
    "id": "settings_keys_editor",
    "title": "手势动作编辑",
    "group": "设置",
    "entry": "SettingsKeysCreate()",
    "source": "main/ui/apps/settings/settings_keys.cc:463",
    "level": "approx",
    "note": "为选中手势选择触发的动作",
    "status": "current",
    "elements": 25,
    "links": [
      "set_keys"
    ]
  },
  {
    "id": "bluetooth_hid_test",
    "title": "蓝牙 HID 测试",
    "group": "设置与测试",
    "entry": "CreateHidTestScreen()",
    "source": "main/ui/apps/settings/bluetooth/bluetooth_screen.cc:645",
    "level": "approx",
    "note": "验证蓝牙翻页器按键映射",
    "status": "current",
    "elements": 13,
    "links": [
      "bluetooth_hid_test",
      "set_bluetooth"
    ]
  },
  {
    "id": "test_auto",
    "title": "自动测试",
    "group": "设置与测试",
    "entry": "自动测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 31,
    "links": [
      "set_test",
      "test_auto"
    ]
  },
  {
    "id": "test_touch",
    "title": "触摸测试",
    "group": "设置与测试",
    "entry": "触摸测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 25,
    "links": [
      "set_test"
    ]
  },
  {
    "id": "test_battery",
    "title": "电池测试",
    "group": "设置与测试",
    "entry": "电池测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 24,
    "links": [
      "set_test",
      "test_battery"
    ]
  },
  {
    "id": "test_aging",
    "title": "老化测试",
    "group": "设置与测试",
    "entry": "老化测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 22,
    "links": [
      "set_test"
    ]
  },
  {
    "id": "test_display",
    "title": "显示测试",
    "group": "设置与测试",
    "entry": "显示测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 29,
    "links": [
      "set_test",
      "test_display"
    ]
  },
  {
    "id": "test_margin",
    "title": "边距测试",
    "group": "设置与测试",
    "entry": "边距测试",
    "source": "main/ui/apps/settings/settings_test/",
    "level": "approx",
    "note": "测试页按源码测试类型绘制典型控件，详细文案为示意",
    "status": "current",
    "elements": 12,
    "links": [
      "set_test"
    ]
  }
];
