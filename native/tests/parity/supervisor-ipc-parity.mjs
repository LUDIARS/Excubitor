#!/usr/bin/env node
// Stage 3a parity: the C++ local-control server (excubitor-ipc-echo) against the Node
// LocalControlServer (ipc-echo-server.ts), both with the same echo handler. Every case is sent as
// raw bytes on a new connection to each; the response lines (bytes) and whether the server closed
// the connection must be equal. This covers framing, JSON errors and LocalControlRequestSchema's
// messages; the dispatcher is covered by the unit tests.
//
//   node native/tests/parity/supervisor-ipc-parity.mjs --native build-native/Release/excubitor-ipc-echo.exe
import { spawn } from 'node:child_process';
import { createConnection } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { randomBytes } from 'node:crypto';

const ROOT = resolve(import.meta.dirname, '../../..');
const nativeIndex = process.argv.indexOf('--native');
if (nativeIndex < 0) {
  process.stderr.write('usage: supervisor-ipc-parity.mjs --native <excubitor-ipc-echo>\n');
  process.exit(2);
}
const nativeExe = resolve(process.argv[nativeIndex + 1]);

function endpoint(tag) {
  const name = `excubitor-ipc-parity-${tag}-${randomBytes(4).toString('hex')}`;
  return process.platform === 'win32' ? `\\\\.\\pipe\\${name}` : join(tmpdir(), `${name}.sock`);
}

function startServer(command, args) {
  return new Promise((resolveStart, reject) => {
    const child = spawn(command, args, { cwd: ROOT, stdio: ['pipe', 'pipe', 'inherit'] });
    let out = '';
    child.stdout.on('data', (chunk) => {
      out += chunk;
      if (out.includes('listening')) resolveStart(child);
    });
    child.on('exit', (code) => reject(new Error(`${command} exited with ${code} before listening`)));
  });
}

/** Sends the bytes and collects lines until `count` arrived, the peer closed, or 2 s passed. */
function send(path, bytes, count) {
  return new Promise((resolveSend) => {
    const socket = createConnection(path);
    let buffer = '';
    const lines = [];
    let closed = false;
    const finish = () => {
      clearTimeout(timer);
      socket.destroy();
      resolveSend({ lines, closed });
    };
    const timer = setTimeout(finish, 2000);
    socket.setEncoding('utf8');
    socket.on('connect', () => socket.write(bytes));
    socket.on('data', (chunk) => {
      buffer += chunk;
      let index;
      while ((index = buffer.indexOf('\n')) >= 0) {
        lines.push(buffer.slice(0, index));
        buffer = buffer.slice(index + 1);
      }
      if (lines.length >= count) setTimeout(() => finish(), 50);
    });
    socket.on('end', () => {
      closed = true;
      finish();
    });
    socket.on('error', () => finish());
  });
}

