#!/usr/bin/env python3
"""Installs, updates, takes back and removes Twirl in a throwaway home folder, with a small web server as GitHub."""
import hashlib, http.server, io, json, os, shutil, subprocess, sys, tarfile, tempfile, threading
ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__))); ARCH = os.uname().machine; NAME = f"twirl-linux-{ARCH}.tar.gz"; FILES = ["twirl", "twirl-settings", "tools", "data", "VERSION", "LICENSE"]
HOME = tempfile.mkdtemp(prefix="twirl-test-"); WEB = os.path.join(HOME, "web"); BIN = os.path.join(HOME, "bin"); LIB = os.path.join(HOME, ".local/lib/twirl"); STAMP = os.path.join(HOME, ".cache/twirl/update.json"); CONF = os.path.join(HOME, ".config/twirl/config"); NIRI = os.path.join(HOME, ".config/niri/config.kdl")
for d in (WEB, BIN, os.path.dirname(CONF), os.path.dirname(NIRI), os.path.join(HOME, ".local/share/icons")): os.makedirs(d, exist_ok=True)
def script(name, text):
    with open(os.path.join(BIN, name), "w") as f: f.write("#!/bin/sh\n" + text + "\n")
    os.chmod(os.path.join(BIN, name), 0o755)
script("niri", "exit 0"); script("systemd-run", "exit 0"); script("gh", "exit 1")
def service(rule): script("systemctl", f'case "$*" in *is-active*twirl.service*) {rule}; exit $?;; *is-active*) exit 3;; esac; exit 0') # stands in for the real service
def pack(version, program=None, extra=None):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz", format=tarfile.USTAR_FORMAT) as t:
        def add(name, data, mode=0o755): i = tarfile.TarInfo(name); i.size = len(data); i.mode = mode; t.addfile(i, io.BytesIO(data))
        for f in FILES:
            if f != "VERSION": t.add(os.path.join(ROOT, f), "twirl/" + f, filter=lambda i: None if "__pycache__" in i.name else i)
        add("twirl/VERSION", (version + "\n").encode(), 0o644); add("twirl/build/twirl", (program or f"#!/bin/sh\necho twirl {version}\n").encode())
        if extra: add(extra, b"x")
    return out.getvalue()
class Web(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a): super().__init__(*a, directory=WEB)
    def log_message(self, *a): pass
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Web); URL = f"http://127.0.0.1:{server.server_port}"; threading.Thread(target=server.serve_forever, daemon=True).start()
def release(version, data, digest=None):
    with open(os.path.join(WEB, NAME), "wb") as f: f.write(data)
    with open(os.path.join(WEB, "SHA256SUMS"), "w") as f: f.write(f"{hashlib.sha256(data).hexdigest()}  {NAME}\n")
    with open(os.path.join(WEB, "latest"), "w") as f: json.dump({"tag_name": "v" + version, "assets": [{"id": 1, "name": NAME, "digest": "sha256:" + (digest or hashlib.sha256(data).hexdigest()), "browser_download_url": f"{URL}/{NAME}"}]}, f)
ENV = {"HOME": HOME, "PATH": BIN + ":" + os.environ["PATH"], "LANG": "C", "XDG_RUNTIME_DIR": HOME, "TWIRL_UPDATE_API": URL + "/latest", "TWIRL_FROM": URL}
def sh(*a): p = subprocess.run(a, env=ENV, stdin=subprocess.DEVNULL, capture_output=True, text=True); return p.returncode, p.stdout + p.stderr
def update(*a): return sh(os.path.join(HOME, ".local/bin/twirl"), "update", *a)
def current(): return os.readlink(LIB + "/current")
def stamp(**k):
    s = json.load(open(STAMP)); s.update(k); json.dump(s, open(STAMP, "w")); return s
def setting(v): open(CONF, "w").write(f"updates={v}\n")
count = 0
def expect(what, good, detail=""):
    global count; count += 1
    if not good: shutil.rmtree(HOME, ignore_errors=True); sys.exit(f"{what}: {detail}")
try:
    before = 'cursor {\n    xcursor-theme "TestBase"\n}\n'; open(NIRI, "w").write(before)
    themes = os.path.join(os.environ["HOME"], ".local/share/icons"); os.symlink(os.path.realpath(themes + "/TestBase"), HOME + "/.local/share/icons/TestBase")
    service("false"); release("1.0.0", pack("1.0.0"))
    if ARCH == "x86_64":
        script("pacman", "exit 0"); r = sh(os.path.join(ROOT, "install.sh"), "--yes"); expect("install", r[0] == 0 and current() == "1.0.0", r)
    else: sys.exit("only on x86_64")
    expect("niri config", open(NIRI).read().startswith(before) and "twirl.kdl" in open(NIRI).read() and os.path.exists(NIRI + ".bak-twirl"))
    expect("hidden theme", os.path.exists(HOME + "/.local/share/icons/twirl-hidden/shapes"))
    r = sh(os.path.join(ROOT, "install.sh"), "--yes"); expect("install again", r[0] == 0 and open(NIRI).read().count("twirl.kdl") == 1, r)
    r = update(); expect("same version", r[0] == 0 and "up to date" in r[1], r)
    release("1.1.0", pack("1.1.0"), "0" * 64); r = update(); expect("wrong checksum", r[0] and "checksum" in r[1] and current() == "1.0.0", r)
    release("1.1.0", pack("1.1.0", "#!/bin/sh\nexit 1\n")); r = update(); expect("does not start", r[0] and current() == "1.0.0", r)
    release("1.1.0", pack("1.1.0", extra="twirl/../../evil")); r = update(); expect("path to the outside", r[0] and current() == "1.0.0" and not os.path.exists(HOME + "/.local/evil"), r)
    release("1.1.0", pack("1.1.0")); r = update("--check"); expect("only looking", json.loads(r[1])["available"] and current() == "1.0.0", r)
    r = update(); expect("update", r[0] == 0 and current() == "1.1.0", r)
    release("1.2.0", pack("1.2.0")); service(f'[ "$(readlink {LIB}/current)" = 1.1.0 ]'); r = update(); expect("comes back when it does not run", r[0] and current() == "1.1.0" and stamp()["bad"] == "1.2.0", r)
    service("true"); stamp(checked=0); r = update("--auto"); expect("a bad version is not tried again", r[0] == 0 and current() == "1.1.0", r)
    release("1.3.0", pack("1.3.0")); r = update("--auto"); expect("once a day", current() == "1.1.0", r)
    stamp(checked=0); setting("off"); r = update("--auto"); expect("switched off", current() == "1.1.0" and stamp()["checked"] == 0, r)
    setting("ask"); r = update("--auto"); expect("only tell", current() == "1.1.0" and stamp()["available"], r)
    stamp(checked=0); setting("auto"); r = update("--auto"); expect("automatic", current() == "1.3.0", r)
    expect("old versions are cleaned up", sorted(os.listdir(LIB)) == ["1.1.0", "1.3.0", "current"], os.listdir(LIB))
    release("1.0.0", pack("1.0.0")); r = update(); expect("never goes back", current() == "1.3.0", r)
    r = sh(os.path.join(ROOT, "install.sh"), "--uninstall"); left = [os.path.join(d, f) for d, _, fs in os.walk(HOME + "/.local") for f in fs]
    expect("uninstall", r[0] == 0 and open(NIRI).read() == before and not os.path.exists(LIB) and not left and os.path.exists(CONF), (r, left))
finally: shutil.rmtree(HOME, ignore_errors=True)
print(f"{count} of {count} fine")
