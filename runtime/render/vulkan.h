#pragma once

#include "renderer.h"

namespace flow::render {

class VulkanFactory final : public BackendFactory {
public:
    Backend backend() const override { return Backend::Vulkan; }
    Result<std::unique_ptr<Device>> createDevice(Window&) override;
};

} // namespace flow::render
