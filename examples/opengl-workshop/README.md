# OpenGL Workshop

Open **OpenGL Workshop.project** in FlowLang Studio and choose **Run**. Use the arrow keys to walk onto the gold pressure plate. Once the door marker turns green, press **D** near it to enter Storage. The Storage door leads back to Workshop. Press **Esc** or close the game window to exit.

Open **Debug → Scene Inspector** to follow the explicitly spawned player across both rooms. Toggle **Collision bounds** to see the player’s footprint. The example uses the Raylib Workshop atlas, chest image, room data, actor presets, and keyboard bindings. The sample draws nearest-filtered atlas sprites and a linear-filtered chest. The project opens a 960 × 600 window and fits a separate 640 × 400 viewport. Resizing the window keeps the scene coordinates fixed.

Open **Project → Project Settings → Window / Viewport** to edit the renderer, startup dimensions, window mode, display, Linux window system, DPI, VSync, scale, letterbox color, and filtering. **Desktop Fullscreen** uses the selected display's desktop resolution. **Exclusive Fullscreen** requests the available display mode closest to the window size. Native Wayland places windowed and desktop-fullscreen games itself. Choose **Prefer X11/XWayland** to request explicit placement where X11 is available.

In the game, **1–5** select None, Pixel Perfect, Fit, Fill, and Stretch. **F6** and **F7** switch viewport filtering between Crisp and Smooth. **F8** resizes to 800 × 480 through a block. **F10** toggles exclusive fullscreen and **F11** toggles desktop fullscreen. Click within the viewport to mark and print its logical coordinates. Letterbox bars do not receive clicks.

Switch between **OpenGL** and **Vulkan** with the Renderer dropdown, then start the game again. **File → New Game Project…** has the same renderer choice for new projects. `GameWindow.SetRenderer("vulkan")` can override the project choice before opening the window.

The game runtime is built when CMake finds a static SDL3 3.4 or newer SDK on Linux or macOS. Set `SDL3_DIR` to the folder containing its `SDL3Config.cmake` if CMake cannot find it. OpenGL uses a 3.3 core context. Vulkan is built when the Vulkan headers and `glslc` are available; it uses a Vulkan 1.1 device and MoltenVK on macOS. Qt runs Studio, and SDL3 runs the separate game window.

```sh
flowlang test "OpenGL Workshop.project"
flowlang publish "OpenGL Workshop.project" --target linux-x64 --output "/existing/destination/OpenGL Workshop"
```

The tests leave the game window closed. Publishing places a `.flowpack` alongside the executable. The published game reads its PNGs from the pack in memory. Keep both files together.

`main.flow` calls `GameWindow.Open()` with the project defaults. Explicit arguments can override the window size, title, startup mode, or display. The window blocks can also override resizing and VSync. Set High DPI and the Linux window system before opening the window. `Draw2D.Viewport`, `Draw2D.ViewportFilter`, and `Draw2D.LetterboxColor` override the presentation defaults. Each scene sets its own camera and runs its own input and collision logic. `room_paint.func` draws the tile layers and sprites through the built-in Draw2D blocks.
