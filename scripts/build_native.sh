#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OS="$(uname -s)"
INC="-Isrc/compiler -Isrc/runtime -Isrc/platform/unix -Isrc/platform/win32"
LIB=""
DL="-ldl"

case "$OS" in
    FreeBSD|OpenBSD|DragonFly)
        INC="$INC -I/usr/local/include"
        LIB="-L/usr/local/lib"
        DL=""
        ;;
    NetBSD)
        INC="$INC -I/usr/pkg/include -Wl,-R/usr/pkg/lib"
        LIB="-L/usr/pkg/lib"
        DL=""
        ;;
esac

mkdir -p build

CFLAGS="-O2 -std=gnu11 -fno-strict-aliasing -w $INC"
CXXFLAGS="-O2 -std=c++17 -w $INC"
GFX_CFLAGS="$CFLAGS $(pkg-config --cflags cairo pangocairo 2>/dev/null || true)"
GFX_LIBS="$(pkg-config --libs cairo pangocairo 2>/dev/null || echo '-lcairo -lpangocairo-1.0 -lpango-1.0 -lgobject-2.0')"

rm -f build/*.o build/libclouder.a

RT_MODS="clouder_ext clouder_gc clouder_http clouder_crypto clouder_files"
for m in $RT_MODS; do
    if [ -f "src/runtime/${m}.c" ]; then
        gcc $CFLAGS -c "src/runtime/${m}.c" -o "build/${m}.o"
    fi
done

cat <<'EOF' > build/cld_compat.c
#include "clouder_ext.h"
int cld_argc = 0;
char **cld_argv = 0;
const CldEntry std_functions[] = { { 0, 0, 0, 0 } };
EOF
gcc $CFLAGS -c build/cld_compat.c -o build/cld_compat.o

gcc $CFLAGS -c "src/platform/unix/clouder_unix.c" -o "build/clouder_unix.o"
gcc $GFX_CFLAGS -c "src/platform/unix/clouder_ui_unix.c" -o "build/clouder_ui_unix.o"
gcc $GFX_CFLAGS -c "src/platform/unix/clouder_gfx_unix.c" -o "build/clouder_gfx_unix.o"
g++ $CXXFLAGS $GFX_CFLAGS -c "src/platform/unix/clouder_gpu_unix.cpp" -o "build/clouder_gpu_unix.o"

ar rcs build/libclouder.a build/*.o

gcc $CFLAGS "src/compiler/clouderc.c" build/libclouder.a -o "build/clouderc" \
    $LIB -lstdc++ -lX11 -lGL $GFX_LIBS -lpthread -lm $DL

ln -sf build/clouderc clouderc

rm -f build/*.o build/libclouder.a build/cld_compat.c
echo "OK: build/clouderc ($OS)"
