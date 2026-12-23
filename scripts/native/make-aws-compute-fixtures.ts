// native/tests/fixtures/aws-compute.json: a session with the Node AWS computing jobs (src/aws-compute/), step by step: what the API was
// asked and answered, and every request to AWS with what a made-up AWS answered. native/tests/aws_compute_test.cpp plays the
// same session and must ask AWS the same, byte for byte. No real AWS and no real key.
//   npx tsx scripts/native/make-aws-compute-fixtures.ts
import crypto from 'node:crypto';
import { syncBuiltinESMExports } from 'node:module';
import { writeFileSync } from 'node:fs';
import Database from 'better-sqlite3';

let uuids = 0;
crypto.randomUUID = () => `00000000-0000-4000-8000-${String(++uuids).padStart(12, '0')}`;
syncBuiltinESMExports();
const { AwsProtocol } = await import('../../src/aws-compute/aws-protocol.js');
const { parseAwsXml } = await import('../../src/aws-compute/aws-xml.js');
const { AwsCredentialSource } = await import('../../src/aws-compute/credentials.js');
const { Ec2Provider } = await import('../../src/aws-compute/ec2.js');
const { FargateProvider } = await import('../../src/aws-compute/fargate.js');
const { JobJournal } = await import('../../src/aws-compute/job-journal.js');
const { OrphanSweep } = await import('../../src/aws-compute/orphan-sweep.js');
const { ComputeRegistry } = await import('../../src/aws-compute/registry.js');
const { buildAwsComputeRouter } = await import('../../src/aws-compute/router.js');
const { AWS_COMPUTE_MIGRATIONS } = await import('../../src/aws-compute/schema.js');
const { ComputeWorker } = await import('../../src/aws-compute/worker.js');
const { ec2Target, fargateTarget, NOW } = await import('../../src/aws-compute/test-fixtures.js');

// ----- a made-up AWS --------------------------------------------------------------------------------
interface Machine { id: string; state: string; token: string; tags: Record<string, string>; launched: number }
interface Task { arn: string; status: string; token: string; tags: Array<{ key: string; value: string }>; started: number; stopped?: number; code?: number }
const aws = { machines: [] as Machine[], tasks: [] as Task[], failures: [] as Array<[string, number | 'lost', string]>, definition: {} as Record<string, unknown> };
const CLUSTER = 'arn:aws:ecs:us-east-1:123456789012:cluster/compute';
const xml = (action: string, inside: string) => `<?xml version="1.0" encoding="UTF-8"?>\n<${action}Response xmlns="http://ec2.amazonaws.com/doc/2016-11-15/">${inside}</${action}Response>`;
const escape = (text: string) => text.replaceAll('&', '&amp;').replaceAll('<', '&lt;');
const machineXml = (one: Machine) => `<item><instanceId>${one.id}</instanceId><instanceState><code>16</code><name>${one.state}</name></instanceState>`
  + `<launchTime>${new Date(one.launched).toISOString()}</launchTime><tagSet>${Object.entries(one.tags).map(([key, value]) => `<item><key>${escape(key)}</key><value>${escape(value)}</value></item>`).join('')}</tagSet></item>`;
const machinesXml = (all: Machine[], more = '') => xml('DescribeInstances', `<reservationSet>${all.map((one) => `<item><reservationId>r</reservationId><instancesSet>${machineXml(one)}</instancesSet></item>`).join('')}</reservationSet>${more}`);
const taskJson = (task: Task) => ({ taskArn: task.arn, clusterArn: CLUSTER, launchType: 'FARGATE', lastStatus: task.status, startedBy: task.token, tags: task.tags, createdAt: NOW / 1000 + 0.1234,
  startedAt: task.started / 1000, ...(task.stopped ? { stoppedAt: task.stopped / 1000 } : {}), containers: [{ name: 'runner', ...(task.code === undefined ? {} : { exitCode: task.code }), extra: 1 }] });

