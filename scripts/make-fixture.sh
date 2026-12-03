#!/usr/bin/env bash
# Write the test store test/data/social.rl.
#
# tools/make-fixture.c is compiled against Relate's own C ABI and linked against
# the same static library the extension links, so the fixture is written by
# exactly the code that reads it back. Run it when the fixture needs to change;
# the .rl file is committed, and the tests read it.
set -euo pipefail
cd "$(dirname "$0")/.."

LIB="relate/target/release/librelate_ffi.a"
if [ ! -f "$LIB" ]; then
  echo "missing $LIB — run: make relate-lib" >&2
  exit 1
fi

OUT="$(mktemp -d)/make-fixture"
CC="${CC:-clang}"

case "$(uname -s)" in
Darwin)
  "$CC" -O1 -I relate/surfaces/relate-ffi/include tools/make-fixture.c "$LIB" \
    -framework Security -framework CoreFoundation -framework SystemConfiguration -o "$OUT"
  ;;
*)
  "$CC" -O1 -I relate/surfaces/relate-ffi/include tools/make-fixture.c "$LIB" \
    -lpthread -ldl -lm -o "$OUT"
  ;;
esac

mkdir -p test/data
rm -f test/data/social.rl test/data/social.rl-*
"$OUT" test/data/social.rl
