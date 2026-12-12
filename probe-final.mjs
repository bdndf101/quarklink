const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/126.0.0.0';
const H = { 'Referer': 'https://pan.quark.cn/', 'User-Agent': UA, 'Content-Type': 'application/json' };

(async () => {
  const pwd = '8e034440166a';
  const t = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc`, {
    method: 'POST', headers: H, body: JSON.stringify({ pwd_id: pwd, passcode: '' })
  })).json();
  const st = t.data.stoken, stE = encodeURIComponent(st);

  /* detail 下钻拿视频 + file/info */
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

  /* 1. file/info */
  const fi = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/file/info?pr=ucpro&fr=pc&pwd_id=${pwd}&stoken=${stE}&fid=${video.fid}&fid_token=${sftE}&_fetch_banner=0&_fetch_share=0&__dt=${Date.now()}&__t=${Date.now()}`,
    { headers: H })).json();
  console.log('file/info:', JSON.stringify(fi).slice(0, 700));

  /* 2. video_preview 拿试看流,量它的真实大小 */
  const vp = await (await fetch(
    `https://drive-h.quark.cn/1/clouddrive/share/sharepage/video_preview?pr=ucpro&fr=h5&pwd_id=${pwd}&stoken=${stE}&fid=${video.fid}&fid_token=${sftE}&__t=${Date.now()}`,
    { headers: { ...H, 'x-clouddrive-st': st } })).json();
  const purl = vp.data.preview_url;
  const head = await fetch(purl, { method: 'GET', headers: { 'User-Agent': UA, Range: 'bytes=0-0' } });
  console.log('preview stream probe:', head.status,
    'content-range:', head.headers.get('content-range'),
    'len:', head.headers.get('content-length'),
    'type:', head.headers.get('content-type'));
})();
