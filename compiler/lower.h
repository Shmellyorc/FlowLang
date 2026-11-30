#pragma once

#include "compiler/analysis.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Module.h>

namespace flow {

std::expected<std::unique_ptr<llvm::Module>, std::string>
lower(const Program& program, llvm::LLVMContext& context, const llvm::Triple& triple,
      const llvm::DataLayout& layout, llvm::StringRef entryName);

} // namespace flow
