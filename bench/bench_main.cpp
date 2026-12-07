#include "core/directory_scanner.hpp"
#include "core/filesystem_engine.hpp"
#include "core/recovery_journal.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/undo_manager.hpp"
#include "platform/windows_platform.hpp"
#include "ui/main_window.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"
#ifdef _WIN32
#include <QFile>
#include <psapi.h>
#endif

#include <QApplication>
#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace iao;
using namespace iao::ui;
using SteadyClock = std::chrono::steady_clock;

namespace {

double elapsedMs(SteadyClock::time_point start) {
    return std::chrono::duration<double, std::milli>(SteadyClock::now() - start).count();
}

struct MemorySample {
    double working_set_mb = 0.0;
    double peak_working_set_mb = 0.0;
};

MemorySample queryProcessMemoryMb() {
    MemorySample out;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        out.working_set_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        out.peak_working_set_mb = static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
#else
    // VmRSS / VmHWM from /proc/self/status are the Linux equivalents of the working set and its peak.
    QFile f(QStringLiteral("/proc/self/status"));
    if (f.open(QIODevice::ReadOnly)) {
        for (const QByteArray& line : f.readAll().split('\n')) {
            const auto kb = [&line]() { return line.simplified().split(' ').value(1).toDouble() / 1024.0; };
            if (line.startsWith("VmRSS:")) out.working_set_mb = kb();
            else if (line.startsWith("VmHWM:")) out.peak_working_set_mb = kb();
        }
    }
#endif
    return out;
}

void generateBenchmarkDataset(
    int total_count,
    const std::wstring& ws_root,
    const std::wstring& src_root) {
    // Synthesize 4 realistic template PNGs (32x32 RGBA, 64x64 RGBA, 128x128 RGB, 48x48 RGBA) matching benchmark_rc62.py
    std::vector<std::string> templates(4);
    const int dims[4] = {32, 64, 128, 48};
    for (int t = 0; t < 4; ++t) {
        QImage img(dims[t], dims[t], (t == 2) ? QImage::Format_RGB888 : QImage::Format_RGBA8888);
        for (int y = 0; y < dims[t]; ++y) {
            for (int x = 0; x < dims[t]; ++x) {
                img.setPixelColor(x, y, QColor((x * 7 + t * 40) & 255, (y * 11 + t * 30) & 255, ((x ^ y) * 5) & 255, (t == 2) ? 255 : 220));
            }
        }
        QByteArray ba;
        QBuffer buf(&ba);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        templates[static_cast<std::size_t>(t)].assign(ba.constData(), static_cast<std::size_t>(ba.size()));
    }

    const int ws_count = (total_count * 80) / 100;
    const int src_count = total_count - ws_count;

    const std::wstring ws_subs[4] = {
        ws_root + L"\\Sprites",
        ws_root + L"\\Tiles",
        ws_root + L"\\UI",
        ws_root + L"\\Props",
    };
    for (const auto& d : ws_subs) std::filesystem::create_directories(d);
    std::filesystem::create_directories(src_root + L"\\PackA");
    std::filesystem::create_directories(ws_root + L"\\MoveDest");

    for (int i = 0; i < ws_count; ++i) {
        wchar_t leaf[64];
        std::swprintf(leaf, 64, L"\\ws_asset_%05d.png", i);
        const std::wstring p = ws_subs[i % 4] + leaf;
        const std::string& bytes = templates[static_cast<std::size_t>(i % 4)];
        std::ofstream ofs(std::filesystem::path(p), std::ios::binary);
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    for (int i = 0; i < src_count; ++i) {
        wchar_t leaf[64];
        std::swprintf(leaf, 64, L"\\src_asset_%05d.png", i);
        const std::wstring p = src_root + L"\\PackA" + leaf;
        const std::string& bytes = templates[static_cast<std::size_t>(i % 4)];
        std::ofstream ofs(std::filesystem::path(p), std::ios::binary);
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
}

QJsonArray runWorkerCountSweep(const std::vector<AssetEntry>& sample_assets) {
    QJsonArray arr;
    const unsigned int counts[] = {1, 2, 4, ThumbnailPipeline::chooseOptimalWorkerCount(), 8};
    std::vector<unsigned int> tested;

    for (unsigned int wc : counts) {
        if (std::find(tested.begin(), tested.end(), wc) != tested.end()) continue;
        tested.push_back(wc);

        ThumbnailPipeline pipe(96ULL * 1024ULL * 1024ULL, wc);
        int received = 0;
        const int target = static_cast<int>(sample_assets.size());
        QObject::connect(&pipe, &ThumbnailPipeline::batchReady, [&received](const std::vector<ThumbnailDecodedItem>& b) {
            received += static_cast<int>(b.size());
        });

        std::vector<ThumbnailRequest> reqs;
        reqs.reserve(sample_assets.size());
        for (const auto& a : sample_assets) {
            ThumbnailRequest r;
            r.asset_id = a.id;
            r.path = a.path;
            r.path_cf = a.path_cf;
            r.identity = a.identity;
            r.size_bytes = a.size_bytes;
            r.mtime_100ns = a.mtime_100ns;
            r.bucket_px = 256;
            r.priority = ThumbnailPriority::VisibleViewport;
            reqs.push_back(std::move(r));
        }

        const auto t0 = SteadyClock::now();
        pipe.submitViewportRequests(reqs, {});
        while (received < target && elapsedMs(t0) < 15000.0) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        const double ms = elapsedMs(t0);
        pipe.shutdown();

        QJsonObject obj;
        obj.insert("workers", static_cast<int>(wc));
        obj.insert("decoded_items", received);
        obj.insert("elapsed_ms", std::round(ms * 100.0) / 100.0);
        obj.insert("items_per_sec", ms > 0.0 ? std::round((received * 1000.0 / ms) * 10.0) / 10.0 : 0.0);
        arr.push_back(obj);
    }
    return arr;
}

QJsonObject runScaleBenchmark(int asset_count, int op_count, QJsonArray* out_worker_sweep = nullptr) {
    QTemporaryDir tmp;
    const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
    const std::wstring data_dir = base + L"\\Data";
    const std::wstring ws_dir = base + L"\\Workspace";
    const std::wstring src_dir = base + L"\\Source";
    std::filesystem::create_directories(data_dir);

    generateBenchmarkDataset(asset_count, ws_dir, src_dir);

    // Pre-seed projects.json so MainWindow cold startup includes opening & indexing the project
    {
        ProjectRegistry seed_reg(data_dir + L"\\projects.json");
        seed_reg.create("BenchProject", ws_dir, {src_dir});
    }

    AppStartupOptions opts;
    opts.data_dir = data_dir;
    opts.allow_rc62_import_prompt = false;

    // 1. Cold Startup + Initial Async Scan to Ready
    const auto t_cold = SteadyClock::now();
    auto win = std::make_unique<MainWindow>(opts);
    win->show();
    while (win->assetIndex().snapshot()->assets.size() < static_cast<std::size_t>(asset_count) &&
           elapsedMs(t_cold) < 15000.0) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
    }
    const double cold_startup_ms = elapsedMs(t_cold);
    const int indexed_at_show = static_cast<int>(win->assetIndex().snapshot()->assets.size());

    // 2. Warm Full Scan (FindFirstFileExW LARGE_FETCH + header probe + IndexSnapshot build)
    const auto t_warm = SteadyClock::now();
    win->refreshCurrentProjectSync();
    const double warm_scan_ms = elapsedMs(t_warm);

    // 3. Thumbnail Decode Throughput (up to 400 items on dedicated pipeline without racing initial window paint)
    const auto snap0 = win->assetIndex().snapshot();
    const int thumb_n = std::min<int>(400, static_cast<int>(snap0->assets.size()));
    std::vector<AssetEntry> thumb_sample(snap0->assets.begin(), snap0->assets.begin() + thumb_n);

    if (out_worker_sweep != nullptr && asset_count == 1000) {
        *out_worker_sweep = runWorkerCountSweep(thumb_sample);
    }

    int decoded_cnt = 0;
    double thumb_ms = 0.0;
    {
        ThumbnailPipeline bench_pipe(ThumbnailPipeline::kDefaultMaxCacheBytes, 0);
        QObject::connect(
            &bench_pipe,
            &ThumbnailPipeline::batchReady,
            [&decoded_cnt](const std::vector<ThumbnailDecodedItem>& b) {
                decoded_cnt += static_cast<int>(b.size());
            });

        std::vector<ThumbnailRequest> treqs;
        treqs.reserve(static_cast<std::size_t>(thumb_n));
        for (const auto& a : thumb_sample) {
            ThumbnailRequest r;
            r.asset_id = a.id;
            r.path = a.path;
            r.path_cf = a.path_cf;
            r.identity = a.identity;
            r.size_bytes = a.size_bytes;
            r.mtime_100ns = a.mtime_100ns;
            r.bucket_px = 256;
            r.priority = ThumbnailPriority::VisibleViewport;
            treqs.push_back(std::move(r));
        }
        const auto t_thumb = SteadyClock::now();
        bench_pipe.submitViewportRequests(treqs, {});
        while (decoded_cnt < thumb_n && elapsedMs(t_thumb) < 15000.0) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        }
        thumb_ms = elapsedMs(t_thumb);
        bench_pipe.shutdown();
    }
    const double thumb_ips = thumb_ms > 0.0 ? (decoded_cnt * 1000.0 / thumb_ms) : 0.0;

    // 4. Show All Assets View
    const auto t_all = SteadyClock::now();
    emit win->breadcrumbBar()->allAssetsToggled(true);
    QCoreApplication::processEvents();
    const double show_all_ms = elapsedMs(t_all);

    // Collect N_op Workspace assets in Sprites/Tiles/UI/Props
    std::vector<AssetId> op_ids;
    std::vector<std::wstring> op_paths;
    op_ids.reserve(static_cast<std::size_t>(op_count));
    op_paths.reserve(static_cast<std::size_t>(op_count));
    for (int r = 0; r < win->gridModel()->rowCount() && static_cast<int>(op_ids.size()) < op_count; ++r) {
        const AssetEntry* a = win->gridModel()->assetAtRow(r);
        if (a && a->scope == ScopeKind::Workspace) {
            op_ids.push_back(a->id);
            op_paths.push_back(a->path);
        }
    }

    // 5. Select N_op Assets
    const auto t_sel = SteadyClock::now();
    win->gridPanel()->restoreSelectedAssetIds(op_ids);
    QCoreApplication::processEvents();
    const double select_ms = elapsedMs(t_sel);

    // 6. Search Filter Responsiveness across full library
    FilterCriteria fc;
    fc.query = "asset_0001";
    const auto t_search = SteadyClock::now();
    win->filterBar()->applyCriteria(fc, true);
    QCoreApplication::processEvents();
    const double search_ms = elapsedMs(t_search);
    win->filterBar()->clearAllFilters(true);
    win->gridPanel()->restoreSelectedAssetIds(op_ids);

    // 7. Ctrl+X Pending Cut for N_op Assets
    const auto t_cut = SteadyClock::now();
    win->actionCutSelected();
    const double ctrl_x_ms = elapsedMs(t_cut);
    win->actionCancelCut();

    // Context + Journal for measured mutation operations
    ProjectRootsContext ctx;
    ctx.project_id = win->projectRegistry().activeId();
    ctx.workspace_root = platform::canonicalPath(ws_dir, true).value();
    ctx.source_roots = {platform::canonicalPath(src_dir, true).value()};

    // 8. Batch Rename Preview (N_op)
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> dir_cache;
    for (const auto& p : op_paths) {
        const std::wstring pd = platform::normalizeSeparators(std::filesystem::path(p).parent_path().wstring());
        const std::wstring pcf = platform::caseFold(pd);
        if (!dir_cache.contains(pcf)) {
            dir_cache.emplace(pcf, FilesystemEngine::enumerateDirectoryCaseFolded(pd));
        }
    }
    const auto t_prev = SteadyClock::now();
    const auto preview = FilesystemEngine::buildAndValidateBatchRename(op_paths, L"renamed_item", ctx, &dir_cache);
    const double bren_preview_ms = elapsedMs(t_prev);

    // GUI event-loop stall monitor helper while background OperationCoordinator executes
    auto runCoordinatedAndMeasureStall = [&](OperationCoordinator::TaskSpec spec, double& out_max_stall_ms) -> OperationOutcome {
        bool finished = false;
        OperationOutcome final_out;
        spec.on_complete_gui = [&](const OperationOutcome& o) {
            final_out = o;
            finished = true;
        };
        out_max_stall_ms = 0.0;
        auto last_tick = SteadyClock::now();
        win->coordinator().submit(std::move(spec), true);
        while (!finished) {
            const auto before = SteadyClock::now();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
            const auto after = SteadyClock::now();
            const double step_ms = std::chrono::duration<double, std::milli>(after - before).count();
            out_max_stall_ms = std::max(out_max_stall_ms, step_ms);
            last_tick = after;
        }
        return final_out;
    };

    double max_gui_stall_ms = 0.0;
    double op_stall = 0.0;

    // 9. Batch Rename Execute (N_op) via OperationCoordinator
    const auto t_bren = SteadyClock::now();
    OperationCoordinator::TaskSpec bren_spec;
    bren_spec.operation_type = "batch_rename";
    bren_spec.project_id = ctx.project_id;
    bren_spec.initial_total_files = static_cast<std::int64_t>(preview.plan.size());
    bren_spec.work_fn = [&](const EngineProgressSink& sink) {
        auto j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        std::vector<UndoableRenameOrMoveItem> uitems;
        auto out = FilesystemEngine::executeBatchRename(preview.plan, ctx, *j, &uitems, &sink);
        if (out.ok) {
            win->undoManager().recordRename(ctx.project_id, std::move(uitems));
            win->metadataRepo().applyPathUpdates(ctx.project_id, out.metadata_updates);
        }
        return out;
    };
    const auto bren_out = runCoordinatedAndMeasureStall(std::move(bren_spec), op_stall);
    const double bren_exec_ms = elapsedMs(t_bren);
    max_gui_stall_ms = std::max(max_gui_stall_ms, op_stall);

    // 10. Post-Operation Refresh
    const auto t_ref = SteadyClock::now();
    win->refreshCurrentProjectSync();
    const double post_op_refresh_ms = elapsedMs(t_ref);

    // 11. Undo Batch Rename (N_op)
    const auto t_uren = SteadyClock::now();
    OperationCoordinator::TaskSpec uren_spec;
    uren_spec.operation_type = "undo_rename";
    uren_spec.project_id = ctx.project_id;
    uren_spec.work_fn = [&](const EngineProgressSink& sink) {
        auto j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        auto out = win->undoManager().undoLast(ctx, *j, &sink);
        if (out.ok) win->metadataRepo().applyPathUpdates(ctx.project_id, out.metadata_updates);
        return out;
    };
    const auto uren_out = runCoordinatedAndMeasureStall(std::move(uren_spec), op_stall);
    const double undo_rename_ms = elapsedMs(t_uren);
    max_gui_stall_ms = std::max(max_gui_stall_ms, op_stall);

    // 12. Same-Volume Move (N_op) into Workspace\MoveDest
    PendingCutManager move_cut;
    move_cut.beginFileCut(op_paths, ctx);
    const std::wstring move_dest = ctx.workspace_root + L"\\MoveDest";

    const auto t_mv = SteadyClock::now();
    OperationCoordinator::TaskSpec mv_spec;
    mv_spec.operation_type = "move";
    mv_spec.project_id = ctx.project_id;
    mv_spec.initial_total_files = static_cast<std::int64_t>(move_cut.files().size());
    mv_spec.work_fn = [&](const EngineProgressSink& sink) {
        auto j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        std::vector<UndoableRenameOrMoveItem> uitems;
        auto out = FilesystemEngine::executeMoveFiles(
            move_cut.files(),
            move_dest,
            ctx,
            *j,
            [](const auto&, const auto&) { return CollisionChoice::RenameCopy; },
            &uitems,
            &sink);
        if (out.ok) {
            win->undoManager().recordMove(ctx.project_id, std::move(uitems));
            win->metadataRepo().applyPathUpdates(ctx.project_id, out.metadata_updates);
        }
        return out;
    };
    const auto mv_out = runCoordinatedAndMeasureStall(std::move(mv_spec), op_stall);
    const double same_vol_move_ms = elapsedMs(t_mv);
    max_gui_stall_ms = std::max(max_gui_stall_ms, op_stall);

    // 13. Undo Move (N_op)
    const auto t_umv = SteadyClock::now();
    OperationCoordinator::TaskSpec umv_spec;
    umv_spec.operation_type = "undo_move";
    umv_spec.project_id = ctx.project_id;
    umv_spec.work_fn = [&](const EngineProgressSink& sink) {
        auto j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        auto out = win->undoManager().undoLast(ctx, *j, &sink);
        if (out.ok) win->metadataRepo().applyPathUpdates(ctx.project_id, out.metadata_updates);
        return out;
    };
    const auto umv_out = runCoordinatedAndMeasureStall(std::move(umv_spec), op_stall);
    const double undo_move_ms = elapsedMs(t_umv);
    max_gui_stall_ms = std::max(max_gui_stall_ms, op_stall);

    // 14. Process Memory Footprint & Clean Shutdown
    const MemorySample mem = queryProcessMemoryMb();

    const auto t_close = SteadyClock::now();
    win->close();
    win.reset();
    const double shutdown_ms = elapsedMs(t_close);

    auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
    QJsonObject res;
    res.insert("asset_count", asset_count);
    res.insert("op_count", static_cast<int>(op_paths.size()));
    res.insert("cold_startup_ms", r2(cold_startup_ms));
    res.insert("indexed_assets_at_show", indexed_at_show);
    res.insert("warm_full_scan_ms", r2(warm_scan_ms));
    res.insert("thumbnail_decode_items", decoded_cnt);
    res.insert("thumbnail_decode_ms", r2(thumb_ms));
    res.insert("thumbnail_items_per_sec", std::round(thumb_ips * 10.0) / 10.0);
    res.insert("show_all_assets_ms", r2(show_all_ms));
    res.insert("select_ms", r2(select_ms));
    res.insert("search_filter_ms", r2(search_ms));
    res.insert("ctrl_x_ms", r2(ctrl_x_ms));
    res.insert("batch_rename_preview_ms", r2(bren_preview_ms));
    res.insert("batch_rename_exec_ms", r2(bren_exec_ms));
    res.insert("batch_rename_ok", bren_out.ok);
    res.insert("post_op_refresh_ms", r2(post_op_refresh_ms));
    res.insert("undo_rename_ms", r2(undo_rename_ms));
    res.insert("undo_rename_ok", uren_out.ok);
    res.insert("same_vol_move_ms", r2(same_vol_move_ms));
    res.insert("same_vol_move_ok", mv_out.ok);
    res.insert("undo_move_ms", r2(undo_move_ms));
    res.insert("undo_move_ok", umv_out.ok);
    res.insert("max_gui_stall_ms", r2(max_gui_stall_ms));
    res.insert("working_set_mb", r2(mem.working_set_mb));
    res.insert("peak_working_set_mb", r2(mem.peak_working_set_mb));
    res.insert("shutdown_ms", r2(shutdown_ms));
    return res;
}

}  // namespace

