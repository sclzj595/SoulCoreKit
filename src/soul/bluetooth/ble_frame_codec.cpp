#include "soul/bluetooth/ble_frame_codec.h"

namespace sc {
namespace bluetooth {

namespace {

inline quint8 byteAt(const QByteArray& data, int index) {
    return static_cast<quint8>(data.at(index));
}

quint16 crc16Impl(const char* data, int length) {
    quint16 crc = 0xFFFF;
    for (int i = 0; i < length; ++i) {
        crc ^= static_cast<quint16>(static_cast<quint8>(data[i])) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000) != 0) {
                crc = static_cast<quint16>((crc << 1) ^ 0x1021);
            } else {
                crc = static_cast<quint16>(crc << 1);
            }
        }
    }
    return crc;
}

} // namespace

BleFrameEncoder::BleFrameEncoder(int maxPayloadSize)
    : m_maxPayloadSize(maxPayloadSize > 0 ? maxPayloadSize : kDefaultMaxPayloadSize) {
}

quint16 BleFrameEncoder::crc16(const QByteArray& data, int offset, int length) {
    if (offset < 0) {
        offset = 0;
    }
    const int size = static_cast<int>(data.size());
    if (offset > size) {
        offset = size;
    }
    if (length < 0 || offset + length > size) {
        length = size - offset;
    }
    if (length <= 0) {
        return crc16Impl(nullptr, 0);
    }
    return crc16Impl(data.constData() + offset, length);
}

QByteArray BleFrameEncoder::encode(FrameType type, quint8 seq, const QByteArray& payload) const {
    const qint64 payloadSize = payload.size();
    if (payloadSize > m_maxPayloadSize || payloadSize > 0xFFFF) {
        return QByteArray();
    }
    const int len = static_cast<int>(payloadSize);

    QByteArray out;
    out.reserve(kFrameOverhead + len);
    out.append(static_cast<char>(kFrameSof0));
    out.append(static_cast<char>(kFrameSof1));
    out.append(static_cast<char>(len & 0xFF));
    out.append(static_cast<char>((len >> 8) & 0xFF));
    out.append(static_cast<char>(seq));
    out.append(static_cast<char>(static_cast<quint8>(type)));
    out.append(payload);

    const quint16 crc = crc16(out, 2, 4 + len);
    out.append(static_cast<char>(crc & 0xFF));
    out.append(static_cast<char>((crc >> 8) & 0xFF));
    return out;
}

BleFrameDecoder::BleFrameDecoder(int maxPayloadSize)
    : m_maxPayloadSize(maxPayloadSize > 0 ? maxPayloadSize : kDefaultMaxPayloadSize) {
}

void BleFrameDecoder::feed(const QByteArray& raw) {
    if (!raw.isEmpty()) {
        m_buffer.append(raw);
    }
}

int BleFrameDecoder::bufferedBytes() const {
    return static_cast<int>(m_buffer.size()) - m_readOffset;
}

void BleFrameDecoder::reset() {
    m_buffer.clear();
    m_readOffset = 0;
    m_errorCount = 0;
}

std::vector<BleFrame> BleFrameDecoder::takeFrames() {
    std::vector<BleFrame> frames;
    const int size = static_cast<int>(m_buffer.size());

    while (m_readOffset < size) {
        // 1. 搜索帧起始 SOF (0xAA 0x55)
        int sof = -1;
        for (int i = m_readOffset; i + 1 < size; ++i) {
            if (byteAt(m_buffer, i) == kFrameSof0 && byteAt(m_buffer, i + 1) == kFrameSof1) {
                sof = i;
                break;
            }
        }
        if (sof < 0) {
            // 未找到 SOF：仅保留末尾可能是半截 SOF 的 0xAA，其余丢弃
            if (byteAt(m_buffer, size - 1) == kFrameSof0) {
                m_readOffset = size - 1;
            } else {
                m_readOffset = size;
            }
            break;
        }
        if (sof > m_readOffset) {
            m_readOffset = sof;
        }

        // 2. 帧头是否完整
        if (size - m_readOffset < kFrameHeaderSize) {
            break;
        }

        const quint16 payloadLen = static_cast<quint16>(
            static_cast<quint16>(byteAt(m_buffer, m_readOffset + 2)) |
            (static_cast<quint16>(byteAt(m_buffer, m_readOffset + 3)) << 8));

        // 3. LEN 越界：计错并向后重同步
        if (payloadLen > m_maxPayloadSize) {
            ++m_errorCount;
            m_readOffset += 1;
            continue;
        }

        const int total = kFrameHeaderSize + static_cast<int>(payloadLen) + 2;
        if (size - m_readOffset < total) {
            // 半包：等待更多数据
            break;
        }

        // 4. CRC 校验
        const int crcOffset = m_readOffset + kFrameHeaderSize + static_cast<int>(payloadLen);
        const quint16 expectedCrc = static_cast<quint16>(
            static_cast<quint16>(byteAt(m_buffer, crcOffset)) |
            (static_cast<quint16>(byteAt(m_buffer, crcOffset + 1)) << 8));
        const quint16 actualCrc = BleFrameEncoder::crc16(m_buffer, m_readOffset + 2, 4 + static_cast<int>(payloadLen));

        if (expectedCrc != actualCrc) {
            ++m_errorCount;
            m_readOffset += 1;
            continue;
        }

        BleFrame frame;
        frame.seq = byteAt(m_buffer, m_readOffset + 4);
        frame.type = static_cast<FrameType>(byteAt(m_buffer, m_readOffset + 5));
        frame.payload = m_buffer.mid(m_readOffset + kFrameHeaderSize, static_cast<int>(payloadLen));
        frames.push_back(std::move(frame));
        m_readOffset += total;
    }

    // 5. 回收已消费前缀，避免缓冲无限增长
    if (m_readOffset > 0) {
        if (m_readOffset >= size) {
            m_buffer.clear();
            m_readOffset = 0;
        } else if (m_readOffset >= 4096 || m_readOffset * 2 >= size) {
            m_buffer.remove(0, m_readOffset);
            m_readOffset = 0;
        }
    }

    return frames;
}

} // namespace bluetooth
} // namespace sc
