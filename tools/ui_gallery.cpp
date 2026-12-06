// Developer tool: renders PixelTrunk's dialogs with the real theme and chrome into PNGs (gallery/<name>.png), so
// visual changes can be reviewed without clicking through the app. Not shipped.
#include "core/online_drive.hpp"
#include "ui/dialog_chrome.hpp"
#include "ui/dialogs.hpp"
#include "ui/export_dialog.hpp"
#include "ui/feature_dialogs.hpp"
#include "ui/floating_browser.hpp"
#include "ui/icons.hpp"
#include "ui/online_backup_dialog.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QDir>
#include <QMainWindow>
#include <QMessageBox>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

using namespace iao;
using namespace iao::ui;

namespace {
void settle(int ms = 250) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 20);
}

void shoot(QWidget* w, const QString& name, const ThemeTokens& tk) {
    w->show();
    settle();
    const QPixmap g = w->grab();
    QImage out(g.size(), QImage::Format_ARGB32);
    out.fill(QColor(tk.bg_app));  // what's behind the dialog in the app
    QPainter p(&out);
    p.drawPixmap(0, 0, g);
    p.end();
    out.save(QStringLiteral("gallery/%1.png").arg(name));
    w->hide();
}
}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Q_INIT_RESOURCE(resources);
    registerBundledFonts();
    QDir().mkpath(QStringLiteral("gallery"));
    const QString mode = argc > 1 ? QString::fromLatin1(argv[1]) : QStringLiteral("black");
    static ThemeTokens tk = buildThemeTokens(mode.toStdString(), "cobalt");
    QMainWindow host;
    host.setStyleSheet(buildStylesheet(tk));
    app.setPalette(buildPalette(tk));
    DialogChrome::install(&app, &tk);
    host.resize(400, 300);
    renderIconPixmap(QStringLiteral("close"), 16, QStringLiteral("#ffffff")).save(QStringLiteral("gallery/icon_close.png"));
    host.show();

    {
        NoticeDialog d(QStringLiteral("Available in PixelTrunk Pro"),
                       QStringLiteral("Smart search is part of PixelTrunk Pro, the advanced workflow edition for game developers.\n\nFree keeps "
                                      "everything for organizing assets."),
                       tk, &host);
        shoot(&d, mode + QStringLiteral("_notice"), tk);
    }
    QTemporaryDir tmp;
    const std::wstring data = QDir::toNativeSeparators(tmp.path()).toStdWString();
    auto cfgs = loadDriveAppConfigs(data);
    cfgs[DriveProvider::Dropbox].client_id = QStringLiteral("abc123");
    cfgs[DriveProvider::OneDrive].client_id = QStringLiteral("def456");
    DriveToken t;
    t.access_token = QStringLiteral("x");
    t.refresh_token = QStringLiteral("y");
    t.expires_at = 4102444800;
    t.account = QStringLiteral("dev@studio.games");
    const std::wstring tokens_file = data + platform::nat(L"\\cloud_tokens.bin");
    saveDriveTokens(tokens_file, {{DriveProvider::OneDrive, t}});
    {
        OnlineBackupDialog d(cfgs, tokens_file, tk, &host);
        shoot(&d, mode + QStringLiteral("_online_backup"), tk);
    }
    {
        DriveSetupDialog d(DriveProvider::Dropbox, cfgs[DriveProvider::GoogleDrive], &host);
        shoot(&d, mode + QStringLiteral("_drive_setup_dropbox"), tk);
    }
    {
        CloudBrowserDialog d(loadDriveAppConfigs(data), data + platform::nat(L"\\none.bin"), tk, &host);
        d.resize(760, 520);
        shoot(&d, mode + QStringLiteral("_cloud_browser_empty"), tk);
    }
    {
        ExportDialog d(12, QDir::tempPath(), QStringLiteral("Slime Quest"), tk, &host);
        shoot(&d, mode + QStringLiteral("_export"), tk);
    }
    {
        SourcePackInfo pi;
        pi.root = L"C:\\Packs\\Tiny Dungeon";
        pi.pack_name = "Tiny Dungeon";
        pi.creator = "Kenney";
        pi.license = "CC0 1.0";
        PackInfoDialog d(pi, tk, &host);
        shoot(&d, mode + QStringLiteral("_pack_info"), tk);
    }
    {
        QMessageBox mb(QMessageBox::Warning, QStringLiteral("Smart search"), QStringLiteral("The download didn't finish: host not found.\n\nYou can also put the two .onnx files in a folder."),
                       QMessageBox::Ok, &host);
        shoot(&mb, mode + QStringLiteral("_messagebox"), tk);
    }
    {
        ExportProfile prof;
        prof.name = "Slime Quest build";
        prof.rules.push_back({"in:ui", L"D:\\Games\\SlimeQuest\\assets\\ui", false, L"ico_{name}", ProfileConflict::Replace});
        prof.rules.push_back({"ext:png", L"D:\\Games\\SlimeQuest\\assets\\art", true, L"", ProfileConflict::Skip});
        ExportProfilesDialog d({prof}, 42, nullptr, &host);
        shoot(&d, mode + QStringLiteral("_export_profiles"), tk);
    }
    {
        FloatingBrowser fb(&host);
        fb.setTokens(tk);
        fb.setEngineLabel(QStringLiteral("Slime Quest · Godot"));
        shoot(&fb, mode + QStringLiteral("_mini_browser"), tk);
    }
    return 0;
}
