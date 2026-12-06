#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

echo "==> Building lw-keytickd and lw-bridge..."
if ! command -v gcc >/dev/null 2>&1 || ! command -v make >/dev/null 2>&1; then
    echo "ERROR: 'gcc' and 'make' are required to build (e.g. sudo apt install build-essential / sudo dnf install gcc make)." >&2
    exit 1
fi
make clean all

echo "==> Installing binaries to /usr/local/bin (requires sudo)..."
sudo make install

# Detect optional input device groups (e.g. 'plugdev' used by OpenRazer/udev rules on Debian/Ubuntu)
INPUT_GROUPS="input"
if getent group plugdev >/dev/null 2>&1; then
    INPUT_GROUPS="input plugdev"
fi
echo "==> Configuring lw-keytickd service (SupplementaryGroups=${INPUT_GROUPS})..."

TMP_SERVICE="$(mktemp)"
trap 'rm -f "$TMP_SERVICE"' EXIT
sed "s/^SupplementaryGroups=.*/SupplementaryGroups=${INPUT_GROUPS}/" systemd/lw-keytickd.service >"$TMP_SERVICE"

sudo systemctl stop lw-keytickd.service lw-keytickd.socket 2>/dev/null || true
sudo systemctl disable lw-keytickd.service 2>/dev/null || true
sudo rm -rf /run/lw-keytick
sudo install -Dm644 systemd/lw-keytickd.socket /etc/systemd/system/lw-keytickd.socket
sudo install -Dm644 "$TMP_SERVICE" /etc/systemd/system/lw-keytickd.service
sudo systemctl daemon-reload
sudo systemctl enable --now lw-keytickd.socket

echo "==> Socket status:"
sudo systemctl --no-pager --lines=5 status lw-keytickd.socket || true
ls -la /run/lw-keytick/tick.sock

echo ""
echo "Done! Your normal user does NOT need to be in the 'input' group."
echo ""
echo "Next step (choose ONE):"
echo "  1) Native Steam (recommended — runs only while Little Writer is open):"
echo "     Steam -> Little Writer Desktop Companion -> Properties -> Launch Options:"
echo "       lw-steam-wrap %command%"
echo ""
echo "  2) Flatpak/Snap Steam (or always-on user service):"
echo "     install -Dm644 systemd/lw-bridge.service ~/.config/systemd/user/lw-bridge.service"
echo "     systemctl --user daemon-reload && systemctl --user enable --now lw-bridge.service"
echo ""
echo "Quick X11 test (with Little Writer open):"
echo "  lw-bridge --test"
