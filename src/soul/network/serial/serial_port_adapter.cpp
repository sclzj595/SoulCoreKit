#include "soul/network/serial/serial_port_adapter.h"
#include <QIODevice>
#include <QTimer>
#include <QUrlQuery>
#include "soul/core/result.h"
#include "soul/network/network_error.h"

#ifdef SOUL_HAS_PROTOCOL_SERIAL
#include <QSerialPort>
#endif

namespace sc {
namespace network {

namespace {

constexpr int kMaxDelimiterBufferBytes = 4 * 1024 * 1024;

struct SerialOptions {
    QString portName;
    qint32 baudRate = 115200;
    int dataBits = 8;
    QString parity = QStringLiteral("none");
    QString stopBits = QStringLiteral("1");
    QString flowControl = QStringLiteral("none");
    QByteArray delimiter;
};

QString normalizePortName(const QUrl& url) {
    QString device = url.host();
    if (device.isEmpty()) {
        device = url.path();
    }
    if (device.startsWith(QLatin1Char('/'))) {
        const QString candidate = device.mid(1);
        if (candidate.size() > 3 &&
            candidate.left(3).compare(QStringLiteral("COM"), Qt::CaseInsensitive) == 0) {
            device = candidate;
        }
    }
    if (device.size() > 3 &&
        device.left(3).compare(QStringLiteral("COM"), Qt::CaseInsensitive) == 0) {
        device = device.toUpper();
    }
    return device;
}

bool parseOptions(const QUrl& url, bool injected, SerialOptions* out, QString* error) {
    out->portName = normalizePortName(url);
    if (!injected && out->portName.isEmpty()) {
        *error = QStringLiteral("Serial URL missing port name");
        return false;
    }

    const QUrlQuery query(url);
    if (query.hasQueryItem(QStringLiteral("baud")) || query.hasQueryItem(QStringLiteral("baudRate"))) {
        const QString text = query.hasQueryItem(QStringLiteral("baud"))
            ? query.queryItemValue(QStringLiteral("baud"))
            : query.queryItemValue(QStringLiteral("baudRate"));
        bool ok = false;
        const qint32 value = text.toInt(&ok);
        if (!ok || value <= 0) {
            *error = QStringLiteral("Invalid serial baud rate: %1").arg(text);
            return false;
        }
        out->baudRate = value;
    }

    if (query.hasQueryItem(QStringLiteral("dataBits"))) {
        bool ok = false;
        const int value = query.queryItemValue(QStringLiteral("dataBits")).toInt(&ok);
        if (!ok || value < 5 || value > 8) {
            *error = QStringLiteral("Invalid serial dataBits (expected 5..8)");
            return false;
        }
        out->dataBits = value;
    }

    if (query.hasQueryItem(QStringLiteral("parity"))) {
        const QString value = query.queryItemValue(QStringLiteral("parity")).toLower();
        if (value != QStringLiteral("none") && value != QStringLiteral("even") &&
            value != QStringLiteral("odd") && value != QStringLiteral("mark") &&
            value != QStringLiteral("space")) {
            *error = QStringLiteral("Invalid serial parity: %1").arg(value);
            return false;
        }
        out->parity = value;
    }

    if (query.hasQueryItem(QStringLiteral("stopBits"))) {
        const QString value = query.queryItemValue(QStringLiteral("stopBits")).toLower();
        if (value != QStringLiteral("1") && value != QStringLiteral("1.5") &&
            value != QStringLiteral("2")) {
            *error = QStringLiteral("Invalid serial stopBits: %1").arg(value);
            return false;
        }
        out->stopBits = value;
    }

    if (query.hasQueryItem(QStringLiteral("flow")) || query.hasQueryItem(QStringLiteral("flowControl"))) {
        const QString value = (query.hasQueryItem(QStringLiteral("flow"))
                                   ? query.queryItemValue(QStringLiteral("flow"))
                                   : query.queryItemValue(QStringLiteral("flowControl")))
                                  .toLower();
        if (value != QStringLiteral("none") && value != QStringLiteral("hardware") &&
            value != QStringLiteral("software")) {
            *error = QStringLiteral("Invalid serial flow control: %1").arg(value);
            return false;
        }
        out->flowControl = value;
    }

    if (query.hasQueryItem(QStringLiteral("delimiter"))) {
        out->delimiter = query.queryItemValue(QStringLiteral("delimiter"), QUrl::FullyDecoded).toUtf8();
        if (out->delimiter.isEmpty()) {
            *error = QStringLiteral("Serial delimiter must not be empty");
            return false;
        }
    }
    return true;
}

#ifdef SOUL_HAS_PROTOCOL_SERIAL
QSerialPort::DataBits toDataBits(int value) {
    switch (value) {
    case 5: return QSerialPort::Data5;
    case 6: return QSerialPort::Data6;
    case 7: return QSerialPort::Data7;
    default: return QSerialPort::Data8;
    }
}

QSerialPort::Parity toParity(const QString& value) {
    if (value == QStringLiteral("even")) return QSerialPort::EvenParity;
    if (value == QStringLiteral("odd")) return QSerialPort::OddParity;
    if (value == QStringLiteral("mark")) return QSerialPort::MarkParity;
    if (value == QStringLiteral("space")) return QSerialPort::SpaceParity;
    return QSerialPort::NoParity;
}

QSerialPort::StopBits toStopBits(const QString& value) {
    if (value == QStringLiteral("1.5")) return QSerialPort::OneAndHalfStop;
    if (value == QStringLiteral("2")) return QSerialPort::TwoStop;
    return QSerialPort::OneStop;
}

QSerialPort::FlowControl toFlowControl(const QString& value) {
    if (value == QStringLiteral("hardware")) return QSerialPort::HardwareControl;
    if (value == QStringLiteral("software")) return QSerialPort::SoftwareControl;
    return QSerialPort::NoFlowControl;
}
#endif

} // namespace

class SerialPortAdapter::Impl {
public:
    explicit Impl(SerialPortAdapter* owner)
        : q(owner) {
    }

