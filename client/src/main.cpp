#include "EncoderPipeline.h"
#include "Log.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>

#include <cstdio>

Q_LOGGING_CATEGORY(lcCast, "kchromecast")

int main(int argc, char *argv[])
{
    if (argc >= 3 && qstrcmp(argv[1], "--encode-test") == 0) {
        QCoreApplication app(argc, argv);
        QString error;
        if (!EncoderPipeline::writeTestFile(QString::fromLocal8Bit(argv[2]), &error)) {
            fprintf(stderr, "%s\n", qPrintable(error));
            return 1;
        }
        return 0;
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("kchromecast"));
    app.setOrganizationName(QStringLiteral("kchromecast"));
    app.setApplicationDisplayName(QObject::tr("KChromecast"));
    app.setWindowIcon(QIcon(QStringLiteral(":/kchromecast/icons/kchromecast.png")));

    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE"))
        QQuickStyle::setStyle(QStringLiteral("org.kde.desktop"));

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] {
        QCoreApplication::exit(1);
    }, Qt::QueuedConnection);
    engine.loadFromModule("KChromecast", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;

    return app.exec();
}
