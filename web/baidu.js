/* 百度网盘分享导出 — 实现依据 D:\QuarkLink\docs-baidu-api.md(2026-12 实证调研)
 * 流程:verify(拿 BDCLND) → wxlist(列文件+shareid/uk) → 建目录 → transfer 转存 → legacy PCS 流式下载
 * Cookie 全程按白名单过滤(§1.1,防 400 Too Large);下载走纯 Cookie 通道(§6.3),免 OAuth。
 * 统一输出与夸克一致:detail() -> {ok,title,files:[{fid,name,file,size,count}]};runExport(task, bduss, onDone)
 */
const fs = require('fs');
const path = require('path');

const UA_BROWSER = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36';
const UA_NETDISK = 'netdisk';            /* wxlist 必须 */
const UA_PCS = 'pan.baidu.com';          /* dlink/PCS 下载必须 */
const SEND_LIST = ['BDUSS', 'STOKEN', 'BAIDUID', 'BDUSS_BFESS', 'BAIDUID_BFESS', 'PTOKEN',
  'PSTM', 'BIDUPSID', 'H_PS_PSSID', 'PSINO', 'ndut_fmt', 'PANWEB', 'PANPSC', 'BDCLND'];

/* verify 缓存:surl -> {bdclnd, t} */
const verifyCache = new Map();

function log(task, text) {
  task.lines.push({ t: Date.now(), text });
  if (task.lines.length > 500) task.lines.splice(0, task.lines.length - 500);
}

/* 整串 Cookie -> 白名单 header(排除 BDCLND,由流程单独管理) */
function pickCookies(raw) {
  const out = [];
  const re = /([A-Za-z_0-9-]+)\s*=\s*([^;]*)/g;
  let m;
  while ((m = re.exec(raw))) {
    if (SEND_LIST.includes(m[1]) && m[1] !== 'BDCLND') out.push(`${m[1]}=${m[2].trim()}`);
  }
  return out.join('; ');
}

function cookieWith(bdussRaw, bdclnd) {
  let c = pickCookies(bdussRaw);
  if (bdclnd) c += (c ? '; ' : '') + `BDCLND=${bdclnd}`;
  return c;
}

function parseSurl(url) {
  const m = (url || '').match(/pan\.baidu\.com\/s\/([A-Za-z0-9_-]+)/);
  if (!m) return null;
  const full = m[1];                       /* 带 1 完整串 */
  return { full, bare: full.startsWith('1') ? full.slice(1) : full };
}

const ERRNO_MSG = {
  0: '成功', '-12': '提取码错误', '-9': '分享已失效', 105: '文件不存在', 5: '分享不存在或提取码错误',
  3: '分享内容违规被屏蔽', 10: '分享已过期', 116: '分享不存在', '-20': '触发验证码(请在浏览器打开一次该链接,过验证后回来重试)',
  '-6': '百度 Cookie 已失效,请重新粘贴', 9019: '账号风控状态异常', 12: '单次转存文件数超限(非会员 500)',
  200025: '分享凭证校验失败,请重新解析', '-33': '目标目录不存在', 110: '服务器拒绝(稍后重试)',
};

function bdErr(d) {
  const e = d && (d.errno !== undefined ? d.errno : d.error_code);
  return `${ERRNO_MSG[e] || '未知错误'} (errno=${e}${d && d.show_msg ? ' ' + d.show_msg : ''})`;
}

/* ---------- verify:提取码 -> BDCLND ---------- */
async function verify(su, passcode, bdussRaw) {
  const key = su.full + '|' + (passcode || '');
  const hit = verifyCache.get(key);
  if (hit && Date.now() - hit.t < 10 * 60 * 1000) return hit;

  const r = await fetch(`https://pan.baidu.com/share/verify?surl=${su.bare}&t=${Date.now()}&channel=chunlei&web=1&clienttype=0`, {
    method: 'POST',
    headers: {
      'Cookie': cookieWith(bdussRaw, ''), 'Referer': 'https://pan.baidu.com/',
      'Content-Type': 'application/x-www-form-urlencoded', 'User-Agent': UA_BROWSER,
    },
    body: `pwd=${encodeURIComponent(passcode || '')}&vcode=&vcode_str=`,
  });
  const d = await r.json().catch(() => ({ errno: -999 }));
  if (d.errno !== 0) throw new Error(bdErr(d));
  let bdclnd = d.randsk || '';
  if (!bdclnd) {
    for (const sc of r.headers.getSetCookie()) {
      const m = sc.match(/BDCLND=([^;]+)/);
      if (m) { bdclnd = m[1]; break; }
    }
  }
  if (!bdclnd) throw new Error('verify 未返回 BDCLND(分享凭证)');
  const info = { bdclnd, t: Date.now() };
  verifyCache.set(key, info);
  return info;
}

