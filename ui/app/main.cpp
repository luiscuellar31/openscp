// Application entry point: initialize Qt and show MainWindow.
#include "AppVersion.hpp"
#include "app/MainWindow.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/SingleInstance.hpp"
#include "logic/common/UiAlerts.hpp"
#if defined(OPENSCP_DEMO_MODE) && OPENSCP_DEMO_MODE
#include "logic/demo/DemoData.hpp"
#endif
#include "widgets/common/AppStyle.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QStandardPaths>
#include <QTranslator>

#include <csignal>

int main(int argc, char *argv[]) {
#ifndef Q_OS_WIN
    // Writing to a connection that the server has closed must fail, not end
    // the program. libcurl leaves this to us, and before 7.87 it does write to
    // one as it closes an FTPS session. A handler, unlike SIG_IGN, does not
    // pass on to the programs that OpenSCP opens.
    std::signal(SIGPIPE, [](int) {});
#endif
    QApplication app(argc, argv);
#if defined(OPENSCP_DEMO_MODE) && OPENSCP_DEMO_MODE
    QCoreApplication::setApplicationName("OpenSCP Demo");
#else
    QCoreApplication::setApplicationName("OpenSCP");
#endif
    QCoreApplication::setOrganizationName("OpenSCP");
#ifdef Q_OS_WIN
    // Settings, and the DPAPI-encrypted secrets, go to INI files under
    // %APPDATA%\OpenSCP, as Linux keeps them under ~/.config, instead of the
    // registry: they can be backed up, moved and inspected like any file.
    QSettings::setDefaultFormat(QSettings::IniFormat);
#endif

    QCoreApplication::setApplicationVersion(
        QStringLiteral(OPENSCP_APP_VERSION));

    // The colors, light or dark, stay the system's.
    QApplication::setStyle(openscpui::createAppStyle());

    // Load translation if available (supports resources and disk)
    openscpui::AppSettings settings;
    const QString languageCode =
        settings.value(openscpui::settingskeys::kUiLanguage, "en")
            .toString()
            .trimmed()
            .toLower();
    static QTranslator translator; // static so it lives until app.exec()
    const QString translationBaseName = QString("openscp_%1").arg(languageCode);
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString transDir1 = QDir(exeDir).filePath("translations");
    const QString transDir2 =
        QDir(QCoreApplication::applicationDirPath()).absolutePath();
    const QString resourceTranslationPath =
        ":/i18n/" + translationBaseName + ".qm";
    // English is the source language; its catalog holds only the forms that
    // depend on a count, such as "1 file" and "2 files".
    if (QFile::exists(resourceTranslationPath)
            ? translator.load(resourceTranslationPath)
            : (translator.load(translationBaseName, transDir1) ||
               translator.load(translationBaseName, transDir2))) {
        app.installTranslator(&translator);
    }
    static QTranslator qtTranslator;
    const QString qtBaseName = QString("qtbase_%1").arg(languageCode);
    const QString qtTransPath =
        QLibraryInfo::path(QLibraryInfo::TranslationsPath);
    if (qtTranslator.load(qtBaseName, qtTransPath) ||
        qtTranslator.load(QLocale(languageCode), QStringLiteral("qtbase"),
                          QStringLiteral("_"), qtTransPath)) {
        app.installTranslator(&qtTranslator);
    }

    // One OpenSCP per data folder, which holds the transfer queue: a second
    // launch brings the running window forward instead of opening another
    // one over the same queue.
    openscpui::SingleInstance instance(
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    switch (instance.start()) {
    case openscpui::SingleInstance::Role::Primary:
        break;
    case openscpui::SingleInstance::Role::Forwarded:
        return 0;
    case openscpui::SingleInstance::Role::Unreachable:
        UiAlerts::information(
            nullptr, QCoreApplication::applicationName(),
            QCoreApplication::translate(
                "MainWindow",
                "OpenSCP is already running, but it did not respond. Wait "
                "for it to finish starting or closing, then try again."));
        return 0;
    }

#if defined(OPENSCP_DEMO_MODE) && OPENSCP_DEMO_MODE
    openscpui::demo::seedSampleDataIfEmpty();
#endif

    MainWindow w;
    QObject::connect(
        &instance, &openscpui::SingleInstance::activationRequested, &w, [&w] {
            w.setWindowState((w.windowState() & ~Qt::WindowMinimized) |
                             Qt::WindowActive);
            w.show();
            w.raise();
            w.activateWindow();
        });
    w.show();
    return app.exec();
}
