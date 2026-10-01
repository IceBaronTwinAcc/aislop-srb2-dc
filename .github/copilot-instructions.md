# Copilot instructions for SRB2DC 2.0.7

## Keeping these instructions current

- When a code, build, or test change adds or changes a feature, build flag, workflow, artifact path, or behavior documented here—or otherwise changes guidance relevant to Dreamcast development—update this file in the same change. Do not wait for the user to request a documentation update.
- Keep the edits focused on the affected guidance, verify commands and flag behavior against the repository, and remove or correct stale instructions rather than accumulating contradictory notes.

## Build and validation

- Prefer `scripts/dc-build-test.sh` over re-deriving these commands by hand. It performs the exact clean+build+CDI-staging+smoke-test sequence below and always writes to the same fixed artifact paths. Pass build-variant `VAR=value` pairs as arguments, for example `scripts/dc-build-test.sh DC_RUNTIME_PROFILE=1 DC_PROFILE_SILENT=1`. See the script's header comment for the full option list (`SKIP_BUILD`, `SKIP_TEST`, `TEST_SECONDS`, `FLYCAST`, `MKDCDISC`). Recommended default is a 20-second smoke test (`TEST_SECONDS=20`, the script's default) — long enough to reach the main game loop and catch startup crashes, short enough for a quick iteration loop; raise it only when a specific scenario needs more time in-level. Only fall back to the manual steps below if the script doesn't fit (e.g. a narrow single-object compile check).
- The primary target in this fork is Dreamcast. Use a shell with KallistiOS initialized (`KOS_BASE`, `KOS_CC`, and related variables set) and SDL 1.2 installed in `kos-ports`.
- All builds used for testing must be Debug builds produced in `./bin/DC/Debug`:
  - Build: `make -C src DC=1 DEBUGMODE=1 DEBUG=1`
  - Clean: `make -C src DC=1 DEBUGMODE=1 clean`
  - Narrow compile: `make -C src DC=1 DEBUGMODE=1 DEBUG=1 ../objs/DC/SDL/Debug/<object>.o`
- The native PVR renderer is the default. To build the vanilla OpenGL renderer through GLdc, add `DC_GLDC=1` to both the build and matching clean command.
- To build the software renderer, add `NOHW=1` to both commands, for example `make -C src DC=1 NOHW=1 DEBUGMODE=1 DEBUG=1`.
- Add `DC_RUNTIME_PROFILE=1` to a diagnostic build to print 120-frame averages for main-loop, tic, renderer, music-poll, and GD-ROM refill phases. Add `DC_PROFILE_SILENT=1` with it to disable audio for CPU/visual profiling. Do not use profiled builds for final frame-rate comparisons because the detailed timer calls are invasive.
- Build arguments are Make variables forwarded to both `make` and `make clean` when changing variants:
  - `DC=1` selects the Dreamcast/KallistiOS target.
  - `DEBUGMODE=1` selects the Debug output directories (`bin/DC/Debug` and `objs/DC/SDL/Debug`) and enables debug settings/symbols. With `DC=1`, it keeps debug symbols and `_DEBUG` while using `-O2` and omitting desktop-only `PARANOIA`/`RANGECHECK` checks. The standard commands also pass `DEBUG=1`, but the current Makefiles do not use that variable; `DEBUGMODE=1` is what selects the Debug build.
  - `DC_GLDC=1` selects the GLdc OpenGL renderer instead of the default native PVR renderer. `NOHW=1` disables hardware rendering and builds the software renderer instead; do not combine these renderer choices.
  - `DC_RUNTIME_PROFILE=1` enables serial runtime profiling. `DC_PROFILE_SILENT=1` disables audio and is intended to be paired with profiling when measuring CPU or visual performance.
  - `DC_AUTOSTART_MAP01=1` starts a new game automatically at boot; `DC_AUTOSTART_MAPNAME=MAP02` changes the destination map (defaults to `MAP01`). `DC_AUTOWALK_MAP01=1` overrides player movement with forward auto-walk and periodic jumps for unattended profiling; it is not needed for a playable free-roam build.
  - `DC_AUTOSTART_POS=x,y,z,angle` enables a profiling/debug teleport to the specified map coordinates and angle after startup. Omit it for normal play.
