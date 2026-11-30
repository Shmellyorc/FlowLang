#pragma once

#include <optional>
#include <span>
#include <string_view>

namespace flow {

enum class Platform { Linux, Windows, macOS };
enum class Architecture { X64, Arm64 };

struct PublishTarget {
    Platform platform;
    Architecture architecture;
    std::string_view id;
    std::string_view label;
    std::string_view triple;
};

std::span<const PublishTarget> publishTargets();
const PublishTarget* findPublishTarget(std::string_view name);
const PublishTarget* hostPublishTarget();

} // namespace flow
