#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace iao::platform {

enum class CloudProvider { OneDrive, Dropbox, GoogleDrive };

struct CloudFolder {
    CloudProvider provider = CloudProvider::OneDrive;
    std::wstring label;  // e.g. "OneDrive (Personal)", "Dropbox (Business)", "Google Drive (G:)"
    std::wstring path;   // local folder kept in sync by the provider's desktop app
};

const wchar_t* cloudProviderName(CloudProvider p) noexcept;

// Finds the local folders that the OneDrive, Dropbox and Google Drive desktop apps keep in sync.
// PixelTrunk never talks to the providers' servers: their own apps handle sign-in and syncing,
// so it works offline, needs no account in PixelTrunk and no API keys.
std::vector<CloudFolder> detectCloudFolders();

// Parses Dropbox's info.json ({"personal":{"path":…},"business":{"path":…}}). Exposed for tests.
std::vector<CloudFolder> parseDropboxInfoJson(std::string_view json_utf8);

// Which provider a path lives under, if any (by checking it against detected folders).
bool isInsideCloudFolder(const std::wstring& path, const std::vector<CloudFolder>& folders, CloudFolder* out = nullptr);

}  // namespace iao::platform
