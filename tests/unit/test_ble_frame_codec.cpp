#include <QTest>
#include "soul/bluetooth/ble_frame_codec.h"
#include "soul/bluetooth/ble_types.h"
#include "soul/bluetooth/ble_gatt_profile.h"

using namespace sc::bluetooth;

class TestBleFrameCodec : public QObject {
    Q_OBJECT

private slots:
    void testCrc16KnownVector();
    void testEncodeLayout();
    void testRoundTrip();
    void testEmptyPayload();
    void testEncoderRejectsOversizePayload();
    void testStickyPackets();
    void testHalfPacketByteByByte();
    void testSofSplitAcrossChunks();
    void testBadCrcResync();
    void testLengthOutOfBounds();
    void testSeqWraparound();
    void testGarbageAndFalseSof();
    void testReset();
    void testUuidNormalization();
};

void TestBleFrameCodec::testCrc16KnownVector() {
    // CRC-16/CCITT-FALSE 标准校验值: "123456789" -> 0x29B1
    QCOMPARE(BleFrameEncoder::crc16(QByteArrayLiteral("123456789")), quint16(0x29B1));
}

void TestBleFrameCodec::testEncodeLayout() {
    BleFrameEncoder encoder;
    const QByteArray payload = QByteArrayLiteral("hi");
    const QByteArray raw = encoder.encode(FrameType::Data, 0x07, payload);

    QCOMPARE(static_cast<int>(raw.size()), kFrameOverhead + static_cast<int>(payload.size()));
    QCOMPARE(static_cast<quint8>(raw.at(0)), kFrameSof0);
    QCOMPARE(static_cast<quint8>(raw.at(1)), kFrameSof1);
    QCOMPARE(static_cast<quint8>(raw.at(2)), quint8(0x02));   // LEN 低字节
    QCOMPARE(static_cast<quint8>(raw.at(3)), quint8(0x00));   // LEN 高字节
    QCOMPARE(static_cast<quint8>(raw.at(4)), quint8(0x07));   // SEQ
    QCOMPARE(static_cast<quint8>(raw.at(5)), quint8(0x01));   // TYPE = Data
    QCOMPARE(raw.mid(6, 2), payload);

    const quint16 crc = BleFrameEncoder::crc16(raw, 2, 4 + payload.size());
    const quint16 embedded = static_cast<quint16>(
        static_cast<quint16>(static_cast<quint8>(raw.at(raw.size() - 2))) |
        (static_cast<quint16>(static_cast<quint8>(raw.at(raw.size() - 1))) << 8));
    QCOMPARE(embedded, crc);
}

void TestBleFrameCodec::testRoundTrip() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray payload = QByteArrayLiteral("hello ble frame");
    const QByteArray raw = encoder.encode(FrameType::FileMeta, 0x42, payload);
    QVERIFY(!raw.isEmpty());

    decoder.feed(raw);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].type, FrameType::FileMeta);
    QCOMPARE(frames[0].seq, quint8(0x42));
    QCOMPARE(frames[0].payload, payload);
    QCOMPARE(decoder.errorCount(), quint32(0));
    QCOMPARE(decoder.bufferedBytes(), 0);
}

void TestBleFrameCodec::testEmptyPayload() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray raw = encoder.encode(FrameType::Ack, 0x00, QByteArray());
    QCOMPARE(raw.size(), kFrameOverhead);

    decoder.feed(raw);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].type, FrameType::Ack);
    QVERIFY(frames[0].payload.isEmpty());
}

void TestBleFrameCodec::testEncoderRejectsOversizePayload() {
    BleFrameEncoder encoder(16);
    QVERIFY(encoder.encode(FrameType::Data, 1, QByteArray(16, 'a')).size() > 0);
    QVERIFY(encoder.encode(FrameType::Data, 1, QByteArray(17, 'a')).isEmpty());
}

void TestBleFrameCodec::testStickyPackets() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray f1 = encoder.encode(FrameType::Data, 1, QByteArrayLiteral("first"));
    const QByteArray f2 = encoder.encode(FrameType::Data, 2, QByteArrayLiteral("second"));
    const QByteArray f3 = encoder.encode(FrameType::Cancel, 3, QByteArray());

    decoder.feed(f1 + f2 + f3);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 3);
    QCOMPARE(frames[0].seq, quint8(1));
    QCOMPARE(frames[0].payload, QByteArrayLiteral("first"));
    QCOMPARE(frames[1].seq, quint8(2));
    QCOMPARE(frames[1].payload, QByteArrayLiteral("second"));
    QCOMPARE(frames[2].type, FrameType::Cancel);
    QVERIFY(frames[2].payload.isEmpty());
}

void TestBleFrameCodec::testHalfPacketByteByByte() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray payload = QByteArrayLiteral("half packet payload");
    const QByteArray raw = encoder.encode(FrameType::Data, 9, payload);

    for (int i = 0; i < raw.size() - 1; ++i) {
        decoder.feed(raw.mid(i, 1));
        QVERIFY(decoder.takeFrames().empty());
        QCOMPARE(decoder.bufferedBytes(), i + 1);
    }
    decoder.feed(raw.mid(raw.size() - 1, 1));
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].seq, quint8(9));
    QCOMPARE(frames[0].payload, payload);
    QCOMPARE(decoder.errorCount(), quint32(0));
}

