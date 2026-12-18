/**
 * @file test_ble_codec_smoke.cpp
 * @brief soul_bluetooth M1 冒烟测试 — 帧编解码全链路会话自检
 * @details 与 test_ble_frame_codec（单测，逐行为点验证）互补：
 *          本测试模拟一条"完整会话级"字节流 —— 编码器产生混合负载帧序列，
 *          经模拟 BLE 传输（随机分片 / 噪声注入 / 坏帧）后由解码器还原，
 *          校验帧序、载荷、错误计数与缓冲回收。退出码非零即冒烟失败。
 *          纯逻辑，零硬件、零 QtBluetooth 依赖。
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#include <QTest>
#include <QByteArray>
#include <vector>
#include "soul/bluetooth/ble_frame_codec.h"

using namespace sc::bluetooth;

namespace {

/// @brief 确定性伪随机载荷（LCG，保证冒烟结果可复现）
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

/// @brief 不含 SOF 字节(0xAA/0x55)的安全噪声段（用于可控重同步场景）
QByteArray makeSafeNoise(int seed, int size) {
    QByteArray noise;
    noise.reserve(size);
    quint32 x = 0xDEADBEEFu ^ static_cast<quint32>(seed);
    while (noise.size() < size) {
        x = x * 1664525u + 1013904223u;
        const quint8 byte = static_cast<quint8>((x >> 16) & 0xFF);
        if (byte != kFrameSof0 && byte != kFrameSof1) {
            noise.append(static_cast<char>(byte));
        }
    }
    return noise;
}

/// @brief 按固定步长分片喂入（步长与帧结构互质，保证撕裂帧头/LEN/CRC 各字段）
template <typename Sink>
void feedInChunks(BleFrameDecoder& decoder, const QByteArray& stream, int chunkSize, Sink&& onFrames) {
    for (int offset = 0; offset < stream.size(); offset += chunkSize) {
        decoder.feed(stream.mid(offset, chunkSize));
        for (const BleFrame& frame : decoder.takeFrames()) {
            onFrames(frame);
        }
    }
}

} // namespace

class TestBleCodecSmoke : public QObject {
    Q_OBJECT

private slots:
    /// 冒烟 1：完整会话往返 —— 200 帧混合负载（空/1B/64B/512B/4096B），
    /// 整流拼接后按 13 字节分片喂入，解码还原帧序与载荷逐帧比对
    void smokeFullSessionRoundTrip();

    /// 冒烟 2：噪声流重同步 —— 无 SOF 噪声 + CRC 损坏帧夹在两帧之间，
    /// 解码器丢弃坏帧后必须完整还原前后好帧，errorCount 恰为 1
    void smokeNoisyStreamResync();

    /// 冒烟 3：SEQ 回绕批量压力 —— 512 帧 seq 环回两轮，一次整流喂入，
    /// 校验数量、SEQ 序列、载荷内容与零错误
    void smokeSeqWraparoundVolume();
};

void TestBleCodecSmoke::smokeFullSessionRoundTrip() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;

    // 1) 生成 200 帧混合负载并拼接为一条模拟字节流
    constexpr int kFrameCount = 200;
    std::vector<BleFrame> expected;
    expected.reserve(kFrameCount);
    QByteArray stream;
    const FrameType types[] = {FrameType::Data, FrameType::Ack, FrameType::Ctrl, FrameType::FileMeta};
    const int sizes[] = {0, 1, 7, 20, 64, 200, 512, 1024, 4096};

    for (int i = 0; i < kFrameCount; ++i) {
        BleFrame frame;
        frame.type = types[i % 4];
        frame.seq = static_cast<quint8>(i & 0xFF);
        frame.payload = makePayload(i, sizes[i % 9]);
        expected.push_back(frame);
        stream.append(encoder.encode(frame.type, frame.seq, frame.payload));
    }
    QCOMPARE(static_cast<int>(expected.size()), kFrameCount);

    // 2) 13 字节分片喂入（撕裂 SOF/LEN/SEQ/CRC 各字段位置），边喂边收帧
    std::vector<BleFrame> received;
    feedInChunks(decoder, stream, 13, [&received](const BleFrame& f) { received.push_back(f); });

    // 3) 会话级校验：帧数一致、逐帧相等（type + seq + payload）、无坏帧、缓冲归零
    QCOMPARE(static_cast<int>(received.size()), kFrameCount);
    for (int i = 0; i < kFrameCount; ++i) {
        if (received[i] != expected[i]) {
            QString msg = QStringLiteral("帧 #%1 内容不匹配 (期望 type=%2 seq=%3 len=%4, 实际 type=%5 seq=%6 len=%7)")
                              .arg(i)
                              .arg(static_cast<int>(expected[i].type))
                              .arg(expected[i].seq)
                              .arg(expected[i].payload.size())
                              .arg(static_cast<int>(received[i].type))
                              .arg(received[i].seq)
                              .arg(received[i].payload.size());
            QFAIL(qPrintable(msg));
        }
    }
    QCOMPARE(decoder.errorCount(), quint32(0));
    QCOMPARE(decoder.bufferedBytes(), 0);
}

void TestBleCodecSmoke::smokeNoisyStreamResync() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;

    // 1) 构造流: G0 + 噪声(无SOF) + CRC损坏的G1 + 噪声 + G2
    BleFrame good0;
    good0.type = FrameType::Data;
    good0.seq = 0x21;
    good0.payload = makeSafeNoise(1, 24);

    BleFrame good1; // 将被损坏
    good1.type = FrameType::Ctrl;
    good1.seq = 0x22;
    good1.payload = makeSafeNoise(2, 16);

    BleFrame good2;
    good2.type = FrameType::FileMeta;
    good2.seq = 0x23;
    good2.payload = makeSafeNoise(3, 32);

    const QByteArray raw0 = encoder.encode(good0.type, good0.seq, good0.payload);
    QByteArray raw1 = encoder.encode(good1.type, good1.seq, good1.payload);
    const QByteArray raw2 = encoder.encode(good2.type, good2.seq, good2.payload);
    QVERIFY(!raw1.isEmpty());
    raw1[raw1.size() - 1] = static_cast<char>(static_cast<quint8>(raw1.at(raw1.size() - 1)) ^ 0xFF); // 损坏 CRC

    const QByteArray stream = raw0 + makeSafeNoise(11, 5) + raw1 + makeSafeNoise(12, 3) + raw2;

    // 2) 整流喂入
    decoder.feed(stream);
    const std::vector<BleFrame> received = decoder.takeFrames();

    // 3) 校验：恰好还原 G0/G2 两帧（顺序保持），坏帧恰计 1 次
    QCOMPARE(static_cast<int>(received.size()), 2);
    QCOMPARE(received[0], good0);
    QCOMPARE(received[1], good2);
    QCOMPARE(decoder.errorCount(), quint32(1));
}

void TestBleCodecSmoke::smokeSeqWraparoundVolume() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;

    // 1) 512 帧，SEQ 环回两轮（0..255..0..255）
    constexpr int kFrameCount = 512;
    QByteArray stream;
    std::vector<quint8> seqs;
    std::vector<QByteArray> payloads;
    seqs.reserve(kFrameCount);
    payloads.reserve(kFrameCount);

    for (int i = 0; i < kFrameCount; ++i) {
        const quint8 seq = static_cast<quint8>(i % 256);
        const QByteArray payload = QByteArrayLiteral("smoke#") + QByteArray::number(i);
        seqs.push_back(seq);
        payloads.push_back(payload);
        stream.append(encoder.encode(FrameType::Data, seq, payload));
    }

    // 2) 一次整流喂入（最大粘包压力）
    decoder.feed(stream);
    const std::vector<BleFrame> received = decoder.takeFrames();

    // 3) 校验：数量 / SEQ 序列 / 载荷 / 零错误
    QCOMPARE(static_cast<int>(received.size()), kFrameCount);
    for (int i = 0; i < kFrameCount; ++i) {
        QCOMPARE(received[i].seq, seqs[i]);
        QVERIFY(received[i].payload == payloads[i]);
    }
    QCOMPARE(decoder.errorCount(), quint32(0));
    QCOMPARE(decoder.bufferedBytes(), 0);
}

QTEST_MAIN(TestBleCodecSmoke)
#include "test_ble_codec_smoke.moc"
