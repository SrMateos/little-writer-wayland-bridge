#!/usr/bin/env bash
set -euo pipefail

echo "==> Stopping and removing systemd units..."
systemctl --user disable --now lw-bridge.service 2>/dev/null || true
rm -f "$HOME/.config/systemd/user/lw-bridge.service"
systemctl --user daemon-reload 2>/dev/null || true

sudo systemctl disable --now lw-keytickd.socket lw-keytickd.service 2>/dev/null || true
sudo rm -f /etc/systemd/system/lw-keytickd.socket /etc/systemd/system/lw-keytickd.service
sudo systemctl daemon-reload

echo "==> Removing binaries from /usr/local/bin..."
sudo rm -f /usr/local/bin/lw-keytickd /usr/local/bin/lw-bridge /usr/local/bin/lw-steam-wrap

echo "Uninstalled cleanly."
