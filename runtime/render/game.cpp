#include "opengl.h"
#include "sdlwindow.h"
#ifdef FLOWLANG_HAS_VULKAN
#include "vulkan.h"
#include "sprite_vert.h"
#include "sprite_frag.h"
#endif
#ifdef FLOWLANG_HAS_DIRECT3D12
#include "direct3d12.h"
#include "dx_spriteVertex.h"
#include "dx_spritePixel.h"
#endif
#include "runtime/runtime.h"
#include "runtime/standard.h"

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <vector>

namespace flow::render {
namespace {

constexpr std::string_view vertexSource = R"(
#version 330 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texCoord;
layout(location = 2) in vec4 tint;
layout(location = 3) in vec4 texelBounds;
out vec2 uv;
out vec4 color;
flat out vec4 bounds;
void main() {
    gl_Position = vec4(position, 0.0, 1.0);
    uv = texCoord;
    color = tint;
    bounds = texelBounds;
}
)";

constexpr std::string_view fragmentSource = R"(
#version 330 core
uniform sampler2D image;
in vec2 uv;
in vec4 color;
flat in vec4 bounds;
out vec4 frag;
void main() {
    vec4 pixel = texture(image, clamp(uv, bounds.xy, bounds.zw));
    frag = vec4(pixel.rgb * color.rgb * color.a, pixel.a * color.a);
}
)";

constexpr BindingSlot imageBinding{0, 0};
constexpr std::size_t maxQuads = 4096;

struct Vertex {
    float x, y, u, v;
    std::array<std::uint8_t, 4> rgba;
    std::array<float, 4> texelBounds;
};

struct SpriteTexture {
    Texture texture;
    Sampler sampler;
    Extent size;
};

struct Batch {
    SpriteTexture image;
    std::uint32_t first;
    std::uint32_t count;
};

struct Region {
    double x, y, width, height;
};

struct Pointer {
    double x = 0, y = 0;
    bool inside = false;
};

SamplerDesc::Filter samplerFilter(ImageFilter filter)
{
    return filter == ImageFilter::Crisp ? SamplerDesc::Filter::Nearest : SamplerDesc::Filter::Linear;
}

std::optional<ImageFilter> parseFilter(std::string_view name)
{
    if (name == "nearest")
        return ImageFilter::Crisp;
    if (name == "linear")
        return ImageFilter::Smooth;
    return windowOption<ImageFilter>(imageFilters, name);
}

std::array<std::uint8_t, 4> color(std::uint64_t rgba)
{
    return {std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16), std::uint8_t(rgba >> 8), std::uint8_t(rgba)};
}

bool dimensions(std::uint64_t width, std::uint64_t height)
{
    return width && height && width <= 16384 && height <= 16384;
}

class Game {
public:
    Game(Context context, const GameWindowSettings& settings, bool configured)
        : context_(std::move(context)), scale_(settings.scale), viewportFilter_(settings.viewportFilter),
          textureFilter_(settings.textureFilter)
    {
        if (configured) {
            viewport_ = Extent{std::uint32_t(settings.viewportWidth), std::uint32_t(settings.viewportHeight)};
            bars_ = settings.bars;
        }
    }

