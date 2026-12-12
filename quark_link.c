/* QuarkLink v2 — 夸克/百度网盘分享 → 直链导出 + 多线程下载 (纯 Win32)
 * 免登录优先:游客 token → 免转存直链 → 16 线程 Range 并发下载
 * 降级:游客被拦时用设置里的夸克 Cookie 走转存流程;百度直链需 BDUSS
 */
#define UNICODE
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commctrl.h>
#include <winhttp.h>
#include <shlobj.h>
#include <commdlg.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include <time.h>

static char* bd_urlencode(const char* s);

#pragma comment(lib, "comctl32.lib")

#define UA_W L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome-126.0.0.0 Safari/537.36"
#define UA_A "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome-126.0.0.0 Safari/537.36"
/* 夸克官方 PC 客户端 UA:file/download 取链与直链下载必须用它(网页 UA 会被当游客档,大文件 23018) */
#define UA_CLIENT_A "quark-cloud-drive/3.20.0 Chrome/112.0.5615.165 Electron/24.1.3.8"
#define UA_CLIENT_W L"quark-cloud-drive/3.20.0 Chrome/112.0.5615.165 Electron/24.1.3.8"

#define WM_APP_STATUS   (WM_APP+1)
#define WM_APP_ERR      (WM_APP+2)
#define WM_APP_DIR_DONE (WM_APP+3)
#define WM_APP_ADD_LINK (WM_APP+4)
#define WM_APP_BUSY     (WM_APP+5)

#define ID_LINK     100
#define ID_CODE     101
#define ID_PARSE    102
#define ID_CRED     103
#define ID_UP       104
#define ID_REFRESH  105
#define ID_SELALL   106
#define ID_SELNONE  107
#define ID_GETLNK   108
#define ID_COPYALL  109
#define ID_ARIA     110
#define ID_DOWNLOAD 111
#define ID_CLEARRES 112
#define ID_FILELIST 113
#define ID_RESLIST  114
#define ID_STATUS    115

#define MAX_FILES 2048
#define MAX_LINKS 512
#define MAX_DEPTH 32

static HINSTANCE g_hInst;
static HWND g_hMain, g_hLink, g_hCode, g_hCredBtn, g_hCredLbl, g_hParse;
static HWND g_hUp, g_hRefresh, g_hSelAll, g_hSelNone, g_hGetLnk;
static HWND g_hFileList, g_hResList;
static HWND g_hCopyAll, g_hAria, g_hDl, g_hClearRes, g_hStatus;
static HFONT g_font;

static char g_qk_cookie[32768];      /* 夸克 Cookie(utf-8, 可选) */
static char g_bduss[32768];          /* 百度 Cookie 串(整串,自动白名单过滤) */

typedef struct {
    char fid[80];        /* 夸克:fs fid;百度:文件 fs_id 或目录 path */
    char name[1024];
    char sft[80];        /* share_fid_token */
    int category;
    long long size;
    int is_dir;         /* 0 文件 1 目录 2 上级 */
    int count;
} FileItem;
static FileItem g_files[MAX_FILES];
static int g_file_count;
static int g_is_baidu;                 /* 当前分享来源 */

typedef struct { char name[1024]; char url[4096]; } LinkItem;
static LinkItem g_links[MAX_LINKS];
static int g_link_count;

typedef struct { char fid[80]; char name[256]; } DirEnt;
static DirEnt g_dir_stack[MAX_DEPTH];
static int g_dir_depth;

static char g_pwd_id[64], g_stoken[1024], g_passcode[32];
static char g_cur_dir[80] = "0";
static char g_temp_fid[80] = "";
static volatile LONG g_busy = 0;

/* 百度会话 */
static char g_bd_surl_full[64], g_bd_surl_bare[64];
static char g_bd_shareid[32], g_bd_uk[32];
static char g_bd_bdclnd[512];

/* ---------------- 基础 ---------------- */
static char* heapdup(const char* s) { size_t n = strlen(s) + 1; char* p = malloc(n); if (p) memcpy(p, s, n); return p; }

static wchar_t* utf8_to_w(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w = malloc((size_t)n * 2);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static char* w_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* s = malloc(n);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

static void PostStatus(const char* utf8) { PostMessageW(g_hMain, WM_APP_STATUS, 0, (LPARAM)heapdup(utf8)); }
static void PostErr(const char* utf8)   { PostMessageW(g_hMain, WM_APP_ERR, 0, (LPARAM)heapdup(utf8)); }

static void fmt_size(long long v, wchar_t* out, int cch) {
    if (v >= 1024LL * 1024 * 1024) swprintf(out, cch, L"%.2f GB", v / 1073741824.0);
    else if (v >= 1024 * 1024)     swprintf(out, cch, L"%.1f MB", v / 1048576.0);
    else if (v >= 1024)           swprintf(out, cch, L"%.1f KB", v / 1024.0);
    else                           swprintf(out, cch, L"%lld B", v);
}

/* ---------------- HTTP:ua/cookie 可指定 ---------------- */
typedef struct { DWORD http_status; char* body; } HttpResult;

static HttpResult http_request2(const wchar_t* method, const char* url_utf8, const char* body,
                                const wchar_t* ua_override, const char* cookie_utf8) {
    HttpResult r; ZeroMemory(&r, sizeof r);
    wchar_t* url = utf8_to_w(url_utf8);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    wchar_t host[256], path[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = path;  uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) { free(url); return r; }

    HINTERNET ses = WinHttpOpen(ua_override ? ua_override : UA_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(url); return r; }
    WinHttpSetTimeouts(ses, 15000, 15000, 30000, 30000);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(url); return r; }
    DWORD fl = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, method, path, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, fl);
    if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(url); return r; }

    wchar_t hdr[40960];
    int off = swprintf(hdr, 40960, L"Referer: https://pan.quark.cn/\r\nContent-Type: application/json;charset=UTF-8\r\n");
    if (cookie_utf8 && cookie_utf8[0]) {
        wchar_t* cw = utf8_to_w(cookie_utf8);
        off += swprintf(hdr + off, 40960 - off, L"Cookie: %s\r\n", cw);
        free(cw);
    }
    DWORD blen = body ? (DWORD)strlen(body) : 0;
    WinHttpSendRequest(req, hdr, (DWORD)-1, (LPVOID)body, blen, blen, 0);
    WinHttpReceiveResponse(req, NULL);

    DWORD sc = 0, scsz = sizeof sc;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &sc, &scsz, WINHTTP_NO_HEADER_INDEX);
    r.http_status = sc;

    DWORD avail, rd;
    char buf[65536];
    size_t len = 0, cap = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        while (avail > 0) {
            DWORD chunk = avail < sizeof buf ? avail : (DWORD)sizeof buf;
            if (!WinHttpReadData(req, buf, chunk, &rd) || rd == 0) goto read_done;
            if (len + rd + 1 > cap) {
                cap = (cap ? cap * 2 : 65536);
                while (cap < len + rd + 1) cap *= 2;
                r.body = realloc(r.body, cap);
            }
            memcpy(r.body + len, buf, rd);
            len += rd;
            avail -= rd;
        }
    }
read_done:
    if (r.body) r.body[len] = 0;
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(url);
    return r;
}

/* ---------------- 夸克 API ---------------- */
static cJSON* qk_call(const char* method, const char* pathq, const char* body, int use_cookie) {
    char urla[4200];
    snprintf(urla, sizeof urla, "https://drive-pc.quark.cn/1/clouddrive%s", pathq);
    HttpResult r = http_request2(method[0] == 'P' ? L"POST" : L"GET", urla, body, NULL,
                                  use_cookie ? g_qk_cookie : NULL);
    cJSON* j = r.body ? cJSON_Parse(r.body) : NULL;
    free(r.body);
    return j;
}

static cJSON* api_check(cJSON* j, char* err, size_t errsz) {
    if (!j) { snprintf(err, errsz, "服务器响应无法解析"); return NULL; }
    cJSON* code = cJSON_GetObjectItem(j, "code");
    cJSON* msg  = cJSON_GetObjectItem(j, "message");
    cJSON* data = cJSON_GetObjectItem(j, "data");
    if (code && (int)code->valuedouble != 0) {
        snprintf(err, errsz, "接口错误 code=%lld %s",
                 (long long)code->valuedouble,
                 (msg && cJSON_IsString(msg) && msg->valuestring) ? msg->valuestring : "");
        return NULL;
    }
    if (!data) { snprintf(err, errsz, "响应缺少 data"); return NULL; }
    return data;
}

/* token:游客优先,失败带 Cookie 重试 */
static BOOL quark_get_token(const char* pwd_id, const char* passcode, char* stoken_out, size_t outsz,
                            char* err, size_t errsz) {
    char body[512];
    snprintf(body, sizeof body, "{\"pwd_id\":\"%s\",\"passcode\":\"%s\"}", pwd_id, passcode);
    for (int pass = 0; pass < 2; pass++) {
        int use_cookie = pass;                     /* 0 游客 1 Cookie */
        cJSON* j = qk_call("POST", "/share/sharepage/token?pr=ucpro&fr=pc", body, use_cookie);
        char lerr[512] = "";
        cJSON* data = api_check(j, lerr, sizeof lerr);
        BOOL ok = FALSE;
        if (data) {
            cJSON* st = cJSON_GetObjectItem(data, "stoken");
            if (st && cJSON_IsString(st) && st->valuestring && st->valuestring[0]) {
                snprintf(stoken_out, outsz, "%s", st->valuestring);
                ok = TRUE;
            } else snprintf(lerr, sizeof lerr, "响应缺少 stoken");
        }
        cJSON_Delete(j);
        if (ok) return TRUE;
        if (pass == 0) continue;                   /* 游客失败,试 Cookie */
        snprintf(err, errsz, "%s%s", lerr,
                 g_qk_cookie[0] ? "" : "(游客模式被拦,「凭据设置」里贴上夸克 Cookie 再试)");
        return FALSE;
    }
    return FALSE;
}

