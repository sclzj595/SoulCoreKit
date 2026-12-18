#include <QSignalSpy>
#include <QTest>
#include "soul/bluetooth/ble_stream_session.h"

using namespace sc::bluetooth;

namespace {

/// @brief 测试用 fake transport：记录写出帧，手动/泵送交付，可注入丢包与篡改
class FakeTransport : public IBleStreamTransport {
public:
    void writeFrame(const BleFrame& frame) override {
        history.push_back(frame);
        outbox.push_back(frame);
    }

    void setReceiveHandler(std::function<void(const BleFrame&)> h) override {
        handler = std::move(h);
    }

    void deliver(const BleFrame& frame) {
        if (handler) {
            handler(frame);
        }
    }

    std::vector<BleFrame> takeOutbox() {
        std::vector<BleFrame> out;
        out.swap(outbox);
        return out;
    }

    int countHistory(FrameType type, int seq) const {
        int count = 0;
        for (const BleFrame& frame : history) {
            if (frame.type == type && static_cast<int>(frame.seq) == seq) {
                ++count;
            }
        }
        return count;
    }

    std::vector<BleFrame> outbox;
    std::vector<BleFrame> history;
    std::function<void(const BleFrame&)> handler;
};

/// @brief 双向泵送两端的 outbox；drop 返回 true 表示丢弃该帧
int pump(FakeTransport& a, FakeTransport& b,
         const std::function<bool(const BleFrame&)>& dropAtoB = nullptr,
         const std::function<bool(const BleFrame&)>& dropBtoA = nullptr,
         int maxRounds = 10000) {
    int delivered = 0;
    for (int round = 0; round < maxRounds; ++round) {
        bool moved = false;
        if (!a.outbox.empty()) {
            const std::vector<BleFrame> frames = a.takeOutbox();
            for (const BleFrame& frame : frames) {
                if (dropAtoB && dropAtoB(frame)) {
                    continue;
                }
                b.deliver(frame);
                ++delivered;
                moved = true;
            }
        }
        if (!b.outbox.empty()) {
            const std::vector<BleFrame> frames = b.takeOutbox();
            for (const BleFrame& frame : frames) {
                if (dropBtoA && dropBtoA(frame)) {
                    continue;
                }
                a.deliver(frame);
                ++delivered;
                moved = true;
            }
        }
        if (!moved && a.outbox.empty() && b.outbox.empty()) {
            break;
        }
    }
    return delivered;
}

} // namespace

class TestBleStreamSession : public QObject {
    Q_OBJECT

private slots:
    void testTextRoundTrip();
    void testChunkingAndWindowLimit();
    void testAckRetransmission();
    void testRetryLimitFails();
    void testCancel();
    void testFileChecksumOk();
    void testFileChecksumMismatch();
    void testSeqWraparound();
    void testProgressThrottle();
    void testEmptyTransfer();
};

void TestBleStreamSession::testTextRoundTrip() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(16);
    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    QSignalSpy receiverData(&receiver, &BleStreamSession::dataReceived);

    const QByteArray text = QByteArrayLiteral("hello ble stream");
    sender.sendText(text);
    pump(*ta, *tb);

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QVERIFY(sender.state() == BleStreamSession::State::Completed);
    QVERIFY(receiver.state() == BleStreamSession::State::Completed);
    QVERIFY(receiver.receivedKind() == BleStreamSession::Kind::Text);
    QCOMPARE(receiver.receivedData(), text);
    QVERIFY(receiver.checksumVerified());
    QCOMPARE(receiverData.count(), 1);
    QCOMPARE(receiverData.at(0).at(0).toByteArray(), text);
    QCOMPARE(receiverData.at(0).at(1).toBool(), true);
}