function answer(url: string, target: string, body: string): [number, string] {
  const form = new URLSearchParams(body);
  const action = target ? target.split('.').at(-1)! : form.get('Action')!;
  const planned = aws.failures.findIndex(([name]) => name === action);
  if (planned >= 0) {
    const [[, status, text]] = aws.failures.splice(planned, 1) as [[string, number | 'lost', string]];
    if (status === 'lost') throw new Error('transport lost the answer');
    return [status, text];
  }
  switch (action) {
    case 'AssumeRole':
      return [200, `<AssumeRoleResponse xmlns="https://sts.amazonaws.com/doc/2011-06-15/"><AssumeRoleResult><Credentials><AccessKeyId>${['AS', 'IA', 'EXAMPLE000000000'].join('')}</AccessKeyId>`
        + `<SecretAccessKey>exampleSessionSecret00000000000000000000</SecretAccessKey><SessionToken>example-session-token</SessionToken><Expiration>${new Date(now + 900_000).toISOString()}</Expiration></Credentials></AssumeRoleResult></AssumeRoleResponse>`];
    case 'RunInstances': {
      const tags = Object.fromEntries([1, 2, 3, 4, 5].map((n) => [form.get(`TagSpecification.1.Tag.${n}.Key`)!, form.get(`TagSpecification.1.Tag.${n}.Value`)!]));
      const one = { id: `i-0000000000000000${aws.machines.length + 1}`, state: 'running', token: form.get('ClientToken')!, tags, launched: now };
      aws.machines.push(one);
      return [200, xml(action, `<instancesSet>${machineXml(one)}</instancesSet>`)];
    }
    case 'DescribeInstances': {
      const id = form.get('InstanceId.1');
      if (id) {
        const found = aws.machines.filter((one) => one.id === id);
        return found.length ? [200, machinesXml(found)] : [400, '<Response><Errors><Error><Code>InvalidInstanceID.NotFound</Code><Message>x</Message></Error></Errors></Response>'];
      }
      if (form.get('Filter.1.Name') === 'client-token') return [200, machinesXml(aws.machines.filter((one) => one.token === form.get('Filter.1.Value.1')))];
      const all = aws.machines.filter((one) => one.state !== 'terminated');
      // Two pages.
      return form.get('NextToken') ? [200, machinesXml(all.slice(1))] : [200, machinesXml(all.slice(0, 1), all.length > 1 ? '<nextToken>page 2</nextToken>' : '<nextToken/>')];
    }
    case 'TerminateInstances':
      for (const one of aws.machines) if (one.id === form.get('InstanceId.1')) one.state = 'shutting-down';
      return [200, xml(action, '<instancesSet/>')];
    default:
  }
  const asked = JSON.parse(body);
  switch (action) {
    case 'DescribeTaskDefinition':
      return [200, JSON.stringify({ taskDefinition: { taskDefinitionArn: asked.taskDefinition, requiresCompatibilities: ['EC2', 'FARGATE'], networkMode: 'awsvpc', containerDefinitions: [{ name: 'side', stopTimeout: 2 }, { name: 'runner', stopTimeout: 120 }], ...aws.definition } })];
    case 'RunTask': {
      const task = { arn: `arn:aws:ecs:us-east-1:123456789012:task/compute/${String(aws.tasks.length + 1).padStart(32, '0')}`, status: 'PROVISIONING', token: asked.clientToken, tags: asked.tags, started: now };
      aws.tasks.push(task);
      return [200, JSON.stringify({ tasks: [{ taskArn: task.arn, clusterArn: asked.cluster }], failures: [] })];
    }
    case 'DescribeTasks':
      return [200, JSON.stringify({ tasks: aws.tasks.filter((task) => asked.tasks.includes(task.arn)).map(taskJson), failures: asked.tasks.filter((arn: string) => !aws.tasks.some((task) => task.arn === arn)).map((arn: string) => ({ arn, reason: 'MISSING' })) })];
    case 'ListTasks': {
      const wanted = aws.tasks.filter((task) => (asked.startedBy ? task.token === asked.startedBy && task.status !== 'STOPPED' : (task.status === 'STOPPED') === (asked.desiredStatus === 'STOPPED')));
      const old = asked.startedBy ? [] : ['arn:aws:ecs:us-east-1:123456789012:task/0123456789abcdef0123456789abcdef'];
      if (asked.desiredStatus === 'RUNNING' && !asked.nextToken) return [200, JSON.stringify({ taskArns: old, nextToken: 'more' })];
      return [200, JSON.stringify({ taskArns: wanted.map((task) => task.arn), nextToken: null })];
    }
    case 'StopTask':
      for (const task of aws.tasks) if (task.arn === asked.task) task.status = 'DEPROVISIONING';
      return [200, '{"task":{}}'];
    default: return [400, '{"__type":"com.amazon#UnknownOperationException"}'];
  }
}

