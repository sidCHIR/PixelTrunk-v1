# Online drives (backup, browse, download, restore): one-time app registration

PixelTrunk signs users in to Google Drive, Dropbox and OneDrive with OAuth 2.0 for desktop apps (browser sign-in,
PKCE, loopback redirect). Each provider needs PixelTrunk registered once, by you as the publisher. Users never see
any of this; they just click **Sign in**.

The IDs below are *not* secrets for desktop apps (they ship inside the program), but keep them in your build settings
rather than in the public repository if you prefer.

## 1. Dropbox

1. Go to <https://www.dropbox.com/developers/apps> → **Create app**.
2. Choose **Scoped access** → **Full Dropbox** (needed so users can browse and download their own asset packs;
   choose **App folder** instead if you only want backups, and browsing will then only show *Apps/PixelTrunk*).
3. **Permissions** tab: tick `files.content.write`, `files.content.read`, `files.metadata.read` and
   `account_info.read`, then **Submit**.
4. **Settings** tab → *OAuth 2* → *Redirect URIs*: add all three:
   `http://localhost:53682`, `http://localhost:53683`, `http://localhost:53684` (no trailing slash: Dropbox matches them exactly)
5. Copy the **App key** (no secret is needed; PKCE is used).

## 2. Google Drive

1. <https://console.cloud.google.com/> → create a project → **APIs & Services → Library** → enable **Google Drive API**.
2. **OAuth consent screen** (Google Auth Platform → Branding / Audience / Data access): External, app name *PixelTrunk*,
   add only the scope `.../auth/drive.file`, then **Publish app** (*In production*).
   Since 2.4 PixelTrunk asks only for `drive.file`, which Google classes as *non-sensitive*: no security assessment and
   no fee. PixelTrunk can see the backups it uploaded itself, on any PC where the user signs in, but not the rest of
   the user's Drive.
3. **Credentials → Create credentials → OAuth client ID → Application type: Desktop app**.
4. Copy the **Client ID** and **Client secret** (for desktop apps Google treats the secret as non-confidential).
   Loopback redirects (`http://127.0.0.1:<any port>`) are allowed automatically.

## 3. OneDrive (Microsoft)

1. <https://entra.microsoft.com/> → **App registrations → New registration**.
2. *Supported account types*: **Accounts in any organizational directory and personal Microsoft accounts**.
3. *Redirect URI*: platform **Public client/native (mobile & desktop)** → `http://localhost`.
4. **API permissions**: Microsoft Graph → Delegated → `Files.ReadWrite`, `User.Read`, `offline_access`.
5. **Authentication** → *Allow public client flows*: **Yes**.
6. Copy the **Application (client) ID**.

## 4. Put the IDs into PixelTrunk

## 4b. Ship them with the release (so users only click "Sign in")

Put the IDs in `packaging/cloud_apps.json` (same format as below). The release script copies that file next to
`PixelTrunk.exe`; every user then just clicks **Sign in with Google Drive / Dropbox / OneDrive** and approves in the
browser. Users never see client IDs; the *Developer: app keys…* link in the Online Drives window is only for people
who build PixelTrunk themselves.

Or at build time:

```
cmake -DPIXELTRUNK_DROPBOX_APP_KEY=xxxx -DPIXELTRUNK_GOOGLE_CLIENT_ID=xxxx.apps.googleusercontent.com \
      -DPIXELTRUNK_GOOGLE_CLIENT_SECRET=xxxx -DPIXELTRUNK_ONEDRIVE_CLIENT_ID=xxxxxxxx-xxxx-... ..
```

or, without rebuilding, in `%LOCALAPPDATA%\PixelTrunk\cloud_apps.json`:

```json
{
  "dropbox":  { "client_id": "your app key" },
  "google":   { "client_id": "….apps.googleusercontent.com", "client_secret": "…" },
  "onedrive": { "client_id": "00000000-0000-0000-0000-000000000000" }
}
```

## How it behaves

* *Actions → Online Backup*: sign in per provider, then **Back up here**.
* *Actions → Browse Online Drive*: open folders in the signed-in drive, select files or folders and **Download into
  Workspace** (into the folder that is open, keeping sub-folders; nothing local is ever overwritten). A folder that holds
  a PixelTrunk backup (it has `manifest.json`) shows **Restore This Backup**: it is downloaded and the normal restore
  runs.
* Users who signed in with 2.1 should sign out and in again once, so the provider grants the new read permission.
* The backup (manifest, tags/notes/credits database, optional Workspace files) is uploaded to
  `PixelTrunk Backups/<project>/<date-time>/`; files over 8 MB go up in chunks and survive slow connections.
* Sign-in tokens are encrypted with Windows DPAPI for the current Windows user (`cloud_tokens.bin`) and refreshed
  automatically. **Sign out** deletes them.
* The local-folder method (*Back up Project to Cloud or Folder*, using the providers' desktop apps) keeps working without
  any registration.
