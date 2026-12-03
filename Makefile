PROJ_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
EXT := $(PROJ_DIR)build/release/extension/relate/relate.duckdb_extension
CLI := $(shell test -x $(PROJ_DIR)build/release/duckdb && echo $(PROJ_DIR)build/release/duckdb || command -v duckdb)
RELATE_LIB := $(PROJ_DIR)relate/target/release/librelate_ffi.a

# Stamp the build with the released DuckDB version we vendor (duckdb/CMakeLists.txt reads
# DUCKDB_VERSION from the environment). Without this a build off the v2.0.1 tag is a
# "dev" build: the engine reports its source id and the extension footer records that
# id, so the artifact only loads into a binary built from the same checkout.
DUCKDB_VERSION ?= v2.0.1
export DUCKDB_VERSION

EXT_NAME=relate
EXT_CONFIG=${PROJ_DIR}extension_config.cmake

include extension-ci-tools/makefiles/duckdb_extension.Makefile

.DEFAULT_GOAL := help
.PHONY: help doctor smoke check remote-test relate-lib fixture

# ── Relate's static library is a prerequisite, not a step to remember ──
relate-lib: $(RELATE_LIB)
$(RELATE_LIB):
	@$(PROJ_DIR)scripts/build-relate.sh

fixture: relate-lib
	@$(PROJ_DIR)scripts/make-fixture.sh

release: relate-lib
debug: relate-lib
test: relate-lib
test_fixture: relate-lib
	@$(PROJ_DIR)scripts/make-fixture.sh

release: relate-lib

help:
	@printf '\n  duckdb-relate — Cypher over a Relate store, on disk or over HTTP\n\n'
	@printf '  make check        relate lib + release build + in-process tests (the one command that means "green")\n'
	@printf '  make test         the fast half: sqllogictest against the built artifact\n'
	@printf '  make remote-test  the round trip against a real host: starts ../durelate and drives it\n'
	@printf '  make smoke        load the artifact and call relate_version()\n\n'
	@printf '  make release      build DuckDB + the loadable extension (first build is slow)\n'
	@printf '  make relate-lib   build Relate'"'"'s C ABI static library out of the submodule\n'
	@printf '  make fixture      rewrite test/data/social.rl (the file the file tests read)\n'
	@printf '  make doctor       toolchain, submodule pins, and built-artifact check\n\n'

doctor:
	@printf '\n  duckdb-relate doctor\n'
	@printf '  %-16s' cmake; command -v cmake >/dev/null 2>&1 && cmake --version | head -1 || echo "MISSING — brew install cmake"
	@printf '  %-16s' ninja; command -v ninja >/dev/null 2>&1 && ninja --version || echo "missing (make release falls back to make; ninja is faster)"
	@printf '  %-16s' c++; (c++ --version 2>/dev/null | head -1) || echo "MISSING"
	@printf '  %-16s' cargo; command -v cargo >/dev/null 2>&1 && cargo --version || echo "MISSING — https://rustup.rs"
	@printf '  %-16s' duckdb; (git -C $(PROJ_DIR)duckdb describe --tags --always 2>/dev/null) || echo "submodule not checked out"
	@printf '  %-16s' ci-tools; (git -C $(PROJ_DIR)extension-ci-tools log --oneline -1 2>/dev/null) || echo "submodule not checked out"
	@printf '  %-16s' relate; (git -C $(PROJ_DIR)relate log --oneline -1 2>/dev/null) || echo "submodule not checked out"
	@printf '  %-16s' relate-lib; test -f $(RELATE_LIB) && echo "$(RELATE_LIB)" || echo "not built — run: make relate-lib"
	@printf '  %-16s' extension; test -f $(EXT) && echo "$(EXT)" || echo "not built — run: make release"
	@printf '\n'

smoke:
	@test -f $(EXT) || { echo "no extension at $(EXT) — run: make release"; exit 1; }
	@test -n "$(CLI)" || { echo "no duckdb CLI — run: make release (or put duckdb on PATH)"; exit 1; }
	@out=$$($(CLI) -unsigned -noheader -list -c "LOAD '$(EXT)'; SELECT relate_version();" 2>&1) \
	  && echo "$$out" | grep -q 'duckdb-relate' \
	  || { echo "smoke FAILED:"; echo "$$out" | head -5; exit 1; }
	@out=$$($(CLI) -unsigned -noheader -list -c "LOAD '$(EXT)'; SELECT * FROM cypher(':memory:', 'RETURN 1 + 2 AS sum');" 2>&1) \
	  && echo "$$out" | grep -qx '3' \
	  || { echo "smoke FAILED (cypher):"; echo "$$out" | head -5; exit 1; }
	@echo "smoke ok: the extension loads, answers relate_version(), and runs Cypher"

# Not part of `check`: it needs a durelate checkout and opens a socket, so it is
# a thing you ask for rather than a thing you get by accident.
remote-test:
	@test -f $(EXT) || { echo "no extension at $(EXT) — run: make release"; exit 1; }
	@$(PROJ_DIR)test/remote/run.sh

check: relate-lib release test smoke
	@printf '\nALL GREEN — relate static lib, release build, in-process tests, smoke\n\n'
