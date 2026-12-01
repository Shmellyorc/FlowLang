#include "runtime/render/vulkan.h"
#include "runtime/render/sdlwindow.h"

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace {

using namespace flow::render;

std::vector<char> load(const char* path)
{
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

Result<void> probe(const char* vertexFile, const char* fragmentFile)
{
    SdlWindowSystem windows;
    VulkanFactory vulkan;
    BackendFactory* factories[]{&vulkan};
#ifdef __APPLE__
    constexpr auto platform = Platform::MacOS;
#else
    constexpr auto platform = Platform::Linux;
#endif
    auto context = openContext(windows, factories, {"FlowLang Vulkan Verification", {480, 300}},
        platform, Backend::Vulkan);
    if (!context)
        return std::unexpected(context.error());
    auto& device = context->device();
    struct Vertex {
        std::array<float, 2> position, uv;
        std::array<std::uint8_t, 4> tint;
        std::array<float, 4> bounds;
    };
    constexpr std::array attributes{
        VertexAttribute{0, VertexFormat::Float2, offsetof(Vertex, position)},
        VertexAttribute{1, VertexFormat::Float2, offsetof(Vertex, uv)},
        VertexAttribute{2, VertexFormat::Unorm8x4, offsetof(Vertex, tint)},
        VertexAttribute{3, VertexFormat::Float4, offsetof(Vertex, bounds)}};
    constexpr BindingSlot imageSlot{0, 0};
    constexpr std::array bindings{BindingLayout{imageSlot, BindingKind::SampledTexture, Visibility::Fragment, "image"}};
    const auto vert = load(vertexFile), frag = load(fragmentFile);
    auto pipeline = device.createPipeline({
        {ShaderFormat::SpirV, ShaderStage::Vertex, "main", std::as_bytes(std::span(vert))},
        {ShaderFormat::SpirV, ShaderStage::Fragment, "main", std::as_bytes(std::span(frag))},
        sizeof(Vertex), attributes, bindings, device.backbufferFormat(), Blend::PremultipliedAlpha});
    if (!pipeline)
        return std::unexpected(pipeline.error());
    constexpr std::array<std::uint8_t, 4> tint{255, 255, 255, 255};
    constexpr std::array<float, 4> bounds{0, 0, 1, 1};
    constexpr std::array vertices{
        Vertex{{-.8f, .8f}, {0, 0}, tint, bounds}, Vertex{{.8f, .8f}, {1, 0}, tint, bounds},
        Vertex{{.8f, -.8f}, {1, 1}, tint, bounds}, Vertex{{-.8f, -.8f}, {0, 1}, tint, bounds}};
    constexpr std::array<std::uint16_t, 6> indices{0, 1, 2, 2, 3, 0};
    constexpr std::array<std::uint8_t, 16> pixels{255, 64, 32, 255, 64, 255, 32, 255, 32, 64, 255, 255, 255, 255, 255, 255};
    auto vertexBuffer = device.createBuffer(BufferUsage::Vertex, sizeof(vertices));
    auto indexBuffer = device.createBuffer(BufferUsage::Index, sizeof(indices));
    auto uniformBuffer = device.createBuffer(BufferUsage::Uniform, 16);
    auto image = device.createTexture({{2, 2}, TextureFormat::Rgba8Unorm}, std::as_bytes(std::span(pixels)), 8);
    auto sampler = device.createSampler({SamplerDesc::Filter::Linear});
    if (!vertexBuffer || !indexBuffer || !uniformBuffer || !image || !sampler)
        return std::unexpected(!vertexBuffer ? vertexBuffer.error() : !indexBuffer ? indexBuffer.error() :
            !uniformBuffer ? uniformBuffer.error() : !image ? image.error() : sampler.error());
    if (auto upload = device.upload(*vertexBuffer, 0, std::as_bytes(std::span(vertices))); !upload)
        return upload;
    if (auto upload = device.upload(*indexBuffer, 0, std::as_bytes(std::span(indices))); !upload)
        return upload;
    constexpr std::array<float, 4> uniform{1.f, 1.f, 1.f, 1.f};
    if (auto upload = device.upload(*uniformBuffer, 0, std::as_bytes(std::span(uniform))); !upload)
        return upload;

    for (int i = 0; i < 5; ++i) {
        WindowEvent event{};
        while (context->window().pollEvent(event)) {}
        auto frame = device.beginFrame({.1f, .2f, .3f, 1.f}, {320, 200});
        if (!frame)
            return std::unexpected(frame.error());
        if (!*frame)
            return std::unexpected("The Vulkan surface did not yield a drawable frame.");
        device.bindPipeline(*pipeline);
        device.bindTexture(imageSlot, *image, *sampler);
        device.drawIndexed({*vertexBuffer, *indexBuffer, IndexFormat::Uint16, 0, 6});
        if (auto upload = device.upload(*vertexBuffer, 0, std::as_bytes(std::span(vertices))); !upload)
            return upload;
        device.drawIndexed({*vertexBuffer, *indexBuffer, IndexFormat::Uint16, 0, 6});
        if (auto result = device.presentViewport({0, 0, 480, 300}, SamplerDesc::Filter::Linear, {}); !result)
            return result;
    }
    return {};
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2;
    if (auto result = probe(argv[1], argv[2]); !result) {
        std::cerr << result.error() << '\n';
        return 1;
    }
    std::cout << "Presented five indexed, textured Vulkan frames using FlowLang's viewport.\n";
}
