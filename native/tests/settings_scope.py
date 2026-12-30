"""Regression for lifecycle, classification and read-only source metadata in a disposable Vault."""
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile

from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from playwright.sync_api import sync_playwright
from settings_package import Fixture,b64,iso


def exercise_scope(root,bins,folder):
    fixture=Fixture(root,bins)
    # No real operator, external service, or pre-existing key is used.
    key=os.urandom(32)
    vault=root/"vault"
    (vault/"vault.key").write_text(b64(key))
    root_doc=vault/"vault.json"
    owner_id="CONCORDIA_OWNER_DISCORD_IDS"
    access="CONCORDIA_ACCESS_ROLE"
    routing="PUBLIC_URL"
    db="DATABASE_URL"
    rp="WEBAUTHN_RP_ID"
    label="DISPLAY_LABEL"
    policy=fixture.config["settingsPolicy"]["demo"]
    names=[owner_id,access,routing,"APP_ENV",db,rp,"UNREGISTERED_KEY","RELAY_TOKEN"]
    # A broad mistaken declaration, even with shared visibility, cannot authorize these.
    for name in names:
        policy["public"].setdefault(name,[]).append("demo label")
        policy["allow"]["concordia"]["set-public"].append(name)
    policy["allow"]["owner"]["set-secret"].append(owner_id)
    policy["secrets"].append(owner_id)
    fixture.save_config()
    catalog=root/"ars/demo/excubitor.catalog.yaml"
    catalog.write_text(catalog.read_text().replace("required_env: [",f"required_env: [{owner_id}, {access}, "))

    def entry(name,value,project="",**flags):
        aad=json.dumps(["project",project,name],separators=(",",":")) if project else name
        iv=os.urandom(12)
        data=AESGCM(key).encrypt(iv,value.encode(),aad.encode())
        return dict(updated_at=1,sealed=dict(iv=b64(iv),ct=b64(data[:-16]),tag=b64(data[-16:])),**flags)

    doc=dict(version=1,bindings={"demo":[owner_id,access,routing,db,rp]},entries={
        owner_id:entry(owner_id,"synthetic-owner",secret=False),
        access:entry(access,"synthetic-role",visibility="shared"),
        routing:entry(routing,"https://test.example.invalid",secret=False),
        db:entry(db,fixture.secret,visibility="secret"),
        rp:entry(rp,"test.example.invalid",visibility="secret")})
    root_doc.write_text(json.dumps(doc))
    grant=fixture.token()
    describe=dict(service="demo",op="describe")
    def fields():
        status,body=fixture.request(grant,describe)
        assert status==200
        assert "synthetic-owner" not in json.dumps(body) and "synthetic-role" not in json.dumps(body)
        return {item["name"]:item for item in body["result"]["fields"]}
    def cc(**kwargs):
        return fixture.token("concordia","settings:write",**kwargs)
    request=dict(service="demo",name=label,op="set-public",value="demo label")
    try:
        fixture.start()
        meta=fields()
        assert meta[owner_id]["type"]=="authority" and not meta[owner_id]["editable"]
        assert meta[access]["type"]=="authority" and meta[routing]["type"]=="https"
        assert meta[db]["source"]=="local" and meta[db]["effective"]
        before=root_doc.read_bytes()
        for name in names:
            assert fixture.request(cc(name=name),dict(request,name=name))[0]==403,name
        for action in ["restart","bind","set-secret","visibility","get-secret","reclassify","describe"]:
            assert fixture.request(cc(action=action),dict(request,op=action))[0]==403
        for extra in [dict(restart=True),dict(binding="demo"),dict(visibility="shared"),dict(secret=False),dict(action="restart")]:
            assert fixture.request(cc(),dict(request,**extra))[0]==403
        for args in [dict(service="other"),dict(action="mcp-write"),dict(site="foreign"),dict(site="*"),
                     dict(exp=iso(-2)),dict(jti="revoked"),dict(site=None)]:
            assert fixture.request(cc(**args),request)[0]==403
        assert fixture.request(cc(),dict(request,service="other"))[0]==403
        assert fixture.request(cc(),describe)[0]==403
        # A known low-impact key still requires an explicit grant for this subject and action.
        policy["allow"]["concordia"]["set-public"].remove(label)
        fixture.save_config()
        assert fixture.request(cc(),request)[0]==403
        policy["allow"]["concordia"]["set-public"].append(label)
        fixture.save_config()
        assert before==root_doc.read_bytes() and fixture.ctl("status")["payload"]["state"]=="stopped"
        print("PASS shared and legacy owner/access/routing refused, secret read/write and unknown keys refused, Vault unchanged",flush=True)
        assert fixture.request(cc(),request)[0]==200
        assert fixture.ctl("start")["ok"]
        assert fields()[label]["applied"] is True
        pid=fixture.ctl("status")["payload"]["pid"]
        assert fixture.request(cc(),dict(request,restart=True))[0]==403
        assert fixture.ctl("status")["payload"]["pid"]==pid
        with sync_playwright() as p:
            browser=p.chromium.launch(executable_path="/usr/bin/chromium",headless=True)
            page=browser.new_page(viewport={"width":1100,"height":1100})
            page.set_default_timeout(10000)
            def display():
                page.goto("http://"+fixture.host+"/ui/vault")
                page.fill("#service","demo")
                page.fill("#grant",grant)
                page.click("#open button")
                page.wait_for_selector(".kv")
                assert fixture.secret not in page.content() and "synthetic-owner" not in page.content()
                return page.inner_text("#workspace")
            def capture(name):
                page.screenshot(path=str(folder/("scope-"+name+".png")),full_page=True)
            text=display()
            assert "適用済み" in text and "ローカル" in text and "権限設定" in text
            capture("applied")
            assert fixture.request(cc(value="second"),dict(request,value="second"))[0]==200
            assert fields()[label]["applied"] is False
            assert "未適用" in display()
            capture("pending")
            assert fixture.ctl("status")["payload"]["pid"]==pid
            assert fixture.ctl("stop")["ok"]
            print("PASS saved, effective, actual PID applied, subsequent save pending, no restart",flush=True)

            project="lab-project"
            inventory=vault/"vault-projects.json"
            inventory.write_text(json.dumps(dict(version=1,projects=[dict(id=project,name="Lab")])))
            directory=vault/"vault-projects"/hashlib.sha256(project.encode()).hexdigest()
            directory.mkdir(parents=True)
            project_doc=directory/"vault.json"
            project_doc.write_text(json.dumps(dict(version=1,bindings={"demo":[db,rp]},
                entries={rp:entry(rp,"project.invalid",project)})))
            meta=fields()
            assert meta[db]["source"]=="project" and meta[db]["bound"] and not meta[db]["effective"]
            assert meta[rp]["source"]=="project" and meta[rp]["decryptable"]
            assert "プロジェクト" in display() and db in page.inner_text("#notice")
            assert fixture.ctl("start")["startup_stage"]=="env-missing"
            capture("project")
            inventory.write_text(json.dumps(dict(version=1,projects=[])))
            doc["bindings"]={}
            doc["source_peer_id"]="synthetic-peer"
            doc["overrides"]={"demo":[rp]}
            root_doc.write_text(json.dumps(doc))
            meta=fields()
            assert meta[db]["source"]=="peer" and meta[db]["effective"] is None
            assert meta[rp]["source"]=="local-override" and meta[rp]["effective"]
            text=display()
            assert "本社ピア（未照会）" in text and "ローカル上書き" in text
            capture("peer")
            assert fixture.request(cc(),request)[0]==403
            assert fixture.request(grant,dict(service="demo",op="set-secret",name=db,value="synthetic",revision=0))[0]==403
            browser.close()
        with sqlite3.connect(fixture.db) as db_handle:
            rows=db_handle.execute("SELECT payload FROM audit_log WHERE action='settings.access' AND actor='concordia'").fetchall()
        audit=[json.loads(row[0]) for row in rows]
        assert all(item["trace"] and item["site"]=="lab" for item in audit)
        assert any(item["name"]==owner_id and item["outcome"]=="denied" for item in audit)
        receipts=[item for item in audit if item["outcome"]=="requested"]
        assert len(receipts)==2
        assert all(any(item["trace"]==receipt["trace"] and item["outcome"]=="ok" for item in audit) for receipt in receipts)
        print("PASS local/project/peer, project missing without fallback, site/target/action/trace audit",flush=True)
    finally:
        fixture.close()
    fixture.verify()


if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="ex-scoped-") as temp:
        exercise_scope(Path(temp),Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve())
