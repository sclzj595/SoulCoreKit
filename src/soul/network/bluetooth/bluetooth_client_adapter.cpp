#include "soul/network/bluetooth/bluetooth_client_adapter.h"
#include "soul/core/result.h"
#include "soul/network/network_error.h"

#ifdef SOUL_HAS_PROTOCOL_BLUETOOTH
#include <QObject>
#include <QStringList>
#include <memory>
#include "soul/bluetooth/ble_connection.h"
#include "soul/bluetooth/ble_frame_codec.h"
#include "soul/bluetooth/ble_gatt_profile.h"
#include "soul/bluetooth/ble_service.h"
#include "soul/bluetooth/ble_stream_session.h"
#include "soul/bluetooth/ble_types.h"
#endif

namespace sc {
namespace network {

#ifdef SOUL_HAS_PROTOCOL_BLUETOOTH

using namespace sc::bluetooth;

namespace {

struct BleEndpoint {
    QString address;
    BleUuid service;
    BleUuid writeChar;
    BleUuid notifyChar;
};

/// @brief 将 AA-BB-CC-DD-EE-FF 形式还原为 AA:BB:CC:DD:EE:FF
QString normalizeMacIfHyphenated(const QString& value) {
    if (value.size() != 17) {
        return value;
    }
    for (int i = 0; i < value.size(); ++i) {
        const QChar ch = value.at(i);
        if (i % 3 == 2) {
            if (ch != QLatin1Char('-')) {
                return value;
            }
        } else if (!ch.isDigit()) {
            const ushort lower = ch.toLower().unicode();
            if (lower < 'a' || lower > 'f') {
                return value;
            }
        }
    }
    QString normalized = value.toUpper();
    normalized.replace(QLatin1Char('-'), QLatin1Char(':'));
    return normalized;
}

/// @brief 解析 BLE URL
/// 支持形式:
///   ble:///AA:BB:CC:DD:EE:FF/<service>/<writeChar>[/<notifyChar>]
///   ble://AA-BB-CC-DD-EE-FF/<service>/<writeChar>[/<notifyChar>]
/// （QUrl 不接受未加方括号的冒号 host，故 MAC 地址推荐放在 path 中或使用连字符 host）
bool parseEndpoint(const QUrl& url, BleEndpoint* out, QString* error) {
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("ble") && scheme != QStringLiteral("bluetooth")) {
        *error = QStringLiteral("Unsupported Bluetooth URL scheme: %1").arg(url.scheme());
        return false;
    }
    if (!url.isValid()) {
        *error = QStringLiteral("Invalid Bluetooth URL");
        return false;
    }

    QStringList parts;
    const QString host = normalizeMacIfHyphenated(url.host());
    if (!host.isEmpty()) {
        parts.append(host);
    }
    const QStringList pathParts = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    parts.append(pathParts);
    if (parts.isEmpty() || parts.at(0).trimmed().isEmpty()) {
        *error = QStringLiteral("Bluetooth URL missing device address");
        return false;
    }

    const BleUuid nusService(QString::fromLatin1(profile::kNusServiceUuid));
    const BleUuid nusRx(QString::fromLatin1(profile::kNusRxCharacteristicUuid));
    const BleUuid nusTx(QString::fromLatin1(profile::kNusTxCharacteristicUuid));

    out->address = parts.at(0);
    const QString serviceText = parts.size() >= 2 ? parts.at(1) : nusService.toString();
    const QString writeText = parts.size() >= 3 ? parts.at(2) : nusRx.toString();
    out->service = BleUuid(serviceText);
    out->writeChar = BleUuid(writeText);

    if (parts.size() >= 4) {
        out->notifyChar = BleUuid(parts.at(3));
    } else if (out->service == nusService && out->writeChar == nusRx) {
        out->notifyChar = nusTx;
    } else {
        out->notifyChar = out->writeChar;
    }

