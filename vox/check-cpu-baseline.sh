#!/usr/bin/env bash
# Fail if a binary we compiled uses AVX, AVX2 or AVX-512 instructions. MSYS2 UCRT64 shell (GNU
# objdump); it also runs with llvm-objdump output.
#
#   bash vox/check-cpu-baseline.sh FILE...
#
# Why: UxPlay's lib/CMakeLists.txt adds -march=native unless NO_MARCH_NATIVE is set, so a CI build
# took the runner's CPU features. vox-1.74-dev-13c7b87-1 carried AVX-512 (EVEX compares into %k
# mask registers) and crash-looped on SAT-0003 with 0xC000001D, STATUS_ILLEGAL_INSTRUCTION. The
# workflow now builds for x86-64-v2, and this check proves the result.
#
# It flags any instruction that names a %ymm, %zmm or %k mask register, and any VEX-encoded
# (v-prefixed) instruction on %xmm. Only pass files we compile: the MSYS2 DLLs we bundle (FFmpeg,
# GStreamer, OpenSSL) carry AVX code paths behind a CPUID check, and that is fine.
set -euo pipefail

[ $# -ge 1 ] || { echo "usage: $0 FILE..." >&2; exit 2; }

status=0
for f in "$@"; do
  [ -f "$f" ] || { echo "::error::check-cpu-baseline: $f not found"; status=1; continue; }
  dis=$(mktemp)
  objdump -d --no-show-raw-insn "$f" > "$dis"
  insns=$(grep -cE '^ *[0-9a-f]+:' "$dis" || true)
  # A tiny count means objdump read the file wrong; never pass on an empty disassembly.
  if [ "$insns" -lt 1000 ]; then
    echo "::error::check-cpu-baseline: $f disassembled to only $insns instructions"
    status=1; rm -f "$dis"; continue
  fi
  hits=$(awk '
    /^[0-9a-f]+ <.*>:$/ { fn = $2; gsub(/[<>:]/, "", fn); next }
    /^ *[0-9a-f]+:/ {
      if ($0 ~ /%[yz]mm[0-9]/ || $0 ~ /%k[0-7]([^0-9a-z]|$)/ ||
          ($0 ~ /:[ \t]+v[a-z0-9]+[ \t]/ && $0 ~ /%xmm[0-9]/)) print fn "\t" $0
    }' "$dis")
  rm -f "$dis"
  if [ -z "$hits" ]; then
    echo "check-cpu-baseline: $f OK ($insns instructions, no AVX, AVX2 or AVX-512)"
    continue
  fi
  n=$(printf '%s\n' "$hits" | wc -l | tr -d ' ')
  echo "::error::check-cpu-baseline: $f has $n AVX/AVX2/AVX-512 instructions; it would crash on a CPU without them"
  echo "Functions (count):"
  printf '%s\n' "$hits" | cut -f1 | sort | uniq -c | sort -rn | head -20
  echo "First instructions:"
  printf '%s\n' "$hits" | head -10
  status=1
done
exit $status
