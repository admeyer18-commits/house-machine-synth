#!/bin/bash
# Copies House Machine Synth into your plug-in folders and clears the "downloaded from the internet" flag,
# so Live will load it. Right-click > Open the first time if macOS asks.
cd "$(dirname "$0")"
V="$HOME/Library/Audio/Plug-Ins/VST3"; C="$HOME/Library/Audio/Plug-Ins/Components"
mkdir -p "$V" "$C"
rm -rf "$V/House Machine Synth.vst3" "$C/House Machine Synth.component"
cp -R "House Machine Synth.vst3" "$V/"
cp -R "House Machine Synth.component" "$C/"
xattr -dr com.apple.quarantine "$V/House Machine Synth.vst3" "$C/House Machine Synth.component" 2>/dev/null
killall -9 AudioComponentRegistrar 2>/dev/null || true
echo "House Machine Synth is installed. Restart Live."
read -n 1 -s -r -p "Press any key to close."
