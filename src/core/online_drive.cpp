#include <QSslSocket>
#include "core/online_drive.hpp"
#include "platform/windows_platform.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#else
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#endif

#include <algorithm>
#include <memory>

namespace iao {

namespace {

constexpr qint64 kChunk = 320LL * 1024 * 25;  // 8,192,000 B: multiple of 256 KiB (Drive) and 320 KiB (OneDrive)

QString envOrDefine(const char* define_value) { return QString::fromLatin1(define_value); }

struct HttpResult {
    int status = 0;
    QByteArray body;
    QList<QNetworkReply::RawHeaderPair> headers;
    QString error;
    QByteArray header(const QByteArray& name) const {
        for (const auto& [k, v] : headers)
            if (k.compare(name, Qt::CaseInsensitive) == 0) return v;
        return {};
    }
};

HttpResult http(const QByteArray& verb, QNetworkRequest req, const QByteArray& body, int timeout_ms = 120000) {
    thread_local std::unique_ptr<QNetworkAccessManager> nam;
    if (!nam) nam = std::make_unique<QNetworkAccessManager>();
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = nam->sendCustomRequest(req, verb, body);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeout_ms);
    loop.exec();
    HttpResult r;
    if (!reply->isFinished()) {
        reply->abort();
        r.error = QStringLiteral("The server didn't answer in time.");
    }
    r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    r.body = reply->readAll();
    r.headers = reply->rawHeaderPairs();
    if (r.error.isEmpty() && reply->error() != QNetworkReply::NoError && r.status == 0) r.error = reply->errorString();
    reply->deleteLater();
    return r;
}

bool ok(const HttpResult& r) { return r.error.isEmpty() && r.status >= 200 && r.status < 300; }

std::string describe(const HttpResult& r, const char* what) {
    std::string s = std::string(what) + ": ";
    if (!r.error.isEmpty()) return s + r.error.toStdString();
    s += "HTTP " + std::to_string(r.status);
    const QJsonObject o = QJsonDocument::fromJson(r.body).object();
    QString msg = o.value(QStringLiteral("error_summary")).toString();
    if (msg.isEmpty()) msg = o.value(QStringLiteral("error_description")).toString();
    if (msg.isEmpty()) msg = o.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
    if (msg.isEmpty() && o.value(QStringLiteral("error")).isString()) msg = o.value(QStringLiteral("error")).toString();
    if (!msg.isEmpty()) s += " – " + msg.toStdString();
    return s;
}

QNetworkRequest authed(const QUrl& url, const DriveToken& t) {
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + t.access_token.toUtf8());
    return req;
}

QByteArray base64Url(const QByteArray& b) { return b.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals); }

QString encodePathSegments(const QString& path) {
    QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (auto& p : parts) p = QString::fromLatin1(QUrl::toPercentEncoding(p));
    return parts.join(QLatin1Char('/'));
}

// Streams a GET (or Dropbox POST) response into `out`. Redirects are followed by hand without the Authorization
// header: OneDrive's /content answers 302 to a pre-signed download URL that must not receive our token.
HttpResult httpToFile(const QByteArray& verb0, QNetworkRequest req, QFile& out, const DriveProgress& pr, std::uint64_t& done,
                      std::uint64_t total, int idle_timeout_ms = 60000) {
    thread_local std::unique_ptr<QNetworkAccessManager> nam;
    if (!nam) nam = std::make_unique<QNetworkAccessManager>();
    QByteArray verb = verb0;
    HttpResult r;
    for (int hop = 0; hop < 6; ++hop) {
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        QNetworkReply* reply = nam->sendCustomRequest(req, verb, QByteArray());
        QEventLoop loop;
        QTimer idle;
        idle.setSingleShot(true);
        bool write_failed = false;
        const std::uint64_t done_at_start = done;
        QObject::connect(&idle, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
            idle.start(idle_timeout_ms);
            const int st = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (st != 0 && (st < 200 || st >= 300)) return;  // error / redirect bodies are read at the end
            const QByteArray chunk = reply->readAll();
            if (out.write(chunk) != chunk.size()) {
                write_failed = true;
                reply->abort();
                return;
            }
            done += static_cast<std::uint64_t>(chunk.size());
            if (pr.onProgress) pr.onProgress(done, total, out.fileName());
            if (pr.cancel && pr.cancel->load()) reply->abort();
        });
        idle.start(idle_timeout_ms);
        loop.exec();
        r = HttpResult{};
        if (!reply->isFinished()) {
            reply->abort();
            r.error = QStringLiteral("The download stalled.");
        }
        r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r.headers = reply->rawHeaderPairs();
        if (!(r.status >= 200 && r.status < 300)) r.body = reply->readAll();
        if (write_failed) r.error = QStringLiteral("Could not write to the disk.");
        else if (pr.cancel && pr.cancel->load()) r.error = QStringLiteral("Cancelled.");
        else if (r.error.isEmpty() && reply->error() != QNetworkReply::NoError && r.status == 0) r.error = reply->errorString();
        const QUrl location = reply->url().resolved(QUrl(QString::fromUtf8(r.header("Location"))));
        reply->deleteLater();
        if (r.error.isEmpty() && r.status >= 300 && r.status < 400 && location.isValid() && !r.header("Location").isEmpty()) {
            if (location.scheme() != QLatin1String("https") && location.scheme() != req.url().scheme()) {
                r.error = QStringLiteral("Refused an insecure redirect.");
                return r;
            }
            out.seek(0);
            out.resize(0);
            done = done_at_start;
            req = QNetworkRequest(location);  // no Authorization header
            verb = "GET";
            continue;
        }
        return r;
    }
    r.error = QStringLiteral("Too many redirects.");
    return r;
}

