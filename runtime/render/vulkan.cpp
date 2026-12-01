#include "vulkan.h"
#include "sdlwindow.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.hpp>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>

namespace flow::render {
namespace {

constexpr auto viewportFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr std::uint32_t maxDescriptors = 16384;

template<class T>
T structure(VkStructureType type)
{
    T value{};
    value.sType = type;
    return value;
}

std::unexpected<std::string> vkError(std::string message, VkResult status)
{
    return std::unexpected(std::move(message) + " (Vulkan " + std::to_string(status) + ").");
}

template<class T, class F>
Result<std::vector<T>> enumerate(F read)
{
    std::uint32_t count = 0;
    for (;;) {
        if (const auto status = read(&count, nullptr); status != VK_SUCCESS)
            return vkError("Could not enumerate Vulkan capabilities", status);
        std::vector<T> list(count);
        const auto status = read(&count, list.data());
        if (status == VK_SUCCESS) {
            list.resize(count);
            return list;
        }
        if (status != VK_INCOMPLETE)
            return vkError("Could not enumerate Vulkan capabilities", status);
    }
}

bool hasExtension(const std::vector<VkExtensionProperties>& extensions, std::string_view name)
{
    return std::ranges::any_of(extensions, [&](const auto& entry) { return name == entry.extensionName; });
}

struct RawBuffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
    void* mapped = nullptr;
};

struct RawImage {
    VkImage handle{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

struct BufferState {
    RawBuffer buffer;
    BufferUsage usage;
    std::size_t capacity;
    bool recorded = false;
};

struct PipelineState {
    VkPipeline handle{};
    VkPipelineLayout layout{};
    std::vector<VkDescriptorSetLayout> sets;
    std::vector<BindingLayout> bindings;
};

struct ImageBinding {
    Texture texture;
    Sampler sampler;
};

struct UniformBinding {
    Buffer buffer;
    std::size_t offset, bytes;
};

using Slot = std::pair<std::uint32_t, std::uint32_t>;

class VulkanDevice final : public Device {
public:
    explicit VulkanDevice(SdlWindow& window) : window_(window), vsync_(window.wantsVsync()) {}

    ~VulkanDevice() override
    {
        if (device_) {
            vk_.vkDeviceWaitIdle(device_);
            for (const auto& [id, pipeline] : pipelines_)
                freePipeline(pipeline);
            for (const auto& [id, buffer] : buffers_)
                freeBuffer(buffer.buffer);
            for (const auto& [id, image] : textures_)
                freeImage(image);
            for (const auto& [id, sampler] : samplers_)
                vk_.vkDestroySampler(device_, sampler, nullptr);
            releaseRetired();
            releaseChain();
            releaseViewport();
            vk_.vkDestroySemaphore(device_, acquired_, nullptr);
            vk_.vkDestroyDescriptorPool(device_, descriptors_, nullptr);
            vk_.vkDestroyRenderPass(device_, renderPass_, nullptr);
            vk_.vkDestroyCommandPool(device_, commands_, nullptr);
            vk_.vkDestroyDevice(device_, nullptr);
        }
        if (surface_)
            SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
        if (instance_)
            vk_.vkDestroyInstance(instance_, nullptr);
    }

    Result<void> initialize()
    {
        const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
        if (!get)
            return std::unexpected(SDL_GetError());
        vk_.init(get);
        std::uint32_t count = 0;
        const auto extensions = SDL_Vulkan_GetInstanceExtensions(&count);
        if (!extensions)
            return std::unexpected(SDL_GetError());
        std::vector<const char*> enabled(extensions, extensions + count);
        const auto instanceExtensions = enumerate<VkExtensionProperties>([&](auto* size, VkExtensionProperties* values) {
            return vk_.vkEnumerateInstanceExtensionProperties(nullptr, size, values);
        });
        if (!instanceExtensions)
            return std::unexpected(instanceExtensions.error());

        auto app = structure<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "FlowLang Game";
        app.apiVersion = VK_API_VERSION_1_1;
        auto info = structure<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        if (hasExtension(*instanceExtensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
            enabled.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
        info.pApplicationInfo = &app;
        info.enabledExtensionCount = std::uint32_t(enabled.size());
        info.ppEnabledExtensionNames = enabled.data();
        if (const auto result = vk_.vkCreateInstance(&info, nullptr, &instance_); result != VK_SUCCESS)
            return vkError("Could not create a Vulkan 1.1 instance", result);
        vk_.init(vk::Instance(instance_));
        if (!SDL_Vulkan_CreateSurface(window_.nativeWindow(), instance_, nullptr, &surface_))
            return std::unexpected(SDL_GetError());
        if (auto device = createDevice(); !device)
            return device;
        return createFrameResources();
    }

    TextureFormat backbufferFormat() const override { return TextureFormat::Rgba8Unorm; }

    Result<void> setVsync(bool enabled) override
    {
        if (vsync_ != enabled) {
            vsync_ = enabled;
            recreate_ = true;
        }
        return {};
    }

    Result<Buffer> createBuffer(BufferUsage usage, std::size_t capacity) override
    {
        if (!capacity)
            return std::unexpected("The Vulkan buffer cannot be empty.");
        auto buffer = allocateBuffer(capacity, bufferFlags(usage));
        if (!buffer)
            return std::unexpected(buffer.error());
        buffers_.emplace(++id_, BufferState{*buffer, usage, capacity});
        return Buffer{id_};
    }

    Result<void> upload(Buffer id, std::size_t offset, std::span<const std::byte> bytes) override
    {
        const auto found = buffers_.find(id.id);
        if (found == buffers_.end() || offset > found->second.capacity || bytes.size() > found->second.capacity - offset)
            return std::unexpected("Vulkan buffer upload is out of range.");
        if (bytes.empty())
            return {};
        auto& state = found->second;
        if (frame_ && state.recorded) {
            auto replacement = allocateBuffer(state.capacity, bufferFlags(state.usage));
            if (!replacement)
                return std::unexpected(replacement.error());
            std::memcpy(replacement->mapped, state.buffer.mapped, state.capacity);
            retiredBuffers_.push_back(state.buffer);
            state.buffer = *replacement;
            state.recorded = false;
        }
        std::memcpy(static_cast<std::byte*>(state.buffer.mapped) + offset, bytes.data(), bytes.size());
        return {};
    }

    Result<Texture> createTexture(TextureDesc desc, std::span<const std::byte> pixels, std::size_t pitch) override
    {
        const auto [width, height] = desc.size;
        if (!width || !height || pitch < std::size_t(width) * 4 || pitch % 4 ||
            pitch / 4 > std::numeric_limits<std::uint32_t>::max() || pixels.size() / pitch < height)
            return std::unexpected("Invalid RGBA texture dimensions or row pitch.");
        const auto format = desc.format == TextureFormat::Rgba8Srgb ? VK_FORMAT_R8G8B8A8_SRGB : viewportFormat;
        auto image = allocateImage(desc.size, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!image)
            return std::unexpected(image.error());
        auto upload = allocateBuffer(pitch * height, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        if (!upload) {
            freeImage(*image);
            return std::unexpected(upload.error());
        }
        std::memcpy(upload->mapped, pixels.data(), pitch * height);
        const auto transferred = immediate([&](VkCommandBuffer command) {
            barrier(command, image->handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.bufferRowLength = std::uint32_t(pitch / 4);
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width, height, 1};
            vk_.vkCmdCopyBufferToImage(command, upload->handle, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barrier(command, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        });
        freeBuffer(*upload);
        if (!transferred) {
            freeImage(*image);
            return std::unexpected(transferred.error());
        }
        textures_.emplace(++id_, *image);
        return Texture{id_};
    }

    Result<Sampler> createSampler(SamplerDesc desc) override
    {
        auto info = structure<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        info.magFilter = info.minFilter = filter(desc.filter);
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkSampler sampler{};
        if (const auto result = vk_.vkCreateSampler(device_, &info, nullptr, &sampler); result != VK_SUCCESS)
            return vkError("Could not create Vulkan sampler", result);
        samplers_.emplace(++id_, sampler);
        return Sampler{id_};
    }

    Result<Pipeline> createPipeline(const PipelineDesc& desc) override
    {
        if (desc.vertex.stage != ShaderStage::Vertex || desc.fragment.stage != ShaderStage::Fragment ||
            desc.colorFormat != backbufferFormat() || !desc.vertexStride)
            return std::unexpected("Invalid Vulkan graphics pipeline.");
        PipelineState state;
        const auto made = makePipeline(desc, state);
        if (!made) {
            freePipeline(state);
            return std::unexpected(made.error());
        }
        pipelines_.emplace(++id_, std::move(state));
        return Pipeline{id_};
    }

    void destroy(Buffer id) override
    {
        if (auto item = buffers_.extract(id.id)) {
            if (frame_)
                retiredBuffers_.push_back(item.mapped().buffer);
            else
                freeBuffer(item.mapped().buffer);
        }
    }

    void destroy(Texture id) override
    {
        if (auto item = textures_.extract(id.id)) {
            if (frame_)
                retiredImages_.push_back(item.mapped());
            else
                freeImage(item.mapped());
        }
    }

    void destroy(Sampler id) override
    {
        if (auto item = samplers_.extract(id.id)) {
            if (frame_)
                retiredSamplers_.push_back(item.mapped());
            else
                vk_.vkDestroySampler(device_, item.mapped(), nullptr);
        }
    }

    void destroy(Pipeline id) override
    {
        if (active_ == id.id)
            active_ = 0;
        if (auto item = pipelines_.extract(id.id)) {
            if (frame_)
                retiredPipelines_.push_back(std::move(item.mapped()));
            else
                freePipeline(item.mapped());
        }
    }

    Result<bool> beginFrame(std::array<float, 4> clear, Extent target) override
    {
        if (frame_)
            return std::unexpected("A Vulkan frame is already open.");
        const auto drawable = window_.drawableSize();
        if (!drawable.width || !drawable.height || (SDL_GetWindowFlags(window_.nativeWindow()) & SDL_WINDOW_MINIMIZED))
            return false;
        if (recreate_ || drawable.width != requested_.width || drawable.height != requested_.height) {
            const auto resized = makeChain(drawable);
            if (!resized || !*resized)
                return resized;
        }
        if (!target.width || !target.height)
            target = chainExtent_;
        if (auto result = makeViewport(target); !result)
            return std::unexpected(result.error());
        if (const auto result = vk_.vkResetCommandPool(device_, commands_, 0); result != VK_SUCCESS)
            return vkError("Could not reset Vulkan commands", result);
        if (const auto result = vk_.vkResetDescriptorPool(device_, descriptors_, 0); result != VK_SUCCESS)
            return vkError("Could not reset Vulkan descriptors", result);
        if (const auto result = beginCommands(command_); result != VK_SUCCESS)
            return vkError("Could not begin Vulkan frame", result);
        VkClearValue value{};
        std::ranges::copy(clear, value.color.float32);
        auto pass = structure<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        pass.renderPass = renderPass_;
        pass.framebuffer = framebuffer_;
        pass.renderArea.extent = {target.width, target.height};
        pass.clearValueCount = 1;
        pass.pClearValues = &value;
        vk_.vkCmdBeginRenderPass(command_, &pass, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0, float(target.height), float(target.width), -float(target.height), 0, 1};
        vk_.vkCmdSetViewport(command_, 0, 1, &viewport);
        frame_ = true;
        setScissor({0, 0, target.width, target.height});
        active_ = 0;
        boundImages_.clear();
        boundUniforms_.clear();
        frameError_.clear();
        return true;
    }

    void setScissor(Rect rect) override
    {
        if (!frame_)
            return;
        const auto x = std::min(rect.x, viewportExtent_.width);
        const auto y = std::min(rect.y, viewportExtent_.height);
        const VkRect2D area{{int(x), int(y)},
            {std::min(rect.width, viewportExtent_.width - x), std::min(rect.height, viewportExtent_.height - y)}};
        vk_.vkCmdSetScissor(command_, 0, 1, &area);
    }

    void bindPipeline(Pipeline id) override
    {
        const auto found = pipelines_.find(id.id);
        active_ = 0;
        if (frame_ && found != pipelines_.end()) {
            active_ = id.id;
            vk_.vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, found->second.handle);
        }
    }

    void bindUniform(BindingSlot slot, Buffer buffer, std::size_t offset, std::size_t bytes) override
    {
        boundUniforms_[{slot.set, slot.binding}] = {buffer, offset, bytes};
    }

    void bindTexture(BindingSlot slot, Texture texture, Sampler sampler) override
    {
        boundImages_[{slot.set, slot.binding}] = {texture, sampler};
    }

    void drawIndexed(const IndexedDraw& draw) override
    {
        if (!frame_ || !frameError_.empty())
            return;
        const auto pipeline = pipelines_.find(active_);
        const auto vertex = buffers_.find(draw.vertices.id);
        const auto index = buffers_.find(draw.indices.id);
        const auto indexSize = draw.indexFormat == IndexFormat::Uint16 ? 2u : 4u;
        if (pipeline == pipelines_.end() || vertex == buffers_.end() || index == buffers_.end() ||
            vertex->second.usage != BufferUsage::Vertex || index->second.usage != BufferUsage::Index ||
            draw.firstIndex > index->second.capacity / indexSize ||
            draw.indexCount > index->second.capacity / indexSize - draw.firstIndex) {
            frameError_ = "Invalid Vulkan indexed draw resources.";
            return;
        }
        if (const auto result = bindDescriptors(pipeline->second); !result) {
            frameError_ = result.error();
            return;
        }
        const VkDeviceSize offset = 0;
        vk_.vkCmdBindVertexBuffers(command_, 0, 1, &vertex->second.buffer.handle, &offset);
        vk_.vkCmdBindIndexBuffer(command_, index->second.buffer.handle, 0,
            draw.indexFormat == IndexFormat::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
        vk_.vkCmdDrawIndexed(command_, draw.indexCount, 1, draw.firstIndex, 0, 0);
        vertex->second.recorded = index->second.recorded = true;
    }

    Result<void> present() override
    {
        return presentViewport({0, 0, int(chainExtent_.width), int(chainExtent_.height)}, SamplerDesc::Filter::Nearest, {});
    }

    Result<void> presentViewport(ViewportRect dest, SamplerDesc::Filter sampling, std::array<float, 4> letterbox) override
    {
        if (!frame_)
            return std::unexpected("No Vulkan frame is open.");
        if (!frameError_.empty()) {
            discardFrame();
            return std::unexpected(frameError_);
        }
        vk_.vkCmdEndRenderPass(command_);
        std::uint32_t index = 0;
        const auto acquired = vk_.vkAcquireNextImageKHR(device_, chain_, UINT64_MAX, acquired_, VK_NULL_HANDLE, &index);
        if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_ = true;
            discardFrame();
            return {};
        }
        if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
            discardFrame();
            return vkError("Could not acquire the Vulkan swapchain image", acquired);
        }
        const auto image = swapImages_[index];
        // The layout transition must wait at the same stage as image acquire.
        barrier(command_, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue bars{};
        std::ranges::copy(letterbox, bars.float32);
        constexpr VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_.vkCmdClearColorImage(command_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &bars, 1, &all);
        barrier(command_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (auto region = presentationRegion(dest))
            vk_.vkCmdBlitImage(command_, viewport_.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &*region, filter(sampling));
        barrier(command_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        if (const auto result = vk_.vkEndCommandBuffer(command_); result != VK_SUCCESS) {
            discardFrame();
            return vkError("Could not finish Vulkan frame commands", result);
        }
        auto submit = structure<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired_;
        submit.pWaitDstStageMask = &wait;
        submit.commandBufferCount = submit.signalSemaphoreCount = 1;
        submit.pCommandBuffers = &command_;
        submit.pSignalSemaphores = &finished_[index];
        if (const auto result = vk_.vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE); result != VK_SUCCESS) {
            discardFrame();
            return vkError("Could not submit the Vulkan frame", result);
        }
        auto presenting = structure<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        presenting.waitSemaphoreCount = presenting.swapchainCount = 1;
        presenting.pWaitSemaphores = &finished_[index];
        presenting.pSwapchains = &chain_;
        presenting.pImageIndices = &index;
        const auto result = vk_.vkQueuePresentKHR(queue_, &presenting);
        const auto idle = vk_.vkQueueWaitIdle(queue_);
        finishFrame();
        if (idle != VK_SUCCESS)
            return vkError("Could not wait for the Vulkan frame", idle);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR || acquired == VK_SUBOPTIMAL_KHR)
            recreate_ = true;
        if (result != VK_SUCCESS && result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_SUBOPTIMAL_KHR)
            return vkError("Could not present the Vulkan frame", result);
        return {};
    }

    void discardFrame() override
    {
        if (frame_) {
            vk_.vkResetCommandPool(device_, commands_, 0);
            finishFrame();
        }
    }

private:
    static VkBufferUsageFlags bufferFlags(BufferUsage usage)
    {
        switch (usage) {
        case BufferUsage::Vertex: return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        case BufferUsage::Index: return VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        case BufferUsage::Uniform: return VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        }
        return 0;
    }

    static VkFilter filter(SamplerDesc::Filter type)
    {
        return type == SamplerDesc::Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    }

    Result<void> createDevice()
    {
        const auto candidates = enumerate<VkPhysicalDevice>([&](auto* count, VkPhysicalDevice* values) {
            return vk_.vkEnumeratePhysicalDevices(instance_, count, values);
        });
        if (!candidates)
            return std::unexpected(candidates.error());
        int score = 0;
        bool portability = false;
        for (const auto candidate : *candidates) {
            const auto extensions = enumerate<VkExtensionProperties>([&](auto* count, VkExtensionProperties* values) {
                return vk_.vkEnumerateDeviceExtensionProperties(candidate, nullptr, count, values);
            });
            if (!extensions || !hasExtension(*extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
                continue;
            VkPhysicalDeviceProperties properties{};
            vk_.vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.apiVersion < VK_API_VERSION_1_1)
                continue;
            const int rank = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 :
                properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
            if (rank <= score)
                continue;
            VkFormatProperties format{};
            vk_.vkGetPhysicalDeviceFormatProperties(candidate, viewportFormat, &format);
            constexpr auto viewportFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((format.optimalTilingFeatures & viewportFeatures) != viewportFeatures)
                continue;
            std::uint32_t count = 0;
            vk_.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, nullptr);
            std::vector<VkQueueFamilyProperties> queues(count);
            vk_.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, queues.data());
            for (std::uint32_t family = 0; family < count; ++family) {
                VkBool32 presenting = VK_FALSE;
                if ((queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                    vk_.vkGetPhysicalDeviceSurfaceSupportKHR(candidate, family, surface_, &presenting) == VK_SUCCESS && presenting) {
                    VkSurfaceCapabilitiesKHR caps{};
                    if (vk_.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(candidate, surface_, &caps) != VK_SUCCESS ||
                        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
                        continue;
                    physical_ = candidate;
                    family_ = family;
                    score = rank;
                    portability = hasExtension(*extensions, "VK_KHR_portability_subset");
                    limits_ = properties.limits;
                    break;
                }
            }
        }
        if (!physical_)
            return std::unexpected("No Vulkan 1.1 device supports graphics and presentation for this window.");
        const char* names[]{VK_KHR_SWAPCHAIN_EXTENSION_NAME, "VK_KHR_portability_subset"};
        const float priority = 1.f;
        auto queue = structure<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        queue.queueFamilyIndex = family_;
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        auto info = structure<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        info.enabledExtensionCount = portability ? 2 : 1;
        info.ppEnabledExtensionNames = names;
        if (const auto result = vk_.vkCreateDevice(physical_, &info, nullptr, &device_); result != VK_SUCCESS)
            return vkError("Could not create the Vulkan device", result);
        vk_.init(vk::Device(device_));
        vk_.vkGetDeviceQueue(device_, family_, 0, &queue_);
        vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
        return {};
    }

    Result<void> createFrameResources()
    {
        auto pool = structure<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pool.queueFamilyIndex = family_;
        if (const auto result = vk_.vkCreateCommandPool(device_, &pool, nullptr, &commands_); result != VK_SUCCESS)
            return vkError("Could not create Vulkan command pool", result);
        auto command = allocateCommand();
        if (!command)
            return std::unexpected(command.error());
        command_ = *command;
        const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxDescriptors},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, maxDescriptors}};
        auto descriptors = structure<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        descriptors.maxSets = maxDescriptors;
        descriptors.poolSizeCount = 2;
        descriptors.pPoolSizes = sizes;
        if (const auto result = vk_.vkCreateDescriptorPool(device_, &descriptors, nullptr, &descriptors_); result != VK_SUCCESS)
            return vkError("Could not create Vulkan descriptor pool", result);
        const VkAttachmentDescription attachment{0, viewportFormat, VK_SAMPLE_COUNT_1_BIT,
            VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        const VkAttachmentReference output{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription pass{};
        pass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        pass.colorAttachmentCount = 1;
        pass.pColorAttachments = &output;
        const VkSubpassDependency dependencies[]{
            {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0}};
        auto render = structure<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        render.attachmentCount = render.subpassCount = 1;
        render.pAttachments = &attachment;
        render.pSubpasses = &pass;
        render.dependencyCount = 2;
        render.pDependencies = dependencies;
        if (const auto result = vk_.vkCreateRenderPass(device_, &render, nullptr, &renderPass_); result != VK_SUCCESS)
            return vkError("Could not create Vulkan render pass", result);
        const auto semaphore = structure<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        if (const auto result = vk_.vkCreateSemaphore(device_, &semaphore, nullptr, &acquired_); result != VK_SUCCESS)
            return vkError("Could not create Vulkan acquire semaphore", result);
        return {};
    }

    Result<bool> makeChain(Extent drawable)
    {
        VkSurfaceCapabilitiesKHR caps{};
        if (const auto result = vk_.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps); result != VK_SUCCESS)
            return vkError("Could not query Vulkan swapchain capabilities", result);
        auto extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent.width = std::clamp(drawable.width, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(drawable.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (!extent.width || !extent.height)
            return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            return std::unexpected("The Vulkan surface cannot receive the game viewport.");
        const auto formats = enumerate<VkSurfaceFormatKHR>([&](auto* count, VkSurfaceFormatKHR* values) {
            return vk_.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, count, values);
        });
        if (!formats)
            return std::unexpected(formats.error());
        std::optional<VkSurfaceFormatKHR> chosen;
        for (const auto preferred : {VK_FORMAT_B8G8R8A8_UNORM, viewportFormat}) {
            const auto found = std::ranges::find_if(*formats, [preferred](const auto& entry) {
                return (entry.format == preferred || entry.format == VK_FORMAT_UNDEFINED) &&
                    entry.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            if (found != formats->end()) {
                VkFormatProperties info{};
                vk_.vkGetPhysicalDeviceFormatProperties(physical_, preferred, &info);
                if (info.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) {
                    chosen = VkSurfaceFormatKHR{preferred, found->colorSpace};
                    break;
                }
            }
        }
        if (!chosen)
            return std::unexpected("The Vulkan window has no compatible RGBA8 presentation format.");
        const auto modes = enumerate<VkPresentModeKHR>([&](auto* count, VkPresentModeKHR* values) {
            return vk_.vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, count, values);
        });
        if (!modes)
            return std::unexpected(modes.error());
        auto mode = VK_PRESENT_MODE_FIFO_KHR;
        if (!vsync_) {
            for (const auto candidate : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR}) {
                if (std::ranges::find(*modes, candidate) != modes->end()) {
                    mode = candidate;
                    break;
                }
            }
        }
        auto alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(caps.supportedCompositeAlpha & alpha))
            alpha = VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
        auto info = structure<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
        info.surface = surface_;
        info.minImageCount = caps.minImageCount + 1;
        if (caps.maxImageCount)
            info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
        info.imageFormat = chosen->format;
        info.imageColorSpace = chosen->colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = alpha;
        info.presentMode = mode;
        info.clipped = VK_TRUE;
        if (const auto result = vk_.vkDeviceWaitIdle(device_); result != VK_SUCCESS)
            return vkError("Could not wait before resizing the Vulkan swapchain", result);
        releaseChain();
        if (const auto result = vk_.vkCreateSwapchainKHR(device_, &info, nullptr, &chain_); result != VK_SUCCESS) {
            if (result == VK_ERROR_OUT_OF_DATE_KHR) {
                recreate_ = true;
                return false;
            }
            return vkError("Could not create the Vulkan swapchain", result);
        }
        auto images = enumerate<VkImage>([&](auto* count, VkImage* values) {
            return vk_.vkGetSwapchainImagesKHR(device_, chain_, count, values);
        });
        if (!images)
            return std::unexpected(images.error());
        swapImages_ = std::move(*images);
        finished_.resize(swapImages_.size());
        const auto semaphore = structure<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        for (auto& done : finished_)
            if (const auto result = vk_.vkCreateSemaphore(device_, &semaphore, nullptr, &done); result != VK_SUCCESS)
                return vkError("Could not create Vulkan presentation semaphore", result);
        chainExtent_ = {extent.width, extent.height};
        requested_ = drawable;
        recreate_ = false;
        return true;
    }

    void releaseChain()
    {
        for (const auto semaphore : finished_)
            vk_.vkDestroySemaphore(device_, semaphore, nullptr);
        finished_.clear();
        swapImages_.clear();
        vk_.vkDestroySwapchainKHR(device_, chain_, nullptr);
        chain_ = VK_NULL_HANDLE;
    }

    Result<void> makeViewport(Extent target)
    {
        if (target.width == viewportExtent_.width && target.height == viewportExtent_.height)
            return {};
        auto next = allocateImage(target, viewportFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        if (!next)
            return std::unexpected(next.error());
        auto info = structure<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        info.renderPass = renderPass_;
        info.attachmentCount = info.layers = 1;
        info.pAttachments = &next->view;
        info.width = target.width;
        info.height = target.height;
        VkFramebuffer framebuffer{};
        if (const auto result = vk_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer); result != VK_SUCCESS) {
            freeImage(*next);
            return vkError("Could not create Vulkan viewport framebuffer", result);
        }
        releaseViewport();
        viewport_ = *next;
        framebuffer_ = framebuffer;
        viewportExtent_ = target;
        return {};
    }

    void releaseViewport()
    {
        vk_.vkDestroyFramebuffer(device_, framebuffer_, nullptr);
        freeImage(viewport_);
    }

    std::optional<VkImageBlit> presentationRegion(ViewportRect dest) const
    {
        const int x0 = std::max(dest.x, 0), y0 = std::max(dest.y, 0);
        const int x1 = std::min(dest.x + dest.width, int(chainExtent_.width));
        const int y1 = std::min(dest.y + dest.height, int(chainExtent_.height));
        if (x0 >= x1 || y0 >= y1)
            return std::nullopt;
        const auto source = [](int edge, int offset, int length, std::uint32_t viewport) {
            return int(std::lround(double(edge - offset) * viewport / length));
        };
        const VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        VkImageBlit region{color,
            {{source(x0, dest.x, dest.width, viewportExtent_.width), source(y0, dest.y, dest.height, viewportExtent_.height), 0},
             {source(x1, dest.x, dest.width, viewportExtent_.width), source(y1, dest.y, dest.height, viewportExtent_.height), 1}},
            color, {{x0, y0, 0}, {x1, y1, 1}}};
        for (int axis = 0; axis < 2; ++axis) {
            auto& first = axis == 0 ? region.srcOffsets[0].x : region.srcOffsets[0].y;
            auto& last = axis == 0 ? region.srcOffsets[1].x : region.srcOffsets[1].y;
            if (first == last) {
                const int limit = int(axis == 0 ? viewportExtent_.width : viewportExtent_.height);
                first = std::min(first, limit - 1);
                last = first + 1;
            }
        }
        return region;
    }

    std::optional<std::uint32_t> memoryType(std::uint32_t candidates, VkMemoryPropertyFlags flags)
    {
        for (std::uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
            if ((candidates & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & flags) == flags)
                return i;
        return std::nullopt;
    }

    Result<VkDeviceMemory> allocateMemory(const VkMemoryRequirements& req, VkMemoryPropertyFlags flags)
    {
        const auto type = memoryType(req.memoryTypeBits, flags);
        if (!type)
            return std::unexpected("Vulkan has no compatible memory type.");
        auto info = structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        info.allocationSize = req.size;
        info.memoryTypeIndex = *type;
        VkDeviceMemory memory{};
        if (const auto result = vk_.vkAllocateMemory(device_, &info, nullptr, &memory); result != VK_SUCCESS)
            return vkError("Could not allocate Vulkan memory", result);
        return memory;
    }

    Result<RawBuffer> allocateBuffer(std::size_t size, VkBufferUsageFlags flags)
    {
        auto info = structure<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        info.size = size;
        info.usage = flags;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        RawBuffer buffer;
        if (const auto result = vk_.vkCreateBuffer(device_, &info, nullptr, &buffer.handle); result != VK_SUCCESS)
            return vkError("Could not create Vulkan buffer", result);
        VkMemoryRequirements req{};
        vk_.vkGetBufferMemoryRequirements(device_, buffer.handle, &req);
        auto memory = allocateMemory(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!memory) {
            freeBuffer(buffer);
            return std::unexpected(memory.error());
        }
        buffer.memory = *memory;
        auto result = vk_.vkBindBufferMemory(device_, buffer.handle, buffer.memory, 0);
        if (result == VK_SUCCESS)
            result = vk_.vkMapMemory(device_, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped);
        if (result != VK_SUCCESS) {
            freeBuffer(buffer);
            return vkError("Could not bind and map Vulkan buffer memory", result);
        }
        return buffer;
    }

    void freeBuffer(RawBuffer buffer)
    {
        if (buffer.mapped)
            vk_.vkUnmapMemory(device_, buffer.memory);
        vk_.vkDestroyBuffer(device_, buffer.handle, nullptr);
        vk_.vkFreeMemory(device_, buffer.memory, nullptr);
    }

    Result<RawImage> allocateImage(Extent size, VkFormat format, VkImageUsageFlags flags)
    {
        if (!size.width || !size.height || size.width > limits_.maxImageDimension2D || size.height > limits_.maxImageDimension2D)
            return std::unexpected("Texture size exceeds the Vulkan device's limits.");
        auto info = structure<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = {size.width, size.height, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = flags;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        RawImage image;
        if (const auto result = vk_.vkCreateImage(device_, &info, nullptr, &image.handle); result != VK_SUCCESS)
            return vkError("Could not create Vulkan image", result);
        VkMemoryRequirements req{};
        vk_.vkGetImageMemoryRequirements(device_, image.handle, &req);
        auto memory = allocateMemory(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!memory) {
            freeImage(image);
            return std::unexpected(memory.error());
        }
        image.memory = *memory;
        auto result = vk_.vkBindImageMemory(device_, image.handle, image.memory, 0);
        if (result == VK_SUCCESS) {
            auto view = structure<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            view.image = image.handle;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            result = vk_.vkCreateImageView(device_, &view, nullptr, &image.view);
        }
        if (result != VK_SUCCESS) {
            freeImage(image);
            return vkError("Could not bind Vulkan image memory or create the view", result);
        }
        return image;
    }

    void freeImage(RawImage image)
    {
        vk_.vkDestroyImageView(device_, image.view, nullptr);
        vk_.vkDestroyImage(device_, image.handle, nullptr);
        vk_.vkFreeMemory(device_, image.memory, nullptr);
    }

    Result<VkCommandBuffer> allocateCommand()
    {
        auto info = structure<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        info.commandPool = commands_;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        VkCommandBuffer command{};
        if (const auto result = vk_.vkAllocateCommandBuffers(device_, &info, &command); result != VK_SUCCESS)
            return vkError("Could not allocate Vulkan command buffer", result);
        return command;
    }

    VkResult beginCommands(VkCommandBuffer command)
    {
        auto info = structure<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        return vk_.vkBeginCommandBuffer(command, &info);
    }

    template<class F>
    Result<void> immediate(F record)
    {
        auto command = allocateCommand();
        if (!command)
            return std::unexpected(command.error());
        auto status = beginCommands(*command);
        if (status == VK_SUCCESS) {
            record(*command);
            status = vk_.vkEndCommandBuffer(*command);
        }
        if (status == VK_SUCCESS) {
            auto submit = structure<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &*command;
            status = vk_.vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
            if (status == VK_SUCCESS)
                status = vk_.vkQueueWaitIdle(queue_);
        }
        vk_.vkFreeCommandBuffers(device_, commands_, 1, &*command);
        if (status != VK_SUCCESS)
            return vkError("Could not upload Vulkan texture", status);
        return {};
    }

    void barrier(VkCommandBuffer command, VkImage image, VkImageLayout before, VkImageLayout after, VkAccessFlags from,
        VkAccessFlags to, VkPipelineStageFlags start, VkPipelineStageFlags end)
    {
        auto transition = structure<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        transition.srcAccessMask = from;
        transition.dstAccessMask = to;
        transition.oldLayout = before;
        transition.newLayout = after;
        transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        transition.image = image;
        transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_.vkCmdPipelineBarrier(command, start, end, 0, 0, nullptr, 0, nullptr, 1, &transition);
    }

    Result<VkShaderModule> shader(const ShaderArtifact& artifact)
    {
        if (artifact.format != ShaderFormat::SpirV || artifact.entry.empty() || artifact.bytes.empty() || artifact.bytes.size() % 4)
            return std::unexpected("Vulkan requires a SPIR-V shader artifact and an entry point.");
        std::vector<std::uint32_t> code(artifact.bytes.size() / 4);
        std::memcpy(code.data(), artifact.bytes.data(), artifact.bytes.size());
        if (code.front() != 0x07230203)
            return std::unexpected("Invalid SPIR-V shader header.");
        auto info = structure<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        info.codeSize = artifact.bytes.size();
        info.pCode = code.data();
        VkShaderModule module{};
        if (const auto result = vk_.vkCreateShaderModule(device_, &info, nullptr, &module); result != VK_SUCCESS)
            return vkError("Could not create Vulkan shader module", result);
        return module;
    }

    static VkDescriptorType descriptor(BindingKind kind)
    {
        return kind == BindingKind::UniformBuffer ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER :
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    }

    Result<void> makePipeline(const PipelineDesc& desc, PipelineState& state)
    {
        std::vector<std::vector<VkDescriptorSetLayoutBinding>> sets;
        for (auto binding : desc.bindings) {
            auto [set, slot] = binding.slot;
            if (set >= limits_.maxBoundDescriptorSets)
                return std::unexpected("Vulkan descriptor set index exceeds the device limits.");
            if (sets.size() <= set)
                sets.resize(set + 1);
            if (std::ranges::find(sets[set], slot, &VkDescriptorSetLayoutBinding::binding) != sets[set].end())
                return std::unexpected("Duplicate Vulkan descriptor binding.");
            const VkShaderStageFlags stages = binding.stages == Visibility::Both ?
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT :
                binding.stages == Visibility::Vertex ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            sets[set].push_back({slot, descriptor(binding.kind), 1, stages, nullptr});
            binding.shaderName = {};
            state.bindings.push_back(binding);
        }
        for (const auto& bindings : sets) {
            auto info = structure<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            info.bindingCount = std::uint32_t(bindings.size());
            info.pBindings = bindings.data();
            VkDescriptorSetLayout layout{};
            if (const auto result = vk_.vkCreateDescriptorSetLayout(device_, &info, nullptr, &layout); result != VK_SUCCESS)
                return vkError("Could not create Vulkan descriptor layout", result);
            state.sets.push_back(layout);
        }
        auto layout = structure<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        layout.setLayoutCount = std::uint32_t(state.sets.size());
        layout.pSetLayouts = state.sets.data();
        if (const auto result = vk_.vkCreatePipelineLayout(device_, &layout, nullptr, &state.layout); result != VK_SUCCESS)
            return vkError("Could not create Vulkan pipeline layout", result);
        std::vector<VkVertexInputAttributeDescription> attributes;
        for (const auto& item : desc.attributes) {
            const auto format = item.format == VertexFormat::Float2 ? VK_FORMAT_R32G32_SFLOAT :
                item.format == VertexFormat::Float3 ? VK_FORMAT_R32G32B32_SFLOAT :
                item.format == VertexFormat::Float4 ? VK_FORMAT_R32G32B32A32_SFLOAT : viewportFormat;
            const auto size = item.format == VertexFormat::Float2 ? 8u : item.format == VertexFormat::Float3 ? 12u :
                item.format == VertexFormat::Float4 ? 16u : 4u;
            if (item.offset > desc.vertexStride || size > desc.vertexStride - item.offset ||
                item.location >= limits_.maxVertexInputAttributes ||
                std::ranges::find(attributes, item.location, &VkVertexInputAttributeDescription::location) != attributes.end())
                return std::unexpected("Invalid Vulkan vertex attribute.");
            attributes.push_back({item.location, 0, format, item.offset});
        }
        auto vertex = shader(desc.vertex);
        if (!vertex)
            return std::unexpected(vertex.error());
        auto fragment = shader(desc.fragment);
        if (!fragment) {
            vk_.vkDestroyShaderModule(device_, *vertex, nullptr);
            return std::unexpected(fragment.error());
        }
        const std::string vertexName(desc.vertex.entry), fragmentName(desc.fragment.entry);
        VkPipelineShaderStageCreateInfo stages[]{structure<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO),
            structure<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO)};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = *vertex;
        stages[0].pName = vertexName.c_str();
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = *fragment;
        stages[1].pName = fragmentName.c_str();
        const VkVertexInputBindingDescription vertices{0, desc.vertexStride, VK_VERTEX_INPUT_RATE_VERTEX};
        auto input = structure<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        input.vertexBindingDescriptionCount = 1;
        input.pVertexBindingDescriptions = &vertices;
        input.vertexAttributeDescriptionCount = std::uint32_t(attributes.size());
        input.pVertexAttributeDescriptions = attributes.data();
        auto assembly = structure<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        auto viewport = structure<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        viewport.viewportCount = viewport.scissorCount = 1;
        auto raster = structure<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.lineWidth = 1.f;
        auto samples = structure<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState output{};
        output.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (desc.blend == Blend::PremultipliedAlpha) {
            output.blendEnable = VK_TRUE;
            output.srcColorBlendFactor = output.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            output.dstColorBlendFactor = output.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        }
        auto blend = structure<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blend.attachmentCount = 1;
        blend.pAttachments = &output;
        constexpr VkDynamicState values[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        auto dynamic = structure<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = values;
        auto pipeline = structure<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        pipeline.stageCount = 2;
        pipeline.pStages = stages;
        pipeline.pVertexInputState = &input;
        pipeline.pInputAssemblyState = &assembly;
        pipeline.pViewportState = &viewport;
        pipeline.pRasterizationState = &raster;
        pipeline.pMultisampleState = &samples;
        pipeline.pColorBlendState = &blend;
        pipeline.pDynamicState = &dynamic;
        pipeline.layout = state.layout;
        pipeline.renderPass = renderPass_;
        const auto status = vk_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &state.handle);
        vk_.vkDestroyShaderModule(device_, *fragment, nullptr);
        vk_.vkDestroyShaderModule(device_, *vertex, nullptr);
        if (status != VK_SUCCESS)
            return vkError("Could not create Vulkan graphics pipeline", status);
        return {};
    }

    void freePipeline(const PipelineState& state)
    {
        vk_.vkDestroyPipeline(device_, state.handle, nullptr);
        vk_.vkDestroyPipelineLayout(device_, state.layout, nullptr);
        for (const auto set : state.sets)
            vk_.vkDestroyDescriptorSetLayout(device_, set, nullptr);
    }

    Result<void> bindDescriptors(const PipelineState& pipeline)
    {
        if (pipeline.sets.empty())
            return {};
        auto allocate = structure<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        allocate.descriptorPool = descriptors_;
        allocate.descriptorSetCount = std::uint32_t(pipeline.sets.size());
        allocate.pSetLayouts = pipeline.sets.data();
        std::vector<VkDescriptorSet> sets(pipeline.sets.size());
        if (const auto result = vk_.vkAllocateDescriptorSets(device_, &allocate, sets.data()); result != VK_SUCCESS)
            return vkError("Could not allocate Vulkan draw descriptors", result);
        for (const auto& entry : pipeline.bindings) {
            const Slot slot{entry.slot.set, entry.slot.binding};
            auto update = structure<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            update.dstSet = sets[slot.first];
            update.dstBinding = slot.second;
            update.descriptorType = descriptor(entry.kind);
            update.descriptorCount = 1;
            VkDescriptorBufferInfo buffer{};
            VkDescriptorImageInfo image{};
            if (entry.kind == BindingKind::UniformBuffer) {
                const auto binding = boundUniforms_.find(slot);
                if (binding == boundUniforms_.end())
                    return std::unexpected("Missing Vulkan uniform binding.");
                const auto& uniform = binding->second;
                const auto found = buffers_.find(uniform.buffer.id);
                if (found == buffers_.end() || found->second.usage != BufferUsage::Uniform || !uniform.bytes ||
                    uniform.offset > found->second.capacity || uniform.bytes > found->second.capacity - uniform.offset ||
                    uniform.bytes > limits_.maxUniformBufferRange || uniform.offset % limits_.minUniformBufferOffsetAlignment)
                    return std::unexpected("Invalid Vulkan uniform buffer range or alignment.");
                buffer = {found->second.buffer.handle, uniform.offset, uniform.bytes};
                update.pBufferInfo = &buffer;
                found->second.recorded = true;
            } else {
                const auto found = boundImages_.find(slot);
                if (found == boundImages_.end())
                    return std::unexpected("Missing Vulkan sampled texture binding.");
                const auto texture = textures_.find(found->second.texture.id);
                const auto sampler = samplers_.find(found->second.sampler.id);
                if (texture == textures_.end() || sampler == samplers_.end())
                    return std::unexpected("Invalid Vulkan texture or sampler binding.");
                image = {sampler->second, texture->second.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                update.pImageInfo = &image;
            }
            vk_.vkUpdateDescriptorSets(device_, 1, &update, 0, nullptr);
        }
        vk_.vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.layout, 0,
            std::uint32_t(sets.size()), sets.data(), 0, nullptr);
        return {};
    }

    void releaseRetired()
    {
        for (auto buffer : retiredBuffers_)
            freeBuffer(buffer);
        for (auto image : retiredImages_)
            freeImage(image);
        for (auto sampler : retiredSamplers_)
            vk_.vkDestroySampler(device_, sampler, nullptr);
        for (const auto& pipeline : retiredPipelines_)
            freePipeline(pipeline);
        retiredBuffers_.clear();
        retiredImages_.clear();
        retiredSamplers_.clear();
        retiredPipelines_.clear();
    }

    void finishFrame()
    {
        frame_ = false;
        active_ = 0;
        for (auto& [id, state] : buffers_)
            state.recorded = false;
        releaseRetired();
    }

    SdlWindow& window_;
    bool vsync_, recreate_ = true, frame_ = false;
    vk::detail::DispatchLoaderDynamic vk_;
    VkInstance instance_{};
    VkSurfaceKHR surface_{};
    VkPhysicalDevice physical_{};
    VkDevice device_{};
    VkQueue queue_{};
    std::uint32_t family_ = 0;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkPhysicalDeviceLimits limits_{};
    VkCommandPool commands_{};
    VkCommandBuffer command_{};
    VkDescriptorPool descriptors_{};
    VkRenderPass renderPass_{};
    VkSemaphore acquired_{};
    VkSwapchainKHR chain_{};
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> finished_;
    Extent requested_, chainExtent_, viewportExtent_;
    RawImage viewport_;
    VkFramebuffer framebuffer_{};
    std::uint64_t id_ = 0, active_ = 0;
    std::unordered_map<std::uint64_t, BufferState> buffers_;
    std::unordered_map<std::uint64_t, RawImage> textures_;
    std::unordered_map<std::uint64_t, VkSampler> samplers_;
    std::unordered_map<std::uint64_t, PipelineState> pipelines_;
    std::vector<RawBuffer> retiredBuffers_;
    std::vector<RawImage> retiredImages_;
    std::vector<VkSampler> retiredSamplers_;
    std::vector<PipelineState> retiredPipelines_;
    std::map<Slot, ImageBinding> boundImages_;
    std::map<Slot, UniformBinding> boundUniforms_;
    std::string frameError_;
};

} // namespace

Result<std::unique_ptr<Device>> VulkanFactory::createDevice(Window& window)
{
    auto* sdl = dynamic_cast<SdlWindow*>(&window);
    if (!sdl)
        return std::unexpected("Vulkan requires an SDL3 game window.");
    auto device = std::make_unique<VulkanDevice>(*sdl);
    if (const auto initialized = device->initialize(); !initialized)
        return std::unexpected(initialized.error());
    return device;
}

} // namespace flow::render
