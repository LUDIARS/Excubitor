"""Only disposable local fixtures, real supervisor/backend/HTTP/CLI and child process."""
from concurrent.futures import ThreadPoolExecutor
import fcntl
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import stat
import subprocess
import sys
import tempfile

from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from settings_package import Fixture, b64, iso

SERVICE = "concordia"
MODE = "CONCORDIA_MODE"
ACTION = "bind-concordia-mode"
REQUEST = dict(service=SERVICE, op=ACTION)


def check(root, bins, case):
    f = Fixture(root, bins)
    vault = root / "vault"
    path = vault / "vault.json"
    key = os.urandom(32)
    (vault / "vault.key").write_text(b64(key))
    catalog = root / "ars/demo/excubitor.catalog.yaml"
    catalog.write_text(catalog.read_text() + f"""
  - code: concordia
    name: Synthetic parent
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    autostart: false
    restart_policy: "no"
""")
    policy = dict(subjects={"owner":["vault:manage"],"dots":["settings:write"],"concordia":["settings:write"]},
                  allow={"owner":{"describe":True,ACTION:[MODE],"set-secret":[MODE]},
                         "concordia":{ACTION:[MODE]},"dots":{ACTION:[MODE]}},
                  public={},secrets=[MODE])
    f.config["settingsPolicy"][SERVICE] = policy
    if case == "policy":
        del policy["allow"]["owner"][ACTION]
    f.save_config()
    iv = os.urandom(12)
    enc = AESGCM(key).encrypt(iv, f.secret.encode(), b"CERNERE_SECRET_KEY")
    sealed = dict(iv=b64(iv), ct=b64(enc[:-16]), tag=b64(enc[-16:]))
    entry = dict(updated_at=13, sealed=sealed, visibility="secret")
    nonce = os.urandom(12)
    cached = AESGCM(key).encrypt(nonce, f.secret.encode(), b"cache:concordia:OTHER")
    cache_value = dict(iv=b64(nonce), ct=b64(cached[:-16]), tag=b64(cached[-16:]))
    doc = dict(version=1, source_peer_id="hq-fixture", entries={"CERNERE_SECRET_KEY":entry},
               bindings={"cernere":["CERNERE_SECRET_KEY"]}, overrides={"other":["SITE"]},
               cache={SERVICE:dict(env={"OTHER":cache_value}, fetched_at=13)}, extra={"kept":True})
    if case == "binding":
        doc["bindings"][SERVICE] = ["PRIOR"]
    if case == "override":
        doc["overrides"][SERVICE] = ["PRIOR"]
    if case == "entry":
        prior_iv = os.urandom(12)
        prior = AESGCM(key).encrypt(prior_iv, b"solo", MODE.encode())
        doc["entries"][MODE] = dict(updated_at=1,visibility="secret",
                                    sealed=dict(iv=b64(prior_iv),ct=b64(prior[:-16]),tag=b64(prior[-16:])))
    if case == "other":
        doc["bindings"]["other"] = [MODE]
    if case == "project":
        (vault/"vault-projects.json").write_text(json.dumps(dict(version=1,projects=[dict(id="p",name="p")])))
        project = vault/"vault-projects"/hashlib.sha256(b"p").hexdigest()
        project.mkdir(parents=True)
        (project/"vault.json").write_text(json.dumps(dict(version=1,bindings={SERVICE:["PRIOR"]})))
    if case == "running":
        del doc["source_peer_id"]
    if case == "hq":
        f.env["EXCUBITOR_RESTRICTED"] = "1"
    path.write_text(json.dumps(doc))
    before = path.read_bytes()
    inode = path.stat().st_ino

    def grant(**changes):
        params = dict(service=SERVICE, action=ACTION, name=MODE, value="org")
        params.update(changes)
        return f.token(**params)

    def refused(token, request=REQUEST):
        status, data = f.request(token, request)
        assert status == 403 and "result" not in data, case

    def ctl(action):
        p = subprocess.run([bins/"excubitorctl","service",SERVICE,action,"--json"],env=f.env,cwd=root,
                           capture_output=True,timeout=15,check=True)
        return json.loads(p.stdout)["payload"]

    try:
        f.start()
        if case != "hq":
            if case == "running":
                ctl("start")
                assert ctl("status")["state"] == "running"
            refused(grant())
            assert path.read_bytes() == before and path.stat().st_ino == inode
            if case == "running":
                assert ctl("status")["state"] == "running"
                ctl("stop")
            print("PASS refused", case, flush=True)
            return
        for bad in [dict(site="foreign"), dict(action="set-secret"), dict(service="demo"), dict(exp=iso(-3)),
                    dict(jti="revoked"), dict(scope="settings:write"), dict(value="solo"), dict(name="OTHER"),
                    dict(sub="concordia",scope="settings:write"), dict(sub="dots",scope="settings:write")]:
            refused(grant(**bad))
        refused("")
        refused(grant(), dict(service=SERVICE, op="describe"))
        for bad in [dict(name=MODE), dict(value="solo"), dict(service="demo"), dict(restart=True), dict(revision=0)]:
            refused(grant(), dict(REQUEST, **bad))
        held = os.open(vault, os.O_DIRECTORY)
        blocked = grant()
        try:
            fcntl.flock(held, fcntl.LOCK_EX)
            refused(blocked)
        finally:
            os.close(held)
        refused(blocked)
        assert path.read_bytes() == before
        token = grant()
        with ThreadPoolExecutor(2) as pool:
            results = list(pool.map(lambda _: f.request(token, REQUEST), range(2)))
        assert sorted(status for status, _ in results) == [200,403]
        assert next(data for status,data in results if status==200)["result"] == {"bound":True,"saved":True}
        assert path.stat().st_ino != inode and stat.S_IMODE(path.stat().st_mode)==0o600
        final = path.read_bytes()
        assert b'"org"' not in final
        updated = json.loads(final)
        assert updated["bindings"].pop(SERVICE) == [MODE]
        assert updated["entries"].pop(MODE)["visibility"] == "secret"
        assert updated == doc and (vault/"vault.key").read_text() == b64(key)
        assert not list(vault.glob(".cache-*"))
        assert ctl("status")["state"] == "stopped"
        describe = dict(service=SERVICE,op="describe")
        owner = f.token(service=SERVICE)
        status, data = f.request(owner, describe)
        assert status == 200
        item = next(x for x in data["result"]["fields"] if x["name"]==MODE)
        assert item["source"]=="local" and item["effective"] and not item["editable"] and "value" not in item
        refused(owner,dict(service=SERVICE,op="set-secret",name=MODE,value="solo",revision=item["revision"]))
        refused(grant())
        assert path.read_bytes() == final
        ctl("start")
        pid = ctl("status")["pid"]
        assert b"CONCORDIA_MODE=org" in Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
        ctl("stop")
        assert path.read_bytes() == final
        with sqlite3.connect(f.db) as db:
            rows = [json.loads(x[0]) for x in db.execute(
                "SELECT payload FROM audit_log WHERE action='settings.access' AND actor='owner' AND target_id='concordia'")]
            ok = [r for r in rows if r["operation"]==ACTION and r["outcome"]=="ok"]
            assert len(ok)==1 and ok[0]["name"]==MODE and ok[0]["site"]=="lab"
            assert any(r["outcome"]=="requested" and r["trace"]==ok[0]["trace"] for r in rows)
            assert '"org"' not in json.dumps(rows)
        print("PASS owner only, exclusivity, replay, atomic 0600, Cr/HQ/cache intact, stopped until explicit start, mode and audit")
    finally:
        f.close()
        f.verify()


if __name__ == "__main__":
    for scenario in ["hq","binding","override","project","entry","other","policy","running"]:
        with tempfile.TemporaryDirectory(prefix="ex-mode-") as tmp:
            check(Path(tmp),Path(sys.argv[1]).resolve(),scenario)
