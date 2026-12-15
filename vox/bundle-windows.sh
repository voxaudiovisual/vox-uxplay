#!/usr/bin/env bash
# Bundle a built uxplay.exe with the MSYS2 UCRT64 runtime it needs, in a folder that runs on a
# Windows box with no MSYS2 installed:
#
#   <out>/
#     bin/uxplay.exe, bin/gst-inspect-1.0.exe, bin/*.dll      (exe and every DLL they load)
#     lib/gstreamer-1.0/libgst*.dll                           (the minimal plugin set below)
#     libexec/gstreamer-1.0/gst-plugin-scanner.exe
#     licenses/<package>/...                                  (license texts of every package shipped)
#     LICENSE.UxPlay.txt  SOURCE.txt  MANIFEST.txt  PLUGINS.txt
#
# GStreamer on Windows finds plugins and the scanner relative to libgstreamer-1.0-0.dll
# (../lib/gstreamer-1.0 and ../libexec/gstreamer-1.0), so the layout must stay as above.
#
# Usage (inside an MSYS2 UCRT64 shell): bundle-windows.sh <uxplay-src> <out-dir> <ref> <mdns>
set -euo pipefail

SRC=$1
OUT=$2
REF=$3
MDNS=$4
# The build name (for example 1.74-dev-mdnsd), used to name the matching source zip.
NAME=${5:-$(basename "$OUT" | sed -e 's/^vox-uxplay-//' -e 's/-win-x64$//')}
PREFIX=${MINGW_PREFIX:-/ucrt64}
PLUGDIR="$PREFIX/lib/gstreamer-1.0"

# The minimal plugin set. Each line: the plugin DLL, then the elements UxPlay uses from it.
# Keep VOX-BUILD.md's table in step with this list.
PLUGINS=(
  "libgstcoreelements.dll      queue capsfilter fakesink"
  "libgstapp.dll               appsrc"
  "libgsttypefindfunctions.dll (typefinders for decodebin)"
  "libgstplayback.dll          decodebin"
  "libgstvideoparsersbad.dll   h264parse h265parse"
  "libgstd3d11.dll             d3d11h264dec d3d11h265dec d3d11videosink"
  "libgstd3d12.dll             d3d12h264dec d3d12h265dec d3d12videosink"
  "libgstlibav.dll             avdec_h264 avdec_h265 avdec_aac avdec_alac"
  "libgstvideoconvertscale.dll videoconvert videoscale"
  "libgstvideofilter.dll       videoflip"
  "libgstautodetect.dll        autovideosink autoaudiosink"
  "libgstaudioconvert.dll      audioconvert"
  "libgstaudioresample.dll     audioresample"
  "libgstvolume.dll            volume"
  "libgstlevel.dll             level"
  "libgstwasapi.dll            wasapisink"
  "libgstwasapi2.dll           wasapi2sink"
  "libgstdirectsound.dll       directsoundsink"
  "libgstrtp.dll               rtph264pay rtph265pay rtpL16pay"
  "libgstudp.dll               udpsink"
  "libgstjpeg.dll              jpegdec"
  "libgstimagefreeze.dll       imagefreeze"
  "libgstpango.dll             textoverlay"
)

