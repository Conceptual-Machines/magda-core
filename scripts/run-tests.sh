#!/usr/bin/env bash
# Runs every Catch2 test executable the build lists (#3718) with the same arguments, and fails
# if any did. Usage: run-tests.sh <build dir> [Catch2 arguments...]
set -uo pipefail

build="${1:?Usage: run-tests.sh <build dir> [Catch2 arguments...]}"
shift
list="$build/tests/magda_test_executables.txt"
if [ ! -f "$list" ]; then
    echo "No $list: configure the build with MAGDA_BUILD_TESTS=ON" >&2
    exit 1
fi

# A filter that matches nothing in one executable may match in the next.
allow_none=""
if [ $# -gt 0 ]; then
    allow_none="--allow-running-no-tests"
fi

failed=""
while read -r name <&3; do
    [ -n "$name" ] || continue
    echo "=== $name"
    "$build/tests/$name" "$@" $allow_none || failed="$failed $name"
done 3< "$list"

if [ -n "$failed" ]; then
    echo "Failed:$failed" >&2
    exit 1
fi
