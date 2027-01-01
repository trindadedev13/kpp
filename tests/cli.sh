#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Aquiles Trindade
#
# The commands of the executable: tests/cli.sh path/to/kpp
set -eu
kpp=$1
here=$(cd "$(dirname "$0")" && pwd)
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cd "$dir"

fail()
{
    echo "FAIL: $*"
    exit 1
}
# expect "text" command...
expect()
{
    want=$1
    shift
    got=$("$@" 2>&1) || true
    [ "$got" = "$want" ] || fail "$*: expected '$want', got '$got'"
}

expect "3" "$kpp" eval 'println(1 + 2)'
expect '["a", "b"]' "$kpp" -e 'println(args)' a b
"$kpp" help | grep -q bindgen || fail help
"$kpp" nothing > /dev/null 2>&1 && fail "unknown command"

# exit codes
set +e
"$kpp" eval 'exit(7)'; [ $? = 7 ] || fail "exit code"
"$kpp" eval '1 / 0' 2> /dev/null; [ $? = 1 ] || fail "error code"
set -e

# scripts
cat > script.kpp << 'K'
#!/usr/bin/env kpp
println(args.join("+"))
K
expect "x+-y" "$kpp" script.kpp x -y
expect "x" "$kpp" run script x
expect "5" sh -c "echo 'println(5)' | '$kpp' -"

# repl: an open block continues in the next line
expect "$(printf '3\n"ok"')" sh -c "printf 'work f(a)\n  a + 1\nend\nf(2)\n\"ok\"\n' | '$kpp' repl"

# new, test, build
"$kpp" new app > /dev/null
(cd app && expect "Hello, app!" "$kpp" main.kpp && "$kpp" test | grep -q "1 passed, 0 failed") || fail new
echo 'assert(false)' > app/tests/bad_test.kpp
(cd app && ! "$kpp" test > out && grep -q "1 passed, 1 failed" out) || fail "failed tests"
"$kpp" build app/main.kpp -o hello > /dev/null
rm -r app
expect "Hello, app!" ./hello

# check, fmt
printf 'if 1\n' > bad.kpp
"$kpp" check bad.kpp 2> /dev/null && fail check
printf 'work f(x) do\nif (x)\ndo\n1\nelse\n2\nend\n\n\n\nend\nwhile false do 1 end\n' > old.kpp
"$kpp" fmt --check old.kpp > /dev/null && fail "fmt --check"
"$kpp" fmt old.kpp > /dev/null
expect "$(printf 'work f(x)\n  if (x)\n    1\n  else\n    2\n  end\n\nend\nwhile false then 1 end')" cat old.kpp
"$kpp" fmt --check old.kpp || fail "fmt twice"

# ast, tokens
"$kpp" ast old.kpp | grep -q while || fail ast
"$kpp" tokens old.kpp | grep -q work || fail tokens

# bindgen
if command -v cc > /dev/null; then
    "$kpp" bindgen "$here/native/clib.h" --lib clib -o clib.kpp
    "$kpp" check clib.kpp || fail bindgen
    grep -q 'let COLOR_BLUE = 6' clib.kpp || fail "bindgen constants"
    grep -q 'let point_add = c::point_add' clib.kpp || fail "bindgen functions"
    ! grep -q 'clib_square' clib.kpp || fail "bindgen static functions"
fi
echo "cli ok"
