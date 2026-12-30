"""Exercise restricted Linux package via MCP SDK and a temporary loopback-only TLS terminator."""
import asyncio
import contextlib
import datetime
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import ipaddress
import json
from pathlib import Path
import secrets
import sqlite3
import ssl
import sys
import tempfile
import threading

from cryptography import x509
from cryptography.hazmat.primitives import serialization,hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID
import httpx
from mcp.client.streamable_http import streamable_http_client
from mcp import ClientSession
from settings_package import Fixture, iso, exercise


@contextlib.contextmanager
def tls(f):
    # Isolated transport fixture, never a production reverse proxy.
    key=ec.generate_private_key(ec.SECP256R1())
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,"localhost")])
    now=datetime.datetime.now(datetime.timezone.utc)
    cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
        .serial_number(x509.random_serial_number()).not_valid_before(now-datetime.timedelta(seconds=5))
        .not_valid_after(now+datetime.timedelta(minutes=10))
        .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]),critical=False)
        .sign(key,hashes.SHA256()))
    certfile=f.root/"lab.crt"
    keyfile=f.root/"lab.key"
    certfile.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    keyfile.write_bytes(key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
    class Bridge(BaseHTTPRequestHandler):
        def log_message(self,*args):
            pass

        def do_POST(self):
            if self.path!="/mcp" or self.headers.get_all("Host")!=[f"127.0.0.1:{self.server.server_port}"] or any(
                k.lower().startswith(("origin","forwarded","x-forwarded","cookie","cf-")) for k in self.headers):
                self.send_error(403)
                return
            n=int(self.headers.get("Content-Length",0))
            if not 0<n<=32768 or len(self.headers.get_all("Authorization",[]))!=1:
                self.send_error(403)
                return
            conn=HTTPConnection("127.0.0.1",f.port,timeout=10)
            try:
                conn.request("POST","/mcp",self.rfile.read(n),{k:self.headers[k] for k in ("Authorization","Accept","Content-Type")})
                reply=conn.getresponse()
                data=reply.read()
                assert b"v4.public." not in data and f.secret.encode() not in data
                self.send_response(reply.status)
                self.send_header("Content-Type","application/json")
                self.send_header("Content-Length",str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            finally:
                conn.close()
    server=ThreadingHTTPServer(("127.0.0.1",0),Bridge)
    ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version=ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile,keyfile)
    server.socket=ctx.wrap_socket(server.socket,server_side=True)
    thread=threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    try:
        yield f"https://127.0.0.1:{server.server_port}/mcp",ssl.create_default_context(cafile=str(certfile))
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


async def sdk(endpoint,verify,token,name,args):
    async with httpx.AsyncClient(verify=verify,trust_env=False,headers={"Authorization":"Bearer "+token},timeout=12) as http:
        async with streamable_http_client(endpoint,http_client=http,terminate_on_close=False) as (rx,tx,_):
            async with ClientSession(rx,tx) as client:
                info=await client.initialize()
                assert info.serverInfo.name=="excubitor"
                tools=await client.list_tools()
                assert [tool.name for tool in tools.tools]==[name]
                assert tools.tools[0].inputSchema["properties"]["service"]["enum"]==["demo"]
                reply=await client.call_tool(name,args)
                assert not reply.isError
                return reply.structuredContent


def run(f):
    read="excubitor_startup_status"
    write="excubitor_set_public"
    token=lambda **kw:f.token("dots","settings:read",**kw)
    def call(tool,**args):
        return {"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":tool,"arguments":args}}

    def assert_denied(grant,request,**kw):
        assert f.request(grant,request,"/mcp",**kw)[0]==403

    for path in ("/health","/","/api/v1/services","/api/v1/services/demo/control","/ui/daily","/api/v1/vault","/mcp"):
        conn=HTTPConnection("127.0.0.1",f.port,timeout=10)
        conn.request("GET",path)
        res=conn.getresponse()
        assert res.status==403 and b"instance_token" not in res.read(),path
        conn.close()
    assert f.request("",{"action":"start"},"/api/v1/services/demo/control")[0]==403
    assert f.request("",{"action":"start"},"/health")[0]==403
    assert f.ctl("status")["payload"]["state"]=="stopped"
    valid=call(read,service="demo")
    for grant in ["",token(exp=iso(-5)),token(jti="revoked"),token(site="other"),token(action="mcp-write"),token(service="other"),token(service="*"),
                  token(aud="other"),token(kind="execution"),f.token("concordia","service:control"),
                  f.token("dots","*"),f.token(),token()+"bad"]:
        assert_denied(grant,valid)
    for headers in [{"Origin":"https://untrusted.invalid"},{"Host":"untrusted.invalid"},{"Forwarded":"for=127.0.0.1"},
                    {"X-Forwarded-Host":"bad"},{"Cookie":"sid=x"}]:
        assert_denied(token(),valid,headers=headers)
    for request in [call(read,service="other"),call("shell",service="demo"),call(read,service="demo",url="https://example.invalid"),
                    call(write,service="demo",name="APP_ENV",value="staging"),call(read,service="demo",name="DATABASE_URL")]:
        assert_denied(token(),request)
    with tls(f) as (endpoint,ctx):
        def check(grant,tool,**args):
            return asyncio.run(asyncio.wait_for(sdk(endpoint,ctx,grant,tool,args),timeout=25))
        status=check(token(),read,service="demo")
        assert status==dict(service="demo",state="stopped",missing=["DATABASE_URL","WEBAUTHN_RP_ID"],runtimeRequired=[])
        print("PASS TLS MCP initialize, list, status, missing names, restricted routes and denials",flush=True)
        exercise(f,None)
        once=f.token("dots","settings:write")
        values=dict(service="demo",name="DISPLAY_LABEL",value="demo label")
        assert check(once,write,**values)=={"saved":True}
        assert_denied(once,call(write,**values))
        for denied_key in ("APP_ENV","PUBLIC_URL","CONCORDIA_OWNER_DISCORD_IDS","CONCORDIA_ACCESS_ROLE","DATABASE_URL"):
            assert_denied(f.token("dots","settings:write",name=denied_key,value="test"),
                          call(write,service="demo",name=denied_key,value="test"))
        assert_denied(f.token("dots","settings:write",name="WEBAUTHN_RP_ID",value="test"),
                      call(write,service="demo",name="WEBAUTHN_RP_ID",value="test"))
        assert f.ctl("start")["ok"]
        assert check(token(),read,service="demo")==dict(service="demo",state="running",missing=[],runtimeRequired=[])
        pid=f.ctl("status")["payload"]["pid"]
        assert b"DISPLAY_LABEL=demo label" in Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
        grant=token(jti="withdraw")
        assert f.request(grant,valid,"/mcp")[0]==200
        f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]["revoked"].append("withdraw")
        f.save_config()
        assert_denied(grant,valid)
        with sqlite3.connect(f.db) as db:
            rows=db.execute("SELECT payload FROM audit_log WHERE action='settings.access' AND actor='dots'").fetchall()
            assert {"mcp-status","mcp-write","mcp-rights"}.issubset({json.loads(row[0])["operation"] for row in rows})
        print("PASS MCP scoped public update, real child, replay refusal, live revocation and audit",flush=True)


if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="ex-restricted-") as folder:
        f=Fixture(Path(folder),Path(sys.argv[1]).resolve())
        f.env["EXCUBITOR_RESTRICTED"]="1"
        try:
            f.start()
            run(f)
        finally:
            f.close()
        f.verify()
        print("PASS no plaintext or credential in data, Vault or supervisor log")