// ---- per-provider uploads -------------------------------------------------------------------------------------
bool dropboxUpload(const DriveAppConfig& cfg, const DriveToken& t, QFile& f, const QString& remote, const DriveProgress& pr,
                   std::uint64_t& done, std::uint64_t total, std::string* err) {
    const QString content = cfg.endpoints.content_base;
    auto arg = [](const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); };
    QJsonObject commit{{QStringLiteral("path"), remote}, {QStringLiteral("mode"), QStringLiteral("overwrite")}, {QStringLiteral("mute"), true}};
    if (f.size() <= kChunk) {
        auto req = authed(QUrl(content + QStringLiteral("/2/files/upload")), t);
        req.setRawHeader("Dropbox-API-Arg", arg(commit));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/octet-stream"));
        const auto r = http("POST", req, f.readAll());
        if (!ok(r)) return *err = describe(r, "Dropbox upload"), false;
        done += static_cast<std::uint64_t>(f.size());
        if (pr.onProgress) pr.onProgress(done, total, f.fileName());
        return true;
    }
    auto start = authed(QUrl(content + QStringLiteral("/2/files/upload_session/start")), t);
    start.setRawHeader("Dropbox-API-Arg", arg({{QStringLiteral("close"), false}}));
    start.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/octet-stream"));
    const QByteArray first = f.read(kChunk);
    auto r = http("POST", start, first);
    if (!ok(r)) return *err = describe(r, "Dropbox upload session"), false;
    const QString session = QJsonDocument::fromJson(r.body).object().value(QStringLiteral("session_id")).toString();
    qint64 offset = first.size();
    done += static_cast<std::uint64_t>(first.size());
    while (!f.atEnd()) {
        if (pr.cancel && pr.cancel->load()) return *err = "Cancelled.", false;
        const QByteArray chunk = f.read(kChunk);
        auto req = authed(QUrl(content + QStringLiteral("/2/files/upload_session/append_v2")), t);
        req.setRawHeader("Dropbox-API-Arg", arg({{QStringLiteral("cursor"), QJsonObject{{QStringLiteral("session_id"), session}, {QStringLiteral("offset"), offset}}},
                                                 {QStringLiteral("close"), false}}));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/octet-stream"));
        r = http("POST", req, chunk);
        if (!ok(r)) return *err = describe(r, "Dropbox upload"), false;
        offset += chunk.size();
        done += static_cast<std::uint64_t>(chunk.size());
        if (pr.onProgress) pr.onProgress(done, total, f.fileName());
    }
    auto fin = authed(QUrl(content + QStringLiteral("/2/files/upload_session/finish")), t);
    fin.setRawHeader("Dropbox-API-Arg", arg({{QStringLiteral("cursor"), QJsonObject{{QStringLiteral("session_id"), session}, {QStringLiteral("offset"), offset}}},
                                             {QStringLiteral("commit"), commit}}));
    fin.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/octet-stream"));
    r = http("POST", fin, QByteArray());
    if (!ok(r)) return *err = describe(r, "Dropbox upload finish"), false;
    return true;
}

bool oneDriveUpload(const DriveAppConfig& cfg, const DriveToken& t, QFile& f, const QString& remote, const DriveProgress& pr,
                    std::uint64_t& done, std::uint64_t total, std::string* err) {
    const QString item = cfg.endpoints.api_base + QStringLiteral("/me/drive/root:/") + encodePathSegments(remote);
    if (f.size() <= 4 * 1024 * 1024) {
        auto req = authed(QUrl(item + QStringLiteral(":/content")), t);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/octet-stream"));
        const auto r = http("PUT", req, f.readAll());
        if (!ok(r)) return *err = describe(r, "OneDrive upload"), false;
        done += static_cast<std::uint64_t>(f.size());
        if (pr.onProgress) pr.onProgress(done, total, f.fileName());
        return true;
    }
    auto sreq = authed(QUrl(item + QStringLiteral(":/createUploadSession")), t);
    sreq.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/json"));
    auto r = http("POST", sreq, R"({"item":{"@microsoft.graph.conflictBehavior":"replace"}})");
    if (!ok(r)) return *err = describe(r, "OneDrive upload session"), false;
    const QString upload_url = QJsonDocument::fromJson(r.body).object().value(QStringLiteral("uploadUrl")).toString();
    const qint64 size = f.size();
    qint64 offset = 0;
    while (offset < size) {
        if (pr.cancel && pr.cancel->load()) return *err = "Cancelled.", false;
        const QByteArray chunk = f.read(kChunk);
        QNetworkRequest req{QUrl(upload_url)};  // pre-authorised URL: no bearer header
        req.setRawHeader("Content-Range", QStringLiteral("bytes %1-%2/%3").arg(offset).arg(offset + chunk.size() - 1).arg(size).toLatin1());
        r = http("PUT", req, chunk);
        if (!ok(r)) return *err = describe(r, "OneDrive upload"), false;
        offset += chunk.size();
        done += static_cast<std::uint64_t>(chunk.size());
        if (pr.onProgress) pr.onProgress(done, total, f.fileName());
    }
    return true;
}

QString driveFolder(const DriveAppConfig& cfg, const DriveToken& t, const QString& name, const QString& parent, std::map<QString, QString>& cache,
                    std::string* err) {
    const QString key = parent + QLatin1Char('/') + name;
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    QString escaped = name;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('\''), QStringLiteral("\\'"));
    QUrl url(cfg.endpoints.api_base + QStringLiteral("/drive/v3/files"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), QStringLiteral("name = '%1' and mimeType = 'application/vnd.google-apps.folder' and '%2' in parents and trashed = false")
                                            .arg(escaped, parent));
    q.addQueryItem(QStringLiteral("fields"), QStringLiteral("files(id)"));
    url.setQuery(q);
    auto r = http("GET", authed(url, t), {});
    if (ok(r)) {
        const QJsonArray files = QJsonDocument::fromJson(r.body).object().value(QStringLiteral("files")).toArray();
        if (!files.isEmpty()) return cache[key] = files[0].toObject().value(QStringLiteral("id")).toString();
    }
    auto req = authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/drive/v3/files?fields=id")), t);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/json"));
    const QJsonObject meta{{QStringLiteral("name"), name}, {QStringLiteral("mimeType"), QStringLiteral("application/vnd.google-apps.folder")},
                           {QStringLiteral("parents"), QJsonArray{parent}}};
    r = http("POST", req, QJsonDocument(meta).toJson(QJsonDocument::Compact));
    if (!ok(r)) {
        *err = describe(r, "Google Drive folder");
        return {};
    }
    return cache[key] = QJsonDocument::fromJson(r.body).object().value(QStringLiteral("id")).toString();
}

