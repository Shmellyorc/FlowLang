#include "direct3d12.h"
#include "sdlwindow.h"
#include "dx_viewportVertex.h"
#include "dx_viewportPixel.h"

#include <SDL3/SDL_video.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_stdinc.h>

#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <vector>

namespace flow::render {
namespace {

using Microsoft::WRL::ComPtr;
constexpr UINT backBufferCount = 2;
constexpr UINT descriptorCount = 16384;

std::unexpected<std::string> failure(std::string_view operation, HRESULT code)
{
    char status[16]{};
    std::snprintf(status, sizeof(status), "0x%08lx", static_cast<unsigned long>(code));
    return std::unexpected(std::string(operation) + " failed (" + status + ").");
}

DXGI_FORMAT format(TextureFormat value)
{
    return value == TextureFormat::Rgba8Srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
}

DXGI_FORMAT format(VertexFormat value)
{
    switch (value) {
    case VertexFormat::Float2: return DXGI_FORMAT_R32G32_FLOAT;
    case VertexFormat::Float3: return DXGI_FORMAT_R32G32B32_FLOAT;
    case VertexFormat::Float4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case VertexFormat::Unorm8x4: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    return DXGI_FORMAT_UNKNOWN;
}

using Slot = std::pair<std::uint32_t, std::uint32_t>;
Slot key(BindingSlot slot) { return {slot.set, slot.binding}; }

D3D12_HEAP_PROPERTIES heapProperties(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = type;
    properties.CreationNodeMask = 1;
    properties.VisibleNodeMask = 1;
    return properties;
}

struct BufferState {
    ComPtr<ID3D12Resource> resource;
    BufferUsage usage;
    std::size_t capacity;
    std::byte* memory = nullptr;
    bool used = false;
};

struct TextureState {
    ComPtr<ID3D12Resource> resource;
    DXGI_FORMAT format;
};

struct PipelineState {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    std::vector<BindingLayout> bindings;
    UINT stride = 0;
};

D3D12_SHADER_VISIBILITY visibility(Visibility value)
{
    if (value == Visibility::Vertex) return D3D12_SHADER_VISIBILITY_VERTEX;
    if (value == Visibility::Fragment) return D3D12_SHADER_VISIBILITY_PIXEL;
    return D3D12_SHADER_VISIBILITY_ALL;
}

class Direct3D12Device final : public Device {
public:
    explicit Direct3D12Device(SdlWindow& window) : window_(window), vsync_(window.wantsVsync()) {}
    ~Direct3D12Device() override
    {
        if (queue_ && fence_ && fenceEvent_)
            (void)wait();
        if (fenceEvent_)
            CloseHandle(fenceEvent_);
    }

    Result<void> initialize()
    {
        const auto properties = SDL_GetWindowProperties(window_.nativeWindow());
        hwnd_ = static_cast<HWND>(SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        if (!hwnd_)
            return std::unexpected("SDL did not provide a Windows window handle.");
        if (SDL_GetHintBoolean("FLOWLANG_D3D12_DEBUG", false)) {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf()))))
                debug->EnableDebugLayer();
        }
        if (auto hr = CreateDXGIFactory1(IID_PPV_ARGS(factory_.GetAddressOf())); FAILED(hr))
            return failure("Creating the DXGI factory", hr);
        const auto supportsShaders = [](ID3D12Device& device) {
            D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{D3D_SHADER_MODEL_6_0};
            return SUCCEEDED(device.CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) &&
                shaderModel.HighestShaderModel >= D3D_SHADER_MODEL_6_0;
        };
        if (!SDL_GetHintBoolean("FLOWLANG_D3D12_WARP", false)) {
            for (UINT i = 0; ; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory_->EnumAdapters1(i, adapter.GetAddressOf()) != S_OK)
                    break;
                DXGI_ADAPTER_DESC1 desc{};
                ComPtr<ID3D12Device> candidate;
                if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                    SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(candidate.GetAddressOf()))) &&
                    supportsShaders(*candidate.Get())) {
                    device_ = std::move(candidate);
                    char name[256]{};
                    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
                    adapterName_ = name;
                    break;
                }
            }
        }
        if (!device_) {
            ComPtr<IDXGIAdapter1> warp;
            if (auto hr = factory_->EnumWarpAdapter(IID_PPV_ARGS(warp.GetAddressOf())); FAILED(hr))
                return failure("Finding a Direct3D 12 hardware or WARP adapter", hr);
            if (auto hr = D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device_.GetAddressOf())); FAILED(hr))
                return failure("Creating a Direct3D 12 WARP device", hr);
            adapterName_ = "Microsoft WARP (software)";
        }
        if (!supportsShaders(*device_.Get()))
            return std::unexpected("The Direct3D 12 adapter needs Shader Model 6.0.");
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        if (auto hr = device_->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(queue_.GetAddressOf())); FAILED(hr))
            return failure("Creating the Direct3D 12 queue", hr);
        if (auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence_.GetAddressOf())); FAILED(hr))
            return failure("Creating the Direct3D 12 fence", hr);
        fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent_)
            return failure("Creating the Direct3D 12 fence event", HRESULT_FROM_WIN32(GetLastError()));
        if (auto status = createCommands(commands_, list_); !status)
            return status;
        if (auto status = createCommands(uploadCommands_, uploadList_); !status)
            return status;
        if (auto status = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, backBufferCount + 1, false, rtv_); !status)
            return status;
        if (auto status = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptorCount, true, images_); !status)
            return status;
        if (auto status = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2, true, samplers_); !status)
            return status;
        for (UINT i = 0; i < 2; ++i) {
            D3D12_SAMPLER_DESC sampler{};
            sampler.Filter = i ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MaxAnisotropy = 1;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.MaxLOD = D3D12_FLOAT32_MAX;
            device_->CreateSampler(&sampler, cpu(samplers_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, i));
        }
        const std::array bindings{BindingLayout{{0, 0}, BindingKind::SampledTexture, Visibility::Fragment, "image"}};
        auto pipeline = buildPipeline({
            {ShaderFormat::Dxil, ShaderStage::Vertex, "viewportVertex", std::as_bytes(std::span(flowDxViewportVertex))},
            {ShaderFormat::Dxil, ShaderStage::Fragment, "viewportPixel", std::as_bytes(std::span(flowDxViewportPixel))},
            0, {}, bindings, TextureFormat::Rgba8Unorm});
        if (!pipeline)
            return std::unexpected(pipeline.error());
        presentation_ = std::move(*pipeline);
        BOOL allow = FALSE;
        ComPtr<IDXGIFactory5> featureFactory;
        if (SUCCEEDED(factory_.As(&featureFactory)) &&
            SUCCEEDED(featureFactory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
            allowTearing_ = allow != FALSE;
        return {};
    }

    std::string_view adapterName() const override { return adapterName_; }
    TextureFormat backbufferFormat() const override { return TextureFormat::Rgba8Unorm; }
    Result<void> setVsync(bool enabled) override { vsync_ = enabled; return {}; }

    Result<Buffer> createBuffer(BufferUsage usage, std::size_t capacity) override
    {
        if (!capacity || capacity > UINT_MAX - 255u)
            return std::unexpected("Invalid Direct3D 12 buffer capacity.");
        auto buffer = allocateBuffer(usage, capacity);
        if (!buffer)
            return std::unexpected(buffer.error());
        const Buffer id{++next_};
        buffers_.emplace(id.id, std::move(*buffer));
        return id;
    }

    Result<void> upload(Buffer id, std::size_t offset, std::span<const std::byte> bytes) override
    {
        auto it = buffers_.find(id.id);
        if (it == buffers_.end() || offset > it->second.capacity || bytes.size() > it->second.capacity - offset)
            return std::unexpected("Direct3D 12 buffer upload is out of range.");
        if (bytes.empty())
            return {};
        auto& buffer = it->second;
        if (buffer.used) {
            auto replacement = allocateBuffer(buffer.usage, buffer.capacity);
            if (!replacement)
                return std::unexpected(replacement.error());
            std::memcpy(replacement->memory, buffer.memory, buffer.capacity);
            retain(buffer.resource);
            buffer = std::move(*replacement);
        }
        std::memcpy(buffer.memory + offset, bytes.data(), bytes.size());
        return {};
    }

    Result<Texture> createTexture(TextureDesc desc, std::span<const std::byte> pixels, std::size_t rowPitch) override
    {
        if (!deviceError_.empty())
            return std::unexpected(deviceError_);
        if (!desc.size.width || !desc.size.height || desc.size.width > 16384 || desc.size.height > 16384 ||
            rowPitch < std::size_t(desc.size.width) * 4 || pixels.size() / rowPitch < desc.size.height)
            return std::unexpected("Invalid Direct3D 12 texture dimensions or row pitch.");
        const auto pixelFormat = format(desc.format);
        auto texture = makeTexture(desc.size, pixelFormat, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!texture)
            return std::unexpected(texture.error());
        const auto targetDesc = (*texture)->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 size = 0;
        device_->GetCopyableFootprints(&targetDesc, 0, 1, 0, &layout, nullptr, nullptr, &size);
        auto staging = allocateBuffer(BufferUsage::Vertex, std::size_t(size));
        if (!staging)
            return std::unexpected(staging.error());
        for (UINT row = 0; row < desc.size.height; ++row)
            std::memcpy(staging->memory + layout.Offset + row * std::size_t(layout.Footprint.RowPitch),
                        pixels.data() + row * rowPitch, std::size_t(desc.size.width) * 4);
        if (auto status = reset(uploadCommands_.Get(), uploadList_.Get()); !status)
            return std::unexpected(status.error());
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = staging->resource.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = layout;
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = texture->Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        uploadList_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(uploadList_.Get(), texture->Get(), D3D12_RESOURCE_STATE_COPY_DEST, shaderRead);
        if (auto status = submit(uploadList_.Get()); !status)
            return std::unexpected(status.error());
        if (auto status = wait(); !status) {
            deviceError_ = status.error();
            retained_.emplace_back(staging->resource.Get());
            retained_.emplace_back(texture->Get());
            return std::unexpected(deviceError_);
        }
        const Texture id{++next_};
        textures_.emplace(id.id, TextureState{std::move(*texture), pixelFormat});
        return id;
    }

    Result<Sampler> createSampler(SamplerDesc desc) override
    {
        const Sampler id{++next_};
        samplerFilters_.emplace(id.id, desc.filter);
        return id;
    }

    Result<Pipeline> createPipeline(const PipelineDesc& desc) override
    {
        auto pipeline = buildPipeline(desc);
        if (!pipeline)
            return std::unexpected(pipeline.error());
        const Pipeline id{++next_};
        pipelines_.emplace(id.id, std::move(*pipeline));
        return id;
    }

    void destroy(Buffer id) override
    {
        auto found = buffers_.find(id.id);
        if (found == buffers_.end()) return;
        retain(found->second.resource);
        buffers_.erase(found);
    }
    void destroy(Texture id) override
    {
        auto found = textures_.find(id.id);
        if (found == textures_.end()) return;
        retain(found->second.resource);
        textures_.erase(found);
    }
    void destroy(Sampler id) override { samplerFilters_.erase(id.id); }
    void destroy(Pipeline id) override
    {
        auto found = pipelines_.find(id.id);
        if (found == pipelines_.end()) return;
        retain(found->second.root);
        retain(found->second.pipeline);
        pipelines_.erase(found);
    }

    Result<bool> beginFrame(std::array<float, 4> clear, Extent target) override
    {
        if (!deviceError_.empty())
            return std::unexpected(deviceError_);
        if (recording_)
            return std::unexpected("A Direct3D 12 frame is already open.");
        const auto size = window_.drawableSize();
        if (!size.width || !size.height || IsIconic(hwnd_))
            return false;
        if (auto status = resize(size); !status)
            return std::unexpected(status.error());
        if (!target.width || !target.height)
            target = size;
        if (!viewport_ || viewportSize_.width != target.width || viewportSize_.height != target.height) {
            auto image = makeTexture(target, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, shaderRead);
            if (!image)
                return std::unexpected(image.error());
            viewport_ = std::move(*image);
            viewportSize_ = target;
            device_->CreateRenderTargetView(viewport_.Get(), nullptr, viewportRtv());
        }
        if (auto status = reset(commands_.Get(), list_.Get()); !status)
            return std::unexpected(status.error());
        recording_ = true;
        nextDescriptor_ = 0;
        frameError_.clear();
        bound_ = {};
        texturesBound_.clear();
        uniformsBound_.clear();
        ID3D12DescriptorHeap* heaps[]{images_.Get(), samplers_.Get()};
        list_->SetDescriptorHeaps(UINT(std::size(heaps)), heaps);
        transition(list_.Get(), viewport_.Get(), shaderRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const auto handle = viewportRtv();
        list_->OMSetRenderTargets(1, &handle, FALSE, nullptr);
        list_->ClearRenderTargetView(handle, clear.data(), 0, nullptr);
        const D3D12_VIEWPORT viewport{0, 0, float(target.width), float(target.height), 0, 1};
        list_->RSSetViewports(1, &viewport);
        setScissor({0, 0, target.width, target.height});
        list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        return true;
    }

    void setScissor(Rect rect) override
    {
        if (!recording_) return;
        const auto coordinate = [](std::uint64_t value, UINT extent) { return LONG(std::min<std::uint64_t>(value, extent)); };
        const D3D12_RECT scissor{coordinate(rect.x, viewportSize_.width), coordinate(rect.y, viewportSize_.height),
            coordinate(std::uint64_t(rect.x) + rect.width, viewportSize_.width),
            coordinate(std::uint64_t(rect.y) + rect.height, viewportSize_.height)};
        list_->RSSetScissorRects(1, &scissor);
    }

    void bindPipeline(Pipeline pipeline) override { bound_ = pipeline; }
    void bindUniform(BindingSlot slot, Buffer buffer, std::size_t offset, std::size_t bytes) override
    {
        uniformsBound_[key(slot)] = {buffer, offset, bytes};
    }
    void bindTexture(BindingSlot slot, Texture texture, Sampler sampler) override
    {
        texturesBound_[key(slot)] = {texture, sampler};
    }

    void drawIndexed(const IndexedDraw& draw) override
    {
        if (!recording_ || !frameError_.empty() || !draw.indexCount)
            return;
        const auto pipeline = pipelines_.find(bound_.id);
        const auto vertex = buffers_.find(draw.vertices.id);
        const auto index = buffers_.find(draw.indices.id);
        const bool shortIndex = draw.indexFormat == IndexFormat::Uint16;
        const auto count = std::uint64_t(draw.firstIndex) + draw.indexCount;
        if (pipeline == pipelines_.end() || vertex == buffers_.end() || index == buffers_.end() ||
            vertex->second.usage != BufferUsage::Vertex || index->second.usage != BufferUsage::Index ||
            count > index->second.capacity / (shortIndex ? 2 : 4)) {
            frameError_ = "Invalid Direct3D 12 indexed draw.";
            return;
        }

        auto& state = pipeline->second;
        list_->SetGraphicsRootSignature(state.root.Get());
        list_->SetPipelineState(state.pipeline.Get());
        UINT root = 0;
        for (const auto& binding : state.bindings) {
            if (binding.kind == BindingKind::UniformBuffer) {
                if (!bindConstant(root++, key(binding.slot)))
                    return;
            } else {
                const auto attached = texturesBound_.find(key(binding.slot));
                if (attached == texturesBound_.end()) {
                    frameError_ = "A Direct3D 12 texture binding is missing.";
                    return;
                }
                const auto image = textures_.find(attached->second.first.id);
                const auto sampler = samplerFilters_.find(attached->second.second.id);
                if (image == textures_.end() || sampler == samplerFilters_.end() ||
                    !bindImage(root, image->second.resource.Get(), image->second.format, sampler->second)) {
                    frameError_ = "A Direct3D 12 texture or sampler is invalid, or the frame descriptor heap is full.";
                    return;
                }
                root += 2;
            }
        }
        const D3D12_VERTEX_BUFFER_VIEW vertices{vertex->second.resource->GetGPUVirtualAddress(),
            UINT(vertex->second.capacity), state.stride};
        const D3D12_INDEX_BUFFER_VIEW indices{index->second.resource->GetGPUVirtualAddress(), UINT(index->second.capacity),
            shortIndex ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
        list_->IASetVertexBuffers(0, 1, &vertices);
        list_->IASetIndexBuffer(&indices);
        list_->DrawIndexedInstanced(draw.indexCount, 1, draw.firstIndex, 0, 0);
        vertex->second.used = index->second.used = true;
    }

    Result<void> present() override
    {
        return presentViewport({0, 0, int(swapSize_.width), int(swapSize_.height)}, SamplerDesc::Filter::Nearest, {});
    }

    Result<void> presentViewport(ViewportRect dest, SamplerDesc::Filter filter, std::array<float, 4> letterbox) override
    {
        if (!recording_)
            return std::unexpected("No Direct3D 12 frame is open.");
        if (!frameError_.empty()) {
            auto error = frameError_;
            discardFrame();
            return std::unexpected(std::move(error));
        }
        auto index = swap_->GetCurrentBackBufferIndex();
        auto* back = backBuffers_[index].Get();
        transition(list_.Get(), viewport_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, shaderRead);
        transition(list_.Get(), back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const auto handle = cpu(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, index);
        list_->OMSetRenderTargets(1, &handle, FALSE, nullptr);
        list_->ClearRenderTargetView(handle, letterbox.data(), 0, nullptr);
        if (dest.width > 0 && dest.height > 0) {
            const D3D12_VIEWPORT vp{float(dest.x), float(dest.y), float(dest.width), float(dest.height), 0, 1};
            const D3D12_RECT clip{0, 0, LONG(swapSize_.width), LONG(swapSize_.height)};
            list_->RSSetViewports(1, &vp);
            list_->RSSetScissorRects(1, &clip);
            list_->SetGraphicsRootSignature(presentation_.root.Get());
            list_->SetPipelineState(presentation_.pipeline.Get());
            if (!bindImage(0, viewport_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, filter)) {
                discardFrame();
                return std::unexpected("The Direct3D 12 frame descriptor heap is full.");
            }
            list_->DrawInstanced(3, 1, 0, 0);
        }
        transition(list_.Get(), back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        if (auto status = submit(list_.Get()); !status) {
            finishFrame();
            return status;
        }
        const auto hr = swap_->Present(vsync_ ? 1 : 0, !vsync_ && allowTearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
        if (auto status = wait(); !status) {
            deviceError_ = status.error();
            recording_ = false;
            return status;
        }
        finishFrame();
        if (FAILED(hr))
            return failure("Presenting the Direct3D 12 frame", hr);
        return {};
    }

    void discardFrame() override
    {
        if (!recording_) return;
        list_->Close();
        finishFrame();
    }

private:
    static constexpr auto shaderRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    using Uniform = std::tuple<Buffer, std::size_t, std::size_t>;

    void finishFrame()
    {
        recording_ = false;
        for (auto& [id, buffer] : buffers_)
            buffer.used = false;
        retained_.clear();
    }

    template<class T>
    void retain(const ComPtr<T>& resource)
    {
        if (recording_ || !deviceError_.empty())
            retained_.emplace_back(resource.Get());
    }

    Result<void> wait()
    {
        const UINT64 value = ++fenceValue_;
        if (auto hr = queue_->Signal(fence_.Get(), value); FAILED(hr))
            return failure("Signaling the Direct3D 12 queue", hr);
        if (fence_->GetCompletedValue() < value) {
            if (auto hr = fence_->SetEventOnCompletion(value, fenceEvent_); FAILED(hr))
                return failure("Waiting for Direct3D 12 GPU work", hr);
            if (WaitForSingleObject(fenceEvent_, 5000) != WAIT_OBJECT_0)
                return std::unexpected("Direct3D 12 GPU work timed out.");
        }
        if (auto hr = device_->GetDeviceRemovedReason(); FAILED(hr))
            return failure("Checking the Direct3D 12 device", hr);
        return {};
    }

    Result<void> createCommands(ComPtr<ID3D12CommandAllocator>& allocator, ComPtr<ID3D12GraphicsCommandList>& list)
    {
        if (auto hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf())); FAILED(hr))
            return failure("Creating a Direct3D 12 command allocator", hr);
        if (auto hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                IID_PPV_ARGS(list.GetAddressOf())); FAILED(hr))
            return failure("Creating a Direct3D 12 command list", hr);
        if (auto hr = list->Close(); FAILED(hr))
            return failure("Closing the initial Direct3D 12 command list", hr);
        return {};
    }

    Result<void> reset(ID3D12CommandAllocator* allocator, ID3D12GraphicsCommandList* list)
    {
        if (auto hr = allocator->Reset(); FAILED(hr))
            return failure("Resetting a Direct3D 12 command allocator", hr);
        if (auto hr = list->Reset(allocator, nullptr); FAILED(hr))
            return failure("Resetting a Direct3D 12 command list", hr);
        return {};
    }

    Result<void> submit(ID3D12GraphicsCommandList* list)
    {
        if (auto hr = list->Close(); FAILED(hr))
            return failure("Closing a Direct3D 12 command list", hr);
        ID3D12CommandList* commands[]{list};
        queue_->ExecuteCommandLists(1, commands);
        return {};
    }

    static void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
        list->ResourceBarrier(1, &barrier);
    }

    Result<void> makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, bool visible, ComPtr<ID3D12DescriptorHeap>& heap)
    {
        const D3D12_DESCRIPTOR_HEAP_DESC desc{type, count,
            visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        if (auto hr = device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.GetAddressOf())); FAILED(hr))
            return failure("Creating a Direct3D 12 descriptor heap", hr);
        return {};
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu(ID3D12DescriptorHeap* heap, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT index) const
    {
        auto handle = heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T(index) * device_->GetDescriptorHandleIncrementSize(type);
        return handle;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE gpu(ID3D12DescriptorHeap* heap, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT index) const
    {
        auto handle = heap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += UINT64(index) * device_->GetDescriptorHandleIncrementSize(type);
        return handle;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE viewportRtv() const { return cpu(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, backBufferCount); }

    bool bindImage(UINT root, ID3D12Resource* resource, DXGI_FORMAT pixelFormat, SamplerDesc::Filter filter)
    {
        if (nextDescriptor_ >= descriptorCount)
            return false;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = pixelFormat;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        const auto index = nextDescriptor_++;
        device_->CreateShaderResourceView(resource, &view, cpu(images_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index));
        list_->SetGraphicsRootDescriptorTable(root, gpu(images_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index));
        list_->SetGraphicsRootDescriptorTable(root + 1, gpu(samplers_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
            filter == SamplerDesc::Filter::Linear ? 1 : 0));
        return true;
    }

    bool bindConstant(UINT root, Slot slot)
    {
        const auto binding = uniformsBound_.find(slot);
        if (binding != uniformsBound_.end()) {
            const auto [id, offset, bytes] = binding->second;
            const auto found = buffers_.find(id.id);
            if (found != buffers_.end() && found->second.usage == BufferUsage::Uniform && bytes && bytes <= 65536 &&
                offset <= found->second.capacity && bytes <= found->second.capacity - offset) {
                auto& source = found->second;
                const UINT rounded = (UINT(bytes) + 255u) & ~255u;
                if (offset % 256 == 0 && rounded <= ((source.capacity + 255u) & ~std::size_t(255)) - offset) {
                    list_->SetGraphicsRootConstantBufferView(root, source.resource->GetGPUVirtualAddress() + offset);
                    source.used = true;
                    return true;
                }
                auto aligned = allocateBuffer(BufferUsage::Uniform, rounded);
                if (aligned) {
                    std::memcpy(aligned->memory, source.memory + offset, bytes);
                    list_->SetGraphicsRootConstantBufferView(root, aligned->resource->GetGPUVirtualAddress());
                    retain(aligned->resource);
                    return true;
                }
                frameError_ = aligned.error();
                return false;
            }
        }
        frameError_ = "A Direct3D 12 constant buffer binding is missing or out of range.";
        return false;
    }

    Result<PipelineState> buildPipeline(const PipelineDesc& desc)
    {
        if (desc.vertex.format != ShaderFormat::Dxil || desc.fragment.format != ShaderFormat::Dxil ||
            desc.vertex.bytes.empty() || desc.fragment.bytes.empty())
            return std::unexpected("A Direct3D 12 pipeline requires vertex and pixel DXIL.");
        std::vector<D3D12_INPUT_ELEMENT_DESC> inputs;
        for (const auto& input : desc.attributes)
            inputs.push_back({"ATTR", input.location, format(input.format), 0, input.offset, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0});
        std::vector<D3D12_ROOT_PARAMETER> parameters;
        std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
        ranges.reserve(desc.bindings.size() * 2);
        for (const auto& binding : desc.bindings) {
            D3D12_ROOT_PARAMETER parameter{};
            parameter.ShaderVisibility = visibility(binding.stages);
            if (binding.kind == BindingKind::UniformBuffer) {
                parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
                parameter.Descriptor = {binding.slot.binding, binding.slot.set};
                parameters.push_back(parameter);
                continue;
            }
            for (const auto type : {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER}) {
                ranges.push_back({type, 1, binding.slot.binding, binding.slot.set, 0});
                parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                parameter.DescriptorTable = {1, &ranges.back()};
                parameters.push_back(parameter);
            }
        }
        const D3D12_ROOT_SIGNATURE_DESC signature{UINT(parameters.size()), parameters.data(), 0, nullptr,
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> serialized, errors;
        if (auto hr = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1,
                serialized.GetAddressOf(), errors.GetAddressOf()); FAILED(hr)) {
            if (errors)
                return std::unexpected(std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()));
            return failure("Serializing the Direct3D 12 root signature", hr);
        }
        PipelineState result;
        result.stride = desc.vertexStride;
        result.bindings.assign(desc.bindings.begin(), desc.bindings.end());
        if (auto hr = device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                IID_PPV_ARGS(result.root.GetAddressOf())); FAILED(hr))
            return failure("Creating a Direct3D 12 root signature", hr);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature = result.root.Get();
        state.VS = {desc.vertex.bytes.data(), desc.vertex.bytes.size()};
        state.PS = {desc.fragment.bytes.data(), desc.fragment.bytes.size()};
        state.InputLayout = {inputs.data(), UINT(inputs.size())};
        state.SampleMask = UINT_MAX;
        state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        state.RasterizerState.DepthClipEnable = TRUE;
        state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        state.DepthStencilState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
        state.DepthStencilState.BackFace = state.DepthStencilState.FrontFace;
        auto& blend = state.BlendState.RenderTarget[0];
        blend.BlendEnable = desc.blend == Blend::PremultipliedAlpha;
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        state.NumRenderTargets = 1;
        state.RTVFormats[0] = format(desc.colorFormat);
        state.SampleDesc.Count = 1;
        if (auto hr = device_->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(result.pipeline.GetAddressOf())); FAILED(hr))
            return failure("Creating a Direct3D 12 graphics pipeline", hr);
        return result;
    }

    Result<BufferState> allocateBuffer(BufferUsage usage, std::size_t capacity)
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = usage == BufferUsage::Uniform ? (capacity + 255u) & ~std::size_t(255) : capacity;
        desc.Height = 1;
        desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const auto heap = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
        BufferState state{{}, usage, capacity};
        if (auto hr = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(state.resource.GetAddressOf())); FAILED(hr))
            return failure("Allocating a Direct3D 12 upload buffer", hr);
        const D3D12_RANGE noReads{0, 0};
        void* memory = nullptr;
        if (auto hr = state.resource->Map(0, &noReads, &memory); FAILED(hr))
            return failure("Mapping a Direct3D 12 upload buffer", hr);
        state.memory = static_cast<std::byte*>(memory);
        return state;
    }

    Result<ComPtr<ID3D12Resource>> makeTexture(Extent extent, DXGI_FORMAT pixelFormat,
        D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initial)
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = extent.width;
        desc.Height = extent.height;
        desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = pixelFormat;
        desc.Flags = flags;
        const auto heap = heapProperties(D3D12_HEAP_TYPE_DEFAULT);
        ComPtr<ID3D12Resource> resource;
        if (auto hr = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial, nullptr,
                IID_PPV_ARGS(resource.GetAddressOf())); FAILED(hr))
            return failure("Allocating a Direct3D 12 texture", hr);
        return resource;
    }

    Result<void> resize(Extent extent)
    {
        if (swap_ && swapSize_.width == extent.width && swapSize_.height == extent.height)
            return {};
        const UINT flags = allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        if (!swap_) {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = extent.width;
            desc.Height = extent.height;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = backBufferCount;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.Flags = flags;
            ComPtr<IDXGISwapChain1> swap;
            if (auto hr = factory_->CreateSwapChainForHwnd(queue_.Get(), hwnd_, &desc, nullptr, nullptr, swap.GetAddressOf()); FAILED(hr))
                return failure("Creating the Direct3D 12 window swap chain", hr);
            factory_->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
            if (auto hr = swap.As(&swap_); FAILED(hr))
                return failure("Opening the Direct3D 12 swap chain", hr);
        } else {
            swapSize_ = {};
            for (auto& buffer : backBuffers_)
                buffer.Reset();
            if (auto hr = swap_->ResizeBuffers(backBufferCount, extent.width, extent.height, DXGI_FORMAT_UNKNOWN, flags); FAILED(hr))
                return failure("Resizing the Direct3D 12 swap chain", hr);
        }
        for (UINT i = 0; i < backBufferCount; ++i) {
            if (auto hr = swap_->GetBuffer(i, IID_PPV_ARGS(backBuffers_[i].GetAddressOf())); FAILED(hr))
                return failure("Opening a Direct3D 12 swap-chain buffer", hr);
            device_->CreateRenderTargetView(backBuffers_[i].Get(), nullptr, cpu(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, i));
        }
        swapSize_ = extent;
        return {};
    }

    SdlWindow& window_;
    HWND hwnd_ = nullptr;
    bool vsync_;
    bool allowTearing_ = false;
    bool recording_ = false;
    HANDLE fenceEvent_ = nullptr;
    UINT64 fenceValue_ = 0;
    UINT64 next_ = 0;
    UINT nextDescriptor_ = 0;
    Extent viewportSize_, swapSize_;
    std::string frameError_, deviceError_, adapterName_;
    ComPtr<IDXGIFactory4> factory_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<IDXGISwapChain3> swap_;
    std::array<ComPtr<ID3D12Resource>, backBufferCount> backBuffers_;
    ComPtr<ID3D12Resource> viewport_;
    ComPtr<ID3D12CommandAllocator> commands_, uploadCommands_;
    ComPtr<ID3D12GraphicsCommandList> list_, uploadList_;
    ComPtr<ID3D12DescriptorHeap> rtv_, images_, samplers_;
    PipelineState presentation_;
    Pipeline bound_;
    std::map<std::uint64_t, BufferState> buffers_;
    std::map<std::uint64_t, TextureState> textures_;
    std::map<std::uint64_t, SamplerDesc::Filter> samplerFilters_;
    std::map<std::uint64_t, PipelineState> pipelines_;
    std::map<Slot, Uniform> uniformsBound_;
    std::map<Slot, std::pair<Texture, Sampler>> texturesBound_;
    std::vector<ComPtr<IUnknown>> retained_;
};

} // namespace

Result<std::unique_ptr<Device>> Direct3D12Factory::createDevice(Window& window)
{
    auto* native = dynamic_cast<SdlWindow*>(&window);
    if (!native)
        return std::unexpected("Direct3D 12 requires the SDL Windows window.");
    auto device = std::make_unique<Direct3D12Device>(*native);
    if (auto result = device->initialize(); !result)
        return std::unexpected(result.error());
    return device;
}

} // namespace flow::render
