#include "core/online_drive.hpp"
#include "platform/windows_platform.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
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

#include <windows.h>
#include <dpapi.h>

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
                    QStringLiteral("files.content.write account_info.read")};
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
    QJsonObject file;
    QFile f(QString::fromStdWString(data_dir + L"\\cloud_apps.json"));
    if (f.open(QIODevice::ReadOnly)) file = QJsonDocument::fromJson(f.readAll()).object();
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
    const QString redirect = google ? QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort())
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

}  // namespace iao
