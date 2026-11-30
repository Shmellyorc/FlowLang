# SDL Workshop

The workshop uses FlowLang's Engine2D C module. SDL3 supplies the window, keyboard, mouse, timing, PNG/WAV loading, and audio. Engine2D draws through its own OpenGL core context by default. The game logic lives in the Flow sheets, including key checks, movement, collision, room transitions, and saves.

## Run and publish

Open `SDL Workshop.project` in Studio. If Project Dependencies shows missing files for the host, choose **Build Engine2D…**. The build uses CMake 3.28 or newer, a native compiler, and the pinned SDL 3.4.20 release. Linux builds need SDL's [desktop development dependencies](https://wiki.libsdl.org/SDL3/README-linux#build-dependencies).

The same adapter can be built from a terminal:

```sh
cmake -S examples/sdl-workshop/native -B build-sdl-engine -DCMAKE_BUILD_TYPE=Release
cmake --build build-sdl-engine --config Release
```

Each target needs its own adapter build. For macOS, configure separate builds with `-DCMAKE_OSX_ARCHITECTURES=arm64` and `-DCMAKE_OSX_ARCHITECTURES=x86_64`. For Windows, use an x64 or ARM64 compiler and matching generator target. Studio Publish and the `flowlang publish` command link the target archives and bundle the project assets.

Press **N** to start a new game or **Enter** to resume. Use **WASD** or the **arrow keys** to move, **E** to open a chest or take a door, **F5** to save, and **Esc** to quit.

## Renderer selection

Pass a backend to `Engine2D.Open`. `Backend.Auto` first tries the native OpenGL backend on every desktop platform. If that context cannot start, it tries Metal on macOS, Direct3D 12 then Vulkan on Windows, or Vulkan on Linux. Pass a specific enum value to require that backend. `Engine2D.ActiveBackend()` reports the selected backend.

OpenGL uses 3.3 core on Windows and Linux and requests 4.1 core on macOS. It loads GL functions through SDL and batches adjacent quads with a shared texture and material. Metal, Direct3D 12, and Vulkan use the SDL GPU adapter. The adapter implementations share the [native renderer interface](native/render.h). To add another backend, implement that interface and register the driver in `engine.c`. The Flow drawing and input signatures stay the same.

Raylib remains an optional project module. A Raylib project can own its own window and frame loop, just as a project can import another C library through Studio.

## Author rooms and sprite materials

Open `Workshop.data` and select **Objects → Preview** to choose a room and drag placements. Rows reference the prefab, loot, and destination tables. Instance IDs identify opened chests in the saved game. The scene's **On Enter** calls `SpawnLayout` and `SpawnTilemap` explicitly. The scene can omit those calls or spawn different data.

Open `assets/chest.shader` from Project Explorer to edit the sprite material. Its blocks run from top to bottom. The workshop sets **Flash Amount** from the Flow sheets when a chest opens. The OpenGL and SDL GPU backends use shader programs generated from the same [HLSL source](native/shaders/material.hlsl). Editing a sprite material in Studio only changes its block data.
