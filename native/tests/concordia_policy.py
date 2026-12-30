"""Only synthetic roots. Exercise the real loopback, supervisor, encrypted file and audit."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import base64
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
import time

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from concordia_mode import Fixture, SERVICE, MODE, ACTION, REQUEST, iso, b64

APPROVE = "authorize-concordia-mode"
BODY = dict(service=SERVICE, op=APPROVE)
PIN = "EXCUBITOR_CONCORDIA_POLICY_PIN"


def decrypt(path, secret):
    doc = json.loads(path.read_bytes())
    def part(key):
        return base64.b64decode(doc[key], validate=True)
    key = hashlib.scrypt(secret.encode(), salt=part("salt"), n=16384, r=8, p=1, dklen=32)
    return json.loads(AESGCM(key).decrypt(part("iv"), part("data")+part("tag"), None))


def exercise(root, bins, case):
    f = Fixture(root, bins)
    config = root/"config.enc"
    path = root/"vault/vault.json"
    path.write_text(json.dumps(dict(version=1, source_peer_id="hq", entries={},
                                    bindings={"cernere":["KEEP"]})))
    original = path.read_bytes()
    catalog = root/"ars/demo/excubitor.catalog.yaml"
    catalog.write_text(catalog.read_text()+f"""
  - code: concordia
    name: Synthetic parent
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    autostart: false
    restart_policy: "no"
