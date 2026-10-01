#!/bin/sh
# Build a Dreamcast Debug (default) or Release (RELEASE=1) build of SRB2DC
# and smoke-test it in the GDB-enabled Flycast build.
#
# This is the canonical, known-good sequence documented in
# .github/copilot-instructions.md ("Build and validation" and "Debug with
# Flycast and GDB"). Prefer this script over re-deriving the commands by
# hand: it always cleans+rebuilds the exact bin/DC/Debug (or Release) tree, stages the
# CDI with the correct asset file list (no /tmp staging, no ad hoc "-D"
# directory dumps), and writes output to the single fixed log/artifact
# paths the rest of the workflow expects.
#
# Usage:
#   scripts/dc-build-test.sh [VAR=value ...]
#
# Any "VAR=value" arguments are forwarded verbatim to both the `make clean`
# and `make` invocations, in addition to the always-on DC=1 (plus
# DEBUGMODE=1 DEBUG=1 for Debug builds). This is how you select build variants documented in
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
#   RELEASE          If set to 1, build a Release build (no DEBUGMODE) into
#                     bin/DC/Release and stage bin/DC/Release/SRB2-release.cdi.
#                     Only use when a release build is explicitly requested.
#   JOBS             Parallel build jobs (default: all available CPU cores).
#   FLYCAST          Path to the GDB-enabled Flycast binary.
#   MKDCDISC         Path to the mkdcdisc CDI builder.
#
# Flycast always runs with its Vulkan renderer (config:pvr.rend=4).
#   TEST_SECONDS     Duration of the headless smoke test, in seconds
#                     (default 20; recommended for quick iteration -- raise
#                     it for scenarios that need more in-level time, e.g.
#                     profiling runs). Exit status 124 from `timeout` is
#                     expected/healthy.
#   SKIP_BUILD       If set to 1, skip clean+build and just (re)package the
#                     CDI from the existing $OUT_DIR/SRB2.elf and run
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
# With RELEASE=1 the same files go to bin/DC/Release, and the disc image is
# bin/DC/Release/SRB2-release.cdi.

set -e

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"

FLYCAST="${FLYCAST:-/home/ice/.copilot/session-state/8416d03a-cfde-4798-b8e7-7b271571eda2/files/flycast-gdb-src/build/flycast}"
MKDCDISC="${MKDCDISC:-/home/ice/mkdcdisc/builddir/mkdcdisc}"
TEST_SECONDS="${TEST_SECONDS:-20}"
SKIP_BUILD="${SKIP_BUILD:-0}"
SKIP_TEST="${SKIP_TEST:-0}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN)}"
RELEASE="${RELEASE:-0}"

if [ "$RELEASE" = "1" ]; then
	OUT_DIR=bin/DC/Release
	CDI="$OUT_DIR/SRB2-release.cdi"
	MAKE_ARGS="DC=1 $*"
else
	OUT_DIR=bin/DC/Debug
	CDI="$OUT_DIR/SRB2-debug.cdi"
	MAKE_ARGS="DC=1 DEBUGMODE=1 DEBUG=1 $*"
fi
LOG="$OUT_DIR/test.log"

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
	echo "==> SKIP_BUILD=1: reusing existing $OUT_DIR/SRB2.elf"
fi

echo "==> Staging $CDI"
"$MKDCDISC" \
	-e "$OUT_DIR/SRB2.elf" \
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
	-o "$CDI"

if [ "$SKIP_TEST" = "1" ]; then
	echo "==> SKIP_TEST=1: CDI staged, skipping Flycast smoke test"
	exit 0
fi

echo "==> Running ${TEST_SECONDS}s headless smoke test (exit 124 = healthy timeout)"
set +e
timeout --signal=TERM "${TEST_SECONDS}s" "$FLYCAST" \
	-headless \
	-config config:Dynarec.Enabled=yes,config:Debug.GDBEnabled=yes,config:Debug.GDBPort=3263,config:Debug.GDBWaitForConnection=no,config:Debug.SerialConsoleEnabled=yes,config:Debug.FastForward=yes,rend:vsync=no,config:pvr.rend=4 \
	"$CDI" \
	2>&1 | tee "$LOG"
FLYCAST_STATUS=$?
set -e

echo "==> Checking $LOG for crash evidence"
if grep -qiE "ASSERTION FAILURE|SH4 exception|I_Error|arch: aborting" "$LOG"; then
	echo "!! Crash/error evidence found in $LOG -- inspect it."
	exit 1
fi

if [ "$FLYCAST_STATUS" -ne 124 ] && [ "$FLYCAST_STATUS" -ne 0 ]; then
	echo "!! Flycast exited with unexpected status $FLYCAST_STATUS -- inspect $LOG."
	exit "$FLYCAST_STATUS"
fi

echo "==> Smoke test passed. See $LOG for full output."
