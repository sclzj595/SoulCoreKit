#include <QSignalSpy>
#include <QTest>
#include "soul/network/bluetooth/bluetooth_client_adapter.h"
#include "soul/network/factory/network_factory.h"
#include "soul/network/network_error.h"

using namespace sc;
using namespace sc::network;

class TestBluetoothClientAdapter : public QObject {
    Q_OBJECT

private slots:
    void testFactorySchemeDetection();
    void testFactoryCreatesBluetoothAdapter();
    void testSendBeforeConnectFails();
    void testSendAsyncBeforeConnectFails();
    void testInvalidUrlReportsError();
    void testDisconnectWhenNotConnectedIsSafe();
};

void TestBluetoothClientAdapter::testFactorySchemeDetection() {
    NetworkFactory& factory = NetworkFactory::instance();
    QVERIFY(factory.detectProtocol(QUrl(QStringLiteral(
        "bluetooth://AA-BB-CC-DD-EE-FF/6E400001-B5A3-F393-E0A9-E50E24DCCA9E/6E400002-B5A3-F393-E0A9-E50E24DCCA9E")))
        == NetworkFactory::Protocol::Bluetooth);
    QVERIFY(factory.detectProtocol(QUrl(QStringLiteral(
        "ble:///AA:BB:CC:DD:EE:FF/6E400001-B5A3-F393-E0A9-E50E24DCCA9E/6E400002-B5A3-F393-E0A9-E50E24DCCA9E")))
        == NetworkFactory::Protocol::Bluetooth);
    QCOMPARE(QString::fromStdString(factory.protocolToString(NetworkFactory::Protocol::Bluetooth)),
             QStringLiteral("bluetooth"));
}

void TestBluetoothClientAdapter::testFactoryCreatesBluetoothAdapter() {
    const QUrl url(QStringLiteral(
        "ble:///AA:BB:CC:DD:EE:FF/6E400001-B5A3-F393-E0A9-E50E24DCCA9E/6E400002-B5A3-F393-E0A9-E50E24DCCA9E"));
    std::shared_ptr<INetwork> client = NetworkFactory::instance().create(url);
    QVERIFY(client != nullptr);
#ifdef SOUL_HAS_PROTOCOL_BLUETOOTH
    QVERIFY(dynamic_cast<BluetoothClientAdapter*>(client.get()) != nullptr);
#endif
}

void TestBluetoothClientAdapter::testSendBeforeConnectFails() {
    BluetoothClientAdapter adapter;
    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping");

    const Result<NetworkMessage> result = adapter.send(message);
    QVERIFY(result.isErr());
    QVERIFY(!result.unwrapErr().message().isEmpty());
    QVERIFY(!adapter.isConnected());
}

void TestBluetoothClientAdapter::testSendAsyncBeforeConnectFails() {
    BluetoothClientAdapter adapter;
    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping");

    bool callbackCalled = false;
    bool callbackError = false;
    adapter.sendAsync(message, [&callbackCalled, &callbackError](const Result<NetworkMessage>& result) {
        callbackCalled = true;
        callbackError = result.isErr();
    });
    QVERIFY(callbackCalled);
    QVERIFY(callbackError);
}

void TestBluetoothClientAdapter::testInvalidUrlReportsError() {
    BluetoothClientAdapter adapter;
    bool errorReceived = false;
    QObject::connect(&adapter, &NetworkBase::error, &adapter,
                     [&errorReceived](const NetworkError&) {
                         errorReceived = true;
                     });

    // 非法 UUID → 解析期同步报错，不进入连接流程
    adapter.connectTo(QUrl(QStringLiteral(
        "ble:///AA:BB:CC:DD:EE:FF/not-a-uuid/also-not-a-uuid")));
    QVERIFY(errorReceived);
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() != NetworkState::Connecting);
}

void TestBluetoothClientAdapter::testDisconnectWhenNotConnectedIsSafe() {
    BluetoothClientAdapter adapter;
    adapter.disconnect();
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Disconnected);
}

QTEST_MAIN(TestBluetoothClientAdapter)
#include "test_bluetooth_client_adapter.moc"