    Result<void> prepare()
    {
        const std::array attributes{
            VertexAttribute{0, VertexFormat::Float2, offsetof(Vertex, x)},
            VertexAttribute{1, VertexFormat::Float2, offsetof(Vertex, u)},
            VertexAttribute{2, VertexFormat::Unorm8x4, offsetof(Vertex, rgba)},
            VertexAttribute{3, VertexFormat::Float4, offsetof(Vertex, texelBounds)}};
        const std::array bindings{BindingLayout{imageBinding, BindingKind::SampledTexture, Visibility::Fragment, "image"}};
        const auto shader = [](ShaderStage stage, std::string_view source) {
            return ShaderArtifact{ShaderFormat::Glsl, stage, "main", std::as_bytes(std::span(source))};
        };
        const std::array artifacts{
            shader(ShaderStage::Vertex, vertexSource), shader(ShaderStage::Fragment, fragmentSource),
#ifdef FLOWLANG_HAS_VULKAN
            ShaderArtifact{ShaderFormat::SpirV, ShaderStage::Vertex, "main", std::as_bytes(std::span(flowSpriteVertex))},
            ShaderArtifact{ShaderFormat::SpirV, ShaderStage::Fragment, "main", std::as_bytes(std::span(flowSpriteFragment))},
#endif
#ifdef FLOWLANG_HAS_DIRECT3D12
            ShaderArtifact{ShaderFormat::Dxil, ShaderStage::Vertex, "spriteVertex", std::as_bytes(std::span(flowDxSpriteVertex))},
            ShaderArtifact{ShaderFormat::Dxil, ShaderStage::Fragment, "spritePixel", std::as_bytes(std::span(flowDxSpritePixel))},
#endif
        };
        const auto* vertex = findShader(artifacts, context_.backend(), ShaderStage::Vertex);
        const auto* fragment = findShader(artifacts, context_.backend(), ShaderStage::Fragment);
        if (!vertex || !fragment)
            return std::unexpected("The selected renderer has no built-in sprite shaders.");
        auto pipeline = device().createPipeline({*vertex, *fragment, sizeof(Vertex), attributes, bindings,
            device().backbufferFormat(), Blend::PremultipliedAlpha});
        if (!pipeline)
            return std::unexpected(pipeline.error());
        pipeline_ = *pipeline;
        auto vertices = device().createBuffer(BufferUsage::Vertex, maxQuads * 4 * sizeof(Vertex));
        if (!vertices)
            return std::unexpected(vertices.error());
        vertices_ = *vertices;
        auto indices = device().createBuffer(BufferUsage::Index, maxQuads * 6 * sizeof(std::uint16_t));
        if (!indices)
            return std::unexpected(indices.error());
        indices_ = *indices;
        std::vector<std::uint16_t> pattern;
        pattern.reserve(maxQuads * 6);
        for (std::uint16_t start = 0; start < maxQuads * 4; start += 4) {
            for (unsigned index : {0, 1, 2, 2, 3, 0})
                pattern.push_back(std::uint16_t(start + index));
        }
        if (auto result = device().upload(indices_, 0, std::as_bytes(std::span(pattern))); !result)
            return result;
        auto nearest = device().createSampler({SamplerDesc::Filter::Nearest});
        if (!nearest)
            return std::unexpected(nearest.error());
        nearest_ = *nearest;
        auto linear = device().createSampler({SamplerDesc::Filter::Linear});
        if (!linear)
            return std::unexpected(linear.error());
        linear_ = *linear;
        constexpr std::array white{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
        auto texture = device().createTexture({{1, 1}, TextureFormat::Rgba8Unorm}, white, 4);
        if (!texture)
            return std::unexpected(texture.error());
        white_ = {*texture, nearest_, {1, 1}};
        quads_.reserve(maxQuads * 4);
        return {};
    }

    bool poll()
    {
        if (!running_)
            return false;
        pressed_.reset();
        mousePressed_.reset();
        WindowEvent event{};
        while (context_.window().pollEvent(event)) {
            if (event.kind == WindowEvent::Kind::CloseRequested)
                running_ = false;
            else if (event.kind == WindowEvent::Kind::KeyPressed && event.key < pressed_.size())
                pressed_.set(event.key);
            else if (event.kind == WindowEvent::Kind::MousePressed && event.key < mousePressed_.size() &&
                mapMouse(event.x, event.y).inside)
                mousePressed_.set(event.key);
        }
        float x = 0, y = 0;
        SDL_GetMouseState(&x, &y);
        pointer_ = mapMouse(x, y);
        pointer_.inside &= SDL_GetMouseFocus() == window().nativeWindow();
        return running_;
    }

    bool key(std::string_view name, bool pressed) const
    {
        const auto scan = SDL_GetScancodeFromName(std::string(name).c_str());
        return scan != SDL_SCANCODE_UNKNOWN &&
            (pressed ? pressed_.test(scan) : SDL_GetKeyboardState(nullptr)[scan]);
    }

    bool viewport(std::uint64_t width, std::uint64_t height, std::string_view mode)
    {
        const auto selected = mode == "integer" ? std::optional(ViewportScale::PixelPerfect) :
            mode.empty() ? std::optional(scale_) : windowOption<ViewportScale>(viewportScales, mode);
        if (!dimensions(width, height) || !selected || frame_)
            return false;
        viewport_ = Extent{std::uint32_t(width), std::uint32_t(height)};
        scale_ = *selected;
        return true;
    }

    bool setViewportFilter(std::string_view mode)
    {
        const auto filter = parseFilter(mode);
        if (!filter)
            return false;
        viewportFilter_ = *filter;
        return true;
    }

    void setLetterbox(std::uint32_t rgba) { bars_ = rgba; }
    Result<void> setVsync(bool enabled) { return device().setVsync(enabled); }
    const Pointer& pointer() const { return pointer_; }
    Extent viewportSize() const { return viewport_.value_or(window().drawableSize()); }

    bool mousePressed(std::string_view button) const
    {
        const auto key = button == "left" ? SDL_BUTTON_LEFT : button == "right" ? SDL_BUTTON_RIGHT :
            button == "middle" ? SDL_BUTTON_MIDDLE : button == "x1" ? SDL_BUTTON_X1 : button == "x2" ? SDL_BUTTON_X2 : 0;
        return key && mousePressed_.test(key);
    }

    Backend backend() const { return context_.backend(); }
    std::string_view adapterName() { return device().adapterName(); }

    SdlWindow& window() const { return static_cast<SdlWindow&>(context_.window()); }

    void camera(double x, double y, double zoom)
    {
        if (std::isfinite(x) && std::isfinite(y) && std::isfinite(zoom) && zoom > 0) {
            cameraX_ = x;
            cameraY_ = y;
            zoom_ = zoom;
        }
    }

    Result<std::uint64_t> load(FlowValue path, std::string_view filter, std::uint64_t id)
    {
        const auto selected = filter.empty() ? std::optional(textureFilter_) : parseFilter(filter);
        if (!selected)
            return std::unexpected("Texture filtering must be crisp or smooth.");
        const char* error = nullptr;
        const auto contents = flow_read_asset(path, &error);
        if (error)
            return std::unexpected(error);
        if (!contents.data || !contents.length)
            return std::unexpected("The image asset is empty.");
        auto* stream = SDL_IOFromConstMem(contents.data, contents.length);
        if (!stream)
            return std::unexpected(SDL_GetError());
        using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
        Surface image(SDL_LoadPNG_IO(stream, true), SDL_DestroySurface);
        if (!image)
            return std::unexpected(SDL_GetError());
        Surface rgba(SDL_ConvertSurface(image.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
        if (!rgba)
            return std::unexpected(SDL_GetError());
        // Premultiply before filtering so transparent texels do not darken edges.
        // SDL_ConvertSurface produces an owned, directly accessible surface.
        auto* pixels = static_cast<std::uint8_t*>(rgba->pixels);
        for (int y = 0; y < rgba->h; ++y) {
            auto* row = pixels + std::size_t(y) * rgba->pitch;
            for (int x = 0; x < rgba->w; ++x, row += 4)
                for (int component = 0; component < 3; ++component)
                    row[component] = std::uint8_t((row[component] * row[3] + 127) / 255);
        }
        const Extent size{std::uint32_t(rgba->w), std::uint32_t(rgba->h)};
        const auto bytes = std::as_bytes(std::span(pixels, std::size_t(rgba->pitch) * size.height));
        auto texture = device().createTexture({size, TextureFormat::Rgba8Unorm}, bytes, rgba->pitch);
        if (!texture)
            return std::unexpected(texture.error());
        images_.emplace(id, SpriteTexture{*texture, *selected == ImageFilter::Smooth ? linear_ : nearest_, size});
        return id;
    }

    Result<void> unload(std::uint64_t id)
    {
        if (frame_) {
            if (auto result = flush(); !result)
                return frameError(result.error());
        }
        if (auto image = images_.extract(id))
            device().destroy(image.mapped().texture);
        return {};
    }

    Result<bool> begin(std::uint64_t rgba)
    {
        if (frame_)
            return std::unexpected("Present the current 2D frame before beginning another.");
        frameColor_ = rgba;
        const auto clear = color(rgba);
        drawable_ = window().drawableSize();
        auto started = device().beginFrame({clear[0] / 255.f, clear[1] / 255.f, clear[2] / 255.f, clear[3] / 255.f},
            viewport_.value_or(Extent{}));
        if (!started || !*started) {
            if (started)
                SDL_Delay(16);
            return started;
        }
        frame_ = true;
        target_ = viewport_.value_or(drawable_);
        return true;
    }

    Result<void> sprite(std::uint64_t id, Region source, Region destination)
    {
        const auto image = images_.find(id);
        if (image == images_.end())
            return std::unexpected("Invalid 2D texture handle.");
        const auto [width, height] = image->second.size;
        if (!(source.x >= 0 && source.y >= 0 && source.width > 0 && source.height > 0 &&
            source.x + source.width <= width && source.y + source.height <= height))
            return std::unexpected("Sprite rectangle lies outside the texture.");
        return quad(image->second, {source.x / width, source.y / height, source.width / width, source.height / height},
            destination, color(0xffffffff));
    }

    Result<void> rect(Region destination, std::uint64_t rgba)
    {
        return quad(white_, {0, 0, 1, 1}, destination, color(rgba));
    }

    Result<void> present()
    {
        if (!frame_)
            return {};
        if (auto result = flush(); !result)
            return frameError(result.error());
        frame_ = false;
        if (!viewport_)
            return device().present();
        const auto bars = color(bars_.value_or(frameColor_));
        const auto rect = viewportRect(int(drawable_.width), int(drawable_.height), int(target_.width), int(target_.height), scale_);
        return device().presentViewport(rect, samplerFilter(viewportFilter_),
            {bars[0] / 255.f, bars[1] / 255.f, bars[2] / 255.f, bars[3] / 255.f});
    }

    void stop() { running_ = false; }

private:
    Device& device() const { return context_.device(); }

    Pointer mapMouse(double x, double y) const
    {
        const auto logicalWindow = window().logicalSize();
        const auto drawable = window().drawableSize();
        if (!logicalWindow.width || !logicalWindow.height || !drawable.width || !drawable.height)
            return {};
        const auto size = viewport_.value_or(drawable);
        const auto rect = viewportRect(int(drawable.width), int(drawable.height), int(size.width), int(size.height), scale_);
        const auto px = (x * drawable.width / logicalWindow.width - rect.x) * size.width / rect.width;
        const auto py = (y * drawable.height / logicalWindow.height - rect.y) * size.height / rect.height;
        return {px, py, px >= 0 && py >= 0 && px < size.width && py < size.height};
    }

    Result<void> quad(SpriteTexture image, Region uv, Region dest, std::array<std::uint8_t, 4> rgba)
    {
        if (!frame_)
            return {};
        if (quads_.size() == maxQuads * 4) {
            if (auto result = flush(); !result)
                return frameError(result.error());
        }
        const auto x = [&](double value) { return float(2 * (value - cameraX_) * zoom_ / target_.width - 1); };
        const auto y = [&](double value) { return float(1 - 2 * (value - cameraY_) * zoom_ / target_.height); };
        const float x0 = x(dest.x), x1 = x(dest.x + dest.width);
        const float y0 = y(dest.y), y1 = y(dest.y + dest.height);
        if (!std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y0) || !std::isfinite(y1))
            return std::unexpected("2D coordinates must be finite.");
        const float u0 = float(uv.x), v0 = float(uv.y), u1 = float(uv.x + uv.width), v1 = float(uv.y + uv.height);
        // Keep both nearest and linear samples inside this atlas frame, even
        // when a scaled edge lands exactly on a screen pixel center.
        const auto insetU = std::min(0.5 / image.size.width, uv.width / 2.0);
        const auto insetV = std::min(0.5 / image.size.height, uv.height / 2.0);
        const std::array bounds{float(uv.x + insetU), float(uv.y + insetV),
            float(uv.x + uv.width - insetU), float(uv.y + uv.height - insetV)};
        const auto first = std::uint32_t(quads_.size() / 4 * 6);
        quads_.insert(quads_.end(), {{x0, y0, u0, v0, rgba, bounds}, {x1, y0, u1, v0, rgba, bounds},
            {x1, y1, u1, v1, rgba, bounds}, {x0, y1, u0, v1, rgba, bounds}});
        if (batches_.empty() || batches_.back().image.texture.id != image.texture.id)
            batches_.push_back({image, first, 6});
        else
            batches_.back().count += 6;
        return {};
    }

    Result<void> flush()
    {
        if (quads_.empty())
            return {};
        if (auto uploaded = device().upload(vertices_, 0, std::as_bytes(std::span(quads_))); !uploaded)
            return uploaded;
        device().bindPipeline(pipeline_);
        for (const auto& batch : batches_) {
            device().bindTexture(imageBinding, batch.image.texture, batch.image.sampler);
            device().drawIndexed({vertices_, indices_, IndexFormat::Uint16, batch.first, batch.count});
        }
        quads_.clear();
        batches_.clear();
        return {};
    }

    Result<void> frameError(const std::string& error)
    {
        device().discardFrame();
        frame_ = false;
        quads_.clear();
        batches_.clear();
        return std::unexpected(error);
    }

    Context context_;
    Pipeline pipeline_;
    Buffer vertices_;
    Buffer indices_;
    Sampler nearest_, linear_;
    SpriteTexture white_{};
    std::unordered_map<std::uint64_t, SpriteTexture> images_;
    std::vector<Vertex> quads_;
    std::vector<Batch> batches_;
    std::bitset<SDL_SCANCODE_COUNT> pressed_;
    std::bitset<8> mousePressed_;
    Pointer pointer_;
    bool running_ = true;
    bool frame_ = false;
    std::optional<Extent> viewport_;
    Extent drawable_, target_;
    ViewportScale scale_;
    ImageFilter viewportFilter_, textureFilter_;
    std::optional<std::uint32_t> bars_;
    std::uint32_t frameColor_ = 0;
    double cameraX_ = 0, cameraY_ = 0, zoom_ = 1;
};

SdlWindowSystem windows;
OpenGLFactory gl;
#ifdef FLOWLANG_HAS_VULKAN
VulkanFactory vulkan;
#endif
#ifdef FLOWLANG_HAS_DIRECT3D12
Direct3D12Factory direct3d;
#endif
std::unique_ptr<Game> game;
std::optional<GameWindowSettings> defaults;
struct StartupOverrides {
    std::optional<bool> resizable, highDpi, vsync;
    std::optional<LinuxWindowBackend> linuxBackend;
    std::optional<GameRenderer> renderer;
    std::optional<std::uint32_t> letterbox;
} overrides;
std::string lastError;
std::uint64_t textureId = 0;

std::string_view text(const FlowValue& value)
{
    return value.data ? std::string_view(static_cast<const char*>(value.data), value.length) : std::string_view{};
}

double number(const FlowValue& value) { return std::bit_cast<double>(value.bits); }

Region region(const FlowValue* values)
{
    return {number(values[0]), number(values[1]), number(values[2]), number(values[3])};
}

void report(std::string error, bool fatal = false)
{
    lastError = std::move(error);
    if (fatal && game) {
        flow_print_string(lastError.data(), lastError.size());
        game->stop();
    }
}

FlowValue open(const FlowValue* args)
{
    const auto settings = defaults.value_or(GameWindowSettings{});
    const auto displayArg = std::bit_cast<std::int64_t>(args[4].bits);
    const auto display = displayArg == -1 ? settings.display : displayArg;
    const auto width = args[0].bits ? args[0].bits : std::uint64_t(settings.width);
    const auto height = args[1].bits ? args[1].bits : std::uint64_t(settings.height);
    const auto title = text(args[2]).empty() ?
        (settings.title.empty() ? std::string_view("FlowLang Game") : std::string_view(settings.title)) : text(args[2]);
    const auto mode = text(args[3]).empty() ? std::optional(settings.mode) : windowOption<WindowMode>(windowModes, text(args[3]));
    if (game || !dimensions(width, height) || !mode || display < 0 || display > 99) {
        report(game ? "A game window is already open." : "Invalid game window dimensions, startup mode, or display.");
        return {};
    }
    BackendFactory* factories[]{&gl,
#ifdef FLOWLANG_HAS_VULKAN
        &vulkan,
#endif
#ifdef FLOWLANG_HAS_DIRECT3D12
        &direct3d,
#endif
    };
    const auto renderer = overrides.renderer.value_or(settings.renderer);
    constexpr std::array backends{Backend::OpenGL, Backend::Vulkan, Backend::Direct3D12};
    const auto backend = backends[std::size_t(renderer)];
    const auto size = Extent{std::uint32_t(width), std::uint32_t(height)};
#if defined(_WIN32)
    constexpr auto platform = Platform::Windows;
#elif defined(__APPLE__)
    constexpr auto platform = Platform::MacOS;
#else
    constexpr auto platform = Platform::Linux;
#endif
    auto context = openContext(windows, factories, {title, size, overrides.resizable.value_or(settings.resizable),
            overrides.highDpi.value_or(settings.highDpi), overrides.vsync.value_or(settings.vsync), *mode,
            overrides.linuxBackend.value_or(settings.linuxBackend), int(display)}, platform, backend);
    if (!context) {
        report(context.error());
        return {};
    }
    auto opened = std::make_unique<Game>(std::move(*context), settings, defaults.has_value());
    if (const auto prepared = opened->prepare(); !prepared) {
        report(prepared.error());
        return {};
    }
    if (overrides.letterbox)
        opened->setLetterbox(*overrides.letterbox);
    game = std::move(opened);
    lastError.clear();
    return {1, nullptr, 0};
}

} // namespace
} // namespace flow::render

