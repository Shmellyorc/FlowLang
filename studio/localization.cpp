#include "studio/localization.h"

#include <QFile>
#include <QJsonDocument>
#include <QLocale>
#include <QRegularExpression>

static void initStudioResources()
{
    Q_INIT_RESOURCE(studio_ui);
}

namespace flow::studio {

void ensureStudioResources()
{
    static const bool initialized = [] { initStudioResources(); return true; }();
    (void)initialized;
}

QString studioLanguage(QString requested)
{
    if (requested == "system")
        requested = QLocale::system().name().section('_', 0, 0);
    if (requested == "fr" || requested == "es" || requested == "expanded")
        return requested;
    return QStringLiteral("en");
}

QString localizeDiagnostic(const QString& message)
{
    struct Template {
        QRegularExpression pattern;
        const char* text;
    };
    static const Template messages[] = {
        {QRegularExpression(QStringLiteral("^Unknown variable '(.+)'\\.$")), "Unknown variable ‘%1’."},
        {QRegularExpression(QStringLiteral("^Unknown scene '(.+)'\\.$")), "Unknown scene ‘%1’."},
        {QRegularExpression(QStringLiteral("^Expected ([0-9]+) arguments\\.$")), "Expected %1 arguments."},
        {QRegularExpression(QStringLiteral("^Argument ([0-9]+) requires (.+)\\.$")), "Argument %1 requires %2."},
        {QRegularExpression(QStringLiteral("^Missing required argument '(.+)'\\.$")), "Missing required argument ‘%1’."},
        {QRegularExpression(QStringLiteral("^Row ([0-9]+), (.+)\\. Fill in a translation with the same placeholders\\.$")),
            "Row %1, %2. Fill in a translation with the same placeholders."},
    };
    for (const auto& entry : messages) {
        const auto match = entry.pattern.match(message);
        if (!match.hasMatch())
            continue;
        auto translated = QCoreApplication::translate("CompilerDiagnostic", entry.text);
        if (translated == QString::fromUtf8(entry.text))
            return message;
        return match.lastCapturedIndex() == 1 ? translated.arg(match.captured(1)) :
            translated.arg(match.captured(1), match.captured(2));
    }
    return QCoreApplication::translate("CompilerDiagnostic", message.toUtf8().constData());
}

StudioTranslator::StudioTranslator(const QString& language, QObject* parent) : QTranslator(parent)
{
    const auto selected = studioLanguage(language);
    expanded_ = selected == "expanded";
    if (selected == "en" || expanded_)
        return;
    ensureStudioResources();
    QFile catalog(QStringLiteral(":/studio/%1.json").arg(selected));
    if (catalog.open(QIODevice::ReadOnly)) {
        const auto root = QJsonDocument::fromJson(catalog.readAll()).object();
        messages_ = root["messages"].toObject();
        contexts_ = root["contexts"].toObject();
    }
}

QString StudioTranslator::translate(const char* context, const char* sourceText, const char*, int n) const
{
    if (!sourceText || n >= 0)
        return {};
    const auto source = QString::fromUtf8(sourceText);
    if (expanded_ && !source.isEmpty()) {
        QString padding;
        for (QChar character : source)
            if (character.isLetter() && padding.size() < source.size() / 3)
                padding += QChar(0x00E9);
        return padding.isEmpty() ? source : QStringLiteral("⟦%1 %2⟧").arg(source, padding);
    }
    if (context && !contexts_.isEmpty()) {
        const auto localized = contexts_.value(QString::fromUtf8(context)).toObject().value(source).toString();
        if (!localized.isEmpty())
            return localized;
    }
    return messages_.value(source).toString();
}

bool StudioTranslator::isEmpty() const
{
    return !expanded_ && messages_.isEmpty() && contexts_.isEmpty();
}

} // namespace flow::studio
