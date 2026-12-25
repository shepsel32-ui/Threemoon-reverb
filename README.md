# Thremoon reverb

Thremoon is a VST3 and Standalone audio effect built with JUCE 8.

## Build locally

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 2
```

GitHub Actions builds Windows, macOS, and Linux versions when code is pushed. Download the generated build artifacts from the repository's Actions run.

VST2 is not enabled by default. It requires an existing Steinberg VST2 SDK and an appropriate licence.

JUCE is available under the AGPLv3 or a commercial licence.

## Current interface controls

- DECAY, PRE-DELAY, LOW, HIGH, MIX and SHIMMER knobs are driven by their live APVTS parameter values and rotate across the 7-to-5 o'clock sweep.
- VERB and MOD use enlarged versions of the original selector artwork and retain three selectable states.
- Selector labels are repositioned in the editor while preserving the supplied faceplate image.
