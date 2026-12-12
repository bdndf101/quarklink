/* QuarkLink 产物下载页:exe + apk */
const http = require('http');
const fs = require('fs');

const FILES = {
  '/QuarkLink2.exe': 'D:/QuarkLink/QuarkLink2.exe',
  '/QuarkLink.apk': 'D:/QuarkLink/android-app/QuarkLink-debug.apk',
  '/QuarkLink.ipa': 'D:/QuarkLink/QuarkLink-v1.4-unsigned.ipa',
};
const NAMES = {
  '/QuarkLink2.exe': 'QuarkLink2.exe',
  '/QuarkLink.apk': 'QuarkLink-debug.apk',
  '/QuarkLink.ipa': 'QuarkLink-v1.4-unsigned.ipa',
};

function stat(p) {
  try {
    const s = fs.statSync(p);
    return { ok: true, kb: (s.size / 1024).toFixed(0), mtime: s.mtime.toISOString().slice(0, 16).replace('T', ' ') };
  } catch { return { ok: false }; }
}

const page = () => {
  const e = stat(FILES['/QuarkLink2.exe']);
  const a = stat(FILES['/QuarkLink.apk']);
  const i = stat(FILES['/QuarkLink.ipa']);
  return `<!DOCTYPE html><html lang="zh-CN"><head><meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>QuarkLink 下载</title><style>
:root{--bg:#f5f6f8;--card:#fff;--fg:#1c1e21;--sub:#6b7280;--line:#e4e6ea;--acc:#3b82f6;--ok:#10b981}
@media(prefers-color-scheme:dark){:root{--bg:#15171a;--card:#1f2226;--fg:#e6e8ea;--sub:#8b929b;--line:#303438;--acc:#60a5fa;--ok:#34d399}}
*{box-sizing:border-box;margin:0}body{background:var(--bg);color:var(--fg);font:15px/1.7 -apple-system,system-ui,sans-serif;padding:24px 16px;max-width:520px;margin:0 auto}
.c{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:18px;margin-bottom:12px}
h1{font-size:18px;margin-bottom:4px}.sub{color:var(--sub);font-size:12px}
a.dl{display:block;text-align:center;padding:14px;border-radius:10px;background:var(--acc);color:#fff;text-decoration:none;font-weight:600;margin:10px 0 4px}
a.dl.android{background:var(--ok)}
ol{padding-left:20px;color:var(--sub);font-size:13px}li{margin:4px 0}b{color:var(--fg)}
</style></head><body>
<div class="c">
<h1>QuarkLink · 夸克/百度分享导出</h1>
<div class="sub">游客免登录优先 · 免转存直链 · 16 线程下载</div>
</div>
<div class="c">
<h1>Windows 版</h1>
<div class="sub">QuarkLink2.exe · ${e.ok ? e.kb + ' KB · ' + e.mtime : '缺失'}</div>
<a class="dl" href="/QuarkLink2.exe" download>下载 QuarkLink2.exe</a>
<div class="sub">单文件免安装 · 凭据(可选)在应用内「凭据设置」粘贴</div>
</div>
<div class="c">
<h1>Android 版</h1>
<div class="sub">QuarkLink-debug.apk · ${a.ok ? a.kb + ' KB · ' + a.mtime : '缺失'} · 已签名</div>
<a class="dl android" href="/QuarkLink.apk" download>下载 APK(手机直接安装)</a>
<div class="sub">下载后点开 → 允许安装 · 文件保存到 系统下载/QuarkLink</div>
</div>
<div class="c">
<h1>iOS 版</h1>
<div class="sub">QuarkLink-unsigned.ipa · ${i.ok ? i.kb + ' KB · ' + i.mtime : '缺失'} · 未签名</div>
<a class="dl" href="/QuarkLink.ipa" download>下载 IPA</a>
<div class="sub">TrollStore 直接装 / Sideloadly·AltStore 自签后装 · 应用内扫码登录夸克</div>
</div>
<div class="c"><ol>
<li><b>免登录</b>:粘链接 → 解析 → 勾选 → 导出(单图直链/其余预览试看流)</li>
<li><b>完整文件满速</b>:应用内贴一次 Cookie → 免转存直链 + 16 线程</li>
<li>夸克支持提取码;百度无码链接游客可列文件,下载需 BDUSS</li>
</ol></div>
</body></html>`;
};

http.createServer((req, res) => {
  const f = FILES[req.url];
  if (f) {
    try {
      const d = fs.readFileSync(f);
      res.writeHead(200, {
        'Content-Type': 'application/octet-stream',
        'Content-Disposition': `attachment; filename="${NAMES[req.url] || 'file.bin'}"`,
        'Content-Length': d.length,
      });
      res.end(d);
    } catch { res.writeHead(404); res.end('missing'); }
    return;
  }
  res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
  res.end(page());
}).listen(8003, '::', () => console.log('files page on :8003'));
