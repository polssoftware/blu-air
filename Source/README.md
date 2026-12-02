# Blu Air

Blu Air 1.1.0 is a Windows x64 VST3 high-frequency EQ by polS Software. It supports mono and stereo, 44.1 to 192 kHz, and reports zero samples of latency.

## Install

1. Extract the Windows x64 release ZIP.
2. Copy the entire `Blu Air.vst3` folder into `C:\Program Files\Common Files\VST3`.
3. Rescan your DAW's VST3 plug-ins and insert Blu Air as an audio effect. In FL Studio, use **Options > Manage plugins > Find installed plugins**.

## Use

- **Mid Air** adds a broad upper-mid and treble lift with a shallow dip below it.
- **High Air** adds a steeper treble lift with a dip below it. The Mid and High Air curves are static by default.
- **Dynamic** enables signal-dependent EQ that responds to upper-mid, treble, and sibilant energy, with subtle harmonic excitation.
- **Out** adjusts the final gain from -24 to +12 dB.
- **Power** bypasses the entire processor. **Moon/Sun** switches themes. The theme is shared across instances and saved under the current user's application-data directory.
- Drag vertically, scroll, or hold Shift while dragging for finer changes. Double-click a knob to reset it, or click its value to type a number.

The solid white trace shows the combined linear enhancement. The dashed traces show each Air band. The shaded FFT displays the processed signal, including output trim. The graph shows the nominal Air settings when playback is idle. The audio parameters and Dynamic toggle are automatable and saved with the DAW project.

Mid and High Air were tuned against the supplied analyzer screenshots. The upper end at 100% High Air extends beyond the visible chart and was estimated. Use Out to compensate when applying large boosts.

## Build

Use CMake 3.22 or newer, Visual Studio 2022 with Desktop development with C++, and the Windows SDK. CMake fetches JUCE 8.0.12 by default. Pass `-DJUCE_DIR=C:/path/to/JUCE` to use a local checkout.

~~~powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target BLU_VST3
~~~

Find the bundle at `build/BLU_artefacts/Release/VST3/Blu Air.vst3`. JUCE is an upstream dependency. Follow its licensing terms when distributing a build.

## Smoke tests

~~~powershell
cmake -S . -B build -DBLU_BUILD_TESTS=ON
cmake --build build --config Release --target BLU_Smoke
ctest --test-dir build -C Release --output-on-failure
~~~



