const PAGES = window.PAGE_MANIFEST || [];
const byId = Object.fromEntries(PAGES.map(p => [p.id, p]));
let currentId = PAGES.length ? PAGES[0].id : '';
const frame = document.getElementById('previewFrame');
const stage = document.getElementById('previewWrap');
const scaleSelect = document.getElementById('scaleSelect');
let gridOn = false;

function currentScale() {
  const v = scaleSelect.value;
  if (v === 'fit') {
    return Math.min(1, (stage.clientHeight - 36) / 1216);
  }
  return parseFloat(v) || 1;
}

function applyScale() {
  const s = currentScale();
  const f = document.querySelector('.stage-frame');
  f.style.transform = `scale(${s})`;
  f.style.marginBottom = `${-(1216 * (1 - s))}px`;
  f.style.marginRight = `${-(684 * (1 - s))}px`;
}
scaleSelect.addEventListener('change', applyScale);
window.addEventListener('resize', applyScale);

function applyGrid() {
  try {
    const doc = frame.contentDocument;
    if (!doc) return;
    const vp = doc.querySelector('.viewport');
    if (!vp) return;
    let ov = doc.getElementById('coordGrid');
    if (!gridOn) {
      if (ov) ov.remove();
      return;
    }
    if (!ov) {
      ov = doc.createElement('div');
      ov.id = 'coordGrid';
      ov.style.cssText = 'position:absolute;left:0;top:0;width:684px;height:1216px;pointer-events:none;z-index:9999;';
      vp.appendChild(ov);
    }
    let html = '<svg width="684" height="1216" style="display:block">';
    for (let x = 0; x <= 684; x += 50) {
      const major = x % 100 === 0;
      html += `<line x1="${x}" y1="0" x2="${x}" y2="1216" stroke="#d93025" stroke-opacity="${major ? 0.45 : 0.2}" stroke-width="1"/>`;
      if (major) html += `<text x="${x + 2}" y="14" font-size="10" fill="#d93025">${x}</text>`;
    }
    for (let y = 0; y <= 1216; y += 50) {
      const major = y % 100 === 0;
      html += `<line x1="0" y1="${y}" x2="684" y2="${y}" stroke="#1a73e8" stroke-opacity="${major ? 0.45 : 0.2}" stroke-width="1"/>`;
      if (major) html += `<text x="2" y="${y - 2}" font-size="10" fill="#1a73e8">${y}</text>`;
    }
    ov.innerHTML = html + '</svg>';
  } catch (e) { /* file:// 跨域限制时忽略 */ }
}

document.getElementById('gridToggle').addEventListener('click', ev => {
  ev.preventDefault();
  gridOn = !gridOn;
  ev.currentTarget.textContent = gridOn ? '隐藏网格' : '50px 网格';
  applyGrid();
});

const NAV_LABEL = {
  bookshelf_quiet: '书架 · 静读封面',
  bookshelf_quiet_select: '书架 · 静读多选',
  bookshelf_quiet_list: '书架 · 静读列表',
  book_home_quiet: '阅读首页 · 静读',
  book_toc: '目录',
  book_toc_empty: '目录（空/识别中）',
  reader_font: '选择字体',
  reader_font_multi: '字体多选',
  reader_font_ef: '选择字体（EF）',
  reader_font_empty: '选择字体（占位）',
  book_audiobook: '听书',
  book_audiobook_voices: '选择音色',
  book_audiobook_voices_empty: '选择音色（占位）',
  book_audiobook_timer: '听书自定义定时',
  reader_bookmarks: '书签',
  reader_bookmarks_multi: '书签多选',
  reader_bookmarks_empty: '书签（空）',
};

function displayTitle(title) {
  let t = String(title || '').trim();
  t = t.replace(/（([^）]*)）/g, (whole, inner) => {
    const kept = inner.split(/\s*·\s*/).filter(seg => !/v\d|iOS|分组卡片|极简线条|候选|原型|二级|子页|下级|源码|1-bit|适配|滚动|量化|卡片|禁用态|即时控件态|延迟预览|摘录两行|6 行\/页|开关即时反馈|占位/i.test(seg));
    return kept.length ? `（${kept.join(' · ')}）` : '';
  });
  return t.replace(/\s{2,}/g, ' ').trim() || String(title || '');
}

function navLabel(p) {
  return NAV_LABEL[p.id] || displayTitle(p.title);
}

