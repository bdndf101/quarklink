# 百度网盘「分享链接 → 提取码 → 列文件 → 转存 → 下载直链」HTTP API 调研文档

> 调研时间：2026-12。所有接口细节均取自以下**仍在活跃维护或近期实测**的开源实现源码，未凭旧记忆编造：
>
> | 项目 | 语言 | 最后更新 | 用途 |
> |---|---|---|---|
> | OpenListTeam/OpenList `drivers/baidu_netdisk` | Go | 2026-12 | 自有网盘列目录、官方 dlink（access_token）与 crack dlink 的权威实现 |
> | hmjz100/LinkSwift（网盘直链下载助手维护分支） | JS | 2026-11 | 油猴脚本，分享页 sign/sharedownload + OAuth dlink 的现行实现 |
> | skyzhao1223/baidu-pan-skill | Python | 2026-09（附 2026-09 实测博客） | verify→locals.mset→transfer→legacy PCS 下载全链路实测 |
> | hen9xin/pan-transfer-bot | Python | 2026-10 | FastAPI 服务，verify/share-list/transfer/taskquery 完整实现 |
> | Jack261108/baidu-autosave | Python | 2026-07 | GitHub Actions 定时转存，vendor BaiduPCS-Py |
> | suyi-9527/baidu（解析算法.md） | 文档 | 2026-08 | wxlist→tplconfig→sharedownload 流程笔记 |
> | yuantuo666/baiduwp-php | PHP | 2024-04 | 最经典的分享解析实现（wxlist/tplconfig/sharedownload/错误码表，2024 后未大改） |
>
> 凡未能从源码/实测文档确认的细节，均显式标注 **【未确认】**。

---

## 0. 总体架构：两条路线

百度网盘没有免费的官方开放 API（开放平台的分享/转存接口是**付费**的，见 §9.4）。社区工具全部走两条非官方路线：

- **路线 A（网页 Cookie 接口，`pan.baidu.com/api/*` 与 `pan.baidu.com/share/*`）**
  靠 `BDUSS + STOKEN` Cookie 模拟网页端。分享验证、列文件、转存**只有这条路**。
- **路线 B（OAuth access_token，`pan.baidu.com/rest/2.0/xpan/*`）**
  靠 `access_token` 调 xpan 开放接口，用于**自己网盘**列目录和拿 dlink 直链。token 通过一个公开 client_id 的 OAuth 隐式流程获取（油猴脚本生态的标准做法）。

**推荐的完整流程（与夸克工具同构）：**

```
分享链接 + 提取码
  → POST /share/verify            (拿 BDCLND cookie / randsk)
  → GET  /share/list 或 POST /share/wxlist   (列文件，拿 fs_id)
  → POST /share/transfer          (转存到自己网盘，拿 to_fs_id)
  → GET  /rest/2.0/xpan/file?method=list    (自己网盘列目录确认)
  → GET  /rest/2.0/xpan/multimedia?method=filemetas&dlink=1  (拿 dlink)
  → HEAD dlink&access_token=...   (302 → d.pcs.baidu.com/file/... 带 sign，UA: pan.baidu.com)
  → GET  302 后的最终 URL         (UA: pan.baidu.com，支持 Range 断点续传)
```

备用下载通道（不想走 OAuth 时）：legacy PCS 端点 `GET d.pcs.baidu.com/rest/2.0/pcs/file?method=download&app_id=250528&path=...`，只需 BDUSS Cookie + UA `pan.baidu.com`，2026-09 实测稳定可用（见 §7.3）。

---

## 1. 必备凭据：Cookie 清单与 bdstoken

### 1.1 Cookie

| Cookie | 必需性 | 说明 | 来源 |
|---|---|---|---|
| `BDUSS` | **必需** | 百度账号主凭据，所有接口的登录态 | 全部实现一致 |
| `STOKEN` | **必需** | 会话令牌。⚠️ 存在两份：`.pan.baidu.com` 与 `.passport.baidu.com` 域各一个，**必须取 pan 域那份**，取错则"看似已登录"的请求全部失败 | baidu-pan-skill 2026-09 实测 |
| `BAIDUID` | **必需** | 设备/访客标识，构造 `logid` 参数与风控关联 | bdpan_common.py `REQUIRED_COOKIES` |
| `BDCLND` | 分享流程必需 | 提取码验证成功后由服务端 `Set-Cookie` 下发，值即 `randsk`（URL 编码形态）。列分享文件、转存、sharedownload 都要带它 | 全部实现一致 |
| `BDUSS_BFESS` / `BAIDUID_BFESS` / `PTOKEN` / `PSTM` / `BIDUPSID` / `H_PS_PSSID` / `PSINO` / `ndut_fmt` / `PANWEB` / `PANPSC` | 建议带上 | baidu-pan-skill 实测的发送白名单（共 13 个） | bdpan_common.py `SEND_COOKIES` |
| `PTBAFDND` | **非必需** | 实测 13 个 Cookie 白名单中**不含**它仍能跑通全链路；社区所有 Cookie 提取器/白名单均未收录。属于百度主站反爬指纹类 Cookie，与 pan 接口鉴权无关。**【未确认】**其具体校验逻辑 | 消极证据：baidu-pan-skill、pan-transfer-bot、baidu-autosave 全部不发送它仍可用 |

> ⚠️ **两个实战大坑**（均来自 2026-09 实测）：
> 1. **不要把浏览器全量 Cookie（100+ 个）塞进请求头**，会直接触发 nginx `400 Request Header Or Cookie Too Large`。务必按上面的白名单过滤后再发送。
> 2. 新版 Chrome 导出的 Cookie 明文前拼了 **32 字节 SHA256(域名) 哈希前缀**，程序化解密浏览器 Cookie 库时需剥掉前 32 字节（含不可打印字符即剥离）。

### 1.2 获取 bdstoken（CSRF token，转存/建目录/分享时需要）

```
GET https://pan.baidu.com/api/gettemplatevariable?clienttype=0&app_id=250528&fields=["bdstoken","username","loginstate"]
Cookie: BDUSS=...; STOKEN=...
Referer: https://pan.baidu.com/disk/home
```

