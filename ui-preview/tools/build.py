#!/usr/bin/env python3
"""生成 Metalio E-Ink4-Plus 全界面静态原型站点。"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from ui_kit import Page  # noqa: E402
from pages_core import build_core_pages  # noqa: E402
from pages_settings import build_settings_pages  # noqa: E402
from page_book_quiet import build_quiet_page  # noqa: E402
from page_bookshelf_quiet import build_quiet_bookshelf_pages  # noqa: E402
from page_reader_settings_quiet import build_reader_settings_quiet_pages  # noqa: E402


INDEX_HTML = """<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>Metalio E-Ink4-Plus 全界面 UI 原型（源码 1:1 坐标）</title>
<link rel="stylesheet" href="assets/site.css">
</head>
<body>
<header class="topbar">
  <h1>Metalio E-Ink4-Plus · 固件 UI 原型库</h1>
  <span class="meta" id="countMeta"></span>
  <input id="filterInput" placeholder="搜索界面…" style="font-size:12px;padding:5px 8px;border:1px solid #bbb;border-radius:4px;width:160px">
  <div class="spacer"></div>
  <label style="font-size:12px">缩放
    <select id="scaleSelect">
      <option value="fit" selected>适应窗口高度</option>
      <option value="1">100% (684×1216)</option>
      <option value="0.8">80%</option>
      <option value="0.7">70%</option>
      <option value="0.6">60%</option>
      <option value="0.5">50%</option>
    </select>
  </label>
  <a class="btn" href="#" id="gridToggle">50px 网格</a>
  <a class="btn" id="openRaw" href="pages/home.html" target="_blank">新窗口打开当前页</a>
  <a class="btn" href="spec/manifest.json" target="_blank">导出清单 JSON</a>
</header>
<div class="layout">
  <aside class="nav">
    <div style="font-size:12px;color:#666;padding:2px 6px 8px;line-height:1.5">
      点击左侧切换界面；<b>点击屏幕里的按钮/封面/行</b>可直接跳转，模拟真机操作。<br>
      「精」= 按源码坐标参数精还原；「略」= 公共组件近似。
    </div>
    <div id="nav"></div>
  </aside>
  <main class="stage">
    <div class="preview-wrap" id="previewWrap">
      <div class="stage-frame"><iframe id="previewFrame" src="pages/home.html"></iframe></div>
    </div>
    <aside class="info" id="info"></aside>
  </main>
</div>
<script src="assets/manifest.js"></script>
<script src="assets/site.js"></script>
<script>
document.getElementById('countMeta').textContent = '共 ' + (window.PAGE_MANIFEST || []).length + ' 个界面';
</script>
</body>
</html>
"""


def main():
    core = build_core_pages()
    quiet = build_quiet_page()
    # 将新候选放到阅读应用分组最前，方便打开即见
    core[0:0] = build_quiet_bookshelf_pages() + [quiet] + build_reader_settings_quiet_pages()
    st = build_settings_pages()
    all_pages = core + st
    # 去重校验
    ids = [p.id for p in all_pages]
    dups = {i for i in ids if ids.count(i) > 1}
    if dups:
        raise RuntimeError(f"duplicate page ids: {dups}")
    id_set = set(ids)

    out_pages = os.path.join(ROOT, "pages")
    out_spec = os.path.join(ROOT, "spec")
    metas = []
    for p in all_pages:
        m = p.save(out_pages, out_spec)
        metas.append(m)

    # 链接完整性检查（含站点内相对 pages/*.html 链接）
    broken = []
    for p in all_pages:
        for e in p.spec:
            lk = e.get("link") or ""
            if not lk:
                continue
            if lk.startswith("http") or lk.startswith("#"):
                continue
            target = os.path.basename(lk)
            if target.endswith(".html") and target[:-5] not in id_set:
                broken.append((p.id, lk))
    if broken:
        raise RuntimeError(f"broken links: {broken}")

    # manifest.js 供 file:// 直接双击使用
    with open(os.path.join(ROOT, "assets", "manifest.js"), "w", encoding="utf-8") as f:
        f.write("window.PAGE_MANIFEST = " + json.dumps(metas, ensure_ascii=False, indent=2) + ";\n")
    with open(os.path.join(out_spec, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(metas, f, ensure_ascii=False, indent=2)
    with open(os.path.join(ROOT, "index.html"), "w", encoding="utf-8") as f:
        f.write(INDEX_HTML)

    # 更新 openRaw 链接逻辑：简单内联脚本监听
    raw_js = os.path.join(ROOT, "assets", "site.js")
    with open(raw_js, "r", encoding="utf-8") as f:
        js = f.read()
    if "openRaw" not in js:
        js += "\nsetInterval(()=>{const a=document.getElementById('openRaw'); if(a) a.href='pages/'+currentId+'.html';},500);\n"
        with open(raw_js, "w", encoding="utf-8") as f:
            f.write(js)

    groups = {}
    for m in metas:
        groups[m["group"]] = groups.get(m["group"], 0) + 1
    print(f"generated {len(metas)} pages into {ROOT}")
    for g, c in groups.items():
        print(f"  {g}: {c}")


if __name__ == "__main__":
    main()
