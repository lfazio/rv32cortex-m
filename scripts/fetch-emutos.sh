#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fetch-emutos.sh - EmuTOS's ROMs for Atari's machines and Commodore's, into
# build/emutos.
#
# Atari's own TOS is not free to pass on; EmuTOS is, and is what the
# emulated machine is started with here (docs/frontend/atarist.md). It is a
# guest, as DOOM is: GPL-2.0 or later, its source at the address below, and
# nothing of it is in this tree nor consulted for it.
#
# The archives are pinned by their sums, so that a result names the ROM
# that produced it. One that is there already is not fetched again.
#
#   build/emutos/emutos-256k-1.4/etos256uk.img    a ROM of 256 KB, English
#   build/emutos/emutos-192k-1.4/etos192fr.img    one of 192, French
#   build/emutos/emutos-512k-1.4/etos512uk.img    one of 512, which knows an
#                                                 Atari TT and a Falcon too
#   build/emutos/emutos-amiga-rom-1.4/emutos-amiga.rom    one for an Amiga
#   build/emutos/emutos-amiga-floppy-1.4/emutos.adf       a disk that an Amiga's
#                                                 own ROM starts it from

set -eu

VERSION=1.4
FROM=https://sourceforge.net/projects/emutos/files/emutos/$VERSION
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/build/emutos

mkdir -p "$OUT"
cd "$OUT"
while read -r sum name; do
    zip=$name.zip
    [ -s "$zip" ] || curl -fsSL -A curl --max-time 300 -o "$zip" "$FROM/$zip/download"
    echo "$sum  $zip" | sha256sum -c --quiet || {
        echo "fetch-emutos: $OUT/$zip is not the file expected; delete it and try again" >&2
        exit 1
    }
    [ -d "$name" ] || unzip -q "$zip"
    echo "build/emutos/$name: $(find "$name" \( -name '*.img' -o -name '*.rom' -o -name '*.adf' \) | wc -l) images"
done <<END
aadd90cf0c99925d3f2943149dd51ee4deb6015aefe22ade4a5e6c04fb6f2e9d emutos-256k-$VERSION
59abac06a2d29b0864c5a7cfb2af65f022c337aed34188e174a9a08cc737e4bc emutos-192k-$VERSION
1ef7bd25f61bcfc66d19debc2f0ebb0d5e5ba811ccd7f0fddfcb105bb72d1663 emutos-512k-$VERSION
082020f71a56ef85bba0f1251fbb1c3dfc8d734f9811c3783b5bb59aa0b0d89c emutos-amiga-rom-$VERSION
1a0aa5abd74db9e18937628902cba84036abf9716ba48ad00b3cb7d0f1810de9 emutos-amiga-floppy-$VERSION
END
