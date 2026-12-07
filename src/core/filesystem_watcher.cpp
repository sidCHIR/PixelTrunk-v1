#include "core/filesystem_watcher.hpp"
#include "core/directory_scanner.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include "platform/win32_compat.hpp"
#include <cerrno>
#include <cstdint>
#include <map>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#endif

#include <QMetaObject>

#include <algorithm>
#include <functional>
#include <memory>

namespace iao {

namespace {

bool isIgnoredWatchRelativePath(std::wstring_view rel_path) noexcept {
    if (rel_path.empty()) return true;
    // Check every path segment for temp staging or excluded infrastructure dirs
    std::size_t pos = 0;
    while (pos < rel_path.size()) {
        const std::size_t next_sep = rel_path.find_first_of(platform::nat(L"\\/"), pos);
        const std::wstring_view seg = (next_sep == std::wstring_view::npos)
                                          ? rel_path.substr(pos)
                                          : rel_path.substr(pos, next_sep - pos);
        if (!seg.empty()) {
            if (seg.starts_with(L".iao_") || seg.starts_with(L".import_") ||
                seg.starts_with(L".projects-") || seg.starts_with(L".prefs_v09-") ||
                DirectoryScanner::isExcludedInfrastructureDir(seg)) {
                return true;
            }
        }
        if (next_sep == std::wstring_view::npos) break;
        pos = next_sep + 1;
    }
    return false;
}

#ifndef _WIN32
// Linux: the stop / reconfigure "events" are eventfds; stored in the void* members as fd + 1 so 0 means "none".
void* fdToHandle(int fd) { return fd < 0 ? nullptr : reinterpret_cast<void*>(static_cast<std::intptr_t>(fd) + 1); }
int handleToFd(void* h) { return h ? static_cast<int>(reinterpret_cast<std::intptr_t>(h) - 1) : -1; }
void signalFd(void* h) {
    if (const int fd = handleToFd(h); fd >= 0) {
        const std::uint64_t one = 1;
        (void)::write(fd, &one, sizeof one);
    }
}
void drainFd(int fd) {
    std::uint64_t v = 0;
    (void)::read(fd, &v, sizeof v);
}
#endif

}  // namespace

FilesystemWatcher::FilesystemWatcher(QObject* parent, int debounce_ms)
    : QObject(parent), debounce_ms_(std::max(50, debounce_ms)) {
    debounce_timer_.setParent(this);
    debounce_timer_.setSingleShot(true);
    debounce_timer_.setInterval(debounce_ms_);
    connect(&debounce_timer_, &QTimer::timeout, this, &FilesystemWatcher::flushDebounced);

#ifdef _WIN32
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    reconfig_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#else
    stop_event_ = fdToHandle(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    reconfig_event_ = fdToHandle(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
#endif
    worker_ = std::thread(&FilesystemWatcher::workerLoop, this);
}

FilesystemWatcher::~FilesystemWatcher() {
    stop();
#ifdef _WIN32
    if (stop_event_ != nullptr) CloseHandle(static_cast<HANDLE>(stop_event_));
    if (reconfig_event_ != nullptr) CloseHandle(static_cast<HANDLE>(reconfig_event_));
#else
    if (stop_event_ != nullptr) ::close(handleToFd(stop_event_));
    if (reconfig_event_ != nullptr) ::close(handleToFd(reconfig_event_));
#endif
    stop_event_ = nullptr;
    reconfig_event_ = nullptr;
}

void FilesystemWatcher::setWatchRoots(const std::vector<std::wstring>& roots) {
    std::vector<std::wstring> clean;
    clean.reserve(roots.size());
    for (const auto& r : roots) {
        std::string canon_err;
        auto c = platform::canonicalPath(r, true, &canon_err);
        if (!c.has_value()) {
            // Keep currently-missing roots (unplugged drive, offline share) so the worker can re-arm them
            // when they return; never watch through a link.
            if (canon_err.find("reparse") != std::string::npos) continue;
            c = platform::normalizeSeparators(r);
            if (c->empty()) continue;
        }
        const bool dup = std::any_of(clean.begin(), clean.end(), [&](const std::wstring& ex) {
            return platform::equalsOrdinalIgnoreCase(ex, *c);
        });
        if (!dup && clean.size() < 60) {  // WaitForMultipleObjects limit (MAXIMUM_WAIT_OBJECTS - 2)
            clean.push_back(std::move(*c));
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (desired_roots_ == clean) return;
        desired_roots_ = std::move(clean);
    }
    if (reconfig_event_ != nullptr) {
#ifdef _WIN32
        SetEvent(static_cast<HANDLE>(reconfig_event_));
#else
        signalFd(reconfig_event_);
#endif
    }
}

void FilesystemWatcher::stop() {
    stopping_.store(true, std::memory_order_release);
    debounce_timer_.stop();
    if (stop_event_ != nullptr) {
#ifdef _WIN32
        SetEvent(static_cast<HANDLE>(stop_event_));
#else
        signalFd(stop_event_);
#endif
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

void FilesystemWatcher::suppress() {
    suppress_depth_.fetch_add(1, std::memory_order_acq_rel);
}

void FilesystemWatcher::resume(bool emit_if_dirty) {
    const int prev = suppress_depth_.fetch_sub(1, std::memory_order_acq_rel);
    if (prev <= 1) {
        suppress_depth_.store(0, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        if (emit_if_dirty && dirty_while_suppressed_) {
            dirty_while_suppressed_ = false;
            debounce_timer_.start();
        } else {
            dirty_while_suppressed_ = false;
            pending_paths_.clear();
            pending_overflow_ = false;
        }
    }
}

void FilesystemWatcher::onRawBatchFromWorker(const QStringList& paths, bool overflowed) {
    if (stopping_.load(std::memory_order_acquire)) return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const QString& p : paths) {
            pending_paths_.insert(p.toStdWString());
        }
        if (overflowed) pending_overflow_ = true;
        if (suppress_depth_.load(std::memory_order_acquire) > 0) {
            dirty_while_suppressed_ = true;
            return;
        }
    }
    debounce_timer_.start();
}

void FilesystemWatcher::flushDebounced() {
    if (stopping_.load(std::memory_order_acquire)) return;
    if (suppress_depth_.load(std::memory_order_acquire) > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        dirty_while_suppressed_ = true;
        return;
    }

    QStringList out;
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& w : pending_paths_) {
            out.append(QString::fromStdWString(w));
        }
        out.sort(Qt::CaseInsensitive);
        overflow = pending_overflow_;
        pending_paths_.clear();
        pending_overflow_ = false;
    }

    emit changedPaths(out, overflow);
    emit changed();
}

#ifdef _WIN32
void FilesystemWatcher::workerLoop() {
    struct RootWatch {
        std::wstring root_path;
        HANDLE dir_handle = INVALID_HANDLE_VALUE;
        HANDLE io_event = nullptr;
        OVERLAPPED ovl{};
        alignas(DWORD) std::vector<unsigned char> buffer;
        bool armed = false;

        RootWatch() : buffer(64 * 1024) {}
        ~RootWatch() {
            if (dir_handle != INVALID_HANDLE_VALUE) {
                CancelIoEx(dir_handle, &ovl);
                CloseHandle(dir_handle);
            }
            if (io_event != nullptr) {
                CloseHandle(io_event);
            }
        }
        bool arm() {
            ResetEvent(io_event);
            ovl = OVERLAPPED{};
            ovl.hEvent = io_event;
            const DWORD notify_mask =
                FILE_NOTIFY_CHANGE_FILE_NAME |
                FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_SIZE |
                FILE_NOTIFY_CHANGE_LAST_WRITE;
            armed = ReadDirectoryChangesW(
                        dir_handle,
                        buffer.data(),
                        static_cast<DWORD>(buffer.size()),
                        TRUE,
                        notify_mask,
                        nullptr,
                        &ovl,
                        nullptr) != 0;
            return armed;
        }
    };

    std::vector<std::unique_ptr<RootWatch>> watches;
    // Roots that are desired but could not be opened (unplugged drive, deleted folder, offline share).
    std::vector<std::wstring> missing_roots;

    auto openWatch = [&](const std::wstring& root) -> std::unique_ptr<RootWatch> {
        const std::wstring ext = platform::toExtendedPath(root);
        HANDLE dh = CreateFileW(
            ext.c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr);
        if (dh == INVALID_HANDLE_VALUE) return nullptr;

        BY_HANDLE_FILE_INFORMATION bhfi{};
        if (GetFileInformationByHandle(dh, &bhfi) && platform::pathIsLinkReparse(root, bhfi.dwFileAttributes)) {
            CloseHandle(dh);
            return nullptr;
        }
        auto rw = std::make_unique<RootWatch>();
        rw->root_path = root;
        rw->dir_handle = dh;
        rw->io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (rw->io_event == nullptr || !rw->arm()) return nullptr;
        return rw;
    };

    auto postBatch = [&](QStringList batch, bool overflow) {
        if (batch.isEmpty() && !overflow) return;
        QMetaObject::invokeMethod(
            this,
            [this, batch = std::move(batch), overflow]() { onRawBatchFromWorker(batch, overflow); },
            Qt::QueuedConnection);
    };

    // Incremental: keeps healthy watches (no event gap), opens new/missing roots, drops removed ones.
    // Returns roots that became watchable again so the UI can rescan them.
    auto syncWatches = [&]() -> QStringList {
        std::vector<std::wstring> desired;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            desired = desired_roots_;
        }
        watches.erase(std::remove_if(watches.begin(), watches.end(),
                                     [&](const std::unique_ptr<RootWatch>& w) {
                                         return std::none_of(desired.begin(), desired.end(), [&](const std::wstring& d) {
                                             return platform::equalsOrdinalIgnoreCase(d, w->root_path);
                                         });
                                     }),
                      watches.end());
        QStringList recovered;
        std::vector<std::wstring> still_missing;
        for (const auto& root : desired) {
            const bool have = std::any_of(watches.begin(), watches.end(), [&](const std::unique_ptr<RootWatch>& w) {
                return platform::equalsOrdinalIgnoreCase(w->root_path, root);
            });
            if (have) continue;
            if (auto rw = openWatch(root)) {
                const bool was_missing = std::any_of(missing_roots.begin(), missing_roots.end(), [&](const std::wstring& m) {
                    return platform::equalsOrdinalIgnoreCase(m, root);
                });
                if (was_missing) recovered.append(QString::fromStdWString(root));
                watches.push_back(std::move(rw));
            } else {
                still_missing.push_back(root);
            }
        }
        missing_roots = std::move(still_missing);
        return recovered;
    };

    syncWatches();

    // Missing roots are retried with exponential backoff (4 s .. 60 s): opening an offline network path
    // can block for many seconds, and a permanently deleted Source should not cost anything.
    constexpr DWORD kRetryMinMs = 4000;
    constexpr DWORD kRetryMaxMs = 60000;
    // Watched roots are also health-checked: a deleted folder, an offline share or some redirectors never
    // complete the pending ReadDirectoryChangesW, which would otherwise leave a dead watch forever.
    constexpr DWORD kHealthCheckMs = 5000;
    DWORD retry_ms = kRetryMinMs;
    ULONGLONG last_retry_tick = GetTickCount64();
    auto healthCheck = [&]() {
        QStringList gone;
        for (auto it = watches.begin(); it != watches.end();) {
            const DWORD attrs = GetFileAttributesW(platform::toExtendedPath((*it)->root_path).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                gone.append(QString::fromStdWString((*it)->root_path));
                missing_roots.push_back((*it)->root_path);
                it = watches.erase(it);  // closes the handle, letting a delete-pending folder go away
            } else {
                ++it;
            }
        }
        if (!gone.isEmpty()) {
            retry_ms = kRetryMinMs;
            postBatch(std::move(gone), true);
        }
    };
    while (!stopping_.load(std::memory_order_acquire)) {
        std::vector<HANDLE> wait_handles;
        wait_handles.reserve(2 + watches.size());
        wait_handles.push_back(static_cast<HANDLE>(stop_event_));
        wait_handles.push_back(static_cast<HANDLE>(reconfig_event_));
        for (const auto& rw : watches) {
            wait_handles.push_back(rw->io_event);
        }

        const DWORD res = WaitForMultipleObjects(
            static_cast<DWORD>(wait_handles.size()),
            wait_handles.data(),
            FALSE,
            kHealthCheckMs);

        if (res == WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire)) {
            break;
        }
        if (res == WAIT_OBJECT_0 + 1 || res == WAIT_TIMEOUT) {
            if (res == WAIT_TIMEOUT) {
                healthCheck();
                // Missing roots are retried on their own (backed-off) schedule.
                if (!missing_roots.empty() && GetTickCount64() - last_retry_tick < retry_ms) continue;
            }
            last_retry_tick = GetTickCount64();
            QStringList recovered = syncWatches();
            if (res == WAIT_OBJECT_0 + 1 || !recovered.isEmpty()) {
                retry_ms = kRetryMinMs;
            } else {
                retry_ms = std::min(retry_ms * 2, kRetryMaxMs);
            }
            if (!recovered.isEmpty()) postBatch(std::move(recovered), true);
            continue;
        }
        if (res == WAIT_FAILED) {
            // Never let the watcher thread die silently: rebuild from scratch after a short pause.
            Sleep(250);
            watches.clear();
            syncWatches();
            continue;
        }
        if (res >= WAIT_OBJECT_0 + 2 && res < WAIT_OBJECT_0 + 2 + watches.size()) {
            const std::size_t idx = res - (WAIT_OBJECT_0 + 2);
            auto& rw = *watches[idx];
            DWORD bytes_transferred = 0;
            const BOOL ok = GetOverlappedResult(rw.dir_handle, &rw.ovl, &bytes_transferred, FALSE);
            QStringList batch;
            bool overflow = false;

            if (!ok) {
                // ERROR_NOTIFY_ENUM_DIR (buffer overflow), ERROR_ACCESS_DENIED (root deleted),
                // ERROR_NETNAME_DELETED (share/drive gone): all require a rescan of this root.
                overflow = true;
                batch.append(QString::fromStdWString(rw.root_path));
            } else if (bytes_transferred == 0) {
                overflow = true;
                batch.append(QString::fromStdWString(rw.root_path));
            } else {
                std::size_t offset = 0;
                while (offset + sizeof(FILE_NOTIFY_INFORMATION) - sizeof(WCHAR) <= bytes_transferred) {
                    const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(rw.buffer.data() + offset);
                    const std::size_t wchar_cnt = fni->FileNameLength / sizeof(WCHAR);
                    const std::wstring_view rel(fni->FileName, wchar_cnt);
                    if (!isIgnoredWatchRelativePath(rel)) {
                        std::wstring full = rw.root_path;
                        if (!full.empty() && full.back() != platform::kSep) full.push_back(platform::kSep);
                        full.append(rel);
                        batch.append(QString::fromStdWString(platform::normalizeSeparators(full)));
                    }
                    if (fni->NextEntryOffset == 0) break;
                    offset += fni->NextEntryOffset;
                }
            }

            if (!rw.arm()) {
                // The root vanished or its volume went away. Track it as missing so it is re-armed as soon
                // as it comes back, instead of being unwatched for the rest of the session.
                missing_roots.push_back(rw.root_path);
                retry_ms = kRetryMinMs;
                if (batch.isEmpty()) batch.append(QString::fromStdWString(rw.root_path));
                overflow = true;
                watches.erase(watches.begin() + static_cast<std::ptrdiff_t>(idx));
            }
            postBatch(std::move(batch), overflow);
        }
    }
}

#else
// Linux: one inotify instance; every directory below each root gets its own watch (inotify is not recursive), and
// directories created later are added as they appear. Same contract as the Windows loop: batches of changed paths,
// "overflow" when a root needs a full rescan, missing roots retried with backoff, and a health check every 5 s.
void FilesystemWatcher::workerLoop() {
    const int ino = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (ino < 0) return;
    const int stop_fd = handleToFd(stop_event_);
    const int reconf_fd = handleToFd(reconfig_event_);
    constexpr std::uint32_t kMask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB |
                                    IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_DONT_FOLLOW;

    struct Dir {
        std::wstring root;  // the watch root it belongs to
        std::wstring path;  // absolute directory path
    };
    std::map<int, Dir> by_wd;
    std::vector<std::wstring> roots;          // currently watched
    std::vector<std::wstring> missing_roots;  // desired but not there
    bool exhausted = false;                   // ran out of inotify watches

    auto postBatch = [&](QStringList batch, bool overflow) {
        if (batch.isEmpty() && !overflow) return;
        QMetaObject::invokeMethod(
            this, [this, batch = std::move(batch), overflow]() { onRawBatchFromWorker(batch, overflow); }, Qt::QueuedConnection);
    };
    auto isDir = [](const std::wstring& p) {
        struct stat st{};
        return ::lstat(platform::wideToUtf8(p).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    };
    // Adds a watch on dir and every directory below it (not following links, skipping infrastructure folders).
    std::function<void(const std::wstring&, const std::wstring&)> addTree = [&](const std::wstring& root, const std::wstring& dir) {
        const std::string u = platform::wideToUtf8(dir);
        const int wd = ::inotify_add_watch(ino, u.c_str(), kMask);
        if (wd < 0) {
            if (errno == ENOSPC) exhausted = true;
            return;
        }
        by_wd[wd] = Dir{root, dir};
        DIR* d = ::opendir(u.c_str());
        if (!d) return;
        while (dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name == "." || name == "..") continue;
            if (e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) continue;
            const std::wstring child = dir + platform::kSepStr + platform::utf8ToWide(name);
            if (e->d_type == DT_UNKNOWN && !isDir(child)) continue;
            if (isIgnoredWatchRelativePath(platform::utf8ToWide(name))) continue;
            addTree(root, child);
        }
        ::closedir(d);
    };
    auto dropRoot = [&](const std::wstring& root) {
        for (auto it = by_wd.begin(); it != by_wd.end();) {
            if (it->second.root == root) {
                ::inotify_rm_watch(ino, it->first);
                it = by_wd.erase(it);
            } else {
                ++it;
            }
        }
        roots.erase(std::remove(roots.begin(), roots.end(), root), roots.end());
    };
    auto syncWatches = [&]() -> QStringList {
        std::vector<std::wstring> desired;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            desired = desired_roots_;
        }
        for (const auto& r : std::vector<std::wstring>(roots)) {
            if (std::find(desired.begin(), desired.end(), r) == desired.end()) dropRoot(r);
        }
        QStringList recovered;
        std::vector<std::wstring> still_missing;
        for (const auto& r : desired) {
            if (std::find(roots.begin(), roots.end(), r) != roots.end()) continue;
            if (!isDir(r)) {
                still_missing.push_back(r);
                continue;
            }
            addTree(r, r);
            roots.push_back(r);
            if (std::find(missing_roots.begin(), missing_roots.end(), r) != missing_roots.end()) recovered.append(QString::fromStdWString(r));
        }
        missing_roots = std::move(still_missing);
        return recovered;
    };
    syncWatches();

