#pragma once

#include "document/document.h"
#include "studio/icons.h"
#include "document/standard.h"

#include <QString>

#include <span>

class QComboBox;
class QWidget;

namespace flow { struct ResolvedCall; }

namespace flow::studio {

enum class BlockKind {
    Comment, Global, Start, Print, SubEvent, SetGlobal, Condition, Local, Set, Increase, Decrease,
    Multiply, Divide, Toggle, Reset, Repeat, While, Break, Continue, Group, Struct, ValueStruct,
    Function, Method, Return, Enum, Array, List, Dictionary, ForEach, AppendItem, SetItem, RemoveItem, ClearCollection,
    ElseIf, Else, For, Stack, Queue, Push, Pop, Enqueue, Dequeue, Optional, Result, HasValue, IsOk,
    Constructor, Property, Match, Case, Constant, Subscribe, Unsubscribe, Emit, If, Interface, Defer,
    Scene, SceneEnter, SceneUpdate, SceneExit, RunScenes, GoToScene, StopScenes, SceneDraw, PushScene, PopScene, SceneSuspend, SceneResume, StartSceneTimer, CancelSceneTimer,
    Test, AssertTrue, AssertFalse, AssertEqual, AssertNear, AssertHasValue, AssertIsNone, AssertIsOk, AssertIsErr, Unwrap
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
inline bool isTestingBlock(BlockKind kind) { return kind >= BlockKind::Test && kind <= BlockKind::AssertIsErr; }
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
    std::string library;
};

struct RoutineDeclaration {
    Routine signature;
    std::string documentId;
    std::string blockId;
    std::string library;
};

struct SheetSymbols {
    std::vector<Parameter> variables;
    std::vector<Record> records;
    std::vector<Interface> interfaces;
    std::vector<Enum> enums;
    std::vector<RoutineDeclaration> routines;
    std::optional<DeclaredType> matchType;
    std::vector<Scene> scenes;
    std::optional<ScenePhase> scenePhase;
    std::optional<DeclaredType> sceneResult;
    bool inApplication = false;
    bool inLoop = false;
    bool inRoutine = false;
};

SheetSymbols symbolsAt(std::span<const Document> documents, std::string_view document, std::string_view block,
                       std::span<const ResolvedCall> calls = {});
QString typeParameterSuffix(std::span<const TypeParameter> parameters);
QString callableSignature(const Callable& callable);
std::optional<Record> recordForType(const SheetSymbols& symbols, std::string_view name);
std::optional<DeclaredType> expressionType(std::string_view expression, const SheetSymbols& symbols);
bool openMatchType(const DeclaredType& type);
QStringList matchPatterns(const SheetSymbols& symbols);
std::optional<DeclaredType> casePayload(std::string_view pattern, const DeclaredType& subject);
std::vector<Callable> callableTargets(const SheetSymbols& symbols);
std::optional<BlockContent> editDefinition(QWidget* parent, BlockContent content, const SheetSymbols& symbols,
                                           bool selectOwner = false);
void addTypes(QComboBox& combo, const SheetSymbols& symbols, bool allowVoid = false);
Callable builtinCallable(const Builtin& builtin);
const char* eventActionName(EventOperation operation);
Icon callableIcon(std::string_view name);
Invoke callBlock(const Callable& callable);

} // namespace flow::studio
