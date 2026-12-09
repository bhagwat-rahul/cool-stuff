#!/bin/sh
set -eu

cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# bento.h is generated, not checked into upstream main.
git clone --quiet --depth 1 --branch main https://github.com/shokado/shokado.git "$tmp/shokado"
make -C "$tmp/shokado" unified
mkdir -p bento
cp "$tmp/shokado/bento.h" "$tmp/shokado/std/std.bento" bento/
printf 'Installed bento.h and std.bento from shokado/main (%s)\n' "$(git -C "$tmp/shokado" rev-parse --short HEAD)"
