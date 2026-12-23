// What a scheduled task runs (stage 6g): `ex-native ergo-watch` and `ex-native package-audit` against Node, with a made-up ergo_pkg, npm and Concordia.
//   npm run build; node native/tests/parity/watch-parity.mjs [--keep] [--only word]
import { execFile } from 'node:child_process';
import { chmodSync, existsSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { exNative } from './support/postgres.mjs';
import { compare, freePort, repo, run } from './support/two-sites.mjs';

const NODE = { 'ergo-watch': 'update/ergo-watch/cli.js', 'package-audit': 'update/package-audit/cli.js' };
/** Its exit code, stdout and stderr. The fake Concordia lives in this process, so nothing here may block. */
const command = (site, args, env = {}) => new Promise((done) => {
  const [file, rest] = site.name === 'native' ? [exNative, args] : [process.execPath, [join(repo, 'dist', NODE[args[0]]), ...args.slice(1)]];
  execFile(file, rest, { cwd: site.root, env: { ...site.env, ...env }, encoding: 'utf8', maxBuffer: 1 << 26 }, (error, out, err) => done(`${error ? error.code : 0}\n${out}--\n${err}`));
});
const words = (text) => text
  .replace(/20\d\d-\d\d-\d\dT[\d:.]+Z/g, '<time>').replace(/20\d\d-\d\d-\d\d/g, '<day>').replace(/ergo-watch-\d{8}T\d{6}Z-[0-9a-f]{8}/g, '<run>')
  // The words of a checker or a parser are its own; what it refused stays.
  .replace(/^\{"level".*\n/gm, '').replace(/(ergo watch failed|package audit failed): \[\n[^]*?\n\]/, '$1: <why>').replace(/(ergo watch failed|package audit failed): .*(is not valid|in the runtime config).*/g, '$1: <why>')
  .replace(/(npm_json_invalid\\",\\"message\\":\\").*?\\"\}/g, '$1<why>\\"}').replace(/(npm_json_invalid — ).*/g, '$1<why>')
  // PATH may hold folders this user cannot open.
  .replace('spawn ergo_pkg EACCES', 'spawn ergo_pkg ENOENT');
const same = (name, look) => compare(name, async (site) => words(await look(site)));

/** The same "random" texts each time: pieces that the redaction rules look for, in every order. */
let seed = 7;
const pick = (list) => { seed = (seed * 1103515245 + 12345) % 2147483648; return list[Math.floor((seed / 2147483648) * list.length)]; };
const PIECES = ['token', 'my_token', 'Password', 'api-key', 'API_KEY', 'apikey', 'authorization', 'secret', 'Bearer', 'bearer ', '=', ' = ', ':', ': ', '"', '" : "', '":"', "'", '`', '(', ')', ' ', '　', '\u00a0', '\n', '\\', '\\"', '\\u00e9', '\\n', '\\\\host\\share', 'C:\\Users\\x', 'd:/work', '/home/me', '/tmp/', ' /var/log/x', '(/opt/a', '/etc/passwd', 'https://a.invalid/b?c=d', 'x+y://z', '1http://q', 'HTTP://Q', '://', '[redacted]"', '0123456789abcdef0123456789abcdef', '2222222222222222222222222222222222222222', 'abcdef0', 'g', '_', '-', '.', 'あ', '🔒', '日本語 ', 'x'];
const noise = () => Array.from({ length: 1 + Math.floor(pick([1, 3, 5, 8, 12])) }, () => pick(PIECES)).join('');

const event = (id, more) => ({ id, host: 'Ln', dependency: 'pictor', kind: 'tag', ...more });
const sample = JSON.parse(readFileSync(join(repo, 'native/tests/fixtures/ergo-watch-events.json'), 'utf8'));
const EVENTS = {
  sample,
  none: { ...sample, events: [] },
  noise: { ...sample, events: Array.from({ length: 260 }, (_, i) => event(`n${i}`, { kind: pick(['tag', 'track', 'off-main', 'run', 'review', 'merged']), next: noise(), to_tag: noise(), from_tag: pick(['', noise()]), to_rev: pick(['', 'ABCDEF0', '2222222222222222222222222222222222222222', 'zz']), trigger: noise(), origin: pick(['ai', 'pf', 'human', 'unknown']), owner: pick(['host', 'upm', '', noise()]), code: pick(['', 'pictor', noise()]), behind: pick([null, 0, 7]), review: pick([null, 12]), since_notified: pick([null, 3]), strict_ok: pick([true, false]), as_of: pick(['', 'sibling-last-fetch']), private: pick([true, false]), host: pick(['Ln', 'Pv', 'Other']) })) },
  long: { ...sample, events: [event('l', { next: 'x '.repeat(3000) }), event('m', { next: 'y'.repeat(4000) })] },
  bare: { schema: 1, generated_at: 'x', events: [event('b', {})] },
  'odd sources': { schema: 1, generated_at: 'x', events: [], sources: { concordia: 'what', revisor: 5 } },
  'another schema': { schema: 2, generated_at: 'x', events: [] },
  'an unknown kind': { ...sample, events: [event('k', { kind: 'new' })] },
};
const pending = Array.from({ length: 13 }, (_, i) => ({ dependency: `dep-${i}`, kind: ['tag', 'track', 'off-main', 'run', 'review', 'merged'][i % 6], to_tag: 'v1', to_rev: '2222222222222222222222222222222222222222', behind: i % 2 ? 3 : null, review: i % 4 ? 9 : null }));

const ERGO_PKG = `#!${process.execPath}
const { appendFileSync, copyFileSync, existsSync, readFileSync } = require('fs'); const { dirname, join } = require('path');
const base = dirname(__dirname); const args = process.argv.slice(2); const at = (name) => args[args.indexOf(name) + 1];
appendFileSync(join(base, 'asked.log'), JSON.stringify([args, process.cwd()]) + '\\n');
const said = existsSync(join(base, 'ergo-fails')) ? readFileSync(join(base, 'ergo-fails'), 'utf8') : '';
if (said) { process.stderr.write(said); process.exit(4); }
if (existsSync(join(base, 'events.json'))) copyFileSync(join(base, 'events.json'), join(at('--out'), 'events.json'));
`;
const NPM = `const { appendFileSync, readFileSync } = require('fs'); const { basename, dirname, join } = require('path');
const line = process.argv.slice(2).join(' '); const all = JSON.parse(readFileSync(join(__dirname, 'npm.json'), 'utf8'));
const answer = all[basename(process.cwd()) + ' ' + line] ?? all[line] ?? { out: '' };
process.stdout.write(typeof answer.out === 'object' ? JSON.stringify(answer.out) : answer.out ?? ''); process.stderr.write((answer.err ?? '').replaceAll('<cwd>', process.cwd())); process.exitCode = answer.code ?? 0;
`;
const outdated = (current, wanted, latest, more = {}) => ({ current, wanted, latest, dependent: 'x', ...more });
const audited = (severity, more = {}) => ({ name: 'x', severity, range: '<9', via: [{ title: `${severity} thing`, url: 'https://github.com/advisories/GHSA-1' }], fixAvailable: true, ...more });
const NPM_ANSWERS = {
  'alpha outdated --json': { code: 1, out: { zod: outdated('3.1.0', '3.9.0', '4.0.0'), '@s/safe': outdated('1.0.0', '1.1.0', '1.1.0', { type: 'dependencies' }), native: outdated('1.0.0', '1.0.1', '1.0.1'), 7: outdated(undefined, undefined, '1.0.0'), nothing: outdated('1.0.0', '1.0.0', undefined), placed: outdated('0.1.0', '0.1.1', '0.2.0', { location: 'node_modules/deep/placed' }) } },
  'alpha audit --json': { code: 1, out: { vulnerabilities: { zod: audited('low'), axios: audited('critical', { via: ['x', { title: 'T'.repeat(300), url: 'https://evil.invalid/advisories/1' }, { title: 'T2', url: 'https://github.com/advisories/GHSA-2?x=1#y' }], fixAvailable: { name: 'axios', version: '2.0.0', isSemVerMajor: true } }), plain: {}, odd: audited('strange') } } },
  'beta outdated --json': { code: 1, out: { '@s/safe': outdated('1.0.0', '1.1.0', '1.1.0', { type: 'dependencies' }), zod: outdated('3.1.0', '3.9.0', '4.0.0') } },
  'broken outdated --json': { code: 2, err: 'npm error at <cwd>/x token Authorization: Bearer-abc password = hunter https://registry.invalid/private\n' },
  'broken audit --json': { out: '{ not json' },
  'quiet outdated --json': { out: '' },
  'outdated --json --global --depth=0': { code: 1, out: { '@g/cli': outdated('1.0.0', '2.0.0', '2.0.0'), unlisted: outdated('0.1.0', '0.1.5', '0.1.5') } },
  'ls --global --depth=0 --json': { out: { dependencies: { '@g/cli': { version: '1.0.0' }, unlisted: { version: '0.1.0' }, viewed: { version: '1.0.0' } } } },
  'root --global': { out: '/nowhere/lib/node_modules\n' },
  'view viewed version --json': { out: '"1.0.0"' },
  'view silent version --json': { code: 1, err: 'E404' },
  'view zod@4.0.0 repository homepage --json': { out: { repository: { type: 'git', url: 'git+https://github.com/parity.invalid/..%2f.git' }, homepage: 'https://zod.invalid' } },
  'view @s/safe@1.1.0 repository homepage --json': { out: { repository: 'https://gitlab.invalid/a/b' } },
  'view native@1.0.1 repository homepage --json': { code: 1, err: 'E500 at https://registry.invalid/x' },
};
const cli = (id, more) => ({ id, command: `\${ARS_ROOT}/bin/${id}`, ...more });
const CLIS = [cli('listed', { npm_package: '@g/cli' }), cli('viewed', { npm_package: 'viewed' }), cli('silent', { npm_package: 'silent' }), cli('workspace', { workspace_package: '${ARS_ROOT}/ws/package.json' }), cli('absent', { npm_package: '@g/cli' }), cli('spare', { npm_package: 'spare', required: false }), cli('mute', { workspace_package: '${ARS_ROOT}/none/package.json', version_args: ['-V', 'x'] })];
const service = (code, folder, more = '') => `  - code: ${code}\n    name: ${code}\n    runtime: node\n    repo: LUDIARS/${code}\n    cwd: \${ARS_ROOT}/${folder}\n    command: node x.js\n    autostart: false\n${more}`;
const yaml = (name, value) => `${name}: ${JSON.stringify(value)}\n`;

await run('watch', async (sites) => {
  for (const site of sites) {
    // Concordia, which can be told what to answer.
    site.port = await freePort();
    site.posts = [];
    site.answer = [200, { delivered: 2, failed: [] }];
    site.concordia = createServer((request, response) => {
      let body = '';
      request.on('data', (chunk) => { body += chunk; }).on('end', () => {
        site.posts.push(`${request.method} ${request.url} ${request.headers['content-type']} ${request.headers['x-excubitor-token']} ${body}`);
        response.writeHead(site.answer[0], { 'content-type': 'application/json' }).end(typeof site.answer[1] === 'string' ? site.answer[1] : JSON.stringify(site.answer[1]));
      });
    });
    await new Promise((ready) => site.concordia.listen(0, '127.0.0.1', ready));
    site.concordia.unref();
    const ergo = { ergo_pkg: '${ARS_ROOT}/bin/ergo_pkg', summary_hour: 23 };
    const program = (line) => `#!/bin/sh\n${line}\n`;
    await site.build({
      services: service('one', 'alpha', '    port: 7001\n    ergo_watch: true\n    project_code: Al\n') + service('one-more', 'alpha/web', '    ergo_watch: true\n') + service('pv', 'beta', '    ergo_watch: { private: true }\n') + service('same', 'beta')
        + service('loose', 'broken', '    ergo_watch: true\n') + service('quiet', 'quiet') + service('revisor', 'nothing', '    port: 7002\n') + service('concordia', 'nothing', '    port: 7003\n'),
      config: yaml('ergo_watch', ergo) + yaml('package_audit', { global_cli: CLIS }),
      env: { EXCUBITOR_CONCORDIA_URL: `http://127.0.0.1:${site.concordia.address().port}`, EXCUBITOR_CONCORDIA_DISPATCH_TOKEN: 'parity', TZ: 'Etc/GMT-9', EXCUBITOR_NPM_CLI: join(site.base, 'npm-cli.js') },
      words: [[site.concordia.address().port, '<concordia>']],
      files: {
        'alpha/package.json': '{}', 'alpha/package-lock.json': '{}', 'alpha/web/x': '', 'alpha/node_modules/native/package.json': '{"scripts":{"install":"node-gyp rebuild"},"gypfile":true}', 'alpha/node_modules/deep/placed/package.json': '{"binary":{"napi":1},"devDependencies":{"nan":"1"}}',
        'alpha/node_modules/zod/package.json': 'not json', 'beta/package.json': '{}', 'broken/package.json': '{}', 'broken/package-lock.json': '{}', 'quiet/package.json': '{}', 'quiet/package-lock.json': '{}', 'nothing/x': '',
        'alpha/.ergo/watch-report.json': JSON.stringify({ schema: 1, host: 'Ln', generated_at: 'x', pending }), 'beta/.ergo/watch-report.json': JSON.stringify({ schema: 1, host: 'Pv', generated_at: 'x' }),
        'ws/package.json': '{"version":"3.0.0","dependencies":{"node-addon-api":"1"}}', 'npm-cli.js': NPM, 'npm.json': JSON.stringify(NPM_ANSWERS),
        'bin/ergo_pkg': ERGO_PKG, 'bin/listed': program('echo "listed v1.0.0 (x)"'), 'bin/viewed': program('echo 1.0.0 >&2'), 'bin/silent': program('echo silent 1.2.3-beta.1+build'), 'bin/workspace': program('echo v2.0.0-rc.1'), 'bin/mute': program('echo "$1 $2 9.9.9"'), 'bin/absent': program('exit 1'),
        'Excubitor/summary.yaml': yaml('ergo_watch', { ...ergo, summary_hour: 0 }), 'Excubitor/discord.yaml': yaml('ergo_watch', { ...ergo, delivery: 'discord' }), 'Excubitor/bad.yaml': yaml('ergo_watch', { ergo_pkg: 'a & b' }) + yaml('package_audit', { global_cli: [{ id: 'x', command: 'x' }] }),
        'Excubitor/plain.yaml': yaml('ergo_watch', {}), 'Excubitor/listed-only.yaml': yaml('package_audit', { include_unlisted_npm_globals: false, global_cli: CLIS.slice(0, 1), release_notes: { max_packages: 1 } }), 'Excubitor/not-yaml.yaml': '- a\n', 'Excubitor/services.yaml': 'services: []\n',
      },
    });
    for (const name of ['ergo_pkg', 'listed', 'viewed', 'silent', 'workspace', 'mute', 'absent']) chmodSync(join(site.base, 'bin', name), 0o755);
    for (const name of ['alpha', 'beta']) execFile('git', ['init', '-q'], { cwd: join(site.base, name) });
  }
  await new Promise((later) => { setTimeout(later, 500); });

  const state = (site) => join(site.root, 'data', 'ergo-watch', 'excubitor-delivery.json');
  const read = (path) => (existsSync(path) ? readFileSync(path, 'utf8') : '(none)');
  /** What the command said, what Concordia got, how ergo_pkg was asked and the state that is left. */
  const watch = (args, prepare = () => {}) => async (site) => {
    site.posts = [];
    rmSync(join(site.base, 'asked.log'), { force: true });
    prepare(site);
    const said = await command(site, ['ergo-watch', ...args]);
    return [said, site.posts.map((post) => post.replace(/"runId":"ergo-watch-[^"#]+/g, '"runId":"<run>')).join('\n'), read(join(site.base, 'asked.log')), read(state(site))].join('\n====\n');
  };
  const events = (name) => (site) => writeFileSync(join(site.base, 'events.json'), JSON.stringify(EVENTS[name]));
  const answers = (status, body) => (site) => { site.answer = [status, body]; };
  const both = (...steps) => (site) => steps.forEach((step) => step(site));

  await same('without events.json', watch(['--json']));
  for (const name of Object.keys(EVENTS)) {
    await same(`events: ${name}`, watch([], events(name)));
    await same(`events: ${name}, as JSON with a summary`, watch(['--json', '--config', 'summary.yaml'], events(name)));
  }
  await same('delivery', watch(['--deliver', '--json'], events('sample')));
  await same('nothing to deliver', watch(['--deliver'], events('none')));
  await same('delivery with --discord, many batches', watch(['--discord', '--json'], events('noise')));
  await same('Concordia fails', watch(['--deliver', '--json'], both(events('sample'), answers(503, { error: 'not configured' }))));
  await same('Concordia fails without words', watch(['--deliver', '--json'], answers(500, 'oh')));
  await same('Concordia posts a part', watch(['--deliver', '--json'], answers(200, { delivered: 1, failed: [{}, {}] })));
  await same('Concordia is back', watch(['--deliver', '--json', '--config', 'summary.yaml'], answers(200, { delivered: 2, failed: [], duplicate: true })));
  await same('no second summary', watch(['--deliver', '--json', '--config', 'summary.yaml'], events('none')));
  await same('Concordia refuses', watch(['--deliver', '--json'], both(events('sample'), answers(400, {}))));
  await same('a broken state starts over', watch(['--deliver', '--json'], both(answers(200, {}), (site) => writeFileSync(state(site), '{"schema":1,"outbox":5}'))));
  await same('what a webhook left goes to Concordia', watch(['--deliver', '--json'], both(events('none'), (site) => writeFileSync(state(site), JSON.stringify({ schema: 1, last_summary_date: null, outbox: [{ channel: 'private', content: 'left' }], concordia_outbox: [{ run_id: 'old', messages: [{ text: 'older', private: false }] }] })))));
  await same('another state folder', async (site) => { const said = await command(site, ['ergo-watch', '--deliver', '--state', '../elsewhere']); return said + read(join(site.base, 'elsewhere', 'excubitor-delivery.json')); });
  await same('ergo_pkg fails', watch(['--deliver', '--json'], (site) => writeFileSync(join(site.base, 'ergo-fails'), `${'z'.repeat(3000)} at ${site.base === '' ? '' : '/home/me/x'} token=abc`)));
  await same('Discord without a webhook', watch(['--deliver', '--config', 'discord.yaml']));
  await same('Discord, only looking', watch(['--config', 'discord.yaml']));
  for (const args of [['--config', 'bad.yaml'], ['--config', 'none.yaml'], ['--config', 'not-yaml.yaml'], ['--config', 'services.yaml'], ['--config'], ['--state'], ['--what'], ['--config', 'plain.yaml']]) {
    await same(`ergo-watch ${args.join(' ')}`, async (site) => (await command(site, ['ergo-watch', ...args])).replace(/failed: (?!unknown argument|--|<why>).*/s, 'failed: <why>'));
  }

  const audit = (...args) => (site) => command(site, ['package-audit', ...args]);
  /** Node's issues stand in the order its workers finish. */
  const steady = (look) => async (site) => { const text = await look(site); const at = text.indexOf('{'); const end = text.lastIndexOf('}\n--'); if (at < 0 || end < 0) return text; const report = JSON.parse(text.slice(at, end + 1)); report.issues = report.issues.map((issue) => JSON.stringify(issue)).sort(); return text.slice(0, at) + JSON.stringify(report, null, 1) + text.slice(end + 1); };
  await same('the audit as JSON', steady(audit('--json')));
  await same('the audit as text', audit('--concurrency', '1', '--no-release-notes'));
  await same('only the projects', steady(audit('--json', '--local-only', '--no-release-notes')));
  await same('only the global ones', audit('--json', '--global-only'));
  await same('the listed CLIs and one release note', steady(audit('--json', '--config', 'listed-only.yaml')));
  await same('failing on updates', audit('--global-only', '--config', 'listed-only.yaml', '--fail-on-updates', '--no-release-notes'));
  await same('the config of the environment', (site) => command(site, ['package-audit', '--global-only', '--no-release-notes'], { EXCUBITOR_PACKAGE_AUDIT_CONFIG: ' listed-only.yaml ' }));
  await same('without npm-cli.js where it is said to be', (site) => command(site, ['package-audit', '--global-only', '--no-release-notes', '--config', 'plain.yaml'], { EXCUBITOR_NPM_CLI: '/nowhere/npm-cli.js', npm_execpath: join(site.base, 'npm-cli.js') }));
  await same('Discord without a webhook', audit('--discord', '--global-only', '--config', 'plain.yaml', '--no-release-notes'));
  for (const args of [['--local-only', '--global-only'], ['--timeout-ms', '0'], ['--timeout-ms', '1.5'], ['--concurrency', 'x'], ['--concurrency'], ['--what'], ['--config', 'bad.yaml', '--global-only']]) await same(`package-audit ${args.join(' ')}`, audit(...args));
  for (const site of sites) site.concordia.close();
});