/* 分享列目录(游客优先) */
static BOOL load_share_dir(const char* pdir_fid, char* err, size_t errsz) {
    g_file_count = 0;
    if (strcmp(pdir_fid, "0") != 0) {
        snprintf(g_files[0].fid, 80, "%s", g_dir_depth > 0 ? g_dir_stack[g_dir_depth - 1].fid : "0");
        snprintf(g_files[0].name, 1024, "..");
        g_files[0].is_dir = 2; g_files[0].size = 0; g_files[0].count = 0;
        g_file_count++;
    }
    int page = 1;
    for (;;) {
        char pq[2048];
        snprintf(pq, sizeof pq,
            "/share/sharepage/detail?pr=ucpro&fr=pc&pwd_id=%s&stoken=%s&pdir_fid=%s"
            "&_page=%d&_size=100&_fetch_banner=0&_fetch_share=0&_fetch_total=1"
            "&_sort=file_type:asc,file_name:asc",
            g_pwd_id, g_stoken, pdir_fid, page);
        cJSON* j = qk_call("GET", pq, NULL, g_qk_cookie[0] ? 1 : 0);
        if (!j) { snprintf(err, errsz, "网络请求失败(列目录)"); return FALSE; }
        cJSON* data = api_check(j, err, errsz);
        if (!data) { cJSON_Delete(j); return FALSE; }
        cJSON* list = cJSON_GetObjectItem(data, "list");
        int added = 0;
        cJSON* it;
        cJSON_ArrayForEach(it, list) {
            if (g_file_count >= MAX_FILES) break;
            FileItem* f = &g_files[g_file_count];
            cJSON* v;
            v = cJSON_GetObjectItem(it, "fid");
            snprintf(f->fid, 80, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
            v = cJSON_GetObjectItem(it, "file_name");
            snprintf(f->name, 1024, "%s", (v && cJSON_IsString(v) && v->valuestring[0]) ? v->valuestring : "(未命名)");
            v = cJSON_GetObjectItem(it, "share_fid_token");
            snprintf(f->sft, 80, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
            v = cJSON_GetObjectItem(it, "category");
            f->category = v ? (int)v->valuedouble : 0;
            v = cJSON_GetObjectItem(it, "size");
            f->size = v ? (long long)v->valuedouble : 0;
            v = cJSON_GetObjectItem(it, "file");
            BOOL is_file = (v && cJSON_IsBool(v)) ? cJSON_IsTrue(v) : TRUE;
            v = cJSON_GetObjectItem(it, "dir_file_count");
            int dc = v ? (int)v->valuedouble : 0;
            f->is_dir = is_file ? 0 : 1;
            f->count = dc;
            g_file_count++; added++;
        }
        cJSON_Delete(j);
        if (added == 0) break;
        if (g_file_count >= MAX_FILES) break;
        page++;
        if (page > 200) break;
    }
    return TRUE;
}

/* 免转存直链:POST file/download,body 带分享三字段(fids/fids_token/pwd_id/stoken)
 * 游客(无 Cookie)仅单图片可过(31001 "guest only allows single image");
 * 带 Cookie + 客户端 UA 则大小通吃(网页 UA 会被当游客档)。 */
static int quark_share_file_download(char* const* fids, char* const* sfts, int n,
                                     LinkItem* out, int outcap, char* err, size_t errsz) {
    cJSON* fa = cJSON_CreateArray();
    cJSON* ta = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON_AddItemToArray(fa, cJSON_CreateString(fids[i]));
        cJSON_AddItemToArray(ta, cJSON_CreateString(sfts[i]));
    }
    char* fas = cJSON_PrintUnformatted(fa);
    char* tas = cJSON_PrintUnformatted(ta);
    cJSON_Delete(fa); cJSON_Delete(ta);
    char* body = malloc(strlen(fas) + strlen(tas) + 1400);
    snprintf(body, strlen(fas) + strlen(tas) + 1400,
        "{\"fids\":%s,\"fids_token\":%s,\"pwd_id\":\"%s\",\"stoken\":\"%s\"}",
        fas, tas, g_pwd_id, g_stoken);
    free(fas); free(tas);
    char pq[512];
    snprintf(pq, sizeof pq, "/1/clouddrive/file/download?pr=ucpro&fr=pc&uc_param_str=&__dt=%lld&__t=%lld",
             (long long)(600 + rand() % 9000), (long long)time(NULL) * 1000);
    char urla[700];
    snprintf(urla, sizeof urla, "https://drive-pc.quark.cn%s", pq);
    HttpResult r = http_request2(L"POST", urla, body, UA_CLIENT_W, g_qk_cookie[0] ? g_qk_cookie : NULL);
    free(body);
    if (!r.body) { snprintf(err, errsz, "file/download 网络失败"); return -1; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "file/download 响应解析失败"); return -1; }
    cJSON* code = cJSON_GetObjectItem(j, "code");
    long long c = code ? (long long)code->valuedouble : -1;
    cJSON* msg = cJSON_GetObjectItem(j, "message");
    if (c != 0) {
        snprintf(err, errsz, "免转存被拒 code=%lld %s%s",
                 c, (msg && cJSON_IsString(msg)) ? msg->valuestring : "",
                 c == 23018 ? "(超大小档位:游客档约50MB/网页UA=游客档;需 Cookie+客户端UA)" : "");
        cJSON_Delete(j);
        return -1;
    }
    cJSON* data = cJSON_GetObjectItem(j, "data");
    int cnt = 0;
    if (data && cJSON_IsArray(data)) {
        cJSON* it;
        cJSON_ArrayForEach(it, data) {
            if (cnt >= outcap) break;
            cJSON* v;
            v = cJSON_GetObjectItem(it, "file_name");
            snprintf(out[cnt].name, 1024, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
            v = cJSON_GetObjectItem(it, "download_url");
            snprintf(out[cnt].url, 4096, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
            if (out[cnt].url[0]) cnt++;
        }
    }
    cJSON_Delete(j);
    return cnt;
}

/* 免登录预览/试看流:sharepage/preview(PC 域)——返回 data[0].preview_url */
static int quark_preview_pc(const char* fid, const char* sft, char* url_out, size_t outsz,
                            char* err, size_t errsz) {
    char* fide = bd_urlencode(fid);
    char* sfte = bd_urlencode(sft);
    char pq[2048];
    snprintf(pq, sizeof pq,
        "https://drive-pc.quark.cn/1/clouddrive/share/sharepage/preview?pr=ucpro&fr=pc&pwd_id=%s&stoken=%s&fid_list=%s&fid_token_list=%s&_fetch_banner=0&_fetch_share=0&__dt=%lld&__t=%lld",
        g_pwd_id, g_stoken, fide, sfte, (long long)time(NULL) * 1000, (long long)time(NULL) * 1000);
    free(fide); free(sfte);
    HttpResult r = http_request2(L"GET", pq, NULL, NULL, NULL);
    if (!r.body) { snprintf(err, errsz, "preview 网络失败"); return -1; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "preview 响应解析失败"); return -1; }
    cJSON* data = api_check(j, err, errsz);
    int ok = -1;
    if (data && cJSON_IsArray(data) && cJSON_GetArraySize(data) > 0) {
        cJSON* it = cJSON_GetArrayItem(data, 0);
        cJSON* v = cJSON_GetObjectItem(it, "preview_url");
        if (v && cJSON_IsString(v) && v->valuestring[0]) {
            snprintf(url_out, outsz, "%s", v->valuestring);
            ok = 0;
        } else snprintf(err, errsz, "preview 无 preview_url");
    } else if (data) snprintf(err, errsz, "preview 响应为空");
    cJSON_Delete(j);
    return ok;
}

/* 免登录视频试看流:drive-h video_preview(需 x-clouddrive-st 头),120 秒试看 */
static int quark_video_preview_h5(const char* fid, const char* sft, char* url_out, size_t outsz,
                                  char* err, size_t errsz) {
    char* fide = bd_urlencode(fid);
    char* sfte = bd_urlencode(sft);
    char urla[2200];
    snprintf(urla, sizeof urla,
        "https://drive-h.quark.cn/1/clouddrive/share/sharepage/video_preview?pr=ucpro&fr=h5&pwd_id=%s&stoken=%s&fid=%s&fid_token=%s&__dt=%lld&__t=%lld",
        g_pwd_id, g_stoken, fide, sfte, (long long)time(NULL) * 1000, (long long)time(NULL) * 1000);
    free(fide); free(sfte);
    wchar_t* uw = utf8_to_w(urla);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    static wchar_t host[256], upath[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(uw, 0, 0, &uc)) { free(uw); snprintf(err, errsz, "URL 解析失败"); return -1; }
    HINTERNET ses = WinHttpOpen(UA_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(uw); snprintf(err, errsz, "网络失败"); return -1; }
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(uw); snprintf(err, errsz, "连接失败"); return -1; }
    HINTERNET req = WinHttpOpenRequest(con, L"GET", upath, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); snprintf(err, errsz, "请求创建失败"); return -1; }
    wchar_t* stw = utf8_to_w(g_stoken);
    wchar_t hdr[1300];
    swprintf(hdr, 1300, L"Referer: https://pan.quark.cn/\r\nContent-Type: application/json\r\nx-clouddrive-st: %s\r\n", stw);
    free(stw);
    WinHttpSendRequest(req, hdr, (DWORD)-1, NULL, 0, 0, 0);
    WinHttpReceiveResponse(req, NULL);

    size_t len = 0, cap = 0;
    char* bodyb = NULL;
    DWORD avail, rd;
    char buf[65536];
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        if (!WinHttpReadData(req, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &rd) || !rd) break;
        if (len + rd + 1 > cap) { cap = cap ? cap * 2 : 65536; bodyb = realloc(bodyb, cap); }
        memcpy(bodyb + len, buf, rd); len += rd;
    }
    if (bodyb) bodyb[len] = 0;
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(uw);

    int ok = -1;
    if (!bodyb) { snprintf(err, errsz, "video_preview 网络失败"); return -1; }
    cJSON* j = cJSON_Parse(bodyb);
    free(bodyb);
    if (!j) { snprintf(err, errsz, "video_preview 响应解析失败"); return -1; }
    cJSON* data = api_check(j, err, errsz);
    if (data) {
        cJSON* v = cJSON_GetObjectItem(data, "preview_url");
        if (v && cJSON_IsString(v) && v->valuestring[0]) {
            snprintf(url_out, outsz, "%s", v->valuestring);
            ok = 0;
        } else snprintf(err, errsz, "video_preview 无 preview_url");
    }
    cJSON_Delete(j);
    return ok;
}

/* 降级:转存流程(需 Cookie) */
static cJSON* quark_list_mydir(const char* pdir_fid, char* err, size_t errsz) {
    char pq[512];
    snprintf(pq, sizeof pq,
        "/file/sort?pr=ucpro&fr=pc&pdir_fid=%s&_page=1&_size=200&_sort=updated_at:desc", pdir_fid);
    cJSON* j = qk_call("GET", pq, NULL, 1);
    if (!j) { snprintf(err, errsz, "网络请求失败(列网盘目录)"); return NULL; }
    cJSON* data = api_check(j, err, errsz);
    if (!data) { cJSON_Delete(j); return NULL; }
    cJSON* list = cJSON_DetachItemViaPointer(data, cJSON_GetObjectItem(data, "list"));
    cJSON_Delete(j);
    return list;
}
static BOOL quark_mkdir(const char* pdir_fid, const char* name, char* fid_out, size_t outsz,
                        char* err, size_t errsz) {
    char body[512];
    snprintf(body, sizeof body,
        "{\"pdir_fid\":\"%s\",\"file_name\":\"%s\",\"dir_path\":\"\",\"dir_init_lock\":false}", pdir_fid, name);
    cJSON* j = qk_call("POST", "/file?pr=ucpro&fr=pc", body, 1);
    if (!j) { snprintf(err, errsz, "网络请求失败(建目录)"); return FALSE; }
    cJSON* data = api_check(j, err, errsz);
    BOOL ok = FALSE;
    if (data) {
        cJSON* v = cJSON_GetObjectItem(data, "fid");
        if (v && cJSON_IsString(v) && v->valuestring) { snprintf(fid_out, outsz, "%s", v->valuestring); ok = TRUE; }
        else snprintf(err, errsz, "建目录响应缺少 fid");
    }
    cJSON_Delete(j);
    return ok;
}
static BOOL quark_save(const char* to_pdir_fid, char* const* fids, int n, char* task_out, size_t outsz,
                       char* err, size_t errsz) {
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(fids[i]));
    char* arrs = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    char* body = malloc(strlen(arrs) + 2048);
    snprintf(body, strlen(arrs) + 2048,
        "{\"fid_list\":%s,\"fid_token\":\"%s\",\"to_pdir_fid\":\"%s\",\"pwd_id\":\"%s\",\"stoken\":\"%s\"}",
        arrs, g_stoken, to_pdir_fid, g_pwd_id, g_stoken);
    free(arrs);
    cJSON* j = qk_call("POST", "/share/sharepage/save?pr=ucpro&fr=pc", body, 1);
    free(body);
    if (!j) { snprintf(err, errsz, "网络请求失败(转存)"); return FALSE; }
    cJSON* data = api_check(j, err, errsz);
    BOOL ok = FALSE;
    if (data) {
        cJSON* v = cJSON_GetObjectItem(data, "task_id");
        if (v && cJSON_IsString(v) && v->valuestring) { snprintf(task_out, outsz, "%s", v->valuestring); ok = TRUE; }
        else snprintf(err, errsz, "转存响应缺少 task_id");
    }
    cJSON_Delete(j);
    return ok;
}
static BOOL quark_wait_task(const char* task_id, char* err, size_t errsz) {
    for (int i = 1; i <= 40; i++) {
        char pq[256];
        snprintf(pq, sizeof pq, "/task?pr=ucpro&fr=pc&task_id=%s&retry_index=%d", task_id, i);
        cJSON* j = qk_call("GET", pq, NULL, 1);
        if (j) {
            cJSON* data = api_check(j, err, errsz);
            if (data) {
                cJSON* st = cJSON_GetObjectItem(data, "status");
                int status = st ? (int)st->valuedouble : -1;
                cJSON_Delete(j);
                if (status == 2) return TRUE;
            } else { cJSON_Delete(j); return FALSE; }
        }
        Sleep(500);
    }
    snprintf(err, errsz, "转存任务超时");
    return FALSE;
}
static int quark_download_urls(char* const* fids, int n, LinkItem* out, int outcap,
                                char* err, size_t errsz) {
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(fids[i]));
    char* arrs = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    char* body = malloc(strlen(arrs) + 64);
    snprintf(body, strlen(arrs) + 64, "{\"fids\":%s}", arrs);
    free(arrs);
    cJSON* j = qk_call("POST", "/file/download?pr=ucpro&fr=pc", body, 1);
    free(body);
    if (!j) { snprintf(err, errsz, "网络请求失败(取直链)"); return -1; }
    cJSON* data = api_check(j, err, errsz);
    if (!data || !cJSON_IsArray(data)) {
        if (data) snprintf(err, errsz, "取直链响应不是数组");
        cJSON_Delete(j);
        return -1;
    }
    int cnt = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, data) {
        if (cnt >= outcap) break;
        cJSON* v;
        v = cJSON_GetObjectItem(it, "file_name");
        snprintf(out[cnt].name, 1024, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
        v = cJSON_GetObjectItem(it, "download_url");
        snprintf(out[cnt].url, 4096, "%s", (v && cJSON_IsString(v)) ? v->valuestring : "");
        if (out[cnt].url[0]) cnt++;
    }
    cJSON_Delete(j);
    return cnt;
}
static BOOL quark_delete(char* const* fids, int n, char* err, size_t errsz) {
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(fids[i]));
    char* arrs = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    char* body = malloc(strlen(arrs) + 128);
    snprintf(body, strlen(arrs) + 128, "{\"action_type\":2,\"filelist\":%s}", arrs);
    free(arrs);
    cJSON* j = qk_call("POST", "/file/delete?pr=ucpro&fr=pc", body, 1);
    free(body);
    if (!j) { snprintf(err, errsz, "网络请求失败(删除)"); return FALSE; }
    cJSON* data = api_check(j, err, errsz);
    cJSON_Delete(j);
    return data != NULL;
}

