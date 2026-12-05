#pragma once

#include "core/filesystem_engine.hpp"
#include "core/types.hpp"

#include <QObject>
#include <QString>
#include <QThread>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace iao {

class FilesystemWatcher;
class ThumbnailPipeline;

class OperationCoordinator : public QObject {
    Q_OBJECT

public:
    struct TaskSpec {
        std::string operation_type;
        std::string project_id;
        std::int64_t initial_total_files = 0;
        std::uint64_t initial_total_bytes = 0;
        std::function<OperationOutcome(const EngineProgressSink&)> work_fn;
        std::function<void(const OperationOutcome&)> on_complete_gui;
    };

    explicit OperationCoordinator(QObject* parent = nullptr);
    ~OperationCoordinator() override;

    void setSubsystems(FilesystemWatcher* watcher, ThumbnailPipeline* thumbnails) noexcept;

    bool isBusy() const;
    bool hasActiveOrQueued(std::string_view project_id = {}) const;

    // Submit a background filesystem mutation task.
    // Returns 12-hex operation_id on acceptance, or std::nullopt if rejected when busy.
    std::optional<std::string> submit(TaskSpec spec, bool reject_if_busy = true);

    // Drops any unstarted queued jobs and waits cooperatively for any active mutation to complete.
    void shutdown();

    // Thread-safe helper allowing a worker task to invoke a modal prompt synchronously on the GUI thread
    // without nested event loops on the GUI thread.
    template <typename Fn>
    auto invokeBlockingOnGui(Fn&& fn) -> decltype(fn()) {
        using Ret = decltype(fn());
        if (QThread::currentThread() == this->thread()) {
            return fn();
        }
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        std::optional<Ret> result;
        QMetaObject::invokeMethod(
            this,
            [&]() {
                result.emplace(fn());
                {
                    std::lock_guard lk(m);
                    done = true;
                }
                cv.notify_one();
            },
            Qt::QueuedConnection);
        std::unique_lock lk(m);
        cv.wait(lk, [&]() { return done; });
        return std::move(*result);
    }

signals:
    void busyChanged(bool busy);
    void progressChanged(const iao::OperationProgress& progress);
    void operationFinished(const iao::OperationProgress& final_progress, const iao::OperationOutcome& outcome);
    void operationRejected(const QString& project_id, const QString& reason);

private:
    struct QueuedItem {
        std::string operation_id;
        TaskSpec spec;
    };

    void workerLoop();
    void emitProgressQueued(const OperationProgress& snap);

    FilesystemWatcher* watcher_ = nullptr;
    ThumbnailPipeline* thumbnails_ = nullptr;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<QueuedItem> queue_;
    std::string active_project_id_;
    bool has_active_ = false;
    std::atomic<bool> shutting_down_{false};
    std::thread worker_;
};

}  // namespace iao

Q_DECLARE_METATYPE(iao::OperationProgress)
Q_DECLARE_METATYPE(iao::OperationOutcome)
