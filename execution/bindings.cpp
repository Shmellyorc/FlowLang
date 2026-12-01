#include "execution/bindings.h"
#include "execution/publish.h"
#include "document/storage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>
#include <limits>
#include <utility>

namespace flow::bindings {
namespace {

bool identifier(const QString& name)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return pattern.match(name).hasMatch() && name != "true" && name != "false" && name != "self" &&
        !builtinType(name.toStdString());
}

std::expected<QByteArray, QString> clang(const QStringList& args)
{
    const auto driver = publishing::compilerDriver();
    if (driver.isEmpty())
        return std::unexpected(QStringLiteral("The Studio Clang driver is unavailable."));
    QProcess process;
    process.start(driver, args);
    if (!process.waitForStarted(5000))
        return std::unexpected(process.errorString());
    if (!process.waitForFinished(45000))
        return std::unexpected(QStringLiteral("Clang did not finish."));
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode())
        return std::unexpected(QString::fromUtf8(process.readAllStandardError()).trimmed());
    return process.readAllStandardOutput();
}

struct Scalar {
    DeclaredType type;
    QString bridge;
    QString field;
};

std::optional<Scalar> scalar(QString name)
{
    name = name.simplified();
    if (name == "const char *" || name == "char const *") return Scalar{Type::String, "const char *", {}};
    if (name == "void") return Scalar{Type::Void, "void", {}};
    if (name == "bool" || name == "_Bool") return Scalar{Type::Boolean, "int32_t", {}};
    if (name == "float") return Scalar{Type::F32, "float", "float"};
    if (name == "double") return Scalar{Type::F64, "double", "double"};
    if (name == "signed char" || name == "int8_t") return Scalar{Type::I8, "int32_t", "int8_t"};
    if (name == "unsigned char" || name == "uint8_t") return Scalar{Type::U8, "int32_t", "uint8_t"};
    if (name == "short" || name == "short int" || name == "int16_t") return Scalar{Type::I16, "int32_t", "int16_t"};
    if (name == "unsigned short" || name == "unsigned short int" || name == "uint16_t") return Scalar{Type::U16, "int32_t", "uint16_t"};
    if (name == "int" || name == "signed int" || name == "int32_t") return Scalar{Type::I32, "int32_t", "int32_t"};
    if (name == "unsigned int" || name == "uint32_t") return Scalar{Type::U32, "uint32_t", "uint32_t"};
    if (name == "long long" || name == "long long int" || name == "int64_t") return Scalar{Type::Integer, "int64_t", "int64_t"};
    if (name == "unsigned long long" || name == "unsigned long long int" || name == "uint64_t") return Scalar{Type::U64, "uint64_t", "uint64_t"};
    return std::nullopt;
}

QString spelling(const QJsonObject& object)
{
    return object["type"].toObject()["qualType"].toString();
}

QString canonical(QString cType, const QHash<QString, QString>& aliases)
{
    cType = cType.simplified();
    QSet<QString> seen;
    while (!scalar(cType) && aliases.contains(cType) && !seen.contains(cType)) {
        seen.insert(cType);
        cType = aliases.value(cType);
    }
    return cType;
}

struct Mapped {
    DeclaredType type;
    QString bridge;
    const Record* record = nullptr;
};

std::optional<Mapped> mapped(const Header& header, const QString& key, bool result)
{
    if (auto type = scalar(key)) {
        if ((result && type->type == DeclaredType{Type::String}) || (!result && type->type == DeclaredType{Type::Void}))
            return std::nullopt;
        return Mapped{std::move(type->type), std::move(type->bridge)};
    }
    const auto type = std::ranges::find(header.types, key, &TypeEntry::cName);
    if (type == header.types.end())
        return std::nullopt;
    const auto* record = std::get_if<Record>(&type->declaration);
    return Mapped{type->name.toStdString(), record ? "_Flow_" + type->name : "int32_t", record};
}

} // namespace

