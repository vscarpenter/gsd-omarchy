#pragma once

// The xdg-desktop-portal file chooser, over D-Bus. Adapted from Omacut's
// src/portalfilepicker.{h,cpp} (https://github.com/omacom/omacut), MIT,
// Copyright (c) 2026 David Heinemeier Hansson; see THIRD_PARTY_NOTICES.md.
// The request handling is Omacut's: it survives a portal that stops
// answering or is replaced while the dialog is up. What it asks for is
// GSD's: a backup file to open, or a name to save one under.

#include <QVariantMap>

#include "filepicker.h"

class QDBusPendingCallWatcher;

class PortalFilePicker : public FilePicker {
    Q_OBJECT

public:
    explicit PortalFilePicker(QObject *parent = nullptr);
    ~PortalFilePicker() override;

    void openBackup() override;
    void saveBackup(const QUrl &suggestedUrl) override;

private slots:
    void handleResponse(uint response, const QVariantMap &results);

private:
    enum class Action {
        None,
        Open,
        Save
    };

    void requestFile(const QString &method, const QString &title,
                     QVariantMap options, Action action);
    bool connectToRequestPath(const QString &path);
    void clearPending();
    // Best-effort Close of the pending portal request, if there is one.
    void closePendingRequest();

    QString m_pendingPath;
    Action m_pendingAction = Action::None;
    // Bumped per request, so a late reply for a replaced request is ignored.
    int m_pendingGeneration = 0;
    QDBusPendingCallWatcher *m_pendingWatcher = nullptr;
};
