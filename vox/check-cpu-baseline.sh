#!/usr/bin/env bash
# Fail if a binary we compiled uses AVX, AVX2, AVX-512 or the non-AVX x86-64-v3 extras (BMI1, BMI2,
# LZCNT, MOVBE, ADX). MSYS2 UCRT64 shell (GNU
# objdump); it also runs with llvm-objdump output.
#
#   bash vox/check-cpu-baseline.sh FILE...
#
# Why: UxPlay's lib/CMakeLists.txt adds -march=native unless NO_MARCH_NATIVE is set, so a CI build
# took the runner's CPU features. vox-1.74-dev-13c7b87-1 carried AVX-512 (EVEX compares into %k
# mask registers) and crash-looped on SAT-0003 with 0xC000001D, STATUS_ILLEGAL_INSTRUCTION. The
# workflow now builds for x86-64-v2, and this check proves the result.
#
# It flags any instruction that names a %ymm, %zmm or %k mask register, any VEX-encoded
# (v-prefixed) instruction on %xmm, and these whole mnemonics: andn, bextr, blsi, blsmsk, blsr, bzhi,
# mulx, pdep, pext, rorx, sarx, shlx, shrx, lzcnt, movbe, adcx, adox. tzcnt is counted and printed as a note, not a failure (see TZCNT_NOTE). Only pass files we compile: the MSYS2 DLLs we bundle (FFmpeg,
# GStreamer, OpenSSL) carry AVX code paths behind a CPUID check, and that is fine.
set -euo pipefail

[ $# -ge 1 ] || { echo "usage: $0 FILE..." >&2; exit 2; }

# Whole mnemonic, after the address and any instruction prefix, followed by a blank or end of line.
V3_MNEMONICS=':[ \t]+((lock|rep|repz|repnz|repe|repne|bnd|notrack|data16|addr32|cs|ds|rex[.A-Z]*)[ \t]+)*(andn|bextr|blsi|blsmsk|blsr|bzhi|mulx|pdep|pext|rorx|sarx|shlx|shrx|lzcnt|movbe|adcx|adox)([ \t]|$)'

# tzcnt is a NOTE, not a failure. GCC emits F3 0F BC (rep bsf) on purpose for a count-trailing-zeros
# whose input is known non-zero (libmingwex __d2b_D2A, __strtodg, __trailz_D2A). Pre-BMI1 CPUs
# decode it as BSF, which gives the same answer for non-zero input, so it never faults. objdump
# prints F3 0F BC as tzcnt; this script reads mnemonics only (--no-show-raw-insn), so it cannot
# separate that encoding from a true BMI1 tzcnt and notes every tzcnt. lzcnt (F3 0F BD) decodes
# as BSR on old CPUs with a different result, so it still fails.
TZCNT_RE=':[ \t]+((lock|rep|repz|repnz|repe|repne|bnd|notrack|data16|addr32|cs|ds|rex[.A-Z]*)[ \t]+)*tzcnt([ \t]|$)'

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
  hits=$(awk -v v3="$V3_MNEMONICS" '
    /^[0-9a-f]+ <.*>:$/ { fn = $2; gsub(/[<>:]/, "", fn); next }
    /^ *[0-9a-f]+:/ {
      if ($0 ~ /%[yz]mm[0-9]/ || $0 ~ /%k[0-7]([^0-9a-z]|$)/ ||
          ($0 ~ /:[ \t]+v[a-z0-9]+[ \t]/ && $0 ~ /%xmm[0-9]/) || $0 ~ v3) print fn "\t" $0
    }' "$dis")
  tz=$(awk -v re="$TZCNT_RE" '
    /^[0-9a-f]+ <.*>:$/ { fn = $2; gsub(/[<>:]/, "", fn); next }
    /^ *[0-9a-f]+:/ && $0 ~ re { print fn }' "$dis")
  rm -f "$dis"
  tzn=0; [ -z "$tz" ] || tzn=$(printf '%s\n' "$tz" | wc -l | tr -d ' ')
  lzn=$(printf '%s\n' "$hits" | grep -cE '[ \t]lzcnt([ \t]|$)' || true)
  echo "check-cpu-baseline: $f note: $tzn tzcnt (F3 0F BC, rep bsf; harmless before BMI1), $lzn lzcnt"
  if [ "$tzn" -gt 0 ]; then
    echo "tzcnt functions (count):"
    printf '%s\n' "$tz" | sort | uniq -c | sort -rn | head -20
  fi
  if [ -z "$hits" ]; then
    echo "check-cpu-baseline: $f OK ($insns instructions, no AVX, AVX2, AVX-512 or x86-64-v3 extras)"
    continue
  fi
  n=$(printf '%s\n' "$hits" | wc -l | tr -d ' ')
  echo "::error::check-cpu-baseline: $f has $n AVX/AVX2/AVX-512/BMI/LZCNT/MOVBE/ADX instructions; it would crash on a CPU without them"
  echo "Functions (count):"
  printf '%s\n' "$hits" | cut -f1 | sort | uniq -c | sort -rn | head -20
  echo "First instructions:"
  printf '%s\n' "$hits" | head -10
  status=1
done
exit $status
