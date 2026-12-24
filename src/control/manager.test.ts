import { beforeEach, describe, expect, it, vi } from 'vitest';
import type { Service } from '../catalog/loader.js';

const mocks = vi.hoisted(() => ({
  dbRun: vi.fn(),
  controlDockerCompose: vi.fn(),
  spawnService: vi.fn(),
  killService: vi.fn(),
  validateManagedProcess: vi.fn(),
  markServiceRunning: vi.fn(),
  markServiceStopped: vi.fn(),
  cancelServiceRestart: vi.fn(),
  waitForPendingSpawn: vi.fn(),
  resolveInjectEnv: vi.fn(),
  runServiceBuild: vi.fn(),
  assertStartupEnv: vi.fn(),
  injectServiceRuntimeVersion: vi.fn(),
}));

vi.mock('../shared/logger.js', () => ({
  createNamedLogger: () => ({ info: vi.fn(), warn: vi.fn(), error: vi.fn() }),
}));
vi.mock('../db/client.js', () => ({ db: () => ({ run: mocks.dbRun }) }));
vi.mock('./docker-compose.js', () => ({ controlDockerCompose: mocks.controlDockerCompose }));
vi.mock('../process/manager.js', () => ({
  spawnService: mocks.spawnService,
  killService: mocks.killService,
  validateManagedProcess: mocks.validateManagedProcess,
  markServiceRunning: mocks.markServiceRunning,
  markServiceStopped: mocks.markServiceStopped,
  cancelServiceRestart: mocks.cancelServiceRestart,
  waitForPendingSpawn: mocks.waitForPendingSpawn,
}));
vi.mock('../process/inject.js', () => ({ resolveInjectEnv: mocks.resolveInjectEnv }));
vi.mock('../process/build.js', () => ({ runServiceBuild: mocks.runServiceBuild }));
vi.mock('../process/startup-env.js', () => ({ assertStartupEnv: mocks.assertStartupEnv }));
vi.mock('../process/service-version.js', () => ({
  injectServiceRuntimeVersion: mocks.injectServiceRuntimeVersion,
}));

import { beginEmergency, controlService } from './manager.js';

