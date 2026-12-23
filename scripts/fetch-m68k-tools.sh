#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fetch-m68k-tools.sh - a 68000 compiler and binutils, without root.
#
#   scripts/fetch-m68k-tools.sh
#
# `apt install gcc-m68k-linux-gnu` is the short way. This is for a machine
# where that is not yours to do: the same Debian packages, downloaded and
# unpacked under build/m68k-tools, with a wrapper in its bin/ for each
# tool. CMake looks there after PATH (tests/guest/CMakeLists.txt). Nothing
# is installed and nothing of it is in this tree.
#
# libgcc is left out on purpose: Debian's is built for a 68020, and
# -m68000 would link it all the same (tests/guest/m68k/rt.S).

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/build/m68k-tools
T=m68k-linux-gnu

for tool in apt-get apt-cache dpkg-deb; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "fetch-m68k-tools: no $tool: this needs a Debian or its like" >&2
        exit 2
    }
done

# gcc-m68k-linux-gnu depends on the version it stands for.
gcc=$(apt-cache depends gcc-$T | sed -n "s/.*Depends: \(gcc-[0-9]*-$T\)\$/\1/p" | head -n 1)
[ -n "$gcc" ] || {
    echo "fetch-m68k-tools: apt knows no gcc-$T (apt-get update?)" >&2
    exit 1
}
ver=${gcc#gcc-}
ver=${ver%%-*}

mkdir -p "$OUT/debs" "$OUT/root" "$OUT/bin"
cd "$OUT/debs"
apt-get download "$gcc" "$gcc-base" "cpp-$ver-$T" "binutils-$T"
for deb in *.deb; do
    dpkg-deb -x "$deb" "$OUT/root"
done

libs=$OUT/root/usr/lib/$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null ||
                         echo x86_64-linux-gnu)
wrap() { # name, program, arguments before the caller's
    printf '#!/bin/sh\nLD_LIBRARY_PATH=%s exec %s %s"$@"\n' \
        "$libs" "$OUT/root/usr/bin/$2" "$3" >"$OUT/bin/$T-$1"
    chmod +x "$OUT/bin/$T-$1"
}
for tool in ar as ld nm objcopy objdump readelf size; do
    wrap "$tool" "$T-$tool" ""
done
wrap gcc "$T-gcc-$ver" "-B$OUT/bin/ "

"$OUT/bin/$T-gcc" --version | head -n 1
"$OUT/bin/$T-as" --version | head -n 1
echo "in ${OUT#"$ROOT"/}/bin"
