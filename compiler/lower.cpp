#include "compiler/lower.h"
#include "document/standard.h"
#include "runtime/console.h"
#include "runtime/events.h"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace flow {
namespace {

class Emitter {
public:
    Emitter(const Program& program, llvm::Module& module)
        : program_(program), module_(module), context_(module.getContext()), builder_(context_),
          string_(llvm::StructType::get(context_, {builder_.getPtrTy(), builder_.getInt64Ty()}))
    {
    }

    void build(llvm::StringRef entryName, std::string_view packName, std::string_view packKey, const GameWindowSettings* window);

private:
    llvm::Type* nativeType(ValueType type);
    void emitNativeRoutine(const Function& declaration, llvm::Function& function, bool packed);
    void debugEnter(std::size_t function);
    void debugPoint(std::size_t point);
    void debugLeave();
    llvm::BasicBlock* block(const char* name);
    llvm::Value* emit(const Expression& expression);
    llvm::Value* source(Variable variable);
    llvm::Value* address(const Address& value);
    llvm::Value* compare(Opcode op, ValueType type, llvm::Value* lhs, llvm::Value* rhs);
    llvm::Value* arithmetic(Opcode op, ValueType type, llvm::Value* lhs, llvm::Value* rhs);
    llvm::Value* logical(const Operation& operation);
    llvm::Value* convert(llvm::Value* value, ValueType from, ValueType to);
    llvm::Value* checkedConvert(llvm::Value* value, ValueType from, ValueType outcome);
    llvm::Value* enumName(ValueType type, llvm::Value* value);
    llvm::Value* literal(llvm::StringRef text);
    llvm::Value* standardCall(const Operation& operation, ValueType type, const std::vector<llvm::Value*>& args);
    llvm::Value* collectionCount(llvm::Value* input);
    llvm::Value* collectionAt(llvm::Value* input, llvm::Value* index);
    llvm::Value* collectionLookup(llvm::Value* input, llvm::Value* key, bool insert);
    llvm::Value* collectionCreate(const ResolvedCollection& type, const std::vector<llvm::Value*>& values);
    void changeCollection(const CollectionChange& change);
    void rangeLoop(const RangeLoop& range, const std::vector<Statement>& body);
    void collectionLoop(const CollectionLoop& loop, const std::vector<Statement>& body);
    void consolePart(FlowConsoleFormat format, llvm::Value* bits, llvm::Value* data, llvm::Value* length);
    void consoleText(llvm::Value* value, bool quoted = false);
    void printValue(ValueType type, llvm::Value* value, int depth);
    void prepareLocals(const std::vector<ValueType>& types);
    void statements(const std::vector<Statement>& body);
    void assertTest(const TestAssertion& assertion);
    void cleanups(std::size_t depth);
    void tickScene(const Statement& statement, const TickScene& tick);
    void scenePhase(ScenePhase phase);
    void startScenes(const CallScenes& call);
    llvm::Value* sceneClock();
    void advanceSceneTimers(const Function& scene, llvm::Value* elapsed);
    void setSceneTimer(const SetSceneTimer& timer);
    void deliverSceneResult(ValueType result);
    void stageSceneArguments(std::size_t scene, const std::vector<Expression>& arguments);
    void buildSceneDispatcher();
    void dispatchEvent(const EventDispatch& event);
    llvm::Function* eventCallback(std::size_t function);
    void loop(const Loop& loop, const std::vector<Statement>& body);
    void print(const Expression& expression);
    void roots(bool registerRoots);

    const Program& program_;
    llvm::Module& module_;
    llvm::LLVMContext& context_;
    llvm::IRBuilder<> builder_;
    llvm::StructType* string_;
    std::vector<llvm::StructType*> layouts_;
    std::vector<llvm::GlobalVariable*> globals_;
    std::vector<llvm::Function*> functions_;
    llvm::Function* runScenes_ = nullptr;
    llvm::GlobalVariable* pendingScene_ = nullptr;
    llvm::GlobalVariable* sceneDepth_ = nullptr;
    llvm::GlobalVariable* pendingSceneResult_ = nullptr;
    llvm::GlobalVariable* activeSceneResult_ = nullptr;
    llvm::AllocaInst* sceneReturnValue_ = nullptr;
    llvm::GlobalVariable* sceneArguments_ = nullptr;
    llvm::GlobalVariable* scenePreviewUsed_ = nullptr;
    std::vector<unsigned> sceneArgumentOffsets_;
    std::size_t currentFunction_ = 0;
    std::map<std::size_t, llvm::Function*> callbacks_;
    std::vector<llvm::AllocaInst*> locals_;
    const std::vector<ValueType>* localTypes_ = nullptr;
    struct LoopExit {
        llvm::BasicBlock* advance;
        llvm::BasicBlock* next;
        std::size_t cleanupDepth;
    };
    std::vector<LoopExit> loops_;
    std::vector<std::vector<const std::vector<Statement>*>> cleanups_;
};

llvm::Type* Emitter::nativeType(ValueType type)
{
    if (type.isRecord())
        return program_.records[type.index].byValue ? static_cast<llvm::Type*>(layouts_[type.index]) : builder_.getPtrTy();
    if (type.isCollection())
        return builder_.getPtrTy();
    if (type.isEnum())
        return builder_.getInt64Ty();
    switch (type.scalar) {
    case Type::String: return string_;
    case Type::Json: return builder_.getPtrTy();
    case Type::Boolean: return builder_.getInt1Ty();
    case Type::F32: return builder_.getFloatTy();
    case Type::F64: return builder_.getDoubleTy();
    case Type::Void: return builder_.getVoidTy();
    case Type::Character: return builder_.getInt32Ty();
    default: return builder_.getIntNTy(integerBits(type));
    }
}

llvm::BasicBlock* Emitter::block(const char* name)
{
    return llvm::BasicBlock::Create(context_, name, builder_.GetInsertBlock()->getParent());
}

void Emitter::debugEnter(std::size_t function)
{
    if (program_.profile || !program_.debugPoints.empty() ||
        (program_.inspectScenes && function < program_.functions.size() && !program_.functions[function].scene.empty()))
        builder_.CreateCall(module_.getOrInsertFunction("flow_debug_enter", builder_.getVoidTy(),
            builder_.getInt64Ty()), {builder_.getInt64(function)});
}

void Emitter::debugLeave()
{
    if (program_.profile || !program_.debugPoints.empty() ||
        (program_.inspectScenes && currentFunction_ < program_.functions.size() && !program_.functions[currentFunction_].scene.empty()))
        builder_.CreateCall(module_.getOrInsertFunction("flow_debug_leave", builder_.getVoidTy()));
}

void Emitter::debugPoint(std::size_t point)
{
    const auto& bindings = program_.debugPoints[point].bindings;
    auto* integer = builder_.getInt64Ty();
    auto* pointer = builder_.getPtrTy();
    auto* slot = llvm::StructType::get(context_, {integer, pointer, integer});
    auto* slots = llvm::ArrayType::get(slot, bindings.size());
    auto& entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
    llvm::IRBuilder<> allocation(&entry, entry.begin());
    llvm::Value* snapshot = llvm::ConstantPointerNull::get(pointer);
    if (!bindings.empty()) {
        snapshot = allocation.CreateAlloca(slots);
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const auto& binding = bindings[i];
            const auto type = binding.address.type;
            auto* destination = builder_.CreateInBoundsGEP(slots, snapshot, {builder_.getInt32(0), builder_.getInt32(i)});
            llvm::BasicBlock* gathered = nullptr;
            if (!binding.guards.empty()) {
                auto* missing = block("debug.missing");
                gathered = block("debug.gathered");
                for (const auto& [guard, expected] : binding.guards) {
                    auto* bound = block("debug.bound");
                    auto* actual = builder_.CreateLoad(builder_.getInt1Ty(), address(guard));
                    builder_.CreateCondBr(expected ? actual : builder_.CreateNot(actual), bound, missing);
                    builder_.SetInsertPoint(bound);
                }
                const auto insertion = builder_.saveIP();
                builder_.SetInsertPoint(missing);
                builder_.CreateStore(builder_.getInt64(0), builder_.CreateStructGEP(slot, destination, 0));
                builder_.CreateStore(llvm::ConstantPointerNull::get(pointer), builder_.CreateStructGEP(slot, destination, 1));
                builder_.CreateStore(builder_.getInt64(-1), builder_.CreateStructGEP(slot, destination, 2));
                builder_.CreateBr(gathered);
                builder_.restoreIP(insertion);
            }
            llvm::Value* bits = builder_.getInt64(0);
            llvm::Value* data = llvm::ConstantPointerNull::get(pointer);
            llvm::Value* length = builder_.getInt64(0);
            if (!type.isRecord()) {
                auto* value = builder_.CreateLoad(nativeType(type), address(binding.address));
                if (type == Type::String) {
                    data = builder_.CreateExtractValue(value, 0);
                    length = builder_.CreateExtractValue(value, 1);
                } else if (type.isCollection()) {
                    bits = collectionCount(value);
                } else if (type == Type::Json) {
                    data = value;
                } else if (isFloat(type)) {
                    bits = builder_.CreateBitCast(builder_.CreateFPCast(value, builder_.getDoubleTy()), integer);
                } else if (isNumeric(type) && !isUnsigned(type)) {
                    bits = builder_.CreateSExtOrTrunc(value, integer);
                } else {
                    bits = builder_.CreateZExtOrTrunc(value, integer);
                }
            }
            builder_.CreateStore(bits, builder_.CreateStructGEP(slot, destination, 0));
            builder_.CreateStore(data, builder_.CreateStructGEP(slot, destination, 1));
            builder_.CreateStore(length, builder_.CreateStructGEP(slot, destination, 2));
            if (gathered) {
                builder_.CreateBr(gathered);
                builder_.SetInsertPoint(gathered);
            }
        }
    }
    auto* pending = pendingScene_ ? builder_.CreateLoad(builder_.getInt32Ty(), pendingScene_) :
        static_cast<llvm::Value*>(builder_.getInt32(noSceneRequest));
    builder_.CreateCall(module_.getOrInsertFunction("flow_debug_point", builder_.getVoidTy(), integer, pointer,
        builder_.getInt32Ty()), {builder_.getInt64(point), snapshot, pending});
}

