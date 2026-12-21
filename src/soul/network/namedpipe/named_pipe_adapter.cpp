#include "soul/network/namedpipe/named_pipe_adapter.h"
#include <QLocalSocket>
#include "soul/core/result.h"
#include "soul/network/network_error.h"

namespace sc {
namespace network {

namespace {

QString normalizePipeName(const QUrl& url) {
    const QString host = url.host();
    if (!host.isEmpty()) {
        return host;
    }
    return url.path();
}

NetworkErrorCode mapLocalSocketError(QLocalSocket::LocalSocketError error) {
    switch (error) {
    case QLocalSocket::ConnectionRefusedError:
    case QLocalSocket::SocketAccessError:
        return NetworkErrorCode::ConnectionRefused;
    case QLocalSocket::ServerNotFoundError:
        return NetworkErrorCode::HostNotFound;
    case QLocalSocket::SocketTimeoutError:
        return NetworkErrorCode::Timeout;
    case QLocalSocket::PeerClosedError:
        return NetworkErrorCode::RemoteHostClosed;
    case QLocalSocket::SocketResourceError:
    case QLocalSocket::DatagramTooLargeError:
    case QLocalSocket::ConnectionError:
    case QLocalSocket::UnsupportedSocketOperationError:
    case QLocalSocket::UnknownSocketError:
    case QLocalSocket::OperationError:
    default:
        return NetworkErrorCode::Unknown;
    }
}

} // namespace

class NamedPipeAdapter::Impl {
public:
    explicit Impl(NamedPipeAdapter* owner)
        : q(owner) {
    }

    ~Impl() {
        teardown();
    }

    void connectTo(const QUrl& url) {
        teardown();

        const QString scheme = url.scheme().toLower();
        if (scheme != QStringLiteral("pipe") && scheme != QStringLiteral("namedpipe")) {
            emitError(NetworkErrorCode::InvalidResponse,
                      QStringLiteral("Unsupported named pipe URL scheme: %1").arg(url.scheme()));
            return;
        }
        const QString pipeName = normalizePipeName(url);
        if (pipeName.isEmpty()) {
            emitError(NetworkErrorCode::InvalidResponse,
                      QStringLiteral("Named pipe URL missing pipe name"));
            return;
        }

        m_socket = std::make_unique<QLocalSocket>();
        QObject::connect(m_socket.get(), &QLocalSocket::connected, q, [this]() {
            m_connected = true;
            q->updateState(NetworkState::Connected);
            emit q->connected();
        });
        QObject::connect(m_socket.get(), &QLocalSocket::disconnected, q, [this]() {
            onRemoteDisconnected();
        });
        QObject::connect(m_socket.get(), &QLocalSocket::readyRead, q, [this]() {
            onReadyRead();
        });
        QObject::connect(m_socket.get(), &QLocalSocket::errorOccurred, q,
                         [this](QLocalSocket::LocalSocketError error) {
                             onSocketError(error);
                         });
        m_socket->connectToServer(pipeName);
    }

    Result<NetworkMessage> send(const NetworkMessage& message) {
        if (!m_connected || !m_socket ||
            m_socket->state() != QLocalSocket::ConnectedState) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::ConnectionRefused,
                             QStringLiteral("Named pipe not connected")));
        }
        const QByteArray payload = message.payload;
        const qint64 written = m_socket->write(payload);
        if (written < 0) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::Unknown,
                             QStringLiteral("Named pipe write failed: %1")
                                 .arg(m_socket->errorString())));
        }
        if (written != static_cast<qint64>(payload.size())) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::Unknown,
                             QStringLiteral("Named pipe partial write: %1/%2")
                                 .arg(written)
                                 .arg(payload.size())));
        }
        m_socket->flush();
        q->updateState(NetworkState::Working);

        NetworkMessage response;
        response.metadata[QStringLiteral("protocol")] = QStringLiteral("pipe");
        response.metadata[QStringLiteral("bytesWritten")] = written;
        response.metadata[QStringLiteral("sequence")] = ++m_sequence;
        return Result<NetworkMessage>(response);
    }

    void disconnect() {
        teardown();
    }

    bool isConnected() const {
        return m_connected;
    }

private:
    void onReadyRead() {
        if (!m_socket) {
            return;
        }
        const QByteArray data = m_socket->readAll();
        if (data.isEmpty()) {
            return;
        }
        NetworkMessage msg;
        msg.payload = data;
        msg.metadata[QStringLiteral("protocol")] = QStringLiteral("pipe");
        msg.metadata[QStringLiteral("sequence")] = ++m_sequence;
        emit q->received(msg);
    }

    void onRemoteDisconnected() {
        const bool wasConnected = m_connected;
        m_connected = false;
        if (q->state() != NetworkState::Disconnected) {
            q->updateState(NetworkState::Disconnected);
        }
        if (wasConnected) {
            emit q->disconnected();
        }
    }

    void onSocketError(QLocalSocket::LocalSocketError error) {
        const QString text = m_socket ? m_socket->errorString()
                                      : QStringLiteral("Named pipe socket error");
        emit q->error(NetworkError(mapLocalSocketError(error), text));

        const bool wasConnected = m_connected;
        m_connected = false;
        if (q->state() != NetworkState::Disconnected) {
            q->updateState(NetworkState::Disconnected);
        }
        if (wasConnected) {
            emit q->disconnected();
        }
    }

    void emitError(NetworkErrorCode code, const QString& text) {
        if (q->state() == NetworkState::Connecting && !m_connected) {
            q->updateState(NetworkState::Disconnected);
        }
        emit q->error(NetworkError(code, text));
    }

    void teardown() {
        if (m_socket) {
            QObject::disconnect(m_socket.get(), nullptr, q, nullptr);
            m_socket->abort();
            m_socket.reset();
        }
        m_connected = false;
    }

    NamedPipeAdapter* q;
    std::unique_ptr<QLocalSocket> m_socket;
    bool m_connected = false;
    int m_sequence = 0;
};

NamedPipeAdapter::NamedPipeAdapter(QObject* parent)
    : NetworkAdapterBase(parent)
    , d(new Impl(this)) {
}

NamedPipeAdapter::~NamedPipeAdapter() = default;

Result<NetworkMessage> NamedPipeAdapter::doSend(const NetworkMessage& message) {
    return d->send(message);
}

void NamedPipeAdapter::doSendAsync(const NetworkMessage& message, ResponseCallback callback) {
    callback(d->send(message));
}

void NamedPipeAdapter::doConnect(const QUrl& url) {
    d->connectTo(url);
}

void NamedPipeAdapter::doDisconnect() {
    d->disconnect();
}

bool NamedPipeAdapter::doIsConnected() const {
    return d->isConnected();
}

} // namespace network
} // namespace sc