function renderNav(filter = '') {
  const groups = {};
  PAGES.forEach(p => {
    if (filter && !(p.title.includes(filter) || p.id.includes(filter) || p.group.includes(filter))) return;
    (groups[p.group] = groups[p.group] || []).push(p);
  });
  const nav = document.getElementById('nav');
  nav.innerHTML = '';
  Object.entries(groups).forEach(([g, items]) => {
    const wrap = document.createElement('div');
    wrap.className = 'nav-group';
    wrap.innerHTML = `<h3><span>${g}</span><span>${items.length}</span></h3>`;
    items.forEach(p => {
      const a = document.createElement('a');
      a.className = 'nav-item' + (p.id === currentId ? ' active' : '');
      a.dataset.id = p.id;
      a.href = `pages/${p.id}.html`;
      a.title = p.title;
      const tag = p.level === 'exact' ? '<span class="tag">精</span>' : '<span class="tag">略</span>';
      const label = navLabel(p).replace(/&/g, '&amp;').replace(/</g, '&lt;');
      a.innerHTML = `<span class="label">${label}</span>${tag}`;
      a.addEventListener('click', ev => { ev.preventDefault(); openPage(p.id); });
      wrap.appendChild(a);
    });
    nav.appendChild(wrap);
  });
  const act = nav.querySelector('.nav-item.active');
  if (act && act.scrollIntoView) act.scrollIntoView({ block: 'nearest' });
}

function renderInfo(p) {
  const lv = p.level === 'exact' ? '<span class="badge exact">源码参数精还原</span>' : '<span class="badge approx">公共组件近似</span>';
  document.getElementById('info').innerHTML = `
    <h2>${p.title}</h2>
    <div class="sub">${lv}${p.status === 'candidate' ? '<span class="badge">改版候选</span>' : ''}</div>
    <table>
      <tr><td>页面 ID</td><td>${p.id}</td></tr>
      <tr><td>入口函数</td><td><code>${p.entry || '-'}</code></td></tr>
      <tr><td>源码文件</td><td><code>${p.source || '-'}</code></td></tr>
      <tr><td>备注</td><td>${p.note || ''}</td></tr>
      <tr><td>可跳转</td><td>${(p.links || []).map(t => `<a href="#" data-jump="${t}" style="display:block;font-size:12px">→ ${byId[t] ? navLabel(byId[t]) : t}</a>`).join('') || '无'}</td></tr>
    </table>
    <div style="margin-top:12px;font-size:12px;color:#666">元素数量：${p.elements || 0} ｜ 量化 JSON：<code>spec/${p.id}.json</code></div>
    <div class="spec-box" id="specBox">加载坐标数据中…</div>
  `;
  document.querySelectorAll('[data-jump]').forEach(a => {
    a.addEventListener('click', ev => { ev.preventDefault(); openPage(a.dataset.jump); });
  });
  fetch(`spec/${p.id}.json`).then(r => r.json()).then(j => {
    const box = document.getElementById('specBox');
    if (box) box.textContent = j.elements.slice(0, 80).map(e => `${e.kind || 'el'} (${e.x},${e.y} ${e.w}×${e.h}) ${e.text ? e.text.slice(0,10) : ''}${e.link ? ' →' + e.link : ''}`).join('\n');
  }).catch(() => { const b = document.getElementById('specBox'); if (b) b.textContent = '直接双击本地打开时浏览器限制 fetch；请用本地 HTTP 服务预览以查看量化数据。'; });
}

function openPage(id, updateHash = true) {
  const p = byId[id];
  if (!p) return;
  currentId = id;
  frame.src = `pages/${id}.html`;
  document.querySelectorAll('.nav-item').forEach(el => el.classList.toggle('active', el.dataset.id === id));
  renderInfo(p);
  if (updateHash) history.replaceState(null, '', `#${id}`);
}

// 在屏幕内部点击跳转时，同步左侧选中项、右侧面板与 URL hash
frame.addEventListener('load', () => {
  applyScale();
  applyGrid();
  try {
    const path = frame.contentWindow.location.pathname;
    const m = path.match(/\/([^/]+)\.html$/);
    if (m && byId[m[1]] && m[1] !== currentId) {
      currentId = m[1];
      document.querySelectorAll('.nav-item').forEach(el => el.classList.toggle('active', el.dataset.id === currentId));
      renderInfo(byId[currentId]);
      history.replaceState(null, '', `#${currentId}`);
    }
  } catch (e) { /* file:// 下忽略 */ }
});

document.getElementById('filterInput').addEventListener('input', e => renderNav(e.target.value.trim()));
renderNav();
const initial = location.hash ? location.hash.slice(1) : currentId;
openPage(byId[initial] ? initial : currentId, false);
window.addEventListener('hashchange', () => { const id = location.hash.slice(1); if (byId[id]) openPage(id, false); });
document.getElementById('openRaw').addEventListener('click', ev => {
  document.getElementById('openRaw').href = 'pages/' + currentId + '.html';
});
applyScale();
