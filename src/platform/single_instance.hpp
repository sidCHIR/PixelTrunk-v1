#pragma once

#include <QObject>
#include <QString>

class QLocalServer;

namespace iao::platform {

class SingleInstanceGuard : public QObject {
    Q_OBJECT

public:
    explicit SingleInstanceGuard(
        const QString& instance_id = QStringLiteral("IndieAssetOrganizer_Native_v1"),
        const QString& data_dir_key = QString(),
        QObject* parent = nullptr);
    ~SingleInstanceGuard() override;

    // Acquire primary instance lock, or signal running primary instance and return false.
    bool acquireOrActivate(int timeout_ms = 1200);
    void release() noexcept;

    bool isPrimary() const noexcept { return is_primary_; }
    QString pipeName() const { return pipe_name_; }

    // Check whether Python RC6.2 is currently running on the default Python data dir
    static bool isPythonRc62InstanceRunning();

signals:
    void activateRequested();

private slots:
    void onNewConnection();

private:
    static QString buildPipeKey(const QString& app_id, const QString& extra_scope);

    QString instance_id_;
    QString pipe_name_;
    void* mutex_handle_ = nullptr;
    QLocalServer* server_ = nullptr;
    bool is_primary_ = false;
};

}  // namespace iao::platform