BUILD="$SRC/build"
test -x "$BUILD/uxplay.exe" || { echo "no $BUILD/uxplay.exe" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/bin" "$OUT/lib/gstreamer-1.0" "$OUT/libexec/gstreamer-1.0" "$OUT/licenses"

cp "$BUILD/uxplay.exe" "$OUT/bin/"
cp "$PREFIX/bin/gst-inspect-1.0.exe" "$OUT/bin/"
SCANNER=$(find "$PREFIX/libexec" -name 'gst-plugin-scanner.exe' | head -n1)
test -n "$SCANNER" || { echo "gst-plugin-scanner.exe not found under $PREFIX/libexec" >&2; exit 1; }
cp "$SCANNER" "$OUT/libexec/gstreamer-1.0/"

: > "$OUT/PLUGINS.txt"
for line in "${PLUGINS[@]}"; do
  dll=${line%% *}
  if [ ! -f "$PLUGDIR/$dll" ]; then
    echo "missing plugin $PLUGDIR/$dll" >&2
    exit 1
  fi
  cp "$PLUGDIR/$dll" "$OUT/lib/gstreamer-1.0/"
  echo "$line" >> "$OUT/PLUGINS.txt"
done

# Every DLL any shipped binary loads from the MSYS2 prefix, transitively (ldd walks the tree).
deps_of() {
  ldd "$1" | awk '{print $3}' | grep -i "^$PREFIX/bin/.*\.dll$" || true
}
DEPS=$(mktemp)
{
  deps_of "$OUT/bin/uxplay.exe"
  deps_of "$OUT/bin/gst-inspect-1.0.exe"
  deps_of "$OUT/libexec/gstreamer-1.0/gst-plugin-scanner.exe"
  for p in "$OUT"/lib/gstreamer-1.0/*.dll; do deps_of "$p"; done
} | sort -u > "$DEPS"
while read -r dll; do
  cp "$dll" "$OUT/bin/"
done < "$DEPS"

# Unresolved imports would show as "not found"; fail the build rather than ship a broken folder.
missing=0
for f in "$OUT"/bin/*.exe "$OUT"/bin/*.dll "$OUT"/lib/gstreamer-1.0/*.dll "$OUT"/libexec/gstreamer-1.0/*.exe; do
  # A Bonjour build imports dnssd.dll, which the Apple Bonjour service installs on the box.
  unresolved=$(ldd "$f" | grep 'not found' | grep -vi 'dnssd\.dll' || true)
  if [ -n "$unresolved" ]; then
    echo "unresolved import in $f:" >&2
    echo "$unresolved" >&2
    missing=1
  fi
done
if [ "$missing" = 1 ]; then exit 1; fi

# MANIFEST: every shipped file with the MSYS2 package (and version) it came from.
{
  echo "# file  package  version   (MSYS2 $(uname -r), built $(date -u +%Y-%m-%dT%H:%M:%SZ))"
  for f in "$OUT"/bin/*.dll "$OUT"/bin/gst-inspect-1.0.exe "$OUT"/lib/gstreamer-1.0/*.dll "$OUT"/libexec/gstreamer-1.0/*.exe; do
    rel=${f#"$OUT"/}
    case "$rel" in
      bin/*) orig="$PREFIX/bin/$(basename "$f")" ;;
      lib/*) orig="$PLUGDIR/$(basename "$f")" ;;
      libexec/*) orig="$SCANNER" ;;
    esac
    owner=$(pacman -Qoq "$orig" 2>/dev/null || echo unknown)
    ver=$(pacman -Q "$owner" 2>/dev/null | awk '{print $2}' || true)
    echo "$rel  $owner  ${ver:-?}"
  done
  echo "bin/uxplay.exe  vox-uxplay  $REF"
} > "$OUT/MANIFEST.txt"

# License texts of every package shipped. MSYS2 installs them under share/licenses/, named by the
# package name or its pkgbase, with or without the mingw-w64-ucrt-x86_64- / mingw-w64- prefix.
# Many packages under a standard license (GPL, LGPL, MIT, BSD) install none; for those we take the
# upstream license files out of the package's MSYS2 source archive (the same archive the source zip
# ships) and note where they came from. A shipped file with no owning package, or a package with no
# license found either way, fails the bundle: we never ship a binary without its license.
. "$(dirname "$0")/msys2-lib.sh"
if awk 'NR>1 && $2=="unknown"' "$OUT/MANIFEST.txt" | grep -q .; then
  echo "files with no owning MSYS2 package (no license can be found for them):" >&2
  awk 'NR>1 && $2=="unknown" {print "  " $1}' "$OUT/MANIFEST.txt" >&2
  exit 1
fi
nolicense=()
for pkg in $(awk 'NR>1 && $2!="vox-uxplay" {print $2}' "$OUT/MANIFEST.txt" | sort -u); do
  base=$(pkg_base "$pkg" || true)
  dest="$OUT/licenses/${pkg#mingw-w64-ucrt-x86_64-}"
  found=""
  for name in "${pkg#mingw-w64-ucrt-x86_64-}" "$pkg" "${base#mingw-w64-}" "$base"; do
    [ -n "$name" ] || continue
    d="$PREFIX/share/licenses/$name"
    if [ -d "$d" ] && [ -n "$(ls -A "$d")" ]; then
      mkdir -p "$dest"
      cp -r "$d"/. "$dest/"
      found="share/licenses/$name"
      break
    fi
  done
  if [ -z "$found" ]; then
    archive=$(src_archive "$pkg" || true)
    if [ -n "$archive" ] && extract_licenses "$archive" "$dest"; then
      found="source archive $(basename "$archive")"
      printf 'No license folder is installed by %s %s.\nThese files come from its MSYS2 source archive,\n%s/%s\n' \
        "$pkg" "$(pkg_version "$pkg")" "$MSYS2_SOURCES_URL" "$(basename "$archive")" > "$dest/FROM-SOURCE-ARCHIVE.txt"
    fi
  fi
  if [ -z "$found" ]; then
    nolicense+=("$pkg (pkgbase ${base:-?})")
  else
    echo "license: $pkg <- $found"
  fi
done
if [ "${#nolicense[@]}" -gt 0 ]; then
  echo "shipped packages with no license under $PREFIX/share/licenses or in their source archive:" >&2
  printf '  %s\n' "${nolicense[@]}" >&2
  exit 1
fi
cp "$SRC/LICENSE" "$OUT/LICENSE.UxPlay.txt"

COMMIT=$(git -C "$SRC" rev-parse HEAD)
DESCRIBE=$(git -C "$SRC" describe --tags --always 2>/dev/null || echo "$COMMIT")
VERSION_LINE=$("$OUT/bin/uxplay.exe" -v 2>&1 | head -n1 | tr -d '\r' || true)
cat > "$OUT/SOURCE.txt" <<EOF
Vox build of UxPlay (GPLv3) for Windows x64.

uxplay.exe:   $VERSION_LINE
Source:       https://github.com/voxaudiovisual/vox-uxplay (public fork of https://github.com/FDH2/UxPlay)
Ref built:    $REF
Commit:       $COMMIT ($DESCRIBE)
Discovery:    $MDNS $( [ "$MDNS" = bonjour ] && echo '(needs the Apple Bonjour service, dnssd.dll, on the box)' || echo '(UxPlay lib/mdnsd, no Bonjour needed)')
Built by:     .github/workflows/vox-windows.yml and vox/bundle-windows.sh in that repository.

Third-party runtime: the DLLs, GStreamer plugins and tools in bin/, lib/ and libexec/ are
unmodified MSYS2 UCRT64 packages. MANIFEST.txt lists each file with its package and version;
licenses/ holds each package's license texts. Their source is at
https://github.com/msys2/MINGW-packages (build recipes) and https://repo.msys2.org/mingw/sources/
(source archives, by package and version).

Corresponding source: every copy of this folder ships with its source zip,
vox-uxplay-${NAME}-win-x64-source.zip, made by the same CI run. It holds the exact UxPlay commit
above, the Vox build scripts and workflow, and the MSYS2 source archive of every package in
MANIFEST.txt at the exact version shipped (SOURCES.txt indexes them with SHA-256).
EOF

echo "bundled $OUT:"
du -sh "$OUT"
ls "$OUT/bin" | wc -l