std::expected<Header, QString> scan(const QString& path, const QStringList& arguments)
{
    const QString identity = QFileInfo(path).canonicalFilePath();
    if (identity.isEmpty())
        return std::unexpected(QStringLiteral("Choose an existing C header."));
    auto result = clang(QStringList{"-x", "c", "-Xclang", "-ast-dump=json", "-fsyntax-only"} + arguments + QStringList{identity});
    if (!result)
        return std::unexpected(result.error());
    QJsonParseError error;
    const auto ast = QJsonDocument::fromJson(*result, &error).object()["inner"].toArray();
    if (error.error != QJsonParseError::NoError || ast.isEmpty())
        return std::unexpected(QStringLiteral("Clang returned an invalid declaration preview."));
    Header preview{identity, arguments};
    std::vector<QJsonObject> declarations;
    QHash<QString, QString> aliases;
    for (const auto& node : ast) {
        const auto item = node.toObject();
        const auto loc = item["loc"].toObject();
        if (item["kind"] == "TypedefDecl")
            aliases.insert(item["name"].toString(), spelling(item));
        if (!loc.isEmpty() && !loc.contains("includedFrom") &&
            (!loc.contains("file") || QFileInfo(loc["file"].toString()).canonicalFilePath() == identity))
            declarations.push_back(item);
    }
    QSet<QString> names;
    for (const auto& item : declarations) {
        const auto name = item["name"].toString();
        if (!identifier(name) || names.contains(name))
            continue;
        if (item["kind"] == "RecordDecl" && item["tagUsed"] == "struct" && item["completeDefinition"].toBool()) {
            Record record{name.toStdString(), true, {}};
            std::vector<QString> abi;
            QSet<QString> fields;
            for (const auto& node : item["inner"].toArray()) {
                const auto field = node.toObject();
                const auto member = field["name"].toString();
                const auto type = scalar(canonical(spelling(field), aliases));
                if (field["kind"] != "FieldDecl" || field["isBitfield"].toBool() ||
                    !identifier(member) || fields.contains(member) || !type || type->field.isEmpty()) {
                    abi.clear();
                    break;
                }
                fields.insert(member);
                record.fields.push_back({member.toStdString(), type->type});
                abi.push_back(type->field);
            }
            if (!abi.empty()) {
                preview.types.push_back({"struct " + name, name, std::move(record), std::move(abi)});
                names.insert(name);
            }
        } else if (item["kind"] == "EnumDecl") {
            Enum kind{name.toStdString(), {}};
            std::int64_t next = 0;
            QSet<qint64> values;
            for (const auto& node : item["inner"].toArray()) {
                const auto field = node.toObject();
                const auto member = field["name"].toString();
                const auto children = field["inner"].toArray();
                bool ok = children.isEmpty();
                if (!ok)
                    next = children.first().toObject()["value"].toString().toLongLong(&ok);
                if (!ok || !identifier(member) || !std::in_range<std::int32_t>(next) || values.contains(next)) {
                    kind.members.clear();
                    break;
                }
                values.insert(next);
                kind.members.push_back(member.toStdString());
                kind.values.push_back(next++);
            }
            if (!kind.members.empty()) {
                preview.types.push_back({"enum " + name, name, std::move(kind), {}});
                names.insert(name);
            }
        }
    }
    for (const auto& item : declarations) {
        const auto name = item["name"].toString();
        if (item["kind"] != "FunctionDecl" || !identifier(name) || names.contains(name) || item["isImplicit"].toBool())
            continue;
        names.insert(name);
        const auto signature = spelling(item);
        const auto left = signature.indexOf('(');
        if (left < 0)
            continue;
        FunctionEntry function{name, signature, canonical(signature.left(left), aliases)};
        function.supported = !item["variadic"].toBool() && !signature.contains("...") &&
            bool(mapped(preview, function.result, true));
        for (const auto& node : item["inner"].toArray()) {
            const auto param = node.toObject();
            if (param["kind"] != "ParmVarDecl")
                continue;
            const auto name = param["name"].toString();
            const auto type = canonical(spelling(param), aliases);
            function.argumentTypes.push_back(type);
            function.argumentNames.push_back(identifier(name) ? name : "argument" + QString::number(function.argumentNames.size() + 1));
            function.supported = function.supported && bool(mapped(preview, type, false));
        }
        preview.functions.push_back(std::move(function));
    }
    return preview;
}