/* ---------------- 百度 API(实现依据 docs-baidu-api.md) ---------------- */
static const char* BD_SEND[] = { "BDUSS","STOKEN","BAIDUID","BDUSS_BFESS","BAIDUID_BFESS",
    "PTOKEN","PSTM","BIDUPSID","H_PS_PSSID","PSINO","ndut_fmt","PANWEB","PANPSC", NULL };

static void bd_cookie_hdr(const char* bduss_raw, const char* bdclnd, char* out, size_t outsz) {
    out[0] = 0;
    if (!bduss_raw || !bduss_raw[0]) return;
    size_t off = 0;
    const char* p = bduss_raw;
    while (*p) {
        const char* semi = strchr(p, ';');
        size_t seglen = semi ? (size_t)(semi - p) : strlen(p);
        char seg[512];
        if (seglen >= sizeof seg) seglen = sizeof seg - 1;
        memcpy(seg, p, seglen); seg[seglen] = 0;
        char* eq = strchr(seg, '=');
        if (eq) {
            *eq = 0;
            char* key = seg; while (*key == ' ') key++;
            for (int i = 0; BD_SEND[i]; i++) {
                if (_stricmp(key, BD_SEND[i]) == 0 && _stricmp(key, "BDCLND") != 0) {
                    off += snprintf(out + off, outsz - off, "%s%s=%s", off ? "; " : "", key, eq + 1);
                    break;
                }
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    if (bdclnd && bdclnd[0]) snprintf(out + off, outsz - off, "%sBDCLND=%s", off ? "; " : "", bdclnd);
}

static const char* bd_errno_msg(long long e) {
    switch (e) {
    case 0: return "成功";
    case -12: return "提取码错误";
    case -9: case 105: case 116: return "分享已失效";
    case 5: return "分享不存在或提取码错误";
    case 3: return "分享内容违规被屏蔽";
    case 10: return "分享已过期";
    case -20: return "触发验证码(浏览器打开一次该链接后再试)";
    case -6: return "BDUSS 已失效,请重新粘贴";
    case 9019: case 8001: case 9013: return "账号风控状态异常";
    case 12: return "单次转存文件数超限(非会员 500)";
    case 200025: return "分享凭证校验失败(重新解析)";
    case -33: return "目标目录不存在";
    case 110: return "服务器拒绝(稍后重试)";
    default: return "未知错误";
    }
}

static char* bd_urlencode(const char* s) {
    static const char* hex = "0123456789ABCDEF";
    size_t n = strlen(s);
    char* out = malloc(n * 3 + 1);
    char* p = out;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || strchr("-_.~", c)) *p++ = c;
        else { *p++ = '%'; *p++ = hex[c >> 4]; *p++ = hex[c & 15]; }
    }
    *p = 0;
    return out;
}

static BOOL bd_parse_surl(const char* url) {
    const char* m = strstr(url, "pan.baidu.com/s/");
    if (!m) return FALSE;
    m += strlen("pan.baidu.com/s/");
    int i = 0;
    while (*m && (isalnum((unsigned char)*m) || *m == '-' || *m == '_') && i < 60)
        g_bd_surl_full[i++] = *m++;
    g_bd_surl_full[i] = 0;
    snprintf(g_bd_surl_bare, sizeof g_bd_surl_bare, "%s",
             g_bd_surl_full[0] == '1' ? g_bd_surl_full + 1 : g_bd_surl_full);
    return i > 0;
}

/* 分享页 locals.mset 游客解析(仅无提取码链接) */
static int bd_mset_list(FileItem* files, int cap, char* err, size_t errsz) {
    char url[256];
    snprintf(url, sizeof url, "https://pan.baidu.com/s/%s", g_bd_surl_full);
    HttpResult r = http_request2(L"GET", url, NULL, NULL, NULL);
    if (!r.body) { snprintf(err, errsz, "分享页请求失败"); return -1; }
    char* p = strstr(r.body, "locals.mset(");
    if (!p) { free(r.body); snprintf(err, errsz, "分享页无内容(可能需要提取码/BDUSS)"); return -1; }
    p += strlen("locals.mset(");
    /* file_list 数组段 */
    char* fl = strstr(p, "\"file_list\"");
    if (!fl) fl = strstr(p, "file_list");
    if (!fl) { free(r.body); snprintf(err, errsz, "分享页缺 file_list"); return -1; }
    char* lb = strchr(fl, '[');
    if (!lb) { free(r.body); snprintf(err, errsz, "file_list 格式异常"); return -1; }
    /* 平衡括号提取 */
    int depth = 0; char* q = lb; char* end = NULL;
    for (; *q; q++) {
        if (*q == '[') depth++;
        else if (*q == ']') { depth--; if (!depth) { end = q; break; } }
    }
    if (!end) { free(r.body); snprintf(err, errsz, "file_list 截断"); return -1; }
    size_t seglen = (size_t)(end - lb + 1);
    char* seg = malloc(seglen + 1);
    memcpy(seg, lb, seglen); seg[seglen] = 0;
    free(r.body);

    /* 顺带抓 shareid / share_uk(供有 BDUSS 时用) */
    char* sid = strstr(p, "\"shareid\"");
    if (sid) {
        char* c = strchr(sid + 9, ':');
        if (c) snprintf(g_bd_shareid, sizeof g_bd_shareid, "%lld", strtoll(c + 1, NULL, 10));
    }
    char* suk = strstr(p, "\"share_uk\"");
    if (suk) {
        char* c = strchr(suk + 10, ':');
        if (c) snprintf(g_bd_uk, sizeof g_bd_uk, "%lld", strtoll(c + 1, NULL, 10));
    }

    cJSON* arr = cJSON_Parse(seg);
    free(seg);
    if (!arr || !cJSON_IsArray(arr)) { if (arr) cJSON_Delete(arr); snprintf(err, errsz, "file_list 解析失败"); return -1; }
    int cnt = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, arr) {
        if (cnt >= cap) break;
        cJSON* v;
        FileItem* f = &files[cnt];
        v = cJSON_GetObjectItem(it, "fs_id");
        long long fsid = v ? (long long)v->valuedouble : 0;
        v = cJSON_GetObjectItem(it, "isdir");
        int isdir = v ? (int)v->valuedouble : 0;
        v = cJSON_GetObjectItem(it, "path");
        const char* pth = (v && cJSON_IsString(v)) ? v->valuestring : "";
        v = cJSON_GetObjectItem(it, "server_filename");
        const char* nm = (v && cJSON_IsString(v)) ? v->valuestring : "";
        v = cJSON_GetObjectItem(it, "size");
        f->size = v ? (long long)v->valuedouble : 0;
        snprintf(f->name, 1024, "%s", nm[0] ? nm : (pth[0] ? pth : "(未命名)"));
        if (isdir) { snprintf(f->fid, 80, "%s", pth); f->is_dir = 1; }
        else { snprintf(f->fid, 80, "%lld", fsid); f->is_dir = 0; }
        f->count = 0;
        cnt++;
    }
    cJSON_Delete(arr);
    return cnt;
}

/* bd 通用 form POST */
static HttpResult bd_post(const char* url, const char* form_body, const char* bdclnd, const char* ua_a) {
    wchar_t* ua_w = utf8_to_w(ua_a);
    char ck[4096];
    bd_cookie_hdr(g_bduss, bdclnd, ck, sizeof ck);
    HttpResult r = http_request2(L"POST", url, form_body, ua_w, ck);
    free(ua_w);
    return r;
}

/* verify:提取码 -> BDCLND(需要 BDUSS) */
static BOOL bd_verify(const char* passcode, char* err, size_t errsz) {
    if (!g_bduss[0]) { snprintf(err, errsz, "带提取码的百度链接需要 BDUSS(「凭据设置」里粘贴)"); return FALSE; }
    char* pwd_e = bd_urlencode(passcode);
    char url[512], body[256];
    snprintf(url, sizeof url,
        "https://pan.baidu.com/share/verify?surl=%s&t=%lld&channel=chunlei&web=1&clienttype=0",
        g_bd_surl_bare, (long long)time(NULL) * 1000);
    snprintf(body, sizeof body, "pwd=%s&vcode=&vcode_str=", pwd_e);
    free(pwd_e);
    char ck_none[8] = "";
    char ck[4096];
    bd_cookie_hdr(g_bduss, "", ck, sizeof ck);
    /* verify 不带 BDCLND */
    HttpResult r = http_request2(L"POST", url, body, NULL, ck);
    (void)ck_none;
    if (!r.body) { snprintf(err, errsz, "verify 网络失败"); return FALSE; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "verify 响应解析失败"); return FALSE; }
    cJSON* eno = cJSON_GetObjectItem(j, "errno");
    long long e = eno ? (long long)eno->valuedouble : -999;
    /* randsk 字段或 Set-Cookie */
    g_bd_bdclnd[0] = 0;
    cJSON* randsk = cJSON_GetObjectItem(j, "randsk");
    if (randsk && cJSON_IsString(randsk) && randsk->valuestring[0])
        snprintf(g_bd_bdclnd, sizeof g_bd_bdclnd, "%s", randsk->valuestring);
    cJSON_Delete(j);
    if (e != 0) { snprintf(err, errsz, "%s (errno=%lld)", bd_errno_msg(e), e); return FALSE; }
    if (!g_bd_bdclnd[0]) {
        /* 从原始响应头拿:重新请求一次只为 cookie?WinHttp 不方便重放,简化:失败提示 */
        snprintf(err, errsz, "verify 未返回 randsk(分享凭证缺失)");
        return FALSE;
    }
    return TRUE;
}

