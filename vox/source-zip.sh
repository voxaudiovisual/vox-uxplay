#!/usr/bin/env bash
# Build the corresponding-source zip for one bundled vox-uxplay folder (GPLv3 section 6; HAL ruling:
# every binary ships with its source). The zip holds:
#
#   SOURCES.txt                        index: package, version, file, sha256
#   uxplay-<commit>.tar.gz             git archive of the exact UxPlay commit built
#   vox-build/                         the Vox workflow and build scripts that made the binary
#   vox-build/dns_sd.h                 the Apple dns_sd.h compiled in (Bonjour builds only)
#   msys2/<pkgbase>-<version>.src.tar.zst
#                                      the MSYS2 source archive of every package in MANIFEST.txt,
#                                      at the exact version shipped
#
# Any missing source archive fails the run: a binary never ships without its source.
#
# Usage (inside an MSYS2 UCRT64 shell):
#   source-zip.sh <uxplay-src> <vox-ci-checkout> <bundle-dir> <out-zip>
set -euo pipefail

SRC=$1
CI=$2
BUNDLE=$3
OUTZIP=$4
MIRROR=${MSYS2_SOURCES_URL:-https://repo.msys2.org/mingw/sources}

test -f "$BUNDLE/MANIFEST.txt" || { echo "no $BUNDLE/MANIFEST.txt" >&2; exit 1; }
WORK=$(mktemp -d)
STAGE="$WORK/$(basename "${OUTZIP%.zip}")"
mkdir -p "$STAGE/msys2" "$STAGE/vox-build"

COMMIT=$(git -C "$SRC" rev-parse HEAD)
git -C "$SRC" archive --format=tar.gz --prefix="uxplay-$COMMIT/" -o "$STAGE/uxplay-$COMMIT.tar.gz" "$COMMIT"
cp -r "$CI/vox" "$STAGE/vox-build/vox"
mkdir -p "$STAGE/vox-build/.github/workflows"
cp "$CI/.github/workflows/vox-windows.yml" "$STAGE/vox-build/.github/workflows/"
cp "$CI/VOX-BUILD.md" "$STAGE/vox-build/"
if [ -n "${BONJOUR_SDK_HOME:-}" ] && [ -f "$BONJOUR_SDK_HOME/Include/dns_sd.h" ]; then
  cp "$BONJOUR_SDK_HOME/Include/dns_sd.h" "$STAGE/vox-build/dns_sd.h"
fi

{
  echo "# Corresponding source for $(basename "$BUNDLE")"
  echo "# package  version  file  sha256"
  printf '%s  %s  %s  %s\n' vox-uxplay "$COMMIT" "uxplay-$COMMIT.tar.gz" "$(sha256sum "$STAGE/uxplay-$COMMIT.tar.gz" | cut -d' ' -f1)"
} > "$STAGE/SOURCES.txt"

missing=()
declare -A seen=()
for pkg in $(awk 'NR>1 && $2!="vox-uxplay" {print $2}' "$BUNDLE/MANIFEST.txt" | sort -u); do
  info=$(pacman -Qi "$pkg")
  base=$(awk -F': *' '/^Base /{print $2; exit}' <<<"$info")
  ver=$(awk -F': *' '/^Version /{print $2; exit}' <<<"$info")
  [ -n "$base" ] && [ -n "$ver" ] || { missing+=("$pkg (no Base or Version from pacman -Qi)"); continue; }
  # MSYS2 writes an epoch "1:2.3-1" as "1~2.3-1" in file names.
  file="$base-${ver//:/\~}.src.tar.zst"
  if [ -z "${seen[$file]:-}" ]; then
    seen[$file]=1
    if ! curl -fsSL --retry 3 --retry-delay 5 -o "$STAGE/msys2/$file" "$MIRROR/$file"; then
      rm -f "$STAGE/msys2/$file"
      missing+=("$pkg -> $MIRROR/$file")
      continue
    fi
  fi
  printf '%s  %s  %s  %s\n' "$pkg" "$ver" "msys2/$file" "$(sha256sum "$STAGE/msys2/$file" | cut -d' ' -f1)" >> "$STAGE/SOURCES.txt"
done
if [ "${#missing[@]}" -gt 0 ]; then
  echo "source archives missing:" >&2
  printf '  %s\n' "${missing[@]}" >&2
  exit 1
fi

mkdir -p "$(dirname "$OUTZIP")"
OUTABS=$(cd "$(dirname "$OUTZIP")" && pwd)/$(basename "$OUTZIP")
rm -f "$OUTABS"
# The archives are already compressed; store them.
(cd "$WORK" && zip -qr0 "$OUTABS" "$(basename "$STAGE")")
echo "source zip $OUTABS:"
ls -la "$OUTABS"
wc -l < "$STAGE/SOURCES.txt"
rm -rf "$WORK"
