#include "captureparser.h"

#include <QRegularExpression>
#include <QUrl>

QString CaptureParser::sanitizeUrl(const QString &candidate) {
    static const QString trailing = QStringLiteral(",;:.!?)");
    QString trimmed = candidate;
    while (!trimmed.isEmpty() && trailing.contains(trimmed.back()))
        trimmed.chop(1);
    if (trimmed.size() >= 2048)
        return {};
    const QUrl url(trimmed, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
        return {};
    if (!url.userInfo().isEmpty() || url.host().isEmpty())
        return {};
    return trimmed;
}

ParsedCapture CaptureParser::parse(const QString &input) {
    // A URL starts at a word boundary and stops at whitespace or a wrapping
    // delimiter, which stays in the title.
    static const QRegularExpression urlPattern(QStringLiteral("\\bhttps?://[^\\s<>\"'`{}|\\\\^]+"),
                                               QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression doubleBang(QStringLiteral("(?<=^|\\s)!!(?=\\s|$|#)"));
    static const QRegularExpression singleBang(QStringLiteral("(?<=^|\\s)!(?=\\s|$|#)"));
    static const QRegularExpression star(QStringLiteral("(?<=^|\\s)\\*(?=\\s|$|#)"));
    // The lead-in space is part of the match, so stripping a tag takes it
    // too. The name is unbounded so that an over-long tag still strips.
    static const QRegularExpression tagPattern(
        QStringLiteral("(^|\\s)#([\\p{L}\\p{M}\\p{N}_][\\p{L}\\p{M}\\p{N}_-]*)"));
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));

    ParsedCapture parsed;

    // Safe URLs leave the title; an unsafe one stays where it was typed.
    QString working;
    qsizetype from = 0;
    for (auto it = urlPattern.globalMatch(input); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        working += input.mid(from, match.capturedStart() - from);
        const QString safe = sanitizeUrl(match.captured());
        if (safe.isEmpty())
            working += match.captured();
        else if (!parsed.urls.contains(safe))
            parsed.urls << safe;
        from = match.capturedEnd();
    }
    working += input.mid(from);

    const bool both = doubleBang.match(working).hasMatch();
    working.replace(doubleBang, QStringLiteral(" "));
    parsed.urgent = both || singleBang.match(working).hasMatch();
    working.replace(singleBang, QStringLiteral(" "));
    parsed.important = both || star.match(working).hasMatch();
    working.replace(star, QStringLiteral(" "));

    for (auto it = tagPattern.globalMatch(working); it.hasNext();) {
        const QString tag = it.next().captured(2);
        // An over-long tag drops from the list; the cap of 20 truncates.
        if (tag.size() > 30)
            continue;
        const QString lowered = tag.toLower();
        if (!parsed.tags.contains(lowered) && parsed.tags.size() < 20)
            parsed.tags << lowered;
    }
    working.remove(tagPattern);

    parsed.title = working.replace(whitespace, QStringLiteral(" ")).trimmed();
    if (parsed.title.isEmpty() && !parsed.urls.isEmpty())
        parsed.title = QStringLiteral("Review link below");
    return parsed;
}
