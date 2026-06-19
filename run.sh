#!/usr/bin/env bash
# Launch the weed dataset generator with HELIOS_BUILD set so that Helios can
# resolve its plugin assets (plant textures, spectral libraries) regardless of
# the current directory. All arguments are forwarded to the engine.
#
#   ./run.sh --config config/default.cfg --out dataset --samples 1
#   ./run.sh --config config/default.cfg --out runs/train --samples 500
set -e
proj="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

exe="$proj/build/weed_dataset_generator"
[ -x "$exe" ] || exe="$proj/build/Release/weed_dataset_generator"
if [ ! -x "$exe" ]; then
    echo "Engine not built. Configure & build first (see README.md)." >&2
    exit 1
fi

# HELIOS_BUILD must point at the build directory that contains 'plugins/'.
build_dir="$(dirname "$exe")"
[ -d "$build_dir/plugins" ] || build_dir="$(dirname "$build_dir")"
export HELIOS_BUILD="$build_dir"

exec "$exe" "$@"
