import { createNamedLogger } from '../shared/logger.js';
import { sql } from 'drizzle-orm';
import { db } from '../db/client.js';
import { type Service } from '../catalog/loader.js';
import { controlDockerCompose, type ControlAction, type ControlResult } from './docker-compose.js';
import {
  cancelServiceRestart,
  killService,
  markServiceRunning,
  markServiceStopped,
  spawnService,
  validateManagedProcess,
  waitForPendingSpawn,
} from '../process/manager.js';
import { resolveInjectEnv } from '../process/inject.js';
import { runServiceBuild, type ServiceBuildResult } from '../process/build.js';
import { assertStartupEnv } from '../process/startup-env.js';
import { injectServiceRuntimeVersion } from '../process/service-version.js';
import { controlAndroid } from '../android/control.js';
import { isLocalProcessRuntime } from '../catalog/runtime-kind.js';

const logger = createNamedLogger('excubitor.control');

/**
 * runtime に応じぁEcontrol 呼び出しを dispatch する、E
 *
 * - docker-compose: docker compose up/stop/restart
 * - node / dev-process-md / app: ProcessManager spawn / kill
 * - docker (raw): v0.2 で対応予宁E
 *
 * @implements SPEC-SERVICE-RUNTIME-VERSION
 */
export async function controlService(
  svc: Service,
  action: ControlAction,
  actor: string,
  env: Record<string, string> = {},
  build: 'auto' | 'never' = 'auto',
): Promise<ControlResult> {
  let result: ControlResult;

  if (svc.runtime === 'android') {
    result = await controlAndroid(svc, action);
  } else if (svc.runtime === 'docker-compose') {
    logger.info({ code: svc.code, action, actor }, 'control invoke (compose)');
    let composeEnv: Record<string, string> = env;
    if (action === 'start' || action === 'restart') {
      try {
        const injected = await resolveInjectEnv(svc);
        const versioned = await injectServiceRuntimeVersion(svc, { ...injected, ...env });
        composeEnv = versioned.env;
        logger.info(
          { code: svc.code, version: versioned.version.value, versionSource: versioned.version.source },
          'service runtime version injected for compose',
        );
        assertStartupEnv(svc, composeEnv);
      } catch (err) {
        return { ok: false, stdout: '', stderr: (err as Error).message, exit_code: -1, command: 'resolveStartupEnv' };
      }
    }
    result = await controlDockerCompose(svc, action, composeEnv);
  } else if (isLocalProcessRuntime(svc.runtime)) {
    logger.info({ code: svc.code, action, actor }, 'control invoke (process)');
    result = await controlProcess(svc, action, env, build);
  } else {
    const message = `runtime=${svc.runtime} control is not implemented in v0.1`;
    logger.warn({ code: svc.code, runtime: svc.runtime, action }, message);
    result = { ok: false, stdout: '', stderr: message, exit_code: -1, command: '(not implemented)' };
  }

  logger.info({ code: svc.code, action, ok: result.ok, exit_code: result.exit_code }, 'control complete');

  try {
    db().run(sql`
      INSERT INTO audit_log (actor, action, target_type, target_id, payload)
      VALUES (
        ${actor},
        ${'service.' + action},
        ${'service'},
        ${svc.code},
        ${JSON.stringify({
          ok: result.ok,
          exit_code: result.exit_code,
          command: result.command,
          stdout_tail: result.stdout.slice(-500),
          stderr_tail: result.stderr.slice(-500),
        })}
      )
    `);
  } catch (error) {
    // The lifecycle result is already real at this point. An observability write
    // must not turn a successful process transition into a reported failure.
    logger.error(
      { code: svc.code, action, actor, err: error instanceof Error ? error.message : String(error) },
      'control audit write failed',
    );
  }

  return result;
}

const emergencies = new Map<string, number>();

/** Call before an emergency action touches the service: a restart under way must not bring it back afterwards. */
export function beginEmergency(code: string): void {
  emergencies.set(code, (emergencies.get(code) ?? 0) + 1);
}

/** `never`: the caller has just built this checkout. */
async function buildUnlessDone(svc: Service, reason: string, mode: 'auto' | 'never'): Promise<ServiceBuildResult> {
  if (mode === 'auto') return runServiceBuild(svc, reason);
  return { ok: true, code: 0, stdout: '', stderr: '', command: '(built by the caller)', skipped: true };
}

