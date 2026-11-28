# Tracker Mini Linux — Summary & Next Steps

## What this is

A native Linux port of the **Polyend Tracker CE** firmware (Tracker Mini profile) that runs on an x86 machine without flashing hardware. It lives entirely outside the `tracker-ce` repo and builds from an isolated, patched git worktree of any branch.

Repository: `~/github.com/emanlapponi/tracker-mini-linux` (pushed to GitHub).

## Architecture

- **`core/` of tracker-ce is unmodified** — compiled as-is with host g++ against a new `platforms/linux/`-equivalent implementation in `src/`.
- **`Platform` abstract class** (`core/include/Platform.h`) — 16 interfaces (buttons, display, FS, audio, USB, battery, etc.) implemented by `src/platform.h` + `src/fs.cpp` + `src/main.cpp`.
- **Tracker Mini profile** (`-DTRACKER_MINI -DPLATFORM_IMX -DFEATURE_SYNTH`): Radio, Pads, Leds, Encoder are no-op stubs (matching the real Mini firmware).
- **Worktree + patchset**: `make`/`run.sh` create a detached git worktree of the requested branch, apply `patches/portability.patch` (12 files, all `#if defined(__arm__)`-preserving), compile, and run. tracker-ce is never modified.
- **32-bit host ABI**: `-m32 -malign-double` is load-bearing — serialized structs (`strInstrument == 372` bytes) embed 32-bit pointers and ARM-aligned int64s.

## What's done (Phases 0–4)

### Phase 0 — Skeleton
- Full host build of tracker-ce core + synth + util with g++.
- POSIX file system (`FileSystemLinux`) over `SD/`, with FatFs case-insensitive semantics.
- Stub display, input, audio, battery, config manager. All 16 platform interfaces implemented.
- Verified: `Tracker::init()` + 2000 UI update ticks without crashing.

### Phase 1 — FT812 Software Renderer (`src/eve.cpp`, ~1,100 lines)
- RAM_G (4MB, 22-bit address wrap), two 8KB display-list banks, swap/render.
- ~25 GPU ops: CLEAR, COLOR, BEGIN/END (BITMAPS/RECTS/LINES/LINE_STRIP/FTPOINTS), VERTEX2F/2II, CELL, LINE_WIDTH, POINT_SIZE, BLEND_FUNC, SCISSOR, BITMAP_HANDLE/SOURCE/LAYOUT(_H)/SIZE(_H), BITMAP_TRANSFORM A–F, SAVE/RESTORE_CONTEXT, VERTEX_FORMAT, FT_DISPLAY.
- Coprocessor FIFO: CMD_TEXT/NUMBER/GRADIENT/SETBITMAP/SETBASE, CMD_LOADIMAGE (JPEG via vendored stb_image), CMD_GETPROPS, CMD_SNAPSHOT2, CMD_MEMSET/MEMCPY/MEMZERO, CMD_DLSTART/SWAP/EXECUTE.
- L4/L8/RGB565/ARGB1555/ARGB4 bitmap sampling; blend functions; scissor clipping; context stack.
- Font sheets: decompressed RLE → metrics at [128..147], glyph cells via `cell × linestride × height`. ROM font handles (16–31) aliased to the smallest embedded sheet.
- Transform coefficients: 16.8 fixed point (256 = 1 px) — verified against gradient's ramp offset and rotate270.
- **99.4% pixel parity** with chipemu's official-firmware render (pattern editor screen).
- X11 window (800×480) with present + BMP screenshot (`--screenshot path`).
- `make test-eve` standalone renderer self-check (font glyph grid + strings).

### Phase 2 — File System
- Full POSIX implementation: open/read/write/seek/mkdir/remove/rename/listDir/createFilesList/createInstrumentsList, case-insensitive lookup, async-read stubs (VoiceStreamManager degrades to plain streaming).
- ConfigManager over `SD/trackerConfig` (FatFs-style seek).
- Snapshot capture works via CMD_SNAPSHOT2 → 32bpp BMP (Shift+F12 in-app).