bool googleUpload(const DriveAppConfig& cfg, const DriveToken& t, QFile& f, const QString& name, const QString& parent_id, const DriveProgress& pr,
                  std::uint64_t& done, std::uint64_t total, std::string* err) {
    auto start = authed(QUrl(cfg.endpoints.content_base + QStringLiteral("/upload/drive/v3/files?uploadType=resumable&fields=id")), t);
    start.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/json; charset=UTF-8"));
    start.setRawHeader("X-Upload-Content-Length", QByteArray::number(f.size()));
    const QJsonObject meta{{QStringLiteral("name"), name}, {QStringLiteral("parents"), QJsonArray{parent_id}}};
    auto r = http("POST", start, QJsonDocument(meta).toJson(QJsonDocument::Compact));
    if (!ok(r)) return *err = describe(r, "Google Drive upload"), false;
    const QByteArray session = r.header("Location");
    if (session.isEmpty()) return *err = "Google Drive didn't return an upload address.", false;
    const qint64 size = f.size();
    qint64 offset = 0;
    do {
        if (pr.cancel && pr.cancel->load()) return *err = "Cancelled.", false;
        const QByteArray chunk = f.read(kChunk);
        QNetworkRequest req = authed(QUrl(QString::fromLatin1(session)), t);
        if (size > 0) req.setRawHeader("Content-Range", QStringLiteral("bytes %1-%2/%3").arg(offset).arg(offset + chunk.size() - 1).arg(size).toLatin1());
        r = http("PUT", req, chunk);
        // 308 = "resume incomplete": the chunk was stored, send the next one.
        if (!(ok(r) || r.status == 308)) return *err = describe(r, "Google Drive upload"), false;
        offset += chunk.size();
        done += static_cast<std::uint64_t>(chunk.size());
        if (pr.onProgress) pr.onProgress(done, total, f.fileName());
    } while (offset < size);
    return true;
}

}  // namespace

