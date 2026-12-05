#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace iao {

class FilesystemWatcher : public QObject {
    Q_OBJECT

public:
    explicit FilesystemWatcher(QObject* parent = nullptr, int debounce_ms = 260);
    ~FilesystemWatcher() override;

    void setWatchRoots(const std::vector<std::wstring>& roots);
    void stop();

    void suppress();
    void resume(bool emit_if_dirty = false);
    bool isSuppressed() const noexcept { return suppress_depth_.load(std::memory_order_acquire) > 0; }

signals:
    void changed();
    void changedPaths(const QStringList& paths, bool overflowed);

private slots:
    void onRawBatchFromWorker(const QStringList& paths, bool overflowed);
    void flushDebounced();

private:
    void workerLoop();

    int debounce_ms_ = 260;
    QTimer debounce_timer_;

    mutable std::mutex mutex_;
    std::vector<std::wstring> desired_roots_;
    std::unordered_set<std::wstring> pending_paths_;
    bool pending_overflow_ = false;
    bool dirty_while_suppressed_ = false;

    std::atomic<int> suppress_depth_{0};
    std::atomic<bool> stopping_{false};
    void* stop_event_ = nullptr;
    void* reconfig_event_ = nullptr;
    std::thread worker_;
};

}  // namespace iao
