package com.quarklink;

import android.app.Activity;
import android.content.ContentValues;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.MediaStore;
import android.webkit.JavascriptInterface;
import android.webkit.WebSettings;
import android.webkit.WebView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.concurrent.atomic.AtomicLong;

public class MainActivity extends Activity {

    private WebView webView;
    private static final int MT = 16;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        webView = new WebView(this);
        WebSettings s = webView.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        webView.addJavascriptInterface(new Bridge(), "nativeBridge");
        setContentView(webView);
        webView.loadUrl("file:///android_asset/index.html");
    }

    /* ---------- helpers ---------- */

    private void eval(final String js) {
        runOnUiThread(new Runnable() {
            public void run() { webView.evaluateJavascript(js, null); }
        });
    }

    /** JSON 字符串转义(足够覆盖文本) */
    static String jsStr(String s) {
        if (s == null) s = "";
        StringBuilder b = new StringBuilder("\"");
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"': b.append("\\\""); break;
                case '\\': b.append("\\\\"); break;
                case '\n': b.append("\\n"); break;
                case '\r': b.append("\\r"); break;
                case '\t': b.append("\\t"); break;
                default:
                    if (c < 0x20) b.append(String.format("\\u%04x", (int) c));
                    else b.append(c);
            }
        }
        return b.append('"').toString();
    }

    private static String[] headerLines(String headersStr) {
        if (headersStr == null) return new String[0];
        return headersStr.split("\n");
    }

    /* ---------- JS 桥 ---------- */

    class Bridge {

        @JavascriptInterface
        public void fetch(final String callId, final String url, final String method,
                          final String headersStr, final String body) {
            new Thread(new Runnable() { public void run() {
                HttpURLConnection c = null;
                try {
                    c = (HttpURLConnection) new URL(url).openConnection();
                    c.setRequestMethod(method == null || method.isEmpty() ? "GET" : method);
                    c.setConnectTimeout(15000);
                    c.setReadTimeout(60000);
                    c.setInstanceFollowRedirects(true);
                    for (String line : headerLines(headersStr)) {
                        int i = line.indexOf(':');
                        if (i <= 0) continue;
                        c.setRequestProperty(line.substring(0, i).trim(), line.substring(i + 1).trim());
                    }
                    if (body != null && body.length() > 0) {
                        c.setDoOutput(true);
                        OutputStream os = c.getOutputStream();
                        os.write(body.getBytes("UTF-8"));
                        os.close();
                    }
                    int status = c.getResponseCode();
                    InputStream is = (status >= 400) ? c.getErrorStream() : c.getInputStream();
                    ByteArrayOutputStream bos = new ByteArrayOutputStream();
                    byte[] b = new byte[65536];
                    int n;
                    while (is != null && (n = is.read(b)) > 0) bos.write(b, 0, n);
                    if (is != null) is.close();
                    String respBody = new String(bos.toByteArray(), "UTF-8");
                    eval("window.__bridgeResult&&__bridgeResult(" + jsStr(callId) + ",{\"ok\":" + (status < 400)
                            + ",\"status\":" + status + ",\"body\":" + jsStr(respBody) + "})");
                } catch (Exception e) {
                    eval("window.__bridgeResult&&__bridgeResult(" + jsStr(callId) + ",{\"ok\":false,\"error\":"
                            + jsStr(String.valueOf(e.getMessage())) + "})");
                } finally {
                    if (c != null) c.disconnect();
                }
            }}).start();
        }

        @JavascriptInterface
        public void download(final String name, final String url, final String headersStr) {
            new Thread(new Runnable() { public void run() {
                try {
                    doDownload(name, url, headersStr);
                } catch (final Exception e) {
                    eval("window.__dlEvent&&__dlEvent(" + jsStr(name) + ",-1," + jsStr(String.valueOf(e.getMessage())) + ")");
                }
            }}).start();
        }
    }

    /* ---------- 16 线程 Range 下载 ---------- */

    private void doDownload(String name, String url, String headersStr) throws Exception {
        cachedTarget = null;   /* 每个文件独立条目 */
        /* 探测:大小 + Range 支持 */
        HttpURLConnection p = (HttpURLConnection) new URL(url).openConnection();
        for (String line : headerLines(headersStr)) {
            int i = line.indexOf(':');
            if (i <= 0) continue;
            p.setRequestProperty(line.substring(0, i).trim(), line.substring(i + 1).trim());
        }
        p.setRequestProperty("Range", "bytes=0-0");
        int psc = p.getResponseCode();
        long total = -1;
        boolean ranged = false;
        if (psc == 206) {
            ranged = true;
            String cr = p.getHeaderField("Content-Range");   /* bytes 0-0/12345 */
            if (cr != null) {
                int s = cr.lastIndexOf('/');
                if (s >= 0) total = Long.parseLong(cr.substring(s + 1).trim());
            }
        } else if (psc == 200) {
            String cl = p.getHeaderField("Content-Length");
            if (cl != null) total = Long.parseLong(cl.trim());
        }
        p.disconnect();
        if (psc != 206 && psc != 200) throw new Exception("probe HTTP " + psc);
        if (total < 0) throw new Exception("未知大小");

        final AtomicLong got = new AtomicLong(0);
        final long fTotal = total;

        Thread reporter = new Thread(new Runnable() { public void run() {
            try {
                for (;;) {
                    Thread.sleep(700);
                    long g = got.get();
                    eval("window.__dlEvent&&__dlEvent(" + jsStr(name) + "," + (g * 100 / fTotal) + ",\"\")");
                    if (g >= fTotal) break;
                }
            } catch (InterruptedException ignored) { }
        }});

        if (!ranged || total < 4 * 1024 * 1024) {
            /* 单连接 */
            HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
            for (String line : headerLines(headersStr)) {
                int i = line.indexOf(':');
                if (i <= 0) continue;
                c.setRequestProperty(line.substring(0, i).trim(), line.substring(i + 1).trim());
            }
            int sc = c.getResponseCode();
            if (sc != 200 && sc != 206) throw new Exception("HTTP " + sc);
            reporter.start();
            OutputStream os = openOut(name, total);
            InputStream is = c.getInputStream();
            byte[] b = new byte[65536];
            int n;
            while ((n = is.read(b)) > 0) { os.write(b, 0, n); got.addAndGet(n); }
            is.close(); os.close();
            c.disconnect();
            got.set(total);
            reporter.join();
        } else {
            /* 16 段并发(先统一创建落盘目标,避免段间竞态) */
            outTargetOnce(name);
            reporter.start();
            int nseg = (int) Math.min(MT, (total / (1024 * 1024)) + 1);
            long each = total / nseg;
            Thread[] ts = new Thread[nseg];
            final boolean[] segOk = new boolean[nseg];
            for (int i = 0; i < nseg; i++) {
                final int idx = i;
                final long start = (long) i * each;
                final long end = (i == nseg - 1) ? total - 1 : (start + each - 1);
                ts[i] = new Thread(new Runnable() { public void run() {
                    try {
                        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
                        for (String line : headerLines(headersStr)) {
                            int x = line.indexOf(':');
                            if (x <= 0) continue;
                            c.setRequestProperty(line.substring(0, x).trim(), line.substring(x + 1).trim());
                        }
                        c.setRequestProperty("Range", "bytes=" + start + "-" + end);
                        int sc = c.getResponseCode();
                        if (sc != 206 && sc != 200) throw new Exception("seg HTTP " + sc);
                        InputStream is = c.getInputStream();
                        writeSegment(name, start, is, end - start + 1, got);
                        is.close();
                        c.disconnect();
                        segOk[idx] = true;
                    } catch (Exception e) {
                        segOk[idx] = false;
                    }
                }});
                ts[i].start();
            }
            for (Thread t : ts) t.join();
            got.set(total);
            reporter.interrupt();
            finishOut(name);
            for (boolean ok : segOk) if (!ok) throw new Exception("部分分片失败");
        }
        eval("window.__dlEvent&&__dlEvent(" + jsStr(name) + ",100,\"done\")");
    }

    /* 落盘:API 29+ 走 MediaStore.Downloads(公共下载目录,免权限);旧版走公共 Download 直写 */

    private Object outTarget(String name) throws Exception {
        if (Build.VERSION.SDK_INT >= 29) {
            ContentValues v = new ContentValues();
            v.put(MediaStore.Downloads.DISPLAY_NAME, name);
            v.put(MediaStore.Downloads.MIME_TYPE, "application/octet-stream");
            v.put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/QuarkLink");
            Uri uri = getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
            if (uri == null) throw new Exception("MediaStore insert 失败");
            return uri;
        }
        File dir = new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), "QuarkLink");
        if (!dir.exists()) dir.mkdirs();
        File f = new File(dir, name);
        return f;
    }

    private OutputStream openOut(String name, long total) throws Exception {
        Object t = outTargetOnce(name);
        if (t instanceof Uri) {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor((Uri) t, "rw");
            return new FileOutputStream(pfd.getFileDescriptor());
        }
        return new FileOutputStream((File) t);
    }

    /* 分段写入 */
    private void writeSegment(String name, long offset, InputStream is, long segLen, AtomicLong got) throws Exception {
        Object t = outTargetOnce(name);
        byte[] b = new byte[262144];
        long done = 0;
        if (t instanceof Uri) {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor((Uri) t, "rw");
            FileChannel ch = new FileOutputStream(pfd.getFileDescriptor()).getChannel();
            try {
                while (done < segLen) {
                    int n = is.read(b, 0, (int) Math.min(b.length, segLen - done));
                    if (n <= 0) break;
                    ByteBuffer bb = ByteBuffer.wrap(b, 0, n);
                    ch.position(offset + done);
                    while (bb.hasRemaining()) ch.write(bb);
                    done += n;
                    got.addAndGet(n);
                }
            } finally { ch.close(); pfd.close(); }
        } else {
            RandomAccessFile raf = new RandomAccessFile((File) t, "rw");
            try {
                raf.seek(offset);
                while (done < segLen) {
                    int n = is.read(b, 0, (int) Math.min(b.length, segLen - done));
                    if (n <= 0) break;
                    raf.write(b, 0, n);
                    done += n;
                    got.addAndGet(n);
                }
            } finally { raf.close(); }
        }
        if (done < segLen) throw new Exception("segment short");
    }

    /* 复用已创建的下载条目(按 DISPLAY_NAME 查一次) */
    private Object cachedTarget;
    private Object outTargetOnce(String name) throws Exception {
        if (cachedTarget != null) return cachedTarget;
        if (Build.VERSION.SDK_INT >= 29) {
            /* 首段创建,后续段查询复用 */
            ContentValues v = new ContentValues();
            v.put(MediaStore.Downloads.DISPLAY_NAME, name);
            v.put(MediaStore.Downloads.MIME_TYPE, "application/octet-stream");
            v.put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/QuarkLink");
            Uri uri = getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
            if (uri == null) throw new Exception("MediaStore insert 失败");
            cachedTarget = uri;
            return uri;
        }
        File dir = new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), "QuarkLink");
        if (!dir.exists()) dir.mkdirs();
        cachedTarget = new File(dir, name);
        return cachedTarget;
    }

    private void finishOut(String name) { /* MediaStore 条目自动可见;老设备文件已直写 */ }

    @Override
    public void onBackPressed() {
        if (webView.canGoBack()) webView.goBack();
        else super.onBackPressed();
    }
}