std::optional<std::vector<DriveEntry>> listDriveFolder(const DriveAppConfig& cfg, DriveToken& t, const QString& folder_id,
                                                       std::string* err) {
    std::string local_err;
    if (!err) err = &local_err;
    if (!ensureFreshToken(cfg, t, err)) return std::nullopt;
    std::vector<DriveEntry> out;
    switch (cfg.provider) {
        case DriveProvider::Dropbox: {
            auto req = authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/2/files/list_folder")), t);
            req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/json"));
            QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("path"), folder_id}, {QStringLiteral("limit"), 2000}}).toJson(QJsonDocument::Compact);
            for (int page = 0; page < 500; ++page) {
                auto r = http("POST", req, body);
                if (!ok(r)) return *err = describe(r, "Dropbox folder"), std::nullopt;
                const QJsonObject o = QJsonDocument::fromJson(r.body).object();
                for (const auto& v : o.value(QStringLiteral("entries")).toArray()) {
                    const QJsonObject e = v.toObject();
                    const QString tag = e.value(QStringLiteral(".tag")).toString();
                    if (tag != QLatin1String("file") && tag != QLatin1String("folder")) continue;
                    DriveEntry d;
                    d.id = e.value(QStringLiteral("path_display")).toString();
                    d.name = e.value(QStringLiteral("name")).toString();
                    d.is_folder = tag == QLatin1String("folder");
                    d.size = static_cast<std::uint64_t>(e.value(QStringLiteral("size")).toDouble());
                    d.modified = e.value(QStringLiteral("server_modified")).toString();
                    out.push_back(std::move(d));
                }
                if (!o.value(QStringLiteral("has_more")).toBool()) break;
                req.setUrl(QUrl(cfg.endpoints.api_base + QStringLiteral("/2/files/list_folder/continue")));
                body = QJsonDocument(QJsonObject{{QStringLiteral("cursor"), o.value(QStringLiteral("cursor")).toString()}}).toJson(QJsonDocument::Compact);
            }
            break;
        }
        case DriveProvider::GoogleDrive: {
            const QString parent = folder_id.isEmpty() ? QStringLiteral("root") : folder_id;
            QString token_page;
            for (int page = 0; page < 500; ++page) {
                QUrl url(cfg.endpoints.api_base + QStringLiteral("/drive/v3/files"));
                QUrlQuery q;
                q.addQueryItem(QStringLiteral("q"), QStringLiteral("'%1' in parents and trashed = false").arg(parent));
                q.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,files(id,name,mimeType,size,modifiedTime)"));
                q.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("1000"));
                q.addQueryItem(QStringLiteral("orderBy"), QStringLiteral("folder,name"));
                if (!token_page.isEmpty()) q.addQueryItem(QStringLiteral("pageToken"), token_page);
                url.setQuery(q);
                auto r = http("GET", authed(url, t), {});
                if (!ok(r)) return *err = describe(r, "Google Drive folder"), std::nullopt;
                const QJsonObject o = QJsonDocument::fromJson(r.body).object();
                for (const auto& v : o.value(QStringLiteral("files")).toArray()) {
                    const QJsonObject e = v.toObject();
                    const QString mime = e.value(QStringLiteral("mimeType")).toString();
                    const bool folder = mime == QLatin1String("application/vnd.google-apps.folder");
                    if (!folder && mime.startsWith(QLatin1String("application/vnd.google-apps."))) continue;  // Docs/Sheets: nothing to download
                    DriveEntry d;
                    d.id = e.value(QStringLiteral("id")).toString();
                    d.name = e.value(QStringLiteral("name")).toString();
                    d.is_folder = folder;
                    d.size = e.value(QStringLiteral("size")).toString().toULongLong();
                    d.modified = e.value(QStringLiteral("modifiedTime")).toString();
                    out.push_back(std::move(d));
                }
                token_page = o.value(QStringLiteral("nextPageToken")).toString();
                if (token_page.isEmpty()) break;
            }
            break;
        }
        case DriveProvider::OneDrive: {
            QUrl url(cfg.endpoints.api_base + (folder_id.isEmpty() ? QStringLiteral("/me/drive/root/children")
                                                                   : QStringLiteral("/me/drive/items/%1/children").arg(folder_id)));
            QUrlQuery q;
            q.addQueryItem(QStringLiteral("$top"), QStringLiteral("999"));
            q.addQueryItem(QStringLiteral("$select"), QStringLiteral("id,name,size,folder,file,lastModifiedDateTime"));
            url.setQuery(q);
            for (int page = 0; page < 500 && url.isValid(); ++page) {
                auto r = http("GET", authed(url, t), {});
                if (!ok(r)) return *err = describe(r, "OneDrive folder"), std::nullopt;
                const QJsonObject o = QJsonDocument::fromJson(r.body).object();
                for (const auto& v : o.value(QStringLiteral("value")).toArray()) {
                    const QJsonObject e = v.toObject();
                    const bool folder = e.contains(QStringLiteral("folder"));
                    if (!folder && !e.contains(QStringLiteral("file"))) continue;  // OneNote packages etc.
                    DriveEntry d;
                    d.id = e.value(QStringLiteral("id")).toString();
                    d.name = e.value(QStringLiteral("name")).toString();
                    d.is_folder = folder;
                    d.size = static_cast<std::uint64_t>(e.value(QStringLiteral("size")).toDouble());
                    d.modified = e.value(QStringLiteral("lastModifiedDateTime")).toString();
                    out.push_back(std::move(d));
                }
                const QString next = o.value(QStringLiteral("@odata.nextLink")).toString();
                if (next.isEmpty()) break;
                url = QUrl(next);
            }
            break;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const DriveEntry& a, const DriveEntry& b) {
        if (a.is_folder != b.is_folder) return a.is_folder;
        return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

namespace {
// Names coming from the cloud are untrusted: no separators, no "..", no reserved device names.
QString safeLocalName(QString n) {
    static const QString kBad = QStringLiteral("<>:\"/\\|?*");
    for (QChar& c : n)
        if (kBad.contains(c) || c.unicode() < 32) c = QLatin1Char('_');
    while (n.endsWith(QLatin1Char('.')) || n.endsWith(QLatin1Char(' '))) n.chop(1);
    if (n.isEmpty() || n == QLatin1String(".") || n == QLatin1String("..")) n = QStringLiteral("_");
    static const QStringList kReserved = {QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
                                          QStringLiteral("COM1"), QStringLiteral("LPT1")};
    if (kReserved.contains(n.section(QLatin1Char('.'), 0, 0).toUpper())) n.prepend(QLatin1Char('_'));
    return n;
}

QString uniqueLocalPath(const QString& dir, const QString& name) {
    QString p = QDir(dir).filePath(name);
    const QFileInfo fi(name);
    for (int n = 2; QFileInfo::exists(p) && n < 10000; ++n)
        p = QDir(dir).filePath(QStringLiteral("%1 (%2)%3").arg(fi.completeBaseName()).arg(n).arg(fi.suffix().isEmpty() ? QString() : QStringLiteral(".") + fi.suffix()));
    return p;
}
}  // namespace

bool downloadDriveFile(const DriveAppConfig& cfg, DriveToken& t, const DriveEntry& file, const std::wstring& local_file,
                       const DriveProgress& pr, std::string* err, std::uint64_t* done_bytes, std::uint64_t total) {
    std::string local_err;
    if (!err) err = &local_err;
    if (!ensureFreshToken(cfg, t, err)) return false;
    QNetworkRequest req;
    QByteArray verb = "GET";
    switch (cfg.provider) {
        case DriveProvider::Dropbox:
            req = authed(QUrl(cfg.endpoints.content_base + QStringLiteral("/2/files/download")), t);
            verb = "POST";
            req.setRawHeader("Dropbox-API-Arg", QJsonDocument(QJsonObject{{QStringLiteral("path"), file.id}}).toJson(QJsonDocument::Compact));
            break;
        case DriveProvider::GoogleDrive:
            req = authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/drive/v3/files/%1?alt=media").arg(file.id)), t);
            break;
        case DriveProvider::OneDrive:
            req = authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/me/drive/items/%1/content").arg(file.id)), t);
            break;
    }
    const QString target = QString::fromStdWString(local_file);
    QDir().mkpath(QFileInfo(target).absolutePath());
    const QString tmp_path = target + QStringLiteral(".pt-download");
    QFile tmp(tmp_path);
    if (!tmp.open(QIODevice::WriteOnly | QIODevice::Truncate)) return *err = "Cannot write " + tmp_path.toStdString(), false;
    std::uint64_t local_done = 0;
    std::uint64_t& done = done_bytes ? *done_bytes : local_done;
    const auto r = httpToFile(verb, req, tmp, pr, done, total ? total : file.size);
    tmp.close();
    if (!ok(r)) {
        QFile::remove(tmp_path);
        return *err = describe(r, ("Download of " + file.name.toStdString()).c_str()), false;
    }
    if (QFileInfo::exists(target) || !QFile::rename(tmp_path, target)) {
        QFile::remove(tmp_path);
        return *err = "Could not save " + target.toStdString() + " (a file with that name appeared).", false;
    }
    return true;
}

bool downloadDriveEntries(const DriveAppConfig& cfg, DriveToken& t, const std::vector<DriveEntry>& entries, const std::wstring& local_dir,
                          const DriveProgress& pr, std::vector<std::wstring>* written, std::string* err) {
    std::string local_err;
    if (!err) err = &local_err;
    // Expand folders first so the progress total is known.
    struct Job {
        DriveEntry file;
        QString dir;
    };
    std::vector<Job> jobs;
    std::uint64_t total = 0;
    std::function<bool(const DriveEntry&, const QString&, int)> expand = [&](const DriveEntry& e, const QString& dir, int depth) -> bool {
        if (pr.cancel && pr.cancel->load()) return *err = "Cancelled.", false;
        if (!e.is_folder) {
            jobs.push_back({e, dir});
            total += e.size;
            return true;
        }
        if (depth > 32) return true;
        const QString sub = QDir(dir).filePath(safeLocalName(e.name));
        auto children = listDriveFolder(cfg, t, e.id, err);
        if (!children) return false;
        QDir().mkpath(sub);
        for (const auto& c : *children)
            if (!expand(c, sub, depth + 1)) return false;
        return true;
    };
    for (const auto& e : entries)
        if (!expand(e, QString::fromStdWString(local_dir), 0)) return false;
    std::uint64_t done = 0;
    for (const auto& j : jobs) {
        if (pr.cancel && pr.cancel->load()) return *err = "Cancelled.", false;
        const QString path = uniqueLocalPath(j.dir, safeLocalName(j.file.name));
        if (!downloadDriveFile(cfg, t, j.file, QDir::toNativeSeparators(path).toStdWString(), pr, err, &done, total)) return false;
        if (written) written->push_back(QDir::toNativeSeparators(path).toStdWString());
    }
    return true;
}

const char* driveProviderName(DriveProvider p) noexcept {
    switch (p) {
        case DriveProvider::GoogleDrive: return "Google Drive";
        case DriveProvider::Dropbox: return "Dropbox";
        case DriveProvider::OneDrive: return "OneDrive";
    }
    return "";
}

const char* driveProviderKey(DriveProvider p) noexcept {
    switch (p) {
        case DriveProvider::GoogleDrive: return "google";
        case DriveProvider::Dropbox: return "dropbox";
        case DriveProvider::OneDrive: return "onedrive";
    }
    return "";
}

DriveEndpoints defaultEndpoints(DriveProvider p) {
    switch (p) {
        case DriveProvider::GoogleDrive:
            return {QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth"), QStringLiteral("https://oauth2.googleapis.com/token"),
                    QStringLiteral("https://www.googleapis.com"), QStringLiteral("https://www.googleapis.com"),
                    QStringLiteral("https://www.googleapis.com/auth/drive.file openid email")};
        case DriveProvider::Dropbox:
            return {QStringLiteral("https://www.dropbox.com/oauth2/authorize"), QStringLiteral("https://api.dropboxapi.com/oauth2/token"),
                    QStringLiteral("https://api.dropboxapi.com"), QStringLiteral("https://content.dropboxapi.com"),
                    QStringLiteral("files.content.write files.content.read files.metadata.read account_info.read")};
        case DriveProvider::OneDrive:
            return {QStringLiteral("https://login.microsoftonline.com/common/oauth2/v2.0/authorize"),
                    QStringLiteral("https://login.microsoftonline.com/common/oauth2/v2.0/token"), QStringLiteral("https://graph.microsoft.com/v1.0"),
                    QStringLiteral("https://graph.microsoft.com/v1.0"), QStringLiteral("offline_access Files.ReadWrite User.Read")};
    }
    return {};
}

#ifndef PIXELTRUNK_GOOGLE_CLIENT_ID
#define PIXELTRUNK_GOOGLE_CLIENT_ID ""
#endif
#ifndef PIXELTRUNK_GOOGLE_CLIENT_SECRET
#define PIXELTRUNK_GOOGLE_CLIENT_SECRET ""
#endif
#ifndef PIXELTRUNK_DROPBOX_APP_KEY
#define PIXELTRUNK_DROPBOX_APP_KEY ""
#endif
#ifndef PIXELTRUNK_ONEDRIVE_CLIENT_ID
#define PIXELTRUNK_ONEDRIVE_CLIENT_ID ""
#endif

std::map<DriveProvider, DriveAppConfig> loadDriveAppConfigs(const std::wstring& data_dir) {
    std::map<DriveProvider, DriveAppConfig> out;
    // Layers, lowest first: IDs compiled into the build, cloud_apps.json shipped next to the program (the release
    // ships the developer's app registration there, so users only ever click "Sign in"), then a per-user
    // cloud_apps.json in the data folder (developer overrides and tests).
    QJsonObject file;
    auto merge = [&file](const QString& path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        for (auto it = o.begin(); it != o.end(); ++it) {
            QJsonObject cur = file.value(it.key()).toObject();
            const QJsonObject add = it.value().toObject();
            for (auto j = add.begin(); j != add.end(); ++j) cur.insert(j.key(), j.value());
            file.insert(it.key(), cur);
        }
    };
    if (QCoreApplication::instance()) merge(QCoreApplication::applicationDirPath() + QStringLiteral("/cloud_apps.json"));
    merge(QString::fromStdWString(data_dir + platform::nat(L"\\cloud_apps.json")));
    const std::pair<DriveProvider, std::pair<const char*, const char*>> builtin[] = {
        {DriveProvider::GoogleDrive, {PIXELTRUNK_GOOGLE_CLIENT_ID, PIXELTRUNK_GOOGLE_CLIENT_SECRET}},
        {DriveProvider::Dropbox, {PIXELTRUNK_DROPBOX_APP_KEY, ""}},
        {DriveProvider::OneDrive, {PIXELTRUNK_ONEDRIVE_CLIENT_ID, ""}},
    };
    for (const auto& [p, ids] : builtin) {
        DriveAppConfig c;
        c.provider = p;
        c.endpoints = defaultEndpoints(p);
        const QJsonObject o = file.value(QString::fromLatin1(driveProviderKey(p))).toObject();
        c.client_id = o.value(QStringLiteral("client_id")).toString(envOrDefine(ids.first));
        c.client_secret = o.value(QStringLiteral("client_secret")).toString(envOrDefine(ids.second));
        // Endpoint overrides (used by tests and by enterprise tenants for OneDrive).
        for (const auto& [key, field] : std::initializer_list<std::pair<const char*, QString DriveEndpoints::*>>{
                 {"auth_url", &DriveEndpoints::auth_url}, {"token_url", &DriveEndpoints::token_url},
                 {"api_base", &DriveEndpoints::api_base}, {"content_base", &DriveEndpoints::content_base}}) {
            const QString v = o.value(QString::fromLatin1(key)).toString();
            if (!v.isEmpty()) c.endpoints.*field = v;
        }
        out[p] = c;
    }
    return out;
}

bool saveDriveAppConfig(const std::wstring& data_dir, DriveProvider p, const QString& client_id, const QString& client_secret,
                        std::string* error_out) {
    const std::wstring path = data_dir + platform::nat(L"\\cloud_apps.json");
    QJsonObject file;
    {
        QFile f(QString::fromStdWString(path));
        if (f.open(QIODevice::ReadOnly)) file = QJsonDocument::fromJson(f.readAll()).object();
    }
    QJsonObject o = file.value(QString::fromLatin1(driveProviderKey(p))).toObject();
    o.insert(QStringLiteral("client_id"), client_id.trimmed());
    if (client_secret.trimmed().isEmpty()) o.remove(QStringLiteral("client_secret"));
    else o.insert(QStringLiteral("client_secret"), client_secret.trimmed());
    if (client_id.trimmed().isEmpty()) file.remove(QString::fromLatin1(driveProviderKey(p)));
    else file.insert(QString::fromLatin1(driveProviderKey(p)), o);
    const QByteArray bytes = QJsonDocument(file).toJson();
    return platform::atomicWriteFile(path, std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), error_out);
}

