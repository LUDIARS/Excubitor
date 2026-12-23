// The distributions and the administrator's commands (stage 6g): excubitor-backend + ex-native against Node, with two made-up repositories.
//   npm run build; node native/tests/parity/release-parity.mjs [--keep] [--only word]
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { cli, exNative } from './support/postgres.mjs';
import { JSON_TYPE, call, compare, freePort, repo, run } from './support/two-sites.mjs';

const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'init.defaultBranch=main', '-c', 'commit.gpgsign=false', ...args], { cwd, stdio: 'pipe' });
const NODE = { 'agent-token': 'secrets/agent-token-cli.js', 'mesh-legacy-monitor': 'federation/security/legacy-monitor-cli.js', release: 'release/cli.js' };
const command = (site, args, env = {}) => {
  const [file, rest] = site.name === 'native' ? [exNative, args] : [process.execPath, [join(repo, 'dist', NODE[args[0]]), ...args.slice(1)]];
  try { return `0\n${execFileSync(file, rest, { cwd: site.root, env: { ...site.env, ...env }, encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] })}`; } catch (error) { return `${error.status}\n${error.stdout}${error.stderr}`; }
};
void cli;
const words = (text) => text.replace(/usage: (npm run )?/g, 'usage: ').replace(/(release|agent-token|legacy-monitor) -- /g, '$1 ').replace('mesh:legacy', 'mesh-legacy').replace(/"commit": ?"[0-9a-f]+"/g, '"commit":"<commit>"').replace(/20\d\d-\d\d-\d\dT[\d:.]+Z/g, '<time>');
const same = (name, look) => compare(name, async (site) => { const value = await look(site); return words(typeof value === 'string' ? value : value.toJSON()); });
const get = (path) => (site) => call(site.port, { path: `/api/v1/releases${path}` });
const build = (name, body = {}) => (site) => call(site.port, { method: 'POST', path: `/api/v1/releases/${name}/build`, headers: JSON_TYPE, body: typeof body === 'string' ? body : JSON.stringify(body) });
const tree = (dir) => (existsSync(dir) ? readdirSync(dir, { recursive: true, withFileTypes: true }).map((entry) => { const path = join(entry.parentPath, entry.name); return entry.isFile() ? `${path.slice(dir.length)} ${(statSync(path).mode & 0o777).toString(8)}\n${readFileSync(path, 'utf8')}` : `${path.slice(dir.length)}/`; }).sort().join('\n') : 'nothing');