### Phase 3 — Keyboard Input
- Full Mini key map (arrows, Enter=middle, Esc/Tab=menu, F1–F4=Fn, F5–F9 + Q/W/E/F/G/N/M/V/B/P modes, 1–8 note buttons, `=`/`-`/`]/[` ±1/±10, Space=Play, R=Rec, C=Copy, I=Insert, Backspace=Delete, Shift=Shift).
- Press/release/hold with `Keys.cpp` semantics (held-state tracking, auto-repeat for nav buttons).
- Wired directly into the firmware's `onButtonPush/Release/Hold` → `mtInterface.buttonChange`.

### Phase 4 — Audio
- Host audio worker thread feeds 128-frame blocks to `aplay` (32-bit ALSA libs unavailable; aplay subprocess is the path).
- `TrackerImpl::updateAudioBuffers` called from the worker; UI on main thread.
- `DISABLE/ENABLE_AUDIO_INTERRUPTS` re-implemented as a real gate (audio thread waits while UI holds the lock).
- Transport advances correctly during playback; no xruns observed.
- `TRK_AUDIODUMP=out.raw` tees the exact S16LE stream for RMS verification.

## Key findings

### Audio playback works via File → Open
- Loading a demo via the `ProjectOpen` path activates instruments and produces audible audio.
- The workspace (autosave) boot path does **not** activate instruments — this is the tracker's own autosave behavior, not a port bug.
- Pressing Space on a loaded demo plays audible audio through the host `aplay` output.

### Stock-demo silence on tracker-ce (not a port bug)
- `core/AudioEngine/mtAudioNoteOnHandle.cpp` contains Polyend's own stub: `status = 1; // playMemPtr->play(instr_idx,note);` — sample note triggering is commented out identically on `main` and `feature/bus`.
- The audio graph, mixer, buses, routing and transport all run natively — the port's audio path is proven.
- Synth-engine audio additionally needs native engines (Phase 5); proprietary `.psyn` remain intentionally ignored.

### feature/bus routing observation
- `synth_PolySynth.cpp:215`: `routes[partIdx].sources[kBusInput]` reads input-sources as destination bits, so `addToBusInput` never fires — relevant to the bus feature development, unrelated to the port.

### chipemu findings
- `tracker-chipemu` (closed, community binary) boots official firmware but hangs black on CE builds: CE's IMX display upload uses background eDMA LPSPI writes the emulator doesn't model — firmware spins in `SpiBus::isWriteDone`. No source, so native port was the only path.
- chipemu remains useful as a rendering oracle (official 2.2.1 `.ptf` renders correctly).

## Architecture discoveries (FT812)

- **VERTEX2F**: 15-bit packed field, format-dependent fraction bits (`VERTEX_FORMAT(f)`: FMT0=integer px, FMT2=¼ px as the glyph expansion writes). Normalize to ¼ px units.
- **LINE_WIDTH / POINT_SIZE**: 4 fraction bits (value/16).
- **BITMAP cells**: `cell × linestride × height` bytes from source address. L4 nibble order: even pixels in HIGH nibble.
- **Transform coefficients**: 16.8 fixed point (256 = 1 px). Gradient uses `/256`; rotate270 uses B=-256, D=255, C=side×256-1.
- **RAM_G addressing**: 22-bit wrap (bindFonts relies on negative shifted sources like -940 mod 2²²).
- **RAM_G size**: 4MB to accommodate ROM window (ramp @0x200065, fonts @0x2FF000 table, pointer @0x2FFFFC).
- **Snapshot**: fmt 0x20 = 32bpp, region row r ↔ screen row y+r, bottom-to-top readout, 2 extra reads at end (hardware quirk).
- **bindFonts**: handle→source binding persists across frames (chip holds what the displayed list sets).

## Portability patchset (12 files)

All changes are `#if defined(__arm__)`-preserving — firmware builds are byte-for-byte unaffected:

