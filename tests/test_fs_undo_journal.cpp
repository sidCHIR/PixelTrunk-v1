#include "test_paths.hpp"
#include "core/asset_index.hpp"
#include "core/directory_scanner.hpp"
#include "core/filesystem_engine.hpp"
#include "core/filesystem_watcher.hpp"
#include "core/metadata_repository.hpp"
#include "core/operation_coordinator.hpp"
#include "core/recovery_journal.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/undo_manager.hpp"
#include "platform/windows_platform.hpp"

#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <filesystem>
#include <fstream>

using namespace iao;

namespace {

std::wstring writeTestPng(const std::wstring& path, int w, int h, const QColor& color) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(color);
    const QString qpath = QString::fromStdWString(path);
    QDir().mkpath(QFileInfo(qpath).absolutePath());
    img.save(qpath, "PNG");
    return platform::canonicalPath(path, true).value_or(path);
}

ProjectRootsContext makeContext(
    const std::string& project_id,
    const std::wstring& ws_raw,
    const std::vector<std::wstring>& srcs_raw = {}) {
    ProjectRootsContext ctx;
    ctx.project_id = project_id;
    ctx.workspace_root = platform::canonicalPath(ws_raw, true).value();
    for (const auto& s : srcs_raw) {
        if (auto cs = platform::canonicalPath(s, true)) {
            ctx.source_roots.push_back(*cs);
        }
    }
    return ctx;
}

}  // namespace

class TestFsUndoJournal : public QObject {
    Q_OBJECT

private slots:
    void testCopyCollisionsAndUndoWithModificationAndAdsGuard() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\Workspace");
        const std::wstring src = base + IAO_P(L"\\SourcePack");
        std::filesystem::create_directories(ws);
        std::filesystem::create_directories(src);

        const std::wstring s1 = writeTestPng(src + IAO_P(L"\\hero.png"), 32, 32, QColor(255, 40, 40));
        const std::wstring s2 = writeTestPng(src + IAO_P(L"\\coin.png"), 16, 16, QColor(250, 220, 30));

        const auto ctx = makeContext("proj_copy", ws, {src});
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        UndoManager undo;

        // Initial clean copy
        auto plan1 = FilesystemEngine::planCopyOrImport({s1, s2}, ws, ctx);
        QVERIFY(plan1.has_value());
        QVERIFY(plan1->collisions.empty());

        std::vector<UndoableCopyItem> undo_items;
        auto out1 = FilesystemEngine::executeCopyPlan(*plan1, CollisionChoice::Cancel, &undo_items);
        QVERIFY2(out1.ok, out1.message.c_str());
        QCOMPARE(out1.completed.size(), std::size_t(2));
        undo.recordCopy(ctx.project_id, undo_items);
        QCOMPARE(undo.undoCount(ctx.project_id), std::size_t(1));

        // Collision policy: SkipExisting
        auto plan_col = FilesystemEngine::planCopyOrImport({s1}, ws, ctx);
        QVERIFY(plan_col.has_value());
        QCOMPARE(plan_col->collisions.size(), std::size_t(1));
        auto out_skip = FilesystemEngine::executeCopyPlan(*plan_col, CollisionChoice::SkipExisting);
        QVERIFY(out_skip.ok);
        QCOMPARE(out_skip.skipped.size(), std::size_t(1));

        // Collision policy: RenameCopy -> hero_<8hex>.png (matching RC6.2 contract)
        std::vector<UndoableCopyItem> undo_ren_copy;
        auto out_rc1 = FilesystemEngine::executeCopyPlan(*plan_col, CollisionChoice::RenameCopy, &undo_ren_copy);
        QVERIFY(out_rc1.ok);
        const std::wstring rc1_leaf = std::filesystem::path(out_rc1.completed[0].target).filename().wstring();
        QVERIFY(rc1_leaf.starts_with(L"hero_") && rc1_leaf.ends_with(L".png") && rc1_leaf.size() == 17);
        undo.recordCopy(ctx.project_id, undo_ren_copy);

        auto plan_col2 = FilesystemEngine::planCopyOrImport({s1}, ws, ctx);
        std::vector<UndoableCopyItem> undo_ren_copy2;
        auto out_rc2 = FilesystemEngine::executeCopyPlan(*plan_col2, CollisionChoice::RenameCopy, &undo_ren_copy2);
        QVERIFY(out_rc2.ok);
        const std::wstring rc2_leaf = std::filesystem::path(out_rc2.completed[0].target).filename().wstring();
        QVERIFY(rc2_leaf.starts_with(L"hero_") && rc2_leaf.ends_with(L".png") && rc2_leaf != rc1_leaf);
        undo.recordCopy(ctx.project_id, undo_ren_copy2);