响应（errno=0 即 Cookie 有效，`loginstate` 必须为 1）：

```json
{"errno":0,"result":{"bdstoken":"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx","username":"xxx","loginstate":1}}
```

- `loginstate != 1` 或 `errno=-6` → Cookie 已失效，需重新获取。
- 所有实现（pan-transfer-bot / bdpan / LinkSwift 网页变量）一致。

curl 示例：

```bash
curl -s "https://pan.baidu.com/api/gettemplatevariable?clienttype=0&app_id=250528&fields=%5B%22bdstoken%22%5D" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy" \
  -H "Referer: https://pan.baidu.com/disk/home" \
  -H "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"
```

Python 示例：

```python
import requests

s = requests.Session()
s.headers["User-Agent"] = "Mozilla/5.0 ... Chrome/126.0.0.0 Safari/537.36"
s.headers["Referer"] = "https://pan.baidu.com/disk/home"
s.cookies.update({"BDUSS": "...", "STOKEN": "...", "BAIDUID": "..."})

r = s.get("https://pan.baidu.com/api/gettemplatevariable",
          params={"clienttype": 0, "app_id": 250528, "fields": '["bdstoken","username","loginstate"]'})
data = r.json()
assert data["errno"] == 0 and data["result"]["loginstate"] == 1
bdstoken = data["result"]["bdstoken"]
```

---

## 2. 分享链接解析：surl 提取 → verify 提取码

### 2.1 surl 规则（极易踩坑，多实现一致确认）

分享链接形如 `https://pan.baidu.com/s/1AbCdEf?pwd=xxxx`。

- **surl（去掉前导 `1` 的 22 位串）**：`/s/11PMFp...` → `surl = 1PMFp...`（去掉最前面的 `1`）。
- `share/verify` 的 `surl` 参数用**不带 1** 的 surl。
- `wxlist` 的 `shorturl` 参数**必须带前导 1**（即 `/s/` 后完整串），否则返回 `errno=2`（suyi-9527 文档 + baiduwp getListApi 实现一致）。
- `tplconfig` 的 `surl` 参数也**带前导 1**（LinkSwift 第 5092 行：`surl=1${surl}`；baiduwp 同样传完整串）。
- 老式链接 `pan.baidu.com/share/link?shareid=...&uk=...`：部分工具用 `2` 前缀 + base64(`uk&shareid`) 编码进 shorturl 位（baiduwp getSign 里有对应解码分支）。
- `?pwd=` 参数里的提取码直接可用；网页变量 `localStorage[`${surl}_pwd`]` 是油猴脚本的缓存位置。

Python 提取：

```python
import re

m = re.search(r"pan\.baidu\.com/s/1([\w-]+)", url)      # surl = 去 1
surl = m.group(1)
pwd  = re.search(r"[?&]pwd=([\w-]+)", url)
pwd  = pwd.group(1) if pwd else ""
```

### 2.2 verify 接口（POST 提取码）

**2025-2026 现行 URL/参数**（pan-transfer-bot 2026-10、bdpan 2026-09、LinkSwift 配置三源一致）：

```
POST https://pan.baidu.com/share/verify?surl={surl不带1}&t={毫秒时间戳}&channel=chunlei&web=1&clienttype=0[&app_id=250528]
Content-Type: application/x-www-form-urlencoded
Cookie: BDUSS=...; STOKEN=...; BAIDUID=...
Referer: https://pan.baidu.com/
Body: pwd={提取码}&vcode=&vcode_str=
```

- `app_id=250528` 可带可不带（LinkSwift 带，bdpan 不带，均工作）。
- `vcode` / `vcode_str` 留空；触发验证码时（见 2.4）需先走验证码流程再填。

**成功响应**（errno=0）：

```json
{"errno":0}
```

同时响应头 `Set-Cookie: BDCLND=xxxxxxxxx` —— **这就是后续所有分享操作的门票**。响应 JSON 里部分版本还带 `randsk` 字段（pan-transfer-bot 优先读它，读不到再从 Cookie 拿），`randsk` 与 `BDCLND` 是同一个值（URL 编码形态）。

curl 示例：

```bash
curl -si -X POST "https://pan.baidu.com/share/verify?surl=1PMFpXXXXXXXXXXXXXX&t=1733500000000&channel=chunlei&web=1&clienttype=0" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy; BAIDUID=zzz" \
  -H "Referer: https://pan.baidu.com/" \
  -H "Content-Type: application/x-www-form-urlencoded" \
  --data "pwd=abcd&vcode=&vcode_str="
# 关注 Set-Cookie: BDCLND=... 和响应体 {"errno":0}
```

Python 示例（Session 自动留存 BDCLND）：

```python
r = s.post("https://pan.baidu.com/share/verify",
           params={"surl": surl, "t": int(time.time() * 1000),
                   "channel": "chunlei", "web": 1, "clienttype": 0},
           data={"pwd": pwd, "vcode": "", "vcode_str": ""})
data = r.json()
assert data["errno"] == 0, f"verify failed: {data}"
randsk = data.get("randsk") or s.cookies.get("BDCLND")   # 两者同值
```

### 2.3 verify / 分享失效错误码

| errno | 含义 | 处置 |
|---|---|---|
| 0 | 提取码正确 | 继续后续流程 |
| -12 / `mispw_9` / `mispwd-9` | **提取码错误** | 让用户重输 |
| -9 | 分享失效/不存在（含"链接已被删除"） | 提示链接失效 |
| 105 / `mis_105` | 你解析的文件不存在 | 链接失效 |
| 5 | 分享不存在或提取码错误 | 同上 |
| 3 | 分享内容违规被屏蔽 | 同上 |
| 10 | 分享已过期 | 同上 |
| 116 | 分享不存在 | 同上 |
| -20 | **触发验证码** | 需走验证码流程（§2.4），或让用户浏览器打开一次该链接后重试 |
| -6 | Cookie 失效（未登录） | 重新取 Cookie |
| 9019 | 账号级风控/Cookie 状态异常 | 检查账号是否被限制、换号 |
| 8001 / 9013 | 账号被限制 | 同上 |
| "链接访问次数过多" | 同一链接短时间反复访问（>3 次）触发防御 | 换 IP / 等待 / 浏览器人机验证后重试 |

