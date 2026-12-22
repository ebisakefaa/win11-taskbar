# win11-taskbar

A lightweight, custom Windows 11-style standalone taskbar for Xfce (X11) written in C with GTK 3, `libwnck`, `XComposite`, and Cairo.

## Features

- **Windows 11-Style Center Dock:** Translucent dark floating dock with Start menu (app search + pinned/recommended apps + power menu), Task View, pinned and running apps, keyboard layout switcher, Quick Settings trigger, Notifications & Calendar flyout, and Show Desktop strip.
- **Fullscreen-Safe Layering & Clean Tooltips:** Uses standard EWMH `_NET_WM_WINDOW_TYPE_DOCK` hints without `_NET_WM_STATE_ABOVE` so fullscreen apps (such as VLC) cleanly cover the bar, paired with pointer/focus guards to prevent stuck GTK tooltips.
- **Profile-Aware Window Grouping:** Combines multiple windows of the same app under a single taskbar button with a multi-window indicator while keeping separate Chrome profiles on independent buttons.
- **Dynamic Chrome Profile Badges:** Displays custom `.desktop` profile PNG icons when configured, and automatically composites Google profile pictures or colored initial badges via Cairo for any Chrome profile without a custom icon.
- **In-Place Pinned Apps:** Pinned applications stay locked in their exact pinned slot when opened or closed, with right-click Pin/Unpin menus and drag-and-drop reordering (`~/.config/win11-taskbar/pinned.txt`).
- **Live Hover Thumbnail Cards (`280×164`):** Hovering any running app icon opens Windows 11-style horizontal live `XComposite` window previews with multi-step mipmap + Lanczos (`CAIRO_FILTER_BEST`) crisp downscaling, hover-red `×` close buttons, middle-click close, cached/icon fallback for minimized windows, and automatic vertical-list overflow when more than 5 windows are open in a group.
- **Full-Screen Task View & Virtual Desktops:** Displays a centered grid of crisp `320×196` live window previews above a bottom Virtual Desktops dock with wallpaper + miniature window layouts, hover-to-preview switching, workspace removal (`×`), and live workspace creation (`New desktop +`).

## Build Dependencies (Debian / Kali Linux)

```bash
sudo apt update
sudo apt install -y \
  meson ninja-build pkg-config gcc \
  libgtk-3-dev libwnck-3-dev libx11-dev \
  libxcomposite-dev libcairo2-dev
```

## Build & Install

```bash
meson setup build
ninja -C build
install -m 755 build/win11-taskbar ~/.local/bin/win11-taskbar
```

To rebuild after editing source files:

```bash
ninja -C build && install -m 755 build/win11-taskbar ~/.local/bin/win11-taskbar
pkill -x win11-taskbar; nohup ~/.local/bin/win11-taskbar >/dev/null 2>&1 &
```

## Usage & Integration

- **Stylesheet:** Loaded from `~/projects/win11-taskbar/data/style.css`.
- **Pinned Apps:** Persisted automatically in `~/.config/win11-taskbar/pinned.txt`.
- **Toggle Start Menu (Shortcut):** Bind your Super key or shortcut to `pkill -USR1 -x win11-taskbar`.
- **Quick Settings Button:** Triggers `xfce4-panel --plugin-event=win11-quicksettings:toggle` (designed to pair with `win11-quicksettings-xfce`).
- **Compositor Requirement:** Enable the Xfwm4 compositor (*Settings → Window Manager Tweaks → Compositor*) for rounded RGBA transparency and live `XComposite` thumbnails.
