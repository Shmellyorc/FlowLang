#pragma once

#include "renderer.h"

namespace flow::render {

class Direct3D12Factory final : public BackendFactory {
public:
    Backend backend() const override { return Backend::Direct3D12; }
    Result<std::unique_ptr<Device>> createDevice(Window&) override;
};

} // namespace flow::render
