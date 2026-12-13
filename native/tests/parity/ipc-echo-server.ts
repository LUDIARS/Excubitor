// Test-only: the Node LocalControlServer with the same echo handler as ipc_echo_server.cpp.
// Prints "listening" once bound and exits when stdin closes.
import { LocalControlServer } from '../../../src/local-control/server.js';

const endpoint = process.argv[2];
if (!endpoint) {
  process.stderr.write('usage: ipc-echo-server.ts <endpoint>\n');
  process.exit(2);
}

const server = new LocalControlServer({
  endpoint,
  handler: async (request) => {
    if (request.target.kind !== 'service') {
      return { response: { protocol_version: 1, operation_id: request.operation_id, ok: true, state: 'completed' } };
    }
    return {
      response: {
        protocol_version: 1,
        operation_id: request.operation_id,
        ok: true,
        state: 'completed',
        payload: {
          kind: 'service-status',
          code: request.target.code,
          runtime: 'node',
          state: 'stopped',
          running: false,
          pid: null,
        },
      },
    };
  },
});
await server.listen();
process.stdout.write('listening\n');
process.stdin.resume();
process.stdin.on('end', () => {
  void server.close().then(() => process.exit(0));
});