（来源：baiduwp-php `listError`/`downloadError` 错误码表 + baidu-pan-skill SKILL.md + BaiduPanFilesTransfers 社区经验，多源一致。）

### 2.4 验证码（风控）

触发 `-20` 或分享页出现验证码时：

```
GET https://pan.baidu.com/api/getvcode?prod=pan&t={random}&vcode={vcode_str}&bdstoken={bdstoken}&channel=chunlei&clienttype=0&web=1&app_id=250528
```

返回 `{"vcode":"图片内容 base64","vcode_str":"xxx"}`；用户识别后把 `vcode_input` + `vcode_str` 一并提交（老代码 sdvcrx/pan-baidu-download、tychxn/baidu-wangpan-parse 的实现仍被新项目沿用）。**服务端工程建议直接提示"请在浏览器打开一次该链接"**（bdpan 的做法），成本最低。

---

## 3. 列出分享文件

验证通过后（带着 `BDCLND` Cookie），有三种并行可用的方式。

### 3.1 方式一：`GET /share/list`（最贴近网页端，推荐）

pan-transfer-bot（2026-10）实现，双通道：

**通道 1（shorturl 模式，优先）：**

```
GET https://pan.baidu.com/share/list?shorturl={surl不带1}&root={1或0}&dir={目录路径}&page={页码}&num=100&order=name&clienttype=0&web=1&channel=chunlei&app_id=250528&sekey={urldecode后的sekey}
Cookie: 原Cookie; BDCLND={sekey}
Referer: https://pan.baidu.com/s/1{surl}
```

- 列根目录：`root=1`、`dir` 为空；列子目录：`root=0`、`dir` = 文件返回的 `path`。
- `shareid`+`uk` 通道备用（老链接）：`?shareid={shareid}&uk={uk}&dir=...&page=...&num=...`，其余参数相同。
- `sekey` query 参数是否为硬性要求与 `BDCLND` Cookie 二选一即可：**【未确认】**（pan-transfer-bot 两个都带；bdpan 只靠 BDCLND Cookie 走 wxlist/页面也能通）。

**返回字段**（errno=0）：

```json
{"errno":0,"list":[
  {"fs_id":1234567890,"path":"/file.mp4","server_filename":"file.mp4",
   "isdir":0,"size":740378697,"md5":"...","server_ctime":..., "category":1,
   "server_mtime":..., "parent_path":"/"}
]}
```

关键点：**`fs_id`（转存用）、`isdir`（0 文件 1 目录；⚠️ 根目录接口偶发返回字符串 `"0"`，需兼容）、`size`、`path`（列子目录用）、`server_filename`**。分页用 `page`/`num`（实测 `num` 最大约 1000，稳妥用 100）。

curl 示例：

```bash
curl -s "https://pan.baidu.com/share/list?shorturl=1PMFpXXXXXXXXXXXXXX&root=1&dir=&page=1&num=100&order=name&clienttype=0&web=1&channel=chunlei&app_id=250528" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy; BDCLND={randsk}" \
  -H "Referer: https://pan.baidu.com/s/11PMFpXXXXXXXXXXXXXX"
```

### 3.2 方式二：`POST /share/wxlist`（微信通道，返回信息最全）

baiduwp-php（2024）与 suyi-9527（2026-08）一致：

```
POST https://pan.baidu.com/share/wxlist?channel=weixin&version=2.2.2&clienttype=25&web=1
Content-Type: application/x-www-form-urlencoded
User-Agent: netdisk
Cookie: BDUSS=...
Referer: https://pan.baidu.com/disk/home
Body: &shorturl={带1的完整surl}&dir={目录}&root={1或0}&pwd={提取码}&page={页}&num=1000&order=time
```

- **`shorturl` 必须带前导 1**，否则 `errno=2`。
- UA 必须用 `netdisk`（suyi-9527 文档强调）。
- 一次响应同时给出：`data.list`（文件数组）、**`data.seckey`**（分享会话密钥，base64url 变体）、**`data.shareid`**、**`data.uk`**（分享者用户标识）。
- 根目录的 `list[]` 里**文件项自带 `dlink` 字段**（分享直链形态）——baiduwp 未使用该字段，其时效**【未确认】**。

**`seckey` 解码**（后续 sharedownload 的 extra.sekey 要用，baiduwp `decodeSceKey`）：

```python
seckey = seckey.replace("-", "+").replace("~", "=").replace("_", "/")   # base64url 变体 → 标准 base64
randsk = urllib.parse.quote(seckey)
```

Python 示例：

```python
r = s.post("https://pan.baidu.com/share/wxlist",
           params={"channel": "weixin", "version": "2.2.2", "clienttype": 25, "web": 1},
           data=f"&shorturl=1{surl}&dir=&root=1&pwd={pwd}&page=1&num=1000&order=time",
           headers={"User-Agent": "netdisk", "Referer": "https://pan.baidu.com/disk/home"})
d = r.json()["data"]
files, seckey, shareid, uk = d["list"], d["seckey"], d["shareid"], d["uk"]
```

### 3.3 方式三：分享页 `locals.mset` 内嵌 JSON（最简单，不依赖列表接口）

verify 之后直接 `GET https://pan.baidu.com/s/1{surl}`，页面 HTML 里有一段：

```html
locals.mset({ ... "shareid":..., "share_uk":..., "linkusername":...,
  "file_list":[{"fs_id":...,"server_filename":...,"path":...,"size":...,
                "isdir":...,"md5":...,"duration":...}], "expiredType":... });
```

一次拿全 `shareid`、`share_uk`（即 uk）、完整 `file_list`（bdpan `parse_locals_mset` 正则 `locals\.mset\((\{.*?\})\);`）。适合"只列根目录"的场景；深层子目录仍需回到方式一/二。
浏览器油猴侧对应变量：`locals.share_uk.value`、`locals.shareid.value`、`locals.bdstoken.value`、`window.jsToken`、`window.currentSekey`（LinkSwift `getShareData`）。