    constexpr std::uint64_t kRetryMinMs = 4000, kRetryMaxMs = 60000;
    std::uint64_t retry_ms = kRetryMinMs;
    std::uint64_t last_retry = GetTickCount64();
    alignas(inotify_event) char buf[64 * 1024];

    while (!stopping_.load(std::memory_order_acquire)) {
        pollfd fds[3] = {{stop_fd, POLLIN, 0}, {reconf_fd, POLLIN, 0}, {ino, POLLIN, 0}};
        const int pr = ::poll(fds, 3, 5000);
        if (stopping_.load(std::memory_order_acquire) || (fds[0].revents & POLLIN)) break;
        if (pr < 0) {
            if (errno == EINTR) continue;
            Sleep(250);
            continue;
        }
        if (pr == 0 || (fds[1].revents & POLLIN)) {
            const bool reconf = fds[1].revents & POLLIN;
            if (reconf) drainFd(reconf_fd);
            QStringList gone;
            for (const auto& r : std::vector<std::wstring>(roots)) {
                if (!isDir(r)) {
                    gone.append(QString::fromStdWString(r));
                    dropRoot(r);
                    missing_roots.push_back(r);
                }
            }
            if (!gone.isEmpty()) {
                retry_ms = kRetryMinMs;
                postBatch(std::move(gone), true);
            }
            if (!reconf && !missing_roots.empty() && GetTickCount64() - last_retry < retry_ms) continue;
            last_retry = GetTickCount64();
            QStringList recovered = syncWatches();
            retry_ms = (reconf || !recovered.isEmpty()) ? kRetryMinMs : std::min(retry_ms * 2, kRetryMaxMs);
            if (!recovered.isEmpty()) postBatch(std::move(recovered), true);
            if (exhausted) {  // too many folders for inotify: ask for full rescans of every root instead
                exhausted = false;
                QStringList all;
                for (const auto& r : roots) all.append(QString::fromStdWString(r));
                postBatch(std::move(all), true);
            }
            continue;
        }
        if (!(fds[2].revents & POLLIN)) continue;
        QStringList batch;
        bool overflow = false;
        for (;;) {
            const ssize_t n = ::read(ino, buf, sizeof buf);
            if (n <= 0) break;
            for (char* p = buf; p < buf + n;) {
                const auto* ev = reinterpret_cast<const inotify_event*>(p);
                p += sizeof(inotify_event) + ev->len;
                if (ev->mask & IN_Q_OVERFLOW) {
                    overflow = true;
                    for (const auto& r : roots) batch.append(QString::fromStdWString(r));
                    continue;
                }
                const auto it = by_wd.find(ev->wd);
                if (it == by_wd.end()) continue;
                const Dir dir = it->second;
                if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                    if (ev->mask & IN_IGNORED) by_wd.erase(it);
                    if (dir.path == dir.root) {  // the root itself went away
                        overflow = true;
                        batch.append(QString::fromStdWString(dir.root));
                    }
                    continue;
                }
                if (ev->len == 0) continue;
                const std::wstring name = platform::utf8ToWide(ev->name);
                std::wstring rel = dir.path.size() > dir.root.size() ? dir.path.substr(dir.root.size() + 1) + platform::kSepStr : std::wstring();
                rel += name;
                if (isIgnoredWatchRelativePath(rel)) continue;
                const std::wstring full = dir.path + platform::kSepStr + name;
                batch.append(QString::fromStdWString(full));
                if ((ev->mask & IN_ISDIR) && (ev->mask & (IN_CREATE | IN_MOVED_TO))) addTree(dir.root, full);
            }
        }
        if (exhausted) {
            exhausted = false;
            overflow = true;
        }
        postBatch(std::move(batch), overflow);
    }
    ::close(ino);
}
#endif

}  // namespace iao
