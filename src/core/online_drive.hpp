#pragma once

#include <QByteArray>
#include <QString>

#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace iao {

// Windows: make Qt use Windows' own TLS (Schannel, Windows certificate store). Qt otherwise prefers OpenSSL when any
// program has put OpenSSL DLLs on PATH, which can be an old or mismatched copy. No effect on other systems.
void preferPlatformTls();

// Online backup straight to Google Drive, Dropbox or OneDrive, with sign-in through the browser.
//
// Sign-in uses OAuth 2.0 for desktop apps: the system browser opens the provider's own page, the user signs in there,
// and the provider redirects to a one-time listener on 127.0.0.1 (PKCE, RFC 7636 + RFC 8252). PixelTrunk never sees the
// password. Tokens are encrypted with Windows DPAPI for the current Windows user.
//
// Each provider needs an app registration (client id) made once by the publisher; see docs/ONLINE_BACKUP_SETUP.md.

enum class DriveProvider : std::uint8_t { GoogleDrive, Dropbox, OneDrive };

const char* driveProviderName(DriveProvider p) noexcept;
const char* driveProviderKey(DriveProvider p) noexcept;  // "google", "dropbox", "onedrive"

struct DriveEndpoints {
    QString auth_url;
    QString token_url;
    QString api_base;      // Graph / Drive v3 / Dropbox RPC
    QString content_base;  // Dropbox content host; Drive upload host
    QString scope;
};

struct DriveAppConfig {
    DriveProvider provider = DriveProvider::Dropbox;
    QString client_id;
    QString client_secret;  // Google "Desktop app" clients have a non-confidential secret; others leave empty
    DriveEndpoints endpoints;
    bool configured() const noexcept { return !client_id.isEmpty(); }
};

DriveEndpoints defaultEndpoints(DriveProvider p);

// Reads <data>/cloud_apps.json: {"google":{"client_id":"…","client_secret":"…"},"dropbox":{"client_id":"…"},"onedrive":{"client_id":"…"}}.
// Build-time defaults (PIXELTRUNK_GOOGLE_CLIENT_ID, …) are used when the file doesn't set one.
std::map<DriveProvider, DriveAppConfig> loadDriveAppConfigs(const std::wstring& data_dir);
// Writes (or, with an empty id, removes) one provider's app registration in <data>/cloud_apps.json.
bool saveDriveAppConfig(const std::wstring& data_dir, DriveProvider p, const QString& client_id, const QString& client_secret,
                        std::string* error_out = nullptr);

struct DriveToken {
    QString access_token;
    QString refresh_token;
    qint64 expires_at = 0;  // seconds since epoch
    QString account;        // e-mail / display name, for the UI
    bool valid() const noexcept { return !access_token.isEmpty(); }
};

// --- PKCE helpers (exposed for tests) ---
QByteArray pkceVerifier();                                   // 64 random URL-safe characters
QByteArray pkceChallenge(const QByteArray& verifier);        // BASE64URL(SHA256(verifier)) without padding
QString buildAuthUrl(const DriveAppConfig& cfg, const QString& redirect_uri, const QByteArray& challenge, const QString& state);
std::optional<DriveToken> parseTokenResponse(const QByteArray& json, qint64 now_seconds, std::string* error_out = nullptr);

// --- token storage (DPAPI, per Windows user) ---
bool saveDriveTokens(const std::wstring& file, const std::map<DriveProvider, DriveToken>& tokens, std::string* error_out = nullptr);
std::map<DriveProvider, DriveToken> loadDriveTokens(const std::wstring& file);
QByteArray protectForUser(const QByteArray& plain);    // CryptProtectData
QByteArray unprotectForUser(const QByteArray& cipher);  // empty on failure

// --- blocking network calls: run these on a worker thread (they spin a private event loop) ---
struct DriveProgress {
    std::function<void(std::uint64_t done_bytes, std::uint64_t total_bytes, const QString& current)> onProgress;
    const std::atomic<bool>* cancel = nullptr;
};

// Opens the browser, waits for the redirect (up to `timeout_ms`) and exchanges the code for tokens.
std::optional<DriveToken> signInInteractive(const DriveAppConfig& cfg, std::string* error_out, int timeout_ms = 300000,
                                            const std::function<void(const QString& url)>& open_browser = {});
// Refreshes the access token when it expires within a minute.
bool ensureFreshToken(const DriveAppConfig& cfg, DriveToken& token, std::string* error_out);

// Uploads every file under `local_dir` to "<remote_root>/<name of local_dir>/…" keeping folders. Large files are sent
// in chunks (Dropbox upload sessions, Drive resumable uploads, OneDrive upload sessions) so they survive slow links.
bool uploadFolder(const DriveAppConfig& cfg, DriveToken& token, const std::wstring& local_dir, const QString& remote_root,
                  const DriveProgress& progress, std::string* error_out);

// --- browsing and downloading (cloud assets in, backups back) ---
// One entry of a cloud folder. `id` is what the provider needs to address it: a path for Dropbox ("/Packs/Tiny"),
// an item id for Google Drive and OneDrive. The root is addressed with an empty id.
struct DriveEntry {
    QString id;
    QString name;
    bool is_folder = false;
    std::uint64_t size = 0;
    QString modified;  // ISO-8601 as given by the provider
};
// Lists one folder (all pages). Google Docs/Sheets have no file to download and are left out.
std::optional<std::vector<DriveEntry>> listDriveFolder(const DriveAppConfig& cfg, DriveToken& token, const QString& folder_id,
                                                       std::string* error_out);
// Downloads one file to `local_file` (streamed to a temp file, then moved into place; never overwrites).
bool downloadDriveFile(const DriveAppConfig& cfg, DriveToken& token, const DriveEntry& file, const std::wstring& local_file,
                       const DriveProgress& progress, std::string* error_out, std::uint64_t* done_bytes = nullptr,
                       std::uint64_t total_bytes = 0);
// Downloads files and whole folders (recursively) into `local_dir`, keeping the folder structure. Files that already
// exist locally get " (2)" etc. Returns the local paths written.
bool downloadDriveEntries(const DriveAppConfig& cfg, DriveToken& token, const std::vector<DriveEntry>& entries,
                          const std::wstring& local_dir, const DriveProgress& progress, std::vector<std::wstring>* written,
                          std::string* error_out);

// Who is signed in (e-mail or name), for display.
QString fetchAccountName(const DriveAppConfig& cfg, const DriveToken& token);

}  // namespace iao
