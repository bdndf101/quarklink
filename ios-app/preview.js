/* iOS App 界面预览(静态):serve Resources/index.html */
const http = require('http');
const fs = require('fs');
const path = require('path');
http.createServer((req, res) => {
  res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
  res.end(fs.readFileSync(path.join(__dirname, 'Resources', 'index.html')));
}).listen(8005, '::', () => console.log('preview on :8005'));
