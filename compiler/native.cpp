#include "compiler/native.h"
#include "compiler/lower.h"

#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

namespace flow {
namespace {

bool initializeNativeTarget()
{
    static const bool initialized = !llvm::InitializeNativeTarget() && !llvm::InitializeNativeTargetAsmPrinter();
    return initialized;
}

} // namespace

std::expected<int, std::string> execute(const Program& program, const RuntimeSymbols& runtime, const DebugHooks& debug)
{
    if (!program.debugPoints.empty() && (!debug.enter || !debug.point || !debug.leave))
        return std::unexpected("An instrumented program requires a debugger session.");
    using namespace llvm::orc;
    if (!initializeNativeTarget())
        return std::unexpected("LLVM could not initialize the native target.");
    auto jit = LLJITBuilder().create();
    if (!jit)
        return std::unexpected(llvm::toString(jit.takeError()));
    auto context = std::make_unique<llvm::LLVMContext>();
    auto module = lower(program, *context, (*jit)->getTargetTriple(), (*jit)->getDataLayout(), "flow_entry");
    if (!module)
        return std::unexpected(module.error());

    SymbolMap symbols;
    const auto bind = [&](llvm::StringRef name, auto function) {
        symbols[(*jit)->mangleAndIntern(name)] =
            ExecutorSymbolDef::fromPtr(function, llvm::JITSymbolFlags::Exported);
    };
    if (program.profile || !program.debugPoints.empty()) {
        bind("flow_debug_enter", debug.enter);
        bind("flow_debug_point", debug.point);
        bind("flow_debug_leave", debug.leave);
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
    bind("flow_standard_call", runtime.standard_call);
    bind("flow_console_part", runtime.console_part);
    bind("flow_outcome_error", runtime.outcome_error);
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
    if (auto error = (*jit)->getMainJITDylib().define(absoluteSymbols(std::move(symbols))))
        return std::unexpected(llvm::toString(std::move(error)));
    if (auto error = (*jit)->addIRModule(ThreadSafeModule(std::move(*module), std::move(context))))
        return std::unexpected(llvm::toString(std::move(error)));
    auto entry = (*jit)->lookup("flow_entry");
    if (!entry)
        return std::unexpected(llvm::toString(entry.takeError()));
    return entry->toPtr<int()>()();
}

std::expected<std::string, std::string> emitNativeObject(const Program& program, std::string_view requested)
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
    auto module = lower(program, context, triple, machine->createDataLayout(), "main");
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