llvm::Value* Emitter::source(Variable variable)
{
    if (variable.global)
        return globals_[variable.index];
    return locals_[variable.index];
}

llvm::Value* Emitter::address(const Address& value)
{
    const auto variable = value.variable;
    auto* pointer = source(variable);
    auto type = variable.global ? program_.globals[variable.index].type : (*localTypes_)[variable.index];
    for (const auto member : value.fields) {
        const auto& parent = program_.records[type.index];
        if (!parent.byValue)
            pointer = builder_.CreateLoad(builder_.getPtrTy(), pointer);
        pointer = builder_.CreateStructGEP(layouts_[type.index], pointer, unsigned(member));
        type = parent.fields[member];
    }
    return pointer;
}

llvm::Value* Emitter::compare(Opcode op, ValueType type, llvm::Value* lhs, llvm::Value* rhs)
{
    using Cmp = llvm::CmpInst;
    if (type == Type::String) {
        auto* equal = builder_.CreateCall(module_.getOrInsertFunction("flow_equal_string", builder_.getInt32Ty(),
            builder_.getPtrTy(), builder_.getInt64Ty(), builder_.getPtrTy(), builder_.getInt64Ty()),
            {builder_.CreateExtractValue(lhs, 0), builder_.CreateExtractValue(lhs, 1),
             builder_.CreateExtractValue(rhs, 0), builder_.CreateExtractValue(rhs, 1)});
        return builder_.CreateICmp(op == Opcode::Equal ? Cmp::ICMP_NE : Cmp::ICMP_EQ, equal, builder_.getInt32(0));
    }
    const auto index = static_cast<unsigned>(op) - static_cast<unsigned>(Opcode::Equal);
    if (isFloat(type)) {
        constexpr Cmp::Predicate predicates[]{Cmp::FCMP_OEQ, Cmp::FCMP_UNE, Cmp::FCMP_OLT,
            Cmp::FCMP_OLE, Cmp::FCMP_OGT, Cmp::FCMP_OGE};
        return builder_.CreateFCmp(predicates[index], lhs, rhs);
    }
    constexpr Cmp::Predicate signedPredicates[]{Cmp::ICMP_EQ, Cmp::ICMP_NE, Cmp::ICMP_SLT,
        Cmp::ICMP_SLE, Cmp::ICMP_SGT, Cmp::ICMP_SGE};
    constexpr Cmp::Predicate unsignedPredicates[]{Cmp::ICMP_EQ, Cmp::ICMP_NE, Cmp::ICMP_ULT,
        Cmp::ICMP_ULE, Cmp::ICMP_UGT, Cmp::ICMP_UGE};
    return builder_.CreateICmp(isUnsigned(type) || type == Type::Character
        ? unsignedPredicates[index] : signedPredicates[index], lhs, rhs);
}

llvm::Value* Emitter::arithmetic(Opcode op, ValueType type, llvm::Value* lhs, llvm::Value* rhs)
{
    if (op == Opcode::Not)
        return builder_.CreateNot(lhs);
    if (isFloat(type)) {
        switch (op) {
        case Opcode::Add: return builder_.CreateFAdd(lhs, rhs);
        case Opcode::Subtract: return builder_.CreateFSub(lhs, rhs);
        case Opcode::Multiply: return builder_.CreateFMul(lhs, rhs);
        default: return builder_.CreateFDiv(lhs, rhs);
        }
    }
    switch (op) {
    case Opcode::Add: return builder_.CreateAdd(lhs, rhs);
    case Opcode::Subtract: return builder_.CreateSub(lhs, rhs);
    case Opcode::Multiply: return builder_.CreateMul(lhs, rhs);
    default: break;
    }

    auto* integer = llvm::cast<llvm::IntegerType>(lhs->getType());
    auto* zero = builder_.CreateICmpEQ(rhs, llvm::ConstantInt::get(integer, 0));
    llvm::Value* invalid = zero;
    if (!isUnsigned(type)) {
        auto* minimum = llvm::ConstantInt::get(context_, llvm::APInt::getSignedMinValue(integer->getBitWidth()));
        auto* overflow = builder_.CreateAnd(builder_.CreateICmpEQ(lhs, minimum),
            builder_.CreateICmpEQ(rhs, llvm::ConstantInt::getSigned(integer, -1)));
        invalid = builder_.CreateOr(zero, overflow);
    }
    auto* fail = block("division.error");
    auto* pass = block("division.ok");
    builder_.CreateCondBr(invalid, fail, pass);
    builder_.SetInsertPoint(fail);
    auto* result = builder_.CreateCall(module_.getOrInsertFunction("flow_division_error", builder_.getVoidTy(),
        builder_.getInt32Ty()), {builder_.CreateSelect(zero, builder_.getInt32(0), builder_.getInt32(1))});
    result->setDoesNotReturn();
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(pass);
    if (op == Opcode::Remainder)
        return isUnsigned(type) ? builder_.CreateURem(lhs, rhs) : builder_.CreateSRem(lhs, rhs);
    return isUnsigned(type) ? builder_.CreateUDiv(lhs, rhs) : builder_.CreateSDiv(lhs, rhs);
}

llvm::Value* Emitter::logical(const Operation& operation)
{
    auto* left = emit(operation.operands[0]);
    auto* first = builder_.GetInsertBlock();
    auto* right = block("logical.right");
    auto* join = block("logical.join");
    const bool conjunction = operation.opcode == Opcode::And;
    builder_.CreateCondBr(left, conjunction ? right : join, conjunction ? join : right);
    builder_.SetInsertPoint(right);
    auto* value = emit(operation.operands[1]);
    auto* second = builder_.GetInsertBlock();
    builder_.CreateBr(join);
    builder_.SetInsertPoint(join);
    auto* result = builder_.CreatePHI(builder_.getInt1Ty(), 2);
    result->addIncoming(left, first);
    result->addIncoming(value, second);
    return result;
}

llvm::Value* Emitter::convert(llvm::Value* value, ValueType from, ValueType to)
{
    if (from == to)
        return value;
    auto* target = nativeType(to);
    if (isFloat(from))
        return builder_.CreateFPCast(value, target);
    if (isFloat(to))
        return isUnsigned(from) ? builder_.CreateUIToFP(value, target) : builder_.CreateSIToFP(value, target);
    return builder_.CreateIntCast(value, target, !isUnsigned(from));
}

llvm::Value* Emitter::checkedConvert(llvm::Value* value, ValueType from, ValueType outcome)
{
    const auto to = program_.records[outcome.index].fields[1];
    auto* target = nativeType(to);
    llvm::Value* ok = builder_.getTrue();
    llvm::Value* result;
    if (isFloat(from) && !isFloat(to)) {
        const int magnitude = integerBits(to) - !isUnsigned(to);
        const double limit = std::ldexp(1.0, magnitude);
        const double minimum = isUnsigned(to) ? 0.0 : -limit;
        const auto bound = [&](double number) { return llvm::ConstantFP::get(value->getType(), number); };
        auto* inRange = builder_.CreateAnd(builder_.CreateFCmpOGE(value, bound(minimum)),
            builder_.CreateFCmpOLT(value, bound(limit)));
        // LLVM conversions require in-range operands even when the result is discarded.
        auto* safe = builder_.CreateSelect(inRange, value, bound(0));
        result = isUnsigned(to) ? builder_.CreateFPToUI(safe, target) : builder_.CreateFPToSI(safe, target);
        ok = builder_.CreateAnd(inRange, builder_.CreateFCmpOEQ(safe, convert(result, to, from)));
    } else if (isFloat(from)) {
        const double max = from == Type::F32 || to == Type::F32 ?
            std::numeric_limits<float>::max() : std::numeric_limits<double>::max();
        const auto bound = [&](double number) { return llvm::ConstantFP::get(value->getType(), number); };
        ok = builder_.CreateAnd(builder_.CreateFCmpOGE(value, bound(-max)), builder_.CreateFCmpOLE(value, bound(max)));
        result = convert(builder_.CreateSelect(ok, value, bound(0)), from, to);
    } else {
        if (!isFloat(to)) {
            const auto bits = integerBits(to);
            auto* wide = builder_.CreateIntCast(value, builder_.getInt128Ty(), !isUnsigned(from));
            const auto low = isUnsigned(to) ? llvm::APInt(128, 0) : llvm::APInt::getSignedMinValue(bits).sext(128);
            const auto high = isUnsigned(to) ? llvm::APInt::getMaxValue(bits).zext(128) :
                llvm::APInt::getSignedMaxValue(bits).sext(128);
            ok = builder_.CreateAnd(builder_.CreateICmpSGE(wide, llvm::ConstantInt::get(context_, low)),
                builder_.CreateICmpSLE(wide, llvm::ConstantInt::get(context_, high)));
        }
        result = convert(value, from, to);
    }
    auto* wrapped = builder_.CreateInsertValue(llvm::Constant::getNullValue(layouts_[outcome.index]), ok, 0);
    return builder_.CreateInsertValue(wrapped,
        builder_.CreateSelect(ok, result, llvm::Constant::getNullValue(target)), 1);
}

llvm::Value* Emitter::enumName(ValueType type, llvm::Value* value)
{
    const auto& declaration = program_.enums[type.index];
    llvm::Value* name = literal(declaration.name);
    for (std::size_t index = 0; index < declaration.members.size(); ++index) {
        name = builder_.CreateSelect(builder_.CreateICmpEQ(value, builder_.getInt64(declaration.values[index])),
            literal(declaration.name + "." + declaration.members[index]), name);
    }
    return name;
}

llvm::Value* Emitter::literal(llvm::StringRef text)
{
    auto* bytes = builder_.CreateGlobalString(text, "literal");
    return llvm::ConstantStruct::get(string_, {bytes, builder_.getInt64(text.size())});
}

