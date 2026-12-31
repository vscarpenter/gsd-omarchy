#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <functional>
#include <optional>

class TaskStore;

// One event of a server-sent stream.
struct SseEvent {
    QString id;
    QString event;
    QString data;
};

// Reads a stream a line at a time. A line is `id:`, `event:` or `data:`,
// with or without a space after the colon; a line that starts with a colon
// is the server keeping the stream alive; an empty line ends an event; and
// several `data:` lines are one text, a line each.
class SseParser {
public:
    std::optional<SseEvent> feedLine(const QString &line);
    // The id the server gave this stream, from its first event.
    static QString clientId(const SseEvent &event);

private:
    SseEvent m_event;
    QStringList m_data;
    bool m_any = false;
};

// What becomes of a task event from the stream.
enum class RealtimeDecision { Upsert, Delete, Drop };

// The rules. A record that names another owner is dropped. A create or
// an update this device wrote itself is an echo, and one for a task whose
// delete waits here would bring it back, so both are dropped. A delete
// carries the id of the last device to write the task, which says nothing,
// so it is held off by any change that waits for the task instead.
RealtimeDecision decideRealtime(const QString &action, const QJsonObject &record, const QString &ownUserId,
                                const QString &ownDeviceId, const QSet<QString> &pendingDeleteTaskIds,
                                const QSet<QString> &queuedTaskIds);

// Decides one event and applies it to the store, as a pull would have: a
// task that is archived or deleted here returns only for a strictly newer
// edit, and the newer write wins. Returns the id of the task it changed,
// or nothing. Called on the store's thread, so nothing can come between
// its reads and its write.
QString applyRealtimeEvent(TaskStore &store, const QString &action, const QJsonObject &record,
                           const QString &ownUserId, const QDateTime &now);

// The server's stream of changes to tasks: opened with no sign-in, then
// subscribed to `tasks` with the token once the server has named the
// stream. It never blocks, so it lives on the window's thread. It says
// when the stream ends and does not open another: when to try again is
// its owner's to decide.
class RealtimeClient : public QObject {
    Q_OBJECT

public:
    RealtimeClient(const QString &baseUrl, std::function<QString()> token, QObject *parent = nullptr);
    ~RealtimeClient() override;

    void start();
    void stop();
    void setCollection(const QString &collection) { m_collection = collection; }
    QString collection() const { return m_collection; }
    // A stream is open or being opened.
    bool running() const { return m_stream != nullptr; }
    bool isSubscribed() const { return m_subscribed; }

signals:
    // The stream is up and will say what changes from here on.
    void subscribed();
    void taskEvent(const QString &action, const QJsonObject &record);
    // The stream ended or could not be opened. `wasSubscribed` says
    // whether it had been up.
    void ended(bool wasSubscribed);

private:
    void read();
    void handle(const SseEvent &event);
    void fail();

    QString m_baseUrl;
    QString m_collection = QStringLiteral("tasks");
    std::function<QString()> m_token;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_stream;
    QPointer<QNetworkReply> m_subscribe;
    SseParser m_parser;
    QByteArray m_buffer;
    bool m_subscribed = false;
};
