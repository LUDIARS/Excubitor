// Stand-in for a native program started with a secret config file.
// Usage: fake-server.mjs --config <path> [--port <n>] [--exit <code>] [--secret-env <NAME>]
import { readFileSync } from "node:fs";
import { createServer } from "node:net";

const arg = (flag) => {
  const index = process.argv.indexOf(flag);
  return index === -1 ? undefined : process.argv[index + 1];
};

const config = readFileSync(arg("--config"), "utf8");
// Echo the config on purpose: the launcher must mask the secret in it.
console.log(`loaded config: ${config.trim()}`);
const secretEnv = arg("--secret-env");
if (secretEnv) console.log(`secret env visible: ${secretEnv in process.env}`);

const exitCode = arg("--exit");
if (exitCode !== undefined) process.exit(Number(exitCode));

const port = Number(arg("--port"));
if (port) {
  const server = createServer((socket) => socket.end());
  server.listen(port, "127.0.0.1", () => console.log("listening"));
  process.on("SIGTERM", () => server.close(() => process.exit(0)));
}