    if (!out->service.isValid() || !out->writeChar.isValid() || !out->notifyChar.isValid()) {
        *error = QStringLiteral("Bluetooth URL contains invalid UUID");
        return false;
    }
    return true;
}

NetworkErrorCode mapBleError(BleError code) {
    switch (code) {
    case BleError::DeviceNotFound:
        return NetworkErrorCode::HostNotFound;
    case BleError::Timeout:
        return NetworkErrorCode::Timeout;
    case BleError::Cancelled:
        return NetworkErrorCode::RequestCancelled;
    case BleError::ProtocolError:
    case BleError::InvalidArgument:
    case BleError::ServiceNotFound:
    case BleError::CharacteristicNotFound:
        return NetworkErrorCode::InvalidResponse;
    case BleError::ConnectionFailed:
    case BleError::NotConnected:
    case BleError::BluetoothUnavailable:
    case BleError::PermissionDenied:
        return NetworkErrorCode::ConnectionRefused;
    case BleError::None:
    case BleError::DiscoveryFailed:
    case BleError::AlreadyInProgress:
    case BleError::Unknown:
        return NetworkErrorCode::Unknown;
    }
    return NetworkErrorCode::Unknown;
}

/// @brief 将 BleStreamSession 的帧传输桥接到 GATT 特征写/通知
class BleServiceTransport final : public IBleStreamTransport {
public:
    BleServiceTransport(BleService* service, const BleUuid& writeChar)
        : m_service(service)
        , m_writeChar(writeChar) {
    }

    void writeFrame(const BleFrame& frame) override {
        if (!m_service) {
            return;
        }
        const QByteArray raw = m_encoder.encode(frame.type, frame.seq, frame.payload);
        if (!raw.isEmpty()) {
            m_service->write(m_writeChar, raw, BleService::WriteMode::WithoutResponse);
        }
    }

    void setReceiveHandler(std::function<void(const BleFrame&)> handler) override {
        m_handler = std::move(handler);
    }

    void feedNotification(const QByteArray& raw) {
        m_decoder.feed(raw);
        const std::vector<BleFrame> frames = m_decoder.takeFrames();
        for (const BleFrame& frame : frames) {
            if (m_handler) {
                m_handler(frame);
            }
        }
    }

private:
    BleService* m_service = nullptr;
    BleUuid m_writeChar;
    BleFrameEncoder m_encoder;
    BleFrameDecoder m_decoder;
    std::function<void(const BleFrame&)> m_handler;
};

} // namespace

class BluetoothClientAdapter::Impl {
public:
    explicit Impl(BluetoothClientAdapter* owner)
        : q(owner) {
    }

    ~Impl() {
        teardown();
    }

    void connectTo(const QUrl& url) {
        teardown();

        BleEndpoint endpoint;
        QString parseError;
        if (!parseEndpoint(url, &endpoint, &parseError)) {
            q->updateState(NetworkState::Disconnected);
            emit q->error(NetworkError(NetworkErrorCode::InvalidResponse, parseError));
            return;
        }

        m_endpoint = endpoint;
        BleDeviceInfo info;
        info.address = endpoint.address;
        info.connectable = true;

        m_connection = std::make_unique<BleConnection>(info);
        QObject::connect(m_connection.get(), &BleConnection::ready, q, [this]() {
            onConnectionReady();
        });
        QObject::connect(m_connection.get(), &BleConnection::errorOccurred, q,
                         [this](BleError code, const QString& text) {
                             onConnectionError(code, text);
                         });
        QObject::connect(m_connection.get(), &BleConnection::stateChanged, q,
                         [this](BleConnection::State state) {
                             onConnectionState(state);
                         });
        m_connection->connectToDevice();
    }

    Result<NetworkMessage> send(const NetworkMessage& message) {
        if (!m_connected || !m_session) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::ConnectionRefused,
                             QStringLiteral("Bluetooth not connected")));
        }
        if (m_session->state() == BleStreamSession::State::Sending) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::InvalidResponse,
                             QStringLiteral("Bluetooth transfer already in progress")));
        }

        m_session->sendText(message.payload);
        q->updateState(NetworkState::Working);

        NetworkMessage response;
        response.metadata[QStringLiteral("protocol")] = QStringLiteral("bluetooth");
        response.metadata[QStringLiteral("sequence")] = ++m_sequence;
        response.metadata[QStringLiteral("queued")] = true;
        return Result<NetworkMessage>(response);
    }

    void disconnect() {
        teardown();
    }

    bool isConnected() const {
        return m_connected;
    }