/* ---------- wxlist:列分享文件(根/子目录) ---------- */
async function wxlist(su, passcode, dir, bdussRaw, bdclnd) {
  const root = dir ? 0 : 1;
  const r = await fetch('https://pan.baidu.com/share/wxlist?channel=weixin&version=2.2.2&clienttype=25&web=1', {
    method: 'POST',
    headers: {
      'Cookie': cookieWith(bdussRaw, bdclnd), 'User-Agent': UA_NETDISK,
      'Referer': 'https://pan.baidu.com/disk/home', 'Content-Type': 'application/x-www-form-urlencoded',
    },
    body: `&shorturl=${su.full}&dir=${encodeURIComponent(dir || '')}&root=${root}&pwd=${encodeURIComponent(passcode || '')}&page=1&num=1000&order=time`,
  });
  const d = await r.json().catch(() => ({ errno: -999 }));
  if (d.errno !== 0) throw new Error(bdErr(d));
  return d.data;                          /* {list, seckey, shareid, uk, ...} */
}

/* ---------- 统一 detail ---------- */
async function detail(url, passcode, pdirFid, bdussRaw) {
  const su = parseSurl(url);
  if (!su) return { ok: false, msg: '百度链接格式不对' };
  try {
    const v = await verify(su, passcode, bdussRaw);
    const data = await wxlist(su, passcode, pdirFid || '', bdussRaw, v.bdclnd);
    const files = (data.list || []).map((f) => ({
      fid: f.isdir ? (f.path || '') : String(f.fs_id),   /* 目录用 path 导航,文件用 fs_id 转存 */
      name: f.server_filename || (f.path || '').split('/').pop(),
      file: !f.isdir,
      size: f.size || 0,
      count: f.isdir ? 0 : 0,
    }));
    return { ok: true, title: '百度分享', files };
  } catch (e) {
    return { ok: false, msg: e.message };
  }
}

/* ---------- bdstoken ---------- */
async function getBdstoken(bdussRaw) {
  const r = await fetch('https://pan.baidu.com/api/gettemplatevariable?clienttype=0&app_id=250528&fields=%5B%22bdstoken%22%2C%22loginstate%22%5D', {
    headers: { 'Cookie': cookieWith(bdussRaw, ''), 'Referer': 'https://pan.baidu.com/disk/home', 'User-Agent': UA_BROWSER },
  });
  const d = await r.json().catch(() => ({ errno: -999 }));
  if (d.errno !== 0 || !d.result || d.result.loginstate !== 1) throw new Error(bdErr(d.errno === 0 ? { errno: -6 } : d));
  return d.result.bdstoken;
}

/* ---------- 建目录 /QLink-Baidu ---------- */
async function ensureDir(bdstoken, bdussRaw) {
  const r = await fetch(`https://pan.baidu.com/api/create?a=commit&bdstoken=${bdstoken}&channel=chunlei&web=1&clienttype=0`, {
    method: 'POST',
    headers: { 'Cookie': cookieWith(bdussRaw, ''), 'Referer': 'https://pan.baidu.com/disk/home', 'Content-Type': 'application/x-www-form-urlencoded', 'User-Agent': UA_BROWSER },
    body: `path=${encodeURIComponent('/QLink-Baidu')}&isdir=1&size=0&block_list=[]&uploadid=&rtype=0`,
  });
  const d = await r.json().catch(() => ({ errno: -999 }));
  if (d.errno !== 0 && d.errno !== -8) throw new Error('建目录失败 ' + bdErr(d));
}

/* ---------- 转存 ---------- */
async function transfer(su, data, fsIds, bdstoken, bdussRaw, bdclnd) {
  const r = await fetch(`https://pan.baidu.com/share/transfer?shareid=${data.shareid}&from=${data.uk}&bdstoken=${bdstoken}&ondup=newcopy&async=2&channel=chunlei&web=1&clienttype=0&app_id=250528`, {
    method: 'POST',
    headers: {
      'Cookie': cookieWith(bdussRaw, bdclnd),
      'Referer': `https://pan.baidu.com/s/${su.full}`,
      'Content-Type': 'application/x-www-form-urlencoded', 'User-Agent': UA_BROWSER,
    },
    body: `fsidlist=${encodeURIComponent(JSON.stringify(fsIds))}&path=${encodeURIComponent('/QLink-Baidu')}`,
  });
  const d = await r.json().catch(() => ({ errno: -999 }));
  if (d.errno !== 0) throw new Error('转存失败 ' + bdErr(d));
  const list = (d.extra && d.extra.list) || [];
  if (!list.length) throw new Error('转存响应缺少文件清单');
  return list.map((x) => ({ path: x.to, fsId: x.to_fs_id }));
}