llvm::Value* Emitter::standardCall(const Operation& operation, ValueType type, const std::vector<llvm::Value*>& args)
{
    auto* integer = builder_.getInt64Ty();
    auto* pointer = builder_.getPtrTy();
    auto* slot = llvm::StructType::get(context_, {integer, pointer, integer});
    const bool game = isGameBuiltin(operation.index);
    auto* slots = llvm::ArrayType::get(slot, game ? std::max<std::size_t>(args.size(), 1) : 3);
    auto& entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
    llvm::IRBuilder<> allocation(&entry, entry.begin());
    auto* input = allocation.CreateAlloca(slots);
    auto* output = allocation.CreateAlloca(slot);
    builder_.CreateStore(llvm::Constant::getNullValue(slots), input);
    for (std::size_t i = 0; i < args.size(); ++i) {
        auto* destination = builder_.CreateInBoundsGEP(slots, input, {builder_.getInt32(0), builder_.getInt32(i)});
        auto* value = args[i];
        if (value->getType() == string_) {
            builder_.CreateStore(builder_.CreateExtractValue(value, 0), builder_.CreateStructGEP(slot, destination, 1));
            builder_.CreateStore(builder_.CreateExtractValue(value, 1), builder_.CreateStructGEP(slot, destination, 2));
        } else if (value->getType()->isPointerTy()) {
            builder_.CreateStore(value, builder_.CreateStructGEP(slot, destination, 1));
        } else {
            auto* bits = value->getType()->isDoubleTy() ? builder_.CreateBitCast(value, integer) :
                builder_.CreateZExtOrTrunc(value, integer);
            builder_.CreateStore(bits, builder_.CreateStructGEP(slot, destination, 0));
        }
    }
    if (program_.profile)
        debugEnter(program_.functions.size() + 1 + operation.index);
    builder_.CreateCall(module_.getOrInsertFunction(game ? "flow_game_call" : "flow_standard_call", builder_.getVoidTy(),
        builder_.getInt32Ty(), pointer, pointer), {builder_.getInt32(operation.index), input, output});
    if (program_.profile)
        debugLeave();
    if (type == Type::Void)
        return nullptr;
    const auto stringOutput = [&]() {
        auto* data = builder_.CreateLoad(pointer, builder_.CreateStructGEP(slot, output, 1));
        auto* length = builder_.CreateLoad(integer, builder_.CreateStructGEP(slot, output, 2));
        return builder_.CreateInsertValue(builder_.CreateInsertValue(llvm::PoisonValue::get(string_), data, 0), length, 1);
    };
    if (type.isRecord() && program_.records[type.index].outcome) {
        auto* bits = builder_.CreateLoad(integer, builder_.CreateStructGEP(slot, output, 0));
        auto* ok = builder_.CreateICmpNE(bits, builder_.getInt64(0));
        const auto& fields = program_.records[type.index].fields;
        llvm::Value* value = fields[1] == Type::String ? stringOutput() :
            builder_.CreateLoad(pointer, builder_.CreateStructGEP(slot, output, 1));
        auto* error = stringOutput();
        auto* layout = layouts_[type.index];
        llvm::Value* result = builder_.CreateInsertValue(llvm::Constant::getNullValue(layout), ok, 0);
        result = builder_.CreateInsertValue(result,
            builder_.CreateSelect(ok, value, llvm::Constant::getNullValue(value->getType())), 1);
        return builder_.CreateInsertValue(result,
            builder_.CreateSelect(ok, llvm::Constant::getNullValue(string_), error), 2);
    }
    if (type == Type::String)
        return stringOutput();
    if (type == Type::Json || type.isCollection())
        return builder_.CreateLoad(pointer, builder_.CreateStructGEP(slot, output, 1));
    auto* bits = builder_.CreateLoad(integer, builder_.CreateStructGEP(slot, output, 0));
    if (type == Type::F64)
        return builder_.CreateBitCast(bits, nativeType(type));
    return builder_.CreateTruncOrBitCast(bits, nativeType(type));
}

llvm::Value* Emitter::collectionCount(llvm::Value* input)
{
    return builder_.CreateCall(module_.getOrInsertFunction("flow_collection_count",
        builder_.getInt64Ty(), builder_.getPtrTy()), {input});
}

llvm::Value* Emitter::collectionAt(llvm::Value* input, llvm::Value* index)
{
    return builder_.CreateCall(module_.getOrInsertFunction("flow_collection_at",
        builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty()), {input, index});
}

llvm::Value* Emitter::collectionLookup(llvm::Value* input, llvm::Value* key, bool insert)
{
    return builder_.CreateCall(module_.getOrInsertFunction("flow_collection_lookup",
        builder_.getPtrTy(), builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty(), builder_.getInt32Ty()),
        {input, builder_.CreateExtractValue(key, 0), builder_.CreateExtractValue(key, 1), builder_.getInt32(insert)});
}

llvm::Value* Emitter::collectionCreate(const ResolvedCollection& type, const std::vector<llvm::Value*>& values)
{
    const auto size = module_.getDataLayout().getTypeAllocSize(nativeType(type.item)).getFixedValue();
    const bool dictionary = type.kind == CollectionKind::Dictionary;
    auto* collection = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_new",
        builder_.getPtrTy(), builder_.getInt64Ty(), builder_.getInt32Ty()),
        {builder_.getInt64(std::max<std::uint64_t>(1, size)), builder_.getInt32(dictionary)});
    if (dictionary) {
        for (std::size_t index = 0; index < values.size(); index += 2)
            builder_.CreateStore(values[index + 1], collectionLookup(collection, values[index], true));
    } else {
        for (auto* value : values) {
            auto* slot = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_append",
                builder_.getPtrTy(), builder_.getPtrTy()), {collection});
            builder_.CreateStore(value, slot);
        }
    }
    return collection;
}

void Emitter::changeCollection(const CollectionChange& change)
{
    auto* input = emit(change.collection);
    const bool dictionary = program_.collections[change.collection.type.index].kind == CollectionKind::Dictionary;
    const auto pointer = builder_.getPtrTy();
    const auto nothing = builder_.getVoidTy();
    const auto integer = builder_.getInt64Ty();
    switch (change.operation) {
    case CollectionOperation::Append:
    case CollectionOperation::Push:
    case CollectionOperation::Enqueue: {
        auto* value = emit(*change.value);
        auto* slot = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_append", pointer, pointer), {input});
        builder_.CreateStore(value, slot);
        break;
    }
    case CollectionOperation::Set: {
        auto* index = emit(*change.index);
        auto* value = emit(*change.value);
        auto* slot = dictionary ? collectionLookup(input, index, true) : collectionAt(input, index);
        builder_.CreateStore(value, slot);
        break;
    }
    case CollectionOperation::Remove: {
        auto* index = emit(*change.index);
        if (dictionary) {
            builder_.CreateCall(module_.getOrInsertFunction("flow_collection_remove_key",
                nothing, pointer, pointer, integer),
                {input, builder_.CreateExtractValue(index, 0), builder_.CreateExtractValue(index, 1)});
        } else {
            builder_.CreateCall(module_.getOrInsertFunction("flow_collection_remove_at", nothing, pointer, integer), {input, index});
        }
        break;
    }
    case CollectionOperation::Pop:
    case CollectionOperation::Dequeue: {
        auto* index = change.operation == CollectionOperation::Pop ?
            builder_.CreateSub(collectionCount(input), builder_.getInt64(1)) : builder_.getInt64(0);
        builder_.CreateCall(module_.getOrInsertFunction("flow_collection_remove_at", nothing, pointer, integer), {input, index});
        break;
    }
    case CollectionOperation::Clear:
        builder_.CreateCall(module_.getOrInsertFunction("flow_collection_clear", nothing, pointer), {input});
        break;
    }
}

void Emitter::rangeLoop(const RangeLoop& range, const std::vector<Statement>& body)
{
    auto* first = emit(range.start);
    auto* last = emit(range.end);
    auto* step = emit(range.step);
    auto* slot = source(range.index);
    auto* integer = builder_.getInt64Ty();
    auto* zero = builder_.getInt64(0);
    auto* header = block("for.test");
    auto* enter = block("for.body");
    auto* advance = block("for.advance");
    auto* next = block("for.exit");
    auto* zeroStep = block("for.zero-step");
    builder_.CreateStore(first, slot);
    builder_.CreateCondBr(builder_.CreateICmpEQ(step, zero), zeroStep, header);
    builder_.SetInsertPoint(zeroStep);
    builder_.CreateCall(module_.getOrInsertFunction("flow_range_step_error", builder_.getVoidTy()));
    builder_.CreateUnreachable();

    builder_.SetInsertPoint(header);
    auto* index = builder_.CreateLoad(integer, slot);
    auto* ascend = builder_.CreateICmpSGT(step, zero);
    auto* within = builder_.CreateSelect(ascend, builder_.CreateICmpSLE(index, last), builder_.CreateICmpSGE(index, last));
    builder_.CreateCondBr(within, enter, next);

    builder_.SetInsertPoint(enter);
    loops_.push_back({advance, next, cleanups_.size()});
    statements(body);
    loops_.pop_back();
    if (!builder_.GetInsertBlock()->hasTerminator())
        builder_.CreateBr(advance);

    builder_.SetInsertPoint(advance);
    auto* updated = builder_.CreateBinaryIntrinsic(llvm::Intrinsic::sadd_with_overflow, index, step);
    builder_.CreateStore(builder_.CreateExtractValue(updated, 0), slot);
    if (range.recheck)
        debugPoint(*range.recheck);
    builder_.CreateCondBr(builder_.CreateExtractValue(updated, 1), next, header);
    builder_.SetInsertPoint(next);
}