const base = { protocol_version: 1, operation_id: 'op-1', target: { kind: 'service', code: 'demo' }, action: 'status', actor: 't' };
const objects = [
  null, 1, 'x', [], {}, base, true,
  { ...base, protocol_version: 3 }, { ...base, protocol_version: undefined }, { ...base, protocol_version: '1' },
  { ...base, operation_id: '' }, { ...base, operation_id: 'a b' }, { ...base, operation_id: 'x'.repeat(129) },
  { ...base, operation_id: 5 }, { ...base, operation_id: 'x'.repeat(128) }, { ...base, operation_id: 'A.z_0:-' },
  { ...base, target: undefined }, { ...base, target: {} }, { ...base, target: { kind: 'other' } }, { ...base, target: 'svc' },
  { ...base, target: { kind: 'service' } }, { ...base, target: { kind: 'service', code: '' } },
  { ...base, target: { kind: 'excubitor', code: 'x' } }, { ...base, target: { kind: 'excubitor' } }, { ...base, target: null },
  { ...base, target: { kind: 'service', code: 'é'.repeat(128) } }, { ...base, target: { kind: 'service', code: '😀'.repeat(64) } },
  { ...base, target: { kind: 'service', code: '😀'.repeat(65) } }, { ...base, target: { kind: 'service', code: 'x'.repeat(129) } },
  { ...base, action: 'bogus' }, { ...base, action: 3 }, { ...base, action: undefined }, { ...base, action: 'START' },
  { ...base, actor: '' }, { ...base, actor: undefined }, { ...base, actor: null }, { ...base, actor: 'a'.repeat(257) },
  { ...base, dispatch: 'later' }, { ...base, dispatch: null }, { ...base, dispatch: 'commit' }, { ...base, dispatch: 'prepare' },
  { ...base, extra: 1, more: 2 }, { ...base, extra: 1, action: 'bogus' }, { ...base, extra: 1, parameters: { port: 1 } },
  { ...base, parameters: { port: 1 } }, { ...base, parameters: {} },
  { ...base, action: 'kill-port', parameters: { port: 0 } }, { ...base, action: 'kill-port', parameters: { port: 1.5 } },
  { ...base, action: 'kill-port', parameters: { port: 70000 } }, { ...base, action: 'kill-port', parameters: { x: 1 } },
  { ...base, action: 'kill-port', parameters: null }, { ...base, action: 'kill-port', parameters: { port: '80' } },
  { ...base, action: 'kill-port', parameters: { port: 65535, prompt: 'fix' } }, { ...base, action: 'claude-port-fix', parameters: {} },
  { ...base, action: 'kill-port', parameters: { prompt: 'p'.repeat(4097) } }, { ...base, action: 'kill-port', parameters: { port: 0.5, x: 1 } },
  { ...base, action: 'kill-port', target: { kind: 'excubitor' } }, { ...base, action: 'kill-port', target: { kind: 'excubitor' }, extra: 1 },
  { ...base, operation_id: '', action: 'bogus' }, { ...base, target: { kind: 'service', code: 7 } },
  { protocol_version: 1, operation_id: 'x-only' }, { operation_id: ['a'] },
];
const cases = objects.map((value) => ({ name: JSON.stringify(value)?.slice(0, 80) ?? 'undefined', bytes: `${JSON.stringify(value)}\n`, count: 1 }));
// v2 is native-only for service lifecycle commands. Status is rejected on
// both servers. Pin each full wire reply, including the diagnostic and EOF,
// so neither success nor an arbitrary pair of identical errors can pass.
const v2Status = { name: 'v2 service status rejection', bytes: JSON.stringify({ ...base, protocol_version: 2 }) + '\n', count: 1 };
cases.push(v2Status);
function rejection(message) {
  const line = JSON.stringify({
    protocol_version: 1, operation_id: 'op-1', ok: false, state: 'failed',
    error: { code: 'INVALID_REQUEST', message },
  });
  return JSON.stringify({ lines: [line], closed: false });
}
const raw = [
  ['not json', '{not json\n', 1],
  ['empty lines only', '\n\r\n\n', 0],
  ['CRLF and two lines', `${JSON.stringify(base)}\r\n${JSON.stringify({ ...base, operation_id: 'op-2' })}\n`, 2],
  ['numbers 1.0 and 1e0', '{"protocol_version":1.0,"operation_id":"op-n","target":{"kind":"service","code":"demo"},"action":"status","actor":"t"}\n{"protocol_version":1e0,"operation_id":"op-e","target":{"kind":"service","code":"demo"},"action":"status","actor":"t"}\n', 2],
  ['escaped unicode', '{"protocol_version":1,"operation_id":"op-u","target":{"kind":"service","code":"\\u00e9\\ud83d\\ude00"},"action":"status","actor":"\\u0074"}\n', 1],
  ['duplicate key (last wins)', '{"protocol_version":1,"operation_id":"op-d","target":{"kind":"service","code":"a"},"target":{"kind":"excubitor"},"action":"status","actor":"t"}\n', 1],
  ['trailing comma', '{"protocol_version":1,}\n', 1],
  ['frame too large', 'x'.repeat(70 * 1024), 1],
  ['line too large after a valid line', `${JSON.stringify(base)}\n${'y'.repeat(70 * 1024)}\n`, 2],
  ['partial line then close', JSON.stringify(base), 0],
];
for (const [name, bytes, count] of raw) cases.push({ name, bytes, count });

const nodeEndpoint = endpoint('node');
const nativeEndpoint = endpoint('native');
const nodeServer = await startServer(process.execPath, [join(ROOT, 'node_modules/tsx/dist/cli.mjs'), join(ROOT, 'native/tests/parity/ipc-echo-server.ts'), nodeEndpoint]);
const nativeServer = await startServer(nativeExe, [nativeEndpoint]);

let failures = 0;
try {
  for (const testCase of cases) {
    const [fromNode, fromNative] = await Promise.all([
      send(nodeEndpoint, testCase.bytes, testCase.count),
      send(nativeEndpoint, testCase.bytes, testCase.count),
    ]);
    // On a Windows named pipe Node's socket.end() after FRAME_TOO_LARGE does not reach the client as
    // EOF (libuv shuts a pipe down without closing it); C++ closes. Compare the close on POSIX only.
    if (process.platform === 'win32' && testCase !== v2Status) {
      delete fromNode.closed;
      delete fromNative.closed;
    }
    const same = testCase === v2Status
      ? JSON.stringify(fromNode) === rejection('Invalid literal value, expected 1') &&
        JSON.stringify(fromNative) === rejection("protocol version 2 is for a service's start, stop and restart")
      : JSON.stringify(fromNode) === JSON.stringify(fromNative);
    if (!same) {
      failures += 1;
      process.stdout.write(`DIFF ${testCase.name}\n  node:   ${JSON.stringify(fromNode)}\n  native: ${JSON.stringify(fromNative)}\n`);
    } else {
      process.stdout.write(`ok   ${testCase.name}\n`);
    }
  }
} finally {
  nodeServer.stdin.end();
  nativeServer.stdin.end();
}
process.stdout.write(failures === 0 ? `parity: ${cases.length - 1} equal and both v2 rejection contracts verified\n` : `parity: ${failures} of ${cases.length} differ\n`);
process.exit(failures === 0 ? 0 : 1);