/* ---------- legacy PCS 流式下载(纯 Cookie,UA pan.baidu.com,支持断点) ---------- */
async function pcsDownload(pcsPath, savePath, task, name) {
  let offset = 0;
  try { offset = fs.statSync(savePath).size; } catch {}

  const headers = {
    'User-Agent': UA_PCS,
    'Cookie': cookieWith(task._bduss, ''),
  };
  if (offset > 0) headers['Range'] = `bytes=${offset}-`;

  const url = `https://d.pcs.baidu.com/rest/2.0/pcs/file?method=download&app_id=250528&path=${encodeURIComponent(pcsPath)}`;
  const r = await fetch(url, { headers });
  if (r.status !== 200 && r.status !== 206) {
    const txt = await r.text().catch(() => '');
    throw new Error(`PCS ${r.status} ${txt.slice(0, 80)}`);
  }
  const total = offset + (parseInt(r.headers.get('content-length') || '0', 10) || 0);
  const out = fs.createWriteStream(savePath, { flags: offset ? 'a' : 'w' });
  let got = offset, t0 = Date.now(), lastLog = 0;
  const reader = r.body.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    if (!out.write(value)) await new Promise((res) => out.once('drain', res));
    got += value.length;
    const now = Date.now();
    if (now - lastLog > 800) {
      lastLog = now;
      const rate = (got - offset) / ((now - t0) / 1000);
      const eta = rate > 0 ? Math.round((total - got) / rate) : 0;
      log(task, `   ↓ ${name} ${(got / 1048576).toFixed(1)}/${(total / 1048576).toFixed(1)} MB · ${(rate / 1024).toFixed(0)} KB/s · 剩 ${eta > 60 ? Math.round(eta / 60) + ' 分钟' : eta + ' 秒'}`);
    }
  }
  await new Promise((res) => out.end(res));
  if (total && got < total) throw new Error('下载中断(可重试续传)');
  return got;
}

/* ---------- 导出主流程 ---------- */
async function runExport(task, bdussRaw, onDone) {
  const { url, passcode, picks, outdir } = task.req;
  task._bduss = bdussRaw;                  /* pcsDownload 里拼 Cookie 用 */
  try {
    const su = parseSurl(url);
    if (!su) throw new Error('百度链接格式不对');

    log(task, '① 验证分享...');
    const v = await verify(su, passcode, bdussRaw);

    log(task, '② 读取分享清单...');
    const data = await wxlist(su, passcode, '', bdussRaw, v.bdclnd);

    const fsIds = picks.map((p) => p.fid);
    const names = new Map(picks.map((p) => [String(p.fid), p.name]));

    log(task, '③ 取 bdstoken / 准备目录 /QLink-Baidu...');
    const bdstoken = await getBdstoken(bdussRaw);
    await ensureDir(bdstoken, bdussRaw);

    log(task, `④ 转存 ${fsIds.length} 项...`);
    const saved = await transfer(su, data, fsIds, bdstoken, bdussRaw, v.bdclnd);

    let done = 0, fail = 0;
    log(task, `⑤ 下载 ${saved.length} 个文件(非会员账号约 50KB/s,慢属正常)...`);
    for (const s of saved) {
      const name = (names.get(String(s.fsId)) || s.path.split('/').pop()) || 'file';
      const savePath = path.join(outdir, name.replace(/[\\/:*?"<>|]/g, '_'));
      try {
        await pcsDownload(s.path, savePath, task, name);
        log(task, `   ✔ ${name}`);
        done++;
      } catch (e) {
        log(task, `   ✘ ${name}: ${e.message}`);
        fail++;
      }
    }
    log(task, `完成 ✔ 成功 ${done}${fail ? `,失败 ${fail}(可重跑续传)` : ''}。文件在 ${outdir}`);
    log(task, '注:百度删除接口有风控,网盘里的转存副本留在「/QLink-Baidu」,请在网盘手动清理。');
    task.ok = !fail;
  } catch (e) {
    log(task, `✘ ${e.message}`);
    task.ok = false;
  } finally {
    task.done = true;
    if (onDone) onDone();
  }
}

module.exports = { detail, runExport };