/* wxlist:列分享文件(UA netdisk,shorturl 带 1) */
static int bd_wxlist(const char* dir, FileItem* files, int cap, char* err, size_t errsz) {
    char* dir_e = bd_urlencode(dir ? dir : "");
    char* pwd_e = bd_urlencode(g_passcode);
    char body[1024];
    snprintf(body, sizeof body,
        "&shorturl=%s&dir=%s&root=%d&pwd=%s&page=1&num=1000&order=time",
        g_bd_surl_full, dir_e, dir && dir[0] ? 0 : 1, pwd_e);
    free(dir_e); free(pwd_e);
    char ck[4096];
    bd_cookie_hdr(g_bduss, g_bd_bdclnd[0] ? g_bd_bdclnd : NULL, ck, sizeof ck);
    HttpResult r = http_request2(L"POST",
        "https://pan.baidu.com/share/wxlist?channel=weixin&version=2.2.2&clienttype=25&web=1",
        body, L"netdisk", ck);
    if (!r.body) { snprintf(err, errsz, "wxlist 网络失败"); return -1; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "wxlist 响应解析失败"); return -1; }
    cJSON* eno = cJSON_GetObjectItem(j, "errno");
    long long e = eno ? (long long)eno->valuedouble : -999;
    if (e != 0) { cJSON_Delete(j); snprintf(err, errsz, "%s (errno=%lld)", bd_errno_msg(e), e); return -1; }
    cJSON* data = cJSON_GetObjectItem(j, "data");
    if (!data) { cJSON_Delete(j); snprintf(err, errsz, "wxlist 缺 data"); return -1; }
    cJSON* v;
    v = cJSON_GetObjectItem(data, "shareid");
    if (v) snprintf(g_bd_shareid, sizeof g_bd_shareid, "%lld", (long long)v->valuedouble);
    v = cJSON_GetObjectItem(data, "uk");
    if (v) snprintf(g_bd_uk, sizeof g_bd_uk, "%lld", (long long)v->valuedouble);
    cJSON* list = cJSON_GetObjectItem(data, "list");
    int cnt = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, list) {
        if (cnt >= cap) break;
        FileItem* f = &files[cnt];
        v = cJSON_GetObjectItem(it, "fs_id");
        long long fsid = v ? (long long)v->valuedouble : 0;
        v = cJSON_GetObjectItem(it, "isdir");
        int isdir = v ? (int)v->valuedouble : 0;
        v = cJSON_GetObjectItem(it, "path");
        const char* pth = (v && cJSON_IsString(v)) ? v->valuestring : "";
        v = cJSON_GetObjectItem(it, "server_filename");
        const char* nm = (v && cJSON_IsString(v)) ? v->valuestring : "";
        v = cJSON_GetObjectItem(it, "size");
        f->size = v ? (long long)v->valuedouble : 0;
        snprintf(f->name, 1024, "%s", nm[0] ? nm : (pth[0] ? pth : "(未命名)"));
        if (isdir) { snprintf(f->fid, 80, "%s", pth); f->is_dir = 1; }
        else { snprintf(f->fid, 80, "%lld", fsid); f->is_dir = 0; }
        f->count = 0;
        cnt++;
    }
    cJSON_Delete(j);
    return cnt;
}

static char* bd_get_bdstoken(char* err, size_t errsz) {
    char url[256];
    snprintf(url, sizeof url,
        "https://pan.baidu.com/api/gettemplatevariable?clienttype=0&app_id=250528&fields=%%5B%%22bdstoken%%22%%2C%%22loginstate%%22%%5D");
    char ck[4096];
    bd_cookie_hdr(g_bduss, "", ck, sizeof ck);
    HttpResult r = http_request2(L"GET", url, NULL, NULL, ck);
    if (!r.body) { snprintf(err, errsz, "gettemplatevariable 网络失败"); return NULL; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "bdstoken 响应解析失败"); return NULL; }
    cJSON* eno = cJSON_GetObjectItem(j, "errno");
    cJSON* result = cJSON_GetObjectItem(j, "result");
    cJSON* bdt = result ? cJSON_GetObjectItem(result, "bdstoken") : NULL;
    cJSON* loginstate = result ? cJSON_GetObjectItem(result, "loginstate") : NULL;
    char* out = NULL;
    if (eno && (long long)eno->valuedouble == 0 && bdt && cJSON_IsString(bdt) && bdt->valuestring[0]
        && loginstate && (int)loginstate->valuedouble == 1) {
        out = heapdup(bdt->valuestring);
    } else {
        long long e = eno ? (long long)eno->valuedouble : -6;
        snprintf(err, errsz, "BDUSS 无效或已过期 (errno=%lld)", e);
    }
    cJSON_Delete(j);
    return out;
}

/* 转存到 /QLink-Baidu,返回 to path 列表 */
typedef struct { char path[1024]; char name[512]; } BdSaved;
static int bd_transfer(char* const* fsids, int n, BdSaved* out, int cap, const char* bdstoken,
                       char* err, size_t errsz) {
    /* fsidlist JSON 数组字符串 */
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(fsids[i]));
    char* arrs = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    char* fl_e = bd_urlencode(arrs);
    free(arrs);
    char* path_e = bd_urlencode("/QLink-Baidu");
    char body[8192];
    snprintf(body, sizeof body, "fsidlist=%s&path=%s", fl_e, path_e);
    free(fl_e); free(path_e);
    char url[512];
    snprintf(url, sizeof url,
        "https://pan.baidu.com/share/transfer?shareid=%s&from=%s&bdstoken=%s&ondup=newcopy&async=2&channel=chunlei&web=1&clienttype=0&app_id=250528",
        g_bd_shareid, g_bd_uk, bdstoken);
    /* Referer 用百度页 —— http_request2 固定夸克 referer,百度侧另发:用 bd_post(带 bdclnd cookie) */
    char ck[4096];
    bd_cookie_hdr(g_bduss, g_bd_bdclnd[0] ? g_bd_bdclnd : NULL, ck, sizeof ck);
    HttpResult r = http_request2(L"POST", url, body, NULL, ck);
    if (!r.body) { snprintf(err, errsz, "transfer 网络失败"); return -1; }
    cJSON* j = cJSON_Parse(r.body);
    free(r.body);
    if (!j) { snprintf(err, errsz, "transfer 响应解析失败"); return -1; }
    cJSON* eno = cJSON_GetObjectItem(j, "errno");
    long long e = eno ? (long long)eno->valuedouble : -999;
    if (e != 0) {
        cJSON_Delete(j);
        snprintf(err, errsz, "转存失败 %s (errno=%lld)", bd_errno_msg(e), e);
        return -1;
    }
    cJSON* extra = cJSON_GetObjectItem(j, "extra");
    cJSON* list = extra ? cJSON_GetObjectItem(extra, "list") : NULL;
    int cnt = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, list) {
        if (cnt >= cap) break;
        cJSON* v = cJSON_GetObjectItem(it, "to");
        if (v && cJSON_IsString(v)) snprintf(out[cnt].path, 1024, "%s", v->valuestring);
        v = cJSON_GetObjectItem(it, "to_fs_id");
        if (v) { (void)(long long)v->valuedouble; }
        /* 名字取 path 尾段 */
        const char* sl = strrchr(out[cnt].path, '/');
        snprintf(out[cnt].name, 512, "%s", sl ? sl + 1 : out[cnt].path);
        cnt++;
    }
    cJSON_Delete(j);
    return cnt;
}

/* PCS 单线程流式下载(UA pan.baidu.com,白名单 Cookie,断点续传) */
static BOOL bd_pcs_download(const char* pcs_path, const wchar_t* save_path, const char* name8) {
    char* pe = bd_urlencode(pcs_path);
    char url[4200];
    snprintf(url, sizeof url,
        "https://d.pcs.baidu.com/rest/2.0/pcs/file?method=download&app_id=250528&path=%s", pe);
    free(pe);
    char ck[4096];
    bd_cookie_hdr(g_bduss, "", ck, sizeof ck);

    /* 断点:已存在文件从末尾续 */
    long long offset = 0;
    HANDLE hf_pre = CreateFileW(save_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hf_pre != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; GetFileSizeEx(hf_pre, &sz);
        offset = sz.QuadPart;
        CloseHandle(hf_pre);
    }
    /* 注:Range 起点续传,由 http 层不支持动态 header——这里简化为整段重下(覆盖) */
    (void)offset;

    wchar_t* uw = utf8_to_w(url);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    static wchar_t host[256], upath[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(uw, 0, 0, &uc)) { free(uw); return FALSE; }
    HINTERNET ses = WinHttpOpen(L"pan.baidu.com", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(uw); return FALSE; }
    WinHttpSetTimeouts(ses, 15000, 15000, 60000, 0);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(uw); return FALSE; }
    DWORD fl = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", upath, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, fl);
    if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); return FALSE; }
    wchar_t ckw[9000];
    wchar_t ckww[9000];
    MultiByteToWideChar(CP_UTF8, 0, ck, -1, ckww, 9000);
    swprintf(ckw, 9000, L"Cookie: %s\r\n", ckww);
    WinHttpSendRequest(req, ckw, (DWORD)-1, NULL, 0, 0, 0);
    WinHttpReceiveResponse(req, NULL);
    DWORD sc = 0, scsz = sizeof sc;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &sc, &scsz, WINHTTP_NO_HEADER_INDEX);
    if (sc != 200 && sc != 206) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); return FALSE; }

    long long total = -1;
    DWORD tl = 0, tlsz = sizeof tl;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &tl, &tlsz, WINHTTP_NO_HEADER_INDEX))
        total = (long long)tl;

    HANDLE hf = CreateFileW(save_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); return FALSE; }
    char buf[65536];
    DWORD avail, rd, wr;
    long long done = 0;
    ULONGLONG last = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        if (!WinHttpReadData(req, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &rd) || rd == 0) break;
        if (!WriteFile(hf, buf, rd, &wr, NULL) || wr != rd) break;
        done += rd;
        ULONGLONG now = GetTickCount64();
        if (now - last > 900) {
            last = now;
            char msg[600];
            if (total > 0) snprintf(msg, sizeof msg, "下载 %s: %.1f/%.1f MB(百度非会员约 50KB/s)",
                                    name8, done / 1048576.0, total / 1048576.0);
            else snprintf(msg, sizeof msg, "下载 %s: %.1f MB", name8, done / 1048576.0);
            PostStatus(msg);
        }
    }
    CloseHandle(hf);
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(uw);
    return done > 0 && (total < 0 || done == total);
}

/* ---------------- 多线程下载器(16 连接 Range) ---------------- */
static BOOL http_download_single(const char* url_a, const wchar_t* save_path, const char* name8, int client_ua);
#define MT_THREADS 16
typedef struct {
    char url[4096];
    wchar_t path[520];
    long long start, end;
    long long done;
    BOOL ok;
} MtPart;
static MtPart g_mt[MT_THREADS];
static long long g_mt_size;
static volatile LONG64 g_mt_got;

static DWORD WINAPI mt_thread(LPVOID arg) {
    MtPart* p = (MtPart*)arg;
    wchar_t* uw = utf8_to_w(p->url);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    static wchar_t host[256], upath[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(uw, 0, 0, &uc)) { free(uw); p->ok = FALSE; return 0; }
    HINTERNET ses = WinHttpOpen(UA_CLIENT_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(uw); p->ok = FALSE; return 0; }
    WinHttpSetTimeouts(ses, 15000, 15000, 60000, 0);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(uw); p->ok = FALSE; return 0; }
    DWORD fl = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", upath, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, fl);
    if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); p->ok = FALSE; return 0; }
    wchar_t rng[64];
    swprintf(rng, 64, L"Range: bytes=%lld-%lld\r\n", p->start, p->end);
    WinHttpSendRequest(req, rng, (DWORD)-1, NULL, 0, 0, 0);
    WinHttpReceiveResponse(req, NULL);

    HANDLE hf = CreateFileW(p->path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); p->ok = FALSE; return 0; }
    LARGE_INTEGER sp; sp.QuadPart = p->start;
    SetFilePointerEx(hf, sp, NULL, FILE_BEGIN);

    char buf[262144];
    DWORD avail, rd, wr;
    long long seg = p->end - p->start + 1;
    ULONGLONG last = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        if (!WinHttpReadData(req, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &rd) || rd == 0) break;
        if (!WriteFile(hf, buf, rd, &wr, NULL) || wr != rd) break;
        p->done += rd;
        InterlockedAdd64(&g_mt_got, rd);
        ULONGLONG now = GetTickCount64();
        if (now - last > 700) {
            last = now;
            char msg[256];
            snprintf(msg, sizeof msg, "多线程下载: %.1f/%.1f MB",
                     (double)(LONG64)g_mt_got / 1048576.0, g_mt_size / 1048576.0);
            PostStatus(msg);
        }
        if (p->done >= seg) break;
    }
    CloseHandle(hf);
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(uw);
    p->ok = (p->done >= seg);
    return 0;
}

/* 探测直链:大小 + 是否支持 Range */
static BOOL mt_probe(const char* url, long long* size, BOOL* ranged) {
    wchar_t* uw = utf8_to_w(url);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    static wchar_t host[256], upath[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(uw, 0, 0, &uc)) { free(uw); return FALSE; }
    HINTERNET ses = WinHttpOpen(UA_CLIENT_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(uw); return FALSE; }
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(uw); return FALSE; }
    DWORD fl = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", upath, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, fl);
    wchar_t rng[] = L"Range: bytes=0-0\r\n";
    WinHttpSendRequest(req, rng, (DWORD)-1, NULL, 0, 0, 0);
    WinHttpReceiveResponse(req, NULL);
    DWORD sc = 0, scsz = sizeof sc;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &sc, &scsz, WINHTTP_NO_HEADER_INDEX);
    wchar_t cr[128]; DWORD crlen = 127;
    BOOL got_cr = WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                      cr, &crlen, WINHTTP_NO_HEADER_INDEX);
    DWORD cl = 0; DWORD cllen = sizeof cl;
    BOOL got_cl = WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                      WINHTTP_HEADER_NAME_BY_INDEX, &cl, &cllen, WINHTTP_NO_HEADER_INDEX);
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(uw);
    if (sc == 206 && got_cr) {
        /* bytes 0-0/NNNN */
        wchar_t* slash = wcsrchr(cr, L'/');
        if (slash) { *size = _wtoi64(slash + 1); *ranged = TRUE; return TRUE; }
    }
    if ((sc == 200) && got_cl) { *size = (long long)cl; *ranged = FALSE; return TRUE; }
    if (sc == 200 && !got_cl) { *size = -1; *ranged = FALSE; return TRUE; } /* chunked,单线程 */
    return FALSE;
}

