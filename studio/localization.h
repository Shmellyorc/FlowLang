#pragma once

#include <QCoreApplication>
#include <QJsonObject>
#include <QTranslator>

namespace flow::studio {

void ensureStudioResources();
QString studioLanguage(QString requested);
QString localizeDiagnostic(const QString& message);

// Keep this translator alive while the Studio window exists.
class StudioTranslator final : public QTranslator {
public:
    explicit StudioTranslator(const QString& language, QObject* parent = nullptr);
    QString translate(const char* context, const char* sourceText, const char* disambiguation = nullptr,
                      int n = -1) const override;
    bool isEmpty() const override;

private:
    bool expanded_ = false;
    QJsonObject messages_;
    QJsonObject contexts_;
};

} // namespace flow::studio
