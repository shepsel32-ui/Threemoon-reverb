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