int main(int argc, char* argv[]) {
    platform::hardenProcessDllSearchOrder();
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    std::cout << "=== Indie Asset Organizer Native — Performance Benchmark Suite ===\n";

    QJsonArray scale_results;
    QJsonArray worker_sweep;

    const std::pair<int, int> scales[3] = {
        {100, 80},
        {1000, 800},
        {10000, 1000},
    };

    for (const auto& [total_n, op_n] : scales) {
        std::cout << "Running scale N=" << total_n << " (N_op=" << op_n << ")...\n" << std::flush;
        const QJsonObject r = runScaleBenchmark(total_n, op_n, (total_n == 1000) ? &worker_sweep : nullptr);
        scale_results.push_back(r);
        std::cout << "  cold_startup=" << r.value("cold_startup_ms").toDouble() << "ms"
                  << " | warm_scan=" << r.value("warm_full_scan_ms").toDouble() << "ms"
                  << " | ctrl_x=" << r.value("ctrl_x_ms").toDouble() << "ms"
                  << " | rename=" << r.value("batch_rename_exec_ms").toDouble() << "ms"
                  << " | undo_ren=" << r.value("undo_rename_ms").toDouble() << "ms"
                  << " | move=" << r.value("same_vol_move_ms").toDouble() << "ms"
                  << " | undo_mv=" << r.value("undo_move_ms").toDouble() << "ms"
                  << " | ram=" << r.value("working_set_mb").toDouble() << "MB\n" << std::flush;
    }

    QJsonObject root;
    root.insert("native_benchmarks", scale_results);
    root.insert("thumbnail_worker_sweep_400", worker_sweep);
    root.insert("optimal_workers_selected", static_cast<int>(ThumbnailPipeline::chooseOptimalWorkerCount()));

    const QByteArray json_bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (argc > 1) {
        const std::wstring out_path = platform::utf8ToWide(argv[1]);
        platform::atomicWriteFile(out_path, std::string_view(json_bytes.constData(), static_cast<std::size_t>(json_bytes.size())));
        std::cout << "Saved JSON benchmark report to: " << argv[1] << "\n";
    } else {
        std::cout << json_bytes.constData() << "\n";
    }
    return 0;
}