QByteArray pkceVerifier() {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    QByteArray v;
    for (int i = 0; i < 64; ++i) v.append(alphabet[QRandomGenerator::system()->bounded(66)]);
    return v;
}

QByteArray pkceChallenge(const QByteArray& verifier) { return base64Url(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256)); }

QString buildAuthUrl(const DriveAppConfig& cfg, const QString& redirect, const QByteArray& challenge, const QString& state) {
    QUrl url(cfg.endpoints.auth_url);
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("client_id"), cfg.client_id);
    q.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    q.addQueryItem(QStringLiteral("redirect_uri"), redirect);
    q.addQueryItem(QStringLiteral("code_challenge"), QString::fromLatin1(challenge));
    q.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    q.addQueryItem(QStringLiteral("state"), state);
    if (cfg.provider == DriveProvider::Dropbox) {
        q.addQueryItem(QStringLiteral("token_access_type"), QStringLiteral("offline"));  // get a refresh token
    } else {
        q.addQueryItem(QStringLiteral("scope"), cfg.endpoints.scope);
    }
    if (cfg.provider == DriveProvider::GoogleDrive) {
        q.addQueryItem(QStringLiteral("access_type"), QStringLiteral("offline"));
        q.addQueryItem(QStringLiteral("prompt"), QStringLiteral("consent"));
    }
    url.setQuery(q);
    return url.toString(QUrl::FullyEncoded);
}

