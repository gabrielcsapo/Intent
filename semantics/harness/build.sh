#!/bin/sh
# Build the reference tool in every configuration the differential run compares.
# Usage: build.sh REF_DIR OUT_DIR [EXTRA_CFLAGS]   (writes OUT_DIR/<config>/intent-ref)
set -e
REF=$1; OUT=$2; EXTRA=$3
BASE="-std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-clobbered -D_GNU_SOURCE $EXTRA"
build() {   # name compiler flags...
  name=$1; cc=$2; shift 2
  if ! command -v "$cc" >/dev/null 2>&1; then echo "skip $name: no $cc"; return; fi
  mkdir -p "$OUT/$name"
  if "$cc" $BASE "$@" -o "$OUT/$name/intent-ref" "$REF"/*.c -lpthread -ldl 2>"$OUT/$name/build.log"; then
    echo "built $name"
  else
    echo "FAILED $name (see $OUT/$name/build.log)"; rm -f "$OUT/$name/intent-ref"
  fi
}
build gcc-O0   gcc   -O0
build gcc-O2   gcc   -O2
build clang-O2 clang -O2
build gcc-asan gcc   -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
# rule S18: every body compiled to LLVM IR with clang before the program runs
if command -v clang >/dev/null 2>&1; then build native gcc -O2 -DINTENT_NATIVE -rdynamic; else echo "skip native: no clang"; fi
# rule S12: the same tool with every contract skipped, which only the harness's part 5 uses
build unchecked gcc  -O2 -DINTENT_UNCHECKED
