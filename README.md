# win11-taskbar

A lightweight Windows 11-style taskbar for Xfce (X11), written in C with GTK3 and libwnck.

## Features

- **Pinned & running apps:** Reads pinned `.desktop` IDs from `~/.config/win11-taskbar/pinned.txt` and automatically hides a pinned launcher while a matching window is running to avoid duplicate icons.
- **`StartupWMClass` matching:** Matches open windows to `.desktop` launchers by exact `StartupWMClass` first, with a fallback match against desktop ID and executable name.
- **Per-profile Chrome icons:** Keeps multiple Chrome profile windows as separate taskbar buttons and prefers each profile's `.desktop` `Icon=` image so current and future profiles display their own badge icons.
- **Start menu & context menu:** Includes an app launcher menu with search and right-click options to open, pin/unpin, or launch a new window.

## Build & Install

Requires `meson`, `ninja`, GTK3, and `libwnck-3.0` development packages.

```sh
meson setup build --prefix="$HOME/.local"
ninja -C build
ninja -C build install
```

This installs the binary to `~/.local/bin/win11-taskbar`.

## Running

```sh
pkill win11-taskbar; nohup ~/.local/bin/win11-taskbar >/dev/null 2>&1 &
```

To configure pinned apps, edit `~/.config/win11-taskbar/pinned.txt` with one `.desktop` ID per line (for example, `qterminal.desktop` or `chrome-profile-ebisa.desktop`).
