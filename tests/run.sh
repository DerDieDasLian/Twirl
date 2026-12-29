#!/bin/sh
# Builds Twirl and runs all tests in a temporary home folder. Your settings and your running pointer stay untouched.
set -u
cd "$(dirname "$0")/.." || exit 1
make || exit 1
base=${THEME:-/usr/share/icons/Adwaita}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/home/.local/share/icons"; ln -s "$base" "$tmp/home/.local/share/icons/TestBase"
run() { env -i PATH="$PATH" LANG=C.UTF-8 HOME="$tmp/home" XDG_RUNTIME_DIR="$tmp" XCURSOR_PATH="$tmp/home/.local/share/icons:/usr/share/icons" "$@"; }
# The checks do not depend on each other, so they run at the same time
check() { name=$1; shift; { if "$@" > "$tmp/$name.out" 2>&1; then echo "ok    $name: $(tail -1 "$tmp/$name.out")"; else echo "FAIL  $name"; tail -25 "$tmp/$name.out"; touch "$tmp/failed"; fi; } & }
run python3 tools/make-theme.py "$base" "$tmp/home/.local/share/icons/twirl-hidden" || exit 1
check pointers run ./build/twirl --selftest "$tmp/sheet.png"
check clipping run ./build/twirl --cliptest
check clicks run ./build/twirl --theme TestBase --clicktest
check updates run python3 tests/update.py
check settings run python3 -c 'import ast,sys; [ast.parse(open(f).read(), f) for f in sys.argv[1:]]; print("syntax fine")' twirl-settings tools/update.py tools/setup.py tools/make-theme.py
if command -v shellcheck > /dev/null; then check scripts shellcheck -s sh twirl install.sh pack.sh tests/run.sh tools/mouse-access.sh; fi
wait
[ ! -e "$tmp/failed" ]
