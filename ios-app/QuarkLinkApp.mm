/* QuarkLink — iOS 夸克分享导出 (未签名构建,交由用户自签)
 * 架构:uiWebView(本地 index.html) + apiWebView(pan.quark.cn,登录态与 API 代理)
 * 桥:UI JS → 原生 → apiWebView 同源 fetch → 原生回传。cookie 由 WebView 自动管理。
 */
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static NSString *const kMsgUI   = @"uiBridge";   /* index.html -> native */
static NSString *const kMsgAPI = @"apiFetch";   /* api page -> native */

#pragma mark - 本地 HTTP 服务(http origin,桥注入与 JS 环境完全正常)

@interface TinyServer : NSObject
@property (assign, nonatomic) int fd;
@property (strong, nonatomic) NSData *payload;
- (void)start:(NSData *)html;
@end

@implementation TinyServer

- (void)start:(NSData *)html {
    self.payload = html;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(18317);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) { close(fd); return; }
    listen(fd, 8);
    self.fd = fd;
    [NSThread detachNewThreadSelector:@selector(serve) toTarget:self withObject:nil];
}

- (void)serve {
    while (self.fd >= 0) {
        int c = accept(self.fd, NULL, NULL);
        if (c < 0) break;
        char buf[4096];
        recv(c, buf, sizeof buf - 1, 0);   /* 请求头,丢弃 */
        NSData *h = self.payload;
        NSString *head = [NSString stringWithFormat:
            @"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
            (unsigned long)h.length];
        NSData *hd = [head dataUsingEncoding:NSUTF8StringEncoding];
        size_t off = 0;
        while (off < hd.length) {
            ssize_t n = send(c, (const char *)hd.bytes + off, hd.length - off, 0);
            if (n <= 0) break;
            off += n;
        }
        off = 0;
        while (off < h.length) {
            ssize_t n = send(c, (const char *)h.bytes + off, h.length - off, 0);
            if (n <= 0) break;
            off += n;
        }
        close(c);
    }
}

@end

@class RootVC;

#pragma mark - RootVC interface(前置,AppDelegate 需要完整定义)

@interface RootVC : UIViewController <WKScriptMessageHandler, NSURLSessionDownloadDelegate, WKURLSchemeHandler, WKNavigationDelegate, WKUIDelegate>
@property (strong, nonatomic) WKWebView *ui;
@property (strong, nonatomic) WKWebView *api;
@property (strong, nonatomic) NSURLSession *dlSession;
@property (assign, nonatomic) BOOL loginDone;
@property (assign, nonatomic) BOOL usedFileFallback;
@property (strong, nonatomic) NSTimer *loginTimer;
@property (assign, nonatomic) NSInteger callSeq;
@property (strong, nonatomic) NSMutableDictionary<NSString *, void (^)(NSString *)> *calls;
@end

#pragma mark - AppDelegate

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@property (strong, nonatomic) UIWindow *window;
@end

@implementation AppDelegate
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)l {
    _window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    _window.rootViewController = [[RootVC alloc] init];
    [_window makeKeyAndVisible];
    return YES;
}
@end

#pragma mark - RootVC implementation

@implementation RootVC

