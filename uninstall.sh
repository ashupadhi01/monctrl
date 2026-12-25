#!/bin/bash
# Remove the monctrl binary and udev rule.
set -euo pipefail

SUDO_CMD="${SUDO:-sudo}"
RULE_DST="/etc/udev/rules.d/60-monctrl-i2c.rules"

rm -f "$HOME/.local/bin/monctrl"

if [ -f "$RULE_DST" ]; then
    $SUDO_CMD bash -c "rm -f '$RULE_DST' && udevadm control --reload-rules && udevadm trigger --action=change --subsystem-match=i2c-dev"
fi

echo "Uninstalled monctrl."