static BOOL mt_download(const char* url, const wchar_t* save_path, const char* name8) {
    long long size = 0; BOOL ranged = FALSE;
    if (!mt_probe(url, &size, &ranged)) {
        PostStatus("探测直链失败(链接可能已过期)");
        return FALSE;
    }
    if (!ranged || size <= 0 || size < 4 * 1024 * 1024) {
        /* 小文件或不支持 Range:单连接 */
        if (size > 0 && size < 4 * 1024 * 1024)
            PostStatus("文件小,单连接下载...");
        return http_download_single(url, save_path, name8, 1);
    }
    PostStatus("16 线程并发下载(绕单连接限速)...");
    g_mt_size = size;
    g_mt_got = 0;
    int n = MT_THREADS;
    long long each = size / n;
    HANDLE hs[MT_THREADS];
    for (int i = 0; i < n; i++) {
        MtPart* p = &g_mt[i];
        snprintf(p->url, 4096, "%s", url);
        wcscpy(p->path, save_path);
        p->start = (long long)i * each;
        p->end = (i == n - 1) ? size - 1 : (p->start + each - 1);
        p->done = 0;
        p->ok = FALSE;
        hs[i] = CreateThread(NULL, 0, mt_thread, p, 0, NULL);
    }
    for (int i = 0; i < n; i++) WaitForSingleObject(hs[i], INFINITE), CloseHandle(hs[i]);
    BOOL allok = TRUE;
    for (int i = 0; i < n; i++) if (!g_mt[i].ok) allok = FALSE;
    if (allok) {
        char msg[256];
        snprintf(msg, sizeof msg, "✔ %s(%.1f MB)下载完成", name8, size / 1048576.0);
        PostStatus(msg);
    } else {
        PostStatus("部分分片失败,可重试(已按 Range 落盘部分)");
    }
    return allok;
}

/* 单连接下载(兼容路径) */
static BOOL http_download_single(const char* url_a, const wchar_t* save_path, const char* name8, int client_ua) {
    wchar_t* uw = utf8_to_w(url_a);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof uc);
    static wchar_t host[256], upath[4096];
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;  uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = upath; uc.dwUrlPathLength  = 4095;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(uw, 0, 0, &uc)) { free(uw); return FALSE; }
    HINTERNET ses = WinHttpOpen(client_ua ? UA_CLIENT_W : UA_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { free(uw); return FALSE; }
    WinHttpSetTimeouts(ses, 15000, 15000, 60000, 0);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    if (!con) { WinHttpCloseHandle(ses); free(uw); return FALSE; }
    DWORD fl = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", upath, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, fl);
    WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0);
    WinHttpReceiveResponse(req, NULL);
    DWORD sc = 0, scsz = sizeof sc;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &sc, &scsz, WINHTTP_NO_HEADER_INDEX);
    if (sc != 200 && sc != 206) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); return FALSE; }
    long long total = -1;
    DWORD tl = 0, tlsz = sizeof tl;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &tl, &tlsz, WINHTTP_NO_HEADER_INDEX))
        total = (long long)tl;
    HANDLE hf = CreateFileW(save_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); free(uw); return FALSE; }
    char buf[65536];
    DWORD avail, rd, wr;
    long long done = 0;
    ULONGLONG last = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        if (!WinHttpReadData(req, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &rd) || rd == 0) break;
        if (!WriteFile(hf, buf, rd, &wr, NULL) || wr != rd) break;
        done += rd;
        ULONGLONG now = GetTickCount64();
        if (now - last > 900) {
            last = now;
            char msg[600];
            if (total > 0) snprintf(msg, sizeof msg, "下载 %s: %.1f/%.1f MB (%d%%)",
                                     name8, done / 1048576.0, total / 1048576.0, (int)(done * 100 / total));
            else snprintf(msg, sizeof msg, "下载 %s: %.1f MB", name8, done / 1048576.0);
            PostStatus(msg);
        }
    }
    CloseHandle(hf);
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    free(uw);
    return done > 0 && (total < 0 || done == total);
}

/* ---------------- 凭据持久化 ---------------- */
static void cred_path(wchar_t* out, int cch) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t* p = wcsrchr(exe, L'\\');
    if (p) *p = 0;
    swprintf(out, cch, L"%s\\creds.txt", exe);
}
static void load_creds(void) {
    wchar_t p[MAX_PATH]; cred_path(p, MAX_PATH);
    FILE* f = _wfopen(p, L"rb");
    if (!f) return;
    char all[65536];
    size_t n = fread(all, 1, sizeof all - 1, f);
    all[n] = 0;
    fclose(f);
    char* sep = strstr(all, "\n===BD===\n");
    if (sep) {
        *sep = 0;
        snprintf(g_qk_cookie, sizeof g_qk_cookie, "%s", all);
        snprintf(g_bduss, sizeof g_bduss, "%s", sep + strlen("\n===BD===\n"));
    } else snprintf(g_qk_cookie, sizeof g_qk_cookie, "%s", all);
    for (char* q = g_qk_cookie; *q; q++) if (*q == '\r' || *q == '\n') *q = ' ';
    for (char* q = g_bduss; *q; q++) if (*q == '\r' || *q == '\n') *q = ' ';
}
static void save_creds(void) {
    wchar_t p[MAX_PATH]; cred_path(p, MAX_PATH);
    FILE* f = _wfopen(p, L"wb");
    if (!f) return;
    fwrite(g_qk_cookie, 1, strlen(g_qk_cookie), f);
    fwrite("\n===BD===\n", 1, 10, f);
    fwrite(g_bduss, 1, strlen(g_bduss), f);
    fclose(f);
}

/* ---------------- UI 辅助 ---------------- */
static BOOL CALLBACK set_font_enum(HWND c, LPARAM lp) { SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE); return TRUE; }

static wchar_t* get_edit_wtext(HWND h) {
    int n = GetWindowTextLengthW(h);
    wchar_t* s = malloc((size_t)(n + 1) * 2);
    GetWindowTextW(h, s, n + 1);
    return s;
}
static void ui_set_status(const char* utf8) {
    wchar_t* w = utf8_to_w(utf8);
    SetWindowTextW(g_hStatus, w);
    free(w);
}
static void ui_busy_update(void) {
    BOOL b = g_busy != 0;
    EnableWindow(g_hParse, !b);
    EnableWindow(g_hGetLnk, !b);
    EnableWindow(g_hUp, !b);
    EnableWindow(g_hRefresh, !b);
    EnableWindow(g_hDl, !b);
}
static void ui_refresh_files(void) {
    ListView_DeleteAllItems(g_hFileList);
    for (int i = 0; i < g_file_count; i++) {
        FileItem* f = &g_files[i];
        wchar_t* name = utf8_to_w(f->name);
        LVITEMW it; ZeroMemory(&it, sizeof it);
        it.mask = LVIF_TEXT; it.iItem = i; it.pszText = name;
        ListView_InsertItem(g_hFileList, &it);
        wchar_t sz[32];
        if (f->is_dir == 2)      wcscpy(sz, L"返回上级");
        else if (f->is_dir == 1) wcscpy(sz, L"目录(点击进入)");
        else                      fmt_size(f->size, sz, 32);
        ListView_SetItemText(g_hFileList, i, 1, sz);
        free(name);
    }
    wchar_t pathw[512];
    wcscpy(pathw, L"当前: /");
    for (int i = 0; i < g_dir_depth; i++) {
        wchar_t* d = utf8_to_w(g_dir_stack[i].name);
        if (i) wcscat(pathw, L"/");
        wcscat(pathw, d);
        free(d);
    }
    if (!g_pwd_id[0] && !g_bd_surl_full[0]) wcscpy(pathw, L"就绪(免登录模式,失败时在凭据设置里贴 Cookie/BDUSS)");
    SetWindowTextW(g_hStatus, pathw);
}
static void ui_add_link(int idx) {
    LinkItem* l = &g_links[idx];
    wchar_t* name = utf8_to_w(l->name);
    wchar_t* url  = utf8_to_w(l->url);
    LVITEMW it; ZeroMemory(&it, sizeof it);
    it.mask = LVIF_TEXT; it.iItem = idx; it.pszText = name;
    ListView_InsertItem(g_hResList, &it);
    ListView_SetItemText(g_hResList, idx, 1, url);
    ListView_SetCheckState(g_hResList, idx, TRUE);
    free(name); free(url);
}
static void ui_update_cred_lbl(void) {
    wchar_t t[160];
    swprintf(t, 160, L"凭据: %s%s",
             g_qk_cookie[0] ? L"夸克Cookie√" : L"夸克游客",
             g_bduss[0] ? L" · BDUSS√" : L" · BDUSS无");
    SetWindowTextW(g_hCredLbl, t);
}
static void set_clipboard_text(const char* utf8) {
    wchar_t* w = utf8_to_w(utf8);
    size_t bytes = (wcslen(w) + 1) * 2;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        memcpy(GlobalLock(h), w, bytes);
        GlobalUnlock(h);
        if (OpenClipboard(g_hMain)) {
            EmptyClipboard();
            SetClipboardData(CF_UNICODETEXT, h);
            CloseClipboard();
        } else GlobalFree(h);
    }
    free(w);
}

/* ---------------- Worker: 解析 ---------------- */
typedef struct { char pwd_id[64]; char passcode[32]; int is_baidu; } ParseArg;

static void worker_parse(void* arg) {
    ParseArg* a = (ParseArg*)arg;
    char err[512] = "";
    if (a->is_baidu) {
        if (!bd_parse_surl(a->pwd_id)) { PostErr("百度链接格式不对"); free(a); g_busy = 0; PostMessageW(g_hMain, WM_APP_BUSY, 0, 0); return; }
        snprintf(g_passcode, sizeof g_passcode, "%s", a->passcode);
        g_pwd_id[0] = 0;
        g_dir_depth = 0;
        PostStatus("读取百度分享...");
        int n = -1;
        if (!g_passcode[0]) {
            n = bd_mset_list(g_files, MAX_FILES, err, sizeof err);   /* 游客(无码链接) */
            if (n == 0) n = -1;
        }
        if (n < 0 && g_bduss[0]) {
            /* 有 BDUSS:verify + wxlist(支持提取码/子目录) */
            PostStatus("游客模式不适用,使用 BDUSS...");
            if (g_passcode[0] || 1) {
                if (!bd_verify(g_passcode, err, sizeof err)) { PostErr(err); free(a); g_busy = 0; PostMessageW(g_hMain, WM_APP_BUSY, 0, 0); return; }
                n = bd_wxlist("", g_files, MAX_FILES, err, sizeof err);
            }
        }
        if (n < 0) {
            if (!g_bduss[0]) snprintf(err, sizeof err, "此链接需要提取码或登录态:请在「凭据设置」粘贴百度 BDUSS");
            PostErr(err);
        } else {
            g_file_count = n;
            if (g_passcode[0]) {
                /* 有码链接顶部加".."由目录栈逻辑处理:根目录无上级 */
            }
            PostMessageW(g_hMain, WM_APP_DIR_DONE, 0, 0);
        }
        free(a);
        g_busy = 0;
        PostMessageW(g_hMain, WM_APP_BUSY, 0, 0);
        return;
    }

    /* 夸克 */
    PostStatus("获取分享 token(游客优先)...");
    if (!quark_get_token(a->pwd_id, a->passcode, g_stoken, sizeof g_stoken, err, sizeof err)) {
        PostErr(err);
    } else {
        snprintf(g_pwd_id, sizeof g_pwd_id, "%s", a->pwd_id);
        snprintf(g_passcode, sizeof g_passcode, "%s", a->passcode);
        g_dir_depth = 0;
        snprintf(g_cur_dir, sizeof g_cur_dir, "0");
        g_temp_fid[0] = 0;
        PostStatus("加载文件列表...");
        if (load_share_dir("0", err, sizeof err)) PostMessageW(g_hMain, WM_APP_DIR_DONE, 0, 0);
        else PostErr(err);
    }
    free(a);
    g_busy = 0;
    PostMessageW(g_hMain, WM_APP_BUSY, 0, 0);
}

