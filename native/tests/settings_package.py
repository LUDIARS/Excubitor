"""Linux isolated test, Python cryptography and optional Playwright for the UI."""
import base64
import datetime
import hashlib
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import secrets
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM


def iso(offset=0):
    return (datetime.datetime.now(datetime.timezone.utc)+datetime.timedelta(seconds=offset)).isoformat(timespec="milliseconds").replace("+00:00","Z")


def b64(data):
    return base64.b64encode(data).decode()


def old_entrance_shut(port):
    """The pages without a sign-in answer nothing on Linux, with EXCUBITOR_SETTINGS=1 or without it."""
    for method,path,body in [("PUT","/api/v1/vault/entries/A",'{"value":"x"}'),("GET","/api/v1/vault",None),
                             ("GET","/api/v1/config",None),("PUT","/api/v1/config/domain-root",'{"domainRoot":"example.invalid"}')]:
        c=HTTPConnection("127.0.0.1",port,timeout=9)
        try:
            c.request(method,path,body,{"Content-Type":"application/json"} if body else {})
            status=c.getresponse().status
            # 403 is the restricted mode, which lets in nothing but what it names.
            assert status in (403,501),(method,path,status)
        finally:
            c.close()


class Fixture:
    def __init__(self, root, bins):
        self.root, self.bins = root, bins
        for sub in ["home","data","vault","ars/demo"]:
            (root/sub).mkdir(parents=True)
        with socket.socket() as s:
            s.bind(("127.0.0.1",0))
            self.port=s.getsockname()[1]
        self.host=f"127.0.0.1:{self.port}"
        self.env=dict(PATH=str(bins),HOME=str(root/"home"),XDG_RUNTIME_DIR=str(root),
                      EXCUBITOR_PORT=str(self.port),EXCUBITOR_ARS_ROOT=str(root/"ars"),
                      EXCUBITOR_TRUSTED_FRAGMENT_REPOS=str(root/"ars/demo"),
                      EXCUBITOR_CONFIG_PATH=str(root/"config.enc"),EXCUBITOR_MASTER_KEY=secrets.token_hex(32),
                      EXCUBITOR_CONTROL_ENDPOINT=str(root/"ctl.sock"),EXCUBITOR_VAULT_DIR=str(root/"vault"),
                      EXCUBITOR_SETTINGS="1")
        (root/"excubitor.config.yaml").write_text("{}\n")
        (root/"ars/demo/excubitor.catalog.yaml").write_text(f"""services:
  - code: demo
    name: Demo
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    required_env: [DATABASE_URL, APP_ENV, PUBLIC_URL, WEBAUTHN_RP_ID, SAMPLE_HOST, SAMPLE_DATA_DIR]
    env: {{DISPLAY_LABEL: default, APP_ENV: production, PUBLIC_URL: 'https://demo.example.invalid', SAMPLE_HOST: 127.0.0.1, SAMPLE_DATA_DIR: 'C:\\Sample Data\\web'}}
    autostart: false
    restart_policy: "no"
""")
        self.authority=Ed25519PrivateKey.generate()
        self.config={"settingsSite":"lab","settingsPolicy":{"demo":{
            "subjects":{"owner":["vault:manage"],"concordia":["settings:write"],"dots":["settings:read","settings:write"]},
            "allow":{"owner":{"describe":True,"set-secret":["DATABASE_URL","WEBAUTHN_RP_ID"],"set-public":["APP_ENV"]},
                     "concordia":{"set-public":["DISPLAY_LABEL"]},
                     "dots":{"mcp-status":True,"mcp-write":["DISPLAY_LABEL"]}},
            "public":{"DISPLAY_LABEL":["demo label","second"],"APP_ENV":["production","staging","test","invalid"],"PUBLIC_URL":["https://demo.example.invalid"],
                      "WEBAUTHN_RP_ID":["test"],"RELAY_TOKEN":["test"],"DATABASE_URL":["test"]},
            "secrets":["DATABASE_URL","WEBAUTHN_RP_ID","RELAY_TOKEN"]}},
            "serviceRuntimeConfigs":{"excubitor":{"runtimeIssuer":{
                "validUntil":iso(295),"revoked":["revoked"],
                "keys":[{"kid":"test","public_key":b64(self.authority.public_key().public_bytes_raw())}]}}}}
        self.save_config()
        (root/"vault/vault.key").write_text(b64(os.urandom(32)))
        (root/"vault/vault.key").chmod(0o600)
        (root/"vault/vault.json").write_text('{"version":1,"entries":{},"bindings":{"demo":["DATABASE_URL","WEBAUTHN_RP_ID"]}}')
        self.db=root/"data/excubitor.sqlite"
        self.secret="VAULT-CANARY-"+secrets.token_hex(9)

    def save_config(self):
        salt,iv=os.urandom(16),os.urandom(12)
        key=hashlib.scrypt(self.env["EXCUBITOR_MASTER_KEY"].encode(),salt=salt,n=16384,r=8,p=1,dklen=32)
        ct=AESGCM(key).encrypt(iv,json.dumps(self.config).encode(),None)
        (self.root/"config.enc").write_text(json.dumps(dict(v=1,salt=b64(salt),iv=b64(iv),data=b64(ct[:-16]),tag=b64(ct[-16:]))))

    def token(self,sub="owner",scope="vault:manage",name="DISPLAY_LABEL",value="demo label",**kw):
        claims=dict(iss="cernere",aud="excubitor",sub=sub,kind="settings",service="demo",scope=[scope],
                    iat=iso(-1),exp=iso(230),jti=secrets.token_hex(16),run="test",step="set",
                    key=name,valueSha256=hashlib.sha256(value.encode()).hexdigest())
        claims["site"]="lab"
        claims["action"]=("mcp-status" if scope=="settings:read" else "mcp-write") if sub=="dots" else "set-public"
        claims.update(kw)
        msg=json.dumps(claims,separators=(",",":")).encode()
        parts=[b"v4.public.",msg,b"",b""]
        pae=struct.pack("<Q",len(parts))+b"".join(struct.pack("<Q",len(p))+p for p in parts)
        return "v4.public."+base64.urlsafe_b64encode(msg+self.authority.sign(pae)).decode().rstrip("=")

    def request(self,grant,body,path="/api/v1/settings",headers=None):
        c=HTTPConnection("127.0.0.1",self.port,timeout=9)
        h={"Content-Type":"application/json","Accept":"application/json, text/event-stream"}
        if grant:
            h["Authorization"]="Bearer "+grant
        h.update(headers or {})
        try:
            c.request("POST",path,json.dumps(body),h)
            r=c.getresponse()
            data=r.read()
            assert self.secret.encode() not in data and b"v4.public." not in data
            return r.status,json.loads(data or b"{}")
        finally:
            c.close()

    def ctl(self,action):
        p=subprocess.run([self.bins/"excubitorctl","service","demo",action,"--json"],env=self.env,cwd=self.root,
                         capture_output=True,timeout=20)
        assert self.secret.encode() not in p.stdout+p.stderr
        return json.loads(p.stdout)

    def start(self):
        with (self.root/"run.log").open("ab") as log:
            self.sup=subprocess.Popen([self.bins/"excubitor-supervisor","--service-name=SettingsTest"],
                                     cwd=self.root,env=self.env,stdout=log,stderr=log)
        for _ in range(160):
            try:
                if self.request("",dict(op="describe",service="demo"))[0]==403:
                    status=subprocess.run([self.bins/"excubitorctl","excubitor","status","--json"],
                        cwd=self.root,env=self.env,timeout=5,capture_output=True)
                    # The supervisor finishes catalog recovery after the backend starts.
                    if status.returncode==0 and json.loads(status.stdout)["payload"].get("state")=="running":
                        if self.request(self.token(),dict(op="describe",service="demo"))[0]==200:
                            old_entrance_shut(self.port)
                            return
            except OSError:
                pass
            time.sleep(.1)
        raise RuntimeError("settings route unavailable")

    def close(self):
        try:
            self.ctl("stop")
            subprocess.run([self.bins/"excubitorctl","excubitor","stop"],env=self.env,cwd=self.root,
                           capture_output=True,timeout=15)
        finally:
            self.sup.terminate()
            self.sup.wait(timeout=20)

    def verify(self):
        with sqlite3.connect(self.db) as db:
            rows=db.execute("SELECT actor,payload FROM audit_log WHERE action='settings.access'").fetchall()
            assert any(json.loads(p)["outcome"]=="denied" for _,p in rows)
            assert any(json.loads(p)["outcome"]=="ok" for _,p in rows)
        for folder in ["vault","data","run.log"]:
            path=self.root/folder
            for f in ([path] if path.is_file() else path.rglob("*")):
                if not f.is_file(): continue
                data=f.read_bytes()
                assert self.secret.encode() not in data and b"v4.public." not in data,f.name


