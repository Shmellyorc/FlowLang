#pragma once

#include "renderer.h"

namespace flow::render {

class OpenGLFactory final : public BackendFactory {
public:
    Backend backend() const override { return Backend::OpenGL; }
    Result<std::unique_ptr<Device>> createDevice(Window&) override;
};

} // namespace flow::render