std::expected<QString, QString> build(const Header& header, const QString& name, const QString& version,
    const QString& sourceArchive, const QString& projectFolder, std::span<const std::size_t> selected,
    const QStringList& linkArguments)
{
    if (!identifier(name) || version.trimmed().isEmpty() || selected.empty() || !QFileInfo(sourceArchive).isFile())
        return std::unexpected(QStringLiteral("Enter a module name and version, choose a static library, and select at least one function."));
    const auto* target = hostPublishTarget();
    if (!target)
        return std::unexpected(QStringLiteral("The host platform has no publishing target."));
    QDir root(projectFolder);
    const auto destination = root.filePath("dependencies/" + name);
    if (QFileInfo::exists(destination) || !root.mkpath("dependencies"))
        return std::unexpected(QStringLiteral("Cannot create %1. Choose a new module name.").arg(destination));
    QTemporaryDir staging(root.filePath("dependencies/.binding-XXXXXX"));
    if (!staging.isValid())
        return std::unexpected(staging.errorString());
    const auto archive = "library-" + QFileInfo(sourceArchive).fileName();
    if (!QFile::copy(sourceArchive, staging.filePath(archive)))
        return std::unexpected(QStringLiteral("Could not copy %1.").arg(sourceArchive));
    const QString runtime = target->platform == Platform::Windows ? "adapter.dll" :
        target->platform == Platform::macOS ? "libadapter.dylib" : "libadapter.so";
    const QString object = target->platform == Platform::Windows ? "adapter.obj" : "adapter.o";
    Document document{storage::newId(), {}, SheetKind::Module, name.toStdString()};
    NativeArtifact artifact{std::string(target->id), runtime.toStdString(), {object.toStdString(), archive.toStdString()}};
    for (const auto& argument : linkArguments)
        artifact.linkArguments.push_back(argument.toStdString());
    document.native.emplace(version.toStdString(), "1", std::vector{std::move(artifact)});

    QString headerPath = QDir::fromNativeSeparators(header.path);
    if (headerPath.contains('"') || headerPath.contains('\n') || headerPath.contains('\r'))
        return std::unexpected(QStringLiteral("Use a header path without quotes or newlines."));
    QString source = "#include <stdint.h>\n#include \"" + headerPath + "\"\n"
        "#ifdef _WIN32\n#define FLOW_EXPORT __declspec(dllexport)\n#else\n"
        "#define FLOW_EXPORT __attribute__((visibility(\"default\")))\n#endif\n\n";
    QSet<QString> used;
    for (const auto index : selected) {
        if (index >= header.functions.size() || !header.functions[index].supported)
            return std::unexpected(QStringLiteral("Choose an importable function from the preview."));
        const auto& function = header.functions[index];
        used.insert(function.result);
        for (const auto& type : function.argumentTypes)
            used.insert(type);
    }
    for (const auto& type : header.types) {
        if (!used.contains(type.cName))
            continue;
        if (const auto* record = std::get_if<Record>(&type.declaration)) {
            source += "typedef struct {\n";
            for (std::size_t i = 0; i < type.fieldTypes.size(); ++i)
                source += "    " + type.fieldTypes[i] + ' ' + QString::fromStdString(record->fields[i].name) + ";\n";
            source += "} _Flow_" + type.name + ";\n\n";
        }
        document.blocks.push_back({storage::newId(), type.declaration, {}, {}, true});
    }
    QSet<std::size_t> seen;
    for (const auto index : selected) {
        if (seen.contains(index))
            continue;
        seen.insert(index);
        const auto& function = header.functions[index];
        const auto result = *mapped(header, function.result, true);
        const auto symbol = "flow_native_" + name + '_' + function.name;
        Routine routine{function.name.toStdString(), {}, result.type, {}};
        routine.nativeCategory = "Functions";
        routine.nativeSymbol = symbol.toStdString();
        QStringList parameters;
        QStringList call;
        QString setup;
        if (result.record)
            parameters.push_back(result.bridge + " *output");
        for (std::size_t i = 0; i < function.argumentTypes.size(); ++i) {
            const auto& cType = function.argumentTypes[i];
            const auto type = *mapped(header, cType, false);
            const auto arg = "arg" + QString::number(i + 1);
            parameters.push_back(type.bridge + (type.record ? " const *" : " ") + arg);
            routine.parameters.push_back({function.argumentNames[i].toStdString(), type.type});
            if (type.record) {
                QStringList fields;
                for (const auto& field : type.record->fields)
                    fields.push_back(arg + "->" + QString::fromStdString(field.name));
                setup += "    " + cType + " native" + arg + " = {" + fields.join(", ") + "};\n";
                call.push_back("native" + arg);
            } else {
                call.push_back("(" + cType + ")" + arg);
            }
        }
        const auto invoke = function.name + "(" + call.join(", ") + ")";
        source += "FLOW_EXPORT " + (result.record ? QStringLiteral("void") : result.bridge) + ' ' + symbol +
            '(' + (parameters.isEmpty() ? QStringLiteral("void") : parameters.join(", ")) + ")\n{\n" + setup;
        if (result.record) {
            source += "    " + function.result + " value = " + invoke + ";\n";
            QStringList fields;
            for (const auto& field : result.record->fields)
                fields.push_back("value." + QString::fromStdString(field.name));
            source += "    *output = (" + result.bridge + "){" + fields.join(", ") + "};\n";
        } else {
            source += "    " + (result.type == DeclaredType{Type::Void} ? QString{} : "return (" + result.bridge + ")") +
                invoke + ";\n";
        }
        source += "}\n\n";
        document.blocks.push_back({storage::newId(), std::move(routine), {}, {}, true});
    }
    const auto adapter = staging.filePath("adapter.c");
    if (const auto result = storage::writeBytes(adapter, source.toUtf8()); !result)
        return std::unexpected(result.error());
    const auto triple = "--target=" + QString::fromUtf8(target->triple);
    auto compileArguments = QStringList{triple, "-std=c11", "-O2", "-c", adapter, "-o", staging.filePath(object)} + header.arguments;
    if (target->platform != Platform::Windows)
        compileArguments.push_back("-fPIC");
    if (const auto result = clang(compileArguments); !result)
        return std::unexpected(result.error());
    auto link = QStringList{triple, target->platform == Platform::macOS ? "-dynamiclib" : "-shared", staging.filePath(object),
        staging.filePath(archive), "-o", staging.filePath(runtime)} + linkArguments;
    if (target->platform != Platform::macOS)
        link.push_back("-fuse-ld=lld");
    if (const auto result = clang(link); !result)
        return std::unexpected(result.error());
    const auto moduleFile = name + ".module";
    if (const auto result = storage::write(staging.filePath(moduleFile), document); !result)
        return std::unexpected(result.error());
    if (!QDir().rename(staging.path(), destination))
        return std::unexpected(QStringLiteral("Could not install %1.").arg(destination));
    staging.setAutoRemove(false);
    return QDir(destination).filePath(moduleFile);
}

} // namespace flow::bindings
