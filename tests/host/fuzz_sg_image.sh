#!/usr/bin/env bash
# Build and run the sg_image fuzzer (fuzz_sg_image.c) on Linux or WSL with
# gcc: AddressSanitizer, UBSan (every finding aborts), edge coverage.
#
#   ./fuzz_sg_image.sh OUTDIR [SECONDS] [JOBS]
#
# Runs JOBS processes per format (JPEG, PNG) for SECONDS each (default 660
# and 4) and prints one summary line per process. A crash leaves its input
# in OUTDIR/crash-*.
#
# SPDX-License-Identifier: AGPL-3.0
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
R="$(cd "$HERE/../.." && pwd)"
OUT="${1:?usage: fuzz_sg_image.sh OUTDIR [SECONDS] [JOBS]}"
SECS="${2:-660}"
JOBS="${3:-4}"
IMG="$R/components/sg_image"
IJ="$IMG/libjpeg-turbo/src"
mkdir -p "$OUT/obj"

SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g -O1"
INC="-DSG_IMAGE_HOST_MEM_HOOK -I $IMG/port -I $IJ -I $IMG/lodepng -I $IMG -I $IMG/include"
OBJ=""
for f in jdapimin wrapper/jdapistd-8 jdatasrc wrapper/jdcoefct-8 wrapper/jdcolor-8 wrapper/jddctmgr-8 jdhuff \
         jdinput wrapper/jdmainct-8 jdmarker jdmaster wrapper/jdmerge-8 jdphuff wrapper/jdpostct-8 \
         wrapper/jdsample-8 jerror wrapper/jidctint-8 wrapper/jidctred-8 jmemmgr jcomapi wrapper/jutils-8; do
    o="$OUT/obj/$(basename "$f").o"
    # shellcheck disable=SC2086
    gcc -c -w $SAN -fsanitize-coverage=trace-pc $INC "$IJ/$f.c" -o "$o"
    OBJ="$OBJ $o"
done
for f in sg_image sg_image_mem sg_jmem sg_jstubs sg_lodepng; do
    o="$OUT/obj/$f.o"
    # shellcheck disable=SC2086
    gcc -c -w $SAN -fsanitize-coverage=trace-pc $INC "$IMG/$f.c" -o "$o"
    OBJ="$OBJ $o"
done
# shellcheck disable=SC2086
gcc $SAN -I "$IMG/include" "$HERE/fuzz_sg_image.c" $OBJ -o "$OUT/fuzz_sg_image"

pids=()
for fmt in jpeg png; do
    for j in $(seq 1 "$JOBS"); do
        "$OUT/fuzz_sg_image" "$fmt" "$HERE/vectors/image" "$OUT" "$SECS" "$((j * 7919 + ${#fmt}))" \
            > "$OUT/$fmt-$j.out" 2> "$OUT/$fmt-$j.log" &
        pids+=($!)
    done
done
fail=0
for p in "${pids[@]}"; do wait "$p" || fail=1; done
cat "$OUT"/*.out
if [ "$fail" -ne 0 ] || ls "$OUT"/crash-* > /dev/null 2>&1; then
    echo "FAIL: see $OUT/*.log and $OUT/crash-*"
    exit 1
fi
echo "PASS"
