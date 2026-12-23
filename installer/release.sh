#!/bin/sh
# release.sh VERSION: makes dist/gbtvg-stylized-VERSION.zip, the kit with gbinstall.exe and the pinned packages
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
[ -n "$1" ] || { echo "usage: release.sh VERSION" >&2; exit 2; }
R=$(cd "$(dirname "$0")/.." && pwd)
NAME=gbtvg-stylized-$1
DIST=${DIST:-$R/dist}
PKG=$DIST/packages
S=$DIST/$NAME
[ ! -e "$S" ] && [ ! -e "$S.zip" ] || { echo "$S or $S.zip exists already" >&2; exit 1; }
mkdir -p "$PKG" "$S/packages"

# The kit: the committed files of HEAD only, so stray local files never ship.
git -C "$R" archive HEAD | tar -x -C "$S"
OUT="$DIST/build-$1" sh "$S/installer/build_gbinstall.sh" >/dev/null
cp "$DIST/build-$1/gbinstall.exe" "$S/"

# The pinned downloads, checked against tools.lock.
grep -v '^#' "$R/installer/tools.lock" | while read -r name ver url sha size; do
    [ -n "$name" ] || continue
    f=$PKG/${url##*/}
    if [ ! -f "$f" ] || [ "$(sha256sum "$f" | cut -d' ' -f1)" != "$sha" ]; then
        echo "downloading $name $ver"
        curl -fsSL -o "$f.part" "$url"
        [ "$(sha256sum "$f.part" | cut -d' ' -f1)" = "$sha" ] || { echo "$name: SHA-256 does not match" >&2; exit 1; }
        mv "$f.part" "$f"
    fi
    cp "$f" "$S/packages/"
done

(cd "$DIST" && zip -qr "$NAME.zip" "$NAME")
echo "$S.zip"