/* api WebView 里注入的 fetch 代理 */
static NSString *const kAPIHelper =
    @"window.__doFetch=function(callId,url,optsJson){"
    @"var o=JSON.parse(optsJson);"
    @"fetch(url,o).then(function(r){r.text().then(function(t){"
    @"window.webkit.messageHandlers.apiFetch.postMessage({callId:callId,status:r.status,body:t,ok:r.ok});"
    @"});}).catch(function(e){"
    @"window.webkit.messageHandlers.apiFetch.postMessage({callId:callId,error:String(e)});});};";

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor systemBackgroundColor];
    self.calls = [NSMutableDictionary dictionary];

    /* --- UI WebView(本地页面,file:// 渲染可靠;桥由 probe 握手确认) --- */
    WKUserContentController *ucc = [[WKUserContentController alloc] init];
    [ucc addScriptMessageHandler:self name:kMsgUI];
    [ucc addScriptMessageHandler:self name:@"uiLog"];
    /* console 转发垫片:把 JS 日志送回原生显示 */
    WKUserScript *logpad = [[WKUserScript alloc] initWithSource:
        @"(function(){function s(a){try{window.webkit.messageHandlers.uiLog.postMessage(String(a))}catch(e){}}"
         @"['log','warn','error'].forEach(function(k){var o=console[k].bind(console);console[k]=function(){"
         @"s([k].concat([].slice.call(arguments)).join(' '));o.apply(console,arguments)}})})();"
        injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES];
    [ucc addUserScript:logpad];
    WKWebViewConfiguration *ucfg = [[WKWebViewConfiguration alloc] init];
    ucfg.userContentController = ucc;
    [ucfg setURLSchemeHandler:self forURLScheme:@"app"];
    self.ui = [[WKWebView alloc] initWithFrame:self.view.bounds];
    self.ui.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.ui.navigationDelegate = self;
    self.ui.UIDelegate = self;
    [self.view addSubview:self.ui];

    /* 页面加载:本地 HTTP 服务(http origin)优先,file:// 兜底 */
    NSString *path = [[NSBundle mainBundle] pathForResource:@"index" ofType:@"html"];
    NSData *html = path ? [NSData dataWithContentsOfFile:path] : nil;
    if (html) {
        static TinyServer *server = nil;
        server = [[TinyServer alloc] init];
        [server start:html];
        [self.ui loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"http://127.0.0.1:18317/"]]];
    } else if (path) {
        NSURL *dir = [NSURL fileURLWithPath:[path stringByDeletingLastPathComponent]];
        [self.ui loadFileURL:[NSURL fileURLWithPath:path] allowingReadAccessToURL:dir];
    }

    /* --- API WebView(夸克网页,登录与请求代理) --- */
    WKUserContentController *acc = [[WKUserContentController alloc] init];
    [acc addScriptMessageHandler:self name:kMsgAPI];
    WKUserScript *helper = [[WKUserScript alloc] initWithSource:kAPIHelper
        injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES];
    [acc addUserScript:helper];
    WKWebViewConfiguration *acfg = [[WKWebViewConfiguration alloc] init];
    acfg.userContentController = acc;
    self.api = [[WKWebView alloc] initWithFrame:CGRectMake(0, 40, self.view.bounds.size.width, self.view.bounds.size.height - 40)];
    self.api.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.api.hidden = YES;
    [self.view addSubview:self.api];
    [self.api loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"https://pan.quark.cn/"]]];

    /* 下载会话 */
    NSURLSessionConfiguration *dcfg = [NSURLSessionConfiguration defaultSessionConfiguration];
    self.dlSession = [NSURLSession sessionWithConfiguration:dcfg delegate:self delegateQueue:nil];

    [self startLoginPoll];
}

#pragma mark 登录检测(cookie 出现 __pus / __puus 即完成)

- (void)startLoginPoll {
    [self.loginTimer invalidate];
    __weak typeof(self) ws = self;
    self.loginTimer = [NSTimer scheduledTimerWithTimeInterval:2.0 repeats:YES block:^(NSTimer *t) {
        typeof(self) s = ws; if (!s) return;
        [s.api.configuration.websiteDataStore.httpCookieStore getAllCookies:^(NSArray<NSHTTPCookie *> *cs) {
            for (NSHTTPCookie *c in cs) {
                if ([c.name isEqualToString:@"__pus"] || [c.name isEqualToString:@"__puus"]) {
                    if (!s.loginDone) {
                        s.loginDone = YES;
                        [s.api setHidden:YES];
                        [s evalUI:@"window.__onLogin && __onLogin(true)"];
                    }
                    [s.loginTimer invalidate];
                    return;
                }
            }
        }];
    }];
}

- (void)showLogin {
    self.api.hidden = NO;
    [self.view bringSubviewToFront:self.api];
}

- (void)evalUI:(NSString *)js { [self.ui evaluateJavaScript:js completionHandler:nil]; }

