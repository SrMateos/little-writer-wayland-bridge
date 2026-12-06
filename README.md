# little-writer-wayland-bridge

Lightweight, security-minded C bridge that makes [**Little Writer Desktop Companion**](https://store.steampowered.com/app/4672770/Little_Writer_Desktop_Companion/) (Steam App ID `4672770`) detect global keystrokes on **Linux Wayland** (GNOME, Hyprland, Sway, etc.) — **without stealing focus**, **without feedback loops**, and **without adding your normal user to the `input` group**.

## Why this is needed

*Little Writer Desktop Companion* runs on Linux via Proton/Wine under **XWayland**. On Wayland, compositors like GNOME Mutter isolate XWayland clients from native Wayland windows by design, so:

1. Little Writer cannot see keystrokes typed in browsers, code editors, terminals, or other native Wayland apps.
2. X11 workarounds like `xkbcat` only see XWayland events and can cause infinite feedback loops when Little Writer is focused.

> **Using KDE Plasma?** Before installing anything, try **System Settings → Application Permissions → Legacy X11 App Support → Listening for keystrokes: Always allowed**. On GNOME and wlroots compositors, that option doesn't exist — this bridge solves it cleanly.

## How it works

The bridge is split into two tiny pure-C binaries (~21 KB each, zero runtime dependencies beyond `glibc` and `libX11.so.6`):

1. **`lw-keytickd`** (`/usr/local/bin/lw-keytickd` — hardened system daemon):
   * Managed by `systemd` socket activation (`lw-keytickd.socket` → `/run/lw-keytick/tick.sock`).
   * Runs isolated with `DynamicUser=yes`, `PrivateNetwork=yes` (no network access), `ProtectHome=yes`, and `ProtectSystem=strict`, with read-only access to `/dev/input` via `SupplementaryGroups`.
   * **Only opens `/dev/input/event*` while `lw-bridge` is connected.** When Little Writer is closed, it releases keyboard devices and idles at 0% CPU.
   * Supports USB, built-in laptop, and Bluetooth keyboard hotplug via `inotify`, and automatically handles `plugdev`-owned keyboards (e.g. OpenRazer).
   * **Discards the actual keycode** — it only emits an anonymous `'1'` byte per fresh keypress (ignoring key auto-repeat, mouse buttons, and modifiers like Ctrl/Alt/Shift/Super/Esc).

2. **`lw-bridge`** (`/usr/local/bin/lw-bridge` — unprivileged user process):
   * Runs as your normal user (**no `input` group required**).
   * Dynamically loads `libX11.so.6` via `dlopen` (no `libx11-dev` headers required to compile).
   * Listens on `/run/lw-keytick/tick.sock` and sends safe cycling letters (`a, s, d, f…`) directly to the `"Typing Desktop Companion"` XWayland window via `XSendEvent` — no subprocess spawning, no focus stealing, no feedback loops, and no GNOME "Allow Remote Interaction" popup.

## Security & Privacy

* Your regular user account is **never** added to the `input` group, preserving Wayland's protection against unsandboxed apps reading `/dev/input`.
* `lw-keytickd` runs in a networkless `systemd` sandbox (`PrivateNetwork=yes`, `ProtectHome=yes`, `ProtectSystem=strict`, `NoNewPrivileges=yes`).
* Neither passwords nor actual characters ever cross the Unix socket — only anonymous `'1'` keystroke ticks.

## Tested on

| Component | Version / Details |
| --- | --- |
| **OS** | Ubuntu 26.04.1 LTS |
| **Kernel** | Linux 7.0.0-44-generic (`x86_64`) |
| **Desktop / Compositor** | GNOME Shell 50.1 (Wayland) |
| **Steam** | Native (`/usr/bin/steam`) with Proton 11.0-3 (latest stable) |
| **Keyboard** | Razer Ornata V3 (`plugdev` / OpenRazer udev rules) |

*(Should also work on Debian, Fedora, Arch, Pop!_OS, and other systemd + XWayland setups — PRs and test reports welcome!)*

## Installation

### Prerequisites
* `gcc` and `make` (e.g. `sudo apt install build-essential` on Ubuntu/Debian, `sudo dnf install gcc make` on Fedora, `sudo pacman -S base-devel` on Arch)
* `libX11.so.6` (already installed whenever XWayland/Steam is present — `-dev` headers are **not** needed)

### Build & install

```bash
git clone https://github.com/SrMateos/little-writer-wayland-bridge.git
cd little-writer-wayland-bridge
./install.sh
```

`install.sh` compiles both binaries locally, installs them to `/usr/local/bin`, detects whether the `plugdev` group exists on your distro, and enables `lw-keytickd.socket`.

## Usage

### Option A — Native Steam (recommended)

In Steam, right-click **Little Writer Desktop Companion → Properties → General → Launch Options** and set:

```bash
lw-steam-wrap %command%
```

This automatically starts `lw-bridge` when you launch Little Writer and stops it when you quit (causing `lw-keytickd` to close `/dev/input` immediately).

### Option B — Flatpak / Snap Steam (or always-on user service)

Sandboxed Steam (Flatpak/Snap) cannot invoke `/usr/local/bin/lw-steam-wrap`. Use the systemd user service instead:

```bash
install -Dm644 systemd/lw-bridge.service ~/.config/systemd/user/lw-bridge.service
systemctl --user daemon-reload
systemctl --user enable --now lw-bridge.service
```

## Troubleshooting

* **Quick X11 injection check** (with Little Writer open and focus in your terminal):
  ```bash
  lw-bridge --test
  ```
  If Little Writer reacts, XWayland injection works.
* **Check daemon logs:**
  ```bash
  journalctl -u lw-keytickd -n 30 --no-pager
  ```
* **Check bridge logs** (when using `lw-steam-wrap`):
  ```bash
  cat "${XDG_RUNTIME_DIR:-/tmp}/lw-bridge.log"
  ```
* **Different window title?** Override it with `LW_WINDOW_NAME="..."` or `lw-bridge --window "..."`.
* **Keyboard still not detected?** Check `ls -la /dev/input/event*` and `grep -E 'Name=|Handlers=' /proc/bus/input/devices` to see which group owns your keyboard device, and add that group to `SupplementaryGroups=` in `/etc/systemd/system/lw-keytickd.service`.

## Uninstall

```bash
./uninstall.sh
```

And remove `lw-steam-wrap %command%` from Steam Launch Options.

## License

[MIT](LICENSE)