> `shareid` / `uk` 从哪来：**wxlist 的 `data.shareid`/`data.uk`、分享页 `locals.mset` 的 `shareid`/`share_uk`** 两个入口，二选一即可。

---

## 4. 转存到自己网盘

### 4.1 建目标目录（可选，目录不存在时）

```
POST https://pan.baidu.com/api/create?a=commit&bdstoken={bdstoken}&channel=chunlei&web=1&clienttype=0[&app_id=250528]
Content-Type: application/x-www-form-urlencoded
Cookie: BDUSS=...; STOKEN=...
Body: path={目标目录如 /来自分享}&isdir=1&size=0&block_list=[]&uploadid=&rtype=0
```

- `errno=0` 成功；`errno=-8` 目录已存在（视为成功）。
- `rtype=0` 严格禁止百度自动生成 `_20261012_020150` 时间戳副本（pan-transfer-bot 注释）。

### 4.2 转存接口

**2025-2026 现行参数**（pan-transfer-bot 2026-10、bdpan 2026-09 两实现一致，参数名以 `fsidlist` 为准）：

```
POST https://pan.baidu.com/share/transfer?shareid={shareid}&from={uk}&bdstoken={bdstoken}&ondup=newcopy&async=1&channel=chunlei&web=1&clienttype=0&app_id=250528[&surl={surl不带1}][&sekey={urldecode后的sekey}]
Content-Type: application/x-www-form-urlencoded
Cookie: 原Cookie; BDCLND={randsk}        ← sekey 就是 BDCLND/randsk 这个 cookie 的值
Referer: https://pan.baidu.com/s/1{surl}
Body: fsidlist=["fs_id1","fs_id2"]（JSON 数组字符串）&path={目标目录}
```

- `shareid` ← 列文件阶段拿到；`from` ← **uk**（分享者 id，注意是 `from=uk`，别写成 from=shareid）。
- `bdstoken` ← §1.2 的 `gettemplatevariable`。
- `sekey`：**值 = BDCLND cookie（= verify 返回的 randsk）**，使用前先 `urldecode`。放在 query 和/或 form body 均有实现（pan-transfer-bot 两处都放；bdpan 完全不放、纯靠 BDCLND Cookie——**纯 Cookie 方案已被 2026-09 实测验证可用**，sekey 参数为冗余保险）。
- `ondup`：`newcopy` 重命名副本 / `overwrite` 覆盖 / `fail` 报错 / `skip`。
- `async`：`2` 同步返回；`1` 返回 `taskid` 需轮询（见 4.3）。
- 单次 `fsidlist` 上限见 §6.2（非会员 500 个文件）。

**成功响应**：

```json
{"errno":0,
 "extra":{"list":[{"from_fs_id":111,"to":"/目标目录/文件名","to_fs_id":22222222}]},
 "info":[{...文件信息...}],
 "taskid":"..."}        // async=1 时才有 taskid
```

`extra.list[].to_fs_id` 即转存进自己网盘后的新 fs_id（后续拿直链用它）。

curl 示例：

```bash
curl -s -X POST "https://pan.baidu.com/share/transfer?shareid=123456789&from=987654321&bdstoken=xxx&ondup=newcopy&async=2&channel=chunlei&web=1&clienttype=0&app_id=250528" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy; BDCLND={randsk}" \
  -H "Referer: https://pan.baidu.com/s/11PMFpXXXXXXXXXXXXXX" \
  -H "Content-Type: application/x-www-form-urlencoded" \
  --data-urlencode 'fsidlist=["1234567890","9876543210"]' \
  --data-urlencode 'path=/来自：分享'
```

Python 示例：

```python
import json, urllib.parse

def transfer(shareid, uk, fs_ids, dest, randsk, bdstoken):
    params = {"shareid": shareid, "from": uk, "bdstoken": bdstoken,
              "ondup": "newcopy", "async": "1",
              "channel": "chunlei", "web": "1", "clienttype": "0", "app_id": "250528"}
    r = s.post("https://pan.baidu.com/share/transfer",
               params=params,
               data={"fsidlist": json.dumps(fs_ids), "path": dest},
               headers={"Referer": f"https://pan.baidu.com/s/1{surl}"})
    d = r.json()
    assert d["errno"] == 0, f"transfer failed: {d}"
    to_ids = [x["to_fs_id"] for x in d.get("extra", {}).get("list", [])]
    if not to_ids and d.get("taskid"):          # 异步任务 → 轮询
        to_ids = wait_task(d["taskid"], bdstoken)
    return to_ids

def wait_task(taskid, bdstoken, tries=15, interval=1.0):
    for _ in range(tries):
        r = s.get("https://pan.baidu.com/share/taskquery",
                  params={"taskid": str(taskid), "bdstoken": bdstoken,
                          "channel": "chunlei", "web": "1", "clienttype": "0", "app_id": "250528"})
        d = r.json()
        if d.get("status") == "success" or (d.get("errno") == 0 and d.get("task_errno") == 0):
            return [x["to_fs_id"] for x in d.get("extra", {}).get("list", [])]
        if d.get("task_errno"):
            raise RuntimeError(f"task failed: {d}")
        time.sleep(interval)
    return []
```

（taskquery 实现来自 pan-transfer-bot `_wait_for_task`。）

### 4.3 转存错误码

| errno | 含义 | 处置 |
|---|---|---|
| 0 | 成功 | — |
| 12 | **转存文件数超限**（单次 fsidlist 文件数超过账号档位上限，非会员 500） | 拆分分批转存（进子目录逐批），或提示开会员 |
| -8 / 4 | 目标目录已有同名文件 | 换 `ondup=newcopy` 或先清理 |
| -6 | 未登录 / Cookie 失效 | 重新取 Cookie |
| 2 / -7 | 参数错误（shareid/from/fsidlist 格式） | 检查 fsidlist 必须是 JSON 数组字符串 |
| -33 | 目标目录不存在 | 先 `api/create` 建目录 |
| 200025 | 分享凭证校验失败（BDCLND/sekey 问题） | 重新走 verify 拿新 BDCLND 再试；pan-transfer-bot 的备用重试是去掉 query 里的 sekey、仅靠 Cookie + form sekey |
| 105 | 分享失效 | 同 §2.3 |
| -20 | 触发验证码 | 同 §2.4 |
| -9 | 链接失效/文件被删 | 提示用户 |

