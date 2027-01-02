"""Synthetic Linux package acceptance. No operator keys, Docker, Node or external peers."""
import copy
import fcntl
import hashlib
import json
import os
from pathlib import Path
import secrets
import select
import socket
import sqlite3
import stat
import subprocess
import sys
import tempfile
import termios
import time

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from settings_package import Fixture, b64, iso


def digest(data):
    return hashlib.sha256(data).hexdigest()


def command(f, code, name, rev):
    return [f.bins / "excubitorctl", "settings", "replace-private", code, name, str(rev)]


def dialogue(f, code, name, rev, proof, value):
    master, slave = os.openpty()

    def foreground():
        os.setsid()
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)

    def read_until(suffix):
        seen = b""
        while not seen.endswith(suffix):
            assert select.select([master], [], [], 15)[0]
            seen += os.read(master, 8192)
            assert len(seen) < 512
        return seen

    try:
        before = termios.tcgetattr(slave)
        with subprocess.Popen(command(f, code, name, rev), cwd=f.root, env=f.env, preexec_fn=foreground,
                              stdin=slave, stdout=subprocess.PIPE, stderr=slave) as p:
            try:
                for prompt, text in [(b"Owner proof", proof), (b"New value", value)]:
                    output = read_until(b" > ")
                    assert prompt in output and b"v4.public." not in output and value.encode() not in output
                    assert not termios.tcgetattr(slave)[3] & termios.ECHO
                    proc = Path(f"/proc/{p.pid}")
                    raw = (proc/"cmdline").read_bytes() + (proc/"environ").read_bytes()
                    assert value.encode() not in raw and proof.encode() not in raw
                    line = (text+"\n").encode()
                    assert os.write(master, line) == len(line)
                assert not p.communicate(timeout=16)[0]
                assert termios.tcgetattr(slave) == before
                result = os.read(master, 8192).replace(b"\r", b"")
                assert result == (b"\nSaved. No service restarted.\n" if p.returncode == 0 else
                                  b"\nSave not confirmed. Check the audit and revision before retrying.\n")
                return p.returncode == 0
            finally:
                if p.poll() is None:
                    p.kill()
    finally:
        os.close(master)
        os.close(slave)