// ----- the session ----------------------------------------------------------------------------------
let now = NOW;
let exchanges: unknown[] = [];
const transport = async (url: string, init: RequestInit): Promise<Response> => {
  const headers = Object.fromEntries([...new Headers(init.headers)].filter(([name]) => name !== 'host'));
  const entry: Record<string, unknown> = { url, headers, body: String(init.body) };
  exchanges.push(entry);
  try {
    const [status, text] = answer(url, String(headers['x-amz-target'] ?? ''), String(init.body));
    Object.assign(entry, { status, answer: text });
    return new Response(text, { status });
  } catch (error) {
    entry.status = 0;
    throw error;
  }
};
const db = new Database(':memory:');
for (const statement of AWS_COMPUTE_MIGRATIONS) db.exec(statement);
let values: Record<string, string> = {};
let allowLaunch = true;
const registry = new ComputeRegistry(db);
const journal = new JobJournal(db, registry);
const credentials = new AwsCredentialSource({ valuesOf: async () => values }, transport, () => now);
const provider = async (target: typeof ec2Target) => {
  const protocol = await credentials.protocol(target.region);
  return target.kind === 'ec2' ? new Ec2Provider(protocol, target) : new FargateProvider(protocol, target);
};
const worker = new ComputeWorker(journal, provider, () => registry.owner(), () => now);
const sweep = new OrphanSweep(registry, journal, provider, () => now);
const app = buildAwsComputeRouter({ registry, journal, credentials, sweep, allowLaunch: () => allowLaunch, isLoopback: () => true, now: () => now });

const steps: unknown[] = [];
const before = new Map<string, string>();
async function api(method: string, path: string, body?: unknown): Promise<any> {
  exchanges = [];
  const text = body === undefined ? undefined : typeof body === 'string' ? body : JSON.stringify(body);
  const response = await app.request(path, { method, ...(text === undefined ? {} : { body: text, headers: { 'content-type': 'application/json' } }) });
  const answered = await response.text();
  steps.push({ api: { method, path, body: text ?? null, status: response.status, answer: answered }, aws: exchanges });
  return answered ? JSON.parse(answered) : null;
}
async function turn(times = 1): Promise<void> {
  for (let i = 0; i < times; i++) {
    exchanges = [];
    await worker.step(() => allowLaunch);
    await sweep.step();
    // Only the rows this turn changed.
    const rows = (db.prepare('SELECT id, submission, release, resource_id, observation, issue, inputs, next_check_at FROM aws_compute_jobs ORDER BY created_at, id').all() as Array<{ id: string }>).filter((one) => {
      const text = JSON.stringify(one);
      const same = before.get(one.id) === text;
      before.set(one.id, text);
      return !same;
    });
    steps.push({ turn: rows, aws: exchanges });
  }
}
function set(change: { advance?: number; values?: Record<string, string>; allow_launch?: boolean }): void {
  if (change.advance) now += change.advance;
  if (change.values) values = change.values;
  if (change.allow_launch !== undefined) allowLaunch = change.allow_launch;
  steps.push({ set: change });
}
const KEY = { EX_AWS_COMPUTE_ACCESS_KEY_ID: ['AK', 'IA', 'EXAMPLE000000000'].join(''), EX_AWS_COMPUTE_SECRET_ACCESS_KEY: 'exampleOnlySecretKey0000000000000000000' };
const iso = (ahead: number) => new Date(now + ahead).toISOString();
const job = (id: string, more: Record<string, unknown> = {}) => ({ target_id: 'linux', job_id: id, runner: 'calculate', inputs: { REVISION: "it's & <あ>" }, deadline: iso(600_000), ...more });
const linux = { ...ec2Target, runners: [{ id: 'calculate', executable: '/opt/excubitor/job', args: ['--名前', "a'b"], inputKeys: ['REVISION', 'A_B', 'A1', 'AB', 'A'] }] };

