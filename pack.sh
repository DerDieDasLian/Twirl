#!/bin/sh
# Builds the files of a release into dist/: the package for install.sh and the updater, and the checksums.
# Run it on the oldest system you want to support (the release uses Debian 12). It then runs on everything newer.
set -eu
cd "$(dirname "$0")"
name=twirl-linux-$(uname -m).tar.gz
make
rm -rf dist
mkdir -p dist/twirl/build
cp build/twirl dist/twirl/build/
strip dist/twirl/build/twirl
cp -r twirl twirl-settings tools data VERSION LICENSE NOTICE README.md CHANGELOG.md THIRD_PARTY.md dist/twirl/
rm -rf dist/twirl/tools/__pycache__
tar -C dist --owner=0 --group=0 --format=ustar -czf "dist/$name" twirl
rm -rf dist/twirl
cd dist
sha256sum "$name" > SHA256SUMS
