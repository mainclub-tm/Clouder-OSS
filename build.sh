#!/bin/sh
# Linux, Android (Termux), FreeBSD, OpenBSD, NetBSD, DragonFly BSD; x86-64 only:  sh build.sh
# Makes ./clouderc. It contains the runtime and needs no gcc to build programs.
set -e
cd "$(dirname "$0")"
case "$(uname -m)" in x86_64|amd64) ;; *) echo "clouderc needs an x86-64 computer"; exit 1 ;; esac
libs=""
case "$(uname -s)" in
    Linux) libs="-ldl" ;;
    # the generated code has no endbr64 marks, so branch tracking must be off
    OpenBSD) libs="-Wl,-z,nobtcfi" ;;
esac
flags="-O2 -std=gnu11 -fno-strict-aliasing -pthread ${CFLAGS}"
objs=""
for m in clouder_unix clouder_ext clouder_http clouder_crypto clouder_files clouder_gc clouder_std; do
    ${CC:-cc} $flags -c $m.c -o $m.o
    objs="$objs $m.o"
done
rm -f libclouder.a
${AR:-ar} rcs libclouder.a $objs
${CC:-cc} $flags -w clouderc.c libclouder.a -o clouderc $libs
rm -f $objs libclouder.a clouder_rt.o
echo "OK: ./clouderc"
