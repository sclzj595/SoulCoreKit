#include <QTest>
#include <QIODevice>
#include <cstring>
#include "soul/network/factory/network_factory.h"
#include "soul/network/network_error.h"
#include "soul/network/serial/serial_port_adapter.h"

using namespace sc;
using namespace sc::network;

namespace {

class FakeSerialDevice : public QIODevice {
public:
    explicit FakeSerialDevice(QObject* parent = nullptr)
        : QIODevice(parent) {
        open(QIODevice::ReadWrite);
    }

    bool isSequential() const override {
        return true;
    }

    qint64 readData(char* data, qint64 maxSize) override {
        const qint64 count = qMin<qint64>(maxSize, m_readBuffer.size());
        if (count > 0) {
            memcpy(data, m_readBuffer.constData(), static_cast<size_t>(count));
            m_readBuffer.remove(0, static_cast<int>(count));
        }
        return count;
    }

    qint64 writeData(const char* data, qint64 maxSize) override {
        m_written.append(data, static_cast<int>(maxSize));
        return maxSize;
    }

    void inject(const QByteArray& data) {
        m_readBuffer.append(data);
        emit readyRead();
    }

    QByteArray written() const {
        return m_written;
    }

private:
    QByteArray m_readBuffer;
    QByteArray m_written;
};

} // namespace

class TestSerialPortAdapter : public QObject {
    Q_OBJECT

private slots:
    void testFactorySchemeAndCreation();
    void testInjectedConnectAndSend();
    void testInjectedSendAsync();
    void testSendBeforeConnectFails();
    void testRawChunkReceive();
    void testDelimiterBuffersPartialFrame();
    void testInvalidOptionsReportError();
    void testReconnectAndDisconnect();
    void testNonexistentRealPortFails();
};

void TestSerialPortAdapter::testFactorySchemeAndCreation() {
    NetworkFactory& factory = NetworkFactory::instance();
    QVERIFY(factory.detectProtocol(QUrl(QStringLiteral("serial://COM3?baud=115200"))) ==
            NetworkFactory::Protocol::SerialPort);
    QCOMPARE(QString::fromStdString(factory.protocolToString(NetworkFactory::Protocol::SerialPort)),
             QStringLiteral("serial"));

    std::shared_ptr<INetwork> client =
        factory.create(QUrl(QStringLiteral("serial://COM3?baud=115200")));
#ifdef SOUL_HAS_PROTOCOL_SERIAL
    QVERIFY(client != nullptr);
    QVERIFY(dynamic_cast<SerialPortAdapter*>(client.get()) != nullptr);
#else
    Q_UNUSED(client);
#endif
}

void TestSerialPortAdapter::testInjectedConnectAndSend() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));

    bool connected = false;
    QObject::connect(&adapter, &NetworkBase::connected, &adapter, [&connected]() {
        connected = true;
    });

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected")));
    QVERIFY(connected);
    QVERIFY(adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Connected);

    NetworkMessage message;
    message.payload = QByteArrayLiteral("AT\r\n");
    const Result<NetworkMessage> result = adapter.send(message);
    QVERIFY(result.isOk());
    QCOMPARE(device.written(), QByteArrayLiteral("AT\r\n"));
    QVERIFY(adapter.state() == NetworkState::Working);
    QCOMPARE(result.unwrap().metadata.value(QStringLiteral("bytesWritten")).toLongLong(), 4);
}

void TestSerialPortAdapter::testInjectedSendAsync() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));
    adapter.connectTo(QUrl(QStringLiteral("serial:///injected")));

    bool callbackCalled = false;
    bool callbackOk = false;
    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping");
    adapter.sendAsync(message, [&callbackCalled, &callbackOk](const Result<NetworkMessage>& result) {
        callbackCalled = true;
        callbackOk = result.isOk();
    });
    QVERIFY(callbackCalled);
    QVERIFY(callbackOk);
    QCOMPARE(device.written(), QByteArrayLiteral("ping"));
}

void TestSerialPortAdapter::testSendBeforeConnectFails() {
    SerialPortAdapter adapter;
    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping");
    const Result<NetworkMessage> result = adapter.send(message);
    QVERIFY(result.isErr());
    QVERIFY(result.unwrapErr().message().contains(QStringLiteral("not connected")));
}

