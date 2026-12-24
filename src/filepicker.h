#pragma once

#include <QObject>
#include <QUrl>

// The open and save dialogs, behind an interface so that tests can answer
// for the user. The real one is PortalFilePicker.
class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void openBackup() = 0;
    virtual void saveBackup(const QUrl &suggestedUrl) = 0;

signals:
    void openSelected(const QUrl &url);
    void saveSelected(const QUrl &url);
    void failed(const QString &message);
};
