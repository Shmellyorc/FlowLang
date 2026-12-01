#include "compiler/native.h"
#include "compiler/lower.h"
#include "compiler/target.h"

#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ObjectTransformLayer.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

#include <algorithm>

namespace flow {
namespace {

bool initializeNativeTarget()
{
    static const bool initialized = !llvm::InitializeNativeTarget() && !llvm::InitializeNativeTargetAsmPrinter();
    return initialized;
}

std::expected<int, std::string> executeOnce(const Program& program, const RuntimeSymbols& runtime,
    const DebugHooks& debug, const JitObjectCache* cache, bool readCache, bool& usedCachedObject)
{
    if (!program.debugPoints.empty() && (!debug.enter || !debug.point || !debug.leave || (!program.sceneFunctions.empty() && !debug.scenePhase)))
        return std::unexpected("An instrumented program requires a debugger session.");
    if (!program.assertions.empty() && !runtime.test_assertion)
        return std::unexpected("Test assertions require a test runner.");
    using namespace llvm::orc;
    if (!initializeNativeTarget())
        return std::unexpected("LLVM could not initialize the native target.");
    const bool fastDebugBuild = !program.debugPoints.empty() && program.testName.empty();
    std::string targetKey;
    LLJITBuilder jitBuilder;
    if (fastDebugBuild || cache) {
        auto target = JITTargetMachineBuilder::detectHost();
        if (!target)
            return std::unexpected(llvm::toString(target.takeError()));
        if (fastDebugBuild)
            target->setCodeGenOptLevel(llvm::CodeGenOptLevel::None);
        if (cache)
            targetKey = target->getTargetTriple().str() + "\n" + target->getCPU() + "\n" +
                target->getFeatures().getString();
        jitBuilder.setJITTargetMachineBuilder(std::move(*target));
    }
    const auto cached = cache && readCache ? cache->load(targetKey) : std::string{};
    usedCachedObject = !cached.empty();
    std::string compiled;
    auto jit = jitBuilder.create();
    if (!jit)
        return std::unexpected(llvm::toString(jit.takeError()));
    std::unique_ptr<llvm::LLVMContext> context;
    std::unique_ptr<llvm::Module> module;
    if (!usedCachedObject) {
        context = std::make_unique<llvm::LLVMContext>();
        auto lowered = lower(program, *context, (*jit)->getTargetTriple(), (*jit)->getDataLayout(), "flow_entry");
        if (!lowered)
            return std::unexpected(lowered.error());
        module = std::move(*lowered);
    }

    SymbolMap symbols;
    const auto bind = [&](llvm::StringRef name, auto function) {
        symbols[(*jit)->mangleAndIntern(name)] =
            ExecutorSymbolDef::fromPtr(function, llvm::JITSymbolFlags::Exported);
    };
    if (program.profile || program.inspectScenes || !program.debugPoints.empty()) {
        bind("flow_debug_enter", debug.enter);
        bind("flow_debug_point", debug.point);
        bind("flow_debug_leave", debug.leave);
        if (debug.scenePhase)
            bind("flow_debug_scene_phase", debug.scenePhase);
    }
    if (program.usesGameRuntime) {
        if (!runtime.game_call)
            return std::unexpected("This runner has no SDL3 game runtime.");
        bind("flow_game_call", runtime.game_call);
        if (program.gameWindow) {
            if (!runtime.game_configure)
                return std::unexpected("This runner cannot configure a game window.");
            bind("flow_game_configure", runtime.game_configure);
        }
    }
    bind("flow_initialize", runtime.initialize);
    bind("flow_runtime_status", runtime.status);
    bind("flow_print_string", runtime.printString);
    bind("flow_print_i64", runtime.printInteger);
    bind("flow_print_bool", runtime.printBoolean);
    bind("flow_print_u64", runtime.printUnsigned);
    bind("flow_print_real", runtime.printReal);
    bind("flow_print_char", runtime.printChar);
    bind("flow_equal_string", runtime.equalString);
    bind("flow_allocate", runtime.allocate);
    bind("flow_add_root", runtime.addRoot);
    bind("flow_remove_root", runtime.removeRoot);
    bind("flow_division_error", runtime.divisionError);
    bind("flow_range_step_error", runtime.range_step_error);
    if (program.usesSceneStack)
        bind("flow_scene_stack_limit", runtime.scene_stack_limit);
    if (!program.sceneFunctions.empty())
        bind("flow_scene_clock", runtime.scene_clock);
    bind("flow_standard_call", runtime.standard_call);
    bind("flow_console_part", runtime.console_part);
    if (!program.assertions.empty())
        bind("flow_test_assertion", runtime.test_assertion);
    bind("flow_outcome_error", runtime.outcome_error);
    if (!program.eventTypes.empty())
        bind("flow_event_dispatch", runtime.event_dispatch);
    bind("flow_collection_new", runtime.collection_new);
    bind("flow_collection_count", runtime.collection_count);
    bind("flow_collection_append", runtime.collection_append);
    bind("flow_collection_at", runtime.collection_at);
    bind("flow_collection_lookup", runtime.collection_lookup);
    bind("flow_collection_contains", runtime.collection_contains);
    bind("flow_collection_remove_at", runtime.collection_remove_at);
    bind("flow_collection_remove_key", runtime.collection_remove_key);
    bind("flow_collection_clear", runtime.collection_clear);
    bind("flow_collection_snapshot", runtime.collection_snapshot);
    bind("flow_collection_key_at", runtime.collection_key_at);
    bind("flow_collection_key_length", runtime.collection_key_length);
    if (!program.nativeModules.empty()) {
        std::vector<llvm::sys::DynamicLibrary> modules(program.nativeModules.size());
        const auto* target = hostPublishTarget();
        for (const auto& function : program.functions) {
            if (function.nativeSymbol.empty())
                continue;
            if (!program.testName.empty()) {
                // The optimized test entry has no references to the application's unused native routines.
                const auto* symbol = module->getFunction(function.nativeSymbol);
                if (!symbol || symbol->use_empty())
                    continue;
            }
            auto& library = modules[function.nativeModule];
            const auto& dependency = program.nativeModules[function.nativeModule];
            const auto name = dependency.name + " " + dependency.binding.libraryVersion;
            if (!library.isValid()) {
                const auto artifact = std::ranges::find(dependency.binding.artifacts, target->id, &NativeArtifact::target);
                if (artifact == dependency.binding.artifacts.end() || artifact->library.empty())
                    return std::unexpected(name + " has no runtime library for " + std::string(target->label) + ".");
                std::string diagnostic;
                library = llvm::sys::DynamicLibrary::getPermanentLibrary(artifact->library.c_str(), &diagnostic);
                if (!library.isValid())
                    return std::unexpected("Could not load " + name + " at " + artifact->library + ". " + diagnostic);
            }
            auto* address = library.getAddressOfSymbol(function.nativeSymbol.c_str());
            if (!address)
                return std::unexpected(program.nativeModules[function.nativeModule].name + " does not export " +
                    function.nativeSymbol + " for " + function.name + ".");
            bind(function.nativeSymbol, address);
        }
    }
    if (auto error = (*jit)->getMainJITDylib().define(absoluteSymbols(std::move(symbols))))
        return std::unexpected(llvm::toString(std::move(error)));
    if (usedCachedObject) {
        if (auto error = (*jit)->addObjectFile(llvm::MemoryBuffer::getMemBufferCopy(cached, "flow_entry")))
            return std::unexpected(llvm::toString(std::move(error)));
    } else {
        if (cache) {
            (*jit)->getObjTransformLayer().setTransform([&compiled](std::unique_ptr<llvm::MemoryBuffer> object)
                -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
                compiled = object->getBuffer().str();
                return object;
            });
        }
        if (auto error = (*jit)->addIRModule(ThreadSafeModule(std::move(module), std::move(context))))
            return std::unexpected(llvm::toString(std::move(error)));
    }
    auto entry = (*jit)->lookup("flow_entry");
    if (!entry)
        return std::unexpected(llvm::toString(entry.takeError()));
    if (cache && !compiled.empty())
        cache->store(targetKey, compiled);
    if (debug.ready)
        debug.ready();
    return entry->toPtr<int()>()();
}

} // namespace

