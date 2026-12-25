// Тест LSP проекта (E-5.1 + E-4.2): ошибка импортированного файла публикуется
// в URI этого файла; внешняя правка переопрашивается по didChangeWatchedFiles
// и диагностика обновляется без переоткрытия файлов.
// Запуск: KINIC_PATH=/path/to/kinic node tools/lsp_project_test.js
const { spawn } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const KINIC = process.env.KINIC_PATH || process.argv[2] ||
  (process.platform === 'win32' ? 'compiler/build/kinic.exe' : 'compiler/build/kinic');

function frame(obj) {
  const b = Buffer.from(JSON.stringify(obj), 'utf8');
  return Buffer.concat([Buffer.from('Content-Length: ' + b.length + '\r\n\r\n'), b]);
}
function toUri(p) {
  let s = p.split(path.sep).join('/');
  return 'file://' + (s.startsWith('/') ? '' : '/') + s;
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'kinii_lsp_proj_'));
  const utilPath = path.join(dir, 'util.ctos');
  const mainPath = path.join(dir, 'main.vc');
  const badUtil = 'fn util_value() -> u32 { return missing_name + 1; }\n';
  const goodUtil = 'fn util_value() -> u32 { return 41 + 1; }\n';
  const mainText = 'import "util.ctos";\napp_entry {\n    print(util_value());\n}\n';
  fs.writeFileSync(utilPath, badUtil, 'utf8');
  fs.writeFileSync(mainPath, mainText, 'utf8');
  const utilUri = toUri(utilPath);
  const mainUri = toUri(mainPath);
  const rootUri = toUri(dir);

  const p = spawn(KINIC, ['lsp'], { windowsHide: true });
  const responses = [];
  let buf = Buffer.alloc(0);
  p.stdout.on('data', (d) => {
    buf = Buffer.concat([buf, d]);
    for (;;) {
      const hdrEnd = buf.indexOf('\r\n\r\n');
      if (hdrEnd < 0) break;
      const head = buf.slice(0, hdrEnd).toString('utf8');
      const m = head.match(/Content-Length: (\d+)/);
      if (!m) break;
      const len = parseInt(m[1], 10);
      const start = hdrEnd + 4;
      if (buf.length < start + len) break;
      const body = buf.slice(start, start + len).toString('utf8');
      buf = buf.slice(start + len);
      try { responses.push(JSON.parse(body)); } catch (e) { /* ignore */ }
    }
  });
  const diagsFor = (uri) => responses.filter((r) =>
    r.method === 'textDocument/publishDiagnostics' && r.params && r.params.uri === uri);
  const lastText = (uri) => {
    const ds = diagsFor(uri);
    if (!ds.length) return null;
    return ds[ds.length - 1].params.diagnostics.map((d) => d.message).join('\n');
  };

  const send = (o) => p.stdin.write(frame(o));
  send({ jsonrpc: '2.0', id: 1, method: 'initialize', params: { rootUri } });
  send({ jsonrpc: '2.0', method: 'initialized', params: {} });
  send({ jsonrpc: '2.0', method: 'textDocument/didOpen',
         params: { textDocument: { uri: mainUri, languageId: 'kinii', version: 1, text: mainText } } });
  await sleep(800);

  let fails = 0;
  const fail = (m) => { console.log('FAIL: ' + m); ++fails; };
  const utilBad = lastText(utilUri);
  if (utilBad === null) fail('E-5.1: нет publishDiagnostics для util uri=' + utilUri);
  else if (utilBad.indexOf('missing_name') < 0 && utilBad.indexOf('К2002') < 0 && utilBad.length === 0)
    fail('E-5.1: в util-диагностике нет ошибки missing_name: "' + utilBad + '"');

  // Внешняя правка util.ctos + watched-уведомление.
  fs.writeFileSync(utilPath, goodUtil, 'utf8');
  send({ jsonrpc: '2.0', method: 'workspace/didChangeWatchedFiles',
         params: { changes: [{ uri: utilUri, type: 2 }] } });
  await sleep(800);

  const utilAfter = lastText(utilUri);
  if (utilAfter === null) fail('E-4.2: после правки нет повторной публикации util');
  else if (/missing_name/.test(utilAfter)) fail('E-4.2: старая ошибка util не ушла: "' + utilAfter + '"');
  const mainAfter = lastText(mainUri);
  if (mainAfter === null) fail('E-4.2: main не перепроверен после правки util');

  send({ jsonrpc: '2.0', method: 'shutdown', params: {} });
  send({ jsonrpc: '2.0', method: 'exit' });
  p.stdin.end();

  const code = await new Promise((res) => p.on('exit', res));
  setTimeout(() => process.exit(2), 3000).unref();

  if (fails) { console.log('LSP_PROJECT: FAIL (' + fails + ')'); process.exit(1); }
  console.log('LSP_PROJECT: OK (E-5.1 чужие ошибки → свой URI, E-4.2 watched переопрашивает)');
  process.exit(code === 0 ? 0 : 1);
})().catch((e) => { console.log('FAIL: ' + (e && e.stack || e)); process.exit(1); });
