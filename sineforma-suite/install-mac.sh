#!/bin/zsh
# Installs SineForma Mastering (VST3, AU, app) for this user; an older copy is kept as .bak
set -e
A="$(cd "$(dirname "$0")" && pwd)/build/SineFormaMastering_artefacts/Release"
P=~/Library/Audio/Plug-Ins
inst() { local src="$1" dst="$2"; [ -e "$dst" ] && { rm -rf "$dst.bak"; mv "$dst" "$dst.bak"; }; ditto "$src" "$dst"; echo "installe : $dst"; }
mkdir -p "$P/VST3" "$P/Components" ~/Applications
inst "$A/VST3/SineForma Mastering.vst3"     "$P/VST3/SineForma Mastering.vst3"
inst "$A/AU/SineForma Mastering.component"  "$P/Components/SineForma Mastering.component"
inst "$A/Standalone/SineForma Mastering.app" ~/Applications/"SineForma Mastering.app"
killall -9 AudioComponentRegistrar 2>/dev/null || true
