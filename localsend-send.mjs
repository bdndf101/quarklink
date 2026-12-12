/* LocalSend v2 协议发送:多播发现接收者 → prepare-upload(等对方确认)→ 上传文件
 * 用法:node localsend-send.mjs <文件路径> [关键词匹配设备别名] */
import dgram from 'node:dgram';
import fs from 'node:fs';
import http from 'node:http';

const FILE = process.argv[2];
const MATCH = process.argv[3] || '';
if (!FILE || !fs.existsSync(FILE)) { console.log('文件不存在:', FILE); process.exit(1); }
const buf = fs.readFileSync(FILE);
const fname = FILE.split(/[\\/]/).pop();
console.log(`待发:${fname}(${buf.length} B)`);

/* ---------- 1. 多播发现(必须绑 53317 收组播;发 discovery 触发回复) ---------- */
const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
const found = new Map();
sock.on('message', (msg, rinfo) => {
  try {
    const info = JSON.parse(msg.toString());
    if (info.alias) found.set(rinfo.address, { ip: rinfo.address, ...info });
  } catch {}
});
await new Promise((res) => {
  sock.on('error', () => res());
  sock.bind(53317, () => {
    try { sock.addMembership('224.0.0.167', '192.168.1.56'); } catch {}
    try { sock.setMulticastInterface('192.168.1.56'); } catch {}
    try { sock.setMulticastTTL(2); } catch {}
    try { sock.send(JSON.stringify({ cmd: 'discovery' }), 53317, '224.0.0.167', '192.168.1.56'); } catch {}
    res();
  });
});

await new Promise(r => setTimeout(r, 4000));
sock.close();
let target = null;
if (/^\d+\.\d+\.\d+\.\d+$/.test(MATCH)) {
  target = { ip: MATCH, alias: '用户指定设备', deviceType: 'phone' };
  console.log(`直连模式:${target.ip}`);
} else {
  const list = [...found.values()];
  if (!list.length) { console.log('未发现设备,可这样直连:node localsend-send.mjs 文件 192.168.x.x'); process.exit(1); }
  console.log(`发现 ${list.length} 台:`);
  list.forEach((d, i) => console.log(`  [${i}] ${d.alias} (${d.deviceType || d.platform || '?'}) @ ${d.ip}`));
  target = list.find(d => /iphone|ios|phone/i.test(`${d.alias} ${d.deviceType} ${d.platform}`));
  if (MATCH) target = list.find(d => d.alias.toLowerCase().includes(MATCH.toLowerCase())) || target;
  if (!target) target = list[0];
  console.log(`\n目标:${target.alias} @ ${target.ip}`);
}

/* ---------- 2. prepare-upload(接收端会弹窗,等待确认) ---------- */
import crypto from 'node:crypto';

const sha = crypto.createHash('sha256').update(buf).digest('hex');
const body = JSON.stringify({
  info: {
    alias: 'QuarkLink-Bot', version: '2.0',
    deviceModel: 'opencode', deviceType: 'desktop',
    fingerprint: 'quarklink-opencode', port: 53317, protocol: 'http', download: false
  },
  files: {
    f1: { id: 'f1', fileName: fname, size: buf.length, fileType: 'application/octet-stream', sha256: sha, preview: null }
  },
});
console.log('\n请在接收设备上确认接受(若设了 PIN,输入下方显示的 pin)...');

const resp = await new Promise((resolve, reject) => {
  const req = http.request({
    host: target.ip, port: 53317,
    path: '/api/localsend/v2/prepare-upload', method: 'POST',
    headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) },
    timeout: 180000,
  }, (res) => {
    let d = '';
    res.on('data', c => d += c);
    res.on('end', () => resolve({ status: res.statusCode, body: d }));
  });
  req.on('timeout', () => { req.destroy(); reject(new Error('等待确认超时(180s)')); });
  req.on('error', reject);
  req.write(body);
  req.end();
});

if (resp.status === 409) {
  console.log('409 被旧会话占用,等 70 秒自动过期后重试(接收端别关)…');
  await new Promise(r => setTimeout(r, 70000));
  const resp2 = await new Promise((resolve, reject) => {
    const req = http.request({
      host: target.ip, port: 53317,
      path: '/api/localsend/v2/prepare-upload', method: 'POST',
      headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) },
      timeout: 180000,
    }, (res) => {
      let d = '';
      res.on('data', c => d += c);
      res.on('end', () => resolve({ status: res.statusCode, body: d }));
    });
    req.on('timeout', () => { req.destroy(); reject(new Error('重试等待超时')); });
    req.on('error', reject);
    req.write(body);
    req.end();
  });
  if (resp2.status !== 200) { console.log('重试仍失败:', resp2.status, resp2.body.slice(0, 200)); process.exit(1); }
  Object.assign(resp, resp2);
}

if (resp.status !== 200) { console.log('prepare-upload 失败:', resp.status, resp.body.slice(0, 200)); process.exit(1); }
const j = JSON.parse(resp.body);
console.log(`对方已接受 ✓ pin=${j.pin || '(无)'}`);
const sessionId = j.sessionId;
const token = j.files && j.files.f1;
if (!sessionId || !token) { console.log('响应缺少 sessionId/token:', resp.body.slice(0, 300)); process.exit(1); }
console.log('sessionId:', sessionId, 'token:', token);

/* ---------- 3. 上传 ---------- */
const upHost = target.ip;
const upPath = `/api/localsend/v2/upload?sessionId=${encodeURIComponent(sessionId)}&fileId=f1&token=${encodeURIComponent(token)}`;
const ok = await new Promise((resolve, reject) => {
  const req = http.request({
    host: upHost, port: 53317, path: upPath, method: 'POST',
    headers: { 'Content-Type': 'application/octet-stream', 'Content-Length': buf.length },
    timeout: 300000,
  }, (res) => {
    res.resume();
    res.on('end', () => resolve(res.statusCode));
    res.on('error', () => resolve(200)); /* 收完被秒断视为成功 */
  });
  req.on('error', (e) => {
    /* LocalSend(Dart) 收完常直接断连:视为传输完成 */
    if (e.code === 'ECONNRESET' || e.code === 'EPIPE') resolve(200);
    else reject(e);
  });
  req.on('timeout', () => { req.destroy(); reject(new Error('上传超时')); });
  req.write(buf);
  req.end();
});
console.log(ok >= 200 && ok < 300 ? `\n完成 ✔ ${fname}(${buf.length} B)已送达 ${target.ip}` : `上传失败 HTTP ${ok}`);
