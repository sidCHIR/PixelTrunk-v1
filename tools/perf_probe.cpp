// Performance probe (development only, built with -DPIXELTRUNK_BUILD_FUZZ=ON): drives the real main window over a
// generated library and prints timings, so optimisations are measured, not guessed.
//
//   perf_probe <data-dir> <workspace> <source-pack> [search-text]
//
// Prints: window constructed, project indexed, first viewport thumbnails, all background thumbnails, search
// round-trips, resident memory after each stage, and CPU used while idle for 3 s.
#include "ui/sidebar.hpp"
#include "platform/windows_platform.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "ui/asset_grid.hpp"
#include "ui/filter_bar.hpp"
#include "ui/main_window.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTest>

#include <cstdio>
#include <ctime>

using namespace iao;
using namespace iao::ui;

namespace {
long rssMb() {
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    for (const QByteArray& line : f.readAll().split('\n'))
        if (line.startsWith("VmRSS:")) return line.mid(6).trimmed().split(' ').first().toLong() / 1024;
    return -1;
}
double cpuSeconds() { return static_cast<double>(std::clock()) / CLOCKS_PER_SEC; }
}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (argc < 4) return 2;
    const std::wstring data = QString::fromLocal8Bit(argv[1]).toStdWString(), ws = QString::fromLocal8Bit(argv[2]).toStdWString(),
                       src = QString::fromLocal8Bit(argv[3]).toStdWString();
    const QString query = argc > 4 ? QString::fromLocal8Bit(argv[4]) : QStringLiteral("chest");
    QElapsedTimer t;
    t.start();
    AppStartupOptions o;
    o.data_dir = data;
    o.allow_rc62_import_prompt = false;
    MainWindow win(o);
    win.resize(1440, 900);
    win.show();
    QApplication::processEvents();
    std::printf("window_ready_ms %lld rss_mb %ld\n", t.elapsed(), rssMb());

    t.restart();
    const bool existing = win.projectRegistry().active() != nullptr;
    if (!existing) win.createAndActivateProject("Perf", ws, {src});
    // Indexed = the snapshot holds every asset and the coordinator is idle.
    // Indexed = the asset count has stopped growing (the scan publishes in batches).
    std::size_t n = 0;
    for (int stable = 0; stable < 40 && t.elapsed() < 120000;) {
        const auto snap = win.assetIndex().snapshot();
        const std::size_t now = snap ? snap->assets.size() : 0;
        stable = (now > 0 && now == n) ? stable + 1 : 0;
        n = now;
        QTest::qWait(5);
    }
    const qint64 indexed_ms = t.elapsed() - 200;  // minus the 40 x 5 ms stability window
    std::printf("%s_ms %lld assets %zu rss_mb %ld\n", existing ? "reopen_indexed" : "indexed", indexed_ms, n, rssMb());

    // Show the whole Source in the grid (recursive browsing), as a user clicking the Source root would.
    {
        const auto snap = win.assetIndex().snapshot();
        const std::wstring canon = platform::canonicalPath(src, true).value_or(src);
        const FolderEntry* f = snap ? snap->findFolderByPath(canon) : nullptr;
        if (!f) { std::printf("source folder not found\n"); return 3; }
        emit win.sidebar()->folderSelected(f->id);
        QTest::qWait(50);
    }
    auto* delegate = qobject_cast<AssetCardDelegate*>(win.gridPanel()->view()->itemDelegate());
    const std::uint16_t bucket = delegate ? delegate->thumbBucket() : 256;
    std::printf("grid_rows %d bucket %d\n", win.gridModel()->rowCount(), bucket);

    t.restart();
    // First thumbnails: the visible rows have pixmaps.
    auto visibleReady = [&]() {
        auto* model = win.gridModel();
        // The tiles currently inside the viewport (only those are decoded first).
        QListView* v = win.gridPanel()->view();
        int rows = 0, have = 0;
        while (rows < model->rowCount() && v->visualRect(v->model()->index(rows, 0)).intersects(v->viewport()->rect())) ++rows;
        for (int i = 0; i < rows; ++i)
            if (const AssetEntry* a = model->assetAtRow(i); a && !win.thumbnailPipeline().lookupCached(*a, bucket).isNull()) ++have;
        return rows > 0 && have >= rows * 9 / 10;
    };
    while (!visibleReady() && t.elapsed() < 60000) {
        QTest::qWait(5);
    }
    std::printf("first_screen_thumbnails_ms %lld\n", t.elapsed());
    while (win.thumbnailPipeline().backgroundPending() > 0 && t.elapsed() < 600000) QTest::qWait(20);
    std::printf("all_thumbnails_ms %lld rss_mb %ld\n", t.elapsed(), rssMb());

    // Search: type, then wait until the grid shows the filtered result.
    for (int i = 0; i < 3; ++i) {
        t.restart();
        const int before = win.gridModel()->rowCount();
        win.filterBar()->setSearchText(i % 2 ? QString() : query);
        while (win.gridModel()->rowCount() == before && t.elapsed() < 5000) QTest::qWait(1);
        std::printf("search_%s_ms %lld rows %d\n", i % 2 ? "clear" : "query", t.elapsed(), win.gridModel()->rowCount());
    }

    const double c0 = cpuSeconds();
    QTest::qWait(3000);
    std::printf("idle_cpu_percent %.1f rss_mb %ld\n", (cpuSeconds() - c0) / 3.0 * 100.0, rssMb());
    return 0;
}