await api('GET', '/targets');
for (const bad of ['no json', '[]', '"x"', '{}', { kind: 'gce' }, { ...ec2Target, id: 'no spaces allowed', name: ' ' }, { ...ec2Target, unknown: 1, other: 2 }, { ...ec2Target, region: 'moon-1', maxRuntimeSeconds: 59.5, subnet: 'x' },
  { ...ec2Target, image: { kind: 'disk' } }, { ...ec2Target, image: { kind: 'ami', id: 'x', more: 1 } }, { ...ec2Target, image: 1, instanceType: 'X'.repeat(50) }, { ...ec2Target, runners: [] }, { ...ec2Target, runners: [linux.runners[0], linux.runners[0]] },
  { ...ec2Target, runners: [{ id: 'a', executable: 'relative', inputKeys: ['lower', 'A'], args: ['a\nb'] }] }, { ...ec2Target, runners: [{ id: 'a', executable: '/x', inputKeys: ['A', 'A'] }] }, { ...fargateTarget, region: 'eu-west-1' },
  { ...fargateTarget, taskDefinition: 'arn:aws:ecs:us-east-1:999999999999:task-definition/compute:3' }, { ...fargateTarget, subnets: [], securityGroups: ['sg-01234567', 'sg-01234567'], assignPublicIp: 'no' }]) await api('PUT', '/targets/linux', bad);
await api('PUT', '/targets/other', linux);
await api('PUT', '/targets/linux', { ...linux, name: '  Linux  ' });
await api('PUT', '/targets/containers', fargateTarget);
await api('PUT', '/targets/template', { ...ec2Target, id: 'template', region: 'eu-west-1', instanceProfile: 'arn:aws:iam::123456789012:instance-profile/a/b', image: { kind: 'template', id: 'lt-0123456789abcdef0', version: '3' }, runners: [{ id: 'r', executable: '/x', inputKeys: [] }] });
await api('GET', '/targets');
await api('DELETE', '/targets/none');
await api('POST', '/jobs', job('early'));
set({ values: { ...KEY, EX_AWS_COMPUTE_ACCESS_KEY_ID: 'short' } });
await api('GET', '/targets');
set({ values: KEY });
for (const bad of ['', {}, job('x', { runner: 'none' }), job('x', { target_id: 'none' }), job('x', { inputs: { OTHER: '1' } }), job('x', { inputs: { REVISION: 1 } }), job('x', { deadline: iso(0) }), job('x', { deadline: '2026-01-01' }), job('x', { deadline: '2026-01-01T00:00:00' }), job('x', { more: 1 }), job('x y'),
  job('x', { inputs: Object.fromEntries(Array.from({ length: 17 }, (_, i) => [`K${i}`, ''])) }), job('x', { inputs: { REVISION: 'x'.repeat(513) } })]) await api('POST', '/jobs', bad);
