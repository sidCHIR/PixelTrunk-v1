#include "core/blender_bridge.hpp"

#include "unreal_export_py.h"  // generated at configure time from resources/blender/unreal_export.py

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <set>

#ifdef _WIN32
#include <windows.h>
#endif

namespace iao {

namespace {

// blender.exe is a console program: without this, Windows flashes a console window for every run.
void hideConsole(QProcess& p) {
#ifdef _WIN32
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
#else
    (void)p;
#endif
}

QString q(const std::wstring& s) { return QString::fromStdWString(s); }

std::string versionIn(const QString& text) {
    static const QRegularExpression re(QStringLiteral("(\\d+\\.\\d+(?:\\.\\d+)?)"));
    const auto m = re.match(text);
    return m.hasMatch() ? m.captured(1).toStdString() : std::string();
}

std::vector<int> versionParts(const std::string& v) {
    std::vector<int> out;
    for (const QString& p : QString::fromStdString(v).split(QLatin1Char('.'), Qt::SkipEmptyParts)) out.push_back(p.toInt());
    while (out.size() < 3) out.push_back(0);
    return out;
}

QStringList toStrings(const QJsonValue& v) {
    QStringList out;
    for (const auto& e : v.toArray()) out << e.toString();
    return out;
}

std::vector<std::string> toStd(const QStringList& l) {
    std::vector<std::string> out;
    out.reserve(static_cast<std::size_t>(l.size()));
    for (const auto& s : l) out.push_back(s.toStdString());
    return out;
}

QString tail(const QByteArray& b, int max_chars = 3000) {
    QString s = QString::fromUtf8(b);
    if (s.size() > max_chars) s = s.right(max_chars);
    return s.trimmed();
}

}  // namespace

std::string unrealExportScript() { return std::string(reinterpret_cast<const char*>(kUnrealExportPy), sizeof(kUnrealExportPy)); }

bool blenderVersionSupported(const std::string& version) {
    if (version.empty()) return true;  // unknown: let Blender try
    const auto p = versionParts(version);
    return p[0] > 2 || (p[0] == 2 && p[1] >= 80);
}

std::vector<BlenderInstall> findBlenderInstalls() {
    std::vector<BlenderInstall> found;
    std::set<QString> seen;
    auto add = [&](const QString& exe, const char* where) {
        const QFileInfo fi(exe);
        if (!fi.exists() || !fi.isFile()) return;
        const QString canon = fi.canonicalFilePath().isEmpty() ? fi.absoluteFilePath() : fi.canonicalFilePath();
#ifdef _WIN32
        if (!seen.insert(canon.toLower()).second) return;
#else
        if (!fi.isExecutable() || !seen.insert(canon).second) return;
#endif
        BlenderInstall b;
        b.exe = QDir::toNativeSeparators(fi.absoluteFilePath()).toStdWString();
        b.version = versionIn(fi.absolutePath().section(QLatin1Char('/'), -1));
        b.where = where;
        found.push_back(std::move(b));
    };
    auto addEach = [&](const QString& parent, const QString& name_filter, const QString& exe_name, const char* where) {
        const QDir d(parent);
        if (!d.exists()) return;
        for (const QString& sub : d.entryList({name_filter}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed))
            add(d.filePath(sub + QLatin1Char('/') + exe_name), where);
    };
    const QString on_path = QStandardPaths::findExecutable(QStringLiteral("blender"));
    if (!on_path.isEmpty()) add(on_path, "PATH");
#ifdef _WIN32
    const auto env = QProcessEnvironment::systemEnvironment();
    for (const QString& var : {QStringLiteral("ProgramW6432"), QStringLiteral("ProgramFiles"), QStringLiteral("ProgramFiles(x86)")}) {
        const QString pf = env.value(var);
        if (pf.isEmpty()) continue;
        addEach(QDir::fromNativeSeparators(pf) + QStringLiteral("/Blender Foundation"), QStringLiteral("Blender*"), QStringLiteral("blender.exe"),
                "Program Files");
        add(QDir::fromNativeSeparators(pf) + QStringLiteral("/Steam/steamapps/common/Blender/blender.exe"), "Steam");
    }
    const QString local = env.value(QStringLiteral("LOCALAPPDATA"));
    if (!local.isEmpty())
        addEach(QDir::fromNativeSeparators(local) + QStringLiteral("/Programs/Blender Foundation"), QStringLiteral("Blender*"),
                QStringLiteral("blender.exe"), "Program Files");
#else
    const QString home = QDir::homePath();
    for (const QString& p : {QStringLiteral("/usr/bin/blender"), QStringLiteral("/usr/local/bin/blender"), QStringLiteral("/snap/bin/blender")})
        add(p, p.startsWith(QStringLiteral("/snap")) ? "Snap" : "System");
    add(QStringLiteral("/var/lib/flatpak/exports/bin/org.blender.Blender"), "Flatpak");
    add(home + QStringLiteral("/.local/share/flatpak/exports/bin/org.blender.Blender"), "Flatpak");
    add(home + QStringLiteral("/.steam/steam/steamapps/common/Blender/blender"), "Steam");
    add(home + QStringLiteral("/.local/share/Steam/steamapps/common/Blender/blender"), "Steam");
    add(home + QStringLiteral("/.local/bin/blender"), "Home");
    addEach(home, QStringLiteral("blender*"), QStringLiteral("blender"), "Home");
    addEach(home + QStringLiteral("/Applications"), QStringLiteral("blender*"), QStringLiteral("blender"), "Home");
    addEach(QStringLiteral("/opt"), QStringLiteral("blender*"), QStringLiteral("blender"), "/opt");
#endif
    std::stable_sort(found.begin(), found.end(), [](const BlenderInstall& a, const BlenderInstall& b) {
        return versionParts(a.version) > versionParts(b.version);
    });
    return found;
}

std::optional<std::string> probeBlenderVersion(const std::wstring& exe, int timeout_ms) {
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    hideConsole(p);
    p.start(q(exe), {QStringLiteral("--factory-startup"), QStringLiteral("--version")});
    if (!p.waitForStarted(10000)) return std::nullopt;
    if (!p.waitForFinished(timeout_ms)) {
        p.kill();
        p.waitForFinished(2000);
        return std::nullopt;
    }
    const QString out = QString::fromUtf8(p.readAll());
    static const QRegularExpression re(QStringLiteral("Blender\\s+(\\d+\\.\\d+(?:\\.\\d+)?)"));
    const auto m = re.match(out);
    if (!m.hasMatch()) return std::nullopt;
    return m.captured(1).toStdString();
}

BlendConversion convertBlendForUnreal(const std::wstring& blender_exe, const std::wstring& blend_path, const std::wstring& out_dir,
                                      const std::wstring& work_dir, const UnrealFbxOptions& o, const std::vector<std::string>& taken_names,
                                      const std::function<bool()>& cancelled, int timeout_ms) {
    BlendConversion r;
    r.blend = blend_path;
    if (!QFileInfo::exists(q(blend_path))) {
        r.error = "The .blend file is missing.";
        return r;
    }
    if (blender_exe.empty() || !QFileInfo::exists(q(blender_exe))) {
        r.error = "Blender wasn't found. Install Blender (free, blender.org) or choose where blender is.";
        return r;
    }
    // Scratch folder for the job, the script and the report. Inside the app's data folder so a sandboxed
    // (Flatpak/Snap) Blender can see it.
    const QString job_dir = QDir(q(work_dir)).filePath(QStringLiteral("blender-job-") + QUuid::createUuid().toString(QUuid::Id128).left(12));
    if (!QDir().mkpath(job_dir) || !QDir().mkpath(q(out_dir))) {
        r.error = "Couldn't create the working folders for the conversion.";
        return r;
    }
    struct Cleanup {
        QString dir;
        ~Cleanup() { QDir(dir).removeRecursively(); }
    } cleanup{job_dir};

    const QString script = QDir(job_dir).filePath(QStringLiteral("pixeltrunk_unreal_export.py"));
    const QString job_file = QDir(job_dir).filePath(QStringLiteral("job.json"));
    const QString report_file = QDir(job_dir).filePath(QStringLiteral("report.json"));
    {
        QFile f(script);
        const std::string s = unrealExportScript();
        if (!f.open(QIODevice::WriteOnly) || f.write(s.data(), static_cast<qint64>(s.size())) != static_cast<qint64>(s.size())) {
            r.error = "Couldn't write the export script.";
            return r;
        }
    }
    {
        QJsonObject job;
        job[QStringLiteral("out_dir")] = q(out_dir);
        job[QStringLiteral("report")] = report_file;
        job[QStringLiteral("base_name")] = QFileInfo(q(blend_path)).completeBaseName();
        job[QStringLiteral("per_object")] = o.per_object;
        job[QStringLiteral("prefixes")] = o.prefixes;
        job[QStringLiteral("triangulate")] = o.triangulate;
        job[QStringLiteral("apply_modifiers")] = o.apply_modifiers;
        job[QStringLiteral("animations")] = o.animations;
        job[QStringLiteral("embed_textures")] = o.embed_textures;
        QJsonArray taken;
        for (const auto& t : taken_names) taken.append(QString::fromStdString(t));
        job[QStringLiteral("taken")] = taken;
        QFile f(job_file);
        if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(job).toJson()) <= 0) {
            r.error = "Couldn't write the conversion job.";
            return r;
        }
    }

    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    // Blender brings its own Python: a user's PYTHONPATH/PYTHONHOME would break it.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("PYTHONPATH"));
    env.remove(QStringLiteral("PYTHONHOME"));
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(job_dir);
    hideConsole(p);
    const QStringList args = {QStringLiteral("--background"), QStringLiteral("--factory-startup"), QStringLiteral("--disable-autoexec"),
                              q(blend_path),               QStringLiteral("--python-exit-code"), QStringLiteral("3"),
                              QStringLiteral("--python"),  script,
                              QStringLiteral("--"),        job_file};
    p.start(q(blender_exe), args);
    if (!p.waitForStarted(20000)) {
        r.error = "Couldn't start Blender: " + p.errorString().toStdString();
        return r;
    }
    QByteArray log;
    QElapsedTimer t;
    t.start();
    while (!p.waitForFinished(200)) {
        log += p.readAll();
        if (log.size() > 1'000'000) log = log.right(200'000);
        if (cancelled && cancelled()) {
            p.kill();
            p.waitForFinished(5000);
            r.cancelled = true;
            r.error = "Cancelled.";
            return r;
        }
        if (t.elapsed() > timeout_ms) {
            p.kill();
            p.waitForFinished(5000);
            r.error = "Blender took longer than " + std::to_string(timeout_ms / 60000) + " minutes and was stopped.";
            r.log_tail = tail(log).toStdString();
            return r;
        }
        if (p.state() == QProcess::NotRunning) break;
    }
    log += p.readAll();
    r.log_tail = tail(log).toStdString();

    QFile rf(report_file);
    if (!rf.open(QIODevice::ReadOnly)) {
        r.error = p.exitStatus() == QProcess::CrashExit ? "Blender crashed while opening or exporting this file."
                                                        : "Blender didn't finish the export (no report). The file may need a newer Blender.";
        return r;
    }
    const QJsonObject rep = QJsonDocument::fromJson(rf.readAll()).object();
    r.blender_version = rep.value(QStringLiteral("blender")).toString().toStdString();
    r.warnings = toStd(toStrings(rep.value(QStringLiteral("warnings"))));
    for (const auto& v : rep.value(QStringLiteral("outputs")).toArray()) {
        const QJsonObject e = v.toObject();
        UnrealFbxOutput out;
        out.path = QDir::toNativeSeparators(e.value(QStringLiteral("path")).toString()).toStdWString();
        out.name = e.value(QStringLiteral("name")).toString().toStdString();
        out.skeletal = e.value(QStringLiteral("skeletal")).toBool();
        out.triangles = static_cast<std::uint64_t>(std::max(0.0, e.value(QStringLiteral("triangles")).toDouble()));
        out.objects = toStd(toStrings(e.value(QStringLiteral("objects"))));
        out.collision = toStd(toStrings(e.value(QStringLiteral("collision"))));
        out.actions = toStd(toStrings(e.value(QStringLiteral("actions"))));
        out.warnings = toStd(toStrings(e.value(QStringLiteral("warnings"))));
        if (QFileInfo::exists(q(out.path))) r.outputs.push_back(std::move(out));
    }
    r.ok = rep.value(QStringLiteral("ok")).toBool() && !r.outputs.empty();
    if (!r.ok) {
        r.error = rep.value(QStringLiteral("error")).toString().toStdString();
        if (r.error.empty()) r.error = "Blender reported no exported files.";
    }
    return r;
}

}  // namespace iao
