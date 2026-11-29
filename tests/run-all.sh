#!/bin/sh
# 旧测试会在源码旁生成文件，每次运行使用独立的测试目录。
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$root/build/tests"
run=$(mktemp -d "$root/build/tests/run.XXXXXXXX")
trap 'rm -rf "$run"' EXIT
cp -R "$root/tests" "$run/tests"
for path in "$root"/*; do
    case ${path##*/} in build|tests) continue ;; esac
    ln -s "$path" "$run/"
done
cd "$run"
mkdir -p tmp build
export TMPDIR="$run/tmp" PYTHONDONTWRITEBYTECODE=1 CLANG_MODULE_CACHE_PATH="$run/tmp/clang"
log="$run/tmp/test.log"
fail=0
for t in tests/*/*.py; do
    if python3 "$t" >"$log" 2>&1; then
        echo "PASS $t"
    else
        echo "FAIL $t"; cat "$log"; fail=1
    fi
done
for t in tests/scan/run.sh tests/diagnostics/grab-logs-test.sh; do
    if bash "$t" >"$log" 2>&1; then
        echo "PASS $t"
    else
        echo "FAIL $t"; cat "$log"; fail=1
    fi
done
exit "$fail"
