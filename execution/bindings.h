#pragma once

#include "document/document.h"

#include <QStringList>
#include <span>

namespace flow::bindings {

struct TypeEntry {
    QString cName;
    QString name;
    BlockContent declaration;
    std::vector<QString> fieldTypes;
};

struct FunctionEntry {
    QString name;
    QString signature;
    QString result;
    std::vector<QString> argumentTypes;
    std::vector<QString> argumentNames;
    bool supported = false;
};

struct Header {
    QString path;
    QStringList arguments;
    std::vector<TypeEntry> types;
    std::vector<FunctionEntry> functions;
};

std::expected<Header, QString> scan(const QString& header, const QStringList& arguments = {});
std::expected<QString, QString> build(const Header& header, const QString& module, const QString& version,
    const QString& archive, const QString& projectFolder, std::span<const std::size_t> functions,
    const QStringList& linkArguments = {});

} // namespace flow::bindings
