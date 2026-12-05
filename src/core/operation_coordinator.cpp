#include "core/operation_coordinator.hpp"
#include "core/filesystem_watcher.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QMetaObject>
#include <QThread>

#include <chrono>

namespace iao {

OperationCoordinator::OperationCoordinator(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<iao::OperationProgress>("iao::OperationProgress");
    qRegisterMetaType<iao::OperationOutcome>("iao::OperationOutcome");
    worker_ = std::thread([this]() { workerLoop(); });
}

OperationCoordinator::~OperationCoordinator() {
    shutdown();
}

void OperationCoordinator::setSubsystems(
    FilesystemWatcher* watcher,
    ThumbnailPipeline* thumbnails) noexcept {
    std::lock_guard lock(mutex_);
    watcher_ = watcher;
    thumbnails_ = thumbnails;
}

bool OperationCoordinator::isBusy() const {
    std::lock_guard lock(mutex_);
    return has_active_ || !queue_.empty();
}

bool OperationCoordinator::hasActiveOrQueued(std::string_view project_id) const {
    std::lock_guard lock(mutex_);
    if (project_id.empty()) {
        return has_active_ || !queue_.empty();
    }
    if (has_active_ && active_project_id_ == project_id) {
        return true;
    }
    for (const auto& q : queue_) {
        if (q.spec.project_id == project_id) {
            return true;
        }
    }
    return false;
}

std::optional<std::string> OperationCoordinator::submit(TaskSpec spec, bool reject_if_busy) {
    if (shutting_down_.load(std::memory_order_acquire) || !spec.work_fn) {
        return std::nullopt;
    }

    const std::string op_id = platform::generateHexId32().substr(0, 12);
    bool became_busy = false;
    OperationProgress initial;
    {
        std::lock_guard lock(mutex_);
        if (reject_if_busy) {
            const bool busy_for_proj = has_active_ || !queue_.empty();
            if (busy_for_proj) {
                const QString pid = QString::fromStdString(spec.project_id);
                emit operationRejected(pid, QStringLiteral("Another filesystem operation is already in progress."));
                return std::nullopt;
            }
        }
        became_busy = (!has_active_ && queue_.empty());
        // PT-AUD-003: build the snapshot from the local spec while the lock is held and
        // BEFORE publishing the item. queue_ is never dereferenced after unlock.
        initial.operation_id = op_id;
        initial.operation_type = spec.operation_type;
        initial.project_id = spec.project_id;
        initial.total_files = spec.initial_total_files;
        initial.total_bytes = spec.initial_total_bytes;
        initial.current_phase = OperationPhase::Queued;
        initial.current_status = phaseDisplayText(OperationPhase::Queued);
        queue_.push_back(QueuedItem{op_id, std::move(spec)});
    }

    if (became_busy) {
        if (watcher_) watcher_->suppress();
        if (thumbnails_) thumbnails_->setHeavyMutationActive(true);
        emit busyChanged(true);
    }

    emit progressChanged(initial);

    cv_.notify_one();
    return op_id;
}

void OperationCoordinator::shutdown() {
    bool expected = false;
    if (!shutting_down_.compare_exchange_strong(expected, true)) {
        if (worker_.joinable()) {
            worker_.join();
        }
        return;
    }
    {
        std::lock_guard lock(mutex_);
        queue_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void OperationCoordinator::emitProgressQueued(const OperationProgress& snap) {
    QMetaObject::invokeMethod(
        this,
        [this, snap]() {
            if (!shutting_down_.load(std::memory_order_acquire)) {
                emit progressChanged(snap);
            }
        },
        Qt::QueuedConnection);
}

void OperationCoordinator::workerLoop() {
    using Clock = std::chrono::steady_clock;
    constexpr auto kMinProgressInterval = std::chrono::milliseconds(80);

    while (true) {
        QueuedItem current;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this]() {
                return shutting_down_.load(std::memory_order_acquire) || !queue_.empty();
            });
            if (shutting_down_.load(std::memory_order_acquire) && queue_.empty()) {
                return;
            }
            current = std::move(queue_.front());
            queue_.pop_front();
            has_active_ = true;
            active_project_id_ = current.spec.project_id;
        }

        OperationProgress prog;
        prog.operation_id = current.operation_id;
        prog.operation_type = current.spec.operation_type;
        prog.project_id = current.spec.project_id;
        prog.total_files = current.spec.initial_total_files;
        prog.total_bytes = current.spec.initial_total_bytes;
        prog.current_phase = OperationPhase::Validating;
        prog.current_status = phaseDisplayText(OperationPhase::Validating);
        emitProgressQueued(prog);

        auto last_emit = Clock::now() - kMinProgressInterval;

        EngineProgressSink sink;
        sink.onStartRunning = [&](std::int64_t total_files, std::uint64_t total_bytes) {
            prog.total_files = total_files;
            prog.total_bytes = total_bytes;
            prog.current_phase = OperationPhase::Running;
            prog.current_status = phaseDisplayText(OperationPhase::Running);
            last_emit = Clock::now();
            emitProgressQueued(prog);
        };
        sink.onAdvance = [&](
                             std::int64_t comp_d,
                             std::int64_t fail_d,
                             std::int64_t skip_d,
                             std::uint64_t bytes_d,
                             std::string_view item_name) {
            if (prog.current_phase == OperationPhase::Validating) {
                prog.current_phase = OperationPhase::Running;
                prog.current_status = phaseDisplayText(OperationPhase::Running);
            }
            prog.completed_files += comp_d;
            prog.failed_files += fail_d;
            prog.skipped_files += skip_d;
            prog.bytes_transferred += bytes_d;
            if (!item_name.empty()) {
                prog.current_item.assign(item_name.data(), item_name.size());
            }
            const auto now = Clock::now();
            if (now - last_emit >= kMinProgressInterval) {
                last_emit = now;
                emitProgressQueued(prog);
            }
        };
        // Note: Active mutations never abort mid-flight to preserve journal integrity.
        sink.isCancelled = []() { return false; };

        OperationOutcome outcome;
        try {
            outcome = current.spec.work_fn(sink);
        } catch (const std::exception& ex) {
            outcome.ok = false;
            outcome.message = std::string("Unexpected operation error: ") + ex.what();
        } catch (...) {
            outcome.ok = false;
            outcome.message = "Unexpected unknown error in operation worker.";
        }

        // Reconcile final counts & terminal phase
        if (prog.completed_files == 0 && !outcome.completed.empty()) {
            prog.completed_files = static_cast<std::int64_t>(outcome.completed.size());
        }
        if (prog.failed_files == 0 && !outcome.failed.empty()) {
            prog.failed_files = static_cast<std::int64_t>(outcome.failed.size());
        }
        if (prog.skipped_files == 0 && !outcome.skipped.empty()) {
            prog.skipped_files = static_cast<std::int64_t>(outcome.skipped.size());
        }
        if (prog.total_files == 0) {
            prog.total_files = prog.completed_files + prog.failed_files + prog.skipped_files;
        }
        if (outcome.bytes_transferred > prog.bytes_transferred) {
            prog.bytes_transferred = outcome.bytes_transferred;
        }

        if (outcome.requires_recovery_review) {
            prog.current_phase = OperationPhase::RecoveryRequired;
        } else if (outcome.ok && outcome.failed.empty()) {
            prog.current_phase = OperationPhase::Completed;
        } else if (!outcome.completed.empty() && !outcome.failed.empty()) {
            prog.current_phase = OperationPhase::CompletedWithFailures;
        } else {
            prog.current_phase = OperationPhase::Failed;
        }
        prog.current_status = outcome.message.empty()
                                  ? std::string(phaseDisplayText(prog.current_phase))
                                  : outcome.message;

        bool now_idle = false;
        {
            std::lock_guard lock(mutex_);
            has_active_ = false;
            active_project_id_.clear();
            now_idle = queue_.empty();
        }

        auto on_complete_cb = std::move(current.spec.on_complete_gui);
        QMetaObject::invokeMethod(
            this,
            [this, prog, outcome = std::move(outcome), on_complete_cb = std::move(on_complete_cb), now_idle]() {
                if (!shutting_down_.load(std::memory_order_acquire)) {
                    emit progressChanged(prog);
                    if (on_complete_cb) {
                        on_complete_cb(outcome);
                    }
                    emit operationFinished(prog, outcome);
                    if (now_idle) {
                        if (thumbnails_) thumbnails_->setHeavyMutationActive(false);
                        // Resume with emit: external changes that arrived during the operation must not be lost.
                        if (watcher_) watcher_->resume(true);
                        emit busyChanged(false);
                    }
                }
            },
            Qt::QueuedConnection);
    }
}

}  // namespace iao
