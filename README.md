# BriansSmartTablet

**240 Hz pen engine, palm rejection, a drawing canvas, and one shell for tablet, keyboard and USB-C desktop**

![The tablet in the hand](docs/images/handheld.png)

BriansSmartTablet is the software side of the tablet: it turns pen and touch signals into ink, and rearranges itself when a keyboard or a monitor is attached. It runs on Linux, macOS and Windows, so you can try it on a laptop with a mouse.

## Build and run

```bash
# Mac:   brew install cmake sdl3
cmake -S . -B build
cmake --build build --parallel
./build/brians_smarttablet_app
```

No SDL 3 package on your system? Add `-DBRIANS_TABLET_FETCH_SDL=ON` to the first command and it is downloaded and built. On Linux that needs your distribution's X11 or Wayland development packages; `.github/workflows/ci.yml` lists them for Ubuntu.

Your drawing is saved every ten seconds and when you quit, and comes back at the next start. Everything is in `~/BriansSmartTablet`.

## The three modes

| Attached | What you get |
| --- | --- |
| Nothing | One window fills the screen, with large buttons for fingers |
| Magnetic keyboard | Two windows side by side; drag the divider |
| USB-C monitor | Free windows that move, resize, snap to the edges and minimize |

The mode follows the hardware. The button at the bottom right, or F4, sets it by hand.

![With the keyboard](docs/images/keyboard.png)
![On a monitor](docs/images/desktop.png)

With `--fullscreen`, docking moves the shell to the monitor and turns the tablet's own panel into a drawing surface: the pen draws, one finger moves the pointer, a tap clicks, two fingers slide the drawing.

## Drawing

| | |
| --- | --- |
| Pen | Draws. Pressure sets width and opacity, tilt widens the line, the other end erases |
| Fingers | One slides the drawing, two zoom. They never leave ink |
| Mouse | Left button draws, right button slides, wheel zooms |
| Keys | `B` pen, `E` eraser, `H` hand, `[` `]` size, `0` fit, Ctrl+Z / Ctrl+Shift+Z undo and redo, Ctrl+S save a PNG, Ctrl+arrows snap a window. On a Mac, Cmd works too |

Up to 32 layers, with visibility, opacity and order.

## Working with the other projects

The Studio window shows which of these are running on the same computer:

- **[BriansAssetGenerator](https://github.com/bcroner/BriansAssetGenerator)**: *Make 3D model* sends the drawing to `bag-server` and saves the `.glb` in `~/BriansSmartTablet/models`.
- **[BriansFlix](https://github.com/bcroner/BriansFlix)**: opens it in the browser.
- **[GenerativeGaming](https://github.com/bcroner/GenerativeGaming)**: opens its touch controller, so that the tablet is the gamepad.

## How it works

1. **Judging** (`stylus_touch_engine.hpp`). Pressure is rounded to 4,096 levels. A touch is a palm if the touch controller says so, if its contact patch is palm-sized, or if the pen is in range. A rejected hand stays rejected until it is lifted. If a palm lands before the pen is seen, whatever it did is taken back.
2. **Smoothing** (`stroke_filter.hpp`). A One Euro filter steadies slow lines without delaying fast ones. Whatever rate the device sends, ink comes out at exactly 240 points a second. The tip is drawn 8 ms ahead of the last sample and corrected on the next frame.
3. **Ink** (`canvas.cpp`). Layers of 256 x 256 tiles that exist only where there is ink. A translucent stroke does not darken where it crosses itself. Undo swaps tiles.
4. **Windows** (`desktop_dock_mode.hpp`, `window_manager.hpp`). Positions are stored as fractions of the screen, so an arrangement survives undocking and fits another monitor.
5. **Screen** (`tablet_ui.cpp`, `surface.cpp`). Drawn in software, repainting only what changed. It needs no display, which is how the tests and the pictures above are made.
6. **Linux hardware** (`linux/`). Reads pens and touch panels from evdev, and keyboards and monitors from sysfs.

`./build/brians_smarttablet --bench` measures the time from a pen sample to finished pixels on your computer. A 240 Hz pen leaves 4,167 us per sample.

## On a real Linux tablet

SDL does not pass on contact size or the controller's palm flag, so through SDL a hand is rejected only while the pen is near. For full palm rejection, let the app read the devices itself:

```bash
sudo usermod -aG input $USER        # once, then log in again
./build/brians_smarttablet --monitor        # shows live pen, touch and dock events
./build/brians_smarttablet_app --fullscreen --evdev
```

`--evdev` takes the pen and touch panel for itself while the app runs, and expects the panel in its natural landscape position.

## Tests

```bash
ctest --test-dir build --output-on-failure
```

They cover each part, damaged drawing files, and thousands of random inputs to the whole interface. CI runs them on Linux, macOS and Windows, and again on Linux with memory checks.

**Not tested yet:** a physical pen, touch panel, magnetic keyboard or dock. The evdev and docking code is tested with made-up events and a made-up sysfs tree. Run `--monitor` first on new hardware. The palm sizes in `PalmPolicy` are starting values to tune on the real panel.

## License

AGPL-3.0. The letters in the interface are from [Inter](https://github.com/rsms/inter), under the [SIL Open Font License](docs/FONT-LICENSE.txt).
