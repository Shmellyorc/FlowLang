#pragma once

#include "runtime/render/windowsettings.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace flow {

struct Comment {
    std::string text;
    bool operator==(const Comment&) const = default;
};

enum class Type {
    String, Integer, Boolean, I8, I16, I32, U8, U16, U32, U64, F32, F64, Character, Json, Void, Count
};

inline constexpr Type numericTypes[]{
    Type::I8, Type::I16, Type::I32, Type::Integer, Type::U8, Type::U16, Type::U32, Type::U64, Type::F32, Type::F64
};

using DeclaredType = std::variant<Type, std::string>;

enum class AssetKind { Any, Image, Audio, Font };

struct Parameter {
    std::string name;
    DeclaredType type;
    std::optional<std::string> initializer;
    AssetKind assetKind = AssetKind::Any;
    bool operator==(const Parameter&) const = default;
};

struct Global {
    std::string name;
    DeclaredType type;
    std::string initializer;
    bool constant = false;
    bool operator==(const Global&) const = default;
};

struct ApplicationStart {
    bool operator==(const ApplicationStart&) const = default;
};

struct Scene {
    std::string name;
    std::vector<Parameter> parameters;
    DeclaredType result = Type::Void;
    bool operator==(const Scene&) const = default;
};

enum class ScenePhase { Enter, Update, Draw, Suspend, Resume, Exit };

const char* scenePhaseName(ScenePhase phase);

struct RunScenes {
    std::string initial;
    std::vector<std::string> arguments;
    bool operator==(const RunScenes&) const = default;
};

struct GoToScene {
    std::string target;
    std::vector<std::string> arguments;
    bool push = false;
    std::string destination;
    bool operator==(const GoToScene&) const = default;
};

struct PopScene {
    std::string value;
    bool operator==(const PopScene&) const = default;
};

struct SceneTimer {
    std::string name;
    std::string seconds;
    bool repeat = false;
    bool operator==(const SceneTimer&) const = default;
};

struct CancelSceneTimer {
    std::string name;
    bool operator==(const CancelSceneTimer&) const = default;
};

struct StopScenes {
    bool operator==(const StopScenes&) const = default;
};

struct ConsolePrint {
    std::string argument;
    bool operator==(const ConsolePrint&) const = default;
};