def browser(f,folder):
    from playwright.sync_api import sync_playwright
    with sync_playwright() as p:
        b=p.chromium.launch(executable_path="/usr/bin/chromium",headless=True)
        page=b.new_page(viewport={"width":1100,"height":1030})
        page.set_default_timeout(6000)
        page.goto("http://"+f.host+"/ui/vault")
        page.fill("#service","demo")
        page.fill("#grant",f.token())
        page.click("#open button")
        page.wait_for_selector(".kv")
        assert "不足 2 件" in page.inner_text("#notice")
        page.screenshot(path=str(folder/"settings-before.png"),full_page=True)
        for name,value in [("DATABASE_URL",f.secret),("WEBAUTHN_RP_ID","demo.example.invalid")]:
            page.fill("#filter",name)
            assert page.locator(".kv").count()==1
            assert page.locator(".kv input").get_attribute("type")=="password"
            page.fill(".kv input",value)
            page.click(".kv button")
            page.locator("#notice").filter(has_text=name+" を保存").wait_for()
            assert f.secret not in page.content()
        page.fill("#filter","")
        assert "不足 0 件" in page.inner_text("#notice")
        page.set_viewport_size({"width":390,"height":844})
        assert page.evaluate("document.documentElement.scrollWidth<=innerWidth")
        page.screenshot(path=str(folder/"settings-mobile.png"),full_page=True)
        page.on("dialog",lambda dialog:dialog.accept())
        page.fill("#filter","APP_ENV")
        page.fill(".kv input","invalid")
        page.click(".kv button")
        page.locator("#notice").filter(has_text="保存結果を確認できません").wait_for()
        assert page.input_value(".kv input")==""
        page.screenshot(path=str(folder/"settings-denied.png"),full_page=True)
        page.click("#close")
        b.close()


