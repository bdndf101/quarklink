const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/126.0.0.0';
const H = { 'Referer': 'https://pan.quark.cn/', 'User-Agent': UA, 'Content-Type': 'application/json' };

(async () => {
  const pwd = '8e034440166a';
  const t = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc`, {
    method: 'POST', headers: H, body: JSON.stringify({ pwd_id: pwd, passcode: '' })
  })).json();
  const st = t.data.stoken, stE = encodeURIComponent(st);
  let pdir = '0', video = null;
  for (let d = 0; d < 4 && !video; d++) {
    const dl = await (await fetch(
      `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=${pwd}&stoken=${stE}&pdir_fid=${pdir}&_page=1&_size=100&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
      { headers: H })).json();
    const list = dl.data.list || [];
    video = list.find(f => f.file && /mp4|mkv|ts$/i.test(f.file_name));
    if (!video) { const sub = list.find(f => !f.file); if (!sub) break; pdir = sub.fid; }
  }
  const sftE = encodeURIComponent(video.share_fid_token);
  /* PC 域 preview 对视频 */
  const r = await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/preview?pr=ucpro&fr=pc&pwd_id=${pwd}&stoken=${stE}&fid_list=${video.fid}&fid_token_list=${sftE}&_fetch_banner=0&_fetch_share=0&__dt=${Date.now()}&__t=${Date.now()}`,
    { headers: H });
  const j = await r.json();
  console.log('PC preview for video:', r.status, JSON.stringify(j).slice(0, 500));
  /* 顺带:pc preview 的 url 能否 Range(大小) */
  const pu = j.data && j.data[0] && j.data[0].preview_url;
  if (pu) {
    const h2 = await fetch(pu, { headers: { 'User-Agent': UA, Range: 'bytes=0-0' } });
    console.log('pc-preview url probe:', h2.status, h2.headers.get('content-range'), h2.headers.get('content-type'));
  }
})();