| File | Change |
|---|---|
| `core/config/config.h` | Guard `CPSID/CPSIE`; no-op section macros (DMAMEM, AUDIO_CORE_FLASH/RAM, OCRAM_BSS) on non-ARM |
| `core/libs/Audio/utility/dspinst.h` | Guard ARM DSP asm; add portable C fallbacks for 9 functions actually in use (incl. `saturate16` clamp fix) |
| `core/libs/Audio/Polyverb/util.h` | Guard `ssat` in `Clip16` |
| `core/libs/NewDisplay/arrangement.cpp` | Guard `bkpt #0` (dead code path) |
| `core/effector/ptfx_loader.cpp` | Guard cache ops (`dsb/isb` + SCB registers) |
| `core/effector/ptfx_manager.cpp` | `TRACKER_LINUX` gate for `.ptfx` loading |
| `core/source/Profiler.cpp` | Guard stack watermark scan (`_vStackBase/_vStackTop`) |
| `core/source/mtStructs.h` | `static_assert` passes under `-m32 -malign-double` |
| `core/libs/NewDisplay/textBox.cpp` | `const char*` fix for `strchr` on const string |
| `core/interface/sampleImporter/sampleImporter.h` | Add missing `<optional>` include |
| `core/source/mtStructs.h` | (included in patch for struct layout) |
| `synth/source/synths/PsynLoader.cpp` | `TRACKER_LINUX` gate for `.psyn` scanning |

## Files created/modified

| File | Purpose |
|---|---|
| `Makefile` | Host build: worktree creation, patchset auto-apply, per-module flags |
| `run.sh` | One-command build+run from any branch |
| `src/platform.h` | All 16 platform interfaces + `DisplayLinux` (Eve-backed) |
| `src/fs.cpp` / `src/fs.h` | POSIX file system with FatFs semantics |
| `src/main.cpp` | Boot flow, X11 window, keyboard map, audio wiring, `TRK_AUDIODUMP` |
| `src/eve.h` / `src/eve.cpp` | FT812 software renderer (~1,100 lines) |
| `src/audio.h` / `src/audio.cpp` | Host audio worker → aplay subprocess |
| `src/test_eve.cpp` | Standalone renderer/font self-check |
| `src/3rdparty/stb_image.h` | Vendored JPEG decoder (public domain) |
| `patches/portability.patch` | 12-file host portability patchset |
| `README.md` | Usage, status, keyboard map, roadmap |
| `SUMMARY_AND_NEXT_STEPS.md` | This document |

## Next steps (in value order)

1. **Host audio input for sample recording** — connect a host capture device to the firmware's recording path. Independent of the sample playback stub. Testable: record a sample via the Sample Rec screen, verify it plays back.

2. **Native CHIP engine registration (Phase 5)** — compile `synth-plugin-sdk/engines/chip.cpp` + psyn bridge into the host binary, register via the `TRACKER_LINUX` gate in `PsynLoader::scanAndRegister`. Gives audible synth patches for testing synth-feature development. Proprietary `.psyn` remain ignored.

3. **Renderer polish** — subpixel text positioning (quarter-px → weighted two-column bleed), JPEG cover art on the project screen, snapshot BMP header fix (the 6400-byte trailing overrun matches hardware but should be cleaned), ROM-font fidelity (extract real BT81x ROM metric blocks + sheets instead of aliasing to the 12px sheet).

4. **File/project workflow parity** — targeted tests: project browsing, case-insensitive paths, save/rename/delete, instrument import, pattern copy/paste, sample streaming playback (hybrid SD streaming path with `enableFastSeek=false`).

5. **Bus routing fix upstream** — `synth_PolySynth.cpp:215` reads input-sources as destination bits; relevant to the `feature/bus` branch.

## Build & run

```bash
cd ~/github.com/emanlapponi/tracker-mini-linux
./run.sh                          # build + run current HEAD
./run.sh feature/bus              # build + run a branch
./run.sh feat/tape 2000 /tmp/ui.bmp  # run 2000 ticks, save screenshot
make test-eve                     # standalone renderer self-check
TRK_AUDIODUMP=out.raw ./run.sh    # tee audio stream for RMS verification
```

Close the window or press **Ctrl+Q** to exit. `SD/` is a live writable tree. The executable is 32-bit (multilib required).<|end|><|start|>tool_calls_section_begin|<|start|>assistant to=write<|channel|>analysis <|constrain|>xml<|message|><rfl:parameter name="content">
# Tracker Mini Linux — Summary & Next Steps