""")
    key = f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]["keys"][0]
    pin = dict(site="lab", **key)
    if case != "no-pin":
        f.env[PIN] = json.dumps(pin)
    f.config = {"serviceRuntimeConfigs":{"cernere":{"preserve":f.secret}},
                "settingsPolicy":{"other":{"preserve":True}}, "unknown":[1,True,"retained"]}
    if case == "existing":
        f.config["settingsPolicy"][SERVICE] = {"subjects":{}}
    if case == "issuer":
        f.config["serviceRuntimeConfigs"]["excubitor"] = dict(runtimeIssuer={"keys":[key]})
    if case == "site":
        f.config["settingsSite"] = "other"
    f.save_config()
    config.chmod(0o600)
    if case == "empty":
        config.unlink()
    secret=f.env["EXCUBITOR_MASTER_KEY"]
    if case == "empty":
        parent=root/"home/.config/Excubitor"
        parent.mkdir(parents=True)
        secret=b64(os.urandom(32))
        (parent/"master.key").write_text(secret)
        del f.env["EXCUBITOR_MASTER_KEY"]
    if case == "insecure":
        config.chmod(0o644)
    other = Ed25519PrivateKey.generate()
    def grant(op=APPROVE, **changes):
        kw = dict(service=SERVICE, action=op, name=MODE, value="org", kid=key["kid"])
        if op == APPROVE:
            kw["runtimeIssuer"] = dict(keys=[key], revoked=["revoked"], validUntil=iso(160))
        kw.update(changes)
        return f.token(**kw)

    def fingerprint():
        if not config.exists():
            return None
        return (config.stat().st_ino, config.read_bytes())

    def deny(token, body=BODY):
        before = fingerprint()
        status, data = f.request(token, body)
        assert status == 403 and "result" not in data, case
        assert fingerprint() == before and path.read_bytes() == original
        assert not list(root.glob(".policy-*"))

    def start():
        with (root/"run.log").open("ab") as log:
            f.sup = subprocess.Popen([bins/"excubitor-supervisor","--service-name=PolicyTest"],
                                     cwd=root,env=f.env,stdout=log,stderr=log)
        for _ in range(140):
            assert f.sup.poll() is None
            try:
                if f.request("",BODY)[0] == 403:
                    with closing(sqlite3.connect(f.db)) as db:
                        if db.execute("SELECT 1 FROM audit_log WHERE action='settings.access' LIMIT 1").fetchone():
                            return
            except OSError:
                pass
            time.sleep(.1)
        raise RuntimeError("missing management route")

    try:
        start()
        if case not in ("managed","empty"):
            deny(grant())
            print("PASS policy refused",case)
            return
        if case == "managed":
            deny("")
            deny(grant(ACTION))
            deny(grant(),REQUEST)
            deny(grant(),dict(BODY,policy={}))
            deny(grant(),dict(BODY,service="cernere"))
            deny(grant(),dict(BODY,restart=True))
            for kw in [dict(sub="dots"),dict(sub="concordia"),dict(sub="ai"),dict(kid="new"),
                       dict(site="other"),dict(service="other"),dict(scope="settings:write"),
                       dict(kind="service"),dict(jti="revoked"),dict(name="OTHER"),dict(value="solo"),
                       dict(exp=iso(-2)),dict(iat=iso(30)),dict(exp=iso(400)),dict(aud="another")]:
                deny(grant(**kw))
            fake = dict(key,public_key=b64(other.public_key().public_bytes_raw()))
            for bad in [dict(keys=[fake]),dict(keys=[key,fake]),dict(keys=[]),dict(revoked=None),dict(revoked=[""]),
                        dict(validUntil=iso(-1)),dict(validUntil=iso(500)),dict(extra=True)]:
                snap = dict(keys=[key],revoked=[],validUntil=iso(100))
                snap.update(bad)
                deny(grant(runtimeIssuer=snap))
            old = f.authority
            f.authority = other
            deny(grant())
            deny(grant(runtimeIssuer=dict(keys=[fake],revoked=[],validUntil=iso(100))))
            f.authority = old
            held = os.open(root,os.O_DIRECTORY)
            blocked = grant()
            try:
                fcntl.flock(held,fcntl.LOCK_EX)
                deny(blocked)
            finally:
                os.close(held)
            deny(blocked)
        token = grant()
        with ThreadPoolExecutor(2) as pool:
            results = list(pool.map(lambda _: f.request(token,BODY),range(2)))
        assert sorted(s for s,_ in results)==[200,403],case
        assert next(d for s,d in results if s==200)==dict(status=200,result={"authorized":True})
        assert stat.S_IMODE(config.stat().st_mode)==0o600 and path.read_bytes()==original
        assert f.secret.encode() not in config.read_bytes() and not list(root.glob(".policy-*"))
        saved = decrypt(config,secret)
        assert saved["settingsSite"]=="lab"
        assert saved["settingsPolicy"][SERVICE]==dict(subjects={"owner":["vault:manage"]},
            allow={"owner":{ACTION:[MODE]}}, public={}, secrets=[])
        issuer = saved["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]
        assert issuer["keys"]==[key] and issuer["purpose"]==ACTION and issuer["revoked"]==["revoked"]
        if case=="managed":
            assert saved["serviceRuntimeConfigs"]["cernere"]==f.config["serviceRuntimeConfigs"]["cernere"]
            assert saved["settingsPolicy"]["other"]==f.config["settingsPolicy"]["other"]
            assert saved["unknown"]==f.config["unknown"]
        if case=="managed":
            # Losing a previously authorized configuration is not a new installation.
            config.rename(root/"isolated.enc")
            deny(grant())
            (root/"isolated.enc").rename(config)
        deny(token)
        deny(grant(ACTION,jti="revoked"),REQUEST)
        deny(grant(ACTION),dict(service=SERVICE,op="describe"))
        deny(grant(ACTION,sub="dots"),REQUEST)
        deny(grant(ACTION,kid="other"),REQUEST)
        deny(grant(iat=iso(-15)))
        deny(grant(runtimeIssuer=dict(keys=[key],validUntil=iso(171),revoked=[])))
        fresh = dict(keys=[key],validUntil=iso(175),revoked=["revoked","newly-revoked"])
        assert f.request(grant(runtimeIssuer=fresh),BODY)[0]==200
        deny(grant(ACTION,jti="newly-revoked"),REQUEST)
        before=fingerprint()
        assert f.request(grant(ACTION),REQUEST)==(200,dict(status=200,result=dict(saved=True,bound=True)))
        assert fingerprint()==before
        doc=json.loads(path.read_bytes())
        assert doc["bindings"]=={"cernere":["KEEP"],SERVICE:[MODE]} and doc["source_peer_id"]=="hq"
        status=subprocess.run([bins/"excubitorctl","service",SERVICE,"status","--json"], env=f.env,
                              cwd=root,capture_output=True,check=True,timeout=10)
        assert json.loads(status.stdout)["payload"]["state"]=="stopped"
        with closing(sqlite3.connect(f.db)) as db:
            data=[json.loads(r[0]) for r in db.execute(
                "SELECT payload FROM audit_log WHERE action='settings.access' AND actor='owner'")]
            assert sum(x["operation"]==APPROVE and x["outcome"]=="ok" for x in data)==2
        f.verify()
        print("PASS policy",case,"single winner, encrypted preservation, scoped refresh, distinct bind, audit, stopped")
    finally:
        f.close()


if __name__=="__main__":
    os.umask(0o077)
    for mode in ("managed","empty","no-pin","site","issuer","existing","insecure"):
        with tempfile.TemporaryDirectory(prefix="policy-") as d:
            exercise(Path(d),Path(sys.argv[1]).resolve(),mode)
