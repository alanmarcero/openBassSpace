# Changelog

## v2.8.8

- Package Standalone alongside VST3/AU across Windows, macOS Universal, and Linux release archives.

## v2.8.7

- Moved the editor version label from the top-right header to the bottom-right footer, clear of the footer status text and window resize grip.

## v2.8.6

- Prevented `FineSlider` child readout clicks from starting unwanted knob drags, trimmed preset `DropdownButton` text clear of the chevron at minimum `720x520` width, and added meter tooltips.

## v2.8.5

- Solo bass in Side-only split plays the bass at its level in the mix. It added the mono makeup that the Side-only output leaves out: 3 dB with equal Mid and Side bass at 0% Bass width, and up to 6 dB. The README says the makeup is off in Side-only split.
- The plugin reports a 0.25 s tail, which covers the crossover ring at 20 Hz (it reported 0.05 s).
- The ceiling guard runs after the Output trim, so lowering Output makes headroom. A +3 dBFS sine at Output -6 dB peaks at 0.706 (it peaked at 0.492).
- The README names Upper tilt as well as Sub Level in the condition for a phase-linear Mid channel.
- Switch parameters restore as fully on or off when a session loads.

## v2.8.4

- Adds an app icon to the Windows and macOS builds.
- Rewrites the README with the current controls, formats, and build steps.

## v2.8.3

- Unifies parameter locking across all parameters under a single Right/Alt-click `Lock Param` menu item (checked when enabled) and removes separate lock icons and section locks.
- Adds a Value submenu alongside MIDI CC in knob/control right-click menus.

## v2.8.2

- Adds right-click MIDI CC parameter assignments saved with the session.

## v2.8.1

- Checks zero-channel/zero-sample buffers before clearing output channels and slices oversized blocks to eliminate audio-thread `dryBuffer_` reallocations.

## v2.8.0

- **Sub Level:** Sub Drive is now a single bipolar knob. Right of center adds sub drive as before; left of center turns the bass band down, to the bass band fully removed at −100%. Saved sessions and presets keep their values.

## v2.7.3

- Refines preset browsing, lock behavior, and editor details across the UI polish passes.
- Aligns the JUCE 8 license and hardens CI.

## v2.7.2

- **Parameter Locking:** Add per-parameter locking across every plugin parameter, persisted in session state and preserved across preset loads and randomization.

## v2.7.1

- **UI & Suite Fixes:** UI polish, unit formatting and typed-value entry, inactive control dimming, per-slot A/B undo, inline preset confirms, peak-hold meters, uniform scaling, and screen-reader titles.

## v2.7.0 — 2026-11-20

2.7.0 upgrades the mastering bass-shaping DSP and adds crossover slope and elliptical controls:

- Selectable 24 dB/oct LR4 or 48 dB/oct LR8 TPT crossover with continuous per-sample cutoff smoothing.
- Elliptical Mid mode high-passing only the Side channel while keeping Mid phase-linear.
- Frequency-progressive bass width (keeping sub-35 Hz centered) and energy-preserving low-band mono sum makeup.
- Sub drive with octave-down f/2 sub-harmonic synthesis, ADAA-1 saturation, and phase-matched post-LPF.
- Symmetrical TPT upper-band tilt shelf smoothed in log-gain dB, sample-rate-invariant 4-stage Schroeder/Velvet stereoizer, and true-peak-safe M/S ceiling guard at -0.1 dBFS.
- Added Slope and Elliptical Mid buttons in the editor and refreshed the preview screenshot.
