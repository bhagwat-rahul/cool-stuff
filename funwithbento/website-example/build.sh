#!/bin/sh
set -eu

cd "$(dirname "$0")"
sdl_flags=$(pkg-config --cflags --libs sdl3)
exec clang -std=c99 -Wno-typedef-redefinition main.c $sdl_flags \
  -Wl,-sectcreate,__TEXT,__bento_std,../bento/std.bento -o hello