void Emitter::collectionLoop(const CollectionLoop& loop, const std::vector<Statement>& body)
{
    auto* input = emit(loop.collection);
    auto* snapshot = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_snapshot",
        builder_.getPtrTy(), builder_.getPtrTy()), {input});
    auto* count = collectionCount(snapshot);
    auto* initial = builder_.GetInsertBlock();
    auto* header = block("each.test");
    auto* enter = block("each.body");
    auto* next = block("each.exit");
    auto* advance = block("each.advance");
    builder_.CreateBr(header);
    builder_.SetInsertPoint(header);
    auto* index = builder_.CreatePHI(builder_.getInt64Ty(), 2);
    index->addIncoming(builder_.getInt64(0), initial);
    builder_.CreateCondBr(builder_.CreateICmpSLT(index, count), enter, next);
    builder_.SetInsertPoint(enter);
    const auto& type = program_.collections[loop.collection.type.index];
    auto* item = builder_.CreateLoad(nativeType(type.item), collectionAt(snapshot, index));
    builder_.CreateStore(item, source(loop.item));
    if (loop.index) {
        llvm::Value* key = index;
        if (type.kind == CollectionKind::Dictionary) {
            auto* text = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_key_at",
                builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty()), {snapshot, index});
            auto* length = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_key_length",
                builder_.getInt64Ty(), builder_.getPtrTy(), builder_.getInt64Ty()), {snapshot, index});
            key = builder_.CreateInsertValue(llvm::PoisonValue::get(string_), text, 0);
            key = builder_.CreateInsertValue(key, length, 1);
        }
        builder_.CreateStore(key, source(*loop.index));
    }
    loops_.push_back({advance, next, cleanups_.size()});
    statements(body);
    loops_.pop_back();
    if (!builder_.GetInsertBlock()->hasTerminator())
        builder_.CreateBr(advance);
    builder_.SetInsertPoint(advance);
    if (loop.recheck)
        debugPoint(*loop.recheck);
    index->addIncoming(builder_.CreateAdd(index, builder_.getInt64(1)), builder_.GetInsertBlock());
    builder_.CreateBr(header);
    builder_.SetInsertPoint(next);
}

void Emitter::consolePart(FlowConsoleFormat format, llvm::Value* bits, llvm::Value* data, llvm::Value* length)
{
    auto* integer = builder_.getInt64Ty();
    auto* pointer = builder_.getPtrTy();
    builder_.CreateCall(module_.getOrInsertFunction("flow_console_part", builder_.getVoidTy(),
        builder_.getInt32Ty(), integer, pointer, integer),
        {builder_.getInt32(format), bits ? bits : builder_.getInt64(0),
         data ? data : llvm::ConstantPointerNull::get(pointer), length ? length : builder_.getInt64(0)});
}

void Emitter::consoleText(llvm::Value* value, bool quoted)
{
    consolePart(quoted ? FLOW_CONSOLE_QUOTED : FLOW_CONSOLE_TEXT, nullptr,
        builder_.CreateExtractValue(value, 0), builder_.CreateExtractValue(value, 1));
}

llvm::Value* Emitter::emit(const Expression& expression)
{
    if (expression.debugPoint)
        debugPoint(*expression.debugPoint);
    const auto type = expression.type;
    if (const auto* variable = std::get_if<Variable>(&expression.value))
        return builder_.CreateLoad(nativeType(type), source(*variable));
    if (const auto* text = std::get_if<std::string>(&expression.value))
        return literal(*text);
    if (const auto* integer = std::get_if<std::uint64_t>(&expression.value))
        return llvm::ConstantInt::get(nativeType(type), *integer);
    if (const auto* real = std::get_if<double>(&expression.value))
        return llvm::ConstantFP::get(nativeType(type), *real);
    if (const auto* boolean = std::get_if<bool>(&expression.value))
        return builder_.getInt1(*boolean);

    const auto& operation = std::get<Operation>(expression.value);
    const auto op = operation.opcode;
    if (op == Opcode::And || op == Opcode::Or)
        return logical(operation);
    std::vector<llvm::Value*> values;
    for (const auto& operand : operation.operands)
        values.push_back(emit(operand));
    if (!operation.argumentSlots.empty()) {
        auto supplied = std::move(values);
        values.resize(supplied.size());
        for (std::size_t i = 0; i < supplied.size(); ++i)
            values[operation.argumentSlots[i]] = supplied[i];
    }
    if (op == Opcode::Outcome) {
        llvm::Value* result = llvm::Constant::getNullValue(layouts_[type.index]);
        const auto field = unsigned(operation.index);
        if (field == 1)
            result = builder_.CreateInsertValue(result, builder_.getTrue(), 0);
        return field != 0 ? builder_.CreateInsertValue(result, values.front(), field) : result;
    }
    if (op == Opcode::Construct) {
        auto* layout = layouts_[operation.index];
        if (program_.records[operation.index].byValue) {
            llvm::Value* result = llvm::Constant::getNullValue(layout);
            for (unsigned i = 0; i < values.size(); ++i)
                result = builder_.CreateInsertValue(result, values[i], i);
            return result;
        }
        const auto bytes = module_.getDataLayout().getTypeAllocSize(layout).getFixedValue();
        auto* result = builder_.CreateCall(module_.getOrInsertFunction("flow_allocate", builder_.getPtrTy(),
            builder_.getInt64Ty()), {builder_.getInt64(bytes)});
        for (unsigned i = 0; i < values.size(); ++i)
            builder_.CreateStore(values[i], builder_.CreateStructGEP(layout, result, i));
        return result;
    }
    if (op == Opcode::Call)
        return builder_.CreateCall(functions_[operation.index], values);
    if (op == Opcode::StandardCall)
        return standardCall(operation, type, values);
    if (op == Opcode::CollectionCreate)
        return collectionCreate(program_.collections[type.index], values);
    const auto operandType = operation.operands[0].type;
    if (op == Opcode::CheckedConvert)
        return checkedConvert(values[0], operandType, type);
    if (op == Opcode::EnumName)
        return enumName(operandType, values[0]);
    if (op == Opcode::EnumParse) {
        const auto& declared = program_.enums[operation.index];
        auto* layout = layouts_[type.index];
        auto* merge = block("enum.parsed");
        auto* result = llvm::PHINode::Create(layout, declared.members.size() + 1, "enum.parse", merge);
        for (std::size_t index = 0; index < declared.members.size(); ++index) {
            auto* next = block("enum.next");
            auto* match = compare(Opcode::Equal, Type::String, values[0], literal(declared.members[index]));
            llvm::Value* parsed = llvm::Constant::getNullValue(layout);
            parsed = builder_.CreateInsertValue(parsed, builder_.getTrue(), 0);
            parsed = builder_.CreateInsertValue(parsed, builder_.getInt64(declared.values[index]), 1);
            result->addIncoming(parsed, builder_.GetInsertBlock());
            builder_.CreateCondBr(match, merge, next);
            builder_.SetInsertPoint(next);
        }
        result->addIncoming(llvm::Constant::getNullValue(layout), builder_.GetInsertBlock());
        builder_.CreateBr(merge);
        builder_.SetInsertPoint(merge);
        return result;
    }
    if (op == Opcode::CollectionIndex) {
        const bool dictionary = program_.collections[operandType.index].kind == CollectionKind::Dictionary;
        auto* address = dictionary ? collectionLookup(values[0], values[1], false) : collectionAt(values[0], values[1]);
        return builder_.CreateLoad(nativeType(type), address);
    }
    if (op == Opcode::CollectionPeek || op == Opcode::CollectionTake) {
        auto* collection = values[0];
        auto* index = operation.index ? builder_.CreateSub(collectionCount(collection), builder_.getInt64(1)) :
            builder_.getInt64(0);
        auto* item = builder_.CreateLoad(nativeType(type), collectionAt(collection, index));
        if (op == Opcode::CollectionTake)
            builder_.CreateCall(module_.getOrInsertFunction("flow_collection_remove_at", builder_.getVoidTy(),
                builder_.getPtrTy(), builder_.getInt64Ty()), {collection, index});
        return item;
    }
    if (op == Opcode::CollectionCount)
        return collectionCount(values[0]);
    if (op == Opcode::CollectionContainsKey) {
        auto* present = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_contains",
            builder_.getInt32Ty(), builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty()),
            {values[0], builder_.CreateExtractValue(values[1], 0), builder_.CreateExtractValue(values[1], 1)});
        return builder_.CreateICmpNE(present, builder_.getInt32(0));
    }
    if (op == Opcode::Member) {
        const auto field = unsigned(operation.index);
        const auto& record = program_.records[operandType.index];
        if (record.outcome && field != 0) {
            auto* valid = block("outcome.present");
            auto* invalid = block("outcome.absent");
            auto* ok = builder_.CreateExtractValue(values[0], 0);
            builder_.CreateCondBr(field == 1 ? ok : builder_.CreateNot(ok), valid, invalid);
            builder_.SetInsertPoint(invalid);
            builder_.CreateCall(module_.getOrInsertFunction("flow_outcome_error", builder_.getVoidTy(),
                builder_.getInt32Ty()), {builder_.getInt32(field)});
            builder_.CreateUnreachable();
            builder_.SetInsertPoint(valid);
        }
        if (record.byValue)
            return builder_.CreateExtractValue(values[0], field);
        auto* pointer = builder_.CreateStructGEP(layouts_[operandType.index], values[0], field);
        return builder_.CreateLoad(nativeType(type), pointer);
    }
    if (op == Opcode::Convert)
        return convert(values[0], operandType, type);
    if (op == Opcode::Negate)
        return isFloat(type) ? builder_.CreateFNeg(values[0]) : builder_.CreateNeg(values[0]);
    if (op == Opcode::Not)
        return builder_.CreateNot(values[0]);
    if (op == Opcode::Clamp) {
        auto* minimum = builder_.CreateSelect(compare(Opcode::Less, type, values[0], values[1]), values[1], values[0]);
        return builder_.CreateSelect(compare(Opcode::Greater, type, minimum, values[2]), values[2], minimum);
    }
    if (op >= Opcode::Equal && op <= Opcode::GreaterEqual)
        return compare(op, operandType, values[0], values[1]);
    return arithmetic(op, type, values[0], values[1]);
}