extern "C" void flow_game_configure(const char* title, const std::int32_t* values)
{
    using namespace flow;
    render::defaults = GameWindowSettings::decode(title, std::span<const std::int32_t, GameWindowSettings::valueCount>(
        values, GameWindowSettings::valueCount));
}

extern "C" void flow_game_call(int builtin, const FlowValue* args, FlowValue* result)
{
    using namespace flow;
    using namespace flow::render;
    *result = {};
    if (builtin == FLOW_GAME_OPEN) {
        *result = open(args);
        return;
    }
    const auto copyText = [result](std::string_view text) {
        if (!text.empty()) {
            auto* output = static_cast<char*>(flow_allocate(text.size()));
            std::memcpy(output, text.data(), text.size());
            *result = {0, output, text.size()};
        }
    };
    if (builtin == FLOW_GAME_ERROR) {
        copyText(lastError);
        return;
    }
    const auto operation = [result](const Result<void>& status) {
        if (!status)
            report(status.error());
        result->bits = status.has_value();
    };
    switch (builtin) {
    case FLOW_GAME_RESIZABLE:
        if (game)
            operation(game->window().setResizable(args[0].bits != 0));
        else {
            overrides.resizable = args[0].bits != 0;
            result->bits = 1;
        }
        return;
    case FLOW_GAME_VSYNC:
        if (game)
            operation(game->setVsync(args[0].bits != 0));
        else {
            overrides.vsync = args[0].bits != 0;
            result->bits = 1;
        }
        return;
    case FLOW_GAME_SET_RENDERER:
        if (game) {
            report("Choose the renderer before opening the game window.");
        } else if (const auto renderer = windowOption<GameRenderer>(gameRenderers, text(args[0]))) {
            overrides.renderer = *renderer;
            result->bits = 1;
        } else {
            report("Choose OpenGL or Vulkan.");
        }
        return;
    case FLOW_GAME_HIGH_DPI:
        if (game)
            report("Set High DPI before opening the game window.");
        else {
            overrides.highDpi = args[0].bits != 0;
            result->bits = 1;
        }
        return;
    case FLOW_GAME_LINUX_BACKEND:
        if (game) {
            report("Choose the Linux window system before opening the game window.");
        } else if (const auto backend = windowOption<LinuxWindowBackend>(linuxWindowBackends, text(args[0]))) {
            overrides.linuxBackend = *backend;
            result->bits = 1;
        } else {
            report("Invalid Linux window system.");
        }
        return;
    case FLOW_GAME_LETTERBOX:
        if (game)
            game->setLetterbox(std::uint32_t(args[0].bits));
        else
            overrides.letterbox = std::uint32_t(args[0].bits);
        return;
    }
    if (!game)
        return;
    const auto check = [](const Result<void>& status) {
        if (!status)
            report(status.error(), true);
    };
    switch (builtin) {
    case FLOW_GAME_CLOSE: game.reset(); break;
    case FLOW_GAME_RENDERER: copyText(backendInfo(game->backend()).name); break;
    case FLOW_GAME_GRAPHICS_ADAPTER: copyText(game->adapterName()); break;
    case FLOW_GAME_MODE: copyText(windowModes[int(game->window().mode())]); break;
    case FLOW_GAME_BACKEND:
        if (const auto* backend = SDL_GetCurrentVideoDriver())
            copyText(backend);
        break;
    case FLOW_GAME_SET_MODE:
        if (const auto mode = windowOption<WindowMode>(windowModes, text(args[0])); mode && args[1].bits <= 99)
            operation(game->window().setMode(*mode, int(args[1].bits)));
        else
            report("Invalid game window mode or display.");
        break;
    case FLOW_GAME_DISPLAY:
        if (args[0].bits > 0 && args[0].bits <= 99)
            operation(game->window().setDisplay(int(args[0].bits)));
        else
            report("Display numbers start at 1.");
        break;
    case FLOW_GAME_RESIZE:
        if (dimensions(args[0].bits, args[1].bits))
            operation(game->window().resize({std::uint32_t(args[0].bits), std::uint32_t(args[1].bits)}));
        else
            report("Invalid game window dimensions.");
        break;
    case FLOW_GAME_MOUSE_X: result->bits = std::bit_cast<std::uint64_t>(game->pointer().x); break;
    case FLOW_GAME_MOUSE_Y: result->bits = std::bit_cast<std::uint64_t>(game->pointer().y); break;
    case FLOW_GAME_MOUSE_INSIDE: result->bits = game->pointer().inside; break;
    case FLOW_GAME_MOUSE_PRESSED: result->bits = game->mousePressed(text(args[0])); break;
    case FLOW_GAME_VIEWPORT_WIDTH: result->bits = game->viewportSize().width; break;
    case FLOW_GAME_VIEWPORT_HEIGHT: result->bits = game->viewportSize().height; break;
    case FLOW_GAME_VIEWPORT_FILTER:
        result->bits = game->setViewportFilter(text(args[0]));
        if (!result->bits)
            report("Viewport filtering must be crisp or smooth.");
        break;
    case FLOW_GAME_POLL: result->bits = game->poll(); break;
    case FLOW_GAME_DOWN: result->bits = game->key(text(args[0]), false); break;
    case FLOW_GAME_PRESSED: result->bits = game->key(text(args[0]), true); break;
    case FLOW_GAME_VIEWPORT:
        if (!game->viewport(args[0].bits, args[1].bits, text(args[2])))
            report("Invalid 2D viewport size or scale mode.", true);
        break;
    case FLOW_GAME_CAMERA: game->camera(number(args[0]), number(args[1]), number(args[2])); break;
    case FLOW_GAME_LOAD: {
        auto loaded = game->load(args[0], text(args[1]), ++textureId);
        if (!loaded)
            report(loaded.error());
        else
            result->bits = *loaded;
        break;
    }
    case FLOW_GAME_UNLOAD: check(game->unload(args[0].bits)); break;
    case FLOW_GAME_BEGIN: {
        auto started = game->begin(args[0].bits);
        if (!started)
            report(started.error(), true);
        else
            result->bits = *started;
        break;
    }
    case FLOW_GAME_SPRITE: check(game->sprite(args[0].bits, region(args + 1), region(args + 5))); break;
    case FLOW_GAME_RECT: check(game->rect(region(args), args[4].bits)); break;
    case FLOW_GAME_PRESENT: check(game->present()); break;
    }
}