await run('release', async (sites) => {
  for (const site of sites) {
    site.port = await freePort();
    const good = `name: good
display_name: Good One
description: a test
primary: app
readme_notes: [first note, 'second: note']
components:
  - code: app
    role: primary
    path: ../app
    build: [node make.js, node -v]
    include: [dist, package.json, gone.txt, sub/one.txt]
  - code: tool
    role: cli
    path: ../tool
    include: [bin]
    prod_install: false
    bin_name: tool
    bin_entry: bin/tool.mjs
  - code: from-catalog
    role: lib
    include: [package.json]
    prod_install: false
`;
    await site.build({
      services: '  - code: from-catalog\n    name: x\n    runtime: node\n    repo: LUDIARS/x\n    cwd: ${ARS_ROOT}/tool\n    command: node x.js\n    port: 1\n    autostart: false\n',
      files: {
        'app/package.json': '{"name":"app","version":"1.2.3"}', 'app/dist/index.js': 'console.log("app")\n', 'app/sub/one.txt': 'one', 'app/package-lock.json': '{"name":"app","version":"1.2.3","lockfileVersion":3,"requires":true,"packages":{"":{"name":"app","version":"1.2.3"}}}',
        'app/make.js': "require('fs').writeFileSync('dist/built.txt', process.cwd().split(/[\\\\/]/).pop())", 'app/fail.js': 'console.error("does not work"); process.exit(7)',
        'tool/package.json': '{"name":"tool","version":"0.1.0"}', 'tool/bin/tool.mjs': 'console.log("tool")\n',
        'Excubitor/releases/good.yaml': good,
        'Excubitor/releases/other.yml': good.replace('name: good', 'name: other').replace('runtime', 'runtime').concat('runtime:\n  bundle: true\n  node_path: ../tool/bin/tool.mjs\n'),
        'Excubitor/releases/fails.yaml': good.replace('name: good', 'name: fails').replace('node -v]', 'node fail.js, node never]'),
        'Excubitor/releases/lost.yaml': good.replace('name: good', 'name: lost').replace('path: ../tool', 'path: ../nowhere').replace('code: from-catalog', 'code: unknown'),
        'Excubitor/releases/unfit.yaml': good.replace('name: good', 'name: "../up"'),
        'Excubitor/releases/notes.txt': 'not a manifest',
      },
    });
    for (const name of ['app', 'tool']) { const dir = join(site.base, name); git(dir, 'init', '-q'); git(dir, 'add', '-A'); git(dir, 'commit', '-q', '-m', 'first'); }
    writeFileSync(join(site.base, 'tool', 'loose.txt'), 'x');
  }
  await Promise.all(sites.map((site) => site.start()));
  const out = (site, name) => join(site.root, 'dist-out', name);
  // dist is a link to this checkout in both: the distributions go elsewhere.
  for (const site of sites) for (const file of readdirSync(join(site.root, 'releases'))) if (/ya?ml$/.test(file)) { const path = join(site.root, 'releases', file); writeFileSync(path, `${readFileSync(path, 'utf8')}output_dir: dist-out\n`); }

  await same('the list', get(''));
  for (const name of ['good', 'other', 'lost', 'unfit', 'none', 'notes']) await same(`detail of ${name}`, get(`/${name}`));
  for (const [name, body] of Object.entries({ 'bad version': { version: '../x' }, 'empty version': { version: '' }, 'version type': { version: 1 }, 'flag type': { skipBuild: 'yes' }, 'not json': '{' })) await same(`build with ${name}`, build(name === 'not json' ? 'lost' : 'good', body));
  for (const name of ['none', 'lost', 'unfit', 'fails']) await same(`build of ${name}`, build(name));
  await same('a build', build('good'));
  await same('what it made', (site) => tree(out(site, 'good-1.2.3')));
  await same('what is in the zip', (site) => execFileSync('unzip', ['-Z1', out(site, 'good-1.2.3.zip')], { encoding: 'utf8' }).split('\n').sort().join('\n'));
  await same('a build with a runtime, a version and no steps', build('other', { version: '9.9-beta', skipBuild: true, skipInstall: true, skipArchive: true }));
  await same('what that made', (site) => tree(out(site, 'other-9.9-beta')));
  await same('the made one starts', (site) => execFileSync('sh', [join(out(site, 'good-1.2.3'), 'start.sh')], { encoding: 'utf8' }));
  for (const args of [[], ['none'], ['good', '--dry-run'], ['lost', '--dry-run'], ['releases/other.yml', '--dry-run'], ['good', '--skip-build', '--skip-install', '--skip-archive', '--version', '2.0'], ['fails', '--skip-archive']]) {
    await same(`release ${args.join(' ')}`, (site) => command(site, ['release', ...args]).split('\n').filter((line) => !/^\{"level"/.test(line)).join('\n'));
  }

  await same('agent-token', (site) => command(site, ['agent-token']));
  await same('agent-token service without a code', (site) => command(site, ['agent-token', 'service', '../x']));
  const master = { EXCUBITOR_AGENT_SECRET: 'parity' };
  await same('agent-token service', (site) => { const one = command(site, ['agent-token', 'service', 'demo'], master); const again = command(site, ['agent-token', 'service', 'demo'], master); return `${one === again} ${one.replace(/\.[A-Za-z0-9_-]{43}/, '.<mac>')}`; });
  await same('the mesh token stays and turns over', (site) => {
    const token = () => command(site, ['agent-token', 'mesh']).split('\n').find((line) => /^[0-9a-f]{64}$/.test(line));
    const first = token();
    const again = token();
    const turned = command(site, ['agent-token', 'rotate-mesh']).split('\n').find((line) => /^[0-9a-f]{64}$/.test(line));
    const path = join(site.env.XDG_CONFIG_HOME, 'Excubitor', 'mesh.token');
    return [first === again, first !== turned, token() === turned, existsSync(path) && (statSync(path).mode & 0o777).toString(8)].join(' ');
  });
  await same('a token of the environment is not turned over', (site) => command(site, ['agent-token', 'rotate-mesh'], { EXCUBITOR_MESH_TOKEN: 'x' }).replace(/\n[^]*/, ''));
  for (const args of [['status'], ['disable'], ['status'], ['enable'], ['enable', '--reason', ' '], ['enable', '--reason', 'until the 5th'], ['status'], ['disable'], ['other'], []]) await same(`mesh-legacy-monitor ${args.join(' ')}`, (site) => command(site, ['mesh-legacy-monitor', ...args]));
});
void [mkdirSync, rmSync, resolve];
