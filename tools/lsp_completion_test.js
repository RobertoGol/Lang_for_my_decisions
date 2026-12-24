// Тест LSP completion (E-2): имена в области видимости, поля после точки по
// типу (структура cross-file не нужна — тип виден в файле), модули sys/console.
// Запуск из корня репозитория: node tools/lsp_completion_test.js [путь_к_kinic]
// или KINIC_PATH=/path/to/kinic node tools/lsp_completion_test.js
const { spawn } = require('child_process');

const KINIC = process.env.KINIC_PATH || process.argv[2] ||
  (process.platform === 'win32' ? 'compiler/build/kinic.exe' : 'compiler/build/kinic');

function frame(obj) {
  const b = Buffer.from(JSON.stringify(obj), 'utf8');
  return Buffer.concat([Buffer.from('Content-Length: ' + b.length + '\r\n\r\n'), b]);
}

const text =
  'struct Point { x: u32; y: u32; }\n' +
  'fn helper(a: u32) -> u32 { return a; }\n' +
  'app_entry {\n' +
  '    let p: Point = Point { x: 1, y: 2 };\n' +
  '    let s = "abc";\n' +
  '    let prices: map<string, u32> = ["a": 1];\n' +
  '    print(p.);\n' +          // line 6, после точки char 13
  '    print(s.);\n' +          // line 7, char 13
  '    print(prices.);\n' +     // line 8, char 18
  '    print(sys.);\n' +        // line 9, char 15
  '    print(sys.time.);\n' +   // line 10, char 20
  '    print(hel);\n' +         // line 11, внутри hel char 12
  '    print(console.);\n' +    // line 12, char 19
  '}\n';
const uri = 'file:///tmp/lsp_completion_test/main.vc';

const probes = [
  { id: 100, line: 6, c: 12, want: ['x', 'y'] },
  { id: 101, line: 7, c: 12, want: ['contains', 'starts_with', 'trim', 'split'] },
  { id: 102, line: 8, c: 17, want: ['size', 'contains', 'get_or', 'keys'] },
  { id: 103, line: 9, c: 14, want: ['exit', 'time', 'rnd', 'sleep', 'args', 'fs'] },
  { id: 104, line: 10, c: 19, want: ['now'] },
  { id: 105, line: 11, c: 12, want: ['helper', 'print'] },
  { id: 106, line: 12, c: 18, want: ['print', 'read_line', 'read_int'] },
];
const msgs = [
  { jsonrpc: '2.0', id: 1, method: 'initialize', params: { rootUri: 'file:///tmp/lsp_completion_test' } },
  { jsonrpc: '2.0', method: 'initialized', params: {} },
  { jsonrpc: '2.0', method: 'textDocument/didOpen',
    params: { textDocument: { uri, languageId: 'kinii', version: 1, text } } },
  ...probes.map((p) => ({
    jsonrpc: '2.0', id: p.id, method: 'textDocument/completion',
    params: { textDocument: { uri }, position: { line: p.line, character: p.c } },
  })),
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
    .filter((j) => j && typeof j.id === 'number' && j.id >= 100);
  let fails = 0;
  for (const pr of probes) {
    const j = outs.find((o) => o.id === pr.id);
    const items = j && j.result && j.result.items ? j.result.items.map((i) => i.label) : [];
    const missing = pr.want.filter((w) => items.indexOf(w) < 0);
    if (missing.length) {
      console.log('FAIL id=' + pr.id + ' line=' + pr.line + ' нет: ' + missing.join(',') +
                  ' | есть: ' + items.slice(0, 30).join(','));
      ++fails;
    }
  }
  if (fails) { console.log('LSP_COMPLETION: FAIL (' + fails + ')'); process.exit(1); }
  console.log('LSP_COMPLETION: OK (' + probes.length + '/' + probes.length + ')');
  process.exit(code === 0 ? 0 : 1);
});
setTimeout(() => { console.log('FAIL: сервер не ответил за 8 с'); process.exit(1); }, 8000);
