#!/usr/bin/env bash
# Build Relate's C ABI static library out of the `relate` submodule.
#
# Produces relate/target/release/librelate_ffi.a, which CMakeLists.txt links
# into both the statically linked and the loadable extension. The submodule is
# pinned to a commit; a build here is reproducible from it.
#
# Prereqs: cargo + rustup (the submodule's rust-toolchain.toml pins the channel,
# and rustup will fetch it).
set -euo pipefail
cd "$(dirname "$0")/.."

if [ ! -f relate/Cargo.toml ]; then
  echo "the relate submodule is not checked out — run: git submodule update --init relate" >&2
  exit 1
fi

# Rust release builds carry symbols a static library does not need to ship; the
# linker copies them into the extension. Strip at build time rather than after,
# so the archive and the artifact agree.
export CARGO_PROFILE_RELEASE_STRIP="${CARGO_PROFILE_RELEASE_STRIP:-symbols}"
export CARGO_PROFILE_RELEASE_DEBUG="${CARGO_PROFILE_RELEASE_DEBUG:-false}"

echo "==> cargo build --release -p relate-ffi (first build is slow)"
cd relate
cargo build --release -p relate-ffi

LIB="$(pwd)/target/release/librelate_ffi.a"
if [ ! -f "$LIB" ]; then
  echo "expected $LIB — the build reported success without it" >&2
  exit 1
fi
echo "==> $LIB ($(du -h "$LIB" | cut -f1))"
