#pragma once

#include "windowsettings.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace flow::render {

enum class Backend { OpenGL, Vulkan, Direct3D12 };
enum class Platform { Linux, Windows, MacOS };
enum class Surface { OpenGL, Vulkan, NativeWindow };
enum class ShaderFormat { Glsl, SpirV, Dxil };

struct BackendInfo {
    Backend backend;
    std::string_view name;
    Surface surface;
    ShaderFormat shaders;
};

const BackendInfo& backendInfo(Backend backend);

struct Extent {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct WindowDesc {
    std::string_view title;
    Extent size;
    bool resizable = true;
    bool highDpi = true;
    bool vsync = true;
    WindowMode mode = WindowMode::Windowed;
    LinuxWindowBackend linuxBackend = LinuxWindowBackend::Auto;
    int display = 0;
};

struct WindowEvent {
    enum class Kind { CloseRequested, DrawableResized, KeyPressed, MousePressed };
    Kind kind;
    Extent pixels;
    std::uint32_t key = 0;
    float x = 0, y = 0;
};

class Window {
public:
    virtual ~Window() = default;
    virtual Extent drawableSize() const = 0;
    virtual bool pollEvent(WindowEvent&) = 0;
};

template <class T>
using Result = std::expected<T, std::string>;

template <class Tag>
struct Handle {
    std::uint64_t id = 0;
    explicit operator bool() const { return id != 0; }
};

using Buffer = Handle<struct BufferTag>;
using Texture = Handle<struct TextureTag>;
using Sampler = Handle<struct SamplerTag>;
using Pipeline = Handle<struct PipelineTag>;

enum class BufferUsage { Vertex, Index, Uniform };
enum class TextureFormat { Rgba8Unorm, Rgba8Srgb };
enum class VertexFormat { Float2, Float3, Float4, Unorm8x4 };
enum class ShaderStage { Vertex, Fragment };
enum class Visibility { Vertex, Fragment, Both };
enum class BindingKind { UniformBuffer, SampledTexture };
enum class IndexFormat { Uint16, Uint32 };
enum class Blend { Opaque, PremultipliedAlpha };

struct TextureDesc {
    Extent size;
    TextureFormat format;
};

struct SamplerDesc {
    enum class Filter { Nearest, Linear };
    Filter filter = Filter::Nearest;
};

struct VertexAttribute {
    std::uint32_t location;
    VertexFormat format;
    std::uint32_t offset;
};

struct ShaderArtifact {
    ShaderFormat format;
    ShaderStage stage;
    std::string_view entry;
    std::span<const std::byte> bytes;
};

const ShaderArtifact* findShader(std::span<const ShaderArtifact> artifacts, Backend backend, ShaderStage stage);

struct BindingSlot {
    std::uint32_t set;
    std::uint32_t binding;
};

struct BindingLayout {
    BindingSlot slot;
    BindingKind kind;
    Visibility stages;
    std::string_view shaderName;
};

struct PipelineDesc {
    ShaderArtifact vertex;
    ShaderArtifact fragment;
    std::uint32_t vertexStride;
    std::span<const VertexAttribute> attributes;
    std::span<const BindingLayout> bindings;
    TextureFormat colorFormat;
    Blend blend = Blend::Opaque;
};

struct Rect {
    // Backbuffer pixels, with the origin at the top left.
    std::uint32_t x;
    std::uint32_t y;
    std::uint32_t width;
    std::uint32_t height;
};

struct IndexedDraw {
    Buffer vertices;
    Buffer indices;
    IndexFormat indexFormat;
    std::uint32_t firstIndex;
    std::uint32_t indexCount;
};

// Resources are owned by their device. Creation and upload consume borrowed input
// before returning. A device synchronizes uploads and defers reclamation until GPU
// work is finished. Texture rows start at the top of the image.
class Device {
public:
    virtual ~Device() = default;
    virtual std::string_view adapterName() const { return {}; }
    virtual TextureFormat backbufferFormat() const = 0;
    virtual Result<void> setVsync(bool enabled) = 0;
    virtual Result<Buffer> createBuffer(BufferUsage usage, std::size_t capacity) = 0;
    virtual Result<void> upload(Buffer buffer, std::size_t offset, std::span<const std::byte> bytes) = 0;
    virtual Result<Texture> createTexture(TextureDesc desc, std::span<const std::byte> pixels, std::size_t rowPitch) = 0;
    virtual Result<Sampler> createSampler(SamplerDesc desc) = 0;
    virtual Result<Pipeline> createPipeline(const PipelineDesc& desc) = 0;
    virtual void destroy(Buffer) = 0;
    virtual void destroy(Texture) = 0;
    virtual void destroy(Sampler) = 0;
    virtual void destroy(Pipeline) = 0;

    // One backbuffer pass per frame for the first 2D slice. False skips frames
    // when minimized or when the drawable has to be recreated. A successful
    // begin ends with either present or discardFrame.
    virtual Result<bool> beginFrame(std::array<float, 4> clearColor, Extent target = {}) = 0;
    virtual void setScissor(Rect pixels) = 0;
    virtual void bindPipeline(Pipeline pipeline) = 0;
    virtual void bindUniform(BindingSlot slot, Buffer buffer, std::size_t offset, std::size_t bytes) = 0;
    virtual void bindTexture(BindingSlot slot, Texture texture, Sampler sampler) = 0;
    virtual void drawIndexed(const IndexedDraw& draw) = 0;
    virtual Result<void> present() = 0;
    virtual Result<void> presentViewport(ViewportRect destination, SamplerDesc::Filter filter,
        std::array<float, 4> letterbox) = 0;
    virtual void discardFrame() = 0;
};

class WindowSystem {
public:
    virtual ~WindowSystem() = default;
    virtual Result<std::unique_ptr<Window>> createWindow(const WindowDesc&, Surface) = 0;
};

class BackendFactory {
public:
    virtual ~BackendFactory() = default;
    virtual Backend backend() const = 0;
    virtual Result<std::unique_ptr<Device>> createDevice(Window&) = 0;
};

class Context {
public:
    Context(Context&&) noexcept = default;

    Backend backend() const { return backend_; }
    Window& window() const { return *window_; }
    Device& device() const { return *device_; }

private:
    friend Result<Context> openContext(WindowSystem&, std::span<BackendFactory* const>,
        const WindowDesc&, Platform, Backend);
    Context(Backend backend, std::unique_ptr<Window> window, std::unique_ptr<Device> device);

    Backend backend_;
    std::unique_ptr<Window> window_;
    std::unique_ptr<Device> device_;
};

// The window system and registered factories must outlive their contexts.
Result<Context> openContext(WindowSystem&, std::span<BackendFactory* const>, const WindowDesc&, Platform, Backend);
Result<Context> openContext(WindowSystem&, std::span<BackendFactory* const>, const WindowDesc&, Platform);

} // namespace flow::render
