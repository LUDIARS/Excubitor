#!/usr/bin/env node
// Runs the Node excubitorctl and the C++ excubitorctl side by side and compares stdout, stderr and
// the exit code (operation_id masked). Every case talks to a fake supervisor on a throwaway
// endpoint (EXCUBITOR_CONTROL_ENDPOINT), so mutating actions never reach the real supervisor.
// The activation case uses a scheduled-task / service name that does not exist.
//
//   node native/tests/parity/ctl-parity.mjs --native build-native/Release/excubitorctl.exe
//     [--node-cli dist/local-control/cli.js]   (default: src/local-control/cli.ts through tsx)
//     [--skip-activation]                      (skip the ~30 s case that waits for the OS manager)
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { existsSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

const repoRoot = resolve(import.meta.dirname, '../../..');
const { values } = parseArgs({
  options: {
    native: { type: 'string' },
    'node-cli': { type: 'string' },
    'skip-activation': { type: 'boolean', default: false },
  },
});
if (!values.native) {
  process.stderr.write('usage: ctl-parity.mjs --native <excubitorctl> [--node-cli <cli.js>] [--skip-activation]\n');
  process.exit(2);
}
const nativeCli = resolve(values.native);
const nodeCommand = values['node-cli']
  ? [process.execPath, resolve(values['node-cli'])]
  : [process.execPath, join(repoRoot, 'node_modules/tsx/dist/cli.mjs'), join(repoRoot, 'src/local-control/cli.ts')];

function newEndpoint() {
  const id = randomBytes(8).toString('hex');
  return process.platform === 'win32'
    ? `\\\\.\\pipe\\excubitor-ctl-parity-${id}`
    : join(tmpdir(), `excubitor-ctl-parity-${id}.sock`);
}

/** A fake supervisor: `reply(request)` returns the raw text to write, or null to close silently. */
async function withServer(reply, run) {
  const endpoint = newEndpoint();
  const server = createServer((socket) => {
    let buffer = '';
    socket.setEncoding('utf8');
    socket.on('data', (chunk) => {
      buffer += chunk;
      const newline = buffer.indexOf('\n');
      if (newline < 0) return;
      const request = JSON.parse(buffer.slice(0, newline));
      buffer = '';
      const text = reply(request);
      if (text === null) socket.end();
      else socket.end(text);
    });
    socket.on('error', () => {});
  });
  await new Promise((resolveListen) => server.listen(endpoint, resolveListen));
  try {
    return await run(endpoint);
  } finally {
    await new Promise((resolveClose) => server.close(resolveClose));
    if (process.platform !== 'win32' && existsSync(endpoint)) rmSync(endpoint);
  }
}

function runCli(command, args, env) {
  return new Promise((resolveRun) => {
    const child = spawn(command[0], [...command.slice(1), ...args], {
      env: { ...process.env, ...env },
      windowsHide: true,
    });
    const out = [];
    const err = [];
    child.stdout.on('data', (chunk) => out.push(chunk));
    child.stderr.on('data', (chunk) => err.push(chunk));
    child.on('close', (code) => resolveRun({
      code,
      stdout: Buffer.concat(out).toString('utf8'),
      stderr: Buffer.concat(err).toString('utf8'),
    }));
  });
}

const mask = (text) => text
  .replace(/"operation_id":"[^"]*"/g, '"operation_id":"<op>"')
  .replace(/^[0-9a-f-]{36}: /gm, '<op>: ')
  .replace(/expected [0-9a-f-]{36}/g, 'expected <op>');

const line = (value) => `${JSON.stringify(value)}\n`;
const base = (request) => ({ protocol_version: 1, operation_id: request.operation_id });

function completedFor(request) {
  if (request.action === 'status') {
    return request.target.kind === 'service'
      ? line({ ...base(request), ok: true, state: 'completed', payload: { pid: 4242, kind: 'service-status', code: request.target.code, runtime: 'node', state: 'running', running: true } })
      : line({ state: 'completed', ok: true, ...base(request), payload: { kind: 'excubitor-status', state: 'running', desired_state: 'running', pid: 77, restart_count: 2, last_exit_code: null, last_signal: null, last_error: null } });
  }
  if (request.action === 'kill-port' || request.action === 'claude-port-fix') {
    return line({ ...base(request), ok: true, state: 'completed', payload: { kind: 'emergency-result', value: { ok: true, action: request.action, code: request.target.code, port: request.parameters?.port ?? null, pids: [11, 12], stdout: `${request.action} done ✓`, stderr: '' } } });
  }
  return line({ ...base(request), ok: true, state: 'completed', payload: { kind: 'control-result', value: { stderr: '', ok: true, stdout: '', exit_code: 0, command: `${request.action} ${request.target.code ?? 'excubitor'}`, command_truncated: true } } });
}

const failed = (request) => line({ ...base(request), ok: false, state: 'failed', payload: { kind: 'control-result', value: { ok: false, stdout: '', stderr: 'boom\n\twith "quotes"', exit_code: 3, command: 'x' } }, error: { code: 'CONTROL_FAILED', message: 'boom' } });
const failedBare = (request) => line({ ...base(request), ok: false, state: 'failed', error: { code: 'UNKNOWN_SERVICE', message: `unknown service: ${request.target.code}` } });
const accepted = (request) => line({ ...base(request), ok: true, state: 'accepted', payload: { kind: 'accepted', deferred: true, target_key: request.target.kind === 'service' ? `service:${request.target.code}` : 'excubitor' } });
const bareCompleted = (request) => `\r\n${line({ ...base(request), ok: true, state: 'completed' })}`;
const mismatch = (request) => line({ ...base(request), operation_id: 'someone-else', ok: true, state: 'completed' });
const oversized = () => `${'x'.repeat(70 * 1024)}\n`;

const actions = ['start', 'stop', 'restart', 'status', 'kill-port', 'claude-port-fix'];
const cases = [];
for (const json of [true, false]) {
  const flag = json ? ['--json'] : [];
  for (const action of actions) {
    cases.push({ name: `service ${action}`, args: ['service', 'demo', action, ...flag], reply: completedFor });
    cases.push({ name: `excubitor ${action}`, args: ['excubitor', action, ...flag], reply: completedFor });
  }
  cases.push({ name: 'kill-port --port', args: ['service', 'demo', 'kill-port', '--port=17332', ...flag], reply: completedFor });
  cases.push({ name: 'kill-port --port hex', args: ['service', 'demo', 'kill-port', '--port=0x10', ...flag], reply: completedFor });
  cases.push({ name: 'start --port (refused by schema)', args: ['service', 'demo', 'start', '--port=5', ...flag], reply: completedFor });
  cases.push({ name: 'long code (refused by schema)', args: ['service', 'c'.repeat(129), 'status', ...flag], reply: completedFor });
  cases.push({ name: 'failed with payload', args: ['service', 'demo', 'restart', ...flag], reply: failed });
  cases.push({ name: 'failed bare', args: ['service', 'nosuch', 'stop', ...flag], reply: failedBare });
  cases.push({ name: 'accepted', args: ['service', 'demo', 'restart', ...flag], reply: accepted });
  cases.push({ name: 'completed without payload', args: ['excubitor', 'status', ...flag], reply: bareCompleted });
  cases.push({ name: 'operation id mismatch', args: ['excubitor', 'status', ...flag], reply: mismatch });
  cases.push({ name: 'closed before a response', args: ['excubitor', 'status', ...flag], reply: () => null });
  cases.push({ name: 'oversized frame', args: ['excubitor', 'status', ...flag], reply: oversized });
  cases.push({ name: 'no supervisor (status)', args: ['excubitor', 'status', ...flag], noServer: true });
}
for (const args of [[], ['service'], ['service', 'demo'], ['service', 'demo', 'jump'], ['excubitor', 'kill-port'],
  ['service', '', 'start'], ['service', 'demo', 'start', '--port=0'], ['service', 'demo', 'start', '--port='],
  ['service', 'demo', 'kill-port', '--port=1', '--port=2'], ['excubitor', 'status', 'extra'], ['--json']]) {
  cases.push({ name: `usage ${JSON.stringify(args)}`, args, reply: completedFor });
}
cases.push({ name: 'excubitor kill-port (refused by schema)', args: ['excubitor', 'kill-port', '--port=5', '--json'], reply: completedFor });
if (!values['skip-activation']) {
  cases.push({ name: 'no supervisor, activation fails', args: ['service', 'demo', 'restart', '--json'], noServer: true,
    env: { EXCUBITOR_SERVICE_NAME: `ExcubitorParityAbsent${randomBytes(4).toString('hex')}` } });
}

let failures = 0;
for (const testCase of cases) {
  const compare = async (endpoint) => {
    const env = { EXCUBITOR_CONTROL_ENDPOINT: endpoint, ...(testCase.env ?? {}) };
    const [node, native] = await Promise.all([runCli(nodeCommand, testCase.args, env), runCli([nativeCli], testCase.args, env)]);
    return { node, native };
  };
  const { node, native } = testCase.noServer
    ? await compare(newEndpoint())
    : await withServer(testCase.reply, compare);
  const same = node.code === native.code && mask(node.stdout) === mask(native.stdout) && mask(node.stderr) === mask(native.stderr);
  if (same) {
    process.stdout.write(`ok   ${testCase.name}\n`);
  } else {
    failures += 1;
    process.stdout.write(`FAIL ${testCase.name}\n  node:   ${JSON.stringify({ code: node.code, out: mask(node.stdout), err: mask(node.stderr) })}\n  native: ${JSON.stringify({ code: native.code, out: mask(native.stdout), err: mask(native.stderr) })}\n`);
  }
}
process.stdout.write(`${cases.length - failures}/${cases.length} cases match\n`);
process.exitCode = failures === 0 ? 0 : 1;