void TestSerialPortAdapter::testRawChunkReceive() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));
    QList<QByteArray> received;
    QObject::connect(&adapter, &NetworkBase::received, &adapter,
                     [&received](const NetworkMessage& message) {
                         received.append(message.payload);
                     });

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected")));
    device.inject(QByteArrayLiteral("abc"));
    device.inject(QByteArrayLiteral("def"));

    QCOMPARE(received.size(), 2);
    QCOMPARE(received.at(0), QByteArrayLiteral("abc"));
    QCOMPARE(received.at(1), QByteArrayLiteral("def"));
}

void TestSerialPortAdapter::testDelimiterBuffersPartialFrame() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));
    QList<QByteArray> received;
    QObject::connect(&adapter, &NetworkBase::received, &adapter,
                     [&received](const NetworkMessage& message) {
                         received.append(message.payload);
                     });

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected?delimiter=%0A")));
    device.inject(QByteArrayLiteral("line1\npar"));
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.at(0), QByteArrayLiteral("line1"));

    device.inject(QByteArrayLiteral("t2\nline3\n"));
    QCOMPARE(received.size(), 3);
    QCOMPARE(received.at(1), QByteArrayLiteral("part2"));
    QCOMPARE(received.at(2), QByteArrayLiteral("line3"));

    // 半包仍留在缓存中，未错误产出
    device.inject(QByteArrayLiteral("tail"));
    QCOMPARE(received.size(), 3);
    device.inject(QByteArrayLiteral("\n"));
    QCOMPARE(received.size(), 4);
    QCOMPARE(received.at(3), QByteArrayLiteral("tail"));
}

void TestSerialPortAdapter::testInvalidOptionsReportError() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));
    bool errorReceived = false;
    QString errorText;
    QObject::connect(&adapter, &NetworkBase::error, &adapter,
                     [&errorReceived, &errorText](const NetworkError& error) {
                         errorReceived = true;
                         errorText = error.message();
                     });

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected?baud=not-a-number")));
    QVERIFY(errorReceived);
    QVERIFY(errorText.contains(QStringLiteral("baud")));
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() != NetworkState::Connecting);
}

void TestSerialPortAdapter::testReconnectAndDisconnect() {
    FakeSerialDevice device;
    SerialPortAdapter adapter(static_cast<QIODevice*>(&device));
    int receivedCount = 0;
    QObject::connect(&adapter, &NetworkBase::received, &adapter,
                     [&receivedCount](const NetworkMessage&) {
                         ++receivedCount;
                     });

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected")));
    QVERIFY(adapter.isConnected());
    device.inject(QByteArrayLiteral("a"));
    QCOMPARE(receivedCount, 1);

    adapter.disconnect();
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Disconnected);
    device.inject(QByteArrayLiteral("b"));
    QCOMPARE(receivedCount, 1);

    adapter.connectTo(QUrl(QStringLiteral("serial:///injected")));
    QVERIFY(adapter.isConnected());
    device.inject(QByteArrayLiteral("c"));
    QCOMPARE(receivedCount, 2);
}

void TestSerialPortAdapter::testNonexistentRealPortFails() {
    SerialPortAdapter adapter;
    bool errorReceived = false;
    QString errorText;
    QObject::connect(&adapter, &NetworkBase::error, &adapter,
                     [&errorReceived, &errorText](const NetworkError& error) {
                         errorReceived = true;
                         errorText = error.message();
                     });

#ifdef Q_OS_WIN
    adapter.connectTo(QUrl(QStringLiteral("serial:///COM250")));
#else
    adapter.connectTo(QUrl(QStringLiteral("serial:///dev/soul_no_such_serial_port")));
#endif
    QVERIFY(errorReceived);
    QVERIFY(!adapter.isConnected());
#ifdef Q_OS_WIN
    QVERIFY(errorText.contains(QStringLiteral("COM250")));
#endif
}

QTEST_MAIN(TestSerialPortAdapter)
#include "test_serial_port_adapter.moc"