void Emitter::printValue(ValueType type, llvm::Value* value, int depth)
{
    if (depth >= 4 && (type.isRecord() || type.isCollection())) {
        consoleText(literal("…"), true);
    } else if (type.isCollection()) {
        const auto collection = program_.collections[type.index];
        const bool dictionary = collection.kind == CollectionKind::Dictionary;
        consoleText(literal(dictionary ? "{" : "["));
        auto* count = collectionCount(value);
        auto* initial = builder_.GetInsertBlock();
        auto* header = block("print.test");
        auto* item = block("print.item");
        auto* separator = block("print.separator");
        auto* contents = block("print.contents");
        auto* end = block("print.end");
        builder_.CreateBr(header);
        builder_.SetInsertPoint(header);
        auto* index = builder_.CreatePHI(builder_.getInt64Ty(), 2);
        index->addIncoming(builder_.getInt64(0), initial);
        builder_.CreateCondBr(builder_.CreateICmpSLT(index, count), item, end);
        builder_.SetInsertPoint(item);
        builder_.CreateCondBr(builder_.CreateICmpEQ(index, builder_.getInt64(0)), contents, separator);
        builder_.SetInsertPoint(separator);
        consoleText(literal(", "));
        builder_.CreateBr(contents);
        builder_.SetInsertPoint(contents);
        if (dictionary) {
            auto* character = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_key_at",
                builder_.getPtrTy(), builder_.getPtrTy(), builder_.getInt64Ty()), {value, index});
            auto* length = builder_.CreateCall(module_.getOrInsertFunction("flow_collection_key_length",
                builder_.getInt64Ty(), builder_.getPtrTy(), builder_.getInt64Ty()), {value, index});
            consolePart(FLOW_CONSOLE_QUOTED, nullptr, character, length);
            consoleText(literal(": "));
        }
        printValue(collection.item, builder_.CreateLoad(nativeType(collection.item), collectionAt(value, index)), depth + 1);
        index->addIncoming(builder_.CreateAdd(index, builder_.getInt64(1)), builder_.GetInsertBlock());
        builder_.CreateBr(header);
        builder_.SetInsertPoint(end);
        consoleText(literal(dictionary ? "}" : "]"));
    } else if (type.isRecord()) {
        const auto& record = program_.records[type.index];
        if (record.outcome) {
            auto* success = block("outcome.print.present");
            auto* failure = block("outcome.print.absent");
            auto* end = block("outcome.print.end");
            const bool optional = record.fields.size() == 2;
            builder_.CreateCondBr(builder_.CreateExtractValue(value, 0), success, failure);
            builder_.SetInsertPoint(success);
            consoleText(literal(optional ? "Some(" : "Ok("));
            printValue(record.fields[1], builder_.CreateExtractValue(value, 1), depth + 1);
            consoleText(literal(")"));
            builder_.CreateBr(end);
            builder_.SetInsertPoint(failure);
            if (optional) {
                consoleText(literal("None"));
            } else {
                consoleText(literal("Err("));
                printValue(record.fields[2], builder_.CreateExtractValue(value, 2), depth + 1);
                consoleText(literal(")"));
            }
            builder_.CreateBr(end);
            builder_.SetInsertPoint(end);
            return;
        }
        consoleText(literal("{"));
        for (std::size_t i = 0; i < record.fields.size(); ++i) {
            if (i)
                consoleText(literal(", "));
            const auto field = record.fields[i];
            consoleText(literal(record.names[i]), true);
            consoleText(literal(": "));
            auto* member = record.byValue ? builder_.CreateExtractValue(value, unsigned(i)) :
                builder_.CreateLoad(nativeType(field), builder_.CreateStructGEP(layouts_[type.index], value, unsigned(i)));
            printValue(field, member, depth + 1);
        }
        consoleText(literal("}"));
    } else if (type == Type::String) {
        consoleText(value, depth != 0);
    } else if (type == Type::Json) {
        consolePart(FLOW_CONSOLE_JSON, nullptr, value, nullptr);
    } else if (type.isEnum()) {
        consoleText(enumName(type, value), depth != 0);
    } else if (isFloat(type)) {
        auto* bits = builder_.CreateBitCast(builder_.CreateFPCast(value, builder_.getDoubleTy()), builder_.getInt64Ty());
        consolePart(FLOW_CONSOLE_REAL, bits, nullptr, builder_.getInt64(type == Type::F32 ? 9 : 17));
    } else {
        auto format = isUnsigned(type) ? FLOW_CONSOLE_UNSIGNED : FLOW_CONSOLE_SIGNED;
        if (type == Type::Boolean)
            format = FLOW_CONSOLE_BOOL;
        else if (type == Type::Character)
            format = depth ? FLOW_CONSOLE_QUOTED_CHAR : FLOW_CONSOLE_CHAR;
        auto* bits = builder_.CreateIntCast(value, builder_.getInt64Ty(), format == FLOW_CONSOLE_SIGNED);
        consolePart(format, bits, nullptr, nullptr);
    }
}

void Emitter::print(const Expression& expression)
{
    printValue(expression.type, emit(expression), 0);
    consoleText(literal("\n"));
}

void Emitter::assertTest(const TestAssertion& assertion)
{
    using enum AssertionKind;
    const auto type = assertion.actual.type;
    auto* actual = emit(assertion.actual);
    auto* expected = assertion.expected ? emit(*assertion.expected) : nullptr;
    llvm::Value* tolerance = nullptr;
    llvm::Value* success = actual;
    const char* label = "";
    if (assertion.kind == Equal) {
        success = compare(Opcode::Equal, type, actual, expected);
    } else if (assertion.kind == Near) {
        tolerance = emit(*assertion.tolerance);
        auto* difference = builder_.CreateFAbs(builder_.CreateFSub(actual, expected));
        success = builder_.CreateFCmpOLE(difference, tolerance);
    } else if (assertion.kind == False) {
        success = builder_.CreateNot(actual);
        label = "false";
    } else if (assertion.kind == True) {
        label = "true";
    } else {
        success = builder_.CreateExtractValue(actual, 0);
        if (assertion.kind == IsNone || assertion.kind == IsErr)
            success = builder_.CreateNot(success);
        label = assertion.kind == HasValue ? "Some(…)" : assertion.kind == IsNone ? "None" :
            assertion.kind == IsOk ? "Ok(…)" : "Err(…)";
    }
    auto* failed = block("assertion.failed");
    auto* passed = block("assertion.passed");
    builder_.CreateCondBr(success, passed, failed);
    builder_.SetInsertPoint(failed);
    const auto notify = [&](int phase) {
        builder_.CreateCall(module_.getOrInsertFunction("flow_test_assertion", builder_.getVoidTy(),
            builder_.getInt64Ty(), builder_.getInt32Ty()), {builder_.getInt64(assertion.index), builder_.getInt32(phase)});
    };
    notify(0);
    printValue(type, actual, 1);
    notify(1);
    if (expected)
        printValue(type, expected, 1);
    else
        consoleText(literal(label));
    if (tolerance) {
        consoleText(literal(" ± "));
        printValue(type, tolerance, 1);
    }
    notify(2);
    cleanups(0);
    debugLeave();
    roots(false);
    builder_.CreateRet(builder_.getInt32(1));
    builder_.SetInsertPoint(passed);
}

void Emitter::loop(const Loop& loop, const std::vector<Statement>& body)
{
    auto* header = block("loop.test");
    auto* enter = block("loop.body");
    auto* next = block("loop.exit");
    auto* advance = loop.counter || loop.recheck ? block("loop.advance") : header;
    llvm::Value* bound = nullptr;
    if (loop.counter) {
        bound = emit(loop.testOrCount);
        builder_.CreateStore(builder_.getInt64(0), source(*loop.counter));
    }
    builder_.CreateBr(header);
    builder_.SetInsertPoint(header);
    auto* check = loop.counter
        ? builder_.CreateICmpSLT(builder_.CreateLoad(builder_.getInt64Ty(), source(*loop.counter)), bound)
        : emit(loop.testOrCount);
    builder_.CreateCondBr(check, enter, next);
    builder_.SetInsertPoint(enter);
    loops_.push_back({advance, next, cleanups_.size()});
    statements(body);
    loops_.pop_back();
    if (!builder_.GetInsertBlock()->hasTerminator())
        builder_.CreateBr(advance);
    if (advance != header) {
        builder_.SetInsertPoint(advance);
        if (loop.counter) {
            auto* slot = source(*loop.counter);
            auto* counter = builder_.CreateLoad(builder_.getInt64Ty(), slot);
            builder_.CreateStore(builder_.CreateAdd(counter, builder_.getInt64(1)), slot);
        }
        if (loop.recheck)
            debugPoint(*loop.recheck);
        builder_.CreateBr(header);
    }
    builder_.SetInsertPoint(next);
}

llvm::Function* Emitter::eventCallback(std::size_t function)
{
    if (const auto existing = callbacks_.find(function); existing != callbacks_.end())
        return existing->second;

    auto* pointer = builder_.getPtrTy();
    auto* signature = llvm::FunctionType::get(builder_.getVoidTy(), {pointer}, false);
    auto* wrapper = llvm::Function::Create(signature, llvm::Function::InternalLinkage, "event.handler", module_);
    callbacks_.emplace(function, wrapper);
    llvm::IRBuilder<> callback(llvm::BasicBlock::Create(context_, "entry", wrapper));
    const auto& parameters = program_.functions[function].parameters;
    if (parameters.empty()) {
        callback.CreateCall(functions_[function]);
    } else {
        auto* payload = callback.CreateLoad(nativeType(parameters.front()), wrapper->getArg(0));
        callback.CreateCall(functions_[function], {payload});
    }
    callback.CreateRetVoid();
    return wrapper;
}

void Emitter::dispatchEvent(const EventDispatch& event)
{
    auto* pointer = builder_.getPtrTy();
    auto* integer = builder_.getInt64Ty();
    auto* null = llvm::ConstantPointerNull::get(pointer);
    const bool named = event.key.type == Type::String;
    auto* key = emit(event.key);
    llvm::Value* payload = null;
    if (event.payload) {
        auto& entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
        llvm::IRBuilder<> allocation(&entry, entry.begin());
        payload = allocation.CreateAlloca(nativeType(event.payload->type));
        builder_.CreateStore(emit(*event.payload), payload);
    }
    const int operation = event.operation == EventOperation::Subscribe ? FLOW_EVENT_SUBSCRIBE :
        event.operation == EventOperation::Unsubscribe ? FLOW_EVENT_UNSUBSCRIBE : FLOW_EVENT_EMIT;
    builder_.CreateCall(module_.getOrInsertFunction("flow_event_dispatch", builder_.getVoidTy(),
        builder_.getInt32Ty(), integer, integer, pointer, integer, integer, pointer, pointer),
        {builder_.getInt32(operation), builder_.getInt64(named ? 0 : event.key.type.index + 1),
            named ? builder_.getInt64(0) : key, named ? builder_.CreateExtractValue(key, 0) : null,
            named ? builder_.CreateExtractValue(key, 1) : builder_.getInt64(0),
            builder_.getInt64(event.signature),
            event.function ? static_cast<llvm::Value*>(eventCallback(*event.function)) : null, payload});
}