// Started, seen, ended at its deadline.
const first = await api('POST', '/jobs', job('first', { inputs: { REVISION: "it's & <あ>", AB: '1', A_B: '2', A1: '3', A: '4' } }));
await api('POST', '/jobs', job('first', { inputs: { A: '4', A1: '3', A_B: '2', AB: '1', REVISION: "it's & <あ>" } }));
await api('POST', '/jobs', job('first', { inputs: {} }));
await api('POST', '/jobs', job('second'));
await api('DELETE', '/targets/linux');
await api('PUT', '/targets/linux', linux);
await turn(4);
await api('GET', `/jobs/${first.operation_id}`);
set({ advance: 15_000 });
await turn(2);
set({ advance: 300_000 });
await turn(3);
await api('GET', `/jobs/${first.operation_id}`);
aws.machines[0]!.state = 'terminated';
set({ advance: 15_000 });
await turn(3);
await api('GET', '/jobs');
await api('GET', '/jobs?active=true');
for (const query of ['limit=0', 'limit=1.5', 'limit=x', 'offset=-1', 'active=yes', 'limit=1&offset=0', 'limit=']) await api('GET', `/jobs?${query}`);
// The answer to the launch is lost: found again by its token, never started twice.
aws.failures.push(['RunInstances', 'lost', '']);
const lost = await api('POST', '/jobs', job('lost'));
await turn(2);
set({ advance: 15_000 });
await turn(3);
aws.machines.push({ id: 'i-000000000000000aa', state: 'running', token: `00000000-0000-4000-8000-${String(uuids).padStart(12, '0')}`, launched: now, tags: { 'ludiars:owner': 'other' } });
set({ advance: 15_000 });
await turn(3);
aws.machines[1]!.tags = { 'ludiars:owner': registry.owner(), 'ludiars:target-id': 'linux', 'ludiars:operation-id': lost.operation_id, 'ludiars:job-id': 'lost', 'ludiars:expires-at': new Date(journal.get(lost.operation_id)!.deadline).toISOString() };
set({ advance: 15_000 });
await turn(3);
aws.failures.push(['DescribeInstances', 500, '<html>'], ['TerminateInstances', 503, '<Response><Errors><Error><Code>Unavailable</Code></Error></Errors></Response>']);
set({ advance: 15_000 });
await turn(3);
await api('POST', `/jobs/${lost.operation_id}/cancel`);
await turn(3);
set({ advance: 15_000 });
await turn(3);
set({ advance: 15_000 });
await turn(3);
aws.machines[1]!.state = 'terminated';
set({ advance: 15_000 });
await turn(3);
await api('POST', `/jobs/${lost.operation_id}/cancel`);
await api('POST', '/jobs/none/cancel');
await api('GET', '/jobs/none');
// Refused by AWS, by its own check, before it was sent, and while starting is not allowed.
for (const [status, text] of [[403, '<Response><Errors><Error><Code>UnauthorizedOperation</Code></Error></Errors></Response>'], [500, '<Response><Errors><Error><Code>InternalError</Code></Error></Errors></Response>']] as Array<[number, string]>) {
  aws.failures.push(['RunInstances', status, text]);
  const refused = await api('POST', '/jobs', job(`refused-${status}`));
  await turn(3);
  await api('POST', `/jobs/${refused.operation_id}/cancel`);
}
set({ advance: 700_000 });
await turn(6);
const queued = await api('POST', '/jobs', job('queued', { target_id: 'template', runner: 'r', inputs: {} }));
set({ allow_launch: false });
await api('POST', '/jobs', job('not allowed'));
await turn(3);
await api('POST', `/jobs/${queued.operation_id}/cancel`);
await turn(3);
set({ allow_launch: true });
await api('POST', '/jobs', job('late', { target_id: 'template', runner: 'r', inputs: {}, deadline: iso(1_000) }));
set({ advance: 1_000 });
await turn(3);
await api('POST', '/jobs', job('by template', { target_id: 'template', job_id: 'by-template', runner: 'r', inputs: {} }));
await turn(3);
// Containers, with a role.
set({ values: { ...KEY, EX_AWS_COMPUTE_ROLE_ARN: 'arn:aws:iam::123456789012:role/ExCompute', EX_AWS_COMPUTE_EXTERNAL_ID: 'id/1' } });
aws.definition = { networkMode: 'bridge' };
await api('POST', '/jobs', job('bridge', { target_id: 'containers' }));
await turn(3);
aws.definition = { runtimePlatform: { operatingSystemFamily: 'WINDOWS_SERVER_2022_CORE' } };
await api('POST', '/jobs', job('windows', { target_id: 'containers' }));
await turn(3);
aws.definition = {};
aws.failures.push(['RunTask', 200, '{"tasks":[],"failures":[{"reason":"RESOURCE:ENI"}]}']);
await api('POST', '/jobs', job('no room', { target_id: 'containers', job_id: 'no-room' }));
await turn(3);
const boxed = await api('POST', '/jobs', job('boxed', { target_id: 'containers' }));
await turn(3);
aws.tasks[0]!.status = 'RUNNING';
set({ advance: 15_000 });
await turn(3);
await api('GET', `/jobs/${boxed.operation_id}`);
Object.assign(aws.tasks[0]!, { status: 'STOPPED', stopped: now + 3_456, code: 7 });
set({ advance: 15_000 });
await turn(3);
await api('GET', `/jobs/${boxed.operation_id}`);
// A task that ended before anybody saw it: the sweep finds it among what has stopped.
aws.failures.push(['RunTask', 'lost', '']);
const quick = await api('POST', '/jobs', job('quick', { target_id: 'containers' }));
await turn(3);
const row = db.prepare('SELECT launch_token FROM aws_compute_jobs WHERE id = ?').get(quick.operation_id) as { launch_token: string };
aws.tasks.push({ arn: `arn:aws:ecs:us-east-1:123456789012:task/compute/${'9'.repeat(32)}`, status: 'STOPPED', token: row.launch_token, started: now, stopped: now, code: 0,
  tags: Object.entries({ 'ludiars:owner': registry.owner(), 'ludiars:target-id': 'containers', 'ludiars:operation-id': quick.operation_id, 'ludiars:job-id': 'quick', 'ludiars:expires-at': new Date(journal.get(quick.operation_id)!.deadline).toISOString() }).map(([key, value]) => ({ key, value })) });
