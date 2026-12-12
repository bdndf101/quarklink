/* QuarkLink Web — 夸克网盘分享导出 · 官方 Skill CLI 的网页前端
 * 零依赖 Node 单文件。流程:share-detail 列文件 → saveas 转存到 /QLink-Web → browse 按名匹配 → download 到本地
 */
const http = require('http');
const { spawn } = require('child_process');
const fs = require('fs');
const path = require('path');

const PORT = parseInt(process.argv[2], 10) || 8007;
const CLI = 'D:\\QuarkLink\\quark-skill\\scripts\\quark-drive.cjs';
const SAVE_PATH = '/QLink-Web';          // 网盘内转存目录(集中、便于手动清理)
const DEF_OUT = 'D:\\QuarkLink\\downloads';
const SID = `${Math.floor(Date.now() / 1000)}-web${Math.random().toString(36).slice(2, 8)}`;

// 百度 BDUSS(cookie 串,持久化到 web/bduss.txt)
let g_bduss = '';
try { g_bduss = fs.readFileSync(path.join(__dirname, 'bduss.txt'), 'utf8').trim(); } catch {}

/* ---------- CLI 调用 ---------- */
function runCli(args, onLine) {
  return new Promise((resolve) => {
    const child = spawn('node', [CLI, ...args, '--session-id', SID], {
      env: { ...process.env, OPENCLAW_SERVICE_MARKER: 'openclaw' },
      windowsHide: true,
    });
    let buf = '', result = null, stderr = '';
    child.stdout.on('data', (d) => {
      buf += d.toString();
      let i;
      while ((i = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, i).trim();
        buf = buf.slice(i + 1);
        if (!line) continue;
        let j = null;
        try { j = JSON.parse(line); } catch { continue; }
        if (j.type === 'result') result = j;
        if (onLine) onLine(j);
      }
    });
    child.stderr.on('data', (d) => { stderr += d.toString(); });
    child.on('close', () => resolve({ result, stderr }));
  });
}

/* ---------- 授权状态(缓存) ---------- */
let authCache = { t: 0, ok: false, nick: '' };
async function getAuth() {
  if (Date.now() - authCache.t < 5 * 60 * 1000) return authCache;
  const { result } = await runCli(['get-user-info']);
  const ok = !!(result && result.code === 0);
  authCache = { t: Date.now(), ok, nick: (result && result.data && result.data.nickname) || '' };
  return authCache;
}

/* ---------- 任务管理 ---------- */
const tasks = new Map();
let busy = false;

function log(task, text) {
  task.lines.push({ t: Date.now(), text });
  if (task.lines.length > 500) task.lines.splice(0, task.lines.length - 500);
}

/* 递归收集目录下的文件(fid+name) */
async function collectFiles(pdirFid, task, depth = 0) {
  const { result } = await runCli(['browse', '--parent-fid', pdirFid, '--all']);
  if (!result || result.code !== 0) throw new Error(`浏览目录失败: ${(result && result.msg) || '无响应'}`);
  const list = (result.data && (result.data.file_list || result.data.list)) || [];
  const out = [];
  for (const it of list) {
    if (it.file) out.push({ fid: it.fid, name: it.file_name });
    else if (depth < 4 && (it.dir_file_count || 0) > 0) {
      log(task, `  ↳ 进入子目录「${it.file_name}」`);
      out.push(...await collectFiles(it.fid, task, depth + 1));
    }
  }
  return out;
}

async function runExport(task) {
  const { url, passcode, picks, outdir } = task.req;
  try {
    log(task, `① 转存 ${picks.length} 项到网盘「${SAVE_PATH}」...`);
    const sa = ['saveas', '--url', url, '--fid-list', picks.map((p) => p.fid).join(','), '--to-pdir-path', SAVE_PATH];
    if (passcode) sa.push('--passcode', passcode);
    const { result: r1 } = await runCli(sa);
    if (!r1 || r1.code !== 0) throw new Error((r1 && r1.msg) || '转存失败');
    const toFid = r1.data && r1.data.save_as && r1.data.save_as.to_pdir_fid;
    log(task, `   转存完成:${r1.msg}`);

    log(task, '② 匹配转存后的文件...');
    const { result: r2 } = await runCli(['browse', '--parent-fid', toFid, '--all']);
    if (!r2 || r2.code !== 0) throw new Error((r2 && r2.msg) || '列目录失败');
    const remote = ((r2.data && (r2.data.file_list || r2.data.list)) || []);
    log(task, `   匹配到 ${remote.length} 个网盘条目`);

    log(task, `③ 下载到本地「${outdir}」(可关闭页面,后台继续)...`);
    let done = 0, fail = 0;
    for (const it of remote) {
      let entries = [];
      if (it.file) entries = [{ fid: it.fid, name: it.file_name }];
      else {
        log(task, `  ↳ 「${it.file_name}」是目录,递归收集...`);
        entries = await collectFiles(it.fid, task);
      }
      for (const e of entries) {
        log(task, `   ↓ ${e.name}`);
        const { result: r3, stderr } = await runCli(['download', '--fid', e.fid, '--output-dir', outdir, '--overwrite']);
        if (r3 && r3.code === 0) { done++; log(task, `   ✔ ${e.name}`); }
        else { fail++; log(task, `   ✘ ${e.name}: ${(r3 && r3.msg) || stderr.slice(0, 120) || '下载失败'}`); }
      }
    }
    log(task, `完成 ✔ 成功 ${done} 个${fail ? `,失败 ${fail} 个(可重试)` : ''}。文件在 ${outdir};网盘转存副本在「${SAVE_PATH}」,可手动清理。`);
    task.ok = true;
  } catch (e) {
    log(task, `✘ ${e.message}`);
    task.ok = false;
  } finally {
    task.done = true;
    busy = false;
  }
}

