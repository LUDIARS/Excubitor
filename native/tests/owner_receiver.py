"""Isolated Linux browser test. Supply only a disposable build of Cr #217, never a live endpoint."""
import base64
from contextlib import closing
import datetime
import hashlib
from http.client import HTTPSConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import Path
import secrets
import select
import socket
import socketserver
import sqlite3
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from playwright.sync_api import sync_playwright
from concordia_policy import Fixture, ACTION, APPROVE, SERVICE, MODE, PIN, iso

PORT=24567
HOST=f"127.0.0.1:{PORT}"
OWNER="https://"+HOST
RP="cr.localhost"
PAGE="/settings/concordia-approval"
ORG=hashlib.sha256(b"org").hexdigest()
USER=dict(id="synthetic",name="Owner",email=None,role="admin")
PEM=serialization.Encoding.PEM


def issue(folder,name,issuer=None):
    key=ec.generate_private_key(ec.SECP256R1())
    subject=x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME,name)])
    now=datetime.datetime.now(datetime.timezone.utc)
    builder=(x509.CertificateBuilder().subject_name(subject).public_key(key.public_key())
        .issuer_name(issuer[0].subject if issuer else subject).serial_number(x509.random_serial_number())
        .not_valid_before(now-datetime.timedelta(minutes=5)).not_valid_after(now+datetime.timedelta(hours=1))
        .add_extension(x509.BasicConstraints(ca=not issuer,path_length=None),True))
    if issuer:
        kind=x509.ExtendedKeyUsageOID.CLIENT_AUTH if name in ("owner","other") else x509.ExtendedKeyUsageOID.SERVER_AUTH
        builder=builder.add_extension(x509.ExtendedKeyUsage([kind]),False)
        if name in ("server","cr"):
            builder=builder.add_extension(x509.SubjectAlternativeName([
                x509.IPAddress(ipaddress.ip_address("127.0.0.1")) if name=="server" else x509.DNSName(RP)]),False)
    cert=builder.sign(issuer[1] if issuer else key,hashes.SHA256())
    (folder/(name+".pem")).write_bytes(cert.public_bytes(PEM))
    (folder/(name+".key")).write_bytes(key.private_bytes(PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
    return cert,key


class Pipe(socketserver.BaseRequestHandler):
    # Simulate a pre-approved opaque local byte stream. No HTTP processing or TLS termination.
    def handle(self):
        with socket.socket(socket.AF_UNIX) as upstream:
            try:
                upstream.connect(self.server.target)
                while True:
                    ready,_,_=select.select([upstream,self.request],[],[],15)
                    if not ready:return
                    for src in ready:
                        data=src.recv(16384)
                        if not data:return
                        (self.request if src is upstream else upstream).sendall(data)
            except OSError:return


class Tunnel(socketserver.ThreadingTCPServer):
    allow_reuse_address=True
    daemon_threads=True


def serve(server):
    threading.Thread(target=server.serve_forever,daemon=True).start()


def grant(f,op,**extra):
    kw=dict(service=SERVICE,name=MODE,value="org",action=op,kid="test",exp=iso(115))
    kw.update(extra)
    if op==APPROVE:
        kw["runtimeIssuer"]=dict(keys=[f.public],revoked=["revoked"],validUntil=kw["exp"])
    return f.token(**kw)


def exchange(root,token,op,flow,origin=OWNER,who="owner",site="lab",target="/approval",extra=None):
    ctx=ssl.create_default_context(cafile=str(root/"client-ca.pem"))
    if who:ctx.load_cert_chain(root/(who+".pem"),root/(who+".key"))
    conn=HTTPSConnection("127.0.0.1",PORT,context=ctx,timeout=9)
    headers={"Origin":origin,"Sec-Fetch-Site":"same-origin","Sec-Fetch-Mode":"same-origin",
             "Sec-Fetch-Dest":"empty","Content-Type":"application/json","Authorization":"Bearer "+token}
    headers.update(extra or {})
    body=json.dumps(dict(op=op,site=site,flow=flow,id=str(uuid.uuid4())),separators=(",",":"))
    try:
        conn.request("POST",target,body,headers)
        result=conn.getresponse()
        assert result.getheader("Cache-Control")=="no-store"
        assert not result.getheader("Access-Control-Allow-Origin")
        assert b"v4.public." not in result.read()
        return result.status
    finally:conn.close()


def negatives(root,f):
    flow=str(uuid.uuid4())
    token=grant(f,APPROVE)
    for client in (None,"other"):
        try:exchange(root,token,APPROVE,flow,who=client)
        except (OSError,ConnectionError):pass
        else:raise AssertionError("unapproved peer")
    for bad in [dict(origin="https://foreign.invalid"),dict(origin="http://"+HOST),dict(site="wrong"),
                dict(target="/approval?target=demo"),dict(target="/api/v1/settings"),
                dict(extra={"Cookie":"a=b"}),dict(extra={"Forwarded":"for=loopback"}),
                dict(extra={"Host":"localhost"}),dict(extra={"Sec-Fetch-Site":"cross-site"})]:
        assert exchange(root,token,APPROVE,flow,**bad)==403
    assert exchange(root,token,"describe",flow)==403
    assert exchange(root,grant(f,ACTION),ACTION,flow)==403
    for bad in [dict(site="other"),dict(kid="other"),dict(sub="dots"),dict(sub="concordia"),
                dict(jti="revoked"),dict(service="other"),dict(exp=iso(-10)),dict(exp=iso(150)),
                dict(name="OTHER"),dict(value="different"),dict(scope="settings:write")]:
        assert exchange(root,grant(f,APPROVE,**bad),APPROVE,flow)==403
    assert exchange(root,grant(f,ACTION),APPROVE,flow)==403
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
    trusted=f.authority
    f.authority=Ed25519PrivateKey.generate()
    assert exchange(root,grant(f,APPROVE),APPROVE,flow)==403
    f.authority=trusted
    print("PASS mTLS owner only, origin, host, purpose, order, site, key, revocation, no describe or forwarding")


def fake_cr(folder,dist,f):
    # Real HTTPS and real WebAuthn assertion with the unmodified Cr frontend.
    # Disposable HTTP fixture for each API phase, not a production Cr session.
    class CrServer(ThreadingHTTPServer):
        failed=False
        def handle_error(self,request,client_address):
            if not isinstance(sys.exc_info()[1],(BrokenPipeError, ConnectionResetError)):
                self.failed=True

    class Cr(BaseHTTPRequestHandler):
        def log_message(self,*args):pass
        def reply(self,data,content="application/json"):
            if content=="application/json":data=json.dumps(data).encode()
            self.send_response(200)
            self.send_header("Content-Type",content)
            self.send_header("Content-Length",str(len(data)))
            self.send_header("Cache-Control","no-store")
            self.end_headers()
            self.wfile.write(data)
        def do_GET(self):
            if self.path==PAGE:return self.reply((dist/"index.html").read_bytes(),"text/html")
            if self.path=="/api/auth/me":return self.reply(USER)
            if self.path.startswith("/assets/") and self.path in assets:
                return self.reply(assets[self.path],"text/css" if self.path.endswith(".css") else "application/javascript")
            self.send_error(404)
        def do_POST(self):
            if self.path=="/api/auth/device/session":return self.reply(dict(accessToken=f.session))
            assert self.headers.get("Origin")==f.cr
            assert self.headers.get("Authorization")=="Bearer "+f.session
            prefix="/api/auth/action/concordia-"
            assert self.path.startswith(prefix)
            step,phase=self.path[len(prefix):].split("-")
            assert step in ("authorize","bind")
            op=step+"-concordia-mode"
            data=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if phase=="begin":
                assert data=={}
                f.challenge=secrets.token_urlsafe(32)
                f.ceremony=str(uuid.uuid4())
                f.target=dict(iss="cernere",aud="excubitor",kind="settings",sub="owner",scope=["vault:manage"],
                            service=SERVICE,site="lab",action=op,key=MODE,valueSha256=ORG)
                return self.reply(dict(ceremonyId=f.ceremony,target=f.target,options=dict(challenge=f.challenge,
                    rpId=RP,userVerification="required",timeout=16000,allowCredentials=[dict(type="public-key",id=f.credential)])))
            if phase=="finish":
                assert data["ceremonyId"]==f.ceremony and f.target["action"]==op
                f.ceremony=None
                result=data["response"]["response"]
                def raw(name):return base64.urlsafe_b64decode(result[name]+"===")
                client=raw("clientDataJSON")
                metadata=json.loads(client)
                assert metadata["type"]=="webauthn.get" and metadata["origin"]==f.cr and metadata["challenge"]==f.challenge
                auth=raw("authenticatorData")
                assert auth[:32]==hashlib.sha256(RP.encode()).digest() and auth[32]&5==5
                f.webauthn.public_key().verify(raw("signature"),auth+hashlib.sha256(client).digest(),ec.ECDSA(hashes.SHA256()))
                f.jti=str(uuid.uuid4())
                f.steps.append(step)
                if step=="authorize":f.expires=iso(115)
                claims=dict(f.target,jti=f.jti,iat=iso(),exp=f.expires,kid="test")
                if step=="authorize":
                    claims["runtimeIssuer"]=dict(keys=[f.public],revoked=["revoked"],validUntil=f.expires)
                payload=json.dumps(claims,separators=(",",":")).encode()
                parts=[b"v4.public.",payload,b"",b""]
                pae=struct.pack("<Q",4)+b"".join(struct.pack("<Q",len(p))+p for p in parts)
                signed="v4.public."+base64.urlsafe_b64encode(payload+f.authority.sign(pae)).decode().rstrip("=")
                return self.reply(dict(token=signed,expiresAt=f.expires,jti=f.jti))
            assert phase=="status" and data==dict(jti=f.jti)
            return self.reply(dict(jti=f.jti,active=f.active))
    assets={"/assets/"+p.name:p.read_bytes() for p in (dist/"assets").iterdir() if p.suffix in (".js",".css")}
    server=CrServer(("127.0.0.1",0),Cr)
    f.cr=f"https://{RP}:{server.server_port}"
    f.session=secrets.token_urlsafe(32)
    f.webauthn=ec.generate_private_key(ec.SECP256R1())
    f.credential=secrets.token_urlsafe(32)
    f.steps=[]
    ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(folder/"cr.pem",folder/"cr.key")
    server.socket=ctx.wrap_socket(server.socket,server_side=True)
    serve(server)
    return server


def browser(folder,f):
    os.environ["NO_PROXY"]=os.environ["no_proxy"]="cr.localhost,localhost,127.0.0.1"
    os.environ["NODE_OPTIONS"]="--dns-result-order=ipv4first"
    os.environ["NODE_EXTRA_CA_CERTS"]=str(folder/"client-ca.pem")
    with sync_playwright() as api:
        b=api.chromium.launch(executable_path="/usr/bin/chromium",headless=True,
            args=["--disable-background-networking","--disable-features=HttpsUpgrades"])
        ctx=b.new_context(client_certificates=[dict(origin=OWNER,certPath=folder/"owner.pem",keyPath=folder/"owner.key")])
        ctx.set_default_timeout(12000)
        ctx.add_init_script("""if(location.origin===%s){
          localStorage.setItem("user",JSON.stringify(%s));
          localStorage.setItem("cernere_session_kind","device");
        }"""%(json.dumps(f.cr),json.dumps(USER)))
        page=ctx.new_page()
        leaks=[]
        ctx.on("console",lambda m:leaks.append(1) if "v4.public." in m.text or f.session in m.text else None)
        ctx.on("request",lambda r:leaks.append(1) if "v4.public." in r.url+(r.post_data or "") or f.session in r.url else None)
        deliveries=[]
        def receipt(r):
            if r.method=="POST" and r.url==OWNER+"/approval":
                deliveries.append((r.post_data_json,r.headers["authorization"][7:]))
        ctx.on("request",receipt)
        for active in (False,True):
            f.active=active
            response=page.goto(OWNER+"/approval")
            assert response.status==200 and response.headers["cache-control"]=="no-store"
            with ctx.expect_event("response",predicate=lambda r:r.url==f.cr+"/api/auth/me"), page.expect_popup() as event:
                page.get_by_role("button").click()
            cr=event.value
            session=ctx.new_cdp_session(cr)
            session.send("WebAuthn.enable")
            aid=session.send("WebAuthn.addVirtualAuthenticator",dict(options=dict(protocol="ctap2",transport="internal",
                hasResidentKey=True,hasUserVerification=True,isUserVerified=True,automaticPresenceSimulation=True)))["authenticatorId"]
            private=f.webauthn.private_bytes(serialization.Encoding.DER,serialization.PrivateFormat.PKCS8,serialization.NoEncryption())
            session.send("WebAuthn.addCredential",dict(authenticatorId=aid,credential=dict(
                credentialId=base64.b64encode(base64.urlsafe_b64decode(f.credential+"===")).decode(),
                isResidentCredential=False,rpId=RP,privateKey=base64.b64encode(private).decode(),signCount=0)))
            cr.get_by_text("パスキーで初回設定を許可").click()
            if active:
                save=cr.get_by_text("パスキーで org を保存")
                save.wait_for()
                assert len(deliveries)==1
                assert exchange(folder,grant(f,ACTION,exp=f.expires),ACTION,str(uuid.uuid4()))==403
                path=folder.parent/"vault/vault.json"
                assert not path.exists() or MODE not in json.loads(path.read_text()).get("entries",{})
                save.click()
                cr.get_by_text("保存を確認しました。サービスは自動起動しません。").wait_for()
                page.get_by_text("保存を確認しました。親は起動しません。").wait_for()
            else:
                cr.get_by_text("手続きを停止しました。管理画面で現在の状態を確認してください。").wait_for()
                assert not f.config_path.exists() and not deliveries
            for current in [page,cr]:
                assert current.evaluate("""() => ![location.href,document.body.innerText,
                    JSON.stringify(localStorage),JSON.stringify(sessionStorage)].some(x=>x.includes("v4.public."))""")
            assert not leaks
            cr.close()
        b.close()
    assert f.steps==["authorize","authorize","bind"]
    assert [d["op"] for d,_ in deliveries]==[APPROVE,ACTION]
    assert deliveries[0][0]["flow"]==deliveries[1][0]["flow"]
    before=[p.read_bytes() for p in (f.config_path,folder.parent/"vault/vault.json")]
    for request,used in reversed(deliveries):
        assert exchange(folder,used,request["op"],request["flow"])==403
    assert [p.read_bytes() for p in (f.config_path,folder.parent/"vault/vault.json")]==before
    print("PASS replay of both synthetic grants refused, no repeated writes")
    print("PASS Cr #217 popup, virtual WebAuthn UV, inactive grant stopped, both Ex receipts, no token in UI/URL/storage")


def disabled(root,bins,case):
    root.mkdir()
    f=Fixture(root,bins)
    folder=root/"owner"
    folder.mkdir(mode=0o700)
    public=f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]["keys"][0]
    f.env[PIN]=json.dumps(dict(site="lab",**public))
    ca=issue(folder,"client-ca")
    issue(folder,"server",ca)
    (folder/"receiver.json").write_text(json.dumps(dict(crOrigin="https://cr.localhost",port=PORT,clientSha256="0"*64)))
    f.env["EXCUBITOR_RESTRICTED"]="1"
    if case!="default":f.env["EXCUBITOR_OWNER_RECEIVER_DIR"]=str(folder)
    if case=="unrestricted":del f.env["EXCUBITOR_RESTRICTED"]
    if case=="no-pin":del f.env[PIN]
    if case=="permissions":(folder/"server.key").chmod(0o644)
    try:
        f.start()
        assert not (folder/"approval.sock").exists()
    finally:f.close()


def exercise(root,bins,dist):
    f=Fixture(root,bins)
    f.env["EXCUBITOR_RESTRICTED"]="1"
    f.public=f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]["keys"][0]
    f.env[PIN]=json.dumps(dict(site="lab",**f.public))
    f.config_path=root/"config.enc"
    f.config_path.unlink()
    catalog=root/"ars/demo/excubitor.catalog.yaml"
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
    folder=root/"owner"
    folder.mkdir(mode=0o700)
    ca=issue(folder,"client-ca")
    for name in ("cr","server","other"):issue(folder,name,ca)
    cert,_=issue(folder,"owner",ca)
    cr=fake_cr(folder,dist,f)
    f.env["EXCUBITOR_OWNER_RECEIVER_DIR"]=str(folder)
    (folder/"receiver.json").write_text(json.dumps(dict(crOrigin=f.cr,port=PORT,clientSha256=cert.fingerprint(hashes.SHA256()).hex())))
    endpoint=folder/"approval.sock"
    tunnel=Tunnel(("127.0.0.1",PORT),Pipe)
    tunnel.target=str(endpoint)
    serve(tunnel)
    try:
        with (root/"run.log").open("ab") as log:
            f.sup=subprocess.Popen([bins/"excubitor-supervisor","--service-name=OwnerReceiverTest"],env=f.env,cwd=root,
                                   stdout=log,stderr=log)
        for _ in range(160):
            if endpoint.is_socket() and f.request("",dict(service=SERVICE,op="describe"))[0]==403:
                with closing(sqlite3.connect(f.db)) as db:
                    if db.execute("SELECT count(*) FROM audit_log WHERE action='settings.access'").fetchone()[0]:break
            time.sleep(.1)
        else:
            print("diagnostics",endpoint.is_socket(),f.sup.poll(),any(b"Owner receiver unavailable" in p.read_bytes() for p in root.rglob("*.log")))
            raise AssertionError("no ready receiver")
        assert endpoint.stat().st_mode&0o777==0o600
        negatives(folder,f)
        assert not f.config_path.exists()
        browser(folder,f)
        assert not cr.failed
        doc=json.loads((root/"vault/vault.json").read_bytes())
        assert doc["bindings"][SERVICE]==[MODE]
        with closing(sqlite3.connect(f.db)) as db:
            ok=[json.loads(r[0])["operation"] for r in db.execute(
                "SELECT payload FROM audit_log WHERE action='settings.access' AND actor='owner'")
                if json.loads(r[0])["outcome"]=="ok"]
        assert ok==[APPROVE,ACTION]
        status=subprocess.run([bins/"excubitorctl","service",SERVICE,"status","--json"],env=f.env,cwd=root,
                              capture_output=True,check=True,timeout=10)
        assert json.loads(status.stdout)["payload"]["state"]=="stopped"
        for case in ("older","later","revoked"):
            flow=str(uuid.uuid4())
            limit=iso(116)
            assert exchange(folder,grant(f,APPROVE,iat=iso(),exp=limit),APPROVE,flow)==200
            changed={"older":dict(iat=iso(-2),exp=limit),"later":dict(iat=iso(),exp=iso(117)),
                     "revoked":dict(iat=iso(),exp=limit,jti="revoked")}[case]
            assert exchange(folder,grant(f,ACTION,**changed),ACTION,flow)==403
            assert exchange(folder,grant(f,ACTION,iat=iso(),exp=limit),ACTION,flow)==403
            assert json.loads((root/"vault/vault.json").read_bytes())==doc
        print("PASS wrong flow, stale or extended binding, snapshot revocation and second attempt refused")
        f.verify()
        print("PASS real Ex audit, binding, no auto-start, no token in logs or durable state")
    finally:
        f.close()
        tunnel.shutdown()
        tunnel.server_close()
        cr.shutdown()
        cr.server_close()
    assert not endpoint.exists()


if __name__=="__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="ex-owner-") as d:
        bins=Path(sys.argv[1]).resolve()
        for case in ("default","unrestricted","no-pin","permissions"):
            disabled(Path(d)/case,bins,case)
        print("PASS receiver absent by default, without restriction or pin, or with insecure key mode")
        exercise(Path(d),bins,Path(sys.argv[2]).resolve())
