#pragma once

#include "renderer.h"

struct SDL_Window;

namespace flow::render {

// SDL video and window operations belong to the game process's main thread.
// The first runtime slice owns a single game window and its SDL event queue.
class SdlWindow final : public Window {
public:
    ~SdlWindow() override;
    Extent drawableSize() const override;
    bool pollEvent(WindowEvent&) override;
    Extent logicalSize() const;
    bool wantsVsync() const { return vsync_; }
    WindowMode mode() const;
    Result<void> setMode(WindowMode mode, int display = 0);
    Result<void> resize(Extent size);
    Result<void> setResizable(bool enabled);
    Result<void> setDisplay(int display);
    SDL_Window* nativeWindow() const { return window_; }

private:
    friend class SdlWindowSystem;
    SdlWindow(SDL_Window* window, Extent size, bool vsync)
        : window_(window), windowedSize_(size), vsync_(vsync) {}
    SDL_Window* window_;
    Extent windowedSize_;
    bool vsync_;
};

class SdlWindowSystem final : public WindowSystem {
public:
    Result<std::unique_ptr<Window>> createWindow(const WindowDesc&, Surface) override;
};

} // namespace flow::render
