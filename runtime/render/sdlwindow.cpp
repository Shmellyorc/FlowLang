#include "sdlwindow.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_video.h>

#include <limits>

namespace flow::render {
namespace {

SDL_DisplayID displayAt(int index)
{
    int count = 0;
    auto* displays = SDL_GetDisplays(&count);
    const auto result = index >= 1 && index <= count ? displays[index - 1] : 0;
    SDL_free(displays);
    return result;
}

bool wayland()
{
    const auto* driver = SDL_GetCurrentVideoDriver();
    return driver && std::string_view(driver) == "wayland";
}

std::unexpected<std::string> windowError(std::string message)
{
    if (const auto* detail = SDL_GetError(); detail && *detail)
        message += " " + std::string(detail);
    return std::unexpected(std::move(message));
}

Result<void> centerOn(SDL_Window* window, SDL_DisplayID display)
{
    const int position = SDL_WINDOWPOS_CENTERED_DISPLAY(display);
    if (!SDL_SetWindowPosition(window, position, position) || !SDL_SyncWindow(window))
        return windowError("Could not move the game window to the requested display.");
    return {};
}

} // namespace

SdlWindow::~SdlWindow()
{
    SDL_DestroyWindow(window_);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

Extent SdlWindow::drawableSize() const
{
    int width = 0, height = 0;
    if (!SDL_GetWindowSizeInPixels(window_, &width, &height) || width <= 0 || height <= 0)
        return {};
    return {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
}

Extent SdlWindow::logicalSize() const
{
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window_, &width, &height) || width <= 0 || height <= 0)
        return {};
    return {std::uint32_t(width), std::uint32_t(height)};
}

WindowMode SdlWindow::mode() const
{
    const auto flags = SDL_GetWindowFlags(window_);
    if (flags & SDL_WINDOW_FULLSCREEN)
        return SDL_GetWindowFullscreenMode(window_) ? WindowMode::ExclusiveFullscreen : WindowMode::DesktopFullscreen;
    if (flags & SDL_WINDOW_MAXIMIZED)
        return WindowMode::Maximized;
    return flags & SDL_WINDOW_BORDERLESS ? WindowMode::Borderless : WindowMode::Windowed;
}

Result<void> SdlWindow::setMode(WindowMode requested, int index)
{
    SDL_ClearError();
    const auto current = mode();
    const bool exclusive = requested == WindowMode::ExclusiveFullscreen;
    const bool fullscreen = exclusive || requested == WindowMode::DesktopFullscreen;
    const auto display = index ? displayAt(index) : SDL_GetDisplayForWindow(window_);
    if (index && !display)
        return std::unexpected("The requested display is unavailable.");
    if (index && wayland() && !exclusive && display != SDL_GetDisplayForWindow(window_))
        return std::unexpected("Wayland places game windows. Use exclusive fullscreen to select a display or choose X11/XWayland.");
    if (current == requested && !index)
        return {};
    SDL_DisplayMode nativeMode{};
    if (exclusive && !SDL_GetClosestFullscreenDisplayMode(display ? display : SDL_GetPrimaryDisplay(),
            int(windowedSize_.width), int(windowedSize_.height), 0, true, &nativeMode))
        return windowError("No matching exclusive fullscreen display mode is available.");

    if ((SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) &&
        (!SDL_SetWindowFullscreen(window_, false) || !SDL_SyncWindow(window_)))
        return windowError("Could not leave fullscreen.");
    if (current == WindowMode::Maximized && (!SDL_RestoreWindow(window_) || !SDL_SyncWindow(window_)))
        return windowError("Could not restore the maximized game window.");
    if (index && !wayland()) {
        if (const auto placement = centerOn(window_, display); !placement)
            return placement;
    }
    if (!SDL_SetWindowBordered(window_, requested != WindowMode::Borderless) ||
        !SDL_SetWindowFullscreenMode(window_, exclusive ? &nativeMode : nullptr) ||
        (fullscreen && !SDL_SetWindowFullscreen(window_, true)) ||
        (requested == WindowMode::Maximized && !SDL_MaximizeWindow(window_)) ||
        !SDL_SyncWindow(window_))
        return windowError("Could not apply the requested game window mode.");
    if (mode() != requested)
        return std::unexpected("The window system did not enter the requested game window mode.");
    return {};
}

Result<void> SdlWindow::resize(Extent size)
{
    if (const auto current = mode(); current != WindowMode::Windowed && current != WindowMode::Borderless)
        return std::unexpected("Switch to a windowed mode before resizing the game window.");
    SDL_ClearError();
    if (!SDL_SetWindowSize(window_, int(size.width), int(size.height)) || !SDL_SyncWindow(window_))
        return windowError("Could not resize the game window.");
    windowedSize_ = size;
    return {};
}

Result<void> SdlWindow::setResizable(bool enabled)
{
    SDL_ClearError();
    if (!SDL_SetWindowResizable(window_, enabled) || !SDL_SyncWindow(window_))
        return windowError("Could not change whether the game window is resizable.");
    return {};
}

Result<void> SdlWindow::setDisplay(int display)
{
    return setMode(mode(), display);
}

bool SdlWindow::pollEvent(WindowEvent& result)
{
    SDL_Event event;
    const auto id = SDL_GetWindowID(window_);
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == id)) {
            result = {WindowEvent::Kind::CloseRequested, {}};
            return true;
        }
        if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && event.window.windowID == id) {
            result = {WindowEvent::Kind::DrawableResized, drawableSize()};
            return true;
        }
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.windowID == id) {
            result = {WindowEvent::Kind::MousePressed, {}, event.button.button, event.button.x, event.button.y};
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.windowID == id) {
            result = {WindowEvent::Kind::KeyPressed, {}, static_cast<std::uint32_t>(event.key.scancode)};
            return true;
        }
    }
    return false;
}

