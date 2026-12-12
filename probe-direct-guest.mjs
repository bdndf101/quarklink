const UA_CLIENT = 'quark-cloud-drive/3.20.0 Chrome/112.0.5615.165 Electron/24.1.3.8';
const H = {
  'Content-Type': 'application/json',
  'Origin': 'https://pan.quark.cn',
  'Referer': 'https://pan.quark.cn/',
  'Accept': 'application/json, text/plain, */*',
  'Accept-Language': 'zh-CN,zh;q=0.9',
  'User-Agent': UA_CLIENT,
};

(async () => {
  const pwd = 'bc381a9d19cb';
  const passcode = 'SSbC';

  /* 1. 游客 token */
  const t = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc`, {
    method: 'POST', headers: H, body: JSON.stringify({ pwd_id: pwd, passcode })
  })).json();
  console.log('token:', t.code, t.message);
  if (t.code !== 0) return;
  const st = t.data.stoken, stE = encodeURIComponent(st);

  /* 2. 游客 detail */
  const d = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=${pwd}&stoken=${stE}&pdir_fid=0&_page=1&_size=100&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
    { headers: H })).json();
  console.log('detail:', d.code, 'items:', d.data.list.length);
  const f = d.data.list.find(x => x.file);
  console.log('file:', f.file_name, f.size, 'sft:', f.share_fid_token);
  if (!f) return;

  /* 3. 游客免转存直链(客户端 UA,无 Cookie) */
  const __dt = 600 + Math.floor(Math.random() * 9000);
  const __t = Date.now();
  const dl = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/file/download?pr=ucpro&fr=pc&uc_param_str=&__dt=${__dt}&__t=${__t}`, {
    method: 'POST', headers: H,
    body: JSON.stringify({ fids: [f.fid], fids_token: [f.share_fid_token], pwd_id: pwd, stoken: st })
  })).json();
  console.log('file/download(游客免转存):', dl.code, dl.message);
  if (dl.code !== 0) { console.log('=> 路线A FAIL'); return; }
  const url = dl.data[0].download_url;
  console.log('download_url:', url.slice(0, 160));

  /* 4. 直链下载探针(仅客户端 UA,无 Cookie,Range) */
  const r = await fetch(url, { headers: { 'User-Agent': UA_CLIENT, Range: 'bytes=0-1023' } });
  const n = (await r.arrayBuffer()).byteLength;
  console.log('direct link probe:', r.status, 'bytes:', n, 'content-type:', r.headers.get('content-type'));
  console.log('=> 路线A 全链 OK:免登录拿到原文件直链并可下载');
})().catch(e => console.log('ERR', e.message));
