#include "syncauth.h"

#include <QMutexLocker>
#include <QUrlQuery>

QString SyncSession::token() const {
    QMutexLocker lock(&m_mutex);
    return m_token;
}

QString SyncSession::ownerId() const {
    const std::optional<Jwt::Payload> payload = Jwt::decode(token());
    return payload ? payload->userId : QString();
}

void SyncSession::set(const QString &token) {
    QMutexLocker lock(&m_mutex);
    m_token = token;
    m_confirmed = false;
}

void SyncSession::confirm() {
    QMutexLocker lock(&m_mutex);
    m_confirmed = true;
}

QString SyncSession::syncOwner() const {
    QString token;
    {
        QMutexLocker lock(&m_mutex);
        if (!m_confirmed)
            return {};
        token = m_token;
    }
    const std::optional<Jwt::Payload> payload = Jwt::decode(token);
    return payload ? payload->userId : QString();
}

bool SyncSession::replaceIf(const QString &expected, const QString &next) {
    QMutexLocker lock(&m_mutex);
    if (m_token != expected)
        return false;
    m_token = next;
    if (next.isEmpty())
        m_confirmed = false;
    return true;
}

SyncAuth::SyncAuth(PocketBaseApi &api, TokenStore &tokens, SyncSession &session, std::function<QDateTime()> clock,
                   const QString &redirectUrl)
    : m_api(api), m_tokens(tokens), m_session(session), m_clock(std::move(clock)), m_redirectUrl(redirectUrl) {}

void SyncAuth::load() {
    const QString kept = m_tokens.load();
    if (Jwt::decode(kept))
        m_session.replaceIf(QString(), kept);
}

QUrl SyncAuth::begin(const QString &provider) {
    m_pending.reset();
    for (const OAuthProvider &offered : m_api.authMethods()) {
        if (offered.name != provider)
            continue;
        if (offered.authUrl.isEmpty() || offered.state.isEmpty())
            break;
        m_pending = Pending{offered.name, offered.state, offered.codeVerifier};
        // The server's address ends where the return address goes.
        return QUrl(offered.authUrl + QString::fromLatin1(QUrl::toPercentEncoding(m_redirectUrl)));
    }
    throw AuthError(QStringLiteral("Provider %1 not configured").arg(provider));
}

AuthResult SyncAuth::complete(const QUrl &callback) {
    if (!m_pending)
        throw AuthError(QStringLiteral("OAuth state mismatch"));
    const QUrlQuery query(callback);
    // A page that returns with another attempt's state, or none, did not
    // come from the sign-in this app started.
    if (query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded) != m_pending->state)
        throw AuthError(QStringLiteral("OAuth state mismatch"));
    const QString code = query.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
    if (code.isEmpty()) {
        m_pending.reset();
        throw AuthError(QStringLiteral("OAuth callback carried no code"));
    }
    const Pending attempt = *m_pending;
    const AuthResult result = m_api.authWithOAuth2(attempt.provider, code, attempt.codeVerifier, m_redirectUrl);
    m_pending.reset();
    const std::optional<Jwt::Payload> payload = Jwt::decode(result.token);
    if (!payload)
        throw AuthError(QStringLiteral("Token has no user id claim"));
    m_session.set(result.token);
    m_tokens.save(result.token);
    AuthResult confirmed = result;
    confirmed.userId = payload->userId;
    return confirmed;
}

void SyncAuth::ensureFreshToken() {
    const QString current = m_session.token();
    const std::optional<Jwt::Payload> payload = Jwt::decode(current);
    if (!payload || m_clock().secsTo(payload->expiresAt) > 7 * 24 * 3600)
        return;
    try {
        const QString refreshed = m_api.authRefresh().token;
        // The answer belongs to the token it was asked with.
        if (Jwt::decode(refreshed) && m_session.replaceIf(current, refreshed))
            m_tokens.save(refreshed);
    } catch (const Unauthorized &refused) {
        if (refused.endsSession() && m_session.replaceIf(current, QString()))
            m_tokens.clear();
    } catch (const SyncError &) {
        // The network, or the server having a bad day: the token stands.
    }
}

void SyncAuth::signOut() {
    m_pending.reset();
    m_session.set(QString());
    m_tokens.clear();
}