def exercise(root, bins):
    f = Fixture(root, bins)
    f.env["EXCUBITOR_RESTRICTED"] = "1"
    image, password = "CERNERE_IMAGE", "DEMO_PASSWORD"
    new_image = "sha256:" + secrets.token_hex(32)
    new_secret = f.secret
    master = os.urandom(32)
    vault = root/"vault"
    path = vault/"vault.json"
    keyfile = vault/"vault.key"
    keyfile.write_text(b64(master))
    (root/"config.enc").chmod(0o600)
    path.chmod(0o600)
    catalog = root/"ars/demo/excubitor.catalog.yaml"
    catalog.write_text("services:\n" + "".join(f"""  - code: {service}
    name: Test
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["120"]
    required_env: [{name}]
    autostart: false
    restart_policy: "no"
""" for service, name in [("cernere", image), ("demo", password)]))
    policy = f.config["settingsPolicy"]["demo"]
    policy["allow"]["owner"]["replace-private"] = [password]
    policy["secrets"].append(password)
    f.save_config()
    issuer = f.config["serviceRuntimeConfigs"]["excubitor"]["runtimeIssuer"]
    pin = dict(site="lab", source="hq", owner="operator", org="lab-org", **issuer["keys"][0],
               allow={"cernere": {image: "image-id"}, "demo": {password: "secret"}})
    f.env["EXCUBITOR_PRIVATE_OVERRIDE_PIN"] = json.dumps(pin)

    def entry(key):
        iv = os.urandom(12)
        data = AESGCM(master).encrypt(iv, secrets.token_bytes(24).hex().encode(), key.encode())
        return dict(updated_at=7, visibility="secret", sealed=dict(iv=b64(iv), ct=b64(data[:-16]), tag=b64(data[-16:])))

    doc = dict(version=1, source_peer_id="hq", bindings={"cernere": [image, "OTHER_KEY"], "demo": [password]},
               overrides={"cernere": [image], "demo": [password]},
               entries={name: entry(name) for name in [password, image, "OTHER_KEY"]},
               cache={"other": dict(env={"DATA": entry("cache:other:DATA")["sealed"]}, fetched_at=70)},
               public_settings={"other": {"DISPLAY_LABEL": "example"}})
    path.write_text(json.dumps(doc))
    projects = vault/"vault-projects.json"
    projects.write_text(json.dumps(dict(version=1, projects=[dict(id="lab", name="Example")])))
    project = vault/"vault-projects"/digest(b"lab")/"vault.json"
    project.parent.mkdir(parents=True)
    project.write_text('{"version":1,"bindings":{"other":["OTHER"]}}')

    def kept():
        return [digest(p.read_bytes()) for p in [root/"config.enc", keyfile, projects, project, catalog]]

    baseline = kept()

    def grant(code="cernere", key=image, text=new_image, revision=7, **change):
        exp = iso(65)
        claims = dict(service=code, name=key, value=text, revision=revision, exp=exp, action="replace-private",
                      kid="test", owner="operator", org="lab-org", source="hq", amr=["webauthn-uv", "mtls"],
                      runtimeIssuer=dict(issuer, validUntil=exp))
        claims.update(change)
        return f.token(**claims)

    def attempt(expected, proof, code="cernere", key=image, revision=7, value=new_image):
        before = path.read_bytes()
        assert dialogue(f, code, key, revision, proof, value) is expected
        if not expected:
            assert digest(before) == digest(path.read_bytes())
        else:
            old = json.loads(before)
            current = json.loads(path.read_bytes())
            item = current["entries"].pop(key)
            old["entries"].pop(key)
            assert old == current and item["updated_at"] > revision and item["visibility"] == "secret"
            assert stat.S_IMODE(path.stat().st_mode) == 0o600
            assert not list(vault.glob(".cache-*"))

    def readback(name, text):
        data = json.loads(path.read_bytes())["entries"][name]["sealed"]
        import base64
        iv, ct, tag = (base64.b64decode(data[x]) for x in ("iv", "ct", "tag"))
        assert AESGCM(master).decrypt(iv, ct+tag, name.encode()) == text.encode()

    try:
        f.start()
        original = digest(path.read_bytes())
        status, meta = f.request(f.token(), dict(service="demo", op="describe"))
        assert status == 200
        field = next(x for x in meta["result"]["fields"] if x["name"] == password)
        assert field["revision"] == 7 and not field["editable"] and "value" not in field
        assert f.request(f.token(), dict(op="set-secret", service="demo", name=password,
                                         value="not-allowed", revision=7))[0] == 403
        grant1 = grant(jti="single")
        args = command(f, "cernere", image, 7)
        assert subprocess.run(args, cwd=root, env=f.env, input=b"\n", capture_output=True, timeout=5).returncode != 0
        body = dict(op="replace-private", service="cernere", name=image, value=new_image, revision=7)
        for caller in ["", grant1, f.token(), f.token("dots", "settings:write"), f.token("concordia", "settings:write")]:
            assert f.request(caller, body)[0] in (400, 403)
            assert f.request(caller, dict(body, op="set-secret"))[0] == 403
            assert f.request(caller, dict(op="describe", service="cernere"))[0] == 403
            assert f.request(caller, dict(jsonrpc="2.0", method="tools/call", id=1,
                params=dict(name="replace-private", arguments=body)), "/mcp")[0] == 403
        # Same uid and a real proof, but no interactive installed CLI.
        with socket.socket(socket.AF_UNIX) as client:
            client.settimeout(10)
            client.connect(f.env["EXCUBITOR_CONTROL_ENDPOINT"])
            payload = dict(body, token=grant1)
            del payload["service"]
            message = dict(protocol_version=1, operation_id="test", actor="settings", action="service-settings",
                           target=dict(kind="service", code="cernere"), parameters=payload)
            client.sendall((json.dumps(message)+"\n").encode())
            assert json.loads(client.makefile().readline())["payload"] == dict(status=403, error="denied")
        assert digest(path.read_bytes()) == original
        print("PASS no pipe, direct IPC, WebUI/API, Cc or MCP private writer", flush=True)
        for change in [dict(site="wrong"), dict(owner="wrong"), dict(org="wrong"), dict(source="wrong"),
                       dict(kid="wrong"), dict(amr=["mtls"]), dict(scope="settings:write"), dict(sub="dots"),
                       dict(action="set-secret"), dict(jti="revoked"), dict(code="demo"), dict(key="OTHER_KEY"),
                       dict(text="different"), dict(revision=8), dict(exp=iso(-1)), dict(iat=iso(-100)),
                       dict(runtimeIssuer=dict(issuer, validUntil=iso(55), revoked=["new"]), jti="new", exp=iso(55))]:
            attempt(False, grant(**change))
        trusted = f.authority
        f.authority = Ed25519PrivateKey.generate()
        attempt(False, grant())
        f.authority = trusted
        attempt(False, f.token())
        attempt(False, "invalid")
        attempt(False, grant1+"x")
        attempt(False, grant(text="latest"), value="latest")
        attempt(False, grant(key="OTHER_KEY"), key="OTHER_KEY")
        attempt(False, grant(revision=8), revision=8)
        # Authorization policy can revoke a still-live grant between issuance and use.
        original_config = (root/"config.enc").read_bytes()
        issuer["revoked"].append("single")
        f.save_config()
        attempt(False, grant1)
        issuer["revoked"].remove("single")
        (root/"config.enc").write_bytes(original_config)
        fd = os.open(vault, os.O_DIRECTORY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            attempt(False, grant1)
        finally:
            os.close(fd)
        for mutation in ["shared", "alias", "project", "unbound", "no override", "peer", "public collision", "corrupt"]:
            changed = copy.deepcopy(doc)
            if mutation == "shared":
                changed["entries"][image]["visibility"] = "shared"
            if mutation == "alias":
                changed["overrides"]["demo"].append(image)
            if mutation == "project":
                project.write_text('{"version":1,"bindings":{"cernere":["OTHER"]}}')
            if mutation == "unbound":
                changed["bindings"]["cernere"].remove(image)
            if mutation == "no override":
                changed["overrides"]["cernere"] = []
            if mutation == "peer":
                changed["source_peer_id"] = "elsewhere"
            if mutation == "public collision":
                changed["public_settings"]["cernere"] = {image: "public"}
            if mutation == "corrupt":
                changed["entries"][image]["sealed"]["tag"] = b64(os.urandom(16))
            path.write_text(json.dumps(changed))
            attempt(False, grant())
            project.write_text('{"version":1,"bindings":{"other":["OTHER"]}}')
        path.write_text(json.dumps(doc))
        assert digest(path.read_bytes()) == original and kept() == baseline
        print("PASS wrong actor/site/org/service/key/revision/value, expiry, revocation, lock, shared and project denied", flush=True)
        attempt(True, grant1)
        attempt(False, grant1)
        attempt(False, grant())
        readback(image, new_image)
        second = grant("demo", password, new_secret)
        assert f.request(second, dict(op="describe", service="demo"))[0] == 403
        assert f.request(second, dict(op="set-secret", service="demo", name=password,
                                      value=new_secret, revision=7))[0] == 403
        attempt(True, second, "demo", password, 7, new_secret)
        readback(password, new_secret)
        assert kept() == baseline
        assert f.ctl("status")["payload"]["state"] == "stopped"
        status, meta = f.request(f.token(), dict(service="demo", op="describe"))
        assert status == 200 and new_secret not in json.dumps(meta)
        field = next(x for x in meta["result"]["fields"] if x["name"] == password)
        assert field["revision"] > 7 and field["effective"] and not field["editable"]
        final = digest(path.read_bytes())
        f.close()
        # A clean stop persists desired_state=stopped. Resume through the CLI.
        with (root/"run.log").open("ab") as log:
            f.sup = subprocess.Popen([bins/"excubitor-supervisor", "--service-name=SettingsTest"],
                                     cwd=root, env=f.env, stdout=log, stderr=log)
        for _ in range(140):
            assert f.sup.poll() is None
            if (root/"ctl.sock").is_socket():
                break
            time.sleep(.1)
        assert (root/"ctl.sock").is_socket()
        subprocess.run([bins/"excubitorctl", "excubitor", "start"], cwd=root, env=f.env,
                       capture_output=True, timeout=20, check=True)
        assert f.request(f.token(), dict(service="demo", op="describe"))[0] == 200
        assert final == digest(path.read_bytes()) and kept() == baseline
        readback(image, new_image)
        readback(password, new_secret)
        rev = json.loads(path.read_bytes())["entries"][image]["updated_at"]
        other = "sha256:"+secrets.token_hex(32)
        attempt(False, grant(text=other, revision=rev, jti="single"), revision=rev, value=other)
        def control_image(action):
            output = subprocess.run([bins/"excubitorctl", "service", "cernere", action, "--json"],
                                    cwd=root, env=f.env, capture_output=True, timeout=20, check=True)
            assert new_image.encode() not in output.stdout+output.stderr
            return json.loads(output.stdout)
        assert control_image("start")["ok"]
        try:
            pid = control_image("status")["payload"]["pid"]
            assert (image+"="+new_image).encode() in Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
        finally:
            assert control_image("stop")["ok"]
        assert f.ctl("start")["ok"]
        pid = f.ctl("status")["payload"]["pid"]
        assert (password+"="+new_secret).encode() in Path(f"/proc/{pid}/environ").read_bytes().split(b"\0")
        assert f.ctl("stop")["ok"]
        assert final == digest(path.read_bytes()) and kept() == baseline
        print("PASS two independent TTY replacements, AES-GCM, CAS, restart, real child, config/key/project/cache preserved", flush=True)
    finally:
        f.close()
    with sqlite3.connect(f.db) as db:
        events = [json.loads(row[0]) for row in db.execute("SELECT payload FROM audit_log WHERE action='settings.access'")]
    outcomes = [e["outcome"] for e in events if e["operation"] == "replace-private"]
    assert outcomes.count("ok") == outcomes.count("requested") == 2 and outcomes.count("denied") >= 20
    for file in root.rglob("*"):
        if file.is_file():
            data = file.read_bytes()
            for needle in [new_image, new_secret, "v4.public."]:
                assert needle.encode() not in data
    print("PASS audit receipts, replay after restart, no credentials or plaintext in files, output or argv")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ex-private-") as directory:
        exercise(Path(directory), Path(sys.argv[1]).resolve())
