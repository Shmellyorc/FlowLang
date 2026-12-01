#pragma once

#include "document/document.h"

#include <QString>
#include <QStringList>

namespace flow::data {

enum class Kind { Table, Presets, Weighted, Curve, Grid, Strings, Graph, Atlas, Animation, Tilemap, RoomObjects, NinePatch };

struct Column {
    QString name;
    QString type;
};

enum class LayerRole { Ground, Decoration, Collision };
struct TileLayer {
    QString name;
    LayerRole role = LayerRole::Ground;
    bool operator==(const TileLayer&) const = default;
};

struct TileProjection {
    bool isometric = false;
    int width = 32;
    int height = 32;
    QString room;
    QString objects;
    bool operator==(const TileProjection&) const = default;
};

struct Table {
    QString name;
    QString rowType;
    QString key;
    Kind kind = Kind::Table;
    std::vector<Column> columns;
    std::vector<QStringList> rows;
    TileProjection projection;
    std::vector<TileLayer> layers;
    QString fallbackLocale;
};

struct File {
    QString id;
    QString name;
    std::vector<Table> tables;
};

QString kindName(Kind kind);
QStringList inputChoices(const QString& type);
QStringList translationLocales(const Table& table);
QString translatedText(const Table& table, const QString& key, const QString& locale);
QString layerRoleName(LayerRole role);
std::vector<TileLayer> effectiveLayers(const Table& table);
const Table* roomObjects(const File& file, const Table& map);
std::expected<void, QString> validateRooms(const File& file, const QStringList& scenes);
std::expected<File, QString> read(const QString& path);
std::expected<void, QString> write(const QString& path, const File& file);
std::expected<Document, QString> compile(const File& file, const QString& projectFolder = {});
std::expected<void, QString> changeKey(File& file, std::size_t table, std::size_t row, const QString& key);

} // namespace flow::data
