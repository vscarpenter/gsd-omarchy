// gsd — an Eisenhower matrix for your tasks, kept on this machine.

#include <QCommandLineParser>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <algorithm>

#include "backend.h"
#include "portalfilepicker.h"
#include "taskstore.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("gsd");
    app.setApplicationVersion("0.1.0");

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
    arguments.addPositionalArgument("backup", "A GSD backup to import; GSD asks before it changes anything.", "[backup]");
    arguments.process(app);

    // ~/.local/share/gsd/gsd.sqlite, unless told otherwise.
    const QString data = arguments.isSet("data")
                             ? arguments.value("data")
                             : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/gsd.sqlite";

    Theme theme;
    TaskStore store(data);
    PortalFilePicker picker;
    Backend backend(&store, &picker);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    // The window is up, so the question the import asks has somewhere to show.
    if (!arguments.positionalArguments().isEmpty())
        backend.readBackup(QUrl::fromLocalFile(QFileInfo(arguments.positionalArguments().constFirst()).absoluteFilePath()));

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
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
                        break;
                    }
                }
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
