#!/bin/sh
# Build a Dreamcast Debug build of SRB2DC and smoke-test it in the
# GDB-enabled Flycast build.
#
# This is the canonical, known-good sequence documented in
# .github/copilot-instructions.md ("Build and validation" and "Debug with
# Flycast and GDB"). Prefer this script over re-deriving the commands by
# hand: it always cleans+rebuilds the exact bin/DC/Debug tree, stages the
# CDI with the correct asset file list (no /tmp staging, no ad hoc "-D"
# directory dumps), and writes output to the single fixed log/artifact
# paths the rest of the workflow expects.
#
# Usage:
#   scripts/dc-build-test.sh [VAR=value ...]
#
# Any "VAR=value" arguments are forwarded verbatim to both the `make clean`
# and `make` invocations, in addition to the always-on DC=1 DEBUGMODE=1
# DEBUG=1. This is how you select build variants documented in
# copilot-instructions.md, for example:
#
#   scripts/dc-build-test.sh                                   # plain PVR debug build
#   scripts/dc-build-test.sh DC_GLDC=1                         # vanilla OpenGL renderer (GLdc)
#   scripts/dc-build-test.sh NOHW=1                            # software renderer
#   scripts/dc-build-test.sh DC_RUNTIME_PROFILE=1 DC_PROFILE_SILENT=1
#   scripts/dc-build-test.sh DC_RUNTIME_PROFILE=1 DC_AUTOWALK_MAP01=1 \
#       DC_AUTOSTART_MAP01=1 DC_AUTOSTART_MAPNAME=MAP02 DC_PROFILE_SILENT=1
#
# Environment overrides:
#   JOBS             Parallel build jobs (default: all available CPU cores).
#   FLYCAST          Path to the GDB-enabled Flycast binary.
#   MKDCDISC         Path to the mkdcdisc CDI builder.
#   TEST_SECONDS     Duration of the headless smoke test, in seconds
#                     (default 20; recommended for quick iteration -- raise
#                     it for scenarios that need more in-level time, e.g.
#                     profiling runs). Exit status 124 from `timeout` is
#                     expected/healthy.
#   SKIP_BUILD       If set to 1, skip clean+build and just (re)package the
#                     CDI from the existing bin/DC/Debug/SRB2.elf and run
#                     the smoke test. Useful for re-testing without
#                     rebuilding when only staging/test parameters changed.
#   SKIP_TEST        If set to 1, build and stage the CDI but skip the
#                     Flycast smoke test.
#
# Artifacts (always overwritten, never copied elsewhere per
# copilot-instructions.md):
#   bin/DC/Debug/SRB2.elf, SRB2.elf.debug, SRB2.BIN, 1ST_READ.BIN  (build)
#   bin/DC/Debug/SRB2-debug.cdi                                    (disc image)
#   bin/DC/Debug/test.log                                          (smoke-test output)

set -e

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"

FLYCAST="${FLYCAST:-/home/ice/.copilot/session-state/8416d03a-cfde-4798-b8e7-7b271571eda2/files/flycast-gdb-src/build/flycast}"
MKDCDISC="${MKDCDISC:-/home/ice/mkdcdisc/builddir/mkdcdisc}"
TEST_SECONDS="${TEST_SECONDS:-20}"
SKIP_BUILD="${SKIP_BUILD:-0}"
SKIP_TEST="${SKIP_TEST:-0}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN)}"

MAKE_ARGS="DC=1 DEBUGMODE=1 DEBUG=1 $*"

if [ "$SKIP_BUILD" != "1" ]; then
	echo "==> Initializing KallistiOS environment"
	# shellcheck disable=SC1091
	. /opt/toolchains/dc/kos/environ.sh

	echo "==> make -C src $MAKE_ARGS clean"
	# shellcheck disable=SC2086
	make -C src $MAKE_ARGS clean

	echo "==> make -j$JOBS -C src $MAKE_ARGS"
	# shellcheck disable=SC2086
	make -j"$JOBS" -C src $MAKE_ARGS
else
	echo "==> SKIP_BUILD=1: reusing existing bin/DC/Debug/SRB2.elf"
fi

echo "==> Staging bin/DC/Debug/SRB2-debug.cdi"
"$MKDCDISC" \
	-e bin/DC/Debug/SRB2.elf \
	-f srb2.srb \
	-f zones.dta \
	-f sonic.plr \
	-f tails.plr \
	-f knux.plr \
	-f rings.wpn \
	-f drill.dta \
	-f soar.dta \
	-f music.dta \
	-d music \
	-d sfx \
	-p src/sdl/SRB2DC/IP.BIN \
	-n "Sonic Robo Blast 2" \
	-o bin/DC/Debug/SRB2-debug.cdi

if [ "$SKIP_TEST" = "1" ]; then
	echo "==> SKIP_TEST=1: CDI staged, skipping Flycast smoke test"
	exit 0
fi

echo "==> Running ${TEST_SECONDS}s headless smoke test (exit 124 = healthy timeout)"
set +e
timeout --signal=TERM "${TEST_SECONDS}s" "$FLYCAST" \
	-headless \
	-config config:Dynarec.Enabled=yes,config:Debug.GDBEnabled=yes,config:Debug.GDBPort=3263,config:Debug.GDBWaitForConnection=no,config:Debug.SerialConsoleEnabled=yes,config:Debug.FastForward=yes,rend:vsync=no \
	bin/DC/Debug/SRB2-debug.cdi \
	2>&1 | tee bin/DC/Debug/test.log
FLYCAST_STATUS=$?
set -e

echo "==> Checking bin/DC/Debug/test.log for crash evidence"
if grep -qiE "ASSERTION FAILURE|SH4 exception|I_Error|arch: aborting" bin/DC/Debug/test.log; then
	echo "!! Crash/error evidence found in bin/DC/Debug/test.log -- inspect it."
	exit 1
fi

if [ "$FLYCAST_STATUS" -ne 124 ] && [ "$FLYCAST_STATUS" -ne 0 ]; then
	echo "!! Flycast exited with unexpected status $FLYCAST_STATUS -- inspect bin/DC/Debug/test.log."
	exit "$FLYCAST_STATUS"
fi

echo "==> Smoke test passed. See bin/DC/Debug/test.log for full output."
