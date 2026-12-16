# kiran-screensaver

The Kiran desktop lock screen and screensaver daemon. It exposes lock, unlock and inhibit control through the D-Bus service `com.kylinsec.Kiran.ScreenSaver`. An optional dynamic blurred background captures the current desktop when locking or the screensaver activates, blurs it on a worker thread, and uses the result as the background.

## Build

Install the dependencies:

```bash
sudo yum install qt5-qtbase-devel qt5-qtx11extras-devel qt5-linguist \
  kiran-log-qt5-devel kiranwidgets-qt5-devel gsettings-qt-devel libxcb-devel
```

Build (either Ninja or Unix Makefiles works):

```bash
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

## Install and uninstall

```bash
sudo cmake --install build
```

There is no `uninstall` target; remove the installed files listed in `build/install_manifest.txt` if you need to.

## Run

Restart the service, or run it directly from a terminal (`mate-screensaver` must be stopped first):

```bash
/usr/bin/kiran-screensaver
```

## Command-line tools

The command-line tool under `tools/` is installed with the package.

### kiran-screensaver-command

Controls the running daemon over D-Bus. Installed with the package:

| Option | Purpose |
|---|---|
| `-q, --query` | Query whether the screensaver is active |
| `-t, --time` | Query how long it has been active |
| `-l, --lock` | Lock the screen immediately |
| `-u, --unlock` | Unlock the screen immediately |
| `-a, --activate` | Activate the screensaver |
| `-d, --deactivate` | Deactivate it if active |
| `-i, --inhibit` | Prevent activation; the command blocks until the inhibition ends. Use `-n/--application-name` and `-r/--reason` to describe the caller |

## Configuration

The GSettings schema is `com.kylinsec.kiran.screensaver`, path `/com/kylinsec/kiran/screensaver/`.

| Key | Type | Default | Description |
|---|---|---|---|
| `screensaver-locker` | string | `@SCREENSAVER_PLUGIN_DIR@/libkiran-screensaver-dialog.so` | Unlock authentication plugin path |
| `split-screensaver-and-lock` | bool | `false` | Whether the screensaver and lock are triggered separately; `true` when built with `SPLIT_SCREENSAVER_AND_LOCK` |
| `idle-activation-lock` | bool | `true` | Lock the screen when idle |
| `idle-activation-screensaver` | bool | `true` | Show the screensaver when idle |
| `can-logout` | bool | `true` | Allow logging out from the lock screen |
| `can-user-switch` | bool | `true` | Allow switching users |
| `enable-animation` | bool | `true` | Enable animations |
| `screensaver-theme` | string | `classical` | Screensaver theme, `classical` or `xembed-<xscreensaver name>` |
| `dynamic-background-enabled` | bool | `false` | Use the dynamic captured-and-blurred background |
| `dynamic-background-blur-radius` | int | `35` | Blur radius shared by static and dynamic backgrounds, 1–100 |
| `dynamic-background-downsample-factor` | int | `4` | Downsample factor for refined static and dynamic blur, 1–8 |

Example:

```bash
gsettings set com.kylinsec.kiran.screensaver dynamic-background-enabled true
gsettings set com.kylinsec.kiran.screensaver dynamic-background-blur-radius 24
gsettings set com.kylinsec.kiran.screensaver dynamic-background-downsample-factor 4
```

### ini fallback when GSettings is unavailable

If the schema is not installed, configuration falls back to `/etc/kiran-screensaver.ini` using the camelCase form of the same keys (for example `dynamicBackgroundEnabled`, `dynamicBackgroundBlurRadius`, `dynamicBackgroundDownsampleFactor`). Keys missing from the file fall back to their defaults; booleans accept only `true`/`false` (case-insensitive), and any other spelling is treated as `false`.

## Lock-screen backgrounds

Disabled by default; lock screen and screensaver keep the existing static wallpaper. When enabled, each activation captures the current desktop synchronously, screen by screen, before the overlay windows are created. A coarse blur at a fixed 1/16 factor is rendered on the GUI thread and shown with the window, then a worker thread renders the refined blur at the configured factor and replaces the coarse image directly (no second fade-in from black). If refining fails, the coarse image stays on screen; only a capture/coarse failure falls back to the black safety background or the static wallpaper.

In static mode, the screensaver shows the sharp wallpaper. The static blur layer may be prepared ahead of time during activation, but it is only shown while the authentication dialog is visible and the window is the current content window. Dismissing it restores the sharp wallpaper. Screens with the same wallpaper, size, and blur settings can share the layer.

- The default downsample factor is 4: the capture is reduced to one quarter in each dimension before blurring, and the radius is scaled accordingly. The low-resolution result is painted directly into the window instead of allocating a full-resolution scaled buffer.
- Each initial screen is captured at most once per activation cycle; screens added during a cycle only get a static overlay. A size or DPR change while active re-prepares the static background, while a position-only change does not rebuild it.
- If capture fails or the image exceeds the per-image limits, only that screen falls back to the latest static wallpaper. If the coarse blur fails, an opaque black background is painted until the refined result arrives. Lock screen, authentication dialog and input handling are unaffected.
- The raw desktop capture lives only briefly in process memory: it is never written to disk or logged. A blurred result is not anonymisation; sensitive environments should keep the static background.
- The capture backend supports X11 (Qt `xcb`) only. Dynamic backgrounds stay disabled on Wayland sessions, and hardware overlays or protected content are not guaranteed to be captured.
- Configuration is read once per activation; changes made while locked take effect on the next activation cycle.

### Background performance logs

On lock-screen or screensaver activation, the service logs the following events at INFO level for observing the production path:

| Log event | Fields and meaning |
| --- | --- |
| `background activation_begin` | Activation entry: screen count, dynamic background switch, blur radius, downsample factor |
| `background coarse_ready` | Synchronous coarse blur done: token, request, static, image size, success, elapsed_ms |
| `background window_created` | Overlay window created for one screen: token, window size, elapsed_ms |
| `background activation_windows_ready` | Overlay windows created for this activation: successful window count, elapsed_ms since activation entry |
| `background fine_arrived` | GUI received a current valid refined result: token, request, static, image size, success |

`elapsed_ms` covers only the named stage; coarse timing excludes capture. Coarse and refined results are correlated by token, request and log timestamp rather than by a separate refinement timer. Window creation does not mean the screen has displayed its first frame or that input is grabbed. Logs contain neither captured content nor authentication information.