        // Undo latest RenameCopy (hero_copy_2.png)
        auto u1 = undo.undoLast(ctx, *journal);
        QVERIFY2(u1.ok, u1.message.c_str());
        QVERIFY(!std::filesystem::exists(out_rc2.completed[0].target));

        // Modify hero_copy.png on disk -> Undo Copy MUST refuse without deleting!
        {
            std::ofstream ofs(std::filesystem::path(out_rc1.completed[0].target), std::ios::binary | std::ios::app);
            ofs << "modified_payload";
        }
        auto u_mod = undo.undoLast(ctx, *journal);
        QVERIFY(!u_mod.ok);
        QVERIFY(std::filesystem::exists(out_rc1.completed[0].target));

        // Attach NTFS Alternate Data Stream to fresh copy -> Undo Copy MUST refuse without deleting!
        UndoManager undo_ads;
        const std::wstring s3 = writeTestPng(src + IAO_P(L"\\gem.png"), 16, 16, QColor(20, 200, 120));
        auto plan_ads = FilesystemEngine::planCopyOrImport({s3}, ws, ctx);
        std::vector<UndoableCopyItem> items_ads;
        auto out_ads = FilesystemEngine::executeCopyPlan(*plan_ads, CollisionChoice::Cancel, &items_ads);
        QVERIFY(out_ads.ok);
        undo_ads.recordCopy(ctx.project_id, items_ads);

