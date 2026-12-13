#!/usr/bin/env bash
set -euo pipefail

THIS_DIR="$(dirname "$(realpath "${BASH_SOURCE[0]}")")"
PREFIX="${PREFIX:-/usr/local}"
CONFIG_DIR="${CONFIG_DIR:-/etc/uloghaul}"

pushd "$THIS_DIR" > /dev/null
make
popd > /dev/null

sudo install -d "$PREFIX/bin"
sudo install -m 0755 "$THIS_DIR/build/uloghaul" "$PREFIX/bin/uloghaul"

sudo install -d "$CONFIG_DIR"
if [[ ! -f "$CONFIG_DIR/config.toml" ]]; then
    sudo install -m 0644 "$THIS_DIR/config.toml" "$CONFIG_DIR/config.toml"
fi

mkdir -p "${XDG_DATA_HOME:-$HOME/.local/share}/uloghaul/logs"
echo "Installed uloghaul to $PREFIX/bin/uloghaul"