- Other platform feature switches may remove functionality: `NOASM=1` omits x86-specific assembly, `NOHS=1` disables hardware-accelerated sound, `NONET=1` disables networking, and `NOMIXER=1` selects the basic sound path. Dreamcast's `Makefile.cfg` also sets `NOIPX=1` (omit legacy IPX networking), `NOPNG=1` (omit PNG support), and `NOMD5=1` (omit MD5 hashing). These are set automatically for Dreamcast; only override platform switches when a task specifically requires a different feature set.
- `scripts/dc-build-test.sh` also accepts helper options, which are not compiler/build flags: `SKIP_BUILD=1` reuses the existing ELF, `SKIP_TEST=1` skips Flycast, `TEST_SECONDS=N` changes the smoke-test duration, `JOBS=N` sets parallel build jobs (default: all cores), and `RELEASE=1` builds a Release build (`DC=1` without `DEBUGMODE`) into `bin/DC/Release`, staging `bin/DC/Release/SRB2-release.cdi` and writing `bin/DC/Release/test.log`. `FLYCAST=path` and `MKDCDISC=path` select the emulator and CDI builder executables. These are environment variables, not `VAR=value` build arguments.
- Do not copy build outputs, symbols, assets, screenshots, logs, or disc images to `/tmp`, session storage, or any staging directory. Keep every generated test artifact under `./bin/DC/Debug`.
- Dreamcast Debug builds intentionally replace the common `-O0`, `PARANOIA`, and `RANGECHECK` options with `-O2` while retaining `_DEBUG` and full symbols. The desktop-oriented checks make SH4 renderer and gameplay performance unrepresentative.
- Debug outputs include `SRB2.elf`, `SRB2.elf.debug`, `SRB2.BIN`, and `1ST_READ.BIN`. Build release artifacts only when the user explicitly requests a release build; use `RELEASE=1 scripts/dc-build-test.sh` for it.
- There is no first-party automated test suite or standalone linter. For a narrow compile check, build one object with the same flags as the intended configuration, for example:
  - `make -C src DC=1 DEBUGMODE=1 DEBUG=1 ../objs/DC/SDL/Debug/p_tick.o`
- Always pass the platform/mode flags to `clean` or narrow targets; those flags determine the selected `bin/` and `objs/` paths.
- Run the resulting ELF with the repository root as the asset directory when using `dc-tool`, or include the repository assets when creating boot media.

## Debug with Flycast and GDB

- `scripts/dc-build-test.sh` already performs the build, CDI staging, and headless smoke test below in one step; use it first. The manual sequence is kept here for reference and for cases needing manual GDB attachment or custom Flycast flags beyond what the script exposes.
- A Flycast build with its GDB server enabled is available at:
  `/home/ice/.copilot/session-state/8416d03a-cfde-4798-b8e7-7b271571eda2/files/flycast-gdb-src/build/flycast`.
  The local CDI builder is `/home/ice/mkdcdisc/builddir/mkdcdisc`.
