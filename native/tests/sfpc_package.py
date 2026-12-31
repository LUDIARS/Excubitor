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


def wait_for(predicate, process, seconds=30):
    for _ in range(seconds * 20):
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
    for code, policy in [
            ("injected", "required_env: [DB_URL, CERT_DATA]\n    ephemeral_env: {RELAY_TOKEN: 'relay/relay:invoke'}"),
            ("cernere", "required_env: [CERNERE_PASETO_SECRET_KEY, CERNERE_SECRET_KEY, DATABASE_URL, WEBAUTHN_RP_ID, WEBAUTHN_ORIGINS, LISTEN_PORT]\n    env: {LISTEN_PORT: '8086', LISTEN_HOST: '127.0.0.1', CERNERE_ENV: production, CERNERE_PUBLIC_URL: 'https://cr.example.invalid'}"),
            ("missing", "required_env: [UNBOUND_KEY]\n    env: {UNBOUND_KEY: static}")]:
        catalog += f"""  - code: {code}
    name: {code}
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    autostart: false
    restart_policy: "no"
    {policy}
"""
    env["UNBOUND_KEY"] = "inherited"
    env["CERNERE_AUTH_SESSION_KEY"] = "not-a-binding"
    env["RELAY_TOKEN"] = "inherited"
    (root / "ars/demo/excubitor.catalog.yaml").write_text(catalog)

    def check_runtime():
        def read_env(code):
            state = ctl("service", code, "status")
            assert state["state"] == "running"
            return dict(entry.split(b"=", 1) for entry in
                        Path(f"/proc/{state['pid']}/environ").read_bytes().split(b"\0") if b"=" in entry)

        child = read_env("injected")
        assert child[b"DB_URL"] == b"cc-runtime-canary"
        assert child[b"CERT_DATA"] == b"vault-canary-CERT_DATA"
        assert child[b"RELAY_TOKEN"].startswith(b"v4.public.")
        cr = read_env("cernere")
        for key in (b"CERNERE_PASETO_SECRET_KEY", b"CERNERE_SECRET_KEY", b"DATABASE_URL", b"WEBAUTHN_RP_ID", b"WEBAUTHN_ORIGINS"):
            assert cr[key] == b"vault-canary-" + key
            assert key not in child
        assert b"RELAY_TOKEN" not in cr and b"CERNERE_AUTH_SESSION_KEY" not in cr
        assert b"DB_URL" not in cr
        assert cr[b"LISTEN_PORT"] == b"8086" and cr[b"LISTEN_HOST"] == b"127.0.0.1"
        assert cr[b"CERNERE_ENV"] == b"production" and cr[b"CERNERE_PUBLIC_URL"] == b"https://cr.example.invalid"
        for isolated in (cr,child):
            assert b"EXCUBITOR_MASTER_KEY" not in isolated

    def check_denials():
        for code, name in [("missing","UNBOUND_KEY"), ("injected","RELAY_TOKEN")]:
            result = subprocess.run([binaries / "excubitorctl","service",code,"start","--json"],
                                    env=env, cwd=root, capture_output=True, timeout=15)
            assert b"canary" not in result.stdout + result.stderr
            assert not json.loads(result.stdout)["ok"] and name.encode() in result.stdout
            assert ctl("service",code,"status")["state"] == "stopped"
        with socket.socket(socket.AF_UNIX) as local:
            local.settimeout(5)
            local.connect(str(root / "ctl.sock"))
            message = dict(protocol_version=2, operation_id="chain-" + "a"*64,
                           target=dict(kind="service",code="missing"),action="start",
                           actor="concordia:person:confirm",
                           runtime=dict(run="r",step="s",env={"UNBOUND_KEY":"cc-runtime-canary"}))
            local.sendall(json.dumps(message).encode() + b"\n")
            denial = json.loads(local.makefile().readline())
            assert not denial["ok"] and "runtime injection denied" in str(denial)
        assert ctl("service","missing","status")["state"] == "stopped"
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

    def check_preflight():
        """The installed CLI and API agree, name the gap and print no value."""
        before = sorted((str(p), p.stat().st_size) for p in (root / "vault").rglob("*"))
        connection = HTTPConnection("127.0.0.1", port, timeout=15)
        connection.request("GET", "/api/v1/preflight?codes=alpha,missing")
        response = connection.getresponse()
        api = json.loads(response.read())
        connection.close()
        assert response.status == 200 and api["environment"] == "backend"
        # The supervisor's PATH holds only the package, as does this one.
        cli = subprocess.run([binaries / "excubitorctl", "preflight", "alpha", "missing", "--json"],
                             env=env, cwd=root, capture_output=True, timeout=15)
        local = json.loads(cli.stdout)
        assert cli.returncode == 1 and local["environment"] == "caller"
        for report in (api, local):
            assert report["schema"] == "excubitor.preflight/1" and report["result"] == "fail"
            failed = {t["code"]: [(c["id"], c["subject"]) for c in t["checks"] if c["status"] == "fail"]
                      for t in report["targets"]}
            assert failed["alpha"] == [] and ("env.required", "UNBOUND_KEY") in failed["missing"], failed
            assert "canary" not in json.dumps(report)
        assert before == sorted((str(p), p.stat().st_size) for p in (root / "vault").rglob("*"))

    caller = subprocess.Popen([client], env=env, cwd=root)
    try:
        wait_for((root / "config.enc").exists, caller)
        for stage in ["up", "restarted"]:
            with (root / "supervisor.log").open("ab") as output:
                supervisor = subprocess.Popen([binaries / "excubitor-supervisor", "--service-name=ExSfpcTest"],
                                              env=env, cwd=root, stdout=output, stderr=output)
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
                    check_denials()
                    check_preflight()
                    (root / "checked").touch()
                    wait_for((root / "check-runtime").exists, caller, seconds=90)
                    check_runtime()
                    (root / "checked-runtime").touch()
                    wait_for((root / "restart").exists, caller)
                else:
                    assert caller.wait(timeout=30) == 0
                    assert ctl("service","injected","status")["state"] == "stopped"
                assert ctl("service", "alpha", "status")["state"] == "stopped"
                assert (root / "ars/demo/builds").read_text() == "yes\n"
                ctl("excubitor", "stop")
            finally:
                if supervisor.poll() is None:
                    supervisor.terminate()
                assert supervisor.wait(timeout=20) == 0
                assert not (root / "ctl.sock").exists()
        for path in root.rglob("*"):
            if path.is_file() and not path.is_symlink():
                content = path.read_bytes()
                for sentinel in (b"cc-runtime-canary", b"vault-canary-", b"v4.public."):
                    assert sentinel not in content, path.name
        print("runtime env passed: Cc precedence, Vault, Cr isolation, relay claims, denial, replay, no plaintext")
        print("v4 package passed: expired token, start, pending, reconnect, ReadChain, status, result, "
              "duplicate, stop, failed build, supervisor/backend restart, durable replay, one build")
    finally:
        if caller.poll() is None:
            caller.terminate()
            caller.wait(timeout=5)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ex-v4-") as folder:
        run(Path(folder).resolve(), Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
    subprocess.run([sys.executable, str(Path(__file__).with_name("startup_diagnostics.py")), sys.argv[1]],
                   check=True, timeout=75)
