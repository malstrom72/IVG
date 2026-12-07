set -e

# Fuzzes QuickHashGen: for each seed, tests/QuickHashGenTest.node.js emits a C++
# program that looks up every generated string and many non-members. It is built
# with AddressSanitizer and UndefinedBehaviorSanitizer, so reads past a string and
# signed overflow fail the run. Override the compiler with CXX and the flags with
# CXXFLAGS (e.g. CXXFLAGS=-O2 to fuzz without sanitizers).

DIR="$(cd "$(dirname "$0")" && pwd)"
CXX="${CXX:-g++}"
CXXFLAGS="${CXXFLAGS:--O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
tmpdir="$(mktemp -d)"
trap "rm -rf '$tmpdir'" EXIT

seed="${1:-1}"
while true
do
echo "seed $seed"
node "$DIR/QuickHashGenTest.node.js" "$seed" >"$tmpdir/test.cpp"
$CXX $CXXFLAGS -o "$tmpdir/test" "$tmpdir/test.cpp"
"$tmpdir/test"
seed=$((seed+1))
done
