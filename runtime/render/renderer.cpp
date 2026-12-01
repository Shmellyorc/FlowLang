#include "renderer.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace flow::render {
namespace {

constexpr BackendInfo openGL{Backend::OpenGL, "OpenGL", Surface::OpenGL, ShaderFormat::Glsl};
constexpr BackendInfo vulkan{Backend::Vulkan, "Vulkan", Surface::Vulkan, ShaderFormat::SpirV};
constexpr BackendInfo direct3D{Backend::Direct3D12, "Direct3D 12", Surface::NativeWindow, ShaderFormat::Dxil};

} // namespace

const BackendInfo& backendInfo(Backend backend)
{
    switch (backend) {
    case Backend::OpenGL: return openGL;
    case Backend::Vulkan: return vulkan;
    case Backend::Direct3D12: return direct3D;
    }
    std::abort();
}

const ShaderArtifact* findShader(std::span<const ShaderArtifact> artifacts, Backend backend, ShaderStage stage)
{
    const auto format = backendInfo(backend).shaders;
    const auto match = std::ranges::find_if(artifacts, [format, stage](const auto& artifact) {
        return artifact.format == format && artifact.stage == stage && !artifact.entry.empty() && !artifact.bytes.empty();
    });
    return match == artifacts.end() ? nullptr : &*match;
}

Context::Context(Backend backend, std::unique_ptr<Window> window, std::unique_ptr<Device> device)
    : backend_(backend), window_(std::move(window)), device_(std::move(device))
{
}

Result<Context> openContext(WindowSystem& windows, std::span<BackendFactory* const> factories,
    const WindowDesc& desc, Platform platform, Backend selection)
{
    const auto& info = backendInfo(selection);
    const auto prefix = std::string(info.name) + ": ";
    if (selection == Backend::Direct3D12 && platform != Platform::Windows)
        return std::unexpected(prefix + "Available on Windows.");
    const auto factory = std::ranges::find_if(factories, [selection](const auto* item) {
        return item && item->backend() == selection;
    });
    if (factory == factories.end())
        return std::unexpected(prefix + "Backend is not registered.");
    auto window = windows.createWindow(desc, info.surface);
    if (!window)
        return std::unexpected(prefix + window.error());
    if (!*window)
        return std::unexpected(prefix + "Window system returned no window.");
    auto device = (*factory)->createDevice(**window);
    if (!device)
        return std::unexpected(prefix + device.error());
    if (!*device)
        return std::unexpected(prefix + "Backend returned no device.");
    return Context(selection, std::move(*window), std::move(*device));
}

Result<Context> openContext(WindowSystem& windows, std::span<BackendFactory* const> factories,
    const WindowDesc& desc, Platform platform)
{
    // Keep OpenGL first on desktop during the staged migration. On macOS the
    // Vulkan provider can use MoltenVK, with OpenGL as a fallback if registered.
    constexpr Backend windowsOrder[]{Backend::OpenGL, Backend::Direct3D12, Backend::Vulkan};
    constexpr Backend linuxOrder[]{Backend::OpenGL, Backend::Vulkan};
    constexpr Backend macOrder[]{Backend::Vulkan, Backend::OpenGL};
    const auto order = platform == Platform::Windows ? std::span<const Backend>(windowsOrder) :
        platform == Platform::MacOS ? std::span<const Backend>(macOrder) : std::span<const Backend>(linuxOrder);
    std::string errors;
    for (const auto backend : order) {
        auto context = openContext(windows, factories, desc, platform, backend);
        if (context)
            return context;
        if (!errors.empty())
            errors += '\n';
        errors += context.error();
    }
    return std::unexpected(std::move(errors));
}

} // namespace flow::render
