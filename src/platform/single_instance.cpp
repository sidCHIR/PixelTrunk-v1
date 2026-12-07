#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <QDir>
#include <QStandardPaths>
#include <cstdint>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <QLocalServer>
#include <QLocalSocket>

namespace iao::platform {

QString SingleInstanceGuard::buildPipeKey(const QString& app_id, const QString& extra_scope) {
    std::string payload = app_id.toStdString();
    payload.push_back(':');
    payload += currentUserNameUtf8();
    if (!extra_scope.isEmpty()) {
        payload.push_back(':');
        payload += wideToUtf8(caseFold(normalizeSeparators(extra_scope.toStdWString())));
    }
    const std::string hex = sha256BytesHex(payload.data(), payload.size()).substr(0, 20);
    return QStringLiteral("iao_nat_%1").arg(QString::fromStdString(hex));
}

SingleInstanceGuard::SingleInstanceGuard(
    const QString& instance_id,
    const QString& data_dir_key,
    QObject* parent)
    : QObject(parent),
      instance_id_(instance_id),
      pipe_name_(buildPipeKey(instance_id, data_dir_key)) {}

SingleInstanceGuard::~SingleInstanceGuard() {
    release();
}

bool SingleInstanceGuard::acquireOrActivate(int timeout_ms) {
#ifdef _WIN32
    const std::wstring mutex_name = L"Local\\" + pipe_name_.toStdWString();
    HANDLE h = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    const DWORD last_err = GetLastError();
    if (h == nullptr) {
        return false;  // Fail closed
    }
    mutex_handle_ = h;
    const bool already_running = last_err == ERROR_ALREADY_EXISTS;
#else
    // Linux: an advisory lock on a per-user file plays the role of the named mutex. The kernel drops it when the
    // process exits, even after a crash, so a stale lock never blocks the next start.
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty()) dir = QDir::tempPath();
    const QByteArray lock_path = QString(dir + QStringLiteral("/") + pipe_name_ + QStringLiteral(".lock")).toLocal8Bit();
    const int fd = ::open(lock_path.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return false;  // Fail closed
    const bool already_running = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
    if (already_running) ::close(fd);
    else mutex_handle_ = reinterpret_cast<void*>(static_cast<std::intptr_t>(fd) + 1);  // +1: fd 0 must not read as "none"
#endif

    if (already_running) {
        QLocalSocket sock;
        sock.connectToServer(pipe_name_);
        if (sock.waitForConnected(timeout_ms)) {
            sock.write("ACTIVATE\n");
            sock.flush();
            sock.waitForBytesWritten(400);
            sock.waitForReadyRead(400);
            sock.disconnectFromServer();
        }
        release();
        return false;
    }

    QLocalServer::removeServer(pipe_name_);
    server_ = new QLocalServer(this);
    connect(server_, &QLocalServer::newConnection, this, &SingleInstanceGuard::onNewConnection);
    if (!server_->listen(pipe_name_)) {
        release();
        return false;
    }
    is_primary_ = true;
    return true;
}

void SingleInstanceGuard::onNewConnection() {
    if (server_ == nullptr) return;
    while (server_->hasPendingConnections()) {
        QLocalSocket* client = server_->nextPendingConnection();
        if (client == nullptr) continue;
        if (client->bytesAvailable() == 0) {
            client->waitForReadyRead(300);
        }
        const QByteArray msg = client->readAll().trimmed();
        client->write("OK\n");
        client->flush();
        client->waitForBytesWritten(250);
        client->close();
        client->deleteLater();
        if (msg.startsWith("ACTIVATE") || msg.isEmpty()) {
            emit activateRequested();
        }
    }
}

void SingleInstanceGuard::release() noexcept {
    if (server_ != nullptr) {
        server_->close();
        server_->deleteLater();
        server_ = nullptr;
    }
    if (mutex_handle_ != nullptr) {
#ifdef _WIN32
        CloseHandle(static_cast<HANDLE>(mutex_handle_));
#else
        ::close(static_cast<int>(reinterpret_cast<std::intptr_t>(mutex_handle_) - 1));
#endif
        mutex_handle_ = nullptr;
    }
    is_primary_ = false;
}

bool SingleInstanceGuard::isPythonRc62InstanceRunning() {
#ifndef _WIN32
    return false;  // the old Python edition only ever shipped for Windows
#else
    const std::string payload = std::string("IndieAssetOrganizer_v09_SingleInstance:") + currentUserNameUtf8();
    const std::string hex = sha256BytesHex(payload.data(), payload.size()).substr(0, 20);
    const std::wstring py_mutex = L"Local\\iao_" + utf8ToWide(hex);
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, py_mutex.c_str());
    if (h != nullptr) {
        CloseHandle(h);
        return true;
    }
    return false;
#endif
}

}  // namespace iao::platform
