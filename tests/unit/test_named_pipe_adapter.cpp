#include <QCoreApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTest>
#include "soul/network/factory/network_factory.h"
#include "soul/network/namedpipe/named_pipe_adapter.h"
#include "soul/network/network_error.h"

using namespace sc;
using namespace sc::network;

namespace {

QString uniquePipeName(const char* tag) {
    static int counter = 0;
    return QStringLiteral("soul_test_%1_%2_%3")
        .arg(QLatin1String(tag))
        .arg(QCoreApplication::applicationPid())
        .arg(++counter);
}

} // namespace

class TestNamedPipeAdapter : public QObject {
    Q_OBJECT

private slots:
    void testFactorySchemeAndCreation();
    void testSendBeforeConnectFails();
    void testInvalidUrlReportsError();
    void testConnectSendReceiveLoopback();
    void testDisconnectAndReconnect();
    void testNonexistentPipeReportsError();
};

void TestNamedPipeAdapter::testFactorySchemeAndCreation() {
    NetworkFactory& factory = NetworkFactory::instance();
    QVERIFY(factory.detectProtocol(QUrl(QStringLiteral("pipe://my_pipe"))) ==
            NetworkFactory::Protocol::NamedPipe);
    QCOMPARE(QString::fromStdString(factory.protocolToString(NetworkFactory::Protocol::NamedPipe)),
             QStringLiteral("pipe"));

    std::shared_ptr<INetwork> client =
        factory.create(QUrl(QStringLiteral("pipe://my_pipe")));
#ifdef SOUL_HAS_PROTOCOL_NAMEDPIPE
    QVERIFY(client != nullptr);
    QVERIFY(dynamic_cast<NamedPipeAdapter*>(client.get()) != nullptr);
#else
    Q_UNUSED(client);
#endif
}

void TestNamedPipeAdapter::testSendBeforeConnectFails() {
    NamedPipeAdapter adapter;
    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping");
    const Result<NetworkMessage> result = adapter.send(message);
    QVERIFY(result.isErr());
    QVERIFY(result.unwrapErr().message().contains(QStringLiteral("not connected")));
}

void TestNamedPipeAdapter::testInvalidUrlReportsError() {
    NamedPipeAdapter adapter;
    bool errorReceived = false;
    QObject::connect(&adapter, &NetworkBase::error, &adapter,
                     [&errorReceived](const NetworkError&) {
                         errorReceived = true;
                     });
    adapter.connectTo(QUrl(QStringLiteral("pipe://")));
    QVERIFY(errorReceived);
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() != NetworkState::Connecting);
}

void TestNamedPipeAdapter::testConnectSendReceiveLoopback() {
    const QString name = uniquePipeName("echo");
    QLocalServer::removeServer(name);
    QLocalServer server;
    QVERIFY(server.listen(name));

    QLocalSocket* serverSide = nullptr;
    QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &serverSide]() {
        serverSide = server.nextPendingConnection();
    });

    NamedPipeAdapter adapter;
    bool connected = false;
    QList<QByteArray> received;
    QObject::connect(&adapter, &NetworkBase::connected, &adapter, [&connected]() {
        connected = true;
    });
    QObject::connect(&adapter, &NetworkBase::received, &adapter,
                     [&received](const NetworkMessage& message) {
                         received.append(message.payload);
                     });

    adapter.connectTo(QUrl(QStringLiteral("pipe://") + name));
    QTRY_VERIFY_WITH_TIMEOUT(connected, 3000);
    QVERIFY(adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Connected);
    QTRY_VERIFY_WITH_TIMEOUT(serverSide != nullptr, 3000);

    QByteArray serverGot;
    QObject::connect(serverSide, &QLocalSocket::readyRead, &server,
                     [&serverGot, &serverSide]() {
                         serverGot.append(serverSide->readAll());
                     });

    NetworkMessage message;
    message.payload = QByteArrayLiteral("ping-pipe");
    const Result<NetworkMessage> result = adapter.send(message);
    QVERIFY(result.isOk());
    QCOMPARE(result.unwrap().metadata.value(QStringLiteral("bytesWritten")).toLongLong(), 9);
    QTRY_COMPARE_WITH_TIMEOUT(serverGot, QByteArrayLiteral("ping-pipe"), 3000);

    serverSide->write(QByteArrayLiteral("pong-pipe"));
    serverSide->flush();
    QTRY_VERIFY_WITH_TIMEOUT(!received.isEmpty(), 3000);
    QByteArray allReceived;
    for (const QByteArray& part : received) {
        allReceived.append(part);
    }
    QCOMPARE(allReceived, QByteArrayLiteral("pong-pipe"));

    adapter.disconnect();
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Disconnected);
    server.close();
}

void TestNamedPipeAdapter::testDisconnectAndReconnect() {
    const QString name = uniquePipeName("reconnect");
    QLocalServer::removeServer(name);
    QLocalServer server;
    QVERIFY(server.listen(name));

    int accepted = 0;
    QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &accepted]() {
        ++accepted;
        server.nextPendingConnection();
    });

    NamedPipeAdapter adapter;
    adapter.connectTo(QUrl(QStringLiteral("pipe://") + name));
    QTRY_VERIFY_WITH_TIMEOUT(adapter.isConnected(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(accepted == 1, 3000);

    adapter.disconnect();
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() == NetworkState::Disconnected);

    adapter.connectTo(QUrl(QStringLiteral("pipe://") + name));
    QTRY_VERIFY_WITH_TIMEOUT(accepted == 2, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(adapter.isConnected(), 3000);

    adapter.disconnect();
    server.close();
}

void TestNamedPipeAdapter::testNonexistentPipeReportsError() {
    const QString name = uniquePipeName("missing");
    QLocalServer::removeServer(name);

    NamedPipeAdapter adapter;
    bool errorReceived = false;
    QObject::connect(&adapter, &NetworkBase::error, &adapter,
                     [&errorReceived](const NetworkError&) {
                         errorReceived = true;
                     });
    adapter.connectTo(QUrl(QStringLiteral("pipe://") + name));
    QTRY_VERIFY_WITH_TIMEOUT(errorReceived, 5000);
    QVERIFY(!adapter.isConnected());
    QVERIFY(adapter.state() != NetworkState::Connecting);
}

QTEST_MAIN(TestNamedPipeAdapter)
#include "test_named_pipe_adapter.moc"
