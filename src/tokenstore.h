#pragma once

#include <QString>
#include <QStringList>

// Where the sign-in is kept between runs. Reading and writing may take a
// while (the keyring may have to be unlocked), so these are called from
// the sync's own thread.
class TokenStore {
public:
    virtual ~TokenStore() = default;
    virtual QString load() = 0;
    virtual bool save(const QString &token) = 0;
    virtual void clear() = 0;
};

class MemoryTokenStore : public TokenStore {
public:
    QString load() override { return m_token; }
    bool save(const QString &token) override {
        m_token = token;
        return true;
    }
    void clear() override { m_token.clear(); }

private:
    QString m_token;
};

// The desktop's keyring, through `secret-tool`, which hands the token over
// on its standard input and never on a command line. On a desktop with no
// keyring to ask, the token is kept in a file only its owner can read.
class KeyringTokenStore : public TokenStore {
public:
    explicit KeyringTokenStore(const QString &fallbackFile, const QString &tool = QStringLiteral("secret-tool"));

    QString load() override;
    bool save(const QString &token) override;
    void clear() override;

private:
    bool run(const QStringList &arguments, const QByteArray &input, QByteArray *output) const;

    QString m_file;
    QString m_tool;
};
