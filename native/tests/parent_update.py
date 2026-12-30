"""Signed package acceptance in a private tree, with no production service or keys."""
import hashlib
from http.client import HTTPConnection
import io
import json
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import time

CC_SHA="3856e121fd534fa9c266f46733d6dd7b144998a50d36c6e1a2162866d591ca9f"
CC_REV="95a087c3967be818cf59893408f4618757ab8fb9"
def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1",0))
        return s.getsockname()[1]

def run(root,bin,probe,official):
    old="1"*40
    arch="arm64" if probe.read_bytes()[18]==183 else "x64"
    parent=root/"parent"
    inbox=parent/"incoming"
    active=parent/"current"
    releases=parent/"releases"
    current=releases/old
    for d in ["home","vault","data","ars/demo","parent/incoming","parent/releases/"+old]:
        (root/d).mkdir(parents=True)
    parent.chmod(0o700)
    active.symlink_to("releases/"+old)
    shutil.copy(probe,current/"concordia")
    (current/"package.json").write_text(json.dumps({"version":old}))
    backend,p=port(),port()
    while p==backend: p=port()
    env=dict(PATH=str(bin),HOME=str(root/"home"),XDG_RUNTIME_DIR=str(root),EXCUBITOR_PORT=str(backend),
             EXCUBITOR_ARS_ROOT=str(root/"ars"),EXCUBITOR_TRUSTED_FRAGMENT_REPOS=str(root/"ars/demo"),
             EXCUBITOR_CONTROL_ENDPOINT=str(root/"ctl.sock"),EXCUBITOR_VAULT_DIR=str(root/"vault"),
             EXCUBITOR_PARENT_UPDATE_ROOT=str(parent),EXCUBITOR_MASTER_KEY=secrets.token_hex(32))
    subprocess.run([probe,"--prepare-test-vault"],cwd=root/"vault",check=True,timeout=10)
    (root/"excubitor.config.yaml").write_text("{}\n")
    (root/"ars/demo/excubitor.catalog.yaml").write_text(f"""services:
  - code: concordia
    name: Concordia
    runtime: native
    cwd: {active}
    exec: {active}/concordia
    autostart: false
    restart_policy: "no"
    required_env: [CONCORDIA_SECRET_KEY]
    env:
      CONCORDIA_MODE: "org"
      CONCORDIA_HOST: "127.0.0.1"
      CONCORDIA_PORT: "{p}"
      CONCORDIA_DB_CREATE: "1"
      CONCORDIA_DB_PATH: "{root}/lab.sqlite"
      CONCORDIA_EXCUBITOR_URL: "http://127.0.0.1:{port()}"
      CONCORDIA_MEMORIA_URL: "http://127.0.0.1:{port()}"
      CONCORDIA_WEB_DIST: "{active}/web"
  - code: demo
    name: Unrelated
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["240"]
    autostart: false
    restart_policy: "no"
""")
    key=root/"test.pem"
    def openssl(*args):
        subprocess.run(["openssl",*args],check=True,timeout=5,capture_output=True)
    openssl("genpkey","-algorithm","Ed25519","-out",key)
    openssl("pkey","-in",key,"-pubout","-out",parent/"publisher.pem")
    def ctl(*args):
        result=subprocess.run([bin/"excubitorctl",*args,"--json"],env=env,cwd=root,timeout=30,capture_output=True)
        if result.returncode: raise RuntimeError((args,result.stdout[:300]))
        return json.loads(result.stdout)["payload"]
    def health():
        conn=HTTPConnection("127.0.0.1",p,timeout=2)
        try:
            conn.request("GET","/v1/health")
            data=json.loads(conn.getresponse().read())
            assert data["service"]=="concordia" and data["ok"] and data["mode"]=="org" and data["runtime"]=="native"
            return data["version"]
        finally: conn.close()
    def wait_health(rev):
        for _ in range(80):
            try:
                if health()==rev: return
            except OSError: pass
            time.sleep(.1)
        raise AssertionError("health timeout")
    def signed(doc):
        (inbox/"order.json").write_text(json.dumps(doc,separators=(",",":")))
        openssl("pkeyutl","-sign","-rawin","-inkey",key,"-in",inbox/"order.json","-out",inbox/"order.sig")
    def prepare(target,previous,bad=False,real=False,traversal=False):
        file=inbox/"concordia.tar.gz"
        if real:
            shutil.copy(official/file.name,file)
            assert arch=="arm64" and target==CC_REV and hashlib.sha256(file.read_bytes()).hexdigest()==CC_SHA
            manifest=json.loads((official/"MANIFEST.json").read_bytes())
        else:
            with tarfile.open(file,"w:gz") as tar:
                for name in ["concordia","concordia-cli","concordia-mcp","concordia-management-mcp","liblorica_contracts.so.0"]:
                    tar.add(probe,arcname=name)
                for name in ["web/index.html"]+(["web/bad"] if bad else [])+(["web/../../outside"] if traversal else []):
                    h=tarfile.TarInfo(name)
                    h.size=1
                    tar.addfile(h,io.BytesIO(b"x"))
            manifest=dict(service="concordia",revision=target,platform="linux",arch=arch,web=True,sha256=hashlib.sha256(file.read_bytes()).hexdigest())
        (inbox/"MANIFEST.json").write_text(json.dumps(manifest))
        doc=dict(action="parent.update.v1",host="local-test",service="concordia",platform="linux",arch=arch,
                 revision=target,sha256=manifest["sha256"],id=secrets.token_hex(16),expires=int(time.time())+120)
        doc["from"]=previous
        signed(doc)
        (parent/"parent.json").write_text(json.dumps(dict(doc,port=p)))
        return doc
    def update(error=None,command="apply"):
        r=subprocess.run([bin/"excubitorctl","parent-update",command],env=env,cwd=root,timeout=70,capture_output=True,text=True)
        if error is None:
            assert r.returncode==0,(r.stdout,r.stderr)
        else:
            assert r.returncode!=0 and error in r.stderr,(error,r.stdout,r.stderr)
        return r.stdout
    supervisor=subprocess.Popen([bin/"excubitor-supervisor","--service-name=ParentTest"],env=env,cwd=root)
    try:
        for _ in range(350):
            if (root/"ctl.sock").is_socket(): break
            assert supervisor.poll() is None
            time.sleep(.1)
        ctl("service","demo","start")
        other=ctl("service","demo","status")["pid"]
        ctl("service","concordia","start")
        wait_health(old)
        original=ctl("service","concordia","status")["pid"]
        doc=prepare("2"*40,old)
        for change,error in [({"service":"demo"},"target"),({"host":"other"},"target"),({"action":"service.start"},"target"),
                             ({"arch":"other"},"target"),({"expires":0},"expired"),({"sha256":"0"*64},"pin"),({"from":"0"*40},"pin")]:
            signed(dict(doc,**change))
            update(error)
        signed(doc)
        (inbox/"order.sig").write_bytes(bytes(64))
        update("signature")
        signed(doc)
        (inbox/"concordia.tar.gz").write_bytes(b"corrupt")
        update("digest")
        prepare("2"*40,old,traversal=True)
        update("traversal")
        assert health()==old and ctl("service","concordia","status")["pid"]==original
        bad=prepare("3"*40,old,bad=True)
        assert "rolled-back" in update("after-health")
        assert health()==old and active.resolve()==current
        update("replayed")
        # Recover a persisted interrupted switch, including the no-process interval.
        ctl("service","concordia","stop")
        pending=dict(bad,id=secrets.token_hex(16))
        (parent/"pending").write_text(json.dumps(pending))
        active.unlink()
        active.symlink_to("releases/"+bad["revision"])
        update("recovery-required")
        assert "rolled-back" in update(command="recover")
        assert health()==old
        next_rev=CC_REV if official else "4"*40
        prepare(next_rev,old,real=bool(official))
        assert "updated" in update()
        assert health()==next_rev and active.resolve()==releases/next_rev
        update("replayed")
        assert ctl("service","demo","status")["pid"]==other
        print("parent update passed",arch,old,"->",next_rev,"signed, pinned, denied, rollback, recover, replay, unaffected neighbor",flush=True)
    finally:
        for target in [("service","concordia"),("service","demo"),("excubitor",)]:
            try: ctl(*target,"stop")
            except Exception: pass
        supervisor.terminate()
        supervisor.wait(timeout=25)

if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="ex-parent-") as directory:
        run(Path(directory).resolve(),Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),
            Path(sys.argv[3]).resolve() if len(sys.argv)>3 else None)
