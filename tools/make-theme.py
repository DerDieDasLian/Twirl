#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
"""Build an invisible Xcursor theme whose images encode which shape they stand for.

Row 0 holds 16 pixels with alpha 0 or 1 (of 255): magic byte 0xA5, then the shape id.
The id is the line number in the theme's "shapes" file.
usage: make-theme.py BASE_THEME_DIR OUTPUT_THEME_DIR
"""
import os, struct, sys
base, out = sys.argv[1], sys.argv[2]
src, dst = os.path.join(base, "cursors"), os.path.join(out, "cursors")
if os.path.exists(out): sys.exit(f"{out} already exists")
os.makedirs(dst)
names = sorted(os.listdir(src))
files = [n for n in names if not os.path.islink(os.path.join(src, n))]
arrow = os.path.basename(os.path.realpath(os.path.join(src, "left_ptr")))
files.sort(key=lambda n: n != arrow)  # id 0 is the plain arrow
assert len(files) < 256
N = 24
for i, n in enumerate(files):
    code = 0xA5 << 8 | i
    px = [0] * (N * N)
    for b in range(16):
        if code >> (15 - b) & 1: px[b] = 0x01000000
    img = struct.pack("<9I", 36, 0xFFFD0002, N, 1, N, N, N // 2, N // 2, 0) + struct.pack(f"<{N*N}I", *px)
    with open(os.path.join(dst, n), "wb") as f:
        f.write(struct.pack("<4s3I", b"Xcur", 16, 0x10000, 1) + struct.pack("<3I", 0xFFFD0002, N, 28) + img)
for n in names:
    p = os.path.join(src, n)
    if os.path.islink(p) and os.path.exists(p): os.symlink(os.path.basename(os.path.realpath(p)), os.path.join(dst, n))
open(os.path.join(out, "shapes"), "w").write("\n".join(files) + "\n")
open(os.path.join(out, "index.theme"), "w").write("[Icon Theme]\nName=twirl-hidden\nComment=Invisible pointer used while twirl runs\n")
print(len(files), "shapes,", len(names) - len(files), "aliases")