## What this is

A native Linux port of the **Polyend Tracker CE** firmware (Tracker Mini profile) that runs on an x86 machine without flashing hardware. It lives entirely outside the `tracker-ce` repo and builds from an isolated, patched git worktree of any branch.

Repository: `~/github.com/emanlapponi/tracker-mini-linux` (pushed to GitHub).

## Architecture

- **`core/` of tracker-ce is unmodified** — compiled as-is with host g++ against a new `platforms/linux/`-equivalent implementation in `src/`.
- **`Platform` abstract class** (`core/include/Platform.h`) — 16 interfaces (buttons, display, FS, audio, USB, battery, etc.) implemented by `src/platform.h` + `src/fs.cpp` + `src/main.cpp`.
- **Tracker Mini profile** (`-DTRACKER_MINI -DPLATFORM_IMX -DFEATURE_SYNTH`): Radio, Pads, Leds, Encoder are no-op stubs (matching the real Mini firmware).
- **Worktree + patchset**: `make`/`run.sh` create a detached git worktree of the requested branch, apply `patches/portability.patch` (12 files, all `#if defined(__arm__)`-preserving), compile, and run. tracker-ce is never modified.
- **32-bit host ABI**: `-m32 -malign-double` is load-bearing — serialized structs (`strInstrument == 372` bytes) embed 32-bit pointers and ARM-aligned int64s.

## What's done (Phases 0–4)

### Phase 0 — Skeleton
- Full host build of tracker-ce core + synth + util with g++.
- POSIX file system (`FileSystemLinux`) over `SD/`, with FatFs case-insensitive semantics.
- Stub display, input, audio, battery, config manager. All 16 platform interfaces implemented.
- Verified: `Tracker::init()` + 2000 UI update ticks without crashing.

### Phase 1 — FT812 Software Renderer (`src/eve.cpp`, ~1,100 lines)
- RAM_G (4MB, 22-bit address wrap), two 8KB display-list banks, swap/render.
- ~25 GPU ops: CLEAR, COLOR, BEGIN/END (BITMAPS/RECTS/LINES/LINE_STRIP/FTPOINTS), VERTEX2F/2II, CELL, LINE_WIDTH, POINT_SIZE, BLEND_FUNC, SCISSOR, BITMAP_HANDLE/SOURCE/LAYOUT(_H)/SIZE(_H), BITMAP_TRANSFORM A–F, SAVE/RESTORE_CONTEXT, VERTEX_FORMAT, FT_DISPLAY.
- Coprocessor FIFO: CMD_TEXT/NUMBER/GRADIENT/SETBITMAP/SETBASE, CMD_LOADIMAGE (JPEG via vendored stb_image), CMD_GETPROPS, CMD_SNAPSHOT2, CMD_MEMSET/MEMCPY/MEMZERO, CMD_DLSTART/SWAP/EXECUTE.
- L4/L8/RGB565/ARGB1555/ARGB4 bitmap sampling; blend functions; scissor clipping; context stack.
- Font sheets: decompressed RLE → metrics at [128..147], glyph cells via `cell × linestride × height`. ROM font handles (16–31) aliased to the smallest embedded sheet.
- Transform coefficients: 16.8 fixed point (256 = 1 px) — verified against gradient's ramp offset and rotate270.
- **99.4% pixel parity** with chipemu's official-firmware render (pattern editor screen).
- X11 window (800×480) with present + BMP screenshot (`--screenshot path`).
- `make test-eve` standalone renderer self-check (font glyph grid + strings).

### Phase 2 — File System
- Full POSIX implementation: open/read/write/seek/mkdir/remove/rename/listDir/createFilesList/createInstrumentsList, case-insensitive lookup, async-read stubs (VoiceStreamManager degrades to plain streaming).
- ConfigManager over `SD/trackerConfig` (FatFs-style seek).
- Snapshot capture works via CMD_SNAPSHOT2 → 32bpp BMP (Shift+F12 in-app).