        const std::wstring ads_stream_path = out_ads.completed[0].target + L":secret_stream";
        {
            std::ofstream ads(std::filesystem::path(ads_stream_path), std::ios::binary);
            ads << "precious_ads_metadata";
        }
        std::string ads_err;
        if (!platform::verifyPrimaryStreamOnly(out_ads.completed[0].target, &ads_err)) {
            auto u_ads = undo_ads.undoLast(ctx, *journal);
            QVERIFY(!u_ads.ok);
            QVERIFY(std::filesystem::exists(out_ads.completed[0].target));
        }
    }

    void testLightweightCutTokenAndMoveAndChainedUndo() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\Workspace");
        const std::wstring sub = ws + IAO_P(L"\\Characters");
        const std::wstring src = base + IAO_P(L"\\Source");
        std::filesystem::create_directories(sub);
        std::filesystem::create_directories(src);

        const std::wstring src_img = writeTestPng(src + IAO_P(L"\\knight.png"), 48, 48, QColor(80, 140, 255));
        const auto ctx = makeContext("proj_chain", ws, {src});
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        UndoManager undo;

        // Step 1: Copy knight.png into Workspace root
        auto cplan = FilesystemEngine::planCopyOrImport({src_img}, ws, ctx);
        std::vector<UndoableCopyItem> copy_undo;
        auto cout = FilesystemEngine::executeCopyPlan(*cplan, CollisionChoice::Cancel, &copy_undo);
        QVERIFY(cout.ok);
        const std::wstring ws_knight = cout.completed[0].target;
        undo.recordCopy(ctx.project_id, copy_undo);

        // Step 2: Rename knight.png -> Knight_Idle.png (and test case-only rename Knight_Idle.png -> knight_idle.png)
        std::vector<UndoableRenameOrMoveItem> ren1_undo;
        auto rout1 = FilesystemEngine::executeSingleFileRename(ws_knight, L"Knight_Idle.png", ctx, *journal, &ren1_undo);
        QVERIFY2(rout1.ok, rout1.message.c_str());
        undo.recordRename(ctx.project_id, ren1_undo);

        std::vector<UndoableRenameOrMoveItem> ren2_undo;
        auto rout2 = FilesystemEngine::executeSingleFileRename(rout1.completed[0].target, L"knight_idle.png", ctx, *journal, &ren2_undo);
        QVERIFY2(rout2.ok, rout2.message.c_str());
        undo.recordRename(ctx.project_id, ren2_undo);
        const std::wstring renamed_path = rout2.completed[0].target;

        // Step 3: Cut & Paste Move knight_idle.png -> Workspace\Characters\knight_idle.png
        PendingCutManager cut_mgr;
        std::string cut_err;
        QVERIFY2(cut_mgr.beginFileCut({renamed_path}, ctx, &cut_err), cut_err.c_str());
        QVERIFY(cut_mgr.hasFileCut());
        QVERIFY(!cut_mgr.matchesFileClipboard("wrong_token", {renamed_path}));
        QVERIFY(!cut_mgr.matchesFileClipboard(cut_mgr.token(), {src_img}));
        QVERIFY(cut_mgr.matchesFileClipboard(cut_mgr.token(), {renamed_path}));

        std::vector<UndoableRenameOrMoveItem> move_undo;
        auto mout = FilesystemEngine::executeMoveFiles(
            cut_mgr.files(),
            sub,
            ctx,
            *journal,
            [](const auto&, const auto&) { return CollisionChoice::Cancel; },
            &move_undo);
        QVERIFY2(mout.ok, mout.message.c_str());
        undo.recordMove(ctx.project_id, move_undo);
        cut_mgr.markCompletedSources({renamed_path});
        QVERIFY(!cut_mgr.hasFileCut());
        QVERIFY(std::filesystem::exists(sub + IAO_P(L"\\knight_idle.png")));
        QVERIFY(!std::filesystem::exists(renamed_path));

        // Now unwind ALL 4 steps cleanly (verifies RC6.2 Bug B4 fix across NTFS ctime updates!)
        QCOMPARE(undo.undoCount(ctx.project_id), std::size_t(4));

        auto u_move = undo.undoLast(ctx, *journal);
        QVERIFY2(u_move.ok, u_move.message.c_str());
        QVERIFY(std::filesystem::exists(renamed_path));
        QVERIFY(!std::filesystem::exists(sub + IAO_P(L"\\knight_idle.png")));

        auto u_ren2 = undo.undoLast(ctx, *journal);
        QVERIFY2(u_ren2.ok, u_ren2.message.c_str());

        auto u_ren1 = undo.undoLast(ctx, *journal);
        QVERIFY2(u_ren1.ok, u_ren1.message.c_str());
        QVERIFY(std::filesystem::exists(ws_knight));

        auto u_copy = undo.undoLast(ctx, *journal);
        QVERIFY2(u_copy.ok, u_copy.message.c_str());
        QVERIFY(!std::filesystem::exists(ws_knight));
        QCOMPARE(undo.undoCount(ctx.project_id), std::size_t(0));
    }

    void testBatchRenameCyclesCaseOnlyAndRollback() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring ws = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\WS");
        std::filesystem::create_directories(ws);

        const std::wstring f1 = writeTestPng(ws + IAO_P(L"\\prop_001.png"), 16, 16, QColor(10, 20, 30));
        const std::wstring f2 = writeTestPng(ws + IAO_P(L"\\prop_002.png"), 16, 16, QColor(40, 50, 60));

        const auto ctx = makeContext("proj_bren", ws);
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        UndoManager undo;

        // Invalid prefixes rejected
        QVERIFY(!FilesystemEngine::buildAndValidateBatchRename({f1, f2}, L"CON", ctx).valid);
        QVERIFY(!FilesystemEngine::buildAndValidateBatchRename({f1, f2}, L"bad:name", ctx).valid);
        QVERIFY(!FilesystemEngine::buildAndValidateBatchRename({f1, f2}, L"trailing.", ctx).valid);

        // Cycle swap: reverse order [prop_002.png, prop_001.png] with prefix "prop" -> prop_002->prop_001 & prop_001->prop_002!
        auto preview = FilesystemEngine::buildAndValidateBatchRename({f2, f1}, L"prop", ctx);
        QVERIFY2(preview.valid, preview.error_message.c_str());
        QCOMPARE(preview.plan.size(), std::size_t(2));

        const auto sha_f1_before = platform::sha256FileHex(f1).value();
        const auto sha_f2_before = platform::sha256FileHex(f2).value();

        std::vector<UndoableRenameOrMoveItem> bren_undo;
        auto bout = FilesystemEngine::executeBatchRename(preview.plan, ctx, *journal, &bren_undo);
        QVERIFY2(bout.ok, bout.message.c_str());
        undo.recordRename(ctx.project_id, bren_undo);

        // Verify contents actually swapped!
        QCOMPARE(platform::sha256FileHex(f1).value(), sha_f2_before);
        QCOMPARE(platform::sha256FileHex(f2).value(), sha_f1_before);

        // Case-only batch rename: "PROP" -> PROP_001.png, PROP_002.png
        auto preview_case = FilesystemEngine::buildAndValidateBatchRename({f1, f2}, L"PROP", ctx);
        QVERIFY2(preview_case.valid, preview_case.error_message.c_str());
        std::vector<UndoableRenameOrMoveItem> bren_case_undo;
        auto bout_case = FilesystemEngine::executeBatchRename(preview_case.plan, ctx, *journal, &bren_case_undo);
        QVERIFY2(bout_case.ok, bout_case.message.c_str());
        undo.recordRename(ctx.project_id, bren_case_undo);

        // Undo case-only batch rename, then undo swap batch rename!
        QVERIFY(undo.undoLast(ctx, *journal).ok);
        QVERIFY(undo.undoLast(ctx, *journal).ok);
        QCOMPARE(platform::sha256FileHex(f1).value(), sha_f1_before);
        QCOMPARE(platform::sha256FileHex(f2).value(), sha_f2_before);
    }

    void testFolderOperationsRootProtectionJunctionRefusalAndSingleUndo() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\Workspace");
        const std::wstring src = base + IAO_P(L"\\Source");
        std::filesystem::create_directories(ws);
        std::filesystem::create_directories(src);

        const auto ctx = makeContext("proj_folders", ws, {src});
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        UndoManager undo;

        // Root protection invariants
        QVERIFY(!FilesystemEngine::renameSubfolder(ws, L"HackedWS", ctx, *journal).ok);
        QVERIFY(!FilesystemEngine::renameSubfolder(src, L"HackedSrc", ctx, *journal).ok);
        QVERIFY(!FilesystemEngine::managedDeleteFolder(ws, ctx, *journal).ok);
        QVERIFY(!FilesystemEngine::recycleSubfolder(ws, ctx).ok);
        QVERIFY(!FilesystemEngine::recycleSubfolder(src, ctx).ok);

        // Create New Folder + Undo empty vs non-empty
        FileIdentity created_fid;
        auto nf = FilesystemEngine::createNewFolder(ws, L"Tiles", ctx, &created_fid);
        QVERIFY2(nf.ok, nf.message.c_str());
        undo.recordNewFolder(ctx.project_id, nf.completed[0].target, created_fid);

        const std::wstring tile_img = writeTestPng(ws + IAO_P(L"\\Tiles\\grass.png"), 16, 16, QColor(30, 180, 60));
        // Non-empty folder undo MUST fail safely without deleting Tiles or grass.png!
        auto u_nonempty = undo.undoLast(ctx, *journal);
        QVERIFY(!u_nonempty.ok);
        QVERIFY(std::filesystem::exists(tile_img));

        // Remove file manually, then undo New Folder succeeds
        std::filesystem::remove(tile_img);
        auto u_empty = undo.undoLast(ctx, *journal);
        QVERIFY2(u_empty.ok, u_empty.message.c_str());
        QVERIFY(!std::filesystem::exists(ws + IAO_P(L"\\Tiles")));

        // Subfolder rename with descendant metadata mapping + SINGLE undo entry (Bug B3 fix!)
        std::filesystem::create_directories(ws + IAO_P(L"\\Enemies"));
        writeTestPng(ws + IAO_P(L"\\Enemies\\slime.png"), 24, 24, QColor(80, 220, 90));
        FolderTreeSnapshot tree_before;
        auto rf = FilesystemEngine::renameSubfolder(ws + IAO_P(L"\\Enemies"), L"Monsters", ctx, *journal, &tree_before);
        QVERIFY2(rf.ok, rf.message.c_str());
        QCOMPARE(rf.metadata_updates.size(), std::size_t(1));
        QCOMPARE(rf.metadata_updates[0].descendant_mappings.size(), std::size_t(1));

        undo.recordFolderRename(ctx.project_id, ws + IAO_P(L"\\Enemies"), rf.completed[0].target, tree_before);
        QCOMPARE(undo.undoCount(ctx.project_id), std::size_t(1));  // Strictly 1 entry!

        auto u_rf = undo.undoLast(ctx, *journal);
        QVERIFY2(u_rf.ok, u_rf.message.c_str());
        QVERIFY(std::filesystem::exists(ws + IAO_P(L"\\Enemies\\slime.png")));
        QCOMPARE(undo.undoCount(ctx.project_id), std::size_t(0));

        // Folder Move + cycle guard
        std::filesystem::create_directories(ws + IAO_P(L"\\Archive"));
        PendingCutManager fcut;
        QVERIFY(fcut.beginFolderCut(ws + IAO_P(L"\\Enemies"), ctx));
        // Self/descendant move rejected
        QVERIFY(!FilesystemEngine::moveSubfolder(*fcut.folderCut(), ws + IAO_P(L"\\Enemies"), ctx, *journal).ok);

        auto mf = FilesystemEngine::moveSubfolder(*fcut.folderCut(), ws + IAO_P(L"\\Archive"), ctx, *journal);
        QVERIFY2(mf.ok, mf.message.c_str());
        undo.recordFolderMove(ctx.project_id, ws + IAO_P(L"\\Enemies"), mf.completed[0].target, fcut.folderCut()->tree);
        QVERIFY(std::filesystem::exists(ws + IAO_P(L"\\Archive\\Enemies\\slime.png")));

        auto u_mf = undo.undoLast(ctx, *journal);
        QVERIFY2(u_mf.ok, u_mf.message.c_str());
        QVERIFY(std::filesystem::exists(ws + IAO_P(L"\\Enemies\\slime.png")));

        // NTFS Junction boundary guard: create outside folder + junction inside Workspace
        const std::wstring outside = base + IAO_P(L"\\OutsideSecret");
        std::filesystem::create_directories(outside);
        writeTestPng(outside + IAO_P(L"\\secret.png"), 16, 16, QColor(255, 0, 255));
        const std::wstring junc = ws + IAO_P(L"\\LinkedDir");

        QProcess mkj;
        mkj.start("cmd.exe", {"/c", "mklink", "/J", QString::fromStdWString(junc), QString::fromStdWString(outside)});
        mkj.waitForFinished(5000);
        if (std::filesystem::exists(junc)) {
            std::string jerr;
            QVERIFY(!platform::verifyNoReparseAncestors(junc, &jerr));
            QVERIFY(!platform::verifyNoReparseAncestors(junc + IAO_P(L"\\secret.png"), &jerr));
            QCOMPARE(ctx.classifyExisting(junc + IAO_P(L"\\secret.png")), ItemScopeClass::Unowned);
            QVERIFY(!FilesystemEngine::renameSubfolder(junc, L"RenamedJunc", ctx, *journal).ok);
            std::filesystem::remove(junc);
        }
    }

    void testManagedDeleteRestoreRecycleBinAndHideLibrary() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\Workspace");
        const std::wstring src = base + IAO_P(L"\\Source");
        std::filesystem::create_directories(ws + IAO_P(L"\\OldPack"));
        std::filesystem::create_directories(src);

        const std::wstring wf = writeTestPng(ws + IAO_P(L"\\temp_fx.png"), 16, 16, QColor(200, 100, 50));
        const std::wstring wsub_f = writeTestPng(ws + IAO_P(L"\\OldPack\\dust.png"), 16, 16, QColor(120, 120, 120));
        const std::wstring sf = writeTestPng(src + IAO_P(L"\\pack_icon.png"), 16, 16, QColor(50, 150, 250));

        const auto ctx = makeContext("proj_del", ws, {src});
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        UndoManager undo;

        // Managed delete MUST refuse Source files!
        QVERIFY(!FilesystemEngine::managedDeleteFiles({sf}, ctx, *journal).ok);

        // Managed delete Workspace file + Workspace folder, then Undo both!
        std::vector<std::string> del_batches;
        auto mdf = FilesystemEngine::managedDeleteFiles({wf}, ctx, *journal, &del_batches);
        QVERIFY2(mdf.ok, mdf.message.c_str());
        QVERIFY(!std::filesystem::exists(wf));
        undo.recordManagedDelete(ctx.project_id, del_batches);

        std::string folder_batch;
        auto mdd = FilesystemEngine::managedDeleteFolder(ws + IAO_P(L"\\OldPack"), ctx, *journal, &folder_batch);
        QVERIFY2(mdd.ok, mdd.message.c_str());
        QVERIFY(!std::filesystem::exists(wsub_f));
        undo.recordManagedDelete(ctx.project_id, {folder_batch});

        QCOMPARE(journal->listStoredDeletions().size(), std::size_t(2));

        // Undo folder managed delete
        auto u_mdd = undo.undoLast(ctx, *journal);
        QVERIFY2(u_mdd.ok, u_mdd.message.c_str());
        QVERIFY(std::filesystem::exists(wsub_f));

        // Undo file managed delete
        auto u_mdf = undo.undoLast(ctx, *journal);
        QVERIFY2(u_mdf.ok, u_mdf.message.c_str());
        QVERIFY(std::filesystem::exists(wf));
        QVERIFY(journal->listStoredDeletions().empty());

        // Recycle Bin: failing TrashFunction MUST NOT permanently delete the file!
        auto fail_trash = [](const std::wstring&, std::string* err) -> bool {
            if (err) *err = "Simulated Recycle Bin unavailable.";
            return false;
        };
        auto r_fail = FilesystemEngine::recycleFiles({wf}, ctx, fail_trash);
        QVERIFY(!r_fail.ok);
        QVERIFY(std::filesystem::exists(wf));

        // Recycle Bin: succeeding injected TrashFunction
        std::vector<std::wstring> trashed;
        auto ok_trash = [&](const std::wstring& p, std::string*) -> bool {
            trashed.push_back(p);
            return std::filesystem::remove(p);
        };
        auto r_ok = FilesystemEngine::recycleFiles({wf}, ctx, ok_trash);
        QVERIFY(r_ok.ok);
        QCOMPARE(trashed.size(), std::size_t(1));

        // Hide from Library undo contract
        undo.recordHideLibrary(ctx.project_id, {sf});
        auto u_hide = undo.undoLast(ctx, *journal);
        QVERIFY(u_hide.ok);
        QCOMPARE(u_hide.metadata_updates.size(), std::size_t(1));
        QCOMPARE(u_hide.metadata_updates[0].kind, std::string("unhide_items"));
        QCOMPARE(u_hide.metadata_updates[0].paths.size(), std::size_t(1));
    }

    void testDuplicateDetectionKeeperSafetyAndCsvExport() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring ws = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\Workspace");
        std::filesystem::create_directories(ws);

        const std::wstring d1 = writeTestPng(ws + IAO_P(L"\\tree_a.png"), 20, 20, QColor(40, 160, 60));
        // Copy exact bytes for byte-identical SHA-256 duplicates
        const std::wstring d2 = ws + IAO_P(L"\\tree_b.png");
        const std::wstring d3 = ws + IAO_P(L"\\tree_c.png");
        std::filesystem::copy_file(d1, d2);
        std::filesystem::copy_file(d1, d3);
        const std::wstring unique_f = writeTestPng(ws + IAO_P(L"\\rock.png"), 20, 20, QColor(130, 130, 140));

        const auto ctx = makeContext("proj_dup", ws);
        const auto scan = FilesystemEngine::scanWorkspaceDuplicates({d1, d2, d3, unique_f});
        QCOMPARE(scan.groups.size(), std::size_t(1));
        QCOMPARE(scan.groups[0].second.size(), std::size_t(3));

        const auto suggested = FilesystemEngine::suggestedDuplicateSelection(scan);
        QCOMPARE(suggested.size(), std::size_t(2));

        // Passing ALL 3 copies MUST be refused so at least 1 keeper survives!
        std::vector<std::wstring> recycled;
        auto mock_trash = [&](const std::wstring& p, std::string*) -> bool {
            recycled.push_back(p);
            return std::filesystem::remove(p);
        };
        auto bad_rec = FilesystemEngine::recycleDuplicateSelection(scan, {d1, d2, d3}, ctx, mock_trash);
        QVERIFY(!bad_rec.ok);
        QVERIFY(recycled.empty());

        // Passing the 2 suggested duplicates recycles 2 and preserves the keeper!
        auto good_rec = FilesystemEngine::recycleDuplicateSelection(scan, suggested, ctx, mock_trash);
        QVERIFY2(good_rec.ok, good_rec.message.c_str());
        QCOMPARE(recycled.size(), std::size_t(2));
        QVERIFY(std::filesystem::exists(d1));

        // CSV Export verification (UTF-8 BOM + escaped rows)
        AssetEntry ae;
        ae.path = d1;
        ae.name = L"tree_a.png";
        ae.name_utf8 = "tree_a.png";
        ae.size_bytes = std::filesystem::file_size(d1);
        const std::wstring csv_path = ws + IAO_P(L"\\export,report.csv");
        std::string csv_err;
        QVERIFY2(FilesystemEngine::exportAssetsCsv({ae}, csv_path, &csv_err), csv_err.c_str());

        std::ifstream ifs(std::filesystem::path(csv_path), std::ios::binary);
        const std::string csv_bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        QVERIFY(csv_bytes.starts_with("\xEF\xBB\xBF" "Filename,Path,Width,Height,Bytes\r\n"));
        QVERIFY(csv_bytes.find(",20,20,") != std::string::npos);
    }

    void testDurableRecoveryJournalCrashReconcileLegacyJsonAndCopyRecovery() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\Workspace");
        std::filesystem::create_directories(ws + IAO_P(L"\\Dest"));

        const auto ctx = makeContext("proj_rec", ws);
        auto journal = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);

        // 1. Unambiguous untouched crash state -> auto-reconciles to aborted_clean!
        const std::wstring f_untouched = writeTestPng(ws + IAO_P(L"\\untouched.png"), 16, 16, QColor(10, 10, 10));
        JournalEntryRecord je1;
        je1.idx = 0;
        je1.source = f_untouched;
        je1.target = ws + IAO_P(L"\\Dest\\untouched.png");
        je1.state = "planned";
        je1.before_id = platform::queryFileIdentity(f_untouched).value();
        auto b1 = journal->beginBatch("move", {je1});
        QVERIFY(b1.has_value());
        // With auto_reconcile_unambiguous = true, untouched planned record auto-clears!
        QVERIFY(!journal->hasBlockingBatches(true));
        QCOMPARE(journal->getBatch(*b1)->status, std::string("aborted_clean"));

        // 2. Unambiguous completed crash state -> auto-reconciles to completed!
        const std::wstring f_comp_src = writeTestPng(ws + IAO_P(L"\\moved_ok.png"), 16, 16, QColor(20, 20, 20));
        const std::wstring f_comp_dst = ws + IAO_P(L"\\Dest\\moved_ok.png");
        JournalEntryRecord je2;
        je2.idx = 0;
        je2.source = f_comp_src;
        je2.target = f_comp_dst;
        je2.state = "planned";
        je2.before_id = platform::queryFileIdentity(f_comp_src).value();
        auto b2 = journal->beginBatch("move", {je2});
        QVERIFY(platform::renameNoOverwrite(f_comp_src, f_comp_dst));
        // Simulate crash before finishBatch("completed"):
        QVERIFY(!journal->hasBlockingBatches(true));
        QCOMPARE(journal->getBatch(*b2)->status, std::string("completed"));

        // 3. Ambiguous interrupted state (original missing, verified staged .tmp exists) -> needs_review + copy-only recovery!
        const std::wstring f_amb_src = writeTestPng(ws + IAO_P(L"\\precious.png"), 16, 16, QColor(90, 30, 200));
        const std::wstring f_amb_tmp = ws + IAO_P(L"\\Dest\\.iao_move_crash.tmp");
        const std::wstring f_amb_dst = ws + IAO_P(L"\\Dest\\precious.png");
        JournalEntryRecord je3;
        je3.idx = 0;
        je3.source = f_amb_src;
        je3.target = f_amb_dst;
        je3.temporary = f_amb_tmp;
        je3.state = "staged";
        je3.before_id = platform::queryFileIdentity(f_amb_src).value();
        je3.sha256_hex = platform::sha256FileHex(f_amb_src).value();
        auto b3 = journal->beginBatch("move", {je3});
        std::filesystem::rename(f_amb_src, f_amb_tmp);

        const auto blocking = journal->pendingBlockingBatches(true);
        QCOMPARE(blocking.size(), std::size_t(1));
        QCOMPARE(blocking[0].status, std::string("needs_review"));

        const auto summary = DurableRecoveryJournal::summarizeBatch(blocking[0]);
        QCOMPARE(summary.recoverable_from_temp_or_target, 1);

        // Blocking record MUST gate new mutations!
        QVERIFY(FilesystemEngine::executeSingleFileRename(f_untouched, L"blocked.png", ctx, *journal).requires_recovery_review);

        // Explicit copy-only recovery restores f_amb_src while preserving .tmp evidence!
        const auto rec_out = journal->recoverMissingOriginals(*b3);
        QVERIFY2(rec_out.ok, rec_out.message.c_str());
        QVERIFY(std::filesystem::exists(f_amb_src));
        QVERIFY(std::filesystem::exists(f_amb_tmp));  // Copy-only: evidence never deleted!
        QCOMPARE(platform::sha256FileHex(f_amb_src).value(), je3.sha256_hex);

        QVERIFY(journal->markReviewed(*b3));
        QVERIFY(!journal->hasBlockingBatches(true));

        // 4. Legacy RC6.2 *.json pending manifest detection & review
        const std::wstring legacy_id = L"a1b2c3d4e5f60123456789abcdef0123";
        const std::wstring legacy_json_path = journal->directory() + IAO_P(L"\\") + legacy_id + L".json";
        const std::string escaped_ws = [&]() {
            std::string r;
            for (char c : platform::wideToUtf8(ctx.workspace_root)) {
                if (c == '\\') r += "\\\\";
                else r.push_back(c);
            }
            return r;
        }();
        const std::string legacy_payload =
            "{\n"
            "  \"version\": 1,\n"
            "  \"id\": \"a1b2c3d4e5f60123456789abcdef0123\",\n"
            "  \"kind\": \"move\",\n"
            "  \"workspace\": \"" + escaped_ws + "\",\n"
            "  \"project_id\": \"proj_rec\",\n"
            "  \"status\": \"needs_review\",\n"
            "  \"entries\": [{\"source\": \"" + escaped_ws + "\\\\a.png\", \"target\": \"" + escaped_ws + "\\\\b.png\", \"state\": \"planned\"}]\n"
            "}\n";
        QVERIFY(platform::atomicWriteFile(legacy_json_path, legacy_payload));

        const auto legacy_blocking = journal->pendingBlockingBatches(true);
        QCOMPARE(legacy_blocking.size(), std::size_t(1));
        QVERIFY(legacy_blocking[0].is_legacy_json);
        QVERIFY(journal->markReviewed("a1b2c3d4e5f60123456789abcdef0123"));
        QVERIFY(!journal->hasBlockingBatches(true));
    }

    void testOperationCoordinatorExclusivityProgressAndShutdown() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring ws = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\Workspace");
        const std::wstring src = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\Source");
        std::filesystem::create_directories(ws);
        std::filesystem::create_directories(src);

        std::vector<std::wstring> src_files;
        for (int i = 0; i < 12; ++i) {
            src_files.push_back(writeTestPng(
                src + IAO_P(L"\\sprite_") + std::to_wstring(i) + L".png", 24, 24, QColor(100, 150, 200)));
        }
        const auto ctx = makeContext("proj_coord", ws, {src});

        FilesystemWatcher watcher(nullptr, 100);
        ThumbnailPipeline thumbs(16 * 1024 * 1024, 2);
        OperationCoordinator coord;
        coord.setSubsystems(&watcher, &thumbs);

        QSignalSpy spy_prog(&coord, &OperationCoordinator::progressChanged);
        QSignalSpy spy_done(&coord, &OperationCoordinator::operationFinished);
        QSignalSpy spy_rej(&coord, &OperationCoordinator::operationRejected);

        std::mutex hold_m;
        std::condition_variable hold_cv;
        bool release_worker = false;

        OperationCoordinator::TaskSpec spec;
        spec.operation_type = "copy";
        spec.project_id = ctx.project_id;
        spec.initial_total_files = static_cast<std::int64_t>(src_files.size());
        spec.work_fn = [&](const EngineProgressSink& sink) -> OperationOutcome {
            {
                std::unique_lock lk(hold_m);
                hold_cv.wait_for(lk, std::chrono::seconds(2), [&]() { return release_worker; });
            }
            auto plan = FilesystemEngine::planCopyOrImport(src_files, ws, ctx);
            return FilesystemEngine::executeCopyPlan(*plan, CollisionChoice::Cancel, nullptr, &sink);
        };

        const auto op_id = coord.submit(std::move(spec), true);
        QVERIFY(op_id.has_value());
        QVERIFY(coord.isBusy());

        // Second submission with reject_if_busy = true MUST be rejected immediately!
        OperationCoordinator::TaskSpec spec2;
        spec2.operation_type = "rename";
        spec2.project_id = ctx.project_id;
        spec2.work_fn = [](const EngineProgressSink&) { return OperationOutcome{true}; };
        QVERIFY(!coord.submit(std::move(spec2), true).has_value());
        QCOMPARE(spy_rej.count(), 1);

        {
            std::lock_guard lk(hold_m);
            release_worker = true;
        }
        hold_cv.notify_all();

        QTRY_COMPARE_WITH_TIMEOUT(spy_done.count(), 1, 5000);
        QVERIFY(!coord.isBusy());
        QVERIFY(spy_prog.count() >= 2);

        const auto final_prog = spy_done.at(0).at(0).value<OperationProgress>();
        const auto final_out = spy_done.at(0).at(1).value<OperationOutcome>();
        QVERIFY(final_out.ok);
        QCOMPARE(final_prog.current_phase, OperationPhase::Completed);
        QCOMPARE(final_prog.completed_files, std::int64_t(12));
        QCOMPARE(final_prog.percent(), 100);

        coord.shutdown();
        thumbs.shutdown();
        watcher.stop();
    }

    void testWorkspaceRootRenameAndProtection() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws_old = base + IAO_P(L"\\MyWorkspace");
        const std::wstring ws_collision = base + IAO_P(L"\\ExistingDir");
        std::filesystem::create_directories(ws_old + IAO_P(L"\\Sprites"));
        std::filesystem::create_directories(base + IAO_P(L"\\.MyWorkspace.iao-recovery"));  // sibling (PT-AUD-001)
        std::filesystem::create_directories(ws_collision);
        writeTestPng(ws_old + IAO_P(L"\\Sprites\\hero.png"), 16, 16, Qt::red);

        // Reject invalid names / path traversal / collisions / filesystem roots
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(ws_old, L"").ok);
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(ws_old, L"../evil").ok);
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(ws_old, L"CON").ok);
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(ws_old, L"ExistingDir").ok);
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(IAO_P(L"C:\\"), L"RenamedDrive").ok);
        QVERIFY(std::filesystem::exists(ws_old));

        // Valid rename moves directory and recovery folder on disk
        const auto res = FilesystemEngine::renameWorkspaceRoot(ws_old, L"PixelTrunk_WS");
        QVERIFY2(res.ok, res.message.c_str());
        const std::wstring ws_new = base + IAO_P(L"\\PixelTrunk_WS");
        QVERIFY(!std::filesystem::exists(ws_old));
        QVERIFY(std::filesystem::exists(ws_new + IAO_P(L"\\Sprites\\hero.png")));
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\.PixelTrunk_WS.iao-recovery")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\.MyWorkspace.iao-recovery")));

        // Protected-root deletion restrictions remain intact on renamed Workspace root
        ProjectRootsContext ctx;
        ctx.project_id = "proj-ws-rename";
        ctx.workspace_root = ws_new;
        auto journal = DurableRecoveryJournal::forWorkspace(ws_new, ctx.project_id);
        QVERIFY(journal != nullptr);
        QVERIFY(!FilesystemEngine::managedDeleteFolder(ws_new, ctx, *journal).ok);
    }
};

QTEST_MAIN(TestFsUndoJournal)
#include "test_fs_undo_journal.moc"
