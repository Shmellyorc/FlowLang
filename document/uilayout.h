#pragma once

#include "document/document.h"

#include <QJsonObject>
#include <QSet>
#include <QStringList>

namespace flow::data { struct File; }

namespace flow::ui {

struct Input {
    QString name;
    QString type;
    QJsonValue defaultValue{QJsonValue::Undefined};
    QJsonValue previewValue{QJsonValue::Undefined};
    QString previewTranslation;
};

struct Node {
    QString id;
    QString kind;
    QString caption;
    QString tooltip;
    QString style;
    QString enabledFrom;
    QString styleFrom;
    QString alignment = QStringLiteral("stretch");
    QString component;
    QString previewComponent;
    int previewCount = 3;
    QJsonObject arguments;
    bool enabled = true;
    double width = 0;
    double height = 0;
    double padding = 0;
    double gap = 0;
    int columns = 1;
    std::vector<Node> children;
};

struct Template {
    QString name;
    bool component = false;
    std::vector<Input> inputs;
    Node root;
};

struct File {
    QString id;
    QString module;
    std::vector<Template> templates;
};

QStringList widgetKinds();
QSet<QString> skinStyles(const data::File& file);
bool container(const QString& kind);
Node widget(const QString& kind, const QString& id);
File example(const QString& id, const QString& module);
std::expected<File, QString> read(const QString& path);
std::expected<void, QString> write(const QString& path, const File& file);
std::expected<Document, QString> compile(const File& file, const QSet<QString>& styles = {});
QString previewText(QString text, const QJsonObject& values);

} // namespace flow::ui
