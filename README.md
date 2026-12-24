# Emberfield reverb
VST3 and Standalone (JUCE 8). Push to GitHub and download builds from the Actions tab, or:

    cmake -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release

VST2: only with an existing Steinberg licence, add -DVST2_SDK_PATH=/path/to/vstsdk2.4
Licence: JUCE is AGPLv3 or commercial.
