// Тест LSP references/rename (E-6): все вхождения считаются токенами,
// rename применяется текстом — после rename компилятор обязан быть чист
// (проверяем настоящим kinic check по переименованному файлу).
// Запуск: KINIC_PATH=/path/to/kinic node tools/lsp_refs_rename_test.js
const { spawn, spawnSync } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const KINIC = process.env.KINIC_PATH || process.argv[2] ||
  (process.platform === 'win32' ? 'compiler/build/kinic.exe' : 'compiler/build/kinic');

function frame(obj) {
  const b = Buffer.from(JSON.stringify(obj), 'utf8');
  return Buffer.concat([Buffer.from('Content-Length: ' + b.length + '\r\n\r\n'), b]);
}

const text =
  'fn greet(name: u32) -> u32 { return name + 1; }\n' +   // 0
  'app_entry {\n' +                                        // 1
  '    let value = greet(41);\n' +                         // 2: greet char 16, value char 8
  '    print(value);\n' +                                  // 3
  '    print(greet(value));\n' +                           // 4
  '}\n';                                                   // 5
const uri = 'file:///tmp/lsp_refs_test/main.vc';

const msgs = [
  { jsonrpc: '2.0', id: 1, method: 'initialize', params: { rootUri: 'file:///tmp/lsp_refs_test' } },
  { jsonrpc: '2.0', method: 'initialized', params: {} },
  { jsonrpc: '2.0', method: 'textDocument/didOpen',
    params: { textDocument: { uri, languageId: 'kinii', version: 1, text } } },
  // references на greet-вызове (строка 2, 'greet' начинается с char 16)
  { jsonrpc: '2.0', id: 100, method: 'textDocument/references',
    params: { textDocument: { uri }, position: { line: 2, character: 18 },
              context: { includeDeclaration: true } } },
  // rename value -> total (объявление: строка 2, char 10 — внутри 'value')
  { jsonrpc: '2.0', id: 101, method: 'textDocument/rename',
    params: { textDocument: { uri }, position: { line: 2, character: 10 }, newName: 'total' } },
  // rename greet -> salut (объявление в строке 0, char 4)
  { jsonrpc: '2.0', id: 102, method: 'textDocument/rename',
    params: { textDocument: { uri }, position: { line: 0, character: 4 }, newName: 'salut' } },
  // невалидное имя — честная ошибка JSON-RPC
  { jsonrpc: '2.0', id: 103, method: 'textDocument/rename',
    params: { textDocument: { uri }, position: { line: 2, character: 10 }, newName: '123bad' } },
  { jsonrpc: '2.0', method: 'shutdown', params: {} },
  { jsonrpc: '2.0', method: 'exit' },
];

const p = spawn(KINIC, ['lsp'], { windowsHide: true });
let payload = Buffer.alloc(0);
for (const m of msgs) payload = Buffer.concat([payload, frame(m)]);
p.stdin.end(payload);
let resp = '';
p.stdout.on('data', (d) => (resp += d.toString('utf8')));
p.on('exit', (code) => {
  const outs = resp.split(/(?=Content-Length:)/).filter((x) => x.trim())
    .map((x) => x.replace(/^Content-Length: \d+\r\n\r\n/s, ''))
    .map((b) => { try { return JSON.parse(b); } catch (e) { return null; } })
    .filter((j) => j && typeof j.id === 'number');
  const byId = (id) => outs.find((o) => o.id === id);
  let fails = 0;
  const fail = (m) => { console.log('FAIL: ' + m); ++fails; };

  // references на greet: объявление + 2 вызова = 3 места, все в нашем uri
  const refs = byId(100);
  const locs = refs && refs.result ? refs.result : null;
  if (!locs || locs.length !== 3) fail('references greet: ждали 3, получили ' + JSON.stringify(locs));
  else if (!locs.every((l) => l.uri === uri)) fail('references greet: чужие uri ' + JSON.stringify(locs.map((l) => l.uri)));

  // Применение WorkspaceEdit к тексту (правки в одном файле, назад→вперёд)
  function applyEdits(src, result) {
    const lines = src.split('\n');
    const edits = [];
    for (const u of Object.keys(result.changes || {}))
      for (const e of result.changes[u]) edits.push(e);
    edits.sort((a, b) => (b.range.start.line - a.range.start.line) ||
                         (b.range.start.character - a.range.start.character));
    for (const e of edits) {
      const ln = lines[e.range.start.line];
      if (ln === undefined) continue;
      lines[e.range.start.line] =
        ln.slice(0, e.range.start.character) + e.newText + ln.slice(e.range.end.character);
    }
    return lines.join('\n');
  }
  function checkClean(srcText, label) {
    const f = path.join(os.tmpdir(), 'kinii_rename_check.vc');
    fs.writeFileSync(f, srcText, 'utf8');
    const r = spawnSync(KINIC, ['check', f], { encoding: 'utf8' });
    if (r.status !== 0) fail(label + ': kinic check после rename упал:\n' + (r.stdout || '') + (r.stderr || ''));
  }

  const r101 = byId(101);
  if (!r101 || !r101.result) fail('rename value: нет результата ' + JSON.stringify(r101));
  else {
    const after = applyEdits(text, r101.result);
    if (after.indexOf('total') < 0 || /\bvalue\b/.test(after)) fail('rename value: текст не переименован:\n' + after);
    else checkClean(after, 'rename value->total');
  }
  const r102 = byId(102);
  if (!r102 || !r102.result) fail('rename greet: нет результата ' + JSON.stringify(r102));
  else {
    const after = applyEdits(text, r102.result);
    if (after.indexOf('salut(') < 0 || /greet/.test(after)) fail('rename greet: текст не переименован:\n' + after);
    else checkClean(after, 'rename greet->salut');
  }
  const r103 = byId(103);
  if (!r103 || !r103.error) fail('rename bad name: ждали error, получили ' + JSON.stringify(r103));

  if (fails) { console.log('LSP_REFS_RENAME: FAIL (' + fails + ')'); process.exit(1); }
  console.log('LSP_REFS_RENAME: OK (references=3, rename value/greet чистые, bad-name отклонён)');
  process.exit(code === 0 ? 0 : 1);
});
setTimeout(() => { console.log('FAIL: сервер не ответил за 8 с'); process.exit(1); }, 8000);