std::expected<int, std::string> execute(const Program& program, const RuntimeSymbols& runtime,
    const DebugHooks& debug, const JitObjectCache* cache)
{
    bool usedCachedObject = false;
    const auto* appCache = program.testName.empty() && !program.profile ? cache : nullptr;
    auto result = executeOnce(program, runtime, debug, appCache, true, usedCachedObject);
    if (!result && usedCachedObject)
        return executeOnce(program, runtime, debug, appCache, false, usedCachedObject);
    return result;
}

std::expected<std::string, std::string> emitNativeObject(const Program& program, std::string_view requested,
                                                         std::string_view packName, std::string_view packKey, const GameWindowSettings* window)
{
    if (!program.debugPoints.empty())
        return std::unexpected("Build a release program to publish a native executable.");
    static const bool targetsReady = [] {
        LLVMInitializeX86TargetInfo();
        LLVMInitializeX86Target();
        LLVMInitializeX86TargetMC();
        LLVMInitializeX86AsmPrinter();
        LLVMInitializeAArch64TargetInfo();
        LLVMInitializeAArch64Target();
        LLVMInitializeAArch64TargetMC();
        LLVMInitializeAArch64AsmPrinter();
        return true;
    }();
    (void)targetsReady;
    const llvm::Triple triple(requested.empty() ? llvm::sys::getProcessTriple() :
        llvm::Triple::normalize(llvm::StringRef(requested.data(), requested.size())));
    std::string diagnostic;
    const auto* target = llvm::TargetRegistry::lookupTarget(triple, diagnostic);
    if (!target)
        return std::unexpected(std::move(diagnostic));
    const std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(
        triple, "generic", "", llvm::TargetOptions{}, llvm::Reloc::PIC_));
    if (!machine)
        return std::unexpected("LLVM could not create a machine for the current target.");

    llvm::LLVMContext context;
    auto module = lower(program, context, triple, machine->createDataLayout(), "main", packName, packKey, window);
    if (!module)
        return std::unexpected(module.error());
    llvm::SmallVector<char, 0> bytes;
    llvm::raw_svector_ostream stream(bytes);
    llvm::legacy::PassManager emission;
    if (machine->addPassesToEmitFile(emission, stream, nullptr, llvm::CodeGenFileType::ObjectFile))
        return std::unexpected("LLVM cannot emit an object file for the current target.");
    emission.run(**module);
    return std::string(bytes.begin(), bytes.end());
}

} // namespace flow
