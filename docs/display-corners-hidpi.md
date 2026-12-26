# Display panel: rounded corners, cutout, density and HiDPI notes

Measured on the Japanese Redmi 12 5G (`sky`, `sky_jp_global_images_OS1.0.13.0.UMWJPXM_14.0`)
panel (Tianma M19, `m19` driver, 1080×2460).  Sources: Android `dumpsys display` /
`dumpsys window displays`, plus `ro.sf.lcd_density` / `vendor.display.*` props.

## 1. Panel facts from the running Android system

```
adb shell su -c 'dumpsys window displays | grep -m1 mRoundedCorners'
adb shell su -c 'dumpsys display | grep -o "roundedCorners.*\]\]}"'
```

* **Resolution / density**: 1080×2460; Android `Physical density: 440`
  (`ro.sf.lcd_density=440`, vendor `vendor.display.lcd_density=480`) → 2.75× scale;
  reported `397.565 x 395.468 dpi` (≈ 396 ppi, matches the 6.8" spec).
* **Modes / AdaptiveSync**: four modes at `1080x2460` — 90 / 60 / 48 / 30 Hz, each with
  the other three as `alternativeRefreshRates` (⇒ 30/48/60/90 Hz), HDR types `[2, 3]`,
  `maxLuminance=500.0` reported (spec 550 nit HBM), default brightness 0.14956.
* **Rounded corners** (`RoundedCorners` in `DisplayDeviceInfo` and
  `DefaultTaskDisplayArea.mRoundedCorners`):

  | corner | radius (px) | center (px) |
  |---|---|---|
  | TopLeft | 110 | (110, 110) |
  | TopRight | 110 | (970, 110) |
  | BottomRight | 110 | (970, 2350) |
  | BottomLeft | 110 | (110, 2350) |

  All four corners have **radius 110 px** (= 40 dp at density 440; 1080−110=970,
  2460−110=2350).  `vendor.display.enable_rounded_corner=1`;
  `persist.sys.support_view_smoothcorner=false` and
  `persist.sys.support_window_smoothcorner=false` (no extra "smooth corner" shaping).
  Resource names: `rounded_corner_radius*` in `framework-res` (overlaid by
  `/product/overlay/DevicesOverlay.apk`).
* **Cutout / notch**: top-centre, `boundingRect=(505,0)-(575,104)` → **70×104 px**,
  cutout path `M 0,0 H -35 V 104 H 35 V 0 Z`, top inset 104 px
  (`DisplayCutout{insets=Rect(0, 104 - 0, 0)}`).

The mainline Linux side has **no** rounded-corner / cutout information in the device
tree or `panel-xiaomi-m19.c` (the DRM mode is just 1080×2460@90).  Rounded corners are a
userspace masking concept (Android: SurfaceFlinger / SystemUI overlay); Linux only needs
the geometry above if we want the same look.

## 2. Rounded-corner mask on the X11 desktop (tested)

`tools/sky-corners.py` draws four 110×110 **override-redirect black windows** in the
screen corners and uses **XShape** to keep only the area between the square corner and
the quarter circle (1 px rows):

* `XShapeCombineRectangles(ShapeBounding, ShapeSet)` → quarter-circle mask;
* `XShapeCombineRectangles(ShapeInput, ShapeSet, 0 rects)` → **click/touch passes
  through** (the mask never steals input);
* the windows are re-raised every second (`XRaiseWindow`), override-redirect so the WM
  ignores them.

Run on the device (as root or as `sky` with `DISPLAY=:0 XAUTHORITY=...`):

```sh
SKY_CORNER_RADIUS=110 python3 tools/sky-corners.py &     # kill it to remove the mask
```

Notes:

* Landscape (2460×1080, `xrandr --rotate left`) keeps the same 110 px radius at the
  four screen corners (rotation does not change the scale).  The mask clips the leftmost
  110 px of the top panel — physically that is under the glass corner anyway.
* Zero extra packages: python3 + `ctypes` `libX11`/`libXext` (both in the rootfs).
* Works with the xfwm4 compositor enabled (default) and without a compositor.
  No persistence yet — start it manually, or add an Xfce autostart entry to keep it.
* Other options checked: xfwm4's built-in compositor has no screen-corner mask option;
  `picom` (not installed) `corner-radius` rounds *window* corners only; Xorg/libinput
  themselves have no corner mask; Wayland (Hyprland `decoration:screen_shader`) could
  draw it in a shader later.

## 3. HiDPI options on the current Xfce/X11 desktop

Defaults on device: `Xft.dpi=96`, `/Gdk/WindowScalingFactor=1`,
`/Gtk/FontName=Sans 10`; screen 2460×1080 landscape, Android density 440 (2.75×).

**A. Xfce / xsettings integer scaling** (no new packages, applies to GTK apps):

```sh
xfconf-query -c xsettings -p /Gdk/WindowScalingFactor -s 2     # Settings → Appearance → Window Scaling
xfconf-query -c xsettings -p /Xft/DPI -s 192                   # 96 × 2 (try 144/168 for 1.5×/1.75× text)
xfconf-query -c xsettings -p /Gtk/FontName -s "Sans 12"
xfconf-query -c xfwm4 -p /general/title_font -s "Sans Bold 12"
xfce4-panel -r                                                 # restart panel; reopen apps
```

2× gives a 1230×540 logical desktop (Xfce's scaling is integer: 1 or 2 only); legacy
Xlib/Java apps may not follow.

**B. `xrandr --scale` fractional scaling** (instant, everything scales):

```sh
xrandr --output DSI-1 --rotate left --scale 0.6667x0.6667 --filter bilinear   # ≈1.5×, 1640x720 logical
xrandr --output DSI-1 --rotate left --scale 0.7273x0.7273                     # ≈1.375×, 1789x785
```

Software rendering (llvmpipe/shadowfb) makes the transform a little more expensive; if
`tools/sky-corners.py` is used together with `--scale`, the mask radius in framebuffer
coordinates has to be multiplied by the scale factor (110 × 0.6667 ≈ 73).

**C. Per-toolkit / per-app fractional scaling**

* GTK: `GDK_SCALE=2` (integer), `GDK_DPI_SCALE=1.5`
* Qt: `QT_SCALE_FACTOR=1.5` / `QT_SCREEN_SCALE_FACTORS=DSI-1:1.5`, `QT_FONT_DPI`
* Firefox: `layout.css.devPixelsPerPx=1.5` (about:config / `user.js`)
* Chromium: `--force-device-scale-factor=1.5`

**D. Long term**: a Wayland desktop (sway/labwc/wlroots family) has native per-output
fractional scaling; worth revisiting after the GPU (M12) is enabled.

Not applied yet — the desktop is running at 1× (Xft.dpi 96).

See also: `docs/m10-userland.md` (M10 desktop build), `docs/m5-display.md` (panel
driver), `tools/sky-corners.py`.
