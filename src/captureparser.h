#pragma once

#include <QString>
#include <QStringList>

// The capture bar's shorthand: "!! ship the deck #work" is an urgent and
// important task titled "ship the deck", tagged work. The behavior is pinned
// by the corpus every GSD client runs
// (tests/fixtures/cross-platform/capture-parser-corpus.json); where a comment
// here and the corpus disagree, the corpus is right.
struct ParsedCapture {
    QString title;
    bool urgent = false;
    bool important = false;
    QStringList tags;
    QStringList urls;
};

namespace CaptureParser {
ParsedCapture parse(const QString &input);
// The URL with trailing sentence punctuation removed when it is safe to
// open: http or https, a host, no embedded credentials, under 2048
// characters. An empty string otherwise.
QString sanitizeUrl(const QString &candidate);
} // namespace CaptureParser
