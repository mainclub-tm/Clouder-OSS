#!/bin/sh
# Linux, Android (Termux) and FreeBSD, 64-bit:  sh build.sh
set -e
cd "$(dirname "$0")"
libs=""
[ "$(uname -s)" = "Linux" ] && libs="-ldl"
${CC:-cc} -O2 -std=gnu11 -fno-strict-aliasing -pthread ${CFLAGS} \
    clouder_core.c clouder_unix.c clouder_ext.c clouder_http.c clouder_crypto.c \
    clouder_files.c clouder_gc.c -o clouder $libs
echo "OK: ./clouder"
