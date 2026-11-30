#pragma once

#include "document/document.h"
#include "studio/icons.h"
#include "document/standard.h"

#include <QString>

#include <span>

class QComboBox;
class QWidget;

namespace flow::studio {

enum class BlockKind {
    Comment, Global, Start, Print, SubEvent, SetGlobal, Condition, Local, Set, Increase, Decrease,
    Multiply, Divide, Toggle, Reset, Repeat, While, Break, Continue, Group, Struct, ValueStruct,
    Function, Method, Return, Enum, Array, List, Dictionary, ForEach, AppendItem, SetItem, RemoveItem, ClearCollection,
    ElseIf, Else, For, Stack, Queue, Push, Pop, Enqueue, Dequeue, Optional, Result, HasValue, IsOk
};

struct LibraryBlock {
    BlockKind kind;
    const char* category;
    const char* title;
    Icon glyph;
    bool action;
    bool standard = false;
};

std::span<const LibraryBlock> libraryBlocks();
std::optional<BlockContent> makeBlock(BlockKind kind);

QString libraryToken(BlockKind kind);

inline constexpr char libraryMimeType[] = "application/x-flowlang-library-block";

struct LibraryEntry {
    BlockContent content;
    bool condition = false;
};

struct Callable {
    std::string target;
    Routine signature;
    std::string documentId;
    std::string blockId;
};

struct RoutineDeclaration {
    Routine signature;
    std::string documentId;
    std::string blockId;
};

struct SheetSymbols {
    std::vector<Parameter> variables;
    std::vector<Record> records;
    std::vector<Enum> enums;
    std::vector<RoutineDeclaration> routines;
    bool inLoop = false;
    bool inRoutine = false;
};

SheetSymbols symbolsAt(std::span<const Document> documents, std::string_view document, std::string_view block);
std::vector<Callable> callableTargets(const SheetSymbols& symbols);
std::optional<BlockContent> editDefinition(QWidget* parent, BlockContent content, const SheetSymbols& symbols,
                                           bool selectOwner = false);
void addTypes(QComboBox& combo, const SheetSymbols& symbols, bool allowVoid = false);
Callable builtinCallable(const Builtin& builtin);
Invoke callBlock(const Callable& callable);

} // namespace flow::studio
