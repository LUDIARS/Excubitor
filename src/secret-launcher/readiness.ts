import { connect } from 'node:net';

export type ReadyCheck = (context: { signal: AbortSignal }) => Promise<void>;

function tryConnect(host: string, port: number): Promise<boolean> {
  return new Promise((resolve) => {
    const socket = connect({ host, port });
    const finish = (ok: boolean) => {
      socket.destroy();
      resolve(ok);
    };
    socket.setTimeout(1000, () => finish(false));
    socket.once('connect', () => finish(true));
    socket.once('error', () => finish(false));
  });
}

/**
 * A readiness check that resolves once host:port accepts a TCP connection (or
 * returns when aborted). The port comes from the caller (the catalog); there is no default.
 */
export function tcpReady({ host = '127.0.0.1', port, intervalMs = 200 }: { host?: string; port: number; intervalMs?: number }): ReadyCheck {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('tcpReady needs a port from the catalog');
  return async ({ signal }) => {
    while (!signal.aborted) {
      if (await tryConnect(host, port)) return;
      await new Promise((done) => setTimeout(done, intervalMs));
    }
  };
}