    ~Impl() {
        teardown();
    }

    void connectTo(const QUrl& url) {
        teardown();

        const bool injected = (m_injectedDevice != nullptr);
        SerialOptions options;
        QString parseError;
        if (url.scheme().compare(QStringLiteral("serial"), Qt::CaseInsensitive) != 0 &&
            url.scheme().compare(QStringLiteral("serialport"), Qt::CaseInsensitive) != 0) {
            emitError(NetworkErrorCode::InvalidResponse,
                      QStringLiteral("Unsupported serial URL scheme: %1").arg(url.scheme()));
            return;
        }
        if (!parseOptions(url, injected, &options, &parseError)) {
            emitError(NetworkErrorCode::InvalidResponse, parseError);
            return;
        }
        m_delimiter = options.delimiter;

        if (injected) {
            m_device = m_injectedDevice;
            m_ownsDeviceClose = false;
            if (!m_device->isOpen()) {
                if (!m_device->open(QIODevice::ReadWrite)) {
                    emitError(NetworkErrorCode::ConnectionRefused,
                              QStringLiteral("Failed to open injected serial device: %1")
                                  .arg(m_device->errorString()));
                    m_device = nullptr;
                    return;
                }
                m_ownsDeviceClose = true;
            }
            QObject::connect(m_device, &QIODevice::readyRead, q, [this]() { onReadyRead(); });
            m_connected = true;
            q->updateState(NetworkState::Connected);
            emit q->connected();
            if (m_device->bytesAvailable() > 0) {
                onReadyRead();
            }
            return;
        }

#ifdef SOUL_HAS_PROTOCOL_SERIAL
        m_port = std::make_unique<QSerialPort>();
        m_port->setPortName(options.portName);
        m_port->setBaudRate(options.baudRate);
        m_port->setDataBits(toDataBits(options.dataBits));
        m_port->setParity(toParity(options.parity));
        m_port->setStopBits(toStopBits(options.stopBits));
        m_port->setFlowControl(toFlowControl(options.flowControl));

        QObject::connect(m_port.get(), &QSerialPort::readyRead, q, [this]() { onReadyRead(); });
        QObject::connect(m_port.get(), &QSerialPort::errorOccurred, q,
                         [this](QSerialPort::SerialPortError error) { onPortError(error); });

        if (!m_port->open(QIODevice::ReadWrite)) {
            const QString text = QStringLiteral("Failed to open serial port %1: %2")
                                     .arg(options.portName, m_port->errorString());
            emitError(NetworkErrorCode::ConnectionRefused, text);
            return;
        }
        m_device = m_port.get();
        m_connected = true;
        q->updateState(NetworkState::Connected);
        emit q->connected();
#else
        Q_UNUSED(options);
        emitError(NetworkErrorCode::NotImplemented,
                  QStringLiteral("Qt6SerialPort not available; cannot open real serial port"));
#endif
    }