> 百度网盘**开放平台（union）**另有一套付费的 `POST /rest/2.0/xdrive/share/transfer`（access_token + short_url + fsid_list + to_path + spwd，异步任务 2026-09 官方文档仍在更新，错误码 13001~13073：13003 提取码错、13010 分享文件找不到、13072 普通用户转存数量上限、13073 会员转存数量上限等）。那是**付费接口**，非会员 Web 工具不建议走，此处仅备查。

---

## 5. 列自己网盘文件（转存确认 / 定位文件）

### 5.1 网页 Cookie 通道（与转存同体系）

```
GET https://pan.baidu.com/api/list?dir={目录}&bdstoken={bdstoken}&order=name&start={偏移}&num=100&clienttype=0&web=1&app_id=250528
Cookie: BDUSS=...; STOKEN=...
```

- 分页用 `start`/`num`（不是 page）。返回 `errno=0` + `list[]`，字段同分享列表（`fs_id`/`isdir`/`size`/`path`/`server_filename`/`md5`…）。
- bdpan `list_dir` 的翻页写法：`start += len(page)`，页满则继续。

### 5.2 OAuth xpan 通道（拿 fs_id 后转直链前常用）

```
GET https://pan.baidu.com/rest/2.0/xpan/file?method=list&dir={目录}&web=web&order=name&start=0&limit=1000&access_token={token}
```

OpenList `getFiles` 同款（limit=1000 起步翻页），返回 `list[]` 含 `fs_id`、`isdir`、`size`、`path`、`server_filename`、`category` 等。

curl 示例：

```bash
curl -s "https://pan.baidu.com/api/list?dir=%2F来自：分享&order=name&start=0&num=100&clienttype=0&web=1&app_id=250528" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy"
```

---

## 6. 下载直链（dlink）获取

### 6.1 方式一【推荐】：官方 OAuth `xpan/multimedia?method=filemetas` + 302

这是 OpenList（默认模式）与 LinkSwift（2026-11 仍在用）的现行实现，**自己网盘的文件走这条**。

**第 1 步：拿 access_token（OAuth 隐式流程，浏览器跳一次）**

```
浏览器打开：
https://openapi.baidu.com/oauth/2.0/authorize?response_type=token&scope=basic,netdisk&client_id=omiOnr2tYnN9vSyDErcVFWpPU2mZA7YO&redirect_uri=oob&confirm_login=0
```

- `client_id=omiOnr2tYnN9vSyDErcVFWpPU2mZA7YO` 是油小猴/LinkSwift 生态公开使用的客户端 ID（带登录态打开即可）。
- 登录百度后从跳转 URL `...#access_token=xxx&expires_in=2592000` 里取 token（约 30 天有效）。
- 该公开 client_id 无 secret，**无法走标准 refresh_token**；过期就重新跳一次 authorize 页（LinkSwift 的做法：errno 9019/111 时清掉本地 token 重授权）。若自建开放平台应用（AppKey/SecretKey），可走 `https://openapi.baidu.com/oauth/2.0/token?grant_type=refresh_token&refresh_token=...&client_id=...&client_secret=...` 刷新（OpenList `_refreshToken` 实现）。

**第 2 步：拿 dlink**

```
GET https://pan.baidu.com/rest/2.0/xpan/multimedia?method=filemetas&fsids=["{fs_id}"]&dlink=1&access_token={token}
```

返回（OpenList `DownloadResp`）：

```json
{"errno":0,"list":[{"dlink":"https://d.pcs.baidu.com/file/xxx?fid=...&...","fs_id":...,
  "size":...,"path":"...","server_filename":"...","md5":"..."}]}
```

- `fsids` 是 JSON 数组字符串，可批量（LinkSwift 按 50~100 个一批）。
- **文件过大时**（分享场景 >~20GB / 网盘场景阈值类似）会返回错误提示"此文件过大，需要保存到网盘后于网盘中下载"（LinkSwift 的提示文案）。

**第 3 步：dlink 追加 access_token → HEAD 拿 302 Location**

```
HEAD https://d.pcs.baidu.com/file/xxx?fid=...&access_token={token}
User-Agent: pan.baidu.com          ← 关键
(禁止自动跟随重定向)
```

响应 `302`，`Location` 头即最终直链（形如 `https://d.pcs.baidu.com/file/458a09d08pdf...?fid=...&sign=FDtAER-DCb740...&expires=8h&chkbd=0&...`，**自带 sign 参数，无需自己构造**）。

**第 4 步：GET 下载**

```
GET {Location}
User-Agent: pan.baidu.com
Range: bytes=0-1048575        (可选，支持断点分块)
```

OpenList 实现细节（`linkOfficial`）：`u = dlink + "&access_token=" + token`；HEAD 用 UA `pan.baidu.com`；取 `Location` 作为最终 URL；**Expiration 按 1 小时处理**（保守值；URL 里 `expires=8h` 字样为 8 小时，社区口径也是 dlink 约 8h 有效，见 §7.5 分享 dlink）。两种说法并存，按 1h 用最稳。

curl 全流程示例：

```bash
# 1. 拿 dlink
curl -s "https://pan.baidu.com/rest/2.0/xpan/multimedia?method=filemetas&fsids=%5B%2222222222%22%5D&dlink=1&access_token=24.xxx" 
# 2. HEAD 拿真实直链
curl -sI "https://d.pcs.baidu.com/file/xxxx?fid=xx&yyy&access_token=24.xxx" -H "User-Agent: pan.baidu.com"
# 3. 下载（可断点）
curl -L -o file.bin -H "User-Agent: pan.baidu.com" "https://d.pcs.baidu.com/file/458a09d08pdf...?fid=...&sign=FDtAER-...&expires=8h&chkbd=0"
```

Python 示例：