void Emitter::cleanups(std::size_t depth)
{
    for (std::size_t scope = cleanups_.size(); scope > depth; --scope)
        for (std::size_t registration = cleanups_[scope - 1].size(); registration > 0; --registration)
            statements(*cleanups_[scope - 1][registration - 1]);
}

void Emitter::scenePhase(ScenePhase phase)
{
    if (!program_.debugPoints.empty() || program_.inspectScenes)
        builder_.CreateCall(module_.getOrInsertFunction("flow_debug_scene_phase", builder_.getVoidTy(),
            builder_.getInt32Ty()), {builder_.getInt32(static_cast<unsigned>(phase))});
}

void Emitter::stageSceneArguments(std::size_t scene, const std::vector<Expression>& arguments)
{
    if (arguments.empty())
        return;
    auto* layout = sceneArguments_->getValueType();
    for (unsigned i = 0; i < arguments.size(); ++i) {
        auto* value = emit(arguments[i]);
        builder_.CreateStore(value, builder_.CreateStructGEP(layout, sceneArguments_, sceneArgumentOffsets_[scene] + i));
    }
}

void Emitter::startScenes(const CallScenes& call)
{
    const auto dispatch = [&](const CallScenes& destination) {
        stageSceneArguments(destination.scene, destination.arguments);
        if (sceneDepth_)
            builder_.CreateStore(builder_.getInt32(1), sceneDepth_);
        builder_.CreateCall(runScenes_, {builder_.getInt32(static_cast<std::uint32_t>(destination.scene)),
            llvm::ConstantPointerNull::get(builder_.getPtrTy())});
        builder_.CreateStore(builder_.getInt32(noSceneRequest), pendingScene_);
    };
    if (!program_.scenePreview) {
        dispatch(call);
        return;
    }
    auto* normal = block("scene.start");
    auto* preview = block("scene.preview");
    auto* done = block("scene.finished");
    builder_.CreateCondBr(builder_.CreateLoad(builder_.getInt1Ty(), scenePreviewUsed_), normal, preview);
    builder_.SetInsertPoint(normal);
    dispatch(call);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(preview);
    builder_.CreateStore(builder_.getTrue(), scenePreviewUsed_);
    dispatch(*program_.scenePreview);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
}

llvm::Value* Emitter::sceneClock()
{
    return builder_.CreateCall(module_.getOrInsertFunction("flow_scene_clock", builder_.getDoubleTy()));
}

void Emitter::setSceneTimer(const SetSceneTimer& timer)
{
    auto* layout = nativeType(timer.target.type);
    llvm::Value* state = llvm::Constant::getNullValue(layout);
    if (timer.seconds) {
        auto* duration = emit(*timer.seconds);
        auto* zero = llvm::ConstantFP::get(builder_.getDoubleTy(), 0);
        auto* positive = builder_.CreateFCmpOGT(duration, zero);
        auto* finite = builder_.CreateFCmpOLT(duration, llvm::ConstantFP::getInfinity(builder_.getDoubleTy()));
        duration = builder_.CreateSelect(builder_.CreateAnd(positive, finite), duration, zero);
        state = builder_.CreateInsertValue(state, duration, 0);
        if (timer.repeat)
            state = builder_.CreateInsertValue(state, duration, 1);
    }
    builder_.CreateStore(state, address(timer.target));
}

void Emitter::advanceSceneTimers(const Function& scene, llvm::Value* elapsed)
{
    auto* zero = llvm::ConstantFP::get(builder_.getDoubleTy(), 0);
    for (const auto& timer : scene.sceneTimers) {
        auto* slot = address(timer);
        auto* state = builder_.CreateLoad(nativeType(timer.type), slot);
        auto* remaining = builder_.CreateExtractValue(state, 0);
        auto* period = builder_.CreateExtractValue(state, 1);
        auto* expired = builder_.CreateAnd(builder_.CreateFCmpOGT(remaining, zero), builder_.CreateFCmpOGE(elapsed, remaining));
        auto* repeat = builder_.CreateAnd(expired, builder_.CreateFCmpOGT(period, zero));
        auto* delay = builder_.CreateFSub(remaining, elapsed);
        auto* positive = builder_.CreateSelect(builder_.CreateFCmpOGT(delay, zero), delay, zero);
        // Repeating timers keep their cadence and fire at most once per update.
        auto* divisor = builder_.CreateSelect(repeat, period, llvm::ConstantFP::get(builder_.getDoubleTy(), 1));
        auto* nextPeriod = builder_.CreateFSub(divisor, builder_.CreateFRem(builder_.CreateFNeg(delay), divisor));
        auto* next = builder_.CreateSelect(repeat, nextPeriod, positive);
        auto* updated = builder_.CreateInsertValue(state, next, 0);
        updated = builder_.CreateInsertValue(updated, expired, 2);
        builder_.CreateStore(updated, slot);
    }
}

void Emitter::deliverSceneResult(ValueType result)
{
    auto* destination = builder_.CreateLoad(builder_.getPtrTy(), activeSceneResult_);
    auto* deliver = block("scene.result");
    auto* finished = block("scene.return");
    builder_.CreateCondBr(builder_.CreateIsNotNull(destination), deliver, finished);
    builder_.SetInsertPoint(deliver);
    builder_.CreateStore(builder_.CreateLoad(nativeType(result), sceneReturnValue_), destination);
    builder_.CreateBr(finished);
    builder_.SetInsertPoint(finished);
}

void Emitter::tickScene(const Statement& statement, const TickScene& tick)
{
    const auto& scene = program_.functions[currentFunction_];
    auto* doubleType = builder_.getDoubleTy();
    auto& entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
    llvm::IRBuilder<> allocation(&entry, entry.begin());
    auto* previousFrame = allocation.CreateAlloca(doubleType);
    builder_.CreateStore(sceneClock(), previousFrame);
    auto* check = block("scene.check");
    auto* update = block("scene.update");
    auto* exit = block("scene.exit");
    const auto profilePhase = [&](ScenePhase phase, const std::vector<Statement>& body) {
        scenePhase(phase);
        if (program_.profile) {
            const auto scene = std::ranges::find(program_.sceneFunctions, currentFunction_) - program_.sceneFunctions.begin();
            debugEnter(program_.functions.size() + 1 + FLOW_BUILTIN_COUNT + 2 * scene + (phase == ScenePhase::Draw));
        }
        statements(body);
        if (program_.profile)
            debugLeave();
    };
    builder_.CreateBr(check);
    builder_.SetInsertPoint(check);
    auto* pending = builder_.CreateLoad(builder_.getInt32Ty(), pendingScene_);
    auto* transition = sceneDepth_ ? block("scene.transition") : exit;
    builder_.CreateCondBr(builder_.CreateICmpEQ(pending, builder_.getInt32(noSceneRequest)), update, transition);
    builder_.SetInsertPoint(update);
    auto* now = sceneClock();
    auto* elapsed = builder_.CreateFSub(now, builder_.CreateLoad(doubleType, previousFrame));
    builder_.CreateStore(now, previousFrame);
    builder_.CreateStore(elapsed, source(*scene.sceneDeltaTime));
    advanceSceneTimers(scene, elapsed);
    profilePhase(ScenePhase::Update, statement.children);
    if (!program_.functions[currentFunction_].sceneDraw.blockId.empty())
        profilePhase(ScenePhase::Draw, tick.draw);
    builder_.CreateBr(check);
    if (sceneDepth_) {
        // A nested dispatch leaves this scene's locals and deferred actions live.
        auto* type = builder_.getInt32Ty();
        auto* push = block("scene.push");
        auto* suspend = block("scene.suspend");
        auto* limit = block("scene.limit");
        auto* resume = block("scene.resume");
        builder_.SetInsertPoint(transition);
        builder_.CreateCondBr(builder_.CreateICmpSGE(pending, builder_.getInt32(pushSceneOffset)), push, exit);
        builder_.SetInsertPoint(push);
        auto* depth = builder_.CreateLoad(type, sceneDepth_);
        builder_.CreateCondBr(builder_.CreateICmpULT(depth, builder_.getInt32(sceneStackLimit)), suspend, limit);
        builder_.SetInsertPoint(limit);
        builder_.CreateCall(module_.getOrInsertFunction("flow_scene_stack_limit", builder_.getVoidTy(), type),
            {builder_.getInt32(sceneStackLimit)});
        if (sceneArguments_)
            builder_.CreateStore(llvm::Constant::getNullValue(sceneArguments_->getValueType()), sceneArguments_);
        builder_.CreateStore(builder_.getInt32(stopSceneStack), pendingScene_);
        builder_.CreateBr(exit);
        builder_.SetInsertPoint(suspend);
        scenePhase(ScenePhase::Suspend);
        statements(tick.suspend);
        builder_.CreateStore(builder_.CreateAdd(depth, builder_.getInt32(1)), sceneDepth_);
        llvm::Value* result = pendingSceneResult_ ? builder_.CreateLoad(builder_.getPtrTy(), pendingSceneResult_) :
            static_cast<llvm::Value*>(llvm::ConstantPointerNull::get(builder_.getPtrTy()));
        builder_.CreateCall(runScenes_, {builder_.CreateSub(pending, builder_.getInt32(pushSceneOffset)), result});
        builder_.CreateStore(depth, sceneDepth_);
        auto* closed = builder_.CreateLoad(type, pendingScene_);
        builder_.CreateCondBr(builder_.CreateICmpEQ(closed, builder_.getInt32(popScene)), resume, exit);
        builder_.SetInsertPoint(resume);
        builder_.CreateStore(builder_.getInt32(noSceneRequest), pendingScene_);
        builder_.CreateStore(llvm::ConstantFP::get(doubleType, 0), source(*scene.sceneDeltaTime));
        scenePhase(ScenePhase::Resume);
        statements(tick.resume);
        builder_.CreateStore(sceneClock(), previousFrame);
        builder_.CreateBr(check);
    }
    builder_.SetInsertPoint(exit);
    scenePhase(ScenePhase::Exit);
    statements(statement.otherwise);
}

