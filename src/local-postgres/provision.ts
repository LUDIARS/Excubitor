import { execFile } from 'node:child_process';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { currentUserSid } from '../secret-launcher/private-dir.js';
import { runSystemTool, system32 } from '../secret-launcher/system-tool.js';
import { pgLocalPaths } from './paths.js';
import { buildProvisionPlan, type ProvisionStep } from './provision-plan.js';
import { SERVICE_NAME, grantServiceControl, queryService } from './windows-service.js';

const run = promisify(execFile);
const HIGH_INTEGRITY = 'S-1-16-12288';

async function isElevated(): Promise<boolean> {
  return (await runSystemTool('whoami.exe', ['/groups'])).includes(HIGH_INTEGRITY);
}

async function runStep(step: ProvisionStep): Promise<void> {
  if (step.command === 'sdset') {
    const [name, sid] = step.args as [string, string];
    const current = await runSystemTool('sc.exe', ['sdshow', name]);
    await runSystemTool('sc.exe', ['sdset', name, grantServiceControl(current, sid)]);
    return;
  }
  const command = /^[a-z]+\.exe$/i.test(step.command) ? system32(step.command) : step.command;
  await run(command, step.args, { windowsHide: true });
}

/** The provision plan for this PC; `workerSid` defaults to the current user. */
export async function provisionPlan(workerSid?: string): Promise<ProvisionStep[]> {
  const paths = pgLocalPaths();
  return buildProvisionPlan({
    pgCtl: join(paths.binDir, 'pg_ctl.exe'),
    installRoot: join(paths.root, 'bin'),
    dataDir: paths.dataDir,
    workerSid: workerSid ?? await currentUserSid(),
    serviceExists: (await queryService(SERVICE_NAME)) !== 'missing',
  });
}

/** Runs the plan; refuses unless the shell is elevated. */
export async function provision(steps: ProvisionStep[], say: (line: string) => void): Promise<void> {
  if (!await isElevated()) throw new Error('run this from an elevated (administrator) shell, or use --dry-run');
  for (const step of steps) {
    say(step.label);
    await runStep(step);
  }
}