void TestBleStreamSession::testChunkingAndWindowLimit() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(10);
    sender.setWindowSize(4);
    const QByteArray payload(95, 'x');  // 10 块: 9x10 + 5
    sender.sendText(payload);

    // 未泵送前只应写出 FileMeta + 窗口内 4 个 Data
    QCOMPARE(static_cast<int>(ta->outbox.size()), 5);
    QVERIFY(ta->outbox[0].type == FrameType::FileMeta);
    for (int i = 0; i < 4; ++i) {
        QVERIFY(ta->outbox[static_cast<size_t>(i + 1)].type == FrameType::Data);
        QCOMPARE(static_cast<int>(ta->outbox[static_cast<size_t>(i + 1)].seq), i);
        QCOMPARE(static_cast<int>(ta->outbox[static_cast<size_t>(i + 1)].payload.size()), 10);
    }

    pump(*ta, *tb);
    QVERIFY(sender.state() == BleStreamSession::State::Completed);
    QCOMPARE(receiver.receivedData(), payload);

    // 总 Data 帧数应等于分片数 10
    int dataFrames = 0;
    for (const BleFrame& frame : ta->history) {
        if (frame.type == FrameType::Data) {
            ++dataFrames;
        }
    }
    QCOMPARE(dataFrames, 10);
}

void TestBleStreamSession::testAckRetransmission() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(10);
    sender.setWindowSize(4);
    sender.setAckTimeoutMs(20);
    sender.setMaxRetries(3);
    sender.setProgressIntervalMs(0);

    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    const QByteArray payload(80, 'r');  // 8 块
    sender.sendText(payload);

    // 首次交付时丢弃 seq=1 的 Data 帧
    bool dropped = false;
    auto dropOnce = [&dropped](const BleFrame& frame) {
        if (!dropped && frame.type == FrameType::Data && frame.seq == 1) {
            dropped = true;
            return true;
        }
        return false;
    };

    pump(*ta, *tb, dropOnce);
    QVERIFY(dropped);

    for (int i = 0; i < 20 && senderDone.count() == 0; ++i) {
        QTest::qWait(25);
        pump(*ta, *tb);
    }

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QCOMPARE(receiver.receivedData(), payload);
    // seq=1 应至少被重发一次（窗口 4，每次重发 1 帧）
    QVERIFY(ta->countHistory(FrameType::Data, 1) >= 2);
}

void TestBleStreamSession::testRetryLimitFails() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(10);
    sender.setWindowSize(4);
    sender.setAckTimeoutMs(10);
    sender.setMaxRetries(2);

    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    sender.sendText(QByteArray(80, 'f'));

    // 丢弃所有 Data 帧，只让 FileMeta 通过
    auto dropAllData = [](const BleFrame& frame) {
        return frame.type == FrameType::Data;
    };
    pump(*ta, *tb, dropAllData);
    QTRY_VERIFY_WITH_TIMEOUT(senderDone.count() > 0, 2000);

    QCOMPARE(senderDone.at(0).at(0).toBool(), false);
    QVERIFY(sender.state() == BleStreamSession::State::Failed);
    QVERIFY(senderDone.at(0).at(1).toString().contains(QStringLiteral("retransmission")));
    // 初始 1 次 + 重发 maxRetries(2) 次
    QCOMPARE(ta->countHistory(FrameType::Data, 0), 3);
}

void TestBleStreamSession::testCancel() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(10);
    sender.setWindowSize(4);
    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    QSignalSpy receiverDone(&receiver, &BleStreamSession::completed);

    sender.sendText(QByteArray(100, 'c'));
    sender.cancel();

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), false);
    QCOMPARE(senderDone.at(0).at(1).toString(), QStringLiteral("cancelled"));
    QVERIFY(sender.state() == BleStreamSession::State::Cancelled);
    QVERIFY(!ta->outbox.empty());
    QVERIFY(ta->outbox.back().type == FrameType::Cancel);

    pump(*ta, *tb);
    QCOMPARE(receiverDone.count(), 1);
    QCOMPARE(receiverDone.at(0).at(0).toBool(), false);
    QVERIFY(receiverDone.at(0).at(1).toString().contains(QStringLiteral("cancelled")));
    QVERIFY(receiver.state() == BleStreamSession::State::Cancelled);
}

