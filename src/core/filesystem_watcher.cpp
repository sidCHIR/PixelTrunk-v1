#include "core/filesystem_watcher.hpp"
#include "core/directory_scanner.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <QMetaObject>

#include <memory>

namespace iao {

namespace {

bool isIgnoredWatchRelativePath(std::wstring_view rel_path) noexcept {
    if (rel_path.empty()) return true;
    // Check every path segment for temp staging or excluded infrastructure dirs
    std::size_t pos = 0;
    while (pos < rel_path.size()) {
        const std::size_t next_sep = rel_path.find_first_of(L"\\/", pos);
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

}  // namespace

FilesystemWatcher::FilesystemWatcher(QObject* parent, int debounce_ms)
    : QObject(parent), debounce_ms_(std::max(50, debounce_ms)) {
    debounce_timer_.setParent(this);
    debounce_timer_.setSingleShot(true);
    debounce_timer_.setInterval(debounce_ms_);
    connect(&debounce_timer_, &QTimer::timeout, this, &FilesystemWatcher::flushDebounced);

    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    reconfig_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    worker_ = std::thread(&FilesystemWatcher::workerLoop, this);
}

FilesystemWatcher::~FilesystemWatcher() {
    stop();
    if (stop_event_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    if (reconfig_event_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(reconfig_event_));
        reconfig_event_ = nullptr;
    }
}

void FilesystemWatcher::setWatchRoots(const std::vector<std::wstring>& roots) {
    std::vector<std::wstring> clean;
    clean.reserve(roots.size());
    for (const auto& r : roots) {
        auto c = platform::canonicalPath(r, true);
        if (!c.has_value()) continue;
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
        SetEvent(static_cast<HANDLE>(reconfig_event_));
    }
}

void FilesystemWatcher::stop() {
    stopping_.store(true, std::memory_order_release);
    debounce_timer_.stop();
    if (stop_event_ != nullptr) {
        SetEvent(static_cast<HANDLE>(stop_event_));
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

    auto rebuildWatches = [&]() {
        watches.clear();
        std::vector<std::wstring> roots_snapshot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            roots_snapshot = desired_roots_;
        }
        for (const auto& root : roots_snapshot) {
            const std::wstring ext = platform::toExtendedPath(root);
            HANDLE dh = CreateFileW(
                ext.c_str(),
                FILE_LIST_DIRECTORY,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT,
                nullptr);
            if (dh == INVALID_HANDLE_VALUE) continue;

            BY_HANDLE_FILE_INFORMATION bhfi{};
            if (GetFileInformationByHandle(dh, &bhfi) && platform::hasReparseAttribute(bhfi.dwFileAttributes)) {
                CloseHandle(dh);
                continue;
            }

            auto rw = std::make_unique<RootWatch>();
            rw->root_path = root;
            rw->dir_handle = dh;
            rw->io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (rw->io_event != nullptr && rw->arm()) {
                watches.push_back(std::move(rw));
            }
        }
    };

    rebuildWatches();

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
            INFINITE);

        if (res == WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire)) {
            break;
        }
        if (res == WAIT_OBJECT_0 + 1) {
            rebuildWatches();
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
                const DWORD err = GetLastError();
                if (err == ERROR_NOTIFY_ENUM_DIR) {
                    overflow = true;
                    batch.append(QString::fromStdWString(rw.root_path));
                }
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
                        if (!full.empty() && full.back() != L'\\') full.push_back(L'\\');
                        full.append(rel);
                        batch.append(QString::fromStdWString(platform::normalizeSeparators(full)));
                    }
                    if (fni->NextEntryOffset == 0) break;
                    offset += fni->NextEntryOffset;
                }
            }

            if (!rw.arm()) {
                watches.erase(watches.begin() + static_cast<std::ptrdiff_t>(idx));
            }

            if (!batch.isEmpty() || overflow) {
                QMetaObject::invokeMethod(
                    this,
                    [this, batch = std::move(batch), overflow]() {
                        onRawBatchFromWorker(batch, overflow);
                    },
                    Qt::QueuedConnection);
            }
        } else {
            break;
        }
    }
}

}  // namespace iao
