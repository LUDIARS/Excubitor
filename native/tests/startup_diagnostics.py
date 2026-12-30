"""Exercise the shipped Linux CLI, loopback control route and SQLite audit."""
from http.client import HTTPConnection
from pathlib import Path
import json
import os
import secrets
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time


def port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def smoke(root, binaries):
    for sub in ("home", "data", "vault", "ars/demo"):
        (root / sub).mkdir(parents=True)
    listen = port()
    env = dict(PATH=str(binaries), HOME=str(root/"home"), XDG_RUNTIME_DIR=str(root),
               EXCUBITOR_PORT=str(listen), EXCUBITOR_ARS_ROOT=str(root/"ars"),
               EXCUBITOR_TRUSTED_FRAGMENT_REPOS=str(root/"ars/demo"),
               EXCUBITOR_MASTER_KEY=secrets.token_hex(32), EXCUBITOR_CONFIG_PATH=str(root/"config.enc"),
               EXCUBITOR_CONTROL_ENDPOINT=str(root/"ctl.sock"), EXCUBITOR_VAULT_DIR=str(root/"vault"))
    (root/"excubitor.config.yaml").write_text("{}\n")
    subprocess.run(["cc", "-x", "c", "-", "-Wl,--dynamic-linker=/absent/ex-test-loader",
                    "-o", str(root/"no-loader")], input=b"int main(void){return 0;}", check=True)
    cases = {
        "absent": ("env-missing", "required_env: [MISSING_KEY]"),
        "badexec": ("executable", ""),
        "loader": ("dependency", ""),
        "badbuild": ("build", 'build_command: "echo SECRET_CANARY >&2 && exit 9"'),
        "early": ("early-exit", ""),
        "unhealthy": ("health-unconfirmed", f"health: {{type: http, url: 'http://127.0.0.1:{listen}/no-health', grace_period_sec: 0}}"),
        "normal": ("", ""),
    }
    catalog="services:\n"
    for code, (_, extra) in cases.items():
        exe = {"badexec":str(root/"SECRET_CANARY"), "early":"/usr/bin/false",
               "loader":str(root/"no-loader")}.get(code,"/usr/bin/sleep")
        catalog += f"""  - code: {code}
    name: {code}
    runtime: native
    cwd: {root}/ars/demo
    exec: {exe}
    exec_args: ["90"]
    autostart: false
    restart_policy: "no"
    {extra}
"""
    (root/"ars/demo/excubitor.catalog.yaml").write_text(catalog)

    def ctl(*command):
        result=subprocess.run([binaries/"excubitorctl",*command,"--json"],cwd=root,env=env,
                              timeout=20,capture_output=True)
        assert b"SECRET_CANARY" not in result.stdout+result.stderr
        return json.loads(result.stdout)

    def api(code):
        conn=HTTPConnection("127.0.0.1",listen,timeout=15)
        try:
            conn.request("POST", f"/api/v1/services/{code}/control", '{"action":"start"}',
                         {"Content-Type":"application/json"})
            response=conn.getresponse()
            data=response.read()
            assert b"SECRET_CANARY" not in data
            return response.status,json.loads(data)
        finally:
            conn.close()

    with (root/"supervisor.log").open("wb") as logs:
        supervisor=subprocess.Popen([binaries/"excubitor-supervisor","--service-name=ExStartupTest"],
                                    env=env,cwd=root,stdout=logs,stderr=logs)
    try:
        for _ in range(200):
            if (root/"ctl.sock").is_socket(): break
            assert supervisor.poll() is None
            time.sleep(.05)
        for code,(stage,_) in cases.items():
            result=ctl("service",code,"start")
            assert result["ok"] == (not stage),code
            if not stage:
                assert ctl("service",code,"status")["payload"]["state"]=="running"
            else:
                assert result["error"]["code"]=="CONTROL_FAILED",code
                assert result.get("startup_stage")==stage, (code,result.get("startup_stage"))
                if code=="absent": assert "MISSING_KEY" in result["error"]["message"]
                print("CLI",code,stage,flush=True)
            if code in ("normal","unhealthy"):
                assert ctl("service",code,"stop")["ok"]
        for code in ("badexec","absent"):
            for _ in range(75):
                try:
                    status,body=api(code)
                    if status!=503: break
                except OSError:
                    pass
                time.sleep(.2)
            assert status==502 and body.get("startup_stage")==cases[code][0],(status,body.get("error"))
            assert body["stderr"]==body["stdout"]==body["command"]==""
        with sqlite3.connect(root/"data/excubitor.sqlite") as db:
            rows=db.execute("SELECT target_id,payload FROM audit_log WHERE action='service.start'").fetchall()
            assert all("SECRET_CANARY" not in payload for _,payload in rows)
            labels={(code,json.loads(payload).get("startup_stage")) for code,payload in rows}
            assert all((code,stage) in labels for code,(stage,_) in cases.items() if stage)
        print("PASS startup diagnostics, CLI/API/audit, no raw echoes, healthy service start and stop")
    finally:
        for target in [("service","normal"),("service","unhealthy"),("excubitor",)]:
            try: ctl(*target,"stop")
            except Exception: pass
        supervisor.terminate()
        supervisor.wait(timeout=20)


if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="ex-startup-") as directory:
        smoke(Path(directory).resolve(),Path(sys.argv[1]).resolve())
