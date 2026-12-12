# 夸克网盘分享链接转下载直链 — HTTP API 调研文档

> 调研日期:2026-11-22
> 调研方式:提取以下开源项目源码中的真实 API 实现(无官方文档,夸克官方未公开 API,以下全部来自社区逆向实践,可能随夸克前端改版失效):
>
> | 来源 | 语言 | 用途 |
> |---|---|---|
> | [Cp0204/quark-auto-save](https://github.com/Cp0204/quark-auto-save)(star 数最高的转存项目) | Python | 转存/任务/删除/建目录主流程 |
> | [Fanxiaoyao66/quark-tracker](https://github.com/Fanxiaoyao66/quark-tracker) 的 `src/qsync_api.py`、`src/quark_sync.py` | Python | 转存后下载、直链 Cookie 校验 |
> | [lirichu008-afk/astrbot_plugin_quark_gopeed](https://github.com/lirichu008-afk/astrbot_plugin_quark_gopeed) 的 `quark_client.py` | Python(httpx) | 分享→直链完整编排、错误分类、412 问题 |
> | [OpenListTeam/OpenList](https://github.com/OpenListTeam/OpenList) 的 `drivers/quark_uc/` | Go | __puus 刷新机制、文件对象结构、下载头 |
> | [dx-y/linkswift-enhanced](https://github.com/dx-y/linkswift-enhanced)(油猴脚本) | JS | 分享页直链(免转存)、错误码 31001/23018 |
> | [Pearsoon/quark](https://github.com/Pearsoon/quark)(quark-auto-save 的早期原型) | Python | 最简转存+再分享流程 |
> | 腾讯云开发者社区《夸克网盘文件上传、转存、批量分享接口代码》 | Python | drive-h 域名、task_sync 同步模式、tq_gap |
> | quark-auto-save issues #51 / #47 / #160 / #184 | — | 提取码参数变更、Aria2 403、nonsupport func、code 400 文件不存在 |

---

## 0. 总览:完整调用流程

```
分享链接 https://pan.quark.cn/s/xxxx (?pwd=提取码)
   │
   ├─① POST share/sharepage/token    (pwd_id + passcode → stoken)
   ├─② GET  share/sharepage/detail   (stoken → 文件列表 fid / share_fid_token)
   ├─③ POST share/sharepage/save     (fid_list + fid_token_list → task_id)
   ├─④ GET  task                     (轮询 task_id → save_as_top_fids = 新文件 fid)
   ├─⑤ POST file/download            (新 fid → download_url 直链)
   │
   └─(辅助)POST file(建临时目录)/ file/delete(清理)/ file/sort(列目录)
```

**核心限制:夸克分享链接无法直接获取本账号可用的下载直链(网页登录态下有一个免转存变体,见 6.4),主流方案是先转存到自己账号,再用自己网盘的 fid 换直链。**

---

## 1. 域名、公共参数与请求头

### 1.1 API 域名(均在 `/1/clouddrive` 前缀下)

| 域名 | 使用方 | 说明 |
|---|---|---|
| `https://drive-pc.quark.cn` | quark-auto-save、linkswift、astrbot、腾讯云文章 | **PC 网页版 / 桌面客户端**,首选 |
| `https://drive.quark.cn` | OpenList 夸克驱动、Pearsoon(save 接口) | 与 drive-pc 等效可用 |
| `https://drive-h.quark.cn` | 腾讯云文章(token/detail 接口) | 同样可用,`h` 含义未知(未确认) |
| `https://drive-m.quark.cn` | 签到/成长值接口 | **移动端**,需 `kps/sign/vcode` 参数,转存流程用不到 |

三个 drive 域名在开源项目中均有成功案例,服务端不做严格区分;建议统一用 `drive-pc.quark.cn`。

### 1.2 公共 query 参数

所有接口必带(或常带):

```
pr=ucpro       # 产品标识,固定值(UC 系产品代号)
fr=pc          # 来源,PC 端固定 pc(移动端为 fr=android)
uc_param_str=  # 空值即可(部分项目带,部分不带,非必需)
```

UC 网盘变体:`pr=UCBrowser`、域名 `pc-api.uc.cn`(OpenList UC 驱动),与夸克共用同一套代码。

### 1.3 必需请求头

```http
Cookie: <浏览器登录 pan.quark.cn 后复制的完整 Cookie>
Content-Type: application/json          # POST 时
User-Agent: <见下>
Referer: https://pan.quark.cn/          # astrbot/OpenList/腾讯云文章都带;quark-auto-save 不带也能跑 → 非强制,建议带上
Origin: https://pan.quark.cn            # astrbot/腾讯云文章带,非强制
Accept: application/json, text/plain, */*
```

**User-Agent**:两种 UA 社区均有长期成功案例:

```python
# A. 普通浏览器 UA(astrbot、Pearsoon、quark-tracker 下载时用)
UA_BROWSER = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/122.0.0.0 Safari/537.36"

# B. 桌面客户端(Electron)UA —— quark-auto-save 全程使用;linkswift 获取直链 + 下载时使用
UA_ELECTRON = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) quark-cloud-drive/3.14.2 Chrome/112.0.5615.165 Electron/24.1.3.8 Safari/537.36 Channel/pckk_other_ch"
```

> 经验:调用 API 拿直链与下载文件,两种 UA 都有人用;**同一次"拿直链→下载"过程中 UA 保持一致**最稳妥(linkswift 明确"自动设置 UA 然后下载")。

### 1.4 Cookie 必需字段

Cookie 从登录 `https://pan.quark.cn` 后的浏览器(F12 → Network → 任意请求的 Request Headers)整串复制。关键字段:

| 字段 | 作用 | 依据 |
|---|---|---|
| `__uid` | 用户 ID,quark-auto-save `verify_account()` 只检查该字段是否存在,无则判为非转存号 | quark-auto_save.py L1089 |
| `__pus` | 登录会话令牌(旧) | OpenList `UseTransCodingAddress` 开启时会同步更新它 |
| `__puus` | **主会话令牌,服务端在每次 API 响应中通过 Set-Cookie 持续下发新值,必须滚动更新使用** | OpenList util.go L49-53;astrbot 实测 412 |
| `__kp` / `__kps` | `kps` 为移动端接口参数(签到用);PC 转存流程非必需。quark-auto-save 会从 Cookie 里正则提取 `kps/sign/vcode` 用于移动端签到接口 | quark_auto_save.py L371-382 |
| `_UP_A4_A_` 等其它字段 | 整串复制即可,无需逐个甄别 | 所有项目的做法 |

**关键机制(OpenList + astrbot 双重确认):夸克在每次 API 响应都会 Set-Cookie 刷新 `__puus`。客户端必须像浏览器 cookie jar 一样接收并用于后续请求。把 Cookie 写死在请求头(不滚动更新)会导致:后续接口用旧会话 → 下载直链时 CDN 返回 412 Precondition Failed 或 403。**

另外 quark-auto-save issue #47 实测:**若请求 download 接口时本地 `__puus` 仍未过期,响应可能不下发新 `__puus`**,此时沿用现有 Cookie 即可(不能假设每次都有新值)。

### 1.5 是否需要签名(`__dt` / `__t`)

无强签名。`__dt`、`__t` 只是时间戳装饰参数,开源项目的填法五花八门且全部可用:

```python
# quark-auto-save(随机值)
"__dt": int(random.uniform(1, 5) * 60 * 1000),   # 60000~300000 之间随机
"__t": datetime.now().timestamp(),               # 当前秒级时间戳

# astrbot(毫秒)
"__dt": int(time.time() * 1000),
"__t": int(time.time() * 1000),

# Pearsoon(__dt 固定值)
"?pr=ucpro&fr=pc&uc_param_str=&__dt=405&__t=<13位毫秒>"

# 腾讯云文章
"__dt": str(int(time.time() * 1000) % 1000),
```

→ `save`、`task`、`token` 接口习惯带上;`detail`、`download`、`mkdir`、`delete` 多数实现不带也正常。**没有 `sign` 之类需要本地计算的签名字段**(移动端 `drive-m` 的 `kps/sign/vcode` 是抓包来的固定参数,不是本地计算)。

---

## 2. 端点 ①:获取分享 token(stoken)

```
POST https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc
Content-Type: application/json
Cookie: <完整 Cookie>
```

### 请求 body

```json
{
  "pwd_id": "d4916e761b3f",     // 分享链接 https://pan.quark.cn/s/<pwd_id> 中 /s/ 后的部分
  "passcode": ""                // 提取码;无提取码的分享传空字符串 ""
}
```

**无提取码时 `passcode` 传空字符串 `""`**(quark-auto-save、Pearsoon、astrbot、腾讯云文章一致)。

### 从分享 URL 提取参数

```
https://pan.quark.cn/s/xxxx?pwd=ABCD#/list/share/<32位fid>-文件夹名
        │            │       │                │
        pwd_id ──────┘       提取码(见下)      pdir_fid(分享内子目录,直接从该层开始列)
```

```python
import re, urllib.parse

def extract_url(url):
    pwd_id   = re.search(r"/s/(\w+)", url).group(1)          # pwd_id
    m        = re.search(r"pwd=(\w+)", url)                   # 提取码,兼容 pwd= / passcode=
    passcode = m.group(1) if m else ""
    paths    = re.findall(r"/(\w{32})-?([^/]+)?", url)        # hash 路径:fid-名称
    pdir_fid = paths[-1][0] if paths else 0                   # 进入分享内指定子目录,0=分享根
    return pwd_id, passcode, pdir_fid
```

> **提取码参数历史变更**(quark-auto-save issue #51,2025-01-01 实测):网页端 URL 中 `?pwd=` 改为 `?passcode=`;API body 字段名始终是 `passcode`。两种 query 写法(`pwd=` / `passcode=`)在分享页均可见,工具解析时两个都要兼容。

### 响应

```json
{
  "status": 200,
  "code": 0,
  "message": "ok",
  "data": {
    "stoken": "..."        // 分享访问令牌,后续接口必带
  },
  "metadata": {}
}
```

### 错误处理(quark-auto-save `do_save_task` 的判法,L848-859)

```python
resp = get_stoken(pwd_id, passcode)
if resp.get("status") == 200:      # 成功
    stoken = resp["data"]["stoken"]
elif resp.get("status") == 500:    # 网络异常,可重试
    ...
else:                              # 其它 status/code → 分享失效(已被删/违规/取消),message 为原因
    print(resp.get("message"))     # 直接把 message 展示给用户并标记该链接失效
```

- **该接口兼具"分享是否失效"的探测作用**,是全流程第一道错误检查。
- 提取码错误:返回非 0 的 `code` + 中文 `message`(含"提取码"字样)。astrbot 按 message 关键字 `"提取码"/"密码"/"passcode"` 抛 `QuarkPasscodeError` —— **具体 code 数值未确认(见文末未确认项)**。
- **"需要提取码"与"提取码错误"的区分**:对需要提取码的分享传空 passcode,token 接口同样报错(message 提示需要/错误提取码)。开源项目通行做法是**按 message 中文关键字区分**,不依赖 code。

---

## 3. 端点 ②:列出分享文件

```
GET https://drive-pc.quark.cn/1/clouddrive/share/sharepage/detail
    ?pr=ucpro&fr=pc
    &pwd_id=<pwd_id>
    &stoken=<stoken>
    &pdir_fid=<fid|0>          # 0=分享根目录;传子目录 fid 即"进入子目录"
    &force=0
    &_page=1                   # 翻页,从 1 开始
    &_size=50                  # 每页条数
    &_fetch_banner=0
    &_fetch_share=0            # 1 时附带 data.share(分享元信息,含标题)
    &_fetch_total=1
    &_sort=file_type:asc,updated_at:desc
    &ver=2                     # quark-auto-save 带的版本号
    &fetch_share_full_path=0   # 1 时返回文件在分享内的完整路径
Cookie: <完整 Cookie>
```

方法为 **GET**,无 body。

### 响应结构(字段来自 OpenList types.go / quark-auto-save / 腾云文章交叉确认)

```jsonc
{
  "status": 200,
  "code": 0,
  "data": {
    "list": [
      {
        "fid": "71df3902f42d4270a58c0eb12aa2b014",   // 文件(夹)唯一 ID,32 位 hex
        "file_name": "综艺命名",                      // 名称(HTML 转义,需 html.unescape,见 issue #80)
        "pdir_fid": "7e25ddd87cf64443b637125478733295", // 父目录 fid
        "share_fid_token": "...",                     // ★ 转存必带的令牌
        "dir": true,                                  // ★ true=文件夹
        "file": false,                                // ★ true=文件(OpenList 判据: IsFolder = !file)
        "file_type": 0,                               // 旧判据:0=文件夹,1=文件(Pearsoon 用)
        "size": 0,                                    // 字节;文件夹为 0
        "obj_category": "video",                      // 文件语义类别: video/image/audio/doc/archive/…
        "created_at": 1730000000000,                  // 毫秒时间戳
        "updated_at": 1730000000000,
        "l_created_at": 1730000000000,
        "l_updated_at": 1730000000000,
        "category": 1,
        "status": 1,
        "format_type": "",
        "duration": 0,                                // 视频秒数
        "thumbnail": "..."
        // 文件夹对象另有内部条目计数字段,但开源代码中从未使用
        // OpenList 注释里出现过 "include_items" —— 字段名未确认,勿依赖
      }
    ],
    "share": { "title": "分享标题", "passcode": "1a2b", ... },  // _fetch_share=1 时返回
    ...
  },
  "metadata": { "_total": 123, "_size": 50, "_page": 1, "_count": 50 }
}
```

### 判断文件 vs 文件夹

```python
is_dir = item["dir"] is True          # 首选(quark-auto-save/astrbot/linkswift)
# 或
is_dir = item["file"] is not True     # OpenList
# 旧代码用 file_type == 0(Pearsoon),新版响应以 dir/file 布尔对为准
```

### 翻页(quark-auto_save.py L507-541 原样逻辑)

```python
def get_detail(pwd_id, stoken, pdir_fid):
    list_merge, page = [], 1
    while True:
        resp = request_get_detail(pwd_id, stoken, pdir_fid, page=page, size=50)
        if resp["code"] != 0:
            return resp                        # 透传错误(无 data 键)
        batch = resp["data"]["list"]
        if not batch:
            break
        list_merge += batch
        if len(list_merge) >= resp["metadata"]["_total"]:
            break
        page += 1
    resp["data"]["list"] = list_merge
    return resp
```

- **进子目录**:把该文件夹的 `fid` 作为下一次请求的 `pdir_fid` 传入即可,递归遍历。
- 分享根的 `pdir_fid` 传 `0`。
- 分享列表为空 = 文件已被分享者删除(quark-auto-save 标记 "分享为空,文件已被分享者删除")。

### dir_file_count 说明

用户关心的"文件夹内条目数"字段:已核对的全部开源实现(quark-auto-save、OpenList、astrbot、linkswift、Pearsoon)中**没有任何代码读取过 `dir_file_count`**;OpenList 注释字段为 `include_items`。要拿目录内文件数,通用做法是带着目录 fid 再请求一次 detail(或转存后 `file/sort`)数 `_total`。**`dir_file_count` 字段名未确认,不要依赖。**

---

## 4. 端点 ③:转存(保存到自己网盘)

```
POST https://drive-pc.quark.cn/1/clouddrive/share/sharepage/save
    ?pr=ucpro&fr=pc&uc_param_str=&app=clouddrive&__dt=174000&__t=1730000000.123
Content-Type: application/json
Cookie: <完整 Cookie>
```

### 请求 body(所有实现一致,字段名确认)

```json
{
  "fid_list":       ["<分享文件 fid 1>", "fid 2"],          // detail 响应的 fid
  "fid_token_list": ["<share_fid_token 1>", "token 2"],     // ★ 与 fid_list 一一对应
  "to_pdir_fid":    "0",                                    // ★ 目标目录(自己网盘);"0"=根目录
  "pwd_id":         "<pwd_id>",
  "stoken":         "<stoken>",
  "pdir_fid":       "0",                                    // 分享内源目录(通常固定 "0")
  "scene":          "link"                                  // 固定值 "link"
}
```

> `share_fid_token` 缺失会被拒绝转存(astrbot 明确警告:"转存必须同时提供 share_fid_token,缺失会导致转存被拒")。

### 响应

```jsonc
{
  "status": 200,
  "code": 0,
  "data": {
    "task_id": "18446744073709551615",   // ★ 异步任务 ID → 交给端点④轮询
    "task_sync": false                    // 腾讯云文章:部分场景为 true(同步完成)
    // task_sync=true 时直接看同层的 task_resp:
    // "task_resp": { "code":0, "data": { ...save_as... } }
  }
}
```

### 关键限制

- **单次转存上限 100 个条目**(quark-auto-save 注释:"分次转存,100 个/次,因 query_task 返回 save_as_top_fids 最多 100"):

```python
while fid_list:
    resp = save_file(fid_list[:100], fid_token_list[:100], to_pdir_fid, pwd_id, stoken)
    fid_list, fid_token_list = fid_list[100:], fid_token_list[100:]
    ...
```

- 转存目标目录 `to_pdir_fid` 必须已存在(不存在先建,见端点⑦)。
- **目录下已存在同名文件**:quark-auto-save 的策略是转存前先 `file/sort` 列目录比对文件名、跳过已存在的(astrbot 同),即**用预检查规避冲突**;服务端对"同名冲突"的确切返回(自动改名?报错?)未确认(见文末)。
- `code != 0` 时 `message` 即失败原因,直接透出。

---

## 5. 端点 ④:异步任务轮询

```
GET https://drive-pc.quark.cn/1/clouddrive/task
    ?pr=ucpro&fr=pc&uc_param_str=&task_id=<task_id>&retry_index=<N>&__dt=...&__t=...
Cookie: <完整 Cookie>
```

### 轮询方式(多个实现完全一致)

```python
def query_task(task_id):
    retry_index = 0
    while True:
        resp = get_task(task_id, retry_index)          # 间隔约 0.5~1 秒
        if resp["status"] != 200:
            return resp                                # 请求级失败
        status = resp["data"]["status"]
        if status == 2:                                 # 2 = 完成
            return resp
        retry_index += 1
        time.sleep(0.5)
```

- `retry_index` **从 0 开始,每次轮询 +1**(不是时间,是第几次查询)。
- 轮询间隔:quark-auto-save 固定 0.5s;腾讯云文章用响应里的 `metadata.tq_gap`(毫秒)动态调整:

```python
metadata = result.get('metadata', {})
if metadata.get('tq_gap'):
    retry_interval = max(1, metadata['tq_gap'] / 1000)
```

### 响应结构

```jsonc
{
  "status": 200,
  "code": 0,
  "data": {
    "task_id": "...",
    "task_title": "分享转存",        // 展示用
    "status": 2,                     // ★ 1=进行中, 2=成功, 3=失败(多家一致确认)
    "progress": 100,
    "save_as": {                      // ★ 转存任务的专属结果字段
      "save_as_top_fids": [           // ★★ 转存成功后新文件的 fid 数组!
        "0a1b2c...", "3d4e5f..."
      ]
    }
    // share 任务(创建分享)时为 "share_id": "..."
  },
  "metadata": { "tq_gap": 1000, ... }
}
```

- **status==2 即完成**,此时读 `data.save_as.save_as_top_fids`。
- **status==3 失败**,错误在顶层/`data` 的 `message` 字段;astrbot 抛出:`转存任务失败:{data.get('message') or data}`。
- 该接口是通用任务接口:转存、删除、创建分享的 task_id 都用它查(删除任务见端点⑧)。

---

## 6. 转存后如何确定新文件的 fid(端点④⑤衔接)

**答案:不需要按时间排序找,task 轮询响应里直接就有。**

`data.save_as.save_as_top_fids` 是**转存后产生的新顶层 fid 数组,与转存请求 `fid_list` 的顺序一一对应**(quark-auto-save L1040-1055 按下标对齐使用;astrbot `_extract_saved_fids`;Pearsoon 取 `[0]`):

```python
task = wait_task(task_id)                    # status==2 的响应
new_fids = task["data"]["save_as"]["save_as_top_fids"]
# need_save_list[i](转存前分享里的条目) ↔ new_fids[i](我网盘里的新条目)
for i, item in enumerate(need_save_list):
    new_fid = new_fids[i]
```

注意:
- 转存的是**文件夹**时,`save_as_top_fids` 给的是**文件夹**的新 fid;要拿里面文件,用 `file/sort`(端点⑦前置知识)列该 fid,或递归。

  ```python
  # astrbot:把顶层 fid 展开成文件 fid
  def expand(top_fids):
      entries = list_my_files(pdir_fid=save_dir_fid)     # file/sort 列目标目录
      by_fid = {e["fid"]: e for e in entries}
      result = []
      for fid in top_fids:
          e = by_fid.get(fid)
          if e and e["dir"]:
              result += walk_dir(fid, max_depth=3)       # 递归 file/sort
          else:
              result.append(fid)
      return result
  ```

- `save_as_top_fids` 为空且 status==2 → 接口变更嫌疑(astrbot 直接报错提示)。
- 备用方案(不推荐,仅当 save_as 解析失败时):转存前记下目标目录快照,转存后 `file/sort?_sort=updated_at:desc` 找新增条目;qsync_api.py 实际用**转存后按文件名在目录里匹配**(`ls_dir` 结果建 `{file_name: entry}` 字典)。
- `task_sync=true` 的同步响应里,结果在 `data.task_resp.data`(结构同 task 轮询的 data)。

---

## 7. 端点 ⑤:获取下载直链

```
POST https://drive-pc.quark.cn/1/clouddrive/file/download?pr=ucpro&fr=pc&uc_param_str=
    (linkswift 变体额外带 &entry=ft)
Content-Type: application/json
Cookie: <完整 Cookie>
```

### 请求 body(转存后的文件,即常规情况)

```json
{ "fids": ["<自己网盘内文件的 fid>"] }
```

`fids` 是数组,可批量(quark-auto-save/qsync_api 单个传;linkswift 批量 15 个/次,请求间隔 1 秒节流)。

### 响应结构

```jsonc
{
  "status": 200,
  "code": 0,
  "data": [                        // ★ 与请求 fids 顺序一致的数组
    {
      "fid": "...",
      "file_name": "周杰伦-稻香.wav",
      "pdir_fid": "...",
      "size": 38540168,
      "category": 2,
      "file_type": 1,
      "format_type": "audio",
      "obj_category": "audio",
      "duration": 254,
      "file": true,
      "created_at": 1730000000000,
      "updated_at": 1730000000000,
      "download_url": "https://dl-pc-zb.drive.quark.cn/<hash1>/<hash2>/<hash3>?auth_key=...&token=...&filename=周杰伦-稻香.wav&..."   // ★ 带签名直链
    }
  ],
  "metadata": { "acc1": "...", "acc2": "..." }   // OpenList 注释提到,用途未确认
}
```

### 直链形态

```
https://dl-pc-zb.drive.quark.cn/<hash>/<hash>/<hash>?auth_key=...&token=...&filename=<URL编码的文件名>&...
(另一个见过 CDN 域:dl-pc-zb.pds.quark.cn — quark-auto-save issue #47)
```

- 文件名兜底:API 没返回 `file_name` 时,从直链 query 的 `filename=` 参数解(astrbot `filename_from_url`)。
- 直链**有效期很短**(astrbot:"拿到后应尽快提交给下载器";Gopeed 夸克扩展专门实现"直链过期自动刷新")——**确切时长未确认**。
- 是否 302:`download_url` 本身已是 CDN 签名地址,客户端(astrbot)开 `follow_redirects=True` 防跳转,**实际是否发生 302 未确认**;下载器直接 GET 它,不要 HEAD(部分 CDN 对 HEAD 不友好)。

### ★ 下载直链必须带的请求头(403/412 的根因)

```http
Cookie: <完整账号 Cookie + download 接口响应 Set-Cookie 下发的最新 __puus(拼接)>
User-Agent: <与获取直链时一致的 UA(Electron 客户端 UA 或普通 Chrome UA)>
Referer: https://pan.quark.cn/
```

三个独立来源交叉确认:

1. **quark-tracker(quark_sync.py L134-139 源码注释原文)**:"Quark validates the temporary `__puus` cookie issued by the /file/download API; the signed URL returns HTTP **403** without it."(夸克校验 download 接口下发的临时 `__puus`,不带则签名 URL 返回 403)
2. **astrbot(quark_client.py L106-126)**:实测 2026-09-25 夸克 CDN 返回 **412 Precondition Failed**;原因就是 Cookie 写死在 headers 不滚动更新,必须用 cookie jar 接收每次响应 Set-Cookie 的新 `__puus` 并用于后续请求/导出给下载器。
3. **quark-auto-save(issue #47,Aria2 下载 22 错误)**:Aria2 请求直链时不带 Cookie → 失败;补充发现:**若调用 download 接口时本地 `__puus` 还没过期,接口不返回新 `__puus`,此时直接沿用现有完整 Cookie 即可。**

quark-auto-save 的 `download()` 实现(拼接 Set-Cookie 的标准姿势):

```python
def download(self, fids):
    url = f"{BASE_URL}/1/clouddrive/file/download"
    querystring = {"pr": "ucpro", "fr": "pc", "uc_param_str": ""}
    payload = {"fids": fids}
    response = self._send_request("POST", url, json=payload, params=querystring)
    set_cookie = response.cookies.get_dict()               # ★ 响应 Set-Cookie
    cookie_str = "; ".join(f"{k}={v}" for k, v in set_cookie.items())
    return response.json(), cookie_str                    # (业务 JSON, 临时 cookie)

# 下载时(quark-tracker 用法):
#   dl_cookie = account_cookie + ("; " + tck if tck else "")
#   aria2c/curl: -H "Cookie: <dl_cookie>" -H "User-Agent: <UA>" -H "Referer: https://pan.quark.cn/"
```

aria2 下载参数实例(quark-tracker,多连接绕过夸克单连接限速):

```
aria2c -x16 -s16 --header "Cookie: <账号Cookie+最新__puus>"
       --header "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) ... Chrome/124.0.0.0 Safari/537.36"
       --header "Referer: https://pan.quark.cn/"
       -o "<文件名>" "<download_url>"
```

### download 接口相关错误码(linkswift 实测)

| code | 含义 | linkswift 处理 |
|---|---|---|
| 31001 | **未登录 / Cookie 失效** | 提示"请先登录网盘" |
| 23018 | **超出(未登录)用户可获取的文件大小限制**,message 内含 `[fid]` 可定位具体文件 | 提示登录后重试 |
| 其它非 0 | 获取链接失败 | 透出 code |

### 免转存变体:分享页直链(登录态,可选路线)

linkswift(浏览器油猴,分享页)证明**登录 Cookie 下可以不转存直接拿分享文件直链**,body 多带三个字段:

```json
{
  "fids":       ["<分享内文件 fid>"],
  "fids_token": ["<share_fid_token>"],
  "pwd_id":     "<pwd_id>",
  "stoken":     "<stoken>"
}
```

URL:`https://drive-pc.quark.cn/1/clouddrive/file/download?entry=ft&fr=pc&pr=ucpro`

- 对同一账号的常规下载器流程,**推荐仍走转存路线**(社区主流、稳定、无大小限制);免转存路线受未登录/游客额度(23018)等风控约束,且仅 linkswift(有网页会话上下文)验证过,纯 Cookie 场景可行性**未确认**。

---

## 8. 端点 ⑥:创建文件夹(临时转存目录)

```
POST https://drive-pc.quark.cn/1/clouddrive/file?pr=ucpro&fr=pc&uc_param_str=
Content-Type: application/json
Cookie: <完整 Cookie>
```

### 请求 body(quark-auto-save `mkdir`,L660-672 原样)

```json
{
  "pdir_fid": "0",            // 父目录;"0"=根(配合 dir_path 传全路径时可固定 0)
  "file_name": "",            // 留空
  "dir_path": "/夸克自动转存测试/剧集",   // ★ 完整路径,多级路径会逐级自动创建
  "dir_init_lock": false
}
```

### 响应

```jsonc
{
  "status": 200, "code": 0,
  "data": {
    "fid": "6e3fab9e6adb40bda5770c6477809ccb",   // ★ 新目录 fid → 作为转存 to_pdir_fid
    "file_path": "/夸克自动转存测试/剧集"
  }
}
```

### 按路径查已有目录 fid(避免重复创建)

```
POST https://drive-pc.quark.cn/1/clouddrive/file/info/path_list?pr=ucpro&fr=pc
{ "file_path": ["/夸克自动转存测试/剧集", "/另一个路径"], "namespace": "0" }
```

- 响应 `data` 为数组,元素含 `file_path` 与 `fid`;**不存在的路径不会出现在结果里**(quark-auto-save 靠"差集"判断哪些要 mkdir,单次最多 50 条路径,超了分批)。

quark-auto-save 的建目录完整流程:

```python
# 1. path_list 查已存在的
exist = get_fids(dir_paths)                       # [{file_path, fid}]
# 2. 差集 = 需要创建的
for dir_path in set(dir_paths) - {e["file_path"] for e in exist} - {"/"}:
    r = mkdir(dir_path)
    if r["code"] == 0:
        exist.append({"file_path": dir_path, "fid": r["data"]["fid"]})
# 3. savepath → fid 映射缓存起来,转存用
savepath_fid = {e["file_path"]: e["fid"] for e in exist}
```

---

## 9. 端点 ⑦:删除文件(清理临时转存)

```
POST https://drive-pc.quark.cn/1/clouddrive/file/delete?pr=ucpro&fr=pc&uc_param_str=
Content-Type: application/json
Cookie: <完整 Cookie>
```

### 请求 body(quark-auto-save `delete`,L683-690 原样)

```json
{
  "action_type": 2,                // ★ 2 = 删除(进回收站)
  "filelist": ["<fid1>", "<fid2>"],// 要删的 fid 数组
  "exclude_fids": []               // 排除列表,传空数组
}
```

`action_type` 已确认取值:
- `2` = 删除(移入回收站)—— delete 接口;
- `1` = 移动 —— 用的是另一个接口 `file/move`,body `{ "filelist": [...], "to_pdir_fid": "...", "exclude_fids": [], "action_type": 1 }`(quark-auto-save `move_files`)。

### 响应

```jsonc
{ "status": 200, "code": 0, "data": { "task_id": "..." } }   // ★ 也是异步任务!需轮询 task
```

```python
delete_return = self.delete([fid])
self.query_task(delete_return["data"]["task_id"])    # 轮询完成
```

### 彻底删除(清回收站,释放空间才需要)

```
GET  https://drive-pc.quark.cn/1/clouddrive/file/recycle/list?_page=1&_size=30&pr=ucpro&fr=pc&uc_param_str=
     → data.list[] 含 fid、record_id
POST https://drive-pc.quark.cn/1/clouddrive/file/recycle/remove?pr=ucpro&fr=pc&uc_param_str=
     { "select_mode": 2, "record_list": ["<record_id>", ...] }     // record_id 从 recycle/list 拿
```

quark-auto-save 转存测试 `do_save_check` 的完整清理链:delete → task → recycle_list(按 fid 匹配出 record_id)→ recycle_remove。

---

## 10. 错误码与错误场景汇总

夸克无公开错误码文档。开源实现的共识:**HTTP 状态码几乎总是 200,业务成败看 JSON 的 `code`(0=成功)与 `status`(200=成功)两个字段,错误语义主要靠 `message` 中文关键字判断**;`code` 数值除下列已实证的外均未确认。

### 10.1 已实证的错误(来源明确)

| 场景 | 表现 | 来源 |
|---|---|---|
| 分享被删除/失效(detail 阶段) | `{"code": 400, "message": "文件不存在"}`,**无 data 键**(直接取 data 抛 KeyError) | quark-auto-save issue #184 实测日志 |
| 未登录 / Cookie 失效(download) | `code=31001`,message 提示登录 | linkswift |
| 超出未登录大小限制(download) | `code=23018`,message 内含 `[fid]` | linkswift |
| 网络层失败 | 任意接口 `status=500`(quark-auto-save 塑造的假响应也是 `{"status":500,"code":1,"message":"request error"}`) | quark-auto-save `_send_request` |
| 分享空(文件被删光) | detail 返回空 list | quark-auto-save |
| 需验证码/风控分享 | 页面/接口报 `nonsupport func`(非标准 JSON 错误) | quark-auto-save issue #160(带截图,细节未确认) |
| 下载直链 403/412 | 非 JSON 错误,CDN 层直接拒绝:缺最新 `__puus` Cookie → 403(quark-tracker)/ 412(astrbot 实测) | 两个项目独立确认 |
| 转码直链失效(302 播放场景) | `token [st invalid, code:50051]`、`plf_invalid` | SmartStrm issue #57(仅转码播放线,与下载直链无关) |

### 10.2 需按 message 关键字判定的(astrbot `_raise_for_code` 策略)

```python
def raise_for_code(code, message):
    msg = str(message or "")
    # Cookie 失效
    if any(k in msg for k in ("登录", "未登录", "失效", "重新登录", "身份")):
        raise QuarkAuthError(f"Cookie 可能已失效(code={code}, message={msg})")
    # 提取码错误/缺失
    if any(k in msg for k in ("提取码", "密码", "passcode")):
        raise QuarkPasscodeError(f"提取码错误或缺失(code={code}, message={msg})")
    raise QuarkError(f"夸克接口返回错误:code={code}, message={msg}")
```

**"需要提取码" vs "提取码错误"**:两者都发生在 token 接口、都返回非 0 code + 中文 message。实证信息只有:需要提取码的分享在 `passcode=""` 时同样报错;错误分支靠 message 文本(是否含"提取码/密码"及上下文措辞)区分。**没有可靠的 code 数值区分手段(未确认)。**

### 10.3 Cookie 有效性自检

```
GET https://pan.quark.cn/account/info?fr=pc&platform=pc
Cookie: <完整 Cookie>
→ 有 data.nickname 即 Cookie 有效(quark-auto-save init/verify_account)
```

---

## 11. Python 完整参考实现(最小可跑流程)

```python
# -*- coding: utf-8 -*-
# 依赖:requests。伪代码级完整,细节以各端点章节为准。
import time, random, requests

BASE = "https://drive-pc.quark.cn/1/clouddrive"
UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) quark-cloud-drive/3.14.2 Chrome/112.0.5615.165 "
      "Electron/24.1.3.8 Safari/537.36 Channel/pckk_other_ch")

class Quark:
    def __init__(self, cookie: str):
        self.s = requests.Session()          # ★ Session:自动接收/回传响应 Set-Cookie 的 __puus
        self.s.headers.update({
            "cookie": cookie.strip(),        # 初始 Cookie;之后靠 jar 滚动
            "content-type": "application/json",
            "user-agent": UA,
            "referer": "https://pan.quark.cn/",
        })

    def _req(self, method, url, **kw):
        r = self.s.request(method, f"{BASE}{url}", timeout=30, **kw)
        return r

    # ① stoken
    def get_stoken(self, pwd_id, passcode=""):
        r = self._req("POST", "/share/sharepage/token",
                     params={"pr": "ucpro", "fr": "pc"},
                     json={"pwd_id": pwd_id, "passcode": passcode})
        j = r.json()
        if j.get("status") == 200:
            return j["data"]["stoken"]
        raise RuntimeError(f"分享不可用: code={j.get('code')} message={j.get('message')}")

    # ② 列分享(自动翻页;进子目录传该目录 fid)
    def get_detail(self, pwd_id, stoken, pdir_fid="0"):
        out, page = [], 1
        while True:
            r = self._req("GET", "/share/sharepage/detail", params={
                "pr": "ucpro", "fr": "pc", "pwd_id": pwd_id, "stoken": stoken,
                "pdir_fid": pdir_fid, "force": "0", "_page": page, "_size": 50,
                "_fetch_banner": "0", "_fetch_share": "0", "_fetch_total": "1",
                "_sort": "file_type:asc,updated_at:desc", "ver": "2"})
            j = r.json()
            if j.get("code") != 0:
                raise RuntimeError(f"列分享失败: {j.get('message')}")
            batch = j["data"]["list"]
            out += batch
            if not batch or len(out) >= j["metadata"]["_total"]:
                return out
            page += 1

    # ③ 转存(≤100/次,自动分批)
    def save_file(self, pwd_id, stoken, fid_list, fid_token_list, to_pdir_fid):
        new_fids = []
        for i in range(0, len(fid_list), 100):
            r = self._req("POST", "/share/sharepage/save", params={
                "pr": "ucpro", "fr": "pc", "uc_param_str": "", "app": "clouddrive",
                "__dt": int(random.uniform(1, 5) * 60 * 1000), "__t": time.time()},
                json={"fid_list": fid_list[i:i+100],
                      "fid_token_list": fid_token_list[i:i+100],
                      "to_pdir_fid": to_pdir_fid, "pwd_id": pwd_id,
                      "stoken": stoken, "pdir_fid": "0", "scene": "link"})
            j = r.json()
            if j.get("code") != 0:
                raise RuntimeError(f"转存失败: {j.get('message')}")
            # ④ 轮询 task,拿新 fid
            new_fids += self.query_task(j["data"]["task_id"])["data"]["save_as"]["save_as_top_fids"]
        return new_fids

    # ④ 任务轮询
    def query_task(self, task_id):
        idx = 0
        while True:
            r = self._req("GET", "/task", params={
                "pr": "ucpro", "fr": "pc", "uc_param_str": "",
                "task_id": task_id, "retry_index": idx,
                "__dt": int(random.uniform(1, 5) * 60 * 1000), "__t": time.time()})
            j = r.json()
            if j.get("status") != 200:
                raise RuntimeError(f"task 查询失败: {j.get('message')}")
            st = j["data"]["status"]
            if st == 2:
                return j
            if st == 3:
                raise RuntimeError(f"任务失败: {j.get('message') or j['data']}")
            idx += 1
            time.sleep(0.5)

    # ⑤ 直链
    def download(self, fids):
        r = self._req("POST", "/file/download",
                     params={"pr": "ucpro", "fr": "pc", "uc_param_str": ""},
                     json={"fids": fids})
        # 下载直链所需临时 cookie(最新 __puus):Session 已自动带,单独导出一份给下载器
        tck = "; ".join(f"{k}={v}" for k, v in r.cookies.get_dict().items())
        return r.json(), tck

    # ⑦ 建目录(全路径,自动逐级创建)
    def mkdir(self, dir_path):
        r = self._req("POST", "/file",
                     params={"pr": "ucpro", "fr": "pc", "uc_param_str": ""},
                     json={"pdir_fid": "0", "file_name": "",
                           "dir_path": dir_path, "dir_init_lock": False})
        j = r.json()
        if j.get("code") == 0:
            return j["data"]["fid"]
        raise RuntimeError(f"mkdir 失败: {j.get('message')}")

    # ⑧ 删除(进回收站)
    def delete(self, filelist):
        r = self._req("POST", "/file/delete",
                     params={"pr": "ucpro", "fr": "pc", "uc_param_str": ""},
                     json={"action_type": 2, "filelist": filelist, "exclude_fids": []})
        j = r.json()
        if j.get("code") == 0:
            return self.query_task(j["data"]["task_id"])
        raise RuntimeError(f"delete 失败: {j.get('message')}")

# ---- 编排 ----
def resolve(share_url: str, passcode: str, cookie: str):
    q = Quark(cookie)
    import re
    pwd_id = re.search(r"/s/(\w+)", share_url).group(1)
    stoken = q.get_stoken(pwd_id, passcode)
    items = q.get_detail(pwd_id, stoken)            # 顶层;文件夹需按 fid 递归 get_detail
    files = [it for it in items if it["dir"] is False]
    tmp_dir = q.mkdir("/QuarkLink临时")               # ⑦ 集中转存目录
    new_fids = q.save_file(pwd_id, stoken,
                           [f["fid"] for f in files],
                           [f["share_fid_token"] for f in files],
                           tmp_dir)                  # ③④ → 新 fid(与 files 顺序对应)
    j, tck = q.download(new_fids)                    # ⑤
    for d in j["data"]:
        print(d["file_name"], d["size"], d["download_url"])
    # 下载(注意:必须带最新 __puus + Referer;此处沿用 Session 即可)
    # q.s.get(d["download_url"], headers={"Referer": "https://pan.quark.cn/"})
    # q.delete(new_fids)                              # ⑧ 用完清理
```

### curl 最小示例(转存核心两步)

```bash
# ① 换 stoken(无提取码 passcode 传空)
curl -s -X POST 'https://drive-pc.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc' \
  -H 'Content-Type: application/json' -H 'Cookie: __pus=xxx;__puus=xxx;__uid=123;__kp=xxx;__kps=xxx' \
  -H 'Referer: https://pan.quark.cn/' \
  -H 'User-Agent: Mozilla/5.0 ... quark-cloud-drive/3.14.2 Chrome/112.0.5615.165 Electron/24.1.3.8 ...' \
  --data '{"pwd_id":"<分享ID>","passcode":""}'

# ⑤ 拿直链(转存完成、task 拿到新 fid 之后)
curl -s -X POST 'https://drive-pc.quark.cn/1/clouddrive/file/download?pr=ucpro&fr=pc&uc_param_str=' \
  -H 'Content-Type: application/json' -H 'Cookie: <完整Cookie>' \
  -H 'Referer: https://pan.quark.cn/' \
  --data '{"fids":["<转存后的新fid>"]}'

# 下载直链本身(必须带 Cookie[含最新__puus] + Referer + UA,缺一 403/412)
curl -L -A '<同上UA>' -e 'https://pan.quark.cn/' -b '<完整Cookie>; <download响应Set-Cookie的__puus>' \
  -o '文件.mkv' '<download_url>'
```

---

## 12. 未确认项清单(共 9 项,实现前建议实测)

1. **提取码错误/需要提取码的具体 `code` 数值** —— 所有开源项目均按 message 中文关键字("提取码/密码/登录")分支处理,无人硬编码 code;文档未编造数值。
2. **detail 响应中目录条目计数字段 `dir_file_count`** —— 已核对的全部源码均未出现该字段名;OpenList 注释里出现过的是 `include_items`,同样未确认。目录内计数请用 `_total`/再列一次目录。
3. **下载直链的确切有效期时长** —— 仅确认"很短"(astrbot)且 Gopeed 扩展实现了过期自动刷新;具体分钟数未实测。
4. **download_url 是否发生 302 重定向** —— 各实现均开启 follow_redirects 兜底,未直接确认有无跳转行为。
5. **token 接口成功响应除 `stoken` 外的完整字段**(是否带分享标题、是否带"需提取码"标志位等) —— 开源代码只读取 `data.stoken`,其余字段未见过样本。
6. **转存目标目录已有同名文件时服务端的确切行为**(自动改名?报错?) —— quark-auto-save/astrbot 均以"转存前列目录比对文件名跳过"规避,从未触发服务端冲突分支。
7. **免转存直链(linkswift 的 fids_token+pwd_id+stoken 模式)在纯 Cookie(无浏览器会话)环境下的可行性** —— 仅在油猴脚本(有网页上下文)中验证过,Windows 工具场景未验证。
8. **`nonsupport func` 错误(issue #160,需验证码/风控分享)的完整返回结构与触发条件** —— 仅有截图佐证。
9. **Cookie 中 `__kp`/`__kps` 是否为 PC 转存流程必需** —— 仅确认 `kps/sign/vcode` 三件套是移动端(drive-m)签到接口所需;PC 流程按"整串 Cookie"使用即可,单字段必要性未逐一验证(已确认 `__uid` 必需、`__puus` 核心且滚动刷新)。

---

## 附:来源文件对照表(便于复查)

| 事实 | 文件 |
|---|---|
| 所有端点 URL / body / 轮询 / 分批 100 / save_as_top_fids / delete action_type=2 / mkdir dir_path / path_list | `Cp0204/quark-auto-save` `quark_auto_save.py`(L359-744、L798-1056) |
| 412/__puus 滚动刷新 / Origin、Referer 头 / __dt __t 毫秒写法 / task 状态 2/3 / save body 字段 | `astrbot_plugin_quark_gopeed` `quark_client.py` |
| 403(无 __puus)/ aria2 下载头 / dl 域名 dl-pc-zb.pds.quark.cn | `quark-tracker` `quark_sync.py`(L134-172)、issue #47 |
| Set-Cookie 拼接传给下载器 / 转存密码 txt 再删除的完整闭环示例 | `quark-tracker` `qsync_api.py`(urls 动作) |
| drive.quark.cn 域名 / __puus 每响应刷新并持久化 / File 对象全部 json tag / 下载头 Cookie+Referer+UA / Concurrency | `OpenList` `drivers/quark_uc/{util,types,meta,driver}.go` |
| 分享页免转存直链 / entry=ft / code 31001、23018 / Electron UA | `linkswift-enhanced` `linkswift-enhanced.user.js`($quark 段) |
| drive-h 域名 / task_sync / tq_gap / detail 的 data.share.title / task 状态注释 1/2/3 | 腾讯云开发者社区文章 2643818 |
| passcode 取代 pwd(issue #51)/ Aria2 无 ck 失败(#47)/ code 400 文件不存在(#184) | quark-auto-save issues |
| file_type 旧判据 / save 到 drive.quark.cn / share 创建+password 接口 | `Pearsoon/quark` `quark.py` |

---

## 免转存直链(游客)

> 调研日期:2026-12-06(第二轮补充)。主题:**不开转存、尽量不开登录 Cookie,从分享链接直接拿下载直链**。与既有第 7 章"免转存变体(登录态)"衔接,本轮把"游客(无 Cookie)能走多远"查清了。本轮新核对的来源:
>
> | 来源 | 类型 | 本轮用途 |
> |---|---|---|
> | [YiMing918/ym-pan](https://github.com/YiMing918/ym-pan) 的 `functions/api/parse.js`(quarkFamily 函数,L390-501)+ `README.md` 版本史 v1.9.0/v1.2.6 | Cloudflare Workers 自建解析站 | **游客免转存路线的唯一带实证日期实现**(v1.9.0,2026-11-10 深夜~11-11 凌晨,逐项拉字节验证) |
> | [dx-y/linkswift-enhanced](https://github.com/dx-y/linkswift-enhanced) `linkswift-enhanced.user.js`(L642-657 配置、L9130-9220 取链) | 油猴脚本 | 免转存 body 变体 + 31001/23018 的原始处理逻辑 |
> | [larryisthere/quark-share-downloader](https://github.com/larryisthere/quark-share-downloader) `quark_download.py` | Python(httpx) | 免转存(带 Cookie)的最小可跑纯代码参考 |
> | [iGwkang/gopeed-extension-quark](https://github.com/iGwkang/gopeed-extension-quark) `src/quark/{api,net,cookie,transfer,start,resolve,constants}.js` | Gopeed 扩展 | **转存路线**的完整实现(取直链全请求细节 + 直链过期自动刷新) |
> | [OpenMinis/MinisSkills](https://github.com/OpenMinis/MinisSkills) `quark-hub/quark_hub.py` | Python CLI | token/detail 游客(无 Cookie)可用实证 + 23018 切客户端 UA 重试 |
> | [yuan-SiO2/Quark-Yuan](https://github.com/yuan-SiO2/Quark-Yuan) `README.md` | Electron 桌面壳 | "客户端 UA 才给真实直链"口径 + 多连接 Range 实测速度 |
> | [OP404OP/quarkdownloaderpro](https://github.com/OP404OP/quarkdownloaderpro) `src-tauri/src/quark_client.rs` + `README.md` | Tauri 桌面端 | "特殊 UA 绕过 23018"的实质 + 128 线程 Range 分片 |
> | [huaotem-bot/GeZi-downloader](https://github.com/huaotem-bot/GeZi-downloader) `src/GeZi.Core/Support/QuarkConstants.cs` | C# | CDN 校验"取链 UA 与下载 UA 一致性"的社区口径 |
> | Greasy Fork 脚本 606245《夸克网盘一键直链助手》 | 油猴脚本 | 4~16 线程分片下载、单连接限速口径(源站从本网络不可达,仅引用搜索快照,内部实现细节未确认) |
> | [wlor0623/quark-api](https://github.com/wlor0623/quark-api) `README.md` | API 文档仓 | 错误码对照(注意:它是另一套 OAuth 风格 API 家族,同数值码含义可能不同) |

### 13.1 三种情况的真实归属(先给结论)

| 路线 | 登录 Cookie | 转存 | 直链能力边界 | 实证来源 |
|---|---|---|---|---|
| **A 完全免登录(游客)** | **不带** | 不转存 | **小文件可以**(夸克约 ≤50MB,风控浮动);大文件被 23018 拒绝后无解,只能升级到 B/C | ym-pan `parse.js` L451-456(路线 A,注释署名"2026-11-10 新增,YunX 实测");token/detail 游客可用另有 quark_hub.py L157-203 全套实现 |
| **B 登录 Cookie,免转存** | 必带(整段,含 `__puus`) | 不转存 | 大文件也可以:96MB 客户端 UA + 登录 Cookie 直取成功、拉字节 206(ym-pan v1.9.0 实证);9.5GB 在会员账号成功(Quark-Yuan README)。**前提是客户端 UA**——网页 UA 即便带 Cookie 也被当游客档,大文件恒回 23018 | linkswift L9203;larryisthere L185-206;ym-pan `parse.js` L437-461;quark_hub.py L274-297 |
| **C 转存** | 必带 | `sharepage/save` → `task` → 新 fid | 主流稳定路线,无游客大小限制;gopeed-extension-quark 整个项目即此路线 | iGwkang/gopeed-extension-quark 全部 `src/quark/` 源码;ym-pan `parse.js` L463-489(路线 C) |

**对已知线索的归属澄清:**

- **iGwkang/gopeed-extension-quark 不是免转存实现,属于 C。** 其 README 原文:"扩展需要使用你自己的夸克网盘 Cookie 完成转存和取直链,不支持扫码登录或自动抓取 Cookie";`src/quark/net.js` 的 `quarkRequest` 对**每一个**请求(含 token/detail)都先 `assertCookieConfigured(cookie)`,缺 Cookie 或缺 `__puus` 直接抛错。它的分享流程 = 转存到根目录 `GopeedTemp` → 轮询任务 → 取链 → (默认)删除转存。它的参考价值在"取直链的完整请求细节 + 直链过期 `onStart` 自动刷新",不在免登录。
- **免转存的参考实现是:** linkswift(浏览器油猴)、ym-pan(服务端三路线编排)、larryisthere(纯 Python 单文件)。
- **A 路线(游客拿直链)目前只有 ym-pan 一家的实证**(但带具体日期与拉字节验证),实现前建议自测复核(见 13.7)。
- 31001/23018 这两个码确实出自"免转存直链"语境(linkswift 在 `file/download` 上实测),但 23018 的根因被后续项目(ym-pan v1.9.0、Quark-Yuan)锤定为 **UA 档位机制**,详见 13.4。

### 13.2 游客(无 Cookie)可用的接口边界

| 接口 | 游客可用? | 依据 |
|---|---|---|
| `share/sharepage/token`(拿 stoken) | ✅ 可用,无需任何 Cookie | quark_hub.py L157-170:`get_stoken` 全程不带 Cookie(headers 只有 UA/Origin/Referer/Accept,无 Cookie 字段),文件头注释明确"【无需登录】stoken 接口本身不校验登录态";CLI 的 `ls-share`/`tree-share` 命令标注"🔓 无需登录" |
| `share/sharepage/detail`(列文件) | ✅ 可用,无需任何 Cookie | quark_hub.py L172-203:`get_share_detail` 同样无 Cookie,翻页用 `metadata._total` |
| `file/download`(免转存取直链) | ⚠️ **小文件可以,大文件 23018** | ym-pan `parse.js` L451-456:不带登录 Cookie、body 带 `pwd_id/stoken`,"小文件(夸克约 ≤50MB,风控浮动)直接出链,不占自己网盘空间";失败(多为大文件 23018)自动回落登录路线 |

quark_hub.py 的游客请求头(无 Cookie 的完整可用组合,quark_hub.py L84-96):

```python
{
    "User-Agent": UA_WEB,          # 普通(浏览器类)UA 即可,不必客户端 UA
    "Accept": "application/json, text/plain, */*",
    "Accept-Language": "zh-CN,zh;q=0.9",
    "Content-Type": "application/json",
    "Origin": "https://pan.quark.cn",
    "Referer": "https://pan.quark.cn/",
    # 无 Cookie 字段
}
```

> 注意区分:gopeed-extension-quark 调 token/detail **也带 Cookie**(`api.js` 里 token/detail 走 `pan.quark.cn` 域名 + net.js 统一注入 Cookie),但它需要 Cookie 是因为后续 save,不代表 token/detail 接口本身要求登录。

**detail 响应的两个此前未记录的字段**(quark_hub.py L187、L199 实际读取):

- `data.is_owner`:布尔,当前访问者是否为分享者本人(游客视角恒为 false,可用于自检)。
- 每条目 `include_items`:目录内条目计数(终于见到有实现真正读它;quark_hub 仅透传展示,未参与逻辑)。

### 13.3 免转存直链端点:就是 `file/download` 的"分享变体",没有独立的 share/sharepage/download

**本轮核对过的全部实现(gopeed-extension-quark、linkswift、ym-pan、larryisthere、quark_hub、quark-auto-save、OpenList、astrbot)没有一个使用 `share/sharepage/download` 之类的独立端点**;免转存取链统一打在 `file/download` 上,靠 body 多带三个字段区分场景。(不能证明该端点不存在,但没有任何开源实现依赖它——若要找,结论就是:不用找。)

端点与 query 两种等价写法(均有成功实证):

```
# 写法 1:linkswift(L647)/ larryisthere(L188-191)——带 entry=ft
POST https://drive-pc.quark.cn/1/clouddrive/file/download?entry=ft&fr=pc&pr=ucpro

# 写法 2:ym-pan(L443)/ quark-auto-save / quark_hub——不带 entry,带 __dt/__t
POST https://drive-pc.quark.cn/1/clouddrive/file/download
     ?pr=ucpro&fr=pc&uc_param_str=&__dt=<600~9600随机>&__t=<当前毫秒>
```

- `entry=ft` 的语义未确认(linkswift/larryisthere 带、ym-pan/quark-auto-save 不带,两种都出链);从网页前端扒来的场景标记,推测非必需。
- `__dt/__t`:ym-pan L396-397 注释强调"必须每次请求新鲜生成,老实现模块加载时算一次终身复用,属可疑暗病(2026-11-10 对照现行实现修正)"。数值本身无签名意义(见 1.5 节),新鲜生成即可。

**body 字段(三个实现交叉一致):**

```json
{
  "fids":       ["<分享内文件 fid>"],
  "fids_token": ["<该文件的 share_fid_token>"],   // ← 字段名是 fids_token(单数 token),转存接口里才是 fid_token_list
  "pwd_id":     "<分享ID>",
  "stoken":     "<sharepage/token 拿到的 stoken>"
}
```

| 实现 | Cookie | UA | query | 来源 |
|---|---|---|---|---|
| ym-pan 路线 A(游客) | **无** | 客户端 UA | pr/fr/__dt/__t | `parse.js` L442-456:`dlCall(null, {...})`,null 即不带会话罐 |
| ym-pan 路线 B(登录直取) | 登录 Cookie(滚动 __puus) | 客户端 UA | 同上 | `parse.js` L457-461 |
| linkswift(分享页) | 网页会话 Cookie(document.cookie 自动带) | 客户端 UA | entry=ft&fr=pc&pr=ucpro | `linkswift.user.js` L9203,批量 15 个/次、批间 sleep 1000ms(L9136/L9171) |
| larryisthere | 登录 Cookie(getpass 输入,必填) | 客户端 UA(仅此请求覆盖) | entry=ft&fr=pc&pr=ucpro | `quark_download.py` L185-206 |

响应仍是 `data` 数组,直链字段 `download_url`(ym-pan L448:`r.data.data[0].download_url`;larryisthere L372:`info.get("download_url")`)。

**关键差异对比:转存后的取链 body 只能是 `{fids}`。** ym-pan L487-488 注释原文:"转存件已是自己盘里的文件:取链 body 只能有 fids(现行实现口径);带 pwd_id/stoken/fids_token 会被上游拒——这是「转存成功但取链失败」的另一嫌疑(2026-11-10 复测后修正)"。即:

- 分享内文件(免转存):`{fids, fids_token, pwd_id, stoken}`
- 自己网盘文件(转存后/自己目录):`{fids}`(多带分享三字段反而被拒)

### 13.4 错误码 31001/23018 的精确口径 + UA 档位机制(本轮最重要的修正)

**UA 档位机制(ym-pan v1.9.0 版本史原文,2026-11-10~11 实证):**

> "此前一个 96MB 文件三条路线全灭,逐项诊断实锤根因是 `file/download` 用了网页 UA 被当游客档(23018 大小限制)——改官方 PC 客户端 UA 后登录直取成功、拉字节 206。"

交叉印证:

- Quark-Yuan README:"用客户端 UA(`quark-cloud-drive/…`)调官方接口拿真实直链;**浏览器 UA 只会拿到 23018 下载超限**"。
- quarkdownloaderpro README 功能表:"绕过限速机制——使用特殊UA,绕过夸克23018错误";其"特殊 UA"即 `quark_client.rs` 里的 `USER_AGENT = ...quark-cloud-drive/2.5.20 Chrome/100.0.4896.160 Electron/18.3.5.4...`(与 gopeed-extension-quark `constants.js` 完全同串)。
- quark_hub.py L274-297 的老口径:`file/download` 先用网页 UA,收到 23018 就**切 Electron 客户端 UA 重试一次**(注释:"原项目逻辑"),额外 query 参数 `sys=win32&ve=2.5.56&ut=&guid=`。
- 老口径补注:ym-pan v1.9.0 之后社区共识是**取链请求一开始就上客户端 UA**,不必先撞一次 23018。

社区在用的客户端 UA(均为 `quark-cloud-drive/<版本> Chrome/<版本> Electron/<版本> ... Channel/pckk_other_ch` 形态,版本号各家略有差异、均有成功案例):

| UA 串 | 使用方 | 来源文件 |
|---|---|---|
| `quark-cloud-drive/2.5.20 Chrome/100.0.4896.160 Electron/18.3.5.4-b478491100` | gopeed-extension-quark(全程)、quarkdownloaderpro(全程) | gopeed `src/quark/constants.js`;quarkdownloaderpro `src-tauri/src/quark_client.rs` |
| `quark-cloud-drive/3.20.0 Chrome/112.0.5615.165 Electron/24.1.3.8` | linkswift(取链+下载)、ym-pan(取链+下载)、larryisthere(取链+下载) | linkswift L645;ym-pan `parse.js` L439-440;larryisthere L43-49 |
| `quark-cloud-drive/3.14.2 Chrome/112.0.5615.165 Electron/24.1.3.8` | GeZi-downloader(取链 ApiUa + 下载 DlUa 同族) | GeZi `QuarkConstants.cs` |
| `quark-cloud-drive/2.5.56 Chrome/100.0.4896.160 Electron/18.3.5.12-a038f7b798` | quark_hub.py(23018 兜底切换用) | quark_hub.py L67-71 |

**错误码汇总(仅列本轮新实证/新冲突的):**

| code | 接口 | 含义 | 来源 |
|---|---|---|---|
| 23018 | `file/download` | **超出大小限制的档位码**:游客/游客档(网页 UA)约 50MB 上限(ym-pan 错误映射原文:"文件超出大小限制(游客约 50MB;已登录仍被限多为账号会员档限制,建议用官方 App/客户端打开这个文件)");message 内含 `[32位fid]` 可定位具体文件 | linkswift L9206-9209;ym-pan L449;Quark-Yuan README |
| 31001 | `file/download` | **未登录 / 会话无效**("请先登录网盘") | linkswift L9204-9205 |
| 31001 | `share/sharepage/token` | **⚠️ 同号不同义:该分享需要提取码**("此分享需要提取码,请在链接末尾加上 ?pwd=提取码") | gopeed-extension-quark `src/quark/api.js` `apiGetToken` |
| 31002 | `share/sharepage/token` | 分享链接已失效或被取消 | goped `api.js`(同上函数) |
| 21001 | `file/download`(分享直取) | 分享小文件直取被拒(ym-pan v1.2.6 巡检实录:"测试分享的小文件直取被夸克拒(21001)");精确触发条件未确认 | ym-pan README 版本史 v1.2.6(2026-11-07) |
| 40001 / 10000 | 任意(带 Cookie 请求) | Cookie 已失效或登录过期,需重新获取 | gopeed-extension-quark `src/quark/net.js` `quarkRequest` |
| 32003 | `task`(转存轮询) | 转存失败:网盘容量不足 | quark_hub.py L270-271 |
| 41007 | `share/sharepage/token` | ⚠️ 冲突记录:ym-pan L420 错误映射为"提取码不正确";而 wlor0623/quark-api README 记为"share not exist(分享不存在/已失效)"。两家说法不一致,按 message 文本判定更稳 | ym-pan `parse.js` L420;wlor0623/quark-api README |
| (对照) 31001 | wlor0623/quark-api 家族 | "invalid token(access_token 失效)"——注意该仓库是 **OAuth 风格的另一套 API**(req_id/x-pan- 签名头),同数值码与 drive-pc clouddrive 家族含义可能无关,勿混用 | wlor0623/quark-api README 错误码表 |

> **判错实践(多项目一致):同数值 code 在不同接口语义不同(31001 在 token=要提取码、在 download=未登录),必须 code+message 组合判断,优先信 message 中文关键字。**这与既有 10.2 节 astrbot 策略一致。

### 13.5 C 路线参考:gopeed-extension-quark 的完整取链细节(全部需要 Cookie)

流程(resolve.js `createResolveHandler` → transfer.js `processSmartChunks`):

```
① 校验 Cookie(必须含 __puus,cookie.js assertCookieConfigured)
② POST pan.quark.cn/1/clouddrive/share/sharepage/token?pr=ucpro&fr=pc   body {pwd_id, passcode}
   —— 注意:token/detail 走 pan.quark.cn 域名;save/task/download 走 drive-pc.quark.cn(api.js)
③ GET  pan.quark.cn/1/clouddrive/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id&stoken&pdir_fid&_page&_size=100
   &_sort=file_type:asc,updated_at:desc     (翻页到取完,walk.js 递归子目录)
④ GET  drive-pc.quark.cn/1/clouddrive/member?pr=ucpro&fr=pc&fetch_subscribe=true&fetch_identity=true
   → total_capacity / use_capacity,算可用空间(apiGetAvailableSpace)
⑤ 空间分批(transfer.js buildChunks):每批 ≤ 可用空间-100MB 安全垫(SAFE_BUFFER_BYTES);
   查不到容量时按默认 50 个/批(DEFAULT_CHUNK_FILE_COUNT)
⑥ 每批:ensureGopeedTempFid(file/sort 列根目录找 GopeedTemp,没有则 POST /file {pdir_fid:"0", file_name, dir:true} 建目录)
   → POST /share/sharepage/save  {fid_list, fid_token_list, to_pdir_fid, pwd_id, stoken, pdir_fid:"0", scene:"link"}
   → GET  /task?task_id&pr=ucpro&fr=pc  1s 间隔轮询,status 2=完成取 save_as.save_as_top_fids,status 3=失败("云端空间满或触发风控")
   → POST /file/download  body {fids: 新fid数组}   (code 23018 → 抛"账号触发风控,请稍后重试")
   → 直链与源文件匹配(matchDownloadLinkIndexes:文件名+size → size → fid → 等长按下标兜底)
   → (默认)POST /file/delete {action_type:2, filelist, exclude_fids:[]} 清理本批
⑦ 交给 Gopeed 的下载头(resolve.js buildFileEntries):extra.header = {User-Agent: 客户端UA, Cookie: 配置Cookie, Referer: https://pan.quark.cn/}
```

`onStart` 直链过期刷新(start.js `handleStart`,值得抄):

1. 先看直链 URL 里的 `Expires`/`expires` query 参数(秒级)是否已过 → 直链 URL 自带过期时间戳,可**本地预判过期**;
2. 不确定时发 `Range: bytes=0-0` 探测,HTTP 2xx~3xx 视为有效(即 CDN 支持 Range,206 可用);
3. 过期后:任务 labels 里存了 `fid`(转存后新 fid)就重新 `file/download {fids}` 直接刷;文件已删(source=share)则用 labels 里的 `shareFid/shareFidToken/pwd_id/stoken` **重新转存单个文件再取链再删**;
4. `net.js` 每个响应都 `updatePuusFromSetCookie`(Set-Cookie 滚动更新 `__puus`,cookie.js 合并持久化到 gopeed.storage)。

### 13.6 直链下载阶段:Range 多连接能否叠加限速 + 请求头要求

**多连接 Range 分段有效,速度可叠加(服务端按"单连接"限速,不按"单文件"):**

| 实测口径 | 数据 | 来源 |
|---|---|---|
| 单连接被限速的量级 | CLI 兜底单连接 **~100KB/s** | Quark-Yuan README L174("引擎兜底的 `quark-drive download --id` 是单连接(~100KB/s)") |
| 8 连接 Range 实测 | **≈14 MB/s**(会员账号,9.5GB 文件) | Quark-Yuan README L6 |
| 油猴内置多线程 | 4~16 线程分片,大文件流式直写;"普通(非 SVIP)账号服务端仍存在单连接限速,多线程并发可显著优于浏览器单线程;SVIP 可跑满宽带" | Greasy Fork 606245 脚本描述页 |
| Gopeed 扩展建议值 | "建议任务设置连接数设为 256,以改善夸克直链的下载速度;实际速度仍取决于网络和账号限制" | iGwkang/gopeed-extension-quark README |
| aria2 口径 | `-x16 -s16` 多连接绕过单连接限速 | quark-tracker(既有 7 节已录) |
| 桌面端口径 | Rust 128 线程,≥10MB 文件自动启用 Range 分片,小文件回退单线程 | quarkdownloaderpro README |
| Range 探活可行 | `Range: bytes=0-0` 探测直链有效性,2xx~3xx 即有效(206 可用) | gopeed-extension-quark `start.js` `isDownloadUrlExpired` |

工程细节(Quark-Yuan README):按 `range_size` 切片、N 路 Range 并发、按 offset 写入、断点续传(`.qh.json`);**下载中途 412/403 → 自动重新取直链再续**(直链失效在多连接下载中段的典型表现);文件夹整包时按连接预算调度(每 8MB 一路、默认 8 路封顶、8 文件并发)。

**直链下载必须带的请求头(按路线区分):**

| 路线 | 必需头 | 依据 |
|---|---|---|
| A 游客直链 | **仅 `User-Agent: 客户端UA`**(ym-pan 游客路线返回给下载器的 headers 只有 UA,无 Cookie、无 Referer) | ym-pan `parse.js` L455:`headers: { 'User-Agent': DL_UA }` |
| B/C 登录态直链 | `Cookie`(账号 Cookie + download 接口响应 Set-Cookie 的最新 `__puus`)+ `User-Agent`(客户端 UA,与取链时一致) | quark-tracker 403 实证(既有 7 节);linkswift L9180-9182 aria2/cURL 模板(`--header Cookie:${document.cookie}` + UA);ym-pan L493(`headers: { Cookie: jar.str(), 'User-Agent': DL_UA }`) |
| Referer | 建议带、非强制(quark-auto-save 不带也跑通,既有 1.3 节;linkswift/Gopeed 扩展都带 `https://pan.quark.cn/`) | 既有文档 + 本轮无反例 |

**UA 一致性警告(GeZi-downloader `QuarkConstants.cs` 注释口径,依据 QuarkDownloader 油猴脚本实践):"夸克 CDN 会对『取链时声明的客户端身份』与『实际下载时的身份』做一致性校验:取链用客户端 UA、下载却换成浏览器 UA,等于自证非客户端,更容易被判定为盗链而降速或 412。取链/下载统一为客户端 UA 才是完整闭环。"**(该机制为社区推断+实践口径,非官方文档,标注:方向可信、精确阈值未确认。)

游客直链(路线 A)下载时是否同样校验 UA 一致性:未确认(ym-pan 取链与下载都带客户端 UA,没有做过换 UA 对照实验)。

### 13.7 本轮新增未确认项(在既有 12 节 9 项之外)

10. **游客免转存路线(路线 A)的稳定性与配额细节** —— 仅 ym-pan 一家实证(2026-11-10,YunX 实测 + 版本史);"约 ≤50MB"是 ympan 的模糊口径("风控浮动"),确切阈值、按 IP/按分享/按文件的计数维度、是否会因无 Cookie 直接 31001,均未实测。
11. **31001 在 `file/download` 上的精确触发条件** —— linkswift 在浏览器无登录态时实测到(提示"请先登录"),但 ym-pan 完全无 Cookie 却能拿小文件直链;两者并存的边界(文件大小?分享风控标记?浏览器访客 Cookie 的作用?)未确认。
12. **`entry=ft` 参数语义** —— 两类写法(带/不带)均实证可用,但参数本身的含义与是否影响风控未确认。
13. **21001 错误码的完整含义** —— 仅 ym-pan v1.2.6 巡检实录一句("测试分享的小文件直取被夸克拒(21001)"),触发条件与是否仍存在未确认。
14. **41007 的归属冲突** —— ym-pan(token 接口)映射"提取码不正确" vs wlor0623/quark-api 记"share not exist";两家均未附原始响应样本,实现时按 message 文本判。
15. **游客直链的 CDN 域名与有效期** —— 未见过游客直链样本(登录态样本为 `dl-pc-zb.drive.quark.cn` / `dl-pc-zb.pds.quark.cn`,见 7 节);ym-pan 仅说"有时效,过期重新解析"。直链 URL 带 `Expires` 参数可解析(gopeed start.js),但游客/登录两种链接的时长数值均未实测。
16. **多连接分片的"叠加限速"上限与连接数最优值** —— 只有散点实测(8 连接≈14MB/s@会员、aria2 -x16、Gopeed 建议 256、桌面端 128 线程),无系统对照数据;不同账号档位(非会员/会员/SVIP)下的最优点未确认。
17. **`file/download` 额外 query 参数 `sys=win32&ve=2.5.56&ut=&guid=`**(quark_hub.py 使用)的作用与必要性未确认(其余实现不带也成功)。

### 附:UC 网盘同构提醒

ym-pan `quarkFamily('drive-pc.quark.cn','ucpro','夸克')` 与 `quarkFamily('pc-api.uc.cn','UCBrowser','UC')` 是同一套代码换域名/pr/UA(ym-pan `parse.js` L500-501;linkswift `$uc` L658-673):UC 取链端点 `https://pc-api.uc.cn/1/clouddrive/file/download?entry=ft&fr=pc&pr=UCBrowser`,UA 换 `uc-cloud-drive/2.5.20 ... Electron/18.3.5.4-b478491100`。三路线与错误码口径与夸克一致(ym-pan 同函数实现,游客 50MB 上限口径同样适用)。