async function controlProcess(
  svc: Service,
  action: ControlAction,
  envOverride: Record<string, string>,
  mode: 'auto' | 'never',
): Promise<ControlResult> {
  switch (action) {
    case 'start': {
      await waitForPendingSpawn(svc.code);
      if (await validateManagedProcess(svc.code)) {
        return { ok: true, stdout: 'already running', stderr: '', exit_code: 0, command: '(noop)' };
      }
      const generation = markServiceRunning(svc.code);
      let env: Record<string, string>;
      try {
        env = { ...(await resolveInjectEnv(svc)), ...envOverride };
        assertStartupEnv(svc, env);
      } catch (err) {
        markServiceStopped(svc.code);
        return { ok: false, stdout: '', stderr: (err as Error).message, exit_code: -1, command: 'resolveStartupEnv' };
      }
      const build = await buildUnlessDone(svc, 'manual-start', mode);
      if (!build.ok) {
        markServiceStopped(svc.code);
        return { ok: false, stdout: build.stdout, stderr: build.stderr, exit_code: build.code ?? -1, command: build.command };
      }
      let spawnError: string | null = null;
      const p = await spawnService(svc, { env, expectedGeneration: generation }).catch((err: unknown) => {
        spawnError = err instanceof Error ? err.message : String(err);
        return null;
      });
      if (!p) {
        markServiceStopped(svc.code);
        return { ok: false, stdout: '', stderr: spawnError ?? 'start failed', exit_code: -1, command: `spawn ${svc.runtime}:${svc.code}` };
      }
      const buildPrefix = build.skipped ? '' : 'build ok\n';
      return {
        ok: true,
        stdout: `${buildPrefix}spawned pid=${p.pid ?? '?'}`,
        stderr: '',
        exit_code: 0,
        command: `spawn ${svc.runtime}:${svc.code}`,
      };
    }
    case 'stop': {
      try {
        const ok = await killService(svc.code);
        return {
          ok,
          stdout: ok ? 'stopped' : 'not running',
          stderr: ok ? '' : `service ${svc.code} is not managed`,
          exit_code: ok ? 0 : -1,
          command: `kill ${svc.code}`,
        };
      } catch (err) {
        return {
          ok: false,
          stdout: '',
          stderr: err instanceof Error ? err.message : String(err),
          exit_code: -1,
          command: `kill ${svc.code}`,
        };
      }
    }
    case 'restart': {
      const emergenciesBefore = emergencies.get(svc.code);
      const overtaken = (): boolean => emergencies.get(svc.code) !== emergenciesBefore;
      const stoppedMeanwhile: ControlResult = {
        ok: false, stdout: '', stderr: `service ${svc.code} was stopped by an emergency action during the restart`, exit_code: -1, command: `restart ${svc.code}`,
      };
      cancelServiceRestart(svc.code);
      await waitForPendingSpawn(svc.code);
      let env: Record<string, string>;
      try {
        env = { ...(await resolveInjectEnv(svc)), ...envOverride };
        assertStartupEnv(svc, env);
      } catch (err) {
        return { ok: false, stdout: '', stderr: (err as Error).message, exit_code: -1, command: 'resolveStartupEnv' };
      }
      const build = await buildUnlessDone(svc, 'manual-restart', mode);
      if (!build.ok) {
        return { ok: false, stdout: build.stdout, stderr: build.stderr, exit_code: build.code ?? -1, command: build.command };
      }
      if (overtaken()) return stoppedMeanwhile;
      if (await validateManagedProcess(svc.code)) {
        try {
          if (!(await killService(svc.code))) {
            return { ok: false, stdout: '', stderr: `service ${svc.code} stopped before restart`, exit_code: -1, command: `restart ${svc.code}` };
          }
        } catch (err) {
          return {
            ok: false,
            stdout: '',
            stderr: err instanceof Error ? err.message : String(err),
            exit_code: -1,
            command: `restart ${svc.code}`,
          };
        }
      }
      if (overtaken()) {
        markServiceStopped(svc.code);
        return stoppedMeanwhile;
      }
      const generation = markServiceRunning(svc.code);
      let spawnError: string | null = null;
      const p = await spawnService(svc, { env, expectedGeneration: generation }).catch((err: unknown) => {
        spawnError = err instanceof Error ? err.message : String(err);
        return null;
      });
      if (!p) {
        markServiceStopped(svc.code);
        return { ok: false, stdout: '', stderr: spawnError ?? 'restart failed', exit_code: -1, command: `restart ${svc.code}` };
      }
      const buildPrefix = build.skipped ? '' : 'build ok\n';
      return {
        ok: true,
        stdout: `${buildPrefix}restarted pid=${p.pid ?? '?'}`,
        stderr: '',
        exit_code: 0,
        command: `restart ${svc.code}`,
      };
    }
  }
}



