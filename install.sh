#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
# Installs Twirl into ~/.local, together with the packages it needs.
#   curl -fsSL https://raw.githubusercontent.com/DerDieDasLian/Twirl/main/install.sh | sh
# Remove it again:
#   curl -fsSL https://raw.githubusercontent.com/DerDieDasLian/Twirl/main/install.sh | sh -s -- --uninstall
set -eu

from=${TWIRL_FROM:-https://github.com/DerDieDasLian/Twirl/releases/latest/download}
lib=$HOME/.local/lib/twirl

case ${LC_ALL:-${LC_MESSAGES:-${LANG:-}}} in de*) de=1 ;; *) de= ;; esac
say() { if [ "$de" ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi; }
stop() { say "$1" "$2" >&2; exit 1; }
get() { if command -v curl >/dev/null; then curl -fsSL -o "$2" "$1"; else wget -qO "$2" "$1"; fi; }
root() {
  if [ "$(id -u)" = 0 ]; then "$@"
  elif command -v sudo >/dev/null; then sudo "$@"
  elif command -v doas >/dev/null; then doas "$@"
  else stop "sudo is missing. Please install these packages yourself, then run this again." "sudo fehlt. Bitte installiere diese Pakete selbst und starte das hier noch einmal."; fi </dev/null
}

packages() {
  if command -v pacman >/dev/null; then
    need='gtk4 python-gobject python-cairo cairo glib2 libpipewire libxcursor wayland gdk-pixbuf2 polkit'
    have='pacman -T'; add='pacman -S --needed --noconfirm'
  elif command -v apt-get >/dev/null; then
    need='python3-gi gir1.2-gtk-4.0 libcairo2 libglib2.0-bin libpipewire-0.3-0 libxcursor1 libwayland-client0 pkexec'
    have=false; add='env DEBIAN_FRONTEND=noninteractive apt-get install -y'
  elif command -v dnf >/dev/null; then
    need='gtk4 python3-gobject cairo glib2 pipewire-libs libXcursor libwayland-client polkit'
    have='rpm -q'; add='dnf install -y'
  elif command -v zypper >/dev/null; then
    need='python3-gobject typelib-1_0-Gtk-4_0 libcairo2 libgio-2_0-0 libpipewire-0_3-0 libXcursor1 libwayland-client0 polkit'
    have='rpm -q'; add='zypper --non-interactive install'
  else
    say "I don't know your package manager, so I leave the packages to you: GTK 4, PyGObject, cairo, glib, PipeWire, libXcursor, wayland." \
        "Deinen Paketmanager kenne ich nicht, die Pakete musst du selbst installieren: GTK 4, PyGObject, cairo, glib, PipeWire, libXcursor, wayland."
    return 0
  fi
  # shellcheck disable=SC2086 # the lists are meant to be split
  $have $need >/dev/null 2>&1 && return 0
  say "Twirl uses these packages, missing ones are installed now (this may ask for your password):" \
      "Twirl nutzt diese Pakete, fehlende werden jetzt installiert (dafür kann dein Passwort nötig sein):"
  printf '  %s\n' "$need"
  case $add in *apt-get*) root apt-get update -qq || : ;; esac
  # shellcheck disable=SC2086
  root $add $need || stop "The packages could not be installed. Update your system first, then try again. Twirl was not installed." \
    "Die Pakete ließen sich nicht installieren. Aktualisiere erst dein System und versuch es noch einmal. Twirl wurde nicht installiert."
}

main() {
  [ -z "${SUDO_USER:-}" ] || stop "Please run this without sudo. It asks when it needs it." "Bitte ohne sudo starten. Wenn es nötig ist, wird gefragt."
  if [ "${1:-}" = --uninstall ]; then
    [ -e "$lib/current/tools/setup.py" ] || stop "Twirl is not installed in $lib." "Twirl ist nicht in $lib installiert."
    exec python3 "$lib/current/tools/setup.py" --remove
  fi
  [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ] || stop "There is only a ready-made version for Linux on x86_64. You can build Twirl yourself, see the README." \
    "Fertig gibt es Twirl nur für Linux auf x86_64. Du kannst es selbst bauen, siehe README."
  command -v python3 >/dev/null || stop "Python 3 is missing." "Python 3 fehlt."
  mkdir -p "$lib"; tmp=$(mktemp -d "$lib/.install-XXXXXX")
  trap 'rm -rf "$tmp"' EXIT
  trap 'exit 1' HUP INT TERM
  file=twirl-linux-x86_64.tar.gz

  say "Downloading Twirl …" "Lade Twirl herunter …"
  if ! get "$from/$file" "$tmp/$file" || ! get "$from/SHA256SUMS" "$tmp/SHA256SUMS"; then
    stop "The download failed. Nothing was changed." "Der Download hat nicht geklappt. Es wurde nichts geändert."; fi
  (cd "$tmp" && grep "  $file\$" SHA256SUMS | sha256sum -c - >/dev/null 2>&1) ||
    stop "The download is damaged. Nothing was changed." "Der Download ist beschädigt. Es wurde nichts geändert."
  tar -C "$tmp" -xzf "$tmp/$file"

  packages
  "$tmp/twirl/build/twirl" --version >/dev/null || stop "Twirl does not start on this system. Twirl was not installed." "Twirl startet auf diesem System nicht. Es wurde nicht installiert."
  version=$(cat "$tmp/twirl/VERSION")
  rm -rf "${lib:?}/$version"; mv "$tmp/twirl" "$lib/$version"
  ln -s "$version" "$tmp/current"; mv -T "$tmp/current" "$lib/current"
  python3 "$lib/current/tools/setup.py" "$@"
  case :$PATH: in *":$HOME/.local/bin:"*) ;; *) say "To start it from a terminal, use ~/.local/bin/twirl." "Im Terminal startest du es mit ~/.local/bin/twirl." ;; esac
}

# Last line, so that a download that breaks off does nothing
main "$@"