#pragma mark WKScriptMessageHandler

- (void)userContentController:(WKUserContentController *)ucc didReceiveScriptMessage:(WKScriptMessage *)m {
    if ([m.name isEqualToString:@"uiLog"]) {
        [self logFromJS:[NSString stringWithFormat:@"%@", m.body]];
        return;
    }
    NSDictionary *d = (NSDictionary *)m.body;
    if ([m.name isEqualToString:kMsgAPI]) {
        /* api 页 fetch 回包 -> 转回 UI */
        NSString *callId = d[@"callId"];
        NSDictionary *payload = d[@"body"] ? @{
            @"status": d[@"status"] ?: @(0), @"ok": d[@"ok"] ?: @(NO), @"body": d[@"body"]
        } : @{ @"error": d[@"error"] ?: @"网络错误" };
        NSData *jd = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
        NSString *js = [NSString stringWithFormat:@"window.__bridgeResult && __bridgeResult(%@,%@)",
                        [self jsStr:callId], [self jsStr:[[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding]]];
        dispatch_async(dispatch_get_main_queue(), ^{ [self evalUI:js]; });
        return;
    }
    /* UI 消息 */
    NSString *cmd = d[@"cmd"];
    if ([cmd isEqualToString:@"probe"]) {
        [self evalUI:@"window.__pong && __pong()"];
    } else if ([cmd isEqualToString:@"fetch"]) {
        NSString *callId = d[@"callId"];
        NSString *url = d[@"url"];
        NSString *opts = d[@"opts"];
        NSString *js = [NSString stringWithFormat:@"window.__doFetch && __doFetch(%@,%@,%@)",
                        [self jsStr:callId], [self jsStr:url], [self jsStr:opts]];
        dispatch_async(dispatch_get_main_queue(), ^{
            [self.api evaluateJavaScript:js completionHandler:^(id r, NSError *e) {
                if (e) { /* 页面未就绪 */
                    NSData *jd = [NSJSONSerialization dataWithJSONObject:@{@"error":@"夸克页面未就绪"} options:0 error:nil];
                    [self evalUI:[NSString stringWithFormat:@"window.__bridgeResult && __bridgeResult(%@,%@)",
                        [self jsStr:callId], [self jsStr:[[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding]]]];
                }
            }];
        });
    } else if ([cmd isEqualToString:@"showLogin"]) {
        [self showLogin];
    } else if ([cmd isEqualToString:@"hideLogin"]) {
        self.api.hidden = YES;
    } else if ([cmd isEqualToString:@"loginState"]) {
        if (self.loginDone) [self evalUI:@"window.__onLogin && __onLogin(true)"];
    } else if ([cmd isEqualToString:@"download"]) {
        [self startDownload:d[@"url"] name:d[@"name"]];
    }
}

- (NSString *)jsStr:(NSString *)s {
    NSData *d = [NSJSONSerialization dataWithJSONObject:s options:0 error:nil];
    return [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] ?: @"\"\"";
}

#pragma mark 本地页面供应(app:// scheme)

- (void)webView:(WKWebView *)wv startURLSchemeTask:(id<WKURLSchemeTask>)t {
    NSString *path = [[NSBundle mainBundle] pathForResource:@"index" ofType:@"html"];
    NSData *html = path ? [NSData dataWithContentsOfFile:path] : nil;
    if (!html) {
        NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:t.request.URL
            statusCode:404 HTTPVersion:@"HTTP/1.1" headerFields:@{@"Content-Type": @"text/plain"}];
        [t didReceiveResponse:resp];
        [t didFinish];
        return;
    }
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:t.request.URL
        statusCode:200 HTTPVersion:@"HTTP/1.1"
        headerFields:@{@"Content-Type": @"text/html; charset=utf-8", @"Cache-Control": @"no-cache"}];
    [t didReceiveResponse:resp];
    [t didReceiveData:html];
    [t didFinish];
}

- (void)webView:(WKWebView *)wv stopURLSchemeTask:(id<WKURLSchemeTask>)t { /* noop */ }

