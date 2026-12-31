"""Start the packaged Linux supervisor with disposable roots. Never use a host configuration."""
import base64
import fcntl
import hashlib
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import sqlite3
import stat
import subprocess
import sys
import tempfile
import time

from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from settings_package import Fixture, b64, old_entrance_shut


def start(f, accepted):
    resume=(f.root/"data/local-control-state.json").exists()
    with (f.root/"run.log").open("ab") as log:
        f.sup = subprocess.Popen([f.bins/"excubitor-supervisor","--service-name=KeysTest"],
                                 cwd=f.root,env=f.env,stdout=log,stderr=log)
    try:
        if not accepted:
            assert f.sup.wait(timeout=12) == 1
            assert not (f.root/"ctl.sock").exists()
            return
        for _ in range(160):
            assert f.sup.poll() is None, "supervisor exited"
            if resume and (f.root/"ctl.sock").is_socket():
                subprocess.run([f.bins/"excubitorctl","excubitor","start"],env=f.env,cwd=f.root,
                               timeout=20,capture_output=True,check=True)
                resume=False
            c = HTTPConnection("127.0.0.1",f.port,timeout=2)
            try:
                c.request("GET","/health")
                response=c.getresponse()
                if response.status==200 and json.loads(response.read()).get("native_ready"):
                    old_entrance_shut(f.port)
                    return
            except OSError:
                pass
            finally:
                c.close()
            time.sleep(.1)
        raise AssertionError("no native readiness")
    finally:
        if f.sup.poll() is None:
            f.close()


def fixture(root, bins):
    f=Fixture(root,bins)
    f.env.pop("EXCUBITOR_MASTER_KEY")
    f.env.pop("EXCUBITOR_SETTINGS")
    for path in ["config.enc","vault/vault.key","vault/vault.json"]:
        (root/path).unlink()
    return f


def read_key(path):
    assert stat.S_IMODE(path.stat().st_mode)==0o600
    value=path.read_bytes()
    assert len(base64.b64decode(value,validate=True))==32
    return value


def private(path,data):
    path.write_bytes(data)
    path.chmod(0o600)


def check_fresh(root,bins):
    f=fixture(root,bins)
    master=root/"home/.config/Excubitor/master.key"
    vault=root/"vault/vault.key"
    doc=root/"vault/vault.json"
    config=root/"config.enc"
    start(f,True)
    a,b=read_key(master),read_key(vault)
    assert a!=b and not doc.exists() and not config.exists()
    assert not list(root.rglob(".key-*"))
    f.env["EXCUBITOR_MASTER_KEY"]=a.decode()
    f.save_config()
    del f.env["EXCUBITOR_MASTER_KEY"]
    iv=os.urandom(12)
    data=AESGCM(base64.b64decode(b)).encrypt(iv,f.secret.encode(),b"DEMO_KEY")
    sealed=dict(iv=b64(iv),ct=b64(data[:-16]),tag=b64(data[-16:]))
    doc.write_text(json.dumps(dict(version=1,entries={"DEMO_KEY":dict(sealed=sealed,updated_at=1)},
                                   bindings={"demo":["DEMO_KEY"]})))
    original={p:(p.read_bytes(),p.stat().st_ino) for p in [master,vault,doc,config]}
    start(f,True)
    assert all(p.read_bytes()==v and p.stat().st_ino==i for p,(v,i) in original.items())
    for key in [master,vault]:
        material=key.read_bytes()
        key.unlink()
        start(f,False)
        assert not key.exists()
        key.with_name(key.name+".initialized").unlink()
        start(f,False)
        assert not key.exists()
        for bad in [b"",b"invalid",base64.b64encode(os.urandom(32))]:
            private(key,bad)
            start(f,False)
            assert key.read_bytes()==bad
        private(key,material)
    assert all(p.read_bytes()==original[p][0] for p in [doc,config])
    logs=(root/"run.log").read_bytes()+b"".join(p.read_bytes() for p in root.rglob("*.log"))
    assert not any(value in logs for value in [a,b,f.secret.encode(),b"v4.public."])
    print("PASS independent initial 0600 keys, reuse with sealed stores, missing/corrupt/wrong keys fail closed")


def check_external(root,bins):
    f=Fixture(root,bins)
    master=root/"external/master.key"
    master.parent.mkdir()
    f.env["EXCUBITOR_MASTER_KEY_DIR"]=str(master.parent)
    before=read_key(root/"vault/vault.key")
    start(f,True)
    assert not master.exists() and before==read_key(root/"vault/vault.key")
    private(master,base64.b64encode(os.urandom(32)))
    old=master.read_bytes()
    start(f,True)
    assert master.read_bytes()==old and not list(master.parent.glob("*.initialized"))
    f.env["EXCUBITOR_MASTER_KEY"]="wrong"
    start(f,False)
    assert master.read_bytes()==old
    print("PASS external master takes priority, no overwrite or fallback on authentication failure")


def check_guard(root,bins):
    f=fixture(root,bins)
    vault=root/"vault/vault.key"
    master=root/"vault/master.key"
    f.env["EXCUBITOR_MASTER_KEY_DIR"]=str(vault.parent)
    outside=root/"outside"
    vault.symlink_to(outside)
    start(f,False)
    assert not outside.exists() and not master.exists()
    vault.unlink()
    lock=os.open(vault.parent,os.O_DIRECTORY)
    try:
        fcntl.flock(lock,fcntl.LOCK_EX)
        start(f,False)
        assert not master.exists() and not vault.exists()
    finally:
        os.close(lock)
    projects=root/"vault/vault-projects"
    projects.mkdir()
    start(f,False)
    assert not master.exists() and not vault.exists()
    projects.rmdir()
    with sqlite3.connect(f.db) as db:
        db.execute("INSERT INTO remote_peers(id,name,base_url,token) VALUES('test','test','https://example.invalid',?)",
                   (json.dumps(dict(v=1,salt="invalid",data="invalid")),))
    start(f,False)
    assert not master.exists() and not vault.exists()
    print("PASS symlink, Vault lock, project and peer protection, no partial key issuance")
    # Only the synthetic store below is modified by the fixture.
    private(master,base64.b64encode(os.urandom(32)))
    start(f,False)
    assert not vault.exists()
    salt,nonce=os.urandom(16),os.urandom(12)
    derived=hashlib.scrypt(master.read_bytes(),salt=salt,n=16384,r=8,p=1,dklen=32)
    enc=AESGCM(derived).encrypt(nonce,json.dumps(f.secret).encode(),None)
    blob=json.dumps(dict(v=1,salt=b64(salt),iv=b64(nonce),data=b64(enc[:-16]),tag=b64(enc[-16:])))
    with sqlite3.connect(f.db) as db:
        db.execute("UPDATE remote_peers SET token=?, cf_access_secret=? WHERE id='test'",("legacy",blob))
    start(f,True)
    assert read_key(vault)!=read_key(master)
    with sqlite3.connect(f.db) as db:
        assert db.execute("SELECT token,cf_access_secret FROM remote_peers WHERE id='test'").fetchone()==("legacy",blob)
    private(master,base64.b64encode(os.urandom(32)))
    start(f,False)
    assert f.secret.encode() not in (root/"run.log").read_bytes()
    print("PASS encrypted peer verified, wrong master refused, legacy peer unchanged")


if __name__=="__main__":
    for check in (check_fresh,check_external,check_guard):
        with tempfile.TemporaryDirectory(prefix="ex-keys-") as folder:
            check(Path(folder),Path(sys.argv[1]).resolve())