void Emitter::statements(const std::vector<Statement>& body)
{
    const auto scope = cleanups_.size();
    cleanups_.emplace_back();
    for (const auto& statement : body) {
        if (builder_.GetInsertBlock()->hasTerminator())
            break;
        if (statement.debugPoint)
            debugPoint(*statement.debugPoint);
        if (std::holds_alternative<Defer>(statement.content)) {
            cleanups_.back().push_back(&statement.children);
        } else if (const auto* scenes = std::get_if<CallScenes>(&statement.content)) {
            startScenes(*scenes);
        } else if (const auto* change = std::get_if<ChangeScene>(&statement.content)) {
            auto* previous = builder_.CreateLoad(builder_.getInt32Ty(), pendingScene_);
            auto* target = builder_.getInt32(change->request);
            auto* queue = block("scene.queue");
            auto* resume = block("scene.resume");
            builder_.CreateCondBr(builder_.CreateICmpEQ(previous, builder_.getInt32(noSceneRequest)), queue, resume);
            builder_.SetInsertPoint(queue);
            if (change->request >= 0)
                stageSceneArguments(static_cast<std::size_t>(change->request % pushSceneOffset), change->arguments);
            if (pendingSceneResult_ && change->request >= pushSceneOffset) {
                llvm::Value* destination = llvm::ConstantPointerNull::get(builder_.getPtrTy());
                if (change->destination) {
                    destination = address(*change->destination);
                    builder_.CreateStore(llvm::Constant::getNullValue(nativeType(change->destination->type)), destination);
                }
                builder_.CreateStore(destination, pendingSceneResult_);
            }
            if (change->returned)
                builder_.CreateStore(emit(*change->returned), sceneReturnValue_);
            builder_.CreateStore(target, pendingScene_);
            builder_.CreateBr(resume);
            builder_.SetInsertPoint(resume);
        } else if (const auto* timer = std::get_if<SetSceneTimer>(&statement.content)) {
            setSceneTimer(*timer);
        } else if (const auto* tick = std::get_if<TickScene>(&statement.content)) {
            tickScene(statement, *tick);
        } else if (const auto* output = std::get_if<Expression>(&statement.content)) {
            print(*output);
        } else if (const auto* store = std::get_if<Store>(&statement.content)) {
            auto* target = address(store->target);
            auto* value = emit(store->value);
            if (store->update) {
                auto* previous = builder_.CreateLoad(nativeType(store->target.type), target);
                value = arithmetic(*store->update, store->target.type, previous, value);
            }
            builder_.CreateStore(value, target);
        } else if (const auto* branch = std::get_if<Branch>(&statement.content)) {
            auto* check = emit(branch->test);
            auto* pass = block("condition.pass");
            auto* next = block("condition.next");
            auto* alternative = statement.otherwise.empty() ? next : block("condition.else");
            builder_.CreateCondBr(check, pass, alternative);
            builder_.SetInsertPoint(pass);
            statements(statement.children);
            if (!builder_.GetInsertBlock()->hasTerminator())
                builder_.CreateBr(next);
            if (alternative != next) {
                builder_.SetInsertPoint(alternative);
                statements(statement.otherwise);
                if (!builder_.GetInsertBlock()->hasTerminator())
                    builder_.CreateBr(next);
            }
            builder_.SetInsertPoint(next);
        } else if (const auto* repeat = std::get_if<Loop>(&statement.content)) {
            loop(*repeat, statement.children);
        } else if (const auto* collection = std::get_if<CollectionChange>(&statement.content)) {
            changeCollection(*collection);
        } else if (const auto* range = std::get_if<RangeLoop>(&statement.content)) {
            rangeLoop(*range, statement.children);
        } else if (const auto* each = std::get_if<CollectionLoop>(&statement.content)) {
            collectionLoop(*each, statement.children);
        } else if (const auto* control = std::get_if<LoopControl>(&statement.content)) {
            const auto loop = loops_.back();
            cleanups(loop.cleanupDepth);
            builder_.CreateBr(*control == LoopControl::Continue ? loop.advance : loop.next);
        } else if (const auto* assertion = std::get_if<TestAssertion>(&statement.content)) {
            assertTest(*assertion);
        } else if (const auto* result = std::get_if<ReturnValue>(&statement.content)) {
            auto* value = result->value ? emit(*result->value) : nullptr;
            cleanups(0);
            debugLeave();
            if (value)
                builder_.CreateRet(value);
            else
                builder_.CreateRetVoid();
        } else if (const auto* dispatch = std::get_if<EventDispatch>(&statement.content)) {
            dispatchEvent(*dispatch);
        } else if (const auto* call = std::get_if<Evaluate>(&statement.content)) {
            emit(call->expression);
        } else {
            statements(statement.children);
        }
    }
    if (!builder_.GetInsertBlock()->hasTerminator())
        cleanups(scope);
    cleanups_.pop_back();
}

void Emitter::buildSceneDispatcher()
{
    if (program_.sceneFunctions.empty())
        return;
    std::vector<llvm::Type*> fields;
    for (const auto function : program_.sceneFunctions) {
        sceneArgumentOffsets_.push_back(static_cast<unsigned>(fields.size()));
        for (const auto parameter : program_.functions[function].parameters)
            fields.push_back(nativeType(parameter));
    }
    if (!fields.empty()) {
        auto* layout = llvm::StructType::get(context_, fields);
        sceneArguments_ = new llvm::GlobalVariable(module_, layout, false, llvm::GlobalValue::InternalLinkage,
            llvm::Constant::getNullValue(layout), "scene.arguments");
    }
    auto* type = builder_.getInt32Ty();
    pendingScene_ = new llvm::GlobalVariable(module_, type, false, llvm::GlobalValue::InternalLinkage,
        builder_.getInt32(noSceneRequest), "scene.pending");
    if (program_.usesSceneStack)
        sceneDepth_ = new llvm::GlobalVariable(module_, type, false, llvm::GlobalValue::InternalLinkage,
            builder_.getInt32(0), "scene.depth");
    if (program_.scenePreview)
        scenePreviewUsed_ = new llvm::GlobalVariable(module_, builder_.getInt1Ty(), false,
            llvm::GlobalValue::InternalLinkage, builder_.getFalse(), "scene.preview.used");
    if (program_.usesSceneResults) {
        auto* initial = llvm::ConstantPointerNull::get(builder_.getPtrTy());
        pendingSceneResult_ = new llvm::GlobalVariable(module_, builder_.getPtrTy(), false, llvm::GlobalValue::InternalLinkage,
            initial, "scene.pending.result");
        activeSceneResult_ = new llvm::GlobalVariable(module_, builder_.getPtrTy(), false, llvm::GlobalValue::InternalLinkage,
            initial, "scene.active.result");
    }
    runScenes_ = llvm::Function::Create(llvm::FunctionType::get(builder_.getVoidTy(), {type, builder_.getPtrTy()}, false),
        llvm::Function::InternalLinkage, "scene.run", module_);
    auto* start = llvm::BasicBlock::Create(context_, "entry", runScenes_);
    builder_.SetInsertPoint(start);
    auto* dispatch = block("dispatch");
    auto* step = block("next");
    auto* done = block("done");
    llvm::Value* parentResult = nullptr;
    if (activeSceneResult_) {
        parentResult = builder_.CreateLoad(builder_.getPtrTy(), activeSceneResult_);
        builder_.CreateStore(runScenes_->getArg(1), activeSceneResult_);
    }
    builder_.CreateBr(dispatch);
    builder_.SetInsertPoint(dispatch);
    auto* next = builder_.CreatePHI(type, 2);
    next->addIncoming(runScenes_->getArg(0), start);
    auto* select = builder_.CreateSwitch(next, done, static_cast<unsigned>(program_.sceneFunctions.size()));
    for (std::size_t i = 0; i < program_.sceneFunctions.size(); ++i) {
        auto* enter = block("enter");
        select->addCase(builder_.getInt32(static_cast<std::uint32_t>(i)), enter);
        builder_.SetInsertPoint(enter);
        builder_.CreateStore(builder_.getInt32(noSceneRequest), pendingScene_);
        const auto function = program_.sceneFunctions[i];
        const auto& parameters = program_.functions[function].parameters;
        std::vector<llvm::Value*> arguments;
        for (unsigned j = 0; j < parameters.size(); ++j) {
            auto* field = builder_.CreateStructGEP(sceneArguments_->getValueType(), sceneArguments_, sceneArgumentOffsets_[i] + j);
            auto* fieldType = nativeType(parameters[j]);
            arguments.push_back(builder_.CreateLoad(fieldType, field));
            builder_.CreateStore(llvm::Constant::getNullValue(fieldType), field);
        }
        builder_.CreateCall(functions_[function], arguments);
        builder_.CreateBr(step);
    }
    builder_.SetInsertPoint(step);
    next->addIncoming(builder_.CreateLoad(type, pendingScene_), step);
    builder_.CreateBr(dispatch);
    builder_.SetInsertPoint(done);
    if (parentResult)
        builder_.CreateStore(parentResult, activeSceneResult_);
    builder_.CreateRetVoid();
}

void Emitter::prepareLocals(const std::vector<ValueType>& types)
{
    locals_.clear();
    localTypes_ = &types;
    for (auto type : types)
        locals_.push_back(builder_.CreateAlloca(nativeType(type)));
}

