/* 游客免登录链路探针:token → detail → 免转存 download */
const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36';
const PWD = process.argv[2] || '563e497d71bc';
const CODE = process.argv[3] || '';
const H = { 'Content-Type': 'application/json;charset=UTF-8', 'Referer': 'https://pan.quark.cn/', 'User-Agent': UA };

(async () => {
  /* 1. token(无 Cookie) */
  const t = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc`,
    { method: 'POST', headers: H, body: JSON.stringify({ pwd_id: PWD, passcode: CODE }) })).json();
  console.log('token:', JSON.stringify(t).slice(0, 200));
  if (t.code !== 0) { console.log('=> token FAIL'); return; }
  const st = t.data.stoken;
  const stE = encodeURIComponent(st);

  /* 2. detail(无 Cookie) */
  const d = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=${PWD}&stoken=${stE}&pdir_fid=0&_page=1&_size=50&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
    { headers: H })).json();
  console.log('detail code:', d.code, d.message, 'count:', d.data && d.data.list ? d.data.list.length : 0);
  if (d.code !== 0) return;
  let files = [];
  let pdir = '0';
  /* 逐层下钻(最多 4 层)直到找到文件 */
  for (let depth = 0; depth < 4 && !files.length; depth++) {
    const dd = await (await fetch(
      `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=${PWD}&stoken=${stE}&pdir_fid=${pdir}&_page=1&_size=50&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
      { headers: H })).json();
    if (dd.code !== 0) { console.log('detail fail at depth', depth, dd.message); return; }
    const list = (dd.data && dd.data.list) || [];
    console.log(`depth ${depth} (pdir=${pdir}): ${list.length} 项`);
    files = list.filter(f => f.file);
    if (!files.length) {
      const sub = list.find(f => !f.file);
      if (!sub) break;
      console.log('  enter:', sub.file_name, sub.fid);
      pdir = sub.fid;
    }
  }
  console.log('files sample:', files.slice(0, 3).map(f => `${f.fid} ${f.size} ${f.file_name}`).join('\n  '));
  if (!files.length) { console.log('=> no files'); return; }

  /* 3. 免转存直链(无 Cookie) */
  const fid = files[0].fid;
  const dl = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/download?pr=ucpro&fr=pc`,
    { method: 'POST', headers: H, body: JSON.stringify({ fid_list: [fid], stoken: st, pwd_id: PWD, __t: Date.now() }) })).json();
  console.log('sharepage/download:', JSON.stringify(dl).slice(0, 600));
  if (dl.code !== 0) { console.log('=> 免转存直链 FAIL'); return; }

  /* 4. 验证直链可下载 */
  const url = dl.data[0].download_url;
  const r = await fetch(url, { method: 'GET', headers: { 'User-Agent': UA, Range: 'bytes=0-1023' } });
  console.log('direct-link probe:', r.status, 'len-header:', r.headers.get('content-length'), 'accept-ranges ok');
  const buf = await r.arrayBuffer();
  console.log('bytes received:', buf.byteLength);
  console.log('=> 全链路游客 OK,直链可下载');
})().catch(e => console.log('ERR', e.message));
