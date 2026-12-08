import { SERVICE_ACCOUNT, SERVICE_NAME } from './windows-service.js';

const SYSTEM = '*S-1-5-18';
const ADMINISTRATORS = '*S-1-5-32-544';
const SID = /^S-1-[0-9-]+$/;

export interface ProvisionStep {
  label: string;
  /** `icacls.exe` / a full path, or `sdset` (service DACL edit done in code). */
  command: string;
  args: string[];
}

/**
 * Administrator steps that move the cluster onto its own non-administrator identity
 * (the service's virtual account). Returned as data so the operator can review them
 * (`--dry-run`) and tests can check them. Run once, elevated, after initialize.
 *
 * - register the Windows service (manual start) as `NT SERVICE\ludiars-pg-local`
 * - data folder (server log inside): only the service account, SYSTEM and
 *   Administrators; owner Administrators; the worker user loses access
 * - binaries: read & execute for the service account; the worker can no longer
 *   replace them (the service would run what is there)
 * - service rights: the worker (Excubitor) user may query / start / stop it
 */
export function buildProvisionPlan(input: { pgCtl: string; installRoot: string; dataDir: string; workerSid: string; serviceExists?: boolean }): ProvisionStep[] {
  const { pgCtl, installRoot, dataDir, workerSid, serviceExists = false } = input;
  if (!SID.test(workerSid)) throw new Error('workerSid must be a SID');
  const account = SERVICE_ACCOUNT;
  return [
    ...(serviceExists ? [] : [{
      label: 'register the Windows service under its virtual account',
      command: pgCtl,
      args: ['register', '-N', SERVICE_NAME, '-U', account, '-D', dataDir, '-S', 'demand'],
    }]),
    {
      label: 'data folder: stop inheriting and grant only the service account, SYSTEM and Administrators',
      command: 'icacls.exe',
      args: [dataDir, '/inheritance:r', '/grant:r', `${account}:(OI)(CI)F`, `${SYSTEM}:(OI)(CI)F`, `${ADMINISTRATORS}:(OI)(CI)F`, '/q'],
    },
    {
      label: "data folder: remove the worker user's own entries",
      command: 'icacls.exe',
      args: [dataDir, '/remove:g', `*${workerSid}`, '/t', '/c', '/q'],
    },
    {
      label: 'data folder: make Administrators the owner (an owner could change the ACL back)',
      command: 'icacls.exe',
      args: [dataDir, '/setowner', ADMINISTRATORS, '/t', '/c', '/q'],
    },
    {
      label: 'binaries: read and execute for the service account, Users read only, owner Administrators',
      command: 'icacls.exe',
      args: [installRoot, '/inheritance:r', '/grant:r', `${account}:(OI)(CI)RX`, '*S-1-5-32-545:(OI)(CI)RX', `${SYSTEM}:(OI)(CI)F`, `${ADMINISTRATORS}:(OI)(CI)F`, '/q'],
    },
    {
      label: "binaries: remove the worker user's own entries",
      command: 'icacls.exe',
      args: [installRoot, '/remove:g', `*${workerSid}`, '/t', '/c', '/q'],
    },
    {
      label: 'binaries: make Administrators the owner',
      command: 'icacls.exe',
      args: [installRoot, '/setowner', ADMINISTRATORS, '/t', '/c', '/q'],
    },
    {
      label: 'service rights: let the worker user query, start and stop the service',
      command: 'sdset',
      args: [SERVICE_NAME, workerSid],
    },
  ];
}
