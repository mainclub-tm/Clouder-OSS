#!/bin/sh
# Compiles each test and compares output and exit code with the .out file.
cd "$(dirname "$0")"
tmp=$(mktemp -d); fail=0
for f in *.cld errors/*.cld; do
    out=${f%.cld}.out
    [ -f "$out" ] || continue
    if ! ../clouderc "$f" -o "$tmp/p" 2>"$tmp/log"; then echo "BUILD FAIL $f"; cat "$tmp/log"; fail=1; continue; fi
    { "$tmp/p" </dev/null 2>&1; echo "exit $?"; } > "$tmp/out"
    if cmp -s "$tmp/out" "$out"; then echo "ok   $f"; else echo "DIFF $f"; diff "$out" "$tmp/out" | head; fail=1; fi
    rm -f "$tmp/p"
done
rm -rf "$tmp"; exit $fail
