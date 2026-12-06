#pragma once
// A tiny HTTP/1.1 server on 127.0.0.1 for the online-drive tests (no TLS, one request per connection).
#include <QByteArray>
#include <QHostAddress>
#include <QMap>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>

#include <functional>
#include <memory>
#include <vector>

struct MockRequest {
    QByteArray method, path;
    QMap<QByteArray, QByteArray> headers;  // lower-case names
    QByteArray body;
};

class MockServer : public QObject {
public:
    std::vector<MockRequest> requests;
    std::function<QByteArray(const MockRequest&, int* status, QByteArray* extra_headers)> handler;
    QTcpServer server;
    QByteArray base() const { return "http://127.0.0.1:" + QByteArray::number(server.serverPort()); }

    MockServer() {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this]() {
            while (auto* s = server.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, s, [this, s, buf]() {
                    *buf += s->readAll();
                    const int he = buf->indexOf("\r\n\r\n");
                    if (he < 0) return;
                    MockRequest r;
                    const QList<QByteArray> lines = buf->left(he).split('\n');
                    const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
                    r.method = first.value(0);
                    r.path = first.value(1);
                    for (int i = 1; i < lines.size(); ++i) {
                        const int c = lines[i].indexOf(':');
                        if (c > 0) r.headers[lines[i].left(c).trimmed().toLower()] = lines[i].mid(c + 1).trimmed();
                    }
                    const int len = r.headers.value("content-length", "0").toInt();
                    if (buf->size() - (he + 4) < len) return;
                    r.body = buf->mid(he + 4, len);
                    buf->clear();
                    requests.push_back(r);
                    int status = 200;
                    QByteArray extra;
                    const QByteArray body = handler ? handler(r, &status, &extra) : QByteArray("{}");
                    s->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                             QByteArray::number(body.size()) + "\r\n" + extra + "\r\n" + body);
                    s->flush();
                    s->disconnectFromHost();
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
};

