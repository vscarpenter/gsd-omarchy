// gsd — an Eisenhower matrix for your tasks, kept on this machine.

#include <QCommandLineParser>
#include <QDesktopServices>
#include <QFileInfo>
#include <QKeyEvent>
#include <QDBusConnection>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QNetworkInformation>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <optional>

#include "applink.h"
#include "backend.h"
#include "background.h"
#include "cli.h"
#include "desktopnotifier.h"
#include "e2eekeystore.h"
#include "portalfilepicker.h"
#include "synccoordinator.h"
#include "systemdwaketimer.h"
#include "taskstore.h"
#include "theme.h"
#include "tokenstore.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    // `gsd remind` is what the timer runs with the app closed. Headless CLI
    // commands (`gsd list`, `gsd add`, `gsd status`, `gsd skill`, ...) also
    // run in the terminal with no window and need no display.
    const bool reminding = argc > 1 && qstrcmp(argv[1], "remind") == 0;
    const bool headlessCli = !reminding && Cli::isHeadlessCommand(argc, argv);
    // Asking for the version or the help is answered in the terminal, so
    // it needs no display either: a build machine has none.
    bool telling = false;
    for (int i = 1; i < argc && qstrcmp(argv[i], "--") != 0; ++i) {
        for (const char *word : {"--version", "-v", "--help", "-h", "--help-all"})
            telling = telling || qstrcmp(argv[i], word) == 0;
    }
    if (reminding || headlessCli || telling)
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setApplicationName("gsd");
    app.setApplicationVersion(QStringLiteral(GSD_VERSION));

    if (headlessCli)
        return Cli::run(QCoreApplication::arguments().mid(1));

    // Matches the window to gsd.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("gsd");
    app.setWindowIcon(QIcon::fromTheme("gsd", QIcon(":/gsd.svg")));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    QCommandLineParser arguments;
    arguments.setApplicationDescription("An Eisenhower matrix for your tasks, kept on this machine.");
    arguments.addHelpOption();
    arguments.addVersionOption();
    arguments.addOption({"data", "Keep the tasks in <file> instead of the usual place.", "file"});
    arguments.addOption({"select", "Open with the task of this <id> selected.", "id"});
    arguments.addOption({"due", "For `remind`: the <time> the timer was armed for, in milliseconds since 1970.", "time"});
    arguments.addPositionalArgument("backup", "A GSD backup to import; GSD asks before it changes anything.", "[backup]");
    arguments.addPositionalArgument("remind", "Show the reminders that are due and arm the next, with no window. The timer runs this.",
                                    "[remind]");
    arguments.addPositionalArgument("command", "Headless commands (need no display): status, list, show, add, complete, subtask, move, save, timer, today, delete, stats, export, skill, help.",
                                    "[command]");
    arguments.process(app);

    // The browser returning from a sign-in opens a gsd:// address, which
    // starts this program anew. The app that asked is the one with the
    // window, so the address is handed to it and this run ends. With no
    // window up there is no sign-in under way to finish, and the app opens
    // as usual.
    QStringList files = arguments.positionalArguments();
    if (!files.isEmpty() && files.constFirst() == QLatin1String("open"))
        files.removeFirst();
    if (!files.isEmpty() && files.constFirst().startsWith(QLatin1String("gsd://"))) {
        if (handUrlToRunningApp(files.constFirst()))
            return 0;
        files.clear();
    }

    // ~/.local/share/gsd/gsd.sqlite, unless told otherwise.
    const QString data = arguments.isSet("data")
                             ? arguments.value("data")
                             : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/gsd.sqlite";

    // What a run started on this one's behalf is told: the data file, when
    // it is not the usual one.
    const QStringList passedOn = arguments.isSet("data") ? QStringList{"--data", QFileInfo(data).absoluteFilePath()}
                                                         : QStringList();
    const QString program = QCoreApplication::applicationFilePath();

    if (reminding) {
        TaskStore store(data);
        if (!store.isOpen()) {
            qCritical("gsd: %s", qPrintable(store.error()));
            return 1;
        }
        DesktopNotifier notifier;
        SystemdWakeTimer::Tools tools;
        tools.atLogin = !arguments.isSet("data");
        SystemdWakeTimer wake(program, passedOn, tools);
        DBusAppLink link(program, passedOn);
        BackgroundReminders reminders(&store, &notifier, &wake, &link);
        QObject::connect(&reminders, &BackgroundReminders::finished, &app, &QCoreApplication::quit, Qt::QueuedConnection);
        std::optional<QDateTime> due;
        if (arguments.isSet("due"))
            due = QDateTime::fromMSecsSinceEpoch(arguments.value("due").toLongLong(), QTimeZone::UTC);
        QTimer::singleShot(0, &reminders, [&] { reminders.run(due); });
        return app.exec();
    }

    // Reminding with the app closed is for the tasks in the usual place.
    // A run on a file of the user's choosing, or one that only draws itself
    // for a look, arms nothing and answers to no name.
    const bool usual = !arguments.isSet("data") && !qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT");

    Theme theme;
    TaskStore store(data);
    PortalFilePicker picker;
    DesktopNotifier notifier;
    SystemdWakeTimer wake(program, passedOn);
    Backend backend(&store, &picker, &notifier, usual ? &wake : nullptr);
    // The sync is for the tasks in the usual place too: a file opened to
    // try things out never reaches the server. The sign-in is kept in the
    // desktop's keyring, and beside the tasks where there is none.
    KeyringTokenStore tokens(QFileInfo(data).absolutePath() + "/sync-token");
    KeyringE2eeKeyStore e2eeKeys(QFileInfo(data).absolutePath() + "/e2ee-dek");
    PolkitDeviceOwnerAuth deviceAuth;
    SyncCoordinator::Options syncing;
    syncing.tokens = usual ? &tokens : nullptr;
    syncing.e2eeKeys = usual ? &e2eeKeys : nullptr;
    syncing.deviceAuth = usual ? &deviceAuth : nullptr;
    syncing.openBrowser = [](const QUrl &page) { return QDesktopServices::openUrl(page); };
    // A run that only draws itself for a look shows the sync as a new
    // user sees it, with no keyring read, no browser and no server.
    MemoryTokenStore noTokens;
    MemoryE2eeKeyStore noE2eeKeys;
    if (qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT")) {
        syncing.tokens = &noTokens;
        syncing.e2eeKeys = &noE2eeKeys;
        syncing.deviceAuth = nullptr;
        syncing.baseUrl = QStringLiteral("http://127.0.0.1:1");
        syncing.openBrowser = [](const QUrl &) { return false; };
    }
    SyncCoordinator sync(&store, syncing);
    backend.setSyncing([&sync] { return sync.signedIn(); });
    QObject::connect(&sync, &SyncCoordinator::ranClean, &backend, &Backend::syncedClean);
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &sync,
                     [&sync](Qt::ApplicationState state) { sync.setActive(state == Qt::ApplicationActive); });
    // The system's word that the network is back is a moment to sync, and
    // so is waking from sleep. A system that has no such word to give
    // leaves the sync to its other moments.
    if (usual && QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::Reachability)) {
        // Only a network that was seen to be away has come back: the
        // first word after the start is not a return.
        QObject::connect(QNetworkInformation::instance(), &QNetworkInformation::reachabilityChanged, &sync,
                         [&sync, away = false](QNetworkInformation::Reachability reach) mutable {
                             using Reach = QNetworkInformation::Reachability;
                             if (reach == Reach::Online && away)
                                 sync.networkRegained();
                             if (reach != Reach::Unknown)
                                 away = reach != Reach::Online;
                         });
    }
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
                                         QStringLiteral("org.freedesktop.login1.Manager"),
                                         QStringLiteral("PrepareForSleep"), &sync, SLOT(sleeping(bool)));
    // A reminder shown while the app was closed hands its buttons over here
    // once the window is up.
    AppService service;
    QObject::connect(&service, &AppService::reminderChosen, &backend, &Backend::reminderChosen);
    QObject::connect(&service, &AppService::urlOpened, &sync, &SyncCoordinator::openUrl);
    if (usual)
        service.listen();
    if (arguments.isSet("select"))
        backend.select(arguments.value("select"));
    // A timer does not count the time the machine is asleep, so the login
    // service's word that it has woken is what gets a late reminder shown.
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
                                         QStringLiteral("org.freedesktop.login1.Manager"),
                                         QStringLiteral("PrepareForSleep"), &backend, SLOT(sleeping(bool)));

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("sync", &sync);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    // The window is up, so the question the import asks has somewhere to show.
    if (!files.isEmpty())
        backend.readBackup(QUrl::fromLocalFile(QFileInfo(files.constFirst()).absoluteFilePath()));
    // And the sign-in kept from last time has somewhere to say how it went.
    sync.setActive(app.applicationState() == Qt::ApplicationActive);
    sync.start();

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit. A key no Shortcut answers is
    // typed into the window instead, which reaches a dialog's fields and its
    // Escape.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                bool answered = false;
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") != 0
                        || !shortcut->property("enabled").toBool())
                        continue;
                    // A Shortcut names its key as one sequence or as several.
                    QStringList sequences{shortcut->property("sequence").toString()};
                    for (const QVariant &sequence : shortcut->property("sequences").toList())
                        sequences << sequence.toString();
                    const bool matches = std::any_of(sequences.cbegin(), sequences.cend(), [&](const QString &text) {
                        return !text.isEmpty() && QKeySequence(text) == key;
                    });
                    if (matches) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        answered = true;
                        break;
                    }
                }
                auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
                if (answered || !window || key.count() != 1)
                    return;
                const Qt::Key code = key[0].key();
                const Qt::KeyboardModifiers modifiers = key[0].keyboardModifiers();
                QString text;
                if (code >= Qt::Key_Space && code <= Qt::Key_AsciiTilde && !(modifiers & ~Qt::ShiftModifier))
                    text = modifiers & Qt::ShiftModifier ? QString(QChar(static_cast<char16_t>(code)))
                                                         : QString(QChar(static_cast<char16_t>(code))).toLower();
                QKeyEvent press(QEvent::KeyPress, code, modifiers, text);
                QKeyEvent release(QEvent::KeyRelease, code, modifiers, text);
                QCoreApplication::sendEvent(window, &press);
                QCoreApplication::sendEvent(window, &release);
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