/* 进目录 / 上级(仅夸克;百度子目录走 BDUSS+wxlist) */
typedef struct { char fid[1024]; char name[256]; int is_up; } DirArg;

static void worker_dir(void* arg) {
    DirArg* a = (DirArg*)arg;
    char err[512] = "";
    if (g_is_baidu) {
        if (a->is_up && g_dir_depth > 0) {
            g_dir_depth--;
            snprintf(g_cur_dir, sizeof g_cur_dir, "%s", g_dir_stack[g_dir_depth].fid);
        } else {
            snprintf(g_dir_stack[g_dir_depth].fid, 1024, "%s", g_cur_dir);
            snprintf(g_dir_stack[g_dir_depth].name, 256, "%s", a->name);
            g_dir_depth++;
            snprintf(g_cur_dir, sizeof g_cur_dir, "%s", a->fid);
        }
        PostStatus("加载百度子目录...");
        /* 根目录再列:游客 mset;子目录走 wxlist(需 BDUSS) */
        int n;
        if (!g_cur_dir[0] || !strcmp(g_cur_dir, "0")) {
            n = bd_mset_list(g_files, MAX_FILES, err, sizeof err);
            g_file_count = n > 0 ? n : 0;
            if (n > 0) PostMessageW(g_hMain, WM_APP_DIR_DONE, 0, 0);
            else PostErr(err[0] ? err : "子目录需要 BDUSS");
        } else {
            if (!g_bduss[0]) { PostErr("百度子目录需要 BDUSS(凭据设置)"); }
            else {
                n = bd_wxlist(g_cur_dir, g_files, MAX_FILES, err, sizeof err);
                if (n >= 0) {
                    g_file_count = n;
                    /* 顶部加 .. */
                    if (g_dir_depth > 0) {
                        for (int i = g_file_count; i > 0; i--) g_files[i] = g_files[i - 1];
                        snprintf(g_files[0].fid, 80, "%s", g_dir_stack[g_dir_depth - 1].fid);
                        snprintf(g_files[0].name, 1024, "..");
                        g_files[0].is_dir = 2;
                        g_file_count++;
                    }
                    PostMessageW(g_hMain, WM_APP_DIR_DONE, 0, 0);
                } else PostErr(err);
            }
        }
    } else {
        if (a->is_up && g_dir_depth > 0) {
            snprintf(g_cur_dir, sizeof g_cur_dir, "%s", g_dir_stack[g_dir_depth - 1].fid);
            g_dir_depth--;
        } else {
            snprintf(g_dir_stack[g_dir_depth].fid, 80, "%s", g_cur_dir);
            snprintf(g_dir_stack[g_dir_depth].name, 256, "%s", a->name);
            g_dir_depth++;
            snprintf(g_cur_dir, sizeof g_cur_dir, "%s", a->fid);
        }
        PostStatus("加载...");
        if (load_share_dir(g_cur_dir, err, sizeof err)) PostMessageW(g_hMain, WM_APP_DIR_DONE, 0, 0);
        else PostErr(err);
    }
    free(a);
    g_busy = 0;
    PostMessageW(g_hMain, WM_APP_BUSY, 0, 0);
}

/* ---------------- Worker: 获取直链 + 多线程下载 ---------------- */
typedef struct { int n; char (*fids)[1024]; char (*names)[1024]; char (*sfts)[80]; int download; } LinksArg;

static BOOL ensure_temp_dir(char* err, size_t errsz) {
    if (g_temp_fid[0]) return TRUE;
    if (!g_qk_cookie[0]) { snprintf(err, errsz, "此路需要夸克 Cookie(免转存通道失败时)"); return FALSE; }
    cJSON* list = quark_list_mydir("0", err, errsz);
    if (!list) return FALSE;
    cJSON* it;
    cJSON_ArrayForEach(it, list) {
        cJSON* v = cJSON_GetObjectItem(it, "file_name");
        if (v && cJSON_IsString(v) && strcmp(v->valuestring, "QLink-Temp") == 0) {
            v = cJSON_GetObjectItem(it, "fid");
            if (v && cJSON_IsString(v)) {
                snprintf(g_temp_fid, sizeof g_temp_fid, "%s", v->valuestring);
                cJSON_Delete(list);
                return TRUE;
            }
        }
    }
    cJSON_Delete(list);
    char nerr[256];
    if (!quark_mkdir("0", "QLink-Temp", g_temp_fid, sizeof g_temp_fid, nerr, sizeof nerr)) {
        snprintf(err, errsz, "创建临时目录失败: %s", nerr);
        return FALSE;
    }
    return g_temp_fid[0] != 0;
}

static void worker_getlinks(void* arg) {
    LinksArg* a = (LinksArg*)arg;
    char err[512] = "";
    int i;

    /* ---------- 百度 ---------- */
    if (g_is_baidu) {
        if (!g_bduss[0]) { PostErr("百度导出需要 BDUSS(「凭据设置」粘贴)"); goto out; }
        if (!g_passcode[0] && g_bd_bdclnd[0] == 0) {
            /* 无码链接未 verify:直接走 wxlist 拿 shareid/uk */
            PostStatus("读取分享信息...");
            int n = bd_wxlist("", g_files, 0, err, sizeof err);   /* 只为 shareid/uk */
            if (n < 0) { PostErr(err); goto out; }
        } else if (g_passcode[0] && g_bd_bdclnd[0] == 0) {
            if (!bd_verify(g_passcode, err, sizeof err)) { PostErr(err); goto out; }
            int n = bd_wxlist("", g_files, 0, err, sizeof err);
            if (n < 0) { PostErr(err); goto out; }
        }
        PostStatus("取 bdstoken...");
        char* bdt = bd_get_bdstoken(err, sizeof err);
        if (!bdt) { PostErr(err); goto out; }
        PostStatus("转存到网盘 /QLink-Baidu...");
        char** fids = malloc(sizeof(char*) * a->n);
        for (i = 0; i < a->n; i++) fids[i] = a->fids[i];
        BdSaved saved[MAX_LINKS];
        int ns = bd_transfer(fids, a->n, saved, MAX_LINKS, bdt, err, sizeof err);
        free(fids); free(bdt);
        if (ns <= 0) { PostErr(err); goto out; }

        /* 下载目录 */
        wchar_t dir[MAX_PATH];
        BROWSEINFOW bi; ZeroMemory(&bi, sizeof bi);
        bi.hwndOwner = g_hMain; bi.lpszTitle = L"选择保存目录"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
        if (!pidl) { PostStatus("已取消"); goto out; }
        SHGetPathFromIDListW(pidl, dir); CoTaskMemFree(pidl);

        int done = 0, fail = 0;
        for (i = 0; i < ns; i++) {
            wchar_t* name = utf8_to_w(saved[i].name);
            wchar_t sp[MAX_PATH * 2];
            swprintf(sp, MAX_PATH * 2, L"%s\\%s", dir, name);
            free(name);
            if (bd_pcs_download(saved[i].path, sp, saved[i].name)) done++;
            else fail++;
        }
        char msg[512];
        snprintf(msg, sizeof msg, "完成:成功 %d,失败 %d。副本留在网盘 /QLink-Baidu,请手动清理", done, fail);
        PostStatus(msg);
        goto out;
    }

    /* ---------- 夸克:免转存直链优先(游客可过单图片;Cookie+客户端UA 全量) ---------- */
    {
        char** fids = malloc(sizeof(char*) * a->n);
        char** sfts = malloc(sizeof(char*) * a->n);
        int has_sft = 1;
        for (i = 0; i < a->n; i++) {
            fids[i] = a->fids[i];
            sfts[i] = a->sfts[i];
            if (!a->sfts[i][0]) has_sft = 0;
        }
        if (has_sft) {
            LinkItem* out = malloc(sizeof(LinkItem) * a->n);
            char lerr[512] = "";
            PostStatus(g_qk_cookie[0] ? "免转存取链(Cookie + 客户端 UA)..."
                                      : "免登录取链尝试(游客仅单图片可过)...");
            int got = quark_share_file_download(fids, sfts, a->n, out, a->n, lerr, sizeof lerr);
            if (got > 0) {
                for (i = 0; i < got; i++) {
                    if (g_link_count >= MAX_LINKS) break;
                    snprintf(g_links[g_link_count].name, 1024, "%s", out[i].name);
                    snprintf(g_links[g_link_count].url, 4096, "%s", out[i].url);
                    PostMessageW(g_hMain, WM_APP_ADD_LINK, (WPARAM)g_link_count, 0);
                    g_link_count++;
                }
                free(out);
                PostStatus(g_qk_cookie[0] ? "免转存直链 OK(不占网盘空间)"
                                          : "游客直链 OK(单图片)");
                if (a->download && g_link_count) {
                    wchar_t dir[MAX_PATH];
                    BROWSEINFOW bi; ZeroMemory(&bi, sizeof bi);
                    bi.hwndOwner = g_hMain; bi.lpszTitle = L"选择保存目录"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
                    if (!pidl) { PostStatus("已取消下载,直链已保留"); goto out; }
                    SHGetPathFromIDListW(pidl, dir); CoTaskMemFree(pidl);
                    int dn = 0;
                    for (i = 0; i < g_link_count; i++) {
                        wchar_t* name = utf8_to_w(g_links[i].name);
                        wchar_t sp[MAX_PATH * 2];
                        swprintf(sp, MAX_PATH * 2, L"%s\\%s", dir, name);
                        free(name);
                        if (mt_download(g_links[i].url, sp, g_links[i].name)) dn++;
                    }
                    char msg[256];
                    snprintf(msg, sizeof msg, "下载完成:%d/%d(16 线程叠加限速)", dn, g_link_count);
                    PostStatus(msg);
                }
                goto out;
            }
            free(out);
            PostStatus(lerr);
        } else {
            PostStatus("列表缺少 share_fid_token,跳过免转存");
        }
        free(fids); free(sfts);
    }

    /* ---------- 夸克:免登录时走预览/试看通道 ---------- */
    if (!g_qk_cookie[0]) {
        PostStatus("免登录模式:取预览/试看流(完整原文件需在凭据设置贴 Cookie)...");
        int added = 0;
        for (i = 0; i < a->n; i++) {
            if (g_link_count >= MAX_LINKS) break;
            char url[4096] = "", lerr[256] = "";
            const char* fid = a->fids[i];
            const char* sft = NULL;
            int is_video = 0;
            /* 找 sft 与类型(从 g_files 匹配) */
            for (int k = 0; k < g_file_count; k++)
                if (strcmp(g_files[k].fid, fid) == 0) {
                    sft = g_files[k].sft;
                    is_video = (g_files[k].category == 2);
                    if (!is_video) {
                        const char* nm = g_files[i].name;
                        if (nm && (strstr(nm, ".mp4") || strstr(nm, ".mkv") || strstr(nm, ".ts") ||
                                  strstr(nm, ".mov") || strstr(nm, ".avi") || strstr(nm, ".flv") || strstr(nm, ".wmv")))
                            is_video = 1;
                    }
                    break;
                }
            int got = -1;
            if (sft && sft[0]) {
                if (is_video) got = quark_video_preview_h5(fid, sft, url, sizeof url, lerr, sizeof lerr);
                else got = quark_preview_pc(fid, sft, url, sizeof url, lerr, sizeof lerr);
            } else snprintf(lerr, sizeof lerr, "缺少 share_fid_token");
            if (got == 0 && url[0]) {
                char nm[1200];
                snprintf(nm, sizeof nm, "[%s] %s", is_video ? "试看120s" : "预览", a->names[i]);
                snprintf(g_links[g_link_count].name, 1024, "%s", nm);
                snprintf(g_links[g_link_count].url, 4096, "%s", url);
                PostMessageW(g_hMain, WM_APP_ADD_LINK, (WPARAM)g_link_count, 0);
                g_link_count++; added++;
            } else {
                char msg[512];
                snprintf(msg, sizeof msg, "跳过 %s: %s", a->names[i], lerr);
                PostStatus(msg);
            }
        }
        char msg[256];
        snprintf(msg, sizeof msg, "免登录完成:%d/%d 拿到预览/试看流(完整文件需 Cookie)", added, a->n);
        PostStatus(msg);
        if (a->download && g_link_count) {
            wchar_t dir[MAX_PATH];
            BROWSEINFOW bi; ZeroMemory(&bi, sizeof bi);
            bi.hwndOwner = g_hMain; bi.lpszTitle = L"选择保存目录"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
            if (!pidl) { PostStatus("已取消"); goto out; }
            SHGetPathFromIDListW(pidl, dir); CoTaskMemFree(pidl);
            int dn = 0;
            for (i = 0; i < g_link_count; i++) {
                wchar_t* name = utf8_to_w(g_links[i].name);
                wchar_t sp[MAX_PATH * 2];
                swprintf(sp, MAX_PATH * 2, L"%s\\%s", dir, name);
                free(name);
                if (http_download_single(g_links[i].url, sp, g_links[i].name, 0)) dn++;
            }
            snprintf(msg, sizeof msg, "下载完成:%d/%d", dn, g_link_count);
            PostStatus(msg);
        }
        goto out;
    }

    /* ---------- 有 Cookie:转存拿完整原文件直链 ---------- */
    if (!ensure_temp_dir(err, sizeof err)) { PostErr(err); goto out; }
    {
        cJSON* list = quark_list_mydir(g_temp_fid, err, sizeof err);
        if (list) {
            char* fids[256]; int nf = 0;
            cJSON* it;
            cJSON_ArrayForEach(it, list) {
                cJSON* v = cJSON_GetObjectItem(it, "fid");
                if (v && cJSON_IsString(v) && nf < 256) fids[nf++] = v->valuestring;
            }
            if (nf) quark_delete(fids, nf, err, sizeof err);
            cJSON_Delete(list);
        }
    }
    PostStatus("转存到网盘临时目录...");
    {
        char** fids = malloc(sizeof(char*) * a->n);
        for (i = 0; i < a->n; i++) fids[i] = a->fids[i];
        char task[80] = "";
        if (!quark_save(g_temp_fid, fids, a->n, task, sizeof task, err, sizeof err)) {
            free(fids); PostErr(err); goto out;
        }
        free(fids);
        PostStatus("等待转存任务...");
        char werr[256] = "";
        quark_wait_task(task, werr, sizeof werr);
    }
    PostStatus("定位转存文件...");
    {
        cJSON* list = quark_list_mydir(g_temp_fid, err, sizeof err);
        if (!list) { PostErr(err); goto out; }
        char* fids[MAX_LINKS]; int nf = 0;
        cJSON* it;
        cJSON_ArrayForEach(it, list) {
            cJSON* v = cJSON_GetObjectItem(it, "fid");
            cJSON* fn = cJSON_GetObjectItem(it, "file_name");
            if (v && cJSON_IsString(v) && fn && cJSON_IsString(fn) && nf < MAX_LINKS) fids[nf++] = v->valuestring;
        }
        if (nf == 0) { cJSON_Delete(list); PostErr("临时目录为空"); goto out; }
        PostStatus("取直链...");
        LinkItem* out = malloc(sizeof(LinkItem) * nf);
        int got = quark_download_urls(fids, nf, out, nf, err, sizeof err);
        if (got <= 0) { free(out); cJSON_Delete(list); PostErr(err[0] ? err : "未获取到直链"); goto out; }
        int added = 0;
        for (i = 0; i < got; i++) {
            int want = 0;
            for (int k = 0; k < a->n; k++) if (strcmp(a->names[k], out[i].name) == 0) { want = 1; break; }
            if (!want) continue;
            if (g_link_count >= MAX_LINKS) break;
            snprintf(g_links[g_link_count].name, 1024, "%s", out[i].name);
            snprintf(g_links[g_link_count].url, 4096, "%s", out[i].url);
            PostMessageW(g_hMain, WM_APP_ADD_LINK, (WPARAM)g_link_count, 0);
            g_link_count++; added++;
        }
        free(out);
        char derr[256] = "";
        quark_delete(fids, nf, derr, sizeof derr);
        char msg[256];
        snprintf(msg, sizeof msg, "完成(转存通道):%d/%d 已获取直链", added, a->n);
        PostStatus(msg);
        if (a->download && g_link_count) {
            wchar_t dir[MAX_PATH];
            BROWSEINFOW bi; ZeroMemory(&bi, sizeof bi);
            bi.hwndOwner = g_hMain; bi.lpszTitle = L"选择保存目录"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
            if (!pidl) { PostStatus("已取消下载,直链已保留"); g_busy = 0; PostMessageW(g_hMain, WM_APP_BUSY, 0, 0); return; }
            SHGetPathFromIDListW(pidl, dir); CoTaskMemFree(pidl);
            int dn = 0;
            for (i = 0; i < g_link_count; i++) {
                wchar_t* name = utf8_to_w(g_links[i].name);
                wchar_t sp[MAX_PATH * 2];
                swprintf(sp, MAX_PATH * 2, L"%s\\%s", dir, name);
                free(name);
                if (mt_download(g_links[i].url, sp, g_links[i].name)) dn++;
            }
            char msg2[256];
            snprintf(msg2, sizeof msg2, "下载完成:%d/%d(16 线程)", dn, g_link_count);
            PostStatus(msg2);
        }
    }
out:
    free(a->fids); free(a->names); free(a->sfts); free(a);
    g_busy = 0;
    PostMessageW(g_hMain, WM_APP_BUSY, 0, 0);
}

