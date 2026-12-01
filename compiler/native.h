#pragma once

#include "compiler/analysis.h"
#include "compiler/target.h"
#include "runtime/runtime.h"
#include "runtime/standard.h"
#include "runtime/console.h"
#include "runtime/events.h"

#include <functional>

namespace flow {

struct RuntimeSymbols {
    void (*initialize)();
    int (*status)();
    void (*printString)(const char*, std::uint64_t);
    void (*printInteger)(std::int64_t);
    void (*printBoolean)(int);
    void (*printUnsigned)(std::uint64_t);
    void (*printReal)(double, int);
    void (*printChar)(std::uint32_t);
    int (*equalString)(const char*, std::uint64_t, const char*, std::uint64_t);
    void* (*allocate)(std::uint64_t);
    void (*addRoot)(void*, std::uint64_t);
    void (*removeRoot)(void*, std::uint64_t);
    void (*divisionError)(int);
    decltype(&flow_collection_new) collection_new;
    decltype(&flow_collection_count) collection_count;
    decltype(&flow_collection_append) collection_append;
    decltype(&flow_collection_at) collection_at;
    decltype(&flow_collection_lookup) collection_lookup;
    decltype(&flow_collection_contains) collection_contains;
    decltype(&flow_collection_remove_at) collection_remove_at;
    decltype(&flow_collection_remove_key) collection_remove_key;
    decltype(&flow_collection_clear) collection_clear;
    decltype(&flow_collection_snapshot) collection_snapshot;
    decltype(&flow_collection_key_at) collection_key_at;
    decltype(&flow_collection_key_length) collection_key_length;
    decltype(&flow_standard_call) standard_call;
    decltype(&flow_range_step_error) range_step_error;
    decltype(&flow_console_part) console_part;
    decltype(&flow_outcome_error) outcome_error;
    decltype(&flow_event_dispatch) event_dispatch;
    decltype(&flow_scene_stack_limit) scene_stack_limit;
    decltype(&flow_scene_clock) scene_clock;
    void (*test_assertion)(std::uint64_t, int) = nullptr;
    decltype(&flow_game_call) game_call = nullptr;
    decltype(&flow_game_configure) game_configure = nullptr;
};

struct DebugHooks {
    void (*enter)(std::uint64_t) = nullptr;
    void (*point)(std::uint64_t, const FlowValue*, std::int32_t pendingScene) = nullptr;
    void (*leave)() = nullptr;
    void (*scenePhase)(std::int32_t) = nullptr;
    void (*ready)() = nullptr;
};

struct JitObjectCache {
    std::function<std::string(std::string_view target)> load;
    std::function<void(std::string_view target, std::string_view object)> store;
};

std::expected<int, std::string> execute(const Program& program, const RuntimeSymbols& runtime,
                                       const DebugHooks& debug = {}, const JitObjectCache* cache = nullptr);
std::expected<std::string, std::string> emitNativeObject(const Program& program, std::string_view triple = {},
                                                          std::string_view packName = {}, std::string_view packKey = {},
                                                          const GameWindowSettings* window = nullptr);

} // namespace flow
