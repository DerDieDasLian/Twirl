#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
"""Updates an installed Twirl from its GitHub releases. Only the Python standard library is used.

usage: update.py            install the newest version
       update.py --check    only look, print the result as JSON
       update.py --auto     what the timer runs: at most once a day, follows the "updates" setting

A new version is checked against its SHA-256, unpacked next to the old one and started once for a test.
Then one link is switched. If the pointer does not come up with it, the link goes back.
"""
import fcntl, hashlib, io, json, os, re, shutil, subprocess, sys, tarfile, tempfile, time, urllib.error, urllib.request
HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
HOME = os.path.expanduser("~")
APP = os.path.join(HOME, ".local", "lib", "twirl"); CURRENT = os.path.join(APP, "current")
CACHE = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.join(HOME, ".cache"), "twirl")
CONF = os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.join(HOME, ".config"), "twirl", "config")
REPO = "DerDieDasLian/Twirl"; API = os.environ.get("TWIRL_UPDATE_API") or f"https://api.github.com/repos/{REPO}/releases/latest"
ASSET = f"twirl-linux-{os.uname().machine}.tar.gz"; LIMIT = 50_000_000
class Problem(Exception): pass

def version(): return open(os.path.join(HERE, "VERSION")).read().strip()
def number(v): return tuple(int(x) for x in v.split("."))
def installed(): return os.path.dirname(HERE) == os.path.realpath(APP)
def setting(key, default):
    try:
        for line in open(CONF):
            k, _, v = line.rstrip("\n").partition("=")
            if k == key: default = v
    except OSError: pass
    return default
def gh(*args): # while the repository is private, the GitHub command line tool can open it for its owner
    if os.environ.get("TWIRL_UPDATE_API") or not shutil.which("gh"): return None
    p = subprocess.run(["gh", "api", *args], capture_output=True, timeout=120); return p.stdout if p.returncode == 0 else None
def fetch(url, accept="application/json"):
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "twirl-updater", "Accept": accept}), timeout=30) as r:
        data = r.read(LIMIT + 1)
    if len(data) > LIMIT: raise Problem("the download is too large")
    return data
def newest():
    try: raw = fetch(API)
    except urllib.error.HTTPError as e:
        raw = gh(f"repos/{REPO}/releases/latest") if e.code in (401, 403, 404) else None
        if raw is None: raise Problem("there is no published version yet" if e.code == 404 else f"GitHub answered {e.code}")
    except OSError as e: raise Problem(f"GitHub cannot be reached ({getattr(e, 'reason', e)})")
    r = json.loads(raw); v = r.get("tag_name", "").removeprefix("v")
    if not re.fullmatch(r"\d+\.\d+\.\d+", v): raise Problem("the release has no usable version number")
    return v, r
def download(release):
    a = next((x for x in release.get("assets", []) if x.get("name") == ASSET), None)
    if not a: raise Problem(f"this release has no file for {os.uname().machine}")
    want = str(a.get("digest") or "")
    if not re.fullmatch(r"sha256:[0-9a-f]{64}", want): raise Problem("this release has no checksum")
    url = a["browser_download_url"]
    if not url.startswith("https://") and not os.environ.get("TWIRL_UPDATE_API"): raise Problem("the download address is not secure")
    try: data = fetch(url, "application/octet-stream")
    except urllib.error.HTTPError as e:
        data = gh("-H", "Accept: application/octet-stream", f"repos/{REPO}/releases/assets/{int(a['id'])}")
        if data is None: raise Problem(f"the download failed ({e.code})")
    except OSError as e: raise Problem(f"the download failed ({getattr(e, 'reason', e)})")
    if "sha256:" + hashlib.sha256(data).hexdigest() != want: raise Problem("the download does not match its checksum, nothing was changed")
    return data
def unpack(data, to):
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
        for m in t: # plain files and folders below twirl/ only
            parts = m.name.split("/")
            if parts[0] != "twirl" or ".." in parts or not (m.isfile() or m.isdir()): raise Problem("the package contains something unexpected")
            path = os.path.join(to, *parts[1:])
            if m.isdir(): os.makedirs(path, exist_ok=True); continue
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f: shutil.copyfileobj(t.extractfile(m), f)
            os.chmod(path, 0o755 if m.mode & 0o100 else 0o644)
def switch(to):
    tmp = CURRENT + ".new"
    if os.path.lexists(tmp): os.remove(tmp)
    os.symlink(os.path.basename(to), tmp); os.replace(tmp, CURRENT)
def active(): return subprocess.run(["systemctl", "--user", "-q", "is-active", "twirl.service"]).returncode == 0
def restart():
    subprocess.run([os.path.join(CURRENT, "twirl"), "on"], capture_output=True, timeout=20); time.sleep(3)
    n = subprocess.run(["systemctl", "--user", "show", "-p", "NRestarts", "--value", "twirl.service"], capture_output=True, text=True).stdout.strip() # it starts again by itself after a crash
    return active() and n in ("", "0")
def install(v, release):
    final = os.path.join(APP, v); os.makedirs(APP, exist_ok=True); tmp = tempfile.mkdtemp(prefix=".new-", dir=APP)
    try:
        unpack(download(release), tmp); os.chmod(tmp, 0o755)
        try: p = subprocess.run([os.path.join(tmp, "build", "twirl"), "--version"], capture_output=True, text=True, timeout=10); good = p.returncode == 0 and p.stdout.strip() == "twirl " + v
        except (OSError, subprocess.SubprocessError): good = False
        if not good: raise Problem("the new version does not start on this system, the old one stays")
        if os.path.isdir(final): shutil.rmtree(final) # left over from an update that was taken back
        os.rename(tmp, final)
    finally: shutil.rmtree(tmp, ignore_errors=True)
    was_on = active(); switch(final)
    if was_on and not restart():
        switch(HERE); restart(); raise Problem(f"version {v} did not run, version {version()} is back")
    for n in os.listdir(APP): # keep this version and the one before
        if re.fullmatch(r"\d+\.\d+\.\d+", n) and n not in (v, os.path.basename(HERE)): shutil.rmtree(os.path.join(APP, n), ignore_errors=True)
def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else ""; os.makedirs(CACHE, exist_ok=True); stamp = os.path.join(CACHE, "update.json"); choice = setting("updates", "auto")
    lock = open(os.path.join(CACHE, "lock"), "w")
    try: fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError: raise Problem("another update is running")
    try: old = json.load(open(stamp))
    except (OSError, ValueError): old = {}
    if mode == "--auto" and (choice == "off" or not installed() or time.time() - old.get("checked", 0) < 20 * 3600): return
    state = {"version": version(), "newest": None, "available": False, "installed": installed(), "checked": time.time(), "bad": old.get("bad")}
    v, release = newest(); state["newest"] = v; state["available"] = number(v) > number(version())
    def save():
        with open(stamp + ".tmp", "w") as f: json.dump(state, f)
        os.replace(stamp + ".tmp", stamp)
    save()
    if mode == "--check": print(json.dumps(state)); return
    if not state["available"]: print(f"Twirl {version()} is up to date."); return
    if mode == "--auto" and (choice != "auto" or state["bad"] == v): return # a version that failed here is not tried again by itself
    if not installed(): raise Problem("Twirl runs from its source folder. Update it there with: git pull && make")
    try: install(v, release)
    except Problem: state["bad"] = v; save(); raise
    state.update(version=v, available=False, bad=None); save(); print(f"Twirl {v} is installed.")
if __name__ == "__main__":
    try: main()
    except Problem as e: sys.exit(f"twirl: {e}")