Result<std::unique_ptr<Window>> SdlWindowSystem::createWindow(const WindowDesc& desc, Surface surface)
{
    const auto maxDimension = static_cast<std::uint32_t>(std::numeric_limits<int>::max());
    if (!desc.size.width || !desc.size.height || desc.size.width > maxDimension || desc.size.height > maxDimension)
        return std::unexpected("Invalid game window dimensions.");
    const std::string title(desc.title);
#if defined(__linux__)
    const char* drivers = nullptr;
    switch (desc.linuxBackend) {
    case LinuxWindowBackend::Auto: break;
    case LinuxWindowBackend::X11ThenWayland: drivers = "x11,wayland"; break;
    case LinuxWindowBackend::X11: drivers = "x11"; break;
    case LinuxWindowBackend::Wayland: drivers = "wayland"; break;
    }
    const auto* hint = SDL_GetHint(SDL_HINT_VIDEO_DRIVER);
    const std::optional<std::string> previous = hint ? std::optional(std::string(hint)) : std::nullopt;
    if (drivers && !SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, drivers, SDL_HINT_OVERRIDE))
        return std::unexpected(SDL_GetError());
#endif
    const bool initialized = SDL_InitSubSystem(SDL_INIT_VIDEO);
    const std::string initError = initialized ? std::string{} : SDL_GetError();
#if defined(__linux__)
    if (drivers) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        if (previous)
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, previous->c_str());
    }
#endif
    if (!initialized)
        return std::unexpected(initError);
    SDL_WindowFlags flags = desc.highDpi ? SDL_WINDOW_HIGH_PIXEL_DENSITY : 0;
    if (desc.resizable)
        flags |= SDL_WINDOW_RESIZABLE;
    switch (surface) {
    case Surface::OpenGL:
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#if defined(__APPLE__)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
        flags |= SDL_WINDOW_OPENGL;
        break;
    case Surface::Vulkan: flags |= SDL_WINDOW_VULKAN; break;
    case Surface::NativeWindow: break;
    }
    auto* window = SDL_CreateWindow(title.c_str(), static_cast<int>(desc.size.width), static_cast<int>(desc.size.height), flags);
    if (!window) {
        const std::string error(SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return std::unexpected(error);
    }
    auto game = std::unique_ptr<SdlWindow>(new SdlWindow(window, desc.size, desc.vsync));
    // A native compositor chooses windowed and desktop-fullscreen placement.
    const auto display = wayland() && desc.mode != WindowMode::ExclusiveFullscreen ? 0 : desc.display;
    if (const auto placement = game->setMode(desc.mode, display); !placement)
        return std::unexpected(placement.error());
    return game;
}

} // namespace flow::render