std::optional<DriveToken> parseTokenResponse(const QByteArray& json, qint64 now, std::string* err) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    DriveToken t;
    t.access_token = o.value(QStringLiteral("access_token")).toString();
    t.refresh_token = o.value(QStringLiteral("refresh_token")).toString();
    const int expires = o.value(QStringLiteral("expires_in")).toInt(3600);
    t.expires_at = now + expires;
    if (t.access_token.isEmpty()) {
        if (err) *err = "Sign-in failed: " + o.value(QStringLiteral("error_description")).toString(o.value(QStringLiteral("error")).toString(QStringLiteral("no token"))).toStdString();
        return std::nullopt;
    }
    return t;
}

#ifndef _WIN32
namespace {
// Linux has no DPAPI. The tokens are encrypted with a random 64-byte key kept in a file only this user can read
// (~/.config/PixelTrunk/drive.key, mode 0600), the same protection a desktop keyring falls back to when it is
// locked. Cipher: SHA-256 in counter mode as the keystream; HMAC-SHA-256 over the whole record, so a changed file
// is rejected instead of decoded into garbage.
QByteArray userKey() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/PixelTrunk");
    const QString path = dir + QStringLiteral("/drive.key");
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray k = f.readAll();
        if (k.size() == 64) return k;
    }
    QDir().mkpath(dir);
    QByteArray k(64, Qt::Uninitialized);
    QRandomGenerator::system()->generate(reinterpret_cast<quint32*>(k.data()), reinterpret_cast<quint32*>(k.data() + k.size()));
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return {};
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    out.write(k);
    if (!out.commit()) return {};
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return k;
}

QByteArray keystreamXor(const QByteArray& key, const QByteArray& nonce, const QByteArray& data) {
    QByteArray out(data);
    for (qsizetype off = 0, block = 0; off < out.size(); off += 32, ++block) {
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(key);
        h.addData(nonce);
        const quint64 ctr = static_cast<quint64>(block);
        h.addData(QByteArrayView(reinterpret_cast<const char*>(&ctr), sizeof ctr));
        const QByteArray ks = h.result();
        for (qsizetype i = 0; i < 32 && off + i < out.size(); ++i) out[off + i] = static_cast<char>(out[off + i] ^ ks[i]);
    }
    return out;
}
constexpr char kMagic[] = "PTX1";
}  // namespace

QByteArray protectForUser(const QByteArray& plain) {
    const QByteArray key = userKey();
    if (key.isEmpty()) return {};
    QByteArray nonce(16, Qt::Uninitialized);
    QRandomGenerator::system()->generate(reinterpret_cast<quint32*>(nonce.data()), reinterpret_cast<quint32*>(nonce.data() + nonce.size()));
    QByteArray rec = QByteArray(kMagic, 4) + nonce + keystreamXor(key.left(32), nonce, plain);
    rec += QMessageAuthenticationCode::hash(rec, key.mid(32), QCryptographicHash::Sha256);
    return rec;
}