void TestBleStreamSession::testFileChecksumOk() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    QByteArray fileData;
    for (int i = 0; i < 700; ++i) {
        fileData.append(static_cast<char>((i * 37) & 0xFF));
    }
    sender.setChunkSize(64);
    QSignalSpy receiverData(&receiver, &BleStreamSession::dataReceived);
    QSignalSpy senderDone(&sender, &BleStreamSession::completed);

    sender.sendFile(fileData);
    pump(*ta, *tb);

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QVERIFY(receiver.receivedKind() == BleStreamSession::Kind::FileChunked);
    QCOMPARE(receiver.receivedData(), fileData);
    QVERIFY(receiver.checksumVerified());
    QCOMPARE(receiverData.count(), 1);
    QCOMPARE(receiverData.at(0).at(1).toBool(), true);
}

void TestBleStreamSession::testFileChecksumMismatch() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(32);
    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    QSignalSpy receiverDone(&receiver, &BleStreamSession::completed);
    QSignalSpy receiverData(&receiver, &BleStreamSession::dataReceived);

    sender.sendFile(QByteArray(100, 'z'));

    // 篡改首个 Data 帧载荷
    bool tampered = false;
    for (BleFrame& frame : ta->outbox) {
        if (frame.type == FrameType::Data && !frame.payload.isEmpty()) {
            frame.payload[0] = static_cast<char>(frame.payload.at(0) ^ 0xFF);
            tampered = true;
            break;
        }
    }
    QVERIFY(tampered);

    pump(*ta, *tb);

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QCOMPARE(receiverDone.count(), 1);
    QCOMPARE(receiverDone.at(0).at(0).toBool(), false);
    QVERIFY(receiverDone.at(0).at(1).toString().contains(QStringLiteral("sha256")));
    QVERIFY(!receiver.checksumVerified());
    QVERIFY(receiver.state() == BleStreamSession::State::Failed);
    QCOMPARE(receiverData.count(), 1);
    QCOMPARE(receiverData.at(0).at(1).toBool(), false);
}

void TestBleStreamSession::testSeqWraparound() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    QByteArray data;
    data.reserve(300);
    for (int i = 0; i < 300; ++i) {
        data.append(static_cast<char>(i % 251));
    }
    sender.setChunkSize(1);
    sender.setWindowSize(4);
    QSignalSpy senderDone(&sender, &BleStreamSession::completed);

    sender.sendFile(data);
    pump(*ta, *tb);

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QVERIFY(receiver.state() == BleStreamSession::State::Completed);
    QCOMPARE(receiver.receivedData(), data);
    QVERIFY(receiver.checksumVerified());
    // seq 在 300 帧间发生了回绕：seq=0 至少出现 2 次
    QVERIFY(ta->countHistory(FrameType::Data, 0) >= 2);
}

void TestBleStreamSession::testProgressThrottle() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    sender.setChunkSize(10);
    sender.setProgressIntervalMs(10000);
    QSignalSpy progressSpy(&sender, &BleStreamSession::progress);

    sender.sendText(QByteArray(100, 'p'));
    pump(*ta, *tb);

    // 仅开头(0,100)与完成(100,100)两次强制发射，中间进度被节流
    QCOMPARE(progressSpy.count(), 2);
    QCOMPARE(progressSpy.at(0).at(0).toLongLong(), qint64(0));
    QCOMPARE(progressSpy.at(0).at(1).toLongLong(), qint64(100));
    QCOMPARE(progressSpy.at(1).at(0).toLongLong(), qint64(100));
    QCOMPARE(progressSpy.at(1).at(1).toLongLong(), qint64(100));
}

void TestBleStreamSession::testEmptyTransfer() {
    auto ta = std::make_shared<FakeTransport>();
    auto tb = std::make_shared<FakeTransport>();
    BleStreamSession sender(ta);
    BleStreamSession receiver(tb);

    QSignalSpy senderDone(&sender, &BleStreamSession::completed);
    QSignalSpy receiverDone(&receiver, &BleStreamSession::completed);

    sender.sendText(QByteArray());
    pump(*ta, *tb);

    QCOMPARE(senderDone.count(), 1);
    QCOMPARE(senderDone.at(0).at(0).toBool(), true);
    QCOMPARE(receiverDone.count(), 1);
    QCOMPARE(receiverDone.at(0).at(0).toBool(), true);
    QVERIFY(receiver.receivedData().isEmpty());
}

QTEST_MAIN(TestBleStreamSession)
#include "test_ble_stream_session.moc"
