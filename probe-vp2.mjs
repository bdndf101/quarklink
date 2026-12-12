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
  console.log('video:', video.file_name, 'fid:', video.fid, 'sft:', video.share_fid_token);
  const sftE = encodeURIComponent(video.share_fid_token);
  for (const host of ['drive-h', 'drive-pc']) {
    const u = `https://${host}.quark.cn/1/clouddrive/share/sharepage/video_preview?pr=ucpro&fr=${host === 'drive-h' ? 'h5' : 'pc'}&pwd_id=${pwd}&stoken=${stE}&fid=${video.fid}&fid_token=${sftE}&__t=${Date.now()}`;
    const r = await fetch(u, { headers: { ...H, 'x-clouddrive-st': st } });
    const txt = (await r.text()).slice(0, 260);
    console.log(host, r.status, '->', txt.replace(/\n/g, ''));
    if (r.status === 200) {
      const j = await r.clone?.() || null;
    }
  }
})();