def exercise(f,folder):
    owner=f.token()
    describe=dict(op="describe",service="demo")
    status,out=f.request(owner,describe)
    assert status==200,(status,list(out))
    assert len(out["result"]["fields"])==7
    # The catalog's public value satisfies the start, so it is not missing; nothing new becomes writable.
    sample=next(x for x in out["result"]["fields"] if x["name"]=="SAMPLE_HOST")
    assert sample["effective"] is True and sample["source"]=="catalog" and sample["editable"] is False
    assert sorted(out["result"]["missing"])==["DATABASE_URL","WEBAUTHN_RP_ID"]
    for op in ["set-public","set-secret"]:
        assert f.request(owner,dict(service="demo",op=op,name="SAMPLE_HOST",value="127.0.0.2",**({"revision":0} if op=="set-secret" else {})))[0]==403
    assert f.ctl("start")["startup_stage"]=="env-missing"
    if folder:
        browser(f,folder)
    else:
        for name,value in [("DATABASE_URL",f.secret),("WEBAUTHN_RP_ID","demo.example.invalid")]:
            assert f.request(owner,dict(service="demo",op="set-secret",name=name,value=value,revision=0))[0]==200
    stale=dict(service="demo",op="set-secret",name="DATABASE_URL",value="bad",revision=0)
    assert f.request(owner,stale)[0]==403
    cc=lambda **kw:f.token("concordia","settings:write",**kw)
    assert f.request(cc(),stale)[0]==403
    assert f.request(cc(),describe)[0]==403
    public=dict(op="set-public",service="demo",name="DISPLAY_LABEL",value="demo label")
    for grant in ["",cc(jti="revoked"),cc(service="other"),cc(exp=iso(-10)),cc(exp=iso(900)),
                  cc(site="other"),cc(site="*"),cc(action="restart"),cc(aud="other"),cc(value="test"),f.token("concordia","service:control"),cc(step="")]:
        assert f.request(grant,public)[0]==403
    for key,value in [("WEBAUTHN_RP_ID","test"),("DATABASE_URL","test"),("RELAY_TOKEN","test"),
                      ("APP_ENV","invalid"),("PUBLIC_URL","https://user:password@example.invalid")]:
        assert f.request(cc(name=key,value=value),dict(public,name=key,value=value))[0]==403
    assert f.request(cc(),public,headers={"Origin":"https://example.invalid"})[0]==403
    assert f.request(cc(),public,headers={"X-Forwarded-For":"127.0.0.1"})[0]==403
    once=cc()
    assert f.request(once,public)[0]==200
    assert f.request(once,public)[0]==403
    def label():
        fields=f.request(owner,describe)[1]["result"]["fields"]
        return next(x for x in fields if x["name"]=="DISPLAY_LABEL")
    saved=label()
    assert saved["registered"] and saved["effective"] and saved["bound"] and not saved["applied"]
    assert f.ctl("start")["ok"]
    assert label()["applied"] is True
    pid=f.ctl("status")["payload"]["pid"]
    child=Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
    assert b"DISPLAY_LABEL=demo label" in child and b"APP_ENV=production" in child and b"DATABASE_URL="+f.secret.encode() in child
    assert b"PUBLIC_URL=https://demo.example.invalid" in child and b"SAMPLE_HOST=127.0.0.1" in child
    assert b"SAMPLE_DATA_DIR=C:\\Sample Data\\web" in child
    p=subprocess.run([f.bins/"excubitorctl","settings","set-public","--stdin"],env=f.env,cwd=f.root,
                     input=json.dumps(dict(service="demo",name="DISPLAY_LABEL",value="second",token=cc(value="second"))).encode(),
                     capture_output=True,timeout=10)
    assert p.returncode==0 and b"v4.public." not in p.stdout+p.stderr
    assert label()["applied"] is False
    assert f.ctl("status")["payload"]["pid"]==pid
    assert f.ctl("stop")["ok"]
    print("PASS site/service/action, label saved, bound, applied, update pending with PID unchanged")
    print("PASS typed settings, owner-only Vault, Cc, authorization, replay, CLI, child environment")


if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="ex-settings-") as folder:
        f=Fixture(Path(folder),Path(sys.argv[1]).resolve())
        try:
            f.start()
            exercise(f,Path(sys.argv[2]) if len(sys.argv)>2 else None)
        finally:
            f.close()
        f.verify()
        print("PASS audit, no plaintext")
