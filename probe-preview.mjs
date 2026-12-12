const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/126.0.0.0';
const H = { 'Referer': 'https://pan.quark.cn/', 'User-Agent': UA };

(async () => {
  const t = await (await fetch('https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc', {
    method: 'POST', headers: { ...H, 'Content-Type': 'application/json' },
    body: JSON.stringify({ pwd_id: 'd95a80dd50dc', passcode: '' })
  })).json();
  const st = encodeURIComponent(t.data.stoken);
  /* 子目录文件 */
  const d = await (await fetch(
    `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=d95a80dd50dc&stoken=${st}&pdir_fid=b88ed8c0136c4c959e5c7f4468fca679&_page=1&_size=50&_fetch_banner=0&_fetch_share=0&_fetch_total=1&_sort=file_type:asc,file_name:asc`,
    { headers: H })).json();
  const f = d.data.list.find(x => x.file);
  console.log('file item keys:', Object.keys(f).join(', '));
  console.log('fid:', f.fid);
  console.log('share_fid_token:', f.share_fid_token);

  /* preview 完整参数 */
  const sft = f.share_fid_token || '';
  const sftE = encodeURIComponent(sft);
  const u = `https://drive-pc.quark.cn/1/clouddrive/share/sharepage/preview?pr=ucpro&fr=pc&pwd_id=d95a80dd50dc&stoken=${st}&fid_list=${f.fid}&fid_token_list=${sftE}&_fetch_banner=0&_fetch_share=0&__dt=${Date.now()}&__t=${Date.now()}`;
  const r = await fetch(u, { headers: H });
  const txt = (await r.text()).slice(0, 900);
  console.log('preview:', r.status, '->', txt.replace(/\n/g, ''));
})();
