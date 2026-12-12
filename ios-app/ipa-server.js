/* QuarkLink IPA 下载页:极简静态服务 */
const http = require('http');
const fs = require('fs');

const IPA = 'D:/QuarkLink/QuarkLink-unsigned.ipa';

function stat() {
  try {
    const s = fs.statSync(IPA);
    return { size: (s.size / 1024).toFixed(0), mtime: s.mtime.toISOString().slice(0, 16).replace('T', ' ') };
  } catch { return { size: '?', mtime: '?' }; }
}

const page = () => {
  const { size, mtime } = stat();
  return `<!DOCTYPE html><html lang="zh-CN"><head><meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>QuarkLink IPA</title><style>
:root{--bg:#f5f6f8;--card:#fff;--fg:#1c1e21;--sub:#6b7280;--line:#e4e6ea;--acc:#3b82f6;--ok:#10b981}
@media(prefers-color-scheme:dark){:root{--bg:#15171a;--card:#1f2226;--fg:#e6e8ea;--sub:#8b929b;--line:#303438;--acc:#60a5fa;--ok:#34d399}}
*{box-sizing:border-box;margin:0}body{background:var(--bg);color:var(--fg);font:15px/1.7 -apple-system,system-ui,sans-serif;padding:24px 16px;max-width:520px;margin:0 auto}
.c{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:18px}
h1{font-size:18px;margin-bottom:4px}.sub{color:var(--sub);font-size:12px}
a.dl{display:block;text-align:center;padding:14px;border-radius:10px;background:var(--acc);color:#fff;text-decoration:none;font-weight:600;margin:14px 0}
ol{padding-left:20px;color:var(--sub);font-size:13px}li{margin:4px 0}
b{color:var(--fg)}</style></head><body>
<div class="c">
<h1>QuarkLink · 夸克导出</h1>
<div class="sub">未签名 ipa · ${size} KB · ${mtime}</div>
<a class="dl" href="/QuarkLink.ipa" download>下载 QuarkLink-unsigned.ipa</a>
<ol><li><b>TrollStore</b>:下载后直接打开安装(免签)</li>
<li><b>Sideloadly / AltStore</b>:把下载好的 ipa 拖进工具签名安装</li>
<li>装好后:应用内登录夸克 → 粘分享链接 → 导出,文件进「文件」App → QuarkLink</li></ol>
</div></body></html>`;
};

http.createServer((req, res) => {
  if (req.url === '/' || req.url === '/index.html') {
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
    res.end(page());
  } else if (req.url === '/QuarkLink.ipa') {
    try {
      const d = fs.readFileSync(IPA);
      res.writeHead(200, {
        'Content-Type': 'application/octet-stream',
        'Content-Disposition': 'attachment; filename="QuarkLink-unsigned.ipa"',
        'Content-Length': d.length,
      });
      res.end(d);
    } catch {
      res.writeHead(404); res.end('ipa missing');
    }
  } else { res.writeHead(404); res.end(); }
}).listen(8002, '::', () => console.log('ipa page on :8002'));
