#include "compiler/target.h"

#include <algorithm>

namespace flow {
namespace {

constexpr PublishTarget targets[]{
    {Platform::Windows, Architecture::X64, "windows-x64", "Windows x86-64", "x86_64-pc-windows-msvc"},
    {Platform::Windows, Architecture::Arm64, "windows-arm64", "Windows ARM64", "aarch64-pc-windows-msvc"},
    {Platform::Linux, Architecture::X64, "linux-x64", "Linux x86-64", "x86_64-unknown-linux-gnu"},
    {Platform::Linux, Architecture::Arm64, "linux-arm64", "Linux ARM64", "aarch64-unknown-linux-gnu"},
    {Platform::macOS, Architecture::X64, "macos-x64", "macOS Intel", "x86_64-apple-macosx14.4"},
    {Platform::macOS, Architecture::Arm64, "macos-arm64", "macOS Apple Silicon", "arm64-apple-macosx14.4"},
};

} // namespace

std::span<const PublishTarget> publishTargets()
{
    return targets;
}

const PublishTarget* findPublishTarget(std::string_view name)
{
    const auto found = std::ranges::find(targets, name, &PublishTarget::id);
    return found == std::end(targets) ? nullptr : found;
}

const PublishTarget* hostPublishTarget()
{
    return findPublishTarget(FLOWLANG_HOST_TARGET);
}

} // namespace flow