set({ advance: 300_000 });
await turn(9);
await api('GET', `/jobs/${quick.operation_id}`);
await api('GET', '/orphans');
// Left over on AWS: reported, and ended only where the target says so.
for (const [n, target] of [[1, 'sweeper'], [2, 'template'], [3, 'gone']] as Array<[number, string]>) {
  aws.machines.push({ id: `i-00000000000000b0${n}`, state: 'running', token: 'old', launched: NOW, tags: { 'ludiars:owner': registry.owner(), 'ludiars:target-id': target, 'ludiars:operation-id': `11111111-2222-4333-8444-55555555555${n}`, 'ludiars:job-id': `old-${n}`, 'ludiars:expires-at': new Date(NOW).toISOString() } });
}
aws.machines.push({ id: 'i-00000000000000b04', state: 'running', token: 'old', launched: NOW, tags: { 'ludiars:owner': registry.owner(), 'ludiars:target-id': 'linux', 'ludiars:operation-id': 'x', 'ludiars:job-id': 'old-4', 'ludiars:expires-at': new Date(NOW).toISOString() } });
await api('PUT', '/targets/linux', linux);
await api('PUT', '/targets/sweeper', { ...linux, id: 'sweeper', orphanPolicy: 'terminate' });
set({ advance: 300_000 });
await turn(14);
await api('GET', '/orphans');
aws.failures.push(['TerminateInstances', 500, 'x'], ['ListTasks', 400, '{"__type":"ClusterNotFoundException"}']);
aws.machines.find((one) => one.id.endsWith('b01'))!.state = 'running';
set({ advance: 300_000 });
await turn(12);
await api('GET', '/orphans');
set({ values: {}, advance: 300_000 });
await turn(6);
await api('GET', '/orphans');
await api('POST', '/jobs', 'x'.repeat(128 * 1024 + 1));

