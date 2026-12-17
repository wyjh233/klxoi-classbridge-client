#pragma once
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>

struct ParsedLaunchUrl {
    bool valid = false;
    QString ticket;
    QString courseId;
    QString title;
    QString rawUrl;
};

inline QString expectedLaunchScheme(bool teacher) {
    return teacher ? QStringLiteral("klxoi-teacher") : QStringLiteral("klxoi-student");
}

inline ParsedLaunchUrl parseLaunchUrl(const QString& raw, bool teacher) {
    ParsedLaunchUrl out;
    const auto trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return out;
    const QUrl url(trimmed);
    if (!url.isValid() || url.scheme().compare(expectedLaunchScheme(teacher), Qt::CaseInsensitive) != 0) {
        return out;
    }
    const QUrlQuery query(url);
    out.ticket = query.queryItemValue(QStringLiteral("ticket"), QUrl::FullyDecoded).trimmed();
    out.courseId = query.queryItemValue(QStringLiteral("course"), QUrl::FullyDecoded).trimmed();
    out.title = query.queryItemValue(QStringLiteral("title"), QUrl::FullyDecoded).trimmed();
    out.rawUrl = trimmed;
    out.valid = !out.ticket.isEmpty() && !out.courseId.isEmpty();
    return out;
}

inline QString findLaunchUrlInArgs(const QStringList& args, bool teacher) {
    const auto prefix = expectedLaunchScheme(teacher) + QStringLiteral("://");
    for (int i = 1; i < args.size(); ++i) {
        const auto arg = args[i].trimmed();
        if (arg.startsWith(prefix, Qt::CaseInsensitive)) {
            return arg;
        }
    }
    return {};
}