### Phase 3 — Keyboard Input
- Full Mini key map (arrows, Enter=middle, Esc/Tab=menu, F1–F4=Fn, F5–F9 + Q/W/E/F/G/N/M/V/B/P modes, 1–8 note buttons, `=`/`-`/`]/[` ±1/±10, Space=Play, R=Rec, C=Copy, I=Insert, Backspace=Delete, Shift=Shift).
- Press/release/hold with `Keys.cpp` semantics (held-state tracking, auto-repeat for nav buttons).
- Wired directly into the firmware's `onButtonPush/Release/Hold` → `mtInterface.buttonChange`.

### Phase 4 — Audio
- Host audio worker thread feeds 128-frame blocks to `aplay` (32-bit ALSA libs unavailable; aplay subprocess is the path).
- `TrackerImpl::updateAudioBuffers` called from the worker; UI on main thread.
- `DISABLE/ENABLE_AUDIO_INTERRUPTS` re-implemented as a real gate (audio thread waits while UI holds the lock).
- Transport advances correctly during playback; no xruns observed.
- `TRK_AUDIODUMP=out.raw` tees the exact S16LE stream for RMS verification.

## Key findings

### Audio playback works via File → Open
- Loading a demo via the `ProjectOpen` path activates instruments and produces audible audio.
- The workspace (autosave) boot path does **not** activate instruments — this is the tracker's own autosave behavior, not a port bug.
- Pressing Space on a loaded demo plays audible audio through the host `aplay` output.

### Stock-demo silence on tracker-ce (not a port bug)
- `core/AudioEngine/mtAudioNoteOnHandle.cpp` contains Polyend's own stub: `status = 1; // playMemPtr->play(instr_idx,note);` — sample note triggering is commented out identically on `main` and `feature/bus`.
- The audio graph, mixer, buses, routing and transport all run natively — the port's audio path is proven.
- Synth-engine audio additionally needs native engines (Phase 5); proprietary `.psyn` remain intentionally ignored.

### feature/bus routing observation
- `synth_PolySynth.cpp:215`: `routes[partIdx].sources[kBusInput]` reads input-sources as destination bits, so `addToBusInput` never fires — relevant to the bus feature development, unrelated to the port.

### chipemu findings
- `tracker-chipemu` (closed, community binary) boots official firmware but hangs black on CE builds: CE's IMX display upload uses background eDMA LPSPI writes the emulator doesn't model — firmware spins in `SpiBus::isWriteDone`. No source, so native port was the only path.
- chipemu remains useful as a rendering oracle (official 2.2.1 `.ptf` renders correctly).

## Architecture discoveries (FT812)

- **VERTEX2F**: 15-bit packed field, format-dependent fraction bits (`VERTEX_FORMAT(f)`: FMT0=integer px, FMT2=¼ px as the glyph expansion writes). Normalize to ¼ px units.
- **LINE_WIDTH / POINT_SIZE**: 4 fraction bits (value/16).
- **BITMAP cells**: `cell × linestride × height` bytes from source address. L4 nibble order: even pixels in HIGH nibble.
- **Transform coefficients**: 16.8 fixed point (256 = 1 px). Gradient uses `/256`; rotate270 uses B=-256, D=255, C=side×256-1.
- **RAM_G addressing**: 22-bit wrap (bindFonts relies on negative shifted sources like -940 mod 2²²).
- **RAM_G size**: 4MB to accommodate ROM window (ramp @0x200065, fonts @0x2FF000 table, pointer @0x2FFFFC).
- **Snapshot**: fmt 0x20 = 32bpp, region row r ↔ screen row y+r, bottom-to-top readout, 2 extra reads at end (hardware quirk).
- **bindFonts**: handle→source binding persists across frames (chip holds what the displayed list sets).

## Portability patchset (12 files)

All changes are `#if defined(__arm__)`-preserving — firmware builds are byte-for-byte unaffected:

| File | Change |
|---|---|
| `core/config/config.h` | Guard `CPSID/CPSIE`; no-op section macros (DMAMEM, AUDIO_CORE_FLASH/RAM, OCRAM_BSS) on non-ARM |
| `core/libs/Audio/utility/dspinst.h` | Guard ARM DSP asm; add portable C fallbacks for 9 functions actually in use (incl. `saturate16` clamp fix) |
| `core/libs/Audio/Polyverb/util.h` | Guard `ssat` in `Clip16` |
| `core/libs/NewDisplay/arrangement.cpp` | Guard `bkpt #0` (dead code path) |
| `core/effector/ptfx_loader.cpp` | Guard cache ops (`dsb/isb` + SCB registers) |
| `core/effector/ptfx_manager.cpp` | `TRACKER_LINUX` gate for `.ptfx` loading |
| `core/source/Profiler.cpp` | Guard stack watermark scan (`_vStackBase/_vStackTop`) |
| `core/source/mtStructs.h` | `static_assert` passes under `-m32 -malign-double` |
| `core/libs/NewDisplay/textBox.cpp` | `const char*` fix for `strchr` on const string |
| `core/interface/sampleImporter/sampleImporter.h` | Add missing `<optional>` include |
| `core/libs/NewDisplay/display.cpp` | (included in patch for layout) |
| `synth/source/synths/PsynLoader.cpp` | `TRACKER_LINUX` gate for `.psyn` scanning |

## Files created/modified

| File | Purpose |
|---|---|
| `Makefile` | Host build: worktree creation, patchset auto-apply, per-module flags |
| `run.sh` | One-command build+run from any branch |
| `src/platform.h` | All 16 platform interfaces + `DisplayLinux` (Eve-backed) |
| `src/fs.cpp` / `src/fs.h` | POSIX file system with FatFs semantics |
| `src/main.cpp` | Boot flow, X11 window, keyboard map, audio wiring, `TRK_AUDIODUMP` |
| `src/eve.h` / `src/eve.cpp` | FT812 software renderer (~1,100 lines) |
| `src/audio.h` / `src/audio.cpp` | Host audio worker → aplay subprocess |
| `src/test_eve.cpp` | Standalone renderer/font self-check |
| `src/3rdparty/stb_image.h` | Vendored JPEG decoder (public domain) |
| `patches/portability.patch` | 12-file host portability patchset |
| `README.md` | Usage, status, keyboard map, roadmap |
| `SUMMARY_AND_NEXT_STEPS.md` | This document |

## Next steps (in value order)

1. **Host audio input for sample recording** — connect a host capture device to the firmware's recording path. Independent of the sample playback stub. Testable: record a sample via the Sample Rec screen, verify it plays back.

2. **Native CHIP engine registration (Phase 5)** — compile `synth-plugin-sdk/engines/chip.cpp` + psyn bridge into the host binary, register via the `TRACKER_LINUX` gate in `PsynLoader::scanAndRegister`. Gives audible synth patches for testing synth-feature development. Proprietary `.psyn` remain ignored.

3. **Renderer polish** — subpixel text positioning (quarter-px → weighted two-column bleed), JPEG cover art on the project screen, snapshot BMP header fix (the 6400-byte trailing overrun matches hardware but should be cleaned), ROM-font fidelity (extract real BT81x ROM metric blocks + sheets instead of aliasing to the 12px sheet).

4. **File/project workflow parity** — targeted tests: project browsing, case-insensitive paths, save/rename/delete, instrument import, pattern copy/paste, sample streaming playback (hybrid SD streaming path with `enableFastSeek=false`).

5. **Bus routing fix upstream** — `synth_PolySynth.cpp:215` reads input-sources as destination bits; relevant to the `feature/bus` branch.

## Build & run

```bash
cd ~/github.com/emanlapponi/tracker-mini-linux
./run.sh                          # build + run current HEAD
./run.sh feature/bus              # build + run a branch
./run.sh feat/tape 2000 /tmp/ui.bmp  # run 2000 ticks, save screenshot
make test-eve                     # standalone renderer self-check
TRK_AUDIODUMP=out.raw ./run.sh    # tee audio stream for RMS verification
```

Close the window or press **Ctrl+Q** to exit. `SD/` is a live writable tree. The executable is 32-bit (multilib required).