/* ---------- HTTP ---------- */
function readBody(req) {
  return new Promise((resolve) => {
    let b = '';
    req.on('data', (d) => { b += d; if (b.length > 1e6) req.destroy(); });
    req.on('end', () => { try { resolve(JSON.parse(b || '{}')); } catch { resolve({}); } });
  });
}
function json(res, obj) {
  const s = JSON.stringify(obj);
  res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8' });
  res.end(s);
}

const server = http.createServer(async (req, res) => {
  const u = new URL(req.url, 'http://x');

  if (req.method === 'POST' && u.pathname === '/api/bdcookie') {
    const { bduss } = await readBody(req);
    if (!bduss || !/BDUSS=/.test(bduss)) return json(res, { ok: false, msg: '应为包含 BDUSS= 的 Cookie 串' });
    g_bduss = bduss.trim();
    try { fs.writeFileSync(path.join(__dirname, 'bduss.txt'), g_bduss); } catch {}
    return json(res, { ok: true, len: g_bduss.length });
  }
  if (req.method === 'GET' && u.pathname === '/api/bdcookie') {
    return json(res, { ok: !!g_bduss, len: g_bduss ? g_bduss.length : 0 });
  }

  if (req.method === 'GET' && (u.pathname === '/' || u.pathname === '/index.html')) {
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
    res.end(fs.readFileSync(path.join(__dirname, 'index.html')));
    return;
  }
  if (req.method === 'GET' && u.pathname === '/api/status') {
    const a = await getAuth();
    return json(res, a);
  }
  if (req.method === 'POST' && u.pathname === '/api/detail') {
    const { url, passcode, pdir_fid } = await readBody(req);
    if (/pan\.baidu\.com/.test(url || '')) {
      const baidu = require('./baidu');
      if (!g_bduss) return json(res, { ok: false, msg: '请先设置百度 BDUSS' });
      return json(res, await baidu.detail(url, passcode, pdir_fid || '0', g_bduss));
    }
    const a = ['share-detail', '--url', url, '--pdir-fid', pdir_fid || '0', '--size', '200'];
    if (passcode) a.push('--passcode', passcode);
    const { result, stderr } = await runCli(a);
    if (!result) return json(res, { ok: false, msg: 'CLI 无响应 ' + stderr.slice(0, 200) });
    if (result.code !== 0) return json(res, { ok: false, msg: result.msg, code: result.code });
    const d = result.data || {};
    return json(res, {
      ok: true,
      title: d.title || d.share_title || '',
      files: (d.file_list || d.list || []).map((f) => ({
        fid: f.fid, name: f.file_name, file: !!f.file,
        size: f.size || 0, count: f.dir_file_count || 0,
      })),
    });
  }
  if (req.method === 'POST' && u.pathname === '/api/start') {
    if (busy) return json(res, { ok: false, msg: '已有任务在跑,等它完成' });
    const body = await readBody(req);
    if (!body.url || !Array.isArray(body.picks) || !body.picks.length)
      return json(res, { ok: false, msg: '参数不全' });
    const outdir = body.outdir || DEF_OUT;
    try { fs.mkdirSync(outdir, { recursive: true }); } catch {
      return json(res, { ok: false, msg: '下载目录创建失败: ' + outdir });
    }
    const id = Date.now().toString(36);
    const task = { id, req: { ...body, outdir }, lines: [], done: false, ok: false };
    tasks.set(id, task);
    busy = true;
    if (/pan\.baidu\.com/.test(body.url || '')) {
      if (!g_bduss) { busy = false; return json(res, { ok: false, msg: '请先设置百度 BDUSS' }); }
      require('./baidu').runExport(task, g_bduss, () => { busy = false; });
    } else {
      runExport(task);
    }
    return json(res, { ok: true, id });
  }
  if (req.method === 'GET' && u.pathname === '/api/progress') {
    const task = tasks.get(u.searchParams.get('id') || '');
    if (!task) return json(res, { ok: false });
    const since = parseInt(u.searchParams.get('since') || '0', 10);
    return json(res, { ok: true, lines: task.lines.slice(since), total: task.lines.length, done: task.done, success: task.ok });
  }
  res.writeHead(404); res.end('not found');
});

server.listen(PORT, () => {
  console.log(`QuarkLink Web -> http://[::1]:${PORT}/`);
});
