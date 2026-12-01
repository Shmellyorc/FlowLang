#pragma once

#include "document/document.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>

namespace flow::storage {

inline constexpr int schemaVersion = 1;

struct ClipboardBlock {
    Block block;
    bool condition;
};

inline constexpr char clipboardMimeType[] = "application/x-flowlang-blocks";
QByteArray encodeClipboard(const std::vector<ClipboardBlock>& blocks);
std::expected<std::vector<ClipboardBlock>, QString> decodeClipboard(const QByteArray& data);

std::string newId();
QJsonObject encode(const Document& document);
QJsonObject encodeGameWindow(const GameWindowSettings& settings);
std::optional<GameWindowSettings> decodeGameWindow(const QJsonObject& object);
std::expected<Document, QString> decodeDocument(const QJsonObject& object);
std::expected<Document, QString> readDocument(const QString& path);
std::expected<Project, QString> readProject(const QString& path);
struct Sources {
    std::vector<Document> documents;
    QStringList paths;
    QStringList assets;
    QStringList testPaths;
};
using ReadSheet = std::function<std::expected<Document, QString>(const QString&)>;
std::expected<Sources, QString> loadSources(const QString& projectPath, const Project& project,
                                           const ReadSheet& read = readDocument, bool includeTests = false);
std::expected<void, QString> write(const QString& path, const Document& document);
std::expected<void, QString> write(const QString& path, const Project& project);
std::expected<void, QString> writeBytes(const QString& path, const QByteArray& data);

} // namespace flow::storage
