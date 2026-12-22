#pragma once

#include <QNetworkProxy>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <utility>

namespace live_test {

// A loopback-only relay keeps the fault injection local to this particular
// SSH client. No host routes, adapters or remote processes are manipulated.
class Relay final : public QTcpServer {
    QList<QTcpSocket *> sockets_;
    void pump(QTcpSocket *from, QTcpSocket *to) {
        if (stalled || to->state() != QAbstractSocket::ConnectedState || !from->bytesAvailable()) return;
        const auto n = to->write(from->readAll());
        if (n > 0) bytes += n;
    }
    void forward(QTcpSocket *from, QTcpSocket *to) {
        from->setReadBufferSize(256 * 1024);
        connect(from, &QTcpSocket::readyRead, this, [this, from, to] { pump(from, to); });
        connect(from, &QTcpSocket::disconnected, this, [this, from, to] {
            pump(from, to);
            to->disconnectFromHost();
        });
        connect(from, &QTcpSocket::errorOccurred, this, [=](QAbstractSocket::SocketError) {
            if (from->state() == QAbstractSocket::UnconnectedState) to->disconnectFromHost();
        });
    }
public:
    int accepted = 0;
    qint64 bytes = 0; // SSH, both directions, excluding IP/TCP headers
    bool stalled = false; // release via cut(), never forward stale bytes
    explicit Relay(const QString &host, quint16 port = 22) {
        connect(this, &QTcpServer::newConnection, this, [this, host, port] {
            while (auto *client = nextPendingConnection()) {
                auto *remote = new QTcpSocket(this);
                remote->setProxy(QNetworkProxy::NoProxy);
                sockets_ << client << remote;
                ++accepted;
                forward(client, remote);
                forward(remote, client);
                // SSH may write its banner before the upstream connection completes.
                connect(remote, &QTcpSocket::connected, this, [this, client, remote] { pump(client, remote); });
                remote->connectToHost(host, port);
            }
        });
    }
    void cut() {
        for (auto *socket : std::as_const(sockets_)) {
            socket->abort();
            socket->deleteLater();
        }
        sockets_.clear();
        stalled = false;
    }
    bool idle() const {
        for (auto *socket : sockets_)
            if (socket->state() != QAbstractSocket::UnconnectedState) return false;
        return true;
    }
};

template<class Widget>
Widget *visible(QWidget &parent, const char *name) {
    for (auto *w : parent.findChildren<Widget *>(QString::fromLatin1(name)))
        if (w->isVisible()) return w;
    return nullptr;
}

inline bool click(QWidget &parent, const char *name) {
    auto *button = visible<QPushButton>(parent, name);
    if (!button || !button->isEnabled()) return false;
    // A click may run a modal event loop. Keep the timeout timer independent.
    QTimer::singleShot(0, button, &QPushButton::click);
    return true;
}

} // namespace live_test