#pragma mark 下载

- (void)startDownload:(NSString *)url name:(NSString *)name {
    NSURL *u = [NSURL URLWithString:url];
    if (!u) { [self evalUI:[NSString stringWithFormat:@"window.__dlEvent && __dlEvent(%@,%@,%@)",
        [self jsStr:name], @"-1", [self jsStr:@"链接无效"]]]; return; }
    NSURLSessionDownloadTask *t = [self.dlSession downloadTaskWithURL:u];
    t.taskDescription = name;
    [t resume];
}

- (void)URLSession:(NSURLSession *)s downloadTask:(NSURLSessionDownloadTask *)t
      didWriteData:(int64_t)b totalWritten:(int64_t)w totalExpected:(int64_t)e {
    NSString *name = t.taskDescription ?: @"";
    double pct = e > 0 ? (double)w / e : -1;
    [self evalUI:[NSString stringWithFormat:@"window.__dlEvent && __dlEvent(%@, %f, \"\")",
        [self jsStr:name], pct * 100]];
}

- (void)URLSession:(NSURLSession *)s downloadTask:(NSURLSessionDownloadTask *)t
didFinishDownloadingToURL:(NSURL *)loc {
    NSString *name = t.taskDescription ?: @"file";
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Documents/QuarkLink"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];

    /* 同名自动加序号 */
    NSString *dst = [dir stringByAppendingPathComponent:name];
    int i = 1;
    while ([[NSFileManager defaultManager] fileExistsAtPath:dst]) {
        NSString *ext = [name pathExtension];
        NSString *base = [[name stringByDeletingPathExtension] stringByAppendingFormat:@"(%d)", i++];
        dst = [dir stringByAppendingPathComponent:ext.length ? [base stringByAppendingPathExtension:ext] : base];
    }
    NSError *err = nil;
    [[NSFileManager defaultManager] moveItemAtPath:loc.path toPath:dst error:&err];
    [self evalUI:[NSString stringWithFormat:@"window.__dlEvent && __dlEvent(%@, 100, %@)",
        [self jsStr:name],
        [self jsStr:err ? [err localizedDescription] : @"done"]]];
}

- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t didCompleteWithError:(NSError *)e {
    if (e) [self evalUI:[NSString stringWithFormat:@"window.__dlEvent && __dlEvent(%@, -1, %@)",
        [self jsStr:t.taskDescription ?: @""], [self jsStr:[e localizedDescription]]]];
}

#pragma mark 导航拦截桥(qkbridge:// —— 不依赖 messageHandler 注入,任何 origin 可用)

- (void)webView:(WKWebView *)wv decidePolicyForNavigationAction:(WKNavigationAction *)action
        decisionHandler:(void (^)(WKNavigationActionPolicy))handler {
    NSURL *url = action.request.URL;
    if (url && [url.scheme caseInsensitiveCompare:@"qkbridge"] == NSOrderedSame) {
        handler(WKNavigationActionPolicyCancel);
        [self handleBridgeURL:url];
        return;
    }
    handler(WKNavigationActionPolicyAllow);
}

static NSString *queryOf(NSURL *url, NSString *key) {
    NSURLComponents *c = [NSURLComponents componentsWithURL:url resolvingAgainstBaseURL:NO];
    for (NSURLQueryItem *q in c.queryItems) {
        if ([q.name isEqualToString:key]) return [q.value stringByRemovingPercentEncoding] ?: @"";
    }
    return @"";
}

