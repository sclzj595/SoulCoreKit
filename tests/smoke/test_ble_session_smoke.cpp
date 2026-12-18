/**
 * @file test_ble_session_smoke.cpp
 * @brief soul_bluetooth M2 冒烟测试 — 双会话虚拟链路端到端自检
 * @details 与 test_ble_stream_session（单测，单会话 + 受控 fake transport）互补：
 *          本测试把两条真实 BleStreamSession 通过一对 FakeTransport 组成
 *          "虚拟 BLE 链路"，注入确定性故障（丢 ACK / 数据帧乱序交换 / 数据帧重复），
 *          验证滑动窗口 + 累计 ACK + 选择确认 + 超时重发在真实双端协作下仍能
 *          完成完整传输且校验通过。全异步事件循环驱动，退出码非零即冒烟失败。
 *          纯逻辑，零硬件、零 QtBluetooth 依赖。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QQueue>
#include <functional>
#include <memory>
#include <QByteArray>
#include "soul/bluetooth/ble_stream_session.h"

using namespace sc::bluetooth;

namespace {

/// @brief 确定性伪随机载荷（LCG，可复现）
QByteArray makePayload(int seed, int size) {
    QByteArray payload;
    payload.resize(size);
    quint32 x = 0x9E3779B9u ^ static_cast<quint32>(seed);
    for (int i = 0; i < size; ++i) {
        x = x * 1664525u + 1013904223u;
        payload[i] = static_cast<char>((x >> 16) & 0xFF);
    }
    return payload;
}

/// @brief 等待 spy 至少收到一次信号；信号若已在调用前发射则立即返回 true
///        （QSignalSpy::wait() 对"已发射"信号会阻塞满超时并返回 false，必须先查计数）
bool waitForSpy(QSignalSpy& spy, int timeoutMs) {
    if (spy.count() >= 1) {
        return true;
    }
    return spy.wait(timeoutMs);
}

/// @brief 单端 fake transport：本端 writeFrame 入队，事件循环异步投递到对端 handler；
///        支持确定性故障注入（丢 ACK / 首对 DATA 交换乱序 / DATA 重复）
class FakeTransport final : public QObject, public IBleStreamTransport {
public:
    explicit FakeTransport(QObject* parent = nullptr) : QObject(parent) {}

    void connectTo(FakeTransport* peer) { m_peer = peer; }

    void writeFrame(const BleFrame& frame) override {
        // 故障 1: 周期性丢弃 ACK（迫使发送端超时重发）
        if (frame.type == FrameType::Ack && dropEveryNthAck > 0) {
            ++m_ackCounter;
            if (m_ackCounter % dropEveryNthAck == 0) {
                ++m_droppedAcks;
                return;
            }
        }
        // 故障 2: 仅一次，把首对 DATA 帧交换顺序（逼接收端乱序缓存重排）
        if (frame.type == FrameType::Data && swapFirstDataPair) {
            if (!m_hasHeldData) {
                m_heldData = frame;
                m_hasHeldData = true;
                return;
            }
            deliver(frame);        // 先送达后一帧
            deliver(m_heldData);   // 再送达被扣留的前一帧
            m_heldData = BleFrame{};
            m_hasHeldData = false;
            swapFirstDataPair = false;
            return;
        }
        deliver(frame);
        // 故障 3: 周期性重复 DATA 帧（验证接收端去重 / 重 ACK 不破坏状态）
        if (frame.type == FrameType::Data && duplicateEveryNthData > 0) {
            ++m_dataCounter;
            if (m_dataCounter % duplicateEveryNthData == 0) {
                ++m_duplicatedFrames;
                deliver(frame);
            }
        }
    }

    void setReceiveHandler(std::function<void(const BleFrame&)> handler) override {
        m_handler = std::move(handler);
    }

    // --- 故障开关（默认全关 = 干净链路） ---
    int dropEveryNthAck = 0;
    int duplicateEveryNthData = 0;
    bool swapFirstDataPair = false;

    // --- 观测计数 ---
    int droppedAcks() const { return m_droppedAcks; }
    int duplicatedFrames() const { return m_duplicatedFrames; }

private:
    void deliver(const BleFrame& frame) {
        m_queue.append(frame);
        if (!m_drainScheduled) {
            m_drainScheduled = true;
            QTimer::singleShot(0, this, [this]() { drain(); });
        }
    }

    void drain() {
        m_drainScheduled = false;
        while (!m_queue.isEmpty()) {
            const BleFrame frame = m_queue.takeFirst();
            if (m_peer && m_handler) {
                m_peer->m_handler(frame);
            }
        }
        if (!m_queue.isEmpty()) {
            scheduleDrainAgain();
        }
    }

    void scheduleDrainAgain() {
        if (!m_drainScheduled) {
            m_drainScheduled = true;
            QTimer::singleShot(0, this, [this]() { drain(); });
        }
    }

    FakeTransport* m_peer = nullptr;
    std::function<void(const BleFrame&)> m_handler;
    QQueue<BleFrame> m_queue;
    BleFrame m_heldData;
    bool m_hasHeldData = false;
    bool m_drainScheduled = false;
    int m_ackCounter = 0;
    int m_dataCounter = 0;
    int m_droppedAcks = 0;
    int m_duplicatedFrames = 0;
};

} // namespace

class TestBleSessionSmoke : public QObject {
    Q_OBJECT

private slots:
    /// 冒烟 1：干净链路双向文本 —— A→B 与 B→A 各一次文本往返，
    /// 双端 completed(true)、内容逐字节一致、SHA 校验通过、状态归位 Completed
    void smokeCleanPipeTextRoundTrip();

    /// 冒烟 2：有损链路文件传输 —— 16KB 文件、64B 分片，
    /// 信道注入"每 3 个 ACK 丢 1 + 首对 DATA 乱序 + 每 5 个 DATA 重复 1"，
    /// 依靠超时重发 + 乱序重排 + 去重仍完成传输，SHA-256 校验通过
    void smokeLossyPipeFileTransfer();

    /// 冒烟 3：传输中途取消 —— 256KB / 64B 分片，收到首个进度即取消，
    /// 双端失败收场、对端收到取消通知、接收端不产出完整数据
    void smokeCancelMidTransfer();
};

void TestBleSessionSmoke::smokeCleanPipeTextRoundTrip() {
    FakeTransport ta, tb;
    ta.connectTo(&tb);
    tb.connectTo(&ta);
    auto sa = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&ta, [](IBleStreamTransport*) {}));
    auto sb = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&tb, [](IBleStreamTransport*) {}));

    QSignalSpy doneA(sa.get(), &BleStreamSession::completed);
    QSignalSpy doneB(sb.get(), &BleStreamSession::completed);
    QSignalSpy dataB(sb.get(), &BleStreamSession::dataReceived);
    QSignalSpy dataA(sa.get(), &BleStreamSession::dataReceived);

    // A → B
    const QByteArray text1 = QByteArrayLiteral("smoke: hello over virtual BLE link");
    sa->sendText(text1);
    QVERIFY(waitForSpy(dataB, 10000));
    QCOMPARE(dataB.count(), 1);
    QCOMPARE(dataB.at(0).at(0).toByteArray(), text1);
    QVERIFY(dataB.at(0).at(1).toBool()); // checksumOk
    QVERIFY(waitForSpy(doneA, 5000));
    QCOMPARE(doneA.at(0).at(0).toBool(), true);
    QCOMPARE(sa->state(), BleStreamSession::State::Completed);
    QCOMPARE(sb->receivedData(), text1);
    QVERIFY(sb->checksumVerified());

    // B → A（复用同一对会话，验证会话可连续使用）
    const QByteArray text2 = QByteArrayLiteral("smoke: reply from the other side");
    sb->sendText(text2);
    QVERIFY(waitForSpy(dataA, 10000));
    QCOMPARE(dataA.at(0).at(0).toByteArray(), text2);
    QVERIFY(dataA.at(0).at(1).toBool());
    QVERIFY(waitForSpy(doneB, 5000));
    QCOMPARE(doneB.at(0).at(0).toBool(), true);
    QCOMPARE(sa->receivedData(), text2);
}

void TestBleSessionSmoke::smokeLossyPipeFileTransfer() {
    // 隔离注入:三个独立链路各只注入一种故障,定位失败交互
    struct Phase {
        const char* name;
        bool swap;
        int dropEveryNthAck;
        int duplicateEveryNthData;
    };
    const Phase phases[] = {
        {"drop-only(每3个ACK丢1)", false, 3, 0},
        {"swap-only(首对DATA乱序)", true, 0, 0},
        {"dup-only(每5个DATA重复1)", false, 0, 5},
        {"combined(丢ACK+乱序+重复叠加)", true, 3, 5},
    };

    const QByteArray file = makePayload(42, 16384); // 256 分片 @ 64B

    for (const Phase& phase : phases) {
        FakeTransport ta, tb;
        ta.connectTo(&tb);
        tb.connectTo(&ta);
        auto sa = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&ta, [](IBleStreamTransport*) {}));
        auto sb = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&tb, [](IBleStreamTransport*) {}));

        ta.swapFirstDataPair = phase.swap;
        tb.dropEveryNthAck = phase.dropEveryNthAck;
        ta.duplicateEveryNthData = phase.duplicateEveryNthData;

        sa->setChunkSize(64);
        sa->setAckTimeoutMs(30);
        sa->setMaxRetries(20); // 信道持续丢包,放宽重试上限
        sa->setProgressIntervalMs(50);

        QSignalSpy doneA(sa.get(), &BleStreamSession::completed);
        QSignalSpy doneB(sb.get(), &BleStreamSession::completed);
        QSignalSpy dataB(sb.get(), &BleStreamSession::dataReceived);

        sa->sendFile(file);

        QVERIFY2(waitForSpy(doneA, 30000),
                 qPrintable(QStringLiteral("[%1] 发送端无完成事件 (丢ACK=%2, 重复帧=%3)")
                                .arg(phase.name)
                                .arg(tb.droppedAcks())
                                .arg(ta.duplicatedFrames())));
        QVERIFY2(doneA.at(0).at(0).toBool(),
                 qPrintable(QStringLiteral("[%1] 发送端失败: %2 (丢ACK=%3, 重复帧=%4)")
                                .arg(phase.name)
                                .arg(doneA.at(0).at(1).toString())
                                .arg(tb.droppedAcks())
                                .arg(ta.duplicatedFrames())));
        QVERIFY2(waitForSpy(doneB, 5000),
                 qPrintable(QStringLiteral("[%1] 接收端无完成事件").arg(phase.name)));
        QVERIFY2(doneB.at(0).at(0).toBool(),
                 qPrintable(QStringLiteral("[%1] 接收端失败: %2").arg(phase.name).arg(doneB.at(0).at(1).toString())));
        QCOMPARE(dataB.count() >= 1, true);
        QVERIFY2(dataB.at(0).at(0).toByteArray() == file,
                 qPrintable(QStringLiteral("[%1] 接收内容不一致").arg(phase.name)));
        QVERIFY(dataB.at(0).at(1).toBool());
        QCOMPARE(sa->state(), BleStreamSession::State::Completed);
        QCOMPARE(sb->state(), BleStreamSession::State::Completed);
    }
}

void TestBleSessionSmoke::smokeCancelMidTransfer() {
    FakeTransport ta, tb;
    ta.connectTo(&tb);
    tb.connectTo(&ta);
    auto sa = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&ta, [](IBleStreamTransport*) {}));
    auto sb = std::make_shared<BleStreamSession>(std::shared_ptr<IBleStreamTransport>(&tb, [](IBleStreamTransport*) {}));

    sa->setChunkSize(64);           // 256KB → 4096 分片，确保取消发生在传输中途
    sa->setProgressIntervalMs(10);

    const QByteArray bigFile = makePayload(7, 262144);

    QSignalSpy progressA(sa.get(), &BleStreamSession::progress);
    QSignalSpy doneA(sa.get(), &BleStreamSession::completed);
    QSignalSpy doneB(sb.get(), &BleStreamSession::completed);
    QSignalSpy dataB(sb.get(), &BleStreamSession::dataReceived);

    sa->sendFile(bigFile);

    // 等到出现"非零已发送"的进度 → 确认传输已在途
    // （首个进度在 startSend 内同步发出且 sent=0；必须只追新增事件，
    //   不能用 waitForSpy 的 count>=1 短路——那会空转而不跑事件循环）
    bool inFlight = false;
    int seen = progressA.count(); // 初始进度(0, total)已计数
    for (int round = 0; round < 100 && !inFlight; ++round) {
        if (progressA.count() > seen) {
            for (int k = seen; k < progressA.count(); ++k) {
                if (progressA.at(k).at(0).toLongLong() > 0) {
                    inFlight = true;
                    break;
                }
            }
            seen = progressA.count();
        } else if (!progressA.wait(1000)) {
            break; // 1 秒无新进度 → 传输停滞
        }
    }
    QVERIFY2(inFlight, qPrintable(QStringLiteral(
        "取消前应观察到非零发送进度 [progress数=%1, doneA数=%2, doneA内容=%3, stateA=%4, stateB=%5]")
            .arg(progressA.count())
            .arg(doneA.count())
            .arg(doneA.count() > 0
                     ? QStringLiteral("ok=%1 err=%2").arg(doneA.at(0).at(0).toBool() ? QStringLiteral("true") : QStringLiteral("false")).arg(doneA.at(0).at(1).toString())
                     : QStringLiteral("无"))
            .arg(static_cast<int>(sa->state()))
            .arg(static_cast<int>(sb->state()))));

    // 中途取消
    sa->cancel();

    QVERIFY(waitForSpy(doneA, 5000));
    QVERIFY(waitForSpy(doneB, 5000));

    // 发送端：completed(false) 或进入 Cancelled 状态
    const bool senderFailed =
        (doneA.count() >= 1 && !doneA.at(0).at(0).toBool()) ||
        sa->state() == BleStreamSession::State::Cancelled;
    QVERIFY2(senderFailed, "发送端取消后应以失败/Cancelled 收场");

    // 接收端：completed(false) 且错误文本含取消语义（文档约定 "cancelled by peer"）
    QCOMPARE(doneB.count() >= 1, true);
    QCOMPARE(doneB.at(0).at(0).toBool(), false);
    const QString recvError = doneB.at(0).at(1).toString();
    QVERIFY2(recvError.contains(QLatin1String("cancel"), Qt::CaseInsensitive),
             qPrintable(QStringLiteral("对端错误文本应含取消语义, 实际: %1").arg(recvError)));

    // 接收端不得产出完整数据（校验通过的 dataReceived 不应出现）
    QCOMPARE(dataB.count(), 0);
    QVERIFY(!sb->checksumVerified());
}

QTEST_MAIN(TestBleSessionSmoke)
#include "test_ble_session_smoke.moc"
