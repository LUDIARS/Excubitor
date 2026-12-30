"""Exercise the installed Linux binaries with only test data and local IPC."""
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import tempfile
import time
from http.client import HTTPConnection


def wait_for(predicate, process):
    for _ in range(600):
        if process.poll() is not None:
            raise RuntimeError(f"{process.args[0]} exited ({process.returncode})")
        if predicate():
            return
        time.sleep(.05)
    raise TimeoutError("package test timed out")


def run(root, binaries, client):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    env = dict(PATH=str(binaries), HOME=str(root / "home"), XDG_RUNTIME_DIR=str(root),
               EXCUBITOR_PORT=str(port), EXCUBITOR_ARS_ROOT=str(root / "ars"),
               EXCUBITOR_TRUSTED_FRAGMENT_REPOS=str(root / "ars/demo"),
               EXCUBITOR_CONFIG_PATH=str(root / "config.enc"), EXCUBITOR_MASTER_KEY=secrets.token_hex(32),
               EXCUBITOR_CONTROL_ENDPOINT=str(root / "ctl.sock"), EXCUBITOR_VAULT_DIR=str(root / "vault"))
    for directory in ["ars/demo", "data", "home", "vault"]:
        (root / directory).mkdir(parents=True)
    (root / ".sfpc-lab").touch()
    (root / "excubitor.config.yaml").write_text("{}\n")
    catalog = "services:\n"
    for code, build in [("alpha", "echo yes >> builds && /usr/bin/sleep 1"), ("broken", "exit 7")]:
        catalog += f'''  - code: {code}
    name: {code}
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    build_command: "{build}"
    autostart: false
    restart_policy: "no"
'''
    (root / "ars/demo/excubitor.catalog.yaml").write_text(catalog)
    assert not (binaries / "node").exists() and not (binaries / "nodejs").exists()

    def ctl(*args):
        result = subprocess.run([binaries / "excubitorctl", *args, "--json"], env=env, cwd=root,
                                capture_output=True, timeout=15, check=True)
        body = json.loads(result.stdout)
        assert body["ok"], args
        return body["payload"]

    def ready():
        connection = HTTPConnection("127.0.0.1", port, timeout=2)
        try:
            connection.request("GET", "/health")
            body = json.loads(connection.getresponse().read())
            if body.get("native_ready"):
                assert Path(f"/proc/{body['pid']}/exe").resolve() == binaries / "excubitor-backend"
                return True
        except OSError:
            pass
        finally:
            connection.close()
        return False

    caller = subprocess.Popen([client], env=env, cwd=root)
    try:
        wait_for((root / "config.enc").exists, caller)
        for stage in ["up", "restarted"]:
            supervisor = subprocess.Popen([binaries / "excubitor-supervisor", "--service-name=ExSfpcTest"],
                                          env=env, cwd=root)
            try:
                if stage == "restarted":
                    # The explicit stop in the previous round is persisted by
                    # the supervisor. Use the normal CLI to resume the backend.
                    wait_for((root / "ctl.sock").is_socket, supervisor)
                    ctl("excubitor", "start")
                wait_for(ready, supervisor)
                (root / stage).touch()
                if stage == "up":
                    wait_for((root / "running").exists, caller)
                    state = ctl("service", "alpha", "status")
                    assert state["state"] == "running"
                    assert Path(f"/proc/{state['pid']}/exe").resolve() == Path("/usr/bin/sleep")
                    (root / "checked").touch()
                    wait_for((root / "restart").exists, caller)
                else:
                    assert caller.wait(timeout=30) == 0
                assert ctl("service", "alpha", "status")["state"] == "stopped"
                assert (root / "ars/demo/builds").read_text() == "yes\n"
                ctl("excubitor", "stop")
            finally:
                if supervisor.poll() is None:
                    supervisor.terminate()
                assert supervisor.wait(timeout=20) == 0
                assert not (root / "ctl.sock").exists()
        print("v4 package passed: expired token, start, pending, reconnect, ReadChain, status, result, "
              "duplicate, stop, failed build, supervisor/backend restart, durable replay, one build")
    finally:
        if caller.poll() is None:
            caller.terminate()
            caller.wait(timeout=5)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ex-v4-") as folder:
        run(Path(folder).resolve(), Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