- (void)handleBridgeURL:(NSURL *)url {
    NSString *cmd = url.host ?: @"";
    if ([cmd isEqualToString:@"probe"]) {
        [self evalUI:@"window.__pong && __pong()"];
    } else if ([cmd isEqualToString:@"loginState"]) {
        if (self.loginDone) [self evalUI:@"window.__onLogin && __onLogin(true)"];
    } else if ([cmd isEqualToString:@"showLogin"]) {
        [self showLogin];
    } else if ([cmd isEqualToString:@"hideLogin"]) {
        self.api.hidden = YES;
    } else if ([cmd isEqualToString:@"fetch"]) {
        NSString *callId = queryOf(url, @"callId");
        NSString *furl = queryOf(url, @"url");
        NSString *opts = queryOf(url, @"opts");
        NSString *js = [NSString stringWithFormat:@"window.__doFetch && __doFetch(%@,%@,%@)",
                        [self jsStr:callId], [self jsStr:furl], [self jsStr:opts]];
        dispatch_async(dispatch_get_main_queue(), ^{
            [self.api evaluateJavaScript:js completionHandler:^(id r, NSError *e) {
                if (e) {
                    NSData *jd = [NSJSONSerialization dataWithJSONObject:@{@"error":@"夸克页面未就绪"} options:0 error:nil];
                    [self evalUI:[NSString stringWithFormat:@"window.__bridgeResult && __bridgeResult(%@,%@)",
                        [self jsStr:callId], [self jsStr:[[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding]]]];
                }
            }];
        });
    } else if ([cmd isEqualToString:@"download"]) {
        [self startDownload:queryOf(url, @"url") name:queryOf(url, @"name")];
    }
}

#pragma mark JS 面板(alert/confirm 必须实现,否则 alert 会冻死 JS)

- (void)webView:(WKWebView *)wv runJavaScriptAlertPanelWithMessage:(NSString *)message
        initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(void))h {
    UIAlertController *ac = [UIAlertController alertControllerWithTitle:@"QuarkLink" message:message preferredStyle:UIAlertControllerStyleAlert];
    [ac addAction:[UIAlertAction actionWithTitle:@"好" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { h(); }]];
    [self presentViewController:ac animated:YES completion:nil];
}

- (void)webView:(WKWebView *)wv runJavaScriptConfirmPanelWithMessage:(NSString *)message
        initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(BOOL))h {
    UIAlertController *ac = [UIAlertController alertControllerWithTitle:@"QuarkLink" message:message preferredStyle:UIAlertControllerStyleAlert];
    [ac addAction:[UIAlertAction actionWithTitle:@"好" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { h(YES); }]];
    [ac addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:^(UIAlertAction *a) { h(NO); }]];
    [self presentViewController:ac animated:YES completion:nil];
}

#pragma mark 导航诊断(白屏/加载失败直接上屏)

- (void)webView:(WKWebView *)wv didFinishNavigation:(WKNavigation *)n {
    [self evalUI:@"window.__stage && __stage('HTML 已加载')"];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        [self evalUI:@"window.__handshake && __handshake()"];
    });
}

- (void)webView:(WKWebView *)wv didFailNavigation:(WKNavigation *)n withError:(NSError *)e {
    [self evalUI:[NSString stringWithFormat:@"window.__fatal && __fatal(%@)", [self jsStr:[e localizedDescription]]]];
}

- (void)webView:(WKWebView *)wv didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e {
    /* 本地 HTTP 失败 → 降级 file://(一次性) */
    NSString *cur = wv.URL.absoluteString ?: @"";
    if (!self.usedFileFallback && [cur containsString:@"127.0.0.1:18317"]) {
        self.usedFileFallback = YES;
        NSString *path = [[NSBundle mainBundle] pathForResource:@"index" ofType:@"html"];
        if (path) {
            NSURL *dir = [NSURL fileURLWithPath:[path stringByDeletingLastPathComponent]];
            [wv loadFileURL:[NSURL fileURLWithPath:path] allowingReadAccessToURL:dir];
            return;
        }
    }
    [self evalUI:[NSString stringWithFormat:@"window.__fatal && __fatal(%@)", [self jsStr:[e localizedDescription]]]];
}

#pragma mark uiLog(console 转发上屏)

- (void)logFromJS:(NSString *)s {
    [self evalUI:[NSString stringWithFormat:@"window.__nlog && __nlog(%@)", [self jsStr:s ?: @""]]];
}

@end

int main(int argc, char *argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, @"AppDelegate");
    }
}
