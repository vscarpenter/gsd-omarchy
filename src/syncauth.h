#pragma once

#include "pocketbase.h"
#include "tokenstore.h"

#include <QMutex>
#include <QUrl>
#include <functional>

// The sign-in as the running app holds it. The window's thread reads it
// and ends it; the sync's thread reads it before every write. A token
// that does not say whose it is counts as none.
class SyncSession {
public:
    QString token() const;
    QString ownerId() const;
    void set(const QString &token);
    // Sets the token only while the one held is still `expected`: an answer
    // that comes late must not undo a sign-out, or a sign-in since.
    bool replaceIf(const QString &expected, const QString &next);
    // A sign-in syncs only once the app has settled whose tasks are on
    // this device: until then the sync has no account to run for.
    void confirm();
    QString syncOwner() const;

private:
    mutable QMutex m_mutex;
    QString m_token;
    bool m_confirmed = false;
};

struct AuthError : SyncError {
    using SyncError::SyncError;
};

// Signing in through the browser: the server names where to send the
// person and what to check on the way back, the browser returns to the
// app with a code, and the server trades the code for a token.
class SyncAuth {
public:
    SyncAuth(PocketBaseApi &api, TokenStore &tokens, SyncSession &session, std::function<QDateTime()> clock,
             const QString &redirectUrl = QStringLiteral("https://api.vinny.io/ios-oauth-redirect/"));

    // The sign-in kept from the last run, if any.
    void load();
    // The page to open in the browser for this provider.
    QUrl begin(const QString &provider);
    void cancel() { m_pending.reset(); }
    bool pending() const { return m_pending.has_value(); }
    // The address the browser came back to, of the form
    // gsd://oauth-callback?code=…&state=…
    AuthResult complete(const QUrl &callback);
    // A token with a week or less to go is traded for a new one. Only the
    // server refusing the token ends the session; a network that is down
    // leaves the token, which is still good.
    void ensureFreshToken();
    void signOut();

private:
    struct Pending {
        QString provider;
        QString state;
        QString codeVerifier;
    };

    PocketBaseApi &m_api;
    TokenStore &m_tokens;
    SyncSession &m_session;
    std::function<QDateTime()> m_clock;
    QString m_redirectUrl;
    std::optional<Pending> m_pending;
};
