#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
# Lets the logged-in user read mouse buttons and wheel. Devices that are also keyboards are left out.
# usage (as root): mouse-access.sh install|remove
rule=/etc/udev/rules.d/70-twirl.rules; old=/etc/udev/rules.d/70-dynamic-cursor.rules # earlier name
case $1 in
install) printf '%s\n' '# twirl: read access to mice for the active local user, never to keyboards' \
  'SUBSYSTEM=="input", KERNEL=="event*", ENV{ID_INPUT_MOUSE}=="1", ENV{ID_INPUT_KEYBOARD}!="1", ENV{ID_INPUT_KEY}!="1", TAG+="uaccess"' > "$rule"; rm -f "$old" ;;
remove) rm -f "$rule" "$old" ;;
*) echo "usage: $0 install|remove"; exit 1 ;;
esac
udevadm control --reload && udevadm trigger --subsystem-match=input --action=change
