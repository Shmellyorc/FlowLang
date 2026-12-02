#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace flow {

enum class GameRenderer { OpenGL, Vulkan, Direct3D12 };

enum class WindowMode { Windowed, Maximized, Borderless, DesktopFullscreen, ExclusiveFullscreen };
enum class ViewportScale { None, PixelPerfect, Fit, Fill, Stretch };
enum class ImageFilter { Crisp, Smooth };
enum class LinuxWindowBackend { Auto, X11ThenWayland, X11, Wayland };

inline constexpr std::array<std::string_view, 3> gameRenderers{"opengl", "vulkan", "direct3d12"};
inline constexpr std::array<std::string_view, 3> gameRendererLabels{"OpenGL", "Vulkan", "Direct3D 12"};
inline constexpr std::array<std::string_view, 5> windowModes{
    "windowed", "maximized", "borderless", "desktopFullscreen", "exclusiveFullscreen"};
inline constexpr std::array<std::string_view, 5> viewportScales{"none", "pixelPerfect", "fit", "fill", "stretch"};
inline constexpr std::array<std::string_view, 2> imageFilters{"crisp", "smooth"};
inline constexpr std::array<std::string_view, 4> linuxWindowBackends{"auto", "x11ThenWayland", "x11", "wayland"};

template<class T, std::size_t N>
std::optional<T> windowOption(const std::array<std::string_view, N>& names, std::string_view name)
{
    const auto found = std::ranges::find(names, name);
    if (found == names.end())
        return std::nullopt;
    return static_cast<T>(found - names.begin());
}

struct GameWindowSettings {
    std::string title;
    int width = 960;
    int height = 600;
    int viewportWidth = 640;
    int viewportHeight = 400;
    WindowMode mode = WindowMode::Windowed;
    ViewportScale scale = ViewportScale::Fit;
    ImageFilter viewportFilter = ImageFilter::Crisp;
    ImageFilter textureFilter = ImageFilter::Crisp;
    bool resizable = true;
    bool highDpi = true;
    bool vsync = true;
    std::uint32_t bars = 0x111b2fff;
    LinuxWindowBackend linuxBackend = LinuxWindowBackend::Auto;
    int display = 0;
    GameRenderer renderer = GameRenderer::OpenGL;
    bool operator==(const GameWindowSettings&) const = default;

    static constexpr std::size_t valueCount = 15;
    using Values = std::array<std::int32_t, valueCount>;

    Values values() const
    {
        return {width, height, viewportWidth, viewportHeight, int(mode), int(scale), int(viewportFilter),
            int(textureFilter), resizable, highDpi, vsync, std::bit_cast<std::int32_t>(bars), int(linuxBackend), display, int(renderer)};
    }

    static std::optional<GameWindowSettings> decode(std::string title, std::span<const std::int32_t, valueCount> v)
    {
        if (std::ranges::any_of(v.first<4>(), [](int x) { return x < 1 || x > 16384; }) ||
            v[4] < 0 || v[4] >= int(windowModes.size()) || v[5] < 0 || v[5] >= int(viewportScales.size()) ||
            v[6] < 0 || v[6] >= int(imageFilters.size()) || v[7] < 0 || v[7] >= int(imageFilters.size()) ||
            std::ranges::any_of(v.subspan<8, 3>(), [](int x) { return x != 0 && x != 1; }) ||
            v[12] < 0 || v[12] >= int(linuxWindowBackends.size()) || v[13] < 0 || v[13] > 99 ||
            v[14] < 0 || v[14] >= int(gameRenderers.size()) || title.find('\0') != std::string::npos)
            return std::nullopt;
        return GameWindowSettings{std::move(title), v[0], v[1], v[2], v[3], WindowMode(v[4]), ViewportScale(v[5]),
            ImageFilter(v[6]), ImageFilter(v[7]), bool(v[8]), bool(v[9]), bool(v[10]), std::bit_cast<std::uint32_t>(v[11]),
            LinuxWindowBackend(v[12]), v[13], GameRenderer(v[14])};
    }
};

namespace render {

struct ViewportRect {
    int x, y, width, height;
};

inline ViewportRect viewportRect(int windowWidth, int windowHeight, int viewportWidth, int viewportHeight, ViewportScale mode)
{
    if (mode == ViewportScale::Stretch)
        return {0, 0, windowWidth, windowHeight};
    const auto sx = double(windowWidth) / viewportWidth;
    const auto sy = double(windowHeight) / viewportHeight;
    const double scale = mode == ViewportScale::None ? 1.0 :
        mode == ViewportScale::Fill ? std::max(sx, sy) :
        mode == ViewportScale::PixelPerfect ? std::max(1.0, std::floor(std::min(sx, sy))) : std::min(sx, sy);
    const int width = std::max(1, int(std::lround(scale * viewportWidth)));
    const int height = std::max(1, int(std::lround(scale * viewportHeight)));
    return {int(std::floor((windowWidth - width) / 2.0)), int(std::floor((windowHeight - height) / 2.0)), width, height};
}

} // namespace render
} // namespace flow