```python
def get_dlink(fs_id, access_token):
    r = requests.get("https://pan.baidu.com/rest/2.0/xpan/multimedia",
                     params={"method": "filemetas", "fsids": f'["{fs_id}"]',
                             "dlink": "1", "access_token": access_token})
    d = r.json()
    assert d["errno"] == 0, d
    return d["list"][0]["dlink"]

def resolve_real(dlink, access_token):
    r = requests.head(dlink + "&access_token=" + access_token,
                      headers={"User-Agent": "pan.baidu.com"},
                      allow_redirects=False)
    return r.headers["Location"]          # 302 → 最终直链

# 下载
requests.get(real_url, headers={"User-Agent": "pan.baidu.com"},
             stream=True)
```

### 6.2 dlink 下载 UA 总结

| UA | 用途 | 来源 |
|---|---|---|
| `pan.baidu.com` | **xpan 官方 dlink 下载（access_token 流程）、legacy PCS 端点下载**。普通浏览器 UA 直下 >50MB 文件会 403，必须用这个 | OpenList `linkOfficial`、LinkSwift `ua.downloadLink`、baidu-pan-skill |
| `netdisk` | 客户端伪装 UA：`wxlist` 列表必须；OpenList crack 模式（`api/filemetas?origin=dlna`）下载用（可自定义 `CustomCrackUA`，默认 netdisk） | baiduwp、OpenList |
| `netdisk;pan.baidu.com` | `tplconfig` 获取 sign 时必须（suyi-9527 文档） | suyi-9527、baiduwp `getSign` |
| `LogStatistic` | 分享 dlink → HEAD 取真实直链（SVIP 满速历史方案，baiduwp 现行） | baiduwp `download()` |

### 6.3 方式二：legacy PCS 端点（免 OAuth，Cookie 直接下）

**2026-09 实测为"普通 Cookie 会话唯一稳定可用的下载通道"**（baidu-pan-skill / CSDN 逆向实录）：

```
GET https://d.pcs.baidu.com/rest/2.0/pcs/file?method=download&app_id=250528&path={urlencode(网盘内绝对路径)}
User-Agent: pan.baidu.com
Cookie: BDUSS=...;（白名单 Cookie）
Range: bytes=0-1048575     ← 原生支持 Range/206 Partial Content
```

- 直接返回文件流（200/206），**不需要**先拿 dlink、不需要 access_token。
- 请求过快偶发 403 + `31045`（认证后端瞬时抽风），重试即可；持续 403/`31045`/`31064`/`31066` = 凭据失效。
- 单连接实测：`Range: bytes=0-0` 探大小（读 `Content-Range` 的总数）。

curl 示例：

```bash
curl -L -o "文件.mov" \
  -H "User-Agent: pan.baidu.com" \
  -H "Cookie: BDUSS=xxx; STOKEN=yyy; BAIDUID=zzz" \
  "https://d.pcs.baidu.com/rest/2.0/pcs/file?method=download&app_id=250528&path=%2F%E5%A4%87%E4%BB%BD%E4%B8%AD%E8%BD%AC%2F%E6%96%87%E4%BB%B6.mov"
```

### 6.4 方式三（OpenList crack 模式）：`api/filemetas` DLNA 变体

OpenList `linkCrack`（非默认，可作备选）：

```
GET https://pan.baidu.com/api/filemetas?target=["{文件绝对路径}"]&dlink=1&web=5&origin=dlna
Cookie: BDUSS=...
→ 响应 info[0].dlink，下载时 UA 用 netdisk（可配 CustomCrackUA）
```

⚠️ 与下文 §8.1 的"普通 `api/filemetas?dlink=1` 已死（31362）"并不矛盾：死的是**无 origin=dlna 的纯 Web 形态**；OpenList 以 `web=5&origin=dlna` + netdisk UA 维持着 crack 通道，但其可靠性不及官方 token 通道（OpenList 把它列为可选项，默认 official）。**【未确认】**该通道 2026 年末的实际存活率，建议只作降级备选。视频专用变体 `GET /api/mediainfo?type=VideoURL&path=...&fs_id=...&origin=dlna` 同理（OpenList `linkCrackVideo`）。

### 6.5 方式四：分享直链（不转存直接下）

转存不是必须的——分享文件本身也能拿 dlink（baiduwp-php / suyi-9527 / LinkSwift 三源一致）：

```
第 1 步 sign：GET https://pan.baidu.com/share/tplconfig?surl={带1的surl}&fields=sign,timestamp&channel=chunlei&web=1&app_id=250528&clienttype=0[&view_mode=1][&bdstoken=...&logid={base64(BAIDUID)}]
  UA: netdisk;pan.baidu.com        ← 必须
  → data.sign（40 位 hex）、data.timestamp（秒）。约 5 分钟有效。

第 2 步 dlink：POST https://pan.baidu.com/api/sharedownload?app_id=250528&channel=chunlei&clienttype=12&sign={sign}&timestamp={timestamp}&web=1[&bdstoken=...&logid=...&jsToken=...]
  Content-Type: application/x-www-form-urlencoded
  Body:
    encrypt=0
    &extra={"sekey":"{urldecode后的randsk}"}     ← randsk = BDCLND cookie 值
    &fid_list=[{fs_id}]
    &primaryid={shareid}
    &uk={uk}
    &product=share&type=nolimit
  → list[0].dlink
```

- **不传 extra.sekey 会得到 errno=118（没有下载权限）**（baiduwp 注释原文）。
- dlink 直接 HEAD（UA `LogStatistic` + BDUSS Cookie）→ 302 Location 真实直链；**dlink 本身约 8 小时有效**（baiduwp 注释原文："dlink 有效期为8小时"）。
- LinkSwift 额外在 query 传了 `jsToken`（页面 `window.jsToken`）；bdpan/baiduwp 不传也能工作 → jsToken 非硬性要求，**【未确认】**是否影响风控阈值。
- 大文件此路会报"此文件过大，需要保存到网盘后于网盘中下载"——超大文件仍需转存。
- sharedownload 错误码：`112`（sign/timestamp 超时，重新 getSign）、`-20` 验证码、`118` sekey 缺失/错、`-9` 文件不存在、`116` 分享不存在、`110` 服务器错误（服务器 IP 被百度封）、`121` 文件过多、`-6` 未登录、`2` 失败、`113` 参数错误（baiduwp `downloadError` 全表）。