- Follow the [Dreamcast Wiki Flycast GDB procedure](https://dreamcast.wiki/Setting_up_Flycast_GDB). Prefer Flycast's transient `-config` settings so smoke tests do not modify `~/.config/flycast/emu.cfg`.
- Start from a clean Debug build, then create the CDI directly in `bin/DC/Debug` without copying or staging files:

  ```sh
  source /opt/toolchains/dc/kos/environ.sh
  make -C src DC=1 DEBUGMODE=1 clean
  make -C src DC=1 DEBUGMODE=1 DEBUG=1

  /home/ice/mkdcdisc/builddir/mkdcdisc \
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
  ```

- `bin/DC/Debug/SRB2-debug.cdi` and `bin/DC/Debug/SRB2.elf.debug` must come from the same clean build; otherwise source breakpoints and backtraces may not match.
- Always write test disc images to `bin/DC/Debug/SRB2-debug.cdi`, replacing the existing file for each test. Do not create timestamped, scenario-specific, or additional CDI files.
- Run an unattended smoke test with the GDB server, serial console, and fast-forward enabled. Always pass `-headless` for this so it doesn't open a visible window:

  ```sh
  FLYCAST=/home/ice/.copilot/session-state/8416d03a-cfde-4798-b8e7-7b271571eda2/files/flycast-gdb-src/build/flycast

  set -o pipefail
  timeout --signal=TERM 20s "$FLYCAST" \
    -headless \
    -config config:Dynarec.Enabled=yes,config:Debug.GDBEnabled=yes,config:Debug.GDBPort=3263,config:Debug.GDBWaitForConnection=no,config:Debug.SerialConsoleEnabled=yes,config:Debug.FastForward=yes,rend:vsync=no,config:pvr.rend=4 \
    bin/DC/Debug/SRB2-debug.cdi \
    2>&1 | tee bin/DC/Debug/test.log
  ```

- Exit status `124` is expected when `timeout` ends a healthy run. Confirm that KallistiOS boots, SRB2 loads its data files and reaches the title/game loop, and the serial log contains no SH4 exceptions, `I_Error` failures, assertions, or resets.
- The local Flycast build also supports hidden-window framebuffer tests:

  ```sh
  timeout --signal=TERM 90s "$FLYCAST" \
    --headless \
    --screenshot bin/DC/Debug/frame.png \
    --screenshot-frame 6000 \
    -config config:Debug.GDBEnabled=no,config:Debug.SerialConsoleEnabled=yes,config:Debug.FastForward=yes,rend:vsync=no,config:pvr.rend=4 \
    bin/DC/Debug/SRB2-debug.cdi \
    >bin/DC/Debug/test.log 2>&1
  ```

  `--headless` creates a hidden SDL window; it is not a displayless renderer. `--screenshot-frame` is a host-rendered frame number; Flycast saves the final presented image immediately before it is presented and exits successfully after writing the PNG. Always verify that the PNG exists and inspect it rather than treating exit status alone as a rendering pass.
- Always write Flycast captures to `bin/DC/Debug/frame.png`, overwriting that file for each test. Do not create timestamped, scenario-specific, or additional screenshot files.
- Always write build and Flycast output to `bin/DC/Debug/test.log`, overwriting that file for each test. Do not append output or create timestamped, scenario-specific, or additional log files.
- Use Flycast's Vulkan renderer (`config:pvr.rend=4`) for every Flycast run, as `scripts/dc-build-test.sh` does. Framebuffer capture always reads the final presented image, never Flycast's internal off-screen render targets, which produce misleading black captures.
- Fast-forward is appropriate for startup and deterministic screenshot checks, but disable `config:Debug.FastForward` for real-time performance observations. Flycast timing is useful for regression comparison, not a substitute for profiling or testing on Dreamcast hardware.
- The native PVR backend has opt-in serial profiling when guest arguments can be supplied (for example with `dc-tool`):
  - `-pvrprofile` reports 120-frame averages for frame/submission/GPU time, geometry, texture uploads, vertex-buffer use, and free VRAM with low overhead.
  - `-pvrprofiledetail` includes `-pvrprofile` and adds per-polygon transform, context, projection, and DMA timing. The additional timer calls are intentionally invasive; use this mode to compare stage costs, not as the final frame-rate measurement.
- If Flycast exits early without an assertion, SH4 exception, `I_Error`, reset, or other clear crash evidence, assume it was closed manually rather than classifying the exit as a renderer crash.
- Attach from another terminal with the unstripped debug image:

  ```sh
  gdb -q bin/DC/Debug/SRB2.elf.debug
  (gdb) set architecture sh4
  (gdb) set endian little
  (gdb) target remote :3263
  (gdb) break main
  (gdb) break D_SRB2Main
  (gdb) break D_SRB2Loop
  (gdb) break I_Error
  (gdb) continue
  ```

- Connecting pauses emulation. Use `continue` to resume, Ctrl-C to interrupt, and `bt`, `info registers`, `next`, or `nexti` to inspect failures. Set `Debug.GDBWaitForConnection=yes` when execution must stop before startup.
- A GDB interrupt makes Flycast switch to its interpreter (`DynarecEnabled = false`), and that setting is saved to `emu.cfg` on exit. The interpreter underclocks the SH4 8×, and after about 2³¹ memory ops a counter overflow in its cycle model makes it roughly 2.8× slower again. Always pass `config:Dynarec.Enabled=yes`. Treat timing measurements from a session after a GDB interrupt as invalid.

## Architecture

- `src/sdl/i_main.c` is the platform entry point. It initializes the system layer and then calls `D_SRB2Main()` followed by the non-returning `D_SRB2Loop()` in `src/d_main.c`.
- `d_main.c` owns startup, command-line/resource discovery, the event responder chain, frame display, and the outer real-time loop. `TryRunTics()` advances synchronized game tics; rendering and sound updates occur around that simulation.
- Dreamcast `I_Sleep()` yields through `thd_sleep(1)` while waiting for the next 35 Hz tic. Do not restore the former busy-spin: it consumes SH4 time needed by KOS audio and I/O threads.
- `g_game.c` owns game state transitions, player tic commands, demos, and dispatch by `gamestate`. For active levels it calls `P_Ticker()`.
- The `p_*.c` modules implement world simulation. Runtime actors and effects are `thinker_t`-based objects traversed by `P_RunThinkers()`; map setup is in `p_setup.c`, collision/movement in `p_map*.c`, actors in `p_mobj.c`/`p_enemy.c`, and sector specials in `p_spec.c`, `p_floor.c`, `p_ceilng.c`, and `p_lights.c`.
- `P_RunThinkers()` snapshots in-game players and their XY positions into `thinkerplayers` (`p_local.h`) at the start of each tic; it is valid only while thinkers run. `P_MobjThinker` uses it for object dormancy: non-player, non-boss enemies, pushables, monitors, `MT_BIGMINE`, and `MT_WATERDRIP` skip their thinker entirely while at least 4096 units (XY, `P_AproxDistance`) from every player. Dormancy must stay based only on synced player positions — never on local cvars such as `hw_renderdist` — so netgames and demos stay in sync. Springs resting on an FOF at `floorz` get `MFE_ONGROUND` so they skip per-tic collision like floor-placed springs; `P_CheckPosition` skips its polyobject scan when the map has no polyobjects.
- Rendering is split between software renderer modules (`r_*.c`, `v_video.c`, `screen.c`) and optional hardware backends under `src/hardware/`. Sound is split between game-facing `s_sound.c` and platform-facing `i_sound.c`.
- Dreamcast music uses separate high-priority AICA polling and normal-priority GD-ROM refill threads; blocking filesystem reads must never run on the polling thread. Runtime refill reads are one 2048-byte disc sector at a time so GD-ROM access cannot produce long frame and audio stalls. The refill thread calls `thd_pass()` after each read so game-thread disc reads waiting on the GD-ROM lock are not starved while the ring fills after a music change. Level and title music are started through `S_ChangeMusicDeferred()` (level music via `S_Start()`) and begin from `D_Display()` only after the first frame of that gamestate is presented. On Dreamcast, `S_ChangeMusic()` no longer flushes cached SFX; level loads (`S_ClearSfx()` in `p_setup.c`) still do.
- `w_wad.c` provides lump/resource loading and caching for the root game data (`*.srb`, `*.plr`, `*.wpn`, and `*.dta`). On Dreamcast, raw lump reads bypass stdio and go through a 32KB sector-aligned, 32-byte-aligned read-ahead buffer so KOS uses multi-sector GD-ROM DMA; stdio's 1KB refills made level loads several times slower. Larger buffers measured slower in Flycast. WAD directories are read the same way, each WAD has a lump-name hash so `W_CheckNumForName*` avoids linear scans, and `W_PrefetchLumps()` caches a set of lumps in disc order before scattered cache calls (used by `ST_LoadGraphics`). Sprite `spritecachedinfo` headers are loaded lazily through `R_EnsureSpriteCachedInfo()` (renderers and level precache call it) instead of reading every sprite lump at boot; any new reader of `spritecachedinfo` must call it first. On Dreamcast, SFX WAVs up to 128KB are read with one aligned DMA read and passed to `snd_sfx_load_buf()`. `dehacked.c` applies SOC/DeHackEd-style data overrides to the tables defined in `info.c`/`info.h`.
- `z_zone.c` is the engine allocator. Allocation tags encode lifetime (`PU_LEVEL`, `PU_LEVSPEC`, `PU_CACHE`, etc.), so resource lifetime is part of the API rather than an implementation detail.
- Platform code is selected through `src/Makefile.cfg` and `src/sdl/Makefile.cfg`. The Dreamcast fragment is `src/sdl/SRB2DC/Makefile.cfg`; it supplies KallistiOS tools and disables unsupported x86 assembly, hardware rendering/sound, PNG, mixer, and networking unless explicitly enabled.

## Repository conventions

- Keep platform-specific behavior behind the `I_*` interfaces or the appropriate `src/sdl/SRB2DC/` implementation. Avoid adding Dreamcast conditionals to core gameplay when an interface hook is available.
- Preserve deterministic tic simulation. Gameplay uses 35-Hz `TICRATE`, 16.16 `fixed_t`/`FRACUNIT` arithmetic, and `P_Random()` for play-simulation randomness so netgames and demos remain synchronized. Do not introduce wall-clock timing, floating-point state, or libc randomness into synchronized gameplay paths.
- Use the project-width types from `doomtype.h` (`INT32`, `UINT32`, `UINT8`, `boolean`, etc.) rather than assuming host C type widths.
- Thinker-backed objects must have `thinker_t` as their first member and be zone-allocated (normally with `Z_Calloc`). Remove them through the thinker lifecycle rather than freeing them while the thinker list is being traversed.
- Choose zone tags deliberately. `PU_LEVEL` allocations are released at level end; purgeable/cache allocations may disappear and must use the expected owner/cache-pointer pattern. WAD cache calls also require an appropriate zone tag.
- Public symbols use subsystem prefixes (`D_`, `G_`, `P_`, `R_`, `S_`, `I_`, `W_`, `Z_`, `M_`, `COM_`, `CONS_`). Keep declarations in the matching module header and follow the existing tab indentation and brace-on-next-line style.
- Adding a compiled module requires adding its object to the explicit `OBJS` list in `src/Makefile`; source discovery is not automatic. Dependency files are generated under the selected object directory.
- `src/comptime.h` is generated by `comptime.sh` during `pre-build`; do not hand-edit it. Treat platform/mode directories under `objs/` and generated executable/debug files under `bin/` as build artifacts.
- Build options are compile-time feature switches used throughout the code (`DC`, `NOASM`, `NOHW`, `NOHS`, `NONET`, `NOMIXER`, and others). When changing a feature, update the relevant platform Makefile fragment and keep preprocessor behavior consistent with other targets.
- Changes that alter gameplay state, tic commands, serialized saves/demos, WAD interpretation, or network messages can affect compatibility. Review the corresponding read/write or send/receive paths together rather than changing only one side.