enum class Comparison { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

struct Compare {
    std::string left;
    Comparison operation;
    std::string right;
    bool operator==(const Compare&) const = default;
};

struct If {
    std::string test;
    bool operator==(const If&) const = default;
};

struct ElseIf {
    std::string test;
    bool operator==(const ElseIf&) const = default;
};

struct Else {
    bool operator==(const Else&) const = default;
};

struct SetGlobal {
    std::string name;
    std::string value;
    bool operator==(const SetGlobal&) const = default;
};

struct Local {
    Global declaration;
    bool operator==(const Local&) const = default;
};

enum class AssignmentOperation { Set, Increase, Decrease, Multiply, Divide, Toggle, Reset };

struct SetVariable {
    std::string target;
    std::string value;
    AssignmentOperation operation = AssignmentOperation::Set;
    bool operator==(const SetVariable&) const = default;
};

struct Repeat {
    std::string count;
    std::string index;
    bool operator==(const Repeat&) const = default;
};

struct ForRange {
    std::string start;
    std::string end;
    std::string step;
    std::string index;
    bool operator==(const ForRange&) const = default;
};

struct While {
    std::string test;
    bool operator==(const While&) const = default;
};

struct Group {
    std::string name;
    bool operator==(const Group&) const = default;
};

enum class LoopControl { Break, Continue };

struct TypeParameter {
    std::string name;
    std::string constraint;
    bool operator==(const TypeParameter&) const = default;
};

struct ContractMember {
    std::string name;
    std::vector<Parameter> parameters;
    DeclaredType result = Type::Void;
    bool property = false;
    bool operator==(const ContractMember&) const = default;
};

struct Interface {
    std::string name;
    std::vector<ContractMember> members;
    bool operator==(const Interface&) const = default;
};

struct Record {
    std::string name;
    bool byValue;
    std::vector<Parameter> fields;
    std::vector<TypeParameter> typeParameters;
    std::vector<std::string> interfaces;
    bool operator==(const Record&) const = default;
};

struct Routine {
    std::string name;
    std::string owner;
    DeclaredType result = Type::Void;
    std::vector<Parameter> parameters;
    enum class Role { Ordinary, Constructor, Property };
    Role role = Role::Ordinary;
    std::vector<TypeParameter> typeParameters;
    std::string nativeSymbol;
    std::string nativeCategory;
    std::vector<std::string> firstArgumentChoices;
    std::string nativeAssetSymbol;
    bool operator==(const Routine&) const = default;
};

struct Invoke {
    std::string target;
    std::vector<std::string> arguments;
    std::string destination;
    bool declareResult = false;
    std::vector<std::string> argumentNames;
    bool operator==(const Invoke&) const = default;
};

enum class EventOperation { Subscribe, Unsubscribe, Emit };

struct EventAction {
    EventOperation operation;
    std::string key;
    std::string argument; // A handler reference for subscriptions, or a payload expression for Emit.
    bool operator==(const EventAction&) const = default;
};

struct Return {
    std::string value;
    bool operator==(const Return&) const = default;
};

struct Unwrap {
    std::string name;
    std::string value;
    bool operator==(const Unwrap&) const = default;
};

struct Defer {
    bool operator==(const Defer&) const = default;
};

struct Match {
    std::string subject;
    bool operator==(const Match&) const = default;
};

struct MatchArm {
    std::string pattern;
    std::string binding;
    bool operator==(const MatchArm&) const = default;
};

struct Enum {
    std::string name;
    std::vector<std::string> members;
    std::vector<std::optional<std::int64_t>> values;
    bool operator==(const Enum&) const = default;
};

enum class CollectionKind { Array, List, Dictionary, Stack, Queue };
enum class CollectionOperation { Append, Set, Remove, Clear, Push, Enqueue, Pop, Dequeue };

struct TypeApplication {
    std::string_view name;
    std::vector<std::string_view> arguments;
};

std::optional<TypeApplication> typeApplication(std::string_view text);
std::string_view trimType(std::string_view text);

struct CollectionTypeName {
    CollectionKind kind;
    std::string_view element;
};

struct OutcomeTypeName {
    std::string_view value;
    std::string_view error;
};

struct CollectionUpdate {
    CollectionOperation operation;
    std::string collection;
    std::string index;
    std::string value;
    bool operator==(const CollectionUpdate&) const = default;
};

struct ForEach {
    std::string collection;
    std::string item;
    std::string index;
    bool operator==(const ForEach&) const = default;
};

struct TestCase {
    std::string name;
    bool operator==(const TestCase&) const = default;
};

enum class AssertionKind { True, False, Equal, Near, HasValue, IsNone, IsOk, IsErr };
struct Assertion {
    AssertionKind kind;
    std::string actual;
    std::string expected;
    std::string tolerance;
    bool operator==(const Assertion&) const = default;
};

std::string_view assertionName(AssertionKind kind);

enum class SheetKind { Flow, Types, Module, Scene, Functions, Tests };

using BlockContent = std::variant<Comment, Global, ApplicationStart, ConsolePrint, Compare, SetGlobal,
    Local, SetVariable, Repeat, While, Group, LoopControl, Record, Routine, Invoke, Return, Enum, CollectionUpdate,
    ForEach, ElseIf, Else, ForRange, Match, MatchArm, EventAction, If, Interface, Defer,
    Scene, ScenePhase, RunScenes, GoToScene, StopScenes, PopScene, SceneTimer, CancelSceneTimer, TestCase, Assertion, Unwrap>;

struct Block {
    std::string id;
    BlockContent content;
    std::vector<Block> children;
    std::vector<Block> conditions;
    bool exported = false;
    bool disabled = false;
    bool inverted = false;
    std::string description;
    std::string notes;
    std::string accent;
    std::string badge;
    bool operator==(const Block&) const = default;
};

struct NativeArtifact {
    std::string target;
    std::string library;
    std::vector<std::string> archives;
    std::vector<std::string> linkArguments;
    bool operator==(const NativeArtifact&) const = default;
};

struct NativeModule {
    std::string libraryVersion;
    std::string bindingVersion;
    std::vector<NativeArtifact> artifacts;
    bool operator==(const NativeModule&) const = default;
};

struct Document {
    std::string id;
    std::vector<Block> blocks;
    SheetKind kind = SheetKind::Flow;
    std::string module;
    std::vector<std::string> imports;
    std::vector<std::string> importedModules;
    std::optional<NativeModule> native;
    bool generatedData = false;
    bool operator==(const Document&) const = default;
};

enum class ArgumentHints { Multiple, All, Off };

struct Project {
    std::string id;
    std::string name;
    std::vector<std::string> sheets;
    std::vector<std::string> imports;
    std::vector<std::string> assets;
    struct NativeVersion {
        std::string module;
        std::string libraryVersion;
        std::string bindingVersion;
        bool operator==(const NativeVersion&) const = default;
    };
    std::vector<NativeVersion> nativeVersions;
    std::vector<std::string> dataFiles;
    bool bundleAssets = false;
    struct BuildProfile {
        std::string name;
        std::vector<std::string> targets;
        bool runOnHost = true;
        int packChunkKiB = 256;
        bool encryptPack = false;
        struct MacBundle {
            bool enabled = false;
            bool universal = false;
            std::string identifier;
            std::string displayName;
            std::string version = "1.0.0";
            std::string minimumVersion = "14.4";
            std::string icon;
            bool operator==(const MacBundle&) const = default;
        } macBundle;
        bool operator==(const BuildProfile&) const = default;
    };
    std::vector<BuildProfile> buildProfiles;
    std::vector<std::string> uiFiles;
    ArgumentHints argumentHints = ArgumentHints::Multiple;
    struct ExplorerFolder {
        std::string category;
        std::string path;
        std::vector<std::string> files;
        bool operator==(const ExplorerFolder&) const = default;
    };
    std::vector<ExplorerFolder> explorerFolders;
    std::optional<GameWindowSettings> gameWindow;
    bool operator==(const Project&) const = default;
};

std::string_view typeName(Type type);
std::string_view typeName(const DeclaredType& type);
std::optional<Type> builtinType(std::string_view name);
std::string_view defaultValue(const DeclaredType& type);
std::string_view assignmentName(AssignmentOperation operation);
std::string_view comparisonName(Comparison comparison);
bool isEvent(const Block& block);
bool startsBranch(const Block& block);
bool isAction(const Block& block);
bool isNested(const Block& block);
std::optional<CollectionTypeName> collectionTypeName(std::string_view name);
std::optional<OutcomeTypeName> outcomeTypeName(std::string_view name);
std::string_view collectionName(CollectionKind kind);
std::string_view collectionOperationName(CollectionOperation operation);
bool supportsCollectionOperation(CollectionKind kind, CollectionOperation operation);
bool collectionUsesValue(CollectionOperation operation);
std::optional<SheetKind> sheetKind(std::string_view filename);
std::string_view sheetExtension(SheetKind kind);
bool canExport(const Block& block);
bool canDisable(const Block& block);
bool canInvert(const Block& block);
bool importsModule(const Document& document, std::string_view name);

enum class Placement { Before, After, Inside, InsideEnd };
std::expected<Document, std::string> insertBlock(Document document, Block block, bool condition,
                                                 std::string_view target, Placement placement);
std::expected<Document, std::string> moveBlock(const Document& document, std::string_view source,
                                               std::string_view target, Placement placement);
std::expected<void, std::string> validate(const Document& document);
std::expected<void, std::string> validate(const Project& project);
Block* findBlock(Document& document, std::string_view id);
const Block* findBlock(const Document& document, std::string_view id);

} // namespace flow