---

## 7. 限速与绕过（2025-2026 实测口径）

### 7.1 非会员限速

- **账号级聚合限速 ~50 KB/s**（41–53 KB/s 实测区间），不是"每连接限速"。
- 并发实验（2026-09 实测）：4 连接 46 KB/s、8 连接 53 KB/s、16 连接 53 KB/s —— **多线程/多连接总量不变，只会互相挤压**。别做并发下载，做"杀不死的断点续传"（4MB 分块 + Range + resume ledger）。
- 多 GB 任务按小时规划（1.4GB ≈ 8h），给用户报 ETA 时按实测聚合速率算。
- 唯一实质提速是 **SVIP 账号**。
- "当日下载量过大"会触发账号级风控：速度归零，隔天恢复。

### 7.2 UA 对限速的影响

- 普通浏览器 UA：>50MB 文件直接 403（无法用于下载，仅适合调 API）。
- `pan.baidu.com` UA：legacy PCS / 官方 dlink 的**准入条件**（不是提速手段，非会员仍 ~50KB/s）。
- `netdisk` UA：OpenList crack 通道的准入条件；社区历史上有"netdisk UA 可享客户端限速策略"的说法，但 2026 实测口径是**限速按账号不按 UA**。**【未确认】**netdisk UA 是否在部分 CDN 节点上仍能触发客户端档位限速策略。
- SVIP 账号 + `LogStatistic`/`pan.baidu.com` UA：满速。SVIP 被限速的判据（baiduwp）：真实直链 URL 里出现 `qdall01` 或缺少 `tsl=0` → 该 SVIP 号已被限速。

### 7.3 Range/断点续传

- legacy PCS 端点与最终 dlink 直链都支持 `Range: bytes=a-b` → `206 Partial Content`。
- 每块校验 `Content-Range` 与请求窗口一致（CDN 偶发回错片）。
- 直链过期（1h 保守）后重新走 §6.1 第 2~3 步刷新 Location，分块账本可继续。

### 7.4 校验坑：md5 字段不是内容哈希

列表/转存响应里的 `md5`（大文件分片存储时）是**百度对象存储 key**（会出现在 dlink URL 路径里），不是内容 MD5。秒传小文件时两者恰好一致。下载校验用：精确字节数 + 容器结构（ISO-BMFF/QuickTime atom 平铺）+ 时长交叉（分享元数据里有 `duration`）。

---

## 8. 2025-2026 反爬变化 / 已死接口

### 8.1 已死或半死的接口

| 接口 | 状态 | 证据 |
|---|---|---|
| `api/filemetas?dlink=1`（纯 Web Cookie 形态）拿 dlink | **死**。下载必报 `{"error_code":31362,"error_msg":"sign error"}`；先请求一次拿 `PANPSC` Cookie 再回传也无效 | baidu-pan-skill 2026-09 实测 |
| 转存秒传链接（errno 31500） | **死**（2023 年起），新版批量工具已剔除该功能 | BaiduPanFilesTransfers 更新日志 |
| `api/filemanager?opera=delete` 删除接口 | **风控闸门**：返回 `errno 132` + authwidget 验证，自动化删除走不通，让用户手动删 | baidu-pan-skill 2026-09 实测 |
| 老 Cookie（2023-09-20 之前导出的） | **失效**（百度 2023-09-20 调整 Cookie 体系），需重新获取 | BaiduPanFilesTransfers Issue |
| NAS 厂商"分享直下"通道（如极空间 `/znetdisk/*`） | 服务端强制会员（code 15），非会员 `file/download` 任务 0 B/s 卡死 | baidu-pan-skill 支线实测 |

### 8.2 新增/收紧的防护

1. **Cookie 请求头体积**：全量 Cookie 上头 → nginx `400 Request Header Or Cookie Too Large`。必须白名单过滤（§1.1 的 13 个）。
2. **STOKEN 双域**：`.pan.baidu.com` 与 `.passport.baidu.com` 各存一份，取错域全部接口差口气。
3. **Chrome Cookie 加密**：明文前 32 字节 SHA256(域名) 哈希前缀（程序化提取需剥离）。
4. **转存数量上限**：非会员单次 500 个文件（2022-08 从 1000 降档；errno 12）、会员 3000、SVIP 50000（2025-2026 社区口径一致，官方未成文）。
5. **IP 层封锁**：连续转存 ~1000 个链接触发 IP 封锁，网页端也报"数据错误，请稍后重试"（BaiduPanFilesTransfers 实测）。
6. **单链接访问频控**：同一分享链接短时间访问 >3 次即触发验证码（"链接访问次数过多"）。
7. **删除风控**：见 8.1。
8. **jsToken**：新版分享页暴露 `window.jsToken`，LinkSwift 把它作为 `sharedownload` 的附加 query 参数传递；属"跟着网页端走最稳"的冗余参数，非硬性。**【未确认】**服务端是否真的校验。
9. **`/rest/2.0/xapi` 结构**：OpenList 驱动代码未使用任何 xapi 端点，社区项目也没有依赖它的案例 → xapi 系结构未见公开使用。**【未确认】**其存在与用途。
10. **固定参数组**：`channel=chunlei&web=1&clienttype=0&app_id=250528` 已成网页端 API 的"标配四件套"（app_id=250528 = 网页版网盘应用 id）；缺 `channel`/`clienttype` 在部分接口会直接报参数错误。

### 8.3 老接口存活名单（2025-2026 仍可用，多源交叉验证）

| 接口 | 状态 |
|---|---|
| `share/verify` | ✅（pan-transfer-bot 2026-10 / bdpan 2026-09 / LinkSwift 2026-11） |
| `share/list`、`share/wxlist` | ✅ |
| `share/transfer`、`share/taskquery` | ✅ |
| `share/tplconfig`（getSign） | ✅（LinkSwift 2026-11 仍在用） |
| `api/sharedownload` | ✅（分享直链） |
| `api/gettemplatevariable`（bdstoken） | ✅ |
| `api/list`、`api/create` | ✅ |
| `rest/2.0/xpan/file?method=list` | ✅（OpenList 默认） |
| `rest/2.0/xpan/multimedia?method=filemetas&dlink=1`（access_token） | ✅（OpenList 官方模式 / LinkSwift） |
| `d.pcs.baidu.com/rest/2.0/pcs/file?method=download`（legacy PCS） | ✅（2026-09 实测唯一稳定 Cookie 下载通道） |
| `share/set`（创建分享） | ✅（pan-transfer-bot：`schannel=4` + 4 位 `pwd` + `period`） |