    Result<NetworkMessage> send(const NetworkMessage& message) {
        if (!m_connected || !m_device) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::ConnectionRefused,
                             QStringLiteral("Serial port not connected")));
        }
        const QByteArray payload = message.payload;
        const qint64 written = m_device->write(payload);
        if (written < 0) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::Unknown,
                             QStringLiteral("Serial write failed: %1").arg(m_device->errorString())));
        }
        if (written != static_cast<qint64>(payload.size())) {
            return Result<NetworkMessage>(
                NetworkError(NetworkErrorCode::Unknown,
                             QStringLiteral("Serial partial write: %1/%2")
                                 .arg(written)
                                 .arg(payload.size())));
        }
        q->updateState(NetworkState::Working);

        NetworkMessage response;
        response.metadata[QStringLiteral("protocol")] = QStringLiteral("serial");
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
        if (!m_device) {
            return;
        }
        const QByteArray chunk = m_device->readAll();
        if (chunk.isEmpty()) {
            return;
        }
        if (m_delimiter.isEmpty()) {
            emitReceived(chunk);
            return;
        }

        m_rxBuffer.append(chunk);
        forever {
            const int index = m_rxBuffer.indexOf(m_delimiter);
            if (index < 0) {
                break;
            }
            const QByteArray frame = m_rxBuffer.left(index);
            m_rxBuffer.remove(0, index + m_delimiter.size());
            emitReceived(frame);
        }
        if (m_rxBuffer.size() > kMaxDelimiterBufferBytes) {
            m_rxBuffer.clear();
            emitError(NetworkErrorCode::InvalidResponse,
                      QStringLiteral("Serial frame exceeds buffer limit without delimiter"));
        }
    }

    void emitReceived(const QByteArray& payload) {
        NetworkMessage msg;
        msg.payload = payload;
        msg.metadata[QStringLiteral("protocol")] = QStringLiteral("serial");
        msg.metadata[QStringLiteral("sequence")] = ++m_sequence;
        msg.metadata[QStringLiteral("framed")] = !m_delimiter.isEmpty();
        emit q->received(msg);
    }

    void emitError(NetworkErrorCode code, const QString& text) {
        if (q->state() == NetworkState::Connecting && !m_connected) {
            q->updateState(NetworkState::Disconnected);
        }
        emit q->error(NetworkError(code, text));
    }

#ifdef SOUL_HAS_PROTOCOL_SERIAL
    void onPortError(QSerialPort::SerialPortError error) {
        if (error == QSerialPort::NoError) {
            return;
        }
        const QString text = m_port ? m_port->errorString()
                                    : QStringLiteral("Serial port error");
        emit q->error(NetworkError(NetworkErrorCode::Unknown, text));

        if (m_connected &&
            (error == QSerialPort::ResourceError || error == QSerialPort::DeviceNotFoundError ||
             error == QSerialPort::PermissionError)) {
            m_connected = false;
            if (m_device) {
                QObject::disconnect(m_device, nullptr, q, nullptr);
            }
            if (q->state() != NetworkState::Disconnected) {
                q->updateState(NetworkState::Disconnected);
            }
            emit q->disconnected();
            QTimer::singleShot(0, q, [this]() {
                if (!m_connected) {
                    teardownDeviceOnly();
                }
            });
        }
    }
#endif

    void teardown() {
        m_connected = false;
        m_rxBuffer.clear();
        teardownDeviceOnly();
    }

    void teardownDeviceOnly() {
        if (m_device) {
            QObject::disconnect(m_device, nullptr, q, nullptr);
        }
#ifdef SOUL_HAS_PROTOCOL_SERIAL
        if (m_port) {
            if (m_port->isOpen()) {
                m_port->close();
            }
            m_port.reset();
        } else
#endif
        if (m_injectedDevice && m_ownsDeviceClose && m_injectedDevice->isOpen()) {
            m_injectedDevice->close();
        }
        m_ownsDeviceClose = false;
        m_device = nullptr;
    }

    SerialPortAdapter* q;
    QIODevice* m_injectedDevice = nullptr;
    QIODevice* m_device = nullptr;
#ifdef SOUL_HAS_PROTOCOL_SERIAL
    std::unique_ptr<QSerialPort> m_port;
#endif
    bool m_ownsDeviceClose = false;
    bool m_connected = false;
    QByteArray m_delimiter;
    QByteArray m_rxBuffer;
    int m_sequence = 0;

public:
    void setInjectedDevice(QIODevice* device) {
        m_injectedDevice = device;
    }
};

SerialPortAdapter::SerialPortAdapter(QObject* parent)
    : NetworkAdapterBase(parent)
    , d(new Impl(this)) {
}

SerialPortAdapter::SerialPortAdapter(QIODevice* device, QObject* parent)
    : NetworkAdapterBase(parent)
    , d(new Impl(this)) {
    d->setInjectedDevice(device);
}

SerialPortAdapter::~SerialPortAdapter() = default;

Result<NetworkMessage> SerialPortAdapter::doSend(const NetworkMessage& message) {
    return d->send(message);
}

void SerialPortAdapter::doSendAsync(const NetworkMessage& message, ResponseCallback callback) {
    callback(d->send(message));
}

void SerialPortAdapter::doConnect(const QUrl& url) {
    d->connectTo(url);
}

void SerialPortAdapter::doDisconnect() {
    d->disconnect();
}

bool SerialPortAdapter::doIsConnected() const {
    return d->isConnected();
}

} // namespace network
} // namespace sc