void Emitter::roots(bool registerRoots)
{
    const auto mark = [&](llvm::GlobalVariable* global) {
        const auto bytes = module_.getDataLayout().getTypeAllocSize(global->getValueType()).getFixedValue();
        if (bytes != 0)
            builder_.CreateCall(module_.getOrInsertFunction(registerRoots ? "flow_add_root" : "flow_remove_root",
                builder_.getVoidTy(), builder_.getPtrTy(), builder_.getInt64Ty()), {global, builder_.getInt64(bytes)});
    };
    for (std::size_t i = 0; i < globals_.size(); ++i) {
        const auto type = program_.globals[i].type;
        if (type.isRecord() || type.isCollection() || type == Type::Json || type == Type::String)
            mark(globals_[i]);
    }
    if (sceneArguments_)
        mark(sceneArguments_);
}

void Emitter::emitNativeRoutine(const Function& declaration, llvm::Function& function, bool packed)
{
    const bool directAsset = packed && !declaration.nativeAssetSymbol.empty();
    std::vector<llvm::Value*> arguments;
    llvm::AllocaInst* recordResult = nullptr;
    const auto result = declaration.result;
    if (result.isRecord()) {
        recordResult = builder_.CreateAlloca(nativeType(result));
        arguments.push_back(recordResult);
    }
    for (auto& argument : function.args()) {
        const auto type = declaration.parameters[argument.getArgNo()];
        llvm::Value* value = &argument;
        if (type.isRecord()) {
            auto* storage = builder_.CreateAlloca(nativeType(type));
            builder_.CreateStore(value, storage);
            value = storage;
        } else if (type == Type::String) {
            auto* bytes = builder_.CreateExtractValue(value, 0);
            auto* empty = builder_.CreateGlobalString("", "native.empty");
            auto* pointer = builder_.getPtrTy();
            auto* length = builder_.CreateExtractValue(value, 1);
            value = builder_.CreateSelect(builder_.CreateIsNull(bytes), empty, bytes);
            if (packed && !directAsset) {
                auto* signature = llvm::FunctionType::get(pointer, {pointer, builder_.getInt64Ty()}, false);
                value = builder_.CreateCall(module_.getOrInsertFunction("flow_native_asset_path", signature), {value, length});
            }
        } else if (type.isEnum()) {
            value = builder_.CreateTrunc(value, builder_.getInt32Ty());
        } else if (value->getType()->isIntegerTy() && value->getType()->getIntegerBitWidth() < 32) {
            value = builder_.CreateIntCast(value, builder_.getInt32Ty(), type != Type::Boolean && !isUnsigned(type));
        }
        arguments.push_back(value);
    }
    if (directAsset) {
        auto* pointer = builder_.getPtrTy();
        auto* read = llvm::FunctionType::get(pointer, {pointer, pointer}, false);
        auto* disk = llvm::FunctionType::get(pointer, {pointer, builder_.getInt64Ty()}, false);
        arguments.push_back(module_.getOrInsertFunction("flow_packed_native_data", read).getCallee());
        arguments.push_back(module_.getOrInsertFunction("flow_native_asset_path", disk).getCallee());
    }
    std::vector<llvm::Type*> parameters;
    for (auto* argument : arguments)
        parameters.push_back(argument->getType());
    auto* abiResult = nativeType(result);
    if (recordResult)
        abiResult = builder_.getVoidTy();
    else if (result.isEnum() || (abiResult->isIntegerTy() && abiResult->getIntegerBitWidth() < 32))
        abiResult = builder_.getInt32Ty();
    const auto symbol = module_.getOrInsertFunction(directAsset ? declaration.nativeAssetSymbol : declaration.nativeSymbol,
        llvm::FunctionType::get(abiResult, parameters, false));
    llvm::Value* value = builder_.CreateCall(symbol, arguments);
    if (recordResult)
        value = builder_.CreateLoad(nativeType(result), recordResult);
    else if (result == Type::Boolean)
        value = builder_.CreateIsNotNull(value);
    else if (abiResult != nativeType(result))
        value = builder_.CreateIntCast(value, nativeType(result), result.isEnum() || !isUnsigned(result));
    debugLeave();
    if (result == Type::Void)
        builder_.CreateRetVoid();
    else
        builder_.CreateRet(value);
}

void Emitter::build(llvm::StringRef entryName, std::string_view packName, std::string_view packKey, const GameWindowSettings* window)
{
    for (const auto& record : program_.records)
        layouts_.push_back(llvm::StructType::create(context_, record.name));
    for (std::size_t i = 0; i < layouts_.size(); ++i) {
        std::vector<llvm::Type*> fields;
        for (auto field : program_.records[i].fields)
            fields.push_back(nativeType(field));
        layouts_[i]->setBody(fields);
    }
    for (const auto& global : program_.globals) {
        auto* type = nativeType(global.type);
        globals_.push_back(new llvm::GlobalVariable(module_, type, false, llvm::GlobalValue::InternalLinkage,
            llvm::Constant::getNullValue(type), "global"));
    }
    for (const auto& declaration : program_.functions) {
        std::vector<llvm::Type*> parameters;
        for (auto type : declaration.parameters)
            parameters.push_back(nativeType(type));
        auto* signature = llvm::FunctionType::get(nativeType(declaration.result), parameters, false);
        functions_.push_back(llvm::Function::Create(signature, llvm::Function::InternalLinkage, "routine", module_));
    }
    buildSceneDispatcher();
    for (std::size_t i = 0; i < functions_.size(); ++i) {
        currentFunction_ = i;
        auto* function = functions_[i];
        const auto& declaration = program_.functions[i];
        builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", function));
        if (!declaration.nativeSymbol.empty()) {
            debugEnter(i);
            emitNativeRoutine(declaration, *function, !packName.empty());
            continue;
        }
        prepareLocals(declaration.locals);
        sceneReturnValue_ = nullptr;
        if (declaration.sceneResult) {
            auto* layout = nativeType(*declaration.sceneResult);
            sceneReturnValue_ = builder_.CreateAlloca(layout);
            builder_.CreateStore(llvm::Constant::getNullValue(layout), sceneReturnValue_);
        }
        if (declaration.sceneDeltaTime)
            builder_.CreateStore(llvm::ConstantFP::get(builder_.getDoubleTy(), 0), source(*declaration.sceneDeltaTime));
        for (const auto& timer : declaration.sceneTimers)
            builder_.CreateStore(llvm::Constant::getNullValue(nativeType(timer.type)), address(timer));
        for (auto& arg : function->args())
            builder_.CreateStore(&arg, locals_[arg.getArgNo()]);
        debugEnter(i);
        if (!declaration.scene.empty())
            scenePhase(ScenePhase::Enter);
        statements(declaration.body);
        if (!builder_.GetInsertBlock()->hasTerminator()) {
            if (declaration.result == Type::Void) {
                if (declaration.sceneResult)
                    deliverSceneResult(*declaration.sceneResult);
                debugLeave();
                builder_.CreateRetVoid();
            } else {
                builder_.CreateUnreachable();
            }
        }
    }

    currentFunction_ = program_.functions.size();
    auto* entry = llvm::Function::Create(llvm::FunctionType::get(builder_.getInt32Ty(), false),
        llvm::Function::ExternalLinkage, entryName, module_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(context_, "entry", entry));
    prepareLocals(program_.locals);
    builder_.CreateCall(module_.getOrInsertFunction("flow_initialize", builder_.getVoidTy()));
    if (program_.usesGameRuntime && (window || program_.gameWindow)) {
        const auto& settings = window ? *window : *program_.gameWindow;
        const auto values = settings.values();
        auto* data = llvm::ConstantDataArray::get(context_, llvm::ArrayRef(values.data(), values.size()));
        auto* config = new llvm::GlobalVariable(module_, data->getType(), true,
            llvm::GlobalValue::PrivateLinkage, data, "game-window-values");
        auto* pointer = builder_.getPtrTy();
        auto configure = module_.getOrInsertFunction("flow_game_configure", builder_.getVoidTy(), pointer, pointer);
        builder_.CreateCall(configure, {builder_.CreateGlobalString(settings.title), config});
    }
    if (!packName.empty()) {
        auto* pointer = builder_.getPtrTy();
        auto* mount = llvm::FunctionType::get(builder_.getVoidTy(), {pointer, pointer}, false);
        llvm::Value* key = llvm::ConstantPointerNull::get(pointer);
        if (!packKey.empty())
            key = builder_.CreateGlobalString(packKey);
        builder_.CreateCall(module_.getOrInsertFunction("flow_mount_asset_pack", mount), {
            builder_.CreateGlobalString(packName), key});
    }
    roots(true);
    debugEnter(functions_.size());
    for (std::size_t i = 0; i < program_.globals.size(); ++i)
        builder_.CreateStore(emit(program_.globals[i]), globals_[i]);
    statements(program_.body);
    debugLeave();
    roots(false);
    builder_.CreateRet(builder_.CreateCall(module_.getOrInsertFunction("flow_runtime_status", builder_.getInt32Ty())));
}

} // namespace

std::expected<std::unique_ptr<llvm::Module>, std::string>
lower(const Program& program, llvm::LLVMContext& context, const llvm::Triple& triple,
      const llvm::DataLayout& layout, llvm::StringRef entryName, std::string_view packName, std::string_view packKey, const GameWindowSettings* window)
{
    auto module = std::make_unique<llvm::Module>("FlowLang", context);
    module->setTargetTriple(triple);
    module->setDataLayout(layout);
    Emitter(program, *module).build(entryName, packName, packKey, window);

    std::string diagnostic;
    llvm::raw_string_ostream errors(diagnostic);
    if (llvm::verifyModule(*module, &errors))
        return std::unexpected("LLVM rejected the generated program: " + diagnostic);
    if (!program.debugPoints.empty() && program.testName.empty())
        return module;
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager components;
    llvm::ModuleAnalysisManager modules;
    llvm::PassBuilder passes;
    passes.registerLoopAnalyses(loops);
    passes.registerFunctionAnalyses(functions);
    passes.registerCGSCCAnalyses(components);
    passes.registerModuleAnalyses(modules);
    passes.crossRegisterProxies(loops, functions, components, modules);
    passes.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O1).run(*module, modules);
    return module;
}

} // namespace flow
