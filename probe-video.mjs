const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/126.0.0.0';
const H = { 'Referer': 'https://pan.quark.cn/', 'User-Agent': UA, 'Content-Type': 'application/json' };

async function token(pwd) {
  const t = await (await fetch(`https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc`, {
    method: 'POST', headers: H, body: JSON.stringify({ pwd_id: pwd, passcode: '' })
  })).json();
  return t.data.stoken;
}
async function detail(pwd, st, pdir) {
  const stE = encodeURIComponent(st);
  const d = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=${pwd}&stoken=${stE}&pdir_fid=${pdir}&_page=1&_size=100&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
    { headers: H })).json();
  return d.data.list || [];
}

(async () => {
  const pwd = '8e034440166a';
  const st = await token(pwd);
  console.log('guest stoken ok');
  let list = await detail(pwd, st, '0');
  /* 下钻找视频文件 */
  let video = null, pdir = '0', trail = [];
  for (let depth = 0; depth < 4 && !video; depth++) {
    for (const f of list) {
      if (f.file && (f.category === 2 || /mp4|mkv|ts$/i.test(f.file_name))) { video = f; break; }
    }
    if (video) break;
    const sub = list.find(f => !f.file);
    if (!sub) break;
    trail.push(sub.file_name);
    list = await detail(pwd, st, sub.fid);
  }
  if (!video) { console.log('no video found, items:', list.length); return; }
  console.log('video:', video.file_name, video.size, 'sft:', video.share_fid_token);

  const stE = encodeURIComponent(st);
  const sftE = encodeURIComponent(video.share_fid_token);
  const u = `https://drive-h.quark.cn/1/clouddrive/share/sharepage/video_preview?pr=ucpro&fr=h5&pwd_id=${pwd}&stoken=${stE}&fid=${video.fid}&fid_token=${sftE}&_fetch_banner=0&_fetch_share=0&__dt=${Date.now()}&__t=${Date.now()}`;
  const r = await fetch(u, { headers: { ...H, 'x-clouddrive-st': st } });
  const j = await r.json();
  console.log('video_preview:', r.status, JSON.stringify(j).slice(0, 1200));
})();
