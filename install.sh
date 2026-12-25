#!/bin/bash
# Build and install monctrl + the udev rule for /dev/i2c-N access.
#   ./install.sh              normal install (uses sudo for the udev rule)
#   SUDO=pkexec ./install.sh  use a GUI polkit prompt instead of sudo
set -euo pipefail

cd "$(dirname "$0")"

SUDO_CMD="${SUDO:-sudo}"
BIN="$HOME/.local/bin/monctrl"
RULE_SRC="$PWD/udev/60-monctrl-i2c.rules"
RULE_DST="/etc/udev/rules.d/60-monctrl-i2c.rules"

make

install -Dm755 monctrl "$BIN"
echo "Installed $BIN"

if [ -f "$RULE_DST" ] && cmp -s "$RULE_SRC" "$RULE_DST"; then
    echo "udev rule already installed"
else
    $SUDO_CMD bash -c "install -m644 '$RULE_SRC' '$RULE_DST' && udevadm control --reload-rules && udevadm trigger --action=change --subsystem-match=i2c-dev"
    echo "Installed udev rule $RULE_DST"
fi
