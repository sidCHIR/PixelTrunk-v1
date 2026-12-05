#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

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
    const std::wstring mutex_name = L"Local\\" + pipe_name_.toStdWString();
    HANDLE h = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    const DWORD last_err = GetLastError();
    if (h == nullptr) {
        return false;  // Fail closed
    }
    mutex_handle_ = h;

    if (last_err == ERROR_ALREADY_EXISTS) {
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
        CloseHandle(static_cast<HANDLE>(mutex_handle_));
        mutex_handle_ = nullptr;
    }
    is_primary_ = false;
}

bool SingleInstanceGuard::isPythonRc62InstanceRunning() {
    const std::string payload = std::string("IndieAssetOrganizer_v09_SingleInstance:") + currentUserNameUtf8();
    const std::string hex = sha256BytesHex(payload.data(), payload.size()).substr(0, 20);
    const std::wstring py_mutex = L"Local\\iao_" + utf8ToWide(hex);
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, py_mutex.c_str());
    if (h != nullptr) {
        CloseHandle(h);
        return true;
    }
    return false;
}

}  // namespace iao::platform