private:
    void onConnectionReady() {
        if (!m_connection) {
            return;
        }
        m_service = m_connection->service(m_endpoint.service);
        if (!m_service) {
            onConnectionError(BleError::ServiceNotFound,
                              QStringLiteral("BLE service not found: %1")
                                  .arg(m_endpoint.service.toString()));
            return;
        }
        QObject::connect(m_service, &BleService::subscribeFinished, q,
                         [this](const BleUuid& uuid, bool ok) {
                             onSubscribeFinished(uuid, ok);
                         });
        QObject::connect(m_service, &BleService::notification, q,
                         [this](const BleUuid& uuid, const QByteArray& value) {
                             onNotification(uuid, value);
                         });
        m_service->subscribe(m_endpoint.notifyChar, false);
    }

    void onSubscribeFinished(const BleUuid& uuid, bool ok) {
        Q_UNUSED(uuid);
        if (!ok) {
            onConnectionError(BleError::ProtocolError,
                              QStringLiteral("failed to enable BLE notifications"));
            return;
        }
        if (m_session || !m_service) {
            return;
        }

        m_transport = std::make_shared<BleServiceTransport>(m_service, m_endpoint.writeChar);
        m_session = std::make_unique<BleStreamSession>(m_transport);
        QObject::connect(m_session.get(), &BleStreamSession::dataReceived, q,
                         [this](const QByteArray& data, bool checksumOk) {
                             NetworkMessage msg;
                             msg.payload = data;
                             msg.metadata[QStringLiteral("protocol")] = QStringLiteral("bluetooth");
                             msg.metadata[QStringLiteral("checksumOk")] = checksumOk;
                             emit q->received(msg);
                         });
        QObject::connect(m_session.get(), &BleStreamSession::completed, q,
                         [this](bool streamOk, const QString& errorText) {
                             if (!streamOk) {
                                 emit q->error(NetworkError(
                                     NetworkErrorCode::InvalidResponse,
                                     QStringLiteral("Bluetooth stream: %1").arg(errorText)));
                             } else if (q->state() == NetworkState::Working) {
                                 q->updateState(NetworkState::Connected);
                             }
                         });

        m_connected = true;
        q->updateState(NetworkState::Connected);
        emit q->connected();
    }

    void onNotification(const BleUuid& uuid, const QByteArray& value) {
        if (!m_transport || uuid != m_endpoint.notifyChar) {
            return;
        }
        m_transport->feedNotification(value);
    }

    void onConnectionError(BleError code, const QString& text) {
        if (!m_connected && q->state() == NetworkState::Connecting) {
            q->updateState(NetworkState::Disconnected);
        }
        emit q->error(NetworkError(mapBleError(code), text));
    }

    void onConnectionState(BleConnection::State state) {
        if (state != BleConnection::State::Disconnected &&
            state != BleConnection::State::Error) {
            return;
        }
        const bool wasConnected = m_connected;
        m_connected = false;
        m_session.reset();
        m_transport.reset();
        m_service = nullptr;
        if (q->state() != NetworkState::Disconnected) {
            q->updateState(NetworkState::Disconnected);
        }
        if (wasConnected) {
            emit q->disconnected();
        }
    }

    void teardown() {
        m_session.reset();
        m_transport.reset();
        m_service = nullptr;
        m_connected = false;
        m_connection.reset();
    }

    BluetoothClientAdapter* q;
    BleEndpoint m_endpoint;
    std::unique_ptr<BleConnection> m_connection;
    BleService* m_service = nullptr;
    std::shared_ptr<BleServiceTransport> m_transport;
    std::unique_ptr<BleStreamSession> m_session;
    bool m_connected = false;
    int m_sequence = 0;
};

#else

class BluetoothClientAdapter::Impl {
public:
    explicit Impl(BluetoothClientAdapter* owner)
        : q(owner) {
    }

    void connectTo(const QUrl& url) {
        Q_UNUSED(url);
        q->updateState(NetworkState::Disconnected);
        emit q->error(NetworkError(NetworkErrorCode::NotImplemented,
                                   QStringLiteral("Bluetooth backend not enabled")));
    }

    Result<NetworkMessage> send(const NetworkMessage& message) {
        Q_UNUSED(message);
        return Result<NetworkMessage>(
            NetworkError(NetworkErrorCode::NotImplemented,
                         QStringLiteral("Bluetooth not implemented")));
    }

    void disconnect() {
    }

    bool isConnected() const {
        return false;
    }

private:
    BluetoothClientAdapter* q;
};

#endif

BluetoothClientAdapter::BluetoothClientAdapter(QObject* parent)
    : NetworkAdapterBase(parent)
    , d(new Impl(this)) {
}

BluetoothClientAdapter::~BluetoothClientAdapter() = default;

Result<NetworkMessage> BluetoothClientAdapter::doSend(const NetworkMessage& message) {
    return d->send(message);
}

void BluetoothClientAdapter::doSendAsync(const NetworkMessage& message, ResponseCallback callback) {
    callback(d->send(message));
}

void BluetoothClientAdapter::doConnect(const QUrl& url) {
    d->connectTo(url);
}

void BluetoothClientAdapter::doDisconnect() {
    d->disconnect();
}

bool BluetoothClientAdapter::doIsConnected() const {
    return d->isConnected();
}

} // namespace network
} // namespace sc