const documents = ['<a/>', '\uFEFF<?xml version="1.0"?><a> x </a>', "<?XML version='1.0' encoding='utf-8' standalone='yes' ?>\n<x:a b=\"1\" x:c = '<' />", "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<x:a b=\"1\" x:c = '>' ><b.c-d>A&amp;&#x1F600;&lt;&#65;&apos;&quot;</b.c-d>tail</x:a>\n",
  '<!DOCTYPE a><a/>', '<a><b></a>', '<a/><b/>', '<a>&unknown;</a>', '<a>&nbsp;</a>', '<a>&#xD800;</a>', '<a>&#0;</a>', '<a>&#1114112;</a>', '<a>&</a>', '<a>& ;</a>', '<a><!-- x --></a>', '<a><![CDATA[x]]></a>', 'x<a/>', '<a/>x', '', ' ', '<a', '<1/>', '<a b/>', '<a b=1/>', '<a>\u0001</a>', '<a>\uFFFE</a>',
  '<a>'.repeat(32) + '</a>'.repeat(32), '<a>'.repeat(33) + '</a>'.repeat(33), '<a></b>', '</a>', '<a ></a >', '<a\t b="x"\n/>', '<?xml version="1.1"?><a/>'].map((text) => {
  try { return { text, element: parseAwsXml(text) }; } catch { return { text, element: null }; }
});
const configs = [KEY, { ...KEY, EX_AWS_COMPUTE_SESSION_TOKEN: 'tok en' }, { ...KEY, EX_AWS_COMPUTE_SESSION_TOKEN: '' }, { ...KEY, EX_AWS_COMPUTE_SESSION_TOKEN: 'token' }, { ...KEY, EX_AWS_COMPUTE_ACCESS_KEY_ID: ['AS', 'IA', 'EXAMPLE000000000'].join('') },
  { ...KEY, EX_AWS_COMPUTE_SECRET_ACCESS_KEY: 'has space in it, long' }, { ...KEY, EX_AWS_COMPUTE_ROLE_ARN: 'role' }, { ...KEY, EX_AWS_COMPUTE_EXTERNAL_ID: 'abc' }, { ...KEY, EX_AWS_COMPUTE_ROLE_ARN: 'arn:aws:iam::123456789012:role/a', EX_AWS_COMPUTE_EXTERNAL_ID: 'a' },
  { ...KEY, EX_AWS_COMPUTE_ROLE_ARN: 'arn:aws:iam::123456789012:role/a', EX_AWS_COMPUTE_EXTERNAL_ID: 'ab' }];
const vaults = [];
for (const stored of configs) vaults.push({ values: stored, configured: (await new AwsCredentialSource({ valuesOf: async () => stored }).readiness()).configured });
void AwsProtocol;

if (process.env.SHOW) for (const step of steps as any[]) console.log(step.api ? `${step.api.method} ${step.api.path} ${step.api.status} ${step.api.answer.slice(0, 700)}` : step.set ? `set ${JSON.stringify(step.set).slice(0, 80)}` : `turn ${step.aws.length} ${step.turn.map((r: any) => `${r.submission}/${r.release}/${r.issue}`)}`);
writeFileSync(new URL('../../native/tests/fixtures/aws-compute.json', import.meta.url), `${JSON.stringify({ now: NOW, steps, documents, vaults }, null, 1)
  // No key-shaped text in the repository; the test puts the letters back.
  .replaceAll(['AK', 'IA'].join(''), '<ak>').replaceAll(['AS', 'IA'].join(''), '<as>')}\n`);
console.log(`${steps.length} steps, ${steps.reduce((n: number, step: any) => n + (step.aws?.length ?? 0), 0)} requests to AWS`);