/* ---------------- 凭据对话框 ---------------- */
static HWND g_hCdDlg, g_hCdQk, g_hCdBd;

static LRESULT CALLBACK CdDlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_hCdDlg = h;
        CreateWindowW(L"STATIC", L"夸克 Cookie(可选:游客模式被拦时才需要。登录 pan.quark.cn → F12 → 复制整串):",
            WS_VISIBLE | WS_CHILD, 8, 8, 470, 30, h, NULL, g_hInst, NULL);
        g_hCdQk = CreateWindowW(L"EDIT", L"",
            WS_VISIBLE | WS_CHILD | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
            8, 40, 470, 80, h, (HMENU)300, g_hInst, NULL);
        CreateWindowW(L"STATIC", L"百度 Cookie(含 BDUSS,登录 pan.baidu.com → F12 → 复制整串,自动白名单过滤):",
            WS_VISIBLE | WS_CHILD, 8, 126, 470, 30, h, NULL, g_hInst, NULL);
        g_hCdBd = CreateWindowW(L"EDIT", L"",
            WS_VISIBLE | WS_CHILD | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
            8, 158, 470, 80, h, (HMENU)301, g_hInst, NULL);
        CreateWindowW(L"BUTTON", L"保存", WS_VISIBLE | WS_CHILD,
            330, 246, 70, 24, h, (HMENU)302, g_hInst, NULL);
        CreateWindowW(L"BUTTON", L"取消", WS_VISIBLE | WS_CHILD,
            408, 246, 70, 24, h, (HMENU)303, g_hInst, NULL);
        EnumChildWindows(h, set_font_enum, 0);
        SetWindowTextW(g_hCdQk, utf8_to_w(g_qk_cookie));
        SetWindowTextW(g_hCdBd, utf8_to_w(g_bduss));
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 302) {
            wchar_t* w1 = get_edit_wtext(g_hCdQk);
            char* u1 = w_to_utf8(w1);
            snprintf(g_qk_cookie, sizeof g_qk_cookie, "%s", u1);
            for (char* q = g_qk_cookie; *q; q++) if (*q == '\r' || *q == '\n') *q = ' ';
            free(w1); free(u1);
            wchar_t* w2 = get_edit_wtext(g_hCdBd);
            char* u2 = w_to_utf8(w2);
            snprintf(g_bduss, sizeof g_bduss, "%s", u2);
            for (char* q = g_bduss; *q; q++) if (*q == '\r' || *q == '\n') *q = ' ';
            free(w2); free(u2);
            save_creds();
            ui_update_cred_lbl();
            EnableWindow(g_hMain, TRUE);
            DestroyWindow(h);
            return 0;
        }
        if (LOWORD(w) == 303) { EnableWindow(g_hMain, TRUE); DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE:
        EnableWindow(g_hMain, TRUE);
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void open_cred_dialog(void) {
    static BOOL reg = FALSE;
    if (!reg) {
        WNDCLASSW wc; ZeroMemory(&wc, sizeof wc);
        wc.lpfnWndProc = CdDlgProc; wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"QLinkCredDlg";
        RegisterClassW(&wc);
        reg = TRUE;
    }
    RECT rc; GetWindowRect(g_hMain, &rc);
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, L"QLinkCredDlg", L"凭据设置(可选)",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        rc.left + 50, rc.top + 50, 502, 315, g_hMain, NULL, g_hInst, NULL);
    EnableWindow(g_hMain, FALSE);
    ShowWindow(h, SW_SHOW);
}

/* ---------------- 导出 ---------------- */
static void export_aria2(void) {
    if (!g_link_count) { MessageBoxW(g_hMain, L"没有可导出的直链", L"提示", MB_ICONINFORMATION); return; }
    wchar_t file[MAX_PATH];
    wcscpy(file, L"links-aria2.txt");
    OPENFILENAMEW ofn; ZeroMemory(&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn; ofn.hwndOwner = g_hMain;
    ofn.lpstrFilter = L"aria2 输入 (*.txt)\0*.txt\0所有文件\0*.*\0";
    ofn.lpstrFile = file; ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&ofn)) return;
    char* fpath = w_to_utf8(file);
    FILE* f = fopen(fpath, "wb");
    free(fpath);
    if (!f) { MessageBoxW(g_hMain, L"无法写入文件", L"错误", MB_ICONERROR); return; }
    for (int i = 0; i < g_link_count; i++) {
        fprintf(f, "# %s\n%s\n  out=%s\n  referer=https://pan.quark.cn/\n  user-agent=%s\n\n",
                g_links[i].name, g_links[i].url, g_links[i].name, UA_A);
    }
    fclose(f);
    MessageBoxW(g_hMain, L"已导出,用法: aria2c -x16 -s16 -i 文件名(多线程满速)",
        L"完成", MB_ICONINFORMATION);
}

/* ---------------- 输入解析 ---------------- */
static BOOL extract_inputs(char* qk_pwd_out, size_t psz, char* bd_url_out, size_t bsz,
                           char* code_out, size_t csz, int* is_baidu) {
    wchar_t* txt = get_edit_wtext(g_hLink);
    char* u8 = w_to_utf8(txt);
    free(txt);
    *is_baidu = strstr(u8, "pan.baidu.com/s/") != NULL;
    code_out[0] = 0;
    if (*is_baidu) {
        snprintf(bd_url_out, bsz, "%s", u8);
        const char* q = strstr(u8, "?pwd=");
        if (q) snprintf(code_out, csz, "%s", q + 5);
    } else {
        bd_url_out[0] = 0;
        const char* p = strstr(u8, "/s/");
        if (!p) { free(u8); return FALSE; }
        p += 3;
        int i = 0;
        while (*p && (isalnum((unsigned char)*p) || *p == '-' || *p == '_') && i < (int)psz - 1)
            qk_pwd_out[i++] = *p++;
        qk_pwd_out[i] = 0;
        if (!i) { free(u8); return FALSE; }
    }
    free(u8);
    wchar_t* cw = get_edit_wtext(g_hCode);
    char* cu8 = w_to_utf8(cw);
    free(cw);
    if (cu8 && cu8[0]) snprintf(code_out, csz, "%s", cu8);
    free(cu8);
    return TRUE;
}

