# Shared helpers for bundle-windows.sh and source-zip.sh (sourced, not run). MSYS2 UCRT64 shell.
#
# pkg_base / pkg_version read pacman's local database (desc %BASE% and %VERSION%), which is what
# names the package's source archive on the MSYS2 mirror:
#   https://repo.msys2.org/mingw/sources/<pkgbase>-<version>.src.tar.zst  (an epoch ":" becomes "~")
# src_archive downloads it once into MSYS2_SRC_CACHE and prints its path.
# extract_licenses copies the upstream license files out of a source archive.

MSYS2_SOURCES_URL=${MSYS2_SOURCES_URL:-https://repo.msys2.org/mingw/sources}
MSYS2_SRC_CACHE=${MSYS2_SRC_CACHE:-/tmp/vox-msys2-src}

_pkg_desc() {
  local pkg=$1 ver
  ver=$(pacman -Q "$pkg" 2>/dev/null | awk '{print $2}')
  [ -n "$ver" ] || return 1
  local f="/var/lib/pacman/local/$pkg-$ver/desc"
  [ -f "$f" ] || return 1
  printf '%s\n' "$f"
}

# The value under a %KEY% heading in pacman's desc file.
_desc_field() {
  awk -v k="%$2%" '$0==k {getline; print; exit}' "$1"
}

pkg_base() {
  local d b
  d=$(_pkg_desc "$1") || return 1
  b=$(_desc_field "$d" BASE)
  printf '%s\n' "${b:-$1}"
}

pkg_version() {
  local d
  d=$(_pkg_desc "$1") || return 1
  _desc_field "$d" VERSION
}

src_archive_name() {
  local base ver
  base=$(pkg_base "$1") || return 1
  ver=$(pkg_version "$1") || return 1
  printf '%s-%s.src.tar.zst\n' "$base" "${ver//:/\~}"
}

src_archive() {
  local name
  name=$(src_archive_name "$1") || return 1
  mkdir -p "$MSYS2_SRC_CACHE"
  if [ ! -s "$MSYS2_SRC_CACHE/$name" ]; then
    if ! curl -fsSL --retry 3 --retry-delay 5 -o "$MSYS2_SRC_CACHE/$name.part" "$MSYS2_SOURCES_URL/$name"; then
      rm -f "$MSYS2_SRC_CACHE/$name.part"
      echo "missing source archive $MSYS2_SOURCES_URL/$name" >&2
      return 1
    fi
    mv "$MSYS2_SRC_CACHE/$name.part" "$MSYS2_SRC_CACHE/$name"
  fi
  printf '%s\n' "$MSYS2_SRC_CACHE/$name"
}

_LICENSE_RE='^(COPYING|LICEN[CS]E|COPYRIGHT|UNLICENSE)([._-][^/]*)?$'

# extract_licenses <source-archive> <dest-dir>: copy the top-level license files of the upstream
# sources (inside the inner tarballs, or a git checkout) and any license files beside the
# PKGBUILD. Returns 1 when it finds none.
extract_licenses() {
  local archive=$1 dest=$2 tmp n=0
  tmp=$(mktemp -d)
  bsdtar -xf "$archive" -C "$tmp" || { rm -rf "$tmp"; return 1; }
  mkdir -p "$dest"
  # Files beside the PKGBUILD (some recipes carry the license text themselves).
  while IFS= read -r f; do
    cp "$f" "$dest/$(basename "$f")"
    n=$((n + 1))
  done < <(find "$tmp" -mindepth 2 -maxdepth 2 -type f | while IFS= read -r f; do basename "$f" | grep -Eiq "$_LICENSE_RE" && echo "$f"; done)
  # Upstream tarballs: license files at the top of the unpacked tree, or one level down.
  while IFS= read -r inner; do
    local tag entries
    tag=$(basename "$inner")
    entries=$(bsdtar -tf "$inner" 2>/dev/null | awk -F/ '(NF==2 || NF==3) && $NF!="" {print}' | while IFS= read -r e; do basename "$e" | grep -Eiq "$_LICENSE_RE" && echo "$e"; done || true)
    [ -n "$entries" ] || continue
    mkdir -p "$dest/$tag"
    while IFS= read -r e; do
      bsdtar -xOf "$inner" "$e" > "$dest/$tag/$(echo "$e" | tr '/' '_')" 2>/dev/null && n=$((n + 1))
    done <<<"$entries"
  done < <(find "$tmp" -type f \( -name '*.tar.*' -o -name '*.tgz' -o -name '*.tar' -o -name '*.zip' \) ! -name '*.sig' ! -name '*.asc')
  # Git sources ship as bare clones: read license files from the tree at HEAD.
  while IFS= read -r gd; do
    local repo
    repo=$(dirname "$gd")
    while IFS= read -r e; do
      mkdir -p "$dest/$(basename "$repo")"
      git --git-dir="$repo" show "HEAD:$e" > "$dest/$(basename "$repo")/$e" 2>/dev/null && n=$((n + 1))
    done < <(git --git-dir="$repo" ls-tree --name-only HEAD 2>/dev/null | grep -Ei "$_LICENSE_RE" || true)
  done < <(find "$tmp" -maxdepth 3 -name HEAD -type f)
  rm -rf "$tmp"
  find "$dest" -type f -size 0 -delete
  [ "$(find "$dest" -type f | wc -l)" -gt 0 ]
}
