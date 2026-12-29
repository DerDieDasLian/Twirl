#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
"""Connects an unpacked Twirl with the desktop: invisible theme, app menu entry, command and niri config.

usage: setup.py            set up (asks before it changes the niri config)
       setup.py --yes      same, without asking
       setup.py --remove   undo everything except your settings and your own pointers
"""
import glob, os, re, shutil, subprocess, sys
HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__))); HOME = os.path.expanduser("~")
LINK = os.path.join(HOME, ".local", "lib", "twirl", "current"); ROOT = LINK if os.path.realpath(LINK) == HERE else HERE # this path survives updates
SHARE = os.path.join(HOME, ".local", "share"); THEME = os.path.join(SHARE, "icons", "twirl-hidden"); ICON = os.path.join(SHARE, "icons", "hicolor", "scalable", "apps", "twirl.svg")
ENTRY = os.path.join(SHARE, "applications", "dev.whirlybyte.Twirl.desktop"); COMMAND = os.path.join(HOME, ".local", "bin", "twirl"); AUTOSTART = os.path.join(HOME, ".config", "autostart", "twirl.desktop")
NIRI = os.path.join(HOME, ".config", "niri"); MAIN = os.path.join(NIRI, "config.kdl"); OWN = os.path.join(NIRI, "twirl.kdl"); LINE = 'include "./twirl.kdl" // Twirl, the mouse pointer\n'
DE = os.environ.get("LC_ALL", os.environ.get("LC_MESSAGES", os.environ.get("LANG", ""))).startswith("de")
def T(en, de): return de if DE else en
def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f: f.write(text)
def configs(): return glob.glob(os.path.join(NIRI, "**", "*.kdl"), recursive=True)
def find(key):
    for p in configs():
        m = re.search(rf'^\s*{key}\s+"?([^"\n]+?)"?\s*$', open(p, errors="replace").read(), re.M)
        if m: return m.group(1)
def theme():
    if os.path.exists(os.path.join(THEME, "shapes")): return
    bases = [os.path.join(d, n) for n in (find("xcursor-theme"), "Adwaita", "default", "breeze_cursors") if n for d in (os.path.join(SHARE, "icons"), os.path.join(HOME, ".icons"), "/usr/local/share/icons", "/usr/share/icons")]
    base = next((b for b in bases if os.path.exists(os.path.join(b, "cursors", "left_ptr"))), None)
    if not base: sys.exit(T("No cursor theme found. Install one, for example adwaita-cursors.", "Kein Zeiger-Thema gefunden. Installiere eins, zum Beispiel adwaita-cursors."))
    subprocess.run([sys.executable, os.path.join(HERE, "tools", "make-theme.py"), base, THEME], check=True, stdout=subprocess.DEVNULL)
def niri(yes):
    if any("twirl.kdl" in open(p, errors="replace").read() for p in configs()): return True
    if not os.path.exists(MAIN) or not shutil.which("niri"): print(T("niri was not found. Twirl needs it.", "niri wurde nicht gefunden. Twirl braucht es.")); return False
    if not yes:
        print(T(f"Twirl adds one line to {MAIN} (with a backup) and writes {OWN}.\nIt hides the normal pointer while Twirl runs and sets Mod+Shift+Backspace as emergency key.", f"Twirl ergänzt eine Zeile in {MAIN} (mit Sicherung) und schreibt {OWN}.\nDamit wird der normale Zeiger versteckt, solange Twirl läuft, und Mod+Umschalt+Rücktaste ist der Not-Aus."))
        try: answer = open("/dev/tty").readline if sys.stdin is None or not sys.stdin.isatty() else sys.stdin.readline; print(T("Go ahead? [Y/n] ", "Einverstanden? [J/n] "), end="", flush=True); answer = answer().strip().lower()
        except OSError: answer = "n"
        if answer not in ("", "y", "yes", "j", "ja"): print(T("Left unchanged. See “By hand” in the README.", "Nichts geändert. Siehe „By hand“ in der README.")); return False
    old = open(MAIN).read(); shutil.copy2(MAIN, MAIN + ".bak-twirl")
    write(OWN, f'// Written by Twirl. The first file only exists while Twirl runs.\ninclude optional=true "/run/user/{os.getuid()}/twirl.kdl"\nbinds {{\n    Mod+Shift+BackSpace repeat=false allow-inhibiting=false hotkey-overlay-title="Twirl: normal pointer" {{ spawn "{COMMAND}" "off"; }}\n}}\n')
    write(MAIN, old + ("" if old.endswith("\n") else "\n") + LINE); p = subprocess.run(["niri", "validate", "-c", MAIN], capture_output=True, text=True)
    if p.returncode: write(MAIN, old); os.remove(OWN); print(T("niri does not accept the new lines, so your config was put back:", "niri nimmt die neuen Zeilen nicht an, deshalb ist deine Konfiguration wieder wie vorher:"), p.stderr.strip()[-600:], sep="\n"); return False
    subprocess.run(["niri", "msg", "action", "load-config-file"], capture_output=True); return True
def remove():
    subprocess.run([os.path.join(HERE, "twirl"), "off"], capture_output=True)
    if os.path.exists(OWN):
        text = open(MAIN).read(); write(MAIN, text.replace(LINE, "")); os.remove(OWN); subprocess.run(["niri", "msg", "action", "load-config-file"], capture_output=True)
    for p in (ICON, ENTRY, AUTOSTART): os.path.exists(p) and os.remove(p)
    if os.path.islink(COMMAND): os.remove(COMMAND)
    shutil.rmtree(THEME, ignore_errors=True); lib = os.path.dirname(LINK)
    if os.path.dirname(HERE) == os.path.realpath(lib): shutil.rmtree(lib)
    print(T("Twirl is gone. Your settings are still in ~/.config/twirl and your own pointers in ~/.local/share/twirl.", "Twirl ist entfernt. Deine Einstellungen liegen noch in ~/.config/twirl, eigene Zeiger in ~/.local/share/twirl."))
    if glob.glob("/etc/udev/rules.d/70-twirl.rules"): print(T("To take back the mouse access as well:", "Den Maus-Zugriff nimmst du so zurück:"), "sudo rm /etc/udev/rules.d/70-twirl.rules")
def main():
    if "--remove" in sys.argv: remove(); return
    theme(); os.makedirs(os.path.dirname(ICON), exist_ok=True); shutil.copyfile(os.path.join(HERE, "data", "twirl.svg"), ICON)
    write(ENTRY, f'[Desktop Entry]\nType=Application\nName=Twirl\nComment=Set up your mouse pointer\nComment[de]=Mauszeiger einstellen\nKeywords=Cursor;Pointer;Mouse;Mauszeiger;Zeiger;Maus;\nExec="{ROOT}/twirl-settings"\nIcon=twirl\nCategories=Settings;\nStartupWMClass=dev.whirlybyte.Twirl\n')
    if os.path.exists(AUTOSTART): write(AUTOSTART, f'[Desktop Entry]\nType=Application\nName=Twirl\nExec="{ROOT}/twirl" on\n')
    os.makedirs(os.path.dirname(COMMAND), exist_ok=True)
    if os.path.islink(COMMAND) or not os.path.exists(COMMAND):
        if os.path.islink(COMMAND): os.remove(COMMAND)
        os.symlink(os.path.join(ROOT, "twirl"), COMMAND)
    if niri("--yes" in sys.argv): print(T("Twirl is ready. Open “Twirl” in your app menu.", "Twirl ist bereit. Öffne „Twirl“ in deinem App-Menü."))
if __name__ == "__main__": main()