QByteArray unprotectForUser(const QByteArray& cipher) {
    if (cipher.size() < 4 + 16 + 32 || !cipher.startsWith(QByteArray(kMagic, 4))) return {};
    const QByteArray key = userKey();
    if (key.isEmpty()) return {};
    const QByteArray body = cipher.left(cipher.size() - 32);
    const QByteArray mac = QMessageAuthenticationCode::hash(body, key.mid(32), QCryptographicHash::Sha256);
    // Constant-time compare.
    unsigned char diff = 0;
    for (qsizetype i = 0; i < 32; ++i) diff |= static_cast<unsigned char>(mac[i] ^ cipher[cipher.size() - 32 + i]);
    if (diff != 0) return {};
    return keystreamXor(key.left(32), body.mid(4, 16), body.mid(20));
}
#else
QByteArray protectForUser(const QByteArray& plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.constData()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"PixelTrunk cloud tokens", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    QByteArray r(reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData));
    LocalFree(out.pbData);
    return r;
}

QByteArray unprotectForUser(const QByteArray& cipher) {
    DATA_BLOB in{static_cast<DWORD>(cipher.size()), reinterpret_cast<BYTE*>(const_cast<char*>(cipher.constData()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    QByteArray r(reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r;
}
#endif

bool saveDriveTokens(const std::wstring& file, const std::map<DriveProvider, DriveToken>& tokens, std::string* err) {
    QJsonObject o;
    for (const auto& [p, t] : tokens) {
        if (!t.valid()) continue;
        o.insert(QString::fromLatin1(driveProviderKey(p)),
                 QJsonObject{{QStringLiteral("access_token"), t.access_token}, {QStringLiteral("refresh_token"), t.refresh_token},
                             {QStringLiteral("expires_at"), t.expires_at}, {QStringLiteral("account"), t.account}});
    }
    const QByteArray cipher = protectForUser(QJsonDocument(o).toJson(QJsonDocument::Compact));
    if (cipher.isEmpty()) {
        if (err) *err = "Windows couldn't encrypt the sign-in tokens.";
        return false;
    }
    return platform::atomicWriteFile(file, std::string_view(cipher.constData(), static_cast<std::size_t>(cipher.size())), err);
}

std::map<DriveProvider, DriveToken> loadDriveTokens(const std::wstring& file) {
    std::map<DriveProvider, DriveToken> out;
    QFile f(QString::fromStdWString(file));
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QJsonObject o = QJsonDocument::fromJson(unprotectForUser(f.readAll())).object();
    for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
        const QJsonObject t = o.value(QString::fromLatin1(driveProviderKey(p))).toObject();
        if (t.isEmpty()) continue;
        DriveToken tok;
        tok.access_token = t.value(QStringLiteral("access_token")).toString();
        tok.refresh_token = t.value(QStringLiteral("refresh_token")).toString();
        tok.expires_at = t.value(QStringLiteral("expires_at")).toInteger();
        tok.account = t.value(QStringLiteral("account")).toString();
        out[p] = tok;
    }
    return out;
}

std::optional<DriveToken> signInInteractive(const DriveAppConfig& cfg, std::string* err, int timeout_ms,
                                            const std::function<void(const QString&)>& open_browser) {
    if (!cfg.configured()) {
        if (err) *err = std::string(driveProviderName(cfg.provider)) + " sign-in isn't set up in this build (missing client id).";
        return std::nullopt;
    }
    // Google accepts any loopback port; Microsoft accepts http://localhost with any port; Dropbox needs the exact URI,
    // so it uses one of three fixed ports that the app registration lists.
    QTcpServer server;
    const bool google = cfg.provider == DriveProvider::GoogleDrive;
    bool listening = false;
    if (cfg.provider == DriveProvider::Dropbox) {
        for (quint16 port : {quint16(53682), quint16(53683), quint16(53684)})
            if ((listening = server.listen(QHostAddress::Any, port))) break;
    } else {
        listening = server.listen(google ? QHostAddress(QHostAddress::LocalHost) : QHostAddress(QHostAddress::Any), 0);
    }
    if (!listening) {
        if (err) *err = "Couldn't open the local sign-in listener (ports 53682-53684 may be in use).";
        return std::nullopt;
    }
    // Dropbox compares the redirect address character for character with the registered one, which has no trailing
    // slash (http://localhost:53682); the browser still requests "/?code=…", so the listener is unchanged.
    const QString redirect = google ? QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort())
                             : cfg.provider == DriveProvider::Dropbox ? QStringLiteral("http://localhost:%1").arg(server.serverPort())
                                                                      : QStringLiteral("http://localhost:%1/").arg(server.serverPort());
    const QByteArray verifier = pkceVerifier();
    const QString state = QString::fromLatin1(pkceVerifier().left(24));
    const QString url = buildAuthUrl(cfg, redirect, pkceChallenge(verifier), state);
    if (open_browser) open_browser(url);

    QString code, got_state, error_param;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&server, &QTcpServer::newConnection, &loop, [&]() {
        QTcpSocket* s = server.nextPendingConnection();
        if (!s) return;
        if (!s->peerAddress().isLoopback()) {  // listening on all interfaces for "localhost" (IPv4/IPv6); only this PC may answer
            s->abort();
            return;
        }
        s->waitForReadyRead(5000);
        const QByteArray req = s->readAll();
        const QList<QByteArray> parts = req.split(' ');
        if (parts.size() >= 2) {
            const QUrlQuery q(QUrl(QString::fromLatin1(parts[1])).query());
            code = q.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
            got_state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
            error_param = q.queryItemValue(QStringLiteral("error"), QUrl::FullyDecoded);
        }
        const QByteArray page = code.isEmpty()
            ? QByteArray("<html><body style='font-family:sans-serif'><h2>Sign-in was not completed.</h2>You can close this tab.</body></html>")
            : QByteArray("<html><body style='font-family:sans-serif'><h2>Signed in to PixelTrunk.</h2>You can close this tab and go back to the app.</body></html>");
        s->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " + QByteArray::number(page.size()) + "\r\n\r\n" + page);
        s->flush();
        s->waitForBytesWritten(2000);
        s->disconnectFromHost();
        if (!code.isEmpty() || !error_param.isEmpty()) loop.quit();
    });
    timer.start(timeout_ms);
    loop.exec();
    server.close();
    if (code.isEmpty()) {
        if (err) *err = error_param.isEmpty() ? "Sign-in timed out." : "Sign-in was refused: " + error_param.toStdString();
        return std::nullopt;
    }
    if (got_state != state) {
        if (err) *err = "Sign-in reply didn't match (state mismatch); please try again.";
        return std::nullopt;
    }
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("authorization_code"));
    form.addQueryItem(QStringLiteral("code"), code);
    form.addQueryItem(QStringLiteral("redirect_uri"), redirect);
    form.addQueryItem(QStringLiteral("client_id"), cfg.client_id);
    form.addQueryItem(QStringLiteral("code_verifier"), QString::fromLatin1(verifier));
    if (!cfg.client_secret.isEmpty()) form.addQueryItem(QStringLiteral("client_secret"), cfg.client_secret);
    QNetworkRequest req{QUrl(cfg.endpoints.token_url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/x-www-form-urlencoded"));
    const auto r = http("POST", req, form.toString(QUrl::FullyEncoded).toUtf8());
    if (!ok(r)) {
        if (err) *err = describe(r, "Sign-in");
        return std::nullopt;
    }
    auto t = parseTokenResponse(r.body, QDateTime::currentSecsSinceEpoch(), err);
    if (t) t->account = fetchAccountName(cfg, *t);
    return t;
}

bool ensureFreshToken(const DriveAppConfig& cfg, DriveToken& t, std::string* err) {
    if (t.expires_at - 60 > QDateTime::currentSecsSinceEpoch()) return true;
    if (t.refresh_token.isEmpty()) {
        if (err) *err = "The sign-in has expired; please sign in again.";
        return false;
    }
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
    form.addQueryItem(QStringLiteral("refresh_token"), t.refresh_token);
    form.addQueryItem(QStringLiteral("client_id"), cfg.client_id);
    if (!cfg.client_secret.isEmpty()) form.addQueryItem(QStringLiteral("client_secret"), cfg.client_secret);
    QNetworkRequest req{QUrl(cfg.endpoints.token_url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArray("application/x-www-form-urlencoded"));
    const auto r = http("POST", req, form.toString(QUrl::FullyEncoded).toUtf8());
    if (!ok(r)) {
        if (err) *err = describe(r, "Refreshing sign-in");
        return false;
    }
    auto fresh = parseTokenResponse(r.body, QDateTime::currentSecsSinceEpoch(), err);
    if (!fresh) return false;
    t.access_token = fresh->access_token;
    t.expires_at = fresh->expires_at;
    if (!fresh->refresh_token.isEmpty()) t.refresh_token = fresh->refresh_token;  // rotated
    return true;
}

QString fetchAccountName(const DriveAppConfig& cfg, const DriveToken& t) {
    HttpResult r;
    switch (cfg.provider) {
        case DriveProvider::Dropbox: {
            auto req = authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/2/users/get_current_account")), t);
            r = http("POST", req, {});
            return QJsonDocument::fromJson(r.body).object().value(QStringLiteral("email")).toString();
        }
        case DriveProvider::OneDrive: {
            r = http("GET", authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/me")), t), {});
            const QJsonObject o = QJsonDocument::fromJson(r.body).object();
            return o.value(QStringLiteral("userPrincipalName")).toString(o.value(QStringLiteral("displayName")).toString());
        }
        case DriveProvider::GoogleDrive: {
            r = http("GET", authed(QUrl(cfg.endpoints.api_base + QStringLiteral("/drive/v3/about?fields=user(emailAddress)")), t), {});
            return QJsonDocument::fromJson(r.body).object().value(QStringLiteral("user")).toObject().value(QStringLiteral("emailAddress")).toString();
        }
    }
    return {};
}

bool uploadFolder(const DriveAppConfig& cfg, DriveToken& t, const std::wstring& local_dir, const QString& remote_root, const DriveProgress& pr,
                  std::string* err) {
    std::string local_err;
    if (!err) err = &local_err;  // the per-provider helpers always write an error
    if (!ensureFreshToken(cfg, t, err)) return false;
    const QDir root(QString::fromStdWString(local_dir));
    std::vector<QString> files;
    std::uint64_t total = 0;
    for (QDirIterator it(root.absolutePath(), QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
        files.push_back(it.next());
        total += static_cast<std::uint64_t>(it.fileInfo().size());
    }
    std::uint64_t done = 0;
    const QString top = root.dirName();
    std::map<QString, QString> folder_cache;
    for (const QString& path : files) {
        if (pr.cancel && pr.cancel->load()) {
            if (err) *err = "Cancelled.";
            return false;
        }
        if (!ensureFreshToken(cfg, t, err)) return false;  // long backups outlive an access token
        const QString rel = root.relativeFilePath(path);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            if (err) *err = "Can't read " + rel.toStdString();
            return false;
        }
        bool good = false;
        const QString remote = remote_root + QLatin1Char('/') + top + QLatin1Char('/') + rel;
        switch (cfg.provider) {
            case DriveProvider::Dropbox: good = dropboxUpload(cfg, t, f, QLatin1Char('/') + remote, pr, done, total, err); break;
            case DriveProvider::OneDrive: good = oneDriveUpload(cfg, t, f, remote, pr, done, total, err); break;
            case DriveProvider::GoogleDrive: {
                QString parent = QStringLiteral("root");
                const QStringList dirs = remote.split(QLatin1Char('/'), Qt::SkipEmptyParts);
                for (int i = 0; i + 1 < dirs.size() && !parent.isEmpty(); ++i) parent = driveFolder(cfg, t, dirs[i], parent, folder_cache, err);
                if (parent.isEmpty()) return false;
                good = googleUpload(cfg, t, f, dirs.last(), parent, pr, done, total, err);
                break;
            }
        }
        if (!good) return false;
    }
    return true;
}

void preferPlatformTls() {
#ifdef _WIN32
    if (QSslSocket::availableBackends().contains(QStringLiteral("schannel")))
        QSslSocket::setActiveBackend(QStringLiteral("schannel"));
#endif
}

}  // namespace iao
