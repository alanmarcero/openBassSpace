# openBassSpace

Dual-band stereo field shaper and bass mono-maker audio plugin. Splits incoming audio at an adjustable Linkwitz-Riley crossover so low frequencies can be centered or driven while the upper band is widened, tilted, or decorrelated independently.

[Download latest release](https://github.com/alanmarcero/openBassSpace/releases/latest) | [Install with OpenVST Manager](https://github.com/alanmarcero/alan-m-OpenVSTManager/releases/latest) | [All plugins](https://alanmarcero.com/plugins)

![openBassSpace](docs/screenshots/preview.png)

## Features and controls

openBassSpace processes stereo and mono audio with zero reported latency. Its crossover uses zero-delay-feedback (TPT) Linkwitz-Riley filters selectable between 24 dB/oct (LR4) and 48 dB/oct (LR8), or an optional Side-only split (elliptical mode) that keeps the Mid channel phase-linear when Sub Level is at 0% and Upper tilt is at 0 dB.

| Control | Range / options | Function |
| --- | --- | --- |
| Crossover | 20 Hz to 500 Hz (default 120 Hz) | Sets the split frequency between the bass and upper bands |
| Bass width | 0% to 200% (default 0%) | Scales stereo width below the crossover (0% mono, 100% neutral, 200% wide) with energy-preserving mono makeup (off in Side-only split) and a progressive 35 Hz side anchor HPF above 100% |
| Upper width | 0% to 200% (default 100%) | Scales stereo width above the crossover |
| Stereoize | 0% to 100% | Adds upper-band stereo width through a 4-stage Schroeder/Velvet allpass decorrelator while keeping bass centered |
| Sub level | -100% to +100% | Positive values add mono-locked ADAA harmonic saturation and sub-octave synthesis; negative values attenuate the bass band down to full removal |
| Upper tilt | -6.0 dB to +6.0 dB | Symmetrical TPT tilt filter for darkening or brightening the upper band |
| Slope | 24 dB, 48 dB | Selects LR4 (24 dB/oct) or LR8 (48 dB/oct) crossover slope |
| Side-only split | Off, On | Switches to elliptical mode, splitting only the Side signal so Mid stays phase-linear at 0% Sub level and 0 dB Upper tilt |
| Solo bass | Off, On | Auditions only the band below the crossover |
| Output | -24.0 dB to +12.0 dB | Post-shaper output trim followed by a zero-latency inter-sample true-peak ceiling guard at -0.10 dBFS |
| Bypass | Off, On | Host bypass with a 10 ms crossfade to dry input |

Additional editor and session features:

- Correlation meter displays full-band and below-crossover phase correlation from -1 to +1 smoothed over 300 ms, reading `--` below -60 dBFS and highlighting negative values in amber.
- Stereo field display shows bass and upper-band width vectors and pulses on each host quarter note (falling back to 120 BPM in Standalone).
- Nine read-only factory presets (Mono under 120 Hz, Mono under 80 Hz, Mono under 200 Hz, Flat, Wide upper only, Stereoize, Solo bass, Sub punch, Air tilt) are exposed in both the editor and the DAW program list.
- User presets save, rename, delete, search, and favorite under `~/Documents/Alan Marcero/openBassSpace/Presets`.
- Undo and redo (Cmd/Ctrl+Z, Shift+Cmd/Ctrl+Z, Ctrl+Y) plus A/B compare slots with independent undo histories and copy actions.
- Right-click (or Alt-click) any parameter control to assign MIDI CC 0-127, pick or enter exact values, or toggle Lock Param so the parameter stays unchanged across preset loads.
- Resizable editor window (minimum 720x520) with session-saved dimensions.

## Installation

Recommended: install and keep the plugin updated with [OpenVST Manager](https://github.com/alanmarcero/alan-m-OpenVSTManager/releases/latest).

Manual install (Windows x64):

1. Download `openBassSpace-VST3-Windows.zip` from the [latest release](https://github.com/alanmarcero/openBassSpace/releases/latest) (an identical legacy alias `openMaster-VST3-Windows.zip` is also attached for older setups).
2. Extract `openBassSpace.vst3` into `C:\Program Files\Common Files\VST3`.
3. Rescan plugins in your DAW.

Standard plugin folders on other platforms (when using custom builds):

- macOS VST3: `~/Library/Audio/Plug-Ins/VST3` or `/Library/Audio/Plug-Ins/VST3`
- macOS AU: `~/Library/Audio/Plug-Ins/Components` or `/Library/Audio/Plug-Ins/Components`
- Linux VST3: `~/.vst3`

## Formats and platforms

`CMakeLists.txt` defines the following JUCE plugin targets:

| Platform | Target formats |
| --- | --- |
| macOS | VST3, AU, Standalone |
| Windows | VST3, Standalone |
| Linux | VST3, Standalone |

Beta status: all plugins in this collection are in beta and may change substantially between releases. Prebuilt GitHub releases currently ship Windows x64 VST3 binaries (`openBassSpace-VST3-Windows.zip`, plus a legacy `openMaster-VST3-Windows.zip` alias produced by `release.sh`). Prebuilt macOS and Linux packages are not kept up to date yet; build from source on those platforms if needed.

## Build from source

Requirements: CMake 3.22 or newer, a C++20 compiler, and Git (CMake fetches JUCE 8.0.9 and Catch2 v3.9.1 automatically via `FetchContent`). On Linux, install the standard JUCE X11, ALSA, and FreeType development libraries.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build --output-on-failure
```

On Windows or other multi-config generators, pass `-C Release` to `ctest`:

```bash
ctest --test-dir build -C Release --output-on-failure
```

CMake options: `-DOBS_BUILD_PLUGIN=OFF` builds only the core DSP library and unit tests; `-DOBS_BUILD_TESTS=OFF` skips Catch2 and test targets.

## License

GNU Affero General Public License v3.0 (AGPL-3.0). See [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md). JUCE remains under its own license.
