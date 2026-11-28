# tracker-mini-linux

Run [tracker-ce](../tracker-ce) firmware as a native Linux/x86 program, Tracker
Mini first — no flashing, with keyboard controls and a writable SD-card folder.

This tool lives outside tracker-ce. Builds happen in an isolated git worktree
(`src-ce/`) of the selected branch, with a small host-portability patchset
applied there. The checked-out tracker-ce tree is not modified.

## Status

The firmware app boots, the FT812 display-list renderer draws the Tracker UI in
an 800×480 X11 window, and the Mini button set is keyboard-controlled. The
renderer was visually compared with chipemu running official firmware.

| Area | State |
|---|---|
| Core app/UI and project loading | Real tracker-ce code |
| File system | POSIX over `SD/`, case-insensitive lookup |
| Display | CPU FT812 display-list renderer + X11 window |
| Input | Mini buttons mapped to keyboard; held/repeat events supported |
| Audio output | Firmware 128-frame blocks to `aplay` / ALSA |
| Audio input | Not connected yet; recording from a host input is still pending |
| Snapshots | Working — **Shift+F12** writes `SD/System/Snapshots/Snapshot_*.bmp` via the firmware's own path |
| `.psyn` / `.ptfx` | Deliberately skipped; they are ARM Thumb-2 binaries |

## Usage

```bash
./run.sh                          # build + run current HEAD until window closes
./run.sh feature/bus              # build + run a branch (committed state only)
./run.sh feat/tape 2000           # run 2000 ticks, then exit
./run.sh feat/tape 2000 /tmp/ui.bmp  # save screenshot and exit
make test-eve                     # standalone renderer/font self-check
```

Close the window or press **Ctrl+Q** to exit. `SD/` is a live writable tree;
back it up to preserve a pristine copy. The executable is 32-bit, so multilib
libraries are required. Audio output uses the system `aplay` executable; if it
is missing or no ALSA device is available, the UI continues silently. Debug with
`gdb --args ./build/tracker-mini-linux SD 0`.

### Keyboard map

| Keys | Mini control |
|---|---|
| Arrows | Up/Down/Left/Right |
| Enter | Middle |
| Esc / Tab | Menu |
| Shift | Shift |
| Space / R | Play / Rec |
| C / I / Backspace or Delete | Copy / Insert / Delete |
| F1–F4 | Fn1–Fn4 |
| F5–F9 | Params / Performance / File / Config / Master |
| Q / W / E / F / G / N / M / V / B / P | Sample Load / Play / Edit / Rec / Song / Note / Instrument / Volume / FX / Pattern |
| 1–8 | Note buttons |
| `=` / `-`, `]` / `[` | +1 / −1, +10 / −10 |
| Shift+F12 | Screenshot (device power-button gesture) |

## Layout

- `Makefile` — host build and renderer self-check. `-m32 -malign-double` is
  required to preserve tracker-ce's serialized struct layouts.
- `patches/portability.patch` — host-only guards/fallbacks and a few compile
  fixes applied to the isolated worktree; firmware builds remain ARM paths.
- `src/` — Linux platform, POSIX file system, X11 input/window, FT812 renderer.
- `src-ce/` — disposable patched worktree. `run.sh` switches it to the requested
  branch and rebuilds when branches differ.

## Audio findings (verified against tracker-ce main @ b10c2db)

The audio graph, mixer, buses, routing and transport run natively — the port's
audio path is proven (silent-block rendering, sequencer timing, VU state).
However **stock-demo playback does not work in tracker-ce itself** (this was
verified on both `main` and `feature/bus`, so it is not a port bug):

1. Sample note triggering is stubbed by Polyend:
   `core/AudioEngine/mtAudioNoteOnHandle.cpp` has
   `status = 1; // playMemPtr->play(instr_idx,note);` in both `noteOn` overloads.
2. Even with that restored for host builds, workspace-loaded instruments stay
   `isActive = 0` / `sample.length = 0` — the `WorkspaceProjectLoad` state
   machine never reaches activation for the stock demos on the current SD.
   (A direct `ProjectOpen` of the same demo folder was not tested; that path
   may behave differently.)

So demos load and the UI plays them correctly (transport, steps, VU), but no
audible samples yet. Synth-engine audio additionally needs the Phase-5 native
engines (see below); proprietary `.psyn` remain intentionally ignored.
Set `TRK_AUDIODUMP=out.raw` to tee the exact stream (ffplay/RMS-checkable);
this is how these findings were established.

## Remaining work

1. Connect host audio input for sample recording.
2. Harden file/project workflow parity with targeted tests.
3. Polish less-used renderer paths (ROM-font approximation, JPEG art, snapshots).

Proprietary synth/effect plugins are intentionally out of scope.

## Why not the chip emulator?

The closed community emulator boots official firmware, but CE builds hang in
the IMX eDMA LPSPI display-upload path (`SpiBus::isWriteDone`). It has no source
to fix that, so this native port is the development path.