---

## 9. 备用/补充说明

### 9.1 创建分享（工具需要"重新分享"时）

```
POST https://pan.baidu.com/share/set?channel=chunlei&web=1&clienttype=0&app_id=250528&bdstoken={bdstoken}
Body: fid_list=["fs_id"]&schannel=4&channel_list=[]&period={0永久/1/7/30天}&pwd={4位提取码}
→ {"errno":0,"link":"https://pan.baidu.com/s/1xxx","shareid":...,"shorturl":"1xxx","pwd":...}
```

（pan-transfer-bot `create_share` 实现。提取码必须 4 位，建议从 `23456789abcdefghjkmnpqrstuvwxyz` 生成避免混淆字符。）

### 9.2 短链/中转链接解析

分享短链（`https://pan.baidu.com/s/xxx` 是标准形态；外部中转短链）用 `httpx.AsyncClient(follow_redirects=True)` 跟 301/302，最终不是 pan 域名时在 HTML 里正则再搜一遍 `pan.baidu.com/s/` 链接（pan-transfer-bot `link_parser.py` 的做法）。

### 9.3 引用项目清单（可靠性评级）

| 项目 | 可靠性 | 说明 |
|---|---|---|
| **skyzhao1223/baidu-pan-skill** | ★★★★★ | 2026-09 全链路实测（附 CSDN 逆向实录），含限速并发实验、错误码实测、Cookie 白名单 |
| **hmjz100/LinkSwift** | ★★★★★ | 2026-11 仍在更新的直链油猴脚本，分享 sign/sharedownload + OAuth dlink 现行参数 |
| **hen9xin/pan-transfer-bot** | ★★★★☆ | 2026-10 更新的 FastAPI 转存服务，verify/list/transfer/taskquery/create_share 全套可抄 |
| **OpenListTeam/OpenList** | ★★★★☆ | 权威 xpan 驱动（列目录/官方 dlink/crack dlink），但**不含**分享转存链路 |
| **yuantuo666/baiduwp-php** | ★★★☆☆ | 最经典分享直链实现与错误码表，2024-04 后未更新（流程仍被 2026 项目沿用） |
| **Jack261108/baidu-autosave** | ★★★☆☆ | 2026-07 更新，GitHub Actions 定时转存（vendor BaiduPCS-Py） |
| **suyi-9527/baidu** | ★★★☆☆ | 2026-08 的 wxlist→tplconfig→sharedownload 算法笔记，与 baiduwp/LinkSwift 互证 |

### 9.4 官方付费通道（合规备选）

百度网盘开放平台（pan.baidu.com/union）2026-09 仍在更新文档：分享验证（返回加密 `spwd`）、分享文件信息、分享转存（`/rest/2.0/xdrive/share/transfer`，OAuth access_token + short_url + fsid_list + to_path + spwd，异步任务制，错误码 13001~13073）。**需付费购买"文件分享服务"权限**，Web 工具接入成本高，仅当要走合规路线时考虑。

---

## 10. 未确认项汇总（共 8 项）

| # | 未确认内容 | 现有证据倾向 |
|---|---|---|
| 1 | `PTBAFDND` Cookie 的作用与校验逻辑 | 消极证据：所有 2026 年可用实现的白名单均不含它，全链路仍通 → 判定非必需 |
| 2 | `jsToken` 是否为 `sharedownload` 硬性参数 | LinkSwift 传、baiduwp/bdpan 不传均能工作 → 非硬性；是否影响风控阈值未知 |
| 3 | `share/list` 的 `sekey` query 参数是否必需（vs 仅靠 BDCLND Cookie） | 两种实现并存且都能工作 → 二选一即可，冗余最稳 |
| 4 | `wxlist` 根目录 `list[].dlink` 字段的时效 | baiduwp 拿到但未使用，无实测口径 |
| 5 | OpenList crack 模式（`api/filemetas?web=5&origin=dlna` + UA netdisk）2026 年末实际存活率 | 代码在维护，但默认模式是 official；与"纯 web 形态已死 (31362)"的边界关系靠 `origin=dlna` 区分 |
| 6 | dlink 精确时效 1h vs 8h | URL 带 `expires=8h`、baiduwp 注释 8h；OpenList 保守按 1h 刷新 → 工程按 1h 最稳 |
| 7 | `netdisk` UA 是否在部分 CDN 节点触发客户端档位限速（历史"绕限速"说法） | 2026 实测口径"限速按账号不按 UA"，但无对 netdisk UA 的对照实验 |
| 8 | `/rest/2.0/xapi` 结构是否存在公开可用端点 | 无任何调研对象使用它 |

> 注：`转存单次上限 500/3000/50000` 与 `errno 12` 的对应关系为多来源社区口径（批量转存工具日志 + 2025-2026 教程一致），官方无成文文档，严格说属"高置信社区共识"而非"源码确认"。

---

## 11. 推荐落地实现顺序（给 QuarkLink 的集成建议）

1. **转存链路**（路线 A）：抄 hen9xin/pan-transfer-bot 的 `services/baidu.py`（verify → share/list → transfer → taskquery → api/list），它就是为 Web 工具写的，2026-10 在跑。
2. **直链链路**：优先 OAuth access_token + `xpan/multimedia` + 302（抄 OpenList `linkOfficial` / LinkSwift）；用户不想跳 OAuth 时降级 legacy PCS（抄 bdpan_download.py，纯 Cookie + Range 断点续传）。
3. **Cookie 输入**：让用户粘贴 BDUSS/STOKEN/BAIDUID 三个 + 登录态浏览器整段 Cookie 皆可，发送前按 §1.1 白名单过滤。
4. **速率预期**：非会员 ~50KB/s 账号级聚合，UI 上按此报 ETA，别做并发下载。
