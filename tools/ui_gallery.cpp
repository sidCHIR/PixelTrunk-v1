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
#include "ui/prompt_dialogs.hpp"
#include "ui/blender_dialogs.hpp"
#include <QSettings>
#include "ui/inspector.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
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
        TaskProgressDialog d(QStringLiteral("Online backup"), QStringLiteral("cloud"), QStringLiteral("Backing up “Slime Quest” to Google Drive"), tk, &host);
        d.setStep(QStringLiteral("Preparing the backup"));
        d.setBusy(QStringLiteral("Packing the manifest, metadata and files…"));
        shoot(&d, mode + QStringLiteral("_progress_busy"), tk);
    }
    {
        TaskProgressDialog d(QStringLiteral("Online backup"), QStringLiteral("cloud"), QStringLiteral("Backing up “Slime Quest” to Google Drive"), tk, &host);
        d.setStep(QStringLiteral("Uploading ss_003_very_long_screenshot_name_from_the_level_editor_build_42_final.png"));
        d.setBytes(31'654'000, 82'970'000);
        shoot(&d, mode + QStringLiteral("_progress_upload"), tk);
        d.reject();
        shoot(&d, mode + QStringLiteral("_progress_cancelling"), tk);
    }
    {
        PromptSpec spec;
        spec.title = QStringLiteral("New collection");
        spec.headline = QStringLiteral("Name the new collection");
        spec.hint = QStringLiteral("Collections group assets from any folder without moving them, like a playlist.");
        spec.placeholder = QStringLiteral("e.g. Level 1 props");
        spec.ok_text = QStringLiteral("Create");
        spec.icon = QStringLiteral("collection");
        PromptDialog d(spec, tk, &host);
        shoot(&d, mode + QStringLiteral("_prompt_collection"), tk);
    }
    {
        PromptSpec spec;
        spec.title = QStringLiteral("Pack update");
        spec.headline = QStringLiteral("Which Source pack has a new version?");
        spec.hint = QStringLiteral("Next you'll pick the folder of the new version; PixelTrunk then shows what changed.");
        spec.choices = {QStringLiteral("C:/Packs/Tiny Dungeon"), QStringLiteral("C:/Packs/Kenney UI")};
        spec.ok_text = QStringLiteral("Continue");
        spec.icon = QStringLiteral("source_folder");
        PromptDialog d(spec, tk, &host);
        shoot(&d, mode + QStringLiteral("_prompt_choice"), tk);
    }
    {
        auto g = cfgs;
        g[DriveProvider::GoogleDrive].client_id = QStringLiteral("gid");
        saveDriveTokens(tokens_file, {{DriveProvider::GoogleDrive, t}});
        QFile f(QString::fromStdWString(data) + QStringLiteral("/cloud_apps.json"));
        f.open(QIODevice::WriteOnly);
        f.write(R"({"google":{"client_id":"gid","client_secret":"s"}})");
        f.close();
        CloudBrowserDialog d(g, tokens_file, tk, &host);
        d.resize(780, 560);
        d.openFolderChain({{QString(), QStringLiteral("My files")}, {QStringLiteral("a"), QStringLiteral("PixelTrunk Backups")},
                           {QStringLiteral("b"), QStringLiteral("Hey")}, {QStringLiteral("c"), QStringLiteral("2026-12-07_113009")},
                           {QStringLiteral("d"), QStringLiteral("Workspace")}, {QStringLiteral("e"), QStringLiteral("Characters and enemies for the snow level")},
                           {QStringLiteral("f"), QStringLiteral("animations_final_v3_really_final_export_from_aseprite")}});
        d.show();
        settle(1500);
        shoot(&d, mode + QStringLiteral("_cloud_browser_deep"), tk);
    }
    {
        QCoreApplication::setOrganizationName(QStringLiteral("PixelTrunkGallery"));
        EngineLink ue;
        ue.kind = EngineKind::Unreal;
        ue.name = "SlimeQuest";
        ue.import_subdir = L"Content\\PixelTrunk";
        QSettings().setValue(QStringLiteral("blender/exe"), QString());
        {
            BlenderUnrealDialog d(1, {}, L"/home/me/Slime Quest/Workspace/Unreal exports", tk, &host);
            d.show();
            settle(600);
            shoot(&d, mode + QStringLiteral("_blender_missing"), tk);
        }
        QFile fb(tmp.filePath(QStringLiteral("blender")));
        fb.open(QIODevice::WriteOnly);
        fb.write("#!/bin/sh\necho 'Blender 4.2.3 LTS'\n");
        fb.close();
        fb.setPermissions(fb.permissions() | QFileDevice::ExeOwner);
        QSettings().setValue(QStringLiteral("blender/exe"), tmp.filePath(QStringLiteral("blender")));
        {
            BlenderUnrealDialog d(3, {ue}, L"/home/me/Slime Quest/Workspace/Unreal exports", tk, &host);
            d.show();
            settle(1500);
            shoot(&d, mode + QStringLiteral("_blender_unreal"), tk);
        }
        QSettings().clear();
        std::vector<BlendConversion> res(3);
        res[0].blend = L"/w/Props/dungeon_kit.blend";
        res[0].ok = true;
        res[0].blender_version = "4.2.3";
        auto out = [](const char* n, bool sk, std::uint64_t tri, std::vector<std::string> w, std::vector<std::string> act = {}, std::vector<std::string> col = {}) {
            UnrealFbxOutput o;
            o.name = n;
            o.skeletal = sk;
            o.triangles = tri;
            o.warnings = std::move(w);
            o.actions = std::move(act);
            o.collision = std::move(col);
            return o;
        };
        res[0].outputs = {out("SM_Crate", false, 236, {}, {}, {"UCX_Crate_01"}), out("SM_Barrel_001", false, 1180, {}),
                          out("SM_Torch", false, 412, {"Torch: no UV map, so textures and lightmaps won't work (Unreal can't make lightmap UVs from nothing)"})};
        res[1].blend = L"/w/Characters/slime_hero.blend";
        res[1].ok = true;
        res[1].warnings = {"The scene's unit scale is 0.01; sizes were converted, but check them once in Unreal"};
        res[1].outputs = {out("SK_SlimeHero", true, 5840, {"material Goo: not a Principled BSDF, so it arrives as a plain material (rebuild it in Unreal)"},
                              {"Idle", "Hop", "Attack"})};
        res[2].blend = L"/w/Props/broken.blend";
        res[2].error = "Blender crashed while opening or exporting this file.";
        BlendConversionReportDialog r(res, QStringLiteral("SlimeQuest › Content/PixelTrunk"), QStringLiteral("/tmp"), true, tk, &host);
        shoot(&r, mode + QStringLiteral("_blender_report"), tk);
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
