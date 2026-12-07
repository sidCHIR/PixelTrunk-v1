#include "platform/cloud_folders.hpp"
#include "platform/windows_platform.hpp"

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#ifdef _WIN32
#include <windows.h>
#else
#include <QDir>
#include <QFileInfo>
#include <cstdlib>
#endif

#include <algorithm>
#include <filesystem>
#include <set>

namespace iao::platform {

namespace {

#ifdef _WIN32
std::wstring envVar(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return std::wstring(buf, n);
}

bool isDir(const std::wstring& p) {
    if (p.empty()) return false;
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
#else
bool isDir(const std::wstring& p) { return !p.empty() && QFileInfo(QString::fromStdWString(p)).isDir(); }
#endif

void addUnique(std::vector<CloudFolder>& out, std::set<std::wstring>& seen, CloudFolder f) {
    if (!isDir(f.path)) return;
    f.path = normalizeSeparators(f.path);
    if (!seen.insert(caseFold(f.path)).second) return;
    out.push_back(std::move(f));
}

}  // namespace

const wchar_t* cloudProviderName(CloudProvider p) noexcept {
    switch (p) {
        case CloudProvider::OneDrive: return L"OneDrive";
        case CloudProvider::Dropbox: return L"Dropbox";
        case CloudProvider::GoogleDrive: return L"Google Drive";
    }
    return L"Cloud";
}

std::vector<CloudFolder> parseDropboxInfoJson(std::string_view json_utf8) {
    std::vector<CloudFolder> out;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json_utf8.data(), static_cast<qsizetype>(json_utf8.size())));
    if (!doc.isObject()) return out;
    const QJsonObject root = doc.object();
    const std::pair<const char*, const wchar_t*> kinds[] = {{"personal", L"Dropbox (Personal)"}, {"business", L"Dropbox (Business)"}};
    for (const auto& [key, label] : kinds) {
        const QJsonObject o = root.value(QString::fromLatin1(key)).toObject();
        const QString path = o.value(QStringLiteral("path")).toString();
        if (!path.isEmpty()) out.push_back({CloudProvider::Dropbox, label, path.toStdWString()});
    }
    return out;
}

std::vector<CloudFolder> detectCloudFolders() {
    std::vector<CloudFolder> out;
    std::set<std::wstring> seen;
#ifndef _WIN32
    // Linux: Dropbox's official client writes ~/.dropbox/info.json; Google Drive and OneDrive have no official Linux
    // client, so look for the folders the common sync tools create (Insync, rclone mounts, the onedrive client).
    const QString home = QDir::homePath();
    QFile info(home + QStringLiteral("/.dropbox/info.json"));
    if (info.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = info.readAll();
        for (auto& c : parseDropboxInfoJson(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())))) {
            addUnique(out, seen, std::move(c));
        }
    }
    const auto at = [&home](const char* rel) { return QString(home + QLatin1Char('/') + QLatin1String(rel)).toStdWString(); };
    addUnique(out, seen, {CloudProvider::Dropbox, L"Dropbox", at("Dropbox")});
    addUnique(out, seen, {CloudProvider::OneDrive, L"OneDrive", at("OneDrive")});
    addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive", at("Google Drive")});
    addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive", at("GoogleDrive")});
    addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive", at("gdrive")});
    addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive (Insync)", at("Insync")});
    return out;
#else

    // OneDrive: the desktop app publishes its folders through environment variables.
    addUnique(out, seen, {CloudProvider::OneDrive, L"OneDrive (Personal)", envVar(L"OneDriveConsumer")});
    addUnique(out, seen, {CloudProvider::OneDrive, L"OneDrive (Work or school)", envVar(L"OneDriveCommercial")});
    addUnique(out, seen, {CloudProvider::OneDrive, L"OneDrive", envVar(L"OneDrive")});

    // Dropbox: info.json in AppData lists the personal and business folders.
    for (const wchar_t* base_var : {L"APPDATA", L"LOCALAPPDATA"}) {
        const std::wstring base = envVar(base_var);
        if (base.empty()) continue;
        QFile f(QString::fromStdWString(base + L"\\Dropbox\\info.json"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray bytes = f.readAll();
        for (auto& c : parseDropboxInfoJson(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())))) {
            addUnique(out, seen, std::move(c));
        }
    }
    const std::wstring profile = envVar(L"USERPROFILE");
    if (!profile.empty()) addUnique(out, seen, {CloudProvider::Dropbox, L"Dropbox", profile + L"\\Dropbox"});

    // Google Drive for desktop mounts a virtual drive (default G:) labelled "Google Drive" with a "My Drive" folder.
    const DWORD drives = GetLogicalDrives();
    for (int i = 3; i < 26; ++i) {  // D: .. Z:
        if (!(drives & (1u << i))) continue;
        const wchar_t letter = static_cast<wchar_t>(L'A' + i);
        const std::wstring root = std::wstring(1, letter) + L":\\";
        wchar_t vol[MAX_PATH] = {};
        if (!GetVolumeInformationW(root.c_str(), vol, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0)) continue;
        const std::wstring label(vol);
        if (label.find(L"Google Drive") == std::wstring::npos) continue;
        addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive (" + std::wstring(1, letter) + L":)", root + L"My Drive"});
        addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive (" + std::wstring(1, letter) + L":)", root.substr(0, 2)});
    }
    // Older "Backup and Sync" kept a folder in the user profile.
    if (!profile.empty()) {
        addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive", profile + L"\\Google Drive"});
        addUnique(out, seen, {CloudProvider::GoogleDrive, L"Google Drive", profile + L"\\My Drive"});
    }
    return out;
#endif
}

bool isInsideCloudFolder(const std::wstring& path, const std::vector<CloudFolder>& folders, CloudFolder* out) {
    const std::wstring norm = normalizeSeparators(path);
    for (const auto& f : folders) {
        if (isSubpathOrEqual(norm, f.path)) {
            if (out) *out = f;
            return true;
        }
    }
    return false;
}

}  // namespace iao::platform