describe('control manager lifecycle guards', () => {
  beforeEach(() => {
    vi.clearAllMocks();
    mocks.validateManagedProcess.mockResolvedValue(false);
    mocks.markServiceRunning.mockReturnValue(1);
    mocks.markServiceStopped.mockReturnValue(false);
    mocks.cancelServiceRestart.mockReturnValue(1);
    mocks.waitForPendingSpawn.mockResolvedValue(undefined);
    mocks.resolveInjectEnv.mockResolvedValue({ SECRET: 'resolved' });
    mocks.injectServiceRuntimeVersion.mockImplementation(async (_svc: Service, env: Record<string, string>) => ({
      env: {
        ...env,
        EXCUBITOR_SERVICE_VERSION: '1.2.3',
        VITE_EXCUBITOR_SERVICE_VERSION: '1.2.3',
      },
      version: { value: '1.2.3', source: 'package' },
    }));
    mocks.runServiceBuild.mockResolvedValue({
      ok: true,
      skipped: true,
      code: 0,
      command: '(build skipped)',
      stdout: '',
      stderr: '',
    });
    // SpawnedProcess は job-breakaway では ChildProcess を持たないため、pid は
    // 直接フィールドで公開される (child 経由で読んではならない)。
    mocks.spawnService.mockResolvedValue({ child: null, pid: 4321 });
    mocks.killService.mockResolvedValue(true);
    mocks.controlDockerCompose.mockResolvedValue({
      ok: true,
      stdout: '',
      stderr: '',
      exit_code: 0,
      command: 'docker compose stop',
    });
  });

  it('treats an adopted process as already running', async () => {
    mocks.validateManagedProcess.mockResolvedValue(true);

    const result = await controlService(service(), 'start', 'test');

    expect(result).toMatchObject({ ok: true, stdout: 'already running', command: '(noop)' });
    expect(mocks.resolveInjectEnv).not.toHaveBeenCalled();
    expect(mocks.spawnService).not.toHaveBeenCalled();
    expect(mocks.validateManagedProcess).toHaveBeenCalledWith('demo');
  });

  it('resolves environment and builds before stopping for restart', async () => {
    const events: string[] = [];
    mocks.validateManagedProcess.mockResolvedValue(true);
    mocks.resolveInjectEnv.mockImplementation(async () => {
      events.push('env');
      return {};
    });
    mocks.runServiceBuild.mockImplementation(async () => {
      events.push('build');
      return { ok: true, skipped: true, code: 0, command: '(build skipped)', stdout: '', stderr: '' };
    });
    mocks.killService.mockImplementation(async () => {
      events.push('stop');
      return true;
    });
    mocks.spawnService.mockImplementation(async () => {
      events.push('spawn');
      return { child: null, pid: 4321 };
    });

    const result = await controlService(service(), 'restart', 'test');

    expect(result.ok).toBe(true);
    expect(result.stdout).toContain('restarted pid=4321');
    expect(events).toEqual(['env', 'build', 'stop', 'spawn']);
  });

  it.each(['start', 'restart'] as const)('does not build again on %s what the caller has built', async (action) => {
    const result = await controlService(service(), action, 'test', {}, 'never');

    expect(result.ok).toBe(true);
    expect(mocks.runServiceBuild).not.toHaveBeenCalled();
    expect(mocks.spawnService).toHaveBeenCalledTimes(1);
  });

  it('does not bring the service back after an emergency during the build', async () => {
    mocks.runServiceBuild.mockImplementation(async () => {
      beginEmergency('demo');
      return { ok: true, skipped: false, code: 0, command: 'build', stdout: '', stderr: '' };
    });

    const result = await controlService(service(), 'restart', 'test');

    expect(result).toMatchObject({ ok: false, stderr: 'service demo was stopped by an emergency action during the restart' });
    expect(mocks.spawnService).not.toHaveBeenCalled();
    expect(mocks.markServiceRunning).not.toHaveBeenCalled();
  });

  it('reports the spawned pid without reaching through a ChildProcess', async () => {
    const result = await controlService(service(), 'start', 'test');

    expect(result).toMatchObject({ ok: true, exit_code: 0 });
    expect(result.stdout).toContain('spawned pid=4321');
  });

  it('reports a verified stop failure', async () => {
    mocks.killService.mockRejectedValue(new Error('process did not terminate'));

    const result = await controlService(service(), 'stop', 'test');

    expect(result).toMatchObject({ ok: false, exit_code: -1, stderr: 'process did not terminate' });
  });

  it('does not resolve secrets for docker stop', async () => {
    const svc = service({ runtime: 'docker-compose', compose_file: 'compose.yml' });

    await controlService(svc, 'stop', 'test', { PUBLIC: 'value' });

    expect(mocks.resolveInjectEnv).not.toHaveBeenCalled();
    expect(mocks.assertStartupEnv).not.toHaveBeenCalled();
    expect(mocks.controlDockerCompose).toHaveBeenCalledWith(svc, 'stop', { PUBLIC: 'value' });
  });

  it('passes the final authoritative version to docker compose start', async () => {
    const svc = service({ runtime: 'docker-compose', compose_file: 'compose.yml' });

    await controlService(svc, 'start', 'test', { EXCUBITOR_SERVICE_VERSION: 'spoofed' });

    expect(mocks.injectServiceRuntimeVersion).toHaveBeenCalledWith(svc, {
      SECRET: 'resolved',
      EXCUBITOR_SERVICE_VERSION: 'spoofed',
    });
    expect(mocks.controlDockerCompose).toHaveBeenCalledWith(svc, 'start', {
      SECRET: 'resolved',
      EXCUBITOR_SERVICE_VERSION: '1.2.3',
      VITE_EXCUBITOR_SERVICE_VERSION: '1.2.3',
    });
  });
});

function service(overrides: Partial<Service> = {}): Service {
  return {
    code: 'demo',
    name: 'Demo',
    runtime: 'node',
    cwd: process.cwd(),
    command: 'node demo.js',
    disabled: false,
    monitor_only: false,
    depends_on: [],
    autostart: false,
    allow_hot_reload: false,
    restart_policy: 'always',
    max_restart: 5,
    required_env: [],
    ...overrides,
  } as Service;
}