void TestBleFrameCodec::testSofSplitAcrossChunks() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray raw = encoder.encode(FrameType::Data, 5, QByteArrayLiteral("split"));

    decoder.feed(raw.mid(0, 1));  // 仅 0xAA
    QVERIFY(decoder.takeFrames().empty());
    QCOMPARE(decoder.bufferedBytes(), 1);
    decoder.feed(raw.mid(1));     // 剩余部分
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].seq, quint8(5));
    QCOMPARE(frames[0].payload, QByteArrayLiteral("split"));
}

void TestBleFrameCodec::testBadCrcResync() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;

    QByteArray bad = encoder.encode(FrameType::Data, 1, QByteArrayLiteral("broken"));
    bad[bad.size() - 1] = static_cast<char>(bad.at(bad.size() - 1) ^ 0x5A);  // 破坏 CRC
    const QByteArray good = encoder.encode(FrameType::Data, 2, QByteArrayLiteral("ok"));

    decoder.feed(bad + good);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(decoder.errorCount(), quint32(1));
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].seq, quint8(2));
    QCOMPARE(frames[0].payload, QByteArrayLiteral("ok"));
}

void TestBleFrameCodec::testLengthOutOfBounds() {
    BleFrameEncoder encoder(32);
    BleFrameDecoder decoder(16);

    // 构造 LEN > maxPayloadSize 的恶意帧头
    QByteArray bad;
    bad.append(static_cast<char>(kFrameSof0));
    bad.append(static_cast<char>(kFrameSof1));
    bad.append(static_cast<char>(0xFF));
    bad.append(static_cast<char>(0x00));  // LEN = 255 > 16
    bad.append(static_cast<char>(0x01));
    bad.append(static_cast<char>(0x01));

    const QByteArray good = encoder.encode(FrameType::Data, 7, QByteArrayLiteral("valid"));
    decoder.feed(bad + good);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(decoder.errorCount(), quint32(1));
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].seq, quint8(7));
    QCOMPARE(frames[0].payload, QByteArrayLiteral("valid"));
}

void TestBleFrameCodec::testSeqWraparound() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray raw = encoder.encode(FrameType::Data, 254, QByteArrayLiteral("a")) +
                           encoder.encode(FrameType::Data, 255, QByteArrayLiteral("b")) +
                           encoder.encode(FrameType::Data, 0, QByteArrayLiteral("c")) +
                           encoder.encode(FrameType::Data, 1, QByteArrayLiteral("d"));

    decoder.feed(raw);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 4);
    QCOMPARE(frames[0].seq, quint8(254));
    QCOMPARE(frames[1].seq, quint8(255));
    QCOMPARE(frames[2].seq, quint8(0));
    QCOMPARE(frames[3].seq, quint8(1));
    QCOMPARE(frames[3].payload, QByteArrayLiteral("d"));
}

void TestBleFrameCodec::testGarbageAndFalseSof() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    const QByteArray good = encoder.encode(FrameType::Ctrl, 3, QByteArrayLiteral("ctrl"));

    QByteArray stream;
    stream.append(static_cast<char>(0x00));
    stream.append(static_cast<char>(0xAA));  // 伪 SOF 首字节，后接非 0x55
    stream.append(static_cast<char>(0x13));
    stream.append(static_cast<char>(0xAA));
    stream.append(good);

    decoder.feed(stream);
    const std::vector<BleFrame> frames = decoder.takeFrames();
    QCOMPARE(static_cast<int>(frames.size()), 1);
    QCOMPARE(frames[0].type, FrameType::Ctrl);
    QCOMPARE(frames[0].payload, QByteArrayLiteral("ctrl"));
    QCOMPARE(decoder.errorCount(), quint32(0));
}

void TestBleFrameCodec::testReset() {
    BleFrameEncoder encoder;
    BleFrameDecoder decoder;
    QByteArray bad = encoder.encode(FrameType::Data, 1, QByteArrayLiteral("broken"));
    bad[bad.size() - 1] = static_cast<char>(bad.at(bad.size() - 1) ^ 0x5A);
    decoder.feed(bad);
    decoder.takeFrames();
    QCOMPARE(decoder.errorCount(), quint32(1));

    decoder.reset();
    QCOMPARE(decoder.bufferedBytes(), 0);
    QCOMPARE(decoder.errorCount(), quint32(0));
}

void TestBleFrameCodec::testUuidNormalization() {
    QCOMPARE(BleUuid(quint16(0x180D)).toString(), QStringLiteral("180d"));
    QCOMPARE(BleUuid(QStringLiteral("0x180D")), BleUuid(quint16(0x180D)));
    QCOMPARE(BleUuid(QStringLiteral("180d")), BleUuid(quint16(0x180D)));

    const QString nus = QString::fromLatin1(profile::kNusServiceUuid);
    BleUuid nusUuid(nus);
    QVERIFY(nusUuid.isValid());
    QVERIFY(!nusUuid.isShort());
    QCOMPARE(nusUuid.toString(), nus.toLower());

    // 蓝牙基础 UUID 归一化为 16 位短 UUID
    BleUuid baseUuid(QStringLiteral("0000180D-0000-1000-8000-00805F9B34FB"));
    QVERIFY(baseUuid.isShort());
    QCOMPARE(baseUuid.shortValue(), quint16(0x180D));
    QCOMPARE(baseUuid, BleUuid(quint16(0x180D)));

    QVERIFY(!BleUuid().isValid());
    QVERIFY(!BleUuid(QStringLiteral("not-a-uuid")).isValid());
}

QTEST_MAIN(TestBleFrameCodec)
#include "test_ble_frame_codec.moc"