/* ---------------- 主窗口 ---------------- */
static void create_controls(HWND h) {
    CreateWindowW(L"STATIC", L"分享链接:", WS_VISIBLE | WS_CHILD, 8, 10, 58, 20, h, NULL, g_hInst, NULL);
    g_hLink = CreateWindowW(L"EDIT", L"",
        WS_VISIBLE | WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
        68, 8, 420, 22, h, (HMENU)ID_LINK, g_hInst, NULL);
    g_hParse = CreateWindowW(L"BUTTON", L"解析", WS_VISIBLE | WS_CHILD,
        496, 7, 60, 24, h, (HMENU)ID_PARSE, g_hInst, NULL);

    CreateWindowW(L"STATIC", L"提取码:", WS_VISIBLE | WS_CHILD, 8, 38, 58, 20, h, NULL, g_hInst, NULL);
    g_hCode = CreateWindowW(L"EDIT", L"",
        WS_VISIBLE | WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
        68, 36, 60, 22, h, (HMENU)ID_CODE, g_hInst, NULL);
    g_hCredLbl = CreateWindowW(L"STATIC", L"凭据: 夸克游客 · BDUSS无", WS_VISIBLE | WS_CHILD,
        140, 38, 220, 20, h, NULL, g_hInst, NULL);
    g_hCredBtn = CreateWindowW(L"BUTTON", L"凭据设置...", WS_VISIBLE | WS_CHILD,
        370, 35, 100, 24, h, (HMENU)ID_CRED, g_hInst, NULL);

    g_hUp = CreateWindowW(L"BUTTON", L"← 上级", WS_VISIBLE | WS_CHILD,
        8, 64, 62, 24, h, (HMENU)ID_UP, g_hInst, NULL);
    g_hRefresh = CreateWindowW(L"BUTTON", L"刷新", WS_VISIBLE | WS_CHILD,
        74, 64, 50, 24, h, (HMENU)ID_REFRESH, g_hInst, NULL);
    g_hSelAll = CreateWindowW(L"BUTTON", L"全选", WS_VISIBLE | WS_CHILD,
        128, 64, 50, 24, h, (HMENU)ID_SELALL, g_hInst, NULL);
    g_hSelNone = CreateWindowW(L"BUTTON", L"清空勾选", WS_VISIBLE | WS_CHILD,
        182, 64, 72, 24, h, (HMENU)ID_SELNONE, g_hInst, NULL);
    g_hGetLnk = CreateWindowW(L"BUTTON", L"直链+16线程下载 →", WS_VISIBLE | WS_CHILD,
        416, 64, 140, 24, h, (HMENU)ID_GETLNK, g_hInst, NULL);

    g_hFileList = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_VISIBLE | WS_CHILD | WS_BORDER | LVS_REPORT,
        8, 92, 548, 158, h, (HMENU)ID_FILELIST, g_hInst, NULL);
    ListView_SetExtendedListViewStyle(g_hFileList,
        LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES | LVS_EX_DOUBLEBUFFER);
    {
        LVCOLUMNW col; ZeroMemory(&col, sizeof col);
        col.mask = LVCF_WIDTH | LVCF_TEXT;
        col.cx = 400; col.pszText = (LPWSTR)L"文件名";
        ListView_InsertColumn(g_hFileList, 0, &col);
        col.cx = 130; col.pszText = (LPWSTR)L"大小";
        ListView_InsertColumn(g_hFileList, 1, &col);
    }

    g_hCopyAll = CreateWindowW(L"BUTTON", L"复制全部", WS_VISIBLE | WS_CHILD,
        8, 258, 74, 24, h, (HMENU)ID_COPYALL, g_hInst, NULL);
    g_hAria = CreateWindowW(L"BUTTON", L"导出 aria2", WS_VISIBLE | WS_CHILD,
        86, 258, 84, 24, h, (HMENU)ID_ARIA, g_hInst, NULL);
    g_hClearRes = CreateWindowW(L"BUTTON", L"清空", WS_VISIBLE | WS_CHILD,
        174, 258, 50, 24, h, (HMENU)ID_CLEARRES, g_hInst, NULL);
    CreateWindowW(L"STATIC", L"直链结果(双击行复制):", WS_VISIBLE | WS_CHILD,
        232, 260, 180, 20, h, NULL, g_hInst, NULL);

    g_hResList = CreateWindowExW(0, WC_LISTVIEWW, L"",
        WS_VISIBLE | WS_CHILD | WS_BORDER | LVS_REPORT,
        8, 286, 548, 108, h, (HMENU)ID_RESLIST, g_hInst, NULL);
    ListView_SetExtendedListViewStyle(g_hResList,
        LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES | LVS_EX_DOUBLEBUFFER);
    {
        LVCOLUMNW col; ZeroMemory(&col, sizeof col);
        col.mask = LVCF_WIDTH | LVCF_TEXT;
        col.cx = 230; col.pszText = (LPWSTR)L"文件名";
        ListView_InsertColumn(g_hResList, 0, &col);
        col.cx = 560; col.pszText = (LPWSTR)L"直链(免转存/转存通道)";
        ListView_InsertColumn(g_hResList, 1, &col);
    }

    g_hStatus = CreateWindowW(L"EDIT", L"就绪(游客免登录优先)",
        WS_VISIBLE | WS_CHILD | WS_BORDER | ES_READONLY,
        8, 398, 548, 20, h, (HMENU)ID_STATUS, g_hInst, NULL);

    EnumChildWindows(h, set_font_enum, 0);
}

static void layout(HWND h) {
    int W, H;
    RECT rc; GetClientRect(h, &rc);
    W = rc.right; H = rc.bottom;
    if (W < 400) return;
    int list_w = W - 16;
    int top2 = H - 24 - 8;
    int res_h = 110;
    int res_y = top2 - res_h - 8;
    int res_bar_y = res_y - 28;
    int file_h = res_bar_y - 92 - 6;
    MoveWindow(g_hFileList, 8, 92, list_w, file_h, TRUE);
    MoveWindow(g_hGetLnk, W - 148, 64, 140, 24, TRUE);
    MoveWindow(g_hLink, 68, 8, W - 68 - 76, 22, TRUE);
    MoveWindow(g_hParse, W - 68, 7, 60, 24, TRUE);
    MoveWindow(g_hCredLbl, 140, 38, W - 140 - 116, 20, TRUE);
    MoveWindow(g_hCredBtn, W - 110, 35, 102, 24, TRUE);
    MoveWindow(g_hCopyAll, 8, res_bar_y, 74, 24, TRUE);
    MoveWindow(g_hAria, 86, res_bar_y, 84, 24, TRUE);
    MoveWindow(g_hClearRes, 174, res_bar_y, 50, 24, TRUE);
    MoveWindow(g_hResList, 8, res_y, list_w, res_h, TRUE);
    MoveWindow(g_hStatus, 8, top2 - 20, list_w, 20, TRUE);
}

static void on_parse(void) {
    if (g_busy) return;
    char qkpwd[64], bdurl[512], code[32];
    int is_baidu = 0;
    if (!extract_inputs(qkpwd, sizeof qkpwd, bdurl, sizeof bdurl, code, sizeof code, &is_baidu)) {
        MessageBoxW(g_hMain, L"链接格式不对:应为 pan.quark.cn/s/… 或 pan.baidu.com/s/…", L"提示", MB_ICONWARNING);
        return;
    }
    ParseArg* a = malloc(sizeof(ParseArg));
    if (is_baidu) snprintf(a->pwd_id, sizeof a->pwd_id, "%s", bdurl);   /* 百度:整 URL */
    else snprintf(a->pwd_id, sizeof a->pwd_id, "%s", qkpwd);
    snprintf(a->passcode, sizeof a->passcode, "%s", code);
    a->is_baidu = is_baidu;
    g_is_baidu = is_baidu;
    g_busy = 1;
    ui_busy_update();
    _beginthread(worker_parse, 0, a);
}

static void on_getlinks(void) {
    if (g_busy) return;
    if (!g_pwd_id[0] && !g_bd_surl_full[0]) { MessageBoxW(g_hMain, L"请先解析分享链接", L"提示", MB_ICONWARNING); return; }
    int n = 0;
    for (int i = 0; i < g_file_count; i++)
        if (g_files[i].is_dir == 0 && ListView_GetCheckState(g_hFileList, i)) n++;
    if (!n) { MessageBoxW(g_hMain, L"请勾选要导出的文件", L"提示", MB_ICONWARNING); return; }

    LinksArg* a = malloc(sizeof(LinksArg));
    a->n = n;
    a->download = 1;
    a->fids = malloc(1024 * n);
    a->names = malloc(1024 * n);
    a->sfts = malloc(80 * n);
    int k = 0;
    for (int i = 0; i < g_file_count; i++)
        if (g_files[i].is_dir == 0 && ListView_GetCheckState(g_hFileList, i)) {
            memcpy(a->fids[k], g_files[i].fid, 1024);
            memcpy(a->names[k], g_files[i].name, 1024);
            memcpy(a->sfts[k], g_files[i].sft, 80);
            k++;
        }
    g_busy = 1;
    ui_busy_update();
    _beginthread(worker_getlinks, 0, a);
}

static void on_copy_all(void) {
    if (!g_link_count) return;
    size_t cap = 64;
    for (int i = 0; i < g_link_count; i++) cap += strlen(g_links[i].name) + strlen(g_links[i].url) + 8;
    char* buf = malloc(cap);
    char* p = buf;
    for (int i = 0; i < g_link_count; i++)
        p += snprintf(p, cap - (p - buf), "%s\n%s\n\n", g_links[i].name, g_links[i].url);
    set_clipboard_text(buf);
    free(buf);
    SetWindowTextW(g_hStatus, L"已复制全部直链到剪贴板");
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        create_controls(h);
        return 0;
    case WM_SIZE:
        layout(h);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)l;
        mmi->ptMinTrackSize.x = 580;
        mmi->ptMinTrackSize.y = 460;
        return 0;
    }
    case WM_APP_STATUS: { ui_set_status((const char*)l); free((void*)l); return 0; }
    case WM_APP_ERR: {
        char* e = (char*)l;
        wchar_t* we = utf8_to_w(e);
        MessageBoxW(h, we, L"出错了", MB_ICONERROR);
        free(we); free(e);
        return 0;
    }
    case WM_APP_DIR_DONE: ui_refresh_files(); return 0;
    case WM_APP_ADD_LINK: ui_add_link((int)w); return 0;
    case WM_APP_BUSY: ui_busy_update(); return 0;
    case WM_NOTIFY: {
        NMHDR* nh = (NMHDR*)l;
        if (nh->idFrom == ID_FILELIST && nh->code == NM_DBLCLK) {
            NMLISTVIEW* nl = (NMLISTVIEW*)l;
            int i = nl->iItem;
            if (i < 0 || i >= g_file_count) return 0;
            FileItem* f = &g_files[i];
            if (g_busy) return 0;
            if (f->is_dir == 2) {
                if (!g_dir_depth) return 0;
                g_busy = 1; ui_busy_update();
                DirArg* a = malloc(sizeof(DirArg));
                a->is_up = 1;
                _beginthread(worker_dir, 0, a);
            } else if (f->is_dir == 1) {
                g_busy = 1; ui_busy_update();
                DirArg* a = malloc(sizeof(DirArg));
                a->is_up = 0;
                snprintf(a->fid, 1024, "%s", f->fid);
                snprintf(a->name, 256, "%s", f->name);
                _beginthread(worker_dir, 0, a);
            }
        }
        if (nh->idFrom == ID_RESLIST && nh->code == NM_DBLCLK) {
            NMLISTVIEW* nl = (NMLISTVIEW*)l;
            int i = nl->iItem;
            if (i >= 0 && i < g_link_count) {
                set_clipboard_text(g_links[i].url);
                SetWindowTextW(g_hStatus, L"已复制直链");
            }
        }
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_PARSE:   on_parse(); return 0;
        case ID_GETLNK:  on_getlinks(); return 0;
        case ID_CRED:    open_cred_dialog(); return 0;
        case ID_UP:
            if (!g_busy && g_dir_depth) {
                g_busy = 1; ui_busy_update();
                DirArg* a = malloc(sizeof(DirArg));
                a->is_up = 1;
                _beginthread(worker_dir, 0, a);
            }
            return 0;
        case ID_COPYALL:  on_copy_all(); return 0;
        case ID_ARIA:     export_aria2(); return 0;
        case ID_CLEARRES:
            g_link_count = 0;
            ListView_DeleteAllItems(g_hResList);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (g_busy) {
            if (MessageBoxW(h, L"还有任务在后台运行,确定退出?", L"确认", MB_OKCANCEL | MB_ICONWARNING) != IDOK)
                return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmd) {
    g_hInst = hInst;
    SetProcessDPIAware();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    NONCLIENTMETRICSW ncm; ZeroMemory(&ncm, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);

    load_creds();

    WNDCLASSW wc; ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"QuarkLinkMain";
    RegisterClassW(&wc);

    g_hMain = CreateWindowExW(0, L"QuarkLinkMain",
        L"夸克/百度直链导出 v2(游客优先 · 16线程)",
        WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 580, 470,
        NULL, NULL, hInst, NULL);

    ShowWindow(g_hMain, nCmd);
    UpdateWindow(g_hMain);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        if (g_hCdDlg && IsDialogMessageW(g_hCdDlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
