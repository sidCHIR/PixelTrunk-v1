#include "platform/diagnostics_log.hpp"
#include "pixeltrunk_version.h"
#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"
#include "ui/main_window.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include "core/online_drive.hpp"
#include <QCommandLineOption>
#include <QImageReader>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <QCommandLineParser>
#include <QStyleFactory>

int main(int argc, char* argv[]) {
    // 1. Harden Win32 DLL search order BEFORE loading Qt plugins or COM libraries
    iao::platform::hardenProcessDllSearchOrder();
    iao::platform::setWindowsAppUserModelId(L"IndieAssetOrganizer.Native.v1");

    QApplication app(argc, argv);
    iao::preferPlatformTls();
    QApplication::setOrganizationName(QStringLiteral("PixelTrunk"));
    QApplication::setApplicationName(QStringLiteral("PixelTrunk"));
    QApplication::setApplicationVersion(QStringLiteral(PIXELTRUNK_VERSION));
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app.setWindowIcon(iao::ui::officialAppIcon());
    iao::ui::registerBundledFonts();

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("PixelTrunk — Indie Asset Organizer. Organize faster. Create more."));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption opt_data_dir(
        QStringLiteral("data-dir"),
        QStringLiteral("Custom application data directory."),
        QStringLiteral("path"));
    QCommandLineOption opt_projects_file(
        QStringLiteral("projects-file"),
        QStringLiteral("Custom projects.json path."),
        QStringLiteral("path"));
    QCommandLineOption opt_prefs_file(
        QStringLiteral("prefs-file"),
        QStringLiteral("Custom preferences_v09.json path."),
        QStringLiteral("path"));
    QCommandLineOption opt_instance_id(
        QStringLiteral("instance-id"),
        QStringLiteral("Explicit single-instance scope identifier."),
        QStringLiteral("id"));

    QCommandLineOption opt_smoke(
        QStringLiteral("smoke-test"),
        QStringLiteral("Open the main window on a throwaway data folder, report what loaded, and quit (used to check "
                       "that a release package starts on a given system)."));

    parser.addOption(opt_smoke);
    parser.addOption(opt_data_dir);
    parser.addOption(opt_projects_file);
    parser.addOption(opt_prefs_file);
    parser.addOption(opt_instance_id);
    parser.process(app);

    const bool smoke = parser.isSet(opt_smoke);
    QTemporaryDir smoke_dir;
    iao::ui::AppStartupOptions opts;
    if (smoke) {
        opts.data_dir = smoke_dir.path().toStdWString();
        opts.allow_rc62_import_prompt = false;
    } else if (parser.isSet(opt_data_dir)) {
        opts.data_dir = iao::platform::normalizeSeparators(parser.value(opt_data_dir).toStdWString());
        opts.allow_rc62_import_prompt = false;
    } else {
        opts.data_dir = iao::platform::defaultNativeDataDirectory();
    }
    if (parser.isSet(opt_projects_file)) {
        opts.projects_file = iao::platform::normalizeSeparators(parser.value(opt_projects_file).toStdWString());
    }
    if (parser.isSet(opt_prefs_file)) {
        opts.prefs_file = iao::platform::normalizeSeparators(parser.value(opt_prefs_file).toStdWString());
    }

    const QString instance_id = smoke ? QStringLiteral("PixelTrunk_smoke_%1").arg(QCoreApplication::applicationPid())
                              : parser.isSet(opt_instance_id)
                                    ? parser.value(opt_instance_id)
                                    : QStringLiteral("IndieAssetOrganizer_Native_v1");

    // Rotating log + crash minidumps in <data dir>\logs (see platform/diagnostics_log.hpp).
    iao::platform::installDiagnostics(opts.data_dir, PIXELTRUNK_VERSION);

    iao::platform::SingleInstanceGuard instance_guard(
        instance_id,
        QString::fromStdWString(opts.data_dir));
    if (!instance_guard.acquireOrActivate(1500)) {
        return 0;
    }

    iao::ui::MainWindow win(opts);
    QObject::connect(&instance_guard, &iao::platform::SingleInstanceGuard::activateRequested, &win, [&win]() {
        win.bringToFrontAndRestore();
    });
    win.showFittingScreen();
    if (smoke) {
        QTimer::singleShot(1500, &app, [&]() {
            const bool shown = win.isVisible();
            std::printf("PixelTrunk %s smoke test: window %s, Qt %s, platform %s, %d image formats, TLS %s\n",
                        PIXELTRUNK_VERSION, shown ? "shown" : "NOT shown", qVersion(),
                        qPrintable(QGuiApplication::platformName()),
                        static_cast<int>(QImageReader::supportedImageFormats().size()),
                        QSslSocket::supportsSsl() ? qPrintable(QSslSocket::sslLibraryVersionString()) : "unavailable");
            std::fflush(stdout);
            app.exit(shown ? 0 : 3);
        });
    }
    const int rc = app.exec();
    iao::platform::shutdownDiagnostics();
    return rc;
}
