#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
component=$(dirname "$here")
headers=${1:-"$component/../simplego_core/include"}
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT HUP INT TERM
flags='-Wall -Wextra -Werror -pedantic'
${CC:-cc} -std=c11 $flags -I"$headers" -I"$component/include" -c "$component/sg_tor_stub.c" -o "$build/stub.o"
# Enforce the stub's dependency boundary before executing either test.
symbols=$(nm -u -j "$build/stub.o")
for symbol in $symbols; do
    case "$symbol" in
        memcpy|memset) ;;
        *) echo "FAIL: unexpected external symbol: $symbol" >&2; exit 1 ;;
    esac
done
echo 'PASS: stub object has only permitted external references'
${CC:-cc} -std=c11 $flags -I"$headers" -I"$component/include" "$here/test_stub.c" "$build/stub.o" -o "$build/test_stub"
"$build/test_stub"
# C++ consumers must see the same C linkage and public declarations.
printf '%s\n' '#include "sg_tor.h"' '#include "sg_entropy.h"' '#include "sg_time.h"' 'int main() { return sg_tor_stub_transport()->api_version == 1 ? 0 : 1; }' > "$build/smoke.cpp"
${CXX:-c++} -std=c++17 $flags -I"$headers" -I"$component/include" "$build/smoke.cpp" "$build/stub.o" -o "$build/smoke"
"$build/smoke"
echo 'PASS: C++17 linkage smoke test'
